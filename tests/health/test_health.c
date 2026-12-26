/*
 * PC test of fault_log.c and ba2_clock.c: reset reasons, the error log over a
 * reset, what the two builds do at a fatal error, and the time of day.
 */
#include "ba2_clock.h"
#include "console.h"
#include "fault_log.h"
#include "health.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __func__, \
                      __LINE__, #c); exit(1); } } while (0)

uint32_t SystemCoreClock = 528000000U;
SimRcc sim_rcc; SimRtc sim_rtc; SimScb sim_scb; SimCore sim_core;
static SimDwt sim_dwt;
static uint32_t tick, polls, stop_after;
static uint64_t time_us;
static jmp_buf reset_point;
static char printed[4096];

SimDwt *Sim_Dwt(void) { sim_dwt.CYCCNT += 52800U; return &sim_dwt; }
uint32_t HAL_GetTick(void) { return tick; }
uint64_t CAN_Sniffer_GetTimeUs(void) { return time_us; }
void NVIC_SystemReset(void) { longjmp(reset_point, 1); }
void Console_SetPolled(void) {}
void Console_Printf(const char *f, ...)
{
  size_t n = strlen(printed); va_list a;
  va_start(a, f); vsnprintf(printed + n, sizeof(printed) - n, f, a); va_end(a);
}
void Health_LeaveBuses(void) {}
void Health_FeedWatchdog(void) {}
void Health_StoppedStart(void) { polls = 0U; }
void Health_StoppedPoll(bool millisecond)
{
  polls += millisecond;
  if (stop_after != 0U && polls == stop_after) { longjmp(reset_point, 2); }
}

/* A reset: the program starts again, only the notes are kept. */
static void Boot(uint32_t flags)
{
  sim_rcc.RSR = flags; tick = 0U; printed[0] = 0;
  FaultLog_Init();
  CHECK((sim_rcc.RSR & RCC_RSR_RMVF) != 0U);
  FaultLog_AddReset();
}
static uint32_t Newest(FaultLog_Entry *e) { CHECK(FaultLog_Get(0U, e)); return e->fault; }

static void TestReasons(void)
{
  FaultLog_Entry e;
  Boot(RCC_RSR_PORRSTF | RCC_RSR_PINRSTF);
  CHECK(FaultLog_ResetReason() == RESET_POWER && FaultLog_Boots() == 1U);
  CHECK(FaultLog_Total() == 0U && !FaultLog_Get(0U, &e));

  tick = 90000U; FaultLog_Tick(); FaultLog_SetStage(STAGE_USB);
  Boot(RCC_RSR_IWDG1RSTF | RCC_RSR_PINRSTF);
  CHECK(FaultLog_ResetReason() == RESET_WATCHDOG);
  CHECK(FaultLog_ResetDetail() == STAGE_USB);
  CHECK(FaultLog_PreviousUptimeMs() == 90000U && FaultLog_Boots() == 2U);
  CHECK(Newest(&e) == FAULT_RESTARTED && e.arg0 == RESET_WATCHDOG && e.boot == 2U);

  FaultLog_NoteReset(RESET_COMMAND_USB, 0U); FaultLog_NoteReset(RESET_CRASH, 5U);
  Boot(RCC_RSR_SFTRSTF | RCC_RSR_PINRSTF);
  CHECK(FaultLog_ResetReason() == RESET_COMMAND_USB && FaultLog_ResetDetail() == 0U);
  Boot(RCC_RSR_SFTRSTF | RCC_RSR_PINRSTF);          /* the note is used up */
  CHECK(FaultLog_ResetReason() == RESET_SOFTWARE);
  Boot(RCC_RSR_PINRSTF);
  CHECK(FaultLog_ResetReason() == RESET_PIN);
  Boot(RCC_RSR_BORRSTF | RCC_RSR_PINRSTF);          /* the RAM is still good */
  CHECK(FaultLog_ResetReason() == RESET_SUPPLY_DIP);
  CHECK(FaultLog_ResetCount(RESET_WATCHDOG) == 1U && FaultLog_Boots() == 6U);
  CHECK(FaultLog_Total() == 5U);
}

static void TestLog(void)
{
  FaultLog_Entry e; uint32_t before = FaultLog_Total();
  tick = 5000U;
  for (uint32_t i = 0U; i < 10U; i++)            /* one line for a burst */
  { FaultLog_Add(PART_CAN_J4, FAULT_FRAMES_LOST, ACTION_NONE, 3U, 0U); tick += 500U; }
  CHECK(FaultLog_Total() == before + 1U);
  CHECK(Newest(&e) == FAULT_FRAMES_LOST && e.count == 10U && e.arg0 == 30U);
  tick += 2000U;
  FaultLog_Add(PART_CAN_J4, FAULT_FRAMES_LOST, ACTION_NONE, 1U, 0U);
  CHECK(FaultLog_Total() == before + 2U);
  for (uint32_t i = 0U; i < 50U; i++)
  { tick += 3000U; FaultLog_Add(PART_USB, FAULT_USB_NOT_READ, ACTION_NONE, i, 0U); }
  Boot(RCC_RSR_PINRSTF);
  for (uint32_t age = 0U; age < FAULT_LOG_ENTRIES; age++)
  {
    CHECK(FaultLog_Get(age, &e) && e.number == FaultLog_Total() - age);
    CHECK(age == 0U || e.arg0 == 50U - age);
  }
  CHECK(!FaultLog_Get(FAULT_LOG_ENTRIES, &e));
  before = FaultLog_Total(); tick += 5000U;      /* two channels take turns */
  for (uint32_t i = 0U; i < 5000U; i++)
  {
    tick += 4U;
    FaultLog_Add(PART_CAN_J4, FAULT_FRAMES_LOST, ACTION_NONE, 1U, 0U);
    FaultLog_Add(PART_CAN_J5, FAULT_FRAMES_LOST, ACTION_NONE, 2U, 0U);
  }
  CHECK(FaultLog_Total() == before + 2U);
  CHECK(FaultLog_Get(1U, &e) && e.part == PART_CAN_J4 && e.arg0 == 5000U && e.count == 5000U);
}

static void TestFatal(void)
{
  FaultLog_Entry e; uint32_t waited = 0U;
  FaultLog_Running();
  for (uint32_t start = 1U; start <= 6U; start++)
  {
    int how;
    stop_after = TEST_PRODUCTION ? 0U : 100000U;
    how = setjmp(reset_point);
    if (how == 0) { FaultLog_Fatal(0x08001234U); }
    /* development: only the test ends the wait; production: a reset */
    CHECK(how == (TEST_PRODUCTION ? 1 : 2));
    CHECK(strstr(printed, "Error_Handler called from 0x08001234") != NULL);
    waited = polls;
    Boot(RCC_RSR_SFTRSTF);
    CHECK(FaultLog_ResetReason() == RESET_FATAL_ERROR);
    CHECK(FaultLog_ResetDetail() == 0x08001234U);
    CHECK(FaultLog_Get(1U, &e) && e.fault == FAULT_FATAL);
    CHECK(e.action == (TEST_PRODUCTION ? ACTION_RESTARTED : ACTION_STOPPED));
    if (TEST_PRODUCTION) { CHECK(waited == ((start <= 3U) ? 20U : 60000U)); }
  }
  FaultLog_SetStage(STAGE_BUFFERS);
  if (setjmp(reset_point) == 0) { FaultLog_Hang(); }
  CHECK(Newest(&e) == FAULT_LOOP_HANGS && e.arg0 == STAGE_BUFFERS);
  FaultLog_NoteReset(RESET_COMMAND_CONSOLE, 0U);   /* typed while it waits */
  Boot(RCC_RSR_SFTRSTF);
  CHECK(FaultLog_ResetReason() == RESET_COMMAND_CONSOLE);
  if (setjmp(reset_point) == 0) { FaultLog_Hang(); }
  Boot(RCC_RSR_SFTRSTF);
  CHECK(FaultLog_ResetReason() == RESET_WATCHDOG);
  if (setjmp(reset_point) == 0) { FaultLog_PartFailed(PART_USB, FAULT_USB_DEAD); }
  Boot(RCC_RSR_SFTRSTF);
  CHECK(FaultLog_ResetReason() == RESET_SUPERVISION);
  CHECK(FaultLog_ResetDetail() == ((PART_USB << 8) | FAULT_USB_DEAD));
}

static uint32_t ToBcd(uint32_t v) { return ((v / 10U) << 4) | (v % 10U); }
static void SetRtc(time_t t, uint32_t part_256)
{
  struct tm *g = gmtime(&t);
  sim_rtc.SSR = 255U - part_256;
  sim_rtc.TR = (ToBcd((uint32_t)g->tm_hour) << 16) | (ToBcd((uint32_t)g->tm_min) << 8) |
               ToBcd((uint32_t)g->tm_sec);
  sim_rtc.DR = (ToBcd((uint32_t)g->tm_year - 100U) << 16) |
               (ToBcd((uint32_t)g->tm_mon + 1U) << 8) | ToBcd((uint32_t)g->tm_mday);
}
static void TestClock(void)
{
  Clock_Setting s = { 1798278000123456ULL, 60, 0U };
  time_t rtc = 946684800 + 12345;                /* it started in 2000 */
  char text[CLOCK_TEXT_SIZE], expect[64];
  sim_rcc.BDCR = RCC_BDCR_LSERDY; time_us = 5000000U; SetRtc(rtc, 128U);
  Clock_Init();
  CHECK(!Clock_IsSet() && Clock_UtcUs() == 0U);
  Clock_Set(&s); time_us += 250000U;
  CHECK(Clock_UtcUs() == s.utc_us + 250000U);

  /* A reset 100 days later: the 1 us clock starts again, the RTC went on. */
  SetRtc(rtc + 100 * 86400, 128U); time_us = 7U;
  Boot(RCC_RSR_PINRSTF); Clock_Init(); time_us += 1000U;
  CHECK(Clock_UtcUs() == s.utc_us + 100ULL * 86400U * 1000000U + 1000U);
  CHECK(Clock_ZoneMinutes() == 60);

  srand(1);
  for (int i = 0; i < 20000; i++)
  {
    time_t t = 1700000000 + (time_t)((((uint32_t)rand() << 8) ^ (uint32_t)rand()) % 2400000000U);
    time_t local = t + 3600;
    strftime(expect, sizeof(expect), "%Y-%m-%d %H:%M:%S", gmtime(&local));
    Clock_Format((uint32_t)t, text); CHECK(strcmp(text, expect) == 0);
  }
  Clock_Format(0U, text); CHECK(strcmp(text, "time not set") == 0);
}

int main(void)
{
  TestReasons(); TestLog(); TestFatal(); TestClock();
  printf("health (%s build): all tests passed\n",
         TEST_PRODUCTION ? "production" : "development");
  return 0;
}
