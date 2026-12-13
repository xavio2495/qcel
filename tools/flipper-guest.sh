#!/usr/bin/env bash
# Boots the guest with QEMU's second 16550 on a TCP port that Windows can reach (WSL2 forwards localhost), starts the
# server and the qcel-modes daemon in it, and either watches the mode for a person holding a Flipper or runs the Windows
# bridge on a recorded transcript as a self-test (no Flipper).
#   heavy <who> flipper -- tools/flipper-guest.sh [--minutes N] [--port N]     for the Flipper
#   heavy <who> flipper -- tools/flipper-guest.sh --selftest [--port N]        no Flipper: Windows bridge replays a transcript
set -uo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
. "$root/image/m0/env.sh"
need_sdp
need_simnpu_qemu
port=15555 minutes=30 selftest=0
while [ $# -gt 0 ]; do
    case $1 in
        --selftest) selftest=1 ;;
        --minutes) minutes=$2; shift ;;
        --port) port=$2; shift ;;
        *) echo "usage: flipper-guest.sh [--selftest] [--minutes N] [--port N]" >&2; exit 2 ;;
    esac
    shift
done
export QNX_VM_DIR=${QNX_VM_DIR:-$QCEL_VM_ROOT/qcel-flipper}
export QEMU_BIN=$QEMU_SIMNPU
# 127.0.0.1 only: nothing but this machine can reach the guest's serial port
export QEMU_EXTRA="-device simnpu,fault-inject=on -serial tcp:127.0.0.1:$port,server=on,wait=off"
"$root/image/m0/build.sh" >/tmp/flipper-guest-build.log 2>&1 || { echo "flipper-guest: image build failed"; tail -20 /tmp/flipper-guest-build.log; exit 2; }
winpath() { wslpath -w "$1" 2>/dev/null || echo "$1"; }
bridge=$(winpath "$root/tools/flipper-bridge.ps1")
"$root/image/m0/run.sh" --harness $QEMU_EXTRA &
qpid=$!
work=$(mktemp -d)
trap 'kill $qpid 2>/dev/null; wait $qpid 2>/dev/null; rm -rf "$work"' EXIT
if [ $selftest -eq 1 ]; then
    # What `input dump` prints, from the firmware's format: hold OK, let go.
    printf '\r\nWelcome to Flipper Zero Command Line Interface!\r\n\r\n>: input dump\r\nPress CTRL+C to stop\r\nkey: OK type: Press\r\nkey: OK type: Release\r\n' > "$work/transcript"
    python3 -I "$root/tests/target/flipper_guest.py" --vm "$QNX_VM_DIR" --port "$port" --selftest "$(winpath "$work/transcript")" "$bridge"
else
    python3 -I "$root/tests/target/flipper_guest.py" --vm "$QNX_VM_DIR" --port "$port" --watch "$minutes" "$bridge"
fi
