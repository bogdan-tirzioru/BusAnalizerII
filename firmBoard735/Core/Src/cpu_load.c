#include "cpu_load.h"

#include "stm32h7xx_hal.h"

static uint32_t window_start;
static uint32_t last_tick;
static uint32_t loops[2];           /* [1] = passes that waited for a copy */
static uint32_t min_cycles[2];
static uint32_t max_cycles;
static volatile uint32_t usb_irq_cycles;
static uint32_t usb_irq_start;

static void Clear(void)
{
  for (uint32_t i = 0U; i < 2U; i++)
  {
    loops[i] = 0U;
    min_cycles[i] = UINT32_MAX;
  }
  max_cycles = 0U;
}

void CPU_Load_Start(void)
{
  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

  Clear();
  usb_irq_cycles = 0U;
  window_start = DWT->CYCCNT;
  last_tick = window_start;
}

void CPU_Load_LoopTick(bool waited)
{
  uint32_t now = DWT->CYCCNT;
  uint32_t cycles = now - last_tick;

  last_tick = now;
  loops[waited]++;
  if (cycles < min_cycles[waited])
  {
    min_cycles[waited] = cycles;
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
  uint64_t idle = ((uint64_t)loops[0] * min_cycles[0]) +
                  ((uint64_t)loops[1] * min_cycles[1]);
  uint32_t irq_cycles;
  uint32_t primask = __get_PRIMASK();

  __disable_irq();
  irq_cycles = usb_irq_cycles;
  usb_irq_cycles = 0U;
  if (primask == 0U)
  {
    __enable_irq();
  }

  stats->loops = loops[0] + loops[1];
  stats->min_cycles = (loops[0] != 0U) ? min_cycles[0] : 0U;
  stats->max_cycles = max_cycles;
  if ((window == 0U) || (stats->loops == 0U))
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

  Clear();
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
