/* Fuzz the ID3v2 reader and the text helpers. Tags are read from a track's
 * buffer, which has 16 zero bytes after the file: so has this one. */
#include "tags.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    uint8_t *buf = (uint8_t *)calloc(size + 16, 1);
    if (!buf) return 0;
    memcpy(buf, data, size);
    char artist[64], title[64], text[32];
    ExtraTags x;
    memset(&x, 0, sizeof(x));
    parse_id3v2(buf, size, artist, sizeof(artist), title, sizeof(title), &x);
    if (x.art && (x.art < buf || x.art + x.art_len > buf + size)) __builtin_trap();
    text_utf8(buf, size, text, sizeof(text));
    utf8_copy(buf, size, text, sizeof(text));
    free(buf);
    return 0;
}
