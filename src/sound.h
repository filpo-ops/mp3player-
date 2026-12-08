/* The sound on its way out: volume, mute, ReplayGain and the 5-band equalizer */
#ifndef SOUND_H
#define SOUND_H

#include "common.h"

/* The 5-band graphic equalizer */
#define EQ_BANDS 5

typedef struct {
    double b0, b1, b2, a1, a2;
    double d1[2], d2[2];
} EqBiquad;

typedef struct {
    int enabled;
    int gain_db[EQ_BANDS]; /* -12 to +12 dB */
    EqBiquad filters[EQ_BANDS];
    int last_rate;
    int dirty;
} EqState;

enum { RG_OFF = 0, RG_TRACK = 1, RG_ALBUM = 2 };

/* Volume 0-100, saved between runs */
extern int g_volume;
extern int g_muted;
extern int g_replay_gain;
extern const char *const EQ_LABELS[EQ_BANDS];
extern EqState g_eq;

void eq_reset(void);
/* Linear gain factor for ReplayGain, capped at +6 dB and peak-limited against clipping */
float replay_gain_factor(float gain_db, int has_peak, float peak);
/* Unified double-precision DSP chain: EQ -> ReplayGain/volume -> soft limiter -> 24-bit PCM */
void dsp_process_block(int32_t *pcm, int samples, int channels, int sample_rate, float rg_scale, int *seek_fade);
/* Standalone helpers kept for unit tests */
void eq_process(int32_t *pcm, int samples, int channels, int sample_rate);
void volume_apply_block(int32_t *pcm, int samples, int channels, float rg_scale, int *seek_fade);

#endif
