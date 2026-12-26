#ifndef CPU_LOAD_H
#define CPU_LOAD_H

#include <stdbool.h>
#include <stdint.h>

/*
 * CPU load of the polling main loop, measured with the DWT cycle counter.
 *
 * The loop never sleeps, so "busy" is everything beyond bare polling: the
 * shortest pass of each window is taken as the cost of one empty pass, and
 *   idle = passes * shortest pass,  load = (window - idle) / window.
 * A pass that found a HyperRAM copy running does less than an empty one, so
 * those passes have a shortest pass of their own.
 * Interrupt time lengthens the pass it lands in, so it counts as busy.
 * If no pass of a window was empty (loop saturated), the load reads too low;
 * compare "min" with an idle window to detect that.
 */
typedef struct
{
  uint32_t load_permille;     /* everything except empty polling    */
  uint32_t usb_irq_permille;  /* part of the load: USB HS interrupts */
  uint32_t loops;             /* main loop passes in the window      */
  uint32_t min_cycles;        /* shortest pass                       */
  uint32_t max_cycles;        /* longest pass                        */
} CPU_LoadStats;

void CPU_Load_Start(void);
/* Call once per main loop pass. waited: a HyperRAM copy was running. */
void CPU_Load_LoopTick(bool waited);
/* Call at least every 8 s (CYCCNT wraps at 528 MHz). */
void CPU_Load_SnapshotAndReset(CPU_LoadStats *stats);

/* Bracket the USB interrupt handlers (all at the same priority). */
void CPU_Load_UsbIrqEnter(void);
void CPU_Load_UsbIrqExit(void);

#endif /* CPU_LOAD_H */
