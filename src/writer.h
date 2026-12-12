/* Writing audio files: one interface over the WAV, AIFF, FLAC and MP3 writers, and the resampler MP3 output needs */
#ifndef WRITER_H
#define WRITER_H

#include "common.h"
#include "flacenc.h"
#include "mp3enc.h"
#include "tags.h"

/* ---- Resampler for MP3 output (MPEG-1 only knows 32 / 44.1 / 48 kHz):
 *      adaptive windowed sinc (32..128 taps scaled with decimation ratio), 256 phases ---- */
#define RS_MAX_TAPS 128
#define RS_PHASES 256

typedef struct {
    int channels, taps;
    double step, pos;            /* input samples per output sample; next output position */
    float kernel[RS_PHASES][RS_MAX_TAPS];
    float hist[2][1152 + RS_MAX_TAPS * 2];
    int len;
} Resampler;

/* ---- One interface over all four writers ---- */
typedef struct {
    int format, channels, sample_rate, bits; /* bits: 16 or 24 for WAV / AIFF / FLAC */
    FILE *f;
    long samples;                /* per channel written so far */
    long data_start;
    int overflow;
    uint32_t dither;
    FlacEnc *flac;
    Mp3Enc *mp3;
    Resampler *rs;
    char artist[256], song[256], album[256];
    int track_no;
    int has_replay_gain, has_replay_peak;
    float replay_gain, replay_peak;
    int has_album_gain, has_album_peak;
    float album_gain, album_peak;
    char *lyrics;
    uint8_t *art;
    size_t art_len;
} Writer;

int writer_open(Writer *w, const char *path, int format, int channels, int rate, int bits, int kbps, const char *artist, const char *song);
int writer_open_meta(Writer *w, const char *path, int format, int channels, int rate, int bits, int kbps, const WriterMeta *meta);
int32_t to16(int32_t v);
void writer_push(Writer *w, const int32_t *pcm, int n);
int writer_close(Writer *w);

#endif
