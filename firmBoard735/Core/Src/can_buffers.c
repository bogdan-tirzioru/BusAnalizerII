#include "can_buffers.h"

#include "main.h"

#if BA2_HYPERRAM_BUFFERS

#include "can_play.h"
#include "can_sniffer.h"
#include "console.h"
#include "gs_usb_app.h"
#include "health.h"
#include "hyperram_dma.h"
#include "sd_logger.h"

#include <stddef.h>
#include <string.h>

#define RECORD_BYTES        ((uint32_t)sizeof(CAN_SnifferFrame))
#define BATCH_RECORDS       64U
#define BATCH_WAIT_MS       10U

#define USB_BASE            CAN_BUFFERS_RESERVED_BYTES
#define TRIGGER_BASE        (USB_BASE + (CAN_BUFFERS_USB_RECORDS * RECORD_BYTES))
#define SD_BASE             (TRIGGER_BASE + (CAN_BUFFERS_TRIGGER_RECORDS * RECORD_BYTES))

_Static_assert((SD_BASE + CAN_BUFFERS_SD_BYTES) <= BA2_HYPERRAM_SIZE_BYTES,
               "HyperRAM split is larger than the chip");
_Static_assert(((CAN_BUFFERS_SD_BYTES % sizeof(CAN_SnifferFrame)) == 0U) &&
               ((CAN_BUFFERS_SD_BYTES % CAN_BUFFERS_SD_CHUNK_BYTES) == 0U),
               "SD part must hold whole records and whole chunks");

/* USB leaves the direct path when this many records wait in SRAM. */
#define USB_SPILL_AT        2048U
#define USB_MIN_BATCH       16U
/* A reader this far behind loses records, so the others keep theirs. */
#define READER_DROP_AT      (CAN_CAPTURE_CAPACITY - 512U)

/* What is written to the USB part in one copy is a block with a checksum, and
 * is read back as a whole. */
#define STAGE_RECORDS       BATCH_RECORDS
#define USB_BLOCKS          (CAN_BUFFERS_USB_RECORDS / USB_MIN_BATCH)
/* The recording has a checksum for each piece that the PC reads at once. */
#define PIECE_RECORDS       CAN_BUFFERS_READ_RECORDS
#define PIECES              (CAN_BUFFERS_TRIGGER_RECORDS / PIECE_RECORDS)
_Static_assert((CAN_BUFFERS_TRIGGER_RECORDS % PIECE_RECORDS) == 0U,
               "the recording must hold whole pieces");

/* Memory test in the reserved part. */
#define TEST_WORDS          64U
#define TEST_EVERY_MS       5000U
#define STAGE_COUNT         2U

#define DEFAULT_POST_MS     2000U
#define MAX_POST_RECORDS    (CAN_BUFFERS_TRIGGER_RECORDS / 2U)

#define DTCM_SCRATCH __attribute__((section(".dtcm_scratch"), aligned(32)))

typedef enum
{
  OP_NONE = 0,
  OP_USB_IN,
  OP_USB_OUT,
  OP_TRIGGER_IN,
  OP_SD_IN,
  OP_SD_OUT,
  OP_READ,
  OP_CHECK_IN,        /* memory test: write, */
  OP_CHECK_OUT,       /* read back           */
  OP_PLAY_IN,
  OP_PLAY_OUT,
  OP_COUNT,
  OP_TEST
} OpType;

static struct
{
  OpType type;
  uint32_t size;      /* records, for OP_SD_OUT bytes */
  uint32_t sequence;  /* first record of a copy from the SRAM queue */
  uint32_t sum;       /* of what is written, or what must be read   */
  uint32_t skip;      /* OP_READ: records in front of the wanted    */
} op;
/* The last read did not fit to its checksum and is done once more. */
static bool read_again;
static uint32_t next_op;

static struct
{
  bool active;
  bool spilling;
  uint32_t write;     /* records since the last flush */
  uint32_t read;
  uint32_t max;
  uint32_t spilled;
  uint32_t lost;
  uint32_t stage_fill;
  uint32_t stage_read;
  uint32_t stage_pos;
  uint32_t stage_size[STAGE_COUNT];
  uint32_t marker_us; /* time of the last event record read */
  uint32_t blocks_in; /* written and read, count on         */
  uint32_t blocks_out;
  uint32_t taken;     /* records that left the stage        */
  uint32_t lost_frames[2];     /* per channel, since power-up       */
  uint32_t loss[2];   /* the same, not yet told to the PC   */
  uint32_t loss_at;   /* the reader is there at this taken  */
  bool loss_waits;
  uint32_t gap_at;    /* a damaged block was left out here  */
  uint32_t gap;       /* its records, 0 = no gap            */
  bool find_marker;   /* a block is missing: the time of the frames is
                       * unknown until the next event record        */
} usb;

/* Checksums stay in the internal RAM. */
static uint32_t usb_sums[USB_BLOCKS] DTCM_SCRATCH;
static uint8_t usb_counts[USB_BLOCKS] DTCM_SCRATCH;
static uint32_t piece_sums[PIECES] DTCM_SCRATCH;

static struct
{
  uint32_t damaged;
  uint32_t errors;
  uint32_t copy_errors;   /* already reported */
  uint32_t tick;
  bool written;
  uint32_t seed;
} check;

static struct
{
  CAN_TriggerState state;
  CAN_TriggerConfig config;
  uint32_t total;     /* records written, less whole rings  */
  uint32_t sequence;  /* trigger record in the SRAM queue   */
  uint32_t position;  /* the same, counted like total       */
  bool position_known;
  uint32_t tick;
  uint32_t last_copy;
  uint32_t lost;
  uint8_t cause;
  uint8_t channel;
} trigger;

static struct
{
  bool active;
  uint32_t write;     /* bytes */
  uint32_t read;
  uint32_t used;
  uint32_t max;
  uint32_t lost;
  uint32_t last_copy;
  uint32_t chunk_size;
  bool chunk_ready;
  bool partial;
} sd;

static struct
{
  volatile bool arm;
  volatile bool force;
  volatile bool disarm;
  volatile bool read;
  CAN_TriggerConfig config;
  uint32_t read_index;
} request;

static CAN_SnifferFrame stage[STAGE_COUNT][STAGE_RECORDS] DTCM_SCRATCH;
static uint8_t read_buffer[CAN_BUFFERS_READ_RECORDS * sizeof(CAN_SnifferFrame)]
    DTCM_SCRATCH;
/* The SDMMC DMA reaches AXI SRAM only. */
static uint8_t sd_chunk[CAN_BUFFERS_SD_CHUNK_BYTES] __attribute__((aligned(32)));

static uint32_t Min(uint32_t a, uint32_t b)
{
  return (a < b) ? a : b;
}

static uint32_t test_buffer[TEST_WORDS] DTCM_SCRATCH;

/* Runs for every record that goes through the HyperRAM, so it is optimised in
 * the debug build too. Goes on from the sum of the records before. */
__attribute__((optimize("O2")))
static uint32_t Sum(uint32_t sum, const void *data, uint32_t bytes)
{
  const uint32_t *word = (const uint32_t *)data;

  for (uint32_t n = bytes / 4U; n != 0U; n--)
  {
    sum = ((sum << 1) | (sum >> 31)) + *word++;
  }
  return sum;
}

/* ---- trigger ----------------------------------------------------------- */

static void Trigger_Arm(const CAN_TriggerConfig *config)
{
  trigger.config = *config;
  if (trigger.config.post_ms == 0U)
  {
    trigger.config.post_ms = 1U;
  }
  /* Another trigger while waiting for one keeps what is recorded so far. */
  if (trigger.state != CAN_TRIGGER_ARMED)
  {
    trigger.total = 0U;
    trigger.lost = 0U;
    trigger.last_copy = HAL_GetTick();
    CAN_CaptureBuffer_SetReader(CAN_READER_TRIGGER, true);
  }
  trigger.position_known = false;
  trigger.state = CAN_TRIGGER_ARMED;
  Console_Printf("TRIGGER armed: bus error=%u id=%u (%lX mask %lX) "
                 "channels=%lX after=%lu ms\r\n",
                 ((config->sources & CAN_TRIGGER_ON_BUS_ERROR) != 0U) ? 1U : 0U,
                 ((config->sources & CAN_TRIGGER_ON_ID) != 0U) ? 1U : 0U,
                 (unsigned long)config->id,
                 (unsigned long)config->id_mask,
                 (unsigned long)config->channels,
                 (unsigned long)trigger.config.post_ms);
}

static void Trigger_Fire(uint8_t cause, uint8_t channel_flag, uint32_t sequence)
{
  trigger.state = CAN_TRIGGER_TRIGGERED;
  trigger.cause = cause;
  trigger.channel = (channel_flag != 0U) ? 0U : 1U;
  trigger.sequence = sequence;
  trigger.position_known = false;
  trigger.tick = HAL_GetTick();
}

static bool Trigger_ChannelSelected(uint8_t flags)
{
  uint32_t bit = ((flags & CAN_FRAME_FLAG_CHANNEL_2) != 0U) ? 1U : 2U;

  return (trigger.config.channels & bit) != 0U;
}

void CAN_Buffers_OnFrame(const CAN_SnifferFrame *frame, uint32_t sequence)
{
  if ((trigger.state != CAN_TRIGGER_ARMED) ||
      ((trigger.config.sources & CAN_TRIGGER_ON_ID) == 0U))
  {
    return;
  }

  if ((((frame->id ^ trigger.config.id) & trigger.config.id_mask) == 0U) &&
      (((frame->flags & CAN_FRAME_FLAG_EXTENDED) != 0U) ==
       (trigger.config.extended != 0U)) &&
      Trigger_ChannelSelected(frame->flags))
  {
    Trigger_Fire(CAN_TRIGGER_ON_ID, frame->flags & CAN_FRAME_FLAG_CHANNEL_2,
                 sequence);
  }
}

void CAN_Buffers_OnBusError(uint8_t channel_flag, uint32_t sequence)
{
  if ((trigger.state == CAN_TRIGGER_ARMED) &&
      ((trigger.config.sources & CAN_TRIGGER_ON_BUS_ERROR) != 0U) &&
      Trigger_ChannelSelected(channel_flag))
  {
    Trigger_Fire(CAN_TRIGGER_ON_BUS_ERROR, channel_flag, sequence);
  }
}

/* When the ring has been overwritten in the middle of a piece, the old rest of
 * that piece has no checksum any more and is left out (up to 55 records). */
static uint32_t Trigger_Records(void)
{
  uint32_t newest = trigger.total % PIECE_RECORDS;

  if (trigger.total <= CAN_BUFFERS_TRIGGER_RECORDS)
  {
    return trigger.total;
  }
  return CAN_BUFFERS_TRIGGER_RECORDS -
         ((newest != 0U) ? (PIECE_RECORDS - newest) : 0U);
}

static uint32_t Trigger_Index(void)
{
  uint32_t oldest = trigger.total - Trigger_Records();

  return trigger.position_known ? (trigger.position - oldest) : 0U;
}

static void Trigger_CheckDone(uint32_t now)
{
  static const char *const causes[] = { "forced", "bus error", "ID" };

  if ((trigger.state != CAN_TRIGGER_TRIGGERED) || !trigger.position_known ||
      (((now - trigger.tick) < trigger.config.post_ms) &&
       ((trigger.total - trigger.position) < MAX_POST_RECORDS)))
  {
    return;
  }

  trigger.state = CAN_TRIGGER_DONE;
  CAN_CaptureBuffer_SetReader(CAN_READER_TRIGGER, false);
  Console_Printf("TRIGGER done: %s on %s, records before=%lu after=%lu "
                 "lost=%lu\r\n",
                 causes[(trigger.cause <= 2U) ? trigger.cause : 0U],
                 (trigger.cause == 0U) ? "request" :
                     ((trigger.channel == 0U) ? "J4" : "J5"),
                 (unsigned long)Trigger_Index(),
                 (unsigned long)(trigger.total - trigger.position - 1U),
                 (unsigned long)trigger.lost);
}

/* ---- requests of the PC ------------------------------------------------ */

void CAN_Buffers_RequestArm(const CAN_TriggerConfig *config)
{
  request.config = *config;
  __DMB();
  request.arm = true;
}

void CAN_Buffers_RequestForce(void)
{
  request.force = true;
}

void CAN_Buffers_RequestDisarm(void)
{
  request.disarm = true;
}

bool CAN_Buffers_RequestRead(uint32_t index)
{
  if ((trigger.state != CAN_TRIGGER_DONE) || request.arm ||
      (index >= Trigger_Records()))
  {
    return false;
  }

  request.read_index = index;
  __DMB();
  request.read = true;
  return true;
}

void CAN_Buffers_CancelRead(void)
{
  request.read = false;
}

static void Requests_Apply(void)
{
  if (request.arm)
  {
    CAN_TriggerConfig config = request.config;

    __DMB();
    request.arm = false;
    /* A copy for the old recording would be counted in the new one. */
    if ((op.type != OP_TRIGGER_IN) && (op.type != OP_READ))
    {
      Trigger_Arm(&config);
    }
    else
    {
      request.arm = true;
    }
  }

  if (request.disarm && (op.type != OP_TRIGGER_IN) && (op.type != OP_READ))
  {
    request.disarm = false;
    trigger.state = CAN_TRIGGER_OFF;
    CAN_CaptureBuffer_SetReader(CAN_READER_TRIGGER, false);
    Console_Printf("TRIGGER off\r\n");
  }

  if (request.force && !request.arm)
  {
    request.force = false;
    if (trigger.state == CAN_TRIGGER_ARMED)
    {
      uint32_t sequence = CAN_CaptureBuffer_GetWriteSequence();

      if (CAN_Sniffer_PushEvent(CAN_EVENT_FORCED, 0U, 0U, 0U, 0U))
      {
        Trigger_Fire(0U, 0U, sequence);
      }
    }
  }
}

/* ---- copies ------------------------------------------------------------ */

/* Loses a batch. If an event record is among it, everything up to the next one
 * goes too: without the time in it the frames behind it could be dated wrong. */
static uint32_t LoseRecords(CAN_CaptureReader reader, uint32_t lost[2])
{
  uint32_t run = 0U;
  uint32_t frames = 0U;
  bool marker_lost = false;
  const CAN_SnifferFrame *record;

  lost[0] = 0U;
  lost[1] = 0U;
  for (uint32_t n = 0U;
       (record = CAN_CaptureBuffer_PeekRun(reader, &run)) != NULL; n++)
  {
    bool event = (record->flags & CAN_FRAME_FLAG_EVENT) != 0U;

    if ((n >= BATCH_RECORDS) && (event || !marker_lost))
    {
      break;
    }
    marker_lost = marker_lost || event;
    frames += event ? 0U : 1U;
    /* The PC gets the echo of a frame it has sent in any case. */
    if ((record->flags & (CAN_FRAME_FLAG_EVENT | CAN_FRAME_FLAG_TX)) == 0U)
    {
      lost[((record->flags & CAN_FRAME_FLAG_CHANNEL_2) != 0U) ? 1U : 0U]++;
    }
    CAN_CaptureBuffer_Advance(reader, 1U);
  }
  return frames;
}

/* The PC gets to know when its reader is at this place of the stream. */
static void Usb_Lost(const uint32_t lost[2], uint32_t at)
{
  for (uint32_t i = 0U; i < 2U; i++)
  {
    usb.lost_frames[i] += lost[i];
    usb.loss[i] += lost[i];
    if (lost[i] != 0U)
    {
      FaultLog_Add((i == 0U) ? PART_CAN_J5 : PART_CAN_J4, FAULT_FRAMES_LOST,
                   ACTION_NONE, lost[i], LOST_IN_HYPERRAM);
    }
  }
  if (!usb.loss_waits && ((lost[0] + lost[1]) != 0U))
  {
    usb.loss_waits = true;
    usb.loss_at = at;
  }
}

static void Usb_LoseRecords(void)
{
  uint32_t lost[2];

  usb.lost += LoseRecords(CAN_READER_USB, lost);
  Usb_Lost(lost, usb.write);
}

/* Only happens when copies fail or hang: keep receiving anyway. */
static void DropForStuckReaders(void)
{
  static const CAN_CaptureReader readers[] =
  {
    CAN_READER_USB, CAN_READER_TRIGGER, CAN_READER_SD
  };

  for (uint32_t i = 0U; i < 3U; i++)
  {
    uint32_t lost[2];

    if (CAN_CaptureBuffer_GetLag(readers[i]) < (READER_DROP_AT + 256U))
    {
      continue;
    }
    if (readers[i] == CAN_READER_USB)
    {
      Usb_LoseRecords();
    }
    else if (readers[i] == CAN_READER_SD)
    {
      sd.lost += LoseRecords(readers[i], lost);
    }
    else
    {
      trigger.lost += LoseRecords(readers[i], lost);
      if ((trigger.state == CAN_TRIGGER_TRIGGERED) && !trigger.position_known)
      {
        trigger.position = trigger.total;
        trigger.position_known = true;
      }
    }
  }
}

static bool StartFromQueue(OpType type, CAN_CaptureReader reader,
                           uint32_t address, uint32_t limit)
{
  uint32_t count = 0U;
  const CAN_SnifferFrame *run = CAN_CaptureBuffer_PeekRun(reader, &count);

  count = Min(Min(count, limit), BATCH_RECORDS);
  if ((run == NULL) || (count == 0U))
  {
    return false;
  }
  op.sequence = CAN_CaptureBuffer_GetReadSequence(reader);
  op.size = count;
  op.type = type;
  if (type != OP_SD_IN)
  {
    /* The recording: on from the records already in this piece. */
    uint32_t position = trigger.total % CAN_BUFFERS_TRIGGER_RECORDS;

    op.sum = Sum(((type == OP_TRIGGER_IN) &&
                  ((position % PIECE_RECORDS) != 0U)) ?
                     piece_sums[position / PIECE_RECORDS] : 0U,
                 run, count * RECORD_BYTES);
  }
  if (!HyperRAM_DMA_Write(address, run, count * RECORD_BYTES))
  {
    op.type = OP_NONE;
    return false;
  }
  return true;
}

static uint32_t Usb_Used(void)
{
  return usb.write - usb.read;
}

static bool Usb_StageEmpty(void)
{
  return (usb.stage_size[0] == 0U) && (usb.stage_size[1] == 0U);
}

static bool StartUsbIn(void)
{
  uint32_t lag = CAN_CaptureBuffer_GetLag(CAN_READER_USB);
  uint32_t offset = usb.write % CAN_BUFFERS_USB_RECORDS;
  uint32_t space = CAN_BUFFERS_USB_RECORDS - Usb_Used();

  if (!usb.active)
  {
    return false;
  }
  if (!usb.spilling)
  {
    if (lag < USB_SPILL_AT)
    {
      return false;
    }
    usb.spilling = true;
  }
  else if ((Usb_Used() == 0U) && Usb_StageEmpty())
  {
    /* No older record is left in HyperRAM: back to the direct path. */
    usb.spilling = false;
    return false;
  }

  if (lag < USB_MIN_BATCH)
  {
    return false;
  }
  if ((space == 0U) || ((usb.blocks_in - usb.blocks_out) >= USB_BLOCKS))
  {
    if (lag >= READER_DROP_AT)
    {
      Usb_LoseRecords();
    }
    return false;
  }
  return StartFromQueue(OP_USB_IN, CAN_READER_USB,
                        USB_BASE + (offset * RECORD_BYTES),
                        Min(space, CAN_BUFFERS_USB_RECORDS - offset));
}

static bool StartUsbOut(void)
{
  uint32_t offset = usb.read % CAN_BUFFERS_USB_RECORDS;
  uint32_t block = usb.blocks_out % USB_BLOCKS;
  uint32_t count;

  if ((Usb_Used() == 0U) || (usb.stage_size[usb.stage_fill] != 0U) ||
      (usb.gap != 0U))
  {
    return false;
  }
  count = usb_counts[block];
  op.sum = usb_sums[block];
  op.size = count;
  op.type = OP_USB_OUT;
  if (!HyperRAM_DMA_Read(USB_BASE + (offset * RECORD_BYTES),
                         stage[usb.stage_fill], count * RECORD_BYTES))
  {
    op.type = OP_NONE;
    return false;
  }
  return true;
}

static bool StartTriggerIn(uint32_t now)
{
  uint32_t lag = CAN_CaptureBuffer_GetLag(CAN_READER_TRIGGER);
  uint32_t offset = trigger.total % CAN_BUFFERS_TRIGGER_RECORDS;

  if (((trigger.state != CAN_TRIGGER_ARMED) &&
       (trigger.state != CAN_TRIGGER_TRIGGERED)) ||
      (lag == 0U) ||
      ((lag < BATCH_RECORDS) && ((now - trigger.last_copy) < BATCH_WAIT_MS)))
  {
    return false;
  }
  trigger.last_copy = now;
  return StartFromQueue(OP_TRIGGER_IN, CAN_READER_TRIGGER,
                        TRIGGER_BASE + (offset * RECORD_BYTES),
                        PIECE_RECORDS - (offset % PIECE_RECORDS));
}

static bool StartSdIn(uint32_t now)
{
  uint32_t lag = CAN_CaptureBuffer_GetLag(CAN_READER_SD);
  uint32_t space = (CAN_BUFFERS_SD_BYTES - sd.used) / RECORD_BYTES;

  if (!sd.active || (lag == 0U) ||
      ((lag < BATCH_RECORDS) && ((now - sd.last_copy) < BATCH_WAIT_MS)))
  {
    return false;
  }
  if (space == 0U)
  {
    if (lag >= READER_DROP_AT)
    {
      uint32_t lost[2];

      sd.lost += LoseRecords(CAN_READER_SD, lost);
    }
    return false;
  }
  sd.last_copy = now;
  return StartFromQueue(OP_SD_IN, CAN_READER_SD, SD_BASE + sd.write,
                        Min(space, (CAN_BUFFERS_SD_BYTES - sd.write) /
                                       RECORD_BYTES));
}

static bool StartSdOut(void)
{
  uint32_t bytes = Min(Min(sd.used, CAN_BUFFERS_SD_CHUNK_BYTES),
                       CAN_BUFFERS_SD_BYTES - sd.read);

  if (!sd.active || sd.chunk_ready || (bytes == 0U) ||
      ((sd.used < CAN_BUFFERS_SD_CHUNK_BYTES) && !sd.partial))
  {
    return false;
  }
  op.size = bytes;
  op.type = OP_SD_OUT;
  if (!HyperRAM_DMA_Read(SD_BASE + sd.read, sd_chunk, bytes))
  {
    op.type = OP_NONE;
    return false;
  }
  return true;
}

static bool StartRead(void)
{
  uint32_t offset;

  if (!request.read)
  {
    return false;
  }
  if (trigger.state != CAN_TRIGGER_DONE)
  {
    request.read = false;
    return false;
  }
  offset = ((trigger.total - Trigger_Records()) + request.read_index) %
           CAN_BUFFERS_TRIGGER_RECORDS;
  /* The whole piece is read for its checksum, the PC gets its records from the
   * wanted one on. */
  op.skip = offset % PIECE_RECORDS;
  offset -= op.skip;
  op.size = Min(PIECE_RECORDS,
                (Trigger_Records() - request.read_index) + op.skip);
  op.sum = piece_sums[offset / PIECE_RECORDS];
  op.type = OP_READ;
  if (!HyperRAM_DMA_Read(TRIGGER_BASE + (offset * RECORD_BYTES),
                         read_buffer, op.size * RECORD_BYTES))
  {
    op.type = OP_NONE;
    return false;
  }
  return true;
}

/* A small pattern goes into the HyperRAM and back every few seconds, so a dead
 * memory is noticed before it is needed. */
static uint32_t TestWord(uint32_t i)
{
  return (check.seed + i) * 0x9E3779B1U;
}

static bool StartCheckIn(uint32_t now)
{
  if (check.written || ((now - check.tick) < TEST_EVERY_MS))
  {
    return false;
  }
  check.tick = now;
  check.seed += TEST_WORDS;
  for (uint32_t i = 0U; i < TEST_WORDS; i++)
  {
    test_buffer[i] = TestWord(i);
  }
  op.type = OP_CHECK_IN;
  if (!HyperRAM_DMA_Write(0U, test_buffer, sizeof(test_buffer)))
  {
    op.type = OP_NONE;
    return false;
  }
  return true;
}

static bool StartCheckOut(void)
{
  if (!check.written)
  {
    return false;
  }
  op.type = OP_CHECK_OUT;
  if (!HyperRAM_DMA_Read(0U, test_buffer, sizeof(test_buffer)))
  {
    op.type = OP_NONE;
    return false;
  }
  return true;
}

static void FinishCheckOut(void)
{
  uint32_t wrong = 0U;

  check.written = false;
  for (uint32_t i = 0U; i < TEST_WORDS; i++)
  {
    wrong += (test_buffer[i] != TestWord(i)) ? 1U : 0U;
  }
  if (wrong != 0U)
  {
    check.errors++;
    Health_HyperRamError(FAULT_MEMORY_TEST, wrong);
  }
}

/* False: the same read must be done again, because the fault may be in the
 * transfer and not in the memory. */
static bool ReadIsFinal(const void *data, uint32_t bytes, bool *good)
{
  *good = Sum(0U, data, bytes) == op.sum;
  if (!*good && !read_again)
  {
    read_again = true;
    return false;
  }
  read_again = false;
  if (!*good)
  {
    check.damaged++;
    Health_HyperRamError(FAULT_DATA_DAMAGED, op.size);
  }
  return true;
}

/* The records of a damaged block for the PC are dropped. Which frames they
 * were is unknown, so both channels count them. */
static void Usb_DropDamaged(void)
{
  uint32_t lost[2] = { op.size, op.size };

  usb.lost += op.size;
  Usb_Lost(lost, usb.read);
  usb.gap_at = usb.read;
  usb.gap = op.size;
}

/* The PC gets as many records as it expects, but none that look good. */
static void MarkDamaged(void)
{
  CAN_EventRecord record;

  (void)memset(&record, 0, sizeof(record));
  record.type = CAN_EVENT_DAMAGED;
  record.version = 2U;
  record.flags = CAN_FRAME_FLAG_EVENT;
  for (uint32_t i = 0U; i < op.size; i++)
  {
    (void)memcpy(&read_buffer[i * RECORD_BYTES], &record, sizeof(record));
  }
}

#if BA2_CAN_PLAYBACK
static void *play_data;   /* of the last OP_PLAY_OUT */

static bool StartPlayIn(void)
{
  uint32_t block;
  const void *data;

  if (!CAN_Play_CopyIn(&block, &data))
  {
    return false;
  }
  op.size = CAN_PLAY_BLOCK_RECORDS;
  op.sum = Sum(0U, data, CAN_PLAY_BLOCK_BYTES);
  op.type = OP_PLAY_IN;
  if (!HyperRAM_DMA_Write(SD_BASE + (block * CAN_PLAY_BLOCK_BYTES), data,
                          CAN_PLAY_BLOCK_BYTES))
  {
    op.type = OP_NONE;
    return false;
  }
  return true;
}

static bool StartPlayOut(void)
{
  uint32_t block;

  if (!CAN_Play_CopyOut(&block, &play_data, &op.sum))
  {
    return false;
  }
  op.size = CAN_PLAY_BLOCK_RECORDS;
  op.type = OP_PLAY_OUT;
  if (!HyperRAM_DMA_Read(SD_BASE + (block * CAN_PLAY_BLOCK_BYTES), play_data,
                         CAN_PLAY_BLOCK_BYTES))
  {
    op.type = OP_NONE;
    return false;
  }
  return true;
}

_Static_assert((CAN_BUFFERS_PLAY_BLOCKS * CAN_PLAY_BLOCK_BYTES) <=
               CAN_BUFFERS_SD_BYTES, "playback fits into the SD part");
#endif

bool CAN_Buffers_PlayCopyRunning(void)
{
  return (op.type == OP_PLAY_IN) || (op.type == OP_PLAY_OUT);
}

static void Finish(void)
{
  OpType type = op.type;
  uint32_t copy_errors = HyperRAM_DMA_GetErrors();
  bool good;

  op.type = OP_NONE;
  if (copy_errors != check.copy_errors)
  {
    check.copy_errors = copy_errors;
    Health_HyperRamError(FAULT_COPY_FAILED, copy_errors);
  }
  if (!HyperRAM_DMA_LastOk())
  {
    /* Nothing was advanced yet, so the same copy is tried again. */
    return;
  }

  switch (type)
  {
    case OP_USB_IN:
      CAN_CaptureBuffer_Advance(CAN_READER_USB, op.size);
      usb_counts[usb.blocks_in % USB_BLOCKS] = (uint8_t)op.size;
      usb_sums[usb.blocks_in % USB_BLOCKS] = op.sum;
      usb.blocks_in++;
      usb.write += op.size;
      usb.spilled += op.size;
      if (Usb_Used() > usb.max)
      {
        usb.max = Usb_Used();
      }
      break;

    case OP_USB_OUT:
      if (!ReadIsFinal(stage[usb.stage_fill], op.size * RECORD_BYTES, &good))
      {
        break;
      }
      usb.blocks_out++;
      if (!good)
      {
        Usb_DropDamaged();
        usb.read += op.size;
        break;
      }
      usb.read += op.size;
      usb.stage_size[usb.stage_fill] = op.size;
      usb.stage_fill ^= 1U;
      break;

    case OP_TRIGGER_IN:
      CAN_CaptureBuffer_Advance(CAN_READER_TRIGGER, op.size);
      if ((trigger.state == CAN_TRIGGER_TRIGGERED) && !trigger.position_known &&
          ((trigger.sequence - op.sequence) < op.size))
      {
        trigger.position = trigger.total + (trigger.sequence - op.sequence);
        trigger.position_known = true;
      }
      piece_sums[(trigger.total % CAN_BUFFERS_TRIGGER_RECORDS) /
                 PIECE_RECORDS] = op.sum;
      trigger.total += op.size;
      if ((trigger.state == CAN_TRIGGER_ARMED) &&
          (trigger.total >= (2U * CAN_BUFFERS_TRIGGER_RECORDS)))
      {
        /* Same place in the ring; the counter must not overflow after days. */
        trigger.total -= CAN_BUFFERS_TRIGGER_RECORDS;
      }
      break;

    case OP_SD_IN:
      CAN_CaptureBuffer_Advance(CAN_READER_SD, op.size);
      sd.write = (sd.write + (op.size * RECORD_BYTES)) % CAN_BUFFERS_SD_BYTES;
      sd.used += op.size * RECORD_BYTES;
      if (sd.used > sd.max)
      {
        sd.max = sd.used;
      }
      break;

    case OP_SD_OUT:
      sd.read = (sd.read + op.size) % CAN_BUFFERS_SD_BYTES;
      sd.used -= op.size;
      sd.chunk_size = op.size;
      sd.chunk_ready = true;
      break;

    case OP_READ:
      if (request.read && ReadIsFinal(read_buffer, op.size * RECORD_BYTES, &good))
      {
        request.read = false;
        if (!good)
        {
          MarkDamaged();
        }
        GS_USB_App_SendRecords(&read_buffer[op.skip * RECORD_BYTES],
                               (op.size - op.skip) * RECORD_BYTES);
      }
      break;

    case OP_CHECK_IN:
      check.written = true;
      break;

    case OP_CHECK_OUT:
      FinishCheckOut();
      break;

#if BA2_CAN_PLAYBACK
    case OP_PLAY_IN:
      CAN_Play_CopyInDone(op.sum);
      break;

    case OP_PLAY_OUT:
      if (ReadIsFinal(play_data, CAN_PLAY_BLOCK_BYTES, &good))
      {
        CAN_Play_CopyOutDone(good);
      }
      break;
#endif

    default:
      break;
  }
}

/* Waits for a running copy (about 0.2 ms at most, 20 ms when it hangs). */
static void FinishCopy(void)
{
  if (op.type != OP_NONE)
  {
    while (HyperRAM_DMA_Busy()) {}
    Finish();
  }
}

static bool waited;

bool CAN_Buffers_Waited(void)
{
  return waited;
}

void CAN_Buffers_Service(void)
{
  uint32_t now;

  waited = false;
  if (op.type != OP_NONE)
  {
    if (HyperRAM_DMA_Busy())
    {
      waited = true;
      return;
    }
    Finish();
  }

  now = HAL_GetTick();
  Requests_Apply();
  Trigger_CheckDone(now);
  DropForStuckReaders();

#if BA2_CAN_PLAYBACK
  /* Played frames have a deadline, and never fill more than their stage. */
  (void)StartPlayOut();
#endif
  /* One copy at a time, the parts take turns. */
  for (uint32_t i = 0U; (i < OP_COUNT) && (op.type == OP_NONE); i++)
  {
    next_op = (next_op + 1U) % (uint32_t)OP_COUNT;
    switch ((OpType)next_op)
    {
      case OP_USB_IN:     (void)StartUsbIn();         break;
      case OP_USB_OUT:    (void)StartUsbOut();        break;
      case OP_TRIGGER_IN: (void)StartTriggerIn(now);  break;
      case OP_SD_IN:      (void)StartSdIn(now);       break;
      case OP_SD_OUT:     (void)StartSdOut();         break;
      case OP_READ:       (void)StartRead();          break;
      case OP_CHECK_IN:   (void)StartCheckIn(now);    break;
      case OP_CHECK_OUT:  (void)StartCheckOut();      break;
#if BA2_CAN_PLAYBACK
      case OP_PLAY_IN:    (void)StartPlayIn();        break;
#endif
      default:            break;
    }
  }

#if BA2_TEST_HYPERRAM_READS
  if ((op.type == OP_NONE) && (trigger.state != CAN_TRIGGER_DONE))
  {
    static uint32_t position;

    position = (position + CAN_BUFFERS_READ_RECORDS) %
               (CAN_BUFFERS_TRIGGER_RECORDS - CAN_BUFFERS_READ_RECORDS);
    op.size = CAN_BUFFERS_READ_RECORDS;
    op.type = OP_TEST;
    if (!HyperRAM_DMA_Read(TRIGGER_BASE + (position * RECORD_BYTES),
                           read_buffer, sizeof(read_buffer)))
    {
      op.type = OP_NONE;
    }
  }
#endif
}

void CAN_Buffers_PollAll(void)
{
  CAN_Sniffer_Process();
  GS_USB_App_Task();
  CAN_Buffers_Service();
}

/* ---- USB reader -------------------------------------------------------- */

void CAN_Buffers_UsbFlush(void)
{
  FinishCopy();
  usb.spilling = false;
  usb.write = 0U;
  usb.read = 0U;
  usb.stage_fill = 0U;
  usb.stage_read = 0U;
  usb.stage_pos = 0U;
  usb.stage_size[0] = 0U;
  usb.stage_size[1] = 0U;
  usb.blocks_in = 0U;
  usb.blocks_out = 0U;
  usb.taken = 0U;
  usb.loss[0] = 0U;
  usb.loss[1] = 0U;
  usb.loss_waits = false;
  usb.gap = 0U;
  usb.find_marker = false;
  read_again = false;
  if (usb.active)
  {
    CAN_CaptureBuffer_SetReader(CAN_READER_USB, true);
  }
}

void CAN_Buffers_UsbStart(void)
{
  usb.active = true;
  CAN_Buffers_UsbFlush();
}

void CAN_Buffers_UsbStop(void)
{
  usb.active = false;
  CAN_Buffers_UsbFlush();
  CAN_CaptureBuffer_SetReader(CAN_READER_USB, false);
}

const CAN_SnifferFrame *CAN_Buffers_UsbPeek(void)
{
  const CAN_SnifferFrame *frame;

  for (;;)
  {
    if (!usb.active)
    {
      return NULL;
    }
    if ((usb.gap != 0U) && (!usb.spilling || (usb.taken == usb.gap_at)))
    {
      usb.taken += usb.gap;
      usb.gap = 0U;
      usb.find_marker = true;
    }
    if (usb.spilling)
    {
      frame = (usb.stage_size[usb.stage_read] != 0U)
          ? &stage[usb.stage_read][usb.stage_pos] : NULL;
    }
    else
    {
      uint32_t count = 0U;

      frame = CAN_CaptureBuffer_PeekRun(CAN_READER_USB, &count);
    }

    if (frame == NULL)
    {
      return NULL;
    }
    if ((frame->flags & CAN_FRAME_FLAG_EVENT) != 0U)
    {
      CAN_EventRecord event;

      (void)memcpy(&event, frame, sizeof(event));
      usb.marker_us = (uint32_t)event.time_us;
      usb.find_marker = false;
      return frame;
    }
    if (!usb.find_marker)
    {
      return frame;
    }
    if ((frame->flags & CAN_FRAME_FLAG_TX) == 0U)
    {
      uint32_t i =
          ((frame->flags & CAN_FRAME_FLAG_CHANNEL_2) != 0U) ? 1U : 0U;

      usb.lost++;
      usb.lost_frames[i]++;
      usb.loss[i]++;
    }
    CAN_Buffers_UsbRelease();
  }
}

uint32_t CAN_Buffers_UsbTime(const CAN_SnifferFrame *frame)
{
  /* 5 ms on top for the frames that arrive while the FIFO is emptied. */
  return CAN_Sniffer_FullTime(frame->timestamp,
                              usb.marker_us + CAN_SNIFFER_MARKER_US + 5000U);
}

uint32_t CAN_Buffers_UsbMarker(void)
{
  return usb.marker_us;
}

void CAN_Buffers_UsbRelease(void)
{
  if (!usb.spilling)
  {
    CAN_CaptureBuffer_Advance(CAN_READER_USB, 1U);
    return;
  }

  usb.stage_pos++;
  usb.taken++;
  if (usb.stage_pos >= usb.stage_size[usb.stage_read])
  {
    usb.stage_size[usb.stage_read] = 0U;
    usb.stage_pos = 0U;
    usb.stage_read ^= 1U;
  }
}

bool CAN_Buffers_UsbTakeLoss(uint32_t lost[2])
{
  if (!usb.loss_waits || usb.find_marker || (usb.gap != 0U) ||
      (usb.spilling && ((int32_t)(usb.taken - usb.loss_at) < 0)))
  {
    return false;
  }
  usb.loss_waits = false;
  for (uint32_t i = 0U; i < 2U; i++)
  {
    lost[i] = usb.loss[i];
    usb.loss[i] = 0U;
  }
  return true;
}

uint32_t CAN_Buffers_UsbLostFrames(uint8_t index)
{
  return usb.lost_frames[index];
}

void CAN_Buffers_GetChecks(uint32_t *damaged, uint32_t *test_errors)
{
  *damaged = check.damaged;
  *test_errors = check.errors;
}

bool CAN_Buffers_UsbEmpty(void)
{
  return !usb.spilling && (CAN_CaptureBuffer_GetLag(CAN_READER_USB) == 0U);
}

/* ---- SD card reader ---------------------------------------------------- */

void CAN_Buffers_SdStart(void)
{
#if BA2_CAN_PLAYBACK
  static const CAN_PlayConfig forget = { 1U, 0U, 0U, 0U };

  /* What is loaded for a playback is overwritten now. */
  (void)CAN_Play_Prepare(&forget);
#endif
  FinishCopy();
  sd.write = 0U;
  sd.read = 0U;
  sd.used = 0U;
  sd.chunk_ready = false;
  sd.partial = false;
  sd.last_copy = HAL_GetTick();
  sd.active = true;
  CAN_CaptureBuffer_SetReader(CAN_READER_SD, true);
}

void CAN_Buffers_SdStop(void)
{
  FinishCopy();
  sd.active = false;
  sd.chunk_ready = false;
  CAN_CaptureBuffer_SetReader(CAN_READER_SD, false);
}

const uint8_t *CAN_Buffers_SdTakeChunk(uint32_t *bytes, bool partial)
{
  sd.partial = partial;
  if (!sd.chunk_ready)
  {
    return NULL;
  }
  *bytes = sd.chunk_size;
  return sd_chunk;
}

void CAN_Buffers_SdReleaseChunk(void)
{
  sd.chunk_ready = false;
}

bool CAN_Buffers_SdEmpty(void)
{
  return (sd.used == 0U) && !sd.chunk_ready && (op.type != OP_SD_IN) &&
         (op.type != OP_SD_OUT) &&
         (CAN_CaptureBuffer_GetLag(CAN_READER_SD) == 0U);
}

bool CAN_Buffers_SdActive(void)
{
  return sd.active;
}

/* ---- status ------------------------------------------------------------ */

void CAN_Buffers_GetStatus(CAN_BuffersStatus *status)
{
  (void)memset(status, 0, sizeof(*status));
  status->magic = 0x42324142U;
  status->version = 1U;
  status->trigger_state = request.arm ? (uint8_t)CAN_TRIGGER_ARMED
                                      : (uint8_t)trigger.state;
  status->trigger_cause = trigger.cause;
  status->trigger_channel = trigger.channel;
  status->trigger_records = Trigger_Records();
  status->trigger_index = Trigger_Index();
  status->trigger_lost = trigger.lost;
  status->usb_used = Usb_Used();
  status->usb_max = usb.max;
  status->usb_spilled = usb.spilled;
  status->usb_lost = usb.lost;
  status->sd_state = (uint32_t)SD_Logger_GetState();
  status->sd_used = sd.used;
  status->sd_max = sd.max;
  status->sd_written_kib = SD_Logger_GetWrittenKiB();
  status->sd_lost = sd.lost;
  status->dma_errors = HyperRAM_DMA_GetErrors();
}

void CAN_Buffers_Log(void)
{
  static const char *const states[] = { "off", "armed", "triggered", "done" };
  CAN_BuffersStatus s;

  CAN_Buffers_GetStatus(&s);
  Console_Printf("HRBUF usb=%lu usbMax=%lu spilled=%lu usbLost=%lu "
                 "trig=%s rec=%lu trigLost=%lu sd=%s sdUsed=%lu sdMax=%lu "
                 "sdKiB=%lu sdLost=%lu sdWriteMax=%lums dmaErr=%lu\r\n",
                 (unsigned long)s.usb_used, (unsigned long)s.usb_max,
                 (unsigned long)s.usb_spilled, (unsigned long)s.usb_lost,
                 states[s.trigger_state & 3U],
                 (unsigned long)s.trigger_records,
                 (unsigned long)s.trigger_lost,
                 SD_Logger_StateName(),
                 (unsigned long)s.sd_used, (unsigned long)s.sd_max,
                 (unsigned long)s.sd_written_kib, (unsigned long)s.sd_lost,
                 (unsigned long)SD_Logger_GetAndResetMaxWriteMs(),
                 (unsigned long)s.dma_errors);
}

void CAN_Buffers_Init(void)
{
  static const CAN_TriggerConfig default_trigger =
  {
    (BA2_TRIGGER_AT_BOOT == 1) ? CAN_TRIGGER_ON_BUS_ERROR : 0U,
    0U, 0U, 0U, 3U, DEFAULT_POST_MS
  };

  CAN_CaptureBuffer_SetReader(CAN_READER_USB, false);
  Console_Printf("HyperRAM use : USB %lu, trigger %lu, SD %lu records\r\n",
                 (unsigned long)CAN_BUFFERS_USB_RECORDS,
                 (unsigned long)CAN_BUFFERS_TRIGGER_RECORDS,
                 (unsigned long)(CAN_BUFFERS_SD_BYTES / RECORD_BYTES));
  if (BA2_TRIGGER_AT_BOOT != 0)
  {
    Trigger_Arm(&default_trigger);
  }
}

#endif /* BA2_HYPERRAM_BUFFERS */
