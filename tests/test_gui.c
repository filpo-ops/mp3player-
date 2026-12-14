/* GUI renderer tests: UTF-8 decoding, extended Unicode pixel fonts, and layout metrics */
#include "test.h"
#include "gui.h"

int main(void) {
    /* UTF-8 decoding: ASCII, 2-byte, 3-byte, 4-byte, and malformed bytes */
    const char *p = "A\xC3\xA9\xE2\x99\xAA\xF0\x9F\x8E\xB5";
    CHECK(gui_utf8_next(&p) == 'A', "ASCII decode");
    CHECK(gui_utf8_next(&p) == 0xE9, "Latin-1 2-byte decode");
    CHECK(gui_utf8_next(&p) == 0x266A, "3-byte music note decode");
    CHECK(gui_utf8_next(&p) == 0x1F3B5, "4-byte emoji decode");
    CHECK(gui_utf8_next(&p) == 0, "NUL end");

    const char *bad = "\xC0\xAF\xED\xA0\x80\xFF" "Z";
    CHECK(gui_utf8_next(&bad) == 0xFFFD, "overlong rejected");
    while (*bad && *bad != 'Z') gui_utf8_next(&bad);
    CHECK(gui_utf8_next(&bad) == 'Z', "recovers after invalid bytes");

    /* Width calculation counts grapheme clusters, not UTF-8 bytes */
    CHECK(TEXT_W("", 1) == 0 && SMALL_W("") == 0, "empty width is 0");
    CHECK(TEXT_W("Cafe", 1) == TEXT_W("Caf\xC3\xA9", 1), "NFC accented width matches ASCII: %d vs %d",
          TEXT_W("Cafe", 1), TEXT_W("Caf\xC3\xA9", 1));
    CHECK(TEXT_W("Cafe", 1) == TEXT_W("Cafe\xCC\x81", 1), "NFD combining accent width matches ASCII: %d vs %d",
          TEXT_W("Cafe", 1), TEXT_W("Cafe\xCC\x81", 1));
    CHECK(SMALL_W("Bj\xC3\xB6rk") == 5 * 6 - 1, "SMALL_W counts code points: %d", SMALL_W("Bj\xC3\xB6rk"));

    /* Extended glyphs: distinct from '?' and tofu box */
    uint64_t q8 = gui_font8_glyph('?', 0), tofu8 = gui_font8_glyph(0x4E2D, 0);
    uint64_t q5 = gui_font5_glyph('?', 0), tofu5 = gui_font5_glyph(0x4E2D, 0);
    CHECK(q8 != tofu8 && q5 != tofu5, "tofu box differs from '?'");

    /* Latin-1 NFC and NFD produce identical glyphs */
    CHECK(gui_font8_glyph(0xE9, 0) == gui_font8_glyph('e', 0x0301), "8x8 e-acute NFC == NFD");
    CHECK(gui_font5_glyph(0xE9, 0) == gui_font5_glyph('e', 0x0301), "5x8 e-acute NFC == NFD");
    CHECK(gui_font8_glyph(0xE9, 0) != gui_font8_glyph('E', 0), "8x8 e-acute has visible accent");
    CHECK(gui_font5_glyph(0xF6, 0) != gui_font5_glyph('o', 0), "5x8 o-umlaut has visible accent");

    /* Latin Extended-A, Greek, Cyrillic, and musical notes */
    static const uint32_t SAMPLES[] = {
        0x00C7, 0x00D8, 0x00DF, 0x0141, 0x010C, 0x0160, 0x017D, 0x0152, /* Ç Ø ß Ł Č Š Ž Œ */
        0x0394, 0x03A9, 0x03B1, 0x03C0,                                 /* Δ Ω α π */
        0x0414, 0x0416, 0x042F, 0x0434, 0x0451,                         /* Д Ж Я д ё */
        0x20AC, 0x266A, 0x266B                                          /* € ♪ ♫ */
    };
    for (size_t i = 0; i < sizeof(SAMPLES) / sizeof(SAMPLES[0]); i++) {
        uint64_t g8 = gui_font8_glyph(SAMPLES[i], 0);
        uint64_t g5 = gui_font5_glyph(SAMPLES[i], 0);
        CHECK(g8 != 0 && g8 != q8 && g8 != tofu8, "8x8 glyph U+%04X rendered", SAMPLES[i]);
        CHECK(g5 != 0 && g5 != q5 && g5 != tofu5, "5x8 glyph U+%04X rendered", SAMPLES[i]);
    }

    /* Smoke test drawing multilingual text into the framebuffer */
    memset(g_fb, 0, sizeof(g_fb));
    memset(g_cover, 0, sizeof(g_cover));
    gui_text(10, 10, "Caf\xC3\xA9 Bj\xC3\xB6rk \xCE\xA9 \xD0\x9C\xD1\x83\xD0\xB7\xD1\x8B\xD0\xBA\xD0\xB0 \xE2\x99\xAA", C_WHITE, 1);
    gui_small(10, 24, "Dvo\xC5\x99\xC3\xA1" "k \xC5\x81\xC3\xB3" "d\xC5\xBA \xE2\x80\x94 \xCE\x91\xCE\xB8\xCE\xAE\xCE\xBD\xCE\xB1", C_CYAN);
    int lit = 0;
    for (int i = 0; i < GUI_W * 40; i++) if (g_cover[i]) lit++;
    CHECK(lit > 200, "multilingual text drew %d pixels", lit);

    return test_done("gui");
}
