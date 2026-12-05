/* Sound output: OSS /dev/dsp when it exists, else raw PCM piped to pw-cat, pacat or aplay */
#ifndef AUDIO_OUT_H
#define AUDIO_OUT_H

#include "common.h"

typedef struct {
    int oss_fd;
    FILE *pipe_fp;
    int sample_rate;
    int channels;
    int broken;
} RawAudioOut;

void audio_init(RawAudioOut *ao, int sample_rate, int channels);
int audio_write(RawAudioOut *ao, const int16_t *pcm, int samples, int channels);
void audio_close(RawAudioOut *ao);

#endif
