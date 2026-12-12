#ifndef QCEL_CONFINE_PLAN_H
#define QCEL_CONFINE_PLAN_H

#include <stdint.h>
#include "manifest.h"

/* Facts about one PCI function, read on the target through the PCI server. */
#define QCEL_PLAN_MAX_IRQ 32
typedef struct {
    struct { uint64_t base, size; } bar[QCEL_MF_MAX_BARS]; /* size 0: BAR absent or not memory */
    int32_t irq[QCEL_PLAN_MAX_IRQ];                        /* system interrupt for MSI index i */
    uint8_t n_irq;
    uint64_t ecam_base;                                    /* PCIe ECAM base of the segment (ACPI MCFG) */
    uint8_t bus, dev, func;                                /* the function's address */
} qcel_pci_facts;

/* One ability grant. Everything not granted is denied; the launcher locks all of it. */
enum {
    QCEL_AB_MEM_PHYS = 1,  /* physical range [start, end] */
    QCEL_AB_INTERRUPT,     /* interrupt numbers [start, end] */
    QCEL_AB_NAMED,         /* an unranged ability by name (derived ones, or a listed extra) */
    QCEL_AB_PRIORITY       /* scheduling priorities [start, end] */
};
#define QCEL_PLAN_MAX_OPS 24
typedef struct {
    uint8_t kind;
    uint64_t start, end;   /* inclusive; unused for QCEL_AB_NAMED */
    char name[QCEL_MF_NAME_LEN];
} qcel_ability_op;
typedef struct {
    qcel_ability_op op[QCEL_PLAN_MAX_OPS];
    unsigned n;
} qcel_plan;

enum {
    QCEL_PLAN_OK = 0,
    QCEL_PLAN_E_ARG = -1,      /* NULL argument */
    QCEL_PLAN_E_BAR = -2,      /* manifest names a BAR the device lacks */
    QCEL_PLAN_E_BARSHAPE = -3, /* BAR not a power of two, misaligned, below a page, or overflowing */
    QCEL_PLAN_E_IRQ = -4,      /* MSI range beyond the vectors the device was given, or a bad vector */
    QCEL_PLAN_E_ABILITY = -5,  /* extra ability not on the allow-list, or repeated */
    QCEL_PLAN_E_FULL = -6,     /* too many operations */
    QCEL_PLAN_E_ECAM = -7      /* ECAM base missing or misaligned, or the address is out of range */
};

/* Builds the least-privilege grant for a driver from its manifest and the device facts.
   On error *out is zeroed. */
int qcel_confine_plan(const qcel_manifest *m, const qcel_pci_facts *f, qcel_plan *out);

/* Renders the secpol fragment for the plan (type, ability grants, attach paths) into buf.
   Deterministic. Returns the length written (excluding the NUL), or -1 if buf is too small
   or an argument is NULL. */
int qcel_secpol_render(const qcel_manifest *m, const qcel_plan *p, char *buf, unsigned cap);

#endif
