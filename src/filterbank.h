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

#endif
