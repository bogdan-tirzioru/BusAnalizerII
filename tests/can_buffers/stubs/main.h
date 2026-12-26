/* Just enough of main.h and the HAL to build can_buffers.c on a PC. */
#ifndef MAIN_H
#define MAIN_H
#include <stdint.h>
#define BA2_HYPERRAM_BUFFERS 1
#define BA2_HYPERRAM_SIZE_BYTES (16U * 1024U * 1024U)
#define BA2_TRIGGER_AT_BOOT 1
#define BA2_PRODUCTION 0
#define __DMB() ((void)0)
uint32_t HAL_GetTick(void);
#endif
