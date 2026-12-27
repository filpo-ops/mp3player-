/* The library panel: the rows of its views, going into them and back, and playing from it */
#include "test.h"
#include "song.h"
#include "browser.h"
#include "engine.h"
#include "input.h"
#include "libpanel.h"
#include "library.h"
#include "playlist.h"
#include "plpanel.h"

static char g_top[640];

static const char *in(const char *name) {
    static char ring[8][1024];
    static int k;
    char *p = ring[k++ % 8];
    snprintf(p, 1024, "%s/%s", g_top, name);
    return p;
}

/* The rows as "name (tracks)|..." */
static const char *rows(void) {
    static char out[4096];
    size_t len = 0;
    out[0] = '\0';
    libp_update();
    for (int i = 0; i < g_libp.n && len < 3500; i++) {
        const LibRow *r = &g_libp.row[i];
        const LibTrack *t = r->kind == ROW_FOLDER ? NULL : &g_lib.t[g_libp.track[r->at]];
        const char *name = !t ? strrchr(g_lib.dir[r->at], '/') + 1 : r->kind == ROW_ARTIST ? lib_by(t) : r->kind == ROW_ALBUM ? t->album : t->title;
        len += (size_t)snprintf(out + len, sizeof(out) - len, "%s%s", i ? "|" : "", name);
        if (t && r->kind != ROW_TRACK) len += (size_t)snprintf(out + len, sizeof(out) - len, " (%d)", r->n);
    }
    return out;
}

#define ROWS(want, what) do { char got_[4096]; snprintf(got_, sizeof(got_), "%s", rows()); CHECK(!strcmp(got_, want), "%s: %s", what, got_); } while (0)

static int track(const char *name) { return lib_find(in(name), NULL); }

static void make_library(void) {
    static const struct { const char *path; Song s; } SONGS[] = {
        { "m/a1.mp3", { "Zoo", "Ann", "First", NULL, "2001", "1", NULL, 1 } },
        { "m/a2.mp3", { "Apple", "Ann", "First", NULL, "2001", "2", NULL, 1 } },
        { "m/a3.mp3", { "Mid", "Ann", "Early", NULL, "1990", "1", NULL, 1 } },
        { "m/b1.mp3", { "Beta", "Bob", "Only", NULL, "2010", "1", NULL, 1 } },
        { "m/b2.mp3", { "beta 2", "Bob", "Only", NULL, "2010", "2", NULL, 1 } } };
    mkdir(in("m"), 0700);
    for (size_t k = 0; k < sizeof(SONGS) / sizeof(SONGS[0]); k++) song(in(SONGS[k].path), SONGS[k].s);
    lib_folder_add(in("m"));
    lib_sync();
    while (lib_read_next()) { }
}

static void test_views(void) {
    libp_set_view(LIB_ARTISTS);
    ROWS("Ann (3)|Bob (2)", "artists");
    libp_enter(0);
    ROWS("Early (1)|First (2)", "an artist's albums, by year");
    libp_enter(1);
    ROWS("Zoo|Apple", "an album's tracks, by number");
    CHECK(libp_back() && g_libp.level == 1 && g_libp.sel == 1, "back to the album");
    CHECK(libp_back() && g_libp.level == 0 && g_libp.sel == 0 && !libp_back(), "back to the artist, and no further");

    libp_set_view(LIB_ALBUMS);
    ROWS("Early (1)|First (2)|Only (2)", "albums by name");
    libp_enter(2);
    ROWS("Beta|beta 2", "tracks of one");
    CHECK(libp_back() && g_libp.level == 0 && g_libp.sel == 2, "back to the albums");

    libp_set_view(LIB_TRACKS);
    ROWS("Apple|Beta|beta 2|Mid|Zoo", "tracks by name");

    libp_set_view(LIB_LIKED);
    ROWS("", "no favourites");
    lib_like(track("m/b1.mp3"));
    lib_like(track("m/a2.mp3"));
    ROWS("Apple|Beta", "favourites");
    libp_set_view(LIB_TOP);
    ROWS("", "nothing played");
    lib_played(track("m/a1.mp3"), 100);
    lib_played(track("m/b1.mp3"), 200);
    lib_played(track("m/a3.mp3"), 50);
    lib_played(track("m/a3.mp3"), 60);
    ROWS("Mid|Beta|Zoo", "most played, then latest");

    /* The newest albums: by when they came, or else by their files' time */
    libp_set_view(LIB_NEW);
    for (int i = 0; i < g_lib.n; i++) { g_lib.t[i].added = 1000; g_lib.t[i].mtime = 5; }
    g_lib.t[track("m/b2.mp3")].added = 2000;
    g_lib.t[track("m/a1.mp3")].mtime = 7;
    g_lib.rev++;
    ROWS("Only (2)|First (2)|Early (1)", "newest");

    libp_set_view(-1);
    CHECK(g_libp.view == LIB_FOLDERS, "round to the last view");
    ROWS("m", "folders");
    libp_enter(0);
    CHECK(g_libp.level == 0, "a folder is not gone into");
    libp_set_view(LIB_VIEWS);
    CHECK(g_libp.view == LIB_ARTISTS, "and to the first");
}

static void test_play(void) {
    pthread_mutex_lock(&g_lock);
    /* An album's second track: the list is the album, and that plays */
    libp_set_view(LIB_ALBUMS);
    libp_enter(1);
    pl_append("/before.mp3");
    libp_enter(1);
    CHECK(g_pl.n == 2 && !strcmp(g_pl.it[1].path, in("m/a2.mp3")) && !strcmp(g_pl.it[0].label, "Ann - Zoo"), "the list is the album: %d", g_pl.n);
    pl_clear();
    libp_set_view(LIB_ARTISTS);
    libp_play_all();
    CHECK(g_pl.n == 5 && !strcmp(g_pl.it[0].label, "Ann - Mid") && !strcmp(g_pl.it[4].label, "Bob - beta 2"), "all of it, in order");
    libp_enter(1);
    libp_add_all();
    CHECK(g_pl.n == 7 && !strcmp(g_pl.it[6].label, "Bob - beta 2"), "Bob's added: %d", g_pl.n);

    /* Play next: from the list where it is there, else it is added */
    pl_clear();
    pl_append(in("m/b2.mp3"));
    libp_play_next(0);
    CHECK(g_pl.n == 2 && g_pl.queue_n == 2 && g_pl.queue[0] == 1 && g_pl.queue[1] == 0, "play next: %d in the list, %d in the queue", g_pl.n, g_pl.queue_n);

    /* A track that can be read plays; and a sheet's tracks go to the list as such */
    char cwd[512], from[600];
    CHECK(getcwd(cwd, sizeof(cwd)) != NULL, "where are we");
    snprintf(from, sizeof(from), "%s/tests/data/tones_44.mp3", cwd);
    mkdir(in("s"), 0700);
    CHECK(symlink(from, in("s/t.mp3")) == 0, "a link");
    FILE *f = fopen(in("s/t.cue"), "w");
    fputs("PERFORMER \"P\"\nTITLE \"Sheet\"\nFILE \"t.mp3\" MP3\nTRACK 01 AUDIO\nTITLE \"S1\"\nINDEX 01 00:00:00\nTRACK 02 AUDIO\nTITLE \"S2\"\nINDEX 01 00:00:30\n", f);
    fclose(f);
    lib_folder_add(in("s"));
    lib_sync();
    while (lib_read_next()) { }
    g_eng.paused = 1;
    libp_set_view(LIB_ARTISTS);
    ROWS("Ann (3)|Bob (2)|P (2)", "with the sheet's");
    libp_enter(2);
    libp_enter(0);
    ROWS("S1|S2", "its tracks");
    libp_enter(1);
    CHECK(!g_eng.paused && g_pl.cur == 1 && pl_item_is(1, &g_eng.trk) && !strcmp(g_eng.trk.tags.album, "Sheet"), "the second one plays: %s", g_eng.trk.title);
    CHECK(lib_of_track(&g_eng.trk) == g_libp.track[1], "and the library knows it");
    pthread_mutex_unlock(&g_lock);
}

static void click(int button, const GuiRect *r, int dx, int dy) { handle_mouse_click(button, r->x + dx, r->y + dy); }

static void test_input(void) {
    pthread_mutex_lock(&g_lock);
    g_lib.sync_due = 0;
    g_pl_open = 1;
    handle_key('j');
    CHECK(g_libp.open && !g_pl_open && g_lib.sync_due, "J opens it in place of the list, and has the folders looked at");
    g_lib.sync_due = 0;
    handle_key('1');
    handle_key(0xFF54);
    CHECK(g_libp.sel == 1, "Down");
    handle_key(0xFF53);
    CHECK(g_libp.level == 1 && !strcmp(g_libp.artist, "Bob"), "Right goes into an artist");
    handle_key(0xFF0D);
    CHECK(g_libp.level == 2 && !strcmp(g_libp.album, "Only"), "Enter into an album");
    pl_clear();
    handle_key(0xFF53);
    CHECK(!g_pl.n, "Right does not play");
    handle_key('u');
    CHECK(g_pl.n == 1 && g_pl.queue_n == 1, "U: play next");
    handle_key(0xFF0D);
    CHECK(g_pl.n == 2, "Enter plays");
    handle_key(0xFF51);
    handle_key(0xFF08);
    CHECK(g_libp.level == 0 && g_libp.sel == 1 && input_pop() == 0, "Left and Backspace go back, and do not seek");
    handle_key(' ');
    CHECK(input_pop() == ACT_PLAY_PAUSE, "Space still plays and pauses");
    handle_key(0xFF09);
    CHECK(g_libp.view == LIB_ALBUMS, "Tab");
    handle_key(0xFE20);
    handle_key(0xFE20);
    CHECK(g_libp.view == LIB_FOLDERS, "Shift+Tab");

    click(1, &R_LB_VIEWS, 10, LIB_TRACKS * 14 + 5);
    CHECK(g_libp.view == LIB_TRACKS, "a click on a view");
    click(1, &R_LB_VIEWS, 10, 5);
    click(1, &R_LB_LIST, 50, 5);
    CHECK(g_libp.level == 1 && !strcmp(g_libp.artist, "Ann"), "on a row");
    CHECK(handle_mouse_click(1, R_LB_LIST.x + 50, R_LB_LIST.y + 130) == 0, "below the rows the window can be dragged");
    click(1, &R_LB_BACK, 5, 5);
    CHECK(g_libp.level == 0, "BACK");
    click(1, &R_LB_LIST, 50, 5);
    click(3, &R_LB_LIST, 50, 5);
    CHECK(g_libp.level == 0, "the right button goes back too");
    pl_clear();
    click(1, &R_LB_ADD, 5, 5);
    CHECK(g_pl.n == g_libp.tracks && g_pl.n > 4, "ADD ALL: %d", g_pl.n);
    click(1, &R_LB_PLAY, 5, 5);
    CHECK(g_pl.n == g_libp.tracks, "PLAY ALL: %d", g_pl.n);
    click(2, &R_LB_LIST, 50, 2 * 14 + 5);   /* (the others are no real music) */
    CHECK(g_pl.queue_n == 2, "the middle button: play next");
    click(1, &R_LB_CLOSE, 5, 5);
    CHECK(!g_libp.open, "closed");
    g_pl_open = 1;
    pl_clear();
    click(1, &R_PL_LIBRARY, 5, 5);
    CHECK(g_libp.open && !g_pl_open, "opened from the list");
    handle_key('l');
    handle_key('e');
    CHECK(!g_libp.open, "another panel takes its place");
    handle_key('e');
    handle_key('j');
    memset(g_fb, 0, sizeof(g_fb));
    for (int v = 0; v < LIB_VIEWS; v++) { libp_set_view(v); gui_library(-1); }
    CHECK(g_fb[(R_LB_LIST.y + 5) * GUI_W + R_LB_LIST.x + 300] != 0, "it is drawn");
    handle_key(0xFF1B);
    while (input_pop()) { }
    CHECK(!g_libp.open, "Esc");
    pthread_mutex_unlock(&g_lock);
}

static void type(const char *text) { for (; *text; text++) handle_key((uint8_t)*text); }

static void test_search(void) {
    pthread_mutex_lock(&g_lock);
    g_libp.open = 1;
    libp_set_view(LIB_FOLDERS);
    handle_key('/');
    type("bob");
    ROWS("Beta|beta 2", "by artist");
    type(" 2");
    ROWS("beta 2", "and title");
    handle_key(0xFF08);
    type("j");
    ROWS("", "nothing found");
    CHECK(g_libp.typing && g_libp.open && !input_pop(), "letters are only text");
    for (int k = 0; k < 9; k++) handle_key(0xFF08);
    type("ann");
    ROWS("Mid|Zoo|Apple", "in the order of the albums");
    handle_key(0xFF54);
    CHECK(g_libp.sel == 1, "Down while typing");
    pl_clear();
    handle_key(0xFF0D);
    CHECK(g_pl.n == 3 && !g_libp.typing && g_libp.n == 3, "Enter plays from there, and the search stays");
    handle_key('2');
    CHECK(g_libp.view == LIB_ALBUMS && !g_libp.filter[0], "another view ends it");
    handle_key('/');
    type("ann");
    handle_key(0xFF1B);
    CHECK(g_libp.open && !g_libp.filter[0] && !g_libp.typing && g_libp.view == LIB_ALBUMS && g_libp.n > 3, "so does Esc");
    for (int k = 0; k < 200; k++) handle_key(k ? 'x' : '/');
    CHECK(strlen(g_libp.filter) == sizeof(g_libp.filter) - 1, "it has an end");
    handle_key(0xFF1B);
    handle_key(0xFF1B);
    CHECK(!g_libp.open, "a second Esc closes the panel");
    pthread_mutex_unlock(&g_lock);
}

static void test_favourites(void) {
    pthread_mutex_lock(&g_lock);
    int a = track("m/b1.mp3"), b = track("m/b2.mp3");
    g_lib.t[a].liked = g_lib.t[b].liked = 0;
    snprintf(g_eng.trk.path, sizeof(g_eng.trk.path), "%s", in("m/b1.mp3"));
    g_eng.trk.range[0] = g_eng.trk.range[1] = 0;
    pl_clear();
    g_pl_open = g_libp.open = 0;
    handle_key('h');
    CHECK(g_lib.t[a].liked, "H: the playing track, also when it is in no list");
    pl_append(in("m/b1.mp3"));
    pl_append(in("m/b2.mp3"));
    g_pl_open = 1;
    pl_update_filter();
    g_pl_sel = 1;
    handle_key('h');
    CHECK(g_lib.t[a].liked && g_lib.t[b].liked, "the list's selected row");
    handle_key('h');
    CHECK(!g_lib.t[b].liked, "and once more, no longer");
    g_pl_open = 0;
    g_libp.open = 1;
    libp_set_view(LIB_ARTISTS);
    handle_key('h');
    CHECK(g_lib.t[a].liked && !g_lib.t[b].liked, "an artist is none");
    libp_set_view(LIB_LIKED);
    CHECK(g_libp.n >= 1, "among the favourites");
    int n = g_libp.n;
    libp_select(0);
    handle_key('h');
    libp_update();
    CHECK(g_libp.n == n - 1, "a row that is none any more goes");
    g_lib.t[track("m/a2.mp3")].liked = 1;   /* as it was */
    g_libp.open = 0;
    pl_clear();
    pthread_mutex_unlock(&g_lock);
}

static void test_choose_folder(void) {
    pthread_mutex_lock(&g_lock);
    mkdir(in("n"), 0700);
    mkdir(in("n/deep"), 0700);
    song(in("n/deep/n.mp3"), (Song){ "N", "Nia", "Nn", NULL, NULL, NULL, NULL, 1 });
    int before = g_lib.dir_n;
    g_libp.open = 1;
    libp_set_view(LIB_ARTISTS);
    handle_key(0xFFFF);
    CHECK(g_lib.dir_n == before && !g_lib.t[0].gone, "Delete takes nothing but folders out");
    snprintf(g_fbrowse.dir, sizeof(g_fbrowse.dir), "%s", in("n"));
    libp_set_view(LIB_FOLDERS);
    click(1, &R_LB_FOLDER, 5, 5);
    CHECK(!g_libp.open && g_fbrowse.open && g_fbrowse.purpose == 2 && g_fbrowse.n == 2, "ADD FOLDER opens the browser: %d", g_fbrowse.n);
    click(1, &R_FB_ALL, 5, 5);
    CHECK(g_libp.open && !g_fbrowse.open && g_lib.dir_n == before + 1 && g_lib.sync_due, "ADD THIS");
    lib_sync();
    while (lib_read_next()) { }
    ROWS("m|s|n", "the folders");
    CHECK(track("n/deep/n.mp3") >= 0 && lib_shows(&g_lib.t[track("n/deep/n.mp3")]), "with all in them");
    click(1, &R_LB_LIST, R_LB_LIST.w - 8, 2 * 14 + 5);
    ROWS("m|s", "one taken out");
    CHECK(!lib_shows(&g_lib.t[track("n/deep/n.mp3")]) && access(in("n/deep/n.mp3"), F_OK) == 0, "its files are still there");
    handle_key('o');
    CHECK(g_fbrowse.open && g_fbrowse.purpose == 0 && !g_libp.open, "O opens files again");
    handle_key('o');
    pthread_mutex_unlock(&g_lock);
}

static void test_growing(void) {
    /* The selected row stays selected while others come in before it */
    libp_set_view(LIB_ARTISTS);
    libp_select(1);
    song(in("m/aa.mp3"), (Song){ "New", "Aaron", "N", NULL, NULL, NULL, NULL, 1 });
    lib_sync();
    while (lib_read_next()) { }
    ROWS("Aaron (1)|Ann (3)|Bob (2)|P (2)", "one more");
    CHECK(g_libp.sel == 2, "still on Bob: %d", g_libp.sel);
    libp_select(99);
    CHECK(g_libp.sel == 3, "no further than the last");
    lib_folder_remove(0);
    ROWS("Ann (3)|Bob (1)|P (2)", "without a folder, but what was played or is a favourite");
    CHECK(g_libp.sel == 2, "on the same one: %d", g_libp.sel);
    lib_clear();
    ROWS("", "nothing left");
    CHECK(g_libp.sel == 0 && g_libp.scroll == 0, "at the top");
}

int main(void) {
    snprintf(g_top, sizeof(g_top), "%s", test_tmp("music"));
    mkdir(g_top, 0700);
    make_library();
    test_views();
    test_play();
    test_input();
    test_search();
    test_favourites();
    test_choose_folder();
    test_growing();
    pthread_mutex_lock(&g_lock);
    track_free(&g_eng.trk);
    pthread_mutex_unlock(&g_lock);
    pl_clear();
    return test_done("libpanel");
}
