/* Native Wayland wire protocol unit tests using a mock compositor over socketpair() */
#include "test.h"
#include "gui.h"
#include "input.h"
#include "wayland.h"
#include <pthread.h>
#include <sys/socket.h>

typedef struct {
    int fd;
    int got_compositor, got_shm, got_xdg, got_seat, got_vp, got_frac;
    int got_surface, got_xdg_surface, got_toplevel, got_pool, got_attach, got_commit;
    int got_ack, got_pong, got_move, got_title, got_viewport_dst;
    uint32_t id_registry, id_compositor, id_shm, id_xdg, id_seat, id_vp, id_frac_mgr;
    uint32_t id_surface, id_xdg_surface, id_toplevel, id_viewport, id_frac_scale;
    uint32_t id_pointer, id_keyboard, id_pool, id_buf[2];
    int n_bufs;
    int recv_shm_fd;
    int stop;
} MockCompositor;

static size_t pad4(size_t n) { return (n + 3u) & ~3u; }

static void srv_send(int fd, const uint32_t *w, size_t nw) {
    const uint8_t *p = (const uint8_t *)w;
    size_t len = nw * 4u, off = 0;
    while (off < len) {
        ssize_t r = send(fd, p + off, len - off, MSG_NOSIGNAL);
        if (r <= 0) break;
        off += (size_t)r;
    }
}

static void srv_send_u32(int fd, uint32_t obj, uint16_t op, const uint32_t *a, size_t na) {
    uint32_t buf[16];
    buf[0] = obj;
    buf[1] = (((uint32_t)(na + 2) * 4u) << 16) | op;
    for (size_t i = 0; i < na; i++) buf[2 + i] = a[i];
    srv_send(fd, buf, na + 2);
}

static void srv_send_global(int fd, uint32_t reg, uint32_t name, const char *iface, uint32_t ver) {
    uint32_t slen = (uint32_t)strlen(iface) + 1u;
    size_t pw = pad4(slen) / 4u;
    uint32_t buf[32];
    memset(buf, 0, sizeof(buf));
    size_t nw = 5u + pw;
    buf[0] = reg;
    buf[1] = (((uint32_t)nw * 4u) << 16) | 0u; /* global */
    buf[2] = name;
    buf[3] = slen;
    memcpy(&buf[4], iface, slen);
    buf[4u + pw] = ver;
    srv_send(fd, buf, nw);
}

static void *compositor_thread(void *arg) {
    MockCompositor *mc = (MockCompositor *)arg;
    uint8_t in[8192];
    size_t inlen = 0;
    int sent_configure = 0;

    while (!mc->stop) {
        struct pollfd pfd = { mc->fd, POLLIN, 0 };
        if (poll(&pfd, 1, 50) <= 0) continue;
        struct iovec iov = { in + inlen, sizeof(in) - inlen };
        union { char buf[CMSG_SPACE(sizeof(int) * 4)]; struct cmsghdr align; } ctrl;
        struct msghdr msg;
        memset(&msg, 0, sizeof(msg));
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = ctrl.buf;
        msg.msg_controllen = sizeof(ctrl.buf);
        ssize_t r = recvmsg(mc->fd, &msg, 0);
        if (r <= 0) break;
        for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm; cm = CMSG_NXTHDR(&msg, cm)) {
            if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
                int sfd = -1;
                memcpy(&sfd, CMSG_DATA(cm), sizeof(int));
                if (sfd >= 0) {
                    if (mc->recv_shm_fd >= 0) close(mc->recv_shm_fd);
                    mc->recv_shm_fd = sfd;
                }
            }
        }
        inlen += (size_t)r;
        size_t off = 0;
        while (off + 8u <= inlen) {
            uint32_t obj, hdr;
            memcpy(&obj, in + off, 4);
            memcpy(&hdr, in + off + 4, 4);
            uint16_t sz = (uint16_t)(hdr >> 16), op = (uint16_t)(hdr & 0xFFFFu);
            if (sz < 8u || off + sz > inlen) break;
            uint32_t pl[128];
            size_t nw = (sz - 8u) / 4u;
            if (nw > 0 && nw <= 128) memcpy(pl, in + off + 8u, nw * 4u);

            if (obj == 1 && op == 1 && nw >= 1) { /* get_registry */
                mc->id_registry = pl[0];
                srv_send_global(mc->fd, mc->id_registry, 1, "wl_compositor", 4);
                srv_send_global(mc->fd, mc->id_registry, 2, "wl_shm", 1);
                srv_send_global(mc->fd, mc->id_registry, 3, "xdg_wm_base", 2);
                srv_send_global(mc->fd, mc->id_registry, 4, "wl_seat", 5);
                srv_send_global(mc->fd, mc->id_registry, 5, "wp_viewporter", 1);
                srv_send_global(mc->fd, mc->id_registry, 6, "wp_fractional_scale_manager_v1", 1);
            } else if (obj == 1 && op == 0 && nw >= 1) { /* sync */
                uint32_t zero = 0;
                srv_send_u32(mc->fd, pl[0], 0 /* done */, &zero, 1);
            } else if (obj == mc->id_registry && op == 0 && nw >= 5) { /* bind */
                uint32_t name = pl[0], slen = pl[1];
                size_t pw = pad4(slen) / 4u;
                uint32_t new_id = pl[3u + pw];
                if (name == 1) { mc->id_compositor = new_id; mc->got_compositor = 1; }
                else if (name == 2) { mc->id_shm = new_id; mc->got_shm = 1; }
                else if (name == 3) { mc->id_xdg = new_id; mc->got_xdg = 1; }
                else if (name == 4) {
                    mc->id_seat = new_id; mc->got_seat = 1;
                    uint32_t caps = 3u; /* pointer | keyboard */
                    srv_send_u32(mc->fd, mc->id_seat, 0 /* capabilities */, &caps, 1);
                } else if (name == 5) { mc->id_vp = new_id; mc->got_vp = 1; }
                else if (name == 6) { mc->id_frac_mgr = new_id; mc->got_frac = 1; }
            } else if (obj == mc->id_compositor && op == 0 && nw >= 1) {
                mc->id_surface = pl[0]; mc->got_surface = 1;
            } else if (obj == mc->id_xdg && op == 2 && nw >= 2) {
                mc->id_xdg_surface = pl[0]; mc->got_xdg_surface = 1;
            } else if (obj == mc->id_xdg && op == 3) {
                mc->got_pong++;
            } else if (obj == mc->id_xdg_surface && op == 1 && nw >= 1) {
                mc->id_toplevel = pl[0]; mc->got_toplevel = 1;
            } else if (obj == mc->id_xdg_surface && op == 4) {
                mc->got_ack++;
            } else if (obj == mc->id_toplevel && op == 2) {
                mc->got_title = 1;
            } else if (obj == mc->id_toplevel && op == 5) {
                mc->got_move++;
            } else if (obj == mc->id_vp && op == 1 && nw >= 2) {
                mc->id_viewport = pl[0];
            } else if (obj == mc->id_viewport && op == 2) {
                mc->got_viewport_dst++;
            } else if (obj == mc->id_frac_mgr && op == 1 && nw >= 2) {
                mc->id_frac_scale = pl[0];
                uint32_t s120 = 180; /* 1.5x fractional scale */
                srv_send_u32(mc->fd, mc->id_frac_scale, 0 /* preferred_scale */, &s120, 1);
            } else if (obj == mc->id_seat && op == 0 && nw >= 1) {
                mc->id_pointer = pl[0];
            } else if (obj == mc->id_seat && op == 1 && nw >= 1) {
                mc->id_keyboard = pl[0];
            } else if (obj == mc->id_shm && op == 0 && nw >= 2) {
                mc->id_pool = pl[0]; mc->got_pool++; mc->n_bufs = 0;
            } else if (obj == mc->id_pool && op == 0 && nw >= 6) {
                if (mc->n_bufs < 2) mc->id_buf[mc->n_bufs++] = pl[0];
            } else if (obj == mc->id_surface && op == 1 && nw >= 3) {
                mc->got_attach++;
                /* Release buffer immediately so client can reuse */
                srv_send_u32(mc->fd, pl[0], 0 /* release */, NULL, 0);
            } else if (obj == mc->id_surface && op == 6) {
                mc->got_commit++;
                if (!sent_configure && mc->id_xdg_surface) {
                    sent_configure = 1;
                    uint32_t serial = 42;
                    srv_send_u32(mc->fd, mc->id_xdg_surface, 0 /* configure */, &serial, 1);
                }
            }
            off += sz;
        }
        if (off > 0) { memmove(in, in + off, inlen - off); inlen -= off; }
    }
    return NULL;
}

int main(void) {
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair created");

    MockCompositor mc;
    memset(&mc, 0, sizeof(mc));
    mc.fd = sv[0];
    mc.recv_shm_fd = -1;
    pthread_t th;
    pthread_create(&th, NULL, compositor_thread, &mc);

    WlState *wl = NULL;
    CHECK(wl_init_fd(&wl, sv[1]) == 1 && wl != NULL, "wl_init_fd handshake succeeded");
    CHECK(wl_is_configured(wl) == 1, "xdg_surface configured & acked");
    CHECK(wl_scale120(wl) == 180, "fractional scale 1.5x (180/120) negotiated (%d)", wl_scale120(wl));
    CHECK(wl_phys_width(wl) == (GUI_W * 180 + 60) / 120 && wl_phys_height(wl) == (GUI_H * 180 + 60) / 120,
          "physical buffer sized for 1.5x (%dx%d)", wl_phys_width(wl), wl_phys_height(wl));

    /* Draw a pixel with alpha transparency check and present */
    memset(g_fb, 0, sizeof(g_fb));
    memset(g_cover, 0, sizeof(g_cover));
    gui_rect(10, 10, 20, 20, 0x112233);
    wl_present(wl);

    /* Send ping, pointer enter + click on Play button + click on empty space (triggers move), and key ' ' + Alt+Down */
    uint32_t ping_s = 99;
    srv_send_u32(mc.fd, mc.id_xdg, 0 /* ping */, &ping_s, 1);

    uint32_t ptr_enter[4] = { 1, mc.id_surface, (uint32_t)((R_PLAY.x + 10) * 256), (uint32_t)((R_PLAY.y + 10) * 256) };
    srv_send_u32(mc.fd, mc.id_pointer, 0 /* enter */, ptr_enter, 4);
    uint32_t ptr_btn[4] = { 2, 100, 0x110u /* BTN_LEFT */, 1 /* pressed */ };
    srv_send_u32(mc.fd, mc.id_pointer, 3 /* button */, ptr_btn, 4);
    ptr_btn[3] = 0; /* released */
    srv_send_u32(mc.fd, mc.id_pointer, 3 /* button */, ptr_btn, 4);

    /* Move to empty margin and click -> should trigger xdg_toplevel::move */
    uint32_t ptr_mot[3] = { 101, 2 * 256, 2 * 256 };
    srv_send_u32(mc.fd, mc.id_pointer, 2 /* motion */, ptr_mot, 3);
    uint32_t ptr_bg[4] = { 3, 102, 0x110u, 1 };
    srv_send_u32(mc.fd, mc.id_pointer, 3 /* button */, ptr_bg, 4);

    /* Keyboard: press 'n' (evdev 49 -> ACT_NEXT) */
    uint32_t k_ev[4] = { 4, 103, 49 /* KEY_N */, 1 };
    srv_send_u32(mc.fd, mc.id_keyboard, 3 /* key */, k_ev, 4);

    /* Wait briefly and poll events */
    struct pollfd wp = { wl_fd(wl), POLLIN, 0 };
    for (int i = 0; i < 6 && poll(&wp, 1, 100) > 0; i++) wl_poll(wl);

    CHECK(input_pop() == ACT_PLAY_PAUSE, "pointer click on Play queued ACT_PLAY_PAUSE");
    CHECK(input_pop() == ACT_NEXT, "evdev KEY_N queued ACT_NEXT");

    /* Switch to mini bar and present -> reallocates buffers to BAR_W x BAR_H * 1.5 */
    wl_set_bar(wl, 1);
    wl_present(wl);
    CHECK(wl_phys_width(wl) == (BAR_W * 180 + 60) / 120 && wl_phys_height(wl) == (BAR_H * 180 + 60) / 120,
          "mini-bar physical buffer resized (%dx%d)", wl_phys_width(wl), wl_phys_height(wl));
    g_bar_mode = 0;

    /* Compositor requests close -> queues ACT_QUIT */
    srv_send_u32(mc.fd, mc.id_toplevel, 1 /* close */, NULL, 0);
    if (poll(&wp, 1, 200) > 0) wl_poll(wl);
    CHECK(input_pop() == ACT_QUIT, "xdg_toplevel::close queued ACT_QUIT");

    /* Wait a tick for compositor thread to process final requests */
    struct pollfd dummy = { -1, 0, 0 };
    poll(&dummy, 0, 60);
    mc.stop = 1;
    wl_close(wl);
    pthread_join(th, NULL);
    close(mc.fd);
    if (mc.recv_shm_fd >= 0) close(mc.recv_shm_fd);

    CHECK(mc.got_compositor && mc.got_shm && mc.got_xdg && mc.got_seat, "compositor saw all core globals bound");
    CHECK(mc.got_title && mc.got_ack >= 1 && mc.got_pong >= 1 && mc.got_move >= 1,
          "compositor saw title=%d ack=%d pong=%d move=%d", mc.got_title, mc.got_ack, mc.got_pong, mc.got_move);
    CHECK(mc.got_attach >= 2 && mc.got_viewport_dst >= 2 && mc.got_pool >= 2,
          "compositor saw attach=%d viewport=%d pools=%d", mc.got_attach, mc.got_viewport_dst, mc.got_pool);

    return test_done("wayland");
}
