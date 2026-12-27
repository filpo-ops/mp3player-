/* What is known of the music on this computer: every track's tags, kept on disk between runs */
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

int lib_read(const char *path, const PlCue *cue) {
    struct stat st;
    int i = entry(path, cue ? cue->start : -1);
    if (i < 0) return -1;
    LibTrack *t = &g_lib.t[i];
    t->gone = stat(path, &st) != 0 || !S_ISREG(st.st_mode);
    if (t->gone) return -1;
    long long size = (long long)st.st_size, mtime = (long long)st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec;
    if (t->known && t->size == size && t->mtime == mtime && (!cue || same_as_cue(t, cue))) return i;

    TagInfo info;
    int need = !cue || cue->end < 0;   /* the file itself */
    t->bad = need && !probe_file(path, &info);
    if (t->bad) return -1;
    if (cue) {
        set_from_cue(t, cue);
        if (need) t->secs = info.secs >= cue->start / 75 ? info.secs - cue->start / 75 : -1;
    } else {
        set_text(&t->title, info.title);
        set_text(&t->artist, info.artist);
        set_text(&t->album, info.album);
        set_text(&t->album_artist, info.album_artist);
        t->year = year_of(info.year);
        t->track_no = info.track_no;
        t->disc_no = info.disc_no;
        t->secs = info.secs;
    }
    t->size = size;
    t->mtime = mtime;
    t->known = 1;
    g_lib.rev++;
    g_lib.tags_unsaved = 1;
    return i;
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

void lib_load(void) {
    char path[1100], *line = NULL;
    size_t cap = 0;
    lib_clear();
    if (!cache_file("tags", path, sizeof(path), 0)) return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    if (getline(&line, &cap, f) > 0 && !strcmp(line, TAGS_HEAD "\n"))
        while (getline(&line, &cap, f) > 0) load_track_line(line);
    free(line);
    fclose(f);
    g_lib.rev++;
}

/* The tags of what is in the list */
static void save_tags(void) {
    char path[1100], tmp[1132];
    uint8_t *keep = (uint8_t *)calloc((size_t)g_lib.n + 1, 1);
    FILE *f = keep && cache_file("tags", path, sizeof(path), 1) ? atomic_open(path, tmp, sizeof(tmp)) : NULL;
    if (!f) { free(keep); return; }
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
}

void lib_clear(void) {
    for (int i = 0; i < g_lib.n; i++) {
        LibTrack *t = &g_lib.t[i];
        char *text[6] = { t->path, t->sheet, t->title, t->artist, t->album, t->album_artist };
        for (int k = 0; k < 6; k++) if (text[k] != EMPTY) free(text[k]);
    }
    free(g_lib.t);
    free(g_lib.hash);
    uint64_t rev = g_lib.rev + 1;
    memset(&g_lib, 0, sizeof(g_lib));
    g_lib.rev = rev;
}
