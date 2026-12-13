#!/bin/sh
# The archive lock must be enforced: an archive that does not match its SHA-256 is refused before it is extracted, whether it was
# cached or just downloaded, and malformed lock lines stop the fetch. The first, third and fourth case need no network.
set -u
cd "$(dirname "$0")/../.."
work=$(mktemp -d) || exit 1
trap 'rm -rf "$work"' EXIT
lock=third_party/ort-deps.lock
name=safeint
url=$(grep "^$name " "$lock" | cut -d' ' -f2)
sha=$(grep "^$name " "$lock" | cut -d' ' -f3)
short=$(printf '%s' "$sha" | cut -c1-16)

expect_fail() { # description, expected message fragment, command...
  d=$1; m=$2; shift 2
  out=$("$@" 2>&1) && { echo "ort lock check: '$d' was accepted"; exit 1; }
  printf '%s' "$out" | grep -q "$m" || { echo "ort lock check: '$d' failed without saying why: $out"; exit 1; }
}

# 1. a cached archive under the locked name whose bytes are something else
mkdir -p "$work/c1/archives" && printf 'not the archive\n' > "$work/c1/archives/$name-$short.zip"
printf '%s %s %s\n' "$name" "$url" "$sha" > "$work/l1"
expect_fail "cached archive with other bytes" "does not match the lock" third_party/fetch-archive-deps.sh "$work/l1" "$work/c1"
[ ! -d "$work/c1/$name-$short" ] || { echo "ort lock check: a refused archive was extracted"; exit 1; }

# 2. one hex digit changed in the lock: the real download no longer matches
last=$(printf '%s' "$sha" | cut -c64); alt=$([ "$last" = 0 ] && echo 1 || echo 0)
printf '%s %s %s%s\n' "$name" "$url" "$(printf '%s' "$sha" | cut -c1-63)" "$alt" > "$work/l2"
expect_fail "lock entry altered by one digit" "does not match the lock" third_party/fetch-archive-deps.sh "$work/l2" "$work/c2"

# 3. not a SHA-256, and a URL that is not https
printf '%s %s abc123\n' "$name" "$url" > "$work/l3"
expect_fail "short checksum" "not a SHA-256" third_party/fetch-archive-deps.sh "$work/l3" "$work/c3"
printf '%s http://example.invalid/x.zip %s\n' "$name" "$sha" > "$work/l4"
expect_fail "plain http" "must be https" third_party/fetch-archive-deps.sh "$work/l4" "$work/c4"

# 4. every line of the real lock is a SHA-256 over https
grep -Ev '^(#|$)' "$lock" | while read -r n u c; do
  printf '%s' "$c" | grep -Eq '^[0-9a-f]{64}$' && case "$u" in https://*) ;; *) exit 1;; esac || { echo "ort lock check: bad entry $n"; exit 1; }
done || exit 1
echo "ort lock: ok (altered digit, tampered cache, short checksum, plain http and malformed lock lines all refused)"
