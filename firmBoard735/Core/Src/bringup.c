/**
 * @file    bringup.c
 * @brief   Minimal Rev B bring-up firmware ("is the MCU alive?").
 *
 * What it does:
 *   - Runs from the internal HSI (64 MHz). No PLL, no HSE, no LSE needed.
 *   - USART1 console on PB14 (TX) / PB15 (RX), AF4, 115200 8N1 (header SV1:
 *     pin 2 = TX, pin 4 = RX, pins 5/6 = GND). Polled, no DMA, no interrupts.
 *   - LED0 (PE4) blinks at 1 Hz as a heartbeat, LED1 (PE3) toggles on each
 *     character received (only if D1/R17 and D2/R19 are fitted).
 *   - Prints a banner with device ID, revision, unique ID, flash size and
 *     reset cause, then a heartbeat line every second.
 *   - Sets the supply to LDO (Rev B ties the SMPS pins to GND, RM0468
 *     Fig. 19 config 1), reporting the result on the console.
 *   - Probes the HSE (Q3, 8 MHz) once at boot and on command, and the LSE
 *     (Q2, 32.768 kHz) on command, to see if they start. The probe turns the
 *     oscillator off again; the system clock always stays on HSI.
 *
 * What it deliberately does NOT touch: FDCAN1/3 and transceivers, OCTOSPI /
 * HyperRAM, SDMMC / microSD, USB HS and the USB3300 PHY (PD8 reset, PD9 osc
 * enable stay as reset-state inputs), RTC, DMA, MPU, caches.
 *
 * Console commands (single key):
 *   h  help         i  print the banner again
 *   e  probe HSE    l  probe LSE (up to about 5 s)
 *   R  software reset
 */
#include "main.h"
#include "bringup.h"

#include <stdarg.h>
#include <stdio.h>

#define BRINGUP_BAUD        115200U
#define BRINGUP_FW_NAME     "BA2 Rev B bring-up"

/* -------------------------------------------------------------------------- */
/* USART1, polled, register level (independent of CubeMX MSP / DMA code).     */
/* -------------------------------------------------------------------------- */

static void bu_uart_init(void)
{
    GPIO_InitTypeDef gpio = {0};

    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_USART1_CLK_ENABLE();

    /* USART1 kernel clock = rcc_pclk2 (reset default, set explicitly). */
    RCC->D2CCIP2R &= ~RCC_D2CCIP2R_USART16910SEL;

    gpio.Pin       = GPIO_PIN_14 | GPIO_PIN_15;   /* PB14 TX, PB15 RX */
    gpio.Mode      = GPIO_MODE_AF_PP;
    gpio.Pull      = GPIO_PULLUP;                 /* idle-high if RX floats */
    gpio.Speed     = GPIO_SPEED_FREQ_LOW;
    gpio.Alternate = GPIO_AF4_USART1;
    HAL_GPIO_Init(GPIOB, &gpio);

    USART1->CR1 = 0U;                             /* disable while setting up */
    USART1->CR2 = 0U;
    USART1->CR3 = 0U;
    USART1->PRESC = 0U;
    USART1->BRR = (HAL_RCC_GetPCLK2Freq() + (BRINGUP_BAUD / 2U)) / BRINGUP_BAUD;
    USART1->CR1 = USART_CR1_TE | USART_CR1_RE | USART_CR1_UE;
}

static void bu_putc(char c)
{
    uint32_t start = HAL_GetTick();
    while ((USART1->ISR & USART_ISR_TXE_TXFNF) == 0U)
    {
        if ((HAL_GetTick() - start) > 10U)
        {
            return;                               /* never hang on the console */
        }
    }
    USART1->TDR = (uint8_t)c;
}

static void bu_puts(const char *s)
{
    while (*s != '\0')
    {
        bu_putc(*s++);
    }
}

static void bu_printf(const char *fmt, ...)
{
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    bu_puts(buf);
}

static int bu_getc(void)
{
    uint32_t isr = USART1->ISR;
    if ((isr & (USART_ISR_ORE | USART_ISR_FE | USART_ISR_NE | USART_ISR_PE)) != 0U)
    {
        USART1->ICR = USART_ICR_ORECF | USART_ICR_FECF | USART_ICR_NECF | USART_ICR_PECF;
    }
    if ((isr & USART_ISR_RXNE_RXFNE) != 0U)
    {
        return (int)(USART1->RDR & 0xFFU);
    }
    return -1;
}

/* -------------------------------------------------------------------------- */
/* LEDs: PE4 = LED0, PE3 = LED1, active high (R17/R19 100 R to D1/D2 to GND). */
/* -------------------------------------------------------------------------- */

static void bu_led_init(void)
{
    GPIO_InitTypeDef gpio = {0};

    __HAL_RCC_GPIOE_CLK_ENABLE();
    HAL_GPIO_WritePin(GPIOE, LED0_Pin | LED1_Pin, GPIO_PIN_RESET);

    gpio.Pin   = LED0_Pin | LED1_Pin;
    gpio.Mode  = GPIO_MODE_OUTPUT_PP;
    gpio.Pull  = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPIOE, &gpio);
}

/* -------------------------------------------------------------------------- */
/* Diagnostics                                                                 */
/* -------------------------------------------------------------------------- */

static uint32_t s_reset_flags;

static const char *bu_dev_name(uint32_t dev_id)
{
    switch (dev_id)
    {
    case 0x483U: return "STM32H72x/73x";
    case 0x450U: return "STM32H74x/75x";
    case 0x480U: return "STM32H7Ax/7Bx";
    default:     return "unknown";
    }
}

static void bu_print_reset_cause(uint32_t rsr)
{
    bu_printf("Reset cause  : 0x%08lX", (unsigned long)rsr);
    if ((rsr & RCC_RSR_PORRSTF) != 0U)   { bu_puts(" POR"); }
    if ((rsr & RCC_RSR_BORRSTF) != 0U)   { bu_puts(" BOR"); }
    if ((rsr & RCC_RSR_PINRSTF) != 0U)   { bu_puts(" PIN"); }
    if ((rsr & RCC_RSR_SFTRSTF) != 0U)   { bu_puts(" SOFT"); }
    if ((rsr & RCC_RSR_IWDG1RSTF) != 0U) { bu_puts(" IWDG"); }
    if ((rsr & RCC_RSR_WWDG1RSTF) != 0U) { bu_puts(" WWDG"); }
    if ((rsr & RCC_RSR_LPWRRSTF) != 0U)  { bu_puts(" LPWR"); }
    bu_puts("\r\n");
}

static void bu_print_banner(void)
{
    const uint32_t *uid = (const uint32_t *)UID_BASE;
    uint32_t idcode = DBGMCU->IDCODE;
    uint32_t dev_id = idcode & DBGMCU_IDCODE_DEV_ID_Msk;
    uint32_t rev_id = (idcode & DBGMCU_IDCODE_REV_ID_Msk) >> DBGMCU_IDCODE_REV_ID_Pos;
    uint32_t flash_kb = (uint32_t)(*(const uint16_t *)FLASHSIZE_BASE);

    bu_puts("\r\n========================================\r\n");
    bu_puts(" " BRINGUP_FW_NAME "\r\n");
    bu_puts(" built " __DATE__ " " __TIME__ "\r\n");
    bu_puts("========================================\r\n");
    bu_printf("Device ID    : 0x%03lX (%s)\r\n", (unsigned long)dev_id, bu_dev_name(dev_id));
    bu_printf("Revision ID  : 0x%04lX\r\n", (unsigned long)rev_id);
    bu_printf("Unique ID    : %08lX-%08lX-%08lX\r\n",
              (unsigned long)uid[2], (unsigned long)uid[1], (unsigned long)uid[0]);
    bu_printf("Flash size   : %lu KB\r\n", (unsigned long)flash_kb);
    bu_printf("SYSCLK       : %lu Hz (HSI)\r\n", (unsigned long)HAL_RCC_GetSysClockFreq());
    bu_printf("HCLK / PCLK2 : %lu / %lu Hz\r\n",
              (unsigned long)HAL_RCC_GetHCLKFreq(), (unsigned long)HAL_RCC_GetPCLK2Freq());
    bu_printf("PWR CR3      : 0x%08lX  CSR1: 0x%08lX\r\n",
              (unsigned long)PWR->CR3, (unsigned long)PWR->CSR1);
    bu_print_reset_cause(s_reset_flags);
    bu_puts("Keys: h help, i info, e HSE probe, l LSE probe, R reset\r\n\r\n");
}

static void bu_probe_hse(void)
{
    RCC_OscInitTypeDef osc = {0};
    HAL_StatusTypeDef st;

    bu_puts("HSE probe (Q3, expect 8 MHz crystal) ... ");
    osc.OscillatorType = RCC_OSCILLATORTYPE_HSE;
    osc.HSEState       = RCC_HSE_ON;
    osc.PLL.PLLState   = RCC_PLL_NONE;
    st = HAL_RCC_OscConfig(&osc);
    bu_puts((st == HAL_OK) ? "READY\r\n" : "did not start (timeout)\r\n");

    osc.HSEState = RCC_HSE_OFF;                   /* leave it off again */
    (void)HAL_RCC_OscConfig(&osc);
}

static void bu_probe_lse(void)
{
    RCC_OscInitTypeDef osc = {0};
    HAL_StatusTypeDef st;

    bu_puts("LSE probe (Q2, 32.768 kHz, up to ~5 s) ... ");
    HAL_PWR_EnableBkUpAccess();
    __HAL_RCC_LSEDRIVE_CONFIG(RCC_LSEDRIVE_LOW);
    osc.OscillatorType = RCC_OSCILLATORTYPE_LSE;
    osc.LSEState       = RCC_LSE_ON;
    osc.PLL.PLLState   = RCC_PLL_NONE;
    st = HAL_RCC_OscConfig(&osc);
    bu_puts((st == HAL_OK) ? "READY\r\n" : "did not start (timeout)\r\n");

    osc.LSEState = RCC_LSE_OFF;
    (void)HAL_RCC_OscConfig(&osc);
}

/* -------------------------------------------------------------------------- */
/* Entry                                                                       */
/* -------------------------------------------------------------------------- */

void Bringup_Run(void)
{
    HAL_StatusTypeDef pwr_status;

    /* Latch and clear the reset flags before anything else. */
    s_reset_flags = RCC->RSR;
    RCC->RSR |= RCC_RSR_RMVF;

    /* SysTick 1 ms from HSI 64 MHz (reset default clock tree, all /1). */
    (void)HAL_Init();

    bu_led_init();
    HAL_GPIO_WritePin(GPIOE, LED0_Pin | LED1_Pin, GPIO_PIN_SET);  /* lamp test */

    bu_uart_init();
    bu_puts("\r\n\r\nBA2: MCU alive, console up\r\n");

    /* Rev B: SMPS pins tied to VSS, VDDLDO = +3V3 -> LDO supply only. */
    pwr_status = HAL_PWREx_ConfigSupply(PWR_LDO_SUPPLY);
    bu_printf("Supply config: LDO %s\r\n", (pwr_status == HAL_OK) ? "OK" : "FAILED (ACTVOSRDY timeout)");

    HAL_Delay(300);
    HAL_GPIO_WritePin(GPIOE, LED0_Pin | LED1_Pin, GPIO_PIN_RESET);

    bu_print_banner();
    bu_probe_hse();                               /* Q3 is fitted on board #1 */
    bu_puts("\r\n");

    uint32_t last_beat = HAL_GetTick();
    uint32_t beats = 0U;
    uint32_t rx_count = 0U;

    for (;;)
    {
        uint32_t now = HAL_GetTick();

        if ((now - last_beat) >= 500U)
        {
            last_beat += 500U;
            HAL_GPIO_TogglePin(GPIOE, LED0_Pin);
            if (HAL_GPIO_ReadPin(GPIOE, LED0_Pin) == GPIO_PIN_SET)
            {
                beats++;
                bu_printf("alive %lu s, rx %lu\r\n", (unsigned long)beats, (unsigned long)rx_count);
            }
        }

        int c = bu_getc();
        if (c >= 0)
        {
            rx_count++;
            HAL_GPIO_TogglePin(GPIOE, LED1_Pin);
            switch (c)
            {
            case 'h':
                bu_puts("h help, i info, e HSE probe, l LSE probe, R reset\r\n");
                break;
            case 'i':
                bu_print_banner();
                break;
            case 'e':
                bu_probe_hse();
                break;
            case 'l':
                bu_probe_lse();
                last_beat = HAL_GetTick();
                break;
            case 'R':
                bu_puts("Resetting...\r\n");
                HAL_Delay(20);
                NVIC_SystemReset();
                break;
            default:
                bu_printf("echo '%c' (0x%02X)\r\n", (c >= 0x20 && c < 0x7F) ? c : '.', c);
                break;
            }
        }
    }
}
