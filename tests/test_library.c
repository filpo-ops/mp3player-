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

/* Play from a second to another as the main loop sees it; how often that counted */
static int hear(double from, double to, double dur) {
    int n = 0;
    for (double at = from; at <= to; at += 0.25) n += lib_heard(at, dur, 0);
    return n;
}

static void test_plays(void) {
    lib_heard(0, 100, 1);
    CHECK(hear(0, 49, 100) == 0 && hear(49, 51, 100) == 1 && hear(51, 100, 100) == 0, "half of a track counts, once");
    CHECK(hear(0, 49, 100) == 0 && hear(49, 100, 100) == 1, "and once more when it starts over");
    lib_heard(0, 100, 1);
    CHECK(hear(0, 10, 100) == 0 && hear(80, 100, 100) == 0, "a skip is not heard");
    lib_heard(0, 3600, 1);
    CHECK(hear(0, 239, 3600) == 0 && hear(239, 241, 3600) == 1, "four minutes of a long one do");
    lib_heard(0, 100, 1);
    hear(0, 40, 100);
    lib_heard(0, 100, 1);
    CHECK(hear(0, 40, 100) == 0, "another track starts from nothing");

    /* Favourites and plays stay through runs, and with a file that moves; and are shown for
     * files that are in no folder of the library */
    pl_clear();
    lib_clear();
    mkdir(in("fav"), 0700);
    song(in("fav/a.mp3"), (Song){ .title = "A", .secs = 30 });
    song(in("fav/b.mp3"), (Song){ .title = "B", .secs = 31 });
    song(in("lone.mp3"), (Song){ .title = "Lone", .secs = 32 });
    lib_folder_add(in("fav"));
    lib_sync();
    read_all();
    pl_append(in("lone.mp3"));
    int a = lib_find(in("fav/a.mp3"), NULL), lone = lib_of_item(0);
    long long added = g_lib.t[a].added -= 1000;
    g_lib.tags_unsaved = 1;
    CHECK(lib_of_item(1) < 0 && lib_of_item(-1) < 0 && lone >= 0 && !lib_shows(&g_lib.t[lone]), "a file in the list only");
    CHECK(lib_like(a) == 1 && lib_like(lone) == 1 && lib_pending(), "two favourites, one to be read");
    lib_played(a, 1700000000);
    lib_played(a, 1700000100);
    lib_played(lone, 1700000200);
    CHECK(read_all() == 1 && lib_shows(&g_lib.t[lone]), "it shows");
    lib_save();
    pl_clear();
    rename(in("fav/a.mp3"), in("fav/moved.mp3"));
    lib_load();
    lone = lib_find(in("lone.mp3"), NULL);
    CHECK(lone >= 0 && lib_shows(&g_lib.t[lone]) && g_lib.t[lone].plays == 1, "it shows in the next run too");
    lib_sync();
    read_all();
    int m = lib_find(in("fav/moved.mp3"), NULL);
    CHECK(m >= 0 && g_lib.t[m].liked && g_lib.t[m].plays == 2 && g_lib.t[m].played == 1700000100 && g_lib.t[m].added == added,
          "a file that moved keeps its plays: %d", m >= 0 ? g_lib.t[m].plays : -1);
    CHECK(lib_like(m) == 0 && lib_like(-1) == 0 && lib_like(g_lib.n) == 0, "no favourite any more");

    /* They outlast the tags, which can be thrown away, and the files */
    unlink(in("fav/b.mp3"));
    lib_save();
    unlink(test_tmp("cache/mp3_player/tags"));
    FILE *f = fopen(test_tmp("config/mp3_player/library"), "a");
    fputs("track\t1\t5\t9\t-1\t/gone.mp3\ntrack\t2\t5\t9\t-1\t/bad.mp3\ntrack\t1\t5\t9\t-1\nfolder\trelative\nnonsense\n", f);
    fclose(f);
    lib_load();
    m = lib_find(in("fav/moved.mp3"), NULL);
    CHECK(g_lib.n == 3 && m >= 0 && g_lib.t[m].plays == 2 && g_lib.dir_n == 1, "without the tags: %d", g_lib.n);
    lib_sync();
    read_all();
    int gone = lib_find("/gone.mp3", NULL);
    CHECK(gone >= 0 && !lib_shows(&g_lib.t[gone]) && !lib_pending() && here() == 1, "a favourite that is gone does not show");
    g_lib.own_unsaved = 1;
    lib_save();
    lib_load();
    gone = lib_find("/gone.mp3", NULL);
    CHECK(gone >= 0 && g_lib.t[gone].plays == 5 && g_lib.t[gone].liked, "but is not forgotten");
}

/* The shown tracks in order, as "artist/year album: titles; ..." */
static const char *albums(void) {
    static char out[4096];
    int at[64], n = 0, was = -1;
    size_t len = 0;
    out[0] = '\0';
    lib_index();
    for (int i = 0; i < g_lib.n && n < 64; i++) if (lib_shows(&g_lib.t[i])) at[n++] = i;
    for (int i = 1; i < n; i++)
        for (int k = i; k > 0 && lib_order(at[k - 1], at[k]) > 0; k--) { int t = at[k]; at[k] = at[k - 1]; at[k - 1] = t; }
    for (int i = 0; i < n; i++) {
        const LibTrack *t = &g_lib.t[at[i]];
        if (t->album_at != was) {
            was = t->album_at;
            len += (size_t)snprintf(out + len, sizeof(out) - len, "%s%s/%d %s:", i ? "; " : "", lib_by(t), g_lib.albums[was].year, t->album);
        }
        len += (size_t)snprintf(out + len, sizeof(out) - len, " %s", t->title);
    }
    return out;
}

static void test_albums(void) {
    static const struct { const char *path; Song s; } SONGS[] = {
        /* two discs in two folders, tracks from 1 on both, one with a guest */
        { "m/x/cd1/b.mp3", { "One", "Xa", "Big", NULL, "2001", "1", "1/2", 1 } },
        { "m/x/cd1/a.mp3", { "Two", "Xa", "big", NULL, "2001", "2", "1/2", 1 } },
        { "m/x/cd1/c.mp3", { "Ten", "Xa feat. Yo", "Big", NULL, "2003", "10", "1/2", 1 } },
        { "m/x/cd2/a.mp3", { "Three", "xa", "Big", NULL, "2001", "1", "2/2", 1 } },
        /* an earlier and a nameless album of theirs */
        { "m/x/early/1.mp3", { "Old", "Xa", "Zed", NULL, "1999-01-01", "1", NULL, 1 } },
        { "m/x/late/1.mp3", { "When", "Xa", "Abc", NULL, NULL, "1", NULL, 1 } },
        { "m/x/2.mp3", { "Loose 2", "Xa", NULL, NULL, NULL, NULL, NULL, 1 } },
        { "m/x/10.mp3", { "Loose 10", "Xa", NULL, NULL, NULL, "1", NULL, 1 } },
        /* a compilation, once with an album artist for some, once without */
        { "m/mix/1.mp3", { "Mix 1", "Ann", "Mix", NULL, "2010", "1", NULL, 1 } },
        { "m/mix/2.mp3", { "Mix 2", "Bob", "Mix", NULL, "2010", "2", NULL, 1 } },
        { "m/dj/1.mp3", { "Set 1", "Ann", "Set", "Dj", "2011", "1", NULL, 1 } },
        { "m/dj/2.mp3", { "Set 2", "Bob", "Set", NULL, "2011", "2", NULL, 1 } },
        /* the same album name by another, in a folder of its own */
        { "m/y/1.mp3", { "Y Big", "Yo", "Big", NULL, "2005", "1", NULL, 1 } },
        { "m/none.mp3", { NULL, NULL, NULL, NULL, NULL, NULL, NULL, 1 } } };
    static const char *const DIRS[] = { "m", "m/x", "m/x/cd1", "m/x/cd2", "m/x/early", "m/x/late", "m/mix", "m/dj", "m/y" };
    static const char WANT[] = "Dj/2011 Set: Set 1 Set 2; Various Artists/2010 Mix: Mix 1 Mix 2; Xa/1999 Zed: Old; Xa/2001 Big: One Two Ten Three; "
                               "Xa/0 Abc: When; Xa/0 : Loose 2 Loose 10; Yo/2005 Big: Y Big; /0 : ";
    lib_clear();
    pl_clear();
    lib_index();
    CHECK(g_lib.albums_n == 0, "no albums in an empty library");
    for (size_t k = 0; k < sizeof(DIRS) / sizeof(DIRS[0]); k++) mkdir(in(DIRS[k]), 0700);
    for (size_t k = 0; k < sizeof(SONGS) / sizeof(SONGS[0]); k++) song(in(SONGS[k].path), SONGS[k].s);
    lib_folder_add(in("m"));
    lib_sync();
    read_all();
    CHECK(!strcmp(albums(), WANT), "albums:\n%s\nnot\n%s", albums(), WANT);
    CHECK(g_lib.albums_n == 8, "eight albums: %d", g_lib.albums_n);

    /* The list sorted the same way; what is not read yet goes last */
    pl_append(in("m/unread.mp3"));
    pl_append(in("m/x/cd2/a.mp3"));
    pl_append(in("m/x/cd1/c.mp3"));
    pl_append(in("m/dj/2.mp3"));
    pl_append(in("m/x/cd1/a.mp3"));
    g_pl.cur = 1;
    pl_sort(PL_SORT_ALBUM);
    CHECK(!strcmp(g_pl.it[0].label, "Bob - Set 2") && !strcmp(g_pl.it[1].label, "Xa - Two") && !strcmp(g_pl.it[2].label, "Xa feat. Yo - Ten") &&
          !strcmp(g_pl.it[3].label, "xa - Three") && !strcmp(g_pl.it[4].label, "unread") && g_pl.cur == 3, "a list by album: %s, %s, %s, %s, %s",
          g_pl.it[0].label, g_pl.it[1].label, g_pl.it[2].label, g_pl.it[3].label, g_pl.it[4].label);
    pl_clear();
    PlCue cue = { .sheet = (char *)in("m/y/y.cue"), .number = 2, .start = 75, .end = 150, .title = "Second", .performer = "Yo", .album = "Big" };
    pl_append_cue(in("m/y/1.mp3"), &cue);
    cue = (PlCue){ .sheet = cue.sheet, .number = 1, .start = 0, .end = 75, .title = "First", .performer = "Yo", .album = "Big" };
    pl_append_cue(in("m/y/1.mp3"), &cue);
    pl_sort(PL_SORT_ALBUM);
    CHECK(!strcmp(g_pl.it[0].label, "Yo - First"), "a sheet's tracks by album: %s", g_pl.it[0].label);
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
    test_plays();
    test_albums();
    pl_clear();
    lib_clear();
    return test_done("library");
}
