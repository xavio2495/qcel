#!/bin/sh
# The facts stamp through the launcher's own CLI on the host: written next to the policy, and a launch whose live facts differ from
# it (or whose stamp is missing, damaged or foreign) is refused with exit status 125 and the one message. Usage: stamp_cli_test.sh qcel-confine-host
set -u
bin=$1
here=$(cd "$(dirname "$0")" && pwd)
mf=$here/../../examples/edu/edu.manifest
facts=$here/golden/facts_edu1.txt
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
fails=0
ok() { echo "stamp-cli $1: PASS"; }
bad() { echo "stamp-cli $1: FAIL"; fails=$((fails+1)); }
verify() { "$bin" --verify-stamp "$1" --facts "$2" "$3" 2>"$t/err" >/dev/null; echo $?; }
refused() {   # refused NAME MANIFEST FACTS STAMP: exit 125 and the message
    r=$(verify "$2" "$3" "$4")
    if [ "$r" = 125 ] && grep -q '^qcel-confine: device facts changed since the policy was generated: regenerate it (' "$t/err"; then ok "refuses-$1"; else bad "refuses-$1 (exit $r)"; fi
}

"$bin" --secpol "$mf" --facts "$facts" --stamp "$t/edu.stamp" > "$t/frag" && diff -q "$t/frag" "$here/golden/secpol_edu_drv.txt" >/dev/null && ok "policy-unchanged-by-writing-a-stamp" || bad "policy-unchanged-by-writing-a-stamp"
diff -q "$t/edu.stamp" "$here/golden/stamp_edu.txt" >/dev/null && ok "golden-stamp" || bad "golden-stamp"
[ "$(verify "$mf" "$facts" "$t/edu.stamp")" = 0 ] && ok "matching-facts-launch" || bad "matching-facts-launch"

# the facts moved: another vector, another BAR, another slot, another ECAM base, a second vector appearing
sed 's/irq 0 258/irq 0 259/' "$facts" > "$t/f_irq"; refused "another-vector" "$mf" "$t/f_irq" "$t/edu.stamp"
sed 's/0xfea00000/0xfeb00000/' "$facts" > "$t/f_bar"; refused "another-bar" "$mf" "$t/f_bar" "$t/edu.stamp"
sed 's/function 0 3 0/function 0 4 0/' "$facts" > "$t/f_slot"; refused "another-slot" "$mf" "$t/f_slot" "$t/edu.stamp"
sed 's/ecam 0xb0000000/ecam 0xc0000000/' "$facts" > "$t/f_ecam"; refused "another-ecam-base" "$mf" "$t/f_ecam" "$t/edu.stamp"

# the stamp itself: missing, empty, cut short, one digit changed, extra text, the wrong driver's
refused "missing-stamp" "$mf" "$facts" "$t/nonexistent"
: > "$t/empty"; refused "empty-stamp" "$mf" "$facts" "$t/empty"
head -c 100 "$t/edu.stamp" > "$t/short"; refused "truncated-stamp" "$mf" "$facts" "$t/short"
sed 's/^interrupt 258 258/interrupt 259 259/' "$t/edu.stamp" > "$t/edited"; refused "edited-stamp-with-its-old-digest" "$mf" "$facts" "$t/edited"
sed 's/^digest \(.\)/digest 0/' "$t/edu.stamp" > "$t/baddigest"; refused "wrong-digest" "$mf" "$facts" "$t/baddigest"
{ cat "$t/edu.stamp"; echo "ability io"; } > "$t/extra"; refused "text-after-the-digest" "$mf" "$facts" "$t/extra"
head -c 300 /dev/urandom > "$t/noise"; refused "random-bytes" "$mf" "$facts" "$t/noise"
printf 'qcel-stamp v1\n%s\n' "$(head -c 5000 /dev/zero | tr '\0' x)" > "$t/huge"; refused "oversize-stamp" "$mf" "$facts" "$t/huge"
sed 's|path /dev/edu0|path /dev/other|' "$t/edu.stamp" > "$t/otherpath"; refused "stamp-of-another-path" "$mf" "$facts" "$t/otherpath"
ln -s "$t/edu.stamp" "$t/link"; [ "$(verify "$mf" "$facts" "$t/link")" = 0 ] && ok "host-mode-reads-through-a-link-the-launcher-does-not-on-target" || bad "host-mode-link"

# the same machinery for the server's manifest (an accelerator, three vectors)
srv=$here/golden/edu.manifest
"$bin" --secpol "$srv" --facts "$here/golden/facts_edu.txt" --stamp "$t/srv.stamp" >/dev/null && [ "$(verify "$srv" "$here/golden/facts_edu.txt" "$t/srv.stamp")" = 0 ] && ok "server-manifest-matching" || bad "server-manifest-matching"
sed 's/irq 1 259/irq 1 270/' "$here/golden/facts_edu.txt" > "$t/f_srv"; refused "server-manifest-one-vector-moved" "$srv" "$t/f_srv" "$t/srv.stamp"
refused "stamp-of-the-wrong-driver" "$srv" "$here/golden/facts_edu.txt" "$t/edu.stamp"
"$bin" --secpol "$mf" --facts "$facts" --stamp /nonexistent-dir/x >/dev/null 2>&1; [ $? = 2 ] && ok "unwritable-stamp-path-fails-loudly" || bad "unwritable-stamp-path-fails-loudly"

# a manifest that names a security type must name a stamp: no stamp key is a refusal, not a launch without the check
lc() { "$bin" --launch-check "$1" --facts "$2" 2>"$t/err" >/dev/null; echo $?; }
[ "$(lc "$mf" "$facts")" = 125 ] && grep -q 'names no facts stamp' "$t/err" && ok "refuses-a-manifest-with-a-type-and-no-stamp" || bad "refuses-a-manifest-with-a-type-and-no-stamp"
sed "s|^\(secpol_type = .*\)\$|\1\nstamp = \"$t/edu.stamp\"|" "$mf" > "$t/with.manifest"
"$bin" --secpol "$t/with.manifest" --facts "$facts" --stamp "$t/edu.stamp" >/dev/null
[ "$(lc "$t/with.manifest" "$facts")" = 0 ] && ok "launches-with-a-matching-stamp" || bad "launches-with-a-matching-stamp"
[ "$(lc "$t/with.manifest" "$t/f_irq")" = 125 ] && grep -q 'regenerate it' "$t/err" && ok "refuses-a-named-stamp-when-the-facts-moved" || bad "refuses-a-named-stamp-when-the-facts-moved"
rm -f "$t/edu.stamp"; [ "$(lc "$t/with.manifest" "$facts")" = 125 ] && ok "refuses-a-named-stamp-that-is-missing" || bad "refuses-a-named-stamp-that-is-missing"

echo "stamp-cli result: $([ $fails -eq 0 ] && echo PASS || echo FAIL) ($fails failed)"
[ $fails -eq 0 ]
