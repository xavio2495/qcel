#!/usr/bin/env bash
# DEVELOPMENT ONLY. The rpc-accel plug-in on target: one client binary against simnpu and against the host process, over
# QEMU's user-mode network. Needs the QNX SDP, a simnpu QEMU, OpenSSL on the host. Wrap it: heavy <who> rpc -- ci/target-rpc.sh
set -uo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
. "$root/image/m0/env.sh"
need_sdp
need_simnpu_qemu
port=${RPC_PORT:-15556}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
make -s -C "$root" build/qcel-rpcd >"$work/b.log" 2>&1 || { echo "N4RPC host-build: FAIL"; tail "$work/b.log"; exit 2; }
# throwaway keys, made now and kept only in this directory (a right one, a wrong one, and one anyone can read)
mkdir -p "$work/data"
right=$(head -c 32 /dev/urandom | od -An -tx1 | tr -d ' \n')
wrong=$(head -c 32 /dev/urandom | od -An -tx1 | tr -d ' \n')
printf '%s\n' "$right" > "$work/data/rpc.key"; printf '%s\n' "$wrong" > "$work/data/rpc_wrong.key"; printf '%s\n' "$right" > "$work/data/rpc_open.dat"
chmod 600 "$work/data/rpc.key" "$work/data/rpc_wrong.key"; chmod 644 "$work/data/rpc_open.dat"
export QNX_VM_DIR=${QNX_VM_DIR:-$QCEL_VM_ROOT/qcel-rpc}
export QCEL_RPC_DEV=1 EXTRA_IFS_DATA="$work/data"
export QEMU_BIN=$QEMU_SIMNPU
"$root/image/m0/build.sh" >"$work/img.log" 2>&1 || { echo "N4RPC image-build: FAIL"; tail -20 "$work/img.log"; exit 2; }

boot() {   # boot QEMU_BIN with the given extra arguments, run the driver with the rest, stop QEMU
    local qemu=$1 extra=$2; shift 2
    QEMU_BIN=$qemu "$root/image/m0/run.sh" --harness $extra &
    local q=$!
    python3 -I "$root/tests/target/n4_rpc.py" --vm "$QNX_VM_DIR" "$@"
    local rc=$?
    kill $q 2>/dev/null; wait $q 2>/dev/null
    return $rc
}

# The simnpu build of QEMU has no user-mode network, and the plug-in needs no device: two boots, one image, one client binary.
rm -f "$work/sim.lines"
boot "$QEMU_SIMNPU" "-device simnpu,fault-inject=on" --phase sim --save "$work/sim.lines" 2>&1 | tee "$work/sim.out"
sim_rc=${PIPESTATUS[0]}
# The rpc half compares with what the simnpu half produced: if that did not run to the end, say so and show why, never crash later.
if [ "$sim_rc" -ne 0 ] || [ ! -s "$work/sim.lines" ]; then
    echo "TARGET sim phase produced no results (exit status $sim_rc, results file $([ -s "$work/sim.lines" ] && echo present || echo missing or empty))"
    echo "--- last lines of the sim boot's console:"
    tail -30 "$QNX_VM_DIR/console.log" 2>/dev/null | tr -d '\r' | cut -c1-200
    echo "--- last lines of the sim phase's output:"
    tail -15 "$work/sim.out" | cut -c1-200
    rc=1
fi
host_qemu=$(command -v qemu-system-x86_64) || { echo "N4RPC setup: FAIL no host qemu-system-x86_64"; exit 2; }
boot "$host_qemu" "-netdev user,id=n0 -device virtio-net-pci,netdev=n0" --phase rpc --rpcd "$root/build/qcel-rpcd" --key "$work/data/rpc.key" \
     --port "$port" --compare "$work/sim.lines" || rc=1
exit ${rc:-0}
