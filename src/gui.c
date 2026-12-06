/* The software renderer: the framebuffer, the palette, the layout every control is drawn and hit-tested by, the fonts, icons and widgets */
#include "gui.h"

/* ============================================================================
 * PURE C SOFTWARE-RENDERED 32-BIT RGBA GRAPHICAL INTERFACE
 * ============================================================================ */

uint32_t g_fb[GUI_W * GUI_H];
/* Set for every pixel ever drawn; becomes the window's shape */
uint8_t g_cover[GUI_W * GUI_H];
#define C_LCD_GLOW  0x383913
#define C_LCD_OFF   0x10183A
const GuiRect R_HELP  = PANEL_RECT(396,   8,  22, 18);
const GuiRect R_MIN   = PANEL_RECT(422,   8,  22, 18);
const GuiRect R_CLOSE = PANEL_RECT(448,   8,  22, 18);
const GuiRect R_SEEK  = PANEL_RECT( 12, 320, 470, 26);
const GuiRect R_REPEAT  = PANEL_RECT(490, 320, 40, 26);
const GuiRect R_SHUFFLE = PANEL_RECT(536, 320, 30, 26);
const GuiRect R_MUTE    = PANEL_RECT(572, 320, 30, 26);
const GuiRect R_VOL     = PANEL_RECT(606, 320, 102, 26);
const GuiRect R_PREV  = PANEL_RECT( 12, 356,  94, 44);
const GuiRect R_PLAY  = PANEL_RECT(114, 356, 130, 44);
const GuiRect R_NEXT  = PANEL_RECT(252, 356,  94, 44);
const GuiRect R_OPEN  = PANEL_RECT(354, 356,  64, 44);
const GuiRect R_LIST  = PANEL_RECT(424, 356,  64, 44);
const GuiRect R_EQ    = PANEL_RECT(494, 356,  64, 44);
const GuiRect R_CONV  = PANEL_RECT(564, 356,  80, 44);
const GuiRect R_ART   = PANEL_RECT( 20,  47,  68, 68);
const GuiRect R_QUIT  = PANEL_RECT(650, 356,  58, 44);

/* Equalizer panel, drawn over the visualizers */
const GuiRect R_EQ_PANEL  = PANEL_RECT(12, 132, 696, 178);
const GuiRect R_HELP_PANEL = PANEL_RECT(12, 132, 696, 178);
const GuiRect R_EQ_BYPASS = PANEL_RECT(360, 136, 68, 16);
const GuiRect R_EQ_FLAT   = PANEL_RECT(434, 136, 44, 16);
const GuiRect R_EQ_PRESET[4] = {
    PANEL_RECT(484, 136, 44, 16),
    PANEL_RECT(532, 136, 44, 16),
    PANEL_RECT(580, 136, 48, 16),
    PANEL_RECT(632, 136, 38, 16)
};
const GuiRect R_EQ_CLOSE  = PANEL_RECT(676, 136, 24, 16);

/* File browser panel, drawn over the visualizers */
const GuiRect R_FB_PANEL = PANEL_RECT(12, 132, 696, 178);
const GuiRect R_FB_LIST  = PANEL_RECT(26, 160, 652, 10 * 14);
const GuiRect R_FB_BAR   = PANEL_RECT(682, 160, 12, 10 * 14);
const GuiRect R_FB_UP    = PANEL_RECT(440, 136, 42, 16);
const GuiRect R_FB_HOME  = PANEL_RECT(488, 136, 46, 16);
const GuiRect R_FB_ALL   = PANEL_RECT(540, 136, 76, 16);
const GuiRect R_FB_CLOSE = PANEL_RECT(676, 136, 24, 16);

/* Converter panel, drawn over the visualizers. Formats are listed lossy first. */
const int FMT_ORDER[FMT_COUNT] = { FMT_MP3, FMT_FLAC, FMT_WAV, FMT_AIFF };
const GuiRect R_CV_CLOSE  = PANEL_RECT(676, 136, 24, 16);
const GuiRect R_CV_SRC[2] = { PANEL_RECT(116, 156, 84, 22), PANEL_RECT(206, 156, 72, 22) }; /* playing, files */
const GuiRect R_CV_CHOOSE = PANEL_RECT(598, 156, 98, 22);
const GuiRect R_CV_FMT[FMT_COUNT] = {
    PANEL_RECT(116, 184, 72, 22), PANEL_RECT(194, 184, 72, 22), PANEL_RECT(272, 184, 72, 22), PANEL_RECT(350, 184, 72, 22)
};
const GuiRect R_CV_KBPS[9] = {
    PANEL_RECT(116, 212, 42, 22), PANEL_RECT(162, 212, 42, 22), PANEL_RECT(208, 212, 42, 22), PANEL_RECT(254, 212, 42, 22),
    PANEL_RECT(300, 212, 42, 22), PANEL_RECT(346, 212, 42, 22), PANEL_RECT(392, 212, 42, 22), PANEL_RECT(438, 212, 42, 22),
    PANEL_RECT(484, 212, 42, 22)
};
const GuiRect R_CV_GO = PANEL_RECT(548, 262, 148, 30);
const GuiRect RB_PREV    = {  42, 8, 34, 28 };
const GuiRect RB_PLAY    = {  80, 8, 40, 28 };
const GuiRect RB_NEXT    = { 124, 8, 34, 28 };
const GuiRect RB_SEEK    = { 164, 26, 280, 12 };
const GuiRect RB_VOL     = { 536, 6, 76, 32 };   /* the spectrum: the wheel there sets the volume */
const GuiRect RB_OPEN    = { 618, 8, 28, 28 };
const GuiRect RB_RESTORE = { 650, 8, 28, 28 };
const GuiRect RB_CLOSE   = { 682, 8, 30, 28 };
int g_bar_mode;
int g_dnd_over;   /* something is being dragged over the window */

/* Everything is drawn through gui_rect, clipped to g_clip */
const GuiRect FULL_CLIP = { 0, 0, GUI_W, GUI_H };
GuiRect g_clip = { 0, 0, GUI_W, GUI_H };

/* Pointer position for hover effects (-1 while outside the window), and the
 * control that was just used, drawn pushed in for a few frames */
int g_mouse_x = -1;
int g_mouse_y = -1;
const GuiRect *g_pressed;
int g_pressed_frames;

int in_rect(const GuiRect *r, int x, int y) {
    return x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h;
}

int gui_hover(const GuiRect *r) {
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
const Icon ICON_PLAY  = { 5, 9, { "#....", "##...", "###..", "####.", "#####", "####.", "###..", "##...", "#...." } };
const Icon ICON_PAUSE = { 6, 9, { "##..##", "##..##", "##..##", "##..##", "##..##", "##..##", "##..##", "##..##", "##..##" } };
const Icon ICON_PREV  = { 12, 9, { "#.....#....#", "#....##...##", "#...###..###", "#..####.####", "#.##########",
                                          "#..####.####", "#...###..###", "#....##...##", "#.....#....#" } };
const Icon ICON_NEXT  = { 12, 9, { "#....#.....#", "##...##....#", "###..###...#", "####.####..#", "##########.#",
                                          "####.####..#", "###..###...#", "##...##....#", "#....#.....#" } };
const Icon ICON_EJECT = { 9, 8, { "....#....", "...###...", "..#####..", ".#######.", "#########",
                                         ".........", "#########", "#########" } };
const Icon ICON_POWER = { 9, 9, { "....#....", ".#..#..#.", "#...#...#", "#...#...#", "#.......#",
                                         "#.......#", "#.......#", ".#.....#.", "..#####.." } };
const Icon ICON_CONVERT = { 9, 9, { "......#..", "......##.", "#########", "......##.", "..#...#..",
                                           ".##......", "#########", ".##......", "..#......" } };
const Icon ICON_RESTORE = { 9, 7, { "#########", "#########", "#.......#", "#.......#", "#.......#",
                                           "#.......#", "#########" } };
const Icon ICON_REPEAT  = { 10, 7, { "......#...", ".#######..", "#.....#..#", "#........#", "#..#.....#",
                                            "..#######.", "...#......" } };
const Icon ICON_SHUFFLE = { 10, 7, { "........#.", "##....####", "..#..#..#.", "...##.....", "..#..#..#.",
                                            "##....####", "........#." } };
const Icon ICON_SPEAKER = { 10, 7, { "...#...#..", "..##....#.", "####..#..#", "####..#..#", "####..#..#",
                                            "..##....#.", "...#...#.." } };
const Icon ICON_MUTED   = { 10, 7, { "...#......", "..##.#...#", "####..#.#.", "####...#..", "####..#.#.",
                                            "..##.#...#", "...#......" } };
const Icon ICON_LIST  = { 9, 7, { "##.######", ".........", "##.######", ".........", "##.######", ".........", "##.######" } };
const Icon ICON_EQ    = { 9, 7, { ".#..#..#.", ".#..#..#.", "###.#..#.", ".#.###.#.", ".#..#.###", ".#..#..#.", ".#..#..#." } };
const Icon ICON_MIN   = { 5, 5, { ".....", ".....", ".....", ".....", "#####" } };
const Icon ICON_CLOSE = { 5, 5, { "#...#", ".#.#.", "..#..", ".#.#.", "#...#" } };
const Icon ICON_HELP  = { 5, 5, { ".###.", "#...#", "..##.", ".....", "..#.." } };

const uint8_t BAYER4[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };

void gui_rect(int x, int y, int w, int h, uint32_t col) {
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
void gui_panel(int x, int y, int w, int h, uint32_t fill, uint32_t border, int cut) {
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
void gui_screen(int x, int y, int w, int h) {
    gui_rect(x, y, w, h, C_PANEL_HI);
    gui_rect(x, y, w - 2, h - 2, C_OUTLINE);
    gui_rect(x + 2, y + 2, w - 4, h - 4, C_SCREEN);
}

/* Draw a palette-indexed sprite from pixel_art.h, each art pixel scale x scale */
void gui_sprite(const Sprite *s, int x, int y, int scale) {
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
void gui_bitmap(const uint32_t *px, int w, int h, int x, int y, int scale) {
    for (int r = 0; r < h; r++)
        for (int c = 0; c < w; c++)
            if (px[r * w + c]) gui_rect(x + c * scale, y + r * scale, scale, scale, px[r * w + c] & 0xFFFFFF);
}

void gui_icon(const Icon *ic, int x, int y, uint32_t col, int scale) {
    for (int r = 0; r < ic->h; r++)
        for (int c = 0; c < ic->w; c++)
            if (ic->rows[r][c] == '#') gui_rect(x + c * scale, y + r * scale, scale, scale, col);
}

/* Vertical gradient in 2x2 art pixels, ordered-dithered between two colors */
void gui_dither_vgrad(int x, int y, int w, int h, uint32_t top, uint32_t bottom) {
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

void gui_text(int x, int y, const char *str, uint32_t col, int scale) {
    for (; *str; str++, x += 9 * scale) {
        char c = *str;
        if (c >= 'a' && c <= 'z') c -= 32;
        uint64_t glyph = (c == '|') ? 0x1818181818181818ULL : FONT_8X8[(c < 32 || c > 95) ? '?' - 32 : c - 32];
        gui_glyph(x, y, glyph, 8, col, scale);
    }
}

void gui_small(int x, int y, const char *str, uint32_t col) {
    for (; *str; str++, x += 6) {
        char c = *str;
        gui_glyph(x, y, FONT_5X8[(c < 32 || c > 126) ? '?' - 32 : c - 32], 5, col, 1);
    }
}

/* Bresenham line drawn with a size x size square brush */
void gui_line(int x0, int y0, int x1, int y1, uint32_t col, int size) {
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
void gui_text_glitch(int x, int y, const char *str, uint32_t col, int scale, int split) {
    gui_text(x - split, y, str, C_CYAN, scale);
    gui_text(x + split, y, str, C_PINK, scale);
    gui_text(x, y, str, col, scale);
}
const ButtonStyle BTN_DARK   = { C_PANEL, C_PANEL_HOV, C_PANEL_HI, C_PANEL_LO, C_MUTED };
const ButtonStyle BTN_YELLOW = { C_YELLOW, 0xFFF35A, C_YELLOW_HI, C_YELLOW_LO, C_YELLOW_LO };
const ButtonStyle BTN_RED    = { C_RED, 0xE8407A, C_PINK, C_RED_LO, C_RED_LO };
const ButtonStyle BTN_LIT    = { 0x173A6E, 0x214C8C, C_CYAN, C_PANEL_LO, C_DIM };

/* Pixel button: dark outline with notched corners, light top-left bevel, dark
 * bottom-right; brighter under the pointer, bevel flipped while pushed in.
 * Returns how far the content shifts (2 px while pushed). */
int gui_button(const GuiRect *r, const ButtonStyle *st) {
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
void gui_control(const GuiRect *r, const ButtonStyle *st, const Icon *ic, const char *label,
                        uint32_t ink, const char *hint) {
    int push = gui_button(r, st);
    int iw = ic->w * 2, gw = iw + (label ? 10 + TEXT_W(label, 1) : 0);
    int x = r->x + (r->w - gw) / 2 + push, cy = r->y + r->h / 2 + push;
    gui_icon(ic, x, cy - ic->h, ink, 2);
    if (label) gui_text(x + iw + 10, cy - 4, label, ink, 1);
    if (hint && gui_hover(r)) gui_small(r->x + r->w - 8 - SMALL_W(hint), r->y + 6, hint, st->hint);
}

/* Tag with notched corners, outlined or filled; returns the x after it */
int gui_chip(int x, int y, const char *text, uint32_t col, int filled) {
    int w = SMALL_W(text) + 12;
    gui_rect(x + 2, y, w - 4, 14, col);
    gui_rect(x, y + 2, w, 10, col);
    if (!filled) gui_rect(x + 2, y + 2, w - 4, 10, C_PANEL_LO);
    gui_small(x + 6, y + 4, text, filled ? C_OUTLINE : col);
    return x + w + 6;
}

/* Box heading: yellow tab, title in cyan capitals, small subtitle flush right */
void gui_heading(int x, int y, int w, const char *title, const char *sub) {
    gui_rect(x, y + 1, 6, 6, C_YELLOW);
    gui_text(x + 10, y, title, C_CYAN, 1);
    gui_small(x + w - SMALL_W(sub), y + 1, sub, C_MUTED);
}

/* Label on the left, value flush right, dotted leader between them */
void gui_readout(int x, int y, int w, const char *label, const char *value, uint32_t col) {
    int vx = x + w - SMALL_W(value);
    gui_small(x, y, label, C_MUTED);
    for (int dx = x + SMALL_W(label) + 4; dx < vx - 4; dx += 3) gui_rect(dx, y + 6, 1, 1, C_PANEL_HI);
    gui_small(vx, y, value, col);
}

/* Seven-segment LCD digit, 20 x 36 px: unlit segments stay faintly visible,
 * lit ones bloom; digit < 0 shows only the unlit segments */
void gui_lcd_digit(int x, int y, int digit) {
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
void gui_sparkle(int x, int y, int arm, uint32_t col, uint32_t core) {
    gui_rect(x - 1, y - 1 - arm, 2, arm * 2 + 2, col);
    gui_rect(x - 1 - arm, y - 1, arm * 2 + 2, 2, col);
    gui_rect(x - 1, y - 1, 2, 2, core);
}

