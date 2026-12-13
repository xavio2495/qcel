#!/usr/bin/env bash
# The Mac Flipper bridge without a Mac or a Flipper: transcripts of `input dump` (the firmware's documented format) go
# through tools/flipper-bridge-mac.sh and tools/flipper-relay.sh, hostile lines go straight at the relay, and the ssh
# path runs through a stand-in ssh that executes the streamed script here. The awk filter runs under gawk and mawk;
# macOS's own awk cannot be run here.
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
relay=$root/tools/flipper-relay.sh mac=$root/tools/flipper-bridge-mac.sh
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fails=0
expect() {   # expect NAME ACTUAL_FILE EXPECTED_TEXT
    if [ "$(cat "$2" 2>/dev/null)" == "$3" ]; then echo "flipper-mac $1: PASS"
    else echo "flipper-mac $1: FAIL"; echo "--- got:"; cat "$2" 2>/dev/null; echo "--- want:"; printf '%s\n' "$3"; fails=$((fails+1)); fi
}
refused() { if [ "$2" -ne 0 ]; then echo "flipper-mac $1: PASS"; else echo "flipper-mac $1: FAIL (accepted)"; fails=$((fails+1)); fi; }
crlf() { sed 's/$/\r/'; }
banner() { printf '\r\n\r\nWelcome to Flipper Zero Command Line Interface!\r\n\r\n>: input dump\r\nPress CTRL+C to stop\r\n'; }
pace() { while IFS= read -r l; do printf '%s\n' "$l"; sleep 0.1; done; }   # events as a hand makes them, not all at once
# The Mac script's lines, paced, through the relay (the --local path is exercised by the burst below).
local_run() { local in=$1 out=$2; shift 2; rm -f "$out"; sh "$mac" --input-file "$in" "$@" | pace | "$relay" --stdin --out-file "$out" --max-per-second 50 "$@" 2>/dev/null; }
press=$'STATE stopped\nSTATE carrying\nSTATE stopped'

{ banner; printf '%s\n' "key: Up type: Press" "key: Up type: Release" "key: OK type: Press" "key: OK type: Long" \
    "key: OK type: Repeat" "key: OK type: Release" "key: OK type: Short" | crlf; } > "$work/t1"
local_run "$work/t1" "$work/o1"; expect "press-and-release" "$work/o1" "$press"

{ banner; printf '%s\n' "key: OK type: Press" | crlf; } > "$work/t2"
local_run "$work/t2" "$work/o2"; expect "held-at-exit-is-cleared" "$work/o2" "$press"

{ banner; printf '%s\n' "key: Left type: Press" "key: Left type: Release" | crlf; } > "$work/t3"
local_run "$work/t3" "$work/o3" --key Left --on lifted --off idle; expect "other-key-and-names" "$work/o3" $'STATE idle\nSTATE lifted\nSTATE idle'

{ banner
  printf '%s\r\n' "key: OK type: Press extra" "KEY: OK type: Press" "key: Ok type: Press" "key:  OK type: Press" " key: OK type: Press" \
    "key: OK type: press" "key: OK type: Press;" "STATE hacked" "STATE carrying" "key: OK type: Press$(printf '\t')" "key: Home type: Press"
  head -c 500 /dev/zero | tr '\0' 'x'; printf '\r\n'
  printf 'key: OK type: Press%s\r\n' "$(head -c 200 /dev/zero | tr '\0' ' ')"
  head -c 300 /dev/urandom | tr -d '\n'; printf '\r\n'; } > "$work/t4"
for a in gawk mawk; do
    command -v $a >/dev/null || { echo "flipper-mac garbage-under-$a: skipped (no $a)"; continue; }
    mkdir -p "$work/$a"; ln -sf "$(command -v $a)" "$work/$a/awk"
    PATH=$work/$a:$PATH local_run "$work/t4" "$work/o4"; expect "garbage-is-ignored-under-$a" "$work/o4" "STATE stopped"
done

{ banner; printf '%s\n' "key: OK type: Press" "key: OK type: Release"; } | tr -d '\r' > "$work/t5"
local_run "$work/t5" "$work/o5"; expect "lf-endings" "$work/o5" "$press"

# A burst under a low rate: never a duplicate, never out of order, coalesced, and the last state wins.
{ banner; for _ in $(seq 1 15); do printf '%s\n' "key: OK type: Press" "key: OK type: Release"; done | crlf
  printf '%s\n' "key: OK type: Press" | crlf; } > "$work/t6"
rm -f "$work/o6"; "$relay" --local --input-file "$work/t6" --out-file "$work/o6" --max-per-second 2 2>/dev/null
dup=$(awk 'NR>1 && $0==prev {d++} {prev=$0} END{print d+0}' "$work/o6"); n=$(wc -l < "$work/o6")
if [ "$dup" == 0 ] && [ "$(tail -1 "$work/o6")" == "STATE stopped" ] && [ "$n" -lt 10 ] && [ "$n" -ge 1 ]; then echo "flipper-mac rate-limit-coalesces-and-ends-off: PASS"
else echo "flipper-mac rate-limit-coalesces-and-ends-off: FAIL"; cat "$work/o6"; fails=$((fails+1)); fi

# The relay does not trust the Mac: only the two exact lines pass, whatever arrives. Spaced out so that a line wrongly
# accepted is sent, not merged away by the rate limit (bash read is not used here: it would drop the NUL bytes itself).
hostile() {
    local l
    for l in "STATE hacked" "STATE carrying extra" " STATE carrying" "STATE  carrying" "state carrying" "POWER mains" "STATE carrying;reboot"; do
        printf '%s\n' "$l"; sleep 0.1; done
    printf 'STATE carrying\r\n'; sleep 0.1; printf 'STATE carrying\0\n'; sleep 0.1; printf '\0STATE carrying\n'; sleep 0.1
    head -c 100000 /dev/zero | tr '\0' 'x'; printf 'STATE carrying\n'; sleep 0.1
    head -c 2000 /dev/urandom | tr -d '\n'; printf '\n'; sleep 0.1
}
rm -f "$work/o7"; hostile | "$relay" --stdin --out-file "$work/o7" --max-per-second 50 2>/dev/null
expect "relay-refuses-everything-but-its-two-lines" "$work/o7" "STATE stopped"

printf 'STATE carrying\nSTATE stopped\nSTATE carrying\n' > "$work/h2"
rm -f "$work/o8"; pace < "$work/h2" | "$relay" --stdin --out-file "$work/o8" --max-per-second 50 2>/dev/null
expect "relay-link-end-leaves-the-state-off" "$work/o8" $'STATE stopped\nSTATE carrying\nSTATE stopped\nSTATE carrying\nSTATE stopped'

# A valid line split across a pause still counts (the ssh link can deliver it in pieces).
rm -f "$work/o9"; { printf 'STATE carr'; sleep 0.5; printf 'ying\n'; sleep 0.3; } | "$relay" --stdin --out-file "$work/o9" --max-per-second 50 2>/dev/null
expect "relay-joins-a-line-split-by-a-pause" "$work/o9" "$press"

# The ssh path: a stand-in ssh checks the options it was given and runs the streamed script here.
cat > "$work/ssh" <<'EOF'
#!/usr/bin/env bash
opts="$*"
for o in "-o BatchMode=yes" "-o StrictHostKeyChecking=yes" "-T"; do [[ $opts == *"$o"* ]] || { echo "missing $o" >&2; exit 9; }; done
while [ $# -gt 0 ] && [ "$1" != sh ]; do shift; done; shift 2; shift   # drop "sh -s --"
args=(); while [ $# -gt 0 ]; do [ "$1" = --port ] && { shift 2; continue; }; args+=("$1"); shift; done
script=$(mktemp); cat > "$script"; sh "$script" --input-file "$FLIPPER_TRANSCRIPT" "${args[@]}" | while IFS= read -r l; do echo "$l"; sleep 0.1; done
rc=${PIPESTATUS[0]}; rm -f "$script"; exit $rc
EOF
chmod +x "$work/ssh"
rm -f "$work/o10"; FLIPPER_SSH=$work/ssh FLIPPER_TRANSCRIPT=$work/t1 "$relay" --ssh me@my-mac.local --port /dev/cu.usbmodemflip_Test1 \
    --out-file "$work/o10" --max-per-second 50 2>/dev/null
expect "ssh-path-streams-the-script-key-only-strict-host" "$work/o10" "$press"

# Arguments are checked before anything is opened or run.
"$relay" --stdin --out-file "$work/x" --on "Bad State" </dev/null 2>/dev/null; refused "refuses-a-state-with-a-space" $?
"$relay" --stdin --out-file "$work/x" --on 'x;y' </dev/null 2>/dev/null; refused "refuses-a-state-with-punctuation" $?
"$relay" --stdin --out-file "$work/x" --on same --off same </dev/null 2>/dev/null; refused "refuses-equal-states" $?
"$relay" --stdin --out-file "$work/x" --key Home </dev/null 2>/dev/null; refused "refuses-an-unknown-key" $?
"$relay" --stdin --out-file "$work/x" --tcp-port 80 </dev/null 2>/dev/null; refused "refuses-a-privileged-port" $?
"$relay" --ssh 'me@mac;touch /tmp/pwned' --port /dev/cu.usbmodemflip_X --out-file "$work/x" 2>/dev/null; refused "refuses-a-strange-ssh-destination" $?
"$relay" --ssh me@mac --port '/dev/cu.x;reboot' --out-file "$work/x" 2>/dev/null; refused "refuses-a-strange-port" $?
"$relay" --ssh me@mac --port '/dev/cu.$(id)' --out-file "$work/x" 2>/dev/null; refused "refuses-a-port-with-substitution" $?
"$relay" --out-file "$work/x" 2>/dev/null; refused "needs-a-mode" $?
sh "$mac" --input-file "$work/t1" --on 'a b' >/dev/null 2>&1; refused "mac-refuses-a-bad-state" $?
sh "$mac" --port '/dev/tty.x;id' >/dev/null 2>&1; refused "mac-refuses-a-strange-port" $?
sh "$mac" >/dev/null 2>&1; refused "mac-needs-a-port-or-a-transcript" $?
sh "$mac" --input-file "$work/t1" --on "$(printf 'carrying\nevil')" >/dev/null 2>&1; refused "mac-refuses-a-state-with-a-newline" $?
sh "$mac" --port "$(printf '/dev/cu.ok\nid')" >/dev/null 2>&1; refused "mac-refuses-a-port-with-a-newline" $?
"$relay" --stdin --out-file "$work/x" --on "$(printf 'carrying\nevil')" </dev/null 2>/dev/null; refused "relay-refuses-a-state-with-a-newline" $?
[ ! -e /tmp/pwned ] && echo "flipper-mac nothing-injected: PASS" || { echo "flipper-mac nothing-injected: FAIL"; fails=$((fails+1)); }

echo "flipper-mac result: $([ $fails -eq 0 ] && echo PASS || echo FAIL) ($fails failed)"
[ $fails -eq 0 ]
