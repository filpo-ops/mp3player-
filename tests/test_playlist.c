/* The playlist: name order, file URLs, adding folders, and every way of walking it */
#include "test.h"
#include "engine.h"
#include "playlist.h"
#include "plpanel.h"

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

static void write_file(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (f) { fputs(text, f); fclose(f); }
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

    /* An M3U8 list: a byte order mark, Windows line ends and backslashes, a file URL,
     * a Latin-1 name, a stream and a missing file passed over, and the labels and
     * lengths of #EXTINF lines */
    char lname[800], text[2048], latin[800];
    snprintf(latin, sizeof(latin), "%s/Sigur R\xC3\xB3s.mp3", dir);
    touch(latin);
    snprintf(lname, sizeof(lname), "%s/list.m3u8", dir);
    snprintf(text, sizeof(text), "\xEF\xBB\xBF#EXTM3U\r\n#EXTINF:123,Artist - Song\r\n10 End.flac\r\n"
             "#EXTINF:-1 tvg-name=\"a,b\",Radio\r\nhttp://example.com/stream.mp3\r\n\r\nDisc 2\\1 More.aiff\r\n"
             "file://%s/01%%20Intro.mp3\r\nmissing.mp3\r\nSigur R\xF3s.mp3\r\n", dir);
    write_file(lname, text);
    pl_clear();
    CHECK(pl_add_path(lname, 1, 1, 0) == 4 && g_pl.n == 0, "counting a list");
    CHECK(pl_add_path(lname, 1, 0, 0) == 4, "adding a list");
    CHECK(!strcmp(labels(), "10 End.flac|1 More.aiff|01 Intro.mp3|Sigur R\xC3\xB3s.mp3"), "list order: %s", labels());
    CHECK(g_pl.n == 4 && !strcmp(g_pl.it[0].label, "Artist - Song") && g_pl.it[0].secs == 123, "#EXTINF: '%s' %d",
          g_pl.it[0].label, g_pl.it[0].secs);
    CHECK(g_pl.n == 4 && !strcmp(g_pl.it[1].label, "1 More") && g_pl.it[1].secs == -1,
          "a stream's label stays with it: '%s'", g_pl.it[1].label);
    pl_clear();
    CHECK(pl_add_path(dir, 1, 0, 0) == 5, "a folder leaves out the list in it");

    /* PLS, with a path from the root; and a list naming itself and another list stops */
    char pname[800], sname[800];
    snprintf(pname, sizeof(pname), "%s/radio.pls", dir);
    snprintf(text, sizeof(text), "[playlist]\nFile1=2 Middle.wav\nTitle1=Mid\nLength1=42\nFile2=%s/01 Intro.mp3\n"
             "NumberOfEntries=2\nVersion=2\n", dir);
    write_file(pname, text);
    pl_clear();
    CHECK(pl_add_path(pname, 1, 0, 0) == 2 && !strcmp(labels(), "2 Middle.wav|01 Intro.mp3"), "PLS: %s", labels());
    CHECK(g_pl.n == 2 && !strcmp(g_pl.it[0].label, "Mid") && g_pl.it[0].secs == 42 && g_pl.it[1].secs == -1,
          "PLS title and length: '%s' %d", g_pl.it[0].label, g_pl.it[0].secs);
    snprintf(sname, sizeof(sname), "%s/self.m3u", dir);
    write_file(sname, "self.m3u\nradio.pls\n");
    pl_clear();
    int got = pl_add_path(sname, 1, 0, 0);
    CHECK(got > 0 && got <= 16 && g_pl.n == got, "a list naming itself: %d tracks", got);

    /* Saving: names from the list's folder (a ./ before one that looks like a
     * comment), the rest whole; read back, the same list */
    char hit[800], outside[800], saved[800], dir_common[1024];
    snprintf(hit, sizeof(hit), "%s/#1 Hit.mp3", dir);
    snprintf(outside, sizeof(outside), "%s", test_tmp("outside.flac"));
    snprintf(saved, sizeof(saved), "%s/saved.m3u8", dir);
    touch(hit);
    touch(outside);
    pl_clear();
    snprintf(path, sizeof(path), "%s/01 Intro.mp3", dir);
    pl_append(path);
    pl_append(hit);
    snprintf(path, sizeof(path), "%s/Disc 2/1 More.aiff", dir);
    pl_append(path);
    snprintf(g_pl.it[0].label, sizeof(g_pl.it[0].label), "A - B");
    g_pl.it[0].secs = 61;
    pl_common_dir(dir_common, sizeof(dir_common));
    CHECK(!strcmp(dir_common, dir), "common folder: '%s'", dir_common);
    pl_append(outside);
    pl_common_dir(dir_common, sizeof(dir_common));
    CHECK(!strcmp(dir_common, t_dir), "common folder with one outside: '%s'", dir_common);
    CHECK(pl_save_m3u(saved) == 4, "saving four tracks");
    FILE *f = fopen(saved, "rb");
    size_t len = f ? fread(text, 1, sizeof(text) - 1, f) : 0;
    if (f) fclose(f);
    text[len] = '\0';
    char want[2048];
    snprintf(want, sizeof(want), "#EXTM3U\n#EXTINF:61,A - B\n01 Intro.mp3\n#EXTINF:-1,#1 Hit\n./#1 Hit.mp3\n"
             "#EXTINF:-1,1 More\nDisc 2/1 More.aiff\n#EXTINF:-1,outside\n%s\n", outside);
    CHECK(!strcmp(text, want), "the saved list:\n%s", text);
    pl_clear();
    CHECK(pl_add_path(saved, 1, 0, 0) == 4 && g_pl.n == 4 && !strcmp(g_pl.it[1].path, hit) &&
          !strcmp(g_pl.it[3].path, outside) && g_pl.it[0].secs == 61 && !strcmp(g_pl.it[0].label, "A - B"),
          "read back: %s", labels());
    unlink(hit);
    unlink(saved);

    /* Opening a list makes it the list, from its first track */
    pl_set_folder(pname);
    CHECK(g_pl.n == 2 && g_pl.cur == 0, "opening a list: %d items, at %d", g_pl.n, g_pl.cur);
    unlink(lname);
    unlink(pname);
    unlink(sname);
    unlink(latin);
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

    /* pl_walk(..., commit=0) at end of shuffle round must NOT mutate g_pl.order or g_pl.pos */
    g_shuffle = 1;
    g_repeat = REPEAT_ALL;
    g_pl.cur = 0;
    g_pl.order_n = 0;
    (void)pl_walk(1, 1, 1); /* initialize order */
    g_pl.pos = g_pl.n - 1;
    int saved_order[4];
    memcpy(saved_order, g_pl.order, sizeof(saved_order));
    int peek = pl_walk(1, 1, 0);
    CHECK(peek == -1 && g_pl.pos == g_pl.n - 1 && !memcmp(saved_order, g_pl.order, sizeof(saved_order)),
          "shuffle peek at round end does not reshuffle (peek=%d, pos=%d)", peek, g_pl.pos);

    /* pl_show_current() clamps scroll >= 0 when cur < 4 */
    g_pl.scroll = 10;
    g_pl.cur = 1;
    pl_show_current();
    CHECK(g_pl.scroll == 0, "pl_show_current clamps scroll >= 0 (%d)", g_pl.scroll);

    /* Search filtering in pl_update_filter() */
    snprintf(g_pl_filter, sizeof(g_pl_filter), "3.mp3");
    pl_update_filter();
    CHECK(g_pl_matched_n == 1 && !strcmp(g_pl.it[g_pl_matches[0]].path, "/m/3.mp3"),
          "pl_update_filter matches '3.mp3' (%d matches)", g_pl_matched_n);
    g_pl_filter[0] = '\0';
    pl_update_filter();

    /* url_to_path edge cases */
    {
        char out[32];
        CHECK(url_to_path("FILE:///a%20b.mp3", 17, out, sizeof(out)) && !strcmp(out, "/a b.mp3"),
              "FILE:// uppercase accepted ('%s')", out);
        CHECK(!url_to_path("file://remotehost/a.mp3", 23, out, sizeof(out)),
              "file:// remote host rejected");
        CHECK(url_to_path("file:///a%+5b.mp3", 17, out, sizeof(out)) && !strcmp(out, "/a%+5b.mp3"),
              "non-hex %%+5 stays literal ('%s')", out);
        CHECK(!url_to_path("file:///abcdefghijklmnopqrstuvwxyz0123456789.mp3", 46, out, 16),
              "url_to_path fails cleanly on truncation");
    }

    /* Track reordering (pl_move), sorting (pl_sort), and Play Next queue (pl_queue_*) */
    pl_clear();
    g_shuffle = 0;
    g_repeat = REPEAT_ALL;
    pl_append("/m/z_file.mp3"); snprintf(g_pl.it[0].label, sizeof(g_pl.it[0].label), "Charlie - Beta"); g_pl.it[0].secs = 240;
    pl_append("/m/a_file.mp3"); snprintf(g_pl.it[1].label, sizeof(g_pl.it[1].label), "Alpha - Gamma");  g_pl.it[1].secs = 120;
    pl_append("/m/m_file.mp3"); snprintf(g_pl.it[2].label, sizeof(g_pl.it[2].label), "Bravo - Alpha");  g_pl.it[2].secs = 180;
    g_pl.cur = 1; /* Alpha - Gamma */
    CHECK(pl_queue_add(2) == 1 && pl_queue_add(0) == 2 && pl_queue_pos(2) == 1 && pl_queue_pos(0) == 2,
          "Play Next queue positions");

    /* Reordering remaps cur and queue cleanly */
    CHECK(pl_move(0, 2) && !strcmp(g_pl.it[2].label, "Charlie - Beta"), "pl_move(0, 2) moved item");
    CHECK(g_pl.cur == 0 && !strcmp(g_pl.it[g_pl.cur].label, "Alpha - Gamma"), "pl_move preserved cur (%d)", g_pl.cur);
    CHECK(pl_queue_pos(1) == 1 && pl_queue_pos(2) == 2, "pl_move remapped queue (%d, %d)", pl_queue_pos(1), pl_queue_pos(2));

    /* Sort by artist, title, duration, filename while keeping cur and queue aligned */
    pl_sort(PL_SORT_ARTIST);
    CHECK(!strcmp(g_pl.it[0].label, "Alpha - Gamma") && !strcmp(g_pl.it[1].label, "Bravo - Alpha") &&
          !strcmp(g_pl.it[2].label, "Charlie - Beta") && g_pl.cur == 0, "sort by artist");
    pl_sort(PL_SORT_TITLE);
    CHECK(!strcmp(g_pl.it[0].label, "Bravo - Alpha") && !strcmp(g_pl.it[1].label, "Charlie - Beta") &&
          !strcmp(g_pl.it[2].label, "Alpha - Gamma") && g_pl.cur == 2, "sort by title");
    pl_sort(PL_SORT_DURATION);
    CHECK(g_pl.it[0].secs == 120 && g_pl.it[1].secs == 180 && g_pl.it[2].secs == 240 && g_pl.cur == 0, "sort by duration");
    pl_sort(PL_SORT_FILENAME);
    CHECK(!strcmp(g_pl.it[0].path, "/m/a_file.mp3") && !strcmp(g_pl.it[1].path, "/m/m_file.mp3") &&
          !strcmp(g_pl.it[2].path, "/m/z_file.mp3") && g_pl.cur == 0, "sort by filename");
    /* Queue survived all 4 sorts: Bravo(1) is Q1, Charlie(2) is Q2 */
    CHECK(pl_queue_pos(1) == 1 && pl_queue_pos(2) == 2, "queue survived sorts (%d, %d)", pl_queue_pos(1), pl_queue_pos(2));

    /* Play Next queue peeks without popping, pops on commit, and leaves shuffle order undisturbed */
    g_shuffle = 1;
    g_pl.order_n = 0;
    (void)pl_walk(1, 0, 0); /* peek returns Q1 without popping */
    CHECK(pl_walk(1, 0, 0) == 1 && g_pl.queue_n == 2, "queue peek does not pop");
    CHECK(pl_walk(1, 1, 1) == 1 && g_pl.cur == 1 && g_pl.queue_n == 1, "queue commit pops Q1");
    CHECK(pl_walk(1, 1, 1) == 2 && g_pl.cur == 2 && g_pl.queue_n == 0, "queue commit pops Q2");
    CHECK(pl_queue_toggle(0) == 1 && pl_queue_toggle(0) == 0 && g_pl.queue_n == 0, "queue toggle adds & removes");
    g_shuffle = 0;

    pl_clear();
    /* What is new in a folder: files neither listed nor taken out of the list before */
    char live[640], old[800];
    snprintf(live, sizeof(live), "%s", test_tmp("live"));
    mkdir(live, 0700);
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof(path), "%s/%c.mp3", live, 'a' + i);
        touch(path);
    }
    pl_clear();
    g_shuffle = 0;
    snprintf(path, sizeof(path), "%s/./", live);
    CHECK(pl_add_path(path, 1, 0, 0) == 3 && g_pl_folders.n == 1 && !strcmp(g_pl_folders.dir[0].path, live) && g_pl_folders.dir[0].deep,
          "a folder added is remembered");
    pl_add_path(path, 0, 0, 0);
    CHECK(g_pl_folders.n == 1 && g_pl_folders.dir[0].deep, "once, and still deep");
    while (g_pl.n > 3) pl_remove(3);
    CHECK(g_pl_folders.out_n == 0, "one of two entries for a file removed: it is not left out");
    CHECK(pl_add_new(live, 1) == 0, "nothing is new yet");
    pl_remove(1);
    CHECK(g_pl_folders.out_n == 1 && pl_add_new(live, 1) == 0 && !strcmp(labels(), "a.mp3|c.mp3"), "a removed track stays out: %s", labels());
    snprintf(path, sizeof(path), "%s/0 new.flac", live);
    touch(path);
    snprintf(old, sizeof(old), "%s/more", live);
    mkdir(old, 0700);
    snprintf(path, sizeof(path), "%s/more/d.mp3", live);
    touch(path);
    CHECK(pl_add_new(live, 0) == 1 && !strcmp(labels(), "a.mp3|c.mp3|0 new.flac"), "a new file goes to the end: %s", labels());
    CHECK(pl_add_new(live, 1) == 1 && !strcmp(labels(), "a.mp3|c.mp3|0 new.flac|d.mp3"), "and one in a folder: %s", labels());

    /* With shuffle on, new tracks come up later in the same round, never right next */
    int next_kept = 1, all_once = 1;
    for (int round = 0; round < 40; round++) {
        pl_clear();
        for (int i = 0; i < 6; i++) { snprintf(path, sizeof(path), "/m/%d.mp3", i); pl_append(path); }
        g_shuffle = 1;
        g_repeat = REPEAT_OFF;
        g_pl.cur = 0;
        pl_walk(1, 1, 1);
        pl_walk(1, 1, 1);
        int seen[10] = { 0 }, next = pl_walk(1, 1, 0), left = 0;
        for (int k = 0; k <= g_pl.pos; k++) seen[g_pl.order[k]]++;
        pl_add_new(live, 1);
        if (pl_walk(1, 1, 0) != next || g_pl.n != 11) next_kept = 0;
        for (int i; (i = pl_walk(1, 1, 1)) >= 0 && left < 20; left++) seen[i < 10 ? i : 0] += i < 10;
        for (int i = 0; i < 10; i++) if (seen[i] != 1) all_once = 0;
    }
    CHECK(next_kept, "the next of the shuffle stays the next");
    CHECK(all_once, "and each track, old or new, plays once");
    g_shuffle = 0;

    /* A renamed folder: the list, what is left out of it and the playing track follow */
    pl_clear();
    pl_add_path(live, 1, 0, 0);
    pl_remove(pl_find(live) < 0 ? 1 : 0);
    int had = g_pl.n;
    snprintf(g_eng.trk.path, sizeof(g_eng.trk.path), "%s", g_pl.it[1].path);
    g_pl.it[1].bad = 1;
    char gone[900];
    snprintf(gone, sizeof(gone), "%s", g_pl_folders.out[0]);
    snprintf(old, sizeof(old), "%s 2", live);
    CHECK(pl_renamed(live, old) == had && !strcmp(g_eng.trk.path, g_pl.it[1].path) && !strncmp(g_pl.it[1].path, old, strlen(old)) &&
          !g_pl.it[1].bad && !strcmp(g_pl_folders.dir[0].path, old) && strcmp(g_pl_folders.out[0], gone), "a folder renamed");
    snprintf(path, sizeof(path), "%s/new name.mp3", old);
    snprintf(gone, sizeof(gone), "%s", g_pl.it[1].path);
    CHECK(pl_renamed(gone, path) == 1 && !strcmp(g_pl.it[1].label, "new name") && !g_pl.it[1].probed, "a file renamed: '%s'", g_pl.it[1].label);
    CHECK(pl_renamed(g_pl.it[0].path, path) == 0 && g_pl.n == had, "a name that is taken");
    g_pl.it[1].probed = g_pl.it[1].bad = 1;
    CHECK(pl_rewritten(path) == 1 && !g_pl.it[1].probed && !g_pl.it[1].bad && pl_rewritten("/none") == 0, "a file written anew");
    snprintf(gone, sizeof(gone), "%s", g_pl_folders.out[0]);
    pl_left_out_gone(gone);
    CHECK(!pl_left_out(gone) && g_pl_folders.out_n == 0, "a file left out that is gone");
    g_eng.trk.path[0] = '\0';
    pl_clear();
    CHECK(g_pl_folders.n == 0 && g_pl_folders.out_n == 0, "a new list has forgotten the folders");

    /* A path is the same however it was typed */
    char tidy[256];
    pl_absolute("/m//a/./b/", tidy, sizeof(tidy));
    CHECK(!strcmp(tidy, "/m/a/b"), "tidied: '%s'", tidy);
    return test_done("playlist");
}
