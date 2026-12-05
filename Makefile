CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra
LDLIBS = -lm

SRCS = $(wildcard src/*.c)
OBJS = $(SRCS:src/%.c=build/%.o)
LIB_OBJS = $(filter-out build/main.o,$(OBJS))
TESTS = $(patsubst tests/%.c,build/tests/%,$(wildcard tests/test_*.c))

mp3_player: $(OBJS)
	$(CC) $(CFLAGS) -pthread -o $@ $(OBJS) $(LDLIBS)

# -MMD writes which headers each object was built from, so editing a header
# rebuilds exactly the files that include it
build/%.o: src/%.c | build
	$(CC) $(CFLAGS) -pthread -MMD -MP -c -o $@ $<

# Each tests/test_*.c is a program linked with everything but main.c
test: $(TESTS)
	@for t in $(TESTS); do $$t || exit 1; done

build/tests/%: tests/%.c tests/test.h $(LIB_OBJS) | build/tests
	$(CC) $(CFLAGS) -pthread -Isrc -o $@ $< $(LIB_OBJS) $(LDLIBS)

# Fuzzers for the parsers of untrusted files (tests/fuzz/fuzz_*.c), built with
# clang's libFuzzer and the address and undefined-behaviour sanitizers. Run one
# with its seeds, e.g.  build/fuzz/fuzz_track -jobs=8 tests/fuzz/seeds/track
FUZZ_CC ?= clang
FUZZ_FLAGS ?= -g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined
FUZZERS = $(patsubst tests/fuzz/%.c,build/fuzz/%,$(wildcard tests/fuzz/fuzz_*.c))

fuzz: $(FUZZERS)

build/fuzz/%: tests/fuzz/%.c $(filter-out src/main.c,$(SRCS)) $(wildcard src/*.h) | build/fuzz
	$(FUZZ_CC) $(FUZZ_FLAGS) -pthread -Isrc -o $@ $< $(filter-out src/main.c,$(SRCS)) $(LDLIBS)

build build/tests build/fuzz:
	mkdir -p $@

clean:
	rm -rf build mp3_player

.PHONY: clean test fuzz
-include $(OBJS:.o=.d)
