/*
 * BA2 Rev B USB HS bring-up test (USB3300 ULPI PHY), firmBoard735.
 *
 * Rev B wiring (busanalizer.pdf / BusAnalizerBOM.xlsx, fab outputs 2026-11-11):
 *   PD8  USB_PH_RESET -> USB3300 RESET (pin 9), active HIGH, R20 10k pull-down
 *   PD9  USB_EN_OSC   -> X1 ASV-24.000MHz EN, HIGH enables,   R2 10k pull-up
 *   PA5  ULPI_CK      <- USB3300 CLKOUT, 60 MHz
 *   PC0  ULPI_STP, PC2_C ULPI_DIR, PC3_C ULPI_NXT
 *
 * Test-only code. Enable with BA2_USB_BRINGUP_TEST=1. All output is
 * "BRINGUP ..." lines on the USART1 console (printf).
 *
 * Measurement method for CLKOUT: PA5 is temporarily switched to TIM2_ETR
 * (AF1), TIM2 runs in external clock mode 2 with the ETR prescaler at /8,
 * and the count is gated by the Cortex-M7 cycle counter (DWT->CYCCNT).
 * Accuracy follows the HSE crystal (a few ppm); resolution at the default
 * 20 ms gate is about 7 ppm.
 *
 * ULPI register access uses the OTG_HS "PHY viewport" at core base + 0x034,
 * as in ST's CubeF7 PWR_CurrentConsumption example. This register is marked
 * reserved in the H735 CMSIS header and is NOT documented for H725/H735
 * (see docs/USB_ULPI_REGISTER_DIAGNOSTICS.md). A timeout is therefore
 * reported as INCONCLUSIVE, never as a PHY fault. Only the USB3300 scratch
 * register (0x16) is written.
 */
#include "usb_revb_bringup.h"

#if BA2_USB_BRINGUP_TEST

#include <stdio.h>
#include <string.h>
#include "main.h"
#include "usb_device.h"
#include "usbd_def.h"

/* ---- Configuration (override as project symbols) ------------------------ */

#ifndef BA2_BRINGUP_CLK_GATE_MS
#define BA2_BRINGUP_CLK_GATE_MS        20U     /* CLKOUT count window */
#endif
#ifndef BA2_BRINGUP_CLK_TOL_PPM
#define BA2_BRINGUP_CLK_TOL_PPM        500U    /* USB 2.0 HS: +-500 ppm */
#endif
#ifndef BA2_BRINGUP_EXPECT_OSC_EN
#define BA2_BRINGUP_EXPECT_OSC_EN      1       /* 1: X1 fitted, PD9 stops the clock */
#endif
#ifndef BA2_BRINGUP_OSC_STARTUP_MS
#define BA2_BRINGUP_OSC_STARTUP_MS     10U     /* ASV oscillator start-up, max */
#endif
#ifndef BA2_BRINGUP_RESET_HOLD_US
#define BA2_BRINGUP_RESET_HOLD_US      1000U   /* RESET high time before release */
#endif
#ifndef BA2_BRINGUP_DIR_TIMEOUT_US
#define BA2_BRINGUP_DIR_TIMEOUT_US     10000U  /* DIR must be low by then */
#endif
#ifndef BA2_BRINGUP_ENUM_WAIT_MS
#define BA2_BRINGUP_ENUM_WAIT_MS       3000U   /* wait for SET_CONFIGURATION */
#endif
#ifndef BA2_BRINGUP_ENUM_PASS_MS
#define BA2_BRINGUP_ENUM_PASS_MS       2000U   /* pass limit, from USBD_Start */
#endif
#ifndef BA2_BRINGUP_ULPI_SCRATCH
#define BA2_BRINGUP_ULPI_SCRATCH       1       /* walking-ones on scratch reg */
#endif

/* Rev B pins. Use CubeMX labels when the code has been regenerated. */
#ifdef USB_PH_RESET_Pin
#define BR_RST_PORT  USB_PH_RESET_GPIO_Port
#define BR_RST_PIN   USB_PH_RESET_Pin
#else
#define BR_RST_PORT  GPIOD
#define BR_RST_PIN   GPIO_PIN_8
#endif
#ifdef USB_EN_OSC_Pin
#define BR_OSC_PORT  USB_EN_OSC_GPIO_Port
#define BR_OSC_PIN   USB_EN_OSC_Pin
#else
#define BR_OSC_PORT  GPIOD
#define BR_OSC_PIN   GPIO_PIN_9
#endif

#define BR_STP_PORT  GPIOC
#define BR_STP_PIN   GPIO_PIN_0
#define BR_DIR_PORT  GPIOC
#define BR_DIR_PIN   GPIO_PIN_2
#define BR_NXT_PORT  GPIOC
#define BR_NXT_PIN   GPIO_PIN_3
#define BR_CK_PORT   GPIOA
#define BR_CK_PIN    GPIO_PIN_5

#define BR_ETR_DIV   8U
#define BR_CLK_NOMINAL_HZ 60000000UL

extern USBD_HandleTypeDef hUsbDeviceHS;

/* Stage results for the summary line. */
static const char *s_clk  = "NOTRUN";
static const char *s_rst  = "NOTRUN";
static const char *s_ulpi = "NOTRUN";
static const char *s_enum = "NOTRUN";
static uint32_t    s_start_tick;

/* ---- Timing helpers ----------------------------------------------------- */

static void cyc_init(void)
{
  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->LAR = 0xC5ACCE55U;          /* unlock on Cortex-M7 */
  DWT->CYCCNT = 0U;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

static inline uint32_t cyc_now(void) { return DWT->CYCCNT; }

static inline uint32_t cyc_per_us(void) { return SystemCoreClock / 1000000U; }

static void delay_us(uint32_t us)
{
  uint32_t start = cyc_now();
  uint32_t span = us * cyc_per_us();
  while ((uint32_t)(cyc_now() - start) < span) { }
}

static uint32_t cyc_to_us(uint32_t cycles) { return cycles / cyc_per_us(); }

/* ---- GPIO helpers ------------------------------------------------------- */

static void gpio_out(GPIO_TypeDef *port, uint16_t pin, GPIO_PinState level)
{
  GPIO_InitTypeDef g = {0};
  HAL_GPIO_WritePin(port, pin, level);   /* preload before enabling output */
  g.Pin = pin;
  g.Mode = GPIO_MODE_OUTPUT_PP;
  g.Pull = GPIO_NOPULL;
  g.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(port, &g);
}

static void gpio_in(GPIO_TypeDef *port, uint16_t pin)
{
  GPIO_InitTypeDef g = {0};
  g.Pin = pin;
  g.Mode = GPIO_MODE_INPUT;
  g.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(port, &g);
}

static unsigned pin_level(GPIO_TypeDef *port, uint16_t pin)
{
  return (port->IDR & pin) ? 1U : 0U;
}

/* ---- CLKOUT frequency via TIM2_ETR on PA5 ------------------------------- */

static uint32_t tim2_kernel_hz(void)
{
  /* H7: timer clock = 2 x PCLK1 when the APB1 prescaler is not 1 (TIMPRE=0). */
  uint32_t pclk1 = HAL_RCC_GetPCLK1Freq();
  uint32_t d2ppre1 = (RCC->D2CFGR & RCC_D2CFGR_D2PPRE1) >> RCC_D2CFGR_D2PPRE1_Pos;
  return (d2ppre1 >= 4U) ? (2U * pclk1) : pclk1;
}

/* Returns measured frequency in Hz (0 = no edges counted). */
static uint32_t measure_clkout_hz(uint32_t gate_ms)
{
  GPIO_InitTypeDef g = {0};
  uint32_t c0, c1, n0, n1, prim;
  uint64_t hz;

  __HAL_RCC_TIM2_CLK_ENABLE();
  __HAL_RCC_TIM2_FORCE_RESET();
  __HAL_RCC_TIM2_RELEASE_RESET();

  g.Pin = BR_CK_PIN;
  g.Mode = GPIO_MODE_AF_PP;
  g.Pull = GPIO_NOPULL;
  g.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
  g.Alternate = GPIO_AF1_TIM2;           /* PA5 = TIM2_ETR */
  HAL_GPIO_Init(BR_CK_PORT, &g);

  /* External clock mode 2: count ETRF, ETR prescaler /8, no filter. */
  TIM2->PSC = 0U;
  TIM2->ARR = 0xFFFFFFFFU;
  TIM2->SMCR = (3U << TIM_SMCR_ETPS_Pos) | TIM_SMCR_ECE;
  TIM2->EGR = TIM_EGR_UG;
  TIM2->CR1 = TIM_CR1_CEN;
  delay_us(50U);                         /* let the synchroniser settle */

  prim = __get_PRIMASK();
  __disable_irq();
  n0 = TIM2->CNT; c0 = cyc_now();
  if (!prim) __enable_irq();

  delay_us(gate_ms * 1000U);

  prim = __get_PRIMASK();
  __disable_irq();
  n1 = TIM2->CNT; c1 = cyc_now();
  if (!prim) __enable_irq();

  TIM2->CR1 = 0U;
  TIM2->SMCR = 0U;
  __HAL_RCC_TIM2_CLK_DISABLE();
  gpio_in(BR_CK_PORT, BR_CK_PIN);        /* MspInit restores AF10 later */

  if ((uint32_t)(c1 - c0) == 0U)
  {
    return 0U;
  }
  hz = (uint64_t)(uint32_t)(n1 - n0) * BR_ETR_DIV * SystemCoreClock;
  hz /= (uint32_t)(c1 - c0);
  return (uint32_t)hz;
}

static int32_t ppm_error(uint32_t hz)
{
  int64_t d = (int64_t)hz - (int64_t)BR_CLK_NOMINAL_HZ;
  return (int32_t)((d * 1000000LL) / (int64_t)BR_CLK_NOMINAL_HZ);
}

static int clk_ok(uint32_t hz)
{
  int32_t e = ppm_error(hz);
  if (e < 0) e = -e;
  return (hz != 0U) && ((uint32_t)e <= BA2_BRINGUP_CLK_TOL_PPM);
}

/* ---- Stages 1 and 2 ----------------------------------------------------- */

void BA2_UsbBringup_PrePhy(void)
{
  uint32_t f_run, f_off, f_rst, timk;
  uint32_t t0, t, dir_hi_at = 0U, dir_lo_at = 0U, hold_cyc;
  unsigned dir_at_release, rst_rb_hi, rst_rb_lo, osc_rb;
  int dir_seen_hi = 0, dir_settled = 0;

  s_start_tick = HAL_GetTick();
  cyc_init();
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOC_CLK_ENABLE();
  __HAL_RCC_GPIOD_CLK_ENABLE();
  __HAL_RCC_SYSCFG_CLK_ENABLE();
  /* DIR/NXT are on the PC2_C/PC3_C pads: close the analog switches. */
  HAL_SYSCFG_AnalogSwitchConfig(SYSCFG_SWITCH_PC2, SYSCFG_SWITCH_PC2_CLOSE);
  HAL_SYSCFG_AnalogSwitchConfig(SYSCFG_SWITCH_PC3, SYSCFG_SWITCH_PC3_CLOSE);

  printf("BRINGUP START rev=B tick=%lu sysclk=%lu\r\n",
         (unsigned long)s_start_tick, (unsigned long)SystemCoreClock);

  /* STP high during PHY start-up; DIR, NXT, CK sampled as inputs. */
  gpio_out(BR_STP_PORT, BR_STP_PIN, GPIO_PIN_SET);
  gpio_in(BR_DIR_PORT, BR_DIR_PIN);
  gpio_in(BR_NXT_PORT, BR_NXT_PIN);
  gpio_in(BR_CK_PORT, BR_CK_PIN);

  /* Take over PD8/PD9 at their pull-resistor default levels (no glitch). */
  gpio_out(BR_OSC_PORT, BR_OSC_PIN, GPIO_PIN_SET);
  gpio_out(BR_RST_PORT, BR_RST_PIN, GPIO_PIN_RESET);
  osc_rb = pin_level(BR_OSC_PORT, BR_OSC_PIN);
  printf("BRINGUP PINS INFO osc_en=%u rst=%u stp=%u dir=%u nxt=%u\r\n",
         osc_rb, pin_level(BR_RST_PORT, BR_RST_PIN),
         pin_level(BR_STP_PORT, BR_STP_PIN), pin_level(BR_DIR_PORT, BR_DIR_PIN),
         pin_level(BR_NXT_PORT, BR_NXT_PIN));

  timk = tim2_kernel_hz();
  if ((BR_CLK_NOMINAL_HZ / BR_ETR_DIV) * 4U > timk)
  {
    printf("BRINGUP CLK INFO warn=tim2_clock_too_low tim2_hz=%lu\r\n",
           (unsigned long)timk);
  }

  /* --- Stage 1a: CLKOUT with oscillator on, PHY out of reset (power-on state) */
  f_run = measure_clkout_hz(BA2_BRINGUP_CLK_GATE_MS);
  printf("BRINGUP CLK %s state=running hz=%lu ppm=%ld gate_ms=%u\r\n",
         clk_ok(f_run) ? "PASS" : "FAIL", (unsigned long)f_run,
         (long)ppm_error(f_run), (unsigned)BA2_BRINGUP_CLK_GATE_MS);

  /* --- Stage 1b: USB_EN_OSC low must stop the reference (X1 fitted only) */
  HAL_GPIO_WritePin(BR_OSC_PORT, BR_OSC_PIN, GPIO_PIN_RESET);
  HAL_Delay(2U);
  f_off = measure_clkout_hz(5U);
  HAL_GPIO_WritePin(BR_OSC_PORT, BR_OSC_PIN, GPIO_PIN_SET);
#if BA2_BRINGUP_EXPECT_OSC_EN
  /* With 24 MHz removed the PHY PLL should lose lock; anything well away
   * from 60 MHz shows that PD9 really controls the reference. */
  printf("BRINGUP OSCEN %s state=osc_off hz=%lu\r\n",
         clk_ok(f_off) ? "FAIL" : "PASS", (unsigned long)f_off);
#else
  printf("BRINGUP OSCEN INFO state=osc_off hz=%lu (X1 not fitted)\r\n",
         (unsigned long)f_off);
#endif
  HAL_Delay(BA2_BRINGUP_OSC_STARTUP_MS);

  s_clk = clk_ok(f_run) ? "PASS" : "FAIL";
#if BA2_BRINGUP_EXPECT_OSC_EN
  if (clk_ok(f_off)) s_clk = "FAIL";
#endif

  /* --- Stage 2: hardware reset pulse with STP held high */
  HAL_GPIO_WritePin(BR_RST_PORT, BR_RST_PIN, GPIO_PIN_SET);
  t0 = cyc_now();
  rst_rb_hi = pin_level(BR_RST_PORT, BR_RST_PIN);
  /* CLKOUT during reset is informational: it shows whether the PHY PLL
   * keeps running while RESET is high. The measurement extends the hold. */
  f_rst = measure_clkout_hz(5U);
  while (cyc_to_us(cyc_now() - t0) < BA2_BRINGUP_RESET_HOLD_US) { }

  /* Re-check the clock right before release (datasheet: CLKOUT must be
   * active when RESET is released). */
  f_run = measure_clkout_hz(2U);
  hold_cyc = cyc_now() - t0;

  HAL_GPIO_WritePin(BR_RST_PORT, BR_RST_PIN, GPIO_PIN_RESET);
  t0 = cyc_now();
  dir_at_release = pin_level(BR_DIR_PORT, BR_DIR_PIN);
  rst_rb_lo = pin_level(BR_RST_PORT, BR_RST_PIN);
  if (dir_at_release)
  {
    dir_seen_hi = 1;
  }
  for (;;)
  {
    t = cyc_now() - t0;
    if (pin_level(BR_DIR_PORT, BR_DIR_PIN))
    {
      if (!dir_seen_hi) { dir_seen_hi = 1; dir_hi_at = t; }
      dir_settled = 0;
    }
    else if (!dir_settled)
    {
      dir_settled = 1;
      dir_lo_at = t;
    }
    /* Settled = low continuously for 100 us. */
    if (dir_settled && (cyc_to_us(t - dir_lo_at) >= 100U))
    {
      break;
    }
    if (cyc_to_us(t) >= BA2_BRINGUP_DIR_TIMEOUT_US)
    {
      dir_settled = 0;
      break;
    }
  }

  printf("BRINGUP RST INFO hold_us=%lu rst_readback=%u/%u clk_in_reset_hz=%lu "
         "clk_before_release_hz=%lu\r\n",
         (unsigned long)cyc_to_us(hold_cyc), rst_rb_hi, rst_rb_lo,
         (unsigned long)f_rst, (unsigned long)f_run);
  printf("BRINGUP RST %s dir_at_release=%u dir_seen_high=%d dir_high_at_us=%lu "
         "dir_low_at_us=%lu\r\n",
         (dir_settled && rst_rb_hi && !rst_rb_lo && clk_ok(f_run)) ? "PASS" : "FAIL",
         dir_at_release, dir_seen_hi, (unsigned long)cyc_to_us(dir_hi_at),
         (unsigned long)(dir_settled ? cyc_to_us(dir_lo_at) : 0xFFFFFFFFUL));
  s_rst = (dir_settled && rst_rb_hi && !rst_rb_lo && clk_ok(f_run)) ? "PASS" : "FAIL";

  HAL_Delay(1U);  /* keep STP and data stable after release */
  printf("BRINGUP PREPHY done tick=%lu\r\n", (unsigned long)HAL_GetTick());
}

/* ---- Stage 3: ULPI viewport --------------------------------------------- */

#define ULPI_VP_NEW    (1UL << 25)
#define ULPI_VP_RW     (1UL << 22)
#define ULPI_VP_BUSY   (1UL << 26)
#define ULPI_VP_DONE   (1UL << 27)
#define ULPI_TIMEOUT_MS 10U
#define ULPI_POLL_LIMIT 100000U

static volatile uint32_t *ulpi_vp(void)
{
  return (volatile uint32_t *)((uintptr_t)USB_OTG_HS + 0x034U);
}

static HAL_StatusTypeDef ulpi_xfer(uint32_t req, uint8_t *val, uint32_t *raw)
{
  volatile uint32_t *vp = ulpi_vp();
  uint32_t started;

  *raw = *vp;
  if (*raw & ULPI_VP_BUSY)
  {
    return HAL_BUSY;
  }
  started = HAL_GetTick();
  *vp = ULPI_VP_NEW | req;
  for (uint32_t i = 0U; i < ULPI_POLL_LIMIT; ++i)
  {
    *raw = *vp;
    if ((*raw & ULPI_VP_DONE) && !(*raw & ULPI_VP_BUSY))
    {
      if (val) *val = (uint8_t)(*raw & 0xFFU);
      return HAL_OK;
    }
    if ((HAL_GetTick() - started) >= ULPI_TIMEOUT_MS)
    {
      return HAL_TIMEOUT;
    }
  }
  return HAL_TIMEOUT;
}

static HAL_StatusTypeDef ulpi_read(uint8_t addr, uint8_t *val, uint32_t *raw)
{
  return ulpi_xfer((uint32_t)addr << 16, val, raw);
}

static HAL_StatusTypeDef ulpi_write(uint8_t addr, uint8_t val, uint32_t *raw)
{
  return ulpi_xfer(ULPI_VP_RW | ((uint32_t)addr << 16) | val, NULL, raw);
}

static const char *st_name(HAL_StatusTypeDef st)
{
  return (st == HAL_BUSY) ? "BUSY" : (st == HAL_TIMEOUT) ? "TIMEOUT" : "ERROR";
}

void BA2_UsbBringup_Ulpi(void)
{
  static const uint8_t id_addr[4] = {0x00U, 0x01U, 0x02U, 0x03U};
  uint8_t id[2][4] = {{0}};
  uint8_t v = 0U;
  uint32_t raw = 0U;
  HAL_StatusTypeDef st;
  uint16_t vid, pid;

  printf("BRINGUP ULPI INFO GUSBCFG=%08lX viewport=experimental\r\n",
         (unsigned long)USB_OTG_HS->GUSBCFG);

  for (int pass = 0; pass < 2; ++pass)
  {
    for (int i = 0; i < 4; ++i)
    {
      st = ulpi_read(id_addr[i], &id[pass][i], &raw);
      if (st != HAL_OK)
      {
        printf("BRINGUP ULPI INCONCLUSIVE step=id addr=%02X status=%s raw=%08lX\r\n",
               (unsigned)id_addr[i], st_name(st), (unsigned long)raw);
        s_ulpi = "INCONCLUSIVE";
        return;
      }
    }
  }
  vid = (uint16_t)((id[0][1] << 8) | id[0][0]);
  pid = (uint16_t)((id[0][3] << 8) | id[0][2]);
  if ((vid != 0x0424U) || (pid != 0x0004U) ||
      (id[0][0] != id[1][0]) || (id[0][1] != id[1][1]) ||
      (id[0][2] != id[1][2]) || (id[0][3] != id[1][3]))
  {
    printf("BRINGUP ULPI FAIL step=id vid=%04X pid=%04X second=%02X%02X:%02X%02X\r\n",
           (unsigned)vid, (unsigned)pid, (unsigned)id[1][1], (unsigned)id[1][0],
           (unsigned)id[1][3], (unsigned)id[1][2]);
    s_ulpi = "FAIL";
    return;
  }
  printf("BRINGUP ULPI PASS step=id vid=%04X pid=%04X\r\n",
         (unsigned)vid, (unsigned)pid);

  {
    static const uint8_t regs[] = {0x04U, 0x07U, 0x0AU, 0x13U, 0x15U};
    static const char *const names[] = {"func", "iface", "otg", "irqstat", "debug"};
    uint8_t r[5] = {0};
    for (unsigned i = 0U; i < 5U; ++i)
    {
      if (ulpi_read(regs[i], &r[i], &raw) != HAL_OK)
      {
        printf("BRINGUP ULPI INCONCLUSIVE step=%s raw=%08lX\r\n", names[i],
               (unsigned long)raw);
        s_ulpi = "INCONCLUSIVE";
        return;
      }
    }
    printf("BRINGUP ULPI INFO func=%02X iface=%02X otg=%02X irqstat=%02X debug=%02X "
           "xcvr=%u term=%u opmode=%u suspendm=%u linestate=%u\r\n",
           r[0], r[1], r[2], r[3], r[4],
           (unsigned)(r[0] & 3U), (unsigned)((r[0] >> 2) & 1U),
           (unsigned)((r[0] >> 3) & 3U), (unsigned)((r[0] >> 6) & 1U),
           (unsigned)(r[4] & 3U));
  }

#if BA2_BRINGUP_ULPI_SCRATCH
  {
    /* Scratch register 0x16 (write/read). Exercises DATA0..7 both ways. */
    static const uint8_t pat[] = {0x00U, 0xFFU, 0x55U, 0xAAU, 0x01U, 0x02U,
                                  0x04U, 0x08U, 0x10U, 0x20U, 0x40U, 0x80U,
                                  0xFEU, 0xFDU, 0xFBU, 0xF7U, 0xEFU, 0xDFU,
                                  0xBFU, 0x7FU};
    uint8_t stuck_diff = 0U;
    unsigned errors = 0U;
    for (unsigned i = 0U; i < sizeof(pat); ++i)
    {
      st = ulpi_write(0x16U, pat[i], &raw);
      if (st == HAL_OK) st = ulpi_read(0x16U, &v, &raw);
      if (st != HAL_OK)
      {
        printf("BRINGUP ULPI INCONCLUSIVE step=scratch pat=%02X status=%s raw=%08lX\r\n",
               (unsigned)pat[i], st_name(st), (unsigned long)raw);
        s_ulpi = "INCONCLUSIVE";
        return;
      }
      if (v != pat[i])
      {
        ++errors;
        stuck_diff |= (uint8_t)(v ^ pat[i]);
        printf("BRINGUP ULPI INFO scratch_mismatch wrote=%02X read=%02X\r\n",
               (unsigned)pat[i], (unsigned)v);
      }
    }
    (void)ulpi_write(0x16U, 0x00U, &raw);
    printf("BRINGUP ULPI %s step=scratch patterns=%u errors=%u bad_bits=%02X\r\n",
           errors ? "FAIL" : "PASS", (unsigned)sizeof(pat), errors,
           (unsigned)stuck_diff);
    s_ulpi = errors ? "FAIL" : "PASS";
  }
#else
  s_ulpi = "PASS";
#endif
}

/* ---- Stage 4 (device side) ---------------------------------------------- */

void BA2_UsbBringup_PostStart(void)
{
  uint32_t t0 = HAL_GetTick();
  uint32_t t_default = 0U, t_addr = 0U, t_cfg = 0U;
  uint8_t last = 0xFFU;

  while ((HAL_GetTick() - t0) < BA2_BRINGUP_ENUM_WAIT_MS)
  {
    uint8_t s = hUsbDeviceHS.dev_state;
    uint32_t now = HAL_GetTick() - t0;
    if (s != last)
    {
      if (s == USBD_STATE_DEFAULT && !t_default) t_default = now ? now : 1U;
      if (s == USBD_STATE_ADDRESSED && !t_addr) t_addr = now ? now : 1U;
      if (s == USBD_STATE_CONFIGURED) { t_cfg = now ? now : 1U; break; }
      last = s;
    }
  }

  {
    uint32_t dsts = ((USB_OTG_DeviceTypeDef *)((uint32_t)USB_OTG_HS +
                     USB_OTG_DEVICE_BASE))->DSTS;
    unsigned enumspd = (unsigned)((dsts & USB_OTG_DSTS_ENUMSPD) >> USB_OTG_DSTS_ENUMSPD_Pos);
    int hs = (hUsbDeviceHS.dev_speed == USBD_SPEED_HIGH);
    int pass = t_cfg && hs && (t_cfg <= BA2_BRINGUP_ENUM_PASS_MS);
    printf("BRINGUP ENUM %s state=%u t_reset_ms=%lu t_addr_ms=%lu t_config_ms=%lu "
           "speed=%s enumspd=%u\r\n",
           pass ? "PASS" : "FAIL", (unsigned)hUsbDeviceHS.dev_state,
           (unsigned long)t_default, (unsigned long)t_addr, (unsigned long)t_cfg,
           hs ? "HS" : "FS/none", enumspd);
    s_enum = pass ? "PASS" : "FAIL";
  }

  printf("BRINGUP SUMMARY %s clk=%s rst=%s ulpi=%s enum=%s total_ms=%lu\r\n",
         (!strcmp(s_clk, "PASS") && !strcmp(s_rst, "PASS") &&
          !strcmp(s_enum, "PASS") && strcmp(s_ulpi, "FAIL")) ? "PASS" : "FAIL",
         s_clk, s_rst, s_ulpi, s_enum,
         (unsigned long)(HAL_GetTick() - s_start_tick));
}

#endif /* BA2_USB_BRINGUP_TEST */
