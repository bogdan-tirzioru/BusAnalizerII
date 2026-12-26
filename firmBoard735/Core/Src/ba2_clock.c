#include "ba2_clock.h"

#include "can_sniffer.h"
#include "fault_log.h"
#include "main.h"

#include <stdio.h>
#include <string.h>

/* Without CAN there is no 1 us clock, and nothing to compare its log with. */
#if BA2_ENABLE_CAN
#define NOW_US() CAN_Sniffer_GetTimeUs()
#else
#define NOW_US() ((uint64_t)HAL_GetTick() * 1000U)
#endif

/* RTC_Test() sets the real-time clock itself. */
#define RTC_BRIDGE (!BA2_ENABLE_RTC)

static bool is_set;
static uint64_t offset_us;     /* UTC less the 1 us clock */
static int32_t zone_min;
#if RTC_BRIDGE
static bool rtc_runs;
#endif

/* Date of a number of days since 1970-01-01, and back below (Howard Hinnant's
 * algorithms). */
static void DateFromDays(int32_t days, uint32_t *y, uint32_t *m, uint32_t *d)
{
  uint32_t z = (uint32_t)(days + 719468);
  uint32_t era = z / 146097U;
  uint32_t doe = z - (era * 146097U);
  uint32_t yoe = (doe - (doe / 1460U) + (doe / 36524U) - (doe / 146096U)) / 365U;
  uint32_t doy = doe - ((365U * yoe) + (yoe / 4U) - (yoe / 100U));
  uint32_t mp = ((5U * doy) + 2U) / 153U;

  *d = doy - (((153U * mp) + 2U) / 5U) + 1U;
  *m = (mp < 10U) ? (mp + 3U) : (mp - 9U);
  *y = yoe + (era * 400U) + ((*m <= 2U) ? 1U : 0U);
}

#if RTC_BRIDGE
static int32_t DaysFromDate(int32_t y, uint32_t m, uint32_t d)
{
  uint32_t era;
  uint32_t year_of_era;
  uint32_t day_of_year;

  y -= (m <= 2U) ? 1 : 0;
  era = (uint32_t)y / 400U;
  year_of_era = (uint32_t)y - (era * 400U);
  day_of_year = (((153U * ((m > 2U) ? (m - 3U) : (m + 9U))) + 2U) / 5U) + d - 1U;
  return (int32_t)((era * 146097U) + (year_of_era * 365U) + (year_of_era / 4U) -
                   (year_of_era / 100U) + day_of_year) - 719468;
}

static uint32_t Bcd(uint32_t value, uint32_t position, uint32_t tens_mask)
{
  return (((value >> (position + 4U)) & tens_mask) * 10U) +
         ((value >> position) & 0xFU);
}

/* The real-time clock runs on its own since the power came. Its date has no
 * meaning, only the time that has passed. */
static uint64_t RtcUs(void)
{
  uint32_t ssr;
  uint32_t tr;
  uint32_t dr;
  uint32_t seconds;
  int32_t days;

  do
  {
    ssr = RTC->SSR;
    tr = RTC->TR;
    dr = RTC->DR;
  } while ((ssr != RTC->SSR) || (tr != RTC->TR) || (dr != RTC->DR));

  days = DaysFromDate(2000 + (int32_t)Bcd(dr, 16U, 0xFU), Bcd(dr, 8U, 1U),
                      Bcd(dr, 0U, 3U));
  seconds = (Bcd(tr, 16U, 3U) * 3600U) + (Bcd(tr, 8U, 7U) * 60U) +
            Bcd(tr, 0U, 7U);
  return ((((uint64_t)(uint32_t)days * 86400U) + seconds) * 1000000U) +
         ((255U - (ssr & 0xFFU)) * 1000000U / 256U);
}

static void RtcStart(void)
{
  uint32_t source = RCC->BDCR & RCC_BDCR_RTCSEL;

  if (((RCC->BDCR & RCC_BDCR_LSERDY) == 0U) ||
      ((source != 0U) && (source != RCC_BDCR_RTCSEL_0)))
  {
    return;   /* no crystal, or used in another way: no bridge */
  }
  MODIFY_REG(RCC->BDCR, RCC_BDCR_RTCSEL, RCC_BDCR_RTCSEL_0);
  SET_BIT(RCC->BDCR, RCC_BDCR_RTCEN);
  __HAL_RCC_RTC_CLK_ENABLE();
  /* Read the counters themselves, not the copy, which has to be waited for. */
  RTC->WPR = 0xCAU;
  RTC->WPR = 0x53U;
  SET_BIT(RTC->CR, RTC_CR_BYPSHAD);
  RTC->WPR = 0xFFU;
  rtc_runs = true;
}
#endif

void Clock_Init(void)
{
#if RTC_BRIDGE
  FaultLog_Clock kept;

  RtcStart();
  if (rtc_runs && FaultLog_LoadClock(&kept))
  {
    uint64_t rtc_offset = ((uint64_t)kept.offset_high << 32) | kept.offset_low;

    offset_us = RtcUs() + rtc_offset - NOW_US();
    zone_min = (int32_t)kept.zone_min;
    is_set = true;
  }
#endif
}

void Clock_Set(const Clock_Setting *setting)
{
  uint32_t primask = __get_PRIMASK();

  __disable_irq();
  offset_us = setting->utc_us - NOW_US();
  zone_min = setting->zone_min;
  is_set = true;
#if RTC_BRIDGE
  if (rtc_runs)
  {
    uint64_t rtc_offset = setting->utc_us - RtcUs();
    FaultLog_Clock kept =
    {
      1U, (uint32_t)rtc_offset, (uint32_t)(rtc_offset >> 32),
      (uint32_t)setting->zone_min
    };

    FaultLog_SaveClock(&kept);
  }
#endif
  if (primask == 0U)
  {
    __enable_irq();
  }
}

bool Clock_IsSet(void)
{
  return is_set;
}

uint64_t Clock_UtcUs(void)
{
  uint32_t primask = __get_PRIMASK();
  uint64_t utc;

  __disable_irq();
  utc = is_set ? (NOW_US() + offset_us) : 0U;
  if (primask == 0U)
  {
    __enable_irq();
  }
  return utc;
}

uint32_t Clock_UtcSeconds(void)
{
  return (uint32_t)(Clock_UtcUs() / 1000000U);
}

int32_t Clock_ZoneMinutes(void)
{
  return zone_min;
}

void Clock_Format(uint32_t utc_s, char text[CLOCK_TEXT_SIZE])
{
  uint32_t local = utc_s + (uint32_t)(zone_min * 60);
  uint32_t y;
  uint32_t m;
  uint32_t d;

  if (utc_s == 0U)
  {
    (void)strcpy(text, "time not set");
    return;
  }
  DateFromDays((int32_t)(local / 86400U), &y, &m, &d);
  (void)snprintf(text, CLOCK_TEXT_SIZE, "%04u-%02u-%02u %02u:%02u:%02u",
                 (unsigned)(y % 10000U), (unsigned)(m % 100U),
                 (unsigned)(d % 100U), (unsigned)((local / 3600U) % 24U),
                 (unsigned)((local / 60U) % 60U), (unsigned)(local % 60U));
}
