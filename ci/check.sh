#!/usr/bin/env bash
# Repository gate: what every merge to main must pass. Needs only a Linux toolchain (no QNX SDP).
#   ci/check.sh            all checks
#   ci/check.sh fast       skip the fuzz smoke runs
# Checks: host build with gcc and clang (-Werror), host tests, ASan+UBSan, libFuzzer smoke, cppcheck,
# T4 (no timing thresholds in tests), T5 (no QNX SDP material or built binaries), GPL boundary.
set -uo pipefail
cd "$(dirname "$0")/.."
fail=0
step() { printf '== %s\n' "$1"; }
bad() { printf 'FAIL: %s\n' "$1"; fail=1; }

step "build + tests (gcc)";   make -s clean >/dev/null; make -s test CC=gcc   || bad "tests (gcc)"
step "build + tests (clang)"; make -s clean >/dev/null; make -s test CC=clang || bad "tests (clang)"
step "secure-suite host tools (the same build the secure suite runs)"; d=$(mktemp -d); ci/host-tools.sh "$d" || bad "host tools"; rm -rf "$d"
step "ASan + UBSan";          make -s sanitize || bad "sanitize"
if [ "${1:-}" != fast ]; then step "fuzz smoke"; make -s fuzz-smoke >/dev/null 2>&1 || bad "fuzz-smoke"; fi
step "Asio adapter (pinned, checksum-verified standalone Asio; needs network once)"; make -s asio-test || bad "asio-test"
step "ggml backend (pinned, checksum-verified ggml; needs network once)"; make -s ggml-test || bad "ggml-test"
step "TFLite delegate (pinned TensorFlow; needs network once, first build is long)"; make -s tflite-test 2>&1 | grep -v "^INFO"; [ "${PIPESTATUS[0]}" = 0 ] || bad "tflite-test"
step "ONNX Runtime provider (pinned release binary; archive lock enforced)"; make -s ort-test || bad "ort-test"
step "cppcheck";              make -s cppcheck >/dev/null 2>&1 || bad "cppcheck"
make -s clean >/dev/null

# The Flipper bridge's logic on recorded transcripts (needs Windows PowerShell or pwsh; says so and skips without)
step "flipper bridge";        tests/host/flipper_bridge_test.sh | grep -E "FAIL|result|skipped"; [ "${PIPESTATUS[0]}" = 0 ] || bad "flipper bridge"
# The Mac route: bridge script and the relay that re-checks it, including hostile input and the ssh path
step "flipper mac relay";     tests/host/flipper_mac_test.sh | grep -E "FAIL|result|skipped"; [ "${PIPESTATUS[0]}" = 0 ] || bad "flipper mac relay"

# X3: the golden secpol fragment must compile with the SDP's policy compiler (local only: needs the SDP)
if command -v secpolcompile >/dev/null 2>&1; then
  step "X3 golden secpol compiles"
  t=$(mktemp -d); cat tests/host/golden/secpol_prelude.txt tests/host/golden/secpol_edu.txt > "$t/p.txt"; secpolcompile -o "$t/p.bin" "$t/p.txt" >/dev/null 2>"$t/e" || { cat "$t/e"; bad "golden secpol does not compile"; }; rm -rf "$t"
fi

# Packaging (local only: needs the SDP's qcc): the installable set builds, and the packaged server is the
# production build: it must not contain the test-only fault-injection devctl.
if command -v qcc >/dev/null 2>&1; then
  step "packaging builds without test hooks"
  st=$(mktemp -d)
  if make -s -C packaging CC="qcc -Vgcc_ntox86_64" AR=ntox86_64-ar B="$st/b" DESTDIR="$st/root" install >"$st/log" 2>&1; then
    nm=$(command -v x86_64-pc-nto-qnx8.0.0-nm || echo nm)
    if "$nm" "$st/root/usr/sbin/qcel-server" | grep -q qcel_test_hook; then bad "packaged qcel-server contains test hooks"; fi
    # the rpc-accel development plug-in (jobs on a host process) must not be in anything that ships
    if strings "$st/root/usr/sbin/qcel-server" | grep -qi 'rpc-accel\|qcel_rpc\|QRPC'; then bad "packaged qcel-server contains the rpc-accel development plug-in"; fi
    if "$nm" "$st/root/usr/sbin/qcel-server" | grep -qi 'qcel_rpc\|rpc_link\|rpc_client'; then bad "packaged qcel-server links the rpc-accel development code"; fi
  else
    tail -20 "$st/log"; bad "packaging build failed"
  fi
  rm -rf "$st"
fi

# T4: tests assert orderings, counts and refusals, never wall-clock thresholds.
step "T4 no timing assertions"
if grep -rnE '(CHECK|assert|EXPECT|ASSERT)[A-Z_]*\(.*(clock_gettime|gettimeofday|\btime\(|elapsed|_(ns|us|ms)\b|(usec|msec|nsec)s?\b)' \
     tests 2>/dev/null | grep -v 'T4-ok:'; then bad "a test asserts on time"; fi
# A line may carry "T4-ok: <reason>" when it is pure model arithmetic (e.g. cycles to model nanoseconds),
# never a measured duration; every such exemption stays visible in review.

# T5: nothing from the QNX SDP, and no built artefacts, may be committed.
step "T5 no SDP material or binaries"
tracked=$(git ls-files)
if printf '%s\n' "$tracked" | grep -E '\.(ifs|img|qcow2|vmdk|o|a|so|sym)$|(^|/)(qnxsdp-env\.sh|smmu\.h|smmuman\.h|devctl\.h|neutrino\.h|pci\.h|cap_msi\.h)$'; then
  bad "SDP header or built artefact tracked"
fi
while IFS= read -r f; do
  [ -f "$f" ] || continue
  head -c 4 "$f" | grep -q $'\x7fELF' && bad "ELF binary tracked: $f"
done <<< "$tracked"
if git grep -nIE 'QNX Software Systems|BlackBerry Limited|Copyright .*QNX' -- . ':!ci/check.sh' >/dev/null; then
  git grep -nIE 'QNX Software Systems|BlackBerry Limited|Copyright .*QNX' -- . ':!ci/check.sh'; bad "QNX copyright text tracked"
fi

# GPL boundary: qcel is Apache-2.0; GPL code (simnpu, the Hailo patch) never lands here.
step "GPL boundary"
if git grep -nIE 'GNU General Public License|SPDX-License-Identifier: *GPL' -- . ':!ci/check.sh' ':!LICENSE'; then bad "GPL text in qcel"; fi

# libFuzzer artefacts must become named corpus seeds, never be committed raw.
step "no raw fuzzer artefacts"
if printf '%s\n' "$tracked" | grep -E '(^|/)(crash|leak|timeout|oom|slow-unit)-[0-9a-f]+$'; then bad "raw fuzzer artefact tracked"; fi

# No documentation files except README.md are committed (repository rule).
step "no .md except README.md"
if printf '%s\n' "$tracked" | grep -E '\.md$' | grep -vx 'README.md'; then bad ".md file tracked"; fi

[ $fail = 0 ] && echo "ALL CHECKS PASSED" || echo "CHECKS FAILED"
exit $fail
