/* FLAC encoder: LPC or fixed predictors, partitioned Rice residuals, stereo decorrelation, and the MD5 FLAC keeps of the audio */
#ifndef FLACENC_H
#define FLACENC_H

#include "common.h"
#include "bitwriter.h"

/* ---- MD5 (RFC 1321), the checksum FLAC keeps of the decoded audio ---- */
typedef struct { uint32_t h[4]; uint64_t len; uint8_t buf[64]; } Md5;

/* ---- FLAC: linear prediction (Levinson-Durbin on the block's autocorrelation)
 *      or fixed polynomial predictors, whichever is smaller, with partitioned Rice
 *      residuals and the cheapest of the four stereo decorrelation modes ---- */
#define FLAC_BLOCK 4096

typedef struct {
    int channels, bits, sample_rate;
    int32_t in[2][FLAC_BLOCK], mid[FLAC_BLOCK], side[FLAC_BLOCK], res[5][FLAC_BLOCK], lres[FLAC_BLOCK];
    double win[FLAC_BLOCK];
    int fill, min_frame, max_frame;
    uint32_t frame_no;
    long total;
    BitWriter bw;
    Md5 md5;
} FlacEnc;

void md5_init(Md5 *m);
void md5_update(Md5 *m, const uint8_t *p, size_t n);
void md5_final(Md5 *m, uint8_t out[16]);
void flac_frame(FlacEnc *e, FILE *f);
void flac_streaminfo(const FlacEnc *e, uint8_t d[34]);

#endif
