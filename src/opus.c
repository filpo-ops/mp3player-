/* Ogg Opus (RFC 7845 / RFC 6716): container headers, multistream packet parser,
 * SILK/CELT/Hybrid/Redundancy frame decoder, output gain, and pre-roll seeking. */
#include "opus.h"
#include "opus_ec.h"
#include "ogg.h"

#define OPUS_MAX_CH       8
#define OPUS_MAX_FRAMES   48
#define OPUS_MAX_PKT_SAMP 5760   /* 120 ms at 48 kHz */
#define OPUS_PREROLL      3840   /* 80 ms at 48 kHz (RFC 7845 Section 4.6) */

/* ============================================================================
 * ELEMENTARY OPUS STREAM DECODER (SILK + CELT + HYBRID + REDUNDANCY)
 * ============================================================================ */

typedef struct {
    int channels;         /* 1 or 2 output channels of this elementary stream */
    OpusCeltDec celt;
    OpusSilkDec silk;
    int prev_mode;
    int prev_redundancy;
} OpusStreamDec;

static void stream_dec_reset(OpusStreamDec *st) {
    opus_celt_reset(&st->celt);
    opus_silk_reset(&st->silk);
    st->prev_mode = 0;
    st->prev_redundancy = 0;
}

static void stream_dec_init(OpusStreamDec *st, int channels) {
    memset(st, 0, sizeof(*st));
    st->channels = channels;
    opus_celt_init(&st->celt, channels);
    opus_silk_init(&st->silk, channels);
}

static void toc_decode(uint8_t toc, int *mode, int *bw, int *frame_size, int *stream_ch) {
    int cfg = toc >> 3;
    *stream_ch = ((toc >> 2) & 1) ? 2 : 1;
    if (cfg < 12) {
        static const int silk_fs[4] = { 480, 960, 1920, 2880 };
        *mode = OPUS_MODE_SILK;
        *bw = cfg >> 2; /* 0=NB, 1=MB, 2=WB */
        *frame_size = silk_fs[cfg & 3];
    } else if (cfg < 16) {
        *mode = OPUS_MODE_HYBRID;
        *bw = (cfg < 14) ? OPUS_BW_SWB : OPUS_BW_FB;
        *frame_size = (cfg & 1) ? 960 : 480;
    } else {
        static const int celt_fs[4] = { 120, 240, 480, 960 };
        static const int celt_bw[4] = { OPUS_BW_NB, OPUS_BW_WB, OPUS_BW_SWB, OPUS_BW_FB };
        *mode = OPUS_MODE_CELT;
        *bw = celt_bw[(cfg - 16) >> 2];
        *frame_size = celt_fs[cfg & 3];
    }
}

static void smooth_fade(const float *in1, const float *in2, float *out,
                        int overlap, int channels, const float *window) {
    for (int c = 0; c < channels; c++) {
        for (int i = 0; i < overlap; i++) {
            float w = window[i] * window[i];
            out[i * channels + c] = w * in2[i * channels + c] + (1.0f - w) * in1[i * channels + c];
        }
    }
}

/* Decode one elementary Opus frame of `frame_size` samples (120..2880) into interleaved float pcm */
static int decode_opus_frame(OpusStreamDec *st, const uint8_t *data, int len,
                             int mode, int bw, int stream_ch, int frame_size, float *pcm) {
    int C = st->channels;
    if (len <= 1) data = NULL;

    OpusEC ec;
    if (data) {
        ec_dec_init(&ec, data, (uint32_t)len);
    } else {
        if (st->prev_mode == 0) {
            memset(pcm, 0, sizeof(float) * (size_t)frame_size * C);
            return frame_size;
        }
        mode = st->prev_mode;
    }

    /* Multi-20ms PLC for CELT/Hybrid */
    if (!data && frame_size > 960 && mode != OPUS_MODE_SILK) {
        int done = 0;
        while (done < frame_size) {
            int r = decode_opus_frame(st, NULL, 0, mode, bw, stream_ch, 960, pcm + (size_t)done * C);
            if (r <= 0) return r;
            done += r;
        }
        return frame_size;
    }

    float pcm_transition[240 * 2];
    int transition = 0;
    if (data && st->prev_mode > 0 &&
        ((mode == OPUS_MODE_CELT && st->prev_mode != OPUS_MODE_CELT && !st->prev_redundancy) ||
         (mode != OPUS_MODE_CELT && st->prev_mode == OPUS_MODE_CELT))) {
        transition = 1;
        if (mode == OPUS_MODE_CELT) {
            int tsz = frame_size < 240 ? frame_size : 240;
            decode_opus_frame(st, NULL, 0, st->prev_mode, bw, stream_ch, tsz, pcm_transition);
        }
    }

    int16_t pcm_silk[2880 * 2];
    if (mode != OPUS_MODE_CELT) {
        if (st->prev_mode == OPUS_MODE_CELT) opus_silk_reset(&st->silk);
        int payload_ms = (frame_size * 1000) / 48000;
        if (payload_ms < 10) payload_ms = 10;
        int internal_sr = 16000;
        if (mode == OPUS_MODE_SILK) {
            if (bw == OPUS_BW_NB) internal_sr = 8000;
            else if (bw == OPUS_BW_MB) internal_sr = 12000;
            else internal_sr = 16000;
        }
        int decoded = 0;
        int lost = (data == NULL);
        while (decoded < frame_size) {
            int got = opus_silk_decode(&st->silk, data ? &ec : NULL, lost, decoded == 0,
                                       stream_ch, internal_sr, payload_ms,
                                       pcm_silk + (size_t)decoded * C);
            if (got <= 0) {
                memset(pcm_silk + (size_t)decoded * C, 0, sizeof(int16_t) * (size_t)(frame_size - decoded) * C);
                break;
            }
            decoded += got;
        }
    }

    int redundancy = 0, celt_to_silk = 0, redundancy_bytes = 0;
    if (mode != OPUS_MODE_CELT && data &&
        ec_tell(&ec) + 17 + 20 * (mode == OPUS_MODE_HYBRID) <= 8 * len) {
        redundancy = (mode == OPUS_MODE_HYBRID) ? ec_dec_bit_logp(&ec, 12) : 1;
        if (redundancy) {
            celt_to_silk = ec_dec_bit_logp(&ec, 1);
            redundancy_bytes = (mode == OPUS_MODE_HYBRID)
                ? (int)ec_dec_uint(&ec, 256) + 2
                : len - ((ec_tell(&ec) + 7) >> 3);
            if (redundancy_bytes < 0 || redundancy_bytes > len) {
                redundancy = 0;
                redundancy_bytes = 0;
            } else {
                len -= redundancy_bytes;
                if (len * 8 < ec_tell(&ec)) {
                    len = 0;
                    redundancy_bytes = 0;
                    redundancy = 0;
                }
                ec.storage = (uint32_t)len;
            }
        }
    }

    int start_band = (mode != OPUS_MODE_CELT) ? 17 : 0;
    int end_band = 21;
    switch (bw) {
        case OPUS_BW_NB:  end_band = 13; break;
        case OPUS_BW_MB:
        case OPUS_BW_WB:  end_band = 17; break;
        case OPUS_BW_SWB: end_band = 19; break;
        default:          end_band = 21; break;
    }
    st->celt.end_band = end_band;

    if (redundancy) transition = 0;
    if (transition && mode != OPUS_MODE_CELT) {
        int tsz = frame_size < 240 ? frame_size : 240;
        decode_opus_frame(st, NULL, 0, st->prev_mode, bw, stream_ch, tsz, pcm_transition);
    }

    float redundant_audio[240 * 2];
    if (redundancy && celt_to_silk) {
        st->celt.start_band = 0;
        opus_celt_decode(&st->celt, data + len, redundancy_bytes, redundant_audio, 240, stream_ch, NULL);
    }

    st->celt.start_band = start_band;
    if (mode != OPUS_MODE_SILK) {
        int celt_fs = frame_size < 960 ? frame_size : 960;
        if (mode != st->prev_mode && st->prev_mode > 0 && !st->prev_redundancy)
            opus_celt_reset(&st->celt);
        st->celt.start_band = start_band;
        st->celt.end_band = end_band;
        opus_celt_decode(&st->celt, data, len, pcm, celt_fs, stream_ch, data ? &ec : NULL);
    } else {
        memset(pcm, 0, sizeof(float) * (size_t)frame_size * C);
        if (st->prev_mode == OPUS_MODE_HYBRID && !(redundancy && celt_to_silk && st->prev_redundancy)) {
            static const uint8_t silence[2] = { 0xFF, 0xFF };
            st->celt.start_band = 0;
            opus_celt_decode(&st->celt, silence, 2, pcm, 120, stream_ch, NULL);
        }
    }

    if (mode != OPUS_MODE_CELT) {
        for (int i = 0; i < frame_size * C; i++)
            pcm[i] += (1.0f / 32768.0f) * (float)pcm_silk[i];
    }

    const float *win = opus_celt_window();
    if (redundancy && !celt_to_silk) {
        opus_celt_reset(&st->celt);
        st->celt.start_band = 0;
        st->celt.end_band = end_band;
        opus_celt_decode(&st->celt, data + len, redundancy_bytes, redundant_audio, 240, stream_ch, NULL);
        smooth_fade(pcm + (size_t)(frame_size - 120) * C, redundant_audio + (size_t)120 * C,
                    pcm + (size_t)(frame_size - 120) * C, 120, C, win);
    }
    if (redundancy && celt_to_silk) {
        memcpy(pcm, redundant_audio, sizeof(float) * (size_t)120 * C);
        smooth_fade(redundant_audio + (size_t)120 * C, pcm + (size_t)120 * C,
                    pcm + (size_t)120 * C, 120, C, win);
    }
    if (transition) {
        if (frame_size >= 240) {
            memcpy(pcm, pcm_transition, sizeof(float) * (size_t)120 * C);
            smooth_fade(pcm_transition + (size_t)120 * C, pcm + (size_t)120 * C,
                        pcm + (size_t)120 * C, 120, C, win);
        } else {
            smooth_fade(pcm_transition, pcm, pcm, 120, C, win);
        }
    }

    st->prev_mode = mode;
    st->prev_redundancy = redundancy && !celt_to_silk;
    return frame_size;
}

/* ============================================================================
 * RFC 6716 SECTION 3 & APPENDIX B: PACKET PARSER (REGULAR & SELF-DELIMITED)
 * ============================================================================ */

typedef struct {
    uint8_t toc;
    int mode, bw, frame_size, stream_ch;
    int nframes;
    const uint8_t *frames[OPUS_MAX_FRAMES];
    int sizes[OPUS_MAX_FRAMES];
    int payload_offset;
} OpusPacket;

static int parse_frame_len(const uint8_t *p, int rem, int *sz) {
    if (rem < 1) return -1;
    if (p[0] < 252) { *sz = p[0]; return 1; }
    if (rem < 2) return -1;
    *sz = 4 * p[1] + p[0];
    return 2;
}

static int opus_parse_packet(const uint8_t *data, int len, int self_delimited, OpusPacket *pkt) {
    if (len < 1) return -1;
    memset(pkt, 0, sizeof(*pkt));
    pkt->toc = data[0];
    toc_decode(pkt->toc, &pkt->mode, &pkt->bw, &pkt->frame_size, &pkt->stream_ch);
    int code = pkt->toc & 3;
    const uint8_t *p = data + 1;
    int rem = len - 1;
    int last_size = -1;
    int pad = 0;

    if (code == 0) {
        pkt->nframes = 1;
    } else if (code == 1) {
        pkt->nframes = 2;
        if (!self_delimited) {
            if (rem & 1) return -1;
            pkt->sizes[0] = pkt->sizes[1] = rem / 2;
        }
    } else if (code == 2) {
        pkt->nframes = 2;
        int b = parse_frame_len(p, rem, &pkt->sizes[0]);
        if (b < 0) return -1;
        p += b; rem -= b;
        if (pkt->sizes[0] > rem) return -1;
    } else {
        /* Code 3: arbitrary count, CBR or VBR, optional padding */
        if (rem < 1) return -1;
        uint8_t ch = *p++; rem--;
        int vbr = (ch >> 7) & 1;
        int has_pad = (ch >> 6) & 1;
        int count = ch & 0x3F;
        if (count < 1 || count > OPUS_MAX_FRAMES || count * pkt->frame_size > OPUS_MAX_PKT_SAMP)
            return -1;
        pkt->nframes = count;
        if (has_pad) {
            int pval;
            do {
                if (rem < 1) return -1;
                pval = *p++; rem--;
                int add = (pval == 255) ? 254 : pval;
                rem -= add;
                pad += add;
            } while (pval == 255);
            if (rem < 0) return -1;
        }
        if (vbr) {
            for (int i = 0; i < count - 1; i++) {
                int b = parse_frame_len(p, rem, &pkt->sizes[i]);
                if (b < 0) return -1;
                p += b; rem -= b;
            }
        } else if (!self_delimited) {
            if (rem % count != 0) return -1;
            int fsz = rem / count;
            for (int i = 0; i < count; i++) pkt->sizes[i] = fsz;
        }
    }

    if (self_delimited) {
        int b = parse_frame_len(p, rem, &last_size);
        if (b < 0) return -1;
        p += b; rem -= b;
        if (code == 1) {
            pkt->sizes[0] = pkt->sizes[1] = last_size;
        } else if (code == 3 && !((data[1] >> 7) & 1)) {
            for (int i = 0; i < pkt->nframes; i++) pkt->sizes[i] = last_size;
        } else {
            pkt->sizes[pkt->nframes - 1] = last_size;
        }
    } else if (code == 0 || code == 2 || (code == 3 && ((data[1] >> 7) & 1))) {
        int used = 0;
        for (int i = 0; i < pkt->nframes - 1; i++) used += pkt->sizes[i];
        if (used > rem) return -1;
        pkt->sizes[pkt->nframes - 1] = rem - used;
    }

    int total_bytes = 0;
    for (int i = 0; i < pkt->nframes; i++) {
        if (pkt->sizes[i] < 0 || pkt->sizes[i] > 1275) return -1;
        total_bytes += pkt->sizes[i];
    }
    if (total_bytes > rem) return -1;

    const uint8_t *fp = p;
    for (int i = 0; i < pkt->nframes; i++) {
        pkt->frames[i] = fp;
        fp += pkt->sizes[i];
    }
    pkt->payload_offset = (int)((fp - data) + pad);
    return pkt->nframes * pkt->frame_size;
}

/* ============================================================================
 * OGG OPUS DECODER & SEEKING
 * ============================================================================ */

struct OpusDec {
    OggStream ogg;
    int channels;           /* file channels (1..8) */
    int out_ch;             /* 1 or 2 */
    int pre_skip;
    float gain;             /* linear output gain from OpusHead Q7.8 dB */
    int streams, coupled;
    uint8_t mapping[OPUS_MAX_CH];
    OpusStreamDec *dec;     /* array of `streams` elementary decoders */
    float *stream_pcm;      /* (streams + coupled) * OPUS_MAX_PKT_SAMP heap scratch */
    OggPos audio_start;
    int audio_page;
    OggPos at;
    int64_t start_granule;  /* normally 0; non-zero if first audio page starts late */
    long total;             /* playable 48 kHz samples per channel */
    /* Decoded 24-bit interleaved samples starting at user sample `out_pos` */
    int32_t *out;
    int out_len, out_cap;
    long out_pos, next_pos;
    uint8_t *comments;
};

static int parse_opus_head(const uint8_t *p, size_t len, int *channels, int *pre_skip,
                           float *gain, int *streams, int *coupled, uint8_t mapping[OPUS_MAX_CH]) {
    if (len < 19 || memcmp(p, "OpusHead", 8) != 0) return 0;
    if ((p[8] & 0xF0) != 0) return 0; /* major version must be 0 */
    int ch = p[9];
    if (ch < 1 || ch > OPUS_MAX_CH) return 0;
    int ps = (int)le16(p + 10);
    int16_t gain_q8 = (int16_t)le16(p + 16);
    int fam = p[18];
    int ns = 1, nc = (ch == 2) ? 1 : 0;
    memset(mapping, 255, OPUS_MAX_CH);
    if (fam == 0) {
        if (ch > 2) return 0;
        mapping[0] = 0;
        if (ch == 2) mapping[1] = 1;
    } else if (fam == 1) {
        if (len < (size_t)(21 + ch)) return 0;
        ns = p[19];
        nc = p[20];
        if (ns < 1 || ns > OPUS_MAX_CH || nc > ns || ns + nc > 255) return 0;
        for (int c = 0; c < ch; c++) {
            uint8_t m = p[21 + c];
            if (m != 255 && m >= ns + nc) return 0;
            mapping[c] = m;
        }
    } else {
        return 0;
    }
    *channels = ch;
    *pre_skip = ps;
    *gain = (float)pow(10.0, (double)gain_q8 / (20.0 * 256.0));
    *streams = ns;
    *coupled = nc;
    return 1;
}

static int packet_samples(const uint8_t *pkt, size_t len) {
    if (len < 1) return 0;
    OpusPacket p;
    int n = opus_parse_packet(pkt, (int)len, 0, &p);
    return n > 0 ? n : 0;
}

static inline int32_t f24(float s) {
    if (s >  1.0f) s =  1.0f;
    if (s < -1.0f) s = -1.0f;
    long v = lrintf(s * 8388608.0f);
    if (v >  8388607L) v =  8388607L;
    if (v < -8388608L) v = -8388608L;
    return (int32_t)v;
}

static void out_append(OpusDec *o, long pos, const float *l, const float *r, int count) {
    if (count <= 0) return;
    if (o->out_len == 0) o->out_pos = pos;
    if (o->out_len + count > o->out_cap) {
        int cap = (o->out_len + count) * 2 + 4096;
        int32_t *grown = (int32_t *)realloc(o->out, sizeof(int32_t) * (size_t)cap * (size_t)o->out_ch);
        if (!grown) return;
        o->out = grown;
        o->out_cap = cap;
    }
    int32_t *dst = o->out + (size_t)o->out_len * (size_t)o->out_ch;
    float g = o->gain;
    if (o->out_ch == 1) {
        for (int i = 0; i < count; i++) dst[i] = f24(l[i] * g);
    } else {
        for (int i = 0; i < count; i++) {
            dst[2 * i]     = f24(l[i] * g);
            dst[2 * i + 1] = f24(r[i] * g);
        }
    }
    o->out_len += count;
}

static void decode_ogg_packet(OpusDec *o) {
    const uint8_t *ptr = o->ogg.pkt;
    int rem = (int)o->ogg.pkt_len;
    if (rem < 1 || !o->stream_pcm) return;

    int total_samp = 0;
    int ch_idx = 0;

    for (int s = 0; s < o->streams; s++) {
        OpusPacket pkt;
        int self_delim = (s < o->streams - 1);
        int ns = opus_parse_packet(ptr, rem, self_delim, &pkt);
        if (ns <= 0) return;
        if (s == 0) total_samp = ns;
        else if (ns != total_samp) return;

        int sc = o->dec[s].channels;
        int pos = 0;
        for (int f = 0; f < pkt.nframes; f++) {
            float fpcm[2880 * 2];
            int got = decode_opus_frame(&o->dec[s], pkt.frames[f], pkt.sizes[f],
                                        pkt.mode, pkt.bw, pkt.stream_ch, pkt.frame_size, fpcm);
            if (got <= 0) return;
            if (sc == 1) {
                memcpy(o->stream_pcm + (size_t)ch_idx * OPUS_MAX_PKT_SAMP + pos, fpcm, sizeof(float) * (size_t)got);
            } else {
                float *dst0 = o->stream_pcm + (size_t)ch_idx * OPUS_MAX_PKT_SAMP + pos;
                float *dst1 = o->stream_pcm + (size_t)(ch_idx + 1) * OPUS_MAX_PKT_SAMP + pos;
                for (int i = 0; i < got; i++) {
                    dst0[i] = fpcm[2 * i];
                    dst1[i] = fpcm[2 * i + 1];
                }
            }
            pos += got;
        }
        ch_idx += sc;
        ptr += pkt.payload_offset;
        rem -= pkt.payload_offset;
    }

    if (total_samp <= 0) return;

    float out_l[OPUS_MAX_PKT_SAMP], out_r[OPUS_MAX_PKT_SAMP];
    if (o->channels == 1) {
        uint8_t m0 = o->mapping[0];
        if (m0 < ch_idx) memcpy(out_l, o->stream_pcm + (size_t)m0 * OPUS_MAX_PKT_SAMP, sizeof(float) * (size_t)total_samp);
        else memset(out_l, 0, sizeof(float) * (size_t)total_samp);
        out_append(o, o->next_pos, out_l, NULL, total_samp);
    } else if (o->channels == 2) {
        uint8_t m0 = o->mapping[0], m1 = o->mapping[1];
        if (m0 < ch_idx) memcpy(out_l, o->stream_pcm + (size_t)m0 * OPUS_MAX_PKT_SAMP, sizeof(float) * (size_t)total_samp);
        else memset(out_l, 0, sizeof(float) * (size_t)total_samp);
        if (m1 < ch_idx) memcpy(out_r, o->stream_pcm + (size_t)m1 * OPUS_MAX_PKT_SAMP, sizeof(float) * (size_t)total_samp);
        else memset(out_r, 0, sizeof(float) * (size_t)total_samp);
        out_append(o, o->next_pos, out_l, out_r, total_samp);
    } else {
        /* Vorbis/Opus family 1 channel order downmix to stereo (matches vorbis.c) */
        memset(out_l, 0, sizeof(float) * (size_t)total_samp);
        memset(out_r, 0, sizeof(float) * (size_t)total_samp);
        float norm = (o->channels == 3 || o->channels == 4) ? 1.70710678f
                   : (o->channels <= 6) ? 2.41421356f : 3.12132034f;
        for (int c = 0; c < o->channels; c++) {
            uint8_t m = o->mapping[c];
            if (m >= ch_idx) continue;
            float gl = 0.0f, gr = 0.0f;
            if (o->channels == 3) {
                if (c == 0) gl = 1.0f; else if (c == 1) gl = gr = 0.70710678f; else gr = 1.0f;
            } else if (o->channels == 4) {
                if (c == 0) gl = 1.0f; else if (c == 1) gr = 1.0f;
                else if (c == 2) gl = 0.70710678f; else gr = 0.70710678f;
            } else if (o->channels <= 6) {
                if (c == 0) gl = 1.0f; else if (c == 1) gl = gr = 0.70710678f; else if (c == 2) gr = 1.0f;
                else if (c == 3) gl = 0.70710678f; else if (c == 4) gr = 0.70710678f;
            } else {
                if (c == 0) gl = 1.0f; else if (c == 1) gl = gr = 0.70710678f; else if (c == 2) gr = 1.0f;
                else if (c == 3 || c == 5) gl = 0.70710678f; else if (c == 4 || c == 6) gr = 0.70710678f;
            }
            gl /= norm; gr /= norm;
            const float *src = o->stream_pcm + (size_t)m * OPUS_MAX_PKT_SAMP;
            if (gl != 0.0f) for (int i = 0; i < total_samp; i++) out_l[i] += src[i] * gl;
            if (gr != 0.0f) for (int i = 0; i < total_samp; i++) out_r[i] += src[i] * gr;
        }
        out_append(o, o->next_pos, out_l, out_r, total_samp);
    }
    o->next_pos += total_samp;
}

/* Reset decoding to start at the first packet beginning on page `pg`.
 * Computes exact user-sample position `next_pos` (where 0 = after pre_skip). */
static void restart(OpusDec *o, int pg) {
    for (;;) {
        for (int s = 0; s < o->streams; s++) stream_dec_reset(&o->dec[s]);
        o->at = (pg <= o->audio_page) ? o->audio_start : ogg_pos_at_page(&o->ogg, pg);
        o->out_len = 0;
        o->next_pos = -(long)o->pre_skip;
        if (pg <= o->audio_page) return;

        OggPos scan = o->at;
        long count = 0;
        int anchor = -1;
        while (ogg_next_packet(&o->ogg, &scan)) {
            int n = packet_samples(o->ogg.pkt, o->ogg.pkt_len);
            count += n;
            const OggPage *p = &o->ogg.pages[o->ogg.pkt_page];
            if (ogg_is_last_pkt_on_page(&o->ogg, &scan) && p->granule >= 0 && count > 0) {
                anchor = o->ogg.pkt_page;
                break;
            }
        }
        if (anchor >= 0 && !o->ogg.pages[anchor].last) {
            int64_t start_g = o->ogg.pages[anchor].granule - count;
            o->next_pos = (long)(start_g - o->start_granule - o->pre_skip);
            return;
        }
        pg--;
    }
}

int opus_read(OpusDec *o, long first, int n, int32_t *out) {
    if (!o || first < 0 || first >= o->total || n <= 0) return 0;
    if (first + n > o->total) n = (int)(o->total - first);

    long have_end = o->out_len ? o->out_pos + o->out_len : o->next_pos;
    if ((o->out_len && first < o->out_pos) || (!o->out_len && first < o->next_pos) || first > have_end + 9600L) {
        int64_t target_g = o->start_granule + o->pre_skip + first - OPUS_PREROLL;
        int pg = (target_g <= o->start_granule)
            ? o->audio_page
            : ogg_find_page_for_granule(&o->ogg, o->audio_page, target_g);
        restart(o, pg);
    }

    if (o->out_len && first > o->out_pos) {
        long drop = first - o->out_pos;
        if (drop > o->out_len) drop = o->out_len;
        memmove(o->out, o->out + (size_t)drop * (size_t)o->out_ch,
                sizeof(int32_t) * (size_t)(o->out_len - drop) * (size_t)o->out_ch);
        o->out_len -= (int)drop;
        o->out_pos += drop;
    }

    while ((o->out_len == 0 ? o->next_pos : o->out_pos + o->out_len) < first + n) {
        if (!ogg_next_packet(&o->ogg, &o->at)) break;
        decode_ogg_packet(o);
        if (o->out_len && first > o->out_pos) {
            long drop = first - o->out_pos;
            if (drop > o->out_len) drop = o->out_len;
            memmove(o->out, o->out + (size_t)drop * (size_t)o->out_ch,
                    sizeof(int32_t) * (size_t)(o->out_len - drop) * (size_t)o->out_ch);
            o->out_len -= (int)drop;
            o->out_pos += drop;
        }
    }

    int got = 0;
    if (o->out_len && o->out_pos >= first && o->out_pos < first + n) {
        int lead = (int)(o->out_pos - first);
        if (lead > 0) memset(out, 0, sizeof(int32_t) * (size_t)lead * (size_t)o->out_ch);
        int avail = n - lead;
        int copy = o->out_len < avail ? o->out_len : avail;
        memcpy(out + (size_t)lead * (size_t)o->out_ch, o->out,
               sizeof(int32_t) * (size_t)copy * (size_t)o->out_ch);
        got = lead + copy;
    }
    if (got < n)
        memset(out + (size_t)got * (size_t)o->out_ch, 0, sizeof(int32_t) * (size_t)(n - got) * (size_t)o->out_ch);
    return n;
}

void opus_close(OpusDec *o) {
    if (!o) return;
    ogg_stream_free(&o->ogg);
    free(o->dec);
    free(o->stream_pcm);
    free(o->out);
    free(o->comments);
    free(o);
}

OpusDec *opus_open(const uint8_t *buf, size_t size, int *rate, int *channels, long *total_samples,
                   const uint8_t **comments, size_t *comments_len) {
    if (size < 47 || memcmp(buf, "OggS", 4) != 0) return NULL;
    OpusDec *o = (OpusDec *)calloc(1, sizeof(OpusDec));
    if (!o) return NULL;
    if (!ogg_stream_init(&o->ogg, buf, size)) goto fail;

    /* Packet 0: OpusHead */
    OggPos at = { 0, 0, o->ogg.pages[0].body };
    if (!ogg_next_packet(&o->ogg, &at) ||
        !parse_opus_head(o->ogg.pkt, o->ogg.pkt_len, &o->channels, &o->pre_skip,
                         &o->gain, &o->streams, &o->coupled, o->mapping))
        goto fail;

    /* Packet 1: OpusTags */
    if (!ogg_next_packet(&o->ogg, &at) || o->ogg.pkt_len < 8 || memcmp(o->ogg.pkt, "OpusTags", 8) != 0)
        goto fail;
    size_t clen = o->ogg.pkt_len - 8;
    o->comments = (uint8_t *)malloc(clen + 16);
    if (!o->comments) goto fail;
    if (clen) memcpy(o->comments, o->ogg.pkt + 8, clen);
    memset(o->comments + clen, 0, 16);
    if (comments) *comments = o->comments;
    if (comments_len) *comments_len = clen;

    o->audio_start = at;
    o->audio_page = at.pg < o->ogg.npages ? at.pg : o->ogg.npages - 1;
    o->out_ch = o->channels > 1 ? 2 : 1;

    /* Allocate elementary stream decoders and per-channel PCM scratch */
    o->dec = (OpusStreamDec *)calloc((size_t)o->streams, sizeof(OpusStreamDec));
    o->stream_pcm = (float *)malloc(sizeof(float) * (size_t)(o->streams + o->coupled) * OPUS_MAX_PKT_SAMP);
    if (!o->dec || !o->stream_pcm) goto fail;
    for (int s = 0; s < o->streams; s++)
        stream_dec_init(&o->dec[s], s < o->coupled ? 2 : 1);

    /* Compute initial granule offset (if non-zero) and total playable 48 kHz samples */
    o->start_granule = 0;
    {
        OggPos scan = o->audio_start;
        long first_count = 0;
        while (ogg_next_packet(&o->ogg, &scan)) {
            first_count += packet_samples(o->ogg.pkt, o->ogg.pkt_len);
            const OggPage *p = &o->ogg.pages[o->ogg.pkt_page];
            if (ogg_is_last_pkt_on_page(&o->ogg, &scan) && p->granule >= 0) {
                if (!p->last && p->granule > first_count)
                    o->start_granule = p->granule - first_count;
                break;
            }
        }
    }

    int64_t last_g = -1;
    for (int i = o->ogg.npages - 1; i >= 0; i--) {
        if (o->ogg.pages[i].granule >= 0) { last_g = o->ogg.pages[i].granule; break; }
    }
    if (last_g <= o->start_granule + o->pre_skip) goto fail;
    o->total = (long)(last_g - o->start_granule - o->pre_skip);

    restart(o, o->audio_page);
    *rate = 48000;
    *channels = o->channels;
    *total_samples = o->total;
    return o;
fail:
    opus_close(o);
    return NULL;
}

int opus_probe(const uint8_t *buf, size_t size, int *rate, long *total_samples,
               uint8_t **comments, size_t *comments_len) {
    if (comments) *comments = NULL;
    if (comments_len) *comments_len = 0;
    uint32_t serial = 0;
    uint8_t *id = NULL, *comm = NULL;
    size_t id_len = 0, comm_len = 0;
    if (!ogg_probe_headers(buf, size, &serial, &id, &id_len, &comm, &comm_len)) return 0;

    int ch = 0, pre_skip = 0, streams = 0, coupled = 0;
    float gain = 1.0f;
    uint8_t mapping[OPUS_MAX_CH];
    int ok = parse_opus_head(id, id_len, &ch, &pre_skip, &gain, &streams, &coupled, mapping) &&
             comm_len >= 8 && !memcmp(comm, "OpusTags", 8);
    int64_t last_g = ok ? ogg_probe_last_granule(buf, size, serial) : -1;
    if (!ok || last_g <= pre_skip) {
        free(id);
        free(comm);
        return 0;
    }
    if (comments && comments_len) {
        size_t clen = comm_len - 8;
        *comments = (uint8_t *)malloc(clen + 1);
        if (*comments) {
            if (clen) memcpy(*comments, comm + 8, clen);
            (*comments)[clen] = 0;
            *comments_len = clen;
        }
    }
    free(id);
    free(comm);
    *rate = 48000;
    *total_samples = (long)(last_g - pre_skip);
    return 1;
}
