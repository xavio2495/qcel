#!/bin/bash
# Builds ONNX Runtime 1.24.4 (shared library, CPU only) for QNX from the pinned source, with the QNX build patch, every archive
# dependency taken from the SHA-256 lock, and no network access during the configure. Usage: build-ort.sh qnx [ninja targets...]
# Prints "<source dir> <build dir>" on the last line.
set -eu
mode=${1:?qnx}; shift
[ "$mode" = qnx ] || { echo "build-ort.sh: only qnx is built from source (the host test uses the pinned release binary)" >&2; exit 2; }
root=$(cd "$(dirname "$0")/.." && pwd)
dest=${QCEL_THIRD_PARTY:-$root/third_party/.cache}
orig=$("$root/third_party/fetch.sh" ort)
patch=$root/third_party/patches/ort-qnx-build.patch
id=$(cat "$patch" "$root/third_party/ort-deps.lock" | sha256sum | cut -c1-12)
src="$dest/ort-src-$id"
bld="$dest/ort-qnx-$id"
mkdir -p "$src" && cp -a "$orig/." "$src/"
patch -s -p1 -d "$src" < "$patch"
flags=""
while read -r dep dir; do
  up=$(printf '%s' "$dep" | tr 'a-z' 'A-Z')
  flags="$flags -DFETCHCONTENT_SOURCE_DIR_$up=$dir"
done <<EOT
$("$root/third_party/fetch-archive-deps.sh" "$root/third_party/ort-deps.lock" "$dest/ort-deps")
EOT
# shellcheck disable=SC2086
cmake -S "$src/cmake" -B "$bld" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$root/third_party/qnx-x86_64.cmake" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DFETCHCONTENT_FULLY_DISCONNECTED=ON $flags \
    -DCMAKE_C_FLAGS="-Vgcc_ntox86_64 -D_QNX_SOURCE" -DCMAKE_CXX_FLAGS="-Vgcc_ntox86_64_gpp -D_QNX_SOURCE -DEIGEN_DONT_VECTORIZE" \
    -DCMAKE_EXE_LINKER_FLAGS=-lang-c++ -DCMAKE_SHARED_LINKER_FLAGS=-lang-c++ \
    -Donnxruntime_BUILD_SHARED_LIB=ON -Donnxruntime_BUILD_UNIT_TESTS=OFF -Donnxruntime_ENABLE_CPUINFO=OFF -Donnxruntime_QNX=1 \
    -Donnxruntime_USE_XNNPACK=OFF -Donnxruntime_ENABLE_PYTHON=OFF >/dev/null
ninja -C "$bld" -j"${QCEL_JOBS:-4}" "${@:-onnxruntime}" >&2
echo "$src $bld"
