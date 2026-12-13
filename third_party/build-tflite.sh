#!/bin/bash
# Builds TFLite (static, no XNNPACK) with the qcel delegate. Usage: build-tflite.sh host|qnx [ninja targets...]
# Prints the build directory on the last line. Cross-compiling needs a host flatc, built first from the same pinned tree.
# The build directory is named after the TensorFlow tree and the dependency lock it was configured from, so a different pin never reuses a stale configuration.
set -eu
mode=${1:?host|qnx}; shift
root=$(cd "$(dirname "$0")/.." && pwd)
dest=${QCEL_THIRD_PARTY:-$root/third_party/.cache}
tf=$("$root/third_party/fetch.sh" tflite)
id=$(basename "$tf")-$(sha256sum "$root/third_party/tflite-deps.lock" | cut -c1-8)
# Every git dependency comes from the lock file, verified, and TFLite's CMake is pointed at those checkouts.
overrides=""
while read -r dep dir; do overrides="$overrides -DOVERRIDABLE_FETCH_CONTENT_${dep}_URL=$dir"; done <<EOT
$("$root/third_party/fetch-git-deps.sh" "$root/third_party/tflite-deps.lock" "$dest/deps")
EOT
cfg() { # build dir, extra cmake args...
  b=$1; shift
  cmake -S "$root/third_party/tflite" -B "$b" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
      -DTENSORFLOW_SOURCE_DIR="$tf" -DQCEL_ROOT="$root" $overrides "$@" >/dev/null
}
host="$dest/tflite-host-$id"
if [ "$mode" = host ]; then
  cfg "$host"
  ninja -C "$host" -j"${QCEL_JOBS:-4}" "${@:-test_tflite}" >/dev/null
  echo "$host"
else
  cfg "$host"
  ninja -C "$host" -j"${QCEL_JOBS:-4}" flatc >/dev/null
  bld="$dest/tflite-qnx-$id"
  cfg "$bld" -DCMAKE_TOOLCHAIN_FILE="$root/third_party/qnx-x86_64.cmake" -DTFLITE_HOST_TOOLS_DIR="$host/_deps/flatbuffers-build"
  ninja -C "$bld" -j"${QCEL_JOBS:-4}" "${@:-n1_tflite}" >/dev/null
  echo "$bld"
fi
