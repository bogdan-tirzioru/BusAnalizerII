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
#include "usb_device.h"
#include "usbd_gs_usb.h"

#include <string.h>

extern USBD_HandleTypeDef hUsbDeviceHS;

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
  }
  else if ((request != GS_USB_BREQ_BITTIMING) &&
           (request != GS_USB_BREQ_DATA_BITTIMING))
  {
    return false;
  }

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

/* Next frame for the PC: received, or the echo of one that was sent. */
static const CAN_SnifferFrame *GS_App_NextFrame(uint32_t *echo_id)
{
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
  return GS_APP_PEEK();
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

  while ((USBD_GS_USB_TxSlotsAvailable(&hUsbDeviceHS) != 0U) &&
         ((frame = GS_App_NextFrame(&echo_id)) != NULL))
  {
    GS_USB_HostFrame *tx_frame = &tx_frames[tx_fill_index].frame;
    uint32_t usb_length = GS_USB_CLASSIC_HOST_FRAME_SIZE;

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
