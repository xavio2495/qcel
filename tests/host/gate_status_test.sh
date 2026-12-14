#!/bin/sh
# The gate must not pass when a check cannot run or a download is wrong: a checksum mismatch and a failed download fail the
# fetching tests (only the QCEL_SKIP_FETCH opt-out skips them), and a failing script behind cli-test fails make.
# Uses a stand-in curl, so nothing is downloaded. Prints one line per check; exit 1 on any failure.
root=$(cd "$(dirname "$0")/../.." && pwd)
t=$(mktemp -d "${TMPDIR:-/tmp}/qcel-gate.XXXXXX") || exit 2
trap 'rm -r "$t"' EXIT
mkdir "$t/junk" "$t/neterr" "$t/cache"
printf '#!/bin/sh\nwhile [ $# -gt 0 ]; do [ "$1" = -o ] && out=$2; shift; done\necho junk > "$out"\n' > "$t/junk/curl"
printf '#!/bin/sh\nexit 22\n' > "$t/neterr/curl"
chmod +x "$t/junk/curl" "$t/neterr/curl"
printf '#!/bin/sh\necho "stamp test: FAIL"\nexit 1\n' > "$t/fail.sh"
fails=0
ck() { if [ "$2" = "$3" ]; then echo "gate-status $1: ok"; else echo "gate-status $1: FAIL (got $2, want $3)"; fails=$((fails+1)); fi; }

PATH="$t/junk:$PATH" QCEL_THIRD_PARTY="$t/cache" "$root/third_party/fetch.sh" asio >/dev/null 2>&1; ck fetch-mismatch-exit $? 3
PATH="$t/neterr:$PATH" QCEL_THIRD_PARTY="$t/cache" "$root/third_party/fetch.sh" asio >/dev/null 2>&1; ck fetch-failure-exit $? 4
for tgt in asio-test ggml-test tflite-test ort-test; do
  PATH="$t/junk:$PATH" QCEL_THIRD_PARTY="$t/cache" make -s -C "$root" $tgt >/dev/null 2>&1; r=$?
  [ $r -ne 0 ] && r=fails || r=passed; ck "$tgt-fails-on-a-mismatch" $r fails
  PATH="$t/neterr:$PATH" QCEL_THIRD_PARTY="$t/cache" make -s -C "$root" $tgt >/dev/null 2>&1; r=$?
  [ $r -ne 0 ] && r=fails || r=passed; ck "$tgt-fails-on-a-failed-download" $r fails
  out=$(PATH="$t/junk:$PATH" QCEL_THIRD_PARTY="$t/cache" QCEL_SKIP_FETCH=1 make -s -C "$root" $tgt 2>&1); r=$?
  ck "$tgt-opt-out-skips" $r 0; case $out in *SKIPPED*) ;; *) ck "$tgt-opt-out-says-so" no yes;; esac
done
make -s -C "$root" cli-test STAMP_TEST="$t/fail.sh" >/dev/null 2>&1; r=$?
[ $r -ne 0 ] && r=fails || r=passed; ck cli-test-fails-when-a-script-fails $r fails
[ $fails -eq 0 ]
