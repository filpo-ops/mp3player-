/* M4A files as tracks: tags, every sample in its place wherever reading starts, the part
 * the file says is to be heard, damaged packets, sharing, probing, and conversion */
#include "test.h"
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
    conversions();
    return test_done("m4a");
}
