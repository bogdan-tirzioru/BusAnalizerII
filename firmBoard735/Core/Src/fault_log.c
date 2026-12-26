#include "fault_log.h"

#include "ba2_clock.h"
#include "console.h"
#include "health.h"

#include <stddef.h>
#include <string.h>

#define NOTES_MAGIC      0x4E324142U   /* "BA2N" */
#define NOTES_VERSION    1U
#define MERGE_MS         1000U
/* Failed starts in a row before the production build waits between them. */
#define FAST_STARTS      3U
#define SLOW_START_MS    60000U

/* Kept over a reset. The RAM has error correction for whole words: only a
 * complete word is surely in the memory when the reset comes, so everything
 * here is a word and written as one. */
typedef struct
{
  uint32_t magic;
  uint32_t boots;
  uint32_t failed_starts;
  uint32_t entries;                  /* written since power-up */
  uint32_t resets[RESET_REASONS];
  uint32_t next_reason;              /* note for the coming reset */
  uint32_t next_detail;
  FaultLog_Clock clock;
  uint32_t check;                    /* of all words above */
} Notes;

#define ENTRY_WORDS (sizeof(FaultLog_Entry) / 4U)

static struct
{
  Notes notes;
  uint32_t alive_ms;                 /* not under the check, written often */
  uint32_t stage;
  uint32_t log[FAULT_LOG_ENTRIES][ENTRY_WORDS + 1U];  /* + check */
} kept __attribute__((section(".kept_ram"), aligned(32)));

static FaultLog_Reset reset_reason;
static uint32_t reset_detail;
static uint32_t previous_uptime_ms;
static uint32_t last_added_ms[PARTS][FAULTS];

static uint32_t Lock(void)
{
  uint32_t primask = __get_PRIMASK();

  __disable_irq();
  return primask;
}

static void Unlock(uint32_t primask)
{
  if (primask == 0U)
  {
    __enable_irq();
  }
}

static uint32_t Check(const uint32_t *words, uint32_t count)
{
  uint32_t sum = NOTES_MAGIC + NOTES_VERSION;

  for (uint32_t i = 0U; i < count; i++)
  {
    sum = ((sum << 5) | (sum >> 27)) ^ words[i];
  }
  return sum;
}

static uint32_t NotesCheck(void)
{
  return Check(&kept.notes.magic, offsetof(Notes, check) / 4U);
}

static void Seal(void)
{
  kept.notes.check = NotesCheck();
  __DSB();
}

/* ---- names ------------------------------------------------------------- */

#define NAME(list, n) \
    (((n) < (sizeof(list) / sizeof((list)[0]))) ? (list)[n] : "?")

const char *FaultLog_ResetName(uint32_t reason)
{
  static const char *const names[RESET_REASONS] =
  {
    "unknown", "power on", "supply voltage dropped", "reset pin", "program hung",
    "command over USB", "command on the console", "fatal error", "crash",
    "supervision", "debugger or software"
  };
  return NAME(names, reason);
}

const char *FaultLog_PartName(uint32_t part)
{
  static const char *const names[PARTS] =
  {
    "BA2", "CAN J4", "CAN J5", "USB", "HyperRAM", "3.3 V", "temperature"
  };
  return NAME(names, part);
}

/* No "FAIL" or "Error_Handler" here: the rig tests look for these words, and
 * an old line in the log is not a failure of the running test. */
const char *FaultLog_FaultName(uint32_t fault)
{
  static const char *const names[FAULTS] =
  {
    "none", "was reset", "fatal error", "crash", "main program hangs",
    "frames lost", "bus-off", "bus line always dominant",
    "frame not sent for 1 s", "controller stopped", "PC does not read",
    "connection dead", "copy did not work", "data damaged",
    "test area read back wrong", "faulty", "voltage out of range",
    "voltage dropped below 2.8 V", "temperature high", "too hot",
    "self-test at the start did not pass"
  };
  return NAME(names, fault);
}

const char *FaultLog_ActionName(uint32_t action)
{
  static const char *const names[ACTIONS] =
  {
    "reported", "BA2 stopped", "BA2 restarted", "part restarted",
    "data dropped", "sending switched off"
  };
  return NAME(names, action);
}

/* ---- log --------------------------------------------------------------- */

/* The newest line of this part about this fault, if it is of this run and
 * about the same action. Faults of two channels take turns. */
static bool FindSame(FaultLog_Entry *entry, FaultLog_Part part,
                     FaultLog_Fault fault, FaultLog_Action action)
{
  for (uint32_t age = 0U; age < FAULT_LOG_ENTRIES; age++)
  {
    if (!FaultLog_Get(age, entry) || (entry->boot != kept.notes.boots))
    {
      return false;
    }
    if ((entry->part == (uint8_t)part) && (entry->fault == (uint8_t)fault))
    {
      return entry->action == (uint8_t)action;
    }
  }
  return false;
}

void FaultLog_Add(FaultLog_Part part, FaultLog_Fault fault,
                  FaultLog_Action action, uint32_t arg0, uint32_t arg1)
{
  uint32_t primask = Lock();
  uint32_t now = HAL_GetTick();
  FaultLog_Entry entry;
  uint32_t *slot;

  if (FindSame(&entry, part, fault, action) &&
      ((now - last_added_ms[part][fault]) < MERGE_MS))
  {
    entry.count++;
    if (fault == FAULT_FRAMES_LOST)
    {
      entry.arg0 += arg0;
    }
  }
  else
  {
    (void)memset(&entry, 0, sizeof(entry));
    entry.number = ++kept.notes.entries;
    entry.boot = kept.notes.boots;
    entry.uptime_ms = now;
    entry.utc_s = Clock_UtcSeconds();
    entry.part = (uint8_t)part;
    entry.fault = (uint8_t)fault;
    entry.action = (uint8_t)action;
    entry.arg0 = arg0;
    entry.arg1 = arg1;
    entry.count = 1U;
    Seal();
  }

  last_added_ms[part][fault] = now;
  slot = kept.log[(entry.number - 1U) % FAULT_LOG_ENTRIES];
  {
    uint32_t words[ENTRY_WORDS];

    (void)memcpy(words, &entry, sizeof(entry));
    for (uint32_t i = 0U; i < ENTRY_WORDS; i++)
    {
      ((volatile uint32_t *)slot)[i] = words[i];
    }
    ((volatile uint32_t *)slot)[ENTRY_WORDS] = Check(words, ENTRY_WORDS);
  }
  __DSB();
  Unlock(primask);
}

bool FaultLog_Get(uint32_t age, FaultLog_Entry *entry)
{
  uint32_t primask = Lock();
  bool ok = false;

  if ((age < FAULT_LOG_ENTRIES) && (age < kept.notes.entries))
  {
    uint32_t number = kept.notes.entries - age;
    const uint32_t *slot = kept.log[(number - 1U) % FAULT_LOG_ENTRIES];

    (void)memcpy(entry, slot, sizeof(*entry));
    /* A reset in the middle of a line leaves a broken one. */
    ok = (slot[ENTRY_WORDS] == Check(slot, ENTRY_WORDS)) &&
         (entry->number == number);
  }
  Unlock(primask);
  return ok;
}

uint32_t FaultLog_Total(void)
{
  return kept.notes.entries;
}

/* ---- reset reason ------------------------------------------------------ */

static FaultLog_Reset ReadReason(uint32_t flags, bool have_notes)
{
  if ((flags & (RCC_RSR_PORRSTF | RCC_RSR_BORRSTF)) != 0U)
  {
    /* The RAM kept its contents, so the power was not really off. */
    return have_notes ? RESET_SUPPLY_DIP : RESET_POWER;
  }
  if (!have_notes)
  {
    return RESET_UNKNOWN;
  }
  if ((flags & (RCC_RSR_IWDG1RSTF | RCC_RSR_WWDG1RSTF)) != 0U)
  {
    return RESET_WATCHDOG;
  }
  if ((flags & RCC_RSR_SFTRSTF) != 0U)
  {
    uint32_t noted = kept.notes.next_reason;

    return ((noted != 0U) && (noted < RESET_REASONS)) ?
        (FaultLog_Reset)noted : RESET_SOFTWARE;
  }
  return ((flags & RCC_RSR_PINRSTF) != 0U) ? RESET_PIN : RESET_UNKNOWN;
}

void FaultLog_Init(void)
{
  uint32_t flags = RCC->RSR;
  bool have_notes = (kept.notes.magic == NOTES_MAGIC) &&
                    (kept.notes.check == NotesCheck());

  /* The flags stay set until this, over any number of resets. */
  RCC->RSR |= RCC_RSR_RMVF;

  reset_reason = ReadReason(flags, have_notes);
  if (!have_notes)
  {
    for (uint32_t i = 0U; i < (sizeof(kept) / 4U); i++)
    {
      ((volatile uint32_t *)&kept)[i] = 0U;
    }
    kept.notes.magic = NOTES_MAGIC;
  }
  else
  {
    previous_uptime_ms = kept.alive_ms;
    reset_detail = (reset_reason == RESET_WATCHDOG) ? kept.stage :
        ((kept.notes.next_reason == (uint32_t)reset_reason) ?
             kept.notes.next_detail : 0U);
  }

  kept.notes.boots++;
  kept.notes.failed_starts++;
  kept.notes.resets[reset_reason]++;
  kept.notes.next_reason = 0U;
  kept.notes.next_detail = 0U;
  kept.alive_ms = 0U;
  kept.stage = STAGE_START;
  Seal();
}

void FaultLog_AddReset(void)
{
  if (reset_reason != RESET_POWER)
  {
    FaultLog_Add(PART_SYSTEM, FAULT_RESTARTED, ACTION_NONE,
                 (uint32_t)reset_reason, reset_detail);
  }
}

FaultLog_Reset FaultLog_ResetReason(void)
{
  return reset_reason;
}

uint32_t FaultLog_ResetDetail(void)
{
  return reset_detail;
}

uint32_t FaultLog_PreviousUptimeMs(void)
{
  return previous_uptime_ms;
}

uint32_t FaultLog_ResetCount(FaultLog_Reset reason)
{
  return kept.notes.resets[reason];
}

uint32_t FaultLog_Boots(void)
{
  return kept.notes.boots;
}

void FaultLog_Running(void)
{
  uint32_t primask = Lock();

  kept.notes.failed_starts = 0U;
  Seal();
  Unlock(primask);
}

void FaultLog_SetStage(FaultLog_Stage stage)
{
  kept.stage = (uint32_t)stage;
}

FaultLog_Stage FaultLog_GetStage(void)
{
  return (FaultLog_Stage)kept.stage;
}

void FaultLog_Tick(void)
{
  kept.alive_ms = HAL_GetTick();
}

/* ---- clock ------------------------------------------------------------- */

void FaultLog_SaveClock(const FaultLog_Clock *clock)
{
  uint32_t primask = Lock();

  kept.notes.clock = *clock;
  Seal();
  Unlock(primask);
}

bool FaultLog_LoadClock(FaultLog_Clock *clock)
{
  *clock = kept.notes.clock;
  return clock->valid != 0U;
}

/* ---- the end ----------------------------------------------------------- */

void FaultLog_NoteReset(FaultLog_Reset reason, uint32_t detail)
{
  uint32_t primask = Lock();

  /* The first reason counts, but a command ends the wait after an error. */
  if ((kept.notes.next_reason == 0U) || (reason == RESET_COMMAND_USB) ||
      (reason == RESET_COMMAND_CONSOLE))
  {
    kept.notes.next_reason = (uint32_t)reason;
    kept.notes.next_detail = detail;
    Seal();
  }
  Unlock(primask);
}

void FaultLog_Restart(FaultLog_Reset reason, uint32_t detail)
{
  FaultLog_NoteReset(reason, detail);
  NVIC_SystemReset();
}

/* Console and USB are served without interrupts from here on. */
static void Wait(uint32_t milliseconds, bool forever)
{
  uint32_t start = DWT->CYCCNT;
  uint32_t elapsed = 0U;

  Health_StoppedStart();
  while (forever || (elapsed < milliseconds))
  {
    bool millisecond;

    /* Each time, because a debugger switches the counter off when it leaves. */
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    millisecond = (DWT->CYCCNT - start) >= (SystemCoreClock / 1000U);

    if (millisecond)
    {
      start += SystemCoreClock / 1000U;
      elapsed++;
    }
    Health_StoppedPoll(millisecond);
  }
}

static void End(FaultLog_Reset reason, uint32_t detail)
    __attribute__((noreturn));
static void End(FaultLog_Reset reason, uint32_t detail)
{
  Health_LeaveBuses();
  Health_FeedWatchdog();
  FaultLog_NoteReset(reason, detail);
#if BA2_PRODUCTION
  if (kept.notes.failed_starts >= FAST_STARTS)
  {
    Console_Printf("BA2 did not start %lu times in a row, next try in 60 s\r\n",
                   (unsigned long)kept.notes.failed_starts);
    Wait(SLOW_START_MS, false);
  }
  else
  {
    Wait(20U, false);
  }
  NVIC_SystemReset();
#else
  Console_Printf("Development build: BA2 stays stopped. It still takes the "
                 "commands reset, version, status, errors, here and from the "
                 "PC\r\n");
  Wait(0U, true);
#endif
  for (;;) {}
}

void FaultLog_Fatal(uint32_t caller)
{
  __disable_irq();
  Console_SetPolled();
  FaultLog_Add(PART_SYSTEM, FAULT_FATAL,
               BA2_PRODUCTION ? ACTION_RESTARTED : ACTION_STOPPED, caller, 0U);
  Console_Printf("\r\nERROR: Error_Handler called from 0x%08lX\r\n",
                 (unsigned long)caller);
  End(RESET_FATAL_ERROR, caller);
}

static bool IsRam(uint32_t address)
{
  return ((address >= 0x20000000U) && (address < 0x20020000U)) ||
         ((address >= 0x24000000U) && (address < 0x24050000U));
}

void FaultLog_Crash(const uint32_t *stack, uint32_t link, uint32_t number)
{
  static const char *const kinds[] = { "NMI", "HardFault", "MemManage",
                                       "BusFault", "UsageFault" };
  uint32_t cfsr = SCB->CFSR;
  uint32_t pc = 0U;
  uint32_t caller = 0U;

  __disable_irq();
  if (IsRam((uint32_t)(uintptr_t)stack) && (((uintptr_t)stack & 3U) == 0U))
  {
    pc = stack[6];
    caller = stack[5];
  }
  Console_SetPolled();
  FaultLog_Add(PART_SYSTEM, FAULT_CRASH,
               BA2_PRODUCTION ? ACTION_RESTARTED : ACTION_STOPPED, pc, cfsr);
  Console_Printf("\r\nERROR: %s at 0x%08lX, called from 0x%08lX\r\n",
                 NAME(kinds, number), (unsigned long)pc, (unsigned long)caller);
  Console_Printf("CFSR=0x%08lX HFSR=0x%08lX BFAR=0x%08lX MMFAR=0x%08lX "
                 "EXC_RETURN=0x%08lX SP=0x%08lX\r\n",
                 (unsigned long)cfsr, (unsigned long)SCB->HFSR,
                 (unsigned long)SCB->BFAR, (unsigned long)SCB->MMFAR,
                 (unsigned long)link, (unsigned long)(uintptr_t)stack);
  End(RESET_CRASH, pc);
}

void FaultLog_Hang(void)
{
  uint32_t where = (uint32_t)FaultLog_GetStage();

  __disable_irq();
  Console_SetPolled();
  FaultLog_Add(PART_SYSTEM, FAULT_LOOP_HANGS,
               BA2_PRODUCTION ? ACTION_RESTARTED : ACTION_STOPPED, where, 0U);
  Console_Printf("\r\nERROR: the main program hangs in part %lu\r\n",
                 (unsigned long)where);
  End(RESET_WATCHDOG, where);
}

void FaultLog_PartFailed(FaultLog_Part part, FaultLog_Fault fault)
{
  __disable_irq();
  Console_SetPolled();
  Console_Printf("\r\nERROR: %s: %s\r\n", FaultLog_PartName(part),
                 FaultLog_FaultName(fault));
  End(RESET_SUPERVISION, ((uint32_t)part << 8) | (uint32_t)fault);
}
