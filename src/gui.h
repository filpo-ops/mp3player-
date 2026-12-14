/* The software renderer: the framebuffer, the palette, the layout every control is drawn and hit-tested by, the fonts, icons and widgets */
#ifndef GUI_HEADER  /* not GUI_H: that is the window height */
#define GUI_HEADER

#include "common.h"
#include "track.h"

/* The X window is a canvas larger than the player panel: the pixel art pokes out
 * past the panel edges into the margin, and the SHAPE extension cuts away every
 * margin pixel that was not drawn. */
#define PANEL_X 32
#define PANEL_Y 72
#define PANEL_W 720
#define PANEL_H 448
#define GUI_W (PANEL_X + PANEL_W + 32)
#define GUI_H (PANEL_Y + PANEL_H + 40)

/* A palette picture: rows of palette indices, '.' transparent */
typedef struct {
    int w, h;
    const uint32_t *pal;
    const char *const *rows;
} Sprite;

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
#define C_PINK      0xFF6FA8
#define C_RED       0xD02A64
#define C_RED_LO    0x7A0F38
#define C_LIME      0xC6F45B

typedef struct { int x, y, w, h; } GuiRect;

/* Clickable layout in panel coordinates, shared by drawing and hit-testing */
#define PANEL_RECT(x, y, w, h) { PANEL_X + (x), PANEL_Y + (y), (w), (h) }

/* Minimized player: a slim always-on-top bar at the top of the screen, in its
 * own window (window coordinates) */
#define BAR_W 720
#define BAR_H 44

int gui_text_w(const char *str, int scale);
int gui_small_w(const char *str);
uint32_t gui_utf8_next(const char **p);
uint64_t gui_font8_glyph(uint32_t cp, uint32_t comb);
uint64_t gui_font5_glyph(uint32_t cp, uint32_t comb);

#define TEXT_W(s, scale) gui_text_w((s), (scale))
#define SMALL_W(s)       gui_small_w((s))

/* Monochrome icons, '#' = ink, drawn on the 2 px art grid */
typedef struct { int w, h; const char *rows[9]; } Icon;

typedef struct { uint32_t face, hover, light, dark, hint; } ButtonStyle;

/* The window's pixels, and which of them were ever drawn (the window's shape) */
extern uint32_t g_fb[GUI_W * GUI_H];
extern uint8_t g_cover[GUI_W * GUI_H];

/* The clickable layout, defined in gui.c: the main panel ... */
extern const GuiRect R_HELP;
extern const GuiRect R_MIN;
extern const GuiRect R_CLOSE;
extern const GuiRect R_SEEK;
extern const GuiRect R_REPEAT;
extern const GuiRect R_SHUFFLE;
extern const GuiRect R_MUTE;
extern const GuiRect R_VOL;
extern const GuiRect R_PREV;
extern const GuiRect R_PLAY;
extern const GuiRect R_NEXT;
extern const GuiRect R_OPEN;
extern const GuiRect R_LIST;
extern const GuiRect R_EQ;
extern const GuiRect R_CONV;
extern const GuiRect R_ART;
extern const GuiRect R_QUIT;
/* ... the equalizer panel ... */
extern const GuiRect R_EQ_PANEL;
extern const GuiRect R_EQ_BYPASS;
extern const GuiRect R_EQ_FLAT;
extern const GuiRect R_EQ_PRESET[4];
extern const GuiRect R_EQ_CLOSE;
/* ... the keys ... */
extern const GuiRect R_HELP_PANEL;
/* ... the file browser ... */
extern const GuiRect R_FB_PANEL;
extern const GuiRect R_FB_LIST;
extern const GuiRect R_FB_BAR;
extern const GuiRect R_FB_UP;
extern const GuiRect R_FB_HOME;
extern const GuiRect R_FB_ALL;
extern const GuiRect R_FB_CLOSE;
/* ... the converter, whose format buttons go in this order ... */
extern const int FMT_ORDER[FMT_COUNT];
extern const GuiRect R_CV_CLOSE;
extern const GuiRect R_CV_SRC[2];
extern const GuiRect R_CV_CHOOSE;
extern const GuiRect R_CV_FMT[FMT_COUNT];
extern const GuiRect R_CV_KBPS[9];
extern const GuiRect R_CV_GO;
/* ... and the mini bar */
extern const GuiRect RB_PREV;
extern const GuiRect RB_PLAY;
extern const GuiRect RB_NEXT;
extern const GuiRect RB_SEEK;
extern const GuiRect RB_VOL;
extern const GuiRect RB_OPEN;
extern const GuiRect RB_RESTORE;
extern const GuiRect RB_CLOSE;

/* Window state: the mini bar is showing; a drag is over the window */
extern int g_bar_mode;
extern int g_dnd_over;
/* Drawing is clipped to g_clip */
extern const GuiRect FULL_CLIP;
extern GuiRect g_clip;
/* The pointer (-1 outside the window), and the control drawn pushed in */
extern int g_mouse_x;
extern int g_mouse_y;
extern const GuiRect *g_pressed;
extern int g_pressed_frames;

extern const Icon ICON_PLAY;
extern const Icon ICON_PAUSE;
extern const Icon ICON_PREV;
extern const Icon ICON_NEXT;
extern const Icon ICON_EJECT;
extern const Icon ICON_POWER;
extern const Icon ICON_CONVERT;
extern const Icon ICON_RESTORE;
extern const Icon ICON_REPEAT;
extern const Icon ICON_SHUFFLE;
extern const Icon ICON_SPEAKER;
extern const Icon ICON_MUTED;
extern const Icon ICON_LIST;
extern const Icon ICON_EQ;
extern const Icon ICON_MIN;
extern const Icon ICON_CLOSE;
extern const Icon ICON_HELP;

/* 4x4 ordered-dither thresholds */
extern const uint8_t BAYER4[4][4];

extern const ButtonStyle BTN_DARK;
extern const ButtonStyle BTN_YELLOW;
extern const ButtonStyle BTN_RED;
extern const ButtonStyle BTN_LIT;

int in_rect(const GuiRect *r, int x, int y);
int gui_hover(const GuiRect *r);
void gui_rect(int x, int y, int w, int h, uint32_t col);
void gui_panel(int x, int y, int w, int h, uint32_t fill, uint32_t border, int cut);
void gui_screen(int x, int y, int w, int h);
void gui_sprite(const Sprite *s, int x, int y, int scale);
void gui_bitmap(const uint32_t *px, int w, int h, int x, int y, int scale);
void gui_icon(const Icon *ic, int x, int y, uint32_t col, int scale);
void gui_dither_vgrad(int x, int y, int w, int h, uint32_t top, uint32_t bottom);
void gui_text(int x, int y, const char *str, uint32_t col, int scale);
void gui_small(int x, int y, const char *str, uint32_t col);
void gui_line(int x0, int y0, int x1, int y1, uint32_t col, int size);
void gui_text_glitch(int x, int y, const char *str, uint32_t col, int scale, int split);
int gui_button(const GuiRect *r, const ButtonStyle *st);
void gui_control(const GuiRect *r, const ButtonStyle *st, const Icon *ic, const char *label, uint32_t ink, const char *hint);
int gui_chip(int x, int y, const char *text, uint32_t col, int filled);
void gui_heading(int x, int y, int w, const char *title, const char *sub);
void gui_readout(int x, int y, int w, const char *label, const char *value, uint32_t col);
void gui_lcd_digit(int x, int y, int digit);
void gui_sparkle(int x, int y, int arm, uint32_t col, uint32_t core);

#endif
