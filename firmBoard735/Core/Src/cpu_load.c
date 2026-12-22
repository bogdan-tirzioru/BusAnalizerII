#include "cpu_load.h"

#include "stm32h7xx_hal.h"

static uint32_t window_start;
static uint32_t last_tick;
static uint32_t loops;
static uint32_t min_cycles;
static uint32_t max_cycles;
static volatile uint32_t usb_irq_cycles;
static uint32_t usb_irq_start;

void CPU_Load_Start(void)
{
  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

  loops = 0U;
  min_cycles = UINT32_MAX;
  max_cycles = 0U;
  usb_irq_cycles = 0U;
  window_start = DWT->CYCCNT;
  last_tick = window_start;
}

void CPU_Load_LoopTick(void)
{
  uint32_t now = DWT->CYCCNT;
  uint32_t cycles = now - last_tick;

  last_tick = now;
  loops++;
  if (cycles < min_cycles)
  {
    min_cycles = cycles;
  }
  if (cycles > max_cycles)
  {
    max_cycles = cycles;
  }
}

void CPU_Load_SnapshotAndReset(CPU_LoadStats *stats)
{
  /* The window ends at the last LoopTick, so it holds whole passes only. */
  uint32_t window = last_tick - window_start;
  uint64_t idle = (uint64_t)loops * min_cycles;
  uint32_t irq_cycles;
  uint32_t primask = __get_PRIMASK();

  __disable_irq();
  irq_cycles = usb_irq_cycles;
  usb_irq_cycles = 0U;
  if (primask == 0U)
  {
    __enable_irq();
  }

  stats->loops = loops;
  stats->min_cycles = (loops != 0U) ? min_cycles : 0U;
  stats->max_cycles = max_cycles;
  if ((window == 0U) || (loops == 0U))
  {
    stats->load_permille = 0U;
    stats->usb_irq_permille = 0U;
  }
  else
  {
    stats->load_permille =
        (uint32_t)((((uint64_t)window - idle) * 1000U) / window);
    stats->usb_irq_permille =
        (uint32_t)(((uint64_t)irq_cycles * 1000U) / window);
  }

  loops = 0U;
  min_cycles = UINT32_MAX;
  max_cycles = 0U;
  window_start = last_tick;
}

void CPU_Load_UsbIrqEnter(void)
{
  usb_irq_start = DWT->CYCCNT;
}

void CPU_Load_UsbIrqExit(void)
{
  usb_irq_cycles += DWT->CYCCNT - usb_irq_start;
}
