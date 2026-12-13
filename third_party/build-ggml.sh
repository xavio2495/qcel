#!/bin/sh
# Builds ggml (static, CPU only, no SIMD) from the pinned download. Usage: build-ggml.sh qnx|host
# Prints "<source dir> <build dir>" on its last line. The patched source copy and the build dir are both named after the patch's
# checksum (QCEL_GGML_PATCH, default the QNX patch; "none" for the plain tree), so changing the patch never reuses a build
# directory that CMake configured from a different source.
set -eu
mode=${1:?qnx|host}
root=$(cd "$(dirname "$0")/.." && pwd)
dest=${QCEL_THIRD_PARTY:-$root/third_party/.cache}
patch=${QCEL_GGML_PATCH-$root/third_party/patches/ggml-qnx-no-phys-pages.patch}
orig=$("$root/third_party/fetch.sh" ggml)
if [ "$patch" = none ]; then id=plain; else id=$(sha256sum "$patch" | cut -c1-12); fi
src="$dest/ggml-src-$id"
bld="$dest/ggml-$mode-$id"
mkdir -p "$src" && cp -a "$orig/." "$src/"
if [ "$patch" != none ]; then patch -s -p1 -d "$src" < "$patch"; fi
common="-G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DGGML_NATIVE=OFF -DGGML_OPENMP=OFF -DGGML_BUILD_TESTS=OFF -DGGML_BUILD_EXAMPLES=OFF"
if [ "$mode" = qnx ]; then
  # shellcheck disable=SC2086
  cmake -S "$src" -B "$bld" $common -DCMAKE_TOOLCHAIN_FILE="$root/third_party/qnx-x86_64.cmake" -DGGML_CPU_ALL_VARIANTS=OFF -DGGML_BACKEND_DL=OFF \
      -DGGML_AVX=OFF -DGGML_AVX2=OFF -DGGML_FMA=OFF -DGGML_F16C=OFF -DGGML_SSE42=OFF \
      -DCMAKE_CXX_FLAGS="-Vgcc_ntox86_64_gpp" -DCMAKE_C_FLAGS="-Vgcc_ntox86_64" >/dev/null
else
  # shellcheck disable=SC2086
  cmake -S "$src" -B "$bld" $common >/dev/null
fi
ninja -C "$bld" ${QCEL_GGML_TARGET:-ggml} >/dev/null
echo "$src $bld"
