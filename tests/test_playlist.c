/* The playlist: name order, file URLs, adding folders, and every way of walking it */
#include "test.h"
#include "engine.h"
#include "playlist.h"

static void touch(const char *path) {
    FILE *f = fopen(path, "wb");
    if (f) fclose(f);
}

/* The labels of the list, joined with '|' */
static const char *labels(void) {
    static char out[512];
    size_t n = 0;
    out[0] = '\0';
    for (int i = 0; i < g_pl.n && n + 120 < sizeof(out); i++) {
        const char *slash = strrchr(g_pl.it[i].path, '/');
        n += (size_t)snprintf(out + n, sizeof(out) - n, "%s%s", i ? "|" : "", slash ? slash + 1 : g_pl.it[i].path);
    }
    return out;
}

static int cmp(const void *a, const void *b) { return name_cmp(*(const char *const *)a, *(const char *const *)b); }

int main(void) {
    /* Natural order: numbers by value, letters without case */
    const char *names[] = { "Track 10.mp3", "track 2.mp3", "Track 1.mp3", "b.wav", "A.flac", "track 02b.mp3" };
    qsort(names, 6, sizeof(names[0]), cmp);
    char joined[128] = "";
    for (int i = 0; i < 6; i++) { strcat(joined, names[i]); strcat(joined, i < 5 ? "|" : ""); }
    CHECK(!strcmp(joined, "A.flac|b.wav|Track 1.mp3|track 2.mp3|track 02b.mp3|Track 10.mp3"), "name order: %s", joined);

    /* file:// URLs, as file managers drop them */
    char path[1024];
    const char *url = "file:///home/me/My%20Song%E2%99%AA.mp3";
    CHECK(url_to_path(url, strlen(url), path, sizeof(path)) && !strcmp(path, "/home/me/My Song\xE2\x99\xAA.mp3"), "url: '%s'", path);
    url = "file://localhost/x.flac";
    CHECK(url_to_path(url, strlen(url), path, sizeof(path)) && !strcmp(path, "/x.flac"), "url with a host: '%s'", path);
    url = "http://example.com/x.mp3";
    CHECK(!url_to_path(url, strlen(url), path, sizeof(path)), "an http URL is not a file");
    url = "file:///100%25.mp3";
    CHECK(url_to_path(url, strlen(url), path, sizeof(path)) && !strcmp(path, "/100%.mp3"), "escaped percent: '%s'", path);

    /* A folder: playable files in name order, hidden and other files left out, subfolders when deep */
    char dir[640];
    snprintf(dir, sizeof(dir), "%s", test_tmp("music"));
    mkdir(dir, 0700);
    static const char *const FILES[] = { "10 End.flac", "01 Intro.mp3", "2 Middle.wav", "notes.txt", ".hidden.mp3" };
    for (int i = 0; i < 5; i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, FILES[i]);
        touch(path);
    }
    char sub[800];
    snprintf(sub, sizeof(sub), "%s/Disc 2", dir);
    mkdir(sub, 0700);
    snprintf(path, sizeof(path), "%s/1 More.aiff", sub);
    touch(path);
    pl_clear();
    CHECK(pl_add_path(dir, 0, 1, 0) == 3, "counting a folder, not deep");
    CHECK(g_pl.n == 0, "counting adds nothing");
    CHECK(pl_add_path(dir, 1, 0, 0) == 4, "adding a folder and its subfolder");
    CHECK(!strcmp(labels(), "01 Intro.mp3|2 Middle.wav|10 End.flac|1 More.aiff"), "folder order: %s", labels());
    unlink(path);
    rmdir(sub);
    for (int i = 0; i < 5; i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, FILES[i]);
        unlink(path);
    }
    rmdir(dir);

    /* Walking a list of five */
    pl_clear();
    for (int i = 0; i < 5; i++) {
        snprintf(path, sizeof(path), "/m/%d.mp3", i);
        pl_append(path);
    }
    g_shuffle = 0;
    g_repeat = REPEAT_OFF;
    g_pl.cur = 3;
    CHECK(pl_walk(1, 1, 1) == 4, "next");
    CHECK(pl_walk(1, 1, 0) == -1, "repeat off: the end of the list stops");
    CHECK(pl_walk(1, 0, 0) == 0, "asked for by hand, next wraps around");
    g_repeat = REPEAT_ALL;
    CHECK(pl_walk(1, 1, 0) == 0, "repeat all: the end goes back to the start");
    CHECK(pl_walk(-1, 0, 1) == 3, "previous");
    g_pl.it[4].bad = 1;
    CHECK(pl_walk(1, 1, 0) == 0, "an unreadable file is stepped over");
    g_pl.it[4].bad = 0;

    /* Removing the playing item: next is the one after where it was */
    g_pl.cur = 2;
    pl_remove(2);
    CHECK(g_pl.cur == -1 && g_pl.n == 4, "removed the playing item");
    CHECK(pl_walk(1, 0, 0) == 2 && !strcmp(g_pl.it[2].path, "/m/3.mp3"), "after removal, next is /m/3");
    CHECK(pl_walk(-1, 0, 0) == 1 && !strcmp(g_pl.it[1].path, "/m/1.mp3"), "after removal, previous is /m/1");

    /* Shuffle: the playing item opens the first round, so three steps meet the
     * other three; then every round is all four, never starting with the item
     * the last one ended on */
    g_shuffle = 1;
    g_repeat = REPEAT_ALL;
    g_pl.cur = 0;
    int last = 0;
    for (int round = 0; round < 4; round++) {
        int seen[4] = { 0 }, ok = 1, first = -1;
        for (int k = 0; k < (round ? 4 : 3); k++) {
            int i = pl_walk(1, 1, 1);
            if (i < 0 || i >= 4) { ok = 0; break; }
            if (k == 0) first = i;
            seen[i]++;
        }
        if (round == 0) seen[0]++;
        CHECK(ok && seen[0] == 1 && seen[1] == 1 && seen[2] == 1 && seen[3] == 1,
              "shuffle round %d: %d %d %d %d", round, seen[0], seen[1], seen[2], seen[3]);
        CHECK(first != last, "shuffle round %d starts with %d, the item just played", round, first);
        last = g_pl.cur;
    }
    g_repeat = REPEAT_OFF;
    int steps = 0;
    while (pl_walk(1, 1, 1) >= 0 && steps < 10) steps++;
    CHECK(steps < 4, "shuffle with repeat off stops at the end of a round (%d steps)", steps);
    pl_clear();
    return test_done("playlist");
}
