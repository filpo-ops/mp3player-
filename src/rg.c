/* EBU R128 / ITU-R BS.1770-4 integrated loudness and ReplayGain 2.0 (-18 LUFS) scanner */
#include "rg.h"
#include "mp3dec.h"
#include "track.h"

static void rg_biquad_reset(RgBiquad *q) {
    q->d1[0] = q->d1[1] = 0.0;
    q->d2[0] = q->d2[1] = 0.0;
}

static double rg_biquad_step(RgBiquad *q, double x, int ch) {
    double y = q->b0 * x + q->d1[ch];
    q->d1[ch] = q->b1 * x - q->a1 * y + q->d2[ch];
    q->d2[ch] = q->b2 * x - q->a2 * y;
    return y;
}

/* Compute exact ITU-R BS.1770-4 K-weighting biquad coefficients for any sample rate */
static void rg_init_filters(RgScanner *s, int rate) {
    double fs = (rate > 0) ? (double)rate : 48000.0;

    /* Stage 1: Acoustic head-model high-shelf pre-filter */
    double f0 = 1681.974450955533;
    if (f0 > 0.45 * fs) f0 = 0.45 * fs;
    double G = 3.999843853973347;
    double Q = 0.7071752369554196;
    double K = tan(M_PI * f0 / fs);
    double Vh = pow(10.0, G / 20.0);
    double Vb = pow(Vh, 0.4996667741545416);
    double a0 = 1.0 + K / Q + K * K;
    s->pre.b0 = (Vh + Vb * K / Q + K * K) / a0;
    s->pre.b1 = 2.0 * (K * K - Vh) / a0;
    s->pre.b2 = (Vh - Vb * K / Q + K * K) / a0;
    s->pre.a1 = 2.0 * (K * K - 1.0) / a0;
    s->pre.a2 = (1.0 - K / Q + K * K) / a0;
    rg_biquad_reset(&s->pre);

    /* Stage 2: RLB weighting high-pass filter */
    f0 = 38.13547087602444;
    Q = 0.5003270373238773;
    K = tan(M_PI * f0 / fs);
    a0 = 1.0 + K / Q + K * K;
    s->rlb.b0 = 1.0;
    s->rlb.b1 = -2.0;
    s->rlb.b2 = 1.0;
    s->rlb.a1 = 2.0 * (K * K - 1.0) / a0;
    s->rlb.a2 = (1.0 - K / Q + K * K) / a0;
    rg_biquad_reset(&s->rlb);
}

void rg_init(RgScanner *s, int sample_rate, int channels) {
    memset(s, 0, sizeof(*s));
    s->sample_rate = (sample_rate > 0) ? sample_rate : 48000;
    s->channels = (channels >= 1 && channels <= 2) ? channels : 2;
    s->step = s->sample_rate / 10;
    if (s->step < 1) s->step = 1;
    rg_init_filters(s, s->sample_rate);
}

void rg_free(RgScanner *s) {
    free(s->blocks);
    s->blocks = NULL;
    s->n_blocks = s->cap_blocks = 0;
}

static void rg_record_block(RgScanner *s, double z) {
    if (s->n_blocks == s->cap_blocks) {
        size_t ncap = s->cap_blocks ? s->cap_blocks * 2 : 1024;
        double *grown = (double *)realloc(s->blocks, ncap * sizeof(double));
        if (!grown) return;
        s->blocks = grown;
        s->cap_blocks = ncap;
    }
    s->blocks[s->n_blocks++] = z;
}

void rg_push_i32(RgScanner *s, const int32_t *pcm, int n) {
    if (n <= 0) return;
    int ch = s->channels;
    /* Mono tracks are played across both stereo channels (dual-mono), so weight = 2.0
     * gives identical LUFS for mono and dual-mono stereo per ReplayGain 2.0 / EBU R128. */
    double ch_weight = (ch == 1) ? 2.0 : 1.0;
    const double inv_scale = 1.0 / 8388608.0;

    for (int i = 0; i < n; i++) {
        double frame_e = 0.0;
        for (int c = 0; c < ch; c++) {
            double x = (double)pcm[i * ch + c] * inv_scale;
            double ax = fabs(x);
            if (ax > s->peak) s->peak = ax;
            double y = rg_biquad_step(&s->pre, x, c);
            y = rg_biquad_step(&s->rlb, y, c);
            frame_e += ch_weight * y * y;
        }
        s->cur_sum += frame_e;
        s->total_energy += frame_e;
        s->total_samples++;
        if (++s->sub_fill == s->step) {
            s->sub_sum[s->sub_idx] = s->cur_sum;
            s->sub_idx = (s->sub_idx + 1) & 3;
            s->cur_sum = 0.0;
            s->sub_fill = 0;
            s->sub_count++;
            if (s->sub_count >= 4) {
                double z = (s->sub_sum[0] + s->sub_sum[1] + s->sub_sum[2] + s->sub_sum[3]) / (4.0 * (double)s->step);
                rg_record_block(s, z);
            }
        }
    }
}

/* Two-stage EBU R128 gating (-70 LUFS absolute gate, then -10 LU relative gate) */
static RgResult rg_gate_blocks(const double *const *lists, const size_t *counts, int n_lists, double peak,
                               double fallback_z) {
    RgResult r;
    memset(&r, 0, sizeof(r));
    r.peak = (float)peak;

    /* Absolute threshold: -70.0 LUFS -> z_abs_thr = 10^((-70 + 0.691) / 10) */
    const double abs_thr = pow(10.0, (-70.0 + 0.691) / 10.0);

    size_t total_blocks = 0;
    for (int k = 0; k < n_lists; k++) total_blocks += counts[k];

    if (total_blocks == 0) {
        if (fallback_z > abs_thr) {
            r.valid = 1;
            r.lufs = -0.691 + 10.0 * log10(fallback_z);
            r.gain_db = (float)(RG_REF_LUFS - r.lufs);
        }
        return r;
    }

    double sum1 = 0.0;
    size_t cnt1 = 0;
    for (int k = 0; k < n_lists; k++) {
        for (size_t i = 0; i < counts[k]; i++) {
            double z = lists[k][i];
            if (z > abs_thr) { sum1 += z; cnt1++; }
        }
    }
    if (cnt1 == 0) return r;

    double z_mean1 = sum1 / (double)cnt1;
    double rel_thr = z_mean1 * 0.1; /* -10 LU in linear energy */
    if (rel_thr < abs_thr) rel_thr = abs_thr;

    double sum2 = 0.0;
    size_t cnt2 = 0;
    for (int k = 0; k < n_lists; k++) {
        for (size_t i = 0; i < counts[k]; i++) {
            double z = lists[k][i];
            if (z > rel_thr) { sum2 += z; cnt2++; }
        }
    }
    if (cnt2 == 0) return r;

    double z_final = sum2 / (double)cnt2;
    r.valid = 1;
    r.lufs = -0.691 + 10.0 * log10(z_final);
    r.gain_db = (float)(RG_REF_LUFS - r.lufs);
    return r;
}

RgResult rg_finish(const RgScanner *s) {
    const double *list = s->blocks;
    size_t count = s->n_blocks;
    double fallback_z = (s->total_samples > 0) ? (s->total_energy / (double)s->total_samples) : 0.0;
    return rg_gate_blocks(&list, &count, 1, s->peak, fallback_z);
}

RgResult rg_album_finish(const RgScanner *const *scanners, int count) {
    RgResult r;
    memset(&r, 0, sizeof(r));
    if (count <= 0) return r;
    const double **lists = (const double **)malloc(sizeof(double *) * (size_t)count);
    size_t *counts = (size_t *)malloc(sizeof(size_t) * (size_t)count);
    if (!lists || !counts) { free(lists); free(counts); return r; }
    double peak = 0.0, fb_e = 0.0;
    long fb_n = 0;
    for (int i = 0; i < count; i++) {
        lists[i] = scanners[i]->blocks;
        counts[i] = scanners[i]->n_blocks;
        if (scanners[i]->peak > peak) peak = scanners[i]->peak;
        fb_e += scanners[i]->total_energy;
        fb_n += scanners[i]->total_samples;
    }
    r = rg_gate_blocks(lists, counts, count, peak, fb_n > 0 ? fb_e / (double)fb_n : 0.0);
    free(lists);
    free(counts);
    return r;
}

int rg_scan_file(const char *path, RgScanner *out_scanner, RgResult *out_result) {
    Track trk;
    memset(&trk, 0, sizeof(trk));
    if (!load_track(path, &trk)) return 0;
    Mp3Decoder *dec = (Mp3Decoder *)calloc(1, sizeof(Mp3Decoder));
    if (!dec) { track_free(&trk); return 0; }
    track_start(dec, &trk);

    RgScanner local;
    RgScanner *s = out_scanner ? out_scanner : &local;
    rg_init(s, trk.sample_rate, trk.channels);

    int32_t blk[1152 * 2];
    for (int i = 0; i < trk.total_frames; i++) {
        int n = track_read_block(&trk, dec, i, blk);
        if (n < 0) break;
        if (n > 0) rg_push_i32(s, blk, n);
    }
    int whole = !track_cut(&trk);
    if (whole && out_result) *out_result = rg_finish(s);
    if (!whole || !out_scanner) rg_free(s);
    free(dec);
    track_free(&trk);
    return whole;
}
