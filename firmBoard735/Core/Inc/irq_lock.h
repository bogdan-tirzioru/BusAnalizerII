#ifndef IRQ_LOCK_H
#define IRQ_LOCK_H

/*
 * Keeps all interrupts out but those of priority 0. Only the playback (TIM3,
 * can_play.c) has priority 0: it starts frames at their microsecond, so nothing
 * may delay it, not even the copy of a console line. The price: data that TIM3
 * uses needs __disable_irq() instead. Every other interrupt must have
 * priority 1 or lower, or this does not keep it out.
 */

#include "main.h"

static inline uint32_t IrqLock(void)
{
  uint32_t before = __get_BASEPRI();

  __set_BASEPRI_MAX(1UL << (8U - __NVIC_PRIO_BITS));
  __DSB();
  __ISB();
  return before;
}

static inline void IrqUnlock(uint32_t before)
{
  __set_BASEPRI(before);
}

#endif /* IRQ_LOCK_H */
