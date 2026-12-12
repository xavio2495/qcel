#ifndef QCEL_CONFINE_FACTS_H
#define QCEL_CONFINE_FACTS_H

#include <stddef.h>
#include "plan.h"

/* A facts file describes one PCI function for the host-side secpol generator. Lines:
     bar <index> <base> <size>     memory BAR, numbers decimal or 0x hex
     irq <index> <number>          system interrupt of MSI vector <index>
     ecam <base>                   PCIe ECAM base of the segment (from ACPI MCFG)
     function <bus> <dev> <func>   the function's address
   Blank lines and '#' comments are allowed; anything else is an error. Indexes and the single-use
   directives (ecam, function) may not repeat. A file without ecam leaves the base 0, which the planner
   refuses. */
#define QCEL_FACTS_MAX_FILE 4096u
#define QCEL_FACTS_MAX_LINE 128u

enum {
    QCEL_FACTS_OK = 0,
    QCEL_FACTS_E_ARG = -1,
    QCEL_FACTS_E_TOOBIG = -2,
    QCEL_FACTS_E_LINE = -3,   /* line too long */
    QCEL_FACTS_E_CHAR = -4,   /* NUL, control or non-ASCII byte */
    QCEL_FACTS_E_SYNTAX = -5,
    QCEL_FACTS_E_KEY = -6,    /* unknown directive */
    QCEL_FACTS_E_DUP = -7,    /* index repeated */
    QCEL_FACTS_E_VALUE = -8   /* index out of range, bad number, or overflow */
};

/* Parses len bytes. On error *out is zeroed and *err_line (if non-NULL) is the 1-based line.
   Unlisted vectors read as -1, which the planner refuses if the manifest needs them. */
int qcel_facts_parse(const char *buf, size_t len, qcel_pci_facts *out, unsigned *err_line);

#endif
