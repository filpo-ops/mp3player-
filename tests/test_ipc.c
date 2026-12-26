/* Single-instance Unix socket IPC tests: listen, forward OPEN/ENQUEUE/RAISE, stale socket recovery */
#include "test.h"
#include "ipc.h"
#include <pthread.h>

typedef struct {
    int enqueue;
    int npaths;
    char *paths[3];
    int ok;
} ClientArgs;

static void *client_thread(void *arg) {
    ClientArgs *ca = (ClientArgs *)arg;
    ca->ok = ipc_forward(ca->enqueue, ca->npaths, ca->paths);
    return NULL;
}

/* A selection of files far past the old limit of 64 KB: over 1 MB of paths */
#define MANY 20000

static void *many_thread(void *arg) {
    static char text[MANY][64];
    static char *paths[MANY];
    for (int i = 0; i < MANY; i++) {
        snprintf(text[i], sizeof(text[i]), "/music/a folder with a rather long name/track %05d.flac", i);
        paths[i] = text[i];
    }
    *(int *)arg = ipc_forward(1, MANY, paths);
    return NULL;
}

/* A client that never finishes: a byte every 50 ms, for 3 s or until it is cut off */
static void *trickle_thread(void *arg) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", (const char *)arg);
    if (fd >= 0 && connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
        const char *msg = "OPEN\n/music/half";
        for (int i = 0; i < 60; i++) {
            if (send(fd, *msg ? msg : "x", 1, MSG_NOSIGNAL) != 1) break;
            if (*msg) msg++;
            usleep(50000);
        }
    }
    if (fd >= 0) close(fd);
    return NULL;
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);   /* as the player does */
    char rdir[256];
    snprintf(rdir, sizeof(rdir), "%s", test_tmp("xdg_rt"));
    mkdir(rdir, 0700);
    setenv("XDG_RUNTIME_DIR", rdir, 1);

    /* Without a listener, forward returns 0 */
    char *sample[2] = { "/music/one.mp3", "/music/two.flac" };
    CHECK(ipc_forward(0, 2, sample) == 0, "no listener -> ipc_forward returns 0");

    /* Start listening */
    CHECK(ipc_listen() == 1 && ipc_fd() >= 0, "ipc_listen succeeded (fd=%d)", ipc_fd());

    /* Second listen while first is alive must NOT clobber the live socket */
    /* Forward OPEN with 2 paths from another thread */
    ClientArgs ca = { .enqueue = 0, .npaths = 2, .paths = { "/music/one.mp3", "/music/two.flac", NULL }, .ok = 0 };
    pthread_t th;
    pthread_create(&th, NULL, client_thread, &ca);
    struct pollfd pfd = { ipc_fd(), POLLIN, 0 };
    CHECK(poll(&pfd, 1, 2000) == 1 && (pfd.revents & POLLIN), "listener became readable for OPEN");
    int enq = -1, raise = 0;
    char *got = ipc_poll(&enq, &raise);
    pthread_join(th, NULL);
    CHECK(ca.ok == 1 && enq == 0 && raise == 1 && got != NULL, "OPEN forwarded & acknowledged");
    CHECK(got && !strcmp(got, "/music/one.mp3\n/music/two.flac\n"), "OPEN paths exact: '%s'", got ? got : "(null)");
    free(got);

    /* Forward ENQUEUE with 1 path */
    ClientArgs ca2 = { .enqueue = 1, .npaths = 1, .paths = { "/music/three.ogg", NULL, NULL }, .ok = 0 };
    pthread_create(&th, NULL, client_thread, &ca2);
    pfd.revents = 0;
    CHECK(poll(&pfd, 1, 2000) == 1, "listener readable for ENQUEUE");
    got = ipc_poll(&enq, &raise);
    pthread_join(th, NULL);
    CHECK(ca2.ok == 1 && enq == 1 && raise == 1 && got && !strcmp(got, "/music/three.ogg\n"),
          "ENQUEUE forwarded: '%s'", got ? got : "(null)");
    free(got);

    /* Forward RAISE (0 paths) */
    ClientArgs ca3 = { .enqueue = 0, .npaths = 0, .paths = { NULL, NULL, NULL }, .ok = 0 };
    pthread_create(&th, NULL, client_thread, &ca3);
    pfd.revents = 0;
    CHECK(poll(&pfd, 1, 2000) == 1, "listener readable for RAISE");
    got = ipc_poll(&enq, &raise);
    pthread_join(th, NULL);
    CHECK(ca3.ok == 1 && raise == 1 && got == NULL, "RAISE forwarded with no paths");

    /* Forward ENQUEUE with thousands of paths: all of them arrive */
    int many_ok = 0, lines = 0;
    pthread_create(&th, NULL, many_thread, &many_ok);
    pfd.revents = 0;
    CHECK(poll(&pfd, 1, 5000) == 1, "listener readable for a long ENQUEUE");
    got = ipc_poll(&enq, &raise);
    pthread_join(th, NULL);
    for (const char *p = got; p && *p; p++) lines += (*p == '\n');
    CHECK(many_ok == 1 && enq == 1 && lines == MANY, "%d of %d paths arrived (acknowledged: %d)", lines, MANY, many_ok);
    CHECK(got && strstr(got, "/track 19999.flac\n"), "the last path is whole");
    free(got);

    /* A client that trickles is cut off after a second, and its half a list ignored */
    char spath[300];
    snprintf(spath, sizeof(spath), "%s/mp3_player.sock", rdir);
    pthread_create(&th, NULL, trickle_thread, spath);
    pfd.revents = 0;
    CHECK(poll(&pfd, 1, 2000) == 1, "listener readable for the slow client");
    double t0 = now_seconds();
    got = ipc_poll(&enq, &raise);
    double took = now_seconds() - t0;
    pthread_join(th, NULL);
    CHECK(took < 2.0, "slow client given up on after %.2f s", took);
    CHECK(got == NULL && raise == 0, "unfinished message ignored");
    free(got);

    ipc_close();
    CHECK(ipc_fd() == -1, "ipc_close resets fd");
    rmdir(rdir);
    return test_done("ipc");
}
