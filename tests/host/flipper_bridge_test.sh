#!/usr/bin/env bash
# The Flipper bridge's logic without a Flipper: transcripts of `input dump` (built from the firmware's documented output
# format, not recorded on hardware) are replayed through tools/flipper-bridge.ps1 and the lines it would send are compared.
# Runs the real script with Windows PowerShell 5.1 (powershell.exe, or pwsh) and is skipped when neither is installed.
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
ps=$(command -v powershell.exe || command -v pwsh || true)
[ -n "$ps" ] || { echo "flipper-bridge: skipped (no PowerShell here)"; exit 0; }
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
win() { if [[ $ps == *powershell.exe ]]; then wslpath -w "$1"; else echo "$1"; fi; }
script=$(win "$root/tools/flipper-bridge.ps1")
fails=0
run() {   # run INPUT OUT [args...]; prints the exit status
    local in=$1 out=$2 rc try; shift 2
    # Windows PowerShell now and then fails to start at all under load (its output file never appears); that is not the bridge's
    # behaviour, so one retry, only in that case. A run that started and produced a wrong result is never retried.
    for try in 1 2; do
        rm -f "$out"
        "$ps" -NoProfile -ExecutionPolicy Bypass -File "$script" -InputFile "$(win "$in")" -OutFile "$(win "$out")" "$@" >/dev/null 2>&1
        rc=$?
        [ -e "$out" ] && break
    done
    echo $rc
}
expect() {   # expect NAME ACTUAL_FILE EXPECTED_TEXT
    if [ "$(cat "$2")" == "$3" ]; then echo "flipper-bridge $1: PASS"; else echo "flipper-bridge $1: FAIL"; echo "--- got:"; cat "$2"; echo "--- want:"; printf '%s\n' "$3"; fails=$((fails+1)); fi
}
ok() { if [ "$2" == "0" ]; then echo "flipper-bridge $1: PASS"; else echo "flipper-bridge $1: FAIL"; fails=$((fails+1)); fi; }
bad() { if [ "$2" != "0" ]; then echo "flipper-bridge $1: PASS"; else echo "flipper-bridge $1: FAIL (accepted)"; fails=$((fails+1)); fi; }

crlf() { sed 's/$/\r/'; }
banner() { printf '\r\n\r\nWelcome to Flipper Zero Command Line Interface!\r\nRead the manual: https://docs.flipper.net/development/cli\r\n\r\n>: input dump\r\nPress CTRL+C to stop\r\n'; }

# 1. a press and release of OK, other keys and other event types ignored
{ banner; printf '%s\n' "key: Up type: Press" "key: Up type: Release" "key: OK type: Press" "key: OK type: Long" "key: OK type: Repeat" \
  "key: Back type: Press" "key: OK type: Release" "key: OK type: Short" | crlf; } > "$work/t1"
rc=$(run "$work/t1" "$work/o1"); ok "normal-run-exits-clean" "$rc"
expect "press-and-release" "$work/o1" $'STATE stopped\nSTATE carrying\nSTATE stopped'

# 2. still held at the end of the transcript: the bridge leaves the state off
{ banner; printf '%s\n' "key: OK type: Press" | crlf; } > "$work/t2"
run "$work/t2" "$work/o2" >/dev/null
expect "held-at-exit-is-cleared" "$work/o2" $'STATE stopped\nSTATE carrying\nSTATE stopped'

# 3. a different key, and different names
{ banner; printf '%s\n' "key: Left type: Press" "key: Left type: Release" | crlf; } > "$work/t3"
run "$work/t3" "$work/o3" -StateKey Left -OnState lifted -OffState idle >/dev/null
expect "other-key-and-names" "$work/o3" $'STATE idle\nSTATE lifted\nSTATE idle'

# 4. nothing that is not exactly an event line is believed; raw Flipper text is never forwarded
{ banner
  printf '%s\r\n' "key: OK type: Press extra" "KEY: OK type: Press" "key: Ok type: Press" "key:  OK type: Press" " key: OK type: Press" \
    "key: OK type: press" "key: OK type: Press;" "STATE hacked" "POWER mains" "key: OK type: Press$(printf '\t')" "key: Home type: Press"
  head -c 500 /dev/zero | tr '\0' 'x'; printf '\r\n'
  printf 'key: OK type: Press%s\r\n' "$(head -c 200 /dev/zero | tr '\0' ' ')"
  head -c 300 /dev/urandom | tr -d '\n'; printf '\r\n'
  printf 'key: OK type: Press\0\r\n'; } > "$work/t4"
run "$work/t4" "$work/o4" >/dev/null
expect "garbage-is-ignored" "$work/o4" "STATE stopped"

# 5. an overlong line is discarded as a whole: its tail cannot become an event
{ banner; printf 'xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx key: OK type: Press\r\n'; } > "$work/t5"
run "$work/t5" "$work/o5" >/dev/null
expect "overlong-line-tail-is-not-an-event" "$work/o5" "STATE stopped"

# 6. the same transcript in tiny chunks gives the same lines (line assembly across reads)
for c in 1 3 7; do
    run "$work/t1" "$work/o6" -TestChunk "$c" >/dev/null
    expect "chunks-of-$c" "$work/o6" $'STATE stopped\nSTATE carrying\nSTATE stopped'
done

# 7. bare LF endings work too
{ banner; printf '%s\n' "key: OK type: Press" "key: OK type: Release"; } | tr -d '\r' > "$work/t7"
run "$work/t7" "$work/o7" >/dev/null
expect "lf-endings" "$work/o7" $'STATE stopped\nSTATE carrying\nSTATE stopped'

# 8. a burst of presses and releases under a low rate limit: never a duplicate, never out of order, the last state wins
{ banner; for _ in $(seq 1 15); do printf '%s\n' "key: OK type: Press" "key: OK type: Release"; done | crlf; printf '%s\n' "key: OK type: Press" | crlf; } > "$work/t8"
run "$work/t8" "$work/o8" -MaxPerSecond 2 >/dev/null
alt=$(awk 'NR>1 && $0==prev {d++} {prev=$0} END{print d+0}' "$work/o8")
last=$(tail -1 "$work/o8"); n=$(wc -l < "$work/o8")
if [ "$alt" == 0 ] && [ "$last" == "STATE stopped" ] && [ "$n" -lt 34 ] && [ "$n" -ge 3 ] && grep -qx "STATE carrying" "$work/o8"; then
    echo "flipper-bridge rate-limit-coalesces-and-ends-off: PASS"
else echo "flipper-bridge rate-limit-coalesces-and-ends-off: FAIL"; cat "$work/o8"; fails=$((fails+1)); fi

# 9. arguments are checked before anything is opened
rc=$(run "$work/t1" "$work/o9" -OnState "Bad State"); bad "refuses-a-state-with-a-space" "$rc"
rc=$(run "$work/t1" "$work/o9" -OnState "x;y"); bad "refuses-a-state-with-punctuation" "$rc"
rc=$(run "$work/t1" "$work/o9" -OnState "$(printf 'a%.0s' $(seq 1 40))"); bad "refuses-an-overlong-state" "$rc"
rc=$(run "$work/t1" "$work/o9" -OnState same -OffState same); bad "refuses-equal-states" "$rc"
rc=$(run "$work/t1" "$work/o9" -StateKey Home); bad "refuses-an-unknown-key" "$rc"
"$ps" -NoProfile -ExecutionPolicy Bypass -File "$script" >/dev/null 2>&1; bad "needs-a-port-or-a-transcript" "$?"
"$ps" -NoProfile -ExecutionPolicy Bypass -File "$script" -Port 'COM5;calc' >/dev/null 2>&1; bad "refuses-a-strange-port-name" "$?"

echo "flipper-bridge result: $([ $fails -eq 0 ] && echo PASS || echo FAIL) ($fails failed)"
[ $fails -eq 0 ]
