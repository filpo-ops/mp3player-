/* The software renderer: the framebuffer, the palette, the layout every control is drawn and hit-tested by, the fonts, icons and widgets */
#include "gui.h"
#include "cjk.h"

/* ============================================================================
 * PURE C SOFTWARE-RENDERED 32-BIT RGBA GRAPHICAL INTERFACE
 * ============================================================================ */

uint32_t g_fb[GUI_W * GUI_H];
/* Set for every pixel ever drawn; becomes the window's shape */
uint8_t g_cover[GUI_W * GUI_H];

const GuiTheme GUI_THEMES[THEME_COUNT] = {
    {   /* Space Blue (original) */
        "SPACE BLUE", "space",
        0x05070F, 0x020308, 0x060918, 0x14245C, 0x0B1638, 0x040818,
        0x0A1230, 0x172A64, 0x2B4A8A, 0x060C24, 0x121E44,
        0xA9C6F0, 0x4A63A8, 0xF2F8FF, 0xDDF3FF, 0x8FB3E8, 0x5470B0,
        0x68D1FA, 0x2B6BE8, 0x1A3F9A,
        0xF3E600, 0xFFF7A0, 0x9C8F00,
        0xFF6FA8, 0xD02A64, 0x7A0F38, 0xC6F45B,
        0x383913, 0x10183A,
        0xFFF35A, 0xE8407A, 0x173A6E, 0x214C8C
    },
    {   /* Amber CRT */
        "AMBER CRT", "amber",
        0x0C0702, 0x050301, 0x120A03, 0x331B06, 0x221204, 0x0D0702,
        0x1D1004, 0x38200A, 0x704214, 0x140A02, 0x2A1806,
        0xF0C070, 0x8C5820, 0xFFF3D4, 0xFFE2A8, 0xD69C48, 0x8C6024,
        0xFFB020, 0xC86A08, 0x6E3804,
        0xFFE066, 0xFFF5B8, 0x996B14,
        0xFF5E2B, 0xC43312, 0x6E1A08, 0xE0C848,
        0x4A3308, 0x241506,
        0xFFEC88, 0xE0441E, 0x4A280A, 0x66380E
    },
    {   /* Phosphor Green */
        "PHOSPHOR GREEN", "phosphor",
        0x030B04, 0x010502, 0x041006, 0x0C2E14, 0x07200D, 0x030C05,
        0x071A0B, 0x113619, 0x246E34, 0x041207, 0x0D2813,
        0x98F0AA, 0x388848, 0xE8FFE8, 0xC4FFD0, 0x70CC82, 0x3E7D4A,
        0x33FF66, 0x18A83C, 0x0D5E22,
        0xB8FF66, 0xE2FFB0, 0x589424,
        0x40FFC8, 0x249E5A, 0x10542E, 0x80FF44,
        0x1A4212, 0x0A200E,
        0xCEFF88, 0x30B86A, 0x124420, 0x1B5E2D
    },
    {   /* Synthwave */
        "SYNTHWAVE", "synthwave",
        0x090414, 0x04020A, 0x100622, 0x2D0E54, 0x1B0A36, 0x0A0418,
        0x16092C, 0x2D1357, 0x622B9E, 0x0E051E, 0x231042,
        0xE0B0FF, 0x7A42B8, 0xFFF4FF, 0xF0D8FF, 0xB88CE8, 0x7850A8,
        0x00F5FF, 0x7B2CBF, 0x451578,
        0xFFE600, 0xFFF58A, 0x998600,
        0xFF2E97, 0xD91A78, 0x7A0C42, 0x50FA7B,
        0x42380B, 0x1E0D38,
        0xFFF04D, 0xF53896, 0x341566, 0x481E8A
    },
    {   /* Monochrome */
        "MONOCHROME", "mono",
        0x08080A, 0x030304, 0x0E0E12, 0x26282E, 0x181A1E, 0x090A0C,
        0x14161A, 0x2A2D34, 0x545964, 0x0D0E11, 0x202228,
        0xD8DCE4, 0x6C707C, 0xFFFFFF, 0xE4E8EE, 0xA8AEBA, 0x6C727E,
        0xD0D6E0, 0x808694, 0x464A54,
        0xFFFFFF, 0xFFFFFF, 0x8A8E96,
        0xC0C4CE, 0x8A8E98, 0x4A4E56, 0xDCE0E8,
        0x36383E, 0x1A1C20,
        0xE8ECF2, 0xA4A8B2, 0x32353E, 0x444854
    }
};

int g_theme_idx = THEME_SPACE;
GuiTheme g_theme = {
    "SPACE BLUE", "space",
    0x05070F, 0x020308, 0x060918, 0x14245C, 0x0B1638, 0x040818,
    0x0A1230, 0x172A64, 0x2B4A8A, 0x060C24, 0x121E44,
    0xA9C6F0, 0x4A63A8, 0xF2F8FF, 0xDDF3FF, 0x8FB3E8, 0x5470B0,
    0x68D1FA, 0x2B6BE8, 0x1A3F9A,
    0xF3E600, 0xFFF7A0, 0x9C8F00,
    0xFF6FA8, 0xD02A64, 0x7A0F38, 0xC6F45B,
    0x383913, 0x10183A,
    0xFFF35A, 0xE8407A, 0x173A6E, 0x214C8C
};

static void gui_refresh_buttons(void) {
    BTN_DARK   = (ButtonStyle){ C_PANEL, C_PANEL_HOV, C_PANEL_HI, C_PANEL_LO, C_MUTED };
    BTN_YELLOW = (ButtonStyle){ C_YELLOW, g_theme.c_btn_yellow_hov, C_YELLOW_HI, C_YELLOW_LO, C_YELLOW_LO };
    BTN_RED    = (ButtonStyle){ C_RED, g_theme.c_btn_red_hov, C_PINK, C_RED_LO, C_RED_LO };
    BTN_LIT    = (ButtonStyle){ g_theme.c_btn_lit_face, g_theme.c_btn_lit_hov, C_CYAN, C_PANEL_LO, C_DIM };
}

void gui_set_theme(int idx) {
    if (idx < 0 || idx >= THEME_COUNT) idx = THEME_SPACE;
    g_theme_idx = idx;
    g_theme = GUI_THEMES[idx];
    gui_refresh_buttons();
}

int gui_theme_by_key(const char *key) {
    if (!key || !key[0]) return THEME_SPACE;
    for (int i = 0; i < THEME_COUNT; i++)
        if (!strcasecmp(GUI_THEMES[i].key, key)) return i;
    return THEME_SPACE;
}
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
/* the user's own: SAVE, then the slot it goes to */
const GuiRect R_EQ_SAVE    = PANEL_RECT(196, 136, 48, 16);
const GuiRect R_EQ_USER[3] = {
    PANEL_RECT(248, 136, 32, 16),
    PANEL_RECT(284, 136, 32, 16),
    PANEL_RECT(320, 136, 32, 16)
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
const Icon ICON_HEART = { 7, 6, { ".##.##.", "#######", "#######", ".#####.", "..###..", "...#..." } };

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

/* Decode one UTF-8 code point from *p (strict RFC 3629); returns 0xFFFD on bad bytes */
uint32_t gui_utf8_next(const char **p) {
    const uint8_t *s = (const uint8_t *)*p;
    uint8_t c = s[0];
    if (!c) return 0;
    if (c < 0x80) { *p = (const char *)(s + 1); return c; }
    int extra = (c >= 0xC2 && c < 0xE0) ? 1 : (c >= 0xE0 && c < 0xF0) ? 2 : (c >= 0xF0 && c < 0xF5) ? 3 : -1;
    if (extra < 0) { *p = (const char *)(s + 1); return 0xFFFDu; }
    for (int k = 1; k <= extra; k++) {
        if ((s[k] & 0xC0) != 0x80) { *p = (const char *)(s + 1); return 0xFFFDu; }
    }
    if (extra >= 2) {
        uint8_t d = s[1];
        if ((c == 0xE0 && d < 0xA0) || (c == 0xED && d >= 0xA0) ||
            (c == 0xF0 && d < 0x90) || (c == 0xF4 && d >= 0x90)) {
            *p = (const char *)(s + 1);
            return 0xFFFDu;
        }
    }
    uint32_t cp = (uint32_t)(c & (0x3Fu >> extra));
    for (int k = 1; k <= extra; k++) cp = (cp << 6) | (s[k] & 0x3Fu);
    *p = (const char *)(s + extra + 1);
    return cp;
}

/* Korean and Japanese written apart, as file names from a Mac are: the letters of a
 * Hangul syllable, or a kana and its voicing mark. The one character a and b make, or 0. */
static uint32_t cjk_compose(uint32_t a, uint32_t b) {
    if (a >= 0x1100 && a <= 0x1112 && b >= 0x1161 && b <= 0x1175)
        return 0xAC00 + ((a - 0x1100) * 21 + (b - 0x1161)) * 28;
    if (a >= 0xAC00 && a <= 0xD7A3 && (a - 0xAC00) % 28 == 0 && b >= 0x11A8 && b <= 0x11C2) return a + (b - 0x11A7);
    if (b != 0x3099 && b != 0x309A) return 0;
    uint32_t kata = (a >= 0x30A1 && a <= 0x30FD) ? 0x60 : 0, h = a - kata;   /* as hiragana */
    if (h >= 0x306F && h <= 0x307B && (h - 0x306F) % 3 == 0) return a + (b - 0x3098);   /* ha to ho: ba, pa */
    if (b == 0x309A) return 0;
    if ((h >= 0x304B && h <= 0x3061 && (h & 1)) || h == 0x3064 || h == 0x3066 || h == 0x3068) return a + 1;
    if (h == 0x3046) return 0x3094 + kata;
    if (h == 0x309D) return a + 1;
    return 0;
}

/* Read one base code point plus an optional trailing combining diacritical mark (NFD) */
static uint32_t gui_utf8_cluster(const char **p, uint32_t *comb) {
    *comb = 0;
    uint32_t cp = gui_utf8_next(p);
    if (!cp) return 0;
    while (**p) {
        const char *peek = *p;
        uint32_t next = gui_utf8_next(&peek);
        uint32_t made = (next >= 0x1161) ? cjk_compose(cp, next) : 0;
        if (made) {
            cp = made;
            *p = peek;
        } else if (next >= 0x0300 && next <= 0x036F) {
            if (!*comb) *comb = next;
            *p = peek;
        } else {
            break;
        }
    }
    return cp;
}

uint32_t gui_utf8_char(const char **p) {
    uint32_t comb;
    return gui_utf8_cluster(p, &comb);
}

enum {
    ACC_NONE = 0, ACC_GRAVE, ACC_ACUTE, ACC_CIRC, ACC_TILDE, ACC_DIAER,
    ACC_RING, ACC_MACRON, ACC_BREVE, ACC_DOT, ACC_CARON, ACC_DACUTE,
    ACC_CEDILLA, ACC_OGONEK, ACC_STROKE
};

static int combining_to_acc(uint32_t comb) {
    switch (comb) {
        case 0x0300: return ACC_GRAVE;
        case 0x0301: return ACC_ACUTE;
        case 0x0302: return ACC_CIRC;
        case 0x0303: return ACC_TILDE;
        case 0x0304: return ACC_MACRON;
        case 0x0306: return ACC_BREVE;
        case 0x0307: return ACC_DOT;
        case 0x0308: return ACC_DIAER;
        case 0x030A: return ACC_RING;
        case 0x030B: return ACC_DACUTE;
        case 0x030C: return ACC_CARON;
        case 0x0327: return ACC_CEDILLA;
        case 0x0328: return ACC_OGONEK;
        default:     return ACC_NONE;
    }
}

/* Decompose Latin-1 Supplement (0xC0..0xFF) and Latin Extended-A (0x100..0x17F)
 * into ASCII base letter + accent kind. Returns 1 if decomposed, 0 if special. */
static int latin_decompose(uint32_t cp, char *base, int *acc) {
    *base = 0; *acc = ACC_NONE;
    if (cp >= 0xC0 && cp <= 0xFF) {
        static const struct { char b; uint8_t a; } L1[64] = {
            {'A',ACC_GRAVE},{'A',ACC_ACUTE},{'A',ACC_CIRC},{'A',ACC_TILDE},{'A',ACC_DIAER},{'A',ACC_RING},{0,0},{'C',ACC_CEDILLA},
            {'E',ACC_GRAVE},{'E',ACC_ACUTE},{'E',ACC_CIRC},{'E',ACC_DIAER},{'I',ACC_GRAVE},{'I',ACC_ACUTE},{'I',ACC_CIRC},{'I',ACC_DIAER},
            {0,0},{'N',ACC_TILDE},{'O',ACC_GRAVE},{'O',ACC_ACUTE},{'O',ACC_CIRC},{'O',ACC_TILDE},{'O',ACC_DIAER},{0,0},
            {0,0},{'U',ACC_GRAVE},{'U',ACC_ACUTE},{'U',ACC_CIRC},{'U',ACC_DIAER},{'Y',ACC_ACUTE},{0,0},{0,0},
            {'a',ACC_GRAVE},{'a',ACC_ACUTE},{'a',ACC_CIRC},{'a',ACC_TILDE},{'a',ACC_DIAER},{'a',ACC_RING},{0,0},{'c',ACC_CEDILLA},
            {'e',ACC_GRAVE},{'e',ACC_ACUTE},{'e',ACC_CIRC},{'e',ACC_DIAER},{'i',ACC_GRAVE},{'i',ACC_ACUTE},{'i',ACC_CIRC},{'i',ACC_DIAER},
            {0,0},{'n',ACC_TILDE},{'o',ACC_GRAVE},{'o',ACC_ACUTE},{'o',ACC_CIRC},{'o',ACC_TILDE},{'o',ACC_DIAER},{0,0},
            {0,0},{'u',ACC_GRAVE},{'u',ACC_ACUTE},{'u',ACC_CIRC},{'u',ACC_DIAER},{'y',ACC_ACUTE},{0,0},{'y',ACC_DIAER}
        };
        if (L1[cp - 0xC0].b) { *base = L1[cp - 0xC0].b; *acc = L1[cp - 0xC0].a; return 1; }
        return 0;
    }
    if (cp >= 0x100 && cp <= 0x17F) {
        static const struct { uint16_t cp; char b; uint8_t a; } LA[] = {
            {0x100,'A',ACC_MACRON},{0x101,'a',ACC_MACRON},{0x102,'A',ACC_BREVE},{0x103,'a',ACC_BREVE},
            {0x104,'A',ACC_OGONEK},{0x105,'a',ACC_OGONEK},{0x106,'C',ACC_ACUTE},{0x107,'c',ACC_ACUTE},
            {0x108,'C',ACC_CIRC},{0x109,'c',ACC_CIRC},{0x10A,'C',ACC_DOT},{0x10B,'c',ACC_DOT},
            {0x10C,'C',ACC_CARON},{0x10D,'c',ACC_CARON},{0x10E,'D',ACC_CARON},{0x10F,'d',ACC_CARON},
            {0x112,'E',ACC_MACRON},{0x113,'e',ACC_MACRON},{0x114,'E',ACC_BREVE},{0x115,'e',ACC_BREVE},
            {0x116,'E',ACC_DOT},{0x117,'e',ACC_DOT},{0x118,'E',ACC_OGONEK},{0x119,'e',ACC_OGONEK},
            {0x11A,'E',ACC_CARON},{0x11B,'e',ACC_CARON},{0x11C,'G',ACC_CIRC},{0x11D,'g',ACC_CIRC},
            {0x11E,'G',ACC_BREVE},{0x11F,'g',ACC_BREVE},{0x120,'G',ACC_DOT},{0x121,'g',ACC_DOT},
            {0x122,'G',ACC_CEDILLA},{0x123,'g',ACC_CEDILLA},{0x124,'H',ACC_CIRC},{0x125,'h',ACC_CIRC},
            {0x128,'I',ACC_TILDE},{0x129,'i',ACC_TILDE},{0x12A,'I',ACC_MACRON},{0x12B,'i',ACC_MACRON},
            {0x12C,'I',ACC_BREVE},{0x12D,'i',ACC_BREVE},{0x12E,'I',ACC_OGONEK},{0x12F,'i',ACC_OGONEK},
            {0x130,'I',ACC_DOT},{0x134,'J',ACC_CIRC},{0x135,'j',ACC_CIRC},{0x136,'K',ACC_CEDILLA},
            {0x137,'k',ACC_CEDILLA},{0x139,'L',ACC_ACUTE},{0x13A,'l',ACC_ACUTE},{0x13B,'L',ACC_CEDILLA},
            {0x13C,'l',ACC_CEDILLA},{0x13D,'L',ACC_CARON},{0x13E,'l',ACC_CARON},{0x143,'N',ACC_ACUTE},
            {0x144,'n',ACC_ACUTE},{0x145,'N',ACC_CEDILLA},{0x146,'n',ACC_CEDILLA},{0x147,'N',ACC_CARON},
            {0x148,'n',ACC_CARON},{0x14C,'O',ACC_MACRON},{0x14D,'o',ACC_MACRON},{0x14E,'O',ACC_BREVE},
            {0x14F,'o',ACC_BREVE},{0x150,'O',ACC_DACUTE},{0x151,'o',ACC_DACUTE},{0x154,'R',ACC_ACUTE},
            {0x155,'r',ACC_ACUTE},{0x156,'R',ACC_CEDILLA},{0x157,'r',ACC_CEDILLA},{0x158,'R',ACC_CARON},
            {0x159,'r',ACC_CARON},{0x15A,'S',ACC_ACUTE},{0x15B,'s',ACC_ACUTE},{0x15C,'S',ACC_CIRC},
            {0x15D,'s',ACC_CIRC},{0x15E,'S',ACC_CEDILLA},{0x15F,'s',ACC_CEDILLA},{0x160,'S',ACC_CARON},
            {0x161,'s',ACC_CARON},{0x162,'T',ACC_CEDILLA},{0x163,'t',ACC_CEDILLA},{0x164,'T',ACC_CARON},
            {0x165,'t',ACC_CARON},{0x168,'U',ACC_TILDE},{0x169,'u',ACC_TILDE},{0x16A,'U',ACC_MACRON},
            {0x16B,'u',ACC_MACRON},{0x16C,'U',ACC_BREVE},{0x16D,'u',ACC_BREVE},{0x16E,'U',ACC_RING},
            {0x16F,'u',ACC_RING},{0x170,'U',ACC_DACUTE},{0x171,'u',ACC_DACUTE},{0x172,'U',ACC_OGONEK},
            {0x173,'u',ACC_OGONEK},{0x174,'W',ACC_CIRC},{0x175,'w',ACC_CIRC},{0x176,'Y',ACC_CIRC},
            {0x177,'y',ACC_CIRC},{0x178,'Y',ACC_DIAER},{0x179,'Z',ACC_ACUTE},{0x17A,'z',ACC_ACUTE},
            {0x17B,'Z',ACC_DOT},{0x17C,'z',ACC_DOT},{0x17D,'Z',ACC_CARON},{0x17E,'z',ACC_CARON}
        };
        for (size_t i = 0; i < sizeof(LA) / sizeof(LA[0]); i++) {
            if (LA[i].cp == cp) { *base = LA[i].b; *acc = LA[i].a; return 1; }
        }
    }
    return 0;
}

/* Pack 8 row bytes into a uint64_t glyph (row 0 in high byte) */
#define G8(r0,r1,r2,r3,r4,r5,r6,r7) \
    (((uint64_t)(r0)<<56)|((uint64_t)(r1)<<48)|((uint64_t)(r2)<<40)|((uint64_t)(r3)<<32)| \
     ((uint64_t)(r4)<<24)|((uint64_t)(r5)<<16)|((uint64_t)(r6)<<8)|(uint64_t)(r7))

/* Compact 6-row uppercase body for 8x8 accented letters (rows 2..7) */
static uint64_t body8_upper(char ch) {
    switch (ch) {
        case 'A': return G8(0,0, 0x38,0x6C,0xC6,0xFE,0xC6,0xC6);
        case 'C': return G8(0,0, 0x3C,0x66,0xC0,0xC0,0x66,0x3C);
        case 'D': return G8(0,0, 0xF8,0x6C,0x66,0x66,0x6C,0xF8);
        case 'E': return G8(0,0, 0xFE,0x60,0x7C,0x60,0x60,0xFE);
        case 'G': return G8(0,0, 0x3C,0x66,0xC0,0xCE,0x66,0x3E);
        case 'H': return G8(0,0, 0xC6,0xC6,0xFE,0xC6,0xC6,0xC6);
        case 'I': return G8(0,0, 0x3C,0x18,0x18,0x18,0x18,0x3C);
        case 'J': return G8(0,0, 0x1E,0x0C,0x0C,0xCC,0xCC,0x78);
        case 'K': return G8(0,0, 0xE6,0x6C,0x78,0x6C,0x66,0xE6);
        case 'L': return G8(0,0, 0xF0,0x60,0x60,0x60,0x62,0xFE);
        case 'N': return G8(0,0, 0xC6,0xE6,0xF6,0xDE,0xCE,0xC6);
        case 'O': return G8(0,0, 0x7C,0xC6,0xC6,0xC6,0xC6,0x7C);
        case 'R': return G8(0,0, 0xFC,0x66,0x7C,0x6C,0x66,0xE6);
        case 'S': return G8(0,0, 0x7C,0xC0,0x78,0x0C,0xC6,0x7C);
        case 'T': return G8(0,0, 0x7E,0x18,0x18,0x18,0x18,0x3C);
        case 'U': return G8(0,0, 0xC6,0xC6,0xC6,0xC6,0xC6,0x7C);
        case 'W': return G8(0,0, 0xC6,0xC6,0xD6,0xFE,0x6C,0x44);
        case 'Y': return G8(0,0, 0x66,0x66,0x3C,0x18,0x18,0x3C);
        case 'Z': return G8(0,0, 0xFE,0x0C,0x18,0x30,0x60,0xFE);
        default:  return (ch >= 32 && ch <= 95) ? FONT_8X8[ch - 32] : FONT_8X8['?' - 32];
    }
}

static uint64_t compose8(char base, int acc) {
    if (base >= 'a' && base <= 'z') base = (char)(base - 32);
    if (acc == ACC_NONE) return (base >= 32 && base <= 95) ? FONT_8X8[base - 32] : FONT_8X8['?' - 32];
    if (acc == ACC_CEDILLA || acc == ACC_OGONEK) {
        uint64_t b = body8_upper(base) << 16; /* move to rows 0..5 */
        uint64_t tail = (acc == ACC_CEDILLA) ? G8(0,0,0,0,0,0,0x18,0x30) : G8(0,0,0,0,0,0,0x0C,0x1E);
        return b | tail;
    }
    uint64_t b = body8_upper(base);
    uint64_t top = 0;
    switch (acc) {
        case ACC_GRAVE:  top = G8(0x30,0x18,0,0,0,0,0,0); break;
        case ACC_ACUTE:  top = G8(0x0C,0x18,0,0,0,0,0,0); break;
        case ACC_CIRC:   top = G8(0x18,0x3C,0,0,0,0,0,0); break;
        case ACC_TILDE:  top = G8(0x36,0x6C,0,0,0,0,0,0); break;
        case ACC_DIAER:  top = G8(0x66,0x00,0,0,0,0,0,0); break;
        case ACC_RING:   top = G8(0x18,0x24,0,0,0,0,0,0); break;
        case ACC_MACRON: top = G8(0x7E,0x00,0,0,0,0,0,0); break;
        case ACC_BREVE:  top = G8(0x66,0x3C,0,0,0,0,0,0); break;
        case ACC_DOT:    top = G8(0x18,0x00,0,0,0,0,0,0); break;
        case ACC_CARON:  top = G8(0x3C,0x18,0,0,0,0,0,0); break;
        case ACC_DACUTE: top = G8(0x36,0x6C,0,0,0,0,0,0); break;
        default: break;
    }
    return b | top;
}

/* Greek uppercase 8x8 (U+0391..U+03A9, skipping 0x03A2) */
static const uint64_t GREEK_8X8[25] = {
    G8(0x38,0x6C,0xC6,0xC6,0xFE,0xC6,0xC6,0), /* Α */
    G8(0xFC,0x66,0x66,0x7C,0x66,0x66,0xFC,0), /* Β */
    G8(0xFE,0x62,0x60,0x60,0x60,0x60,0xF0,0), /* Γ */
    G8(0x18,0x3C,0x66,0x66,0xC6,0xC6,0xFE,0), /* Δ */
    G8(0xFE,0x62,0x68,0x78,0x68,0x62,0xFE,0), /* Ε */
    G8(0xFE,0x86,0x0C,0x18,0x30,0x62,0xFE,0), /* Ζ */
    G8(0xC6,0xC6,0xC6,0xFE,0xC6,0xC6,0xC6,0), /* Η */
    G8(0x7C,0xC6,0xC6,0xFE,0xC6,0xC6,0x7C,0), /* Θ */
    G8(0x3C,0x18,0x18,0x18,0x18,0x18,0x3C,0), /* Ι */
    G8(0xE6,0x66,0x6C,0x78,0x6C,0x66,0xE6,0), /* Κ */
    G8(0x18,0x3C,0x66,0x66,0xC6,0xC6,0xC6,0), /* Λ */
    G8(0xC6,0xEE,0xFE,0xFE,0xD6,0xC6,0xC6,0), /* Μ */
    G8(0xC6,0xE6,0xF6,0xDE,0xCE,0xC6,0xC6,0), /* Ν */
    G8(0xFE,0x00,0x00,0x7C,0x00,0x00,0xFE,0), /* Ξ */
    G8(0x7C,0xC6,0xC6,0xC6,0xC6,0xC6,0x7C,0), /* Ο */
    G8(0xFE,0x66,0x66,0x66,0x66,0x66,0x66,0), /* Π */
    G8(0xFC,0x66,0x66,0x7C,0x60,0x60,0xF0,0), /* Ρ */
    0,                                         /* unused 0x03A2 */
    G8(0xFE,0xC6,0x60,0x30,0x60,0xC6,0xFE,0), /* Σ */
    G8(0x7E,0x5A,0x18,0x18,0x18,0x18,0x3C,0), /* Τ */
    G8(0x66,0x66,0x66,0x3C,0x18,0x18,0x3C,0), /* Υ */
    G8(0x18,0x7E,0xDB,0xDB,0xDB,0x7E,0x18,0), /* Φ */
    G8(0xC6,0xC6,0x6C,0x38,0x6C,0xC6,0xC6,0), /* Χ */
    G8(0xDB,0xDB,0xDB,0x7E,0x18,0x18,0x3C,0), /* Ψ */
    G8(0x7C,0xC6,0xC6,0xC6,0x6C,0x28,0xEE,0), /* Ω */
};

/* Cyrillic uppercase 8x8 (U+0410..U+042F: А..Я) */
static const uint64_t CYR_8X8[32] = {
    G8(0x38,0x6C,0xC6,0xC6,0xFE,0xC6,0xC6,0), /* А */
    G8(0xFE,0x62,0x60,0x7C,0x66,0x66,0xFC,0), /* Б */
    G8(0xFC,0x66,0x66,0x7C,0x66,0x66,0xFC,0), /* В */
    G8(0xFE,0x62,0x60,0x60,0x60,0x60,0xF0,0), /* Г */
    G8(0x3E,0x66,0x66,0x66,0x66,0xFF,0xC3,0), /* Д */
    G8(0xFE,0x62,0x68,0x78,0x68,0x62,0xFE,0), /* Е */
    G8(0xDB,0xDB,0x7E,0x3C,0x7E,0xDB,0xDB,0), /* Ж */
    G8(0x7C,0xC6,0x06,0x3C,0x06,0xC6,0x7C,0), /* З */
    G8(0xC6,0xCE,0xDE,0xF6,0xE6,0xC6,0xC6,0), /* И */
    G8(0x3C,0x00,0xC6,0xCE,0xDE,0xF6,0xC6,0), /* Й */
    G8(0xE6,0x66,0x6C,0x78,0x6C,0x66,0xE6,0), /* К */
    G8(0x3E,0x66,0x66,0x66,0x66,0x66,0xC6,0), /* Л */
    G8(0xC6,0xEE,0xFE,0xFE,0xD6,0xC6,0xC6,0), /* М */
    G8(0xC6,0xC6,0xC6,0xFE,0xC6,0xC6,0xC6,0), /* Н */
    G8(0x7C,0xC6,0xC6,0xC6,0xC6,0xC6,0x7C,0), /* О */
    G8(0xFE,0x66,0x66,0x66,0x66,0x66,0x66,0), /* П */
    G8(0xFC,0x66,0x66,0x7C,0x60,0x60,0xF0,0), /* Р */
    G8(0x3C,0x66,0xC0,0xC0,0xC0,0x66,0x3C,0), /* С */
    G8(0x7E,0x5A,0x18,0x18,0x18,0x18,0x3C,0), /* Т */
    G8(0xC6,0xC6,0x66,0x3C,0x0C,0x18,0xF0,0), /* У */
    G8(0x18,0x7E,0xDB,0xDB,0xDB,0x7E,0x18,0), /* Ф */
    G8(0xC6,0xC6,0x6C,0x38,0x6C,0xC6,0xC6,0), /* Х */
    G8(0xCC,0xCC,0xCC,0xCC,0xCC,0xFE,0x03,0), /* Ц */
    G8(0xC6,0xC6,0xC6,0x7E,0x06,0x06,0x06,0), /* Ч */
    G8(0xD6,0xD6,0xD6,0xD6,0xD6,0xD6,0xFE,0), /* Ш */
    G8(0xD6,0xD6,0xD6,0xD6,0xD6,0xFF,0x03,0), /* Щ */
    G8(0xE0,0x60,0x60,0x7C,0x66,0x66,0x7C,0), /* Ъ */
    G8(0xC6,0xC6,0xC6,0xF6,0xCE,0xCE,0xF6,0), /* Ы */
    G8(0x60,0x60,0x60,0x7C,0x66,0x66,0x7C,0), /* Ь */
    G8(0x7C,0xC6,0x06,0x3E,0x06,0xC6,0x7C,0), /* Э */
    G8(0xCE,0xD6,0xD6,0xF6,0xD6,0xD6,0xCE,0), /* Ю */
    G8(0x7E,0xC6,0xC6,0x7E,0x36,0x66,0xC6,0), /* Я */
};

/* Normalize typographic punctuation to ASCII look-alikes */
static uint32_t normalize_punct(uint32_t cp) {
    if (cp == 0xA0 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x202F || cp == 0x3000) return ' ';
    if ((cp >= 0x2018 && cp <= 0x201B) || cp == 0xB4 || cp == 0x2032) return '\'';
    if ((cp >= 0x201C && cp <= 0x201F) || cp == 0x2033) return '"';
    if ((cp >= 0x2010 && cp <= 0x2015) || cp == 0x2212) return '-';
    return cp;
}

uint64_t gui_font8_glyph(uint32_t cp, uint32_t comb) {
    cp = normalize_punct(cp);
    if (cp == 0xFFFDu) return FONT_8X8['?' - 32];
    if (cp < 128) {
        int acc = combining_to_acc(comb);
        if (acc != ACC_NONE && ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')))
            return compose8((char)cp, acc);
        char c = (char)cp;
        if (c >= 'a' && c <= 'z') c -= 32;
        if (c == '|') return 0x1818181818181818ULL;
        if (c == '~') return G8(0,0,0x76,0xDC,0,0,0,0);
        if (c == '{') return G8(0x0E,0x18,0x18,0x70,0x18,0x18,0x0E,0);
        if (c == '}') return G8(0x70,0x18,0x18,0x0E,0x18,0x18,0x70,0);
        if (c == '`') return G8(0x30,0x18,0x0C,0,0,0,0,0);
        return FONT_8X8[(c < 32 || c > 95) ? '?' - 32 : c - 32];
    }
    char base;
    int acc;
    if (latin_decompose(cp, &base, &acc)) return compose8(base, acc);
    /* Special Latin letters & symbols */
    switch (cp) {
        case 0xA1: return G8(0x18,0x00,0x18,0x18,0x3C,0x3C,0x18,0); /* ¡ */
        case 0xA2: return G8(0x18,0x3C,0x7E,0xD8,0x7E,0x3C,0x18,0); /* ¢ */
        case 0xA3: return G8(0x3C,0x66,0x60,0xF8,0x60,0x62,0xFE,0); /* £ */
        case 0xA5: return G8(0x66,0x66,0x3C,0x7E,0x18,0x7E,0x18,0); /* ¥ */
        case 0xA7: return G8(0x3C,0x60,0x3C,0x66,0x3C,0x06,0x3C,0); /* § */
        case 0xA9: return G8(0x7C,0x82,0xBA,0xA2,0xBA,0x82,0x7C,0); /* © */
        case 0xAB: return G8(0x00,0x1B,0x36,0x6C,0x36,0x1B,0x00,0); /* « */
        case 0xAC: return G8(0x00,0x00,0x7E,0x06,0x06,0x00,0x00,0); /* ¬ */
        case 0xAE: return G8(0x7C,0x82,0xBA,0xB2,0xAA,0x82,0x7C,0); /* ® */
        case 0xB0: return G8(0x38,0x6C,0x6C,0x38,0x00,0x00,0x00,0); /* ° */
        case 0xB1: return G8(0x18,0x18,0x7E,0x18,0x18,0x00,0x7E,0); /* ± */
        case 0xB7: case 0x2022: return G8(0,0,0x3C,0x3C,0x3C,0,0,0); /* · • */
        case 0xBB: return G8(0x00,0xD8,0x6C,0x36,0x6C,0xD8,0x00,0); /* » */
        case 0xBF: return G8(0x18,0x00,0x18,0x18,0x30,0x66,0x3C,0); /* ¿ */
        case 0xC6: case 0xE6: return G8(0x7F,0xCC,0xCC,0xFE,0xCC,0xCC,0xCF,0); /* Æ æ */
        case 0xD0: case 0xF0: case 0x110: case 0x111: return G8(0xF8,0x6C,0x66,0xFE,0x66,0x6C,0xF8,0); /* Ð Đ */
        case 0xD7: return G8(0,0x66,0x3C,0x18,0x3C,0x66,0,0);       /* × */
        case 0xD8: case 0xF8: return G8(0x7E,0xCE,0xDE,0xF6,0xE6,0xC6,0xFC,0); /* Ø ø */
        case 0xDE: case 0xFE: return G8(0x60,0x7C,0x66,0x66,0x7C,0x60,0x60,0); /* Þ þ */
        case 0xDF: return G8(0x7C,0xC6,0xC6,0xDC,0xC6,0xC6,0xDC,0); /* ß */
        case 0xF7: return G8(0x18,0x00,0x00,0x7E,0x00,0x00,0x18,0); /* ÷ */
        case 0x131: return FONT_8X8['I' - 32];                       /* ı */
        case 0x132: case 0x133: return G8(0xEE,0x44,0x44,0x44,0x44,0x54,0xEC,0); /* Ĳ */
        case 0x141: case 0x142: return G8(0x70,0x60,0x7C,0x60,0x60,0x62,0xFE,0); /* Ł ł */
        case 0x152: case 0x153: return G8(0x7F,0xCC,0xCC,0xCE,0xCC,0xCC,0x7F,0); /* Œ œ */
        case 0x2026: return G8(0,0,0,0,0,0xDB,0xDB,0);              /* … */
        case 0x20AC: return G8(0x3C,0x66,0xFC,0x60,0xFC,0x66,0x3C,0); /* € */
        case 0x266A: return G8(0x1C,0x1E,0x18,0x18,0x78,0xF8,0x70,0); /* ♪ */
        case 0x266B: return G8(0x3F,0x3F,0x21,0x21,0xE7,0xE7,0xC6,0); /* ♫ */
        default: break;
    }
    /* Greek (0x0386..0x03CE) */
    if (cp >= 0x0391 && cp <= 0x03A9 && cp != 0x03A2) return GREEK_8X8[cp - 0x0391];
    if (cp >= 0x03B1 && cp <= 0x03C9) {
        uint32_t up = (cp == 0x03C2) ? 0x03A3 : cp - 0x20;
        if (up != 0x03A2) return GREEK_8X8[up - 0x0391];
    }
    switch (cp) {
        case 0x0386: case 0x03AC: return compose8('A', ACC_ACUTE);
        case 0x0388: case 0x03AD: return compose8('E', ACC_ACUTE);
        case 0x0389: case 0x03AE: return compose8('H', ACC_ACUTE);
        case 0x038A: case 0x03AF: return compose8('I', ACC_ACUTE);
        case 0x038C: case 0x03CC: return compose8('O', ACC_ACUTE);
        case 0x038E: case 0x03CD: return compose8('Y', ACC_ACUTE);
        case 0x038F: case 0x03CE: return GREEK_8X8[0x03A9 - 0x0391];
        case 0x03AA: case 0x03CA: return compose8('I', ACC_DIAER);
        case 0x03AB: case 0x03CB: return compose8('Y', ACC_DIAER);
        default: break;
    }
    /* Cyrillic (0x0400..0x045F) */
    if (cp >= 0x0410 && cp <= 0x042F) return CYR_8X8[cp - 0x0410];
    if (cp >= 0x0430 && cp <= 0x044F) return CYR_8X8[cp - 0x0430];
    switch (cp) {
        case 0x0401: case 0x0451: return compose8('E', ACC_DIAER); /* Ё ё */
        case 0x0404: case 0x0454: return G8(0x3C,0x66,0xC0,0xFC,0xC0,0x66,0x3C,0); /* Є є */
        case 0x0406: case 0x0456: return FONT_8X8['I' - 32];       /* І і */
        case 0x0407: case 0x0457: return compose8('I', ACC_DIAER); /* Ї ї */
        case 0x040E: case 0x045E: return compose8('Y', ACC_BREVE); /* Ў ў */
        case 0x0408: case 0x0458: return FONT_8X8['J' - 32];       /* Ј ј */
        case 0x0405: case 0x0455: return FONT_8X8['S' - 32];       /* Ѕ ѕ */
        case 0x0490: case 0x0491: return CYR_8X8[3];               /* Ґ ґ */
        default: break;
    }
    /* Unsupported script (e.g. CJK): crisp tofu box */
    return G8(0x7E,0x42,0x42,0x42,0x42,0x42,0x7E,0x00);
}

/* Compact 5-row uppercase body for 5x8 accented capitals (rows 2..6) */
static uint64_t body5_upper(char ch) {
    switch (ch) {
        case 'A': return G8(0,0, 0x0E,0x11,0x1F,0x11,0x11,0);
        case 'C': return G8(0,0, 0x0E,0x10,0x10,0x10,0x0E,0);
        case 'D': return G8(0,0, 0x1C,0x12,0x11,0x12,0x1C,0);
        case 'E': return G8(0,0, 0x1F,0x10,0x1E,0x10,0x1F,0);
        case 'G': return G8(0,0, 0x0E,0x10,0x13,0x11,0x0F,0);
        case 'H': return G8(0,0, 0x11,0x11,0x1F,0x11,0x11,0);
        case 'I': return G8(0,0, 0x0E,0x04,0x04,0x04,0x0E,0);
        case 'J': return G8(0,0, 0x07,0x02,0x02,0x12,0x0C,0);
        case 'K': return G8(0,0, 0x11,0x12,0x1C,0x12,0x11,0);
        case 'L': return G8(0,0, 0x10,0x10,0x10,0x10,0x1F,0);
        case 'N': return G8(0,0, 0x11,0x19,0x15,0x13,0x11,0);
        case 'O': return G8(0,0, 0x0E,0x11,0x11,0x11,0x0E,0);
        case 'R': return G8(0,0, 0x1E,0x11,0x1E,0x12,0x11,0);
        case 'S': return G8(0,0, 0x0F,0x10,0x0E,0x01,0x1E,0);
        case 'T': return G8(0,0, 0x1F,0x04,0x04,0x04,0x04,0);
        case 'U': return G8(0,0, 0x11,0x11,0x11,0x11,0x0E,0);
        case 'W': return G8(0,0, 0x11,0x11,0x15,0x15,0x0A,0);
        case 'Y': return G8(0,0, 0x11,0x0A,0x04,0x04,0x04,0);
        case 'Z': return G8(0,0, 0x1F,0x02,0x04,0x08,0x1F,0);
        default:  return (ch >= 32 && ch <= 126) ? FONT_5X8[ch - 32] : FONT_5X8['?' - 32];
    }
}

static uint64_t compose5(char base, int acc) {
    if (acc == ACC_NONE) return (base >= 32 && base <= 126) ? FONT_5X8[base - 32] : FONT_5X8['?' - 32];
    if (acc == ACC_CEDILLA || acc == ACC_OGONEK) {
        uint64_t b = (base >= 'A' && base <= 'Z') ? (body5_upper(base) << 8) : FONT_5X8[base - 32];
        uint64_t tail = (acc == ACC_CEDILLA) ? G8(0,0,0,0,0,0,0x04,0x08) : G8(0,0,0,0,0,0,0x02,0x07);
        return b | tail;
    }
    uint64_t b;
    if (base >= 'A' && base <= 'Z') b = body5_upper(base);
    else if (base == 'i') b = G8(0,0,0x0C,0x04,0x04,0x04,0x0E,0); /* dotless i */
    else if (base == 'j') b = G8(0,0,0x06,0x02,0x02,0x02,0x12,0x0C);
    else if (base == 'd') b = G8(0,0,0x01,0x0D,0x13,0x11,0x0F,0);
    else if (base == 'h') b = G8(0,0,0x10,0x16,0x19,0x11,0x11,0);
    else if (base == 'l') b = G8(0,0,0x0C,0x04,0x04,0x04,0x0E,0);
    else if (base == 't') b = G8(0,0,0x08,0x1C,0x08,0x09,0x06,0);
    else b = (base >= 32 && base <= 126) ? FONT_5X8[base - 32] : FONT_5X8['?' - 32];
    uint64_t top = 0;
    switch (acc) {
        case ACC_GRAVE:  top = G8(0x08,0x04,0,0,0,0,0,0); break;
        case ACC_ACUTE:  top = G8(0x02,0x04,0,0,0,0,0,0); break;
        case ACC_CIRC:   top = G8(0x04,0x0A,0,0,0,0,0,0); break;
        case ACC_TILDE:  top = G8(0x0D,0x12,0,0,0,0,0,0); break;
        case ACC_DIAER:  top = G8(0x0A,0x00,0,0,0,0,0,0); break;
        case ACC_RING:   top = G8(0x04,0x0A,0,0,0,0,0,0); break;
        case ACC_MACRON: top = G8(0x1F,0x00,0,0,0,0,0,0); break;
        case ACC_BREVE:  top = G8(0x0A,0x04,0,0,0,0,0,0); break;
        case ACC_DOT:    top = G8(0x04,0x00,0,0,0,0,0,0); break;
        case ACC_CARON:  top = G8(0x0A,0x04,0,0,0,0,0,0); break;
        case ACC_DACUTE: top = G8(0x05,0x0A,0,0,0,0,0,0); break;
        default: break;
    }
    return b | top;
}

/* Greek 5x8 uppercase (U+0391..U+03A9) */
static const uint64_t GREEK_5X8[25] = {
    G8(0x0E,0x11,0x11,0x11,0x1F,0x11,0x11,0), /* Α */
    G8(0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E,0), /* Β */
    G8(0x1F,0x10,0x10,0x10,0x10,0x10,0x10,0), /* Γ */
    G8(0x04,0x0A,0x0A,0x11,0x11,0x11,0x1F,0), /* Δ */
    G8(0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F,0), /* Ε */
    G8(0x1F,0x01,0x02,0x04,0x08,0x10,0x1F,0), /* Ζ */
    G8(0x11,0x11,0x11,0x1F,0x11,0x11,0x11,0), /* Η */
    G8(0x0E,0x11,0x11,0x1F,0x11,0x11,0x0E,0), /* Θ */
    G8(0x0E,0x04,0x04,0x04,0x04,0x04,0x0E,0), /* Ι */
    G8(0x11,0x12,0x14,0x18,0x14,0x12,0x11,0), /* Κ */
    G8(0x04,0x0A,0x0A,0x11,0x11,0x11,0x11,0), /* Λ */
    G8(0x11,0x1B,0x15,0x15,0x11,0x11,0x11,0), /* Μ */
    G8(0x11,0x11,0x19,0x15,0x13,0x11,0x11,0), /* Ν */
    G8(0x1F,0x00,0x00,0x0E,0x00,0x00,0x1F,0), /* Ξ */
    G8(0x0E,0x11,0x11,0x11,0x11,0x11,0x0E,0), /* Ο */
    G8(0x1F,0x11,0x11,0x11,0x11,0x11,0x11,0), /* Π */
    G8(0x1E,0x11,0x11,0x1E,0x10,0x10,0x10,0), /* Ρ */
    0,
    G8(0x1F,0x08,0x04,0x02,0x04,0x08,0x1F,0), /* Σ */
    G8(0x1F,0x04,0x04,0x04,0x04,0x04,0x04,0), /* Τ */
    G8(0x11,0x11,0x11,0x0A,0x04,0x04,0x04,0), /* Υ */
    G8(0x04,0x0E,0x15,0x15,0x15,0x0E,0x04,0), /* Φ */
    G8(0x11,0x11,0x0A,0x04,0x0A,0x11,0x11,0), /* Χ */
    G8(0x15,0x15,0x15,0x0E,0x04,0x04,0x04,0), /* Ψ */
    G8(0x0E,0x11,0x11,0x11,0x0A,0x0A,0x1B,0), /* Ω */
};

/* Cyrillic 5x8 uppercase (U+0410..U+042F) */
static const uint64_t CYR_5X8[32] = {
    G8(0x0E,0x11,0x11,0x11,0x1F,0x11,0x11,0), /* А */
    G8(0x1F,0x10,0x10,0x1E,0x11,0x11,0x1E,0), /* Б */
    G8(0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E,0), /* В */
    G8(0x1F,0x10,0x10,0x10,0x10,0x10,0x10,0), /* Г */
    G8(0x07,0x09,0x09,0x09,0x09,0x1F,0x11,0), /* Д */
    G8(0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F,0), /* Е */
    G8(0x15,0x15,0x0E,0x04,0x0E,0x15,0x15,0), /* Ж */
    G8(0x0E,0x11,0x01,0x06,0x01,0x11,0x0E,0), /* З */
    G8(0x11,0x11,0x13,0x15,0x19,0x11,0x11,0), /* И */
    G8(0x0A,0x04,0x11,0x13,0x15,0x19,0x11,0), /* Й */
    G8(0x11,0x12,0x14,0x18,0x14,0x12,0x11,0), /* К */
    G8(0x07,0x09,0x09,0x09,0x09,0x09,0x11,0), /* Л */
    G8(0x11,0x1B,0x15,0x15,0x11,0x11,0x11,0), /* М */
    G8(0x11,0x11,0x11,0x1F,0x11,0x11,0x11,0), /* Н */
    G8(0x0E,0x11,0x11,0x11,0x11,0x11,0x0E,0), /* О */
    G8(0x1F,0x11,0x11,0x11,0x11,0x11,0x11,0), /* П */
    G8(0x1E,0x11,0x11,0x1E,0x10,0x10,0x10,0), /* Р */
    G8(0x0E,0x11,0x10,0x10,0x10,0x11,0x0E,0), /* С */
    G8(0x1F,0x04,0x04,0x04,0x04,0x04,0x04,0), /* Т */
    G8(0x11,0x11,0x11,0x0F,0x01,0x02,0x1C,0), /* У */
    G8(0x04,0x0E,0x15,0x15,0x15,0x0E,0x04,0), /* Ф */
    G8(0x11,0x11,0x0A,0x04,0x0A,0x11,0x11,0), /* Х */
    G8(0x12,0x12,0x12,0x12,0x12,0x1F,0x01,0), /* Ц */
    G8(0x11,0x11,0x11,0x0F,0x01,0x01,0x01,0), /* Ч */
    G8(0x15,0x15,0x15,0x15,0x15,0x15,0x1F,0), /* Ш */
    G8(0x15,0x15,0x15,0x15,0x15,0x1F,0x01,0), /* Щ */
    G8(0x18,0x08,0x08,0x0E,0x09,0x09,0x0E,0), /* Ъ */
    G8(0x11,0x11,0x11,0x1D,0x15,0x15,0x1D,0), /* Ы */
    G8(0x10,0x10,0x10,0x1E,0x11,0x11,0x1E,0), /* Ь */
    G8(0x0E,0x11,0x01,0x07,0x01,0x11,0x0E,0), /* Э */
    G8(0x16,0x15,0x15,0x1D,0x15,0x15,0x16,0), /* Ю */
    G8(0x0F,0x11,0x11,0x0F,0x05,0x09,0x11,0), /* Я */
};

uint64_t gui_font5_glyph(uint32_t cp, uint32_t comb) {
    cp = normalize_punct(cp);
    if (cp == 0xFFFDu) return FONT_5X8['?' - 32];
    if (cp < 128) {
        int acc = combining_to_acc(comb);
        if (acc != ACC_NONE && ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')))
            return compose5((char)cp, acc);
        return FONT_5X8[(cp < 32 || cp > 126) ? '?' - 32 : cp - 32];
    }
    char base;
    int acc;
    if (latin_decompose(cp, &base, &acc)) return compose5(base, acc);
    switch (cp) {
        case 0xA1: return G8(0x04,0x00,0x04,0x04,0x04,0x04,0x04,0); /* ¡ */
        case 0xA2: return G8(0x04,0x0E,0x14,0x14,0x0E,0x04,0x00,0); /* ¢ */
        case 0xA3: return G8(0x06,0x09,0x08,0x1E,0x08,0x08,0x1F,0); /* £ */
        case 0xA5: return G8(0x11,0x0A,0x1F,0x04,0x1F,0x04,0x04,0); /* ¥ */
        case 0xA7: return G8(0x0E,0x10,0x0E,0x11,0x0E,0x01,0x0E,0); /* § */
        case 0xA9: return G8(0x0E,0x11,0x17,0x14,0x17,0x11,0x0E,0); /* © */
        case 0xAB: return G8(0x00,0x05,0x0A,0x14,0x0A,0x05,0x00,0); /* « */
        case 0xAC: return G8(0x00,0x00,0x1F,0x01,0x01,0x00,0x00,0); /* ¬ */
        case 0xAE: return G8(0x0E,0x11,0x17,0x16,0x15,0x11,0x0E,0); /* ® */
        case 0xB0: return G8(0x06,0x09,0x06,0x00,0x00,0x00,0x00,0); /* ° */
        case 0xB1: return G8(0x04,0x04,0x1F,0x04,0x04,0x00,0x1F,0); /* ± */
        case 0xB7: case 0x2022: return G8(0,0,0x04,0x0E,0x04,0,0,0); /* · • */
        case 0xBB: return G8(0x00,0x14,0x0A,0x05,0x0A,0x14,0x00,0); /* » */
        case 0xBF: return G8(0x04,0x00,0x04,0x08,0x10,0x11,0x0E,0); /* ¿ */
        case 0xC6: return G8(0x0F,0x14,0x14,0x1F,0x14,0x14,0x17,0); /* Æ */
        case 0xE6: return G8(0x00,0x00,0x0E,0x15,0x1F,0x14,0x0F,0); /* æ */
        case 0xD0: case 0x110: return G8(0x1C,0x12,0x11,0x1F,0x11,0x12,0x1C,0); /* Ð Đ */
        case 0xF0: case 0x111: return G8(0x01,0x07,0x0D,0x13,0x11,0x11,0x0F,0); /* ð đ */
        case 0xD7: return G8(0,0x11,0x0A,0x04,0x0A,0x11,0,0);       /* × */
        case 0xD8: return G8(0x0F,0x13,0x15,0x15,0x19,0x11,0x1E,0); /* Ø */
        case 0xF8: return G8(0,0,0x0F,0x13,0x15,0x19,0x1E,0);       /* ø */
        case 0xDE: return G8(0x10,0x1E,0x11,0x11,0x1E,0x10,0x10,0); /* Þ */
        case 0xFE: return G8(0x10,0x10,0x1E,0x11,0x11,0x1E,0x10,0x10); /* þ */
        case 0xDF: return G8(0x0E,0x11,0x11,0x1E,0x11,0x11,0x1E,0); /* ß */
        case 0xF7: return G8(0x04,0x00,0x00,0x1F,0x00,0x00,0x04,0); /* ÷ */
        case 0x131: return G8(0,0,0x0C,0x04,0x04,0x04,0x0E,0);      /* ı */
        case 0x132: case 0x133: return G8(0x17,0x0A,0x0A,0x0A,0x0A,0x0A,0x1C,0); /* Ĳ */
        case 0x141: return G8(0x10,0x10,0x1C,0x10,0x10,0x10,0x1F,0); /* Ł */
        case 0x142: return G8(0x0C,0x04,0x0E,0x04,0x04,0x04,0x0E,0); /* ł */
        case 0x152: return G8(0x0F,0x14,0x14,0x16,0x14,0x14,0x0F,0); /* Œ */
        case 0x153: return G8(0,0,0x0E,0x15,0x17,0x14,0x0F,0);      /* œ */
        case 0x2026: return G8(0,0,0,0,0,0x15,0x15,0);              /* … */
        case 0x20AC: return G8(0x0E,0x11,0x1E,0x10,0x1E,0x11,0x0E,0); /* € */
        case 0x266A: return G8(0x06,0x07,0x04,0x04,0x1C,0x1C,0x18,0); /* ♪ */
        case 0x266B: return G8(0x0F,0x0F,0x09,0x09,0x1B,0x1B,0x12,0); /* ♫ */
        default: break;
    }
    if (cp >= 0x0391 && cp <= 0x03A9 && cp != 0x03A2) return GREEK_5X8[cp - 0x0391];
    if (cp >= 0x03B1 && cp <= 0x03C9) {
        uint32_t up = (cp == 0x03C2) ? 0x03A3 : cp - 0x20;
        if (up != 0x03A2) return GREEK_5X8[up - 0x0391];
    }
    switch (cp) {
        case 0x0386: case 0x03AC: return compose5(cp == 0x0386 ? 'A' : 'a', ACC_ACUTE);
        case 0x0388: case 0x03AD: return compose5(cp == 0x0388 ? 'E' : 'e', ACC_ACUTE);
        case 0x0389: case 0x03AE: return compose5('H', ACC_ACUTE);
        case 0x038A: case 0x03AF: return compose5(cp == 0x038A ? 'I' : 'i', ACC_ACUTE);
        case 0x038C: case 0x03CC: return compose5(cp == 0x038C ? 'O' : 'o', ACC_ACUTE);
        case 0x038E: case 0x03CD: return compose5(cp == 0x038E ? 'Y' : 'y', ACC_ACUTE);
        case 0x038F: case 0x03CE: return GREEK_5X8[0x03A9 - 0x0391];
        case 0x03AA: case 0x03CA: return compose5(cp == 0x03AA ? 'I' : 'i', ACC_DIAER);
        case 0x03AB: case 0x03CB: return compose5(cp == 0x03AB ? 'Y' : 'y', ACC_DIAER);
        default: break;
    }
    if (cp >= 0x0410 && cp <= 0x042F) return CYR_5X8[cp - 0x0410];
    if (cp >= 0x0430 && cp <= 0x044F) return CYR_5X8[cp - 0x0430];
    switch (cp) {
        case 0x0401: case 0x0451: return compose5(cp == 0x0401 ? 'E' : 'e', ACC_DIAER);
        case 0x0404: case 0x0454: return G8(0x0E,0x11,0x10,0x1E,0x10,0x11,0x0E,0);
        case 0x0406: case 0x0456: return FONT_5X8[(cp == 0x0406 ? 'I' : 'i') - 32];
        case 0x0407: case 0x0457: return compose5(cp == 0x0407 ? 'I' : 'i', ACC_DIAER);
        case 0x040E: case 0x045E: return compose5(cp == 0x040E ? 'Y' : 'y', ACC_BREVE);
        case 0x0408: case 0x0458: return FONT_5X8[(cp == 0x0408 ? 'J' : 'j') - 32];
        case 0x0405: case 0x0455: return FONT_5X8[(cp == 0x0405 ? 'S' : 's') - 32];
        case 0x0490: case 0x0491: return CYR_5X8[3];
        default: break;
    }
    return G8(0x1F,0x11,0x11,0x11,0x11,0x11,0x1F,0x00);
}

#undef G8

/* From one character to the next: Japanese, Chinese and Korean ones are wider than the
 * others, and the same in both fonts */
static int glyph_step(uint32_t cp, int other) {
    int wide = cjk_width(cp);
    return wide ? wide : other;
}

static int gui_steps(const char *str, int other) {
    int w = 0;
    const char *p = str;
    uint32_t comb;
    for (uint32_t cp; (cp = gui_utf8_cluster(&p, &comb)) != 0; ) w += glyph_step(cp, other);
    return w;
}

int gui_text_w(const char *str, int scale) {
    int w = gui_steps(str, 9);
    return w > 0 ? (w - 1) * scale : 0;
}

int gui_small_w(const char *str) {
    int w = gui_steps(str, 6);
    return w > 0 ? w - 1 : 0;
}

size_t gui_fit(const char *str, int w, int scale) {
    const char *p = str, *end = str;
    uint32_t comb;
    int at = 0;
    for (uint32_t cp; (cp = gui_utf8_cluster(&p, &comb)) != 0; end = p) {
        at += glyph_step(cp, scale ? 9 : 6) * (scale ? scale : 1);
        if (at - (scale ? scale : 1) > w) break;
    }
    return (size_t)(end - str);
}

/* One glyph of 8 row bytes packed in a uint64, bit (bits - 1) = left column */
static void gui_glyph(int x, int y, uint64_t glyph, int bits, uint32_t col, int scale) {
    for (int r = 0; r < 8; r++) {
        uint8_t row = (uint8_t)(glyph >> ((7 - r) * 8));
        for (int c = 0; c < bits; c++)
            if (row & (1 << (bits - 1 - c))) gui_rect(x + c * scale, y + r * scale, scale, scale, col);
    }
}

/* A Japanese, Chinese or Korean character on a line of text at y, centered on it: it is
 * taller than the letters by two pixels above and two below. 0 when the font has none. */
static int gui_wide_glyph(int x, int y, uint32_t cp, uint32_t col, int scale) {
    uint16_t rows[CJK_SIZE];
    if (!cjk_glyph(cp, rows)) return 0;
    for (int r = 0; r < CJK_SIZE; r++)
        for (int c = 0; c < CJK_SIZE; c++)
            if (rows[r] >> (CJK_SIZE - 1 - c) & 1) gui_rect(x + c * scale, y + (r - 2) * scale, scale, scale, col);
    return 1;
}

/* With wide 0, room is left for Japanese, Chinese and Korean characters but they are not drawn */
static void text_run(int x, int y, const char *str, uint32_t col, int scale, int wide) {
    const char *p = str;
    uint32_t comb;
    for (uint32_t cp; (cp = gui_utf8_cluster(&p, &comb)) != 0; x += glyph_step(cp, 9) * scale) {
        if (!wide && cjk_width(cp)) continue;
        if (!gui_wide_glyph(x, y, cp, col, scale))
            gui_glyph(x, y, gui_font8_glyph(cp, comb), 8, col, scale);
    }
}

void gui_text(int x, int y, const char *str, uint32_t col, int scale) {
    text_run(x, y, str, col, scale, 1);
}

void gui_small(int x, int y, const char *str, uint32_t col) {
    const char *p = str;
    uint32_t comb;
    for (uint32_t cp; (cp = gui_utf8_cluster(&p, &comb)) != 0; x += glyph_step(cp, 6))
        if (!gui_wide_glyph(x, y, cp, col, 1))
            gui_glyph(x, y, gui_font5_glyph(cp, comb), 5, col, 1);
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

/* Title text with the cyan / pink chromatic split from the wallpaper. The usual split
 * of a pixel would fill the gaps between the strokes of Japanese, Chinese and Korean
 * characters, so they go without it but for the moments it is wider. */
void gui_text_glitch(int x, int y, const char *str, uint32_t col, int scale, int split) {
    text_run(x - split, y, str, C_CYAN, scale, split > 1);
    text_run(x + split, y, str, C_PINK, scale, split > 1);
    gui_text(x, y, str, col, scale);
}
ButtonStyle BTN_DARK   = { 0x0A1230, 0x172A64, 0x2B4A8A, 0x060C24, 0x5470B0 };
ButtonStyle BTN_YELLOW = { 0xF3E600, 0xFFF35A, 0xFFF7A0, 0x9C8F00, 0x9C8F00 };
ButtonStyle BTN_RED    = { 0xD02A64, 0xE8407A, 0xFF6FA8, 0x7A0F38, 0x7A0F38 };
ButtonStyle BTN_LIT    = { 0x173A6E, 0x214C8C, 0x68D1FA, 0x060C24, 0x8FB3E8 };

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

