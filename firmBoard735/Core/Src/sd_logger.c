#include "sd_logger.h"

#include "main.h"

#if BA2_HYPERRAM_BUFFERS

#include "can_buffers.h"
#include "can_sniffer.h"
#include "console.h"
#include "fatfs.h"
#include "gs_usb_app.h"

#include <stdio.h>
#include <string.h>

#define NO_PC_AFTER_MS      5000U
#define CARD_RETRY_MS       2000U
#define SYNC_MS             1000U
/* Below 8 KiB in this time the rest is written as it is. */
#define PARTIAL_MS          1000U
#define MAX_FILE_BYTES      (1024UL * 1024UL * 1024UL)

extern SD_HandleTypeDef hsd1;

static SD_LoggerState state;
static bool standalone;
static bool card_open;
static uint32_t file_number;
static uint32_t file_bytes;
static uint64_t written_bytes;
static uint32_t max_write_ms;
static uint32_t last_try;
static uint32_t last_sync;
static uint32_t last_write;
static uint32_t last_pc;
static FIL log_file;

static bool Card_Open(void)
{
  if (card_open)
  {
    return true;
  }

  /* Same settings as the generated MX_SDMMC1_SD_Init(), but a missing card
   * is not an error here. */
  hsd1.Instance = SDMMC1;
  if (hsd1.State != HAL_SD_STATE_RESET)
  {
    (void)HAL_SD_DeInit(&hsd1);
  }
  hsd1.Init.ClockEdge = SDMMC_CLOCK_EDGE_RISING;
  hsd1.Init.ClockPowerSave = SDMMC_CLOCK_POWER_SAVE_DISABLE;
  hsd1.Init.BusWide = SDMMC_BUS_WIDE_4B;
  hsd1.Init.HardwareFlowControl = SDMMC_HARDWARE_FLOW_CONTROL_ENABLE;
  hsd1.Init.ClockDiv = 2;
  if (HAL_SD_Init(&hsd1) != HAL_OK)
  {
    return false;
  }

  if (f_mount(&SDFatFS, (TCHAR const *)SDPath, 1) != FR_OK)
  {
    Console_Printf("SDLOG card found, but no FAT32 file system on it\r\n");
    return false;
  }
  card_open = true;
  Console_Printf("SDLOG card ready\r\n");
  return true;
}

static bool File_Open(void)
{
  char name[16];
  CAN_EventRecord header;
  FRESULT result;
  UINT written = 0U;

  do
  {
    file_number++;
    (void)snprintf(name, sizeof(name), "LOG%05lu.BA2",
                   (unsigned long)file_number);
    result = f_open(&log_file, name, FA_CREATE_NEW | FA_WRITE);
  } while ((result == FR_EXIST) && (file_number < 99999U));

  if (result != FR_OK)
  {
    Console_Printf("SDLOG cannot create %s, error %d\r\n", name, (int)result);
    return false;
  }

  CAN_Sniffer_FillEvent(&header, CAN_EVENT_FILE, 0U);
  header.nominal_bitrate = standalone ? BA2_CAN_NOMINAL_BITRATE : 0U;
  header.data_bitrate = standalone ? BA2_CAN_DATA_BITRATE : 0U;
  result = f_write(&log_file, &header, sizeof(header), &written);
  if ((result != FR_OK) || (written != sizeof(header)))
  {
    (void)f_close(&log_file);
    return false;
  }
  file_bytes = sizeof(header);
  Console_Printf("SDLOG writing %s\r\n", name);
  return true;
}

static void Fail(const char *what, int error)
{
  Console_Printf("SDLOG stopped: %s, error %d\r\n", what, error);
  (void)f_close(&log_file);
  (void)f_mount(NULL, (TCHAR const *)SDPath, 0);
  card_open = false;
  CAN_Buffers_SdStop();
  if (standalone)
  {
    CAN_Sniffer_StopAll();
    standalone = false;
  }
  state = SD_LOGGER_ERROR;
  last_try = HAL_GetTick();
}

static bool WriteChunk(const uint8_t *chunk, uint32_t bytes)
{
  UINT written = 0U;
  uint32_t start = HAL_GetTick();
  FRESULT result = f_write(&log_file, chunk, bytes, &written);
  uint32_t ms = HAL_GetTick() - start;

  CAN_Buffers_SdReleaseChunk();
  if (ms > max_write_ms)
  {
    max_write_ms = ms;
  }
  if ((result != FR_OK) || (written != bytes))
  {
    Fail("write", (int)result);
    return false;
  }
  written_bytes += bytes;
  file_bytes += bytes;
  last_write = HAL_GetTick();
  return true;
}

static void Finish(void)
{
  uint32_t start = HAL_GetTick();
  uint32_t bytes;
  const uint8_t *chunk;

  /* Write what is still in HyperRAM, for 5 s at most. */
  while (!CAN_Buffers_SdEmpty() && ((HAL_GetTick() - start) < 5000U))
  {
    CAN_Buffers_PollAll();
    chunk = CAN_Buffers_SdTakeChunk(&bytes, true);
    if ((chunk != NULL) && !WriteChunk(chunk, bytes))
    {
      return;
    }
  }
  CAN_Buffers_SdStop();
  (void)f_close(&log_file);
  Console_Printf("SDLOG file closed, %lu bytes\r\n", (unsigned long)file_bytes);
  standalone = false;
  state = SD_LOGGER_READY;
}

static bool PcPresent(uint32_t now)
{
  if (GS_USB_App_IsConfigured())
  {
    last_pc = now;
    return true;
  }
  return (now - last_pc) < NO_PC_AFTER_MS;
}

static bool Wanted(uint32_t now)
{
#if BA2_SD_LOG_WITH_USB
  if (GS_USB_App_IsConfigured())
  {
    last_pc = now;
    return CAN_Sniffer_IsChannelStarted(CAN_SNIFFER_CHANNEL_1) ||
           CAN_Sniffer_IsChannelStarted(CAN_SNIFFER_CHANNEL_2);
  }
#endif
  return !PcPresent(now);
}

static void Start(uint32_t now)
{
  bool with_pc = GS_USB_App_IsConfigured();

  standalone = !with_pc;
  /* The reader starts first, so frames that arrive while the file is being
   * created are kept. */
  CAN_Buffers_SdStart();
  if (!File_Open())
  {
    Fail("open", 0);
    return;
  }
  state = SD_LOGGER_LOGGING;
  last_sync = now;
  last_write = now;
  if (standalone && !CAN_Sniffer_StartDefault())
  {
    Fail("CAN start", 0);
  }
}

void SD_Logger_Init(void)
{
  state = SD_LOGGER_IDLE;
  last_pc = HAL_GetTick();
  last_try = last_pc;
#if BA2_SD_LOG_WITH_USB
  state = Card_Open() ? SD_LOGGER_READY : SD_LOGGER_NO_CARD;
  Console_Printf("SDLOG with USB, card %s\r\n",
                 card_open ? "ready" : "not found");
#endif
}

void SD_Logger_Task(void)
{
  uint32_t now = HAL_GetTick();
  bool wanted = Wanted(now);
  const uint8_t *chunk;
  uint32_t bytes = 0U;
  FRESULT result;

  if (state != SD_LOGGER_LOGGING)
  {
    if (!wanted)
    {
      return;
    }
    if (!card_open)
    {
      /* Looking for a card takes time that a running channel needs. */
      if (GS_USB_App_IsConfigured() || ((now - last_try) < CARD_RETRY_MS))
      {
        return;
      }
      last_try = now;
      if (!Card_Open())
      {
        state = SD_LOGGER_NO_CARD;
        return;
      }
    }
    Start(HAL_GetTick());
    return;
  }

  if (!wanted || (standalone && GS_USB_App_IsConfigured()))
  {
    /* GS_USB_App_Task() has stopped the channels when a PC appeared. */
    Finish();
    return;
  }

  chunk = CAN_Buffers_SdTakeChunk(&bytes, (now - last_write) >= PARTIAL_MS);
  if (chunk != NULL)
  {
    if (!WriteChunk(chunk, bytes))
    {
      return;
    }
  }

  now = HAL_GetTick();
  if ((now - last_sync) >= SYNC_MS)
  {
    /* Keeps the file usable when the power goes off. */
    result = f_sync(&log_file);
    last_sync = HAL_GetTick();
    if ((last_sync - now) > max_write_ms)
    {
      max_write_ms = last_sync - now;
    }
    if (result != FR_OK)
    {
      Fail("sync", (int)result);
      return;
    }
  }

  if (file_bytes >= MAX_FILE_BYTES)
  {
    (void)f_close(&log_file);
    if (!File_Open())
    {
      Fail("next file", 0);
    }
  }
}

SD_LoggerState SD_Logger_GetState(void)
{
  return state;
}

const char *SD_Logger_StateName(void)
{
  static const char *const names[] =
  {
    "idle", "nocard", "ready", "logging", "error"
  };

  return names[state];
}

uint32_t SD_Logger_GetWrittenKiB(void)
{
  return (uint32_t)(written_bytes >> 10);
}

uint32_t SD_Logger_GetAndResetMaxWriteMs(void)
{
  uint32_t value = max_write_ms;

  max_write_ms = 0U;
  return value;
}

#endif /* BA2_HYPERRAM_BUFFERS */
