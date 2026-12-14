/* Sound output: OSS /dev/dsp when it exists, else raw PCM piped to pw-cat, pacat or aplay */
#ifndef AUDIO_OUT_H
#define AUDIO_OUT_H

#include "common.h"

typedef struct {
    int oss_fd;
    int pipe_fd;
    pid_t pid;
    int sample_rate;
    int channels;
    int bits;      /* what the sink takes: 32 (24-bit samples in the top bits), or 16 */
    int broken;
    uint32_t dither;
} RawAudioOut;

void audio_init(RawAudioOut *ao, int sample_rate, int channels);
/* samples x channels of 24-bit sound; 0 when there is no working sink, so the
 * caller must keep time itself */
int audio_write(RawAudioOut *ao, const int32_t *pcm, int samples, int channels);
/* Graceful close: lets buffered audio finish draining (up to ~200 ms) */
void audio_close(RawAudioOut *ao);
/* Immediate drop: discards buffered audio right away for snappy pause/seek */
void audio_drop(RawAudioOut *ao);

#endif
