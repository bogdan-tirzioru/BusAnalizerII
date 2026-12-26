#include "can_play.h"

#if BA2_CAN_PLAYBACK

#include "can_buffers.h"
#include "can_sniffer.h"
#include "can_tx.h"
#include "console.h"
#include "health.h"

#include <stddef.h>
#include <string.h>

/* The debug build is not optimised, this code must be fast in it too. */
#pragma GCC optimize ("O2")

#define DTCM_SCRATCH __attribute__((section(".dtcm_scratch"), aligned(32)))

#define BLOCK_RECORDS     CAN_PLAY_BLOCK_RECORDS
#define RAM_BLOCKS        CAN_BUFFERS_PLAY_BLOCKS
/* Blocks in the internal RAM, on the way in and on the way out. */
#define IN_BLOCKS         4U
#define OUT_BLOCKS        8U
#define QUEUE_SIZE        512U
#define QUEUE_MASK        (QUEUE_SIZE - 1U)
_Static_assert((OUT_BLOCKS * BLOCK_RECORDS) <= QUEUE_SIZE, "queue size");

/* Frames written into transmit buffers before they are due. */
#define PRELOAD           2U
/* The interrupt comes this long before a frame is due and waits for the exact
 * microsecond: longer than other code keeps interrupts off. */
#define EARLY_US          5U
/* From the start command to the time 0 of the playback. */
#define START_US          30U
/* TIM3 has 16 bits, so a long pause is slept through in parts. */
#define SLEEP_US          20000U
/* All transmit buffers are in use: look again after this time. */
#define RETRY_US          20U
/* A frame of the PC needs this much time before the next played one. */
#define PC_FRAME_US       40U
#define PC_FRAMES         2U
/* Frames in the controller get this long to go out after a stop. */
#define STOP_MS           50U
/* The PC has not refilled the empty RAM for so long. */
#define EMPTY_MS          1000U
#define DEFAULT_LATE_US   100000U

#define NO_CHANNEL        255U
/* Of a packet, behind its checksum. */
#define SUM_WORDS         ((sizeof(CAN_PlayPacket) - \
                            offsetof(CAN_PlayPacket, records)) / 4U)

typedef struct
{
  uint16_t queue[QUEUE_SIZE];      /* records of this channel in the stage */
  /* Count on: acked <= evented <= released <= head */
  volatile uint32_t head;          /* main loop                            */
  volatile uint32_t released;      /* interrupt: requested                 */
  volatile uint32_t evented;       /* sent by the controller               */
  volatile uint32_t acked;         /* main loop: in the capture queue      */
  uint32_t preloaded;              /* behind released, in transmit buffers */
  uint32_t slot;                   /* transmit buffer of released          */
  uint64_t due;                    /* of released, when preloaded != 0     */
  bool waited;                     /* there was no free transmit buffer    */
  FDCAN_HandleTypeDef *hfdcan;
  uint64_t last_sent_us;
  CAN_PlayChannelStatus stats;
} PlayChannel;

static PlayChannel channels[CAN_SNIFFER_CHANNEL_COUNT];

static struct
{
  volatile CAN_PlayState state;
  CAN_PlayConfig config;
  volatile uint8_t reason;
  uint8_t reason_channel;
  uint32_t detail;
  uint64_t start_us;
  volatile uint32_t accepted;      /* records from the PC                  */
  volatile uint32_t copied_in;     /* blocks                               */
  volatile uint32_t copied_out;
  uint32_t freed;                  /* blocks of the stage                  */
  uint32_t left[OUT_BLOCKS];       /* records not yet acked                */
  volatile bool held;              /* the endpoint waits for room          */
  uint32_t least;
  uint32_t stop_tick;
  uint32_t empty_tick;
  bool ran_empty;                  /* nothing in the HyperRAM             */
  bool restarted;
} play;

static struct
{
  volatile bool prepare;
  volatile bool stop;
  CAN_PlayConfig config;
} request;

static CAN_PlayRecord in_stage[IN_BLOCKS][BLOCK_RECORDS] DTCM_SCRATCH;
static CAN_PlayRecord out_stage[OUT_BLOCKS * BLOCK_RECORDS] DTCM_SCRATCH;
static uint32_t sums[RAM_BLOCKS] DTCM_SCRATCH;

static PlayChannel *GetChannel(uint8_t channel)
{
  return &channels[channel - CAN_SNIFFER_CHANNEL_1];
}

static uint8_t Number(const PlayChannel *ch)
{
  return (uint8_t)(CAN_SNIFFER_CHANNEL_1 + (ch - channels));
}

/* As the PC counts them: 0 = J4. */
static uint8_t PcNumber(const PlayChannel *ch)
{
  return (Number(ch) == CAN_SNIFFER_CHANNEL_2) ? 0U : 1U;
}

static const CAN_PlayRecord *Record(const PlayChannel *ch, uint32_t n)
{
  return &out_stage[ch->queue[n & QUEUE_MASK]];
}

static uint32_t InController(const PlayChannel *ch)
{
  return ch->released - ch->evented;
}

/* From the main loop, for a few microseconds: keeps the interrupt of the
 * playback out. All interrupts, because one that came in between, such as USB,
 * would make the playback wait for its end too. */
static void Lock(void)
{
  __disable_irq();
}

static void Unlock(void)
{
  __enable_irq();
}

/* The first reason counts. Any context. */
static void End(CAN_PlayReason reason, uint8_t channel, uint32_t detail)
{
  uint32_t primask = __get_PRIMASK();

  __disable_irq();
  if ((play.state != CAN_PLAY_IDLE) && (play.state != CAN_PLAY_STOPPING) &&
      (play.state != CAN_PLAY_ENDED))
  {
    play.reason = (uint8_t)reason;
    play.reason_channel = channel;
    play.detail = detail;
    play.stop_tick = HAL_GetTick();
    play.state = CAN_PLAY_STOPPING;
  }
  if (primask == 0U)
  {
    __enable_irq();
  }
}

/* ---- TIM3 interrupt ---------------------------------------------------- */

/* One element of the transmit FIFO in the message RAM, as the FDCAN reads it. */
static void WriteFrame(const PlayChannel *ch, uint32_t slot,
                       const CAN_SnifferFrame *frame)
{
  static const uint8_t words[16] =
  {
    0U, 1U, 1U, 1U, 1U, 2U, 2U, 2U, 2U, 3U, 4U, 5U, 6U, 8U, 12U, 16U
  };
  volatile uint32_t *element = (volatile uint32_t *)(uintptr_t)
      (ch->hfdcan->msgRam.TxFIFOQSA +
       (slot * ch->hfdcan->Init.TxElmtSize * 4U));
  const uint32_t *data = (const uint32_t *)(const void *)frame->data;
  uint8_t flags = frame->flags;
  uint32_t count = words[frame->dlc & 0x0FU];

  if (((flags & CAN_FRAME_FLAG_FD) == 0U) && (count > 2U))
  {
    count = 2U;
  }
  element[0] =
      (((flags & CAN_FRAME_FLAG_EXTENDED) != 0U) ?
           (frame->id | FDCAN_EXTENDED_ID) : (frame->id << 18)) |
      (((flags & CAN_FRAME_FLAG_RTR) != 0U) ? FDCAN_REMOTE_FRAME : 0U) |
      (((flags & CAN_FRAME_FLAG_ESI) != 0U) ? FDCAN_ESI_PASSIVE : 0U);
  element[1] = (CAN_TX_MARKER_PLAYED << 24) | FDCAN_STORE_TX_EVENTS |
      (((flags & CAN_FRAME_FLAG_FD) != 0U) ? FDCAN_FD_CAN : 0U) |
      (((flags & CAN_FRAME_FLAG_BRS) != 0U) ? FDCAN_BRS_ON : 0U) |
      ((uint32_t)frame->dlc << 16);
  for (uint32_t i = 0U; i < count; i++)
  {
    element[2U + i] = data[i];
  }
}

/* Transmit buffers behind the put index of the FIFO are free, so the next
 * frames can be written there before they are requested. */
static void Preload(PlayChannel *ch)
{
  uint32_t room = CAN_TX_HW_ELEMENTS - InController(ch) -
      CAN_Tx_InController(Number(ch));

  while ((ch->preloaded < PRELOAD) &&
         ((ch->released + ch->preloaded) != ch->head))
  {
    const CAN_PlayRecord *record = Record(ch, ch->released + ch->preloaded);

    if (ch->preloaded >= room)
    {
      ch->waited = ch->waited || (ch->preloaded == 0U);
      return;
    }
    if (((record->frame.flags & CAN_FRAME_FLAG_FD) != 0U) &&
        (ch->hfdcan->Init.FrameFormat != FDCAN_FRAME_FD_BRS))
    {
      if (ch->preloaded == 0U)
      {
        End(CAN_PLAY_BAD_FRAME, PcNumber(ch), ch->released);
      }
      return;
    }
    if (ch->preloaded == 0U)
    {
      ch->due = play.start_us + record->time_us;
    }
    WriteFrame(ch, (ch->slot + ch->preloaded) % CAN_TX_HW_ELEMENTS,
               &record->frame);
    ch->preloaded++;
  }
}

static void ReleaseFrame(PlayChannel *ch, uint64_t now)
{
  int32_t late;

  if (ch->due > now)
  {
    while ((int16_t)((uint16_t)TIM3->CNT - (uint16_t)ch->due) < 0) {}
  }
  __DMB();
  ch->hfdcan->Instance->TXBAR = 1UL << ch->slot;

  late = (int32_t)(uint16_t)((uint16_t)TIM3->CNT - (uint16_t)ch->due);
  if ((ch->due + 1000U) < now)
  {
    late = (int32_t)(now - ch->due);
  }
  if (!ch->waited && (late > (int32_t)ch->stats.release_max_us))
  {
    ch->stats.release_max_us = (uint32_t)late;
  }
  ch->waited = false;
  ch->slot = (ch->slot + 1U) % CAN_TX_HW_ELEMENTS;
  ch->preloaded--;
  ch->released++;
  if (ch->preloaded != 0U)
  {
    ch->due = play.start_us + Record(ch, ch->released)->time_us;
  }
}

/* The channel whose frame is due first, NULL when none is written. */
static PlayChannel *First(void)
{
  PlayChannel *first = NULL;

  for (uint32_t i = 0U; i < CAN_SNIFFER_CHANNEL_COUNT; i++)
  {
    if ((channels[i].preloaded != 0U) &&
        ((first == NULL) || (channels[i].due < first->due)))
    {
      first = &channels[i];
    }
  }
  return first;
}

void TIM3_IRQHandler(void)
{
  TIM3->SR = ~TIM_SR_CC1IF;

  while (play.state == CAN_PLAY_PLAYING)
  {
    uint64_t now;
    uint64_t wake;
    PlayChannel *ch;

    for (uint32_t i = 0U; i < CAN_SNIFFER_CHANNEL_COUNT; i++)
    {
      ch = &channels[i];
      if (ch->hfdcan == NULL)
      {
        continue;
      }
      if ((ch->hfdcan->Instance->CCCR & FDCAN_CCCR_INIT) != 0U)
      {
        End(CAN_PLAY_BUS_OFF, PcNumber(ch), 0U);
        break;
      }
      CAN_Tx_TakeEvents(Number(ch));
      Preload(ch);
    }
    if (play.state != CAN_PLAY_PLAYING)
    {
      break;
    }

    now = CAN_Sniffer_GetTimeUs();
    ch = First();
    if ((ch != NULL) && (ch->due <= (now + EARLY_US)))
    {
      /* All that are due now, before the next ones are written. */
      do
      {
        ReleaseFrame(ch, now);
        now = CAN_Sniffer_GetTimeUs();
        ch = First();
      }
      while ((ch != NULL) && (ch->due <= (now + EARLY_US)));
      continue;
    }

    wake = now + SLEEP_US;
    for (uint32_t i = 0U; i < CAN_SNIFFER_CHANNEL_COUNT; i++)
    {
      if ((channels[i].preloaded == 0U) &&
          (channels[i].released != channels[i].head))
      {
        wake = now + RETRY_US;
      }
    }
    if ((ch != NULL) && ((ch->due - EARLY_US) < wake))
    {
      wake = ch->due - EARLY_US;
    }
    TIM3->CCR1 = (uint16_t)wake;
    if (CAN_Sniffer_GetTimeUs() < wake)
    {
      return;
    }
  }
  TIM3->DIER = 0U;
}

/* ---- USB interrupt ----------------------------------------------------- */

bool CAN_Play_Prepare(const CAN_PlayConfig *config)
{
  if ((play.state == CAN_PLAY_PLAYING) || (config->id == 0U) ||
      ((config->total != 0U) && ((config->channels & 3U) == 0U)))
  {
    return false;
  }
  request.config = *config;
  __DMB();
  request.prepare = true;
  return true;
}

bool CAN_Play_Start(uint16_t id)
{
  if ((play.state != CAN_PLAY_READY) || request.prepare || request.stop ||
      ((uint16_t)play.config.id != id) || !Health_SendingAllowed() ||
      Health_IsRestarting())
  {
    return false;
  }
  for (uint32_t i = 0U; i < CAN_SNIFFER_CHANNEL_COUNT; i++)
  {
    PlayChannel *ch = &channels[i];

    ch->hfdcan = NULL;
    if ((play.config.channels & (1UL << PcNumber(ch))) != 0U)
    {
      ch->hfdcan = CAN_Tx_Controller(Number(ch));
      if (ch->hfdcan == NULL)
      {
        return false;
      }
      ch->slot = (ch->hfdcan->Instance->TXFQS & FDCAN_TXFQS_TFQPI) >>
          FDCAN_TXFQS_TFQPI_Pos;
    }
  }

  play.start_us = CAN_Sniffer_GetTimeUs() + START_US;
  play.empty_tick = HAL_GetTick();
  __DMB();
  play.state = CAN_PLAY_PLAYING;
  TIM3->DIER = TIM_DIER_CC1IE;
  NVIC_SetPendingIRQ(TIM3_IRQn);
  return true;
}

void CAN_Play_Stop(void)
{
  request.stop = true;
}

void CAN_Play_UsbClosed(void)
{
  play.held = false;
  End(CAN_PLAY_CLOSED, NO_CHANNEL, 0U);
}

static bool HasRoom(void)
{
  return ((play.accepted / BLOCK_RECORDS) - play.copied_in) < IN_BLOCKS;
}

static uint32_t Sum(const void *data, uint32_t words)
{
  const uint32_t *word = (const uint32_t *)data;
  uint32_t sum = 0U;

  while (words-- != 0U)
  {
    sum = ((sum << 1) | (sum >> 31)) + *word++;
  }
  return sum;
}

bool CAN_Play_PacketReceived(const uint8_t *data, uint32_t length)
{
  const CAN_PlayPacket *packet = (const CAN_PlayPacket *)(const void *)data;

  if ((play.state != CAN_PLAY_LOADING) && (play.state != CAN_PLAY_READY) &&
      (play.state != CAN_PLAY_PLAYING))
  {
    return true;   /* on its way when the playback ended */
  }
  if ((length != sizeof(*packet)) || (packet->magic != CAN_PLAY_MAGIC) ||
      (packet->sum != Sum(packet->records, SUM_WORDS)))
  {
    End(CAN_PLAY_BAD_PACKET, NO_CHANNEL, play.accepted);
  }
  else if ((packet->id != play.config.id) || (packet->first < play.accepted))
  {
    /* From a playback before, or sent twice. */
  }
  else if ((packet->first != play.accepted) ||
           (packet->first >= play.config.total))
  {
    End(CAN_PLAY_BAD_PACKET, NO_CHANNEL, play.accepted);
  }
  else
  {
    uint32_t left = play.config.total - play.accepted;

    (void)memcpy(&in_stage[(play.accepted / BLOCK_RECORDS) % IN_BLOCKS]
                          [play.accepted % BLOCK_RECORDS],
                 packet->records, sizeof(packet->records));
    __DMB();
    play.accepted += (left < CAN_PLAY_PACKET_RECORDS) ?
        left : CAN_PLAY_PACKET_RECORDS;
  }
  play.held = !HasRoom();
  return !play.held;
}

void CAN_Play_GetStatus(CAN_PlayStatus *status)
{
  uint32_t room = (play.copied_out + RAM_BLOCKS) * BLOCK_RECORDS;

  (void)memset(status, 0, sizeof(*status));
  status->magic = CAN_PLAY_MAGIC;
  status->layout = 1U;
  status->size = sizeof(*status);
  status->id = play.config.id;
  status->state = (uint8_t)play.state;
  status->reason = play.reason;
  status->channel = play.reason_channel;
  status->detail = play.detail;
  status->total = play.config.total;
  status->accepted = play.accepted;
  status->limit = (room < play.config.total) ? room : play.config.total;
  status->least = play.least;
  status->start_us = play.start_us;
  status->now_us = CAN_Sniffer_GetTimeUs();
  for (uint32_t i = 0U; i < CAN_SNIFFER_CHANNEL_COUNT; i++)
  {
    status->channels[PcNumber(&channels[i])] = channels[i].stats;
  }
}

/* ---- copies ------------------------------------------------------------ */

static uint32_t BlockRecords(uint32_t block)
{
  uint32_t left = play.config.total - (block * BLOCK_RECORDS);

  return (left < BLOCK_RECORDS) ? left : BLOCK_RECORDS;
}

static bool Active(void)
{
  return (play.state == CAN_PLAY_LOADING) || (play.state == CAN_PLAY_READY) ||
         (play.state == CAN_PLAY_PLAYING);
}

static uint32_t Blocks(void)
{
  return (play.config.total + BLOCK_RECORDS - 1U) / BLOCK_RECORDS;
}

bool CAN_Play_CopyIn(uint32_t *block, const void **data)
{
  uint32_t n = play.copied_in;

  if (!Active() || (n >= Blocks()) || ((n - play.copied_out) >= RAM_BLOCKS) ||
      (play.accepted < ((n * BLOCK_RECORDS) + BlockRecords(n))))
  {
    return false;
  }
  *block = n % RAM_BLOCKS;
  *data = in_stage[n % IN_BLOCKS];
  return true;
}

void CAN_Play_CopyInDone(uint32_t sum)
{
  sums[play.copied_in % RAM_BLOCKS] = sum;
  __DMB();
  play.copied_in++;
}

bool CAN_Play_CopyOut(uint32_t *block, void **data, uint32_t *sum)
{
  uint32_t n = play.copied_out;

  if (!Active() || (n == play.copied_in) || ((n - play.freed) >= OUT_BLOCKS))
  {
    return false;
  }
  *block = n % RAM_BLOCKS;
  *data = &out_stage[(n % OUT_BLOCKS) * BLOCK_RECORDS];
  *sum = sums[n % RAM_BLOCKS];
  return true;
}

static bool FrameIsGood(const CAN_SnifferFrame *frame)
{
  uint8_t flags = frame->flags;
  uint8_t pc = ((flags & CAN_FRAME_FLAG_CHANNEL_2) != 0U) ? 0U : 1U;

  return ((flags & (CAN_FRAME_FLAG_TX | CAN_FRAME_FLAG_EVENT)) == 0U) &&
         ((flags & (CAN_FRAME_FLAG_FD | CAN_FRAME_FLAG_RTR)) !=
          (CAN_FRAME_FLAG_FD | CAN_FRAME_FLAG_RTR)) &&
         (frame->dlc <= 15U) &&
         (frame->id <= (((flags & CAN_FRAME_FLAG_EXTENDED) != 0U) ?
                        0x1FFFFFFFU : 0x7FFU)) &&
         ((play.config.channels & (1UL << pc)) != 0U);
}

void CAN_Play_CopyOutDone(bool good)
{
  uint32_t n = play.copied_out;
  uint32_t count = BlockRecords(n);
  uint32_t base = (n % OUT_BLOCKS) * BLOCK_RECORDS;

  if (!Active())
  {
    return;
  }
  if (!good)
  {
    End(CAN_PLAY_DAMAGED, NO_CHANNEL, n * BLOCK_RECORDS);
    return;
  }
  play.left[n % OUT_BLOCKS] = count;
  for (uint32_t i = 0U; i < count; i++)
  {
    const CAN_PlayRecord *record = &out_stage[base + i];
    PlayChannel *ch = GetChannel(
        ((record->frame.flags & CAN_FRAME_FLAG_CHANNEL_2) != 0U) ?
        CAN_SNIFFER_CHANNEL_2 : CAN_SNIFFER_CHANNEL_1);

    if (!FrameIsGood(&record->frame))
    {
      End(CAN_PLAY_BAD_FRAME, NO_CHANNEL, (n * BLOCK_RECORDS) + i);
      return;
    }
    /* The bus was idle because this record was not here in time. (A stage full
     * of frames that wait for the bus is something else.) */
    if ((play.state == CAN_PLAY_PLAYING) && play.ran_empty &&
        (ch->evented == ch->head) &&
        ((play.start_us + record->time_us) < CAN_Sniffer_GetTimeUs()))
    {
      End(CAN_PLAY_UNDERRUN, PcNumber(ch), (n * BLOCK_RECORDS) + i);
      return;
    }
    ch->queue[ch->head & QUEUE_MASK] = (uint16_t)(base + i);
    __DMB();
    ch->head++;
  }
  play.copied_out = n + 1U;
  play.ran_empty = false;
  play.empty_tick = HAL_GetTick();
  if (play.state == CAN_PLAY_PLAYING)
  {
    NVIC_SetPendingIRQ(TIM3_IRQn);
  }
}

/* ---- with can_tx.c ----------------------------------------------------- */

bool CAN_Play_BeginSend(uint8_t channel)
{
  PlayChannel *ch = GetChannel(channel);
  bool allowed = true;

  Lock();
  if (((play.state == CAN_PLAY_PLAYING) || (play.state == CAN_PLAY_STOPPING)) &&
      (ch->hfdcan != NULL))
  {
    uint32_t pc_frames = CAN_Tx_InController(channel);
    uint64_t soon = CAN_Sniffer_GetTimeUs() + PC_FRAME_US;
    const PlayChannel *first = First();

    allowed = (play.state == CAN_PLAY_PLAYING) && (pc_frames < PC_FRAMES) &&
        ((InController(ch) + pc_frames) < CAN_TX_HW_ELEMENTS) &&
        ((ch->preloaded != 0U) || (ch->released == ch->head)) &&
        ((first == NULL) || (first->due > soon));
  }
  if (!allowed)
  {
    Unlock();
  }
  return allowed;
}

/* The frame of the PC is where the next played one was written. */
void CAN_Play_EndSend(uint8_t channel)
{
  PlayChannel *ch = GetChannel(channel);

  if ((play.state == CAN_PLAY_PLAYING) && (ch->hfdcan != NULL))
  {
    ch->slot = (ch->hfdcan->Instance->TXFQS & FDCAN_TXFQS_TFQPI) >>
        FDCAN_TXFQS_TFQPI_Pos;
    ch->preloaded = 0U;
    Preload(ch);
    NVIC_SetPendingIRQ(TIM3_IRQn);
  }
  Unlock();
}

void CAN_Play_Acknowledged(uint8_t channel, uint32_t frames)
{
  PlayChannel *ch = GetChannel(channel);
  uint32_t waiting = InController(ch);

  ch->evented += (frames < waiting) ? frames : waiting;
}

const CAN_SnifferFrame *CAN_Play_Sent(uint8_t channel, uint16_t timestamp)
{
  PlayChannel *ch = GetChannel(channel);
  CAN_PlayChannelStatus *stats = &ch->stats;
  const CAN_PlayRecord *record;
  uint64_t start;
  int32_t late;

  if (ch->acked == ch->evented)
  {
    return NULL;
  }
  record = Record(ch, ch->acked);
  start = CAN_Sniffer_GetTimeUs();
  start -= (uint16_t)((uint16_t)start - timestamp);
  ch->last_sent_us = start;
  late = (int32_t)(int64_t)(start - (play.start_us + record->time_us));
  if ((stats->sent == 0U) || (late < stats->min_us))
  {
    stats->min_us = late;
  }
  if ((stats->sent == 0U) || (late > stats->max_us))
  {
    stats->max_us = late;
  }
  stats->sum_us += late;
  stats->over_10us += (late > 10) ? 1U : 0U;
  stats->over_100us += (late > 100) ? 1U : 0U;
  stats->sent++;
  return &record->frame;
}

void CAN_Play_Release(uint8_t channel)
{
  PlayChannel *ch = GetChannel(channel);

  play.left[ch->queue[ch->acked & QUEUE_MASK] / BLOCK_RECORDS]--;
  ch->acked++;
  while ((play.freed != play.copied_out) &&
         (play.left[play.freed % OUT_BLOCKS] == 0U))
  {
    play.freed++;
  }
}

void CAN_Play_Closed(uint8_t channel, CAN_PlayReason reason)
{
  PlayChannel *ch = GetChannel(channel);

  if ((play.state == CAN_PLAY_PLAYING) && (ch->hfdcan != NULL))
  {
    End(reason, PcNumber(ch), 0U);
  }
}

void CAN_Play_Cleared(uint8_t channel)
{
  PlayChannel *ch = GetChannel(channel);

  ch->evented = ch->released;
  ch->acked = ch->released;
}

/* ---- main loop --------------------------------------------------------- */

bool CAN_Play_TakeHeld(void)
{
  bool free;

  if (!play.held)
  {
    return false;
  }
  free = !Active() || HasRoom();
  if (free)
  {
    play.held = false;
  }
  return free;
}

static void ApplyPrepare(void)
{
  uint32_t primask = __get_PRIMASK();
  bool sd_busy = CAN_Buffers_SdActive();

  /* Above all others, also above those that hold an IrqLock(). */
  HAL_NVIC_SetPriority(TIM3_IRQn, 0U, 0U);
  __disable_irq();
  request.prepare = false;
  play.config = request.config;
  if (play.config.max_late_us == 0U)
  {
    play.config.max_late_us = DEFAULT_LATE_US;
  }
  play.reason = 0U;
  play.reason_channel = NO_CHANNEL;
  play.detail = 0U;
  play.start_us = 0U;
  play.accepted = 0U;
  play.copied_in = 0U;
  play.copied_out = 0U;
  play.freed = 0U;
  play.least = 0xFFFFFFFFU;
  play.restarted = false;
  play.ran_empty = false;
  for (uint32_t i = 0U; i < CAN_SNIFFER_CHANNEL_COUNT; i++)
  {
    (void)memset(&channels[i], 0, sizeof(channels[i]));
  }
  request.stop = false;
  play.state = (play.config.total == 0U) ? CAN_PLAY_IDLE : CAN_PLAY_LOADING;
  if ((play.config.total != 0U) && sd_busy)
  {
    play.state = CAN_PLAY_ENDED;
    play.reason = (uint8_t)CAN_PLAY_SD_LOG;
  }
  if (primask == 0U)
  {
    __enable_irq();
  }
  NVIC_EnableIRQ(TIM3_IRQn);
}

static void CheckReady(void)
{
  bool all = play.copied_in == Blocks();

  if ((all || ((play.copied_in - play.copied_out) == RAM_BLOCKS)) &&
      ((play.copied_out == Blocks()) ||
       ((play.copied_out - play.freed) == OUT_BLOCKS)))
  {
    play.state = CAN_PLAY_READY;
    Console_Printf("PLAY ready: %lu frames, %lu in the RAM\r\n",
                   (unsigned long)play.config.total,
                   (unsigned long)play.accepted);
  }
}

/* Where everything was when a frame came too late. */
static void PrintDetails(const PlayChannel *late, uint64_t now)
{
  Console_Printf("PLAY late J%u: %lu us, frame time %lu us, blocks in %lu out "
                 "%lu free %lu, accepted %lu\r\n", 4U + PcNumber(late),
                 (unsigned long)(now - play.start_us -
                                 Record(late, late->acked)->time_us),
                 (unsigned long)Record(late, late->acked)->time_us,
                 (unsigned long)play.copied_in, (unsigned long)play.copied_out,
                 (unsigned long)play.freed, (unsigned long)play.accepted);
  for (uint32_t i = 0U; i < CAN_SNIFFER_CHANNEL_COUNT; i++)
  {
    const PlayChannel *ch = &channels[i];

    Console_Printf("PLAY J%u: head %lu released %lu evented %lu acked %lu "
                   "preloaded %lu, last sent %lu us ago\r\n",
                   4U + PcNumber(ch), (unsigned long)ch->head,
                   (unsigned long)ch->released, (unsigned long)ch->evented,
                   (unsigned long)ch->acked, (unsigned long)ch->preloaded,
                   (unsigned long)(now - ch->last_sent_us));
  }
}

static void CheckPlaying(void)
{
  uint64_t now = CAN_Sniffer_GetTimeUs();
  uint32_t sent = 0U;

  if (play.accepted < play.config.total)
  {
    uint32_t used = play.accepted - (play.copied_out * BLOCK_RECORDS);

    if (used < play.least)
    {
      play.least = used;
    }
    if (play.copied_out == play.copied_in)
    {
      play.ran_empty = true;
    }
  }
  if (Health_IsRestarting())
  {
    End(CAN_PLAY_RESTART, NO_CHANNEL, 0U);
  }
  if (!Health_SendingAllowed())
  {
    End(CAN_PLAY_TOO_HOT, NO_CHANNEL, 0U);
  }
  for (uint32_t i = 0U; i < CAN_SNIFFER_CHANNEL_COUNT; i++)
  {
    const PlayChannel *ch = &channels[i];

    sent += ch->acked;
    if (ch->acked != ch->head)
    {
      uint64_t due = play.start_us + Record(ch, ch->acked)->time_us;

      if (now > (due + play.config.max_late_us))
      {
        uint8_t tec = 0U;
        uint8_t rec = 0U;

        /* Without an acknowledge the error counter goes up to error passive.
         * A frame that only waits for others on the bus leaves it alone. */
        (void)CAN_Sniffer_GetBusState(Number(ch), &tec, &rec);
        PrintDetails(ch, now);
        End(((ch->last_sent_us <= due) && (tec >= 128U)) ? CAN_PLAY_NOT_SENT :
                CAN_PLAY_LATE, PcNumber(ch), ch->stats.sent);
      }
    }
  }
  if (sent == play.config.total)
  {
    End(CAN_PLAY_DONE, NO_CHANNEL, 0U);
  }
  else if ((play.copied_out != Blocks()) &&
           (sent == (play.copied_out * BLOCK_RECORDS)))
  {
    /* Nothing left to send, and the time of the next frame is unknown. */
    if ((HAL_GetTick() - play.empty_tick) >= EMPTY_MS)
    {
      End(CAN_PLAY_UNDERRUN, NO_CHANNEL, sent);
    }
  }
  else
  {
    play.empty_tick = HAL_GetTick();
  }
}

static void CheckStopping(void)
{
  bool empty = true;

  for (uint32_t i = 0U; i < CAN_SNIFFER_CHANNEL_COUNT; i++)
  {
    PlayChannel *ch = &channels[i];

    /* What was written ahead is not requested, so it is not sent. */
    ch->preloaded = 0U;
    empty = empty && (ch->acked == ch->released);
  }
  if (!empty)
  {
    if (!play.restarted && ((HAL_GetTick() - play.stop_tick) >= STOP_MS))
    {
      play.restarted = true;
      for (uint32_t i = 0U; i < CAN_SNIFFER_CHANNEL_COUNT; i++)
      {
        if (InController(&channels[i]) != 0U)
        {
          CAN_Tx_Restart(Number(&channels[i]));
        }
      }
    }
    return;
  }

  play.state = CAN_PLAY_ENDED;
  Console_Printf("PLAY ended: reason %u, sent J4 %lu, J5 %lu of %lu\r\n",
                 (unsigned)play.reason,
                 (unsigned long)GetChannel(CAN_SNIFFER_CHANNEL_2)->stats.sent,
                 (unsigned long)GetChannel(CAN_SNIFFER_CHANNEL_1)->stats.sent,
                 (unsigned long)play.config.total);
  if ((play.reason != (uint8_t)CAN_PLAY_DONE) &&
      (play.reason != (uint8_t)CAN_PLAY_COMMAND))
  {
    FaultLog_Add((play.reason_channel == 0U) ? PART_CAN_J4 :
                     (play.reason_channel == 1U) ? PART_CAN_J5 : PART_SYSTEM,
                 FAULT_PLAYBACK, ACTION_NONE, play.reason, play.detail);
  }
}

void CAN_Play_Service(void)
{
  if (request.stop)
  {
    request.stop = false;
    End(CAN_PLAY_COMMAND, NO_CHANNEL, 0U);
  }
  switch (play.state)
  {
    case CAN_PLAY_LOADING:
      CheckReady();
      break;
    case CAN_PLAY_PLAYING:
      CheckPlaying();
      break;
    case CAN_PLAY_STOPPING:
      CheckStopping();
      break;
    default:
      break;
  }
  if (request.prepare && (play.state != CAN_PLAY_PLAYING) &&
      (play.state != CAN_PLAY_STOPPING) && !CAN_Buffers_PlayCopyRunning())
  {
    ApplyPrepare();
  }
}

#endif /* BA2_CAN_PLAYBACK */
