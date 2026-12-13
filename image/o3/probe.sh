#!/usr/bin/env bash
# O3 first step: boots the stock mkqnximage aarch64 image on QEMU virt with an SMMUv3 and the edu device (TCG) and
# reports what the guest sees: PCI devices, processes, and the SMMU module the image carries. Counts and names only.
#   heavy <who> o3-probe -- image/o3/probe.sh
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
. ~/projects/qnx/env.sh >/dev/null
vm=${QNX_VM_DIR_ARM:-$QCEL_VM_ROOT/qcel-o3}
[ -f "$vm/output/ifs.bin" ] && [ -f "$vm/local/snippets/ifs_files.custom" ] || "$(dirname "$0")/build.sh" || exit 2
rm -f "$vm/console.sock"
qemu-system-aarch64 -machine virt,iommu=smmuv3 -cpu cortex-a57 -smp 2 -m 1024 -no-reboot -display none \
    -kernel "$vm/output/ifs.bin" \
    -drive "file=$vm/output/disk-qemu.vmdk,if=none,id=drv0,format=vmdk" -device virtio-blk-device,drive=drv0 \
    -device edu \
    -chardev "socket,id=con,path=$vm/console.sock,server=on,wait=off,logfile=$vm/console.log" -serial chardev:con \
    -d "trace:smmuv3_write_mmio,trace:smmuv3_cmdq_opcode,trace:smmuv3_cmdq_consume_error" -D "$vm/smmu-trace.log" \
    -pidfile "$vm/qemu.pid" &
qpid=$!
sleep 2; kill -0 $qpid 2>/dev/null || { echo "O3 qemu-start: FAIL (QEMU exited at once; see above)"; exit 2; }
summary() {   # what the guest's SMMUv3 driver did to QEMU's SMMUv3, from QEMU's own trace (counts only)
    kill $qpid 2>/dev/null; wait $qpid 2>/dev/null
    t="$vm/smmu-trace.log"; [ -f "$t" ] || return
    echo "O3 smmu-register-writes: $(grep -c smmuv3_write_mmio "$t")"
    echo "O3 smmu-commands-consumed: $(grep -c smmuv3_cmdq_opcode "$t") ($(grep -o 'SMMU_CMD_[A-Z_0-9]*' "$t" | sort | uniq -c | tr -s ' ' | tr '\n' ';'))"
    echo "O3 smmu-command-errors: $(grep -c smmuv3_cmdq_consume_error "$t")"
    echo "O3 last CR0 write: $(grep -E 'smmuv3_write_mmio addr: 0x20 ' "$t" | tail -1)"
}
trap summary EXIT
timeout 1200 python3 -I - "$vm/console.sock" "$root/image/m0" <<'PY'
import sys
sys.path.insert(0, sys.argv[2])
from console import Console
c = Console(sys.argv[1])
import time
deadline = time.monotonic() + 900
while True:   # the prompt may have been printed before we connected: ask for a fresh one until it answers
    c.s.sendall(b"\r")
    try:
        c.read_until(rb"(# |\$ )$", 10); break
    except TimeoutError:
        if time.monotonic() > deadline:
            print("O3 boot: FAIL (no shell prompt)"); sys.exit(1)
c.buf = b""
try:   # startup keeps printing after the first prompt; commands must not interleave with it
    c.read_until(rb"Startup complete", 600)
except TimeoutError:
    pass
time.sleep(3); c.s.sendall(b"\r"); c.read_until(rb"(# |\$ )$", 30); c.buf = b""
print("O3 boot: PASS (shell prompt)")
import re
def run(cmd, t=90):
    out, rc = c.run(cmd, t)
    print("--- %s (rc %d)\n%s" % (cmd, rc, out))
    return out
run("echo /proc/boot/*")
# This image has no pipe manager (it starts from the system disk), so no pipes: filter here instead.
def grep(text, pat):
    return "\n".join(l for l in text.splitlines() if re.search(pat, l, re.I)) or "(nothing)"
print("--- processes matching smmu|pci before:\n" + grep(run("pidin -f an", 60), "smmu|pci"))
for attempt in ("smmuman smmu armsmmuv3",
                "smmuman smmu armsmmuv3 unit smmu0 0x09050000"):
    run(attempt + " & echo started-$!")
    run("sleep 5")
    print("--- after '%s', processes:\n%s" % (attempt, grep(run("pidin -f an", 60), "smmu")))
    print("--- system log lines:\n" + grep(run("slog2info", 120), "smmu|iommu|stream|evtq|cmdq|error|fail"))
    run("slay -f smmuman; echo slain")
PY
