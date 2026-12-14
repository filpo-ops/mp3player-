/* EBU R128 / ITU-R BS.1770-4 integrated loudness and ReplayGain 2.0 (-18 LUFS) scanner */
#ifndef RG_H
#define RG_H

#include "common.h"

#define RG_REF_LUFS (-18.0)

typedef struct {
    double b0, b1, b2, a1, a2;
    double d1[2], d2[2];
} RgBiquad;

typedef struct {
    int sample_rate;
    int channels;
    int step;               /* 100 ms in samples (75% overlap for 400 ms gating blocks) */
    int sub_fill;           /* samples accumulated in current 100 ms sub-block */
    int sub_idx;            /* ring write index (0..3) */
    int sub_count;          /* total completed 100 ms sub-blocks */
    double sub_sum[4];      /* squared K-weighted energy in each of the last 4 sub-blocks */
    double cur_sum;         /* squared K-weighted energy in the in-progress sub-block */
    double total_energy;    /* fallback total squared energy for clips shorter than 400 ms */
    long total_samples;
    double peak;            /* maximum sample peak (0.0 .. ~1.0+) */
    RgBiquad pre, rlb;      /* ITU-R BS.1770-4 Stage 1 (pre-filter) and Stage 2 (RLB HPF) */
    double *blocks;         /* mean-square energy z_j of each 400 ms gating block */
    size_t n_blocks, cap_blocks;
} RgScanner;

typedef struct {
    int valid;              /* 0 when the audio is completely silent / below -70 LUFS */
    double lufs;            /* integrated loudness in LUFS */
    float gain_db;          /* ReplayGain 2.0 gain (-18.0 - lufs) */
    float peak;             /* sample peak amplitude (1.0 = full scale) */
} RgResult;

void rg_init(RgScanner *s, int sample_rate, int channels);
void rg_free(RgScanner *s);
/* Feed n interleaved 24-bit int32 PCM frames (full scale = 8388608). */
void rg_push_i32(RgScanner *s, const int32_t *pcm, int n);
/* Compute integrated loudness, ReplayGain dB, and sample peak for one scanner. */
RgResult rg_finish(const RgScanner *s);
/* Compute album loudness/gain/peak across an array of finished scanners. */
RgResult rg_album_finish(const RgScanner *const *scanners, int count);
/* Decode and scan a single audio file on disk. Returns 1 on success, 0 on load failure. */
int rg_scan_file(const char *path, RgScanner *out_scanner, RgResult *out_result);

#endif
