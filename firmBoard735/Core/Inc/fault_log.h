#ifndef FAULT_LOG_H
#define FAULT_LOG_H

/*
 * What BA2 remembers about itself, in RAM that survives a reset (not a loss of
 * power): why it was reset, how often, and its last errors. Also the end of the
 * line for fatal errors: the development build stops there and answers on the
 * console, the production build restarts (BA2_PRODUCTION in main.h).
 *
 * The log may be written from any context.
 */

#include "main.h"

#include <stdbool.h>
#include <stdint.h>

/* The numbers below are also in python/ba2/control.py. */
typedef enum
{
  RESET_UNKNOWN = 0,
  RESET_POWER,          /* power switched on                                  */
  RESET_SUPPLY_DIP,     /* the 3.3 V dropped, but not to zero                 */
  RESET_PIN,            /* reset pin, for example the debugger                */
  RESET_WATCHDOG,       /* the program hung, detail = FaultLog_Stage          */
  RESET_COMMAND_USB,
  RESET_COMMAND_CONSOLE,
  RESET_FATAL_ERROR,    /* Error_Handler(), detail = address of the caller    */
  RESET_CRASH,          /* CPU fault, detail = address of the instruction     */
  RESET_SUPERVISION,    /* a part did not recover, detail = part << 8 | error */
  RESET_SOFTWARE,       /* a reset without a note: the debugger, usually      */
  RESET_REASONS
} FaultLog_Reset;

typedef enum
{
  PART_SYSTEM = 0,
  PART_CAN_J4,
  PART_CAN_J5,
  PART_USB,
  PART_HYPERRAM,
  PART_SUPPLY,
  PART_TEMPERATURE,
  PARTS
} FaultLog_Part;

typedef enum
{
  FAULT_NONE = 0,
  FAULT_RESTARTED,        /* any reset but power-on, arg0 = reason, arg1 = detail */
  FAULT_FATAL,            /* arg0 = caller                                    */
  FAULT_CRASH,            /* arg0 = program counter, arg1 = CFSR              */
  FAULT_LOOP_HANGS,       /* arg0 = FaultLog_Stage                            */
  FAULT_FRAMES_LOST,      /* arg0 = frames, arg1 = FaultLog_LostWhere         */
  FAULT_BUS_OFF,          /* arg0 = times since the start of the channel      */
  FAULT_BUS_STUCK,        /* the bus is dominant all the time                 */
  FAULT_NOT_SENT,         /* a frame waits for more than 1 s                  */
  FAULT_CONTROLLER,       /* the CAN controller stopped by itself, arg0 = CCCR */
  FAULT_USB_NOT_READ,     /* the PC does not collect its frames               */
  FAULT_USB_DEAD,         /* no more USB frames although connected            */
  FAULT_COPY_FAILED,      /* HyperRAM copy failed or hung, arg0 = number      */
  FAULT_DATA_DAMAGED,     /* HyperRAM block with a wrong checksum, arg0 = records */
  FAULT_MEMORY_TEST,      /* HyperRAM test area read back wrong               */
  FAULT_HYPERRAM_FAULTY,  /* too many of the three above                      */
  FAULT_VOLTAGE,          /* arg0 = mV                                        */
  FAULT_VOLTAGE_DIP,      /* fast detector, below about 2.8 V                 */
  FAULT_TEMPERATURE,      /* arg0 = degrees C                                 */
  FAULT_TOO_HOT,          /* arg0 = degrees C                                 */
  FAULT_START_TEST,       /* a self-test at the start failed                  */
  FAULT_PLAYBACK,         /* ended early, arg0 = CAN_PlayReason, arg1 = detail */
  FAULTS
} FaultLog_Fault;

typedef enum
{
  ACTION_NONE = 0,        /* reported only                                    */
  ACTION_STOPPED,         /* development build: BA2 stopped                   */
  ACTION_RESTARTED,       /* BA2 restarted                                    */
  ACTION_PART_RESTARTED,  /* only this part was restarted                     */
  ACTION_DATA_DROPPED,
  ACTION_SENDING_OFF,
  ACTIONS
} FaultLog_Action;

typedef enum
{
  LOST_IN_CONTROLLER = 0, /* the receive FIFO of the CAN controller was full  */
  LOST_IN_QUEUE,          /* the queue in the internal RAM was full           */
  LOST_IN_HYPERRAM        /* the buffer for the PC was full, or damaged       */
} FaultLog_LostWhere;

/* Where the program is, for a hang. */
typedef enum
{
  STAGE_START = 0,
  STAGE_CAN,
  STAGE_USB,
  STAGE_BUFFERS,
  STAGE_SD,
  STAGE_REPORTS,
  STAGES
} FaultLog_Stage;

/* One line of the error log, as the PC reads it. */
typedef struct
{
  uint32_t number;      /* counts from 1 since power-up, 0 = empty            */
  uint32_t boot;        /* in which run of BA2, 1 = first after power-up      */
  uint32_t uptime_ms;   /* since that start                                   */
  uint32_t utc_s;       /* 0 = time not set                                   */
  uint8_t part;
  uint8_t fault;
  uint8_t action;
  uint8_t reserved;
  uint32_t arg0;
  uint32_t arg1;
  uint32_t count;       /* times, each less than 1 s after the one before      */
} FaultLog_Entry;

_Static_assert(sizeof(FaultLog_Entry) == 32U, "fault log ABI");
#define FAULT_LOG_ENTRIES 32U

/* First thing in main(). */
void FaultLog_Init(void);
/* The line about the reset, once the time is known again. */
void FaultLog_AddReset(void);

void FaultLog_Add(FaultLog_Part part, FaultLog_Fault fault,
                  FaultLog_Action action, uint32_t arg0, uint32_t arg1);
/* age 0 = newest. False when there is no such line. */
bool FaultLog_Get(uint32_t age, FaultLog_Entry *entry);
/* Lines since power-up, also those that are no longer in the log. */
uint32_t FaultLog_Total(void);

FaultLog_Reset FaultLog_ResetReason(void);
uint32_t FaultLog_ResetDetail(void);
/* How long BA2 had been running before the reset, 0 = unknown. */
uint32_t FaultLog_PreviousUptimeMs(void);
uint32_t FaultLog_ResetCount(FaultLog_Reset reason);
uint32_t FaultLog_Boots(void);

const char *FaultLog_ResetName(uint32_t reason);
const char *FaultLog_PartName(uint32_t part);
const char *FaultLog_FaultName(uint32_t fault);
const char *FaultLog_ActionName(uint32_t action);

/* From here on the start counts as good. */
void FaultLog_Running(void);
void FaultLog_SetStage(FaultLog_Stage stage);
FaultLog_Stage FaultLog_GetStage(void);
/* Every millisecond. */
void FaultLog_Tick(void);

/* Time of day kept over a reset (ba2_clock.c). */
typedef struct
{
  uint32_t valid;
  uint32_t offset_low;  /* UTC less the real-time clock, in us                */
  uint32_t offset_high;
  uint32_t zone_min;
} FaultLog_Clock;
void FaultLog_SaveClock(const FaultLog_Clock *clock);
bool FaultLog_LoadClock(FaultLog_Clock *clock);

/* The next reset is wanted. FaultLog_Restart() does it at once. */
void FaultLog_NoteReset(FaultLog_Reset reason, uint32_t detail);
void FaultLog_Restart(FaultLog_Reset reason, uint32_t detail)
    __attribute__((noreturn));

/* Fatal: development stops, production restarts. Neither returns. */
void FaultLog_Fatal(uint32_t caller) __attribute__((noreturn));
void FaultLog_Crash(const uint32_t *stack, uint32_t link, uint32_t number)
    __attribute__((noreturn));
/* The main loop does not run any more. From an interrupt, so its calls are still
 * on the stack for the debugger. */
void FaultLog_Hang(void) __attribute__((noreturn));
/* The supervision found a part that does not work. The line is in the log. */
void FaultLog_PartFailed(FaultLog_Part part, FaultLog_Fault fault)
    __attribute__((noreturn));

/* Body of a naked fault handler. */
#define FAULT_LOG_CRASH(number)                                                \
  __asm volatile("tst lr, #4      \n"                                          \
                 "ite eq          \n"                                          \
                 "mrseq r0, msp   \n"                                          \
                 "mrsne r0, psp   \n"                                          \
                 "mov r1, lr      \n"                                          \
                 "movs r2, %0     \n"                                          \
                 "b FaultLog_Crash\n" : : "i" (number))

#endif
