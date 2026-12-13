#!/usr/bin/env bash
# Builds the O3 guest: QNX 8.0 aarch64 for QEMU virt (startup-qemu-virt) with the SMMU manager and its Arm SMMUv3
# backend in the IFS. The SDP has no aarch64 virtio block driver, so everything the probe needs lives in the IFS.
# Output goes to $QNX_VM_DIR_ARM (default $QCEL_VM_ROOT/qcel-o3), never into the tracked tree.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. ~/projects/qnx/env.sh >/dev/null
vm=${QNX_VM_DIR_ARM:-$QCEL_VM_ROOT/qcel-o3}
rm -rf "$vm"; mkdir -p "$vm"
# A first run initialises the directory and writes its default (placeholder) snippets; ours must replace them after.
(cd "$vm" && mkqnximage --type=qemu --arch=aarch64le --noprompt) > "$vm.init.log" 2>&1 || { echo "O3 image-init: FAIL"; tail -5 "$vm.init.log"; exit 2; }
cat > "$vm/local/snippets/ifs_files.custom" <<'IFS'
# IOMMU manager and its Arm SMMUv3 backend, with what they load
sbin/smmuman
lib/dll/smmu-armsmmuv3.so
lib/libsecpol.so.1
lib/libslog2.so.1
lib/libslog2parse.so.1
lib/libgcc_s.so.1
usr/lib/libfdt.so.1
usr/lib/libfdt.so
bin/pidin
bin/slog2info
# The PCI server, its libraries and the modules it loads (the hardware module is ours, added by the PCI probe)
sbin/pci-server
usr/sbin/pci-tool
usr/sbin/rsrcdb_query
usr/bin/use
lib/libpci.so.3.0
lib/libpci_hw_common.so.3.0
lib/dll/pci/pci_server-buscfg-generic.so.3.0
lib/dll/pci/pci_slog2.so
lib/dll/pci/pci_strings.so
lib/dll/pci/pci_bkwd_compat.so.3.0
lib/dll/pci/pci_cap-0x01.so.3.0
lib/dll/pci/pci_cap-0x05.so.3.0
lib/dll/pci/pci_cap-0x10.so.3.0
IFS
# Our hardware module and its configuration (the QEMU virt memory map: ECAM, and the PCI windows are given by the probe's variables)
repo="$here/../.."
qcc -Vgcc_ntoaarch64le -std=gnu11 -Wall -Wextra -Werror -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 -shared -fPIC \
    -o "$vm/pci_hw-qcel_ecam.so" "$repo/pci-hw/pci_hw-qcel_ecam.c" -lpci_hw_common -lpci || { echo "O3 module-build: FAIL"; exit 2; }
cat > "$vm/virt.cfg" <<'CFG'
[interrupts]
[ecam]
0x4010000000;0x10000000
CFG
# K0 (DMA confinement) built for this architecture from the same source the x86 guest uses
qcc -Vgcc_ntoaarch64le -std=gnu11 -Wall -Wextra -Werror -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 -DK0_DEVICE_BY_MMIO \
    -o "$vm/k0_smmu_edu" "$repo/tests/target/k0_smmu_edu.c" -lsmmu -lpci || { echo "O3 k0-build: FAIL"; exit 2; }
# smmuman's description of this machine, in the shapes the probe tries (numbers after "pci:" are decimal)
printf 'debug 2\nsmmu armsmmuv3\nunit smmu0 0x09050000,109:106:108:107\ndevice mem:0x10100000\nuse smmu0 0x10\n' > "$vm/virt1.smmu"
printf 'debug 2\nsmmu armsmmuv3\nunit smmu0 0x09050000,77:74:76:75\ndevice mem:0x10100000\nuse smmu0 0x10\n' > "$vm/virt2.smmu"
cat >> "$vm/local/snippets/ifs_files.custom" <<EOF
[perms=0755] pci_hw-qcel_ecam.so=$vm/pci_hw-qcel_ecam.so
[perms=0644] virt.cfg=$vm/virt.cfg
[perms=0644] virt1.smmu=$vm/virt1.smmu
[perms=0644] virt2.smmu=$vm/virt2.smmu
[perms=0755] k0_smmu_edu=$vm/k0_smmu_edu
EOF
(cd "$vm" && mkqnximage --type=qemu --arch=aarch64le --noprompt --force --clean) > "$vm.build.log" 2>&1 || { echo "O3 image-build: FAIL"; grep -iE 'error|not available|fail' "$vm.build.log" | head -5; exit 2; }
grep -q smmuman "$vm/output/build/ifs.build" || { echo "O3 image-build: FAIL (smmuman not in the IFS)"; exit 2; }
echo "O3 image-build: PASS ($vm/output/ifs.bin)"
