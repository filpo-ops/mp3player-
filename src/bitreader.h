/* MSB-first bit reader for the ALAC and AAC decoders; past the end there are zeros */
#ifndef BITREADER_H
#define BITREADER_H

#include "common.h"

typedef struct { const uint8_t *p; size_t len, pos; } BitReader;   /* pos in bits */

/* What comes next, at the top of the result: at least 57 valid bits */
static inline uint64_t br_peek(const BitReader *b) {
    size_t i = b->pos >> 3;
    uint64_t v = 0;
    if (i + 8 <= b->len) {
        v = (uint64_t)be32(b->p + i) << 32 | be32(b->p + i + 4);
    } else {
        for (size_t k = 0; k < 8; k++) v = v << 8 | (i + k < b->len ? b->p[i + k] : 0);
    }
    return v << (b->pos & 7);
}

/* The next n bits, up to 32 */
static inline uint32_t br_bits(BitReader *b, int n) {
    if (n == 0) return 0;
    uint32_t v = (uint32_t)(br_peek(b) >> (64 - n));
    b->pos += (size_t)n;
    return v;
}

/* The same as a signed number */
static inline int32_t br_sbits(BitReader *b, int n) {
    int32_t v = (int32_t)((int64_t)br_peek(b) >> (64 - n));
    b->pos += (size_t)n;
    return v;
}

/* Has more been read than there was? */
static inline int br_over(const BitReader *b) { return b->pos > b->len * 8; }

#endif
