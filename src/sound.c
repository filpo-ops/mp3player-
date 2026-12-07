/* The sound on its way out: volume, mute, ReplayGain and the 5-band equalizer */
#include "sound.h"

/* Volume (0-100), mute and ReplayGain on or off, saved between runs */
int g_volume = 100;
int g_muted;
int g_replay_gain = 1;

static const float EQ_FREQS[EQ_BANDS] = { 60.0f, 250.0f, 1000.0f, 4000.0f, 12000.0f };
const char *const EQ_LABELS[EQ_BANDS] = { "60 HZ", "250 HZ", "1 KHZ", "4 KHZ", "12 KHZ" };

EqState g_eq = {
    .enabled = 1,
    .gain_db = { 0, 0, 0, 0, 0 },
    .last_rate = 0,
    .dirty = 1
};

void eq_reset(void) {
    for (int b = 0; b < EQ_BANDS; b++) {
        g_eq.filters[b].d1[0] = g_eq.filters[b].d1[1] = 0.0f;
        g_eq.filters[b].d2[0] = g_eq.filters[b].d2[1] = 0.0f;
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
        if (gain == 0) {
            eq->b0 = 1.0f; eq->b1 = 0.0f; eq->b2 = 0.0f;
            eq->a1 = 0.0f; eq->a2 = 0.0f;
            continue;
        }
        float f0 = EQ_FREQS[b];
        if (f0 >= (float)sample_rate * 0.48f) f0 = (float)sample_rate * 0.48f;
        float w0 = 2.0f * (float)M_PI * f0 / (float)sample_rate;
        float cos_w = cosf(w0);
        float sin_w = sinf(w0);
        float A = powf(10.0f, (float)gain / 40.0f);
        float Q = 1.2f;
        float alpha = sin_w / (2.0f * Q);

        float b0 = 1.0f + alpha * A;
        float b1 = -2.0f * cos_w;
        float b2 = 1.0f - alpha * A;
        float a0 = 1.0f + alpha / A;
        float a1 = -2.0f * cos_w;
        float a2 = 1.0f - alpha / A;

        eq->b0 = b0 / a0;
        eq->b1 = b1 / a0;
        eq->b2 = b2 / a0;
        eq->a1 = a1 / a0;
        eq->a2 = a2 / a0;
    }
}

void eq_process(int32_t *pcm, int samples, int channels, int sample_rate) {
    if (!g_eq.enabled) return;
    int active = 0;
    for (int b = 0; b < EQ_BANDS; b++) if (g_eq.gain_db[b] != 0) { active = 1; break; }
    if (!active) return;
    eq_update_coeffs(sample_rate);
    for (int i = 0; i < samples; i++) {
        for (int c = 0; c < channels; c++) {
            float x = (float)pcm[i * channels + c];
            for (int b = 0; b < EQ_BANDS; b++) {
                if (g_eq.gain_db[b] == 0) continue;
                EqBiquad *eq = &g_eq.filters[b];
                float y = eq->b0 * x + eq->d1[c];
                eq->d1[c] = eq->b1 * x - eq->a1 * y + eq->d2[c];
                eq->d2[c] = eq->b2 * x - eq->a2 * y;
                x = y;
            }
            pcm[i * channels + c] = (x >= 8388607.0f) ? 8388607 : (x > -8388608.0f) ? (int32_t)lrintf(x) : -8388608;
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

void volume_apply_block(int32_t *pcm, int samples, int channels, float rg_scale, int *seek_fade) {
    static float last = 1.0f;
    float v = g_muted ? 0.0f : (float)g_volume / 100.0f;
    float gain = v * v * v * rg_scale;
    for (int i = 0; i < samples; i++) {
        float g = last + (gain - last) * (float)(i + 1) / (float)samples;
        float fade = 1.0f;
        if (seek_fade && *seek_fade > 0) {
            fade = 1.0f - (float)(*seek_fade) / 256.0f;
            (*seek_fade)--;
        }
        float total_g = g * fade;
        for (int c = 0; c < channels; c++) {
            float x = (float)pcm[i * channels + c] * total_g;
            pcm[i * channels + c] = (x >= 8388607.0f) ? 8388607 : (x > -8388608.0f) ? (int32_t)lrintf(x) : -8388608;
        }
    }
    last = gain;
}

