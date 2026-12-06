/* Lyrics: LRC files and tags, synced to the second or plain text, and the line being sung */
#include "lyrics.h"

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
                if ((size_t)(line_end - p) > 8 && !strncasecmp(p, "[offset:", 8))
                    offset = strtod(p + 8, NULL) / 1000.0;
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
