/* What is known of the music on this computer: every track's tags, the library's folders, favourites and plays */
#include "library.h"
#include "probe.h"
#include "state.h"

/* The first line of the file of tags. The number goes up when what is read from the music
 * changes, so that all of it is read again. */
#define TAGS_HEAD "mp3_player tags 1"

Library g_lib;

static char EMPTY[1] = "";

/* Give a string another text, as one line: it goes into files of one line a track */
static void set_text(char **s, const char *text) {
    if (!strcmp(*s, text)) return;
    char *copy = text[0] ? strdup(text) : EMPTY;
    if (!copy) return;
    for (char *p = copy; *p; p++) if ((unsigned char)*p < 32) *p = ' ';
    if (*s != EMPTY) free(*s);
    *s = copy;
}

/* The path as it is, unlike other text */
static int set_path(char **s, const char *path) {
    char *copy = path[0] ? strdup(path) : EMPTY;
    if (!copy) return 0;
    if (*s != EMPTY) free(*s);
    *s = copy;
    return 1;
}

static uint32_t hash_of(const char *path, int start) {
    uint32_t h = 2166136261u;   /* FNV-1a */
    for (; *path; path++) h = (h ^ (uint8_t)*path) * 16777619u;
    return (h ^ (uint32_t)start) * 16777619u;
}

static void hash_in(int i) {
    int *slot = &g_lib.hash[hash_of(g_lib.t[i].path, g_lib.t[i].start) & (uint32_t)(g_lib.hash_n - 1)];
    g_lib.t[i].next = *slot;
    *slot = i;
}

static int find(const char *path, int start) {
    if (!g_lib.hash_n) return -1;
    int i = g_lib.hash[hash_of(path, start) & (uint32_t)(g_lib.hash_n - 1)];
    while (i >= 0 && (g_lib.t[i].start != start || strcmp(g_lib.t[i].path, path))) i = g_lib.t[i].next;
    return i;
}

int lib_find(const char *path, const PlCue *cue) { return find(path, cue ? cue->start : -1); }

/* The track of a path and start, a new one that nothing is known of if need be */
static int entry(const char *path, int start) {
    int i = find(path, start);
    if (i >= 0) return i;
    if (g_lib.n == g_lib.cap) {
        int cap = g_lib.cap ? g_lib.cap * 2 : 256;
        LibTrack *grown = (LibTrack *)realloc(g_lib.t, sizeof(LibTrack) * (size_t)cap);
        if (!grown) return -1;
        g_lib.t = grown;
        g_lib.cap = cap;
    }
    if (g_lib.n >= g_lib.hash_n) {
        int hash_n = g_lib.hash_n ? g_lib.hash_n * 2 : 512;
        int *grown = (int *)malloc(sizeof(int) * (size_t)hash_n);
        if (!grown) return -1;
        free(g_lib.hash);
        g_lib.hash = grown;
        g_lib.hash_n = hash_n;
        for (int k = 0; k < hash_n; k++) grown[k] = -1;
        for (int k = 0; k < g_lib.n; k++) hash_in(k);
    }
    LibTrack *t = &g_lib.t[g_lib.n];
    memset(t, 0, sizeof(*t));
    t->path = t->sheet = t->title = t->artist = t->album = t->album_artist = EMPTY;
    t->start = start;
    t->end = t->secs = -1;
    t->added = (long long)time(NULL);
    t->by = g_lib.n;
    t->album_at = -1;
    if (!set_path(&t->path, path)) return -1;
    hash_in(g_lib.n);
    return g_lib.n++;
}

/* What a CUE sheet says of its track; the length is the file's where it runs to the end */
static void set_from_cue(LibTrack *t, const PlCue *cue) {
    set_path(&t->sheet, cue->sheet ? cue->sheet : "");
    t->end = cue->end;
    set_text(&t->title, cue->title);
    set_text(&t->artist, cue->performer);
    set_text(&t->album, cue->album);
    t->track_no = cue->number;
    if (cue->end >= 0) t->secs = (cue->end - cue->start) / 75;
}

static int same_as_cue(const LibTrack *t, const PlCue *cue) {
    return t->end == cue->end && t->track_no == cue->number && !strcmp(t->sheet, cue->sheet ? cue->sheet : "") &&
           !strcmp(t->title, cue->title) && !strcmp(t->artist, cue->performer) && !strcmp(t->album, cue->album);
}

/* The year at the start of a date; 0 when there is none */
static int year_of(const char *date) {
    int y = 0, k = 0;
    while (k < 4 && date[k] >= '0' && date[k] <= '9') y = y * 10 + (date[k++] - '0');
    return k == 4 ? y : 0;
}

/* Look at a track's file: is it there, and as it was when its tags were read? If not they
 * are to be read again */
static void look(LibTrack *t) {
    struct stat st;
    t->gone = stat(t->path, &st) != 0 || !S_ISREG(st.st_mode);
    if (t->gone) return;
    long long size = (long long)st.st_size, mtime = (long long)st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec;
    if (t->size != size || t->mtime != mtime) t->known = 0;
    t->size = size;
    t->mtime = mtime;
}

/* A sheet's track is to be as the sheet has it now */
static void look_at_cue(LibTrack *t, const PlCue *cue) {
    if (same_as_cue(t, cue)) return;
    set_from_cue(t, cue);
    t->known = 0;
}

/* Read a track's tags unless they are known; 0 when its file is not to be had */
static int read_tags(LibTrack *t) {
    TagInfo info;
    look(t);
    if (t->gone || t->known) return !t->gone;
    int whole = t->start < 0;
    t->bad = (whole || t->end < 0) && !probe_file(t->path, &info);   /* a sheet's track has most from the sheet */
    if (t->bad) return 0;
    if (!whole && t->end < 0) {
        t->secs = info.secs >= t->start / 75 ? info.secs - t->start / 75 : -1;
    } else if (whole) {
        set_text(&t->title, info.title);
        set_text(&t->artist, info.artist);
        set_text(&t->album, info.album);
        set_text(&t->album_artist, info.album_artist);
        t->year = year_of(info.year);
        t->track_no = info.track_no;
        t->disc_no = info.disc_no;
        t->secs = info.secs;
    }
    t->known = 1;
    g_lib.rev++;
    g_lib.tags_unsaved = 1;
    return 1;
}

int lib_read(const char *path, const PlCue *cue) {
    int i = entry(path, cue ? cue->start : -1);
    if (i < 0) return -1;
    if (cue) look_at_cue(&g_lib.t[i], cue);
    return read_tags(&g_lib.t[i]) ? i : -1;
}

/* ============================================================================
 * THE LIBRARY'S FOLDERS
 * ============================================================================ */

static int in_library(const char *path) {
    for (int k = 0; k < g_lib.dir_n; k++) if (pl_in_folder(path, g_lib.dir[k], 1)) return 1;
    return 0;
}

int lib_folder_add(const char *path0) {
    char path[1024];
    pl_absolute(path0, path, sizeof(path));
    if (path[0] != '/' || strpbrk(path, "\r\n")) return 0;
    for (int k = 0; k < g_lib.dir_n; k++)
        if (!strcmp(g_lib.dir[k], path) || pl_in_folder(path, g_lib.dir[k], 1)) return 0;
    char *copy = strdup(path);
    if (!copy) return 0;
    if (g_lib.dir_n == g_lib.dir_cap) {
        int cap = g_lib.dir_cap ? g_lib.dir_cap * 2 : 8;
        char **grown = (char **)realloc(g_lib.dir, sizeof(char *) * (size_t)cap);
        if (!grown) { free(copy); return 0; }
        g_lib.dir = grown;
        g_lib.dir_cap = cap;
    }
    int n = 0;   /* it takes the place of those in it */
    for (int k = 0; k < g_lib.dir_n; k++) {
        if (pl_in_folder(g_lib.dir[k], path, 1)) free(g_lib.dir[k]);
        else g_lib.dir[n++] = g_lib.dir[k];
    }
    g_lib.dir[n] = copy;
    g_lib.dir_n = n + 1;
    g_lib.rev++;
    g_lib.own_unsaved = g_lib.sync_due = 1;
    return 1;
}

void lib_folder_remove(int k) {
    if (k < 0 || k >= g_lib.dir_n) return;
    free(g_lib.dir[k]);
    memmove(&g_lib.dir[k], &g_lib.dir[k + 1], sizeof(char *) * (size_t)(g_lib.dir_n - k - 1));
    g_lib.dir_n--;
    for (int i = 0; i < g_lib.n; i++)
        if (g_lib.t[i].here && !in_library(g_lib.t[i].path)) g_lib.t[i].here = 0;
    g_lib.rev++;
    g_lib.own_unsaved = g_lib.tags_unsaved = 1;
}

static int is_mine(const LibTrack *t) { return t->liked || t->plays > 0; }

/* Files that were moved or renamed: a new one, from the first on, with the size and time of
 * one that is gone gets its plays */
static void follow_moved(int first) {
    for (int i = 0; i < g_lib.n; i++) {
        LibTrack *was = &g_lib.t[i];
        if (!was->gone || !is_mine(was)) continue;
        for (int k = first; k < g_lib.n; k++) {
            LibTrack *t = &g_lib.t[k];
            if (t->gone || is_mine(t) || t->size != was->size || t->mtime != was->mtime || t->start != was->start) continue;
            t->liked = was->liked;
            t->plays = was->plays;
            t->played = was->played;
            t->added = was->added;
            was->liked = 0;
            was->plays = 0;
            g_lib.own_unsaved = 1;
            break;
        }
    }
}

void lib_sync(void) {
    int before = g_lib.n;
    g_lib.sync_due = 0;
    for (int d = 0; d < g_lib.dir_n; d++) {
        PlItem *it = NULL;
        int n = pl_scan(g_lib.dir[d], &it);
        uint8_t *seen = (uint8_t *)calloc((size_t)(g_lib.n + n) + 1, 1);
        for (int k = 0; seen && k < n; k++) {
            int i = entry(it[k].path, it[k].cue ? it[k].cue->start : -1);
            if (i < 0) continue;
            LibTrack *t = &g_lib.t[i];
            seen[i] = 1;
            if (it[k].cue) look_at_cue(t, it[k].cue);
            look(t);
            if (!t->here) g_lib.rev++;
            t->here = !t->gone;
            t->bad = 0;
        }
        for (int i = 0; seen && i < g_lib.n; i++) {
            LibTrack *t = &g_lib.t[i];
            if (!t->here || seen[i] || !pl_in_folder(t->path, g_lib.dir[d], 1)) continue;
            t->here = 0;
            t->gone = n > 0;
            g_lib.rev++;
            g_lib.tags_unsaved = 1;
        }
        free(seen);
        pl_scan_free(it, n);
    }
    follow_moved(before);
    g_lib.read_at = 0;
}

int lib_shows(const LibTrack *t) { return t->known && !t->gone && (t->here || is_mine(t)); }

/* Is a track's reading up to the library? The list reads its own; and one of a sheet has no
 * name before the sheet is found again. */
static int to_read(const LibTrack *t) {
    return (t->here || is_mine(t)) && !t->known && !t->bad && !t->gone && (t->start < 0 || t->sheet[0]);
}

int lib_pending(void) {
    while (g_lib.read_at < g_lib.n && !to_read(&g_lib.t[g_lib.read_at])) g_lib.read_at++;
    return g_lib.read_at < g_lib.n;
}

int lib_read_next(void) {
    if (!lib_pending()) return 0;
    read_tags(&g_lib.t[g_lib.read_at++]);
    return 1;
}

/* ============================================================================
 * ALBUMS
 * ============================================================================ */

enum { VARIOUS = -1 };

const char *lib_by(const LibTrack *t) {
    if (t->by == VARIOUS) return "Various Artists";
    const LibTrack *of = &g_lib.t[t->by];
    return of->album_artist[0] ? of->album_artist : of->artist;
}

/* Name order, with what has no name last */
static int order_named(const char *a, const char *b) {
    return (!a[0] || !b[0]) ? !a[0] - !b[0] : name_order(a, b);
}

static size_t folder_len(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? (size_t)(slash - path) : 0;
}

/* By folder, then album; for one without an album artist then by artist */
static int cmp_folder(const void *va, const void *vb) {
    int ia = *(const int *)va, ib = *(const int *)vb;
    const LibTrack *a = &g_lib.t[ia], *b = &g_lib.t[ib];
    size_t la = folder_len(a->path), lb = folder_len(b->path);
    int c = memcmp(a->path, b->path, la < lb ? la : lb);
    if (!c) c = (la > lb) - (la < lb);
    if (!c) c = order_named(a->album, b->album);
    if (!c) c = order_named(a->album_artist, b->album_artist);
    if (!c) c = order_named(a->artist, b->artist);
    return c ? c : ia - ib;
}

static int cmp_name(const void *va, const void *vb) {
    int ia = *(const int *)va, ib = *(const int *)vb;
    int c = order_named(lib_by(&g_lib.t[ia]), lib_by(&g_lib.t[ib]));
    if (!c) c = order_named(g_lib.t[ia].album, g_lib.t[ib].album);
    return c ? c : ia - ib;
}

static int cmp_album(const void *va, const void *vb) {
    const LibAlbum *a = (const LibAlbum *)va, *b = (const LibAlbum *)vb;
    const LibTrack *ta = &g_lib.t[a->first], *tb = &g_lib.t[b->first];
    int c = order_named(lib_by(ta), lib_by(tb));
    if (!c) c = !ta->album[0] - !tb->album[0];
    if (!c && a->year != b->year) c = (!a->year || !b->year) ? !a->year - !b->year : a->year - b->year;
    if (!c) c = name_order(ta->album, tb->album);
    return c ? c : a->first - b->first;
}

/* Whose album are these n tracks of a folder on? at is in cmp_folder()'s order. */
static void name_artist(const int *at, int n) {
    int most = 0, best = 0, with = 0;
    for (int k = 0; k < n; k++) g_lib.t[at[k]].by = at[k];
    if (!g_lib.t[at[0]].album[0]) return;
    while (with < n && g_lib.t[at[with]].album_artist[0]) with++;
    for (int k = with, run = 0; k < n; k++) {
        run = (k > with && !name_order(g_lib.t[at[k]].artist, g_lib.t[at[k - 1]].artist)) ? run + 1 : 1;
        if (run > most) { most = run; best = at[k]; }
    }
    int by = with ? at[0] : most * 2 > n ? best : VARIOUS;
    for (int k = with; k < n; k++) g_lib.t[at[k]].by = by;
}

void lib_index(void) {
    if (g_lib.albums_rev == g_lib.rev) return;
    int *at = (int *)malloc(sizeof(int) * (size_t)(g_lib.n + 1)), n = 0;
    int *place = (int *)malloc(sizeof(int) * (size_t)(g_lib.n + 1));   /* of the album that begins with a track */
    LibAlbum *albums = (LibAlbum *)malloc(sizeof(LibAlbum) * (size_t)(g_lib.n + 1));
    if (!at || !place || !albums) { free(at); free(place); free(albums); return; }
    for (int i = 0; i < g_lib.n; i++) {
        g_lib.t[i].by = i;
        g_lib.t[i].album_at = -1;
        if (g_lib.t[i].known && !g_lib.t[i].gone) at[n++] = i;
    }
    qsort(at, (size_t)n, sizeof(int), cmp_folder);
    for (int k = 0, from = 0; k < n; k++) {
        const LibTrack *t = &g_lib.t[at[k]], *next = k + 1 < n ? &g_lib.t[at[k + 1]] : NULL;
        size_t dir = folder_len(t->path);
        if (next && folder_len(next->path) == dir && !memcmp(t->path, next->path, dir) && !name_order(t->album, next->album)) continue;
        name_artist(at + from, k + 1 - from);
        from = k + 1;
    }
    qsort(at, (size_t)n, sizeof(int), cmp_name);
    g_lib.albums_n = 0;
    for (int k = 0; k < n; k++) {
        const LibTrack *t = &g_lib.t[at[k]];
        LibAlbum *al = k ? &albums[g_lib.albums_n - 1] : NULL;
        if (!al || name_order(lib_by(t), lib_by(&g_lib.t[al->first])) || name_order(t->album, g_lib.t[al->first].album)) {
            al = &albums[g_lib.albums_n++];
            *al = (LibAlbum){ at[k], t->year, t->added, t->mtime };
        }
        if (t->year && (!al->year || t->year < al->year)) al->year = t->year;
        if (t->added > al->added) al->added = t->added;
        if (t->mtime > al->mtime) al->mtime = t->mtime;
        g_lib.t[at[k]].album_at = al->first;   /* until the albums are in order */
    }
    qsort(albums, (size_t)g_lib.albums_n, sizeof(LibAlbum), cmp_album);
    for (int k = 0; k < g_lib.albums_n; k++) place[albums[k].first] = k;
    for (int k = 0; k < n; k++) g_lib.t[at[k]].album_at = place[g_lib.t[at[k]].album_at];
    free(place);
    free(at);
    free(g_lib.albums);
    g_lib.albums = albums;
    g_lib.albums_rev = g_lib.rev;
}

int lib_order(int a, int b) {
    const LibTrack *ta = &g_lib.t[a], *tb = &g_lib.t[b];
    if (ta->album_at != tb->album_at) return (ta->album_at < 0 || tb->album_at < 0) ? tb->album_at - ta->album_at : ta->album_at - tb->album_at;
    if (ta->album[0] && ta->disc_no != tb->disc_no) return ta->disc_no - tb->disc_no;
    if (ta->album[0] && ta->track_no != tb->track_no) return ta->track_no - tb->track_no;
    int c = name_cmp(ta->path, tb->path);
    return c ? c : ta->start - tb->start;
}

/* ============================================================================
 * FAVOURITES AND PLAYS
 * ============================================================================ */

int lib_of_item(int i) {
    if (i < 0 || i >= g_pl.n) return -1;
    const PlItem *it = &g_pl.it[i];
    int k = entry(it->path, it->cue ? it->cue->start : -1);
    if (k >= 0 && it->cue) look_at_cue(&g_lib.t[k], it->cue);
    if (k >= 0 && !g_lib.t[k].known && k < g_lib.read_at) g_lib.read_at = k;
    return k;
}

int lib_of_track(const Track *trk) {
    if (pl_item_is(g_pl.cur, trk)) return lib_of_item(g_pl.cur);
    for (int i = 0; i < g_pl.n; i++) if (pl_item_is(i, trk)) return lib_of_item(i);
    return trk->path[0] && !trk->range[1] ? entry(trk->path, -1) : -1;   /* it was taken out of the list */
}

int lib_like(int i) {
    if (i < 0 || i >= g_lib.n) return 0;
    g_lib.t[i].liked = !g_lib.t[i].liked;
    g_lib.rev++;
    g_lib.own_unsaved = 1;
    return g_lib.t[i].liked;
}

int lib_heard(double pos, double dur, int fresh) {
    static double heard, last;
    static int counted;
    double step = pos - last;
    last = pos;
    if (fresh || (counted && step < 0 && pos < 2.0)) {
        heard = 0;
        counted = 0;
        return 0;
    }
    if (step > 0 && step < 3.0) heard += step;   /* more is a skip */
    if (counted || dur <= 0 || heard < fmin(dur / 2, 240.0)) return 0;
    counted = 1;
    return 1;
}

void lib_played(int i, long long when) {
    if (i < 0 || i >= g_lib.n) return;
    if (g_lib.t[i].plays < INT_MAX) g_lib.t[i].plays++;
    g_lib.t[i].played = when;
    g_lib.rev++;
    g_lib.own_unsaved = 1;
}

/* ============================================================================
 * ON DISK: one line a track, with tabs between the fields
 * ============================================================================ */

enum { F_SIZE, F_MTIME, F_ADDED, F_SECS, F_YEAR, F_TRACK, F_DISC, F_START, F_END, F_NUMBERS,
       F_TITLE = F_NUMBERS, F_ARTIST, F_ALBUM, F_ALBUM_ARTIST, F_SHEET, F_PATH, F_COUNT };

/* A line's fields, cut apart in place; 0 when there are not just max of them */
static int split(char *line, char **field, int max) {
    int n = 0;
    line[strcspn(line, "\r\n")] = '\0';
    for (char *p = line; p; ) {
        if (n == max) return 0;
        field[n++] = p;
        p = strchr(p, '\t');
        if (p) *p++ = '\0';
    }
    return n == max;
}

/* A whole number and nothing else, from lo to hi */
static int number(const char *s, long long lo, long long hi, long long *out) {
    char *end;
    errno = 0;
    *out = strtoll(s, &end, 10);
    return end != s && !*end && !errno && *out >= lo && *out <= hi;
}

static void load_track_line(char *line) {
    char *f[F_COUNT];
    long long v[F_NUMBERS];
    if (!split(line, f, F_COUNT) || f[F_PATH][0] != '/') return;
    for (int k = 0; k < F_NUMBERS; k++)
        if (!number(f[k], k == F_SECS || k == F_START || k == F_END ? -1 : 0, k <= F_ADDED ? LLONG_MAX : INT_MAX, &v[k])) return;
    if ((v[F_START] < 0) != !f[F_SHEET][0] || (v[F_END] >= 0 && v[F_END] <= v[F_START])) return;
    int i = entry(f[F_PATH], (int)v[F_START]);
    if (i < 0) return;
    LibTrack *t = &g_lib.t[i];
    set_path(&t->sheet, f[F_SHEET]);
    set_text(&t->title, f[F_TITLE]);
    set_text(&t->artist, f[F_ARTIST]);
    set_text(&t->album, f[F_ALBUM]);
    set_text(&t->album_artist, f[F_ALBUM_ARTIST]);
    t->size = v[F_SIZE];
    t->mtime = v[F_MTIME];
    t->added = v[F_ADDED];
    t->secs = (int)v[F_SECS];
    t->year = (int)v[F_YEAR];
    t->track_no = (int)v[F_TRACK];
    t->disc_no = (int)v[F_DISC];
    t->end = (int)v[F_END];
    t->known = 1;
}

/* liked, plays, when last, where in the file a sheet's track starts, path */
static void load_own_line(char *line) {
    char *f[5];
    long long v[4];
    if (!split(line, f, 5) || f[4][0] != '/' || !number(f[0], 0, 1, &v[0]) || !number(f[1], 0, INT_MAX, &v[1]) ||
        !number(f[2], 0, LLONG_MAX, &v[2]) || !number(f[3], -1, INT_MAX, &v[3])) return;
    int i = entry(f[4], (int)v[3]);
    if (i < 0) return;
    g_lib.t[i].liked = (uint8_t)v[0];
    g_lib.t[i].plays = (int)v[1];
    g_lib.t[i].played = v[2];
}

void lib_load(void) {
    char path[1100], *line = NULL;
    size_t cap = 0;
    lib_clear();
    FILE *f = config_file("library", path, sizeof(path), 0) ? fopen(path, "r") : NULL;
    g_lib.first_run = !f;
    while (f && getline(&line, &cap, f) > 0) {
        line[strcspn(line, "\r\n")] = '\0';
        if (!strncmp(line, "folder\t/", 8)) lib_folder_add(line + 7);
        else if (!strncmp(line, "track\t", 6)) load_own_line(line + 6);
    }
    if (f) fclose(f);
    f = cache_file("tags", path, sizeof(path), 0) ? fopen(path, "r") : NULL;
    if (f && getline(&line, &cap, f) > 0 && !strcmp(line, TAGS_HEAD "\n"))
        while (getline(&line, &cap, f) > 0) load_track_line(line);
    if (f) fclose(f);
    free(line);
    for (int i = 0; i < g_lib.n; i++) g_lib.t[i].here = (uint8_t)in_library(g_lib.t[i].path);
    g_lib.own_unsaved = g_lib.sync_due = 0;
    g_lib.rev++;
}

/* The library's own file: its folders, and the favourites and plays, also of files that are gone */
static void save_own(void) {
    char path[1100], tmp[1132];
    FILE *f = config_file("library", path, sizeof(path), 1) ? atomic_open(path, tmp, sizeof(tmp)) : NULL;
    if (!f) return;
    fprintf(f, "# MP3 player library, rewritten when it changes\n");
    for (int k = 0; k < g_lib.dir_n; k++) fprintf(f, "folder\t%s\n", g_lib.dir[k]);
    for (int i = 0; i < g_lib.n; i++) {
        const LibTrack *t = &g_lib.t[i];
        if (is_mine(t) && !strpbrk(t->path, "\t\r\n")) fprintf(f, "track\t%d\t%d\t%lld\t%d\t%s\n", t->liked, t->plays, t->played, t->start, t->path);
    }
    if (atomic_finish(f, tmp, path)) g_lib.own_unsaved = 0;
}

/* The tags of what is in the list, and of the library, also of a folder of it that is away */
static void save_tags(void) {
    char path[1100], tmp[1132];
    uint8_t *keep = (uint8_t *)calloc((size_t)g_lib.n + 1, 1);
    FILE *f = keep && cache_file("tags", path, sizeof(path), 1) ? atomic_open(path, tmp, sizeof(tmp)) : NULL;
    if (!f) { free(keep); return; }
    for (int i = 0; i < g_lib.n; i++) keep[i] = is_mine(&g_lib.t[i]) || in_library(g_lib.t[i].path);
    for (int k = 0; k < g_pl.n; k++) {
        int i = lib_find(g_pl.it[k].path, g_pl.it[k].cue);
        if (i >= 0) keep[i] = 1;
    }
    fprintf(f, TAGS_HEAD "\n");
    for (int i = 0; i < g_lib.n; i++) {
        const LibTrack *t = &g_lib.t[i];
        if (!keep[i] || !t->known || t->gone || strpbrk(t->path, "\t\r\n") || strpbrk(t->sheet, "\t\r\n")) continue;
        fprintf(f, "%lld\t%lld\t%lld\t%d\t%d\t%d\t%d\t%d\t%d\t%s\t%s\t%s\t%s\t%s\t%s\n", t->size, t->mtime, t->added,
                t->secs, t->year, t->track_no, t->disc_no, t->start, t->end,
                t->title, t->artist, t->album, t->album_artist, t->sheet, t->path);
    }
    free(keep);
    if (atomic_finish(f, tmp, path)) g_lib.tags_unsaved = 0;
}

void lib_save(void) {
    if (g_lib.tags_unsaved) save_tags();
    if (g_lib.own_unsaved) save_own();
}

void lib_clear(void) {
    for (int i = 0; i < g_lib.n; i++) {
        LibTrack *t = &g_lib.t[i];
        char *text[6] = { t->path, t->sheet, t->title, t->artist, t->album, t->album_artist };
        for (int k = 0; k < 6; k++) if (text[k] != EMPTY) free(text[k]);
    }
    for (int k = 0; k < g_lib.dir_n; k++) free(g_lib.dir[k]);
    free(g_lib.dir);
    free(g_lib.albums);
    free(g_lib.t);
    free(g_lib.hash);
    uint64_t rev = g_lib.rev + 1;
    memset(&g_lib, 0, sizeof(g_lib));
    g_lib.rev = rev;
}
