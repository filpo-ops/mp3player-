CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra
LDLIBS = -lm

SRCS = $(wildcard src/*.c)
OBJS = $(SRCS:src/%.c=build/%.o)

mp3_player: $(OBJS)
	$(CC) $(CFLAGS) -pthread -o $@ $(OBJS) $(LDLIBS)

# -MMD writes which headers each object was built from, so editing a header
# rebuilds exactly the files that include it
build/%.o: src/%.c | build
	$(CC) $(CFLAGS) -pthread -MMD -MP -c -o $@ $<

build:
	mkdir -p build

clean:
	rm -rf build mp3_player

.PHONY: clean
-include $(OBJS:.o=.d)
