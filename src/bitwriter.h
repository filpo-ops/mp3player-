/* MSB-first bit writer into a growing buffer, shared by the FLAC and MP3 encoders */
#ifndef BITWRITER_H
#define BITWRITER_H

#include "common.h"

/* MSB-first bit writer into a growing buffer */
typedef struct {
    uint8_t *buf;
    size_t len, cap;
    uint64_t acc;
    int nacc;
    int oom;
} BitWriter;

void bw_put(BitWriter *w, uint32_t v, int n);
void bw_align(BitWriter *w);

#endif
