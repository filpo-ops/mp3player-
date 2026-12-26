/* MPEG-1 Layer III encoder: the decoder's stages run backwards, Huffman coded with the ISO tables, with a bit reservoir */
#include "mp3enc.h"

/* Region split by the number of scalefactor bands the big values span */
static const uint8_t SUBDIVIDE[23][2] = {
    { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 1 }, { 1, 1 }, { 1, 1 }, { 1, 2 }, { 2, 2 }, { 2, 3 }, { 2, 3 },
    { 3, 4 }, { 3, 4 }, { 3, 4 }, { 4, 5 }, { 4, 5 }, { 4, 6 }, { 5, 6 }, { 5, 6 }, { 5, 7 }, { 6, 7 }, { 6, 7 }
};

static int huff_src(int t) { return (t >= 24) ? 24 : (t >= 16) ? 16 : t; }

/* Bits to code the pairs in [start, end) with big-values table t */
static int pair_bits(const int *ix, int start, int end, int t) {
    const HuffSource *h = &HUFF_SRC[huff_src(t)];
    int lb = HUFF_LINBITS[t], bits = 0;
    for (int i = start; i < end; i += 2) {
        int x = abs(ix[i]), y = abs(ix[i + 1]);
        if (lb) {
            bits += (x >= 15 ? lb : 0) + (y >= 15 ? lb : 0);
            if (x > 15) x = 15;
            if (y > 15) y = 15;
        }
        bits += h->len[x * h->dim + y] + (x != 0) + (y != 0);
    }
    return bits;
}

/* Cheapest table for a region; -1 when a value is too big for any table */
static int choose_table(const int *ix, int start, int end, int *bits) {
    static const int GROUP[6][3] = { { 1, 0, 0 }, { 2, 3, 0 }, { 5, 6, 0 }, { 7, 8, 9 }, { 10, 11, 12 }, { 13, 15, 0 } };
    static const int LIMIT[6] = { 1, 2, 3, 5, 7, 15 };
    int max = 0, cand[3] = { 0, 0, 0 };
    for (int i = start; i < end; i++) if (abs(ix[i]) > max) max = abs(ix[i]);
    *bits = 0;
    if (max == 0) return 0;
    if (max <= 15) {
        int g = 0;
        while (max > LIMIT[g]) g++;
        memcpy(cand, GROUP[g], sizeof(cand));
    } else {
        /* linbits tables: the smallest escape width in each family that fits */
        for (int t = 16; t < 24 && !cand[0]; t++) if (max - 15 < (1 << HUFF_LINBITS[t])) cand[0] = t;
        for (int t = 24; t < 32 && !cand[1]; t++) if (max - 15 < (1 << HUFF_LINBITS[t])) cand[1] = t;
        if (!cand[0] && !cand[1]) return -1;
    }
    int best = -1;
    for (int c = 0; c < 3; c++) {
        if (!cand[c]) continue;
        int b = pair_bits(ix, start, end, cand[c]);
        if (best < 0 || b < *bits) { best = cand[c]; *bits = b; }
    }
    return best;
}

/* Where the all-zero tail of a granule starts */
static int rzero_start(const int ix[576]) {
    int i = 576;
    while (i > 1 && !ix[i - 1] && !ix[i - 2]) i -= 2;
    return i;
}

/* Fill the side info for a quantized granule; returns its Huffman bits or -1. A
 * window-switched granule (start, short or stop) has its regions fixed: the first
 * 36 lines, then the rest, with no third. */
static int granule_bits(const int ix[576], int sr_index, int switched, GranuleInfo *g) {
    const int *sfb = SFB_LONG[sr_index];
    int i = rzero_start(ix), a_bits = 0, b_bits = 0;
    while (i > 3 && abs(ix[i - 1]) <= 1 && abs(ix[i - 2]) <= 1 && abs(ix[i - 3]) <= 1 && abs(ix[i - 4]) <= 1) {
        int v = abs(ix[i - 4]) << 3 | abs(ix[i - 3]) << 2 | abs(ix[i - 2]) << 1 | abs(ix[i - 1]);
        int signs = abs(ix[i - 4]) + abs(ix[i - 3]) + abs(ix[i - 2]) + abs(ix[i - 1]);
        a_bits += HUFF32_LEN[v] + signs;
        b_bits += HUFF33_LEN[v] + signs;
        i -= 4;
    }
    memset(g, 0, sizeof(*g));
    g->count1table_select = (b_bits < a_bits);
    int bits = g->count1table_select ? b_bits : a_bits;
    g->big_values = i / 2;
    if (switched) {
        int bounds[3] = { 0, 36 < i ? 36 : i, i };
        g->window_switching = 1;
        for (int r = 0; r < 2; r++) {
            int rb;
            g->table_select[r] = choose_table(ix, bounds[r], bounds[r + 1], &rb);
            if (g->table_select[r] < 0) return -1;
            bits += rb;
        }
        g->part2_3_length = bits;
        return bits;
    }
    int bands = 0;
    while (bands < 22 && sfb[bands] < i) bands++;
    g->region0_count = SUBDIVIDE[bands][0];
    g->region1_count = SUBDIVIDE[bands][1];
    int r1 = sfb[g->region0_count + 1], r2 = sfb[g->region0_count + g->region1_count + 2];
    int bounds[4] = { 0, r1 < i ? r1 : i, r2 < i ? r2 : i, i };
    for (int r = 0; r < 3; r++) {
        int rb;
        g->table_select[r] = choose_table(ix, bounds[r], bounds[r + 1], &rb);
        if (g->table_select[r] < 0) return -1;
        bits += rb;
    }
    g->part2_3_length = bits;
    return bits;
}

static void granule_write(BitWriter *w, const int ix[576], int sr_index, const GranuleInfo *g) {
    const int *sfb = SFB_LONG[sr_index];
    int bv = g->big_values * 2, r1 = 36, r2 = 576;
    if (!g->window_switching) {
        r1 = sfb[g->region0_count + 1];
        r2 = sfb[g->region0_count + g->region1_count + 2];
    }
    for (int i = 0; i < bv; i += 2) {
        int t = g->table_select[(i < r1) ? 0 : (i < r2) ? 1 : 2];
        if (t == 0) continue;
        const HuffSource *h = &HUFF_SRC[huff_src(t)];
        int lb = HUFF_LINBITS[t], x = abs(ix[i]), y = abs(ix[i + 1]);
        int cx = (lb && x > 15) ? 15 : x, cy = (lb && y > 15) ? 15 : y, e = cx * h->dim + cy;
        bw_put(w, h->code[e], h->len[e]);
        if (lb && x >= 15) bw_put(w, (uint32_t)(x - 15), lb);
        if (x) bw_put(w, ix[i] < 0, 1);
        if (lb && y >= 15) bw_put(w, (uint32_t)(y - 15), lb);
        if (y) bw_put(w, ix[i + 1] < 0, 1);
    }
    const uint16_t *code = g->count1table_select ? HUFF33_CODE : HUFF32_CODE;
    const uint8_t *len = g->count1table_select ? HUFF33_LEN : HUFF32_LEN;
    for (int i = bv, end = rzero_start(ix); i < end; i += 4) {
        int v = abs(ix[i]) << 3 | abs(ix[i + 1]) << 2 | abs(ix[i + 2]) << 1 | abs(ix[i + 3]);
        bw_put(w, code[v], len[v]);
        for (int j = 0; j < 4; j++) if (ix[i + j]) bw_put(w, ix[i + j] < 0, 1);
    }
}

/* ---- Quantizing: ix = nint((|xr| / step)^(3/4) - 0.0946), step = 2^((u - 210) / 4) ---- */
static float g_enc_pow43[8207];   /* ix^(4/3): what the decoder makes of a value */
static float g_enc_step[256];     /* step, for gain u */
static float g_enc_istep34[256];  /* step^(-3/4) */
static pthread_once_t g_enc_tables_once = PTHREAD_ONCE_INIT;

static void enc_tables_init(void) {
    for (int i = 0; i < 8207; i++) g_enc_pow43[i] = (float)pow((double)i, 4.0 / 3.0);
    for (int u = 0; u < 256; u++) {
        g_enc_step[u] = (float)pow(2.0, (u - 210) / 4.0);
        g_enc_istep34[u] = (float)pow(2.0, -0.1875 * (u - 210));
    }
}

static void enc_tables(void) {
    pthread_once(&g_enc_tables_once, enc_tables_init);
}

/* Quantize lines [lo, hi) at gain u (into ix, when given); the noise energy that
 * leaves, or -1 when a value would be too big to code */
static float band_quantize(const float *xr, const float *xr34, int lo, int hi, int u, int *ix) {
    float istep = g_enc_istep34[u], step = g_enc_step[u], noise = 0.0f;
    for (int i = lo; i < hi; i++) {
        float v = xr34[i] * istep;
        if (v > 8206.5f) return -1.0f;
        int q = (int)(v + 0.4054f);
        float d = fabsf(xr[i]) - g_enc_pow43[q] * step;
        noise += d * d;
        if (ix) ix[i] = (xr[i] < 0.0f) ? -q : q;
    }
    return noise;
}

/* The coarsest gain at which band [lo, hi) stays within its allowed noise; floor
 * when even that one is too noisy. floor leaves room for scalefactors to make
 * the step up to four gains finer without a value growing too big. */
static int band_gain(const float *xr, const float *xr34, int lo, int hi, float allowed, int floor) {
    if (floor >= 255) return 255;
    float top = band_quantize(xr, xr34, lo, hi, 255, NULL);
    if (top >= 0.0f && top <= allowed) return 255;
    int a = floor, b = 254;
    while (a < b) {
        int mid = (a + b + 1) / 2;
        float n = band_quantize(xr, xr34, lo, hi, mid, NULL);
        if (n >= 0.0f && n <= allowed) a = mid;
        else b = mid - 1;
    }
    return a;
}

/* The bits of the scalefactors for each scalefac_compress: slen1 for bands 0 - 10, slen2 for 11 - 20 */
static const uint8_t ENC_SLEN[16][2] = {
    { 0, 0 }, { 0, 1 }, { 0, 2 }, { 0, 3 }, { 3, 0 }, { 1, 1 }, { 1, 2 }, { 1, 3 },
    { 2, 1 }, { 2, 2 }, { 2, 3 }, { 3, 1 }, { 3, 2 }, { 3, 3 }, { 4, 2 }, { 4, 3 }
};

/* The threshold of hearing at f Hz, in dB SPL (Terhardt) */
static double psy_ath_db(double f) {
    double k = (f < 20.0 ? 20.0 : f) / 1000.0;
    return 3.64 * pow(k, -0.8) - 6.5 * exp(-0.6 * (k - 3.3) * (k - 3.3)) + 0.001 * k * k * k * k;
}

static double psy_bark_of(double f) { return 13.0 * atan(0.00076 * f) + 3.5 * atan((f / 7500.0) * (f / 7500.0)); }

/* Asymmetric Bark spreading function (dB) with ~27 dB/Bark downward slope
 * (higher freqs masking lower) and ~11.5 dB/Bark upward slope (lower masking
 * higher), peaking cleanly at 0 dB for dz == 0. */
static double psy_spread_db(double dz) {
    /* db(z) = a + b*z - c*sqrt(1 + z^2), c+b = 27, c-b = 11.5 => c = 19.25, b = 7.75 */
    const double b = 7.75, c = 19.25, z0 = 0.4397730829713702, a = 17.621010186706097;
    double z = dz + z0;
    return a + b * z - c * sqrt(1.0 + z * z);
}

/* Gentle ATH lift (dB) for low bitrates (96..128 kbps / V5..V9) so quiet
 * sub-threshold treble noise does not steal bits from audible midrange. */
static double psy_ath_adjust_db(const Mp3Enc *e) {
    if (e->vbr_q >= 0) {
        if (e->vbr_q <= 4) return 0.0;
        return (e->vbr_q - 4) * 1.0;  /* V5: +1 dB, V7: +3 dB, V9: +5 dB */
    }
    int pair_kbps = (e->channels == 1) ? e->kbps * 2 : e->kbps;
    if (pair_kbps >= 160) return 0.0;
    if (pair_kbps >= 128) return 1.5;
    if (pair_kbps >= 96)  return 3.0;
    return 4.5;
}

/* The bands' Barks, the threshold of hearing in each (a full-scale sine is 96 dB and
 * comes out of the filterbank with an energy of 1) and the spreading of masking
 * along the Bark scale (exact 1.0 self-masking, Bark-weighted neighbor spreading). */
static void psy_init(Mp3Enc *e) {
    const int *sfb = SFB_LONG[e->sr_index];
    double hz = e->sample_rate / 1152.0;
    double ath_adj = psy_ath_adjust_db(e);
    for (int b = 0; b < 22; b++) {
        double lowest = 1e9;
        for (int i = sfb[b]; i < sfb[b + 1]; i++) {
            double a = psy_ath_db((i + 0.5) * hz);
            if (a < lowest) lowest = a;
        }
        double f_mid = (sfb[b] + sfb[b + 1]) * 0.5 * hz;
        double hf_relax = (ath_adj > 0.0 && f_mid > 12000.0) ? ath_adj * 0.5 * ((f_mid - 12000.0) / 4000.0) : 0.0;
        if (hf_relax > 2.5) hf_relax = 2.5;
        e->psy_ath[b] = (float)pow(10.0, (lowest + ath_adj + hf_relax - 96.0) / 10.0);
        e->psy_bark[b] = (float)psy_bark_of(f_mid);
    }
    for (int b = 0; b < 22; b++) {
        float sum = 0.0f;
        for (int k = 0; k < 22; k++) {
            double db = (b == k) ? 0.0 : psy_spread_db((double)e->psy_bark[b] - (double)e->psy_bark[k]);
            float sp = (db < -65.0) ? 0.0f : (float)pow(10.0, db / 10.0);
            e->psy_spread[b][k] = sp;
            sum += sp;
        }
        e->psy_norm[b] = (sum > 0.0f) ? (1.0f / sum) : 1.0f;
    }
}

/* The same tables for the short bands of a short window, whose lines are three
 * times as wide (a full-scale sine has about the same energy, 1, in a window) */
static void psy_init_short(Mp3Enc *e) {
    const int *sfs = SFB_SHORT[e->sr_index];
    double hz = e->sample_rate / 384.0;
    double ath_adj = psy_ath_adjust_db(e);
    for (int b = 0; b < 13; b++) {
        double lowest = 1e9;
        for (int i = sfs[b]; i < sfs[b + 1]; i++) {
            double a = psy_ath_db((i + 0.5) * hz);
            if (a < lowest) lowest = a;
        }
        e->psy_s_ath[b] = (float)pow(10.0, (lowest + ath_adj - 96.0) / 10.0);
        e->psy_s_bark[b] = (float)psy_bark_of((sfs[b] + sfs[b + 1]) * 0.5 * hz);
    }
    for (int b = 0; b < 13; b++) {
        float sum = 0.0f;
        for (int k = 0; k < 13; k++) {
            double db = (b == k) ? 0.0 : psy_spread_db((double)e->psy_s_bark[b] - (double)e->psy_s_bark[k]);
            float sp = (db < -65.0) ? 0.0f : (float)pow(10.0, db / 10.0);
            e->psy_s_spread[b][k] = sp;
            sum += sp;
        }
        e->psy_s_norm[b] = (sum > 0.0f) ? (1.0f / sum) : 1.0f;
    }
}

/* Smooth piecewise-linear least masking ratio at z Bark (ISO model 2 minval) */
static double psy_least_db(double z) {
    static const double BZ[7] = { 1.5, 4.0, 6.5, 9.0, 11.5, 15.0, 18.5 };
    static const double MV[7] = { 24.5, 20.0, 17.5, 11.5, 5.5, 2.5, 0.0 };
    if (z <= BZ[0]) return MV[0];
    for (int i = 0; i < 6; i++) {
        if (z <= BZ[i + 1]) {
            double t = (z - BZ[i]) / (BZ[i + 1] - BZ[i]);
            return MV[i] + t * (MV[i + 1] - MV[i]);
        }
    }
    return 0.0;
}

/* What each band of each window of a short granule (xr in the coded order: band by
 * band, window by window) can hide. An attack is noise, so every band masks as
 * noise does, 6 dB below itself, or by the least ratio when that is more. */
static void psy_short(Mp3Enc *e, const float *xr, float thr[39]) {
    const int *sfs = SFB_SHORT[e->sr_index];
    for (int w = 0; w < 3; w++) {
        float masker[13];
        for (int b = 0; b < 13; b++) {
            int width = sfs[b + 1] - sfs[b], base = 3 * sfs[b] + w * width;
            double sum = 0.0;
            for (int i = base; i < base + width; i++) sum += (double)xr[i] * xr[i];
            double offset_db = psy_least_db(e->psy_s_bark[b]);
            if (offset_db < 6.0) offset_db = 6.0;
            masker[b] = (float)(sum * pow(10.0, -offset_db / 10.0));
        }
        for (int b = 0; b < 13; b++) {
            float t = 0.0f;
            for (int k = 0; k < 13; k++) t += masker[k] * e->psy_s_spread[b][k];
            t *= e->psy_s_norm[b];
            thr[b * 3 + w] = t > e->psy_s_ath[b] ? t : e->psy_s_ath[b];
        }
    }
}

/* How much noise energy each band of granule xr can hide, after ISO model 2: a
 * tonal band masks noise 29 dB below itself, a noisy one 6 dB, and never less
 * than a minimum that is strictest in the bass. Tonality combines level-invariant
 * spectral flatness over a tight neighborhood with adjacent-pair concentration
 * (a tone in MDCT concentrates energy into 1..2 neighboring lines) and temporal
 * band-energy stability across granules. */
static void psy_granule(Mp3Enc *e, const float *xr, float *prev, float *prev_e, float thr[22]) {
    const int *sfb = SFB_LONG[e->sr_index];
    float masker[22];
    double band_e[22];
    for (int b = 0; b < 22; b++) {
        double sum = 0.0;
        for (int i = sfb[b]; i < sfb[b + 1]; i++) sum += (double)xr[i] * xr[i];
        band_e[b] = sum;
    }
    for (int b = 0; b < 22; b++) {
        double sum = band_e[b];
        int lo = sfb[b], hi = sfb[b + 1];
        /* Check whether this band contains a real local spectral peak rather than
         * just the decaying MDCT sidelobe skirt of a louder neighboring band */
        int has_peak = 0;
        double peak2 = 0.0, prev_p = 0.0;
        for (int i = lo; i < hi; i++) {
            double p = (double)xr[i] * xr[i];
            if (i > lo && p + prev_p > peak2) peak2 = p + prev_p;
            double pl = (i > 0) ? (double)xr[i - 1] * xr[i - 1] : 0.0;
            double pr = (i + 1 < 576) ? (double)xr[i + 1] * xr[i + 1] : 0.0;
            if (p >= pl && p >= pr && p > 0.0) has_peak = 1;
            prev_p = p;
        }
        int wlo = lo, whi = hi;
        while (whi - wlo < 16) { if (wlo > 0) wlo--; if (whi < 576) whi++; }
        int wlen = whi - wlo;
        double wsum = 0.0;
        for (int i = wlo; i < whi; i++) wsum += (double)xr[i] * xr[i];
        /* Floor anchored to both window power and ATH: keeps quiet tones tonal
         * without turning sub-ATH leakage into false tones */
        double floor_p = (double)e->psy_ath[b] * 1e-2 + (wsum / wlen) * 1e-7 + 1e-16;
        double logs = 0.0, wsum_f = 0.0;
        for (int i = wlo; i < whi; i++) {
            double p = (double)xr[i] * xr[i] + floor_p;
            wsum_f += p;
            logs += log(p);
        }
        /* Spectral flatness: about -2.5 dB for white noise, far lower for tones */
        double flat_db = 10.0 / log(10.0) * (logs / wlen - log(wsum_f / wlen));
        double tonal = (-flat_db - 2.8) / 11.5;
        tonal = tonal < 0.0 ? 0.0 : tonal > 1.0 ? 1.0 : tonal;

        /* Adjacent-pair energy concentration catches tones in wide mid/high bands
         * even when accompanied by low-level broadband noise */
        int bwidth = hi - lo;
        if (has_peak && sum > (double)e->psy_ath[b] * 10.0 && bwidth >= 6) {
            double baseline = 2.5 / (double)bwidth;
            double pair_t = (peak2 / sum - baseline) / (0.85 - baseline);
            if (pair_t > tonal) tonal = pair_t > 1.0 ? 1.0 : pair_t;
        }
        /* A band with no local peak that is far quieter than a neighbor is just a skirt */
        if (!has_peak) {
            double neigh = 0.0;
            if (b > 0 && band_e[b - 1] > neigh) neigh = band_e[b - 1];
            if (b < 21 && band_e[b + 1] > neigh) neigh = band_e[b + 1];
            if (neigh > sum * 8.0) tonal *= 0.25;
        }
        /* Temporal modulation check: sudden band-energy jumps (transients) are less
         * tonal, while steady harmonics retain full tonal protection */
        if (prev_e) {
            if (prev_e[b] > 0.0f && sum > 1e-18) {
                double pe = (double)prev_e[b];
                double jump = fabs(sum - pe) / (sum + pe);
                if (jump > 0.65) tonal *= (1.0 - (jump - 0.65) * 0.75);
            }
            prev_e[b] = (float)sum;
        }
        tonal = tonal < 0.0 ? 0.0 : tonal > 1.0 ? 1.0 : tonal;

        double least = psy_least_db(e->psy_bark[b]);
        double offset_db = tonal * 29.0 + (1.0 - tonal) * 6.0;
        if (offset_db < least) offset_db = least;
        masker[b] = (float)(sum * pow(10.0, -offset_db / 10.0));
    }
    for (int b = 0; b < 22; b++) {
        float t = 0.0f;
        for (int k = 0; k < 22; k++) t += masker[k] * e->psy_spread[b][k];
        t *= e->psy_norm[b];
        if (prev) {
            if (prev[b] > 0.0f && t > 2.0f * prev[b]) t = 2.0f * prev[b];
            prev[b] = t;
        }
        thr[b] = t > e->psy_ath[b] ? t : e->psy_ath[b];
    }
}

/* Perceptual entropy estimate (bits) for one granule against its band thresholds */
static double granule_pe(const Mp3Enc *e, int block_type, const float *xr, const float thr[39]) {
    double pe = 0.0;
    if (block_type == 2) {
        const int *sfs = SFB_SHORT[e->sr_index];
        for (int b = 0; b < 13; b++) {
            int width = sfs[b + 1] - sfs[b];
            for (int w = 0; w < 3; w++) {
                int lo = 3 * sfs[b] + w * width;
                double sum = 0.0;
                for (int i = lo; i < lo + width; i++) sum += (double)xr[i] * xr[i];
                double t = (double)thr[b * 3 + w];
                if (sum > t && t > 0.0) pe += 0.5 * (double)width * log2(sum / t);
            }
        }
        return pe;
    }
    const int *sfb = SFB_LONG[e->sr_index];
    for (int b = 0; b < 22; b++) {
        int lo = sfb[b], hi = sfb[b + 1];
        double sum = 0.0;
        for (int i = lo; i < hi; i++) sum += (double)xr[i] * xr[i];
        double t = (double)thr[b];
        if (sum > t && t > 0.0) pe += 0.5 * (double)(hi - lo) * log2(sum / t);
    }
    return pe;
}

/* Refine M/S stereo masking thresholds for one granule from the ear thresholds
 * thr_l and thr_r. Because M/S reconstruction produces L = (M + S)/sqrt(2) and
 * R = (M - S)/sqrt(2), quantization noise in M and S contributes 0.5*(N_M + N_S)
 * to both ears, so keeping thr_M + thr_S <= 2*min(thr_L, thr_R) prevents stereo
 * unmasking in the quieter ear. When one of M or S has energy below min(thr_L,
 * thr_R) (e.g. correlated mono bands where S ~ 0), its unused noise budget goes
 * to the active channel (up to 2*thr_min, +3 dB). Below ~1.5 kHz, a slight BMLD
 * bias keeps out-of-phase side noise tighter when both M and S are active. */
static void refine_ms_thresholds(const Mp3Enc *e, int block_type,
                                 const float *xr_m, const float *xr_s,
                                 const float thr_l[39], const float thr_r[39],
                                 float thr_m[39], float thr_s[39]) {
    int nbands = (block_type == 2) ? 39 : 22;
    const int *sfb = SFB_LONG[e->sr_index];
    const int *sfs = SFB_SHORT[e->sr_index];
    for (int b = 0; b < nbands; b++) {
        int lo, hi;
        float ath, bark;
        if (block_type == 2) {
            int sb = b / 3, w = b % 3, width = sfs[sb + 1] - sfs[sb];
            lo = 3 * sfs[sb] + w * width;
            hi = lo + width;
            ath = e->psy_s_ath[sb];
            bark = e->psy_s_bark[sb];
        } else {
            lo = sfb[b];
            hi = sfb[b + 1];
            ath = e->psy_ath[b];
            bark = e->psy_bark[b];
        }
        double em = 0.0, es = 0.0;
        for (int i = lo; i < hi; i++) {
            em += (double)xr_m[i] * xr_m[i];
            es += (double)xr_s[i] * xr_s[i];
        }
        float tmin = fminf(thr_l[b], thr_r[b]);
        float budget = 2.0f * tmin;
        /* BMLD: below ~1.5 kHz (~11 Bark), ears are slightly more sensitive to
         * out-of-phase (S) noise masked by an in-phase (M) tone */
        float s_share = (bark < 11.0f && em > es * 4.0) ? 0.85f : 1.0f;
        float tm = tmin, ts = tmin * s_share;
        if (es < (double)ts) {
            /* S is below its threshold: its noise cannot exceed es, freeing budget for M */
            tm = budget - (float)es;
        } else if (em < (double)tm) {
            /* M is below its threshold (anti-phase band): free budget goes to S */
            ts = budget - (float)em;
        } else {
            /* Both active: ensure tm + ts == budget */
            tm = budget - ts;
        }
        thr_m[b] = tm > ath ? tm : ath;
        thr_s[b] = ts > ath ? ts : ath;
    }
}

/* Quantize slot s so that every band keeps within q times its threshold, with as
 * few bits as the scalefactors allow: each band gets the coarsest gain that
 * holds its noise down, the global gain is the coarsest any band can be brought
 * down from, and the scalefactors make up the rest. The coarser scalefactor steps
 * (scalefac_scale) are tried when the fine ones run out of range. Returns the
 * granule's bits, or -1 when it cannot be coded. */
static int granule_quantize_short(Mp3Enc *e, int s, const float *xr, const float *xr34, const float thr[39],
                                  const int floor[39], float q);

static int granule_quantize(Mp3Enc *e, int s, const float *xr, const float *xr34, const float thr[39],
                            const int floor[39], float q) {
    if (e->block_type[s] == 2) return granule_quantize_short(e, s, xr, xr34, thr, floor, q);
    const int *sfb = SFB_LONG[e->sr_index];
    int want[22], best = -1;
    int ix[576];
    for (int b = 0; b < 22; b++) want[b] = band_gain(xr, xr34, sfb[b], sfb[b + 1], thr[b] * q, floor[b]);
    for (int scale = 0; scale < 2; scale++) {
        int m = scale ? 4 : 2, gain = want[21], sf[22] = { 0 }, maxed = 0;
        for (int b = 0; b < 21; b++) {
            int reach = want[b] + m * (b < 11 ? 15 : 7);
            if (reach < gain) gain = reach;
        }
        int top[2] = { 0, 0 };
        for (int b = 0; b < 21; b++) {
            sf[b] = (gain > want[b]) ? (gain - want[b] + m - 1) / m : 0;
            if (sf[b] > top[b > 10]) top[b > 10] = sf[b];
            maxed |= sf[b] == (b < 11 ? 15 : 7);
        }
        int compress = -1, part2 = 0;
        for (int c = 0; c < 16; c++)
            if (top[0] < (1 << ENC_SLEN[c][0]) && top[1] < (1 << ENC_SLEN[c][1]) &&
                (compress < 0 || 11 * ENC_SLEN[c][0] + 10 * ENC_SLEN[c][1] < part2)) {
                compress = c;
                part2 = 11 * ENC_SLEN[c][0] + 10 * ENC_SLEN[c][1];
            }
        int ok = 1;
        for (int b = 0; b < 22 && ok; b++) {
            int qg = gain - m * sf[b];
            if (qg < 0) qg = 0;
            ok = band_quantize(xr, xr34, sfb[b], sfb[b + 1], qg, ix) >= 0.0f;
        }
        GranuleInfo g;
        int bits = ok ? granule_bits(ix, e->sr_index, e->block_type[s] != 0, &g) : -1;
        if (bits >= 0 && bits + part2 <= 4095 && (best < 0 || bits + part2 < best)) {
            best = bits + part2;
            g.part2_3_length = best;
            g.global_gain = gain;
            g.scalefac_compress = compress;
            g.scalefac_scale = scale;
            g.block_type = e->block_type[s];
            e->gi[s] = g;
            memcpy(e->ix[s], ix, sizeof(ix));
            memcpy(e->sf[s], sf, sizeof(sf));
        }
        if (!maxed) break;
    }
    return best;
}

/* The same for a short granule: per window a subblock gain (8 gains a step) and
 * per band and window a scalefactor, sharing the global gain. Each window's gain
 * is the coarsest its bands can be brought down from; the global gain the
 * coarsest of those that the subblock gains can reach. */
static int granule_quantize_short(Mp3Enc *e, int s, const float *xr, const float *xr34, const float thr[39],
                                  const int floor[39], float q) {
    const int *sfs = SFB_SHORT[e->sr_index];
    int want[13][3], best = -1;
    int ix[576];
    for (int b = 0; b < 13; b++) {
        int width = sfs[b + 1] - sfs[b];
        for (int w = 0; w < 3; w++) {
            int lo = 3 * sfs[b] + w * width;
            want[b][w] = band_gain(xr, xr34, lo, lo + width, thr[b * 3 + w] * q, floor[b * 3 + w]);
        }
    }
    for (int scale = 0; scale < 2; scale++) {
        int m = scale ? 4 : 2, reach[3], gain = 0, maxed = 0, sbg[3], v[3], sf[39] = { 0 }, top[2] = { 0, 0 };
        for (int w = 0; w < 3; w++) {
            reach[w] = want[12][w];
            for (int b = 0; b < 12; b++)
                if (want[b][w] + m * (b < 6 ? 15 : 7) < reach[w]) reach[w] = want[b][w] + m * (b < 6 ? 15 : 7);
            if (reach[w] > gain) gain = reach[w];
        }
        for (int w = 0; w < 3; w++) if (reach[w] + 56 < gain) gain = reach[w] + 56;
        if (gain > 255) gain = 255;
        for (int w = 0; w < 3; w++) {
            sbg[w] = (gain > reach[w]) ? (gain - reach[w] + 7) / 8 : 0;
            v[w] = gain - 8 * sbg[w];
            for (int b = 0; b < 12; b++) {
                int f = (v[w] > want[b][w]) ? (v[w] - want[b][w] + m - 1) / m : 0;
                sf[b * 3 + w] = f;
                if (f > top[b >= 6]) top[b >= 6] = f;
                maxed |= f == (b < 6 ? 15 : 7);
            }
        }
        int compress = -1, part2 = 0;
        for (int c = 0; c < 16; c++)
            if (top[0] < (1 << ENC_SLEN[c][0]) && top[1] < (1 << ENC_SLEN[c][1]) &&
                (compress < 0 || 18 * ENC_SLEN[c][0] + 18 * ENC_SLEN[c][1] < part2)) {
                compress = c;
                part2 = 18 * ENC_SLEN[c][0] + 18 * ENC_SLEN[c][1];
            }
        int ok = 1;
        for (int b = 0; b < 13 && ok; b++) {
            int width = sfs[b + 1] - sfs[b];
            for (int w = 0; w < 3 && ok; w++) {
                int lo = 3 * sfs[b] + w * width;
                int qg = v[w] - (b < 12 ? m * sf[b * 3 + w] : 0);
                if (qg < 0) qg = 0;
                ok = band_quantize(xr, xr34, lo, lo + width, qg, ix) >= 0.0f;
            }
        }
        GranuleInfo g;
        int bits = ok ? granule_bits(ix, e->sr_index, 1, &g) : -1;
        if (bits >= 0 && bits + part2 <= 4095 && (best < 0 || bits + part2 < best)) {
            best = bits + part2;
            g.part2_3_length = best;
            g.global_gain = gain;
            g.scalefac_compress = compress;
            g.scalefac_scale = scale;
            g.block_type = 2;
            for (int w = 0; w < 3; w++) g.subblock_gain[w] = sbg[w];
            e->gi[s] = g;
            memcpy(e->ix[s], ix, sizeof(ix));
            memcpy(e->sf[s], sf, sizeof(sf));
        }
        if (!maxed) break;
    }
    return best;
}

/* Attacks: the first difference (a rough highpass) of each channel, in 64-sample
 * blocks over the frame and the granule after it; a block ten times (10 dB) as
 * loud as the eight before it on average, and not near silence, holds one. */
static void find_attacks(Mp3Enc *e, int flags[27]) {
    memset(flags, 0, sizeof(int) * 27);
    for (int ch = 0; ch < e->channels; ch++) {
        float energy[8 + 27], last = e->att_last[ch];
        memcpy(energy, e->att_e[ch], sizeof(e->att_e[ch]));
        for (int j = 0; j < 27; j++) {
            float sum = 0.0f;
            for (int i = 64 * j; i < 64 * j + 64; i++) {
                float d = e->in[ch][i] - last;
                last = e->in[ch][i];
                sum += d * d;
            }
            energy[8 + j] = sum;
        }
        for (int j = 0; j < 27; j++) {
            float before = 0.0f;
            for (int k = j; k < j + 8; k++) before += energy[k];
            if (energy[8 + j] > 10.0f * before / 8.0f && energy[8 + j] > 1e-4f) flags[j] = 1;
        }
        /* the next frame starts at block 18 of this one */
        memcpy(e->att_e[ch], energy + 8 + 10, sizeof(e->att_e[ch]));
        e->att_last[ch] = e->in[ch][1151];
    }
}

/* The next granule's block type, from the last one's and whether this granule and
 * the next should be short. A start block promises a short one after it; short
 * blocks end through a stop block. */
static int next_block_type(int prev, int now_short, int next_short) {
    if (prev == 1 || (now_short && prev == 2)) return 2;
    if (now_short) return 1;   /* too late to be short (only ever at the start): the next one will be */
    if (next_short) return prev == 2 ? 2 : 1;
    return prev == 2 ? 3 : 0;
}

/* Bits for all granules of a frame at noise-to-mask level qi (half dB); INT32_MAX
 * when one cannot be coded */
static int frame_bits(Mp3Enc *e, int slots, float xr[4][576], float xr34[4][576], float thr[4][39],
                      int floor[4][39], int qi) {
    float q = powf(10.0f, (float)qi * 0.05f);
    int total = 0;
    for (int s = 0; s < slots; s++) {
        int b = granule_quantize(e, s, xr[s], xr34[s], thr[s], floor[s], q);
        if (b < 0) return INT32_MAX;
        total += b;
    }
    return total;
}

static uint16_t crc16_arc(uint16_t crc, const uint8_t *p, size_t n);

/* Flush pending frames whose slots can no longer be referenced by future frames'
 * bit reservoir (or all pending frames when flush_all != 0). */
static void mp3enc_flush_ready(Mp3Enc *e, int flush_all) {
    if (!e->out || e->n_frames == 0) return;
    int count = 0;
    long drop = 0;
    while (count < e->n_frames) {
        int slot = e->frames[count].slot;
        if (!flush_all && e->slots_end - (e->stream_pos + drop + slot) <= e->res_max) break;
        const Mp3OutFrame *fr = &e->frames[count];
        if (e->offs_n == e->offs_cap) {
            int cap = e->offs_cap ? e->offs_cap * 2 : 1024;
            long *grown = (long *)realloc(e->frame_offs, sizeof(long) * (size_t)cap);
            if (grown) { e->frame_offs = grown; e->offs_cap = cap; }
        }
        if (e->offs_n < e->offs_cap) e->frame_offs[e->offs_n++] = e->total_bytes;
        const uint8_t *mp = e->md + drop;
        fwrite(fr->head, 1, 4, e->out);
        fwrite(fr->side, 1, (size_t)fr->side_len, e->out);
        fwrite(mp, 1, (size_t)slot, e->out);
        e->music_crc = crc16_arc(e->music_crc, fr->head, 4);
        e->music_crc = crc16_arc(e->music_crc, fr->side, (size_t)fr->side_len);
        e->music_crc = crc16_arc(e->music_crc, mp, (size_t)slot);
        e->total_bytes += 4 + fr->side_len + slot;
        e->flushed_frames++;
        drop += slot;
        count++;
    }
    if (count > 0) {
        int rem_frames = e->n_frames - count;
        if (rem_frames > 0) memmove(e->frames, e->frames + count, sizeof(Mp3OutFrame) * (size_t)rem_frames);
        e->n_frames = rem_frames;
        long win_used = e->slots_end - e->stream_pos;
        long rem_bytes = win_used - drop;
        if (rem_bytes < 0) rem_bytes = 0;
        if (rem_bytes > 0) memmove(e->md, e->md + drop, (size_t)rem_bytes);
        if ((size_t)rem_bytes < e->md_cap) memset(e->md + rem_bytes, 0, e->md_cap - (size_t)rem_bytes);
        e->stream_pos += drop;
    }
}

/* Stack-only bit packer for the 17/32-byte side info (avoids per-frame malloc) */
typedef struct { uint8_t *buf; size_t len; uint64_t acc; int nacc; } SidePack;
static void sp_put(SidePack *p, uint32_t v, int n) {
    if (n == 0) return;
    p->acc = (p->acc << n) | (v & (uint32_t)((1ull << n) - 1));
    p->nacc += n;
    while (p->nacc >= 8) {
        p->nacc -= 8;
        p->buf[p->len++] = (uint8_t)(p->acc >> p->nacc);
    }
}

static void mp3enc_frame(Mp3Enc *e) {
    int nch = e->channels, slots = 2 * nch;
    float xr[4][576], xr34[4][576]; /* slot = granule * channels + channel */
    /* A granule's window spans its own subband samples and the last granule's,
     * which come out of the filterbank about 240 samples after their input: so a
     * granule is short when an attack falls from 240 samples before its input to
     * 336 into it (blocks -4 to 5 of 64), where a long window would spread the
     * noise ahead of it. Both channels switch together, as mid / side needs. */
    int flags[27], blocks_short[3] = { 0, 0, 0 };
    find_attacks(e, flags);
    for (int j = -4; j <= 5; j++) blocks_short[0] |= (j < 0) ? e->att_f[j + 4] : flags[j];
    for (int j = 5; j <= 14; j++) blocks_short[1] |= flags[j];
    for (int j = 14; j <= 23; j++) blocks_short[2] |= flags[j];
    for (int k = 0; k < 4; k++) e->att_f[k] = flags[14 + k];
    int types[2];
    types[0] = next_block_type(e->prev_type, blocks_short[0], blocks_short[1]);
    types[1] = next_block_type(types[0], blocks_short[1], blocks_short[2]);
    e->prev_type = types[1];
    const int *sfs = SFB_SHORT[e->sr_index];
    for (int gr = 0; gr < 2; gr++) {
        for (int ch = 0; ch < nch; ch++) {
            float *x = xr[gr * nch + ch], sb[18][32];
            e->block_type[gr * nch + ch] = types[gr];
            analysis_subbands(&e->ana[ch], &e->in[ch][gr * 576], 1, sb);
            analysis_mdct(&e->ana[ch], sb, types[gr], x);
            if (types[gr] == 2) {
                /* line 3 * k + window of each subband is line 6 * subband + k of the
                 * window: lowpass, then into the coded order, band by band, window by window */
                float tmp[576];
                for (int i = 0; i < 576; i++) {
                    int line = (i / 18) * 6 + (i % 18) / 3;
                    tmp[i] = x[i] * e->lowpass[3 * line + 1];
                }
                for (int b = 0; b < 13; b++) {
                    int start = sfs[b], width = sfs[b + 1] - start;
                    for (int w = 0; w < 3; w++)
                        for (int i = 0; i < width; i++) x[3 * start + w * width + i] = tmp[3 * (start + i) + w];
                }
                continue;
            }
            for (int i = 0; i < 576; i++) x[i] *= e->lowpass[i];
            /* The decoder's alias-reduction butterflies, inverted */
            for (int b = 1; b < 32; b++)
                for (int i = 0; i < 8; i++) {
                    float lo = x[18 * b - 1 - i], hi = x[18 * b + i];
                    x[18 * b - 1 - i] = lo * g_alias_cs[i] + hi * g_alias_ca[i];
                    x[18 * b + i]     = hi * g_alias_cs[i] - lo * g_alias_ca[i];
                }
        }
    }
    /* Psychoacoustic masking thresholds for L/R, and for stereo frames per-granule
     * M/S evaluation with stereo masking threshold refinement. */
    float thr[4][39];
    for (int s = 0; s < slots; s++) {
        if (e->block_type[s] == 2) {
            psy_short(e, xr[s], thr[s]);
            memset(e->psy_prev[s % nch], 0, sizeof(e->psy_prev[0]));
            memset(e->psy_prev_e[s % nch], 0, sizeof(e->psy_prev_e[0]));
        } else {
            psy_granule(e, xr[s], e->psy_prev[s % nch], e->psy_prev_e[s % nch], thr[s]);
        }
    }
    int ms = 0;
    if (nch == 2) {
        float xr_ms[4][576], thr_ms[4][39];
        int want_ms[2] = { 0, 0 }, veto_ms[2] = { 0, 0 };
        double tot_lr = 0.0, tot_ms = 0.0;
        for (int gr = 0; gr < 2; gr++) {
            int s0 = gr * 2, s1 = gr * 2 + 1;
            for (int i = 0; i < 576; i++) {
                float l = xr[s0][i], r = xr[s1][i];
                xr_ms[s0][i] = (l + r) * 0.70710678f;
                xr_ms[s1][i] = (l - r) * 0.70710678f;
            }
            refine_ms_thresholds(e, types[gr], xr_ms[s0], xr_ms[s1],
                                 thr[s0], thr[s1], thr_ms[s0], thr_ms[s1]);
            double pe_lr = granule_pe(e, types[gr], xr[s0], thr[s0]) +
                           granule_pe(e, types[gr], xr[s1], thr[s1]);
            double pe_ms = granule_pe(e, types[gr], xr_ms[s0], thr_ms[s0]) +
                           granule_pe(e, types[gr], xr_ms[s1], thr_ms[s1]);
            tot_lr += pe_lr;
            tot_ms += pe_ms;
            want_ms[gr] = (pe_ms < pe_lr * 0.98);
            veto_ms[gr] = (pe_lr > 16.0 && pe_ms > pe_lr * 1.12);
        }
        /* MPEG-1 Layer III's mode_ext M/S flag is frame-wide: enable M/S when
         * both granules prefer it, or when net frame PE drops meaningfully with
         * neither granule suffering a stereo-unmasking penalty. */
        ms = (want_ms[0] && want_ms[1]) ||
             (!veto_ms[0] && !veto_ms[1] && tot_ms < tot_lr * 0.96);
        if (ms) {
            memcpy(xr, xr_ms, sizeof(xr));
            memcpy(thr, thr_ms, sizeof(thr));
        }
    }
    /* |xr|^(3/4), and per band the finest gain that keeps its biggest value codable
     * with four gains to spare for the scalefactors */
    int floor_gain[4][39];
    const int *sfb = SFB_LONG[e->sr_index];
    for (int s = 0; s < slots; s++) {
        for (int i = 0; i < 576; i++) {
            float a = fabsf(xr[s][i]);
            xr34[s][i] = sqrtf(a * sqrtf(a));
        }
        int n = (e->block_type[s] == 2) ? 39 : 22;
        for (int b = 0; b < n; b++) {
            int lo, hi;
            if (n == 39) {
                int width = sfs[b / 3 + 1] - sfs[b / 3];
                lo = 3 * sfs[b / 3] + (b % 3) * width;
                hi = lo + width;
            } else {
                lo = sfb[b];
                hi = sfb[b + 1];
            }
            float big = 0.0f;
            for (int i = lo; i < hi; i++) if (xr34[s][i] > big) big = xr34[s][i];
            int f = (big > 0.0f) ? (int)ceilf(210.0f + log2f(big / 8206.0f) / 0.1875f) + 4 : 255;
            floor_gain[s][b] = f < 0 ? 0 : f > 255 ? 255 : f;
        }
    }

    /* Choose bitrate (VBR) or fixed frame size with padding (CBR) */
    int side_len = (nch == 1) ? 17 : 32, br = e->br_index, pad = 0, slot;
    long start;
    int coded_bits = 0;
    if (e->vbr_q >= 0) {
        /* VBR: quantize to the quality target, then pick the smallest frame that holds it */
        int need = frame_bits(e, slots, xr, xr34, thr, floor_gain, e->vbr_qi);
        br = 1;
        for (; br < 14; br++) {
            int s = 144 * BITRATE_TAB[br] * 1000 / e->sample_rate - 4 - side_len;
            if (s * 8 >= need) break;
        }
        slot = 144 * BITRATE_TAB[br] * 1000 / e->sample_rate - 4 - side_len;
        coded_bits = need;
        if (need > slot * 8) {
            int lo = e->vbr_qi, hi = 160;
            while (lo < hi) {
                int mid = lo + (hi - lo) / 2;
                if (frame_bits(e, slots, xr, xr34, thr, floor_gain, mid) <= slot * 8) hi = mid; else lo = mid + 1;
            }
            coded_bits = frame_bits(e, slots, xr, xr34, thr, floor_gain, lo);
        }
        start = e->slots_end; /* no cross-frame reservoir in VBR: every frame stands alone */
    } else {
        /* Frame size with the padding byte spreading 44.1 kHz's fractional bytes */
        long num = 144L * e->kbps * 1000;
        e->frac += (int)(num % e->sample_rate);
        if (e->frac >= e->sample_rate) { e->frac -= e->sample_rate; pad = 1; }
        int frame_size = (int)(num / e->sample_rate) + pad;
        slot = frame_size - 4 - side_len;
        /* The data may start up to res_max bytes back, in earlier frames' unused slot space */
        start = e->slots_end - e->res_max;
        if (start < e->data_end) start = e->data_end;
        long avail = (e->slots_end + slot - start) * 8;

        /* The least noise (as a level against the thresholds, in half dB, from -60 to
         * +80 dB) that fits, then no less than the running target so easy frames bank
         * bytes for hard ones; the target drifts to keep the reservoir half full */
        int lo = -120, hi = 160;
        while (lo < hi) {
            int mid = lo + (hi - lo) / 2;   /* (lo + hi) / 2 rounds the wrong way below zero */
            if (frame_bits(e, slots, xr, xr34, thr, floor_gain, mid) <= avail) hi = mid; else lo = mid + 1;
        }
        int level = lo;
        if (e->res_max > 0) {
            if (e->target < -1000.0f) e->target = (float)level;
            int t = (int)lroundf(e->target);
            if (t > level && frame_bits(e, slots, xr, xr34, thr, floor_gain, t) <= avail) level = t;
        }
        coded_bits = frame_bits(e, slots, xr, xr34, thr, floor_gain, level);
    }

    /* Main data: each granule's scalefactors, then its Huffman codes */
    BitWriter *w = &e->bw;
    w->len = 0;
    w->nacc = 0;
    w->oom = 0;
    size_t max_bytes = (size_t)(e->slots_end + slot - start);
    if (coded_bits == INT32_MAX || (size_t)((coded_bits + 7) / 8) > max_bytes) {
        /* Saturated rate control: emit a valid zero-bit frame rather than overflowing e->md */
        for (int s = 0; s < slots; s++) {
            memset(&e->gi[s], 0, sizeof(e->gi[s]));
            e->gi[s].global_gain = 210;
        }
    } else {
        for (int s = 0; s < slots; s++) {
            const uint8_t *slen = ENC_SLEN[e->gi[s].scalefac_compress];
            if (e->block_type[s] == 2) {
                for (int b = 0; b < 12; b++)
                    for (int win = 0; win < 3; win++)
                        if (slen[b >= 6]) bw_put(w, (uint32_t)e->sf[s][b * 3 + win], slen[b >= 6]);
            } else {
                for (int b = 0; b < 21; b++) if (slen[b > 10]) bw_put(w, (uint32_t)e->sf[s][b], slen[b > 10]);
            }
            granule_write(w, e->ix[s], e->sr_index, &e->gi[s]);
        }
        bw_align(w);
        if (w->oom || w->len > max_bytes) {
            w->len = 0;
            for (int s = 0; s < slots; s++) {
                memset(&e->gi[s], 0, sizeof(e->gi[s]));
                e->gi[s].global_gain = 210;
            }
        }
    }
    size_t local_start = (size_t)(start - e->stream_pos);
    size_t need = (size_t)(e->slots_end - e->stream_pos + slot) + 16;
    if (need > e->md_cap) {
        size_t cap = e->md_cap ? e->md_cap : 8192;
        while (cap < need) cap *= 2;
        uint8_t *grown = (uint8_t *)realloc(e->md, cap);
        if (!grown) return;
        memset(grown + e->md_cap, 0, cap - e->md_cap);
        e->md = grown;
        e->md_cap = cap;
    }
    if (w->len) memcpy(e->md + local_start, w->buf, w->len);   /* a silent frame has no bits, and no buffer yet */
    e->data_end = start + (long)w->len;

    if (e->n_frames == e->cap_frames) {
        int cap = e->cap_frames ? e->cap_frames * 2 : 64;
        Mp3OutFrame *grown = (Mp3OutFrame *)realloc(e->frames, sizeof(Mp3OutFrame) * (size_t)cap);
        if (!grown) return;
        e->frames = grown;
        e->cap_frames = cap;
    }
    Mp3OutFrame *f = &e->frames[e->n_frames++];
    f->head[0] = 0xFF;
    f->head[1] = 0xFB; /* MPEG-1 Layer III, no CRC */
    f->head[2] = (uint8_t)(br << 4 | e->sr_index << 2 | pad << 1);
    f->head[3] = (uint8_t)((nch == 1 ? 3 : 1) << 6 | (ms ? 2 : 0) << 4);
    f->side_len = side_len;
    f->slot = slot;
    memset(f->side, 0, sizeof(f->side));
    SidePack sw = { f->side, 0, 0, 0 };
    sp_put(&sw, (uint32_t)(e->slots_end - start), 9);
    sp_put(&sw, 0, (nch == 1) ? 5 : 3);
    sp_put(&sw, 0, 4 * nch); /* scfsi */
    for (int s = 0; s < slots; s++) {
        const GranuleInfo *g = &e->gi[s];
        sp_put(&sw, (uint32_t)g->part2_3_length, 12);
        sp_put(&sw, (uint32_t)g->big_values, 9);
        sp_put(&sw, (uint32_t)g->global_gain, 8);
        sp_put(&sw, (uint32_t)g->scalefac_compress, 4);
        sp_put(&sw, (uint32_t)g->window_switching, 1);
        if (g->window_switching) {
            sp_put(&sw, (uint32_t)g->block_type, 2);
            sp_put(&sw, 0, 1); /* mixed_block */
            for (int r = 0; r < 2; r++) sp_put(&sw, (uint32_t)g->table_select[r], 5);
            for (int win = 0; win < 3; win++) sp_put(&sw, (uint32_t)g->subblock_gain[win], 3);
        } else {
            for (int r = 0; r < 3; r++) sp_put(&sw, (uint32_t)g->table_select[r], 5);
            sp_put(&sw, (uint32_t)g->region0_count, 4);
            sp_put(&sw, (uint32_t)g->region1_count, 3);
        }
        sp_put(&sw, 0, 1);     /* preflag */
        sp_put(&sw, (uint32_t)g->scalefac_scale, 1);
        sp_put(&sw, (uint32_t)g->count1table_select, 1);
    }
    e->slots_end += slot;
    mp3enc_flush_ready(e, 0);

    if (e->res_max > 0) {
        float fill = (float)(e->slots_end - e->data_end) / (float)e->res_max;
        e->target += (fill > 0.8f) ? -0.75f : (fill < 0.4f) ? 0.75f : 0.0f;
    }
}

int mp3enc_init(Mp3Enc *e, int channels, int sample_rate, int kbps) {
    memset(e, 0, sizeof(*e));
    e->vbr_q = -1;
    e->sr_index = (sample_rate == 44100) ? 0 : (sample_rate == 48000) ? 1 : (sample_rate == 32000) ? 2 : -1;
    if (MP3_IS_VBR(kbps)) {
        e->vbr_q = -1 - kbps;
    } else {
        for (int b = 1; b < 15; b++) if (BITRATE_TAB[b] == kbps) e->br_index = b;
    }
    if (channels < 1 || channels > 2 || e->sr_index < 0 || (e->vbr_q < 0 && !e->br_index)) return 0;
    e->channels = channels;
    e->sample_rate = sample_rate;
    e->kbps = (e->vbr_q >= 0) ? 0 : kbps;
    e->target = -1e9f;   /* set by the first frame */
    if (e->vbr_q >= 0) {
        static const int VBR_QI[10]  = { -8, -4, 0, 4, 8, 12, 16, 20, 24, 30 };
        static const int VBR_CUT[10] = { 20500, 20000, 19500, 19000, 18500, 17500, 16500, 15500, 14500, 13000 };
        e->vbr_qi = VBR_QI[e->vbr_q];
        e->lowpass_hz = VBR_CUT[e->vbr_q];
    } else {
        /* ISO caps the decoder's input buffer at 7680 bits, frame included */
        e->res_max = (7680 - 144 * kbps * 1000 / sample_rate * 8) / 8;
        if (e->res_max > 511) e->res_max = 511;
        if (e->res_max < 0) e->res_max = 0;
        /* Lowpass by bitrate per stereo pair: the top octave costs more bits than it is worth */
        static const int KBPS[12] = { 32, 48, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 };
        static const int CUT[12] = { 5500, 8000, 11000, 13000, 15000, 15500, 16000, 17500, 18500, 19500, 20000, 20500 };
        int pair_kbps = (channels == 1) ? kbps * 2 : kbps, k = 0;
        while (k < 11 && KBPS[k] < pair_kbps) k++;
        e->lowpass_hz = CUT[k];
    }
    float line = (float)e->lowpass_hz * 1152.0f / sample_rate;
    for (int i = 0; i < 576; i++) {
        float d = (float)i - (line - 8.0f);
        e->lowpass[i] = (d <= 0.0f) ? 1.0f : (d >= 8.0f) ? 0.0f : 0.5f + 0.5f * cosf((float)M_PI * d / 8.0f);
    }
    enc_tables();
    psy_init(e);
    psy_init_short(e);
    return 1;
}

void mp3enc_push(Mp3Enc *e, const float *pcm, int n) {
    e->samples += n;
    for (int i = 0; i < n; i++) {
        for (int c = 0; c < e->channels; c++) e->in[c][e->in_len] = pcm[i * e->channels + c];
        /* a frame goes once the granule after it is in too, to look for attacks in */
        if (++e->in_len == 1152 + 576) {
            mp3enc_frame(e);
            for (int c = 0; c < e->channels; c++) memmove(e->in[c], e->in[c] + 1152, sizeof(float) * 576);
            e->in_len = 576;
        }
    }
}

/* Append one ID3v2.4 frame (syncsafe size, no flags) to a growable buffer */
static int id3_grow(uint8_t **buf, size_t *cap, size_t need) {
    if (need <= *cap) return 1;
    size_t nc = *cap ? *cap : 512;
    while (nc < need) nc *= 2;
    uint8_t *g = (uint8_t *)realloc(*buf, nc);
    if (!g) return 0;
    *buf = g;
    *cap = nc;
    return 1;
}

static void id3_put_syncsafe(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 21) & 0x7F);
    p[1] = (uint8_t)((v >> 14) & 0x7F);
    p[2] = (uint8_t)((v >> 7) & 0x7F);
    p[3] = (uint8_t)(v & 0x7F);
}

static void id3_add_frame(uint8_t **buf, size_t *len, size_t *cap, const char id[4], const void *body, size_t blen) {
    if (!blen || blen > 0x0FFFFFFFu || !id3_grow(buf, cap, *len + 10 + blen)) return;
    uint8_t *p = *buf + *len;
    memcpy(p, id, 4);
    id3_put_syncsafe(p + 4, (uint32_t)blen);
    p[8] = p[9] = 0;
    memcpy(p + 10, body, blen);
    *len += 10 + blen;
}

static void id3_add_text(uint8_t **buf, size_t *len, size_t *cap, const char id[4], const char *s) {
    if (!s || !s[0]) return;
    size_t slen = strlen(s);
    if (!id3_grow(buf, cap, *len + 11 + slen)) return;
    uint8_t *p = *buf + *len;
    memcpy(p, id, 4);
    id3_put_syncsafe(p + 4, (uint32_t)(slen + 1));
    p[8] = p[9] = 0;
    p[10] = 3; /* UTF-8 */
    memcpy(p + 11, s, slen);
    *len += 11 + slen;
}

/* "3" or "3/12"; a total alone as "0/12", since the number has to be there */
static void id3_add_number(uint8_t **buf, size_t *len, size_t *cap, const char id[4], int no, int total) {
    char num[32] = "";
    if (total > 0)   snprintf(num, sizeof(num), "%d/%d", no > 0 ? no : 0, total);
    else if (no > 0) snprintf(num, sizeof(num), "%d", no);
    id3_add_text(buf, len, cap, id, num);
}

static void id3_add_txxx(uint8_t **buf, size_t *len, size_t *cap, const char *desc, const char *val) {
    size_t dl = strlen(desc), vl = strlen(val), blen = 1 + dl + 1 + vl;
    if (!id3_grow(buf, cap, *len + 10 + blen)) return;
    uint8_t *p = *buf + *len;
    memcpy(p, "TXXX", 4);
    id3_put_syncsafe(p + 4, (uint32_t)blen);
    p[8] = p[9] = 0;
    p[10] = 3; /* UTF-8 */
    memcpy(p + 11, desc, dl + 1);
    memcpy(p + 11 + dl + 1, val, vl);
    *len += 10 + blen;
}

/* ID3v2.4 tag in UTF-8: title, artist, album and its artist, year, genre, track and disc number, ReplayGain, lyrics, cover art */
static void write_id3_meta(FILE *f, const WriterMeta *m) {
    if (!m) return;
    uint8_t *tag = NULL;
    size_t n = 10, cap = 0;
    if (!id3_grow(&tag, &cap, 10)) return;
    memset(tag, 0, 10);

    id3_add_text(&tag, &n, &cap, "TIT2", m->title);
    id3_add_text(&tag, &n, &cap, "TPE1", m->artist);
    id3_add_text(&tag, &n, &cap, "TALB", m->album);
    id3_add_text(&tag, &n, &cap, "TPE2", m->album_artist);
    id3_add_text(&tag, &n, &cap, "TDRC", m->year);
    id3_add_text(&tag, &n, &cap, "TCON", m->genre);
    id3_add_number(&tag, &n, &cap, "TRCK", m->track_no, m->track_total);
    id3_add_number(&tag, &n, &cap, "TPOS", m->disc_no, m->disc_total);
    char num[32];
    if (m->has_replay_gain) { snprintf(num, sizeof(num), "%+.2f dB", m->replay_gain); id3_add_txxx(&tag, &n, &cap, "REPLAYGAIN_TRACK_GAIN", num); }
    if (m->has_replay_peak) { snprintf(num, sizeof(num), "%.6f", m->replay_peak);     id3_add_txxx(&tag, &n, &cap, "REPLAYGAIN_TRACK_PEAK", num); }
    if (m->has_album_gain)  { snprintf(num, sizeof(num), "%+.2f dB", m->album_gain);  id3_add_txxx(&tag, &n, &cap, "REPLAYGAIN_ALBUM_GAIN", num); }
    if (m->has_album_peak)  { snprintf(num, sizeof(num), "%.6f", m->album_peak);      id3_add_txxx(&tag, &n, &cap, "REPLAYGAIN_ALBUM_PEAK", num); }
    if (m->lyrics && m->lyrics[0]) {
        size_t ll = strlen(m->lyrics), blen = 5 + ll;
        uint8_t *body = (uint8_t *)malloc(blen);
        if (body) {
            body[0] = 3; /* UTF-8 */
            memcpy(body + 1, "eng", 3);
            body[4] = 0; /* empty description */
            memcpy(body + 5, m->lyrics, ll);
            id3_add_frame(&tag, &n, &cap, "USLT", body, blen);
            free(body);
        }
    }
    if (m->art && m->art_len > 2 && m->art_len < (32u << 20)) {
        const char *mime = (m->art[0] == 0xFF && m->art[1] == 0xD8) ? "image/jpeg" : "image/png";
        size_t ml = strlen(mime) + 1, blen = 1 + ml + 2 + m->art_len;
        uint8_t *body = (uint8_t *)malloc(blen);
        if (body) {
            body[0] = 3; /* UTF-8 */
            memcpy(body + 1, mime, ml);
            body[1 + ml] = 3;     /* front cover */
            body[1 + ml + 1] = 0; /* empty description */
            memcpy(body + 1 + ml + 2, m->art, m->art_len);
            id3_add_frame(&tag, &n, &cap, "APIC", body, blen);
            free(body);
        }
    }
    if (n > 10 && n - 10 <= 0x0FFFFFFFu) {
        memcpy(tag, "ID3\x04\x00\x00", 6);
        id3_put_syncsafe(tag + 6, (uint32_t)(n - 10));
        fwrite(tag, 1, n, f);
    }
    free(tag);
}

/* Samples between an input sample going in and coming out of a decoder, less the
 * decoder's own 529: what the analysis filterbank and MDCT hold back */
#define MP3ENC_DELAY 528

/* CRC-16 with the polynomial 0x8005, bits reflected (CRC-16/ARC), as LAME's tag uses */
static uint16_t crc16_arc(uint16_t crc, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++) crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0xA001) : (uint16_t)(crc >> 1);
    }
    return crc;
}

/* The first frame holds no sound, but an Info tag in the layout LAME made common:
 * the frame and byte counts, a seek table, and the samples the encoder added at
 * the start (its delay) and at the end (its padding), so a decoder can cut them
 * and tracks join without a gap. At bitrates whose frames are too small for the
 * tag, this one frame uses a bigger bitrate; decoders skip it either way. */
static int info_frame_dims(const Mp3Enc *e, int *br_out) {
    int nch = e->channels, side_len = (nch == 1) ? 17 : 32, need = 4 + side_len + 120 + 36;
    int br = (e->br_index > 0) ? e->br_index : 1, size = 0;
    for (; br < 15; br++)
        if ((size = 144 * BITRATE_TAB[br] * 1000 / e->sample_rate) >= need) break;
    if (br == 15) return 0;
    *br_out = br;
    return size;
}

/* Attach an output file so frames stream straight to disk (O(1) RAM): writes the
 * ID3v2.4 header and reserves space for the Info/Xing frame patched on finish. */
void mp3enc_begin(Mp3Enc *e, FILE *f, const WriterMeta *meta) {
    if (!f) return;
    write_id3_meta(f, meta);
    int br = 0, size = info_frame_dims(e, &br);
    e->out = f;
    e->info_pos = ftell(f);
    e->info_size = size;
    e->info_br = br;
    e->total_bytes = size;
    e->music_crc = 0;
    e->flushed_frames = 0;
    e->stream_pos = 0;
    if (size > 0) {
        uint8_t zero[1500];
        memset(zero, 0, (size_t)size);
        fwrite(zero, 1, (size_t)size, f);
    }
}

static void write_info_frame(Mp3Enc *e, FILE *f, long samples) {
    int nch = e->channels, side_len = (nch == 1) ? 17 : 32;
    int br = 0, size = info_frame_dims(e, &br);
    if (size == 0) return;
    uint8_t fr[1500];
    memset(fr, 0, (size_t)size);
    fr[0] = 0xFF;
    fr[1] = 0xFB;
    fr[2] = (uint8_t)(br << 4 | e->sr_index << 2);
    fr[3] = (uint8_t)((nch == 1 ? 3 : 1) << 6);
    /* the side info stays zero: no main data */
    uint16_t music_crc = 0;
    long bytes = size;
    int total_frames = 0;
    long *offs = NULL;
    int free_offs = 0;
    if (e->out) {
        music_crc = e->music_crc;
        bytes = e->total_bytes;
        total_frames = e->flushed_frames;
        offs = e->frame_offs;
    } else {
        total_frames = e->n_frames;
        long pos = 0;
        offs = (e->n_frames > 0) ? (long *)malloc(sizeof(long) * (size_t)e->n_frames) : NULL;
        free_offs = 1;
        for (int i = 0; i < e->n_frames; i++) {
            const Mp3OutFrame *o = &e->frames[i];
            if (offs) offs[i] = bytes;
            music_crc = crc16_arc(music_crc, o->head, 4);
            music_crc = crc16_arc(music_crc, o->side, (size_t)o->side_len);
            music_crc = crc16_arc(music_crc, e->md + pos, (size_t)o->slot);
            pos += o->slot;
            bytes += 4 + o->side_len + o->slot;
        }
    }
    long padding = (long)total_frames * 1152 - MP3ENC_DELAY - samples;
    uint8_t *p = fr + 4 + side_len, *l = p + 120;
    memcpy(p, e->vbr_q >= 0 ? "Xing" : "Info", 4);
    put_be32(p + 4, 0x0F);                /* frames, bytes, seek table, quality */
    put_be32(p + 8, (uint32_t)total_frames);
    put_be32(p + 12, (uint32_t)bytes);
    for (int i = 0; i < 100; i++) {
        if (offs && total_frames > 0 && bytes > 0) {
            int fi = (int)((long)i * total_frames / 100);
            if (e->out && fi >= e->offs_n) fi = e->offs_n - 1;
            long v = (fi >= 0) ? offs[fi] * 256 / bytes : 0;
            p[16 + i] = (uint8_t)(v > 255 ? 255 : v);
        } else {
            p[16 + i] = (uint8_t)(i * 256 / 100);
        }
    }
    if (free_offs) free(offs);
    put_be32(p + 116, e->vbr_q >= 0 ? (uint32_t)(100 - e->vbr_q * 10) : 0);
    memcpy(l, "MP3Player", 9);           /* the encoder */
    l[9] = (uint8_t)(e->vbr_q >= 0 ? 0x03 : 0x01); /* tag revision 0, VBR / CBR */
    l[10] = (uint8_t)(e->lowpass_hz / 100 > 255 ? 255 : e->lowpass_hz / 100);
    l[20] = (uint8_t)(e->vbr_q >= 0 ? 32 : (e->kbps > 255 ? 255 : e->kbps));
    l[21] = (uint8_t)(MP3ENC_DELAY >> 4);
    l[22] = (uint8_t)((MP3ENC_DELAY & 15) << 4 | (padding >> 8 & 15));
    l[23] = (uint8_t)(padding & 0xFF);
    put_be32(l + 28, (uint32_t)bytes);
    put_be16(l + 32, music_crc);
    put_be16(l + 34, crc16_arc(0, fr, (size_t)(l + 34 - fr)));   /* all of the frame before it */
    fwrite(fr, 1, (size_t)size, f);
}

/* Drain the encoder (padding with silence past the filterbank delay) and write the file */
void mp3enc_finish_meta(Mp3Enc *e, FILE *f, const WriterMeta *meta) {
    float silence[1152 * 2];
    memset(silence, 0, sizeof(silence));
    long samples = e->samples;
    /* the frames as before; and the granule after the last frame, which it looks ahead into */
    mp3enc_push(e, silence, 1152 - e->in_len % 1152);
    mp3enc_push(e, silence, 1152);
    mp3enc_push(e, silence, 576);
    if (e->out) {
        mp3enc_flush_ready(e, 1);
        if (e->info_size > 0 && e->info_pos >= 0 && fseek(e->out, e->info_pos, SEEK_SET) == 0) {
            write_info_frame(e, e->out, samples);
            fseek(e->out, 0, SEEK_END);
        }
    } else {
        write_id3_meta(f, meta);
        write_info_frame(e, f, samples);
        long pos = 0;
        for (int i = 0; i < e->n_frames; i++) {
            const Mp3OutFrame *fr = &e->frames[i];
            fwrite(fr->head, 1, 4, f);
            fwrite(fr->side, 1, (size_t)fr->side_len, f);
            fwrite(e->md + pos, 1, (size_t)fr->slot, f);
            pos += fr->slot;
        }
    }
    free(e->frame_offs);
    free(e->frames);
    free(e->md);
    free(e->bw.buf);
}

void mp3enc_finish(Mp3Enc *e, FILE *f, const char *artist, const char *song) {
    WriterMeta m;
    memset(&m, 0, sizeof(m));
    m.artist = artist;
    m.title = song;
    mp3enc_finish_meta(e, f, &m);
}

