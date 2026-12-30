/* Encoders and decoders checked against each other: the lossless formats must
 * give back every sample exactly, MP3 must keep the pitch and the level. */
#include "test.h"
#include "convert.h"
#include "mp3dec.h"
#include "track.h"
#include "writer.h"

#define RATE 44100

/* A test signal, 24-bit in int32: a chord, then silence, then full-scale
 * noise, then a square wave at the limits, so the FLAC encoder meets every
 * kind of subframe and the converters every extreme */
static int32_t *make_signal(long n, int channels, int bits) {
    int32_t *s = (int32_t *)malloc(sizeof(int32_t) * (size_t)(n * channels));
    uint32_t seed = 12345;
    int32_t top = (1 << 23) - 1;
    for (long i = 0; i < n; i++) {
        for (int c = 0; c < channels; c++) {
            double t = (double)i / RATE;
            int32_t v;
            long part = i * 4 / n;
            if (part == 0) v = (int32_t)(top * 0.3 * (sin(2 * M_PI * 220 * t) + 0.5 * sin(2 * M_PI * (330 + 110 * c) * t)));
            else if (part == 1) v = 0;
            else if (part == 2) { seed = seed * 1664525u + 1013904223u; v = (int32_t)(seed >> 8) - (1 << 23); }
            else v = ((i / 50) & 1) ? top : -top - 1;
            if (bits == 16) v = (v >> 8) * 256;   /* what 16 bits can hold */
            s[i * channels + c] = v;
        }
    }
    return s;
}

static void write_file(const char *path, int format, int channels, int bits, const int32_t *pcm, long n,
                       int kbps, const char *artist, const char *song) {
    Writer w;
    if (!writer_open(&w, path, format, channels, RATE, bits, kbps, artist, song)) { CHECK(0, "cannot write %s", path); return; }
    for (long i = 0; i < n; i += 1152) writer_push(&w, pcm + i * channels, (int)(n - i < 1152 ? n - i : 1152));
    CHECK(writer_close(&w), "closing %s", path);
}

/* Every sample of a file, 24-bit, interleaved; the count per channel in *n */
static int32_t *read_file(const char *path, Track *t, long *n) {
    memset(t, 0, sizeof(*t));
    *n = 0;
    if (!load_track(path, t)) return NULL;
    Mp3Decoder *dec = (Mp3Decoder *)calloc(1, sizeof(Mp3Decoder));
    int32_t *all = (int32_t *)malloc(sizeof(int32_t) * (size_t)((t->total_frames + 1) * 1152 * t->channels));
    static int32_t blk[1152 * 2];
    for (int f = 0; f < t->total_frames; f++) {
        int got = track_read_block(t, dec, f, blk);
        memcpy(all + *n * t->channels, blk, sizeof(int32_t) * (size_t)(got * t->channels));
        *n += got;
    }
    free(dec);
    return all;
}

static void lossless_round_trip(int format, const char *ext, int channels, int bits) {
    char name[64];
    snprintf(name, sizeof(name), "rt_%dch_%d%s", channels, bits, ext);
    const char *path = test_tmp(name);
    long n = RATE * 2 + 777;   /* not a whole number of blocks */
    int32_t *in = make_signal(n, channels, bits);
    write_file(path, format, channels, bits, in, n, 0, "An Artist", "A Song");
    Track t;
    long got;
    int32_t *out = read_file(path, &t, &got);
    CHECK(out != NULL, "%s does not load", name);
    if (out) {
        CHECK(t.sample_rate == RATE && t.channels == channels && t.bits == bits,
              "%s: %d Hz %d ch %d bits", name, t.sample_rate, t.channels, t.bits);
        CHECK(got == n && t.total_samples == n, "%s: %ld samples back, %ld in", name, got, n);
        long diff = -1;
        for (long i = 0; i < n * channels && i < got * channels; i++)
            if (out[i] != in[i]) { diff = i; break; }
        CHECK(diff < 0, "%s: sample %ld differs: %d, not %d", name, diff, diff >= 0 ? out[diff] : 0, diff >= 0 ? in[diff] : 0);
        CHECK(!strcmp(t.artist, "An Artist") && !strcmp(t.song, "A Song"),
              "%s: tags read back as '%s' / '%s'", name, t.artist, t.song);
    }
    free(in);
    free(out);
    track_free(&t);
}

/* Pitch of a channel from its zero crossings, over the samples from..to */
static double pitch(const int32_t *s, int channels, int c, long from, long to) {
    long crossings = 0;
    for (long i = from + 1; i < to; i++)
        if ((s[(i - 1) * channels + c] < 0) != (s[i * channels + c] < 0)) crossings++;
    return crossings * 0.5 * RATE / (double)(to - from);
}

static double rms(const int32_t *s, int channels, int c, long from, long to) {
    double sum = 0;
    for (long i = from; i < to; i++) sum += (double)s[i * channels + c] * s[i * channels + c];
    return sqrt(sum / (double)(to - from));
}

static void mp3_round_trip(int channels, int kbps) {
    long n = RATE * 3;
    int32_t *in = (int32_t *)malloc(sizeof(int32_t) * (size_t)(n * channels));
    const double freq[2] = { 440.0, 1000.0 };
    for (long i = 0; i < n; i++)
        for (int c = 0; c < channels; c++)
            in[i * channels + c] = (int32_t)(0.5 * ((1 << 23) - 1) * sin(2 * M_PI * freq[c] * i / RATE));
    char name[64];
    snprintf(name, sizeof(name), "sine_%dch_%d.mp3", channels, kbps);
    const char *path = test_tmp(name);
    write_file(path, FMT_MP3, channels, 16, in, n, kbps, "Mp3 Artist", "Mp3 Song");
    Track t;
    long got;
    int32_t *out = read_file(path, &t, &got);
    CHECK(out != NULL, "%s does not load", name);
    if (out) {
        CHECK(t.sample_rate == RATE && t.channels == channels, "%s: %d Hz %d ch", name, t.sample_rate, t.channels);
        CHECK(got == n, "%s: %ld samples back, %ld in", name, got, n);
        for (int c = 0; c < channels; c++) {
            double p = pitch(out, channels, c, RATE / 2, RATE * 5 / 2);
            double level = 20 * log10(rms(out, channels, c, RATE / 2, RATE * 5 / 2) / rms(in, channels, c, RATE / 2, RATE * 5 / 2));
            CHECK(fabs(p - freq[c]) < 2.0, "%s ch %d: pitch %.1f Hz, not %.0f", name, c, p, freq[c]);
            CHECK(fabs(level) < 0.5, "%s ch %d: level off by %.2f dB", name, c, level);
        }
        CHECK(!strcmp(t.artist, "Mp3 Artist") && !strcmp(t.song, "Mp3 Song"),
              "%s: tags read back as '%s' / '%s'", name, t.artist, t.song);
    }
    free(in);
    free(out);
    track_free(&t);
}

/* MP3 does not keep the samples, but it keeps the time: the Info frame tells the
 * decoder the encoder's delay and padding, so a click comes back at its sample
 * and the length is the input's. At 32 kbps the Info frame needs a bigger frame
 * than the music's. */
static void mp3_timing(int rate, int channels, int kbps) {
    long n = rate + 333, at = rate / 3;
    int32_t *in = (int32_t *)calloc((size_t)(n * channels), sizeof(int32_t));
    for (int c = 0; c < channels; c++) in[at * channels + c] = 6000000;
    char name[64];
    snprintf(name, sizeof(name), "click_%d_%dch_%d.mp3", rate, channels, kbps);
    const char *path = test_tmp(name);
    Writer w;
    CHECK(writer_open(&w, path, FMT_MP3, channels, rate, 16, kbps, "", ""), "cannot write %s", name);
    for (long i = 0; i < n; i += 1152) writer_push(&w, in + i * channels, (int)(n - i < 1152 ? n - i : 1152));
    CHECK(writer_close(&w), "closing %s", name);
    Track t;
    long got, peak = -1;
    int32_t *out = read_file(path, &t, &got);
    for (long i = 0, best = -1; out && i < got; i++)
        if (abs(out[i * channels]) > best) { best = abs(out[i * channels]); peak = i; }
    CHECK(out && got == n, "%s: %ld samples back, %ld in", name, got, n);
    CHECK(peak == at, "%s: the click at %ld came back at %ld", name, at, peak);
    free(in);
    free(out);
    track_free(&t);
}

/* Bursts of noise after silence: short blocks keep the noise of each attack from
 * running ahead of it. The 20 ms before each onset stay 40 dB under the burst
 * (with long blocks only it was 27 to 36). */
static void mp3_attacks(void) {
    long gap = RATE / 2, len = RATE / 20, n = 4 * (gap + len) + gap;
    int32_t *in = (int32_t *)calloc((size_t)(n * 2), sizeof(int32_t));
    uint32_t seed = 7;
    for (int k = 0; k < 4; k++)
        for (long i = 0; i < len; i++) {
            seed = seed * 1664525u + 1013904223u;
            long at = k * (gap + len) + gap + i;
            in[at * 2] = in[at * 2 + 1] = ((int32_t)(seed >> 8) - (1 << 23)) / 2;
        }
    const char *path = test_tmp("bursts.mp3");
    write_file(path, FMT_MP3, 2, 16, in, n, 192, "", "");
    Track t;
    long got;
    int32_t *out = read_file(path, &t, &got);
    CHECK(out && got == n, "bursts: %ld samples back, %ld in", got, n);
    for (int k = 0; out && got == n && k < 4; k++) {
        long on = k * (gap + len) + gap;
        double before = 0.0, burst = 0.0;
        for (long i = on - RATE / 50; i < on - 64; i++) before += (double)out[i * 2] * out[i * 2];
        for (long i = on; i < on + len; i++) burst += (double)out[i * 2] * out[i * 2];
        double db = 10 * log10((before / (RATE / 50 - 64) + 1.0) / (burst / len));
        CHECK(db < -40.0, "bursts: %.1f dB of noise ahead of burst %d", db, k);
    }
    free(in);
    free(out);
    track_free(&t);
}

/* convert_file from one format to another keeps the samples (lossless) and the tags */
static void conversions(void) {
    long n = RATE + 100;
    int32_t *in = make_signal(n, 2, 16);
    const char *src = test_tmp("conv_src.flac");
    write_file(src, FMT_FLAC, 2, 16, in, n, 0, "Conv Artist", "Conv Song");
    static const int formats[3] = { FMT_WAV, FMT_AIFF, FMT_FLAC };
    static const char *const names[3] = { "conv.wav", "conv.aiff", "conv2.flac" };
    for (int k = 0; k < 3; k++) {
        char err[96] = "";
        const char *dst = test_tmp(names[k]);
        CHECK(convert_file(src, dst, formats[k], 0, -1, err, sizeof(err)), "convert to %s: %s", names[k], err);
        Track t;
        long got;
        int32_t *out = read_file(dst, &t, &got);
        CHECK(out && got == n && !memcmp(out, in, sizeof(int32_t) * (size_t)(n * 2)), "%s: samples changed", names[k]);
        CHECK(out && !strcmp(t.artist, "Conv Artist") && !strcmp(t.song, "Conv Song"),
              "%s: tags read back as '%s' / '%s'", names[k], t.artist, t.song);
        free(out);
        track_free(&t);
    }
    free(in);
}

static const char *const EXT[4] = { "mp3", "wav", "aiff", "flac" };   /* by FMT_* */

/* Every tag of path is that of want */
static void same_tags(const char *what, const char *path, const WriterMeta *want) {
    Track t;
    memset(&t, 0, sizeof(t));
    CHECK(load_track(path, &t), "%s: cannot load %s", what, path);
    const ExtraTags *x = &t.tags;
    const char *const name[] = { "title", "artist", "album", "album artist", "year", "genre", "lyrics" };
    const char *const got[] = { x->title, x->artist, x->album, x->album_artist, x->year, x->genre, t.lyrics ? t.lyrics : "" };
    const char *const exp[] = { want->title, want->artist, want->album, want->album_artist, want->year, want->genre, want->lyrics };
    for (int i = 0; i < 7; i++)
        CHECK(!strcmp(got[i], exp[i] ? exp[i] : ""), "%s: %s '%s', not '%s'", what, name[i], got[i], exp[i] ? exp[i] : "");
    CHECK(x->track_no == want->track_no && x->track_total == want->track_total, "%s: track %d of %d", what, x->track_no, x->track_total);
    CHECK(x->disc_no == want->disc_no && x->disc_total == want->disc_total, "%s: disc %d of %d", what, x->disc_no, x->disc_total);
    CHECK(x->has_replay_gain == want->has_replay_gain && fabsf(x->replay_gain - want->replay_gain) < 0.02f &&
          x->has_replay_peak == want->has_replay_peak && fabsf(x->replay_peak - want->replay_peak) < 0.001f,
          "%s: track gain %d %.2f, peak %d %.4f", what, x->has_replay_gain, x->replay_gain, x->has_replay_peak, x->replay_peak);
    CHECK(x->has_album_gain == want->has_album_gain && fabsf(x->album_gain - want->album_gain) < 0.02f &&
          x->has_album_peak == want->has_album_peak && fabsf(x->album_peak - want->album_peak) < 0.001f,
          "%s: album gain %d %.2f, peak %d %.4f", what, x->has_album_gain, x->album_gain, x->has_album_peak, x->album_peak);
    CHECK(x->art_len == want->art_len && (!want->art_len || (!memcmp(x->art, want->art, want->art_len) && x->art_front)),
          "%s: cover of %zu bytes", what, x->art_len);
    track_free(&t);
}

/* Each format converted to each: every tag, ReplayGain, the lyrics and the cover come along */
static void convert_metadata(void) {
    long n = RATE / 4 + 1;   /* odd, so that a mono 24-bit file needs padding before its tag */
    int32_t *in = make_signal(n, 1, 24);
    static const uint8_t fake_jpg[] = { 0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0x00, 0xFF, 0xD9 };
    WriterMeta full = {
        .title = "Caf\xC3\xA9 \xE2\x99\xAA", .artist = "Bj\xC3\xB6rk", .album = "Homog\xC3\xA9nic",
        .album_artist = "Bj\xC3\xB6rk & Friends", .year = "1997-09-22", .genre = "Trip-Hop; \xC3\x89lectronique",
        .track_no = 4, .track_total = 10, .disc_no = 1, .disc_total = 2,
        .has_replay_gain = 1, .replay_gain = -5.25f,
        .has_replay_peak = 1, .replay_peak = 0.912345f,
        .has_album_gain = 1,  .album_gain = -4.50f,
        .has_album_peak = 1,  .album_peak = 0.987654f,
        .lyrics = "[00:01.00]Line one\n[00:02.00]Caf\xC3\xA9",
        .art = fake_jpg, .art_len = sizeof(fake_jpg)
    };
    /* and with little or nothing, which must not turn into something */
    WriterMeta few = { .title = "Song", .track_total = 7, .genre = "(live)" }, none;
    memset(&none, 0, sizeof(none));
    const WriterMeta *const metas[3] = { &full, &few, &none };
    for (int m = 0; m < 3; m++) {
        for (int from = 0; from < 4; from++) {
            char src[640], name[64], err[96] = "";
            snprintf(name, sizeof(name), "meta_%d.%s", m, EXT[from]);
            snprintf(src, sizeof(src), "%s", test_tmp(name));
            Writer w;
            CHECK(writer_open_meta(&w, src, from, 1, RATE, 24, 128, metas[m]), "write %s", name);
            for (long i = 0; i < n; i += 1152) writer_push(&w, in + i, (int)(n - i < 1152 ? n - i : 1152));
            CHECK(writer_close(&w), "close %s", name);
            same_tags(name, src, metas[m]);
            for (int to = 0; to < 4; to++) {
                char dst[640], what[96];
                snprintf(what, sizeof(what), "meta_%d_%s.%s", m, EXT[from], EXT[to]);
                snprintf(dst, sizeof(dst), "%s", test_tmp(what));
                CHECK(convert_file(src, dst, to, 128, -1, err, sizeof(err)), "%s: %s", what, err);
                same_tags(what, dst, metas[m]);
            }
        }
    }
    free(in);
}

/* Ogg Vorbis, Opus and M4A files, which can only be read, converted to each format: what
 * their tags say comes along */
static void convert_read_only_metadata(void) {
    static const char *const SRC[4] = { "tests/data/tones_vorbis.ogg", "tests/data/tones_opus.opus", "tests/data/alac_16.m4a",
                                         "tests/data/aac_stereo.m4a" };
    for (int s = 0; s < 4; s++) {
        Track t;
        memset(&t, 0, sizeof(t));
        CHECK(load_track(SRC[s], &t), "load %s", SRC[s]);
        const ExtraTags *x = &t.tags;
        CHECK(x->title[0] && x->artist[0] && x->art_len > 0 && (s == 0 || (x->year[0] && x->album[0])), "%s has tags", SRC[s]);
        WriterMeta want = {
            .title = x->title, .artist = x->artist, .album = x->album, .album_artist = x->album_artist, .year = x->year,
            .genre = x->genre, .track_no = x->track_no, .track_total = x->track_total, .disc_no = x->disc_no,
            .disc_total = x->disc_total, .has_replay_gain = x->has_replay_gain, .replay_gain = x->replay_gain,
            .has_replay_peak = x->has_replay_peak, .replay_peak = x->replay_peak, .has_album_gain = x->has_album_gain,
            .album_gain = x->album_gain, .has_album_peak = x->has_album_peak, .album_peak = x->album_peak,
            .lyrics = t.lyrics, .art = x->art, .art_len = x->art_len
        };
        for (int to = 0; to < 4; to++) {
            char dst[640], what[96], err[96] = "";
            snprintf(what, sizeof(what), "read_only_%d.%s", s, EXT[to]);
            snprintf(dst, sizeof(dst), "%s", test_tmp(what));
            CHECK(convert_file(SRC[s], dst, to, 128, -1, err, sizeof(err)), "%s: %s", what, err);
            same_tags(what, dst, &want);
        }
        track_free(&t);
    }
}

/* VBR encoding: silence drops to 32 kbps, noisy sections ramp up, Xing header is
 * written, and V2 uses a higher average bitrate than V6 on the same signal */
static void mp3_vbr(void) {
    long n = RATE * 2;
    int32_t *in = make_signal(n, 2, 16);
    const char *p2 = test_tmp("vbr_v2.mp3"), *p6 = test_tmp("vbr_v6.mp3");
    write_file(p2, FMT_MP3, 2, 16, in, n, MP3_VBR(2), "Vbr Artist", "Vbr Song");
    write_file(p6, FMT_MP3, 2, 16, in, n, MP3_VBR(6), "Vbr Artist", "Vbr Song");

    Track t2, t6;
    long got2, got6;
    int32_t *out2 = read_file(p2, &t2, &got2);
    int32_t *out6 = read_file(p6, &t6, &got6);
    CHECK(out2 && got2 == n, "V2: %ld samples back, %ld in", got2, n);
    CHECK(out6 && got6 == n, "V6: %ld samples back, %ld in", got6, n);
    if (out2 && out6) {
        int has_xing = 0;
        for (size_t i = 0; i + 4 <= t2.size && i < 1024; i++)
            if (!memcmp(t2.buf + i, "Xing", 4)) { has_xing = 1; break; }
        CHECK(has_xing, "V2 starts with a Xing header");
        int min_br = INT32_MAX, max_br = 0;
        for (int f = 0; f < t2.mp3_frames; f++) {
            Mp3FrameHeader h;
            if (parse_frame_header(&t2.buf[t2.offsets[f]], &h)) {
                if (h.bitrate < min_br) min_br = h.bitrate;
                if (h.bitrate > max_br) max_br = h.bitrate;
            }
        }
        CHECK(min_br == 32000 && max_br > min_br, "V2 frame bitrates vary: %d..%d bps", min_br, max_br);
        CHECK(t2.size > t6.size, "V2 (%zu B, %d kbps) > V6 (%zu B, %d kbps)", t2.size, t2.kbps, t6.size, t6.kbps);
    }
    free(in);
    free(out2);
    free(out6);
    track_free(&t2);
    track_free(&t6);
}

static int count_ms_frames(const Track *t) {
    int ms = 0;
    for (int f = 0; f < t->mp3_frames; f++) {
        Mp3FrameHeader h;
        if (parse_frame_header(&t->buf[t->offsets[f]], &h) && h.channel_mode == 1 && (h.mode_ext & 2))
            ms++;
    }
    return ms;
}

/* M/S joint stereo switching: correlated and anti-phase signals select M/S,
 * while hard-panned and uncorrelated wide stereo stay in L/R without unmasking. */
static void mp3_stereo_ms(void) {
    long n = RATE * 2;
    int32_t *corr = (int32_t *)malloc(sizeof(int32_t) * (size_t)(n * 2));
    int32_t *anti = (int32_t *)malloc(sizeof(int32_t) * (size_t)(n * 2));
    int32_t *panned = (int32_t *)malloc(sizeof(int32_t) * (size_t)(n * 2));
    int32_t *wide = (int32_t *)malloc(sizeof(int32_t) * (size_t)(n * 2));
    double top = (1 << 23) - 1;
    for (long i = 0; i < n; i++) {
        double t = (double)i / RATE;
        double m = 0.35 * sin(2 * M_PI * 330 * t) + 0.18 * sin(2 * M_PI * 990 * t);
        corr[i * 2]     = (int32_t)(top * (m + 0.02 * sin(2 * M_PI * 1500 * t)));
        corr[i * 2 + 1] = (int32_t)(top * (m - 0.02 * sin(2 * M_PI * 1500 * t)));

        anti[i * 2]     = (int32_t)(top * m);
        anti[i * 2 + 1] = (int32_t)(-top * m);

        panned[i * 2]     = (int32_t)(top * (0.45 * sin(2 * M_PI * 440 * t) + 0.25 * sin(2 * M_PI * 2000 * t)));
        panned[i * 2 + 1] = (int32_t)(top * (0.015 * sin(2 * M_PI * 1000 * t)));

        wide[i * 2]     = (int32_t)(top * (0.3 * sin(2 * M_PI * 440 * t) + 0.15 * sin(2 * M_PI * 1760 * t)));
        wide[i * 2 + 1] = (int32_t)(top * (0.3 * sin(2 * M_PI * 659.25 * t) + 0.15 * sin(2 * M_PI * 2637 * t)));
    }

    const int32_t *sigs[4] = { corr, anti, panned, wide };
    const char *names[4] = { "ms_corr.mp3", "ms_anti.mp3", "ms_panned.mp3", "ms_wide.mp3" };
    const int expect_ms[4] = { 1, 1, 0, 0 };

    for (int k = 0; k < 4; k++) {
        const char *path = test_tmp(names[k]);
        write_file(path, FMT_MP3, 2, 16, sigs[k], n, 128, "", "");
        Track tr;
        long got;
        int32_t *out = read_file(path, &tr, &got);
        CHECK(out && got == n, "%s: %ld/%ld samples", names[k], got, n);
        if (out) {
            int ms = count_ms_frames(&tr);
            if (expect_ms[k])
                CHECK(ms * 10 >= tr.mp3_frames * 9, "%s: expected M/S, got %d/%d frames", names[k], ms, tr.mp3_frames);
            else
                CHECK(ms == 0, "%s: expected L/R, got %d/%d M/S frames", names[k], ms, tr.mp3_frames);

            for (int c = 0; c < 2; c++) {
                double sig_e = 0.0, err_e = 0.0;
                for (long i = RATE / 4; i < n - RATE / 4; i++) {
                    double s = sigs[k][i * 2 + c] / 8388608.0;
                    double d = out[i * 2 + c] / 8388608.0 - s;
                    sig_e += s * s;
                    err_e += d * d;
                }
                double snr = 10.0 * log10((sig_e + 1e-12) / (err_e + 1e-12));
                CHECK(snr > 30.0, "%s ch %d SNR %.1f dB <= 30 dB", names[k], c, snr);
            }
        }
        free(out);
        track_free(&tr);
    }
    free(corr);
    free(anti);
    free(panned);
    free(wide);
}

/* Low-bitrate psychoacoustic quality check at 96/128 kbps and V5/V7 */
static void mp3_low_bitrate(void) {
    long n = RATE * 2;
    int32_t *in = (int32_t *)malloc(sizeof(int32_t) * (size_t)(n * 2));
    double top = (1 << 23) - 1;
    for (long i = 0; i < n; i++) {
        double t = (double)i / RATE;
        double s = 0.35 * sin(2 * M_PI * 220 * t) + 0.15 * sin(2 * M_PI * 880 * t) +
                   0.05 * sin(2 * M_PI * 2500 * t);
        in[i * 2]     = (int32_t)(top * s);
        in[i * 2 + 1] = (int32_t)(top * (s * 0.95));
    }
    static const int qs[4] = { 96, 128, MP3_VBR(7), MP3_VBR(5) };
    for (int k = 0; k < 4; k++) {
        char name[64];
        snprintf(name, sizeof(name), "lowbr_%d.mp3", k);
        const char *path = test_tmp(name);
        write_file(path, FMT_MP3, 2, 16, in, n, qs[k], "", "");
        Track tr;
        long got;
        int32_t *out = read_file(path, &tr, &got);
        CHECK(out && got == n, "%s: %ld/%ld samples", name, got, n);
        if (out) {
            double sig_e = 0.0, err_e = 0.0;
            for (long i = RATE / 4; i < n - RATE / 4; i++) {
                double s = in[i * 2] / 8388608.0;
                double d = out[i * 2] / 8388608.0 - s;
                sig_e += s * s;
                err_e += d * d;
            }
            double snr = 10.0 * log10((sig_e + 1e-12) / (err_e + 1e-12));
            CHECK(snr > 20.0, "%s (q=%d): SNR %.1f dB <= 20 dB", name, qs[k], snr);
        }
        free(out);
        track_free(&tr);
    }
    free(in);
}

/* mmap boundary check: files whose size is an exact 4096-byte page multiple must
 * load and decode cleanly with zero reads past EOF */
static void mmap_page_boundary(void) {
    long n = RATE / 4;
    int32_t *in = make_signal(n, 2, 16);
    const char *fl = test_tmp("page_aligned.flac");
    write_file(fl, FMT_FLAC, 2, 16, in, n, 0, "", "");
    /* Pad to an exact 4096-byte boundary with trailing 0xFF 0xF8 bytes at EOF */
    FILE *f = fopen(fl, "r+b");
    CHECK(f != NULL, "reopen page_aligned.flac");
    if (f) {
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        long pad = (4096 - (sz % 4096)) % 4096;
        if (pad < 4) pad += 4096;
        for (long i = 0; i < pad - 2; i++) fputc(0, f);
        fputc(0xFF, f);
        fputc(0xF8, f);
        fclose(f);
    }
    Track t;
    long got;
    int32_t *out = read_file(fl, &t, &got);
    CHECK(out && t.mapped && (t.size % 4096) == 0 && got == n,
          "page-aligned mmap FLAC: mapped=%d size=%zu got=%ld/%ld", t.mapped, t.size, got, n);
    free(out);
    track_free(&t);
    free(in);
}

int main(void) {
    init_dsp_tables();
    for (int ch = 1; ch <= 2; ch++) {
        for (int bits = 16; bits <= 24; bits += 8) {
            lossless_round_trip(FMT_WAV, ".wav", ch, bits);
            lossless_round_trip(FMT_AIFF, ".aiff", ch, bits);
            lossless_round_trip(FMT_FLAC, ".flac", ch, bits);
        }
    }
    mp3_round_trip(1, 96);
    mp3_round_trip(2, 192);
    mp3_round_trip(2, MP3_VBR(2));
    mp3_timing(44100, 2, 192);
    mp3_timing(44100, 2, MP3_VBR(2));
    mp3_timing(48000, 1, 32);
    mp3_timing(32000, 2, 128);
    mp3_attacks();
    mp3_vbr();
    mp3_stereo_ms();
    mp3_low_bitrate();
    conversions();
    convert_metadata();
    convert_read_only_metadata();
    mmap_page_boundary();
    return test_done("codecs");
}
