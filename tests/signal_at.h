/* Whole-number signals that the test files were made from, which so can be made again to
 * the last bit: 24-bit samples of tones, silence, a channel alone, noise, and full-scale
 * steps. (WAV files of them went through ffmpeg -c:a alac.) */
#ifndef SIGNAL_AT_H
#define SIGNAL_AT_H

#include "common.h"

static inline int32_t tri(long i, int period, int amp) {
    int at = (int)(i % period) * 4, p = period;
    int v = (at < p) ? at : (at < 3 * p) ? 2 * p - at : at - 4 * p;
    return (int32_t)((int64_t)v * amp / p);
}
static inline int32_t signal_at(int c, long i) {
    uint32_t h = (uint32_t)i * 2654435761u + (uint32_t)c * 40503u;
    h ^= h >> 15; h *= 2246822519u; h ^= h >> 13;
    int32_t noise = (int32_t)h >> 18;   /* 14 bits */
    int32_t tones = tri(i, 100 + 7 * c, 3000000) + tri(i, 31, 900000 + 100000 * c) + noise;
    long part = i / 1500 % 6;
    if (part == 1) return 0;
    if (part == 2) return c ? 0 : tones;
    if (part == 3) return (int32_t)h >> 10;          /* 22 bits of noise */
    if (part == 4) return (i / 50 & 1) ? 8388607 : -8388608;
    return tones;
}

#endif
