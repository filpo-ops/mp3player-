/* AAC packets made up at random, with everything the format has: a bit writer's opposite
 * of src/aac.c, for the tests. The codes come from the same tables; that those are right,
 * and that packets mean what they should, was checked against ffmpeg's decoder. */
#ifndef AAC_FRAMES_H
#define AAC_FRAMES_H

#include "common.h"
#include "aac_tables.h"
#include "bitwriter.h"

static uint32_t f_seed = 1;
static inline int f_rand(int n) {   /* 0 .. n - 1 */
    f_seed = f_seed * 1664525u + 1013904223u;
    return (int)((uint64_t)f_seed * (uint32_t)n >> 32);
}

static const uint16_t *const F_CODES[12] = { AAC_CODES_0, AAC_CODES_1, AAC_CODES_2, AAC_CODES_3, AAC_CODES_4, AAC_CODES_5,
                                             AAC_CODES_6, AAC_CODES_7, AAC_CODES_8, AAC_CODES_9, AAC_CODES_10, AAC_CODES_11 };
static const int F_COUNT[12] = { 121, 81, 81, 81, 81, 81, 81, 64, 64, 169, 169, 289 };
static const int F_MOST[12] = { 0, 1, 1, 2, 2, 4, 4, 7, 7, 12, 12, 8191 };

/* Write the code that value has in a book */
static inline void f_code(BitWriter *w, int book, int value) {
    uint32_t at = 0;
    for (int i = 0; i < F_COUNT[book]; i++) {
        int len = F_CODES[book][i] >> 9;
        if ((F_CODES[book][i] & 511) == value) { bw_put(w, at >> (20 - len), len); return; }
        at += 1u << (20 - len);
    }
    printf("no code for %d in book %d\n", value, book);
    exit(2);
}

/* What may be in the packets */
enum { F_NOISE = 1, F_DIRECTION = 2, F_TNS = 4, F_PULSES = 8, F_SHORT = 16, F_LOUD = 32 };

typedef struct { int blocks, shape, max_band, groups, group_len[8], bands; const uint16_t *at; } FrameLayout;

static int f_last[2];   /* the kind of block each channel had last: long and short ones only meet through
                       * the two kinds in between */

static inline void f_layout(BitWriter *w, FrameLayout *l, int rate, int with, int channel) {
    memset(l, 0, sizeof(*l));
    int from_short = f_last[channel] == 1 || f_last[channel] == 2;
    l->blocks = !(with & F_SHORT) ? 0 : from_short ? 2 + f_rand(2) : f_rand(2);
    f_last[channel] = l->blocks;
    l->shape = f_rand(2);
    int brief = l->blocks == 2;
    l->bands = AAC_RATES[rate].n[brief];
    l->at = AAC_RATES[rate].bands[brief];
    l->max_band = f_rand(8) ? 1 + f_rand(l->bands) : l->bands;
    bw_put(w, 0, 1);
    bw_put(w, (uint32_t)l->blocks, 2);
    bw_put(w, (uint32_t)l->shape, 1);
    bw_put(w, (uint32_t)l->max_band, brief ? 4 : 6);
    l->groups = 1;
    l->group_len[0] = 1;
    for (int i = 0; i < 7 && brief; i++) {
        int joined = f_rand(2);
        bw_put(w, (uint32_t)joined, 1);
        if (joined) l->group_len[l->groups - 1]++;
        else l->group_len[l->groups++] = 1;
    }
    if (!brief) bw_put(w, 0, 1);
}

static inline void f_channel(BitWriter *w, FrameLayout *l, int rate, int with, int shared, int right) {
    static int line[1024];
    int book[8][64], factor[8][64], gain = 0;
    BitWriter own = { 0 };   /* the layout comes after the gain, which is known only later */
    if (!shared) f_layout(&own, l, rate, with, right);
    int brief = l->blocks == 2;
    /* the lines, and then a factor for each band that brings them to about the same loudness */
    int level = (with & F_LOUD) ? 172 : 160;
    for (int g = 0, first = 0; g < l->groups; first += l->group_len[g++])
        for (int k = 0; k < l->max_band; k++) {
            int b = (k && f_rand(3)) ? book[g][k - 1] : f_rand(16), top = 0;
            if (b == 12 || (b == 13 && !(with & F_NOISE)) || (b > 13 && !(right && (with & F_DIRECTION)))) b = f_rand(12);
            book[g][k] = b;
            int limit = b == 11 ? (f_rand(3) ? 40 : f_rand(4) ? 600 : 8191) : b < 12 ? F_MOST[b] : 0;
            for (int win = first; win < first + l->group_len[g]; win++)
                for (int i = l->at[k]; i < l->at[k + 1]; i++) {
                    int v = f_rand(3) ? f_rand(2 * limit + 1) - limit : 0;
                    line[win * 128 + i] = v;
                    if (abs(v) > top) top = abs(v);
                }
            factor[g][k] = b > 13 ? f_rand(30) - 10 : b == 13 ? 60 + f_rand(10)
                         : level - (top > 1 ? (int)(16.0 / 3 * log2(top)) : 0) - f_rand(8) - (brief ? 6 : 0);
            if (!gain && b && b < 12) gain = factor[g][k];
        }
    if (!gain) gain = 100;
    bw_put(w, (uint32_t)gain, 8);
    for (size_t i = 0; i < own.len; i++) bw_put(w, own.buf[i], 8);
    if (own.nacc) bw_put(w, (uint32_t)(own.acc & ((1u << own.nacc) - 1)), own.nacc);
    free(own.buf);
    int bits = brief ? 3 : 5, more = (1 << bits) - 1;
    for (int g = 0; g < l->groups; g++)
        for (int k = 0, end; k < l->max_band; k = end) {
            for (end = k + 1; end < l->max_band && book[g][end] == book[g][k]; end++) { }
            bw_put(w, (uint32_t)book[g][k], 4);
            int len = end - k;
            for (; len >= more; len -= more) bw_put(w, (uint32_t)more, bits);
            bw_put(w, (uint32_t)len, bits);
        }
    int noise = gain - 90, direction = 0, first_noise = 1, scale = gain;
    for (int g = 0; g < l->groups; g++)
        for (int k = 0; k < l->max_band; k++) {
            int b = book[g][k], *last = b == 13 ? &noise : b > 13 ? &direction : &scale, step = factor[g][k] - *last;
            if (b == 0) continue;
            if (b == 13 && first_noise) { bw_put(w, (uint32_t)(step + 256), 9); first_noise = 0; }
            else {
                if (step > 60) step = 60;
                if (step < -60) step = -60;
                f_code(w, 0, step + 60);
            }
            *last += step;
        }
    /* pulses: up to four within 80 lines, and no further than there are bands */
    int room = 0;
    while (room < l->max_band && l->at[room] + 80 <= l->at[l->max_band]) room++;
    int pulses = (with & F_PULSES) && !brief && room && f_rand(2);
    bw_put(w, (uint32_t)pulses, 1);
    if (pulses) {
        int n = f_rand(4), band = f_rand(room);
        bw_put(w, (uint32_t)n, 2);
        bw_put(w, (uint32_t)band, 6);
        for (int i = 0; i <= n; i++) { bw_put(w, (uint32_t)f_rand(16) + (i ? 1 : 0), 5); bw_put(w, (uint32_t)f_rand(16), 4); }
    }
    int tns = (with & F_TNS) && f_rand(2);
    bw_put(w, (uint32_t)tns, 1);
    for (int win = 0; win < (brief ? 8 : 1) && tns; win++) {
        int n = f_rand(brief ? 2 : 4), fine = f_rand(2);
        bw_put(w, (uint32_t)n, brief ? 1 : 2);
        if (n) bw_put(w, (uint32_t)fine, 1);
        for (int f = 0; f < n; f++) {
            int order = f_rand(brief ? 8 : 13), less = f_rand(2);
            bw_put(w, (uint32_t)f_rand(brief ? 16 : 30), brief ? 4 : 6);
            bw_put(w, (uint32_t)order, brief ? 3 : 5);
            if (!order) continue;
            bw_put(w, (uint32_t)f_rand(2), 1);
            bw_put(w, (uint32_t)less, 1);
            for (int i = 0; i < order; i++) bw_put(w, (uint32_t)(f_rand(5) - 2), 3 + fine - less);
        }
    }
    bw_put(w, 0, 1);
    for (int g = 0, first = 0; g < l->groups; first += l->group_len[g++])
        for (int k = 0; k < l->max_band; k++) {
            int b = book[g][k], size = b < 5 ? 4 : 2, base = b < 3 || (b > 4 && b < 7) ? 2 * F_MOST[b] + 1 : b == 11 ? 17 : b < 12 ? F_MOST[b] + 1 : 0;
            int is_signed = b < 3 || b == 5 || b == 6;
            if (b == 0 || b > 11) continue;
            for (int win = first; win < first + l->group_len[g]; win++)
                for (int i = l->at[k]; i < l->at[k + 1]; i += size) {
                    const int *v = &line[win * 128 + i];
                    int value = 0;
                    for (int j = 0; j < size; j++) {
                        int d = is_signed ? v[j] + F_MOST[b] : abs(v[j]) > 16 ? 16 : abs(v[j]);
                        value = value * base + d;
                    }
                    f_code(w, b, value);
                    for (int j = 0; j < size && !is_signed; j++) if (v[j]) bw_put(w, v[j] < 0, 1);
                    for (int j = 0; j < size && b == 11; j++) {
                        if (abs(v[j]) < 16) continue;
                        int n = 31 - __builtin_clz((uint32_t)abs(v[j]));
                        bw_put(w, ((1u << (n - 4)) - 1) << 1, n - 3);
                        bw_put(w, (uint32_t)abs(v[j]) - (1u << n), n);
                    }
                }
        }
}

/* A packet of one channel or a pair at rate number rate */
static inline void f_packet(BitWriter *w, int rate, int channels, int with) {
    FrameLayout a, b;
    if (f_rand(4) == 0) { bw_put(w, 6, 3); bw_put(w, 3, 4); bw_put(w, 0, 24); }   /* filling */
    if (f_rand(4) == 0) { bw_put(w, 4, 3); bw_put(w, 0, 4); bw_put(w, 1, 1); bw_put(w, 2, 8); bw_align(w); bw_put(w, 0xFFFF, 16); }
    bw_put(w, channels == 2, 3);
    bw_put(w, 0, 4);
    if (channels == 1) {
        f_channel(w, &a, rate, with, 0, 0);
    } else {
        int alike = (f_last[0] == 1 || f_last[0] == 2) == (f_last[1] == 1 || f_last[1] == 2), shared = alike && f_rand(3) > 0;
        bw_put(w, (uint32_t)shared, 1);
        if (shared) {
            f_layout(w, &a, rate, with, 0);
            f_last[1] = f_last[0];
            int mask = f_rand((with & F_DIRECTION) ? 2 : 3);
            bw_put(w, (uint32_t)mask, 2);
            for (int i = 0; i < a.groups * a.max_band && mask == 1; i++) bw_put(w, (uint32_t)f_rand(2), 1);
            b = a;
        }
        f_channel(w, &a, rate, with, shared, 0);
        f_channel(w, &b, rate, shared ? with : with & ~F_DIRECTION, shared, 1);
    }
    bw_put(w, 7, 3);
    bw_align(w);
}

#endif
