/* The X11 window driver: the raw protocol over a Unix socket (Xorg or XWayland), with SHAPE, MIT-SHM, XDND and a terminal fallback */
#ifndef X11_H
#define X11_H

#include "common.h"
#include "wayland.h"

typedef struct {
    int mode;                  /* 1 = X11, 2 = native Wayland, 3 = ANSI terminal TUI */
    WlState *wl;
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
    int obscured;       /* hidden/minimized or fully occluded by another window */
    int screen_w, screen_h;
    int scale;                 /* window pixels per drawn pixel, 1 to 4 */
    int main_x, main_y;        /* where the full player was, to put it back there */
    int n_mon;
    int16_t mon[8][4];         /* monitor rectangles: x, y, width, height */
    uint8_t inbuf[4096];
    int inlen;
    struct termios orig_term;
    int have_term;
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
    int keymap_dirty;
    uint32_t *keymap;
    /* Drag and drop (XDND) */
    uint32_t xdnd_enter, xdnd_position, xdnd_status, xdnd_leave, xdnd_drop, xdnd_finished;
    uint32_t xdnd_selection, xdnd_copy, xdnd_uri_list, xdnd_prop;
    uint32_t atom_active;
    uint32_t dnd_source;
    uint32_t dnd_wid;
    double dnd_seen;
    int dnd_fetch;      /* the dropped data has arrived and waits to be read */
} GuiWindow;

/* The user did something: draw the next frame soon */
extern int g_input_seen;

void x11_send_wm_message(GuiWindow *win, uint32_t type, const uint32_t data[5]);
void gui_init(GuiWindow *win);
void gui_sync(GuiWindow *win);
char *x11_dnd_fetch(GuiWindow *win);
void gui_set_bar(GuiWindow *win, int on);
void gui_save_pos(GuiWindow *win);
void gui_present(GuiWindow *win);
int gui_is_visible(const GuiWindow *win);
int gui_fd(const GuiWindow *win);
void gui_poll(GuiWindow *win);
void gui_tui_suspend(GuiWindow *win);
void gui_tui_resume(GuiWindow *win);
void gui_close(GuiWindow *win);

#endif
