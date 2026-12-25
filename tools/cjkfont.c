/* Makes src/cjk_font.h, the font for Japanese, Chinese and Korean, out of a 12-pixel
 * BDF font. Only for changing the font; the player builds from the header alone:
 *
 *   make build/cjkfont
 *   build/cjkfont fusion-pixel-12px-monospaced-ja.bdf > src/cjk_font.h
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define SIZE 12          /* glyphs are SIZE x SIZE bits, in rows from the top, left to right */
#define CHARS (SIZE * SIZE / 6)
#define PER_LINE 4

static uint16_t rows[0x10000][SIZE];
static uint8_t have[0x10000];

/* The blocks taken: CJK punctuation, kana, bopomofo, Korean letters, circled and square
 * forms; the ideographs and extension A; Hangul; compatibility ideographs; full-width */
static int wanted(long cp) {
    return (cp >= 0x3000 && cp <= 0x9FFF && !(cp >= 0x4DC0 && cp <= 0x4DFF)) || (cp >= 0xAC00 && cp <= 0xD7A3) ||
           (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFF01 && cp <= 0xFFEE);
}

int main(int argc, char **argv) {
    FILE *f = argc == 2 ? fopen(argv[1], "r") : NULL;
    if (!f) {
        fprintf(stderr, "usage: cjkfont 12px-font.bdf > src/cjk_font.h\n");
        return 1;
    }
    char line[512], version[64] = "?";
    long cp = -1;
    int w = 0, h = 0, x = 0, y = 0, ascent = 10, row = -1, fits = 1;
    while (fgets(line, sizeof(line), f)) {
        unsigned bits;
        if (sscanf(line, "FONT_VERSION \"%63[^\"]", version) == 1 || sscanf(line, "FONT_ASCENT %d", &ascent) == 1 ||
            sscanf(line, "ENCODING %ld", &cp) == 1 || sscanf(line, "BBX %d %d %d %d", &w, &h, &x, &y) == 4) continue;
        if (!strncmp(line, "BITMAP", 6)) { row = 0; fits = 1; continue; }
        if (!strncmp(line, "ENDCHAR", 7)) {
            if (cp >= 0 && wanted(cp)) have[cp] = (uint8_t)fits;   /* (the two tall marks of vertical text do not) */
            row = -1;
            continue;
        }
        if (row < 0 || cp < 0 || !wanted(cp) || sscanf(line, "%x", &bits) != 1) continue;
        /* a BDF row is padded to whole bytes; put its first pixel at bit SIZE - 1 - x */
        int to = ascent - y - h + row++, pad = (w + 7) / 8 * 8, shift = pad - SIZE + x;
        unsigned v = shift >= 0 ? bits >> shift : bits << -shift;
        if (to < 0 || to >= SIZE || x < 0 || x + w > SIZE) {
            if (bits) fits = 0;
            continue;
        }
        rows[cp][to] = (uint16_t)(v & ((1u << SIZE) - 1));
    }
    fclose(f);

    int runs = 0, glyphs = 0;
    for (int c = 0; c < 0x10000; c++) {
        glyphs += have[c];
        runs += have[c] && !(c && have[c - 1]);
    }
    printf("/* %d Japanese, Chinese and Korean characters, 12 x 12 pixels each. Made by tools/cjkfont.c\n"
           " * from Fusion Pixel 12px Mono (ja) %s, https://github.com/TakWolf/fusion-pixel-font,\n"
           " * Copyright (c) 2022, TakWolf (https://takwolf.com). This font data is under the SIL Open\n"
           " * Font License 1.1; the licence, and those of the fonts it is drawn from, are in\n"
           " * licenses/fusion-pixel-font/. Do not edit: run the tool again. */\n"
           "#ifndef CJK_FONT_H\n#define CJK_FONT_H\n\n#include <stdint.h>\n\n", glyphs, version);
    printf("/* Runs of characters that are there: the first, and how many follow on in CJK_GLYPH */\n"
           "#define CJK_RUNS %d\nstatic const struct { uint16_t first, count; } CJK_RUN[CJK_RUNS] = {", runs);
    for (int c = 0, k = 0; c < 0x10000; c++) {
        if (!have[c]) continue;
        int n = 1;
        while (c + n < 0x10000 && have[c + n]) n++;
        printf("%s{0x%04X,%d},", k++ % 8 ? "" : "\n    ", c, n);
        c += n;
    }
    printf("\n};\n\n/* Six pixels to a character ('0' + the bits), %d characters to a glyph, %d glyphs to a line */\n"
           "#define CJK_GLYPHS %d\nstatic const char CJK_GLYPH[(CJK_GLYPHS + %d) / %d][%d] = {",
           CHARS, PER_LINE, glyphs, PER_LINE - 1, PER_LINE, CHARS * PER_LINE + 1);
    int k = 0;
    for (int c = 0; c < 0x10000; c++) {
        if (!have[c]) continue;
        if (k++ % PER_LINE == 0) printf("%s\n    \"", k > 1 ? "\"," : "");
        for (int r = 0; r < SIZE; r++)
            for (int s = SIZE - 6; s >= 0; s -= 6) {
                char ch = (char)('0' + (rows[c][r] >> s & 63));
                printf(ch == '\\' ? "\\\\" : "%c", ch);
            }
    }
    printf("\"\n};\n\n#endif\n");
    return 0;
}
