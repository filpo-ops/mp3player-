/* The playlist: its items, shuffle and repeat walks, adding files and folders, and jumping the engine to an item */
#include "playlist.h"
#include "convert.h"
#include "engine.h"
#include "filemap.h"
#include "mp3dec.h"
#include "sound.h"
#include "tags.h"
#include "track.h"
#include "vorbis.h"
#include "opus.h"

Playlist g_pl = { .cur = -1 };
PlFolders g_pl_folders;

int g_pl_open;  /* the panel is showing */
static uint32_t g_rng;

static uint32_t pl_random(void) {
    if (!g_rng) g_rng = (uint32_t)time(NULL) * 2654435761u | 1u;
    g_rng ^= g_rng << 13; /* xorshift */
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

static void item_free(PlItem *it) {
    free(it->path);
    if (it->cue) free(it->cue->sheet);
    free(it->cue);
}

static void folders_clear(void) {
    PlFolders *f = &g_pl_folders;
    for (int i = 0; i < f->n; i++) free(f->dir[i].path);
    for (int i = 0; i < f->out_n; i++) free(f->out[i]);
    f->n = f->out_n = f->unseen = 0;
    f->rev++;
}

void pl_clear(void) {
    for (int i = 0; i < g_pl.n; i++) item_free(&g_pl.it[i]);
    folders_clear();
    g_pl.n = 0;
    g_pl.cur = -1;
    g_pl.gap = 0;
    g_pl.order_n = 0;
    g_pl.queue_n = 0;
    g_pl.scroll = 0;
    g_pl.rev++;
}

/* An item's name until its tags are read: the file's, without the extension */
static void label_from_path(PlItem *it) {
    const char *base = strrchr(it->path, '/');
    base = base ? base + 1 : it->path;
    const char *dot = strrchr(base, '.');
    size_t len = strlen(base);
    if (dot && dot != base && strlen(dot) <= 5) len = (size_t)(dot - base);
    utf8_copy((const uint8_t *)base, len, it->label, sizeof(it->label));
}

int pl_append(const char *path) {
    if (g_pl.n == g_pl.cap) {
        int cap = g_pl.cap ? g_pl.cap * 2 : 128;
        PlItem *grown = (PlItem *)realloc(g_pl.it, sizeof(PlItem) * (size_t)cap);
        int *order = (int *)realloc(g_pl.order, sizeof(int) * (size_t)cap);
        if (grown) g_pl.it = grown;
        if (order) g_pl.order = order;
        if (!grown || !order) return 0;
        g_pl.cap = cap;
    }
    PlItem *it = &g_pl.it[g_pl.n];
    memset(it, 0, sizeof(*it));
    it->path = strdup(path);
    if (!it->path) return 0;
    it->secs = -1;
    label_from_path(it);
    g_pl.n++;
    g_pl.order_n = 0;
    g_pl.rev++;
    return 1;
}

/* File name order with runs of digits compared as numbers, so "2 b" comes before
 * "10 a"; names equal that way (case, leading zeros) fall back to byte order */
int name_cmp(const char *a0, const char *b0) {
    const char *a = a0, *b = b0;
    while (*a && *b) {
        if (*a >= '0' && *a <= '9' && *b >= '0' && *b <= '9') {
            while (*a == '0') a++;
            while (*b == '0') b++;
            size_t na = strspn(a, "0123456789"), nb = strspn(b, "0123456789");
            if (na != nb) return na < nb ? -1 : 1;
            int c = strncmp(a, b, na);
            if (c) return c;
            a += na;
            b += nb;
            continue;
        }
        int ca = (*a >= 'A' && *a <= 'Z') ? *a + 32 : (unsigned char)*a;
        int cb = (*b >= 'A' && *b <= 'Z') ? *b + 32 : (unsigned char)*b;
        if (ca != cb) return ca - cb;
        a++;
        b++;
    }
    if (*a || *b) return (unsigned char)*a - (unsigned char)*b;
    return strcmp(a0, b0);
}

static int name_qsort(const void *a, const void *b) {
    return name_cmp(*(char *const *)a, *(char *const *)b);
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* A file:// URL back to a path; 0 for anything else */
int url_to_path(const char *url, size_t url_len, char *out, size_t max) {
    if (max < 2 || url_len < 8 || strncasecmp(url, "file://", 7)) return 0;
    const char *host = url + 7, *end = url + url_len, *p = host;
    while (p < end && *p != '/') p++; /* the host part: must be empty or "localhost" */
    size_t hlen = (size_t)(p - host);
    if (p == end || (hlen > 0 && !(hlen == 9 && !strncasecmp(host, "localhost", 9)))) return 0;
    size_t n = 0;
    for (; p < end; p++) {
        if (n + 1 >= max) { out[0] = '\0'; return 0; }
        if (*p == '%' && end - p >= 3) {
            int hi = hex_val(p[1]), lo = hex_val(p[2]);
            int v = (hi >= 0 && lo >= 0) ? (hi << 4 | lo) : -1;
            if (v > 0) { out[n++] = (char)v; p += 2; continue; }
        }
        out[n++] = *p;
    }
    out[n] = '\0';
    return n > 0;
}

/* Drop the . folders and doubled slashes from a path, in place. (.. stays: through a
 * link it need not mean the folder the text before it names.) */
static void path_tidy(char *p) {
    char *w = p;
    for (const char *r = p; *r; ) {
        if (*r == '/' && w > p && w[-1] == '/') { r++; continue; }
        if (*r == '.' && (r == p || r[-1] == '/') && (r[1] == '/' || !r[1]) && r != p) { r += r[1] ? 2 : 1; continue; }
        *w++ = *r++;
    }
    if (w > p + 1 && w[-1] == '/') w--;
    *w = '\0';
}

/* Relative paths become absolute, so the list still means the same files later */
void pl_absolute(const char *path, char *out, size_t out_max) {
    char cwd[PATH_MAX];
    int n = (path[0] != '/' && getcwd(cwd, sizeof(cwd))) ? snprintf(out, out_max, "%s/%s", cwd, path)
                                                         : snprintf(out, out_max, "%s", path);
    if (n < 0 || (size_t)n >= out_max) out[0] = '\0'; /* too long to be any use cut short */
    path_tidy(out);
}

/* ============================================================================
 * PLAYLIST FILES: M3U (M3U8 is the same in UTF-8), PLS, and CUE sheets
 * ============================================================================ */

static int is_known(const char *path);

static int list_kind(const char *path) {
    const char *slash = strrchr(path, '/'), *dot = strrchr(path, '.');
    if (!dot || (slash && dot < slash)) return 0;
    if (!strcasecmp(dot, ".m3u") || !strcasecmp(dot, ".m3u8")) return 1;
    if (!strcasecmp(dot, ".pls")) return 2;
    if (!strcasecmp(dot, ".cue")) return 3;
    return 0;
}

int pl_is_list(const char *path) { return list_kind(path) != 0; }

/* A name a list gives, absolute or from the list's folder dir, as a path; and if
 * that is not there, as a list written on Windows means it: backslashes for
 * slashes, names in Latin-1. 0 if it is too long. */
static int resolve_path(const char *dir, const char *entry, char *path, size_t max) {
    char alt[1024];
    int n = (entry[0] == '/') ? snprintf(path, max, "%s", entry) : snprintf(path, max, "%s/%s", dir, entry);
    if (n < 0 || (size_t)n >= max) return 0;
    path_tidy(path);
    struct stat st;
    if (stat(path, &st) != 0) {
        char win[1024];
        int wn = (entry[0] == '/') ? snprintf(win, sizeof(win), "%s", entry) : snprintf(win, sizeof(win), "%s/%s", dir, entry);
        if (wn > 0 && (size_t)wn < sizeof(win)) {
            size_t off = (entry[0] == '/') ? 0 : strlen(dir);
            for (char *p = win + off; *p; p++) if (*p == '\\') *p = '/';
            path_tidy(win);
            if (strlen(win) < max) memcpy(path, win, strlen(win) + 1);
        }
        if (stat(path, &st) != 0 && latin1_utf8(path, alt, sizeof(alt)) && stat(alt, &st) == 0 && strlen(alt) < max)
            memcpy(path, alt, strlen(alt) + 1);
    }
    return 1;
}

/* One entry of a list: a path, absolute or from the list's folder, or a file URL.
 * Other URLs (streams) are passed over. A label and length the list gives go to the
 * item, until its tags are read. Returns the tracks added. */
static int list_entry(const char *dir, char *entry, const char *label, int secs, int count_only, int level) {
    while (*entry == ' ' || *entry == '\t') entry++;
    size_t len = strlen(entry);
    while (len && (entry[len - 1] == ' ' || entry[len - 1] == '\t')) entry[--len] = '\0';
    if (!len) return 0;
    char path[1024];
    if (!strncasecmp(entry, "file:", 5)) {
        if (!url_to_path(entry, len, path, sizeof(path))) return 0;
    } else if (strstr(entry, "://")) {
        return 0;
    } else if (!resolve_path(dir, entry, path, sizeof(path))) {
        return 0;
    }
    int before = g_pl.n, added = pl_add_path(path, 0, count_only, level + 1);
    if (!count_only && added == 1 && g_pl.n == before + 1) {
        PlItem *it = &g_pl.it[before];
        if (label[0]) utf8_copy((const uint8_t *)label, strlen(label), it->label, sizeof(it->label));
        if (secs >= 0) it->secs = secs;
    }
    return added;
}

/* The next line of text, cut out in place; NULL at the end */
static char *next_line(char **at) {
    char *line = *at;
    if (!line || !*line) return NULL;
    char *end = line + strcspn(line, "\r\n");
    *at = end + (*end ? strspn(end, "\r\n") : 0);
    *end = '\0';
    return line;
}

/* A text file, whole, ending in a 0 byte; NULL if it cannot be read */
static char *read_text(const char *path) {
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) { close(fd); return NULL; }
    size_t cap = (st.st_size > 0 && st.st_size <= (16L << 20)) ? (size_t)st.st_size : (1u << 16);
    if (cap < 4096) cap = 4096;
    size_t len = 0;
    char *text = (char *)malloc(cap + 1);
    while (text) {
        ssize_t got = read(fd, text + len, cap - len);
        if (got < 0) {
            if (errno == EINTR) continue;
            free(text);
            text = NULL;
            break;
        }
        if (got == 0) break;
        len += (size_t)got;
        if (len == cap) {
            if (cap >= (16u << 20)) break;
            size_t ncap = cap * 2;
            if (ncap > (16u << 20)) ncap = (16u << 20);
            char *grown = (char *)realloc(text, ncap + 1);
            if (!grown) break;
            text = grown;
            cap = ncap;
        }
    }
    close(fd);
    if (text) text[len] = '\0';
    return text;
}

/* The folder a list is in, for the names it gives */
static void list_dir(const char *path, char *dir, size_t max) {
    const char *slash = strrchr(path, '/');
    snprintf(dir, max, "%.*s", slash ? (int)(slash - path) : 1, slash ? path : ".");
    if (slash == path) snprintf(dir, max, "/");
}

static int add_cue(const char *path, int count_only, char ***refs, int *nrefs);

typedef struct {
    int id;
    char *file;
    char *title;
    int secs;
} PlsEntry;

static int pls_parse_num(const char *s, const char *eq) {
    if (s >= eq || *s < '0' || *s > '9') return -1;
    long v = 0;
    while (s < eq && *s >= '0' && *s <= '9') {
        v = v * 10 + (*s++ - '0');
        if (v > 1000000) return -1;
    }
    while (s < eq && (*s == ' ' || *s == '\t')) s++;
    return (s == eq) ? (int)v : -1;
}

static int add_list(const char *path, int count_only, int level) {
    if (level > 4) return 0;   /* lists inside lists, but not without end */
    if (list_kind(path) == 3) return add_cue(path, count_only, NULL, NULL);
    char *text = read_text(path);
    if (!text) return 0;
    char dir[1024];
    list_dir(path, dir, sizeof(dir));
    char *at = text + (!strncmp(text, "\xEF\xBB\xBF", 3) ? 3 : 0), *line, label[256] = "";
    int added = 0, secs = -1;
    if (list_kind(path) == 1) {
        while ((line = next_line(&at))) {
            if (!strncmp(line, "#EXTINF:", 8)) {
                /* #EXTINF:seconds [attributes],label; quoted attributes may hold commas */
                char *endp = NULL;
                long sv = strtol(line + 8, &endp, 10);
                secs = (endp != line + 8 && sv >= 0 && sv < INT_MAX) ? (int)sv : -1;
                int quoted = 0;
                char *p = line + 8;
                for (; *p && (quoted || *p != ','); p++) if (*p == '"') quoted = !quoted;
                snprintf(label, sizeof(label), "%s", *p ? p + 1 : "");
            } else if (line[0] && line[0] != '#') {
                added += list_entry(dir, line, label, secs, count_only, level);
                label[0] = '\0';
                secs = -1;
            }
        }
    } else {
        /* [playlist] with FileN=, TitleN= and LengthN= (in any grouping order) */
        PlsEntry *ent = NULL;
        int nent = 0, ecap = 0;
        while ((line = next_line(&at))) {
            while (*line == ' ' || *line == '\t') line++;
            char *eq = strchr(line, '=');
            if (!eq) continue;
            int kind = 0, id = -1;
            if (!strncasecmp(line, "File", 4))        { kind = 1; id = pls_parse_num(line + 4, eq); }
            else if (!strncasecmp(line, "Title", 5))  { kind = 2; id = pls_parse_num(line + 5, eq); }
            else if (!strncasecmp(line, "Length", 6)) { kind = 3; id = pls_parse_num(line + 6, eq); }
            if (!kind || id < 0) continue;
            int idx = -1;
            for (int i = 0; i < nent; i++) if (ent[i].id == id) { idx = i; break; }
            if (idx < 0) {
                if (nent == ecap) {
                    int nc = ecap ? ecap * 2 : 32;
                    PlsEntry *grown = (PlsEntry *)realloc(ent, sizeof(PlsEntry) * (size_t)nc);
                    if (!grown) break;
                    ent = grown;
                    ecap = nc;
                }
                idx = nent++;
                ent[idx].id = id;
                ent[idx].file = NULL;
                ent[idx].title = NULL;
                ent[idx].secs = -1;
            }
            if (kind == 1) ent[idx].file = eq + 1;
            else if (kind == 2) ent[idx].title = eq + 1;
            else if (kind == 3) {
                char *endp = NULL;
                long sv = strtol(eq + 1, &endp, 10);
                if (endp != eq + 1 && sv >= 0 && sv < INT_MAX) ent[idx].secs = (int)sv;
            }
        }
        for (int i = 0; i < nent; i++) {
            if (!ent[i].file) continue;
            char fbuf[1024];
            snprintf(fbuf, sizeof(fbuf), "%s", ent[i].file);
            added += list_entry(dir, fbuf, ent[i].title ? ent[i].title : "", ent[i].secs, count_only, level);
        }
        free(ent);
    }
    free(text);
    return added;
}

/* ============================================================================
 * CUE SHEETS: an album as one file, and where in it each track starts
 * ============================================================================ */

/* A list item for a CUE sheet's track: the file, with the stretch of it and names */
int pl_append_cue(const char *path, const PlCue *src) {
    PlCue *cue = (PlCue *)malloc(sizeof(PlCue));
    if (!cue) return 0;
    *cue = *src;
    cue->sheet = strdup(src->sheet ? src->sheet : "");
    if (!cue->sheet || !pl_append(path)) {
        free(cue->sheet);
        free(cue);
        return 0;
    }
    PlItem *it = &g_pl.it[g_pl.n - 1];
    it->cue = cue;
    char label[200];
    if (cue->performer[0]) snprintf(label, sizeof(label), "%s - %s", cue->performer, cue->title);
    else                   snprintf(label, sizeof(label), "%s", cue->title);
    utf8_copy((const uint8_t *)label, strlen(label), it->label, sizeof(it->label));
    it->secs = (cue->end >= 0) ? (cue->end - cue->start) / 75 : -1;
    it->probed = (cue->end >= 0);   /* only the last track's length needs the file's */
    return 1;
}

typedef struct { int number, start, pregap, audio; char title[100], performer[64]; } CueTrack;

/* A word of a CUE line, or a "quoted" string (tabs in it become spaces);
 * returns where the line goes on */
static char *cue_word(char *p, char *out, size_t max) {
    size_t n = 0;
    while (*p == ' ' || *p == '\t') p++;
    int quoted = (*p == '"');
    for (p += quoted; *p && (quoted ? *p != '"' : (*p != ' ' && *p != '\t')); p++)
        if (n + 1 < max) out[n++] = (*p == '\t') ? ' ' : *p;
    if (quoted && *p == '"') p++;
    out[n] = '\0';
    return p;
}

/* src into max bytes at dst, cut short at a whole character */
static void cue_copy(char *dst, size_t max, const char *src) {
    size_t n = strlen(src);
    if (n >= max) {
        n = max - 1;
        while (n > 0 && ((uint8_t)src[n] & 0xC0) == 0x80) n--;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* mm:ss:ff, in frames of 1/75 s; -1 if it is not that */
static int cue_time(const char *s) {
    int m, sec, fr;
    char end;
    if (sscanf(s, "%d:%d:%d%c", &m, &sec, &fr, &end) != 3 || m < 0 || m > 100000 || sec < 0 || sec > 59 || fr < 0 || fr > 74) return -1;
    return (m * 60 + sec) * 75 + fr;
}

/* The audio file a sheet's FILE line names. Sheets often name the WAV the album was
 * ripped to, encoded since: then the same name of another kind that is there. */
static int cue_file(const char *dir, const char *name, char *out, size_t max) {
    static const char *const EXT[] = { ".flac", ".wav", ".mp3", ".ogg", ".oga", ".opus", ".aiff", ".aif",
                                       ".FLAC", ".WAV", ".MP3", ".OGG", ".OGA", ".AIFF", ".AIF" };
    struct stat st;
    if (!name[0] || !resolve_path(dir, name, out, max)) return 0;
    if (stat(out, &st) == 0 && S_ISREG(st.st_mode)) return format_from_path(out) >= 0;
    char *slash = strrchr(out, '/'), *dot = strrchr(out, '.');
    if (!dot || (slash && dot < slash)) dot = out + strlen(out);
    for (size_t i = 0; i < sizeof(EXT) / sizeof(EXT[0]); i++) {
        if ((size_t)(dot - out) + strlen(EXT[i]) >= max) return 0;
        strcpy(dot, EXT[i]);
        if (stat(out, &st) == 0 && S_ISREG(st.st_mode)) return 1;
    }
    return 0;
}

/* The tracks of one FILE: each runs to where the next one begins, the last to the
 * end of the file. When entries != NULL, appends CueEntry records into *entries;
 * otherwise appends to g_pl (or counts when count_only != 0). */
static int cue_flush(const char *sheet, const char *file, const PlCue *album, CueTrack *tr, int n,
                     int count_only, CueEntry **entries, int *nentries, int *cap) {
    int added = 0;
    if (!entries && !count_only && is_known(file)) return 0;
    for (int k = 0; file[0] && k < n; k++) {
        int start = (tr[k].start >= 0) ? tr[k].start : tr[k].pregap, end = -1;
        for (int j = k + 1; j < n && end < 0; j++) end = (tr[j].start >= 0) ? tr[j].start : tr[j].pregap;
        if (!tr[k].audio || start < 0 || (end >= 0 && end <= start)) continue;
        if (entries) {
            if (*nentries == *cap) {
                int nc = *cap ? *cap * 2 : 16;
                CueEntry *grown = (CueEntry *)realloc(*entries, sizeof(CueEntry) * (size_t)nc);
                if (!grown) break;
                *entries = grown;
                *cap = nc;
            }
            CueEntry *e = &(*entries)[(*nentries)++];
            memset(e, 0, sizeof(*e));
            snprintf(e->file, sizeof(e->file), "%s", file);
            e->start = start;
            e->end = end;
            e->number = tr[k].number;
            snprintf(e->album, sizeof(e->album), "%s", album->album);
            snprintf(e->performer, sizeof(e->performer), "%s",
                     tr[k].performer[0] ? tr[k].performer : album->performer);
            if (tr[k].title[0]) snprintf(e->title, sizeof(e->title), "%s", tr[k].title);
            else                snprintf(e->title, sizeof(e->title), "Track %02d", tr[k].number);
            added++;
            continue;
        }
        if (count_only) { added++; continue; }
        PlCue cue = *album;
        cue.sheet = (char *)sheet;
        cue.start = start;
        cue.end = end;
        cue.number = tr[k].number;
        if (tr[k].performer[0]) snprintf(cue.performer, sizeof(cue.performer), "%s", tr[k].performer);
        if (tr[k].title[0]) snprintf(cue.title, sizeof(cue.title), "%s", tr[k].title);
        else                snprintf(cue.title, sizeof(cue.title), "Track %02d", tr[k].number);
        if (!pl_append_cue(file, &cue)) break;
        added++;
    }
    return added;
}

/* Parse a CUE sheet: append to g_pl, count tracks, collect referenced audio files,
 * or populate an array of CueEntry records (when entries != NULL). */
static int parse_cue_internal(const char *path, int count_only, char ***refs, int *nrefs,
                              CueEntry **entries, int *nentries) {
    char *text = read_text(path), *conv = NULL;
    if (!text) return 0;
    if (!utf8_ok(text)) {   /* not UTF-8: then Latin-1, as older rippers wrote */
        size_t len = strlen(text);
        conv = (char *)malloc(len * 2 + 1);
        if (conv && latin1_utf8(text, conv, len * 2 + 1)) { free(text); text = conv; }
        else free(conv);
    }
    char dir[1024], file[1024] = "", word[1024], num[16];
    list_dir(path, dir, sizeof(dir));
    PlCue album;
    memset(&album, 0, sizeof(album));
    CueTrack *tr = (CueTrack *)malloc(sizeof(CueTrack) * 100);
    int n = 0, added = 0, skip_track = 0, cap = 0;
    char *at = text + (!strncmp(text, "\xEF\xBB\xBF", 3) ? 3 : 0), *line;
    while (tr && (line = next_line(&at))) {
        char *p = cue_word(line, word, sizeof(word));
        if (!strcasecmp(word, "FILE") || !strcasecmp(word, "TRACK") || !strcasecmp(word, "INDEX")) {
            if (!strcasecmp(word, "FILE")) {
                int got = cue_flush(path, file, &album, tr, n, count_only || refs, entries, nentries, &cap);
                if (got && refs) {
                    char **grown = (char **)realloc(*refs, sizeof(char *) * (size_t)(*nrefs + 1));
                    if (grown && (grown[*nrefs] = strdup(file))) (*nrefs)++;
                    if (grown) *refs = grown;
                }
                if (!refs) added += got;
                n = 0;
                skip_track = 0;
                cue_word(p, word, sizeof(word));
                if (!cue_file(dir, word, file, sizeof(file))) file[0] = '\0';
            } else if (!strcasecmp(word, "TRACK")) {
                if (n >= 100) { skip_track = 1; continue; }
                skip_track = 0;
                p = cue_word(p, num, sizeof(num));
                cue_word(p, word, sizeof(word));
                memset(&tr[n], 0, sizeof(CueTrack));
                tr[n].number = atoi(num);
                tr[n].start = tr[n].pregap = -1;
                tr[n].audio = !strcasecmp(word, "AUDIO");
                n++;
            } else if (!strcasecmp(word, "INDEX") && n > 0 && !skip_track) {
                p = cue_word(p, num, sizeof(num));
                cue_word(p, word, sizeof(word));
                if (num[0] >= '0' && num[0] <= '9') {
                    int idx_no = atoi(num);
                    if (idx_no == 1) tr[n - 1].start = cue_time(word);
                    else if (idx_no == 0) tr[n - 1].pregap = cue_time(word);
                }
            }
        } else if (!strcasecmp(word, "TITLE") || !strcasecmp(word, "PERFORMER")) {
            /* before the first track the album's, after it the track's */
            if (skip_track) continue;
            int title = !strcasecmp(word, "TITLE");
            cue_word(p, word, sizeof(word));
            if (n > 0) cue_copy(title ? tr[n - 1].title : tr[n - 1].performer, title ? sizeof(tr->title) : sizeof(tr->performer), word);
            else       cue_copy(title ? album.album : album.performer, title ? sizeof(album.album) : sizeof(album.performer), word);
        }
    }
    int got = tr ? cue_flush(path, file, &album, tr, n, count_only || refs, entries, nentries, &cap) : 0;
    if (got && refs) {
        char **grown = (char **)realloc(*refs, sizeof(char *) * (size_t)(*nrefs + 1));
        if (grown && (grown[*nrefs] = strdup(file))) (*nrefs)++;
        if (grown) *refs = grown;
    }
    if (!refs) added += got;
    free(tr);
    free(text);
    return added;
}

static int add_cue(const char *path, int count_only, char ***refs, int *nrefs) {
    return parse_cue_internal(path, count_only, refs, nrefs, NULL, NULL);
}

int cue_parse(const char *cue_path, CueEntry **out_entries, int *out_count) {
    *out_entries = NULL;
    *out_count = 0;
    int n = parse_cue_internal(cue_path, 0, NULL, NULL, out_entries, out_count);
    if (n <= 0) {
        free(*out_entries);
        *out_entries = NULL;
        *out_count = 0;
        return 0;
    }
    return 1;
}

/* Read list item i into t: its file, and for a CUE sheet's track only its stretch
 * of it, under the sheet's names. If playing holds that same file, for another of
 * the sheet's tracks, it is shared rather than read again (the caller holds the
 * lock). t is replaced only on success. */
int pl_load(int i, Track *t, Track *playing) {
    if (i < 0 || i >= g_pl.n) return 0;
    char path[1024];
    PlCue cue;
    int cued = g_pl.it[i].cue != NULL;
    snprintf(path, sizeof(path), "%s", g_pl.it[i].path);
    if (cued) cue = *g_pl.it[i].cue;
    static Track loaded;
    memset(&loaded, 0, sizeof(loaded));
    if (!(pl_shares(i, playing) ? track_share(playing, &loaded) : load_track(path, &loaded))) return 0;
    if (cued) {
        double rate = loaded.sample_rate;
        long first = lround(cue.start * rate / 75.0), last = (cue.end >= 0) ? lround(cue.end * rate / 75.0) : 0;
        if (!track_set_range(&loaded, first, last ? last - first : 0)) {
            track_free(&loaded);
            return 0;
        }
        loaded.range[0] = cue.start;
        loaded.range[1] = cue.end;
        snprintf(loaded.song, sizeof(loaded.song), "%s", cue.title);
        snprintf(loaded.artist, sizeof(loaded.artist), "%s", cue.performer);
        snprintf(loaded.tags.title, sizeof(loaded.tags.title), "%s", cue.title);
        if (cue.performer[0]) snprintf(loaded.tags.artist, sizeof(loaded.tags.artist), "%s", cue.performer);
        if (cue.album[0]) snprintf(loaded.tags.album, sizeof(loaded.tags.album), "%s", cue.album);
        loaded.tags.track_no = cue.number;
        loaded.tags.track_total = 0;   /* the file's, if any, is not the sheet's */
        if (cue.performer[0]) snprintf(loaded.title, sizeof(loaded.title), "%s - %s", cue.performer, cue.title);
        else                  snprintf(loaded.title, sizeof(loaded.title), "%s", cue.title);
    }
    track_free(t);
    *t = loaded;
    memset(&loaded, 0, sizeof(loaded));
    return 1;
}

/* Can list item i be had from the track playing, without reading its file? So it
 * can when both are a CUE sheet's tracks of the same file. */
int pl_shares(int i, const Track *playing) {
    return playing && i >= 0 && i < g_pl.n && g_pl.it[i].cue && playing->buf && playing->range[1] != 0 &&
           !track_cut(playing) && !strcmp(playing->path, g_pl.it[i].path);
}

/* Is t what list item i plays? (A CUE sheet's tracks share one file.) */
int pl_item_is(int i, const Track *t) {
    if (i < 0 || i >= g_pl.n || strcmp(t->path, g_pl.it[i].path)) return 0;
    const PlCue *cue = g_pl.it[i].cue;
    return cue ? (t->range[0] == cue->start && t->range[1] == cue->end) : (t->range[0] == 0 && t->range[1] == 0);
}

/* The deepest folder holding every item, or "" when that is only the root */
void pl_common_dir(char *out, size_t max) {
    out[0] = '\0';
    if (!g_pl.n) return;
    size_t len = strlen(g_pl.it[0].path);
    for (int i = 0; i < g_pl.n; i++) {
        const char *p = g_pl.it[i].path, *q = g_pl.it[0].path;
        size_t k = 0;
        while (k < len && p[k] && p[k] == q[k]) k++;
        len = k;
    }
    while (len > 0 && g_pl.it[0].path[len] != '/') len--;   /* back to a whole folder name */
    if (len > 0 && len < max) snprintf(out, max, "%.*s", (int)len, g_pl.it[0].path);
}

/* The list as an M3U8 file: the tracks inside the file's folder by their path from
 * it, so the folder can move with them, the others by their whole path. Returns
 * the tracks written, or -1. */
int pl_save_m3u(const char *path) {
    char tmp[1120];
    int tn = snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    if (tn < 0 || (size_t)tn >= sizeof(tmp)) return -1;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); unlink(tmp); return -1; }
    const char *slash = strrchr(path, '/');
    size_t dlen = slash ? (size_t)(slash - path) : 0;
    int n = 0;
    fprintf(f, "#EXTM3U\n");
    for (int i = 0; i < g_pl.n; i++) {
        const PlItem *it = &g_pl.it[i];
        const char *p = it->cue ? it->cue->sheet : it->path, *dot = "";
        if (strchr(p, '\n') || strchr(p, '\r')) continue;
        /* a CUE sheet's tracks: the sheet, once for each run of them */
        if (it->cue && i > 0 && g_pl.it[i - 1].cue && !strcmp(g_pl.it[i - 1].cue->sheet, p)) { n++; continue; }
        if (slash && !strncmp(p, path, dlen) && p[dlen] == '/') {
            p += dlen + 1;
            /* a name a reader would take for a comment, a URL or padding keeps a ./ */
            if (p[0] == '#' || p[0] == ' ' || p[0] == '\t' || strstr(p, "://") || !strncasecmp(p, "file:", 5)) dot = "./";
        }
        if (!it->cue) fprintf(f, "#EXTINF:%d,%.*s\n", it->secs, (int)strcspn(it->label, "\r\n"), it->label);
        fprintf(f, "%s%s\n", dot, p);
        n++;
    }
    int bad = ferror(f) || fflush(f) != 0 || fsync(fileno(f)) != 0;
    if (fclose(f) != 0 || bad || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return n;
}

/* ============================================================================
 * THE LIST'S FOLDERS, and what is new in them
 * ============================================================================ */

/* Is path in the folder dir, or, deep, in one of those in it? */
static int in_folder(const char *path, const char *dir, int deep) {
    size_t n = strlen(dir);
    if (n == 1) n = 0;   /* the root's slash is the one before the name */
    return !strncmp(path, dir, n) && path[n] == '/' && (deep || !strchr(path + n + 1, '/'));
}

void pl_folder(const char *path, int deep) {
    PlFolders *f = &g_pl_folders;
    for (int i = 0; i < f->n; i++) {
        if (strcmp(f->dir[i].path, path)) continue;
        if (deep && !f->dir[i].deep) { f->dir[i].deep = 1; f->rev++; g_pl.rev++; }
        return;
    }
    if (f->n == f->cap) {
        int cap = f->cap ? f->cap * 2 : 8;
        PlFolder *grown = (PlFolder *)realloc(f->dir, sizeof(PlFolder) * (size_t)cap);
        if (!grown) return;
        f->dir = grown;
        f->cap = cap;
    }
    char *copy = strdup(path);
    if (!copy) return;
    f->dir[f->n++] = (PlFolder){ copy, deep };
    f->rev++;
    g_pl.rev++;   /* the folders are saved with the list */
}

int pl_left_out(const char *path) {
    for (int i = 0; i < g_pl_folders.out_n; i++)
        if (!strcmp(g_pl_folders.out[i], path)) return 1;
    return 0;
}

void pl_leave_out(const char *path) {
    PlFolders *f = &g_pl_folders;
    int inside = 0;
    for (int i = 0; i < f->n && !inside; i++) inside = in_folder(path, f->dir[i].path, f->dir[i].deep);
    if (!inside || pl_left_out(path)) return;
    if (f->out_n == f->out_cap) {
        int cap = f->out_cap ? f->out_cap * 2 : 16;
        char **grown = (char **)realloc(f->out, sizeof(char *) * (size_t)cap);
        if (!grown) return;
        f->out = grown;
        f->out_cap = cap;
    }
    if ((f->out[f->out_n] = strdup(path))) f->out_n++;
    g_pl.rev++;
}

void pl_left_out_gone(const char *path) {
    PlFolders *f = &g_pl_folders;
    for (int i = 0; i < f->out_n; i++) {
        if (strcmp(f->out[i], path)) continue;
        free(f->out[i]);
        f->out[i] = f->out[--f->out_n];
        g_pl.rev++;
        return;
    }
}

/* What from became, for path: that itself or something in it; NULL for any other path */
static char *renamed(const char *path, const char *from, const char *to) {
    size_t n = strlen(from);
    if (strncmp(path, from, n) || (path[n] && path[n] != '/')) return NULL;
    char *out = (char *)malloc(strlen(to) + strlen(path + n) + 1);
    if (out) { strcpy(out, to); strcat(out, path + n); }
    return out;
}

static void rename_in(char **path, const char *from, const char *to) {
    char *now = renamed(*path, from, to);
    if (now) { free(*path); *path = now; }
}

int pl_renamed(const char *from, const char *to) {
    if (pl_find(to) >= 0) return 0;
    int count = 0;
    for (int i = 0; i < g_pl.n; i++) {
        PlItem *it = &g_pl.it[i];
        if (it->cue) rename_in(&it->cue->sheet, from, to);
        char *now = renamed(it->path, from, to);
        if (!now) continue;
        free(it->path);
        it->path = now;
        it->bad = 0;
        if (!it->cue) { label_from_path(it); it->probed = 0; }
        count++;
    }
    for (int i = 0; i < g_pl_folders.n; i++) rename_in(&g_pl_folders.dir[i].path, from, to);
    for (int i = 0; i < g_pl_folders.out_n; i++) rename_in(&g_pl_folders.out[i], from, to);
    if (count) g_pl.rev++;
    pthread_mutex_lock(&g_lock);
    Track *open[2] = { &g_eng.trk, &g_eng.next };
    for (int i = 0; i < 2; i++) {
        char *now = open[i]->path[0] ? renamed(open[i]->path, from, to) : NULL;
        if (now && strlen(now) < sizeof(open[i]->path)) strcpy(open[i]->path, now);
        free(now);
    }
    pthread_mutex_unlock(&g_lock);
    return count;
}

int pl_rewritten(const char *path) {
    int count = 0;
    for (int i = 0; i < g_pl.n; i++) {
        if (strcmp(g_pl.it[i].path, path)) continue;
        g_pl.it[i].bad = 0;
        if (!g_pl.it[i].cue) g_pl.it[i].probed = 0;
        count++;
    }
    return count;
}

/* While pl_add_new() is at work: the paths listed or left out, in order; adding passes them over */
static const char **g_known;
static int g_known_n;

static int path_cmp(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static int is_known(const char *path) {
    return g_known && bsearch(&path, g_known, (size_t)g_known_n, sizeof(char *), path_cmp) != NULL;
}

typedef struct { dev_t dev; ino_t ino; } DirId;

static int pl_add_path_rec(const char *path, int deep, int count_only, int level, DirId *anc, int nanc) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    if (S_ISREG(st.st_mode)) {
        if (pl_is_list(path)) return add_list(path, count_only, level);
        if (format_from_path(path) < 0) return 0;
        if (is_known(path)) return 0;
        if (count_only) return 1;
        return pl_append(path);
    }
    if (!S_ISDIR(st.st_mode) || level > 16 || nanc >= 32) return 0;
    for (int i = 0; i < nanc; i++)
        if (anc[i].dev == st.st_dev && anc[i].ino == st.st_ino) return 0;
    anc[nanc].dev = st.st_dev;
    anc[nanc].ino = st.st_ino;
    DIR *d = opendir(path);
    if (!d) return 0;
    char **names = NULL;
    int n = 0, cap = 0, added = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        if (n == cap) {
            int grown_cap = cap ? cap * 2 : 64;
            char **grown = (char **)realloc(names, sizeof(char *) * (size_t)grown_cap);
            if (!grown) break;
            names = grown;
            cap = grown_cap;
        }
        if (!(names[n] = strdup(e->d_name))) break;
        n++;
    }
    closedir(d);
    if (n) qsort(names, (size_t)n, sizeof(char *), name_qsort);
    char **split = NULL;
    int nsplit = 0;
    for (int i = 0; i < n; i++) {
        char child[1024];
        int len = snprintf(child, sizeof(child), "%s/%s", path, names[i]);
        if (len > 0 && len < (int)sizeof(child) && list_kind(child) == 3) add_cue(child, 1, &split, &nsplit);
    }
    for (int i = 0; i < n; i++) {
        char child[1024];
        int len = snprintf(child, sizeof(child), "%s/%s", path, names[i]), kind = list_kind(names[i]), is_split = 0;
        if (len > 0 && len < (int)sizeof(child)) {
            char tidy[1024];
            memcpy(tidy, child, (size_t)len + 1);
            path_tidy(tidy);
            for (int k = 0; k < nsplit && !is_split; k++) is_split = !strcmp(split[k], tidy);
            struct stat cs;
            if (stat(child, &cs) == 0 && ((S_ISREG(cs.st_mode) && (kind == 0 || kind == 3) && !is_split) || (deep && S_ISDIR(cs.st_mode))))
                added += pl_add_path_rec(child, deep, count_only, level + 1, anc, nanc + 1);
        }
        free(names[i]);
    }
    for (int k = 0; k < nsplit; k++) free(split[k]);
    free(split);
    free(names);
    return added;
}

int pl_add_path(const char *path0, int deep, int count_only, int level) {
    DirId anc[32];
    char path[1024];
    struct stat st;
    if (strlen(path0) >= sizeof(path)) return 0;
    strcpy(path, path0);
    path_tidy(path);
    /* a folder given as such, not by a list */
    if (!count_only && level == 0 && path[0] == '/' && stat(path, &st) == 0 && S_ISDIR(st.st_mode)) pl_folder(path, deep);
    return pl_add_path_rec(path, deep, count_only, level, anc, 0);
}

int pl_add_new(const char *dir, int deep) {
    PlFolders *f = &g_pl_folders;
    int before = g_pl.n, order_n = g_pl.order_n;
    const char **known = (const char **)malloc(sizeof(char *) * (size_t)(g_pl.n + f->out_n + 1));
    if (!known) return 0;
    /* (the items may move as the list grows, their paths do not) */
    for (int i = 0; i < g_pl.n; i++) known[i] = g_pl.it[i].path;
    for (int i = 0; i < f->out_n; i++) known[g_pl.n + i] = f->out[i];
    g_known = known;
    g_known_n = g_pl.n + f->out_n;
    qsort(known, (size_t)g_known_n, sizeof(char *), path_cmp);
    DirId anc[32];
    int added = pl_add_path_rec(dir, deep, 0, 0, anc, 0);
    free(known);
    g_known = NULL;
    g_known_n = 0;
    if (order_n == before && added > 0 && g_shuffle) {
        /* Each to a random place in the rest of the shuffle, though not right after the
         * playing track: the one there may be fading in already */
        for (int i = before; i < g_pl.n; i++) {
            int from = g_pl.pos + 2 < order_n ? g_pl.pos + 2 : order_n;
            int at = from + (int)(pl_random() % (uint32_t)(order_n - from + 1));
            memmove(g_pl.order + at + 1, g_pl.order + at, sizeof(int) * (size_t)(order_n - at));
            g_pl.order[at] = i;
            order_n++;
        }
        g_pl.order_n = order_n;
    }
    return added;
}

int pl_find(const char *path) {
    for (int i = 0; i < g_pl.n; i++)
        if (!strcmp(g_pl.it[i].path, path)) return i;
    return -1;
}

/* A new random order. Keeping the current track first when it continues the
 * present listen; otherwise a new round, which must not open with what was just
 * heard. pos is left so the next step lands on the right item. */
static void pl_order_make(int keep_current) {
    for (int i = 0; i < g_pl.n; i++) g_pl.order[i] = i;
    for (int i = g_pl.n - 1; i > 0; i--) { /* Fisher-Yates */
        int j = (int)(pl_random() % (uint32_t)(i + 1));
        int t = g_pl.order[i];
        g_pl.order[i] = g_pl.order[j];
        g_pl.order[j] = t;
    }
    g_pl.order_n = g_pl.n;
    g_pl.pos = -1;
    if (g_pl.cur < 0) return;
    for (int i = 0; i < g_pl.n; i++) {
        if (g_pl.order[i] != g_pl.cur) continue;
        if (keep_current) {
            g_pl.order[i] = g_pl.order[0];
            g_pl.order[0] = g_pl.cur;
            g_pl.pos = 0;
        } else if (i == 0 && g_pl.n > 1) {
            g_pl.order[0] = g_pl.order[g_pl.n - 1];
            g_pl.order[g_pl.n - 1] = g_pl.cur;
        }
        break;
    }
}

/* The item step away (1 or -1) in play order, past any that would not load. Past
 * the end it wraps around (a new shuffle round starts a new order), except when a
 * track ended by itself with repeat off: then -1, and playback stops. With commit
 * the list moves there. */
int pl_walk(int step, int ended, int commit) {
    if (g_pl.n == 0) return -1;
    /* Forward walk drains the "Play Next" queue first without disturbing shuffle or order */
    if (step > 0 && g_pl.queue_n > 0) {
        int scan = 0;
        while (scan < g_pl.queue_n) {
            int qi = g_pl.queue[scan];
            if (qi >= 0 && qi < g_pl.n && !g_pl.it[qi].bad) {
                if (commit) {
                    int drop = scan + 1;
                    memmove(g_pl.queue, g_pl.queue + drop, sizeof(int) * (size_t)(g_pl.queue_n - drop));
                    g_pl.queue_n -= drop;
                    g_pl.cur = qi;
                    g_pl.rev++;
                }
                return qi;
            }
            scan++;
        }
        if (commit) { g_pl.queue_n = 0; g_pl.rev++; }
    }
    int stop = ended && g_repeat == REPEAT_OFF;
    if (!g_shuffle) {
        g_pl.order_n = 0;
        int i = (g_pl.cur >= 0) ? g_pl.cur : (step > 0) ? g_pl.gap - 1 : g_pl.gap;
        for (int tries = 0; tries < g_pl.n; tries++) {
            i += step;
            if (i >= g_pl.n) {
                if (stop) return -1;
                i = 0;
            } else if (i < 0) {
                i = g_pl.n - 1;
            }
            if (!g_pl.it[i].bad) {
                if (commit) g_pl.cur = i;
                return i;
            }
        }
        return -1;
    }
    if (g_pl.order_n != g_pl.n) pl_order_make(1);
    int p = g_pl.pos;
    for (int tries = 0; tries < g_pl.n * 2; tries++) {
        p += step;
        if (p >= g_pl.n) {
            if (stop || !commit) return -1;
            pl_order_make(0);
            p = 0;
        } else if (p < 0) {
            p = g_pl.n - 1;
        }
        int i = g_pl.order[p];
        if (!g_pl.it[i].bad) {
            if (commit) {
                g_pl.cur = i;
                g_pl.pos = p;
            }
            return i;
        }
    }
    return -1;
}

/* Make item i the current one, wherever it stands in the shuffled order */
void pl_set_cur(int i) {
    g_pl.cur = i;
    if (g_shuffle && g_pl.order_n == g_pl.n)
        for (int p = 0; p < g_pl.n; p++)
            if (g_pl.order[p] == i) g_pl.pos = p;
}

void pl_remove(int i) {
    if (i < 0 || i >= g_pl.n) return;
    /* it is to stay out of the list, unless others of a CUE sheet's tracks still play its file */
    int others = 0;
    for (int k = 0; k < g_pl.n && !others; k++) others = k != i && !strcmp(g_pl.it[k].path, g_pl.it[i].path);
    if (!others) pl_leave_out(g_pl.it[i].path);
    item_free(&g_pl.it[i]);
    memmove(&g_pl.it[i], &g_pl.it[i + 1], sizeof(PlItem) * (size_t)(g_pl.n - i - 1));
    g_pl.n--;
    g_pl.order_n = 0;
    /* Remove i from Play Next queue and shift indices above i */
    int qout = 0;
    for (int k = 0; k < g_pl.queue_n; k++) {
        int qi = g_pl.queue[k];
        if (qi == i) continue;
        g_pl.queue[qout++] = (qi > i) ? qi - 1 : qi;
    }
    g_pl.queue_n = qout;
    g_pl.rev++;
    if (g_pl.cur == i) { g_pl.cur = -1; g_pl.gap = i; }
    else if (g_pl.cur > i) g_pl.cur--;
    else if (g_pl.cur < 0 && g_pl.gap > i) g_pl.gap--;
}

static int remap_moved(int idx, int from, int to) {
    if (idx == from) return to;
    if (from < to && idx > from && idx <= to) return idx - 1;
    if (from > to && idx >= to && idx < from) return idx + 1;
    return idx;
}

/* Reorder playlist item from index `from` to index `to`, keeping cur, shuffle, and queue aligned */
int pl_move(int from, int to) {
    if (from < 0 || from >= g_pl.n || to < 0 || to >= g_pl.n || from == to) return 0;
    PlItem moved = g_pl.it[from];
    if (from < to)
        memmove(&g_pl.it[from], &g_pl.it[from + 1], sizeof(PlItem) * (size_t)(to - from));
    else
        memmove(&g_pl.it[to + 1], &g_pl.it[to], sizeof(PlItem) * (size_t)(from - to));
    g_pl.it[to] = moved;
    if (g_pl.cur >= 0) g_pl.cur = remap_moved(g_pl.cur, from, to);
    else               g_pl.gap = remap_moved(g_pl.gap, from, to);
    for (int k = 0; k < g_pl.order_n; k++) g_pl.order[k] = remap_moved(g_pl.order[k], from, to);
    for (int k = 0; k < g_pl.queue_n; k++) g_pl.queue[k] = remap_moved(g_pl.queue[k], from, to);
    g_pl.rev++;
    return 1;
}

int pl_queue_pos(int idx) {
    for (int k = 0; k < g_pl.queue_n; k++)
        if (g_pl.queue[k] == idx) return k + 1;
    return 0;
}

int pl_queue_add(int idx) {
    if (idx < 0 || idx >= g_pl.n || g_pl.it[idx].bad) return 0;
    int existing = pl_queue_pos(idx);
    if (existing) return existing;
    if (g_pl.queue_n == g_pl.queue_cap) {
        int cap = g_pl.queue_cap ? g_pl.queue_cap * 2 : 32;
        int *grown = (int *)realloc(g_pl.queue, sizeof(int) * (size_t)cap);
        if (!grown) return 0;
        g_pl.queue = grown;
        g_pl.queue_cap = cap;
    }
    g_pl.queue[g_pl.queue_n++] = idx;
    g_pl.rev++;
    return g_pl.queue_n;
}

void pl_queue_remove(int idx) {
    int out = 0;
    for (int k = 0; k < g_pl.queue_n; k++)
        if (g_pl.queue[k] != idx) g_pl.queue[out++] = g_pl.queue[k];
    if (out != g_pl.queue_n) {
        g_pl.queue_n = out;
        g_pl.rev++;
    }
}

int pl_queue_toggle(int idx) {
    if (pl_queue_pos(idx)) { pl_queue_remove(idx); return 0; }
    return pl_queue_add(idx);
}

void pl_queue_clear(void) {
    if (g_pl.queue_n) { g_pl.queue_n = 0; g_pl.rev++; }
}

typedef struct {
    PlItem it;
    int orig_idx;
} PlSortRow;

static int g_sort_key_mode;

static void split_artist_title(const PlItem *it, char *artist, size_t amax, char *title, size_t tmax) {
    artist[0] = '\0';
    title[0] = '\0';
    if (it->cue) {
        snprintf(artist, amax, "%s", it->cue->performer);
        snprintf(title, tmax, "%s", it->cue->title);
        return;
    }
    const char *dash = strstr(it->label, " - ");
    if (dash) {
        snprintf(artist, amax, "%.*s", (int)(dash - it->label), it->label);
        snprintf(title, tmax, "%s", dash + 3);
    } else {
        snprintf(title, tmax, "%s", it->label);
    }
}

static const char *path_base(const char *path) {
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

static int pl_sort_cmp(const void *va, const void *vb) {
    const PlSortRow *a = (const PlSortRow *)va, *b = (const PlSortRow *)vb;
    int c = 0;
    if (g_sort_key_mode == PL_SORT_DURATION) {
        int sa = (a->it.secs >= 0) ? a->it.secs : INT_MAX;
        int sb = (b->it.secs >= 0) ? b->it.secs : INT_MAX;
        if (sa != sb) return (sa < sb) ? -1 : 1;
        c = name_cmp(a->it.label, b->it.label);
    } else if (g_sort_key_mode == PL_SORT_FILENAME) {
        c = name_cmp(path_base(a->it.path), path_base(b->it.path));
        if (!c && a->it.cue && b->it.cue) c = a->it.cue->start - b->it.cue->start;
    } else {
        char aa[200], ta[200], ab[200], tb[200];   /* as long as a label */
        split_artist_title(&a->it, aa, sizeof(aa), ta, sizeof(ta));
        split_artist_title(&b->it, ab, sizeof(ab), tb, sizeof(tb));
        if (g_sort_key_mode == PL_SORT_ARTIST) {
            /* Items without an artist sort after items with one */
            if ((aa[0] == '\0') != (ab[0] == '\0')) return aa[0] ? -1 : 1;
            c = name_cmp(aa, ab);
            if (!c) c = name_cmp(ta, tb);
        } else {
            c = name_cmp(ta, tb);
            if (!c) c = name_cmp(aa, ab);
        }
    }
    return c ? c : (a->orig_idx - b->orig_idx);
}

/* Sort the playlist by artist, title, duration, or filename while preserving cur, shuffle, and queue */
void pl_sort(int mode) {
    if (mode < 0 || mode >= PL_SORT_COUNT) mode = PL_SORT_FILENAME;
    g_pl.sort_mode = mode;
    if (g_pl.n <= 1) return;
    PlSortRow *rows = (PlSortRow *)malloc(sizeof(PlSortRow) * (size_t)g_pl.n);
    int *inv = (int *)malloc(sizeof(int) * (size_t)g_pl.n);
    if (!rows || !inv) { free(rows); free(inv); return; }
    for (int i = 0; i < g_pl.n; i++) { rows[i].it = g_pl.it[i]; rows[i].orig_idx = i; }
    g_sort_key_mode = mode;
    qsort(rows, (size_t)g_pl.n, sizeof(PlSortRow), pl_sort_cmp);
    for (int i = 0; i < g_pl.n; i++) {
        g_pl.it[i] = rows[i].it;
        inv[rows[i].orig_idx] = i;
    }
    if (g_pl.cur >= 0 && g_pl.cur < g_pl.n) g_pl.cur = inv[g_pl.cur];
    for (int k = 0; k < g_pl.order_n; k++)
        if (g_pl.order[k] >= 0 && g_pl.order[k] < g_pl.n) g_pl.order[k] = inv[g_pl.order[k]];
    for (int k = 0; k < g_pl.queue_n; k++)
        if (g_pl.queue[k] >= 0 && g_pl.queue[k] < g_pl.n) g_pl.queue[k] = inv[g_pl.queue[k]];
    free(rows);
    free(inv);
    g_pl.rev++;
}

/* The list for a file opened: its whole folder, with it the current item; or for a
 * playlist file, what it lists, from the first */
void pl_set_folder(const char *file) {
    char abs_path[1024], dir[1024];
    pl_absolute(file, abs_path, sizeof(abs_path));
    if (pl_is_list(abs_path)) {
        pl_clear();
        pl_add_path(abs_path, 1, 0, 0);
        g_pl.cur = g_pl.n ? 0 : -1;
        return;
    }
    const char *slash = strrchr(abs_path, '/');
    snprintf(dir, sizeof(dir), "%.*s", (slash && slash > abs_path) ? (int)(slash - abs_path) : 1, abs_path);
    pl_clear();
    pl_add_path(dir, 0, 0, 0);
    int i = pl_find(abs_path);
    if (i < 0 && pl_append(abs_path)) i = g_pl.n - 1; /* some file of an unlisted type, or a moved one */
    g_pl.cur = i;
}

/* Keep the current track in view */
void pl_show_current(void) {
    if (g_pl.cur >= 0 && (g_pl.cur < g_pl.scroll || g_pl.cur >= g_pl.scroll + 10)) {
        g_pl.scroll = g_pl.cur - 4;
        if (g_pl.scroll < 0) g_pl.scroll = 0;
    }
}

/* Fill in an item's tags and length without reading the whole file: mapping it
 * brings in only the pages that are touched */
void pl_probe(PlItem *it) {
    it->probed = 1;
    int fd = open(it->path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return;
    struct stat st;
    uint8_t *map = (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 16)
        ? filemap_open(fd, (size_t)st.st_size) : NULL;
    close(fd);
    if (!map) return;
    static Track t;
    memset(&t, 0, sizeof(t));
    t.probe_only = 1;
    t.buf = map;
    t.size = (size_t)st.st_size;
    const uint8_t *b = t.buf;
    size_t size = t.size;
    long seconds = -1;
    if (wav_open(&t) || aiff_open(&t)) {
        seconds = t.total_samples / t.sample_rate;
    } else {
        size_t pos = 0;
        if (!memcmp(b, "ID3", 3)) {
            pos = parse_id3v2(b, size, t.artist, sizeof(t.artist), t.song, sizeof(t.song), &t.tags);
        }
        if (pos == 0 && !memcmp(b, "OggS", 4)) {
            int rate = 0;
            long total = 0;
            uint8_t *comments = NULL;
            size_t comments_len = 0;
            if (vorbis_probe(b, size, &rate, &total, &comments, &comments_len) ||
                opus_probe(b, size, &rate, &total, &comments, &comments_len)) {
                seconds = total / rate;
                if (comments) flac_comments(&t, comments, comments_len);
                free(comments);
            }
        } else if (pos + 8 <= size && !memcmp(b + pos, "fLaC", 4)) {
            pos += 4;
            for (int last = 0; !last && pos + 4 <= size; ) {
                const uint8_t *m = b + pos;
                size_t len = be24(m + 1);
                last = m[0] >> 7;
                if (len > size - pos - 4) break;
                if ((m[0] & 0x7F) == 0 && len >= 34) {
                    const uint8_t *d = m + 4;
                    long rate = (long)(be24(d + 10) >> 4);
                    double samples = (double)(d[13] & 15) * 4294967296.0 + (double)be32(d + 14);
                    if (rate > 0 && samples > 0) seconds = (long)(samples / (double)rate);
                } else if ((m[0] & 0x7F) == 4) {
                    flac_comments(&t, m + 4, len);
                }
                pos += 4 + len;
            }
        } else if (format_from_path(it->path) == FMT_MP3) {
            parse_id3v1(b, size, t.artist, sizeof(t.artist), t.song, sizeof(t.song), &t.tags);
            /* The first frame: a Xing tag gives the exact length, its bitrate a good guess */
            size_t lim = (size - pos > 262144) ? pos + 262144 : size;
            Mp3FrameHeader h;
            for (; pos + 4 <= lim; pos++) {
                if (!parse_frame_header(b + pos, &h)) continue;
                size_t off = pos + 4 + (h.crc_protected ? 2 : 0) + (size_t)h.side_info_size;
                if (off + 12 <= size && (!memcmp(b + off, "Xing", 4) || !memcmp(b + off, "Info", 4)) && (be32(b + off + 4) & 1))
                    seconds = (long)((double)be32(b + off + 8) * (h.lsf ? 576.0 : 1152.0) / h.sample_rate);
                else
                    seconds = (long)((double)(size - pos) * 8.0 / h.bitrate);
                break;
            }
        }
    }
    if (it->cue) {
        /* the sheet names the track; the file gives only where the last one ends */
        if (seconds >= 0 && it->cue->end < 0) it->secs = (int)(seconds - it->cue->start / 75);
    } else {
        if (seconds >= 0) it->secs = (int)seconds;
        const char *title_u = t.tags.title[0] ? t.tags.title : t.song;
        const char *artist_u = t.tags.artist[0] ? t.tags.artist : t.artist;
        if (title_u[0] && artist_u[0]) {
            char combined[520];
            snprintf(combined, sizeof(combined), "%s - %s", artist_u, title_u);
            utf8_copy((const uint8_t *)combined, strlen(combined), it->label, sizeof(it->label));
            g_pl.rev++;
        } else if (title_u[0]) {
            utf8_copy((const uint8_t *)title_u, strlen(title_u), it->label, sizeof(it->label));
            g_pl.rev++;
        }
    }
    tags_free(&t.tags);
    free(t.art_buf);   /* a cover or lyrics out of a comment: not wanted here */
    free(t.lyrics);
    filemap_close(map);
}
/* Replace the playing track with list item idx. The file is read with the lock
 * let go, so the music plays on meanwhile. An unreadable file is marked; with dir set
 * the walk goes on past it in that direction, otherwise this gives up. The lock is
 * held on entry and on return. */
int engine_jump(int idx, int dir) {
    while (idx >= 0) {
        static Track tmp;
        memset(&tmp, 0, sizeof(tmp));
        int shared = pl_shares(idx, &g_eng.trk);   /* another of a sheet's tracks: quick, so under the lock */
        if (!shared) pthread_mutex_unlock(&g_lock);
        int ok = pl_load(idx, &tmp, shared ? &g_eng.trk : NULL);
        if (!shared) pthread_mutex_lock(&g_lock);
        if (ok) {
            track_free(&g_eng.trk);
            g_eng.trk = tmp;
            g_eng.cur_frame = 0;
            g_eng.ended = 0;
            g_eng.loop_state = 0;
            g_eng.fading = 0;   /* a crossfade under way ends here */
            g_eng.xlen = 0;
            g_eng.hdr = tmp.first_hdr;
            track_start(&g_eng.dec, &g_eng.trk);
            g_eng.seek_fade = 256;
            eq_reset();
            g_eng.serial++;
            return 1;
        }
        g_pl.it[idx].bad = 1;
        if (!dir) return 0;
        idx = pl_walk(dir, 0, 1);
    }
    return 0;
}
