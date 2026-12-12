#!/usr/bin/env bash
# H5 / X3 on target: the driver confined by an ENFORCED security policy built from our generated fragment.
#  1. boot a develop-mode image (secpolgenerate learns the rest of the system's policy) and run the
#     server once to observe its device facts (BAR0, MSI vectors, address);
#  2. replace whatever was learned for qcel_drv_t with the planner's fragment for those facts;
#  3. build a secure-mode image with that policy; run the server as qcel_drv_t (selftest, devctls) and the
#     H5 probe (foreign BAR, foreign interrupt, foreign path must all be refused).
# The learned policy is regenerated every run and never committed (it is tool output about SDP processes).
#   heavy <who> target-secure -- ci/target-secure.sh
set -uo pipefail
. "$HOME/projects/qnx/env.sh"
root=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap '[ -n "${KEEP_WORK:-}" ] && cp -r "$work" "$KEEP_WORK"; rm -rf "$work"' EXIT
export QEMU_BIN=${QEMU_SIMNPU:-$HOME/projects/qnx/bin/qemu-system-x86_64-simnpu} QEMU_EXTRA="-device simnpu"
ECAM=0xb0000000   # QEMU q35 MCFG base (read from the ACPI MCFG table)

gcc -std=c99 -Wall -Wextra -Werror -O2 -o "$work/fragment" "$root/ci/secpol_fragment.c" "$root"/confine/*.c || exit 2

echo "== learn (develop mode)"
export QNX_VM_DIR=$HOME/projects/qnx/vm/qcel-secpol
"$root/image/m0/build.sh" --secpol=develop >"$work/b1.log" 2>&1 || { echo "SECURE build-develop: FAIL"; tail "$work/b1.log"; exit 2; }
# In secure mode only what was observed while learning is allowed (the image also denies executing
# anything unobserved), so the learn boot runs exactly the commands the enforce boot will run.
enforce_cmds() {   # args: own BAR, foreign BAR, foreign interrupt
  printf '%s\n' \
    "on -T qcel_drv_t /proc/boot/qcel-server --selftest 2000 | grep -q '^SELFTEST PASS'; echo \"SECURE confined-selftest: \$( [ \$? -eq 0 ] && echo PASS || echo FAIL )\"" \
    "on -T qcel_drv_t /proc/boot/qcel-server & p=\$!; sleep 3; /proc/boot/m2_devctl >/dev/null; r=\$?; kill \$p; wait \$p; echo \"SECURE confined-devctl: \$( [ \$r -eq 0 ] && echo PASS || echo FAIL )\"" \
    "on -T qcel_drv_t /proc/boot/h5_secpol_probe $1 $2 $3"
}
mapfile -t learn_cmds < <(enforce_cmds 0xfeb95000 0xfea00000 257)
"$root/image/m0/session.sh" \
  'on -T qcel_drv_t /proc/boot/qcel-server --selftest 200 2>&1' \
  "${learn_cmds[@]}" \
  'sleep 3; echo BEGIN-POLICY; cat /dev/secpolgenerate/policy; echo END-POLICY' 2>&1 | tr -d '\r' > "$work/learn.txt"
sed -n '/^BEGIN-POLICY$/,/^END-POLICY$/p' "$work/learn.txt" | sed '1d;$d' > "$work/learned.txt"
[ -s "$work/learned.txt" ] || { echo "SECURE learn: FAIL (no policy captured)"; exit 2; }

# Device facts exactly as the server reported them; never guessed.
read -r bus dev bar len < <(sed -nE 's/.*pci: device ([0-9a-f]+):([0-9a-f]+)\.[0-7] BAR0 (0x[0-9a-f]+) len ([0-9]+).*/\1 \2 \3 \4/p' "$work/learn.txt" | head -1)
mapfile -t irqs < <(sed -nE 's/.*irq: vector ([0-2]) \(irq ([0-9]+)\).*/\1 \2/p' "$work/learn.txt" | sort -u | sort -n | awk '{print $2}')
[ -n "${bar:-}" ] && [ "${#irqs[@]}" -eq 3 ] || { echo "SECURE facts: FAIL (bar=${bar:-?} irqs=${irqs[*]:-?})"; exit 2; }
"$work/fragment" "$bar" "$len" "${irqs[0]}" "${irqs[1]}" "${irqs[2]}" "$ECAM" "$((16#$bus))" "$((16#$dev))" 200 > "$work/fragment.txt" || exit 2

python3 -I - "$work/learned.txt" "$work/fragment.txt" "$work/policy.txt" <<'EOF'
import re, sys
learned, frag, out = sys.argv[1:4]
s = open(learned).read()
s = re.sub(r'# === Rules for type qcel_drv_t =+\n.*?(?=^# === Rules for type |\Z)', '', s, flags=re.S | re.M)
f = re.sub(r'^type qcel_drv_t;\n', '', open(frag).read(), flags=re.M)
if 'type qcel_drv_t;' not in s:
    f = 'type qcel_drv_t;\n' + f
open(out, 'w').write(s.rstrip() + '\n\n' + f)
EOF
secpolcompile -o "$work/p.bin" "$work/policy.txt" || { echo "SECURE compose: FAIL (policy does not compile)"; exit 2; }
echo "facts: BAR0 $bar+$len, irqs ${irqs[*]}, slot $bus:$dev"

echo "== enforce (secure mode)"
export QNX_VM_DIR=$HOME/projects/qnx/vm/qcel-secure
"$root/image/m0/build.sh" --secpol=secure --policy="$work/policy.txt" >"$work/b2.log" 2>&1 || { echo "SECURE build-secure: FAIL"; tail "$work/b2.log"; exit 2; }
foreign_bar=0xfea00000          # edu's BAR0 in this machine
foreign_irq=$(( ${irqs[0]} - 1 ))
mapfile -t cmds < <(enforce_cmds "$bar" "$foreign_bar" "$foreign_irq")
out=$("$root/image/m0/session.sh" "${cmds[@]}" 2>&1 | tr -d '\r')
printf '%s\n' "$out" | grep -E '^(SECURE|H5) '
fails=$(printf '%s\n' "$out" | grep -cE '^(SECURE|H5) .*: FAIL')
n=$(printf '%s\n' "$out" | grep -cE '^(SECURE [a-z-]+|H5 (own|foreign)[a-z-]*): ')
[ "$n" -eq 6 ] || { echo "SECURE harness: FAIL (got $n of 6 checks)"; printf '%s\n' "$out" | tail -25; exit 2; }
echo "SECURE result: $([ "$fails" -eq 0 ] && echo PASS || echo FAIL) ($fails failed)"
[ "$fails" -eq 0 ]
