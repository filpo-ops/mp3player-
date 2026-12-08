/* MSB-first bit writer into a growing buffer, shared by the FLAC and MP3 encoders */
#include "bitwriter.h"

void bw_put(BitWriter *w, uint32_t v, int n) {
    if (n == 0 || w->oom) return;
    w->acc = (w->acc << n) | (v & (uint32_t)((1ull << n) - 1));
    w->nacc += n;
    while (w->nacc >= 8) {
        if (w->len == w->cap) {
            size_t cap = w->cap ? w->cap * 2 : 4096;
            uint8_t *grown = (uint8_t *)realloc(w->buf, cap);
            if (!grown) { w->nacc = 0; w->oom = 1; return; }
            w->buf = grown;
            w->cap = cap;
        }
        w->nacc -= 8;
        w->buf[w->len++] = (uint8_t)(w->acc >> w->nacc);
    }
}

void bw_align(BitWriter *w) {
    if (w->nacc) bw_put(w, 0, 8 - w->nacc);
}
