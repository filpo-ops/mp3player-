/* MPEG-1 Layer III encoder: the decoder's stages run backwards, Huffman coded with the ISO tables, with a bit reservoir */
#ifndef MP3ENC_H
#define MP3ENC_H

#include "common.h"
#include "bitwriter.h"
#include "filterbank.h"
#include "mp3dec.h"
#include "tags.h"

/* ---- MP3: the decoder's stages run backwards ----
 * PCM goes through the analysis filterbank and MDCT. A psychoacoustic model
 * says how much noise each scalefactor band of a granule can hide: the band
 * energies spread along the Bark scale, less for tonal bands than for noisy
 * ones, never below the threshold of hearing. Every band is then quantized as
 * coarsely as its share of noise allows, the scalefactors carrying the
 * differences between bands, and the rate control finds the one noise-to-mask
 * level for the whole frame that fits its bits. The result is Huffman coded with
 * the ISO tables the decoder reads. A sharp attack switches to three short
 * windows (through a start block, and back through a stop block), so its noise
 * stays within a few milliseconds instead of spreading ahead of it as a pre-echo.
 * A lowpass that follows the bitrate, mid/side stereo when the channels are
 * alike, and a bit reservoir that lets busy frames borrow the bytes quiet frames
 * leave over.
 * The file starts with an Info frame in LAME's layout: the frame count, a seek
 * table, and the encoder's delay and padding, for gapless playback. */

typedef struct {
    uint8_t head[4], side[32];
    int side_len, slot;          /* slot: main data bytes this frame carries */
} Mp3OutFrame;

/* Pass MP3_VBR(q) (q = 0 best .. 9 smallest) as kbps for variable bitrate encoding */
#define MP3_VBR(q) (-(1 + (q)))
#define MP3_IS_VBR(kbps) ((kbps) < 0 && (kbps) >= -10)

typedef struct {
    int channels, sample_rate, kbps, sr_index, br_index, res_max;
    int vbr_q, vbr_qi;           /* VBR quality 0..9 (-1 for CBR), and its half-dB NMT target */
    Analysis ana[2];
    float lowpass[576];
    float in[2][1152 + 576];     /* a frame, and the next granule to look for attacks in */
    int in_len, frac;
    long samples;                /* taken in, per channel: the Info tag's padding depends on it */
    int lowpass_hz;
    float target;                /* the steady noise-to-mask level (half dB) the rate control steers */
    int ix[4][576];
    GranuleInfo gi[4];
    int sf[4][39];               /* each granule's scalefactors: long by band, short by band * 3 + window */
    int block_type[4];           /* each granule's: 0 long, 1 start, 2 short, 3 stop */
    int prev_type;               /* the last granule's */
    /* attacks: block energies before this frame, and whether the last four held one */
    float att_e[2][8], att_last[2];
    int att_f[4];
    /* the model: per scalefactor band its Bark, the threshold of hearing, how much
     * each band masks each other one, and last granule's thresholds and energies per channel */
    float psy_bark[22], psy_ath[22], psy_spread[22][22], psy_norm[22];
    float psy_prev[2][22], psy_prev_e[2][22];
    float psy_s_bark[13], psy_s_ath[13], psy_s_spread[13][13], psy_s_norm[13];   /* short bands' */
    BitWriter bw;
    Mp3OutFrame *frames;
    int n_frames, cap_frames;
    uint8_t *md;                 /* main data sliding window (or full buffer if non-streaming) */
    size_t md_cap;
    long slots_end, data_end;
    /* Streaming output state: frames older than res_max flush straight to out */
    FILE *out;
    long info_pos, stream_pos, total_bytes;
    int info_size, info_br, flushed_frames;
    uint16_t music_crc;
    long *frame_offs;
    int offs_n, offs_cap;
} Mp3Enc;

int mp3enc_init(Mp3Enc *e, int channels, int sample_rate, int kbps);
void mp3enc_begin(Mp3Enc *e, FILE *f, const WriterMeta *meta);
void mp3enc_push(Mp3Enc *e, const float *pcm, int n);
void mp3enc_finish(Mp3Enc *e, FILE *f, const char *artist, const char *song);
void mp3enc_finish_meta(Mp3Enc *e, FILE *f, const WriterMeta *meta);

#endif
