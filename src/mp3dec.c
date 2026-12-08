/* The Layer III decoder: MPEG-1 (ISO/IEC 11172-3), MPEG-2 (ISO/IEC 13818-3) and
 * MPEG-2.5, with the tables and DSP constants it shares with the encoder */
#include "mp3dec.h"

/* ============================================================================
 * ISO/IEC 11172-3 LOOKUP TABLES & DSP CONSTANTS
 * ============================================================================ */

const int BITRATE_TAB[16] = {
    0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0
};
/* MPEG-2 and 2.5 ("lower sampling frequencies"): their own bitrates; the sample
 * rates are MPEG-1's halved and quartered */
static const int BITRATE_LSF[16] = {
    0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0
};
static const int SAMPLERATE_TAB[4] = { 44100, 48000, 32000, 0 };
static const int SLEN1_TAB[16] = { 0, 0, 0, 0, 3, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4 };
static const int SLEN2_TAB[16] = { 0, 1, 2, 3, 0, 1, 2, 3, 1, 2, 3, 1, 2, 3, 2, 3 };
static const int PRETAB[22] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 3, 2, 0
};
/* Scalefactor band boundaries, indexed by the header's sr_index: MPEG-1 44.1k,
 * 48k, 32k; MPEG-2 22.05k, 24k, 16k; MPEG-2.5 11.025k, 12k, 8k */
const int SFB_LONG[9][23] = {
    { 0, 4, 8, 12, 16, 20, 24, 30, 36, 44, 52, 62, 74, 90, 110, 134, 162, 196, 238, 288, 342, 418, 576 },
    { 0, 4, 8, 12, 16, 20, 24, 30, 36, 42, 50, 60, 72, 88, 106, 128, 156, 190, 230, 276, 330, 384, 576 },
    { 0, 4, 8, 12, 16, 20, 24, 30, 36, 44, 54, 66, 82, 102, 126, 156, 194, 240, 296, 364, 448, 550, 576 },
    { 0, 6, 12, 18, 24, 30, 36, 44, 54, 66, 80, 96, 116, 140, 168, 200, 238, 284, 336, 396, 464, 522, 576 },
    { 0, 6, 12, 18, 24, 30, 36, 44, 54, 66, 80, 96, 114, 136, 162, 194, 232, 278, 332, 394, 464, 540, 576 },
    { 0, 6, 12, 18, 24, 30, 36, 44, 54, 66, 80, 96, 116, 140, 168, 200, 238, 284, 336, 396, 464, 522, 576 },
    { 0, 6, 12, 18, 24, 30, 36, 44, 54, 66, 80, 96, 116, 140, 168, 200, 238, 284, 336, 396, 464, 522, 576 },
    { 0, 6, 12, 18, 24, 30, 36, 44, 54, 66, 80, 96, 116, 140, 168, 200, 238, 284, 336, 396, 464, 522, 576 },
    { 0, 12, 24, 36, 48, 60, 72, 88, 108, 132, 160, 192, 232, 280, 336, 400, 476, 566, 568, 570, 572, 574, 576 }
};
const int SFB_SHORT[9][14] = {
    { 0, 4, 8, 12, 16, 22, 30, 40, 52, 66, 84, 106, 136, 192 },
    { 0, 4, 8, 12, 16, 22, 28, 38, 50, 64, 80, 100, 126, 192 },
    { 0, 4, 8, 12, 16, 22, 30, 42, 58, 78, 104, 138, 180, 192 },
    { 0, 4, 8, 12, 18, 24, 32, 42, 56, 74, 100, 132, 174, 192 },
    { 0, 4, 8, 12, 18, 26, 36, 48, 62, 80, 104, 136, 180, 192 },
    { 0, 4, 8, 12, 18, 26, 36, 48, 62, 80, 104, 134, 174, 192 },
    { 0, 4, 8, 12, 18, 26, 36, 48, 62, 80, 104, 134, 174, 192 },
    { 0, 4, 8, 12, 18, 26, 36, 48, 62, 80, 104, 134, 174, 192 },
    { 0, 8, 16, 24, 36, 52, 72, 96, 124, 160, 162, 164, 166, 192 }
};
/* MPEG-2 scalefactors come in four groups of bands, each with its own length:
 * how many scalefactors each group holds, by the way scalefac_compress was coded
 * (rows; the last three for the right channel of intensity stereo) and the block
 * (long, short, mixed) */
static const uint8_t NR_OF_SFB[6][3][4] = {
    { { 6, 5, 5, 5 }, { 9, 9, 9, 9 }, { 6, 9, 9, 9 } },
    { { 6, 5, 7, 3 }, { 9, 9, 12, 6 }, { 6, 9, 12, 6 } },
    { { 11, 10, 0, 0 }, { 18, 18, 0, 0 }, { 15, 18, 0, 0 } },
    { { 7, 7, 7, 0 }, { 12, 12, 12, 0 }, { 6, 15, 12, 0 } },
    { { 6, 6, 6, 3 }, { 12, 9, 9, 6 }, { 6, 12, 9, 6 } },
    { { 8, 8, 5, 0 }, { 15, 12, 9, 0 }, { 6, 18, 9, 0 } }
};
const int HUFF_LINBITS[32] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    1, 2, 3, 4, 6, 8, 10, 13, 4, 5, 6, 7, 8, 9, 11, 13
};
static const float ALIAS_C[8] = {
    -0.6f, -0.535f, -0.33f, -0.185f, -0.095f, -0.041f, -0.0142f, -0.0037f
};

/* Synthesis window prototype D[0..256] in units of 2^-16 (ISO 11172-3 Table 3-B.3) */
static const int32_t SYNTH_WIN_BASE[257] = {
         0,     -1,     -1,     -1,     -1,     -1,     -1,     -2,     -2,     -2,
        -2,     -3,     -3,     -4,     -4,     -5,     -5,     -6,     -7,     -7,
        -8,     -9,    -10,    -11,    -13,    -14,    -16,    -17,    -19,    -21,
       -24,    -26,    -29,    -31,    -35,    -38,    -41,    -45,    -49,    -53,
       -58,    -63,    -68,    -73,    -79,    -85,    -91,    -97,   -104,   -111,
      -117,   -125,   -132,   -139,   -147,   -154,   -161,   -169,   -176,   -183,
      -190,   -196,   -202,   -208,   -213,   -218,   -222,   -225,   -227,   -228,
      -228,   -227,   -224,   -221,   -215,   -208,   -200,   -189,   -177,   -163,
      -146,   -127,   -106,    -83,    -57,    -29,      2,     36,     72,    111,
       153,    197,    244,    294,    347,    401,    459,    519,    581,    645,
       711,    779,    848,    919,    991,   1064,   1137,   1210,   1283,   1356,
      1428,   1498,   1567,   1634,   1698,   1759,   1817,   1870,   1919,   1962,
      2001,   2032,   2057,   2075,   2085,   2087,   2080,   2063,   2037,   2000,
      1952,   1893,   1822,   1739,   1644,   1535,   1414,   1280,   1131,    970,
       794,    605,    402,    185,    -45,   -288,   -545,   -814,  -1095,  -1388,
     -1692,  -2006,  -2330,  -2663,  -3004,  -3351,  -3705,  -4063,  -4425,  -4788,
     -5153,  -5517,  -5879,  -6237,  -6589,  -6935,  -7271,  -7597,  -7910,  -8209,
     -8491,  -8755,  -8998,  -9219,  -9416,  -9585,  -9727,  -9838,  -9916,  -9959,
     -9966,  -9935,  -9863,  -9750,  -9592,  -9389,  -9139,  -8840,  -8492,  -8092,
     -7640,  -7134,  -6574,  -5959,  -5288,  -4561,  -3776,  -2935,  -2037,  -1082,
       -70,    998,   2122,   3300,   4533,   5818,   7154,   8540,   9975,  11455,
     12980,  14548,  16155,  17799,  19478,  21189,  22929,  24694,  26482,  28289,
     30112,  31947,  33791,  35640,  37489,  39336,  41176,  43006,  44821,  46617,
     48390,  50137,  51853,  53534,  55178,  56778,  58333,  59838,  61289,  62684,
     64019,  65290,  66494,  67629,  68692,  69679,  70590,  71420,  72169,  72835,
     73415,  73908,  74313,  74630,  74856,  74992,  75038
};

/* ISO 11172-3 Annex B Huffman code tables (code word, code length). Entry index
 * is x * dim + y for big_values tables, and v<<3|w<<2|x<<1|y for count1 tables. */
static const uint16_t HUFF1_CODE[4] = {
    1, 1, 1, 0,
};
static const uint8_t HUFF1_LEN[4] = {
    1, 3, 2, 3,
};
static const uint16_t HUFF2_CODE[9] = {
    1, 2, 1,
    3, 1, 1,
    3, 2, 0,
};
static const uint8_t HUFF2_LEN[9] = {
    1, 3, 6,
    3, 3, 5,
    5, 5, 6,
};
static const uint16_t HUFF3_CODE[9] = {
    3, 2, 1,
    1, 1, 1,
    3, 2, 0,
};
static const uint8_t HUFF3_LEN[9] = {
    2, 2, 6,
    3, 2, 5,
    5, 5, 6,
};
static const uint16_t HUFF5_CODE[16] = {
    1, 2, 6, 5,
    3, 1, 4, 4,
    7, 5, 7, 1,
    6, 1, 1, 0,
};
static const uint8_t HUFF5_LEN[16] = {
    1, 3, 6, 7,
    3, 3, 6, 7,
    6, 6, 7, 8,
    7, 6, 7, 8,
};
static const uint16_t HUFF6_CODE[16] = {
    7, 3, 5, 1,
    6, 2, 3, 2,
    5, 4, 4, 1,
    3, 3, 2, 0,
};
static const uint8_t HUFF6_LEN[16] = {
    3, 3, 5, 7,
    3, 2, 4, 5,
    4, 4, 5, 6,
    6, 5, 6, 7,
};
static const uint16_t HUFF7_CODE[36] = {
    1, 2, 10, 19, 16, 10,
    3, 3, 7, 10, 5, 3,
    11, 4, 13, 17, 8, 4,
    12, 11, 18, 15, 11, 2,
    7, 6, 9, 14, 3, 1,
    6, 4, 5, 3, 2, 0,
};
static const uint8_t HUFF7_LEN[36] = {
    1, 3, 6, 8, 8, 9,
    3, 4, 6, 7, 7, 8,
    6, 5, 7, 8, 8, 9,
    7, 7, 8, 9, 9, 9,
    7, 7, 8, 9, 9, 10,
    8, 8, 9, 10, 10, 10,
};
static const uint16_t HUFF8_CODE[36] = {
    3, 4, 6, 18, 12, 5,
    5, 1, 2, 16, 9, 3,
    7, 3, 5, 14, 7, 3,
    19, 17, 15, 13, 10, 4,
    13, 5, 8, 11, 5, 1,
    12, 4, 4, 1, 1, 0,
};
static const uint8_t HUFF8_LEN[36] = {
    2, 3, 6, 8, 8, 9,
    3, 2, 4, 8, 8, 8,
    6, 4, 6, 8, 8, 9,
    8, 8, 8, 9, 9, 10,
    8, 7, 8, 9, 10, 10,
    9, 8, 9, 9, 11, 11,
};
static const uint16_t HUFF9_CODE[36] = {
    7, 5, 9, 14, 15, 7,
    6, 4, 5, 5, 6, 7,
    7, 6, 8, 8, 8, 5,
    15, 6, 9, 10, 5, 1,
    11, 7, 9, 6, 4, 1,
    14, 4, 6, 2, 6, 0,
};
static const uint8_t HUFF9_LEN[36] = {
    3, 3, 5, 6, 8, 9,
    3, 3, 4, 5, 6, 8,
    4, 4, 5, 6, 7, 8,
    6, 5, 6, 7, 7, 8,
    7, 6, 7, 7, 8, 9,
    8, 7, 8, 8, 9, 9,
};
static const uint16_t HUFF10_CODE[64] = {
    1, 2, 10, 23, 35, 30, 12, 17,
    3, 3, 8, 12, 18, 21, 12, 7,
    11, 9, 15, 21, 32, 40, 19, 6,
    14, 13, 22, 34, 46, 23, 18, 7,
    20, 19, 33, 47, 27, 22, 9, 3,
    31, 22, 41, 26, 21, 20, 5, 3,
    14, 13, 10, 11, 16, 6, 5, 1,
    9, 8, 7, 8, 4, 4, 2, 0,
};
static const uint8_t HUFF10_LEN[64] = {
    1, 3, 6, 8, 9, 9, 9, 10,
    3, 4, 6, 7, 8, 9, 8, 8,
    6, 6, 7, 8, 9, 10, 9, 9,
    7, 7, 8, 9, 10, 10, 9, 10,
    8, 8, 9, 10, 10, 10, 10, 10,
    9, 9, 10, 10, 11, 11, 10, 11,
    8, 8, 9, 10, 10, 10, 11, 11,
    9, 8, 9, 10, 10, 11, 11, 11,
};
static const uint16_t HUFF11_CODE[64] = {
    3, 4, 10, 24, 34, 33, 21, 15,
    5, 3, 4, 10, 32, 17, 11, 10,
    11, 7, 13, 18, 30, 31, 20, 5,
    25, 11, 19, 59, 27, 18, 12, 5,
    35, 33, 31, 58, 30, 16, 7, 5,
    28, 26, 32, 19, 17, 15, 8, 14,
    14, 12, 9, 13, 14, 9, 4, 1,
    11, 4, 6, 6, 6, 3, 2, 0,
};
static const uint8_t HUFF11_LEN[64] = {
    2, 3, 5, 7, 8, 9, 8, 9,
    3, 3, 4, 6, 8, 8, 7, 8,
    5, 5, 6, 7, 8, 9, 8, 8,
    7, 6, 7, 9, 8, 10, 8, 9,
    8, 8, 8, 9, 9, 10, 9, 10,
    8, 8, 9, 10, 10, 11, 10, 11,
    8, 7, 7, 8, 9, 10, 10, 10,
    8, 7, 8, 9, 10, 10, 10, 10,
};
static const uint16_t HUFF12_CODE[64] = {
    9, 6, 16, 33, 41, 39, 38, 26,
    7, 5, 6, 9, 23, 16, 26, 11,
    17, 7, 11, 14, 21, 30, 10, 7,
    17, 10, 15, 12, 18, 28, 14, 5,
    32, 13, 22, 19, 18, 16, 9, 5,
    40, 17, 31, 29, 17, 13, 4, 2,
    27, 12, 11, 15, 10, 7, 4, 1,
    27, 12, 8, 12, 6, 3, 1, 0,
};
static const uint8_t HUFF12_LEN[64] = {
    4, 3, 5, 7, 8, 9, 9, 9,
    3, 3, 4, 5, 7, 7, 8, 8,
    5, 4, 5, 6, 7, 8, 7, 8,
    6, 5, 6, 6, 7, 8, 8, 8,
    7, 6, 7, 7, 8, 8, 8, 9,
    8, 7, 8, 8, 8, 9, 8, 9,
    8, 7, 7, 8, 8, 9, 9, 10,
    9, 8, 8, 9, 9, 9, 9, 10,
};
static const uint16_t HUFF13_CODE[256] = {
    1, 5, 14, 21, 34, 51, 46, 71, 42, 52, 68, 52, 67, 44, 43, 19,
    3, 4, 12, 19, 31, 26, 44, 33, 31, 24, 32, 24, 31, 35, 22, 14,
    15, 13, 23, 36, 59, 49, 77, 65, 29, 40, 30, 40, 27, 33, 42, 16,
    22, 20, 37, 61, 56, 79, 73, 64, 43, 76, 56, 37, 26, 31, 25, 14,
    35, 16, 60, 57, 97, 75, 114, 91, 54, 73, 55, 41, 48, 53, 23, 24,
    58, 27, 50, 96, 76, 70, 93, 84, 77, 58, 79, 29, 74, 49, 41, 17,
    47, 45, 78, 74, 115, 94, 90, 79, 69, 83, 71, 50, 59, 38, 36, 15,
    72, 34, 56, 95, 92, 85, 91, 90, 86, 73, 77, 65, 51, 44, 43, 42,
    43, 20, 30, 44, 55, 78, 72, 87, 78, 61, 46, 54, 37, 30, 20, 16,
    53, 25, 41, 37, 44, 59, 54, 81, 66, 76, 57, 54, 37, 18, 39, 11,
    35, 33, 31, 57, 42, 82, 72, 80, 47, 58, 55, 21, 22, 26, 38, 22,
    53, 25, 23, 38, 70, 60, 51, 36, 55, 26, 34, 23, 27, 14, 9, 7,
    34, 32, 28, 39, 49, 75, 30, 52, 48, 40, 52, 28, 18, 17, 9, 5,
    45, 21, 34, 64, 56, 50, 49, 45, 31, 19, 12, 15, 10, 7, 6, 3,
    48, 23, 20, 39, 36, 35, 53, 21, 16, 23, 13, 10, 6, 1, 4, 2,
    16, 15, 17, 27, 25, 20, 29, 11, 17, 12, 16, 8, 1, 1, 0, 1,
};
static const uint8_t HUFF13_LEN[256] = {
    1, 4, 6, 7, 8, 9, 9, 10, 9, 10, 11, 11, 12, 12, 13, 13,
    3, 4, 6, 7, 8, 8, 9, 9, 9, 9, 10, 10, 11, 12, 12, 12,
    6, 6, 7, 8, 9, 9, 10, 10, 9, 10, 10, 11, 11, 12, 13, 13,
    7, 7, 8, 9, 9, 10, 10, 10, 10, 11, 11, 11, 11, 12, 13, 13,
    8, 7, 9, 9, 10, 10, 11, 11, 10, 11, 11, 12, 12, 13, 13, 14,
    9, 8, 9, 10, 10, 10, 11, 11, 11, 11, 12, 11, 13, 13, 14, 14,
    9, 9, 10, 10, 11, 11, 11, 11, 11, 12, 12, 12, 13, 13, 14, 14,
    10, 9, 10, 11, 11, 11, 12, 12, 12, 12, 13, 13, 13, 14, 16, 16,
    9, 8, 9, 10, 10, 11, 11, 12, 12, 12, 12, 13, 13, 14, 15, 15,
    10, 9, 10, 10, 11, 11, 11, 13, 12, 13, 13, 14, 14, 14, 16, 15,
    10, 10, 10, 11, 11, 12, 12, 13, 12, 13, 14, 13, 14, 15, 16, 17,
    11, 10, 10, 11, 12, 12, 12, 12, 13, 13, 13, 14, 15, 15, 15, 16,
    11, 11, 11, 12, 12, 13, 12, 13, 14, 14, 15, 15, 15, 16, 16, 16,
    12, 11, 12, 13, 13, 13, 14, 14, 14, 14, 14, 15, 16, 15, 16, 16,
    13, 12, 12, 13, 13, 13, 15, 14, 14, 17, 15, 15, 15, 17, 16, 16,
    12, 12, 13, 14, 14, 14, 15, 14, 15, 15, 16, 16, 19, 18, 19, 16,
};
static const uint16_t HUFF15_CODE[256] = {
    7, 12, 18, 53, 47, 76, 124, 108, 89, 123, 108, 119, 107, 81, 122, 63,
    13, 5, 16, 27, 46, 36, 61, 51, 42, 70, 52, 83, 65, 41, 59, 36,
    19, 17, 15, 24, 41, 34, 59, 48, 40, 64, 50, 78, 62, 80, 56, 33,
    29, 28, 25, 43, 39, 63, 55, 93, 76, 59, 93, 72, 54, 75, 50, 29,
    52, 22, 42, 40, 67, 57, 95, 79, 72, 57, 89, 69, 49, 66, 46, 27,
    77, 37, 35, 66, 58, 52, 91, 74, 62, 48, 79, 63, 90, 62, 40, 38,
    125, 32, 60, 56, 50, 92, 78, 65, 55, 87, 71, 51, 73, 51, 70, 30,
    109, 53, 49, 94, 88, 75, 66, 122, 91, 73, 56, 42, 64, 44, 21, 25,
    90, 43, 41, 77, 73, 63, 56, 92, 77, 66, 47, 67, 48, 53, 36, 20,
    71, 34, 67, 60, 58, 49, 88, 76, 67, 106, 71, 54, 38, 39, 23, 15,
    109, 53, 51, 47, 90, 82, 58, 57, 48, 72, 57, 41, 23, 27, 62, 9,
    86, 42, 40, 37, 70, 64, 52, 43, 70, 55, 42, 25, 29, 18, 11, 11,
    118, 68, 30, 55, 50, 46, 74, 65, 49, 39, 24, 16, 22, 13, 14, 7,
    91, 44, 39, 38, 34, 63, 52, 45, 31, 52, 28, 19, 14, 8, 9, 3,
    123, 60, 58, 53, 47, 43, 32, 22, 37, 24, 17, 12, 15, 10, 2, 1,
    71, 37, 34, 30, 28, 20, 17, 26, 21, 16, 10, 6, 8, 6, 2, 0,
};
static const uint8_t HUFF15_LEN[256] = {
    3, 4, 5, 7, 7, 8, 9, 9, 9, 10, 10, 11, 11, 11, 12, 13,
    4, 3, 5, 6, 7, 7, 8, 8, 8, 9, 9, 10, 10, 10, 11, 11,
    5, 5, 5, 6, 7, 7, 8, 8, 8, 9, 9, 10, 10, 11, 11, 11,
    6, 6, 6, 7, 7, 8, 8, 9, 9, 9, 10, 10, 10, 11, 11, 11,
    7, 6, 7, 7, 8, 8, 9, 9, 9, 9, 10, 10, 10, 11, 11, 11,
    8, 7, 7, 8, 8, 8, 9, 9, 9, 9, 10, 10, 11, 11, 11, 12,
    9, 7, 8, 8, 8, 9, 9, 9, 9, 10, 10, 10, 11, 11, 12, 12,
    9, 8, 8, 9, 9, 9, 9, 10, 10, 10, 10, 10, 11, 11, 11, 12,
    9, 8, 8, 9, 9, 9, 9, 10, 10, 10, 10, 11, 11, 12, 12, 12,
    9, 8, 9, 9, 9, 9, 10, 10, 10, 11, 11, 11, 11, 12, 12, 12,
    10, 9, 9, 9, 10, 10, 10, 10, 10, 11, 11, 11, 11, 12, 13, 12,
    10, 9, 9, 9, 10, 10, 10, 10, 11, 11, 11, 11, 12, 12, 12, 13,
    11, 10, 9, 10, 10, 10, 11, 11, 11, 11, 11, 11, 12, 12, 13, 13,
    11, 10, 10, 10, 10, 11, 11, 11, 11, 12, 12, 12, 12, 12, 13, 13,
    12, 11, 11, 11, 11, 11, 11, 11, 12, 12, 12, 12, 13, 13, 12, 13,
    12, 11, 11, 11, 11, 11, 11, 12, 12, 12, 12, 12, 13, 13, 13, 13,
};
static const uint16_t HUFF16_CODE[256] = {
    1, 5, 14, 44, 74, 63, 110, 93, 172, 149, 138, 242, 225, 195, 376, 17,
    3, 4, 12, 20, 35, 62, 53, 47, 83, 75, 68, 119, 201, 107, 207, 9,
    15, 13, 23, 38, 67, 58, 103, 90, 161, 72, 127, 117, 110, 209, 206, 16,
    45, 21, 39, 69, 64, 114, 99, 87, 158, 140, 252, 212, 199, 387, 365, 26,
    75, 36, 68, 65, 115, 101, 179, 164, 155, 264, 246, 226, 395, 382, 362, 9,
    66, 30, 59, 56, 102, 185, 173, 265, 142, 253, 232, 400, 388, 378, 445, 16,
    111, 54, 52, 100, 184, 178, 160, 133, 257, 244, 228, 217, 385, 366, 715, 10,
    98, 48, 91, 88, 165, 157, 148, 261, 248, 407, 397, 372, 380, 889, 884, 8,
    85, 84, 81, 159, 156, 143, 260, 249, 427, 401, 392, 383, 727, 713, 708, 7,
    154, 76, 73, 141, 131, 256, 245, 426, 406, 394, 384, 735, 359, 710, 352, 11,
    139, 129, 67, 125, 247, 233, 229, 219, 393, 743, 737, 720, 885, 882, 439, 4,
    243, 120, 118, 115, 227, 223, 396, 746, 742, 736, 721, 712, 706, 223, 436, 6,
    202, 224, 222, 218, 216, 389, 386, 381, 364, 888, 443, 707, 440, 437, 1728, 4,
    747, 211, 210, 208, 370, 379, 734, 723, 714, 1735, 883, 877, 876, 3459, 865, 2,
    377, 369, 102, 187, 726, 722, 358, 711, 709, 866, 1734, 871, 3458, 870, 434, 0,
    12, 10, 7, 11, 10, 17, 11, 9, 13, 12, 10, 7, 5, 3, 1, 3,
};
static const uint8_t HUFF16_LEN[256] = {
    1, 4, 6, 8, 9, 9, 10, 10, 11, 11, 11, 12, 12, 12, 13, 9,
    3, 4, 6, 7, 8, 9, 9, 9, 10, 10, 10, 11, 12, 11, 12, 8,
    6, 6, 7, 8, 9, 9, 10, 10, 11, 10, 11, 11, 11, 12, 12, 9,
    8, 7, 8, 9, 9, 10, 10, 10, 11, 11, 12, 12, 12, 13, 13, 10,
    9, 8, 9, 9, 10, 10, 11, 11, 11, 12, 12, 12, 13, 13, 13, 9,
    9, 8, 9, 9, 10, 11, 11, 12, 11, 12, 12, 13, 13, 13, 14, 10,
    10, 9, 9, 10, 11, 11, 11, 11, 12, 12, 12, 12, 13, 13, 14, 10,
    10, 9, 10, 10, 11, 11, 11, 12, 12, 13, 13, 13, 13, 15, 15, 10,
    10, 10, 10, 11, 11, 11, 12, 12, 13, 13, 13, 13, 14, 14, 14, 10,
    11, 10, 10, 11, 11, 12, 12, 13, 13, 13, 13, 14, 13, 14, 13, 11,
    11, 11, 10, 11, 12, 12, 12, 12, 13, 14, 14, 14, 15, 15, 14, 10,
    12, 11, 11, 11, 12, 12, 13, 14, 14, 14, 14, 14, 14, 13, 14, 11,
    12, 12, 12, 12, 12, 13, 13, 13, 13, 15, 14, 14, 14, 14, 16, 11,
    14, 12, 12, 12, 13, 13, 14, 14, 14, 16, 15, 15, 15, 17, 15, 11,
    13, 13, 11, 12, 14, 14, 13, 14, 14, 15, 16, 15, 17, 15, 14, 11,
    9, 8, 8, 9, 9, 10, 10, 10, 11, 11, 11, 11, 11, 11, 11, 8,
};
static const uint16_t HUFF24_CODE[256] = {
    15, 13, 46, 80, 146, 262, 248, 434, 426, 669, 653, 649, 621, 517, 1032, 88,
    14, 12, 21, 38, 71, 130, 122, 216, 209, 198, 327, 345, 319, 297, 279, 42,
    47, 22, 41, 74, 68, 128, 120, 221, 207, 194, 182, 340, 315, 295, 541, 18,
    81, 39, 75, 70, 134, 125, 116, 220, 204, 190, 178, 325, 311, 293, 271, 16,
    147, 72, 69, 135, 127, 118, 112, 210, 200, 188, 352, 323, 306, 285, 540, 14,
    263, 66, 129, 126, 119, 114, 214, 202, 192, 180, 341, 317, 301, 281, 262, 12,
    249, 123, 121, 117, 113, 215, 206, 195, 185, 347, 330, 308, 291, 272, 520, 10,
    435, 115, 111, 109, 211, 203, 196, 187, 353, 332, 313, 298, 283, 531, 381, 17,
    427, 212, 208, 205, 201, 193, 186, 177, 169, 320, 303, 286, 268, 514, 377, 16,
    335, 199, 197, 191, 189, 181, 174, 333, 321, 305, 289, 275, 521, 379, 371, 11,
    668, 184, 183, 179, 175, 344, 331, 314, 304, 290, 277, 530, 383, 373, 366, 10,
    652, 346, 171, 168, 164, 318, 309, 299, 287, 276, 263, 513, 375, 368, 362, 6,
    648, 322, 316, 312, 307, 302, 292, 284, 269, 261, 512, 376, 370, 364, 359, 4,
    620, 300, 296, 294, 288, 282, 273, 266, 515, 380, 374, 369, 365, 361, 357, 2,
    1033, 280, 278, 274, 267, 264, 259, 382, 378, 372, 367, 363, 360, 358, 356, 0,
    43, 20, 19, 17, 15, 13, 11, 9, 7, 6, 4, 7, 5, 3, 1, 3,
};
static const uint8_t HUFF24_LEN[256] = {
    4, 4, 6, 7, 8, 9, 9, 10, 10, 11, 11, 11, 11, 11, 12, 9,
    4, 4, 5, 6, 7, 8, 8, 9, 9, 9, 10, 10, 10, 10, 10, 8,
    6, 5, 6, 7, 7, 8, 8, 9, 9, 9, 9, 10, 10, 10, 11, 7,
    7, 6, 7, 7, 8, 8, 8, 9, 9, 9, 9, 10, 10, 10, 10, 7,
    8, 7, 7, 8, 8, 8, 8, 9, 9, 9, 10, 10, 10, 10, 11, 7,
    9, 7, 8, 8, 8, 8, 9, 9, 9, 9, 10, 10, 10, 10, 10, 7,
    9, 8, 8, 8, 8, 9, 9, 9, 9, 10, 10, 10, 10, 10, 11, 7,
    10, 8, 8, 8, 9, 9, 9, 9, 10, 10, 10, 10, 10, 11, 11, 8,
    10, 9, 9, 9, 9, 9, 9, 9, 9, 10, 10, 10, 10, 11, 11, 8,
    10, 9, 9, 9, 9, 9, 9, 10, 10, 10, 10, 10, 11, 11, 11, 8,
    11, 9, 9, 9, 9, 10, 10, 10, 10, 10, 10, 11, 11, 11, 11, 8,
    11, 10, 9, 9, 9, 10, 10, 10, 10, 10, 10, 11, 11, 11, 11, 8,
    11, 10, 10, 10, 10, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 8,
    11, 10, 10, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 11, 11, 8,
    12, 10, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 11, 11, 11, 8,
    8, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 8, 8, 8, 8, 4,
};
const uint16_t HUFF32_CODE[16] = {
    1, 5, 4, 5, 6, 5, 4, 4, 7, 3, 6, 0, 7, 2, 3, 1,
};
const uint8_t HUFF32_LEN[16] = {
    1, 4, 4, 5, 4, 6, 5, 6, 4, 5, 5, 6, 5, 6, 6, 6,
};
const uint16_t HUFF33_CODE[16] = {
    15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0,
};
const uint8_t HUFF33_LEN[16] = {
    4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
};

const HuffSource HUFF_SRC[34] = {
    [1]  = { HUFF1_CODE,  HUFF1_LEN,  2 },
    [2]  = { HUFF2_CODE,  HUFF2_LEN,  3 },
    [3]  = { HUFF3_CODE,  HUFF3_LEN,  3 },
    [5]  = { HUFF5_CODE,  HUFF5_LEN,  4 },
    [6]  = { HUFF6_CODE,  HUFF6_LEN,  4 },
    [7]  = { HUFF7_CODE,  HUFF7_LEN,  6 },
    [8]  = { HUFF8_CODE,  HUFF8_LEN,  6 },
    [9]  = { HUFF9_CODE,  HUFF9_LEN,  6 },
    [10] = { HUFF10_CODE, HUFF10_LEN, 8 },
    [11] = { HUFF11_CODE, HUFF11_LEN, 8 },
    [12] = { HUFF12_CODE, HUFF12_LEN, 8 },
    [13] = { HUFF13_CODE, HUFF13_LEN, 16 },
    [15] = { HUFF15_CODE, HUFF15_LEN, 16 },
    [16] = { HUFF16_CODE, HUFF16_LEN, 16 },
    [24] = { HUFF24_CODE, HUFF24_LEN, 16 },
    [32] = { HUFF32_CODE, HUFF32_LEN, 0 },
    [33] = { HUFF33_CODE, HUFF33_LEN, 0 },
};

/* Decoding trees built from HUFF_SRC: child > 0 is a node index, child < 0 is a
 * leaf holding -(value + 1), child == 0 means no such code. */
static int16_t g_huff_tree[34][512][2];

static float g_pow43[8208];
/* Quarter-integer powers of 2: g_pow2_q[k + 384] = 2^(k * 0.25) for k in [-384, +127] */
static float g_pow2_q[512];
static float g_imdct_win[4][36];
static float g_imdct_cos36[36][18];
static float g_imdct_cos12[12][6];
static float g_synth_cos[64][32];
static float g_synth_win[512];
float g_alias_cs[8];
float g_alias_ca[8];
static float g_is_ratio[7][2];
/* Encoder side: analysis window, matrixing and forward MDCT (window folded in) */
float g_ana_win[512];
float g_ana_cos[32][64];
float g_mdct_cos[18][36];
float g_mdct_cos_ss[2][18][36];
float g_mdct_cos12[6][12];
/* FLAC frame header (CRC-8, poly 0x07) and frame (CRC-16, poly 0x8005) checksums */
uint8_t g_crc8[256];
uint16_t g_crc16[256];

typedef struct {
    const uint8_t *buf;
    int bit_pos;
    int max_bits;
} BitReader;

typedef struct {
    int main_data_begin;
    int scfsi[2][4];
    GranuleInfo gr[2][2];
} SideInfo;

static uint32_t read_bits(BitReader *br, int n) {
    uint32_t val = 0;
    for (int i = 0; i < n; i++) {
        if (br->bit_pos >= br->max_bits) return val << (n - i);
        int byte_idx = br->bit_pos >> 3;
        int bit_idx  = 7 - (br->bit_pos & 7);
        val = (val << 1) | ((br->buf[byte_idx] >> bit_idx) & 1);
        br->bit_pos++;
    }
    return val;
}

static void build_huff_tree(int t) {
    const HuffSource *src = &HUFF_SRC[t];
    int count = src->dim ? src->dim * src->dim : 16;
    int16_t (*tree)[2] = g_huff_tree[t];
    int nodes = 1;
    for (int e = 0; e < count; e++) {
        int value = src->dim ? (((e / src->dim) << 4) | (e % src->dim)) : e;
        int node = 0;
        for (int b = src->len[e] - 1; b >= 0; b--) {
            int bit = (src->code[e] >> b) & 1;
            if (b == 0) { tree[node][bit] = (int16_t)(-value - 1); break; }
            if (tree[node][bit] == 0) tree[node][bit] = (int16_t)nodes++;
            node = tree[node][bit];
        }
    }
}

static int huff_decode(BitReader *br, int t) {
    const int16_t (*tree)[2] = g_huff_tree[t];
    int node = 0;
    for (int depth = 0; depth < 20; depth++) {
        int next = tree[node][read_bits(br, 1)];
        if (next < 0) return -next - 1;
        if (next == 0) return 0;
        node = next;
    }
    return 0;
}

void init_dsp_tables(void) {
    for (int t = 0; t < 34; t++) if (HUFF_SRC[t].code) build_huff_tree(t);

    for (int i = 0; i < 8208; i++) g_pow43[i] = (float)pow((double)i, 4.0 / 3.0);
    for (int i = 0; i < 512; i++) g_pow2_q[i] = (float)pow(2.0, (double)(i - 384) * 0.25);
    for (int n = 0; n < 36; n++)
        for (int k = 0; k < 18; k++)
            g_imdct_cos36[n][k] = (float)cos((M_PI / 18.0) * (n + 0.5 + 9.0) * (k + 0.5));
    for (int n = 0; n < 12; n++)
        for (int k = 0; k < 6; k++)
            g_imdct_cos12[n][k] = (float)cos((M_PI / 6.0) * (n + 0.5 + 3.0) * (k + 0.5));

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

    for (int i = 0; i < 8; i++) {
        float sq = sqrtf(1.0f + ALIAS_C[i] * ALIAS_C[i]);
        g_alias_cs[i] = 1.0f / sq;
        g_alias_ca[i] = ALIAS_C[i] / sq;
    }
    for (int p = 0; p < 7; p++) {
        double s = sin(p * M_PI / 12.0), c = cos(p * M_PI / 12.0);
        g_is_ratio[p][0] = (float)(s / (s + c));
        g_is_ratio[p][1] = (float)(c / (s + c));
    }

    for (int i = 0; i < 64; i++)
        for (int k = 0; k < 32; k++)
            g_synth_cos[i][k] = (float)cos((M_PI / 64.0) * (16 + i) * (2 * k + 1));
    /* The window is symmetric around 256 and flips sign every 64 taps */
    for (int i = 0; i < 512; i++) {
        int32_t base = (i <= 256) ? SYNTH_WIN_BASE[i] : SYNTH_WIN_BASE[512 - i];
        float sign = ((i / 64) & 1) ? -1.0f : 1.0f;
        g_synth_win[i] = sign * (float)base / 65536.0f;
    }

    /* Analysis window C[i] = D[i] / 32 (ISO 11172-3 Table C.1). The forward MDCT
     * carries the long-block window and the 2/N factor that makes MDCT followed
     * by the decoder's IMDCT and overlap-add an identity. */
    for (int i = 0; i < 512; i++) g_ana_win[i] = g_synth_win[i] / 32.0f;
    for (int k = 0; k < 32; k++)
        for (int i = 0; i < 64; i++)
            g_ana_cos[k][i] = (float)cos((2 * k + 1) * (i - 16) * M_PI / 64.0);
    for (int m = 0; m < 18; m++)
        for (int n = 0; n < 36; n++) {
            double c = cos(M_PI / 72.0 * (2 * n + 19) * (2 * m + 1)) / 9.0;
            g_mdct_cos[m][n] = g_imdct_win[0][n] * (float)cos(M_PI / 72.0 * (2 * n + 19) * (2 * m + 1)) / 9.0f;
            g_mdct_cos_ss[0][m][n] = g_imdct_win[1][n] * (float)c;   /* start: long into short */
            g_mdct_cos_ss[1][m][n] = g_imdct_win[3][n] * (float)c;   /* stop: short into long */
        }
    /* Short blocks: three 12-point MDCTs, 2/6 the factor this time */
    for (int k = 0; k < 6; k++)
        for (int n = 0; n < 12; n++)
            g_mdct_cos12[k][n] = g_imdct_win[2][n] * (float)(cos(M_PI / 24.0 * (2 * n + 7) * (2 * k + 1)) / 3.0);

    for (int i = 0; i < 256; i++) {
        unsigned c8 = (unsigned)i, c16 = (unsigned)i << 8;
        for (int b = 0; b < 8; b++) {
            c8  = (c8 & 0x80) ? (c8 << 1) ^ 0x07 : c8 << 1;
            c16 = (c16 & 0x8000) ? (c16 << 1) ^ 0x8005 : c16 << 1;
        }
        g_crc8[i] = (uint8_t)c8;
        g_crc16[i] = (uint16_t)c16;
    }
}

/* ============================================================================
 * STAGES 1 - 5: MP3 BITSTREAM PARSER & DSP ENGINE
 * ============================================================================ */

int parse_frame_header(const uint8_t *hdr, Mp3FrameHeader *out) {
    memset(out, 0, sizeof(*out));
    if (hdr[0] != 0xFF || (hdr[1] & 0xE0) != 0xE0) return 0;
    out->version       = (hdr[1] >> 3) & 0x03;   /* 3: MPEG-1, 2: MPEG-2, 0: MPEG-2.5 */
    int layer          = (hdr[1] >> 1) & 0x03;
    out->crc_protected = !(hdr[1] & 0x01);
    if (out->version == 1 || layer != 1) return 0;
    out->lsf           = (out->version != 3);

    int br_idx        = (hdr[2] >> 4) & 0x0F;
    int sr_idx        = (hdr[2] >> 2) & 0x03;
    out->padding      = (hdr[2] >> 1) & 0x01;
    out->channel_mode = (hdr[3] >> 6) & 0x03;
    out->mode_ext     = (hdr[3] >> 4) & 0x03;
    out->bitrate      = (out->lsf ? BITRATE_LSF : BITRATE_TAB)[br_idx] * 1000;
    out->sample_rate  = SAMPLERATE_TAB[sr_idx] >> (out->version == 3 ? 0 : out->version == 2 ? 1 : 2);
    out->sr_index     = sr_idx + (out->version == 3 ? 0 : out->version == 2 ? 3 : 6);
    out->channels     = (out->channel_mode == 3) ? 1 : 2;
    if (out->bitrate == 0 || out->sample_rate == 0) return 0;

    out->frame_size     = (((out->lsf ? 72 : 144) * out->bitrate) / out->sample_rate) + out->padding;
    out->side_info_size = out->lsf ? ((out->channels == 1) ? 9 : 17) : ((out->channels == 1) ? 17 : 32);
    out->valid          = 1;
    return 1;
}

static void unpack_side_info(const uint8_t *buf, const Mp3FrameHeader *hdr, SideInfo *si) {
    memset(si, 0, sizeof(*si));
    BitReader br = { buf, 0, hdr->side_info_size * 8 };
    if (hdr->lsf) {
        /* MPEG-2: a shorter reservoir pointer, no scalefactor sharing, one granule */
        si->main_data_begin = (int)read_bits(&br, 8);
        read_bits(&br, (hdr->channels == 1) ? 1 : 2);
    } else {
        si->main_data_begin = (int)read_bits(&br, 9);
        read_bits(&br, (hdr->channels == 1) ? 5 : 3);
        for (int ch = 0; ch < hdr->channels; ch++)
            for (int band = 0; band < 4; band++)
                si->scfsi[ch][band] = (int)read_bits(&br, 1);
    }

    for (int gr = 0; gr < (hdr->lsf ? 1 : 2); gr++) {
        for (int ch = 0; ch < hdr->channels; ch++) {
            GranuleInfo *g = &si->gr[gr][ch];
            g->part2_3_length    = (int)read_bits(&br, 12);
            g->big_values        = (int)read_bits(&br, 9);
            g->global_gain       = (int)read_bits(&br, 8);
            g->scalefac_compress = (int)read_bits(&br, hdr->lsf ? 9 : 4);
            g->window_switching  = (int)read_bits(&br, 1);
            if (g->window_switching) {
                g->block_type       = (int)read_bits(&br, 2);
                g->mixed_block      = (int)read_bits(&br, 1);
                g->table_select[0]  = (int)read_bits(&br, 5);
                g->table_select[1]  = (int)read_bits(&br, 5);
                g->subblock_gain[0] = (int)read_bits(&br, 3);
                g->subblock_gain[1] = (int)read_bits(&br, 3);
                g->subblock_gain[2] = (int)read_bits(&br, 3);
                /* Implicit region boundaries: region1 starts at line 36, no region2 */
                g->region0_count    = (g->block_type == 2 && !g->mixed_block) ? 8 : 7;
                g->region1_count    = 20 - g->region0_count;
            } else {
                g->block_type      = 0;
                g->table_select[0] = (int)read_bits(&br, 5);
                g->table_select[1] = (int)read_bits(&br, 5);
                g->table_select[2] = (int)read_bits(&br, 5);
                g->region0_count   = (int)read_bits(&br, 4);
                g->region1_count   = (int)read_bits(&br, 3);
            }
            g->preflag            = hdr->lsf ? 0 : (int)read_bits(&br, 1);   /* MPEG-2: from scalefac_compress */
            g->scalefac_scale     = (int)read_bits(&br, 1);
            g->count1table_select = (int)read_bits(&br, 1);
        }
    }
}

static int is_short_block(const GranuleInfo *g) {
    return g->window_switching && g->block_type == 2;
}

/* A mixed block codes its first 36 lines with long bands, the rest with short
 * ones: how many long bands that is (MPEG-1 8, MPEG-2 6), and the first short band */
static int mixed_long_bands(const int *sfb_l) {
    int n = 0;
    while (sfb_l[n] < 36) n++;
    return n;
}

static int mixed_short_start(const int *sfb_s) {
    int s = 0;
    while (3 * sfb_s[s] < 36) s++;
    return s;
}

/* Stage 2: part2 (scalefactors). With scfsi set, granule 1 keeps granule 0's values. */
static void read_scalefactors(BitReader *br, const GranuleInfo *g, int gr, const int scfsi[4],
                              int scf_l[22], int scf_s[13][3]) {
    int slen1 = SLEN1_TAB[g->scalefac_compress & 0x0F];
    int slen2 = SLEN2_TAB[g->scalefac_compress & 0x0F];
    if (is_short_block(g)) {
        memset(scf_l, 0, sizeof(int) * 22);
        memset(scf_s, 0, sizeof(int) * 13 * 3);
        int sfb = 0;
        if (g->mixed_block) {
            for (int l = 0; l < 8; l++) scf_l[l] = (int)read_bits(br, slen1);
            sfb = 3;
        }
        for (; sfb < 6; sfb++)
            for (int win = 0; win < 3; win++) scf_s[sfb][win] = (int)read_bits(br, slen1);
        for (sfb = 6; sfb < 12; sfb++)
            for (int win = 0; win < 3; win++) scf_s[sfb][win] = (int)read_bits(br, slen2);
    } else {
        static const int BAND_START[5] = { 0, 6, 11, 16, 21 };
        for (int band = 0; band < 4; band++) {
            if (gr == 1 && scfsi[band]) continue;
            int slen = (band < 2) ? slen1 : slen2;
            for (int sfb = BAND_START[band]; sfb < BAND_START[band + 1]; sfb++)
                scf_l[sfb] = (int)read_bits(br, slen);
        }
        scf_l[21] = 0;
    }
}

/* MPEG-2 scalefactors: four groups of bands, each with its own length, both
 * packed into scalefac_compress, which is coded another way for the right channel
 * of intensity stereo. For that channel *max gets, per band, the all-ones value
 * of its length: an intensity position that may not be used. */
static void read_scalefactors_lsf(BitReader *br, GranuleInfo *g, int is_right, const int *sfb_l, const int *sfb_s,
                                  int scf_l[22], int scf_s[13][3], int max_l[22], int max_s[13]) {
    int sfc = g->scalefac_compress, slen[4] = { 0, 0, 0, 0 }, tab;
    if (!is_right) {
        if (sfc < 400)      { slen[0] = (sfc >> 4) / 5; slen[1] = (sfc >> 4) % 5; slen[2] = (sfc & 15) >> 2; slen[3] = sfc & 3; tab = 0; }
        else if (sfc < 500) { sfc -= 400; slen[0] = (sfc >> 2) / 5; slen[1] = (sfc >> 2) % 5; slen[2] = sfc & 3; tab = 1; }
        else                { sfc -= 500; slen[0] = sfc / 3; slen[1] = sfc % 3; g->preflag = 1; tab = 2; }
    } else {
        int isc = sfc >> 1;
        if (isc < 180)      { slen[0] = isc / 36; slen[1] = (isc % 36) / 6; slen[2] = isc % 6; tab = 3; }
        else if (isc < 244) { isc -= 180; slen[0] = (isc & 63) >> 4; slen[1] = (isc & 15) >> 2; slen[2] = isc & 3; tab = 4; }
        else                { isc -= 244; slen[0] = isc / 3; slen[1] = isc % 3; tab = 5; }
    }
    int kind = !is_short_block(g) ? 0 : g->mixed_block ? 2 : 1;
    int val[40], top[40], n = 0;
    for (int grp = 0; grp < 4; grp++)
        for (int k = 0; k < NR_OF_SFB[tab][kind][grp]; k++) {
            val[n] = slen[grp] ? (int)read_bits(br, slen[grp]) : 0;
            top[n++] = (1 << slen[grp]) - 1;
        }
    memset(scf_l, 0, sizeof(int) * 22);
    memset(scf_s, 0, sizeof(int) * 13 * 3);
    for (int b = 0; b < 22; b++) max_l[b] = -1;
    for (int b = 0; b < 13; b++) max_s[b] = -1;
    int at = 0, sfb = 0;
    if (kind != 1) {
        int n_long = (kind == 0) ? 21 : mixed_long_bands(sfb_l);
        for (; sfb < n_long && at < n; sfb++, at++) { scf_l[sfb] = val[at]; max_l[sfb] = top[at]; }
        max_l[21] = max_l[20];   /* the last band, never coded, follows the one before */
        sfb = mixed_short_start(sfb_s);
    }
    if (kind != 0) {
        for (; sfb < 12 && at + 2 < n; sfb++, at += 3) {
            for (int win = 0; win < 3; win++) scf_s[sfb][win] = val[at + win];
            max_s[sfb] = top[at];
        }
        max_s[12] = max_s[11];
    }
}

/* Stage 2: part3 (Huffman coded spectrum). Returns the count of decoded lines. */
static int decode_huffman(BitReader *br, const GranuleInfo *g, const int *sfb_l, const int *sfb_s, int end_bit, int is[576]) {
    memset(is, 0, sizeof(int) * 576);
    int bv_limit = g->big_values * 2;
    if (bv_limit > 576) bv_limit = 576;

    int r1_start, r2_start;
    if (g->window_switching) {
        /* Implicit: after 3 short bands, 36 mixed lines, or 8 long bands (MPEG-1: all line 36) */
        r1_start = (g->block_type == 2 && !g->mixed_block) ? 3 * sfb_s[3] : g->mixed_block ? 36 : sfb_l[8];
        r2_start = 576;
    } else {
        int r1 = g->region0_count + 1, r2 = g->region0_count + g->region1_count + 2;
        r1_start = sfb_l[r1 > 22 ? 22 : r1];
        r2_start = sfb_l[r2 > 22 ? 22 : r2];
    }

    int idx = 0;
    for (; idx < bv_limit && br->bit_pos < end_bit; idx += 2) {
        int reg = (idx < r1_start) ? 0 : ((idx < r2_start) ? 1 : 2);
        int tab = g->table_select[reg];
        if (tab == 0 || tab == 4 || tab == 14) continue;
        int linbits = HUFF_LINBITS[tab];
        int src = (tab >= 24) ? 24 : ((tab >= 16) ? 16 : tab);
        int v = huff_decode(br, src);
        int x = v >> 4, y = v & 15;
        if (x == 15 && linbits) x += (int)read_bits(br, linbits);
        if (x && read_bits(br, 1)) x = -x;
        if (y == 15 && linbits) y += (int)read_bits(br, linbits);
        if (y && read_bits(br, 1)) y = -y;
        is[idx] = x;
        is[idx + 1] = y;
    }

    int count1_tab = 32 + g->count1table_select;
    while (idx + 4 <= 576 && br->bit_pos < end_bit) {
        int v = huff_decode(br, count1_tab);
        int q[4] = { (v >> 3) & 1, (v >> 2) & 1, (v >> 1) & 1, v & 1 };
        for (int j = 0; j < 4; j++)
            if (q[j] && read_bits(br, 1)) q[j] = -q[j];
        if (br->bit_pos > end_bit) break; /* quad overran part3: discard it */
        for (int j = 0; j < 4; j++) is[idx + j] = q[j];
        idx += 4;
    }
    br->bit_pos = end_bit;
    return idx;
}

static inline float pow2_quarter(int q) {
    int idx = q + 384;
    if ((unsigned)idx < 512u) return g_pow2_q[idx];
    return powf(2.0f, (float)q * 0.25f);
}

/* Stage 3: requantize to xr[] in decoded order (short blocks: window-major per band) */
static void requantize_granule(const GranuleInfo *g, const int *sfb_l, const int *sfb_s,
                               const int scf_l[22], const int scf_s[13][3],
                               const int is[576], int nonzero, float xr[576]) {
    int mult_q = g->scalefac_scale ? 4 : 2;
    int base_q = g->global_gain - 210;
    memset(xr, 0, sizeof(float) * 576);

    int long_end = is_short_block(g) ? (g->mixed_block ? 36 : 0) : 576;
    for (int sfb = 0; sfb < 22 && sfb_l[sfb] < long_end && sfb_l[sfb] < nonzero; sfb++) {
        int scf = scf_l[sfb] + (g->preflag ? PRETAB[sfb] : 0);
        float gain = pow2_quarter(base_q - mult_q * scf);
        for (int i = sfb_l[sfb]; i < sfb_l[sfb + 1] && i < nonzero; i++) {
            int v = is[i], mag = (v < 0) ? -v : v;
            if (mag > 8207) mag = 8207;
            xr[i] = ((v < 0) ? -g_pow43[mag] : g_pow43[mag]) * gain;
        }
    }
    if (!is_short_block(g)) return;

    for (int sfb = g->mixed_block ? mixed_short_start(sfb_s) : 0; sfb < 13; sfb++) {
        int width = sfb_s[sfb + 1] - sfb_s[sfb];
        for (int win = 0; win < 3; win++) {
            float gain = pow2_quarter(base_q - 8 * g->subblock_gain[win] - mult_q * scf_s[sfb][win]);
            int base = 3 * sfb_s[sfb] + win * width;
            for (int i = base; i < base + width && i < nonzero; i++) {
                int v = is[i], mag = (v < 0) ? -v : v;
                if (mag > 8207) mag = 8207;
                xr[i] = ((v < 0) ? -g_pow43[mag] : g_pow43[mag]) * gain;
            }
        }
    }
}

/* The left and right gains of intensity position pos, or 0 when pos may not be
 * used and the band keeps its mid/side or left/right coding. MPEG-1 pans with
 * tan(pos * pi / 12); MPEG-2 steps one side down by 2^(-1/4) or 2^(-1/2) per
 * step, and the all-ones value of the band's scalefactor length (max) is illegal. */
static int intensity_gains(const Mp3FrameHeader *hdr, const GranuleInfo *g_right, int pos, int max,
                           float *kl, float *kr) {
    if (!hdr->lsf) {
        if (pos >= 7) return 0;
        *kl = g_is_ratio[pos][0];
        *kr = g_is_ratio[pos][1];
        return 1;
    }
    if (pos == max) return 0;
    float io = (g_right->scalefac_compress & 1) ? 0.70710678f : 0.84089642f;
    *kl = *kr = 1.0f;
    if (pos & 1) *kl = powf(io, (float)((pos + 1) / 2));
    else if (pos) *kr = powf(io, (float)(pos / 2));
    return 1;
}

static void apply_intensity(float xr[2][576], int start, int len, float kl, float kr, uint8_t done[576]) {
    for (int i = start; i < start + len; i++) {
        float m = xr[0][i];
        xr[0][i] = m * kl;
        xr[1][i] = m * kr;
        done[i] = 1;
    }
}

/* Long bands from the first above the right channel's last nonzero one, up to sfb_end */
static void intensity_long(const Mp3FrameHeader *hdr, const GranuleInfo *g_right, float xr[2][576],
                           const int *sfb_l, int sfb_end, const int scf_l[22], const int max_l[22],
                           uint8_t done[576]) {
    int max_sfb = -1;
    for (int sfb = 0; sfb < sfb_end; sfb++)
        for (int i = sfb_l[sfb]; i < sfb_l[sfb + 1]; i++)
            if (xr[1][i] != 0.0f) { max_sfb = sfb; break; }
    for (int sfb = max_sfb + 1; sfb < sfb_end; sfb++) {
        int b = sfb < 21 ? sfb : 20;
        float kl, kr;
        if (intensity_gains(hdr, g_right, scf_l[b], max_l[b], &kl, &kr))
            apply_intensity(xr, sfb_l[sfb], sfb_l[sfb + 1] - sfb_l[sfb], kl, kr, done);
    }
}

/* Joint stereo: intensity bands first, then mid/side on all the others.
 * max_l / max_s hold MPEG-2's illegal intensity positions per band. */
static void process_stereo(const Mp3FrameHeader *hdr, const GranuleInfo *g_right, const int *sfb_l,
                           const int *sfb_s, const int scf_l[22], const int scf_s[13][3],
                           const int max_l[22], const int max_s[13], float xr[2][576]) {
    if (hdr->channels != 2 || hdr->channel_mode != 1) return;
    uint8_t done[576];
    memset(done, 0, sizeof(done));

    if (hdr->mode_ext & 0x01) {
        if (is_short_block(g_right)) {
            int sfb_start = g_right->mixed_block ? mixed_short_start(sfb_s) : 0, any_short = 0;
            for (int win = 0; win < 3; win++) {
                int max_sfb = sfb_start - 1;
                for (int sfb = sfb_start; sfb < 13; sfb++) {
                    int width = sfb_s[sfb + 1] - sfb_s[sfb], base = 3 * sfb_s[sfb] + win * width;
                    for (int i = base; i < base + width; i++)
                        if (xr[1][i] != 0.0f) { max_sfb = sfb; break; }
                }
                if (max_sfb >= sfb_start) any_short = 1;
                for (int sfb = max_sfb + 1; sfb < 13; sfb++) {
                    int width = sfb_s[sfb + 1] - sfb_s[sfb], b = sfb < 12 ? sfb : 11;
                    float kl, kr;
                    if (intensity_gains(hdr, g_right, scf_s[b][win], max_s[b], &kl, &kr))
                        apply_intensity(xr, 3 * sfb_s[sfb] + win * width, width, kl, kr, done);
                }
            }
            if (g_right->mixed_block && !any_short)
                intensity_long(hdr, g_right, xr, sfb_l, mixed_long_bands(sfb_l), scf_l, max_l, done);
        } else {
            intensity_long(hdr, g_right, xr, sfb_l, 22, scf_l, max_l, done);
        }
    }
    if (hdr->mode_ext & 0x02) {
        const float inv_sqrt2 = 0.70710678f;
        for (int i = 0; i < 576; i++) {
            if (done[i]) continue;
            float m = xr[0][i], s = xr[1][i];
            xr[0][i] = (m + s) * inv_sqrt2;
            xr[1][i] = (m - s) * inv_sqrt2;
        }
    }
}


/* Short bands are coded window-by-window; the IMDCT wants them interleaved (3*k + win) */
static void reorder_short(const GranuleInfo *g, const int *sfb_s, float xr[576]) {
    if (!is_short_block(g)) return;
    float tmp[576];
    int sfb_first = g->mixed_block ? mixed_short_start(sfb_s) : 0;
    for (int sfb = sfb_first; sfb < 13; sfb++) {
        int start = sfb_s[sfb], width = sfb_s[sfb + 1] - start;
        for (int win = 0; win < 3; win++)
            for (int i = 0; i < width; i++)
                tmp[3 * (start + i) + win] = xr[3 * start + win * width + i];
    }
    int first = 3 * sfb_s[sfb_first];
    memcpy(&xr[first], &tmp[first], sizeof(float) * (576 - first));
}

static void antialias(const GranuleInfo *g, float xr[576]) {
    int sb_limit = 32;
    if (is_short_block(g)) {
        if (!g->mixed_block) return;
        sb_limit = 2;
    }
    for (int sb = 1; sb < sb_limit; sb++) {
        for (int i = 0; i < 8; i++) {
            float lo = xr[18 * sb - 1 - i], hi = xr[18 * sb + i];
            xr[18 * sb - 1 - i] = lo * g_alias_cs[i] - hi * g_alias_ca[i];
            xr[18 * sb + i]     = hi * g_alias_cs[i] + lo * g_alias_ca[i];
        }
    }
}

void imdct_granule(Mp3Decoder *dec, int ch, const GranuleInfo *g, const float xr[576], float sb_samples[18][32]) {
    for (int sb = 0; sb < 32; sb++) {
        const float *X = &xr[sb * 18];
        int win_type = g->window_switching ? g->block_type : 0;
        if (win_type == 2 && g->mixed_block && sb < 2) win_type = 0;

        float raw_out[36];
        memset(raw_out, 0, sizeof(raw_out));
        int silent = 1;
        for (int k = 0; k < 18; k++) if (X[k] != 0.0f) { silent = 0; break; }
        if (!silent && win_type == 2) {
            for (int w = 0; w < 3; w++) {
                for (int n = 0; n < 12; n++) {
                    float sum = 0.0f;
                    for (int k = 0; k < 6; k++) sum += X[3 * k + w] * g_imdct_cos12[n][k];
                    raw_out[6 + w * 6 + n] += sum * g_imdct_win[2][n];
                }
            }
        } else if (!silent) {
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

void polyphase_synthesis(Mp3Decoder *dec, int ch, int channels, const float sb_samples[18][32], int at) {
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
            /* Clamped while still a float: a damaged frame can give values no int
             * holds, or NaN, and converting those is undefined */
            float scaled = pcm_f * 32768.0f, hi = pcm_f * 8388608.0f;
            int32_t val, val24;
            if (scaled >= 32767.0f)      val = 32767;
            else if (scaled > -32768.0f) val = (int32_t)(scaled + (scaled >= 0.0f ? 0.5f : -0.5f));
            else                         val = -32768;
            if (hi >= 8388607.0f)        val24 = 8388607;
            else if (hi > -8388608.0f)   val24 = (int32_t)(hi + (hi >= 0.0f ? 0.5f : -0.5f));
            else                         val24 = -8388608;
            int k = at + (s * 32 + j) * channels + ch;
            dec->pcm_out[k] = (int16_t)val;
            dec->pcm24[k] = val24;
        }
    }
    dec->synth_offset[ch] = offset;
}

/* Spectrum display: the magnitude of each subband's 18 lines (IMDCT input) */
void subband_meter(Mp3Decoder *dec, const float xr[576]) {
    for (int sb = 0; sb < 32; sb++) {
        float e = 0.0f;
        for (int k = 0; k < 18; k++) e += fabsf(xr[sb * 18 + k]);
        /* -55 dB .. -5 dB of subband magnitude mapped onto the bar height */
        float norm = (20.0f * log10f(e + 1e-6f) + 55.0f) / 50.0f;
        if (norm < 0.0f) norm = 0.0f;
        if (norm > 1.0f) norm = 1.0f;
        dec->subband_energy[sb] = dec->subband_energy[sb] * 0.65f + norm * 0.35f;
    }
}

/* Decodes one frame into dec->pcm_out. Returns 0 (and outputs silence) when the bit
 * reservoir does not yet hold the bytes this frame references, e.g. right after a seek. */
int decode_mp3_frame(Mp3Decoder *dec, const uint8_t *frame_bytes, const Mp3FrameHeader *hdr, int first_gr) {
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
    int have_data = si.main_data_begin <= dec->res_len;
    int back_bytes = have_data ? si.main_data_begin : dec->res_len;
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

    int granules = hdr->lsf ? 1 : 2;
    int out = first_gr * 576 * hdr->channels;
    if (!have_data) {
        memset(&dec->pcm_out[out], 0, sizeof(int16_t) * 576 * (size_t)(granules * hdr->channels));
        memset(&dec->pcm24[out], 0, sizeof(int32_t) * 576 * (size_t)(granules * hdr->channels));
        return 0;
    }

    const int *sfb_l = SFB_LONG[hdr->sr_index];
    const int *sfb_s = SFB_SHORT[hdr->sr_index];
    int scf_l[2][22], scf_s[2][13][3], max_l[22], max_s[13];
    memset(scf_l, 0, sizeof(scf_l));
    memset(scf_s, 0, sizeof(scf_s));
    for (int b = 0; b < 22; b++) max_l[b] = -1;
    for (int b = 0; b < 13; b++) max_s[b] = -1;

    BitReader br = { work_buf, 0, total_bytes * 8 };
    for (int gr = 0; gr < granules; gr++) {
        float xr[2][576];
        memset(xr, 0, sizeof(xr));
        for (int ch = 0; ch < hdr->channels; ch++) {
            GranuleInfo *g = &si.gr[gr][ch];
            int end_bit = br.bit_pos + g->part2_3_length;
            if (end_bit > br.max_bits) end_bit = br.max_bits;
            int is[576], unused_l[22], unused_s[13];
            int is_right = (ch == 1 && hdr->channel_mode == 1 && (hdr->mode_ext & 1));
            if (hdr->lsf) read_scalefactors_lsf(&br, g, is_right, sfb_l, sfb_s, scf_l[ch], scf_s[ch],
                                                is_right ? max_l : unused_l, is_right ? max_s : unused_s);
            else          read_scalefactors(&br, g, gr, si.scfsi[ch], scf_l[ch], scf_s[ch]);
            int nonzero = decode_huffman(&br, g, sfb_l, sfb_s, end_bit, is);
            requantize_granule(g, sfb_l, sfb_s, scf_l[ch], scf_s[ch], is, nonzero, xr[ch]);
        }
        process_stereo(hdr, &si.gr[gr][1], sfb_l, sfb_s, scf_l[1], scf_s[1], max_l, max_s, xr);

        for (int ch = 0; ch < hdr->channels; ch++) {
            reorder_short(&si.gr[gr][ch], sfb_s, xr[ch]);
            antialias(&si.gr[gr][ch], xr[ch]);
        }
        if (hdr->channels == 2) {
            float mix[576];
            for (int i = 0; i < 576; i++) mix[i] = (fabsf(xr[0][i]) + fabsf(xr[1][i])) * 0.5f;
            subband_meter(dec, mix);
        } else {
            subband_meter(dec, xr[0]);
        }
        for (int ch = 0; ch < hdr->channels; ch++) {
            float sb_samples[18][32];
            imdct_granule(dec, ch, &si.gr[gr][ch], xr[ch], sb_samples);
            polyphase_synthesis(dec, ch, hdr->channels, sb_samples, out + gr * 576 * hdr->channels);
        }
    }
    return 1;
}

