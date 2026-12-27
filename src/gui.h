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

/* Runtime color themes: Space Blue (default), Amber CRT, Phosphor Green, Synthwave, Monochrome */
typedef struct {
    const char *name;
    const char *key;
    uint32_t c_void, c_shadow, c_outline, c_sky, c_titlebar, c_screen;
    uint32_t c_panel, c_panel_hov, c_panel_hi, c_panel_lo, c_seg_off;
    uint32_t c_rim, c_rim_lo, c_white, c_ice, c_dim, c_muted;
    uint32_t c_cyan, c_blue, c_blue_lo;
    uint32_t c_yellow, c_yellow_hi, c_yellow_lo;
    uint32_t c_pink, c_red, c_red_lo, c_lime;
    uint32_t c_lcd_glow, c_lcd_off;
    uint32_t c_btn_yellow_hov, c_btn_red_hov, c_btn_lit_face, c_btn_lit_hov;
} GuiTheme;

enum { THEME_SPACE = 0, THEME_AMBER, THEME_PHOSPHOR, THEME_SYNTHWAVE, THEME_MONO, THEME_COUNT };
extern int g_theme_idx;
extern GuiTheme g_theme;
extern const GuiTheme GUI_THEMES[THEME_COUNT];
void gui_set_theme(int idx);
int gui_theme_by_key(const char *key);

#define C_VOID      (g_theme.c_void)
#define C_SHADOW    (g_theme.c_shadow)
#define C_OUTLINE   (g_theme.c_outline)
#define C_SKY       (g_theme.c_sky)
#define C_TITLEBAR  (g_theme.c_titlebar)
#define C_SCREEN    (g_theme.c_screen)
#define C_PANEL     (g_theme.c_panel)
#define C_PANEL_HOV (g_theme.c_panel_hov)
#define C_PANEL_HI  (g_theme.c_panel_hi)
#define C_PANEL_LO  (g_theme.c_panel_lo)
#define C_SEG_OFF   (g_theme.c_seg_off)
#define C_RIM       (g_theme.c_rim)
#define C_RIM_LO    (g_theme.c_rim_lo)
#define C_WHITE     (g_theme.c_white)
#define C_ICE       (g_theme.c_ice)
#define C_DIM       (g_theme.c_dim)
#define C_MUTED     (g_theme.c_muted)
#define C_CYAN      (g_theme.c_cyan)
#define C_BLUE      (g_theme.c_blue)
#define C_BLUE_LO   (g_theme.c_blue_lo)
#define C_YELLOW    (g_theme.c_yellow)
#define C_YELLOW_HI (g_theme.c_yellow_hi)
#define C_YELLOW_LO (g_theme.c_yellow_lo)
#define C_PINK      (g_theme.c_pink)
#define C_RED       (g_theme.c_red)
#define C_RED_LO    (g_theme.c_red_lo)
#define C_LIME      (g_theme.c_lime)
#define C_LCD_GLOW  (g_theme.c_lcd_glow)
#define C_LCD_OFF   (g_theme.c_lcd_off)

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
/* The next character as it is drawn, with the marks and letters that go into it */
uint32_t gui_utf8_char(const char **p);
/* How much of str, in bytes and whole characters, fits in w pixels: at a scale of the
 * big font, or with scale 0 in the small one */
size_t gui_fit(const char *str, int w, int scale);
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
extern const GuiRect R_EQ_SAVE;
extern const GuiRect R_EQ_USER[3];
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
extern const Icon ICON_HEART;

/* 4x4 ordered-dither thresholds */
extern const uint8_t BAYER4[4][4];

extern ButtonStyle BTN_DARK;
extern ButtonStyle BTN_YELLOW;
extern ButtonStyle BTN_RED;
extern ButtonStyle BTN_LIT;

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
