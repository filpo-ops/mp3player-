/* ALAC, Apple's lossless codec: packets into samples */
#ifndef ALAC_H
#define ALAC_H

#include "common.h"

typedef struct AlacDec {
    int frame;          /* the most samples per channel in a packet */
    int bits, channels, rate;
    /* what the bitstream leaves to the setup: the residual coder's start and limits */
    int rice_mult, rice_start, rice_limit;
    int32_t *residual, *sample[2];
} AlacDec;

/* From an ALACSpecificConfig; NULL when it is none, or one that cannot be played */
AlacDec *alac_open(const uint8_t *config, size_t len);
/* Decode the packet of len bytes at p: up to frame samples per channel into out, 24-bit
 * and interleaved, the channels as in a WAV file (front left, right, centre, bass, ...).
 * Returns how many, or 0 when the packet is damaged. */
int alac_decode(AlacDec *a, const uint8_t *p, size_t len, int32_t *out);
void alac_close(AlacDec *a);

#endif
