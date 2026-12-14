/* Native Wayland backend: zero-dependency raw wire protocol over $WAYLAND_DISPLAY
 * Speaks wl_display, wl_registry, wl_compositor, wl_shm (+ double-buffered ARGB8888),
 * xdg_wm_base / xdg_surface / xdg_toplevel, wl_seat / wl_pointer / wl_keyboard,
 * and optional wp_viewporter + wp_fractional_scale_manager_v1 for crisp HiDPI scaling. */
#include "wayland.h"
#include "gui.h"
#include "input.h"
#include "x11.h"
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>

#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001u
#endif

struct WlState {
    int fd;
    uint32_t next_id;
    /* Bound global object IDs */
    uint32_t id_registry;
    uint32_t id_compositor;
    uint32_t compositor_ver;
    uint32_t id_shm;
    uint32_t id_xdg_base;
    uint32_t id_seat;
    uint32_t seat_ver;
    uint32_t id_viewporter;
    uint32_t id_frac_mgr;
    /* Surface & shell objects */
    uint32_t id_surface;
    uint32_t id_xdg_surface;
    uint32_t id_xdg_toplevel;
    uint32_t id_viewport;
    uint32_t id_frac_scale;
    /* Input objects */
    uint32_t id_pointer;
    uint32_t id_keyboard;
    /* Double-buffered wl_shm pool */
    uint32_t id_pool;
    uint32_t id_buf[2];
    int buf_busy[2];
    uint32_t *shm_mem;
    size_t shm_size;
    int buf_w, buf_h;          /* current buffer physical size */
    int logical_w, logical_h;  /* current surface logical size */
    int scale120;              /* fractional scale in 1/120ths (120 = 1.0x, 180 = 1.5x, 240 = 2.0x) */
    int int_scale;             /* integer buffer scale when fractional scaling is absent */
    int configured;
    int closed;
    int needs_realloc;
    /* Pointer / keyboard state */
    int ptr_left_held;
    uint32_t mod_shift, mod_caps, mod_ctrl, mod_alt;
    /* Sync callback tracking */
    uint32_t sync_id;
    int sync_done;
    /* Wire receive buffer */
    uint8_t inbuf[8192];
    size_t inlen;
};

/* ---- Low-level wire marshalling ---- */

static uint32_t wl_new_id(WlState *wl) {
    return ++wl->next_id;
}

static size_t wl_pad4(size_t n) {
    return (n + 3u) & ~3u;
}

static int wl_send_msg(WlState *wl, const uint32_t *words, size_t nwords, int send_fd) {
    if (wl->fd < 0) return 0;
    const uint8_t *p = (const uint8_t *)words;
    size_t total = nwords * 4u, sent = 0;
    while (sent < total) {
        struct iovec iov = { (void *)(p + sent), total - sent };
        struct msghdr msg;
        memset(&msg, 0, sizeof(msg));
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        union {
            char buf[CMSG_SPACE(sizeof(int))];
            struct cmsghdr align;
        } ctrl;
        if (send_fd >= 0 && sent == 0) {
            memset(ctrl.buf, 0, sizeof(ctrl.buf));
            msg.msg_control = ctrl.buf;
            msg.msg_controllen = sizeof(ctrl.buf);
            struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
            cm->cmsg_level = SOL_SOCKET;
            cm->cmsg_type = SCM_RIGHTS;
            cm->cmsg_len = CMSG_LEN(sizeof(int));
            memcpy(CMSG_DATA(cm), &send_fd, sizeof(int));
        }
        ssize_t w = sendmsg(wl->fd, &msg, MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd = { wl->fd, POLLOUT, 0 };
            if (poll(&pfd, 1, 500) <= 0) return 0;
            continue;
        }
        if (w <= 0) return 0;
        sent += (size_t)w;
    }
    return 1;
}

static int wl_send_u32(WlState *wl, uint32_t obj, uint16_t op, const uint32_t *args, size_t nargs) {
    uint32_t buf[16];
    if (nargs + 2 > 16) return 0;
    buf[0] = obj;
    buf[1] = (((uint32_t)(nargs + 2) * 4u) << 16) | op;
    for (size_t i = 0; i < nargs; i++) buf[2 + i] = args[i];
    return wl_send_msg(wl, buf, nargs + 2, -1);
}

static int wl_send_str(WlState *wl, uint32_t obj, uint16_t op, const char *s) {
    uint32_t slen = (uint32_t)strlen(s) + 1u;
    size_t padded = wl_pad4(slen);
    size_t nwords = 3u + padded / 4u;
    uint32_t buf[64];
    if (nwords > 64) return 0;
    memset(buf, 0, nwords * 4u);
    buf[0] = obj;
    buf[1] = (((uint32_t)nwords * 4u) << 16) | op;
    buf[2] = slen;
    memcpy(&buf[3], s, slen);
    return wl_send_msg(wl, buf, nwords, -1);
}

static int wl_registry_bind(WlState *wl, uint32_t name, const char *iface, uint32_t ver, uint32_t new_id) {
    uint32_t slen = (uint32_t)strlen(iface) + 1u;
    size_t padded = wl_pad4(slen);
    size_t nwords = 6u + padded / 4u;
    uint32_t buf[64];
    if (nwords > 64) return 0;
    memset(buf, 0, nwords * 4u);
    buf[0] = wl->id_registry;
    buf[1] = (((uint32_t)nwords * 4u) << 16) | 0u; /* wl_registry::bind */
    buf[2] = name;
    buf[3] = slen;
    memcpy(&buf[4], iface, slen);
    size_t tail = 4u + padded / 4u;
    buf[tail] = ver;
    buf[tail + 1] = new_id;
    return wl_send_msg(wl, buf, nwords, -1);
}

/* ---- Linux evdev keycode -> X11 keysym mapping (US QWERTY + nav + media keys) ---- */

static uint32_t evdev_to_keysym(uint32_t code, int shift, int caps, int alt) {
    if (code == 1) return 0xFF1B;   /* Esc */
    if (code == 14) return 0xFF08;  /* BackSpace */
    if (code == 28 || code == 96) return 0xFF0D; /* Enter / KP_Enter */
    if (code == 57) return ' ';
    if (code == 59) return 0xFFBE;  /* F1 */
    if (code == 102) return 0xFF50; /* Home */
    if (code == 103) return alt ? KEY_ALT_UP : 0xFF52;   /* Up */
    if (code == 104) return 0xFF55; /* PageUp */
    if (code == 105) return 0xFF51; /* Left */
    if (code == 106) return 0xFF53; /* Right */
    if (code == 107) return 0xFF57; /* End */
    if (code == 108) return alt ? KEY_ALT_DOWN : 0xFF54; /* Down */
    if (code == 109) return 0xFF56; /* PageDown */
    if (code == 111) return 0xFFFF; /* Delete */
    if (code == 74) return 0xFFAD;  /* KP_Subtract */
    if (code == 78) return 0xFFAB;  /* KP_Add */
    if (code == 164) return 0x1008FF14; /* XF86AudioPlay */
    if (code == 165) return 0x1008FF16; /* XF86AudioPrev */
    if (code == 163) return 0x1008FF17; /* XF86AudioNext */

    static const struct { uint8_t kc; char lo, hi; } MAP[] = {
        { 2,'1','!' }, { 3,'2','@' }, { 4,'3','#' }, { 5,'4','$' }, { 6,'5','%' },
        { 7,'6','^' }, { 8,'7','&' }, { 9,'8','*' }, { 10,'9','(' }, { 11,'0',')' },
        { 12,'-','_' }, { 13,'=','+' },
        { 16,'q','Q' }, { 17,'w','W' }, { 18,'e','E' }, { 19,'r','R' }, { 20,'t','T' },
        { 21,'y','Y' }, { 22,'u','U' }, { 23,'i','I' }, { 24,'o','O' }, { 25,'p','P' },
        { 26,'[','{' }, { 27,']','}' },
        { 30,'a','A' }, { 31,'s','S' }, { 32,'d','D' }, { 33,'f','F' }, { 34,'g','G' },
        { 35,'h','H' }, { 36,'j','J' }, { 37,'k','K' }, { 38,'l','L' },
        { 39,';',':' }, { 40,'\'','"' }, { 41,'`','~' }, { 43,'\\','|' },
        { 44,'z','Z' }, { 45,'x','X' }, { 46,'c','C' }, { 47,'v','V' }, { 48,'b','B' },
        { 49,'n','N' }, { 50,'m','M' }, { 51,',','<' }, { 52,'.','>' }, { 53,'/','?' },
    };
    for (size_t i = 0; i < sizeof(MAP) / sizeof(MAP[0]); i++) {
        if (MAP[i].kc != code) continue;
        int is_alpha = (MAP[i].lo >= 'a' && MAP[i].lo <= 'z');
        int upper = is_alpha ? (shift ^ caps) : shift;
        return (uint32_t)(uint8_t)(upper ? MAP[i].hi : MAP[i].lo);
    }
    return 0;
}

/* ---- Shared memory pool management ---- */

static int wl_create_shm_fd(size_t size) {
    int fd = -1;
#ifdef SYS_memfd_create
    fd = (int)syscall(SYS_memfd_create, "mp3_player_wl", MFD_CLOEXEC);
#endif
    if (fd < 0) {
        const char *rt = getenv("XDG_RUNTIME_DIR");
        char tmpl[256];
        snprintf(tmpl, sizeof(tmpl), "%s/mp3_player-wl-XXXXXX", (rt && rt[0] == '/') ? rt : "/tmp");
        fd = mkstemp(tmpl);
        if (fd >= 0) {
            fcntl(fd, F_SETFD, FD_CLOEXEC);
            unlink(tmpl);
        }
    }
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)size) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void wl_destroy_buffers(WlState *wl) {
    for (int i = 0; i < 2; i++) {
        if (wl->id_buf[i]) {
            wl_send_u32(wl, wl->id_buf[i], 0 /* destroy */, NULL, 0);
            wl->id_buf[i] = 0;
        }
        wl->buf_busy[i] = 0;
    }
    if (wl->id_pool) {
        wl_send_u32(wl, wl->id_pool, 1 /* destroy */, NULL, 0);
        wl->id_pool = 0;
    }
    if (wl->shm_mem && wl->shm_size > 0) {
        munmap(wl->shm_mem, wl->shm_size);
        wl->shm_mem = NULL;
        wl->shm_size = 0;
    }
    wl->buf_w = wl->buf_h = 0;
}

static int wl_alloc_buffers(WlState *wl, int log_w, int log_h) {
    wl_destroy_buffers(wl);
    int phys_w, phys_h;
    if (wl->id_viewport && wl->scale120 > 0) {
        phys_w = (log_w * wl->scale120 + 60) / 120;
        phys_h = (log_h * wl->scale120 + 60) / 120;
    } else {
        int s = wl->int_scale > 0 ? wl->int_scale : 1;
        phys_w = log_w * s;
        phys_h = log_h * s;
    }
    if (phys_w < 1) phys_w = 1;
    if (phys_h < 1) phys_h = 1;
    size_t stride = (size_t)phys_w * 4u;
    size_t one = stride * (size_t)phys_h;
    size_t total = one * 2u;

    int sfd = wl_create_shm_fd(total);
    if (sfd < 0) return 0;
    void *mem = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
    if (mem == MAP_FAILED) { close(sfd); return 0; }

    wl->id_pool = wl_new_id(wl);
    uint32_t pool_msg[4] = { wl->id_shm, (16u << 16) | 0u /* create_pool */, wl->id_pool, (uint32_t)total };
    int ok = wl_send_msg(wl, pool_msg, 4, sfd);
    close(sfd);
    if (!ok) {
        munmap(mem, total);
        wl->id_pool = 0;
        return 0;
    }
    for (int i = 0; i < 2; i++) {
        wl->id_buf[i] = wl_new_id(wl);
        uint32_t args[6] = {
            wl->id_buf[i],
            (uint32_t)(i ? one : 0u),
            (uint32_t)phys_w,
            (uint32_t)phys_h,
            (uint32_t)stride,
            0u /* WL_SHM_FORMAT_ARGB8888 */
        };
        if (!wl_send_u32(wl, wl->id_pool, 0 /* create_buffer */, args, 6)) {
            munmap(mem, total);
            return 0;
        }
        wl->buf_busy[i] = 0;
    }
    wl->shm_mem = (uint32_t *)mem;
    wl->shm_size = total;
    wl->buf_w = phys_w;
    wl->buf_h = phys_h;
    wl->logical_w = log_w;
    wl->logical_h = log_h;
    wl->needs_realloc = 0;

    if (wl->id_viewport && wl->scale120 > 0) {
        uint32_t dst[2] = { (uint32_t)log_w, (uint32_t)log_h };
        wl_send_u32(wl, wl->id_viewport, 2 /* set_destination */, dst, 2);
    } else if (wl->compositor_ver >= 3) {
        uint32_t sc = (uint32_t)(wl->int_scale > 0 ? wl->int_scale : 1);
        wl_send_u32(wl, wl->id_surface, 8 /* set_buffer_scale */, &sc, 1);
    }
    if (wl->id_xdg_surface) {
        uint32_t geom[4] = { 0, 0, (uint32_t)log_w, (uint32_t)log_h };
        wl_send_u32(wl, wl->id_xdg_surface, 3 /* set_window_geometry */, geom, 4);
    }
    return 1;
}

/* ---- Event dispatch ---- */

static void wl_dispatch_event(WlState *wl, uint32_t obj, uint16_t op, const uint32_t *payload, size_t nwords) {
    if (obj == 1) { /* wl_display */
        if (op == 0) { /* error */
            wl->closed = 1;
        }
        return;
    }
    if (obj == wl->sync_id && op == 0) { /* wl_callback::done */
        wl->sync_done = 1;
        return;
    }
    if (obj == wl->id_registry && op == 0 && nwords >= 3) { /* wl_registry::global */
        uint32_t name = payload[0];
        uint32_t slen = payload[1];
        size_t pwords = wl_pad4(slen) / 4u;
        if (2u + pwords >= nwords || slen == 0 || slen > 128) return;
        char iface[129];
        memcpy(iface, &payload[2], slen);
        iface[slen - 1] = '\0';
        uint32_t ver = payload[2u + pwords];

        if (!strcmp(iface, "wl_compositor") && !wl->id_compositor) {
            wl->compositor_ver = ver < 4 ? ver : 4;
            wl->id_compositor = wl_new_id(wl);
            wl_registry_bind(wl, name, iface, wl->compositor_ver, wl->id_compositor);
        } else if (!strcmp(iface, "wl_shm") && !wl->id_shm) {
            wl->id_shm = wl_new_id(wl);
            wl_registry_bind(wl, name, iface, 1, wl->id_shm);
        } else if (!strcmp(iface, "xdg_wm_base") && !wl->id_xdg_base) {
            wl->id_xdg_base = wl_new_id(wl);
            wl_registry_bind(wl, name, iface, ver < 2 ? ver : 2, wl->id_xdg_base);
        } else if (!strcmp(iface, "wl_seat") && !wl->id_seat) {
            wl->seat_ver = ver < 5 ? ver : 5;
            wl->id_seat = wl_new_id(wl);
            wl_registry_bind(wl, name, iface, wl->seat_ver, wl->id_seat);
        } else if (!strcmp(iface, "wp_viewporter") && !wl->id_viewporter) {
            wl->id_viewporter = wl_new_id(wl);
            wl_registry_bind(wl, name, iface, 1, wl->id_viewporter);
        } else if (!strcmp(iface, "wp_fractional_scale_manager_v1") && !wl->id_frac_mgr) {
            wl->id_frac_mgr = wl_new_id(wl);
            wl_registry_bind(wl, name, iface, 1, wl->id_frac_mgr);
        }
        return;
    }
    if (obj == wl->id_xdg_base && op == 0 && nwords >= 1) { /* xdg_wm_base::ping */
        wl_send_u32(wl, wl->id_xdg_base, 3 /* pong */, &payload[0], 1);
        return;
    }
    if (obj == wl->id_xdg_surface && op == 0 && nwords >= 1) { /* xdg_surface::configure */
        wl_send_u32(wl, wl->id_xdg_surface, 4 /* ack_configure */, &payload[0], 1);
        wl->configured = 1;
        g_input_seen = 1;
        return;
    }
    if (obj == wl->id_xdg_toplevel && op == 1) { /* xdg_toplevel::close */
        wl->closed = 1;
        input_push(ACT_QUIT);
        g_input_seen = 1;
        return;
    }
    if (obj == wl->id_surface && op == 2 && nwords >= 1) { /* preferred_buffer_scale */
        int sc = (int)payload[0];
        if (sc >= 1 && sc <= 4 && sc != wl->int_scale) {
            wl->int_scale = sc;
            wl->needs_realloc = 1;
            g_input_seen = 1;
        }
        return;
    }
    if (obj == wl->id_frac_scale && op == 0 && nwords >= 1) { /* preferred_scale (1/120ths) */
        int sc = (int)payload[0];
        if (sc >= 60 && sc <= 480 && sc != wl->scale120) {
            wl->scale120 = sc;
            wl->needs_realloc = 1;
            g_input_seen = 1;
        }
        return;
    }
    for (int i = 0; i < 2; i++) {
        if (obj == wl->id_buf[i] && op == 0) { /* wl_buffer::release */
            wl->buf_busy[i] = 0;
            return;
        }
    }
    if (obj == wl->id_seat && op == 0 && nwords >= 1) { /* wl_seat::capabilities */
        uint32_t caps = payload[0];
        if ((caps & 1u) && !wl->id_pointer) {
            wl->id_pointer = wl_new_id(wl);
            wl_send_u32(wl, wl->id_seat, 0 /* get_pointer */, &wl->id_pointer, 1);
        }
        if ((caps & 2u) && !wl->id_keyboard) {
            wl->id_keyboard = wl_new_id(wl);
            wl_send_u32(wl, wl->id_seat, 1 /* get_keyboard */, &wl->id_keyboard, 1);
        }
        return;
    }
    if (obj == wl->id_pointer) {
        if (op == 0 && nwords >= 4) { /* enter(serial, surface, sx, sy) */
            g_mouse_x = ((int32_t)payload[2]) / 256;
            g_mouse_y = ((int32_t)payload[3]) / 256;
            g_input_seen = 1;
        } else if (op == 1) { /* leave */
            g_mouse_x = g_mouse_y = -1;
            wl->ptr_left_held = 0;
            g_input_seen = 1;
        } else if (op == 2 && nwords >= 3) { /* motion(time, sx, sy) */
            g_mouse_x = ((int32_t)payload[1]) / 256;
            g_mouse_y = ((int32_t)payload[2]) / 256;
            handle_drag(wl->ptr_left_held);
            g_input_seen = 1;
        } else if (op == 3 && nwords >= 4) { /* button(serial, time, btn, state) */
            uint32_t serial = payload[0], ev_btn = payload[2], state = payload[3];
            int btn = (ev_btn == 0x110u) ? 1 : (ev_btn == 0x112u) ? 2 : (ev_btn == 0x111u) ? 3 : 0;
            if (btn == 1) wl->ptr_left_held = (state == 1u);
            if (btn && state == 1u) {
                if (!handle_mouse_click(btn, g_mouse_x, g_mouse_y) && btn == 1 && wl->id_xdg_toplevel && wl->id_seat) {
                    uint32_t mv[2] = { wl->id_seat, serial };
                    wl_send_u32(wl, wl->id_xdg_toplevel, 5 /* xdg_toplevel::move */, mv, 2);
                }
            } else if (btn && state == 0u) {
                handle_release();
            }
            g_input_seen = 1;
        } else if (op == 4 && nwords >= 3) { /* axis(time, axis, value) */
            if (payload[1] == 0u) { /* vertical scroll */
                int32_t v = (int32_t)payload[2];
                if (v < 0) handle_mouse_click(4, g_mouse_x, g_mouse_y);
                else if (v > 0) handle_mouse_click(5, g_mouse_x, g_mouse_y);
                g_input_seen = 1;
            }
        }
        return;
    }
    if (obj == wl->id_keyboard) {
        if (op == 3 && nwords >= 4) { /* key(serial, time, key, state) */
            if (payload[3] == 1u) { /* pressed */
                uint32_t sym = evdev_to_keysym(payload[2], (int)wl->mod_shift, (int)wl->mod_caps, (int)wl->mod_alt);
                if (sym) {
                    handle_key(sym);
                    g_input_seen = 1;
                }
            }
        } else if (op == 4 && nwords >= 5) { /* modifiers */
            uint32_t dep = payload[1], locked = payload[3];
            wl->mod_shift = (dep & 1u) != 0;
            wl->mod_caps  = (locked & 2u) != 0;
            wl->mod_ctrl  = (dep & 4u) != 0;
            wl->mod_alt   = (dep & 8u) != 0;
        }
        return;
    }
}

/* Read available Wayland events (draining & closing any SCM_RIGHTS fds we receive) */
static int wl_recv_events(WlState *wl, int nonblock) {
    if (wl->fd < 0) return 0;
    for (;;) {
        if (wl->inlen >= sizeof(wl->inbuf)) break;
        struct iovec iov = { wl->inbuf + wl->inlen, sizeof(wl->inbuf) - wl->inlen };
        union {
            char buf[CMSG_SPACE(sizeof(int) * 8)];
            struct cmsghdr align;
        } ctrl;
        struct msghdr msg;
        memset(&msg, 0, sizeof(msg));
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = ctrl.buf;
        msg.msg_controllen = sizeof(ctrl.buf);

        ssize_t r = recvmsg(wl->fd, &msg, nonblock ? (MSG_DONTWAIT | MSG_CMSG_CLOEXEC) : MSG_CMSG_CLOEXEC);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        if (r <= 0) {
            wl->closed = 1;
            return 0;
        }
        /* Always close any received fds (e.g. wl_keyboard::keymap) so we never leak descriptors */
        for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm; cm = CMSG_NXTHDR(&msg, cm)) {
            if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
                size_t nfds = (cm->cmsg_len - CMSG_LEN(0)) / sizeof(int);
                int fds[8];
                if (nfds > 8) nfds = 8;
                memcpy(fds, CMSG_DATA(cm), nfds * sizeof(int));
                for (size_t i = 0; i < nfds; i++) if (fds[i] >= 0) close(fds[i]);
            }
        }
        wl->inlen += (size_t)r;

        size_t off = 0;
        while (off + 8u <= wl->inlen) {
            uint32_t obj, hdr;
            memcpy(&obj, wl->inbuf + off, 4);
            memcpy(&hdr, wl->inbuf + off + 4, 4);
            uint16_t size = (uint16_t)(hdr >> 16);
            uint16_t op = (uint16_t)(hdr & 0xFFFFu);
            if (size < 8u || (size & 3u) != 0) { wl->closed = 1; return 0; }
            if (off + size > wl->inlen) break;
            uint32_t payload[256];
            size_t nwords = (size - 8u) / 4u;
            if (nwords <= 256) {
                if (nwords > 0) memcpy(payload, wl->inbuf + off + 8u, nwords * 4u);
                wl_dispatch_event(wl, obj, op, payload, nwords);
            }
            off += size;
        }
        if (off > 0) {
            memmove(wl->inbuf, wl->inbuf + off, wl->inlen - off);
            wl->inlen -= off;
        }
        if (!nonblock) break;
    }
    return !wl->closed;
}

static int wl_roundtrip(WlState *wl) {
    wl->sync_id = wl_new_id(wl);
    wl->sync_done = 0;
    if (!wl_send_u32(wl, 1 /* wl_display */, 0 /* sync */, &wl->sync_id, 1)) return 0;
    double deadline = now_seconds() + 2.0;
    while (!wl->sync_done && !wl->closed) {
        double rem = deadline - now_seconds();
        if (rem <= 0.0) return 0;
        struct pollfd pfd = { wl->fd, POLLIN, 0 };
        int pr = poll(&pfd, 1, (int)(rem * 1000.0) + 1);
        if (pr <= 0) return 0;
        if (!wl_recv_events(wl, 0)) return 0;
    }
    return wl->sync_done && !wl->closed;
}

/* ---- Public API ---- */

int wl_init_fd(WlState **out, int fd) {
    *out = NULL;
    if (fd < 0) return 0;
    WlState *wl = (WlState *)calloc(1, sizeof(WlState));
    if (!wl) { close(fd); return 0; }
    wl->fd = fd;
    wl->next_id = 1; /* id 1 is wl_display */
    wl->int_scale = 1;
    wl->scale120 = 120;

    wl->id_registry = wl_new_id(wl);
    if (!wl_send_u32(wl, 1, 1 /* get_registry */, &wl->id_registry, 1) || !wl_roundtrip(wl)) {
        wl_close(wl);
        return 0;
    }
    if (!wl->id_compositor || !wl->id_shm || !wl->id_xdg_base) {
        wl_close(wl);
        return 0;
    }

    wl->id_surface = wl_new_id(wl);
    wl_send_u32(wl, wl->id_compositor, 0 /* create_surface */, &wl->id_surface, 1);

    wl->id_xdg_surface = wl_new_id(wl);
    uint32_t xs_args[2] = { wl->id_xdg_surface, wl->id_surface };
    wl_send_u32(wl, wl->id_xdg_base, 2 /* get_xdg_surface */, xs_args, 2);

    wl->id_xdg_toplevel = wl_new_id(wl);
    wl_send_u32(wl, wl->id_xdg_surface, 1 /* get_toplevel */, &wl->id_xdg_toplevel, 1);

    wl_send_str(wl, wl->id_xdg_toplevel, 2 /* set_title */, "MP3 Player");
    wl_send_str(wl, wl->id_xdg_toplevel, 3 /* set_app_id */, "mp3_player");

    if (wl->id_viewporter && wl->id_frac_mgr) {
        wl->id_viewport = wl_new_id(wl);
        uint32_t vp[2] = { wl->id_viewport, wl->id_surface };
        wl_send_u32(wl, wl->id_viewporter, 1 /* get_viewport */, vp, 2);

        wl->id_frac_scale = wl_new_id(wl);
        uint32_t fs[2] = { wl->id_frac_scale, wl->id_surface };
        wl_send_u32(wl, wl->id_frac_mgr, 1 /* get_fractional_scale */, fs, 2);
    }

    /* Empty commit prompts the compositor to send xdg_surface::configure */
    wl_send_u32(wl, wl->id_surface, 6 /* commit */, NULL, 0);
    if (!wl_roundtrip(wl)) {
        wl_close(wl);
        return 0;
    }

    if (!wl_alloc_buffers(wl, GUI_W, GUI_H)) {
        wl_close(wl);
        return 0;
    }
    *out = wl;
    return 1;
}

int wl_init(WlState **out) {
    *out = NULL;
    const char *disp = getenv("WAYLAND_DISPLAY");
    if (!disp || !disp[0]) return 0;
    char spath[108];
    int n;
    if (disp[0] == '/') {
        n = snprintf(spath, sizeof(spath), "%s", disp);
    } else {
        const char *rt = getenv("XDG_RUNTIME_DIR");
        if (!rt || rt[0] != '/') return 0;
        n = snprintf(spath, sizeof(spath), "%s/%s", rt, disp);
    }
    if (n <= 0 || (size_t)n >= sizeof(spath)) return 0;

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 0;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", spath);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return 0;
    }
    return wl_init_fd(out, fd);
}

int wl_fd(const WlState *wl) {
    return (wl && !wl->closed) ? wl->fd : -1;
}

void wl_poll(WlState *wl) {
    if (!wl || wl->fd < 0) return;
    if (!wl_recv_events(wl, 1)) {
        input_push(ACT_QUIT);
        g_input_seen = 1;
    }
}

void wl_set_bar(WlState *wl, int on) {
    if (!wl || wl->closed) return;
    g_bar_mode = on;
    wl->needs_realloc = 1;
    g_input_seen = 1;
}

void wl_present(WlState *wl) {
    if (!wl || wl->closed || !wl->configured) return;
    int log_w = g_bar_mode ? BAR_W : GUI_W;
    int log_h = g_bar_mode ? BAR_H : GUI_H;
    if (wl->needs_realloc || wl->logical_w != log_w || wl->logical_h != log_h || !wl->shm_mem) {
        if (!wl_alloc_buffers(wl, log_w, log_h)) return;
    }
    int slot = (!wl->buf_busy[0]) ? 0 : (!wl->buf_busy[1]) ? 1 : 0;
    size_t one_px = (size_t)wl->buf_w * (size_t)wl->buf_h;
    uint32_t *dst = wl->shm_mem + (slot ? one_px : 0u);
    int pw = wl->buf_w, ph = wl->buf_h;

    for (int py = 0; py < ph; py++) {
        int sy = py * log_h / ph;
        const uint32_t *src_row = g_fb + (size_t)sy * GUI_W;
        const uint8_t *cov_row = g_cover + (size_t)sy * GUI_W;
        uint32_t *dst_row = dst + (size_t)py * (size_t)pw;
        for (int px = 0; px < pw; px++) {
            int sx = px * log_w / pw;
            dst_row[px] = cov_row[sx] ? (src_row[sx] | 0xFF000000u) : 0x00000000u;
        }
    }

    uint32_t att[3] = { wl->id_buf[slot], 0, 0 };
    wl_send_u32(wl, wl->id_surface, 1 /* attach */, att, 3);
    if (wl->compositor_ver >= 4) {
        uint32_t dmg[4] = { 0, 0, (uint32_t)pw, (uint32_t)ph };
        wl_send_u32(wl, wl->id_surface, 9 /* damage_buffer */, dmg, 4);
    } else {
        uint32_t dmg[4] = { 0, 0, (uint32_t)log_w, (uint32_t)log_h };
        wl_send_u32(wl, wl->id_surface, 2 /* damage */, dmg, 4);
    }
    wl_send_u32(wl, wl->id_surface, 6 /* commit */, NULL, 0);
    wl->buf_busy[slot] = 1;
}

void wl_close(WlState *wl) {
    if (!wl) return;
    if (wl->fd >= 0) {
        wl_destroy_buffers(wl);
        if (wl->id_frac_scale)   wl_send_u32(wl, wl->id_frac_scale, 0 /* destroy */, NULL, 0);
        if (wl->id_viewport)     wl_send_u32(wl, wl->id_viewport, 0 /* destroy */, NULL, 0);
        if (wl->id_xdg_toplevel) wl_send_u32(wl, wl->id_xdg_toplevel, 0 /* destroy */, NULL, 0);
        if (wl->id_xdg_surface)  wl_send_u32(wl, wl->id_xdg_surface, 0 /* destroy */, NULL, 0);
        if (wl->id_surface)      wl_send_u32(wl, wl->id_surface, 0 /* destroy */, NULL, 0);
        close(wl->fd);
        wl->fd = -1;
    } else if (wl->shm_mem && wl->shm_size > 0) {
        munmap(wl->shm_mem, wl->shm_size);
    }
    free(wl);
}

int wl_is_configured(const WlState *wl) { return wl ? wl->configured : 0; }
int wl_scale120(const WlState *wl)      { return wl ? wl->scale120 : 120; }
int wl_phys_width(const WlState *wl)    { return wl ? wl->buf_w : 0; }
int wl_phys_height(const WlState *wl)   { return wl ? wl->buf_h : 0; }
