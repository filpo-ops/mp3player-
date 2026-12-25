/* The sound on its way out: volume, the equalizer, the speed, and the words written
 * to the sink, 32-bit or dithered down to 16 */
#include "test.h"
#include "audio_out.h"
#include "mp3dec.h"
#include "resampler.h"
#include "rg.h"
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
    init_dsp_tables();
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
    g_eq.gain_db[5] = 6;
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
    g_eq.gain_db[5] = 0;

    /* Neighbours at the same gain make a shelf without holes: +6 dB on every band is
     * between 6 and 12 dB up all the way from the first to the last */
    for (int b = 0; b < EQ_BANDS; b++) eq_set_band(b, 6);
    double low = 99, high = -99;
    for (double hz = 32; hz < 16000; hz *= 1.19) {
        eq_reset();
        sine(ref, RATE, hz, 0.1);
        memcpy(pcm, ref, sizeof(int32_t) * RATE);
        eq_process(pcm, RATE, 1, RATE);
        db = 20 * log10(rms(pcm, RATE / 2, RATE) / rms(ref, RATE / 2, RATE));
        if (db < low) low = db;
        if (db > high) high = db;
    }
    CHECK(low > 6.0 && high < 12.0 && high - low < 3.0, "all bands at +6 dB: %.2f to %.2f dB", low, high);
    eq_set_all(NULL);

    /* The old five bands' curve on the ten: the ends as they were, between them in between */
    static const int old5[EQ_OLD_BANDS] = { 6, 2, 0, -4, 8 };
    eq_set_old(old5);
    CHECK(g_eq.gain_db[0] == 6 && g_eq.gain_db[1] == 6 && g_eq.gain_db[2] == 4 && g_eq.gain_db[3] == 2 &&
          g_eq.gain_db[5] == 0 && g_eq.gain_db[7] == -4 && g_eq.gain_db[8] == 4 && g_eq.gain_db[9] == 8,
          "five bands to ten: %d %d %d %d . %d . %d %d %d", g_eq.gain_db[0], g_eq.gain_db[1], g_eq.gain_db[2],
          g_eq.gain_db[3], g_eq.gain_db[5], g_eq.gain_db[7], g_eq.gain_db[8], g_eq.gain_db[9]);
    eq_set_all(NULL);

    /* A band above what the sample rate can carry does nothing, at its edge either */
    eq_set_band(EQ_BANDS - 1, 12);
    eq_reset();
    sine(ref, 8000, 3700, 0.25);
    memcpy(pcm, ref, sizeof(int32_t) * 8000);
    eq_process(pcm, 8000, 1, 8000);
    CHECK(!memcmp(pcm, ref, sizeof(int32_t) * 8000), "the top band changes sound at 8 kHz");
    eq_set_all(NULL);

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
    g_eq.gain_db[5] = 12;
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
    g_eq.gain_db[5] = 0;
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

    /* Resampler: upsampling (22050 -> 48000) and downsampling (96000 -> 44100) preserve frequency & level */
    {
        static const int rates[2][2] = { { 22050, 48000 }, { 96000, 44100 } };
        Resampler *rs = (Resampler *)malloc(sizeof(Resampler));
        CHECK(rs != NULL, "allocate Resampler");
        for (int k = 0; k < 2 && rs; k++) {
            int fr = rates[k][0], tr = rates[k][1];
            rs_init(rs, 2, fr, tr);
            int in_len = fr; /* 1 second */
            int32_t *in_buf = (int32_t *)malloc(sizeof(int32_t) * (size_t)in_len * 2);
            int32_t *out_buf = (int32_t *)malloc(sizeof(int32_t) * (size_t)(tr + 4096) * 2);
            for (int i = 0; i < in_len; i++) {
                int32_t s = (int32_t)lrint(0.5 * 8388607.0 * sin(2 * M_PI * 1000.0 * i / fr));
                in_buf[i * 2] = s;
                in_buf[i * 2 + 1] = -s;
            }
            int out_len = 0;
            for (int off = 0; off < in_len; off += 1152) {
                int blk = (in_len - off < 1152) ? (in_len - off) : 1152;
                int fed = rs_feed_i32(rs, in_buf + (size_t)off * 2, blk);
                CHECK(fed == blk, "rs_feed_i32 %d->%d accepted %d/%d", fr, tr, fed, blk);
                int drained;
                while ((drained = rs_drain_i32(rs, out_buf + (size_t)out_len * 2, 1152)) > 0) out_len += drained;
            }
            CHECK(abs(out_len - tr) < 128, "resampler %d->%d produced %d samples (expected ~%d)", fr, tr, out_len, tr);
            int first = -1, last = -1, crossings = 0;
            double e = 0.0;
            for (int i = out_len / 4; i < out_len * 3 / 4; i++) {
                int32_t l = out_buf[i * 2];
                if (out_buf[(i - 1) * 2] < 0 && l >= 0) { if (first < 0) first = i; last = i; crossings++; }
                e += (double)l * l;
            }
            double freq = (crossings - 1) * (double)tr / (double)(last - first);
            double db_err = 20.0 * log10(sqrt(e / (out_len / 2)) / (0.5 * 8388607.0 / sqrt(2.0)));
            CHECK(fabs(freq - 1000.0) < 2.0, "resampler %d->%d frequency %.1f Hz", fr, tr, freq);
            CHECK(fabs(db_err) < 0.2, "resampler %d->%d level error %+.2f dB", fr, tr, db_err);
            free(in_buf);
            free(out_buf);
        }
        free(rs);

        /* Channel adaptation: mono -> stereo (in-place) and stereo -> mono */
        int32_t chbuf[8] = { 1000, -2000, 3000, -4000, 0, 0, 0, 0 };
        pcm_adapt_channels(chbuf, 4, 1, chbuf, 2);
        CHECK(chbuf[0] == 1000 && chbuf[1] == 1000 && chbuf[6] == -4000 && chbuf[7] == -4000,
              "pcm_adapt_channels mono->stereo in-place");
        int32_t st[4] = { 1000, 3000, -4000, -2000 }, mo[2] = { 0, 0 };
        pcm_adapt_channels(st, 2, 2, mo, 1);
        CHECK(mo[0] == 2000 && mo[1] == -3000, "pcm_adapt_channels stereo->mono");
    }

    /* MP3_PLAYER_AUDIO=none override and audio_drop state cleanup */
    {
        setenv("MP3_PLAYER_AUDIO", "none", 1);
        RawAudioOut ao;
        audio_init(&ao, 48000, 2);
        CHECK(ao.broken == 1 && ao.pid == 0 && ao.oss_fd == -1 && ao.sample_rate == 48000 && ao.channels == 2,
              "MP3_PLAYER_AUDIO=none selects headless clock pacing");
        audio_drop(&ao);
        CHECK(ao.sample_rate == 0 && ao.channels == 0 && ao.broken == 0, "audio_drop resets sink state");
        unsetenv("MP3_PLAYER_AUDIO");
    }

    /* EBU R128 / ReplayGain 2.0 scanner */
    {
        /* EBU Tech 3341 Test 1: 1 kHz stereo sine at -23 dBFS measures -23.0 LUFS across sample rates */
        static const int rg_rates[3] = { 44100, 48000, 96000 };
        double amp23 = pow(10.0, -23.0 / 20.0);
        for (int k = 0; k < 3; k++) {
            int sr = rg_rates[k];
            RgScanner sc;
            rg_init(&sc, sr, 2);
            int32_t blk[1152 * 2];
            int total = sr * 2;
            for (int off = 0; off < total; off += 1152) {
                int m = (total - off < 1152) ? (total - off) : 1152;
                for (int i = 0; i < m; i++) {
                    int32_t v = (int32_t)lrint(amp23 * 8388608.0 * sin(2 * M_PI * 1000.0 * (off + i) / sr));
                    blk[i * 2] = v;
                    blk[i * 2 + 1] = v;
                }
                rg_push_i32(&sc, blk, m);
            }
            RgResult r = rg_finish(&sc);
            rg_free(&sc);
            CHECK(r.valid && fabs(r.lufs - (-23.0)) < 0.1,
                  "EBU R128 @ %d Hz: %.3f LUFS (want -23.0)", sr, r.lufs);
            CHECK(fabsf(r.gain_db - 5.0f) < 0.1f,
                  "ReplayGain 2.0 @ %d Hz: %+.2f dB (want +5.00)", sr, r.gain_db);
            CHECK(fabsf(r.peak - (float)amp23) < 0.002f,
                  "ReplayGain peak @ %d Hz: %.5f (want %.5f)", sr, r.peak, amp23);
        }

        /* Mono dual-mono equivalence: 1 kHz mono sine at -23 dBFS == -23.0 LUFS */
        {
            RgScanner sc;
            rg_init(&sc, 48000, 1);
            int32_t blk[1152];
            for (int off = 0; off < 96000; off += 1152) {
                int m = (96000 - off < 1152) ? (96000 - off) : 1152;
                for (int i = 0; i < m; i++)
                    blk[i] = (int32_t)lrint(amp23 * 8388608.0 * sin(2 * M_PI * 1000.0 * (off + i) / 48000.0));
                rg_push_i32(&sc, blk, m);
            }
            RgResult r = rg_finish(&sc);
            rg_free(&sc);
            CHECK(r.valid && fabs(r.lufs - (-23.0)) < 0.1, "EBU R128 mono equivalence: %.3f LUFS", r.lufs);
        }

        /* Relative gating (-10 LU): loud section (-20 dBFS) + quiet section (-40 dBFS) stays near -20 LUFS */
        {
            RgScanner sc;
            rg_init(&sc, 48000, 2);
            int32_t blk[1152 * 2];
            double amp_hi = pow(10.0, -20.0 / 20.0), amp_lo = pow(10.0, -40.0 / 20.0);
            for (int sec = 0; sec < 2; sec++) {
                double a = sec == 0 ? amp_hi : amp_lo;
                for (int off = 0; off < 96000; off += 1152) {
                    int m = (96000 - off < 1152) ? (96000 - off) : 1152;
                    for (int i = 0; i < m; i++) {
                        int32_t v = (int32_t)lrint(a * 8388608.0 * sin(2 * M_PI * 1000.0 * (off + i) / 48000.0));
                        blk[i * 2] = blk[i * 2 + 1] = v;
                    }
                    rg_push_i32(&sc, blk, m);
                }
            }
            RgResult r = rg_finish(&sc);
            rg_free(&sc);
            CHECK(r.valid && fabs(r.lufs - (-20.0)) < 0.5,
                  "EBU R128 relative gating ignores -40 dBFS tail (got %.2f LUFS)", r.lufs);
        }

        /* Silence and Album loudness aggregation */
        {
            RgScanner sil, t1, t2;
            rg_init(&sil, 48000, 2);
            int32_t zeros[1152 * 2];
            memset(zeros, 0, sizeof(zeros));
            for (int b = 0; b < 30; b++) rg_push_i32(&sil, zeros, 1152);
            RgResult rsil = rg_finish(&sil);
            CHECK(!rsil.valid && rsil.peak == 0.0f, "EBU R128 silence is invalid with 0 peak");
            rg_free(&sil);

            rg_init(&t1, 48000, 2);
            rg_init(&t2, 48000, 2);
            double a14 = pow(10.0, -14.0 / 20.0), a20 = pow(10.0, -20.0 / 20.0);
            int32_t blk[1152 * 2];
            for (int off = 0; off < 96000; off += 1152) {
                int m = (96000 - off < 1152) ? (96000 - off) : 1152;
                for (int i = 0; i < m; i++) {
                    int32_t v1 = (int32_t)lrint(a14 * 8388608.0 * sin(2 * M_PI * 1000.0 * (off + i) / 48000.0));
                    int32_t v2 = (int32_t)lrint(a20 * 8388608.0 * sin(2 * M_PI * 1000.0 * (off + i) / 48000.0));
                    blk[i * 2] = blk[i * 2 + 1] = v1;
                    rg_push_i32(&t1, &blk[i * 2], 1);
                    blk[i * 2] = blk[i * 2 + 1] = v2;
                    rg_push_i32(&t2, &blk[i * 2], 1);
                }
            }
            const RgScanner *both[2] = { &t1, &t2 };
            RgResult alb = rg_album_finish(both, 2);
            /* Mean energy of -14 and -20 dBFS is 10*log10((10^-1.4 + 10^-2.0)/2) = -16.03 LUFS */
            CHECK(alb.valid && fabs(alb.lufs - (-16.03)) < 0.25 && fabsf(alb.peak - (float)a14) < 0.003f,
                  "EBU R128 album loudness %.2f LUFS, peak %.4f", alb.lufs, alb.peak);
            rg_free(&t1);
            rg_free(&t2);
        }

        /* File scan integration on test MP3 */
        {
            RgResult fr;
            CHECK(rg_scan_file("tests/data/tones_44.mp3", NULL, &fr) && fr.valid && fr.peak > 0.01f,
                  "rg_scan_file on tones_44.mp3: %.2f LUFS, %+.2f dB, peak %.4f", fr.lufs, fr.gain_db, fr.peak);
        }
    }

    return test_done("sound");
}
