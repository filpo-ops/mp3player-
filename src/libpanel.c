/* The library panel: artists, their albums, the tracks of these, and other ways to look at the music */
#include "libpanel.h"
#include "controls.h"
#include "engine.h"
#include "library.h"
#include "playlist.h"
#include "plpanel.h"

LibPanel g_libp;

/* ============================================================================
 * THE ROWS
 * ============================================================================ */

/* The kind of row the view has at this level */
static int row_kind(void) {
    if (g_libp.view == LIB_FOLDERS) return ROW_FOLDER;
    if (g_libp.level) return g_libp.level == 1 ? ROW_ALBUM : ROW_TRACK;
    return g_libp.view == LIB_ARTISTS ? ROW_ARTIST : (g_libp.view == LIB_ALBUMS || g_libp.view == LIB_NEW) ? ROW_ALBUM : ROW_TRACK;
}

static int is_shown(const LibTrack *t) {
    if (!lib_shows(t)) return 0;
    if (g_libp.level && name_order(lib_by(t), g_libp.artist)) return 0;
    if (g_libp.level == 2 && name_order(t->album, g_libp.album)) return 0;
    if (g_libp.view == LIB_LIKED) return t->liked;
    if (g_libp.view == LIB_TOP) return t->plays > 0;
    return 1;
}

static int by_text(const char *a, const char *b) {   /* nothing goes last */
    return (!a[0] || !b[0]) ? !a[0] - !b[0] : name_order(a, b);
}

static int track_cmp(const void *va, const void *vb) {
    int ia = *(const int *)va, ib = *(const int *)vb, c = 0;
    const LibTrack *a = &g_lib.t[ia], *b = &g_lib.t[ib];
    if (!g_libp.level && a->album_at >= 0 && b->album_at >= 0) {
        const LibAlbum *la = &g_lib.albums[a->album_at], *lb = &g_lib.albums[b->album_at];
        if (g_libp.view == LIB_ALBUMS)      c = by_text(a->album, b->album);
        else if (g_libp.view == LIB_TRACKS) c = by_text(a->title, b->title);
        else if (g_libp.view == LIB_TOP) {
            c = (a->plays < b->plays) - (a->plays > b->plays);
            if (!c) c = (a->played < b->played) - (a->played > b->played);
        } else if (g_libp.view == LIB_NEW) {
            /* all found at once, as when a folder joins, are as old as their files */
            c = (la->added < lb->added) - (la->added > lb->added);
            if (!c) c = (la->mtime < lb->mtime) - (la->mtime > lb->mtime);
        }
    }
    if (!c) c = lib_order(ia, ib);
    return c ? c : ia - ib;
}

/* Do two tracks in a row go into one row? */
static int same_row(int kind, const LibTrack *a, const LibTrack *b) {
    if (kind == ROW_ARTIST) return !name_order(lib_by(a), lib_by(b));
    return kind == ROW_ALBUM && a->album_at == b->album_at;
}

static void clear_rows(void) {
    free(g_libp.track);
    free(g_libp.row);
    g_libp.track = NULL;
    g_libp.row = NULL;
    g_libp.tracks = g_libp.n = 0;
}

void libp_clamp_scroll(void) {
    if (g_libp.scroll > g_libp.n - PL_ROWS) g_libp.scroll = g_libp.n - PL_ROWS;
    if (g_libp.scroll < 0) g_libp.scroll = 0;
}

void libp_select(int i) {
    if (i >= g_libp.n) i = g_libp.n - 1;
    if (i < 0) i = 0;
    g_libp.sel = i;
    if (g_libp.scroll > i) g_libp.scroll = i;
    if (g_libp.scroll < i - PL_ROWS + 1) g_libp.scroll = i - PL_ROWS + 1;
    libp_clamp_scroll();
}

void libp_update(void) {
    static uint64_t rev;
    static double last;
    double now = now_seconds();
    /* while tags are being read, not for every one of them */
    if (!g_libp.stale && (rev == g_lib.rev || (lib_pending() && now - last < 0.3))) return;
    int kind = row_kind(), sel = g_libp.sel, off = sel - g_libp.scroll;
    /* the track selected stays so while others come in */
    int was = (!g_libp.stale && sel > 0 && sel < g_libp.n && kind != ROW_FOLDER) ? g_libp.track[g_libp.row[sel].at] : -1;
    clear_rows();
    lib_index();
    rev = g_lib.rev;
    last = now;
    g_libp.stale = 0;
    if (kind == ROW_FOLDER) {
        g_libp.row = (LibRow *)malloc(sizeof(LibRow) * (size_t)(g_lib.dir_n + 1));
        for (int k = 0; g_libp.row && k < g_lib.dir_n; k++) g_libp.row[g_libp.n++] = (LibRow){ kind, k, 0 };
        libp_select(sel);
        return;
    }
    g_libp.track = (int *)malloc(sizeof(int) * (size_t)(g_lib.n + 1));
    g_libp.row = (LibRow *)malloc(sizeof(LibRow) * (size_t)(g_lib.n + 1));
    if (!g_libp.track || !g_libp.row) { clear_rows(); return; }
    for (int i = 0; i < g_lib.n; i++) if (is_shown(&g_lib.t[i])) g_libp.track[g_libp.tracks++] = i;
    qsort(g_libp.track, (size_t)g_libp.tracks, sizeof(int), track_cmp);
    for (int k = 0; k < g_libp.tracks; k++) {
        if (k && same_row(kind, &g_lib.t[g_libp.track[k - 1]], &g_lib.t[g_libp.track[k]])) g_libp.row[g_libp.n - 1].n++;
        else g_libp.row[g_libp.n++] = (LibRow){ kind, k, 1 };
        if (was >= 0 && g_libp.track[k] == was) sel = g_libp.n - 1;
    }
    if (was >= 0) g_libp.scroll = sel - off;
    libp_select(sel);
}

/* ============================================================================
 * MOVING ABOUT
 * ============================================================================ */

static void go_to(int level, int sel, int scroll) {
    g_libp.level = level;
    g_libp.stale = 1;
    libp_update();
    g_libp.scroll = scroll;
    libp_select(sel);
}

void libp_set_view(int view) {
    g_libp.view = (view + LIB_VIEWS) % LIB_VIEWS;
    go_to(0, 0, 0);
}

int libp_back(void) {
    if (!g_libp.level) return 0;
    int to = g_libp.level == 2 && g_libp.view == LIB_ARTISTS;
    go_to(to, g_libp.came_from[to][0], g_libp.came_from[to][1]);
    return 1;
}

/* ============================================================================
 * PLAYING
 * ============================================================================ */

/* Put a track of the library at the end of the list */
static int add_track(int i) {
    const LibTrack *t = &g_lib.t[i];
    if (t->start < 0) return pl_append(t->path);
    PlCue cue = { .sheet = t->sheet, .start = t->start, .end = t->end, .number = t->track_no };
    snprintf(cue.title, sizeof(cue.title), "%s", t->title);
    snprintf(cue.performer, sizeof(cue.performer), "%s", t->artist);
    snprintf(cue.album, sizeof(cue.album), "%s", t->album);
    return pl_append_cue(t->path, &cue);
}

static void play_from(int k) {
    char note[32];
    pl_clear();
    for (int i = 0; i < g_libp.tracks; i++) add_track(g_libp.track[i]);
    pl_update_filter();
    if (k >= g_pl.n) return;
    snprintf(note, sizeof(note), g_pl.n == 1 ? "PLAYING 1 TRACK" : "PLAYING %d TRACKS", g_pl.n);
    osd_show(note);
    pl_set_cur(k);
    if (engine_jump(k, 1)) g_eng.paused = 0;
    else osd_show("CANNOT READ THAT FILE");
}

void libp_enter(int i) {
    if (i < 0 || i >= g_libp.n || g_libp.row[i].kind == ROW_FOLDER) return;
    const LibRow *r = &g_libp.row[i];
    if (r->kind == ROW_TRACK) { play_from(r->at); return; }
    const LibTrack *t = &g_lib.t[g_libp.track[r->at]];
    snprintf(g_libp.artist, sizeof(g_libp.artist), "%s", lib_by(t));
    snprintf(g_libp.album, sizeof(g_libp.album), "%s", t->album);
    g_libp.came_from[g_libp.level][0] = i;
    g_libp.came_from[g_libp.level][1] = g_libp.scroll;
    go_to(r->kind == ROW_ARTIST ? 1 : 2, 0, 0);
}

void libp_play_all(void) {
    if (g_libp.tracks) play_from(0);
}

void libp_add_all(void) {
    char note[32];
    if (!g_libp.tracks) return;
    int before = g_pl.n;
    for (int i = 0; i < g_libp.tracks; i++) add_track(g_libp.track[i]);
    pl_update_filter();
    snprintf(note, sizeof(note), "%d ADDED", g_pl.n - before);
    osd_show(note);
}

/* A track's place in the list, or -1 */
static int in_list(const LibTrack *t) {
    for (int i = 0; i < g_pl.n; i++)
        if ((g_pl.it[i].cue ? g_pl.it[i].cue->start : -1) == t->start && !strcmp(g_pl.it[i].path, t->path)) return i;
    return -1;
}

void libp_play_next(int i) {
    char note[32];
    if (i < 0 || i >= g_libp.n || g_libp.row[i].kind == ROW_FOLDER) return;
    int n = 0;
    for (int k = 0; k < g_libp.row[i].n; k++) {
        int t = g_libp.track[g_libp.row[i].at + k], at = in_list(&g_lib.t[t]);
        if (at < 0 && add_track(t)) at = g_pl.n - 1;
        if (at >= 0 && pl_queue_add(at)) n++;
    }
    pl_update_filter();
    if (n == 1) snprintf(note, sizeof(note), "PLAY NEXT #%d", g_pl.queue_n);
    else        snprintf(note, sizeof(note), "PLAY NEXT: %d TRACKS", n);
    osd_show(note);
}
