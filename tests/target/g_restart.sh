#!/bin/ksh
# The qcel-modes daemon and a server that is restarted. The daemon must notice, retry boundedly and say so, reconnect, give the new server
# the configuration and profiles in force, and renew its thermal subscription; operator switches work again afterwards.
# Prints "GRESTART <check>: PASS|FAIL".
M=/dev/qcel/mode
fails=0
check() { name=$1; shift; if eval "$@" >/dev/null 2>&1; then echo "GRESTART $name: PASS"; else echo "GRESTART $name: FAIL"; fails=$((fails+1)); fi; }
st() { cat $M; }
cfg() { /proc/boot/g_ctl config; }
show() { echo "--- $1"; st; cfg; }

/proc/boot/qcel-server --manifest /proc/boot/m8_modes.manifest 2>/tmp/srv.log & spid=$!
waitfor /dev/qcel/0 10
/proc/boot/qcel-modes --modes /proc/boot/g_real.toml --server /dev/qcel/0 --tick-ms 100 2>/tmp/dmn.log & dpid=$!
waitfor $M 10
sleep 2
echo deadline-first > $M; sleep 1
show before-restart
check gx-mode-in-force-before "st | grep -q '^mode=deadline-first' && cfg | grep -q 'clk_div=1 queue_depth=1 max_job_cycles=500000 batch_window=0'"

# the server goes away and stays away for a moment: the daemon says so, once, and does not hang or exit
slay -f qcel-server; sleep 3
check gx-daemon-says-the-server-is-gone "grep -q 'is not answering' /tmp/dmn.log"
check gx-daemon-keeps-running-without-the-server "kill -0 $dpid"
check gx-the-retry-is-bounded-in-the-log "[ \$(grep -c 'is not answering' /tmp/dmn.log) -le 2 ]"

# the server comes back on its defaults
/proc/boot/qcel-server --manifest /proc/boot/m8_modes.manifest 2>/tmp/srv2.log & spid=$!
waitfor /dev/qcel/0 10
sleep 3
show after-restart
check gx-daemon-reconnected "grep -q 'reconnected to the server' /tmp/dmn.log"
check gx-new-server-has-the-mode-in-force "cfg | grep -q 'clk_div=1 queue_depth=1 max_job_cycles=500000 batch_window=0'"
check gx-profiles-pushed-again "grep -q 'after the server restart: configuration of mode deadline-first re-applied' /tmp/dmn.log && st | grep -q 'profiles: applied'"
echo balanced > $M; sleep 1
show operator-switch-after-restart
check gx-operator-switch-works-after-restart "st | grep -q '^mode=balanced' && cfg | grep -q 'clk_div=2 queue_depth=2 max_job_cycles=2000000 batch_window=1000000'"
# the thermal subscription was renewed on the new connection: heating the device reaches the daemon
echo deadline-first > $M; sleep 1   # the device only gets hot at the fast clock
/proc/boot/g_ctl heat > /tmp/heat.out 2>&1; cat /tmp/heat.out; sleep 3
check gx-thermal-subscription-renewed "grep -q 'reason thermal' /tmp/dmn.log"
check gx-daemon-still-up "kill -0 $dpid"

kill $dpid 2>/dev/null; sleep 1; slay -f qcel-server
echo "--- daemon log"; tail -25 /tmp/dmn.log
echo "GRESTART result: $( [ $fails -eq 0 ] && echo PASS || echo FAIL ) ($fails failed)"
[ $fails -eq 0 ]
