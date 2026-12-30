/* ALAC: files ffmpeg wrote come out as what went in, bit for bit; so do packets made
 * here, with what the format has and ffmpeg does not write; damaged ones are refused */
#include "test.h"
#include "alac.h"
#include "bitwriter.h"
#include "m4a.h"
#include "mp4.h"
#include "signal_at.h"

/* Decode a whole file, all channels; the caller frees it */
static int32_t *decode_all(const uint8_t *buf, size_t size, AlacDec **a, long *n) {
    Mp4 *m = mp4_open(buf, size);
    *n = 0;
    *a = m ? alac_open(m->config, m->config_len) : NULL;
    if (!*a) { mp4_close(m); return NULL; }
    int32_t *all = (int32_t *)calloc((size_t)m->n * (size_t)(*a)->frame * (size_t)(*a)->channels, sizeof(int32_t));
    for (int i = 0; i < m->n; i++) {
        int got = alac_decode(*a, buf + m->packets[i].offset, m->packets[i].len, all + *n * (*a)->channels);
        CHECK(got > 0 && (uint64_t)*n == m->packets[i].first, "packet %d: %d samples at %ld", i, got, *n);
        *n += got;
    }
    CHECK((uint64_t)*n == m->total, "%ld samples, the file says %llu", *n, (unsigned long long)m->total);
    mp4_close(m);
    return all;
}

static void check_file(const char *name, int rate, int channels, int bits, long want) {
    char path[256];
    snprintf(path, sizeof(path), "tests/data/%s", name);
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL, "%s is there", name);
    if (!f) return;
    static uint8_t buf[1 << 17];
    size_t size = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    AlacDec *a;
    long n, bad = 0;
    int32_t *all = decode_all(buf, size, &a, &n);
    CHECK(all && a->rate == rate && a->channels == channels && a->bits == bits, "%s: %d Hz, %d channels, %d bits", name,
          a ? a->rate : 0, a ? a->channels : 0, a ? a->bits : 0);
    CHECK(n == want, "%s: %ld samples, not %ld", name, n, want);
    for (long i = 0; i < n && all; i++)
        for (int c = 0; c < channels; c++)
            bad += all[i * channels + c] != (int32_t)((uint32_t)(signal_at(c, i) >> (24 - bits)) << (24 - bits));
    CHECK(bad == 0, "%s: %ld samples differ", name, bad);
    free(all);
    alac_close(a);
}

/* ---- an encoder for the rest: the decoder's steps the other way round ---- */
typedef struct {
    const char *name;
    int pair, bits, plain, n;
    int order, mode, shift, mult, mix_shift, mix, low;
    int extras;   /* elements without sound before and after */
} Shape;

static int32_t cut(int64_t v, int n) { return (int32_t)((uint32_t)v << (32 - n)) >> (32 - n); }

static void put_rice(BitWriter *w, uint32_t v, int k, int raw) {
    uint32_t m = (1u << k) - 1, ones = v / m, rest = v % m;
    if (ones >= 9) { bw_put(w, 0x1FF, 9); bw_put(w, v, raw); return; }
    bw_put(w, ((1u << ones) - 1) << 1, (int)ones + 1);
    if (k > 1) bw_put(w, rest ? rest + 1 : 0, rest ? k : k - 1);
}

static void put_residual(BitWriter *w, const int32_t *r, int n, int mult, int size) {
    uint32_t mean = 10;
    int plus = 0;
    for (int i = 0; i < n; ) {
        int k = 31 - __builtin_clz((mean >> 9) + 3);
        uint32_t u = r[i] >= 0 ? (uint32_t)r[i] * 2 : (uint32_t)-(int64_t)r[i] * 2 - 1, v = u - (uint32_t)plus;
        put_rice(w, v, k > 14 ? 14 : k, size);
        i++;
        mean = v > 0xFFFF ? 0xFFFF : (uint32_t)mult * u + mean - ((uint32_t)mult * mean >> 9);
        plus = 0;
        if (mean >= 128 || i >= n) continue;
        k = (mean ? __builtin_clz(mean) : 32) - 24 + (int)((mean + 16) >> 6);
        int zeros = 0;
        while (i + zeros < n && zeros < 0xFFFF && r[i + zeros] == 0) zeros++;
        put_rice(w, (uint32_t)zeros, k, 16);
        i += zeros;
        plus = zeros < 0xFFFF;
        mean = 0;
    }
}

/* What the predictor misses in x, with the coefficients turned as the decoder does */
static void forward(const int32_t *x, int n, int size, int order, int shift, int16_t *coef, int32_t *r) {
    r[0] = x[0];
    for (int i = 1; i < n; i++) {
        if (order == 0) { r[i] = x[i]; continue; }
        if (order == 31 || i <= order) { r[i] = cut((int64_t)x[i] - x[i - 1], size); continue; }
        int64_t base = x[i - order - 1], sum = shift ? 1 << (shift - 1) : 0;
        for (int k = 0; k < order; k++) sum += coef[k] * (x[i - 1 - k] - base);
        r[i] = cut(x[i] - base - ((int32_t)sum >> shift), size);
        int64_t miss = r[i];
        for (int k = order - 1; k >= 0 && miss != 0; k--) {
            int64_t d = base - x[i - 1 - k];
            int sign = (d > 0) - (d < 0), way = r[i] > 0 ? 1 : -1;
            coef[k] = (int16_t)(coef[k] - way * sign);
            miss -= (order - k) * ((int64_t)(way * llabs(d)) >> shift);
            if (way > 0 ? miss <= 0 : miss >= 0) break;
        }
    }
}

#define FRAME 4096

/* The packet for samples at .. at + n of the signal */
static void put_packet(BitWriter *w, const Shape *s, int n, long at) {
    static int32_t x[2][FRAME], r[FRAME], r2[FRAME];
    int ch = s->pair ? 2 : 1, size = s->bits - s->low + (s->pair ? 1 : 0);
    if (s->extras) {
        bw_put(w, 6, 3); bw_put(w, 15, 4); bw_put(w, 6, 8);               /* filling: 15 + 6 - 1 bytes */
        for (int i = 0; i < 20; i++) bw_put(w, 0xA5, 8);
        bw_put(w, 4, 3); bw_put(w, 0, 4); bw_put(w, 1, 1); bw_put(w, 3, 8);   /* data, from a whole byte on */
        bw_align(w);
        for (int i = 0; i < 3; i++) bw_put(w, 0xFF, 8);
    }
    bw_put(w, s->pair ? 1 : 0, 3);
    bw_put(w, 0, 16);
    bw_put(w, n != FRAME, 1);
    bw_put(w, (uint32_t)s->low / 8, 2);
    bw_put(w, (uint32_t)s->plain, 1);
    if (n != FRAME) bw_put(w, (uint32_t)n, 32);
    /* 32-bit samples get low bits of their own, which the player will not show */
    for (int i = 0; i < n; i++)
        for (int c = 0; c < ch; c++) {
            int32_t v = signal_at(c, at + i);
            x[c][i] = (s->bits == 32) ? (int32_t)((uint32_t)v << 8 | ((uint32_t)i * 37 & 255)) : v >> (24 - s->bits);
        }
    if (s->plain) {
        for (int i = 0; i < n; i++) for (int c = 0; c < ch; c++) bw_put(w, (uint32_t)x[c][i], s->bits);
    } else {
        bw_put(w, (uint32_t)s->mix_shift, 8);
        bw_put(w, (uint32_t)s->mix, 8);
        int16_t coef[2][32];
        for (int c = 0; c < ch; c++) {
            bw_put(w, (uint32_t)s->mode, 4); bw_put(w, (uint32_t)s->shift, 4);
            bw_put(w, (uint32_t)s->mult, 3); bw_put(w, (uint32_t)s->order, 5);
            for (int k = 0; k < s->order; k++) {
                coef[c][k] = (int16_t)(k == 0 ? 300 : k == 1 ? -200 : 50 - k);
                bw_put(w, (uint32_t)coef[c][k], 16);
            }
        }
        for (int i = 0; i < n && s->low; i++)
            for (int c = 0; c < ch; c++) { bw_put(w, (uint32_t)x[c][i], s->low); x[c][i] >>= s->low; }
        for (int i = 0; i < n && s->pair && s->mix; i++) {
            int64_t l = x[0][i], d = l - x[1][i];
            x[0][i] = (int32_t)(l - d + ((s->mix * d) >> s->mix_shift));
            x[1][i] = (int32_t)d;
        }
        for (int c = 0; c < ch; c++) {
            forward(x[c], n, size, s->order, s->shift, coef[c], r);
            r2[0] = r[0];
            for (int i = 1; i < n; i++) r2[i] = s->mode ? cut((int64_t)r[i] - r[i - 1], size) : r[i];
            put_residual(w, r2, n, 40 * s->mult / 4, size);
        }
    }
    if (s->extras) { bw_put(w, 6, 3); bw_put(w, 2, 4); bw_put(w, 0, 16); }
    bw_put(w, 7, 3);
    bw_align(w);
}

static void check_shape(const Shape *s) {
    BitWriter w;
    memset(&w, 0, sizeof(w));
    uint32_t sizes[4];
    int lens[4] = { FRAME, FRAME, FRAME, s->n }, ch = s->pair ? 2 : 1;
    long at = 0;
    for (int i = 0; i < 4; i++) {
        size_t from = w.len;
        put_packet(&w, s, lens[i], at);
        sizes[i] = (uint32_t)(w.len - from);
        at += lens[i];
    }
    M4aSpec spec;
    memset(&spec, 0, sizeof(spec));
    spec.rate = 48000;
    spec.channels = ch;
    spec.bits = s->bits;
    spec.frame = FRAME;
    spec.data = w.buf;
    spec.sizes = sizes;
    spec.n = 4;
    spec.last = (uint32_t)s->n;
    Buf b = m4a_build(&spec);
    const char *keep = getenv("KEEP_ALAC");   /* a folder, to have another decoder read them */
    if (keep) {
        char path[512];
        snprintf(path, sizeof(path), "%s/%s.m4a", keep, s->name);
        FILE *f = fopen(path, "wb");
        if (f) { fwrite(b.p, 1, b.len, f); fclose(f); }
    }
    AlacDec *a;
    long n, bad = 0;
    int32_t *all = decode_all(b.p, b.len, &a, &n);
    CHECK(all && n == at, "%s: %ld samples, not %ld", s->name, n, at);
    int drop = s->bits < 24 ? 24 - s->bits : 0;
    for (long i = 0; i < n && all; i++)
        for (int c = 0; c < ch; c++) bad += all[i * ch + c] != (int32_t)((uint32_t)(signal_at(c, i) >> drop) << drop);
    CHECK(bad == 0, "%s: %ld samples differ", s->name, bad);

    /* The first packet cut short or with bits turned over: an answer, whatever it is */
    static int32_t out[FRAME * 2];
    if (a) {
        CHECK(alac_decode(a, w.buf, sizes[0] / 2, out) == 0, "%s: half a packet", s->name);
        CHECK(alac_decode(a, w.buf, 0, out) == 0, "%s: no packet", s->name);
        uint32_t seed = 5;
        for (int k = 0; k < 200; k++) {
            seed = seed * 1664525u + 1013904223u;
            size_t byte = (seed >> 8) % (k < 100 ? 64 : sizes[0]);
            uint8_t was = w.buf[byte];
            w.buf[byte] ^= (uint8_t)(1 << (seed >> 5 & 7));
            int got = alac_decode(a, w.buf, sizes[0], out);
            CHECK(got >= 0 && got <= FRAME, "%s: %d samples out of a damaged packet", s->name, got);
            w.buf[byte] = was;
        }
    }
    free(all);
    alac_close(a);
    free(b.p);
    free(w.buf);
}

int main(void) {
    check_file("alac_16.m4a", 44100, 2, 16, 9500);
    check_file("alac_24.m4a", 96000, 2, 24, 9500);
    check_file("alac_mono.m4a", 22050, 1, 16, 9500);
    check_file("alac_51.m4a", 48000, 6, 16, 5000);
    check_file("alac_plain.m4a", 44100, 2, 16, 5000);

    /*    name          pair bits plain  n   order mode shift mult mix_shift mix low extras */
    static const Shape SHAPES[] = {
        { "plain20",       1, 20,  1, 1000,  0,  0,  0, 0,  0,  0,  0, 0 },
        { "plain24_mono",  0, 24,  1,  777,  0,  0,  0, 0,  0,  0,  0, 0 },
        { "plain32",       1, 32,  1, 1000,  0,  0,  0, 0,  0,  0,  0, 0 },
        { "order0",        1, 16,  0, 1000,  0,  0,  9, 4,  0,  0,  0, 0 },
        { "order1",        0, 16,  0, 1000,  1,  0,  9, 4,  0,  0,  0, 0 },
        { "order8",        1, 16,  0,    5,  8,  0,  9, 4,  2,  1,  0, 0 },
        { "order30",       1, 20,  0,   31, 30,  0,  9, 4,  2,  3,  0, 0 },
        { "order31",       1, 16,  0, 1000, 31,  0,  9, 4,  0,  0,  0, 0 },
        { "twice",         1, 16,  0, 1000,  4, 15,  9, 4,  0,  0,  0, 0 },
        { "twice31",       0, 20,  0, 1000, 31, 15,  9, 2,  0,  0,  0, 0 },
        { "mix_negative",  1, 20,  0, 1000,  4,  0,  9, 4,  2, -1,  0, 0 },
        { "low8",          1, 24,  0, 1000,  4,  0,  9, 4,  2,  1,  8, 0 },
        { "low8_of_16",    0, 16,  0, 1000,  4,  0,  9, 4,  0,  0,  8, 0 },
        { "low16",         1, 32,  0, 1000,  4,  0,  9, 4,  2,  2, 16, 0 },
        { "low8_of_32",    1, 32,  0, 1000,  4,  0,  9, 4,  2,  2,  8, 0 },
        { "one_sample",    1, 16,  0,    1,  4,  0,  9, 4,  0,  0,  0, 0 },
        { "extras",        1, 16,  0, 1000,  4,  0,  9, 4,  2,  1,  0, 1 },
        { "extras_plain",  0, 16,  1, 1000,  0,  0,  0, 0,  0,  0,  0, 1 },
    };
    for (size_t i = 0; i < sizeof(SHAPES) / sizeof(SHAPES[0]); i++) check_shape(&SHAPES[i]);

    uint8_t cfg[24] = { 0, 0, 16, 0, 0, 16, 40, 10, 14, 2, 0, 255, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xAC, 0x44 };
    AlacDec *a = alac_open(cfg, 24);
    CHECK(a && a->frame == 4096 && a->rate == 44100, "a setup that is right");
    alac_close(a);
    CHECK(!alac_open(cfg, 23), "a short setup");
    static const struct { int at, v; const char *what; } WRONG[] = {
        { 0, 1, "a huge frame" }, { 2, 0, "no frame" }, { 4, 1, "a newer version" }, { 5, 17, "17 bits" },
        { 9, 0, "no channels" }, { 9, 9, "nine channels" }, { 20, 255, "a rate that cannot be" }, { 22, 0, "a rate of 68 Hz" }
    };
    for (size_t i = 0; i < sizeof(WRONG) / sizeof(WRONG[0]); i++) {
        uint8_t bad[24];
        memcpy(bad, cfg, 24);
        bad[WRONG[i].at] = (uint8_t)WRONG[i].v;
        CHECK(!alac_open(bad, 24), "%s", WRONG[i].what);
    }
    return test_done("alac");
}
