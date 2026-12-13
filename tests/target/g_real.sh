#!/bin/ksh
# The qcel-modes daemon against the REAL server (simnpu with thermal=on): an operator switch changes the device's
# configuration, a switch that would break a contract is refused and names it, a thermal-forced switch sheds work and
# marks the contract at risk, and the profile reaches the server. Prints "GREAL <check>: PASS|FAIL".
M=/dev/qcel/mode
fails=0
check() { name=$1; shift; if eval "$@" >/dev/null 2>&1; then echo "GREAL $name: PASS"; else echo "GREAL $name: FAIL"; fails=$((fails+1)); fi; }
st() { cat $M; }
cfg() { /proc/boot/g_ctl config; }
show() { echo "--- $1"; st; cfg; }

/proc/boot/qcel-server --manifest /proc/boot/m8_modes.manifest 2>/tmp/srv.log & spid=$!
waitfor /dev/qcel/0 10
/proc/boot/qcel-modes --modes /proc/boot/g_real.toml --server /dev/qcel/0 --tick-ms 100 2>/tmp/dmn.log & dpid=$!
waitfor $M 10
sleep 2
show start

check gr-daemon-connected-to-the-server "st | grep -q '^mode=balanced' && cfg | grep -q 'clk_div=2 queue_depth=2 max_job_cycles=2000000 batch_window=1000000'"
echo deadline-first > $M; sleep 1
show operator-switch
check gr-operator-switch-reaches-the-device "st | grep -q '^mode=deadline-first' && cfg | grep -q 'clk_div=1 queue_depth=1 max_job_cycles=500000 batch_window=0'"
check gr-profile-reaches-the-server "st | grep -q 'profiles: applied'"

/proc/boot/g_ctl contract ctl 20000000 3000000 200000 > /tmp/c.out 2>&1 & cpid=$!
sleep 1; cat /tmp/c.out
check gr-contract-registered "grep -q 'result=0' /tmp/c.out"

echo quiet > $M; sleep 1
show refused-switch
check gr-refused-switch-names-the-contract "st | grep -q 'ctl' && st | grep -q '^mode=deadline-first'"
check gr-refused-switch-left-the-device-alone "cfg | grep -q 'clk_div=1 queue_depth=1 max_job_cycles=500000'"

/proc/boot/g_ctl heat > /tmp/heat.out 2>&1; cat /tmp/heat.out
sleep 3
show thermal
# the device cools within a moment of the load ending, so the evidence is the daemon's log, not the state at this instant
check gr-thermal-forces-the-quiet-mode "grep -q 'mode deadline-first -> quiet (reason thermal)' /tmp/dmn.log"
check gr-forced-switch-sheds-best-effort-work "grep -q 'forced switch to quiet (thermal): contract ctl .*best-effort work shed' /tmp/dmn.log"
check gr-forced-switch-marks-the-contract-at-risk "grep -q 'forced switch to quiet (thermal) breaks a contract: contract ctl' /tmp/dmn.log"
check gr-mode-returns-when-the-device-cools "grep -q 'mode quiet -> deadline-first (reason operator)' /tmp/dmn.log && st | grep -q '^mode=deadline-first'"
check gr-daemon-still-up "kill -0 $dpid"

kill $cpid 2>/dev/null; kill $dpid 2>/dev/null; sleep 1; kill $spid 2>/dev/null
echo "--- daemon log"; cat /tmp/dmn.log | tail -20
echo "GREAL result: $( [ $fails -eq 0 ] && echo PASS || echo FAIL ) ($fails failed)"
[ $fails -eq 0 ]
