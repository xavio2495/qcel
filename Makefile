CC = gcc
# The signed-profile loader is tested against real Ed25519 when OpenSSL is installed.
OSSL_TEST := $(if $(shell pkg-config --exists openssl && echo y),ossl-test ossl-rpc-test)
ifeq ($(OSSL_TEST),)
ifneq ($(QCEL_SKIP_OPENSSL),1)
NEED_OPENSSL = need-openssl
endif
endif
OSSL_SRC = tests/host/ossl_profset.c $(CORE) modes/crypto/verify.c
OSSL_FLAGS = -D_POSIX_C_SOURCE=200809L $(shell pkg-config --cflags --libs openssl 2>/dev/null)
CFLAGS = -std=c99 -Wall -Wextra -Werror -O2
CORE = $(wildcard core/*.c confine/*.c modes/*.c) server/src/devcore.c server/src/plugin_null.c
TESTS = $(patsubst tests/host/%.c,build/%,$(wildcard tests/host/test_*.c))

EDU_TEST ?= tests/host/edu_manifest_test.sh
STAMP_TEST ?= tests/host/stamp_cli_test.sh

test: $(TESTS) cli-test $(OSSL_TEST) $(NEED_OPENSSL)
	@for t in $(TESTS); do $$t || exit 1; done
	@out=$$(sh tests/host/gate_status_test.sh) || { echo "$$out"; exit 1; }; echo "$$out" | tail -1

need-openssl:
	@echo "OpenSSL (pkg-config openssl) is required for the signed-profile and RPC tests; QCEL_SKIP_OPENSSL=1 skips them"; exit 1

# The host-side secpol generator must reproduce the golden fragment from a facts file.
build/qcel-tune: tools/qcel-tune.c core/tuner.c core/modes_core.c core/sched.c core/validator.c core/cost.c modes/modefile.c tests/target/qnum.h $(wildcard core/*.h modes/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) -D_POSIX_C_SOURCE=200809L -o $@ tools/qcel-tune.c core/tuner.c core/modes_core.c core/sched.c core/validator.c core/cost.c modes/modefile.c

# signing needs OpenSSL 3 (libcrypto); without its headers the signer and its test are skipped
HAVE_OPENSSL := $(shell pkg-config --exists 'openssl >= 3' 2>/dev/null && echo yes)
ifeq ($(HAVE_OPENSSL),yes)
SIGN_BIN = build/qcel-sign
build/qcel-sign: tools/qcel-sign.c core/signed_profiles.c modes/modefile.c modes/crypto/verify.c $(wildcard core/*.h modes/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) -D_POSIX_C_SOURCE=200809L -o $@ tools/qcel-sign.c core/signed_profiles.c modes/modefile.c modes/crypto/verify.c $(shell pkg-config --cflags --libs openssl)
build/qcel-casefile: tools/qcel-casefile.c core/casefile.c core/modes_core.c core/sched.c core/validator.c core/cost.c core/signed_profiles.c modes/modefile.c modes/crypto/verify.c $(wildcard core/*.h modes/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) -D_POSIX_C_SOURCE=200809L -o $@ tools/qcel-casefile.c core/casefile.c core/modes_core.c core/sched.c core/validator.c core/cost.c core/signed_profiles.c modes/modefile.c modes/crypto/verify.c $(shell pkg-config --cflags --libs openssl)
SIGN_BIN += build/qcel-casefile
endif

# A failed or mismatching fetch fails these four targets. Only QCEL_SKIP_FETCH=1, a deliberate opt-out, skips them.
# Asio adapter, tested against a simulated device with the pinned, checksum-verified standalone Asio (needs network once)
asio-test:
	@[ "$(QCEL_SKIP_FETCH)" != 1 ] || { echo "asio-test: SKIPPED (QCEL_SKIP_FETCH=1)"; exit 0; }; \
	inc=$$(third_party/fetch.sh asio) || exit 1; \
	mkdir -p build; \
	g++ -std=c++17 -Wall -Wextra -Werror -O2 -pthread -DASIO_STANDALONE -isystem $$inc -o build/test_asio tests/host/test_asio.cpp && build/test_asio

# ggml backend against ggml's CPU path on a toy model, device emulated in software (pinned, checksum-verified ggml built here once)
ggml-test:
	@[ "$(QCEL_SKIP_FETCH)" != 1 ] || { echo "ggml-test: SKIPPED (QCEL_SKIP_FETCH=1)"; exit 0; }; \
	command -v cmake >/dev/null && command -v ninja >/dev/null || { echo "ggml-test: cmake and ninja are required (QCEL_SKIP_FETCH=1 skips)"; exit 1; }; \
	third_party/fetch.sh ggml >/dev/null || exit 1; \
	set -e; sh tests/host/ggml_cache_test.sh; \
	set -- $$(third_party/build-ggml.sh host | tail -n 1); src=$$1; bld=$$2; mkdir -p build; \
	g++ -std=c++17 -Wall -Wextra -Werror -O2 -pthread -I$$src/include -I$$src/src -Ilib/ggml -o build/test_ggml tests/host/test_ggml.cpp lib/ggml/qcel_ggml.cpp \
	    $$bld/src/libggml.a $$bld/src/libggml-cpu.a $$bld/src/libggml-base.a -lm -ldl && build/test_ggml

# TFLite delegate against TFLite's reference kernels on a toy int8 network, device emulated in software (pinned TensorFlow tree; its own
# dependencies are fetched by its build; the first build is long, later ones reuse the cache)
tflite-test:
	@[ "$(QCEL_SKIP_FETCH)" != 1 ] || { echo "tflite-test: SKIPPED (QCEL_SKIP_FETCH=1)"; exit 0; }; \
	command -v cmake >/dev/null && command -v ninja >/dev/null || { echo "tflite-test: cmake and ninja are required (QCEL_SKIP_FETCH=1 skips)"; exit 1; }; \
	third_party/fetch.sh tflite >/dev/null || exit 1; \
	set -e; sh tests/host/tflite_lock_test.sh; b=$$(third_party/build-tflite.sh host | tail -n 1); $$b/test_tflite

# ONNX Runtime provider (a plugin library) against ORT's CPU provider on a toy int8 network, device emulated in software. The host ORT is
# built here from the same pinned source and SHA-256-locked dependencies as the QNX one (first build is long, later ones reuse the cache);
# no prebuilt ORT or protoc is downloaded.
ort-test:
	@[ "$(QCEL_SKIP_FETCH)" != 1 ] || { echo "ort-test: SKIPPED (QCEL_SKIP_FETCH=1)"; exit 0; }; \
	command -v cmake >/dev/null && command -v ninja >/dev/null || { echo "ort-test: cmake and ninja are required (QCEL_SKIP_FETCH=1 skips)"; exit 1; }; \
	third_party/fetch.sh ort >/dev/null || exit 1; \
	set -e; sh tests/host/ort_lock_test.sh; mkdir -p build; \
	set -- $$(third_party/build-ort.sh host | tail -n 1); src=$$1; bld=$$2; inc=$$src/include/onnxruntime/core/session; \
	g++ -std=c++17 -Wall -Wextra -Werror -O2 -fPIC -shared -fvisibility=hidden -I$$inc -o build/libqcel_ort_ep.so lib/ort/qcel_ort_ep.cc; \
	g++ -std=c++17 -Wall -Wextra -Werror -O2 -I$$inc -o build/test_ort tests/host/test_ort.cc -L$$bld -lonnxruntime -ldl -Wl,-rpath,$$bld; \
	build/test_ort $(CURDIR)/build/libqcel_ort_ep.so

cli-test: build/qcel-confine-host build/qcel-tune $(SIGN_BIN)
	@build/qcel-confine-host --secpol tests/host/golden/edu.manifest --facts tests/host/golden/facts_edu.txt | diff - tests/host/golden/secpol_edu.txt
	@echo "cli: ok (--secpol matches golden)"
	@out=$$(sh $(EDU_TEST) build/qcel-confine-host) || { echo "$$out"; exit 1; }; echo "$$out" | tail -1
	@out=$$(sh $(STAMP_TEST) build/qcel-confine-host) || { echo "$$out"; exit 1; }; echo "$$out" | tail -1
	@build/qcel-tune --sim --mode lab --pref cool --contract ctl:ctl_t:50:10000:10000:2000 --clk 1,2,4 --depth 1,4 --max 500000,2000000 --batch-ns 0,5000000 2>build/tune.err | tee build/tune.out | grep -q 'profile."ctl_t"."lab"' && grep -q ' 0 deadline misses' build/tune.err && grep -q 'nothing has been applied' build/tune.err && ! build/qcel-tune --sim --mode lab --clk 0 >/dev/null 2>&1 && ! build/qcel-tune --sim --mode lab --contract ctl:t:50:10000:20000:2000 --clk 1 --depth 1 --max 1 --batch-ns 0 >/dev/null 2>&1
	@echo "tune-cli: ok (proposal is canonical profile text, zero misses, bad arguments refused)"
ifeq ($(HAVE_OPENSSL),yes)
	@sh tests/host/sign_test.sh build/qcel-sign build/tune.out
	@sh tests/host/casefile_test.sh build/qcel-sign build/qcel-casefile
endif

build/qcel-confine-host: confine/qnx/main.c $(wildcard confine/*.c confine/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) -D_POSIX_C_SOURCE=200809L -o $@ confine/qnx/main.c $(wildcard confine/*.c)

build/%: tests/host/%.c $(CORE) $(wildcard core/*.h confine/*.h modes/*.h server/src/plugin.h)
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $< $(CORE)

ossl-test: build/ossl_profset
	@build/ossl_profset

# Makes the signed sets for the on-target daemon test (throwaway key, nothing written but the sets and the public key)
build/mksigned: tests/host/mksigned.c $(CORE) $(wildcard core/*.h modes/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(OSSL_FLAGS) -o $@ tests/host/mksigned.c $(CORE) $(OSSL_FLAGS)

build/ossl_profset: $(OSSL_SRC) $(wildcard core/*.h modes/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(OSSL_FLAGS) -o $@ tests/host/ossl_profset.c $(CORE) modes/crypto/verify.c $(OSSL_FLAGS)

# The rpc-accel development link: the host process and the plug-in's client logic, tested against each other and against hostile peers
RPC_LINK = rpcdev/link.c rpcdev/client.c
build/qcel-rpcd: rpcdev/qcel-rpcd.c $(RPC_LINK) $(CORE) $(wildcard core/*.h rpcdev/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(OSSL_FLAGS) -o $@ rpcdev/qcel-rpcd.c rpcdev/link.c $(CORE) $(OSSL_FLAGS)

build/ossl_rpc: tests/host/ossl_rpc.c $(RPC_LINK) $(CORE) $(wildcard core/*.h rpcdev/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(OSSL_FLAGS) -o $@ tests/host/ossl_rpc.c $(RPC_LINK) $(CORE) $(OSSL_FLAGS)

ossl-rpc-test: build/ossl_rpc build/qcel-rpcd
	@build/ossl_rpc build/qcel-rpcd

sanitize:
	@mkdir -p build
	@[ -z "$(OSSL_TEST)" ] || { $(CC) $(CFLAGS) $(OSSL_FLAGS) -g -fsanitize=address,undefined -fno-sanitize-recover=all -o build/san_qcel-rpcd rpcdev/qcel-rpcd.c rpcdev/link.c $(CORE) $(OSSL_FLAGS) && $(CC) $(CFLAGS) $(OSSL_FLAGS) -g -fsanitize=address,undefined -fno-sanitize-recover=all -o build/san_ossl_rpc tests/host/ossl_rpc.c $(RPC_LINK) $(CORE) $(OSSL_FLAGS) && build/san_ossl_rpc build/san_qcel-rpcd >/dev/null || exit 1; }
	@[ -z "$(OSSL_TEST)" ] || { $(CC) $(CFLAGS) $(OSSL_FLAGS) -g -fsanitize=address,undefined -fno-sanitize-recover=all -o build/san_ossl_profset tests/host/ossl_profset.c $(CORE) modes/crypto/verify.c $(OSSL_FLAGS) && build/san_ossl_profset >/dev/null || exit 1; }
	@for t in $(wildcard tests/host/test_*.c); do \
	  $(CC) $(CFLAGS) -g -fsanitize=address,undefined -fno-sanitize-recover=all -o build/san_$$(basename $$t .c) $$t $(CORE) && build/san_$$(basename $$t .c) || exit 1; done

# libFuzzer smoke: fixed run count, clang only
FUZZ_RUNS ?= 200000
# the modes target runs the reference simulator, whose worst bounded run is far costlier than a parser call
FUZZ_RUNS_modes ?= 30000
FUZZ = $(patsubst tests/fuzz/fuzz_%.c,fuzz-run-%,$(wildcard tests/fuzz/fuzz_*.c))
fuzz-smoke: $(FUZZ)

# longer runs for the nightly gate: 1M iterations each
fuzz-long:
	$(MAKE) fuzz-smoke FUZZ_RUNS=1000000 FUZZ_RUNS_modes=150000

fuzz-run-%: tests/fuzz/fuzz_%.c $(CORE)
	@mkdir -p build/corpus_$*
	clang -std=c99 -g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all -o build/fuzz_$* $< $(CORE)
	@build/fuzz_$* -runs=$(or $(FUZZ_RUNS_$*),$(FUZZ_RUNS)) -seed=1 -timeout=2 -dict=tests/fuzz/fuzz.dict build/corpus_$* $(wildcard tests/fuzz/corpus/fuzz_$*) > build/fuzz_$*.log 2>&1 \
	  || { tail -30 build/fuzz_$*.log; exit 1; }
	@echo "$*: $$(grep 'cov:' build/fuzz_$*.log | tail -1)"

cppcheck:
	cppcheck --error-exitcode=1 --enable=warning,portability --std=c99 core confine modes rpcdev server/src/devcore.c server/src/plugin_null.c tests/host

clean:
	rm -rf build

.PHONY: need-openssl ort-test tflite-test ggml-test asio-test ossl-test ossl-rpc-test cli-test fuzz-long fuzz-smoke sanitize test cppcheck clean
