/* Native Wayland backend: raw wire protocol over $WAYLAND_DISPLAY (wl_shm + xdg_shell + wl_seat + fractional scale) */
#ifndef WAYLAND_H
#define WAYLAND_H

#include "common.h"

struct GuiWindow_s;
typedef struct WlState WlState;

/* Connect to $WAYLAND_DISPLAY and create the window. Returns 1 on success, 0 to fall back to X11/TUI. */
int wl_init(WlState **out);

/* Same handshake on an already-connected Unix socket fd (for testing with a mock compositor). */
int wl_init_fd(WlState **out, int fd);

int wl_fd(const WlState *wl);
void wl_poll(WlState *wl);
void wl_present(WlState *wl);
void wl_set_bar(WlState *wl, int on);
void wl_close(WlState *wl);

/* Inspect state (used by unit tests) */
int wl_is_configured(const WlState *wl);
int wl_scale120(const WlState *wl);
int wl_phys_width(const WlState *wl);
int wl_phys_height(const WlState *wl);

#endif
