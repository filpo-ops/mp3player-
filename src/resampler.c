/* Adaptive windowed-sinc audio resampler (32..128 taps scaled with decimation ratio, 256 phases) */
#include "resampler.h"

void rs_reset(Resampler *r) {
    int half = r->taps / 2;
    memset(r->hist, 0, sizeof(r->hist));
    r->len = half - 1; /* history of silence before the first sample */
    r->pos = r->len;
}

void rs_init(Resampler *r, int channels, int from_rate, int to_rate) {
    memset(r, 0, sizeof(*r));
    if (channels < 1) channels = 1;
    if (channels > 2) channels = 2;
    if (from_rate < 1) from_rate = 44100;
    if (to_rate < 1) to_rate = 44100;
    r->channels = channels;
    r->from_rate = from_rate;
    r->to_rate = to_rate;
    r->step = (double)from_rate / to_rate;
    /* Scale tap count with decimation factor so 192/384 kHz -> 48 kHz keeps a sharp cutoff */
    int dec = (from_rate > to_rate) ? (from_rate + to_rate - 1) / to_rate : 1;
    int taps = 32 * dec;
    if (taps > RS_MAX_TAPS) taps = RS_MAX_TAPS;
    taps = (taps + 1) & ~1; /* even */
    r->taps = taps;
    int half = taps / 2;
    double fc = 0.46 * (to_rate < from_rate ? (double)to_rate / from_rate : 1.0);
    for (int p = 0; p < RS_PHASES; p++) {
        double sum = 0.0;
        for (int j = 0; j < taps; j++) {
            double t = j - (half - 1) - (double)p / RS_PHASES;
            double sinc = (t == 0.0) ? 2.0 * fc : sin(2.0 * M_PI * fc * t) / (M_PI * t);
            double win = 0.42 + 0.5 * cos(M_PI * t / half) + 0.08 * cos(2.0 * M_PI * t / half);
            r->kernel[p][j] = (float)(sinc * win);
            sum += sinc * win;
        }
        for (int j = 0; j < taps; j++) r->kernel[p][j] = (float)((double)r->kernel[p][j] / sum);
    }
    rs_reset(r);
}

int rs_feed_f32(Resampler *r, const float *in, int n) {
    if (n <= 0) return 0;
    int space = RS_HIST_CAP - r->len;
    if (space <= 0) return 0;
    if (n > space) n = space;
    for (int i = 0; i < n; i++)
        for (int c = 0; c < r->channels; c++) r->hist[c][r->len + i] = in[i * r->channels + c];
    r->len += n;
    return n;
}

int rs_feed_i32(Resampler *r, const int32_t *in, int n) {
    if (n <= 0) return 0;
    int space = RS_HIST_CAP - r->len;
    if (space <= 0) return 0;
    if (n > space) n = space;
    for (int i = 0; i < n; i++)
        for (int c = 0; c < r->channels; c++) r->hist[c][r->len + i] = (float)in[i * r->channels + c];
    r->len += n;
    return n;
}

static void rs_compact(Resampler *r) {
    int half = r->taps / 2;
    int drop = (int)r->pos - (half - 1);
    if (drop > 0) {
        if (drop > r->len) drop = r->len;
        for (int c = 0; c < r->channels; c++)
            memmove(r->hist[c], r->hist[c] + drop, sizeof(float) * (size_t)(r->len - drop));
        r->len -= drop;
        r->pos -= drop;
    }
}

int rs_drain_f32(Resampler *r, float *out, int out_max) {
    int taps = r->taps, half = taps / 2;
    int out_n = 0;
    while (out_n < out_max && (int)r->pos + half + 1 < r->len) {
        int base = (int)r->pos;
        int phase = (int)((r->pos - base) * RS_PHASES);
        if (phase < 0) phase = 0;
        if (phase >= RS_PHASES) phase = RS_PHASES - 1;
        const float *k = r->kernel[phase];
        for (int c = 0; c < r->channels; c++) {
            const float *h = &r->hist[c][base - (half - 1)];
            float sum = 0.0f;
            for (int j = 0; j < taps; j++) sum += h[j] * k[j];
            out[out_n * r->channels + c] = sum;
        }
        out_n++;
        r->pos += r->step;
    }
    rs_compact(r);
    return out_n;
}

int rs_drain_i32(Resampler *r, int32_t *out, int out_max) {
    int taps = r->taps, half = taps / 2;
    int out_n = 0;
    while (out_n < out_max && (int)r->pos + half + 1 < r->len) {
        int base = (int)r->pos;
        int phase = (int)((r->pos - base) * RS_PHASES);
        if (phase < 0) phase = 0;
        if (phase >= RS_PHASES) phase = RS_PHASES - 1;
        const float *k = r->kernel[phase];
        for (int c = 0; c < r->channels; c++) {
            const float *h = &r->hist[c][base - (half - 1)];
            float sum = 0.0f;
            for (int j = 0; j < taps; j++) sum += h[j] * k[j];
            out[out_n * r->channels + c] = !isfinite(sum) ? 0
                                         : (sum >= 8388607.0f) ? 8388607
                                         : (sum <= -8388608.0f) ? -8388608
                                         : (int32_t)lrintf(sum);
        }
        out_n++;
        r->pos += r->step;
    }
    rs_compact(r);
    return out_n;
}

void pcm_adapt_channels(const int32_t *in, int n, int in_ch, int32_t *out, int out_ch) {
    if (n <= 0) return;
    if (in_ch == out_ch) {
        if (in != out) memcpy(out, in, sizeof(int32_t) * (size_t)n * (size_t)out_ch);
        return;
    }
    if (in_ch == 1 && out_ch == 2) {
        for (int i = n - 1; i >= 0; i--) {
            int32_t v = in[i];
            out[i * 2] = v;
            out[i * 2 + 1] = v;
        }
    } else if (in_ch == 2 && out_ch == 1) {
        for (int i = 0; i < n; i++)
            out[i] = (int32_t)(((int64_t)in[i * 2] + (int64_t)in[i * 2 + 1]) / 2);
    }
}
