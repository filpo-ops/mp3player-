/* Ogg Vorbis files from libvorbis (tests/data) of the signal test_mp3 uses: two
 * tones and clicks. They must come back at their exact length, close to the
 * signal, with their tags and cover, and the same after any seek. */
#include "test.h"
#include "mp3dec.h"
#include "track.h"
#include "vorbis.h"

static double source(int c, double t) {
    double click = (fmod(t, 0.1) < 0.002) ? 0.4 : 0.0;
    return 0.4 * sin(2 * M_PI * (c ? 1000.0 : 440.0) * t) + click;
}

static void check_file(const char *file, int rate, int channels, double min_snr) {
    char path[256];
    snprintf(path, sizeof(path), "tests/data/%s", file);
    Track t;
    memset(&t, 0, sizeof(t));
    if (!load_track(path, &t)) { CHECK(0, "%s does not load", file); return; }
    long want = (long)(0.6 * rate);
    CHECK(t.format == FMT_OGG && !strcmp(t.kind, "OGG VORBIS"), "%s: format %d, '%s'", file, t.format, t.kind);
    CHECK(t.sample_rate == rate && t.channels == channels, "%s: %d Hz %d ch", file, t.sample_rate, t.channels);
    CHECK(t.total_samples == want, "%s: %ld samples, not %ld", file, t.total_samples, want);

    /* All of it in order, against the signal */
    Mp3Decoder *dec = (Mp3Decoder *)calloc(1, sizeof(Mp3Decoder));
    int32_t *all = (int32_t *)calloc((size_t)t.total_frames * 1152 * channels, sizeof(int32_t));
    double sig[2] = { 0, 0 }, err[2] = { 0, 0 };
    long n = 0;
    for (int f = 0; f < t.total_frames; f++) {
        int got = track_read_block(&t, dec, f, all + (size_t)f * 1152 * channels);
        for (int i = 0; i < got; i++, n++)
            for (int c = 0; c < channels; c++) {
                double s = channels == 2 ? source(c, (double)n / rate) : 0.5 * (source(0, (double)n / rate) + source(1, (double)n / rate));
                double d = all[(size_t)n * channels + c] / 8388608.0 - s;
                sig[c] += s * s;
                err[c] += d * d;
            }
    }
    CHECK(n == want, "%s: read %ld samples", file, n);
    for (int c = 0; c < channels; c++) {
        double snr = 10 * log10(sig[c] / (err[c] + 1e-12));
        CHECK(snr > min_snr, "%s ch %d: %.1f dB from the source, wanted %.0f", file, c, snr, min_snr);
    }

    /* Blocks read in a jumbled order are the same as read in order */
    static int32_t blk[1152 * 2];
    uint32_t seed = 1;
    int same = 1;
    for (int k = 0; k < 60; k++) {
        seed = seed * 1664525u + 1013904223u;
        int f = (int)((seed >> 8) % (uint32_t)t.total_frames);
        int got = track_read_block(&t, dec, f, blk);
        if (got <= 0 || memcmp(blk, all + (size_t)f * 1152 * channels, sizeof(int32_t) * (size_t)got * channels)) same = 0;
    }
    CHECK(same, "%s: a block read after a seek differs", file);
    free(all);
    free(dec);
    track_free(&t);
}

int main(void) {
    init_dsp_tables();
    check_file("tones_vorbis.ogg", 44100, 2, 20);
    check_file("tones_vorbis_mono.ogg", 22050, 1, 12);

    /* The tags, and the cover in a METADATA_BLOCK_PICTURE comment */
    Track t;
    memset(&t, 0, sizeof(t));
    CHECK(load_track("tests/data/tones_vorbis.ogg", &t), "tones_vorbis.ogg does not load");
    CHECK(!strcmp(t.title, "Ogg Artist - Ogg Title"), "title '%s'", t.title);
    CHECK(t.tags.art && t.tags.art_len == 296 && !memcmp(t.tags.art, "\x89PNG", 4) && t.tags.art_front,
          "cover: %zu bytes", t.tags.art_len);

    /* Lightweight vorbis_probe() matches full decode on rate, total samples, and comments */
    int prate = 0;
    long ptotal = 0;
    uint8_t *pcomm = NULL;
    size_t pcomm_len = 0;
    CHECK(vorbis_probe(t.buf, t.size, &prate, &ptotal, &pcomm, &pcomm_len), "vorbis_probe tones_vorbis.ogg");
    CHECK(prate == t.sample_rate && ptotal == t.total_samples && pcomm && pcomm_len > 0,
          "vorbis_probe: %d Hz, %ld samples, %zu B comments", prate, ptotal, pcomm_len);
    free(pcomm);
    track_free(&t);

    /* Not Ogg, or Ogg without Vorbis in it */
    uint8_t *junk = (uint8_t *)calloc(4096 + 16, 1);
    memcpy(junk, "OggS", 4);
    CHECK(!vorbis_probe(junk, 4096, &prate, &ptotal, &pcomm, &pcomm_len), "vorbis_probe rejects empty Ogg page");
    CHECK(!track_from_memory("junk.ogg", junk, 4096, &t), "an empty Ogg page is not a track");
    return test_done("vorbis");
}
