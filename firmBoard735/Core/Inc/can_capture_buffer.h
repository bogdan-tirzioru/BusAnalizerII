#ifndef CAN_CAPTURE_BUFFER_H
#define CAN_CAPTURE_BUFFER_H

#include <stdbool.h>
#include <stdint.h>

/*
 * BA1-compatible internal capture queue.
 *
 * BA2 uses the full BA1 depth: 4096 x 72-byte CAN FD records = 288 KiB.
 * The console storage has its own dedicated RAM_D2 section so it does not
 * compete with this queue for AXI SRAM.
 * The power-of-two depth permits a single mask operation per access.
 */
#define CAN_CAPTURE_CAPACITY        4096U
#define CAN_CAPTURE_BUFFER_CAPACITY CAN_CAPTURE_CAPACITY

typedef struct
{
  uint32_t id;
  uint16_t timestamp;
  uint8_t dlc;
  uint8_t flags;
  uint8_t data[64];
} CAN_SnifferFrame;

enum
{
  CAN_FRAME_FLAG_EXTENDED  = (1U << 0),
  CAN_FRAME_FLAG_RTR       = (1U << 1),
  CAN_FRAME_FLAG_FD        = (1U << 2),
  CAN_FRAME_FLAG_BRS       = (1U << 3),
  CAN_FRAME_FLAG_ESI       = (1U << 4),
  /* Set for logical CAN channel 2 (FDCAN3); clear for channel 1 (FDCAN1). */
  CAN_FRAME_FLAG_CHANNEL_2 = (1U << 5),
  /* Sent by BA2 itself (can_tx.h). */
  CAN_FRAME_FLAG_TX        = (1U << 6),
  /* Not a CAN frame but a CAN_EventRecord (can_buffers.h). */
  CAN_FRAME_FLAG_EVENT     = (1U << 7)
};

/*
 * Independent readers of the queue. A slot is free again when every active
 * reader has passed it. USB is active after Init() and is the reader of the
 * Peek/Release/Pop calls below; the others are used by can_buffers.c.
 */
typedef enum
{
  CAN_READER_USB = 0,
  CAN_READER_TRIGGER,
  CAN_READER_SD,
  CAN_READER_COUNT
} CAN_CaptureReader;

/* An activated reader starts with the next record that is written. */
void CAN_CaptureBuffer_SetReader(CAN_CaptureReader reader, bool active);
/* Records that wait for this reader, 0 when it is not active. */
uint32_t CAN_CaptureBuffer_GetLag(CAN_CaptureReader reader);
/* Oldest records of this reader that are contiguous in memory. */
const CAN_SnifferFrame *CAN_CaptureBuffer_PeekRun(CAN_CaptureReader reader,
                                                  uint32_t *count);
void CAN_CaptureBuffer_Advance(CAN_CaptureReader reader, uint32_t count);
uint32_t CAN_CaptureBuffer_GetReadSequence(CAN_CaptureReader reader);
uint32_t CAN_CaptureBuffer_GetWriteSequence(void);

void CAN_CaptureBuffer_Init(void);

/*
 * Zero-copy producer API. Fill the slot returned by BeginPush(), then publish
 * it with CommitPush(). If BeginPush() returns NULL, consume/acknowledge the
 * hardware frame into a scratch record and call RecordDrop().
 */
CAN_SnifferFrame *CAN_CaptureBuffer_BeginPush(void);
void CAN_CaptureBuffer_CommitPush(void);
void CAN_CaptureBuffer_RecordDrop(void);

/*
 * Zero-copy consumer API. Peek() remains valid until Release() advances the
 * queue.
 */
const CAN_SnifferFrame *CAN_CaptureBuffer_Peek(void);
void CAN_CaptureBuffer_Release(void);

/* Compatibility helpers for the existing HyperRAM and diagnostic consumers. */
bool CAN_CaptureBuffer_Push(const CAN_SnifferFrame *frame);
bool CAN_CaptureBuffer_Pop(CAN_SnifferFrame *frame);

void CAN_CaptureBuffer_Clear(void);
uint32_t CAN_CaptureBuffer_GetCount(void);
uint32_t CAN_CaptureBuffer_GetFree(void);
uint32_t CAN_CaptureBuffer_GetDropped(void);
uint32_t CAN_CaptureBuffer_GetDroppedCount(void);
uint32_t CAN_CaptureBuffer_GetAndResetHighWater(void);
/* Most records that ever waited. */
uint32_t CAN_CaptureBuffer_GetMost(void);

#endif
