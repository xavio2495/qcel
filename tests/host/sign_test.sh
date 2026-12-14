#!/bin/sh
# qcel-sign round trip with a throwaway key generated here: nothing is committed, the key lives in a temp dir.
set -eu
sign=$1; body=$2
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT
fail() { echo "sign-test: FAIL $1"; exit 1; }
"$sign" genkey "$d/k.pem"
[ "$(stat -c %a "$d/k.pem")" = 600 ] || fail "private key not mode 0600"
"$sign" genkey "$d/k.pem" 2>/dev/null && fail "genkey overwrote an existing key"
"$sign" pub "$d/k.pem" > "$d/pub.b64"
[ "$(wc -c < "$d/pub.b64")" = 45 ] || fail "public key file is not 44 characters and a newline"
"$sign" sign "$d/k.pem" 7 "$body" > "$d/s7"
"$sign" verify "$d/pub.b64" "$d/s7" >/dev/null || fail "a good file did not verify"
grep -q '^#version 7$' "$d/s7" || fail "version missing from the trailer"
# tampering: body, version, signature, trailing bytes, truncation, other key
sed 's/accel.max_job_cycles = .*/accel.max_job_cycles = 1/' "$d/s7" > "$d/t1"; ! "$sign" verify "$d/pub.b64" "$d/t1" 2>/dev/null || fail "tampered body verified"
sed 's/^#version 7$/#version 8/' "$d/s7" > "$d/t2"; ! "$sign" verify "$d/pub.b64" "$d/t2" 2>/dev/null || fail "changed version verified"
c=$(sed -n 's/^#sig \(.\).*/\1/p' "$d/s7"); r=A; [ "$c" != A ] || r=B   # always a different first character
sed "s/^#sig ./#sig $r/" "$d/s7" > "$d/t3"; ! "$sign" verify "$d/pub.b64" "$d/t3" 2>/dev/null || fail "changed signature verified"
{ cat "$d/s7"; echo extra; } > "$d/t4"; ! "$sign" verify "$d/pub.b64" "$d/t4" 2>/dev/null || fail "trailing bytes accepted"
head -c 40 "$d/s7" > "$d/t5"; ! "$sign" verify "$d/pub.b64" "$d/t5" 2>/dev/null || fail "truncated file accepted"
"$sign" genkey "$d/k2.pem"; "$sign" pub "$d/k2.pem" > "$d/pub2.b64"
! "$sign" verify "$d/pub2.b64" "$d/s7" 2>/dev/null || fail "another key verified"
# bad arguments
! "$sign" sign "$d/k.pem" 0 "$body" 2>/dev/null || fail "version 0 accepted"
! "$sign" sign "$d/k.pem" 07 "$body" 2>/dev/null || fail "leading zero accepted"
! "$sign" sign "$d/k.pem" 18446744073709551616 "$body" 2>/dev/null || fail "overflowing version accepted"
printf '[mode.lab]\nclk_div = 1\n' > "$d/notprofile"; ! "$sign" sign "$d/k.pem" 1 "$d/notprofile" 2>/dev/null || fail "a mode section was signed"
head -c 20000 /dev/zero | tr '\0' 'a' > "$d/big"; ! "$sign" sign "$d/k.pem" 1 "$d/big" 2>/dev/null || fail "oversized body signed"
echo "sign-test: ok (round trip, 6 tampering cases and 5 bad inputs refused, key mode 0600, no key kept)"
