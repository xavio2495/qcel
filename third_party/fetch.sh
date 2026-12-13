#!/usr/bin/env bash
# Fetches a third-party source tree at build time from its official release and verifies a pinned SHA-256 BEFORE anything is
# extracted or used. Nothing fetched is ever committed (it lands in third_party/.cache, which is ignored and survives make clean),
# the way simnpu pins QEMU.
#   third_party/fetch.sh asio       prints the include directory of standalone Asio
#
# Asio 1.30.2, Boost Software License 1.0 (https://www.boost.org/LICENSE_1_0.txt), copyright Christopher M. Kohlhoff.
# It is header-only; qcel's adapter in lib/asio only includes it, and the licence travels with the downloaded tree.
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
  *) echo "usage: fetch.sh asio" >&2; exit 2;;
esac
if [ -f "$inc/asio.hpp" ] && [ -f "$dest/$name/.verified" ]; then echo "$inc"; exit 0; fi
mkdir -p "$dest"
tmp=$(mktemp -d "$dest/.fetch.XXXXXX"); trap 'rm -rf "$tmp"' EXIT
curl -fsSL --retry 2 --max-time 300 -o "$tmp/src.tar.gz" "$url"
echo "$sha  $tmp/src.tar.gz" | sha256sum -c - >&2 || { echo "fetch.sh: checksum mismatch for $name: refusing to use it" >&2; exit 1; }
mkdir -p "$tmp/x"
tar -C "$tmp/x" -xzf "$tmp/src.tar.gz"
rm -rf "${dest:?}/$name"
mv "$tmp/x/$top" "$dest/$name"
touch "$dest/$name/.verified"
echo "$inc"
