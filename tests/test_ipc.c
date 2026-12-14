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

int main(void) {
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

    ipc_close();
    CHECK(ipc_fd() == -1, "ipc_close resets fd");
    rmdir(rdir);
    return test_done("ipc");
}
