/* Tags: ID3v2 frames, and the text helpers that turn tag bytes into ASCII and UTF-8 */
#include "tags.h"

uint32_t id3_size(const uint8_t *p, int syncsafe) {
    if (syncsafe)
        return ((uint32_t)(p[0] & 0x7F) << 21) | ((uint32_t)(p[1] & 0x7F) << 14) |
               ((uint32_t)(p[2] & 0x7F) << 7)  |  (uint32_t)(p[3] & 0x7F);
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* The GUI font is ASCII: append code point cp with accented Latin letters
 * reduced to their base letter and anything else outside ASCII as '?' */
static void ascii_put(char *out, size_t *n, size_t out_max, uint32_t cp) {
    static const char LATIN1[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPsaaaaaaaceeeeiiiidnooooo/ouuuuypy";
    char c = (cp >= 32 && cp < 127) ? (char)cp : (cp >= 0xC0 && cp <= 0xFF) ? LATIN1[cp - 0xC0] :
             (cp == 0x2018 || cp == 0x2019) ? '\'' : (cp >= 0xA0) ? '?' : 0;
    if (c && *n + 1 < out_max) out[(*n)++] = c;
}

static void ascii_end(char *out, size_t n) {
    while (n > 0 && out[n - 1] == ' ') n--;
    out[n] = '\0';
}

/* UTF-8 text (tags, file names) to ASCII, stopping at a NUL */
void text_utf8(const uint8_t *p, size_t len, char *out, size_t out_max) {
    size_t n = 0;
    for (size_t i = 0; i < len && p[i]; ) {
        uint32_t cp = p[i++];
        int extra = (cp >= 0xF0) ? 3 : (cp >= 0xE0) ? 2 : (cp >= 0xC0) ? 1 : 0;
        if (extra) cp &= 0x3Fu >> extra;
        while (extra-- > 0 && i < len) cp = (cp << 6) | (p[i++] & 0x3F);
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

/* ID3 APIC ("PIC" in v2.2): keep the picture, a front cover over anything else */
static void id3_picture(const uint8_t *p, size_t len, int v22, ExtraTags *x) {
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
    x->art = p + i;
    x->art_len = len - i;
    x->art_front = (type == 3);
}

size_t parse_id3v2(const uint8_t *data, size_t size, char *artist, size_t artist_max,
                          char *title, size_t title_max, ExtraTags *x) {
    if (size < 10 || data[0] != 'I' || data[1] != 'D' || data[2] != '3') return 0;
    int ver = data[3];
    size_t tag_end = 10 + id3_size(&data[6], 1) + ((data[5] & 0x10) ? 10 : 0);
    if (tag_end > size) tag_end = size;

    size_t pos = 10;
    if ((data[5] & 0x40) && ver >= 3 && pos + 4 <= tag_end)
        pos += (ver == 4) ? id3_size(&data[pos], 1) : 4 + id3_size(&data[pos], 0);

    int id_len = (ver == 2) ? 3 : 4, hdr_len = (ver == 2) ? 6 : 10;
    while (pos + hdr_len <= tag_end && data[pos] != 0) {
        size_t fsize;
        if (ver == 2) fsize = ((size_t)data[pos + 3] << 16) | ((size_t)data[pos + 4] << 8) | data[pos + 5];
        else          fsize = id3_size(&data[pos + 4], ver == 4);
        if (fsize == 0 || pos + hdr_len + fsize > tag_end) break;
        const uint8_t *body = &data[pos + hdr_len];
        if (!memcmp(&data[pos], ver == 2 ? "TT2" : "TIT2", id_len)) id3_text(body, fsize, title, title_max);
        if (!memcmp(&data[pos], ver == 2 ? "TP1" : "TPE1", id_len)) id3_text(body, fsize, artist, artist_max);
        if (!memcmp(&data[pos], ver == 2 ? "TT2" : "TIT2", id_len)) id3_text_utf8(body, fsize, x->title, sizeof(x->title));
        if (!memcmp(&data[pos], ver == 2 ? "TP1" : "TPE1", id_len)) id3_text_utf8(body, fsize, x->artist, sizeof(x->artist));
        if (!memcmp(&data[pos], ver == 2 ? "TAL" : "TALB", id_len)) id3_text_utf8(body, fsize, x->album, sizeof(x->album));
        if (!memcmp(&data[pos], ver == 2 ? "TRK" : "TRCK", id_len)) {
            char num[16];
            id3_text(body, fsize, num, sizeof(num));
            x->track_no = atoi(num);
        }
        if (!memcmp(&data[pos], ver == 2 ? "TXX" : "TXXX", id_len) && fsize >= 2) {
            uint8_t enc = body[0];
            if (enc == 0 || enc == 3) {
                const char *desc = (const char *)body + 1;
                size_t dlen = 0;
                while (1 + dlen < fsize && desc[dlen]) dlen++;
                if (1 + dlen + 1 < fsize) {
                    const char *val = desc + dlen + 1;
                    if (!strcasecmp(desc, "replaygain_track_gain") || !strcasecmp(desc, "REPLAYGAIN_TRACK_GAIN")) {
                        x->replay_gain = (float)atof(val);
                        x->has_replay_gain = 1;
                    }
                }
            }
        }
        if (!memcmp(&data[pos], "RVA2", id_len) && fsize >= 5) {
            const uint8_t *p = body;
            size_t rem = fsize;
            while (rem > 0 && *p != 0) { p++; rem--; }
            if (rem >= 4 && *p == 0) {
                p++; rem--;
                if (p[0] == 1) {
                    int16_t adj = (int16_t)(((uint16_t)p[1] << 8) | p[2]);
                    x->replay_gain = (float)adj / 512.0f;
                    x->has_replay_gain = 1;
                }
            }
        }
        if (!memcmp(&data[pos], ver == 2 ? "PIC" : "APIC", id_len)) id3_picture(body, fsize, ver == 2, x);
        pos += hdr_len + fsize;
    }
    return tag_end;
}

