/* Playback speed without a change of pitch: WSOLA, waveform-similarity overlap-add */
#ifndef TEMPO_H
#define TEMPO_H

#include "common.h"

typedef struct Tempo Tempo;

/* The speeds offered, slowest first, and the index of 1x among them */
#define TEMPO_STEPS 9
#define TEMPO_NORMAL 3
extern const double TEMPO_SPEED[TEMPO_STEPS];

Tempo *tempo_new(void);
void tempo_free(Tempo *t);
/* Forget what is buffered: the next sound does not follow on from the last */
void tempo_reset(Tempo *t);
/* n samples per channel of 24-bit sound in, played speed times as fast: returns
 * how many samples per channel came out into out, which has room for out_max */
int tempo_process(Tempo *t, const int32_t *in, int n, int channels, int rate, double speed, int32_t *out, int out_max);

#endif
