/* AAC-LC (ISO/IEC 14496-3): packets into samples.
 *
 * A packet holds the spectrum of 2048 samples of each channel, half of which overlap with
 * those of the packet before; or, where the sound changes suddenly, eight short spectra of
 * 256. The lines are Huffman coded in bands, each with a scale factor. Bands can be stored
 * as noise of some loudness, a pair of channels as middle and side or as one with a
 * direction, and a filter along the lines (TNS) shapes the noise in time. */
#include "aac.h"
#include "aac_tables.h"
#include "bitreader.h"
#include "imdct.h"

#define BANDS 51         /* the most there are */
#define TNS_ORDER 12
#define SLOTS 8          /* channels */
#define ELEMENTS 16

enum { EL_ONE, EL_PAIR, EL_COUPLED, EL_BASS, EL_DATA, EL_PROGRAM, EL_FILL, EL_END };
enum { LONG_BLOCK, LONG_TO_SHORT, SHORT_BLOCKS, SHORT_TO_LONG };
enum { BOOK_ZERO = 0, BOOK_ESCAPE = 11, BOOK_NOISE = 13, BOOK_AGAINST = 14, BOOK_ALONG = 15 };

/* How a channel's spectrum is divided up */
typedef struct {
    int blocks, shape;           /* one of the four above; 0: sine windows, 1: KBD */
    int windows, groups, group_len[8];   /* short blocks in a group share scale factors */
    int max_band, bands;         /* how many are stored, and how many there are */
    const uint16_t *at;          /* where they start */
} Layout;

typedef struct { int length, order, down; float k[TNS_ORDER + 1]; } TnsFilter;

/* One channel of the packet being decoded */
typedef struct {
    Layout lay;
    uint8_t book[8][BANDS];
    int16_t factor[8][BANDS];    /* a scale factor, a noise's loudness or a direction */
    int filters[8];
    TnsFilter tns[8][3];
    float line[AAC_FRAME];       /* short blocks one after another */
} Channel;

/* What the setup says is in every packet: an element, and where its channels go */
typedef struct { int type, tag, slot; float to[2][2]; } Element;   /* to[channel][left, right] */

struct AacDec {
    const AacRate *rate;
    int channels, out_channels;
    Element el[ELEMENTS];
    int n_el, by_tag;
    float overlap[SLOTS][AAC_FRAME];
    int shape[SLOTS];            /* of the last window */
    uint32_t noise;
    Channel ch[2];
    float block[AAC_FRAME * 2], work[AAC_FRAME * 2], mix[2][AAC_FRAME];
};

/* ============================================================================
 * TABLES
 * ============================================================================ */
#define FAST 9   /* codes up to this long are looked up at once */

typedef struct {
    int n, group, base, less;    /* lines in a group; the digits of its value; what to take off each */
    const uint16_t *codes;
    uint16_t fast[1 << FAST];
    uint32_t start[289];         /* the first 20 bits a code can be the start of */
    int8_t line[289][4];
} Book;

static Book g_aac_book[12];
static float g_aac_pow43[8192], g_aac_gain[256];
static float g_aac_rise[2][2][AAC_FRAME];   /* sine and KBD, long and short: a window's rising half */
static Imdct g_aac_mdct[2];
static int g_aac_ok;
static pthread_once_t g_aac_once = PTHREAD_ONCE_INIT;

static double bessel0(double x) {
    double sum = 1.0, term = 1.0;
    for (int i = 1; i < 50; i++) { term *= x / 2 / i * (x / 2 / i); sum += term; }
    return sum;
}

static void book_init(Book *b, const uint16_t *codes, int n, int group, int base, int less) {
    uint32_t at = 0;
    b->codes = codes;
    b->n = n;
    b->group = group;
    b->base = base;
    b->less = less;
    for (int i = 0; i < n; i++) {
        int len = codes[i] >> 9, value = codes[i] & 511;
        b->start[i] = at;
        if (len <= FAST) for (uint32_t k = at >> (20 - FAST); k < (at + (1u << (20 - len))) >> (20 - FAST); k++) b->fast[k] = codes[i];
        at += 1u << (20 - len);
        for (int k = group - 1; k >= 0 && base; k--, value /= base) b->line[codes[i] & 511][k] = (int8_t)(value % base - less);
    }
}

static void aac_tables_init(void) {
    static const struct { const uint16_t *codes; int n, group, base, less; } BOOKS[12] = {
        { AAC_CODES_0, 121, 1, 0, 0 },
        { AAC_CODES_1, 81, 4, 3, 1 },    { AAC_CODES_2, 81, 4, 3, 1 },    { AAC_CODES_3, 81, 4, 3, 0 },
        { AAC_CODES_4, 81, 4, 3, 0 },    { AAC_CODES_5, 81, 2, 9, 4 },    { AAC_CODES_6, 81, 2, 9, 4 },
        { AAC_CODES_7, 64, 2, 8, 0 },    { AAC_CODES_8, 64, 2, 8, 0 },    { AAC_CODES_9, 169, 2, 13, 0 },
        { AAC_CODES_10, 169, 2, 13, 0 }, { AAC_CODES_11, 289, 2, 17, 0 }
    };
    for (int i = 0; i < 12; i++) book_init(&g_aac_book[i], BOOKS[i].codes, BOOKS[i].n, BOOKS[i].group, BOOKS[i].base, BOOKS[i].less);
    for (int i = 0; i < 8192; i++) g_aac_pow43[i] = (float)pow(i, 4.0 / 3.0);
    for (int i = 0; i < 256; i++) g_aac_gain[i] = (float)pow(2.0, (i - 100) / 4.0);
    for (int s = 0; s < 2; s++) {
        int half = s ? AAC_FRAME / 8 : AAC_FRAME;
        double sum = 0.0, all = 0.0, alpha = s ? 6.0 : 4.0;   /* the Kaiser window, added up */
        for (int i = 0; i <= half; i++) { double r = 2.0 * i / half - 1.0; all += bessel0(M_PI * alpha * sqrt(1.0 - r * r)); }
        for (int i = 0; i < half; i++) {
            double r = 2.0 * i / half - 1.0;
            sum += bessel0(M_PI * alpha * sqrt(1.0 - r * r));
            g_aac_rise[0][s][i] = (float)sin(M_PI / 4 / half * (2 * i + 1));
            g_aac_rise[1][s][i] = (float)sqrt(sum / all);
        }
    }
    g_aac_ok = imdct_init(&g_aac_mdct[0], AAC_FRAME * 2) & imdct_init(&g_aac_mdct[1], AAC_FRAME / 4);
}

/* The value of the next code */
static int code(BitReader *b, const Book *k) {
    uint32_t v = (uint32_t)(br_peek(b) >> 44);
    int c = k->fast[v >> (20 - FAST)];
    if (!c) {
        int lo = 0, hi = k->n - 1;
        while (lo < hi) {
            int mid = (lo + hi + 1) / 2;
            if (k->start[mid] <= v) lo = mid; else hi = mid - 1;
        }
        c = k->codes[lo];
    }
    b->pos += (size_t)(c >> 9);
    return c & 511;
}

/* ============================================================================
 * READING A CHANNEL
 * ============================================================================ */

static int read_layout(const AacDec *a, BitReader *b, Layout *l) {
    memset(l, 0, sizeof(*l));
    br_bits(b, 1);
    l->blocks = (int)br_bits(b, 2);
    l->shape = (int)br_bits(b, 1);
    int brief = (l->blocks == SHORT_BLOCKS);
    l->windows = brief ? 8 : 1;
    l->bands = a->rate->n[brief];
    l->at = a->rate->bands[brief];
    l->max_band = (int)br_bits(b, brief ? 4 : 6);
    l->groups = 1;
    l->group_len[0] = 1;
    if (brief) {
        uint32_t joined = br_bits(b, 7);
        for (int i = 6; i >= 0; i--) {
            if (joined >> i & 1) l->group_len[l->groups - 1]++;
            else l->group_len[l->groups++] = 1;
        }
    } else if (br_bits(b, 1)) {
        return 0;   /* prediction, which LC does not have */
    }
    return l->max_band <= l->bands;
}

/* Which book each band's lines are in */
static int read_books(BitReader *b, Channel *c) {
    int bits = c->lay.blocks == SHORT_BLOCKS ? 3 : 5, more = (1 << bits) - 1;
    for (int g = 0; g < c->lay.groups; g++) {
        for (int k = 0; k < c->lay.max_band; ) {
            int book = (int)br_bits(b, 4), len = 0, part;
            do { part = (int)br_bits(b, bits); len += part; } while (part == more && len <= BANDS);
            if (book == 12 || len > c->lay.max_band - k || (len == 0 && br_over(b))) return 0;
            while (len-- > 0) c->book[g][k++] = (uint8_t)book;
        }
    }
    return !br_over(b);
}

/* Each is stored as a step from the last one of its kind */
static int read_factors(BitReader *b, Channel *c, int gain) {
    int noise = gain - 90, direction = 0, first = 1;
    for (int g = 0; g < c->lay.groups; g++) {
        for (int k = 0; k < c->lay.max_band; k++) {
            int book = c->book[g][k];
            if (book == BOOK_ZERO) { c->factor[g][k] = 0; continue; }
            int step = (book == BOOK_NOISE && first) ? (int)br_bits(b, 9) - 256 : code(b, &g_aac_book[0]) - 60;
            if (book == BOOK_NOISE) {
                first = 0;
                c->factor[g][k] = (int16_t)(noise += step);
            } else if (book >= BOOK_AGAINST) {
                c->factor[g][k] = (int16_t)(direction += step);
            } else {
                gain += step;
                if (gain < 0 || gain > 255) return 0;
                c->factor[g][k] = (int16_t)gain;
            }
        }
    }
    return !br_over(b);
}

/* Up to four lines of a long block that got this much more */
typedef struct { int n, line[4], add[4]; } Pulses;

static int read_filters(BitReader *b, Channel *c) {
    int brief = c->lay.blocks == SHORT_BLOCKS;
    for (int w = 0; w < c->lay.windows; w++) {
        c->filters[w] = (int)br_bits(b, brief ? 1 : 2);
        int fine = c->filters[w] ? (int)br_bits(b, 1) : 0;
        for (int f = 0; f < c->filters[w]; f++) {
            TnsFilter *t = &c->tns[w][f];
            t->length = (int)br_bits(b, brief ? 4 : 6);
            t->order = (int)br_bits(b, brief ? 3 : 5);
            if (t->order > TNS_ORDER) return 0;
            if (t->order == 0) continue;
            t->down = (int)br_bits(b, 1);
            int bits = 3 + fine - (int)br_bits(b, 1);
            /* reflection coefficients, as sines, into those of the filter */
            double k[TNS_ORDER + 1] = { 1.0 }, half = 4 << fine;
            for (int i = 1; i <= t->order; i++) {
                int v = br_sbits(b, bits);
                double r = sin(v * M_PI / 2 / (v >= 0 ? half - 0.5 : half + 0.5)), was[TNS_ORDER + 1];
                memcpy(was, k, sizeof(was));
                for (int j = 1; j < i; j++) k[j] = was[j] + r * was[i - j];
                k[i] = r;
            }
            for (int i = 1; i <= t->order; i++) t->k[i] = (float)k[i];
        }
    }
    return 1;
}

/* A line of 16 or more in the escape book: how many bits it has beyond four in ones, and them */
static int escape(BitReader *b) {
    int more = 0;
    while (br_bits(b, 1)) if (++more > 8) return -1;
    return (1 << (more + 4)) + (int)br_bits(b, more + 4);
}

static int read_lines(BitReader *b, Channel *c, const Pulses *pulses) {
    static const float SIGN[2] = { 1.0f, -1.0f };
    int first = 0;   /* the group's first window */
    memset(c->line, 0, sizeof(c->line));
    for (int g = 0; g < c->lay.groups; first += c->lay.group_len[g++]) {
        for (int k = 0; k < c->lay.max_band; k++) {
            int no = c->book[g][k], from = c->lay.at[k], to = c->lay.at[k + 1];
            if (no == BOOK_ZERO || no > BOOK_ESCAPE) continue;
            const Book *book = &g_aac_book[no];
            float gain = g_aac_gain[c->factor[g][k]];
            for (int w = first; w < first + c->lay.group_len[g]; w++) {
                float *x = c->line + w * 128;
                for (int i = from; i < to; i += book->group) {
                    const int8_t *v = book->line[code(b, book)];
                    if (book->less) {   /* signed values */
                        for (int j = 0; j < book->group; j++) x[i + j] = (float)v[j];
                        continue;
                    }
                    for (int j = 0; j < book->group; j++) if (v[j]) x[i + j] = SIGN[br_bits(b, 1)] * (float)v[j];
                    if (no != BOOK_ESCAPE) continue;
                    for (int j = 0; j < 2; j++) {
                        if (v[j] != 16) continue;
                        int big = escape(b);
                        if (big < 0) return 0;
                        x[i + j] = x[i + j] < 0 ? -(float)big : (float)big;
                    }
                }
                if (br_over(b)) return 0;
                for (int i = 0; i < pulses->n; i++) {
                    float *p = x + pulses->line[i];
                    if (pulses->line[i] >= from && pulses->line[i] < to) *p += (float)(*p > 0 ? pulses->add[i] : -pulses->add[i]);
                }
                for (int i = from; i < to; i++) {
                    if (x[i] == 0.0f) continue;
                    int m = abs((int)x[i]);
                    if (m > 8191) return 0;
                    x[i] = x[i] < 0 ? -g_aac_pow43[m] * gain : g_aac_pow43[m] * gain;
                }
            }
        }
    }
    return 1;
}

/* A channel, but for its layout when that is the pair's */
static int read_channel(const AacDec *a, BitReader *b, Channel *c, int has_layout) {
    int gain = (int)br_bits(b, 8);
    if (!has_layout && !read_layout(a, b, &c->lay)) return 0;
    if (!read_books(b, c) || !read_factors(b, c, gain)) return 0;
    Pulses pulses = { 0 };
    if (br_bits(b, 1)) {
        if (c->lay.blocks == SHORT_BLOCKS) return 0;
        pulses.n = (int)br_bits(b, 2) + 1;
        int band = (int)br_bits(b, 6);
        if (band >= c->lay.bands) return 0;
        int at = c->lay.at[band];
        for (int i = 0; i < pulses.n; i++) {
            pulses.line[i] = at += (int)br_bits(b, 5);
            pulses.add[i] = (int)br_bits(b, 4);
        }
        if (at >= AAC_FRAME) return 0;
    }
    memset(c->filters, 0, sizeof(c->filters));
    if (br_bits(b, 1) && !read_filters(b, c)) return 0;
    if (br_bits(b, 1)) return 0;   /* gain control, which LC does not have */
    return read_lines(b, c, &pulses);
}

/* ============================================================================
 * FROM WHAT IS STORED TO THE SPECTRUM
 * ============================================================================ */

/* A band of one window: its group and number, its first line, and how many it has */
typedef struct { int g, k, w, at, n; } Band;

/* Every band of every window in turn, from { .k = -1 } on; 0 after the last */
static int next_band(const Layout *l, Band *b) {
    if (++b->k >= l->max_band) {
        b->k = 0;
        int of = 0;
        for (int g = 0; g <= b->g; g++) of += l->group_len[g];
        if (++b->w >= l->windows || !l->max_band) return 0;
        if (b->w == of) b->g++;
    }
    b->at = b->w * 128 + l->at[b->k];
    b->n = l->at[b->k + 1] - l->at[b->k];
    return 1;
}

/* n lines of noise whose squares add up to loud^2 */
static void noise(uint32_t *seed, float *x, int n, float loud) {
    float sum = 0.0f;
    for (int i = 0; i < n; i++) {
        *seed = *seed * 1664525u + 1013904223u;
        x[i] = (float)((int32_t)*seed >> 8);
        sum += x[i] * x[i];
    }
    float by = sum > 0.0f ? loud / sqrtf(sum) : 0.0f;
    for (int i = 0; i < n; i++) x[i] *= by;
}

/* Put noise in the bands that are stored as such. Those of a pair marked in same are the
 * same noise in both. */
static void add_noise(AacDec *a, Channel *c, int channels, const uint8_t same[8][BANDS]) {
    for (int i = 0; i < channels; i++) {
        for (Band b = { .k = -1 }; next_band(&c[i].lay, &b); ) {
            if (c[i].book[b.g][b.k] != BOOK_NOISE) continue;
            if (i == 1 && same && same[b.g][b.k] && c[0].book[b.g][b.k] == BOOK_NOISE) {
                float by = exp2f((float)(c[1].factor[b.g][b.k] - c[0].factor[b.g][b.k]) / 4.0f);
                for (int j = b.at; j < b.at + b.n; j++) c[1].line[j] = c[0].line[j] * by;
            } else {
                noise(&a->noise, c[i].line + b.at, b.n, exp2f((float)c[i].factor[b.g][b.k] / 4.0f));
            }
        }
    }
}

/* Middle and side into left and right */
static void unmix(Channel *c, const uint8_t ms[8][BANDS]) {
    for (Band b = { .k = -1 }; next_band(&c[0].lay, &b); ) {
        if (!ms[b.g][b.k] || c[0].book[b.g][b.k] > BOOK_ESCAPE || c[1].book[b.g][b.k] > BOOK_ESCAPE) continue;
        for (int i = b.at; i < b.at + b.n; i++) {
            float m = c[0].line[i], s = c[1].line[i];
            c[0].line[i] = m + s;
            c[1].line[i] = m - s;
        }
    }
}

/* Bands the right channel has from the left one, at another loudness */
static void spread(Channel *c, const uint8_t turned[8][BANDS]) {
    for (Band b = { .k = -1 }; next_band(&c[1].lay, &b); ) {
        int book = c[1].book[b.g][b.k];
        if (book < BOOK_AGAINST) continue;
        float by = exp2f(-(float)c[1].factor[b.g][b.k] / 4.0f);
        if ((book == BOOK_AGAINST) != (turned && turned[b.g][b.k])) by = -by;
        for (int i = b.at; i < b.at + b.n; i++) c[1].line[i] = c[0].line[i] * by;
    }
}

/* The filters along the lines, each over a stretch of bands, from the top down */
static void shape_noise(const AacDec *a, Channel *c) {
    const Layout *l = &c->lay;
    int reach = a->rate->tns[l->blocks == SHORT_BLOCKS];
    if (reach > l->max_band) reach = l->max_band;
    for (int w = 0; w < l->windows; w++) {
        for (int f = 0, top = l->bands; f < c->filters[w]; f++) {
            const TnsFilter *t = &c->tns[w][f];
            int bottom = top > t->length ? top - t->length : 0;
            int from = l->at[bottom < reach ? bottom : reach], to = l->at[top < reach ? top : reach], way = t->down ? -1 : 1;
            top = bottom;
            float *x = c->line + w * 128 + (t->down ? to - 1 : from);
            for (int i = 0; i < to - from; i++, x += way) {
                float v = *x;
                for (int j = 1; j <= t->order && j <= i; j++) v -= t->k[j] * x[-j * way];
                *x = v;
            }
        }
    }
}

/* ============================================================================
 * FROM THE SPECTRUM TO SAMPLES
 * ============================================================================ */

/* The channel's block, overlapped with the one before, mixed into the output */
static void sound(AacDec *a, const Channel *c, int slot, const float to[2]) {
    const float *before = a->overlap[slot];
    float *x = a->block;
    int shape = c->lay.shape, was = a->shape[slot];
    if (c->lay.blocks == SHORT_BLOCKS) {
        float part[AAC_FRAME / 4];
        const float *rise = g_aac_rise[was][1], *fall = g_aac_rise[shape][1];
        memset(x, 0, sizeof(a->block));
        for (int w = 0; w < 8; w++, rise = fall) {
            imdct(&g_aac_mdct[1], c->line + w * 128, part, a->work);
            for (int i = 0; i < 128; i++) {
                x[448 + w * 128 + i] += part[i] * rise[i] * 8.0f;
                x[448 + w * 128 + 128 + i] += part[128 + i] * fall[127 - i] * 8.0f;
            }
        }
    } else {
        const float *rise = g_aac_rise[was][0], *fall = g_aac_rise[shape][0];
        imdct(&g_aac_mdct[0], c->line, x, a->work);
        if (c->lay.blocks == SHORT_TO_LONG) {
            rise = g_aac_rise[was][1];
            memset(x, 0, sizeof(float) * 448);
            for (int i = 0; i < 128; i++) x[448 + i] *= rise[i];
        } else {
            for (int i = 0; i < AAC_FRAME; i++) x[i] *= rise[i];
        }
        if (c->lay.blocks == LONG_TO_SHORT) {
            fall = g_aac_rise[shape][1];
            for (int i = 0; i < 128; i++) x[AAC_FRAME + 448 + i] *= fall[127 - i];
            memset(x + AAC_FRAME + 576, 0, sizeof(float) * 448);
        } else {
            for (int i = 0; i < AAC_FRAME; i++) x[AAC_FRAME + i] *= fall[AAC_FRAME - 1 - i];
        }
    }
    for (int s = 0; s < a->out_channels; s++) {
        float by = to[s] * 0.25f;   /* 2 / 2048 of the transform, and 16 bits to 24 */
        if (by == 0.0f) continue;
        for (int i = 0; i < AAC_FRAME; i++) a->mix[s][i] += (before[i] + x[i]) * by;
    }
    memcpy(a->overlap[slot], x + AAC_FRAME, sizeof(float) * AAC_FRAME);
    a->shape[slot] = shape;
}

/* ============================================================================
 * PACKETS
 * ============================================================================ */

static int read_element(AacDec *a, BitReader *b, const Element *e) {
    Channel *c = a->ch;
    uint8_t ms[8][BANDS];
    int pair = (e->type == EL_PAIR), mask = 0;
    if (pair && br_bits(b, 1)) {   /* both have the same layout */
        if (!read_layout(a, b, &c[0].lay)) return 0;
        c[1].lay = c[0].lay;
        mask = (int)br_bits(b, 2);
        if (mask == 3) return 0;
        memset(ms, mask == 2, sizeof(ms));
        for (int g = 0; g < c[0].lay.groups && mask == 1; g++)
            for (int k = 0; k < c[0].lay.max_band; k++) ms[g][k] = (uint8_t)br_bits(b, 1);
        if (!read_channel(a, b, &c[0], 1) || !read_channel(a, b, &c[1], 1)) return 0;
    } else if (!read_channel(a, b, &c[0], 0) || (pair && !read_channel(a, b, &c[1], 0))) {
        return 0;
    }
    add_noise(a, c, 1 + pair, mask ? ms : NULL);
    if (mask) unmix(c, ms);
    if (pair) spread(c, mask == 1 ? ms : NULL);
    for (int i = 0; i <= pair; i++) {
        shape_noise(a, &c[i]);
        sound(a, &c[i], e->slot + i, e->to[i]);
    }
    return 1;
}

static int read_program(AacDec *a, BitReader *b);

int aac_decode(AacDec *a, const uint8_t *p, size_t len, int32_t *out) {
    BitReader b = { p, len, 0 };
    int done[ELEMENTS] = { 0 };
    memset(a->mix, 0, sizeof(a->mix));
    /* The noise hangs on the packet alone, so that it is the same wherever reading starts */
    a->noise = (uint32_t)len * 2654435761u;
    for (size_t i = 0; i < len && i < 16; i++) a->noise = (a->noise ^ p[i]) * 16777619u;
    for (;;) {
        if (br_over(&b)) goto damaged;
        int type = (int)br_bits(&b, 3);
        if (type == EL_END) break;
        if (type == EL_FILL) {
            uint32_t n = br_bits(&b, 4);
            if (n == 15) n += br_bits(&b, 8) - 1;
            b.pos += (size_t)n * 8;
        } else if (type == EL_DATA) {
            br_bits(&b, 4);
            uint32_t align = br_bits(&b, 1), n = br_bits(&b, 8);
            if (n == 255) n += br_bits(&b, 8);
            if (align) b.pos = (b.pos + 7) & ~(size_t)7;
            b.pos += (size_t)n * 8;
        } else if (type == EL_PROGRAM) {
            if (!read_program(NULL, &b)) goto damaged;
        } else {
            int tag = (int)br_bits(&b, 4), i = 0;
            while (i < a->n_el && (done[i] || a->el[i].type != type || (a->by_tag && a->el[i].tag != tag))) i++;
            if (i == a->n_el || !read_element(a, &b, &a->el[i])) goto damaged;
            done[i] = 1;
        }
    }
    if (br_over(&b)) goto damaged;
    for (int i = 0; i < a->n_el; i++) {   /* channels that are not in it are silent */
        if (done[i]) continue;
        memset(&a->ch[0].lay, 0, sizeof(a->ch[0].lay));
        memset(a->ch[0].line, 0, sizeof(a->ch[0].line));
        for (int k = 0; k < (a->el[i].type == EL_PAIR ? 2 : 1); k++) sound(a, &a->ch[0], a->el[i].slot + k, a->el[i].to[k]);
    }
    for (int i = 0; i < AAC_FRAME; i++)
        for (int s = 0; s < a->out_channels; s++) {
            float v = a->mix[s][i];
            *out++ = v >= 8388607.0f ? 8388607 : v <= -8388608.0f ? -8388608 : (int32_t)lrintf(v);
        }
    return AAC_FRAME;
damaged:
    aac_reset(a);
    return 0;
}

void aac_reset(AacDec *a) {
    memset(a->overlap, 0, sizeof(a->overlap));
    memset(a->shape, 0, sizeof(a->shape));
}

/* ============================================================================
 * THE SETUP
 * ============================================================================ */

/* The next channels to be found in packets, and what they are for: M the only one, F front
 * pair, C centre, S a pair at the sides or behind, B one behind, W the bass, which is left out */
static int add_element(AacDec *a, int role, int tag) {
    static const struct { char role, type; float to[2][2]; } ROLES[] = {
        { 'M', EL_ONE,  { { 1, 1 } } },             { 'F', EL_PAIR, { { 1, 0 }, { 0, 1 } } },
        { 'C', EL_ONE,  { { 0.70710678f, 0.70710678f } } },
        { 'S', EL_PAIR, { { 0.70710678f, 0 }, { 0, 0.70710678f } } },
        { 'B', EL_ONE,  { { 0.5f, 0.5f } } },       { 'W', EL_BASS, { { 0, 0 } } },
        { 'L', EL_ONE,  { { 1, 0 } } },             { 'R', EL_ONE,  { { 0, 1 } } },
    };
    size_t r = 0;
    while (ROLES[r].role != role) r++;
    int wide = ROLES[r].type == EL_PAIR ? 2 : 1;
    if (a->n_el == ELEMENTS || a->channels + wide > SLOTS) return 0;
    Element *e = &a->el[a->n_el++];
    e->type = ROLES[r].type;
    e->tag = tag;
    e->slot = a->channels;
    memcpy(e->to, ROLES[r].to, sizeof(e->to));
    a->channels += wide;
    return 1;
}

/* A program config element: which elements are in front, at the sides and behind. With a
 * NULL for a it is only read over. */
static int read_program(AacDec *a, BitReader *b) {
    int n[3], type[45], tag[45], total = 0, pairs = 0, ok = 1;
    br_bits(b, 4 + 2 + 4);
    for (int i = 0; i < 3; i++) total += n[i] = (int)br_bits(b, 4);
    int bass = (int)br_bits(b, 2), data = (int)br_bits(b, 3), coupled = (int)br_bits(b, 4);
    if (br_bits(b, 1)) br_bits(b, 4);
    if (br_bits(b, 1)) br_bits(b, 4);
    if (br_bits(b, 1)) br_bits(b, 3);
    for (int i = 0; i < total; i++) {
        type[i] = (int)br_bits(b, 1);
        tag[i] = (int)br_bits(b, 4);
        if (i < n[0]) pairs += type[i];
    }
    for (int i = 0, seen = 0; i < total && a; i++) {
        int front = i < n[0], role = type[i] ? 'S' : 'B';
        if (front && type[i]) role = (++seen == pairs) ? 'F' : 'S';   /* the outer pair is left and right */
        else if (front) role = (total == 1) ? 'M' : (total == 2 && !pairs && n[0] == 2) ? (i ? 'R' : 'L') : 'C';
        ok &= add_element(a, role, tag[i]);
    }
    for (int i = 0; i < bass; i++) { int t = (int)br_bits(b, 4); if (a) ok &= add_element(a, 'W', t); }
    br_bits(b, 4 * data);
    for (int i = 0; i < coupled; i++) br_bits(b, 5);
    b->pos = (b->pos + 7) & ~(size_t)7;
    b->pos += (size_t)br_bits(b, 8) * 8;   /* a comment */
    return ok && !br_over(b);
}

/* A rate, by number or written out; the number whose tables it uses */
static int read_rate(BitReader *b, int *rate) {
    static const int FROM[11] = { 92017, 75132, 55426, 46009, 37566, 27713, 23004, 18783, 13856, 11502, 9391 };
    int no = (int)br_bits(b, 4);
    if (no < 13) { *rate = AAC_RATES[no].rate; return no; }
    *rate = (no == 15) ? (int)br_bits(b, 24) : 0;
    for (no = 0; no < 11 && *rate < FROM[no]; ) no++;
    return no;
}

AacDec *aac_open(const uint8_t *config, size_t len, int *rate, int *channels, int *he) {
    static const char *const LAYOUTS[16] = { NULL, "M", "F", "CF", "CFB", "CFS", "CFSW", "CFSSW", NULL, NULL, NULL, "CFSBW", "CFSSW" };
    BitReader b = { config, len, 0 };
    int kind = (int)br_bits(&b, 5), unused;
    int no = read_rate(&b, rate), layout = (int)br_bits(&b, 4);
    *he = (kind == 5 || kind == 29);
    if (*he) {   /* the rate with the highs, and then what the rest is */
        read_rate(&b, &unused);
        kind = (int)br_bits(&b, 5);
    }
    if (kind != 2 || *rate < 1000 || *rate > 96000 || br_bits(&b, 1)) return NULL;   /* LC, in frames of 1024 */
    if (br_bits(&b, 1)) br_bits(&b, 14);
    br_bits(&b, 1);
    pthread_once(&g_aac_once, aac_tables_init);
    AacDec *a = g_aac_ok ? (AacDec *)calloc(1, sizeof(AacDec)) : NULL;
    if (!a) return NULL;
    a->rate = &AAC_RATES[no];
    int ok = 1;
    if (layout == 0) {
        a->by_tag = 1;
        ok = read_program(a, &b);
    } else if (LAYOUTS[layout]) {
        for (const char *r = LAYOUTS[layout]; *r; r++) ok &= add_element(a, *r, 0);
    }
    if (!ok || !a->n_el || br_over(&b)) { aac_close(a); return NULL; }
    /* the kind can also come after it all, for players that know no HE-AAC */
    if (br_bits(&b, 11) == 0x2B7 && br_bits(&b, 5) == 5 && br_bits(&b, 1) && !br_over(&b)) *he = 1;
    /* More than two are mixed so that all of them at their loudest just fit */
    a->out_channels = a->channels > 1 ? 2 : 1;
    for (int s = 0; s < 2; s++) {
        float sum = 0.0f;
        for (int i = 0; i < a->n_el; i++) sum += a->el[i].to[0][s] + a->el[i].to[1][s];
        for (int i = 0; i < a->n_el && sum > 0.0f; i++) { a->el[i].to[0][s] /= sum; a->el[i].to[1][s] /= sum; }
    }
    *channels = a->channels;
    return a;
}

void aac_close(AacDec *a) { free(a); }
