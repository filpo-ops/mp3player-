/* FLAC encoder: LPC or fixed predictors, partitioned Rice residuals, stereo decorrelation, and the MD5 FLAC keeps of the audio */
#include "flacenc.h"
#include "mp3dec.h"

static void md5_block(uint32_t h[4], const uint8_t *p) {
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391
    };
    static const uint8_t ROT[4][4] = { { 7, 12, 17, 22 }, { 5, 9, 14, 20 }, { 4, 11, 16, 23 }, { 6, 10, 15, 21 } };
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    for (int i = 0; i < 64; i++) {
        uint32_t f;
        int g;
        if (i < 16)      { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) & 15; }
        else if (i < 48) { f = b ^ c ^ d;          g = (3 * i + 5) & 15; }
        else             { f = c ^ (b | ~d);       g = (7 * i) & 15; }
        uint32_t x = a + f + K[i] + le32(p + 4 * g);
        int r = ROT[i / 16][i & 3];
        a = d;
        d = c;
        c = b;
        b += (x << r) | (x >> (32 - r));
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
}

void md5_init(Md5 *m) {
    m->h[0] = 0x67452301; m->h[1] = 0xefcdab89; m->h[2] = 0x98badcfe; m->h[3] = 0x10325476;
    m->len = 0;
}

void md5_update(Md5 *m, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        m->buf[m->len++ & 63] = p[i];
        if ((m->len & 63) == 0) md5_block(m->h, m->buf);
    }
}

void md5_final(Md5 *m, uint8_t out[16]) {
    uint64_t bits = m->len * 8;
    uint8_t pad = 0x80, zero = 0, len[8];
    md5_update(m, &pad, 1);
    while ((m->len & 63) != 56) md5_update(m, &zero, 1);
    for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (8 * i));
    md5_update(m, len, 8);
    for (int i = 0; i < 4; i++) put_le32(out + 4 * i, m->h[i]);
}
#define LPC_MAX 12

typedef struct {
    int type, order, method, porder, precision, shift; /* type: 0 constant, 1 verbatim, 8 fixed, 32 LPC */
    int32_t qlp[LPC_MAX];
    uint8_t k[256];
} FlacPlan;

static uint32_t zigzag(int32_t r) { return ((uint32_t)r << 1) ^ (uint32_t)(r >> 31); }

/* Best Rice partitioning of res[order..n); returns its size in bits */
static long rice_plan(const int32_t *res, int n, int order, FlacPlan *p) {
    uint64_t sums[256];
    int max_po = 0;
    while (max_po < 8 && !(n & ((2 << max_po) - 1)) && (n >> (max_po + 1)) > order) max_po++;
    int parts = 1 << max_po, psize = n >> max_po;
    for (int pp = 0; pp < parts; pp++) {
        uint64_t s = 0;
        for (int i = pp ? pp * psize : order; i < (pp + 1) * psize; i++) s += zigzag(res[i]);
        sums[pp] = s;
    }
    long best = -1;
    for (int po = max_po; po >= 0; po--) {
        int np = 1 << po, ps = n >> po, wide = 0;
        uint8_t ks[256];
        long bits = 6;
        for (int pp = 0; pp < np; pp++) {
            long cnt = ps - (pp ? 0 : order);
            int k = 0;
            while (k < 30 && ((uint64_t)cnt << (k + 1)) < sums[pp]) k++;
            ks[pp] = (uint8_t)k;
            if (k > 14) wide = 1;
            bits += cnt * (k + 1) + (long)(sums[pp] >> k);
        }
        bits += np * (wide ? 5 : 4);
        if (best < 0 || bits < best) {
            best = bits;
            p->porder = po;
            p->method = wide;
            memcpy(p->k, ks, (size_t)np);
        }
        for (int pp = 0; pp < np / 2; pp++) sums[pp] = sums[2 * pp] + sums[2 * pp + 1];
    }
    return best;
}

/* k-th order fixed predictor residual = k-th difference of the signal */
static void fixed_residuals(FlacEnc *e, const int32_t *x, int n, int max_order) {
    memcpy(e->res[0], x, sizeof(int32_t) * (size_t)n);
    for (int o = 1; o <= max_order; o++)
        for (int i = o; i < n; i++) e->res[o][i] = e->res[o - 1][i] - e->res[o - 1][i - 1];
}

/* Residual of the quantized predictor; 0 if it does not fit comfortably in 32 bits */
static int lpc_residual(const int32_t *x, int n, const FlacPlan *p, int32_t *res) {
    for (int i = p->order; i < n; i++) {
        int64_t sum = 0;
        for (int j = 0; j < p->order; j++) sum += (int64_t)p->qlp[j] * x[i - 1 - j];
        int64_t r = x[i] - (sum >> p->shift);
        if (r > (1 << 29) || r < -(1 << 29)) return 0;
        res[i] = (int32_t)r;
    }
    return 1;
}

/* Linear predictor for x: Welch-windowed autocorrelation, Levinson-Durbin for
 * every order up to LPC_MAX, the order whose prediction error promises the
 * fewest bits, coefficients quantized with error feedback. Returns 0 if none. */
static int lpc_design(FlacEnc *e, const int32_t *x, int n, int bps, FlacPlan *p) {
    int max_order = (n > LPC_MAX * 2) ? LPC_MAX : n / 2 - 1;
    if (max_order < 1) return 0;
    double ac[LPC_MAX + 1], lpc[LPC_MAX], coef[LPC_MAX][LPC_MAX], err[LPC_MAX];
    for (int i = 0; i < n; i++) {
        double t = (i - (n - 1) / 2.0) / ((n + 1) / 2.0);
        e->win[i] = x[i] * (1.0 - t * t);
    }
    for (int lag = 0; lag <= max_order; lag++) {
        double s = 0.0;
        for (int i = lag; i < n; i++) s += e->win[i] * e->win[i - lag];
        ac[lag] = s;
    }
    if (ac[0] <= 0.0) return 0;
    double error = ac[0];
    for (int i = 0; i < max_order; i++) {
        double r = -ac[i + 1];
        for (int j = 0; j < i; j++) r -= lpc[j] * ac[i - j];
        r /= error;
        lpc[i] = r;
        int j = 0;
        for (; j < (i >> 1); j++) {
            double tmp = lpc[j];
            lpc[j] += r * lpc[i - 1 - j];
            lpc[i - 1 - j] += r * tmp;
        }
        if (i & 1) lpc[j] += lpc[j] * r;
        error *= 1.0 - r * r;
        if (error < 1e-12) error = 1e-12;
        for (j = 0; j <= i; j++) coef[i][j] = -lpc[j];
        err[i] = error;
    }
    /* Expected residual bits per sample from each order's prediction error */
    int precision = (bps > 16) ? 14 : 12, order = 1;
    double best = -1.0;
    for (int o = 1; o <= max_order; o++) {
        double bits = 0.5 * log2(err[o - 1] * 0.5 / n);
        double total = (bits > 0.0 ? bits : 0.0) * (n - o) + (double)o * (precision + bps);
        if (best < 0.0 || total < best) { best = total; order = o; }
    }
    double cmax = 0.0;
    for (int j = 0; j < order; j++) if (fabs(coef[order - 1][j]) > cmax) cmax = fabs(coef[order - 1][j]);
    if (cmax <= 0.0) return 0;
    int log2cmax;
    frexp(cmax, &log2cmax);
    int shift = precision - 1 - log2cmax; /* cmax < 2^log2cmax; the largest lands in 2^(precision - 2) .. qmax */
    if (shift > 15) shift = 15;
    if (shift < 0) return 0;
    int32_t qmax = (1 << (precision - 1)) - 1;
    double carry = 0.0;
    for (int j = 0; j < order; j++) {
        carry += coef[order - 1][j] * (1 << shift);
        long q = lround(carry);
        if (q > qmax) q = qmax;
        if (q < -qmax - 1) q = -qmax - 1;
        carry -= (double)q;
        p->qlp[j] = (int32_t)q;
    }
    p->order = order;
    p->precision = precision;
    p->shift = shift;
    return 1;
}

static long flac_plan(FlacEnc *e, const int32_t *x, int n, int bps, FlacPlan *p) {
    int same = 1;
    for (int i = 1; i < n && same; i++) same = (x[i] == x[0]);
    if (same) { p->type = 0; return 8 + bps; }
    long best = 8 + (long)n * bps;
    p->type = 1;
    int max_order = (n > 4) ? 4 : n - 1;
    fixed_residuals(e, x, n, max_order);
    for (int o = 0; o <= max_order; o++) {
        FlacPlan q;
        long bits = 8 + (long)o * bps + rice_plan(e->res[o], n, o, &q);
        if (bits < best) {
            best = bits;
            *p = q;
            p->type = 8;
            p->order = o;
        }
    }
    FlacPlan q;
    if (lpc_design(e, x, n, bps, &q) && lpc_residual(x, n, &q, e->lres)) {
        long bits = 8 + (long)q.order * (bps + q.precision) + 9 + rice_plan(e->lres, n, q.order, &q);
        if (bits < best) {
            best = bits;
            *p = q;
            p->type = 32;
        }
    }
    return best;
}

static void flac_write_sub(FlacEnc *e, const int32_t *x, int n, int bps, const FlacPlan *p) {
    BitWriter *w = &e->bw;
    int type = (p->type == 8) ? 8 + p->order : (p->type == 32) ? 31 + p->order : p->type;
    bw_put(w, (uint32_t)type << 1, 8); /* pad bit, type, no wasted bits */
    if (p->type == 0) { bw_put(w, (uint32_t)x[0], bps); return; }
    if (p->type == 1) {
        for (int i = 0; i < n; i++) bw_put(w, (uint32_t)x[i], bps);
        return;
    }
    for (int i = 0; i < p->order; i++) bw_put(w, (uint32_t)x[i], bps);
    const int32_t *r;
    if (p->type == 32) {
        bw_put(w, (uint32_t)p->precision - 1, 4);
        bw_put(w, (uint32_t)p->shift, 5);
        for (int j = 0; j < p->order; j++) bw_put(w, (uint32_t)p->qlp[j], p->precision);
        lpc_residual(x, n, p, e->lres);
        r = e->lres;
    } else {
        fixed_residuals(e, x, n, p->order);
        r = e->res[p->order];
    }
    bw_put(w, (uint32_t)p->method, 2);
    bw_put(w, (uint32_t)p->porder, 4);
    int np = 1 << p->porder, ps = n >> p->porder, i = p->order;
    for (int pp = 0; pp < np; pp++) {
        int k = p->k[pp];
        bw_put(w, (uint32_t)k, p->method ? 5 : 4);
        for (; i < (pp + 1) * ps; i++) {
            uint32_t u = zigzag(r[i]), q = u >> k;
            for (; q >= 32; q -= 32) bw_put(w, 0, 32);
            bw_put(w, 1, (int)q + 1);
            bw_put(w, u, k);
        }
    }
}

static int flac_rate_code(int rate) {
    static const int RATE[12] = { 0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000 };
    for (int i = 1; i < 12; i++) if (RATE[i] == rate) return i;
    return 0; /* "see STREAMINFO" */
}

void flac_frame(FlacEnc *e, FILE *f) {
    int n = e->fill;
    if (n == 0) return;
    BitWriter *w = &e->bw;
    w->len = 0;
    w->nacc = 0;
    int assign = 0;
    const int32_t *chan[2] = { e->in[0], e->in[1] };
    int bps[2] = { e->bits, e->bits };
    FlacPlan plan[2];
    if (e->channels == 1) {
        flac_plan(e, e->in[0], n, e->bits, &plan[0]);
    } else {
        for (int i = 0; i < n; i++) {
            e->side[i] = e->in[0][i] - e->in[1][i];
            e->mid[i] = (e->in[0][i] + e->in[1][i]) >> 1;
        }
        FlacPlan pl, pr, ps, pm;
        long cl = flac_plan(e, e->in[0], n, e->bits, &pl), cr = flac_plan(e, e->in[1], n, e->bits, &pr);
        long cs = flac_plan(e, e->side, n, e->bits + 1, &ps), cm = flac_plan(e, e->mid, n, e->bits, &pm);
        long cost[4] = { cl + cr, cl + cs, cs + cr, cm + cs };
        int best = 0;
        for (int k = 1; k < 4; k++) if (cost[k] < cost[best]) best = k;
        static const int ASSIGN[4] = { 1, 8, 9, 10 };
        assign = ASSIGN[best];
        if (best == 0) { plan[0] = pl; plan[1] = pr; }
        if (best == 1) { plan[0] = pl; plan[1] = ps; chan[1] = e->side; bps[1]++; }
        if (best == 2) { plan[0] = ps; plan[1] = pr; chan[0] = e->side; bps[0]++; }
        if (best == 3) { plan[0] = pm; plan[1] = ps; chan[0] = e->mid; chan[1] = e->side; bps[1]++; }
    }
    int bs_code = (n == FLAC_BLOCK) ? 12 : 7;
    bw_put(w, 0xFFF8, 16);
    bw_put(w, (uint32_t)(bs_code << 4 | flac_rate_code(e->sample_rate)), 8);
    bw_put(w, (uint32_t)(assign << 4 | (e->bits == 24 ? 6 : 4) << 1), 8);
    uint32_t num = e->frame_no++;
    if (num < 0x80) bw_put(w, num, 8);
    else {
        int bytes = (num < 0x800) ? 2 : (num < 0x10000) ? 3 : (num < 0x200000) ? 4 : (num < 0x4000000) ? 5 : 6;
        bw_put(w, ((0xFF00u >> bytes) & 0xFF) | (num >> (6 * (bytes - 1))), 8);
        for (int k = bytes - 2; k >= 0; k--) bw_put(w, 0x80 | ((num >> (6 * k)) & 0x3F), 8);
    }
    if (bs_code == 7) bw_put(w, (uint32_t)(n - 1), 16);
    uint8_t crc8 = 0;
    for (size_t k = 0; k < w->len; k++) crc8 = g_crc8[crc8 ^ w->buf[k]];
    bw_put(w, crc8, 8);
    for (int c = 0; c < e->channels; c++) flac_write_sub(e, chan[c], n, bps[c], &plan[c]);
    bw_align(w);
    uint16_t crc16 = 0;
    for (size_t k = 0; k < w->len; k++) crc16 = (uint16_t)((crc16 << 8) ^ g_crc16[(crc16 >> 8) ^ w->buf[k]]);
    bw_put(w, crc16, 16);
    fwrite(w->buf, 1, w->len, f);
    int size = (int)w->len;
    if (e->min_frame == 0 || size < e->min_frame) e->min_frame = size;
    if (size > e->max_frame) e->max_frame = size;
    e->total += n;
    e->fill = 0;
}

void flac_streaminfo(const FlacEnc *e, uint8_t d[34]) {
    BitWriter w = { 0 };
    uint32_t bs = (e->total > 0 && e->total < FLAC_BLOCK) ? (uint32_t)e->total : FLAC_BLOCK;
    bw_put(&w, bs, 16);
    bw_put(&w, bs, 16);
    bw_put(&w, (uint32_t)e->min_frame, 24);
    bw_put(&w, (uint32_t)e->max_frame, 24);
    bw_put(&w, (uint32_t)e->sample_rate, 20);
    bw_put(&w, (uint32_t)e->channels - 1, 3);
    bw_put(&w, (uint32_t)e->bits - 1, 5);
    bw_put(&w, (uint32_t)((uint64_t)e->total >> 32), 4);
    bw_put(&w, (uint32_t)e->total, 32);
    if (!w.oom && w.buf && w.len >= 18) memcpy(d, w.buf, 18);
    else memset(d, 0, 18);
    free(w.buf);
    memset(d + 18, 0, 16); /* MD5, filled in when the stream is complete */
}

