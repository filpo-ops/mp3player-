/* Ogg Opus (RFC 6716 / RFC 7845): full SILK, CELT, and Hybrid decoder with seeking */
#ifndef OPUS_H
#define OPUS_H

#include "common.h"

typedef struct OpusDec OpusDec;

/* Open the first Opus stream in an Ogg file of size bytes in buf (which must
 * outlive the decoder). Always outputs 48000 Hz PCM. The OpusTags payload
 * (without its "OpusTags" prefix) is left in *comments / *comments_len.
 * Returns NULL if buf is not a valid Ogg Opus file. */
OpusDec *opus_open(const uint8_t *buf, size_t size, int *rate, int *channels, long *total_samples,
                   const uint8_t **comments, size_t *comments_len);

/* Lightweight probe: read OpusHead, OpusTags, and the final granule position
 * without indexing all pages. *comments (caller frees) gets the tag body
 * without "OpusTags". Returns 1 on success. */
int opus_probe(const uint8_t *buf, size_t size, int *rate, long *total_samples,
               uint8_t **comments, size_t *comments_len);

/* Decode n samples per channel from sample first on, 24-bit signed, interleaved
 * (mono or stereo front/downmixed pair). Returns the number of samples written. */
int opus_read(OpusDec *o, long first, int n, int32_t *out);

void opus_close(OpusDec *o);

#endif
