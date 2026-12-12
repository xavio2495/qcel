#ifndef QCEL_CONFINE_MCFG_H
#define QCEL_CONFINE_MCFG_H

#include <stddef.h>
#include <stdint.h>

/* Finds the PCIe ECAM base for a bus in a copy of the ACPI MCFG table (segment 0 only). The result is
   normalised so that base + (bus << 20) is the bus's config window, as the planner expects.
   Returns QCEL_MCFG_OK, or an error; *base is untouched on error. */
enum {
    QCEL_MCFG_OK = 0,
    QCEL_MCFG_E_ARG = -1,
    QCEL_MCFG_E_TABLE = -2,   /* not an MCFG table, bad length or bad checksum */
    QCEL_MCFG_E_NONE = -3     /* no segment-0 entry covers the bus */
};
int qcel_mcfg_ecam(const uint8_t *tbl, size_t len, uint8_t bus, uint64_t *base);

#endif
