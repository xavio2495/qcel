#include "../../confine/mcfg.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

/* A table with the given entries (base, segment, first bus, last bus), checksum fixed up. */
static size_t build(uint8_t *t, unsigned n, const uint64_t (*e)[4])
{
    size_t len = 44 + 16u * n, i;
    uint8_t sum = 0;
    unsigned k;
    memset(t, 0, len);
    memcpy(t, "MCFG", 4);
    t[4] = (uint8_t)len;
    for (k = 0; k < n; k++) {
        uint8_t *p = t + 44 + 16u * k;
        for (i = 0; i < 8; i++) p[i] = (uint8_t)(e[k][0] >> (8 * i));
        p[8] = (uint8_t)e[k][1]; p[10] = (uint8_t)e[k][2]; p[11] = (uint8_t)e[k][3];
    }
    for (i = 0; i < len; i++) sum = (uint8_t)(sum + t[i]);
    t[9] = (uint8_t)(0 - sum);
    return len;
}

int main(void)
{
    uint8_t t[256];
    uint64_t base = 7;
    const uint64_t one[1][4] = { { 0xb0000000ull, 0, 0, 255 } };
    const uint64_t two[2][4] = { { 0xe0000000ull, 1, 0, 255 }, { 0xc0100000ull, 0, 1, 7 } };
    size_t len = build(t, 1, one), i;

    CHECK(qcel_mcfg_ecam(t, len, 0, &base) == QCEL_MCFG_OK && base == 0xb0000000ull);
    CHECK(qcel_mcfg_ecam(t, len, 255, &base) == QCEL_MCFG_OK && base == 0xb0000000ull);
    len = build(t, 2, two);
    base = 7;
    CHECK(qcel_mcfg_ecam(t, len, 0, &base) == QCEL_MCFG_E_NONE && base == 7);      /* segment 1 is ignored */
    CHECK(qcel_mcfg_ecam(t, len, 3, &base) == QCEL_MCFG_OK && base == 0xc0000000ull); /* starts at bus 1 */
    len = build(t, 1, one);
    t[50] ^= 1;                                                                    /* bad checksum */
    CHECK(qcel_mcfg_ecam(t, len, 0, &base) == QCEL_MCFG_E_TABLE);
    len = build(t, 1, one);
    CHECK(qcel_mcfg_ecam(t, len - 1, 0, &base) == QCEL_MCFG_E_TABLE);             /* declared length exceeds data */
    memcpy(t, "XCFG", 4);
    CHECK(qcel_mcfg_ecam(t, len, 0, &base) == QCEL_MCFG_E_TABLE);
    CHECK(qcel_mcfg_ecam(NULL, 0, 0, &base) == QCEL_MCFG_E_ARG && qcel_mcfg_ecam(t, len, 0, NULL) == QCEL_MCFG_E_ARG);
    {   /* a window that wraps past 2^64, or a misaligned base, is a corrupt table (found by fuzzing) */
        const uint64_t top[1][4] = { { 0xfffffffffff00000ull, 0, 0, 1 } };   /* buses 0..1 need 2 MiB */
        const uint64_t edge[1][4] = { { 0xfffffffffff00000ull, 0, 0, 0 } };  /* exactly 1 MiB: fits */
        const uint64_t odd[1][4] = { { 0xb0001000ull, 0, 0, 255 } };
        len = build(t, 1, top);
        CHECK(qcel_mcfg_ecam(t, len, 0, &base) == QCEL_MCFG_E_TABLE);
        len = build(t, 1, edge);
        CHECK(qcel_mcfg_ecam(t, len, 0, &base) == QCEL_MCFG_OK && base == 0xfffffffffff00000ull);
        len = build(t, 1, odd);
        CHECK(qcel_mcfg_ecam(t, len, 0, &base) == QCEL_MCFG_E_TABLE);
    }
    {   /* first bus beyond what the base can hold would underflow */
        const uint64_t low[1][4] = { { 0x100000ull, 0, 5, 9 } };
        len = build(t, 1, low);
        CHECK(qcel_mcfg_ecam(t, len, 6, &base) == QCEL_MCFG_E_TABLE);
    }
    /* random bytes never crash; random tables with a fixed checksum stay within limits */
    {
        uint64_t s = 0x9e3779b97f4a7c15ull;
        for (i = 0; i < 100000; i++) {
            size_t n = (size_t)(s % 200), j;
            uint8_t sum = 0;
            s ^= s << 13; s ^= s >> 7; s ^= s << 17;
            for (j = 0; j < n; j++) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; t[j] = (uint8_t)s; }
            if (n >= 44 && (i & 1)) {
                memcpy(t, "MCFG", 4);
                t[4] = (uint8_t)n; t[5] = t[6] = t[7] = 0; t[9] = 0;
                for (j = 0; j < n; j++) sum = (uint8_t)(sum + t[j]);
                t[9] = (uint8_t)(0 - sum);
            }
            (void)qcel_mcfg_ecam(t, n, (uint8_t)s, &base);
        }
    }
    printf("mcfg: ok\n");
    return 0;
}
