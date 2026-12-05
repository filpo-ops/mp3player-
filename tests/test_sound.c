/* The sound on its way out: volume, the equalizer, and the words written to the
 * sink, 32-bit or dithered down to 16 */
#include "test.h"
#include "audio_out.h"
#include "sound.h"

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
static size_t through_sink(int bits, const int32_t *pcm, int n, void *out, size_t out_max) {
    int fds[2];
    if (pipe(fds) < 0) return 0;
    RawAudioOut ao;
    memset(&ao, 0, sizeof(ao));
    ao.oss_fd = fds[1];
    ao.bits = bits;
    ao.dither = 12345;
    CHECK(audio_write(&ao, pcm, n, 1), "audio_write to a pipe");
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
    size_t got = through_sink(32, ref, n, w32, sizeof(w32));
    int exact = got == sizeof(int32_t) * n;
    for (int i = 0; exact && i < n; i++) exact = (w32[i] == ref[i] * 256);
    CHECK(exact, "32-bit words carry the 24 bits exactly (%zu bytes)", got);

    /* ... or, to a 16-bit sink, dithered: within one step, and right on average */
    static int16_t w16[2048];
    got = through_sink(16, ref, n, w16, sizeof(w16));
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
    return test_done("sound");
}
