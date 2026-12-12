#include "../../confine/mcfg.h"

/* First byte is the bus; the rest is an ACPI table copy. An accepted result must be consistent. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    uint64_t base = 1;
    if (size < 1) return 0;
    if (qcel_mcfg_ecam(data + 1, size - 1, data[0], &base) == QCEL_MCFG_OK && base + ((uint64_t)data[0] << 20) < base)
        __builtin_trap();   /* the planner adds bus << 20 to this base; it must not wrap */
    return 0;
}
