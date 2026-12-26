#include "health.h"

#include "ba2_clock.h"
#include "board_id.h"
#include "can_buffers.h"
#include "can_capture_buffer.h"
#include "can_sniffer.h"
#include "can_tx.h"
#include "console.h"
#include "gs_usb_app.h"
#include "hyperram_dma.h"
#include "usb_device.h"
#include "usbd_def.h"

#include <stdio.h>
#include <string.h>

/* A test before the main loop can take long, so there is no time limit then. */
#define WATCHDOG_IN_START    (BA2_PRODUCTION && !BA2_HYPERRAM_FULL_TEST)
#define START_IS_GOOD_MS     10000U
#define HANG_MS              2000U
#define RESTART_DELAY_MS     20U

/* HyperRAM errors within a minute that make it faulty. */
#define HYPERRAM_ERRORS      5U
#define HYPERRAM_WINDOW_MS   60000U

/* 3.3 V: what BA2's parts need, with a margin. */
#define SUPPLY_MIN_MV        3100U
#define SUPPLY_MAX_MV        3500U
#define SUPPLY_BACK_MV       20U
/* At 528 MHz (VOS0) with the internal regulator the chip may have 105 degrees C
 * (DS13312 table 14). In 0.1 degrees C. */
#define HOT_WARNING          900
#define HOT_LIMIT            1050
#define HOT_BACK             850
#define ADC_SAMPLES          16U

extern USBD_HandleTypeDef hUsbDeviceHS;
extern PCD_HandleTypeDef hpcd_USB_OTG_HS;
extern FDCAN_HandleTypeDef hfdcan1;
extern FDCAN_HandleTypeDef hfdcan3;

static volatile uint32_t restart_in_ms;
static volatile uint32_t loop_passes;
static bool in_main_loop;
static bool stopped;                 /* after a fault */
static bool counted_as_good;
static uint32_t main_loop_tick;
static CPU_LoadStats cpu;

static struct
{
  bool ready;
  uint32_t vref_cal;
  uint32_t t30_cal;
  uint32_t t110_cal;
  bool converting;
  bool temperature;          /* channel of the running conversion */
  uint32_t samples;
  uint32_t sum_vref;
  uint32_t sum_temperature;
  uint32_t tick;
  uint16_t mv, min_mv, max_mv;
  int16_t t, t_min, t_max;
  bool bad_supply;
  bool hot;
  bool too_hot;
} power;

static struct
{
  uint32_t times[HYPERRAM_ERRORS];
  uint32_t count;
  bool faulty;
} hyperram;

/* ---- version ----------------------------------------------------------- */

void Health_GetVersion(Health_Version *version)
{
  (void)memset(version, 0, sizeof(*version));
  version->magic = HEALTH_VERSION_MAGIC;
  version->layout = 1U;
  version->size = (uint16_t)sizeof(*version);
  (void)strncpy(version->version, BA2_VERSION, sizeof(version->version) - 1U);
  (void)strncpy(version->commit, BA2_GIT_COMMIT, sizeof(version->commit) - 1U);
  version->modified = BA2_GIT_MODIFIED;
  version->production = BA2_PRODUCTION;
  version->uid[0] = HAL_GetUIDw0();
  version->uid[1] = HAL_GetUIDw1();
  version->uid[2] = HAL_GetUIDw2();
  (void)strncpy(version->board, BoardID_GetName(), sizeof(version->board) - 1U);
}

/* ---- watchdog ---------------------------------------------------------- */

/* Counts with the 32 kHz LSI, so it does not depend on the main clock. */
#if BA2_PRODUCTION
static void StartWatchdog(uint32_t prescaler, uint32_t reload)
{
  /* Not while the debugger has stopped the program. */
  SET_BIT(DBGMCU->APB4FZ1, DBGMCU_APB4FZ1_DBG_IWDG1);
  IWDG1->KR = 0xCCCCU;
  IWDG1->KR = 0x5555U;
  IWDG1->PR = prescaler;
  IWDG1->RLR = reload;
  while ((IWDG1->SR & (IWDG_SR_PVU | IWDG_SR_RVU)) != 0U) {}
  IWDG1->KR = 0xAAAAU;
}
#endif

void Health_FeedWatchdog(void)
{
#if BA2_PRODUCTION
  IWDG1->KR = 0xAAAAU;
#endif
}

/* ---- 3.3 V and temperature --------------------------------------------- */

#define CH_TEMPERATURE 17U
#define CH_VREFINT     18U

/* Factory values, taken at 3.3 V. ADC3 has 12 bits; if the values were stored
 * with 16 bits they are recognised by their size. */
static uint32_t Calibration(uint32_t address)
{
  uint32_t value = *(const volatile uint16_t *)address;

  return (value > 0xFFFU) ? (value >> 4) : value;
}

/* False: status then says "not measured". */
static bool StartMeasuring(void)
{
  uint32_t start;

  power.vref_cal = Calibration(0x1FF1E860U);
  power.t30_cal = Calibration(0x1FF1E820U);
  power.t110_cal = Calibration(0x1FF1E840U);
  if ((power.vref_cal < 1200U) || (power.vref_cal > 1800U) ||
      (power.t110_cal <= power.t30_cal))
  {
    return false;
  }

  /* 64 MHz HSI / 4: independent of the PLLs. */
  MODIFY_REG(RCC->D1CCIPR, RCC_D1CCIPR_CKPERSEL, 0U);
  MODIFY_REG(RCC->D3CCIPR, RCC_D3CCIPR_ADCSEL, RCC_D3CCIPR_ADCSEL_1);
  __HAL_RCC_ADC3_CLK_ENABLE();
  ADC3_COMMON->CCR = ADC_CCR_PRESC_1 | ADC_CCR_TSEN | ADC_CCR_VREFEN;
  ADC3->CR = 0U;                      /* leave deep power down */
  ADC3->CR = ADC_CR_ADVREGEN;
  HAL_Delay(2U);
  ADC3->CR = ADC_CR_ADVREGEN | ADC_CR_ADCAL;
  start = HAL_GetTick();
  while (((ADC3->CR & ADC_CR_ADCAL) != 0U) && ((HAL_GetTick() - start) < 10U)) {}
  ADC3->ISR = ADC_ISR_ADRDY;
  /* The ADC ignores ADEN for 4 of its clocks after the calibration. */
  while ((ADC3->ISR & ADC_ISR_ADRDY) == 0U)
  {
    if ((ADC3->CR & ADC_CR_ADEN) == 0U)
    {
      ADC3->CR = ADC_CR_ADVREGEN | ADC_CR_ADEN;
    }
    if ((HAL_GetTick() - start) >= 20U)
    {
      return false;
    }
  }
  ADC3->CFGR = ADC3_CFGR_RES & 0U;    /* 12 bits, right aligned, by software */
  /* 640.5 clocks = 40 us; the datasheet asks for 9 us. */
  ADC3->SMPR2 = (7U << ((CH_TEMPERATURE - 10U) * 3U)) |
                (7U << ((CH_VREFINT - 10U) * 3U));
  power.min_mv = 0xFFFFU;
  power.t_min = INT16_MAX;
  power.t_max = INT16_MIN;
  power.ready = true;
  return true;
}

static void JudgeSupply(void)
{
  bool bad = (power.mv < SUPPLY_MIN_MV) || (power.mv > SUPPLY_MAX_MV);

  if (bad && !power.bad_supply)
  {
    power.bad_supply = true;
    FaultLog_Add(PART_SUPPLY, FAULT_VOLTAGE, ACTION_NONE, power.mv, 0U);
  }
  else if ((power.mv >= (SUPPLY_MIN_MV + SUPPLY_BACK_MV)) &&
           (power.mv <= (SUPPLY_MAX_MV - SUPPLY_BACK_MV)))
  {
    power.bad_supply = false;
  }
}

static void JudgeTemperature(void)
{
  uint32_t degrees = (uint32_t)(int32_t)(power.t / 10);

  if ((power.t >= HOT_LIMIT) && !power.too_hot)
  {
    power.too_hot = true;
    FaultLog_Add(PART_TEMPERATURE, FAULT_TOO_HOT, ACTION_SENDING_OFF,
                 degrees, 0U);
    Console_Printf("BA2 is too hot (%ld C): sending is off\r\n", (long)degrees);
  }
  else if ((power.t >= HOT_WARNING) && !power.hot)
  {
    power.hot = true;
    FaultLog_Add(PART_TEMPERATURE, FAULT_TEMPERATURE, ACTION_NONE, degrees, 0U);
  }
  else if (power.t < HOT_BACK)
  {
    power.hot = false;
    power.too_hot = false;
  }
}

/* One conversion per millisecond, so a new value about 30 times a second. */
static void Measure(void)
{
  uint32_t now = HAL_GetTick();
  uint32_t value;

  if (!power.ready || (now == power.tick))
  {
    return;
  }
  power.tick = now;
  if (power.converting)
  {
    if ((ADC3->ISR & ADC_ISR_EOC) == 0U)
    {
      return;
    }
    value = ADC3->DR;
    if (power.temperature)
    {
      power.sum_temperature += value;
      power.samples++;
    }
    else
    {
      power.sum_vref += value;
    }
  }

  if (power.samples == ADC_SAMPLES)
  {
    int32_t t30 = (int32_t)power.t30_cal;
    int32_t mv = (int32_t)((3300U * power.vref_cal * ADC_SAMPLES) /
                           ((power.sum_vref != 0U) ? power.sum_vref : 1U));
    /* What the sensor would have read at 3.3 V, times 16. */
    int32_t at_3v3 = ((int32_t)power.sum_temperature * mv) / 3300;

    power.mv = (uint16_t)mv;
    power.t = (int16_t)(300 + (((at_3v3 - (t30 * (int32_t)ADC_SAMPLES)) * 800) /
        (((int32_t)power.t110_cal - t30) * (int32_t)ADC_SAMPLES)));
    power.min_mv = (power.mv < power.min_mv) ? power.mv : power.min_mv;
    power.max_mv = (power.mv > power.max_mv) ? power.mv : power.max_mv;
    power.t_min = (power.t < power.t_min) ? power.t : power.t_min;
    power.t_max = (power.t > power.t_max) ? power.t : power.t_max;
    power.samples = 0U;
    power.sum_vref = 0U;
    power.sum_temperature = 0U;
    JudgeSupply();
    JudgeTemperature();
  }

  power.temperature = power.converting ? !power.temperature : false;
  power.converting = true;
  ADC3->SQR1 = (power.temperature ? CH_TEMPERATURE : CH_VREFINT)
               << ADC_SQR1_SQ1_Pos;
  ADC3->CR |= ADC_CR_ADSTART;
}

bool Health_SendingAllowed(void)
{
  return !power.too_hot;
}

/* Fast detector of the MCU. The supply may be gone a moment later, so this
 * comes before every other interrupt but USB. */
static void StartVoltageDetector(void)
{
  PWR_PVDTypeDef pvd = { PWR_PVDLEVEL_6, PWR_PVD_MODE_IT_RISING };

  HAL_PWR_ConfigPVD(&pvd);
  HAL_PWR_EnablePVD();
  HAL_NVIC_SetPriority(PVD_AVD_IRQn, 1U, 0U);
  HAL_NVIC_EnableIRQ(PVD_AVD_IRQn);
}

void PVD_AVD_IRQHandler(void)
{
  HAL_PWREx_PVD_AVD_IRQHandler();
}

void HAL_PWR_PVDCallback(void)
{
  if (__HAL_PWR_GET_FLAG(PWR_FLAG_PVDO) != 0U)
  {
    FaultLog_Add(PART_SUPPLY, FAULT_VOLTAGE_DIP, ACTION_NONE, 0U, 0U);
  }
}

/* ---- HyperRAM ---------------------------------------------------------- */

void Health_HyperRamError(FaultLog_Fault fault, uint32_t detail)
{
  uint32_t now = HAL_GetTick();
  uint32_t oldest;

  FaultLog_Add(PART_HYPERRAM, fault,
               (fault == FAULT_DATA_DAMAGED) ? ACTION_DATA_DROPPED : ACTION_NONE,
               detail, 0U);
  oldest = hyperram.times[hyperram.count % HYPERRAM_ERRORS];
  hyperram.times[hyperram.count % HYPERRAM_ERRORS] = now;
  hyperram.count++;
  if (hyperram.faulty || (hyperram.count <= HYPERRAM_ERRORS) ||
      ((now - oldest) > HYPERRAM_WINDOW_MS))
  {
    return;
  }

  hyperram.faulty = true;
#if BA2_PRODUCTION
  /* A restart that did not help is not tried again and again. */
  if ((FaultLog_ResetReason() == RESET_SUPERVISION) &&
      ((FaultLog_ResetDetail() >> 8) == (uint32_t)PART_HYPERRAM))
  {
    FaultLog_Add(PART_HYPERRAM, FAULT_HYPERRAM_FAULTY, ACTION_NONE, 0U, 0U);
    Console_Printf("The HyperRAM is still faulty after a restart\r\n");
    return;
  }
#endif
  FaultLog_Add(PART_HYPERRAM, FAULT_HYPERRAM_FAULTY,
               BA2_PRODUCTION ? ACTION_RESTARTED : ACTION_STOPPED, 0U, 0U);
  FaultLog_PartFailed(PART_HYPERRAM, FAULT_HYPERRAM_FAULTY);
}

/* ---- start ------------------------------------------------------------- */

void Health_Start(void)
{
  FaultLog_Init();
#if WATCHDOG_IN_START
  StartWatchdog(6U, 0xFFFU);          /* / 256: 32 s */
#endif
}

void Health_ClocksReady(void)
{
  Clock_Init();
  FaultLog_AddReset();
  StartVoltageDetector();
  if (!StartMeasuring())
  {
    Health_StartTestFailed(PART_SUPPLY);
  }
}

void Health_StartTestFailed(FaultLog_Part part)
{
  FaultLog_Add(part, FAULT_START_TEST, ACTION_NONE, 0U, 0U);
}

void Health_MainLoop(void)
{
#if BA2_PRODUCTION
  StartWatchdog(3U, 4000U);           /* / 32: 4 s */
#endif
  Console_StartInput();
  main_loop_tick = HAL_GetTick();
  in_main_loop = true;
}

/* ---- restart ----------------------------------------------------------- */

void Health_LeaveBuses(void)
{
#if BA2_ENABLE_CAN
  if ((RCC->APB1HENR & RCC_APB1HENR_FDCANEN) != 0U)
  {
    FDCAN_GlobalTypeDef *const cans[] = { FDCAN1, FDCAN3 };

    for (uint32_t i = 0U; i < 2U; i++)
    {
      /* What waits is cancelled, a frame on the bus goes to its end, then the
       * controller leaves the bus. */
      cans[i]->TXBCR = 0xFFFFFFFFU;
      SET_BIT(cans[i]->CCCR, FDCAN_CCCR_CSR);
    }
  }
#endif
}

void Health_RequestRestart(FaultLog_Reset reason)
{
  if (restart_in_ms == 0U)
  {
    FaultLog_NoteReset(reason, 0U);
    Health_LeaveBuses();
    restart_in_ms = RESTART_DELAY_MS;
  }
}

bool Health_IsRestarting(void)
{
  return restart_in_ms != 0U;
}

void Health_Tick(void)
{
  static uint32_t last_passes;
  static uint32_t hanging_ms;

  FaultLog_Tick();
  if (restart_in_ms != 0U)
  {
    restart_in_ms--;
    if (restart_in_ms == 0U)
    {
      NVIC_SystemReset();
    }
  }

  if (!in_main_loop || (loop_passes != last_passes))
  {
    last_passes = loop_passes;
    hanging_ms = 0U;
    return;
  }
  hanging_ms++;
  if (hanging_ms == HANG_MS)
  {
    FaultLog_Hang();
  }
}

void Health_StoppedStart(void)
{
  in_main_loop = false;   /* it is known that it does not run */
  stopped = true;
}

void Health_StoppedPoll(bool millisecond)
{
  if (millisecond)
  {
    HAL_IncTick();
    Health_Tick();
    Health_FeedWatchdog();
  }
#if BA2_ENABLE_USB
  if (hpcd_USB_OTG_HS.State == HAL_PCD_STATE_READY)
  {
    HAL_PCD_IRQHandler(&hpcd_USB_OTG_HS);
  }
#if BA2_CAN_HOST_CONTROLLED
  GS_USB_App_StoppedPoll();
#endif
#endif
  Console_PollInput();
  Health_Console();
}

/* ---- main loop --------------------------------------------------------- */

void Health_SetLoad(const CPU_LoadStats *load)
{
  cpu = *load;
}

void Health_Task(void)
{
  static uint32_t second_tick;
  uint32_t now = HAL_GetTick();

  loop_passes++;
  Health_FeedWatchdog();
  Measure();
  Health_Console();

  if (!counted_as_good && ((now - main_loop_tick) >= START_IS_GOOD_MS))
  {
    counted_as_good = true;
    FaultLog_Running();
  }
  if ((now - second_tick) >= 1000U)
  {
    second_tick = now;
#if BA2_CAN_HOST_CONTROLLED
    GS_USB_App_Supervise();
#endif
  }
}

/* ---- status ------------------------------------------------------------ */

void Health_GetStatus(Health_Status *s)
{
  uint64_t utc = Clock_UtcUs();
  uint32_t mhz = SystemCoreClock / 1000000U;

  (void)memset(s, 0, sizeof(*s));
  s->magic = HEALTH_STATUS_MAGIC;
  s->layout = 1U;
  s->size = (uint16_t)sizeof(*s);
  s->uptime_ms = HAL_GetTick();
  s->boots = FaultLog_Boots();
  s->reset_reason = (uint32_t)FaultLog_ResetReason();
  s->reset_detail = FaultLog_ResetDetail();
  s->previous_uptime_ms = FaultLog_PreviousUptimeMs();
  for (uint32_t i = 0U; i < (uint32_t)RESET_REASONS; i++)
  {
    s->resets[i] = FaultLog_ResetCount((FaultLog_Reset)i);
  }
  s->errors = FaultLog_Total();
  s->utc_low = (uint32_t)utc;
  s->utc_high = (uint32_t)(utc >> 32);
  s->zone_min = Clock_ZoneMinutes();
  if (power.max_mv != 0U)
  {
    s->supply_mv = power.mv;
    s->supply_min_mv = power.min_mv;
    s->supply_max_mv = power.max_mv;
    s->temperature = power.t;
    s->temperature_min = power.t_min;
    s->temperature_max = power.t_max;
  }
  s->load_permille = (uint16_t)cpu.load_permille;
  s->usb_load_permille = (uint16_t)cpu.usb_irq_permille;
  s->loop_max_us = cpu.max_cycles / ((mhz != 0U) ? mhz : 1U);
  s->queue_used = CAN_CaptureBuffer_GetCount();
  s->queue_max = CAN_CaptureBuffer_GetMost();
  s->queue_size = CAN_CAPTURE_CAPACITY;
#if BA2_HYPERRAM_BUFFERS
  {
    CAN_BuffersStatus b;

    CAN_Buffers_GetStatus(&b);
    s->buffer_used = b.usb_used;
    s->buffer_max = b.usb_max;
    s->buffer_size = CAN_BUFFERS_USB_RECORDS;
    s->hyperram_copy_errors = b.dma_errors;
    CAN_Buffers_GetChecks(&s->hyperram_damaged, &s->hyperram_test_errors);
  }
#endif
  s->hyperram_faulty = hyperram.faulty ? 1U : 0U;
  s->usb_state = hUsbDeviceHS.dev_state;
  s->usb_high_speed = (hUsbDeviceHS.dev_speed == USBD_SPEED_HIGH) ? 1U : 0U;
  s->condition = (uint8_t)((power.too_hot ? HEALTH_TOO_HOT : 0U) |
                           (stopped ? HEALTH_STOPPED : 0U));
#if BA2_CAN_HOST_CONTROLLED
  s->usb_restarts = GS_USB_App_Restarts();
#endif
  s->console_lost = Console_GetDroppedCount();
#if BA2_ENABLE_CAN
  for (uint32_t i = 0U; i < 2U; i++)
  {
    CAN_Sniffer_GetHealth((i == 0U) ? CAN_SNIFFER_CHANNEL_2
                                    : CAN_SNIFFER_CHANNEL_1, &s->channel[i]);
    if (stopped)
    {
      s->channel[i].started = 0U;
      s->channel[i].state = (uint8_t)CAN_BUS_STOPPED;
    }
  }
#endif
}

/* ---- console ----------------------------------------------------------- */

static void PrintVersion(void)
{
  Console_Printf("Firmware     : %s, commit %s%s, %s build\r\n",
                 BA2_VERSION, BA2_GIT_COMMIT,
                 (BA2_GIT_MODIFIED != 0) ? " with changes" : "",
                 BA2_PRODUCTION ? "production" : "development");
  Console_Printf("Board        : %s, serial number %08lX-%08lX-%08lX\r\n",
                 BoardID_GetName(), (unsigned long)HAL_GetUIDw0(),
                 (unsigned long)HAL_GetUIDw1(), (unsigned long)HAL_GetUIDw2());
}

static void PrintReset(void)
{
  uint32_t reason = (uint32_t)FaultLog_ResetReason();

  Console_Printf("Last reset   : %s, detail 0x%lX, BA2 had run for %lu s\r\n",
                 FaultLog_ResetName(reason),
                 (unsigned long)FaultLog_ResetDetail(),
                 (unsigned long)(FaultLog_PreviousUptimeMs() / 1000U));
  Console_Printf("Starts       : %lu since power-up\r\n",
                 (unsigned long)FaultLog_Boots());
}

static void PrintEntry(const FaultLog_Entry *e)
{
  char time[CLOCK_TEXT_SIZE];

  Clock_Format(e->utc_s, time);
  Console_Printf("#%lu %s, start %lu + %lu.%03lu s: %s: %s "
                 "(0x%lX, 0x%lX), %lu times, %s\r\n",
                 (unsigned long)e->number, time, (unsigned long)e->boot,
                 (unsigned long)(e->uptime_ms / 1000U),
                 (unsigned long)(e->uptime_ms % 1000U),
                 FaultLog_PartName(e->part), FaultLog_FaultName(e->fault),
                 (unsigned long)e->arg0, (unsigned long)e->arg1,
                 (unsigned long)e->count, FaultLog_ActionName(e->action));
}

static void PrintErrors(void)
{
  uint32_t total = FaultLog_Total();
  uint32_t age = (total < FAULT_LOG_ENTRIES) ? total : FAULT_LOG_ENTRIES;

  Console_Printf("Error log    : %lu lines since power-up, the last %lu:\r\n",
                 (unsigned long)total, (unsigned long)age);
  while (age != 0U)
  {
    FaultLog_Entry entry;

    age--;
    if (FaultLog_Get(age, &entry))
    {
      PrintEntry(&entry);
    }
  }
}

static void PrintStatus(void)
{
  static const char *const states[] =
  {
    "active", "warning", "passive", "bus-off", "stopped"
  };
  static const char *const names[] = { "J4", "J5" };
  Health_Status s;
  char time[CLOCK_TEXT_SIZE];

  Health_GetStatus(&s);
  Clock_Format(Clock_UtcSeconds(), time);
  Console_Printf("Running for  : %lu s, %s\r\n",
                 (unsigned long)(s.uptime_ms / 1000U), time);
  if ((s.condition & HEALTH_STOPPED) != 0U)
  {
    Console_Printf("STOPPED after a fault, see errors. reset starts BA2 again\r\n");
  }
  PrintReset();
  if (s.supply_mv == 0U)
  {
    Console_Printf("Supply       : NOT MEASURED, chip temperature neither\r\n");
  }
  else
  {
    Console_Printf("Supply       : %u mV (%u to %u), chip %d C (%d to %d)\r\n",
                   s.supply_mv, s.supply_min_mv, s.supply_max_mv,
                   s.temperature / 10, s.temperature_min / 10,
                   s.temperature_max / 10);
  }
  Console_Printf("Load         : %u.%u %%, queue most %lu of %lu, HyperRAM "
                 "buffer most %lu of %lu\r\n",
                 s.load_permille / 10U, s.load_permille % 10U,
                 (unsigned long)s.queue_max, (unsigned long)s.queue_size,
                 (unsigned long)s.buffer_max, (unsigned long)s.buffer_size);
  Console_Printf("HyperRAM     : %s, copy errors %lu, damaged blocks %lu, "
                 "test errors %lu\r\n",
                 (s.hyperram_faulty != 0U) ? "FAULTY" : "ok",
                 (unsigned long)s.hyperram_copy_errors,
                 (unsigned long)s.hyperram_damaged,
                 (unsigned long)s.hyperram_test_errors);
  Console_Printf("USB          : %s, restarted %lu times\r\n",
                 (s.usb_state == USBD_STATE_CONFIGURED) ? "connected"
                                                        : "not connected",
                 (unsigned long)s.usb_restarts);
  for (uint32_t i = 0U; i < 2U; i++)
  {
    const Health_Channel *c = &s.channel[i];

    if (c->available == 0U)
    {
      continue;
    }
    Console_Printf("CAN %s       : %s, %s, %lu/%lu bit/s, received %lu, sent "
                   "%lu, lost %lu, bus errors %lu, bus-off %lu%s\r\n",
                   names[i], (c->started == 0U) ? "off" :
                       ((c->listen_only != 0U) ? "listening" : "on"),
                   states[(c->state < 5U) ? c->state : 4U],
                   (unsigned long)c->bitrate, (unsigned long)c->data_bitrate,
                   (unsigned long)c->received, (unsigned long)c->sent,
                   (unsigned long)c->lost, (unsigned long)c->bus_errors,
                   (unsigned long)c->bus_offs,
                   (c->stuck != 0U) ? ", LINE ALWAYS DOMINANT" : "");
  }
  {
    FaultLog_Entry entry;

    if (FaultLog_Get(0U, &entry))
    {
      Console_Printf("Last error   :\r\n");
      PrintEntry(&entry);
    }
    else
    {
      Console_Printf("Last error   : none\r\n");
    }
  }
}

void Health_PrintStart(void)
{
  PrintVersion();
  PrintReset();
}

void Health_Console(void)
{
  char line[CONSOLE_LINE_SIZE];

  if (!Console_TakeLine(line))
  {
    return;
  }
  Console_Printf("> %s\r\n", line);
  if (strcmp(line, "version") == 0)
  {
    PrintVersion();
  }
  else if (strcmp(line, "status") == 0)
  {
    PrintStatus();
  }
  else if (strcmp(line, "errors") == 0)
  {
    PrintErrors();
  }
  else if (strcmp(line, "reset") == 0)
  {
    /* Only after a stop: else the interrupt has done it (console.c). */
    FaultLog_Restart(RESET_COMMAND_CONSOLE, 0U);
  }
  else
  {
    Console_Printf("Commands: version, status, errors, reset\r\n");
  }
}
