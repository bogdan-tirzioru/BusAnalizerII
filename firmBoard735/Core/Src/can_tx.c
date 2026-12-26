#include "can_tx.h"

#if BA2_CAN_TX

#include "can_buffers.h"
#include "can_sniffer.h"
#include "health.h"

#include <stddef.h>
#include <string.h>

#define RING_MASK      (CAN_TX_RING_SIZE - 1U)
#define ALL_TX_BUFFERS ((1UL << CAN_TX_HW_ELEMENTS) - 1UL)
/* Longest wait for a frame that is on the bus while the channel is stopped. */
#define STOP_WAIT_MS   3U
/* A frame that waits for longer goes into the error log. */
#define NOT_SENT_MS    1000U

_Static_assert((CAN_TX_RING_SIZE & RING_MASK) == 0U, "ring size: power of two");

typedef enum
{
  ENTRY_QUEUED = 0,
  ENTRY_LOADED,     /* in a transmit buffer of the FDCAN */
  ENTRY_SENT,       /* on the bus, echo to the PC open   */
  ENTRY_DROPPED     /* never sent, no echo               */
} EntryState;

typedef struct
{
  CAN_TxEcho echo;  /* first, see CAN_Tx_ReleaseEcho()   */
  uint32_t session;
  EntryState state;
} Entry;

/* Counters that run on, ring index = counter & RING_MASK:
 *   tail <= due <= done <= load <= head
 * tail: oldest without echo, due: echo may go out before this one,
 * done: next to be reported by the FDCAN, load: next for the FDCAN. */
typedef struct
{
  Entry ring[CAN_TX_RING_SIZE];
  volatile uint32_t head;          /* written by the USB interrupt */
  volatile uint32_t tail;
  uint32_t due;
  uint32_t done;
  uint32_t load;
  uint32_t loaded;                 /* entries in ENTRY_LOADED      */
  volatile uint32_t next_session;  /* written by the USB interrupt */
  uint32_t session;
  FDCAN_HandleTypeDef *hfdcan;     /* NULL: stopped or listen-only */
  FDCAN_TxEventFifoTypeDef event;  /* read, but not yet used       */
  bool have_event;
  bool bus_off;
  uint32_t bus_off_tick;
  uint32_t sent;
  volatile uint32_t rejected;
  uint32_t bus_off_count;
  uint32_t progress_tick;          /* last time a frame went out    */
  uint32_t progress_done;
  bool not_sent_logged;
} TxChannel;

static TxChannel tx[CAN_SNIFFER_CHANNEL_COUNT];

static TxChannel *GetChannel(uint8_t channel)
{
  return &tx[channel - CAN_SNIFFER_CHANNEL_1];
}

static Entry *GetEntry(TxChannel *ch, uint32_t n)
{
  return &ch->ring[n & RING_MASK];
}

/* ---- from the PC ------------------------------------------------------- */

uint32_t CAN_Tx_NewSession(uint8_t channel)
{
  return ++GetChannel(channel)->next_session;
}

bool CAN_Tx_Submit(uint8_t channel, const CAN_SnifferFrame *frame,
                   uint32_t echo_id)
{
  TxChannel *ch = GetChannel(channel);
  Entry *entry = GetEntry(ch, ch->head);

  if ((ch->head - ch->tail) >= CAN_TX_RING_SIZE)
  {
    return false;
  }
  entry->echo.echo_id = echo_id;
  entry->echo.frame = *frame;
  entry->session = ch->next_session;
  entry->state = ENTRY_QUEUED;
  __DMB();
  ch->head++;
  return true;
}

void CAN_Tx_SetSession(uint8_t channel, uint32_t session)
{
  TxChannel *ch = GetChannel(channel);

  if ((int32_t)(session - ch->session) > 0)
  {
    ch->session = session;
  }
}

/* ---- start and stop ---------------------------------------------------- */

/* A transmitter hears its own bits late, by the delay of the transceiver. In
 * the fast data phase the FDCAN has to measure that delay and compare later.
 * Same setting as the BA1 generator. The hardware offers it for data
 * prescalers 1 and 2 only; slower data rates don't need it. */
bool CAN_Tx_Prepare(FDCAN_HandleTypeDef *hfdcan)
{
  if (hfdcan->Init.FrameFormat != FDCAN_FRAME_FD_BRS)
  {
    return true;
  }
  if (hfdcan->Init.DataPrescaler > 2U)
  {
    return HAL_FDCAN_DisableTxDelayCompensation(hfdcan) == HAL_OK;
  }
  return (HAL_FDCAN_ConfigTxDelayCompensation(
              hfdcan,
              hfdcan->Init.DataPrescaler * hfdcan->Init.DataTimeSeg1,
              0U) == HAL_OK) &&
         (HAL_FDCAN_EnableTxDelayCompensation(hfdcan) == HAL_OK);
}

/* CCCR.INIT reads 1 for some clocks after it was cleared, and later it means
 * bus-off. */
static void WaitInitCleared(const FDCAN_HandleTypeDef *hfdcan)
{
  uint32_t start = HAL_GetTick();

  while (((hfdcan->Instance->CCCR & FDCAN_CCCR_INIT) != 0U) &&
         ((HAL_GetTick() - start) < 2U)) {}
}

void CAN_Tx_Started(uint8_t channel, FDCAN_HandleTypeDef *hfdcan)
{
  WaitInitCleared(hfdcan);
  GetChannel(channel)->hfdcan = hfdcan;
}

/* Let a frame that is on the bus finish: cutting it off would be a bus error
 * for all other nodes. */
void CAN_Tx_Stopping(uint8_t channel)
{
  TxChannel *ch = GetChannel(channel);
  uint32_t start = HAL_GetTick();

  if ((ch->hfdcan == NULL) || ch->bus_off)
  {
    return;
  }
  ch->hfdcan->Instance->TXBCR = ALL_TX_BUFFERS;
  while ((ch->hfdcan->Instance->TXBRP != 0U) &&
         ((HAL_GetTick() - start) < STOP_WAIT_MS)) {}
}

void CAN_Tx_Stopped(uint8_t channel)
{
  TxChannel *ch = GetChannel(channel);

  ch->hfdcan = NULL;
  ch->have_event = false;
  ch->bus_off = false;
  ch->loaded = 0U;
  /* The PC forgets its open frames too. Those behind load stay: they may
   * belong to a start that has not been carried out yet. */
  ch->done = ch->load;
  ch->due = ch->load;
  ch->tail = ch->load;
}

/* ---- to the FDCAN ------------------------------------------------------ */

static void SkipDropped(TxChannel *ch)
{
  while ((ch->done != ch->load) &&
         (GetEntry(ch, ch->done)->state == ENTRY_DROPPED))
  {
    ch->done++;
  }
}

static bool LoadFrame(TxChannel *ch, const CAN_SnifferFrame *frame)
{
  FDCAN_TxHeaderTypeDef header;
  uint8_t flags = frame->flags;

  (void)memset(&header, 0, sizeof(header));
  header.Identifier = frame->id;
  header.IdType = ((flags & CAN_FRAME_FLAG_EXTENDED) != 0U) ?
      FDCAN_EXTENDED_ID : FDCAN_STANDARD_ID;
  header.TxFrameType = ((flags & CAN_FRAME_FLAG_RTR) != 0U) ?
      FDCAN_REMOTE_FRAME : FDCAN_DATA_FRAME;
  header.DataLength = frame->dlc;
  header.ErrorStateIndicator = ((flags & CAN_FRAME_FLAG_ESI) != 0U) ?
      FDCAN_ESI_PASSIVE : FDCAN_ESI_ACTIVE;
  header.BitRateSwitch = ((flags & CAN_FRAME_FLAG_BRS) != 0U) ?
      FDCAN_BRS_ON : FDCAN_BRS_OFF;
  header.FDFormat = ((flags & CAN_FRAME_FLAG_FD) != 0U) ?
      FDCAN_FD_CAN : FDCAN_CLASSIC_CAN;
  header.TxEventFifoControl = FDCAN_STORE_TX_EVENTS;
  return HAL_FDCAN_AddMessageToTxFifoQ(ch->hfdcan, &header,
                                       frame->data) == HAL_OK;
}

static FaultLog_Part Part(const TxChannel *ch)
{
  return ((ch - tx) == (int32_t)(CAN_SNIFFER_CHANNEL_2 - CAN_SNIFFER_CHANNEL_1))
      ? PART_CAN_J4 : PART_CAN_J5;
}

/* Usually nobody is there to acknowledge. The frame stays in the controller,
 * which goes on trying; the PC and the log get to know. */
static void CheckProgress(TxChannel *ch)
{
  uint32_t now = HAL_GetTick();

  if ((ch->loaded == 0U) || (ch->done != ch->progress_done))
  {
    ch->progress_done = ch->done;
    ch->progress_tick = now;
    ch->not_sent_logged = false;
  }
  else if (!ch->not_sent_logged && ((now - ch->progress_tick) >= NOT_SENT_MS))
  {
    ch->not_sent_logged = true;
    FaultLog_Add(Part(ch), FAULT_NOT_SENT, ACTION_NONE, ch->head - ch->done, 0U);
  }
}

/* Bus-off: after 32 failed attempts in a row the FDCAN leaves the bus and sets
 * CCCR.INIT. Join again after a pause. Frames without a transmit event have
 * not been on the bus, so they are sent again, in the same order. */
static bool HandleBusOff(TxChannel *ch)
{
  uint32_t now = HAL_GetTick();

  if (!ch->bus_off)
  {
    if ((ch->hfdcan->Instance->CCCR & FDCAN_CCCR_INIT) == 0U)
    {
      return false;
    }
    ch->bus_off = true;
    ch->bus_off_tick = now;
    ch->bus_off_count++;
    FaultLog_Add(Part(ch), FAULT_BUS_OFF, ACTION_PART_RESTARTED,
                 ch->bus_off_count, 0U);
    return true;
  }
  if (((now - ch->bus_off_tick) < CAN_TX_BUSOFF_MS) || ch->have_event ||
      ((ch->hfdcan->Instance->TXEFS & FDCAN_TXEFS_EFFL) != 0U))
  {
    return true;
  }

  /* Stop and start clears the transmit buffers. */
  (void)HAL_FDCAN_Stop(ch->hfdcan);
  for (uint32_t n = ch->done; n != ch->load; n++)
  {
    if (GetEntry(ch, n)->state == ENTRY_LOADED)
    {
      GetEntry(ch, n)->state = ENTRY_QUEUED;
    }
  }
  ch->load = ch->done;
  ch->loaded = 0U;
  ch->bus_off_tick = now;
  if (HAL_FDCAN_Start(ch->hfdcan) != HAL_OK)
  {
    return true;
  }
  WaitInitCleared(ch->hfdcan);
  ch->bus_off = false;
  return false;
}

void CAN_Tx_Service(uint8_t channel)
{
  TxChannel *ch = GetChannel(channel);

  if (Health_IsRestarting())
  {
    return;   /* the controller leaves the bus, that is no bus-off */
  }
  CheckProgress(ch);
  if ((ch->hfdcan != NULL) && HandleBusOff(ch))
  {
    return;
  }

  while (ch->load != ch->head)
  {
    Entry *entry;
    int32_t age;

    __DMB();
    entry = GetEntry(ch, ch->load);
    age = (int32_t)(ch->session - entry->session);
    if (age < 0)
    {
      break;   /* its start comes with the next control request */
    }

    if (entry->state == ENTRY_DROPPED)
    {
      /* Rejected before a bus-off. */
    }
    else if ((age > 0) || (ch->hfdcan == NULL) || !Health_SendingAllowed() ||
             (((entry->echo.frame.flags & CAN_FRAME_FLAG_FD) != 0U) &&
              (ch->hfdcan->Init.FrameFormat != FDCAN_FRAME_FD_BRS)))
    {
      entry->state = ENTRY_DROPPED;
      if (age == 0)
      {
        CAN_Tx_CountRejected(channel);
      }
    }
    else
    {
      if ((ch->loaded >= CAN_TX_HW_ELEMENTS) ||
          !LoadFrame(ch, &entry->echo.frame))
      {
        break;
      }
      entry->state = ENTRY_LOADED;
      ch->loaded++;
    }
    ch->load++;
    SkipDropped(ch);
  }
}

/* ---- back from the FDCAN ----------------------------------------------- */

uint32_t CAN_Tx_SentWaiting(uint8_t channel)
{
  TxChannel *ch = GetChannel(channel);

  if (ch->loaded == 0U)
  {
    return 0U;
  }
  return (ch->have_event ? 1U : 0U) +
         ((ch->hfdcan->Instance->TXEFS & FDCAN_TXEFS_EFFL) >>
          FDCAN_TXEFS_EFFL_Pos);
}

void CAN_Tx_PushSent(uint8_t channel, uint32_t max, const uint16_t *before)
{
  TxChannel *ch = GetChannel(channel);

  while ((max != 0U) && (ch->loaded != 0U))
  {
    CAN_SnifferFrame *frame;
    CAN_SnifferFrame *slot;

    if (!ch->have_event)
    {
      if (((ch->hfdcan->Instance->TXEFS & FDCAN_TXEFS_EFFL) == 0U) ||
          (HAL_FDCAN_GetTxEvent(ch->hfdcan, &ch->event) != HAL_OK))
      {
        return;
      }
      ch->have_event = true;
    }
    if ((before != NULL) &&
        ((int16_t)((uint16_t)ch->event.TxTimestamp - *before) >= 0))
    {
      return;
    }

    /* The transmit FIFO keeps the order, so this is the oldest one. */
    ch->have_event = false;
    frame = &GetEntry(ch, ch->done)->echo.frame;
    frame->timestamp = (uint16_t)ch->event.TxTimestamp;
    GetEntry(ch, ch->done)->echo.time_us = CAN_Sniffer_FullTime(
        frame->timestamp, (uint32_t)CAN_Sniffer_GetTimeUs());
    GetEntry(ch, ch->done)->state = ENTRY_SENT;
    ch->done++;
    ch->loaded--;
    ch->sent++;
    SkipDropped(ch);
    max--;

    slot = CAN_CaptureBuffer_BeginPush();
    if (slot == NULL)
    {
      CAN_CaptureBuffer_RecordDrop();
      continue;
    }
    *slot = *frame;
#if BA2_HYPERRAM_BUFFERS
    CAN_Buffers_OnFrame(slot, CAN_CaptureBuffer_GetWriteSequence());
#endif
    CAN_CaptureBuffer_CommitPush();
  }
}

/* ---- echo to the PC ---------------------------------------------------- */

void CAN_Tx_MarkerReached(const CAN_SnifferFrame *marker)
{
  TxChannel *ch = GetChannel(
      ((marker->flags & CAN_FRAME_FLAG_CHANNEL_2) != 0U) ?
      CAN_SNIFFER_CHANNEL_2 : CAN_SNIFFER_CHANNEL_1);

  /* Not found: the channel was stopped in between. Found further on: the
   * records of the ones before were lost, their echoes are due as well. */
  for (uint32_t n = ch->due; n != ch->done; n++)
  {
    const Entry *entry = GetEntry(ch, n);

    if ((entry->state == ENTRY_SENT) &&
        (entry->echo.frame.id == marker->id) &&
        (entry->echo.frame.timestamp == marker->timestamp))
    {
      ch->due = n + 1U;
      return;
    }
  }
}

bool CAN_Tx_StreamEmpty(void)
{
  bool any = false;

  for (uint32_t i = 0U; i < CAN_SNIFFER_CHANNEL_COUNT; i++)
  {
    any = any || (tx[i].due != tx[i].done);
    tx[i].due = tx[i].done;
  }
  return any;
}

const CAN_TxEcho *CAN_Tx_PeekEcho(void)
{
  for (uint32_t i = 0U; i < CAN_SNIFFER_CHANNEL_COUNT; i++)
  {
    TxChannel *ch = &tx[i];

    while (ch->tail != ch->done)
    {
      Entry *entry = GetEntry(ch, ch->tail);

      if (entry->state == ENTRY_DROPPED)
      {
        if (ch->due == ch->tail)
        {
          ch->due++;
        }
        ch->tail++;
        continue;
      }
      if (ch->tail == ch->due)
      {
        break;
      }
      return &entry->echo;
    }
  }
  return NULL;
}

void CAN_Tx_ReleaseEcho(const CAN_TxEcho *echo)
{
  TxChannel *ch = GetChannel(
      ((echo->frame.flags & CAN_FRAME_FLAG_CHANNEL_2) != 0U) ?
      CAN_SNIFFER_CHANNEL_2 : CAN_SNIFFER_CHANNEL_1);

  __DMB();
  ch->tail++;
}

/* ---- counters ---------------------------------------------------------- */

/* Also called from the USB interrupt. */
void CAN_Tx_CountRejected(uint8_t channel)
{
  uint32_t primask = __get_PRIMASK();

  __disable_irq();
  GetChannel(channel)->rejected++;
  if (primask == 0U)
  {
    __enable_irq();
  }
}

void CAN_Tx_GetStats(uint8_t channel, CAN_TxStats *stats)
{
  const TxChannel *ch = GetChannel(channel);

  stats->sent = ch->sent;
  stats->rejected = ch->rejected;
  stats->bus_off = ch->bus_off_count;
  stats->waiting = ch->head - ch->done;
}

#endif /* BA2_CAN_TX */
