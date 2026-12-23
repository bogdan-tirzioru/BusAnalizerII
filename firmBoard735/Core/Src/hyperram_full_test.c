/*
 * Tests over the full 16 MiB of the S70KL1282 HyperRAM (IC3).
 *
 * The chip is two stacked 64 Mbit dies behind one chip select:
 *   die 0 = 0x000000..0x7FFFFF, die 1 = 0x800000..0xFFFFFF.
 * A burst must not run across the die boundary. OCTOSPI1 is set to
 * DeviceSize 24 (2^24 bytes) and ChipSelectBoundary 23, so the controller
 * itself ends the burst at 0x800000 and starts a new one.
 *
 * All tests overwrite the memory. They use the same polling HAL calls as the
 * capture code, so they also check that path.
 */
#include "hyperram_test.h"
#include "main.h"
#include "console.h"

#include <stdbool.h>
#include <string.h>

extern OSPI_HandleTypeDef hospi1;

#define HYPERRAM_DIE_BYTES        0x00800000U
#define HYPERRAM_DIE_COUNT        (BA2_HYPERRAM_SIZE_BYTES / HYPERRAM_DIE_BYTES)

/* Register byte addresses, relative to the start of each die. */
#define HYPERRAM_REG_ID0          0x00000000U
#define HYPERRAM_REG_ID1          0x00000002U
#define HYPERRAM_REG_CR0          0x00001000U
#define HYPERRAM_REG_CR1          0x00001002U

#define HYPERRAM_ID0_DIE0         0x0C81U  /* bits 15:14 = die number */
#define HYPERRAM_ID1_EXPECTED     0x0001U  /* HyperRAM 2.0 */

#define FULL_CHUNK_BYTES          4096U
#define FULL_CHUNK_WORDS          (FULL_CHUNK_BYTES / 4U)
#define FULL_MAX_DETAILS          8U
#define FULL_HOLD_MS              10000U

#define PROBE_BYTES               16U
#define BOUNDARY_BYTES            512U

#if defined(__GNUC__)
#define DTCM_SCRATCH \
    __attribute__((section(".dtcm_scratch"), aligned(32)))
#else
#define DTCM_SCRATCH
#endif

_Static_assert(HYPERRAM_DIE_COUNT == 2U, "S70KL1282 has two 8 MiB dies");

static uint32_t full_buffer[FULL_CHUNK_WORDS] DTCM_SCRATCH;

typedef enum
{
    PATTERN_ADDRESS = 0,      /* every word holds its own address          */
    PATTERN_ADDRESS_INVERTED, /* same, all bits flipped                    */
    PATTERN_TOGGLE,           /* bytes FF 00: all data lines switch at once */
    PATTERN_RANDOM,           /* pseudo-random, read back after a hold     */
    PATTERN_COUNT
} FullPattern;

static const char *const pattern_names[PATTERN_COUNT] =
{
    "address", "address inverted", "FF/00 toggle", "random + 10 s hold"
};

typedef struct
{
    uint32_t bad_words;
    uint32_t die_bad_words[HYPERRAM_DIE_COUNT];
    uint32_t dq_errors[8];
    uint32_t hal_errors;
    uint32_t details;
} FullErrors;

static HAL_StatusTypeDef Full_Transfer(uint32_t space,
                                       uint32_t address,
                                       void *data,
                                       uint32_t size,
                                       bool write)
{
    OSPI_HyperbusCmdTypeDef cmd = {0};

    cmd.AddressSpace = space;
    cmd.AddressSize  = HAL_OSPI_ADDRESS_32_BITS;
    cmd.Address      = address;
    cmd.DQSMode      = HAL_OSPI_DQS_ENABLE;
    cmd.NbData       = size;

    if (HAL_OSPI_HyperbusCmd(&hospi1, &cmd,
                             HAL_OSPI_TIMEOUT_DEFAULT_VALUE) != HAL_OK)
    {
        return HAL_ERROR;
    }

    return write
        ? HAL_OSPI_Transmit(&hospi1, data, HAL_OSPI_TIMEOUT_DEFAULT_VALUE)
        : HAL_OSPI_Receive(&hospi1, data, HAL_OSPI_TIMEOUT_DEFAULT_VALUE);
}

static HAL_StatusTypeDef Full_Write(uint32_t address, void *data, uint32_t size)
{
    return Full_Transfer(HAL_OSPI_MEMORY_ADDRESS_SPACE, address, data, size, true);
}

static HAL_StatusTypeDef Full_Read(uint32_t address, void *data, uint32_t size)
{
    return Full_Transfer(HAL_OSPI_MEMORY_ADDRESS_SPACE, address, data, size, false);
}

/* The register's low byte arrives first (CR0 0x8F2F is received as 2F 8F). */
static bool Full_ReadRegister(uint32_t address, uint16_t *value)
{
    uint8_t raw[2] = {0U, 0U};

    if (Full_Transfer(HAL_OSPI_REGISTER_ADDRESS_SPACE, address,
                      raw, sizeof(raw), false) != HAL_OK)
    {
        return false;
    }

    *value = (uint16_t)(raw[0] | ((uint16_t)raw[1] << 8));
    return true;
}

static bool Full_CheckDies(void)
{
    uint16_t cr0_first = 0U;
    uint16_t cr1_first = 0U;
    bool ok = true;

    for (uint32_t die = 0U; die < HYPERRAM_DIE_COUNT; die++)
    {
        uint32_t base = die * HYPERRAM_DIE_BYTES;
        uint16_t id0 = 0U, id1 = 0U, cr0 = 0U, cr1 = 0U;

        bool read_ok = Full_ReadRegister(base + HYPERRAM_REG_ID0, &id0);
        read_ok = Full_ReadRegister(base + HYPERRAM_REG_ID1, &id1) && read_ok;
        read_ok = Full_ReadRegister(base + HYPERRAM_REG_CR0, &cr0) && read_ok;
        read_ok = Full_ReadRegister(base + HYPERRAM_REG_CR1, &cr1) && read_ok;

        if (die == 0U)
        {
            cr0_first = cr0;
            cr1_first = cr1;
        }

        /* Both dies must run with the same latency settings. */
        bool die_ok = read_ok &&
                      (id0 == (HYPERRAM_ID0_DIE0 | (die << 14))) &&
                      (id1 == HYPERRAM_ID1_EXPECTED) &&
                      (cr0 == cr0_first) && (cr1 == cr1_first);

        Console_Printf("Die %lu: ID0=0x%04X ID1=0x%04X CR0=0x%04X CR1=0x%04X %s\r\n",
                       (unsigned long)die, id0, id1, cr0, cr1,
                       die_ok ? "ok" : "WRONG");
        ok = ok && die_ok;
    }

    return ok;
}

/*
 * Write a different value at address 0 and at every power of two, then read
 * them all back. A stuck, open or shorted address bit makes two of these
 * locations overwrite each other.
 */
static bool Full_CheckAddressBits(void)
{
    uint8_t data[PROBE_BYTES];
    uint8_t expected[PROBE_BYTES];
    uint32_t errors = 0U;

    for (uint32_t pass = 0U; pass < 2U; pass++)
    {
        uint32_t index = 0U;

        for (uint32_t address = 0U;
             address < BA2_HYPERRAM_SIZE_BYTES;
             address = (address == 0U) ? PROBE_BYTES : (address << 1))
        {
            for (uint32_t i = 0U; i < PROBE_BYTES; i++)
            {
                expected[i] = (uint8_t)((index * 37U) + (i * 11U) + 0x5AU);
            }

            if (pass == 0U)
            {
                if (Full_Write(address, expected, PROBE_BYTES) != HAL_OK)
                {
                    errors++;
                }
            }
            else
            {
                memset(data, 0, sizeof(data));
                if ((Full_Read(address, data, PROBE_BYTES) != HAL_OK) ||
                    (memcmp(data, expected, PROBE_BYTES) != 0))
                {
                    Console_Printf("Address check wrong at 0x%06lX\r\n",
                                   (unsigned long)address);
                    errors++;
                }
            }
            index++;
        }
    }

    return errors == 0U;
}

/*
 * One 512-byte transfer across the die boundary. It is written in one piece
 * and read back per die, then written per die and read back in one piece.
 */
static bool Full_CheckDieBoundary(void)
{
    static uint8_t tx[BOUNDARY_BYTES] DTCM_SCRATCH;
    static uint8_t rx[BOUNDARY_BYTES] DTCM_SCRATCH;
    const uint32_t half = BOUNDARY_BYTES / 2U;
    const uint32_t start = HYPERRAM_DIE_BYTES - half;
    bool ok = true;

    for (uint32_t direction = 0U; direction < 2U; direction++)
    {
        HAL_StatusTypeDef status;

        for (uint32_t i = 0U; i < BOUNDARY_BYTES; i++)
        {
            tx[i] = (uint8_t)((i * 7U) ^ (i >> 8) ^ (direction ? 0xC3U : 0x3CU));
        }
        memset(rx, 0, sizeof(rx));

        if (direction == 0U)
        {
            status = Full_Write(start, tx, BOUNDARY_BYTES);
            if (status == HAL_OK) { status = Full_Read(start, rx, half); }
            if (status == HAL_OK) { status = Full_Read(start + half, &rx[half], half); }
        }
        else
        {
            status = Full_Write(start, tx, half);
            if (status == HAL_OK) { status = Full_Write(start + half, &tx[half], half); }
            if (status == HAL_OK) { status = Full_Read(start, rx, BOUNDARY_BYTES); }
        }

        if ((status != HAL_OK) || (memcmp(tx, rx, BOUNDARY_BYTES) != 0))
        {
            Console_Printf("Die boundary %s wrong, status=%d\r\n",
                           (direction == 0U) ? "write" : "read", (int)status);
            ok = false;
        }
    }

    return ok;
}

void HyperRAM_Test_Size(void)
{
    Console_Printf("\r\n--- HYPERRAM SIZE TEST (%lu MiB) ---\r\n",
                   (unsigned long)(BA2_HYPERRAM_SIZE_BYTES >> 20));

    bool ok = Full_CheckDies();
    ok = Full_CheckAddressBits() && ok;
    ok = Full_CheckDieBoundary() && ok;

    Console_Printf("HYPERRAM SIZE TEST: %s\r\n", ok ? "PASS" : "FAIL");
}

static uint32_t Full_PatternWord(FullPattern pattern,
                                 uint32_t address,
                                 uint32_t seed)
{
    switch (pattern)
    {
    case PATTERN_ADDRESS:
        return address;
    case PATTERN_ADDRESS_INVERTED:
        return ~address;
    case PATTERN_TOGGLE:
        return 0x00FF00FFU;
    default:
    {
        /* Mixes all address bits, so no two regions hold the same data. */
        uint32_t x = address + seed;
        x ^= x >> 16;
        x *= 0x7FEB352DU;
        x ^= x >> 15;
        x *= 0x846CA68BU;
        x ^= x >> 16;
        return x;
    }
    }
}

static void Full_CountError(FullErrors *errors,
                            uint32_t address,
                            uint32_t expected,
                            uint32_t actual)
{
    uint32_t diff = expected ^ actual;

    errors->bad_words++;
    errors->die_bad_words[address / HYPERRAM_DIE_BYTES]++;

    /* Every byte uses DQ7..DQ0, so bit n of any byte is line DQn. */
    for (uint32_t bit = 0U; bit < 32U; bit++)
    {
        if ((diff & (1UL << bit)) != 0U)
        {
            errors->dq_errors[bit & 7U]++;
        }
    }

    if (errors->details < FULL_MAX_DETAILS)
    {
        errors->details++;
        Console_Printf("Mismatch at 0x%06lX: wrote %08lX read %08lX\r\n",
                       (unsigned long)address,
                       (unsigned long)expected,
                       (unsigned long)actual);
    }
}

static uint32_t Full_KiBPerSecond(uint32_t ms)
{
    return (ms == 0U) ? 0U
                      : (((BA2_HYPERRAM_SIZE_BYTES >> 10) * 1000U) / ms);
}

/* Fill all 16 MiB first, then read all of it: an aliased die shows up. */
static void Full_RunPattern(FullPattern pattern, uint32_t seed, FullErrors *errors)
{
    uint32_t bad_before = errors->bad_words;
    uint32_t write_ms = 0U;
    uint32_t read_ms = 0U;
    uint32_t start = HAL_GetTick();

    for (uint32_t address = 0U; address < BA2_HYPERRAM_SIZE_BYTES;
         address += FULL_CHUNK_BYTES)
    {
        for (uint32_t i = 0U; i < FULL_CHUNK_WORDS; i++)
        {
            full_buffer[i] = Full_PatternWord(pattern, address + (i * 4U), seed);
        }
        if (Full_Write(address, full_buffer, FULL_CHUNK_BYTES) != HAL_OK)
        {
            errors->hal_errors++;
        }
    }
    write_ms = HAL_GetTick() - start;

    if (pattern == PATTERN_RANDOM)
    {
        HAL_Delay(FULL_HOLD_MS); /* nothing but self-refresh keeps the data */
    }

    start = HAL_GetTick();
    for (uint32_t address = 0U; address < BA2_HYPERRAM_SIZE_BYTES;
         address += FULL_CHUNK_BYTES)
    {
        if (Full_Read(address, full_buffer, FULL_CHUNK_BYTES) != HAL_OK)
        {
            errors->hal_errors++;
            continue;
        }
        for (uint32_t i = 0U; i < FULL_CHUNK_WORDS; i++)
        {
            uint32_t expected =
                Full_PatternWord(pattern, address + (i * 4U), seed);

            if (full_buffer[i] != expected)
            {
                Full_CountError(errors, address + (i * 4U),
                                expected, full_buffer[i]);
            }
        }
    }
    read_ms = HAL_GetTick() - start;

    /* The rates include making and comparing the pattern. */
    Console_Printf("Pattern %-18s: bad words=%lu write %lu ms (%lu KiB/s) "
                   "read %lu ms (%lu KiB/s)\r\n",
                   pattern_names[pattern],
                   (unsigned long)(errors->bad_words - bad_before),
                   (unsigned long)write_ms,
                   (unsigned long)Full_KiBPerSecond(write_ms),
                   (unsigned long)read_ms,
                   (unsigned long)Full_KiBPerSecond(read_ms));
}

void HyperRAM_Test_Full(uint32_t passes)
{
    FullErrors errors = {0};

    Console_Printf("\r\n--- HYPERRAM FULL TEST: %lu bytes, %lu pass(es) ---\r\n",
                   (unsigned long)BA2_HYPERRAM_SIZE_BYTES,
                   (unsigned long)passes);

    for (uint32_t pass = 0U; pass < passes; pass++)
    {
        for (uint32_t p = 0U; p < (uint32_t)PATTERN_COUNT; p++)
        {
            Full_RunPattern((FullPattern)p, pass * 0x9E3779B9U, &errors);
        }
        Console_Printf("Full test pass %lu/%lu done, bad words=%lu\r\n",
                       (unsigned long)(pass + 1U),
                       (unsigned long)passes,
                       (unsigned long)errors.bad_words);
    }

    Console_Printf("Full test bad words : %lu (die 0: %lu, die 1: %lu)\r\n",
                   (unsigned long)errors.bad_words,
                   (unsigned long)errors.die_bad_words[0],
                   (unsigned long)errors.die_bad_words[1]);
    Console_Printf("Full test bit errors DQ0..7: %lu %lu %lu %lu %lu %lu %lu %lu\r\n",
                   (unsigned long)errors.dq_errors[0],
                   (unsigned long)errors.dq_errors[1],
                   (unsigned long)errors.dq_errors[2],
                   (unsigned long)errors.dq_errors[3],
                   (unsigned long)errors.dq_errors[4],
                   (unsigned long)errors.dq_errors[5],
                   (unsigned long)errors.dq_errors[6],
                   (unsigned long)errors.dq_errors[7]);
    Console_Printf("Full test HAL errors: %lu\r\n",
                   (unsigned long)errors.hal_errors);
    Console_Printf("HYPERRAM FULL TEST: %s\r\n",
                   ((passes > 0U) && (errors.bad_words == 0U) &&
                    (errors.hal_errors == 0U)) ? "PASS" : "FAIL");
}
