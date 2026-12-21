/* Internal Opus decoder definitions: RFC 6716 range decoder, modes, and CELT/SILK state */
#ifndef OPUS_EC_H
#define OPUS_EC_H

#include "common.h"

/* ============================================================================
 * OPUS MODES & BANDWIDTHS (RFC 6716 Section 3.1)
 * ============================================================================ */

enum {
    OPUS_MODE_SILK   = 1,
    OPUS_MODE_HYBRID = 2,
    OPUS_MODE_CELT   = 3
};

enum {
    OPUS_BW_NB  = 0,  /* Narrowband  4 kHz (8 kHz)  */
    OPUS_BW_MB  = 1,  /* Mediumband  6 kHz (12 kHz) */
    OPUS_BW_WB  = 2,  /* Wideband    8 kHz (16 kHz) */
    OPUS_BW_SWB = 3,  /* Superwide  12 kHz (24 kHz) */
    OPUS_BW_FB  = 4   /* Fullband   20 kHz (48 kHz) */
};

/* ============================================================================
 * RFC 6716 SECTION 4.1: BIT-EXACT RANGE DECODER
 * ============================================================================ */

#define EC_SYM_BITS   8
#define EC_CODE_BITS  32
#define EC_SYM_MAX    ((1U << EC_SYM_BITS) - 1U)
#define EC_CODE_TOP   (1U << (EC_CODE_BITS - 1))
#define EC_CODE_BOT   (EC_CODE_TOP >> EC_SYM_BITS)
#define EC_CODE_EXTRA (((EC_CODE_BITS - 2) % EC_SYM_BITS) + 1)
#define EC_UINT_BITS  8

typedef struct {
    const uint8_t *buf;
    uint32_t storage;
    uint32_t end_offs;
    uint32_t end_window;
    int nend_bits;
    int nbits_total;
    uint32_t offs;
    uint32_t rng;
    uint32_t val;
    uint32_t ext;
    int rem;
    int error;
} OpusEC;

static inline int opus_ilog(uint32_t v) {
    int n = 0;
    while (v) { n++; v >>= 1; }
    return n;
}

static inline uint32_t celt_lcg_rand(uint32_t seed) {
    return 1664525U * seed + 1013904223U;
}

static inline int ec_read_byte(OpusEC *ec) {
    return ec->offs < ec->storage ? ec->buf[ec->offs++] : 0;
}

static inline int ec_read_byte_from_end(OpusEC *ec) {
    return ec->end_offs < ec->storage ? ec->buf[ec->storage - ++ec->end_offs] : 0;
}

static inline void ec_dec_normalize(OpusEC *ec) {
    while (ec->rng <= EC_CODE_BOT) {
        ec->nbits_total += EC_SYM_BITS;
        ec->rng <<= EC_SYM_BITS;
        int sym = ec->rem;
        ec->rem = ec_read_byte(ec);
        sym = ((sym << EC_SYM_BITS) | ec->rem) >> (EC_SYM_BITS - EC_CODE_EXTRA);
        ec->val = ((ec->val << EC_SYM_BITS) + (EC_SYM_MAX & ~sym)) & (EC_CODE_TOP - 1U);
    }
}

static inline void ec_dec_init(OpusEC *ec, const uint8_t *buf, uint32_t storage) {
    ec->buf = buf;
    ec->storage = storage;
    ec->end_offs = 0;
    ec->end_window = 0;
    ec->nend_bits = 0;
    ec->nbits_total = EC_CODE_BITS + 1 - ((EC_CODE_BITS - EC_CODE_EXTRA) / EC_SYM_BITS) * EC_SYM_BITS;
    ec->offs = 0;
    ec->rng = 1U << EC_CODE_EXTRA;
    ec->rem = ec_read_byte(ec);
    ec->val = ec->rng - 1U - (uint32_t)(ec->rem >> (EC_SYM_BITS - EC_CODE_EXTRA));
    ec->ext = 0;
    ec->error = 0;
    ec_dec_normalize(ec);
}

static inline unsigned ec_decode(OpusEC *ec, unsigned ft) {
    ec->ext = ec->rng / ft;
    unsigned s = (unsigned)(ec->val / ec->ext);
    return ft - (s + 1U < ft ? s + 1U : ft);
}

static inline unsigned ec_decode_bin(OpusEC *ec, unsigned bits) {
    ec->ext = ec->rng >> bits;
    unsigned s = (unsigned)(ec->val / ec->ext);
    unsigned m = 1U << bits;
    return m - (s + 1U < m ? s + 1U : m);
}

static inline void ec_dec_update(OpusEC *ec, unsigned fl, unsigned fh, unsigned ft) {
    uint32_t s = ec->ext * (ft - fh);
    ec->val -= s;
    ec->rng = fl > 0 ? ec->ext * (fh - fl) : ec->rng - s;
    ec_dec_normalize(ec);
}

static inline int ec_dec_bit_logp(OpusEC *ec, unsigned logp) {
    uint32_t r = ec->rng, d = ec->val;
    uint32_t s = r >> logp;
    int ret = d < s;
    if (!ret) ec->val = d - s;
    ec->rng = ret ? s : r - s;
    ec_dec_normalize(ec);
    return ret;
}

static inline int ec_dec_icdf(OpusEC *ec, const uint8_t *icdf, unsigned ftb) {
    uint32_t s = ec->rng, d = ec->val, r = s >> ftb, t;
    int ret = -1;
    do {
        t = s;
        s = r * (uint32_t)icdf[++ret];
    } while (d < s);
    ec->val = d - s;
    ec->rng = t - s;
    ec_dec_normalize(ec);
    return ret;
}

static inline uint32_t ec_dec_bits(OpusEC *ec, unsigned bits) {
    if (bits == 0) return 0;
    uint32_t window = ec->end_window;
    int avail = ec->nend_bits;
    if ((unsigned)avail < bits) {
        do {
            window |= (uint32_t)ec_read_byte_from_end(ec) << avail;
            avail += EC_SYM_BITS;
        } while (avail <= 32 - EC_SYM_BITS);
    }
    uint32_t ret = window & ((1U << bits) - 1U);
    window >>= bits;
    avail -= (int)bits;
    ec->end_window = window;
    ec->nend_bits = avail;
    ec->nbits_total += (int)bits;
    return ret;
}

static inline uint32_t ec_dec_uint(OpusEC *ec, uint32_t ft) {
    if (ft <= 1) return 0;
    ft--;
    int ftb = opus_ilog(ft);
    if (ftb > EC_UINT_BITS) {
        ftb -= EC_UINT_BITS;
        unsigned ft_hi = (unsigned)(ft >> ftb) + 1U;
        unsigned s = ec_decode(ec, ft_hi);
        ec_dec_update(ec, s, s + 1U, ft_hi);
        uint32_t t = ((uint32_t)s << ftb) | ec_dec_bits(ec, (unsigned)ftb);
        if (t <= ft) return t;
        ec->error = 1;
        return ft;
    } else {
        ft++;
        unsigned s = ec_decode(ec, (unsigned)ft);
        ec_dec_update(ec, s, s + 1U, (unsigned)ft);
        return s;
    }
}

static inline int ec_tell(const OpusEC *ec) {
    return ec->nbits_total - opus_ilog(ec->rng);
}

static inline uint32_t ec_tell_frac(const OpusEC *ec) {
    int nbits = ec->nbits_total << 3;
    int l = opus_ilog(ec->rng);
    uint32_t r = ec->rng >> (l - 16);
    for (int i = 0; i < 3; i++) {
        r = (r * r) >> 15;
        int b = (int)(r >> 16);
        l = (l << 1) | b;
        r >>= b;
    }
    return (uint32_t)(nbits - l);
}

static inline int ec_laplace_decode(OpusEC *ec, unsigned fs, int decay) {
    int val = 0;
    unsigned fm = ec_decode_bin(ec, 15);
    unsigned fl = 0;
    if (fm >= fs) {
        val++;
        fl = fs;
        /* freq1 = (32768 - 32 - fs0) * (16384 - decay) >> 15 */
        unsigned ft = 32768U - 32U - fs;
        fs = ((ft * (unsigned)(16384 - decay)) >> 15) + 1U;
        while (fs > 1U && fm >= fl + 2U * fs) {
            fs *= 2U;
            fl += fs;
            fs = (((fs - 2U) * (uint32_t)decay) >> 15) + 1U;
            val++;
        }
        if (fs <= 1U) {
            unsigned di = (fm - fl) >> 1;
            val += (int)di;
            fl += 2U * di;
        }
        if (fm < fl + fs) val = -val;
        else fl += fs;
    }
    unsigned fh = fl + fs;
    if (fh > 32768U) fh = 32768U;
    ec_dec_update(ec, fl, fh, 32768U);
    return val;
}

/* ============================================================================
 * CELT DECODER STATE (src/opus_celt.c)
 * ============================================================================ */

#define CELT_NB_BANDS      21
#define CELT_OVERLAP       120
#define CELT_DECODE_BUF    2048
#define CELT_MAX_PERIOD    1024
#define CELT_COMBFILTER_MINPERIOD 15

typedef struct {
    int channels;
    int start_band;
    int end_band;
    int postfilter_period;
    int postfilter_period_old;
    float postfilter_gain;
    float postfilter_gain_old;
    int postfilter_tapset;
    int postfilter_tapset_old;
    uint32_t rng;
    int loss_count;
    float decode_mem[2][CELT_DECODE_BUF + CELT_OVERLAP];
    float preemph_mem[2];
    float lpc[2][24];
    float old_ebands[2][CELT_NB_BANDS];
    float old_log_e[2][CELT_NB_BANDS];
    float old_log_e2[2][CELT_NB_BANDS];
    float background_log_e[2][CELT_NB_BANDS];
} OpusCeltDec;

void opus_celt_init(OpusCeltDec *st, int channels);
void opus_celt_reset(OpusCeltDec *st);
/* Decode one CELT frame (frame_size = 120, 240, 480, or 960 at 48 kHz) into
 * interleaved float pcm[frame_size * out_channels]. If ec == NULL, creates a
 * range decoder from data[0..len). If data == NULL or len == 0, runs PLC. */
int opus_celt_decode(OpusCeltDec *st, const uint8_t *data, int len,
                     float *pcm, int frame_size, int out_channels, OpusEC *ec);
const float *opus_celt_window(void);

/* ============================================================================
 * SILK DECODER STATE (src/opus_silk.c)
 * ============================================================================ */

#define SILK_MAX_LPC_ORDER 16
#define SILK_MAX_SUBFR     4
#define SILK_MAX_FRAME_LEN 320   /* 20 ms at 16 kHz */
#define SILK_MAX_OUT_BUF   480   /* 30 ms at 16 kHz */

typedef struct {
    int32_t s_iir[6];
    int16_t s_fir[8];
    int16_t delay_buf[48];
    int fs_in_khz;
    int batch_size;
    int32_t inv_ratio_Q16;
    int input_delay;
} SilkResampler;

typedef struct {
    int fs_khz;
    int lpc_order;
    int nb_subfr;
    int subfr_length;
    int frame_length;
    int ltp_mem_length;
    int nframes_per_packet;
    int nframes_decoded;
    int first_frame_after_reset;
    int32_t prev_gain_Q16;
    int prev_signal_type;
    int ec_prev_signal_type;
    int16_t ec_prev_lag_index;
    int lag_prev;
    int8_t last_gain_index;
    int16_t prev_nlsf_Q15[SILK_MAX_LPC_ORDER];
    int32_t s_lpc_Q14_buf[SILK_MAX_LPC_ORDER];
    int16_t out_buf[SILK_MAX_OUT_BUF];
    int vad_flags[3];
    int lbrr_flag;
    int lbrr_flags[3];
    int loss_cnt;
    SilkResampler resampler;
} SilkChDec;

typedef struct {
    int nchannels_api;      /* 1 or 2 output channels */
    int nchannels_internal; /* 1 or 2 coded SILK channels */
    int prev_nchannels_internal;
    int prev_decode_only_middle;
    int16_t pred_prev_Q13[2];
    int16_t s_mid[2];
    int16_t s_side[2];
    SilkChDec ch[2];
} OpusSilkDec;

void opus_silk_init(OpusSilkDec *st, int out_channels);
void opus_silk_reset(OpusSilkDec *st);
/* Decode one 10 ms or 20 ms SILK sub-frame at 48 kHz into interleaved int16 pcm_out.
 * payload_ms is 10, 20, 40, or 60; internal_sr is 8000, 12000, or 16000.
 * Returns number of 48 kHz samples per channel written (480 or 960), or < 0 on error. */
int opus_silk_decode(OpusSilkDec *st, OpusEC *ec, int lost_flag, int first_frame,
                     int nchannels_internal, int internal_sr, int payload_ms,
                     int16_t *pcm_out);

#endif
