#!/usr/bin/env bash
# O3 step 1: the QCEL ECAM hardware module under pci-server on QEMU virt: does it load, and does the server enumerate edu?
#   heavy <who> o3-pci1 -- image/o3/pci1.sh
here=$(cd "$(dirname "$0")" && pwd)
exec "$here/run.sh" \
 "export PCI_SLOG_MODULE=/proc/boot/pci_slog2.so PCI_BASE_VERBOSITY=5 PCI_HW_MODULE=/proc/boot/pci_hw-qcel_ecam.so PCI_CAP_MODULE_DIR=/proc/boot PCI_HW_CONFIG_FILE=/proc/boot/virt.cfg PCI_SERVER_BUSCFG_MODULE=/proc/boot/pci_server-buscfg-generic.so.3.0 QCEL_PCI_MEM=0x10000000:0x2eff0000 QCEL_PCI_IO=0x3eff0000:0x10000; pci-server -c -v 2>&1; echo rc=\$?" \
 "slog2info" \
 "pci-tool -v"
