#ifndef QCEL_CONFINE_LAUNCH_H
#define QCEL_CONFINE_LAUNCH_H

#include <stdio.h>
#include <pci/pci.h>
#include "../facts.h"

/* Reads the device's BARs and MSI vectors from the PCI server and prepares the device: attaches as
   a multiple owner, enables irq_first+irq_count MSI vectors, turns on memory space and bus
   mastering (and turns INTx off when MSI is used). The attachment is KEPT in *keep for the driver's
   lifetime, because the server disables MSI when the last owner detaches. A driver confined to its
   BARs cannot use most of libpci (pci_device_find_capid and pci_device_read_ba crash once mem_phys
   is limited), so it works from the facts the launcher exports instead.
   Returns 0, or an errno value after printing why; pass *keep to pci_device_detach when done. */
int qcel_resolve_facts(const qcel_manifest *m, qcel_pci_facts *f, pci_devhdl_t *keep);

/* Spawns argv[0] held, applies the plan as locked root-domain abilities, resumes it, forwards
   SIGTERM/SIGINT and waits. Returns the child's exit status (128+signal if it was killed), or
   QCEL_LAUNCH_FAILED if the child could not be confined (it is killed first, never resumed). */
#define QCEL_LAUNCH_FAILED 125
int qcel_launch(const qcel_plan *p, char *const argv[]);

#endif
