/* MP4 files (.m4a, .m4b): the boxes, and where the packets of the sound track are
 * (ISO/IEC 14496-12, and the QuickTime files it comes from) */
#include "mp4.h"

/* ============================================================================
 * BOXES: a length, a name of four letters, and what is in it, other boxes often
 * ============================================================================ */
typedef struct { uint32_t type; const uint8_t *p; size_t len; } Box;

static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }

/* The box at *pos of the len bytes at p, and *pos after it; 0 at the end. One that
 * says it is longer than what is there is taken to end with it. */
static int box_next(const uint8_t *p, size_t len, size_t *pos, Box *b) {
    if (*pos > len || len - *pos < 8) return 0;
    const uint8_t *h = p + *pos;
    size_t left = len - *pos, head = 8;
    uint64_t size = be32(h);
    b->type = be32(h + 4);
    if (size == 1) {
        if (left < 16) return 0;
        size = be64(h + 8);
        head = 16;
    } else if (size == 0) {
        size = left;   /* to the end */
    }
    if (size < head) return 0;
    if (size > left) size = left;
    b->p = h + head;
    b->len = (size_t)size - head;
    *pos += (size_t)size;
    return 1;
}

/* The first box of a type in the len bytes at p */
static int box_find(const uint8_t *p, size_t len, uint32_t type, Box *b) {
    size_t pos = 0;
    while (box_next(p, len, &pos, b)) if (b->type == type) return 1;
    return 0;
}

int mp4_is(const uint8_t *buf, size_t size) {
    return size >= 16 && !memcmp(buf + 4, "ftyp", 4);
}

/* ============================================================================
 * THE SOUND TRACK
 * ============================================================================ */

/* The time units per second in an mvhd or mdhd box */
static uint32_t time_scale(const Box *b) {
    size_t at = (b->len > 0 && b->p[0] == 1) ? 20 : 12;   /* version 1 has 64-bit dates before it */
    return (b->len >= at + 4) ? be32(b->p + at) : 0;
}

/* A sample entry: the codec, and the box in it that sets up the decoder. In QuickTime
 * files the entry can be longer, and that box inside another, "wave". */
static int sample_entry(Mp4 *m, const Box *e) {
    if (e->type != MP4_ALAC || e->len < 28) return 0;
    uint32_t version = be16(e->p + 8);
    size_t at = 28 + (version == 1 ? 16 : version == 2 ? 36 : 0);
    if (at > e->len) return 0;
    const uint8_t *p = e->p + at;
    size_t len = e->len - at;
    Box b;
    if (box_find(p, len, MP4_4CC('w', 'a', 'v', 'e'), &b)) { p = b.p; len = b.len; }
    if (!box_find(p, len, MP4_ALAC, &b) || b.len < 4) return 0;
    m->codec = e->type;
    m->config = b.p + 4;   /* after a version and flags */
    m->config_len = b.len - 4;
    return 1;
}

/* A table box: a version and flags, more bytes before the count, the count, and
 * entries of a size. Returns how many of them are there. */
static uint32_t table(const Box *b, size_t before, size_t entry, const uint8_t **first) {
    size_t head = 4 + before + 4;
    if (b->len < head) return 0;
    uint32_t n = be32(b->p + 4 + before);
    *first = b->p + head;
    return (n <= (b->len - head) / entry) ? n : (uint32_t)((b->len - head) / entry);
}

static int add_packet(Mp4 *m, int *cap, size_t offset, uint32_t len, uint64_t first) {
    if (m->n == *cap) {
        if (*cap > INT_MAX / 2) return 0;
        int more = *cap ? *cap * 2 : 1024;
        Mp4Packet *grown = (Mp4Packet *)realloc(m->packets, (size_t)more * sizeof(Mp4Packet));
        if (!grown) return 0;
        m->packets = grown;
        *cap = more;
    }
    m->packets[m->n++] = (Mp4Packet){ offset, first, len };
    return 1;
}

/* Lay the packets out: stsz has their sizes, stco or co64 where the chunks they are
 * kept in start, stsc how many are in each chunk, and stts how long each lasts */
static void sample_table(Mp4 *m, const Box *stbl) {
    Box b;
    const uint8_t *sizes = NULL, *chunks = NULL, *runs = NULL, *times = NULL;
    uint32_t n = 0, same = 0, n_chunks, n_runs, n_times;
    int wide = 0, bits = 32, cap = 0;
    if (box_find(stbl->p, stbl->len, MP4_4CC('s', 't', 's', 'z'), &b) && b.len >= 12) {
        same = be32(b.p + 4);   /* a size for all of them: then there is no table */
        n = same ? be32(b.p + 8) : table(&b, 4, 4, &sizes);
    } else if (box_find(stbl->p, stbl->len, MP4_4CC('s', 't', 'z', '2'), &b) && b.len >= 12) {
        bits = b.p[7];          /* 4, 8 or 16 for a size */
        if (bits != 4 && bits != 8 && bits != 16) return;
        n = be32(b.p + 8);
        sizes = b.p + 12;
        if (n > (b.len - 12) * 8 / (size_t)bits) n = (uint32_t)((b.len - 12) * 8 / (size_t)bits);
    }
    if (n > m->size) n = (uint32_t)m->size;   /* they take a byte at least */
    if (!box_find(stbl->p, stbl->len, MP4_4CC('s', 't', 'c', 'o'), &b)) {
        if (!box_find(stbl->p, stbl->len, MP4_4CC('c', 'o', '6', '4'), &b)) return;
        wide = 1;
    }
    n_chunks = table(&b, 0, wide ? 8 : 4, &chunks);
    if (!box_find(stbl->p, stbl->len, MP4_4CC('s', 't', 's', 'c'), &b)) return;
    n_runs = table(&b, 0, 12, &runs);
    if (!box_find(stbl->p, stbl->len, MP4_4CC('s', 't', 't', 's'), &b)) return;
    n_times = table(&b, 0, 8, &times);
    if (!n_runs || !n_times) return;

    uint32_t done = 0, run = 0, time = 0, time_left = be32(times);
    for (uint32_t c = 0; c < n_chunks && done < n; c++) {
        uint64_t at = wide ? be64(chunks + 8 * (size_t)c) : be32(chunks + 4 * (size_t)c);
        while (run + 1 < n_runs && be32(runs + 12 * (size_t)(run + 1)) <= c + 1) run++;
        for (uint32_t k = be32(runs + 12 * (size_t)run + 4); k > 0 && done < n; k--, done++) {
            uint32_t len = same;
            if (!same && bits == 32)      len = be32(sizes + 4 * (size_t)done);
            else if (!same && bits == 16) len = be16(sizes + 2 * (size_t)done);
            else if (!same && bits == 8)  len = sizes[done];
            else if (!same)               len = (done & 1) ? sizes[done / 2] & 15 : sizes[done / 2] >> 4;
            if (at > m->size || len > m->size - at) return;   /* the file was cut short */
            if (!add_packet(m, &cap, (size_t)at, len, m->total)) return;
            at += len;
            while (time_left == 0 && time + 1 < n_times) time_left = be32(times + 8 * (size_t)++time);
            if (time_left) time_left--;
            m->total += be32(times + 8 * (size_t)time + 4);
        }
    }
}

/* The edit list says which part of the track to play: encoders leave out with it what
 * they had to put before the sound. Its length is in the movie's units, which are
 * coarse; when it is the rest of the track within one of them, it is the rest. */
static void edit_list(Mp4 *m, const Box *trak, uint32_t movie_scale) {
    Box b;
    m->start = 0;
    m->len = m->total;
    if (!box_find(trak->p, trak->len, MP4_4CC('e', 'd', 't', 's'), &b) ||
        !box_find(b.p, b.len, MP4_4CC('e', 'l', 's', 't'), &b) || b.len < 8) return;
    int wide = (b.p[0] == 1);
    const uint8_t *e;
    uint32_t n = table(&b, 0, wide ? 20 : 12, &e);
    for (; n > 0; n--, e += wide ? 20 : 12) {
        uint64_t len = wide ? be64(e) : be32(e);
        int64_t from = wide ? (int64_t)be64(e + 8) : (int32_t)be32(e + 4);
        if (from < 0) continue;   /* silence before the sound */
        if ((uint64_t)from >= m->total) return;
        m->start = (uint64_t)from;
        m->len = m->total - m->start;
        if (len && movie_scale) {
            double unit = (double)m->scale / movie_scale, want = (double)len * unit;
            if (want + unit + 1.0 < (double)m->len) m->len = (uint64_t)(want + 0.5);
        }
        return;
    }
}

static int sound_track(Mp4 *m, const Box *trak, uint32_t movie_scale) {
    Box mdia, b, stbl, entry;
    if (!box_find(trak->p, trak->len, MP4_4CC('m', 'd', 'i', 'a'), &mdia) ||
        !box_find(mdia.p, mdia.len, MP4_4CC('m', 'd', 'h', 'd'), &b)) return 0;
    m->scale = time_scale(&b);
    if (!m->scale || !box_find(mdia.p, mdia.len, MP4_4CC('m', 'i', 'n', 'f'), &b) ||
        !box_find(b.p, b.len, MP4_4CC('s', 't', 'b', 'l'), &stbl) ||
        !box_find(stbl.p, stbl.len, MP4_4CC('s', 't', 's', 'd'), &b) || b.len < 8) return 0;
    size_t pos = 8;
    int found = 0;
    while (!found && box_next(b.p, b.len, &pos, &entry)) found = sample_entry(m, &entry);
    if (!found) return 0;
    sample_table(m, &stbl);
    if (m->n == 0 || m->total == 0) return 0;
    edit_list(m, trak, movie_scale);
    return m->len > 0;
}

Mp4 *mp4_open(const uint8_t *buf, size_t size) {
    Box moov, b;
    if (!mp4_is(buf, size) || !box_find(buf, size, MP4_4CC('m', 'o', 'o', 'v'), &moov)) return NULL;
    uint32_t movie_scale = box_find(moov.p, moov.len, MP4_4CC('m', 'v', 'h', 'd'), &b) ? time_scale(&b) : 0;
    Mp4 *m = (Mp4 *)calloc(1, sizeof(Mp4));
    if (!m) return NULL;
    size_t pos = 0;
    while (box_next(moov.p, moov.len, &pos, &b)) {
        if (b.type != MP4_4CC('t', 'r', 'a', 'k')) continue;
        free(m->packets);
        memset(m, 0, sizeof(*m));
        m->buf = buf;
        m->size = size;
        if (sound_track(m, &b, movie_scale)) return m;
    }
    mp4_close(m);
    return NULL;
}

void mp4_in_samples(Mp4 *m, int rate, int frame) {
    int fits = (m->scale == (uint32_t)rate);
    for (int i = 0; i < m->n && fits; i++) {
        uint64_t lasts = (i + 1 < m->n ? m->packets[i + 1].first : m->total) - m->packets[i].first;
        fits = lasts > 0 && lasts <= (uint64_t)frame;
    }
    if (fits) return;
    /* Another unit, or times that cannot be: every packet is a whole frame, and only
     * the last can be shorter, by what the track's length says */
    double k = (double)rate / m->scale, total = (double)m->total * k + 0.5;
    uint64_t all = (uint64_t)m->n * (uint64_t)frame;
    for (int i = 0; i < m->n; i++) m->packets[i].first = (uint64_t)i * (uint64_t)frame;
    m->total = (total < (double)all && total > (double)(all - (uint64_t)frame)) ? (uint64_t)total : all;
    double start = (double)m->start * k + 0.5, len = (double)m->len * k + 0.5;
    m->start = (start < (double)m->total) ? (uint64_t)start : 0;
    m->len = m->total - m->start;
    if (len + k + 1.0 < (double)m->len) m->len = (uint64_t)len;
    m->scale = (uint32_t)rate;
}

int mp4_find(const Mp4 *m, uint64_t at, int near) {
    int lo = 0, hi = m->n - 1;
    if (near > 0 && near < m->n && m->packets[near].first <= at) lo = near;
    while (lo < hi) {
        int mid = lo + (hi - lo + 1) / 2;
        if (m->packets[mid].first <= at) lo = mid; else hi = mid - 1;
    }
    return lo;
}

void mp4_close(Mp4 *m) {
    if (!m) return;
    free(m->packets);
    free(m);
}
