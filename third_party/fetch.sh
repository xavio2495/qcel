#!/usr/bin/env bash
# Fetches a third-party source tree at build time from its official release and verifies a pinned SHA-256 BEFORE anything is
# extracted or used. Nothing fetched is ever committed (it lands in third_party/.cache, which is ignored and survives make clean),
# the way simnpu pins QEMU.
#   third_party/fetch.sh asio       prints the include directory of standalone Asio
#   third_party/fetch.sh ggml       prints the root of the ggml source tree
#
# Asio 1.30.2, Boost Software License 1.0 (https://www.boost.org/LICENSE_1_0.txt), copyright Christopher M. Kohlhoff.
# It is header-only; qcel's adapter in lib/asio only includes it, and the licence travels with the downloaded tree.
# ggml 1.2.0, MIT licence (copyright the ggml authors); built from source as a static library, never vendored. The pin is trust-on-first-use:
# the checksum was taken from GitHub's tag archive when first fetched, so it guards against later change, not against a bad first download.
set -euo pipefail
what=${1:-}
root=$(cd "$(dirname "$0")/.." && pwd)
dest=${QCEL_THIRD_PARTY:-$root/third_party/.cache}
case "$what" in
  asio)
    name=asio-1.30.2
    url=https://github.com/chriskohlhoff/asio/archive/refs/tags/asio-1-30-2.tar.gz
    sha=755bd7f85a4b269c67ae0ea254907c078d408cce8e1a352ad2ed664d233780e8
    top=asio-asio-1-30-2
    inc=$dest/$name/asio/include
    ;;
  ggml)
    name=ggml-1.2.0
    url=https://github.com/ggml-org/ggml/archive/refs/tags/v1.2.0.tar.gz
    sha=ed0e3f032e719572b14b420f4c01b16ac3cc38e8164c2ed4e0f7ea126102db42
    top=ggml-1.2.0
    inc=$dest/$name/include/ggml.h
    ;;
  tflite)
    # TensorFlow 2.21.0 (Apache-2.0). Its CMake build would fetch its own dependencies at configure time (by git commit, one by tag); this pin
    # covers the TensorFlow tree only (trust-on-first-use, as for ggml). Its git dependencies are locked by commit in
    # third_party/tflite-deps.lock and verified by fetch-git-deps.sh. On QNX cpuinfo is stubbed (no CPU feature detection), so TFLite
    # runs only baseline kernels there: read nothing from it as an optimized-kernel result.
    name=tensorflow-2.21.0
    url=https://github.com/tensorflow/tensorflow/archive/refs/tags/v2.21.0.tar.gz
    sha=ef3568bb4865d6c1b2564fb5689c19b6b9a5311572cd1f2ff9198636a8520921
    top=tensorflow-2.21.0
    inc=$dest/$name/tensorflow/lite/CMakeLists.txt
    ;;
  ort)
    # ONNX Runtime 1.24.4 (MIT) source. Its archive dependencies are locked by SHA-256 in third_party/ort-deps.lock.
    name=onnxruntime-1.24.4
    url=https://github.com/microsoft/onnxruntime/archive/refs/tags/v1.24.4.tar.gz
    sha=0cf4d2ee4392fbb8aedaabc6b2ba11b4a680d1071fa4f75546c2289ca5b404cf
    top=onnxruntime-1.24.4
    inc=$dest/$name/cmake/CMakeLists.txt
    ;;
  ort-host)
    # Microsoft's prebuilt ONNX Runtime 1.24.4 for x86-64 Linux, used only to test the execution provider on the host.
    name=onnxruntime-linux-x64-1.24.4
    url=https://github.com/microsoft/onnxruntime/releases/download/v1.24.4/onnxruntime-linux-x64-1.24.4.tgz
    sha=3a211fbea252c1e66290658f1b735b772056149f28321e71c308942cdb54b747
    top=onnxruntime-linux-x64-1.24.4
    inc=$dest/$name/include/onnxruntime_c_api.h
    ;;
  *) echo "usage: fetch.sh asio|ggml|tflite|ort|ort-host" >&2; exit 2;;
esac
out=$inc; case "$what" in ggml|tflite|ort|ort-host) out=$dest/$name;; esac
if [ -e "$inc/asio.hpp" -o -e "$inc" ] && [ -f "$dest/$name/.verified" ]; then echo "$out"; exit 0; fi
mkdir -p "$dest"
tmp=$(mktemp -d "$dest/.fetch.XXXXXX"); trap 'rm -rf "$tmp"' EXIT
curl -fsSL --retry 2 --max-time 300 -o "$tmp/src.tar.gz" "$url"
echo "$sha  $tmp/src.tar.gz" | sha256sum -c - >&2 || { echo "fetch.sh: checksum mismatch for $name: refusing to use it" >&2; exit 1; }
mkdir -p "$tmp/x"
tar -C "$tmp/x" -xzf "$tmp/src.tar.gz"
rm -rf "${dest:?}/$name"
mv "$tmp/x/$top" "$dest/$name"
touch "$dest/$name/.verified"
echo "$out"
