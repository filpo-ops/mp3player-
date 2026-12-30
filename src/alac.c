/* ALAC, Apple's lossless codec: packets into samples.
 *
 * A packet has one element for each channel or pair of channels. The samples are
 * predicted from those before them by a filter that adapts as it goes, what the
 * prediction missed is stored in an adaptive Golomb-Rice code, and a pair can be
 * stored as a mix and a difference. All arithmetic wraps at 32 bits, as it does in
 * the encoder. */
#include "alac.h"

/* ---- bits, most significant first; zeros past the end ---- */
typedef struct { const uint8_t *p; size_t len, pos; } AlacBits;   /* pos in bits */

static uint64_t peek(const AlacBits *b) {   /* at least 57 valid bits, at the top */
    size_t i = b->pos >> 3;
    uint64_t v = 0;
    if (i + 8 <= b->len) {
        v = (uint64_t)be32(b->p + i) << 32 | be32(b->p + i + 4);
    } else {
        for (size_t k = 0; k < 8; k++) v = v << 8 | (i + k < b->len ? b->p[i + k] : 0);
    }
    return v << (b->pos & 7);
}

static uint32_t bits(AlacBits *b, int n) {
    if (n == 0) return 0;
    uint32_t v = (uint32_t)(peek(b) >> (64 - n));
    b->pos += (size_t)n;
    return v;
}

static int32_t sbits(AlacBits *b, int n) {
    int32_t v = (int32_t)((int64_t)peek(b) >> (64 - n));
    b->pos += (size_t)n;
    return v;
}

/* The low n bits of v as a signed number */
static int32_t extend(uint32_t v, int n) {
    return (int32_t)(v << (32 - n)) >> (32 - n);
}

/* ============================================================================
 * THE RESIDUAL
 * ============================================================================ */
#define RICE_ONES 9   /* this many 1 bits in a row: the number follows as it is */

/* A number in the Golomb code of parameter k, in which the divisor is 2^k - 1 (or 2^limit
 * - 1, if that is less); raw is how many bits it has when it is stored as it is */
static uint32_t rice(AlacBits *b, int k, int limit, int raw) {
    uint64_t v = peek(b);
    int ones = (~v) ? __builtin_clzll(~v) : 64;
    if (ones >= RICE_ONES) {
        b->pos += RICE_ONES;
        return bits(b, raw);
    }
    b->pos += (size_t)ones + 1;
    if (k == 1) return (uint32_t)ones;
    uint32_t rest = (uint32_t)(v << (ones + 1) >> (64 - k)), base = (uint32_t)ones * ((1u << (k < limit ? k : limit)) - 1);
    if (rest < 2) {   /* a rest of 0 is one bit shorter */
        b->pos += (size_t)k - 1;
        return base;
    }
    b->pos += (size_t)k;
    return base + rest - 1;
}

/* n numbers of up to size bits. mean follows how big they are, in 1/512, and with it
 * the parameter; when they are close to zero, runs of zeros are stored as a length. */
static int residual(const AlacDec *a, AlacBits *b, int mult, int size, int n, int32_t *out) {
    uint32_t mean = (uint32_t)a->rice_start;
    int plus = 0;   /* after a run of zeros the next number is not zero: it is stored less 1 */
    for (int i = 0; i < n; ) {
        int k = 31 - __builtin_clz((mean >> 9) + 3);
        if (k > a->rice_limit) k = a->rice_limit;
        uint32_t v = rice(b, k, a->rice_limit, size), u = v + (uint32_t)plus;
        uint32_t half = (u >> 1) + (u & 1);
        out[i++] = (int32_t)((u & 1) ? 0u - half : half);   /* 0, -1, 1, -2, 2, ... */
        mean = (v > 0xFFFF) ? 0xFFFF : (uint32_t)mult * u + mean - ((uint32_t)mult * mean >> 9);
        plus = 0;
        if (mean >= 128 || i >= n) continue;
        k = (mean ? __builtin_clz(mean) : 32) - 24 + (int)((mean + 16) >> 6);
        uint32_t zeros = rice(b, k, a->rice_limit, 16);
        if (zeros > (uint32_t)(n - i)) return 0;
        memset(out + i, 0, sizeof(int32_t) * zeros);
        i += (int)zeros;
        plus = zeros < 0xFFFF;
        mean = 0;
    }
    return b->pos <= b->len * 8;
}

/* ============================================================================
 * THE PREDICTOR
 * ============================================================================ */
typedef struct { int mode, shift, mult, order; int16_t coef[32]; } AlacFilter;

static void read_filter(AlacBits *b, AlacFilter *f) {
    f->mode = (int)bits(b, 4);
    f->shift = (int)bits(b, 4);
    f->mult = (int)bits(b, 3);
    f->order = (int)bits(b, 5);
    for (int i = 0; i < f->order; i++) f->coef[i] = (int16_t)bits(b, 16);
}

/* Each sample is the one before it plus what in has */
static void add_up(const int32_t *in, int n, int size, int32_t *out) {
    out[0] = in[0];
    for (int i = 1; i < n; i++) out[i] = extend((uint32_t)in[i] + (uint32_t)out[i - 1], size);
}

/* in is what the prediction missed. The filter works on the differences to the sample
 * just before those it looks at, and each miss turns its coefficients one step the way
 * that would have made it smaller. */
static void predict(AlacFilter *f, const int32_t *in, int n, int size, int32_t *out) {
    int order = f->order;
    if (order == 0) {
        memmove(out, in, sizeof(int32_t) * (size_t)n);
        return;
    }
    if (order == 31 || n <= order + 1) { add_up(in, n, size, out); return; }
    add_up(in, order + 1, size, out);
    uint32_t round = f->shift ? 1u << (f->shift - 1) : 0;
    for (int i = order + 1; i < n; i++) {
        const int32_t *last = out + i - 1;
        uint32_t base = (uint32_t)out[i - order - 1], sum = 0;
        for (int k = 0; k < order; k++) sum += (uint32_t)(int32_t)f->coef[k] * ((uint32_t)last[-k] - base);
        int32_t miss = in[i];
        out[i] = extend((uint32_t)miss + base + (uint32_t)((int32_t)(sum + round) >> f->shift), size);
        if (miss == 0) continue;
        int up = (miss < 0) ? 1 : -1;
        for (int k = order - 1; k >= 0; k--) {
            int32_t d = (int32_t)(base - (uint32_t)last[-k]);
            int sign = (d > 0) - (d < 0);
            f->coef[k] = (int16_t)(f->coef[k] + up * sign);
            /* |d|, with the sign of the miss, is rounded down after the shift */
            uint32_t step = (uint32_t)(sign * -up) * (uint32_t)d;
            miss = (int32_t)((uint32_t)miss - (uint32_t)(order - k) * (uint32_t)((int32_t)step >> f->shift));
            if (up > 0 ? miss >= 0 : miss <= 0) break;
        }
    }
}

/* ============================================================================
 * PACKETS
 * ============================================================================ */

/* One element: a channel, or a pair of them, into a->sample; its samples per channel */
static int element(AlacDec *a, AlacBits *b, int pair) {
    int ch = pair ? 2 : 1, n = a->frame;
    bits(b, 4 + 12);   /* its number, and nothing */
    int has_length = (int)bits(b, 1), low = (int)bits(b, 2) * 8, plain = (int)bits(b, 1);
    if (has_length) {
        uint32_t len = bits(b, 32);
        if (len == 0 || len > (uint32_t)a->frame) return 0;
        n = (int)len;
    }
    if (plain) {
        if ((size_t)n * (size_t)ch * (size_t)a->bits > b->len * 8 - (b->pos < b->len * 8 ? b->pos : b->len * 8)) return 0;
        for (int i = 0; i < n; i++)
            for (int c = 0; c < ch; c++) a->sample[c][i] = sbits(b, a->bits);
        return n;
    }
    /* The difference of a pair needs one more bit */
    int size = a->bits - low + (pair ? 1 : 0);
    if (low > 16 || size < 1 || size > 32) return 0;
    int mix_shift = (int)bits(b, 8), mix = extend(bits(b, 8), 8);
    if (mix_shift > 31) return 0;
    AlacFilter f[2];
    for (int c = 0; c < ch; c++) read_filter(b, &f[c]);
    AlacBits lows = *b;
    b->pos += (size_t)low * (size_t)n * (size_t)ch;
    for (int c = 0; c < ch; c++) {
        if (!residual(a, b, a->rice_mult * f[c].mult / 4, size, n, a->residual)) return 0;
        if (f[c].mode) add_up(a->residual, n, size, a->residual);
        predict(&f[c], a->residual, n, size, a->sample[c]);
    }
    if (pair && mix) {
        int32_t *l = a->sample[0], *r = a->sample[1];
        for (int i = 0; i < n; i++) {
            uint32_t d = (uint32_t)r[i];
            uint32_t left = (uint32_t)l[i] + d - (uint32_t)((int32_t)((uint32_t)mix * d) >> mix_shift);
            l[i] = (int32_t)left;
            r[i] = (int32_t)(left - d);
        }
    }
    if (low) {
        for (int i = 0; i < n; i++)
            for (int c = 0; c < ch; c++) a->sample[c][i] = (int32_t)((uint32_t)a->sample[c][i] << low | bits(&lows, low));
    }
    return n;
}

/* Where the channels of a packet go, by how many there are. ALAC has them as MPEG-4
 * does: the centre, the front pairs, the pairs behind, the one behind, the bass. */
static const uint8_t PLACE[8][8] = {
    { 0 }, { 0, 1 }, { 2, 0, 1 }, { 2, 0, 1, 3 }, { 2, 0, 1, 3, 4 }, { 2, 0, 1, 4, 5, 3 },
    { 2, 0, 1, 4, 5, 6, 3 }, { 2, 6, 7, 0, 1, 4, 5, 3 }
};

int alac_decode(AlacDec *a, const uint8_t *p, size_t len, int32_t *out) {
    AlacBits b = { p, len, 0 };
    int done = 0, n = 0, nch = a->channels;
    int32_t top = (int32_t)((1u << (a->bits - 1)) - 1);
    while (done < nch && b.pos + 3 <= len * 8) {
        uint32_t type = bits(&b, 3), skip = 0;
        if (type == 0 || type == 1 || type == 3) {   /* a channel, a pair, a bass channel */
            int ch = (type == 1) ? 2 : 1;
            if (done + ch > nch) return 0;
            int got = element(a, &b, ch == 2);
            if (got == 0 || (done && got != n)) return 0;
            n = got;
            for (int c = 0; c < ch; c++) {
                int32_t *to = out + PLACE[nch - 1][done + c];
                const int32_t *from = a->sample[c];
                for (int i = 0; i < n; i++, to += nch) {
                    int32_t v = from[i];
                    if (v > top) v = top; else if (v < -top - 1) v = -top - 1;   /* only when damaged */
                    *to = (a->bits > 24) ? v >> (a->bits - 24) : (int32_t)((uint32_t)v << (24 - a->bits));
                }
            }
            done += ch;
        } else if (type == 4) {                      /* data */
            bits(&b, 4);
            uint32_t align = bits(&b, 1);
            skip = bits(&b, 8);
            if (skip == 255) skip += bits(&b, 8);
            if (align) b.pos = (b.pos + 7) & ~(size_t)7;
        } else if (type == 6) {                      /* filling */
            skip = bits(&b, 4);
            if (skip == 15) skip += bits(&b, 8) - 1;
        } else {
            break;                                   /* the end, or nothing an encoder writes */
        }
        b.pos += (size_t)skip * 8;
    }
    return (done == nch) ? n : 0;
}

AlacDec *alac_open(const uint8_t *config, size_t len) {
    if (len < 24) return NULL;
    uint32_t frame = be32(config), rate = be32(config + 20);
    int depth = config[5], channels = config[9];
    if (config[4] != 0 || frame < 1 || frame > 65536 || (depth != 16 && depth != 20 && depth != 24 && depth != 32) ||
        channels < 1 || channels > 8 || rate < 1000 || rate > 768000) return NULL;
    AlacDec *a = (AlacDec *)calloc(1, sizeof(AlacDec));
    if (!a) return NULL;
    a->frame = (int)frame;
    a->bits = depth;
    a->channels = channels;
    a->rate = (int)rate;
    a->rice_mult = config[6];
    a->rice_start = config[7];
    a->rice_limit = config[8] < 24 ? config[8] : 24;   /* no mean asks for more */
    if (a->rice_limit < 1) a->rice_limit = 1;          /* 0 in files with nothing but plain samples */
    a->residual = (int32_t *)malloc(sizeof(int32_t) * frame);
    a->sample[0] = (int32_t *)malloc(sizeof(int32_t) * frame);
    a->sample[1] = (int32_t *)malloc(sizeof(int32_t) * frame);
    if (!a->residual || !a->sample[0] || !a->sample[1]) { alac_close(a); return NULL; }
    return a;
}

void alac_close(AlacDec *a) {
    if (!a) return;
    free(a->residual);
    free(a->sample[0]);
    free(a->sample[1]);
    free(a);
}
