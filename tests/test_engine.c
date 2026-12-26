/* Playback engine: a sound output that keeps dying is opened again, but not in a rush.
 * The output is this very program, found on PATH under the name pw-cat. */
#include "test.h"
#include "engine.h"

/* As pw-cat: leave a byte in the log for having been started, take some sound, die */
static int fake_sink(void) {
    const char *log = getenv("TEST_SINK_LOG");
    int fd = log ? open(log, O_WRONLY | O_CREAT | O_APPEND, 0600) : -1;
    if (fd < 0 || write(fd, "x", 1) != 1) return 1;
    close(fd);
    static char buf[4096];
    size_t got = 0;
    while (got < 65536) {
        ssize_t r = read(STDIN_FILENO, buf, sizeof(buf));
        if (r <= 0) break;
        got += (size_t)r;
    }
    return 0;
}

static long starts(const char *log) {
    struct stat st;
    return stat(log, &st) == 0 ? (long)st.st_size : 0;
}

int main(int argc, char *argv[]) {
    const char *name = argc ? strrchr(argv[0], '/') : NULL;
    if (argc && !strcmp(name ? name + 1 : argv[0], "pw-cat")) return fake_sink();

    signal(SIGPIPE, SIG_IGN);   /* as the player does */
    char bin[640], link[700], log[640], self[PATH_MAX];
    snprintf(bin, sizeof(bin), "%s", test_tmp("bin"));
    snprintf(link, sizeof(link), "%s/pw-cat", bin);
    snprintf(log, sizeof(log), "%s", test_tmp("sink.log"));
    CHECK(realpath("/proc/self/exe", self) && mkdir(bin, 0700) == 0 && symlink(self, link) == 0,
          "a pw-cat of our own");
    setenv("PATH", bin, 1);
    setenv("MP3_PLAYER_AUDIO", "pipewire", 1);
    setenv("TEST_SINK_LOG", log, 1);

    /* The synth demo, which needs no file */
    init_dsp_tables();
    g_eng.trk.sample_rate = 44100;
    g_eng.trk.channels = 2;
    g_eng.demo_frames = 2000;
    g_eng.ao.oss_fd = g_eng.ao.pipe_fd = -1;
    pthread_t engine;
    int started = pthread_create(&engine, NULL, engine_main, NULL) == 0;
    CHECK(started, "engine thread");
    if (started) {
        double t0 = now_seconds();
        while (starts(log) < 3 && now_seconds() - t0 < 10.0) usleep(20000);
        double took = now_seconds() - t0;
        CHECK(starts(log) >= 3, "a dead sink is reopened (%ld starts in %.1f s)", starts(log), took);
        CHECK(took > 1.5, "about once a second, not at once every time (3 starts in %.1f s)", took);

        pthread_mutex_lock(&g_lock);
        CHECK(g_eng.cur_frame > 0, "the music went on meanwhile");
        g_eng.stop = 1;
        pthread_cond_signal(&g_cond);
        pthread_mutex_unlock(&g_lock);
        pthread_join(engine, NULL);
        audio_drop(&g_eng.ao);
    }
    unlink(link);
    rmdir(bin);
    return test_done("engine");
}
