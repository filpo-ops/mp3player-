/* The library: tags kept between runs, and the files that are read again */
#include "test.h"
#include "library.h"
#include "playlist.h"

static char g_top[640];

static const char *in(const char *name) {
    static char ring[8][1024];
    static int k;
    char *p = ring[k++ % 8];
    snprintf(p, 1024, "%s/%s", g_top, name);
    return p;
}

typedef struct { const char *title, *artist, *album, *album_artist, *year, *track, *disc; int secs; } Song;

/* An MP3 as far as tags and length go: an ID3v2.4 tag, a frame's header, and room for so many
 * seconds at 128 kbit/s */
static void song(const char *path, Song s) {
    const char *const id[7] = { "TIT2", "TPE1", "TALB", "TPE2", "TDRC", "TRCK", "TPOS" };
    const char *const text[7] = { s.title, s.artist, s.album, s.album_artist, s.year, s.track, s.disc };
    uint8_t tag[2048] = { 'I', 'D', '3', 4 };
    size_t n = 10;
    for (int k = 0; k < 7; k++) {
        if (!text[k]) continue;
        size_t len = strlen(text[k]) + 1;
        memcpy(tag + n, id[k], 4);
        tag[n + 6] = (uint8_t)(len >> 7);
        tag[n + 7] = (uint8_t)(len & 127);
        tag[n + 10] = 3;   /* UTF-8 */
        memcpy(tag + n + 11, text[k], len - 1);
        n += 10 + len;
    }
    tag[8] = (uint8_t)((n - 10) >> 7);
    tag[9] = (uint8_t)((n - 10) & 127);
    FILE *f = fopen(path, "wb");
    if (!f) { CHECK(0, "cannot write %s", path); return; }
    fwrite(tag, 1, n, f);
    static const uint8_t frame[4] = { 0xFF, 0xFB, 0x90, 0x00 };
    static const uint8_t zeros[16000];
    fwrite(frame, 1, 4, f);
    for (int k = 0; k < s.secs; k++) fwrite(zeros, 1, sizeof(zeros), f);
    fclose(f);
}

/* Give a file back the time it had, as if it had not been touched */
static void same_time(const char *path, const struct stat *was) {
    struct timespec t[2] = { was->st_atim, was->st_mtim };
    utimensat(AT_FDCWD, path, t, 0);
}

static void test_cache(void) {
    song(in("a.mp3"), (Song){ "Windowlicker", "Aphex Twin", "Windowlicker EP", "AFX", "1999-03-22", "1/3", "1/2", 7 });
    int i = lib_read(in("a.mp3"), NULL);
    CHECK(i >= 0 && g_lib.n == 1 && lib_find(in("a.mp3"), NULL) == i && lib_find(in("b.mp3"), NULL) < 0, "a file is read");
    const LibTrack *t = &g_lib.t[i];
    CHECK(!strcmp(t->title, "Windowlicker") && !strcmp(t->artist, "Aphex Twin") && !strcmp(t->album, "Windowlicker EP") &&
          !strcmp(t->album_artist, "AFX"), "its names: %s, %s, %s, %s", t->title, t->artist, t->album, t->album_artist);
    CHECK(t->year == 1999 && t->track_no == 1 && t->disc_no == 1 && t->secs == 7, "its numbers: %d, %d, %d, %d", t->year, t->track_no, t->disc_no, t->secs);
    CHECK(lib_read(in("none.mp3"), NULL) < 0, "a file that is not there");

    /* What a list holds comes back in the next run */
    pl_clear();
    pl_append(in("a.mp3"));
    CHECK(!strcmp(g_pl.it[0].label, "Aphex Twin - Windowlicker") && g_pl.it[0].secs == 7 && !g_pl.it[0].probed,
          "a list has the name at once: %s", g_pl.it[0].label);
    PlCue cue = { .sheet = (char *)in("al.cue"), .start = 750, .end = -1, .number = 2, .title = "Two\tone", .performer = "P", .album = "Al" };
    pl_append_cue(in("a.mp3"), &cue);
    pl_probe(&g_pl.it[1]);
    CHECK(g_pl.it[1].secs == -1, "a stretch past the end has no length: %d", g_pl.it[1].secs);
    cue.start = 150;
    pl_append_cue(in("a.mp3"), &cue);
    pl_probe(&g_pl.it[2]);
    CHECK(g_pl.it[2].secs == 5 && g_lib.n == 4, "the last track of a sheet runs to the end of the file: %d, %d", g_pl.it[2].secs, g_lib.n);
    lib_save();
    CHECK(!g_lib.tags_unsaved, "saved");
    long long added = g_lib.t[i].added;

    struct stat was;
    stat(in("a.mp3"), &was);
    song(in("a.mp3"), (Song){ "Windowlickez", "Aphex Twin", "Windowlicker EP", "AFX", "1999-03-22", "1/3", "1/2", 7 });
    same_time(in("a.mp3"), &was);
    lib_load();
    i = lib_find(in("a.mp3"), NULL);
    CHECK(i >= 0 && g_lib.t[i].known && !strcmp(g_lib.t[i].album_artist, "AFX") && g_lib.t[i].year == 1999 && g_lib.t[i].disc_no == 1 &&
          g_lib.t[i].added == added, "the tags of the last run");
    CHECK(lib_read(in("a.mp3"), NULL) == i && !strcmp(g_lib.t[i].title, "Windowlicker"), "a file that has not changed is not read: %s", g_lib.t[i].title);
    int c = lib_find(in("a.mp3"), &cue);
    CHECK(c >= 0 && c != i && g_lib.t[c].secs == 5 && !strcmp(g_lib.t[c].title, "Two one") && !strcmp(g_lib.t[c].sheet, in("al.cue")), "a sheet's track too");

    song(in("a.mp3"), (Song){ .title = "New", .secs = 9 });
    CHECK(lib_read(in("a.mp3"), NULL) == i && !strcmp(g_lib.t[i].title, "New") && !g_lib.t[i].artist[0] && !g_lib.t[i].year && g_lib.t[i].secs == 9 &&
          g_lib.t[i].added == added, "one that has is");
    unlink(in("a.mp3"));
    CHECK(lib_read(in("a.mp3"), NULL) < 0 && g_lib.t[i].gone, "one that is gone");

    /* Only what is in the list is worth keeping */
    song(in("b.mp3"), (Song){ .title = "B" });
    song(in("c\nd.mp3"), (Song){ .title = "C" });
    pl_clear();
    pl_append(in("b.mp3"));
    pl_append(in("c\nd.mp3"));
    for (int k = 0; k < 2; k++) pl_probe(&g_pl.it[k]);
    CHECK(!strcmp(g_pl.it[1].label, "C"), "a line break in a path");
    lib_save();
    lib_load();
    CHECK(g_lib.n == 1 && !strcmp(g_lib.t[0].path, in("b.mp3")), "the others are dropped: %d", g_lib.n);
}

static int here(void) {
    int n = 0;
    for (int i = 0; i < g_lib.n; i++) n += g_lib.t[i].here && g_lib.t[i].known;
    return n;
}

static int read_all(void) {
    int n = 0;
    while (lib_read_next()) n++;
    return n;
}

static void test_folders(void) {
    pl_clear();
    lib_clear();
    mkdir(in("lib"), 0700);
    mkdir(in("lib/one"), 0700);
    mkdir(in("lib/two"), 0700);
    mkdir(in("other"), 0700);
    song(in("lib/one/1.mp3"), (Song){ .title = "1", .secs = 60 });
    song(in("lib/one/2.mp3"), (Song){ .title = "2" });
    song(in("lib/two/3.mp3"), (Song){ .title = "3" });
    song(in("other/4.mp3"), (Song){ .title = "4" });

    CHECK(lib_folder_add(in("lib/one")) && g_lib.sync_due && !lib_folder_add(in("lib/one/")) && g_lib.dir_n == 1, "a folder joins once");
    CHECK(lib_folder_add(in("lib/")) && g_lib.dir_n == 1 && !strcmp(g_lib.dir[0], in("lib")), "one around it takes its place");
    CHECK(!lib_folder_add(in("lib/two")) && lib_folder_add(in("other")) && lib_folder_add(in("lib2")) && g_lib.dir_n == 3, "one in it adds nothing");
    lib_folder_remove(2);
    int before = g_pl.n;
    lib_sync();
    CHECK(!g_lib.sync_due && g_pl.n == before && here() == 0 && lib_pending(), "found, and to be read");
    CHECK(read_all() == 4 && here() == 4 && !lib_pending(), "read: %d", here());
    lib_sync();
    CHECK(read_all() == 0, "a second look reads nothing");

    /* New, changed and deleted files */
    song(in("lib/two/5.mp3"), (Song){ .title = "5" });
    song(in("lib/one/1.mp3"), (Song){ .title = "One" });
    unlink(in("lib/one/2.mp3"));
    lib_sync();
    CHECK(read_all() == 2 && here() == 4 && !strcmp(g_lib.t[lib_find(in("lib/one/1.mp3"), NULL)].title, "One"), "one new, one changed");
    CHECK(g_lib.t[lib_find(in("lib/one/2.mp3"), NULL)].gone, "one gone");

    /* The next run has it all, without looking at the files */
    lib_save();
    lib_load();
    CHECK(g_lib.dir_n == 2 && here() == 4 && !lib_pending() && !g_lib.sync_due && !g_lib.first_run, "kept: %d in %d folders", here(), g_lib.dir_n);

    /* A folder that is away hides its tracks, and has them again, unread, when it is back */
    rename(in("other"), in("away"));
    lib_sync();
    CHECK(here() == 3, "away: %d", here());
    lib_save();
    lib_load();
    rename(in("away"), in("other"));
    lib_sync();
    CHECK(here() == 4 && !lib_pending(), "back: %d", here());

    /* A sheet's tracks in place of its file; a sheet written anew */
    song(in("lib/two/al.mp3"), (Song){ .title = "whole", .secs = 100 });
    for (int k = 0; k < 2; k++) {
        FILE *f = fopen(in("lib/two/al.cue"), "w");
        fprintf(f, "PERFORMER \"P\"\nTITLE \"Al\"\nFILE \"al.mp3\" MP3\nTRACK 01 AUDIO\nTITLE \"First\"\nINDEX 01 00:00:00\n"
                   "TRACK 02 AUDIO\nTITLE \"%s\"\nINDEX 01 01:00:00\n", k ? "Last" : "Secnod");
        fclose(f);
        lib_sync();
        CHECK(read_all() == (k ? 1 : 2) && here() == 6 && lib_find(in("lib/two/al.mp3"), NULL) < 0, "a sheet, take %d: %d", k, here());
    }
    PlCue cue = { .start = 4500 };
    const LibTrack *t = &g_lib.t[lib_find(in("lib/two/al.mp3"), &cue)];
    CHECK(!strcmp(t->title, "Last") && !strcmp(t->artist, "P") && !strcmp(t->album, "Al") && t->track_no == 2 && t->secs == 40, "its last track: %s, %d s", t->title, t->secs);

    /* A folder dropped from the library goes with its tracks; one added deep to the list joins */
    lib_folder_remove(0);
    CHECK(here() == 1 && g_lib.dir_n == 1, "without the folder: %d", here());
    pl_add_path(in("lib/one"), 0, 0, 0);
    CHECK(g_lib.dir_n == 1, "the folder of a file opened does not join");
    pl_add_path(in("lib/one"), 1, 0, 0);
    CHECK(g_lib.dir_n == 2 && g_lib.sync_due, "one added with all in it does");
    lib_folder_remove(1);
    lib_folder_remove(0);
    lib_folder_remove(0);
    lib_save();
    lib_load();
    CHECK(!g_lib.dir_n && !g_lib.first_run && here() == 0, "an emptied library stays so");
}

/* A file of tags that is damaged, or from another version, gives what can be had of it */
static void test_damage(void) {
    static const char *const LINES[] = {
        "1\t2\t3\t4\t5\t6\t7\t-1\t-1\tT\tA\tAl\tAA\t\t/ok.mp3\n",
        "1\t2\t3\t4\t5\t6\t7\t-1\t-1\tT\tA\tAl\tAA\t\trelative.mp3\n",
        "1\t2\t3\t4\t5\t6\t7\t-1\t-1\tT\tA\tAl\tAA\t/few.mp3\n",
        "1\t2\t3\t4\t5\t6\t7\t-1\t-1\tT\tA\tAl\tAA\t\t/many.mp3\t\n",
        "1\t2\t3\t99999999999\t5\t6\t7\t-1\t-1\tT\tA\tAl\tAA\t\t/big.mp3\n",
        "1\t2\t3\tx\t5\t6\t7\t-1\t-1\tT\tA\tAl\tAA\t\t/letter.mp3\n",
        "1\t2\t3\t4\t5\t6\t7\t10\t10\tT\tA\tAl\tAA\t/a.cue\t/empty.mp3\n",
        "1\t2\t3\t4\t5\t6\t7\t10\t20\tT\tA\tAl\tAA\t\t/nosheet.mp3\n",
        "\n",
        "1\t2\t3\t-1\t5\t6\t7\t10\t20\tT\tA\tAl\tAA\t/a.cue\t/ok.mp3" };
    for (int head = 0; head < 2; head++) {
        FILE *f = fopen(test_tmp("cache/mp3_player/tags"), "w");
        fputs(head ? "mp3_player tags 1\n" : "mp3_player tags 0\n", f);
        for (size_t k = 0; k < sizeof(LINES) / sizeof(LINES[0]); k++) fputs(LINES[k], f);
        fclose(f);
        lib_load();
        CHECK(g_lib.n == (head ? 2 : 0), "of ten lines %d are good", g_lib.n);
    }
    unlink(test_tmp("cache/mp3_player/tags"));
    lib_load();
    CHECK(g_lib.n == 0 && lib_find("/ok.mp3", NULL) < 0, "no file");
}

int main(void) {
    snprintf(g_top, sizeof(g_top), "%s", test_tmp("music"));
    mkdir(g_top, 0700);
    setenv("XDG_CACHE_HOME", test_tmp("cache"), 1);
    setenv("XDG_CONFIG_HOME", test_tmp("config"), 1);
    test_cache();
    test_damage();
    test_folders();
    pl_clear();
    lib_clear();
    return test_done("library");
}
