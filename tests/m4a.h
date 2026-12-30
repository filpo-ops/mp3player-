/* M4A files put together in memory, in the shapes that different programs give them */
#ifndef M4A_H
#define M4A_H

#include "common.h"

typedef struct { uint8_t *p; size_t len, cap; } Buf;

static inline void buf_put(Buf *b, const void *p, size_t len) {
    if (b->len + len + 16 > b->cap) {   /* 16: what track_from_memory() wants after it */
        b->cap = (b->len + len + 16) * 2;
        b->p = (uint8_t *)realloc(b->p, b->cap);
        if (!b->p) { perror("realloc"); exit(2); }
    }
    if (len) memcpy(b->p + b->len, p, len);
    b->len += len;
}
static inline void buf_u8(Buf *b, uint32_t v)  { uint8_t x = (uint8_t)v; buf_put(b, &x, 1); }
static inline void buf_u16(Buf *b, uint32_t v) { uint8_t x[2]; put_be16(x, v); buf_put(b, x, 2); }
static inline void buf_u32(Buf *b, uint32_t v) { uint8_t x[4]; put_be32(x, v); buf_put(b, x, 4); }
static inline void buf_zero(Buf *b, size_t n)  { while (n--) buf_u8(b, 0); }

/* A box: its length is filled in at the end */
static inline size_t box_begin(Buf *b, const char *type) {
    size_t at = b->len;
    buf_u32(b, 0);
    buf_put(b, type, 4);
    return at;
}
static inline void box_end(Buf *b, size_t at) { put_be32(b->p + at, (uint32_t)(b->len - at)); }

typedef struct {
    int rate, channels, bits, frame;
    const uint8_t *data;         /* the packets, one after another */
    const uint32_t *sizes;
    int n;
    uint32_t last;               /* how long the last one lasts; 0: a whole frame */
    uint32_t scale;              /* time units per second; 0: the rate */
    uint32_t movie_scale;        /* 0: 1000 */
    int per_chunk;               /* 0: 1 */
    int moov_first, video_first, quicktime;
    int wide;                    /* 64-bit offsets, and an mdat with a 64-bit length */
    int stz2;                    /* bits per size in an stz2 box; 0: stsz */
    int same_size;               /* one size for all, no table */
    int edit;                    /* an edit list: from edit_start on, edit_len movie units */
    int64_t edit_start;
    uint32_t edit_len;
    const uint8_t *asc;          /* AAC, with this AudioSpecificConfig; NULL: ALAC */
    int asc_len, object;         /* the kind in the esds box; 0: MPEG-4 audio */
    const Buf *ilst;             /* tags: what goes into the ilst box */
    int fragment;                /* packets in each fragment; 0: tables in front */
    int fragment_style;          /* 1: sizes for each run, offsets from the file's start; 2: two runs in each */
    int plain_meta;              /* a meta box without a version, as in QuickTime files */
} M4aSpec;

static inline void m4a_header(Buf *b, const char *type, uint32_t scale, uint32_t len, size_t more) {
    size_t at = box_begin(b, type);
    buf_zero(b, 12);
    buf_u32(b, scale);
    buf_u32(b, len);
    buf_zero(b, more);
    box_end(b, at);
}

static inline void m4a_sample_entry(Buf *b, const M4aSpec *s) {
    size_t e = box_begin(b, s->asc ? "mp4a" : "alac"), wave = 0;
    buf_zero(b, 6);
    buf_u16(b, 1);
    buf_u16(b, s->quicktime ? 1 : 0);   /* version */
    buf_zero(b, 6);
    buf_u16(b, (uint32_t)s->channels);
    buf_u16(b, (uint32_t)s->bits);
    buf_u32(b, 0);
    buf_u32(b, s->rate < 65536 ? (uint32_t)s->rate << 16 : 0);
    if (s->quicktime) {
        buf_zero(b, 16);
        wave = box_begin(b, "wave");
        size_t f = box_begin(b, "frma");
        buf_put(b, s->asc ? "mp4a" : "alac", 4);
        box_end(b, f);
    }
    if (s->asc) {
        size_t d = box_begin(b, "esds");
        buf_u32(b, 0);
        static const uint8_t LONG[3] = { 0x80, 0x80, 0x80 };   /* ffmpeg writes every length in four bytes */
        buf_u8(b, 3); buf_put(b, LONG, 3); buf_u8(b, (uint32_t)(3 + 5 + 13 + 5 + s->asc_len + 6));
        buf_u16(b, 1); buf_u8(b, 0);
        buf_u8(b, 4); buf_put(b, LONG, 3); buf_u8(b, (uint32_t)(13 + 5 + s->asc_len));
        buf_u8(b, s->object ? (uint32_t)s->object : 0x40); buf_u8(b, 0x15); buf_zero(b, 11);
        buf_u8(b, 5); buf_put(b, LONG, 3); buf_u8(b, (uint32_t)s->asc_len); buf_put(b, s->asc, (size_t)s->asc_len);
        buf_u8(b, 6); buf_put(b, LONG, 3); buf_u8(b, 1); buf_u8(b, 2);
        box_end(b, d);
        if (s->quicktime) box_end(b, wave);
        box_end(b, e);
        return;
    }
    size_t c = box_begin(b, "alac");
    buf_u32(b, 0);
    buf_u32(b, (uint32_t)s->frame);
    buf_u8(b, 0);
    buf_u8(b, (uint32_t)s->bits);
    buf_u8(b, 40);
    buf_u8(b, 10);
    buf_u8(b, 14);
    buf_u8(b, (uint32_t)s->channels);
    buf_u16(b, 255);
    buf_u32(b, 0);
    buf_u32(b, 0);
    buf_u32(b, (uint32_t)s->rate);
    box_end(b, c);
    if (s->quicktime) box_end(b, wave);
    box_end(b, e);
}

static inline void m4a_moov(Buf *b, const M4aSpec *s, size_t data_at) {
    uint32_t scale = s->scale ? s->scale : (uint32_t)s->rate, movie = s->movie_scale ? s->movie_scale : 1000;
    uint32_t frame = (uint32_t)((double)s->frame * scale / s->rate + 0.5), last = s->last ? s->last : frame;
    uint32_t total = s->n ? frame * (uint32_t)(s->n - 1) + last : 0;
    int per_chunk = s->per_chunk ? s->per_chunk : 1;
    size_t moov = box_begin(b, "moov"), at, stbl;
    m4a_header(b, "mvhd", movie, (uint32_t)((double)total * movie / scale), 80);
    if (s->video_first) {
        size_t trak = box_begin(b, "trak"), mdia = box_begin(b, "mdia");
        m4a_header(b, "mdhd", 600, 600, 4);
        size_t minf = box_begin(b, "minf");
        stbl = box_begin(b, "stbl");
        at = box_begin(b, "stsd");
        buf_u32(b, 0);
        buf_u32(b, 1);
        size_t e = box_begin(b, "jpeg");
        buf_zero(b, 78);
        box_end(b, e);
        box_end(b, at);
        box_end(b, stbl);
        box_end(b, minf);
        box_end(b, mdia);
        box_end(b, trak);
    }
    size_t trak = box_begin(b, "trak");
    at = box_begin(b, "tkhd");
    buf_zero(b, 12);
    buf_u32(b, 7);                   /* the track's number */
    buf_zero(b, 68);
    box_end(b, at);
    if (s->edit) {
        size_t edts = box_begin(b, "edts");
        at = box_begin(b, "elst");
        buf_u32(b, 0);
        buf_u32(b, 2);
        buf_u32(b, 5);               /* first an empty edit, which stands for a delay */
        buf_u32(b, 0xFFFFFFFF);
        buf_u32(b, 0x10000);
        buf_u32(b, s->edit_len);
        buf_u32(b, (uint32_t)s->edit_start);
        buf_u32(b, 0x10000);
        box_end(b, at);
        box_end(b, edts);
    }
    size_t mdia = box_begin(b, "mdia");
    m4a_header(b, "mdhd", scale, total, 4);
    size_t minf = box_begin(b, "minf");
    stbl = box_begin(b, "stbl");
    at = box_begin(b, "stsd");
    buf_u32(b, 0);
    buf_u32(b, 1);
    m4a_sample_entry(b, s);
    box_end(b, at);
    at = box_begin(b, "stts");
    buf_u32(b, 0);
    buf_u32(b, s->n > 1 ? 2 : 1);
    if (s->n > 1) { buf_u32(b, (uint32_t)s->n - 1); buf_u32(b, frame); }
    buf_u32(b, 1);
    buf_u32(b, last);
    box_end(b, at);
    int chunks = s->n ? (s->n + per_chunk - 1) / per_chunk : 1, in_last = s->n - (chunks - 1) * per_chunk;
    at = box_begin(b, "stsc");
    buf_u32(b, 0);
    buf_u32(b, in_last != per_chunk && chunks > 1 ? 2 : 1);
    buf_u32(b, 1);
    buf_u32(b, (uint32_t)(chunks > 1 ? per_chunk : in_last));
    buf_u32(b, 1);
    if (in_last != per_chunk && chunks > 1) { buf_u32(b, (uint32_t)chunks); buf_u32(b, (uint32_t)in_last); buf_u32(b, 1); }
    box_end(b, at);
    at = box_begin(b, s->stz2 ? "stz2" : "stsz");
    buf_u32(b, 0);
    buf_u32(b, s->stz2 ? (uint32_t)s->stz2 : s->same_size ? s->sizes[0] : 0);
    buf_u32(b, (uint32_t)s->n);
    for (int i = 0; i < s->n && !s->same_size; i++) {
        if (s->stz2 == 16)     buf_u16(b, s->sizes[i]);
        else if (s->stz2 == 8) buf_u8(b, s->sizes[i]);
        else if (s->stz2 == 4) { if (i & 1) b->p[b->len - 1] |= (uint8_t)s->sizes[i]; else buf_u8(b, s->sizes[i] << 4); }
        else                   buf_u32(b, s->sizes[i]);
    }
    box_end(b, at);
    at = box_begin(b, s->wide ? "co64" : "stco");
    buf_u32(b, 0);
    buf_u32(b, (uint32_t)chunks);
    size_t off = data_at;
    for (int i = 0; i < s->n; i++) {
        if (i % per_chunk == 0) { if (s->wide) buf_u32(b, 0); buf_u32(b, (uint32_t)off); }
        off += s->sizes[i];
    }
    box_end(b, at);
    box_end(b, stbl);
    box_end(b, minf);
    box_end(b, mdia);
    box_end(b, trak);
    if (s->fragment) {
        size_t mvex = box_begin(b, "mvex");
        at = box_begin(b, "trex");
        buf_u32(b, 0);
        buf_u32(b, 7);
        buf_u32(b, 1);
        buf_u32(b, (uint32_t)s->frame);
        buf_zero(b, 8);
        box_end(b, at);
        box_end(b, mvex);
    }
    if (s->ilst) {
        size_t udta = box_begin(b, "udta"), meta = box_begin(b, "meta");
        if (!s->plain_meta) buf_u32(b, 0);
        at = box_begin(b, "hdlr");
        buf_zero(b, 8);
        buf_put(b, "mdirappl", 8);
        buf_zero(b, 9);
        box_end(b, at);
        at = box_begin(b, "ilst");
        buf_put(b, s->ilst->p, s->ilst->len);
        box_end(b, at);
        box_end(b, meta);
        box_end(b, udta);
    }
    box_end(b, moov);
}

/* One fragment: the packets from first on, n of them */
static inline void m4a_fragment(Buf *b, const M4aSpec *s, int first, int n) {
    size_t from = b->len, offsets[2] = { 0, 0 }, bytes[2] = { 0, 0 }, skip = 0;
    int runs = (s->fragment_style == 2 && n > 1) ? 2 : 1, half = runs == 2 ? n / 2 : n;
    for (int i = 0; i < first; i++) skip += s->sizes[i];
    size_t moof = box_begin(b, "moof"), at = box_begin(b, "mfhd");
    buf_zero(b, 8);
    box_end(b, at);
    for (int other = 1; other >= 0; other--) {   /* first another track's, not to be read */
        size_t traf = box_begin(b, "traf");
        at = box_begin(b, "tfhd");
        buf_u32(b, s->fragment_style == 1 ? 0x000009 : 0x020000);
        buf_u32(b, other ? 9 : 7);
        if (s->fragment_style == 1) { buf_u32(b, 0); buf_u32(b, (uint32_t)from); buf_u32(b, (uint32_t)s->frame); }
        box_end(b, at);
        for (int r = 0, i = first; r < runs; r++) {
            int end = r ? first + n : first + half, last = (end == s->n && s->last);
            at = box_begin(b, "trun");
            buf_u32(b, 0x000201u | (last ? 0x100 : 0));   /* where, sizes; lengths only when one is shorter */
            buf_u32(b, (uint32_t)(end - i));
            if (!other) offsets[r] = b->len;
            buf_u32(b, 0);
            for (; i < end; i++) {
                if (last) buf_u32(b, i == s->n - 1 ? s->last : (uint32_t)s->frame);
                buf_u32(b, s->sizes[i]);
                if (!other) bytes[r] += s->sizes[i];
            }
            box_end(b, at);
        }
        box_end(b, traf);
    }
    box_end(b, moof);
    for (int r = 0; r < runs; r++) put_be32(b->p + offsets[r], (uint32_t)(b->len + 8 - from + (r ? bytes[0] : 0)));
    buf_u32(b, (uint32_t)(8 + bytes[0] + bytes[1]));
    buf_put(b, "mdat", 4);
    buf_put(b, s->data + skip, bytes[0] + bytes[1]);
}

/* The whole file; the caller frees .p */
static inline Buf m4a_build(const M4aSpec *s) {
    Buf b = { NULL, 0, 0 };
    size_t bytes = 0, at = box_begin(&b, "ftyp"), head = s->wide ? 16 : 8;
    for (int i = 0; i < s->n; i++) bytes += s->sizes[i];
    buf_put(&b, "M4A \0\0\2\0M4A mp42isom", 20);
    box_end(&b, at);
    if (s->fragment) {
        M4aSpec none = *s;
        none.n = 0;
        m4a_moov(&b, &none, 0);
        for (int i = 0; i < s->n; i += s->fragment) m4a_fragment(&b, s, i, s->n - i < s->fragment ? s->n - i : s->fragment);
        return b;
    }
    if (s->moov_first) {   /* once to know how long it is, once with where things are */
        size_t from = b.len;
        m4a_moov(&b, s, 0);
        size_t len = b.len - from;
        b.len = from;
        m4a_moov(&b, s, from + len + head);
    }
    size_t data_at = b.len + head;
    buf_u32(&b, s->wide ? 1 : (uint32_t)(bytes + 8));
    buf_put(&b, "mdat", 4);
    if (s->wide) { buf_u32(&b, 0); buf_u32(&b, (uint32_t)(bytes + 16)); }
    buf_put(&b, s->data, bytes);
    if (!s->moov_first) m4a_moov(&b, s, data_at);
    return b;
}

#endif
