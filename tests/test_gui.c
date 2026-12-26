/* GUI renderer tests: UTF-8 decoding, extended Unicode pixel fonts, themes, visualizers, and layout metrics */
#include "test.h"
#include "controls.h"
#include "gui.h"
#include "panels.h"
#include "playlist.h"
#include "screen.h"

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

    /* Japanese, Chinese and Korean: 12 pixels to a character in both fonts, drawn from
     * two pixels above the line to two below it, and nowhere else */
    const char *lucy = "\xE3\x83\xAB\xE3\x83\xBC\xE3\x82\xB7\xE3\x83\xBC";   /* four kana */
    CHECK(TEXT_W(lucy, 1) == 47 && TEXT_W(lucy, 2) == 94 && SMALL_W(lucy) == 47, "four kana are %d, %d and %d wide",
          TEXT_W(lucy, 1), TEXT_W(lucy, 2), SMALL_W(lucy));
    CHECK(TEXT_W("A\xE4\xB8\xAD" "B", 1) == 9 + 12 + 8, "letters and ideographs mixed");
    memset(g_cover, 0, sizeof(g_cover));
    gui_text(100, 100, "\xED\x95\x9C\xE4\xB8\xAD", C_WHITE, 2);
    int inside = 0, outside = 0;
    for (int y = 0; y < GUI_H; y++)
        for (int px = 0; px < GUI_W; px++)
            if (g_cover[y * GUI_W + px]) {
                if (px >= 100 && px < 148 && y >= 96 && y < 120) inside++;
                else outside++;
            }
    CHECK(inside > 200 && !outside, "two characters at 2x: %d pixels inside, %d outside", inside, outside);

    /* Written apart, as a Mac names files, they are the same: Hangul letters, voiced kana */
    static const struct { const char *apart, *whole; } SAME[] = {
        { "\xE1\x84\x92\xE1\x85\xA1\xE1\x86\xAB", "\xED\x95\x9C" },          /* h + a + n */
        { "\xE1\x84\x80\xE1\x85\xB3", "\xEA\xB7\xB8" },                      /* g + eu */
        { "\xE3\x81\x8B\xE3\x82\x99", "\xE3\x81\x8C" },                      /* ka, voiced */
        { "\xE3\x83\x8F\xE3\x82\x9A", "\xE3\x83\x91" },                      /* katakana pa */
        { "\xE3\x83\x9B\xE3\x82\x99", "\xE3\x83\x9C" },                      /* katakana bo */
        { "\xE3\x82\xA6\xE3\x82\x99", "\xE3\x83\xB4" },                      /* katakana vu */
        { "\xE3\x81\xA8\xE3\x82\x99", "\xE3\x81\xA9" },                      /* do */
    };
    static uint8_t first[GUI_W * 40];
    for (size_t i = 0; i < sizeof(SAME) / sizeof(SAME[0]); i++) {
        memset(g_cover, 0, sizeof(g_cover));
        gui_text(10, 10, SAME[i].apart, C_WHITE, 1);
        memcpy(first, g_cover, sizeof(first));
        memset(g_cover, 0, sizeof(g_cover));
        gui_text(10, 10, SAME[i].whole, C_WHITE, 1);
        CHECK(!memcmp(first, g_cover, sizeof(first)) && TEXT_W(SAME[i].apart, 1) == TEXT_W(SAME[i].whole, 1),
              "%s written apart is drawn as %s", SAME[i].apart, SAME[i].whole);
    }

    /* What fits stops at a whole character */
    CHECK(gui_fit(lucy, 47, 1) == 12 && gui_fit(lucy, 46, 1) == 9 && gui_fit(lucy, 5, 1) == 0, "gui_fit in kana");
    CHECK(gui_fit("Cafe\xCC\x81s", 35, 1) == 6 && gui_fit("Cafe", 23, 0) == 4 && gui_fit("", 9, 1) == 0, "gui_fit in letters");

    /* Color themes: cycle through all themes, verify distinct palettes & key lookup */
    CHECK(gui_theme_by_key("amber") == THEME_AMBER, "theme lookup amber");
    CHECK(gui_theme_by_key("phosphor") == THEME_PHOSPHOR, "theme lookup phosphor");
    CHECK(gui_theme_by_key("synthwave") == THEME_SYNTHWAVE, "theme lookup synthwave");
    CHECK(gui_theme_by_key("mono") == THEME_MONO, "theme lookup mono");
    CHECK(gui_theme_by_key("unknown") == THEME_SPACE, "theme lookup fallback");
    uint32_t space_cyan = C_CYAN;
    gui_set_theme(THEME_AMBER);
    CHECK(g_theme_idx == THEME_AMBER && C_CYAN != space_cyan && BTN_DARK.face == C_PANEL, "theme switch updates palette & buttons");
    gui_set_theme(THEME_SPACE);
    CHECK(C_CYAN == space_cyan, "theme restored to space blue");

    /* Visualizers: render all 4 modes and TUI spectrum/VU without UB or crash */
    CHECK(viz_mode_by_key("vu") == VIZ_VU && viz_mode_by_key("waterfall") == VIZ_WATERFALL &&
          viz_mode_by_key("lissajous") == VIZ_LISSAJOUS, "viz mode key lookup");
    Mp3Decoder *dec = (Mp3Decoder *)calloc(1, sizeof(Mp3Decoder));
    Mp3FrameHeader hdr = { 1, 3, 0, 192000, 44100, 0, 0, 0, 2, 2, 626, 32, 0 };
    Track trk;
    memset(&trk, 0, sizeof(trk));
    trk.sample_rate = 44100;
    trk.channels = 2;
    snprintf(trk.title, sizeof(trk.title), "Test - Caf\xC3\xA9");
    snprintf(trk.kind, sizeof(trk.kind), "MP3");
    for (int i = 0; i < 32; i++) dec->subband_energy[i] = 0.5f;
    for (int i = 0; i < 1152 * 2; i++) dec->pcm_out[i] = (int16_t)(16000.0 * sin(i * 0.05));
    spectrum_update(dec);
    vu_update(dec, 2);
    CHECK(g_vu_rms[0] > 0.1f && g_vu_rms[1] > 0.1f, "VU RMS updated: %.3f %.3f", g_vu_rms[0], g_vu_rms[1]);
    for (int m = 0; m < VIZ_COUNT; m++) {
        g_viz_mode = m;
        memset(g_fb, 0, sizeof(g_fb));
        gui_visualizer_panel(dec, &hdr, 0);
        int drawn = 0;
        for (int i = 0; i < GUI_W * GUI_H; i++) if (g_fb[i]) drawn++;
        CHECK(drawn > 10000, "visualizer mode %d rendered %d pixels", m, drawn);
    }
    g_viz_mode = VIZ_VU;
    render_tui_frame(dec, &hdr, &trk, 10, 100, 0);
    CHECK(strstr(g_tui_buf, "dB") != NULL, "TUI VU mode renders dB readout");
    g_viz_mode = VIZ_SPECTRUM;

    /* The terminal's list: the times stand in one column, whatever the names are written in */
    static const char *const NAMES[3] = { "/m/Plain name.mp3", "/m/Caf\xC3\xA9.mp3", "/m/\xE6\x9C\x88\xE4\xBA\xAE Moon.mp3" };
    static const int EXTRA[3] = { 0, 1, 2 };   /* bytes less columns: e-acute is 2 for 1, an ideograph 3 for 2 */
    pl_clear();
    for (int i = 0; i < 3; i++) { pl_append(NAMES[i]); g_pl.it[i].secs = 61; }
    g_pl.cur = -1;
    g_pl_open = 1;
    render_tui_frame(dec, &hdr, &trk, 10, 100, 0);
    for (int i = 0; i < 3; i++) {
        char num[16];
        snprintf(num, sizeof(num), " %d. ", i + 1);
        const char *row = strstr(strstr(g_tui_buf, "PLAYLIST"), num), *time = row ? strstr(row, "01:01") : NULL;
        CHECK(time && time - row == 4 + 58 + 1 + EXTRA[i], "row %d has its time at byte %d", i, time ? (int)(time - row) : -1);
    }
    g_pl_open = 0;
    pl_clear();

    /* Metadata inspector overlay renders cleanly with full tags & path */
    snprintf(trk.tags.title, sizeof(trk.tags.title), "Caf\xC3\xA9 de Flore");
    snprintf(trk.tags.artist, sizeof(trk.tags.artist), "Bj\xC3\xB6rk");
    snprintf(trk.tags.album, sizeof(trk.tags.album), "Homogenic");
    snprintf(trk.tags.year, sizeof(trk.tags.year), "1997");
    trk.tags.track_no = 4;
    trk.has_replay_gain = 1; trk.replay_gain = -4.25f;
    trk.tags.has_replay_peak = 1; trk.tags.replay_peak = 0.9123f;
    snprintf(trk.path, sizeof(trk.path), "/music/very/long/path/to/album/04 - Caf\xC3\xA9 de Flore.flac");
    memset(g_fb, 0, sizeof(g_fb));
    gui_info_panel(&trk, &hdr);
    int info_px = 0;
    for (int i = 0; i < GUI_W * GUI_H; i++) if (g_fb[i]) info_px++;
    CHECK(info_px > 40000, "metadata inspector rendered %d pixels", info_px);

    /* Each tag in it shows: giving it a value changes the picture */
    static uint32_t before[GUI_W * GUI_H];
    for (int k = 0; k < 5; k++) {
        memcpy(before, g_fb, sizeof(before));
        if (k == 0) snprintf(trk.tags.album_artist, sizeof(trk.tags.album_artist), "Bj\xC3\xB6rk & Friends");
        if (k == 1) snprintf(trk.tags.genre, sizeof(trk.tags.genre), "Trip-Hop; Electronic");
        if (k == 2) trk.tags.track_total = 10;
        if (k == 3) trk.tags.disc_no = 1;
        if (k == 4) trk.tags.disc_total = 2;
        memset(g_fb, 0, sizeof(g_fb));
        gui_info_panel(&trk, &hdr);
        CHECK(memcmp(before, g_fb, sizeof(before)), "metadata inspector shows tag %d", k);
    }

    free(dec);

    return test_done("gui");
}
