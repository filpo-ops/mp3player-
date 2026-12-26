/* Writing audio files: one interface over the WAV, AIFF, FLAC and MP3 writers, and the resampler MP3 output needs */
#ifndef WRITER_H
#define WRITER_H

#include "common.h"
#include "flacenc.h"
#include "mp3enc.h"
#include "resampler.h"
#include "tags.h"

/* ---- One interface over all four writers ---- */
typedef struct {
    int format, channels, sample_rate, bits; /* bits: 16 or 24 for WAV / AIFF / FLAC */
    FILE *f;
    long samples;                /* per channel written so far */
    long data_start;
    uint32_t id3_bytes;          /* WAV / AIFF: the chunk with the ID3 tag, after the sound */
    int overflow;
    uint32_t dither;
    FlacEnc *flac;
    Mp3Enc *mp3;
    Resampler *rs;
    WriterMeta meta;             /* the tags; what it points to is in meta_mem */
    uint8_t *meta_mem;
} Writer;

int writer_open(Writer *w, const char *path, int format, int channels, int rate, int bits, int kbps, const char *artist, const char *song);
int writer_open_meta(Writer *w, const char *path, int format, int channels, int rate, int bits, int kbps, const WriterMeta *meta);
int32_t to16(int32_t v);
void writer_push(Writer *w, const int32_t *pcm, int n);
int writer_close(Writer *w);

#endif
