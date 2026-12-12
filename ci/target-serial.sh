#!/usr/bin/env bash
# The qcel-modes daemon's serial input end to end without the Flipper: QEMU's second 16550 is a TCP socket, the guest
# reads it through devc-ser8250, and tests/target/serial_e2e.py plays the device. Needs the QNX SDP and a simnpu QEMU.
#   heavy <who> target-serial -- ci/target-serial.sh
set -uo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
. "$root/image/m0/env.sh"
: "${QEMU_SIMNPU:?set QEMU_SIMNPU to the simnpu-enabled qemu-system-x86_64 (see image/m0/env.sh)}"
port=${SERIAL_PORT:-15555}
export QNX_VM_DIR=${QNX_VM_DIR:-$QCEL_VM_ROOT/qcel-serial}
export QEMU_BIN=$QEMU_SIMNPU
export QEMU_EXTRA="-device simnpu,fault-inject=on -serial tcp:127.0.0.1:$port,server=on,wait=off"
"$root/image/m0/build.sh" >/tmp/target-serial-build.log 2>&1 || { echo "SERIAL image-build: FAIL"; tail -20 /tmp/target-serial-build.log; exit 2; }
"$root/image/m0/run.sh" --harness $QEMU_EXTRA &
qpid=$!
trap 'kill $qpid 2>/dev/null; wait $qpid 2>/dev/null' EXIT
python3 -I "$root/tests/target/serial_e2e.py" --vm "$QNX_VM_DIR" --port "$port"
