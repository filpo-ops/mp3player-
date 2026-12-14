/* Adaptive windowed-sinc audio resampler (shared by the format converter and playback engine) */
#ifndef RESAMPLER_H
#define RESAMPLER_H

#include "common.h"

#define RS_MAX_TAPS 128
#define RS_PHASES   256
#define RS_HIST_CAP (1152 + RS_MAX_TAPS * 2)

typedef struct {
    int channels, taps;
    int from_rate, to_rate;
    double step, pos;            /* input samples per output sample; next output position */
    float kernel[RS_PHASES][RS_MAX_TAPS];
    float hist[2][RS_HIST_CAP];
    int len;
} Resampler;

/* Initialize a resampler from from_rate to to_rate (1 or 2 channels). */
void rs_init(Resampler *r, int channels, int from_rate, int to_rate);

/* Reset filter state (keeps the computed kernel). */
void rs_reset(Resampler *r);

/* Feed up to RS_HIST_CAP - r->len interleaved float samples into the history buffer.
 * Returns the number of input samples accepted. */
int rs_feed_f32(Resampler *r, const float *in, int n);

/* Feed interleaved 24-bit int32 samples (scaled internally to float). */
int rs_feed_i32(Resampler *r, const int32_t *in, int n);

/* Drain up to out_max resampled float samples into out. Returns samples written. */
int rs_drain_f32(Resampler *r, float *out, int out_max);

/* Drain up to out_max resampled 24-bit int32 samples (clamped to [-8388608, 8388607]). */
int rs_drain_i32(Resampler *r, int32_t *out, int out_max);

/* Adapt interleaved 24-bit PCM between mono (1 ch) and stereo (2 ch). in and out may alias if in_ch == out_ch. */
void pcm_adapt_channels(const int32_t *in, int n, int in_ch, int32_t *out, int out_ch);

#endif
