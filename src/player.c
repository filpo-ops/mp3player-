/*
 * ISO/IEC 11172-3 From-Scratch MP3 Decoder & Zero-Library Graphical Player
 * Plays and converts MP3, WAV, AIFF and FLAC: every decoder and encoder (MP3 included) is here
 * Draws its own window over the raw X11 protocol (Xorg, or XWayland under Wayland); no args needed
 *
 * Compile: gcc src/player.c -o mp3_player -lm -O2 -pthread
 * Run:     ./mp3_player [file.mp3|.flac|.wav|.aiff]   (one file: it and its folder; no file: the last track, paused where it stopped)
 *          ./mp3_player a.flac b.mp3 some/folder ...  (a playlist of exactly these)
 * Convert: ./mp3_player --convert in.flac out.mp3 [kbps]   (output format from the extension)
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
#include <limits.h>
#include <stddef.h>
#include <signal.h>
#include <pthread.h>

#include <fcntl.h>
#include <dirent.h>
#include <poll.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/ipc.h>
#include <sys/mman.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <sys/stat.h>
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
/* Encoder side: analysis window, matrixing and forward MDCT (window folded in) */
static float g_ana_win[512];
static float g_ana_cos[32][64];
static float g_mdct_cos[18][36];
/* FLAC frame header (CRC-8, poly 0x07) and frame (CRC-16, poly 0x8005) checksums */
static uint8_t g_crc8[256];
static uint16_t g_crc16[256];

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

    /* Analysis window C[i] = D[i] / 32 (ISO 11172-3 Table C.1). The forward MDCT
     * carries the long-block window and the 2/N factor that makes MDCT followed
     * by the decoder's IMDCT and overlap-add an identity. */
    for (int i = 0; i < 512; i++) g_ana_win[i] = g_synth_win[i] / 32.0f;
    for (int k = 0; k < 32; k++)
        for (int i = 0; i < 64; i++)
            g_ana_cos[k][i] = (float)cos((2 * k + 1) * (i - 16) * M_PI / 64.0);
    for (int m = 0; m < 18; m++)
        for (int n = 0; n < 36; n++)
            g_mdct_cos[m][n] = g_imdct_win[0][n] * (float)cos(M_PI / 72.0 * (2 * n + 19) * (2 * m + 1)) / 9.0f;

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

static uint32_t id3_size(const uint8_t *p, int syncsafe) {
    if (syncsafe)
        return ((uint32_t)(p[0] & 0x7F) << 21) | ((uint32_t)(p[1] & 0x7F) << 14) |
               ((uint32_t)(p[2] & 0x7F) << 7)  |  (uint32_t)(p[3] & 0x7F);
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* The GUI font is ASCII: append code point cp with accented Latin letters
 * reduced to their base letter and anything else outside ASCII as '?' */
static void ascii_put(char *out, size_t *n, size_t out_max, uint32_t cp) {
    static const char LATIN1[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPsaaaaaaaceeeeiiiidnooooo/ouuuuypy";
    char c = (cp >= 32 && cp < 127) ? (char)cp : (cp >= 0xC0 && cp <= 0xFF) ? LATIN1[cp - 0xC0] :
             (cp == 0x2018 || cp == 0x2019) ? '\'' : (cp >= 0xA0) ? '?' : 0;
    if (c && *n + 1 < out_max) out[(*n)++] = c;
}

static void ascii_end(char *out, size_t n) {
    while (n > 0 && out[n - 1] == ' ') n--;
    out[n] = '\0';
}

/* UTF-8 text (tags, file names) to ASCII, stopping at a NUL */
static void text_utf8(const uint8_t *p, size_t len, char *out, size_t out_max) {
    size_t n = 0;
    for (size_t i = 0; i < len && p[i]; ) {
        uint32_t cp = p[i++];
        int extra = (cp >= 0xF0) ? 3 : (cp >= 0xE0) ? 2 : (cp >= 0xC0) ? 1 : 0;
        if (extra) cp &= 0x3Fu >> extra;
        while (extra-- > 0 && i < len) cp = (cp << 6) | (p[i++] & 0x3F);
        ascii_put(out, &n, out_max, cp);
    }
    ascii_end(out, n);
}

/* An ID3 text frame: encoding byte (Latin-1, UTF-16 with BOM, UTF-16BE, UTF-8), then text */
static void id3_text(const uint8_t *p, size_t len, char *out, size_t out_max) {
    size_t n = 0, i = 1;
    if (len == 0) { out[0] = '\0'; return; }
    if (p[0] == 3) { text_utf8(p + 1, len - 1, out, out_max); return; }
    if (p[0] == 1 || p[0] == 2) {
        int be = (p[0] == 2);
        if (p[0] == 1 && len >= 3 && ((p[1] == 0xFE && p[2] == 0xFF) || (p[1] == 0xFF && p[2] == 0xFE))) {
            be = (p[1] == 0xFE);
            i = 3;
        }
        for (; i + 1 < len; i += 2) {
            uint32_t cp = be ? ((uint32_t)p[i] << 8 | p[i + 1]) : ((uint32_t)p[i + 1] << 8 | p[i]);
            if (!cp) break;
            ascii_put(out, &n, out_max, cp);
        }
    } else {
        for (; i < len && p[i]; i++) ascii_put(out, &n, out_max, p[i]);
    }
    ascii_end(out, n);
}

/* Tags as written, in UTF-8, for the desktop (the GUI font only has ASCII), and
 * where the embedded cover picture is */
typedef struct {
    char title[256], artist[256], album[256];
    int track_no;
    float replay_gain;
    int has_replay_gain;
    const uint8_t *art;
    size_t art_len;
    int art_front;   /* the picture is marked as the front cover */
} ExtraTags;

/* Copy text as valid UTF-8, up to a NUL: stray bytes become '?' */
static void utf8_copy(const uint8_t *p, size_t len, char *out, size_t out_max) {
    size_t n = 0;
    for (size_t i = 0; i < len && p[i] && n + 5 < out_max; ) {
        uint8_t c = p[i];
        int extra = (c < 0x80) ? 0 : (c >= 0xC2 && c < 0xE0) ? 1 : (c >= 0xE0 && c < 0xF0) ? 2 : (c >= 0xF0 && c < 0xF5) ? 3 : -1;
        int ok = extra >= 0 && i + (size_t)extra < len;
        for (int k = 1; ok && k <= extra; k++) ok = (p[i + k] & 0xC0) == 0x80;
        /* no overlong forms, UTF-16 surrogates or code points past U+10FFFF */
        if (ok && extra >= 2) {
            uint8_t d = p[i + 1];
            ok = !((c == 0xE0 && d < 0xA0) || (c == 0xED && d >= 0xA0) || (c == 0xF0 && d < 0x90) || (c == 0xF4 && d >= 0x90));
        }
        if (!ok) { out[n++] = '?'; i++; continue; }
        for (int k = 0; k <= extra; k++) out[n++] = (char)p[i++];
    }
    out[n] = '\0';
}

static void utf8_put(char *out, size_t *n, size_t out_max, uint32_t cp) {
    if (*n + 5 >= out_max) return;
    if (cp < 0x80) out[(*n)++] = (char)cp;
    else if (cp < 0x800) { out[(*n)++] = (char)(0xC0 | cp >> 6); out[(*n)++] = (char)(0x80 | (cp & 63)); }
    else if (cp < 0x10000) {
        out[(*n)++] = (char)(0xE0 | cp >> 12); out[(*n)++] = (char)(0x80 | (cp >> 6 & 63)); out[(*n)++] = (char)(0x80 | (cp & 63));
    } else {
        out[(*n)++] = (char)(0xF0 | cp >> 18); out[(*n)++] = (char)(0x80 | (cp >> 12 & 63));
        out[(*n)++] = (char)(0x80 | (cp >> 6 & 63)); out[(*n)++] = (char)(0x80 | (cp & 63));
    }
}

/* An ID3 text frame as UTF-8 */
static void id3_text_utf8(const uint8_t *p, size_t len, char *out, size_t out_max) {
    size_t n = 0, i = 1;
    if (len == 0) { out[0] = '\0'; return; }
    if (p[0] == 3) { utf8_copy(p + 1, len - 1, out, out_max); return; }
    if (p[0] == 1 || p[0] == 2) {
        int be = (p[0] == 2);
        if (p[0] == 1 && len >= 3 && ((p[1] == 0xFE && p[2] == 0xFF) || (p[1] == 0xFF && p[2] == 0xFE))) {
            be = (p[1] == 0xFE);
            i = 3;
        }
        for (; i + 1 < len; i += 2) {
            uint32_t cp = be ? ((uint32_t)p[i] << 8 | p[i + 1]) : ((uint32_t)p[i + 1] << 8 | p[i]);
            if (!cp) break;
            if (cp >= 0xD800 && cp < 0xDC00 && i + 3 < len) { /* surrogate pair */
                uint32_t lo = be ? ((uint32_t)p[i + 2] << 8 | p[i + 3]) : ((uint32_t)p[i + 3] << 8 | p[i + 2]);
                if (lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); i += 2; }
                else cp = '?';
            } else if (cp >= 0xD800 && cp < 0xE000) cp = '?';
            utf8_put(out, &n, out_max, cp);
        }
    } else {
        for (; i < len && p[i]; i++) utf8_put(out, &n, out_max, p[i]);
    }
    out[n] = '\0';
}

/* ID3 APIC ("PIC" in v2.2): keep the picture, a front cover over anything else */
static void id3_picture(const uint8_t *p, size_t len, int v22, ExtraTags *x) {
    if (len < 6) return;
    size_t i = 1;
    int enc = p[0];
    if (v22) i += 3;
    else { while (i < len && p[i]) i++; i++; }
    if (i >= len) return;
    int type = p[i++];
    if (enc == 1 || enc == 2) { /* a UTF-16 description ends in a double NUL */
        while (i + 1 < len && (p[i] || p[i + 1])) i += 2;
        i += 2;
    } else {
        while (i < len && p[i]) i++;
        i++;
    }
    if (i >= len || (x->art && (x->art_front || type != 3))) return;
    x->art = p + i;
    x->art_len = len - i;
    x->art_front = (type == 3);
}

static size_t parse_id3v2(const uint8_t *data, size_t size, char *artist, size_t artist_max,
                          char *title, size_t title_max, ExtraTags *x) {
    if (size < 10 || data[0] != 'I' || data[1] != 'D' || data[2] != '3') return 0;
    int ver = data[3];
    size_t tag_end = 10 + id3_size(&data[6], 1) + ((data[5] & 0x10) ? 10 : 0);
    if (tag_end > size) tag_end = size;

    size_t pos = 10;
    if ((data[5] & 0x40) && ver >= 3 && pos + 4 <= tag_end)
        pos += (ver == 4) ? id3_size(&data[pos], 1) : 4 + id3_size(&data[pos], 0);

    int id_len = (ver == 2) ? 3 : 4, hdr_len = (ver == 2) ? 6 : 10;
    while (pos + hdr_len <= tag_end && data[pos] != 0) {
        size_t fsize;
        if (ver == 2) fsize = ((size_t)data[pos + 3] << 16) | ((size_t)data[pos + 4] << 8) | data[pos + 5];
        else          fsize = id3_size(&data[pos + 4], ver == 4);
        if (fsize == 0 || pos + hdr_len + fsize > tag_end) break;
        const uint8_t *body = &data[pos + hdr_len];
        if (!memcmp(&data[pos], ver == 2 ? "TT2" : "TIT2", id_len)) id3_text(body, fsize, title, title_max);
        if (!memcmp(&data[pos], ver == 2 ? "TP1" : "TPE1", id_len)) id3_text(body, fsize, artist, artist_max);
        if (!memcmp(&data[pos], ver == 2 ? "TT2" : "TIT2", id_len)) id3_text_utf8(body, fsize, x->title, sizeof(x->title));
        if (!memcmp(&data[pos], ver == 2 ? "TP1" : "TPE1", id_len)) id3_text_utf8(body, fsize, x->artist, sizeof(x->artist));
        if (!memcmp(&data[pos], ver == 2 ? "TAL" : "TALB", id_len)) id3_text_utf8(body, fsize, x->album, sizeof(x->album));
        if (!memcmp(&data[pos], ver == 2 ? "TRK" : "TRCK", id_len)) {
            char num[16];
            id3_text(body, fsize, num, sizeof(num));
            x->track_no = atoi(num);
        }
        if (!memcmp(&data[pos], ver == 2 ? "TXX" : "TXXX", id_len) && fsize >= 2) {
            uint8_t enc = body[0];
            if (enc == 0 || enc == 3) {
                const char *desc = (const char *)body + 1;
                size_t dlen = 0;
                while (1 + dlen < fsize && desc[dlen]) dlen++;
                if (1 + dlen + 1 < fsize) {
                    const char *val = desc + dlen + 1;
                    if (!strcasecmp(desc, "replaygain_track_gain") || !strcasecmp(desc, "REPLAYGAIN_TRACK_GAIN")) {
                        x->replay_gain = (float)atof(val);
                        x->has_replay_gain = 1;
                    }
                }
            }
        }
        if (!memcmp(&data[pos], "RVA2", id_len) && fsize >= 5) {
            const uint8_t *p = body;
            size_t rem = fsize;
            while (rem > 0 && *p != 0) { p++; rem--; }
            if (rem >= 4 && *p == 0) {
                p++; rem--;
                if (p[0] == 1) {
                    int16_t adj = (int16_t)(((uint16_t)p[1] << 8) | p[2]);
                    x->replay_gain = (float)adj / 512.0f;
                    x->has_replay_gain = 1;
                }
            }
        }
        if (!memcmp(&data[pos], ver == 2 ? "PIC" : "APIC", id_len)) id3_picture(body, fsize, ver == 2, x);
        pos += hdr_len + fsize;
    }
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

/* Spectrum display: the magnitude of each subband's 18 lines (IMDCT input) */
static void subband_meter(Mp3Decoder *dec, const float xr[576]) {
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
        memset(xr, 0, sizeof(xr));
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
        subband_meter(dec, xr[0]);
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
 * HYBRID ANALYSIS FILTERBANK: THE ENCODER'S STAGES 4 - 5, RUN FORWARD
 * ============================================================================ */

/* Polyphase analysis followed by a windowed MDCT in each subband: the inverse of
 * the decoder's synthesis + IMDCT, so the 576 lines it makes decode back to the
 * input. It also gives WAV / AIFF / FLAC tracks the same spectrum as MP3s. */
typedef struct {
    float fifo[512];     /* filterbank input history, newest sample first */
    float prev[32][18];  /* last granule's subband samples: the MDCT's first half */
} Analysis;

/* One granule of one channel: 576 samples (stride apart, range -1..1) -> xr[576] */
static void analysis_granule(Analysis *a, const float *pcm, int stride, float xr[576]) {
    float sb[18][32];
    for (int s = 0; s < 18; s++) {
        memmove(a->fifo + 32, a->fifo, sizeof(float) * 480);
        for (int i = 0; i < 32; i++) a->fifo[31 - i] = pcm[(s * 32 + i) * stride];
        float y[64];
        for (int i = 0; i < 64; i++) {
            float sum = 0.0f;
            for (int j = 0; j < 512; j += 64) sum += g_ana_win[i + j] * a->fifo[i + j];
            y[i] = sum;
        }
        for (int k = 0; k < 32; k++) {
            float sum = 0.0f;
            for (int i = 0; i < 64; i++) sum += g_ana_cos[k][i] * y[i];
            sb[s][k] = sum;
        }
    }
    for (int k = 0; k < 32; k++) {
        /* The decoder negates odd samples of odd subbands after its IMDCT; undo that first */
        float z[36];
        for (int n = 0; n < 18; n++) {
            z[n] = a->prev[k][n];
            z[n + 18] = ((k & 1) && (n & 1)) ? -sb[n][k] : sb[n][k];
            a->prev[k][n] = z[n + 18];
        }
        for (int m = 0; m < 18; m++) {
            float sum = 0.0f;
            for (int n = 0; n < 36; n++) sum += g_mdct_cos[m][n] * z[n];
            xr[k * 18 + m] = sum;
        }
    }
}

/* ============================================================================
 * AUDIO FILES: WAV, AIFF & FLAC READERS, AND THE TRACK EVERY FORMAT BECOMES
 * ============================================================================ */

enum { FMT_MP3, FMT_WAV, FMT_AIFF, FMT_FLAC, FMT_COUNT };
static const char *const FMT_NAME[FMT_COUNT] = { "MP3", "WAV", "AIFF", "FLAC" };
static const char *const FMT_EXT[FMT_COUNT]  = { ".mp3", ".wav", ".aiff", ".flac" };

static uint32_t le16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }
static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be24(const uint8_t *p) { return (uint32_t)p[0] << 16 | be16(p + 1); }
static uint32_t be32(const uint8_t *p) { return be16(p) << 16 | be16(p + 2); }

/* One FLAC frame in the seek index */
typedef struct { size_t offset; uint64_t first; } FlacSeek;

/* A loaded file of any format. Readers hand out 1152-sample blocks (an MP3
 * frame's worth) of 24-bit samples in int32, at most two channels. */
typedef struct {
    int format;                  /* FMT_* */
    char path[1024];
    char title[168];             /* "ARTIST - TITLE" for the header */
    char artist[64], song[100];  /* tags, carried over by the converter */
    char kind[24];               /* header chip, e.g. "FLAC 16-BIT" */
    uint8_t *buf;                /* the whole file, plus 16 zero bytes */
    size_t size;
    int sample_rate, channels, bits, kbps;
    long total_samples;          /* per channel */
    int total_frames;            /* 1152-sample blocks (MP3: frames) */
    /* MP3: frame index */
    size_t *offsets;
    Mp3FrameHeader first_hdr;
    /* WAV / AIFF: interleaved samples inside buf */
    size_t data_off;
    int file_channels, sample_bytes, big_endian, is_float, unsigned8;
    /* FLAC: frame index and the most recently decoded frame */
    int flac_bits, flac_frames, cached_frame, cached_len;
    FlacSeek *seek;
    int32_t *work;               /* every channel of one frame */
    int32_t *cache;              /* that frame, interleaved, 24-bit */
    /* MP3: samples of the encoder's delay and padding to cut, from the LAME tag */
    long skip_start;
    float replay_gain;
    int has_replay_gain;
    ExtraTags tags;
} Track;

static int wav_open(Track *t) {
    const uint8_t *b = t->buf;
    if (t->size < 12 || memcmp(b, "RIFF", 4) || memcmp(b + 8, "WAVE", 4)) return 0;
    int tag = 0;
    size_t pos = 12, data_len = 0;
    while (pos + 8 <= t->size) {
        const uint8_t *c = b + pos;
        size_t body = pos + 8, len = le32(c + 4);
        if (len > t->size - body) len = t->size - body; /* streamed WAVs leave the size open */
        if (!memcmp(c, "fmt ", 4) && len >= 16) {
            tag = (int)le16(c + 8);
            t->file_channels = (int)le16(c + 10);
            t->sample_rate = (int)le32(c + 12);
            t->bits = (int)le16(c + 22);
            if (tag == 0xFFFE && len >= 40) tag = (int)le16(c + 32); /* WAVE_FORMAT_EXTENSIBLE sub-format */
        } else if (!memcmp(c, "data", 4)) {
            t->data_off = body;
            data_len = len;
        } else if (!memcmp(c, "LIST", 4) && len >= 4 && !memcmp(c + 8, "INFO", 4)) {
            for (size_t p = body + 4; p + 8 <= body + len; ) {
                size_t sl = le32(b + p + 4);
                if (sl > body + len - p - 8) break;
                if (!memcmp(b + p, "INAM", 4)) text_utf8(b + p + 8, sl, t->song, sizeof(t->song));
                if (!memcmp(b + p, "IART", 4)) text_utf8(b + p + 8, sl, t->artist, sizeof(t->artist));
                p += 8 + sl + (sl & 1);
            }
        }
        pos = body + len + (len & 1);
    }
    int pcm_ok = (tag == 1 && (t->bits == 8 || t->bits == 16 || t->bits == 24 || t->bits == 32)) ||
                 (tag == 3 && (t->bits == 32 || t->bits == 64));
    if (!t->data_off || !pcm_ok || t->file_channels < 1 || t->sample_rate < 1000) return 0;
    t->format = FMT_WAV;
    t->is_float = (tag == 3);
    t->unsigned8 = (t->bits == 8);
    t->sample_bytes = t->bits / 8;
    t->total_samples = (long)(data_len / ((size_t)t->sample_bytes * t->file_channels));
    return 1;
}

/* 80-bit IEEE extended float, the sample rate field of AIFF */
static double read_ext80(const uint8_t *p) {
    int e = ((p[0] & 0x7F) << 8) | p[1];
    uint64_t m = ((uint64_t)be32(p + 2) << 32) | be32(p + 6);
    double v = ldexp((double)m, e - 16383 - 63);
    return (p[0] & 0x80) ? -v : v;
}

static int aiff_open(Track *t) {
    const uint8_t *b = t->buf;
    if (t->size < 12 || memcmp(b, "FORM", 4) || (memcmp(b + 8, "AIFF", 4) && memcmp(b + 8, "AIFC", 4))) return 0;
    int aifc = !memcmp(b + 8, "AIFC", 4), have_comm = 0;
    char comp[4] = { 'N', 'O', 'N', 'E' };
    long frames = 0;
    size_t pos = 12, data_len = 0;
    while (pos + 8 <= t->size) {
        const uint8_t *c = b + pos;
        size_t body = pos + 8, len = be32(c + 4);
        if (len > t->size - body) len = t->size - body;
        if (!memcmp(c, "COMM", 4) && len >= 18) {
            t->file_channels = (int)be16(c + 8);
            frames = (long)be32(c + 10);
            t->bits = (int)be16(c + 14);
            t->sample_rate = (int)lround(read_ext80(c + 16));
            if (aifc && len >= 22) memcpy(comp, c + 26, 4);
            have_comm = 1;
        } else if (!memcmp(c, "SSND", 4) && len >= 8) {
            size_t skip = 8 + be32(c + 8);
            t->data_off = body + (skip < len ? skip : len);
            data_len = len - (t->data_off - body);
        } else if (!memcmp(c, "NAME", 4)) {
            text_utf8(c + 8, len, t->song, sizeof(t->song));
        } else if (!memcmp(c, "AUTH", 4)) {
            text_utf8(c + 8, len, t->artist, sizeof(t->artist));
        }
        pos = body + len + (len & 1);
    }
    if (!have_comm || !t->data_off || t->file_channels < 1 || t->sample_rate < 1000) return 0;
    if (!memcmp(comp, "NONE", 4) || !memcmp(comp, "twos", 4)) t->big_endian = 1;
    else if (!memcmp(comp, "fl32", 4) || !memcmp(comp, "FL32", 4)) { t->big_endian = 1; t->is_float = 1; t->bits = 32; }
    else if (memcmp(comp, "sowt", 4)) return 0; /* sowt is little-endian PCM; others are compressed */
    if (t->bits < 1 || t->bits > 32) return 0;
    t->format = FMT_AIFF;
    t->sample_bytes = (t->bits + 7) / 8; /* samples are left-justified in whole bytes */
    t->total_samples = (long)(data_len / ((size_t)t->sample_bytes * t->file_channels));
    if (frames < t->total_samples) t->total_samples = frames;
    return 1;
}

/* One stored WAV / AIFF sample as a 24-bit value */
static int32_t pcm_fetch(const Track *t, const uint8_t *p) {
    int n = t->sample_bytes;
    if (t->is_float) {
        double v;
        if (n == 4) {
            uint32_t u = t->big_endian ? be32(p) : le32(p);
            float f;
            memcpy(&f, &u, 4);
            v = f;
        } else {
            uint64_t u = 0;
            for (int k = 0; k < 8; k++) u = (u << 8) | p[t->big_endian ? k : 7 - k];
            memcpy(&v, &u, 8);
        }
        v *= 8388608.0;
        return (int32_t)(v > 8388607.0 ? 8388607.0 : v < -8388608.0 ? -8388608.0 : v);
    }
    /* Assemble the sample left-justified in 32 bits, most significant byte first */
    uint32_t u = 0;
    for (int k = 0; k < n; k++) u |= (uint32_t)p[t->big_endian ? k : n - 1 - k] << (24 - 8 * k);
    if (t->unsigned8) u ^= 0x80000000u;
    return (int32_t)u >> 8;
}

/* ---- FLAC: a bit reader over the whole file, MSB first ---- */
typedef struct { const uint8_t *buf; size_t len, pos; } FlacBits; /* pos in bits */

static uint64_t fl_peek(const FlacBits *b) {
    size_t i = b->pos >> 3;
    uint64_t v = 0;
    for (int k = 0; k < 8; k++) v = (v << 8) | (i + k < b->len ? b->buf[i + k] : 0);
    return v << (b->pos & 7); /* at least 57 valid bits */
}

static uint32_t fl_bits(FlacBits *b, int n) {
    if (n == 0) return 0;
    uint32_t v = (uint32_t)(fl_peek(b) >> (64 - n));
    b->pos += (size_t)n;
    return v;
}

static int32_t fl_sbits(FlacBits *b, int n) {
    if (n == 0) return 0;
    int64_t v = (int64_t)fl_peek(b) >> (64 - n);
    b->pos += (size_t)n;
    return (int32_t)v;
}

/* Count zero bits up to and including the next one */
static uint32_t fl_unary(FlacBits *b) {
    uint32_t zeros = 0;
    for (;;) {
        uint64_t v = fl_peek(b);
        if (v >> 7) {
            int z = __builtin_clzll(v);
            b->pos += (size_t)z + 1;
            return zeros + (uint32_t)z;
        }
        b->pos += 57;
        zeros += 57;
        if (b->pos > b->len * 8) return zeros;
    }
}

typedef struct { int block, rate, assign, channels, bits, hdr_len, variable; uint64_t number; } FlacFrame;

/* Parse and CRC-check a frame header at p */
static int flac_header(const uint8_t *p, const Track *t, FlacFrame *f) {
    static const int BLOCK[16] = { 0, 192, 576, 1152, 2304, 4608, 0, 0, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768 };
    static const int RATE[12] = { 0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000 };
    static const int SIZE[8] = { 0, 8, 12, 0, 16, 20, 24, 32 };
    if (p[0] != 0xFF || (p[1] & 0xFE) != 0xF8) return 0;
    int bs = p[2] >> 4, sr = p[2] & 15, ch = p[3] >> 4, ss = (p[3] >> 1) & 7;
    if (bs == 0 || sr == 15 || ch > 10 || ss == 3 || (p[3] & 1)) return 0;
    /* Frame or sample number, UTF-8 style: the lead byte's 1 bits count the bytes */
    int extra = 0;
    uint64_t v = p[4];
    if (v >= 0x80) {
        while (extra < 7 && (v & (0x40u >> extra))) extra++;
        if (extra == 0 || extra == 7) return 0;
        v &= 0x3Fu >> extra;
    }
    for (int k = 0; k < extra; k++) {
        if ((p[5 + k] & 0xC0) != 0x80) return 0;
        v = (v << 6) | (p[5 + k] & 0x3F);
    }
    int i = 5 + extra;
    f->variable = p[1] & 1;
    f->number = v;
    if (bs == 6)      f->block = p[i++] + 1;
    else if (bs == 7) { f->block = (int)be16(p + i) + 1; i += 2; }
    else              f->block = BLOCK[bs];
    if (sr == 0)       f->rate = t->sample_rate;
    else if (sr < 12)  f->rate = RATE[sr];
    else if (sr == 12) f->rate = p[i++] * 1000;
    else { f->rate = (int)be16(p + i) * (sr == 14 ? 10 : 1); i += 2; }
    f->bits = ss ? SIZE[ss] : t->flac_bits;
    f->assign = ch;
    f->channels = (ch < 8) ? ch + 1 : 2;
    uint8_t crc = 0;
    for (int k = 0; k < i; k++) crc = g_crc8[crc ^ p[k]];
    if (crc != p[i]) return 0;
    f->hdr_len = i + 1;
    return 1;
}

/* Damaged streams can push predictions past 32 bits: wrap like two's complement
 * hardware instead of overflowing a signed int, which C leaves undefined */
static int32_t wrap32(int64_t v) {
    return (int32_t)(uint32_t)(uint64_t)v;
}

/* Rice-coded residual into out[order..n), partition by partition */
static int flac_residual(FlacBits *b, int order, int n, int32_t *out) {
    int method = (int)fl_bits(b, 2);
    if (method > 1) return 0;
    int pbits = method ? 5 : 4, escape = method ? 31 : 15;
    int porder = (int)fl_bits(b, 4), parts = 1 << porder, psize = n >> porder;
    if (psize < order || (porder && (n & (parts - 1)))) return 0;
    int i = order;
    for (int p = 0; p < parts; p++) {
        int k = (int)fl_bits(b, pbits), end = (p + 1) * psize;
        if (k == escape) {
            int raw = (int)fl_bits(b, 5);
            for (; i < end; i++) out[i] = fl_sbits(b, raw);
        } else {
            for (; i < end; i++) {
                uint32_t q = fl_unary(b); /* two statements: the reads must happen in this order */
                uint32_t u = (q << k) | fl_bits(b, k);
                out[i] = (int32_t)(u >> 1) ^ -(int32_t)(u & 1);
            }
        }
    }
    return 1;
}

static int flac_subframe(FlacBits *b, int bps, int n, int32_t *out) {
    if (fl_bits(b, 1)) return 0;
    int type = (int)fl_bits(b, 6), wasted = 0;
    if (fl_bits(b, 1)) wasted = (int)fl_unary(b) + 1;
    bps -= wasted;
    if (bps < 1 || bps > 32) return 0;
    if (type == 0) {
        int32_t v = fl_sbits(b, bps);
        for (int i = 0; i < n; i++) out[i] = v;
    } else if (type == 1) {
        for (int i = 0; i < n; i++) out[i] = fl_sbits(b, bps);
    } else if (type >= 8 && type <= 12) {
        /* Fixed polynomial predictors; the residual is restored in place */
        int order = type - 8;
        if (order > n) return 0;
        for (int i = 0; i < order; i++) out[i] = fl_sbits(b, bps);
        if (!flac_residual(b, order, n, out)) return 0;
        for (int i = order; i < n; i++) {
            switch (order) {
            case 1: out[i] = wrap32((int64_t)out[i] + out[i - 1]); break;
            case 2: out[i] = wrap32((int64_t)out[i] + 2LL * out[i - 1] - out[i - 2]); break;
            case 3: out[i] = wrap32((int64_t)out[i] + 3LL * out[i - 1] - 3LL * out[i - 2] + out[i - 3]); break;
            case 4: out[i] = wrap32((int64_t)out[i] + 4LL * out[i - 1] - 6LL * out[i - 2] + 4LL * out[i - 3] - out[i - 4]); break;
            }
        }
    } else if (type >= 32) {
        int order = type - 31;
        if (order > n) return 0;
        for (int i = 0; i < order; i++) out[i] = fl_sbits(b, bps);
        int precision = (int)fl_bits(b, 4) + 1, shift = fl_sbits(b, 5);
        if (precision == 16 || shift < 0) return 0;
        int32_t coef[32];
        for (int j = 0; j < order; j++) coef[j] = fl_sbits(b, precision);
        if (!flac_residual(b, order, n, out)) return 0;
        for (int i = order; i < n; i++) {
            int64_t sum = 0;
            for (int j = 0; j < order; j++) sum += (int64_t)coef[j] * out[i - 1 - j];
            out[i] = wrap32(out[i] + (sum >> shift));
        }
    } else {
        return 0;
    }
    if (wasted)
        for (int i = 0; i < n; i++) out[i] = (int32_t)((uint32_t)out[i] << wasted);
    return 1;
}

/* Decode index entry fi into t->cache */
static int flac_decode(Track *t, int fi) {
    if (t->cached_frame == fi) return 1;
    FlacFrame f;
    size_t off = t->seek[fi].offset;
    if (!flac_header(t->buf + off, t, &f) || f.channels != t->file_channels || f.bits > 24) return 0;
    int n = f.block;
    FlacBits b = { t->buf, t->size, (off + (size_t)f.hdr_len) * 8 };
    for (int c = 0; c < f.channels; c++) {
        /* The side channel of a stereo pair needs one more bit */
        int side = (f.assign == 8 && c == 1) || (f.assign == 9 && c == 0) || (f.assign == 10 && c == 1);
        if (!flac_subframe(&b, f.bits + side, n, t->work + (size_t)c * n)) return 0;
    }
    int32_t *l = t->work, *r = t->work + n;
    for (int i = 0; f.assign >= 8 && i < n; i++) {
        if (f.assign == 8)      r[i] = wrap32((int64_t)l[i] - r[i]);
        else if (f.assign == 9) l[i] = wrap32((int64_t)l[i] + r[i]);
        else {
            int64_t mid = (int64_t)l[i] * 2 + (r[i] & 1), side = r[i];
            l[i] = wrap32((mid + side) >> 1);
            r[i] = wrap32((mid - side) >> 1);
        }
    }
    /* Scale to 24 bits; a damaged frame can decode out of range, so clamp first */
    int32_t scale = 1 << (24 - f.bits), hi = (1 << (f.bits - 1)) - 1;
    for (int i = 0; i < n; i++)
        for (int c = 0; c < t->channels; c++) {
            int32_t v = t->work[(size_t)c * n + i];
            t->cache[i * t->channels + c] = (v > hi ? hi : v < -hi - 1 ? -hi - 1 : v) * scale;
        }
    t->cached_frame = fi;
    t->cached_len = n;
    return 1;
}

static void flac_comments(Track *t, const uint8_t *d, size_t len) {
    if (len < 8) return;
    size_t p = 4 + le32(d);
    if (p + 4 > len) return;
    uint32_t count = le32(d + p);
    p += 4;
    for (uint32_t k = 0; k < count && p + 4 <= len; k++) {
        size_t cl = le32(d + p);
        p += 4;
        if (cl > len - p) break;
        const char *c = (const char *)d + p;
        if (cl > 6 && !strncasecmp(c, "TITLE=", 6))  text_utf8(d + p + 6, cl - 6, t->song, sizeof(t->song));
        if (cl > 7 && !strncasecmp(c, "ARTIST=", 7)) text_utf8(d + p + 7, cl - 7, t->artist, sizeof(t->artist));
        if (cl > 6 && !strncasecmp(c, "TITLE=", 6))  utf8_copy(d + p + 6, cl - 6, t->tags.title, sizeof(t->tags.title));
        if (cl > 7 && !strncasecmp(c, "ARTIST=", 7)) utf8_copy(d + p + 7, cl - 7, t->tags.artist, sizeof(t->tags.artist));
        if (cl > 6 && !strncasecmp(c, "ALBUM=", 6))  utf8_copy(d + p + 6, cl - 6, t->tags.album, sizeof(t->tags.album));
        if (cl > 12 && !strncasecmp(c, "TRACKNUMBER=", 12)) {
            char num[16];
            text_utf8(d + p + 12, cl - 12, num, sizeof(num));
            t->tags.track_no = atoi(num);
        }
        if (cl > 22 && !strncasecmp(c, "REPLAYGAIN_TRACK_GAIN=", 22)) {
            char num[32];
            text_utf8(d + p + 22, cl - 22, num, sizeof(num));
            t->tags.replay_gain = (float)atof(num);
            t->tags.has_replay_gain = 1;
        }
        p += cl;
    }
}

/* A FLAC PICTURE block: type, MIME, description, four sizes, then the image.
 * A front cover wins over any other picture. */
static void flac_picture(Track *t, const uint8_t *d, size_t len) {
    if (len < 32) return;
    uint32_t type = be32(d);
    size_t p = 4, n = be32(d + p);
    if (n > len - p - 4) return;
    p += 4 + n;
    if (p + 4 > len) return;
    n = be32(d + p);
    if (n > len - p - 4) return;
    p += 4 + n;
    if (p + 20 > len) return;
    n = be32(d + p + 16);
    p += 20;
    if (n == 0 || n > len - p || (t->tags.art && (t->tags.art_front || type != 3))) return;
    t->tags.art = d + p;
    t->tags.art_len = n;
    t->tags.art_front = (type == 3);
}

static int flac_open(Track *t) {
    const uint8_t *b = t->buf;
    size_t pos = 0;
    if (t->size > 10 && !memcmp(b, "ID3", 3)) pos = 10 + id3_size(b + 6, 1) + ((b[5] & 0x10) ? 10 : 0);
    if (pos + 8 > t->size || memcmp(b + pos, "fLaC", 4)) return 0;
    pos += 4;
    int have_info = 0, last = 0, max_block = 0;
    while (!last && pos + 4 <= t->size) {
        const uint8_t *m = b + pos;
        size_t len = be24(m + 1);
        last = m[0] >> 7;
        if (len > t->size - pos - 4) return 0;
        if ((m[0] & 0x7F) == 0 && len >= 34) {
            const uint8_t *d = m + 4;
            max_block = (int)be16(d + 2);
            t->sample_rate = (int)(be24(d + 10) >> 4);
            t->file_channels = ((d[12] >> 1) & 7) + 1;
            t->flac_bits = (((d[12] & 1) << 4) | (d[13] >> 4)) + 1;
            have_info = 1;
        } else if ((m[0] & 0x7F) == 4) {
            flac_comments(t, m + 4, len);
        } else if ((m[0] & 0x7F) == 6) {
            flac_picture(t, m + 4, len);
        }
        pos += 4 + len;
    }
    if (!have_info || t->flac_bits < 4 || t->flac_bits > 24 || t->sample_rate < 1000) return 0;

    /* Seek index: scan for frame headers whose number continues the stream, so a
     * sync pattern inside compressed data cannot pass for a frame. After 1 MB with
     * no match (a damaged stream) the next header that checks out is accepted. */
    size_t cap = 1024, last_hit = pos;
    uint64_t expect = 0;
    t->seek = (FlacSeek *)malloc(cap * sizeof(FlacSeek));
    if (!t->seek) return 0;
    while (pos + 6 <= t->size) {
        const uint8_t *p = memchr(b + pos, 0xFF, t->size - pos);
        if (!p) break;
        pos = (size_t)(p - b);
        FlacFrame f;
        if (!flac_header(p, t, &f) || f.channels != t->file_channels) { pos++; continue; }
        uint64_t first = f.variable ? f.number : f.number * (uint64_t)max_block;
        if (first != expect && pos - last_hit < (1u << 20)) { pos++; continue; }
        if ((size_t)t->flac_frames == cap) {
            FlacSeek *grown = (FlacSeek *)realloc(t->seek, (cap *= 2) * sizeof(FlacSeek));
            if (!grown) return 0;
            t->seek = grown;
        }
        t->seek[t->flac_frames].offset = pos;
        t->seek[t->flac_frames++].first = first;
        if (f.block > max_block) max_block = f.block;
        expect = first + (uint64_t)f.block;
        last_hit = pos;
        pos += (size_t)f.hdr_len;
    }
    if (t->flac_frames == 0) return 0;
    t->format = FMT_FLAC;
    t->bits = t->flac_bits;
    t->total_samples = (long)expect;
    t->cached_frame = -1;
    t->work = (int32_t *)malloc(sizeof(int32_t) * 65536 * (size_t)t->file_channels);
    t->cache = (int32_t *)malloc(sizeof(int32_t) * 65536 * 2);
    return t->work && t->cache;
}

static int flac_block(Track *t, long first, int n, int32_t *out) {
    int got = 0, ch = t->channels;
    while (got < n) {
        uint64_t s = (uint64_t)(first + got);
        int lo = 0, hi = t->flac_frames - 1; /* last frame starting at or before s */
        if (t->cached_frame >= 0 && t->seek[t->cached_frame].first <= s) lo = t->cached_frame;
        while (lo < hi) {
            int mid = (lo + hi + 1) / 2;
            if (t->seek[mid].first <= s) lo = mid; else hi = mid - 1;
        }
        if (!flac_decode(t, lo)) break;
        long off = (long)(s - t->seek[lo].first);
        if (off >= t->cached_len) break;
        int take = t->cached_len - (int)off;
        if (take > n - got) take = n - got;
        memcpy(out + (size_t)got * ch, t->cache + (size_t)off * ch, sizeof(int32_t) * (size_t)take * ch);
        got += take;
    }
    memset(out + (size_t)got * ch, 0, sizeof(int32_t) * (size_t)(n - got) * ch);
    return got;
}

/* Block idx of a WAV / AIFF / FLAC track; returns the samples per channel in it */
static int pcm_block(Track *t, int idx, int32_t out[1152 * 2]) {
    long first = (long)idx * 1152;
    long left = t->total_samples - first;
    if (left <= 0) return 0;
    int n = (left > 1152) ? 1152 : (int)left;
    if (t->format == FMT_FLAC) return flac_block(t, first, n, out);
    size_t stride = (size_t)t->sample_bytes * t->file_channels;
    const uint8_t *p = t->buf + t->data_off + (size_t)first * stride;
    for (int i = 0; i < n; i++, p += stride)
        for (int c = 0; c < t->channels; c++) out[i * t->channels + c] = pcm_fetch(t, p + (size_t)c * t->sample_bytes);
    return n;
}

/* Every decoder of this kind lags its encoder by this many samples */
#define MP3_DECODER_DELAY 529

/* A Xing/Info/VBRI frame carries encoder metadata, not audio. When it also holds
 * a LAME tag, *delay and *padding get the samples the encoder added at each end
 * (otherwise they are left alone). */
static int is_info_frame(const uint8_t *frame, const Mp3FrameHeader *hdr, int *delay, int *padding) {
    if (hdr->frame_size < 4 + hdr->side_info_size + 8) return 0;
    /* Encoders disagree on whether the tag sits after the CRC word, so try both */
    for (int crc = 0; crc <= hdr->crc_protected * 2; crc += 2) {
        const uint8_t *p = frame + 4 + crc + hdr->side_info_size;
        if (!memcmp(p, "Xing", 4) || !memcmp(p, "Info", 4)) {
            uint32_t flags = be32(p + 4);
            size_t off = 8 + ((flags & 1) ? 4 : 0) + ((flags & 2) ? 4 : 0) + ((flags & 4) ? 100 : 0) + ((flags & 8) ? 4 : 0);
            const uint8_t *e = p + off, *end = frame + hdr->frame_size;
            if (e + 24 <= end && (!memcmp(e, "LAME", 4) || !memcmp(e, "Lavf", 4) || !memcmp(e, "Lavc", 4) || !memcmp(e, "L3.9", 4))) {
                *delay = (e[21] << 4) | (e[22] >> 4);
                *padding = ((e[22] & 0x0F) << 8) | e[23];
            }
            return 1;
        }
    }
    return !memcmp(frame + 36, "VBRI", 4);
}

/* Index all MPEG-1 Layer III frames */
static int mp3_open(Track *t) {
    const uint8_t *buf = t->buf;
    size_t file_size = t->size;
    if (file_size < 128) return 0;
    size_t offset = parse_id3v2(buf, file_size, t->artist, sizeof(t->artist), t->song, sizeof(t->song), &t->tags);
    size_t *offs = (size_t *)malloc(sizeof(size_t) * (file_size / 96 + 1));
    if (!offs) return 0;
    int count = 0, in_sync = 0, delay = -1, padding = -1;
    double audio_bytes = 0.0;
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
        if (count == 0 && is_info_frame(&buf[offset], &hdr, &delay, &padding)) {
            offset = next_off;
            continue;
        }
        if (count == 0) first = hdr;
        audio_bytes += hdr.frame_size;
        offs[count++] = offset;
        offset = next_off;
    }
    if (count == 0) { free(offs); return 0; }
    t->format = FMT_MP3;
    t->offsets = offs;
    t->total_frames = count;
    t->first_hdr = first;
    t->sample_rate = first.sample_rate;
    t->file_channels = first.channels;
    t->bits = 16;
    /* The average, so a variable bitrate file is not described by its first frame */
    t->kbps = (int)(audio_bytes * 8.0 * first.sample_rate / ((double)count * 1152.0) / 1000.0 + 0.5);
    t->total_samples = (long)count * 1152;
    /* Cut what the encoder added, so tracks join without a gap. Padding shorter
     * than the decoder's delay leaves that much at the end uncut. */
    if (delay >= 0) {
        long start = (long)delay + MP3_DECODER_DELAY;
        long end = (padding > MP3_DECODER_DELAY) ? (long)padding - MP3_DECODER_DELAY : 0;
        if (start + end < t->total_samples) {
            t->skip_start = start;
            t->total_samples -= start + end;
        }
    }
    return 1;
}

static void track_free(Track *t) {
    free(t->buf);
    free(t->offsets);
    free(t->seek);
    free(t->work);
    free(t->cache);
    memset(t, 0, sizeof(*t));
}

/* Load any supported file; out is replaced only on success */
static int load_track(const char *path, Track *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long fsize = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (fsize < 16) { fclose(f); return 0; }
    Track t;
    memset(&t, 0, sizeof(t));
    t.size = (size_t)fsize;
    t.buf = (uint8_t *)malloc(t.size + 16);
    if (!t.buf || fread(t.buf, 1, t.size, f) != t.size) { fclose(f); free(t.buf); return 0; }
    fclose(f);
    memset(t.buf + t.size, 0, 16);
    snprintf(t.path, sizeof(t.path), "%s", path);

    if (!(wav_open(&t) || aiff_open(&t) || flac_open(&t) || mp3_open(&t)) || t.total_samples <= 0) {
        track_free(&t);
        return 0;
    }
    /* More than two channels: keep the front left / right pair */
    t.channels = (t.file_channels > 1) ? 2 : 1;
    if (t.format != FMT_MP3) {
        t.total_frames = (int)((t.total_samples + 1151) / 1152);
        if (t.format == FMT_FLAC) t.kbps = (int)(t.size * 8.0 * t.sample_rate / t.total_samples / 1000.0);
        else                      t.kbps = t.sample_rate * t.file_channels * t.bits / 1000;
        /* The stream description the GUI shows until the first block plays */
        t.first_hdr.valid = 1;
        t.first_hdr.sample_rate = t.sample_rate;
        t.first_hdr.channels = t.channels;
        t.first_hdr.channel_mode = (t.channels == 1) ? 3 : 0;
        t.first_hdr.bitrate = t.kbps * 1000;
        if (t.is_float) snprintf(t.kind, sizeof(t.kind), "%s FLOAT", FMT_NAME[t.format]);
        else            snprintf(t.kind, sizeof(t.kind), "%s %d-BIT", FMT_NAME[t.format], t.bits);
    } else {
        snprintf(t.kind, sizeof(t.kind), "MPEG-1 L3");
    }

    /* Header text: the tags, or the file name without its extension */
    if (t.song[0] && t.artist[0]) snprintf(t.title, sizeof(t.title), "%s - %s", t.artist, t.song);
    else if (t.song[0])           snprintf(t.title, sizeof(t.title), "%s", t.song);
    else {
        const char *name = strrchr(path, '/');
        name = name ? name + 1 : path;
        const char *dot = strrchr(name, '.');
        size_t len = strlen(name);
        if (dot && dot != name && strlen(dot) <= 5) len = (size_t)(dot - name);
        text_utf8((const uint8_t *)name, len, t.title, sizeof(t.title));
    }
    if (t.tags.has_replay_gain) {
        t.replay_gain = t.tags.replay_gain;
        t.has_replay_gain = 1;
    }
    track_free(out);
    *out = t;
    return 1;
}

static int decode_track_frame(Mp3Decoder *dec, const Track *trk, int idx, Mp3FrameHeader *hdr) {
    const uint8_t *frame = &trk->buf[trk->offsets[idx]];
    if (!parse_frame_header(frame, hdr)) return 0;
    return decode_mp3_frame(dec, frame, hdr);
}

/* Jump to a block. MP3s pre-decode the frames before it to prime the bit reservoir. */
static int seek_track(Mp3Decoder *dec, const Track *trk, int target) {
    if (target < 0) target = 0;
    if (target >= trk->total_frames) target = trk->total_frames - 1;
    if (trk->format != FMT_MP3) return target;
    dec->res_len = 0;
    for (int f = (target > 2) ? target - 2 : 0; f < target; f++) {
        Mp3FrameHeader hdr;
        decode_track_frame(dec, trk, f, &hdr);
    }
    return target;
}

/* The part of block idx that belongs to the track: *from is its first sample in
 * the block, and the count is returned. Only the ends of a track are ever cut: the
 * encoder's additions in an MP3, and the unfilled rest of any format's last block. */
static int track_block_span(const Track *t, int idx, int *from) {
    long start = (long)idx * 1152, end = start + 1152;
    long first = t->skip_start, last = t->skip_start + t->total_samples;
    if (start < first) start = first;
    if (end > last) end = last;
    *from = (int)(start - (long)idx * 1152);
    return (end > start) ? (int)(end - start) : 0;
}

/* Block idx of any track as 24-bit samples; returns the samples per channel, which
 * can be 0 at the ends of a track, or -1 past them */
static int track_read_block(Track *t, Mp3Decoder *dec, int idx, int32_t out[1152 * 2]) {
    if (idx < 0 || idx >= t->total_frames) return -1;
    if (t->format != FMT_MP3) return pcm_block(t, idx, out);
    Mp3FrameHeader hdr;
    decode_track_frame(dec, t, idx, &hdr);
    int from, n = track_block_span(t, idx, &from);
    for (int i = 0; i < n; i++)
        for (int c = 0; c < t->channels; c++) out[i * t->channels + c] = dec->pcm_out[(from + i) * t->channels + c] * 256;
    return n;
}

/* Block idx for playback: 16-bit PCM in dec->pcm_out, the spectrum in
 * dec->subband_energy, and a header describing the stream for the GUI. Returns
 * how many samples to play, starting at sample *from of the block. */
static int track_play_block(Track *t, Mp3Decoder *dec, int idx, Mp3FrameHeader *hdr, int *from) {
    if (t->format == FMT_MP3) {
        decode_track_frame(dec, t, idx, hdr);
        return track_block_span(t, idx, from);
    }
    static Analysis vis;
    static int32_t blk[1152 * 2];
    static float mono[1152];
    static uint32_t dither_prng = 0x9E3779B9u;
    int ch = t->channels, n = pcm_block(t, idx, blk);
    for (int i = 0; i < 1152; i++) {
        for (int c = 0; c < ch; c++) {
            int32_t s = 0;
            if (i < n) {
                int32_t raw = blk[i * ch + c];
                if (t->bits > 16 || t->is_float) {
                    /* TPDF dither: two uniform random numbers (-128..+127), triangular sum */
                    dither_prng = dither_prng * 1664525u + 1013904223u;
                    int32_t r1 = (int32_t)(dither_prng & 0xFF) - 128;
                    dither_prng = dither_prng * 1664525u + 1013904223u;
                    int32_t r2 = (int32_t)(dither_prng & 0xFF) - 128;
                    s = (raw + (r1 + r2)) >> 8;
                } else {
                    s = (raw + 128) >> 8;
                }
            }
            dec->pcm_out[i * ch + c] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
        }
        mono[i] = (i < n) ? (float)blk[i * ch] / 8388608.0f : 0.0f;
    }
    for (int gr = 0; gr < 2; gr++) {
        float xr[576];
        analysis_granule(&vis, &mono[gr * 576], 1, xr);
        subband_meter(dec, xr);
    }
    memset(hdr, 0, sizeof(*hdr));
    hdr->valid = 1;
    hdr->sample_rate = t->sample_rate;
    hdr->channels = ch;
    hdr->channel_mode = (ch == 1) ? 3 : 0;
    hdr->bitrate = t->kbps * 1000;
    return track_block_span(t, idx, from);
}

/* ============================================================================
 * ENCODERS: WAV, AIFF, FLAC (LOSSLESS) & MPEG-1 LAYER III (LOSSY)
 * ============================================================================ */

/* MSB-first bit writer into a growing buffer */
typedef struct {
    uint8_t *buf;
    size_t len, cap;
    uint64_t acc;
    int nacc;
} BitWriter;

static void bw_put(BitWriter *w, uint32_t v, int n) {
    if (n == 0) return;
    w->acc = (w->acc << n) | (v & (uint32_t)((1ull << n) - 1));
    w->nacc += n;
    while (w->nacc >= 8) {
        if (w->len == w->cap) {
            size_t cap = w->cap ? w->cap * 2 : 4096;
            uint8_t *grown = (uint8_t *)realloc(w->buf, cap);
            if (!grown) { w->nacc = 0; return; }
            w->buf = grown;
            w->cap = cap;
        }
        w->nacc -= 8;
        w->buf[w->len++] = (uint8_t)(w->acc >> w->nacc);
    }
}

static void bw_align(BitWriter *w) {
    if (w->nacc) bw_put(w, 0, 8 - w->nacc);
}

static void put_le16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put_le32(uint8_t *p, uint32_t v) { put_le16(p, v); put_le16(p + 2, v >> 16); }
static void put_be16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put_be32(uint8_t *p, uint32_t v) { put_be16(p, v >> 16); put_be16(p + 2, v); }

/* ---- MD5 (RFC 1321), the checksum FLAC keeps of the decoded audio ---- */
typedef struct { uint32_t h[4]; uint64_t len; uint8_t buf[64]; } Md5;

static void md5_block(uint32_t h[4], const uint8_t *p) {
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391
    };
    static const uint8_t ROT[4][4] = { { 7, 12, 17, 22 }, { 5, 9, 14, 20 }, { 4, 11, 16, 23 }, { 6, 10, 15, 21 } };
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    for (int i = 0; i < 64; i++) {
        uint32_t f;
        int g;
        if (i < 16)      { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) & 15; }
        else if (i < 48) { f = b ^ c ^ d;          g = (3 * i + 5) & 15; }
        else             { f = c ^ (b | ~d);       g = (7 * i) & 15; }
        uint32_t x = a + f + K[i] + le32(p + 4 * g);
        int r = ROT[i / 16][i & 3];
        a = d;
        d = c;
        c = b;
        b += (x << r) | (x >> (32 - r));
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
}

static void md5_init(Md5 *m) {
    m->h[0] = 0x67452301; m->h[1] = 0xefcdab89; m->h[2] = 0x98badcfe; m->h[3] = 0x10325476;
    m->len = 0;
}

static void md5_update(Md5 *m, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        m->buf[m->len++ & 63] = p[i];
        if ((m->len & 63) == 0) md5_block(m->h, m->buf);
    }
}

static void md5_final(Md5 *m, uint8_t out[16]) {
    uint64_t bits = m->len * 8;
    uint8_t pad = 0x80, zero = 0, len[8];
    md5_update(m, &pad, 1);
    while ((m->len & 63) != 56) md5_update(m, &zero, 1);
    for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (8 * i));
    md5_update(m, len, 8);
    for (int i = 0; i < 4; i++) put_le32(out + 4 * i, m->h[i]);
}

/* ---- FLAC: linear prediction (Levinson-Durbin on the block's autocorrelation)
 *      or fixed polynomial predictors, whichever is smaller, with partitioned Rice
 *      residuals and the cheapest of the four stereo decorrelation modes ---- */
#define FLAC_BLOCK 4096
#define LPC_MAX 12

typedef struct {
    int type, order, method, porder, precision, shift; /* type: 0 constant, 1 verbatim, 8 fixed, 32 LPC */
    int32_t qlp[LPC_MAX];
    uint8_t k[256];
} FlacPlan;

typedef struct {
    int channels, bits, sample_rate;
    int32_t in[2][FLAC_BLOCK], mid[FLAC_BLOCK], side[FLAC_BLOCK], res[5][FLAC_BLOCK], lres[FLAC_BLOCK];
    double win[FLAC_BLOCK];
    int fill, min_frame, max_frame;
    uint32_t frame_no;
    long total;
    BitWriter bw;
    Md5 md5;
} FlacEnc;

static uint32_t zigzag(int32_t r) { return ((uint32_t)r << 1) ^ (uint32_t)(r >> 31); }

/* Best Rice partitioning of res[order..n); returns its size in bits */
static long rice_plan(const int32_t *res, int n, int order, FlacPlan *p) {
    uint64_t sums[256];
    int max_po = 0;
    while (max_po < 8 && !(n & ((2 << max_po) - 1)) && (n >> (max_po + 1)) > order) max_po++;
    int parts = 1 << max_po, psize = n >> max_po;
    for (int pp = 0; pp < parts; pp++) {
        uint64_t s = 0;
        for (int i = pp ? pp * psize : order; i < (pp + 1) * psize; i++) s += zigzag(res[i]);
        sums[pp] = s;
    }
    long best = -1;
    for (int po = max_po; po >= 0; po--) {
        int np = 1 << po, ps = n >> po, wide = 0;
        uint8_t ks[256];
        long bits = 6;
        for (int pp = 0; pp < np; pp++) {
            long cnt = ps - (pp ? 0 : order);
            int k = 0;
            while (k < 30 && ((uint64_t)cnt << (k + 1)) < sums[pp]) k++;
            ks[pp] = (uint8_t)k;
            if (k > 14) wide = 1;
            bits += cnt * (k + 1) + (long)(sums[pp] >> k);
        }
        bits += np * (wide ? 5 : 4);
        if (best < 0 || bits < best) {
            best = bits;
            p->porder = po;
            p->method = wide;
            memcpy(p->k, ks, (size_t)np);
        }
        for (int pp = 0; pp < np / 2; pp++) sums[pp] = sums[2 * pp] + sums[2 * pp + 1];
    }
    return best;
}

/* k-th order fixed predictor residual = k-th difference of the signal */
static void fixed_residuals(FlacEnc *e, const int32_t *x, int n, int max_order) {
    memcpy(e->res[0], x, sizeof(int32_t) * (size_t)n);
    for (int o = 1; o <= max_order; o++)
        for (int i = o; i < n; i++) e->res[o][i] = e->res[o - 1][i] - e->res[o - 1][i - 1];
}

/* Residual of the quantized predictor; 0 if it does not fit comfortably in 32 bits */
static int lpc_residual(const int32_t *x, int n, const FlacPlan *p, int32_t *res) {
    for (int i = p->order; i < n; i++) {
        int64_t sum = 0;
        for (int j = 0; j < p->order; j++) sum += (int64_t)p->qlp[j] * x[i - 1 - j];
        int64_t r = x[i] - (sum >> p->shift);
        if (r > (1 << 29) || r < -(1 << 29)) return 0;
        res[i] = (int32_t)r;
    }
    return 1;
}

/* Linear predictor for x: Welch-windowed autocorrelation, Levinson-Durbin for
 * every order up to LPC_MAX, the order whose prediction error promises the
 * fewest bits, coefficients quantized with error feedback. Returns 0 if none. */
static int lpc_design(FlacEnc *e, const int32_t *x, int n, int bps, FlacPlan *p) {
    int max_order = (n > LPC_MAX * 2) ? LPC_MAX : n / 2 - 1;
    if (max_order < 1) return 0;
    double ac[LPC_MAX + 1], lpc[LPC_MAX], coef[LPC_MAX][LPC_MAX], err[LPC_MAX];
    for (int i = 0; i < n; i++) {
        double t = (i - (n - 1) / 2.0) / ((n + 1) / 2.0);
        e->win[i] = x[i] * (1.0 - t * t);
    }
    for (int lag = 0; lag <= max_order; lag++) {
        double s = 0.0;
        for (int i = lag; i < n; i++) s += e->win[i] * e->win[i - lag];
        ac[lag] = s;
    }
    if (ac[0] <= 0.0) return 0;
    double error = ac[0];
    for (int i = 0; i < max_order; i++) {
        double r = -ac[i + 1];
        for (int j = 0; j < i; j++) r -= lpc[j] * ac[i - j];
        r /= error;
        lpc[i] = r;
        int j = 0;
        for (; j < (i >> 1); j++) {
            double tmp = lpc[j];
            lpc[j] += r * lpc[i - 1 - j];
            lpc[i - 1 - j] += r * tmp;
        }
        if (i & 1) lpc[j] += lpc[j] * r;
        error *= 1.0 - r * r;
        if (error < 1e-12) error = 1e-12;
        for (j = 0; j <= i; j++) coef[i][j] = -lpc[j];
        err[i] = error;
    }
    /* Expected residual bits per sample from each order's prediction error */
    int precision = (bps > 16) ? 14 : 12, order = 1;
    double best = -1.0;
    for (int o = 1; o <= max_order; o++) {
        double bits = 0.5 * log2(err[o - 1] * 0.5 / n);
        double total = (bits > 0.0 ? bits : 0.0) * (n - o) + (double)o * (precision + bps);
        if (best < 0.0 || total < best) { best = total; order = o; }
    }
    double cmax = 0.0;
    for (int j = 0; j < order; j++) if (fabs(coef[order - 1][j]) > cmax) cmax = fabs(coef[order - 1][j]);
    if (cmax <= 0.0) return 0;
    int log2cmax;
    frexp(cmax, &log2cmax);
    int shift = precision - 1 - log2cmax; /* cmax < 2^log2cmax; the largest lands in 2^(precision - 2) .. qmax */
    if (shift > 15) shift = 15;
    if (shift < 0) return 0;
    int32_t qmax = (1 << (precision - 1)) - 1;
    double carry = 0.0;
    for (int j = 0; j < order; j++) {
        carry += coef[order - 1][j] * (1 << shift);
        long q = lround(carry);
        if (q > qmax) q = qmax;
        if (q < -qmax - 1) q = -qmax - 1;
        carry -= (double)q;
        p->qlp[j] = (int32_t)q;
    }
    p->order = order;
    p->precision = precision;
    p->shift = shift;
    return 1;
}

static long flac_plan(FlacEnc *e, const int32_t *x, int n, int bps, FlacPlan *p) {
    int same = 1;
    for (int i = 1; i < n && same; i++) same = (x[i] == x[0]);
    if (same) { p->type = 0; return 8 + bps; }
    long best = 8 + (long)n * bps;
    p->type = 1;
    int max_order = (n > 4) ? 4 : n - 1;
    fixed_residuals(e, x, n, max_order);
    for (int o = 0; o <= max_order; o++) {
        FlacPlan q;
        long bits = 8 + (long)o * bps + rice_plan(e->res[o], n, o, &q);
        if (bits < best) {
            best = bits;
            *p = q;
            p->type = 8;
            p->order = o;
        }
    }
    FlacPlan q;
    if (lpc_design(e, x, n, bps, &q) && lpc_residual(x, n, &q, e->lres)) {
        long bits = 8 + (long)q.order * (bps + q.precision) + 9 + rice_plan(e->lres, n, q.order, &q);
        if (bits < best) {
            best = bits;
            *p = q;
            p->type = 32;
        }
    }
    return best;
}

static void flac_write_sub(FlacEnc *e, const int32_t *x, int n, int bps, const FlacPlan *p) {
    BitWriter *w = &e->bw;
    int type = (p->type == 8) ? 8 + p->order : (p->type == 32) ? 31 + p->order : p->type;
    bw_put(w, (uint32_t)type << 1, 8); /* pad bit, type, no wasted bits */
    if (p->type == 0) { bw_put(w, (uint32_t)x[0], bps); return; }
    if (p->type == 1) {
        for (int i = 0; i < n; i++) bw_put(w, (uint32_t)x[i], bps);
        return;
    }
    for (int i = 0; i < p->order; i++) bw_put(w, (uint32_t)x[i], bps);
    const int32_t *r;
    if (p->type == 32) {
        bw_put(w, (uint32_t)p->precision - 1, 4);
        bw_put(w, (uint32_t)p->shift, 5);
        for (int j = 0; j < p->order; j++) bw_put(w, (uint32_t)p->qlp[j], p->precision);
        lpc_residual(x, n, p, e->lres);
        r = e->lres;
    } else {
        fixed_residuals(e, x, n, p->order);
        r = e->res[p->order];
    }
    bw_put(w, (uint32_t)p->method, 2);
    bw_put(w, (uint32_t)p->porder, 4);
    int np = 1 << p->porder, ps = n >> p->porder, i = p->order;
    for (int pp = 0; pp < np; pp++) {
        int k = p->k[pp];
        bw_put(w, (uint32_t)k, p->method ? 5 : 4);
        for (; i < (pp + 1) * ps; i++) {
            uint32_t u = zigzag(r[i]), q = u >> k;
            for (; q >= 32; q -= 32) bw_put(w, 0, 32);
            bw_put(w, 1, (int)q + 1);
            bw_put(w, u, k);
        }
    }
}

static int flac_rate_code(int rate) {
    static const int RATE[12] = { 0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000 };
    for (int i = 1; i < 12; i++) if (RATE[i] == rate) return i;
    return 0; /* "see STREAMINFO" */
}

static void flac_frame(FlacEnc *e, FILE *f) {
    int n = e->fill;
    if (n == 0) return;
    BitWriter *w = &e->bw;
    w->len = 0;
    w->nacc = 0;
    int assign = 0;
    const int32_t *chan[2] = { e->in[0], e->in[1] };
    int bps[2] = { e->bits, e->bits };
    FlacPlan plan[2];
    if (e->channels == 1) {
        flac_plan(e, e->in[0], n, e->bits, &plan[0]);
    } else {
        for (int i = 0; i < n; i++) {
            e->side[i] = e->in[0][i] - e->in[1][i];
            e->mid[i] = (e->in[0][i] + e->in[1][i]) >> 1;
        }
        FlacPlan pl, pr, ps, pm;
        long cl = flac_plan(e, e->in[0], n, e->bits, &pl), cr = flac_plan(e, e->in[1], n, e->bits, &pr);
        long cs = flac_plan(e, e->side, n, e->bits + 1, &ps), cm = flac_plan(e, e->mid, n, e->bits, &pm);
        long cost[4] = { cl + cr, cl + cs, cs + cr, cm + cs };
        int best = 0;
        for (int k = 1; k < 4; k++) if (cost[k] < cost[best]) best = k;
        static const int ASSIGN[4] = { 1, 8, 9, 10 };
        assign = ASSIGN[best];
        if (best == 0) { plan[0] = pl; plan[1] = pr; }
        if (best == 1) { plan[0] = pl; plan[1] = ps; chan[1] = e->side; bps[1]++; }
        if (best == 2) { plan[0] = ps; plan[1] = pr; chan[0] = e->side; bps[0]++; }
        if (best == 3) { plan[0] = pm; plan[1] = ps; chan[0] = e->mid; chan[1] = e->side; bps[1]++; }
    }
    int bs_code = (n == FLAC_BLOCK) ? 12 : 7;
    bw_put(w, 0xFFF8, 16);
    bw_put(w, (uint32_t)(bs_code << 4 | flac_rate_code(e->sample_rate)), 8);
    bw_put(w, (uint32_t)(assign << 4 | (e->bits == 24 ? 6 : 4) << 1), 8);
    uint32_t num = e->frame_no++;
    if (num < 0x80) bw_put(w, num, 8);
    else {
        int bytes = (num < 0x800) ? 2 : (num < 0x10000) ? 3 : (num < 0x200000) ? 4 : (num < 0x4000000) ? 5 : 6;
        bw_put(w, ((0xFF00u >> bytes) & 0xFF) | (num >> (6 * (bytes - 1))), 8);
        for (int k = bytes - 2; k >= 0; k--) bw_put(w, 0x80 | ((num >> (6 * k)) & 0x3F), 8);
    }
    if (bs_code == 7) bw_put(w, (uint32_t)(n - 1), 16);
    uint8_t crc8 = 0;
    for (size_t k = 0; k < w->len; k++) crc8 = g_crc8[crc8 ^ w->buf[k]];
    bw_put(w, crc8, 8);
    for (int c = 0; c < e->channels; c++) flac_write_sub(e, chan[c], n, bps[c], &plan[c]);
    bw_align(w);
    uint16_t crc16 = 0;
    for (size_t k = 0; k < w->len; k++) crc16 = (uint16_t)((crc16 << 8) ^ g_crc16[(crc16 >> 8) ^ w->buf[k]]);
    bw_put(w, crc16, 16);
    fwrite(w->buf, 1, w->len, f);
    int size = (int)w->len;
    if (e->min_frame == 0 || size < e->min_frame) e->min_frame = size;
    if (size > e->max_frame) e->max_frame = size;
    e->total += n;
    e->fill = 0;
}

static void flac_streaminfo(const FlacEnc *e, uint8_t d[34]) {
    BitWriter w = { 0 };
    bw_put(&w, FLAC_BLOCK, 16);
    bw_put(&w, FLAC_BLOCK, 16);
    bw_put(&w, (uint32_t)e->min_frame, 24);
    bw_put(&w, (uint32_t)e->max_frame, 24);
    bw_put(&w, (uint32_t)e->sample_rate, 20);
    bw_put(&w, (uint32_t)e->channels - 1, 3);
    bw_put(&w, (uint32_t)e->bits - 1, 5);
    bw_put(&w, (uint32_t)((uint64_t)e->total >> 32), 4);
    bw_put(&w, (uint32_t)e->total, 32);
    memcpy(d, w.buf, 18);
    free(w.buf);
    memset(d + 18, 0, 16); /* MD5, filled in when the stream is complete */
}

/* ---- MP3: the decoder's stages run backwards ----
 * PCM goes through the analysis filterbank and MDCT, the 576 lines of every
 * granule are quantized with one global gain per frame (no psychoacoustic model
 * and no scalefactors, so the noise is spread evenly), and the result is Huffman
 * coded with the ISO tables the decoder reads. Long blocks only, a lowpass that
 * follows the bitrate, mid/side stereo when the channels are alike, and a bit
 * reservoir that lets busy frames borrow the bytes quiet frames leave over. */

typedef struct {
    uint8_t head[4], side[32];
    int side_len, slot;          /* slot: main data bytes this frame carries */
} Mp3OutFrame;

typedef struct {
    int channels, sample_rate, kbps, sr_index, br_index, res_max;
    Analysis ana[2];
    float lowpass[576];
    float in[2][1152];
    int in_len, frac;
    float target;                /* steady-quality gain the rate control steers */
    int ix[4][576];
    GranuleInfo gi[4];
    BitWriter bw;
    Mp3OutFrame *frames;
    int n_frames, cap_frames;
    uint8_t *md;                 /* main data stream, cut into the frames' slots on output */
    size_t md_cap;
    long slots_end, data_end;
} Mp3Enc;

/* Region split by the number of scalefactor bands the big values span */
static const uint8_t SUBDIVIDE[23][2] = {
    { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 1 }, { 1, 1 }, { 1, 1 }, { 1, 2 }, { 2, 2 }, { 2, 3 }, { 2, 3 },
    { 3, 4 }, { 3, 4 }, { 3, 4 }, { 4, 5 }, { 4, 5 }, { 4, 6 }, { 5, 6 }, { 5, 6 }, { 5, 7 }, { 6, 7 }, { 6, 7 }
};

static int huff_src(int t) { return (t >= 24) ? 24 : (t >= 16) ? 16 : t; }

/* Bits to code the pairs in [start, end) with big-values table t */
static int pair_bits(const int *ix, int start, int end, int t) {
    const HuffSource *h = &HUFF_SRC[huff_src(t)];
    int lb = HUFF_LINBITS[t], bits = 0;
    for (int i = start; i < end; i += 2) {
        int x = abs(ix[i]), y = abs(ix[i + 1]);
        if (lb) {
            bits += (x >= 15 ? lb : 0) + (y >= 15 ? lb : 0);
            if (x > 15) x = 15;
            if (y > 15) y = 15;
        }
        bits += h->len[x * h->dim + y] + (x != 0) + (y != 0);
    }
    return bits;
}

/* Cheapest table for a region; -1 when a value is too big for any table */
static int choose_table(const int *ix, int start, int end, int *bits) {
    static const int GROUP[6][3] = { { 1, 0, 0 }, { 2, 3, 0 }, { 5, 6, 0 }, { 7, 8, 9 }, { 10, 11, 12 }, { 13, 15, 0 } };
    static const int LIMIT[6] = { 1, 2, 3, 5, 7, 15 };
    int max = 0, cand[3] = { 0, 0, 0 };
    for (int i = start; i < end; i++) if (abs(ix[i]) > max) max = abs(ix[i]);
    *bits = 0;
    if (max == 0) return 0;
    if (max <= 15) {
        int g = 0;
        while (max > LIMIT[g]) g++;
        memcpy(cand, GROUP[g], sizeof(cand));
    } else {
        /* linbits tables: the smallest escape width in each family that fits */
        for (int t = 16; t < 24 && !cand[0]; t++) if (max - 15 < (1 << HUFF_LINBITS[t])) cand[0] = t;
        for (int t = 24; t < 32 && !cand[1]; t++) if (max - 15 < (1 << HUFF_LINBITS[t])) cand[1] = t;
        if (!cand[0] && !cand[1]) return -1;
    }
    int best = -1;
    for (int c = 0; c < 3; c++) {
        if (!cand[c]) continue;
        int b = pair_bits(ix, start, end, cand[c]);
        if (best < 0 || b < *bits) { best = cand[c]; *bits = b; }
    }
    return best;
}

/* Where the all-zero tail of a granule starts */
static int rzero_start(const int ix[576]) {
    int i = 576;
    while (i > 1 && !ix[i - 1] && !ix[i - 2]) i -= 2;
    return i;
}

/* Fill the side info for a quantized long-block granule; returns part2_3 bits or -1 */
static int granule_bits(const int ix[576], int sr_index, GranuleInfo *g) {
    const int *sfb = SFB_LONG[sr_index];
    int i = rzero_start(ix), a_bits = 0, b_bits = 0;
    while (i > 3 && abs(ix[i - 1]) <= 1 && abs(ix[i - 2]) <= 1 && abs(ix[i - 3]) <= 1 && abs(ix[i - 4]) <= 1) {
        int v = abs(ix[i - 4]) << 3 | abs(ix[i - 3]) << 2 | abs(ix[i - 2]) << 1 | abs(ix[i - 1]);
        int signs = abs(ix[i - 4]) + abs(ix[i - 3]) + abs(ix[i - 2]) + abs(ix[i - 1]);
        a_bits += HUFF32_LEN[v] + signs;
        b_bits += HUFF33_LEN[v] + signs;
        i -= 4;
    }
    memset(g, 0, sizeof(*g));
    g->count1table_select = (b_bits < a_bits);
    int bits = g->count1table_select ? b_bits : a_bits;
    g->big_values = i / 2;
    int bands = 0;
    while (bands < 22 && sfb[bands] < i) bands++;
    g->region0_count = SUBDIVIDE[bands][0];
    g->region1_count = SUBDIVIDE[bands][1];
    int r1 = sfb[g->region0_count + 1], r2 = sfb[g->region0_count + g->region1_count + 2];
    int bounds[4] = { 0, r1 < i ? r1 : i, r2 < i ? r2 : i, i };
    for (int r = 0; r < 3; r++) {
        int rb;
        g->table_select[r] = choose_table(ix, bounds[r], bounds[r + 1], &rb);
        if (g->table_select[r] < 0) return -1;
        bits += rb;
    }
    g->part2_3_length = bits;
    return bits;
}

static void granule_write(BitWriter *w, const int ix[576], int sr_index, const GranuleInfo *g) {
    const int *sfb = SFB_LONG[sr_index];
    int bv = g->big_values * 2, r1 = sfb[g->region0_count + 1], r2 = sfb[g->region0_count + g->region1_count + 2];
    for (int i = 0; i < bv; i += 2) {
        int t = g->table_select[(i < r1) ? 0 : (i < r2) ? 1 : 2];
        if (t == 0) continue;
        const HuffSource *h = &HUFF_SRC[huff_src(t)];
        int lb = HUFF_LINBITS[t], x = abs(ix[i]), y = abs(ix[i + 1]);
        int cx = (lb && x > 15) ? 15 : x, cy = (lb && y > 15) ? 15 : y, e = cx * h->dim + cy;
        bw_put(w, h->code[e], h->len[e]);
        if (lb && x >= 15) bw_put(w, (uint32_t)(x - 15), lb);
        if (x) bw_put(w, ix[i] < 0, 1);
        if (lb && y >= 15) bw_put(w, (uint32_t)(y - 15), lb);
        if (y) bw_put(w, ix[i + 1] < 0, 1);
    }
    const uint16_t *code = g->count1table_select ? HUFF33_CODE : HUFF32_CODE;
    const uint8_t *len = g->count1table_select ? HUFF33_LEN : HUFF32_LEN;
    for (int i = bv, end = rzero_start(ix); i < end; i += 4) {
        int v = abs(ix[i]) << 3 | abs(ix[i + 1]) << 2 | abs(ix[i + 2]) << 1 | abs(ix[i + 3]);
        bw_put(w, code[v], len[v]);
        for (int j = 0; j < 4; j++) if (ix[i + j]) bw_put(w, ix[i + j] < 0, 1);
    }
}

/* ix = nint((|xr| / step)^(3/4) - 0.0946), step = 2^((gain - 210) / 4); returns max |ix| */
static int quantize(const float *xr34, const float *xr, int gain, int ix[576]) {
    float istep = powf(2.0f, -0.1875f * (float)(gain - 210)), max = 0.0f;
    for (int i = 0; i < 576; i++) {
        float v = xr34[i] * istep;
        if (v > 8206.5f) return 100000;
        if (v > max) max = v;
        int q = (int)(v + 0.4054f);
        ix[i] = (xr[i] < 0.0f) ? -q : q;
    }
    return (int)(max + 0.4054f);
}

/* Bits for all granules of a frame at one gain; INT32_MAX when it cannot be coded */
static int frame_bits(Mp3Enc *e, float xr34[4][576], float xr[4][576], int slots, int gain) {
    int total = 0;
    for (int s = 0; s < slots; s++) {
        if (quantize(xr34[s], xr[s], gain, e->ix[s]) > 8206) return INT32_MAX;
        int b = granule_bits(e->ix[s], e->sr_index, &e->gi[s]);
        if (b < 0 || b > 4095) return INT32_MAX; /* part2_3_length is 12 bits */
        total += b;
    }
    return total;
}

static void mp3enc_frame(Mp3Enc *e) {
    int nch = e->channels, slots = 2 * nch;
    static float xr[4][576], xr34[4][576]; /* slot = granule * channels + channel */
    for (int gr = 0; gr < 2; gr++) {
        for (int ch = 0; ch < nch; ch++) {
            float *x = xr[gr * nch + ch];
            analysis_granule(&e->ana[ch], &e->in[ch][gr * 576], 1, x);
            for (int i = 0; i < 576; i++) x[i] *= e->lowpass[i];
            /* The decoder's alias-reduction butterflies, inverted */
            for (int sb = 1; sb < 32; sb++)
                for (int i = 0; i < 8; i++) {
                    float lo = x[18 * sb - 1 - i], hi = x[18 * sb + i];
                    x[18 * sb - 1 - i] = lo * g_alias_cs[i] + hi * g_alias_ca[i];
                    x[18 * sb + i]     = hi * g_alias_cs[i] - lo * g_alias_ca[i];
                }
        }
    }
    int ms = 0;
    if (nch == 2) {
        double em = 0.0, es = 0.0;
        for (int gr = 0; gr < 2; gr++)
            for (int i = 0; i < 576; i++) {
                double l = xr[gr * 2][i], r = xr[gr * 2 + 1][i];
                em += (l + r) * (l + r);
                es += (l - r) * (l - r);
            }
        ms = es < 0.5 * em;
        for (int gr = 0; ms && gr < 2; gr++)
            for (int i = 0; i < 576; i++) {
                float l = xr[gr * 2][i], r = xr[gr * 2 + 1][i];
                xr[gr * 2][i] = (l + r) * 0.70710678f;
                xr[gr * 2 + 1][i] = (l - r) * 0.70710678f;
            }
    }
    for (int s = 0; s < slots; s++)
        for (int i = 0; i < 576; i++) {
            float a = fabsf(xr[s][i]);
            xr34[s][i] = sqrtf(a * sqrtf(a));
        }

    /* Frame size with the padding byte spreading 44.1 kHz's fractional bytes */
    long num = 144L * e->kbps * 1000;
    int pad = 0;
    e->frac += (int)(num % e->sample_rate);
    if (e->frac >= e->sample_rate) { e->frac -= e->sample_rate; pad = 1; }
    int frame_size = (int)(num / e->sample_rate) + pad, side_len = (nch == 1) ? 17 : 32;
    int slot = frame_size - 4 - side_len;
    /* The data may start up to res_max bytes back, in earlier frames' unused slot space */
    long start = e->slots_end - e->res_max;
    if (start < e->data_end) start = e->data_end;
    long avail = (e->slots_end + slot - start) * 8;

    /* Finest gain that fits, then no finer than the running target so easy frames
     * bank bytes for hard ones; the target drifts to keep the reservoir half full */
    int lo = 0, hi = 255;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (frame_bits(e, xr34, xr, slots, mid) <= avail) hi = mid; else lo = mid + 1;
    }
    int gain = lo;
    if (e->res_max > 0) {
        if (e->target < 0.0f) e->target = (float)gain;
        int t = (int)lroundf(e->target);
        if (t > gain && frame_bits(e, xr34, xr, slots, t) <= avail) gain = t;
    }
    frame_bits(e, xr34, xr, slots, gain);

    BitWriter *w = &e->bw;
    w->len = 0;
    w->nacc = 0;
    for (int s = 0; s < slots; s++) {
        e->gi[s].global_gain = gain;
        granule_write(w, e->ix[s], e->sr_index, &e->gi[s]);
    }
    bw_align(w);
    size_t need = (size_t)(e->slots_end + slot) + 16;
    if (need > e->md_cap) {
        size_t cap = e->md_cap ? e->md_cap : 65536;
        while (cap < need) cap *= 2;
        uint8_t *grown = (uint8_t *)realloc(e->md, cap);
        if (!grown) return;
        memset(grown + e->md_cap, 0, cap - e->md_cap);
        e->md = grown;
        e->md_cap = cap;
    }
    memcpy(e->md + start, w->buf, w->len);
    e->data_end = start + (long)w->len;

    if (e->n_frames == e->cap_frames) {
        int cap = e->cap_frames ? e->cap_frames * 2 : 1024;
        Mp3OutFrame *grown = (Mp3OutFrame *)realloc(e->frames, sizeof(Mp3OutFrame) * (size_t)cap);
        if (!grown) return;
        e->frames = grown;
        e->cap_frames = cap;
    }
    Mp3OutFrame *f = &e->frames[e->n_frames++];
    f->head[0] = 0xFF;
    f->head[1] = 0xFB; /* MPEG-1 Layer III, no CRC */
    f->head[2] = (uint8_t)(e->br_index << 4 | e->sr_index << 2 | pad << 1);
    f->head[3] = (uint8_t)((nch == 1 ? 3 : 1) << 6 | (ms ? 2 : 0) << 4);
    f->side_len = side_len;
    f->slot = slot;
    BitWriter sw = { 0 };
    bw_put(&sw, (uint32_t)(e->slots_end - start), 9);
    bw_put(&sw, 0, (nch == 1) ? 5 : 3);
    bw_put(&sw, 0, 4 * nch); /* scfsi */
    for (int s = 0; s < slots; s++) {
        const GranuleInfo *g = &e->gi[s];
        bw_put(&sw, (uint32_t)g->part2_3_length, 12);
        bw_put(&sw, (uint32_t)g->big_values, 9);
        bw_put(&sw, (uint32_t)g->global_gain, 8);
        bw_put(&sw, 0, 4 + 1); /* scalefac_compress, window_switching */
        for (int r = 0; r < 3; r++) bw_put(&sw, (uint32_t)g->table_select[r], 5);
        bw_put(&sw, (uint32_t)g->region0_count, 4);
        bw_put(&sw, (uint32_t)g->region1_count, 3);
        bw_put(&sw, 0, 2); /* preflag, scalefac_scale */
        bw_put(&sw, (uint32_t)g->count1table_select, 1);
    }
    memcpy(f->side, sw.buf, (size_t)side_len);
    free(sw.buf);
    e->slots_end += slot;

    if (e->res_max > 0) {
        float fill = (float)(e->slots_end - e->data_end) / (float)e->res_max;
        e->target += (fill > 0.8f) ? -0.25f : (fill < 0.4f) ? 0.25f : 0.0f;
    }
}

static int mp3enc_init(Mp3Enc *e, int channels, int sample_rate, int kbps) {
    memset(e, 0, sizeof(*e));
    e->sr_index = (sample_rate == 44100) ? 0 : (sample_rate == 48000) ? 1 : (sample_rate == 32000) ? 2 : -1;
    for (int b = 1; b < 15; b++) if (BITRATE_TAB[b] == kbps) e->br_index = b;
    if (e->sr_index < 0 || !e->br_index) return 0;
    e->channels = channels;
    e->sample_rate = sample_rate;
    e->kbps = kbps;
    e->target = -1.0f;
    /* ISO caps the decoder's input buffer at 7680 bits, frame included */
    e->res_max = (7680 - 144 * kbps * 1000 / sample_rate * 8) / 8;
    if (e->res_max > 511) e->res_max = 511;
    if (e->res_max < 0) e->res_max = 0;
    /* Lowpass by bitrate per stereo pair: the top octave costs more bits than it is worth */
    static const int KBPS[12] = { 32, 48, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 };
    static const int CUT[12] = { 5500, 8000, 11000, 13000, 15000, 15500, 16000, 17500, 18500, 19500, 20000, 20500 };
    int pair_kbps = (channels == 1) ? kbps * 2 : kbps, k = 0;
    while (k < 11 && KBPS[k] < pair_kbps) k++;
    float line = CUT[k] * 1152.0f / sample_rate;
    for (int i = 0; i < 576; i++) {
        float d = (float)i - (line - 8.0f);
        e->lowpass[i] = (d <= 0.0f) ? 1.0f : (d >= 8.0f) ? 0.0f : 0.5f + 0.5f * cosf((float)M_PI * d / 8.0f);
    }
    return 1;
}

static void mp3enc_push(Mp3Enc *e, const float *pcm, int n) {
    for (int i = 0; i < n; i++) {
        for (int c = 0; c < e->channels; c++) e->in[c][e->in_len] = pcm[i * e->channels + c];
        if (++e->in_len == 1152) {
            mp3enc_frame(e);
            e->in_len = 0;
        }
    }
}

/* ID3v2.3 tag with title and artist */
static void write_id3(FILE *f, const char *artist, const char *song) {
    uint8_t tag[320];
    size_t n = 10;
    const char *ids[2] = { "TIT2", "TPE1" }, *texts[2] = { song, artist };
    for (int k = 0; k < 2; k++) {
        size_t len = strlen(texts[k]);
        if (!len) continue;
        memcpy(tag + n, ids[k], 4);
        put_be32(tag + n + 4, (uint32_t)len + 1);
        tag[n + 8] = tag[n + 9] = 0;
        tag[n + 10] = 0; /* ISO-8859-1 */
        memcpy(tag + n + 11, texts[k], len);
        n += 11 + len;
    }
    if (n == 10) return;
    size_t body = n - 10;
    memcpy(tag, "ID3\x03\x00\x00", 6);
    for (int k = 0; k < 4; k++) tag[6 + k] = (uint8_t)((body >> (7 * (3 - k))) & 0x7F);
    fwrite(tag, 1, n, f);
}

/* Drain the encoder (padding with silence past the filterbank delay) and write the file */
static void mp3enc_finish(Mp3Enc *e, FILE *f, const char *artist, const char *song) {
    float silence[1152 * 2];
    memset(silence, 0, sizeof(silence));
    mp3enc_push(e, silence, 1152 - e->in_len);
    mp3enc_push(e, silence, 1152);
    write_id3(f, artist, song);
    long pos = 0;
    for (int i = 0; i < e->n_frames; i++) {
        const Mp3OutFrame *fr = &e->frames[i];
        fwrite(fr->head, 1, 4, f);
        fwrite(fr->side, 1, (size_t)fr->side_len, f);
        fwrite(e->md + pos, 1, (size_t)fr->slot, f);
        pos += fr->slot;
    }
    free(e->frames);
    free(e->md);
    free(e->bw.buf);
}

/* ---- Resampler for MP3 output (MPEG-1 only knows 32 / 44.1 / 48 kHz):
 *      32-tap windowed sinc, 256 sub-sample phases ---- */
#define RS_TAPS 32
#define RS_PHASES 256

typedef struct {
    int channels;
    double step, pos;            /* input samples per output sample; next output position */
    float kernel[RS_PHASES][RS_TAPS];
    float hist[2][1152 + RS_TAPS * 2];
    int len;
} Resampler;

static void rs_init(Resampler *r, int channels, int from, int to) {
    memset(r, 0, sizeof(*r));
    r->channels = channels;
    r->step = (double)from / to;
    double fc = 0.46 * (to < from ? (double)to / from : 1.0); /* cutoff, cycles per input sample */
    for (int p = 0; p < RS_PHASES; p++) {
        double sum = 0.0;
        for (int j = 0; j < RS_TAPS; j++) {
            double t = j - (RS_TAPS / 2 - 1) - (double)p / RS_PHASES;
            double sinc = (t == 0.0) ? 2.0 * fc : sin(2.0 * M_PI * fc * t) / (M_PI * t);
            double win = 0.42 + 0.5 * cos(M_PI * t / (RS_TAPS / 2)) + 0.08 * cos(2.0 * M_PI * t / (RS_TAPS / 2));
            r->kernel[p][j] = (float)(sinc * win);
            sum += sinc * win;
        }
        for (int j = 0; j < RS_TAPS; j++) r->kernel[p][j] = (float)(r->kernel[p][j] / sum);
    }
    r->len = RS_TAPS / 2 - 1; /* history of silence before the first sample */
    r->pos = r->len;
}

/* Feed n interleaved samples (n <= 1152); emits through the MP3 encoder */
static void rs_push(Resampler *r, const float *in, int n, Mp3Enc *e) {
    for (int i = 0; i < n; i++)
        for (int c = 0; c < r->channels; c++) r->hist[c][r->len + i] = in[i * r->channels + c];
    r->len += n;
    float out[2];
    while ((int)r->pos + RS_TAPS / 2 + 1 < r->len) {
        int base = (int)r->pos;
        const float *k = r->kernel[(int)((r->pos - base) * RS_PHASES)];
        for (int c = 0; c < r->channels; c++) {
            const float *h = &r->hist[c][base - (RS_TAPS / 2 - 1)];
            float sum = 0.0f;
            for (int j = 0; j < RS_TAPS; j++) sum += h[j] * k[j];
            out[c] = sum;
        }
        mp3enc_push(e, out, 1);
        r->pos += r->step;
    }
    int drop = (int)r->pos - (RS_TAPS / 2 - 1);
    for (int c = 0; c < r->channels; c++) memmove(r->hist[c], r->hist[c] + drop, sizeof(float) * (size_t)(r->len - drop));
    r->len -= drop;
    r->pos -= drop;
}

/* ---- One interface over all four writers ---- */
typedef struct {
    int format, channels, sample_rate, bits; /* bits: 16 or 24 for WAV / AIFF / FLAC */
    FILE *f;
    long samples;                /* per channel written so far */
    long data_start;
    FlacEnc *flac;
    Mp3Enc *mp3;
    Resampler *rs;
    char artist[64], song[100];
} Writer;

static size_t riff_info(uint8_t *p, const char *artist, const char *song) {
    size_t n = 12;
    const char *ids[2] = { "INAM", "IART" }, *texts[2] = { song, artist };
    for (int k = 0; k < 2; k++) {
        size_t len = strlen(texts[k]) + 1;
        if (len == 1) continue;
        memcpy(p + n, ids[k], 4);
        put_le32(p + n + 4, (uint32_t)len);
        memcpy(p + n + 8, texts[k], len);
        n += 8 + len;
        if (len & 1) p[n++] = 0;
    }
    if (n == 12) return 0;
    memcpy(p, "LIST", 4);
    put_le32(p + 4, (uint32_t)(n - 8));
    memcpy(p + 8, "INFO", 4);
    return n;
}

/* Header for the WAV / AIFF data written so far (rewritten at the end with the sizes) */
static void pcm_header(Writer *w) {
    uint8_t h[512];
    size_t n = 0;
    uint32_t bytes = (uint32_t)(w->samples * w->channels * (w->bits / 8)), align = (uint32_t)w->channels * (w->bits / 8);
    if (w->format == FMT_WAV) {
        uint8_t info[300];
        size_t il = riff_info(info, w->artist, w->song);
        memcpy(h, "RIFF", 4);
        put_le32(h + 4, (uint32_t)(4 + 24 + il + 8 + bytes + (bytes & 1)));
        memcpy(h + 8, "WAVEfmt ", 8);
        put_le32(h + 16, 16);
        put_le16(h + 20, 1);
        put_le16(h + 22, (uint32_t)w->channels);
        put_le32(h + 24, (uint32_t)w->sample_rate);
        put_le32(h + 28, (uint32_t)w->sample_rate * align);
        put_le16(h + 32, align);
        put_le16(h + 34, (uint32_t)w->bits);
        memcpy(h + 36, info, il);
        n = 36 + il;
        memcpy(h + n, "data", 4);
        put_le32(h + n + 4, bytes);
        n += 8;
    } else {
        memcpy(h, "FORM", 4);
        memcpy(h + 8, "AIFFCOMM", 8);
        put_be32(h + 16, 18);
        put_be16(h + 20, (uint32_t)w->channels);
        put_be32(h + 22, (uint32_t)w->samples);
        put_be16(h + 26, (uint32_t)w->bits);
        /* sample rate as an 80-bit extended float */
        int e;
        double m = frexp((double)w->sample_rate, &e);
        uint64_t mant = (uint64_t)ldexp(m, 64);
        put_be16(h + 28, (uint32_t)(e + 16382));
        put_be32(h + 30, (uint32_t)(mant >> 32));
        put_be32(h + 34, (uint32_t)mant);
        n = 38;
        const char *ids[2] = { "NAME", "AUTH" }, *texts[2] = { w->song, w->artist };
        for (int k = 0; k < 2; k++) {
            size_t len = strlen(texts[k]);
            if (!len) continue;
            memcpy(h + n, ids[k], 4);
            put_be32(h + n + 4, (uint32_t)len);
            memcpy(h + n + 8, texts[k], len);
            n += 8 + len;
            if (len & 1) h[n++] = 0;
        }
        memcpy(h + n, "SSND", 4);
        put_be32(h + n + 4, 8 + bytes);
        memset(h + n + 8, 0, 8); /* offset, block size */
        n += 16;
        put_be32(h + 4, (uint32_t)(n - 8 + bytes + (bytes & 1)));
    }
    fwrite(h, 1, n, w->f);
}

static int writer_open(Writer *w, const char *path, int format, int channels, int rate, int bits,
                       int kbps, const char *artist, const char *song) {
    memset(w, 0, sizeof(*w));
    w->format = format;
    w->channels = channels;
    w->sample_rate = rate;
    w->bits = bits;
    snprintf(w->artist, sizeof(w->artist), "%s", artist);
    snprintf(w->song, sizeof(w->song), "%s", song);
    if (format == FMT_MP3) {
        /* Resample rates MPEG-1 cannot carry to the nearest family member */
        int to = (rate == 32000 || rate == 44100 || rate == 48000) ? rate :
                 (rate % 11025 == 0) ? 44100 : (rate <= 16000 && rate % 8000 == 0) ? 32000 : 48000;
        w->mp3 = (Mp3Enc *)malloc(sizeof(Mp3Enc));
        if (!w->mp3 || !mp3enc_init(w->mp3, channels, to, kbps)) { free(w->mp3); return 0; }
        if (to != rate) {
            w->rs = (Resampler *)malloc(sizeof(Resampler));
            if (!w->rs) { free(w->mp3); return 0; }
            rs_init(w->rs, channels, rate, to);
        }
    }
    w->f = fopen(path, "wb");
    if (!w->f) { free(w->mp3); free(w->rs); return 0; }
    if (format == FMT_WAV || format == FMT_AIFF) pcm_header(w);
    if (format == FMT_FLAC) {
        w->flac = (FlacEnc *)calloc(1, sizeof(FlacEnc));
        if (!w->flac) { fclose(w->f); return 0; }
        w->flac->channels = channels;
        w->flac->bits = bits;
        w->flac->sample_rate = rate;
        md5_init(&w->flac->md5);
        uint8_t head[8 + 34];
        memcpy(head, "fLaC", 4);
        int has_tags = artist[0] || song[0];
        head[4] = has_tags ? 0x00 : 0x80; /* STREAMINFO, last block unless tags follow */
        head[5] = 0; head[6] = 0; head[7] = 34;
        flac_streaminfo(w->flac, head + 8);
        fwrite(head, 1, sizeof(head), w->f);
        if (has_tags) {
            uint8_t vc[256];
            static const char VENDOR[] = "mp3_player";
            size_t n = 4;
            put_le32(vc + n, sizeof(VENDOR) - 1);
            memcpy(vc + n + 4, VENDOR, sizeof(VENDOR) - 1);
            n += 4 + sizeof(VENDOR) - 1;
            size_t count_at = n;
            n += 4;
            uint32_t count = 0;
            const char *keys[2] = { "TITLE=", "ARTIST=" }, *texts[2] = { w->song, w->artist };
            for (int k = 0; k < 2; k++) {
                if (!texts[k][0]) continue;
                size_t kl = strlen(keys[k]), tl = strlen(texts[k]);
                put_le32(vc + n, (uint32_t)(kl + tl));
                memcpy(vc + n + 4, keys[k], kl);
                memcpy(vc + n + 4 + kl, texts[k], tl);
                n += 4 + kl + tl;
                count++;
            }
            put_le32(vc + count_at, count);
            vc[0] = 0x84; /* VORBIS_COMMENT, last block */
            vc[1] = (uint8_t)((n - 4) >> 16); vc[2] = (uint8_t)((n - 4) >> 8); vc[3] = (uint8_t)(n - 4);
            fwrite(vc, 1, n, w->f);
        }
    }
    return 1;
}

static int32_t to16(int32_t v) {
    v = (v + 128) >> 8;
    return (v > 32767) ? 32767 : (v < -32768) ? -32768 : v;
}

/* n samples per channel, interleaved, 24-bit */
static void writer_push(Writer *w, const int32_t *pcm, int n) {
    int ch = w->channels;
    if (w->format == FMT_WAV || w->format == FMT_AIFF) {
        uint8_t out[1152 * 2 * 3];
        size_t k = 0;
        for (int i = 0; i < n * ch; i++) {
            int32_t v = (w->bits == 16) ? to16(pcm[i]) : pcm[i];
            for (int b = 0; b < w->bits / 8; b++) {
                int shift = (w->format == FMT_WAV) ? 8 * b : w->bits - 8 - 8 * b;
                out[k++] = (uint8_t)(v >> shift);
            }
        }
        fwrite(out, 1, k, w->f);
    } else if (w->format == FMT_FLAC) {
        FlacEnc *e = w->flac;
        for (int i = 0; i < n; i++) {
            for (int c = 0; c < ch; c++) {
                int32_t v = (w->bits == 16) ? to16(pcm[i * ch + c]) : pcm[i * ch + c];
                uint8_t le[3] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16) };
                md5_update(&e->md5, le, (size_t)w->bits / 8); /* the signature covers little-endian samples */
                e->in[c][e->fill] = v;
            }
            if (++e->fill == FLAC_BLOCK) flac_frame(e, w->f);
        }
    } else {
        float in[1152 * 2];
        for (int i = 0; i < n * ch; i++) in[i] = (float)pcm[i] / 8388608.0f;
        if (w->rs) rs_push(w->rs, in, n, w->mp3);
        else       mp3enc_push(w->mp3, in, n);
    }
    w->samples += n;
}

/* Finish the file: flush encoders and patch headers; 1 when it was all written */
static int writer_close(Writer *w) {
    if (w->format == FMT_WAV || w->format == FMT_AIFF) {
        long bytes = w->samples * w->channels * (w->bits / 8);
        if (bytes & 1) fputc(0, w->f);
        fseek(w->f, 0, SEEK_SET);
        pcm_header(w);
    } else if (w->format == FMT_FLAC) {
        flac_frame(w->flac, w->f);
        uint8_t info[34];
        flac_streaminfo(w->flac, info);
        md5_final(&w->flac->md5, info + 18);
        fseek(w->f, 8, SEEK_SET);
        fwrite(info, 1, sizeof(info), w->f);
        free(w->flac->bw.buf);
        free(w->flac);
    } else {
        if (w->rs) {
            float silence[RS_TAPS * 2];
            memset(silence, 0, sizeof(silence));
            rs_push(w->rs, silence, RS_TAPS, w->mp3);
            free(w->rs);
        }
        mp3enc_finish(w->mp3, w->f, w->artist, w->song);
        free(w->mp3);
    }
    int ok = !ferror(w->f);
    return (fclose(w->f) == 0) && ok;
}

/* ============================================================================
 * FORMAT CONVERTER
 * ============================================================================ */

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static int format_from_path(const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot) return -1;
    if (!strcasecmp(dot, ".mp3")) return FMT_MP3;
    if (!strcasecmp(dot, ".wav")) return FMT_WAV;
    if (!strcasecmp(dot, ".aif") || !strcasecmp(dot, ".aiff") || !strcasecmp(dot, ".aifc")) return FMT_AIFF;
    if (!strcasecmp(dot, ".flac")) return FMT_FLAC;
    return -1;
}

/* Next to the source, same name with the new extension, never overwriting */
static void convert_out_path(const char *in, int format, char *out, size_t out_max) {
    char base[1000];
    snprintf(base, sizeof(base), "%s", in);
    char *slash = strrchr(base, '/'), *dot = strrchr(base, '.');
    if (dot && (!slash || dot > slash)) *dot = '\0';
    snprintf(out, out_max, "%s%s", base, FMT_EXT[format]);
    for (int k = 2; access(out, F_OK) == 0 && k < 1000; k++)
        snprintf(out, out_max, "%s (%d)%s", base, k, FMT_EXT[format]);
}

/* Decode in_path and encode it to out_path as format (kbps for MP3). When
 * progress_fd >= 0, "P <per mille>" lines report progress on it. */
static int convert_file(const char *in_path, const char *out_path, int format, int kbps,
                        int progress_fd, char *err, size_t err_max) {
    Track t;
    memset(&t, 0, sizeof(t));
    if (!load_track(in_path, &t)) {
        snprintf(err, err_max, "CANNOT READ THE SOURCE FILE");
        return 0;
    }
    Mp3Decoder *dec = (Mp3Decoder *)calloc(1, sizeof(Mp3Decoder));
    Writer w;
    if (!dec || !writer_open(&w, out_path, format, t.channels, t.sample_rate, t.bits > 16 ? 24 : 16,
                             kbps, t.artist, t.song)) {
        snprintf(err, err_max, "CANNOT WRITE %s", strerror(errno));
        free(dec);
        track_free(&t);
        return 0;
    }
    static int32_t blk[1152 * 2];
    for (int i = 0; i < t.total_frames; i++) {
        int n = track_read_block(&t, dec, i, blk);
        if (n < 0) break;
        if (n > 0) writer_push(&w, blk, n);
        if (progress_fd >= 0 && (i & 63) == 0) dprintf(progress_fd, "P %d\n", (int)(i * 1000L / t.total_frames));
    }
    int ok = writer_close(&w);
    if (!ok) snprintf(err, err_max, "WRITE FAILED (DISK FULL?)");
    free(dec);
    track_free(&t);
    return ok;
}

/* The GUI converts in a child process, one file after another, and follows it over
 * a pipe: "F <i> <out path>" starts file i, "P <per mille>" is progress within it,
 * "O <bytes>" or "X <message>" ends it, and "D" ends the batch */
enum { CONV_IDLE, CONV_RUNNING, CONV_DONE, CONV_FAILED };
static const int CONV_KBPS[7] = { 64, 96, 128, 160, 192, 256, 320 };

typedef struct {
    int open, format, kbps_i, state, progress, fd, line_len;
    int use_files, picking;      /* source: the playing track, or files chosen in a dialog */
    int n_chosen, n_files, cur, n_ok, n_failed;
    pid_t pid;
    char *chosen;                /* the chosen files, one path per line */
    long chosen_bytes;
    char line[1100];
    char src_name[168], out_path[1024], first_out[1024], msg[128];
    long out_bytes, src_bytes;
    double started, seconds;
} Converter;

static Converter g_conv = { .format = FMT_MP3, .kbps_i = 2, .fd = -1 };

/* Keep the files picked in the dialog (one path per line), skipping anything
 * that is not a regular file */
static void conv_choose(Converter *cv, const char *list) {
    char *keep = (char *)malloc(strlen(list) + 2);
    if (!keep) return;
    size_t n = 0;
    int count = 0;
    long bytes = 0;
    while (*list) {
        size_t len = strcspn(list, "\r\n");
        char path[1024];
        snprintf(path, sizeof(path), "%.*s", (int)len, list);
        struct stat st;
        if (len && len < sizeof(path) && stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
            memcpy(keep + n, list, len);
            n += len;
            keep[n++] = '\n';
            count++;
            bytes += (long)st.st_size;
        }
        list += len;
        while (*list == '\r' || *list == '\n') list++;
    }
    keep[n] = '\0';
    if (count == 0) { free(keep); return; }
    free(cv->chosen);
    cv->chosen = keep;
    cv->n_chosen = count;
    cv->chosen_bytes = bytes;
    cv->use_files = 1;
    cv->state = CONV_IDLE;
}

/* Overall progress in per mille */
static int conv_overall(const Converter *cv) {
    return cv->n_files ? (cv->cur * 1000 + cv->progress) / cv->n_files : 0;
}

static void conv_start(Converter *cv, const Track *t) {
    if (cv->state == CONV_RUNNING) return;
    char one[1100];
    const char *list;
    if (cv->use_files && cv->n_chosen) {
        list = cv->chosen;
        cv->n_files = cv->n_chosen;
        cv->src_bytes = cv->chosen_bytes;
        snprintf(cv->src_name, sizeof(cv->src_name), "%d FILES", cv->n_chosen);
    } else {
        if (!t->path[0]) return;
        snprintf(one, sizeof(one), "%s\n", t->path);
        list = one;
        cv->n_files = 1;
        cv->src_bytes = (long)t->size;
        snprintf(cv->src_name, sizeof(cv->src_name), "%s", t->title);
    }
    cv->cur = cv->n_ok = cv->n_failed = cv->progress = 0;
    cv->out_bytes = 0;
    cv->out_path[0] = cv->first_out[0] = cv->msg[0] = '\0';
    int fds[2];
    if (pipe(fds) < 0) return;
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return; }
    if (pid == 0) {
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        /* Nothing of the parent's stays open here: holding its sound pipe, say, would
         * keep the sound server waiting on this child */
        for (int fd = 3; fd < 1024; fd++)
            if (fd != fds[1]) close(fd);
        for (int i = 0; *list; i++) {
            size_t len = strcspn(list, "\n");
            char in[1024], out[1024], err[96] = "";
            snprintf(in, sizeof(in), "%.*s", (int)len, list);
            list += len + (list[len] == '\n');
            convert_out_path(in, cv->format, out, sizeof(out));
            dprintf(fds[1], "F %d %s\n", i, out);
            if (convert_file(in, out, cv->format, CONV_KBPS[cv->kbps_i], fds[1], err, sizeof(err))) {
                struct stat st;
                dprintf(fds[1], "O %ld\n", stat(out, &st) == 0 ? (long)st.st_size : 0L);
            } else {
                unlink(out);
                const char *base = strrchr(in, '/');
                char name[64];
                text_utf8((const uint8_t *)(base ? base + 1 : in), sizeof(in), name, sizeof(name));
                dprintf(fds[1], "X %s: %s\n", name, err);
            }
        }
        dprintf(fds[1], "D\n");
        _exit(0);
    }
    close(fds[1]);
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL, 0) | O_NONBLOCK);
    cv->pid = pid;
    cv->fd = fds[0];
    cv->line_len = 0;
    cv->state = CONV_RUNNING;
    cv->started = now_seconds();
}

static void conv_line(Converter *cv, const char *line) {
    const char *arg = line[0] ? line + 2 : line;
    if (line[0] == 'F') {
        cv->cur = atoi(arg);
        cv->progress = 0;
        const char *space = strchr(arg, ' ');
        if (space) snprintf(cv->out_path, sizeof(cv->out_path), "%s", space + 1);
    } else if (line[0] == 'P') {
        cv->progress = atoi(arg);
    } else if (line[0] == 'O') {
        cv->n_ok++;
        cv->out_bytes += atol(arg);
        if (!cv->first_out[0]) memcpy(cv->first_out, cv->out_path, sizeof(cv->first_out));
    } else if (line[0] == 'X') {
        cv->n_failed++;
        if (!cv->msg[0]) snprintf(cv->msg, sizeof(cv->msg), "%s", arg);
    } else if (line[0] == 'D') {
        cv->state = cv->n_ok ? CONV_DONE : CONV_FAILED;
        cv->cur = cv->n_files;
        cv->progress = 0;
        cv->seconds = now_seconds() - cv->started;
    }
}

static void conv_poll(Converter *cv) {
    if (cv->pid <= 0) return;
    char buf[256];
    for (;;) {
        ssize_t r = read(cv->fd, buf, sizeof(buf));
        if (r < 0 && (errno == EAGAIN || errno == EINTR)) return;
        if (r <= 0) break; /* EOF: the child is done */
        for (ssize_t i = 0; i < r; i++) {
            if (buf[i] == '\n') {
                cv->line[cv->line_len] = '\0';
                conv_line(cv, cv->line);
                cv->line_len = 0;
            } else if (cv->line_len + 1 < (int)sizeof(cv->line)) {
                cv->line[cv->line_len++] = buf[i];
            }
        }
    }
    close(cv->fd);
    waitpid(cv->pid, NULL, 0);
    cv->pid = 0;
    cv->fd = -1;
    if (cv->state == CONV_RUNNING) {
        cv->state = CONV_FAILED;
        snprintf(cv->msg, sizeof(cv->msg), "THE CONVERTER STOPPED UNEXPECTEDLY");
    }
}

/* Stop a running conversion and delete the file it was writing; files already
 * finished stay */
static void conv_cancel(Converter *cv) {
    if (cv->pid <= 0) return;
    kill(cv->pid, SIGTERM);
    close(cv->fd);
    waitpid(cv->pid, NULL, 0);
    unlink(cv->out_path);
    cv->pid = 0;
    cv->fd = -1;
    cv->state = CONV_IDLE;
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
    ao->pipe_fp = popen(cmd, "we"); /* not inherited by file dialogs */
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

/* Volume and playback modes, saved between runs */
enum { REPEAT_OFF, REPEAT_ALL, REPEAT_ONE };
static const char *const REPEAT_KEY[3] = { "off", "all", "one" };
static int g_volume = 100, g_muted, g_repeat = REPEAT_OFF, g_shuffle;
static int g_replay_gain = 1;

/* 5-Band Graphic Equalizer */
#define EQ_BANDS 5
static const float EQ_FREQS[EQ_BANDS] = { 60.0f, 250.0f, 1000.0f, 4000.0f, 12000.0f };
static const char *const EQ_LABELS[EQ_BANDS] = { "60 HZ", "250 HZ", "1 KHZ", "4 KHZ", "12 KHZ" };

typedef struct {
    float b0, b1, b2, a1, a2;
    float d1[2], d2[2];
} EqBiquad;

typedef struct {
    int enabled;
    int gain_db[EQ_BANDS]; /* -12 to +12 dB */
    EqBiquad filters[EQ_BANDS];
    int last_rate;
    int dirty;
} EqState;

static EqState g_eq = {
    .enabled = 1,
    .gain_db = { 0, 0, 0, 0, 0 },
    .last_rate = 0,
    .dirty = 1
};
static int g_eq_open = 0;
static int g_eq_sel_band = 0;
static int g_eq_drag = -1;

static void eq_reset(void) {
    for (int b = 0; b < EQ_BANDS; b++) {
        g_eq.filters[b].d1[0] = g_eq.filters[b].d1[1] = 0.0f;
        g_eq.filters[b].d2[0] = g_eq.filters[b].d2[1] = 0.0f;
    }
}

static void eq_update_coeffs(int sample_rate) {
    if (sample_rate <= 0) sample_rate = 44100;
    if (sample_rate == g_eq.last_rate && !g_eq.dirty) return;
    g_eq.last_rate = sample_rate;
    g_eq.dirty = 0;
    for (int b = 0; b < EQ_BANDS; b++) {
        EqBiquad *eq = &g_eq.filters[b];
        int gain = g_eq.gain_db[b];
        if (gain == 0) {
            eq->b0 = 1.0f; eq->b1 = 0.0f; eq->b2 = 0.0f;
            eq->a1 = 0.0f; eq->a2 = 0.0f;
            continue;
        }
        float f0 = EQ_FREQS[b];
        if (f0 >= (float)sample_rate * 0.48f) f0 = (float)sample_rate * 0.48f;
        float w0 = 2.0f * (float)M_PI * f0 / (float)sample_rate;
        float cos_w = cosf(w0);
        float sin_w = sinf(w0);
        float A = powf(10.0f, (float)gain / 40.0f);
        float Q = 1.2f;
        float alpha = sin_w / (2.0f * Q);

        float b0 = 1.0f + alpha * A;
        float b1 = -2.0f * cos_w;
        float b2 = 1.0f - alpha * A;
        float a0 = 1.0f + alpha / A;
        float a1 = -2.0f * cos_w;
        float a2 = 1.0f - alpha / A;

        eq->b0 = b0 / a0;
        eq->b1 = b1 / a0;
        eq->b2 = b2 / a0;
        eq->a1 = a1 / a0;
        eq->a2 = a2 / a0;
    }
}

static void eq_process(int16_t *pcm, int samples, int channels, int sample_rate) {
    if (!g_eq.enabled) return;
    int active = 0;
    for (int b = 0; b < EQ_BANDS; b++) if (g_eq.gain_db[b] != 0) { active = 1; break; }
    if (!active) return;
    eq_update_coeffs(sample_rate);
    for (int i = 0; i < samples; i++) {
        for (int c = 0; c < channels; c++) {
            float x = (float)pcm[i * channels + c];
            for (int b = 0; b < EQ_BANDS; b++) {
                if (g_eq.gain_db[b] == 0) continue;
                EqBiquad *eq = &g_eq.filters[b];
                float y = eq->b0 * x + eq->d1[c];
                eq->d1[c] = eq->b1 * x - eq->a1 * y + eq->d2[c];
                eq->d2[c] = eq->b2 * x - eq->a2 * y;
                x = y;
            }
            int32_t val = (int32_t)lrintf(x);
            pcm[i * channels + c] = (int16_t)(val > 32767 ? 32767 : val < -32768 ? -32768 : val);
        }
    }
}

/* Scale a block by volume and ReplayGain, with soft easing and seek fade-in */
static void volume_apply_block(int16_t *pcm, int samples, int channels, float rg_scale, int *seek_fade) {
    static float last = 1.0f;
    float v = g_muted ? 0.0f : (float)g_volume / 100.0f;
    float gain = v * v * v * rg_scale;
    for (int i = 0; i < samples; i++) {
        float g = last + (gain - last) * (float)(i + 1) / (float)samples;
        float fade = 1.0f;
        if (seek_fade && *seek_fade > 0) {
            fade = 1.0f - (float)(*seek_fade) / 256.0f;
            (*seek_fade)--;
        }
        float total_g = g * fade;
        for (int c = 0; c < channels; c++) {
            int32_t val = (int32_t)lrintf((float)pcm[i * channels + c] * total_g);
            pcm[i * channels + c] = (int16_t)(val > 32767 ? 32767 : val < -32768 ? -32768 : val);
        }
    }
    last = gain;
}


/* ============================================================================
 * PLAYBACK ENGINE: DECODING AND THE SOUND OUTPUT ON THEIR OWN THREAD
 * ============================================================================
 * One lock guards all of this. The window thread holds it while it works and lets
 * go only to sleep, to read a file or to talk to the X server; the engine lets go
 * only to write to the sound device. So neither a slow X server nor a slow disk can
 * interrupt the music. */

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;

static struct {
    Track trk;           /* playing */
    Track next;          /* read ahead of time, so the join between tracks has no gap */
    Mp3Decoder dec;
    RawAudioOut ao;
    Mp3FrameHeader hdr;  /* the block just played */
    int cur_frame, paused, stop, demo_frames;
    int next_ready;      /* next holds the track to go on to */
    int ended;           /* the track is over with nothing to go on to: the window thread decides */
    unsigned serial;     /* counts every change of trk */
    unsigned swaps;      /* changes the engine made by itself, not yet noticed by the window thread */
    int wake_fd[2];      /* a byte here wakes the window thread */
    int seek_fade;       /* ramp up over this many samples after seek/unpause */
} g_eng = { .wake_fd = { -1, -1 } };

static void engine_wake_ui(void) {
    char c = 1;
    if (g_eng.wake_fd[1] >= 0 && write(g_eng.wake_fd[1], &c, 1) < 0) { /* the pipe is already full of wake-ups */ }
}

static void *engine_main(void *arg) {
    (void)arg;
    static int16_t vol_pcm[1152 * 2];
    sigset_t all;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, NULL); /* signals belong to the window thread */
    double deadline = now_seconds();
    unsigned sink_serial = g_eng.serial;

    pthread_mutex_lock(&g_lock);
    while (!g_eng.stop) {
        Track *t = &g_eng.trk;
        if (g_eng.paused || g_eng.ended) {
            pthread_cond_wait(&g_cond, &g_lock);
            deadline = now_seconds();
            continue;
        }
        int total = (t->total_frames > 0) ? t->total_frames : g_eng.demo_frames;
        if (g_eng.cur_frame >= total) {
            if (t->total_frames <= 0) {
                g_eng.cur_frame = 0;
            } else if (g_repeat == REPEAT_ONE) {
                g_eng.cur_frame = 0;
                memset(&g_eng.dec, 0, sizeof(g_eng.dec));
            } else if (g_eng.next_ready) {
                track_free(t);
                *t = g_eng.next;
                memset(&g_eng.next, 0, sizeof(g_eng.next));
                g_eng.next_ready = 0;
                g_eng.cur_frame = 0;
                g_eng.hdr = t->first_hdr;
                memset(&g_eng.dec, 0, sizeof(g_eng.dec));
                g_eng.seek_fade = 256;
                eq_reset();
                g_eng.serial++;
                g_eng.swaps++;
                engine_wake_ui();
            } else {
                g_eng.ended = 1;
                engine_wake_ui();
                continue;
            }
        }

        /* The sound device must suit the track; a failed one gets a new try on each new track */
        int rate = t->sample_rate, ch = t->channels;
        if (g_eng.ao.sample_rate != rate || g_eng.ao.channels != ch || (g_eng.ao.broken && sink_serial != g_eng.serial)) {
            sink_serial = g_eng.serial;
            pthread_mutex_unlock(&g_lock);
            audio_close(&g_eng.ao); /* lets what is already buffered play out */
            audio_init(&g_eng.ao, rate, ch);
            pthread_mutex_lock(&g_lock);
            continue;
        }

        Mp3FrameHeader hdr = t->first_hdr;
        int from = 0, n = 1152;
        if (t->total_frames > 0) n = track_play_block(t, &g_eng.dec, g_eng.cur_frame, &hdr, &from);
        else                     run_demo_dsp_frame(&g_eng.dec, &hdr, g_eng.cur_frame);
        if (hdr.valid) g_eng.hdr = hdr;
        g_eng.cur_frame++;
        if (n <= 0) continue;
        /* Copy out of dec.pcm_out so dec stays clean at full scale for the oscilloscope */
        for (int i = 0; i < n * ch; i++) vol_pcm[i] = g_eng.dec.pcm_out[from * ch + i];
        eq_process(vol_pcm, n, ch, rate > 0 ? rate : 44100);
        float rg_scale = (g_replay_gain && t->has_replay_gain) ? powf(10.0f, t->replay_gain / 20.0f) : 1.0f;
        if (rg_scale > 2.0f) rg_scale = 2.0f;
        volume_apply_block(vol_pcm, n, ch, rg_scale, &g_eng.seek_fade);

        pthread_mutex_unlock(&g_lock);
        if (!audio_write(&g_eng.ao, vol_pcm, n, ch)) {
            /* No audio sink to block on: keep real time with the clock instead */
            deadline += (double)n / rate;
            double wait = deadline - now_seconds();
            if (wait > 0) usleep((useconds_t)(wait * 1e6));
            else deadline = now_seconds();
        }
        pthread_mutex_lock(&g_lock);
    }
    pthread_mutex_unlock(&g_lock);
    return NULL;
}

/* ============================================================================
 * PURE C SOFTWARE-RENDERED 32-BIT RGBA GRAPHICAL INTERFACE
 * ============================================================================ */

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
static const GuiRect R_SEEK  = PANEL_RECT( 12, 320, 470, 26);
static const GuiRect R_REPEAT  = PANEL_RECT(490, 320, 40, 26);
static const GuiRect R_SHUFFLE = PANEL_RECT(536, 320, 30, 26);
static const GuiRect R_MUTE    = PANEL_RECT(572, 320, 30, 26);
static const GuiRect R_VOL     = PANEL_RECT(606, 320, 102, 26);
static const GuiRect R_PREV  = PANEL_RECT( 12, 356,  94, 44);
static const GuiRect R_PLAY  = PANEL_RECT(114, 356, 130, 44);
static const GuiRect R_NEXT  = PANEL_RECT(252, 356,  94, 44);
static const GuiRect R_OPEN  = PANEL_RECT(354, 356,  64, 44);
static const GuiRect R_LIST  = PANEL_RECT(424, 356,  64, 44);
static const GuiRect R_EQ    = PANEL_RECT(494, 356,  64, 44);
static const GuiRect R_CONV  = PANEL_RECT(564, 356,  80, 44);
static const GuiRect R_ART   = PANEL_RECT( 20,  47,  68, 68);
static const GuiRect R_QUIT  = PANEL_RECT(650, 356,  58, 44);

/* Equalizer panel, drawn over the visualizers */
static const GuiRect R_EQ_PANEL  = PANEL_RECT(12, 132, 696, 178);
static const GuiRect R_EQ_BYPASS = PANEL_RECT(360, 136, 68, 16);
static const GuiRect R_EQ_FLAT   = PANEL_RECT(434, 136, 44, 16);
static const GuiRect R_EQ_PRESET[4] = {
    PANEL_RECT(484, 136, 44, 16),
    PANEL_RECT(532, 136, 44, 16),
    PANEL_RECT(580, 136, 48, 16),
    PANEL_RECT(632, 136, 38, 16)
};
static const GuiRect R_EQ_CLOSE  = PANEL_RECT(676, 136, 24, 16);

/* File browser panel, drawn over the visualizers */
static const GuiRect R_FB_PANEL = PANEL_RECT(12, 132, 696, 178);
static const GuiRect R_FB_LIST  = PANEL_RECT(26, 160, 652, 10 * 14);
static const GuiRect R_FB_BAR   = PANEL_RECT(682, 160, 12, 10 * 14);
static const GuiRect R_FB_UP    = PANEL_RECT(440, 136, 42, 16);
static const GuiRect R_FB_HOME  = PANEL_RECT(488, 136, 46, 16);
static const GuiRect R_FB_ALL   = PANEL_RECT(540, 136, 76, 16);
static const GuiRect R_FB_CLOSE = PANEL_RECT(676, 136, 24, 16);

/* Converter panel, drawn over the visualizers. Formats are listed lossy first. */
static const int FMT_ORDER[FMT_COUNT] = { FMT_MP3, FMT_FLAC, FMT_WAV, FMT_AIFF };
static const GuiRect R_CV_CLOSE  = PANEL_RECT(676, 136, 24, 16);
static const GuiRect R_CV_SRC[2] = { PANEL_RECT(116, 156, 84, 22), PANEL_RECT(206, 156, 72, 22) }; /* playing, files */
static const GuiRect R_CV_CHOOSE = PANEL_RECT(598, 156, 98, 22);
static const GuiRect R_CV_FMT[FMT_COUNT] = {
    PANEL_RECT(116, 184, 72, 22), PANEL_RECT(194, 184, 72, 22), PANEL_RECT(272, 184, 72, 22), PANEL_RECT(350, 184, 72, 22)
};
static const GuiRect R_CV_KBPS[7] = {
    PANEL_RECT(116, 212, 52, 22), PANEL_RECT(174, 212, 52, 22), PANEL_RECT(232, 212, 52, 22), PANEL_RECT(290, 212, 52, 22),
    PANEL_RECT(348, 212, 52, 22), PANEL_RECT(406, 212, 52, 22), PANEL_RECT(464, 212, 52, 22)
};
static const GuiRect R_CV_GO = PANEL_RECT(548, 262, 148, 30);

/* Minimized player: a slim always-on-top bar at the top of the screen, in its
 * own window (window coordinates) */
#define BAR_W 720
#define BAR_H 44
static const GuiRect RB_PREV    = {  42, 8, 34, 28 };
static const GuiRect RB_PLAY    = {  80, 8, 40, 28 };
static const GuiRect RB_NEXT    = { 124, 8, 34, 28 };
static const GuiRect RB_SEEK    = { 164, 26, 280, 12 };
static const GuiRect RB_VOL     = { 536, 6, 76, 32 };   /* the spectrum: the wheel there sets the volume */
static const GuiRect RB_OPEN    = { 618, 8, 28, 28 };
static const GuiRect RB_RESTORE = { 650, 8, 28, 28 };
static const GuiRect RB_CLOSE   = { 682, 8, 30, 28 };
static int g_bar_mode;
static int g_dnd_over;   /* something is being dragged over the window */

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
static const Icon ICON_PREV  = { 12, 9, { "#.....#....#", "#....##...##", "#...###..###", "#..####.####", "#.##########",
                                          "#..####.####", "#...###..###", "#....##...##", "#.....#....#" } };
static const Icon ICON_NEXT  = { 12, 9, { "#....#.....#", "##...##....#", "###..###...#", "####.####..#", "##########.#",
                                          "####.####..#", "###..###...#", "##...##....#", "#....#.....#" } };
static const Icon ICON_EJECT = { 9, 8, { "....#....", "...###...", "..#####..", ".#######.", "#########",
                                         ".........", "#########", "#########" } };
static const Icon ICON_POWER = { 9, 9, { "....#....", ".#..#..#.", "#...#...#", "#...#...#", "#.......#",
                                         "#.......#", "#.......#", ".#.....#.", "..#####.." } };
static const Icon ICON_CONVERT = { 9, 9, { "......#..", "......##.", "#########", "......##.", "..#...#..",
                                           ".##......", "#########", ".##......", "..#......" } };
static const Icon ICON_RESTORE = { 9, 7, { "#########", "#########", "#.......#", "#.......#", "#.......#",
                                           "#.......#", "#########" } };
static const Icon ICON_REPEAT  = { 10, 7, { "......#...", ".#######..", "#.....#..#", "#........#", "#..#.....#",
                                            "..#######.", "...#......" } };
static const Icon ICON_SHUFFLE = { 10, 7, { "........#.", "##....####", "..#..#..#.", "...##.....", "..#..#..#.",
                                            "##....####", "........#." } };
static const Icon ICON_SPEAKER = { 10, 7, { "...#...#..", "..##....#.", "####..#..#", "####..#..#", "####..#..#",
                                            "..##....#.", "...#...#.." } };
static const Icon ICON_MUTED   = { 10, 7, { "...#......", "..##.#...#", "####..#.#.", "####...#..", "####..#.#.",
                                            "..##.#...#", "...#......" } };
static const Icon ICON_LIST  = { 9, 7, { "##.######", ".........", "##.######", ".........", "##.######", ".........", "##.######" } };
static const Icon ICON_EQ    = { 9, 7, { ".#..#..#.", ".#..#..#.", "###.#..#.", ".#.###.#.", ".#..#.###", ".#..#..#.", ".#..#..#." } };
static const Icon ICON_MIN   = { 5, 5, { ".....", ".....", ".....", ".....", "#####" } };
static const Icon ICON_CLOSE = { 5, 5, { "#...#", ".#.#.", "..#..", ".#.#.", "#...#" } };

static const uint8_t BAYER4[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };

static void gui_rect(int x, int y, int w, int h, uint32_t col) {
    int x0 = x > g_clip.x ? x : g_clip.x, x1 = x + w < g_clip.x + g_clip.w ? x + w : g_clip.x + g_clip.w;
    int y0 = y > g_clip.y ? y : g_clip.y, y1 = y + h < g_clip.y + g_clip.h ? y + h : g_clip.y + g_clip.h;
    for (int py = y0; py < y1; py++) {
        for (int px = x0; px < x1; px++) {
            g_fb[py * GUI_W + px] = col | 0xFF000000u; /* opaque; never-drawn pixels stay 0, transparent */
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
static const ButtonStyle BTN_LIT    = { 0x173A6E, 0x214C8C, C_CYAN, C_PANEL_LO, C_DIM };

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
    if (hint && gui_hover(r)) gui_small(r->x + r->w - 8 - SMALL_W(hint), r->y + 6, hint, st->hint);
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
 * Procedural pixel art in the wallpaper palette: the Earth (ordered-dithered), the
 * lunar ground and a radio dish (cel-shaded). Lucy's helmet is image data in pixel_art.h.
 * ------------------------------------------------------------------------- */

#define OPAQUE(c) (0xFF000000u | (uint32_t)(c))
#define EARTH_D   28
#define DISH_W    24
#define DISH_H    20
#define GROUND_W  ((PANEL_W - 8) / 2)
#define GROUND_H  12

/* Moonlit regolith and dish metal from highlight to shadow; Earth from night side to clouds */
static const uint32_t REGOLITH[6]   = { 0xDDE8FF, 0xA9B9DE, 0x7D8FC0, 0x56679C, 0x3A4778, 0x262F55 };
static const uint32_t METAL[5]      = { 0xF2F8FF, 0xC9D8F2, 0x95A9D6, 0x6177B0, 0x34427A };
static const uint32_t OCEAN_RAMP[4] = { 0x0A1230, 0x0B2995, 0x1562E9, 0x378BE4 };
static const uint32_t CLOUD_RAMP[4] = { 0x14245C, 0x5C9EE6, 0x9FD8F6, 0xE9F4FC };

static uint32_t g_dish[(DISH_W + 2) * (DISH_H + 2)];
static int g_dish_led_x, g_dish_led_y;   /* the dish's beacon, in sprite pixels */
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

/* Cel-shaded line between two points, one pixel wide */
static void art_line(uint32_t *spr, int w, int h, float x0, float y0, float x1, float y1, uint32_t c) {
    int steps = (int)(fmaxf(fabsf(x1 - x0), fabsf(y1 - y0)) * 2.0f) + 1;
    for (int i = 0; i <= steps; i++) {
        int x = (int)floorf(x0 + (x1 - x0) * i / steps), y = (int)floorf(y0 + (y1 - y0) * i / steps);
        if (x >= 0 && x < w && y >= 0 && y < h) spr[y * w + x] = OPAQUE(c);
    }
}

/* A small radio dish standing on the horizon, aimed up-left at the Earth: flat
 * metal shading, a back shell for depth, a feed arm with a beacon on its tip */
static void art_dish(void) {
    static uint32_t spr[DISH_W * DISH_H];
    memset(spr, 0, sizeof(spr));
    const float fx = -0.7071f, fy = -0.7071f; /* the dish's axis, pointing at the Earth */
    const float ux = 0.7071f, uy = -0.7071f;  /* along the rim: 45 degrees steps cleanly in pixels */
    const float cx = 11.0f, cy = 8.0f, a = 8.6f, b = 3.3f;

    /* Mount: a squat base on the ground and a post up to the back of the dish */
    for (int y = DISH_H - 3; y < DISH_H; y++)
        for (int x = 8; x < 19; x++)
            spr[y * DISH_W + x] = OPAQUE(y == DISH_H - 3 ? METAL[1] : x < 10 ? METAL[2] : METAL[3]);
    for (int y = 10; y < DISH_H - 3; y++) {
        spr[y * DISH_W + 13] = OPAQUE(METAL[2]);
        spr[y * DISH_W + 14] = OPAQUE(METAL[4]);
    }
    /* Back shell, then the bowl's inside, brightest where it faces the light */
    for (int pass = 0; pass < 2; pass++) {
        for (int y = 0; y < DISH_H; y++) {
            for (int x = 0; x < DISH_W; x++) {
                float px = x + 0.5f - cx, py = y + 0.5f - cy;
                float u = (px * ux + py * uy) / a, v = (px * fx + py * fy) / b;
                if (pass == 0) v += 0.6f;       /* the shell sits behind the rim */
                if (u * u + v * v > 1.0f) continue;
                float r = u * u + v * v;
                int c = (pass == 0) ? 4 : (r > 0.62f) ? ((u < 0.25f) ? 0 : 1) : (u + v * 0.4f < -0.2f) ? 1 : (u + v * 0.4f < 0.4f) ? 2 : 3;
                spr[y * DISH_W + x] = OPAQUE(METAL[c]);
            }
        }
    }
    /* Feed arm from the bowl's centre out along its axis, horn and beacon at the tip */
    float tx = cx + fx * 7.0f, ty = cy + fy * 7.0f;
    art_line(spr, DISH_W, DISH_H, cx, cy, tx, ty, METAL[4]);
    int hx = (int)tx, hy = (int)ty;
    spr[hy * DISH_W + hx] = OPAQUE(METAL[1]);
    spr[hy * DISH_W + hx + 1] = OPAQUE(METAL[3]);
    g_dish_led_x = hx;       /* the beacon blinks above the horn, drawn every frame */
    g_dish_led_y = hy - 1;
    spr[g_dish_led_y * DISH_W + g_dish_led_x] = OPAQUE(METAL[3]);
    art_outline(spr, DISH_W, DISH_H, g_dish);
}

/* Height of the horizon line at x, in art pixels from the strip's top */
static int ground_top(int x) {
    return (int)lroundf(4.2f + 1.3f * sinf(x * 0.027f + 1.3f) + 1.0f * sinf(x * 0.071f + 4.1f) + 0.6f * sinf(x * 0.163f + 0.7f));
}

/* The lunar horizon along the bottom of the panel: a rim-lit skyline over flat
 * shading bands, craters seen at a grazing angle, scattered pebbles */
static void art_ground(void) {
    memset(g_ground, 0, sizeof(g_ground));
    for (int x = 0; x < GROUND_W; x++) {
        int top = ground_top(x), falls = ground_top(x + 1) > ground_top(x - 1);
        for (int y = top; y < GROUND_H; y++) {
            int d = y - top;
            int c = (d == 0) ? (falls ? 1 : 0) : (d == 1) ? 1 : (d <= 3) ? 2 : (d <= 6) ? 3 : 4;
            if ((d == 2 || d == 4 || d == 7) && ((x + y) & 1)) c--; /* one checkered row per band edge */
            g_ground[y * GROUND_W + x] = OPAQUE(REGOLITH[c]);
        }
    }
    /* Craters: a dark bowl shaded under its far wall, the near lip bright */
    static const int CRATERS[6][2] = { { 28, 6 }, { 86, 3 }, { 140, 8 }, { 197, 4 }, { 252, 6 }, { 318, 3 } };
    for (int k = 0; k < 6; k++) {
        int cx = CRATERS[k][0], rx = CRATERS[k][1], ry = (rx > 4) ? 2 : 1;
        int cy = ground_top(cx) + 4 + rx / 3;
        for (int y = cy - ry - 1; y <= cy + ry + 1; y++) {
            for (int x = cx - rx - 2; x <= cx + rx + 2; x++) {
                if (x < 0 || x >= GROUND_W || y < 0 || y >= GROUND_H || y < ground_top(x) + 1) continue;
                float dx = x + 0.5f - cx, dy = y + 0.5f - cy, e = dx * dx / (rx * rx) + dy * dy / (ry * ry);
                int c = -1;
                if (e <= 1.0f) c = (dy < 0.0f) ? 5 : (dx > rx * 0.3f) ? 3 : 4;   /* shadow under the far wall */
                else if (e <= 2.2f && dy > 0.0f) c = (dx < rx * 0.6f) ? 0 : 1;  /* the near lip catches the light */
                if (c >= 0) g_ground[y * GROUND_W + x] = OPAQUE(REGOLITH[c]);
            }
        }
    }
    /* Pebbles: a lit pixel, a shaded one, and the shadow they cast */
    uint32_t seed = 5;
    for (int i = 0; i < GROUND_W / 14; i++) {
        seed = seed * 1664525u + 1013904223u;
        int px = 2 + (int)((seed >> 8) % (GROUND_W - 6));
        seed = seed * 1664525u + 1013904223u;
        int py = ground_top(px) + 3 + (int)((seed >> 8) % 6);
        if (py + 1 >= GROUND_H || g_ground[py * GROUND_W + px] != OPAQUE(REGOLITH[py - ground_top(px) <= 3 ? 2 : py - ground_top(px) <= 6 ? 3 : 4])) continue;
        g_ground[py * GROUND_W + px] = OPAQUE(REGOLITH[0]);
        g_ground[py * GROUND_W + px + 1] = OPAQUE(REGOLITH[3]);
        g_ground[(py + 1) * GROUND_W + px + 1] = OPAQUE(REGOLITH[5]);
    }
}

typedef struct { int16_t x, y; uint8_t phase, big; } GuiStar;

/* Spectrum smoothing shared by the full player and the bar: bars fall with
 * gravity, peak caps hang for a moment and then drop */
#define SPEC_SEGS 22
static float g_spec_bar[32], g_spec_peak[32];
static int g_spec_hold[32];

static void spectrum_update(const Mp3Decoder *dec) {
    for (int sb = 0; sb < 32; sb++) {
        float target = dec->subband_energy[sb] * SPEC_SEGS, *bar = &g_spec_bar[sb], *peak = &g_spec_peak[sb];
        *bar = (target > *bar) ? target : fmaxf(target, *bar - 0.8f);
        if (*bar >= *peak) { *peak = *bar; g_spec_hold[sb] = 10; }
        else if (g_spec_hold[sb] > 0) g_spec_hold[sb]--;
        else *peak = fmaxf(0.0f, *peak - 0.4f);
    }
}

static void fmt_time(char *out, size_t n, int sec) {
    if (sec >= 3600) snprintf(out, n, "%d:%02d:%02d", sec / 3600, sec / 60 % 60, sec % 60);
    else             snprintf(out, n, "%02d:%02d", sec / 60, sec % 60);
}

static void fmt_size(char *out, size_t n, double bytes) {
    if (bytes >= 1048576.0) snprintf(out, n, "%.1f MB", bytes / 1048576.0);
    else                    snprintf(out, n, "%.0f KB", bytes / 1024.0);
}

/* LED seek bar: segments lit up to the playhead, brightest just behind it. Under
 * the pointer a ghost playhead shows the time a click would jump to. */
static void gui_seekbar(const GuiRect *sk, float progress, int tot_sec) {
    int inset = (sk->h >= 20) ? 6 : 3;
    gui_rect(sk->x + 2, sk->y, sk->w - 4, sk->h, C_OUTLINE);
    gui_rect(sk->x, sk->y + 2, sk->w, sk->h - 4, C_OUTLINE);
    gui_rect(sk->x + 2, sk->y + 2, sk->w - 4, sk->h - 4, C_SCREEN);
    int head = (sk->x + 2 + (int)((sk->w - 4) * progress)) & ~1;
    for (int sx = sk->x + 7; sx + 4 <= sk->x + sk->w - 6; sx += 6) {
        int behind = head - sx;
        uint32_t col = (behind < 0) ? C_SEG_OFF : (behind < 18) ? C_ICE : (behind < 60) ? C_CYAN : C_BLUE;
        gui_rect(sx, sk->y + inset, 4, sk->h - 2 * inset, col);
    }
    if (gui_hover(sk)) {
        int mx = g_mouse_x & ~1, hs = (int)((long)tot_sec * (g_mouse_x - sk->x) / sk->w);
        char tip[16];
        fmt_time(tip, sizeof(tip), hs);
        int tip_w = SMALL_W(tip) + 8, tip_x = mx + 6, tip_y = (sk->h >= 20) ? sk->y + 5 : sk->y - 18;
        if (tip_x + tip_w > sk->x + sk->w - 4) tip_x = mx - 4 - tip_w;
        gui_rect(mx, sk->y + 2, 2, sk->h - 4, C_DIM);
        gui_rect(tip_x, tip_y, tip_w, 16, C_OUTLINE);
        gui_small(tip_x + 4, tip_y + 4, tip, C_WHITE);
    }
    gui_rect(head - 4, sk->y - 4, 8, sk->h + 8, C_OUTLINE);
    gui_rect(head - 2, sk->y - 2, 4, sk->h + 4, C_YELLOW);
    gui_rect(head - 2, sk->y - 2, 4, 2, C_YELLOW_HI);
}

/* Text that scrolls through a clip box when it does not fit, pausing at the start */
static void gui_marquee(int x, int y, int w, const char *text, uint32_t col, int scale, int split, unsigned tick) {
    int tw = TEXT_W(text, scale), span = tw + 64, scroll = 0;
    if (tw > w) {
        int t = (int)((tick * 2) % (unsigned)(span + 160));
        scroll = (t < 160) ? 0 : t - 160;
    }
    GuiRect saved = g_clip;
    g_clip = (GuiRect){ x, y - 4, w, 8 * scale + 8 };
    gui_text_glitch(x - scroll, y, text, col, scale, split);
    if (scroll) gui_text_glitch(x - scroll + span, y, text, col, scale, split);
    g_clip = saved;
}

/* Segmented choice button: yellow when selected */
static void gui_toggle(const GuiRect *r, const char *label, int selected) {
    int push = gui_button(r, selected ? &BTN_YELLOW : &BTN_DARK);
    gui_text(r->x + (r->w - TEXT_W(label, 1)) / 2 + push, r->y + (r->h - 8) / 2 + push, label,
             selected ? C_OUTLINE : C_ICE, 1);
}

/* A short notice (volume, modes) shown in place of the transport state for a moment */
static char g_osd[32];
static double g_osd_until;

static void osd_show(const char *text) {
    snprintf(g_osd, sizeof(g_osd), "%.*s", (int)sizeof(g_osd) - 1, text);
    g_osd_until = now_seconds() + 1.5;
}

static void set_volume(int v) {
    g_volume = (v < 0) ? 0 : (v > 100) ? 100 : v;
    g_muted = 0;
    char text[32];
    snprintf(text, sizeof(text), "VOLUME %d%%", g_volume);
    osd_show(text);
}

static void toggle_mute(void) {
    if (g_muted) set_volume(g_volume);
    else { g_muted = 1; osd_show("MUTED"); }
}

static void cycle_repeat(void) {
    static const char *const NAME[3] = { "REPEAT OFF", "REPEAT ALL", "REPEAT ONE" };
    g_repeat = (g_repeat + 1) % 3;
    osd_show(NAME[g_repeat]);
}

static void toggle_shuffle(void) {
    g_shuffle = !g_shuffle;
    osd_show(g_shuffle ? "SHUFFLE ON" : "SHUFFLE OFF");
}

/* The volume a click at window x on the wedge sets */
static int volume_at(int x) {
    int v = ((x - R_VOL.x - 6) * 100 + (R_VOL.w - 12) / 2) / (R_VOL.w - 12);
    return (v < 0) ? 0 : (v > 100) ? 100 : v;
}

/* Small label over a control, at the pointer */
static void gui_tip(const GuiRect *r, const char *text) {
    int w = SMALL_W(text) + 8, x = (g_mouse_x & ~1) - w / 2;
    if (x + w > PANEL_X + PANEL_W - 4) x = PANEL_X + PANEL_W - 4 - w;
    gui_rect(x, r->y - 20, w, 16, C_OUTLINE);
    gui_small(x + 4, r->y - 16, text, C_WHITE);
}

/* Beside the seek bar: repeat and shuffle, lit while on, then the speaker (mute)
 * and the volume as a rising wedge of LED bars */
static void gui_playback_modes(void) {
    static const char *const TIP[3] = { "REPEAT OFF  R", "REPEAT ALL  R", "REPEAT ONE  R" };
    /* The 20 x 14 icons sit centered; repeat one adds a "1" beside the loop */
    int push = gui_button(&R_REPEAT, g_repeat ? &BTN_LIT : &BTN_DARK);
    int one = (g_repeat == REPEAT_ONE) ? 6 : 0;
    gui_icon(&ICON_REPEAT, R_REPEAT.x + 10 - one + push, R_REPEAT.y + 6 + push, g_repeat ? C_CYAN : C_MUTED, 2);
    if (one) gui_text(R_REPEAT.x + 27 + push, R_REPEAT.y + 9 + push, "1", C_YELLOW, 1);
    push = gui_button(&R_SHUFFLE, g_shuffle ? &BTN_LIT : &BTN_DARK);
    gui_icon(&ICON_SHUFFLE, R_SHUFFLE.x + 5 + push, R_SHUFFLE.y + 6 + push, g_shuffle ? C_CYAN : C_MUTED, 2);
    push = gui_button(&R_MUTE, &BTN_DARK);
    gui_icon(g_muted ? &ICON_MUTED : &ICON_SPEAKER, R_MUTE.x + 5 + push, R_MUTE.y + 6 + push, g_muted ? C_PINK : C_ICE, 2);

    const GuiRect *r = &R_VOL;
    gui_rect(r->x + 2, r->y, r->w - 4, r->h, C_OUTLINE);
    gui_rect(r->x, r->y + 2, r->w, r->h - 4, C_OUTLINE);
    gui_rect(r->x + 2, r->y + 2, r->w - 4, r->h - 4, C_SCREEN);
    int lit = (g_volume * 15 + 50) / 100;
    for (int k = 0; k < 15; k++) {
        int bh = (4 + k * 12 / 14) & ~1;
        uint32_t col = (k >= lit) ? C_SEG_OFF : g_muted ? C_MUTED :
                       (k >= 12) ? C_PINK : (k >= 8) ? C_ICE : (k >= 4) ? C_CYAN : C_BLUE;
        gui_rect(r->x + 7 + k * 6, r->y + r->h - 5 - bh, 4, bh, col);
    }

    char tip[16];
    if (gui_hover(&R_REPEAT)) gui_tip(&R_REPEAT, TIP[g_repeat]);
    if (gui_hover(&R_SHUFFLE)) gui_tip(&R_SHUFFLE, g_shuffle ? "SHUFFLE ON  S" : "SHUFFLE OFF  S");
    if (gui_hover(&R_MUTE)) gui_tip(&R_MUTE, g_muted ? "UNMUTE" : "MUTE");
    if (gui_hover(r)) {
        snprintf(tip, sizeof(tip), "%d%%", volume_at(g_mouse_x));
        gui_rect(g_mouse_x & ~1, r->y + 2, 2, r->h - 4, C_DIM);
        gui_tip(r, tip);
    }
}

/* ============================================================================
 * COVER ART: JPEG & PNG DECODERS, REDRAWN AS PIXEL ART IN THE THEME'S PALETTE
 * ============================================================================ */

#define IMG_MAX_PIXELS (24 * 1024 * 1024)

/* ---- JPEG: baseline and progressive, Huffman coded, 8 bits per sample ---- */

typedef struct { uint8_t count[17], sym[256]; int maxcode[18], mincode[17], valptr[17], present; } JHuff;

typedef struct {
    int id, h, v, tq, td, ta, dc;
    int bw, bh;         /* size in blocks, padded out to whole MCUs */
    int16_t *coef;      /* bw * bh * 64 coefficients, natural order */
} JComp;

typedef struct {
    const uint8_t *p;
    size_t len, pos;
    uint32_t acc;
    int nacc, marker;   /* marker: entropy data ran into a marker (or the end) */
    uint16_t qt[4][64];
    JHuff dc[4], ac[4];
    JComp c[4];
    int nc, w, h, hmax, vmax, progressive, adobe, restart, eobrun;
} Jpeg;

static const uint8_t JPEG_ZIGZAG[64] = {
     0,  1,  8, 16,  9,  2,  3, 10, 17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63
};

static int jbit(Jpeg *j) {
    if (j->nacc == 0) {
        int byte = 0;
        if (!j->marker) {
            if (j->pos >= j->len) j->marker = 1;
            else {
                byte = j->p[j->pos++];
                if (byte == 0xFF) {
                    int next = (j->pos < j->len) ? j->p[j->pos] : 0xD9;
                    if (next == 0) j->pos++;            /* a stuffed FF */
                    else { j->pos--; j->marker = 1; byte = 0; }
                }
            }
        }
        j->acc = (uint32_t)byte;
        j->nacc = 8;
    }
    return (int)((j->acc >> --j->nacc) & 1);
}

static int jbits(Jpeg *j, int n) {
    int v = 0;
    while (n-- > 0) v = (v << 1) | jbit(j);
    return v;
}

/* n bits read as a signed value, the way JPEG stores magnitudes */
static int jextend(Jpeg *j, int n) {
    if (n == 0) return 0;
    int v = jbits(j, n);
    return (v < (1 << (n - 1))) ? v - (1 << n) + 1 : v;
}

static int jhuff(Jpeg *j, const JHuff *h) {
    int code = 0;
    for (int len = 1; len <= 16; len++) {
        code = (code << 1) | jbit(j);
        if (h->count[len] && code <= h->maxcode[len] && code >= h->mincode[len])
            return h->sym[h->valptr[len] + code - h->mincode[len]];
    }
    return 0;
}

static int jpeg_dht(Jpeg *j, const uint8_t *d, size_t n) {
    while (n >= 17) {
        int cls = d[0] >> 4, id = d[0] & 15, total = 0;
        if (cls > 1 || id > 3) return 0;
        JHuff *h = cls ? &j->ac[id] : &j->dc[id];
        memset(h, 0, sizeof(*h));
        for (int i = 1; i <= 16; i++) { h->count[i] = d[i]; total += d[i]; }
        if (total > 256 || n < (size_t)17 + total) return 0;
        memcpy(h->sym, d + 17, (size_t)total);
        int code = 0, k = 0;
        for (int i = 1; i <= 16; i++) {
            h->valptr[i] = k;
            h->mincode[i] = code;
            code += h->count[i];
            k += h->count[i];
            h->maxcode[i] = code - 1;
            code <<= 1;
        }
        h->present = 1;
        d += 17 + total;
        n -= (size_t)17 + total;
    }
    return 1;
}

static int jpeg_dqt(Jpeg *j, const uint8_t *d, size_t n) {
    while (n >= 1) {
        int wide = d[0] >> 4, id = d[0] & 15;
        size_t need = 1 + (wide ? 128 : 64);
        if (id > 3 || wide > 1 || n < need) return 0;
        for (int i = 0; i < 64; i++)
            j->qt[id][JPEG_ZIGZAG[i]] = wide ? (uint16_t)be16(d + 1 + i * 2) : d[1 + i];
        d += need;
        n -= need;
    }
    return 1;
}

static int jpeg_sof(Jpeg *j, const uint8_t *d, size_t n) {
    if (n < 6 || d[0] != 8) return 0;
    j->h = (int)be16(d + 1);
    j->w = (int)be16(d + 3);
    j->nc = d[5];
    if (j->w < 1 || j->h < 1 || (j->nc != 1 && j->nc != 3 && j->nc != 4) || n < (size_t)6 + j->nc * 3) return 0;
    if ((long)j->w * j->h > IMG_MAX_PIXELS) return 0;
    j->hmax = j->vmax = 1;
    for (int i = 0; i < j->nc; i++) {
        JComp *c = &j->c[i];
        c->id = d[6 + i * 3];
        c->h = d[7 + i * 3] >> 4;
        c->v = d[7 + i * 3] & 15;
        c->tq = d[8 + i * 3] & 3;
        if (c->h < 1 || c->h > 4 || c->v < 1 || c->v > 4) return 0;
        if (c->h > j->hmax) j->hmax = c->h;
        if (c->v > j->vmax) j->vmax = c->v;
    }
    int mw = (j->w + 8 * j->hmax - 1) / (8 * j->hmax), mh = (j->h + 8 * j->vmax - 1) / (8 * j->vmax);
    for (int i = 0; i < j->nc; i++) {
        JComp *c = &j->c[i];
        free(c->coef);
        c->bw = mw * c->h;
        c->bh = mh * c->v;
        c->coef = (int16_t *)calloc((size_t)c->bw * c->bh, 64 * sizeof(int16_t));
        if (!c->coef) return 0;
    }
    return 1;
}

/* Corrupt data must not run the DC predictor out of range */
static int jpeg_clamp_dc(int v) {
    return (v < -32768) ? -32768 : (v > 32767) ? 32767 : v;
}

static void jpeg_block_base(Jpeg *j, JComp *c, int16_t *b) {
    int t = jhuff(j, &j->dc[c->td]);
    c->dc = jpeg_clamp_dc(c->dc + jextend(j, t & 15));
    b[0] = (int16_t)c->dc;
    for (int k = 1; k < 64; k++) {
        int rs = jhuff(j, &j->ac[c->ta]), r = rs >> 4, s = rs & 15;
        if (s == 0) {
            if (r != 15) break;
            k += 15;
            continue;
        }
        k += r;
        if (k > 63) break;
        b[JPEG_ZIGZAG[k]] = (int16_t)jextend(j, s);
    }
}

static void jpeg_block_prog(Jpeg *j, JComp *c, int16_t *b, int ss, int se, int ah, int al) {
    if (ss == 0) {
        if (ah == 0) {
            int t = jhuff(j, &j->dc[c->td]);
            c->dc = jpeg_clamp_dc(c->dc + jextend(j, t & 15));
            b[0] = (int16_t)(c->dc * (1 << al));
        } else if (jbit(j)) {
            b[0] |= (int16_t)(1 << al);
        }
        return;
    }
    const JHuff *ac = &j->ac[c->ta];
    if (ah == 0) {
        if (j->eobrun > 0) { j->eobrun--; return; }
        for (int k = ss; k <= se; k++) {
            int rs = jhuff(j, ac), r = rs >> 4, s = rs & 15;
            if (s == 0) {
                if (r < 15) {
                    j->eobrun = (1 << r) - 1 + (r ? jbits(j, r) : 0);
                    break;
                }
                k += 15;
                continue;
            }
            k += r;
            if (k > 63) break;
            b[JPEG_ZIGZAG[k]] = (int16_t)(jextend(j, s) * (1 << al));
        }
        return;
    }
    /* Refinement: one more bit for coefficients already seen, plus newly nonzero ones */
    int p1 = 1 << al, m1 = -(1 << al), k = ss;
    if (j->eobrun == 0) {
        for (; k <= se; k++) {
            int rs = jhuff(j, ac), r = rs >> 4, s = rs & 15, val = 0;
            if (s == 0) {
                if (r < 15) {
                    j->eobrun = (1 << r) + (r ? jbits(j, r) : 0);
                    break;
                }
            } else {
                val = jbit(j) ? p1 : m1;
            }
            for (; k <= se; k++) {
                int16_t *q = &b[JPEG_ZIGZAG[k]];
                if (*q) {
                    if (jbit(j) && !(*q & p1)) *q = (int16_t)(*q + (*q >= 0 ? p1 : m1));
                } else {
                    if (r == 0) {
                        if (val) *q = (int16_t)val;
                        break;
                    }
                    r--;
                }
            }
        }
    }
    if (j->eobrun > 0) {
        for (; k <= se; k++) {
            int16_t *q = &b[JPEG_ZIGZAG[k]];
            if (*q && jbit(j) && !(*q & p1)) *q = (int16_t)(*q + (*q >= 0 ? p1 : m1));
        }
        j->eobrun--;
    }
}

/* One scan. On a marker at a restart point the decoder resynchronises; a marker
 * anywhere else means the data ended early, and the rest of the scan stays zero. */
static int jpeg_scan(Jpeg *j, const uint8_t *d, size_t n) {
    if (n < 1) return 0;
    int ns = d[0];
    if (ns < 1 || ns > 4 || n < (size_t)4 + ns * 2) return 0;
    JComp *sc[4];
    for (int i = 0; i < ns; i++) {
        sc[i] = NULL;
        for (int k = 0; k < j->nc; k++)
            if (j->c[k].id == d[1 + i * 2]) sc[i] = &j->c[k];
        if (!sc[i]) return 0;
        sc[i]->td = (d[2 + i * 2] >> 4) & 3;
        sc[i]->ta = d[2 + i * 2] & 3;
    }
    int ss = d[1 + ns * 2], se = d[2 + ns * 2], ah = d[3 + ns * 2] >> 4, al = d[3 + ns * 2] & 15;
    if (!j->progressive) { ss = 0; se = 63; ah = al = 0; }
    if (ss > se || se > 63 || al > 13 || (ss > 0 && ns != 1)) return 0;
    for (int i = 0; i < ns; i++) {
        if ((ss == 0 && ah == 0 && !j->dc[sc[i]->td].present) || (se > 0 && !j->ac[sc[i]->ta].present)) return 0;
        sc[i]->dc = 0;
    }
    j->nacc = 0;
    j->marker = 0;
    j->eobrun = 0;
    int mw, mh;
    if (ns == 1) { /* not interleaved: the component's own blocks, without MCU padding */
        JComp *c = sc[0];
        mw = (((j->w * c->h + j->hmax - 1) / j->hmax) + 7) / 8;
        mh = (((j->h * c->v + j->vmax - 1) / j->vmax) + 7) / 8;
    } else {
        mw = (j->w + 8 * j->hmax - 1) / (8 * j->hmax);
        mh = (j->h + 8 * j->vmax - 1) / (8 * j->vmax);
    }
    int until_restart = j->restart;
    for (int my = 0; my < mh; my++) {
        for (int mx = 0; mx < mw; mx++) {
            if (j->marker && !j->restart) return 1;
            for (int i = 0; i < ns; i++) {
                JComp *c = sc[i];
                int hn = (ns == 1) ? 1 : c->h, vn = (ns == 1) ? 1 : c->v;
                for (int v = 0; v < vn; v++) {
                    for (int h = 0; h < hn; h++) {
                        int16_t *b = c->coef + ((size_t)(my * vn + v) * c->bw + (size_t)(mx * hn + h)) * 64;
                        if (j->progressive) jpeg_block_prog(j, c, b, ss, se, ah, al);
                        else                jpeg_block_base(j, c, b);
                    }
                }
            }
            if (j->restart && --until_restart == 0) {
                until_restart = j->restart;
                j->nacc = 0;
                j->marker = 0;
                j->eobrun = 0;
                for (int i = 0; i < ns; i++) sc[i]->dc = 0;
                /* step over the RSTn marker, if that is what comes next */
                size_t q = j->pos;
                while (q + 1 < j->len && !(j->p[q] == 0xFF && j->p[q + 1] != 0 && j->p[q + 1] != 0xFF)) q++;
                if (q + 1 < j->len && j->p[q + 1] >= 0xD0 && j->p[q + 1] <= 0xD7) j->pos = q + 2;
                else { j->pos = q; j->marker = 1; }
            }
        }
    }
    return 1;
}

static uint8_t clamp8(float v) {
    int i = (int)lrintf(v);
    return (uint8_t)(i < 0 ? 0 : i > 255 ? 255 : i);
}

/* Inverse DCT of one block (the AAN floating point factorization) to 8 x 8 samples */
static void jpeg_idct(const int16_t *b, const uint16_t *qt, uint8_t *out, size_t stride) {
    static const float AAN[8] = { 1.0f, 1.387039845f, 1.306562965f, 1.175875602f, 1.0f, 0.785694958f, 0.541196100f, 0.275899379f };
    float w[64];
    int any = 0;
    for (int i = 1; i < 64; i++) any |= b[i];
    if (!any) {
        uint8_t v = clamp8((float)(b[0] * qt[0]) / 8.0f + 128.0f);
        for (int y = 0; y < 8; y++) memset(out + (size_t)y * stride, v, 8);
        return;
    }
    for (int i = 0; i < 64; i++) w[i] = (float)(b[i] * qt[i]) * AAN[i >> 3] * AAN[i & 7] / 8.0f;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < 8; i++) {
            float *s = pass ? &w[i * 8] : &w[i];
            int st = pass ? 1 : 8;
            float t0 = s[0], t1 = s[2 * st], t2 = s[4 * st], t3 = s[6 * st];
            float t10 = t0 + t2, t11 = t0 - t2, t13 = t1 + t3, t12 = (t1 - t3) * 1.414213562f - t13;
            t0 = t10 + t13; t3 = t10 - t13; t1 = t11 + t12; t2 = t11 - t12;
            float t4 = s[st], t5 = s[3 * st], t6 = s[5 * st], t7 = s[7 * st];
            float z13 = t6 + t5, z10 = t6 - t5, z11 = t4 + t7, z12 = t4 - t7;
            t7 = z11 + z13;
            float t21 = (z11 - z13) * 1.414213562f, z5 = (z10 + z12) * 1.847759065f;
            float t20 = z5 - z12 * 1.082392200f, t22 = z5 - z10 * 2.613125930f;
            t6 = t22 - t7; t5 = t21 - t6; t4 = t20 - t5;
            s[0] = t0 + t7; s[7 * st] = t0 - t7; s[st] = t1 + t6; s[6 * st] = t1 - t6;
            s[2 * st] = t2 + t5; s[5 * st] = t2 - t5; s[3 * st] = t3 + t4; s[4 * st] = t3 - t4;
        }
    }
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) out[(size_t)y * stride + x] = clamp8(w[y * 8 + x] + 128.0f);
}

/* Decode to w * h RGB triples, or NULL */
static uint8_t *jpeg_decode(const uint8_t *p, size_t len, int *out_w, int *out_h) {
    Jpeg *j = (Jpeg *)calloc(1, sizeof(Jpeg));
    uint8_t *rgb = NULL, *plane[4] = { NULL, NULL, NULL, NULL };
    if (!j) return NULL;
    j->p = p;
    j->len = len;
    j->adobe = -1;
    size_t pos = 2;
    int have_sof = 0, scans = 0, good = 0;
    if (len < 4 || p[0] != 0xFF || p[1] != 0xD8) goto done;
    while (pos + 2 <= len) {
        if (p[pos] != 0xFF) { pos++; continue; }
        int m = p[pos + 1];
        if (m == 0xFF) { pos++; continue; }
        pos += 2;
        if (m == 0xD9) break;
        if (m == 0 || (m >= 0xD0 && m <= 0xD8) || m == 0x01) continue;
        if (pos + 2 > len) break;
        size_t seg = be16(p + pos);
        if (seg < 2 || seg > len - pos) break;
        const uint8_t *d = p + pos + 2;
        size_t n = seg - 2;
        pos += seg;
        if (m == 0xC0 || m == 0xC1 || m == 0xC2) {
            if (have_sof || !jpeg_sof(j, d, n)) goto done;
            have_sof = 1;
            j->progressive = (m == 0xC2);
        } else if (m == 0xC3 || (m >= 0xC5 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC)) {
            goto done; /* lossless, hierarchical or arithmetic coding */
        } else if (m == 0xC4) {
            if (!jpeg_dht(j, d, n)) goto done;
        } else if (m == 0xDB) {
            if (!jpeg_dqt(j, d, n)) goto done;
        } else if (m == 0xDD) {
            if (n >= 2) j->restart = (int)be16(d);
        } else if (m == 0xEE) {
            if (n >= 12 && !memcmp(d, "Adobe", 5)) j->adobe = d[11];
        } else if (m == 0xDA) {
            j->pos = pos; /* the entropy-coded data follows the scan header */
            if (!have_sof || ++scans > 64 || !jpeg_scan(j, d, n)) goto done;
            pos = j->pos;
        }
    }
    if (!have_sof || !scans) goto done;
    for (int i = 0; i < j->nc; i++) {
        JComp *c = &j->c[i];
        plane[i] = (uint8_t *)malloc((size_t)c->bw * c->bh * 64);
        if (!plane[i]) goto done;
        for (int y = 0; y < c->bh; y++)
            for (int x = 0; x < c->bw; x++)
                jpeg_idct(c->coef + ((size_t)y * c->bw + x) * 64, j->qt[c->tq],
                          plane[i] + (size_t)y * 8 * c->bw * 8 + (size_t)x * 8, (size_t)c->bw * 8);
    }
    rgb = (uint8_t *)malloc((size_t)j->w * j->h * 3);
    if (!rgb) goto done;
    int ycc = (j->nc == 3 && j->adobe != 0) || (j->nc == 4 && j->adobe == 2);
    for (int y = 0; y < j->h; y++) {
        uint8_t *o = rgb + (size_t)y * j->w * 3;
        for (int x = 0; x < j->w; x++, o += 3) {
            float v[4];
            for (int i = 0; i < j->nc; i++) {
                const JComp *c = &j->c[i];
                v[i] = plane[i][(size_t)(y * c->v / j->vmax) * c->bw * 8 + (size_t)(x * c->h / j->hmax)];
            }
            if (j->nc == 1) { o[0] = o[1] = o[2] = (uint8_t)v[0]; continue; }
            float r = v[0], g = v[1], b = v[2];
            if (ycc) {
                float cb = v[1] - 128.0f, cr = v[2] - 128.0f;
                r = v[0] + 1.402f * cr;
                g = v[0] - 0.344136f * cb - 0.714136f * cr;
                b = v[0] + 1.772f * cb;
            }
            if (j->nc == 4) { /* Adobe stores CMYK inverted, so these already read as light */
                float k = v[3] / 255.0f;
                r *= k;
                g *= k;
                b *= k;
            }
            o[0] = clamp8(r); o[1] = clamp8(g); o[2] = clamp8(b);
        }
    }
    *out_w = j->w;
    *out_h = j->h;
    good = 1;
done:
    for (int i = 0; i < 4; i++) { free(plane[i]); free(j->c[i].coef); }
    free(j);
    if (!good) { free(rgb); return NULL; }
    return rgb;
}

/* ---- PNG: inflate, the five filters, every color type, Adam7 ---- */

typedef struct { const uint8_t *in; size_t in_len, in_pos; uint32_t acc; int nacc; uint8_t *out; size_t out_len, out_pos; int fail; } Inflate;
typedef struct { uint16_t count[16], sym[320]; } InfHuff;

static int inf_bits(Inflate *z, int n) {
    uint32_t v = z->acc;
    while (z->nacc < n) {
        if (z->in_pos >= z->in_len) { z->fail = 1; return 0; }
        v |= (uint32_t)z->in[z->in_pos++] << z->nacc;
        z->nacc += 8;
    }
    z->acc = (n >= 32) ? 0 : v >> n;
    z->nacc -= n;
    return (int)(v & ((1u << n) - 1));
}

static int inf_build(InfHuff *h, const uint8_t *lens, int n) {
    int offs[16], left = 1;
    memset(h->count, 0, sizeof(h->count));
    for (int i = 0; i < n; i++) h->count[lens[i]]++;
    for (int i = 1; i < 16; i++) {
        left = left * 2 - h->count[i];
        if (left < 0) return 0;
    }
    offs[1] = 0;
    for (int i = 1; i < 15; i++) offs[i + 1] = offs[i] + h->count[i];
    for (int i = 0; i < n; i++)
        if (lens[i]) h->sym[offs[lens[i]]++] = (uint16_t)i;
    return 1;
}

static int inf_sym(Inflate *z, const InfHuff *h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
        code |= inf_bits(z, 1);
        if (z->fail) return -1;
        int c = h->count[len];
        if (code - c < first) return h->sym[index + (code - first)];
        index += c;
        first = (first + c) * 2;
        code *= 2;
    }
    z->fail = 1;
    return -1;
}

static int inf_codes(Inflate *z, const InfHuff *lit, const InfHuff *dist) {
    static const uint16_t LB[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
    static const uint8_t LE[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
    static const uint16_t DB[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
    static const uint8_t DE[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
    for (;;) {
        int s = inf_sym(z, lit);
        if (s < 0) return 0;
        if (s < 256) {
            if (z->out_pos >= z->out_len) return 0;
            z->out[z->out_pos++] = (uint8_t)s;
        } else if (s == 256) {
            return 1;
        } else {
            s -= 257;
            if (s >= 29) return 0;
            int n = LB[s] + inf_bits(z, LE[s]);
            int ds = inf_sym(z, dist);
            if (ds < 0 || ds >= 30) return 0;
            size_t d = (size_t)DB[ds] + (size_t)inf_bits(z, DE[ds]);
            if (z->fail || d > z->out_pos || (size_t)n > z->out_len - z->out_pos) return 0;
            for (int i = 0; i < n; i++, z->out_pos++) z->out[z->out_pos] = z->out[z->out_pos - d];
        }
    }
}

/* zlib stream into out; returns the bytes written, 0 on failure */
static size_t inflate_zlib(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_len) {
    if (in_len < 2 || (in[0] & 15) != 8 || (in[1] & 32) || (in[0] * 256 + in[1]) % 31) return 0;
    Inflate z = { in, in_len, 2, 0, 0, out, out_len, 0, 0 };
    static const uint8_t ORDER[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
    InfHuff *lit = (InfHuff *)malloc(sizeof(InfHuff)), *dist = (InfHuff *)malloc(sizeof(InfHuff));
    size_t result = 0;
    if (!lit || !dist) goto done;
    for (int last = 0; !last; ) {
        last = inf_bits(&z, 1);
        int type = inf_bits(&z, 2);
        if (z.fail) goto done;
        if (type == 0) {
            z.acc = 0;
            z.nacc = 0;
            if (z.in_pos + 4 > in_len) goto done;
            size_t n = le16(in + z.in_pos);
            z.in_pos += 4;
            if (n > in_len - z.in_pos || n > out_len - z.out_pos) goto done;
            memcpy(out + z.out_pos, in + z.in_pos, n);
            z.in_pos += n;
            z.out_pos += n;
        } else if (type == 1) {
            uint8_t lens[320];
            for (int i = 0; i < 288; i++) lens[i] = (i < 144) ? 8 : (i < 256) ? 9 : (i < 280) ? 7 : 8;
            if (!inf_build(lit, lens, 288)) goto done;
            for (int i = 0; i < 30; i++) lens[i] = 5;
            if (!inf_build(dist, lens, 30) || !inf_codes(&z, lit, dist)) goto done;
        } else if (type == 2) {
            uint8_t lens[320];
            int nlen = inf_bits(&z, 5) + 257, ndist = inf_bits(&z, 5) + 1, ncode = inf_bits(&z, 4) + 4;
            if (z.fail || nlen > 286 || ndist > 30) goto done;
            memset(lens, 0, sizeof(lens));
            for (int i = 0; i < ncode; i++) lens[ORDER[i]] = (uint8_t)inf_bits(&z, 3);
            if (z.fail || !inf_build(lit, lens, 19)) goto done;
            uint8_t all[320];
            for (int i = 0; i < nlen + ndist; ) {
                int s = inf_sym(&z, lit); /* for now, lit holds the code-length code */
                if (s < 0) goto done;
                if (s < 16) { all[i++] = (uint8_t)s; continue; }
                int rep, val = 0;
                if (s == 16) {
                    if (i == 0) goto done;
                    val = all[i - 1];
                    rep = 3 + inf_bits(&z, 2);
                } else {
                    rep = (s == 17) ? 3 + inf_bits(&z, 3) : 11 + inf_bits(&z, 7);
                }
                if (z.fail || i + rep > nlen + ndist) goto done;
                while (rep-- > 0) all[i++] = (uint8_t)val;
            }
            if (!inf_build(dist, all + nlen, ndist) || !inf_build(lit, all, nlen) || !inf_codes(&z, lit, dist)) goto done;
        } else {
            goto done;
        }
    }
    result = z.out_pos;
done:
    free(lit);
    free(dist);
    return result;
}

static uint8_t png_paeth(int a, int b, int c) {
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return (uint8_t)((pa <= pb && pa <= pc) ? a : (pb <= pc) ? b : c);
}

/* Undo the filters of one w x h pass at raw; returns the bytes it used, 0 if bad */
static size_t png_unfilter(uint8_t *raw, size_t avail, int row_bytes, int h, int bpp) {
    size_t need = ((size_t)row_bytes + 1) * h;
    if (need > avail) return 0;
    for (int y = 0; y < h; y++) {
        uint8_t *line = raw + (size_t)y * (row_bytes + 1), *cur = line + 1;
        const uint8_t *up = y ? cur - row_bytes - 1 : NULL;
        int f = line[0];
        for (int x = 0; x < row_bytes; x++) {
            int a = (x >= bpp) ? cur[x - bpp] : 0, b = up ? up[x] : 0, c = (up && x >= bpp) ? up[x - bpp] : 0;
            if (f == 1) cur[x] = (uint8_t)(cur[x] + a);
            else if (f == 2) cur[x] = (uint8_t)(cur[x] + b);
            else if (f == 3) cur[x] = (uint8_t)(cur[x] + (a + b) / 2);
            else if (f == 4) cur[x] = (uint8_t)(cur[x] + png_paeth(a, b, c));
            else if (f != 0) return 0;
        }
    }
    return need;
}

/* Sample k of a row, scaled to 8 bits (palette indices are left as they are) */
static int png_sample(const uint8_t *row, int k, int depth, int indexed) {
    if (depth == 8) return row[k];
    if (depth == 16) return row[k * 2];
    int bits = (row[k * depth / 8] >> (8 - depth - (k * depth) % 8)) & ((1 << depth) - 1);
    return indexed ? bits : bits * 255 / ((1 << depth) - 1);
}

/* Decode to w * h RGB triples over the dark screen color, or NULL */
static uint8_t *png_decode(const uint8_t *p, size_t len, int *out_w, int *out_h) {
    static const uint8_t SIG[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
    static const uint8_t PX[7] = { 0, 4, 0, 2, 0, 1, 0 }, PY[7] = { 0, 0, 4, 0, 2, 0, 1 };
    static const uint8_t DX[7] = { 8, 8, 4, 4, 2, 2, 1 }, DY[7] = { 8, 8, 8, 4, 4, 2, 2 };
    if (len < 33 || memcmp(p, SIG, 8)) return NULL;
    int w = 0, h = 0, depth = 0, ctype = 0, interlace = 0, n_pal = 0, n_trns = 0;
    const uint8_t *pal = NULL, *trns = NULL;
    uint8_t *idat = NULL, *raw = NULL, *rgb = NULL;
    size_t idat_len = 0, pos = 8;
    int have_hdr = 0;
    while (pos + 12 <= len) {
        size_t n = be32(p + pos);
        const uint8_t *type = p + pos + 4, *d = p + pos + 8;
        if (n > len - pos - 12) break;
        if (!memcmp(type, "IHDR", 4) && n >= 13) {
            w = (int)be32(d);
            h = (int)be32(d + 4);
            depth = d[8];
            ctype = d[9];
            interlace = d[12];
            have_hdr = 1;
        } else if (!memcmp(type, "PLTE", 4)) {
            pal = d;
            n_pal = (int)(n / 3);
        } else if (!memcmp(type, "tRNS", 4)) {
            trns = d;
            n_trns = (int)n;
        } else if (!memcmp(type, "IDAT", 4)) {
            uint8_t *grown = (uint8_t *)realloc(idat, idat_len + n + 1);
            if (!grown) goto fail;
            idat = grown;
            memcpy(idat + idat_len, d, n);
            idat_len += n;
        } else if (!memcmp(type, "IEND", 4)) {
            break;
        }
        pos += n + 12;
    }
    int chans = (ctype == 0 || ctype == 3) ? 1 : (ctype == 2) ? 3 : (ctype == 4) ? 2 : (ctype == 6) ? 4 : 0;
    if (!have_hdr || !chans || !idat || interlace > 1 || w < 1 || h < 1 || (long)w * h > IMG_MAX_PIXELS) goto fail;
    if (depth != 1 && depth != 2 && depth != 4 && depth != 8 && depth != 16) goto fail;
    if ((ctype == 3 && (depth > 8 || !pal)) || ((ctype == 2 || ctype == 4 || ctype == 6) && depth < 8)) goto fail;
    int bits = chans * depth, bpp = (bits + 7) / 8;
    /* The raw size of all passes */
    size_t raw_len = 0;
    for (int ps = 0; ps < (interlace ? 7 : 1); ps++) {
        int pw = interlace ? (w - PX[ps] + DX[ps] - 1) / DX[ps] : w, ph = interlace ? (h - PY[ps] + DY[ps] - 1) / DY[ps] : h;
        if (pw > 0 && ph > 0) raw_len += ((size_t)(pw * (size_t)bits + 7) / 8 + 1) * ph;
    }
    raw = (uint8_t *)malloc(raw_len);
    rgb = (uint8_t *)malloc((size_t)w * h * 3);
    if (!raw || !rgb || inflate_zlib(idat, idat_len, raw, raw_len) != raw_len) goto fail;
    size_t at = 0;
    for (int ps = 0; ps < (interlace ? 7 : 1); ps++) {
        int x0 = interlace ? PX[ps] : 0, y0 = interlace ? PY[ps] : 0, dx = interlace ? DX[ps] : 1, dy = interlace ? DY[ps] : 1;
        int pw = (w - x0 + dx - 1) / dx, ph = (h - y0 + dy - 1) / dy;
        if (pw <= 0 || ph <= 0) continue;
        int row_bytes = (int)(((size_t)pw * bits + 7) / 8);
        size_t used = png_unfilter(raw + at, raw_len - at, row_bytes, ph, bpp);
        if (!used) goto fail;
        for (int y = 0; y < ph; y++) {
            const uint8_t *row = raw + at + (size_t)y * (row_bytes + 1) + 1;
            for (int x = 0; x < pw; x++) {
                int v[4] = { 0, 0, 0, 255 };
                int k = x * chans;
                if (ctype == 3) {
                    int i = png_sample(row, x, depth, 1);
                    if (i < n_pal) { v[0] = pal[i * 3]; v[1] = pal[i * 3 + 1]; v[2] = pal[i * 3 + 2]; }
                    if (trns && i < n_trns) v[3] = trns[i];
                } else if (ctype == 0 || ctype == 4) {
                    v[0] = v[1] = v[2] = png_sample(row, k, depth, 0);
                    if (ctype == 4) v[3] = png_sample(row, k + 1, depth, 0);
                } else {
                    for (int c = 0; c < 3; c++) v[c] = png_sample(row, k + c, depth, 0);
                    if (ctype == 6) v[3] = png_sample(row, k + 3, depth, 0);
                }
                static const int BG[3] = { (C_SCREEN >> 16) & 255, (C_SCREEN >> 8) & 255, C_SCREEN & 255 };
                uint8_t *o = rgb + ((size_t)(y0 + y * dy) * w + (size_t)(x0 + x * dx)) * 3;
                for (int c = 0; c < 3; c++) o[c] = (uint8_t)((v[c] * v[3] + BG[c] * (255 - v[3])) / 255);
            }
        }
        at += used;
    }
    free(idat);
    free(raw);
    *out_w = w;
    *out_h = h;
    return rgb;
fail:
    free(idat);
    free(raw);
    free(rgb);
    return NULL;
}

/* ---- The picture in the window ---- */

#define ART_THUMB 34   /* drawn 2x in the header */
#define ART_BIG   68   /* drawn 2x beside the track details */

static struct {
    int ok, show_big;
    uint64_t hash;                        /* of the image file, to skip one seen just before */
    uint32_t thumb[ART_THUMB * ART_THUMB];
    uint32_t big[ART_BIG * ART_BIG];
    char file[1100];                      /* the image as a file, for the desktop */
    int file_is_temp;
} g_albumart;

/* The theme's colors first; then a few neutrals and warm tones, so a cover keeps
 * its shapes and is still recognisably itself */
static const uint32_t ART_PALETTE[] = {
    C_SHADOW, C_VOID, C_PANEL, 0x101B48, C_SKY, 0x1F3676, C_BLUE_LO, C_PANEL_HI, C_RIM_LO, C_BLUE,
    C_MUTED, C_DIM, C_CYAN, C_RIM, C_ICE, C_WHITE,
    C_YELLOW_LO, C_YELLOW, C_YELLOW_HI, C_RED_LO, C_RED, C_PINK, 0xFFB6D0, C_LIME, 0x6E8E2C,
    0x241C2C, 0x4A3644, 0x7C5A5E, 0xB4887A, 0xE6C4A8, 0xC8642C, 0x38564C, 0x707C88, 0xB0B8C0
};
#define ART_COLORS ((int)(sizeof(ART_PALETTE) / sizeof(ART_PALETTE[0])))

/* The nearest palette color, weighing green most as the eye does */
static uint32_t art_nearest(int r, int g, int b) {
    long best = LONG_MAX;
    uint32_t pick = C_VOID;
    for (int i = 0; i < ART_COLORS; i++) {
        uint32_t c = ART_PALETTE[i];
        int dr = r - (int)(c >> 16 & 255), dg = g - (int)(c >> 8 & 255), db = b - (int)(c & 255);
        long d = 3L * dr * dr + 5L * dg * dg + 2L * db * db;
        if (d < best) { best = d; pick = c; }
    }
    return pick | 0xFF000000u;
}

/* Boil the middle square of the image down to n x n pixels: average, push the
 * contrast and color up so it survives the small size, then snap to the palette */
static void art_pixelate(const uint8_t *rgb, int w, int h, int n, uint32_t *out) {
    int side = (w < h) ? w : h, ox = (w - side) / 2, oy = (h - side) / 2;
    for (int y = 0; y < n; y++) {
        int y0 = oy + y * side / n, y1 = oy + (y + 1) * side / n;
        if (y1 <= y0) y1 = y0 + 1;
        for (int x = 0; x < n; x++) {
            int x0 = ox + x * side / n, x1 = ox + (x + 1) * side / n;
            if (x1 <= x0) x1 = x0 + 1;
            long sum[3] = { 0, 0, 0 }, count = 0;
            for (int py = y0; py < y1; py++) {
                const uint8_t *row = rgb + ((size_t)py * w + x0) * 3;
                for (int px = x0; px < x1; px++, row += 3, count++) {
                    sum[0] += row[0];
                    sum[1] += row[1];
                    sum[2] += row[2];
                }
            }
            float r = (float)sum[0] / (float)count, g = (float)sum[1] / (float)count, b = (float)sum[2] / (float)count;
            float luma = 0.299f * r + 0.587f * g + 0.114f * b;
            r = luma + (r - luma) * 1.25f;
            g = luma + (g - luma) * 1.25f;
            b = luma + (b - luma) * 1.25f;
            r = (r - 128.0f) * 1.1f + 128.0f;
            g = (g - 128.0f) * 1.1f + 128.0f;
            b = (b - 128.0f) * 1.1f + 128.0f;
            out[y * n + x] = art_nearest(clamp8(r), clamp8(g), clamp8(b));
        }
    }
}

/* Decode an image file's bytes (JPEG or PNG, told apart by content) for the window */
static int art_set_image(const uint8_t *data, size_t len) {
    int w = 0, h = 0;
    uint8_t *rgb = jpeg_decode(data, len, &w, &h);
    if (!rgb) rgb = png_decode(data, len, &w, &h);
    if (!rgb) return 0;
    art_pixelate(rgb, w, h, ART_THUMB, g_albumart.thumb);
    art_pixelate(rgb, w, h, ART_BIG, g_albumart.big);
    free(rgb);
    return 1;
}

/* A picture beside the track when it has none of its own: read it whole, or NULL */
static uint8_t *art_folder_image(const char *track_path, size_t *len, char *found, size_t found_max) {
    static const char *const NAMES[] = { "cover", "folder", "front", "album", "albumart" };
    const char *slash = strrchr(track_path, '/');
    char dir[1024];
    snprintf(dir, sizeof(dir), "%.*s", slash ? (int)(slash - track_path) : 1, slash ? track_path : ".");
    DIR *d = opendir(dir);
    if (!d) return NULL;
    char best[256] = "";
    int best_rank = 99;
    struct dirent *e;
    while ((e = readdir(d))) {
        const char *dot = strrchr(e->d_name, '.');
        if (!dot || (strcasecmp(dot, ".jpg") && strcasecmp(dot, ".jpeg") && strcasecmp(dot, ".png"))) continue;
        size_t stem = (size_t)(dot - e->d_name);
        for (int i = 0; i < 5 && i < best_rank; i++)
            if (strlen(NAMES[i]) == stem && !strncasecmp(e->d_name, NAMES[i], stem)) {
                best_rank = i;
                snprintf(best, sizeof(best), "%s", e->d_name);
            }
    }
    closedir(d);
    if (!best[0]) return NULL;
    snprintf(found, found_max, "%s/%s", dir, best);
    FILE *f = fopen(found, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *data = (size > 0 && size <= 64L * 1024 * 1024) ? (uint8_t *)malloc((size_t)size) : NULL;
    if (data && fread(data, 1, (size_t)size, f) != (size_t)size) { free(data); data = NULL; }
    fclose(f);
    *len = data ? (size_t)size : 0;
    return data;
}

/* ============================================================================
 * THE PLAYLIST AND ITS PANEL
 * ============================================================================ */

typedef struct {
    char *path;
    char label[100];   /* the file name, then "ARTIST - TITLE" once the tags are read */
    int secs;          /* -1 until known */
    uint8_t probed;    /* the file has been looked into for tags and length */
    uint8_t bad;       /* it would not load: playback steps over it */
} PlItem;

static struct {
    PlItem *it;
    int n, cap;
    int cur, gap;      /* the playing item; -1 once it was removed, with gap where it stood */
    int *order;        /* shuffle: every index in a random order, walked from pos */
    int order_n, pos;
    int scroll;
} g_pl = { .cur = -1 };

static int g_pl_open;  /* the panel is showing */
static uint32_t g_rng;
static int engine_jump(int idx, int dir);

static uint32_t pl_random(void) {
    if (!g_rng) g_rng = (uint32_t)time(NULL) * 2654435761u | 1u;
    g_rng ^= g_rng << 13; /* xorshift */
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

static void pl_clear(void) {
    for (int i = 0; i < g_pl.n; i++) free(g_pl.it[i].path);
    g_pl.n = 0;
    g_pl.cur = -1;
    g_pl.gap = 0;
    g_pl.order_n = 0;
    g_pl.scroll = 0;
}

static int pl_append(const char *path) {
    if (g_pl.n == g_pl.cap) {
        int cap = g_pl.cap ? g_pl.cap * 2 : 128;
        PlItem *grown = (PlItem *)realloc(g_pl.it, sizeof(PlItem) * (size_t)cap);
        int *order = (int *)realloc(g_pl.order, sizeof(int) * (size_t)cap);
        if (grown) g_pl.it = grown;
        if (order) g_pl.order = order;
        if (!grown || !order) return 0;
        g_pl.cap = cap;
    }
    PlItem *it = &g_pl.it[g_pl.n];
    memset(it, 0, sizeof(*it));
    it->path = strdup(path);
    if (!it->path) return 0;
    it->secs = -1;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    const char *dot = strrchr(base, '.');
    size_t len = strlen(base);
    if (dot && dot != base && strlen(dot) <= 5) len = (size_t)(dot - base);
    text_utf8((const uint8_t *)base, len, it->label, sizeof(it->label));
    g_pl.n++;
    g_pl.order_n = 0;
    return 1;
}

/* File name order with runs of digits compared as numbers, so "2 b" comes before
 * "10 a"; names equal that way (case, leading zeros) fall back to byte order */
static int name_cmp(const char *a0, const char *b0) {
    const char *a = a0, *b = b0;
    while (*a && *b) {
        if (*a >= '0' && *a <= '9' && *b >= '0' && *b <= '9') {
            while (*a == '0') a++;
            while (*b == '0') b++;
            size_t na = strspn(a, "0123456789"), nb = strspn(b, "0123456789");
            if (na != nb) return na < nb ? -1 : 1;
            int c = strncmp(a, b, na);
            if (c) return c;
            a += na;
            b += nb;
            continue;
        }
        int ca = (*a >= 'A' && *a <= 'Z') ? *a + 32 : (unsigned char)*a;
        int cb = (*b >= 'A' && *b <= 'Z') ? *b + 32 : (unsigned char)*b;
        if (ca != cb) return ca - cb;
        a++;
        b++;
    }
    if (*a || *b) return (unsigned char)*a - (unsigned char)*b;
    return strcmp(a0, b0);
}

static int name_qsort(const void *a, const void *b) {
    return name_cmp(*(char *const *)a, *(char *const *)b);
}

/* A file:// URL back to a path; 0 for anything else */
static int url_to_path(const char *url, size_t url_len, char *out, size_t max) {
    if (url_len < 8 || strncmp(url, "file://", 7)) return 0;
    const char *p = url + 7, *end = url + url_len;
    while (p < end && *p != '/') p++; /* the host part, normally empty */
    size_t n = 0;
    for (; p < end && n + 1 < max; p++) {
        if (*p == '%' && end - p >= 3) {
            char hex[3] = { p[1], p[2], 0 }, *stop;
            long v = strtol(hex, &stop, 16);
            if (*stop == '\0' && v > 0) { out[n++] = (char)v; p += 2; continue; }
        }
        out[n++] = *p;
    }
    out[n] = '\0';
    return n > 0;
}

/* Relative paths become absolute, so the list still means the same files later */
static void pl_absolute(const char *path, char *out, size_t out_max) {
    char cwd[PATH_MAX];
    int n = (path[0] != '/' && getcwd(cwd, sizeof(cwd))) ? snprintf(out, out_max, "%s/%s", cwd, path)
                                                         : snprintf(out, out_max, "%s", path);
    if (n < 0 || (size_t)n >= out_max) out[0] = '\0'; /* too long to be any use cut short */
}

/* Add a file, or the audio files of a folder and (when deep) its subfolders in
 * name order. With count_only nothing changes. Returns the tracks found. */
static int pl_add_path(const char *path, int deep, int count_only, int level) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    if (S_ISREG(st.st_mode)) {
        if (format_from_path(path) < 0) return 0;
        if (count_only) return 1;
        return pl_append(path);
    }
    if (!S_ISDIR(st.st_mode) || level > 16) return 0;
    DIR *d = opendir(path);
    if (!d) return 0;
    char **names = NULL;
    int n = 0, cap = 0, added = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        if (n == cap) {
            int grown_cap = cap ? cap * 2 : 64;
            char **grown = (char **)realloc(names, sizeof(char *) * (size_t)grown_cap);
            if (!grown) break;
            names = grown;
            cap = grown_cap;
        }
        if (!(names[n] = strdup(e->d_name))) break;
        n++;
    }
    closedir(d);
    if (n) qsort(names, (size_t)n, sizeof(char *), name_qsort);
    for (int i = 0; i < n; i++) {
        char child[1024];
        int len = snprintf(child, sizeof(child), "%s/%s", path, names[i]);
        if (len > 0 && len < (int)sizeof(child)) {
            struct stat cs;
            if (stat(child, &cs) == 0 && (S_ISREG(cs.st_mode) || (deep && S_ISDIR(cs.st_mode))))
                added += pl_add_path(child, deep, count_only, level + 1);
        }
        free(names[i]);
    }
    free(names);
    return added;
}

static int pl_find(const char *path) {
    for (int i = 0; i < g_pl.n; i++)
        if (!strcmp(g_pl.it[i].path, path)) return i;
    return -1;
}

/* A new random order. Keeping the current track first when it continues the
 * present listen; otherwise a new round, which must not open with what was just
 * heard. pos is left so the next step lands on the right item. */
static void pl_order_make(int keep_current) {
    for (int i = 0; i < g_pl.n; i++) g_pl.order[i] = i;
    for (int i = g_pl.n - 1; i > 0; i--) { /* Fisher-Yates */
        int j = (int)(pl_random() % (uint32_t)(i + 1));
        int t = g_pl.order[i];
        g_pl.order[i] = g_pl.order[j];
        g_pl.order[j] = t;
    }
    g_pl.order_n = g_pl.n;
    g_pl.pos = -1;
    if (g_pl.cur < 0) return;
    for (int i = 0; i < g_pl.n; i++) {
        if (g_pl.order[i] != g_pl.cur) continue;
        if (keep_current) {
            g_pl.order[i] = g_pl.order[0];
            g_pl.order[0] = g_pl.cur;
            g_pl.pos = 0;
        } else if (i == 0 && g_pl.n > 1) {
            g_pl.order[0] = g_pl.order[g_pl.n - 1];
            g_pl.order[g_pl.n - 1] = g_pl.cur;
        }
        break;
    }
}

/* The item step away (1 or -1) in play order, past any that would not load. Past
 * the end it wraps around (a new shuffle round starts a new order), except when a
 * track ended by itself with repeat off: then -1, and playback stops. With commit
 * the list moves there. */
static int pl_walk(int step, int ended, int commit) {
    if (g_pl.n == 0) return -1;
    int stop = ended && g_repeat == REPEAT_OFF;
    if (!g_shuffle) {
        g_pl.order_n = 0;
        int i = (g_pl.cur >= 0) ? g_pl.cur : (step > 0) ? g_pl.gap - 1 : g_pl.gap;
        for (int tries = 0; tries < g_pl.n; tries++) {
            i += step;
            if (i >= g_pl.n) {
                if (stop) return -1;
                i = 0;
            } else if (i < 0) {
                i = g_pl.n - 1;
            }
            if (!g_pl.it[i].bad) {
                if (commit) g_pl.cur = i;
                return i;
            }
        }
        return -1;
    }
    if (g_pl.order_n != g_pl.n) pl_order_make(1);
    int p = g_pl.pos;
    for (int tries = 0; tries < g_pl.n * 2; tries++) {
        p += step;
        if (p >= g_pl.n) {
            if (stop) return -1;
            pl_order_make(0);
            p = 0;
        } else if (p < 0) {
            p = g_pl.n - 1;
        }
        int i = g_pl.order[p];
        if (!g_pl.it[i].bad) {
            if (commit) {
                g_pl.cur = i;
                g_pl.pos = p;
            }
            return i;
        }
    }
    return -1;
}

/* Make item i the current one, wherever it stands in the shuffled order */
static void pl_set_cur(int i) {
    g_pl.cur = i;
    if (g_shuffle && g_pl.order_n == g_pl.n)
        for (int p = 0; p < g_pl.n; p++)
            if (g_pl.order[p] == i) g_pl.pos = p;
}

static void pl_remove(int i) {
    if (i < 0 || i >= g_pl.n) return;
    free(g_pl.it[i].path);
    memmove(&g_pl.it[i], &g_pl.it[i + 1], sizeof(PlItem) * (size_t)(g_pl.n - i - 1));
    g_pl.n--;
    g_pl.order_n = 0;
    if (g_pl.cur == i) { g_pl.cur = -1; g_pl.gap = i; }
    else if (g_pl.cur > i) g_pl.cur--;
    else if (g_pl.cur < 0 && g_pl.gap > i) g_pl.gap--;
}

/* The whole folder of file, as the list, with file as the current item */
static void pl_set_folder(const char *file) {
    char abs_path[1024], dir[1024];
    pl_absolute(file, abs_path, sizeof(abs_path));
    const char *slash = strrchr(abs_path, '/');
    snprintf(dir, sizeof(dir), "%.*s", (slash && slash > abs_path) ? (int)(slash - abs_path) : 1, abs_path);
    pl_clear();
    pl_add_path(dir, 0, 0, 0);
    int i = pl_find(abs_path);
    if (i < 0 && pl_append(abs_path)) i = g_pl.n - 1; /* some file of an unlisted type, or a moved one */
    g_pl.cur = i;
}

/* Keep the current track in view */
static void pl_show_current(void) {
    if (g_pl.cur >= 0 && (g_pl.cur < g_pl.scroll || g_pl.cur >= g_pl.scroll + 10)) g_pl.scroll = g_pl.cur - 4;
}


/* Fill in an item's tags and length without reading the whole file: mapping it
 * brings in only the pages that are touched */
static void pl_probe(PlItem *it) {
    it->probed = 1;
    int fd = open(it->path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    struct stat st;
    void *map = (fstat(fd, &st) == 0 && st.st_size >= 16)
        ? mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    close(fd);
    if (map == MAP_FAILED) return;
    static Track t;
    memset(&t, 0, sizeof(t));
    t.buf = (uint8_t *)map;
    t.size = (size_t)st.st_size;
    const uint8_t *b = t.buf;
    size_t size = t.size;
    long seconds = -1;
    if (wav_open(&t) || aiff_open(&t)) {
        seconds = t.total_samples / t.sample_rate;
    } else {
        size_t pos = 0;
        if (!memcmp(b, "ID3", 3)) {
            pos = parse_id3v2(b, size, t.artist, sizeof(t.artist), t.song, sizeof(t.song), &t.tags);
        }
        if (pos + 8 <= size && !memcmp(b + pos, "fLaC", 4)) {
            pos += 4;
            for (int last = 0; !last && pos + 4 <= size; ) {
                const uint8_t *m = b + pos;
                size_t len = be24(m + 1);
                last = m[0] >> 7;
                if (len > size - pos - 4) break;
                if ((m[0] & 0x7F) == 0 && len >= 34) {
                    const uint8_t *d = m + 4;
                    long rate = (long)(be24(d + 10) >> 4);
                    double samples = (double)(d[13] & 15) * 4294967296.0 + (double)be32(d + 14);
                    if (rate > 0 && samples > 0) seconds = (long)(samples / (double)rate);
                } else if ((m[0] & 0x7F) == 4) {
                    flac_comments(&t, m + 4, len);
                }
                pos += 4 + len;
            }
        } else if (format_from_path(it->path) == FMT_MP3) {
            /* The first frame: a Xing tag gives the exact length, its bitrate a good guess */
            size_t lim = (size - pos > 262144) ? pos + 262144 : size;
            Mp3FrameHeader h;
            for (; pos + 4 <= lim; pos++) {
                if (!parse_frame_header(b + pos, &h)) continue;
                size_t off = pos + 4 + (h.crc_protected ? 2 : 0) + (size_t)h.side_info_size;
                if (off + 12 <= size && (!memcmp(b + off, "Xing", 4) || !memcmp(b + off, "Info", 4)) && (be32(b + off + 4) & 1))
                    seconds = (long)((double)be32(b + off + 8) * 1152.0 / h.sample_rate);
                else
                    seconds = (long)((double)(size - pos) * 8.0 / h.bitrate);
                break;
            }
        }
    }
    if (seconds >= 0) it->secs = (int)seconds;
    if (t.song[0] && t.artist[0]) snprintf(it->label, sizeof(it->label), "%.45s - %.50s", t.artist, t.song);
    else if (t.song[0])           snprintf(it->label, sizeof(it->label), "%s", t.song);
    munmap(map, size);
}

/* The panel's list area in window coordinates, 10 rows of 14 px */
#define PL_ROWS 10
#define PL_ROW_H 14
static const GuiRect R_PL_PANEL = PANEL_RECT(12, 132, 696, 178);
static const GuiRect R_PL_LIST  = PANEL_RECT(26, 160, 652, PL_ROWS * PL_ROW_H);
static const GuiRect R_PL_BAR   = PANEL_RECT(682, 160, 12, PL_ROWS * PL_ROW_H);
static const GuiRect R_PL_ADD   = PANEL_RECT(560, 136, 46, 16);
static const GuiRect R_PL_CLEAR = PANEL_RECT(612, 136, 58, 16);
static const GuiRect R_PL_CLOSE = PANEL_RECT(676, 136, 24, 16);

/* Playlist search / fuzzy filter */
static char g_pl_filter[64] = "";
static int g_pl_filtering = 0;
static int *g_pl_matches = NULL;
static int g_pl_matched_n = 0;

static void pl_update_filter(void) {
    if (!g_pl_matches || g_pl.cap > 0) {
        int cap = g_pl.cap ? g_pl.cap : 128;
        int *grown = (int *)realloc(g_pl_matches, sizeof(int) * (size_t)cap);
        if (grown) g_pl_matches = grown;
    }
    g_pl_matched_n = 0;
    if (!g_pl_matches) return;
    if (!g_pl_filter[0]) {
        for (int i = 0; i < g_pl.n; i++) g_pl_matches[g_pl_matched_n++] = i;
    } else {
        for (int i = 0; i < g_pl.n; i++) {
            if (strcasestr(g_pl.it[i].label, g_pl_filter) || strcasestr(g_pl.it[i].path, g_pl_filter)) {
                g_pl_matches[g_pl_matched_n++] = i;
            }
        }
    }
    int top = g_pl_matched_n - PL_ROWS;
    if (g_pl.scroll > top) g_pl.scroll = top;
    if (g_pl.scroll < 0) g_pl.scroll = 0;
}

static void pl_clamp_scroll(void) {
    int top = (g_pl_filtering || g_pl_filter[0] ? g_pl_matched_n : g_pl.n) - PL_ROWS;
    if (g_pl.scroll > top) g_pl.scroll = top;
    if (g_pl.scroll < 0) g_pl.scroll = 0;
}

static void gui_playlist(int cur_sec) {
    const int ox = PANEL_X, oy = PANEL_Y;
    char sub[80], len[16], num[12];
    long total = 0;
    int unknown = 0;
    for (int i = 0; i < g_pl.n; i++) {
        if (g_pl.it[i].secs >= 0) total += g_pl.it[i].secs;
        else unknown = 1;
    }
    fmt_time(len, sizeof(len), (int)total);
    pl_update_filter();

    if (g_pl_filtering || g_pl_filter[0]) {
        double now = now_seconds();
        unsigned tick = (unsigned)(now * 20.0);
        snprintf(sub, sizeof(sub), "FIND: %s%s (%d / %d)", g_pl_filter, (tick % 20 < 10) ? "_" : " ", g_pl_matched_n, g_pl.n);
    } else {
        if (g_pl.n == 0) snprintf(sub, sizeof(sub), "EMPTY");
        else snprintf(sub, sizeof(sub), "%d TRACK%s  %s%s", g_pl.n, g_pl.n == 1 ? "" : "S", unknown ? "~" : "", len);
    }

    gui_panel(ox + 12, oy + 132, 696, 178, C_PANEL, C_PANEL_HI, 8);
    gui_heading(ox + 24, oy + 140, 520, "PLAYLIST", sub);
    int push = gui_button(&R_PL_ADD, &BTN_DARK);
    gui_text(R_PL_ADD.x + (R_PL_ADD.w - TEXT_W("ADD", 1)) / 2 + push, R_PL_ADD.y + 4 + push, "ADD", C_CYAN, 1);
    push = gui_button(&R_PL_CLEAR, &BTN_DARK);
    gui_text(R_PL_CLEAR.x + (R_PL_CLEAR.w - TEXT_W("CLEAR", 1)) / 2 + push, R_PL_CLEAR.y + 4 + push, "CLEAR", C_PINK, 1);
    push = gui_button(&R_PL_CLOSE, &BTN_DARK);
    gui_icon(&ICON_CLOSE, R_PL_CLOSE.x + 7 + push, R_PL_CLOSE.y + 3 + push, C_ICE, 2);

    gui_screen(ox + 22, oy + 156, 676, 148);
    if (g_pl_matched_n == 0) {
        const char *hint = g_pl_filter[0] ? "NO MATCHING TRACKS FOUND [ESC] CLEAR" : "DROP FILES OR FOLDERS HERE, OR PRESS ADD";
        gui_text(R_PL_LIST.x + (R_PL_LIST.w - TEXT_W(hint, 1)) / 2, R_PL_LIST.y + 64, hint, C_MUTED, 1);
        return;
    }
    for (int r = 0; r < PL_ROWS && g_pl.scroll + r < g_pl_matched_n; r++) {
        int i = g_pl_matches[g_pl.scroll + r], y = R_PL_LIST.y + r * PL_ROW_H;
        const PlItem *it = &g_pl.it[i];
        GuiRect row = { R_PL_LIST.x, y, R_PL_LIST.w, PL_ROW_H };
        int here = gui_hover(&row), cur = (i == g_pl.cur);
        if (cur) gui_rect(row.x, y, row.w, PL_ROW_H, C_BLUE_LO);
        else if (here) gui_rect(row.x, y, row.w, PL_ROW_H, C_PANEL_HOV);
        uint32_t ink = it->bad ? C_RED : cur ? C_YELLOW : here ? C_WHITE : C_ICE;

        snprintf(num, sizeof(num), "%d", i + 1);
        if (cur) {
            gui_rect(row.x + 20, y + 3, 4, 8, C_YELLOW);
            gui_rect(row.x + 24, y + 5, 2, 4, C_YELLOW);
        } else {
            gui_small(row.x + 30 - SMALL_W(num), y + 4, num, C_MUTED);
        }

        /* Length flush right; the playing track counts up; under the pointer, X removes */
        int right = row.x + row.w - 4;
        if (here) {
            gui_icon(&ICON_CLOSE, right - 10, y + 2, C_PINK, 2);
            right -= 16;
        }
        char time_text[48] = "";
        if (it->bad) snprintf(time_text, sizeof(time_text), "UNREADABLE");
        else if (cur) {
            char now[16];
            fmt_time(now, sizeof(now), cur_sec);
            if (it->secs >= 0) { fmt_time(len, sizeof(len), it->secs); snprintf(time_text, sizeof(time_text), "%s / %s", now, len); }
            else snprintf(time_text, sizeof(time_text), "%s", now);
        } else if (it->secs >= 0) fmt_time(time_text, sizeof(time_text), it->secs);
        else snprintf(time_text, sizeof(time_text), "--:--");
        gui_small(right - SMALL_W(time_text), y + 4, time_text, it->bad ? C_RED : cur ? C_YELLOW : C_DIM);

        g_clip = (GuiRect){ row.x + 38, y, right - SMALL_W(time_text) - 10 - (row.x + 38), PL_ROW_H };
        gui_text(row.x + 38, y + 3, it->label, ink, 1);
        g_clip = FULL_CLIP;
    }
    /* Scroll bar, only when there is more than fits */
    if (g_pl_matched_n > PL_ROWS) {
        const GuiRect *b = &R_PL_BAR;
        gui_rect(b->x + 4, b->y, 4, b->h, C_SEG_OFF);
        int th = b->h * PL_ROWS / g_pl_matched_n;
        if (th < 10) th = 10;
        int ty = b->y + (b->h - th) * g_pl.scroll / (g_pl_matched_n - PL_ROWS);
        gui_rect(b->x + 2, ty & ~1, 8, th, gui_hover(b) ? C_ICE : C_CYAN);
    }
}

/* Built-in File Browser State and Methods */
typedef struct {
    char name[128];
    char path[1024];
    uint8_t is_dir;
    uint8_t format;
    long size;
} FBEntry;

static struct {
    int open;
    int purpose; /* 0 = OPEN & PLAY, 1 = ADD TO PLAYLIST */
    char dir[1024];
    FBEntry *entries;
    int n, cap;
    int scroll;
    int sel;
} g_fbrowse = { .dir = "" };

static void fb_clamp_scroll(void) {
    int top = g_fbrowse.n - PL_ROWS;
    if (g_fbrowse.scroll > top) g_fbrowse.scroll = top;
    if (g_fbrowse.scroll < 0) g_fbrowse.scroll = 0;
}

static void fbrowse_free(void) {
    free(g_fbrowse.entries);
    g_fbrowse.entries = NULL;
    g_fbrowse.n = g_fbrowse.cap = 0;
    g_fbrowse.scroll = g_fbrowse.sel = 0;
}

static void fbrowse_add(const char *name, const char *path, int is_dir, int fmt, long size) {
    if (g_fbrowse.n == g_fbrowse.cap) {
        int cap = g_fbrowse.cap ? g_fbrowse.cap * 2 : 128;
        FBEntry *grown = (FBEntry *)realloc(g_fbrowse.entries, sizeof(FBEntry) * (size_t)cap);
        if (!grown) return;
        g_fbrowse.entries = grown;
        g_fbrowse.cap = cap;
    }
    FBEntry *e = &g_fbrowse.entries[g_fbrowse.n++];
    snprintf(e->name, sizeof(e->name), "%s", name);
    snprintf(e->path, sizeof(e->path), "%s", path);
    e->is_dir = (uint8_t)is_dir;
    e->format = (uint8_t)fmt;
    e->size = size;
}

/* The folder above dir: its path without the last part ("/" stays "/") */
static void fb_parent_of(const char *dir, char *out, size_t n) {
    snprintf(out, n, "%s", dir);
    char *slash = strrchr(out, '/');
    if (slash == out) out[1] = 0;
    else if (slash) *slash = 0;
}

static int fb_entry_cmp(const void *a, const void *b) {
    const FBEntry *ea = (const FBEntry *)a, *eb = (const FBEntry *)b;
    if (!strcmp(ea->name, "..")) return -1;
    if (!strcmp(eb->name, "..")) return 1;
    if (ea->is_dir != eb->is_dir) return ea->is_dir ? -1 : 1;
    return name_cmp(ea->name, eb->name);
}

static void fbrowse_scan(const char *dir) {
    fbrowse_free();
    char resolved[1024];
    if (realpath(dir, resolved)) snprintf(g_fbrowse.dir, sizeof(g_fbrowse.dir), "%s", resolved);
    else snprintf(g_fbrowse.dir, sizeof(g_fbrowse.dir), "%s", dir);

    DIR *d = opendir(g_fbrowse.dir);
    if (!d) return;

    if (strcmp(g_fbrowse.dir, "/") != 0) {
        char parent[1024];
        fb_parent_of(g_fbrowse.dir, parent, sizeof(parent));
        fbrowse_add("..", parent, 1, 0, 0);
    }

    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (de->d_name[0] == '.') continue;

        char full[1024];
        /* A path too long to hold would name some other file: leave it out */
        if (snprintf(full, sizeof(full), "%s/%s", g_fbrowse.dir, de->d_name) >= (int)sizeof(full)) continue;
        struct stat st;
        if (stat(full, &st) != 0) continue;

        if (S_ISDIR(st.st_mode)) {
            fbrowse_add(de->d_name, full, 1, 0, 0);
        } else if (S_ISREG(st.st_mode)) {
            int fmt = format_from_path(de->d_name);
            if (fmt >= 0) fbrowse_add(de->d_name, full, 0, fmt, st.st_size);
        }
    }
    closedir(d);

    if (g_fbrowse.n > 1) {
        qsort(g_fbrowse.entries, (size_t)g_fbrowse.n, sizeof(FBEntry), fb_entry_cmp);
    }
}

static void fbrowse_go_parent(void) {
    char parent[1024];
    fb_parent_of(g_fbrowse.dir, parent, sizeof(parent));
    fbrowse_scan(parent);
    g_fbrowse.scroll = 0;
    g_fbrowse.sel = 0;
}

static void fbrowse_go_home(void) {
    const char *home = getenv("HOME");
    fbrowse_scan(home ? home : ".");
    g_fbrowse.scroll = 0;
    g_fbrowse.sel = 0;
}

static void fbrowse_activate(int idx) {
    if (idx < 0 || idx >= g_fbrowse.n) return;
    FBEntry *e = &g_fbrowse.entries[idx];
    if (e->is_dir) {
        fbrowse_scan(e->path);
        g_fbrowse.scroll = 0;
        g_fbrowse.sel = 0;
    } else {
        if (g_fbrowse.purpose == 0) {
            char chosen[1024];
            snprintf(chosen, sizeof(chosen), "%s", e->path);
            g_fbrowse.open = 0;
            pl_set_folder(chosen);
            if (g_pl.cur >= 0 && engine_jump(g_pl.cur, 0)) g_eng.paused = 0;
        } else if (g_fbrowse.purpose == 1) {
            pl_append(e->path);
            pl_update_filter();
            char note[64];
            snprintf(note, sizeof(note), "ADDED 1 TRACK");
            osd_show(note);
        }
    }
}

static void fbrowse_all(void) {
    int added = 0;
    int first_added = -1;
    for (int i = 0; i < g_fbrowse.n; i++) {
        if (!g_fbrowse.entries[i].is_dir) {
            if (first_added < 0) first_added = g_pl.n;
            if (pl_append(g_fbrowse.entries[i].path)) added++;
        }
    }
    pl_update_filter();
    if (added > 0) {
        char note[64];
        snprintf(note, sizeof(note), "%d ADDED", added);
        osd_show(note);
        if (g_fbrowse.purpose == 0 && first_added >= 0) {
            g_fbrowse.open = 0;
            pl_set_cur(first_added);
            if (engine_jump(first_added, 1)) g_eng.paused = 0;
        }
    }
}

static void fbrowse_init(void) {
    if (g_fbrowse.dir[0]) return;
    const char *home = getenv("HOME");
    snprintf(g_fbrowse.dir, sizeof(g_fbrowse.dir), "%s", home ? home : ".");
}

static void gui_file_browser(void) {
    const int ox = PANEL_X, oy = PANEL_Y;
    fb_clamp_scroll();
    gui_panel(ox + 12, oy + 132, 696, 178, C_PANEL, C_PANEL_HI, 8);

    char heading[128];
    size_t dlen = strlen(g_fbrowse.dir);
    if (dlen > 42) snprintf(heading, sizeof(heading), "...%.39s", g_fbrowse.dir + dlen - 39);
    else snprintf(heading, sizeof(heading), "%.42s", g_fbrowse.dir);
    gui_heading(ox + 24, oy + 140, 400, g_fbrowse.purpose == 1 ? "ADD TRACKS" : "BROWSER", heading);

    int push = gui_button(&R_FB_UP, &BTN_DARK);
    gui_text(R_FB_UP.x + 8 + push, R_FB_UP.y + 4 + push, "UP", C_CYAN, 1);

    push = gui_button(&R_FB_HOME, &BTN_DARK);
    gui_text(R_FB_HOME.x + 6 + push, R_FB_HOME.y + 4 + push, "HOME", C_ICE, 1);

    const char *all_label = (g_fbrowse.purpose == 1) ? "ADD ALL" : "PLAY ALL";
    push = gui_button(&R_FB_ALL, &BTN_DARK);
    gui_text(R_FB_ALL.x + (R_FB_ALL.w - TEXT_W(all_label, 1)) / 2 + push, R_FB_ALL.y + 4 + push, all_label, C_YELLOW, 1);

    push = gui_button(&R_FB_CLOSE, &BTN_DARK);
    gui_icon(&ICON_CLOSE, R_FB_CLOSE.x + 7 + push, R_FB_CLOSE.y + 3 + push, C_ICE, 2);

    gui_screen(ox + 22, oy + 156, 676, 148);

    if (g_fbrowse.n == 0) {
        const char *empty_msg = "NO AUDIO FILES FOUND IN THIS DIRECTORY";
        gui_text(R_FB_LIST.x + (R_FB_LIST.w - TEXT_W(empty_msg, 1)) / 2, R_FB_LIST.y + 64, empty_msg, C_MUTED, 1);
        return;
    }

    for (int r = 0; r < PL_ROWS && g_fbrowse.scroll + r < g_fbrowse.n; r++) {
        int idx = g_fbrowse.scroll + r;
        int y = R_FB_LIST.y + r * PL_ROW_H;
        const FBEntry *e = &g_fbrowse.entries[idx];
        GuiRect row = { R_FB_LIST.x, y, R_FB_LIST.w, PL_ROW_H };
        int here = gui_hover(&row), sel = (idx == g_fbrowse.sel);

        if (sel) gui_rect(row.x, y, row.w, PL_ROW_H, C_BLUE_LO);
        else if (here) gui_rect(row.x, y, row.w, PL_ROW_H, C_PANEL_HOV);

        if (sel) {
            gui_rect(row.x + 4, y + 3, 4, 8, C_YELLOW);
            gui_rect(row.x + 8, y + 5, 2, 4, C_YELLOW);
        }

        int chip_x = row.x + 16;
        if (e->is_dir) {
            gui_chip(chip_x, y + 1, "DIR", C_CYAN, 0);
        } else {
            gui_chip(chip_x, y + 1, FMT_NAME[e->format], e->format == FMT_FLAC ? C_LIME : e->format == FMT_MP3 ? C_PINK : C_ICE, 0);
        }

        char sz_str[24] = "";
        int right = row.x + row.w - 4;
        if (!e->is_dir && e->size > 0) {
            fmt_size(sz_str, sizeof(sz_str), (double)e->size);
            gui_small(right - SMALL_W(sz_str), y + 4, sz_str, C_DIM);
            right -= SMALL_W(sz_str) + 8;
        }

        int name_x = chip_x + 44;
        g_clip = (GuiRect){ name_x, y, right - name_x, PL_ROW_H };
        uint32_t name_col = e->is_dir ? (sel ? C_YELLOW : here ? C_WHITE : C_CYAN) : (sel ? C_YELLOW : here ? C_WHITE : C_ICE);
        gui_text(name_x, y + 3, e->name, name_col, 1);
        g_clip = FULL_CLIP;
    }

    if (g_fbrowse.n > PL_ROWS) {
        const GuiRect *b = &R_FB_BAR;
        gui_rect(b->x + 4, b->y, 4, b->h, C_SEG_OFF);
        int th = b->h * PL_ROWS / g_fbrowse.n;
        if (th < 10) th = 10;
        int ty = b->y + (b->h - th) * g_fbrowse.scroll / (g_fbrowse.n - PL_ROWS);
        gui_rect(b->x + 2, ty & ~1, 8, th, gui_hover(b) ? C_ICE : C_CYAN);
    }
}

static void gui_equalizer(void) {
    const int ox = PANEL_X, oy = PANEL_Y;
    gui_panel(ox + 12, oy + 132, 696, 178, C_PANEL, C_PANEL_HI, 8);
    gui_heading(ox + 24, oy + 140, 320, "EQUALIZER", g_eq.enabled ? "5-BAND ACTIVE" : "BYPASSED");

    int push = gui_button(&R_EQ_BYPASS, g_eq.enabled ? &BTN_LIT : &BTN_DARK);
    gui_text(R_EQ_BYPASS.x + 8 + push, R_EQ_BYPASS.y + 4 + push, g_eq.enabled ? "EQ: ON" : "BYPASS", g_eq.enabled ? C_YELLOW : C_MUTED, 1);

    push = gui_button(&R_EQ_FLAT, &BTN_DARK);
    gui_text(R_EQ_FLAT.x + 8 + push, R_EQ_FLAT.y + 4 + push, "FLAT", C_ICE, 1);

    static const char *const PRESET_NAMES[4] = { "BASS", "ROCK", "VOCAL", "ELEC" };
    for (int p = 0; p < 4; p++) {
        push = gui_button(&R_EQ_PRESET[p], &BTN_DARK);
        gui_text(R_EQ_PRESET[p].x + (R_EQ_PRESET[p].w - TEXT_W(PRESET_NAMES[p], 1)) / 2 + push,
                 R_EQ_PRESET[p].y + 4 + push, PRESET_NAMES[p], C_CYAN, 1);
    }

    push = gui_button(&R_EQ_CLOSE, &BTN_DARK);
    gui_icon(&ICON_CLOSE, R_EQ_CLOSE.x + 7 + push, R_EQ_CLOSE.y + 3 + push, C_ICE, 2);

    gui_screen(ox + 22, oy + 156, 676, 148);
    gui_line(ox + 30, oy + 222, ox + 690, oy + 222, C_SEG_OFF, 2);

    for (int b = 0; b < EQ_BANDS; b++) {
        int cx = ox + 76 + b * 135;
        GuiRect hit = PANEL_RECT(50 + b * 135, 160, 52, 120);
        int hover = gui_hover(&hit) || (g_eq_drag == b) || (g_eq_sel_band == b);

        gui_rect(cx - 2, oy + 172, 4, 100, C_OUTLINE);
        gui_rect(cx - 1, oy + 173, 2, 98, C_SEG_OFF);
        gui_rect(cx - 6, oy + 221, 12, 2, C_MUTED);

        char val_str[16];
        int gain = g_eq.gain_db[b];
        if (gain > 0) snprintf(val_str, sizeof(val_str), "+%d DB", gain);
        else if (gain < 0) snprintf(val_str, sizeof(val_str), "%d DB", gain);
        else snprintf(val_str, sizeof(val_str), " 0 DB");
        uint32_t val_col = !g_eq.enabled ? C_MUTED : (gain > 0) ? C_PINK : (gain < 0) ? C_CYAN : C_ICE;
        gui_small(cx - SMALL_W(val_str) / 2, oy + 160, val_str, val_col);

        int hy = oy + 222 - (gain * 44 / 12) - 6;
        uint32_t handle_col = !g_eq.enabled ? C_PANEL_LO : hover ? C_PANEL_HOV : C_PANEL;
        uint32_t handle_rim = !g_eq.enabled ? C_SEG_OFF : hover ? C_YELLOW : C_RIM;
        gui_rect(cx - 16, hy, 32, 12, C_OUTLINE);
        gui_rect(cx - 15, hy + 1, 30, 10, handle_col);
        gui_rect(cx - 15, hy + 1, 30, 1, handle_rim);
        gui_rect(cx - 15, hy + 10, 30, 1, C_SHADOW);
        gui_rect(cx - 8, hy + 3, 2, 6, handle_rim);
        gui_rect(cx - 2, hy + 3, 4, 6, hover ? C_YELLOW : C_ICE);
        gui_rect(cx + 6, hy + 3, 2, 6, handle_rim);

        gui_text(cx - TEXT_W(EQ_LABELS[b], 1) / 2, oy + 284, EQ_LABELS[b], hover ? C_YELLOW : C_DIM, 1);
    }
}

/* Left panel, usual view: 32-band polyphase spectrum as LED columns with falling peak caps */
static void gui_spectrum_panel(void) {
    const int ox = PANEL_X, oy = PANEL_Y;
    gui_panel(ox + 12, oy + 132, 344, 178, C_PANEL, C_PANEL_HI, 8);
    gui_heading(ox + 24, oy + 143, 320, "SPECTRUM", "32 POLYPHASE SUBBANDS");
    gui_screen(ox + 22, oy + 158, 324, 142);
    const int base = oy + 296;
    for (int sb = 0; sb < 32; sb++) {
        int lit = (int)(g_spec_bar[sb] + 0.5f), pk = (int)(g_spec_peak[sb] + 0.5f);
        int cap = (pk > lit) ? pk - 1 : lit;
        int bx = ox + 25 + sb * 10;
        for (int k = 0; k < SPEC_SEGS; k++) {
            uint32_t col = C_SEG_OFF;
            if (k < lit) col = (k >= 18) ? C_PINK : (k >= 13) ? C_ICE : (k >= 7) ? C_CYAN : C_BLUE;
            else if (k == cap && pk > 0) col = C_YELLOW;
            gui_rect(bx, base - k * 6 - 4, 8, 4, col);
        }
    }
}

/* Text broken at spaces over up to max_lines lines of width w; returns the y below it */
static int gui_wrapped(int x, int y, int w, const char *text, uint32_t col, int max_lines) {
    int per_line = (w + 1) / 9;
    size_t len = strlen(text);
    for (int line = 0; line < max_lines && len > 0; line++) {
        size_t take = len;
        if ((int)take > per_line) {
            take = (size_t)per_line;
            size_t sp = take;
            while (sp > 0 && text[sp] != ' ') sp--;
            if (sp > 0 && line + 1 < max_lines) take = sp;
        }
        char buf[64];
        snprintf(buf, sizeof(buf), "%.*s", (int)take, text);
        gui_text(x, y, buf, col, 1);
        y += 11;
        text += take;
        len -= take;
        while (*text == ' ') { text++; len--; }
    }
    return y;
}

/* Left panel, cover view: the picture at its biggest and the tags beside it */
static void gui_cover_panel(const Track *trk) {
    const int ox = PANEL_X, oy = PANEL_Y;
    char text[120];
    gui_panel(ox + 12, oy + 132, 344, 178, C_PANEL, C_PANEL_HI, 8);
    gui_heading(ox + 24, oy + 143, 320, "COVER", "");
    gui_screen(ox + 22, oy + 158, 140, 142);
    gui_bitmap(g_albumart.big, ART_BIG, ART_BIG, ox + 24, oy + 161, 2);
    int x = ox + 172, w = 176, y = oy + 160;

    gui_small(x, y, "TITLE", C_MUTED);
    text_utf8((const uint8_t *)trk->tags.title, sizeof(trk->tags.title), text, sizeof(text));
    y = gui_wrapped(x, y + 10, w, text[0] ? text : trk->title, C_WHITE, 3) + 4;
    if (trk->tags.artist[0]) {
        gui_small(x, y, "ARTIST", C_MUTED);
        text_utf8((const uint8_t *)trk->tags.artist, sizeof(trk->tags.artist), text, sizeof(text));
        y = gui_wrapped(x, y + 10, w, text, C_CYAN, 2) + 4;
    }
    if (trk->tags.album[0]) {
        gui_small(x, y, "ALBUM", C_MUTED);
        text_utf8((const uint8_t *)trk->tags.album, sizeof(trk->tags.album), text, sizeof(text));
        y = gui_wrapped(x, y + 10, w, text, C_YELLOW, 2) + 4;
    }
    if (trk->tags.track_no > 0 && y + 18 < oy + 300) {
        snprintf(text, sizeof(text), "%d", trk->tags.track_no);
        gui_readout(x, y, w, "TRACK", text, C_LIME);
    }
}

/* Rough output size: exact for PCM and CBR MP3, a typical ratio for FLAC */
static double conv_estimate(const Track *t, int format, int kbps) {
    double pcm = (double)t->total_samples * t->channels * (t->bits > 16 ? 3 : 2);
    if (format == FMT_MP3)  return (double)t->total_samples / t->sample_rate * kbps * 125.0;
    if (format == FMT_FLAC) return (t->format == FMT_FLAC) ? (double)t->size : pcm * 0.6;
    return pcm + 64.0;
}

/* The converter: source (the playing track or chosen files), output format, MP3
 * bitrate, destination, progress */
static void gui_converter(const Track *trk, unsigned tick) {
    static const char *const FMT_INFO[FMT_COUNT] = {
        "LOSSY: MUCH SMALLER FILES", "UNCOMPRESSED PCM", "UNCOMPRESSED PCM (APPLE)", "LOSSLESS: SMALLER, BIT-EXACT"
    };
    static const char *const KBPS_INFO[7] = { "SPEECH", "FAIR", "GOOD", "GOOD", "VERY GOOD", "EXCELLENT", "MAXIMUM" };
    const Converter *cv = &g_conv;
    const int ox = PANEL_X, oy = PANEL_Y, lx = ox + 26, cx = ox + 116, right = ox + 696;
    int busy = (cv->state == CONV_RUNNING), files = cv->use_files;
    int has_src = files ? cv->n_chosen > 0 : trk->path[0] != '\0';
    char buf[200], size[24];

    gui_panel(ox + 12, oy + 132, 696, 178, C_PANEL, C_PANEL_HI, 8);
    gui_heading(ox + 24, oy + 140, 640, "CONVERTER", "DECODE > ENCODE, ALL IN PLAIN C");
    int push = gui_button(&R_CV_CLOSE, &BTN_DARK);
    gui_icon(&ICON_CLOSE, R_CV_CLOSE.x + 7 + push, R_CV_CLOSE.y + 3 + push, C_ICE, 2);

    /* Source: the playing track, or a set of files from the dialog */
    gui_small(lx, oy + 164, "SOURCE", C_MUTED);
    gui_toggle(&R_CV_SRC[0], "PLAYING", !files);
    gui_toggle(&R_CV_SRC[1], "FILES", files);
    int sx = ox + 290, send = right;
    if (files) {
        push = gui_button(&R_CV_CHOOSE, &BTN_DARK);
        gui_text(R_CV_CHOOSE.x + (R_CV_CHOOSE.w - TEXT_W("CHOOSE...", 1)) / 2 + push, R_CV_CHOOSE.y + 7 + push, "CHOOSE...", C_CYAN, 1);
        send = R_CV_CHOOSE.x - 10;
    }
    if (cv->picking) {
        gui_text(sx, oy + 163, "CHOOSING FILES...", C_CYAN, 1);
    } else if (files && cv->n_chosen) {
        /* "12 FILES  name, name, ...  340.2 MB" */
        snprintf(buf, sizeof(buf), "%d FILE%s", cv->n_chosen, cv->n_chosen == 1 ? "" : "S");
        gui_text(sx, oy + 163, buf, C_WHITE, 1);
        fmt_size(size, sizeof(size), (double)cv->chosen_bytes);
        int size_x = send - SMALL_W(size), nx = sx + TEXT_W(buf, 1) + 10;
        gui_small(size_x, oy + 164, size, C_DIM);
        char names[200];
        size_t n = 0;
        for (const char *p = cv->chosen; *p && n + 4 < sizeof(names); ) {
            size_t len = strcspn(p, "\n");
            const char *base = p;
            for (const char *q = p; q < p + len; q++) if (*q == '/') base = q + 1;
            const char *end = p + len, *dot = end;
            for (const char *q = base; q < end; q++) if (*q == '.') dot = q;
            if (end - dot <= 5) end = dot; /* drop the extension */
            char name[80];
            text_utf8((const uint8_t *)base, (size_t)(end - base), name, sizeof(name));
            n += (size_t)snprintf(names + n, sizeof(names) - n, "%s%s", n ? ", " : "", name);
            p += len + (p[len] == '\n');
        }
        g_clip = (GuiRect){ nx, oy + 158, size_x - nx - 10, 14 };
        gui_small(nx, oy + 164, names, C_CYAN);
        g_clip = FULL_CLIP;
    } else if (files) {
        gui_text(sx, oy + 163, "PICK SOME FILES", C_MUTED, 1);
    } else if (has_src) {
        fmt_size(size, sizeof(size), (double)trk->size);
        snprintf(buf, sizeof(buf), "%s  %s", trk->kind, size);
        int info_x = send - SMALL_W(buf);
        gui_small(info_x, oy + 164, buf, C_DIM);
        g_clip = (GuiRect){ sx, oy + 158, info_x - sx - 10, 14 };
        gui_text(sx, oy + 163, trk->title, C_WHITE, 1);
        g_clip = FULL_CLIP;
    } else {
        gui_text(sx, oy + 163, "NOTHING PLAYING: OPEN A FILE", C_PINK, 1);
    }

    gui_small(lx, oy + 192, "FORMAT", C_MUTED);
    for (int i = 0; i < FMT_COUNT; i++) gui_toggle(&R_CV_FMT[i], FMT_NAME[FMT_ORDER[i]], cv->format == FMT_ORDER[i]);
    gui_small(ox + 436, oy + 192, FMT_INFO[cv->format], cv->format == FMT_MP3 ? C_YELLOW : C_LIME);

    gui_small(lx, oy + 220, "QUALITY", C_MUTED);
    if (cv->format == FMT_MP3) {
        for (int i = 0; i < 7; i++) {
            snprintf(buf, sizeof(buf), "%d", CONV_KBPS[i]);
            gui_toggle(&R_CV_KBPS[i], buf, cv->kbps_i == i);
        }
        gui_small(ox + 526, oy + 220, "KBPS", C_MUTED);
        gui_small(ox + 556, oy + 220, KBPS_INFO[cv->kbps_i], C_DIM);
    } else if (cv->format == FMT_FLAC) {
        gui_small(cx, oy + 220, "LOSSLESS: DECODES TO EXACTLY THE SAME SAMPLES, 16 OR 24-BIT AS THE SOURCE", C_DIM);
    } else {
        gui_small(cx, oy + 220, "PCM, NO COMPRESSION, 16 OR 24-BIT AS THE SOURCE", C_DIM);
    }

    /* Output: where it goes and how big it gets */
    gui_small(lx, oy + 246, "OUTPUT", C_MUTED);
    char out_path[1024] = "";
    buf[0] = '\0';
    if (busy) {
        memcpy(out_path, cv->out_path, sizeof(out_path));
        if (cv->n_files > 1) snprintf(buf, sizeof(buf), "FILE %d OF %d", cv->cur + 1, cv->n_files);
    } else if (cv->state == CONV_DONE) {
        memcpy(out_path, cv->n_files > 1 ? cv->first_out : cv->out_path, sizeof(out_path));
        char before[24];
        fmt_size(before, sizeof(before), (double)cv->src_bytes);
        fmt_size(size, sizeof(size), (double)cv->out_bytes);
        snprintf(buf, sizeof(buf), "%s > %s  =  %.0f%% OF THE SOURCE", before, size,
                 100.0 * cv->out_bytes / (cv->src_bytes ? cv->src_bytes : 1));
    } else if (files) {
        buf[0] = '\0';
    } else if (has_src) {
        convert_out_path(trk->path, cv->format, out_path, sizeof(out_path));
        double est = conv_estimate(trk, cv->format, CONV_KBPS[cv->kbps_i]);
        fmt_size(size, sizeof(size), est);
        snprintf(buf, sizeof(buf), "~%s  =  %.0f%% OF THE SOURCE", size, 100.0 * est / (double)(trk->size ? trk->size : 1));
    }
    int info_x = right - SMALL_W(buf);
    gui_small(info_x, oy + 246, buf, cv->state == CONV_DONE ? C_LIME : C_WHITE);
    if (out_path[0]) {
        const char *base = strrchr(out_path, '/');
        char name[100];
        text_utf8((const uint8_t *)(base ? base + 1 : out_path), 1024, name, sizeof(name));
        if (cv->state == CONV_DONE && cv->n_files > 1) {
            char first[110];
            snprintf(first, sizeof(first), "%s, ...", name);
            memcpy(name, first, sizeof(name) - 1);
            name[sizeof(name) - 1] = '\0';
        }
        g_clip = (GuiRect){ cx, oy + 241, info_x - cx - 12, 14 };
        gui_small(cx, oy + 246, name, C_CYAN);
        g_clip = FULL_CLIP;
    } else if (files && has_src && !busy) {
        snprintf(buf, sizeof(buf), "EACH FILE NEXT TO ITS SOURCE, SAME NAME%s", FMT_EXT[cv->format]);
        gui_small(cx, oy + 246, buf, C_CYAN);
    }

    /* Status and progress beside the action button */
    if (busy) {
        GuiRect bar = { cx, oy + 264, 420, 26 };
        gui_rect(bar.x + 2, bar.y, bar.w - 4, bar.h, C_OUTLINE);
        gui_rect(bar.x, bar.y + 2, bar.w, bar.h - 4, C_OUTLINE);
        gui_rect(bar.x + 2, bar.y + 2, bar.w - 4, bar.h - 4, C_SCREEN);
        int overall = conv_overall(cv), head = bar.x + 4 + (bar.w - 8) * overall / 1000;
        for (int x = bar.x + 6; x + 4 <= bar.x + bar.w - 6; x += 6)
            gui_rect(x, bar.y + 6, 4, bar.h - 12, (x < head) ? (((x - head) / 6 + (int)tick) % 8 == 0 ? C_ICE : C_LIME) : C_SEG_OFF);
        if (cv->n_files > 1) snprintf(buf, sizeof(buf), "%d / %d   %d%%", cv->cur + 1, cv->n_files, overall / 10);
        else                 snprintf(buf, sizeof(buf), "%d%%", overall / 10);
        int tx = bar.x + (bar.w - SMALL_W(buf)) / 2;
        gui_rect(tx - 4, bar.y + 6, SMALL_W(buf) + 8, 14, C_OUTLINE);
        gui_small(tx, bar.y + 9, buf, C_WHITE);
    } else if (cv->state == CONV_DONE) {
        if (cv->n_files == 1)  snprintf(buf, sizeof(buf), "DONE IN %.1f S. SAVED NEXT TO THE SOURCE.", cv->seconds);
        else if (!cv->n_failed) snprintf(buf, sizeof(buf), "ALL %d FILES DONE IN %.1f S.", cv->n_files, cv->seconds);
        else                   snprintf(buf, sizeof(buf), "%d OF %d DONE IN %.1f S.", cv->n_ok, cv->n_files, cv->seconds);
        gui_text(cx, cv->n_failed ? oy + 266 : oy + 273, buf, C_LIME, 1);
        if (cv->n_failed) {
            g_clip = (GuiRect){ cx, oy + 278, 420, 12 };
            gui_small(cx, oy + 281, cv->msg, C_PINK);
            g_clip = FULL_CLIP;
        }
    } else if (cv->state == CONV_FAILED) {
        g_clip = (GuiRect){ cx, oy + 262, 420, 30 };
        gui_text(cx, oy + 266, cv->n_files > 1 ? "NOTHING COULD BE CONVERTED" : "CONVERSION FAILED", C_PINK, 1);
        gui_small(cx, oy + 281, cv->msg, C_PINK);
        g_clip = FULL_CLIP;
    } else {
        gui_small(cx, oy + 269, "SAVED NEXT TO THE SOURCE FILE; THE ORIGINAL IS NEVER CHANGED.", C_MUTED);
        gui_small(cx, oy + 281, "IT RUNS IN THE BACKGROUND: KEEP LISTENING MEANWHILE.", C_MUTED);
    }
    if (busy)                          gui_control(&R_CV_GO, &BTN_RED, &ICON_CLOSE, "CANCEL", C_WHITE, NULL);
    else if (cv->state == CONV_DONE)   gui_control(&R_CV_GO, &BTN_YELLOW, &ICON_PLAY, "PLAY IT", C_OUTLINE, NULL);
    else if (has_src)                  gui_control(&R_CV_GO, &BTN_YELLOW, &ICON_CONVERT, "CONVERT", C_OUTLINE, NULL);
    else                               gui_control(&R_CV_GO, &BTN_DARK, &ICON_CONVERT, "CONVERT", C_MUTED, NULL);
}

static void render_gui_frame(const Mp3Decoder *dec, const Mp3FrameHeader *hdr, const Track *trk,
                             int cur_frame, int total_frames, int paused, int picking) {
    static GuiStar stars[110];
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
        art_dish();
        art_ground();
    }
    /* Animations step on the wall clock, 20 ticks per second, paused or not */
    double now = now_seconds();
    unsigned tick = (unsigned)(now * 20.0);
    if (g_pressed_frames > 0) g_pressed_frames--;
    spectrum_update(dec);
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
    const char *title = trk->title, *dash = strstr(title, " - ");
    char artist[100] = "", name[170];
    if (dash) snprintf(artist, sizeof(artist), "%.*s", (int)(dash - title), title);
    snprintf(name, sizeof(name), "%s", dash ? dash + 3 : title);
    if (g_albumart.ok) {
        gui_rect(R_ART.x - 2, R_ART.y - 2, R_ART.w + 4, R_ART.h + 4, gui_hover(&R_ART) ? C_YELLOW : C_PANEL_HI);
        gui_bitmap(g_albumart.thumb, ART_THUMB, ART_THUMB, R_ART.x, R_ART.y, 2);
    }
    const int text_x = g_albumart.ok ? ox + 98 : ox + 26, text_w = g_albumart.ok ? 364 : 436;
    gui_marquee(text_x, oy + 50, text_w, name, C_WHITE, 2, (tick % 120 < 2) ? 3 : 1, tick);
    g_clip = (GuiRect){ text_x, oy + 72, text_w, 12 };
    gui_text(text_x, oy + 74, artist[0] ? artist : "UNKNOWN ARTIST", artist[0] ? C_CYAN : C_MUTED, 1);
    g_clip = FULL_CLIP;

    char kbps[16], khz[16];
    snprintf(kbps, sizeof(kbps), "%d KBPS", trk->path[0] ? trk->kbps : hdr->bitrate / 1000);
    if (hdr->sample_rate % 1000) snprintf(khz, sizeof(khz), "%d.%d KHZ", hdr->sample_rate / 1000, hdr->sample_rate % 1000 / 100);
    else                         snprintf(khz, sizeof(khz), "%d KHZ", hdr->sample_rate / 1000);
    const char *mode = (hdr->channels == 1) ? "MONO" : (hdr->channel_mode == 2 ? "DUAL CHANNEL" : "STEREO");
    if (hdr->channel_mode == 1) {
        if (g_albumart.ok) /* the picture takes up room in this row */
            mode = (hdr->mode_ext == 3) ? "JOINT MS+IS" : (hdr->mode_ext == 2) ? "JOINT MS" :
                   (hdr->mode_ext == 1) ? "JOINT IS" : "JOINT";
        else
            mode = (hdr->mode_ext == 3) ? "JOINT STEREO MS+IS" : (hdr->mode_ext == 2) ? "JOINT STEREO MS" :
                   (hdr->mode_ext == 1) ? "JOINT STEREO IS" : "JOINT STEREO";
    }
    int chip_x = gui_chip(text_x, oy + 96, trk->kind, C_MUTED, 0);
    chip_x = gui_chip(chip_x, oy + 96, kbps, C_DIM, 0);
    chip_x = gui_chip(chip_x, oy + 96, khz, C_DIM, 0);
    chip_x = gui_chip(chip_x, oy + 96, mode, C_PINK, 0);
    if (trk->has_replay_gain && g_replay_gain) {
        char rg_buf[16];
        snprintf(rg_buf, sizeof(rg_buf), "RG %+.1fDB", trk->replay_gain);
        chip_x = gui_chip(chip_x, oy + 96, rg_buf, C_CYAN, 0);
    }

    /* Transport state, flush right: a live three-band meter while playing, or a
     * moment's notice after a volume or mode change */
    const char *state = (now < g_osd_until) ? g_osd : picking ? "CHOOSING FILE" : paused ? "PAUSED" : "   PLAYING";
    int state_x = text_x + text_w - SMALL_W(state) - 12;
    if (state == g_osd) gui_chip(state_x, oy + 96, state, C_CYAN, 1);
    else if (picking) gui_chip(state_x, oy + 96, state, C_CYAN, 0);
    else if (paused) {
        gui_chip(state_x, oy + 96, state, C_YELLOW, 0);
        if ((tick >> 3) & 1) gui_rect(state_x + 2, oy + 98, SMALL_W(state) + 8, 10, C_PANEL_LO);
    } else {
        gui_chip(state_x, oy + 96, state, C_YELLOW, 1);
        static const int METER_BANDS[3] = { 1, 6, 14 };
        for (int i = 0; i < 3; i++) {
            int mh = 1 + (int)(g_spec_bar[METER_BANDS[i]] * 7.0f / SPEC_SEGS);
            gui_rect(state_x + 6 + i * 4, oy + 96 + 11 - mh, 2, mh, C_OUTLINE);
        }
    }

    int rate = hdr->sample_rate ? hdr->sample_rate : 44100;
    int cur_sec = (int)((cur_frame * 1152.0) / rate), tot_sec = (int)((total_frames * 1152.0) / rate);
    if (g_conv.open) {
        gui_converter(trk, tick);
    } else if (g_pl_open) {
        gui_playlist(cur_sec);
    } else if (g_fbrowse.open) {
        gui_file_browser();
    } else if (g_eq_open) {
        gui_equalizer();
    } else {
        /* Left Panel: the spectrum, or the cover at its biggest */
        if (g_albumart.ok && g_albumart.show_big) gui_cover_panel(trk);
        else                                      gui_spectrum_panel();

        /* Right Panel: oscilloscope with phosphor afterglow */
        gui_panel(ox + 364, oy + 132, 344, 100, C_PANEL, C_PANEL_HI, 8);
        gui_heading(ox + 376, oy + 143, 320, "WAVEFORM", trk->format == FMT_MP3 ? "IMDCT > PCM OUT" : "PCM OUT");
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

        /* Clock: elapsed time on a seven-segment LCD (blinking while paused), telemetry beside it */
        gui_panel(ox + 364, oy + 240, 344, 70, C_PANEL, C_PANEL_HI, 8);
        gui_screen(ox + 374, oy + 250, 126, 50);
        int show = !paused || ((tick >> 3) & 1);
        int digits[4] = { cur_sec / 600 % 10, cur_sec / 60 % 10, cur_sec % 60 / 10, cur_sec % 10 };
        for (int i = 0; i < 4; i++) gui_lcd_digit(ox + 382 + i * 26 + (i >= 2 ? 10 : 0), oy + 257, show ? digits[i] : -1);
        gui_rect(ox + 434, oy + 267, 4, 4, C_YELLOW);
        gui_rect(ox + 434, oy + 279, 4, 4, C_YELLOW);

        char length[16], frames[32], row3[24], row4[24];
        fmt_time(length, sizeof(length), tot_sec);
        snprintf(frames, sizeof(frames), "%d / %d", cur_frame, total_frames);
        gui_readout(ox + 512, oy + 254, 184, "LENGTH", length, C_WHITE);
        if (trk->format == FMT_MP3) {
            snprintf(row3, sizeof(row3), "-%d B", dec->last_main_data_begin);
            snprintf(row4, sizeof(row4), "%d / %d", dec->last_global_gain, dec->last_block_type);
            gui_readout(ox + 512, oy + 266, 184, "FRAME", frames, C_CYAN);
            gui_readout(ox + 512, oy + 278, 184, "BIT RESERVOIR", row3, C_YELLOW);
            gui_readout(ox + 512, oy + 290, 184, "GAIN / BLOCK", row4, C_LIME);
        } else {
            if (trk->is_float) snprintf(row3, sizeof(row3), "32-BIT FLOAT");
            else               snprintf(row3, sizeof(row3), "%d-BIT", trk->bits);
            fmt_size(row4, sizeof(row4), (double)trk->size);
            gui_readout(ox + 512, oy + 266, 184, "BLOCK", frames, C_CYAN);
            gui_readout(ox + 512, oy + 278, 184, "BIT DEPTH", row3, C_YELLOW);
            gui_readout(ox + 512, oy + 290, 184, "FILE SIZE", row4, C_LIME);
        }
    }

    gui_seekbar(&R_SEEK, (total_frames > 0) ? (float)cur_frame / (float)total_frames : 0.0f, tot_sec);
    gui_playback_modes();

    /* Bottom transport bar: the play button is the one bright control */
    char conv_label[16];
    if (g_conv.state == CONV_RUNNING) snprintf(conv_label, sizeof(conv_label), "%d%%", conv_overall(&g_conv) / 10);
    else                              snprintf(conv_label, sizeof(conv_label), "CONVERT");
    gui_control(&R_PREV, &BTN_DARK, &ICON_PREV, "PREV", C_ICE, "P");
    gui_control(&R_PLAY, &BTN_YELLOW, paused ? &ICON_PLAY : &ICON_PAUSE, paused ? "PLAY" : "PAUSE", C_OUTLINE, "SPACE");
    gui_control(&R_NEXT, &BTN_DARK, &ICON_NEXT, "NEXT", C_ICE, "N");
    gui_control(&R_OPEN, g_fbrowse.open ? &BTN_LIT : &BTN_DARK, &ICON_EJECT, "OPEN", C_CYAN, "O");
    gui_control(&R_LIST, g_pl_open ? &BTN_LIT : &BTN_DARK, &ICON_LIST, "LIST", C_YELLOW, "L");
    gui_control(&R_EQ, g_eq_open ? &BTN_LIT : &BTN_DARK, &ICON_EQ, "EQ", C_CYAN, "E");
    gui_control(&R_CONV, g_conv.open ? &BTN_LIT : &BTN_DARK, &ICON_CONVERT, conv_label, C_LIME, "C");
    gui_control(&R_QUIT, &BTN_DARK, &ICON_POWER, NULL, C_PINK, "Q");

    /* The art breaks out of the frame: helmet over the top-right edge, the
     * turning Earth on the top-left corner, a moon boulder over the bottom-right,
     * sparkles in the margin. Sparkles only change color and the Earth keeps its
     * disc, so the window shape taken from frame one holds. */
    static uint32_t earth[(EARTH_D + 2) * (EARTH_D + 2)];
    art_earth((float)fmod(now * 0.25, 2.0 * M_PI), earth);
    gui_sprite(&SPR_HERO, ox + 480, oy + 132 - SPR_HERO.h * 2, 2);
    gui_bitmap(earth, EARTH_D + 2, EARTH_D + 2, ox - 20, oy - 24, 2);
    gui_bitmap(g_dish, DISH_W + 2, DISH_H + 2, ox + 640, oy + 400, 2);
    /* the beacon (outline offset of one sprite pixel) blinks pink */
    gui_rect(ox + 640 + (g_dish_led_x + 1) * 2, oy + 400 + (g_dish_led_y + 1) * 2, 2, 2, (tick % 20 < 3) ? C_PINK : (tick % 20 < 5) ? C_RED_LO : METAL[3]);
    static const int16_t SPARKLES[5][2] = {
        { 64, -30 }, { 330, -40 }, { -18, 214 }, { PANEL_W + 16, 262 }, { 210, PANEL_H + 24 }
    };
    for (int i = 0; i < 5; i++) {
        int t = (int)((tick / 4 + i * 5) % 12);
        gui_sparkle(ox + SPARKLES[i][0], oy + SPARKLES[i][1], 4, t < 6 ? C_WHITE : C_CYAN, t < 3 ? C_PINK : C_WHITE);
    }

    /* A drag over the window: what letting go will do */
    if (g_dnd_over) {
        const char *text = g_pl_open ? "DROP TO ADD TO THE LIST" : "DROP TO PLAY";
        int w = TEXT_W(text, 2) + 28, x = ox + (PANEL_W - w) / 2, y = oy + 190;
        for (int i = 0; i < 2; i++) {
            gui_rect(ox + 6 + i * 2, oy + 6 + i * 2, PANEL_W - 12 - i * 4, 2, C_YELLOW);
            gui_rect(ox + 6 + i * 2, oy + PANEL_H - 8 - i * 2, PANEL_W - 12 - i * 4, 2, C_YELLOW);
            gui_rect(ox + 6 + i * 2, oy + 6 + i * 2, 2, PANEL_H - 12 - i * 4, C_YELLOW);
            gui_rect(ox + PANEL_W - 8 - i * 2, oy + 6 + i * 2, 2, PANEL_H - 12 - i * 4, C_YELLOW);
        }
        gui_rect(x, y, w, 36, C_OUTLINE);
        gui_rect(x + 2, y + 2, w - 4, 32, C_YELLOW);
        gui_text(x + 14, y + 11, text, C_OUTLINE, 2);
    }
}

/* The minimized player, a single row: transport, title, seek bar, time, a small
 * spectrum, and buttons to open a file, restore the full player, or quit */
static void render_bar_frame(const Mp3Decoder *dec, const Track *trk, int cur_frame, int total_frames,
                             int sample_rate, int paused) {
    double now = now_seconds();
    unsigned tick = (unsigned)(now * 20.0);
    if (g_pressed_frames > 0) g_pressed_frames--;
    spectrum_update(dec);
    memset(g_fb, 0, sizeof(uint32_t) * GUI_W * BAR_H);

    gui_rect(2, 0, BAR_W - 4, BAR_H, C_OUTLINE);
    gui_rect(0, 2, BAR_W, BAR_H - 4, C_OUTLINE);
    gui_rect(2, 2, BAR_W - 4, BAR_H - 4, C_RIM_LO);
    gui_dither_vgrad(4, 4, BAR_W - 8, BAR_H - 8, C_VOID, C_TITLEBAR);
    gui_rect(4, BAR_H - 6, BAR_W - 8, 2, C_YELLOW);
    static uint32_t earth[(EARTH_D + 2) * (EARTH_D + 2)];
    art_earth((float)fmod(now * 0.25, 2.0 * M_PI), earth);
    gui_bitmap(earth, EARTH_D + 2, EARTH_D + 2, 7, 6, 1);

    gui_control(&RB_PREV, &BTN_DARK, &ICON_PREV, NULL, C_ICE, NULL);
    gui_control(&RB_PLAY, &BTN_YELLOW, paused ? &ICON_PLAY : &ICON_PAUSE, NULL, C_OUTLINE, NULL);
    gui_control(&RB_NEXT, &BTN_DARK, &ICON_NEXT, NULL, C_ICE, NULL);

    int rate = sample_rate ? sample_rate : 44100;
    int cur_sec = (int)((cur_frame * 1152.0) / rate), tot_sec = (int)((total_frames * 1152.0) / rate);
    if (now < g_osd_until) gui_text(164, 9, g_osd, C_YELLOW, 1);
    else gui_marquee(164, 9, 364, trk->title, C_WHITE, 1, (tick % 120 < 2) ? 2 : 1, tick);
    gui_seekbar(&RB_SEEK, (total_frames > 0) ? (float)cur_frame / (float)total_frames : 0.0f, tot_sec);
    char now_str[16], total[20];
    fmt_time(now_str, sizeof(now_str), cur_sec);
    fmt_time(total, sizeof(total), tot_sec);
    int show = !paused || ((tick >> 3) & 1);
    if (show) gui_small(454, 28, now_str, C_WHITE);
    gui_small(454 + SMALL_W(now_str) + 2, 28, "/", C_MUTED);
    gui_small(454 + SMALL_W(now_str) + 10, 28, total, C_DIM);

    /* Twelve-band LED spectrum: each column shows the louder of two subbands */
    gui_screen(536, 6, 76, 32);
    for (int b = 0; b < 12; b++) {
        float v = fmaxf(g_spec_bar[2 * b], g_spec_bar[2 * b + 1]) * 9.0f / SPEC_SEGS;
        int lit = (int)(v + 0.5f);
        for (int k = 0; k < 9; k++) {
            uint32_t col = (k >= lit) ? C_SEG_OFF : (k >= 7) ? C_PINK : (k >= 5) ? C_ICE : (k >= 3) ? C_CYAN : C_BLUE;
            gui_rect(540 + b * 6, 33 - k * 3, 4, 2, col);
        }
    }
    gui_control(&RB_OPEN, &BTN_DARK, &ICON_EJECT, NULL, C_CYAN, NULL);
    gui_control(&RB_RESTORE, &BTN_DARK, &ICON_RESTORE, NULL, C_ICE, NULL);
    gui_control(&RB_CLOSE, &BTN_RED, &ICON_CLOSE, NULL, C_WHITE, NULL);
    if (g_dnd_over) {
        gui_rect(2, 2, BAR_W - 4, 2, C_YELLOW);
        gui_rect(2, BAR_H - 4, BAR_W - 4, 2, C_YELLOW);
    }
}

/* ============================================================================
 * X11 WINDOW DRIVER: THE RAW PROTOCOL OVER A UNIX SOCKET (XORG OR XWAYLAND)
 * ============================================================================ */

typedef struct {
    int mode;
    int x11_fd;
    uint32_t wid;
    uint32_t gcid;
    uint32_t root;
    uint32_t bar_wid;          /* the minimized player's window */
    uint32_t atom_delete;
    uint32_t atom_moveresize;
    uint32_t atom_state, atom_above, atom_sticky;
    uint8_t shape_opcode;      /* SHAPE extension major opcode, 0 if absent */
    uint8_t depth;
    int mapped;
    int screen_w;
    int main_x, main_y;        /* where the full player was, to put it back there */
    int n_mon;
    int16_t mon[8][4];         /* monitor rectangles: x, y, width, height */
    uint8_t inbuf[4096];
    int inlen;
    struct termios orig_term;
    int orig_stdin_flags;
    int stdin_eof;
    uint32_t res_base;
    /* Frames through shared memory (MIT-SHM) when the server offers it */
    uint8_t shm_opcode, shm_event;
    int shm_on, shm_busy;
    uint32_t shm_seg;
    uint32_t *shm_mem;
    double shm_sent;
    /* The keyboard's layout: keysyms per keycode */
    int min_keycode, max_keycode, syms_per_key;
    uint32_t *keymap;
    /* Drag and drop (XDND) */
    uint32_t xdnd_enter, xdnd_position, xdnd_status, xdnd_leave, xdnd_drop, xdnd_finished;
    uint32_t xdnd_selection, xdnd_copy, xdnd_uri_list, xdnd_prop;
    uint32_t atom_active;
    uint32_t dnd_source;
    int dnd_fetch;      /* the dropped data has arrived and waits to be read */
} GuiWindow;

/* 1=Pause, 3=Back 5 s, 4=Forward 5 s, 5=Quit, 6=OpenFile, 7=Toggle the top bar, 8=Toggle the
 * converter, 9=Converter button, 10+format=Pick output format, 20+i=Pick MP3
 * bitrate, 30=Convert the playing track, 31=Convert chosen files, 32=Choose files,
 * 40=Previous track, 41=Next track, 50=Toggle the playlist, 51=Clear it, 52=Add files to it,
 * 53=Toggle the big cover, 1000..1999=Seek (per mille), >=2000=Play list item (n - 2000),
 * <0=Remove list item (-n - 1) */
static int g_gui_action = 0;
static int g_full_repaint = 1;   /* the next frame sends every pixel */
static int g_input_seen;         /* the user did something: draw the next frame soon */

/* Show a button pushed in for a few frames */
static void gui_push(const GuiRect *r) {
    g_pressed = r;
    g_pressed_frames = 4;
}

/* Fire an action and show its button pushed in */
static void gui_press(const GuiRect *r, int action) {
    g_gui_action = action;
    gui_push(r);
}

/* Set while the left button, pressed on the volume wedge, is held down */
static int g_vol_drag;

/* Returns 0 when a left click hit no control, so the caller can drag the window instead */
static int handle_mouse_click(int button, int mx, int my) {
    g_vol_drag = 0;
    if (button == 4 || button == 5) {
        if (!g_bar_mode && g_pl_open && in_rect(&R_PL_PANEL, mx, my)) {
            g_pl.scroll += (button == 4) ? -3 : 3;
            pl_clamp_scroll();
            return 1;
        }
        if (!g_bar_mode && g_fbrowse.open && in_rect(&R_FB_PANEL, mx, my)) {
            g_fbrowse.scroll += (button == 4) ? -3 : 3;
            fb_clamp_scroll();
            return 1;
        }
        /* Over the equalizer the wheel raises or lowers the band under the pointer, 1 dB a notch */
        if (!g_bar_mode && g_eq_open && in_rect(&R_EQ_PANEL, mx, my)) {
            for (int b = 0; b < EQ_BANDS; b++) {
                GuiRect hit = PANEL_RECT(50 + b * 135, 160, 52, 120);
                if (!in_rect(&hit, mx, my)) continue;
                int gain = g_eq.gain_db[b] + (button == 4 ? 1 : -1);
                if (gain >= -12 && gain <= 12) {
                    g_eq.gain_db[b] = gain;
                    g_eq.dirty = 1;
                }
                g_eq_sel_band = b;
            }
            return 1;
        }
        /* The wheel turns the volume over the volume controls, and seeks 5 s anywhere else */
        if (g_bar_mode ? in_rect(&RB_VOL, mx, my) : (in_rect(&R_VOL, mx, my) || in_rect(&R_MUTE, mx, my)))
            set_volume(g_volume + (button == 4 ? 5 : -5));
        else
            g_gui_action = (button == 4) ? 4 : 3;
        return 1;
    }
    if (button == 3 && !g_bar_mode && g_pl_open && in_rect(&R_PL_LIST, mx, my)) {
        int row = (my - R_PL_LIST.y) / PL_ROW_H + g_pl.scroll;
        if (row < g_pl_matched_n) g_gui_action = -g_pl_matches[row] - 1;
        return 1;
    }
    if (button != 1) return 1;
    if (g_bar_mode) {
        if (in_rect(&RB_SEEK, mx, my)) { g_gui_action = 1000 + ((mx - RB_SEEK.x) * 1000) / RB_SEEK.w; return 1; }
        if (in_rect(&RB_PREV, mx, my))    { gui_press(&RB_PREV, 40); return 1; }
        if (in_rect(&RB_PLAY, mx, my))    { gui_press(&RB_PLAY, 1); return 1; }
        if (in_rect(&RB_NEXT, mx, my))    { gui_press(&RB_NEXT, 41); return 1; }
        if (in_rect(&RB_OPEN, mx, my))    { gui_press(&RB_OPEN, 6); return 1; }
        if (in_rect(&RB_RESTORE, mx, my)) { gui_press(&RB_RESTORE, 7); return 1; }
        if (in_rect(&RB_CLOSE, mx, my))   { g_gui_action = 5; return 1; }
        return 0;
    }
    if (in_rect(&R_SEEK, mx, my)) {
        int pct = ((mx - R_SEEK.x) * 1000) / R_SEEK.w;
        g_gui_action = 1000 + pct;
        return 1;
    }
    if (in_rect(&R_REPEAT, mx, my))  { gui_push(&R_REPEAT); cycle_repeat(); return 1; }
    if (in_rect(&R_SHUFFLE, mx, my)) { gui_push(&R_SHUFFLE); toggle_shuffle(); return 1; }
    if (in_rect(&R_MUTE, mx, my))    { gui_push(&R_MUTE); toggle_mute(); return 1; }
    if (in_rect(&R_VOL, mx, my))     { set_volume(volume_at(mx)); g_vol_drag = 1; return 1; }
    if (g_albumart.ok && in_rect(&R_ART, mx, my)) { g_gui_action = 53; return 1; }
    if (g_pl_open) {
        if (in_rect(&R_PL_CLOSE, mx, my)) { gui_press(&R_PL_CLOSE, 50); return 1; }
        if (in_rect(&R_PL_ADD, mx, my))   {
            g_fbrowse.open = 1;
            g_fbrowse.purpose = 1;
            g_pl_open = g_conv.open = g_eq_open = 0;
            if (!g_fbrowse.n) fbrowse_scan(g_fbrowse.dir[0] ? g_fbrowse.dir : ".");
            return 1;
        }
        if (in_rect(&R_PL_CLEAR, mx, my)) { gui_press(&R_PL_CLEAR, 51); return 1; }
        if (in_rect(&R_PL_LIST, mx, my)) {
            int row = (my - R_PL_LIST.y) / PL_ROW_H + g_pl.scroll;
            if (row < g_pl_matched_n) {
                int real_idx = g_pl_matches[row];
                g_gui_action = (mx >= R_PL_LIST.x + R_PL_LIST.w - 16) ? -real_idx - 1 : 2000 + real_idx;
            }
            return 1;
        }
        if (in_rect(&R_PL_BAR, mx, my) && g_pl_matched_n > PL_ROWS) {
            g_pl.scroll = (my - R_PL_BAR.y) * (g_pl_matched_n - PL_ROWS) / (R_PL_BAR.h - 1);
            return 1;
        }
    }
    if (g_fbrowse.open) {
        if (in_rect(&R_FB_CLOSE, mx, my)) { g_fbrowse.open = 0; return 1; }
        if (in_rect(&R_FB_UP, mx, my))    { fbrowse_go_parent(); return 1; }
        if (in_rect(&R_FB_HOME, mx, my))  { fbrowse_go_home(); return 1; }
        if (in_rect(&R_FB_ALL, mx, my))   { fbrowse_all(); return 1; }
        if (in_rect(&R_FB_LIST, mx, my)) {
            int row = (my - R_FB_LIST.y) / PL_ROW_H + g_fbrowse.scroll;
            if (row >= 0 && row < g_fbrowse.n) {
                fbrowse_activate(row);
                return 1;
            }
        }
        if (in_rect(&R_FB_BAR, mx, my) && g_fbrowse.n > PL_ROWS) {
            g_fbrowse.scroll = (my - R_FB_BAR.y) * (g_fbrowse.n - PL_ROWS) / (R_FB_BAR.h - 1);
            return 1;
        }
    }
    if (g_eq_open) {
        if (in_rect(&R_EQ_CLOSE, mx, my))  { g_eq_open = 0; return 1; }
        if (in_rect(&R_EQ_BYPASS, mx, my)) { g_eq.enabled = !g_eq.enabled; return 1; }
        if (in_rect(&R_EQ_FLAT, mx, my)) {
            for (int b = 0; b < EQ_BANDS; b++) g_eq.gain_db[b] = 0;
            g_eq.dirty = 1;
            return 1;
        }
        for (int p = 0; p < 4; p++) {
            if (in_rect(&R_EQ_PRESET[p], mx, my)) {
                static const int PRESETS[4][5] = {
                    { 6, 3, 0, 0, 1 },    /* Bass */
                    { 4, 2, -1, 2, 5 },   /* Rock */
                    { -2, 1, 4, 2, -1 },  /* Vocal */
                    { 5, 3, -1, 2, 4 }    /* Elec */
                };
                for (int b = 0; b < EQ_BANDS; b++) g_eq.gain_db[b] = PRESETS[p][b];
                g_eq.dirty = 1;
                return 1;
            }
        }
        for (int b = 0; b < EQ_BANDS; b++) {
            GuiRect hit = PANEL_RECT(50 + b * 135, 160, 52, 120);
            if (in_rect(&hit, mx, my)) {
                int gain = (PANEL_Y + 222 - my) * 12 / 44;
                if (gain > 12) gain = 12;
                if (gain < -12) gain = -12;
                g_eq.gain_db[b] = gain;
                g_eq.dirty = 1;
                g_eq_drag = b;
                g_eq_sel_band = b;
                return 1;
            }
        }
    }
    if (g_conv.open) {
        if (in_rect(&R_CV_CLOSE, mx, my)) { gui_press(&R_CV_CLOSE, 8); return 1; }
        if (in_rect(&R_CV_GO, mx, my))    { gui_press(&R_CV_GO, 9); return 1; }
        if (in_rect(&R_CV_SRC[0], mx, my)) { gui_press(&R_CV_SRC[0], 30); return 1; }
        if (in_rect(&R_CV_SRC[1], mx, my)) { gui_press(&R_CV_SRC[1], 31); return 1; }
        if (g_conv.use_files && in_rect(&R_CV_CHOOSE, mx, my)) { gui_press(&R_CV_CHOOSE, 32); return 1; }
        for (int i = 0; i < FMT_COUNT; i++)
            if (in_rect(&R_CV_FMT[i], mx, my)) { gui_press(&R_CV_FMT[i], 10 + FMT_ORDER[i]); return 1; }
        for (int i = 0; i < 7 && g_conv.format == FMT_MP3; i++)
            if (in_rect(&R_CV_KBPS[i], mx, my)) { gui_press(&R_CV_KBPS[i], 20 + i); return 1; }
    }
    if (in_rect(&R_CONV, mx, my))  {
        gui_press(&R_CONV, 8);
        if (g_conv.open) g_pl_open = g_eq_open = g_fbrowse.open = 0;
        return 1;
    }
    if (in_rect(&R_LIST, mx, my))  {
        g_pl_open = !g_pl_open;
        if (g_pl_open) {
            g_conv.open = g_eq_open = g_fbrowse.open = 0;
            pl_show_current();
        }
        return 1;
    }
    if (in_rect(&R_EQ, mx, my))    {
        g_eq_open = !g_eq_open;
        if (g_eq_open) g_pl_open = g_conv.open = g_fbrowse.open = 0;
        return 1;
    }
    if (in_rect(&R_PREV, mx, my))  { gui_press(&R_PREV, 40); return 1; }
    if (in_rect(&R_PLAY, mx, my))  { gui_press(&R_PLAY, 1); return 1; }
    if (in_rect(&R_NEXT, mx, my))  { gui_press(&R_NEXT, 41); return 1; }
    if (in_rect(&R_OPEN, mx, my))  {
        g_fbrowse.open = !g_fbrowse.open;
        g_fbrowse.purpose = 0;
        if (g_fbrowse.open) {
            g_pl_open = g_conv.open = g_eq_open = 0;
            if (!g_fbrowse.n) fbrowse_scan(g_fbrowse.dir[0] ? g_fbrowse.dir : ".");
        }
        return 1;
    }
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
static void x11_set_property(GuiWindow *win, uint32_t wid, uint32_t prop, uint32_t type, int format,
                             const void *data, uint32_t n_items) {
    uint8_t req[128];
    uint32_t data_bytes = n_items * (uint32_t)(format / 8);
    uint16_t words = (uint16_t)(6 + (data_bytes + 3) / 4);
    if ((size_t)words * 4 > sizeof(req)) return;
    memset(req, 0, sizeof(req));
    req[0] = 18;
    *(uint16_t *)&req[2]  = words;
    *(uint32_t *)&req[4]  = wid;
    *(uint32_t *)&req[8]  = prop;
    *(uint32_t *)&req[12] = type;
    req[16] = (uint8_t)format;
    *(uint32_t *)&req[20] = n_items;
    memcpy(&req[24], data, data_bytes);
    x11_send(win->x11_fd, req, (size_t)words * 4);
}

/* The window on screen: the full player or the top bar */
static uint32_t gui_active_wid(const GuiWindow *win) {
    return g_bar_mode ? win->bar_wid : win->wid;
}

/* WM_NORMAL_HINTS: a fixed size, plus a position for the WM to honour when use_pos */
static void x11_size_hints(GuiWindow *win, uint32_t wid, int w, int h, int x, int y, int use_pos) {
    uint32_t hints[18];
    memset(hints, 0, sizeof(hints));
    hints[0] = (1 << 4) | (1 << 5) | (use_pos ? (1 << 0) | (1 << 2) : 0); /* PMinSize PMaxSize [USPosition PPosition] */
    hints[1] = (uint32_t)x;
    hints[2] = (uint32_t)y;
    hints[3] = hints[5] = hints[7] = (uint32_t)w;
    hints[4] = hints[6] = hints[8] = (uint32_t)h;
    x11_set_property(win, wid, 40 /* WM_NORMAL_HINTS */, 41 /* WM_SIZE_HINTS */, 32, hints, 18);
}

/* SendEvent (opcode 25) of a format-32 ClientMessage about our window to the
 * root window, where the window manager listens for EWMH / ICCCM requests */
static void x11_send_wm_message(GuiWindow *win, uint32_t type, const uint32_t data[5]) {
    uint32_t pkt[11];
    pkt[0] = 25 | (11 << 16);
    pkt[1] = win->root;
    pkt[2] = (1 << 19) | (1 << 20); /* SubstructureNotify | SubstructureRedirect */
    pkt[3] = 33 | (32 << 8);        /* ClientMessage, format 32 */
    pkt[4] = gui_active_wid(win);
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
    req[5] = 1;                    /* ShapeClip */
    x11_send(win->x11_fd, req, 16 + (size_t)n * 8);
    free(req);
}

/* The bar's shape: a rectangle with notched corners like the rest of the art */
static void x11_shape_bar(GuiWindow *win) {
    if (!win->shape_opcode) return;
    uint8_t req[32];
    uint16_t *rc = (uint16_t *)(req + 16);
    req[0] = win->shape_opcode;
    req[1] = 1;                    /* ShapeRectangles */
    *(uint16_t *)&req[2] = 8;
    req[4] = req[5] = req[6] = req[7] = 0; /* ShapeSet, ShapeBounding, UnSorted */
    *(uint32_t *)&req[8] = win->bar_wid;
    *(uint32_t *)&req[12] = 0;
    rc[0] = 2; rc[1] = 0; rc[2] = BAR_W - 4; rc[3] = BAR_H;
    rc[4] = 0; rc[5] = 2; rc[6] = BAR_W;     rc[7] = BAR_H - 4;
    x11_send(win->x11_fd, req, sizeof(req));
    req[5] = 1;                    /* ShapeClip */
    x11_send(win->x11_fd, req, sizeof(req));
}

static int x11_try_handshake(int dpy_num, int use_cookie, GuiWindow *win) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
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
    win->res_base        = res_base;
    win->min_keycode     = setup[26];
    win->max_keycode     = setup[27];
    win->depth           = setup[screen_off + 38];
    win->screen_w        = *(uint16_t *)&setup[screen_off + 20];

    /* A 32-bit TrueColor (ARGB) visual, if the server has one: then the cut-away
     * margin is transparent in the pixels themselves, not only through the window
     * shape, which some compositor paths (window previews, effects) ignore */
    uint32_t argb_visual = 0;
    size_t at = screen_off + 40;
    for (int d = 0; d < setup[screen_off + 39] && at + 8 <= body_bytes; d++) {
        int depth = setup[at], n_visuals = *(uint16_t *)&setup[at + 2];
        at += 8;
        for (int v = 0; v < n_visuals && at + 24 <= body_bytes; v++, at += 24)
            if (depth == 32 && !argb_visual && setup[at + 4] == 4 /* TrueColor */ &&
                *(uint32_t *)&setup[at + 8] == 0xFF0000 && *(uint32_t *)&setup[at + 16] == 0xFF)
                argb_visual = *(uint32_t *)&setup[at];
    }
    free(setup);

    win->x11_fd = fd;
    win->wid    = res_base | 1;
    win->gcid   = res_base | 2;
    win->bar_wid = res_base | 3;
    win->root   = root_win;

    /* CreateWindow (both windows) + CreateGC. An ARGB window is a different depth
     * from the root, so it needs its own colormap and an explicit border pixel. */
    uint32_t events = 0x00008065; /* KeyPress | ButtonPress | LeaveWindow | PointerMotion | Exposure */
    uint32_t colormap = res_base | 4;
    if (argb_visual) {
        uint32_t cm[4] = { 78 | (4u << 16), colormap, root_win, argb_visual }; /* CreateColormap, alloc None */
        if (!x11_send(fd, cm, sizeof(cm))) { close(fd); return 0; }
        win->depth = 32;
    }
    for (int k = 0; k < 2; k++) {
        uint32_t pkt[12];
        int n = 8;
        pkt[1] = k ? win->bar_wid : win->wid;
        pkt[2] = root_win;
        pkt[3] = k ? 0 : (120 | (120 << 16));
        pkt[4] = k ? (BAR_W | (BAR_H << 16)) : (GUI_W | (GUI_H << 16));
        pkt[5] = 0 | (1 << 16);    /* no border, InputOutput */
        pkt[6] = argb_visual ? argb_visual : root_visual;
        if (argb_visual) {
            pkt[7] = 0x2 | 0x8 | 0x800 | 0x2000; /* BackPixel | BorderPixel | EventMask | Colormap */
            pkt[n++] = 0;          /* transparent background */
            pkt[n++] = 0;
            pkt[n++] = events;
            pkt[n++] = colormap;
        } else {
            pkt[7] = 0x2 | 0x800;  /* BackPixel | EventMask */
            pkt[n++] = black_pixel;
            pkt[n++] = events;
        }
        pkt[0] = 1 | ((uint32_t)win->depth << 8) | ((uint32_t)n << 16);
        if (!x11_send(fd, pkt, (size_t)n * 4)) { close(fd); return 0; }
    }
    uint32_t gc[4] = { 55 | (4u << 16), win->gcid, win->wid, 0 };
    if (!x11_send(fd, gc, sizeof(gc))) { close(fd); return 0; }

    /* Window title, fixed size hints and the WM close-button protocol */
    const char *title = "MP3 Player";
    uint32_t atom_protocols = x11_intern_atom(fd, "WM_PROTOCOLS");
    win->atom_delete = x11_intern_atom(fd, "WM_DELETE_WINDOW");
    /* No WM title bar or border: the player draws its own frame and the art
     * pokes out of it, so the window is shaped instead (see x11_apply_shape) */
    uint32_t atom_motif = x11_intern_atom(fd, "_MOTIF_WM_HINTS");
    uint32_t motif[5] = { 2 /* MWM_HINTS_DECORATIONS */, 0, 0 /* none */, 0, 0 };
    for (int k = 0; k < 2; k++) {
        uint32_t w = k ? win->bar_wid : win->wid;
        x11_set_property(win, w, 39 /* WM_NAME */, 31 /* STRING */, 8, title, (uint32_t)strlen(title));
        x11_size_hints(win, w, k ? BAR_W : GUI_W, k ? BAR_H : GUI_H, 0, 0, 0);
        if (atom_protocols && win->atom_delete)
            x11_set_property(win, w, atom_protocols, 4 /* ATOM */, 32, &win->atom_delete, 1);
        if (atom_motif) x11_set_property(win, w, atom_motif, atom_motif, 32, motif, 5);
    }
    /* Disable KWin server-side shadow and inactive outline completely by advertising
     * zero client shadow parameters (12 zero cardinals: 8 pixmaps = 0, 4 paddings = 0). */
    uint32_t atom_kde_shadow = x11_intern_atom(fd, "_KDE_NET_WM_SHADOW");
    if (atom_kde_shadow) {
        uint32_t zero_shadow[12] = { 0 };
        x11_set_property(win, win->wid, atom_kde_shadow, 6 /* CARDINAL */, 32, zero_shadow, 12);
        x11_set_property(win, win->bar_wid, atom_kde_shadow, 6 /* CARDINAL */, 32, zero_shadow, 12);
    }
    /* Utility window type prevents window manager from enforcing default app borders,
     * server shadows, or inactive window dimming boxes on shaped ARGB windows. */
    uint32_t atom_type = x11_intern_atom(fd, "_NET_WM_WINDOW_TYPE");
    uint32_t atom_type_util = x11_intern_atom(fd, "_NET_WM_WINDOW_TYPE_UTILITY");
    if (atom_type && atom_type_util) {
        x11_set_property(win, win->wid, atom_type, 4 /* ATOM */, 32, &atom_type_util, 1);
        x11_set_property(win, win->bar_wid, atom_type, 4 /* ATOM */, 32, &atom_type_util, 1);
    }
    win->atom_moveresize = x11_intern_atom(fd, "_NET_WM_MOVERESIZE");
    win->atom_state      = x11_intern_atom(fd, "_NET_WM_STATE");
    win->atom_above      = x11_intern_atom(fd, "_NET_WM_STATE_ABOVE");
    win->atom_sticky     = x11_intern_atom(fd, "_NET_WM_STATE_STICKY");
    win->shape_opcode    = x11_query_extension(fd, "SHAPE");
    x11_shape_bar(win);
    win->atom_active     = x11_intern_atom(fd, "_NET_ACTIVE_WINDOW");

    /* Files can be dragged onto either window */
    uint32_t xdnd_aware = x11_intern_atom(fd, "XdndAware"), xdnd_version = 5;
    win->xdnd_enter      = x11_intern_atom(fd, "XdndEnter");
    win->xdnd_position   = x11_intern_atom(fd, "XdndPosition");
    win->xdnd_status     = x11_intern_atom(fd, "XdndStatus");
    win->xdnd_leave      = x11_intern_atom(fd, "XdndLeave");
    win->xdnd_drop       = x11_intern_atom(fd, "XdndDrop");
    win->xdnd_finished   = x11_intern_atom(fd, "XdndFinished");
    win->xdnd_selection  = x11_intern_atom(fd, "XdndSelection");
    win->xdnd_copy       = x11_intern_atom(fd, "XdndActionCopy");
    win->xdnd_uri_list   = x11_intern_atom(fd, "text/uri-list");
    win->xdnd_prop       = x11_intern_atom(fd, "MP3_PLAYER_DROP");
    if (xdnd_aware) {
        x11_set_property(win, win->wid, xdnd_aware, 4 /* ATOM */, 32, &xdnd_version, 1);
        x11_set_property(win, win->bar_wid, xdnd_aware, 4 /* ATOM */, 32, &xdnd_version, 1);
    }

    /* Monitor rectangles (RandR 1.5 GetMonitors), so the top bar goes to the top
     * of the monitor the player is on rather than the top of the whole desktop */
    uint8_t randr = x11_query_extension(fd, "RANDR");
    uint32_t version[3] = { randr | (0u << 8) | (3u << 16), 1, 5 }; /* RRQueryVersion 1.5 */
    uint8_t rep[32];
    if (randr && x11_send(fd, version, sizeof(version)) && x11_recv_all(fd, rep, 32) && rep[0] == 1 &&
        *(uint32_t *)&rep[8] == 1 && *(uint32_t *)&rep[12] >= 5) {
        uint32_t get[3] = { randr | (42u << 8) | (3u << 16), root_win, 1 }; /* RRGetMonitors, active only */
        if (x11_send(fd, get, sizeof(get)) && x11_recv_all(fd, rep, 32) && rep[0] == 1) {
            size_t extra = (size_t)(*(uint32_t *)&rep[4]) * 4;
            uint8_t *body = (uint8_t *)malloc(extra + 1);
            if (body && x11_recv_all(fd, body, extra)) {
                int count = (int)*(uint32_t *)&rep[12];
                size_t off = 0;
                for (int m = 0; m < count && win->n_mon < 8 && off + 24 <= extra; m++) {
                    memcpy(win->mon[win->n_mon++], body + off + 8, 4 * sizeof(int16_t));
                    off += 24 + 4 * (size_t)*(uint16_t *)&body[off + 6];
                }
            }
            free(body);
        }
    }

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

static void x11_after_connect(GuiWindow *win);

static void gui_init(GuiWindow *win) {
    memset(win, 0, sizeof(*win));
    win->x11_fd = -1;
    if (x11_raw_connect(win)) {
        x11_after_connect(win);
    } else {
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

/* The symbol on a key in the current layout. Layouts without Latin letters fall back
 * to the key's place on a standard keyboard, so O still opens and Q still quits. */
static uint32_t x11_keysym(const GuiWindow *win, int keycode, int state) {
    uint32_t sym = 0;
    if (win->keymap && keycode >= win->min_keycode && keycode <= win->max_keycode) {
        const uint32_t *row = &win->keymap[(size_t)(keycode - win->min_keycode) * win->syms_per_key];
        sym = (state & 1) && win->syms_per_key > 1 && row[1] ? row[1] : row[0];
    }
    if (sym >= 'A' && sym <= 'Z') sym += 32;
    if (sym == 0 || (sym >= 0x100 && sym < 0xFF00)) {
        switch (keycode) {
        case 65: return ' ';
        case 32: return 'o';
        case 33: return 'p';
        case 57: return 'n';
        case 58: return 'm';
        case 54: return 'c';
        case 46: return 'l';
        case 38: return 'a';
        case 27: return 'r';
        case 39: return 's';
        case 24: return 'q';
        default: break;
        }
    }
    return sym;
}

/* A 32-byte ClientMessage to another window */
static void x11_send_client(GuiWindow *win, uint32_t dest, uint32_t type, const uint32_t data[5]) {
    uint8_t pkt[44];
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 25; /* SendEvent, no propagation, empty event mask */
    *(uint16_t *)&pkt[2] = 11;
    *(uint32_t *)&pkt[4] = dest;
    uint8_t *ev = &pkt[12];
    ev[0] = 33;
    ev[1] = 32;
    *(uint32_t *)&ev[4] = dest;
    *(uint32_t *)&ev[8] = type;
    memcpy(&ev[12], data, 20);
    x11_send(win->x11_fd, pkt, sizeof(pkt));
}

/* The other half of a drop: tell the source it can let go of its data */
static void x11_dnd_finish(GuiWindow *win, int accepted) {
    if (!win->dnd_source) return;
    uint32_t data[5] = { gui_active_wid(win), accepted ? 1u : 0u, accepted ? win->xdnd_copy : 0u, 0, 0 };
    x11_send_client(win, win->dnd_source, win->xdnd_finished, data);
    win->dnd_source = 0;
}

static void x11_handle_client_message(GuiWindow *win, const uint8_t *ev) {
    uint32_t type = *(const uint32_t *)&ev[8];
    const uint32_t *d = (const uint32_t *)&ev[12];
    if (type && type == win->xdnd_enter) {
        win->dnd_source = d[0];
        g_dnd_over = 1;
    } else if (type && type == win->xdnd_position) {
        uint32_t reply[5] = { gui_active_wid(win), 1 /* accepted */, 0, 0, win->xdnd_copy };
        win->dnd_source = d[0];
        g_dnd_over = 1;
        x11_send_client(win, d[0], win->xdnd_status, reply);
    } else if (type && type == win->xdnd_leave) {
        win->dnd_source = 0;
        g_dnd_over = 0;
    } else if (type && type == win->xdnd_drop) {
        win->dnd_source = d[0];
        g_dnd_over = 0;
        uint32_t req[6] = { 24 | (6u << 16), gui_active_wid(win), win->xdnd_selection, win->xdnd_uri_list, win->xdnd_prop, d[2] }; /* ConvertSelection */
        x11_send(win->x11_fd, req, sizeof(req));
    } else if (win->atom_delete && d[0] == win->atom_delete) {
        g_gui_action = 5;
    }
}

static void x11_handle_event(GuiWindow *win, const uint8_t *ev) {
    uint8_t code = ev[0] & 0x7F;
    if (win->shm_event && code == win->shm_event) { /* ShmCompletion */
        win->shm_busy = 0;
        return;
    }
    g_input_seen = 1;
    if (code == 0) {              /* Error */
        fprintf(stderr, "X11 error %d on request %d.%d\n", ev[1], ev[10], *(const uint16_t *)&ev[8]);
    } else if (code == 4 || code == 6) { /* ButtonPress, MotionNotify */
        g_mouse_x = *(const int16_t *)&ev[24];
        g_mouse_y = *(const int16_t *)&ev[26];
        if (code == 4 && !handle_mouse_click(ev[1], g_mouse_x, g_mouse_y))
            x11_begin_move(win, *(const int16_t *)&ev[20], *(const int16_t *)&ev[22]);
        /* Dragging along the volume wedge with the left button (state Button1Mask) */
        if (code == 6 && g_vol_drag) {
            if (*(const uint16_t *)&ev[28] & 0x100) set_volume(volume_at(g_mouse_x));
            else g_vol_drag = 0;
        }
        if (code == 6 && g_eq_drag >= 0 && g_eq_drag < EQ_BANDS) {
            if (*(const uint16_t *)&ev[28] & 0x100) {
                int gain = (PANEL_Y + 222 - g_mouse_y) * 12 / 44;
                if (gain > 12) gain = 12;
                if (gain < -12) gain = -12;
                g_eq.gain_db[g_eq_drag] = gain;
                g_eq.dirty = 1;
            } else {
                g_eq_drag = -1;
            }
        }
    } else if (code == 5) {       /* ButtonRelease */
        g_vol_drag = 0;
        g_eq_drag = -1;
    } else if (code == 8) {       /* LeaveNotify */
        g_mouse_x = g_mouse_y = -1;
    } else if (code == 2) {
        uint32_t key = x11_keysym(win, ev[1], *(const uint16_t *)&ev[28]);
        int bar = g_bar_mode;

        if (g_pl_filtering && !bar) {
            if (key == 0xFF1B) { /* Esc */
                g_pl_filtering = 0;
                g_pl_filter[0] = '\0';
                pl_update_filter();
                return;
            }
            if (key == 0xFF08) { /* Backspace */
                size_t flen = strlen(g_pl_filter);
                if (flen > 0) {
                    g_pl_filter[flen - 1] = '\0';
                    pl_update_filter();
                }
                return;
            }
            if (key == 0xFF0D) { /* Enter */
                if (g_pl_matched_n > 0) {
                    int real_idx = g_pl_matches[0];
                    pl_set_cur(real_idx);
                    if (engine_jump(real_idx, 0)) g_eng.paused = 0;
                }
                g_pl_filtering = 0;
                return;
            }
            if (key == 0xFF52) { /* Up */
                if (g_pl.scroll > 0) g_pl.scroll--;
                return;
            }
            if (key == 0xFF54) { /* Down */
                int top = g_pl_matched_n - PL_ROWS;
                if (g_pl.scroll < top) g_pl.scroll++;
                return;
            }
            if (key >= 32 && key <= 126) {
                size_t flen = strlen(g_pl_filter);
                if (flen + 1 < sizeof(g_pl_filter)) {
                    g_pl_filter[flen] = (char)key;
                    g_pl_filter[flen + 1] = '\0';
                    g_pl.scroll = 0;
                    pl_update_filter();
                }
                return;
            }
            return;
        }

        if (g_fbrowse.open && !bar) {
            if (key == 0xFF1B) { /* Esc */
                g_fbrowse.open = 0;
                return;
            }
            if (key == 0xFF08) { /* Backspace */
                fbrowse_go_parent();
                return;
            }
            if (key == 0xFF52) { /* Up */
                if (g_fbrowse.sel > 0) {
                    g_fbrowse.sel--;
                    if (g_fbrowse.sel < g_fbrowse.scroll) g_fbrowse.scroll = g_fbrowse.sel;
                }
                return;
            }
            if (key == 0xFF54) { /* Down */
                if (g_fbrowse.sel + 1 < g_fbrowse.n) {
                    g_fbrowse.sel++;
                    if (g_fbrowse.sel >= g_fbrowse.scroll + PL_ROWS) g_fbrowse.scroll = g_fbrowse.sel - PL_ROWS + 1;
                }
                return;
            }
            if (key == 0xFF55) { /* PageUp */
                g_fbrowse.scroll -= PL_ROWS;
                if (g_fbrowse.scroll < 0) g_fbrowse.scroll = 0;
                g_fbrowse.sel = g_fbrowse.scroll;
                return;
            }
            if (key == 0xFF56) { /* PageDown */
                int top = g_fbrowse.n - PL_ROWS;
                if (top < 0) top = 0;
                g_fbrowse.scroll += PL_ROWS;
                if (g_fbrowse.scroll > top) g_fbrowse.scroll = top;
                g_fbrowse.sel = g_fbrowse.scroll;
                return;
            }
            if (key == 0xFF0D) { /* Enter */
                fbrowse_activate(g_fbrowse.sel);
                return;
            }
        }

        if (g_eq_open && !bar) {
            if (key == 0xFF1B) { /* Esc */
                g_eq_open = 0;
                return;
            }
            if (key == 0xFF51) { /* Left */
                if (g_eq_sel_band > 0) g_eq_sel_band--;
                return;
            }
            if (key == 0xFF53) { /* Right */
                if (g_eq_sel_band + 1 < EQ_BANDS) g_eq_sel_band++;
                return;
            }
            if (key == 0xFF52) { /* Up */
                if (g_eq.gain_db[g_eq_sel_band] < 12) {
                    g_eq.gain_db[g_eq_sel_band]++;
                    g_eq.dirty = 1;
                }
                return;
            }
            if (key == 0xFF54) { /* Down */
                if (g_eq.gain_db[g_eq_sel_band] > -12) {
                    g_eq.gain_db[g_eq_sel_band]--;
                    g_eq.dirty = 1;
                }
                return;
            }
            if (key == 'f' || key == 'F') {
                for (int b = 0; b < EQ_BANDS; b++) g_eq.gain_db[b] = 0;
                g_eq.dirty = 1;
                return;
            }
        }

        switch (key) {
        case ' ':        gui_press(bar ? &RB_PLAY : &R_PLAY, 1); break;
        case 'o':
            if (bar) gui_press(&RB_OPEN, 6);
            else {
                g_fbrowse.open = !g_fbrowse.open;
                g_fbrowse.purpose = 0;
                if (g_fbrowse.open) {
                    g_pl_open = g_conv.open = g_eq_open = 0;
                    if (!g_fbrowse.n) fbrowse_scan(g_fbrowse.dir[0] ? g_fbrowse.dir : ".");
                }
            }
            break;
        case '/':
            if (!bar) {
                if (!g_pl_open) { g_pl_open = 1; g_conv.open = g_eq_open = g_fbrowse.open = 0; }
                g_pl_filtering = 1;
                g_pl_filter[0] = '\0';
                pl_update_filter();
            }
            break;
        case 'e':
            if (!bar) {
                g_eq_open = !g_eq_open;
                if (g_eq_open) g_pl_open = g_conv.open = g_fbrowse.open = 0;
            }
            break;
        case 0xFF51:     g_gui_action = 3; break;                         /* Left = 5 s back */
        case 0xFF53:     g_gui_action = 4; break;                         /* Right = 5 s forward */
        case 'p':        gui_press(bar ? &RB_PREV : &R_PREV, 40); break;  /* Previous track */
        case 'n':        gui_press(bar ? &RB_NEXT : &R_NEXT, 41); break;  /* Next track */
        case 'm':        gui_press(bar ? &RB_RESTORE : &R_MIN, 7); break; /* Mini bar */
        case 'c':        if (!bar) { gui_press(&R_CONV, 8); if (g_conv.open) g_pl_open = g_eq_open = g_fbrowse.open = 0; } break;
        case 'l':        if (!bar) { gui_press(&R_LIST, 50); if (g_pl_open) g_conv.open = g_eq_open = g_fbrowse.open = 0; } break;
        case 'a':        if (!bar && g_albumart.ok) g_gui_action = 53; break; /* Big cover */
        case 0xFF52: case '+': case '=': case 0xFFAB: set_volume(g_volume + 5); break; /* Up, +, keypad + */
        case 0xFF54: case '-': case 0xFFAD:           set_volume(g_volume - 5); break; /* Down, -, keypad - */
        case 'r':        if (!bar) gui_push(&R_REPEAT); cycle_repeat(); break;
        case 's':        if (!bar) gui_push(&R_SHUFFLE); toggle_shuffle(); break;
        case 0xFF55:     if (g_pl_open) { g_pl.scroll -= PL_ROWS; pl_clamp_scroll(); } break; /* Page Up */
        case 0xFF56:     if (g_pl_open) { g_pl.scroll += PL_ROWS; pl_clamp_scroll(); } break; /* Page Down */
        case 0xFFFF:     /* Delete: the list row under the pointer */
            if (g_pl_open && !bar && in_rect(&R_PL_LIST, g_mouse_x, g_mouse_y)) {
                int row = (g_mouse_y - R_PL_LIST.y) / PL_ROW_H + g_pl.scroll;
                if (row < g_pl_matched_n) g_gui_action = -g_pl_matches[row] - 1;
            }
            break;
        case 0x1008FF14: g_gui_action = 1; break;                         /* Media keys, when they reach us */
        case 0x1008FF16: g_gui_action = 40; break;
        case 0x1008FF17: g_gui_action = 41; break;
        case 0xFF1B:     /* Esc closes a panel, else quits */
            if (g_conv.open && !bar) gui_press(&R_CV_CLOSE, 8);
            else if (g_pl_open && !bar) {
                if (g_pl_filtering || g_pl_filter[0]) {
                    g_pl_filtering = 0;
                    g_pl_filter[0] = '\0';
                    pl_update_filter();
                } else {
                    gui_press(&R_PL_CLOSE, 50);
                }
            } else if (g_fbrowse.open && !bar) g_fbrowse.open = 0;
            else if (g_eq_open && !bar) g_eq_open = 0;
            else g_gui_action = 5;
            break;
        case 'q':        g_gui_action = 5; break;
        default: break;
        }
    } else if (code == 12) {      /* Expose */
        g_full_repaint = 1;
    } else if (code == 31) {      /* SelectionNotify: the dropped data, as promised */
        if (*(const uint32_t *)&ev[20] == win->xdnd_prop) win->dnd_fetch = 1;
        else x11_dnd_finish(win, 0);
    } else if (code == 33) {
        x11_handle_client_message(win, ev);
    } else if (code == 34) {      /* MappingNotify: the keyboard layout changed */
        win->syms_per_key = -1;
    }
}

/* Send a request and wait for its 32-byte reply, handling any events queued ahead of it */
static int x11_roundtrip(GuiWindow *win, const void *req, size_t len, uint8_t rep[32]) {
    if (!x11_send(win->x11_fd, req, len)) return 0;
    for (;;) {
        while (win->inlen >= 32) {
            uint8_t type = win->inbuf[0];
            if (type == 1) memcpy(rep, win->inbuf, 32);
            else           x11_handle_event(win, win->inbuf);
            memmove(win->inbuf, win->inbuf + 32, (size_t)win->inlen - 32);
            win->inlen -= 32;
            if (type <= 1) return type == 1; /* reply, or the request's error */
        }
        ssize_t r = recv(win->x11_fd, win->inbuf + win->inlen, sizeof(win->inbuf) - (size_t)win->inlen, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return 0;
        win->inlen += (int)r;
    }
}

/* Like x11_roundtrip, for a reply longer than 32 bytes: *body gets a malloc'd copy of
 * what follows the first 32, and *body_len its size */
static int x11_roundtrip_long(GuiWindow *win, const void *req, size_t len, uint8_t rep[32], uint8_t **body, size_t *body_len) {
    *body = NULL;
    *body_len = 0;
    if (!x11_send(win->x11_fd, req, len)) return 0;
    for (;;) {
        while (win->inlen >= 32) {
            uint8_t type = win->inbuf[0];
            if (type == 1) {
                memcpy(rep, win->inbuf, 32);
                size_t extra = (size_t)(*(uint32_t *)&rep[4]) * 4, have = (size_t)win->inlen - 32;
                if (have > extra) have = extra;
                uint8_t *b = (uint8_t *)malloc(extra + 1);
                if (!b) return 0;
                memcpy(b, win->inbuf + 32, have);
                memmove(win->inbuf, win->inbuf + 32 + have, (size_t)win->inlen - 32 - have);
                win->inlen -= (int)(32 + have);
                if (have < extra && !x11_recv_all(win->x11_fd, b + have, extra - have)) { free(b); return 0; }
                b[extra] = '\0';
                *body = b;
                *body_len = extra;
                return 1;
            }
            x11_handle_event(win, win->inbuf);
            memmove(win->inbuf, win->inbuf + 32, (size_t)win->inlen - 32);
            win->inlen -= 32;
            if (type == 0) return 0;
        }
        ssize_t r = recv(win->x11_fd, win->inbuf + win->inlen, sizeof(win->inbuf) - (size_t)win->inlen, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return 0;
        win->inlen += (int)r;
    }
}

/* Keys are read through the server's keyboard mapping, so shortcuts follow the
 * symbols printed on the keys rather than their positions */
static void x11_load_keymap(GuiWindow *win) {
    win->syms_per_key = 1;
    int count = win->max_keycode - win->min_keycode + 1;
    if (count <= 0) return;
    uint32_t req[2] = { 101 | (2u << 16), (uint32_t)win->min_keycode | ((uint32_t)count << 8) }; /* GetKeyboardMapping */
    uint8_t rep[32], *body;
    size_t len;
    if (!x11_roundtrip_long(win, req, sizeof(req), rep, &body, &len)) return;
    if (rep[1] > 0 && len >= (size_t)rep[1] * count * 4) {
        free(win->keymap);
        win->keymap = (uint32_t *)body;
        win->syms_per_key = rep[1];
    } else {
        free(body);
    }
}

/* MIT-SHM: frames go through memory shared with the server instead of through the
 * socket. Anything going wrong (a remote server, say) just leaves it off. */
static void x11_shm_setup(GuiWindow *win) {
    uint8_t rep[32];
    if (!x11_named_request(win->x11_fd, 98, "MIT-SHM", rep) || !rep[8]) return;
    int id = shmget(IPC_PRIVATE, sizeof(g_fb), IPC_CREAT | 0600);
    if (id < 0) return;
    void *mem = shmat(id, NULL, 0);
    if (mem == (void *)-1) { shmctl(id, IPC_RMID, NULL); return; }
    win->shm_opcode = rep[9];
    win->shm_event = rep[10];
    win->shm_seg = win->res_base | 5;
    uint32_t attach[4] = { (uint32_t)win->shm_opcode | (1u << 8) | (4u << 16), win->shm_seg, (uint32_t)id, 1 /* read only */ };
    uint32_t sync[1] = { 43 | (1u << 16) }; /* GetInputFocus: its reply follows any error from the attach */
    int ok = x11_send(win->x11_fd, attach, sizeof(attach)) && x11_roundtrip(win, sync, sizeof(sync), rep);
    if (!ok) x11_roundtrip(win, sync, 0, rep); /* the error came first: the reply is still on its way */
    shmctl(id, IPC_RMID, NULL); /* goes away by itself once both sides detach, even after a crash */
    if (ok) {
        win->shm_mem = (uint32_t *)mem;
        win->shm_on = 1;
    } else {
        shmdt(mem);
        win->shm_event = 0;
    }
}

static void x11_after_connect(GuiWindow *win) {
    x11_shm_setup(win);
    x11_load_keymap(win);
}

/* Fetch the data of a drop, once it has arrived: a malloc'd newline-separated list
 * of the local paths, or NULL. Never called from inside event handling, as reading
 * the long reply moves the event buffer. */
static char *x11_dnd_fetch(GuiWindow *win) {
    if (!win->dnd_fetch) return NULL;
    win->dnd_fetch = 0;
    uint32_t req[6] = { 20 | (1u << 8) | (6u << 16), gui_active_wid(win), win->xdnd_prop, 0 /* any type */, 0, 1u << 22 }; /* GetProperty, delete */
    uint8_t rep[32], *body;
    size_t len;
    char *list = NULL;
    if (x11_roundtrip_long(win, req, sizeof(req), rep, &body, &len)) {
        size_t bytes = *(uint32_t *)&rep[16];
        if (rep[1] == 8 && bytes <= len && (list = (char *)malloc(bytes + 1))) {
            /* text/uri-list: one URL per line, CRLF, comments start with '#' */
            size_t n = 0;
            for (size_t i = 0; i < bytes; ) {
                size_t e = i;
                while (e < bytes && body[e] != '\r' && body[e] != '\n') e++;
                char path[1024];
                if (e > i && body[i] != '#' && url_to_path((const char *)body + i, e - i, path, sizeof(path)) && n + strlen(path) + 2 <= bytes + 1) {
                    memcpy(list + n, path, strlen(path));
                    n += strlen(path);
                    list[n++] = '\n';
                }
                i = e;
                while (i < bytes && (body[i] == '\r' || body[i] == '\n')) i++;
            }
            list[n] = '\0';
            if (!n) { free(list); list = NULL; }
        }
        free(body);
    }
    x11_dnd_finish(win, list != NULL);
    return list;
}

/* Minimize: swap the full player for a slim bar at the top of the screen, kept
 * above other windows and on every desktop; restore puts the player back where
 * it was. Both are plain windows, so each keeps its own size and shape. */
static void gui_set_bar(GuiWindow *win, int on) {
    if (win->mode != 1 || on == g_bar_mode) return;
    int fd = win->x11_fd;
    g_mouse_x = g_mouse_y = -1;
    if (on) {
        uint32_t tc[4] = { 40 | (4 << 16), win->wid, win->root, 0 }; /* TranslateCoordinates to the root */
        uint8_t rep[32];
        if (x11_roundtrip(win, tc, sizeof(tc), rep)) {
            win->main_x = *(int16_t *)&rep[12];
            win->main_y = *(int16_t *)&rep[14];
        }
        /* Centred over the player, at the top of its monitor (the whole desktop without RandR) */
        int left = 0, top = 0, right = win->screen_w;
        int cx = win->main_x + GUI_W / 2, cy = win->main_y + GUI_H / 2;
        for (int m = 0; m < win->n_mon; m++) {
            const int16_t *r = win->mon[m];
            if (cx >= r[0] && cx < r[0] + (uint16_t)r[2] && cy >= r[1] && cy < r[1] + (uint16_t)r[3]) {
                left = r[0];
                top = r[1];
                right = r[0] + (uint16_t)r[2];
            }
        }
        int x = win->main_x + PANEL_X + (PANEL_W - BAR_W) / 2;
        if (x > right - BAR_W) x = right - BAR_W;
        if (x < left) x = left;
        uint32_t move[5] = { 12 | (5 << 16), win->bar_wid, 0x3 /* x, y */, (uint32_t)x, (uint32_t)top }; /* ConfigureWindow */
        x11_send(fd, move, sizeof(move));
        x11_size_hints(win, win->bar_wid, BAR_W, BAR_H, x, top, 1);
        uint32_t state[2] = { win->atom_above, win->atom_sticky };
        if (win->atom_state) x11_set_property(win, win->bar_wid, win->atom_state, 4 /* ATOM */, 32, state, 2);
        uint32_t unmap[2] = { 10 | (2 << 16), win->wid }, map[2] = { 8 | (2 << 16), win->bar_wid };
        x11_send(fd, unmap, sizeof(unmap));
        x11_send(fd, map, sizeof(map));
    } else {
        uint32_t unmap[2] = { 10 | (2 << 16), win->bar_wid }, map[2] = { 8 | (2 << 16), win->wid };
        uint32_t move[5] = { 12 | (5 << 16), win->wid, 0x3, (uint32_t)win->main_x, (uint32_t)win->main_y };
        x11_send(fd, unmap, sizeof(unmap));
        x11_send(fd, move, sizeof(move));
        x11_size_hints(win, win->wid, GUI_W, GUI_H, win->main_x, win->main_y, 1);
        x11_send(fd, map, sizeof(map));
    }
    g_bar_mode = on;
    g_full_repaint = 1;
}

/* The rectangles of the window that changed since the last frame: a 64 x 16 grid,
 * with neighbouring cells in a row joined. Only those go to the server, so a still
 * window costs nothing and the compositor redraws no more than it must. */
#define PRESENT_CELL_W 64
#define PRESENT_CELL_H 16
static uint32_t g_shown[GUI_W * GUI_H];

static void gui_present_rect(GuiWindow *win, int x, int y, int w, int h, int last) {
    for (int r = 0; r < h; r++) {
        memcpy(&g_shown[(y + r) * GUI_W + x], &g_fb[(y + r) * GUI_W + x], (size_t)w * 4);
        if (win->shm_on) memcpy(&win->shm_mem[(y + r) * GUI_W + x], &g_fb[(y + r) * GUI_W + x], (size_t)w * 4);
    }
    if (win->shm_on) {
        uint32_t req[10];
        req[0] = (uint32_t)win->shm_opcode | (3u << 8) | (10u << 16); /* ShmPutImage */
        req[1] = gui_active_wid(win);
        req[2] = win->gcid;
        req[3] = (uint32_t)GUI_W | ((uint32_t)GUI_H << 16);
        req[4] = (uint32_t)x | ((uint32_t)y << 16);
        req[5] = (uint32_t)w | ((uint32_t)h << 16);
        req[6] = (uint32_t)x | ((uint32_t)y << 16);
        req[7] = (uint32_t)win->depth | (2u << 8) | ((last ? 1u : 0u) << 16); /* ZPixmap; send a completion event */
        req[8] = win->shm_seg;
        req[9] = 0;
        if (!x11_send(win->x11_fd, req, sizeof(req))) g_gui_action = 5; /* lost the X server */
        return;
    }
    uint8_t hdr[24];
    hdr[0] = 72; hdr[1] = 2;  /* PutImage, ZPixmap */
    *(uint16_t *)&hdr[2]  = (uint16_t)(6 + w * h);
    *(uint32_t *)&hdr[4]  = gui_active_wid(win);
    *(uint32_t *)&hdr[8]  = win->gcid;
    *(uint16_t *)&hdr[12] = (uint16_t)w;
    *(uint16_t *)&hdr[14] = (uint16_t)h;
    *(int16_t  *)&hdr[16] = (int16_t)x;
    *(int16_t  *)&hdr[18] = (int16_t)y;
    hdr[20] = 0; hdr[21] = win->depth; hdr[22] = 0; hdr[23] = 0;
    int ok = x11_send(win->x11_fd, hdr, 24);
    for (int r = 0; ok && r < h; r++) ok = x11_send(win->x11_fd, &g_fb[(y + r) * GUI_W + x], (size_t)w * 4);
    if (!ok) g_gui_action = 5; /* lost the X server */
}

static void gui_present(GuiWindow *win) {
    if (win->mode == 1) {
        if (!win->mapped) {
            x11_apply_shape(win);
            uint32_t map[2] = { 8 | (2 << 16), win->wid };
            x11_send(win->x11_fd, map, sizeof(map));
            win->mapped = 1;
            g_full_repaint = 1;
        }
        /* The server still reading the last frame (it is slow, or hidden): skip this one.
         * Never wait on it for long, in case the completion event got lost. */
        if (win->shm_on && win->shm_busy && now_seconds() - win->shm_sent < 0.5) return;
        win->shm_busy = 0;

        int rows = g_bar_mode ? BAR_H : GUI_H, cols = g_bar_mode ? BAR_W : GUI_W;
        static struct { int16_t x, y, w, h; } rects[(GUI_W / PRESENT_CELL_W + 1) * (GUI_H / PRESENT_CELL_H + 1)];
        int n_rects = 0;
        for (int cy = 0; cy < rows; cy += PRESENT_CELL_H) {
            int ch = (rows - cy < PRESENT_CELL_H) ? rows - cy : PRESENT_CELL_H, run_x = -1;
            for (int cx = 0; ; cx += PRESENT_CELL_W) {
                int dirty = 0;
                if (cx < cols) {
                    int cw = (cols - cx < PRESENT_CELL_W) ? cols - cx : PRESENT_CELL_W;
                    dirty = g_full_repaint;
                    for (int r = 0; !dirty && r < ch; r++)
                        dirty = memcmp(&g_fb[(cy + r) * GUI_W + cx], &g_shown[(cy + r) * GUI_W + cx], (size_t)cw * 4) != 0;
                }
                if (dirty && run_x < 0) run_x = cx;
                if (!dirty && run_x >= 0) {
                    int end = (cx < cols) ? cx : cols;
                    rects[n_rects].x = (int16_t)run_x;
                    rects[n_rects].y = (int16_t)cy;
                    rects[n_rects].w = (int16_t)(end - run_x);
                    rects[n_rects].h = (int16_t)ch;
                    n_rects++;
                    run_x = -1;
                }
                if (cx >= cols) break;
            }
        }
        g_full_repaint = 0;
        for (int i = 0; i < n_rects; i++)
            gui_present_rect(win, rects[i].x, rects[i].y, rects[i].w, rects[i].h, i == n_rects - 1);
        if (n_rects && win->shm_on) {
            win->shm_busy = 1;
            win->shm_sent = now_seconds();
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
        printf(" [SPACE] Play/Pause  [O] Open  [A/D] Seek  [P/N] Prev/Next  [+/-] Volume  [R] Repeat  [S] Shuffle  [Q] Quit\n");
        fflush(stdout);
    }
}

/* What the main loop waits on for input; -1 when there is nothing to wait for */
static int gui_fd(const GuiWindow *win) {
    if (win->mode == 1) return win->x11_fd;
    if (win->mode == 3 && !win->stdin_eof) return STDIN_FILENO;
    return -1;
}

static void gui_poll(GuiWindow *win) {
    if (win->mode == 1) {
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
        if (win->syms_per_key < 0) x11_load_keymap(win);
    } else if (win->mode == 3) {
        char ch;
        ssize_t r;
        while ((r = read(STDIN_FILENO, &ch, 1)) == 1) {
            g_input_seen = 1;
            if (ch == ' ') g_gui_action = 1;
            else if (ch == 'o' || ch == 'O') g_gui_action = 6;
            else if (ch == 'a' || ch == 'A') g_gui_action = 3;
            else if (ch == 'd' || ch == 'D') g_gui_action = 4;
            else if (ch == 'p' || ch == 'P') g_gui_action = 40;
            else if (ch == 'n' || ch == 'N') g_gui_action = 41;
            else if (ch == '+' || ch == '=') set_volume(g_volume + 5);
            else if (ch == '-') set_volume(g_volume - 5);
            else if (ch == 'r' || ch == 'R') cycle_repeat();
            else if (ch == 's' || ch == 'S') toggle_shuffle();
            else if (ch == 'q' || ch == 'Q') g_gui_action = 5;
        }
        if (r == 0) win->stdin_eof = 1;
    }
}
static void gui_close(GuiWindow *win) {
    if (win->mode == 1 && win->x11_fd >= 0) close(win->x11_fd);
    if (win->mode == 3) {
        printf("\033[0m\033[?25h\n");
        fcntl(STDIN_FILENO, F_SETFL, win->orig_stdin_flags);
        tcsetattr(STDIN_FILENO, TCSANOW, &win->orig_term);
    }
    if (win->shm_mem) shmdt(win->shm_mem);
    free(win->keymap);
}

/* ============================================================================
 * TRACK LOADING, SEEKING & MAIN LOOP
 * ============================================================================ */

/* Headless decode of any supported file to raw s16le PCM */
static int decode_to_file(const char *in_path, const char *out_path) {
    Track trk;
    memset(&trk, 0, sizeof(trk));
    if (!load_track(in_path, &trk)) { fprintf(stderr, "cannot load %s\n", in_path); return 1; }
    FILE *out = fopen(out_path, "wb");
    if (!out) { fprintf(stderr, "cannot write %s\n", out_path); track_free(&trk); return 1; }
    Mp3Decoder *dec = (Mp3Decoder *)calloc(1, sizeof(Mp3Decoder));
    static int32_t blk[1152 * 2];
    int16_t pcm[1152 * 2];
    for (int i = 0; i < trk.total_frames; i++) {
        int n = track_read_block(&trk, dec, i, blk);
        for (int k = 0; k < n * trk.channels; k++) pcm[k] = (int16_t)to16(blk[k]);
        fwrite(pcm, sizeof(int16_t), (size_t)n * trk.channels, out);
    }
    fprintf(stderr, "%s: %s, %ld samples, %d Hz, %d ch\n", trk.title, trk.kind, trk.total_samples,
            trk.sample_rate, trk.channels);
    fclose(out);
    free(dec);
    track_free(&trk);
    return 0;
}

/* Headless conversion: the output format follows the output file's extension */
static int convert_cli(const char *in_path, const char *out_path, int kbps) {
    int format = format_from_path(out_path);
    if (format < 0) { fprintf(stderr, "unknown output format: use .mp3 .wav .aiff or .flac\n"); return 1; }
    int valid = 0;
    for (int b = 1; b < 15; b++) valid |= (BITRATE_TAB[b] == kbps);
    if (format == FMT_MP3 && !valid) { fprintf(stderr, "MP3 bitrates: 32 40 48 56 64 80 96 112 128 160 192 224 256 320\n"); return 1; }
    char err[96] = "";
    double t0 = now_seconds();
    if (!convert_file(in_path, out_path, format, kbps, -1, err, sizeof(err))) {
        fprintf(stderr, "%s -> %s: %s\n", in_path, out_path, err);
        return 1;
    }
    struct stat in_st, out_st;
    if (stat(in_path, &in_st) == 0 && stat(out_path, &out_st) == 0)
        fprintf(stderr, "%s -> %s: %.1f MB -> %.1f MB (%.0f%%) in %.1f s\n", in_path, out_path,
                in_st.st_size / 1048576.0, out_st.st_size / 1048576.0,
                100.0 * out_st.st_size / (in_st.st_size ? in_st.st_size : 1), now_seconds() - t0);
    return 0;
}

/* The state file: $XDG_CONFIG_HOME (or ~/.config) /mp3_player/state, its folders
 * made first when create is set; 0 without a home */
static int state_file(char *out, size_t out_max, int create) {
    const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    char dir[1024];
    if (xdg && xdg[0] == '/') snprintf(dir, sizeof(dir), "%s", xdg);
    else if (home && home[0]) snprintf(dir, sizeof(dir), "%s/.config", home);
    else return 0;
    if (create) mkdir(dir, 0755);
    size_t len = strlen(dir);
    snprintf(dir + len, sizeof(dir) - len, "/mp3_player");
    if (create) mkdir(dir, 0755);
    snprintf(out, out_max, "%s/state", dir);
    return 1;
}

/* Remember the track, where it was, the volume and the modes. Written to a
 * temporary file and renamed over the old one, so it is never half written. */
static void state_save(const Track *trk, double position) {
    char path[1100], tmp[1110], abs_path[PATH_MAX];
    if (!state_file(path, sizeof(path), 1)) return;
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "# MP3 player state, rewritten on every new track and when the player quits\n");
    pl_absolute(trk->path, abs_path, sizeof(abs_path));
    if (trk->path[0] && !strchr(abs_path, '\n'))
        fprintf(f, "file=%s\nposition=%.2f\n", abs_path, position);
    fprintf(f, "volume=%d\nmuted=%d\nrepeat=%s\nshuffle=%d\n", g_volume, g_muted, REPEAT_KEY[g_repeat], g_shuffle);
    fprintf(f, "eq_on=%d\neq_bands=%d,%d,%d,%d,%d\nreplaygain=%d\n",
            g_eq.enabled, g_eq.gain_db[0], g_eq.gain_db[1], g_eq.gain_db[2], g_eq.gain_db[3], g_eq.gain_db[4], g_replay_gain);
    if (fclose(f) == 0) rename(tmp, path);
    else                unlink(tmp);

    /* The list beside it, one path per line */
    char *slash = strrchr(path, '/');
    if (!slash) return;
    snprintf(slash + 1, sizeof(path) - (size_t)(slash + 1 - path), "playlist");
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    f = fopen(tmp, "w");
    if (!f) return;
    for (int i = 0; i < g_pl.n; i++)
        if (!strchr(g_pl.it[i].path, '\n')) fprintf(f, "%s\n", g_pl.it[i].path);
    if (fclose(f) == 0) rename(tmp, path);
    else                unlink(tmp);
}

/* The saved list, as it stood when the player last ran */
static void pl_load_saved(void) {
    char path[1100], line[1100];
    if (!state_file(path, sizeof(path), 0)) return;
    char *slash = strrchr(path, '/');
    if (!slash) return;
    snprintf(slash + 1, sizeof(path) - (size_t)(slash + 1 - path), "playlist");
    FILE *f = fopen(path, "r");
    if (!f) return;
    pl_clear();
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] == '/') pl_append(line);
    }
    fclose(f);
}

/* Restore the volume and modes, and hand back the track and position to resume */
static void state_load(char *file, size_t file_max, double *position) {
    char path[1100], line[1200];
    file[0] = '\0';
    *position = 0.0;
    if (!state_file(path, sizeof(path), 0)) return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *val = strchr(line, '=');
        if (line[0] == '#' || !val) continue;
        *val++ = '\0';
        if (!strcmp(line, "file"))          snprintf(file, file_max, "%s", val);
        else if (!strcmp(line, "position")) *position = atof(val);
        else if (!strcmp(line, "volume"))   g_volume = (atoi(val) < 0) ? 0 : (atoi(val) > 100) ? 100 : atoi(val);
        else if (!strcmp(line, "muted"))    g_muted = atoi(val) != 0;
        else if (!strcmp(line, "shuffle"))  g_shuffle = atoi(val) != 0;
        else if (!strcmp(line, "eq_on"))    g_eq.enabled = atoi(val) != 0;
        else if (!strcmp(line, "replaygain")) g_replay_gain = atoi(val) != 0;
        else if (!strcmp(line, "eq_bands")) {
            sscanf(val, "%d,%d,%d,%d,%d", &g_eq.gain_db[0], &g_eq.gain_db[1], &g_eq.gain_db[2], &g_eq.gain_db[3], &g_eq.gain_db[4]);
            for (int b = 0; b < EQ_BANDS; b++) {
                if (g_eq.gain_db[b] < -12) g_eq.gain_db[b] = -12;
                if (g_eq.gain_db[b] > 12)  g_eq.gain_db[b] = 12;
            }
            g_eq.dirty = 1;
        }
        else if (!strcmp(line, "repeat"))
            for (int i = 0; i < 3; i++)
                if (!strcmp(val, REPEAT_KEY[i])) g_repeat = i;
    }
    fclose(f);
}

/* Native desktop file dialog run as a child process and polled without blocking,
 * so playback and the window keep running while the dialog is open. With multi
 * set it allows several files, printed one per line. */
enum { PICK_OPEN, PICK_CONVERT, PICK_ADD };
typedef struct {
    pid_t pid;
    int fd, len, multi, purpose;
    char out[65536];
} FilePicker;

static void picker_open(FilePicker *pk, int multi, int purpose) {
    if (pk->pid > 0) return;
    pk->purpose = purpose;
    int fds[2];
    if (pipe(fds) < 0) return;
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return; }
    if (pid == 0) {
        dup2(fds[1], STDOUT_FILENO);
        close(fds[0]);
        close(fds[1]);
        /* exec replaces the shell, so killing pid closes the dialog itself; zenity's
         * separator is a quoted newline */
        char cmd[1024];
        snprintf(cmd, sizeof(cmd),
                 "exec 2>/dev/null; "
                 "if command -v kdialog >/dev/null; then exec kdialog --getopenfilename \"$HOME\" 'Audio (%s)'%s; "
                 "elif command -v zenity >/dev/null; then exec zenity --file-selection%s --file-filter='Audio | %s'; fi",
                 "*.mp3 *.flac *.wav *.aif *.aiff *.MP3 *.FLAC *.WAV *.AIF *.AIFF", multi ? " --multiple --separate-output" : "",
                 multi ? " --multiple --separator='\n'" : "", "*.mp3 *.flac *.wav *.aif *.aiff *.MP3 *.FLAC *.WAV *.AIF *.AIFF");
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    close(fds[1]);
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL, 0) | O_NONBLOCK);
    pk->pid = pid;
    pk->fd = fds[0];
    pk->len = 0;
    pk->multi = multi;
}

static void picker_finish(FilePicker *pk) {
    close(pk->fd);
    waitpid(pk->pid, NULL, 0);
    pk->pid = 0;
    pk->fd = -1;
}

/* Returns 1 once the dialog has closed with something chosen: pk->out then holds
 * the path (or, for multi, the paths one per line) */
static int picker_poll(FilePicker *pk) {
    if (pk->pid <= 0) return 0;
    for (;;) {
        ssize_t r = read(pk->fd, pk->out + pk->len, sizeof(pk->out) - 1 - pk->len);
        if (r > 0 && pk->len + r < (int)sizeof(pk->out) - 1) { pk->len += (int)r; continue; }
        if (r < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
        if (r > 0) pk->len += (int)r;
        break; /* EOF: the dialog closed */
    }
    picker_finish(pk);
    pk->out[pk->len] = '\0';
    if (!pk->multi) pk->out[strcspn(pk->out, "\r\n")] = '\0';
    return pk->out[0] != '\0' && pk->out[0] != '\n';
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

/* ============================================================================
 * DESKTOP MEDIA CONTROL: MPRIS OVER A RAW D-BUS SOCKET
 * ============================================================================
 * This is what makes the keyboard's media keys work from anywhere and puts the
 * track in the desktop's media widget. D-Bus is one more binary protocol over a
 * Unix socket, spoken here the same way as X11. All of it runs on the window
 * thread. */

#define DBUS_BUF 65536
typedef struct { uint8_t b[DBUS_BUF]; size_t n; int over; } DBuf;

static struct {
    int fd;
    uint32_t serial;
    uint8_t in[262144];
    size_t in_len, skip;
    uint32_t got_reply_serial, got_reply_value; /* for the handshake's method calls */
    int last_paused, last_volume, last_repeat, last_shuffle, last_n;
    unsigned last_track;
    int synced;
} g_bus = { .fd = -1 };

static char g_mpris_art[1200];  /* mpris:artUrl of the current track */
static int g_mpris_raise;       /* the desktop asked to bring the window up */
static double g_seek_to = -1.0; /* seconds, set by Seek / SetPosition */
static char g_open_uri_path[1024];

static void db_pad(DBuf *d, size_t a) {
    while (d->n % a) {
        if (d->n >= DBUS_BUF) { d->over = 1; return; }
        d->b[d->n++] = 0;
    }
}
static void db_raw(DBuf *d, const void *p, size_t n) {
    if (n > DBUS_BUF - d->n) { d->over = 1; return; }
    memcpy(d->b + d->n, p, n);
    d->n += n;
}
static void db_u8(DBuf *d, uint8_t v) { db_raw(d, &v, 1); }
static void db_u32(DBuf *d, uint32_t v) { db_pad(d, 4); db_raw(d, &v, 4); }
static void db_i64(DBuf *d, int64_t v) { db_pad(d, 8); db_raw(d, &v, 8); }
static void db_f64(DBuf *d, double v) { db_pad(d, 8); db_raw(d, &v, 8); }
static void db_str(DBuf *d, const char *s) {
    uint32_t n = (uint32_t)strlen(s);
    db_u32(d, n);
    db_raw(d, s, n + 1);
}
static void db_sig(DBuf *d, const char *s) {
    db_u8(d, (uint8_t)strlen(s));
    db_raw(d, s, strlen(s) + 1);
}
/* An array: begin returns where its length goes; the length excludes the padding
 * in front of the first element */
static size_t db_array_begin(DBuf *d, size_t elem_align, size_t *start) {
    db_u32(d, 0);
    size_t at = d->n - 4;
    db_pad(d, elem_align);
    *start = d->n;
    return at;
}
static void db_array_end(DBuf *d, size_t at, size_t start) {
    if (d->over) return;
    uint32_t len = (uint32_t)(d->n - start);
    memcpy(d->b + at, &len, 4);
}
/* Entries of an a{sv} dictionary, each a string key and a variant */
static void db_key(DBuf *d, const char *key, const char *sig) {
    db_pad(d, 8);
    db_str(d, key);
    db_sig(d, sig);
}
static void db_kv_str(DBuf *d, const char *key, const char *v) { db_key(d, key, "s"); db_str(d, v); }
static void db_kv_obj(DBuf *d, const char *key, const char *v) { db_key(d, key, "o"); db_str(d, v); }
static void db_kv_i64(DBuf *d, const char *key, int64_t v) { db_key(d, key, "x"); db_i64(d, v); }
static void db_kv_i32(DBuf *d, const char *key, int32_t v) { db_key(d, key, "i"); db_u32(d, (uint32_t)v); }
static void db_kv_as1(DBuf *d, const char *key, const char *v) {
    db_key(d, key, "as");
    size_t start, at = db_array_begin(d, 4, &start);
    db_str(d, v);
    db_array_end(d, at, start);
}

static void bus_close(void) {
    if (g_bus.fd >= 0) close(g_bus.fd);
    g_bus.fd = -1;
}

/* type: 1 method call, 2 return, 3 error, 4 signal. Unused strings are NULL. */
static uint32_t bus_send(int type, const char *path, const char *iface, const char *member, const char *dest,
                         uint32_t reply_serial, const char *err, const char *sig, const DBuf *body) {
    if (g_bus.fd < 0) return 0;
    static DBuf h;
    h.n = 0;
    h.over = 0;
    uint32_t serial = ++g_bus.serial;
    db_u8(&h, 'l');
    db_u8(&h, (uint8_t)type);
    db_u8(&h, 0);
    db_u8(&h, 1);
    db_u32(&h, body ? (uint32_t)body->n : 0);
    db_u32(&h, serial);
    size_t start, at = db_array_begin(&h, 8, &start);
#define BUS_FIELD_STR(code, sigc, val) do { db_pad(&h, 8); db_u8(&h, code); db_sig(&h, sigc); db_str(&h, val); } while (0)
    if (path) BUS_FIELD_STR(1, "o", path);
    if (iface) BUS_FIELD_STR(2, "s", iface);
    if (member) BUS_FIELD_STR(3, "s", member);
    if (err) BUS_FIELD_STR(4, "s", err);
    if (reply_serial) { db_pad(&h, 8); db_u8(&h, 5); db_sig(&h, "u"); db_u32(&h, reply_serial); }
    if (dest) BUS_FIELD_STR(6, "s", dest);
    if (sig && sig[0]) { db_pad(&h, 8); db_u8(&h, 8); db_sig(&h, "g"); db_sig(&h, sig); }
#undef BUS_FIELD_STR
    db_array_end(&h, at, start);
    db_pad(&h, 8);
    if (h.over || (body && body->over)) return 0;
    for (int part = 0; part < 2; part++) {
        const uint8_t *p = part ? (body ? body->b : NULL) : h.b;
        size_t left = part ? (body ? body->n : 0) : h.n;
        while (left > 0) {
            ssize_t r = send(g_bus.fd, p, left, MSG_NOSIGNAL);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) { bus_close(); return 0; } /* a send timeout too: better no media keys than a stuck window */
            p += r;
            left -= (size_t)r;
        }
    }
    return serial;
}

/* The track's D-Bus object path, or the spec's "no track" */
static void mpris_track_id(char *out, size_t max) {
    if (g_eng.trk.path[0]) snprintf(out, max, "/org/mpris/MediaPlayer2/track/%u", g_eng.serial);
    else snprintf(out, max, "/org/mpris/MediaPlayer2/TrackList/NoTrack");
}

/* A path as a file:// URL, percent-encoded */
static void file_url(const char *path, char *out, size_t max) {
    size_t n = (size_t)snprintf(out, max, "file://");
    for (const unsigned char *p = (const unsigned char *)path; *p && n + 4 < max; p++) {
        int safe = (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || strchr("/-_.~", *p);
        if (safe) out[n++] = (char)*p;
        else n += (size_t)snprintf(out + n, max - n, "%%%02X", *p);
    }
    out[n] = '\0';
}

static double mpris_position_us(void) {
    const Track *t = &g_eng.trk;
    if (t->sample_rate <= 0) return 0.0;
    double samples = (double)g_eng.cur_frame * 1152.0 - (double)t->skip_start;
    return (samples > 0) ? samples * 1e6 / t->sample_rate : 0.0;
}

static void mpris_put_metadata(DBuf *d) {
    const Track *t = &g_eng.trk;
    char id[64], text[320], url[3200];
    mpris_track_id(id, sizeof(id));
    db_sig(d, "a{sv}");
    size_t start, at = db_array_begin(d, 8, &start);
    db_kv_obj(d, "mpris:trackid", id);
    if (t->path[0]) {
        db_kv_i64(d, "mpris:length", (int64_t)((double)t->total_samples * 1e6 / t->sample_rate));
        if (t->tags.title[0]) {
            db_kv_str(d, "xesam:title", t->tags.title);
        } else {
            const char *base = strrchr(t->path, '/');
            base = base ? base + 1 : t->path;
            utf8_copy((const uint8_t *)base, strlen(base), text, sizeof(text));
            char *dot = strrchr(text, '.');
            if (dot && dot != text) *dot = '\0';
            db_kv_str(d, "xesam:title", text);
        }
        if (t->tags.artist[0]) db_kv_as1(d, "xesam:artist", t->tags.artist);
        if (t->tags.album[0]) db_kv_str(d, "xesam:album", t->tags.album);
        if (t->tags.track_no > 0) db_kv_i32(d, "xesam:trackNumber", t->tags.track_no);
        file_url(t->path, url, sizeof(url));
        db_kv_str(d, "xesam:url", url);
        if (g_mpris_art[0]) db_kv_str(d, "mpris:artUrl", g_mpris_art);
    }
    db_array_end(d, at, start);
}

/* The value of one property as a variant; 0 when there is no such property */
static int mpris_put_prop(DBuf *d, const char *name) {
#define PROP_B(n, v) if (!strcmp(name, n)) { db_sig(d, "b"); db_u32(d, (v) ? 1 : 0); return 1; }
#define PROP_S(n, v) if (!strcmp(name, n)) { db_sig(d, "s"); db_str(d, v); return 1; }
#define PROP_D(n, v) if (!strcmp(name, n)) { db_sig(d, "d"); db_f64(d, v); return 1; }
    /* org.mpris.MediaPlayer2 */
    PROP_B("CanQuit", 1)
    PROP_B("CanRaise", 1)
    PROP_B("HasTrackList", 0)
    PROP_S("Identity", "MP3 Player")
    if (!strcmp(name, "SupportedUriSchemes") || !strcmp(name, "SupportedMimeTypes")) {
        static const char *const MIME[] = { "audio/mpeg", "audio/flac", "audio/x-flac", "audio/wav", "audio/x-wav", "audio/aiff", "audio/x-aiff" };
        db_sig(d, "as");
        size_t start, at = db_array_begin(d, 4, &start);
        if (name[9] == 'U') db_str(d, "file");
        else for (size_t i = 0; i < sizeof(MIME) / sizeof(MIME[0]); i++) db_str(d, MIME[i]);
        db_array_end(d, at, start);
        return 1;
    }
    /* org.mpris.MediaPlayer2.Player */
    int have = g_eng.trk.path[0] != '\0';
    PROP_S("PlaybackStatus", g_eng.paused ? "Paused" : "Playing")
    PROP_S("LoopStatus", g_repeat == REPEAT_ONE ? "Track" : g_repeat == REPEAT_ALL ? "Playlist" : "None")
    PROP_D("Rate", 1.0)
    PROP_D("MinimumRate", 1.0)
    PROP_D("MaximumRate", 1.0)
    PROP_B("Shuffle", g_shuffle)
    PROP_D("Volume", g_muted ? 0.0 : g_volume / 100.0)
    PROP_B("CanGoNext", g_pl.n > 0)
    PROP_B("CanGoPrevious", g_pl.n > 0)
    PROP_B("CanPlay", 1)
    PROP_B("CanPause", 1)
    PROP_B("CanSeek", have)
    PROP_B("CanControl", 1)
    if (!strcmp(name, "Position")) { db_sig(d, "x"); db_i64(d, (int64_t)mpris_position_us()); return 1; }
    if (!strcmp(name, "Metadata")) { mpris_put_metadata(d); return 1; }
#undef PROP_B
#undef PROP_S
#undef PROP_D
    return 0;
}

static const char *const MPRIS_ROOT_PROPS[] = { "CanQuit", "CanRaise", "HasTrackList", "Identity", "SupportedUriSchemes", "SupportedMimeTypes", NULL };
static const char *const MPRIS_PLAYER_PROPS[] = {
    "PlaybackStatus", "LoopStatus", "Rate", "MinimumRate", "MaximumRate", "Shuffle", "Volume", "CanGoNext", "CanGoPrevious",
    "CanPlay", "CanPause", "CanSeek", "CanControl", "Position", "Metadata", NULL
};
#define MPRIS_ROOT "org.mpris.MediaPlayer2"
#define MPRIS_PLAYER "org.mpris.MediaPlayer2.Player"
#define DBUS_PROPS "org.freedesktop.DBus.Properties"
#define MPRIS_PATH "/org/mpris/MediaPlayer2"

static const char MPRIS_XML[] =
    "<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\" "
    "\"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n<node>"
    "<interface name=\"org.freedesktop.DBus.Introspectable\"><method name=\"Introspect\"><arg type=\"s\" direction=\"out\"/></method></interface>"
    "<interface name=\"" DBUS_PROPS "\">"
    "<method name=\"Get\"><arg type=\"s\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/><arg type=\"v\" direction=\"out\"/></method>"
    "<method name=\"GetAll\"><arg type=\"s\" direction=\"in\"/><arg type=\"a{sv}\" direction=\"out\"/></method>"
    "<method name=\"Set\"><arg type=\"s\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/><arg type=\"v\" direction=\"in\"/></method>"
    "<signal name=\"PropertiesChanged\"><arg type=\"s\"/><arg type=\"a{sv}\"/><arg type=\"as\"/></signal></interface>"
    "<interface name=\"" MPRIS_ROOT "\"><method name=\"Raise\"/><method name=\"Quit\"/>"
    "<property name=\"CanQuit\" type=\"b\" access=\"read\"/><property name=\"CanRaise\" type=\"b\" access=\"read\"/>"
    "<property name=\"HasTrackList\" type=\"b\" access=\"read\"/><property name=\"Identity\" type=\"s\" access=\"read\"/>"
    "<property name=\"SupportedUriSchemes\" type=\"as\" access=\"read\"/><property name=\"SupportedMimeTypes\" type=\"as\" access=\"read\"/></interface>"
    "<interface name=\"" MPRIS_PLAYER "\"><method name=\"Next\"/><method name=\"Previous\"/><method name=\"Pause\"/>"
    "<method name=\"PlayPause\"/><method name=\"Stop\"/><method name=\"Play\"/>"
    "<method name=\"Seek\"><arg type=\"x\" direction=\"in\"/></method>"
    "<method name=\"SetPosition\"><arg type=\"o\" direction=\"in\"/><arg type=\"x\" direction=\"in\"/></method>"
    "<method name=\"OpenUri\"><arg type=\"s\" direction=\"in\"/></method>"
    "<signal name=\"Seeked\"><arg type=\"x\"/></signal>"
    "<property name=\"PlaybackStatus\" type=\"s\" access=\"read\"/><property name=\"LoopStatus\" type=\"s\" access=\"readwrite\"/>"
    "<property name=\"Rate\" type=\"d\" access=\"readwrite\"/><property name=\"Shuffle\" type=\"b\" access=\"readwrite\"/>"
    "<property name=\"Metadata\" type=\"a{sv}\" access=\"read\"/><property name=\"Volume\" type=\"d\" access=\"readwrite\"/>"
    "<property name=\"Position\" type=\"x\" access=\"read\"/><property name=\"MinimumRate\" type=\"d\" access=\"read\"/>"
    "<property name=\"MaximumRate\" type=\"d\" access=\"read\"/><property name=\"CanGoNext\" type=\"b\" access=\"read\"/>"
    "<property name=\"CanGoPrevious\" type=\"b\" access=\"read\"/><property name=\"CanPlay\" type=\"b\" access=\"read\"/>"
    "<property name=\"CanPause\" type=\"b\" access=\"read\"/><property name=\"CanSeek\" type=\"b\" access=\"read\"/>"
    "<property name=\"CanControl\" type=\"b\" access=\"read\"/></interface></node>";

/* Reading a message body: every read checks the bounds */
typedef struct { const uint8_t *b; size_t n, pos; int bad; } BusRd;

static void rd_align(BusRd *r, size_t a) {
    r->pos = (r->pos + a - 1) & ~(a - 1);
    if (r->pos > r->n) r->bad = 1;
}
static uint32_t rd_u32(BusRd *r) {
    rd_align(r, 4);
    if (r->bad || r->pos + 4 > r->n) { r->bad = 1; return 0; }
    uint32_t v;
    memcpy(&v, r->b + r->pos, 4);
    r->pos += 4;
    return v;
}
static int64_t rd_i64(BusRd *r) {
    rd_align(r, 8);
    if (r->bad || r->pos + 8 > r->n) { r->bad = 1; return 0; }
    int64_t v;
    memcpy(&v, r->b + r->pos, 8);
    r->pos += 8;
    return v;
}
static double rd_f64(BusRd *r) {
    int64_t v = rd_i64(r);
    double d;
    memcpy(&d, &v, 8);
    return d;
}
static const char *rd_str(BusRd *r) {
    uint32_t len = rd_u32(r);
    if (r->bad || len >= r->n - r->pos || r->b[r->pos + len]) { r->bad = 1; return ""; }
    const char *s = (const char *)r->b + r->pos;
    r->pos += (size_t)len + 1;
    return s;
}
static const char *rd_sig(BusRd *r) {
    if (r->pos >= r->n) { r->bad = 1; return ""; }
    size_t len = r->b[r->pos++];
    if (len >= r->n - r->pos || r->b[r->pos + len]) { r->bad = 1; return ""; }
    const char *s = (const char *)r->b + r->pos;
    r->pos += len + 1;
    return s;
}

static void mpris_method(const char *member, const char *sig, const char *sender, uint32_t serial, int no_reply, BusRd *r) {
    static DBuf body;
    body.n = 0;
    body.over = 0;
    const char *out_sig = NULL, *err = NULL;
    if (!strcmp(member, "Ping")) {
        /* org.freedesktop.DBus.Peer */
    } else if (!strcmp(member, "GetMachineId")) {
        char id[64] = "00000000000000000000000000000000";
        FILE *f = fopen("/etc/machine-id", "r");
        if (f) { if (!fgets(id, sizeof(id), f)) id[0] = '\0'; fclose(f); }
        id[strcspn(id, "\r\n")] = '\0';
        db_str(&body, id);
        out_sig = "s";
    } else if (!strcmp(member, "Introspect")) {
        db_str(&body, MPRIS_XML);
        out_sig = "s";
    } else if (!strcmp(member, "Get") && !strcmp(sig, "ss")) {
        rd_str(r);
        const char *name = rd_str(r);
        if (r->bad || !mpris_put_prop(&body, name)) err = "org.freedesktop.DBus.Error.UnknownProperty";
        else out_sig = "v";
    } else if (!strcmp(member, "GetAll") && !strcmp(sig, "s")) {
        const char *which = rd_str(r);
        const char *const *names = !strcmp(which, MPRIS_ROOT) ? MPRIS_ROOT_PROPS : !strcmp(which, MPRIS_PLAYER) ? MPRIS_PLAYER_PROPS : NULL;
        size_t start, at = db_array_begin(&body, 8, &start);
        for (; names && *names; names++) {
            db_pad(&body, 8);
            db_str(&body, *names);
            mpris_put_prop(&body, *names);
        }
        db_array_end(&body, at, start);
        out_sig = "a{sv}";
    } else if (!strcmp(member, "Set") && !strcmp(sig, "ssv")) {
        rd_str(r);
        const char *name = rd_str(r), *vs = rd_sig(r);
        if (!strcmp(name, "Volume") && !strcmp(vs, "d")) {
            double v = rd_f64(r);
            if (!r->bad && v == v) g_volume = (v <= 0.0) ? 0 : (v >= 1.0) ? 100 : (int)(v * 100.0 + 0.5);
            if (!r->bad) g_muted = 0;
        } else if (!strcmp(name, "LoopStatus") && !strcmp(vs, "s")) {
            const char *v = rd_str(r);
            if (!r->bad) g_repeat = !strcmp(v, "Track") ? REPEAT_ONE : !strcmp(v, "Playlist") ? REPEAT_ALL : REPEAT_OFF;
        } else if (!strcmp(name, "Shuffle") && !strcmp(vs, "b")) {
            uint32_t v = rd_u32(r);
            if (!r->bad) g_shuffle = v != 0;
        } else if (strcmp(name, "Rate")) {
            err = "org.freedesktop.DBus.Error.PropertyReadOnly";
        }
    } else if (!strcmp(member, "Raise")) { g_mpris_raise = 1;
    } else if (!strcmp(member, "Quit")) { g_gui_action = 5;
    } else if (!strcmp(member, "Next")) { g_gui_action = 41;
    } else if (!strcmp(member, "Previous")) { g_gui_action = 40;
    } else if (!strcmp(member, "PlayPause")) { g_gui_action = 1;
    } else if (!strcmp(member, "Play")) { if (g_eng.paused) g_gui_action = 1;
    } else if (!strcmp(member, "Pause")) { if (!g_eng.paused) g_gui_action = 1;
    } else if (!strcmp(member, "Stop")) {
        if (!g_eng.paused) g_gui_action = 1;
        g_seek_to = 0.0;
    } else if (!strcmp(member, "Seek") && !strcmp(sig, "x")) {
        int64_t off = rd_i64(r);
        const Track *t = &g_eng.trk;
        if (!r->bad && t->path[0]) {
            double to = (mpris_position_us() + (double)off) / 1e6, len = (double)t->total_samples / t->sample_rate;
            if (to >= len) g_gui_action = 41; /* the spec: past the end acts like Next */
            else g_seek_to = (to < 0.0) ? 0.0 : to;
        }
    } else if (!strcmp(member, "SetPosition") && !strcmp(sig, "ox")) {
        const char *id = rd_str(r);
        int64_t pos = rd_i64(r);
        char mine[64];
        mpris_track_id(mine, sizeof(mine));
        const Track *t = &g_eng.trk;
        if (!r->bad && !strcmp(id, mine) && pos >= 0 && t->path[0] && (double)pos / 1e6 < (double)t->total_samples / t->sample_rate)
            g_seek_to = (double)pos / 1e6;
    } else if (!strcmp(member, "OpenUri") && !strcmp(sig, "s")) {
        const char *uri = rd_str(r);
        if (r->bad || !url_to_path(uri, strlen(uri), g_open_uri_path, sizeof(g_open_uri_path)))
            err = "org.freedesktop.DBus.Error.InvalidArgs";
    } else {
        err = "org.freedesktop.DBus.Error.UnknownMethod";
    }
    if (no_reply) return;
    if (err) bus_send(3, NULL, NULL, NULL, sender, serial, err, NULL, NULL);
    else bus_send(2, NULL, NULL, NULL, sender, serial, NULL, out_sig, out_sig ? &body : NULL);
}

/* One whole incoming message */
static void bus_dispatch(const uint8_t *m, size_t len, size_t fields_len, size_t body_off) {
    int type = m[1], flags = m[2];
    uint32_t serial;
    memcpy(&serial, m + 8, 4);
    const char *path = "", *iface = "", *member = "", *sender = "", *sig = "";
    uint32_t reply_serial = 0;
    BusRd f = { m, 16 + fields_len, 16, 0 };
    while (!f.bad && f.pos < f.n) {
        rd_align(&f, 8);
        if (f.bad || f.pos + 2 > f.n) break;
        int code = m[f.pos++];
        const char *vs = rd_sig(&f);
        if (f.bad || !vs[0] || vs[1]) return;
        if (vs[0] == 's' || vs[0] == 'o') {
            const char *s = rd_str(&f);
            if (code == 1) path = s;
            else if (code == 2) iface = s;
            else if (code == 3) member = s;
            else if (code == 7) sender = s;
        } else if (vs[0] == 'g') {
            const char *s = rd_sig(&f);
            if (code == 8) sig = s;
        } else if (vs[0] == 'u') {
            uint32_t v = rd_u32(&f);
            if (code == 5) reply_serial = v;
        } else {
            return;
        }
    }
    if (f.bad) return;
    BusRd body = { m + body_off, len - body_off, 0, 0 };
    if (type == 2 || type == 3) {
        g_bus.got_reply_serial = reply_serial;
        g_bus.got_reply_value = (type == 2 && !strcmp(sig, "u")) ? rd_u32(&body) : 0;
    } else if (type == 1 && member[0] && sender[0]) {
        /* Only the player's own object, plus the bus's standard pings on any path */
        size_t plen = strlen(path);
        if (!strcmp(iface, "org.freedesktop.DBus.Peer") || !strcmp(path, MPRIS_PATH)) {
            mpris_method(member, sig, sender, serial, flags & 1, &body);
        } else if (!strcmp(member, "Introspect") && !(flags & 1) && path[0] == '/' &&
                   !strncmp(path, MPRIS_PATH, plen) && (plen == 1 || MPRIS_PATH[plen] == '/')) {
            /* A path on the way down to the player: name the next step */
            const char *next = &MPRIS_PATH[plen == 1 ? 1 : plen + 1];
            static DBuf xml;
            char text[160];
            snprintf(text, sizeof(text), "<node><node name=\"%.*s\"/></node>", (int)strcspn(next, "/"), next);
            xml.n = 0;
            xml.over = 0;
            db_str(&xml, text);
            bus_send(2, NULL, NULL, NULL, sender, serial, NULL, "s", &xml);
        } else if (!(flags & 1))
            bus_send(3, NULL, NULL, NULL, sender, serial, "org.freedesktop.DBus.Error.UnknownObject", NULL, NULL);
    }
}

/* Take in whatever the socket has, and act on every whole message */
static void bus_poll(void) {
    while (g_bus.fd >= 0) {
        ssize_t r = recv(g_bus.fd, g_bus.in + g_bus.in_len, sizeof(g_bus.in) - g_bus.in_len, MSG_DONTWAIT);
        if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) { bus_close(); return; }
        if (r < 0) {
            if (errno == EINTR) continue;
            return;
        }
        g_bus.in_len += (size_t)r;
        size_t at = 0;
        for (;;) {
            size_t have = g_bus.in_len - at;
            if (g_bus.skip) { /* the tail of a message too big to keep */
                size_t drop = have < g_bus.skip ? have : g_bus.skip;
                at += drop;
                g_bus.skip -= drop;
                if (g_bus.skip) break;
                continue;
            }
            if (have < 16) break;
            const uint8_t *m = g_bus.in + at;
            if (m[0] != 'l') { bus_close(); return; } /* a big-endian peer: nothing here speaks that */
            uint32_t body_len, fields_len;
            memcpy(&body_len, m + 4, 4);
            memcpy(&fields_len, m + 12, 4);
            size_t body_off = (16 + (size_t)fields_len + 7) & ~(size_t)7, total = body_off + body_len;
            if (total > sizeof(g_bus.in)) { g_bus.skip = total; continue; }
            if (have < total) break;
            bus_dispatch(m, total, fields_len, body_off);
            if (g_bus.fd < 0) return;
            at += total;
        }
        memmove(g_bus.in, g_bus.in + at, g_bus.in_len - at);
        g_bus.in_len -= at;
    }
}

/* Wait (briefly) for the reply to one of the handshake's calls; its u32, or 0 */
static uint32_t bus_wait_reply(uint32_t serial) {
    double give_up = now_seconds() + 1.0;
    g_bus.got_reply_serial = 0;
    while (g_bus.fd >= 0 && g_bus.got_reply_serial != serial && now_seconds() < give_up) {
        struct pollfd p = { g_bus.fd, POLLIN, 0 };
        if (poll(&p, 1, 100) > 0) bus_poll();
    }
    return (g_bus.got_reply_serial == serial) ? g_bus.got_reply_value : 0;
}

/* Join the session bus and take the player's name. Without a bus the player simply
 * has no media keys: nothing else depends on it. */
static void mpris_init(void) {
    const char *addr = getenv("DBUS_SESSION_BUS_ADDRESS"), *runtime = getenv("XDG_RUNTIME_DIR");
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    socklen_t sa_len = 0;
    const char *found = addr ? strstr(addr, "unix:") : NULL;
    const char *key = found ? strstr(found, "path=") : NULL, *abs_key = found ? strstr(found, "abstract=") : NULL;
    if (abs_key) {
        const char *v = abs_key + 9;
        size_t n = strcspn(v, ",;");
        if (n + 1 >= sizeof(sa.sun_path)) return;
        memcpy(sa.sun_path + 1, v, n); /* the leading NUL marks an abstract socket */
        sa_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n);
    } else if (key) {
        const char *v = key + 5;
        size_t n = strcspn(v, ",;");
        if (n + 1 >= sizeof(sa.sun_path)) return;
        memcpy(sa.sun_path, v, n);
        sa_len = (socklen_t)sizeof(sa);
    } else if (runtime && runtime[0] && !addr) {
        if (strlen(runtime) + 5 >= sizeof(sa.sun_path)) return;
        snprintf(sa.sun_path, sizeof(sa.sun_path), "%s/bus", runtime);
        sa_len = (socklen_t)sizeof(sa);
    } else {
        return;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    if (connect(fd, (struct sockaddr *)&sa, sa_len) < 0) { close(fd); return; }
    /* Never let the bus hold the window up for long */
    struct timeval tv = { 0, 500000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    /* Authenticate as ourselves: AUTH EXTERNAL with the uid, spelled in hex digits of its decimal text */
    char uid[24], hex[64], line[128];
    snprintf(uid, sizeof(uid), "%u", (unsigned)getuid());
    for (size_t i = 0; uid[i]; i++) snprintf(hex + i * 2, 3, "%02x", (unsigned char)uid[i]);
    int n = snprintf(line, sizeof(line), "AUTH EXTERNAL %s\r\n", hex);
    char ok[128];
    size_t got = 0;
    if (send(fd, "", 1, MSG_NOSIGNAL) != 1 || send(fd, line, (size_t)n, MSG_NOSIGNAL) != n) { close(fd); return; }
    while (got + 1 < sizeof(ok)) {
        ssize_t r = recv(fd, ok + got, sizeof(ok) - 1 - got, 0);
        if (r <= 0) { close(fd); return; }
        got += (size_t)r;
        if (got >= 2 && ok[got - 1] == '\n') break;
    }
    ok[got] = '\0';
    if (strncmp(ok, "OK ", 3) || send(fd, "BEGIN\r\n", 7, MSG_NOSIGNAL) != 7) { close(fd); return; }
    g_bus.fd = fd;

    #define BUS_DEST "org.freedesktop.DBus"
    uint32_t s = bus_send(1, "/org/freedesktop/DBus", BUS_DEST, "Hello", BUS_DEST, 0, NULL, NULL, NULL);
    bus_wait_reply(s);
    /* A second player running takes an instance name, as the spec says */
    static DBuf body;
    for (int attempt = 0; attempt < 2 && g_bus.fd >= 0; attempt++) {
        char name[96];
        if (attempt) snprintf(name, sizeof(name), MPRIS_ROOT ".mp3_player.instance%d", (int)getpid());
        else         snprintf(name, sizeof(name), MPRIS_ROOT ".mp3_player");
        body.n = 0;
        body.over = 0;
        db_str(&body, name);
        db_u32(&body, 4); /* DBUS_NAME_FLAG_DO_NOT_QUEUE */
        s = bus_send(1, "/org/freedesktop/DBus", BUS_DEST, "RequestName", BUS_DEST, 0, NULL, "su", &body);
        if (bus_wait_reply(s) == 1) break; /* the primary owner now */
    }
}

/* Tell the desktop what has changed since last time */
static void mpris_sync(void) {
    if (g_bus.fd < 0) return;
    int paused = g_eng.paused, vol = g_muted ? 0 : g_volume;
    unsigned track = g_eng.serial;
    int fresh = !g_bus.synced;
    int ch_status = fresh || paused != g_bus.last_paused, ch_vol = fresh || vol != g_bus.last_volume;
    int ch_loop = fresh || g_repeat != g_bus.last_repeat, ch_shuffle = fresh || g_shuffle != g_bus.last_shuffle;
    int ch_track = fresh || track != g_bus.last_track, ch_n = fresh || g_pl.n != g_bus.last_n;
    if (!(ch_status || ch_vol || ch_loop || ch_shuffle || ch_track || ch_n)) return;
    g_bus.synced = 1;
    g_bus.last_paused = paused;
    g_bus.last_volume = vol;
    g_bus.last_repeat = g_repeat;
    g_bus.last_shuffle = g_shuffle;
    g_bus.last_track = track;
    g_bus.last_n = g_pl.n;
    static DBuf body;
    body.n = 0;
    body.over = 0;
    db_str(&body, MPRIS_PLAYER);
    size_t start, at = db_array_begin(&body, 8, &start);
#define CHANGED(flag, name) if (flag) { db_pad(&body, 8); db_str(&body, name); mpris_put_prop(&body, name); }
    CHANGED(ch_status, "PlaybackStatus")
    CHANGED(ch_vol, "Volume")
    CHANGED(ch_loop, "LoopStatus")
    CHANGED(ch_shuffle, "Shuffle")
    CHANGED(ch_track, "Metadata")
    CHANGED(ch_track, "CanSeek")
    CHANGED(ch_n, "CanGoNext")
    CHANGED(ch_n, "CanGoPrevious")
#undef CHANGED
    db_array_end(&body, at, start);
    size_t s2, a2 = db_array_begin(&body, 4, &s2); /* no properties merely invalidated */
    db_array_end(&body, a2, s2);
    bus_send(4, MPRIS_PATH, DBUS_PROPS, "PropertiesChanged", NULL, 0, NULL, "sa{sv}as", &body);
}

/* The position jumped: position itself is not signalled except by this */
static void mpris_seeked(void) {
    if (g_bus.fd < 0) return;
    static DBuf body;
    body.n = 0;
    body.over = 0;
    db_i64(&body, (int64_t)mpris_position_us());
    bus_send(4, MPRIS_PATH, MPRIS_PLAYER, "Seeked", NULL, 0, NULL, "x", &body);
}

/* Replace the playing track with list item idx. The file is read with the lock
 * let go, so the music plays on meanwhile. An unreadable file is marked; with dir set
 * the walk goes on past it in that direction, otherwise this gives up. The lock is
 * held on entry and on return. */
static int engine_jump(int idx, int dir) {
    while (idx >= 0) {
        char path[1024];
        snprintf(path, sizeof(path), "%s", g_pl.it[idx].path);
        static Track tmp;
        memset(&tmp, 0, sizeof(tmp));
        pthread_mutex_unlock(&g_lock);
        int ok = load_track(path, &tmp);
        pthread_mutex_lock(&g_lock);
        if (ok) {
            track_free(&g_eng.trk);
            g_eng.trk = tmp;
            g_eng.cur_frame = 0;
            g_eng.ended = 0;
            g_eng.hdr = tmp.first_hdr;
            memset(&g_eng.dec, 0, sizeof(g_eng.dec));
            g_eng.seek_fade = 256;
            eq_reset();
            g_eng.serial++;
            return 1;
        }
        g_pl.it[idx].bad = 1;
        if (!dir) return 0;
        idx = pl_walk(dir, 0, 1);
    }
    return 0;
}

/* Bring the cover for the track up to date, for the window and the desktop. The
 * lock is let go while the picture is decoded. */
static void art_track_changed(void) {
    static unsigned file_no;
    const Track *t = &g_eng.trk;
    char path[1024], found[1100] = "";
    snprintf(path, sizeof(path), "%s", t->path);
    size_t len = 0;
    uint8_t *data = NULL;
    int embedded = 0;
    if (t->tags.art && t->tags.art_len > 0 && (data = (uint8_t *)malloc(t->tags.art_len))) {
        memcpy(data, t->tags.art, t->tags.art_len);
        len = t->tags.art_len;
        embedded = 1;
    }
    pthread_mutex_unlock(&g_lock);

    if (!data && path[0]) data = art_folder_image(path, &len, found, sizeof(found));
    uint64_t hash = 14695981039346656037ULL; /* FNV-1a */
    for (size_t i = 0; i < len; i++) hash = (hash ^ data[i]) * 1099511628211ULL;
    /* The same picture as just now, as on any album: nothing to do */
    if (!data || !g_albumart.ok || hash != g_albumart.hash) {
        if (g_albumart.file_is_temp) unlink(g_albumart.file);
        g_albumart.file[0] = '\0';
        g_albumart.file_is_temp = 0;
        g_mpris_art[0] = '\0';
        g_albumart.ok = data && art_set_image(data, len);
        g_albumart.hash = hash;
        if (g_albumart.ok && embedded) {
            /* The desktop reads covers from files. A new name for each, or it would keep showing the old one. */
            const char *runtime = getenv("XDG_RUNTIME_DIR");
            const char *ext = (len > 2 && data[0] == 0xFF) ? "jpg" : "png";
            snprintf(g_albumart.file, sizeof(g_albumart.file), "%s/mp3_player-%d-%u.%s",
                     (runtime && runtime[0] == '/') ? runtime : "/tmp", (int)getpid(), ++file_no, ext);
            int fd = open(g_albumart.file, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
            if (fd >= 0 && write(fd, data, len) == (ssize_t)len) g_albumart.file_is_temp = 1;
            else g_albumart.file[0] = '\0';
            if (fd >= 0) close(fd);
        } else if (g_albumart.ok) {
            snprintf(g_albumart.file, sizeof(g_albumart.file), "%s", found);
        }
        if (g_albumart.file[0]) file_url(g_albumart.file, g_mpris_art, sizeof(g_mpris_art));
    }
    free(data);
    pthread_mutex_lock(&g_lock);
}

int main(int argc, char *argv[]) {
    init_dsp_tables();
    signal(SIGPIPE, SIG_IGN);

    if (argc >= 4 && strcmp(argv[1], "--decode") == 0) return decode_to_file(argv[2], argv[3]);
    if (argc >= 4 && strcmp(argv[1], "--convert") == 0) return convert_cli(argv[2], argv[3], argc >= 5 ? atoi(argv[4]) : 192);

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    Track *trk = &g_eng.trk;
    Mp3Decoder *dec = &g_eng.dec;
    Mp3FrameHeader demo_hdr = { 1, 3, 0, 128000, 44100, 0, 0, 1, 2, 2, 417, 32 };
    trk->first_hdr = demo_hdr;
    trk->sample_rate = 44100;
    trk->channels = 2;
    snprintf(trk->title, sizeof(trk->title), "PRESS O TO OPEN A FILE - SYNTH DEMO");
    snprintf(trk->kind, sizeof(trk->kind), "SYNTH DEMO");

    /* Volume and modes always come back; the last track and list only when no file is given */
    char resume[1024];
    double resume_at;
    state_load(resume, sizeof(resume), &resume_at);
    int resumed = 0;
    struct stat arg_st;
    if (argc == 2 && stat(argv[1], &arg_st) == 0 && !S_ISDIR(arg_st.st_mode)) {
        /* One file: it, with its folder as the list */
        pl_set_folder(argv[1]);
        if (g_pl.cur < 0 || !load_track(g_pl.it[g_pl.cur].path, trk))
            fprintf(stderr, "Could not load '%s' (MP3, WAV, AIFF and FLAC are supported)\n", argv[1]);
    } else if (argc >= 2) {
        /* Several, or a folder: a list of exactly these */
        for (int i = 1; i < argc; i++) {
            char abs_path[1024];
            pl_absolute(argv[i], abs_path, sizeof(abs_path));
            if (!pl_add_path(abs_path, 1, 0, 0)) fprintf(stderr, "Nothing to play in '%s'\n", argv[i]);
        }
        for (int i = 0; i < g_pl.n; i++) {
            if (load_track(g_pl.it[i].path, trk)) { g_pl.cur = i; break; }
            g_pl.it[i].bad = 1;
        }
    } else if (resume[0]) {
        pl_load_saved();
        int i = pl_find(resume);
        if (i >= 0) g_pl.cur = i;
        else pl_set_folder(resume);
        resumed = g_pl.cur >= 0 && load_track(g_pl.it[g_pl.cur].path, trk);
    }

    GuiWindow gui;
    g_eng.demo_frames = 2000;
    g_eng.hdr = trk->first_hdr;
    audio_init(&g_eng.ao, trk->sample_rate, trk->channels);
    gui_init(&gui);
    fbrowse_init();
    pl_update_filter();
    mpris_init();

    if (resumed) {
        /* Back where it stopped, paused: one press of play carries on */
        g_eng.cur_frame = seek_track(dec, trk, (int)(resume_at * trk->sample_rate / 1152.0));
        g_eng.paused = 1;
    }
    if (pipe2(g_eng.wake_fd, O_NONBLOCK | O_CLOEXEC) < 0) g_eng.wake_fd[0] = g_eng.wake_fd[1] = -1;

    pthread_t engine;
    if (pthread_create(&engine, NULL, engine_main, NULL) != 0) {
        fprintf(stderr, "Could not start the playback thread\n");
        gui_close(&gui);
        return 1;
    }

    static Mp3Decoder view;       /* what the window draws: the decoder as of this frame */
    static FilePicker picker = { .fd = -1 };
    unsigned seen_serial = g_eng.serial;
    int first_pass = 1, probe_at = 0;
    double next_frame = 0.0, last_frame = 0.0;

    pthread_mutex_lock(&g_lock);
    while (!g_quit) {
        /* Sleep until the next frame, or until something happens */
        double now = now_seconds();
        int timeout = (next_frame > now) ? (int)((next_frame - now) * 1000.0) + 1 : 0;
        struct pollfd fds[3] = {
            { gui_fd(&gui), POLLIN, 0 }, { g_eng.wake_fd[0], POLLIN, 0 }, { g_bus.fd, POLLIN, 0 }
        };
        pthread_mutex_unlock(&g_lock);
        poll(fds, 3, timeout);
        pthread_mutex_lock(&g_lock);
        if (fds[1].revents & POLLIN) {
            char drain[64];
            while (read(g_eng.wake_fd[0], drain, sizeof(drain)) > 0) { }
        }

        gui_poll(&gui);
        bus_poll();
        if (g_input_seen && last_frame + 0.016 < next_frame) next_frame = last_frame + 0.016; /* answer soon */
        g_input_seen = 0;
        char *dropped = x11_dnd_fetch(&gui);

        if (g_mpris_raise && gui.mode == 1) {
            uint32_t data[5] = { 2 /* a pager-like source */, 0, 0, 0, 0 };
            x11_send_wm_message(&gui, gui.atom_active, data);
        }
        g_mpris_raise = 0;

        /* The engine moved on to the track read ahead: the list follows */
        if (g_eng.swaps) {
            g_eng.swaps = 0;
            pl_walk(1, 1, 1);
        }

        const char *to_load = NULL;   /* a file to open, its folder becoming the list */
        int step = 0;                 /* -1 / 1: to the previous / next list item */
        int did_seek = 0;
        int act = g_gui_action;
        g_gui_action = 0;
        if (act == 5) break;
        if (act != 0) {
            int rate = trk->sample_rate > 0 ? trk->sample_rate : 44100;
            int total = (trk->total_frames > 0) ? trk->total_frames : g_eng.demo_frames;
            int skip = (int)(5.0 * rate / 1152.0 + 0.5);
            int target = 0, do_seek = 0;
            if (act == 1) {
                g_eng.paused = !g_eng.paused;
                if (!g_eng.paused) g_eng.seek_fade = 256;
            }
            else if (act == 3) { target = g_eng.cur_frame - skip; do_seek = 1; }
            else if (act == 4) { target = g_eng.cur_frame + skip; do_seek = 1; }
            else if (act == 6) picker_open(&picker, 0, PICK_OPEN);
            else if (act == 7) gui_set_bar(&gui, !g_bar_mode);
            else if (act == 8) { g_conv.open = !g_conv.open; g_pl_open = 0; }
            else if (act == 9) {
                if (g_conv.state == CONV_RUNNING)   conv_cancel(&g_conv);
                else if (g_conv.state == CONV_DONE) to_load = g_conv.first_out; /* hear the (first) result */
                else                                conv_start(&g_conv, trk);
            } else if (act >= 10 && act < 10 + FMT_COUNT && g_conv.state != CONV_RUNNING) {
                g_conv.format = act - 10;
                g_conv.state = CONV_IDLE;
            } else if (act >= 20 && act < 27 && g_conv.state != CONV_RUNNING) {
                g_conv.kbps_i = act - 20;
                g_conv.state = CONV_IDLE;
            } else if (act >= 30 && act <= 32 && g_conv.state != CONV_RUNNING) {
                g_conv.state = CONV_IDLE;
                g_conv.use_files = (act != 30);
                if (act == 32 || (act == 31 && !g_conv.n_chosen)) picker_open(&picker, 1, PICK_CONVERT);
            } else if (act == 40 || act == 41) {
                /* Like a CD player, PREV first goes back to the start of a track
                 * that has been playing for more than three seconds */
                if (act == 40 && g_eng.cur_frame * 1152.0 / rate > 3.0) do_seek = 1;
                else step = (act == 40) ? -1 : 1;
            } else if (act == 50) {
                g_pl_open = !g_pl_open;
                g_conv.open = 0;
                pl_show_current();
            } else if (act == 51) {
                pl_clear();
            } else if (act == 52) {
                picker_open(&picker, 1, PICK_ADD);
            } else if (act == 53) {
                g_albumart.show_big = !g_albumart.show_big;
            } else if (act >= 2000 && act - 2000 < g_pl.n) {
                int i = act - 2000;
                g_pl.it[i].bad = 0; /* asked for by name: worth another try */
                pl_set_cur(i);
                if (engine_jump(i, 0)) g_eng.paused = 0;
                else osd_show("CANNOT READ THAT FILE");
            } else if (act < 0) {
                pl_remove(-act - 1);
                pl_clamp_scroll();
            } else if (act >= 1000 && act < 2000) {
                target = (int)(((long)total * (act - 1000)) / 1000);
                do_seek = 1;
            }
            if (do_seek) {
                if (target < 0) target = 0;
                if (target >= total) target = total - 1;
                g_eng.cur_frame = (trk->total_frames > 0) ? seek_track(dec, trk, target) : target;
                g_eng.ended = 0;
                did_seek = 1;
            }
        }
        if (g_seek_to >= 0.0 && trk->total_frames > 0) {
            int target = (int)((g_seek_to * trk->sample_rate + (double)trk->skip_start) / 1152.0);
            g_eng.cur_frame = seek_track(dec, trk, target);
            g_eng.ended = 0;
            did_seek = 1;
        }
        g_seek_to = -1.0;
        if (did_seek) {
            g_eng.seek_fade = 256;
            eq_reset();
            mpris_seeked();
        }
        if (g_open_uri_path[0]) to_load = g_open_uri_path;

        conv_poll(&g_conv);
        if (picker_poll(&picker)) {
            if (picker.purpose == PICK_CONVERT) {
                conv_choose(&g_conv, picker.out);
            } else if (picker.purpose == PICK_OPEN) {
                to_load = picker.out;
            } else {
                /* Add: the files chosen, one per line, onto the end of the list */
                int before = g_pl.n, added = 0;
                for (char *p = picker.out; *p; ) {
                    size_t len = strcspn(p, "\r\n");
                    char one = p[len];
                    p[len] = '\0';
                    added += pl_add_path(p, 1, 0, 0);
                    p[len] = one;
                    p += len;
                    while (*p == '\r' || *p == '\n') p++;
                }
                char note[32];
                snprintf(note, sizeof(note), "%d ADDED", added);
                osd_show(note);
                if (added && !trk->path[0]) { pl_set_cur(before); engine_jump(before, 1); g_eng.paused = 0; }
            }
        }
        g_conv.picking = (picker.pid > 0 && picker.purpose == PICK_CONVERT);

        /* A drop: onto the open list it adds; anywhere else it becomes the list and plays */
        if (dropped) {
            int found = 0;
            for (char *p = dropped; *p; ) {
                char *nl = strchr(p, '\n');
                if (nl) *nl = '\0';
                found += pl_add_path(p, 1, 1, 0);
                if (nl) { *nl = '\n'; p = nl + 1; } else break;
            }
            if (!found) {
                osd_show("NOTHING TO PLAY THERE");
            } else {
                int adding = g_pl_open, before = adding ? g_pl.n : 0;
                if (!adding) pl_clear();
                for (char *p = dropped; *p; ) {
                    char *nl = strchr(p, '\n');
                    if (nl) *nl = '\0';
                    pl_add_path(p, 1, 0, 0);
                    if (nl) p = nl + 1; else break;
                }
                char note[32];
                snprintf(note, sizeof(note), "%d ADDED", found);
                osd_show(note);
                if (!adding || !trk->path[0]) {
                    pl_set_cur(before);
                    if (engine_jump(before, 1)) g_eng.paused = 0;
                }
            }
            free(dropped);
        }

        if (to_load) {
            char path[1024];
            snprintf(path, sizeof(path), "%s", to_load);
            pl_set_folder(path);
            if (g_pl.cur >= 0 && engine_jump(g_pl.cur, 0)) g_eng.paused = 0;
            else osd_show("CANNOT READ THAT FILE");
            g_open_uri_path[0] = '\0';
        }

        if (step) engine_jump(pl_walk(step, 0, 1), step);

        /* The track is over and nothing was read ahead for it */
        if (g_eng.ended) {
            if (g_eng.next_ready) {
                g_eng.ended = 0; /* it arrived just now: the engine takes it */
            } else {
                int was = g_pl.cur, i = pl_walk(1, 1, 1);
                if (i >= 0 && i == was) {
                    /* Repeating a list of one */
                    g_eng.cur_frame = 0;
                    g_eng.ended = 0;
                    memset(dec, 0, sizeof(*dec));
                } else if (i < 0 || !engine_jump(i, 1)) {
                    /* Repeat off and the list is done: stop at the start of the last track */
                    g_eng.cur_frame = 0;
                    g_eng.ended = 0;
                    g_eng.paused = 1;
                    memset(dec, 0, sizeof(*dec));
                }
            }
        }

        /* A different track from the one on screen, however it came about */
        if (g_eng.serial != seen_serial || first_pass) {
            seen_serial = g_eng.serial;
            if (!first_pass) state_save(trk, 0.0);
            first_pass = 0;
            if (g_conv.state == CONV_DONE || g_conv.state == CONV_FAILED) g_conv.state = CONV_IDLE;
            if (g_pl.cur >= 0 && trk->path[0]) {
                PlItem *it = &g_pl.it[g_pl.cur];
                if (trk->sample_rate > 0) it->secs = (int)(trk->total_samples / trk->sample_rate);
            }
            pl_show_current();
            art_track_changed();
            if (g_eng.serial != seen_serial) continue;
        }

        /* Read the next track ahead of time, so the two join without a gap */
        int upcoming = (trk->path[0] && !g_eng.paused && !g_eng.ended && g_repeat != REPEAT_ONE) ? pl_walk(1, 1, 0) : -1;
        if (g_eng.next_ready && (upcoming < 0 || strcmp(g_eng.next.path, g_pl.it[upcoming].path))) {
            track_free(&g_eng.next);
            g_eng.next_ready = 0;
        }
        if (!g_eng.next_ready && upcoming >= 0 && upcoming != g_pl.cur && trk->sample_rate > 0 &&
            (trk->total_frames - g_eng.cur_frame) * 1152.0 / trk->sample_rate < 8.0) {
            char path[1024];
            snprintf(path, sizeof(path), "%s", g_pl.it[upcoming].path);
            static Track ahead;
            memset(&ahead, 0, sizeof(ahead));
            pthread_mutex_unlock(&g_lock);
            int ok = load_track(path, &ahead);
            pthread_mutex_lock(&g_lock);
            if (ok) {
                g_eng.next = ahead;
                g_eng.next_ready = 1;
            } else {
                g_pl.it[upcoming].bad = 1;
            }
        }

        /* One more list item's tags and length each time around */
        if (probe_at >= g_pl.n) probe_at = 0;
        for (int tries = 0; tries < 64 && probe_at < g_pl.n; tries++, probe_at++) {
            if (g_pl.it[probe_at].probed) continue;
            pthread_mutex_unlock(&g_lock);
            pl_probe(&g_pl.it[probe_at]);
            pthread_mutex_lock(&g_lock);
            break;
        }

        mpris_sync();
        pthread_cond_signal(&g_cond);

        now = now_seconds();
        if (now >= next_frame) {
            int total = (trk->total_frames > 0) ? trk->total_frames : g_eng.demo_frames;
            Mp3FrameHeader hdr = g_eng.hdr;
            memcpy(&view, dec, sizeof(view));
            if (g_bar_mode) render_bar_frame(&view, trk, g_eng.cur_frame, total, trk->sample_rate, g_eng.paused);
            else            render_gui_frame(&view, &hdr, trk, g_eng.cur_frame, total, g_eng.paused, picker.pid > 0 && picker.purpose == PICK_OPEN);
            last_frame = now;
            next_frame = now + (g_eng.paused ? 0.1 : 0.05);
            pthread_mutex_unlock(&g_lock);
            gui_present(&gui);
            pthread_mutex_lock(&g_lock);
        }
    }

    g_eng.stop = 1;
    pthread_cond_signal(&g_cond);
    double position = (trk->sample_rate > 0) ? g_eng.cur_frame * 1152.0 / trk->sample_rate : 0.0;
    pthread_mutex_unlock(&g_lock);
    pthread_join(engine, NULL);

    state_save(trk, position);
    picker_cancel(&picker);
    conv_cancel(&g_conv);
    if (g_albumart.file_is_temp) unlink(g_albumart.file);

    gui_close(&gui);
    audio_close(&g_eng.ao);
    bus_close();
    track_free(trk);
    track_free(&g_eng.next);
    return 0;
}
