CC = gcc
CFLAGS = -std=c99 -Wall -Wextra -Werror -O2
CORE = $(wildcard core/*.c)
TESTS = $(patsubst tests/host/%.c,build/%,$(wildcard tests/host/test_*.c))

test: $(TESTS)
	@for t in $(TESTS); do $$t || exit 1; done

build/%: tests/host/%.c $(CORE) $(wildcard core/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $< $(CORE)

sanitize:
	@mkdir -p build
	@for t in $(wildcard tests/host/test_*.c); do \
	  $(CC) $(CFLAGS) -g -fsanitize=address,undefined -fno-sanitize-recover=all -o build/san_$$(basename $$t .c) $$t $(CORE) && build/san_$$(basename $$t .c) || exit 1; done

cppcheck:
	cppcheck --error-exitcode=1 --enable=warning,portability --std=c99 core tests/host

clean:
	rm -rf build

.PHONY: sanitize test cppcheck clean
