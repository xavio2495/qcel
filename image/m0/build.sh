#!/usr/bin/env bash
# Builds the M0 guest: QNX 8.0 x86_64 for QEMU q35 (AHCI disk) with smmuman started from the IFS.
# Output goes to $QNX_VM_DIR (default $QCEL_VM_ROOT/qcel-m0, see env.sh), never into the tracked tree.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/env.sh"
need_sdp
vm=${QNX_VM_DIR:-$QCEL_VM_ROOT/qcel-m0}
tool=$QNX_HOST/../../common/mkqnximage
mkdir -p "$vm/local/snippets"
cp "$here"/snippets/* "$vm/local/snippets/"
# q35 has no IDE controller, so take the SDP's own qemu definitions and switch only the disk driver to AHCI
# and make startup verbose so the boot log lists every ACPI table it finds (DMAR is what smmuman needs)
sed -e 's/^#define __DEVB_NAME__ devb-eide$/#define __DEVB_NAME__ devb-ahci/' \
    -e 's/^\(#define __STARTUP__ startup-x86 .*\)$/\1 -vvv/' \
    "$tool/qemu/snippets/definitions.type_qemu" > "$vm/local/snippets/definitions.type_qemu"
grep -q 'devb-ahci' "$vm/local/snippets/definitions.type_qemu"
# Target test programs, cross-compiled outside the repo and added to the IFS under /proc/boot
mkdir -p "$vm/bin"
: > "$vm/local/snippets/ifs_files.custom.tests"
for src in "$here"/../../tests/target/*.c; do
  [ -e "$src" ] || continue
  bin="$vm/bin/$(basename "$src" .c)"
  qcc -Vgcc_ntox86_64 -std=gnu11 -Wall -Wextra -Werror -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 -DQCEL_TEST_HOOKS \
      -o "$bin" "$src" -lsmmu -lpci -lsecpol
  echo "[perms=0755] $(basename "$bin")=$bin" >> "$vm/local/snippets/ifs_files.custom.tests"
done
# Tools (qcel-ctl and friends), same flags
for src in "$here"/../../tools/*.c; do
  [ -e "$src" ] || continue
  case "$src" in */qcel-tune.c|*/qcel-sign.c|*/qcel-casefile.c) continue;; esac   # built below, from several sources
  bin="$vm/bin/$(basename "$src" .c)"
  qcc -Vgcc_ntox86_64 -std=gnu11 -Wall -Wextra -Werror -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 -DQCEL_TEST_HOOKS -o "$bin" "$src"
  echo "[perms=0755] $(basename "$bin")=$bin" >> "$vm/local/snippets/ifs_files.custom.tests"
done
# The server, cross-compiled by its own makefile into a scratch directory. -B: the VM folder is shared by every worktree, so
# objects left by another checkout must never be reused (make compares timestamps, not sources).
make -s -B -C "$here/../../server" BUILD="$vm/server" EXTRA_CFLAGS=-DQCEL_TEST_HOOKS
echo "[perms=0755] qcel-server=$vm/server/qcel-server" >> "$vm/local/snippets/ifs_files.custom.tests"
# The production build, without the test-only devctl: the hostile-input client runs against this one
make -s -B -C "$here/../../server" BUILD="$vm/server-prod"
echo "[perms=0755] qcel-server-prod=$vm/server-prod/qcel-server" >> "$vm/local/snippets/ifs_files.custom.tests"
# DEVELOPMENT ONLY, only when asked for: the server with the rpc-accel plug-in, under its own name
if [ -n "${QCEL_RPC_DEV:-}" ]; then
  make -s -B -C "$here/../../server" BUILD="$vm/server-rpc" RPC_DEV=1
  echo "[perms=0755] qcel-server-rpc=$vm/server-rpc/qcel-server" >> "$vm/local/snippets/ifs_files.custom.tests"
fi
echo "[perms=0644] qcel.slm.xml=$here/qcel.slm.xml" >> "$vm/local/snippets/ifs_files.custom.tests"
# Binaries built elsewhere (e.g. tests from another repo) can be added: EXTRA_IFS_BINS="/abs/a /abs/b"
for bin in ${EXTRA_IFS_BINS:-}; do
  [ -f "$bin" ] || { echo "EXTRA_IFS_BINS: $bin not found" >&2; exit 1; }
  echo "[perms=0755] $(basename "$bin")=$bin" >> "$vm/local/snippets/ifs_files.custom.tests"
done
# The second driver (examples/edu): a resource manager for the edu device, on the same device-neutral library as the server
qcc -Vgcc_ntox86_64 -std=gnu11 -Wall -Wextra -Werror -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 \
    -o "$vm/bin/edu-drv" "$here/../../examples/edu/edu_drv.c" "$here"/../../confine/qnx/corral_{pci,irq,dma,log,window}.c -lpci -lslog2 -lsmmu -lsecpol
echo "[perms=0755] edu-drv=$vm/bin/edu-drv" >> "$vm/local/snippets/ifs_files.custom.tests"
echo "[perms=0644] edu.manifest=$here/../../examples/edu/edu.manifest" >> "$vm/local/snippets/ifs_files.custom.tests"
echo "[perms=0755] o4_edu.sh=$here/../../tests/target/o4_edu.sh" >> "$vm/local/snippets/ifs_files.custom.tests"
echo "[perms=0755] o4_stamp.sh=$here/../../tests/target/o4_stamp.sh" >> "$vm/local/snippets/ifs_files.custom.tests"
echo "[perms=0755] mkstamps.sh=$here/../../tests/target/mkstamps.sh" >> "$vm/local/snippets/ifs_files.custom.tests"
# The qcel-confine launcher (manifest, plan and facts parsers are shared with the host build)
repo="$here/../.."
# the test build (it can write a stamp from the live facts, which the checks need) and the shipped one (it cannot)
for variant in "-DQCEL_TEST_HOOKS qcel-confine" "-DQCEL_PROD qcel-confine-prod"; do
    qcc -Vgcc_ntox86_64 -std=gnu11 -Wall -Wextra -Werror -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 ${variant% *} \
        -o "$vm/bin/${variant#* }" "$repo/confine/qnx/main.c" "$repo/confine/qnx/launch.c" \
        "$repo/confine/manifest.c" "$repo/confine/plan.c" "$repo/confine/facts.c" "$repo/confine/mcfg.c" "$repo/confine/stamp.c" "$repo/confine/sha256.c" -lpci -lsecpol
    echo "[perms=0755] ${variant#* }=$vm/bin/${variant#* }" >> "$vm/local/snippets/ifs_files.custom.tests"
done
# The Asio example (N5). Asio is fetched at build time with a pinned checksum, never vendored; QNX's headers lack SA_RESTART, which
# Asio's signal_set names, so it is defined away (this program uses no signals). libqcel is built as C and linked into the C++ program.
asio_inc=$("$repo/third_party/fetch.sh" asio)
qcc -Vgcc_ntox86_64 -std=gnu11 -Wall -Wextra -Werror -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 -c -x c -o "$vm/bin/libqcel.o" "$repo/lib/libqcel.c"
qcc -Vgcc_ntox86_64_gpp -std=gnu++17 -Wall -Wextra -Werror -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 -DASIO_STANDALONE -DSA_RESTART=0 \
    -isystem "$asio_inc" -o "$vm/bin/n5_asio" "$repo/tests/target/n5_asio.cpp" "$vm/bin/libqcel.o" -lsocket
echo "[perms=0755] n5_asio=$vm/bin/n5_asio" >> "$vm/local/snippets/ifs_files.custom.tests"
# The ggml backend example (N3). ggml is fetched with a pinned checksum and built from source for QNX (static, CPU only, no SIMD so its
# CPU path is the portable one). QNX has no _SC_PHYS_PAGES, which only ggml's memory report uses; our patch makes that report say
# "unknown" (0) instead of a wrong figure. The patch goes onto a copy, so the verified download stays untouched.
read -r ggml_src ggml_b <<EOT
$("$repo/third_party/build-ggml.sh" qnx | tail -n 1)
EOT
qcc -Vgcc_ntox86_64_gpp -std=gnu++17 -Wall -Wextra -Werror -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 \
    -isystem "$ggml_src/include" -isystem "$ggml_src/src" -o "$vm/bin/n3_ggml" "$repo/tests/target/n3_ggml.cpp" "$repo/lib/ggml/qcel_ggml.cpp" \
    "$repo/lib/qcel_gemm_qnx.cpp" "$vm/bin/libqcel.o" "$ggml_b/src/libggml.a" "$ggml_b/src/libggml-cpu.a" "$ggml_b/src/libggml-base.a" -lsocket
echo "[perms=0755] n3_ggml=$vm/bin/n3_ggml" >> "$vm/local/snippets/ifs_files.custom.tests"
# Two threads on the shared GEMM device (no ML framework needed).
qcc -Vgcc_ntox86_64_gpp -std=gnu++17 -Wall -Wextra -Werror -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 \
    -o "$vm/bin/n9_gemm_threads" "$repo/tests/target/n9_gemm_threads.cpp" "$repo/lib/qcel_gemm_qnx.cpp" "$vm/bin/libqcel.o" -lsocket
echo "[perms=0755] n9_gemm_threads=$vm/bin/n9_gemm_threads" >> "$vm/local/snippets/ifs_files.custom.tests"
# The ONNX Runtime provider example (N2): ONNX Runtime 1.24.4 is built from the pinned source for QNX with its QNX patch and its
# archive dependencies taken from the SHA-256 lock (no network during the build). The provider is a plugin library that ORT loads.
read -r ort_src ort_b <<EOT
$("$repo/third_party/build-ort.sh" qnx | tail -n 1)
EOT
ort_inc="$ort_src/include/onnxruntime/core/session"
qcc -Vgcc_ntox86_64_gpp -std=gnu++17 -Wall -Wextra -Werror -O2 -fPIC -shared -fvisibility=hidden -D_QNX_SOURCE -isystem "$ort_inc" \
    -o "$vm/bin/libqcel_ort_ep.so" "$repo/lib/ort/qcel_ort_ep.cc"
qcc -Vgcc_ntox86_64_gpp -std=gnu++17 -lang-c++ -Wall -Wextra -Werror -O2 -D_QNX_SOURCE -isystem "$ort_inc" \
    -o "$vm/bin/n2_ort" "$repo/tests/target/n2_ort.cc" "$repo/lib/qcel_gemm_qnx.cpp" "$vm/bin/libqcel.o" -L"$ort_b" -lonnxruntime -lsocket
echo "[perms=0755] n2_ort=$vm/bin/n2_ort" >> "$vm/local/snippets/ifs_files.custom.tests"
echo "[perms=0755] libqcel_ort_ep.so=$vm/bin/libqcel_ort_ep.so" >> "$vm/local/snippets/ifs_files.custom.tests"
echo "[perms=0755] libonnxruntime.so.1=$ort_b/libonnxruntime.so.1.24.4" >> "$vm/local/snippets/ifs_files.custom.tests"
# The TFLite delegate example (N1): TensorFlow 2.21.0 is fetched with a pinned checksum and built from source for QNX (static, no
# XNNPACK), with a host flatc built first from the same tree.
tflite_b=$("$repo/third_party/build-tflite.sh" qnx n1_tflite | tail -n 1)
cp "$tflite_b/n1_tflite" "$vm/bin/n1_tflite"
echo "[perms=0755] n1_tflite=$vm/bin/n1_tflite" >> "$vm/local/snippets/ifs_files.custom.tests"
# The commissioning tuner (shares the core and the mode-file parser with the host build)
qcc -Vgcc_ntox86_64 -std=gnu11 -Wall -Wextra -Werror -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 \
    -o "$vm/bin/qcel-tune" "$repo/tools/qcel-tune.c" "$repo/core/tuner.c" "$repo/core/modes_core.c" "$repo/core/sched.c" \
    "$repo/core/validator.c" "$repo/core/cost.c" "$repo/modes/modefile.c"
echo "[perms=0755] qcel-tune=$vm/bin/qcel-tune" >> "$vm/local/snippets/ifs_files.custom.tests"
# The signer and the case-file exporter (OpenSSL 3 from the SDP; the integrator signs on their host, the guest copies are for the end-to-end check)
qcc -Vgcc_ntox86_64 -std=gnu11 -Wall -Wextra -Werror -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 \
    -o "$vm/bin/qcel-sign" "$repo/tools/qcel-sign.c" "$repo/core/signed_profiles.c" "$repo/modes/modefile.c" "$repo/modes/crypto/verify.c" -lcrypto
echo "[perms=0755] qcel-sign=$vm/bin/qcel-sign" >> "$vm/local/snippets/ifs_files.custom.tests"
qcc -Vgcc_ntox86_64 -std=gnu11 -Wall -Wextra -Werror -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 \
    -o "$vm/bin/qcel-casefile" "$repo/tools/qcel-casefile.c" "$repo/core/casefile.c" "$repo/core/modes_core.c" "$repo/core/sched.c" \
    "$repo/core/validator.c" "$repo/core/cost.c" "$repo/core/signed_profiles.c" "$repo/modes/modefile.c" "$repo/modes/crypto/verify.c" -lcrypto
echo "[perms=0755] qcel-casefile=$vm/bin/qcel-casefile" >> "$vm/local/snippets/ifs_files.custom.tests"
# The qcel-modes daemon and its on-target check script
modes_src=("$repo/modes/qnx/daemon.c" "$repo/modes/qnx/knobs.c" "$repo/modes/qnx/server_if.c" "$repo/modes/ctl.c"
           "$repo/modes/modefile.c" "$repo/modes/serial.c" "$repo/modes/profset.c" "$repo/modes/crypto/verify.c"
           "$repo/core/signed_profiles.c" "$repo/server/src/log.c" "$repo/confine/qnx/corral_log.c")
# the test build (stand-in server, manual ticks, made-up readings) and the production build
qcc -Vgcc_ntox86_64 -std=gnu11 -Wall -Wextra -Werror -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 -DQCEL_TEST_HOOKS \
    -o "$vm/bin/qcel-modes" "${modes_src[@]}" -lslog2 -lsecpol -lcrypto
qcc -Vgcc_ntox86_64 -std=gnu11 -Wall -Wextra -Werror -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 \
    -o "$vm/bin/qcel-modes-prod" "${modes_src[@]}" -lslog2 -lsecpol -lcrypto
echo "[perms=0755] qcel-modes-prod=$vm/bin/qcel-modes-prod" >> "$vm/local/snippets/ifs_files.custom.tests"
# The daemon verifies signed profile sets with OpenSSL's libcrypto, which the image must carry
echo "[perms=0755] libcrypto.so.3=$QNX_TARGET/x86_64/usr/lib/libcrypto.so.3" >> "$vm/local/snippets/ifs_files.custom.tests"
# Optional data files for a test (signed sets, keys): EXTRA_IFS_DATA=/abs/dir installs each file under /proc/boot, mode 0644
if [ -n "${EXTRA_IFS_DATA:-}" ]; then
  for f in "$EXTRA_IFS_DATA"/*; do
    [ -f "$f" ] || continue
    case "$f" in *.key) pm=0600;; *) pm=0644;; esac     # key files must not be readable by others
    echo "[perms=$pm] $(basename "$f")=$f" >> "$vm/local/snippets/ifs_files.custom.tests"
  done
fi
echo "[perms=0755] qcel-modes=$vm/bin/qcel-modes" >> "$vm/local/snippets/ifs_files.custom.tests"
echo "[perms=0755] g_modes.sh=$repo/tests/target/g_modes.sh" >> "$vm/local/snippets/ifs_files.custom.tests"
echo "[perms=0755] n7_casefile.sh=$repo/tests/target/n7_casefile.sh" >> "$vm/local/snippets/ifs_files.custom.tests"
echo "[perms=0644] g_modes.toml=$repo/tests/target/g_modes.toml" >> "$vm/local/snippets/ifs_files.custom.tests"
echo "[perms=0755] g_signed.sh=$repo/tests/target/g_signed.sh" >> "$vm/local/snippets/ifs_files.custom.tests"
echo "[perms=0755] g_real.sh=$repo/tests/target/g_real.sh" >> "$vm/local/snippets/ifs_files.custom.tests"
echo "[perms=0644] g_real.toml=$repo/tests/target/g_real.toml" >> "$vm/local/snippets/ifs_files.custom.tests"
echo "[perms=0755] g_restart.sh=$repo/tests/target/g_restart.sh" >> "$vm/local/snippets/ifs_files.custom.tests"
echo "[perms=0644] g_signed.toml=$repo/tests/target/g_signed.toml" >> "$vm/local/snippets/ifs_files.custom.tests"
echo "[perms=0644] g_typed.toml=$repo/tests/target/g_typed.toml" >> "$vm/local/snippets/ifs_files.custom.tests"
echo "[perms=0644] g_prod.toml=$repo/tests/target/g_prod.toml" >> "$vm/local/snippets/ifs_files.custom.tests"
for mf in "$repo"/tests/target/*.manifest; do
  [ -e "$mf" ] && echo "[perms=0644] $(basename "$mf")=$mf" >> "$vm/local/snippets/ifs_files.custom.tests"
done
cat "$vm/local/snippets/ifs_files.custom.tests" >> "$vm/local/snippets/ifs_files.custom"
rm "$vm/local/snippets/ifs_files.custom.tests"
cd "$vm"
mkqnximage --noprompt --force --clean --type=qemu --arch=x86_64 --cpu=2 --ram=1G \
    --graphics=no --python=no --ssh-ident=none --ip=dhcp "$@"
grep -q 'devb-ahci' output/option_files/definitions.type_qemu   # our override, not the SDP default, was used
ls -l output/ifs.bin output/disk-qemu.vmdk
