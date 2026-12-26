/*
 * gs_usb (SocketCAN) application layer, ported from BA1 BusAnalizer/USB_test
 * (Core/Src/gs_usb_app.c). See gs_usb_app.h for the channel mapping.
 */
#include "gs_usb_app.h"

#include "main.h"
#include "can_buffers.h"
#include "can_capture_buffer.h"
#include "can_sniffer.h"
#include "can_tx.h"
#include "console.h"
#include "gs_usb_stats.h"
#include "health.h"
#include "usb_device.h"
#include "usbd_gs_usb.h"

#include <string.h>

extern USBD_HandleTypeDef hUsbDeviceHS;
extern PCD_HandleTypeDef hpcd_USB_OTG_HS;

/* Where the frames for the PC come from. */
#if BA2_HYPERRAM_BUFFERS
#define GS_APP_PEEK()    CAN_Buffers_UsbPeek()
#define GS_APP_RELEASE() CAN_Buffers_UsbRelease()
#define GS_APP_EMPTY()   CAN_Buffers_UsbEmpty()
#else
#define GS_APP_PEEK()    CAN_CaptureBuffer_Peek()
#define GS_APP_RELEASE() CAN_CaptureBuffer_Release()
#define GS_APP_EMPTY()   (CAN_CaptureBuffer_GetCount() == 0U)
#endif

#if BA2_ENABLE_CAN_ISO
#define GS_APP_CHANNELS 2U
#else
#define GS_APP_CHANNELS 1U
#endif

/* Control requests from the USB interrupt, applied in the main loop. */
#define GS_APP_CTRL_QUEUE 8U

typedef struct
{
  uint8_t request;
  uint8_t channel;
  uint8_t data[sizeof(GS_USB_BitTiming)];
#if BA2_CAN_TX
  uint32_t session;
#endif
} GS_App_Control;

static GS_App_Control ctrl_queue[GS_APP_CTRL_QUEUE];
static volatile uint32_t ctrl_head;
static volatile uint32_t ctrl_tail;
static volatile uint32_t ctrl_overflows;
static volatile uint8_t stop_all_requested;
#if BA2_CAN_TX
static volatile uint32_t stop_all_sessions[GS_APP_CHANNELS];
#endif

__ALIGN_BEGIN static GS_USB_TimedHostFrame tx_frames[2] __ALIGN_END;
#if GS_USB_FRAME_TIMES
/* The PC wants the time behind each frame of this channel. */
static bool send_times[GS_APP_CHANNELS];
#endif
static uint8_t tx_fill_index;
static uint32_t last_log_ms;
static uint32_t last_logged_frames[GS_APP_CHANNELS];
static uint8_t was_configured;
static uint32_t usb_restarts;

#if BA2_HYPERRAM_BUFFERS
/* What the PC has been told about each channel. */
typedef struct
{
  bool up;
  bool bus_errors;           /* it wants every single one                 */
  CAN_BusState state;
  uint32_t lost;             /* counter of the last event record          */
  uint32_t lost_to_tell;
} GS_App_Told;

static GS_App_Told told[GS_APP_CHANNELS];
/* Error frame that waits for USB. */
static GS_USB_HostFrame error_frame;
static bool error_waits;
static uint64_t error_told_at;
static uint32_t error_time_us;
/* After a fault: its own frames, those above may be on their way. */
static bool stopped;
static bool tell_stopped[GS_APP_CHANNELS];
__ALIGN_BEGIN static GS_USB_TimedHostFrame stopped_frames[GS_APP_CHANNELS]
    __ALIGN_END;
#endif

static const char *const channel_names[2] = { "J4", "J5" };

/* gs_usb channel -> sniffer channel */
static uint8_t GS_App_SnifferChannel(uint8_t gs_channel)
{
  return (gs_channel == 0U) ? CAN_SNIFFER_CHANNEL_2 : CAN_SNIFFER_CHANNEL_1;
}

uint8_t GS_USB_App_ChannelCount(void)
{
  return (uint8_t)GS_APP_CHANNELS;
}

void GS_USB_App_GetState(uint8_t channel, GS_USB_DeviceState *state)
{
  uint8_t tec;
  uint8_t rec;

#if BA2_HYPERRAM_BUFFERS
  if (stopped)
  {
    (void)memset(state, 0, sizeof(*state));
    state->state = (uint32_t)CAN_BUS_STOPPED;
    return;
  }
#endif
  state->state = (uint32_t)CAN_Sniffer_GetBusState(
      GS_App_SnifferChannel(channel), &tec, &rec);
  state->txerr = tec;
  state->rxerr = rec;
}

bool GS_USB_App_QueueControl(uint8_t request, uint8_t channel,
                             const uint8_t *data, uint16_t length)
{
  GS_App_Control *slot;

  if ((channel >= GS_APP_CHANNELS) || (length > sizeof(slot->data)))
  {
    return false;
  }

  if (request == GS_USB_BREQ_MODE)
  {
    GS_USB_Mode mode;
    (void)memcpy(&mode, data, sizeof(mode));
#if BA2_CAN_TX
    /* BA2 would send on the real bus, so refuse what it can't do. */
    if ((mode.mode == GS_CAN_MODE_START) &&
        ((mode.flags & GS_CAN_MODE_UNSUPPORTED) != 0U))
    {
      return false;
    }
#else
    /* Analyzer: refuse to start unless Linux asked for listen-only. */
    if ((mode.mode == GS_CAN_MODE_START) &&
        ((mode.flags & GS_CAN_MODE_LISTEN_ONLY) == 0U))
    {
      return false;
    }
#endif
    if ((mode.mode != GS_CAN_MODE_START) && (mode.mode != GS_CAN_MODE_RESET))
    {
      return false;
    }
#if BA2_HYPERRAM_BUFFERS
    if (stopped)
    {
      /* Who opens a channel now hears it too. */
      tell_stopped[channel] = (mode.mode == GS_CAN_MODE_START);
#if GS_USB_FRAME_TIMES
      send_times[channel] = (mode.flags & GS_CAN_MODE_HW_TIMESTAMP) != 0U;
#endif
      return true;
    }
#endif
  }
  else if ((request != GS_USB_BREQ_BITTIMING) &&
           (request != GS_USB_BREQ_DATA_BITTIMING))
  {
    return false;
  }

#if BA2_HYPERRAM_BUFFERS
  if (stopped)
  {
    return true;
  }
#endif
  if ((ctrl_head - ctrl_tail) >= GS_APP_CTRL_QUEUE)
  {
    ctrl_overflows++;
    return false;
  }

  slot = &ctrl_queue[ctrl_head % GS_APP_CTRL_QUEUE];
  slot->request = request;
  slot->channel = channel;
  (void)memcpy(slot->data, data, length);
#if BA2_CAN_TX
  if (request == GS_USB_BREQ_MODE)
  {
    slot->session = CAN_Tx_NewSession(GS_App_SnifferChannel(channel));
  }
#endif
  __DMB();
  ctrl_head++;
  return true;
}

void GS_USB_App_RequestStopAll(void)
{
#if BA2_CAN_TX
  for (uint8_t ch = 0U; ch < GS_APP_CHANNELS; ch++)
  {
    stop_all_sessions[ch] = CAN_Tx_NewSession(GS_App_SnifferChannel(ch));
  }
#endif
  stop_all_requested = 1U;
}

#if BA2_CAN_TX
static uint8_t GS_App_DlcToLength(uint8_t dlc)
{
  static const uint8_t lengths[16] =
  {
    0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U,
    8U, 12U, 16U, 20U, 24U, 32U, 48U, 64U
  };

  return lengths[dlc & 0x0FU];
}

bool GS_USB_App_FrameReceived(const uint8_t *data, uint32_t length)
{
  GS_USB_HostFrame host;
  CAN_SnifferFrame frame;
  uint8_t channel;
  uint8_t bytes;

  (void)memset(&host, 0, sizeof(host));
  (void)memcpy(&host, data, (length < sizeof(host)) ? length : sizeof(host));
  if ((length < GS_USB_HOST_FRAME_HEADER_SIZE) ||
      (host.channel >= GS_APP_CHANNELS))
  {
    return true;
  }
  channel = GS_App_SnifferChannel(host.channel);

  (void)memset(&frame, 0, sizeof(frame));
  frame.dlc = host.can_dlc;
  frame.flags = CAN_FRAME_FLAG_TX;
  if (host.channel == 0U)
  {
    frame.flags |= CAN_FRAME_FLAG_CHANNEL_2;
  }
  if ((host.can_id & GS_CAN_EFF_FLAG) != 0U)
  {
    frame.id = host.can_id & GS_CAN_EFF_MASK;
    frame.flags |= CAN_FRAME_FLAG_EXTENDED;
  }
  else
  {
    frame.id = host.can_id & GS_CAN_SFF_MASK;
  }
  if ((host.can_id & GS_CAN_RTR_FLAG) != 0U)
  {
    frame.flags |= CAN_FRAME_FLAG_RTR;
  }
  if ((host.flags & GS_CAN_FLAG_FD) != 0U)
  {
    frame.flags |= CAN_FRAME_FLAG_FD;
    if ((host.flags & GS_CAN_FLAG_BRS) != 0U)
    {
      frame.flags |= CAN_FRAME_FLAG_BRS;
    }
    if ((host.flags & GS_CAN_FLAG_ESI) != 0U)
    {
      frame.flags |= CAN_FRAME_FLAG_ESI;
    }
  }

  bytes = GS_App_DlcToLength(host.can_dlc);
  if (((frame.flags & CAN_FRAME_FLAG_FD) == 0U) && (bytes > 8U))
  {
    bytes = 8U;
  }
  if ((frame.flags & CAN_FRAME_FLAG_RTR) != 0U)
  {
    bytes = 0U;
  }
  /* CAN FD has no remote frames. */
  if ((host.can_dlc > 15U) ||
      (length < (GS_USB_HOST_FRAME_HEADER_SIZE + bytes)) ||
      ((host.can_id & GS_CAN_ERR_FLAG) != 0U) ||
      ((frame.flags & (CAN_FRAME_FLAG_FD | CAN_FRAME_FLAG_RTR)) ==
       (CAN_FRAME_FLAG_FD | CAN_FRAME_FLAG_RTR)))
  {
    CAN_Tx_CountRejected(channel);
    return true;
  }
  (void)memcpy(frame.data, host.data, bytes);
  return CAN_Tx_Submit(channel, &frame, host.echo_id);
}
#endif

static void GS_App_ApplyControl(const GS_App_Control *ctrl)
{
  uint8_t sniffer_channel = GS_App_SnifferChannel(ctrl->channel);
  const char *name = channel_names[ctrl->channel];
  GS_USB_BitTiming timing;
  GS_USB_Mode mode;
  uint32_t tq;
  bool ok;

  if (ctrl->request == GS_USB_BREQ_MODE)
  {
    (void)memcpy(&mode, ctrl->data, sizeof(mode));
    if (mode.mode == GS_CAN_MODE_RESET)
    {
      CAN_Sniffer_StopChannel(sniffer_channel);
#if BA2_HYPERRAM_BUFFERS
      told[ctrl->channel].up = false;
#endif
#if BA2_CAN_TX
      CAN_Tx_SetSession(sniffer_channel, ctrl->session);
#endif
      Console_Printf("gs_usb ch%u (%s): stop\r\n",
                     (unsigned)ctrl->channel, name);
      return;
    }
#if GS_USB_FRAME_TIMES
    send_times[ctrl->channel] =
        (mode.flags & GS_CAN_MODE_HW_TIMESTAMP) != 0U;
#endif
    ok = CAN_Sniffer_StartChannelHost(
        sniffer_channel, (mode.flags & GS_CAN_MODE_FD) != 0U,
        (mode.flags & GS_CAN_MODE_LISTEN_ONLY) != 0U);
#if BA2_HYPERRAM_BUFFERS
    {
      GS_App_Told *t = &told[ctrl->channel];

      t->up = ok;
      t->bus_errors = (mode.flags & GS_CAN_MODE_BERR_REPORTING) != 0U;
      t->state = CAN_BUS_ACTIVE;
      t->lost = CAN_Sniffer_GetLostFrames(sniffer_channel);
      t->lost_to_tell = 0U;
    }
#endif
#if BA2_CAN_TX
    CAN_Tx_SetSession(sniffer_channel, ctrl->session);
#endif
    Console_Printf("gs_usb ch%u (%s): start %s %s %s\r\n",
                   (unsigned)ctrl->channel, name,
                   ((mode.flags & GS_CAN_MODE_LISTEN_ONLY) != 0U) ?
                       "listen-only" : "normal",
                   ((mode.flags & GS_CAN_MODE_FD) != 0U) ? "FD" : "classic",
                   ok ? "OK" : "FAIL");
    return;
  }

  (void)memcpy(&timing, ctrl->data, sizeof(timing));
  if (ctrl->request == GS_USB_BREQ_BITTIMING)
  {
    ok = CAN_Sniffer_SetBitTimingChannel(sniffer_channel, timing.prop_seg,
                                         timing.phase_seg1, timing.phase_seg2,
                                         timing.sjw, timing.brp);
  }
  else
  {
    ok = CAN_Sniffer_SetDataBitTimingChannel(sniffer_channel, timing.prop_seg,
                                             timing.phase_seg1,
                                             timing.phase_seg2,
                                             timing.sjw, timing.brp);
  }
  tq = 1U + timing.prop_seg + timing.phase_seg1 + timing.phase_seg2;
  Console_Printf("gs_usb ch%u (%s): %s brp=%lu tseg1=%lu tseg2=%lu sjw=%lu "
                 "-> %lu bit/s %s\r\n",
                 (unsigned)ctrl->channel, name,
                 (ctrl->request == GS_USB_BREQ_BITTIMING) ? "bittiming"
                                                          : "data bittiming",
                 (unsigned long)timing.brp,
                 (unsigned long)(timing.prop_seg + timing.phase_seg1),
                 (unsigned long)timing.phase_seg2,
                 (unsigned long)timing.sjw,
                 (unsigned long)((timing.brp != 0U) ?
                     CAN_Sniffer_GetKernelClockHz() / (timing.brp * tq) : 0U),
                 ok ? "OK" : "FAIL");
}

static void GS_App_ProcessControl(void)
{
  if (stop_all_requested != 0U)
  {
    stop_all_requested = 0U;
    CAN_Sniffer_StopAll();
#if BA2_CAN_TX
    for (uint8_t ch = 0U; ch < GS_APP_CHANNELS; ch++)
    {
      CAN_Tx_SetSession(GS_App_SnifferChannel(ch), stop_all_sessions[ch]);
    }
#endif
  }

  while (ctrl_tail != ctrl_head)
  {
    __DMB();
    GS_App_ApplyControl(&ctrl_queue[ctrl_tail % GS_APP_CTRL_QUEUE]);
    ctrl_tail++;
  }
}

static uint32_t GS_USB_EncodeCanId(const CAN_SnifferFrame *frame)
{
  uint32_t can_id;

  if ((frame->flags & CAN_FRAME_FLAG_EXTENDED) != 0U)
  {
    can_id = (frame->id & GS_CAN_EFF_MASK) | GS_CAN_EFF_FLAG;
  }
  else
  {
    can_id = frame->id & GS_CAN_SFF_MASK;
  }

  if ((frame->flags & CAN_FRAME_FLAG_RTR) != 0U)
  {
    can_id |= GS_CAN_RTR_FLAG;
  }
  return can_id;
}

bool GS_USB_App_IsConfigured(void)
{
  return hUsbDeviceHS.dev_state == USBD_STATE_CONFIGURED;
}

#if BA2_HYPERRAM_BUFFERS
void GS_USB_App_SendRecords(uint8_t *data, uint32_t bytes)
{
  uint32_t primask = __get_PRIMASK();

  __disable_irq();
  (void)USBD_GS_USB_SendRecords(&hUsbDeviceHS, data, bytes);
  if (primask == 0U)
  {
    __enable_irq();
  }
}
#endif

void GS_USB_App_Init(void)
{
  (void)memset(tx_frames, 0, sizeof(tx_frames));
  (void)memset(last_logged_frames, 0, sizeof(last_logged_frames));
  tx_fill_index = 0U;
  last_log_ms = HAL_GetTick();
  was_configured = 0U;
  Console_Printf("gs_usb      : SocketCAN, ch0 = J4%s, %s\r\n",
                 (GS_APP_CHANNELS > 1U) ? ", ch1 = J5" : "",
                 BA2_CAN_TX ? "can send" : "listen-only");
}

static void GS_App_Log(uint32_t now)
{
  GS_USB_PerfStats usb_stats;
  uint32_t frames[2] = { 0U, 0U };
  uint32_t ch;

  for (ch = 0U; ch < GS_APP_CHANNELS; ch++)
  {
    frames[ch] = CAN_Sniffer_GetChannelRxCount(GS_App_SnifferChannel((uint8_t)ch));
  }
  GS_USB_Stats_SnapshotAndReset(&usb_stats);

  Console_Printf("GSUSB j4fps=%lu j5fps=%lu hi=%lu drop=%lu "
                 "j4fifoLost=%lu j5fifoLost=%lu tx=%lu/%lu bytes=%lu idle=%lu "
                 "gap=%luus ctrlOvf=%lu\r\n",
                 (unsigned long)(frames[0] - last_logged_frames[0]),
                 (unsigned long)((GS_APP_CHANNELS > 1U) ?
                     (frames[1] - last_logged_frames[GS_APP_CHANNELS - 1U]) : 0U),
                 (unsigned long)CAN_CaptureBuffer_GetAndResetHighWater(),
                 (unsigned long)CAN_Sniffer_GetDroppedCount(),
                 (unsigned long)CAN_Sniffer_GetChannelFifoLostEvents(CAN_SNIFFER_CHANNEL_2),
                 (unsigned long)((GS_APP_CHANNELS > 1U) ?
                     CAN_Sniffer_GetChannelFifoLostEvents(CAN_SNIFFER_CHANNEL_1) : 0U),
                 (unsigned long)usb_stats.transfers_started,
                 (unsigned long)usb_stats.transfers_completed,
                 (unsigned long)usb_stats.bytes_completed,
                 (unsigned long)usb_stats.endpoint_idle_events,
                 (unsigned long)GS_USB_Stats_CyclesToMicroseconds(
                     usb_stats.max_completion_gap_cycles),
                 (unsigned long)ctrl_overflows);

#if BA2_CAN_TX
  for (ch = 0U; ch < GS_APP_CHANNELS; ch++)
  {
    CAN_TxStats stats;

    CAN_Tx_GetStats(GS_App_SnifferChannel((uint8_t)ch), &stats);
    Console_Printf("CANTX %s sent=%lu waiting=%lu rejected=%lu busOff=%lu\r\n",
                   channel_names[ch], (unsigned long)stats.sent,
                   (unsigned long)stats.waiting, (unsigned long)stats.rejected,
                   (unsigned long)stats.bus_off);
  }
#endif

  for (ch = 0U; ch < GS_APP_CHANNELS; ch++)
  {
    last_logged_frames[ch] = frames[ch];
  }
  last_log_ms = now;
}

#if BA2_HYPERRAM_BUFFERS
/* gs_usb channel -> index in the event records */
#define EVENT_INDEX(gs_channel) (1U - (gs_channel))

static void GS_App_StartError(uint8_t gs_channel, uint32_t can_id,
                              const CAN_EventRecord *event)
{
  (void)memset(&error_frame, 0, sizeof(error_frame));
  error_waits = true;
  error_frame.echo_id = GS_HOST_FRAME_ECHO_ID_RX;
  error_frame.can_id = GS_CAN_ERR_FLAG | GS_CAN_ERR_CNT | can_id;
  error_frame.can_dlc = GS_CAN_ERR_DLC;
  error_frame.channel = gs_channel;
  if (event != NULL)
  {
    error_frame.data[6] = event->tec;
    error_frame.data[7] = event->rec;
    error_time_us = (uint32_t)event->time_us;
  }
  else
  {
    error_time_us = CAN_Buffers_UsbMarker();
  }
}

/* Frames are missing here. No error class but only the counters, so that Linux
 * keeps the bus state; the flag makes it count an overrun. How many: data[2..5],
 * at least 1, python/ba2/channel.py reads it. */
static void GS_App_StartLossFrame(uint8_t gs_channel)
{
  GS_App_StartError(gs_channel, 0U, NULL);
  (void)memcpy(&error_frame.data[2], &told[gs_channel].lost_to_tell,
               sizeof(uint32_t));
  error_frame.flags = GS_CAN_FLAG_OVERFLOW;
  told[gs_channel].lost_to_tell = 0U;
}

static void GS_App_StartStateFrame(uint8_t gs_channel, CAN_BusState state,
                                   const CAN_EventRecord *event)
{
  CAN_BusState before = told[gs_channel].state;
  uint8_t bits = 0U;

  told[gs_channel].state = state;
  if (state == CAN_BUS_OFF)
  {
    GS_App_StartError(gs_channel, GS_CAN_ERR_BUSOFF, event);
    return;
  }
  if (before == CAN_BUS_OFF)
  {
    /* Linux takes this as error-active. */
    told[gs_channel].state = CAN_BUS_ACTIVE;
    GS_App_StartError(gs_channel, GS_CAN_ERR_RESTARTED, event);
    return;
  }
  GS_App_StartError(gs_channel, GS_CAN_ERR_CRTL, event);
  if (state == CAN_BUS_PASSIVE)
  {
    bits |= (event->tec >= 128U) ? GS_CAN_ERR_TX_PASSIVE : 0U;
    bits |= ((event->rec >= 128U) || (bits == 0U)) ? GS_CAN_ERR_RX_PASSIVE : 0U;
  }
  else if (state == CAN_BUS_WARNING)
  {
    bits |= (event->tec >= 96U) ? GS_CAN_ERR_TX_WARNING : 0U;
    bits |= ((event->rec >= 96U) || (bits == 0U)) ? GS_CAN_ERR_RX_WARNING : 0U;
  }
  else
  {
    bits = GS_CAN_ERR_ACTIVE;
  }
  error_frame.data[1] = bits;
}

static void GS_App_StartBusErrorFrame(uint8_t gs_channel,
                                      const CAN_EventRecord *event)
{
  uint32_t code = (event->psr & FDCAN_PSR_LEC) >> FDCAN_PSR_LEC_Pos;

  /* 7 = nothing new in the arbitration phase: the error was in the data. */
  if ((code == 0U) || (code == 7U))
  {
    code = (event->psr & FDCAN_PSR_DLEC) >> FDCAN_PSR_DLEC_Pos;
  }
  GS_App_StartError(gs_channel, GS_CAN_ERR_PROT | GS_CAN_ERR_BUSERROR, event);
  switch (code)
  {
    case 1U: error_frame.data[2] = GS_CAN_ERR_STUFF; break;
    case 2U: error_frame.data[2] = GS_CAN_ERR_FORM;  break;
    case 3U:
      error_frame.can_id |= GS_CAN_ERR_ACK;
      error_frame.data[2] = GS_CAN_ERR_TX;
      error_frame.data[3] = GS_CAN_ERR_ACK_SLOT;
      break;
    case 4U: error_frame.data[2] = GS_CAN_ERR_BIT1 | GS_CAN_ERR_TX; break;
    case 5U: error_frame.data[2] = GS_CAN_ERR_BIT0 | GS_CAN_ERR_TX; break;
    case 6U: error_frame.data[3] = GS_CAN_ERR_CRC_SEQUENCE; break;
    default: break;
  }
}

/* Makes the next error frame that is due at this place of the stream. An event
 * can give several; it is released when there is none left. */
static bool GS_App_ErrorFrameDue(const CAN_SnifferFrame *record)
{
  CAN_EventRecord event;
  uint32_t lost[2];

  if (error_waits)
  {
    return true;
  }
  if (CAN_Buffers_UsbTakeLoss(lost))
  {
    for (uint8_t ch = 0U; ch < GS_APP_CHANNELS; ch++)
    {
      told[ch].lost_to_tell += told[ch].up ? lost[EVENT_INDEX(ch)] : 0U;
    }
  }

  if ((record != NULL) && ((record->flags & CAN_FRAME_FLAG_EVENT) != 0U))
  {
    (void)memcpy(&event, record, sizeof(event));
    for (uint8_t ch = 0U; ch < GS_APP_CHANNELS; ch++)
    {
      GS_App_Told *t = &told[ch];
      uint32_t i = EVENT_INDEX(ch);

      /* Not from before the last start of the channel. */
      if (!t->up ||
          (event.starts[i] !=
           CAN_Sniffer_GetStarts(GS_App_SnifferChannel(ch))))
      {
        continue;
      }
      t->lost_to_tell += event.lost[i] - t->lost;
      t->lost = event.lost[i];
      if (t->lost_to_tell != 0U)
      {
        break;   /* first the gap, below */
      }
      if ((event.type == CAN_EVENT_BUS_ERROR) && t->bus_errors &&
          (((event.flags & CAN_FRAME_FLAG_CHANNEL_2) != 0U) == (ch == 0U)) &&
          (error_told_at != event.time_us))
      {
        error_told_at = event.time_us;
        GS_App_StartBusErrorFrame(ch, &event);
        return true;
      }
      if (((CAN_BusState)event.state[i] != t->state) &&
          (event.state[i] < (uint8_t)CAN_BUS_STOPPED))
      {
        GS_App_StartStateFrame(ch, (CAN_BusState)event.state[i], &event);
        return true;
      }
    }
  }

  for (uint8_t ch = 0U; ch < GS_APP_CHANNELS; ch++)
  {
    if (told[ch].up && (told[ch].lost_to_tell != 0U))
    {
      GS_App_StartLossFrame(ch);
      return true;
    }
  }
  return false;
}
#endif

/* Next frame for the PC: received, or the echo of one that was sent. Before
 * it, *error is set when an error frame comes first (error_frame). */
static const CAN_SnifferFrame *GS_App_NextFrame(uint32_t *echo_id, bool *error)
{
  *error = false;
#if BA2_CAN_TX
  for (;;)
  {
    const CAN_TxEcho *echo = CAN_Tx_PeekEcho();
    const CAN_SnifferFrame *frame;

    if (echo != NULL)
    {
      *echo_id = echo->echo_id;
      return &echo->frame;
    }
    frame = GS_APP_PEEK();
#if BA2_HYPERRAM_BUFFERS
    if (GS_App_ErrorFrameDue(frame))
    {
      *error = true;
      return NULL;
    }
    if ((frame != NULL) && ((frame->flags & CAN_FRAME_FLAG_EVENT) != 0U))
    {
      GS_APP_RELEASE();
      continue;
    }
#endif
    if (frame == NULL)
    {
      if (GS_APP_EMPTY() && CAN_Tx_StreamEmpty())
      {
        continue;
      }
      return NULL;
    }
    if ((frame->flags & CAN_FRAME_FLAG_TX) == 0U)
    {
      *echo_id = GS_HOST_FRAME_ECHO_ID_RX;
      return frame;
    }
    CAN_Tx_MarkerReached(frame);
    GS_APP_RELEASE();
  }
#else
  *echo_id = GS_HOST_FRAME_ECHO_ID_RX;
  for (;;)
  {
    const CAN_SnifferFrame *frame = GS_APP_PEEK();

#if BA2_HYPERRAM_BUFFERS
    if (GS_App_ErrorFrameDue(frame))
    {
      *error = true;
      return NULL;
    }
    if ((frame != NULL) && ((frame->flags & CAN_FRAME_FLAG_EVENT) != 0U))
    {
      GS_APP_RELEASE();
      continue;
    }
#endif
    return frame;
  }
#endif
}

#if GS_USB_FRAME_TIMES
/* Start of the frame that GS_App_NextFrame() has just returned, in us. */
static uint32_t GS_App_FrameTime(const CAN_SnifferFrame *frame)
{
#if BA2_CAN_TX
  if ((frame->flags & CAN_FRAME_FLAG_TX) != 0U)
  {
    return CAN_Tx_PeekEcho()->time_us;
  }
#endif
  return CAN_Buffers_UsbTime(frame);
}
#endif

static void GS_App_ReleaseFrame(const CAN_SnifferFrame *frame)
{
#if BA2_CAN_TX
  if ((frame->flags & CAN_FRAME_FLAG_TX) != 0U)
  {
    CAN_Tx_ReleaseEcho(CAN_Tx_PeekEcho());
    return;
  }
#else
  UNUSED(frame);
#endif
  GS_APP_RELEASE();
}

#if BA2_HYPERRAM_BUFFERS
static bool GS_App_SendError(GS_USB_HostFrame *tx_frame)
{
  uint32_t length = GS_USB_CLASSIC_HOST_FRAME_SIZE;

  (void)memcpy(tx_frame, &error_frame, length);
#if GS_USB_FRAME_TIMES
  if (send_times[error_frame.channel])
  {
    (void)memcpy((uint8_t *)tx_frame + length, &error_time_us,
                 sizeof(error_time_us));
    length += GS_USB_FRAME_TIME_SIZE;
  }
#endif
  if (USBD_GS_USB_Transmit(&hUsbDeviceHS, (uint8_t *)tx_frame, length) !=
      USBD_OK)
  {
    return false;
  }
  error_waits = false;
  return true;
}
#endif

void GS_USB_App_StoppedPoll(void)
{
#if BA2_HYPERRAM_BUFFERS
  for (uint8_t ch = 0U; ch < GS_APP_CHANNELS; ch++)
  {
    GS_USB_HostFrame *frame = &stopped_frames[ch].frame;
    uint32_t length = GS_USB_CLASSIC_HOST_FRAME_SIZE;

    if (!stopped)
    {
      tell_stopped[ch] = told[ch].up;
    }
    if (!tell_stopped[ch])
    {
      continue;
    }
    (void)memset(&stopped_frames[ch], 0, sizeof(stopped_frames[ch]));
    frame->echo_id = GS_HOST_FRAME_ECHO_ID_RX;
    frame->can_id = GS_CAN_ERR_FLAG | GS_CAN_ERR_BUSOFF | GS_CAN_ERR_CNT;
    frame->can_dlc = GS_CAN_ERR_DLC;
    frame->channel = ch;
    frame->data[0] = GS_CAN_ERR_BA2_STOPPED;
#if GS_USB_FRAME_TIMES
    if (send_times[ch])
    {
      uint32_t time_us = CAN_Buffers_UsbMarker();

      (void)memcpy((uint8_t *)frame + length, &time_us, sizeof(time_us));
      length += GS_USB_FRAME_TIME_SIZE;
    }
#endif
    /* Refused while frames from before wait for the PC. */
    if (USBD_GS_USB_Transmit(&hUsbDeviceHS, (uint8_t *)frame, length) ==
        USBD_OK)
    {
      tell_stopped[ch] = false;
    }
  }
  stopped = true;
#endif
}

/* The PC must have collected something within this time, while frames wait. */
#define USB_NOT_READ_S   5U
/* USB sends a start of frame every 125 us. */
#define USB_DEAD_S       4U
#define USB_AGAIN_MS     60000U

static void GS_App_CheckReading(void)
{
  static uint32_t last_completed;
  static uint32_t seconds;
  uint32_t completed = USBD_GS_USB_Completed();

  if ((was_configured == 0U) || GS_APP_EMPTY() || (completed != last_completed))
  {
    last_completed = completed;
    seconds = 0U;
    return;
  }
  seconds++;
  if (seconds == USB_NOT_READ_S)
  {
    FaultLog_Add(PART_USB, FAULT_USB_NOT_READ, ACTION_NONE, 0U, 0U);
  }
}

/* Connected but without a start of frame: the USB3300 or the USB part of the
 * MCU hangs. An unplugged or sleeping PC gives "suspended" instead. */
static void GS_App_CheckAlive(void)
{
  static uint32_t last_frame;
  static uint32_t seconds;
  static uint32_t restart_tick;
  static bool connect;
  const USB_OTG_DeviceTypeDef *device = (const USB_OTG_DeviceTypeDef *)
      ((uint32_t)hpcd_USB_OTG_HS.Instance + USB_OTG_DEVICE_BASE);
  uint32_t frame = device->DSTS & USB_OTG_DSTS_FNSOF;
  uint32_t now = HAL_GetTick();

  if (connect)
  {
    connect = false;
    (void)HAL_PCD_DevConnect(&hpcd_USB_OTG_HS);
  }
  if (!GS_USB_App_IsConfigured() || (frame != last_frame))
  {
    last_frame = frame;
    seconds = 0U;
    return;
  }
  seconds++;
  if (seconds < USB_DEAD_S)
  {
    return;
  }
  seconds = 0U;
  if (!BA2_PRODUCTION ||
      ((usb_restarts != 0U) && ((now - restart_tick) < USB_AGAIN_MS)))
  {
    FaultLog_Add(PART_USB, FAULT_USB_DEAD,
                 BA2_PRODUCTION ? ACTION_RESTARTED : ACTION_STOPPED,
                 usb_restarts, 0U);
    FaultLog_PartFailed(PART_USB, FAULT_USB_DEAD);
  }
  usb_restarts++;
  restart_tick = now;
  FaultLog_Add(PART_USB, FAULT_USB_DEAD, ACTION_PART_RESTARTED, usb_restarts,
               0U);
  /* The PC sees BA2 unplugged, and plugged in again a second later. */
  (void)HAL_PCD_DevDisconnect(&hpcd_USB_OTG_HS);
  hUsbDeviceHS.dev_state = USBD_STATE_DEFAULT;
  connect = true;
}

void GS_USB_App_Supervise(void)
{
  GS_App_CheckReading();
  GS_App_CheckAlive();
}

uint32_t GS_USB_App_Restarts(void)
{
  return usb_restarts;
}

void GS_USB_App_Task(void)
{
  const CAN_SnifferFrame *frame;
  uint32_t echo_id;
  uint32_t now = HAL_GetTick();
  /* Read once: the USB interrupt can change it at any moment. */
  bool configured = GS_USB_App_IsConfigured();

#if BA2_HYPERRAM_BUFFERS
  if ((was_configured == 0U) && configured)
  {
    /* Before its first request is applied: BA2 may be logging on its own. */
    CAN_Sniffer_StopAll();
    (void)memset(told, 0, sizeof(told));
    error_waits = false;
    CAN_Buffers_UsbStart();
  }
#endif

  GS_App_ProcessControl();

  if (!configured)
  {
    if (was_configured != 0U)
    {
      was_configured = 0U;
      CAN_Sniffer_StopAll();
#if BA2_HYPERRAM_BUFFERS
      (void)memset(told, 0, sizeof(told));
      error_waits = false;
      CAN_Buffers_UsbStop();
#endif
      Console_Printf("gs_usb disconnected\r\n");
    }
    return;
  }

  if (was_configured == 0U)
  {
    was_configured = 1U;
    last_log_ms = now;
    Console_Printf("gs_usb configured; %u CAN channel(s) available\r\n",
                   (unsigned)GS_APP_CHANNELS);
  }

#if BA2_CAN_TX
  USBD_GS_USB_RetryOut(&hUsbDeviceHS);
#endif
#if BA2_CAN_PLAYBACK
  USBD_GS_USB_PlayRoom(&hUsbDeviceHS);
#endif

#if BA2_TEST_USB_STALL_MS
  if ((now % 10000U) < (BA2_TEST_USB_STALL_MS))
  {
    if ((uint32_t)(now - last_log_ms) >= 1000U)
    {
      GS_App_Log(now);
    }
    return;
  }
#endif

  while (USBD_GS_USB_TxSlotsAvailable(&hUsbDeviceHS) != 0U)
  {
    GS_USB_HostFrame *tx_frame = &tx_frames[tx_fill_index].frame;
    uint32_t usb_length = GS_USB_CLASSIC_HOST_FRAME_SIZE;
    bool error;

    frame = GS_App_NextFrame(&echo_id, &error);
#if BA2_HYPERRAM_BUFFERS
    if (error)
    {
      if (!GS_App_SendError(tx_frame))
      {
        break;
      }
      tx_fill_index ^= 1U;
      continue;
    }
#endif
    if (frame == NULL)
    {
      break;
    }

    tx_frame->echo_id = echo_id;
    tx_frame->can_id = GS_USB_EncodeCanId(frame);
    tx_frame->can_dlc = frame->dlc & 0x0FU;
    tx_frame->channel =
        ((frame->flags & CAN_FRAME_FLAG_CHANNEL_2) != 0U) ? 0U : 1U;
    tx_frame->flags = 0U;
    tx_frame->reserved = 0U;

    if ((frame->flags & CAN_FRAME_FLAG_FD) != 0U)
    {
      tx_frame->flags |= GS_CAN_FLAG_FD;
      usb_length = GS_USB_FD_HOST_FRAME_SIZE;

      if ((frame->flags & CAN_FRAME_FLAG_BRS) != 0U)
      {
        tx_frame->flags |= GS_CAN_FLAG_BRS;
      }
      if ((frame->flags & CAN_FRAME_FLAG_ESI) != 0U)
      {
        tx_frame->flags |= GS_CAN_FLAG_ESI;
      }
    }

    if ((frame->flags & CAN_FRAME_FLAG_RTR) == 0U)
    {
      (void)memcpy(tx_frame->data, frame->data,
                   ((frame->flags & CAN_FRAME_FLAG_FD) != 0U) ? 64U : 8U);
    }
    else
    {
      (void)memset(tx_frame->data, 0, 8U);
    }

#if GS_USB_FRAME_TIMES
    if ((tx_frame->channel < GS_APP_CHANNELS) && send_times[tx_frame->channel])
    {
      uint32_t time_us = GS_App_FrameTime(frame);

      (void)memcpy((uint8_t *)tx_frame + usb_length, &time_us, sizeof(time_us));
      usb_length += GS_USB_FRAME_TIME_SIZE;
    }
#endif

    if (USBD_GS_USB_Transmit(&hUsbDeviceHS,
                             (uint8_t *)tx_frame,
                             usb_length) != USBD_OK)
    {
      break;
    }
    GS_App_ReleaseFrame(frame);
    tx_fill_index ^= 1U;
  }

  if ((uint32_t)(now - last_log_ms) >= 1000U)
  {
    GS_App_Log(now);
  }
}
