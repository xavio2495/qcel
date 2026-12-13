#!/usr/bin/env bash
# Every suite, in order, for a merge: host gate, target, secure, serial, rpc. Each suite's exit status and its own result
# line are printed side by side; a suite that exits non-zero OR prints no result line fails the run, so a suite that stops
# early can never pass for one with nothing to report. Full logs go to ~/projects/qnx/build/gate-logs/<suite>.log.
#   heavy <who> gate -- ci/all.sh [suite ...]        default: all five
set -uo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
. ~/projects/qnx/env.sh >/dev/null
logs=${GATE_LOGS:-$HOME/projects/qnx/build/gate-logs}   # outside the repo's build/, which the host gate cleans
mkdir -p "$logs"
declare -A cmd=( [check]=ci/check.sh [target]=ci/target.sh [secure]=ci/target-secure.sh [serial]=ci/target-serial.sh [rpc]=ci/target-rpc.sh )
declare -A want=( [check]='^(ALL CHECKS PASSED|CHECKS FAILED)$' [target]='^TARGET (result|harness):' [secure]='^SECURE (result|harness):'
                  [serial]='^SERIAL (result|harness):' [rpc]='^N4RPC result:' )
suites=("$@"); [ ${#suites[@]} -gt 0 ] || suites=(check target secure serial rpc)
bad=0
for s in "${suites[@]}"; do
    [ -n "${cmd[$s]:-}" ] || { echo "GATE $s: FAIL (no such suite)"; bad=1; continue; }
    (cd "$root" && "${cmd[$s]}") > "$logs/$s.log" 2>&1; rc=$?
    verdict=$(grep -E "${want[$s]}" "$logs/$s.log" | tail -1)
    if [ "$rc" -eq 0 ] && [ -n "$verdict" ]; then echo "GATE $s: PASS (exit 0; $verdict)"
    else
        echo "GATE $s: FAIL (exit $rc; ${verdict:-no result line})"; bad=1
        grep -E '^(FAIL|TARGET .*: FAIL|SECURE .*: FAIL|SERIAL .*: FAIL|N4RPC .*: FAIL)' "$logs/$s.log" | head -10 | sed 's/^/    /'
    fi
done
echo "GATE result: $([ $bad -eq 0 ] && echo PASS || echo FAIL) (logs in $logs)"
[ $bad -eq 0 ]
