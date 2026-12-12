/* Lyrics: LRC files and tags, synced to the second or plain text, and the line being sung */
#include "lyrics.h"
#include "tags.h"

#define LYRICS_MAX_LINES 20000

static int lrc_digit(char c) { return c >= '0' && c <= '9'; }
static int lrc_blank(char c) { return c == ' ' || c == '\t'; }

/* A time tag at s, before e: open, minutes, ':', seconds, then '.' or ':' and a
 * fraction, then close ("[01:02.50]", or "<01:02.50>" for one word). Its time in
 * seconds and where it ends; -1 when s does not start with one. */
static double lrc_time(const char *s, const char *e, char open, char close, const char **end) {
    const char *p = s;
    if (p >= e || *p++ != open) return -1;
    long min = 0;
    int digits = 0;
    for (; p < e && lrc_digit(*p); p++)
        if (++digits <= 5) min = min * 10 + (*p - '0');
    if (!digits || digits > 5 || p >= e || *p++ != ':') return -1;
    int sec = 0;
    digits = 0;
    for (; p < e && lrc_digit(*p); p++)
        if (++digits <= 2) sec = sec * 10 + (*p - '0');
    if (!digits || digits > 2 || sec >= 60) return -1;
    double frac = 0.0, unit = 0.1;
    if (p < e && (*p == '.' || *p == ':')) {
        p++;
        digits = 0;
        for (; p < e && lrc_digit(*p); p++, unit /= 10.0)
            if (++digits <= 6) frac += (*p - '0') * unit;
        if (!digits) return -1;
    }
    if (p >= e || *p != close) return -1;
    *end = p + 1;
    return (double)min * 60.0 + sec + frac;
}

/* The next line of s (before e): its start and end, without the line break; returns
 * where the line after it starts. Lines end in \n, \r\n or \r. */
static const char *lrc_next_line(const char *s, const char *e, const char **line_end) {
    const char *p = s;
    while (p < e && *p != '\n' && *p != '\r') p++;
    *line_end = p;
    if (p < e && *p == '\r') {
        p++;
        if (p < e && *p == '\n') p++;
    } else if (p < e) {
        p++;
    }
    return p;
}

int lyrics_looks_synced(const char *text, size_t len) {
    const char *e = text + strnlen(text, len), *line_end, *end;
    for (const char *p = text; p < e; ) {
        const char *next = lrc_next_line(p, e, &line_end);
        while (p < line_end && lrc_blank(*p)) p++;
        if (lrc_time(p, line_end, '[', ']', &end) >= 0) return 1;
        p = next;
    }
    return 0;
}

void lyrics_free(Lyrics *l) {
    free(l->line);
    free(l->store);
    memset(l, 0, sizeof(*l));
}

static int lrc_push(Lyrics *l, int *cap, double t, const char *text) {
    if (l->n >= LYRICS_MAX_LINES) return 0;
    if (l->n == *cap) {
        int grown = *cap ? *cap * 2 : 64;
        LyricLine *more = (LyricLine *)realloc(l->line, sizeof(LyricLine) * (size_t)grown);
        if (!more) return 0;
        l->line = more;
        *cap = grown;
    }
    l->line[l->n].t = t;
    l->line[l->n].text = text;
    l->n++;
    return 1;
}

/* In time order; lines at the same time keep the order of the file (their text is
 * stored in that order) */
static int lrc_by_time(const void *a, const void *b) {
    const LyricLine *x = (const LyricLine *)a, *y = (const LyricLine *)b;
    if (x->t != y->t) return x->t < y->t ? -1 : 1;
    return (x->text > y->text) - (x->text < y->text);
}

/* Copy the text of one line to out, without word time tags ("<00:12.34>") or
 * the blanks around it; returns the end of what was written */
static char *lrc_line_text(const char *p, const char *e, char *out) {
    char *o = out, *last = out;
    const char *end;
    while (p < e && lrc_blank(*p)) p++;
    while (p < e) {
        if (*p == '<' && lrc_time(p, e, '<', '>', &end) >= 0) { p = end; continue; }
        *o++ = *p;
        if (!lrc_blank(*p)) last = o;
        p++;
    }
    *last = '\0';
    return last;
}

int lyrics_parse(Lyrics *out, const char *text, size_t len) {
    lyrics_free(out);
    len = strnlen(text, len);
    if (len >= 3 && !memcmp(text, "\xEF\xBB\xBF", 3)) { text += 3; len -= 3; } /* UTF-8 byte order mark */
    out->store = (char *)malloc(len + 1);
    if (!out->store) return 0;
    out->synced = lyrics_looks_synced(text, len);
    const char *e = text + len, *line_end, *end;
    char *w = out->store;
    int cap = 0;
    double offset = 0.0;
    for (const char *p = text; p < e; ) {
        const char *next = lrc_next_line(p, e, &line_end);
        while (p < line_end && lrc_blank(*p)) p++;
        if (out->synced) {
            /* "[00:12.00][01:30.50]Text" is one line sung twice; "[offset:+500]" makes
             * every line come half a second sooner; other tags ("[ar:...]") are skipped */
            double times[32];
            int nt = 0;
            double t;
            while ((t = lrc_time(p, line_end, '[', ']', &end)) >= 0) {
                if (nt < 32) times[nt++] = t;
                p = end;
            }
            if (nt == 0) {
                if ((size_t)(line_end - p) > 8 && !strncasecmp(p, "[offset:", 8)) {
                    size_t olen = (size_t)(line_end - (p + 8));
                    if (olen >= 64) olen = 63;
                    char obuf[64], *endp = NULL;
                    memcpy(obuf, p + 8, olen);
                    obuf[olen] = '\0';
                    double v = strtod(obuf, &endp);
                    if (endp != obuf && isfinite(v) && fabs(v) < 1e9) offset = v / 1000.0;
                }
                p = next;
                continue;
            }
            const char *start = w;
            w = lrc_line_text(p, line_end, w) + 1;
            for (int i = 0; i < nt; i++)
                if (!lrc_push(out, &cap, times[i], start)) break;
        } else {
            /* Plain text: no blank lines at the start, and one at most between verses */
            const char *start = w;
            char *stop = lrc_line_text(p, line_end, w);
            int blank = (stop == start);
            if (!blank || (out->n > 0 && out->line[out->n - 1].text[0])) {
                w = stop + 1;
                if (!lrc_push(out, &cap, 0.0, start)) break;
            }
        }
        p = next;
    }
    if (out->synced) {
        for (int i = 0; i < out->n; i++) out->line[i].t -= offset;
        qsort(out->line, (size_t)out->n, sizeof(LyricLine), lrc_by_time);
    } else {
        while (out->n > 0 && !out->line[out->n - 1].text[0]) out->n--;
    }
    int words = 0;
    for (int i = 0; i < out->n && !words; i++) words = out->line[i].text[0] != '\0';
    if (!words) {
        lyrics_free(out);
        return 0;
    }
    return 1;
}

int lyrics_at(const Lyrics *l, double sec) {
    if (!l->synced || l->n == 0 || sec < l->line[0].t) return -1;
    int lo = 0, hi = l->n - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (l->line[mid].t <= sec) lo = mid;
        else hi = mid - 1;
    }
    return lo;
}

Lyrics g_lyrics;
int g_lyrics_open;

/* A text file of at most 1 MB, NUL-terminated; NULL when there is none */
static char *lrc_read_file(const char *path, size_t *len) {
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    char *text = NULL;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= (1 << 20) &&
        (text = (char *)malloc((size_t)st.st_size + 1))) {
        size_t total = 0, want = (size_t)st.st_size;
        while (total < want) {
            ssize_t got = read(fd, text + total, want - total);
            if (got < 0) {
                if (errno == EINTR) continue;
                total = 0;
                break;
            }
            if (got == 0) break;
            total += (size_t)got;
        }
        if (total == 0) { free(text); text = NULL; }
        else { text[total] = '\0'; *len = total; }
    }
    close(fd);
    return text;
}

int lyrics_load(Lyrics *out, const char *track_path, const char *embedded) {
    lyrics_free(out);
    Lyrics file = { 0 }, tags = { 0 };
    /* song.mp3 -> song.lrc (or .LRC) */
    const char *slash = strrchr(track_path, '/'), *dot = strrchr(track_path, '.');
    int stem = (int)((dot && (!slash || dot > slash)) ? (size_t)(dot - track_path) : strlen(track_path));
    static const char *const EXT[] = { ".lrc", ".LRC" };
    for (int i = 0; i < 2 && !file.n && track_path[0]; i++) {
        char path[1100];
        size_t len = 0;
        if (snprintf(path, sizeof(path), "%.*s%s", stem, track_path, EXT[i]) >= (int)sizeof(path)) break;
        char *text = lrc_read_file(path, &len);
        if (text && !utf8_ok(text)) {   /* not UTF-8: then Latin-1, as older programs wrote */
            char *conv = (char *)malloc(len * 2 + 1);
            if (conv && latin1_utf8(text, conv, len * 2 + 1)) {
                free(text);
                text = conv;
                len = strlen(text);
            } else {
                free(conv);
            }
        }
        if (text && lyrics_parse(&file, text, len)) {
            const char *name = strrchr(path, '/');
            snprintf(file.source, sizeof(file.source), "%.47s", name ? name + 1 : path);
        }
        free(text);
    }
    if (embedded && lyrics_parse(&tags, embedded, strlen(embedded))) snprintf(tags.source, sizeof(tags.source), "TAGS");
    /* the file, unless only the tags are synced */
    Lyrics *pick = (file.n && (file.synced || !tags.synced)) ? &file : tags.n ? &tags : NULL;
    if (pick) {
        *out = *pick;
        memset(pick, 0, sizeof(*pick));
    }
    lyrics_free(&file);
    lyrics_free(&tags);
    return out->n > 0;
}
