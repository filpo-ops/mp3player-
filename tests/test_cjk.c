/* The Japanese, Chinese and Korean font: what it has, and that the lookup finds the right glyph */
#include "test.h"
#include "cjk.h"
#include "mp3dec.h"
#include "tags.h"
#include "track.h"

static int same(uint32_t cp, const char *const want[CJK_SIZE]) {
    uint16_t rows[CJK_SIZE];
    if (!cjk_glyph(cp, rows)) return 0;
    for (int y = 0; y < CJK_SIZE; y++)
        for (int x = 0; x < CJK_SIZE; x++)
            if ((rows[y] >> (CJK_SIZE - 1 - x) & 1) != (want[y][x] == '#')) return 0;
    return 1;
}

int main(void) {
    static const char *const NAKA[CJK_SIZE] = {   /* U+4E2D, the middle */
        "............",
        ".....#......",
        ".....#......",
        "###########.",
        "#....#....#.",
        "#....#....#.",
        "#....#....#.",
        "###########.",
        ".....#......",
        ".....#......",
        ".....#......",
        ".....#......",
    };
    CHECK(same(0x4E2D, NAKA), "U+4E2D is drawn as it should be");

    /* All kana, all Hangul syllables, and the ideographs of everyday text */
    uint16_t rows[CJK_SIZE], other[CJK_SIZE];
    int kana = 0, hangul = 0, han = 0, blank = 0;
    for (uint32_t cp = 0x3041; cp <= 0x30FF; cp++) kana += cjk_width(cp) == CJK_SIZE;
    for (uint32_t cp = 0xAC00; cp <= 0xD7A3; cp++) {
        hangul += cjk_glyph(cp, rows);
        int ink = 0;
        for (int y = 0; y < CJK_SIZE; y++) ink |= rows[y];
        blank += !ink;
    }
    for (uint32_t cp = 0x4E00; cp <= 0x9FFF; cp++) han += cjk_width(cp) > 0;
    CHECK(kana >= 187 && hangul == 11172 && !blank && han > 19000, "%d kana, %d hangul (%d blank), %d ideographs", kana, hangul, blank, han);

    /* Neighbours are not each other, at the ends of the font either */
    CHECK(cjk_glyph(0xAC00, rows) && cjk_glyph(0xAC01, other) && memcmp(rows, other, sizeof(rows)), "U+AC00 and U+AC01 differ");
    CHECK(cjk_glyph(0x3000, rows) && !rows[5], "the ideographic space is blank");
    CHECK(cjk_width(0xFF21) == 12 && cjk_width(0xFF76) == 6, "full-width and half-width forms");
    static const uint32_t NONE[] = { 0, 'A', 0x2FFF, 0x3031, 0xD7A4, 0xE000, 0xFFFD, 0xFFFF, 0x20000, 0x10FFFF, 0xFFFFFFFF };
    for (size_t i = 0; i < sizeof(NONE) / sizeof(NONE[0]); i++)
        CHECK(!cjk_glyph(NONE[i], rows) && !cjk_width(NONE[i]), "U+%04X is not in the font", NONE[i]);
    /* A file without tags shows its name as it is */
    init_dsp_tables();
    const char *path = test_tmp("\xE5\xA4\x9C\xE3\x81\xAB.mp3");
    uint8_t *buf = (uint8_t *)malloc(1 << 20);
    FILE *in = fopen("tests/data/tones_44.mp3", "rb"), *to = fopen(path, "wb");
    if (buf && in && to) fwrite(buf, 1, fread(buf, 1, 1 << 20, in), to);
    if (in) fclose(in);
    if (to) fclose(to);
    free(buf);
    static Track t;
    CHECK(load_track(path, &t) && !strcmp(t.title, "\xE5\xA4\x9C\xE3\x81\xAB"), "untagged file: '%s'", t.title);
    track_free(&t);

    char line[16];
    utf8_line((const uint8_t *)"a\nb\x1B[\xC2\x9B\xE4\xB8\xAD\x7F\xFF", 13, line, sizeof(line));
    CHECK(!strcmp(line, "a b [  \xE4\xB8\xAD ?"), "control characters become spaces: '%s'", line);
    return test_done("cjk");
}
