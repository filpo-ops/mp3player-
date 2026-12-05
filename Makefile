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

build build/tests:
	mkdir -p $@

clean:
	rm -rf build mp3_player

.PHONY: clean test
-include $(OBJS:.o=.d)
