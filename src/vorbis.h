/* Ogg Vorbis: the Ogg pages and the Vorbis I decoder (codebooks, floors 0 and 1,
 * residues 0 to 2, channel coupling, the windowed IMDCT), with seeking */
#ifndef VORBIS_H
#define VORBIS_H

#include "common.h"

typedef struct VorbisDec VorbisDec;

/* Open the first Vorbis stream in an Ogg file of size bytes in buf (which must
 * outlive the decoder). The comment header, without its "\3vorbis" prefix, is
 * left in *comments / *comments_len for the caller to read. NULL if it is not one. */
VorbisDec *vorbis_open(const uint8_t *buf, size_t size, int *rate, int *channels, long *total_samples,
                       const uint8_t **comments, size_t *comments_len);

/* Lightweight probe: read the identification and comment headers plus the last
 * granule position without indexing all pages or building codebooks / MDCTs.
 * *comments (caller frees) gets the comment body without "\3vorbis". */
int vorbis_probe(const uint8_t *buf, size_t size, int *rate, long *total_samples,
                 uint8_t **comments, size_t *comments_len);

/* n samples per channel from sample first on, 24-bit, interleaved: the front left
 * and right channels (or the one, for mono). Returns how many there were. */
int vorbis_read(VorbisDec *v, long first, int n, int32_t *out);

void vorbis_close(VorbisDec *v);

#endif
