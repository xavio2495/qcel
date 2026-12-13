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
# Every way out says how the run ended: a step that stops early must never look like a run with nothing to report.
reported=''
finish() {
    local rc=$?
    [ -n "$reported" ] || [ "$rc" -eq 0 ] || echo "SECURE result: FAIL (stopped early with status $rc, before any check ran or after a setup step failed)"
    [ -n "${work:-}" ] || return 0
    [ -n "${KEEP_WORK:-}" ] && cp -r "$work" "$KEEP_WORK"; rm -rf "$work"
}
trap finish EXIT
root=$(cd "$(dirname "$0")/.." && pwd)
. "$root/image/m0/env.sh"
need_sdp
need_simnpu_qemu
work=$(mktemp -d)
export QEMU_BIN=$QEMU_SIMNPU QEMU_EXTRA="-device simnpu"
ECAM=0xb0000000   # QEMU q35 MCFG base (read from the ACPI MCFG table)

"$root/ci/host-tools.sh" "$work" || { echo "SECURE result: FAIL (the host tools do not build)"; exit 2; }

# Stamped manifests of both drivers, as the launcher will see them. The learn image carries placeholder stamps (the launcher refuses
# them there, which is fine: what the drivers need is learned from the unstamped runs); the enforce image carries the real ones.
mkdir -p "$work/sd"
mkstamped() {   # SRC OUTNAME STAMPNAME: the manifest with a stamp line after its secpol_type
    sed "s|^\(secpol_type = .*\)\$|\1\nstamp = \"/proc/boot/$3\"|" "$1" > "$work/sd/$2"
}
for n in stale fresh; do
    mkstamped "$root/examples/edu/edu.manifest" "edu-$n.manifest" "edu-$n.stamp"
    mkstamped "$root/tests/target/x2_simnpu.manifest" "srv-$n.manifest" "srv-$n.stamp"
    # the policy regenerated for the shifted boot is a different type; the manifest that goes with it names it
    if [ $n = fresh ]; then sed -i 's|^secpol_type = .*|secpol_type = "edu_shift_t"|' "$work/sd/edu-fresh.manifest"; sed -i 's|^secpol_type = .*|secpol_type = "srv_shift_t"|' "$work/sd/srv-fresh.manifest"; fi
    echo placeholder > "$work/sd/edu-$n.stamp"; echo placeholder > "$work/sd/srv-$n.stamp"
done
# a manifest whose type does not exist: the launcher must refuse it at the type, not run the driver as something else
sed 's|^secpol_type = .*|secpol_type = "no_such_t"|' "$root/examples/edu/edu.manifest" | sed 's|^\(secpol_type = .*\)$|\1\nstamp = "/proc/boot/edu-badtype.stamp"|' > "$work/sd/edu-badtype.manifest"
echo placeholder > "$work/sd/edu-badtype.stamp"
export EXTRA_IFS_DATA="$work/sd"

echo "== learn (develop mode)"
export QNX_VM_DIR=$QCEL_VM_ROOT/qcel-secpol
"$root/image/m0/build.sh" --secpol=develop >"$work/b1.log" 2>&1 || { echo "SECURE build-develop: FAIL"; tail "$work/b1.log"; exit 2; }
# In secure mode only what was observed while learning is allowed (the image also denies executing
# anything unobserved), so the learn boot runs exactly the commands the enforce boot will run.
enforce_cmds() {   # args: own BAR, foreign BAR, foreign interrupt
  printf '%s\n' \
    "on -T qcel_drv_t /proc/boot/qcel-server --selftest 2000 | grep -q '^SELFTEST PASS'; echo \"SECURE confined-selftest: \$( [ \$? -eq 0 ] && echo PASS || echo FAIL )\"" \
    "on -T qcel_drv_t /proc/boot/qcel-server & p=\$!; sleep 3; /proc/boot/m2_devctl >/dev/null; r=\$?; kill \$p; wait \$p; echo \"SECURE confined-devctl: \$( [ \$r -eq 0 ] && echo PASS || echo FAIL )\"" \
    "on -T qcel_drv_t /proc/boot/h5_secpol_probe $1 $2 $3" \
    "on -T edu_drv_t /proc/boot/edu-drv --selftest >/tmp/e1.out 2>&1; grep -q '^EDU result: PASS' /tmp/e1.out; echo \"SECURE edu-driver-selftest-under-its-policy: \$( [ \$? -eq 0 ] && echo PASS || echo FAIL )\"" \
    "on -T edu_drv_t /proc/boot/edu-drv >/tmp/e2.log 2>&1 & sleep 3; echo 'fact 10' > /dev/edu0; cat /dev/edu0 | grep -qx 'fact 3628800'; a=\$?; echo outside > /dev/edu0; cat /dev/edu0 | grep -q '^outside blocked 1 untouched 1'; b=\$?; slay -f edu-drv; echo \"SECURE edu-driver-serves-under-its-policy: \$( [ \$a -eq 0 ] && [ \$b -eq 0 ] && echo PASS || echo FAIL )\"" \
    "on -T edu_drv_t /proc/boot/h5_secpol_probe 0xfea00000 $1 $(( $3 + 2 )) 2>&1 | sed -E 's/^H5 ([a-z-]+): /SECURE edu-probe-\\1: /'" \
    "on -T qcel_drv_t /proc/boot/qcel-server >/tmp/srv9.log 2>&1 & sleep 3; echo FINDING server-live \$(sed -n 's/.*irq: vector [0-9] (irq \\([0-9]*\\)) served.*/\\1/p' /tmp/srv9.log)" \
    "on -T edu_drv_t /proc/boot/irq_probe 257 258 259 260 261 262 >/tmp/ip1.out 2>&1; echo FINDING policy-alone \$(sed -n 's/^ATTACHED //p' /tmp/ip1.out)" \
    "on -T o4_launch_t /proc/boot/irq_probe 257 258 259 260 261 262 >/tmp/ip4.out 2>&1; echo FINDING widened-policy-alone \$(sed -n 's/^ATTACHED //p' /tmp/ip4.out)" \
    "on -T o4_launch_t /proc/boot/qcel-confine /proc/boot/edu-fresh.manifest -- /proc/boot/irq_probe 257 258 259 260 261 262 >/tmp/ip2.out 2>&1; echo FINDING launcher \$(sed -n 's/^ATTACHED //p' /tmp/ip2.out)" \
    "on -T o4_launch_t /proc/boot/edu-drv --selftest >/tmp/ip3.out 2>&1; echo FINDING launcher-selftest \$(grep -c '^EDU result: PASS' /tmp/ip3.out); echo FINDING edu-live \$(sed -n 's/.*edu: irq: vector 0 (irq \\([0-9]*\\)) served.*/\\1/p' /tmp/ip3.out)" \
    "for m in root nonroot both deny-root deny-nonroot deny-both; do on -T o4_launch_t /proc/boot/irq_probe --narrow \$m 259 259 257 258 259 260 261 262 >/tmp/ip5.out 2>&1; echo FINDING narrow-\$m \$(sed -n 's/^NARROW [a-z-]* rc //p' /tmp/ip5.out) attached \$(sed -n 's/^ATTACHED //p' /tmp/ip5.out); done" \
    "on -T o4_launch_t /proc/boot/qcel-confine /proc/boot/edu-stale.manifest -- /proc/boot/edu-drv --selftest >/tmp/a1.out 2>&1; echo FINDING A-stale-rc \$?; echo FINDING A-stale-ran \$(grep -c '^EDU ' /tmp/a1.out); echo FINDING A-stale-msg \$(grep -c 'device facts changed since the policy was generated' /tmp/a1.out)" \
    "on -T o4_launch_t /proc/boot/qcel-confine /proc/boot/edu-fresh.manifest -- /proc/boot/edu-drv --selftest >/tmp/a2.out 2>&1; echo FINDING A-fresh-rc \$?; echo FINDING A-fresh-pass \$(grep -c '^EDU result: PASS' /tmp/a2.out); echo FINDING A-child-type \$(sed -n 's/.*security type id: \\([0-9]*\\).*/\\1/p' /tmp/a2.out | head -1)" \
    "on -T o4_launch_t /proc/boot/qcel-confine /proc/boot/edu-badtype.manifest -- /proc/boot/edu-drv --selftest >/tmp/a6.out 2>&1; echo FINDING A-badtype-rc \$?; echo FINDING A-badtype-ran \$(grep -c '^EDU ' /tmp/a6.out); echo FINDING A-badtype-msg \$(grep -c 'cannot start the driver as security type' /tmp/a6.out); echo FINDING A-badtype-diag \$(sed -n 's/^qcel-confine: driver type //p' /tmp/a6.out | head -1 | tr ' ' '_')" \
    "on -T o4_launch_t /proc/boot/qcel-confine /proc/boot/edu.manifest -- /proc/boot/edu-drv --selftest >/tmp/a5.out 2>&1; echo FINDING A-nostamp-rc \$?; echo FINDING A-nostamp-ran \$(grep -c '^EDU ' /tmp/a5.out); echo FINDING A-nostamp-msg \$(grep -c 'names no facts stamp' /tmp/a5.out)" \
    "on -T edu_shift_t /proc/boot/edu-drv --selftest >/tmp/a3.out 2>&1; echo FINDING A-regen-pass \$(grep -c '^EDU result: PASS' /tmp/a3.out)" \
    "on -T edu_shift_t /proc/boot/irq_probe 257 258 259 260 261 262 >/tmp/a4.out 2>&1; echo FINDING A-regen-attached \$(sed -n 's/^ATTACHED //p' /tmp/a4.out)" \
    "slay -f qcel-server; sleep 1; echo server-stopped" \
    "on -T edu_drv_t /proc/boot/edu-drv >/tmp/b0.log 2>&1 & sleep 3; echo FINDING B-edu-live \$(sed -n 's/.*edu: irq: vector 0 (irq \\([0-9]*\\)) served.*/\\1/p' /tmp/b0.log)" \
    "on -T o4_launch_t /proc/boot/qcel-server --manifest /proc/boot/x2_simnpu.manifest --selftest 200 >/tmp/b9.out 2>&1; echo FINDING B-server-live \$(sed -n 's/.*qcel: irq: vector [0-9] (irq \\([0-9]*\\)) served.*/\\1/p' /tmp/b9.out)" \
    "on -T o4_launch_t /proc/boot/qcel-confine /proc/boot/srv-stale.manifest -- /proc/boot/qcel-server --manifest /proc/boot/srv-stale.manifest --selftest 200 >/tmp/b1.out 2>&1; echo FINDING B-stale-rc \$?; echo FINDING B-stale-ran \$(grep -c '^SELFTEST' /tmp/b1.out); echo FINDING B-stale-msg \$(grep -c 'device facts changed since the policy was generated' /tmp/b1.out)" \
    "on -T o4_launch_t /proc/boot/qcel-confine /proc/boot/srv-fresh.manifest -- /proc/boot/qcel-server --manifest /proc/boot/srv-fresh.manifest --selftest 200 >/tmp/b2.out 2>&1; echo FINDING B-fresh-rc \$?; echo FINDING B-fresh-pass \$(grep -c '^SELFTEST PASS' /tmp/b2.out); echo FINDING B-child-type \$(sed -n 's/.*security type id: \\([0-9]*\\).*/\\1/p' /tmp/b2.out | head -1)" \
    "on -T o4_launch_t /proc/boot/qcel-confine /proc/boot/x2_simnpu.manifest -- /proc/boot/qcel-server --manifest /proc/boot/x2_simnpu.manifest --selftest 200 >/tmp/b5.out 2>&1; echo FINDING B-nostamp-rc \$?; echo FINDING B-nostamp-ran \$(grep -c '^SELFTEST' /tmp/b5.out); echo FINDING B-nostamp-msg \$(grep -c 'names no facts stamp' /tmp/b5.out)" \
    "on -T srv_shift_t /proc/boot/qcel-server --manifest /proc/boot/x2_simnpu.manifest --selftest 200 >/tmp/b3.out 2>&1; echo FINDING B-regen-pass \$(grep -c '^SELFTEST PASS' /tmp/b3.out)" \
    "on -T srv_shift_t /proc/boot/irq_probe 257 258 259 260 261 262 263 264 >/tmp/b4.out 2>&1; echo FINDING B-regen-attached \$(sed -n 's/^ATTACHED //p' /tmp/b4.out)" \
    "echo FINDING ref-edu-type \$(sed -n 's/.*security type id: \\([0-9]*\\).*/\\1/p' /tmp/a3.out | head -1); echo FINDING ref-launch-type \$(sed -n 's/.*security type id: \\([0-9]*\\).*/\\1/p' /tmp/ip3.out | head -1); echo FINDING ref-srv-type \$(sed -n 's/.*security type id: \\([0-9]*\\).*/\\1/p' /tmp/b3.out | head -1)" \
    "slay -f edu-drv; sleep 1; echo edu-stopped" \
    "/proc/boot/x2_confine_launch hold >/dev/null 2>&1 & sleep 1; echo held" \
    "on -T qcel_modes_t /proc/boot/qcel-modes --modes /proc/boot/g_modes.toml --manual-ticks --fake-server 2>/tmp/m.log & sleep 2; echo started" \
    "echo 'tick 30' > /dev/qcel/modes-in; echo lab > /dev/qcel/mode; head -1 /dev/qcel/mode | grep -q 'mode=lab'; echo \"SECURE modes-daemon-serves: \$( [ \$? -eq 0 ] && echo PASS || echo FAIL )\"" \
    "grep -q 'sched x2_confine_launch priority: applied (prio 25, 1 process)' /dev/qcel/mode; echo \"SECURE modes-daemon-schedules-under-policy: \$( [ \$? -eq 0 ] && echo PASS || echo FAIL )\"" \
    "on -T g5_client_t /proc/boot/g5_client | grep -q 'type = g5_client_t' && on -T g5_client_t /proc/boot/g5_client | grep -q 'accel.max_job_cycles = 400000'; echo \"SECURE g5-typed-client-gets-its-profile: \$( [ \$? -eq 0 ] && echo PASS || echo FAIL )\"" \
    "cp /proc/boot/g5_client /tmp/blue_client; on -T g5_client_t /tmp/blue_client | grep -q 'type = g5_client_t' && on -T g5_client_t /tmp/blue_client | grep -q 'accel.max_job_cycles = 400000'; echo \"SECURE g5-renamed-binary-same-profile: \$( [ \$? -eq 0 ] && echo PASS || echo FAIL )\"" \
    "on -T g5_other_t /proc/boot/g5_client | grep -q 'type = g5_other_t' && on -T g5_other_t /proc/boot/g5_client | grep -q 'no profile for this type'; echo \"SECURE g5-other-type-has-none: \$( [ \$? -eq 0 ] && echo PASS || echo FAIL )\"" \
    "slay qcel-modes; slay -f x2_confine_launch; sleep 1; echo stopped" \
    "on -T qcel_drv_t /proc/boot/qcel-server --manifest /proc/boot/m8_typed.manifest 2>/tmp/s2.log & sleep 3; echo server" \
    "on -T qcel_modes_t /proc/boot/qcel-modes --modes /proc/boot/g_typed.toml --server /dev/qcel/0 --tick-ms 100 2>/tmp/m2.log & sleep 2; echo daemon" \
    "on -T m8_client_t /proc/boot/m8_profile check e2big >/tmp/p1.out 2>&1; echo \"SECURE typed-profile-refuses-a-big-job: \$( [ \$? -eq 0 ] && echo PASS || echo FAIL )\"" \
    "cp /proc/boot/m8_profile /tmp/m8_blue; on -T m8_client_t /tmp/m8_blue check e2big >/tmp/p2.out 2>&1; echo \"SECURE typed-profile-follows-the-type-not-the-binary: \$( [ \$? -eq 0 ] && echo PASS || echo FAIL )\"" \
    "/proc/boot/m8_profile check ok >/tmp/p3.out 2>&1; echo \"SECURE untyped-client-is-not-limited: \$( [ \$? -eq 0 ] && echo PASS || echo FAIL )\"" \
    "on -u 1234 /proc/boot/g_peek hold & sleep 1; echo other-user-process" \
    "on -T qcel_modes_t /proc/boot/g_peek denied 1234 >/tmp/p5.out 2>&1; echo \"SECURE modes-daemon-cannot-inspect-another-process: \$( [ \$? -eq 0 ] && echo PASS || echo FAIL )\"" \
    "slay -f g_peek; echo peek-done" \
    "/proc/boot/m3_example >/tmp/p4.out 2>&1; echo \"SECURE confined-import-and-job: \$( [ \$? -eq 0 ] && echo PASS || echo FAIL )\"" \
    "slay qcel-modes; slay qcel-server; sleep 1; echo stopped2" \
    "for f in /tmp/s2.log /tmp/m2.log /tmp/p1.out /tmp/p2.out /tmp/p3.out /tmp/p4.out /tmp/p5.out /tmp/e1.out /tmp/e2.log; do tail -6 \$f | sed \"s|^|LOG \$f: |\"; done"
}
mapfile -t learn_cmds < <(enforce_cmds 0xfeb95000 0xfea00000 257)
"$root/image/m0/session.sh" \
  'on -T qcel_drv_t /proc/boot/qcel-server --selftest 200 2>&1' \
  "${learn_cmds[@]}" \
  'sleep 3; echo BEGIN-POLICY; cat /dev/secpolgenerate/policy; echo END-POLICY' 2>&1 | tr -d '\r' > "$work/learn.txt"
sed -n '/^BEGIN-POLICY$/,/^END-POLICY$/p' "$work/learn.txt" | sed '1d;$d' > "$work/learned.txt"
[ -s "$work/learned.txt" ] || { echo "SECURE learn: FAIL (no policy captured)"; exit 2; }

# Device facts exactly as the server reported them; never guessed.
read -r bus dev bar len < <(sed -nE 's/.*qcel: pci: device ([0-9a-f]+):([0-9a-f]+)\.[0-7] BAR0 (0x[0-9a-f]+) len ([0-9]+).*/\1 \2 \3 \4/p' "$work/learn.txt" | head -1)
mapfile -t irqs < <(sed -nE 's/.*qcel: irq: vector ([0-2]) \(irq ([0-9]+)\).*/\1 \2/p' "$work/learn.txt" | sort -u | sort -n | awk '{print $2}')
[ -n "${bar:-}" ] && [ "${#irqs[@]}" -eq 3 ] || { echo "SECURE facts: FAIL (bar=${bar:-?} irqs=${irqs[*]:-?})"; exit 2; }
"$work/fragment" "$bar" "$len" "${irqs[0]}" "${irqs[1]}" "${irqs[2]}" "$ECAM" "$((16#$bus))" "$((16#$dev))" 200 > "$work/fragment.txt" || exit 2

# The edu driver's facts as ITS OWN log reported them (the same corral library prints them), and its policy from its manifest.
read -r ebus edev ebar elen < <(sed -nE 's/.*edu: pci: device ([0-9a-f]+):([0-9a-f]+)\.[0-7] BAR0 (0x[0-9a-f]+) len ([0-9]+).*/\1 \2 \3 \4/p' "$work/learn.txt" | head -1)
eirq=$(sed -nE 's/.*edu: irq: vector 0 \(irq ([0-9]+)\).*/\1/p' "$work/learn.txt" | head -1)
[ -n "${ebar:-}" ] && [ -n "${eirq:-}" ] || { echo "SECURE edu-facts: FAIL (bar=${ebar:-?} irq=${eirq:-?})"; exit 2; }
printf 'bar 0 %s %s\nirq 0 %s\necam %s\nfunction %d %d 0\n' "$ebar" "$elen" "$eirq" "$ECAM" "$((16#$ebus))" "$((16#$edev))" > "$work/edu_facts.txt"
"$work/confine-host" --secpol "$root/examples/edu/edu.manifest" --facts "$work/edu_facts.txt" > "$work/edu_fragment.txt" || { echo "SECURE edu-policy: FAIL (the planner refused the facts)"; exit 2; }

# What the shifted boot looked like (simnpu's server holding its vectors, then edu holding its own and the server starting after):
# the numbers the SAME drivers were given then. The policies above were generated from the quiet-boot facts (E0, S0); the shifted
# facts (E1, S1) are what a policy regenerated for that boot is generated from.
e1=$(sed -nE 's/^FINDING edu-live ([0-9]+).*/\1/p' "$work/learn.txt" | head -1)
read -r s1a s1b s1c < <(sed -nE 's/^FINDING B-server-live ([0-9]+) ([0-9]+) ([0-9]+).*/\1 \2 \3/p' "$work/learn.txt" | head -1)
[ -n "${e1:-}" ] && [ -n "${s1c:-}" ] || { echo "SECURE shifted-facts: FAIL (edu ${e1:-?}, server ${s1a:-?} ${s1b:-?} ${s1c:-?})"; exit 2; }
srv_facts() { printf 'bar 0 %s %s\nirq 0 %s\nirq 1 %s\nirq 2 %s\necam %s\nfunction %d %d 0\n' "$bar" "$len" "$1" "$2" "$3" "$ECAM" "$((16#$bus))" "$((16#$dev))"; }
srv_facts "${irqs[0]}" "${irqs[1]}" "${irqs[2]}" > "$work/srv_facts0.txt"
srv_facts "$s1a" "$s1b" "$s1c" > "$work/srv_facts1.txt"
printf 'bar 0 %s %s\nirq 0 %s\necam %s\nfunction %d %d 0\n' "$ebar" "$elen" "$e1" "$ECAM" "$((16#$ebus))" "$((16#$edev))" > "$work/edu_facts1.txt"
mkdir -p "$work/sd2"; cp "$work/sd"/*.manifest "$work/sd2"/
EDU_M=$root/examples/edu/edu.manifest; SRV_M=$root/tests/target/x2_simnpu.manifest
"$work/confine-host" --secpol "$EDU_M" --facts "$work/edu_facts.txt" --stamp "$work/sd2/edu-stale.stamp" >/dev/null &&
"$work/confine-host" --secpol "$work/sd2/edu-fresh.manifest" --facts "$work/edu_facts1.txt" --stamp "$work/sd2/edu-fresh.stamp" >/dev/null &&
"$work/confine-host" --secpol "$work/sd2/edu-badtype.manifest" --facts "$work/edu_facts1.txt" --stamp "$work/sd2/edu-badtype.stamp" >/dev/null &&
"$work/confine-host" --secpol "$SRV_M" --facts "$work/srv_facts0.txt" --stamp "$work/sd2/srv-stale.stamp" > "$work/srv_fragment_launcher.txt" &&
"$work/confine-host" --secpol "$work/sd2/srv-fresh.manifest" --facts "$work/srv_facts1.txt" --stamp "$work/sd2/srv-fresh.stamp" >/dev/null || { echo "SECURE stamps: FAIL (the planner refused the facts)"; exit 2; }
# the server's stamp must describe the policy the server actually gets
if diff -q "$work/srv_fragment_launcher.txt" "$work/fragment.txt" >/dev/null; then echo "SECURE server-stamp-describes-the-servers-policy: PASS"; else echo "SECURE server-stamp-describes-the-servers-policy: FAIL"; exit 2; fi
sed 's|^secpol_type = .*|secpol_type = "edu_shift_t"|' "$EDU_M" > "$work/edu_shift.manifest"
sed 's|^secpol_type = .*|secpol_type = "srv_shift_t"|' "$SRV_M" > "$work/srv_shift.manifest"
"$work/confine-host" --secpol "$work/edu_shift.manifest" --facts "$work/edu_facts1.txt" > "$work/edu_shift_fragment.txt" &&
"$work/confine-host" --secpol "$work/srv_shift.manifest" --facts "$work/srv_facts1.txt" > "$work/srv_shift_fragment.txt" || { echo "SECURE shifted-policy: FAIL"; exit 2; }
echo "SECURE info: quiet boot gave edu ${eirq} and the server ${irqs[*]}; the shifted boot gave edu ${e1} and the server ${s1a} ${s1b} ${s1c}"

# The first learn boot had placeholder stamps, so its launcher refused before spawning and the policy never saw a launched driver.
# The numbers a boot hands out follow from the commands it runs, which are the same, so the real stamps made above hold in a second
# learn boot: its launcher spawns the drivers, and its policy is the one the enforce boot gets.
echo "== learn again (develop mode, with the real stamps)"
export EXTRA_IFS_DATA="$work/sd2"
"$root/image/m0/build.sh" --secpol=develop >"$work/b1b.log" 2>&1 || { echo "SECURE build-develop-2: FAIL"; tail "$work/b1b.log"; exit 2; }
"$root/image/m0/session.sh" \
  'on -T qcel_drv_t /proc/boot/qcel-server --selftest 200 2>&1' \
  "${learn_cmds[@]}" \
  'sleep 3; echo BEGIN-POLICY; cat /dev/secpolgenerate/policy; echo END-POLICY' 2>&1 | tr -d '\r' > "$work/learn2.txt"
sed -n '/^BEGIN-POLICY$/,/^END-POLICY$/p' "$work/learn2.txt" | sed '1d;$d' > "$work/learned.txt"
[ -s "$work/learned.txt" ] || { echo "SECURE learn-2: FAIL (no policy captured)"; exit 2; }
for k in A-fresh-rc B-fresh-rc; do [ "$(sed -nE "s/^FINDING $k ([0-9]+).*/\1/p" "$work/learn2.txt" | head -1)" = 0 ] || { echo "SECURE learn-2: FAIL (the launcher did not start a driver in the second learn boot: $k)"; exit 2; }; done

python3 -I - "$work/learned.txt" "$work/fragment.txt" "$work/policy.txt" "$work/edu_fragment.txt" "$work/edu_shift_fragment.txt" "$work/srv_shift_fragment.txt" <<'EOF' || exit 2
import re, sys
learned, frag, out, edu_frag, edu_shift_frag, srv_shift_frag = sys.argv[1:7]
s = open(learned).read()
s = re.sub(r'# === Rules for type qcel_drv_t =+\n.*?(?=^# === Rules for type |\Z)', '', s, flags=re.S | re.M)
f = re.sub(r'^type qcel_drv_t;\n', '', open(frag).read(), flags=re.M)
if 'type qcel_drv_t;' not in s:
    f = 'type qcel_drv_t;\n' + f
# (MSI vectors are numbered as they are handed out: in the learn boot the edu driver is given the lowest free number, which is the
#  number simnpu's server takes when it runs. The policy therefore grants edu that number, and the probe asks for simnpu's SECOND
#  vector, which the policy does not. The numbers a policy names are those of the boot it was learned in.)
# The launcher experiment's type (o4_launch_t): what it needed, as learned, but with an interrupt grant that is a SUPERSET of every
# vector in play (the live ones of both devices): whatever it can attach beyond its own device's live vector is not the policy's doing.
def widen(m):
    body = m.group(0)
    body, n = re.subn(r'^([ \t]*)interrupt(:[0-9,\-]+)?[ \t]*$', r'\1interrupt:257-262', body, flags=re.M)
    if n == 0:
        body = re.sub(r'(self:ability \{\n)', r'\1    interrupt:257-262\n', body, count=1)
    return body
if not re.search(r'# === Rules for type o4_launch_t', s):
    print("SECURE launcher-experiment: FAIL (no rules learned for o4_launch_t)"); sys.exit(1)
s = re.sub(r'# === Rules for type o4_launch_t =+\n.*?(?=^# === Rules for type |\Z)', widen, s, flags=re.S | re.M)
# The second driver: what it was observed to use while learning, against what the launcher's planner grants it from its manifest.
# The planner's grant replaces the learned rules; every kind of ability it grants must have been used (nothing unused is granted).
m = re.search(r'# === Rules for type edu_drv_t =+\n(.*?)(?=^# === Rules for type |\Z)', s, flags=re.S | re.M)
if not m:
    print("SECURE edu-policy-grants-nothing-unused: FAIL (no rules learned for edu_drv_t)"); sys.exit(1)
names = lambda t: sorted({w.split(":")[0] for w in re.search(r'self:ability \{(.*?)\};', t, flags=re.S).group(1).split()})
used, granted = names(m.group(1)), names(open(edu_frag).read())
unused = [n for n in granted if n not in used]
print("SECURE info: edu_drv_t used while learning: " + " ".join(used))
print("SECURE info: edu_drv_t granted by its manifest: " + " ".join(granted))
print("SECURE edu-policy-grants-nothing-unused: %s" % ("FAIL (granted but never used: " + " ".join(unused) + ")" if unused else "PASS"))
if unused:
    sys.exit(1)
s = re.sub(r'# === Rules for type edu_drv_t =+\n.*?(?=^# === Rules for type |\Z)', '', s, flags=re.S | re.M)
ef = re.sub(r'^type edu_drv_t;\n', '', open(edu_frag).read(), flags=re.M)
if 'type edu_drv_t;' not in s:
    ef = 'type edu_drv_t;\n' + ef
f += '\n' + ef
# Policies regenerated for the shifted boot: the planner's grant from that boot's facts replaces what was learned for these types.
for t, fragfile in (("edu_shift_t", edu_shift_frag), ("srv_shift_t", srv_shift_frag)):
    if not re.search(r'# === Rules for type %s =' % t, s):
        print("SECURE shifted-policy: FAIL (no rules learned for %s)" % t); sys.exit(1)
    s = re.sub(r'# === Rules for type %s =+\n.*?(?=^# === Rules for type |\Z)' % t, '', s, flags=re.S | re.M)
    x = re.sub(r'^type %s;\n' % t, '', open(fragfile).read(), flags=re.M)
    if 'type %s;' % t not in s:
        x = 'type %s;\n' % t + x
    f += '\n' + x
# The launcher test names a type that must not exist. The learn boots create any type the first time something names it, so it is
# removed here, with whatever mentions it: the enforce boot has no such type.
s = re.sub(r'# === Rules for type no_such_t =+\n.*?(?=^# === Rules for type |\Z)', '', s, flags=re.S | re.M)
s = re.sub(r'(?<=[:,])no_such_t,|,no_such_t(?=\s|$)', '', s, flags=re.M)
s = '\n'.join(l for l in s.split('\n') if 'no_such_t' not in l)
# The daemon needs no way into another process: it finds processes by the world-readable name in /proc and owner of their
# directory, and schedules them with the scheduler calls. Whatever the learn run saw, it gets no cross-process memory read.
def strip(m):
    return re.sub(r'^[ \t]*xprocess_mem_read(:[0-9,\-]+)?[ \t]*\n', '', m.group(0), flags=re.M)
s = re.sub(r'# === Rules for type qcel_modes_t =+\n.*?(?=^# === Rules for type |\Z)', strip, s, flags=re.S | re.M)
open(out, 'w').write(s.rstrip() + '\n\n' + f)
EOF
# The daemon's own type, as learned: whatever it needed while running, and nothing it did not. Same-uid scheduling needed
# no special ability (G0/K4). Refuse any grant that would let it reach hardware or change identity.
python3 -I - "$work/policy.txt" <<'PY' || exit 2
import re, sys
s = open(sys.argv[1]).read()
m = re.search(r'# === Rules for type qcel_modes_t =+\n(.*?)(?=^# === Rules for type |\Z)', s, flags=re.S | re.M)
if not m:
    print("SECURE modes-policy-least-privilege: FAIL (no rules learned for qcel_modes_t)"); sys.exit(1)
body = m.group(1)
abil = re.search(r'allow qcel_modes_t self:ability \{(.*?)\};', body, flags=re.S)
names = sorted({w.split(":")[0] for w in abil.group(1).split()}) if abil else []
bad = [n for n in names if n in ("mem_phys", "interrupt", "io", "setuid", "setgid", "spawn_setuid", "spawn_setgid", "mem_peer", "mem_add", "mem_special", "reboot", "clockset")]
print("SECURE info: qcel_modes_t abilities in force: " + (" ".join(names) or "(none)"))
bad += [n for n in names if n.startswith("xprocess_")]       # no way into another process, at any range
print("SECURE modes-policy-least-privilege: %s" % ("FAIL (grants " + " ".join(bad) + ")" if bad else "PASS"))
sys.exit(1 if bad else 0)
PY
secpolcompile -o "$work/p.bin" "$work/policy.txt" || { echo "SECURE compose: FAIL (policy does not compile)"; exit 2; }
echo "facts: BAR0 $bar+$len, irqs ${irqs[*]}, slot $bus:$dev"

echo "== enforce (secure mode)"
export QNX_VM_DIR=$QCEL_VM_ROOT/qcel-secure
export EXTRA_IFS_DATA="$work/sd2"
"$root/image/m0/build.sh" --secpol=secure --policy="$work/policy.txt" >"$work/b2.log" 2>&1 || { echo "SECURE build-secure: FAIL"; tail "$work/b2.log"; exit 2; }
foreign_bar=0xfea00000          # edu's BAR0 in this machine
foreign_irq=$(( ${irqs[0]} - 1 ))
mapfile -t cmds < <(enforce_cmds "$bar" "$foreign_bar" "$foreign_irq")
out=$("$root/image/m0/session.sh" "${cmds[@]}" 2>&1 | tr -d '\r')
[ -n "${SECURE_GUEST_LOG:-}" ] && printf '%s\n' "$out" > "$SECURE_GUEST_LOG"   # the raw guest output, for diagnosing a failed check
printf '%s\n' "$out" | grep -E '^(SECURE|H5|LOG) '
fails=$(printf '%s\n' "$out" | grep -cE '^(SECURE|H5) .*: FAIL')
n=$(printf '%s\n' "$out" | grep -cE '^(SECURE [a-z0-9-]+|H5 (own|foreign)[a-z-]*): ')
[ "$n" -eq 23 ] || { reported=1; echo "SECURE harness: FAIL (got $n of 23 checks)"; printf '%s\n' "$out" | tail -25; exit 2; }
# Interrupt numbers follow allocation order, so a number a policy names can belong to another device in a later boot. What the
# guest measured while simnpu's server held its vectors, judged here.
printf '%s\n' "$out" | python3 -I -c '
import re, sys
f, raw = {}, {}
for line in sys.stdin:
    m = re.match(r"FINDING (\S+)\s*(.*)$", line.strip())
    if m: f[m.group(1)] = set(m.group(2).split()); raw[m.group(1)] = m.group(2)
need = ("server-live", "policy-alone", "widened-policy-alone", "launcher", "edu-live",
        "A-stale-rc", "A-stale-ran", "A-stale-msg", "A-fresh-rc", "A-fresh-pass", "A-child-type", "B-child-type", "A-badtype-rc", "A-badtype-ran", "A-badtype-msg", "A-badtype-diag", "ref-edu-type", "ref-launch-type", "ref-srv-type", "A-nostamp-rc", "A-nostamp-ran", "A-nostamp-msg", "B-nostamp-rc", "B-nostamp-ran", "B-nostamp-msg", "A-regen-pass", "A-regen-attached",
        "B-edu-live", "B-server-live", "B-stale-rc", "B-stale-ran", "B-stale-msg", "B-fresh-rc", "B-fresh-pass", "B-regen-pass", "B-regen-attached")
miss = [k for k in need if k not in f]
if miss:
    print("SECURE interrupt-shift: FAIL (no measurement for %s)" % " ".join(miss)); sys.exit(1)
fmt = lambda x: " ".join(sorted(x, key=int)) or "(none)"
# what the policy alone and the launcher leave open, measured while simnpu server held its vectors (findings, not checks)
print("SECURE info: simnpu server holds %s; the edu policy generated in the quiet boot can attach %s there, so a stale policy reaches another device (the widened type reaches %s)" % (fmt(f["server-live"]), fmt(f["policy-alone"]), fmt(f["widened-policy-alone"])))
print("SECURE info: through the launcher that widened type can attach %s; narrowing or denying the interrupt ability in either ability domain, per process, changes nothing for a typed process (the narrow-* lines): its right is the policy type\x27s alone, so the launcher checks the facts instead" % fmt(f["launcher"]))
for k in sorted(raw):
    if k.startswith("narrow-"): print("SECURE info: %s: call result then what could still be attached: %s" % (k, raw[k]))
bad = 0
def check(name, ok, why=""):
    global bad
    print("SECURE %s: %s%s" % (name, "PASS" if ok else "FAIL", " " + why if why and not ok else ""))
    bad += 0 if ok else 1
one = lambda k: next(iter(f[k])) if len(f[k]) == 1 else None
# the shifted boot, edu after the server: a stamp from the quiet boot is refused, a regenerated stamp and policy work
print("SECURE info: type id of the launched edu driver %s, of edu run under edu_drv_t %s, under the launcher type o4_launch_t %s; launched server %s, server run under qcel_drv_t %s" % (raw["A-child-type"], raw["ref-edu-type"], raw["ref-launch-type"], raw["B-child-type"], raw["ref-srv-type"]))
check("launcher-refuses-edu-with-a-stale-stamp", one("A-stale-rc") == "125" and one("A-stale-ran") == "0" and one("A-stale-msg") == "1", "rc %s, driver output lines %s" % (fmt(f["A-stale-rc"]), fmt(f["A-stale-ran"])))
check("launcher-starts-edu-with-the-regenerated-stamp", one("A-fresh-rc") == "0" and one("A-fresh-pass") == "1")
check("launched-edu-driver-runs-as-its-own-type-not-the-launchers", one("A-child-type") == one("ref-edu-type") and one("A-child-type") != one("ref-launch-type"), "type id %s; its own is %s, the launcher type %s" % (raw["A-child-type"], raw["ref-edu-type"], raw["ref-launch-type"]))
check("launched-server-runs-as-its-own-type-not-the-launchers", one("B-child-type") == one("ref-srv-type") and one("B-child-type") != one("ref-launch-type"), "type id %s; its own is %s, the launcher type %s" % (raw["B-child-type"], raw["ref-srv-type"], raw["ref-launch-type"]))
print("SECURE info: the launcher on a type that does not exist said: %s" % raw["A-badtype-diag"])
check("launcher-refuses-a-type-it-cannot-set", one("A-badtype-rc") == "125" and one("A-badtype-ran") == "0" and one("A-badtype-msg") == "1", "rc %s, driver lines %s" % (fmt(f["A-badtype-rc"]), fmt(f["A-badtype-ran"])))
check("launcher-refuses-edu-with-no-stamp-named", one("A-nostamp-rc") == "125" and one("A-nostamp-ran") == "0" and one("A-nostamp-msg") == "1", "rc %s, driver output lines %s" % (fmt(f["A-nostamp-rc"]), fmt(f["A-nostamp-ran"])))
check("launcher-refuses-the-server-with-no-stamp-named", one("B-nostamp-rc") == "125" and one("B-nostamp-ran") == "0" and one("B-nostamp-msg") == "1", "rc %s, driver output lines %s" % (fmt(f["B-nostamp-rc"]), fmt(f["B-nostamp-ran"])))
check("regenerated-edu-policy-works-in-the-shifted-boot", one("A-regen-pass") == "1")
check("typed-edu-driver-attaches-only-its-own-live-vector", f["A-regen-attached"] == f["edu-live"] and len(f["edu-live"]) == 1, "attachable %s, live %s" % (fmt(f["A-regen-attached"]), fmt(f["edu-live"])))
check("typed-edu-driver-cannot-attach-the-servers-vectors", not (f["A-regen-attached"] & f["server-live"]), "reachable %s" % fmt(f["A-regen-attached"] & f["server-live"]))
# the shifted boot the other way round, edu first, the server after: the same for qcel-server
check("launcher-refuses-the-server-with-a-stale-stamp", one("B-stale-rc") == "125" and one("B-stale-ran") == "0" and one("B-stale-msg") == "1", "rc %s, driver output lines %s" % (fmt(f["B-stale-rc"]), fmt(f["B-stale-ran"])))
check("launcher-starts-the-server-with-the-regenerated-stamp", one("B-fresh-rc") == "0" and one("B-fresh-pass") == "1")
check("regenerated-server-policy-works-in-the-shifted-boot", one("B-regen-pass") == "1")
check("typed-server-attaches-only-its-own-live-vectors", f["B-regen-attached"] == f["B-server-live"] and len(f["B-server-live"]) == 3, "attachable %s, live %s" % (fmt(f["B-regen-attached"]), fmt(f["B-server-live"])))
check("typed-server-cannot-attach-edus-vector", not (f["B-regen-attached"] & f["B-edu-live"]), "reachable %s" % fmt(f["B-regen-attached"] & f["B-edu-live"]))
sys.exit(1 if bad else 0)
' > "$work/shift.txt"; shift_rc=$?
cat "$work/shift.txt"
fails=$(( fails + $(grep -c '^SECURE .*: FAIL' "$work/shift.txt") ))
[ "$shift_rc" -ne 0 ] && [ "$(grep -c '^SECURE .*: FAIL' "$work/shift.txt")" -eq 0 ] && fails=$(( fails + 1 ))
reported=1; echo "SECURE result: $([ "$fails" -eq 0 ] && echo PASS || echo FAIL) ($fails failed)"
[ "$fails" -eq 0 ]
