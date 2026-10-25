/*
 * ISO/IEC 11172-3 From-Scratch MP3 Decoder & Zero-Library Graphical Player
 * Wayland / Xwayland Ready + Standalone GUI Launch (No CLI args required)
 *
 * Compile: gcc player.c -o mp3_player -lm -O2
 * Run:     ./mp3_player [file.mp3]
 * Test:    ./mp3_player --decode in.mp3 out.raw   (headless, raw s16le PCM)
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <time.h>
#include <errno.h>
#include <signal.h>

#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#ifdef __linux__
#include <linux/soundcard.h>
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* The X window is a canvas larger than the player panel: the pixel art pokes out
 * past the panel edges into the margin, and the SHAPE extension cuts away every
 * margin pixel that was not drawn. */
#define PANEL_X 32
#define PANEL_Y 72
#define PANEL_W 720
#define PANEL_H 448
#define GUI_W (PANEL_X + PANEL_W + 32)
#define GUI_H (PANEL_Y + PANEL_H + 40)

#include "pixel_art.h"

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
/* Scalefactor band boundaries, indexed by sample rate index (44.1k, 48k, 32k) */
static const int SFB_LONG[3][23] = {
    { 0, 4, 8, 12, 16, 20, 24, 30, 36, 44, 52, 62, 74, 90, 110, 134, 162, 196, 238, 288, 342, 418, 576 },
    { 0, 4, 8, 12, 16, 20, 24, 30, 36, 42, 50, 60, 72, 88, 106, 128, 156, 190, 230, 276, 330, 384, 576 },
    { 0, 4, 8, 12, 16, 20, 24, 30, 36, 44, 54, 66, 82, 102, 126, 156, 194, 240, 296, 364, 448, 550, 576 }
};
static const int SFB_SHORT[3][14] = {
    { 0, 4, 8, 12, 16, 22, 30, 40, 52, 66, 84, 106, 136, 192 },
    { 0, 4, 8, 12, 16, 22, 28, 38, 50, 64, 80, 100, 126, 192 },
    { 0, 4, 8, 12, 16, 22, 30, 42, 58, 78, 104, 138, 180, 192 }
};
static const int HUFF_LINBITS[32] = {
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
static const uint16_t HUFF32_CODE[16] = {
    1, 5, 4, 5, 6, 5, 4, 4, 7, 3, 6, 0, 7, 2, 3, 1,
};
static const uint8_t HUFF32_LEN[16] = {
    1, 4, 4, 5, 4, 6, 5, 6, 4, 5, 5, 6, 5, 6, 6, 6,
};
static const uint16_t HUFF33_CODE[16] = {
    15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0,
};
static const uint8_t HUFF33_LEN[16] = {
    4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
};

typedef struct {
    const uint16_t *code;
    const uint8_t *len;
    int dim;
} HuffSource;

static const HuffSource HUFF_SRC[34] = {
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
static float g_imdct_win[4][36];
static float g_imdct_cos36[36][18];
static float g_imdct_cos12[12][6];
static float g_synth_cos[64][32];
static float g_synth_win[512];
static float g_alias_cs[8], g_alias_ca[8];
static float g_is_ratio[7][2];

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
    int sr_index;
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

static void init_dsp_tables(void) {
    for (int t = 0; t < 34; t++) if (HUFF_SRC[t].code) build_huff_tree(t);

    for (int i = 0; i < 8208; i++) g_pow43[i] = (float)pow((double)i, 4.0 / 3.0);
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
}

/* ============================================================================
 * STAGES 1 - 5: MP3 BITSTREAM PARSER & DSP ENGINE
 * ============================================================================ */

static uint32_t id3_size(const uint8_t *p, int syncsafe) {
    if (syncsafe)
        return ((uint32_t)(p[0] & 0x7F) << 21) | ((uint32_t)(p[1] & 0x7F) << 14) |
               ((uint32_t)(p[2] & 0x7F) << 7)  |  (uint32_t)(p[3] & 0x7F);
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* Copy the printable ASCII of an ID3 text frame (any encoding) into out */
static void id3_text(const uint8_t *p, size_t len, char *out, size_t out_max) {
    size_t n = 0;
    for (size_t i = 1; i < len && n + 1 < out_max; i++) {
        uint8_t c = p[i];
        if (c >= 32 && c <= 126) out[n++] = (char)c;
    }
    while (n > 0 && out[n - 1] == ' ') n--;
    out[n] = '\0';
}

static size_t parse_id3v2(const uint8_t *data, size_t size, char *title, size_t title_max) {
    if (size < 10 || data[0] != 'I' || data[1] != 'D' || data[2] != '3') return 0;
    int ver = data[3];
    size_t tag_end = 10 + id3_size(&data[6], 1) + ((data[5] & 0x10) ? 10 : 0);
    if (tag_end > size) tag_end = size;

    size_t pos = 10;
    if ((data[5] & 0x40) && ver >= 3 && pos + 4 <= tag_end)
        pos += (ver == 4) ? id3_size(&data[pos], 1) : 4 + id3_size(&data[pos], 0);

    char tit[64] = "", art[64] = "";
    int id_len = (ver == 2) ? 3 : 4, hdr_len = (ver == 2) ? 6 : 10;
    while (pos + hdr_len <= tag_end && data[pos] != 0) {
        size_t fsize;
        if (ver == 2) fsize = ((size_t)data[pos + 3] << 16) | ((size_t)data[pos + 4] << 8) | data[pos + 5];
        else          fsize = id3_size(&data[pos + 4], ver == 4);
        if (fsize == 0 || pos + hdr_len + fsize > tag_end) break;
        const uint8_t *body = &data[pos + hdr_len];
        if (!memcmp(&data[pos], ver == 2 ? "TT2" : "TIT2", id_len)) id3_text(body, fsize, tit, sizeof(tit));
        if (!memcmp(&data[pos], ver == 2 ? "TP1" : "TPE1", id_len)) id3_text(body, fsize, art, sizeof(art));
        pos += hdr_len + fsize;
    }
    if (tit[0] && art[0]) snprintf(title, title_max, "%s - %s", art, tit);
    else if (tit[0])      snprintf(title, title_max, "%s", tit);
    return tag_end;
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
    out->sr_index     = sr_idx;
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
            g->preflag            = (int)read_bits(&br, 1);
            g->scalefac_scale     = (int)read_bits(&br, 1);
            g->count1table_select = (int)read_bits(&br, 1);
        }
    }
}

static int is_short_block(const GranuleInfo *g) {
    return g->window_switching && g->block_type == 2;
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

/* Stage 2: part3 (Huffman coded spectrum). Returns the count of decoded lines. */
static int decode_huffman(BitReader *br, const GranuleInfo *g, const int *sfb_l, int end_bit, int is[576]) {
    memset(is, 0, sizeof(int) * 576);
    int bv_limit = g->big_values * 2;
    if (bv_limit > 576) bv_limit = 576;

    int r1_start, r2_start;
    if (g->window_switching) {
        r1_start = 36;
        r2_start = 576;
    } else {
        int r1 = g->region0_count + 1, r2 = g->region0_count + g->region1_count + 2;
        r1_start = sfb_l[r1 > 22 ? 22 : r1];
        r2_start = sfb_l[r2 > 22 ? 22 : r2];
    }

    int idx = 0;
    for (; idx < bv_limit; idx += 2) {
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

/* Stage 3: requantize to xr[] in decoded order (short blocks: window-major per band) */
static void requantize_granule(const GranuleInfo *g, const int *sfb_l, const int *sfb_s,
                               const int scf_l[22], const int scf_s[13][3],
                               const int is[576], int nonzero, float xr[576]) {
    float mult     = g->scalefac_scale ? 1.0f : 0.5f;
    float base_exp = 0.25f * (g->global_gain - 210.0f);
    memset(xr, 0, sizeof(float) * 576);

    int long_end = is_short_block(g) ? (g->mixed_block ? sfb_l[8] : 0) : 576;
    for (int sfb = 0; sfb < 22 && sfb_l[sfb] < long_end && sfb_l[sfb] < nonzero; sfb++) {
        int scf = scf_l[sfb] + (g->preflag ? PRETAB[sfb] : 0);
        float gain = powf(2.0f, base_exp - mult * (float)scf);
        for (int i = sfb_l[sfb]; i < sfb_l[sfb + 1] && i < nonzero; i++) {
            int v = is[i], mag = (v < 0) ? -v : v;
            if (mag > 8207) mag = 8207;
            xr[i] = ((v < 0) ? -g_pow43[mag] : g_pow43[mag]) * gain;
        }
    }
    if (!is_short_block(g)) return;

    for (int sfb = g->mixed_block ? 3 : 0; sfb < 13; sfb++) {
        int width = sfb_s[sfb + 1] - sfb_s[sfb];
        for (int win = 0; win < 3; win++) {
            float gain = powf(2.0f, base_exp - 2.0f * g->subblock_gain[win] - mult * (float)scf_s[sfb][win]);
            int base = 3 * sfb_s[sfb] + win * width;
            for (int i = base; i < base + width && i < nonzero; i++) {
                int v = is[i], mag = (v < 0) ? -v : v;
                if (mag > 8207) mag = 8207;
                xr[i] = ((v < 0) ? -g_pow43[mag] : g_pow43[mag]) * gain;
            }
        }
    }
}

static void apply_intensity(float xr[2][576], int start, int len, int is_pos, uint8_t done[576]) {
    if (is_pos >= 7) return; /* illegal position: band stays MS/LR coded */
    float kl = g_is_ratio[is_pos][0], kr = g_is_ratio[is_pos][1];
    for (int i = start; i < start + len; i++) {
        float m = xr[0][i];
        xr[0][i] = m * kl;
        xr[1][i] = m * kr;
        done[i] = 1;
    }
}

/* Intensity stereo over long bands [0, sfb_end): bands above the right channel's
 * last non-zero band take their position from the right channel's scalefactors. */
static void intensity_long(float xr[2][576], const int *sfb_l, int sfb_end,
                           const int scf_l[22], uint8_t done[576]) {
    int max_sfb = -1;
    for (int sfb = 0; sfb < sfb_end; sfb++)
        for (int i = sfb_l[sfb]; i < sfb_l[sfb + 1]; i++)
            if (xr[1][i] != 0.0f) { max_sfb = sfb; break; }
    for (int sfb = max_sfb + 1; sfb < sfb_end; sfb++)
        apply_intensity(xr, sfb_l[sfb], sfb_l[sfb + 1] - sfb_l[sfb], scf_l[sfb < 21 ? sfb : 20], done);
}

static void process_stereo(const Mp3FrameHeader *hdr, const GranuleInfo *g_right, const int *sfb_l,
                           const int *sfb_s, const int scf_l[22], const int scf_s[13][3], float xr[2][576]) {
    if (hdr->channels != 2 || hdr->channel_mode != 1) return;
    uint8_t done[576];
    memset(done, 0, sizeof(done));

    if (hdr->mode_ext & 0x01) {
        if (is_short_block(g_right)) {
            int sfb_start = g_right->mixed_block ? 3 : 0, any_short = 0;
            for (int win = 0; win < 3; win++) {
                int max_sfb = sfb_start - 1;
                for (int sfb = sfb_start; sfb < 13; sfb++) {
                    int width = sfb_s[sfb + 1] - sfb_s[sfb], base = 3 * sfb_s[sfb] + win * width;
                    for (int i = base; i < base + width; i++)
                        if (xr[1][i] != 0.0f) { max_sfb = sfb; break; }
                }
                if (max_sfb >= sfb_start) any_short = 1;
                for (int sfb = max_sfb + 1; sfb < 13; sfb++) {
                    int width = sfb_s[sfb + 1] - sfb_s[sfb];
                    apply_intensity(xr, 3 * sfb_s[sfb] + win * width, width, scf_s[sfb < 12 ? sfb : 11][win], done);
                }
            }
            if (g_right->mixed_block && !any_short) intensity_long(xr, sfb_l, 8, scf_l, done);
        } else {
            intensity_long(xr, sfb_l, 22, scf_l, done);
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
    int sfb_first = g->mixed_block ? 3 : 0;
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

static void imdct_granule(Mp3Decoder *dec, int ch, const GranuleInfo *g, const float xr[576], float sb_samples[18][32]) {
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
            float scaled = pcm_f * 32768.0f;
            int32_t val = (int32_t)(scaled + (scaled >= 0.0f ? 0.5f : -0.5f));
            if (val > 32767)  val = 32767;
            if (val < -32768) val = -32768;
            pcm_base[(s * 32 + j) * channels + ch] = (int16_t)val;
        }
    }
    dec->synth_offset[ch] = offset;
}

/* Decodes one frame into dec->pcm_out. Returns 0 (and outputs silence) when the bit
 * reservoir does not yet hold the bytes this frame references, e.g. right after a seek. */
static int decode_mp3_frame(Mp3Decoder *dec, const uint8_t *frame_bytes, const Mp3FrameHeader *hdr) {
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

    if (!have_data) {
        memset(dec->pcm_out, 0, sizeof(dec->pcm_out));
        return 0;
    }

    const int *sfb_l = SFB_LONG[hdr->sr_index];
    const int *sfb_s = SFB_SHORT[hdr->sr_index];
    int scf_l[2][22], scf_s[2][13][3];
    memset(scf_l, 0, sizeof(scf_l));
    memset(scf_s, 0, sizeof(scf_s));

    BitReader br = { work_buf, 0, total_bytes * 8 };
    for (int gr = 0; gr < 2; gr++) {
        float xr[2][576];
        for (int ch = 0; ch < hdr->channels; ch++) {
            const GranuleInfo *g = &si.gr[gr][ch];
            int end_bit = br.bit_pos + g->part2_3_length;
            if (end_bit > br.max_bits) end_bit = br.max_bits;
            int is[576];
            read_scalefactors(&br, g, gr, si.scfsi[ch], scf_l[ch], scf_s[ch]);
            int nonzero = decode_huffman(&br, g, sfb_l, end_bit, is);
            requantize_granule(g, sfb_l, sfb_s, scf_l[ch], scf_s[ch], is, nonzero, xr[ch]);
        }
        process_stereo(hdr, &si.gr[gr][1], sfb_l, sfb_s, scf_l[1], scf_s[1], xr);

        for (int ch = 0; ch < hdr->channels; ch++) {
            reorder_short(&si.gr[gr][ch], sfb_s, xr[ch]);
            antialias(&si.gr[gr][ch], xr[ch]);
        }
        for (int sb = 0; sb < 32; sb++) {
            float e = 0.0f;
            for (int k = 0; k < 18; k++) e += fabsf(xr[0][sb * 18 + k]);
            /* -55 dB .. -5 dB of subband magnitude mapped onto the bar height */
            float norm = (20.0f * log10f(e + 1e-6f) + 55.0f) / 50.0f;
            if (norm < 0.0f) norm = 0.0f;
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
    return 1;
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
        xr[0][active_sb * 18 + 2] = 0.035f * sinf(t * 6.0f);
        xr[1][active_sb * 18 + 2] = 0.035f * cosf(t * 6.0f);
        xr[0][2 * 18 + 4] = 0.025f;
        xr[1][2 * 18 + 4] = 0.025f;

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
    int sample_rate;
    int channels;
    int broken;
} RawAudioOut;

static void audio_init(RawAudioOut *ao, int sample_rate, int channels) {
    memset(ao, 0, sizeof(*ao));
    ao->oss_fd = -1;
    ao->sample_rate = sample_rate;
    ao->channels = channels;
#ifdef __linux__
    ao->oss_fd = open("/dev/dsp", O_WRONLY);
    if (ao->oss_fd >= 0) {
        int fmt = AFMT_S16_LE, chs = channels, rate = sample_rate;
        if (ioctl(ao->oss_fd, SNDCTL_DSP_SETFMT, &fmt) < 0 || fmt != AFMT_S16_LE ||
            ioctl(ao->oss_fd, SNDCTL_DSP_CHANNELS, &chs) < 0 || chs != channels ||
            ioctl(ao->oss_fd, SNDCTL_DSP_SPEED, &rate) < 0) {
            close(ao->oss_fd);
            ao->oss_fd = -1;
        } else {
            return;
        }
    }
#endif
    char cmd[320];
    snprintf(cmd, sizeof(cmd),
             "pw-cat -p --raw --format=s16 --channels=%d --rate=%d - 2>/dev/null || "
             "pacat --format=s16le --channels=%d --rate=%d 2>/dev/null || "
             "aplay -q -f S16_LE -c %d -r %d - 2>/dev/null",
             channels, sample_rate, channels, sample_rate, channels, sample_rate);
    ao->pipe_fp = popen(cmd, "w");
    if (ao->pipe_fp) {
        /* A small pipe keeps the GUI and the speakers within ~100 ms of each other */
        fcntl(fileno(ao->pipe_fp), F_SETPIPE_SZ, 16384);
    }
}

/* Returns 0 when there is no working sink, so the caller must pace playback itself */
static int audio_write(RawAudioOut *ao, const int16_t *pcm, int samples, int channels) {
    int fd = (ao->oss_fd >= 0) ? ao->oss_fd : (ao->pipe_fp ? fileno(ao->pipe_fp) : -1);
    if (fd < 0 || ao->broken) return 0;
    const uint8_t *p = (const uint8_t *)pcm;
    size_t left = (size_t)samples * channels * sizeof(int16_t);
    while (left > 0) {
        ssize_t r = write(fd, p, left);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { ao->broken = 1; return 0; }
        p += r;
        left -= (size_t)r;
    }
    return 1;
}

static void audio_close(RawAudioOut *ao) {
    if (ao->oss_fd >= 0) close(ao->oss_fd);
    if (ao->pipe_fp) pclose(ao->pipe_fp);
    ao->oss_fd = -1;
    ao->pipe_fp = NULL;
}

/* ============================================================================
 * PURE C SOFTWARE-RENDERED 32-BIT RGBA GRAPHICAL INTERFACE
 * ============================================================================ */

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static uint32_t g_fb[GUI_W * GUI_H];
/* Set for every pixel ever drawn; becomes the window's shape */
static uint8_t g_cover[GUI_W * GUI_H];

/* Palette lifted from the wallpaper: night-blue space, ice-white helmet glass,
 * and the yellow / pink / lime accents */
#define C_VOID      0x05070F
#define C_SHADOW    0x020308
#define C_OUTLINE   0x060918
#define C_SKY       0x14245C
#define C_TITLEBAR  0x0B1638
#define C_SCREEN    0x040818
#define C_PANEL     0x0A1230
#define C_PANEL_HOV 0x172A64
#define C_PANEL_HI  0x2B4A8A
#define C_PANEL_LO  0x060C24
#define C_SEG_OFF   0x121E44
#define C_RIM       0xA9C6F0
#define C_RIM_LO    0x4A63A8
#define C_WHITE     0xF2F8FF
#define C_ICE       0xDDF3FF
#define C_DIM       0x8FB3E8
#define C_MUTED     0x5470B0
#define C_CYAN      0x68D1FA
#define C_BLUE      0x2B6BE8
#define C_BLUE_LO   0x1A3F9A
#define C_YELLOW    0xF3E600
#define C_YELLOW_HI 0xFFF7A0
#define C_YELLOW_LO 0x9C8F00
#define C_LCD_GLOW  0x383913
#define C_LCD_OFF   0x10183A
#define C_PINK      0xFF6FA8
#define C_RED       0xD02A64
#define C_RED_LO    0x7A0F38
#define C_LIME      0xC6F45B

typedef struct { int x, y, w, h; } GuiRect;

/* Clickable layout in panel coordinates, shared by drawing and hit-testing */
#define PANEL_RECT(x, y, w, h) { PANEL_X + (x), PANEL_Y + (y), (w), (h) }
static const GuiRect R_MIN   = PANEL_RECT(422,   8,  22, 18);
static const GuiRect R_CLOSE = PANEL_RECT(448,   8,  22, 18);
static const GuiRect R_SEEK  = PANEL_RECT( 12, 320, 696, 26);
static const GuiRect R_BACK  = PANEL_RECT( 12, 356, 100, 48);
static const GuiRect R_PLAY  = PANEL_RECT(120, 356, 170, 48);
static const GuiRect R_FWD   = PANEL_RECT(298, 356, 100, 48);
static const GuiRect R_OPEN  = PANEL_RECT(406, 356, 190, 48);
static const GuiRect R_QUIT  = PANEL_RECT(604, 356, 104, 48);

/* Everything is drawn through gui_rect, clipped to g_clip */
static const GuiRect FULL_CLIP = { 0, 0, GUI_W, GUI_H };
static GuiRect g_clip = { 0, 0, GUI_W, GUI_H };

/* Pointer position for hover effects (-1 while outside the window), and the
 * control that was just used, drawn pushed in for a few frames */
static int g_mouse_x = -1, g_mouse_y = -1;
static const GuiRect *g_pressed;
static int g_pressed_frames;

static int in_rect(const GuiRect *r, int x, int y) {
    return x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h;
}

static int gui_hover(const GuiRect *r) {
    return in_rect(r, g_mouse_x, g_mouse_y);
}

/* Chunky 8x8 capitals for titles and headings, ASCII 32..95 */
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
    0x7E5A181818183C00ULL, 0xC6C6C6C6C6C67C00ULL, 0xC6C6C6C6C66C3800ULL, 0xC6C6D6FEFE6C4400ULL,
    0xC6C66C386CC6C600ULL, 0x6666663C18183C00ULL, 0xFE860C183062FE00ULL, 0x3C30303030303C00ULL,
    0xC06030180C060200ULL, 0x3C0C0C0C0C0C3C00ULL, 0x10386CC600000000ULL, 0x00000000000000FFULL
};

/* Small 5x7 font with lower case and a descender row, ASCII 32..126;
 * one byte per row, top row in the high byte, bit 4 = left column */
static const uint64_t FONT_5X8[95] = {
    0x0000000000000000ULL, 0x0404040404000400ULL, 0x0A0A000000000000ULL, 0x0A0A1F0A1F0A0A00ULL,
    0x040F140E051E0400ULL, 0x1819020408130300ULL, 0x0C12140815120D00ULL, 0x0404080000000000ULL,
    0x0204080808040200ULL, 0x0804020202040800ULL, 0x0004150E15040000ULL, 0x0004041F04040000ULL,
    0x00000000000C0408ULL, 0x0000001F00000000ULL, 0x00000000000C0C00ULL, 0x0001020408100000ULL,
    0x0E11131519110E00ULL, 0x040C040404040E00ULL, 0x0E11010204081F00ULL, 0x1F02040201110E00ULL,
    0x02060A121F020200ULL, 0x1F101E0101110E00ULL, 0x0608101E11110E00ULL, 0x1F01020408080800ULL,
    0x0E11110E11110E00ULL, 0x0E11110F01020C00ULL, 0x000C0C000C0C0000ULL, 0x000C0C000C040800ULL,
    0x0204081008040200ULL, 0x00001F001F000000ULL, 0x0804020102040800ULL, 0x0E11010204000400ULL,
    0x0E11010D15150E00ULL, 0x0E1111111F111100ULL, 0x1E11111E11111E00ULL, 0x0E11101010110E00ULL,
    0x1C12111111121C00ULL, 0x1F10101E10101F00ULL, 0x1F10101E10101000ULL, 0x0E11101711110F00ULL,
    0x1111111F11111100ULL, 0x0E04040404040E00ULL, 0x0702020202120C00ULL, 0x1112141814121100ULL,
    0x1010101010101F00ULL, 0x111B151511111100ULL, 0x1111191513111100ULL, 0x0E11111111110E00ULL,
    0x1E11111E10101000ULL, 0x0E11111115120D00ULL, 0x1E11111E14121100ULL, 0x0F10100E01011E00ULL,
    0x1F04040404040400ULL, 0x1111111111110E00ULL, 0x11111111110A0400ULL, 0x1111111515150A00ULL,
    0x11110A040A111100ULL, 0x1111110A04040400ULL, 0x1F01020408101F00ULL, 0x0E08080808080E00ULL,
    0x0010080402010000ULL, 0x0E02020202020E00ULL, 0x040A110000000000ULL, 0x0000000000001F00ULL,
    0x0804020000000000ULL, 0x00000E010F110F00ULL, 0x1010161911111E00ULL, 0x00000E1010110E00ULL,
    0x01010D1311110F00ULL, 0x00000E111F100E00ULL, 0x0609081C08080800ULL, 0x00000F11110F010EULL,
    0x1010161911111100ULL, 0x04000C0404040E00ULL, 0x020006020202120CULL, 0x1010121418141200ULL,
    0x0C04040404040E00ULL, 0x00001A1515111100ULL, 0x0000161911111100ULL, 0x00000E1111110E00ULL,
    0x00001E11111E1010ULL, 0x00000F11110F0101ULL, 0x0000161910101000ULL, 0x00000F100E011E00ULL,
    0x08081C0808090600ULL, 0x0000111111130D00ULL, 0x00001111110A0400ULL, 0x0000111115150A00ULL,
    0x0000110A040A1100ULL, 0x00001111110F010EULL, 0x00001F0204081F00ULL, 0x0204040804040200ULL,
    0x0404040404040400ULL, 0x0804040204040800ULL, 0x0000081502000000ULL
};

#define TEXT_W(s, scale) ((int)strlen(s) * 9 * (scale) - (scale))
#define SMALL_W(s)       ((int)strlen(s) * 6 - 1)

/* Monochrome icons, '#' = ink, drawn on the 2 px art grid */
typedef struct { int w, h; const char *rows[9]; } Icon;
static const Icon ICON_PLAY  = { 5, 9, { "#....", "##...", "###..", "####.", "#####", "####.", "###..", "##...", "#...." } };
static const Icon ICON_PAUSE = { 6, 9, { "##..##", "##..##", "##..##", "##..##", "##..##", "##..##", "##..##", "##..##", "##..##" } };
static const Icon ICON_BACK  = { 10, 9, { "....#....#", "...##...##", "..###..###", ".####.####", "##########",
                                          ".####.####", "..###..###", "...##...##", "....#....#" } };
static const Icon ICON_FWD   = { 10, 9, { "#....#....", "##...##...", "###..###..", "####.####.", "##########",
                                          "####.####.", "###..###..", "##...##...", "#....#...." } };
static const Icon ICON_EJECT = { 9, 8, { "....#....", "...###...", "..#####..", ".#######.", "#########",
                                         ".........", "#########", "#########" } };
static const Icon ICON_POWER = { 9, 9, { "....#....", ".#..#..#.", "#...#...#", "#...#...#", "#.......#",
                                         "#.......#", "#.......#", ".#.....#.", "..#####.." } };
static const Icon ICON_MIN   = { 5, 5, { ".....", ".....", ".....", ".....", "#####" } };
static const Icon ICON_CLOSE = { 5, 5, { "#...#", ".#.#.", "..#..", ".#.#.", "#...#" } };

static const uint8_t BAYER4[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };

static void gui_rect(int x, int y, int w, int h, uint32_t col) {
    int x0 = x > g_clip.x ? x : g_clip.x, x1 = x + w < g_clip.x + g_clip.w ? x + w : g_clip.x + g_clip.w;
    int y0 = y > g_clip.y ? y : g_clip.y, y1 = y + h < g_clip.y + g_clip.h ? y + h : g_clip.y + g_clip.h;
    for (int py = y0; py < y1; py++) {
        for (int px = x0; px < x1; px++) {
            g_fb[py * GUI_W + px] = col;
            g_cover[py * GUI_W + px] = 1;
        }
    }
}

/* Cyberpunk panel: 2px border, top-left and bottom-right corners cut on a 2px staircase */
static void gui_panel(int x, int y, int w, int h, uint32_t fill, uint32_t border, int cut) {
    for (int i = 0; i < h; i++) {
        int l = cut - (i & ~1), r = cut - ((h - 1 - i) & ~1);
        if (l < 0) l = 0;
        if (r < 0) r = 0;
        if (i < 2 || i >= h - 2) { gui_rect(x + l, y + i, w - l - r, 1, border); continue; }
        gui_rect(x + l, y + i, 2, 1, border);
        gui_rect(x + l + 2, y + i, w - l - r - 4, 1, fill);
        gui_rect(x + w - r - 2, y + i, 2, 1, border);
    }
}

/* Recessed display glass: shadowed top-left edge, lit bottom-right edge */
static void gui_screen(int x, int y, int w, int h) {
    gui_rect(x, y, w, h, C_PANEL_HI);
    gui_rect(x, y, w - 2, h - 2, C_OUTLINE);
    gui_rect(x + 2, y + 2, w - 4, h - 4, C_SCREEN);
}

/* Draw a palette-indexed sprite from pixel_art.h, each art pixel scale x scale */
static void gui_sprite(const Sprite *s, int x, int y, int scale) {
    for (int r = 0; r < s->h; r++) {
        for (int c = 0; c < s->w; c++) {
            char ch = s->rows[r][c];
            if (ch == '.') continue;
            int idx = (ch <= '9') ? ch - '0' : (ch <= 'Z') ? ch - 'A' + 10 : ch - 'a' + 36;
            gui_rect(x + c * scale, y + r * scale, scale, scale, s->pal[idx]);
        }
    }
}

/* Draw a w x h bitmap where 0 is transparent and 0xFF000000 | rgb is opaque */
static void gui_bitmap(const uint32_t *px, int w, int h, int x, int y, int scale) {
    for (int r = 0; r < h; r++)
        for (int c = 0; c < w; c++)
            if (px[r * w + c]) gui_rect(x + c * scale, y + r * scale, scale, scale, px[r * w + c] & 0xFFFFFF);
}

static void gui_icon(const Icon *ic, int x, int y, uint32_t col, int scale) {
    for (int r = 0; r < ic->h; r++)
        for (int c = 0; c < ic->w; c++)
            if (ic->rows[r][c] == '#') gui_rect(x + c * scale, y + r * scale, scale, scale, col);
}

/* Vertical gradient in 2x2 art pixels, ordered-dithered between two colors */
static void gui_dither_vgrad(int x, int y, int w, int h, uint32_t top, uint32_t bottom) {
    for (int py = 0; py < h; py += 2) {
        int level = py * 17 / h;
        for (int px = 0; px < w; px += 2)
            gui_rect(x + px, y + py, 2, 2, BAYER4[(py >> 1) & 3][(px >> 1) & 3] < level ? bottom : top);
    }
}

/* One glyph of 8 row bytes packed in a uint64, bit (bits - 1) = left column */
static void gui_glyph(int x, int y, uint64_t glyph, int bits, uint32_t col, int scale) {
    for (int r = 0; r < 8; r++) {
        uint8_t row = (uint8_t)(glyph >> ((7 - r) * 8));
        for (int c = 0; c < bits; c++)
            if (row & (1 << (bits - 1 - c))) gui_rect(x + c * scale, y + r * scale, scale, scale, col);
    }
}

static void gui_text(int x, int y, const char *str, uint32_t col, int scale) {
    for (; *str; str++, x += 9 * scale) {
        char c = *str;
        if (c >= 'a' && c <= 'z') c -= 32;
        uint64_t glyph = (c == '|') ? 0x1818181818181818ULL : FONT_8X8[(c < 32 || c > 95) ? '?' - 32 : c - 32];
        gui_glyph(x, y, glyph, 8, col, scale);
    }
}

static void gui_small(int x, int y, const char *str, uint32_t col) {
    for (; *str; str++, x += 6) {
        char c = *str;
        gui_glyph(x, y, FONT_5X8[(c < 32 || c > 126) ? '?' - 32 : c - 32], 5, col, 1);
    }
}

/* Bresenham line drawn with a size x size square brush */
static void gui_line(int x0, int y0, int x1, int y1, uint32_t col, int size) {
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        gui_rect(x0, y0, size, size, col);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

/* Title text with the cyan / pink chromatic split from the wallpaper */
static void gui_text_glitch(int x, int y, const char *str, uint32_t col, int scale, int split) {
    gui_text(x - split, y, str, C_CYAN, scale);
    gui_text(x + split, y, str, C_PINK, scale);
    gui_text(x, y, str, col, scale);
}

typedef struct { uint32_t face, hover, light, dark, hint; } ButtonStyle;
static const ButtonStyle BTN_DARK   = { C_PANEL, C_PANEL_HOV, C_PANEL_HI, C_PANEL_LO, C_MUTED };
static const ButtonStyle BTN_YELLOW = { C_YELLOW, 0xFFF35A, C_YELLOW_HI, C_YELLOW_LO, C_YELLOW_LO };
static const ButtonStyle BTN_RED    = { C_RED, 0xE8407A, C_PINK, C_RED_LO, C_RED_LO };

/* Pixel button: dark outline with notched corners, light top-left bevel, dark
 * bottom-right; brighter under the pointer, bevel flipped while pushed in.
 * Returns how far the content shifts (2 px while pushed). */
static int gui_button(const GuiRect *r, const ButtonStyle *st) {
    int x = r->x, y = r->y, w = r->w, h = r->h;
    int down = (g_pressed == r && g_pressed_frames > 0);
    uint32_t face = gui_hover(r) ? st->hover : st->face;
    gui_rect(x + 2, y, w - 4, h, C_OUTLINE);
    gui_rect(x, y + 2, w, h - 4, C_OUTLINE);
    gui_rect(x + 2, y + 2, w - 4, h - 4, face);
    gui_rect(x + 2, y + 2, w - 4, 2, down ? st->dark : st->light);
    gui_rect(x + 2, y + 2, 2, h - 4, down ? st->dark : st->light);
    if (!down) {
        gui_rect(x + 2, y + h - 4, w - 4, 2, st->dark);
        gui_rect(x + w - 4, y + 4, 2, h - 6, st->dark);
    }
    return down ? 2 : 0;
}

/* Transport button: icon and label centered as a group, key hint on hover */
static void gui_control(const GuiRect *r, const ButtonStyle *st, const Icon *ic, const char *label,
                        uint32_t ink, const char *hint) {
    int push = gui_button(r, st);
    int iw = ic->w * 2, gw = iw + (label ? 10 + TEXT_W(label, 1) : 0);
    int x = r->x + (r->w - gw) / 2 + push, cy = r->y + r->h / 2 + push;
    gui_icon(ic, x, cy - ic->h, ink, 2);
    if (label) gui_text(x + iw + 10, cy - 4, label, ink, 1);
    if (gui_hover(r)) gui_small(r->x + r->w - 8 - SMALL_W(hint), r->y + 6, hint, st->hint);
}

/* Tag with notched corners, outlined or filled; returns the x after it */
static int gui_chip(int x, int y, const char *text, uint32_t col, int filled) {
    int w = SMALL_W(text) + 12;
    gui_rect(x + 2, y, w - 4, 14, col);
    gui_rect(x, y + 2, w, 10, col);
    if (!filled) gui_rect(x + 2, y + 2, w - 4, 10, C_PANEL_LO);
    gui_small(x + 6, y + 4, text, filled ? C_OUTLINE : col);
    return x + w + 6;
}

/* Box heading: yellow tab, title in cyan capitals, small subtitle flush right */
static void gui_heading(int x, int y, int w, const char *title, const char *sub) {
    gui_rect(x, y + 1, 6, 6, C_YELLOW);
    gui_text(x + 10, y, title, C_CYAN, 1);
    gui_small(x + w - SMALL_W(sub), y + 1, sub, C_MUTED);
}

/* Label on the left, value flush right, dotted leader between them */
static void gui_readout(int x, int y, int w, const char *label, const char *value, uint32_t col) {
    int vx = x + w - SMALL_W(value);
    gui_small(x, y, label, C_MUTED);
    for (int dx = x + SMALL_W(label) + 4; dx < vx - 4; dx += 3) gui_rect(dx, y + 6, 1, 1, C_PANEL_HI);
    gui_small(vx, y, value, col);
}

/* Seven-segment LCD digit, 20 x 36 px: unlit segments stay faintly visible,
 * lit ones bloom; digit < 0 shows only the unlit segments */
static void gui_lcd_digit(int x, int y, int digit) {
    static const uint8_t SEGS[10] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };
    static const int8_t R[7][4] = { /* a b c d e f g: x, y, w, h */
        { 4, 0, 12, 4 }, { 16, 4, 4, 12 }, { 16, 20, 4, 12 }, { 4, 32, 12, 4 },
        { 0, 20, 4, 12 }, { 0, 4, 4, 12 }, { 4, 16, 12, 4 }
    };
    int on = digit < 0 ? 0 : SEGS[digit];
    for (int s = 0; s < 7; s++)
        if (!(on >> s & 1)) gui_rect(x + R[s][0], y + R[s][1], R[s][2], R[s][3], C_LCD_OFF);
    for (int s = 0; s < 7; s++)
        if (on >> s & 1) gui_rect(x + R[s][0] - 2, y + R[s][1] - 2, R[s][2] + 4, R[s][3] + 4, C_LCD_GLOW);
    for (int s = 0; s < 7; s++)
        if (on >> s & 1) gui_rect(x + R[s][0], y + R[s][1], R[s][2], R[s][3], C_YELLOW);
}

/* Four-point twinkle, 2px arms on the art grid */
static void gui_sparkle(int x, int y, int arm, uint32_t col, uint32_t core) {
    gui_rect(x - 1, y - 1 - arm, 2, arm * 2 + 2, col);
    gui_rect(x - 1 - arm, y - 1, arm * 2 + 2, 2, col);
    gui_rect(x - 1, y - 1, 2, 2, core);
}

/* ----------------------------------------------------------------------------
 * Procedural pixel art in the wallpaper palette: the Earth, the moon boulder and
 * the lunar ground, ordered-dithered. Lucy's helmet is image data in pixel_art.h.
 * ------------------------------------------------------------------------- */

#define OPAQUE(c) (0xFF000000u | (uint32_t)(c))
#define EARTH_D   28
#define ROCK_W    60
#define ROCK_H    30
#define GROUND_W  ((PANEL_W - 8) / 2)
#define GROUND_H  12

/* Moon dust from lit to deep shadow; Earth from night side to bright clouds */
static const uint32_t MOON_RAMP[6]  = { 0xEEF4FF, 0xC4D3EE, 0x93A8D4, 0x6278AE, 0x3A4A80, 0x1E2852 };
static const uint32_t OCEAN_RAMP[4] = { 0x0A1230, 0x0B2995, 0x1562E9, 0x378BE4 };
static const uint32_t CLOUD_RAMP[4] = { 0x14245C, 0x5C9EE6, 0x9FD8F6, 0xE9F4FC };

static uint32_t g_rock[(ROCK_W + 2) * (ROCK_H + 2)];
static uint32_t g_ground[GROUND_W * GROUND_H];

/* Quantize v in [0,1] to 0..levels-1 with 4x4 ordered dithering */
static int dither_level(float v, int x, int y, int levels) {
    float t = (BAYER4[y & 3][x & 3] + 0.5f) / 16.0f, q = v * (levels - 1);
    int i = (int)q;
    if (q - i > t) i++;
    return i < levels - 1 ? i : levels - 1;
}

/* Copy a w x h bitmap into dst, (w + 2) x (h + 2), ringed by a 1-pixel dark outline */
static void art_outline(const uint32_t *src, int w, int h, uint32_t *dst) {
    memset(dst, 0, sizeof(uint32_t) * (size_t)((w + 2) * (h + 2)));
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (src[y * w + x])
                for (int i = 0; i < 9; i++) {
                    uint32_t *d = &dst[(y + i / 3) * (w + 2) + x + i % 3];
                    if (!*d) *d = OPAQUE(C_OUTLINE);
                }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (src[y * w + x]) dst[(y + 1) * (w + 2) + x + 1] = src[y * w + x];
}

static float art_hash(int x, int y, int z) {
    uint32_t h = (uint32_t)x * 0x8DA6B343u ^ (uint32_t)y * 0xD8163841u ^ (uint32_t)z * 0xCB1AB31Fu;
    h ^= h >> 15; h *= 0x2C1B3C6Du;
    h ^= h >> 12; h *= 0x297A2D39u;
    h ^= h >> 15;
    return (float)(h & 0xFFFFFF) / 16777215.0f;
}

/* Value noise on a 3D lattice, smoothly interpolated */
static float art_noise(float px, float py, float pz) {
    int ix = (int)floorf(px), iy = (int)floorf(py), iz = (int)floorf(pz);
    float f[3] = { px - ix, py - iy, pz - iz }, s[3], total = 0.0f;
    for (int i = 0; i < 3; i++) s[i] = f[i] * f[i] * (3 - 2 * f[i]);
    for (int c = 0; c < 8; c++) {
        int cx = c & 1, cy = (c >> 1) & 1, cz = c >> 2;
        total += art_hash(ix + cx, iy + cy, iz + cz) *
                 (cx ? s[0] : 1 - s[0]) * (cy ? s[1] : 1 - s[1]) * (cz ? s[2] : 1 - s[2]);
    }
    return total;
}

/* The small dithered Earth reflected in the visor. The cloud field is sampled
 * on a sphere turned by spin radians about the vertical axis, so it rotates
 * under fixed sunlight while its silhouette (the window shape) stays put. */
static void art_earth(float spin, uint32_t out[(EARTH_D + 2) * (EARTH_D + 2)]) {
    static const float L[3] = { -0.62f, -0.55f, 0.56f };
    uint32_t spr[EARTH_D * EARTH_D];
    float cs = cosf(spin), sn = sinf(spin), r = EARTH_D / 2.0f;
    for (int y = 0; y < EARTH_D; y++) {
        for (int x = 0; x < EARTH_D; x++) {
            float nx = (x + 0.5f - r) / r, ny = (y + 0.5f - r) / r, d2 = nx * nx + ny * ny;
            if (d2 > 1.0f) { spr[y * EARTH_D + x] = 0; continue; }
            float nz = sqrtf(1.0f - d2);
            float lit = fmaxf(0.0f, nx * L[0] + ny * L[1] + nz * L[2]);
            float rx = nx * cs + nz * sn, rz = nz * cs - nx * sn;
            float n = art_noise(rx * 3.2f + 4, ny * 3.2f + 4, rz * 3.2f + 4) * 0.65f +
                      art_noise(rx * 7.0f + 9, ny * 7.0f + 9, rz * 7.0f + 9) * 0.35f;
            const uint32_t *ramp = (n > 0.52f) ? CLOUD_RAMP : OCEAN_RAMP;
            uint32_t c = ramp[dither_level(fminf(1.0f, lit * 1.25f), x, y, 4)];
            if (d2 > 0.86f && nx + ny < -0.2f) c = C_CYAN; /* atmosphere on the sunlit rim */
            spr[y * EARTH_D + x] = OPAQUE(c);
        }
    }
    art_outline(spr, EARTH_D, EARTH_D, out);
}

/* A lumpy moon boulder lit from the upper left, flat where it meets the ground */
static void art_rock(void) {
    static const float BUMPS[3][3] = { { 1.1f, 0.045f, 3 }, { 4.0f, 0.03f, 5 }, { 2.6f, 0.05f, 7 } }; /* phase, amp, freq */
    static const float CRATERS[4][4] = { { 16, 10, 5, 3 }, { 34, 7, 4, 2.5f }, { 43, 17, 6, 3.5f }, { 24, 20, 3, 2 } };
    uint32_t spr[ROCK_W * ROCK_H];
    float cx = ROCK_W / 2.0f, cy = ROCK_H * 0.78f, rx = ROCK_W / 2.0f - 1, ry = ROCK_H * 0.78f;
    for (int y = 0; y < ROCK_H; y++) {
        for (int x = 0; x < ROCK_W; x++) {
            float nx = (x + 0.5f - cx) / rx, ny = (y + 0.5f - cy) / ry;
            float ang = atan2f(ny, nx), d = hypotf(nx, ny), rad = 1.0f;
            for (int i = 0; i < 3; i++) rad += BUMPS[i][1] * sinf(BUMPS[i][2] * ang + BUMPS[i][0]);
            if (d > rad) { spr[y * ROCK_W + x] = 0; continue; }
            float nz = sqrtf(fmaxf(0.0f, 1.0f - (d / rad) * (d / rad)));
            float shade = 1.0f - fmaxf(0.0f, -0.6f * nx - 0.65f * ny + 0.45f * nz);
            for (int k = 0; k < 4; k++) {
                const float *c = CRATERS[k];
                float cd = hypotf((x - c[0]) / c[2], (y - c[1]) / c[3]);
                int near_wall = (x - c[0]) + (y - c[1]) < 0;
                /* crater bowls are dark on the lit side, bright on the far wall */
                if (cd < 1.0f) shade += near_wall ? 0.35f : -0.3f;
                else if (cd < 1.25f && !near_wall) shade -= 0.2f;
            }
            spr[y * ROCK_W + x] = OPAQUE(MOON_RAMP[dither_level(fminf(1.0f, fmaxf(0.0f, shade)), x, y, 5)]);
        }
    }
    art_outline(spr, ROCK_W, ROCK_H, g_rock);
}

/* The lunar horizon strip along the bottom of the panel */
static void art_ground(void) {
    memset(g_ground, 0, sizeof(g_ground));
    for (int x = 0; x < GROUND_W; x++) {
        int top = (int)lroundf(3.0f + 1.4f * sinf(x * 0.05f + 2.1f) + 0.9f * sinf(x * 0.13f + 4.7f) +
                               0.5f * sinf(x * 0.31f + 0.8f));
        for (int y = top < 0 ? 0 : top; y < GROUND_H; y++) {
            float depth = (y - top) / (GROUND_H - top + 0.01f);
            g_ground[y * GROUND_W + x] = OPAQUE(MOON_RAMP[dither_level(0.15f + depth * 0.75f, x, y, 5)]);
        }
        if (top >= 0 && top < GROUND_H) g_ground[top * GROUND_W + x] = OPAQUE(MOON_RAMP[0]);
    }
    /* scattered pebbles and small craters */
    uint32_t seed = 5;
    for (int i = 0; i < GROUND_W / 9; i++) {
        seed = seed * 1664525u + 1013904223u;
        int px = 2 + (int)((seed >> 8) % (GROUND_W - 5));
        seed = seed * 1664525u + 1013904223u;
        int py = 6 + (int)((seed >> 8) % (GROUND_H - 7));
        if (g_ground[py * GROUND_W + px] && g_ground[(py - 1) * GROUND_W + px]) {
            g_ground[py * GROUND_W + px] = OPAQUE(MOON_RAMP[4]);
            g_ground[(py - 1) * GROUND_W + px] = OPAQUE(MOON_RAMP[1]);
        }
    }
}

typedef struct { int16_t x, y; uint8_t phase, big; } GuiStar;

static void render_gui_frame(const Mp3Decoder *dec, const Mp3FrameHeader *hdr,
                             const char *title, int cur_frame, int total_frames, int paused, int picking) {
    static GuiStar stars[110];
    static float bar[32], peak[32];
    static int peak_hold[32];
    static int16_t trace[3][160]; /* oscilloscope, newest first: older traces fade out */
    static int ready;
    if (!ready) {
        ready = 1;
        uint32_t seed = 0x2077u;
        for (int i = 0; i < 110; i++) {
            seed = seed * 1664525u + 1013904223u;
            stars[i].x = (int16_t)(PANEL_X + 6 + ((seed >> 8) % (PANEL_W - 12)) / 2 * 2);
            seed = seed * 1664525u + 1013904223u;
            stars[i].y = (int16_t)(PANEL_Y + 34 + ((seed >> 8) % (PANEL_H - 70)) / 2 * 2);
            stars[i].phase = (uint8_t)(seed >> 24);
            stars[i].big = (seed & 0x700) == 0;
        }
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 160; j++) trace[i][j] = (int16_t)(PANEL_Y + 191);
        art_rock();
        art_ground();
    }
    /* Animations step on the wall clock, 20 ticks per second, paused or not */
    double now = now_seconds();
    unsigned tick = (unsigned)(now * 20.0);
    if (g_pressed_frames > 0) g_pressed_frames--;
    const int ox = PANEL_X, oy = PANEL_Y;
    memset(g_fb, 0, sizeof(g_fb));

    /* Hard pixel drop shadow, helmet-metal frame, night sky over the moon */
    gui_rect(ox + 8, oy + 8, PANEL_W, PANEL_H, C_SHADOW);
    gui_rect(ox, oy, PANEL_W, PANEL_H, C_OUTLINE);
    gui_rect(ox + 2, oy + 2, PANEL_W - 4, PANEL_H - 4, C_RIM_LO);
    gui_rect(ox + 2, oy + 2, PANEL_W - 6, PANEL_H - 6, C_RIM);
    gui_dither_vgrad(ox + 4, oy + 4, PANEL_W - 8, PANEL_H - 8, C_VOID, C_SKY);
    for (int i = 0; i < 110; i++) {
        int t = (int)((tick + stars[i].phase) & 63);
        gui_rect(stars[i].x, stars[i].y, 2, 2, (t < 6) ? C_WHITE : (stars[i].phase & 1) ? C_DIM : C_PANEL_HI);
        if (stars[i].big && t < 6) gui_sparkle(stars[i].x + 1, stars[i].y + 1, 2, C_CYAN, C_WHITE);
    }
    gui_bitmap(g_ground, GROUND_W, GROUND_H, ox + 4, oy + PANEL_H - 4 - GROUND_H * 2, 2);

    /* Title bar; clicking anywhere that is not a control drags the window */
    gui_rect(ox + 4, oy + 4, PANEL_W - 8, 26, C_TITLEBAR);
    gui_rect(ox + 4, oy + 30, PANEL_W - 8, 2, C_YELLOW);
    gui_text(ox + 48, oy + 13, "MP3 PLAYER", C_WHITE, 1);
    gui_text(ox + 48 + 11 * 9, oy + 13, "// LAYER III DECODER", C_DIM, 1);
    for (int i = 0; i < 9; i++) gui_line(ox + 340 + i * 8, oy + 22, ox + 346 + i * 8, oy + 10, C_PANEL_HI, 2);
    int push = gui_button(&R_MIN, &BTN_DARK);
    gui_icon(&ICON_MIN, R_MIN.x + 6 + push, R_MIN.y + 4 + push, C_ICE, 2);
    push = gui_button(&R_CLOSE, &BTN_RED);
    gui_icon(&ICON_CLOSE, R_CLOSE.x + 6 + push, R_CLOSE.y + 4 + push, C_WHITE, 2);

    /* Header: "ARTIST - TITLE" splits into a big title over the artist line */
    gui_panel(ox + 12, oy + 40, 462, 82, C_PANEL, C_PANEL_HI, 8);
    char artist[96] = "", name[96];
    const char *dash = strstr(title, " - ");
    if (dash) snprintf(artist, sizeof(artist), "%.*s", (int)(dash - title), title);
    snprintf(name, sizeof(name), "%s", dash ? dash + 3 : title);

    /* Titles too long for the box scroll through it after a pause, wrapping seamlessly */
    const int text_x = ox + 26, text_w = 436;
    int name_w = TEXT_W(name, 2), span = name_w + 64, scroll = 0;
    if (name_w > text_w) {
        int t = (int)((tick * 2) % (unsigned)(span + 160));
        scroll = (t < 160) ? 0 : t - 160;
    }
    int split = (tick % 120 < 2) ? 3 : 1; /* an occasional stronger glitch */
    g_clip = (GuiRect){ text_x, oy + 46, text_w, 24 };
    gui_text_glitch(text_x - scroll, oy + 50, name, C_WHITE, 2, split);
    if (scroll) gui_text_glitch(text_x - scroll + span, oy + 50, name, C_WHITE, 2, split);
    g_clip = (GuiRect){ text_x, oy + 72, text_w, 12 };
    gui_text(text_x, oy + 74, artist[0] ? artist : "UNKNOWN ARTIST", artist[0] ? C_CYAN : C_MUTED, 1);
    g_clip = FULL_CLIP;

    char kbps[16], khz[16];
    snprintf(kbps, sizeof(kbps), "%d KBPS", hdr->bitrate / 1000);
    if (hdr->sample_rate % 1000) snprintf(khz, sizeof(khz), "%d.%d KHZ", hdr->sample_rate / 1000, hdr->sample_rate % 1000 / 100);
    else                         snprintf(khz, sizeof(khz), "%d KHZ", hdr->sample_rate / 1000);
    const char *mode = (hdr->channels == 1) ? "MONO" : (hdr->channel_mode == 2 ? "DUAL CHANNEL" : "STEREO");
    if (hdr->channel_mode == 1)
        mode = (hdr->mode_ext == 3) ? "JOINT STEREO MS+IS" : (hdr->mode_ext == 2) ? "JOINT STEREO MS" :
               (hdr->mode_ext == 1) ? "JOINT STEREO IS" : "JOINT STEREO";
    int chip_x = gui_chip(text_x, oy + 96, "MPEG-1 L3", C_MUTED, 0);
    chip_x = gui_chip(chip_x, oy + 96, kbps, C_DIM, 0);
    chip_x = gui_chip(chip_x, oy + 96, khz, C_DIM, 0);
    gui_chip(chip_x, oy + 96, mode, C_PINK, 0);

    /* Transport state, flush right: a live three-band meter while playing */
    const char *state = picking ? "CHOOSING FILE" : paused ? "PAUSED" : "   PLAYING";
    int state_x = text_x + text_w - SMALL_W(state) - 12;
    if (picking) gui_chip(state_x, oy + 96, state, C_CYAN, 0);
    else if (paused) {
        gui_chip(state_x, oy + 96, state, C_YELLOW, 0);
        if ((tick >> 3) & 1) gui_rect(state_x + 2, oy + 98, SMALL_W(state) + 8, 10, C_PANEL_LO);
    } else {
        gui_chip(state_x, oy + 96, state, C_YELLOW, 1);
        static const int METER_BANDS[3] = { 1, 6, 14 };
        for (int i = 0; i < 3; i++) {
            int mh = 1 + (int)(bar[METER_BANDS[i]] * 7.0f / 22.0f);
            gui_rect(state_x + 6 + i * 4, oy + 96 + 11 - mh, 2, mh, C_OUTLINE);
        }
    }

    /* Left Panel: 32-Band Polyphase Spectrum as LED columns with falling peak caps */
    gui_panel(ox + 12, oy + 132, 344, 178, C_PANEL, C_PANEL_HI, 8);
    gui_heading(ox + 24, oy + 143, 320, "SPECTRUM", "32 POLYPHASE SUBBANDS");
    gui_screen(ox + 22, oy + 158, 324, 142);
    const int segs = 22, base = oy + 296;
    for (int sb = 0; sb < 32; sb++) {
        float target = dec->subband_energy[sb] * segs;
        bar[sb] = (target > bar[sb]) ? target : fmaxf(target, bar[sb] - 0.8f);
        if (bar[sb] >= peak[sb]) { peak[sb] = bar[sb]; peak_hold[sb] = 10; }
        else if (peak_hold[sb] > 0) peak_hold[sb]--;
        else peak[sb] = fmaxf(0.0f, peak[sb] - 0.4f);
        int lit = (int)(bar[sb] + 0.5f), pk = (int)(peak[sb] + 0.5f);
        int cap = (pk > lit) ? pk - 1 : lit;
        int bx = ox + 25 + sb * 10;
        for (int k = 0; k < segs; k++) {
            uint32_t col = C_SEG_OFF;
            if (k < lit) col = (k >= 18) ? C_PINK : (k >= 13) ? C_ICE : (k >= 7) ? C_CYAN : C_BLUE;
            else if (k == cap && pk > 0) col = C_YELLOW;
            gui_rect(bx, base - k * 6 - 4, 8, 4, col);
        }
    }

    /* Right Panel: IMDCT oscilloscope with phosphor afterglow */
    gui_panel(ox + 364, oy + 132, 344, 100, C_PANEL, C_PANEL_HI, 8);
    gui_heading(ox + 376, oy + 143, 320, "WAVEFORM", "IMDCT > PCM OUT");
    gui_screen(ox + 374, oy + 158, 324, 66);
    const int cy = oy + 191;
    for (int gx = ox + 376; gx < ox + 696; gx += 4) gui_rect(gx, cy, 2, 2, C_SEG_OFF);
    for (int gx = ox + 416; gx < ox + 696; gx += 40)
        for (int gy = oy + 163; gy < oy + 221; gy += 6) gui_rect(gx, gy, 2, 2, C_SEG_OFF);
    /* Trigger on a rising zero crossing so steady tones stand still on the screen */
    const int16_t *pcm = dec->pcm_out;
    int nch = hdr->channels, start = 0;
    for (int i = 1; i < 480; i++)
        if (pcm[(i - 1) * nch] < 0 && pcm[i * nch] >= 0) { start = i; break; }
    memmove(trace[1], trace[0], sizeof(trace[0]) * 2);
    for (int i = 0; i < 160; i++) {
        int py = cy - pcm[(start + i * 4) * nch] / 1000;
        if (py < cy - 28) py = cy - 28;
        if (py > cy + 28) py = cy + 28;
        trace[0][i] = (int16_t)(py & ~1);
    }
    g_clip = (GuiRect){ ox + 376, oy + 160, 320, 62 };
    for (int i = 1; i < 160; i++) {
        int x0 = ox + 376 + i * 2 - 2, x1 = x0 + 2;
        gui_line(x0, trace[2][i - 1], x1, trace[2][i], C_SEG_OFF, 2);
        gui_line(x0, trace[1][i - 1], x1, trace[1][i], C_BLUE_LO, 2);
    }
    for (int i = 1; i < 160; i++)
        gui_line(ox + 375 + i * 2 - 2, trace[0][i - 1] - 1, ox + 375 + i * 2, trace[0][i] - 1, C_BLUE, 4);
    for (int i = 1; i < 160; i++)
        gui_line(ox + 376 + i * 2 - 2, trace[0][i - 1], ox + 376 + i * 2, trace[0][i], C_ICE, 2);
    g_clip = FULL_CLIP;

    /* Clock: elapsed time on a seven-segment LCD (blinking while paused), decoder telemetry beside it */
    int rate = hdr->sample_rate ? hdr->sample_rate : 44100;
    int cur_sec = (int)((cur_frame * 1152.0) / rate), tot_sec = (int)((total_frames * 1152.0) / rate);
    gui_panel(ox + 364, oy + 240, 344, 70, C_PANEL, C_PANEL_HI, 8);
    gui_screen(ox + 374, oy + 250, 126, 50);
    int show = !paused || ((tick >> 3) & 1);
    int digits[4] = { cur_sec / 600 % 10, cur_sec / 60 % 10, cur_sec % 60 / 10, cur_sec % 10 };
    for (int i = 0; i < 4; i++) gui_lcd_digit(ox + 382 + i * 26 + (i >= 2 ? 10 : 0), oy + 257, show ? digits[i] : -1);
    gui_rect(ox + 434, oy + 267, 4, 4, C_YELLOW);
    gui_rect(ox + 434, oy + 279, 4, 4, C_YELLOW);

    char length[16], frames[32], reservoir[16], gain[16];
    snprintf(length, sizeof(length), "%02d:%02d", tot_sec / 60, tot_sec % 60);
    snprintf(frames, sizeof(frames), "%d / %d", cur_frame, total_frames);
    snprintf(reservoir, sizeof(reservoir), "-%d B", dec->last_main_data_begin);
    snprintf(gain, sizeof(gain), "%d / %d", dec->last_global_gain, dec->last_block_type);
    gui_readout(ox + 512, oy + 254, 184, "LENGTH", length, C_WHITE);
    gui_readout(ox + 512, oy + 266, 184, "FRAME", frames, C_CYAN);
    gui_readout(ox + 512, oy + 278, 184, "BIT RESERVOIR", reservoir, C_YELLOW);
    gui_readout(ox + 512, oy + 290, 184, "GAIN / BLOCK", gain, C_LIME);

    /* Seek Bar: LED segments lit up to the playhead, brightest just behind it */
    const GuiRect *sk = &R_SEEK;
    gui_rect(sk->x + 2, sk->y, sk->w - 4, sk->h, C_OUTLINE);
    gui_rect(sk->x, sk->y + 2, sk->w, sk->h - 4, C_OUTLINE);
    gui_rect(sk->x + 2, sk->y + 2, sk->w - 4, sk->h - 4, C_SCREEN);
    float progress = (total_frames > 0) ? ((float)cur_frame / (float)total_frames) : 0.0f;
    int head = (sk->x + 2 + (int)((sk->w - 4) * progress)) & ~1;
    for (int sx = sk->x + 7; sx + 4 <= sk->x + sk->w - 6; sx += 6) {
        int behind = head - sx;
        uint32_t col = (behind < 0) ? C_SEG_OFF : (behind < 18) ? C_ICE : (behind < 60) ? C_CYAN : C_BLUE;
        gui_rect(sx, sk->y + 6, 4, sk->h - 12, col);
    }
    if (gui_hover(sk)) {
        /* Ghost playhead and the time a click would jump to */
        int mx = g_mouse_x & ~1, hs = (int)((long)tot_sec * (g_mouse_x - sk->x) / sk->w);
        char tip[16];
        snprintf(tip, sizeof(tip), "%02d:%02d", hs / 60, hs % 60);
        int tip_w = SMALL_W(tip) + 8, tip_x = mx + 6;
        if (tip_x + tip_w > sk->x + sk->w - 4) tip_x = mx - 4 - tip_w;
        gui_rect(mx, sk->y + 2, 2, sk->h - 4, C_DIM);
        gui_rect(tip_x, sk->y + 5, tip_w, 16, C_OUTLINE);
        gui_small(tip_x + 4, sk->y + 9, tip, C_WHITE);
    }
    gui_rect(head - 4, sk->y - 4, 8, sk->h + 8, C_OUTLINE);
    gui_rect(head - 2, sk->y - 2, 4, sk->h + 4, C_YELLOW);
    gui_rect(head - 2, sk->y - 2, 4, 2, C_YELLOW_HI);

    /* Bottom transport bar: the play button is the one bright control */
    gui_control(&R_BACK, &BTN_DARK, &ICON_BACK, "5S", C_ICE, "LEFT");
    gui_control(&R_PLAY, &BTN_YELLOW, paused ? &ICON_PLAY : &ICON_PAUSE, paused ? "PLAY" : "PAUSE", C_OUTLINE, "SPACE");
    gui_control(&R_FWD, &BTN_DARK, &ICON_FWD, "5S", C_ICE, "RIGHT");
    gui_control(&R_OPEN, &BTN_DARK, &ICON_EJECT, picking ? "CHOOSING..." : "OPEN FILE", C_CYAN, "O");
    gui_control(&R_QUIT, &BTN_DARK, &ICON_POWER, "QUIT", C_PINK, "Q");

    /* The art breaks out of the frame: helmet over the top-right edge, the
     * turning Earth on the top-left corner, a moon boulder over the bottom-right,
     * sparkles in the margin. Sparkles only change color and the Earth keeps its
     * disc, so the window shape taken from frame one holds. */
    static uint32_t earth[(EARTH_D + 2) * (EARTH_D + 2)];
    art_earth((float)fmod(now * 0.25, 2.0 * M_PI), earth);
    gui_sprite(&SPR_HERO, ox + 480, oy + 132 - SPR_HERO.h * 2, 2);
    gui_bitmap(earth, EARTH_D + 2, EARTH_D + 2, ox - 20, oy - 24, 2);
    gui_bitmap(g_rock, ROCK_W + 2, ROCK_H + 2, ox + 626, oy + 412, 2);
    static const int16_t SPARKLES[5][2] = {
        { 64, -30 }, { 330, -40 }, { -18, 214 }, { PANEL_W + 16, 262 }, { 210, PANEL_H + 24 }
    };
    for (int i = 0; i < 5; i++) {
        int t = (int)((tick / 4 + i * 5) % 12);
        gui_sparkle(ox + SPARKLES[i][0], oy + SPARKLES[i][1], 4, t < 6 ? C_WHITE : C_CYAN, t < 3 ? C_PINK : C_WHITE);
    }
}

/* ============================================================================
 * WAYLAND / XWAYLAND RAW SOCKET WINDOW DRIVER
 * ============================================================================ */

typedef struct {
    int mode;
    int x11_fd;
    uint32_t wid;
    uint32_t gcid;
    uint32_t root;
    uint32_t atom_delete;
    uint32_t atom_moveresize;
    uint32_t atom_change_state;
    uint8_t shape_opcode;      /* SHAPE extension major opcode, 0 if absent */
    uint8_t depth;
    int mapped;
    uint8_t inbuf[4096];
    int inlen;
    struct termios orig_term;
    int orig_stdin_flags;
} GuiWindow;

static int g_gui_action = 0; /* 1=Pause, 3=Back, 4=Fwd, 5=Quit, 6=OpenFile, 7=Minimize, >=1000=Seek */

/* Fire an action and show its button pushed in for a few frames */
static void gui_press(const GuiRect *r, int action) {
    g_gui_action = action;
    g_pressed = r;
    g_pressed_frames = 4;
}

/* Returns 0 when a left click hit no control, so the caller can drag the window instead */
static int handle_mouse_click(int button, int mx, int my) {
    if (button == 4) { gui_press(&R_FWD, 4); return 1; }  /* wheel up */
    if (button == 5) { gui_press(&R_BACK, 3); return 1; } /* wheel down */
    if (button != 1) return 1;
    if (in_rect(&R_SEEK, mx, my)) {
        int pct = ((mx - R_SEEK.x) * 1000) / R_SEEK.w;
        g_gui_action = 1000 + pct;
        return 1;
    }
    if (in_rect(&R_BACK, mx, my))  { gui_press(&R_BACK, 3); return 1; }
    if (in_rect(&R_PLAY, mx, my))  { gui_press(&R_PLAY, 1); return 1; }
    if (in_rect(&R_FWD, mx, my))   { gui_press(&R_FWD, 4); return 1; }
    if (in_rect(&R_OPEN, mx, my))  { gui_press(&R_OPEN, 6); return 1; }
    if (in_rect(&R_QUIT, mx, my) || in_rect(&R_CLOSE, mx, my)) { g_gui_action = 5; return 1; }
    if (in_rect(&R_MIN, mx, my))   { gui_press(&R_MIN, 7); return 1; }
    return 0;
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

static int x11_send(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        ssize_t r = send(fd, p, len, MSG_NOSIGNAL);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return 0;
        p += r;
        len -= (size_t)r;
    }
    return 1;
}

static int x11_recv_all(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    while (len > 0) {
        ssize_t r = read(fd, p, len);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return 0;
        p += r;
        len -= (size_t)r;
    }
    return 1;
}

/* A request carrying just a name (InternAtom, QueryExtension), with a blocking
 * wait for its 32-byte reply; returns 0 on failure */
static int x11_named_request(int fd, uint8_t opcode, const char *name, uint8_t rep[32]) {
    uint8_t req[64];
    uint16_t n = (uint16_t)strlen(name);
    uint16_t words = (uint16_t)(2 + (n + 3) / 4);
    memset(req, 0, sizeof(req));
    req[0] = opcode;
    *(uint16_t *)&req[2] = words;
    *(uint16_t *)&req[4] = n;
    memcpy(&req[8], name, n);
    if (!x11_send(fd, req, (size_t)words * 4)) return 0;
    for (;;) {
        if (!x11_recv_all(fd, rep, 32)) return 0;
        if (rep[0] == 0) return 0; /* error */
        if (rep[0] == 1) return 1; /* reply */
    }
}

/* InternAtom (opcode 16) */
static uint32_t x11_intern_atom(int fd, const char *name) {
    uint8_t rep[32];
    return x11_named_request(fd, 16, name, rep) ? *(uint32_t *)&rep[8] : 0;
}

/* QueryExtension (opcode 98): the extension's major opcode, 0 if absent */
static uint8_t x11_query_extension(int fd, const char *name) {
    uint8_t rep[32];
    return (x11_named_request(fd, 98, name, rep) && rep[8]) ? rep[9] : 0;
}

/* ChangeProperty (opcode 18), mode Replace */
static void x11_set_property(GuiWindow *win, uint32_t prop, uint32_t type, int format,
                             const void *data, uint32_t n_items) {
    uint8_t req[128];
    uint32_t data_bytes = n_items * (uint32_t)(format / 8);
    uint16_t words = (uint16_t)(6 + (data_bytes + 3) / 4);
    if ((size_t)words * 4 > sizeof(req)) return;
    memset(req, 0, sizeof(req));
    req[0] = 18;
    *(uint16_t *)&req[2]  = words;
    *(uint32_t *)&req[4]  = win->wid;
    *(uint32_t *)&req[8]  = prop;
    *(uint32_t *)&req[12] = type;
    req[16] = (uint8_t)format;
    *(uint32_t *)&req[20] = n_items;
    memcpy(&req[24], data, data_bytes);
    x11_send(win->x11_fd, req, (size_t)words * 4);
}

/* SendEvent (opcode 25) of a format-32 ClientMessage about our window to the
 * root window, where the window manager listens for EWMH / ICCCM requests */
static void x11_send_wm_message(GuiWindow *win, uint32_t type, const uint32_t data[5]) {
    uint32_t pkt[11];
    pkt[0] = 25 | (11 << 16);
    pkt[1] = win->root;
    pkt[2] = (1 << 19) | (1 << 20); /* SubstructureNotify | SubstructureRedirect */
    pkt[3] = 33 | (32 << 8);        /* ClientMessage, format 32 */
    pkt[4] = win->wid;
    pkt[5] = type;
    memcpy(&pkt[6], data, 5 * sizeof(uint32_t));
    x11_send(win->x11_fd, pkt, sizeof(pkt));
}

/* The window has no WM frame, so dragging is handed to the WM with _NET_WM_MOVERESIZE */
static void x11_begin_move(GuiWindow *win, int root_x, int root_y) {
    if (!win->atom_moveresize) return;
    uint32_t ungrab[2] = { 27 | (2 << 16), 0 }; /* UngrabPointer(CurrentTime) */
    x11_send(win->x11_fd, ungrab, sizeof(ungrab));
    uint32_t data[5] = { (uint32_t)root_x, (uint32_t)root_y, 8 /* MOVE */, 1 /* button */, 1 /* app */ };
    x11_send_wm_message(win, win->atom_moveresize, data);
}

static void gui_minimize(GuiWindow *win) {
    if (win->mode != 1 || !win->atom_change_state) return;
    uint32_t data[5] = { 3 /* IconicState */, 0, 0, 0, 0 };
    x11_send_wm_message(win, win->atom_change_state, data);
}

/* ShapeRectangles (SHAPE minor 1): set the window's bounding shape to the drawn
 * pixels in g_cover, one rectangle per horizontal run, stretched down while
 * consecutive rows have identical runs. The bounding shape also clips input,
 * so clicks on the cut-away margin fall through to whatever is underneath. */
static void x11_apply_shape(GuiWindow *win) {
    enum { MAX_RECTS = 32000 }; /* keeps the request under 65535 words */
    if (!win->shape_opcode) return;
    uint8_t *req = (uint8_t *)malloc(16 + (size_t)MAX_RECTS * 8);
    if (!req) return;
    uint16_t *rc = (uint16_t *)(req + 16); /* x, y, width, height */
    int n = 0, band = 0, band_n = 0;       /* band: the previous row's rectangles */
    for (int y = 0; y < GUI_H; y++) {
        const uint8_t *row = &g_cover[y * GUI_W];
        int start = n;
        for (int x = 0; x < GUI_W; ) {
            if (!row[x]) { x++; continue; }
            int x0 = x;
            while (x < GUI_W && row[x]) x++;
            if (n == MAX_RECTS) { free(req); return; }
            rc[n * 4 + 0] = (uint16_t)x0;
            rc[n * 4 + 1] = (uint16_t)y;
            rc[n * 4 + 2] = (uint16_t)(x - x0);
            rc[n * 4 + 3] = 1;
            n++;
        }
        int same = (band_n > 0 && n - start == band_n);
        for (int i = 0; same && i < band_n; i++)
            same = rc[(band + i) * 4] == rc[(start + i) * 4] && rc[(band + i) * 4 + 2] == rc[(start + i) * 4 + 2];
        if (same) {
            for (int i = 0; i < band_n; i++) rc[(band + i) * 4 + 3]++;
            n = start;
        } else {
            band = start;
            band_n = n - start;
        }
    }
    req[0] = win->shape_opcode;
    req[1] = 1;
    *(uint16_t *)&req[2] = (uint16_t)(4 + 2 * n);
    req[4] = 0;                    /* ShapeSet */
    req[5] = 0;                    /* ShapeBounding */
    req[6] = 0;                    /* UnSorted */
    req[7] = 0;
    *(uint32_t *)&req[8] = win->wid;
    *(uint32_t *)&req[12] = 0;     /* x, y offset */
    x11_send(win->x11_fd, req, 16 + (size_t)n * 8);
    free(req);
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
    if (use_cookie && !read_xauthority(auth_name, &nlen, auth_data, &dlen)) { close(fd); return 0; }

    uint8_t req[256];
    memset(req, 0, sizeof(req));
    req[0] = 'l';
    *(uint16_t *)&req[2] = 11;
    *(uint16_t *)&req[6] = (uint16_t)nlen;
    *(uint16_t *)&req[8] = (uint16_t)dlen;

    int pos = 12;
    if (nlen > 0) { memcpy(&req[pos], auth_name, nlen); pos += (nlen + 3) & ~3; }
    if (dlen > 0) { memcpy(&req[pos], auth_data, dlen); pos += (dlen + 3) & ~3; }
    if (!x11_send(fd, req, pos)) { close(fd); return 0; }

    uint8_t reply_hdr[8];
    if (!x11_recv_all(fd, reply_hdr, 8) || reply_hdr[0] != 1) { close(fd); return 0; }

    uint16_t add_words = *(uint16_t *)&reply_hdr[6];
    size_t body_bytes = (size_t)add_words * 4;
    uint8_t *setup = (uint8_t *)malloc(body_bytes);
    if (!setup) { close(fd); return 0; }
    if (!x11_recv_all(fd, setup, body_bytes)) { free(setup); close(fd); return 0; }

    uint32_t res_base   = *(uint32_t *)&setup[4];
    uint16_t vendor_len = *(uint16_t *)&setup[16];
    uint8_t num_formats = setup[21];
    size_t screen_off   = 32 + ((vendor_len + 3) & ~3) + (size_t)num_formats * 8;
    if (screen_off + 40 > body_bytes) { free(setup); close(fd); return 0; }
    uint32_t root_win    = *(uint32_t *)&setup[screen_off + 0];
    uint32_t black_pixel = *(uint32_t *)&setup[screen_off + 12];
    uint32_t root_visual = *(uint32_t *)&setup[screen_off + 32];
    win->depth           = setup[screen_off + 38];
    free(setup);

    win->x11_fd = fd;
    win->wid    = res_base | 1;
    win->gcid   = res_base | 2;
    win->root   = root_win;

    /* CreateWindow + CreateGC */
    uint32_t pkt[14];
    pkt[0] = 1 | (win->depth << 8) | (10 << 16);
    pkt[1] = win->wid;
    pkt[2] = root_win;
    pkt[3] = (120) | (120 << 16);
    pkt[4] = GUI_W | (GUI_H << 16);
    pkt[5] = (0) | (1 << 16);
    pkt[6] = root_visual;
    pkt[7] = 0x00000802;   /* BackPixel | EventMask */
    pkt[8] = black_pixel;
    pkt[9] = 0x00008065;   /* KeyPress | ButtonPress | LeaveWindow | PointerMotion | Exposure */
    pkt[10] = 55 | (4 << 16);
    pkt[11] = win->gcid;
    pkt[12] = win->wid;
    pkt[13] = 0;
    if (!x11_send(fd, pkt, sizeof(pkt))) { close(fd); return 0; }

    /* Window title, fixed size hints and the WM close-button protocol */
    const char *title = "MP3 Player";
    x11_set_property(win, 39 /* WM_NAME */, 31 /* STRING */, 8, title, (uint32_t)strlen(title));
    uint32_t hints[18];
    memset(hints, 0, sizeof(hints));
    hints[0] = (1 << 4) | (1 << 5); /* PMinSize | PMaxSize */
    hints[5] = hints[7] = GUI_W;
    hints[6] = hints[8] = GUI_H;
    x11_set_property(win, 40 /* WM_NORMAL_HINTS */, 41 /* WM_SIZE_HINTS */, 32, hints, 18);
    uint32_t atom_protocols = x11_intern_atom(fd, "WM_PROTOCOLS");
    win->atom_delete = x11_intern_atom(fd, "WM_DELETE_WINDOW");
    if (atom_protocols && win->atom_delete)
        x11_set_property(win, atom_protocols, 4 /* ATOM */, 32, &win->atom_delete, 1);

    /* No WM title bar or border: the player draws its own frame and the art
     * pokes out of it, so the window is shaped instead (see x11_apply_shape) */
    uint32_t atom_motif = x11_intern_atom(fd, "_MOTIF_WM_HINTS");
    uint32_t motif[5] = { 2 /* MWM_HINTS_DECORATIONS */, 0, 0 /* none */, 0, 0 };
    if (atom_motif) x11_set_property(win, atom_motif, atom_motif, 32, motif, 5);
    win->atom_moveresize   = x11_intern_atom(fd, "_NET_WM_MOVERESIZE");
    win->atom_change_state = x11_intern_atom(fd, "WM_CHANGE_STATE");
    win->shape_opcode      = x11_query_extension(fd, "SHAPE");

    /* MapWindow waits for the first frame, so the shape is in place before it shows */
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
    win->x11_fd = -1;
    if (!x11_raw_connect(win)) {
        tcgetattr(STDIN_FILENO, &win->orig_term);
        struct termios raw = win->orig_term;
        raw.c_lflag &= ~(ICANON | ECHO);
        tcsetattr(STDIN_FILENO, TCSANOW, &raw);
        win->orig_stdin_flags = fcntl(STDIN_FILENO, F_GETFL, 0);
        fcntl(STDIN_FILENO, F_SETFL, win->orig_stdin_flags | O_NONBLOCK);
        printf("\033[2J\033[?25l");
        win->mode = 3;
    }
}

static void x11_handle_event(GuiWindow *win, const uint8_t *ev) {
    uint8_t code = ev[0] & 0x7F;
    if (code == 4 || code == 6) { /* ButtonPress, MotionNotify */
        g_mouse_x = *(const int16_t *)&ev[24];
        g_mouse_y = *(const int16_t *)&ev[26];
        if (code == 4 && !handle_mouse_click(ev[1], g_mouse_x, g_mouse_y))
            x11_begin_move(win, *(const int16_t *)&ev[20], *(const int16_t *)&ev[22]);
    } else if (code == 8) {       /* LeaveNotify */
        g_mouse_x = g_mouse_y = -1;
    } else if (code == 2) {
        uint8_t keycode = ev[1];
        if (keycode == 65) gui_press(&R_PLAY, 1);       /* Space */
        else if (keycode == 32) gui_press(&R_OPEN, 6);  /* O = Open File */
        else if (keycode == 113) gui_press(&R_BACK, 3); /* Left */
        else if (keycode == 114) gui_press(&R_FWD, 4);  /* Right */
        else if (keycode == 24 || keycode == 9) g_gui_action = 5; /* Q / Esc */
    } else if (code == 33) {
        if (win->atom_delete && *(const uint32_t *)&ev[12] == win->atom_delete) g_gui_action = 5;
    }
}

static void gui_present_and_poll(GuiWindow *win) {
    if (win->mode == 1) {
        if (!win->mapped) {
            x11_apply_shape(win);
            uint32_t map[2] = { 8 | (2 << 16), win->wid };
            x11_send(win->x11_fd, map, sizeof(map));
            win->mapped = 1;
        }
        uint8_t hdr[24];
        for (int y = 0; y < GUI_H; y += 50) {
            int strip_h = (GUI_H - y < 50) ? GUI_H - y : 50;
            uint16_t words = (uint16_t)(6 + (GUI_W * strip_h));
            hdr[0] = 72; hdr[1] = 2;  /* PutImage, ZPixmap */
            *(uint16_t *)&hdr[2]  = words;
            *(uint32_t *)&hdr[4]  = win->wid;
            *(uint32_t *)&hdr[8]  = win->gcid;
            *(uint16_t *)&hdr[12] = GUI_W;
            *(uint16_t *)&hdr[14] = strip_h;
            *(int16_t  *)&hdr[16] = 0;
            *(int16_t  *)&hdr[18] = (int16_t)y;
            hdr[20] = 0; hdr[21] = win->depth; hdr[22] = 0; hdr[23] = 0;
            if (!x11_send(win->x11_fd, hdr, 24) ||
                !x11_send(win->x11_fd, &g_fb[y * GUI_W], GUI_W * strip_h * 4)) {
                g_gui_action = 5; /* lost the X server */
                return;
            }
        }

        for (;;) {
            ssize_t r = recv(win->x11_fd, win->inbuf + win->inlen,
                             sizeof(win->inbuf) - win->inlen, MSG_DONTWAIT);
            if (r == 0) { g_gui_action = 5; break; }
            if (r < 0) break;
            win->inlen += (int)r;
            int off = 0;
            for (; off + 32 <= win->inlen; off += 32) x11_handle_event(win, win->inbuf + off);
            memmove(win->inbuf, win->inbuf + off, win->inlen - off);
            win->inlen -= off;
        }
    } else if (win->mode == 3) {
        printf("\033[H");
        for (int ty = 0; ty < 20; ty++) {
            for (int tx = 0; tx < 80; tx++) {
                uint32_t c = g_fb[(PANEL_Y + ty * PANEL_H / 20) * GUI_W + PANEL_X + tx * PANEL_W / 80];
                printf("\033[48;2;%d;%d;%dm ", (c >> 16) & 255, (c >> 8) & 255, c & 255);
            }
            printf("\033[0m\n");
        }
        printf(" [SPACE] Play/Pause  [O] Open MP3  [A/D] Seek  [Q] Quit\n");
        fflush(stdout);
        char ch;
        while (read(STDIN_FILENO, &ch, 1) == 1) {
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
        fcntl(STDIN_FILENO, F_SETFL, win->orig_stdin_flags);
        tcsetattr(STDIN_FILENO, TCSANOW, &win->orig_term);
    }
}

/* ============================================================================
 * TRACK LOADING, SEEKING & MAIN LOOP
 * ============================================================================ */

typedef struct {
    uint8_t *buf;
    size_t *offsets;
    int total_frames;
    Mp3FrameHeader first_hdr;
    char title[96];
} Mp3Track;

/* A Xing/Info/VBRI frame carries encoder metadata, not audio */
static int is_info_frame(const uint8_t *frame, const Mp3FrameHeader *hdr) {
    if (hdr->frame_size < 4 + hdr->side_info_size + 8) return 0;
    /* Encoders disagree on whether the tag sits after the CRC word, so try both */
    for (int crc = 0; crc <= hdr->crc_protected * 2; crc += 2) {
        const uint8_t *p = frame + 4 + crc + hdr->side_info_size;
        if (!memcmp(p, "Xing", 4) || !memcmp(p, "Info", 4)) return 1;
    }
    return !memcmp(frame + 36, "VBRI", 4);
}

/* Load an MP3 file into memory and index all MPEG-1 Layer III frames */
static int load_mp3_file(const char *path, Mp3Track *trk) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long fsize = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (fsize < 128) { fclose(f); return 0; }
    size_t file_size = (size_t)fsize;

    uint8_t *buf = (uint8_t *)malloc(file_size + 8);
    if (!buf || fread(buf, 1, file_size, f) != file_size) {
        free(buf); fclose(f); return 0;
    }
    fclose(f);
    memset(buf + file_size, 0, 8);

    char title[96];
    const char *slash = strrchr(path, '/');
    snprintf(title, sizeof(title), "%s", slash ? slash + 1 : path);
    char *ext = strrchr(title, '.');
    if (ext && ext != title && strcasecmp(ext, ".mp3") == 0) *ext = '\0';
    size_t offset = parse_id3v2(buf, file_size, title, sizeof(title));

    size_t *offs = (size_t *)malloc(sizeof(size_t) * (file_size / 96 + 1));
    if (!offs) { free(buf); return 0; }
    int count = 0, in_sync = 0;
    Mp3FrameHeader first = { 0 };
    while (offset + 4 <= file_size) {
        Mp3FrameHeader hdr, next;
        if (!parse_frame_header(&buf[offset], &hdr) || offset + hdr.frame_size > file_size) {
            offset++;
            in_sync = 0;
            continue;
        }
        /* While searching for sync, demand that the following frame lines up too */
        size_t next_off = offset + (size_t)hdr.frame_size;
        if (!in_sync && next_off + 4 <= file_size &&
            (!parse_frame_header(&buf[next_off], &next) || next.sample_rate != hdr.sample_rate)) {
            offset++;
            continue;
        }
        in_sync = 1;
        if (count == 0 && is_info_frame(&buf[offset], &hdr)) {
            offset = next_off;
            continue;
        }
        if (count == 0) first = hdr;
        offs[count++] = offset;
        offset = next_off;
    }
    if (count == 0) { free(offs); free(buf); return 0; }

    free(trk->buf);
    free(trk->offsets);
    trk->buf          = buf;
    trk->offsets      = offs;
    trk->total_frames = count;
    trk->first_hdr    = first;
    snprintf(trk->title, sizeof(trk->title), "%s", title);
    return 1;
}

static int decode_track_frame(Mp3Decoder *dec, const Mp3Track *trk, int idx, Mp3FrameHeader *hdr) {
    const uint8_t *frame = &trk->buf[trk->offsets[idx]];
    if (!parse_frame_header(frame, hdr)) return 0;
    return decode_mp3_frame(dec, frame, hdr);
}

/* Jump to a frame, pre-decoding the frames before it so the bit reservoir is primed */
static int seek_track(Mp3Decoder *dec, const Mp3Track *trk, int target) {
    if (target < 0) target = 0;
    if (target >= trk->total_frames) target = trk->total_frames - 1;
    dec->res_len = 0;
    for (int f = (target > 2) ? target - 2 : 0; f < target; f++) {
        Mp3FrameHeader hdr;
        decode_track_frame(dec, trk, f, &hdr);
    }
    return target;
}

static int decode_to_file(const char *in_path, const char *out_path) {
    Mp3Track trk;
    memset(&trk, 0, sizeof(trk));
    if (!load_mp3_file(in_path, &trk)) { fprintf(stderr, "cannot load %s\n", in_path); return 1; }
    FILE *out = fopen(out_path, "wb");
    if (!out) { fprintf(stderr, "cannot write %s\n", out_path); return 1; }
    Mp3Decoder *dec = (Mp3Decoder *)calloc(1, sizeof(Mp3Decoder));
    for (int i = 0; i < trk.total_frames; i++) {
        Mp3FrameHeader hdr;
        decode_track_frame(dec, &trk, i, &hdr);
        fwrite(dec->pcm_out, sizeof(int16_t), (size_t)1152 * hdr.channels, out);
    }
    fprintf(stderr, "%s: %d frames, %d Hz, %d ch\n", trk.title, trk.total_frames,
            trk.first_hdr.sample_rate, trk.first_hdr.channels);
    fclose(out);
    free(dec);
    free(trk.offsets);
    free(trk.buf);
    return 0;
}

/* Native desktop file dialog run as a child process and polled without blocking,
 * so playback and the window keep running while the dialog is open */
typedef struct {
    pid_t pid;
    int fd;
    char path[1024];
    int len;
} FilePicker;

static void picker_open(FilePicker *pk) {
    if (pk->pid > 0) return;
    int fds[2];
    if (pipe(fds) < 0) return;
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return; }
    if (pid == 0) {
        dup2(fds[1], STDOUT_FILENO);
        close(fds[0]);
        close(fds[1]);
        /* exec replaces the shell, so killing pid closes the dialog itself */
        execl("/bin/sh", "sh", "-c",
              "exec 2>/dev/null; "
              "if command -v kdialog >/dev/null; then exec kdialog --getopenfilename \"$HOME\" '*.mp3 *.MP3'; "
              "elif command -v zenity >/dev/null; then exec zenity --file-selection --file-filter='*.mp3 *.MP3'; fi",
              (char *)NULL);
        _exit(127);
    }
    close(fds[1]);
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL, 0) | O_NONBLOCK);
    pk->pid = pid;
    pk->fd = fds[0];
    pk->len = 0;
}

static void picker_finish(FilePicker *pk) {
    close(pk->fd);
    waitpid(pk->pid, NULL, 0);
    pk->pid = 0;
    pk->fd = -1;
}

/* Returns 1 with pk->path set once the dialog has closed with a file chosen */
static int picker_poll(FilePicker *pk) {
    if (pk->pid <= 0) return 0;
    for (;;) {
        ssize_t r = read(pk->fd, pk->path + pk->len, sizeof(pk->path) - 1 - pk->len);
        if (r > 0 && pk->len + r < (int)sizeof(pk->path) - 1) { pk->len += (int)r; continue; }
        if (r < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
        if (r > 0) pk->len += (int)r;
        break; /* EOF: the dialog closed */
    }
    picker_finish(pk);
    pk->path[pk->len] = '\0';
    pk->path[strcspn(pk->path, "\r\n")] = '\0';
    return pk->path[0] != '\0';
}

static void picker_cancel(FilePicker *pk) {
    if (pk->pid <= 0) return;
    kill(pk->pid, SIGTERM);
    picker_finish(pk);
}

static volatile sig_atomic_t g_quit = 0;

static void on_signal(int sig) {
    (void)sig;
    g_quit = 1;
}

int main(int argc, char *argv[]) {
    init_dsp_tables();
    signal(SIGPIPE, SIG_IGN);

    if (argc >= 4 && strcmp(argv[1], "--decode") == 0) return decode_to_file(argv[2], argv[3]);

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    Mp3Track trk;
    memset(&trk, 0, sizeof(trk));
    Mp3FrameHeader demo_hdr = { 1, 3, 0, 128000, 44100, 0, 0, 1, 2, 2, 417, 32 };
    trk.first_hdr = demo_hdr;
    snprintf(trk.title, sizeof(trk.title), "PRESS O TO OPEN AN MP3 - SYNTH DEMO");

    if (argc >= 2 && !load_mp3_file(argv[1], &trk))
        fprintf(stderr, "Could not load '%s' as an MPEG-1 Layer III file\n", argv[1]);

    Mp3Decoder *dec = (Mp3Decoder *)calloc(1, sizeof(Mp3Decoder));
    RawAudioOut ao;
    GuiWindow gui;

    audio_init(&ao, trk.first_hdr.sample_rate, trk.first_hdr.channels);
    gui_init(&gui);

    int cur_frame = 0;
    int paused = 0;
    int demo_frames = 2000;
    double next_deadline = now_seconds();
    FilePicker picker = { 0, -1, "", 0 };

    while (!g_quit) {
        Mp3FrameHeader hdr = trk.first_hdr;
        int active_total = (trk.total_frames > 0) ? trk.total_frames : demo_frames;

        if (!paused) {
            if (trk.total_frames > 0) decode_track_frame(dec, &trk, cur_frame, &hdr);
            else                      run_demo_dsp_frame(dec, &hdr, cur_frame);

            if (!audio_write(&ao, dec->pcm_out, 1152, hdr.channels)) {
                /* No audio sink to block on: keep real time with the clock instead */
                next_deadline += 1152.0 / hdr.sample_rate;
                double wait = next_deadline - now_seconds();
                if (wait > 0) usleep((useconds_t)(wait * 1e6));
                else next_deadline = now_seconds();
            }
            if (++cur_frame >= active_total) {
                cur_frame = 0;
                dec->res_len = 0;
            }
        } else {
            usleep(33000);
            next_deadline = now_seconds();
        }

        if (paused || (cur_frame & 1) == 0) {
            render_gui_frame(dec, &hdr, trk.title, cur_frame, active_total, paused, picker.pid > 0);
            gui_present_and_poll(&gui);
        }

        if (g_gui_action != 0) {
            int act = g_gui_action;
            g_gui_action = 0;
            int skip = (int)(5.0 * hdr.sample_rate / 1152.0 + 0.5);
            int target = 0, do_seek = 0;
            if (act == 1) paused = !paused;
            else if (act == 3) { target = cur_frame - skip; do_seek = 1; }
            else if (act == 4) { target = cur_frame + skip; do_seek = 1; }
            else if (act == 5) break;
            else if (act == 6) picker_open(&picker);
            else if (act == 7) gui_minimize(&gui);
            else if (act >= 1000) {
                target = (int)(((long)active_total * (act - 1000)) / 1000);
                do_seek = 1;
            }
            if (do_seek) {
                if (target < 0) target = 0;
                if (target >= active_total) target = active_total - 1;
                cur_frame = (trk.total_frames > 0) ? seek_track(dec, &trk, target) : target;
            }
        }

        if (picker_poll(&picker) && load_mp3_file(picker.path, &trk)) {
            cur_frame = 0;
            memset(dec, 0, sizeof(*dec));
            if (ao.sample_rate != trk.first_hdr.sample_rate ||
                ao.channels != trk.first_hdr.channels || ao.broken) {
                audio_close(&ao);
                audio_init(&ao, trk.first_hdr.sample_rate, trk.first_hdr.channels);
            }
            next_deadline = now_seconds();
        }
    }

    picker_cancel(&picker);

    gui_close(&gui);
    audio_close(&ao);
    free(dec);
    free(trk.offsets);
    free(trk.buf);
    return 0;
}
