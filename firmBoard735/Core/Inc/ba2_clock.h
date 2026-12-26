#ifndef BA2_CLOCK_H
#define BA2_CLOCK_H

/*
 * Date and local time in BA2. The PC sets it over USB; the 1 us clock of the
 * frame times stays as it is and never jumps. The real-time clock of the MCU
 * only bridges a reset, about 4 ms exact. Nothing survives a loss of power.
 */

#include <stdbool.h>
#include <stdint.h>

/* From the PC: UTC in us since 1970 and the local time's difference to it. */
typedef struct
{
  uint64_t utc_us;
  int32_t zone_min;
  uint32_t reserved;
} Clock_Setting;

_Static_assert(sizeof(Clock_Setting) == 16U, "clock setting ABI");

/* After the LSE runs. Takes the time over from before a reset. */
void Clock_Init(void);
/* Any context. */
void Clock_Set(const Clock_Setting *setting);
bool Clock_IsSet(void);
/* 0 while the time is not set. */
uint64_t Clock_UtcUs(void);
uint32_t Clock_UtcSeconds(void);
int32_t Clock_ZoneMinutes(void);

#define CLOCK_TEXT_SIZE 32U
/* "2026-12-26 13:05:07" in local time, or "time not set". */
void Clock_Format(uint32_t utc_s, char text[CLOCK_TEXT_SIZE]);

#endif
