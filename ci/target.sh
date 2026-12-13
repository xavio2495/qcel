#!/usr/bin/env bash
# On-target regression suite (T3): builds the guest image with every target test and the server,
# boots it once on QEMU q35 + intel-iommu with both the edu and simnpu devices, and runs each check.
# Needs the QNX SDP (so it is never part of public CI) and a simnpu-enabled QEMU.
#   ci/target.sh                 run everything
#   QEMU_SIMNPU=/path ci/target.sh
# Wrap it: heavy <who> target-suite -- ci/target.sh
# Prints one "TARGET <check>: PASS|FAIL" line per check and exits 0 only if all pass.
set -uo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
. "$root/image/m0/env.sh"
need_simnpu_qemu
export QNX_VM_DIR=${QNX_VM_DIR:-$QCEL_VM_ROOT/qcel-target}
export QEMU_BIN=$QEMU_SIMNPU
export QEMU_EXTRA="-device simnpu,fault-inject=on,thermal=on"
[ -x "$QEMU_BIN" ] || { echo "TARGET setup: FAIL no simnpu QEMU at $QEMU_BIN"; exit 2; }
log=$(mktemp)
trap 'rm -f "$log"' EXIT

# Signed profile sets for the daemon test, made now with a throwaway key (never stored)
sp_dir=$(mktemp -d)
trap 'rm -f "$log"; rm -rf "$sp_dir"' EXIT
make -s -C "$root" build/mksigned >"$log" 2>&1 && "$root/build/mksigned" "$sp_dir" || { echo "TARGET signed-sets: FAIL"; tail -5 "$log"; exit 2; }
export EXTRA_IFS_DATA=$sp_dir
"$root/image/m0/build.sh" >"$log" 2>&1 || { echo "TARGET image-build: FAIL"; tail -20 "$log"; exit 2; }

# Each check is a shell command on the guest whose exit status decides PASS or FAIL. Tests that
# need the server start it first; the server is stopped between groups so checks stay independent.
checks=(
  "k0-smmu-confinement|/proc/boot/k0_smmu_edu"
  "k1-msi-delivery|/proc/boot/k1_msi_edu"
  "k2-held-spawn-confinement|/proc/boot/k2_confine_edu"
  "m2-selftest-10000|/proc/boot/qcel-server --selftest 10000 | grep -q '^SELFTEST PASS'"
  "m2-devctl|/proc/boot/qcel-server & w; /proc/boot/m2_devctl; rc=\$?; slay -f qcel-server; exit \$rc"
  "m3-example-client|/proc/boot/qcel-server & w; /proc/boot/m3_example; rc=\$?; slay -f qcel-server; exit \$rc"
  "s2-blocked-waiter-answered-by-cancel-and-by-timeout|/proc/boot/qcel-server & w; /proc/boot/s2_waiter | tee /tmp/s2.out | grep -q '^S2 result: PASS'; rc=\$?; cat /tmp/s2.out; slay -f qcel-server; exit \$rc"
  "m3-negative-and-lifecycle|/proc/boot/qcel-server & w; /proc/boot/m3_misc; rc=\$?; slay -f qcel-server; exit \$rc"
  "d2-no-lost-interrupt-10000-single|/proc/boot/qcel-server & w; /proc/boot/m3_load 10000 10 1 wait single; rc=\$?; slay -f qcel-server; exit \$rc"
  "m3-two-clients-10000-each|/proc/boot/qcel-server & w; /proc/boot/m3_load 10000 10 8 wait one & p=\$!; /proc/boot/m3_load 10000 10 8 wait two; r1=\$?; wait \$p; r2=\$?; slay -f qcel-server; exit \$((r1|r2))"
  "d5-pulse-exactly-once-10000|/proc/boot/qcel-server & w; /proc/boot/m3_load 10000 20 8 pulse pulse; rc=\$?; slay -f qcel-server; exit \$rc"
  "a1-abi-1.0-client-against-current-server|/proc/boot/qcel-server & w; /proc/boot/m6_abi0; rc=\$?; slay -f qcel-server; exit \$rc"
  "a3-every-typed-status-produced|/proc/boot/qcel-server & w; /proc/boot/m6_errors; rc=\$?; slay -f qcel-server; exit \$rc"
  "h1-h2-watchdog-reset-and-bad-completion|/proc/boot/qcel-server & w; /proc/boot/m6_watchdog; rc=\$?; slay -f qcel-server; exit \$rc"
  "a4-qcel-ctl-counts|/proc/boot/qcel-server & w; /proc/boot/m3_example; /proc/boot/qcel-ctl stats | grep -Eq '^jobs done [1-9]'; rc=\$?; slay -f qcel-server; exit \$rc"
  "m6-rogue-software-refusals|/proc/boot/qcel-server & w; /proc/boot/rogue-client refusals; rc=\$?; slay -f qcel-server; exit \$rc"
  "m6-rogue-dma-contained-strict|/proc/boot/qcel-server --manifest /proc/boot/m4_strict.manifest & w; /proc/boot/rogue-client dma; rc=\$?; slay -f qcel-server; exit \$rc"
  "x8-open-contexts-device-reaches-victim|/proc/boot/qcel-server & w; /proc/boot/rogue-client dma open; rc=\$?; slay -f qcel-server; exit \$rc"
  "x4-startup-selftest-blocks-stray-write|/proc/boot/qcel-server 2>/tmp/m4.log & n=0; until grep -q 'self-test: passed' /tmp/m4.log || [ \$n -ge 30 ]; do sleep 1; n=\$((n+1)); done; slay -f qcel-server; grep -q 'self-test: passed (stray write blocked and reported)' /tmp/m4.log"
  "h3-dma-escape-20-open-contexts|/proc/boot/qcel-server & w; /proc/boot/rogue-client escape 20; rc=\$?; slay -f qcel-server; exit \$rc"
  "h3-honest-client-unharmed-by-concurrent-escape|/proc/boot/qcel-server & w; /proc/boot/prio-client 20 20000 & p=\$!; /proc/boot/rogue-client escape 20; r1=\$?; wait \$p; r2=\$?; slay -f qcel-server; exit \$((r1|r2))"
  "h3-dma-escape-20-strict|/proc/boot/qcel-server --manifest /proc/boot/m4_strict.manifest & w; /proc/boot/rogue-client escape 20; rc=\$?; slay -f qcel-server; exit \$rc"
  "h3-stress-3x50-no-honest-kill-open-contexts|/proc/boot/qcel-server & w; /proc/boot/rogue-client stress 50; rc=\$?; slay -f qcel-server; exit \$rc"
  "h3-stress-3x50-no-honest-kill-strict|/proc/boot/qcel-server --manifest /proc/boot/m4_strict.manifest & w; /proc/boot/rogue-client stress 50; rc=\$?; slay -f qcel-server; exit \$rc"
  "x5-iommu-fault-without-dma-error-kills-nobody|/proc/boot/qcel-server 2>/tmp/m4p.log & w; /proc/boot/rogue-client fakefault; rc=\$?; slay -f qcel-server; [ \$rc -eq 0 ] && grep -q 'unattributed DMA fault at 0x1234000' /tmp/m4p.log"
  "s3-one-process-cannot-take-every-table-slot|/proc/boot/qcel-server --manifest /proc/boot/m8_modes.manifest & w; /proc/boot/s3_limits | tee /tmp/s3.out | grep -q '^S3 result: PASS'; rc=\$?; cat /tmp/s3.out; slay -f qcel-server; exit \$rc"
  "s4-import-holds-no-lock-and-a-vanished-importer-leaves-nothing|/proc/boot/qcel-server --manifest /proc/boot/m8_modes.manifest & w; /proc/boot/s4_import | tee /tmp/s4.out | grep -q '^S4 result: PASS'; rc=\$?; cat /tmp/s4.out; slay -f qcel-server; exit \$rc"
  "x4-confine-none-runs-with-loud-warning|/proc/boot/qcel-server --manifest /proc/boot/m4_none.manifest --selftest 2000 2>/tmp/m4n.log | grep -q '^SELFTEST PASS' && grep -q 'NOT confined' /tmp/m4n.log"
  "x8-strict-selftest-10000|/proc/boot/qcel-server --manifest /proc/boot/m4_strict.manifest --selftest 10000 | grep -q '^SELFTEST PASS'"
  "m6-prio-client-counts|/proc/boot/qcel-server & w; /proc/boot/prio-client 10 5000 8 & p=\$!; /proc/boot/prio-client 40 5000 8; r1=\$?; wait \$p; r2=\$?; slay -f qcel-server; exit \$((r1|r2))"
  "h4-restart-under-slm-lost-jobs-counted|/proc/boot/slm -b 1 /proc/boot/qcel.slm.xml & sp=\$!; /proc/boot/m7_restart; rc=\$?; slay -f slm; slay -f qcel-server; exit \$rc"
  "h6-devctl-fuzz-100000-production-build|/proc/boot/qcel-server-prod & w; /proc/boot/m7_fuzz 100000; rc=\$?; slay -f qcel-server-prod; exit \$rc"
  "h6-devctl-fuzz-100000-as-controller-production-build|/proc/boot/qcel-server-prod --manifest /proc/boot/m8_modes.manifest & w; /proc/boot/m7_fuzz 100000 7 controller; rc=\$?; slay -f qcel-server-prod; exit \$rc"
  "h6-devctl-fuzz-100000-as-other-uid-production-build|/proc/boot/qcel-server-prod --manifest /proc/boot/m8_modes.manifest & w; on -u 1234 /proc/boot/m7_fuzz 100000 5; rc=\$?; slay -f qcel-server-prod; exit \$rc"
  "irq-storm-bounded-and-counted|/proc/boot/qcel-server & w; /proc/boot/m7_storm; rc=\$?; slay -f qcel-server; exit \$rc"
  "h7-handle-replay-and-guess-refused|/proc/boot/qcel-server & w; /proc/boot/m7_replay; rc=\$?; slay -f qcel-server; exit \$rc"
  "h7-shm-handle-facts|/proc/boot/m7_handles"
  "m8-knobs-contracts-shed-subscriptions|/proc/boot/qcel-server --manifest /proc/boot/m8_modes.manifest & w; /proc/boot/m8_modes; rc=\$?; slay -f qcel-server; exit \$rc"
  "m8-controller-only|/proc/boot/qcel-server --manifest /proc/boot/m8_modes.manifest & w; on -u 1234 /proc/boot/m8_modes eperm; rc=\$?; slay -f qcel-server; exit \$rc"
  "m8-no-contract-flood-cannot-starve-a-contract-holder|/proc/boot/qcel-server --manifest /proc/boot/m8_modes.manifest & w; /proc/boot/m8_starve | tee /tmp/st.out | grep -q '^STARVE result: PASS'; rc=\$?; slay -f qcel-server; exit \$rc"
  "m8-wall-clock-step-does-not-stall-the-queue|/proc/boot/qcel-server --manifest /proc/boot/m8_modes.manifest & w; /proc/boot/m8_clock | tee /tmp/clk.out | grep -q 'CLOCK job-finishes-after-the-wall-clock-steps-back: PASS'; rc=\$?; slay -f qcel-server; exit \$rc"
  "m8-thermal-pulse-per-edge|/proc/boot/qcel-server --manifest /proc/boot/m8_modes.manifest & w; /proc/boot/m8_thermal; rc=\$?; slay -f qcel-server; exit \$rc"
  "b8-tuner-finds-planted-optimum-on-device|/proc/boot/qcel-server --manifest /proc/boot/m8_modes.manifest & w; /proc/boot/qcel-tune --device --mode lab --pref cool --contract ctl:ctl_t:50:1000:700:2000 --clk 1,2,4 --depth 1,2,4 --max 50000,100000,200000,400000 --batch-ns 0,100000,400000 2>/tmp/t.err >/tmp/t.out; grep -q 'clk_div 4, queue_depth 1' /tmp/t.err && grep -q 'max_job_cycles = 50000' /tmp/t.out && grep -q 'batch_window = \"400000ns\"' /tmp/t.out && grep -q ' 0 deadline misses' /tmp/t.err; rc=\$?; slay -f qcel-server; exit \$rc"
  "n7-casefile-from-a-real-run|ksh /proc/boot/n7_casefile.sh | tee /tmp/n7.out | grep -q '^N7 result: PASS'"
  "n5-asio-n-jobs-n-completions-once|/proc/boot/qcel-server & w; /proc/boot/n5_asio > /tmp/n5.out 2>&1; rc=\$?; cat /tmp/n5.out; echo \"n5_asio exit status \$rc\"; slay -f qcel-server; [ \$rc -eq 0 ] && grep -q '^N5 asio: PASS' /tmp/n5.out"
  "n9-shared-gemm-device-two-threads-never-swap-results|/proc/boot/qcel-server --manifest /proc/boot/m8_modes.manifest & w; /proc/boot/n9_gemm_threads | tee /tmp/n9.out | grep -q '^N9 gemm threads: PASS'; rc=\$?; slay -f qcel-server; exit \$rc"
  "n3-ggml-toy-model-matmuls-offloaded|/proc/boot/qcel-server --manifest /proc/boot/m8_modes.manifest & w; /proc/boot/n3_ggml | tee /tmp/n3.out | grep -q '^N3 ggml: PASS'; rc=\$?; slay -f qcel-server; exit \$rc"
  "n1-tflite-toy-model-fc-offloaded|/proc/boot/qcel-server --manifest /proc/boot/m8_modes.manifest & w; /proc/boot/n1_tflite | tee /tmp/n1.out | grep -q '^N1 tflite: PASS'; rc=\$?; slay -f qcel-server; exit \$rc"
  "n2-ort-toy-model-matmulinteger-offloaded|/proc/boot/qcel-server --manifest /proc/boot/m8_modes.manifest & w; /proc/boot/n2_ort | tee /tmp/n2.out | grep -q '^N2 ort: PASS'; rc=\$?; slay -f qcel-server; exit \$rc"
  "m5-priority-10-vs-40-bound|/proc/boot/qcel-server & w; /proc/boot/m3_load 10000 10 8 wait low & p=\$!; /proc/boot/m3_load 10000 40 8 wait high; r1=\$?; wait \$p; r2=\$?; slay -f qcel-server; exit \$((r1|r2))"
  "x2-msi-vectors-stable|/proc/boot/x2_msi_stability detach"
  "x2-ranges-single-call|/proc/boot/x2_ranges"
  "x2-stamps-written-from-the-live-facts|ksh /proc/boot/mkstamps.sh /tmp/x2stamps x2_edu x2_simnpu"
  "x2-confined-probe|/proc/boot/qcel-confine /tmp/x2stamps/x2_edu.manifest -- /proc/boot/x2_confine_launch probe"
  "x2-exit-status|/proc/boot/qcel-confine /tmp/x2stamps/x2_edu.manifest -- /proc/boot/x2_confine_launch exit 7; [ \$? -eq 7 ]"
  "x2-sigterm-forwarded|/proc/boot/qcel-confine /tmp/x2stamps/x2_edu.manifest -- /proc/boot/x2_confine_launch wait & l=\$!; sleep 2; kill -TERM \$l; wait \$l; [ \$? -eq 143 ]"
  "x2-refuses-bad-manifest|/proc/boot/qcel-confine /proc/boot/none.manifest -- /proc/boot/x2_confine_launch exit 0; [ \$? -eq 125 ]"
  "o4-launcher-refuses-when-the-facts-moved|ksh /proc/boot/o4_stamp.sh | tee /tmp/o4s.out | grep -q '^STAMP result: PASS'"
  "o4-second-driver-under-qcel-confine|ksh /proc/boot/o4_edu.sh | tee /tmp/o4.out | grep -q '^O4 result: PASS'"
  "x2-confined-server-selftest|/proc/boot/qcel-confine /tmp/x2stamps/x2_simnpu.manifest -- /proc/boot/qcel-server --manifest /proc/boot/x2_simnpu.manifest --selftest 10000 | grep -q '^SELFTEST PASS'"
  "x2-confined-server-devctl|/proc/boot/qcel-confine /tmp/x2stamps/x2_simnpu.manifest -- /proc/boot/qcel-server --manifest /proc/boot/x2_simnpu.manifest & w; /proc/boot/m2_devctl; rc=\$?; slay -f qcel-server; exit \$rc"
  "g-modes-daemon|ksh /proc/boot/g_modes.sh | tee /tmp/gm.out | grep -q '^GMODES result: PASS'"
  "g12-modes-daemon-reconnects-after-a-server-restart|ksh /proc/boot/g_restart.sh | tee /tmp/grst.out | grep -q '^GRESTART result: PASS'"
  "g-modes-real-server|ksh /proc/boot/g_real.sh | tee /tmp/greal.out | grep -q '^GREAL result: PASS'"
  "g13-signed-profiles|ksh /proc/boot/g_signed.sh | tee /tmp/gsig.out | grep -q '^GSIGNED result: PASS'"
)
# w: wait (bounded) for the server's device node; defined once in the console shell the checks run in
cmds=('w() { n=0; while [ ! -e /dev/qcel/0 ] && [ $n -lt 30 ]; do sleep 1; n=$((n+1)); done; }')
for c in "${checks[@]}"; do
  name=${c%%|*}; cmd=${c#*|}
  # The guest console drops commands much over 1 KB and the session dies with it; longer checks belong in a
  # script in the image. Refuse up front with the check's name instead of losing the rest of the run.
  if [ ${#cmd} -gt 900 ]; then echo "TARGET harness: FAIL (check $name is ${#cmd} characters; move it into a script)"; exit 2; fi
  # A subshell per check, so a failing check cannot take the console session down with it.
  # xfail-* checks are known to fail until the work they wait for lands: XFAIL is fine, XPASS means flip them
  if [[ $name == xfail-* ]]; then
    cmds+=("( $cmd ) >/dev/null 2>&1; echo \"TARGET $name: \$( [ \$? -eq 0 ] && echo XPASS || echo XFAIL )\"")
  else
    # Every check starts clean: no driver or daemon left over from an earlier check, /dev/qcel/0 free.
  clean='slay -f qcel-server qcel-server-prod qcel-modes qcel-confine edu-drv >/dev/null 2>&1; n=0; while [ -e /dev/qcel/0 ] && [ $n -lt 10 ]; do sleep 1; n=$((n+1)); done'
  # A failing check shows its FAIL and result lines (wherever they are), then its last lines, so an intermittent failure leaves evidence.
  cmds+=("$clean; ( $cmd ) >/tmp/chk.out 2>&1; r=\$?; echo \"TARGET $name: \$( [ \$r -eq 0 ] && echo PASS || echo FAIL )\"; [ \$r -eq 0 ] || { grep -E 'FAIL|result' /tmp/chk.out; tail -15 /tmp/chk.out; }")
  fi
done

out=$("$root/image/m0/session.sh" --timeout 900 "${cmds[@]}" 2>&1)
status=$?
printf '%s\n' "$out" | grep -E '^TARGET '
if printf '%s\n' "$out" | grep -qE '^TARGET .*: FAIL'; then
  mkdir -p "$root/build"; printf '%s\n' "$out" > "$root/build/target-last-fail.log"
  echo "TARGET failure output: $root/build/target-last-fail.log"
fi
fails=$(printf '%s\n' "$out" | grep -cE '^TARGET .*: (FAIL|XPASS)')
total=$(printf '%s\n' "$out" | grep -c '^TARGET ')
if [ "$status" -eq 2 ] || [ "$total" -ne "${#checks[@]}" ]; then
  echo "TARGET harness: FAIL (ran $total of ${#checks[@]} checks)"; exit 2
fi
echo "TARGET result: $([ "$fails" -eq 0 ] && echo PASS || echo FAIL) ($fails of $total failed)"
[ "$fails" -eq 0 ]
