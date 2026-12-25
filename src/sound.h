/* The sound on its way out: volume, mute, ReplayGain and the 10-band equalizer */
#ifndef SOUND_H
#define SOUND_H

#include "common.h"

/* The 10-band graphic equalizer, an octave from band to band */
#define EQ_BANDS 10
#define EQ_OLD_BANDS 5   /* what it had before, as older state files hold it */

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

/* The built-in presets, in the order of their buttons */
#define EQ_PRESETS 4
typedef struct { const char *name; int gain_db[EQ_BANDS]; } EqPreset;
extern const EqPreset EQ_PRESET[EQ_PRESETS];

/* The user's own presets: M1 to M3, empty until saved to */
#define EQ_USER 3
typedef struct { int set; int gain_db[EQ_BANDS]; } EqUser;
extern EqUser g_eq_user[EQ_USER];

void eq_reset(void);
/* Set one band, held to -12..12 dB; or all of them, from EQ_BANDS gains (NULL: flat) */
void eq_set_band(int band, int gain_db);
void eq_set_all(const int *gain_db);
/* Keep the bands as they stand in the user's preset slot; set them from it (0: it is empty) */
void eq_user_save(int slot);
int eq_user_load(int slot);
/* Are the bands set to exactly these gains? */
int eq_is_set_to(const int *gain_db);
/* The bands from the gains of the 5-band equalizer: the same curve, read at ten places */
void eq_set_old(const int old_db[EQ_OLD_BANDS]);
/* Linear gain factor for ReplayGain, capped at +6 dB and peak-limited against clipping */
float replay_gain_factor(float gain_db, int has_peak, float peak);
/* Unified double-precision DSP chain: EQ -> ReplayGain/volume -> soft limiter -> 24-bit PCM */
void dsp_process_block(int32_t *pcm, int samples, int channels, int sample_rate, float rg_scale, int *seek_fade);
/* Standalone helpers kept for unit tests */
void eq_process(int32_t *pcm, int samples, int channels, int sample_rate);
void volume_apply_block(int32_t *pcm, int samples, int channels, float rg_scale, int *seek_fade);

#endif
