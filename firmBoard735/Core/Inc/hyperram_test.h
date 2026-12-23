#ifndef HYPERRAM_TEST_H
#define HYPERRAM_TEST_H

#include <stdint.h>

void HyperRAM_Test_ID(void);
void HyperRAM_Test_Scope(void);
void HyperRAM_Test_Memory(void);
void HyperRAM_Test_ConfigRegisters(void);
void HyperRAM_Test_BurstStress(void);

/* Both dies, all address bits and the die boundary; a few ms, every boot. */
void HyperRAM_Test_Size(void);
/* Four patterns over all 16 MiB per pass, see BA2_HYPERRAM_FULL_TEST. */
void HyperRAM_Test_Full(uint32_t passes);

#endif /* HYPERRAM_TEST_H */
