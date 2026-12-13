#!/bin/sh
# Downloads the archives named in a lock file, verifies each against its SHA-256 before extracting it, and prints one
# "<name> <directory>" line per dependency. Usage: fetch-archive-deps.sh <lock file> <cache directory>
# Lock lines: <name> <https URL> <64-hex SHA-256>. A cached or downloaded archive with another checksum is refused (and a bad
# download is not kept). The extracted directory is the archive's single top-level directory, as CMake's FetchContent does it.
set -eu
lock=${1:?lock file}
dest=${2:?cache directory}
mkdir -p "$dest/archives"
fail() { echo "fetch-archive-deps: $*" >&2; exit 1; }
while read -r name url sha extra; do
  case "$name" in ''|'#'*) continue;; esac
  [ -z "${extra:-}" ] || fail "$name: malformed lock line"
  case "$url" in https://*) ;; *) fail "$name: URL must be https";; esac
  printf '%s' "$sha" | grep -Eq '^[0-9a-f]{64}$' || fail "$name: lock entry is not a SHA-256"
  short=$(printf '%s' "$sha" | cut -c1-16)
  file="$dest/archives/$name-$short.zip"
  dir="$dest/$name-$short"
  if [ ! -d "$dir" ]; then
    if [ ! -f "$file" ]; then
      tmp="$file.partial"
      curl -fsSL --retry 2 --max-time 600 -o "$tmp" "$url" || { rm -f "$tmp"; fail "$name: download from $url failed"; }
      mv "$tmp" "$file"
    fi
    echo "$sha  $file" | sha256sum -c - >/dev/null 2>&1 || fail "$name: $file does not match the lock's SHA-256 (refusing it)"
    x="$dir.partial"
    mkdir -p "$x"
    unzip -q "$file" -d "$x"
    set -- "$x"/*
    if [ $# -eq 1 ] && [ -d "$1" ]; then mv "$1" "$dir"; else mv "$x" "$dir"; fi
  fi
  # a directory is only trusted when its archive still matches the lock
  echo "$sha  $file" | sha256sum -c - >/dev/null 2>&1 || fail "$name: $file does not match the lock's SHA-256 (refusing it)"
  echo "$name $dir"
done < "$lock"
