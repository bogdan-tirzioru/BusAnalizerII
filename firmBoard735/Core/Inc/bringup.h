/**
 * @file    bringup.h
 * @brief   Minimal Rev B bring-up firmware: HSI clock, USART1 console, LEDs.
 *
 * Selected at compile time with BA2_BRINGUP_MINIMAL (see main.h). When it is
 * 1, main() calls Bringup_Run() before any CubeMX init, and it never returns.
 */
#ifndef BRINGUP_H
#define BRINGUP_H

#ifdef __cplusplus
extern "C" {
#endif

void Bringup_Run(void) __attribute__((noreturn));

#ifdef __cplusplus
}
#endif

#endif /* BRINGUP_H */
