CC = gcc
CFLAGS = -std=c99 -Wall -Wextra -Werror -O2
CORE = $(wildcard core/*.c confine/*.c modes/*.c) server/src/devcore.c server/src/plugin_null.c
TESTS = $(patsubst tests/host/%.c,build/%,$(wildcard tests/host/test_*.c))

test: $(TESTS) cli-test
	@for t in $(TESTS); do $$t || exit 1; done

# The host-side secpol generator must reproduce the golden fragment from a facts file.
cli-test: build/qcel-confine-host
	@build/qcel-confine-host --secpol tests/host/golden/edu.manifest --facts tests/host/golden/facts_edu.txt | diff - tests/host/golden/secpol_edu.txt
	@echo "cli: ok (--secpol matches golden)"

build/qcel-confine-host: confine/qnx/main.c $(wildcard confine/*.c confine/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) -D_POSIX_C_SOURCE=200809L -o $@ confine/qnx/main.c $(wildcard confine/*.c)

build/%: tests/host/%.c $(CORE) $(wildcard core/*.h confine/*.h modes/*.h server/src/plugin.h)
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $< $(CORE)

sanitize:
	@mkdir -p build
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
	cppcheck --error-exitcode=1 --enable=warning,portability --std=c99 core confine modes server/src/devcore.c server/src/plugin_null.c tests/host

clean:
	rm -rf build

.PHONY: cli-test fuzz-long fuzz-smoke sanitize test cppcheck clean
