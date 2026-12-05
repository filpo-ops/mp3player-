CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra
LDLIBS = -lm

mp3_player: src/player.c src/pixel_art.h
	$(CC) $(CFLAGS) -pthread -o $@ src/player.c $(LDLIBS)

clean:
	rm -f mp3_player

.PHONY: clean
