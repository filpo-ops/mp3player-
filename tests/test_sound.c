/* The sound on its way out: volume, the equalizer, the speed, and the words written
 * to the sink, 32-bit or dithered down to 16 */
#include "test.h"
#include "audio_out.h"
#include "sound.h"
#include "tempo.h"

#define RATE 48000

static void sine(int32_t *pcm, int n, double freq, double amp) {
    for (int i = 0; i < n; i++) pcm[i] = (int32_t)lrint(amp * 8388607.0 * sin(2 * M_PI * freq * i / RATE));
}

static double rms(const int32_t *pcm, int from, int n) {
    double s = 0;
    for (int i = from; i < n; i++) s += (double)pcm[i] * pcm[i];
    return sqrt(s / (n - from));
}

/* What audio_write sends, read back through a pipe standing in for the sink */
static size_t through_sink(int bits, int channels, const int32_t *pcm, int n, void *out, size_t out_max) {
    int fds[2];
    if (pipe(fds) < 0) return 0;
    RawAudioOut ao;
    memset(&ao, 0, sizeof(ao));
    ao.oss_fd = fds[1];
    ao.bits = bits;
    ao.dither = 12345;
    CHECK(audio_write(&ao, pcm, n, channels), "audio_write to a pipe");
    close(fds[1]);
    size_t got = 0;
    ssize_t r;
    while (got < out_max && (r = read(fds[0], (char *)out + got, out_max - got)) > 0) got += (size_t)r;
    close(fds[0]);
    return got;
}

int main(void) {
    static int32_t pcm[RATE], ref[RATE];
    const int n = 2048;

    /* Full volume, no ReplayGain: every sample untouched */
    sine(ref, n, 1000, 0.5);
    memcpy(pcm, ref, sizeof(int32_t) * n);
    g_volume = 100;
    g_muted = 0;
    volume_apply_block(pcm, n, 1, 1.0f, NULL);
    CHECK(!memcmp(pcm, ref, sizeof(int32_t) * n), "volume 100 changes the samples");

    /* Volume follows a cubic curve: 50 is 1/8, -18 dB; the change ramps over one block */
    g_volume = 50;
    volume_apply_block(pcm, n, 1, 1.0f, NULL);
    memcpy(pcm, ref, sizeof(int32_t) * n);
    volume_apply_block(pcm, n, 1, 1.0f, NULL);
    double db = 20 * log10(rms(pcm, 0, n) / rms(ref, 0, n));
    CHECK(fabs(db + 18.06) < 0.05, "volume 50 is %.2f dB, not -18.06", db);
    g_muted = 1;
    volume_apply_block(pcm, n, 1, 1.0f, NULL);
    volume_apply_block(pcm, n, 1, 1.0f, NULL);
    CHECK(rms(pcm, 0, n) == 0, "muted is silent");
    g_muted = 0;
    g_volume = 100;
    volume_apply_block(pcm, n, 1, 1.0f, NULL);

    /* ReplayGain factor: +6 dB cap, and peak-based anti-clipping */
    CHECK(fabsf(replay_gain_factor(-6.0f, 0, 0.0f) - 0.50119f) < 0.001f, "RG -6 dB");
    CHECK(fabsf(replay_gain_factor(12.0f, 0, 0.0f) - 2.0f) < 0.001f, "RG +12 dB capped at 2.0");
    CHECK(fabsf(replay_gain_factor(4.0f, 1, 0.95f) - 1.0f / 0.95f) < 0.001f, "RG +4 dB clamped by 0.95 peak");
    CHECK(fabsf(replay_gain_factor(0.0f, 1, 1.10f) - 1.0f / 1.10f) < 0.001f, "RG 0 dB pulled down for >1.0 peak");
    CHECK(fabsf(replay_gain_factor(-6.0f, 1, 0.95f) - 0.50119f) < 0.001f, "RG attenuation unaffected by peak");

    /* A 1 kHz band at +6 dB lifts a 1 kHz tone by about that much, and leaves 60 Hz alone */
    for (int b = 0; b < EQ_BANDS; b++) g_eq.gain_db[b] = 0;
    g_eq.gain_db[2] = 6;
    g_eq.dirty = 1;
    g_eq.enabled = 1;
    eq_reset();
    sine(ref, RATE, 1000, 0.25);
    memcpy(pcm, ref, sizeof(int32_t) * RATE);
    eq_process(pcm, RATE, 1, RATE);
    db = 20 * log10(rms(pcm, RATE / 2, RATE) / rms(ref, RATE / 2, RATE));
    CHECK(fabs(db - 6.0) < 0.3, "EQ +6 dB at 1 kHz gives %.2f dB", db);
    eq_reset();
    sine(ref, RATE, 60, 0.25);
    memcpy(pcm, ref, sizeof(int32_t) * RATE);
    eq_process(pcm, RATE, 1, RATE);
    db = 20 * log10(rms(pcm, RATE / 2, RATE) / rms(ref, RATE / 2, RATE));
    CHECK(fabs(db) < 0.3, "EQ at 1 kHz moves 60 Hz by %.2f dB", db);
    g_eq.gain_db[2] = 0;

    /* The sink: 24-bit samples go out as 32-bit words with nothing lost */
    sine(ref, n, 997, 0.9);
    ref[0] = 8388607;
    ref[1] = -8388608;
    static int32_t w32[2048];
    size_t got = through_sink(32, 1, ref, n, w32, sizeof(w32));
    int exact = got == sizeof(int32_t) * n;
    for (int i = 0; exact && i < n; i++) exact = (w32[i] == ref[i] * 256);
    CHECK(exact, "32-bit words carry the 24 bits exactly (%zu bytes)", got);

    /* ... and blocks bigger than one 1152-sample frame (as time-stretching emits) are not cut short */
    static int32_t stereo_in[2048 * 2], stereo_w32[2048 * 2];
    for (int i = 0; i < n * 2; i++) stereo_in[i] = (i & 1 ? -1 : 1) * (i * 1024);
    got = through_sink(32, 2, stereo_in, n, stereo_w32, sizeof(stereo_w32));
    exact = got == sizeof(int32_t) * n * 2;
    for (int i = 0; exact && i < n * 2; i++) exact = (stereo_w32[i] == (int32_t)((uint32_t)stereo_in[i] << 8));
    CHECK(exact, "32-bit stereo block > 1152 samples written in full (%zu bytes)", got);

    /* ... or, to a 16-bit sink, dithered: within one step, and right on average */
    static int16_t w16[2048];
    got = through_sink(16, 1, ref, n, w16, sizeof(w16));
    CHECK(got == sizeof(int16_t) * n, "16-bit sink: %zu bytes", got);
    double worst = 0, mean = 0;
    for (int i = 2; i < n; i++) {
        double e = w16[i] - ref[i] / 256.0;
        mean += e;
        if (fabs(e) > worst) worst = fabs(e);
    }
    mean /= n - 2;
    CHECK(worst <= 1.5 && fabs(mean) < 0.05, "dither: off by up to %.2f, %.3f on average", worst, mean);
    CHECK(w16[0] == 32767 && w16[1] == -32768, "full scale stays full scale: %d %d", w16[0], w16[1]);

    /* Unified DSP pipeline: +12 dB EQ boost with -12 dB ReplayGain must not hard-clip */
    for (int b = 0; b < EQ_BANDS; b++) g_eq.gain_db[b] = 0;
    g_eq.gain_db[2] = 12;
    g_eq.dirty = 1;
    g_eq.enabled = 1;
    eq_reset();
    g_volume = 100;
    g_muted = 0;
    sine(ref, RATE, 1000, 0.8);
    memcpy(pcm, ref, sizeof(int32_t) * RATE);
    dsp_process_block(pcm, RATE, 1, RATE, 0.25f, NULL); /* -12 dB RG cancels +12 dB EQ */
    int clipped = 0;
    for (int i = RATE / 2; i < RATE; i++) if (abs(pcm[i]) >= 8388600) clipped++;
    double unity_db = 20 * log10(rms(pcm, RATE / 2, RATE) / rms(ref, RATE / 2, RATE));
    CHECK(clipped == 0 && fabs(unity_db) < 0.5,
          "unified DSP +12 dB EQ with -12 dB RG does not clip (clipped=%d, %.2f dB)", clipped, unity_db);
    g_eq.gain_db[2] = 0;
    g_eq.dirty = 1;

    /* Speed: a 440 Hz tone, fed in blocks as the engine does, comes out as long as
     * the speed makes it, at the same pitch and a steady level */
    static const double speeds[3] = { 0.75, 1.5, 2.0 };
    for (int k = 0; k < 3; k++) {
        static int32_t tone[RATE * 2 * 2], stretched[RATE * 6];
        int tn = RATE * 2;
        for (int i = 0; i < tn; i++) tone[i * 2] = tone[i * 2 + 1] = (int32_t)lrint(0.4 * 8388607.0 * sin(2 * M_PI * 440 * i / RATE));
        Tempo *t = tempo_new();
        long tgot = 0;
        for (int i = 0; i < tn; i += 1152)
            tgot += tempo_process(t, tone + i * 2, tn - i < 1152 ? tn - i : 1152, 2, RATE, speeds[k], stretched + tgot * 2, 4096);
        tempo_free(t);
        double want = tn / speeds[k];
        CHECK(tgot <= want && tgot > want - RATE * 0.05, "speed %.2f: %ld samples out of %d, wanted %.0f", speeds[k], tgot, tn, want);
        long first = -1, last = -1;
        int crossings = 0;
        for (long i = tgot / 4; i < tgot * 3 / 4; i++)
            if (stretched[(i - 1) * 2] < 0 && stretched[i * 2] >= 0) { if (first < 0) first = i; last = i; crossings++; }
        double freq = (crossings - 1) * (double)RATE / (double)(last - first);
        CHECK(fabs(freq - 440.0) < 1.0, "speed %.2f: the tone is at %.1f Hz", speeds[k], freq);
        double lo = 1e9, hi = -1e9;
        for (long s = tgot / 4; s + RATE / 100 < tgot * 3 / 4; s += RATE / 100) {
            double e = 0;
            for (int i = 0; i < RATE / 100; i++) e += (double)stretched[(s + i) * 2] * stretched[(s + i) * 2];
            e = 20 * log10(sqrt(e / (RATE / 100)) / (0.4 * 8388607.0 / sqrt(2.0)));
            if (e < lo) lo = e;
            if (e > hi) hi = e;
        }
        CHECK(lo > -0.5 && hi < 0.5, "speed %.2f: the level goes from %+.2f to %+.2f dB", speeds[k], lo, hi);
    }

    /* High sample rate (>273 kHz, e.g. 384 kHz DXD) must not stall or OOM in tempo_process */
    {
        Tempo *hi_t = tempo_new();
        static int32_t hi_in[1152 * 2], hi_out[4096 * 2];
        memset(hi_in, 0, sizeof(hi_in));
        long produced = 0;
        for (int b = 0; b < 12; b++)
            produced += tempo_process(hi_t, hi_in, 1152, 2, 384000, 1.25, hi_out, 4096);
        tempo_free(hi_t);
        CHECK(produced > 0, "tempo_process handles 384 kHz without stalling (%ld samples)", produced);
    }

    return test_done("sound");
}
