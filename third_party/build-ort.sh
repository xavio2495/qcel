#!/bin/bash
# Builds ONNX Runtime 1.24.4 (shared library, CPU only) from the pinned source, every archive dependency taken from the SHA-256
# lock and no network access during the configure; protoc is built from the locked protobuf source, never downloaded.
# Usage: build-ort.sh qnx|host [ninja targets...]   (qnx: cross-build with the QNX patch; host: the plain tree, for the host test)
# Prints "<source dir> <build dir>" on the last line.
set -eu
mode=${1:?qnx|host}; shift
root=$(cd "$(dirname "$0")/.." && pwd)
dest=${QCEL_THIRD_PARTY:-$root/third_party/.cache}
orig=$("$root/third_party/fetch.sh" ort)
patch=$root/third_party/patches/ort-qnx-build.patch
lock=$root/third_party/ort-deps.lock
if [ "$mode" = qnx ]; then id=$(cat "$patch" "$lock" | sha256sum | cut -c1-12); else id=$(sha256sum "$lock" | cut -c1-12); fi
src="$dest/ort-src-$mode-$id"
bld="$dest/ort-$mode-$id"
mkdir -p "$src" && cp -a "$orig/." "$src/"
if [ "$mode" = qnx ]; then patch -s -p1 -d "$src" < "$patch"; fi
flags=""
pbdir=""
while read -r dep dir; do
  up=$(printf '%s' "$dep" | tr 'a-z' 'A-Z')
  flags="$flags -DFETCHCONTENT_SOURCE_DIR_$up=$dir"
  [ "$dep" != protobuf ] || pbdir=$dir
done <<EOT
$("$root/third_party/fetch-archive-deps.sh" "$lock" "$dest/ort-deps")
EOT
[ -n "$pbdir" ] || { echo "build-ort.sh: the lock has no protobuf entry" >&2; exit 1; }
common="-G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DFETCHCONTENT_FULLY_DISCONNECTED=ON $flags \
 -Donnxruntime_BUILD_SHARED_LIB=ON -Donnxruntime_BUILD_UNIT_TESTS=OFF -Donnxruntime_ENABLE_CPUINFO=OFF -Donnxruntime_USE_XNNPACK=OFF -Donnxruntime_ENABLE_PYTHON=OFF"
if [ "$mode" = qnx ]; then
  # protoc runs on the build machine while ORT is cross-compiled: build it from the locked protobuf source with the host compiler
  pcb="$dest/protoc-host-$id"
  cmake -S "$pbdir/cmake" -B "$pcb" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -Dprotobuf_BUILD_TESTS=OFF \
      -Dprotobuf_BUILD_PROTOC_BINARIES=ON -Dprotobuf_WITH_ZLIB=OFF >/dev/null
  ninja -C "$pcb" -j"${QCEL_JOBS:-4}" protoc >&2
  # shellcheck disable=SC2086
  cmake -S "$src/cmake" -B "$bld" $common -DCMAKE_TOOLCHAIN_FILE="$root/third_party/qnx-x86_64.cmake" -DONNX_CUSTOM_PROTOC_EXECUTABLE="$pcb/protoc" \
      -DCMAKE_C_FLAGS="-Vgcc_ntox86_64 -D_QNX_SOURCE" -DCMAKE_CXX_FLAGS="-Vgcc_ntox86_64_gpp -D_QNX_SOURCE -DEIGEN_DONT_VECTORIZE" \
      -DCMAKE_EXE_LINKER_FLAGS=-lang-c++ -DCMAKE_SHARED_LINKER_FLAGS=-lang-c++ -Donnxruntime_QNX=1 >/dev/null
else
  # shellcheck disable=SC2086
  cmake -S "$src/cmake" -B "$bld" $common >/dev/null
fi
ninja -C "$bld" -j"${QCEL_JOBS:-4}" "${@:-onnxruntime}" >&2
echo "$src $bld"
