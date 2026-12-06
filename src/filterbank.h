/* Hybrid analysis filterbank: the encoder's stages 4 - 5 run forward, also used for the spectrum of PCM tracks */
#ifndef FILTERBANK_H
#define FILTERBANK_H

#include "common.h"

/* Polyphase analysis followed by a windowed MDCT in each subband: the inverse of
 * the decoder's synthesis + IMDCT, so the 576 lines it makes decode back to the
 * input. It also gives WAV / AIFF / FLAC tracks the same spectrum as MP3s. */
typedef struct {
    float fifo[512];     /* filterbank input history, newest sample first */
    float prev[32][18];  /* last granule's subband samples: the MDCT's first half */
} Analysis;

void analysis_granule(Analysis *a, const float *pcm, int stride, float xr[576]);
/* The same in two steps, so the encoder can choose the block type in between:
 * 0 long, 1 start (long into short), 2 three short windows, 3 stop (short into
 * long). Short blocks come out in the order the decoder's IMDCT reads them,
 * subband by subband, line 3 * k + window. */
void analysis_subbands(Analysis *a, const float *pcm, int stride, float sb[18][32]);
void analysis_mdct(Analysis *a, const float sb[18][32], int block_type, float xr[576]);

#endif
