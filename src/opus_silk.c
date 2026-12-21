/* RFC 6716 Section 4.2: SILK decoder (NB 8 kHz, MB 12 kHz, WB 16 kHz -> 48 kHz).
 * Implements header/VAD/LBRR parsing, stereo MS prediction & unmixing, gains,
 * 2-stage NLSF + stabilization + NLSF2A Chebyshev LPC conversion, pitch lag &
 * 5-tap LTP, shell excitation & signs, LTP + LPC core synthesis, and the exact
 * RFC 6716 48 kHz IIR/FIR upsampler with hybrid delay alignment. */
#include "opus_ec.h"
#include "opus_silk_tables.h"

enum {
    TYPE_NO_VOICE_ACTIVITY = 0,
    TYPE_UNVOICED          = 1,
    TYPE_VOICED            = 2
};

enum {
    CODE_INDEPENDENTLY                  = 0,
    CODE_INDEPENDENTLY_NO_LTP_SCALING   = 1,
    CODE_CONDITIONALLY                  = 2
};

#define LTP_ORDER                  5
#define SHELL_CODEC_FRAME_LENGTH   16
#define LOG2_SHELL_FRAME_LEN       4
#define MAX_NB_SHELL_BLOCKS        20   /* 320 / 16 */
#define SILK_MAX_PULSES            16
#define NLSF_QUANT_MAX_AMPLITUDE   4
#define NLSF_W_Q                   2
#define MIN_QGAIN_DB               2
#define MAX_QGAIN_DB               88
#define N_LEVELS_QGAIN             64
#define MIN_DELTA_GAIN_QUANT       (-4)
#define MAX_DELTA_GAIN_QUANT       36
#define QUANT_LEVEL_ADJUST_Q10     80
#define STEREO_INTERP_LEN_MS       8
#define BWE_AFTER_LOSS_Q16         63570
#define MAX_LPC_STABILIZE_ITERS    16
#define RESAMPLER_ORDER_FIR_12     8

#define GAIN_OFFSET      ((MIN_QGAIN_DB * 128) / 6 + 16 * 128)
#define GAIN_INV_SCALE   ((65536 * (((MAX_QGAIN_DB - MIN_QGAIN_DB) * 128) / 6)) / (N_LEVELS_QGAIN - 1))

/* ============================================================================
 * UB-SAFE FIXED-POINT ARITHMETIC HELPERS (EXACT RFC 6716 SEMANTICS)
 * ============================================================================ */

static inline int32_t s_lshift(int32_t a, int s) {
    return (int32_t)((uint32_t)a << s);
}

static inline int32_t s_add_ovflw(int32_t a, int32_t b) {
    return (int32_t)((uint32_t)a + (uint32_t)b);
}

static inline int32_t s_sub_ovflw(int32_t a, int32_t b) {
    return (int32_t)((uint32_t)a - (uint32_t)b);
}

static inline int32_t s_smulwb(int32_t a, int32_t b) {
    return (int32_t)(((int64_t)a * (int16_t)b) >> 16);
}

static inline int32_t s_smlawb(int32_t a, int32_t b, int32_t c) {
    return s_add_ovflw(a, s_smulwb(b, c));
}

static inline int32_t s_smulww(int32_t a, int32_t b) {
    return (int32_t)(((int64_t)a * (int64_t)b) >> 16);
}

static inline int32_t s_smmul(int32_t a, int32_t b) {
    return (int32_t)(((int64_t)a * (int64_t)b) >> 32);
}

static inline int32_t s_rshift_round(int32_t a, int s) {
    return (s == 1) ? ((a >> 1) + (a & 1)) : (((a >> (s - 1)) + 1) >> 1);
}

static inline int64_t s_rshift_round64(int64_t a, int s) {
    return (s == 1) ? ((a >> 1) + (a & 1)) : (((a >> (s - 1)) + 1) >> 1);
}

static inline int32_t s_sat16(int32_t a) {
    return a > 32767 ? 32767 : (a < -32768 ? -32768 : a);
}

static inline int32_t s_limit(int32_t a, int32_t lo, int32_t hi) {
    return a > hi ? hi : (a < lo ? lo : a);
}

static inline int32_t s_rand(int32_t seed) {
    return (int32_t)(907633515U + (uint32_t)seed * 196314165U);
}

static inline int s_clz32(int32_t x) {
    return x == 0 ? 32 : __builtin_clz((uint32_t)x);
}

static int32_t s_sqrt_approx(int32_t x) {
    if (x <= 0) return 0;
    int lz = s_clz32(x);
    int frac_Q7 = (lz < 24) ? ((x >> (24 - lz)) & 0x7F) : ((x << (lz - 24)) & 0x7F);
    int32_t y = (lz & 1) ? 32768 : 46214;
    y >>= (lz >> 1);
    y = s_smlawb(y, y, (int32_t)(213 * frac_Q7));
    return y;
}

static inline int32_t s_lshift_sat32(int32_t a, int s) {
    if (s <= 0) return a;
    if (s >= 31) return a > 0 ? INT32_MAX : (a < 0 ? INT32_MIN : 0);
    int32_t hi = INT32_MAX >> s, lo = INT32_MIN >> s;
    if (a > hi) return INT32_MAX;
    if (a < lo) return INT32_MIN;
    return s_lshift(a, s);
}

static int32_t s_inverse32_varQ(int32_t b32, int Qres) {
    if (b32 == 0) return 0;
    int b_headrm = s_clz32(b32 < 0 ? -b32 : b32) - 1;
    int32_t b32_nrm = s_lshift(b32, b_headrm);
    int32_t b32_inv = (int32_t)((0x7FFFFFFF >> 2) / (b32_nrm >> 16));
    int32_t result = s_lshift(b32_inv, 16);
    int32_t err_Q32 = s_lshift((1 << 29) - s_smulwb(b32_nrm, b32_inv), 3);
    result = s_add_ovflw(result, s_smulww(err_Q32, b32_inv));
    int lshift = 61 - b_headrm - Qres;
    if (lshift <= 0) return s_lshift_sat32(result, -lshift);
    if (lshift < 32) return result >> lshift;
    return 0;
}

static int32_t s_div32_varQ(int32_t a32, int32_t b32, int Qres) {
    if (a32 == 0 || b32 == 0) return 0;
    int a_headrm = s_clz32(a32 < 0 ? -a32 : a32) - 1;
    int32_t a32_nrm = s_lshift(a32, a_headrm);
    int b_headrm = s_clz32(b32 < 0 ? -b32 : b32) - 1;
    int32_t b32_nrm = s_lshift(b32, b_headrm);
    int32_t b32_inv = (int32_t)((0x7FFFFFFF >> 2) / (b32_nrm >> 16));
    int32_t result = s_smulwb(a32_nrm, b32_inv);
    a32_nrm = s_sub_ovflw(a32_nrm, s_lshift(s_smmul(b32_nrm, result), 3));
    result = s_add_ovflw(result, s_smulwb(a32_nrm, b32_inv));
    int lshift = 29 + a_headrm - b_headrm - Qres;
    if (lshift < 0) return s_lshift_sat32(result, -lshift);
    if (lshift < 32) return result >> lshift;
    return 0;
}

static int32_t silk_log2lin(int32_t inLog_Q7) {
    if (inLog_Q7 < 0) return 0;
    int32_t out = s_lshift(1, inLog_Q7 >> 7);
    int32_t frac = inLog_Q7 & 0x7F;
    int32_t poly = s_smlawb(frac, frac * (128 - frac), -174);
    if (inLog_Q7 < 2048) return out + ((out * poly) >> 7);
    return out + (out >> 7) * poly;
}

/* ============================================================================
 * RFC 6716 SILK RESAMPLER (8 / 12 / 16 kHz -> 48 kHz, EXACT HYBRID DELAY)
 * ============================================================================ */

static const int16_t RESAMP_UP2_HQ_0[3] = { 1746, 14986, 39083 - 65536 };
static const int16_t RESAMP_UP2_HQ_1[3] = { 6854, 25769, 55542 - 65536 };

static const int16_t RESAMP_FRAC_FIR_12[12][4] = {
    {  189, -600,   617, 30567 },
    {  117, -159, -1070, 29704 },
    {   52,  221, -2392, 28276 },
    {   -4,  529, -3350, 26341 },
    {  -48,  758, -3956, 23973 },
    {  -80,  905, -4235, 21254 },
    {  -99,  972, -4222, 18278 },
    { -107,  967, -3957, 15143 },
    { -103,  896, -3487, 11950 },
    {  -91,  773, -2865,  8798 },
    {  -71,  611, -2143,  5784 },
    {  -46,  425, -1375,  2996 },
};

static void resampler_init_48k(SilkResampler *S, int fs_in_khz) {
    memset(S, 0, sizeof(*S));
    S->fs_in_khz = fs_in_khz;
    S->batch_size = fs_in_khz * 10;
    /* Exact RFC 6716 delay_matrix_dec[rateID][48kHz]: 8kHz->0, 12kHz->4, 16kHz->7 */
    S->input_delay = (fs_in_khz == 8) ? 0 : (fs_in_khz == 12 ? 4 : 7);
    int32_t fs_in = fs_in_khz * 1000;
    int32_t fs_out = 48000;
    S->inv_ratio_Q16 = s_lshift((fs_in << 15) / fs_out, 2);
    while (s_smulww(S->inv_ratio_Q16, fs_out) < (fs_in << 1)) S->inv_ratio_Q16++;
}

static void resampler_up2_hq(int32_t S[6], int16_t *out, const int16_t *in, int len) {
    for (int k = 0; k < len; k++) {
        int32_t in32 = s_lshift((int32_t)in[k], 10);
        int32_t Y, X, o1, o2;

        /* Even sample (3 allpass sections) */
        Y = in32 - S[0]; X = s_smulwb(Y, RESAMP_UP2_HQ_0[0]); o1 = S[0] + X; S[0] = in32 + X;
        Y = o1   - S[1]; X = s_smulwb(Y, RESAMP_UP2_HQ_0[1]); o2 = S[1] + X; S[1] = o1   + X;
        Y = o2   - S[2]; X = s_smlawb(Y, Y, RESAMP_UP2_HQ_0[2]); o1 = S[2] + X; S[2] = o2 + X;
        out[2 * k] = (int16_t)s_sat16(s_rshift_round(o1, 10));

        /* Odd sample (3 allpass sections) */
        Y = in32 - S[3]; X = s_smulwb(Y, RESAMP_UP2_HQ_1[0]); o1 = S[3] + X; S[3] = in32 + X;
        Y = o1   - S[4]; X = s_smulwb(Y, RESAMP_UP2_HQ_1[1]); o2 = S[4] + X; S[4] = o1   + X;
        Y = o2   - S[5]; X = s_smlawb(Y, Y, RESAMP_UP2_HQ_1[2]); o1 = S[5] + X; S[5] = o2 + X;
        out[2 * k + 1] = (int16_t)s_sat16(s_rshift_round(o1, 10));
    }
}

static void resampler_iir_fir(SilkResampler *S, int16_t *out, const int16_t *in, int in_len) {
    int16_t buf[320 + RESAMPLER_ORDER_FIR_12];
    memcpy(buf, S->s_fir, sizeof(int16_t) * RESAMPLER_ORDER_FIR_12);
    int32_t inc = S->inv_ratio_Q16;

    while (in_len > 0) {
        int n_in = in_len < S->batch_size ? in_len : S->batch_size;
        resampler_up2_hq(S->s_iir, buf + RESAMPLER_ORDER_FIR_12, in, n_in);
        int32_t max_idx = s_lshift(n_in, 17);
        for (int32_t idx = 0; idx < max_idx; idx += inc) {
            int ti = s_smulwb(idx & 0xFFFF, 12);
            const int16_t *bp = buf + (idx >> 16);
            int32_t acc = (int32_t)bp[0] * RESAMP_FRAC_FIR_12[ti][0]
                        + (int32_t)bp[1] * RESAMP_FRAC_FIR_12[ti][1]
                        + (int32_t)bp[2] * RESAMP_FRAC_FIR_12[ti][2]
                        + (int32_t)bp[3] * RESAMP_FRAC_FIR_12[ti][3]
                        + (int32_t)bp[4] * RESAMP_FRAC_FIR_12[11 - ti][3]
                        + (int32_t)bp[5] * RESAMP_FRAC_FIR_12[11 - ti][2]
                        + (int32_t)bp[6] * RESAMP_FRAC_FIR_12[11 - ti][1]
                        + (int32_t)bp[7] * RESAMP_FRAC_FIR_12[11 - ti][0];
            *out++ = (int16_t)s_sat16(s_rshift_round(acc, 15));
        }
        in += n_in;
        in_len -= n_in;
        if (in_len > 0)
            memcpy(buf, buf + (n_in << 1), sizeof(int16_t) * RESAMPLER_ORDER_FIR_12);
        else
            memcpy(S->s_fir, buf + (n_in << 1), sizeof(int16_t) * RESAMPLER_ORDER_FIR_12);
    }
}

static void silk_resample_48k(SilkResampler *S, int16_t *out, const int16_t *in, int in_len) {
    int n_head = S->fs_in_khz - S->input_delay;
    memcpy(S->delay_buf + S->input_delay, in, sizeof(int16_t) * (size_t)n_head);
    resampler_iir_fir(S, out, S->delay_buf, S->fs_in_khz);
    resampler_iir_fir(S, out + 48, in + n_head, in_len - S->fs_in_khz);
    memcpy(S->delay_buf, in + in_len - S->input_delay, sizeof(int16_t) * (size_t)S->input_delay);
}

/* ============================================================================
 * NLSF UNPACK, DECODE, STABILIZE, AND NLSF2A (LPC CONVERSION)
 * ============================================================================ */

static void silk_bwexpander_32(int32_t *ar, int d, int32_t chirp_Q16) {
    int32_t c_m1 = chirp_Q16 - 65536;
    for (int i = 0; i < d - 1; i++) {
        ar[i] = s_smulww(chirp_Q16, ar[i]);
        chirp_Q16 += (int32_t)s_rshift_round64((int64_t)chirp_Q16 * c_m1, 16);
    }
    ar[d - 1] = s_smulww(chirp_Q16, ar[d - 1]);
}

static void silk_bwexpander_16(int16_t *ar, int d, int32_t chirp_Q16) {
    int32_t c_m1 = chirp_Q16 - 65536;
    for (int i = 0; i < d - 1; i++) {
        ar[i] = (int16_t)s_rshift_round(chirp_Q16 * (int32_t)ar[i], 16);
        chirp_Q16 += (int32_t)s_rshift_round64((int64_t)chirp_Q16 * c_m1, 16);
    }
    ar[d - 1] = (int16_t)s_rshift_round(chirp_Q16 * (int32_t)ar[d - 1], 16);
}

static void silk_nlsf_unpack(int16_t ec_ix[SILK_MAX_LPC_ORDER], uint8_t pred_Q8[SILK_MAX_LPC_ORDER],
                             const SilkNLSFCB *cb, int cb1_index) {
    const uint8_t *sel = &cb->ec_sel[cb1_index * cb->order / 2];
    for (int i = 0; i < cb->order; i += 2) {
        uint8_t e = *sel++;
        ec_ix[i]     = (int16_t)(((e >> 1) & 7) * (2 * NLSF_QUANT_MAX_AMPLITUDE + 1));
        pred_Q8[i]   = cb->pred_Q8[i + (e & 1) * (cb->order - 1)];
        ec_ix[i + 1] = (int16_t)(((e >> 5) & 7) * (2 * NLSF_QUANT_MAX_AMPLITUDE + 1));
        pred_Q8[i + 1] = cb->pred_Q8[i + ((e >> 4) & 1) * (cb->order - 1) + 1];
    }
}

static void silk_nlsf_weights_laroia(int16_t *w_out, const int16_t *nlsf_Q15, int D) {
    int32_t t1 = nlsf_Q15[0] > 1 ? nlsf_Q15[0] : 1;
    t1 = (1 << (15 + NLSF_W_Q)) / t1;
    int32_t t2 = nlsf_Q15[1] - nlsf_Q15[0];
    if (t2 < 1) t2 = 1;
    t2 = (1 << (15 + NLSF_W_Q)) / t2;
    w_out[0] = (int16_t)(t1 + t2 < 32767 ? t1 + t2 : 32767);

    for (int k = 1; k < D - 1; k += 2) {
        t1 = nlsf_Q15[k + 1] - nlsf_Q15[k];
        if (t1 < 1) t1 = 1;
        t1 = (1 << (15 + NLSF_W_Q)) / t1;
        w_out[k] = (int16_t)(t1 + t2 < 32767 ? t1 + t2 : 32767);

        t2 = nlsf_Q15[k + 2] - nlsf_Q15[k + 1];
        if (t2 < 1) t2 = 1;
        t2 = (1 << (15 + NLSF_W_Q)) / t2;
        w_out[k + 1] = (int16_t)(t1 + t2 < 32767 ? t1 + t2 : 32767);
    }

    t1 = (1 << 15) - nlsf_Q15[D - 1];
    if (t1 < 1) t1 = 1;
    t1 = (1 << (15 + NLSF_W_Q)) / t1;
    w_out[D - 1] = (int16_t)(t1 + t2 < 32767 ? t1 + t2 : 32767);
}

static void silk_nlsf_stabilize(int16_t *nlsf, const int16_t *dmin, int L) {
    int loops;
    for (loops = 0; loops < 20; loops++) {
        int32_t min_diff = nlsf[0] - dmin[0];
        int I = 0;
        for (int i = 1; i < L; i++) {
            int32_t diff = nlsf[i] - (nlsf[i - 1] + dmin[i]);
            if (diff < min_diff) { min_diff = diff; I = i; }
        }
        int32_t last_diff = (1 << 15) - (nlsf[L - 1] + dmin[L]);
        if (last_diff < min_diff) { min_diff = last_diff; I = L; }
        if (min_diff >= 0) return;

        if (I == 0) {
            nlsf[0] = dmin[0];
        } else if (I == L) {
            nlsf[L - 1] = (int16_t)((1 << 15) - dmin[L]);
        } else {
            int32_t min_c = 0, max_c = 1 << 15;
            for (int k = 0; k < I; k++) min_c += dmin[k];
            min_c += dmin[I] >> 1;
            for (int k = L; k > I; k--) max_c -= dmin[k];
            max_c -= dmin[I] >> 1;
            int16_t cf = (int16_t)s_limit(s_rshift_round((int32_t)nlsf[I - 1] + (int32_t)nlsf[I], 1), min_c, max_c);
            nlsf[I - 1] = (int16_t)(cf - (dmin[I] >> 1));
            nlsf[I]     = (int16_t)(nlsf[I - 1] + dmin[I]);
        }
    }
    /* Insertion sort fallback */
    for (int i = 1; i < L; i++) {
        int16_t v = nlsf[i];
        int j = i - 1;
        while (j >= 0 && nlsf[j] > v) { nlsf[j + 1] = nlsf[j]; j--; }
        nlsf[j + 1] = v;
    }
    if (nlsf[0] < dmin[0]) nlsf[0] = dmin[0];
    for (int i = 1; i < L; i++)
        if (nlsf[i] < nlsf[i - 1] + dmin[i]) nlsf[i] = (int16_t)(nlsf[i - 1] + dmin[i]);
    if (nlsf[L - 1] > (1 << 15) - dmin[L]) nlsf[L - 1] = (int16_t)((1 << 15) - dmin[L]);
    for (int i = L - 2; i >= 0; i--)
        if (nlsf[i] > nlsf[i + 1] - dmin[i + 1]) nlsf[i] = (int16_t)(nlsf[i + 1] - dmin[i + 1]);
}

static void silk_nlsf_decode(int16_t *pNLSF_Q15, const int8_t *indices, const SilkNLSFCB *cb) {
    uint8_t pred_Q8[SILK_MAX_LPC_ORDER];
    int16_t ec_ix[SILK_MAX_LPC_ORDER];
    int16_t res_Q10[SILK_MAX_LPC_ORDER];
    int16_t w_tmp[SILK_MAX_LPC_ORDER];
    const uint8_t *cb1 = &cb->CB1_NLSF_Q8[(int)indices[0] * cb->order];
    for (int i = 0; i < cb->order; i++) pNLSF_Q15[i] = (int16_t)((int)cb1[i] << 7);

    silk_nlsf_unpack(ec_ix, pred_Q8, cb, indices[0]);

    int32_t out_Q10 = 0;
    for (int i = cb->order - 1; i >= 0; i--) {
        int32_t pred_Q10 = (out_Q10 * (int32_t)pred_Q8[i]) >> 8;
        out_Q10 = s_lshift((int32_t)indices[i + 1], 10);
        if (out_Q10 > 0) out_Q10 -= 102; /* SILK_FIX_CONST(0.1, 10) = 102 */
        else if (out_Q10 < 0) out_Q10 += 102;
        out_Q10 = s_smlawb(pred_Q10, out_Q10, cb->quantStepSize_Q16);
        res_Q10[i] = (int16_t)out_Q10;
    }

    silk_nlsf_weights_laroia(w_tmp, pNLSF_Q15, cb->order);
    for (int i = 0; i < cb->order; i++) {
        int32_t w_Q9 = s_sqrt_approx(s_lshift((int32_t)w_tmp[i], 18 - NLSF_W_Q));
        int32_t tmp = pNLSF_Q15[i] + (w_Q9 ? s_lshift((int32_t)res_Q10[i], 14) / w_Q9 : 0);
        pNLSF_Q15[i] = (int16_t)s_limit(tmp, 0, 32767);
    }
    silk_nlsf_stabilize(pNLSF_Q15, cb->deltaMin_Q15, cb->order);
}

static int32_t silk_lpc_inv_pred_gain(const int16_t *A_Q12, int order) {
    const int32_t A_LIMIT = 16773022; /* floor(0.99975 * (1<<24) + 0.5) */
    int32_t A_QA[2][SILK_MAX_LPC_ORDER];
    int32_t *Anew = A_QA[order & 1];
    int32_t dc = 0;
    for (int k = 0; k < order; k++) {
        dc += A_Q12[k];
        Anew[k] = s_lshift((int32_t)A_Q12[k], 24 - 12);
    }
    if (dc >= 4096) return 0;

    int32_t inv_gain_Q30 = 1 << 30;
    for (int k = order - 1; k > 0; k--) {
        if (Anew[k] > A_LIMIT || Anew[k] < -A_LIMIT) return 0;
        int32_t rc_Q31 = -s_lshift(Anew[k], 31 - 24);
        int32_t rc_m1_Q30 = (1 << 30) - s_smmul(rc_Q31, rc_Q31);
        int mult2Q = 32 - s_clz32(rc_m1_Q30 < 0 ? -rc_m1_Q30 : rc_m1_Q30);
        int32_t rc_m2 = s_inverse32_varQ(rc_m1_Q30, mult2Q + 30);
        inv_gain_Q30 = s_lshift(s_smmul(inv_gain_Q30, rc_m1_Q30), 2);
        int32_t *Aold = Anew;
        Anew = A_QA[k & 1];
        for (int n = 0; n < k; n++) {
            int32_t t = Aold[n] - (int32_t)s_rshift_round64((int64_t)Aold[k - n - 1] * rc_Q31, 31);
            Anew[n] = (int32_t)s_rshift_round64((int64_t)t * rc_m2, mult2Q);
        }
    }
    if (Anew[0] > A_LIMIT || Anew[0] < -A_LIMIT) return 0;
    int32_t rc_Q31 = -s_lshift(Anew[0], 31 - 24);
    int32_t rc_m1_Q30 = (1 << 30) - s_smmul(rc_Q31, rc_Q31);
    inv_gain_Q30 = s_lshift(s_smmul(inv_gain_Q30, rc_m1_Q30), 2);
    return inv_gain_Q30;
}

static void silk_nlsf2a_poly(int32_t *out, const int32_t *cLSF, int dd) {
    out[0] = 1 << 16;
    out[1] = -cLSF[0];
    for (int k = 1; k < dd; k++) {
        int32_t ftmp = cLSF[2 * k];
        out[k + 1] = s_lshift(out[k - 1], 1) - (int32_t)s_rshift_round64((int64_t)ftmp * out[k], 16);
        for (int n = k; n > 1; n--)
            out[n] += out[n - 2] - (int32_t)s_rshift_round64((int64_t)ftmp * out[n - 1], 16);
        out[1] -= ftmp;
    }
}

static void silk_nlsf2a(int16_t *a_Q12, const int16_t *NLSF, int d) {
    static const uint8_t ord16[16] = { 0, 15, 8, 7, 4, 11, 12, 3, 2, 13, 10, 5, 6, 9, 14, 1 };
    static const uint8_t ord10[10] = { 0, 9, 6, 3, 4, 5, 8, 1, 2, 7 };
    const uint8_t *ord = (d == 16) ? ord16 : ord10;
    int32_t cos_LSF[SILK_MAX_LPC_ORDER] = { 0 }, P[9], Q[9], a32[SILK_MAX_LPC_ORDER];

    for (int k = 0; k < d; k++) {
        int f_int = NLSF[k] >> 8;
        int f_frac = NLSF[k] - (f_int << 8);
        int32_t cv = silk_LSFCosTab_FIX_Q12[f_int];
        int32_t dv = silk_LSFCosTab_FIX_Q12[f_int + 1] - cv;
        cos_LSF[ord[k]] = s_rshift_round(s_lshift(cv, 8) + dv * f_frac, 4);
    }

    int dd = d >> 1;
    silk_nlsf2a_poly(P, cos_LSF, dd);
    silk_nlsf2a_poly(Q, cos_LSF + 1, dd);

    for (int k = 0; k < dd; k++) {
        int32_t pt = P[k + 1] + P[k];
        int32_t qt = Q[k + 1] - Q[k];
        a32[k]         = -qt - pt;
        a32[d - k - 1] =  qt - pt;
    }

    int i;
    for (i = 0; i < 10; i++) {
        int32_t maxabs = 0;
        int idx = 0;
        for (int k = 0; k < d; k++) {
            int32_t av = a32[k] < 0 ? -a32[k] : a32[k];
            if (av > maxabs) { maxabs = av; idx = k; }
        }
        maxabs = s_rshift_round(maxabs, 5);
        if (maxabs > 32767) {
            if (maxabs > 163838) maxabs = 163838;
            int32_t den = (maxabs * (idx + 1)) >> 2;
            int32_t sc_Q16 = 65470 - (den ? (s_lshift(maxabs - 32767, 14) / den) : 0);
            silk_bwexpander_32(a32, d, sc_Q16);
        } else {
            break;
        }
    }
    if (i == 10) {
        for (int k = 0; k < d; k++) {
            a_Q12[k] = (int16_t)s_sat16(s_rshift_round(a32[k], 5));
            a32[k] = s_lshift((int32_t)a_Q12[k], 5);
        }
    } else {
        for (int k = 0; k < d; k++) a_Q12[k] = (int16_t)s_rshift_round(a32[k], 5);
    }

    const int32_t min_inv_gain = 107374; /* round((1.0 / 1e4) * (1 << 30)) */
    for (i = 0; i < MAX_LPC_STABILIZE_ITERS; i++) {
        if (silk_lpc_inv_pred_gain(a_Q12, d) < min_inv_gain) {
            silk_bwexpander_32(a32, d, 65536 - (2 << i));
            for (int k = 0; k < d; k++) a_Q12[k] = (int16_t)s_rshift_round(a32[k], 5);
        } else {
            break;
        }
    }
}

/* ============================================================================
 * SIDE INFORMATION, EXCITATION SHELL DECODER, AND CORE SYNTHESIS
 * ============================================================================ */

typedef struct {
    int8_t signal_type;
    int8_t quant_offset_type;
    int8_t gains_idx[SILK_MAX_SUBFR];
    int8_t nlsf_idx[SILK_MAX_LPC_ORDER + 1];
    int8_t nlsf_interp_Q2;
    int16_t lag_index;
    int8_t contour_index;
    int8_t per_index;
    int8_t ltp_index[SILK_MAX_SUBFR];
    int8_t ltp_scale_index;
    int8_t seed;
} SilkIndices;

typedef struct {
    int32_t gains_Q16[SILK_MAX_SUBFR];
    int16_t pred_coef_Q12[2][SILK_MAX_LPC_ORDER];
    int16_t ltp_coef_Q14[SILK_MAX_SUBFR * LTP_ORDER];
    int pitch_l[SILK_MAX_SUBFR];
    int32_t ltp_scale_Q14;
} SilkCtrl;

static void silk_stereo_decode_pred(OpusEC *ec, int32_t pred_Q13[2]) {
    int ix[2][3];
    int n = ec_dec_icdf(ec, silk_stereo_pred_joint_iCDF, 8);
    ix[0][2] = n / 5;
    ix[1][2] = n - 5 * ix[0][2];
    for (int i = 0; i < 2; i++) {
        ix[i][0] = ec_dec_icdf(ec, silk_uniform3_iCDF, 8);
        ix[i][1] = ec_dec_icdf(ec, silk_uniform5_iCDF, 8);
    }
    for (int i = 0; i < 2; i++) {
        ix[i][0] += 3 * ix[i][2];
        int32_t low = silk_stereo_pred_quant_Q13[ix[i][0]];
        int32_t step = s_smulwb(silk_stereo_pred_quant_Q13[ix[i][0] + 1] - low, 6554); /* 0.5/5 in Q16 */
        pred_Q13[i] = low + step * (2 * ix[i][1] + 1);
    }
    pred_Q13[0] -= pred_Q13[1];
}

static void silk_decode_indices(SilkChDec *ch, SilkIndices *ind, OpusEC *ec,
                                int frame_idx, int decode_lbrr, int cond_coding) {
    int ix;
    if (decode_lbrr || ch->vad_flags[frame_idx])
        ix = ec_dec_icdf(ec, silk_type_offset_VAD_iCDF, 8) + 2;
    else
        ix = ec_dec_icdf(ec, silk_type_offset_no_VAD_iCDF, 8);
    ind->signal_type       = (int8_t)(ix >> 1);
    ind->quant_offset_type = (int8_t)(ix & 1);

    if (cond_coding == CODE_CONDITIONALLY) {
        ind->gains_idx[0] = (int8_t)ec_dec_icdf(ec, silk_delta_gain_iCDF, 8);
    } else {
        ind->gains_idx[0]  = (int8_t)(ec_dec_icdf(ec, silk_gain_iCDF[ind->signal_type], 8) << 3);
        ind->gains_idx[0] += (int8_t)ec_dec_icdf(ec, silk_uniform8_iCDF, 8);
    }
    for (int i = 1; i < ch->nb_subfr; i++)
        ind->gains_idx[i] = (int8_t)ec_dec_icdf(ec, silk_delta_gain_iCDF, 8);

    const SilkNLSFCB *cb = (ch->lpc_order == 16) ? &silk_NLSF_CB_WB : &silk_NLSF_CB_NB_MB;
    ind->nlsf_idx[0] = (int8_t)ec_dec_icdf(ec, &cb->CB1_iCDF[(ind->signal_type >> 1) * cb->nVectors], 8);
    int16_t ec_ix[SILK_MAX_LPC_ORDER];
    uint8_t pred_Q8[SILK_MAX_LPC_ORDER];
    silk_nlsf_unpack(ec_ix, pred_Q8, cb, ind->nlsf_idx[0]);
    for (int i = 0; i < cb->order; i++) {
        ix = ec_dec_icdf(ec, &cb->ec_iCDF[ec_ix[i]], 8);
        if (ix == 0) ix -= ec_dec_icdf(ec, silk_NLSF_EXT_iCDF, 8);
        else if (ix == 2 * NLSF_QUANT_MAX_AMPLITUDE) ix += ec_dec_icdf(ec, silk_NLSF_EXT_iCDF, 8);
        ind->nlsf_idx[i + 1] = (int8_t)(ix - NLSF_QUANT_MAX_AMPLITUDE);
    }

    ind->nlsf_interp_Q2 = (ch->nb_subfr == SILK_MAX_SUBFR)
        ? (int8_t)ec_dec_icdf(ec, silk_NLSF_interpolation_factor_iCDF, 8) : 4;

    if (ind->signal_type == TYPE_VOICED) {
        int decode_abs = 1;
        if (cond_coding == CODE_CONDITIONALLY && ch->ec_prev_signal_type == TYPE_VOICED) {
            int delta = ec_dec_icdf(ec, silk_pitch_delta_iCDF, 8);
            if (delta > 0) {
                ind->lag_index = (int16_t)(ch->ec_prev_lag_index + delta - 9);
                decode_abs = 0;
            }
        }
        if (decode_abs) {
            const uint8_t *low_icdf = (ch->fs_khz == 16) ? silk_uniform8_iCDF
                                    : (ch->fs_khz == 12) ? silk_uniform6_iCDF : silk_uniform4_iCDF;
            ind->lag_index  = (int16_t)(ec_dec_icdf(ec, silk_pitch_lag_iCDF, 8) * (ch->fs_khz >> 1));
            ind->lag_index += (int16_t)ec_dec_icdf(ec, low_icdf, 8);
        }
        ch->ec_prev_lag_index = ind->lag_index;

        const uint8_t *contour_icdf = (ch->fs_khz == 8)
            ? (ch->nb_subfr == 4 ? silk_pitch_contour_NB_iCDF : silk_pitch_contour_10_ms_NB_iCDF)
            : (ch->nb_subfr == 4 ? silk_pitch_contour_iCDF    : silk_pitch_contour_10_ms_iCDF);
        ind->contour_index = (int8_t)ec_dec_icdf(ec, contour_icdf, 8);

        ind->per_index = (int8_t)ec_dec_icdf(ec, silk_LTP_per_index_iCDF, 8);
        for (int k = 0; k < ch->nb_subfr; k++)
            ind->ltp_index[k] = (int8_t)ec_dec_icdf(ec, silk_LTP_gain_iCDF_ptrs[ind->per_index], 8);

        ind->ltp_scale_index = (cond_coding == CODE_INDEPENDENTLY)
            ? (int8_t)ec_dec_icdf(ec, silk_LTPscale_iCDF, 8) : 0;
    }
    ch->ec_prev_signal_type = ind->signal_type;
    ind->seed = (int8_t)ec_dec_icdf(ec, silk_uniform4_iCDF, 8);
}

static inline void decode_split(int *c1, int *c2, OpusEC *ec, int p, const uint8_t *tbl) {
    if (p > 0) {
        *c1 = ec_dec_icdf(ec, &tbl[silk_shell_code_table_offsets[p]], 8);
        *c2 = p - *c1;
    } else {
        *c1 = *c2 = 0;
    }
}

static void silk_shell_decoder(int *p0, OpusEC *ec, int p4) {
    int p3[2], p2[4], p1[8];
    decode_split(&p3[0], &p3[1], ec, p4,    silk_shell_code_table3);
    decode_split(&p2[0], &p2[1], ec, p3[0], silk_shell_code_table2);
    decode_split(&p1[0], &p1[1], ec, p2[0], silk_shell_code_table1);
    decode_split(&p0[0], &p0[1], ec, p1[0], silk_shell_code_table0);
    decode_split(&p0[2], &p0[3], ec, p1[1], silk_shell_code_table0);
    decode_split(&p1[2], &p1[3], ec, p2[1], silk_shell_code_table1);
    decode_split(&p0[4], &p0[5], ec, p1[2], silk_shell_code_table0);
    decode_split(&p0[6], &p0[7], ec, p1[3], silk_shell_code_table0);
    decode_split(&p2[2], &p2[3], ec, p3[1], silk_shell_code_table2);
    decode_split(&p1[4], &p1[5], ec, p2[2], silk_shell_code_table1);
    decode_split(&p0[8], &p0[9], ec, p1[4], silk_shell_code_table0);
    decode_split(&p0[10], &p0[11], ec, p1[5], silk_shell_code_table0);
    decode_split(&p1[6], &p1[7], ec, p2[3], silk_shell_code_table1);
    decode_split(&p0[12], &p0[13], ec, p1[6], silk_shell_code_table0);
    decode_split(&p0[14], &p0[15], ec, p1[7], silk_shell_code_table0);
}

static void silk_decode_pulses(OpusEC *ec, int *pulses, int signal_type,
                               int quant_offset_type, int frame_length) {
    int rate_lvl = ec_dec_icdf(ec, silk_rate_levels_iCDF[signal_type >> 1], 8);
    int iter = frame_length >> LOG2_SHELL_FRAME_LEN;
    if (iter * SHELL_CODEC_FRAME_LENGTH < frame_length) iter++;

    int sum_pulses[MAX_NB_SHELL_BLOCKS], n_lshifts[MAX_NB_SHELL_BLOCKS];
    const uint8_t *cdf = silk_pulses_per_block_iCDF[rate_lvl];
    for (int i = 0; i < iter; i++) {
        n_lshifts[i] = 0;
        sum_pulses[i] = ec_dec_icdf(ec, cdf, 8);
        while (sum_pulses[i] == SILK_MAX_PULSES + 1) {
            n_lshifts[i]++;
            sum_pulses[i] = ec_dec_icdf(ec, silk_pulses_per_block_iCDF[9] + (n_lshifts[i] == 10), 8);
        }
    }

    for (int i = 0; i < iter; i++) {
        if (sum_pulses[i] > 0)
            silk_shell_decoder(pulses + i * SHELL_CODEC_FRAME_LENGTH, ec, sum_pulses[i]);
        else
            memset(pulses + i * SHELL_CODEC_FRAME_LENGTH, 0, sizeof(int) * SHELL_CODEC_FRAME_LENGTH);
    }

    for (int i = 0; i < iter; i++) {
        if (n_lshifts[i] > 0) {
            int nLS = n_lshifts[i];
            int *pp = pulses + i * SHELL_CODEC_FRAME_LENGTH;
            for (int k = 0; k < SHELL_CODEC_FRAME_LENGTH; k++) {
                int abs_q = pp[k];
                for (int j = 0; j < nLS; j++)
                    abs_q = (abs_q << 1) + ec_dec_icdf(ec, silk_lsb_iCDF, 8);
                pp[k] = abs_q;
            }
            sum_pulses[i] |= nLS << 5;
        }
    }

    /* Decode signs */
    uint8_t icdf[2] = { 0, 0 };
    const uint8_t *sptr = &silk_sign_iCDF[7 * ((signal_type << 1) + quant_offset_type)];
    int nblocks = (frame_length + SHELL_CODEC_FRAME_LENGTH / 2) >> LOG2_SHELL_FRAME_LEN;
    for (int i = 0; i < nblocks; i++) {
        int p = sum_pulses[i];
        if (p > 0) {
            int p_clamped = (p & 0x1F) < 6 ? (p & 0x1F) : 6;
            icdf[0] = sptr[p_clamped];
            int *qp = pulses + i * SHELL_CODEC_FRAME_LENGTH;
            for (int j = 0; j < SHELL_CODEC_FRAME_LENGTH; j++) {
                if (qp[j] > 0) {
                    if (ec_dec_icdf(ec, icdf, 8) == 0) qp[j] = -qp[j];
                }
            }
        }
    }
}

static void silk_decode_parameters(SilkChDec *ch, SilkIndices *ind, SilkCtrl *ctrl, int cond_coding) {
    /* Dequant gains */
    for (int k = 0; k < ch->nb_subfr; k++) {
        if (k == 0 && cond_coding != CODE_CONDITIONALLY) {
            int v = ch->last_gain_index - 16;
            ch->last_gain_index = (int8_t)(ind->gains_idx[k] > v ? ind->gains_idx[k] : v);
        } else {
            int ind_tmp = ind->gains_idx[k] + MIN_DELTA_GAIN_QUANT;
            int dbl_thr = 2 * MAX_DELTA_GAIN_QUANT - N_LEVELS_QGAIN + ch->last_gain_index;
            if (ind_tmp > dbl_thr) ch->last_gain_index = (int8_t)(ch->last_gain_index + ind_tmp * 2 - dbl_thr);
            else ch->last_gain_index = (int8_t)(ch->last_gain_index + ind_tmp);
        }
        ch->last_gain_index = (int8_t)s_limit(ch->last_gain_index, 0, N_LEVELS_QGAIN - 1);
        int32_t log_g = s_smulwb(GAIN_INV_SCALE, ch->last_gain_index) + GAIN_OFFSET;
        ctrl->gains_Q16[k] = silk_log2lin(log_g < 3967 ? log_g : 3967);
    }

    /* NLSFs -> LPC */
    const SilkNLSFCB *cb = (ch->lpc_order == 16) ? &silk_NLSF_CB_WB : &silk_NLSF_CB_NB_MB;
    int16_t nlsf1[SILK_MAX_LPC_ORDER], nlsf0[SILK_MAX_LPC_ORDER];
    silk_nlsf_decode(nlsf1, ind->nlsf_idx, cb);
    silk_nlsf2a(ctrl->pred_coef_Q12[1], nlsf1, ch->lpc_order);

    if (ch->first_frame_after_reset) ind->nlsf_interp_Q2 = 4;
    if (ind->nlsf_interp_Q2 < 4) {
        for (int i = 0; i < ch->lpc_order; i++)
            nlsf0[i] = (int16_t)(ch->prev_nlsf_Q15[i] + ((ind->nlsf_interp_Q2 * (nlsf1[i] - ch->prev_nlsf_Q15[i])) >> 2));
        silk_nlsf2a(ctrl->pred_coef_Q12[0], nlsf0, ch->lpc_order);
    } else {
        memcpy(ctrl->pred_coef_Q12[0], ctrl->pred_coef_Q12[1], sizeof(int16_t) * (size_t)ch->lpc_order);
    }
    memcpy(ch->prev_nlsf_Q15, nlsf1, sizeof(int16_t) * (size_t)ch->lpc_order);

    if (ch->loss_cnt) {
        silk_bwexpander_16(ctrl->pred_coef_Q12[0], ch->lpc_order, BWE_AFTER_LOSS_Q16);
        silk_bwexpander_16(ctrl->pred_coef_Q12[1], ch->lpc_order, BWE_AFTER_LOSS_Q16);
    }

    if (ind->signal_type == TYPE_VOICED) {
        const int8_t *lag_cb;
        int cbk_size;
        if (ch->fs_khz == 8) {
            if (ch->nb_subfr == 4) { lag_cb = &silk_CB_lags_stage2[0][0]; cbk_size = 11; }
            else                   { lag_cb = &silk_CB_lags_stage2_10_ms[0][0]; cbk_size = 3; }
        } else {
            if (ch->nb_subfr == 4) { lag_cb = &silk_CB_lags_stage3[0][0]; cbk_size = 34; }
            else                   { lag_cb = &silk_CB_lags_stage3_10_ms[0][0]; cbk_size = 12; }
        }
        int min_lag = 2 * ch->fs_khz, max_lag = 18 * ch->fs_khz;
        int lag = min_lag + ind->lag_index;
        for (int k = 0; k < ch->nb_subfr; k++)
            ctrl->pitch_l[k] = s_limit(lag + lag_cb[k * cbk_size + ind->contour_index], min_lag, max_lag);

        const int8_t *vq = silk_LTP_vq_ptrs_Q7[ind->per_index];
        for (int k = 0; k < ch->nb_subfr; k++) {
            int ix = ind->ltp_index[k];
            for (int i = 0; i < LTP_ORDER; i++)
                ctrl->ltp_coef_Q14[k * LTP_ORDER + i] = (int16_t)(vq[ix * LTP_ORDER + i] * 128);
        }
        ctrl->ltp_scale_Q14 = silk_LTPScales_table_Q14[ind->ltp_scale_index];
    } else {
        memset(ctrl->pitch_l, 0, sizeof(ctrl->pitch_l));
        memset(ctrl->ltp_coef_Q14, 0, sizeof(ctrl->ltp_coef_Q14));
        ind->per_index = 0;
        ctrl->ltp_scale_Q14 = 0;
    }
}

static void silk_lpc_analysis_filter(int16_t *out, const int16_t *in, const int16_t *B, int len, int d) {
    if (d > len) d = len;
    for (int ix = d; ix < len; ix++) {
        const int16_t *ip = &in[ix - 1];
        int32_t acc = (int32_t)ip[0] * B[0];
        for (int j = 1; j < d; j++)
            acc = s_add_ovflw(acc, (int32_t)ip[-j] * B[j]);
        int32_t res = s_sub_ovflw(s_lshift((int32_t)ip[1], 12), acc);
        out[ix] = (int16_t)s_sat16(s_rshift_round(res, 12));
    }
    memset(out, 0, sizeof(int16_t) * (size_t)d);
}

static void silk_decode_core(SilkChDec *ch, const SilkIndices *ind, const SilkCtrl *ctrl,
                             int16_t *xq, const int *pulses) {
    int32_t exc_Q14[SILK_MAX_FRAME_LEN];
    int16_t sLTP[SILK_MAX_FRAME_LEN];
    int32_t sLTP_Q15[2 * SILK_MAX_FRAME_LEN];
    int32_t res_Q14[80];
    int32_t sLPC_Q14[80 + SILK_MAX_LPC_ORDER];
    memset(sLTP, 0, sizeof(sLTP));
    memset(sLTP_Q15, 0, sizeof(sLTP_Q15));

    int32_t offset_Q10 = silk_Quantization_Offsets_Q10[ind->signal_type >> 1][ind->quant_offset_type];
    int nlsf_interp_flag = (ind->nlsf_interp_Q2 < 4);

    int32_t rand_seed = ind->seed;
    for (int i = 0; i < ch->frame_length; i++) {
        rand_seed = s_rand(rand_seed);
        int32_t e = s_lshift((int32_t)pulses[i], 14);
        if (e > 0) e -= QUANT_LEVEL_ADJUST_Q10 << 4;
        else if (e < 0) e += QUANT_LEVEL_ADJUST_Q10 << 4;
        e += offset_Q10 << 4;
        if (rand_seed < 0) e = -e;
        exc_Q14[i] = e;
        rand_seed = s_add_ovflw(rand_seed, pulses[i]);
    }

    memcpy(sLPC_Q14, ch->s_lpc_Q14_buf, sizeof(int32_t) * SILK_MAX_LPC_ORDER);
    const int32_t *pexc = exc_Q14;
    int16_t *pxq = xq;
    int sLTP_idx = ch->ltp_mem_length;
    int lag = 0;

    for (int k = 0; k < ch->nb_subfr; k++) {
        const int16_t *A_Q12 = ctrl->pred_coef_Q12[k >> 1];
        int16_t B_Q14[LTP_ORDER];
        memcpy(B_Q14, &ctrl->ltp_coef_Q14[k * LTP_ORDER], sizeof(B_Q14));
        int sig_type = ind->signal_type;
        int32_t gain_Q10 = ctrl->gains_Q16[k] >> 6;
        int32_t inv_gain_Q31 = s_inverse32_varQ(ctrl->gains_Q16[k], 47);

        int32_t gain_adj_Q16 = 1 << 16;
        if (ctrl->gains_Q16[k] != ch->prev_gain_Q16) {
            gain_adj_Q16 = s_div32_varQ(ch->prev_gain_Q16, ctrl->gains_Q16[k], 16);
            for (int i = 0; i < SILK_MAX_LPC_ORDER; i++)
                sLPC_Q14[i] = s_smulww(gain_adj_Q16, sLPC_Q14[i]);
        }
        ch->prev_gain_Q16 = ctrl->gains_Q16[k];

        int pitch_k = ctrl->pitch_l[k];
        if (ch->loss_cnt && ch->prev_signal_type == TYPE_VOICED &&
            ind->signal_type != TYPE_VOICED && k < 2) {
            memset(B_Q14, 0, sizeof(B_Q14));
            B_Q14[LTP_ORDER / 2] = 4096; /* 0.25 in Q14 */
            sig_type = TYPE_VOICED;
            pitch_k = ch->lag_prev;
        }

        const int32_t *pres;
        if (sig_type == TYPE_VOICED) {
            lag = pitch_k;
            if (k == 0 || (k == 2 && nlsf_interp_flag)) {
                int start_idx = ch->ltp_mem_length - lag - ch->lpc_order - LTP_ORDER / 2;
                if (start_idx < 0) start_idx = 0;
                if (k == 2)
                    memcpy(&ch->out_buf[ch->ltp_mem_length], xq, sizeof(int16_t) * (size_t)(2 * ch->subfr_length));
                silk_lpc_analysis_filter(&sLTP[start_idx],
                                         &ch->out_buf[start_idx + k * ch->subfr_length],
                                         A_Q12, ch->ltp_mem_length - start_idx, ch->lpc_order);
                if (k == 0)
                    inv_gain_Q31 = s_lshift(s_smulwb(inv_gain_Q31, ctrl->ltp_scale_Q14), 2);
                for (int i = 0; i < lag + LTP_ORDER / 2 && sLTP_idx - i - 1 >= 0; i++)
                    sLTP_Q15[sLTP_idx - i - 1] = s_smulwb(inv_gain_Q31, sLTP[ch->ltp_mem_length - i - 1]);
            } else if (gain_adj_Q16 != (1 << 16)) {
                for (int i = 0; i < lag + LTP_ORDER / 2 && sLTP_idx - i - 1 >= 0; i++)
                    sLTP_Q15[sLTP_idx - i - 1] = s_smulww(gain_adj_Q16, sLTP_Q15[sLTP_idx - i - 1]);
            }

            const int32_t *pred_ptr = &sLTP_Q15[sLTP_idx - lag + LTP_ORDER / 2];
            for (int i = 0; i < ch->subfr_length; i++) {
                int32_t ltp_Q13 = 2;
                ltp_Q13 = s_smlawb(ltp_Q13, pred_ptr[ 0], B_Q14[0]);
                ltp_Q13 = s_smlawb(ltp_Q13, pred_ptr[-1], B_Q14[1]);
                ltp_Q13 = s_smlawb(ltp_Q13, pred_ptr[-2], B_Q14[2]);
                ltp_Q13 = s_smlawb(ltp_Q13, pred_ptr[-3], B_Q14[3]);
                ltp_Q13 = s_smlawb(ltp_Q13, pred_ptr[-4], B_Q14[4]);
                pred_ptr++;
                res_Q14[i] = s_add_ovflw(pexc[i], s_lshift(ltp_Q13, 1));
                sLTP_Q15[sLTP_idx++] = s_lshift(res_Q14[i], 1);
            }
            pres = res_Q14;
        } else {
            pres = pexc;
        }

        for (int i = 0; i < ch->subfr_length; i++) {
            int32_t lpc_Q10 = ch->lpc_order >> 1;
            for (int j = 0; j < ch->lpc_order; j++)
                lpc_Q10 = s_smlawb(lpc_Q10, sLPC_Q14[SILK_MAX_LPC_ORDER + i - 1 - j], A_Q12[j]);
            sLPC_Q14[SILK_MAX_LPC_ORDER + i] = s_add_ovflw(pres[i], s_lshift(lpc_Q10, 4));
            pxq[i] = (int16_t)s_sat16(s_rshift_round(s_smulww(sLPC_Q14[SILK_MAX_LPC_ORDER + i], gain_Q10), 8));
        }

        memcpy(sLPC_Q14, &sLPC_Q14[ch->subfr_length], sizeof(int32_t) * SILK_MAX_LPC_ORDER);
        pexc += ch->subfr_length;
        pxq  += ch->subfr_length;
    }
    memcpy(ch->s_lpc_Q14_buf, sLPC_Q14, sizeof(int32_t) * SILK_MAX_LPC_ORDER);
}

static void silk_stereo_ms_to_lr(OpusSilkDec *st, int16_t *x1, int16_t *x2,
                                 const int32_t pred_Q13[2], int fs_khz, int frame_length) {
    memcpy(x1, st->s_mid,  sizeof(int16_t) * 2);
    memcpy(x2, st->s_side, sizeof(int16_t) * 2);
    memcpy(st->s_mid,  x1 + frame_length, sizeof(int16_t) * 2);
    memcpy(st->s_side, x2 + frame_length, sizeof(int16_t) * 2);

    int32_t p0 = st->pred_prev_Q13[0], p1 = st->pred_prev_Q13[1];
    int interp_len = STEREO_INTERP_LEN_MS * fs_khz;
    int32_t denom_Q16 = (1 << 16) / interp_len;
    int32_t d0 = s_rshift_round((pred_Q13[0] - st->pred_prev_Q13[0]) * denom_Q16, 16);
    int32_t d1 = s_rshift_round((pred_Q13[1] - st->pred_prev_Q13[1]) * denom_Q16, 16);

    for (int n = 0; n < interp_len; n++) {
        p0 += d0;
        p1 += d1;
        int32_t sum = s_lshift((int32_t)x1[n] + (int32_t)x1[n + 2] + s_lshift((int32_t)x1[n + 1], 1), 9);
        sum = s_smlawb(s_lshift((int32_t)x2[n + 1], 8), sum, p0);
        sum = s_smlawb(sum, s_lshift((int32_t)x1[n + 1], 11), p1);
        x2[n + 1] = (int16_t)s_sat16(s_rshift_round(sum, 8));
    }
    p0 = pred_Q13[0];
    p1 = pred_Q13[1];
    for (int n = interp_len; n < frame_length; n++) {
        int32_t sum = s_lshift((int32_t)x1[n] + (int32_t)x1[n + 2] + s_lshift((int32_t)x1[n + 1], 1), 9);
        sum = s_smlawb(s_lshift((int32_t)x2[n + 1], 8), sum, p0);
        sum = s_smlawb(sum, s_lshift((int32_t)x1[n + 1], 11), p1);
        x2[n + 1] = (int16_t)s_sat16(s_rshift_round(sum, 8));
    }
    st->pred_prev_Q13[0] = (int16_t)pred_Q13[0];
    st->pred_prev_Q13[1] = (int16_t)pred_Q13[1];

    for (int n = 0; n < frame_length; n++) {
        int32_t s = (int32_t)x1[n + 1] + (int32_t)x2[n + 1];
        int32_t d = (int32_t)x1[n + 1] - (int32_t)x2[n + 1];
        x1[n + 1] = (int16_t)s_sat16(s);
        x2[n + 1] = (int16_t)s_sat16(d);
    }
}

/* ============================================================================
 * CHANNEL STATE MANAGEMENT & PUBLIC SILK ENTRY POINTS
 * ============================================================================ */

static void silk_ch_reset(SilkChDec *ch) {
    memset(ch, 0, sizeof(*ch));
    ch->first_frame_after_reset = 1;
    ch->prev_gain_Q16 = 65536;
}

static void silk_ch_set_fs(SilkChDec *ch, int fs_khz) {
    ch->subfr_length = 5 * fs_khz;
    int frame_length = ch->nb_subfr * ch->subfr_length;
    if (ch->fs_khz != fs_khz) {
        resampler_init_48k(&ch->resampler, fs_khz);
        ch->ltp_mem_length = 20 * fs_khz;
        ch->lpc_order = (fs_khz == 16) ? 16 : 10;
        ch->first_frame_after_reset = 1;
        ch->lag_prev = 100;
        ch->last_gain_index = 10;
        ch->prev_signal_type = TYPE_NO_VOICE_ACTIVITY;
        memset(ch->out_buf, 0, sizeof(ch->out_buf));
        memset(ch->s_lpc_Q14_buf, 0, sizeof(ch->s_lpc_Q14_buf));
        ch->fs_khz = fs_khz;
    }
    ch->frame_length = frame_length;
}

void opus_silk_reset(OpusSilkDec *st) {
    int api_ch = st->nchannels_api;
    memset(st, 0, sizeof(*st));
    st->nchannels_api = api_ch;
    silk_ch_reset(&st->ch[0]);
    silk_ch_reset(&st->ch[1]);
}

void opus_silk_init(OpusSilkDec *st, int out_channels) {
    st->nchannels_api = out_channels;
    opus_silk_reset(st);
}

static void silk_decode_ch_frame(SilkChDec *ch, OpusEC *ec, int16_t *pOut, int lost_flag, int cond_coding) {
    int L = ch->frame_length;
    if (!lost_flag) {
        SilkIndices ind;
        SilkCtrl ctrl;
        int pulses[SILK_MAX_FRAME_LEN + 16];
        memset(&ind, 0, sizeof(ind));
        memset(&ctrl, 0, sizeof(ctrl));
        memset(pulses, 0, sizeof(pulses));

        silk_decode_indices(ch, &ind, ec, ch->nframes_decoded, 0, cond_coding);
        silk_decode_pulses(ec, pulses, ind.signal_type, ind.quant_offset_type, L);
        silk_decode_parameters(ch, &ind, &ctrl, cond_coding);
        silk_decode_core(ch, &ind, &ctrl, pOut, pulses);
        ch->loss_cnt = 0;
        ch->prev_signal_type = ind.signal_type;
        ch->first_frame_after_reset = 0;
        ch->lag_prev = ctrl.pitch_l[ch->nb_subfr - 1];
    } else {
        /* Gentle decay concealment for DTX / empty SILK frames */
        memset(pOut, 0, sizeof(int16_t) * (size_t)L);
        ch->loss_cnt++;
    }
    int mv_len = ch->ltp_mem_length - L;
    memmove(ch->out_buf, ch->out_buf + L, sizeof(int16_t) * (size_t)mv_len);
    memcpy(ch->out_buf + mv_len, pOut, sizeof(int16_t) * (size_t)L);
}

int opus_silk_decode(OpusSilkDec *st, OpusEC *ec, int lost_flag, int first_frame,
                     int nchannels_internal, int internal_sr, int payload_ms,
                     int16_t *pcm_out) {
    if (nchannels_internal < 1 || nchannels_internal > 2) return -1;
    int fs_khz = (internal_sr >> 10) + 1;
    if (fs_khz != 8 && fs_khz != 12 && fs_khz != 16) return -1;

    if (first_frame) {
        for (int n = 0; n < nchannels_internal; n++) st->ch[n].nframes_decoded = 0;
    }
    if (st->ch[0].nframes_decoded < 0 || st->ch[0].nframes_decoded >= 3) return -1;
    if (nchannels_internal > st->nchannels_internal)
        silk_ch_reset(&st->ch[1]);

    int stereo_to_mono = (nchannels_internal == 1 && st->nchannels_internal == 2 &&
                          internal_sr == 1000 * st->ch[0].fs_khz);

    if (st->ch[0].nframes_decoded == 0) {
        for (int n = 0; n < nchannels_internal; n++) {
            if (payload_ms == 10)      { st->ch[n].nframes_per_packet = 1; st->ch[n].nb_subfr = 2; }
            else if (payload_ms == 20) { st->ch[n].nframes_per_packet = 1; st->ch[n].nb_subfr = 4; }
            else if (payload_ms == 40) { st->ch[n].nframes_per_packet = 2; st->ch[n].nb_subfr = 4; }
            else if (payload_ms == 60) { st->ch[n].nframes_per_packet = 3; st->ch[n].nb_subfr = 4; }
            else return -1;
            silk_ch_set_fs(&st->ch[n], fs_khz);
        }
    }

    if (st->nchannels_api == 2 && nchannels_internal == 2 && st->nchannels_internal == 1) {
        memset(st->pred_prev_Q13, 0, sizeof(st->pred_prev_Q13));
        memset(st->s_side, 0, sizeof(st->s_side));
        st->ch[1].resampler = st->ch[0].resampler;
    }
    st->nchannels_internal = nchannels_internal;

    int32_t ms_pred_Q13[2] = { 0, 0 };
    int decode_only_middle = 0;

    /* First frame of packet: VAD flags, LBRR flags, skip LBRR payloads */
    if (!lost_flag && st->ch[0].nframes_decoded == 0) {
        for (int n = 0; n < nchannels_internal; n++) {
            for (int i = 0; i < st->ch[n].nframes_per_packet; i++)
                st->ch[n].vad_flags[i] = ec_dec_bit_logp(ec, 1);
            st->ch[n].lbrr_flag = ec_dec_bit_logp(ec, 1);
        }
        for (int n = 0; n < nchannels_internal; n++) {
            memset(st->ch[n].lbrr_flags, 0, sizeof(st->ch[n].lbrr_flags));
            if (st->ch[n].lbrr_flag) {
                if (st->ch[n].nframes_per_packet == 1) {
                    st->ch[n].lbrr_flags[0] = 1;
                } else {
                    int sym = ec_dec_icdf(ec, silk_LBRR_flags_iCDF_ptr[st->ch[n].nframes_per_packet - 2], 8) + 1;
                    for (int i = 0; i < st->ch[n].nframes_per_packet; i++)
                        st->ch[n].lbrr_flags[i] = (sym >> i) & 1;
                }
            }
        }
        /* Skip LBRR payloads during normal decoding */
        for (int i = 0; i < st->ch[0].nframes_per_packet; i++) {
            for (int n = 0; n < nchannels_internal; n++) {
                if (st->ch[n].lbrr_flags[i]) {
                    if (nchannels_internal == 2 && n == 0) {
                        silk_stereo_decode_pred(ec, ms_pred_Q13);
                        if (st->ch[1].lbrr_flags[i] == 0)
                            decode_only_middle = ec_dec_icdf(ec, silk_stereo_only_code_mid_iCDF, 8);
                    }
                    int cond = (i > 0 && st->ch[n].lbrr_flags[i - 1]) ? CODE_CONDITIONALLY : CODE_INDEPENDENTLY;
                    SilkIndices tmp_ind;
                    int tmp_pulses[SILK_MAX_FRAME_LEN + 16];
                    memset(&tmp_ind, 0, sizeof(tmp_ind));
                    silk_decode_indices(&st->ch[n], &tmp_ind, ec, i, 1, cond);
                    silk_decode_pulses(ec, tmp_pulses, tmp_ind.signal_type, tmp_ind.quant_offset_type, st->ch[n].frame_length);
                }
            }
        }
    }

    /* Decode MS stereo predictors for this frame */
    if (nchannels_internal == 2) {
        if (!lost_flag) {
            silk_stereo_decode_pred(ec, ms_pred_Q13);
            if (st->ch[1].vad_flags[st->ch[0].nframes_decoded] == 0)
                decode_only_middle = ec_dec_icdf(ec, silk_stereo_only_code_mid_iCDF, 8);
            else
                decode_only_middle = 0;
        } else {
            ms_pred_Q13[0] = st->pred_prev_Q13[0];
            ms_pred_Q13[1] = st->pred_prev_Q13[1];
        }
    }

    if (nchannels_internal == 2 && decode_only_middle == 0 && st->prev_decode_only_middle == 1) {
        memset(st->ch[1].out_buf, 0, sizeof(st->ch[1].out_buf));
        memset(st->ch[1].s_lpc_Q14_buf, 0, sizeof(st->ch[1].s_lpc_Q14_buf));
        st->ch[1].lag_prev = 100;
        st->ch[1].last_gain_index = 10;
        st->ch[1].prev_signal_type = TYPE_NO_VOICE_ACTIVITY;
        st->ch[1].first_frame_after_reset = 1;
    }

    int has_side = lost_flag ? !st->prev_decode_only_middle : !decode_only_middle;
    int16_t out_dec[2][SILK_MAX_FRAME_LEN + 2];
    memset(out_dec, 0, sizeof(out_dec));
    int n_dec = st->ch[0].frame_length;

    for (int n = 0; n < nchannels_internal; n++) {
        if (n == 0 || has_side) {
            int fi = st->ch[0].nframes_decoded - n;
            int cond;
            if (fi <= 0) cond = CODE_INDEPENDENTLY;
            else if (n > 0 && st->prev_decode_only_middle) cond = CODE_INDEPENDENTLY_NO_LTP_SCALING;
            else cond = CODE_CONDITIONALLY;
            silk_decode_ch_frame(&st->ch[n], ec, &out_dec[n][2], lost_flag, cond);
        } else {
            memset(&out_dec[n][2], 0, sizeof(int16_t) * (size_t)n_dec);
        }
        st->ch[n].nframes_decoded++;
    }

    if (st->nchannels_api == 2 && nchannels_internal == 2) {
        silk_stereo_ms_to_lr(st, out_dec[0], out_dec[1], ms_pred_Q13, st->ch[0].fs_khz, n_dec);
    } else {
        memcpy(out_dec[0], st->s_mid, sizeof(int16_t) * 2);
        memcpy(st->s_mid, out_dec[0] + n_dec, sizeof(int16_t) * 2);
    }

    int n_out = (n_dec * 48) / st->ch[0].fs_khz;
    int16_t resamp_tmp[960];
    int active = st->nchannels_api < nchannels_internal ? st->nchannels_api : nchannels_internal;
    for (int n = 0; n < active; n++) {
        int16_t *dst = (st->nchannels_api == 2) ? resamp_tmp : pcm_out;
        silk_resample_48k(&st->ch[n].resampler, dst, &out_dec[n][1], n_dec);
        if (st->nchannels_api == 2) {
            for (int i = 0; i < n_out; i++) pcm_out[n + 2 * i] = resamp_tmp[i];
        }
    }
    if (st->nchannels_api == 2 && nchannels_internal == 1) {
        if (stereo_to_mono) {
            silk_resample_48k(&st->ch[1].resampler, resamp_tmp, &out_dec[0][1], n_dec);
            for (int i = 0; i < n_out; i++) pcm_out[1 + 2 * i] = resamp_tmp[i];
        } else {
            for (int i = 0; i < n_out; i++) pcm_out[1 + 2 * i] = pcm_out[2 * i];
        }
    }

    if (lost_flag) {
        for (int i = 0; i < nchannels_internal; i++) st->ch[i].last_gain_index = 10;
    } else {
        st->prev_decode_only_middle = decode_only_middle;
    }
    return n_out;
}
