/* The analysis filterbank's MDCT, in every block type, undone by the decoder's IMDCT:
 * the subband samples come back exactly one granule later, whatever the sequence of
 * long, start, short and stop blocks (as long as it is one the format allows) */
#include "test.h"
#include "filterbank.h"
#include "mp3dec.h"

static void sequence(const char *name, const int *types, int n) {
    static Analysis a;
    static Mp3Decoder dec;
    memset(&a, 0, sizeof(a));
    memset(&dec, 0, sizeof(dec));
    static float pcm[576 * 16], sb[16][18][32];
    uint32_t seed = 12345;
    for (int i = 0; i < 576 * n; i++) {
        seed = seed * 1664525u + 1013904223u;
        pcm[i] = (float)((int32_t)seed) / 2147483648.0f * 0.5f;
    }
    double worst = 0.0, level = 0.0;
    for (int g = 0; g < n; g++) {
        float xr[576], out[18][32];
        analysis_subbands(&a, pcm + g * 576, 1, sb[g]);
        analysis_mdct(&a, sb[g], types[g], xr);
        GranuleInfo gi;
        memset(&gi, 0, sizeof(gi));
        gi.window_switching = types[g] != 0;
        gi.block_type = types[g];
        imdct_granule(&dec, 0, &gi, xr, out);
        for (int s = 0; g > 0 && s < 18; s++)
            for (int k = 0; k < 32; k++) {
                double d = fabs(out[s][k] - sb[g - 1][s][k]);
                if (d > worst) worst = d;
                if (fabs(sb[g - 1][s][k]) > level) level = fabs(sb[g - 1][s][k]);
            }
    }
    CHECK(worst < 1e-5 * level, "%s: off by %g of %g", name, worst, level);
}

int main(void) {
    init_dsp_tables();
    static const int LONG[6] = { 0, 0, 0, 0, 0, 0 };
    static const int ONE_SHORT[6] = { 0, 1, 2, 3, 0, 0 };
    static const int SHORTS[8] = { 0, 1, 2, 2, 2, 3, 0, 0 };
    static const int START_STOP[6] = { 0, 1, 3, 0, 1, 2 };
    sequence("long", LONG, 6);
    sequence("one short", ONE_SHORT, 6);
    sequence("three short", SHORTS, 8);
    sequence("start then stop", START_STOP, 6);
    return test_done("filterbank");
}
