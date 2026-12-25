/* Watching the list's folders: what comes, is renamed, or is written again while the player runs */
#include "test.h"
#include "engine.h"
#include "playlist.h"
#include "watch.h"

static char g_top[640];

static const char *in(const char *name) {
    static char ring[4][1024];
    static int k;
    char *p = ring[k++ % 4];
    snprintf(p, 1024, "%s/%s", g_top, name);
    return p;
}

static void put(const char *path) {
    FILE *f = fopen(path, "wb");
    if (f) { fputs("0123456789abcdef", f); fclose(f); }
}

/* Poll as the main loop does until nothing is pending; the tracks added */
static int settle(void) {
    int added = 0;
    double end = now_seconds() + 5;
    do {
        struct pollfd p = { watch_fd(), POLLIN, 0 };
        int t = watch_timeout();
        if (poll(&p, 1, t < 0 ? 20 : t) == 0 && t < 0) return added;
        added += watch_poll();
    } while (now_seconds() < end);
    CHECK(0, "the watch never settles");
    return added;
}

static const char *names(void) {
    static char out[1024];
    size_t n = 0;
    out[0] = '\0';
    for (int i = 0; i < g_pl.n && n + 200 < sizeof(out); i++) n += (size_t)snprintf(out + n, sizeof(out) - n, "%s%s", i ? "|" : "", g_pl.it[i].path + strlen(g_top) + 1);
    return out;
}

#define LIST(want, what) CHECK(!strcmp(names(), want), "%s: %s", what, names())

int main(void) {
    g_watch_settle = 0.03;
    g_watch_patience = 0.3;
    snprintf(g_top, sizeof(g_top), "%s", test_tmp("top"));
    mkdir(g_top, 0700);
    put(in("a.mp3"));
    put(in("b.mp3"));
    CHECK(watch_fd() < 0 && settle() == 0, "nothing to watch");
    pl_add_path(g_top, 1, 0, 0);
    CHECK(settle() == 0 && watch_fd() >= 0, "the folder is watched");

    /* New files: written, moved in, linked; not other kinds, nor one still being written */
    put(in("c.flac"));
    put(in("notes.txt"));
    put(in("song.mp3.part"));
    CHECK(settle() == 1, "one new track");
    LIST("a.mp3|b.mp3|c.flac", "a file written");
    rename(in("song.mp3.part"), in("song.mp3"));
    CHECK(settle() == 1, "a finished download");
    LIST("a.mp3|b.mp3|c.flac|song.mp3", "a finished download");
    CHECK(symlink("a.mp3", in("link.mp3")) == 0 && settle() == 1, "a link");
    FILE *slow = fopen(in("slow.mp3"), "wb");
    fputs("half", slow);
    fflush(slow);
    CHECK(settle() == 0, "a file still being written waits");
    fclose(slow);
    CHECK(settle() == 1 && g_pl.n == 6, "until it is closed");

    /* A removed track stays out, even when its file changes; a new file of its name comes back */
    pl_remove(pl_find(in("slow.mp3")));
    put(in("slow.mp3"));
    CHECK(settle() == 0 && g_pl.n == 5, "a removed track stays out");
    unlink(in("slow.mp3"));
    settle();
    put(in("slow.mp3"));
    CHECK(settle() == 1, "another file of that name is new");

    /* Renamed, and written again: the same items */
    int n = g_pl.n;
    g_pl.it[1].probed = 1;
    snprintf(g_eng.trk.path, sizeof(g_eng.trk.path), "%s", in("b.mp3"));
    rename(in("b.mp3"), in("b2.mp3"));
    CHECK(settle() == 0 && g_pl.n == n && !strcmp(g_pl.it[1].path, in("b2.mp3")) && !strcmp(g_eng.trk.path, in("b2.mp3")), "a renamed file");
    g_pl.it[0].probed = g_pl.it[0].bad = 1;
    put(in("a.mp3"));
    CHECK(settle() == 0 && !g_pl.it[0].probed && !g_pl.it[0].bad, "tags are read again");
    g_pl.it[0].probed = 1;
    put(in(".a.tmp"));
    rename(in(".a.tmp"), in("a.mp3"));
    CHECK(settle() == 0 && g_pl.n == n && !g_pl.it[0].probed, "and so when a tag editor puts a new file in its place");

    /* Folders: made and filled, moved in whole, renamed, and files in them afterwards */
    pl_clear();
    settle();
    CHECK(watch_fd() < 0, "a cleared list watches nothing");
    pl_add_path(g_top, 1, 0, 0);
    settle();
    n = g_pl.n;
    mkdir(in("disc"), 0700);
    put(in("disc/1.mp3"));
    CHECK(settle() == 1, "a new folder with a file in it");
    put(in("disc/2.mp3"));
    CHECK(settle() == 1, "a file into the new folder");
    char out[640];
    snprintf(out, sizeof(out), "%s", test_tmp("outside"));
    mkdir(out, 0700);
    char inner[800];
    snprintf(inner, sizeof(inner), "%s/x.mp3", out);
    put(inner);
    rename(out, in("moved"));
    CHECK(settle() == 1 && pl_find(in("moved/x.mp3")) >= 0, "a folder moved in whole");
    rename(in("disc"), in("disc one"));
    CHECK(settle() == 0 && g_pl.n == n + 3 && pl_find(in("disc one/2.mp3")) >= 0, "a folder renamed: %s", names());
    rename(in("disc one"), in("disc 1"));
    put(in("disc 1/2b.mp3"));
    CHECK(settle() == 1 && pl_find(in("disc 1/2b.mp3")) >= 0, "a file into it right after");
    rename(in("disc 1"), in("disc one"));
    settle();
    put(in("disc one/3.mp3"));
    CHECK(settle() == 1 && pl_find(in("disc one/3.mp3")) >= 0, "and a file into it after that");

    /* A folder opened by a file of it: the ones in it are not part of the list */
    pl_set_folder(in("a.mp3"));
    settle();
    n = g_pl.n;
    put(in("disc one/4.mp3"));
    mkdir(in("later"), 0700);
    put(in("later/5.mp3"));
    CHECK(settle() == 0 && g_pl.n == n, "folders in it are passed over");
    put(in("z.mp3"));
    CHECK(settle() == 1, "files are not");

    /* A CUE sheet and the album it splits: the sheet's tracks, once both are there */
    mkdir(in("cue"), 0700);
    pl_clear();
    pl_add_path(in("cue"), 1, 0, 0);
    settle();
    FILE *f = fopen(in("cue/al.cue"), "w");
    fputs("FILE \"al.flac\" WAVE\nTRACK 01 AUDIO\nTITLE \"One\"\nINDEX 01 00:00:00\nTRACK 02 AUDIO\nTITLE \"Two\"\nINDEX 01 01:00:00\n", f);
    fclose(f);
    CHECK(settle() == 0, "a sheet without its album");
    put(in("cue/al.flac"));
    CHECK(settle() == 2 && g_pl.it[1].cue && !strcmp(g_pl.it[1].label, "Two"), "with it, the sheet's tracks: %d", g_pl.n);

    /* What came while the player was not running */
    g_pl_folders.unseen = 1;
    watch_close();
    put(in("cue/late.mp3"));
    CHECK(settle() == 1 && pl_find(in("cue/late.mp3")) >= 0 && !g_pl_folders.unseen, "files from before the start");

    /* A steady stream of files does not hold everything up */
    double start = now_seconds();
    int early = 0;
    for (int i = 0; now_seconds() - start < 0.6; i++) {
        char name[32];
        snprintf(name, sizeof(name), "cue/s%03d.mp3", i);
        put(in(name));
        usleep(10000);
        early += watch_poll();
    }
    CHECK(early > 0, "tracks joined while more kept coming");
    settle();

    g_eng.trk.path[0] = '\0';
    pl_clear();
    settle();
    watch_close();
    return test_done("watch");
}
