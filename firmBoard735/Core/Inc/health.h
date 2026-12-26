#ifndef HEALTH_H
#define HEALTH_H

/*
 * BA2 watches itself: version and status over USB and on the console,
 * supervision of CAN, USB, HyperRAM, the 3.3 V and the temperature, watchdog,
 * restart by command. Guide: docs/HEALTH.md.
 */

#include "cpu_load.h"
#include "fault_log.h"
#include "main.h"

#include <stdbool.h>
#include <stdint.h>

/* ---- answers for the PC, little endian, see python/ba2/control.py ------- */

#define HEALTH_VERSION_MAGIC 0x56324142U   /* "BA2V" */
#define HEALTH_STATUS_MAGIC  0x53324142U   /* "BA2S" */

typedef struct
{
  uint32_t magic;
  uint16_t layout;          /* grows at the end only */
  uint16_t size;
  char version[16];
  char commit[16];          /* "unknown" when built by hand                   */
  uint8_t modified;         /* 1 = built from files that are not in git       */
  uint8_t production;
  uint16_t reserved;
  uint32_t uid[3];
  char board[32];
} Health_Version;

typedef struct
{
  uint8_t available;
  uint8_t started;
  uint8_t listen_only;
  uint8_t fd;
  uint8_t state;            /* CAN_BusState                                   */
  uint8_t tec;
  uint8_t rec;
  uint8_t stuck;            /* the line is dominant all the time              */
  uint32_t bitrate;
  uint32_t data_bitrate;
  uint32_t received;        /* counters since BA2 started                     */
  uint32_t sent;
  uint32_t waiting;
  uint32_t rejected;
  uint32_t lost;
  uint32_t bus_errors;
  uint32_t bus_offs;
  uint32_t restarts;        /* by the supervision                             */
  uint32_t silent_ms;       /* since the last frame, 0xFFFFFFFF = none yet    */
} Health_Channel;

typedef struct
{
  uint32_t magic;
  uint16_t layout;
  uint16_t size;
  uint32_t uptime_ms;
  uint32_t boots;           /* since power-up, the first start included       */
  uint32_t reset_reason;    /* FaultLog_Reset                                 */
  uint32_t reset_detail;
  uint32_t previous_uptime_ms;
  uint32_t resets[RESET_REASONS];
  uint32_t errors;          /* lines written to the error log since power-up  */
  uint32_t utc_low;         /* us since 1970, 0 = time not set                */
  uint32_t utc_high;
  int32_t zone_min;
  uint16_t supply_mv;
  uint16_t supply_min_mv;
  uint16_t supply_max_mv;
  int16_t temperature;      /* 0.1 degrees C, of the MCU chip                 */
  int16_t temperature_min;
  int16_t temperature_max;
  uint16_t load_permille;   /* processor, over the last second                */
  uint16_t usb_load_permille;
  uint32_t loop_max_us;     /* longest pass of the main loop                  */
  uint32_t queue_used;      /* records in the internal RAM                    */
  uint32_t queue_max;
  uint32_t queue_size;
  uint32_t buffer_used;     /* records for the PC in the HyperRAM             */
  uint32_t buffer_max;
  uint32_t buffer_size;
  uint32_t hyperram_copy_errors;
  uint32_t hyperram_damaged;     /* blocks with a wrong checksum              */
  uint32_t hyperram_test_errors;
  uint8_t hyperram_faulty;
  uint8_t usb_state;        /* USBD_STATE_*                                   */
  uint8_t usb_high_speed;
  uint8_t condition;        /* HEALTH_TOO_HOT, HEALTH_STOPPED                 */
  uint32_t usb_restarts;
  uint32_t console_lost;    /* messages                                       */
  Health_Channel channel[2];     /* 0 = J4, 1 = J5                            */
} Health_Status;

#define HEALTH_TOO_HOT  0x01U    /* sending is off                            */
#define HEALTH_STOPPED  0x02U    /* after a fault, the main loop doesn't run  */

_Static_assert(sizeof(Health_Version) == 88U, "version ABI");
_Static_assert(sizeof(Health_Channel) == 52U, "channel status ABI");
_Static_assert(sizeof(Health_Status) == 260U, "status ABI");

void Health_GetVersion(Health_Version *version);
void Health_GetStatus(Health_Status *status);

/* ---- life of the firmware ----------------------------------------------- */

/* First thing in main(): reset reason and, in the production build, the
 * watchdog with a long time for the start. */
void Health_Start(void);
/* After the clocks run: time of day, 3.3 V and temperature. */
void Health_ClocksReady(void);
/* On the console, after the board ID. */
void Health_PrintStart(void);
/* A self-test at the start did not pass. */
void Health_StartTestFailed(FaultLog_Part part);
/* Last thing before the main loop. */
void Health_MainLoop(void);
/* Every pass of the main loop. */
void Health_Task(void);
/* Also from loops that wait for long, for example for the SD card. */
void Health_FeedWatchdog(void);
void Health_SetLoad(const CPU_LoadStats *load);
/* From SysTick_Handler(), so it works while the main loop hangs. */
void Health_Tick(void);

/* Restarts BA2 in 20 ms, after the answer to the PC is out. USB interrupt. */
void Health_RequestRestart(FaultLog_Reset reason);
bool Health_IsRestarting(void);
/* Stops sending and acknowledging without cutting a frame off. */
void Health_LeaveBuses(void);

/* After a fatal error, without interrupts: the console and the PC still get
 * their answers, and a restart by command works. */
void Health_StoppedStart(void);
void Health_StoppedPoll(bool millisecond);

/* A command that was typed on the console. */
void Health_Console(void);
/* An error of the HyperRAM: enough of them in a minute and it is faulty. */
void Health_HyperRamError(FaultLog_Fault fault, uint32_t detail);
bool Health_SendingAllowed(void);

#endif
