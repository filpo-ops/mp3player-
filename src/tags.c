/* Tags: ID3v2 frames, and the text helpers that turn tag bytes into ASCII and UTF-8 */
#include "tags.h"

uint32_t id3_size(const uint8_t *p, int syncsafe) {
    if (syncsafe)
        return ((uint32_t)(p[0] & 0x7F) << 21) | ((uint32_t)(p[1] & 0x7F) << 14) |
               ((uint32_t)(p[2] & 0x7F) << 7)  |  (uint32_t)(p[3] & 0x7F);
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* For where only ASCII will do: append code point cp with accented Latin letters
 * reduced to their base letter, typographic dashes, quotes, spaces and the
 * ellipsis as their plain look-alikes, and anything else outside ASCII as '?' */
static void ascii_put(char *out, size_t *n, size_t out_max, uint32_t cp) {
    static const char LATIN1[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPsaaaaaaaceeeeiiiidnooooo/ouuuuypy";
    if (cp == 0x2026) {   /* ... */
        for (int i = 0; i < 3 && *n + 1 < out_max; i++) out[(*n)++] = '.';
        return;
    }
    char c = (cp >= 32 && cp < 127) ? (char)cp : (cp >= 0xC0 && cp <= 0xFF) ? LATIN1[cp - 0xC0] :
             (cp >= 0x2018 && cp <= 0x201B) || cp == 0xB4 || cp == 0x2032 ? '\'' :
             (cp >= 0x201C && cp <= 0x201F) || cp == 0xAB || cp == 0xBB || cp == 0x2033 ? '"' :
             (cp >= 0x2010 && cp <= 0x2015) || cp == 0x2212 ? '-' :
             cp == 0xA0 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x202F || cp == 0x3000 ? ' ' :
             cp == 0x2022 || cp == 0xB7 ? '*' : (cp >= 0xA0) ? '?' : 0;
    if (c && *n + 1 < out_max) out[(*n)++] = c;
}

static void ascii_end(char *out, size_t n) {
    while (n > 0 && out[n - 1] == ' ') n--;
    out[n] = '\0';
}

void tags_free(ExtraTags *x) {
    if (!x) return;
    free(x->owned_art);
    free(x->owned_uslt);
    free(x->owned_sylt);
    x->owned_art = x->owned_uslt = x->owned_sylt = NULL;
    x->art = x->uslt = x->sylt = NULL;
    x->art_len = x->uslt_len = x->sylt_len = 0;
}

/* UTF-8 text (tags, file names) to ASCII, stopping at a NUL */
void text_utf8(const uint8_t *p, size_t len, char *out, size_t out_max) {
    size_t n = 0;
    for (size_t i = 0; i < len && p[i]; ) {
        uint8_t c = p[i];
        int extra = (c < 0x80) ? 0 : (c >= 0xC2 && c < 0xE0) ? 1 : (c >= 0xE0 && c < 0xF0) ? 2 : (c >= 0xF0 && c < 0xF5) ? 3 : -1;
        int ok = extra >= 0 && i + (size_t)extra < len;
        for (int k = 1; ok && k <= extra; k++) ok = (p[i + k] & 0xC0) == 0x80;
        if (ok && extra >= 2) {
            uint8_t d = p[i + 1];
            ok = !((c == 0xE0 && d < 0xA0) || (c == 0xED && d >= 0xA0) || (c == 0xF0 && d < 0x90) || (c == 0xF4 && d >= 0x90));
        }
        if (!ok) { ascii_put(out, &n, out_max, '?'); i++; continue; }
        uint32_t cp = extra ? (uint32_t)(c & (0x3Fu >> extra)) : (uint32_t)c;
        for (int k = 1; k <= extra; k++) cp = (cp << 6) | (p[i + k] & 0x3F);
        i += (size_t)extra + 1;
        ascii_put(out, &n, out_max, cp);
    }
    ascii_end(out, n);
}

/* An ID3 text frame: encoding byte (Latin-1, UTF-16 with BOM, UTF-16BE, UTF-8), then text */
static void id3_text(const uint8_t *p, size_t len, char *out, size_t out_max) {
    size_t n = 0, i = 1;
    if (len == 0) { out[0] = '\0'; return; }
    if (p[0] == 3) { text_utf8(p + 1, len - 1, out, out_max); return; }
    if (p[0] == 1 || p[0] == 2) {
        int be = (p[0] == 2);
        if (p[0] == 1 && len >= 3 && ((p[1] == 0xFE && p[2] == 0xFF) || (p[1] == 0xFF && p[2] == 0xFE))) {
            be = (p[1] == 0xFE);
            i = 3;
        }
        for (; i + 1 < len; i += 2) {
            uint32_t cp = be ? ((uint32_t)p[i] << 8 | p[i + 1]) : ((uint32_t)p[i + 1] << 8 | p[i]);
            if (!cp) break;
            ascii_put(out, &n, out_max, cp);
        }
    } else {
        for (; i < len && p[i]; i++) ascii_put(out, &n, out_max, p[i]);
    }
    ascii_end(out, n);
}

/* Copy text as valid UTF-8, up to a NUL: stray bytes become '?' */
void utf8_copy(const uint8_t *p, size_t len, char *out, size_t out_max) {
    size_t n = 0;
    for (size_t i = 0; i < len && p[i] && n + 1 < out_max; ) {
        uint8_t c = p[i];
        int extra = (c < 0x80) ? 0 : (c >= 0xC2 && c < 0xE0) ? 1 : (c >= 0xE0 && c < 0xF0) ? 2 : (c >= 0xF0 && c < 0xF5) ? 3 : -1;
        int ok = extra >= 0 && i + (size_t)extra < len;
        for (int k = 1; ok && k <= extra; k++) ok = (p[i + k] & 0xC0) == 0x80;
        /* no overlong forms, UTF-16 surrogates or code points past U+10FFFF */
        if (ok && extra >= 2) {
            uint8_t d = p[i + 1];
            ok = !((c == 0xE0 && d < 0xA0) || (c == 0xED && d >= 0xA0) || (c == 0xF0 && d < 0x90) || (c == 0xF4 && d >= 0x90));
        }
        if (!ok) { out[n++] = '?'; i++; continue; }
        if (n + (size_t)extra + 1 >= out_max) break;   /* never half a character */
        for (int k = 0; k <= extra; k++) out[n++] = (char)p[i++];
    }
    out[n] = '\0';
}

void utf8_line(const uint8_t *p, size_t len, char *out, size_t out_max) {
    utf8_copy(p, len, out, out_max);
    for (uint8_t *c = (uint8_t *)out; *c; c++) {
        if (*c < 32 || *c == 127) *c = ' ';
        else if (*c == 0xC2 && c[1] < 0xA0) { c[0] = c[1] = ' '; c++; }   /* U+0080 to U+009F */
    }
}

/* The number s starts with, if it can be a track's or disc's; else 0 */
static int count_from(const char *s) {
    long v = strtol(s, NULL, 10);
    return (v > 0 && v <= 99999) ? (int)v : 0;
}

void tag_number(const char *s, int *no, int *total) {
    int n = count_from(s);
    const char *slash = strchr(s, '/');
    int of = slash ? count_from(slash + 1) : 0;
    if (n) *no = n;
    if (of) *total = of;
}

/* Which of the four ReplayGain fields the len bytes at name are, from 1; 0: none of them */
static int is_replay_gain(const char *name, size_t len) {
    static const char *const NAMES[4] = { "REPLAYGAIN_TRACK_GAIN", "REPLAYGAIN_TRACK_PEAK",
                                          "REPLAYGAIN_ALBUM_GAIN", "REPLAYGAIN_ALBUM_PEAK" };
    for (int i = 0; i < 4; i++) if (len == 21 && !strncasecmp(name, NAMES[i], 21)) return i + 1;
    return 0;
}

int tag_replay_gain(ExtraTags *x, const char *name, size_t len, const char *value) {
    int which = is_replay_gain(name, len);
    char *end = NULL;
    float v = which ? strtof(value, &end) : 0.0f;
    if (!which || end == value || !isfinite(v)) return which != 0;
    if (which == 1)               { x->replay_gain = v; x->has_replay_gain = 1; }
    else if (which == 2 && v > 0) { x->replay_peak = v; x->has_replay_peak = 1; }
    else if (which == 3)          { x->album_gain = v;  x->has_album_gain = 1; }
    else if (which == 4 && v > 0) { x->album_peak = v;  x->has_album_peak = 1; }
    return 1;
}

void genre_add(char *out, size_t out_max, const char *genre) {
    while (*genre == ' ') genre++;
    size_t len = strlen(genre), n = strlen(out);
    while (len > 0 && genre[len - 1] == ' ') len--;
    if (len == 0) return;
    for (const char *p = out; *p; ) {
        const char *end = strstr(p, "; ");
        size_t have = end ? (size_t)(end - p) : strlen(p);
        if (have == len && !strncasecmp(p, genre, len)) return;
        p += have + (end ? 2 : 0);
    }
    if (n + (n ? 2 : 0) + len >= out_max) return;
    snprintf(out + n, out_max - n, "%s%.*s", n ? "; " : "", (int)len, genre);
}

/* The genres ID3 has numbers for: ID3v1's 80, and those Winamp added */
static const char *const GENRES[192] = {
    "Blues", "Classic Rock", "Country", "Dance", "Disco", "Funk", "Grunge", "Hip-Hop", "Jazz", "Metal", "New Age",
    "Oldies", "Other", "Pop", "R&B", "Rap", "Reggae", "Rock", "Techno", "Industrial", "Alternative", "Ska",
    "Death Metal", "Pranks", "Soundtrack", "Euro-Techno", "Ambient", "Trip-Hop", "Vocal", "Jazz+Funk", "Fusion",
    "Trance", "Classical", "Instrumental", "Acid", "House", "Game", "Sound Clip", "Gospel", "Noise",
    "Alternative Rock", "Bass", "Soul", "Punk", "Space", "Meditative", "Instrumental Pop", "Instrumental Rock",
    "Ethnic", "Gothic", "Darkwave", "Techno-Industrial", "Electronic", "Pop-Folk", "Eurodance", "Dream",
    "Southern Rock", "Comedy", "Cult", "Gangsta", "Top 40", "Christian Rap", "Pop/Funk", "Jungle", "Native American",
    "Cabaret", "New Wave", "Psychedelic", "Rave", "Showtunes", "Trailer", "Lo-Fi", "Tribal", "Acid Punk", "Acid Jazz",
    "Polka", "Retro", "Musical", "Rock & Roll", "Hard Rock", "Folk", "Folk-Rock", "National Folk", "Swing",
    "Fast Fusion", "Bebop", "Latin", "Revival", "Celtic", "Bluegrass", "Avantgarde", "Gothic Rock",
    "Progressive Rock", "Psychedelic Rock", "Symphonic Rock", "Slow Rock", "Big Band", "Chorus", "Easy Listening",
    "Acoustic", "Humour", "Speech", "Chanson", "Opera", "Chamber Music", "Sonata", "Symphony", "Booty Bass", "Primus",
    "Porn Groove", "Satire", "Slow Jam", "Club", "Tango", "Samba", "Folklore", "Ballad", "Power Ballad",
    "Rhythmic Soul", "Freestyle", "Duet", "Punk Rock", "Drum Solo", "A Cappella", "Euro-House", "Dance Hall", "Goa",
    "Drum & Bass", "Club-House", "Hardcore Techno", "Terror", "Indie", "BritPop", "Afro-Punk", "Polsk Punk", "Beat",
    "Christian Gangsta Rap", "Heavy Metal", "Black Metal", "Crossover", "Contemporary Christian", "Christian Rock",
    "Merengue", "Salsa", "Thrash Metal", "Anime", "JPop", "Synthpop", "Abstract", "Art Rock", "Baroque", "Bhangra",
    "Big Beat", "Breakbeat", "Chillout", "Downtempo", "Dub", "EBM", "Eclectic", "Electro", "Electroclash", "Emo",
    "Experimental", "Garage", "Global", "IDM", "Illbient", "Industro-Goth", "Jam Band", "Krautrock", "Leftfield",
    "Lounge", "Math Rock", "New Romantic", "Nu-Breakz", "Post-Punk", "Post-Rock", "Psytrance", "Shoegaze",
    "Space Rock", "Trop Rock", "World Music", "Neoclassical", "Audiobook", "Audio Theatre", "Neue Deutsche Welle",
    "Podcast", "Indie Rock", "G-Funk", "Dubstep", "Garage Rock", "Psybient"
};

const char *genre_number(int v) {
    return (v >= 0 && v < (int)(sizeof(GENRES) / sizeof(GENRES[0]))) ? GENRES[v] : "";
}

/* What the len bytes at s stand for in an ID3 genre: a number, RX or CR; NULL when
 * they are no code, "" for a number without a name */
static const char *genre_code(const char *s, size_t len) {
    if (len == 2 && !memcmp(s, "RX", 2)) return "Remix";
    if (len == 2 && !memcmp(s, "CR", 2)) return "Cover";
    if (len < 1 || len > 3) return NULL;
    int v = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') return NULL;
        v = v * 10 + (s[i] - '0');
    }
    return genre_number(v);
}

/* Whether the NUL-terminated text s is UTF-8 */
int utf8_ok(const char *s) {
    for (const uint8_t *p = (const uint8_t *)s; *p; ) {
        uint8_t c = *p;
        int extra = (c < 0x80) ? 0 : (c >= 0xC2 && c < 0xE0) ? 1 : (c >= 0xE0 && c < 0xF0) ? 2 : (c >= 0xF0 && c < 0xF5) ? 3 : -1;
        if (extra < 0) return 0;
        for (int k = 1; k <= extra; k++) if ((p[k] & 0xC0) != 0x80) return 0;
        if (extra >= 2) {
            uint8_t d = p[1];
            if ((c == 0xE0 && d < 0xA0) || (c == 0xED && d >= 0xA0) || (c == 0xF0 && d < 0x90) || (c == 0xF4 && d >= 0x90))
                return 0;
        }
        p += extra + 1;
    }
    return 1;
}

/* Latin-1 into UTF-8, for text written by older Windows programs; 0 when out
 * (max bytes) is too small, which twice the length plus one never is */
int latin1_utf8(const char *in, char *out, size_t max) {
    size_t n = 0;
    for (const uint8_t *p = (const uint8_t *)in; *p; p++) {
        if (n + 3 > max) return 0;
        if (*p < 0x80) out[n++] = (char)*p;
        else { out[n++] = (char)(0xC0 | *p >> 6); out[n++] = (char)(0x80 | (*p & 0x3F)); }
    }
    out[n] = '\0';
    return 1;
}

/* Append code point cp as UTF-8; 0, with nothing written, when it does not fit */
static int utf8_put(char *out, size_t *n, size_t out_max, uint32_t cp) {
    size_t len = (cp < 0x80) ? 1 : (cp < 0x800) ? 2 : (cp < 0x10000) ? 3 : 4;
    if (*n + len >= out_max) return 0;
    if (cp < 0x80) out[(*n)++] = (char)cp;
    else if (cp < 0x800) { out[(*n)++] = (char)(0xC0 | cp >> 6); out[(*n)++] = (char)(0x80 | (cp & 63)); }
    else if (cp < 0x10000) {
        out[(*n)++] = (char)(0xE0 | cp >> 12); out[(*n)++] = (char)(0x80 | (cp >> 6 & 63)); out[(*n)++] = (char)(0x80 | (cp & 63));
    } else {
        out[(*n)++] = (char)(0xF0 | cp >> 18); out[(*n)++] = (char)(0x80 | (cp >> 12 & 63));
        out[(*n)++] = (char)(0x80 | (cp >> 6 & 63)); out[(*n)++] = (char)(0x80 | (cp & 63));
    }
    return 1;
}

/* An ID3 text frame as UTF-8 */
static void id3_text_utf8(const uint8_t *p, size_t len, char *out, size_t out_max) {
    size_t n = 0, i = 1;
    if (len == 0) { out[0] = '\0'; return; }
    if (p[0] == 3) { utf8_copy(p + 1, len - 1, out, out_max); return; }
    if (p[0] == 1 || p[0] == 2) {
        int be = (p[0] == 2);
        if (p[0] == 1 && len >= 3 && ((p[1] == 0xFE && p[2] == 0xFF) || (p[1] == 0xFF && p[2] == 0xFE))) {
            be = (p[1] == 0xFE);
            i = 3;
        }
        for (; i + 1 < len; i += 2) {
            uint32_t cp = be ? ((uint32_t)p[i] << 8 | p[i + 1]) : ((uint32_t)p[i + 1] << 8 | p[i]);
            if (!cp) break;
            if (cp >= 0xD800 && cp < 0xDC00 && i + 3 < len) { /* surrogate pair */
                uint32_t lo = be ? ((uint32_t)p[i + 2] << 8 | p[i + 3]) : ((uint32_t)p[i + 3] << 8 | p[i + 2]);
                if (lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); i += 2; }
                else cp = '?';
            } else if (cp >= 0xD800 && cp < 0xE000) cp = '?';
            if (!utf8_put(out, &n, out_max, cp)) break;
        }
    } else {
        for (; i < len && p[i]; i++) if (!utf8_put(out, &n, out_max, p[i])) break;
    }
    out[n] = '\0';
}

/* ID3 APIC ("PIC" in v2.2): keep the picture, a front cover over anything else.
 * When !borrows, copies the picture bytes into x->owned_art. */
static void id3_picture(const uint8_t *p, size_t len, int v22, int borrows, ExtraTags *x) {
    if (len < 6) return;
    size_t i = 1;
    int enc = p[0];
    if (v22) i += 3;
    else { while (i < len && p[i]) i++; i++; }
    if (i >= len) return;
    int type = p[i++];
    if (enc == 1 || enc == 2) { /* a UTF-16 description ends in a double NUL */
        while (i + 1 < len && (p[i] || p[i + 1])) i += 2;
        i += 2;
    } else {
        while (i < len && p[i]) i++;
        i++;
    }
    if (i >= len || (x->art && (x->art_front || type != 3))) return;
    size_t plen = len - i;
    if (borrows) {
        free(x->owned_art);
        x->owned_art = NULL;
        x->art = p + i;
    } else {
        uint8_t *copy = (uint8_t *)malloc(plen);
        if (!copy) return;
        memcpy(copy, p + i, plen);
        free(x->owned_art);
        x->owned_art = copy;
        x->art = copy;
    }
    x->art_len = plen;
    x->art_front = (type == 3);
}

/* Where an ID3 string in encoding enc ends, its NUL (two in UTF-16) included */
static size_t id3_string_end(int enc, const uint8_t *p, size_t len) {
    size_t i = 0;
    if (enc == 1 || enc == 2) {
        for (; i + 1 < len; i += 2)
            if (!p[i] && !p[i + 1]) return i + 2;
        return len;
    }
    while (i < len && p[i]) i++;
    return i < len ? i + 1 : len;
}

/* An ID3 string in encoding enc (0 Latin-1, 1 UTF-16 with a byte order mark,
 * 2 UTF-16BE, 3 UTF-8), up to its NUL, appended to out as UTF-8. out has
 * room for out_max bytes: 2 * len + 1 more always fits. */
static void id3_string(int enc, const uint8_t *p, size_t len, char *out, size_t *n, size_t out_max) {
    len = id3_string_end(enc, p, len);
    if (enc == 1 || enc == 2) {
        int be = (enc == 2);
        size_t i = 0;
        if (enc == 1 && len >= 2 && ((p[0] == 0xFE && p[1] == 0xFF) || (p[0] == 0xFF && p[1] == 0xFE))) {
            be = (p[0] == 0xFE);
            i = 2;
        }
        for (; i + 1 < len; i += 2) {
            uint32_t cp = be ? ((uint32_t)p[i] << 8 | p[i + 1]) : ((uint32_t)p[i + 1] << 8 | p[i]);
            if (!cp) break;
            if (cp >= 0xD800 && cp < 0xDC00 && i + 3 < len) { /* surrogate pair */
                uint32_t lo = be ? ((uint32_t)p[i + 2] << 8 | p[i + 3]) : ((uint32_t)p[i + 3] << 8 | p[i + 2]);
                if (lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); i += 2; }
                else cp = '?';
            } else if (cp >= 0xD800 && cp < 0xE000) cp = '?';
            if (!utf8_put(out, n, out_max, cp)) break;
        }
    } else if (enc == 3) {
        utf8_copy(p, len, out + *n, out_max - *n);
        *n += strlen(out + *n);
    } else {
        for (size_t i = 0; i < len && p[i]; i++) if (!utf8_put(out, n, out_max, p[i])) break;
    }
    out[*n] = '\0';
}

/* TCON, into names joined with "; ". Up to v2.3 a genre is "(17)", "(17)Hard Rock",
 * "(4)(17)" or plain text, whose own first bracket is doubled; v2.4 has a list of
 * numbers and names with NULs between them. Files mix the two, so both are always read. */
static void id3_genre(const uint8_t *p, size_t len, char *out, size_t out_max) {
    out[0] = '\0';
    if (len < 2 || p[0] > 3) return;
    int enc = p[0];
    for (size_t i = 1; i < len; ) {
        char value[128];
        size_t n = 0, end = i + id3_string_end(enc, p + i, len - i);
        /* only the first string need have the byte order mark */
        if (enc == 1 && i == 1 && end >= 3 && p[1] == 0xFE && p[2] == 0xFF) { enc = 2; i = 3; }
        id3_string(enc, p + i, end - i, value, &n, sizeof(value));
        i = end;
        const char *s = value, *name = genre_code(value, n);
        if (name && name[0]) { genre_add(out, out_max, name); continue; }
        while (*s == '(') {
            const char *close = strchr(s, ')');
            if (s[1] == '(') { s++; break; }
            if (!close || !(name = genre_code(s + 1, (size_t)(close - s - 1)))) break;
            genre_add(out, out_max, name);
            s = close + 1;
        }
        genre_add(out, out_max, s);
    }
}

/* USLT: encoding, language, a description, then the words */
static char *id3_uslt(const uint8_t *p, size_t len) {
    if (len < 5 || p[0] > 3) return NULL;
    size_t i = 4 + id3_string_end(p[0], p + 4, len - 4), max = 2 * len + 16, n = 0;
    char *out = (char *)malloc(max);
    if (!out) return NULL;
    id3_string(p[0], p + i, len - i, out, &n, max);
    if (n == 0) { free(out); return NULL; }
    return out;
}

/* SYLT: encoding, language, time format (1: MPEG frames, 2: milliseconds), content
 * type, a description, then pieces of text each followed by its 32-bit time. As
 * LRC lines; when pieces after the first start with a line break, the pieces
 * between breaks are syllables of one line, which takes its first piece's time. */
static char *id3_sylt(const uint8_t *p, size_t len, int sample_rate) {
    if (len < 7 || p[0] > 3 || p[4] < 1 || p[4] > 2 || p[5] > 2) return NULL;
    int enc = p[0];
    double ms_per_unit = (p[4] == 1) ? 1152000.0 / (sample_rate > 0 ? sample_rate : 44100) : 1.0;
    size_t i = 6 + id3_string_end(enc, p + 6, len - 6);
    /* the pieces, as UTF-8 one after another, and where each starts and when */
    size_t count = (len - (i < len ? i : len)) / 5 + 1, tmax = 2 * len + 16, tn = 0;
    char *tmp = (char *)malloc(tmax);
    size_t *at = (size_t *)malloc(sizeof(size_t) * count);
    double *ms = (double *)malloc(sizeof(double) * count);
    char *out = NULL;
    size_t pieces = 0, breaks = 0;
    if (!tmp || !at || !ms) goto done;
    while (i < len && pieces < count) {
        size_t end = i + id3_string_end(enc, p + i, len - i);
        if (end + 4 > len) break;
        at[pieces] = tn;
        id3_string(enc, p + i, end - i, tmp, &tn, tmax);
        tn++;                      /* past the NUL */
        ms[pieces] = be32(p + end) * ms_per_unit;
        if (pieces > 0 && (tmp[at[pieces]] == '\n' || tmp[at[pieces]] == '\r')) breaks++;
        pieces++;
        i = end + 4;
    }
    if (pieces == 0) goto done;
    size_t omax = tn + pieces * 32 + 16, on = 0;   /* a time takes at most 17 bytes */
    if (!(out = (char *)malloc(omax))) goto done;
    for (size_t k = 0; k < pieces; k++) {
        const char *s = tmp + at[k];
        int starts = (k == 0 || !breaks || *s == '\n' || *s == '\r');
        if (starts) {
            if (k > 0 && on + 1 < omax) out[on++] = '\n';
            double dcs = ms[k] / 10.0 + 0.5;
            long long cs = (dcs >= 0.0 && dcs < 3.6e11) ? (long long)dcs : 0;
            int w = snprintf(out + on, omax - on, "[%02lld:%02lld.%02lld]", cs / 6000, cs / 100 % 60, cs % 100);
            if (w > 0 && (size_t)w < omax - on) on += (size_t)w;
        }
        if (starts) {
            while (*s == '\r' || *s == '\n') s++;
        }
        for (; *s && on + 1 < omax; s++) {
            out[on++] = (*s == '\n' || *s == '\r') ? ' ' : *s;
        }
    }
    out[on] = '\0';
done:
    free(tmp);
    free(at);
    free(ms);
    return out;
}

char *id3_lyrics(const ExtraTags *x, int sample_rate) {
    char *text = x->sylt ? id3_sylt(x->sylt, x->sylt_len, sample_rate) : NULL;
    if (!text && x->uslt) text = id3_uslt(x->uslt, x->uslt_len);
    return text;
}

static int id3_has_unsync(const uint8_t *p, size_t len) {
    for (size_t i = 0; i + 1 < len; i++)
        if (p[i] == 0xFF && p[i + 1] == 0x00) return 1;
    return 0;
}

static size_t id3_deunsync(const uint8_t *src, size_t len, uint8_t *dst) {
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        dst[n++] = src[i];
        if (src[i] == 0xFF && i + 1 < len && src[i + 1] == 0x00) i++;
    }
    return n;
}

size_t parse_id3v2(const uint8_t *data, size_t size, char *artist, size_t artist_max,
                          char *title, size_t title_max, ExtraTags *x) {
    if (size < 10 || data[0] != 'I' || data[1] != 'D' || data[2] != '3') return 0;
    int ver = data[3];
    int tag_unsync = (data[5] & 0x80) != 0;
    size_t body_end = (size_t)10 + (size_t)id3_size(&data[6], 1);
    size_t tag_end = body_end + ((data[5] & 0x10) ? 10 : 0);
    if (body_end > size) body_end = size;
    if (tag_end > size) tag_end = size;

    /* In v2.2 / v2.3 the unsynchronisation flag applies to the whole tag body */
    const uint8_t *src = data + 10;
    size_t src_len = body_end - 10;
    uint8_t *whole_dec = NULL;
    int borrows_ok = 1;
    if (tag_unsync && ver <= 3 && id3_has_unsync(src, src_len)) {
        whole_dec = (uint8_t *)malloc(src_len);
        if (whole_dec) {
            src_len = id3_deunsync(src, src_len, whole_dec);
            src = whole_dec;
            borrows_ok = 0; /* ExtraTags pointers must stay inside data[0..size) */
        }
    }

    size_t pos = 0;
    if ((data[5] & 0x40) && ver >= 3 && pos + 4 <= src_len)
        pos += (ver == 4) ? (size_t)id3_size(&src[pos], 1) : (size_t)4 + (size_t)id3_size(&src[pos], 0);

    int id_len = (ver == 2) ? 3 : 4, hdr_len = (ver == 2) ? 6 : 10;
    while (pos + (size_t)hdr_len <= src_len && src[pos] != 0) {
        size_t fsize;
        if (ver == 2) fsize = ((size_t)src[pos + 3] << 16) | ((size_t)src[pos + 4] << 8) | src[pos + 5];
        else          fsize = id3_size(&src[pos + 4], ver == 4);
        if (fsize == 0 || fsize > src_len - pos - (size_t)hdr_len) break;
        const uint8_t *fid = &src[pos];
        const uint8_t *body = &src[pos + hdr_len];
        size_t blen = fsize;
        uint8_t *frame_dec = NULL;
        uint8_t small_dec[512];
        int frame_borrows = borrows_ok;
        int skip = 0;
        if (ver == 4) {
            uint8_t fl = src[pos + 9];
            if (fl & 0x0C) skip = 1; /* compressed or encrypted */
            if (!skip && (fl & 0x40)) { if (blen < 1) skip = 1; else { body++; blen--; } }
            if (!skip && (fl & 0x01)) { if (blen < 4) skip = 1; else { body += 4; blen -= 4; } } /* data length indicator */
            if (!skip && (tag_unsync || (fl & 0x02)) && id3_has_unsync(body, blen)) {
                uint8_t *dst = (blen <= sizeof(small_dec)) ? small_dec : (frame_dec = (uint8_t *)malloc(blen));
                if (dst) {
                    blen = id3_deunsync(body, blen, dst);
                    body = dst;
                    frame_borrows = 0;
                }
            }
        } else if (ver == 3) {
            uint8_t fl = src[pos + 9];
            if (fl & 0xC0) skip = 1; /* compressed or encrypted */
            if (!skip && (fl & 0x20)) { if (blen < 1) skip = 1; else { body++; blen--; } }
        }
        if (!skip && blen > 0) {
            if (!memcmp(fid, ver == 2 ? "TT2" : "TIT2", id_len)) id3_text(body, blen, title, title_max);
            if (!memcmp(fid, ver == 2 ? "TP1" : "TPE1", id_len)) id3_text(body, blen, artist, artist_max);
            if (!memcmp(fid, ver == 2 ? "TT2" : "TIT2", id_len)) id3_text_utf8(body, blen, x->title, sizeof(x->title));
            if (!memcmp(fid, ver == 2 ? "TP1" : "TPE1", id_len)) id3_text_utf8(body, blen, x->artist, sizeof(x->artist));
            if (!memcmp(fid, ver == 2 ? "TAL" : "TALB", id_len)) id3_text_utf8(body, blen, x->album, sizeof(x->album));
            if (!memcmp(fid, ver == 2 ? "TP2" : "TPE2", id_len)) id3_text_utf8(body, blen, x->album_artist, sizeof(x->album_artist));
            if (!memcmp(fid, ver == 2 ? "TCO" : "TCON", id_len)) id3_genre(body, blen, x->genre, sizeof(x->genre));
            if (!memcmp(fid, ver == 2 ? "TRK" : "TRCK", id_len)) {
                char num[16];
                id3_text(body, blen, num, sizeof(num));
                tag_number(num, &x->track_no, &x->track_total);
            }
            if (!memcmp(fid, ver == 2 ? "TPA" : "TPOS", id_len)) {
                char num[16];
                id3_text(body, blen, num, sizeof(num));
                tag_number(num, &x->disc_no, &x->disc_total);
            }
            if ((ver == 2 && !memcmp(fid, "TYE", 3)) ||
                (ver >= 3 && (!memcmp(fid, "TYER", 4) || !memcmp(fid, "TDRC", 4)))) {
                char yr[16];
                id3_text(body, blen, yr, sizeof(yr));
                if (yr[0] && !x->year[0]) snprintf(x->year, sizeof(x->year), "%.15s", yr);
            }
            if (!memcmp(fid, ver == 2 ? "TXX" : "TXXX", id_len) && blen >= 2 && body[0] <= 3) {
                int enc = body[0];
                size_t dlen = id3_string_end(enc, body + 1, blen - 1);
                if (1 + dlen < blen) {
                    char desc[64], val[64];
                    size_t dn = 0, vn = 0;
                    id3_string(enc, body + 1, dlen, desc, &dn, sizeof(desc));
                    if (is_replay_gain(desc, dn)) {
                        id3_string(enc, body + 1 + dlen, blen - 1 - dlen, val, &vn, sizeof(val));
                        tag_replay_gain(x, desc, dn, val);
                    }
                }
            }
            if (ver >= 3 && !memcmp(fid, "RVA2", 4) && blen >= 5) {
                const uint8_t *p = body;
                size_t rem = blen;
                while (rem > 0 && *p != 0) { p++; rem--; }
                if (rem >= 5 && *p == 0) {
                    int album = (p - body == 5 && !strncasecmp((const char *)body, "album", 5));
                    p++; rem--;
                    if (p[0] == 1) {
                        int16_t adj = (int16_t)(((uint16_t)p[1] << 8) | p[2]);
                        float gain = (float)adj / 512.0f;
                        if (album) { x->album_gain = gain; x->has_album_gain = 1; }
                        else       { x->replay_gain = gain; x->has_replay_gain = 1; }
                        int pbits = p[3];
                        size_t pbytes = (size_t)(pbits + 7) / 8;
                        if (pbits > 0 && pbits <= 32 && 4 + pbytes <= rem) {
                            uint32_t raw = 0;
                            for (size_t k = 0; k < pbytes; k++) raw = (raw << 8) | p[4 + k];
                            float pk = (float)ldexp((double)raw, -(pbits - 1));
                            if (pk > 0.0f && isfinite(pk)) {
                                if (album) { x->album_peak = pk; x->has_album_peak = 1; }
                                else       { x->replay_peak = pk; x->has_replay_peak = 1; }
                            }
                        }
                    }
                }
            }
            if (!memcmp(fid, ver == 2 ? "PIC" : "APIC", id_len))
                id3_picture(body, blen, ver == 2, frame_borrows, x);
            if (!memcmp(fid, ver == 2 ? "ULT" : "USLT", id_len) && !x->uslt) {
                if (frame_borrows) {
                    x->uslt = body;
                    x->uslt_len = blen;
                } else {
                    uint8_t *copy = (uint8_t *)malloc(blen);
                    if (copy) { memcpy(copy, body, blen); x->owned_uslt = copy; x->uslt = copy; x->uslt_len = blen; }
                }
            }
            if (!memcmp(fid, ver == 2 ? "SLT" : "SYLT", id_len) && !x->sylt) {
                if (frame_borrows) {
                    x->sylt = body;
                    x->sylt_len = blen;
                } else {
                    uint8_t *copy = (uint8_t *)malloc(blen);
                    if (copy) { memcpy(copy, body, blen); x->owned_sylt = copy; x->sylt = copy; x->sylt_len = blen; }
                }
            }
        }
        free(frame_dec);
        pos += hdr_len + fsize;
    }
    free(whole_dec);
    return tag_end;
}

static size_t id3v1_len(const uint8_t *p, size_t max) {
    size_t n = 0;
    while (n < max && p[n]) n++;
    while (n > 0 && p[n - 1] == ' ') n--;
    return n;
}

int parse_id3v1(const uint8_t *data, size_t size, char *artist, size_t artist_max,
                char *title, size_t title_max, ExtraTags *x) {
    if (size < 128) return 0;
    const uint8_t *t = data + size - 128;
    if (t[0] != 'T' || t[1] != 'A' || t[2] != 'G') return 0;
    size_t tl = id3v1_len(t + 3, 30), al = id3v1_len(t + 33, 30), bl = id3v1_len(t + 63, 30);
    if (!title[0] && tl) {
        size_t n = 0;
        for (size_t i = 0; i < tl; i++) ascii_put(title, &n, title_max, t[3 + i]);
        ascii_end(title, n);
    }
    if (!artist[0] && al) {
        size_t n = 0;
        for (size_t i = 0; i < al; i++) ascii_put(artist, &n, artist_max, t[33 + i]);
        ascii_end(artist, n);
    }
    if (x) {
        if (!x->title[0] && tl) {
            size_t n = 0;
            for (size_t i = 0; i < tl; i++) if (!utf8_put(x->title, &n, sizeof(x->title), t[3 + i])) break;
            x->title[n] = '\0';
        }
        if (!x->artist[0] && al) {
            size_t n = 0;
            for (size_t i = 0; i < al; i++) if (!utf8_put(x->artist, &n, sizeof(x->artist), t[33 + i])) break;
            x->artist[n] = '\0';
        }
        if (!x->album[0] && bl) {
            size_t n = 0;
            for (size_t i = 0; i < bl; i++) if (!utf8_put(x->album, &n, sizeof(x->album), t[63 + i])) break;
            x->album[n] = '\0';
        }
        if (!x->year[0]) {
            size_t yl = id3v1_len(t + 93, 4);
            if (yl > 0) {
                size_t n = 0;
                for (size_t i = 0; i < yl; i++) ascii_put(x->year, &n, sizeof(x->year), t[93 + i]);
                ascii_end(x->year, n);
            }
        }
        if (!x->genre[0]) genre_add(x->genre, sizeof(x->genre), genre_number(t[127]));
        if (x->track_no == 0 && t[125] == 0 && t[126] != 0) x->track_no = t[126];
    }
    return 1;
}

