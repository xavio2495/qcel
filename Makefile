CC = gcc
CFLAGS = -std=c99 -Wall -Wextra -Werror -O2
CORE = $(wildcard core/*.c confine/*.c) server/src/devcore.c server/src/plugin_null.c
TESTS = $(patsubst tests/host/%.c,build/%,$(wildcard tests/host/test_*.c))

test: $(TESTS)
	@for t in $(TESTS); do $$t || exit 1; done

build/%: tests/host/%.c $(CORE) $(wildcard core/*.h confine/*.h server/src/plugin.h)
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $< $(CORE)

sanitize:
	@mkdir -p build
	@for t in $(wildcard tests/host/test_*.c); do \
	  $(CC) $(CFLAGS) -g -fsanitize=address,undefined -fno-sanitize-recover=all -o build/san_$$(basename $$t .c) $$t $(CORE) && build/san_$$(basename $$t .c) || exit 1; done

# libFuzzer smoke: fixed run count, clang only
FUZZ_RUNS ?= 200000
FUZZ = $(patsubst tests/fuzz/fuzz_%.c,fuzz-run-%,$(wildcard tests/fuzz/fuzz_*.c))
fuzz-smoke: $(FUZZ)

fuzz-run-%: tests/fuzz/fuzz_%.c $(CORE)
	@mkdir -p build/corpus_$*
	clang -std=c99 -g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all -o build/fuzz_$* $< $(CORE)
	@build/fuzz_$* -runs=$(FUZZ_RUNS) -seed=1 -dict=tests/fuzz/fuzz.dict build/corpus_$* $(wildcard tests/fuzz/corpus/fuzz_$*) > build/fuzz_$*.log 2>&1 \
	  || { tail -30 build/fuzz_$*.log; exit 1; }
	@echo "$*: $$(grep 'cov:' build/fuzz_$*.log | tail -1)"

cppcheck:
	cppcheck --error-exitcode=1 --enable=warning,portability --std=c99 core confine server/src/devcore.c server/src/plugin_null.c tests/host

clean:
	rm -rf build

.PHONY: fuzz-smoke sanitize test cppcheck clean
