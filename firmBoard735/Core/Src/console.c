#include "console.h"

#include "health.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CONSOLE_MESSAGE_SIZE     320U
#define CONSOLE_QUEUE_CAPACITY   64U

_Static_assert((CONSOLE_QUEUE_CAPACITY & (CONSOLE_QUEUE_CAPACITY - 1U)) == 0U,
               "console queue capacity must be a power of two");

#if defined(__GNUC__)
#define CONSOLE_DMA_STORAGE \
    __attribute__((section(".console_ram"), aligned(32)))
#else
#define CONSOLE_DMA_STORAGE
#endif

static UART_HandleTypeDef *console_uart;
static uint8_t console_messages[CONSOLE_QUEUE_CAPACITY][CONSOLE_MESSAGE_SIZE]
    CONSOLE_DMA_STORAGE;
static uint16_t console_lengths[CONSOLE_QUEUE_CAPACITY]
    CONSOLE_DMA_STORAGE;
static volatile uint32_t console_write_sequence;
static volatile uint32_t console_read_sequence;
static volatile uint32_t console_dropped_messages;
static volatile uint32_t console_uart_errors;
static volatile uint8_t console_tx_busy;
static bool console_polled;
static char input_line[CONSOLE_LINE_SIZE];
static uint32_t input_length;
static volatile bool input_ready;

static uint32_t Console_EnterCritical(void)
{
    uint32_t primask = __get_PRIMASK();

    __disable_irq();
    return primask;
}

static void Console_ExitCritical(uint32_t primask)
{
    if (primask == 0U)
    {
        __enable_irq();
    }
}

static void Console_StartNext(void)
{
    HAL_StatusTypeDef status;
    uint32_t index;
    uint32_t primask;
    uint16_t length;

    if ((console_uart == NULL) || (console_uart->hdmatx == NULL))
    {
        return;
    }

    primask = Console_EnterCritical();

    if ((console_tx_busy != 0U) ||
        (console_read_sequence == console_write_sequence))
    {
        Console_ExitCritical(primask);
        return;
    }

    index = console_read_sequence & (CONSOLE_QUEUE_CAPACITY - 1U);
    length = console_lengths[index];
    console_tx_busy = 1U;

    Console_ExitCritical(primask);

    status = HAL_UART_Transmit_DMA(console_uart,
                                   console_messages[index],
                                   length);
    if (status != HAL_OK)
    {
        primask = Console_EnterCritical();
        console_tx_busy = 0U;
        console_read_sequence++;
        console_dropped_messages++;
        console_uart_errors++;
        Console_ExitCritical(primask);

        Console_StartNext();
    }
}

static void Console_WritePolled(const uint8_t *message, uint32_t length)
{
    USART_TypeDef *uart = console_uart->Instance;

    /* 1 byte takes 87 us, the limit is far above that. */
    for (uint32_t i = 0U; i < length; i++)
    {
        for (uint32_t n = 0U;
             ((uart->ISR & USART_ISR_TXE_TXFNF) == 0U) && (n < 1000000U); n++) {}
        uart->TDR = message[i];
    }
    for (uint32_t n = 0U; ((uart->ISR & USART_ISR_TC) == 0U) && (n < 1000000U);
         n++) {}
}

static void Console_Queue(const uint8_t *message, uint32_t length)
{
    uint32_t index;
    uint32_t primask;
    uint32_t write_sequence;

    if ((console_uart == NULL) ||
        (console_uart->hdmatx == NULL) ||
        (message == NULL) ||
        (length == 0U))
    {
        return;
    }

    if (length > CONSOLE_MESSAGE_SIZE)
    {
        length = CONSOLE_MESSAGE_SIZE;
    }

    if (console_polled)
    {
        Console_WritePolled(message, length);
        return;
    }

    /* Reserve, fill, and publish a slot as one bounded critical operation.
     * Normal diagnostics come from main context, but USB error reporting can
     * also call the console from an interrupt. */
    primask = Console_EnterCritical();
    write_sequence = console_write_sequence;
    if ((write_sequence - console_read_sequence) >= CONSOLE_QUEUE_CAPACITY)
    {
        console_dropped_messages++;
        Console_ExitCritical(primask);
        return;
    }

    index = write_sequence & (CONSOLE_QUEUE_CAPACITY - 1U);
    (void)memcpy(console_messages[index], message, length);
    console_lengths[index] = (uint16_t)length;

    /* Publish only after the message and its length are visible to the ISR. */
    __DMB();
    console_write_sequence = write_sequence + 1U;
    Console_ExitCritical(primask);

    Console_StartNext();
}

void Console_Init(UART_HandleTypeDef *huart)
{
    uint32_t primask = Console_EnterCritical();

    /* USB initialization binds the console before main() binds it again. */
    if ((console_uart != NULL) && (console_uart == huart))
    {
        Console_ExitCritical(primask);
        return;
    }

    console_uart = huart;
    console_write_sequence = 0U;
    console_read_sequence = 0U;
    console_dropped_messages = 0U;
    console_uart_errors = 0U;
    console_tx_busy = 0U;

    Console_ExitCritical(primask);

}

void Console_Write(const char *message)
{
    size_t length;

    if (message == NULL)
    {
        return;
    }

    length = strlen(message);
    Console_Queue((const uint8_t *)message, (uint32_t)length);
}

void Console_Printf(const char *format, ...)
{
    char buffer[CONSOLE_MESSAGE_SIZE];
    va_list args;
    int length;

    if (format == NULL)
    {
        return;
    }

    va_start(args, format);
    length = vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);

    if (length <= 0)
    {
        return;
    }

    if ((uint32_t)length >= sizeof(buffer))
    {
        length = (int)sizeof(buffer) - 1;
    }

    Console_Queue((const uint8_t *)buffer, (uint32_t)length);
}

static void Console_CompleteActive(UART_HandleTypeDef *huart, uint8_t failed)
{
    uint32_t primask;

    if ((huart == NULL) || (huart != console_uart))
    {
        return;
    }

    primask = Console_EnterCritical();
    if (console_tx_busy != 0U)
    {
        console_tx_busy = 0U;
        console_read_sequence++;

        if (failed != 0U)
        {
            console_dropped_messages++;
            console_uart_errors++;
        }
    }
    Console_ExitCritical(primask);

    Console_StartNext();
}

void HAL_UART_TxCpltCallback(UART_HandleTypeDef *huart)
{
    Console_CompleteActive(huart, 0U);
}

void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart)
{
    /* Noise on the input is no reason to give up the running output. */
    if ((huart->gState == HAL_UART_STATE_BUSY_TX) &&
        ((huart->ErrorCode & HAL_UART_ERROR_DMA) == 0U))
    {
        return;
    }
    Console_CompleteActive(huart, 1U);
}

int Console_IsIdle(void)
{
    return ((console_read_sequence == console_write_sequence) &&
            (console_tx_busy == 0U));
}

void Console_Flush(void)
{
    while (!Console_IsIdle())
    {
        Console_StartNext();
    }
}

uint32_t Console_GetDroppedCount(void)
{
    return console_dropped_messages;
}

uint32_t Console_GetUartErrorCount(void)
{
    return console_uart_errors;
}

/* ---- input ---- */

static void Console_InputByte(char c)
{
    if ((c == '\r') || (c == '\n'))
    {
        if ((input_length == 0U) || input_ready)
        {
            return;
        }
        input_line[input_length] = '\0';
        input_length = 0U;
        if (!console_polled && (strcmp(input_line, "reset") == 0))
        {
            Health_RequestRestart(RESET_COMMAND_CONSOLE);
            return;
        }
        __DMB();
        input_ready = true;
        return;
    }
    if (input_ready)
    {
        return;
    }
    if (((c == '\b') || (c == 0x7F)) && (input_length != 0U))
    {
        input_length--;
    }
    else if ((c >= ' ') && (c < 0x7F))
    {
        /* A line that is too long becomes an unknown command. */
        if (input_length < (CONSOLE_LINE_SIZE - 1U))
        {
            input_line[input_length++] = c;
        }
    }
}

void Console_StartInput(void)
{
    if (console_uart == NULL)
    {
        return;
    }
    /* PB15 is open when nothing is plugged in. */
    MODIFY_REG(GPIOB->PUPDR, GPIO_PUPDR_PUPD15, GPIO_PUPDR_PUPD15_0);
    console_uart->Instance->ICR =
        USART_ICR_PECF | USART_ICR_FECF | USART_ICR_NECF | USART_ICR_ORECF;
    __HAL_UART_SEND_REQ(console_uart, UART_RXDATA_FLUSH_REQUEST);
    SET_BIT(console_uart->Instance->CR1, USART_CR1_RXNEIE_RXFNEIE);
}

void Console_InputInterrupt(void)
{
    USART_TypeDef *uart;

    if (console_uart == NULL)
    {
        return;
    }
    uart = console_uart->Instance;
    /* Errors are cleared here: the HAL would stop the output because of them. */
    uart->ICR = USART_ICR_PECF | USART_ICR_FECF | USART_ICR_NECF | USART_ICR_ORECF;
    while ((uart->ISR & USART_ISR_RXNE_RXFNE) != 0U)
    {
        Console_InputByte((char)uart->RDR);
    }
}

void Console_PollInput(void)
{
    if ((console_uart != NULL) && (console_uart->Instance != NULL))
    {
        Console_InputInterrupt();
    }
}

bool Console_TakeLine(char line[CONSOLE_LINE_SIZE])
{
    if (!input_ready)
    {
        return false;
    }
    __DMB();
    (void)memcpy(line, input_line, CONSOLE_LINE_SIZE);
    __DMB();
    input_ready = false;
    return true;
}

void Console_SetPolled(void)
{
    if (console_polled)
    {
        return;
    }
    if ((console_uart == NULL) || (console_uart->Instance == NULL))
    {
        /* The error came before the UART was set up: nothing can be said. */
        console_uart = NULL;
        console_polled = true;
        return;
    }
    (void)HAL_UART_AbortTransmit(console_uart);
    SET_BIT(console_uart->Instance->CR1, USART_CR1_TE | USART_CR1_RE);
    MODIFY_REG(GPIOB->PUPDR, GPIO_PUPDR_PUPD15, GPIO_PUPDR_PUPD15_0);
    console_polled = true;
}
