/* Fuzz the ID3v2 reader, the lyrics in it, the LRC parser and the text helpers.
 * Tags are read from a track's buffer, which has 16 zero bytes after the file:
 * so has this one. */
#include "lyrics.h"
#include "tags.h"

static int inside(const uint8_t *p, size_t len, const uint8_t *buf, size_t size) {
    return !p || (p >= buf && p + len <= buf + size);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    uint8_t *buf = (uint8_t *)calloc(size + 16, 1);
    if (!buf) return 0;
    memcpy(buf, data, size);
    char artist[64], title[64], text[32];
    ExtraTags x;
    memset(&x, 0, sizeof(x));
    parse_id3v2(buf, size, artist, sizeof(artist), title, sizeof(title), &x);
    if ((!x.owned_art && !inside(x.art, x.art_len, buf, size)) ||
        (!x.owned_uslt && !inside(x.uslt, x.uslt_len, buf, size)) ||
        (!x.owned_sylt && !inside(x.sylt, x.sylt_len, buf, size))) __builtin_trap();
    Lyrics l = { 0 };
    char *words = id3_lyrics(&x, 44100);
    if (words) lyrics_parse(&l, words, strlen(words));
    free(words);
    tags_free(&x);
    /* Fuzz lyrics_parse directly on exact-sized data (no trailing zero padding) */
    lyrics_parse(&l, (const char *)data, size);   /* the input as an LRC file */
    for (int i = 0; i < l.n; i++)
        if (l.synced && (!isfinite(l.line[i].t) || (i > 0 && l.line[i].t < l.line[i - 1].t))) __builtin_trap();
    lyrics_at(&l, 12.5);
    lyrics_free(&l);
    text_utf8(data, size, text, sizeof(text));
    utf8_copy(data, size, text, sizeof(text));
    free(buf);
    return 0;
}
