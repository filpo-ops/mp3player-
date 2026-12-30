/* AAC-LC (ISO/IEC 14496-3): packets into samples */
#ifndef AAC_H
#define AAC_H

#include "common.h"

#define AAC_FRAME 1024   /* samples per channel in a packet */

typedef struct AacDec AacDec;

/* From an AudioSpecificConfig; NULL when it is none, or a kind of AAC other than LC.
 * Of HE-AAC there is the LC part, at half the rate and without the highs: *he is set. */
AacDec *aac_open(const uint8_t *config, size_t len, int *rate, int *channels, int *he);
/* Decode the packet of len bytes at p into out: AAC_FRAME samples, 24-bit, one channel, or
 * two interleaved, into which more are mixed. It takes the packet before it too: that one
 * is decoded first, or aac_reset() called where there is none. Returns 0 when the packet
 * is damaged; then there is nothing in out. */
int aac_decode(AacDec *a, const uint8_t *p, size_t len, int32_t *out);
void aac_reset(AacDec *a);
void aac_close(AacDec *a);

#endif
