/* The playlist: its items, shuffle and repeat walks, adding files and folders, and jumping the engine to an item */
#include "playlist.h"
#include "convert.h"
#include "engine.h"
#include "mp3dec.h"
#include "sound.h"
#include "tags.h"
#include "track.h"
#include "vorbis.h"

Playlist g_pl = { .cur = -1 };

int g_pl_open;  /* the panel is showing */
static uint32_t g_rng;

static uint32_t pl_random(void) {
    if (!g_rng) g_rng = (uint32_t)time(NULL) * 2654435761u | 1u;
    g_rng ^= g_rng << 13; /* xorshift */
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

void pl_clear(void) {
    for (int i = 0; i < g_pl.n; i++) free(g_pl.it[i].path);
    g_pl.n = 0;
    g_pl.cur = -1;
    g_pl.gap = 0;
    g_pl.order_n = 0;
    g_pl.scroll = 0;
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
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    const char *dot = strrchr(base, '.');
    size_t len = strlen(base);
    if (dot && dot != base && strlen(dot) <= 5) len = (size_t)(dot - base);
    text_utf8((const uint8_t *)base, len, it->label, sizeof(it->label));
    g_pl.n++;
    g_pl.order_n = 0;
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

/* A file:// URL back to a path; 0 for anything else */
int url_to_path(const char *url, size_t url_len, char *out, size_t max) {
    if (url_len < 8 || strncmp(url, "file://", 7)) return 0;
    const char *p = url + 7, *end = url + url_len;
    while (p < end && *p != '/') p++; /* the host part, normally empty */
    size_t n = 0;
    for (; p < end && n + 1 < max; p++) {
        if (*p == '%' && end - p >= 3) {
            char hex[3] = { p[1], p[2], 0 }, *stop;
            long v = strtol(hex, &stop, 16);
            if (*stop == '\0' && v > 0) { out[n++] = (char)v; p += 2; continue; }
        }
        out[n++] = *p;
    }
    out[n] = '\0';
    return n > 0;
}

/* Relative paths become absolute, so the list still means the same files later */
void pl_absolute(const char *path, char *out, size_t out_max) {
    char cwd[PATH_MAX];
    int n = (path[0] != '/' && getcwd(cwd, sizeof(cwd))) ? snprintf(out, out_max, "%s/%s", cwd, path)
                                                         : snprintf(out, out_max, "%s", path);
    if (n < 0 || (size_t)n >= out_max) out[0] = '\0'; /* too long to be any use cut short */
}

/* ============================================================================
 * PLAYLIST FILES: M3U (M3U8 is the same in UTF-8) and PLS
 * ============================================================================ */

static int list_kind(const char *path) {
    const char *slash = strrchr(path, '/'), *dot = strrchr(path, '.');
    if (!dot || (slash && dot < slash)) return 0;
    if (!strcasecmp(dot, ".m3u") || !strcasecmp(dot, ".m3u8")) return 1;
    if (!strcasecmp(dot, ".pls")) return 2;
    return 0;
}

int pl_is_list(const char *path) { return list_kind(path) != 0; }

/* Latin-1 into UTF-8, for lists written by older Windows players */
static int latin1_utf8(const char *in, char *out, size_t max) {
    size_t n = 0;
    for (const uint8_t *p = (const uint8_t *)in; *p; p++) {
        if (n + 3 > max) return 0;
        if (*p < 0x80) out[n++] = (char)*p;
        else { out[n++] = (char)(0xC0 | *p >> 6); out[n++] = (char)(0x80 | (*p & 0x3F)); }
    }
    out[n] = '\0';
    return 1;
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

/* One entry of a list: a path, absolute or from the list's folder, or a file URL.
 * Other URLs (streams) are passed over. A label and length the list gives go to the
 * item, until its tags are read. Returns the tracks added. */
static int list_entry(const char *dir, char *entry, const char *label, int secs, int count_only, int level) {
    while (*entry == ' ' || *entry == '\t') entry++;
    size_t len = strlen(entry);
    while (len && (entry[len - 1] == ' ' || entry[len - 1] == '\t')) entry[--len] = '\0';
    if (!len) return 0;
    char path[1024], alt[1024];
    if (!strncasecmp(entry, "file:", 5)) {
        if (!url_to_path(entry, len, path, sizeof(path))) return 0;
    } else if (strstr(entry, "://")) {
        return 0;
    } else {
        int n = (entry[0] == '/') ? snprintf(path, sizeof(path), "%s", entry) : snprintf(path, sizeof(path), "%s/%s", dir, entry);
        if (n < 0 || (size_t)n >= sizeof(path)) return 0;
        path_tidy(path);
        struct stat st;
        if (stat(path, &st) != 0) {
            /* Written on Windows: backslashes for slashes, and names in Latin-1 */
            for (char *p = path + strlen(dir); *p; p++) if (*p == '\\') *p = '/';
            if (stat(path, &st) != 0 && latin1_utf8(path, alt, sizeof(alt)) && stat(alt, &st) == 0) memcpy(path, alt, strlen(alt) + 1);
        }
    }
    int before = g_pl.n, added = pl_add_path(path, 1, count_only, level + 1);
    if (!count_only && added == 1 && g_pl.n == before + 1) {
        PlItem *it = &g_pl.it[before];
        if (label[0]) text_utf8((const uint8_t *)label, strlen(label), it->label, sizeof(it->label));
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

static int add_list(const char *path, int count_only, int level) {
    if (level > 4) return 0;   /* lists inside lists, but not without end */
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t cap = 1 << 16, len = 0;
    char *text = (char *)malloc(cap + 1);
    for (size_t got; text && (got = fread(text + len, 1, cap - len, f)) > 0; ) {
        len += got;
        if (len == cap) {
            char *grown = (cap < (16u << 20)) ? (char *)realloc(text, cap * 2 + 1) : NULL;
            if (!grown) break;
            text = grown;
            cap *= 2;
        }
    }
    fclose(f);
    if (!text) return 0;
    text[len] = '\0';

    char dir[1024];
    const char *slash = strrchr(path, '/');
    snprintf(dir, sizeof(dir), "%.*s", slash ? (int)(slash - path) : 1, slash ? path : ".");
    char *at = text + (!strncmp(text, "\xEF\xBB\xBF", 3) ? 3 : 0), *line, label[256] = "", pending[1024] = "";
    int added = 0, secs = -1, entry_no = -1;
    if (list_kind(path) == 1) {
        while ((line = next_line(&at))) {
            if (!strncmp(line, "#EXTINF:", 8)) {
                /* #EXTINF:seconds [attributes],label; quoted attributes may hold commas */
                secs = atoi(line + 8);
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
        /* [playlist] with FileN=, TitleN= and LengthN= */
        while ((line = next_line(&at))) {
            while (*line == ' ' || *line == '\t') line++;
            char *eq = strchr(line, '=');
            if (!eq) continue;
            int n = atoi(line + strcspn(line, "0123456789"));
            if (!strncasecmp(line, "File", 4) && line[4] >= '0' && line[4] <= '9') {
                if (pending[0]) added += list_entry(dir, pending, label, secs, count_only, level);
                snprintf(pending, sizeof(pending), "%s", eq + 1);
                label[0] = '\0';
                secs = -1;
                entry_no = n;
            } else if (!strncasecmp(line, "Title", 5) && n == entry_no) {
                snprintf(label, sizeof(label), "%s", eq + 1);
            } else if (!strncasecmp(line, "Length", 6) && n == entry_no) {
                secs = atoi(eq + 1);
            }
        }
        if (pending[0]) added += list_entry(dir, pending, label, secs, count_only, level);
    }
    free(text);
    return added;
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
    char tmp[1100];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    const char *slash = strrchr(path, '/');
    size_t dlen = slash ? (size_t)(slash - path) : 0;
    int n = 0;
    fprintf(f, "#EXTM3U\n");
    for (int i = 0; i < g_pl.n; i++) {
        const PlItem *it = &g_pl.it[i];
        const char *p = it->path, *dot = "";
        if (strchr(p, '\n') || strchr(p, '\r')) continue;
        if (slash && !strncmp(p, path, dlen) && p[dlen] == '/') {
            p += dlen + 1;
            /* a name a reader would take for a comment, a URL or padding keeps a ./ */
            if (p[0] == '#' || p[0] == ' ' || p[0] == '\t' || strstr(p, "://") || !strncasecmp(p, "file:", 5)) dot = "./";
        }
        fprintf(f, "#EXTINF:%d,%.*s\n%s%s\n", it->secs, (int)strcspn(it->label, "\r\n"), it->label, dot, p);
        n++;
    }
    if (fclose(f) != 0 || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return n;
}

/* Add a file, or the audio files of a folder and (when deep) its subfolders in
 * name order; or what a playlist file lists. Lists inside folders are left out,
 * as they name tracks the folder already gives. With count_only nothing changes.
 * Returns the tracks found. */
int pl_add_path(const char *path, int deep, int count_only, int level) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    if (S_ISREG(st.st_mode)) {
        if (pl_is_list(path)) return add_list(path, count_only, level);
        if (format_from_path(path) < 0) return 0;
        if (count_only) return 1;
        return pl_append(path);
    }
    if (!S_ISDIR(st.st_mode) || level > 16) return 0;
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
    for (int i = 0; i < n; i++) {
        char child[1024];
        int len = snprintf(child, sizeof(child), "%s/%s", path, names[i]);
        if (len > 0 && len < (int)sizeof(child)) {
            struct stat cs;
            if (stat(child, &cs) == 0 && ((S_ISREG(cs.st_mode) && !pl_is_list(child)) || (deep && S_ISDIR(cs.st_mode))))
                added += pl_add_path(child, deep, count_only, level + 1);
        }
        free(names[i]);
    }
    free(names);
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
            if (stop) return -1;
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
    free(g_pl.it[i].path);
    memmove(&g_pl.it[i], &g_pl.it[i + 1], sizeof(PlItem) * (size_t)(g_pl.n - i - 1));
    g_pl.n--;
    g_pl.order_n = 0;
    if (g_pl.cur == i) { g_pl.cur = -1; g_pl.gap = i; }
    else if (g_pl.cur > i) g_pl.cur--;
    else if (g_pl.cur < 0 && g_pl.gap > i) g_pl.gap--;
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
    if (g_pl.cur >= 0 && (g_pl.cur < g_pl.scroll || g_pl.cur >= g_pl.scroll + 10)) g_pl.scroll = g_pl.cur - 4;
}

/* Fill in an item's tags and length without reading the whole file: mapping it
 * brings in only the pages that are touched */
void pl_probe(PlItem *it) {
    it->probed = 1;
    int fd = open(it->path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    struct stat st;
    void *map = (fstat(fd, &st) == 0 && st.st_size >= 16)
        ? mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    close(fd);
    if (map == MAP_FAILED) return;
    static Track t;
    memset(&t, 0, sizeof(t));
    t.buf = (uint8_t *)map;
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
            int rate, channels;
            long total;
            const uint8_t *comments;
            size_t comments_len;
            VorbisDec *v = vorbis_open(b, size, &rate, &channels, &total, &comments, &comments_len);
            if (v) {
                seconds = total / rate;
                if (comments) flac_comments(&t, comments, comments_len);
                vorbis_close(v);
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
    if (seconds >= 0) it->secs = (int)seconds;
    if (t.song[0] && t.artist[0]) snprintf(it->label, sizeof(it->label), "%.45s - %.50s", t.artist, t.song);
    else if (t.song[0])           snprintf(it->label, sizeof(it->label), "%s", t.song);
    free(t.art_buf);   /* a cover out of a comment: not wanted here */
    munmap(map, size);
}
/* Replace the playing track with list item idx. The file is read with the lock
 * let go, so the music plays on meanwhile. An unreadable file is marked; with dir set
 * the walk goes on past it in that direction, otherwise this gives up. The lock is
 * held on entry and on return. */
int engine_jump(int idx, int dir) {
    while (idx >= 0) {
        char path[1024];
        snprintf(path, sizeof(path), "%s", g_pl.it[idx].path);
        static Track tmp;
        memset(&tmp, 0, sizeof(tmp));
        pthread_mutex_unlock(&g_lock);
        int ok = load_track(path, &tmp);
        pthread_mutex_lock(&g_lock);
        if (ok) {
            track_free(&g_eng.trk);
            g_eng.trk = tmp;
            g_eng.cur_frame = 0;
            g_eng.ended = 0;
            g_eng.hdr = tmp.first_hdr;
            memset(&g_eng.dec, 0, sizeof(g_eng.dec));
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
