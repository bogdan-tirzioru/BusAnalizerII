#ifndef CONSOLE_H
#define CONSOLE_H

#include "main.h"

#include <stdbool.h>

void Console_Init(UART_HandleTypeDef *huart);

/* Queue one complete diagnostic message for DMA transmission. */
void Console_Write(const char *message);

/* Format and queue one complete diagnostic message atomically. */
void Console_Printf(const char *format, ...);

/*
 * Wait until all queued console data has physically
 * finished transmitting.
 *
 * Call only from normal/main context, not from an ISR.
 */
void Console_Flush(void);

/*
 * Returns non-zero when no console transmission
 * is pending.
 */
int Console_IsIdle(void);

/* Number of messages dropped because the queue was full, a message exceeded
 * the maximum length, or UART/DMA transmission failed. */
uint32_t Console_GetDroppedCount(void);

/* Number of UART/DMA start or transmission errors. */
uint32_t Console_GetUartErrorCount(void);

/*
 * Input: one command per line. "reset" is carried out in the interrupt, so it
 * works while the main program hangs. All others wait for Console_TakeLine().
 */
#define CONSOLE_LINE_SIZE 32U
void Console_StartInput(void);
/* From USART1_IRQHandler(), in front of the HAL. */
void Console_InputInterrupt(void);
/* The same without interrupts, after a stop. */
void Console_PollInput(void);
bool Console_TakeLine(char line[CONSOLE_LINE_SIZE]);

/* After a fatal error: from now on every message is sent at once and without
 * interrupts or DMA. */
void Console_SetPolled(void);

#endif /* CONSOLE_H */
