#!/bin/sh
# The dependency lock must be enforced: a checkout that is not at the locked commit, a lock entry changed by one hex digit, a
# lock entry that is not a full commit, and a modified checkout must each stop the fetch loudly. No network is needed for the
# first, third and fourth case.
set -u
cd "$(dirname "$0")/../.."
work=$(mktemp -d) || exit 1
trap 'rm -rf "$work"' EXIT
lock=third_party/tflite-deps.lock
name=$(grep -Ev '^(#|$)' "$lock" | head -n 1 | cut -d' ' -f1)
url=$(grep -Ev '^(#|$)' "$lock" | head -n 1 | cut -d' ' -f2)
commit=$(grep -Ev '^(#|$)' "$lock" | head -n 1 | cut -d' ' -f3)

expect_fail() { # description, expected message fragment, command...
  d=$1; m=$2; shift 2
  out=$("$@" 2>&1) && { echo "lock check: '$d' was accepted"; exit 1; }
  printf '%s' "$out" | grep -q "$m" || { echo "lock check: '$d' failed without saying why: $out"; exit 1; }
}

# 1. a cached checkout under the locked name that is at another commit
mkdir -p "$work/c1/$name-$commit" && git init -q "$work/c1/$name-$commit" && \
  git -C "$work/c1/$name-$commit" -c user.name=t -c user.email=t@t commit -q --allow-empty -m other
printf '%s %s %s\n' "$name" "$url" "$commit" > "$work/l1"
expect_fail "checkout at another commit" "the lock says" third_party/fetch-git-deps.sh "$work/l1" "$work/c1"

# 2. one hex digit changed in the lock: the commit does not exist upstream, so it cannot be fetched
last=$(printf '%s' "$commit" | cut -c40); alt=$([ "$last" = 0 ] && echo 1 || echo 0)
printf '%s %s %s%s\n' "$name" "$url" "$(printf '%s' "$commit" | cut -c1-39)" "$alt" > "$work/l2"
expect_fail "lock entry altered by one digit" "could not be fetched" third_party/fetch-git-deps.sh "$work/l2" "$work/c2"

# 3. not a full commit hash (a tag or abbreviation)
printf '%s %s v1.0\n' "$name" "$url" > "$work/l3"
expect_fail "tag instead of commit" "not a full commit" third_party/fetch-git-deps.sh "$work/l3" "$work/c3"

# 4. the real commit locally, then modified
mkdir -p "$work/c4" && git init -q "$work/c4/$name-$commit"
printf '%s %s %s\n' "$name" "$url" "$commit" > "$work/l4"
git -C "$work/c4/$name-$commit" -c user.name=t -c user.email=t@t commit -q --allow-empty -m x
real=$(git -C "$work/c4/$name-$commit" rev-parse HEAD)
printf 'tampered\n' > "$work/c4/$name-$commit/file"
printf '%s %s %s\n' "$name" "$url" "$real" > "$work/l4"
mv "$work/c4/$name-$commit" "$work/c4/$name-$real"
expect_fail "modified checkout" "local changes" third_party/fetch-git-deps.sh "$work/l4" "$work/c4"

# 5. every line of the real lock is a full commit over https
grep -Ev '^(#|$)' "$lock" | while read -r n u c; do
  printf '%s' "$c" | grep -Eq '^[0-9a-f]{40}$' && case "$u" in https://*) ;; *) exit 1;; esac || { echo "lock check: bad entry $n"; exit 1; }
done || exit 1
echo "tflite lock: ok (wrong commit, altered digit, tag, modified checkout and malformed lock lines all refused)"
