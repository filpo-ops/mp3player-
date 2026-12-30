/* M4A files as tracks: tags, every sample in its place wherever reading starts, the part
 * the file says is to be heard, damaged packets, sharing, probing, and conversion */
#include "test.h"
#include "aac.h"
#include "convert.h"
#include "m4a.h"
#include "mp3dec.h"
#include "mp4.h"
#include "probe.h"
#include "signal_at.h"
#include "track.h"

static Mp3Decoder g_dec;

/* What the 16-bit test file has at sample i, as the track gives it out */
static int32_t want16(int c, long i) { return (int32_t)((uint32_t)(signal_at(c, i) >> 8) << 8); }

/* Do the n samples at blk belong at sample at? */
static int same16(const int32_t *blk, int n, long at) {
    for (int i = 0; i < n * 2; i++) if (blk[i] != want16(i & 1, at + i / 2)) return 0;
    return 1;
}

static uint8_t *read_whole(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    uint8_t *b = (uint8_t *)calloc(1 << 17, 1);
    *size = f ? fread(b, 1, (1 << 17) - 16, f) : 0;
    if (f) fclose(f);
    return b;
}

static void tags_and_seeks(void) {
    static int32_t blk[1152 * 2], blk2[1152 * 2];
    Track t, s;
    memset(&t, 0, sizeof(t));
    memset(&s, 0, sizeof(s));
    CHECK(load_track("tests/data/alac_16.m4a", &t), "the file loads");
    if (!t.buf) return;
    CHECK(t.format == FMT_M4A && !strcmp(t.kind, "ALAC 16-BIT") && t.bits == 16, "format %d, '%s'", t.format, t.kind);
    CHECK(t.total_samples == 9500 && t.sample_rate == 44100 && t.channels == 2, "%ld samples", t.total_samples);
    CHECK(t.kbps > 300 && t.kbps < 1411, "%d kbps", t.kbps);
    CHECK(!strcmp(t.title, "Alac Artist - Alac Title"), "title '%s'", t.title);
    CHECK(!strcmp(t.tags.album, "Alac Album") && !strcmp(t.tags.album_artist, "Alac Band") && !strcmp(t.tags.year, "2026") &&
          !strcmp(t.tags.genre, "Ambient"), "'%s' '%s' '%s' '%s'", t.tags.album, t.tags.album_artist, t.tags.year, t.tags.genre);
    CHECK(t.tags.track_no == 3 && t.tags.track_total == 9 && t.tags.disc_no == 1 && t.tags.disc_total == 2, "numbers");
    CHECK(t.tags.art && t.tags.art_len > 50 && !memcmp(t.tags.art, "\x89PNG", 4), "a cover of %zu bytes", t.tags.art_len);
    CHECK(t.lyrics && !strcmp(t.lyrics, "[00:00.00]Alac words"), "lyrics '%s'", t.lyrics ? t.lyrics : "");

    long n = 0;
    int ok = 1;
    for (int f = 0; f < t.total_frames; f++) {
        int got = track_read_block(&t, &g_dec, f, blk);
        ok &= same16(blk, got, n);
        n += got;
    }
    CHECK(ok && n == 9500, "from the start to the end: %ld samples", n);
    CHECK(track_share(&t, &s), "share it");
    uint32_t seed = 1;
    for (int k = 0; k < 60; k++) {   /* both, in turn, in any order */
        seed = seed * 1664525u + 1013904223u;
        int f = (int)((seed >> 8) % (uint32_t)t.total_frames), g = (int)((seed >> 20) % (uint32_t)t.total_frames);
        int a = track_read_block(&t, &g_dec, f, blk), b = track_read_block(&s, &g_dec, g, blk2);
        ok &= a > 0 && b > 0 && same16(blk, a, (long)f * 1152) && same16(blk2, b, (long)g * 1152);
    }
    CHECK(ok, "blocks in any order");
    track_free(&t);   /* the other one still has the file */
    CHECK(track_set_range(&s, 5001, 3000) && s.total_samples == 3000, "a CUE sheet's stretch of it");
    for (int f = 0, at = 5001; f < s.total_frames; f++) {
        int got = track_read_block(&s, &g_dec, f, blk);
        ok &= got > 0 && same16(blk, got, at);
        at += got;
    }
    CHECK(ok, "the stretch's samples");
    track_free(&s);

    TagInfo info;
    CHECK(probe_file("tests/data/alac_16.m4a", &info) && info.secs == 0 && !strcmp(info.title, "Alac Title") &&
          !strcmp(info.artist, "Alac Artist") && !strcmp(info.album_artist, "Alac Band") && info.track_no == 3 && info.disc_no == 1,
          "probe: '%s' by '%s', %d s", info.title, info.artist, info.secs);
}

/* Six channels come out as two, in the proportions the other formats have */
static void surround(void) {
    static int32_t blk[1152 * 2];
    Track t;
    memset(&t, 0, sizeof(t));
    CHECK(load_track("tests/data/alac_51.m4a", &t) && t.channels == 2 && t.file_channels == 6, "5.1 loads as stereo");
    if (!t.buf) return;
    track_read_block(&t, &g_dec, 0, blk);
    double worst = 0.0;
    for (int i = 0; i < 1152; i++)
        for (int c = 0; c < 2; c++) {
            double sum = want16(c, i) + 0.70710678 * want16(2, i) + 0.70710678 * want16(4 + c, i);
            double d = fabs(sum / (1 + 2 * 0.70710678) - blk[i * 2 + c]);
            if (d > worst) worst = d;
        }
    CHECK(worst <= 1.0, "off by up to %.1f", worst);
    track_free(&t);
}

/* A file like the 16-bit one, laid out anew by the spec's rules */
static int load_spec(M4aSpec *s, Track *t, Buf *packets, uint32_t *sizes) {
    size_t size;
    uint8_t *file = read_whole("tests/data/alac_16.m4a", &size);
    Mp4 *m = mp4_open(file, size);
    CHECK(m && m->n == 3, "the file has three packets");
    if (!m) exit(1);
    packets->len = 0;
    for (int i = 0; i < m->n; i++) {
        sizes[i] = m->packets[i].len;
        buf_put(packets, file + m->packets[i].offset, sizes[i]);
    }
    s->rate = 44100;
    s->channels = 2;
    s->bits = 16;
    s->frame = 4096;
    s->n = m->n;
    s->data = packets->p;
    s->sizes = sizes;
    s->last = 9500 - 2 * 4096;
    mp4_close(m);
    free(file);
    Buf b = m4a_build(s);
    return track_from_memory("made.m4a", b.p, b.len, t);
}

static void parts_and_damage(void) {
    static int32_t blk[1152 * 2];
    Buf packets = { NULL, 0, 0 };
    uint32_t sizes[3];
    M4aSpec s;
    Track t;
    memset(&t, 0, sizeof(t));
    memset(&s, 0, sizeof(s));
    s.edit = 1;
    s.edit_start = 2112;
    s.edit_len = 100;   /* ms: 4410 samples */
    CHECK(load_spec(&s, &t, &packets, sizes) && t.total_samples == 4410, "a part of the file: %ld samples", t.total_samples);
    int ok = 1;
    long at = 0;
    for (int f = 0; f < t.total_frames; f++) {
        int got = track_read_block(&t, &g_dec, f, blk);
        ok &= same16(blk, got, 2112 + at);
        at += got;
    }
    CHECK(ok && at == 4410, "from sample 2112 on");
    CHECK(!strcmp(t.title, "made"), "without tags it is called as the file: '%s'", t.title);
    track_free(&t);

    memset(&s, 0, sizeof(s));
    CHECK(load_spec(&s, &t, &packets, sizes), "the whole of it");
    memset(t.buf + t.mp4->packets[1].offset, 0xFF, 60);
    ok = 1;
    at = 0;
    for (int f = 0; f < t.total_frames; f++) {
        int got = track_read_block(&t, &g_dec, f, blk);
        for (int i = 0; i < got; i++, at++)
            for (int c = 0; c < 2; c++) ok &= blk[i * 2 + c] == (at / 4096 == 1 ? 0 : want16(c, at));
    }
    CHECK(ok && at == 9500, "a damaged packet is silence, and the next one is in its place");
    track_free(&t);
    free(packets.p);
}

/* An MP4 with a codec that is not read must not end up with the MP3 reader, even when
 * what is in it looks like MP3 frames */
static void other_codecs(void) {
    size_t size, mp3_size;
    uint8_t *file = read_whole("tests/data/alac_16.m4a", &size), *mp3 = read_whole("tests/data/tones_44.mp3", &mp3_size);
    Track t;
    memset(&t, 0, sizeof(t));
    for (size_t i = 0; i + 4 <= size; i++) if (!memcmp(file + i, "alac", 4)) file[i] = 'x';
    memcpy(file + size, mp3, mp3_size);
    free(mp3);
    CHECK(!track_from_memory("other.m4a", file, size + mp3_size, &t), "another codec does not load");
}

/* What went into the AAC test files, but for a train of clicks from 0.4 to 0.7 s */
static double aac_source(int c, double t) {
    return 0.2 * sin(2 * M_PI * (300 + 110 * c) * t) + 0.08 * sin(2 * M_PI * (1700 + 230 * c) * t);
}

/* AAC: the sound is where it was, and as long, and the same wherever reading starts */
static void aac_files(void) {
    static const struct { const char *name, *kind; int rate, channels, in_file; long n; } FILES[4] = {
        { "aac_stereo", "AAC LC", 44100, 2, 2, 44100 },
        { "aac_mono", "AAC LC", 22050, 1, 1, 22050 },
        { "aac_51", "AAC LC", 48000, 2, 6, 24000 },
        { "aac_he", "HE-AAC (CORE)", 22050, 2, 2, 23552 },   /* faac does not say what to leave out */
    };
    static int32_t blk[1152 * 2], blk2[1152 * 2];
    for (int k = 0; k < 4; k++) {
        char path[64];
        Track t, s;
        memset(&t, 0, sizeof(t));
        memset(&s, 0, sizeof(s));
        snprintf(path, sizeof(path), "tests/data/%s.m4a", FILES[k].name);
        CHECK(load_track(path, &t), "%s loads", path);
        if (!t.buf) continue;
        CHECK(t.format == FMT_M4A && !strcmp(t.kind, FILES[k].kind) && t.bits == 24 && t.sample_rate == FILES[k].rate &&
              t.channels == FILES[k].channels && t.file_channels == FILES[k].in_file && t.total_samples == FILES[k].n,
              "%s: '%s', %d Hz, %d of %d channels, %ld samples", path, t.kind, t.sample_rate, t.channels, t.file_channels, t.total_samples);
        int nch = t.channels;
        size_t one = sizeof(int32_t) * (size_t)nch;   /* a sample of all channels */
        int32_t *all = (int32_t *)calloc((size_t)t.total_samples + 1152, one);
        long at = 0;
        for (int f = 0; f < t.total_frames; f++) {
            int got = track_read_block(&t, &g_dec, f, blk);
            memcpy(all + at * nch, blk, one * (size_t)got);
            at += got;
        }
        CHECK(at == t.total_samples, "%s: %ld samples read", path, at);
        double sound = 0.0, wrong = 0.0;
        for (long i = 2000; i < (long)(0.38 * t.sample_rate) && k < 3; i++)
            for (int c = 0; c < nch; c++) {
                double sec = (double)i / t.sample_rate, want = aac_source(c, sec);
                if (k == 2) want = (want + 0.70710678 * aac_source(2, sec) + 0.70710678 * aac_source(4 + c, sec)) / (1 + 2 * 0.70710678);
                double off = want - all[i * nch + c] / 8388608.0;
                sound += want * want;
                wrong += off * off;
            }
        if (k < 3) CHECK(10 * log10(sound / wrong) > 25.0, "%s: %.1f dB from what went in", path, 10 * log10(sound / wrong));
        CHECK(track_share(&t, &s), "share it");
        uint32_t seed = 7;
        int ok = 1;
        for (int i = 0; i < 80; i++) {
            seed = seed * 1664525u + 1013904223u;
            int f = (int)((seed >> 8) % (uint32_t)t.total_frames), g = (int)((seed >> 20) % (uint32_t)t.total_frames);
            int a = track_read_block(&t, &g_dec, f, blk), b = track_read_block(&s, &g_dec, g, blk2);
            ok &= a > 0 && b > 0 && !memcmp(blk, all + (long)f * 1152 * nch, one * (size_t)a) &&
                  !memcmp(blk2, all + (long)g * 1152 * nch, one * (size_t)b);
        }
        CHECK(ok, "%s: blocks in any order, from two at once", path);
        track_free(&s);

        /* a packet that cannot be read is silence, and all after the next one is as before */
        int bad = 5;
        long from = (long)(t.mp4->packets[bad].first - t.mp4->start), next = from + 2 * AAC_FRAME;
        uint8_t *mine = (uint8_t *)malloc(t.size + 16);
        memcpy(mine, t.buf, t.size);
        memset(mine + t.mp4->packets[bad].offset, 0x40, t.mp4->packets[bad].len);
        Track d;
        memset(&d, 0, sizeof(d));
        CHECK(track_from_memory("damaged.m4a", mine, t.size, &d), "it loads with a damaged packet");
        ok = 1;
        at = 0;
        for (int f = 0; f < d.total_frames; f++) {
            int got = track_read_block(&d, &g_dec, f, blk);
            for (int i = 0; i < got; i++, at++)
                for (int c = 0; c < nch; c++) {
                    if (at < from || at >= next) ok &= blk[i * nch + c] == all[at * nch + c];
                    else if (at < from + AAC_FRAME) ok &= blk[i * nch + c] == 0;
                }
        }
        CHECK(ok && at == t.total_samples, "%s: damage stays where it is", path);
        track_free(&d);
        track_free(&t);
        free(all);
    }

    TagInfo info;
    CHECK(probe_file("tests/data/aac_stereo.m4a", &info) && info.secs == 1 && !strcmp(info.title, "Aac Title") &&
          !strcmp(info.artist, "Aac Artist") && info.track_no == 4, "probe: '%s' by '%s', %d s", info.title, info.artist, info.secs);
}

static void conversions(void) {
    static int32_t blk[1152 * 2];
    static const char *const OUT[3] = { "from_alac.wav", "from_alac.flac", "from_alac.aiff" };
    for (int k = 0; k < 3; k++) {
        const char *path = test_tmp(OUT[k]);
        char err[128] = "";
        Track t;
        memset(&t, 0, sizeof(t));
        CHECK(convert_file("tests/data/alac_24.m4a", path, format_from_path(path), 0, -1, err, sizeof(err)), "%s: %s", OUT[k], err);
        CHECK(load_track(path, &t) && t.bits == 24 && t.sample_rate == 96000 && t.total_samples == 9500, "%s: %d bits, %d Hz, %ld samples",
              OUT[k], t.bits, t.sample_rate, t.total_samples);
        int ok = 1;
        long at = 0;
        for (int f = 0; f < t.total_frames; f++) {
            int got = track_read_block(&t, &g_dec, f, blk);
            for (int i = 0; i < got; i++, at++)
                for (int c = 0; c < 2; c++) ok &= blk[i * 2 + c] == signal_at(c, at);
        }
        CHECK(ok && at == 9500, "%s has every bit of the 24", OUT[k]);
        track_free(&t);
    }
    CHECK(format_from_path("a/b.M4A") == FMT_M4A && format_from_path("book.m4b") == FMT_M4A && format_from_path("film.mp4") < 0,
          "which names are music");
    CHECK(format_from_name("m4a") < 0, "M4A cannot be written");
}

int main(void) {
    init_dsp_tables();
    tags_and_seeks();
    surround();
    parts_and_damage();
    other_codecs();
    aac_files();
    conversions();
    return test_done("m4a");
}
