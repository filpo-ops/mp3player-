/* RFC 6716 Section 4.3: CELT decoder (48 kHz, float DSP).
 * Implements coarse/fine/final energy, bit allocation, PVQ (CWRS), stereo
 * split/merge/intensity/dual, spreading rotations, Hadamard TF transforms,
 * anti-collapse, mixed-radix IMDCT (120/240/480/960), comb postfilter, and
 * de-emphasis. */
#include "opus_ec.h"

#define BITRES                  3
#define MAX_PSEUDO              40
#define LOG_MAX_PSEUDO          6
#define MAX_PULSES              128
#define MAX_FINE_BITS           8
#define FINE_OFFSET             21
#define QTHETA_OFFSET           4
#define QTHETA_OFFSET_TWOPHASE  16
#define BITALLOC_SIZE           11
#define ALLOC_STEPS             6

#define SPREAD_NONE             0
#define SPREAD_LIGHT            1
#define SPREAD_NORMAL           2
#define SPREAD_AGGRESSIVE       3

#define CELT_EPSILON            1e-15f
#define CELT_SIG_SCALE          32768.0f

#define FRAC_MUL16(a, b) ((16384 + ((int32_t)(int16_t)(a) * (int16_t)(b))) >> 15)

static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }

/* ============================================================================
 * RFC 6716 NORMATIVE CELT TABLES
 * ============================================================================ */

static const int16_t EBAND5MS[CELT_NB_BANDS + 1] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 14, 16, 20, 24, 28, 34, 40, 48, 60, 78, 100
};

static const int16_t LOGN400[CELT_NB_BANDS] = {
    0, 0, 0, 0, 0, 0, 0, 0, 8, 8, 8, 8, 16, 16, 16, 21, 21, 24, 29, 34, 36
};

static const uint8_t BAND_ALLOCATION[BITALLOC_SIZE * CELT_NB_BANDS] = {
      0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
     90,  80,  75,  69,  63,  56,  49,  40,  34,  29,  20,  18,  10,   0,   0,   0,   0,   0,   0,   0,   0,
    110, 100,  90,  84,  78,  71,  65,  58,  51,  45,  39,  32,  26,  20,  12,   0,   0,   0,   0,   0,   0,
    118, 110, 103,  93,  86,  80,  75,  70,  65,  59,  53,  47,  40,  31,  23,  15,   4,   0,   0,   0,   0,
    126, 119, 112, 104,  95,  89,  83,  78,  72,  66,  60,  54,  47,  39,  32,  25,  17,  12,   1,   0,   0,
    134, 127, 120, 114, 103,  97,  91,  85,  78,  72,  66,  60,  54,  47,  41,  35,  29,  23,  16,  10,   1,
    144, 137, 130, 124, 113, 107, 101,  95,  88,  82,  76,  70,  64,  57,  51,  45,  39,  33,  26,  15,   1,
    152, 145, 138, 132, 123, 117, 111, 105,  98,  92,  86,  80,  74,  67,  61,  55,  49,  43,  36,  20,   1,
    162, 155, 148, 142, 133, 127, 121, 115, 108, 102,  96,  90,  84,  77,  71,  65,  59,  53,  46,  30,   1,
    172, 165, 158, 152, 143, 137, 131, 125, 118, 112, 106, 100,  94,  87,  81,  75,  69,  63,  56,  45,  20,
    200, 200, 200, 200, 200, 200, 200, 200, 198, 193, 188, 183, 178, 173, 168, 163, 158, 153, 148, 129, 104,
};

static const float EMEANS[CELT_NB_BANDS] = {
    6.437500f, 6.250000f, 5.750000f, 5.312500f, 5.062500f,
    4.812500f, 4.500000f, 4.375000f, 4.875000f, 4.687500f,
    4.562500f, 4.437500f, 4.875000f, 4.625000f, 4.312500f,
    4.500000f, 4.375000f, 4.625000f, 4.750000f, 4.437500f,
    3.750000f
};

static const float PRED_COEF[4] = {
    29440.0f / 32768.0f, 26112.0f / 32768.0f, 21248.0f / 32768.0f, 16384.0f / 32768.0f
};
static const float BETA_COEF[4] = {
    30147.0f / 32768.0f, 22282.0f / 32768.0f, 12124.0f / 32768.0f,  6554.0f / 32768.0f
};
static const float BETA_INTRA = 4915.0f / 32768.0f;

static const uint8_t E_PROB_MODEL[4][2][42] = {
    { /* LM=0 (120 samples) */
        {  72,127, 65,129, 66,128, 65,128, 64,128, 62,128, 64,128,
           64,128, 92, 78, 92, 79, 92, 78, 90, 79,116, 41,115, 40,
          114, 40,132, 26,132, 26,145, 17,161, 12,176, 10,177, 11 },
        {  24,179, 48,138, 54,135, 54,132, 53,134, 56,133, 55,132,
           55,132, 61,114, 70, 96, 74, 88, 75, 88, 87, 74, 89, 66,
           91, 67,100, 59,108, 50,120, 40,122, 37, 97, 43, 78, 50 }
    },
    { /* LM=1 (240 samples) */
        {  83, 78, 84, 81, 88, 75, 86, 74, 87, 71, 90, 73, 93, 74,
           93, 74,109, 40,114, 36,117, 34,117, 34,143, 17,145, 18,
          146, 19,162, 12,165, 10,178,  7,189,  6,190,  8,177,  9 },
        {  23,178, 54,115, 63,102, 66, 98, 69, 99, 74, 89, 71, 91,
           73, 91, 78, 89, 86, 80, 92, 66, 93, 64,102, 59,103, 60,
          104, 60,117, 52,123, 44,138, 35,133, 31, 97, 38, 77, 45 }
    },
    { /* LM=2 (480 samples) */
        {  61, 90, 93, 60,105, 42,107, 41,110, 45,116, 38,113, 38,
          112, 38,124, 26,132, 27,136, 19,140, 20,155, 14,159, 16,
          158, 18,170, 13,177, 10,187,  8,192,  6,175,  9,159, 10 },
        {  21,178, 59,110, 71, 86, 75, 85, 84, 83, 91, 66, 88, 73,
           87, 72, 92, 75, 98, 72,105, 58,107, 54,115, 52,114, 55,
          112, 56,129, 51,132, 40,150, 33,140, 29, 98, 35, 77, 42 }
    },
    { /* LM=3 (960 samples) */
        {  42,121, 96, 66,108, 43,111, 40,117, 44,123, 32,120, 36,
          119, 33,127, 33,134, 34,139, 21,147, 23,152, 20,158, 25,
          154, 26,166, 21,173, 16,184, 13,184, 10,150, 13,139, 15 },
        {  22,178, 63,114, 74, 82, 84, 83, 92, 82,103, 62, 96, 72,
           96, 67,101, 73,107, 72,113, 55,118, 52,125, 52,118, 52,
          117, 55,135, 49,137, 39,157, 32,145, 29, 97, 33, 77, 40 }
    }
};

static const uint8_t SMALL_ENERGY_ICDF[3] = { 2, 1, 0 };
static const uint8_t TAPSET_ICDF[3]       = { 2, 1, 0 };
static const uint8_t SPREAD_ICDF[4]       = { 25, 23, 2, 0 };
static const uint8_t TRIM_ICDF[11]        = { 126, 124, 119, 109, 87, 41, 19, 9, 4, 2, 0 };

static const uint8_t LOG2_FRAC_TABLE[24] = {
    0, 8, 13, 16, 19, 21, 23, 24, 26, 27, 28, 29, 30, 31, 32,
    32, 33, 34, 34, 35, 36, 36, 37, 37
};

static const int8_t TF_SELECT_TABLE[4][8] = {
    { 0, -1, 0, -1,  0, -1, 0, -1 },
    { 0, -1, 0, -2,  1,  0, 1, -1 },
    { 0, -2, 0, -3,  2,  0, 1, -1 },
    { 0, -2, 0, -3,  3,  0, 1, -1 }
};

/* ============================================================================
 * ONE-TIME STATIC TABLES: PULSE CACHE, WINDOW, IMDCT TWIDDLES
 * ============================================================================ */

static pthread_once_t g_celt_once = PTHREAD_ONCE_INIT;
static int16_t  g_cache_index[5 * CELT_NB_BANDS];
static uint8_t  g_cache_bits[512];
static uint8_t  g_cache_caps[4 * 2 * CELT_NB_BANDS];
static float    g_window[CELT_OVERLAP];
static float    g_mdct_trig[481];        /* cos(2*pi*i / 1920), i = 0..480 */
static float    g_dft15_re[15][15];      /* 15-pt unscaled IDFT matrix */
static float    g_dft15_im[15][15];
static float    g_fft_tw_re[4][480];     /* twiddles for mixed-radix 15 * 2^k */
static float    g_fft_tw_im[4][480];

static inline int get_pulses(int i) {
    return i < 8 ? i : (8 + (i & 7)) << ((i >> 3) - 1);
}

static int fits_in32(int n, int k) {
    static const int16_t maxN[15] = {
        32767, 32767, 32767, 1476, 283, 109, 60, 40, 29, 24, 20, 18, 16, 14, 13
    };
    static const int16_t maxK[15] = {
        32767, 32767, 32767, 32767, 1172, 238, 95, 53, 36, 27, 22, 18, 16, 15, 13
    };
    if (n >= 14) return k < 14 && n <= maxN[k];
    return k <= maxK[n];
}

static int log2_frac(uint32_t val, int frac) {
    int l = opus_ilog(val);
    if (val & (val - 1U)) {
        if (l > 16)
            val = (val >> (l - 16)) + (((val & ((1U << (l - 16)) - 1U)) + (1U << (l - 16)) - 1U) >> (l - 16));
        else
            val <<= (16 - l);
        l = (l - 1) << frac;
        do {
            int b = (int)(val >> 16);
            l += b << frac;
            val = (val + (uint32_t)b) >> b;
            val = (val * val + 0x7FFFU) >> 15;
        } while (frac-- > 0);
        return l + (val > 0x8000U);
    }
    return (l - 1) << frac;
}

static inline void unext(uint32_t *ui, unsigned len, uint32_t ui0) {
    for (unsigned j = 1; j < len; j++) {
        uint32_t ui1 = ui[j] + ui[j - 1] + ui0;
        ui[j - 1] = ui0;
        ui0 = ui1;
    }
    ui[len - 1] = ui0;
}

static inline void uprev(uint32_t *ui, unsigned n, uint32_t ui0) {
    for (unsigned j = 1; j < n; j++) {
        uint32_t ui1 = ui[j] - ui[j - 1] - ui0;
        ui[j - 1] = ui0;
        ui0 = ui1;
    }
    ui[n - 1] = ui0;
}

static uint32_t ncwrs_urow(unsigned n, unsigned k, uint32_t *u) {
    unsigned len = k + 2;
    u[0] = 0;
    u[1] = 1;
    for (unsigned j = 2; j < len; j++) u[j] = (j << 1) - 1U;
    for (unsigned i = 2; i < n; i++) unext(u + 1, k + 1, 1);
    return u[k] + u[k + 1];
}

static void get_required_bits(int16_t *bits, int n, int maxk, int frac) {
    bits[0] = 0;
    if (n == 1) {
        for (int k = 1; k <= maxk; k++) bits[k] = (int16_t)(1 << frac);
    } else {
        uint32_t u[MAX_PULSES + 2];
        ncwrs_urow((unsigned)n, (unsigned)maxk, u);
        for (int k = 1; k <= maxk; k++)
            bits[k] = (int16_t)log2_frac(u[k] + u[k + 1], frac);
    }
}

static void celt_tables_init(void) {
    /* 1. Pulse cache (exact RFC 6716 compute_pulse_cache for 48kHz, LM=3) */
    int curr = 0, nb_entries = 0;
    int entryN[105], entryK[105], entryI[105];
    for (int i = 0; i <= 4; i++) {
        for (int j = 0; j < CELT_NB_BANDS; j++) {
            int N = ((EBAND5MS[j + 1] - EBAND5MS[j]) << i) >> 1;
            g_cache_index[i * CELT_NB_BANDS + j] = -1;
            for (int k = 0; k <= i; k++) {
                for (int n = 0; n < CELT_NB_BANDS && (k != i || n < j); n++) {
                    if (N == (((EBAND5MS[n + 1] - EBAND5MS[n]) << k) >> 1)) {
                        g_cache_index[i * CELT_NB_BANDS + j] = g_cache_index[k * CELT_NB_BANDS + n];
                        goto found_dup;
                    }
                }
            }
        found_dup:
            if (g_cache_index[i * CELT_NB_BANDS + j] == -1 && N != 0) {
                int K = 0;
                while (fits_in32(N, get_pulses(K + 1)) && K < MAX_PSEUDO) K++;
                entryN[nb_entries] = N;
                entryK[nb_entries] = K;
                entryI[nb_entries] = curr;
                g_cache_index[i * CELT_NB_BANDS + j] = (int16_t)curr;
                curr += K + 1;
                nb_entries++;
            }
        }
    }
    for (int i = 0; i < nb_entries; i++) {
        uint8_t *ptr = g_cache_bits + entryI[i];
        int16_t tmp[MAX_PULSES + 1];
        get_required_bits(tmp, entryN[i], get_pulses(entryK[i]), BITRES);
        for (int j = 1; j <= entryK[i]; j++) ptr[j] = (uint8_t)(tmp[get_pulses(j)] - 1);
        ptr[0] = (uint8_t)entryK[i];
    }
    uint8_t *cap = g_cache_caps;
    for (int i = 0; i <= 3; i++) {
        for (int C = 1; C <= 2; C++) {
            for (int j = 0; j < CELT_NB_BANDS; j++) {
                int N0 = EBAND5MS[j + 1] - EBAND5MS[j];
                int max_bits;
                if ((N0 << i) == 1) {
                    max_bits = (C * (1 + MAX_FINE_BITS)) << BITRES;
                } else {
                    int LM0 = 0;
                    if (N0 > 2) { N0 >>= 1; LM0--; }
                    else if (N0 <= 1) { LM0 = imin(i, 1); N0 <<= LM0; }
                    const uint8_t *pcache = g_cache_bits + g_cache_index[(LM0 + 1) * CELT_NB_BANDS + j];
                    max_bits = pcache[pcache[0]] + 1;
                    int N = N0;
                    for (int k = 0; k < i - LM0; k++) {
                        max_bits <<= 1;
                        int offset = ((LOGN400[j] + (LM0 + k) * (1 << BITRES)) >> 1) - QTHETA_OFFSET;
                        int32_t num = 459 * ((2 * N - 1) * offset + max_bits);
                        int32_t den = ((int32_t)(2 * N - 1) << 9) - 459;
                        int qb = imin((num + (den >> 1)) / den, 57);
                        max_bits += qb;
                        N <<= 1;
                    }
                    if (C == 2) {
                        max_bits <<= 1;
                        int offset = ((LOGN400[j] + (i << BITRES)) >> 1) - (N == 2 ? QTHETA_OFFSET_TWOPHASE : QTHETA_OFFSET);
                        int ndof = 2 * N - 1 - (N == 2);
                        int32_t num = (N == 2 ? 512 : 487) * (max_bits + ndof * offset);
                        int32_t den = ((int32_t)ndof << 9) - (N == 2 ? 512 : 487);
                        int qb = imin((num + (den >> 1)) / den, (N == 2 ? 64 : 61));
                        max_bits += qb;
                    }
                    int ndof = C * N + ((C == 2 && N > 2) ? 1 : 0);
                    int offset = ((LOGN400[j] + (i << BITRES)) >> 1) - FINE_OFFSET;
                    if (N == 2) offset += (1 << BITRES) >> 2;
                    int32_t num = max_bits + ndof * offset;
                    int32_t den = (ndof - 1) << BITRES;
                    int qb = imin((num + (den >> 1)) / den, MAX_FINE_BITS);
                    max_bits += (C * qb) << BITRES;
                }
                max_bits = (4 * max_bits / (C * ((EBAND5MS[j + 1] - EBAND5MS[j]) << i))) - 64;
                *cap++ = (uint8_t)max_bits;
            }
        }
    }

    /* 2. Sine-squared overlap window (120 samples) */
    for (int i = 0; i < CELT_OVERLAP; i++) {
        double s = sin(0.5 * M_PI * (i + 0.5) / CELT_OVERLAP);
        g_window[i] = (float)sin(0.5 * M_PI * s * s);
    }

    /* 3. MDCT twiddles and mixed-radix IDFT (15 * 2^k) tables */
    for (int i = 0; i <= 480; i++)
        g_mdct_trig[i] = (float)cos(2.0 * M_PI * i / 1920.0);

    for (int k = 0; k < 15; k++) {
        for (int n = 0; n < 15; n++) {
            double ang = 2.0 * M_PI * (k * n % 15) / 15.0;
            g_dft15_re[k][n] = (float)cos(ang);
            g_dft15_im[k][n] = (float)sin(ang);
        }
    }
    for (int lm = 0; lm < 4; lm++) {
        int N4 = 60 << lm; /* 60, 120, 240, 480 */
        for (int i = 0; i < N4; i++) {
            double ang = 2.0 * M_PI * i / N4;
            g_fft_tw_re[lm][i] = (float)cos(ang);
            g_fft_tw_im[lm][i] = (float)sin(ang);
        }
    }
}

const float *opus_celt_window(void) {
    pthread_once(&g_celt_once, celt_tables_init);
    return g_window;
}

/* ============================================================================
 * MIXED-RADIX UNSCALED IFFT (N4 = 15 * 2^(lm+2): 60, 120, 240, 480) + IMDCT
 * ============================================================================ */

static void idft_pow2(float *re, float *im, int n) {
    /* Bit-reversal */
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float tr = re[i]; re[i] = re[j]; re[j] = tr;
            float ti = im[i]; im[i] = im[j]; im[j] = ti;
        }
    }
    /* Cooley-Tukey unscaled IDFT: exp(+2*pi*j*k/len) */
    for (int len = 2; len <= n; len <<= 1) {
        double ang = 2.0 * M_PI / len;
        float wlen_r = (float)cos(ang), wlen_i = (float)sin(ang);
        for (int i = 0; i < n; i += len) {
            float wr = 1.0f, wi = 0.0f;
            int half = len >> 1;
            for (int j = 0; j < half; j++) {
                float ur = re[i + j], ui = im[i + j];
                float vr = re[i + j + half] * wr - im[i + j + half] * wi;
                float vi = re[i + j + half] * wi + im[i + j + half] * wr;
                re[i + j] = ur + vr;
                im[i + j] = ui + vi;
                re[i + j + half] = ur - vr;
                im[i + j + half] = ui - vi;
                float nwr = wr * wlen_r - wi * wlen_i;
                wi = wr * wlen_i + wi * wlen_r;
                wr = nwr;
            }
        }
    }
}

/* Unscaled inverse complex DFT of length N4 = 15 * M2 (M2 = 4, 8, 16, 32) */
static void celt_ifft(int lm, const float *in_re, const float *in_im, float *out_re, float *out_im) {
    int M2 = 4 << lm;
    int N4 = 15 * M2;
    float tmp_re[480], tmp_im[480];

    /* 15 length-M2 IDFTs on strided inputs in[n1 + 15*n2] */
    for (int n1 = 0; n1 < 15; n1++) {
        float sub_re[32], sub_im[32];
        for (int n2 = 0; n2 < M2; n2++) {
            sub_re[n2] = in_re[n1 + 15 * n2];
            sub_im[n2] = in_im[n1 + 15 * n2];
        }
        idft_pow2(sub_re, sub_im, M2);
        for (int k2 = 0; k2 < M2; k2++) {
            int tw = (n1 * k2) % N4;
            float wr = g_fft_tw_re[lm][tw], wi = g_fft_tw_im[lm][tw];
            tmp_re[n1 * M2 + k2] = sub_re[k2] * wr - sub_im[k2] * wi;
            tmp_im[n1 * M2 + k2] = sub_re[k2] * wi + sub_im[k2] * wr;
        }
    }

    /* M2 length-15 IDFTs */
    for (int k2 = 0; k2 < M2; k2++) {
        for (int k1 = 0; k1 < 15; k1++) {
            float sr = 0.0f, si = 0.0f;
            for (int n1 = 0; n1 < 15; n1++) {
                float tr = tmp_re[n1 * M2 + k2], ti = tmp_im[n1 * M2 + k2];
                float wr = g_dft15_re[k1][n1], wi = g_dft15_im[k1][n1];
                sr += tr * wr - ti * wi;
                si += tr * wi + ti * wr;
            }
            out_re[k2 + M2 * k1] = sr;
            out_im[k2 + M2 * k1] = si;
        }
    }
}

/* Exact RFC 6716 clt_mdct_backward (float) */
static void celt_imdct(const float *in, float *out, int lm, int stride) {
    int shift = 3 - lm;
    int N = 1920 >> shift;
    int N2 = N >> 1;
    int N4 = N >> 2;
    float sine = (float)(2.0 * M_PI * 0.125 / N);
    float f2_re[480], f2_im[480], f_re[480], f_im[480], buf[960];

    const float *xp1 = in;
    const float *xp2 = in + stride * (N2 - 1);
    for (int i = 0; i < N4; i++) {
        float c = g_mdct_trig[i << shift], s = g_mdct_trig[(N4 - i) << shift];
        float yr = -(*xp2) * c + (*xp1) * s;
        float yi = -(*xp2) * s - (*xp1) * c;
        f2_re[i] = yr - yi * sine;
        f2_im[i] = yi + yr * sine;
        xp1 += 2 * stride;
        xp2 -= 2 * stride;
    }

    celt_ifft(lm, f2_re, f2_im, f_re, f_im);

    for (int i = 0; i < N4; i++) {
        float c = g_mdct_trig[i << shift], s = g_mdct_trig[(N4 - i) << shift];
        float yr = f_re[i] * c - f_im[i] * s;
        float yi = f_im[i] * c + f_re[i] * s;
        f_re[i] = yr - yi * sine;
        f_im[i] = yi + yr * sine;
    }

    /* De-shuffle */
    for (int i = 0; i < N4; i++) {
        buf[2 * i]     = -f_re[i];
        buf[2 * i + 1] =  f_im[N4 - 1 - i];
    }

    /* Mirror + window + overlap-add into out[0 .. N2 + CELT_OVERLAP - 1] */
    int off = (N2 - CELT_OVERLAP) >> 1;
    {
        const float *fp1 = buf + N4 - 1;
        float *xp = out + (N2 - 1 - off);
        float *yp = out + (N4 - CELT_OVERLAP / 2 - off);
        const float *wp1 = g_window;
        const float *wp2 = g_window + CELT_OVERLAP - 1;
        int i;
        for (i = 0; i < N4 - CELT_OVERLAP / 2; i++) *xp-- = *fp1--;
        for (; i < N4; i++) {
            float x1 = *fp1--;
            *yp++ += -(*wp1++) * x1;
            *xp-- +=  (*wp2--) * x1;
        }
    }
    {
        const float *fp2 = buf + N4;
        float *xp = out + (N2 - off);
        float *yp = out + (N - 1 - (N4 - CELT_OVERLAP / 2) - off);
        const float *wp1 = g_window;
        const float *wp2 = g_window + CELT_OVERLAP - 1;
        int i;
        for (i = 0; i < N4 - CELT_OVERLAP / 2; i++) *xp++ = *fp2++;
        for (; i < N4; i++) {
            float x2 = *fp2++;
            *yp-- = (*wp1++) * x2;
            *xp++ = (*wp2--) * x2;
        }
    }
}

static void compute_inv_mdcts(int short_blocks, const float *X, float *out_mem[2],
                              float *overlap_mem[2], int C, int LM) {
    int N = 120 << LM;
    float x[960 + CELT_OVERLAP];
    for (int c = 0; c < C; c++) {
        int N2 = short_blocks ? 120 : N;
        int B = short_blocks ? short_blocks : 1;
        int lm_blk = short_blocks ? 0 : LM;
        memset(x, 0, sizeof(float) * CELT_OVERLAP);
        for (int b = 0; b < B; b++)
            celt_imdct(&X[b + c * N2 * B], x + N2 * b, lm_blk, B);
        for (int j = 0; j < CELT_OVERLAP; j++) out_mem[c][j] = x[j] + overlap_mem[c][j];
        for (int j = CELT_OVERLAP; j < N; j++) out_mem[c][j] = x[j];
        for (int j = 0; j < CELT_OVERLAP; j++) overlap_mem[c][j] = x[N + j];
    }
}

/* ============================================================================
 * BIT-EXACT HELPERS (COS, LOG2TAN, ISQRT32, PULSE CACHE)
 * ============================================================================ */

static int16_t bitexact_cos(int16_t x) {
    int32_t tmp = (4096 + ((int32_t)x * x)) >> 13;
    int16_t x2 = (int16_t)tmp;
    x2 = (int16_t)((32767 - x2) + FRAC_MUL16(x2, (-7651 + FRAC_MUL16(x2, (8277 + FRAC_MUL16(-626, x2))))));
    return (int16_t)(1 + x2);
}

static int bitexact_log2tan(int isin, int icos) {
    int lc = opus_ilog((uint32_t)icos);
    int ls = opus_ilog((uint32_t)isin);
    icos <<= (15 - lc);
    isin <<= (15 - ls);
    return (ls - lc) * (1 << 11)
         + FRAC_MUL16(isin, FRAC_MUL16(isin, -2597) + 7932)
         - FRAC_MUL16(icos, FRAC_MUL16(icos, -2597) + 7932);
}

static uint32_t isqrt32(uint32_t val) {
    uint32_t g = 0;
    int bshift = (opus_ilog(val) - 1) >> 1;
    uint32_t b = 1U << bshift;
    do {
        uint32_t t = (((g << 1) + b) << bshift);
        if (t <= val) { g += b; val -= t; }
        b >>= 1;
        bshift--;
    } while (bshift >= 0);
    return g;
}

static int bits2pulses(int band, int LM, int bits) {
    const uint8_t *cache = g_cache_bits + g_cache_index[(LM + 1) * CELT_NB_BANDS + band];
    int lo = 0, hi = cache[0];
    bits--;
    for (int i = 0; i < LOG_MAX_PSEUDO; i++) {
        int mid = (lo + hi + 1) >> 1;
        if (cache[mid] >= bits) hi = mid;
        else lo = mid;
    }
    return (bits - (lo == 0 ? -1 : cache[lo]) <= cache[hi] - bits) ? lo : hi;
}

static int pulses2bits(int band, int LM, int pulses) {
    const uint8_t *cache = g_cache_bits + g_cache_index[(LM + 1) * CELT_NB_BANDS + band];
    return pulses == 0 ? 0 : cache[pulses] + 1;
}

/* ============================================================================
 * PVQ (CWRS) & SPREADING ROTATIONS & HADAMARD
 * ============================================================================ */

static void cwrsi(int n, int k, uint32_t idx, int *y, uint32_t *u) {
    int j = 0;
    do {
        uint32_t p = u[k + 1];
        int s = -(idx >= p);
        idx -= p & (uint32_t)s;
        int k0 = k;
        uint32_t q = u[k];
        if (q > idx) {
            do p = u[--k]; while (p > idx);
        } else {
            p = q;
        }
        idx -= p;
        int v = k0 - k;
        y[j] = (v + s) ^ s;
        uprev(u, (unsigned)(k + 2), 0);
    } while (++j < n - 1);
    int s = -(int)idx;
    y[j] = (k + s) ^ s;
}

static void decode_pulses(int *y, int n, int k, OpusEC *ec) {
    uint32_t u[MAX_PULSES + 2];
    uint32_t nc = ncwrs_urow((unsigned)n, (unsigned)k, u);
    uint32_t idx = ec_dec_uint(ec, nc);
    cwrsi(n, k, idx, y, u);
}

static void exp_rotation1(float *X, int len, int stride, float c, float s) {
    float *xp = X;
    for (int i = 0; i < len - stride; i++) {
        float x1 = xp[0], x2 = xp[stride];
        xp[stride] = c * x2 + s * x1;
        *xp++      = c * x1 - s * x2;
    }
    xp = &X[len - 2 * stride - 1];
    for (int i = len - 2 * stride - 1; i >= 0; i--) {
        float x1 = xp[0], x2 = xp[stride];
        xp[stride] = c * x2 + s * x1;
        *xp--      = c * x1 - s * x2;
    }
}

static void exp_rotation(float *X, int len, int dir, int stride, int K, int spread) {
    static const int SPREAD_FACTOR[3] = { 15, 10, 5 };
    if (2 * K >= len || spread == SPREAD_NONE) return;
    int factor = SPREAD_FACTOR[spread - 1];
    float gain = (float)len / (float)(len + factor * K);
    float theta = 0.5f * gain * gain;
    float c = cosf((float)(0.5 * M_PI) * theta);
    float s = cosf((float)(0.5 * M_PI) * (1.0f - theta));
    int stride2 = 0;
    if (len >= 8 * stride) {
        stride2 = 1;
        while ((stride2 * stride2 + stride2) * stride + (stride >> 2) < len)
            stride2++;
    }
    len /= stride;
    for (int i = 0; i < stride; i++) {
        if (dir < 0) {
            if (stride2) exp_rotation1(X + i * len, len, stride2, s, c);
            exp_rotation1(X + i * len, len, 1, c, s);
        } else {
            exp_rotation1(X + i * len, len, 1, c, -s);
            if (stride2) exp_rotation1(X + i * len, len, stride2, s, -c);
        }
    }
}

static void renormalise_vector(float *X, int N, float gain) {
    float E = CELT_EPSILON;
    for (int i = 0; i < N; i++) E += X[i] * X[i];
    float g = gain / sqrtf(E);
    for (int i = 0; i < N; i++) X[i] *= g;
}

static unsigned extract_collapse_mask(const int *iy, int N, int B) {
    if (B <= 1) return 1;
    int N0 = N / B;
    unsigned mask = 0;
    for (int i = 0; i < B; i++)
        for (int j = 0; j < N0; j++)
            mask |= (unsigned)(iy[i * N0 + j] != 0) << i;
    return mask;
}

static unsigned alg_unquant(float *X, int N, int K, int spread, int B, OpusEC *ec, float gain) {
    int iy[176];
    decode_pulses(iy, N, K, ec);
    float Ryy = 0.0f;
    for (int i = 0; i < N; i++) Ryy += (float)iy[i] * (float)iy[i];
    float g = Ryy > 0.0f ? gain / sqrtf(Ryy) : 0.0f;
    for (int i = 0; i < N; i++) X[i] = g * (float)iy[i];
    exp_rotation(X, N, -1, B, K, spread);
    return extract_collapse_mask(iy, N, B);
}

static const int ORDERY_TABLE[] = {
     1,  0,
     3,  0,  2,  1,
     7,  0,  4,  3,  6,  1,  5,  2,
    15,  0,  8,  7, 12,  3, 11,  4, 14,  1,  9,  6, 13,  2, 10,  5
};

static void deinterleave_hadamard(float *X, int N0, int stride, int hadamard) {
    float tmp[176];
    int N = N0 * stride;
    if (hadamard) {
        const int *ordery = ORDERY_TABLE + stride - 2;
        for (int i = 0; i < stride; i++)
            for (int j = 0; j < N0; j++)
                tmp[ordery[i] * N0 + j] = X[j * stride + i];
    } else {
        for (int i = 0; i < stride; i++)
            for (int j = 0; j < N0; j++)
                tmp[i * N0 + j] = X[j * stride + i];
    }
    memcpy(X, tmp, sizeof(float) * (size_t)N);
}

static void interleave_hadamard(float *X, int N0, int stride, int hadamard) {
    float tmp[176];
    int N = N0 * stride;
    if (hadamard) {
        const int *ordery = ORDERY_TABLE + stride - 2;
        for (int i = 0; i < stride; i++)
            for (int j = 0; j < N0; j++)
                tmp[j * stride + i] = X[ordery[i] * N0 + j];
    } else {
        for (int i = 0; i < stride; i++)
            for (int j = 0; j < N0; j++)
                tmp[j * stride + i] = X[i * N0 + j];
    }
    memcpy(X, tmp, sizeof(float) * (size_t)N);
}

static void haar1(float *X, int N0, int stride) {
    N0 >>= 1;
    const float k = 0.70710678f;
    for (int i = 0; i < stride; i++) {
        for (int j = 0; j < N0; j++) {
            float t1 = k * X[stride * 2 * j + i];
            float t2 = k * X[stride * (2 * j + 1) + i];
            X[stride * 2 * j + i]       = t1 + t2;
            X[stride * (2 * j + 1) + i] = t1 - t2;
        }
    }
}

static void stereo_merge(float *X, float *Y, float mid, int N) {
    float xp = 0.0f, side = 0.0f;
    for (int j = 0; j < N; j++) {
        xp += X[j] * Y[j];
        side += Y[j] * Y[j];
    }
    xp *= mid;
    float El = mid * mid + side - 2.0f * xp;
    float Er = mid * mid + side + 2.0f * xp;
    if (Er < 6e-4f || El < 6e-4f) {
        memcpy(Y, X, sizeof(float) * (size_t)N);
        return;
    }
    float lgain = 1.0f / sqrtf(El);
    float rgain = 1.0f / sqrtf(Er);
    for (int j = 0; j < N; j++) {
        float l = mid * X[j], r = Y[j];
        X[j] = lgain * (l - r);
        Y[j] = rgain * (l + r);
    }
}

static int compute_qn(int N, int b, int offset, int pulse_cap, int stereo) {
    static const int16_t exp2_table8[8] = {
        16384, 17866, 19483, 21247, 23170, 25267, 27554, 30048
    };
    int N2 = 2 * N - 1 - (stereo && N == 2);
    int qb = imin(b - pulse_cap - (4 << BITRES), (b + N2 * offset) / N2);
    qb = imin(8 << BITRES, qb);
    if (qb < (1 << (BITRES - 1))) return 1;
    int qn = exp2_table8[qb & 7] >> (14 - (qb >> BITRES));
    return ((qn + 1) >> 1) << 1;
}

/* ============================================================================
 * ENERGY, ALLOCATION, AND BAND DECODING
 * ============================================================================ */

static void unquant_coarse_energy(int start, int end, float old_ebands[2][CELT_NB_BANDS],
                                  int intra, OpusEC *ec, int C, int LM) {
    const uint8_t *prob = E_PROB_MODEL[LM][intra];
    float prev[2] = { 0.0f, 0.0f };
    float coef = intra ? 0.0f : PRED_COEF[LM];
    float beta = intra ? BETA_INTRA : BETA_COEF[LM];
    int32_t budget = (int32_t)ec->storage * 8;

    for (int i = start; i < end; i++) {
        for (int c = 0; c < C; c++) {
            int32_t tell = ec_tell(ec);
            int qi;
            if (budget - tell >= 15) {
                int pi = 2 * imin(i, 20);
                qi = ec_laplace_decode(ec, (unsigned)prob[pi] << 7, prob[pi + 1] << 6);
            } else if (budget - tell >= 2) {
                qi = ec_dec_icdf(ec, SMALL_ENERGY_ICDF, 2);
                qi = (qi >> 1) ^ -(qi & 1);
            } else if (budget - tell >= 1) {
                qi = -ec_dec_bit_logp(ec, 1);
            } else {
                qi = -1;
            }
            float q = (float)qi;
            if (old_ebands[c][i] < -9.0f) old_ebands[c][i] = -9.0f;
            old_ebands[c][i] = coef * old_ebands[c][i] + prev[c] + q;
            prev[c] = prev[c] + q - beta * q;
        }
    }
}

static void unquant_fine_energy(int start, int end, float old_ebands[2][CELT_NB_BANDS],
                                const int *fine_quant, OpusEC *ec, int C) {
    for (int i = start; i < end; i++) {
        if (fine_quant[i] <= 0) continue;
        for (int c = 0; c < C; c++) {
            int q2 = (int)ec_dec_bits(ec, (unsigned)fine_quant[i]);
            float offset = (q2 + 0.5f) * (float)(1 << (14 - fine_quant[i])) * (1.0f / 16384.0f) - 0.5f;
            old_ebands[c][i] += offset;
        }
    }
}

static void unquant_energy_finalise(int start, int end, float old_ebands[2][CELT_NB_BANDS],
                                    const int *fine_quant, const int *fine_priority,
                                    int bits_left, OpusEC *ec, int C) {
    for (int prio = 0; prio < 2; prio++) {
        for (int i = start; i < end && bits_left >= C; i++) {
            if (fine_quant[i] >= MAX_FINE_BITS || fine_priority[i] != prio) continue;
            for (int c = 0; c < C; c++) {
                int q2 = (int)ec_dec_bits(ec, 1);
                float offset = (q2 - 0.5f) * (float)(1 << (14 - fine_quant[i] - 1)) * (1.0f / 16384.0f);
                old_ebands[c][i] += offset;
                bits_left--;
            }
        }
    }
}

static void log2_amp(int start, int end, float bandE[2][CELT_NB_BANDS],
                     const float old_ebands[2][CELT_NB_BANDS], int C) {
    for (int c = 0; c < C; c++) {
        for (int i = 0; i < start; i++) bandE[c][i] = 0.0f;
        for (int i = start; i < end; i++) bandE[c][i] = exp2f(old_ebands[c][i] + EMEANS[i]);
        for (int i = end; i < CELT_NB_BANDS; i++) bandE[c][i] = 0.0f;
    }
}

static void tf_decode(int start, int end, int is_transient, int *tf_res, int LM, OpusEC *ec) {
    uint32_t budget = ec->storage * 8U;
    uint32_t tell = (uint32_t)ec_tell(ec);
    int logp = is_transient ? 2 : 4;
    int tf_select_rsv = (LM > 0 && tell + (uint32_t)logp + 1U <= budget) ? 1 : 0;
    budget -= (uint32_t)tf_select_rsv;
    int tf_changed = 0, curr = 0;
    for (int i = start; i < end; i++) {
        if (tell + (uint32_t)logp <= budget) {
            curr ^= ec_dec_bit_logp(ec, (unsigned)logp);
            tell = (uint32_t)ec_tell(ec);
            tf_changed |= curr;
        }
        tf_res[i] = curr;
        logp = is_transient ? 4 : 5;
    }
    int tf_select = 0;
    if (tf_select_rsv &&
        TF_SELECT_TABLE[LM][4 * is_transient + 0 + tf_changed] !=
        TF_SELECT_TABLE[LM][4 * is_transient + 2 + tf_changed]) {
        tf_select = ec_dec_bit_logp(ec, 1);
    }
    for (int i = start; i < end; i++)
        tf_res[i] = TF_SELECT_TABLE[LM][4 * is_transient + 2 * tf_select + tf_res[i]];
}

static int compute_allocation(int start, int end, const int *offsets, const int *cap,
                              int alloc_trim, int *intensity, int *dual_stereo,
                              int32_t total, int32_t *out_balance, int *pulses,
                              int *ebits, int *fine_priority, int C, int LM, OpusEC *ec) {
    total = imax(total, 0);
    int skip_start = start;
    int skip_rsv = total >= (1 << BITRES) ? (1 << BITRES) : 0;
    total -= skip_rsv;
    int intensity_rsv = 0, dual_stereo_rsv = 0;
    if (C == 2) {
        intensity_rsv = LOG2_FRAC_TABLE[end - start];
        if (intensity_rsv > total) {
            intensity_rsv = 0;
        } else {
            total -= intensity_rsv;
            dual_stereo_rsv = total >= (1 << BITRES) ? (1 << BITRES) : 0;
            total -= dual_stereo_rsv;
        }
    }

    int bits1[CELT_NB_BANDS], bits2[CELT_NB_BANDS];
    int thresh[CELT_NB_BANDS], trim_offset[CELT_NB_BANDS];
    for (int j = start; j < end; j++) {
        int N0 = EBAND5MS[j + 1] - EBAND5MS[j];
        thresh[j] = imax(C << BITRES, (3 * N0 << LM << BITRES) >> 4);
        trim_offset[j] = (C * N0 * (alloc_trim - 5 - LM) * (end - j - 1) * (1 << (LM + BITRES))) >> 6;
        if ((N0 << LM) == 1) trim_offset[j] -= C << BITRES;
    }

    int lo = 1, hi = BITALLOC_SIZE - 1;
    do {
        int done = 0, psum = 0;
        int mid = (lo + hi) >> 1;
        for (int j = end; j-- > start; ) {
            int N = EBAND5MS[j + 1] - EBAND5MS[j];
            int bitsj = (C * N * BAND_ALLOCATION[mid * CELT_NB_BANDS + j] << LM) >> 2;
            if (bitsj > 0) bitsj = imax(0, bitsj + trim_offset[j]);
            bitsj += offsets[j];
            if (bitsj >= thresh[j] || done) {
                done = 1;
                psum += imin(bitsj, cap[j]);
            } else if (bitsj >= (C << BITRES)) {
                psum += C << BITRES;
            }
        }
        if (psum > total) hi = mid - 1;
        else lo = mid + 1;
    } while (lo <= hi);
    hi = lo--;

    for (int j = start; j < end; j++) {
        int N = EBAND5MS[j + 1] - EBAND5MS[j];
        int b1 = (C * N * BAND_ALLOCATION[lo * CELT_NB_BANDS + j] << LM) >> 2;
        int b2 = hi >= BITALLOC_SIZE ? cap[j] : ((C * N * BAND_ALLOCATION[hi * CELT_NB_BANDS + j] << LM) >> 2);
        if (b1 > 0) b1 = imax(0, b1 + trim_offset[j]);
        if (b2 > 0) b2 = imax(0, b2 + trim_offset[j]);
        if (lo > 0) b1 += offsets[j];
        b2 += offsets[j];
        if (offsets[j] > 0) skip_start = j;
        bits1[j] = b1;
        bits2[j] = imax(0, b2 - b1);
    }

    /* interp_bits2pulses */
    int alloc_floor = C << BITRES;
    int stereo = C > 1;
    int logM = LM << BITRES;
    lo = 0;
    hi = 1 << ALLOC_STEPS;
    for (int i = 0; i < ALLOC_STEPS; i++) {
        int mid = (lo + hi) >> 1;
        int32_t psum = 0;
        int done = 0;
        for (int j = end; j-- > start; ) {
            int tmp = bits1[j] + ((mid * (int32_t)bits2[j]) >> ALLOC_STEPS);
            if (tmp >= thresh[j] || done) {
                done = 1;
                psum += imin(tmp, cap[j]);
            } else if (tmp >= alloc_floor) {
                psum += alloc_floor;
            }
        }
        if (psum > total) hi = mid;
        else lo = mid;
    }
    int32_t psum = 0;
    int done = 0;
    for (int j = end; j-- > start; ) {
        int tmp = bits1[j] + ((lo * bits2[j]) >> ALLOC_STEPS);
        if (tmp < thresh[j] && !done) tmp = (tmp >= alloc_floor) ? alloc_floor : 0;
        else done = 1;
        tmp = imin(tmp, cap[j]);
        pulses[j] = tmp;
        psum += tmp;
    }

    int codedBands;
    for (codedBands = end; ; codedBands--) {
        int j = codedBands - 1;
        if (j <= skip_start) {
            total += skip_rsv;
            break;
        }
        int32_t left = total - psum;
        int32_t percoeff = left / (EBAND5MS[codedBands] - EBAND5MS[start]);
        left -= (EBAND5MS[codedBands] - EBAND5MS[start]) * percoeff;
        int rem = imax((int)left - (EBAND5MS[j] - EBAND5MS[start]), 0);
        int bw = EBAND5MS[codedBands] - EBAND5MS[j];
        int band_bits = (int)(pulses[j] + percoeff * bw + rem);
        if (band_bits >= imax(thresh[j], alloc_floor + (1 << BITRES))) {
            if (ec_dec_bit_logp(ec, 1)) break;
            psum += 1 << BITRES;
            band_bits -= 1 << BITRES;
        }
        psum -= pulses[j] + intensity_rsv;
        if (intensity_rsv > 0) intensity_rsv = LOG2_FRAC_TABLE[j - start];
        psum += intensity_rsv;
        if (band_bits >= alloc_floor) {
            psum += alloc_floor;
            pulses[j] = alloc_floor;
        } else {
            pulses[j] = 0;
        }
    }

    if (intensity_rsv > 0) *intensity = start + (int)ec_dec_uint(ec, (uint32_t)(codedBands + 1 - start));
    else *intensity = 0;
    if (*intensity <= start) {
        total += dual_stereo_rsv;
        dual_stereo_rsv = 0;
    }
    *dual_stereo = (dual_stereo_rsv > 0) ? ec_dec_bit_logp(ec, 1) : 0;

    int32_t left = total - psum;
    int32_t percoeff = left / (EBAND5MS[codedBands] - EBAND5MS[start]);
    left -= (EBAND5MS[codedBands] - EBAND5MS[start]) * percoeff;
    for (int j = start; j < codedBands; j++)
        pulses[j] += (int)percoeff * (EBAND5MS[j + 1] - EBAND5MS[j]);
    for (int j = start; j < codedBands; j++) {
        int tmp = (int)imin((int)left, EBAND5MS[j + 1] - EBAND5MS[j]);
        pulses[j] += tmp;
        left -= tmp;
    }

    int balance = 0;
    int j;
    for (j = start; j < codedBands; j++) {
        int N0 = EBAND5MS[j + 1] - EBAND5MS[j];
        int N = N0 << LM;
        pulses[j] += balance;
        int excess;
        if (N > 1) {
            excess = imax(pulses[j] - cap[j], 0);
            pulses[j] -= excess;
            int den = C * N + ((C == 2 && N > 2 && !*dual_stereo && j < *intensity) ? 1 : 0);
            int NClogN = den * (LOGN400[j] + logM);
            int offset = (NClogN >> 1) - den * FINE_OFFSET;
            if (N == 2) offset += (den << BITRES) >> 2;
            if (pulses[j] + offset < ((den * 2) << BITRES)) offset += NClogN >> 2;
            else if (pulses[j] + offset < ((den * 3) << BITRES)) offset += NClogN >> 3;
            ebits[j] = imax(0, (pulses[j] + offset + (den << (BITRES - 1))) / (den << BITRES));
            if (C * ebits[j] > (pulses[j] >> BITRES))
                ebits[j] = pulses[j] >> stereo >> BITRES;
            ebits[j] = imin(ebits[j], MAX_FINE_BITS);
            fine_priority[j] = ebits[j] * (den << BITRES) >= pulses[j] + offset;
            pulses[j] -= (C * ebits[j]) << BITRES;
        } else {
            excess = imax(0, pulses[j] - (C << BITRES));
            pulses[j] -= excess;
            ebits[j] = 0;
            fine_priority[j] = 1;
        }
        if (excess > 0) {
            int extra_fine = imin(excess >> (stereo + BITRES), MAX_FINE_BITS - ebits[j]);
            ebits[j] += extra_fine;
            int extra_bits = (extra_fine * C) << BITRES;
            fine_priority[j] = extra_bits >= excess - balance;
            excess -= extra_bits;
        }
        balance = excess;
    }
    *out_balance = balance;
    for (; j < end; j++) {
        ebits[j] = pulses[j] >> stereo >> BITRES;
        pulses[j] = 0;
        fine_priority[j] = ebits[j] < 1;
    }
    return codedBands;
}

static unsigned quant_band(int i, float *X, float *Y, int N, int b, int spread, int B,
                           int intensity, int tf_change, float *lowband, OpusEC *ec,
                           int32_t *remaining_bits, int LM, float *lowband_out,
                           int level, uint32_t *seed, float gain,
                           float *lowband_scratch, unsigned fill) {
    int N0 = N, N_B = N, b0 = B;
    int time_divide = 0, recombine = 0, inv = 0;
    int long_blocks = (b0 == 1);
    N_B /= B;
    int N_B0 = N_B;
    int stereo = (Y != NULL);
    int split = stereo;
    float mid = 0.0f, side = 0.0f;
    unsigned cm = 0;

    if (N == 1) {
        float *x = X;
        for (int c = 0; c < 1 + stereo; c++) {
            int sign = 0;
            if (*remaining_bits >= (1 << BITRES)) {
                sign = (int)ec_dec_bits(ec, 1);
                *remaining_bits -= 1 << BITRES;
                b -= 1 << BITRES;
            }
            x[0] = sign ? -1.0f : 1.0f;
            x = Y;
        }
        if (lowband_out) lowband_out[0] = X[0];
        return 1;
    }

    if (!stereo && level == 0) {
        if (tf_change > 0) recombine = tf_change;
        if (lowband && (recombine || ((N_B & 1) == 0 && tf_change < 0) || b0 > 1)) {
            memcpy(lowband_scratch, lowband, sizeof(float) * (size_t)N);
            lowband = lowband_scratch;
        }
        for (int k = 0; k < recombine; k++) {
            static const uint8_t bit_interleave_table[16] = {
                0, 1, 1, 1, 2, 3, 3, 3, 2, 3, 3, 3, 2, 3, 3, 3
            };
            if (lowband) haar1(lowband, N >> k, 1 << k);
            fill = (unsigned)bit_interleave_table[fill & 0xFU] | ((unsigned)bit_interleave_table[(fill >> 4) & 0xFU] << 2);
        }
        B >>= recombine;
        N_B <<= recombine;
        while ((N_B & 1) == 0 && tf_change < 0) {
            if (lowband) haar1(lowband, N_B, B);
            fill |= fill << B;
            B <<= 1;
            N_B >>= 1;
            time_divide++;
            tf_change++;
        }
        b0 = B;
        N_B0 = N_B;
        if (b0 > 1 && lowband)
            deinterleave_hadamard(lowband, N_B >> recombine, b0 << recombine, long_blocks);
    }

    int cidx = g_cache_index[(LM + 1) * CELT_NB_BANDS + i];
    if (cidx < 0) return 0;
    const uint8_t *cache = g_cache_bits + cidx;
    if (!stereo && LM != -1 && b > cache[cache[0]] + 12 && N > 2) {
        N >>= 1;
        Y = X + N;
        split = 1;
        LM -= 1;
        if (B == 1) fill = (fill & 1) | (fill << 1);
        B = (B + 1) >> 1;
    }

    if (split) {
        int pulse_cap = LOGN400[i] + LM * (1 << BITRES);
        int offset = (pulse_cap >> 1) - (stereo && N == 2 ? QTHETA_OFFSET_TWOPHASE : QTHETA_OFFSET);
        int qn = compute_qn(N, b, offset, pulse_cap, stereo);
        if (stereo && i >= intensity) qn = 1;
        int itheta = 0;
        int32_t tell = (int32_t)ec_tell_frac(ec);
        if (qn != 1) {
            if (stereo && N > 2) {
                int p0 = 3, x0 = qn / 2;
                int ft = p0 * (x0 + 1) + x0;
                int fs = (int)ec_decode(ec, (unsigned)ft);
                int x = (fs < (x0 + 1) * p0) ? (fs / p0) : (x0 + 1 + (fs - (x0 + 1) * p0));
                int fl = (x <= x0) ? p0 * x : (x - 1 - x0) + (x0 + 1) * p0;
                int fh = (x <= x0) ? p0 * (x + 1) : (x - x0) + (x0 + 1) * p0;
                ec_dec_update(ec, (unsigned)fl, (unsigned)fh, (unsigned)ft);
                itheta = x;
            } else if (b0 > 1 || stereo) {
                itheta = (int)ec_dec_uint(ec, (uint32_t)(qn + 1));
            } else {
                int ft = ((qn >> 1) + 1) * ((qn >> 1) + 1);
                int fm = (int)ec_decode(ec, (unsigned)ft);
                int fl, fs;
                if (fm < (((qn >> 1) * ((qn >> 1) + 1)) >> 1)) {
                    itheta = (int)((isqrt32(8U * (uint32_t)fm + 1U) - 1U) >> 1);
                    fs = itheta + 1;
                    fl = (itheta * (itheta + 1)) >> 1;
                } else {
                    itheta = (int)((2U * (uint32_t)(qn + 1) - isqrt32(8U * (uint32_t)(ft - fm - 1) + 1U)) >> 1);
                    fs = qn + 1 - itheta;
                    fl = ft - (((qn + 1 - itheta) * (qn + 2 - itheta)) >> 1);
                }
                ec_dec_update(ec, (unsigned)fl, (unsigned)(fl + fs), (unsigned)ft);
            }
            itheta = (int32_t)itheta * 16384 / qn;
        } else if (stereo) {
            if (b > (2 << BITRES) && *remaining_bits > (2 << BITRES))
                inv = ec_dec_bit_logp(ec, 2);
            else
                inv = 0;
            itheta = 0;
        }
        int qalloc = (int)((int32_t)ec_tell_frac(ec) - tell);
        b -= qalloc;

        unsigned orig_fill = fill;
        int imid, iside, delta;
        if (itheta == 0) {
            imid = 32767;
            iside = 0;
            fill &= (1U << B) - 1U;
            delta = -16384;
        } else if (itheta == 16384) {
            imid = 0;
            iside = 32767;
            fill &= ((1U << B) - 1U) << B;
            delta = 16384;
        } else {
            imid = bitexact_cos((int16_t)itheta);
            iside = bitexact_cos((int16_t)(16384 - itheta));
            delta = FRAC_MUL16((N - 1) << 7, bitexact_log2tan(iside, imid));
        }
        mid = (1.0f / 32768.0f) * imid;
        side = (1.0f / 32768.0f) * iside;

        if (N == 2 && stereo) {
            int sbits = (itheta != 0 && itheta != 16384) ? (1 << BITRES) : 0;
            int mbits = b - sbits;
            int c = itheta > 8192;
            *remaining_bits -= qalloc + sbits;
            float *x2 = c ? Y : X;
            float *y2 = c ? X : Y;
            int sign = sbits ? (int)ec_dec_bits(ec, 1) : 0;
            sign = 1 - 2 * sign;
            cm = quant_band(i, x2, NULL, N, mbits, spread, B, intensity, tf_change,
                            lowband, ec, remaining_bits, LM, lowband_out, level, seed,
                            gain, lowband_scratch, orig_fill);
            y2[0] = -sign * x2[1];
            y2[1] =  sign * x2[0];
            X[0] *= mid; X[1] *= mid;
            Y[0] *= side; Y[1] *= side;
            float t0 = X[0]; X[0] = t0 - Y[0]; Y[0] = t0 + Y[0];
            float t1 = X[1]; X[1] = t1 - Y[1]; Y[1] = t1 + Y[1];
        } else {
            if (b0 > 1 && !stereo && (itheta & 0x3FFF)) {
                if (itheta > 8192) delta -= delta >> (4 - LM);
                else delta = imin(0, delta + ((N << BITRES) >> (5 - LM)));
            }
            int mbits = imax(0, imin(b, (b - delta) / 2));
            int sbits = b - mbits;
            *remaining_bits -= qalloc;
            float *next_lowband2 = (lowband && !stereo) ? lowband + N : NULL;
            float *next_lowband_out1 = stereo ? lowband_out : NULL;
            int next_level = stereo ? 0 : level + 1;
            int32_t rebalance = *remaining_bits;
            int side_shift = (b0 >> 1) & (stereo - 1);
            if (mbits >= sbits) {
                cm = quant_band(i, X, NULL, N, mbits, spread, B, intensity, tf_change,
                                lowband, ec, remaining_bits, LM, next_lowband_out1,
                                next_level, seed, stereo ? 1.0f : gain * mid, lowband_scratch, fill);
                rebalance = mbits - (rebalance - *remaining_bits);
                if (rebalance > (3 << BITRES) && itheta != 0)
                    sbits += rebalance - (3 << BITRES);
                cm |= quant_band(i, Y, NULL, N, sbits, spread, B, intensity, tf_change,
                                 next_lowband2, ec, remaining_bits, LM, NULL,
                                 next_level, seed, gain * side, NULL, fill >> B) << side_shift;
            } else {
                cm = quant_band(i, Y, NULL, N, sbits, spread, B, intensity, tf_change,
                                next_lowband2, ec, remaining_bits, LM, NULL,
                                next_level, seed, gain * side, NULL, fill >> B) << side_shift;
                rebalance = sbits - (rebalance - *remaining_bits);
                if (rebalance > (3 << BITRES) && itheta != 16384)
                    mbits += rebalance - (3 << BITRES);
                cm |= quant_band(i, X, NULL, N, mbits, spread, B, intensity, tf_change,
                                 lowband, ec, remaining_bits, LM, next_lowband_out1,
                                 next_level, seed, stereo ? 1.0f : gain * mid, lowband_scratch, fill);
            }
        }
    } else {
        int q = bits2pulses(i, LM, b);
        int curr_bits = pulses2bits(i, LM, q);
        *remaining_bits -= curr_bits;
        while (*remaining_bits < 0 && q > 0) {
            *remaining_bits += curr_bits;
            q--;
            curr_bits = pulses2bits(i, LM, q);
            *remaining_bits -= curr_bits;
        }
        if (q != 0) {
            cm = alg_unquant(X, N, get_pulses(q), spread, B, ec, gain);
        } else {
            unsigned cm_mask = (1U << B) - 1U;
            fill &= cm_mask;
            if (!fill) {
                memset(X, 0, sizeof(float) * (size_t)N);
            } else {
                if (!lowband) {
                    for (int j = 0; j < N; j++) {
                        *seed = celt_lcg_rand(*seed);
                        X[j] = (float)((int32_t)*seed >> 20);
                    }
                    cm = cm_mask;
                } else {
                    for (int j = 0; j < N; j++) {
                        *seed = celt_lcg_rand(*seed);
                        float tmp = (*seed & 0x8000U) ? (1.0f / 256.0f) : (-1.0f / 256.0f);
                        X[j] = lowband[j] + tmp;
                    }
                    cm = (unsigned)fill;
                }
                renormalise_vector(X, N, gain);
            }
        }
    }

    if (stereo) {
        if (N != 2) stereo_merge(X, Y, mid, N);
        if (inv) {
            for (int j = 0; j < N; j++) Y[j] = -Y[j];
        }
    } else if (level == 0) {
        if (b0 > 1)
            interleave_hadamard(X, N_B >> recombine, b0 << recombine, long_blocks);
        N_B = N_B0;
        B = b0;
        for (int k = 0; k < time_divide; k++) {
            B >>= 1;
            N_B <<= 1;
            cm |= cm >> B;
            haar1(X, N_B, B);
        }
        for (int k = 0; k < recombine; k++) {
            static const uint8_t bit_deinterleave_table[16] = {
                0x00, 0x03, 0x0C, 0x0F, 0x30, 0x33, 0x3C, 0x3F,
                0xC0, 0xC3, 0xCC, 0xCF, 0xF0, 0xF3, 0xFC, 0xFF
            };
            cm = bit_deinterleave_table[cm & 0xF];
            haar1(X, N0 >> k, 1 << k);
        }
        B <<= recombine;
        if (lowband_out) {
            float n = sqrtf((float)N0);
            for (int j = 0; j < N0; j++) lowband_out[j] = n * X[j];
        }
        cm &= (1U << B) - 1U;
    }
    return cm;
}

static void quant_all_bands(int start, int end, float *X_, float *Y_, uint8_t *collapse_masks,
                            const int *pulses, int short_blocks, int spread, int dual_stereo,
                            int intensity, const int *tf_res, int32_t total_bits,
                            int32_t balance, OpusEC *ec, int LM, int coded_bands, uint32_t *seed) {
    int M = 1 << LM;
    int B = short_blocks ? M : 1;
    int C = (Y_ != NULL) ? 2 : 1;
    float norm_buf[2 * 800];
    float lowband_scratch[176];
    float *norm = norm_buf;
    float *norm2 = norm_buf + M * EBAND5MS[CELT_NB_BANDS];
    int lowband_offset = 0;
    int update_lowband = 1;

    for (int i = start; i < end; i++) {
        float *X = X_ + M * EBAND5MS[i];
        float *Y = Y_ ? (Y_ + M * EBAND5MS[i]) : NULL;
        int N = M * (EBAND5MS[i + 1] - EBAND5MS[i]);
        int32_t tell = (int32_t)ec_tell_frac(ec);
        if (i != start) balance -= tell;
        int32_t remaining_bits = total_bits - tell - 1;
        int b = 0;
        if (i <= coded_bands - 1) {
            int32_t curr_balance = balance / imin(3, coded_bands - i);
            b = imax(0, imin(16383, imin(remaining_bits + 1, pulses[i] + curr_balance)));
        }
        if (M * EBAND5MS[i] - N >= M * EBAND5MS[start] && (update_lowband || lowband_offset == 0))
            lowband_offset = i;

        int tf_change = tf_res[i];
        int effective_lowband = -1;
        unsigned x_cm, y_cm;
        if (lowband_offset != 0 && (spread != SPREAD_AGGRESSIVE || B > 1 || tf_change < 0)) {
            effective_lowband = imax(M * EBAND5MS[start], M * EBAND5MS[lowband_offset] - N);
            int fold_start = lowband_offset;
            while (M * EBAND5MS[--fold_start] > effective_lowband) {}
            int fold_end = lowband_offset - 1;
            while (M * EBAND5MS[++fold_end] < effective_lowband + N) {}
            x_cm = y_cm = 0;
            for (int fi = fold_start; fi < fold_end; fi++) {
                x_cm |= collapse_masks[fi * C + 0];
                y_cm |= collapse_masks[fi * C + C - 1];
            }
        } else {
            x_cm = y_cm = (1U << B) - 1U;
        }

        if (dual_stereo && i == intensity) {
            dual_stereo = 0;
            for (int j = M * EBAND5MS[start]; j < M * EBAND5MS[i]; j++)
                norm[j] = 0.5f * (norm[j] + norm2[j]);
        }
        if (dual_stereo) {
            x_cm = quant_band(i, X, NULL, N, b / 2, spread, B, intensity, tf_change,
                              effective_lowband != -1 ? norm + effective_lowband : NULL, ec,
                              &remaining_bits, LM, norm + M * EBAND5MS[i], 0, seed, 1.0f,
                              lowband_scratch, x_cm);
            y_cm = quant_band(i, Y, NULL, N, b / 2, spread, B, intensity, tf_change,
                              effective_lowband != -1 ? norm2 + effective_lowband : NULL, ec,
                              &remaining_bits, LM, norm2 + M * EBAND5MS[i], 0, seed, 1.0f,
                              lowband_scratch, y_cm);
        } else {
            x_cm = quant_band(i, X, Y, N, b, spread, B, intensity, tf_change,
                              effective_lowband != -1 ? norm + effective_lowband : NULL, ec,
                              &remaining_bits, LM, norm + M * EBAND5MS[i], 0, seed, 1.0f,
                              lowband_scratch, x_cm | y_cm);
            y_cm = x_cm;
        }
        collapse_masks[i * C + 0]     = (uint8_t)x_cm;
        collapse_masks[i * C + C - 1] = (uint8_t)y_cm;
        balance += pulses[i] + tell;
        update_lowband = b > (N << BITRES);
    }
}

static void anti_collapse(float *X_, const uint8_t *collapse_masks, int LM, int C, int size,
                          int start, int end, const float logE[2][CELT_NB_BANDS],
                          const float prev1logE[2][CELT_NB_BANDS],
                          const float prev2logE[2][CELT_NB_BANDS],
                          const int *pulses, uint32_t seed) {
    for (int i = start; i < end; i++) {
        int N0 = EBAND5MS[i + 1] - EBAND5MS[i];
        int depth = (1 + pulses[i]) / (N0 << LM);
        float thresh = 0.5f * exp2f(-0.125f * depth);
        float sqrt_1 = 1.0f / sqrtf((float)(N0 << LM));
        for (int c = 0; c < C; c++) {
            float prev1 = prev1logE[c][i];
            float prev2 = prev2logE[c][i];
            if (C == 1) {
                if (prev1logE[1][i] > prev1) prev1 = prev1logE[1][i];
                if (prev2logE[1][i] > prev2) prev2 = prev2logE[1][i];
            }
            float Ediff = logE[c][i] - (prev1 < prev2 ? prev1 : prev2);
            if (Ediff < 0.0f) Ediff = 0.0f;
            float r = 2.0f * exp2f(-Ediff);
            if (LM == 3) r *= 1.41421356f;
            if (thresh < r) r = thresh;
            r *= sqrt_1;
            float *X = X_ + c * size + (EBAND5MS[i] << LM);
            int renorm = 0;
            for (int k = 0; k < (1 << LM); k++) {
                if (!(collapse_masks[i * C + c] & (1 << k))) {
                    for (int j = 0; j < N0; j++) {
                        seed = celt_lcg_rand(seed);
                        X[(j << LM) + k] = (seed & 0x8000U) ? r : -r;
                    }
                    renorm = 1;
                }
            }
            if (renorm) renormalise_vector(X, N0 << LM, 1.0f);
        }
    }
}

static void comb_filter(float *y, const float *x, int T0, int T1, int N,
                        float g0, float g1, int tapset0, int tapset1) {
    static const float gains[3][3] = {
        { 0.3066406250f, 0.2170410156f, 0.1296386719f },
        { 0.4638671875f, 0.2680664062f, 0.0f },
        { 0.7998046875f, 0.1000976562f, 0.0f }
    };
    float g00 = g0 * gains[tapset0][0], g01 = g0 * gains[tapset0][1], g02 = g0 * gains[tapset0][2];
    float g10 = g1 * gains[tapset1][0], g11 = g1 * gains[tapset1][1], g12 = g1 * gains[tapset1][2];
    int ov = imin(CELT_OVERLAP, N);
    for (int i = 0; i < ov; i++) {
        float f = g_window[i] * g_window[i];
        float f0 = 1.0f - f;
        y[i] = x[i]
             + f0 * (g00 * x[i - T0] + g01 * (x[i - T0 - 1] + x[i - T0 + 1]) + g02 * (x[i - T0 - 2] + x[i - T0 + 2]))
             + f  * (g10 * x[i - T1] + g11 * (x[i - T1 - 1] + x[i - T1 + 1]) + g12 * (x[i - T1 - 2] + x[i - T1 + 2]));
    }
    for (int i = ov; i < N; i++) {
        y[i] = x[i]
             + g10 * x[i - T1]
             + g11 * (x[i - T1 - 1] + x[i - T1 + 1])
             + g12 * (x[i - T1 - 2] + x[i - T1 + 2]);
    }
}

static void deemphasis(float *const in[2], float *pcm, int N, int C, float mem[2]) {
    const float coef0 = 0.85000610f;
    const float inv_scale = 1.0f / CELT_SIG_SCALE;
    for (int c = 0; c < C; c++) {
        float m = mem[c];
        const float *x = in[c];
        float *y = pcm + c;
        for (int j = 0; j < N; j++) {
            float tmp = x[j] + m;
            m = coef0 * tmp;
            *y = tmp * inv_scale;
            y += C;
        }
        mem[c] = m;
    }
}

/* ============================================================================
 * PUBLIC CELT ENTRY POINTS
 * ============================================================================ */

void opus_celt_reset(OpusCeltDec *st) {
    int ch = st->channels;
    memset(st, 0, sizeof(*st));
    st->channels = ch;
    st->start_band = 0;
    st->end_band = CELT_NB_BANDS;
    st->rng = 0;
    for (int c = 0; c < 2; c++) {
        for (int i = 0; i < CELT_NB_BANDS; i++) {
            st->old_log_e[c][i] = -28.0f;
            st->old_log_e2[c][i] = -28.0f;
            st->background_log_e[c][i] = -28.0f;
        }
    }
}

void opus_celt_init(OpusCeltDec *st, int channels) {
    pthread_once(&g_celt_once, celt_tables_init);
    st->channels = channels;
    opus_celt_reset(st);
}

static void celt_decode_lost(OpusCeltDec *st, float *pcm, int N, int CC, int LM) {
    float freq[2 * 960];
    float X[2 * 960];
    float bandE[2][CELT_NB_BANDS];
    memset(freq, 0, sizeof(freq));
    memset(X, 0, sizeof(X));
    float *out_syn[2], *overlap_mem[2];
    for (int c = 0; c < CC; c++) {
        memmove(st->decode_mem[c], st->decode_mem[c] + N, sizeof(float) * (size_t)(CELT_DECODE_BUF - N));
        out_syn[c] = st->decode_mem[c] + CELT_DECODE_BUF - N;
        overlap_mem[c] = st->decode_mem[c] + CELT_DECODE_BUF;
    }
    if (st->loss_count >= 5) {
        log2_amp(st->start_band, st->end_band, bandE, st->background_log_e, CC);
    } else {
        float decay = st->loss_count == 0 ? 1.5f : 0.5f;
        for (int c = 0; c < CC; c++)
            for (int i = st->start_band; i < st->end_band; i++)
                st->old_ebands[c][i] -= decay;
        log2_amp(st->start_band, st->end_band, bandE, st->old_ebands, CC);
    }
    uint32_t seed = st->rng;
    for (int c = 0; c < CC; c++) {
        for (int i = st->start_band; i < st->end_band; i++) {
            int boffs = c * N + (EBAND5MS[i] << LM);
            int blen = (EBAND5MS[i + 1] - EBAND5MS[i]) << LM;
            for (int j = 0; j < blen; j++) {
                seed = celt_lcg_rand(seed);
                X[boffs + j] = (float)((int32_t)seed >> 20);
            }
            renormalise_vector(X + boffs, blen, 1.0f);
            for (int j = 0; j < blen; j++)
                freq[boffs + j] = X[boffs + j] * bandE[c][i];
        }
    }
    st->rng = seed;
    compute_inv_mdcts(0, freq, out_syn, overlap_mem, CC, LM);
    deemphasis(out_syn, pcm, N, CC, st->preemph_mem);
    st->loss_count++;
}

int opus_celt_decode(OpusCeltDec *st, const uint8_t *data, int len,
                     float *pcm, int frame_size, int out_channels, OpusEC *ec) {
    pthread_once(&g_celt_once, celt_tables_init);
    int LM = -1;
    for (int k = 0; k <= 3; k++) {
        if ((120 << k) == frame_size) { LM = k; break; }
    }
    if (LM < 0 || len < 0 || len > 1275 || !pcm) return -1;

    int M = 1 << LM;
    int N = M * 120;
    int CC = st->channels;
    int C = out_channels;
    int start = st->start_band;
    int end = st->end_band;
    if (end > CELT_NB_BANDS) end = CELT_NB_BANDS;

    if (!data || len <= 1) {
        celt_decode_lost(st, pcm, N, CC, LM);
        return frame_size;
    }

    OpusEC local_ec;
    if (!ec) {
        ec_dec_init(&local_ec, data, (uint32_t)len);
        ec = &local_ec;
    }

    if (C == 1) {
        for (int i = 0; i < CELT_NB_BANDS; i++)
            if (st->old_ebands[1][i] > st->old_ebands[0][i])
                st->old_ebands[0][i] = st->old_ebands[1][i];
    }

    int32_t total_bits = len * 8;
    int32_t tell = ec_tell(ec);
    int silence = 0;
    if (tell >= total_bits) silence = 1;
    else if (tell == 1) silence = ec_dec_bit_logp(ec, 15);
    if (silence) {
        tell = total_bits;
        ec->nbits_total += tell - ec_tell(ec);
    }

    float pf_gain = 0.0f;
    int pf_pitch = 0, pf_tapset = 0;
    if (start == 0 && tell + 16 <= total_bits) {
        if (ec_dec_bit_logp(ec, 1)) {
            int octave = (int)ec_dec_uint(ec, 6);
            pf_pitch = (16 << octave) + (int)ec_dec_bits(ec, (unsigned)(4 + octave)) - 1;
            int qg = (int)ec_dec_bits(ec, 3);
            if (ec_tell(ec) + 2 <= total_bits)
                pf_tapset = ec_dec_icdf(ec, TAPSET_ICDF, 2);
            pf_gain = 0.09375f * (float)(qg + 1);
        }
        tell = ec_tell(ec);
    }

    int is_transient = (LM > 0 && tell + 3 <= total_bits) ? ec_dec_bit_logp(ec, 3) : 0;
    if (LM > 0 && tell + 3 <= total_bits) tell = ec_tell(ec);
    int short_blocks = is_transient ? M : 0;

    int intra_ener = (tell + 3 <= total_bits) ? ec_dec_bit_logp(ec, 3) : 0;
    unquant_coarse_energy(start, end, st->old_ebands, intra_ener, ec, C, LM);

    int tf_res[CELT_NB_BANDS];
    memset(tf_res, 0, sizeof(tf_res));
    tf_decode(start, end, is_transient, tf_res, LM, ec);

    tell = ec_tell(ec);
    int spread_decision = SPREAD_NORMAL;
    if (tell + 4 <= total_bits)
        spread_decision = ec_dec_icdf(ec, SPREAD_ICDF, 5);

    int cap[CELT_NB_BANDS], offsets[CELT_NB_BANDS], pulses[CELT_NB_BANDS];
    int fine_quant[CELT_NB_BANDS], fine_priority[CELT_NB_BANDS];
    memset(offsets, 0, sizeof(offsets));
    memset(pulses, 0, sizeof(pulses));
    memset(fine_quant, 0, sizeof(fine_quant));
    memset(fine_priority, 0, sizeof(fine_priority));

    for (int i = 0; i < CELT_NB_BANDS; i++) {
        int bw = (EBAND5MS[i + 1] - EBAND5MS[i]) << LM;
        cap[i] = ((g_cache_caps[CELT_NB_BANDS * (2 * LM + C - 1) + i] + 64) * C * bw) >> 2;
    }

    int dynalloc_logp = 6;
    total_bits <<= BITRES;
    tell = (int32_t)ec_tell_frac(ec);
    for (int i = start; i < end; i++) {
        int width = C * (EBAND5MS[i + 1] - EBAND5MS[i]) << LM;
        int quanta = imin(width << BITRES, imax(6 << BITRES, width));
        int loop_logp = dynalloc_logp;
        int boost = 0;
        while (tell + (loop_logp << BITRES) < total_bits && boost < cap[i]) {
            int flag = ec_dec_bit_logp(ec, (unsigned)loop_logp);
            tell = (int32_t)ec_tell_frac(ec);
            if (!flag) break;
            boost += quanta;
            total_bits -= quanta;
            loop_logp = 1;
        }
        offsets[i] = boost;
        if (boost > 0) dynalloc_logp = imax(2, dynalloc_logp - 1);
    }

    int alloc_trim = (tell + (6 << BITRES) <= total_bits) ? ec_dec_icdf(ec, TRIM_ICDF, 7) : 5;
    int32_t bits = ((int32_t)(len * 8) << BITRES) - (int32_t)ec_tell_frac(ec) - 1;
    int anti_collapse_rsv = (is_transient && LM >= 2 && bits >= ((LM + 2) << BITRES)) ? (1 << BITRES) : 0;
    bits -= anti_collapse_rsv;

    int intensity = 0, dual_stereo = 0;
    int32_t balance = 0;
    int coded_bands = compute_allocation(start, end, offsets, cap, alloc_trim, &intensity, &dual_stereo,
                                         bits, &balance, pulses, fine_quant, fine_priority, C, LM, ec);

    unquant_fine_energy(start, end, st->old_ebands, fine_quant, ec, C);

    float X[2 * 960];
    memset(X, 0, sizeof(X));
    uint8_t collapse_masks[2 * CELT_NB_BANDS];
    memset(collapse_masks, 0, sizeof(collapse_masks));

    quant_all_bands(start, end, X, C == 2 ? X + N : NULL, collapse_masks, pulses, short_blocks,
                    spread_decision, dual_stereo, intensity, tf_res,
                    len * (8 << BITRES) - anti_collapse_rsv, balance, ec, LM, coded_bands, &st->rng);

    int anti_collapse_on = (anti_collapse_rsv > 0) ? (int)ec_dec_bits(ec, 1) : 0;

    unquant_energy_finalise(start, end, st->old_ebands, fine_quant, fine_priority,
                            len * 8 - ec_tell(ec), ec, C);

    if (anti_collapse_on)
        anti_collapse(X, collapse_masks, LM, C, N, start, end,
                      st->old_ebands, st->old_log_e, st->old_log_e2, pulses, st->rng);

    float bandE[2][CELT_NB_BANDS];
    log2_amp(start, end, bandE, st->old_ebands, C);
    if (silence) {
        for (int c = 0; c < C; c++) {
            for (int i = 0; i < CELT_NB_BANDS; i++) {
                bandE[c][i] = 0.0f;
                st->old_ebands[c][i] = -28.0f;
            }
        }
    }

    float freq[2 * 960];
    memset(freq, 0, sizeof(freq));
    for (int c = 0; c < C; c++) {
        for (int i = start; i < end; i++) {
            float g = bandE[c][i];
            int b0 = M * EBAND5MS[i], b1 = M * EBAND5MS[i + 1];
            for (int j = b0; j < b1; j++) freq[c * N + j] = X[c * N + j] * g;
        }
    }
    if (CC == 2 && C == 1) {
        memcpy(freq + N, freq, sizeof(float) * (size_t)N);
    } else if (CC == 1 && C == 2) {
        for (int i = 0; i < N; i++) freq[i] = 0.5f * (freq[i] + freq[N + i]);
    }

    float *out_syn[2], *overlap_mem[2];
    for (int c = 0; c < CC; c++) {
        memmove(st->decode_mem[c], st->decode_mem[c] + N, sizeof(float) * (size_t)(CELT_DECODE_BUF - N));
        out_syn[c] = st->decode_mem[c] + CELT_DECODE_BUF - N;
        overlap_mem[c] = st->decode_mem[c] + CELT_DECODE_BUF;
    }

    compute_inv_mdcts(short_blocks, freq, out_syn, overlap_mem, CC, LM);

    /* Postfilter comb filter */
    st->postfilter_period     = imax(st->postfilter_period, CELT_COMBFILTER_MINPERIOD);
    st->postfilter_period_old = imax(st->postfilter_period_old, CELT_COMBFILTER_MINPERIOD);
    int pf_pitch_clamped = imax(pf_pitch, CELT_COMBFILTER_MINPERIOD);
    for (int c = 0; c < CC; c++) {
        comb_filter(out_syn[c], out_syn[c], st->postfilter_period_old, st->postfilter_period, 120,
                    st->postfilter_gain_old, st->postfilter_gain,
                    st->postfilter_tapset_old, st->postfilter_tapset);
        if (LM != 0) {
            comb_filter(out_syn[c] + 120, out_syn[c] + 120, st->postfilter_period, pf_pitch_clamped, N - 120,
                        st->postfilter_gain, pf_gain, st->postfilter_tapset, pf_tapset);
        }
    }
    st->postfilter_period_old = st->postfilter_period;
    st->postfilter_gain_old   = st->postfilter_gain;
    st->postfilter_tapset_old = st->postfilter_tapset;
    st->postfilter_period     = pf_pitch;
    st->postfilter_gain       = pf_gain;
    st->postfilter_tapset     = pf_tapset;
    if (LM != 0) {
        st->postfilter_period_old = st->postfilter_period;
        st->postfilter_gain_old   = st->postfilter_gain;
        st->postfilter_tapset_old = st->postfilter_tapset;
    }

    if (C == 1) {
        memcpy(st->old_ebands[1], st->old_ebands[0], sizeof(st->old_ebands[0]));
    }
    if (!is_transient) {
        memcpy(st->old_log_e2, st->old_log_e, sizeof(st->old_log_e2));
        memcpy(st->old_log_e, st->old_ebands, sizeof(st->old_log_e));
        for (int c = 0; c < 2; c++)
            for (int i = 0; i < CELT_NB_BANDS; i++) {
                float bg = st->background_log_e[c][i] + (float)M * 0.001f;
                st->background_log_e[c][i] = bg < st->old_ebands[c][i] ? bg : st->old_ebands[c][i];
            }
    } else {
        for (int c = 0; c < 2; c++)
            for (int i = 0; i < CELT_NB_BANDS; i++)
                if (st->old_ebands[c][i] < st->old_log_e[c][i])
                    st->old_log_e[c][i] = st->old_ebands[c][i];
    }
    for (int c = 0; c < 2; c++) {
        for (int i = 0; i < start; i++) {
            st->old_ebands[c][i] = 0.0f;
            st->old_log_e[c][i] = st->old_log_e2[c][i] = -28.0f;
        }
        for (int i = end; i < CELT_NB_BANDS; i++) {
            st->old_ebands[c][i] = 0.0f;
            st->old_log_e[c][i] = st->old_log_e2[c][i] = -28.0f;
        }
    }

    st->rng = ec->rng;
    deemphasis(out_syn, pcm, N, CC, st->preemph_mem);
    st->loss_count = 0;
    if (ec_tell(ec) > 8 * len) return -1;
    return frame_size;
}
