#include "can_sniffer.h"

#include "can_capture_buffer.h"
#include "can_play.h"
#include "can_tx.h"
#include "console.h"
#include "main.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#define RX_ELEMENT_STDID_MASK 0x1FFC0000U
#define RX_ELEMENT_EXTID_MASK 0x1FFFFFFFU
#define RX_ELEMENT_RTR_MASK   0x20000000U
#define RX_ELEMENT_XTD_MASK   0x40000000U
#define RX_ELEMENT_ESI_MASK   0x80000000U
#define RX_ELEMENT_TS_MASK    0x0000FFFFU
#define RX_ELEMENT_DLC_MASK   0x000F0000U
#define RX_ELEMENT_BRS_MASK   0x00100000U
#define RX_ELEMENT_FDF_MASK   0x00200000U

extern FDCAN_HandleTypeDef hfdcan3;

/*
 * Bit timing for an 80 MHz FDCAN kernel clock (PLL2Q), with the sample points
 * of the BA1 generator_CAN firmware.
 *   Nominal: prescaler 1, SP 87.5 %, SJW = SEG2
 *            1 Mbit/s = 80 tq (1 + 69 + 10), 500 kbit/s = 160 tq (1 + 139 + 20)
 *            These are the settings the rig uses through SocketCAN. With
 *            prescaler 5 and SJW 2, 0.12 % of the frames were lost at 1M/5M
 *            on 2026-12-23 (HW-016).
 *   Data   : 5 Mbit/s  = prescaler 1, 16 tq (1 + SEG1 + SEG2), SP from
 *            BA2_CAN_DATA_5M_SEG1 (generator: 1 + 12 + 3, SP 81.25 %)
 *            2 Mbit/s  = prescaler 2, 20 tq (1 + 15 + 4), SJW 4, SP 80 %
 */
#if (BA2_CAN_NOMINAL_BITRATE == 1000000U)
#define CAN_NOMINAL_SEG1 69U
#define CAN_NOMINAL_SEG2 10U
#elif (BA2_CAN_NOMINAL_BITRATE == 500000U)
#define CAN_NOMINAL_SEG1 139U
#define CAN_NOMINAL_SEG2 20U
#else
#error "BA2_CAN_NOMINAL_BITRATE must be 500000U or 1000000U"
#endif

#if (BA2_CAN_DATA_BITRATE == 5000000U)
/* Data sample point at 5 Mbit/s, set by BA2_CAN_DATA_5M_SEG1 (main.h):
 * 12 -> 1+12+3 = 81.25 % (generator default), 11 -> 75 %, 10 -> 68.75 %.
 * SEG2 fills the 16 tq bit and SJW follows SEG2. */
#define CAN_DATA_PRESCALER 1U
#define CAN_DATA_SEG1      (BA2_CAN_DATA_5M_SEG1)
#define CAN_DATA_SEG2      (15U - (BA2_CAN_DATA_5M_SEG1))
#define CAN_DATA_SJW       CAN_DATA_SEG2
#elif (BA2_CAN_DATA_BITRATE == 2000000U)
#define CAN_DATA_PRESCALER 2U
#define CAN_DATA_SJW       4U
#define CAN_DATA_SEG1      15U
#define CAN_DATA_SEG2      4U
#else
#error "BA2_CAN_DATA_BITRATE must be 2000000U or 5000000U"
#endif

/* Message RAM is 2560 words shared by all FDCANs. One 64-byte RX element is
 * 18 words, so 64 elements take 1152 words; FDCAN3 starts after FDCAN1's. */
#define CAN_RX_FIFO_ELEMENTS   64U
#define CAN1_MSG_RAM_OFFSET    0U
#define CAN2_MSG_RAM_OFFSET    1280U
#if BA2_CAN_TX
_Static_assert((CAN_RX_FIFO_ELEMENTS * 18U) + (CAN_TX_HW_ELEMENTS * 20U) <=
               CAN2_MSG_RAM_OFFSET, "message RAM of one channel");
#endif

#if BA2_ENABLE_CAN_ISO
extern FDCAN_HandleTypeDef hfdcan1;
#endif

typedef struct
{
  FDCAN_HandleTypeDef *hfdcan;
  bool enabled;
  bool started;
  uint8_t frame_channel_flag;
  uint32_t rx_count;
  uint32_t error_count;
  uint32_t bus_error_count;
  uint32_t errors_seen;        /* protocol errors since CEL was read      */
  uint32_t fifo_lost_events;
  uint32_t max_fifo_fill;
  uint32_t stress_expected_counter;
  uint8_t stress_have_counter;
#if BA2_HYPERRAM_BUFFERS
  uint32_t protocol_errors;
  uint32_t last_error_us;
  uint32_t lost;               /* since power-up, never reset             */
  uint32_t lost_reported;      /* the same, in the last event record      */
  uint32_t lost_logged;
  CAN_BusState state_reported;
  uint8_t starts;
  uint32_t last_check_us;
  bool check_state;            /* first look after a start                */
#endif
  uint32_t old_counters;       /* listen-only: left by the last session   */
  CAN_BusState state;
  uint8_t tec;
  uint8_t rec;
  /* Supervision */
  uint32_t last_frame_tick;
  bool any_frame;
  bool line_high;              /* seen since line_tick                    */
  bool was_stopped;            /* controller, at the last check           */
  bool stuck;
  uint32_t line_tick;
  uint32_t restarts;
} CAN_SnifferChannel;

static CAN_SnifferChannel channels[CAN_SNIFFER_CHANNEL_COUNT];
static uint8_t next_channel;
static uint32_t stress_consumed;
static uint32_t stress_sequence_errors;
static uint64_t capture_cycles;
static uint32_t capture_measured_frames;
static uint64_t time_offset_us;
#if BA2_HYPERRAM_BUFFERS
static uint64_t last_time_marker_us;
static bool have_time_marker;
#endif

#if BA2_CAN_TX
static uint8_t CAN_Sniffer_ChannelNumber(const CAN_SnifferChannel *ctx)
{
  return (uint8_t)(CAN_SNIFFER_CHANNEL_1 + (ctx - channels));
}
#endif

static CAN_SnifferChannel *CAN_Sniffer_GetChannel(uint8_t channel)
{
  if ((channel < CAN_SNIFFER_CHANNEL_1) ||
      (channel > CAN_SNIFFER_CHANNEL_2))
  {
    return NULL;
  }

  return &channels[channel - CAN_SNIFFER_CHANNEL_1];
}

static uint8_t CAN_DlcToLength(uint8_t dlc)
{
  static const uint8_t lengths[16] =
  {
    0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U,
    8U, 12U, 16U, 20U, 24U, 32U, 48U, 64U
  };

  return lengths[dlc & 0x0FU];
}

static bool CAN_Sniffer_ReadFifo0Direct(
    CAN_SnifferChannel *ctx,
    CAN_SnifferFrame *frame)
{
  uint32_t fifo_status;
  uint32_t get_index;
  volatile const uint32_t *element;
  uint32_t word0;
  uint32_t word1;
  uint8_t length;
  uint8_t stored_length;

  if ((ctx == NULL) || (frame == NULL))
  {
    return false;
  }

  fifo_status = ctx->hfdcan->Instance->RXF0S;
  if ((fifo_status & FDCAN_RXF0S_F0FL) == 0U)
  {
    return false;
  }

  get_index =
      (fifo_status & FDCAN_RXF0S_F0GI) >> FDCAN_RXF0S_F0GI_Pos;

  element = (volatile const uint32_t *)(uintptr_t)
      (ctx->hfdcan->msgRam.RxFIFO0SA +
       (get_index * ctx->hfdcan->Init.RxFifo0ElmtSize * 4U));

  word0 = element[0];
  word1 = element[1];
  frame->flags = ctx->frame_channel_flag;

  if ((word0 & RX_ELEMENT_XTD_MASK) != 0U)
  {
    frame->id = word0 & RX_ELEMENT_EXTID_MASK;
    frame->flags |= CAN_FRAME_FLAG_EXTENDED;
  }
  else
  {
    frame->id = (word0 & RX_ELEMENT_STDID_MASK) >> 18U;
  }

  if ((word0 & RX_ELEMENT_RTR_MASK) != 0U)
  {
    frame->flags |= CAN_FRAME_FLAG_RTR;
  }
  if ((word0 & RX_ELEMENT_ESI_MASK) != 0U)
  {
    frame->flags |= CAN_FRAME_FLAG_ESI;
  }
  if ((word1 & RX_ELEMENT_FDF_MASK) != 0U)
  {
    frame->flags |= CAN_FRAME_FLAG_FD;
  }
  if ((word1 & RX_ELEMENT_BRS_MASK) != 0U)
  {
    frame->flags |= CAN_FRAME_FLAG_BRS;
  }

  frame->timestamp = (uint16_t)(word1 & RX_ELEMENT_TS_MASK);
  frame->dlc = (uint8_t)((word1 & RX_ELEMENT_DLC_MASK) >> 16U);

  if ((frame->flags & CAN_FRAME_FLAG_RTR) != 0U)
  {
    length = 0U;
    stored_length = 0U;
  }
  else if ((frame->flags & CAN_FRAME_FLAG_FD) != 0U)
  {
    length = CAN_DlcToLength(frame->dlc);
    stored_length = sizeof(frame->data);
  }
  else
  {
    length = (frame->dlc <= 8U) ? frame->dlc : 8U;
    stored_length = 8U;
  }

  if (length != 0U)
  {
    (void)memcpy(frame->data, (const void *)&element[2], length);
  }
  if (length < stored_length)
  {
    (void)memset(&frame->data[length], 0, stored_length - length);
  }

  ctx->hfdcan->Instance->RXF0A = get_index;
  return true;
}

static void CAN_Sniffer_CycleCounter_Init(void)
{
  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->CYCCNT = 0U;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

/* The FDCANs can take their time stamps from TIM3 only. Their own counter
 * runs with the bit rate and is not usable for CAN FD frames. */
void CAN_Sniffer_StartTime(void)
{
  /* APB1 is divided by 2 or more, so the timer runs at twice PCLK1. */
  uint32_t timer_hz = 2U * HAL_RCC_GetPCLK1Freq();
  uint32_t tick;

  __HAL_RCC_TIM3_CLK_ENABLE();
  TIM3->CR1 = 0U;
  TIM3->PSC = (timer_hz / 1000000U) - 1U;
  TIM3->ARR = 0xFFFFU;
  TIM3->EGR = TIM_EGR_UG;
  TIM3->CR1 = TIM_CR1_CEN;

  /* Line the millisecond tick up with the timer. */
  tick = HAL_GetTick();
  while (HAL_GetTick() == tick) {}
  time_offset_us = 65536U +
      (uint16_t)((uint16_t)TIM3->CNT - (uint16_t)(HAL_GetTick() * 1000U));
}

/* HAL_GetTick() says which turn of the 16-bit timer it is. Both run from the
 * same clock, so they do not drift apart. Also called from the USB interrupt. */
uint64_t CAN_Sniffer_GetTimeUs(void)
{
  uint64_t estimate;
  uint16_t counter;

  estimate = ((uint64_t)HAL_GetTick() * 1000U) + time_offset_us;
  counter = (uint16_t)TIM3->CNT;
  return estimate + (int64_t)(int16_t)(counter - (uint16_t)estimate);
}

/* Re-initialise a generated FDCAN handle as a CAN FD+BRS listen-only
 * receiver with the generator's bit timing and a 64 x 64-byte RX FIFO0. */
static bool CAN_Sniffer_ConfigureChannel(CAN_SnifferChannel *ctx,
                                         uint32_t msg_ram_offset)
{
  FDCAN_HandleTypeDef *hfdcan = ctx->hfdcan;

  if (HAL_FDCAN_DeInit(hfdcan) != HAL_OK)
  {
    return false;
  }

  hfdcan->Init.FrameFormat = FDCAN_FRAME_FD_BRS;
  hfdcan->Init.Mode = FDCAN_MODE_BUS_MONITORING;
  hfdcan->Init.AutoRetransmission = DISABLE;
  hfdcan->Init.TransmitPause = DISABLE;
  hfdcan->Init.ProtocolException = DISABLE;
  hfdcan->Init.NominalPrescaler = 1U;
  hfdcan->Init.NominalSyncJumpWidth = CAN_NOMINAL_SEG2;
  hfdcan->Init.NominalTimeSeg1 = CAN_NOMINAL_SEG1;
  hfdcan->Init.NominalTimeSeg2 = CAN_NOMINAL_SEG2;
  hfdcan->Init.DataPrescaler = CAN_DATA_PRESCALER;
  hfdcan->Init.DataSyncJumpWidth = CAN_DATA_SJW;
  hfdcan->Init.DataTimeSeg1 = CAN_DATA_SEG1;
  hfdcan->Init.DataTimeSeg2 = CAN_DATA_SEG2;
  hfdcan->Init.MessageRAMOffset = msg_ram_offset;
  hfdcan->Init.StdFiltersNbr = 0U;
  hfdcan->Init.ExtFiltersNbr = 0U;
  hfdcan->Init.RxFifo0ElmtsNbr = CAN_RX_FIFO_ELEMENTS;
  hfdcan->Init.RxFifo0ElmtSize = FDCAN_DATA_BYTES_64;
  hfdcan->Init.RxFifo1ElmtsNbr = 0U;
  hfdcan->Init.RxFifo1ElmtSize = FDCAN_DATA_BYTES_8;
  hfdcan->Init.RxBuffersNbr = 0U;
  hfdcan->Init.RxBufferSize = FDCAN_DATA_BYTES_8;
  hfdcan->Init.TxBuffersNbr = 0U;
  hfdcan->Init.TxFifoQueueMode = FDCAN_TX_FIFO_OPERATION;
#if BA2_CAN_TX
  hfdcan->Init.TxEventsNbr = CAN_TX_HW_ELEMENTS;
  hfdcan->Init.TxFifoQueueElmtsNbr = CAN_TX_HW_ELEMENTS;
  hfdcan->Init.TxElmtSize = FDCAN_DATA_BYTES_64;
#else
  hfdcan->Init.TxEventsNbr = 0U;
  hfdcan->Init.TxFifoQueueElmtsNbr = 0U;
  hfdcan->Init.TxElmtSize = FDCAN_DATA_BYTES_8;
#endif

  return HAL_FDCAN_Init(hfdcan) == HAL_OK;
}

/* A line that is low for so long is not a frame: the longest has 13 ms at the
 * slowest bit rate, with recessive bits in it. */
#define STUCK_MS         100U

#define CAN_IR_PROTOCOL (FDCAN_IR_PEA | FDCAN_IR_PED)
#define CAN_IR_STATE    (FDCAN_IR_EP | FDCAN_IR_EW | FDCAN_IR_BO)

/* CEL counts only the errors that raise an error counter, for example not a
 * missing acknowledge while error passive. Clears CEL. */
static void CAN_Sniffer_CountErrors(CAN_SnifferChannel *ctx, uint32_t ecr)
{
  uint32_t cel = (ecr & FDCAN_ECR_CEL) >> FDCAN_ECR_CEL_Pos;

  ctx->bus_error_count += (cel > ctx->errors_seen) ? cel : ctx->errors_seen;
  ctx->errors_seen = 0U;
}

static bool CAN_Sniffer_StartChannel(CAN_SnifferChannel *ctx)
{
  if (!ctx->enabled)
  {
    return true;
  }

  ctx->hfdcan->Instance->IR = FDCAN_IR_RF0L | CAN_IR_PROTOCOL | CAN_IR_STATE;
  ctx->state = CAN_BUS_ACTIVE;
  ctx->tec = 0U;
  ctx->rec = 0U;
  /* While listening only, the counters keep what the last session left. */
  ctx->old_counters = (ctx->hfdcan->Init.Mode == FDCAN_MODE_BUS_MONITORING) ?
      (ctx->hfdcan->Instance->ECR & ~FDCAN_ECR_CEL) : 0U;
  ctx->errors_seen = 0U;
  ctx->stuck = false;
  ctx->line_high = false;
  ctx->line_tick = HAL_GetTick();
#if BA2_HYPERRAM_BUFFERS
  /* The PC may start to read now, so its first record must be a marker. */
  have_time_marker = false;
  ctx->state_reported = CAN_BUS_ACTIVE;
  ctx->starts++;
  ctx->check_state = true;
#endif

  ctx->started =
      (HAL_FDCAN_ConfigGlobalFilter(
          ctx->hfdcan,
          FDCAN_ACCEPT_IN_RX_FIFO0,
          FDCAN_ACCEPT_IN_RX_FIFO0,
          FDCAN_FILTER_REMOTE,
          FDCAN_FILTER_REMOTE) == HAL_OK) &&
      (HAL_FDCAN_ConfigTimestampCounter(
          ctx->hfdcan, FDCAN_TIMESTAMP_PRESC_1) == HAL_OK) &&
      (HAL_FDCAN_EnableTimestampCounter(
          ctx->hfdcan, FDCAN_TIMESTAMP_EXTERNAL) == HAL_OK) &&
      (HAL_FDCAN_Start(ctx->hfdcan) == HAL_OK);
  return ctx->started;
}

void CAN_Sniffer_Init(void)
{
  CAN_CaptureBuffer_Init();
  (void)memset(channels, 0, sizeof(channels));

#if BA2_ENABLE_CAN_ISO
  channels[0].hfdcan = &hfdcan1;
  channels[0].enabled = true;
#endif
  channels[0].frame_channel_flag = 0U;
  channels[1].hfdcan = &hfdcan3;
  channels[1].enabled = true;
  channels[1].frame_channel_flag = CAN_FRAME_FLAG_CHANNEL_2;

  next_channel = 0U;
  stress_consumed = 0U;
  stress_sequence_errors = 0U;
  capture_cycles = 0U;
  capture_measured_frames = 0U;
  CAN_Sniffer_CycleCounter_Init();

  Console_Printf("RAM buffer   : %lu frames / %lu bytes / shared CAN FD records\r\n",
                 (unsigned long)CAN_CAPTURE_CAPACITY,
                 (unsigned long)(CAN_CAPTURE_CAPACITY *
                                 sizeof(CAN_SnifferFrame)));
  Console_Printf("\r\n--- CAN FD SNIFFER ---\r\n");
  Console_Printf("CAN1 (J5)   : FDCAN1 isolated, %s\r\n",
                 channels[0].enabled ? "ON" : "OFF");
  Console_Printf("CAN2 (J4)   : FDCAN3 non-isolated, %s\r\n",
                 channels[1].enabled ? "ON" : "OFF");
#if BA2_CAN_TX
  Console_Printf("Mode        : set by the USB host, listen-only or normal\r\n");
#else
  Console_Printf("Mode        : BUS MONITORING (no ACK, no TX)\r\n");
#endif
  Console_Printf("Format      : CAN FD + BRS (classic frames also received)\r\n");
  Console_Printf("Nominal/data: %lu / %lu bit/s, FDCAN clock %lu Hz\r\n",
                 (unsigned long)BA2_CAN_NOMINAL_BITRATE,
                 (unsigned long)BA2_CAN_DATA_BITRATE,
                 (unsigned long)HAL_RCCEx_GetPeriphCLKFreq(RCC_PERIPHCLK_FDCAN));
  Console_Printf("STD/EXT/RTR : ACCEPT ALL\r\n");
  Console_Printf("RX FIFO0    : 64 x 64-byte elements per channel\r\n");
  Console_Printf("RX read path: DIRECT MESSAGE RAM -> ZERO-COPY SRAM\r\n");
#if BA2_CAN_TX
  Console_Printf("CAN TX      : ON, for channels not opened listen-only\r\n");
#else
  Console_Printf("CAN TX      : DISABLED ON BOTH CHANNELS\r\n");
#endif
  Console_Printf("--------------------\r\n");

  /* Do not let startup diagnostics fill the hardware FIFOs before polling. */
  Console_Flush();

  if ((channels[0].enabled &&
       !CAN_Sniffer_ConfigureChannel(&channels[0], CAN1_MSG_RAM_OFFSET)) ||
      (channels[1].enabled &&
       !CAN_Sniffer_ConfigureChannel(&channels[1], CAN2_MSG_RAM_OFFSET)))
  {
    Error_Handler();
  }

#if BA2_CAN_HOST_CONTROLLED
  /* gs_usb (SocketCAN): the host sets the bit timing and starts each
   * channel with "ip link set canX up"; until then both stay stopped. */
  Console_Printf("Start       : by the USB host (gs_usb / SocketCAN)\r\n");
#else
  if (!CAN_Sniffer_StartChannel(&channels[0]) ||
      !CAN_Sniffer_StartChannel(&channels[1]))
  {
    Error_Handler();
  }
#endif
}

#if BA2_HYPERRAM_BUFFERS
/* A disturbed bus gives thousands of errors: record one per millisecond. */
#define ERROR_EVENT_US   1000U
/* Time between looks at the error counters while they are not zero. */
#define STATE_CHECK_US   10000U
/* Frames that are being lost: tell it this often. */
#define LOSS_EVENT_US    2000U

static void CAN_Sniffer_SetState(CAN_SnifferChannel *ctx, uint32_t psr,
                                 uint32_t ecr)
{
  if ((ctx->old_counters != 0U) &&
      ((ecr & ~FDCAN_ECR_CEL) == ctx->old_counters))
  {
    return;   /* not about this session: the state stays active */
  }
  ctx->old_counters = 0U;
  ctx->state = ((psr & FDCAN_PSR_BO) != 0U) ? CAN_BUS_OFF :
               ((psr & FDCAN_PSR_EP) != 0U) ? CAN_BUS_PASSIVE :
               ((psr & FDCAN_PSR_EW) != 0U) ? CAN_BUS_WARNING : CAN_BUS_ACTIVE;
  /* While listening only, this is what an earlier session left. */
  ctx->tec = (ctx->hfdcan->Init.Mode == FDCAN_MODE_BUS_MONITORING) ? 0U :
      (uint8_t)((ecr & FDCAN_ECR_TEC) >> FDCAN_ECR_TEC_Pos);
  /* RP: the receive error counter is at 128 or more, REC has 7 bits. */
  ctx->rec = (uint8_t)(((ecr & FDCAN_ECR_REC) >> FDCAN_ECR_REC_Pos) |
                       (((ecr & FDCAN_ECR_RP) != 0U) ? 0x80U : 0U));
}

void CAN_Sniffer_FillEvent(CAN_EventRecord *event, uint32_t type,
                           uint8_t channel_flag)
{
  uint64_t now = CAN_Sniffer_GetTimeUs();

  (void)memset(event, 0, sizeof(*event));
  event->type = type;
  event->timestamp = (uint16_t)now;
  event->version = 2U;
  event->flags = CAN_FRAME_FLAG_EVENT | channel_flag;
  event->time_us = now;
  event->dropped = CAN_CaptureBuffer_GetDropped();
  event->fifo_lost[0] = channels[0].fifo_lost_events;
  event->fifo_lost[1] = channels[1].fifo_lost_events;
  for (uint32_t i = 0U; i < CAN_SNIFFER_CHANNEL_COUNT; i++)
  {
    const CAN_SnifferChannel *ctx = &channels[i];

    event->lost[i] = ctx->lost;
    event->state[i] = (uint8_t)(ctx->started ? ctx->state : CAN_BUS_STOPPED);
    event->starts[i] = ctx->starts;
    if (ctx->frame_channel_flag == channel_flag)
    {
      event->tec = ctx->tec;
      event->rec = ctx->rec;
    }
  }
}

bool CAN_Sniffer_PushEvent(uint32_t type, uint8_t channel_flag,
                           uint32_t psr, uint32_t ecr, uint32_t count)
{
  CAN_EventRecord event;
  CAN_SnifferFrame *slot = CAN_CaptureBuffer_BeginPush();

  if (slot == NULL)
  {
    return false;
  }
  CAN_Sniffer_FillEvent(&event, type, channel_flag);
  event.psr = psr;
  event.ecr = ecr;
  event.count = count;
  (void)memcpy(slot, &event, sizeof(event));
  CAN_CaptureBuffer_CommitPush();
  last_time_marker_us = event.time_us;
  have_time_marker = true;
  /* Every event tells the losses and states of both channels. */
  for (uint32_t i = 0U; i < CAN_SNIFFER_CHANNEL_COUNT; i++)
  {
    channels[i].lost_reported = event.lost[i];
    channels[i].state_reported = channels[i].state;
  }
  return true;
}

/* The frames only have 16-bit time stamps (65 ms). A marker with the full
 * time comes with the traffic often enough to tell which 65 ms it is. */
static void CAN_Sniffer_PushTimeMarker(void)
{
  if (!have_time_marker ||
      ((CAN_Sniffer_GetTimeUs() - last_time_marker_us) >=
       CAN_SNIFFER_MARKER_US))
  {
    (void)CAN_Sniffer_PushEvent(CAN_EVENT_TIME, 0U, 0U, 0U, 0U);
  }
}

/* Bus errors, changes of the bus state and lost frames go into the queue, at
 * their place between the frames. */
static void CAN_Sniffer_CheckBus(CAN_SnifferChannel *ctx)
{
  FDCAN_GlobalTypeDef *can = ctx->hfdcan->Instance;
  uint32_t flags = can->IR & (CAN_IR_PROTOCOL | CAN_IR_STATE);
  uint32_t now = (uint32_t)CAN_Sniffer_GetTimeUs();
  uint32_t psr = 0U;
  uint32_t ecr = 0U;
  bool error_event = false;

  if ((flags & CAN_IR_PROTOCOL) != 0U)
  {
    /* The flags come back until PSR is read, which sets the kind of the error
     * to "no change". So this kind means that the error is counted already. */
    psr = can->PSR;
    if (((psr & FDCAN_PSR_LEC) != FDCAN_PSR_LEC) ||
        ((psr & FDCAN_PSR_DLEC) != FDCAN_PSR_DLEC))
    {
      ctx->protocol_errors++;
      ctx->errors_seen++;
      error_event = (ctx->protocol_errors == 1U) ||
                    ((now - ctx->last_error_us) >= ERROR_EVENT_US);
    }
  }
  if (flags != 0U)
  {
    can->IR = flags;
  }

  /* Without an error only now and then, as long as the state is not normal. */
  if (error_event || ctx->check_state || ((flags & CAN_IR_STATE) != 0U) ||
      (((ctx->state != CAN_BUS_ACTIVE) || (ctx->tec != 0U) ||
        (ctx->rec != 0U)) &&
       ((now - ctx->last_check_us) >= STATE_CHECK_US)))
  {
    ctx->last_check_us = now;
    ctx->check_state = false;
    if ((flags & CAN_IR_PROTOCOL) == 0U)
    {
      uint32_t kind;

      psr = can->PSR;
      kind = psr & FDCAN_PSR_LEC;
      if ((kind != 0U) && (kind != FDCAN_PSR_LEC))
      {
        /* It came after the look at the flags. */
        ctx->protocol_errors++;
        ctx->errors_seen++;
      }
    }
    ecr = can->ECR;
    CAN_Sniffer_CountErrors(ctx, ecr);
    CAN_Sniffer_SetState(ctx, psr, ecr);
  }

  if (error_event)
  {
    uint32_t sequence = CAN_CaptureBuffer_GetWriteSequence();

    ctx->last_error_us = now;
    /* CEL is left out: reading ECR clears it, the total has it. */
    if (CAN_Sniffer_PushEvent(CAN_EVENT_BUS_ERROR, ctx->frame_channel_flag,
                              psr, ecr & ~FDCAN_ECR_CEL,
                              ctx->protocol_errors))
    {
      CAN_Buffers_OnBusError(ctx->frame_channel_flag, sequence);
    }
  }
  /* Again and again until there is room for it in the queue. */
  if ((ctx->state != ctx->state_reported) ||
      ((ctx->lost != ctx->lost_reported) &&
       ((now - (uint32_t)last_time_marker_us) >= LOSS_EVENT_US)))
  {
    (void)CAN_Sniffer_PushEvent(CAN_EVENT_STATE, ctx->frame_channel_flag,
                                psr, ecr & ~FDCAN_ECR_CEL,
                                ctx->protocol_errors);
  }
}
#endif /* BA2_HYPERRAM_BUFFERS */

static FaultLog_Part CAN_Sniffer_Part(const CAN_SnifferChannel *ctx)
{
  return (ctx->frame_channel_flag != 0U) ? PART_CAN_J4 : PART_CAN_J5;
}

/* Level of the receive line, the output of the transceiver. */
static bool CAN_Sniffer_LineHigh(const CAN_SnifferChannel *ctx)
{
  return (ctx->frame_channel_flag != 0U) ?
      ((GPIOF->IDR & GPIO_PIN_6) != 0U) : ((GPIOD->IDR & GPIO_PIN_0) != 0U);
}

static bool CAN_Sniffer_Restart(CAN_SnifferChannel *ctx)
{
  return (HAL_FDCAN_Stop(ctx->hfdcan) == HAL_OK) &&
         CAN_Sniffer_StartChannel(ctx);
}

/* What the bus errors do not show. A silent bus is not an error. */
static void CAN_Sniffer_Supervise(CAN_SnifferChannel *ctx)
{
  uint32_t now = HAL_GetTick();

  if (CAN_Sniffer_LineHigh(ctx))
  {
    ctx->line_high = true;
    ctx->stuck = false;
  }
  if ((now - ctx->line_tick) >= STUCK_MS)
  {
    if (!ctx->line_high && !ctx->stuck)
    {
      ctx->stuck = true;
      FaultLog_Add(CAN_Sniffer_Part(ctx), FAULT_BUS_STUCK, ACTION_NONE, 0U, 0U);
    }
    ctx->line_high = false;
    ctx->line_tick = now;

#if BA2_HYPERRAM_BUFFERS
    if (ctx->lost != ctx->lost_logged)
    {
      FaultLog_Add(CAN_Sniffer_Part(ctx), FAULT_FRAMES_LOST, ACTION_NONE,
                   ctx->lost - ctx->lost_logged,
                   (CAN_CaptureBuffer_GetCount() >= (CAN_CAPTURE_CAPACITY / 2U))
                       ? LOST_IN_QUEUE : LOST_IN_CONTROLLER);
      ctx->lost_logged = ctx->lost;
    }
#endif

    /* Only a controller that sends can be bus-off, can_tx.c handles that. */
    if (((ctx->hfdcan->Instance->CCCR & FDCAN_CCCR_INIT) == 0U) ||
        (ctx->hfdcan->Init.Mode != FDCAN_MODE_BUS_MONITORING) ||
        Health_IsRestarting())
    {
      ctx->was_stopped = false;
    }
    else if (!ctx->was_stopped)
    {
      ctx->was_stopped = true;   /* look again: it may be starting */
    }
    else
    {
      uint32_t cccr = ctx->hfdcan->Instance->CCCR;

#if BA2_PRODUCTION
      ctx->restarts++;
      FaultLog_Add(CAN_Sniffer_Part(ctx), FAULT_CONTROLLER,
                   ACTION_PART_RESTARTED, cccr, ctx->restarts);
      if (!CAN_Sniffer_Restart(ctx))
      {
        FaultLog_PartFailed(CAN_Sniffer_Part(ctx), FAULT_CONTROLLER);
      }
#else
      (void)CAN_Sniffer_Restart;
      FaultLog_Add(CAN_Sniffer_Part(ctx), FAULT_CONTROLLER, ACTION_STOPPED,
                   cccr, 0U);
      FaultLog_PartFailed(CAN_Sniffer_Part(ctx), FAULT_CONTROLLER);
#endif
    }
  }
}

#if BA2_CAN_TX
/* Time stamp of the oldest frame in the receive FIFO, which is not empty. */
static uint16_t CAN_Sniffer_PeekTimestamp(const CAN_SnifferChannel *ctx)
{
  uint32_t get_index = (ctx->hfdcan->Instance->RXF0S & FDCAN_RXF0S_F0GI) >>
      FDCAN_RXF0S_F0GI_Pos;
  volatile const uint32_t *element = (volatile const uint32_t *)(uintptr_t)
      (ctx->hfdcan->msgRam.RxFIFO0SA +
       (get_index * ctx->hfdcan->Init.RxFifo0ElmtSize * 4U));

  return (uint16_t)(element[1] & RX_ELEMENT_TS_MASK);
}
#endif

static void CAN_Sniffer_ProcessChannel(CAN_SnifferChannel *ctx)
{
  CAN_SnifferFrame discarded_frame;
  CAN_SnifferFrame *frame;
  uint32_t fifo_status;
  uint32_t fill;
  uint32_t frames_before;
  uint32_t cycle_start;
  uint32_t cycle_end;
  uint32_t frames_to_drain;
  bool buffer_full;
#if BA2_HYPERRAM_BUFFERS
  /* The lost frames came after those that are still in the FIFO. */
  uint32_t lost_behind = 0U;
#endif
#if BA2_CAN_TX
  uint8_t channel = CAN_Sniffer_ChannelNumber(ctx);
  uint32_t sent;
#endif

  if (!ctx->enabled || !ctx->started)
  {
    return;
  }
  CAN_Sniffer_Supervise(ctx);

#if BA2_CAN_TX
  /* Before the look at the receive FIFO: if that is empty, everything
   * received before these frames were sent has already been taken. */
  sent = CAN_Tx_SentWaiting(channel);
#endif

  fifo_status = ctx->hfdcan->Instance->RXF0S;
  fill = fifo_status & FDCAN_RXF0S_F0FL;
  if (fill > ctx->max_fifo_fill)
  {
    ctx->max_fifo_fill = fill;
  }

  if ((fifo_status & FDCAN_RXF0S_RF0L) != 0U)
  {
    ctx->fifo_lost_events++;
#if BA2_HYPERRAM_BUFFERS
    lost_behind = 1U;
#endif
    ctx->hfdcan->Instance->IR = FDCAN_IR_RF0L;
  }

  if (fill == 0U)
  {
#if BA2_HYPERRAM_BUFFERS
    ctx->lost += lost_behind;
#endif
#if BA2_CAN_TX
    if (sent != 0U)
    {
#if BA2_HYPERRAM_BUFFERS
      CAN_Sniffer_PushTimeMarker();
#endif
      CAN_Tx_PushSent(channel, sent, NULL);
    }
#endif
#if BA2_HYPERRAM_BUFFERS
    CAN_Sniffer_CheckBus(ctx);
#endif
    return;
  }

#if BA2_HYPERRAM_BUFFERS
  CAN_Sniffer_PushTimeMarker();
#endif

  /* Drain only the entry snapshot so a saturated bus cannot starve its peer. */
  frames_to_drain = fill;
  frames_before = ctx->rx_count;
  cycle_start = DWT->CYCCNT;

  while ((frames_to_drain != 0U) &&
         ((ctx->hfdcan->Instance->RXF0S & FDCAN_RXF0S_F0FL) != 0U))
  {
#if BA2_CAN_TX
    if (CAN_Tx_SentWaiting(channel) != 0U)
    {
      uint16_t start = CAN_Sniffer_PeekTimestamp(ctx);

      CAN_Tx_PushSent(channel, CAN_TX_HW_ELEMENTS, &start);
    }
#endif
    frame = CAN_CaptureBuffer_BeginPush();
    buffer_full = (frame == NULL);
    if (buffer_full)
    {
      frame = &discarded_frame;
    }

    if (!CAN_Sniffer_ReadFifo0Direct(ctx, frame))
    {
      ctx->error_count++;
      break;
    }

    ctx->rx_count++;
    if (buffer_full)
    {
      CAN_CaptureBuffer_RecordDrop();
#if BA2_HYPERRAM_BUFFERS
      ctx->lost++;
#endif
    }
    else
    {
#if BA2_HYPERRAM_BUFFERS
      CAN_Buffers_OnFrame(frame, CAN_CaptureBuffer_GetWriteSequence());
#endif
      CAN_CaptureBuffer_CommitPush();
    }

    frames_to_drain--;
  }

#if BA2_HYPERRAM_BUFFERS
  ctx->lost += lost_behind;
#endif

  cycle_end = DWT->CYCCNT;
  if (ctx->rx_count != frames_before)
  {
    capture_cycles += (uint32_t)(cycle_end - cycle_start);
    capture_measured_frames += ctx->rx_count - frames_before;
    ctx->last_frame_tick = HAL_GetTick();
    ctx->any_frame = true;
  }

#if BA2_HYPERRAM_BUFFERS
  CAN_Sniffer_CheckBus(ctx);
#endif
}

void CAN_Sniffer_Process(void)
{
  CAN_Sniffer_ProcessChannel(&channels[next_channel]);
  CAN_Sniffer_ProcessChannel(&channels[next_channel ^ 1U]);
  next_channel ^= 1U;
#if BA2_CAN_TX
  CAN_Tx_Service(CAN_SNIFFER_CHANNEL_1);
  CAN_Tx_Service(CAN_SNIFFER_CHANNEL_2);
#endif
#if BA2_CAN_PLAYBACK
  CAN_Play_Service();
#endif
}

uint32_t CAN_Sniffer_GetRxCount(void)
{
  return channels[0].rx_count + channels[1].rx_count;
}

uint32_t CAN_Sniffer_GetErrorCount(void)
{
  return channels[0].error_count + channels[1].error_count;
}

uint32_t CAN_Sniffer_GetChannelRxCount(uint8_t channel)
{
  CAN_SnifferChannel *ctx = CAN_Sniffer_GetChannel(channel);
  return (ctx != NULL) ? ctx->rx_count : 0U;
}

uint32_t CAN_Sniffer_GetChannelErrorCount(uint8_t channel)
{
  CAN_SnifferChannel *ctx = CAN_Sniffer_GetChannel(channel);
  return (ctx != NULL) ? ctx->error_count : 0U;
}

/* CAN protocol errors seen on the bus (stuff, form, CRC, ...). CEL clears on
 * read and saturates at 255, so call this at least once per second; the total
 * is a lower bound if more than 255 errors arrive between calls. */
uint32_t CAN_Sniffer_GetChannelBusErrorCount(uint8_t channel)
{
  CAN_SnifferChannel *ctx = CAN_Sniffer_GetChannel(channel);

  if ((ctx == NULL) || !ctx->enabled || (ctx->hfdcan == NULL))
  {
    return 0U;
  }

  CAN_Sniffer_CountErrors(ctx, ctx->hfdcan->Instance->ECR);
  return ctx->bus_error_count;
}

CAN_BusState CAN_Sniffer_GetBusState(uint8_t channel, uint8_t *tec,
                                     uint8_t *rec)
{
  const CAN_SnifferChannel *ctx = CAN_Sniffer_GetChannel(channel);

  if ((ctx == NULL) || !ctx->started)
  {
    *tec = 0U;
    *rec = 0U;
    return CAN_BUS_STOPPED;
  }
  *tec = ctx->tec;
  *rec = ctx->rec;
  return ctx->state;
}

#if BA2_HYPERRAM_BUFFERS
uint8_t CAN_Sniffer_GetStarts(uint8_t channel)
{
  const CAN_SnifferChannel *ctx = CAN_Sniffer_GetChannel(channel);

  return (ctx != NULL) ? ctx->starts : 0U;
}

uint32_t CAN_Sniffer_GetLostFrames(uint8_t channel)
{
  const CAN_SnifferChannel *ctx = CAN_Sniffer_GetChannel(channel);

  return (ctx != NULL) ? ctx->lost : 0U;
}
#endif

static uint32_t CAN_Sniffer_BitRate(uint32_t prescaler, uint32_t seg1,
                                    uint32_t seg2)
{
  uint32_t clocks = prescaler * (1U + seg1 + seg2);

  return (clocks != 0U) ? (CAN_Sniffer_GetKernelClockHz() / clocks) : 0U;
}

/* Also called from the USB interrupt: no register that changes by reading. */
void CAN_Sniffer_GetHealth(uint8_t channel, Health_Channel *health)
{
  const CAN_SnifferChannel *ctx = CAN_Sniffer_GetChannel(channel);
  const FDCAN_InitTypeDef *init;

  (void)memset(health, 0, sizeof(*health));
  health->state = (uint8_t)CAN_BUS_STOPPED;
  health->silent_ms = 0xFFFFFFFFU;
  if ((ctx == NULL) || !ctx->enabled || (ctx->hfdcan == NULL))
  {
    return;
  }
  init = &ctx->hfdcan->Init;
  health->available = 1U;
  health->started = ctx->started ? 1U : 0U;
  health->listen_only = (init->Mode == FDCAN_MODE_BUS_MONITORING) ? 1U : 0U;
  health->fd = (init->FrameFormat != FDCAN_FRAME_CLASSIC) ? 1U : 0U;
  health->state = (uint8_t)CAN_Sniffer_GetBusState(channel, &health->tec,
                                                   &health->rec);
  health->stuck = (ctx->started && ctx->stuck) ? 1U : 0U;
  health->bitrate = CAN_Sniffer_BitRate(
      init->NominalPrescaler, init->NominalTimeSeg1, init->NominalTimeSeg2);
  health->data_bitrate = (health->fd != 0U) ? CAN_Sniffer_BitRate(
      init->DataPrescaler, init->DataTimeSeg1, init->DataTimeSeg2) : 0U;
  health->received = ctx->rx_count;
  health->bus_errors = ctx->bus_error_count;
  health->restarts = ctx->restarts;
  if (ctx->any_frame)
  {
    health->silent_ms = HAL_GetTick() - ctx->last_frame_tick;
  }
#if BA2_HYPERRAM_BUFFERS
  health->lost = ctx->lost +
      CAN_Buffers_UsbLostFrames((uint8_t)(ctx - channels));
#else
  health->lost = ctx->fifo_lost_events;
#endif
#if BA2_CAN_TX
  {
    CAN_TxStats stats;

    CAN_Tx_GetStats(channel, &stats);
    health->sent = stats.sent;
    health->waiting = stats.waiting;
    health->rejected = stats.rejected;
    health->bus_offs = stats.bus_off;
  }
#endif
}

uint32_t CAN_Sniffer_GetBufferedCount(void)
{
  return CAN_CaptureBuffer_GetCount();
}

uint32_t CAN_Sniffer_GetDroppedCount(void)
{
  return CAN_CaptureBuffer_GetDropped();
}

void CAN_Sniffer_DumpBufferedFrames(uint32_t count)
{
  CAN_SnifferFrame frame;

  for (uint32_t n = 0U; n < count; n++)
  {
    if (!CAN_CaptureBuffer_Pop(&frame))
    {
      break;
    }

    Console_Printf(
        "RAM[%lu] CAN%u ID=%08lX DLC=%u FLAGS=%02X TS=%u "
        "DATA=%02X %02X %02X %02X %02X %02X %02X %02X\r\n",
        (unsigned long)n,
        ((frame.flags & CAN_FRAME_FLAG_CHANNEL_2) != 0U) ? 2U : 1U,
        (unsigned long)frame.id,
        frame.dlc,
        frame.flags,
        frame.timestamp,
        frame.data[0], frame.data[1], frame.data[2], frame.data[3],
        frame.data[4], frame.data[5], frame.data[6], frame.data[7]);
  }
}

uint32_t CAN_Sniffer_GetFifoLostEvents(void)
{
  return channels[0].fifo_lost_events + channels[1].fifo_lost_events;
}

uint32_t CAN_Sniffer_GetMaxFifoFill(void)
{
  return (channels[0].max_fifo_fill >= channels[1].max_fifo_fill) ?
      channels[0].max_fifo_fill : channels[1].max_fifo_fill;
}

uint32_t CAN_Sniffer_GetChannelFifoLostEvents(uint8_t channel)
{
  CAN_SnifferChannel *ctx = CAN_Sniffer_GetChannel(channel);
  return (ctx != NULL) ? ctx->fifo_lost_events : 0U;
}

uint32_t CAN_Sniffer_GetChannelMaxFifoFill(uint8_t channel)
{
  CAN_SnifferChannel *ctx = CAN_Sniffer_GetChannel(channel);
  return (ctx != NULL) ? ctx->max_fifo_fill : 0U;
}

void CAN_Sniffer_StressConsume(void)
{
  CAN_SnifferFrame frame;

  while (CAN_CaptureBuffer_Pop(&frame))
  {
    uint8_t channel =
        ((frame.flags & CAN_FRAME_FLAG_CHANNEL_2) != 0U) ?
        CAN_SNIFFER_CHANNEL_2 : CAN_SNIFFER_CHANNEL_1;
    CAN_SnifferChannel *ctx = CAN_Sniffer_GetChannel(channel);
    uint32_t counter =
        ((uint32_t)frame.data[0]) |
        ((uint32_t)frame.data[1] << 8) |
        ((uint32_t)frame.data[2] << 16) |
        ((uint32_t)frame.data[3] << 24);

    if (ctx->stress_have_counter == 0U)
    {
      ctx->stress_expected_counter = counter;
      ctx->stress_have_counter = 1U;
    }

    if (counter != ctx->stress_expected_counter)
    {
      stress_sequence_errors++;
      ctx->stress_expected_counter = counter;
    }

    ctx->stress_expected_counter++;
    stress_consumed++;
  }
}

uint32_t CAN_Sniffer_GetSequenceErrors(void)
{
  return stress_sequence_errors;
}

uint32_t CAN_Sniffer_GetConsumedCount(void)
{
  return stress_consumed;
}

uint64_t CAN_Sniffer_GetCaptureCycles(void)
{
  return capture_cycles;
}

uint32_t CAN_Sniffer_GetMeasuredFrames(void)
{
  return capture_measured_frames;
}

/* ---------------------------------------------------------------------------
 * Runtime control for the gs_usb (SocketCAN) host interface, ported from
 * BA1 USB_test. Channels are numbered as above (CAN_SNIFFER_CHANNEL_1/_2).
 * Every call stops the channel first; CAN_Sniffer_StartChannelHost()
 * restarts it. Linux "listen-only on" gives bus-monitoring mode (no ACK, no
 * TX); normal mode exists only with BA2_ENABLE_CAN_TX.
 * ------------------------------------------------------------------------- */

static bool CAN_Sniffer_StopHardware(CAN_SnifferChannel *ctx)
{
  if (ctx->started)
  {
#if BA2_CAN_TX
    CAN_Tx_Stopping(CAN_Sniffer_ChannelNumber(ctx));
#endif
    if (HAL_FDCAN_Stop(ctx->hfdcan) != HAL_OK)
    {
      return false;
    }
    ctx->started = false;
#if BA2_CAN_TX
    CAN_Tx_Stopped(CAN_Sniffer_ChannelNumber(ctx));
#endif
  }
  return true;
}

static CAN_SnifferChannel *CAN_Sniffer_GetEnabledChannel(uint8_t channel)
{
  CAN_SnifferChannel *ctx = CAN_Sniffer_GetChannel(channel);

  return ((ctx != NULL) && ctx->enabled) ? ctx : NULL;
}

bool CAN_Sniffer_IsChannelAvailable(uint8_t channel)
{
  return CAN_Sniffer_GetEnabledChannel(channel) != NULL;
}

bool CAN_Sniffer_IsChannelStarted(uint8_t channel)
{
  CAN_SnifferChannel *ctx = CAN_Sniffer_GetEnabledChannel(channel);

  return (ctx != NULL) && ctx->started;
}

uint32_t CAN_Sniffer_GetKernelClockHz(void)
{
  return HAL_RCCEx_GetPeriphCLKFreq(RCC_PERIPHCLK_FDCAN);
}

bool CAN_Sniffer_SetBitTimingChannel(uint8_t channel,
                                     uint32_t prop_seg,
                                     uint32_t phase_seg1,
                                     uint32_t phase_seg2,
                                     uint32_t sjw,
                                     uint32_t brp)
{
  CAN_SnifferChannel *ctx = CAN_Sniffer_GetEnabledChannel(channel);
  uint32_t time_seg1 = prop_seg + phase_seg1;

  if ((ctx == NULL) ||
      (prop_seg > 256U) || (phase_seg1 > 256U) ||
      (time_seg1 < 1U) || (time_seg1 > 256U) ||
      (phase_seg2 < 1U) || (phase_seg2 > 128U) ||
      (sjw < 1U) || (sjw > 128U) || (sjw > phase_seg2) ||
      (brp < 1U) || (brp > 512U) ||
      !CAN_Sniffer_StopHardware(ctx))
  {
    return false;
  }

  ctx->hfdcan->Init.NominalPrescaler = brp;
  ctx->hfdcan->Init.NominalSyncJumpWidth = sjw;
  ctx->hfdcan->Init.NominalTimeSeg1 = time_seg1;
  ctx->hfdcan->Init.NominalTimeSeg2 = phase_seg2;
  return HAL_FDCAN_Init(ctx->hfdcan) == HAL_OK;
}

bool CAN_Sniffer_SetDataBitTimingChannel(uint8_t channel,
                                         uint32_t prop_seg,
                                         uint32_t phase_seg1,
                                         uint32_t phase_seg2,
                                         uint32_t sjw,
                                         uint32_t brp)
{
  CAN_SnifferChannel *ctx = CAN_Sniffer_GetEnabledChannel(channel);
  uint32_t time_seg1 = prop_seg + phase_seg1;

  if ((ctx == NULL) ||
      (prop_seg > 32U) || (phase_seg1 > 32U) ||
      (time_seg1 < 1U) || (time_seg1 > 32U) ||
      (phase_seg2 < 1U) || (phase_seg2 > 16U) ||
      (sjw < 1U) || (sjw > 16U) || (sjw > phase_seg2) ||
      (brp < 1U) || (brp > 32U) ||
      !CAN_Sniffer_StopHardware(ctx))
  {
    return false;
  }

  ctx->hfdcan->Init.DataPrescaler = brp;
  ctx->hfdcan->Init.DataSyncJumpWidth = sjw;
  ctx->hfdcan->Init.DataTimeSeg1 = time_seg1;
  ctx->hfdcan->Init.DataTimeSeg2 = phase_seg2;
  return HAL_FDCAN_Init(ctx->hfdcan) == HAL_OK;
}

/* Only a reset of all FDCANs clears the error counters, so this waits for a
 * start at which the other channel is off. The caller initialises after it. */
static void CAN_Sniffer_ClearErrorCounters(const CAN_SnifferChannel *ctx)
{
  if (!channels[0].started && !channels[1].started &&
      ((ctx->hfdcan->Instance->ECR & ~FDCAN_ECR_CEL) != 0U))
  {
    __HAL_RCC_FDCAN_FORCE_RESET();
    __HAL_RCC_FDCAN_RELEASE_RESET();
  }
}

bool CAN_Sniffer_StartChannelHost(uint8_t channel, bool can_fd,
                                  bool listen_only)
{
  CAN_SnifferChannel *ctx = CAN_Sniffer_GetEnabledChannel(channel);

#if !BA2_CAN_TX
  if (!listen_only)
  {
    return false;
  }
#endif
  if ((ctx == NULL) || !CAN_Sniffer_StopHardware(ctx))
  {
    return false;
  }

  ctx->fifo_lost_events = 0U;
  ctx->max_fifo_fill = 0U;
  ctx->hfdcan->Init.FrameFormat =
      can_fd ? FDCAN_FRAME_FD_BRS : FDCAN_FRAME_CLASSIC;
  ctx->hfdcan->Init.Mode =
      listen_only ? FDCAN_MODE_BUS_MONITORING : FDCAN_MODE_NORMAL;
  ctx->hfdcan->Init.AutoRetransmission = listen_only ? DISABLE : ENABLE;

  CAN_Sniffer_ClearErrorCounters(ctx);
  if (HAL_FDCAN_Init(ctx->hfdcan) != HAL_OK)
  {
    return false;
  }
#if BA2_CAN_TX
  if (!listen_only)
  {
    if (!CAN_Tx_Prepare(ctx->hfdcan) || !CAN_Sniffer_StartChannel(ctx))
    {
      return false;
    }
    CAN_Tx_Started(channel, ctx->hfdcan);
    return true;
  }
#endif
  return CAN_Sniffer_StartChannel(ctx);
}

void CAN_Sniffer_StopChannel(uint8_t channel)
{
  CAN_SnifferChannel *ctx = CAN_Sniffer_GetEnabledChannel(channel);

  if (ctx != NULL)
  {
    (void)CAN_Sniffer_StopHardware(ctx);
  }
#if BA2_HYPERRAM_BUFFERS
  if (!channels[0].started && !channels[1].started)
  {
    /* The PC reads nothing now; old frames must not wait for its next start. */
    CAN_Buffers_UsbFlush();
  }
#endif
}

void CAN_Sniffer_StopAll(void)
{
  CAN_Sniffer_StopChannel(CAN_SNIFFER_CHANNEL_1);
  CAN_Sniffer_StopChannel(CAN_SNIFFER_CHANNEL_2);
#if !BA2_HYPERRAM_BUFFERS
  CAN_CaptureBuffer_Clear();
#endif
}

bool CAN_Sniffer_StartDefault(void)
{
  CAN_Sniffer_StopAll();
  if ((channels[0].enabled &&
       !CAN_Sniffer_ConfigureChannel(&channels[0], CAN1_MSG_RAM_OFFSET)) ||
      (channels[1].enabled &&
       !CAN_Sniffer_ConfigureChannel(&channels[1], CAN2_MSG_RAM_OFFSET)))
  {
    return false;
  }
  return CAN_Sniffer_StartChannel(&channels[0]) &&
         CAN_Sniffer_StartChannel(&channels[1]);
}
