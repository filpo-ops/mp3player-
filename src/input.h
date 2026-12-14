/* What the player does with input: mouse clicks on the layout, drags, and keys, turned into actions for the main loop */
#ifndef INPUT_H
#define INPUT_H

#include "common.h"

/* Actions input asks the main loop for, queued in order (0 when empty):
 * 1000..1999=Seek (per mille), >=2000=Play list item (n - 2000),
 * <0=Remove list item (-n - 1) */
enum {
    ACT_PLAY_PAUSE = 1,
    ACT_SEEK_BACK  = 3,
    ACT_SEEK_FWD   = 4,
    ACT_QUIT       = 5,
    ACT_OPEN_FILE  = 6,
    ACT_TOGGLE_BAR = 7,
    ACT_TOGGLE_CONV = 8,
    ACT_CONV_GO    = 9,
    ACT_CONV_FMT   = 10, /* 10 + format */
    ACT_CONV_KBPS  = 20, /* 20 + i */
    ACT_CONV_SRC_TRACK = 30,
    ACT_CONV_SRC_FILES = 31,
    ACT_CONV_CHOOSE    = 32,
    ACT_PREV       = 40,
    ACT_NEXT       = 41,
    ACT_TOGGLE_PL  = 50,
    ACT_PL_CLEAR   = 51,
    ACT_BIG_COVER  = 53,
    ACT_PL_SAVE    = 54,
    ACT_SLEEP      = 60,
    ACT_AB_LOOP    = 61,
    ACT_SLOWER     = 62,
    ACT_FASTER     = 63,
    ACT_XFADE      = 64,
    ACT_PLAY       = 65,
    ACT_PAUSE      = 66,
    ACT_STOP       = 67,
    ACT_REPLAYGAIN = 68,
    ACT_THEME      = 69,
    ACT_VIZ_MODE   = 70,
    ACT_PL_SORT    = 71,
};

/* Synthetic modified keysyms for Alt+Up / Alt+Down track reordering */
enum {
    KEY_ALT_UP   = 0x10FF52,
    KEY_ALT_DOWN = 0x10FF54,
};

void input_push(int action);
int input_pop(void);

/* Returns 0 when a left click hit no control, so the window can be dragged instead */
int handle_mouse_click(int button, int mx, int my);
void handle_drag(int held);
void handle_release(void);
void handle_key(uint32_t key);

#endif
