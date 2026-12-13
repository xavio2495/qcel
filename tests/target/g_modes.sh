#!/bin/ksh
# On-target checks of the qcel-modes daemon. The daemon runs with manual ticks and its built-in fake server, so
# nothing here depends on elapsed time: dwell and rate limits are counted in "tick" lines.
# Prints "GMODES <check>: PASS|FAIL" lines and "GMODES result: PASS|FAIL".
M=/dev/qcel/mode
IN=/dev/qcel/modes-in
fails=0
check() { name=$1; shift; if eval "$@" >/dev/null 2>&1; then echo "GMODES $name: PASS"; else echo "GMODES $name: FAIL"; fails=$((fails+1)); fi; }
st() { cat $M; }
send() { echo "$1" > $IN; }
tick() { echo "tick $1" > $IN; }
# let the rate window pass, then the dwell time after anything that tick itself switched
settle() { tick 30; tick 5; }
seq() { st | sed -n '1s/.*since=\([0-9]*\).*/\1/p'; }

/proc/boot/qcel-modes --modes /proc/boot/g_modes.toml --manual-ticks --fake-server 2>/tmp/gm.log &
dpid=$!
sleep 1

check g6-initial-status "st | head -1 | grep -qx 'mode=balanced reason=operator since=0 refused=none'"
check g6-operator-write "echo quiet > $M && st | head -1 | grep -q 'mode=quiet reason=operator since=1'"
tick 5
check g6-write-with-newline "echo lab > $M && st | head -1 | grep -q 'mode=lab '"
tick 5
# strict parsing of writes: nothing malformed changes anything
before=$(seq)
check g6-rejects-unknown "! echo nonesuch > $M"
check g6-rejects-uppercase "! echo Quiet > $M"
check g6-rejects-space "! echo 'quiet extra' > $M"
check g6-rejects-empty "! echo '' > $M"
check g6-rejects-long "! echo '0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789' > $M"
check g6-nothing-changed "[ \"\$(seq)\" = \"$before\" ]"
check g6-modes-in-rejects-junk "! echo 'frobnicate 1' > $IN && ! echo 'thermal -5' > $IN && ! echo 'thermal 5 6' > $IN && ! echo 'hot 2' > $IN && ! echo 'power solar' > $IN"
# only the configured operator uid may write the mode node; the input node is root's
check g6-nonoperator-refused "! on -u 1000 ksh -c 'echo quiet > $M'"
check g6-nonroot-input-refused "! on -u 1000 ksh -c 'echo \"tick\" > $IN'"
check g6-anyone-can-read "on -u 1000 cat $M | head -1 | grep -q '^mode='"

# dwell: a request one tick after a switch is refused, and says why
tick 30
echo balanced > $M
check g9-dwell-refuses "! echo lab > $M && st | head -1 | grep -q 'refused=lab: held back'"
tick 3
check g9-dwell-then-allows "echo lab > $M && st | head -1 | grep -q 'mode=lab '"

# precedence: thermal > power > machine > operator. Non-forced changes wait out the dwell time and the rate limit (forced ones count toward it), so tick between them.
tick 30
echo balanced > $M
tick 25
echo lab > $M
tick 25
send "machine carrying"; check g7-machine-over-operator "st | head -1 | grep -q 'mode=deadline-first reason=machine'"
send "power battery";    check g7-power-over-machine "st | head -1 | grep -q 'mode=eco reason=power'"
send "hot 1";            check g7-thermal-over-power "st | head -1 | grep -q 'mode=quiet reason=thermal'"
tick 25
send "hot 0";            check g7-power-after-thermal "st | head -1 | grep -q 'mode=eco reason=power'"
tick 25
send "power mains";      check g7-machine-after-power "st | head -1 | grep -q 'mode=deadline-first reason=machine'"
tick 25
send "machine stopped";  check g7-operator-after-machine "st | head -1 | grep -q 'mode=lab reason=operator'"

# G9: a temperature trace oscillating around one threshold gives exactly one switch
tick 30
s0=$(seq)
i=0
while [ $i -lt 20 ]; do send "thermal 70500"; send "thermal 69500"; i=$((i+1)); done
check g9-oscillation-one-switch "[ \"\$(seq)\" = \"$((s0+1))\" ] && st | head -1 | grep -q 'mode=quiet reason=thermal'"
i=0
while [ $i -lt 20 ]; do send "thermal 60500"; send "thermal 59500"; i=$((i+1)); done
tick 10
send "thermal 59000"
check g9-exit-one-switch "[ \"\$(seq)\" = \"$((s0+2))\" ] && st | head -1 | grep -q 'mode=lab reason=operator'"

# G10: a forced switch cannot be refused and is never silent
tick 30
send "fake limit 600000"
send "hot 1"
check g10-forced-goes-ahead "st | head -1 | grep -q 'mode=quiet reason=thermal'"
check g10-shed-and-at-risk "st | grep -q 'fake-server: shed=2 at_risk=1'"
check g10-logged "grep -q 'breaks a contract' /tmp/gm.log && grep -q 'DEADLINE_AT_RISK' /tmp/gm.log"
send "hot 0"
tick 10
send "fake limit 0"
# an operator request that breaks a contract is refused, not forced
send "fake limit 600000"
tick 10
check g6-refused-by-admission "! echo balanced > $M && st | head -1 | grep -q 'refused=balanced: contract ctl-loop'"
send "fake limit 0"

# G3/G4: scheduling knobs per knob, and the CPU side, with the reason
/proc/boot/x2_confine_launch hold-threads >/dev/null 2>&1 &
tpid=$!
on -u 1234 /proc/boot/x2_confine_launch hold >/dev/null 2>&1 &
opid=$!
sleep 1
settle
echo lab-sporadic > $M
check g3-sporadic-applied "st | grep -q 'sched x2_confine_launch sporadic: applied'"
check g3-sporadic-in-effect "pidin -p x2_confine_launch | grep -q ' 30s '"
settle
echo lab > $M
check g3-priority-applied "st | grep -q 'sched x2_confine_launch priority: applied (prio 25'"
check g3-priority-in-effect "pidin -p x2_confine_launch | grep -q ' 25r '"
check g3-other-uid-process-not-managed "st | grep -q 'sched x2_confine_launch priority: applied (prio 25, 1 process)' && [ \"\$(pidin -p x2_confine_launch | grep -c ' 25r ')\" = 3 ]"
check g3-priority-reaches-every-thread "[ \"\$(pidin -p x2_confine_launch | grep -c ' 25r ')\" = 3 ]"
check g3-runmask-not-applied "st | grep -q 'sched x2_confine_launch runmask: not applied (runmask of another process cannot be changed)'"
check g4-cpu-not-applied "st | grep -q 'cpu: not applied (no dvfsmgr backend)'"
settle
echo lab-missing > $M
check g3-missing-process-reported "st | grep -q 'sched no_such_process: not applied (no process with that name is running, owned by uid 0)'"
kill $tpid 2>/dev/null
slay -f x2_confine_launch >/dev/null 2>&1

# G5: profiles by the caller's type (no policy here: the uid fallback key)
settle
echo lab > $M
check g5-own-profile "cat /dev/qcel/profile | grep -q 'type = uid_0' && cat /dev/qcel/profile | grep -q 'accel.max_job_cycles = 500000'"
check g5-profile-by-type-node "cat /dev/qcel/profiles/uid_0 | grep -q 'advice.variant = small'"
check g5-other-uid-has-none "on -u 1000 cat /dev/qcel/profile | grep -q 'no profile for this type in this mode'"
settle
echo balanced > $M
check g5-no-profile-in-other-mode "cat /dev/qcel/profile | grep -q 'no profile for this type'"

# G12: a machine-state line reaches the same input as a serial line would
settle
send "serial STATE carrying"
check g12-serial-state-switches "st | head -1 | grep -q 'mode=deadline-first reason=machine'"
tick 8
send "serial STATE stopped"
check g12-serial-state-clears "st | head -1 | grep -q 'mode=balanced reason=operator'"
s1=$(seq)
send "serial garbage line"; send "serial STATE Bad"
check g12-garbage-ignored "[ \"\$(seq)\" = \"$s1\" ]"

kill $dpid 2>/dev/null
wait $dpid 2>/dev/null

# The production daemon has no stand-in server and no way to be fed made-up readings, even by root.
check gprod-refuses-fake-server "! /proc/boot/qcel-modes-prod --fake-server"
check gprod-refuses-manual-ticks "! /proc/boot/qcel-modes-prod --manual-ticks"
/proc/boot/qcel-modes-prod --modes /proc/boot/g_prod.toml 2>/tmp/gp.log &
ppid=$!
sleep 1
check gprod-serves "st | head -1 | grep -q '^mode=balanced'"
check gprod-says-no-server "st | grep -q 'accel: not applied (no server connection'"
check gprod-refuses-fake-limit "! echo 'fake limit 5' > $IN"
check gprod-refuses-fake-fail "! echo 'fake fail-apply 1' > $IN"
check gprod-refuses-tick "! echo 'tick 5' > $IN"
check gprod-still-takes-real-inputs "echo 'machine carrying' > $IN"
kill $ppid 2>/dev/null
wait $ppid 2>/dev/null
check gprod-binary-has-no-stand-in "! strings /proc/boot/qcel-modes-prod | grep -q 'fake-server\|manual-ticks\|ctl-loop'"
echo "GMODES result: $( [ $fails -eq 0 ] && echo PASS || echo FAIL ) ($fails failed)"
[ $fails -eq 0 ]
