#include "hyperram_dma.h"

#include "console.h"
#include "health.h"
#include "main.h"

#define DMA_TIMEOUT_MS      20U

#define DIE_BYTES           0x00800000U
#define DIES                (BA2_HYPERRAM_SIZE_BYTES / DIE_BYTES)
#define CR0_ADDRESS         0x00001000U  /* byte address in each die */

#define TEST_CHUNK_BYTES    4096U
#define TEST_CHUNKS         256U

extern OSPI_HandleTypeDef hospi1;

static MDMA_HandleTypeDef hmdma_hyperram;
static volatile bool busy;
static volatile bool last_ok;
static volatile uint32_t errors;
static uint32_t start_tick;

static uint32_t test_buffer[TEST_CHUNK_BYTES / 4U]
    __attribute__((section(".dtcm_scratch"), aligned(32)));

/* The generated stm32h7xx_it.c does not enable these two interrupts. */
void MDMA_IRQHandler(void)
{
  HAL_MDMA_IRQHandler(&hmdma_hyperram);
}

void OCTOSPI1_IRQHandler(void)
{
  HAL_OSPI_IRQHandler(&hospi1);
}

void HAL_OSPI_TxCpltCallback(OSPI_HandleTypeDef *hospi)
{
  UNUSED(hospi);
  last_ok = true;
  busy = false;
}

void HAL_OSPI_RxCpltCallback(OSPI_HandleTypeDef *hospi)
{
  UNUSED(hospi);
  last_ok = true;
  busy = false;
}

void HAL_OSPI_ErrorCallback(OSPI_HandleTypeDef *hospi)
{
  UNUSED(hospi);
  errors++;
  last_ok = false;
  busy = false;
}

static HAL_StatusTypeDef HyperRAM_Cr0(uint32_t die, uint16_t *value, bool write)
{
  OSPI_HyperbusCmdTypeDef cmd = {0};
  HAL_StatusTypeDef status;

  cmd.AddressSpace = HAL_OSPI_REGISTER_ADDRESS_SPACE;
  cmd.AddressSize = HAL_OSPI_ADDRESS_32_BITS;
  cmd.Address = (die * DIE_BYTES) + CR0_ADDRESS;
  cmd.DQSMode = HAL_OSPI_DQS_ENABLE;
  cmd.NbData = sizeof(*value);

  if (write)
  {
    /* Register writes have no latency, unlike memory writes. */
    SET_BIT(hospi1.Instance->HLCR, OCTOSPI_HLCR_WZL);
  }
  status = HAL_OSPI_HyperbusCmd(&hospi1, &cmd, DMA_TIMEOUT_MS);
  if (status == HAL_OK)
  {
    status = write ? HAL_OSPI_Transmit(&hospi1, (uint8_t *)value, DMA_TIMEOUT_MS)
                   : HAL_OSPI_Receive(&hospi1, (uint8_t *)value, DMA_TIMEOUT_MS);
  }
  if (write)
  {
    CLEAR_BIT(hospi1.Instance->HLCR, OCTOSPI_HLCR_WZL);
  }
  return status;
}

void HyperRAM_SetDrive(uint32_t drive)
{
  for (uint32_t die = 0U; die < DIES; die++)
  {
    uint16_t before = 0U;
    uint16_t wanted;
    uint16_t after = 0U;
    bool ok = (HyperRAM_Cr0(die, &before, false) == HAL_OK);

    wanted = (uint16_t)((before & 0x8FFFU) | ((drive & 7U) << 12));
    /* Bit 15 is 0 only in deep power down, so 0 there means a failed read. */
    ok = ok && ((before & 0x8000U) != 0U);
    if (ok && (wanted != before))
    {
      ok = (HyperRAM_Cr0(die, &wanted, true) == HAL_OK);
    }
    ok = ok && (HyperRAM_Cr0(die, &after, false) == HAL_OK) &&
         (after == wanted);
    Console_Printf("HYPERRAM DRIVE: die %lu CR0 0x%04X -> 0x%04X %s\r\n",
                   (unsigned long)die, before, after, ok ? "ok" : "FAIL");
  }
}

void HyperRAM_DMA_Init(void)
{
  __HAL_RCC_MDMA_CLK_ENABLE();

  hmdma_hyperram.Instance = MDMA_Channel0;
  hmdma_hyperram.Init.Request = MDMA_REQUEST_OCTOSPI1_FIFO_TH;
  hmdma_hyperram.Init.TransferTriggerMode = MDMA_BUFFER_TRANSFER;
  hmdma_hyperram.Init.Priority = MDMA_PRIORITY_HIGH;
  hmdma_hyperram.Init.Endianness = MDMA_LITTLE_ENDIANNESS_PRESERVE;
  /* The HAL switches off the increment on the OCTOSPI side per direction. */
  hmdma_hyperram.Init.SourceInc = MDMA_SRC_INC_WORD;
  hmdma_hyperram.Init.DestinationInc = MDMA_DEST_INC_DISABLE;
  hmdma_hyperram.Init.SourceDataSize = MDMA_SRC_DATASIZE_WORD;
  hmdma_hyperram.Init.DestDataSize = MDMA_DEST_DATASIZE_WORD;
  hmdma_hyperram.Init.DataAlignment = MDMA_DATAALIGN_PACKENABLE;
  /* Must match the OCTOSPI1 FifoThreshold (4 bytes). */
  hmdma_hyperram.Init.BufferTransferLength = 4U;
  hmdma_hyperram.Init.SourceBurst = MDMA_SOURCE_BURST_SINGLE;
  hmdma_hyperram.Init.DestBurst = MDMA_DEST_BURST_SINGLE;
  if (HAL_MDMA_Init(&hmdma_hyperram) != HAL_OK)
  {
    Error_Handler();
  }
  __HAL_LINKDMA(&hospi1, hmdma, hmdma_hyperram);

  HAL_NVIC_SetPriority(MDMA_IRQn, 5, 0);
  HAL_NVIC_EnableIRQ(MDMA_IRQn);
  HAL_NVIC_SetPriority(OCTOSPI1_IRQn, 5, 0);
  HAL_NVIC_EnableIRQ(OCTOSPI1_IRQn);
}

static bool HyperRAM_DMA_Start(uint32_t address, uint8_t *data,
                               uint32_t size, bool write)
{
  OSPI_HyperbusCmdTypeDef cmd = {0};
  HAL_StatusTypeDef status;

  if (busy)
  {
    return false;
  }

  cmd.AddressSpace = HAL_OSPI_MEMORY_ADDRESS_SPACE;
  cmd.AddressSize = HAL_OSPI_ADDRESS_32_BITS;
  cmd.Address = address;
  cmd.DQSMode = HAL_OSPI_DQS_ENABLE;
  cmd.NbData = size;

  busy = true;
  last_ok = false;
  start_tick = HAL_GetTick();
  status = HAL_OSPI_HyperbusCmd(&hospi1, &cmd, DMA_TIMEOUT_MS);
  if (status == HAL_OK)
  {
    status = write ? HAL_OSPI_Transmit_DMA(&hospi1, data)
                   : HAL_OSPI_Receive_DMA(&hospi1, data);
  }
  if (status != HAL_OK)
  {
    (void)HAL_OSPI_Abort(&hospi1);
    errors++;
    busy = false;
    return false;
  }
  return true;
}

bool HyperRAM_DMA_Write(uint32_t address, const void *data, uint32_t size)
{
  return HyperRAM_DMA_Start(address, (uint8_t *)(uintptr_t)data, size, true);
}

bool HyperRAM_DMA_Read(uint32_t address, void *data, uint32_t size)
{
  return HyperRAM_DMA_Start(address, data, size, false);
}

bool HyperRAM_DMA_Busy(void)
{
  if (busy && ((HAL_GetTick() - start_tick) > DMA_TIMEOUT_MS))
  {
    (void)HAL_OSPI_Abort(&hospi1);
    errors++;
    last_ok = false;
    busy = false;
  }
  return busy;
}

bool HyperRAM_DMA_LastOk(void)
{
  return last_ok;
}

uint32_t HyperRAM_DMA_GetErrors(void)
{
  return errors;
}

static uint32_t HyperRAM_DMA_TestWord(uint32_t address)
{
  return (address * 0x9E3779B1U) ^ 0xA5C35A3CU;
}

static uint32_t HyperRAM_DMA_KiBPerSecond(uint32_t cycles)
{
  uint64_t bytes = (uint64_t)TEST_CHUNKS * TEST_CHUNK_BYTES;

  return (cycles == 0U) ? 0U :
      (uint32_t)(((bytes * SystemCoreClock) / cycles) >> 10);
}

void HyperRAM_DMA_Test(void)
{
  uint32_t cycles[2] = { 0U, 0U };
  uint32_t bad_words = 0U;
  uint32_t failed = 0U;

  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

  for (uint32_t pass = 0U; pass < 2U; pass++)
  {
    for (uint32_t chunk = 0U; chunk < TEST_CHUNKS; chunk++)
    {
      uint32_t address = chunk * TEST_CHUNK_BYTES;
      uint32_t begin;
      bool started;

      for (uint32_t i = 0U; i < (TEST_CHUNK_BYTES / 4U); i++)
      {
        test_buffer[i] =
            (pass == 0U) ? HyperRAM_DMA_TestWord(address + (i * 4U)) : 0U;
      }

      begin = DWT->CYCCNT;
      started = (pass == 0U)
          ? HyperRAM_DMA_Write(address, test_buffer, TEST_CHUNK_BYTES)
          : HyperRAM_DMA_Read(address, test_buffer, TEST_CHUNK_BYTES);
      while (started && HyperRAM_DMA_Busy()) {}
      cycles[pass] += DWT->CYCCNT - begin;

      if (!started || !last_ok)
      {
        failed++;
        continue;
      }
      if (pass == 1U)
      {
        for (uint32_t i = 0U; i < (TEST_CHUNK_BYTES / 4U); i++)
        {
          if (test_buffer[i] != HyperRAM_DMA_TestWord(address + (i * 4U)))
          {
            bad_words++;
          }
        }
      }
    }
  }

  Console_Printf("HYPERRAM DMA TEST: %s write %lu KiB/s read %lu KiB/s "
                 "bad words=%lu failed copies=%lu\r\n",
                 ((bad_words == 0U) && (failed == 0U)) ? "PASS" : "FAIL",
                 (unsigned long)HyperRAM_DMA_KiBPerSecond(cycles[0]),
                 (unsigned long)HyperRAM_DMA_KiBPerSecond(cycles[1]),
                 (unsigned long)bad_words,
                 (unsigned long)failed);
  if ((bad_words != 0U) || (failed != 0U))
  {
    Health_StartTestFailed(PART_HYPERRAM);
  }
}
