#!/bin/sh
# qcel-casefile: golden document from fixed inputs and a throwaway key, plus the refusals. Nothing is kept.
set -eu
sign=$1; cf=$2
g=tests/host/golden/casefile
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT
fail() { echo "casefile-test: FAIL $1"; exit 1; }
"$sign" genkey "$d/k.pem"; "$sign" pub "$d/k.pem" > "$d/pub.b64"
"$sign" sign "$d/k.pem" 5 "$g/profiles.toml" > "$d/set5"
"$cf" --modes "$g/modes.toml" --signed "$d/set5" --pubkey "$d/pub.b64" --log "$g/admission.log" --out "$d/doc"
diff "$d/doc" "$g/casefile.golden" || fail "the document differs from the golden file"
"$cf" --check "$d/doc" >/dev/null || fail "the document does not check"
# the same inputs under another key and version give the same text apart from the version line
"$sign" genkey "$d/k2.pem"; "$sign" pub "$d/k2.pem" > "$d/pub2.b64"
"$sign" sign "$d/k2.pem" 9 "$g/profiles.toml" > "$d/set9"
"$cf" --modes "$g/modes.toml" --signed "$d/set9" --pubkey "$d/pub2.b64" --log "$g/admission.log" | sed 's/version: 9/version: 5/' | diff - "$g/casefile.golden" >/dev/null || fail "output depends on the key or on something other than the version"
# refused: wrong key, tampered set, unsigned set
! "$cf" --modes "$g/modes.toml" --signed "$d/set5" --pubkey "$d/pub2.b64" --log "$g/admission.log" >"$d/o1" 2>/dev/null || fail "a set under the wrong key was accepted"
[ ! -s "$d/o1" ] || fail "output was written for unverified input"
sed 's/50_000/50_001/' "$d/set5" > "$d/tampered"
! "$cf" --modes "$g/modes.toml" --signed "$d/tampered" --pubkey "$d/pub.b64" --log "$g/admission.log" >/dev/null 2>&1 || fail "a tampered set was accepted"
! "$cf" --modes "$g/modes.toml" --signed "$g/profiles.toml" --pubkey "$d/pub.b64" --log "$g/admission.log" >/dev/null 2>&1 || fail "an unsigned set was accepted"
# a hostile log: out of order, malformed, unknown kind, NUL, no start event
sed 's/seq=3 /seq=1 /' "$g/admission.log" > "$d/l1"
! "$cf" --modes "$g/modes.toml" --signed "$d/set5" --pubkey "$d/pub.b64" --log "$d/l1" >/dev/null 2>&1 || fail "out-of-order log accepted"
sed 's/prio=50 /prio=050 /' "$g/admission.log" > "$d/l2"
! "$cf" --modes "$g/modes.toml" --signed "$d/set5" --pubkey "$d/pub.b64" --log "$d/l2" >/dev/null 2>&1 || fail "a leading zero was accepted"
sed 's/kind=shed/kind=explode/' "$g/admission.log" > "$d/l3"
! "$cf" --modes "$g/modes.toml" --signed "$d/set5" --pubkey "$d/pub.b64" --log "$d/l3" >/dev/null 2>&1 || fail "unknown kind accepted"
{ cat "$g/admission.log"; printf 'admission seq=12 kind=shed count=1\0x\n'; } > "$d/l4"
! "$cf" --modes "$g/modes.toml" --signed "$d/set5" --pubkey "$d/pub.b64" --log "$d/l4" >/dev/null 2>&1 || fail "a NUL was accepted"
grep -v 'kind=start' "$g/admission.log" > "$d/l5"
! "$cf" --modes "$g/modes.toml" --signed "$d/set5" --pubkey "$d/pub.b64" --log "$d/l5" >/dev/null 2>&1 || fail "a log without a start event was accepted"
sed 's/why="contract ctl-loop/why="contract "ctl-loop/' "$g/admission.log" > "$d/l6"
! "$cf" --modes "$g/modes.toml" --signed "$d/set5" --pubkey "$d/pub.b64" --log "$d/l6" >/dev/null 2>&1 || fail "a quote inside the text was accepted"
# a log spanning two server runs exports the last one
{ cat "$g/admission.log"; echo 'admission seq=1 kind=start f_hz=1000000000 overhead=200 depth_max=4 job_max=2000000 clk_max=8'; echo 'admission seq=2 kind=shed count=3'; } > "$d/two"
"$cf" --modes "$g/modes.toml" --signed "$d/set5" --pubkey "$d/pub.b64" --log "$d/two" > "$d/two.doc"
grep -q 'server sessions in the log: 2' "$d/two.doc" && grep -q '^jobs shed: 3$' "$d/two.doc" && ! grep -q ctl-loop "$d/two.doc" || fail "two-session log not reduced to the last session"
{ cat "$g/admission.log"; echo 'admission seq=7 kind=start f_hz=1000000000 overhead=200 depth_max=4 job_max=2000000 clk_max=8'; } > "$d/badstart"
! "$cf" --modes "$g/modes.toml" --signed "$d/set5" --pubkey "$d/pub.b64" --log "$d/badstart" >/dev/null 2>&1 || fail "a start event that is not sequence 1 was accepted"
# the checker refuses a damaged document
sed 's/== counts ==/== count ==/' "$d/doc" > "$d/bad1"; ! "$cf" --check "$d/bad1" >/dev/null 2>&1 || fail "a damaged heading checked"
{ cat "$d/doc"; echo trailing; } > "$d/bad2"; ! "$cf" --check "$d/bad2" >/dev/null 2>&1 || fail "text after the end marker checked"
echo "casefile-test: ok (golden document, key-independent, 3 unverified inputs and 7 hostile logs refused, a two-run log exports the last run, damaged documents refused)"
