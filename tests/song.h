/* A made-up song to test the tag readers and the library with */
#ifndef SONG_H
#define SONG_H

#include "test.h"

typedef struct { const char *title, *artist, *album, *album_artist, *year, *track, *disc; int secs; } Song;

/* An MP3 as far as tags and length go: an ID3v2.4 tag, a frame's header, and room for so many
 * seconds at 128 kbit/s */
static inline void song(const char *path, Song s) {
    const char *const id[7] = { "TIT2", "TPE1", "TALB", "TPE2", "TDRC", "TRCK", "TPOS" };
    const char *const text[7] = { s.title, s.artist, s.album, s.album_artist, s.year, s.track, s.disc };
    uint8_t tag[2048] = { 'I', 'D', '3', 4 };
    size_t n = 10;
    for (int k = 0; k < 7; k++) {
        if (!text[k]) continue;
        size_t len = strlen(text[k]) + 1;
        memcpy(tag + n, id[k], 4);
        tag[n + 6] = (uint8_t)(len >> 7);
        tag[n + 7] = (uint8_t)(len & 127);
        tag[n + 10] = 3;   /* UTF-8 */
        memcpy(tag + n + 11, text[k], len - 1);
        n += 10 + len;
    }
    tag[8] = (uint8_t)((n - 10) >> 7);
    tag[9] = (uint8_t)((n - 10) & 127);
    FILE *f = fopen(path, "wb");
    if (!f) { CHECK(0, "cannot write %s", path); return; }
    fwrite(tag, 1, n, f);
    static const uint8_t frame[4] = { 0xFF, 0xFB, 0x90, 0x00 };
    static const uint8_t zeros[16000];
    fwrite(frame, 1, 4, f);
    for (int k = 0; k < s.secs; k++) fwrite(zeros, 1, sizeof(zeros), f);
    fclose(f);
}

#endif
