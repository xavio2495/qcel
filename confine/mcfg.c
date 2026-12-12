#include "mcfg.h"
#include <string.h>

#define HDR 36u         /* ACPI description header */
#define FIRST 44u       /* header + 8 reserved bytes */
#define ENTRY 16u

static uint32_t rd32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }

int qcel_mcfg_ecam(const uint8_t *tbl, size_t len, uint8_t bus, uint64_t *base)
{
    uint32_t tlen;
    uint8_t sum = 0;
    size_t i;

    if (!tbl || !base) return QCEL_MCFG_E_ARG;
    if (len < FIRST || memcmp(tbl, "MCFG", 4) != 0) return QCEL_MCFG_E_TABLE;
    tlen = rd32(tbl + 4);
    if (tlen < FIRST || tlen > len) return QCEL_MCFG_E_TABLE;
    for (i = 0; i < tlen; i++) sum = (uint8_t)(sum + tbl[i]);
    if (sum != 0) return QCEL_MCFG_E_TABLE;
    for (i = FIRST; i + ENTRY <= tlen; i += ENTRY) {
        uint64_t b = rd64(tbl + i);
        unsigned seg = tbl[i + 8] | (unsigned)tbl[i + 9] << 8, first = tbl[i + 10], last = tbl[i + 11];
        if (seg != 0 || bus < first || bus > last) continue;
        /* The entry's window covers buses first..last at 1 MiB each; it must be 1 MiB aligned, start at or
           above bus first's offset, and end below 2^64 (a table that wraps is corrupt, not usable). */
        if (b % (1u << 20) || b < ((uint64_t)first << 20) ||
            b > UINT64_MAX - (((uint64_t)(last - first) + 1) << 20) + 1)
            return QCEL_MCFG_E_TABLE;
        *base = b - ((uint64_t)first << 20);
        return QCEL_MCFG_OK;
    }
    return QCEL_MCFG_E_NONE;
}
