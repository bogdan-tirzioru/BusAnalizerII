#include "can_capture_buffer.h"

#include <stddef.h>

_Static_assert(sizeof(CAN_SnifferFrame) == 72U,
               "CAN_SnifferFrame CAN FD ABI mismatch");

_Static_assert((CAN_CAPTURE_CAPACITY &
                (CAN_CAPTURE_CAPACITY - 1U)) == 0U,
               "CAN capture capacity must be a power of two");

static CAN_SnifferFrame capture_buffer[CAN_CAPTURE_CAPACITY];
static volatile uint32_t write_sequence;
static volatile uint32_t read_sequences[CAN_READER_COUNT];
static bool reader_active[CAN_READER_COUNT] = { true, false, false };
#define read_sequence (read_sequences[CAN_READER_USB])
static volatile uint32_t dropped_frames;
static uint32_t high_watermark;
static uint32_t most;

static uint32_t CAN_CaptureBuffer_GetMaxLag(void)
{
  uint32_t max = 0U;

  for (uint32_t i = 0U; i < (uint32_t)CAN_READER_COUNT; i++)
  {
    if (reader_active[i])
    {
      uint32_t lag = write_sequence - read_sequences[i];

      if (lag > max)
      {
        max = lag;
      }
    }
  }
  return max;
}

void CAN_CaptureBuffer_SetReader(CAN_CaptureReader reader, bool active)
{
  read_sequences[reader] = write_sequence;
  reader_active[reader] = active;
}

uint32_t CAN_CaptureBuffer_GetLag(CAN_CaptureReader reader)
{
  return reader_active[reader] ? (write_sequence - read_sequences[reader]) : 0U;
}

const CAN_SnifferFrame *CAN_CaptureBuffer_PeekRun(CAN_CaptureReader reader,
                                                  uint32_t *count)
{
  uint32_t lag = CAN_CaptureBuffer_GetLag(reader);
  uint32_t index = read_sequences[reader] & (CAN_CAPTURE_CAPACITY - 1U);
  uint32_t to_end = CAN_CAPTURE_CAPACITY - index;

  *count = (lag < to_end) ? lag : to_end;
  return (lag != 0U) ? &capture_buffer[index] : NULL;
}

void CAN_CaptureBuffer_Advance(CAN_CaptureReader reader, uint32_t count)
{
  read_sequences[reader] += count;
}

uint32_t CAN_CaptureBuffer_GetReadSequence(CAN_CaptureReader reader)
{
  return read_sequences[reader];
}

uint32_t CAN_CaptureBuffer_GetWriteSequence(void)
{
  return write_sequence;
}

void CAN_CaptureBuffer_Init(void)
{
  CAN_CaptureBuffer_Clear();
  dropped_frames = 0U;
}

CAN_SnifferFrame *CAN_CaptureBuffer_BeginPush(void)
{
  if (CAN_CaptureBuffer_GetMaxLag() >= CAN_CAPTURE_CAPACITY)
  {
    return NULL;
  }

  return &capture_buffer[write_sequence & (CAN_CAPTURE_CAPACITY - 1U)];
}

void CAN_CaptureBuffer_CommitPush(void)
{
  uint32_t count;

  write_sequence++;
  count = CAN_CaptureBuffer_GetMaxLag();
  if (count > high_watermark)
  {
    high_watermark = count;
    if (count > most)
    {
      most = count;
    }
  }
}

void CAN_CaptureBuffer_RecordDrop(void)
{
  dropped_frames++;
}

const CAN_SnifferFrame *CAN_CaptureBuffer_Peek(void)
{
  if (read_sequence == write_sequence)
  {
    return NULL;
  }

  return &capture_buffer[read_sequence & (CAN_CAPTURE_CAPACITY - 1U)];
}

void CAN_CaptureBuffer_Release(void)
{
  if (read_sequence != write_sequence)
  {
    read_sequence++;
  }
}

bool CAN_CaptureBuffer_Push(const CAN_SnifferFrame *frame)
{
  CAN_SnifferFrame *slot;

  if (frame == NULL)
  {
    return false;
  }

  slot = CAN_CaptureBuffer_BeginPush();
  if (slot == NULL)
  {
    CAN_CaptureBuffer_RecordDrop();
    return false;
  }

  *slot = *frame;
  CAN_CaptureBuffer_CommitPush();
  return true;
}

bool CAN_CaptureBuffer_Pop(CAN_SnifferFrame *frame)
{
  const CAN_SnifferFrame *slot;

  if (frame == NULL)
  {
    return false;
  }

  slot = CAN_CaptureBuffer_Peek();
  if (slot == NULL)
  {
    return false;
  }

  *frame = *slot;
  CAN_CaptureBuffer_Release();
  return true;
}

void CAN_CaptureBuffer_Clear(void)
{
  write_sequence = 0U;
  for (uint32_t i = 0U; i < (uint32_t)CAN_READER_COUNT; i++)
  {
    read_sequences[i] = 0U;
  }
  high_watermark = 0U;
}

uint32_t CAN_CaptureBuffer_GetCount(void)
{
  return CAN_CaptureBuffer_GetMaxLag();
}

uint32_t CAN_CaptureBuffer_GetFree(void)
{
  return CAN_CAPTURE_CAPACITY - CAN_CaptureBuffer_GetCount();
}

uint32_t CAN_CaptureBuffer_GetDropped(void)
{
  return dropped_frames;
}

uint32_t CAN_CaptureBuffer_GetDroppedCount(void)
{
  return CAN_CaptureBuffer_GetDropped();
}

uint32_t CAN_CaptureBuffer_GetAndResetHighWater(void)
{
  uint32_t high_water = high_watermark;

  high_watermark = CAN_CaptureBuffer_GetCount();
  return high_water;
}

uint32_t CAN_CaptureBuffer_GetMost(void)
{
  return most;
}
