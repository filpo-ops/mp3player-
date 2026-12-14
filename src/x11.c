/* The X11 window driver: the raw protocol over a Unix socket (Xorg or XWayland), with SHAPE, MIT-SHM, XDND and a terminal fallback */
#include "x11.h"
#include "controls.h"
#include "gui.h"
#include "input.h"
#include "playlist.h"
#include "plpanel.h"
#include "screen.h"
#include "sound.h"
#include "state.h"

/* ============================================================================
 * X11 WINDOW DRIVER: THE RAW PROTOCOL OVER A UNIX SOCKET (XORG OR XWAYLAND)
 * ============================================================================ */

static int g_full_repaint = 1;   /* the next frame sends every pixel */
int g_input_seen;         /* the user did something: draw the next frame soon */

static int read_xauthority(int dpy_num, char *name_out, int *name_len, uint8_t *data_out, int *data_len) {
    const char *auth_path = getenv("XAUTHORITY");
    char path_buf[512];
    if (!auth_path) {
        const char *home = getenv("HOME");
        if (!home) return 0;
        snprintf(path_buf, sizeof(path_buf), "%s/.Xauthority", home);
        auth_path = path_buf;
    }
    FILE *f = fopen(auth_path, "rb");
    if (!f) return 0;

    char host[256] = "", want_num[16];
    if (gethostname(host, sizeof(host) - 1) != 0) host[0] = '\0';
    size_t host_len = strlen(host);
    size_t want_len = (size_t)snprintf(want_num, sizeof(want_num), "%d", dpy_num);
    int best_score = 0;

    while (!feof(f)) {
        uint8_t hdr[4];
        if (fread(hdr, 1, 4, f) != 4) break;
        uint16_t family = ((uint16_t)hdr[0] << 8) | hdr[1];
        uint16_t addr_len = ((uint16_t)hdr[2] << 8) | hdr[3];
        char abuf[256];
        int addr_match = (family == 65535); /* FamilyWild */
        if (addr_len < sizeof(abuf)) {
            if (fread(abuf, 1, addr_len, f) != addr_len) break;
            if (family == 256 && host_len && addr_len == host_len && !memcmp(abuf, host, host_len)) addr_match = 1;
        } else {
            if (fseek(f, addr_len, SEEK_CUR) != 0) break;
        }
        if (fread(hdr, 1, 2, f) != 2) break;
        uint16_t num_len = ((uint16_t)hdr[0] << 8) | hdr[1];
        char numbuf[32];
        int num_match = (num_len == 0); /* wildcard display */
        if (num_len < sizeof(numbuf)) {
            if (fread(numbuf, 1, num_len, f) != num_len) break;
            if (num_len == want_len && !memcmp(numbuf, want_num, want_len)) num_match = 2;
        } else {
            if (fseek(f, num_len, SEEK_CUR) != 0) break;
        }
        if (fread(hdr, 1, 2, f) != 2) break;
        uint16_t nlen = ((uint16_t)hdr[0] << 8) | hdr[1];
        char nbuf[64];
        int name_ok = 0;
        if (nlen < sizeof(nbuf)) {
            if (fread(nbuf, 1, nlen, f) != nlen) break;
            name_ok = (nlen == 18 && memcmp(nbuf, "MIT-MAGIC-COOKIE-1", 18) == 0);
        } else {
            if (fseek(f, nlen, SEEK_CUR) != 0) break;
        }
        if (fread(hdr, 1, 2, f) != 2) break;
        uint16_t dlen = ((uint16_t)hdr[0] << 8) | hdr[1];
        uint8_t dbuf[64];
        if (dlen < sizeof(dbuf)) {
            if (fread(dbuf, 1, dlen, f) != dlen) break;
            if (name_ok && num_match > 0) {
                int score = (addr_match && num_match == 2) ? 4 : (num_match == 2) ? 3 :
                            (addr_match && num_match == 1) ? 2 : 1;
                if (score > best_score) {
                    memcpy(name_out, nbuf, nlen); *name_len = nlen;
                    memcpy(data_out, dbuf, dlen); *data_len = dlen;
                    best_score = score;
                    if (best_score == 4) break;
                }
            }
        } else {
            if (fseek(f, dlen, SEEK_CUR) != 0) break;
        }
    }
    fclose(f);
    return best_score > 0;
}

static int x11_send(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        ssize_t r = send(fd, p, len, MSG_NOSIGNAL);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return 0;
        p += r;
        len -= (size_t)r;
    }
    return 1;
}

static int x11_recv_all(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    while (len > 0) {
        ssize_t r = read(fd, p, len);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return 0;
        p += r;
        len -= (size_t)r;
    }
    return 1;
}

/* A request carrying just a name (InternAtom, QueryExtension), with a blocking
 * wait for its 32-byte reply; returns 0 on failure */
static int x11_named_request(int fd, uint8_t opcode, const char *name, uint8_t rep[32]) {
    uint8_t req[64];
    uint16_t n = (uint16_t)strlen(name);
    uint16_t words = (uint16_t)(2 + (n + 3) / 4);
    memset(req, 0, sizeof(req));
    req[0] = opcode;
    *(uint16_t *)&req[2] = words;
    *(uint16_t *)&req[4] = n;
    memcpy(&req[8], name, n);
    if (!x11_send(fd, req, (size_t)words * 4)) return 0;
    for (;;) {
        if (!x11_recv_all(fd, rep, 32)) return 0;
        if (rep[0] == 0) return 0; /* error */
        if (rep[0] == 1) return 1; /* reply */
    }
}

/* InternAtom (opcode 16) */
static uint32_t x11_intern_atom(int fd, const char *name) {
    uint8_t rep[32];
    return x11_named_request(fd, 16, name, rep) ? *(uint32_t *)&rep[8] : 0;
}

/* QueryExtension (opcode 98): the extension's major opcode, 0 if absent */
static uint8_t x11_query_extension(int fd, const char *name) {
    uint8_t rep[32];
    return (x11_named_request(fd, 98, name, rep) && rep[8]) ? rep[9] : 0;
}

/* ChangeProperty (opcode 18), mode Replace */
static void x11_set_property(GuiWindow *win, uint32_t wid, uint32_t prop, uint32_t type, int format,
                             const void *data, uint32_t n_items) {
    uint8_t req[128];
    uint32_t data_bytes = n_items * (uint32_t)(format / 8);
    uint16_t words = (uint16_t)(6 + (data_bytes + 3) / 4);
    if ((size_t)words * 4 > sizeof(req)) return;
    memset(req, 0, sizeof(req));
    req[0] = 18;
    *(uint16_t *)&req[2]  = words;
    *(uint32_t *)&req[4]  = wid;
    *(uint32_t *)&req[8]  = prop;
    *(uint32_t *)&req[12] = type;
    req[16] = (uint8_t)format;
    *(uint32_t *)&req[20] = n_items;
    memcpy(&req[24], data, data_bytes);
    x11_send(win->x11_fd, req, (size_t)words * 4);
}

/* The window on screen: the full player or the top bar */
static uint32_t gui_active_wid(const GuiWindow *win) {
    return g_bar_mode ? win->bar_wid : win->wid;
}

/* WM_NORMAL_HINTS: a fixed size, plus a position for the WM to honour when use_pos */
static void x11_size_hints(GuiWindow *win, uint32_t wid, int w, int h, int x, int y, int use_pos) {
    uint32_t hints[18];
    memset(hints, 0, sizeof(hints));
    hints[0] = (1 << 4) | (1 << 5) | (use_pos ? (1 << 0) | (1 << 2) : 0); /* PMinSize PMaxSize [USPosition PPosition] */
    hints[1] = (uint32_t)x;
    hints[2] = (uint32_t)y;
    hints[3] = hints[5] = hints[7] = (uint32_t)w;
    hints[4] = hints[6] = hints[8] = (uint32_t)h;
    x11_set_property(win, wid, 40 /* WM_NORMAL_HINTS */, 41 /* WM_SIZE_HINTS */, 32, hints, 18);
}

/* SendEvent (opcode 25) of a format-32 ClientMessage about our window to the
 * root window, where the window manager listens for EWMH / ICCCM requests */
void x11_send_wm_message(GuiWindow *win, uint32_t type, const uint32_t data[5]) {
    uint32_t pkt[11];
    pkt[0] = 25 | (11 << 16);
    pkt[1] = win->root;
    pkt[2] = (1 << 19) | (1 << 20); /* SubstructureNotify | SubstructureRedirect */
    pkt[3] = 33 | (32 << 8);        /* ClientMessage, format 32 */
    pkt[4] = gui_active_wid(win);
    pkt[5] = type;
    memcpy(&pkt[6], data, 5 * sizeof(uint32_t));
    x11_send(win->x11_fd, pkt, sizeof(pkt));
}

/* The window has no WM frame, so dragging is handed to the WM with _NET_WM_MOVERESIZE */
static void x11_begin_move(GuiWindow *win, int root_x, int root_y) {
    if (!win->atom_moveresize) return;
    uint32_t ungrab[2] = { 27 | (2 << 16), 0 }; /* UngrabPointer(CurrentTime) */
    x11_send(win->x11_fd, ungrab, sizeof(ungrab));
    uint32_t data[5] = { (uint32_t)root_x, (uint32_t)root_y, 8 /* MOVE */, 1 /* button */, 1 /* app */ };
    x11_send_wm_message(win, win->atom_moveresize, data);
}

/* ShapeRectangles (SHAPE minor 1): set the window's bounding shape to the drawn
 * pixels in g_cover, one rectangle per horizontal run, stretched down while
 * consecutive rows have identical runs. The bounding shape also clips input,
 * so clicks on the cut-away margin fall through to whatever is underneath. */
static void x11_apply_shape(GuiWindow *win) {
    enum { MAX_RECTS = 32000 }; /* keeps the request under 65535 words */
    if (!win->shape_opcode) return;
    const int s = win->scale;
    uint8_t *req = (uint8_t *)malloc(16 + (size_t)MAX_RECTS * 8);
    if (!req) return;
    uint16_t *rc = (uint16_t *)(req + 16); /* x, y, width, height */
    int n = 0, band = 0, band_n = 0;       /* band: the previous row's rectangles */
    for (int y = 0; y < GUI_H; y++) {
        const uint8_t *row = &g_cover[y * GUI_W];
        int start = n;
        for (int x = 0; x < GUI_W; ) {
            if (!row[x]) { x++; continue; }
            int x0 = x;
            while (x < GUI_W && row[x]) x++;
            if (n == MAX_RECTS) { free(req); return; }
            rc[n * 4 + 0] = (uint16_t)(x0 * s);
            rc[n * 4 + 1] = (uint16_t)(y * s);
            rc[n * 4 + 2] = (uint16_t)((x - x0) * s);
            rc[n * 4 + 3] = (uint16_t)s;
            n++;
        }
        int same = (band_n > 0 && n - start == band_n);
        for (int i = 0; same && i < band_n; i++)
            same = rc[(band + i) * 4] == rc[(start + i) * 4] && rc[(band + i) * 4 + 2] == rc[(start + i) * 4 + 2];
        if (same) {
            for (int i = 0; i < band_n; i++) rc[(band + i) * 4 + 3] += (uint16_t)s;
            n = start;
        } else {
            band = start;
            band_n = n - start;
        }
    }
    req[0] = win->shape_opcode;
    req[1] = 1;
    *(uint16_t *)&req[2] = (uint16_t)(4 + 2 * n);
    req[4] = 0;                    /* ShapeSet */
    req[5] = 0;                    /* ShapeBounding */
    req[6] = 0;                    /* UnSorted */
    req[7] = 0;
    *(uint32_t *)&req[8] = win->wid;
    *(uint32_t *)&req[12] = 0;     /* x, y offset */
    x11_send(win->x11_fd, req, 16 + (size_t)n * 8);
    req[5] = 1;                    /* ShapeClip */
    x11_send(win->x11_fd, req, 16 + (size_t)n * 8);
    free(req);
}

/* The bar's shape: a rectangle with notched corners like the rest of the art */
static void x11_shape_bar(GuiWindow *win) {
    if (!win->shape_opcode) return;
    uint8_t req[32];
    uint16_t *rc = (uint16_t *)(req + 16);
    req[0] = win->shape_opcode;
    req[1] = 1;                    /* ShapeRectangles */
    *(uint16_t *)&req[2] = 8;
    req[4] = req[5] = req[6] = req[7] = 0; /* ShapeSet, ShapeBounding, UnSorted */
    *(uint32_t *)&req[8] = win->bar_wid;
    *(uint32_t *)&req[12] = 0;
    const int s = win->scale;
    rc[0] = (uint16_t)(2 * s); rc[1] = 0;                  rc[2] = (uint16_t)((BAR_W - 4) * s); rc[3] = (uint16_t)(BAR_H * s);
    rc[4] = 0;                 rc[5] = (uint16_t)(2 * s);  rc[6] = (uint16_t)(BAR_W * s);       rc[7] = (uint16_t)((BAR_H - 4) * s);
    x11_send(win->x11_fd, req, sizeof(req));
    req[5] = 1;                    /* ShapeClip */
    x11_send(win->x11_fd, req, sizeof(req));
}

/* Window pixels per drawn pixel, for high-DPI screens: MP3_PLAYER_SCALE (1 to 4)
 * when set; else GDK_SCALE, which GNOME sets for X programs; else the desktop's
 * font DPI over 96 (Xft.dpi in the X resources, which KDE and GNOME set from their
 * display scale). Never so big that the window would not fit on the largest
 * monitor. Run during the handshake, before there are events to step over. */
static int x11_choose_scale(GuiWindow *win, int fd, uint32_t root) {
    int scale = 0;
    const char *env = getenv("MP3_PLAYER_SCALE");
    if (!env || !env[0]) env = getenv("GDK_SCALE");
    if (env && env[0]) scale = atoi(env);
    if (scale < 1) {
        scale = 1;
        static char res[65536 + 1];
        uint32_t req[6] = { 20 | (6u << 16), root, 23 /* RESOURCE_MANAGER */, 31 /* STRING */, 0, 16384 }; /* GetProperty */
        uint8_t rep[32];
        if (x11_send(fd, req, sizeof(req)) && x11_recv_all(fd, rep, 32) && rep[0] == 1) {
            size_t len = (size_t)*(uint32_t *)&rep[4] * 4, n = *(uint32_t *)&rep[16];
            if (len <= sizeof(res) - 1 && x11_recv_all(fd, res, len)) {
                res[n < len ? n : len] = '\0';
                for (const char *line = res; line; line = strchr(line, '\n'), line = line ? line + 1 : NULL)
                    if (!strncmp(line, "Xft.dpi:", 8)) {
                        double dpi = atof(line + 8);
                        if (dpi > 0) scale = (int)(dpi / 96.0 + 0.5);
                        break;
                    }
            }
        }
    }
    if (scale > 4) scale = 4;
    if (scale < 1) scale = 1;
    int mw = win->screen_w, mh = win->screen_h;
    for (int m = 0; m < win->n_mon; m++)
        if (m == 0 || (int)(uint16_t)win->mon[m][2] * (uint16_t)win->mon[m][3] > mw * mh) {
            mw = (uint16_t)win->mon[m][2];
            mh = (uint16_t)win->mon[m][3];
        }
    while (scale > 1 && (GUI_W * scale > mw || GUI_H * scale > mh)) scale--;
    return scale;
}

static int x11_try_handshake(int dpy_num, int use_cookie, GuiWindow *win) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 0;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "/tmp/.X11-unix/X%d", dpy_num);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) { close(fd); return 0; }

    char auth_name[64];
    uint8_t auth_data[64];
    int nlen = 0, dlen = 0;
    if (use_cookie && !read_xauthority(dpy_num, auth_name, &nlen, auth_data, &dlen)) { close(fd); return 0; }

    uint8_t req[256];
    memset(req, 0, sizeof(req));
    req[0] = 'l';
    *(uint16_t *)&req[2] = 11;
    *(uint16_t *)&req[6] = (uint16_t)nlen;
    *(uint16_t *)&req[8] = (uint16_t)dlen;

    int pos = 12;
    if (nlen > 0) { memcpy(&req[pos], auth_name, nlen); pos += (nlen + 3) & ~3; }
    if (dlen > 0) { memcpy(&req[pos], auth_data, dlen); pos += (dlen + 3) & ~3; }
    if (!x11_send(fd, req, pos)) { close(fd); return 0; }

    uint8_t reply_hdr[8];
    if (!x11_recv_all(fd, reply_hdr, 8) || reply_hdr[0] != 1) { close(fd); return 0; }

    uint16_t add_words = *(uint16_t *)&reply_hdr[6];
    size_t body_bytes = (size_t)add_words * 4;
    if (body_bytes < 32) { close(fd); return 0; }
    uint8_t *setup = (uint8_t *)malloc(body_bytes);
    if (!setup) { close(fd); return 0; }
    if (!x11_recv_all(fd, setup, body_bytes)) { free(setup); close(fd); return 0; }

    uint32_t res_base   = *(uint32_t *)&setup[4];
    uint16_t vendor_len = *(uint16_t *)&setup[16];
    uint8_t num_formats = setup[21];
    size_t screen_off   = 32 + ((vendor_len + 3) & ~3) + (size_t)num_formats * 8;
    if (screen_off + 40 > body_bytes) { free(setup); close(fd); return 0; }
    uint32_t root_win    = *(uint32_t *)&setup[screen_off + 0];
    uint32_t black_pixel = *(uint32_t *)&setup[screen_off + 12];
    uint32_t root_visual = *(uint32_t *)&setup[screen_off + 32];
    win->res_base        = res_base;
    win->min_keycode     = setup[26];
    win->max_keycode     = setup[27];
    win->depth           = setup[screen_off + 38];
    win->screen_w        = *(uint16_t *)&setup[screen_off + 20];
    win->screen_h        = *(uint16_t *)&setup[screen_off + 22];

    /* A 32-bit TrueColor (ARGB) visual, if the server has one: then the cut-away
     * margin is transparent in the pixels themselves, not only through the window
     * shape, which some compositor paths (window previews, effects) ignore */
    uint32_t argb_visual = 0;
    size_t at = screen_off + 40;
    for (int d = 0; d < setup[screen_off + 39] && at + 8 <= body_bytes; d++) {
        int depth = setup[at], n_visuals = *(uint16_t *)&setup[at + 2];
        at += 8;
        for (int v = 0; v < n_visuals && at + 24 <= body_bytes; v++, at += 24)
            if (depth == 32 && !argb_visual && setup[at + 4] == 4 /* TrueColor */ &&
                *(uint32_t *)&setup[at + 8] == 0xFF0000 && *(uint32_t *)&setup[at + 16] == 0xFF)
                argb_visual = *(uint32_t *)&setup[at];
    }
    free(setup);

    win->x11_fd = fd;
    win->wid    = res_base | 1;
    win->gcid   = res_base | 2;
    win->bar_wid = res_base | 3;
    win->root   = root_win;

    /* Monitor rectangles (RandR 1.5 GetMonitors), so the top bar goes to the top
     * of the monitor the player is on rather than the top of the whole desktop.
     * Asked first: how big the windows can be depends on them. */
    win->n_mon = 0;
    uint8_t randr = x11_query_extension(fd, "RANDR");
    uint32_t version[3] = { randr | (0u << 8) | (3u << 16), 1, 5 }; /* RRQueryVersion 1.5 */
    uint8_t rep[32];
    if (randr && x11_send(fd, version, sizeof(version)) && x11_recv_all(fd, rep, 32) && rep[0] == 1 &&
        *(uint32_t *)&rep[8] == 1 && *(uint32_t *)&rep[12] >= 5) {
        uint32_t get[3] = { randr | (42u << 8) | (3u << 16), root_win, 1 }; /* RRGetMonitors, active only */
        if (x11_send(fd, get, sizeof(get)) && x11_recv_all(fd, rep, 32) && rep[0] == 1) {
            size_t extra = (size_t)(*(uint32_t *)&rep[4]) * 4;
            uint8_t *body = (uint8_t *)malloc(extra + 1);
            if (body && x11_recv_all(fd, body, extra)) {
                int count = (int)*(uint32_t *)&rep[12];
                size_t off = 0;
                for (int m = 0; m < count && win->n_mon < 8 && off + 24 <= extra; m++) {
                    memcpy(win->mon[win->n_mon++], body + off + 8, 4 * sizeof(int16_t));
                    off += 24 + 4 * (size_t)*(uint16_t *)&body[off + 6];
                }
            }
            free(body);
        }
    }

    win->scale = x11_choose_scale(win, fd, root_win);
    const int s = win->scale;
    int init_x = 120, init_y = 120;
    if (g_win_pos_valid) {
        init_x = g_win_x;
        init_y = g_win_y;
        if (init_x < 0) init_x = 0;
        if (init_y < 0) init_y = 0;
        if (win->screen_w > 64 && init_x > win->screen_w - 64) init_x = win->screen_w - 64;
        if (win->screen_h > 64 && init_y > win->screen_h - 64) init_y = win->screen_h - 64;
    }
    win->main_x = init_x;
    win->main_y = init_y;

    /* CreateWindow (both windows) + CreateGC. An ARGB window is a different depth
     * from the root, so it needs its own colormap and an explicit border pixel. */
    uint32_t events = 0x0003806D; /* KeyPress | ButtonPress | ButtonRelease | LeaveWindow | PointerMotion | Exposure | VisibilityChange | StructureNotify */
    uint32_t colormap = res_base | 4;
    if (argb_visual) {
        uint32_t cm[4] = { 78 | (4u << 16), colormap, root_win, argb_visual }; /* CreateColormap, alloc None */
        if (!x11_send(fd, cm, sizeof(cm))) { close(fd); return 0; }
        win->depth = 32;
    }
    for (int k = 0; k < 2; k++) {
        uint32_t pkt[12];
        int n = 8;
        pkt[1] = k ? win->bar_wid : win->wid;
        pkt[2] = root_win;
        pkt[3] = k ? 0 : (((uint32_t)(uint16_t)init_x) | ((uint32_t)(uint16_t)init_y << 16));
        pkt[4] = k ? ((uint32_t)(BAR_W * s) | (uint32_t)(BAR_H * s) << 16) : ((uint32_t)(GUI_W * s) | (uint32_t)(GUI_H * s) << 16);
        pkt[5] = 0 | (1 << 16);    /* no border, InputOutput */
        pkt[6] = argb_visual ? argb_visual : root_visual;
        if (argb_visual) {
            pkt[7] = 0x2 | 0x8 | 0x800 | 0x2000; /* BackPixel | BorderPixel | EventMask | Colormap */
            pkt[n++] = 0;          /* transparent background */
            pkt[n++] = 0;
            pkt[n++] = events;
            pkt[n++] = colormap;
        } else {
            pkt[7] = 0x2 | 0x800;  /* BackPixel | EventMask */
            pkt[n++] = black_pixel;
            pkt[n++] = events;
        }
        pkt[0] = 1 | ((uint32_t)win->depth << 8) | ((uint32_t)n << 16);
        if (!x11_send(fd, pkt, (size_t)n * 4)) { close(fd); return 0; }
    }
    uint32_t gc[4] = { 55 | (4u << 16), win->gcid, win->wid, 0 };
    if (!x11_send(fd, gc, sizeof(gc))) { close(fd); return 0; }

    /* Window title, fixed size hints and the WM close-button protocol */
    const char *title = "MP3 Player";
    uint32_t atom_protocols = x11_intern_atom(fd, "WM_PROTOCOLS");
    win->atom_delete = x11_intern_atom(fd, "WM_DELETE_WINDOW");
    /* No WM title bar or border: the player draws its own frame and the art
     * pokes out of it, so the window is shaped instead (see x11_apply_shape) */
    uint32_t atom_motif = x11_intern_atom(fd, "_MOTIF_WM_HINTS");
    uint32_t motif[5] = { 2 /* MWM_HINTS_DECORATIONS */, 0, 0 /* none */, 0, 0 };
    for (int k = 0; k < 2; k++) {
        uint32_t w = k ? win->bar_wid : win->wid;
        x11_set_property(win, w, 39 /* WM_NAME */, 31 /* STRING */, 8, title, (uint32_t)strlen(title));
        x11_set_property(win, w, 67 /* WM_CLASS */, 31 /* STRING */, 8, "mp3_player\0MP3 Player", 22);
        x11_size_hints(win, w, (k ? BAR_W : GUI_W) * s, (k ? BAR_H : GUI_H) * s,
                       k ? 0 : init_x, k ? 0 : init_y, !k && g_win_pos_valid);
        if (atom_protocols && win->atom_delete)
            x11_set_property(win, w, atom_protocols, 4 /* ATOM */, 32, &win->atom_delete, 1);
        if (atom_motif) x11_set_property(win, w, atom_motif, atom_motif, 32, motif, 5);
    }
    /* Disable KWin server-side shadow and inactive outline completely by advertising
     * zero client shadow parameters (12 zero cardinals: 8 pixmaps = 0, 4 paddings = 0). */
    uint32_t atom_kde_shadow = x11_intern_atom(fd, "_KDE_NET_WM_SHADOW");
    if (atom_kde_shadow) {
        uint32_t zero_shadow[12] = { 0 };
        x11_set_property(win, win->wid, atom_kde_shadow, 6 /* CARDINAL */, 32, zero_shadow, 12);
        x11_set_property(win, win->bar_wid, atom_kde_shadow, 6 /* CARDINAL */, 32, zero_shadow, 12);
    }
    /* Utility window type prevents window manager from enforcing default app borders,
     * server shadows, or inactive window dimming boxes on shaped ARGB windows. */
    uint32_t atom_type = x11_intern_atom(fd, "_NET_WM_WINDOW_TYPE");
    uint32_t atom_type_util = x11_intern_atom(fd, "_NET_WM_WINDOW_TYPE_UTILITY");
    if (atom_type && atom_type_util) {
        x11_set_property(win, win->wid, atom_type, 4 /* ATOM */, 32, &atom_type_util, 1);
        x11_set_property(win, win->bar_wid, atom_type, 4 /* ATOM */, 32, &atom_type_util, 1);
    }
    win->atom_moveresize = x11_intern_atom(fd, "_NET_WM_MOVERESIZE");
    win->atom_state      = x11_intern_atom(fd, "_NET_WM_STATE");
    win->atom_above      = x11_intern_atom(fd, "_NET_WM_STATE_ABOVE");
    win->atom_sticky     = x11_intern_atom(fd, "_NET_WM_STATE_STICKY");
    win->shape_opcode    = x11_query_extension(fd, "SHAPE");
    x11_shape_bar(win);
    win->atom_active     = x11_intern_atom(fd, "_NET_ACTIVE_WINDOW");

    /* Files can be dragged onto either window */
    uint32_t xdnd_aware = x11_intern_atom(fd, "XdndAware"), xdnd_version = 5;
    win->xdnd_enter      = x11_intern_atom(fd, "XdndEnter");
    win->xdnd_position   = x11_intern_atom(fd, "XdndPosition");
    win->xdnd_status     = x11_intern_atom(fd, "XdndStatus");
    win->xdnd_leave      = x11_intern_atom(fd, "XdndLeave");
    win->xdnd_drop       = x11_intern_atom(fd, "XdndDrop");
    win->xdnd_finished   = x11_intern_atom(fd, "XdndFinished");
    win->xdnd_selection  = x11_intern_atom(fd, "XdndSelection");
    win->xdnd_copy       = x11_intern_atom(fd, "XdndActionCopy");
    win->xdnd_uri_list   = x11_intern_atom(fd, "text/uri-list");
    win->xdnd_prop       = x11_intern_atom(fd, "MP3_PLAYER_DROP");
    if (xdnd_aware) {
        x11_set_property(win, win->wid, xdnd_aware, 4 /* ATOM */, 32, &xdnd_version, 1);
        x11_set_property(win, win->bar_wid, xdnd_aware, 4 /* ATOM */, 32, &xdnd_version, 1);
    }

    /* MapWindow waits for the first frame, so the shape is in place before it shows */
    win->mode = 1;
    return 1;
}

static int x11_raw_connect(GuiWindow *win) {
    const char *disp = getenv("DISPLAY");
    if (!disp || !disp[0]) return 0; /* headless/SSH: honor unset DISPLAY and use TUI */
    const char *colon = strchr(disp, ':');
    if (!colon) return 0;
    /* Only local Unix sockets are supported (":N", "unix:N", "localhost:N" fails gracefully to TUI) */
    size_t hlen = (size_t)(colon - disp);
    if (hlen > 0 && !(hlen == 4 && !strncmp(disp, "unix", 4))) return 0;
    int dpy_num = atoi(colon + 1);
    /* Try cookie-less first (standard on Wayland/Xwayland), then with cookie */
    if (x11_try_handshake(dpy_num, 0, win)) return 1;
    if (x11_try_handshake(dpy_num, 1, win)) return 1;
    return 0;
}

static void x11_after_connect(GuiWindow *win);

void gui_init(GuiWindow *win) {
    memset(win, 0, sizeof(*win));
    win->x11_fd = -1;
    win->scale = 1;
    const char *pref = getenv("MP3_PLAYER_BACKEND");
    int try_wl = !pref || !strcasecmp(pref, "wayland") || !strcasecmp(pref, "auto");
    int try_x11 = !pref || !strcasecmp(pref, "x11") || !strcasecmp(pref, "auto");
    if (try_wl && wl_init(&win->wl)) {
        win->mode = 2;
        return;
    }
    if (try_x11 && x11_raw_connect(win)) {
        struct timeval tv = { 2, 0 };
        setsockopt(win->x11_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(win->x11_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        x11_after_connect(win);
    } else {
        if (tcgetattr(STDIN_FILENO, &win->orig_term) == 0) {
            win->have_term = 1;
            struct termios raw = win->orig_term;
            raw.c_lflag &= ~(ICANON | ECHO);
            tcsetattr(STDIN_FILENO, TCSANOW, &raw);
        }
        win->orig_stdin_flags = fcntl(STDIN_FILENO, F_GETFL, 0);
        if (win->orig_stdin_flags >= 0)
            fcntl(STDIN_FILENO, F_SETFL, win->orig_stdin_flags | O_NONBLOCK);
        printf("\033[2J\033[?25l");
        fflush(stdout);
        win->mode = 3;
    }
}

void gui_tui_suspend(GuiWindow *win) {
    if (win->mode != 3) return;
    printf("\033[0m\033[?25h\n");
    fflush(stdout);
    if (win->orig_stdin_flags >= 0) fcntl(STDIN_FILENO, F_SETFL, win->orig_stdin_flags);
    if (win->have_term) tcsetattr(STDIN_FILENO, TCSANOW, &win->orig_term);
}

void gui_tui_resume(GuiWindow *win) {
    if (win->mode != 3) return;
    if (win->have_term) {
        struct termios raw = win->orig_term;
        raw.c_lflag &= ~(ICANON | ECHO);
        tcsetattr(STDIN_FILENO, TCSANOW, &raw);
    }
    if (win->orig_stdin_flags >= 0) fcntl(STDIN_FILENO, F_SETFL, win->orig_stdin_flags | O_NONBLOCK);
    printf("\033[2J\033[?25l");
    fflush(stdout);
}

/* The symbol on a key in the current layout. Layouts without Latin letters fall back
 * to the key's place on a standard keyboard, so O still opens and Q still quits. */
static uint32_t x11_keysym(const GuiWindow *win, int keycode, int state) {
    /* Ignore Ctrl / Alt / Super combos so desktop/WM shortcuts don't trigger bare keys */
    if (state & (4 | 8 | 64)) return 0;
    uint32_t sym = 0;
    int shift = (state & 1) != 0;
    int altgr = (state & 0x80) != 0; /* Mod5 / ISO_Level3_Shift */
    if (win->keymap && win->syms_per_key > 0 && keycode >= win->min_keycode && keycode <= win->max_keycode) {
        const uint32_t *row = &win->keymap[(size_t)(keycode - win->min_keycode) * (size_t)win->syms_per_key];
        if (altgr && win->syms_per_key > 4 && row[4 + (shift && win->syms_per_key > 5 ? 1 : 0)])
            sym = row[4 + (shift && win->syms_per_key > 5 ? 1 : 0)];
        else if (altgr && win->syms_per_key > 2 && row[2 + (shift && win->syms_per_key > 3 ? 1 : 0)])
            sym = row[2 + (shift && win->syms_per_key > 3 ? 1 : 0)];
        else
            sym = (shift && win->syms_per_key > 1 && row[1]) ? row[1] : row[0];
    }
    if (sym >= 'A' && sym <= 'Z') sym += 32;
    if (sym == 0 || (sym >= 0x100 && sym < 0xFF00)) {
        switch (keycode) {
        case 65: return ' ';
        case 32: return 'o';
        case 33: return 'p';
        case 57: return 'n';
        case 58: return 'm';
        case 54: return 'c';
        case 46: return 'l';
        case 38: return 'a';
        case 27: return 'r';
        case 39: return 's';
        case 24: return 'q';
        case 26: return 'e';
        case 29: return 'y';
        case 34: return '[';
        case 35: return ']';
        case 52: return 'z';
        case 53: return 'x';
        case 56: return 'b';
        case 61: return shift ? '?' : '/';
        default: break;
        }
    }
    return sym;
}

/* A 32-byte ClientMessage to another window */
static void x11_send_client(GuiWindow *win, uint32_t dest, uint32_t type, const uint32_t data[5]) {
    uint8_t pkt[44];
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 25; /* SendEvent, no propagation, empty event mask */
    *(uint16_t *)&pkt[2] = 11;
    *(uint32_t *)&pkt[4] = dest;
    uint8_t *ev = &pkt[12];
    ev[0] = 33;
    ev[1] = 32;
    *(uint32_t *)&ev[4] = dest;
    *(uint32_t *)&ev[8] = type;
    memcpy(&ev[12], data, 20);
    x11_send(win->x11_fd, pkt, sizeof(pkt));
}

/* The other half of a drop: tell the source it can let go of its data */
static void x11_dnd_finish(GuiWindow *win, int accepted) {
    if (!win->dnd_source) return;
    uint32_t wid = win->dnd_wid ? win->dnd_wid : gui_active_wid(win);
    uint32_t data[5] = { wid, accepted ? 1u : 0u, accepted ? win->xdnd_copy : 0u, 0, 0 };
    x11_send_client(win, win->dnd_source, win->xdnd_finished, data);
    win->dnd_source = 0;
    win->dnd_wid = 0;
}

static void x11_handle_client_message(GuiWindow *win, const uint8_t *ev) {
    uint32_t type = *(const uint32_t *)&ev[8];
    const uint32_t *d = (const uint32_t *)&ev[12];
    if (type && type == win->xdnd_enter) {
        win->dnd_source = d[0];
        win->dnd_seen = now_seconds();
        g_dnd_over = 1;
    } else if (type && type == win->xdnd_position) {
        uint32_t reply[5] = { gui_active_wid(win), 1 /* accepted */, 0, 0, win->xdnd_copy };
        win->dnd_source = d[0];
        win->dnd_seen = now_seconds();
        g_dnd_over = 1;
        x11_send_client(win, d[0], win->xdnd_status, reply);
    } else if (type && type == win->xdnd_leave) {
        win->dnd_source = 0;
        g_dnd_over = 0;
    } else if (type && type == win->xdnd_drop) {
        win->dnd_source = d[0];
        win->dnd_wid = gui_active_wid(win);
        g_dnd_over = 0;
        uint32_t req[6] = { 24 | (6u << 16), win->dnd_wid, win->xdnd_selection, win->xdnd_uri_list, win->xdnd_prop, d[2] }; /* ConvertSelection */
        x11_send(win->x11_fd, req, sizeof(req));
    } else if (win->atom_delete && d[0] == win->atom_delete) {
        input_push(5);
    }
}

static void x11_handle_event(GuiWindow *win, const uint8_t *ev) {
    uint8_t code = ev[0] & 0x7F;
    if (win->shm_event && code == win->shm_event) { /* ShmCompletion */
        win->shm_busy = 0;
        return;
    }
    g_input_seen = 1;
    if (code == 0) {              /* Error */
        fprintf(stderr, "X11 error %d on request %d.%d\n", ev[1], ev[10], *(const uint16_t *)&ev[8]);
    } else if (code == 4 || code == 6) { /* ButtonPress, MotionNotify */
        g_mouse_x = *(const int16_t *)&ev[24] / win->scale;
        g_mouse_y = *(const int16_t *)&ev[26] / win->scale;
        if (code == 4 && !handle_mouse_click(ev[1], g_mouse_x, g_mouse_y))
            x11_begin_move(win, *(const int16_t *)&ev[20], *(const int16_t *)&ev[22]);
        /* Dragging with the left button held: the state has Button1Mask */
        if (code == 6) handle_drag(*(const uint16_t *)&ev[28] & 0x100);
    } else if (code == 5) {       /* ButtonRelease */
        handle_release();
    } else if (code == 8) {       /* LeaveNotify */
        g_mouse_x = g_mouse_y = -1;
    } else if (code == 2) {
        uint16_t state = *(const uint16_t *)&ev[28];
        uint32_t sym = x11_keysym(win, ev[1], state);
        if ((state & 0x08) && sym == 0xFF52) sym = KEY_ALT_UP;
        else if ((state & 0x08) && sym == 0xFF54) sym = KEY_ALT_DOWN;
        if (sym) handle_key(sym);
    } else if (code == 12) {      /* Expose */
        win->obscured = 0;
        g_full_repaint = 1;
    } else if (code == 15) {      /* VisibilityNotify */
        uint32_t w = *(const uint32_t *)&ev[4];
        if (w == gui_active_wid(win)) {
            int was = win->obscured;
            win->obscured = (ev[8] == 2); /* VisibilityFullyObscured */
            if (was && !win->obscured) g_full_repaint = 1;
        }
    } else if (code == 18) {      /* UnmapNotify */
        uint32_t w = *(const uint32_t *)&ev[8];
        if (w == gui_active_wid(win)) win->obscured = 1;
    } else if (code == 19) {      /* MapNotify */
        uint32_t w = *(const uint32_t *)&ev[8];
        if (w == gui_active_wid(win)) { win->obscured = 0; g_full_repaint = 1; }
    } else if (code == 31) {      /* SelectionNotify: the dropped data, as promised */
        if (*(const uint32_t *)&ev[20] == win->xdnd_prop) win->dnd_fetch = 1;
        else x11_dnd_finish(win, 0);
    } else if (code == 33) {
        x11_handle_client_message(win, ev);
    } else if (code == 34) {      /* MappingNotify: the keyboard layout changed */
        win->keymap_dirty = 1;
    }
}

/* Send a request and wait for its 32-byte reply, handling any events queued ahead of it */
static int x11_roundtrip(GuiWindow *win, const void *req, size_t len, uint8_t rep[32]) {
    if (!x11_send(win->x11_fd, req, len)) return 0;
    for (;;) {
        while (win->inlen >= 32) {
            uint8_t type = win->inbuf[0];
            if (type == 1) memcpy(rep, win->inbuf, 32);
            else           x11_handle_event(win, win->inbuf);
            memmove(win->inbuf, win->inbuf + 32, (size_t)win->inlen - 32);
            win->inlen -= 32;
            if (type <= 1) return type == 1; /* reply, or the request's error */
        }
        ssize_t r = recv(win->x11_fd, win->inbuf + win->inlen, sizeof(win->inbuf) - (size_t)win->inlen, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return 0;
        win->inlen += (int)r;
    }
}

/* Like x11_roundtrip, for a reply longer than 32 bytes: *body gets a malloc'd copy of
 * what follows the first 32, and *body_len its size */
static int x11_roundtrip_long(GuiWindow *win, const void *req, size_t len, uint8_t rep[32], uint8_t **body, size_t *body_len) {
    *body = NULL;
    *body_len = 0;
    if (!x11_send(win->x11_fd, req, len)) return 0;
    for (;;) {
        while (win->inlen >= 32) {
            uint8_t type = win->inbuf[0];
            if (type == 1) {
                memcpy(rep, win->inbuf, 32);
                size_t extra = (size_t)(*(uint32_t *)&rep[4]) * 4, have = (size_t)win->inlen - 32;
                if (have > extra) have = extra;
                uint8_t *b = (uint8_t *)malloc(extra + 1);
                if (!b) return 0;
                memcpy(b, win->inbuf + 32, have);
                memmove(win->inbuf, win->inbuf + 32 + have, (size_t)win->inlen - 32 - have);
                win->inlen -= (int)(32 + have);
                if (have < extra && !x11_recv_all(win->x11_fd, b + have, extra - have)) { free(b); return 0; }
                b[extra] = '\0';
                *body = b;
                *body_len = extra;
                return 1;
            }
            x11_handle_event(win, win->inbuf);
            memmove(win->inbuf, win->inbuf + 32, (size_t)win->inlen - 32);
            win->inlen -= 32;
            if (type == 0) return 0;
        }
        ssize_t r = recv(win->x11_fd, win->inbuf + win->inlen, sizeof(win->inbuf) - (size_t)win->inlen, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return 0;
        win->inlen += (int)r;
    }
}

/* Keys are read through the server's keyboard mapping, so shortcuts follow the
 * symbols printed on the keys rather than their positions */
static void x11_load_keymap(GuiWindow *win) {
    win->keymap_dirty = 0;
    int count = win->max_keycode - win->min_keycode + 1;
    if (count <= 0) return;
    uint32_t req[2] = { 101 | (2u << 16), (uint32_t)win->min_keycode | ((uint32_t)count << 8) }; /* GetKeyboardMapping */
    uint8_t rep[32], *body;
    size_t len;
    if (!x11_roundtrip_long(win, req, sizeof(req), rep, &body, &len)) return;
    if (rep[1] > 0 && len >= (size_t)rep[1] * (size_t)count * 4) {
        free(win->keymap);
        win->keymap = (uint32_t *)body;
        win->syms_per_key = rep[1];
    } else {
        free(body);
    }
}

void gui_sync(GuiWindow *win) {
    if (win->mode == 1 && win->x11_fd >= 0 && win->keymap_dirty) x11_load_keymap(win);
}

/* MIT-SHM: frames go through memory shared with the server instead of through the
 * socket. Anything going wrong (a remote server, say) just leaves it off. */
static void x11_shm_setup(GuiWindow *win) {
    uint8_t rep[32];
    if (!x11_named_request(win->x11_fd, 98, "MIT-SHM", rep) || !rep[8]) return;
    int id = shmget(IPC_PRIVATE, sizeof(g_fb) * (size_t)win->scale * (size_t)win->scale, IPC_CREAT | 0600);
    if (id < 0) return;
    void *mem = shmat(id, NULL, 0);
    if (mem == (void *)-1) { shmctl(id, IPC_RMID, NULL); return; }
    win->shm_opcode = rep[9];
    win->shm_event = rep[10];
    win->shm_seg = win->res_base | 5;
    uint32_t attach[4] = { (uint32_t)win->shm_opcode | (1u << 8) | (4u << 16), win->shm_seg, (uint32_t)id, 1 /* read only */ };
    uint32_t sync[1] = { 43 | (1u << 16) }; /* GetInputFocus: its reply follows any error from the attach */
    int ok = x11_send(win->x11_fd, attach, sizeof(attach)) && x11_roundtrip(win, sync, sizeof(sync), rep);
    if (!ok) x11_roundtrip(win, sync, 0, rep); /* the error came first: the reply is still on its way */
    shmctl(id, IPC_RMID, NULL); /* goes away by itself once both sides detach, even after a crash */
    if (ok) {
        win->shm_mem = (uint32_t *)mem;
        win->shm_on = 1;
    } else {
        shmdt(mem);
        win->shm_event = 0;
    }
}

static void x11_after_connect(GuiWindow *win) {
    x11_shm_setup(win);
    x11_load_keymap(win);
}

/* Fetch the data of a drop, once it has arrived: a malloc'd newline-separated list
 * of the local paths, or NULL. Never called from inside event handling, as reading
 * the long reply moves the event buffer. */
char *x11_dnd_fetch(GuiWindow *win) {
    if (!win->dnd_fetch) return NULL;
    win->dnd_fetch = 0;
    uint32_t wid = win->dnd_wid ? win->dnd_wid : gui_active_wid(win);
    uint32_t req[6] = { 20 | (1u << 8) | (6u << 16), wid, win->xdnd_prop, 0 /* any type */, 0, 1u << 22 }; /* GetProperty, delete */
    uint8_t rep[32], *body;
    size_t len;
    char *list = NULL;
    if (x11_roundtrip_long(win, req, sizeof(req), rep, &body, &len)) {
        size_t bytes = *(uint32_t *)&rep[16];
        if (rep[1] == 8 && bytes <= len && (list = (char *)malloc(bytes + 1))) {
            /* text/uri-list: one URL per line, CRLF, comments start with '#' */
            size_t n = 0;
            for (size_t i = 0; i < bytes; ) {
                size_t e = i;
                while (e < bytes && body[e] != '\r' && body[e] != '\n') e++;
                char path[1024];
                if (e > i && body[i] != '#' && url_to_path((const char *)body + i, e - i, path, sizeof(path)) && n + strlen(path) + 2 <= bytes + 1) {
                    memcpy(list + n, path, strlen(path));
                    n += strlen(path);
                    list[n++] = '\n';
                }
                i = e;
                while (i < bytes && (body[i] == '\r' || body[i] == '\n')) i++;
            }
            list[n] = '\0';
            if (!n) { free(list); list = NULL; }
        }
        free(body);
    }
    x11_dnd_finish(win, list != NULL);
    return list;
}

/* Minimize: swap the full player for a slim bar at the top of the screen, kept
 * above other windows and on every desktop; restore puts the player back where
 * it was. Both are plain windows, so each keeps its own size and shape. */
void gui_set_bar(GuiWindow *win, int on) {
    if (win->mode == 2) { wl_set_bar(win->wl, on); return; }
    if (win->mode != 1 || on == g_bar_mode) return;
    int fd = win->x11_fd, s = win->scale;
    g_mouse_x = g_mouse_y = -1;
    if (on) {
        if (!win->mapped) {
            x11_apply_shape(win);
            win->mapped = 1;
        }
        uint32_t tc[4] = { 40 | (4 << 16), win->wid, win->root, 0 }; /* TranslateCoordinates to the root */
        uint8_t rep[32];
        if (x11_roundtrip(win, tc, sizeof(tc), rep)) {
            win->main_x = *(int16_t *)&rep[12];
            win->main_y = *(int16_t *)&rep[14];
            g_win_x = win->main_x;
            g_win_y = win->main_y;
            g_win_pos_valid = 1;
        }
        /* Centred over the player, at the top of its monitor (the whole desktop without RandR) */
        int left = 0, top = 0, right = win->screen_w;
        int cx = win->main_x + GUI_W * s / 2, cy = win->main_y + GUI_H * s / 2;
        for (int m = 0; m < win->n_mon; m++) {
            const int16_t *r = win->mon[m];
            if (cx >= r[0] && cx < r[0] + (uint16_t)r[2] && cy >= r[1] && cy < r[1] + (uint16_t)r[3]) {
                left = r[0];
                top = r[1];
                right = r[0] + (uint16_t)r[2];
            }
        }
        int x = win->main_x + (PANEL_X + (PANEL_W - BAR_W) / 2) * s;
        if (x > right - BAR_W * s) x = right - BAR_W * s;
        if (x < left) x = left;
        uint32_t move[5] = { 12 | (5 << 16), win->bar_wid, 0x3 /* x, y */, (uint32_t)x, (uint32_t)top }; /* ConfigureWindow */
        x11_send(fd, move, sizeof(move));
        x11_size_hints(win, win->bar_wid, BAR_W * s, BAR_H * s, x, top, 1);
        uint32_t state[2] = { win->atom_above, win->atom_sticky };
        if (win->atom_state) x11_set_property(win, win->bar_wid, win->atom_state, 4 /* ATOM */, 32, state, 2);
        uint32_t unmap[2] = { 10 | (2 << 16), win->wid }, map[2] = { 8 | (2 << 16), win->bar_wid };
        x11_send(fd, unmap, sizeof(unmap));
        x11_send(fd, map, sizeof(map));
    } else {
        uint32_t unmap[2] = { 10 | (2 << 16), win->bar_wid }, map[2] = { 8 | (2 << 16), win->wid };
        uint32_t move[5] = { 12 | (5 << 16), win->wid, 0x3, (uint32_t)win->main_x, (uint32_t)win->main_y };
        x11_send(fd, unmap, sizeof(unmap));
        x11_send(fd, move, sizeof(move));
        x11_size_hints(win, win->wid, GUI_W * s, GUI_H * s, win->main_x, win->main_y, 1);
        x11_send(fd, map, sizeof(map));
    }
    g_bar_mode = on;
    win->obscured = 0;
    g_full_repaint = 1;
}

void gui_save_pos(GuiWindow *win) {
    if (win->mode != 1 || win->x11_fd < 0) return;
    if (!g_bar_mode && win->mapped) {
        uint32_t tc[4] = { 40 | (4 << 16), win->wid, win->root, 0 };
        uint8_t rep[32];
        if (x11_roundtrip(win, tc, sizeof(tc), rep)) {
            win->main_x = *(int16_t *)&rep[12];
            win->main_y = *(int16_t *)&rep[14];
        }
    }
    g_win_x = win->main_x;
    g_win_y = win->main_y;
    g_win_pos_valid = 1;
}

int gui_is_visible(const GuiWindow *win) {
    if (win->mode != 1) return 1;
    return !win->mapped || !win->obscured;
}

/* The rectangles of the window that changed since the last frame: a 64 x 16 grid,
 * with neighbouring cells in a row joined. Only those go to the server, so a still
 * window costs nothing and the compositor redraws no more than it must. */
#define PRESENT_CELL_W 64
#define PRESENT_CELL_H 16
static uint32_t g_shown[GUI_W * GUI_H];

/* One row of w drawn pixels, each made s wide, written s times down from dst
 * (stride: pixels from one row of dst to the next) */
static void scale_row(const uint32_t *src, int w, int s, uint32_t *dst, size_t stride) {
    for (int i = 0; i < w; i++)
        for (int k = 0; k < s; k++) dst[i * s + k] = src[i];
    for (int k = 1; k < s; k++) memcpy(dst + (size_t)k * stride, dst, (size_t)w * (size_t)s * 4);
}

static void gui_present_rect(GuiWindow *win, int x, int y, int w, int h, int last) {
    const int s = win->scale;
    const size_t stride = (size_t)GUI_W * (size_t)s;   /* of the scaled frame in shared memory */
    for (int r = 0; r < h; r++) {
        memcpy(&g_shown[(y + r) * GUI_W + x], &g_fb[(y + r) * GUI_W + x], (size_t)w * 4);
        if (!win->shm_on) continue;
        if (s == 1) memcpy(&win->shm_mem[(y + r) * GUI_W + x], &g_fb[(y + r) * GUI_W + x], (size_t)w * 4);
        else scale_row(&g_fb[(y + r) * GUI_W + x], w, s, &win->shm_mem[(size_t)(y + r) * s * stride + (size_t)x * s], stride);
    }
    /* from here on, in window pixels */
    x *= s;
    y *= s;
    if (win->shm_on) {
        uint32_t req[10];
        req[0] = (uint32_t)win->shm_opcode | (3u << 8) | (10u << 16); /* ShmPutImage */
        req[1] = gui_active_wid(win);
        req[2] = win->gcid;
        req[3] = (uint32_t)(GUI_W * s) | ((uint32_t)(GUI_H * s) << 16);
        req[4] = (uint32_t)x | ((uint32_t)y << 16);
        req[5] = (uint32_t)(w * s) | ((uint32_t)(h * s) << 16);
        req[6] = (uint32_t)x | ((uint32_t)y << 16);
        req[7] = (uint32_t)win->depth | (2u << 8) | ((last ? 1u : 0u) << 16); /* ZPixmap; send a completion event */
        req[8] = win->shm_seg;
        req[9] = 0;
        if (!x11_send(win->x11_fd, req, sizeof(req))) input_push(5); /* lost the X server */
        return;
    }
    /* Through the socket: scaled, one drawn row (s window rows) per request, which
     * keeps each under the 65535-word limit */
    uint8_t hdr[24];
    hdr[0] = 72; hdr[1] = 2;  /* PutImage, ZPixmap */
    *(uint32_t *)&hdr[4]  = gui_active_wid(win);
    *(uint32_t *)&hdr[8]  = win->gcid;
    *(int16_t  *)&hdr[16] = (int16_t)x;
    hdr[20] = 0; hdr[21] = win->depth; hdr[22] = 0; hdr[23] = 0;
    int ok = 1;
    if (s == 1) {
        *(uint16_t *)&hdr[2]  = (uint16_t)(6 + w * h);
        *(uint16_t *)&hdr[12] = (uint16_t)w;
        *(uint16_t *)&hdr[14] = (uint16_t)h;
        *(int16_t  *)&hdr[18] = (int16_t)y;
        ok = x11_send(win->x11_fd, hdr, 24);
        for (int r = 0; ok && r < h; r++) ok = x11_send(win->x11_fd, &g_fb[(y + r) * GUI_W + x / s], (size_t)w * 4);
    } else {
        static uint32_t rows[GUI_W * 4 * 4];
        *(uint16_t *)&hdr[2]  = (uint16_t)(6 + w * s * s);
        *(uint16_t *)&hdr[12] = (uint16_t)(w * s);
        *(uint16_t *)&hdr[14] = (uint16_t)s;
        for (int r = 0; ok && r < h; r++) {
            scale_row(&g_fb[(y / s + r) * GUI_W + x / s], w, s, rows, (size_t)w * s);
            *(int16_t *)&hdr[18] = (int16_t)(y + r * s);
            ok = x11_send(win->x11_fd, hdr, 24) && x11_send(win->x11_fd, rows, (size_t)w * s * s * 4);
        }
    }
    if (!ok) input_push(5); /* lost the X server */
}

void gui_present(GuiWindow *win) {
    if (win->mode == 2) { wl_present(win->wl); return; }
    if (win->mode == 1) {
        if (!win->mapped) {
            x11_apply_shape(win);
            uint32_t map[2] = { 8 | (2 << 16), win->wid };
            x11_send(win->x11_fd, map, sizeof(map));
            win->mapped = 1;
            g_full_repaint = 1;
        }
        /* The server still reading the last frame (it is slow, or hidden): skip this one.
         * Never wait on it for long, in case the completion event got lost. */
        if (win->shm_on && win->shm_busy && now_seconds() - win->shm_sent < 0.5) return;
        win->shm_busy = 0;

        int rows = g_bar_mode ? BAR_H : GUI_H, cols = g_bar_mode ? BAR_W : GUI_W;
        static struct { int16_t x, y, w, h; } rects[(GUI_W / PRESENT_CELL_W + 1) * (GUI_H / PRESENT_CELL_H + 1)];
        int n_rects = 0;
        for (int cy = 0; cy < rows; cy += PRESENT_CELL_H) {
            int ch = (rows - cy < PRESENT_CELL_H) ? rows - cy : PRESENT_CELL_H, run_x = -1;
            for (int cx = 0; ; cx += PRESENT_CELL_W) {
                int dirty = 0;
                if (cx < cols) {
                    int cw = (cols - cx < PRESENT_CELL_W) ? cols - cx : PRESENT_CELL_W;
                    dirty = g_full_repaint;
                    for (int r = 0; !dirty && r < ch; r++)
                        dirty = memcmp(&g_fb[(cy + r) * GUI_W + cx], &g_shown[(cy + r) * GUI_W + cx], (size_t)cw * 4) != 0;
                }
                if (dirty && run_x < 0) run_x = cx;
                if (!dirty && run_x >= 0) {
                    int end = (cx < cols) ? cx : cols;
                    rects[n_rects].x = (int16_t)run_x;
                    rects[n_rects].y = (int16_t)cy;
                    rects[n_rects].w = (int16_t)(end - run_x);
                    rects[n_rects].h = (int16_t)ch;
                    n_rects++;
                    run_x = -1;
                }
                if (cx >= cols) break;
            }
        }
        g_full_repaint = 0;
        for (int i = 0; i < n_rects; i++)
            gui_present_rect(win, rects[i].x, rects[i].y, rects[i].w, rects[i].h, i == n_rects - 1);
        if (n_rects && win->shm_on) {
            win->shm_busy = 1;
            win->shm_sent = now_seconds();
        }
    } else if (win->mode == 3) {
        static char last_tui[8192];
        if (g_tui_buf[0] && strcmp(g_tui_buf, last_tui) != 0) {
            size_t len = strlen(g_tui_buf);
            fwrite(g_tui_buf, 1, len, stdout);
            fflush(stdout);
            if (len < sizeof(last_tui)) memcpy(last_tui, g_tui_buf, len + 1);
            else last_tui[0] = '\0';
        }
    }
}

/* What the main loop waits on for input; -1 when there is nothing to wait for */
int gui_fd(const GuiWindow *win) {
    if (win->mode == 1) return win->x11_fd;
    if (win->mode == 2) return wl_fd(win->wl);
    if (win->mode == 3 && !win->stdin_eof) return STDIN_FILENO;
    return -1;
}

void gui_poll(GuiWindow *win) {
    if (win->mode == 2) { wl_poll(win->wl); return; }
    if (win->mode == 1) {
        if (win->x11_fd < 0) return;
        for (;;) {
            ssize_t r = recv(win->x11_fd, win->inbuf + win->inlen,
                             sizeof(win->inbuf) - (size_t)win->inlen, MSG_DONTWAIT);
            if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                close(win->x11_fd);
                win->x11_fd = -1;
                input_push(5);
                break;
            }
            if (r < 0) {
                if (errno == EINTR) continue;
                break;
            }
            win->inlen += (int)r;
            int off = 0;
            for (; off + 32 <= win->inlen; off += 32) x11_handle_event(win, win->inbuf + off);
            memmove(win->inbuf, win->inbuf + off, (size_t)(win->inlen - off));
            win->inlen -= off;
        }
        if (g_dnd_over && now_seconds() - win->dnd_seen > 2.0) {
            g_dnd_over = 0;
            win->dnd_source = 0;
        }
    } else if (win->mode == 3) {
        char ch;
        ssize_t r;
        while ((r = read(STDIN_FILENO, &ch, 1)) == 1) {
            g_input_seen = 1;
            if (ch == '\033') {
                char seq[2];
                if (read(STDIN_FILENO, &seq[0], 1) == 1 && seq[0] == '[' && read(STDIN_FILENO, &seq[1], 1) == 1) {
                    if (seq[1] == 'A') set_volume(g_volume + 5);      /* Up */
                    else if (seq[1] == 'B') set_volume(g_volume - 5); /* Down */
                    else if (seq[1] == 'C') input_push(4);            /* Right */
                    else if (seq[1] == 'D') input_push(3);            /* Left */
                }
                continue;
            }
            if (ch == ' ') input_push(ACT_PLAY_PAUSE);
            else if (ch == 'o' || ch == 'O') input_push(ACT_OPEN_FILE);
            else if (ch == 'a' || ch == 'A') input_push(ACT_SEEK_BACK);
            else if (ch == 'd' || ch == 'D') input_push(ACT_SEEK_FWD);
            else if (ch == 'p' || ch == 'P') input_push(ACT_PREV);
            else if (ch == 'n' || ch == 'N') input_push(ACT_NEXT);
            else if (ch == '+' || ch == '=') set_volume(g_volume + 5);
            else if (ch == '-') set_volume(g_volume - 5);
            else if (ch == 'v' || ch == 'V') toggle_mute();
            else if (ch == 'w' || ch == 'W') input_push(ACT_VIZ_MODE);
            else if (ch == 'l' || ch == 'L') input_push(ACT_TOGGLE_PL);
            else if (ch == 'g' || ch == 'G') input_push(ACT_REPLAYGAIN);
            else if (ch == 'r' || ch == 'R') cycle_repeat();
            else if (ch == 's' || ch == 'S') toggle_shuffle();
            else if (ch == 'z' || ch == 'Z') input_push(ACT_SLEEP);
            else if (ch == 'b' || ch == 'B') input_push(ACT_AB_LOOP);
            else if (ch == '[') input_push(ACT_SLOWER);
            else if (ch == ']') input_push(ACT_FASTER);
            else if (ch == 'x' || ch == 'X') input_push(ACT_XFADE);
            else if (ch == 'q' || ch == 'Q') input_push(ACT_QUIT);
        }
        if (r == 0) win->stdin_eof = 1;
    }
}
void gui_close(GuiWindow *win) {
    if (win->mode == 2 && win->wl) { wl_close(win->wl); win->wl = NULL; }
    if (win->mode == 1 && win->x11_fd >= 0) { close(win->x11_fd); win->x11_fd = -1; }
    if (win->mode == 3) {
        printf("\033[0m\033[?25h\n");
        fflush(stdout);
        if (win->orig_stdin_flags >= 0) fcntl(STDIN_FILENO, F_SETFL, win->orig_stdin_flags);
        if (win->have_term) tcsetattr(STDIN_FILENO, TCSANOW, &win->orig_term);
    }
    if (win->shm_mem) shmdt(win->shm_mem);
    free(win->keymap);
}
