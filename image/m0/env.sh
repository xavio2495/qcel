# Shared setup for the guest scripts. Sourced, not run.
#   QCEL_VM_ROOT  where VM images and work directories go (default: build/vm in this repository)
#   QNX_SDP       the SDP install, used only when its environment is not already loaded (default ~/qnx800)
qcel_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
QCEL_VM_ROOT=${QCEL_VM_ROOT:-$qcel_root/build/vm}
need_sdp() {
  [ -n "${QNX_HOST:-}" ] && return 0
  local sdp=${QNX_SDP:-$HOME/qnx800}
  [ -f "$sdp/qnxsdp-env.sh" ] || { echo "QNX SDP 8.0 not found: source qnxsdp-env.sh first, or set QNX_SDP" >&2; exit 2; }
  # shellcheck disable=SC1091
  . "$sdp/qnxsdp-env.sh" >/dev/null
}
need_simnpu_qemu() {
  [ -n "${QEMU_SIMNPU:-}" ] && [ -x "$QEMU_SIMNPU" ] && return 0
  echo "set QEMU_SIMNPU to a qemu-system-x86_64 built by simnpu's build.sh (e.g. ../simnpu/build/qemu-system-x86_64)" >&2
  exit 2
}
