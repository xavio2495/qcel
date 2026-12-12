#!/usr/bin/env bash
# Boots the M0 guest: QEMU q35 + intel-iommu (VT-d, interrupt remapping) + QEMU's edu test device.
#   run.sh             console on this terminal (Ctrl-A x quits)
#   run.sh --harness   console on $vm/console.sock, logged to $vm/console.log; QEMU monitor on $vm/monitor.sock
# Extra QEMU arguments after the mode are passed through. KVM is used when /dev/kvm is writable, else TCG.
# QEMU_BIN selects another build, e.g. simnpu's: QEMU_BIN=.../simnpu/build/qemu-system-x86_64 run.sh -device simnpu
set -euo pipefail
. "$(cd "$(dirname "$0")" && pwd)/env.sh"
vm=${QNX_VM_DIR:-$QCEL_VM_ROOT/qcel-m0}
[ -f "$vm/output/ifs.bin" ] || { echo "no image in $vm; run build.sh first" >&2; exit 1; }
if [ -w /dev/kvm ]; then accel=kvm machine=q35,kernel-irqchip=split   # KVM needs split irqchip for intremap
else accel=tcg machine=q35; fi
mode=${1:-}; [ "$mode" = --harness ] && shift
args=(-machine "$machine" -accel "$accel" -cpu max -smp 2 -m 1024 -no-reboot -display none
      -device intel-iommu,intremap=on,caching-mode=on
      -drive "file=$vm/output/disk-qemu.vmdk,if=ide,index=0,format=vmdk"
      -device edu,dma_mask=0xffffffffffffffff)   # edu defaults to a 28-bit mask
# UEFI images boot from the GPT disk through OVMF (which provides an ACPI 2.0 XSDT); BIOS images via multiboot
# (the EFI IFS is served as the removable-media loader from a read-only virtual FAT drive)
if grep -qx "OPT_BOOT_MODE='uefi'" "$vm/output/options"; then
  mkdir -p "$vm/esp/EFI/BOOT" && cp "$vm/output/ifs.bin" "$vm/esp/EFI/BOOT/BOOTX64.EFI"
  args+=(-bios /usr/share/qemu/OVMF.fd -drive "file=fat:$vm/esp,format=raw,if=none,id=esp,readonly=on" -device virtio-blk-pci,drive=esp)
else args+=(-kernel "$vm/output/ifs.bin"); fi
if [ "$mode" = --harness ]; then
  rm -f "$vm/console.sock" "$vm/monitor.sock" "$vm/console.log"
  args+=(-chardev "socket,id=con,path=$vm/console.sock,server=on,wait=off,logfile=$vm/console.log"
         -serial chardev:con -monitor "unix:$vm/monitor.sock,server=on,wait=off" -pidfile "$vm/qemu.pid")
else
  args+=(-serial mon:stdio)
fi
exec "${QEMU_BIN:-qemu-system-x86_64}" "${args[@]}" "$@"
