#ifndef QCEL_CONFINE_LAUNCH_H
#define QCEL_CONFINE_LAUNCH_H

#include <stdio.h>
#include "../facts.h"

/* Reads the device's BARs and MSI vectors from the PCI server and the ECAM base from ACPI MCFG.
   Attaches as owner, enables irq_first+irq_count MSI vectors (rounded up to a power of two) and reads their system interrupts, then
   DETACHES: the server disables MSI on detach, and a driver that enables the same number of vectors
   afterwards gets the same interrupts (measured). Returns 0, or an errno value after printing why. */
int qcel_resolve_facts(const qcel_manifest *m, qcel_pci_facts *f);

/* Spawns argv[0] held, applies the plan as locked root-domain abilities, resumes it, forwards
   SIGTERM/SIGINT and waits. Returns the child's exit status (128+signal if it was killed), or
   QCEL_LAUNCH_FAILED if the child could not be confined (it is killed first, never resumed). */
#define QCEL_LAUNCH_FAILED 125
int qcel_launch(const qcel_plan *p, const char *secpol_type, char *const argv[]);

#endif
