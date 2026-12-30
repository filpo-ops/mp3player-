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

/* The next descriptor of the len bytes at p from *pos on: like a box, but with a number for
 * a name, and seven bits of its length in each byte */
static int descriptor(const uint8_t *p, size_t len, size_t *pos, Box *d) {
    if (*pos >= len) return 0;
    size_t size = 0;
    d->type = p[(*pos)++];
    for (int i = 0; i < 4 && *pos < len; i++) {
        uint8_t c = p[(*pos)++];
        size = size << 7 | (c & 127);
        if (!(c & 128)) break;
    }
    if (size > len - *pos) size = len - *pos;
    d->p = p + *pos;
    d->len = size;
    *pos += size;
    return 1;
}

/* An esds box: in its descriptor of the stream (3) there is one of the decoder (4), and in
 * that its setup (5). Not everything called mp4a is AAC; MP3 can be, for one. */
static int stream_setup(Mp4 *m, const Box *esds) {
    Box d;
    size_t pos = 4;
    if (!descriptor(esds->p, esds->len, &pos, &d) || d.type != 3 || d.len < 3) return 0;
    uint8_t flags = d.p[2];
    pos = 3 + (size_t)(flags & 0x80 ? 2 : 0);
    if ((flags & 0x40) && pos < d.len) pos += (size_t)1 + d.p[pos];
    pos += (flags & 0x20) ? 2 : 0;
    Box s = d;
    if (!descriptor(s.p, s.len, &pos, &d) || d.type != 4 || d.len < 13) return 0;
    if (d.p[0] != 0x40 && d.p[0] != 0x67) return 0;   /* MPEG-4 audio, or MPEG-2's AAC-LC */
    s = d;
    for (pos = 13; descriptor(s.p, s.len, &pos, &d); ) {
        if (d.type != 5) continue;
        m->config = d.p;
        m->config_len = d.len;
        return 1;
    }
    return 0;
}

/* A sample entry: the codec, and the box in it that sets up the decoder. In QuickTime
 * files the entry can be longer, and that box inside another, "wave". */
static int sample_entry(Mp4 *m, const Box *e) {
    if ((e->type != MP4_ALAC && e->type != MP4_AAC) || e->len < 28) return 0;
    uint32_t version = be16(e->p + 8);
    size_t at = 28 + (version == 1 ? 16 : version == 2 ? 36 : 0);
    if (at > e->len) return 0;
    const uint8_t *p = e->p + at;
    size_t len = e->len - at;
    Box b;
    if (box_find(p, len, MP4_4CC('w', 'a', 'v', 'e'), &b)) { p = b.p; len = b.len; }
    m->codec = e->type;
    if (m->codec == MP4_AAC) return box_find(p, len, MP4_4CC('e', 's', 'd', 's'), &b) && stream_setup(m, &b);
    if (!box_find(p, len, MP4_ALAC, &b) || b.len < 4) return 0;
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

/* A run of packets, one after another from *at on. What an entry does not say is dur and
 * len, those of its fragment. Returns 0 when the file ends before the run does. */
static int packet_run(Mp4 *m, int *cap, const Box *b, size_t moof, uint64_t *at, uint32_t dur, uint32_t len) {
    if (b->len < 8) return 1;
    uint32_t flags = be24(b->p + 1), n = be32(b->p + 4);
    size_t pos = 8 + (flags & 1 ? 4 : 0) + (flags & 4 ? 4 : 0);
    size_t entry = (flags & 0x100 ? 4 : 0) + (flags & 0x200 ? 4 : 0) + (flags & 0x400 ? 4 : 0) + (flags & 0x800 ? 4 : 0);
    if (pos > b->len) return 1;
    if (flags & 1) *at = (uint64_t)((int64_t)moof + (int32_t)be32(b->p + 8));
    if (entry && n > (b->len - pos) / entry) n = (uint32_t)((b->len - pos) / entry);
    for (; n > 0; n--, pos += entry) {
        const uint8_t *e = b->p + pos;
        if (flags & 0x100) { dur = be32(e); e += 4; }
        if (flags & 0x200) len = be32(e);
        if (*at > m->size || len > m->size - *at || (len == 0 && !entry)) return 0;
        if (!add_packet(m, cap, (size_t)*at, len, m->total)) return 0;
        *at += len;
        m->total += dur;
    }
    return 1;
}

/* Files made for streaming have no tables in front, but a "moof" before each few seconds
 * of sound with the lengths and sizes of the packets in it. moov has what holds for all. */
static void fragments(Mp4 *m, const Box *moov, uint32_t track) {
    Box b, x, traf;
    uint32_t dur = 0, len = 0;
    if (!box_find(moov->p, moov->len, MP4_4CC('m', 'v', 'e', 'x'), &b)) return;
    for (size_t pos = 0; box_next(b.p, b.len, &pos, &x); )
        if (x.type == MP4_4CC('t', 'r', 'e', 'x') && x.len >= 20 && be32(x.p + 4) == track) { dur = be32(x.p + 12); len = be32(x.p + 16); }
    int cap = m->n;
    for (size_t pos = 0, moof = 0; box_next(m->buf, m->size, &pos, &b); moof = pos) {
        if (b.type != MP4_4CC('m', 'o', 'o', 'f')) continue;
        for (size_t p = 0; box_next(b.p, b.len, &p, &traf); ) {
            if (traf.type != MP4_4CC('t', 'r', 'a', 'f') || !box_find(traf.p, traf.len, MP4_4CC('t', 'f', 'h', 'd'), &x) ||
                x.len < 8 || be32(x.p + 4) != track) continue;
            uint32_t flags = be24(x.p + 1), its_dur = dur, its_len = len;
            size_t need = 8 + (flags & 1 ? 8 : 0) + (flags & 2 ? 4 : 0) + (flags & 8 ? 4 : 0) + (flags & 16 ? 4 : 0);
            if (x.len < need) continue;
            const uint8_t *e = x.p + 8;
            uint64_t at = moof;
            if (flags & 1)  { at = be64(e); e += 8; }   /* where offsets count from */
            if (flags & 2)  e += 4;
            if (flags & 8)  { its_dur = be32(e); e += 4; }
            if (flags & 16) its_len = be32(e);
            if (at > m->size) return;
            size_t from = (size_t)at;
            for (size_t q = 0; box_next(traf.p, traf.len, &q, &x); )
                if (x.type == MP4_4CC('t', 'r', 'u', 'n') && !packet_run(m, &cap, &x, from, &at, its_dur, its_len)) return;
        }
    }
}

static int sound_track(Mp4 *m, const Box *moov, const Box *trak, uint32_t movie_scale) {
    Box mdia, b, stbl, entry;
    uint32_t track = 0;
    if (box_find(trak->p, trak->len, MP4_4CC('t', 'k', 'h', 'd'), &b)) {
        size_t at = (b.len > 0 && b.p[0] == 1) ? 20 : 12;
        if (b.len >= at + 4) track = be32(b.p + at);
    }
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
    fragments(m, moov, track);
    if (m->n == 0 || m->total == 0) return 0;
    edit_list(m, trak, movie_scale);
    return m->len > 0;
}

/* ============================================================================
 * TAGS: iTunes' list, an item for each field with its values in "data" boxes
 * ============================================================================ */

/* The next value of an item: its kind (1: UTF-8, 13: JPEG, 14: PNG) and its bytes */
static int item_value(const Box *item, size_t *pos, uint32_t *kind, Box *v) {
    while (box_next(item->p, item->len, pos, v)) {
        if (v->type != MP4_4CC('d', 'a', 't', 'a') || v->len < 8) continue;
        *kind = be32(v->p) & 0xFFFFFF;
        v->p += 8;    /* past the kind and the country */
        v->len -= 8;
        return 1;
    }
    return 0;
}

/* A field iTunes has no box of its own for is an item "----" with a name in it */
static int item_name(const Box *item, Box *name) {
    if (item->type != MP4_4CC('-', '-', '-', '-') || !box_find(item->p, item->len, MP4_4CC('n', 'a', 'm', 'e'), name) ||
        name->len < 4) return 0;
    name->p += 4;
    name->len -= 4;
    return 1;
}

/* "a of b" as two 16-bit numbers after two bytes: a track's or a disc's */
static void item_number(const Box *v, int *no, int *total) {
    if (v->len < 4) return;
    if (be16(v->p + 2)) *no = (int)be16(v->p + 2);
    if (v->len >= 6 && be16(v->p + 4)) *total = (int)be16(v->p + 4);
}

void mp4_tags(const Mp4 *m, ExtraTags *x, char **lyrics) {
    Box item, v, name;
    for (size_t pos = 0; box_next(m->ilst, m->ilst_len, &pos, &item); ) {
        size_t at = 0;
        uint32_t kind;
        if (!item_value(&item, &at, &kind, &v)) continue;
        char text[128];
        switch (item.type) {
        case MP4_4CC(0xA9, 'n', 'a', 'm'): utf8_copy(v.p, v.len, x->title, sizeof(x->title)); break;
        case MP4_4CC(0xA9, 'A', 'R', 'T'): utf8_copy(v.p, v.len, x->artist, sizeof(x->artist)); break;
        case MP4_4CC(0xA9, 'a', 'l', 'b'): utf8_copy(v.p, v.len, x->album, sizeof(x->album)); break;
        case MP4_4CC('a', 'A', 'R', 'T'):  utf8_copy(v.p, v.len, x->album_artist, sizeof(x->album_artist)); break;
        case MP4_4CC(0xA9, 'd', 'a', 'y'): {
            text_utf8(v.p, v.len, text, sizeof(text));
            snprintf(x->year, sizeof(x->year), "%.*s", (int)strcspn(text, "T"), text);   /* the shop's have a time */
            break;
        }
        case MP4_4CC(0xA9, 'g', 'e', 'n'):
            do {
                utf8_copy(v.p, v.len, text, sizeof(text));
                genre_add(x->genre, sizeof(x->genre), text);
            } while (item_value(&item, &at, &kind, &v));
            break;
        case MP4_4CC('g', 'n', 'r', 'e'):   /* ID3v1's number, from 1 */
            if (v.len >= 2) genre_add(x->genre, sizeof(x->genre), genre_number((int)be16(v.p) - 1));
            break;
        case MP4_4CC('t', 'r', 'k', 'n'): item_number(&v, &x->track_no, &x->track_total); break;
        case MP4_4CC('d', 'i', 's', 'k'): item_number(&v, &x->disc_no, &x->disc_total); break;
        case MP4_4CC('c', 'o', 'v', 'r'):   /* the first of them is the front */
            if (v.len > 0 && !x->art) { x->art = v.p; x->art_len = v.len; x->art_front = 1; }
            break;
        case MP4_4CC(0xA9, 'l', 'y', 'r'):
            if (lyrics && !*lyrics && v.len > 0 && (*lyrics = (char *)malloc(v.len + 1)) != NULL)
                utf8_copy(v.p, v.len, *lyrics, v.len + 1);
            break;
        default:
            if (!item_name(&item, &name)) break;
            text_utf8(v.p, v.len, text, sizeof(text));
            tag_replay_gain(x, (const char *)name.p, name.len, text);
        }
    }
}

/* iTunes has the gapless information in a field of its own, hexadecimal numbers: a
 * zero, the samples before the sound and after it, and its length */
static void itunes_gapless(Mp4 *m) {
    Box item, v, name;
    for (size_t pos = 0; box_next(m->ilst, m->ilst_len, &pos, &item); ) {
        size_t at = 0;
        uint32_t kind;
        char text[128];
        unsigned long before, after;
        unsigned long long len;
        if (!item_name(&item, &name) || name.len != 8 || memcmp(name.p, "iTunSMPB", 8) || !item_value(&item, &at, &kind, &v)) continue;
        text_utf8(v.p, v.len, text, sizeof(text));
        if (sscanf(text, " %*x %lx %lx %llx", &before, &after, &len) != 3 || len == 0 ||
            before >= m->total || len > m->total - before) return;
        m->start = before;
        m->len = len;
        return;
    }
}

/* Where the tags are: moov/udta/meta/ilst, or without the udta */
static void find_tags(Mp4 *m, const Box *moov) {
    Box b, list;
    if (!(box_find(moov->p, moov->len, MP4_4CC('u', 'd', 't', 'a'), &b) && box_find(b.p, b.len, MP4_4CC('m', 'e', 't', 'a'), &b)) &&
        !box_find(moov->p, moov->len, MP4_4CC('m', 'e', 't', 'a'), &b)) return;
    /* meta has a version before its boxes, but not in QuickTime files */
    size_t skip = (b.len >= 8 && !memcmp(b.p + 4, "hdlr", 4)) ? 0 : 4;
    if (b.len < skip || !box_find(b.p + skip, b.len - skip, MP4_4CC('i', 'l', 's', 't'), &list)) return;
    m->ilst = list.p;
    m->ilst_len = list.len;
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
        if (!sound_track(m, &moov, &b, movie_scale)) continue;
        find_tags(m, &moov);
        itunes_gapless(m);
        return m;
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
