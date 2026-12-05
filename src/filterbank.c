/* Hybrid analysis filterbank: the encoder's stages 4 - 5 run forward, also used for the spectrum of PCM tracks */
#include "filterbank.h"
#include "mp3dec.h"

/* One granule of one channel: 576 samples (stride apart, range -1..1) -> xr[576] */
void analysis_granule(Analysis *a, const float *pcm, int stride, float xr[576]) {
    float sb[18][32];
    for (int s = 0; s < 18; s++) {
        memmove(a->fifo + 32, a->fifo, sizeof(float) * 480);
        for (int i = 0; i < 32; i++) a->fifo[31 - i] = pcm[(s * 32 + i) * stride];
        float y[64];
        for (int i = 0; i < 64; i++) {
            float sum = 0.0f;
            for (int j = 0; j < 512; j += 64) sum += g_ana_win[i + j] * a->fifo[i + j];
            y[i] = sum;
        }
        for (int k = 0; k < 32; k++) {
            float sum = 0.0f;
            for (int i = 0; i < 64; i++) sum += g_ana_cos[k][i] * y[i];
            sb[s][k] = sum;
        }
    }
    for (int k = 0; k < 32; k++) {
        /* The decoder negates odd samples of odd subbands after its IMDCT; undo that first */
        float z[36];
        for (int n = 0; n < 18; n++) {
            z[n] = a->prev[k][n];
            z[n + 18] = ((k & 1) && (n & 1)) ? -sb[n][k] : sb[n][k];
            a->prev[k][n] = z[n + 18];
        }
        for (int m = 0; m < 18; m++) {
            float sum = 0.0f;
            for (int n = 0; n < 36; n++) sum += g_mdct_cos[m][n] * z[n];
            xr[k * 18 + m] = sum;
        }
    }
}

