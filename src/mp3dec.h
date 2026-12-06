/* The Layer III decoder: MPEG-1, MPEG-2 and MPEG-2.5, with the tables and DSP constants it shares with the encoder */
#ifndef MP3DEC_H
#define MP3DEC_H

#include "common.h"

typedef struct {
    const uint16_t *code;
    const uint8_t *len;
    int dim;
} HuffSource;

typedef struct {
    int valid;
    int version;
    int crc_protected;
    int bitrate;
    int sample_rate;
    int sr_index;
    int padding;
    int channel_mode;
    int mode_ext;
    int channels;
    int frame_size;
    int side_info_size;
    int lsf;             /* MPEG-2 or 2.5: one granule of 576 samples per frame */
} Mp3FrameHeader;

typedef struct {
    int part2_3_length;
    int big_values;
    int global_gain;
    int scalefac_compress;
    int window_switching;
    int block_type;
    int mixed_block;
    int table_select[3];
    int subblock_gain[3];
    int region0_count;
    int region1_count;
    int preflag;
    int scalefac_scale;
    int count1table_select;
} GranuleInfo;

typedef struct {
    uint8_t reservoir[2048];
    int res_len;
    float overlap[2][32][18];
    float synth_buf[2][1024];
    int synth_offset[2];
    float subband_energy[32];
    int16_t pcm_out[1152 * 2];   /* the last block, 16-bit: what the visualizers draw */
    int32_t pcm24[1152 * 2];     /* the same at 24 bits: what is played */
    int last_global_gain;
    int last_block_type;
    int last_main_data_begin;
} Mp3Decoder;

extern const int BITRATE_TAB[16];
extern const int SFB_LONG[9][23];
extern const int SFB_SHORT[9][14];
extern const int HUFF_LINBITS[32];
extern const uint16_t HUFF32_CODE[16];
extern const uint8_t HUFF32_LEN[16];
extern const uint16_t HUFF33_CODE[16];
extern const uint8_t HUFF33_LEN[16];
extern const HuffSource HUFF_SRC[34];
extern float g_alias_cs[8];
extern float g_alias_ca[8];
extern float g_ana_win[512];
extern float g_ana_cos[32][64];
extern float g_mdct_cos[18][36];
extern float g_mdct_cos_ss[2][18][36];   /* the start and stop windows' */
extern float g_mdct_cos12[6][12];
extern uint8_t g_crc8[256];
extern uint16_t g_crc16[256];

void init_dsp_tables(void);
int parse_frame_header(const uint8_t *hdr, Mp3FrameHeader *out);
void imdct_granule(Mp3Decoder *dec, int ch, const GranuleInfo *g, const float xr[576], float sb_samples[18][32]);
/* 18 x 32 subband samples of channel ch into pcm_out and pcm24, from sample index at */
void polyphase_synthesis(Mp3Decoder *dec, int ch, int channels, const float sb_samples[18][32], int at);
void subband_meter(Mp3Decoder *dec, const float xr[576]);
/* Decode a frame into dec->pcm_out from granule first_gr on (MPEG-1 has two, MPEG-2 one);
 * 0 when the bit reservoir did not yet hold its data */
int decode_mp3_frame(Mp3Decoder *dec, const uint8_t *frame_bytes, const Mp3FrameHeader *hdr, int first_gr);

#endif
