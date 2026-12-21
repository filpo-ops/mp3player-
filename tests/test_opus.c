/* Ogg Opus tests: CELT stereo, SILK mono WB, and Hybrid stereo files of the
 * tones-and-clicks signal. Checks exact pre-skip/end-trimmed length, SNR vs
 * source, random-access seeking with pre-roll, OpusTags + cover + R128 gain,
 * lightweight opus_probe(), track_share(), and conversion to WAV/FLAC. */
#include "test.h"
#include "convert.h"
#include "mp3dec.h"
#include "opus.h"
#include "track.h"
#include "vorbis.h"

static double source(int c, double t) {
    double click = (fmod(t, 0.1) < 0.002) ? 0.4 : 0.0;
    return 0.4 * sin(2 * M_PI * (c ? 1000.0 : 440.0) * t) + click;
}

static void check_file(const char *file, int channels, double min_snr, double min_seek_snr) {
    char path[256];
    snprintf(path, sizeof(path), "tests/data/%s", file);
    Track t;
    memset(&t, 0, sizeof(t));
    if (!load_track(path, &t)) { CHECK(0, "%s does not load", file); return; }
    long want = (long)(0.6 * 48000);
    CHECK(t.format == FMT_OPUS && !strcmp(t.kind, "OPUS"), "%s: format %d, '%s'", file, t.format, t.kind);
    CHECK(t.sample_rate == 48000 && t.channels == channels, "%s: %d Hz %d ch", file, t.sample_rate, t.channels);
    CHECK(t.total_samples == want, "%s: %ld samples, not %ld", file, t.total_samples, want);

    Mp3Decoder *dec = (Mp3Decoder *)calloc(1, sizeof(Mp3Decoder));
    int32_t *all = (int32_t *)calloc((size_t)t.total_frames * 1152 * (size_t)channels, sizeof(int32_t));
    double sig[2] = { 0, 0 }, err[2] = { 0, 0 };
    long n = 0;
    for (int f = 0; f < t.total_frames; f++) {
        int got = track_read_block(&t, dec, f, all + (size_t)f * 1152 * (size_t)channels);
        for (int i = 0; i < got; i++, n++) {
            for (int c = 0; c < channels; c++) {
                double s = (channels == 2)
                    ? source(c, (double)n / 48000.0)
                    : 0.5 * (source(0, (double)n / 48000.0) + source(1, (double)n / 48000.0));
                double d = all[(size_t)n * (size_t)channels + (size_t)c] / 8388608.0 - s;
                sig[c] += s * s;
                err[c] += d * d;
            }
        }
    }
    CHECK(n == want, "%s: read %ld samples", file, n);
    for (int c = 0; c < channels; c++) {
        double snr = 10.0 * log10(sig[c] / (err[c] + 1e-12));
        CHECK(snr > min_snr, "%s ch %d: %.1f dB from source, wanted %.0f", file, c, snr, min_snr);
    }

    /* Random-access seeking with 80ms pre-roll stays tightly aligned with sequential decode */
    static int32_t blk[1152 * 2];
    uint32_t seed = 1;
    double s_sig = 0.0, s_err = 0.0;
    int all_ok = 1;
    for (int k = 0; k < 40; k++) {
        seed = seed * 1664525u + 1013904223u;
        int f = (int)((seed >> 8) % (uint32_t)t.total_frames);
        int got = track_read_block(&t, dec, f, blk);
        if (got <= 0) { all_ok = 0; break; }
        const int32_t *ref = all + (size_t)f * 1152 * (size_t)channels;
        for (int i = 0; i < got * channels; i++) {
            double r = ref[i] / 8388608.0;
            double d = blk[i] / 8388608.0 - r;
            s_sig += r * r;
            s_err += d * d;
        }
    }
    double seek_snr = 10.0 * log10((s_sig + 1e-12) / (s_err + 1e-12));
    CHECK(all_ok && seek_snr > min_seek_snr, "%s: seek SNR %.1f dB (wanted > %.0f dB)", file, seek_snr, min_seek_snr);

    free(all);
    free(dec);
    track_free(&t);
}

int main(void) {
    init_dsp_tables();

    check_file("tones_opus.opus",        2, 24.0, 45.0);
    check_file("tones_opus_silk.opus",   1,  6.5, 40.0);
    check_file("tones_opus_hybrid.opus", 2,  8.0, 40.0);

    /* Tags, embedded cover (METADATA_BLOCK_PICTURE), and R128_TRACK_GAIN */
    Track t;
    memset(&t, 0, sizeof(t));
    CHECK(load_track("tests/data/tones_opus.opus", &t), "tones_opus.opus loads");
    CHECK(!strcmp(t.title, "Opus Artist - Opus Title"), "title '%s'", t.title);
    CHECK(!strcmp(t.tags.album, "Opus Album"), "album '%s'", t.tags.album);
    CHECK(!strcmp(t.tags.year, "2026"), "year '%s'", t.tags.year);
    CHECK(t.has_replay_gain && fabsf(t.replay_gain - 3.0f) < 0.02f,
          "R128_TRACK_GAIN=-512 -> RG +3.0 dB (got %.3f, has=%d)", t.replay_gain, t.has_replay_gain);
    CHECK(t.tags.art && t.tags.art_len > 100 && !memcmp(t.tags.art, "\x89PNG", 4) && t.tags.art_front,
          "embedded PNG cover: %zu bytes", t.tags.art_len);

    /* Lightweight opus_probe() matches full decode */
    int prate = 0;
    long ptotal = 0;
    uint8_t *pcomm = NULL;
    size_t pcomm_len = 0;
    CHECK(opus_probe(t.buf, t.size, &prate, &ptotal, &pcomm, &pcomm_len), "opus_probe tones_opus.opus");
    CHECK(prate == 48000 && ptotal == t.total_samples && pcomm && pcomm_len > 0,
          "opus_probe: %d Hz, %ld samples, %zu B comments", prate, ptotal, pcomm_len);
    free(pcomm);

    /* vorbis_probe must reject Opus, and opus_probe must reject Vorbis */
    CHECK(!vorbis_probe(t.buf, t.size, &prate, &ptotal, &pcomm, &pcomm_len), "vorbis_probe rejects Opus");
    Track tv;
    memset(&tv, 0, sizeof(tv));
    CHECK(load_track("tests/data/tones_vorbis.ogg", &tv), "tones_vorbis.ogg loads");
    CHECK(!opus_probe(tv.buf, tv.size, &prate, &ptotal, &pcomm, &pcomm_len), "opus_probe rejects Vorbis");
    track_free(&tv);

    /* track_share() works independently on Opus */
    Track ts;
    memset(&ts, 0, sizeof(ts));
    CHECK(track_share(&t, &ts), "track_share on Opus");
    Mp3Decoder *dec = (Mp3Decoder *)calloc(1, sizeof(Mp3Decoder));
    int32_t b1[1152 * 2], b2[1152 * 2];
    int g1 = track_read_block(&t, dec, 5, b1);
    int g2 = track_read_block(&ts, dec, 5, b2);
    CHECK(g1 == 1152 && g2 == 1152 && !memcmp(b1, b2, sizeof(b1)), "shared Opus track reads identically");
    free(dec);
    track_free(&ts);
    track_free(&t);

    /* Convert Opus -> WAV and Opus -> FLAC */
    char wav[128], flac[128], err[128];
    snprintf(wav, sizeof(wav), "/tmp/test_opus_%d.wav", (int)getpid());
    snprintf(flac, sizeof(flac), "/tmp/test_opus_%d.flac", (int)getpid());
    CHECK(convert_file("tests/data/tones_opus.opus", wav, FMT_WAV, 0, -1, err, sizeof(err)), "Opus->WAV: %s", err);
    CHECK(convert_file("tests/data/tones_opus.opus", flac, FMT_FLAC, 0, -1, err, sizeof(err)), "Opus->FLAC: %s", err);
    Track tw;
    memset(&tw, 0, sizeof(tw));
    CHECK(load_track(wav, &tw) && tw.sample_rate == 48000 && tw.channels == 2 && tw.total_samples == 28800,
          "converted WAV: %d Hz %d ch %ld samples", tw.sample_rate, tw.channels, tw.total_samples);
    track_free(&tw);
    unlink(wav);
    unlink(flac);

    /* Reject malformed/empty Ogg buffers */
    uint8_t *junk = (uint8_t *)calloc(4096 + 16, 1);
    memcpy(junk, "OggS", 4);
    CHECK(!opus_probe(junk, 4096, &prate, &ptotal, &pcomm, &pcomm_len), "opus_probe rejects empty Ogg page");
    CHECK(!track_from_memory("junk.opus", junk, 4096, &t), "empty Ogg page is not an Opus track");

    return test_done("opus");
}
