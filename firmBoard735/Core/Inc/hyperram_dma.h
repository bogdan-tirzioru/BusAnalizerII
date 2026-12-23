#ifndef HYPERRAM_DMA_H
#define HYPERRAM_DMA_H

#include <stdbool.h>
#include <stdint.h>

/*
 * HyperRAM copies by MDMA, one at a time. Address, size and data must be
 * multiples of 4, size at most 65536. The data may be in AXI SRAM or DTCM.
 * Main loop only; the data must stay untouched until HyperRAM_DMA_Busy() is
 * false.
 */
/* Sets the output drivers of the HyperRAM chip (CR0 bits 14:12, both dies).
 * The chip keeps them until its power goes off. */
void HyperRAM_SetDrive(uint32_t drive);

void HyperRAM_DMA_Init(void);
bool HyperRAM_DMA_Write(uint32_t address, const void *data, uint32_t size);
bool HyperRAM_DMA_Read(uint32_t address, void *data, uint32_t size);

/* A copy that hangs for 20 ms is aborted and counted as an error. */
bool HyperRAM_DMA_Busy(void);
/* Result of the last finished copy. */
bool HyperRAM_DMA_LastOk(void);
uint32_t HyperRAM_DMA_GetErrors(void);

/* Writes and checks 1 MiB, prints the speed. Overwrites the memory. */
void HyperRAM_DMA_Test(void);

#endif
