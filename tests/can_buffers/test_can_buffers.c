/*
 * PC test of can_buffers.c with a simulated HyperRAM, clock, PC and SD card.
 * Time runs in steps of 100 us; every record carries a counter, so lost,
 * doubled and swapped records are found.
 */
#include "can_buffers.h"
#include "can_sniffer.h"
#include "gs_usb_app.h"
#include "health.h"
#include "hyperram_dma.h"
#include "sd_logger.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __func__, \
                      __LINE__, #c); exit(1); } } while (0)

static uint32_t now_100us = 10000U;
static uint8_t hyperram[BA2_HYPERRAM_SIZE_BYTES];
static bool dma_busy, dma_write, dma_ok = true, dma_dead;
static uint32_t dma_address, dma_size, dma_done_at, dma_fail_every, dma_count;
static uint8_t *dma_data;
/* A bit falls over in every n-th copy: in the memory for good, or only while it
 * is read. */
static uint32_t flip_written_every, flip_read_every, writes, reads;
static uint32_t report_test, report_damaged;
void Health_HyperRamError(FaultLog_Fault fault, uint32_t detail)
{
  CHECK(detail != 0U);
  report_test += (fault == FAULT_MEMORY_TEST);
  report_damaged += (fault == FAULT_DATA_DAMAGED);
}
void Health_FeedWatchdog(void) {}
void FaultLog_Add(FaultLog_Part p, FaultLog_Fault f, FaultLog_Action a, uint32_t x, uint32_t y)
{ CHECK((p == PART_CAN_J4 || p == PART_CAN_J5) && f == FAULT_FRAMES_LOST && a == ACTION_NONE && x && y == LOST_IN_HYPERRAM); }

uint32_t HAL_GetTick(void) { return now_100us / 10U; }

static bool Start(uint32_t address, void *data, uint32_t size, bool write)
{
  CHECK(!dma_busy);
  CHECK((address % 4U == 0U) && (size % 4U == 0U) && (size > 0U));
  /* Only the memory test may use the part at the start. */
  CHECK((address >= CAN_BUFFERS_RESERVED_BYTES) || (address + size <= CAN_BUFFERS_RESERVED_BYTES));
  CHECK(address + size <= sizeof(hyperram));
  dma_address = address; dma_data = data; dma_size = size; dma_write = write;
  dma_busy = true;
  dma_done_at = now_100us + 1U + (uint32_t)(rand() % 2);
  return true;
}
bool HyperRAM_DMA_Write(uint32_t a, const void *d, uint32_t s)
{ return Start(a, (void *)(uintptr_t)d, s, true); }
bool HyperRAM_DMA_Read(uint32_t a, void *d, uint32_t s)
{ return Start(a, d, s, false); }
static bool waiting;
bool HyperRAM_DMA_Busy(void)
{
  if (dma_busy && waiting) { now_100us++; }
  if (dma_busy && (now_100us >= dma_done_at))
  {
    dma_count++;
    dma_ok = !dma_dead &&
             ((dma_fail_every == 0U) || (dma_count % dma_fail_every != 0U));
    if (dma_ok)
    {
      if (dma_write)
      {
        memcpy(&hyperram[dma_address], dma_data, dma_size);
        if (flip_written_every && (++writes % flip_written_every == 0U))
        { hyperram[dma_address + (uint32_t)rand() % dma_size] ^= 4U; }
      }
      else
      {
        memcpy(dma_data, &hyperram[dma_address], dma_size);
        if (flip_read_every && (++reads % flip_read_every == 0U))
        { dma_data[(uint32_t)rand() % dma_size] ^= 4U; }
      }
    }
    dma_busy = false;
  }
  return dma_busy;
}
bool HyperRAM_DMA_LastOk(void) { return dma_ok; }
uint32_t HyperRAM_DMA_GetErrors(void) { return 0U; }
SD_LoggerState SD_Logger_GetState(void) { return SD_LOGGER_IDLE; }
const char *SD_Logger_StateName(void) { return "idle"; }
uint32_t SD_Logger_GetWrittenKiB(void) { return 0U; }
uint32_t SD_Logger_GetAndResetMaxWriteMs(void) { return 0U; }
void CAN_Sniffer_Process(void) {}
void GS_USB_App_Task(void) {}
void Console_Printf(const char *f, ...)
{ va_list a; va_start(a, f); printf("    "); vprintf(f, a); va_end(a); }

/* ---- the CAN side ---- */
static uint32_t next_counter;
static uint32_t events;
bool CAN_Sniffer_PushEvent(uint32_t type, uint8_t flag, uint32_t psr,
                           uint32_t ecr, uint32_t count)
{
  CAN_EventRecord e = {0};
  CAN_SnifferFrame *slot = CAN_CaptureBuffer_BeginPush();
  (void)psr; (void)ecr; (void)count;
  if (slot == NULL) { return false; }
  e.type = type; e.flags = CAN_FRAME_FLAG_EVENT | flag;
  e.time_us = now_100us * 100ULL;
  memcpy(slot, &e, sizeof(e));
  CAN_CaptureBuffer_CommitPush();
  events++;
  return true;
}
static void PushFrame(uint32_t id)
{
  uint32_t frame_time;
  CAN_SnifferFrame *slot = CAN_CaptureBuffer_BeginPush();
  if (slot == NULL) { CAN_CaptureBuffer_RecordDrop(); next_counter++; return; }
  memset(slot, 0, sizeof(*slot));
  slot->id = id;
  slot->timestamp = (uint16_t)(now_100us * 100U);
  frame_time = now_100us * 100U; memcpy(&slot->data[4], &frame_time, 4);
  slot->flags = CAN_FRAME_FLAG_CHANNEL_2;
  memcpy(slot->data, &next_counter, 4);
  next_counter++;
  CAN_Buffers_OnFrame(slot, CAN_CaptureBuffer_GetWriteSequence());
  CAN_CaptureBuffer_CommitPush();
}
static uint32_t Counter(const CAN_SnifferFrame *f)
{ uint32_t c; memcpy(&c, f->data, 4); return c; }

/* ---- the PC and the card ---- */
static uint32_t usb_expected, usb_got, usb_missing, usb_told;
static void TakeLoss(void)
{
  uint32_t lost[2];
  if (CAN_Buffers_UsbTakeLoss(lost)) { usb_told += lost[1]; }
}
static void UsbTake(uint32_t frames)
{
  const CAN_SnifferFrame *f;
  while ((frames != 0U) && ((f = CAN_Buffers_UsbPeek()) != NULL))
  {
    TakeLoss();
    if ((f->flags & CAN_FRAME_FLAG_EVENT) != 0U) { CAN_Buffers_UsbRelease(); continue; }
    frames--;
    CHECK(memcmp(&f->data[4], &(uint32_t){ CAN_Buffers_UsbTime(f) }, 4) == 0);
    CHECK((int32_t)(Counter(f) - usb_expected) >= 0);
    usb_missing += Counter(f) - usb_expected;
    CHECK(usb_told >= usb_missing);   /* told before the next frame */
    usb_expected = Counter(f) + 1U;
    usb_got++;
    CAN_Buffers_UsbRelease();
  }
}
static uint8_t *file; static uint32_t file_size;
static bool CardWrite(bool partial)
{
  uint32_t n = 0U;
  const uint8_t *c = CAN_Buffers_SdTakeChunk(&n, partial);
  if (c == NULL) { return false; }
  file = realloc(file, file_size + n); CHECK(file != NULL);
  memcpy(file + file_size, c, n); file_size += n;
  CAN_Buffers_SdReleaseChunk();
  return true;
}
static uint32_t FileCheck(uint32_t first)
{
  uint32_t frames = 0U;
  CHECK(file_size % sizeof(CAN_SnifferFrame) == 0U);
  for (uint32_t o = 0U; o < file_size; o += sizeof(CAN_SnifferFrame))
  {
    CAN_SnifferFrame f; memcpy(&f, file + o, sizeof(f));
    if ((f.flags & CAN_FRAME_FLAG_EVENT) != 0U) { continue; }
    CHECK(Counter(&f) == first + frames);
    frames++;
  }
  return frames;
}

/* One step: 1.4 frames per 100 us = 14,000 frames/s, both channels full. */
static uint32_t fraction, last_marker;
static void Traffic(void)
{
  /* Like can_sniffer.c: again and again until there is room for it. */
  if (((now_100us - last_marker) >= 200U) &&
      CAN_Sniffer_PushEvent(CAN_EVENT_TIME, 0U, 0U, 0U, 0U))
  { last_marker = now_100us; }
  fraction += 14U;
  while (fraction >= 10U) { fraction -= 10U; PushFrame(0x100U); }
}
static void Step(void)
{
  for (int i = 0; i < 3; i++) { CAN_Buffers_Service(); }
  now_100us++;
}
static void Settle(void)
{ for (int i = 0; i < 40000; i++) { UsbTake(8U); Step(); } }

static uint8_t answer[CAN_BUFFERS_READ_RECORDS * 72U]; static uint32_t answer_size;
void GS_USB_App_SendRecords(uint8_t *d, uint32_t n)
{ memcpy(answer, d, n); answer_size = n; }

static void Reset(void)
{
  waiting = true;
  CAN_Buffers_UsbStop(); CAN_Buffers_SdStop();
  waiting = false;
  CAN_Buffers_UsbStart();
  usb_expected = next_counter; usb_got = usb_missing = usb_told = 0U;
  file_size = 0U; last_marker = now_100us - 200U;
}

static void TestStalls(uint32_t stall_ms, bool expect_loss)
{
  uint32_t first = next_counter; CAN_BuffersStatus s0, s;
  Reset(); CAN_Buffers_GetStatus(&s0);
  for (uint32_t i = 0U; i < 300000U; i++)   /* 30 s */
  {
    Traffic();
    if ((i % 150000U) >= stall_ms * 10U) { UsbTake(3U); }
    Step();
  }
  Settle(); CAN_Buffers_GetStatus(&s);
  printf("  stall %u ms: sent %u got %u missing %u, most in HyperRAM %u\n",
         stall_ms, next_counter - first, usb_got, usb_missing, s.usb_max);
  CHECK(usb_got + usb_missing == next_counter - first);
  CHECK(usb_missing == s.usb_lost - s0.usb_lost);
  CHECK(usb_missing == usb_told);
  CHECK((usb_missing != 0U) == expect_loss);
  CHECK(s.usb_used == 0U);
}

static void TestTrigger(void)
{
  CAN_TriggerConfig c = { CAN_TRIGGER_ON_ID, 0x7A4U, 0x7FFU, 0U, 1U, 1000U };
  CAN_BuffersStatus s; uint32_t trigger_counter, first = 0U, frames = 0U, i;
  Reset(); CAN_Buffers_RequestArm(&c);
  for (i = 0U; i < 130000U; i++) { Traffic(); UsbTake(3U); Step(); }
  c.id = 0x7A5U; CAN_Buffers_RequestArm(&c);   /* must keep the recording */
  for (i = 0U; i < 5000U; i++) { Traffic(); UsbTake(3U); Step(); }
  CAN_Buffers_GetStatus(&s); CHECK(s.trigger_state == CAN_TRIGGER_ARMED);
  CHECK(!CAN_Buffers_RequestRead(0U));
  trigger_counter = next_counter; PushFrame(0x7A5U);
  for (i = 0U; i < 12000U; i++) { Traffic(); UsbTake(3U); Step(); }
  CAN_Buffers_GetStatus(&s); CHECK(s.trigger_state == CAN_TRIGGER_DONE);
  /* At the old end a part of a piece can be missing. */
  CHECK(s.trigger_records <= CAN_BUFFERS_TRIGGER_RECORDS);
  CHECK(s.trigger_records > CAN_BUFFERS_TRIGGER_RECORDS - CAN_BUFFERS_READ_RECORDS);
  for (uint32_t n = 0U; n < s.trigger_records; )
  {
    answer_size = 0U; CHECK(CAN_Buffers_RequestRead(n));
    for (i = 0U; (i < 100U) && (answer_size == 0U); i++) { Step(); }
    CHECK(answer_size >= 72U);
    for (uint32_t o = 0U; o < answer_size; o += 72U, n++)
    {
      CAN_SnifferFrame f; memcpy(&f, &answer[o], 72U);
      if (n == s.trigger_index)
      { CHECK(f.id == 0x7A5U); CHECK(Counter(&f) == trigger_counter); }
      if ((f.flags & CAN_FRAME_FLAG_EVENT) != 0U) { continue; }
      if (frames == 0U) { first = Counter(&f); }
      CHECK(Counter(&f) == first + frames); frames++;
    }
  }
  CHECK(!CAN_Buffers_RequestRead(s.trigger_records));
  CHECK(first + frames - trigger_counter > 13900U);
  CHECK(first + frames - trigger_counter < 14500U);
  Settle(); CHECK(usb_missing == 0U);
  printf("  trigger: %u frames, no gap\n", frames);
}

/* Bits that fall over must never reach the PC as frames. */
static void TestDamage(void)
{
  uint32_t damaged, test_errors, before; CAN_TriggerConfig c = { CAN_TRIGGER_ON_ID, 0x100U, 0x7FFU, 0U, 1U, 3000U };
  CAN_BuffersStatus s; uint32_t bad = 0U, last = 0U;
  CAN_Buffers_GetChecks(&before, &test_errors);
  Reset(); flip_read_every = 7U;             /* the second reading is good */
  for (uint32_t i = 0U; i < 100000U; i++)
  { Traffic(); if (i % 30000U > 10000U) { UsbTake(3U); } Step(); }
  Settle(); CAN_Buffers_GetChecks(&damaged, &test_errors);
  CHECK(usb_missing == 0U && usb_told == 0U && damaged == before);
  flip_read_every = 0U; report_test = 0U; report_damaged = 0U;

  Reset(); flip_written_every = 50U;
  for (uint32_t i = 0U; i < 300000U; i++)
  {
    Traffic(); if (i % 30000U > 10000U) { UsbTake(3U); } Step();
    if (i == 150000U) { CAN_Buffers_RequestArm(&c); }
  }
  flip_written_every = 0U; Settle();
  CAN_Buffers_GetChecks(&damaged, &test_errors); CAN_Buffers_GetStatus(&s);
  printf("  damage: %u blocks, %u frames missing, %u told, %u memory tests failed\n",
         damaged - before, usb_missing, usb_told, report_test);
  CHECK(damaged > before && report_damaged == damaged - before);
  CHECK(usb_missing > 0U && usb_told >= usb_missing);
  CHECK(s.trigger_state == CAN_TRIGGER_DONE);
  for (uint32_t n = 0U; n < s.trigger_records; )
  {
    answer_size = 0U; CHECK(CAN_Buffers_RequestRead(n));
    for (uint32_t i = 0U; (i < 100U) && (answer_size == 0U); i++) { Step(); }
    CHECK(answer_size >= 72U);
    for (uint32_t o = 0U; o < answer_size; o += 72U, n++)
    {
      CAN_SnifferFrame f; CAN_EventRecord e;
      memcpy(&f, &answer[o], 72U); memcpy(&e, &answer[o], 72U);
      if ((f.flags & CAN_FRAME_FLAG_EVENT) != 0U) { bad += e.type == CAN_EVENT_DAMAGED; continue; }
      CHECK(last == 0U || Counter(&f) > last); last = Counter(&f);
      CHECK(f.id == 0x100U);
    }
  }
  CHECK(bad > 0U && bad < s.trigger_records / 2U);
  printf("  damage: %u of %u records of the recording marked\n", bad, s.trigger_records);
}

/* The HyperRAM fails while nobody uses it. */
static void TestMemoryTest(void)
{
  Reset(); report_test = 0U; flip_written_every = 1U;
  for (uint32_t i = 0U; i < 200000U; i++) { Step(); }
  flip_written_every = 0U; for (uint32_t i = 0U; i < 60000U; i++) { Step(); }
  printf("  memory test: %u errors found in 20 s\n", report_test);
  CHECK(report_test >= 3U && report_test <= 5U);
}

static void TestCard(uint32_t dma_fail)
{
  uint32_t first, busy = 0U; CAN_BuffersStatus s;
  dma_fail_every = dma_fail; Reset(); first = next_counter;
  CAN_Buffers_SdStart();
  for (uint32_t i = 0U; i < 200000U; i++)
  {
    Traffic(); UsbTake(3U); Step();
    /* 1.5 ms per 8 KiB, and a pause of 1.5 s every 5 s */
    if (busy != 0U) { busy--; }
    else if (CardWrite(false)) { busy = 15U; }
    if ((i % 50000U) == 49999U) { busy = 15000U; }
  }
  for (uint32_t i = 0U; i < 40000U; i++)
  { UsbTake(8U); Step(); (void)CardWrite(true); }
  CAN_Buffers_GetStatus(&s);
  CHECK(CAN_Buffers_SdEmpty()); CHECK(s.sd_lost == 0U);
  CHECK(FileCheck(first) == next_counter - first);
  CHECK(usb_missing == 0U);
  printf("  card: %u frames in the file, most waiting %u bytes\n",
         next_counter - first, s.sd_max);
  dma_fail_every = 0U;
}

static void TestDeadMemory(void)
{
  uint32_t before = CAN_CaptureBuffer_GetDropped();
  Reset(); dma_dead = true;
  for (uint32_t i = 0U; i < 50000U; i++) { Traffic(); UsbTake(3U); Step(); }
  UsbTake(5000U); dma_dead = false;
  printf("  HyperRAM dead: USB missing %u, dropped %u\n", usb_missing,
         CAN_CaptureBuffer_GetDropped() - before);
  CHECK(usb_missing == 0U);
  CHECK(CAN_CaptureBuffer_GetDropped() == before);
}

int main(void)
{
  CAN_CaptureBuffer_Init(); CAN_Buffers_Init(); CAN_Buffers_UsbStart();
  TestStalls(0U, false); TestStalls(3000U, false); TestStalls(5500U, false);
  TestStalls(8000U, true);
  TestTrigger(); TestCard(0U); TestCard(97U); TestDeadMemory();
  TestDamage(); TestMemoryTest();
  TestStalls(3000U, false);
  free(file); printf("can_buffers: all tests passed\n");
  return 0;
}
