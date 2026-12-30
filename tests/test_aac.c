/* AAC-LC: packets with everything the format has come out as ffmpeg's decoder has them;
 * noise is as loud as it should be; a packet only needs the one before it; damaged ones
 * are refused; and what setups say */
#include "test.h"
#include "aac.h"
#include "aac_frames.h"
#include "aac_expected.h"

static AacDec *open_plain(int rate, int channels) {
    uint8_t asc[2] = { (uint8_t)(2 << 3 | rate >> 1), (uint8_t)(rate << 7 | channels << 3) };
    int hz, ch, he;
    AacDec *a = aac_open(asc, 2, &hz, &ch, &he);
    CHECK(a && hz == AAC_RATES[rate].rate && ch == channels && !he, "rate %d, %d channels", rate, channels);
    if (!a) exit(1);
    return a;
}

static void as_ffmpeg(void) {
    static int32_t out[AAC_FRAME * 2];
    const int32_t *want = AAC_EXPECTED;
    int worst = 0, far = 0, compared = 0;
    for (int r = 0; r < 13; r++) for (int ch = 1; ch <= 2; ch++) {
        AacDec *a = open_plain(r, ch);
        f_seed = (uint32_t)(r * 100 + ch);
        f_last[0] = f_last[1] = 0;
        for (int i = 0; i < 12; i++) {
            BitWriter w = { 0 };
            f_packet(&w, r, ch, F_DIRECTION | F_TNS | F_PULSES | F_SHORT);
            CHECK(aac_decode(a, w.buf, w.len, out) == AAC_FRAME, "rate %d, %d channels, packet %d is decoded", r, ch, i);
            free(w.buf);
            for (int k = i * 17; k < AAC_FRAME; k += 211)
                for (int c = 0; c < ch; c++) {
                    int off = abs(out[k * ch + c] - *want++);
                    if (off > worst) worst = off;
                    far += off > 2;
                    compared++;
                }
        }
        aac_close(a);
    }
    CHECK(compared == (int)(sizeof(AAC_EXPECTED) / sizeof(int32_t)) - 1, "%d values", compared);
    /* the filters of a few packets are so steep that floats round differently in them */
    CHECK(worst <= 200 && far * 50 < compared, "off by up to %d of 2^23, %d of %d by more than 2", worst, far, compared);
}

/* Bands stored as noise add up to the loudness they say */
static void noise_level(void) {
    static int32_t out[AAC_FRAME];
    AacDec *a = open_plain(4, 1);
    double sum = 0.0;
    int bands = AAC_RATES[4].n[0], n = 0;
    for (int i = 0; i < 40; i++) {
        BitWriter w = { 0 };
        bw_put(&w, 6, 3);                /* a byte of filling, or else every packet has the same noise */
        bw_put(&w, 1, 4);
        bw_put(&w, (uint32_t)i, 8);
        bw_put(&w, 0, 3 + 4);            /* a channel */
        bw_put(&w, 200, 8);
        bw_put(&w, 0, 4);                /* a long block with sine windows */
        bw_put(&w, (uint32_t)bands, 6);
        bw_put(&w, 0, 1);
        bw_put(&w, 13, 4);               /* all in one stretch of noise */
        bw_put(&w, 31, 5);
        bw_put(&w, (uint32_t)bands - 31, 5);
        bw_put(&w, 256 + 60 - (200 - 90), 9);   /* 2^(60 / 4) in every band */
        for (int k = 1; k < bands; k++) f_code(&w, 0, 60);
        bw_put(&w, 0, 3);
        bw_put(&w, 7, 3);
        bw_align(&w);
        CHECK(aac_decode(a, w.buf, w.len, out) == AAC_FRAME, "a packet of noise");
        free(w.buf);
        for (int k = 0; k < AAC_FRAME && i > 0; k++, n++) sum += (double)out[k] * out[k];
    }
    double rms = sqrt(sum / n), want = 0.25 * 32768.0 * sqrt(bands / 2.0);
    CHECK(fabs(20.0 * log10(rms / want)) < 0.3, "as loud as %.0f, not %.0f", want, rms);
    aac_close(a);
}

/* A packet decoded after only the one before it is the same as after all of them */
static void one_before(void) {
    enum { N = 30 };
    static int32_t all[N][AAC_FRAME * 2], out[AAC_FRAME * 2];
    static BitWriter w[N];
    for (int rate = 3; rate < 12; rate += 4) {
        AacDec *a = open_plain(rate, 2);
        int ok = 1;
        f_seed = (uint32_t)rate;
        f_last[0] = f_last[1] = 0;
        for (int i = 0; i < N; i++) {
            w[i] = (BitWriter){ 0 };
            f_packet(&w[i], rate, 2, F_NOISE | F_DIRECTION | F_TNS | F_PULSES | F_SHORT);
            ok &= aac_decode(a, w[i].buf, w[i].len, all[i]) == AAC_FRAME;
        }
        for (int k = 0; k < 60; k++) {
            int i = 1 + (k * 7) % (N - 1);
            aac_reset(a);
            aac_decode(a, w[i - 1].buf, w[i - 1].len, out);
            ok &= aac_decode(a, w[i].buf, w[i].len, out) == AAC_FRAME && !memcmp(out, all[i], sizeof(out));
        }
        CHECK(ok, "rate %d: the same from anywhere", rate);
        for (int i = 0; i < N; i++) free(w[i].buf);
        aac_close(a);
    }
}

/* Packets cut short are refused; with a wrong byte they are refused or are some sound */
static void damaged(void) {
    static int32_t out[AAC_FRAME * 2];
    AacDec *a = open_plain(4, 2);
    int taken = 0, odd = 0;
    f_seed = 5;
    f_last[0] = f_last[1] = 0;
    for (int i = 0; i < 12; i++) {
        BitWriter w = { 0 };
        f_packet(&w, 4, 2, F_NOISE | F_DIRECTION | F_TNS | F_PULSES | F_SHORT);
        for (size_t len = 0; len < w.len; len += 1 + len / 16) {
            uint8_t *cut = (uint8_t *)malloc(len + 1);   /* so that a sanitizer sees what is read after it */
            memcpy(cut, w.buf, len);
            taken += aac_decode(a, cut, len, out) != 0;
            free(cut);
        }
        for (size_t at = 0; at < w.len; at += 1 + at / 24) {
            uint8_t was = w.buf[at];
            for (int v = 0; v < 8; v++) {
                w.buf[at] = (uint8_t)(was ^ 1 << v);
                int n = aac_decode(a, w.buf, w.len, out);
                odd += n != 0 && n != AAC_FRAME;
            }
            w.buf[at] = was;
        }
        CHECK(aac_decode(a, w.buf, w.len, out) == AAC_FRAME, "a good one after them is decoded");
        free(w.buf);
    }
    CHECK(taken == 0 && odd == 0, "%d packets cut short were taken, %d of odd lengths", taken, odd);
    aac_close(a);
}

/* Setups: of n bytes, with what they should be */
static void setup(const char *what, const char *bytes, size_t n, int rate, int channels, int he) {
    int hz = 0, ch = 0, is_he = 0;
    AacDec *a = aac_open((const uint8_t *)bytes, n, &hz, &ch, &is_he);
    if (!rate) CHECK(!a, "%s is refused", what);
    else CHECK(a && hz == rate && ch == channels && is_he == he, "%s: %d Hz, %d channels, HE %d", what, hz, ch, is_he);
    aac_close(a);
}

static void setups(void) {
    setup("44.1 kHz stereo", "\x12\x10", 2, 44100, 2, 0);
    setup("48 kHz 5.1", "\x11\xB0", 2, 48000, 6, 0);
    setup("48 kHz 7.1", "\x11\xB8", 2, 48000, 8, 0);
    setup("a rate written out", "\x17\x80\x56\x22\x10", 5, 44100, 2, 0);
    setup("HE-AAC said at the front", "\x2B\x92\x08\x00", 4, 22050, 2, 1);
    setup("HE-AAC said at the end", "\x13\x90\x56\xE5\xA0", 5, 22050, 2, 1);
    setup("not HE-AAC, said at the end", "\x12\x10\x56\xE5\x00", 5, 44100, 2, 0);
    setup("the Main kind", "\x0A\x10", 2, 0, 0, 0);
    setup("the LTP kind", "\x22\x10", 2, 0, 0, 0);
    setup("frames of 960", "\x12\x14", 2, 0, 0, 0);
    setup("a layout that is not there", "\x12\x50", 2, 0, 0, 0);
    setup("one byte", "\x12", 1, 0, 0, 0);
    setup("nothing", "", 0, 0, 0, 0);

    /* four channels, spelled out: a pair in front and one behind */
    BitWriter w = { 0 };
    bw_put(&w, 2, 5); bw_put(&w, 4, 4); bw_put(&w, 0, 4); bw_put(&w, 0, 3);
    size_t from = w.len * 8 + (size_t)w.nacc;
    bw_put(&w, 0, 4); bw_put(&w, 1, 2); bw_put(&w, 4, 4);
    bw_put(&w, 1, 4); bw_put(&w, 0, 4); bw_put(&w, 1, 4); bw_put(&w, 0, 2 + 3 + 4 + 3);
    bw_put(&w, 1, 1); bw_put(&w, 0, 4);
    bw_put(&w, 1, 1); bw_put(&w, 1, 4);
    bw_align(&w);
    bw_put(&w, 2, 8); bw_put(&w, 0x6869, 16);
    CHECK(from == 16, "it starts at a byte");
    setup("two pairs", (const char *)w.buf, w.len, 44100, 4, 0);
    setup("two pairs, cut short", (const char *)w.buf, w.len - 3, 0, 0, 0);
    free(w.buf);
}

int main(void) {
    as_ffmpeg();
    noise_level();
    one_before();
    damaged();
    setups();
    return test_done("aac");
}
