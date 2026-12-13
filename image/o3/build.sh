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
bin/pidin
bin/slog2info
IFS
(cd "$vm" && mkqnximage --type=qemu --arch=aarch64le --noprompt --force --clean) > "$vm.build.log" 2>&1 || { echo "O3 image-build: FAIL"; grep -iE 'error|not available|fail' "$vm.build.log" | head -5; exit 2; }
grep -q smmuman "$vm/output/build/ifs.build" || { echo "O3 image-build: FAIL (smmuman not in the IFS)"; exit 2; }
echo "O3 image-build: PASS ($vm/output/ifs.bin)"
