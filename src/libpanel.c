/* The library panel: artists, their albums, the tracks of these, and other ways to look at the music */
#include "libpanel.h"
#include "browser.h"
#include "controls.h"
#include "engine.h"
#include "library.h"
#include "playlist.h"
#include "plpanel.h"
#include "tags.h"

LibPanel g_libp;

const GuiRect R_LB_PANEL = PANEL_RECT(12, 132, 696, 178);
const GuiRect R_LB_VIEWS = PANEL_RECT(26, 160, 108, LIB_VIEWS * PL_ROW_H);
const GuiRect R_LB_LIST  = PANEL_RECT(142, 160, 536, PL_ROWS * PL_ROW_H);
const GuiRect R_LB_BAR   = PANEL_RECT(682, 160, 12, PL_ROWS * PL_ROW_H);
const GuiRect R_LB_BACK  = PANEL_RECT(458, 136, 50, 16);
const GuiRect R_LB_ADD   = PANEL_RECT(514, 136, 74, 16);
const GuiRect R_LB_PLAY  = PANEL_RECT(594, 136, 76, 16);
const GuiRect R_LB_FOLDER = PANEL_RECT(572, 136, 98, 16);   /* in their place, among the folders */
const GuiRect R_LB_CLOSE = PANEL_RECT(676, 136, 24, 16);

/* ============================================================================
 * THE ROWS
 * ============================================================================ */

/* The kind of row the view has at this level */
static int row_kind(void) {
    if (g_libp.filter[0]) return ROW_TRACK;
    if (g_libp.view == LIB_FOLDERS) return ROW_FOLDER;
    if (g_libp.level) return g_libp.level == 1 ? ROW_ALBUM : ROW_TRACK;
    return g_libp.view == LIB_ARTISTS ? ROW_ARTIST : (g_libp.view == LIB_ALBUMS || g_libp.view == LIB_NEW) ? ROW_ALBUM : ROW_TRACK;
}

/* Is every word of the search somewhere in the track's names? */
static int found(const LibTrack *t) {
    char words[sizeof(g_libp.filter)], *at = NULL;
    const char *base = strrchr(t->path, '/');
    snprintf(words, sizeof(words), "%s", g_libp.filter);
    for (char *w = strtok_r(words, " ", &at); w; w = strtok_r(NULL, " ", &at))
        if (!strcasestr(t->title, w) && !strcasestr(t->artist, w) && !strcasestr(t->album, w) &&
            !strcasestr(t->album_artist, w) && !strcasestr(base ? base : t->path, w)) return 0;
    return 1;
}

static int is_shown(const LibTrack *t) {
    if (!lib_shows(t)) return 0;
    if (g_libp.filter[0]) return found(t);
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
    if (!g_libp.level && !g_libp.filter[0] && a->album_at >= 0 && b->album_at >= 0) {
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
    g_libp.filter[0] = '\0';
    g_libp.typing = 0;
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

/* ============================================================================
 * INPUT
 * ============================================================================ */

void libp_toggle(void) {
    g_libp.open = !g_libp.open;
    g_libp.typing = 0;
    if (!g_libp.open) return;
    g_lib.sync_due = 1;
    if (!g_lib.dir_n && !g_lib.n) libp_set_view(LIB_FOLDERS);
    else libp_update();
}

/* Choose a folder for the library in the file browser */
static void choose_folder(void) {
    g_libp.open = 0;
    g_fbrowse.open = 1;
    g_fbrowse.purpose = 2;
    if (!g_fbrowse.n) fbrowse_scan(g_fbrowse.dir[0] ? g_fbrowse.dir : ".");
}

/* Take the folder of a row out of the library; its files stay where they are */
static void drop_folder(int i) {
    if (i < 0 || i >= g_libp.n || g_libp.row[i].kind != ROW_FOLDER) return;
    lib_folder_remove(g_libp.row[i].at);
    libp_update();
    osd_show("FOLDER TAKEN OUT");
}

/* The search has another text: show what it finds, over whatever view there was */
static void search_again(void) {
    g_libp.level = 0;
    g_libp.stale = 1;
    g_libp.sel = g_libp.scroll = 0;
    libp_update();
}

/* A key while the search is typed; the others are as always */
static int search_key(uint32_t key) {
    size_t n = strlen(g_libp.filter);
    if (key == 0xFF08) {                                                   /* Backspace */
        if (n) { g_libp.filter[n - 1] = '\0'; search_again(); }
        return 1;
    }
    if (key == 0xFF0D) {                                                   /* Enter plays the one selected */
        g_libp.typing = 0;
        if (g_libp.filter[0]) libp_enter(g_libp.sel);
        return 1;
    }
    if (key < 32 || key > 126) return 0;
    if (n + 1 < sizeof(g_libp.filter)) {
        g_libp.filter[n] = (char)key;
        g_libp.filter[n + 1] = '\0';
        search_again();
    }
    return 1;
}

static void press(const GuiRect *r) {
    g_pressed = r;
    g_pressed_frames = 4;
}

int libp_click(int button, int mx, int my) {
    if (!in_rect(&R_LB_PANEL, mx, my)) return 0;
    libp_update();   /* the rows are to be those on the screen, or newer */
    int row = in_rect(&R_LB_LIST, mx, my) ? (my - R_LB_LIST.y) / PL_ROW_H + g_libp.scroll : -1;
    if (row >= g_libp.n) row = -1;
    if (button == 2) {
        if (row >= 0) { libp_select(row); libp_play_next(row); }
        return 1;
    }
    if (button == 3) { libp_back(); return 1; }
    if (button != 1) return 0;
    if (in_rect(&R_LB_CLOSE, mx, my)) { press(&R_LB_CLOSE); g_libp.open = 0; return 1; }
    if (in_rect(&R_LB_BACK, mx, my) && g_libp.level) { press(&R_LB_BACK); libp_back(); return 1; }
    if (g_libp.tracks && in_rect(&R_LB_ADD, mx, my))  { press(&R_LB_ADD); libp_add_all(); return 1; }
    if (g_libp.tracks && in_rect(&R_LB_PLAY, mx, my)) { press(&R_LB_PLAY); libp_play_all(); return 1; }
    if (in_rect(&R_LB_VIEWS, mx, my)) { libp_set_view((my - R_LB_VIEWS.y) / PL_ROW_H); return 1; }
    if (row_kind() == ROW_FOLDER && in_rect(&R_LB_FOLDER, mx, my)) { press(&R_LB_FOLDER); choose_folder(); return 1; }
    if (row >= 0) {
        libp_select(row);
        if (mx >= R_LB_LIST.x + R_LB_LIST.w - 16) drop_folder(row);   /* on its X, if it has one */
        libp_enter(row);
        return 1;
    }
    return 0;
}

int libp_key(uint32_t key) {
    libp_update();
    if (g_libp.typing && search_key(key)) return 1;
    switch (key) {
    case '/':
        g_libp.filter[0] = '\0';
        search_again();
        g_libp.typing = 1;
        return 1;
    case 0xFF52: libp_select(g_libp.sel - 1); return 1;                    /* Up */
    case 0xFF54: libp_select(g_libp.sel + 1); return 1;                    /* Down */
    case 0xFF55: libp_select(g_libp.sel - PL_ROWS); return 1;              /* PageUp */
    case 0xFF56: libp_select(g_libp.sel + PL_ROWS); return 1;              /* PageDown */
    case 0xFF50: libp_select(0); return 1;                                 /* Home */
    case 0xFF57: libp_select(g_libp.n - 1); return 1;                      /* End */
    case 0xFF0D: libp_enter(g_libp.sel); return 1;                         /* Enter */
    case 0xFF53:                                                           /* Right: in, but it plays nothing */
        if (g_libp.sel < g_libp.n && g_libp.row[g_libp.sel].kind != ROW_TRACK) libp_enter(g_libp.sel);
        return 1;
    case 0xFF51: case 0xFF08: libp_back(); return 1;                       /* Left, Backspace */
    case 0xFF09: libp_set_view(g_libp.view + 1); return 1;                 /* Tab */
    case 0xFE20: libp_set_view(g_libp.view - 1); return 1;                 /* Shift+Tab */
    case 'u': case 'U': libp_play_next(g_libp.sel); return 1;
    case 'h': case 'H':                                                    /* Favourite */
        if (g_libp.sel < g_libp.n && g_libp.row[g_libp.sel].kind == ROW_TRACK)
            osd_show(lib_like(g_libp.track[g_libp.row[g_libp.sel].at]) ? "FAVOURITE" : "NO FAVOURITE ANY MORE");
        else osd_show("PICK A TRACK FOR THAT");
        return 1;
    case 0xFFFF: drop_folder(g_libp.sel); return 1;                        /* Delete */
    case '+': if (row_kind() != ROW_FOLDER) return 0; choose_folder(); return 1;
    case 0xFF1B:                                                           /* Esc: out of the search first */
        if (g_libp.typing || g_libp.filter[0]) libp_set_view(g_libp.view);
        else g_libp.open = 0;
        return 1;
    default: break;
    }
    if (key >= '1' && key < '1' + LIB_VIEWS) { libp_set_view((int)key - '1'); return 1; }
    return 0;
}

/* ============================================================================
 * DRAWING
 * ============================================================================ */

static void small_button(const GuiRect *r, const char *label, uint32_t ink) {
    int push = gui_button(r, &BTN_DARK);
    gui_text(r->x + (r->w - TEXT_W(label, 1)) / 2 + push, r->y + 4 + push, label, ink, 1);
}

static const char *plural(int n, const char *one, const char *more) { return n == 1 ? one : more; }

/* Text in the small font, cut to w pixels at a whole character */
static void small_cut(int x, int y, int w, const char *text, uint32_t col) {
    char cut[300];
    snprintf(cut, sizeof(cut), "%.*s", (int)gui_fit(text, w, 0), text);
    gui_small(x, y, cut, col);
}

/* A track's title, or without one its file's name */
static void track_name(const LibTrack *t, char *out, size_t max) {
    if (t->title[0]) { snprintf(out, max, "%s", t->title); return; }
    const char *base = strrchr(t->path, '/');
    base = base ? base + 1 : t->path;
    utf8_line((const uint8_t *)base, strlen(base), out, max);
}

/* What a row says: the name, more about it in another color, and on the right a few numbers */
static void row_text(const LibRow *r, char *name, char *more, char *right, size_t max) {
    name[0] = more[0] = right[0] = '\0';
    if (r->kind == ROW_FOLDER) {
        int n = 0;
        const char *dir = g_lib.dir[r->at], *base = strrchr(dir, '/');
        utf8_line((const uint8_t *)dir, strlen(dir), more, max);
        if (base && base[1]) utf8_line((const uint8_t *)base + 1, strlen(base + 1), name, max);
        else                 snprintf(name, max, "/");
        for (int i = 0; i < g_lib.n; i++) n += g_lib.t[i].here && pl_in_folder(g_lib.t[i].path, g_lib.dir[r->at], 1);
        snprintf(right, max, "%d %s", n, plural(n, "TRACK", "TRACKS"));
        return;
    }
    const LibTrack *t = &g_lib.t[g_libp.track[r->at]];
    char len[16];
    long secs = 0;
    int albums = 1;
    for (int k = 0; k < r->n; k++) {
        const LibTrack *of = &g_lib.t[g_libp.track[r->at + k]];
        if (of->secs > 0) secs += of->secs;
        if (k && of->album_at != g_lib.t[g_libp.track[r->at + k - 1]].album_at) albums++;
    }
    fmt_time(len, sizeof(len), (int)secs);
    const char *by = lib_by(t);
    if (r->kind == ROW_ARTIST) {
        snprintf(name, max, "%s", by[0] ? by : "UNKNOWN ARTIST");
        snprintf(right, max, "%d %s  %d %s", albums, plural(albums, "ALBUM", "ALBUMS"), r->n, plural(r->n, "TRACK", "TRACKS"));
    } else if (r->kind == ROW_ALBUM) {
        int year = t->album_at >= 0 ? g_lib.albums[t->album_at].year : 0;
        snprintf(name, max, "%s", t->album[0] ? t->album : "NO ALBUM");
        if (!g_libp.level) snprintf(more, max, "%s", by[0] ? by : "UNKNOWN ARTIST");
        if (year) snprintf(right, max, "%d  %d %s  %s", year, r->n, plural(r->n, "TRACK", "TRACKS"), len);
        else      snprintf(right, max, "%d %s  %s", r->n, plural(r->n, "TRACK", "TRACKS"), len);
    } else {
        track_name(t, name, max);
        /* on an album only who is not the album's artist */
        if (g_libp.level < 2 || name_order(t->artist, by)) snprintf(more, max, "%s", t->artist);
        if (g_libp.view == LIB_TOP) snprintf(right, max, "%dx  %s", t->plays, t->secs >= 0 ? len : "--:--");
        else                        snprintf(right, max, "%s", t->secs >= 0 ? len : "--:--");
    }
}

void gui_library(int playing) {
    static const char *const VIEW[LIB_VIEWS] = { "ARTISTS", "ALBUMS", "TRACKS", "FAVOURITES", "MOST PLAYED", "NEWEST", "FOLDERS" };
    static const char *const COUNT[LIB_VIEWS] = { "ARTIST", "ALBUM", "TRACK", "FAVOURITE", "TRACK", "ALBUM", "FOLDER" };
    const int ox = PANEL_X, oy = PANEL_Y;
    char sub[600], num[32];
    libp_update();
    libp_clamp_scroll();
    gui_panel(ox + 12, oy + 132, 696, 178, C_PANEL, C_PANEL_HI, 8);

    /* Where we are: an artist, an album; or how much there is */
    const char *by = g_libp.artist[0] ? g_libp.artist : "UNKNOWN ARTIST";
    if (g_libp.typing || g_libp.filter[0])
        snprintf(sub, sizeof(sub), "FIND: %s%s (%d)", g_libp.filter, g_libp.typing ? "_" : "", g_libp.filter[0] ? g_libp.n : 0);
    else if (g_libp.level == 2) snprintf(sub, sizeof(sub), "%s / %s", by, g_libp.album[0] ? g_libp.album : "NO ALBUM");
    else if (g_libp.level == 1) snprintf(sub, sizeof(sub), "%s", by);
    else                        snprintf(sub, sizeof(sub), "%d %s%s", g_libp.n, COUNT[g_libp.view], plural(g_libp.n, "", "S"));
    sub[gui_fit(sub, 330, 0)] = '\0';
    gui_heading(ox + 24, oy + 140, g_libp.level ? 424 : 480, "LIBRARY", sub);
    if (g_libp.level) small_button(&R_LB_BACK, "BACK", C_ICE);
    if (row_kind() != ROW_FOLDER) {
        small_button(&R_LB_ADD, "ADD ALL", C_CYAN);
        small_button(&R_LB_PLAY, "PLAY ALL", C_YELLOW);
    } else {
        small_button(&R_LB_FOLDER, "ADD FOLDER", C_YELLOW);
    }
    int push = gui_button(&R_LB_CLOSE, &BTN_DARK);
    gui_icon(&ICON_CLOSE, R_LB_CLOSE.x + 7 + push, R_LB_CLOSE.y + 3 + push, C_ICE, 2);

    gui_screen(ox + 22, oy + 156, 676, 148);
    for (int v = 0; v < LIB_VIEWS; v++) {
        GuiRect r = { R_LB_VIEWS.x, R_LB_VIEWS.y + v * PL_ROW_H, R_LB_VIEWS.w, PL_ROW_H };
        int here = gui_hover(&r), on = v == g_libp.view && !g_libp.filter[0];   /* what is found is from all */
        if (on)        gui_rect(r.x, r.y, r.w, r.h, C_BLUE_LO);
        else if (here) gui_rect(r.x, r.y, r.w, r.h, C_PANEL_HOV);
        gui_text(r.x + 4, r.y + 3, VIEW[v], on ? C_YELLOW : here ? C_WHITE : C_CYAN, 1);
    }
    gui_rect(R_LB_VIEWS.x + R_LB_VIEWS.w + 3, oy + 160, 2, 140, C_PANEL_LO);

    /* Below the views: the whole library, and what is still to be read of it */
    int all = 0, left = 0;
    for (int i = 0; i < g_lib.n; i++) {
        all += g_lib.t[i].here;
        left += g_lib.t[i].here && !g_lib.t[i].known && !g_lib.t[i].bad;
    }
    snprintf(num, sizeof(num), "%d %s", all, plural(all, "TRACK", "TRACKS"));
    gui_small(R_LB_VIEWS.x + 4, oy + 274, num, C_MUTED);
    if (g_lib.sync_due) snprintf(num, sizeof(num), "LOOKING...");
    else                snprintf(num, sizeof(num), "%d TO READ", left);
    if (g_lib.sync_due || left) gui_small(R_LB_VIEWS.x + 4, oy + 286, num, C_YELLOW);

    if (!g_libp.n) {
        const char *hint = g_libp.filter[0] ? "NOTHING FOUND" :
                           g_libp.view == LIB_FOLDERS ? "ADD FOLDER: ALL THE MUSIC IN IT JOINS THE LIBRARY" :
                           !g_lib.dir_n && !g_libp.level ? "ADD YOUR MUSIC UNDER FOLDERS" :
                           g_libp.view == LIB_LIKED ? "NO FAVOURITES YET" :
                           g_libp.view == LIB_TOP ? "NOTHING PLAYED YET" : left || g_lib.sync_due ? "READING THE MUSIC..." : "NO MUSIC HERE";
        gui_text(R_LB_LIST.x + (R_LB_LIST.w - TEXT_W(hint, 1)) / 2, R_LB_LIST.y + 64, hint, C_MUTED, 1);
        return;
    }
    for (int k = 0; k < PL_ROWS && g_libp.scroll + k < g_libp.n; k++) {
        int i = g_libp.scroll + k, y = R_LB_LIST.y + k * PL_ROW_H;
        const LibRow *r = &g_libp.row[i];
        GuiRect row = { R_LB_LIST.x, y, R_LB_LIST.w, PL_ROW_H };
        int here = gui_hover(&row), sel = i == g_libp.sel;
        const LibTrack *t = r->kind == ROW_TRACK ? &g_lib.t[g_libp.track[r->at]] : NULL;
        int cur = t && (int)(t - g_lib.t) == playing;
        if (cur)              gui_rect(row.x, y, row.w, PL_ROW_H, C_BLUE_LO);
        else if (sel || here) gui_rect(row.x, y, row.w, PL_ROW_H, C_PANEL_HOV);
        if (sel) gui_rect(row.x + 2, y + 2, 2, PL_ROW_H - 4, C_CYAN);

        char name[600], more[600], right[600];
        row_text(r, name, more, right, sizeof(name));
        int x = row.x + 10, end = row.x + row.w - 4;
        if (here && r->kind == ROW_FOLDER) {
            gui_icon(&ICON_CLOSE, end - 10, y + 2, C_PINK, 2);
            end -= 16;
        }
        end -= SMALL_W(right);
        gui_small(end, y + 4, right, cur ? C_YELLOW : C_DIM);
        end -= 10;
        if (t && t->liked) {
            gui_icon(&ICON_HEART, end - 5, y + 4, C_PINK, 1);
            end -= 13;
        }
        if (t && g_libp.level == 2) {
            if (t->track_no) {
                snprintf(num, sizeof(num), "%d", t->track_no);
                gui_small(x + 16 - SMALL_W(num), y + 4, num, C_MUTED);
            }
            x += 24;
        }
        g_clip = (GuiRect){ x, y, end - x, PL_ROW_H };
        gui_text(x, y + 3, name, cur ? C_YELLOW : (sel || here) ? C_WHITE : C_ICE, 1);
        x += TEXT_W(name, 1) + 12;
        if (more[0] && x < end) small_cut(x, y + 4, end - x, more, cur ? C_YELLOW : C_CYAN);
        g_clip = FULL_CLIP;
    }
    if (g_libp.n > PL_ROWS) {
        const GuiRect *b = &R_LB_BAR;
        gui_rect(b->x + 4, b->y, 4, b->h, C_SEG_OFF);
        int th = b->h * PL_ROWS / g_libp.n;
        if (th < 10) th = 10;
        int ty = b->y + (b->h - th) * g_libp.scroll / (g_libp.n - PL_ROWS);
        gui_rect(b->x + 2, ty & ~1, 8, th, gui_hover(b) ? C_ICE : C_CYAN);
    }
}
