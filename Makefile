CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra
LDLIBS = -lm

mp3_player: player.c pixel_art.h
	$(CC) $(CFLAGS) -pthread -o $@ player.c $(LDLIBS)

clean:
	rm -f mp3_player

.PHONY: clean
