#!/bin/ksh
# G13 on target: the daemon loads profile sets that are signed by the integrator's key and refuses everything else, keeps
# the last good set when it refuses, and never accepts a version it has already passed, even across restarts.
# The signed files come from tests/host/mksigned (throwaway key made for this run). Prints "GSIGNED <check>: PASS|FAIL".
IN=/dev/qcel/modes-in
M=/dev/qcel/mode
P=/dev/qcel/profiles/vision_t
fails=0
check() { name=$1; shift; if eval "$@" >/dev/null 2>&1; then echo "GSIGNED $name: PASS"; else echo "GSIGNED $name: FAIL"; fails=$((fails+1)); fi; }
st() { cat $M; }
reload() { echo "profiles reload" > $IN; }
install() { cp /proc/boot/$1 /tmp/profiles.signed; }
cycles() { cat $P 2>/dev/null | sed -n 's/^accel.max_job_cycles = //p'; }
start() { rm -f /tmp/gs.log; /proc/boot/qcel-modes --modes /proc/boot/g_signed.toml 2>/tmp/gs.log & dpid=$!; sleep 1; }
stopd() { kill $dpid 2>/dev/null; wait $dpid 2>/dev/null; sleep 1; }

rm -f /tmp/profiles.signed /tmp/profiles.version /tmp/profiles.version.tmp
start
check gs-starts-without-a-set "st | head -1 | grep -q '^mode=balanced' && st | grep -q 'profile set: none in force'"
echo lab > $M
install sp_unsigned; check gs-unsigned-refused "! reload && st | grep -q 'refused: the set has no valid signature trailer (unsigned' && [ -z \"\$(cycles)\" ]"
install sp_tampered; check gs-tampered-refused "! reload && st | grep -q 'signature does not verify' && [ -z \"\$(cycles)\" ]"
install sp_wrongkey; check gs-wrong-key-refused "! reload && st | grep -q 'signature does not verify' && [ -z \"\$(cycles)\" ]"
check gs-nothing-recorded-by-refusals "[ ! -e /tmp/profiles.version ]"

install sp_good1; check gs-good-set-loads "reload && st | grep -q 'profile set: version 1 in force (1 profiles)' && [ \"\$(cycles)\" = 400000 ]"
check gs-version-store-is-root-only "ls -l /tmp/profiles.version | grep -q '^-rw-------' && [ \"\$(cat /tmp/profiles.version | cut -d' ' -f1)\" = 1 ]"
check gs-identical-set-reloads-unchanged "reload && st | grep -q 'version 1 in force' && [ \"\$(cycles)\" = 400000 ] && [ \"\$(cat /tmp/profiles.version | cut -d' ' -f1)\" = 1 ]"
install sp_tampered; check gs-bad-set-keeps-the-last-good "! reload && [ \"\$(cycles)\" = 400000 ] && st | grep -q 'version 1 in force; last refusal'"
install sp_unsigned; check gs-unsigned-keeps-the-last-good "! reload && [ \"\$(cycles)\" = 400000 ]"
install sp_good3; check gs-newer-set-loads "reload && st | grep -q 'version 3 in force' && [ \"\$(cycles)\" = 500000 ]"
install sp_good3b; check gs-same-version-other-text-is-a-rollback "! reload && st | grep -q 'rollback' && [ \"\$(cycles)\" = 500000 ]"
install sp_good2; check gs-older-set-refused-after-a-newer-one "! reload && st | grep -q 'rollback' && [ \"\$(cycles)\" = 500000 ] && [ \"\$(cat /tmp/profiles.version | cut -d' ' -f1)\" = 3 ]"
check gs-other-uid-cannot-trigger-a-reload "! on -u 1000 ksh -c 'echo \"profiles reload\" > $IN'"

# the version store survives a restart: what was passed stays passed
install sp_good3
stopd
start
check gs-restart-reloads-the-set-in-force "st | grep -q 'profile set: version 3 in force' && echo lab > $M && [ \"\$(cycles)\" = 500000 ]"
install sp_good3b; check gs-restart-same-version-other-text-refused "! reload && st | grep -q 'rollback' && [ \"\$(cycles)\" = 500000 ]"
install sp_good2; check gs-restart-older-version-refused "! reload && st | grep -q 'rollback'"
install sp_good1; check gs-restart-oldest-version-refused "! reload"
check gs-store-unchanged-by-refusals "[ \"\$(cat /tmp/profiles.version | cut -d' ' -f1)\" = 3 ]"
stopd

# a damaged version store stops loading rather than being guessed at (fail closed), and is not repaired silently
echo "garbage" > /tmp/profiles.version
chmod 600 /tmp/profiles.version
install sp_good3
start
check gs-damaged-store-refuses "st | grep -q 'version store'"
stopd
rm -f /tmp/profiles.version

# a production daemon does not take profile tables from the mode file at all
cat > /tmp/gs_unsigned.toml <<'TOML'
[mode.lab]
accel.clk_div = 2
accel.queue_depth = 2
accel.max_job_cycles = 1_000_000
[profile.vision_t.lab]
accel.max_job_cycles = 5
TOML
check gs-production-refuses-file-profiles "! /proc/boot/qcel-modes-prod --modes /tmp/gs_unsigned.toml"

rm -f /tmp/profiles.signed /tmp/profiles.version /tmp/profiles.version.tmp /tmp/gs.log /tmp/gs_unsigned.toml
echo "GSIGNED result: $( [ $fails -eq 0 ] && echo PASS || echo FAIL ) ($fails failed)"
[ $fails -eq 0 ]
