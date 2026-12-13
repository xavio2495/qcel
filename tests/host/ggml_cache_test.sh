#!/bin/sh
# Building ggml without the patch and then with it, in the same cache directory, must work: the build directory follows the source.
set -eu
cd "$(dirname "$0")/../.."
export QCEL_THIRD_PARTY=${QCEL_THIRD_PARTY:-$PWD/third_party/.cache}
export QCEL_GGML_TARGET=ggml-base
a=$(QCEL_GGML_PATCH=none third_party/build-ggml.sh host | tail -n 1)
b=$(third_party/build-ggml.sh host | tail -n 1)
c=$(QCEL_GGML_PATCH=none third_party/build-ggml.sh host | tail -n 1)
[ "$a" != "$b" ] && [ "$a" = "$c" ] || { echo "ggml cache: build dirs are not keyed on the patch"; exit 1; }
echo "ggml cache: ok (plain, patched, plain again; separate build directories, no stale configuration)"
