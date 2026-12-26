/* Writing ID3v2.4 tags, in UTF-8 (reading them is in tags.c) */
#include "id3.h"

static int id3_grow(uint8_t **buf, size_t *cap, size_t need) {
    if (need <= *cap) return 1;
    size_t nc = *cap ? *cap : 512;
    while (nc < need) nc *= 2;
    uint8_t *g = (uint8_t *)realloc(*buf, nc);
    if (!g) return 0;
    *buf = g;
    *cap = nc;
    return 1;
}

static void id3_put_syncsafe(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 21) & 0x7F);
    p[1] = (uint8_t)((v >> 14) & 0x7F);
    p[2] = (uint8_t)((v >> 7) & 0x7F);
    p[3] = (uint8_t)(v & 0x7F);
}

/* Append one ID3v2.4 frame (syncsafe size, no flags) to a growable buffer */
static void id3_add_frame(uint8_t **buf, size_t *len, size_t *cap, const char id[4], const void *body, size_t blen) {
    if (!blen || blen > 0x0FFFFFFFu || !id3_grow(buf, cap, *len + 10 + blen)) return;
    uint8_t *p = *buf + *len;
    memcpy(p, id, 4);
    id3_put_syncsafe(p + 4, (uint32_t)blen);
    p[8] = p[9] = 0;
    memcpy(p + 10, body, blen);
    *len += 10 + blen;
}

static void id3_add_text(uint8_t **buf, size_t *len, size_t *cap, const char id[4], const char *s) {
    if (!s || !s[0]) return;
    size_t slen = strlen(s);
    if (!id3_grow(buf, cap, *len + 11 + slen)) return;
    uint8_t *p = *buf + *len;
    memcpy(p, id, 4);
    id3_put_syncsafe(p + 4, (uint32_t)(slen + 1));
    p[8] = p[9] = 0;
    p[10] = 3; /* UTF-8 */
    memcpy(p + 11, s, slen);
    *len += 11 + slen;
}

/* "3" or "3/12"; a total alone as "0/12", since the number has to be there */
static void id3_add_number(uint8_t **buf, size_t *len, size_t *cap, const char id[4], int no, int total) {
    char num[32] = "";
    if (total > 0)   snprintf(num, sizeof(num), "%d/%d", no > 0 ? no : 0, total);
    else if (no > 0) snprintf(num, sizeof(num), "%d", no);
    id3_add_text(buf, len, cap, id, num);
}

static void id3_add_txxx(uint8_t **buf, size_t *len, size_t *cap, const char *desc, const char *val) {
    size_t dl = strlen(desc), vl = strlen(val), blen = 1 + dl + 1 + vl;
    if (!id3_grow(buf, cap, *len + 10 + blen)) return;
    uint8_t *p = *buf + *len;
    memcpy(p, "TXXX", 4);
    id3_put_syncsafe(p + 4, (uint32_t)blen);
    p[8] = p[9] = 0;
    p[10] = 3; /* UTF-8 */
    memcpy(p + 11, desc, dl + 1);
    memcpy(p + 11 + dl + 1, val, vl);
    *len += 10 + blen;
}

/* The tag in full: title, artist, album and its artist, year, genre, track and disc number, ReplayGain, lyrics, cover art */
uint8_t *id3_build(const WriterMeta *m, size_t *len) {
    *len = 0;
    if (!m) return NULL;
    uint8_t *tag = NULL;
    size_t n = 10, cap = 0;
    if (!id3_grow(&tag, &cap, 10)) return NULL;
    memset(tag, 0, 10);

    id3_add_text(&tag, &n, &cap, "TIT2", m->title);
    id3_add_text(&tag, &n, &cap, "TPE1", m->artist);
    id3_add_text(&tag, &n, &cap, "TALB", m->album);
    id3_add_text(&tag, &n, &cap, "TPE2", m->album_artist);
    id3_add_text(&tag, &n, &cap, "TDRC", m->year);
    id3_add_text(&tag, &n, &cap, "TCON", m->genre);
    id3_add_number(&tag, &n, &cap, "TRCK", m->track_no, m->track_total);
    id3_add_number(&tag, &n, &cap, "TPOS", m->disc_no, m->disc_total);
    char num[32];
    if (m->has_replay_gain) { snprintf(num, sizeof(num), "%+.2f dB", m->replay_gain); id3_add_txxx(&tag, &n, &cap, "REPLAYGAIN_TRACK_GAIN", num); }
    if (m->has_replay_peak) { snprintf(num, sizeof(num), "%.6f", m->replay_peak);     id3_add_txxx(&tag, &n, &cap, "REPLAYGAIN_TRACK_PEAK", num); }
    if (m->has_album_gain)  { snprintf(num, sizeof(num), "%+.2f dB", m->album_gain);  id3_add_txxx(&tag, &n, &cap, "REPLAYGAIN_ALBUM_GAIN", num); }
    if (m->has_album_peak)  { snprintf(num, sizeof(num), "%.6f", m->album_peak);      id3_add_txxx(&tag, &n, &cap, "REPLAYGAIN_ALBUM_PEAK", num); }
    if (m->lyrics && m->lyrics[0]) {
        size_t ll = strlen(m->lyrics), blen = 5 + ll;
        uint8_t *body = (uint8_t *)malloc(blen);
        if (body) {
            body[0] = 3; /* UTF-8 */
            memcpy(body + 1, "eng", 3);
            body[4] = 0; /* empty description */
            memcpy(body + 5, m->lyrics, ll);
            id3_add_frame(&tag, &n, &cap, "USLT", body, blen);
            free(body);
        }
    }
    if (m->art && m->art_len > 2 && m->art_len < (32u << 20)) {
        const char *mime = (m->art[0] == 0xFF && m->art[1] == 0xD8) ? "image/jpeg" : "image/png";
        size_t ml = strlen(mime) + 1, blen = 1 + ml + 2 + m->art_len;
        uint8_t *body = (uint8_t *)malloc(blen);
        if (body) {
            body[0] = 3; /* UTF-8 */
            memcpy(body + 1, mime, ml);
            body[1 + ml] = 3;     /* front cover */
            body[1 + ml + 1] = 0; /* empty description */
            memcpy(body + 1 + ml + 2, m->art, m->art_len);
            id3_add_frame(&tag, &n, &cap, "APIC", body, blen);
            free(body);
        }
    }
    if (n == 10 || n - 10 > 0x0FFFFFFFu) {
        free(tag);
        return NULL;
    }
    memcpy(tag, "ID3\x04\x00\x00", 6);
    id3_put_syncsafe(tag + 6, (uint32_t)(n - 10));
    *len = n;
    return tag;
}

void id3_write(FILE *f, const WriterMeta *m) {
    size_t n;
    uint8_t *tag = id3_build(m, &n);
    if (tag) fwrite(tag, 1, n, f);
    free(tag);
}
