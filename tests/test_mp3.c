/* MP3s from another encoder (LAME, in tests/data): MPEG-1 at 44.1 kHz, MPEG-2 at
 * 22.05 kHz and MPEG-2.5 at 12 and 8 kHz, of a signal known here: a 440 Hz tone
 * left and 1 kHz right, with a click every 0.1 s that makes LAME use short blocks.
 * They must come back gapless and close to that signal. */
#include "test.h"
#include "mp3dec.h"
#include "track.h"

/* The signal the files were made from (ffmpeg's aevalsrc, 0.6 s) */
static double source(int c, double t) {
    double click = (fmod(t, 0.1) < 0.002) ? 0.4 : 0.0;
    return 0.4 * sin(2 * M_PI * (c ? 1000.0 : 440.0) * t) + click;
}

static void check_file(const char *file, int rate, int channels, const char *kind, double min_snr) {
    char path[256];
    snprintf(path, sizeof(path), "tests/data/%s", file);
    Track t;
    memset(&t, 0, sizeof(t));
    if (!load_track(path, &t)) { CHECK(0, "%s does not load", file); return; }
    CHECK(t.sample_rate == rate && t.channels == channels, "%s: %d Hz %d ch", file, t.sample_rate, t.channels);
    CHECK(!strcmp(t.kind, kind), "%s: '%s', not '%s'", file, t.kind, kind);
    long want = (long)(0.6 * rate);
    CHECK(t.total_samples == want, "%s: %ld samples, not %ld", file, t.total_samples, want);

    Mp3Decoder *dec = (Mp3Decoder *)calloc(1, sizeof(Mp3Decoder));
    static int32_t blk[1152 * 2];
    double sig[2] = { 0, 0 }, err[2] = { 0, 0 };
    long n = 0;
    int low_bits = 0;
    for (int f = 0; f < t.total_frames; f++) {
        int got = track_read_block(&t, dec, f, blk);
        for (int i = 0; i < got; i++, n++) {
            if (n >= want) continue;
            for (int c = 0; c < channels; c++) {
                low_bits |= (blk[i * channels + c] & 0xFF) != 0;
                /* a mono file was made from the two channels mixed */
                double s = channels == 2 ? source(c, (double)n / rate) : 0.5 * (source(0, (double)n / rate) + source(1, (double)n / rate));
                double d = blk[i * channels + c] / 8388608.0 - s;
                sig[c] += s * s;
                err[c] += d * d;
            }
        }
    }
    CHECK(low_bits, "%s: track_read_block kept 24-bit precision", file);
    for (int c = 0; c < channels; c++) {
        double snr = 10 * log10(sig[c] / (err[c] + 1e-12));
        CHECK(snr > min_snr, "%s ch %d: %.1f dB from the source, wanted %.0f", file, c, snr, min_snr);
    }
    free(dec);
    track_free(&t);
}

int main(void) {
    init_dsp_tables();
    check_file("tones_44.mp3", 44100, 2, "MPEG-1 L3", 25);
    check_file("tones_22.mp3", 22050, 2, "MPEG-2 L3", 18);
    check_file("tones_12.mp3", 12000, 2, "MPEG-2.5 L3", 12);
    check_file("tones_8.mp3", 8000, 1, "MPEG-2.5 L3", 10);

    /* Low-bitrate MPEG-2 8 kbps @ 24 kHz has 24-byte frames (4x smaller than MPEG-1's 96-byte min).
     * Previously mp3_open() allocated file_size / 96 + 1 entries and overflowed the heap. */
    {
        const int nframes = 60, fsize = 24;
        size_t sz = (size_t)nframes * fsize;
        uint8_t *buf = (uint8_t *)calloc(sz + 16, 1);
        for (int i = 0; i < nframes; i++) {
            /* 0xFF 0xF3 0x14 0xC0: MPEG-2, Layer III, no CRC, 8 kbps (idx 1), 24 kHz (idx 1), mono */
            buf[i * fsize + 0] = 0xFF;
            buf[i * fsize + 1] = 0xF3;
            buf[i * fsize + 2] = 0x14;
            buf[i * fsize + 3] = 0xC0;
        }
        Track t;
        memset(&t, 0, sizeof(t));
        CHECK(track_from_memory("mpeg2_8k.mp3", buf, sz, &t), "MPEG-2 8 kbps @ 24 kHz (24B frames) loads");
        CHECK(t.mp3_frames == nframes && t.sample_rate == 24000 && t.channels == 1,
              "MPEG-2 8 kbps indexed all %d frames (%d Hz, %d ch)", t.mp3_frames, t.sample_rate, t.channels);
        track_free(&t);
    }

    return test_done("mp3");
}
