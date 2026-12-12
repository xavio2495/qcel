#!/usr/bin/env bash
# Boots the guest headless, runs the given shell commands on its console, then stops QEMU.
#   session.sh 'cmd1' 'cmd2' ...      (run it through: heavy <who> <label> -- session.sh ...)
# Exit status is console.py's: 0 all commands passed, 1 a command failed, 2 harness error.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$(cd "$(dirname "$0")" && pwd)/env.sh"
vm=${QNX_VM_DIR:-$QCEL_VM_ROOT/qcel-m0}
"$here/run.sh" --harness ${QEMU_EXTRA:-} &
qpid=$!
trap 'kill $qpid 2>/dev/null; wait $qpid 2>/dev/null' EXIT
python3 -I "$here/console.py" --vm "$vm" "$@"
