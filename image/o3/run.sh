#!/usr/bin/env bash
# O3 guest runner: boots the aarch64 guest (QEMU virt, smmuv3, edu) and runs the commands it is given, printing their output.
#   heavy <who> o3-run -- image/o3/run.sh "command" ["command"...]   (each command runs in the guest shell, output printed)
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
. ~/projects/qnx/env.sh >/dev/null
vm=${QNX_VM_DIR_ARM:-$QCEL_VM_ROOT/qcel-o3}
"$(dirname "$0")/build.sh" || exit 2
rm -f "$vm/console.sock"
qemu-system-aarch64 -machine virt,iommu=smmuv3 -cpu cortex-a57 -smp 2 -m 1024 -no-reboot -display none \
    -kernel "$vm/output/ifs.bin" -device "${O3_EDU:-edu}" ${O3_TRACE:+-d "$O3_TRACE" -D "$vm/trace.log"} \
    -chardev "socket,id=con,path=$vm/console.sock,server=on,wait=off,logfile=$vm/console.log" -serial chardev:con \
    -pidfile "$vm/qemu.pid" &
qpid=$!
sleep 2; kill -0 $qpid 2>/dev/null || { echo "O3 qemu-start: FAIL"; exit 2; }
trap 'kill $qpid 2>/dev/null; wait $qpid 2>/dev/null' EXIT
timeout 900 python3 -I - "$vm/console.sock" "$root/image/m0" "$@" <<'PY'
import sys, time
sys.path.insert(0, sys.argv[2])
from console import Console
c = Console(sys.argv[1])
deadline = time.monotonic() + 600
while True:
    c.s.sendall(b"\r")
    try:
        c.read_until(rb"(# |\$ )$", 10); break
    except TimeoutError:
        if time.monotonic() > deadline: print("O3 boot: FAIL"); sys.exit(1)
try: c.read_until(rb"Startup complete", 300)
except TimeoutError: pass
time.sleep(3); c.s.sendall(b"\r"); c.read_until(rb"(# |\$ )$", 30); c.buf = b""
cmds = sys.argv[3:] or ["use -i pci-server"]
for cmd in cmds:
    out, rc = c.run(cmd, 120)
    print("--- %s (rc %d)\n%s" % (cmd, rc, out))
PY
