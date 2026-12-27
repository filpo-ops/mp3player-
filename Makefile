CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra
LDLIBS = -lm
PREFIX ?= /usr/local

SRCS = $(wildcard src/*.c)
OBJS = $(SRCS:src/%.c=build/%.o)
LIB_OBJS = $(filter-out build/main.o,$(OBJS))
TESTS = $(patsubst tests/%.c,build/tests/%,$(wildcard tests/test_*.c))

SAN_FLAGS ?= -g -O1 -Wall -Wextra -Wshadow -fsanitize=address,undefined -fno-sanitize-recover=undefined
SAN_OBJS = $(SRCS:src/%.c=build/san/%.o)
SAN_LIB_OBJS = $(filter-out build/san/main.o,$(SAN_OBJS))
SAN_TESTS = $(patsubst tests/%.c,build/san/tests/%,$(wildcard tests/test_*.c))

mp3_player: $(OBJS)
	$(CC) $(CFLAGS) -pthread -o $@ $(OBJS) $(LDLIBS)

# -MMD writes which headers each object was built from, so editing a header
# rebuilds exactly the files that include it
build/%.o: src/%.c | build
	$(CC) $(CFLAGS) -pthread -MMD -MP -c -o $@ $<

# Each tests/test_*.c is a program linked with everything but main.c
test: $(TESTS)
	@for t in $(TESTS); do $$t || exit 1; done

build/tests/%: tests/%.c $(wildcard tests/*.h) $(LIB_OBJS) | build/tests
	$(CC) $(CFLAGS) -pthread -Isrc -o $@ $< $(LIB_OBJS) $(LDLIBS)

# Sanitizer build of the test suite (ASan + UBSan) in its own object directory
test-san: $(SAN_TESTS)
	@for t in $(SAN_TESTS); do $$t || exit 1; done

build/san/%.o: src/%.c | build/san
	$(CC) $(SAN_FLAGS) -pthread -MMD -MP -c -o $@ $<

build/san/tests/%: tests/%.c $(wildcard tests/*.h) $(SAN_LIB_OBJS) | build/san/tests
	$(CC) $(SAN_FLAGS) -pthread -Isrc -o $@ $< $(SAN_LIB_OBJS) $(LDLIBS)

# Fuzzers for the parsers of untrusted files (tests/fuzz/fuzz_*.c), built with
# clang's libFuzzer and the address and undefined-behaviour sanitizers. Run one
# with its seeds, e.g.  build/fuzz/fuzz_track -jobs=8 tests/fuzz/seeds/track
FUZZ_CC ?= clang
FUZZ_FLAGS ?= -g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined
FUZZERS = $(patsubst tests/fuzz/%.c,build/fuzz/%,$(wildcard tests/fuzz/fuzz_*.c))

fuzz: $(FUZZERS)

build/fuzz/%: tests/fuzz/%.c $(filter-out src/main.c,$(SRCS)) $(wildcard src/*.h) | build/fuzz
	$(FUZZ_CC) $(FUZZ_FLAGS) -pthread -Isrc -o $@ $< $(filter-out src/main.c,$(SRCS)) $(LDLIBS)

# The tool that makes src/cjk_font.h; not part of the player
build/cjkfont: tools/cjkfont.c | build
	$(CC) $(CFLAGS) -o $@ $<

install: mp3_player
	install -Dm755 mp3_player "$(DESTDIR)$(PREFIX)/bin/mp3_player"
	install -Dm644 mp3_player.desktop "$(DESTDIR)$(PREFIX)/share/applications/mp3_player.desktop"
	install -Dm644 -t "$(DESTDIR)$(PREFIX)/share/licenses/mp3_player/fusion-pixel-font" licenses/fusion-pixel-font/*.txt

uninstall:
	rm -f "$(DESTDIR)$(PREFIX)/bin/mp3_player" \
	      "$(DESTDIR)$(PREFIX)/share/applications/mp3_player.desktop"
	rm -rf "$(DESTDIR)$(PREFIX)/share/licenses/mp3_player"

build build/tests build/san build/san/tests build/fuzz:
	mkdir -p $@

clean:
	rm -rf build mp3_player

.PHONY: clean test test-san fuzz install uninstall
-include $(OBJS:.o=.d) $(SAN_OBJS:.o=.d)
