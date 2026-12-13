#!/bin/sh
# Fetches the git dependencies named in a lock file at exactly the locked commits, verifies every checkout, and prints one
# "<name> <directory>" line per dependency. Usage: fetch-git-deps.sh <lock file> <cache directory>
# Lock lines: <name> <repository> <40-hex commit>. A checkout whose HEAD differs from the lock, or that has local changes, is
# refused, and so is a commit that cannot be fetched (a wrong lock entry); nothing is ever fetched by tag or branch.
set -eu
lock=${1:?lock file}
dest=${2:?cache directory}
mkdir -p "$dest"
fail() { echo "fetch-git-deps: $*" >&2; exit 1; }
while read -r name url commit extra; do
  case "$name" in ''|'#'*) continue;; esac
  [ -z "${extra:-}" ] || fail "$name: malformed lock line"
  case "$url" in https://*) ;; *) fail "$name: repository must be https";; esac
  printf '%s' "$commit" | grep -Eq '^[0-9a-f]{40}$' || fail "$name: lock entry is not a full commit hash"
  dir="$dest/$name-$commit"
  if [ ! -d "$dir/.git" ]; then
    tmp="$dir.partial"
    git init -q "$tmp"
    git -C "$tmp" fetch -q --depth 1 "$url" "$commit" 2>/dev/null || fail "$name: commit $commit could not be fetched from $url (wrong lock entry, or no network)"
    git -C "$tmp" checkout -q --detach FETCH_HEAD
    if [ -f "$tmp/.gitmodules" ]; then git -C "$tmp" submodule update -q --init --recursive --depth 1; fi
    mv "$tmp" "$dir"
  fi
  head=$(git -C "$dir" rev-parse HEAD)
  [ "$head" = "$commit" ] || fail "$name: checkout is at $head, the lock says $commit"
  [ -z "$(git -C "$dir" status --porcelain --ignore-submodules=none)" ] || fail "$name: checkout has local changes"
  echo "$name $dir"
done < "$lock"
