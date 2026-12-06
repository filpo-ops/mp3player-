/* MPEG-1 Layer III encoder: the decoder's stages run backwards, Huffman coded with the ISO tables, with a bit reservoir */
#ifndef MP3ENC_H
#define MP3ENC_H

#include "common.h"
#include "bitwriter.h"
#include "filterbank.h"
#include "mp3dec.h"

/* ---- MP3: the decoder's stages run backwards ----
 * PCM goes through the analysis filterbank and MDCT, the 576 lines of every
 * granule are quantized with one global gain per frame (no psychoacoustic model
 * and no scalefactors, so the noise is spread evenly), and the result is Huffman
 * coded with the ISO tables the decoder reads. Long blocks only, a lowpass that
 * follows the bitrate, mid/side stereo when the channels are alike, and a bit
 * reservoir that lets busy frames borrow the bytes quiet frames leave over.
 * The file starts with an Info frame in LAME's layout: the frame count, a seek
 * table, and the encoder's delay and padding, for gapless playback. */

typedef struct {
    uint8_t head[4], side[32];
    int side_len, slot;          /* slot: main data bytes this frame carries */
} Mp3OutFrame;

typedef struct {
    int channels, sample_rate, kbps, sr_index, br_index, res_max;
    Analysis ana[2];
    float lowpass[576];
    float in[2][1152];
    int in_len, frac;
    long samples;                /* taken in, per channel: the Info tag's padding depends on it */
    int lowpass_hz;
    float target;                /* steady-quality gain the rate control steers */
    int ix[4][576];
    GranuleInfo gi[4];
    BitWriter bw;
    Mp3OutFrame *frames;
    int n_frames, cap_frames;
    uint8_t *md;                 /* main data stream, cut into the frames' slots on output */
    size_t md_cap;
    long slots_end, data_end;
} Mp3Enc;

int mp3enc_init(Mp3Enc *e, int channels, int sample_rate, int kbps);
void mp3enc_push(Mp3Enc *e, const float *pcm, int n);
void mp3enc_finish(Mp3Enc *e, FILE *f, const char *artist, const char *song);

#endif
