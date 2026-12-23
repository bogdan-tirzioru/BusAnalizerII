#ifndef SD_LOGGER_H
#define SD_LOGGER_H

/*
 * CAN log on the microSD card, for use without a PC.
 *
 * When no USB host has set up the board 5 s after power-up and a FAT32 card
 * is in the slot, BA2 starts both CAN channels itself (listen-only, bit rates
 * BA2_CAN_*_BITRATE) and writes LOG00001.BA2, LOG00002.BA2, ... A PC that is
 * connected later takes over and the file is closed.
 * With BA2_SD_LOG_WITH_USB it writes while the PC uses the channels as well.
 *
 * A file is a list of 72-byte records (can_buffers.h);
 * tools/ba2_capture.py convert turns it into a candump log.
 */

#include <stdbool.h>
#include <stdint.h>

typedef enum
{
  SD_LOGGER_IDLE = 0,
  SD_LOGGER_NO_CARD = 1,
  SD_LOGGER_READY = 2,
  SD_LOGGER_LOGGING = 3,
  SD_LOGGER_ERROR = 4
} SD_LoggerState;

void SD_Logger_Init(void);
void SD_Logger_Task(void);
SD_LoggerState SD_Logger_GetState(void);
const char *SD_Logger_StateName(void);
uint32_t SD_Logger_GetWrittenKiB(void);
uint32_t SD_Logger_GetAndResetMaxWriteMs(void);

#endif
