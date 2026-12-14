#!/bin/ksh
# The safety-case export from a real run: sign a tuner proposal, run the server through the mode scenario, capture its
# admission log, build the document with qcel-casefile and check it. Prints "N7 <check>: PASS|FAIL".
B=/proc/boot
T=/tmp/n7
ok() { if [ "$2" -eq 0 ]; then echo "N7 $1: PASS"; else echo "N7 $1: FAIL"; fail=1; fi; }
fail=0
mkdir -p $T
$B/qcel-sign genkey $T/k.pem && $B/qcel-sign pub $T/k.pem > $T/pub && \
  $B/qcel-tune --sim --mode lab --contract ctl:ctl_t:50:1000:700:2000 --clk 1,4 --depth 1,4 --max 50000,400000 --batch-ns 0,400000 2>/dev/null > $T/prof && \
  $B/qcel-sign sign $T/k.pem 3 $T/prof > $T/set
ok "profile-set-signed" $?
$B/qcel-server --manifest $B/m8_modes.manifest > /dev/null 2>&1 &
n=0; while [ ! -e /dev/qcel/0 ] && [ $n -lt 30 ]; do sleep 1; n=$((n+1)); done
$B/m8_modes > /dev/null
slog2info > $T/log 2>&1
slay -f qcel-server
$B/qcel-casefile --modes $B/g_modes.toml --signed $T/set --pubkey $T/pub --log $T/log --out $T/doc
ok "document-produced" $?
$B/qcel-casefile --check $T/doc > /dev/null
ok "document-checks" $?
for pat in '^seq [0-9]* contract accepted ctl-loop' '^seq [0-9]* contract refused too-tight' '^seq [0-9]* admit refused' \
           '^seq [0-9]* configuration [0-9]* in force' '^seq [0-9]* shed 8' '^seq [0-9]* at-risk' 'profile type ctl_t mode lab' \
           '^signed profile set version: 3 '; do
  grep -q "$pat" $T/doc
  ok "has: $pat" $?
done
# unverified input is refused: another key
$B/qcel-sign genkey $T/k2.pem && $B/qcel-sign pub $T/k2.pem > $T/pub2
$B/qcel-casefile --modes $B/g_modes.toml --signed $T/set --pubkey $T/pub2 --log $T/log --out $T/doc2 2>/dev/null
[ $? -ne 0 ] && [ ! -e $T/doc2 ]
ok "wrong-key-refused" $?
if [ $fail -eq 0 ]; then echo "N7 result: PASS"; else echo "N7 result: FAIL"; fi
exit $fail
