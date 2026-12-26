/* Just enough of main.h and the HAL to build fault_log.c and ba2_clock.c on a
 * PC. NVIC_SystemReset() returns to the test. */
#ifndef MAIN_H
#define MAIN_H
#include <stddef.h>
#include <stdint.h>

#define BA2_PRODUCTION TEST_PRODUCTION
#define BA2_ENABLE_RTC 0
#define BA2_ENABLE_CAN 1
#define SET_BIT(r, b) ((r) |= (b))
#define MODIFY_REG(r, clear, set) ((r) = ((r) & ~(clear)) | (set))
#define __DSB() ((void)0)
#define __NVIC_PRIO_BITS 4U
static inline uint32_t __get_BASEPRI(void) { return 0U; }
static inline void __set_BASEPRI(uint32_t priority) { (void)priority; }
static inline void __set_BASEPRI_MAX(uint32_t priority) { (void)priority; }
static inline void __ISB(void) {}
static inline uint32_t __get_PRIMASK(void) { return 0U; }
static inline void __disable_irq(void) {}
static inline void __enable_irq(void) {}
uint32_t HAL_GetTick(void);
void NVIC_SystemReset(void) __attribute__((noreturn));
extern uint32_t SystemCoreClock;

typedef struct { uint32_t RSR, BDCR; } SimRcc;
extern SimRcc sim_rcc;
#define RCC (&sim_rcc)
#define RCC_RSR_RMVF 1U
#define RCC_RSR_BORRSTF (1U << 21)
#define RCC_RSR_PINRSTF (1U << 22)
#define RCC_RSR_PORRSTF (1U << 23)
#define RCC_RSR_SFTRSTF (1U << 24)
#define RCC_RSR_IWDG1RSTF (1U << 26)
#define RCC_RSR_WWDG1RSTF (1U << 28)
#define RCC_BDCR_LSERDY 2U
#define RCC_BDCR_RTCSEL 0x300U
#define RCC_BDCR_RTCSEL_0 0x100U
#define RCC_BDCR_RTCEN 0x8000U
#define __HAL_RCC_RTC_CLK_ENABLE() ((void)0)

typedef struct { uint32_t SSR, TR, DR, WPR, CR; } SimRtc;
extern SimRtc sim_rtc;
#define RTC (&sim_rtc)
#define RTC_CR_BYPSHAD 32U

typedef struct { uint32_t CFSR, HFSR, BFAR, MMFAR; } SimScb;
extern SimScb sim_scb;
#define SCB (&sim_scb)
typedef struct { uint32_t DEMCR, CTRL; } SimCore;
extern SimCore sim_core;
#define CoreDebug (&sim_core)
#define CoreDebug_DEMCR_TRCENA_Msk 1U
#define DWT_CTRL_CYCCNTENA_Msk 1U
typedef struct { uint32_t CTRL, CYCCNT; } SimDwt;
SimDwt *Sim_Dwt(void);               /* every look takes 0.1 ms */
#define DWT (Sim_Dwt())
#endif
