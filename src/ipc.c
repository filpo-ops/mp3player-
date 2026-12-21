/* Single-instance IPC over a Unix domain socket in $XDG_RUNTIME_DIR/mp3_player.sock */
#include "ipc.h"
#include "playlist.h"
#include <sys/socket.h>
#include <sys/un.h>

#define IPC_MAX_MSG (16u << 20)   /* far more paths than a command line holds */
#define IPC_READ_SEC 1.0   /* a client has this long to send its whole message */

static int g_ipc_fd = -1;
static char g_ipc_path[108] = "";

static int ipc_sock_path(char *out, size_t max) {
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    int n;
    if (runtime && runtime[0] == '/')
        n = snprintf(out, max, "%s/mp3_player.sock", runtime);
    else
        n = snprintf(out, max, "/tmp/mp3_player-%lu.sock", (unsigned long)getuid());
    return n > 0 && (size_t)n < max;
}

/* How long a client waits for a player that is there but busy. Giving up means a
 * second player opens, so not at the first slow disk. */
#define IPC_CLIENT_SEC 5

static int ipc_connect_sock(const char *path) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct timeval tv = { .tv_sec = IPC_CLIENT_SEC, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int write_all(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return 0;
        off += (size_t)w;
    }
    return 1;
}

int ipc_forward(int enqueue, int npaths, char *const paths[]) {
    char spath[108];
    if (!ipc_sock_path(spath, sizeof(spath))) return 0;
    int fd = ipc_connect_sock(spath);
    if (fd < 0) return 0;

    const char *hdr = (npaths <= 0) ? "RAISE\n" : enqueue ? "ENQUEUE\n" : "OPEN\n";
    int ok = write_all(fd, hdr, strlen(hdr));
    for (int i = 0; i < npaths && ok; i++) {
        char abs_p[PATH_MAX];
        pl_absolute(paths[i], abs_p, sizeof(abs_p));
        if (!abs_p[0] || strpbrk(abs_p, "\r\n")) continue;
        ok = write_all(fd, abs_p, strlen(abs_p)) && write_all(fd, "\n", 1);
    }
    shutdown(fd, SHUT_WR);

    char reply[16] = "";
    if (ok) {
        ssize_t r = read(fd, reply, sizeof(reply) - 1);
        ok = (r >= 2 && !strncmp(reply, "OK", 2));
    }
    close(fd);
    return ok;
}

int ipc_listen(void) {
    ipc_close();
    char spath[108];
    if (!ipc_sock_path(spath, sizeof(spath))) return 0;

    /* Never clobber an active instance: only unlink if connect fails */
    int probe = ipc_connect_sock(spath);
    if (probe >= 0) {
        close(probe);
        return 0;
    }
    if (errno == ECONNREFUSED || errno == ENOENT) unlink(spath);

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return 0;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", spath);
    mode_t old_umask = umask(0177);
    int bound = bind(fd, (struct sockaddr *)&addr, sizeof(addr));
    umask(old_umask);
    if (bound != 0) {
        close(fd);
        return 0;
    }
    chmod(spath, 0600);
    if (listen(fd, 8) != 0) {
        close(fd);
        unlink(spath);
        return 0;
    }
    g_ipc_fd = fd;
    snprintf(g_ipc_path, sizeof(g_ipc_path), "%s", spath);
    return 1;
}

int ipc_fd(void) {
    return g_ipc_fd;
}

/* What a client sends until it closes its side, ended by a NUL, or NULL if it does not
 * all come: half a list is not acted on. The time limit is on the whole message, so
 * one that sends a byte now and then cannot hold us up. */
static char *read_message(int cfd) {
    size_t len = 0, cap = 65536;
    char *buf = (char *)malloc(cap);
    if (!buf) return NULL;
    double deadline = now_seconds() + IPC_READ_SEC;
    for (;;) {
        if (len + 1 == cap) {   /* one byte is kept for the NUL */
            char *grown = (cap < IPC_MAX_MSG) ? (char *)realloc(buf, cap * 2) : NULL;
            if (!grown) break;
            buf = grown;
            cap *= 2;
        }
        ssize_t r = read(cfd, buf + len, cap - 1 - len);
        if (r > 0) { len += (size_t)r; continue; }
        if (r == 0) { buf[len] = '\0'; return buf; }
        if (errno == EINTR) continue;
        double left = deadline - now_seconds();
        if ((errno != EAGAIN && errno != EWOULDBLOCK) || left <= 0) break;
        struct pollfd pfd = { cfd, POLLIN, 0 };
        poll(&pfd, 1, (int)(left * 1000.0) + 1);
    }
    free(buf);
    return NULL;
}

char *ipc_poll(int *enqueue, int *raise) {
    if (enqueue) *enqueue = 0;
    if (raise) *raise = 0;
    if (g_ipc_fd < 0) return NULL;

    int cfd = accept4(g_ipc_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (cfd < 0) return NULL;

    char *buf = read_message(cfd);
    if (!buf) { close(cfd); return NULL; }
    (void)write_all(cfd, "OK\n", 3);
    close(cfd);

    char *nl = strchr(buf, '\n');
    if (!nl) { free(buf); return NULL; }
    *nl = '\0';
    if (raise) *raise = 1;
    if (!strcmp(buf, "ENQUEUE")) {
        if (enqueue) *enqueue = 1;
    } else if (!strcmp(buf, "OPEN")) {
        if (enqueue) *enqueue = 0;
    } else if (!strcmp(buf, "RAISE")) {
        free(buf);
        return NULL;
    } else {
        if (raise) *raise = 0;
        free(buf);
        return NULL;
    }

    char *body = nl + 1;
    if (!body[0]) { free(buf); return NULL; }
    char *out = strdup(body);
    free(buf);
    return out;
}

void ipc_close(void) {
    if (g_ipc_fd >= 0) {
        close(g_ipc_fd);
        g_ipc_fd = -1;
    }
    if (g_ipc_path[0]) {
        unlink(g_ipc_path);
        g_ipc_path[0] = '\0';
    }
}
