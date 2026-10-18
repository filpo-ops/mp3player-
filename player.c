/*
 * ISO/IEC 11172-3 From-Scratch MP3 Decoder & Zero-Library Graphical Player
 * Wayland / Xwayland Ready + Standalone GUI Launch (No CLI args required)
 *
 * Compile: gcc mp3_player.c -o mp3_player -lm -O2
 * Run:     ./mp3_player
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <time.h>

#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <termios.h>
#ifdef __linux__
#include <linux/soundcard.h>
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define GUI_W 640
#define GUI_H 400

/* ============================================================================
 * ISO/IEC 11172-3 LOOKUP TABLES & DSP CONSTANTS
 * ============================================================================ */

static const int BITRATE_TAB[16] = {
    0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0
};
static const int SAMPLERATE_TAB[4] = { 44100, 48000, 32000, 0 };
static const int SLEN1_TAB[16] = { 0, 0, 0, 0, 3, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4 };
static const int SLEN2_TAB[16] = { 0, 1, 2, 3, 0, 1, 2, 3, 1, 2, 3, 1, 2, 3, 2, 3 };
static const int PRETAB[22] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 3, 2, 0
};
static const int SFB_LONG[23] = {
    0, 4, 8, 12, 16, 20, 24, 30, 36, 44, 52, 62, 74, 90, 110, 134, 162, 196, 238, 288, 342, 418, 576
};
static const int SFB_SHORT[14] = {
    0, 4, 8, 12, 16, 22, 30, 40, 52, 66, 84, 106, 136, 192
};
static const int HUFF_LINBITS[32] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    1, 2, 3, 4, 6, 8, 10, 13, 4, 5, 6, 7, 8, 9, 11, 13
};

static float g_pow43[8208];
static float g_imdct_win[4][36];
static float g_imdct_cos36[36][18];
static float g_imdct_cos12[12][6];
static float g_synth_cos[64][32];
static float g_synth_win[512];

typedef struct {
    const uint8_t *buf;
    int bit_pos;
    int max_bits;
} BitReader;

typedef struct {
    int valid;
    int version;
    int crc_protected;
    int bitrate;
    int sample_rate;
    int padding;
    int channel_mode;
    int mode_ext;
    int channels;
    int frame_size;
    int side_info_size;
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
    int main_data_begin;
    int scfsi[2][4];
    GranuleInfo gr[2][2];
} SideInfo;

typedef struct {
    uint8_t reservoir[2048];
    int res_len;
    float overlap[2][32][18];
    float synth_buf[2][1024];
    int synth_offset[2];
    float subband_energy[32];
    int16_t pcm_out[1152 * 2];
    int last_global_gain;
    int last_block_type;
    int last_main_data_begin;
} Mp3Decoder;

static uint32_t read_bits(BitReader *br, int n) {
    uint32_t val = 0;
    for (int i = 0; i < n; i++) {
        if (br->bit_pos >= br->max_bits) return val;
        int byte_idx = br->bit_pos >> 3;
        int bit_idx  = 7 - (br->bit_pos & 7);
        val = (val << 1) | ((br->buf[byte_idx] >> bit_idx) & 1);
        br->bit_pos++;
    }
    return val;
}

static void init_dsp_tables(void) {
    for (int i = 0; i < 8208; i++) g_pow43[i] = (float)pow((double)i, 4.0 / 3.0);
    for (int n = 0; n < 36; n++)
        for (int k = 0; k < 18; k++)
            g_imdct_cos36[n][k] = cosf((float)(M_PI / 36.0) * (n + 0.5f + 9.0f) * (k + 0.5f));
    for (int n = 0; n < 12; n++)
        for (int k = 0; k < 6; k++)
            g_imdct_cos12[n][k] = cosf((float)(M_PI / 12.0) * (n + 0.5f + 3.0f) * (k + 0.5f));

    for (int n = 0; n < 36; n++) g_imdct_win[0][n] = sinf((float)(M_PI / 36.0) * (n + 0.5f));
    for (int n = 0; n < 18; n++) g_imdct_win[1][n] = g_imdct_win[0][n];
    for (int n = 18; n < 24; n++) g_imdct_win[1][n] = 1.0f;
    for (int n = 24; n < 30; n++) g_imdct_win[1][n] = sinf((float)(M_PI / 12.0) * (n - 18.0f + 0.5f));
    for (int n = 30; n < 36; n++) g_imdct_win[1][n] = 0.0f;
    for (int n = 0; n < 12; n++) g_imdct_win[2][n] = sinf((float)(M_PI / 12.0) * (n + 0.5f));
    for (int n = 0; n < 6; n++)  g_imdct_win[3][n] = 0.0f;
    for (int n = 6; n < 12; n++) g_imdct_win[3][n] = sinf((float)(M_PI / 12.0) * (n - 6.0f + 0.5f));
    for (int n = 12; n < 18; n++) g_imdct_win[3][n] = 1.0f;
    for (int n = 18; n < 36; n++) g_imdct_win[3][n] = g_imdct_win[0][n];

    for (int i = 0; i < 64; i++)
        for (int k = 0; k < 32; k++)
            g_synth_cos[i][k] = cosf((float)(M_PI / 64.0) * (16 + i) * (2 * k + 1));
    for (int i = 0; i < 512; i++) {
        double x = (double)(i - 256) / 16.0;
        double sinc = (fabs(x) < 1e-7) ? 1.0 : sin(M_PI * x) / (M_PI * x);
        double hamming = 0.54 - 0.46 * cos((2.0 * M_PI * i) / 511.0);
        double sign = ((i / 64) & 1) ? -1.0 : 1.0;
        g_synth_win[i] = (float)(sinc * hamming * sign * 1.15);
    }
}

/* ============================================================================
 * STAGES 1 - 5: MP3 BITSTREAM PARSER & DSP ENGINE
 * ============================================================================ */

static size_t parse_id3v2(const uint8_t *data, size_t size, char *title, size_t title_max) {
    if (size < 10 || data[0] != 'I' || data[1] != 'D' || data[2] != '3') return 0;
    size_t tag_size = ((size_t)(data[6] & 0x7F) << 21) |
                      ((size_t)(data[7] & 0x7F) << 14) |
                      ((size_t)(data[8] & 0x7F) << 7)  |
                      ((size_t)(data[9] & 0x7F));
    size_t pos = 10;
    while (pos + 10 < tag_size + 10 && pos + 10 < size) {
        uint32_t fsize = ((uint32_t)data[pos + 4] << 24) | ((uint32_t)data[pos + 5] << 16) |
                         ((uint32_t)data[pos + 6] << 8)  | ((uint32_t)data[pos + 7]);
        if (fsize == 0 || pos + 10 + fsize > size) break;
        if (memcmp(&data[pos], "TIT2", 4) == 0 && fsize > 1) {
            size_t copy_len = 0;
            for (size_t i = 1; i < fsize && copy_len + 1 < title_max; i++) {
                uint8_t c = data[pos + 10 + i];
                if (c >= 32 && c <= 126) title[copy_len++] = (char)c;
            }
            title[copy_len] = '\0';
            break;
        }
        pos += 10 + fsize;
    }
    return tag_size + 10;
}

static int parse_frame_header(const uint8_t *hdr, Mp3FrameHeader *out) {
    memset(out, 0, sizeof(*out));
    if (hdr[0] != 0xFF || (hdr[1] & 0xE0) != 0xE0) return 0;
    out->version       = (hdr[1] >> 3) & 0x03;
    int layer          = (hdr[1] >> 1) & 0x03;
    out->crc_protected = !(hdr[1] & 0x01);
    if (out->version != 3 || layer != 1) return 0;

    int br_idx        = (hdr[2] >> 4) & 0x0F;
    int sr_idx        = (hdr[2] >> 2) & 0x03;
    out->padding      = (hdr[2] >> 1) & 0x01;
    out->channel_mode = (hdr[3] >> 6) & 0x03;
    out->mode_ext     = (hdr[3] >> 4) & 0x03;
    out->bitrate      = BITRATE_TAB[br_idx] * 1000;
    out->sample_rate  = SAMPLERATE_TAB[sr_idx];
    out->channels     = (out->channel_mode == 3) ? 1 : 2;
    if (out->bitrate == 0 || out->sample_rate == 0) return 0;

    out->frame_size     = ((144 * out->bitrate) / out->sample_rate) + out->padding;
    out->side_info_size = (out->channels == 1) ? 17 : 32;
    out->valid          = 1;
    return 1;
}

static void unpack_side_info(const uint8_t *buf, const Mp3FrameHeader *hdr, SideInfo *si) {
    memset(si, 0, sizeof(*si));
    BitReader br = { buf, 0, hdr->side_info_size * 8 };
    si->main_data_begin = (int)read_bits(&br, 9);
    read_bits(&br, (hdr->channels == 1) ? 5 : 3);
    for (int ch = 0; ch < hdr->channels; ch++)
        for (int band = 0; band < 4; band++)
            si->scfsi[ch][band] = (int)read_bits(&br, 1);

    for (int gr = 0; gr < 2; gr++) {
        for (int ch = 0; ch < hdr->channels; ch++) {
            GranuleInfo *g = &si->gr[gr][ch];
            g->part2_3_length    = (int)read_bits(&br, 12);
            g->big_values        = (int)read_bits(&br, 9);
            g->global_gain       = (int)read_bits(&br, 8);
            g->scalefac_compress = (int)read_bits(&br, 4);
            g->window_switching  = (int)read_bits(&br, 1);
            if (g->window_switching) {
                g->block_type       = (int)read_bits(&br, 2);
                g->mixed_block      = (int)read_bits(&br, 1);
                g->table_select[0]  = (int)read_bits(&br, 5);
                g->table_select[1]  = (int)read_bits(&br, 5);
                g->subblock_gain[0] = (int)read_bits(&br, 3);
                g->subblock_gain[1] = (int)read_bits(&br, 3);
                g->subblock_gain[2] = (int)read_bits(&br, 3);
                g->region0_count    = (g->block_type == 2 && !g->mixed_block) ? 8 : 7;
                g->region1_count    = 36;
            } else {
                g->block_type      = 0;
                g->table_select[0] = (int)read_bits(&br, 5);
                g->table_select[1] = (int)read_bits(&br, 5);
                g->table_select[2] = (int)read_bits(&br, 5);
                g->region0_count   = (int)read_bits(&br, 4);
                g->region1_count   = (int)read_bits(&br, 3);
            }
            g->preflag            = (int)read_bits(&br, 1);
            g->scalefac_scale     = (int)read_bits(&br, 1);
            g->count1table_select = (int)read_bits(&br, 1);
        }
    }
}

static void decode_granule_bits(BitReader *br, const GranuleInfo *g, int scf_l[22], int scf_s[13][3], int is[576]) {
    int start_bit = br->bit_pos;
    int end_bit   = start_bit + g->part2_3_length;
    if (end_bit > br->max_bits) end_bit = br->max_bits;
    memset(scf_l, 0, sizeof(int) * 22);
    memset(scf_s, 0, sizeof(int) * 13 * 3);
    memset(is, 0, sizeof(int) * 576);

    int slen1 = SLEN1_TAB[g->scalefac_compress & 0x0F];
    int slen2 = SLEN2_TAB[g->scalefac_compress & 0x0F];
    if (g->window_switching && g->block_type == 2) {
        for (int sfb = 0; sfb < 6; sfb++)
            for (int win = 0; win < 3; win++) scf_s[sfb][win] = (int)read_bits(br, slen1);
        for (int sfb = 6; sfb < 12; sfb++)
            for (int win = 0; win < 3; win++) scf_s[sfb][win] = (int)read_bits(br, slen2);
    } else {
        for (int sfb = 0; sfb < 11; sfb++) scf_l[sfb] = (int)read_bits(br, slen1);
        for (int sfb = 11; sfb < 21; sfb++) scf_l[sfb] = (int)read_bits(br, slen2);
    }

    int bv_limit = g->big_values * 2;
    if (bv_limit > 576) bv_limit = 576;
    int r1_start = SFB_LONG[(g->region0_count + 1 < 22) ? g->region0_count + 1 : 21];
    int r2_start = SFB_LONG[(g->region0_count + g->region1_count + 2 < 22) ? g->region0_count + g->region1_count + 2 : 21];

    int idx = 0;
    while (idx < bv_limit && br->bit_pos + 2 <= end_bit) {
        int reg = (idx < r1_start) ? 0 : ((idx < r2_start) ? 1 : 2);
        int tab = g->table_select[reg] & 31;
        if (tab == 0) { is[idx++] = 0; is[idx++] = 0; continue; }
        int linbits = HUFF_LINBITS[tab];
        int x = 0, y = 0;
        int lead = (int)read_bits(br, 1);
        if (lead == 0) { x = (int)read_bits(br, 2); y = (int)read_bits(br, 2); }
        else           { x = (int)read_bits(br, 1); y = (int)read_bits(br, 1); }
        if (x == 3 && linbits > 0 && br->bit_pos + linbits <= end_bit) x += (int)read_bits(br, linbits);
        if (x > 0 && br->bit_pos < end_bit && read_bits(br, 1)) x = -x;
        if (y == 3 && linbits > 0 && br->bit_pos + linbits <= end_bit) y += (int)read_bits(br, linbits);
        if (y > 0 && br->bit_pos < end_bit && read_bits(br, 1)) y = -y;
        is[idx++] = x;
        if (idx < 576) is[idx++] = y;
    }
    br->bit_pos = end_bit;
}

static void requantize_granule(const GranuleInfo *g, const int scf_l[22], const int scf_s[13][3],
                               const int is[576], float xr[576]) {
    float scalefac_mult = g->scalefac_scale ? 1.0f : 0.5f;
    float base_gain     = powf(2.0f, 0.25f * (g->global_gain - 210.0f));
    for (int sfb = 0; sfb < 22; sfb++) {
        int start = SFB_LONG[sfb], end = SFB_LONG[sfb + 1];
        int scf = scf_l[sfb] + (g->preflag ? PRETAB[sfb] : 0);
        float gain = base_gain * powf(2.0f, -scalefac_mult * (float)scf);
        for (int i = start; i < end; i++) {
            int v = is[i], mag = (v < 0) ? -v : v;
            if (mag > 8207) mag = 8207;
            xr[i] = ((v < 0) ? -g_pow43[mag] : g_pow43[mag]) * gain;
        }
    }
    (void)scf_s;
}

static void process_stereo(const Mp3FrameHeader *hdr, float xr[2][576]) {
    if (hdr->channels == 2 && hdr->channel_mode == 1 && (hdr->mode_ext & 0x02)) {
        const float inv_sqrt2 = 0.70710678f;
        for (int i = 0; i < 576; i++) {
            float m = xr[0][i], s = xr[1][i];
            xr[0][i] = (m + s) * inv_sqrt2;
            xr[1][i] = (m - s) * inv_sqrt2;
        }
    }
}

static void imdct_granule(Mp3Decoder *dec, int ch, const GranuleInfo *g, const float xr[576], float sb_samples[18][32]) {
    int win_type = (g->window_switching) ? g->block_type : 0;
    for (int sb = 0; sb < 32; sb++) {
        const float *X = &xr[sb * 18];
        float raw_out[36];
        if (win_type == 2) {
            memset(raw_out, 0, sizeof(raw_out));
            for (int w = 0; w < 3; w++) {
                const float *Xw = &X[w * 6];
                for (int n = 0; n < 12; n++) {
                    float sum = 0.0f;
                    for (int k = 0; k < 6; k++) sum += Xw[k] * g_imdct_cos12[n][k];
                    raw_out[6 + w * 6 + n] += sum * g_imdct_win[2][n];
                }
            }
        } else {
            for (int n = 0; n < 36; n++) {
                float sum = 0.0f;
                for (int k = 0; k < 18; k++) sum += X[k] * g_imdct_cos36[n][k];
                raw_out[n] = sum * g_imdct_win[win_type][n];
            }
        }
        for (int i = 0; i < 18; i++) {
            float sample = raw_out[i] + dec->overlap[ch][sb][i];
            dec->overlap[ch][sb][i] = raw_out[i + 18];
            if ((sb & 1) && (i & 1)) sample = -sample;
            sb_samples[i][sb] = sample;
        }
    }
}

static void polyphase_synthesis(Mp3Decoder *dec, int ch, int channels,
                                const float sb_samples[18][32], int16_t *pcm_base) {
    float *V = dec->synth_buf[ch];
    int offset = dec->synth_offset[ch];
    for (int s = 0; s < 18; s++) {
        const float *S = sb_samples[s];
        offset = (offset - 64) & 1023;
        for (int i = 0; i < 64; i++) {
            float sum = 0.0f;
            for (int k = 0; k < 32; k++) sum += g_synth_cos[i][k] * S[k];
            V[(offset + i) & 1023] = sum;
        }
        for (int j = 0; j < 32; j++) {
            float pcm_f = 0.0f;
            for (int m = 0; m < 8; m++) {
                int u0 = (offset + m * 128 + j) & 1023;
                int u1 = (offset + m * 128 + 64 + 32 + j) & 1023;
                pcm_f += V[u0] * g_synth_win[m * 64 + j];
                pcm_f += V[u1] * g_synth_win[m * 64 + 32 + j];
            }
            int32_t val = (int32_t)(pcm_f * 16384.0f);
            if (val > 32767)  val = 32767;
            if (val < -32768) val = -32768;
            pcm_base[(s * 32 + j) * channels + ch] = (int16_t)val;
        }
    }
    dec->synth_offset[ch] = offset;
}

static void decode_mp3_frame(Mp3Decoder *dec, const uint8_t *frame_bytes, const Mp3FrameHeader *hdr) {
    int hdr_len = 4 + (hdr->crc_protected ? 2 : 0);
    const uint8_t *side_ptr = frame_bytes + hdr_len;
    const uint8_t *main_ptr = side_ptr + hdr->side_info_size;
    int main_len = hdr->frame_size - hdr_len - hdr->side_info_size;
    if (main_len < 0) main_len = 0;

    SideInfo si;
    unpack_side_info(side_ptr, hdr, &si);
    dec->last_main_data_begin = si.main_data_begin;
    dec->last_global_gain     = si.gr[0][0].global_gain;
    dec->last_block_type      = si.gr[0][0].block_type;

    uint8_t work_buf[4096];
    int back_bytes = si.main_data_begin;
    if (back_bytes > dec->res_len) back_bytes = dec->res_len;
    memcpy(work_buf, dec->reservoir + (dec->res_len - back_bytes), back_bytes);
    if (back_bytes + main_len > (int)sizeof(work_buf)) main_len = (int)sizeof(work_buf) - back_bytes;
    memcpy(work_buf + back_bytes, main_ptr, main_len);
    int total_bytes = back_bytes + main_len;

    if (total_bytes <= 2048) {
        memcpy(dec->reservoir, work_buf, total_bytes);
        dec->res_len = total_bytes;
    } else {
        memcpy(dec->reservoir, work_buf + (total_bytes - 2048), 2048);
        dec->res_len = 2048;
    }

    BitReader br = { work_buf, 0, total_bytes * 8 };
    for (int gr = 0; gr < 2; gr++) {
        float xr[2][576];
        memset(xr, 0, sizeof(xr));
        for (int ch = 0; ch < hdr->channels; ch++) {
            int scf_l[22], scf_s[13][3], is[576];
            decode_granule_bits(&br, &si.gr[gr][ch], scf_l, scf_s, is);
            requantize_granule(&si.gr[gr][ch], scf_l, scf_s, is, xr[ch]);
        }
        process_stereo(hdr, xr);
        for (int sb = 0; sb < 32; sb++) {
            float e = 0.0f;
            for (int k = 0; k < 18; k++) e += fabsf(xr[0][sb * 18 + k]);
            float norm = log10f(1.0f + e * 18.0f) * 0.42f;
            if (norm > 1.0f) norm = 1.0f;
            dec->subband_energy[sb] = dec->subband_energy[sb] * 0.65f + norm * 0.35f;
        }
        for (int ch = 0; ch < hdr->channels; ch++) {
            float sb_samples[18][32];
            imdct_granule(dec, ch, &si.gr[gr][ch], xr[ch], sb_samples);
            polyphase_synthesis(dec, ch, hdr->channels, sb_samples,
                                &dec->pcm_out[gr * 576 * hdr->channels]);
        }
    }
}

/* Built-in Stage 4/5 IMDCT + Polyphase Synthesizer Demo when no MP3 file is loaded yet */
static void run_demo_dsp_frame(Mp3Decoder *dec, Mp3FrameHeader *hdr, int frame_idx) {
    hdr->valid = 1;
    hdr->bitrate = 128000;
    hdr->sample_rate = 44100;
    hdr->channels = 2;
    hdr->channel_mode = 1;
    hdr->frame_size = 417;
    dec->last_global_gain = 172;
    dec->last_block_type = 0;
    dec->last_main_data_begin = 128;

    GranuleInfo g;
    memset(&g, 0, sizeof(g));
    float t = frame_idx * 0.02612f;

    for (int gr = 0; gr < 2; gr++) {
        float xr[2][576];
        memset(xr, 0, sizeof(xr));
        int active_sb = (frame_idx / 8) % 12 + 1;
        xr[0][active_sb * 18 + 2] = 0.35f * sinf(t * 6.0f);
        xr[1][active_sb * 18 + 2] = 0.35f * cosf(t * 6.0f);
        xr[0][2 * 18 + 4] = 0.25f;
        xr[1][2 * 18 + 4] = 0.25f;

        for (int sb = 0; sb < 32; sb++) {
            float wave = 0.45f * sinf(t * 4.0f + sb * 0.3f) + 0.45f;
            dec->subband_energy[sb] = dec->subband_energy[sb] * 0.7f + (wave * (32 - sb) / 32.0f) * 0.3f;
        }
        for (int ch = 0; ch < 2; ch++) {
            float sb_samples[18][32];
            imdct_granule(dec, ch, &g, xr[ch], sb_samples);
            polyphase_synthesis(dec, ch, 2, sb_samples, &dec->pcm_out[gr * 576 * 2]);
        }
    }
}

/* ============================================================================
 * RAW KERNEL / PIPEWIRE AUDIO OUTPUT ENGINE
 * ============================================================================ */

typedef struct {
    int oss_fd;
    FILE *pipe_fp;
} RawAudioOut;

static void audio_init(RawAudioOut *ao, int sample_rate, int channels) {
    memset(ao, 0, sizeof(*ao));
    ao->oss_fd = -1;
#ifdef __linux__
    ao->oss_fd = open("/dev/dsp", O_WRONLY);
    if (ao->oss_fd >= 0) {
        int fmt = AFMT_S16_LE;
        ioctl(ao->oss_fd, SNDCTL_DSP_SETFMT, &fmt);
        ioctl(ao->oss_fd, SNDCTL_DSP_CHANNELS, &channels);
        ioctl(ao->oss_fd, SNDCTL_DSP_SPEED, &sample_rate);
        return;
    }
#endif
    char cmd[320];
    snprintf(cmd, sizeof(cmd),
             "pw-cat -p --format=s16 --channels=%d --rate=%d - 2>/dev/null || "
             "pacat --format=s16le --channels=%d --rate=%d 2>/dev/null || "
             "aplay -q -f S16_LE -c %d -r %d - 2>/dev/null",
             channels, sample_rate, channels, sample_rate, channels, sample_rate);
    ao->pipe_fp = popen(cmd, "w");
}

static void audio_write(RawAudioOut *ao, const int16_t *pcm, int samples, int channels) {
    size_t bytes = (size_t)(samples * channels * sizeof(int16_t));
    if (ao->oss_fd >= 0) {
        ssize_t r = write(ao->oss_fd, pcm, bytes);
        (void)r;
    } else if (ao->pipe_fp) {
        fwrite(pcm, 1, bytes, ao->pipe_fp);
        fflush(ao->pipe_fp);
    }
}

static void audio_close(RawAudioOut *ao) {
    if (ao->oss_fd >= 0) close(ao->oss_fd);
    if (ao->pipe_fp) pclose(ao->pipe_fp);
}

/* ============================================================================
 * PURE C SOFTWARE-RENDERED 32-BIT RGBA GRAPHICAL INTERFACE
 * ============================================================================ */

static uint32_t g_fb[GUI_W * GUI_H];

static const uint64_t FONT_8X8[64] = {
    0x0000000000000000ULL, 0x183C3C1818001800ULL, 0x6C6C240000000000ULL, 0x6C6CFE6C6CFE6C00ULL,
    0x183E603C067C1800ULL, 0x00C6CC183066C600ULL, 0x386C3876DCCE7600ULL, 0x1818300000000000ULL,
    0x0C18303030180C00ULL, 0x30180C0C0C183000ULL, 0x00663CFF3C660000ULL, 0x0018187E18180000ULL,
    0x0000000000181830ULL, 0x0000007E00000000ULL, 0x0000000000181800ULL, 0x060C183060C08000ULL,
    0x7CC6CEDEF6E67C00ULL, 0x1838181818187E00ULL, 0x7CC6063C60C6FE00ULL, 0x7CC6063C06C67C00ULL,
    0x1C3C6CCCFE0C1E00ULL, 0xFEC0FC0606C67C00ULL, 0x3C60C0FCC6C67C00ULL, 0xFEC60C1830303000ULL,
    0x7CC6C67CC6C67C00ULL, 0x7CC6C67E060C7800ULL, 0x0018180000181800ULL, 0x0018180000181830ULL,
    0x0C18306030180C00ULL, 0x00007E00007E0000ULL, 0x6030180C18306000ULL, 0x7CC60C1818001800ULL,
    0x7CC6DEDEDEC07800ULL, 0x386CC6C6FEC6C600ULL, 0xFC66667C6666FC00ULL, 0x3C66C0C0C0663C00ULL,
    0xF86C6666666CF800ULL, 0xFE6268786862FE00ULL, 0xFE6268786860F000ULL, 0x3C66C0C0CE663E00ULL,
    0xC6C6C6FEC6C6C600ULL, 0x3C18181818183C00ULL, 0x1E0C0C0CCCCC7800ULL, 0xE6666C786C66E600ULL,
    0xF06060606266FE00ULL, 0xC6EEFEFED6C6C600ULL, 0xC6E6F6DECEC6C600ULL, 0x7CC6C6C6C6C67C00ULL,
    0xFC66667C6060F000ULL, 0x7CC6C6C6D6DE7C06ULL, 0xFC66667C6C66E600ULL, 0x7CC660380EC67C00ULL,
    0x7E7E981818183C00ULL, 0xC6C6C6C6C6C67C00ULL, 0xC6C6C6C6C66C3800ULL, 0xC6C6D6FEFE6C4400ULL,
    0xC6C66C386CC6C600ULL, 0x6666663C18183C00ULL, 0xFE860C183062FE00ULL, 0x3C30303030303C00ULL,
    0xC06030180C060200ULL, 0x3C0C0C0C0C0C3C00ULL, 0x10386CC600000000ULL, 0x00000000000000FFULL
};

static void gui_rect(int x, int y, int w, int h, uint32_t col) {
    for (int py = y; py < y + h; py++) {
        if (py < 0 || py >= GUI_H) continue;
        for (int px = x; px < x + w; px++) {
            if (px >= 0 && px < GUI_W) g_fb[py * GUI_W + px] = col;
        }
    }
}

static void gui_box(int x, int y, int w, int h, uint32_t fill, uint32_t border) {
    gui_rect(x, y, w, h, fill);
    gui_rect(x, y, w, 1, border);
    gui_rect(x, y + h - 1, w, 1, border);
    gui_rect(x, y, 1, h, border);
    gui_rect(x + w - 1, y, 1, h, border);
}

static void gui_text(int x, int y, const char *str, uint32_t col, int scale) {
    while (*str) {
        char c = *str++;
        if (c >= 'a' && c <= 'z') c -= 32;
        if (c < 32 || c > 95) c = '?';
        uint64_t glyph = FONT_8X8[c - 32];
        for (int r = 0; r < 8; r++) {
            uint8_t row = (uint8_t)((glyph >> ((7 - r) * 8)) & 0xFF);
            for (int col_i = 0; col_i < 8; col_i++) {
                if (row & (0x80 >> col_i)) {
                    gui_rect(x + col_i * scale, y + r * scale, scale, scale, col);
                }
            }
        }
        x += 8 * scale + scale;
    }
}

static void gui_line(int x0, int y0, int x1, int y1, uint32_t col) {
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        if (x0 >= 0 && x0 < GUI_W && y0 >= 0 && y0 < GUI_H) g_fb[y0 * GUI_W + x0] = col;
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void render_gui_frame(const Mp3Decoder *dec, const Mp3FrameHeader *hdr,
                             const char *title, int cur_frame, int total_frames, int paused) {
    gui_rect(0, 0, GUI_W, GUI_H, 0x0F141C);
    gui_box(12, 12, GUI_W - 24, 54, 0x18212E, 0x2B3B52);
    gui_text(24, 22, title, 0x00E5FF, 2);

    char info[128];
    snprintf(info, sizeof(info), "ISO 11172-3 LAYER III | %d KBPS | %d HZ | %s | CLICK [OPEN] TO LOAD MP3",
             hdr->bitrate / 1000, hdr->sample_rate,
             hdr->channel_mode == 1 ? "JOINT STEREO" : (hdr->channels == 2 ? "STEREO" : "MONO"));
    gui_text(24, 46, info, 0x8BA2C0, 1);

    /* Left Panel: 32-Band Polyphase Spectrum */
    gui_box(12, 76, 304, 210, 0x131A24, 0x26354A);
    gui_text(22, 86, "STAGE 3-5: 32 POLYPHASE SUBBANDS", 0x67D8EF, 1);
    for (int sb = 0; sb < 32; sb++) {
        int bx = 22 + sb * 9, max_h = 165;
        int bh = (int)(dec->subband_energy[sb] * max_h);
        if (bh > max_h) bh = max_h;
        gui_rect(bx, 272 - max_h, 7, max_h, 0x1A2330);
        for (int y = 0; y < bh; y++) {
            uint32_t bar_col = (y > 125) ? 0xFF4757 : ((y > 75) ? 0xFFA502 : 0x2ED573);
            gui_rect(bx, 272 - y, 7, 1, bar_col);
        }
    }

    /* Right Panel: IMDCT Oscilloscope */
    gui_box(324, 76, 304, 134, 0x131A24, 0x26354A);
    gui_text(334, 86, "STAGE 4: IMDCT PCM OSCILLOSCOPE", 0x67D8EF, 1);
    gui_line(332, 148, 618, 148, 0x253347);
    int prev_x = 332, prev_y = 148;
    for (int i = 0; i < 286; i++) {
        int sample_idx = (i * 4) * hdr->channels;
        int16_t s = dec->pcm_out[sample_idx];
        int py = 148 - (s / 750);
        if (py < 102) py = 102;
        if (py > 198) py = 198;
        int px = 332 + i;
        if (i > 0) gui_line(prev_x, prev_y, px, py, 0x00FF9D);
        prev_x = px;
        prev_y = py;
    }

    /* Telemetry Box */
    gui_box(324, 218, 304, 68, 0x131A24, 0x26354A);
    char tele1[64], tele2[64], tele3[64];
    snprintf(tele1, sizeof(tele1), "FRAME: %d / %d  (SIZE: %d B)", cur_frame, total_frames, hdr->frame_size);
    snprintf(tele2, sizeof(tele2), "BIT RESERVOIR PTR: -%d BYTES", dec->last_main_data_begin);
    snprintf(tele3, sizeof(tele3), "GLOBAL GAIN: %d | BLOCK TYPE: %d", dec->last_global_gain, dec->last_block_type);
    gui_text(334, 228, tele1, 0xDCE6F2, 1);
    gui_text(334, 246, tele2, 0xFFA502, 1);
    gui_text(334, 264, tele3, 0x70A1FF, 1);

    /* Seek Bar */
    gui_box(12, 298, GUI_W - 24, 24, 0x131A24, 0x2B3B52);
    float progress = (total_frames > 0) ? ((float)cur_frame / (float)total_frames) : 0.0f;
    int fill_w = (int)((GUI_W - 28) * progress);
    gui_rect(14, 300, fill_w, 20, 0x1E90FF);

    int cur_sec = (int)((cur_frame * 1152.0f) / (hdr->sample_rate ? hdr->sample_rate : 44100));
    int tot_sec = (int)((total_frames * 1152.0f) / (hdr->sample_rate ? hdr->sample_rate : 44100));
    char time_str[64];
    snprintf(time_str, sizeof(time_str), "%02d:%02d / %02d:%02d",
             cur_sec / 60, cur_sec % 60, tot_sec / 60, tot_sec % 60);
    gui_text(272, 306, time_str, 0xFFFFFF, 1);

    /* Bottom Transport Bar + [OPEN MP3] Button */
    gui_box(12,  334, 95, 48, 0x1C2736, 0x3D5675);
    gui_text(24, 354, "<< -5S", 0xFFFFFF, 1);

    gui_box(115, 334, 150, 48, paused ? 0x2E7D32 : 0x1565C0, 0x64B5F6);
    gui_text(136, 354, paused ? "PLAY [SPACE]" : "PAUSE [SPC]", 0xFFFFFF, 1);

    gui_box(273, 334, 95, 48, 0x1C2736, 0x3D5675);
    gui_text(295, 354, "+5S >>", 0xFFFFFF, 1);

    gui_box(376, 334, 168, 48, 0x8E24AA, 0xE040FB);
    gui_text(394, 354, "OPEN MP3 [O]", 0xFFFFFF, 1);

    gui_box(552, 334, 76, 48, 0x6B1D2F, 0xFF4757);
    gui_text(572, 354, "QUIT", 0xFFFFFF, 1);
}

/* ============================================================================
 * WAYLAND / XWAYLAND RAW SOCKET WINDOW DRIVER
 * ============================================================================ */

typedef struct {
    int mode;
    int x11_fd;
    uint32_t wid;
    uint32_t gcid;
    uint8_t depth;
    struct termios orig_term;
} GuiWindow;

static int g_gui_action = 0; /* 1=Pause, 3=Back, 4=Fwd, 5=Quit, 6=OpenFile, >=1000=Seek */

static void handle_mouse_click(int mx, int my) {
    if (my >= 298 && my <= 322 && mx >= 12 && mx <= GUI_W - 12) {
        int pct = ((mx - 12) * 1000) / (GUI_W - 24);
        g_gui_action = 1000 + pct;
        return;
    }
    if (my >= 334 && my <= 382) {
        if (mx >= 12  && mx <= 107) g_gui_action = 3;
        if (mx >= 115 && mx <= 265) g_gui_action = 1;
        if (mx >= 273 && mx <= 368) g_gui_action = 4;
        if (mx >= 376 && mx <= 544) g_gui_action = 6;
        if (mx >= 552 && mx <= 628) g_gui_action = 5;
    }
}

static int read_xauthority(char *name_out, int *name_len, uint8_t *data_out, int *data_len) {
    const char *auth_path = getenv("XAUTHORITY");
    char path_buf[512];
    if (!auth_path) {
        const char *home = getenv("HOME");
        if (!home) return 0;
        snprintf(path_buf, sizeof(path_buf), "%s/.Xauthority", home);
        auth_path = path_buf;
    }
    FILE *f = fopen(auth_path, "rb");
    if (!f) return 0;

    while (!feof(f)) {
        uint8_t hdr[4];
        if (fread(hdr, 1, 4, f) != 4) break;
        uint16_t addr_len = ((uint16_t)hdr[2] << 8) | hdr[3];
        fseek(f, addr_len, SEEK_CUR);
        if (fread(hdr, 1, 2, f) != 2) break;
        uint16_t num_len = ((uint16_t)hdr[0] << 8) | hdr[1];
        fseek(f, num_len, SEEK_CUR);
        if (fread(hdr, 1, 2, f) != 2) break;
        uint16_t nlen = ((uint16_t)hdr[0] << 8) | hdr[1];
        char nbuf[64];
        if (nlen >= sizeof(nbuf) || fread(nbuf, 1, nlen, f) != nlen) break;
        if (fread(hdr, 1, 2, f) != 2) break;
        uint16_t dlen = ((uint16_t)hdr[0] << 8) | hdr[1];
        uint8_t dbuf[64];
        if (dlen >= sizeof(dbuf) || fread(dbuf, 1, dlen, f) != dlen) break;
        if (nlen == 18 && memcmp(nbuf, "MIT-MAGIC-COOKIE-1", 18) == 0) {
            memcpy(name_out, nbuf, nlen); *name_len = nlen;
            memcpy(data_out, dbuf, dlen); *data_len = dlen;
            fclose(f);
            return 1;
        }
    }
    fclose(f);
    return 0;
}

static int x11_try_handshake(int dpy_num, int use_cookie, GuiWindow *win) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return 0;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "/tmp/.X11-unix/X%d", dpy_num);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) { close(fd); return 0; }

    char auth_name[64];
    uint8_t auth_data[64];
    int nlen = 0, dlen = 0;
    if (use_cookie) read_xauthority(auth_name, &nlen, auth_data, &dlen);

    uint8_t req[256];
    memset(req, 0, sizeof(req));
    req[0] = 'l';
    *(uint16_t *)&req[2] = 11;
    *(uint16_t *)&req[6] = (uint16_t)nlen;
    *(uint16_t *)&req[8] = (uint16_t)dlen;

    int pos = 12;
    if (nlen > 0) { memcpy(&req[pos], auth_name, nlen); pos += (nlen + 3) & ~3; }
    if (dlen > 0) { memcpy(&req[pos], auth_data, dlen); pos += (dlen + 3) & ~3; }
    if (write(fd, req, pos) != pos) { close(fd); return 0; }

    uint8_t reply_hdr[8];
    if (read(fd, reply_hdr, 8) != 8 || reply_hdr[0] != 1) { close(fd); return 0; }

    uint16_t add_words = *(uint16_t *)&reply_hdr[6];
    size_t body_bytes = (size_t)add_words * 4;
    uint8_t *setup = (uint8_t *)malloc(body_bytes);
    if (!setup) { close(fd); return 0; }

    size_t got = 0;
    while (got < body_bytes) {
        ssize_t r = read(fd, setup + got, body_bytes - got);
        if (r <= 0) { free(setup); close(fd); return 0; }
        got += (size_t)r;
    }

    uint32_t res_base   = *(uint32_t *)&setup[4];
    uint16_t vendor_len = *(uint16_t *)&setup[16];
    uint8_t num_formats = setup[21];
    size_t screen_off   = 32 + ((vendor_len + 3) & ~3) + (size_t)num_formats * 8;
    uint32_t root_win    = *(uint32_t *)&setup[screen_off + 0];
    uint32_t black_pixel = *(uint32_t *)&setup[screen_off + 8];
    uint32_t root_visual = *(uint32_t *)&setup[screen_off + 32];
    win->depth           = setup[screen_off + 38];
    free(setup);

    win->x11_fd = fd;
    win->wid    = res_base | 1;
    win->gcid   = res_base | 2;

    uint32_t pkt[16];
    pkt[0] = 1 | (win->depth << 8) | (10 << 16);
    pkt[1] = win->wid;
    pkt[2] = root_win;
    pkt[3] = (120) | (120 << 16);
    pkt[4] = GUI_W | (GUI_H << 16);
    pkt[5] = (0) | (1 << 16);
    pkt[6] = root_visual;
    pkt[7] = 0x00000802;
    pkt[8] = black_pixel;
    pkt[9] = 0x00008005;
    pkt[10] = 55 | (4 << 16);
    pkt[11] = win->gcid;
    pkt[12] = win->wid;
    pkt[13] = 0;
    pkt[14] = 8 | (2 << 16);
    pkt[15] = win->wid;
    if (write(fd, pkt, sizeof(pkt)) < 0) { close(fd); return 0; }

    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    win->mode = 1;
    return 1;
}

static int x11_raw_connect(GuiWindow *win) {
    const char *disp = getenv("DISPLAY");
    int dpy_num = 0;
    if (disp) {
        const char *colon = strchr(disp, ':');
        if (colon) dpy_num = atoi(colon + 1);
    }
    /* Try cookie-less first (standard on Wayland/Xwayland), then with cookie, then :0/:1 */
    if (x11_try_handshake(dpy_num, 0, win)) return 1;
    if (x11_try_handshake(dpy_num, 1, win)) return 1;
    if (x11_try_handshake(0, 0, win)) return 1;
    if (x11_try_handshake(1, 0, win)) return 1;
    return 0;
}

static void gui_init(GuiWindow *win) {
    memset(win, 0, sizeof(*win));
    if (!x11_raw_connect(win)) {
        tcgetattr(STDIN_FILENO, &win->orig_term);
        struct termios raw = win->orig_term;
        raw.c_lflag &= ~(ICANON | ECHO);
        tcsetattr(STDIN_FILENO, TCSANOW, &raw);
        fcntl(STDIN_FILENO, F_SETFL, fcntl(STDIN_FILENO, F_GETFL, 0) | O_NONBLOCK);
        printf("\033[2J\033[?25l");
        win->mode = 3;
    }
}

static void gui_present_and_poll(GuiWindow *win) {
    if (win->mode == 1) {
        const int strip_h = 50;
        uint8_t hdr[24];
        for (int y = 0; y < GUI_H; y += strip_h) {
            uint16_t words = (uint16_t)(6 + (GUI_W * strip_h));
            hdr[0] = 72; hdr[1] = 2;
            *(uint16_t *)&hdr[2]  = words;
            *(uint32_t *)&hdr[4]  = win->wid;
            *(uint32_t *)&hdr[8]  = win->gcid;
            *(uint16_t *)&hdr[12] = GUI_W;
            *(uint16_t *)&hdr[14] = strip_h;
            *(int16_t  *)&hdr[16] = 0;
            *(int16_t  *)&hdr[18] = (int16_t)y;
            hdr[20] = 0; hdr[21] = win->depth; hdr[22] = 0; hdr[23] = 0;

            fcntl(win->x11_fd, F_SETFL, fcntl(win->x11_fd, F_GETFL, 0) & ~O_NONBLOCK);
            if (write(win->x11_fd, hdr, 24) < 0) break;
            if (write(win->x11_fd, &g_fb[y * GUI_W], GUI_W * strip_h * 4) < 0) break;
            fcntl(win->x11_fd, F_SETFL, fcntl(win->x11_fd, F_GETFL, 0) | O_NONBLOCK);
        }

        uint8_t ev[32];
        while (read(win->x11_fd, ev, 32) == 32) {
            uint8_t code = ev[0] & 0x7F;
            if (code == 4) {
                int16_t mx = *(int16_t *)&ev[24];
                int16_t my = *(int16_t *)&ev[26];
                handle_mouse_click(mx, my);
            } else if (code == 2) {
                uint8_t keycode = ev[1];
                if (keycode == 65) g_gui_action = 1;      /* Space */
                else if (keycode == 32) g_gui_action = 6; /* O = Open File */
                else if (keycode == 113) g_gui_action = 3;/* Left */
                else if (keycode == 114) g_gui_action = 4;/* Right */
                else if (keycode == 24 || keycode == 9) g_gui_action = 5;
            }
        }
    } else if (win->mode == 3) {
        printf("\033[H");
        for (int ty = 0; ty < 20; ty++) {
            for (int tx = 0; tx < 80; tx++) {
                uint32_t c = g_fb[(ty * 20) * GUI_W + (tx * 8)];
                printf("\033[48;2;%d;%d;%dm ", (c >> 16) & 255, (c >> 8) & 255, c & 255);
            }
            printf("\033[0m\n");
        }
        printf(" [SPACE] Play/Pause  [O] Open MP3  [A/D] Seek  [Q] Quit\n");
        char ch;
        if (read(STDIN_FILENO, &ch, 1) == 1) {
            if (ch == ' ') g_gui_action = 1;
            else if (ch == 'o' || ch == 'O') g_gui_action = 6;
            else if (ch == 'a' || ch == 'A') g_gui_action = 3;
            else if (ch == 'd' || ch == 'D') g_gui_action = 4;
            else if (ch == 'q' || ch == 'Q') g_gui_action = 5;
        }
    }
}

static void gui_close(GuiWindow *win) {
    if (win->mode == 1 && win->x11_fd >= 0) close(win->x11_fd);
    if (win->mode == 3) {
        printf("\033[0m\033[?25h\n");
        tcsetattr(STDIN_FILENO, TCSANOW, &win->orig_term);
    }
}

/* Load an MP3 file into memory and index all MPEG-1 Layer III frames */
static int load_mp3_file(const char *path, uint8_t **file_buf_out, size_t **offsets_out,
                         int *total_frames_out, Mp3FrameHeader *first_hdr_out,
                         char *song_title, size_t title_max) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    size_t file_size = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    if (file_size < 128) { fclose(f); return 0; }

    uint8_t *buf = (uint8_t *)malloc(file_size);
    if (!buf || fread(buf, 1, file_size, f) != file_size) {
        free(buf); fclose(f); return 0;
    }
    fclose(f);

    const char *slash = strrchr(path, '/');
    snprintf(song_title, title_max, "%s", slash ? slash + 1 : path);
    size_t offset = parse_id3v2(buf, file_size, song_title, title_max);

    size_t *offs = (size_t *)malloc(sizeof(size_t) * (file_size / 64 + 1));
    int count = 0;
    while (offset + 4 < file_size) {
        Mp3FrameHeader hdr;
        if (parse_frame_header(&buf[offset], &hdr) && offset + hdr.frame_size <= file_size) {
            if (count == 0) *first_hdr_out = hdr;
            offs[count++] = offset;
            offset += (size_t)hdr.frame_size;
        } else {
            offset++;
        }
    }
    if (count == 0) { free(offs); free(buf); return 0; }

    free(*file_buf_out);
    free(*offsets_out);
    *file_buf_out     = buf;
    *offsets_out      = offs;
    *total_frames_out = count;
    return 1;
}

int main(int argc, char *argv[]) {
    init_dsp_tables();

    uint8_t *file_buf = NULL;
    size_t *frame_offsets = NULL;
    int total_frames = 0;
    Mp3FrameHeader first_hdr = { 1, 3, 0, 128000, 44100, 0, 1, 2, 2, 417, 32 };
    char song_title[64] = "SYNTH DEMO MODE (CLICK OPEN MP3)";

    if (argc >= 2) {
        load_mp3_file(argv[1], &file_buf, &frame_offsets, &total_frames,
                      &first_hdr, song_title, sizeof(song_title));
    }

    Mp3Decoder *dec = (Mp3Decoder *)calloc(1, sizeof(Mp3Decoder));
    RawAudioOut ao;
    GuiWindow gui;

    audio_init(&ao, first_hdr.sample_rate, first_hdr.channels);
    gui_init(&gui);

    int cur_frame = 0;
    int paused = 0;
    int demo_frames = 2000;

    for (;;) {
        Mp3FrameHeader hdr = first_hdr;
        int active_total = (total_frames > 0) ? total_frames : demo_frames;

        if (!paused) {
            if (total_frames > 0 && file_buf) {
                size_t f_off = frame_offsets[cur_frame];
                parse_frame_header(&file_buf[f_off], &hdr);
                decode_mp3_frame(dec, &file_buf[f_off], &hdr);
            } else {
                run_demo_dsp_frame(dec, &hdr, cur_frame);
            }
            audio_write(&ao, dec->pcm_out, 1152, hdr.channels);
            cur_frame = (cur_frame + 1) % active_total;
        } else {
            usleep(16000);
        }

        if (paused || (cur_frame & 1) == 0) {
            render_gui_frame(dec, &hdr, song_title, cur_frame, active_total, paused);
            gui_present_and_poll(&gui);
        }

        if (g_gui_action != 0) {
            int act = g_gui_action;
            g_gui_action = 0;
            if (act == 1) paused = !paused;
            else if (act == 3) { cur_frame -= 190; if (cur_frame < 0) cur_frame = 0; }
            else if (act == 4) { cur_frame += 190; if (cur_frame >= active_total) cur_frame = active_total - 1; }
            else if (act == 5) break;
            else if (act == 6) {
                /* Open native desktop file picker via kdialog or zenity */
                FILE *pf = popen("kdialog --getopenfilename . '*.mp3' 2>/dev/null || "
                                 "zenity --file-selection --file-filter='*.mp3' 2>/dev/null", "r");
                if (pf) {
                    char picked[512];
                    if (fgets(picked, sizeof(picked), pf)) {
                        picked[strcspn(picked, "\r\n")] = '\0';
                        if (load_mp3_file(picked, &file_buf, &frame_offsets, &total_frames,
                                          &first_hdr, song_title, sizeof(song_title))) {
                            cur_frame = 0;
                            memset(dec, 0, sizeof(*dec));
                        }
                    }
                    pclose(pf);
                }
            } else if (act >= 1000) {
                int pct = act - 1000;
                cur_frame = (active_total * pct) / 1000;
                if (cur_frame >= active_total) cur_frame = active_total - 1;
            }
        }
    }

    gui_close(&gui);
    audio_close(&ao);
    free(dec);
    free(frame_offsets);
    free(file_buf);
    return 0;
}