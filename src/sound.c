/* The sound on its way out: volume, mute, ReplayGain and the 10-band equalizer */
#include "sound.h"

/* Volume (0-100), mute and ReplayGain on or off, saved between runs */
int g_volume = 100;
int g_muted;
int g_replay_gain = 1;

static const double EQ_FREQS[EQ_BANDS] = {
    31.25, 62.5, 125.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0, 16000.0
};
const char *const EQ_LABELS[EQ_BANDS] = {
    "31 HZ", "62 HZ", "125 HZ", "250 HZ", "500 HZ", "1 KHZ", "2 KHZ", "4 KHZ", "8 KHZ", "16 KHZ"
};

EqState g_eq = {
    .enabled = 1,
    .last_rate = 0,
    .dirty = 1
};

const EqPreset EQ_PRESET[EQ_PRESETS] = {
    { "BASS",  { 5, 6, 5, 3, 1, 0, 0, 0, 1, 1 } },
    { "ROCK",  { 4, 4, 3, 1, -1, -1, 1, 2, 4, 5 } },
    { "VOCAL", { -3, -2, -1, 1, 3, 4, 3, 2, 0, -1 } },
    { "ELEC",  { 5, 5, 3, 1, -1, -1, 1, 2, 3, 4 } }
};

void eq_set_band(int band, int gain_db) {
    if (band < 0 || band >= EQ_BANDS) return;
    g_eq.gain_db[band] = gain_db > 12 ? 12 : gain_db < -12 ? -12 : gain_db;
    g_eq.dirty = 1;
}

void eq_set_all(const int *gain_db) {
    for (int b = 0; b < EQ_BANDS; b++) eq_set_band(b, gain_db ? gain_db[b] : 0);
}

EqUser g_eq_user[EQ_USER];

void eq_user_save(int slot) {
    if (slot < 0 || slot >= EQ_USER) return;
    memcpy(g_eq_user[slot].gain_db, g_eq.gain_db, sizeof(g_eq.gain_db));
    g_eq_user[slot].set = 1;
}

int eq_user_load(int slot) {
    if (slot < 0 || slot >= EQ_USER || !g_eq_user[slot].set) return 0;
    eq_set_all(g_eq_user[slot].gain_db);
    return 1;
}

int eq_is_set_to(const int *gain_db) {
    return !memcmp(g_eq.gain_db, gain_db, sizeof(g_eq.gain_db));
}

void eq_set_old(const int old_db[EQ_OLD_BANDS]) {
    static const double AT[EQ_OLD_BANDS] = { 60.0, 250.0, 1000.0, 4000.0, 12000.0 };
    for (int b = 0; b < EQ_BANDS; b++) {
        double f = EQ_FREQS[b], db = old_db[f < AT[0] ? 0 : EQ_OLD_BANDS - 1];
        for (int k = 0; k + 1 < EQ_OLD_BANDS; k++)
            if (f >= AT[k] && f < AT[k + 1])
                db = old_db[k] + (old_db[k + 1] - old_db[k]) * log(f / AT[k]) / log(AT[k + 1] / AT[k]);
        eq_set_band(b, (int)lround(db));
    }
}

void eq_reset(void) {
    for (int b = 0; b < EQ_BANDS; b++) {
        g_eq.filters[b].d1[0] = g_eq.filters[b].d1[1] = 0.0;
        g_eq.filters[b].d2[0] = g_eq.filters[b].d2[1] = 0.0;
    }
}

static void eq_update_coeffs(int sample_rate) {
    if (sample_rate <= 0) sample_rate = 44100;
    if (sample_rate == g_eq.last_rate && !g_eq.dirty) return;
    g_eq.last_rate = sample_rate;
    g_eq.dirty = 0;
    for (int b = 0; b < EQ_BANDS; b++) {
        EqBiquad *eq = &g_eq.filters[b];
        int gain = g_eq.gain_db[b];
        double f0 = EQ_FREQS[b];
        /* A band the sample rate has no room for stays flat: moved down to where it would
         * fit, it would pile onto the bands already there */
        if (gain == 0 || f0 >= (double)sample_rate * 0.48) {
            eq->b0 = 1.0; eq->b1 = 0.0; eq->b2 = 0.0;
            eq->a1 = 0.0; eq->a2 = 0.0;
            eq->d1[0] = eq->d1[1] = 0.0;
            eq->d2[0] = eq->d2[1] = 0.0;
            continue;
        }
        double w0 = 2.0 * M_PI * f0 / (double)sample_rate;
        double cos_w = cos(w0);
        double sin_w = sin(w0);
        double A = pow(10.0, (double)gain / 40.0);
        /* An octave wide, the way to the next band; w0 / sin_w makes up for how the
         * filter would narrow towards the top of the range and leave a hole there */
        double alpha = sin_w * sinh(M_LN2 / 2.0 * w0 / sin_w);

        double b0 = 1.0 + alpha * A;
        double b1 = -2.0 * cos_w;
        double b2 = 1.0 - alpha * A;
        double a0 = 1.0 + alpha / A;
        double a1 = -2.0 * cos_w;
        double a2 = 1.0 - alpha / A;

        eq->b0 = b0 / a0;
        eq->b1 = b1 / a0;
        eq->b2 = b2 / a0;
        eq->a1 = a1 / a0;
        eq->a2 = a2 / a0;
    }
}

static int eq_is_active(void) {
    if (!g_eq.enabled) { eq_reset(); return 0; }
    for (int b = 0; b < EQ_BANDS; b++) if (g_eq.gain_db[b] != 0) return 1;
    eq_reset();
    return 0;
}

static double eq_sample(double x, int c) {
    for (int b = 0; b < EQ_BANDS; b++) {
        if (g_eq.gain_db[b] == 0) continue;
        EqBiquad *eq = &g_eq.filters[b];
        double y = eq->b0 * x + eq->d1[c];
        eq->d1[c] = eq->b1 * x - eq->a1 * y + eq->d2[c];
        eq->d2[c] = eq->b2 * x - eq->a2 * y;
        x = y;
    }
    return x;
}

/* Smooth soft-knee limiter above 96% full scale so EQ boosts / inter-sample peaks
 * roll off cleanly instead of hard-clipping */
static int32_t soft_limit_24(double x) {
    if (!isfinite(x)) return 0;
    const double knee = 8388607.0 * 0.96;
    const double head = 8388607.0 - knee;
    if (x > knee) x = knee + head * tanh((x - knee) / head);
    else if (x < -knee) x = -knee - head * tanh((-x - knee) / head);
    if (x >= 8388607.0) return 8388607;
    if (x <= -8388608.0) return -8388608;
    return (int32_t)lrint(x);
}

void eq_process(int32_t *pcm, int samples, int channels, int sample_rate) {
    if (!eq_is_active()) return;
    eq_update_coeffs(sample_rate);
    for (int i = 0; i < samples; i++) {
        for (int c = 0; c < channels; c++) {
            double x = eq_sample((double)pcm[i * channels + c], c);
            pcm[i * channels + c] = !isfinite(x) ? 0 : (x >= 8388607.0) ? 8388607 : (x > -8388608.0) ? (int32_t)lrint(x) : -8388608;
        }
    }
}

/* Scale a block by volume and ReplayGain, with soft easing and seek fade-in */
float replay_gain_factor(float gain_db, int has_peak, float peak) {
    float g = powf(10.0f, gain_db / 20.0f);
    if (g > 2.0f) g = 2.0f;
    if (has_peak && peak > 0.0f && g * peak > 1.0f) g = 1.0f / peak;
    return g;
}

static double g_dsp_last_gain = 1.0;
static int g_dsp_gain_init = 0;

void dsp_process_block(int32_t *pcm, int samples, int channels, int sample_rate, float rg_scale, int *seek_fade) {
    if (samples <= 0 || channels <= 0) return;
    if (sample_rate <= 0) sample_rate = 44100;
    int eq_on = eq_is_active();
    if (eq_on) eq_update_coeffs(sample_rate);

    double v = g_muted ? 0.0 : (double)g_volume / 100.0;
    double target = v * v * v * (double)rg_scale;
    if (!g_dsp_gain_init) { g_dsp_last_gain = target; g_dsp_gain_init = 1; }

    /* Ramp volume smoothly over ~6 ms (at least 1 sample, independent of block size) */
    int ramp = sample_rate * 6 / 1000;
    if (ramp < 1) ramp = 1;
    double step = (target - g_dsp_last_gain) / (double)ramp;
    double g = g_dsp_last_gain;
    int fade_len = sample_rate * 6 / 1000;
    if (fade_len < 64) fade_len = 64;
    if (seek_fade && *seek_fade > fade_len) *seek_fade = fade_len;

    for (int i = 0; i < samples; i++) {
        if (g != target) {
            g += step;
            if ((step > 0.0 && g > target) || (step < 0.0 && g < target)) g = target;
        }
        double fade = 1.0;
        if (seek_fade && *seek_fade > 0) {
            fade = 1.0 - (double)(*seek_fade) / (double)fade_len;
            (*seek_fade)--;
        }
        double total_g = g * fade;
        for (int c = 0; c < channels; c++) {
            double x = (double)pcm[i * channels + c];
            if (eq_on) x = eq_sample(x, c);
            x *= total_g;
            if (!eq_on && total_g == 1.0) continue; /* bit-exact passthrough at unity gain */
            pcm[i * channels + c] = soft_limit_24(x);
        }
    }
    g_dsp_last_gain = g;
}

void volume_apply_block(int32_t *pcm, int samples, int channels, float rg_scale, int *seek_fade) {
    static double last = 1.0;
    static int init = 0;
    if (samples <= 0) return;
    double v = g_muted ? 0.0 : (double)g_volume / 100.0;
    double gain = v * v * v * (double)rg_scale;
    if (!init) { last = gain; init = 1; }
    for (int i = 0; i < samples; i++) {
        double g = last + (gain - last) * (double)(i + 1) / (double)samples;
        double fade = 1.0;
        if (seek_fade && *seek_fade > 0) {
            fade = 1.0 - (double)(*seek_fade) / 256.0;
            (*seek_fade)--;
        }
        double total_g = g * fade;
        for (int c = 0; c < channels; c++) {
            double x = (double)pcm[i * channels + c] * total_g;
            pcm[i * channels + c] = !isfinite(x) ? 0 : (x >= 8388607.0) ? 8388607 : (x > -8388608.0) ? (int32_t)lrint(x) : -8388608;
        }
    }
    last = gain;
}

