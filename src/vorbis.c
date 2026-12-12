/* Ogg Vorbis: the Ogg pages and the Vorbis I decoder (codebooks, floors 0 and 1,
 * residues 0 to 2, channel coupling, the windowed IMDCT), with seeking.
 * Written from the Vorbis I specification (Xiph.Org) and RFC 3533 (Ogg). */
#include "vorbis.h"

#define MAX_CH 8   /* 7.1 at most; more channels are refused */

/* ============================================================================
 * BITS: Vorbis packs them least significant first
 * ============================================================================ */

typedef struct {
    const uint8_t *p;
    size_t len, bit;
    int eop;          /* read past the end of the packet */
} VBits;

static uint32_t vb_read(VBits *b, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; i++) {
        size_t byte = b->bit >> 3;
        if (byte >= b->len) { b->eop = 1; return 0; }
        v |= (uint32_t)((b->p[byte] >> (b->bit & 7)) & 1) << i;
        b->bit++;
    }
    return v;
}

static int ilog(uint32_t x) {
    int n = 0;
    while (x) { n++; x >>= 1; }
    return n;
}

static float float32_unpack(uint32_t x) {
    double mantissa = (double)(x & 0x1FFFFF);
    int exponent = (int)((x & 0x7FE00000u) >> 21);
    if (x & 0x80000000u) mantissa = -mantissa;
    return (float)ldexp(mantissa, exponent - 788);
}

/* ============================================================================
 * CODEBOOKS: Huffman trees of entries, and the vectors (VQ) they stand for
 * ============================================================================ */

typedef struct {
    int dims, entries, used;
    uint8_t *len;          /* codeword length of each entry; 0 when unused */
    int32_t *tree;         /* pairs of children: > 0 a node, < 0 a leaf -(entry + 1), 0 none */
    int single;            /* the one entry of a one-entry book, read as that many bits */
    float *vq;             /* entries x dims, when the book has a lookup table */
} Codebook;

static int book_decode(const Codebook *c, VBits *b) {
    if (c->single >= 0) {
        vb_read(b, c->len[c->single]);
        return b->eop ? -1 : c->single;
    }
    if (!c->tree) { b->eop = 1; return -1; }
    int node = 0;
    for (int depth = 0; depth < 33; depth++) {
        int bit = (int)vb_read(b, 1);
        if (b->eop) return -1;
        int32_t next = c->tree[node * 2 + bit];
        if (next < 0) return -next - 1;
        if (next == 0) break;
        node = next;
    }
    b->eop = 1;
    return -1;
}

/* The vector of the next entry, or NULL at the end of the packet */
static const float *book_vector(const Codebook *c, VBits *b) {
    int e = book_decode(c, b);
    return (e < 0 || !c->vq) ? NULL : &c->vq[(size_t)e * c->dims];
}

/* Codewords from lengths, in entry order, each the first one free (the rule of
 * libvorbis' _make_words), built into a tree. Overfull codes are refused, and so
 * are underfull ones, but for a single entry. */
static int book_build(Codebook *c) {
    uint32_t marker[33];
    memset(marker, 0, sizeof(marker));
    c->single = -1;
    if (c->used == 0) return 1;
    if (c->used == 1) {
        for (int e = 0; e < c->entries; e++) if (c->len[e]) c->single = e;
        return 1;
    }
    c->tree = (int32_t *)calloc((size_t)c->used * 2, sizeof(int32_t));
    if (!c->tree) return 0;
    int nodes = 1;
    for (int e = 0; e < c->entries; e++) {
        int length = c->len[e];
        if (!length) continue;
        uint32_t entry = marker[length], word = entry;
        if (length < 32 && (entry >> length)) return 0;
        for (int j = length; j > 0; j--) {
            if (marker[j] & 1) {
                if (j == 1) marker[1]++;
                else marker[j] = marker[j - 1] << 1;
                break;
            }
            marker[j]++;
        }
        for (int j = length + 1; j < 33; j++) {
            if ((marker[j] >> 1) != entry) break;
            entry = marker[j];
            marker[j] = marker[j - 1] << 1;
        }
        int node = 0;
        for (int i = length - 1; i > 0; i--) {
            int bit = (int)((word >> i) & 1);
            int32_t next = c->tree[node * 2 + bit];
            if (next < 0) return 0;
            if (next == 0) {
                if (nodes >= c->used) return 0;
                next = nodes++;
                c->tree[node * 2 + bit] = next;
            }
            node = next;
        }
        if (c->tree[node * 2 + (word & 1)] != 0) return 0;
        c->tree[node * 2 + (word & 1)] = -(e + 1);
    }
    for (int i = 1; i < 33; i++)
        if (marker[i] & (0xFFFFFFFFu >> (32 - i))) return 0;
    return 1;
}

/* The largest r with r^dims <= entries */
static int lookup1_values(int entries, int dims) {
    int r = (int)floor(pow((double)entries, 1.0 / dims));
    while (pow((double)r + 1, dims) <= entries) r++;
    while (r > 0 && pow((double)r, dims) > entries) r--;
    return r;
}

static int book_read(Codebook *c, VBits *b) {
    memset(c, 0, sizeof(*c));
    c->single = -1;
    if (vb_read(b, 24) != 0x564342) return 0;
    c->dims = (int)vb_read(b, 16);
    c->entries = (int)vb_read(b, 24);
    if (b->eop || c->dims < 1 || c->entries < 1 || c->entries > (1 << 20)) return 0;
    c->len = (uint8_t *)calloc((size_t)c->entries, 1);
    if (!c->len) return 0;
    if (!vb_read(b, 1)) {
        int sparse = (int)vb_read(b, 1);
        for (int e = 0; e < c->entries && !b->eop; e++)
            if (!sparse || vb_read(b, 1)) c->len[e] = (uint8_t)(vb_read(b, 5) + 1);
    } else {
        int e = 0, length = (int)vb_read(b, 5) + 1;
        while (e < c->entries && !b->eop) {
            int count = (int)vb_read(b, ilog((uint32_t)(c->entries - e)));
            if (length > 32 || count > c->entries - e) return 0;
            memset(c->len + e, length, (size_t)count);
            e += count;
            length++;
        }
    }
    for (int e = 0; e < c->entries; e++) c->used += (c->len[e] != 0);
    int lookup = (int)vb_read(b, 4);
    if (lookup == 1 || lookup == 2) {
        float minimum = float32_unpack(vb_read(b, 32)), delta = float32_unpack(vb_read(b, 32));
        if (!isfinite(minimum) || !isfinite(delta)) return 0;
        int value_bits = (int)vb_read(b, 4) + 1, seq = (int)vb_read(b, 1);
        long values = (lookup == 1) ? lookup1_values(c->entries, c->dims) : (long)c->entries * c->dims;
        if (values < 1 || values > (1 << 22) || (long)c->entries * c->dims > (1 << 22)) return 0;
        uint32_t *mult = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)values);
        c->vq = (float *)calloc((size_t)c->entries * c->dims, sizeof(float));
        if (!mult || !c->vq) { free(mult); return 0; }
        for (long i = 0; i < values; i++) mult[i] = vb_read(b, value_bits);
        for (int e = 0; e < c->entries && !b->eop; e++) {
            float last = 0.0f;
            long divisor = 1;
            for (int i = 0; i < c->dims; i++) {
                long k = (lookup == 1) ? (e / divisor) % values : (long)e * c->dims + i;
                float val = (float)mult[k] * delta + minimum + last;
                if (!isfinite(val)) { free(mult); return 0; }
                if (seq) last = val;
                c->vq[(size_t)e * c->dims + i] = val;
                if (lookup == 1) divisor *= values;
            }
        }
        free(mult);
    } else if (lookup != 0) {
        return 0;
    }
    return !b->eop && book_build(c);
}

static void book_free(Codebook *c) {
    free(c->len);
    free(c->tree);
    free(c->vq);
}

/* ============================================================================
 * SETUP: floors, residues, mappings and modes
 * ============================================================================ */

typedef struct {
    int type;
    /* floor 0: an LSP curve */
    int order, rate, bark_size, amp_bits, amp_offset, nbooks;
    uint8_t books[16];
    /* floor 1: line segments through points */
    int partitions, mult, values;
    uint8_t pclass[32], cdim[16], csub[16], cmaster[16];
    int16_t subbook[16][8];
    int x[65];
    uint8_t sorted[65], low[65], high[65];
} Floor;

typedef struct {
    int type, begin, end, psize, nclass, classbook;
    int16_t books[64][8];
} Residue;

typedef struct {
    int submaps, coupling;
    uint8_t mag[256], ang[256], mux[MAX_CH], floor[16], residue[16];
} Mapping;

typedef struct { int blockflag, mapping; } Mode;

static int floor_read(Floor *f, VBits *b, int nbooks, const Codebook *books) {
    memset(f, 0, sizeof(*f));
    f->type = (int)vb_read(b, 16);
    if (f->type == 0) {
        f->order = (int)vb_read(b, 8);
        f->rate = (int)vb_read(b, 16);
        f->bark_size = (int)vb_read(b, 16);
        f->amp_bits = (int)vb_read(b, 6);
        f->amp_offset = (int)vb_read(b, 8);
        f->nbooks = (int)vb_read(b, 4) + 1;
        for (int i = 0; i < f->nbooks; i++) {
            f->books[i] = (uint8_t)vb_read(b, 8);
            if (f->books[i] >= nbooks || !books[f->books[i]].vq) return 0;
        }
        return !b->eop && f->order > 0 && f->bark_size > 0 && f->rate > 0 &&
               f->amp_bits > 0 && f->amp_bits <= 31;
    }
    if (f->type != 1) return 0;
    f->partitions = (int)vb_read(b, 5);
    int max_class = -1;
    for (int i = 0; i < f->partitions; i++) {
        f->pclass[i] = (uint8_t)vb_read(b, 4);
        if (f->pclass[i] > max_class) max_class = f->pclass[i];
    }
    for (int i = 0; i <= max_class; i++) {
        f->cdim[i] = (uint8_t)(vb_read(b, 3) + 1);
        f->csub[i] = (uint8_t)vb_read(b, 2);
        if (f->csub[i]) {
            f->cmaster[i] = (uint8_t)vb_read(b, 8);
            if (f->cmaster[i] >= nbooks) return 0;
        }
        for (int j = 0; j < (1 << f->csub[i]); j++) {
            f->subbook[i][j] = (int16_t)((int)vb_read(b, 8) - 1);
            if (f->subbook[i][j] >= nbooks) return 0;
        }
    }
    f->mult = (int)vb_read(b, 2) + 1;
    int rangebits = (int)vb_read(b, 4);
    f->x[0] = 0;
    f->x[1] = 1 << rangebits;
    f->values = 2;
    for (int i = 0; i < f->partitions; i++)
        for (int j = 0; j < f->cdim[f->pclass[i]]; j++) {
            if (f->values >= 65) return 0;
            f->x[f->values++] = (int)vb_read(b, rangebits);
        }
    /* x in order, and each point's nearest neighbours to the left, below and above it */
    for (int i = 0; i < f->values; i++) f->sorted[i] = (uint8_t)i;
    for (int i = 1; i < f->values; i++)
        for (int j = i; j > 0 && f->x[f->sorted[j - 1]] > f->x[f->sorted[j]]; j--) {
            uint8_t t = f->sorted[j]; f->sorted[j] = f->sorted[j - 1]; f->sorted[j - 1] = t;
        }
    for (int i = 1; i < f->values; i++)
        if (f->x[f->sorted[i]] == f->x[f->sorted[i - 1]]) return 0;
    for (int i = 2; i < f->values; i++) {
        int lo = 0, hi = 1;
        for (int j = 0; j < i; j++) {
            if (f->x[j] < f->x[i] && f->x[j] > f->x[lo]) lo = j;
            if (f->x[j] > f->x[i] && f->x[j] < f->x[hi]) hi = j;
        }
        f->low[i] = (uint8_t)lo;
        f->high[i] = (uint8_t)hi;
    }
    return !b->eop;
}

static int residue_read(Residue *r, VBits *b, int nbooks, const Codebook *books) {
    memset(r, 0, sizeof(*r));
    r->type = (int)vb_read(b, 16);
    r->begin = (int)vb_read(b, 24);
    r->end = (int)vb_read(b, 24);
    r->psize = (int)vb_read(b, 24) + 1;
    r->nclass = (int)vb_read(b, 6) + 1;
    r->classbook = (int)vb_read(b, 8);
    if (r->type > 2 || r->classbook >= nbooks || r->psize > (1 << 20)) return 0;
    int cascade[64];
    for (int i = 0; i < r->nclass; i++) {
        int low = (int)vb_read(b, 3), high = vb_read(b, 1) ? (int)vb_read(b, 5) : 0;
        cascade[i] = high * 8 + low;
    }
    for (int i = 0; i < r->nclass; i++)
        for (int j = 0; j < 8; j++) {
            r->books[i][j] = -1;
            if (cascade[i] & (1 << j)) {
                r->books[i][j] = (int16_t)vb_read(b, 8);
                if (r->books[i][j] >= nbooks || !books[r->books[i][j]].vq) return 0;
            }
        }
    return !b->eop && books[r->classbook].dims <= 32;
}

static int mapping_read(Mapping *m, VBits *b, int channels, int nfloors, int nresidues) {
    memset(m, 0, sizeof(*m));
    if (vb_read(b, 16) != 0) return 0;
    m->submaps = vb_read(b, 1) ? (int)vb_read(b, 4) + 1 : 1;
    if (vb_read(b, 1)) {
        m->coupling = (int)vb_read(b, 8) + 1;
        int bits = ilog((uint32_t)channels - 1);
        for (int i = 0; i < m->coupling; i++) {
            m->mag[i] = (uint8_t)vb_read(b, bits);
            m->ang[i] = (uint8_t)vb_read(b, bits);
            if (m->mag[i] == m->ang[i] || m->mag[i] >= channels || m->ang[i] >= channels) return 0;
        }
    }
    if (vb_read(b, 2) != 0) return 0;
    if (m->submaps > 1)
        for (int c = 0; c < channels; c++) {
            m->mux[c] = (uint8_t)vb_read(b, 4);
            if (m->mux[c] >= m->submaps) return 0;
        }
    for (int i = 0; i < m->submaps; i++) {
        vb_read(b, 8);
        m->floor[i] = (uint8_t)vb_read(b, 8);
        m->residue[i] = (uint8_t)vb_read(b, 8);
        if (m->floor[i] >= nfloors || m->residue[i] >= nresidues) return 0;
    }
    return !b->eop;
}

/* ============================================================================
 * THE OGG PAGES OF THE STREAM, AND ITS PACKETS
 * ============================================================================ */

typedef struct {
    size_t off;          /* of the page header */
    size_t body;         /* of its data */
    int nseg;
    int continued;       /* begins with the rest of a packet from the page before */
    int last;            /* ends the stream: its granule may cut the end short */
    int64_t granule;     /* samples decoded at the end of the last packet ending here; -1 none */
} OggPage;

/* Where the packet reader is: a segment of a page, and the data it starts at */
typedef struct { int pg, seg; size_t data; } OggPos;

/* ============================================================================
 * THE DECODER
 * ============================================================================ */

struct VorbisDec {
    const uint8_t *buf;
    size_t size;
    OggPage *pages;
    int npages;
    int channels, rate, bs[2];
    int nbooks, nfloors, nresidues, nmappings, nmodes;
    Codebook *books;
    Floor *floors;
    Residue *residues;
    Mapping *mappings;
    Mode modes[64];
    OggPos audio_start;          /* the first audio packet */
    int audio_page;
    /* packets */
    OggPos at;
    uint8_t *pkt;
    size_t pkt_len, pkt_cap;
    int pkt_page;                /* the page the last packet ended on */
    /* the windows' rising halves for both block sizes, and IMDCT tables */
    float *slope[2];
    float *twiddle[2], *fft_tw[2];
    int *bitrev[2];
    /* per channel */
    float *spec[MAX_CH], *curve[MAX_CH], *prev[MAX_CH], *block;
    float *work;
    int prev_n;                  /* size of the last block, 0 before the first */
    int fy[MAX_CH][65];          /* floor 1 points / floor 0 coefficients of this packet */
    int amp[MAX_CH];
    float coef[MAX_CH][256];
    /* decoded sound waiting to be read: 24-bit, the front pair, from sample out_pos */
    int32_t *out;
    int out_len, out_cap;
    long out_pos, next_pos, total;
    int out_ch, ch_left, ch_right;
    uint8_t *comments;           /* the comment header, without "\3vorbis" */
    uint8_t *cls;                /* residue classifications, MAX_CH x 32768 */
};

static int page_index(VorbisDec *v) {
    uint32_t serial = 0;
    int cap = 0, have_serial = 0;
    size_t pos = 0;
    while (pos + 27 <= v->size) {
        const uint8_t *p = v->buf + pos;
        if (memcmp(p, "OggS", 4) || p[4] != 0) {
            /* resynchronise on the next capture pattern */
            const uint8_t *next = (const uint8_t *)memmem(p + 1, v->size - pos - 1, "OggS", 4);
            if (!next) break;
            pos = (size_t)(next - v->buf);
            continue;
        }
        int nseg = p[26];
        if (pos + 27 + (size_t)nseg > v->size) break;
        size_t body = 0;
        for (int i = 0; i < nseg; i++) body += p[27 + i];
        if (pos + 27 + nseg + body > v->size) break;
        uint32_t s = le32(p + 14);
        if (!have_serial) { serial = s; have_serial = 1; }
        if (s == serial) {
            if (v->npages == cap) {
                cap = cap ? cap * 2 : 256;
                OggPage *grown = (OggPage *)realloc(v->pages, sizeof(OggPage) * (size_t)cap);
                if (!grown) return 0;
                v->pages = grown;
            }
            OggPage *pg = &v->pages[v->npages++];
            pg->off = pos;
            pg->body = pos + 27 + (size_t)nseg;
            pg->nseg = nseg;
            pg->continued = p[5] & 1;
            pg->last = (p[5] & 4) != 0;
            pg->granule = (int64_t)((uint64_t)le32(p + 6) | (uint64_t)le32(p + 10) << 32);
            if (p[5] & 4) {   /* end of stream: what follows belongs to another */
                pos += 27 + (size_t)nseg + body;
                break;
            }
        }
        pos += 27 + (size_t)nseg + body;
    }
    if (v->npages) v->pages[v->npages - 1].last = 1;
    return v->npages > 0;
}

static int pkt_append(VorbisDec *v, const uint8_t *d, size_t n) {
    if (n == 0) return 1;   /* a 0 lacing value: nothing to add, and v->pkt may not be there yet */
    if (n > (16u << 20) || v->pkt_len > (16u << 20) - n) return 0;
    if (v->pkt_len + n > v->pkt_cap) {
        size_t cap = (v->pkt_len + n) * 2 + 4096;
        uint8_t *grown = (uint8_t *)realloc(v->pkt, cap);
        if (!grown) return 0;
        v->pkt = grown;
        v->pkt_cap = cap;
    }
    memcpy(v->pkt + v->pkt_len, d, n);
    v->pkt_len += n;
    return 1;
}

/* The next whole packet into v->pkt; 0 at the end of the stream */
static int next_packet(VorbisDec *v, OggPos *at) {
    v->pkt_len = 0;
    int partial = 0;
    while (at->pg < v->npages) {
        const OggPage *pg = &v->pages[at->pg];
        if (at->seg >= pg->nseg) {
            at->pg++;
            at->seg = 0;
            if (at->pg < v->npages) {
                at->data = v->pages[at->pg].body;
                /* a packet left unfinished, and the next page does not carry it on: lost */
                if (partial && !v->pages[at->pg].continued) { v->pkt_len = 0; partial = 0; }
            }
            continue;
        }
        int lace = v->buf[pg->off + 27 + at->seg];
        if (!pkt_append(v, v->buf + at->data, (size_t)lace)) return 0;
        at->data += (size_t)lace;
        at->seg++;
        partial = 1;
        if (lace < 255) {
            v->pkt_page = at->pg;
            return 1;
        }
    }
    return 0;
}

/* A reader at the first packet that begins on page pg */
static OggPos pos_at_page(VorbisDec *v, int pg) {
    OggPos at = { pg, 0, v->pages[pg].body };
    if (v->pages[pg].continued) {
        /* step over the end of a packet begun earlier; it may run over whole pages */
        while (at.pg < v->npages) {
            const OggPage *p = &v->pages[at.pg];
            while (at.seg < p->nseg) {
                int lace = v->buf[p->off + 27 + at.seg++];
                at.data += (size_t)lace;
                if (lace < 255) return at;
            }
            if (++at.pg >= v->npages) break;
            at.seg = 0;
            at.data = v->pages[at.pg].body;
            if (!v->pages[at.pg].continued) return at;
        }
    }
    return at;
}

/* The block size of an audio packet, from its mode number; 0 if it is not one */
static int packet_blocksize(const VorbisDec *v) {
    VBits b = { v->pkt, v->pkt_len, 0, 0 };
    if (vb_read(&b, 1) != 0) return 0;
    int mode = (int)vb_read(&b, ilog((uint32_t)v->nmodes - 1));
    if (b.eop || mode >= v->nmodes) return 0;
    return v->bs[v->modes[mode].blockflag];
}

/* ============================================================================
 * THE IMDCT: a DCT-IV of n/2 points through a complex FFT of n/8, then unfolded
 * ============================================================================ */

static int mdct_init(VorbisDec *v, int k) {
    int n = v->bs[k], m = n / 2, h = m / 2;   /* DCT-IV of m points via an FFT of h */
    v->twiddle[k] = (float *)malloc(sizeof(float) * (size_t)h * 4);
    v->fft_tw[k] = (float *)malloc(sizeof(float) * (size_t)h);
    v->bitrev[k] = (int *)malloc(sizeof(int) * (size_t)h);
    v->slope[k] = (float *)malloc(sizeof(float) * (size_t)m);
    if (!v->twiddle[k] || !v->fft_tw[k] || !v->bitrev[k] || !v->slope[k]) return 0;
    for (int i = 0; i < h; i++) {
        double pre = -M_PI * (i + 0.25) / m, post = -M_PI * i / m;
        v->twiddle[k][i * 4 + 0] = (float)cos(pre);
        v->twiddle[k][i * 4 + 1] = (float)sin(pre);
        v->twiddle[k][i * 4 + 2] = (float)cos(post);
        v->twiddle[k][i * 4 + 3] = (float)sin(post);
    }
    for (int i = 0; i < h / 2; i++) {
        v->fft_tw[k][i * 2] = (float)cos(-2.0 * M_PI * i / h);
        v->fft_tw[k][i * 2 + 1] = (float)sin(-2.0 * M_PI * i / h);
    }
    int bits = ilog((uint32_t)h) - 1;
    for (int i = 0; i < h; i++) {
        int r = 0;
        for (int b = 0; b < bits; b++) if (i & (1 << b)) r |= 1 << (bits - 1 - b);
        v->bitrev[k][i] = r;
    }
    /* the window's rise over m points: sin(pi/2 sin^2((i + 1/2) / m * pi/2)) */
    for (int i = 0; i < m; i++) {
        double s = sin((i + 0.5) / m * M_PI / 2);
        v->slope[k][i] = (float)sin(M_PI / 2 * s * s);
    }
    return 1;
}

/* In place: the n/2 spectral lines in x become n time samples in out */
static void imdct(VorbisDec *v, int k, const float *x, float *out) {
    int n = v->bs[k], m = n / 2, h = m / 2;
    float *z = v->work;   /* h complex values */
    const float *tw = v->twiddle[k];
    for (int i = 0; i < h; i++) {
        float re = x[2 * i], im = x[m - 1 - 2 * i];
        int j = v->bitrev[k][i];
        z[j * 2] = re * tw[i * 4] - im * tw[i * 4 + 1];
        z[j * 2 + 1] = re * tw[i * 4 + 1] + im * tw[i * 4];
    }
    for (int len = 2; len <= h; len <<= 1) {
        int step = h / len;
        for (int s = 0; s < h; s += len)
            for (int j = 0; j < len / 2; j++) {
                float wr = v->fft_tw[k][j * step * 2], wi = v->fft_tw[k][j * step * 2 + 1];
                float *a = &z[(s + j) * 2], *b = &z[(s + j + len / 2) * 2];
                float tr = b[0] * wr - b[1] * wi, ti = b[0] * wi + b[1] * wr;
                b[0] = a[0] - tr; b[1] = a[1] - ti;
                a[0] += tr; a[1] += ti;
            }
    }
    /* the DCT-IV u: u[2i] = Re, u[m - 1 - 2i] = -Im, after the post-twiddle */
    float *u = z + 2 * h;
    for (int i = 0; i < h; i++) {
        float re = z[i * 2] * tw[i * 4 + 2] - z[i * 2 + 1] * tw[i * 4 + 3];
        float im = z[i * 2] * tw[i * 4 + 3] + z[i * 2 + 1] * tw[i * 4 + 2];
        u[2 * i] = re;
        u[m - 1 - 2 * i] = -im;
    }
    /* unfold the m points into n */
    for (int i = 0; i < m / 2; i++) out[i] = u[m / 2 + i];
    for (int i = m / 2; i < 3 * m / 2; i++) out[i] = -u[3 * m / 2 - 1 - i];
    for (int i = 3 * m / 2; i < 2 * m; i++) out[i] = -u[i - 3 * m / 2];
}

/* ============================================================================
 * FLOORS
 * ============================================================================ */

static float g_floor1_db[256];
static pthread_once_t g_floor1_once = PTHREAD_ONCE_INIT;

static void floor1_db_init(void) {
    /* 256 steps from 1.0649863e-07 to 1, evenly in dB, as the specification's table */
    for (int i = 0; i < 256; i++) g_floor1_db[i] = (float)(1.0649863e-07 * exp(i * (log(1.0 / 1.0649863e-07) / 255.0)));
}

static const float *floor1_db(void) {
    pthread_once(&g_floor1_once, floor1_db_init);
    return g_floor1_db;
}

/* Read channel ch's floor; 0 when it is unused (the channel is silent) */
static int floor_decode(VorbisDec *v, const Floor *f, VBits *b, int ch) {
    if (f->type == 0) {
        int amp = (int)vb_read(b, f->amp_bits);
        if (amp == 0 || b->eop) return 0;
        int book = (int)vb_read(b, ilog((uint32_t)f->nbooks));
        if (book >= f->nbooks) return 0;
        const Codebook *c = &v->books[f->books[book]];
        int n = 0;
        float last = 0.0f;
        while (n < f->order) {
            const float *vec = book_vector(c, b);
            if (!vec) return 0;
            for (int i = 0; i < c->dims && n < f->order && n < 256; i++) v->coef[ch][n++] = vec[i] + last;
            last = v->coef[ch][n - 1];
        }
        v->amp[ch] = amp;
        return 1;
    }
    if (!vb_read(b, 1)) return 0;
    static const int RANGE[4] = { 256, 128, 86, 64 };
    int range = RANGE[f->mult - 1], bits = ilog((uint32_t)range - 1);
    int *y = v->fy[ch];
    y[0] = (int)vb_read(b, bits);
    y[1] = (int)vb_read(b, bits);
    int off = 2;
    for (int i = 0; i < f->partitions; i++) {
        int cls = f->pclass[i], cdim = f->cdim[cls], cbits = f->csub[cls], csub = (1 << cbits) - 1, cval = 0;
        if (cbits) {
            cval = book_decode(&v->books[f->cmaster[cls]], b);
            if (cval < 0) return 0;
        }
        for (int j = 0; j < cdim; j++) {
            int book = f->subbook[cls][cval & csub];
            cval >>= cbits;
            y[off + j] = 0;
            if (book >= 0) {
                int val = book_decode(&v->books[book], b);
                if (val < 0) return 0;
                y[off + j] = val;
            }
        }
        off += cdim;
    }
    return !b->eop;
}

static int render_point(int x0, int y0, int x1, int y1, int x) {
    int64_t dy = (int64_t)y1 - y0, adx = (int64_t)x1 - x0;
    if (adx <= 0) return y0;
    int64_t ady = dy < 0 ? -dy : dy;
    int64_t off = ady * ((int64_t)x - x0) / adx;
    return (int)(dy < 0 ? y0 - off : y0 + off);
}

static void render_line(int x0, int y0, int x1, int y1, float *out, int n) {
    const float *db = floor1_db();
    int dy = y1 - y0, adx = x1 - x0, ady = abs(dy), base = dy / adx, sy = (dy < 0) ? base - 1 : base + 1;
    int x = x0, y = y0, err = 0;
    ady -= abs(base) * adx;
    if (x < n) out[x] *= db[y & 255];
    for (x = x0 + 1; x < x1 && x < n; x++) {
        err += ady;
        if (err >= adx) { err -= adx; y += sy; }
        else y += base;
        out[x] *= db[y & 255];
    }
}

/* Multiply the n spectral lines in out by channel ch's floor curve */
static void floor_apply(VorbisDec *v, const Floor *f, int ch, float *out, int n) {
    if (f->type == 0) {
        /* LSP: the curve's value at each line, mapped onto the Bark scale */
        double bark_nyq = 13.1 * atan(0.00074 * (f->rate / 2.0)) + 2.24 * atan(0.0000000185 * (f->rate / 2.0) * (f->rate / 2.0)) + 0.0001 * (f->rate / 2.0);
        double max_amp = (double)((1ULL << f->amp_bits) - 1);
        float *coscoef = v->curve[ch];
        for (int j = 0; j < f->order; j++) coscoef[j] = 2.0f * cosf(v->coef[ch][j]);
        for (int i = 0; i < n; ) {
            double freq = (double)f->rate * i / (2.0 * n);
            double bark = 13.1 * atan(0.00074 * freq) + 2.24 * atan(0.0000000185 * freq * freq) + 0.0001 * freq;
            int map = (int)floor(bark * f->bark_size / bark_nyq);
            if (map > f->bark_size - 1) map = f->bark_size - 1;
            double w = M_PI * map / f->bark_size, cw = 2.0 * cos(w), p = 0.5, q = 0.5;
            for (int j = 0; j + 1 < f->order; j += 2) {
                q *= coscoef[j] - cw;
                p *= coscoef[j + 1] - cw;
            }
            if (f->order & 1) {
                q *= coscoef[f->order - 1] - cw;
                p *= p * (4.0 - cw * cw);
                q *= q;
            } else {
                p *= p * (2.0 - cw);
                q *= q * (2.0 + cw);
            }
            double pq = p + q;
            double val = (pq > 0.0 && isfinite(pq))
                ? exp(0.11512925 * (v->amp[ch] * f->amp_offset / (max_amp * sqrt(pq)) - f->amp_offset))
                : 0.0;
            if (!isfinite(val)) val = 0.0;
            /* the same value for every line with this Bark position */
            do { out[i++] *= (float)val; } while (i < n && (int)floor((13.1 * atan(0.00074 * ((double)f->rate * i / (2.0 * n))) + 2.24 * atan(0.0000000185 * ((double)f->rate * i / (2.0 * n)) * ((double)f->rate * i / (2.0 * n))) + 0.0001 * ((double)f->rate * i / (2.0 * n))) * f->bark_size / bark_nyq) == map);
        }
        return;
    }
    static const int RANGE[4] = { 256, 128, 86, 64 };
    int range = RANGE[f->mult - 1];
    int *y = v->fy[ch], fy[65], step2[65];
    fy[0] = y[0];
    fy[1] = y[1];
    step2[0] = step2[1] = 1;
    for (int i = 2; i < f->values; i++) {
        int lo = f->low[i], hi = f->high[i];
        int pred = render_point(f->x[lo], fy[lo], f->x[hi], fy[hi], f->x[i]);
        int val = y[i], highroom = range - pred, lowroom = pred;
        int room = (highroom < lowroom ? highroom : lowroom) * 2;
        if (val) {
            step2[lo] = step2[hi] = step2[i] = 1;
            if (val >= room) fy[i] = (highroom > lowroom) ? val - lowroom + pred : pred - val + highroom - 1;
            else fy[i] = (val & 1) ? pred - (val + 1) / 2 : pred + val / 2;
            if (fy[i] < 0) fy[i] = 0;
            else if (fy[i] >= range) fy[i] = range - 1;
        } else {
            step2[i] = 0;
            fy[i] = pred;
        }
    }
    int lx = 0, ly = fy[f->sorted[0]] * f->mult, hx = 0, hy = ly;
    for (int k = 1; k < f->values; k++) {
        int i = f->sorted[k];
        if (!step2[i]) continue;
        hy = fy[i] * f->mult;
        hx = f->x[i];
        if (hx > lx) render_line(lx, ly, hx, hy, out, n);
        lx = hx;
        ly = hy;
    }
    if (hx < n) {
        const float *db = floor1_db();
        for (int x = hx; x < n; x++) out[x] *= db[hy & 255];
    }
}

/* ============================================================================
 * RESIDUES
 * ============================================================================ */

static void residue_decode(VorbisDec *v, const Residue *r, VBits *b, float **vecs, int nch,
                           const int *skip, int n) {
    const Codebook *cb = &v->books[r->classbook];
    int type = r->type, total = n;
    float *inter = NULL;
    if (type == 2) {
        int any = 0;
        for (int c = 0; c < nch; c++) any |= !skip[c];
        if (!any) return;
        total = n * nch;
        inter = v->block;   /* n * nch floats of scratch */
        memset(inter, 0, sizeof(float) * (size_t)total);
    }
    int begin = r->begin < total ? r->begin : total, end = r->end < total ? r->end : total;
    int parts = (end - begin) / r->psize, per_word = cb->dims, chans = (type == 2) ? 1 : nch;
    if (parts <= 0 || per_word <= 0) goto done;
    if (parts > 32768) parts = 32768;
    uint8_t (*cls)[32768] = (uint8_t (*)[32768])v->cls;
    for (int pass = 0; pass < 8; pass++) {
        for (int p = 0; p < parts; ) {
            if (pass == 0)
                for (int c = 0; c < chans; c++) {
                    if (type != 2 && skip[c]) continue;
                    int word = book_decode(cb, b);
                    if (word < 0) goto done;
                    for (int i = per_word - 1; i >= 0; i--) {
                        if (p + i < parts) cls[c][p + i] = (uint8_t)(word % r->nclass);
                        word /= r->nclass;
                    }
                }
            for (int i = 0; i < per_word && p < parts; i++, p++)
                for (int c = 0; c < chans; c++) {
                    if (type != 2 && skip[c]) continue;
                    int book = r->books[cls[c][p]][pass];
                    if (book < 0) continue;
                    const Codebook *vb = &v->books[book];
                    float *out = (type == 2) ? inter : vecs[c];
                    int off = begin + p * r->psize;
                    if (type == 0) {
                        int step = r->psize / vb->dims;
                        for (int j = 0; j < step; j++) {
                            const float *vec = book_vector(vb, b);
                            if (!vec) goto done;
                            for (int d = 0; d < vb->dims; d++) out[off + j + d * step] += vec[d];
                        }
                    } else {
                        for (int j = 0; j < r->psize; ) {
                            const float *vec = book_vector(vb, b);
                            if (!vec) goto done;
                            for (int d = 0; d < vb->dims && j < r->psize; d++, j++) out[off + j] += vec[d];
                        }
                    }
                }
        }
    }
done:
    if (type == 2)
        for (int i = 0; i < n; i++)
            for (int c = 0; c < nch; c++) vecs[c][i] = inter[i * nch + c];
}

/* ============================================================================
 * A PACKET OF SOUND
 * ============================================================================ */

static void out_put(VorbisDec *v, long pos, const float *left, const float *right, int count) {
    if (v->out_len + count > v->out_cap) {
        int cap = (v->out_len + count) * 2;
        int32_t *grown = (int32_t *)realloc(v->out, sizeof(int32_t) * (size_t)cap * v->out_ch);
        if (!grown) return;
        v->out = grown;
        v->out_cap = cap;
    }
    for (int i = 0; i < count; i++) {
        long p = pos + i;
        if (p < 0 || p >= v->total) continue;
        if (v->out_len == 0) v->out_pos = p;
        for (int c = 0; c < v->out_ch; c++) {
            float x = (c ? right : left)[i] * 8388608.0f;
            v->out[(size_t)v->out_len * v->out_ch + c] = (x >= 8388607.0f) ? 8388607 : (x > -8388608.0f) ? (int32_t)lrintf(x) : -8388608;
        }
        v->out_len++;
    }
}

/* Decode v->pkt and add the sound it completes to the output */
static void decode_packet(VorbisDec *v) {
    VBits b = { v->pkt, v->pkt_len, 0, 0 };
    if (vb_read(&b, 1) != 0) return;
    int mode_no = (int)vb_read(&b, ilog((uint32_t)v->nmodes - 1));
    if (b.eop || mode_no >= v->nmodes) return;
    const Mode *mode = &v->modes[mode_no];
    const Mapping *map = &v->mappings[mode->mapping];
    int big = mode->blockflag, n = v->bs[big], half = n / 2, prev_long = 1, next_long = 1;
    if (big) {
        prev_long = (int)vb_read(&b, 1);
        next_long = (int)vb_read(&b, 1);
    }
    int used[MAX_CH], skip[MAX_CH];
    for (int c = 0; c < v->channels; c++) {
        const Floor *f = &v->floors[map->floor[map->mux[c]]];
        used[c] = !b.eop && floor_decode(v, f, &b, c);
        skip[c] = !used[c];
        memset(v->spec[c], 0, sizeof(float) * (size_t)half);
    }
    for (int i = 0; i < map->coupling; i++)
        if (!skip[map->mag[i]] || !skip[map->ang[i]]) skip[map->mag[i]] = skip[map->ang[i]] = 0;
    for (int s = 0; s < map->submaps; s++) {
        float *vecs[MAX_CH];
        int sk[MAX_CH], nch = 0;
        for (int c = 0; c < v->channels; c++)
            if (map->mux[c] == s) { vecs[nch] = v->spec[c]; sk[nch++] = skip[c]; }
        residue_decode(v, &v->residues[map->residue[s]], &b, vecs, nch, sk, half);
    }
    for (int i = map->coupling - 1; i >= 0; i--) {
        float *mag = v->spec[map->mag[i]], *ang = v->spec[map->ang[i]];
        for (int j = 0; j < half; j++) {
            float m = mag[j], a = ang[j], nm, na;
            if (m > 0) { if (a > 0) { nm = m; na = m - a; } else { na = m; nm = m + a; } }
            else       { if (a > 0) { nm = m; na = m + a; } else { na = m; nm = m - a; } }
            mag[j] = nm;
            ang[j] = na;
        }
    }
    /* The window: its slopes short where a neighbour is short */
    int ls = big && !prev_long ? n / 4 - v->bs[0] / 4 : 0, ln = big && !prev_long ? v->bs[0] / 2 : half;
    int rs = big && !next_long ? 3 * n / 4 - v->bs[0] / 4 : half, rn = big && !next_long ? v->bs[0] / 2 : half;
    const float *lslope = v->slope[ln == half ? big : 0], *rslope = v->slope[rn == half ? big : 0];
    int p = v->prev_n, d = 3 * p / 4 - n / 4, count = p ? p / 4 + n / 4 : 0;
    float *cur = v->block, outs[2][4096];
    if (count > 0) {
        int lim = count < 4096 ? count : 4096;
        memset(outs[0], 0, sizeof(float) * (size_t)lim);
        memset(outs[1], 0, sizeof(float) * (size_t)lim);
    }
    /* Vorbis channel layouts (3..8 ch) downmixed to stereo per ITU-R BS.775 */
    float norm = 1.0f;
    if (v->channels == 3 || v->channels == 5 || v->channels == 6) norm = 1.0f + 0.70710678f + (v->channels >= 5 ? 0.70710678f : 0.0f);
    else if (v->channels == 4) norm = 1.0f + 0.70710678f;
    else if (v->channels >= 7) norm = 1.0f + 3.0f * 0.70710678f;
    for (int c = 0; c < v->channels; c++) {
        if (!used[c]) memset(v->spec[c], 0, sizeof(float) * (size_t)half);
        else floor_apply(v, &v->floors[map->floor[map->mux[c]]], c, v->spec[c], half);
        imdct(v, big, v->spec[c], cur);
        for (int i = 0; i < n; i++) {
            float w = (i < ls) ? 0.0f : (i < ls + ln) ? lslope[i - ls] : (i < rs) ? 1.0f :
                      (i < rs + rn) ? rslope[rn - 1 - (i - rs)] : 0.0f;
            cur[i] *= w;
        }
        /* from the last block's centre to this one's: the two overlapped */
        float gl = 0.0f, gr = 0.0f;
        if (v->channels == 1) { gl = 1.0f; }
        else if (v->channels == 2) { gl = (c == 0) ? 1.0f : 0.0f; gr = (c == 1) ? 1.0f : 0.0f; }
        else if (v->channels == 3) { gl = (c == 0) ? 1.0f : (c == 1) ? 0.70710678f : 0.0f; gr = (c == 2) ? 1.0f : (c == 1) ? 0.70710678f : 0.0f; }
        else if (v->channels == 4) { gl = (c == 0) ? 1.0f : (c == 2) ? 0.70710678f : 0.0f; gr = (c == 1) ? 1.0f : (c == 3) ? 0.70710678f : 0.0f; }
        else if (v->channels == 5 || v->channels == 6) {
            if (c == 0) gl = 1.0f;
            else if (c == 1) gl = gr = 0.70710678f;
            else if (c == 2) gr = 1.0f;
            else if (c == 3) gl = 0.70710678f;
            else if (c == 4) gr = 0.70710678f;
        } else { /* 7 / 8 ch: L C R SL SR RL RR [LFE] */
            if (c == 0) gl = 1.0f;
            else if (c == 1) gl = gr = 0.70710678f;
            else if (c == 2) gr = 1.0f;
            else if (c == 3 || c == 5) gl = 0.70710678f;
            else if (c == 4 || c == 6) gr = 0.70710678f;
        }
        gl /= norm; gr /= norm;
        if (gl != 0.0f || gr != 0.0f) {
            for (int i = 0; i < count && i < 4096; i++) {
                int x = p / 2 + i;
                float s = (x < p ? v->prev[c][x - p / 2] : 0.0f) + (x - d >= 0 && x - d < n ? cur[x - d] : 0.0f);
                if (gl != 0.0f) outs[0][i] += s * gl;
                if (gr != 0.0f) outs[1][i] += s * gr;
            }
        }
        memcpy(v->prev[c], cur + half, sizeof(float) * (size_t)half);
    }
    v->prev_n = n;
    if (count) out_put(v, v->next_pos, outs[0], outs[1], count);
    v->next_pos += count;
}

/* ============================================================================
 * OPENING, SEEKING AND READING
 * ============================================================================ */

/* Start decoding at the first packet that begins on page pg, and work out the
 * position of the first sample that will come out, from the first later page
 * that ends a packet: its granule, less the samples of the packets up to it */
static void restart(VorbisDec *v, int pg) {
    for (;;) {
        v->at = (pg <= v->audio_page) ? v->audio_start : pos_at_page(v, pg);
        v->prev_n = 0;
        v->out_len = 0;
        v->next_pos = 0;
        OggPos scan = v->at;
        long count = 0;
        int prev = 0, anchor = -1;
        while (next_packet(v, &scan)) {
            int n = packet_blocksize(v);
            if (n) {
                if (prev) count += prev / 4 + n / 4;
                prev = n;
            }
            /* Was it the last packet to end on its page? Then the page's granule is where it ends */
            const OggPage *p = &v->pages[v->pkt_page];
            int last_here = 1;
            for (int s = scan.seg; s < p->nseg; s++)
                if (v->buf[p->off + 27 + s] < 255) { last_here = 0; break; }
            if (last_here && p->granule >= 0 && prev) { anchor = v->pkt_page; break; }
        }
        /* The stream's last page says where the end is cut, not where the start is:
         * at the start of the stream the first sample is 0; elsewhere, go back a page */
        if (anchor >= 0 && !v->pages[anchor].last) {
            v->next_pos = (long)v->pages[anchor].granule - count;
            return;
        }
        if (pg <= v->audio_page) return;
        pg--;
    }
}

int vorbis_read(VorbisDec *v, long first, int n, int32_t *out) {
    if (first < 0 || first >= v->total) return 0;
    if (first + n > v->total) n = (int)(v->total - first);
    long have_end = v->out_len ? v->out_pos + v->out_len : v->next_pos;
    if ((v->out_len && first < v->out_pos) || (!v->out_len && first < v->next_pos) || first > have_end + 2L * v->bs[1]) {
        /* not just ahead of what is decoded: start again from a page before it */
        int lo = v->audio_page, hi = v->npages - 1;
        while (lo < hi) {
            int mid = (lo + hi + 1) / 2;
            int64_t g = v->pages[mid].granule;
            for (int k = mid; g < 0 && k > lo; k--) g = v->pages[k - 1].granule;
            if (g >= 0 && g <= first - v->bs[1]) lo = mid; else hi = mid - 1;
        }
        restart(v, lo);
    }
    /* Drop what came before first, then decode until first + n is there */
    if (v->out_len && first > v->out_pos) {
        long drop = first - v->out_pos;
        if (drop > v->out_len) drop = v->out_len;
        memmove(v->out, v->out + (size_t)drop * v->out_ch, sizeof(int32_t) * (size_t)(v->out_len - drop) * v->out_ch);
        v->out_len -= (int)drop;
        v->out_pos += drop;
    }
    while ((v->out_len == 0 ? v->next_pos : v->out_pos + v->out_len) < first + n) {
        if (!next_packet(v, &v->at)) break;
        decode_packet(v);
        if (v->out_len && first > v->out_pos) {
            long drop = first - v->out_pos;
            if (drop > v->out_len) drop = v->out_len;
            memmove(v->out, v->out + (size_t)drop * v->out_ch, sizeof(int32_t) * (size_t)(v->out_len - drop) * v->out_ch);
            v->out_len -= (int)drop;
            v->out_pos += drop;
        }
    }
    int got = 0;
    if (v->out_len && v->out_pos >= first && v->out_pos < first + n) {
        int lead = (int)(v->out_pos - first);
        if (lead > 0) memset(out, 0, sizeof(int32_t) * (size_t)lead * v->out_ch);
        int avail = n - lead;
        int copy = v->out_len < avail ? v->out_len : avail;
        memcpy(out + (size_t)lead * v->out_ch, v->out, sizeof(int32_t) * (size_t)copy * v->out_ch);
        got = lead + copy;
    }
    if (got < n) memset(out + (size_t)got * v->out_ch, 0, sizeof(int32_t) * (size_t)(n - got) * v->out_ch);
    return n;
}

void vorbis_close(VorbisDec *v) {
    if (!v) return;
    for (int i = 0; i < v->nbooks; i++) book_free(&v->books[i]);
    free(v->books);
    free(v->floors);
    free(v->residues);
    free(v->mappings);
    free(v->pages);
    free(v->pkt);
    for (int k = 0; k < 2; k++) { free(v->slope[k]); free(v->twiddle[k]); free(v->fft_tw[k]); free(v->bitrev[k]); }
    for (int c = 0; c < MAX_CH; c++) { free(v->spec[c]); free(v->curve[c]); free(v->prev[c]); }
    free(v->block);
    free(v->work);
    free(v->out);
    free(v->comments);
    free(v->cls);
    free(v);
}

static int read_setup(VorbisDec *v) {
    VBits b = { v->pkt, v->pkt_len, 0, 0 };
    if (v->pkt_len < 7 || v->pkt[0] != 5 || memcmp(v->pkt + 1, "vorbis", 6)) return 0;
    b.bit = 56;
    v->nbooks = (int)vb_read(&b, 8) + 1;
    v->books = (Codebook *)calloc((size_t)v->nbooks, sizeof(Codebook));
    if (!v->books) return 0;
    for (int i = 0; i < v->nbooks; i++) {
        if (!book_read(&v->books[i], &b)) { v->nbooks = i + 1; return 0; }
    }
    int times = (int)vb_read(&b, 6) + 1;
    for (int i = 0; i < times; i++) if (vb_read(&b, 16) != 0) return 0;
    v->nfloors = (int)vb_read(&b, 6) + 1;
    v->floors = (Floor *)calloc((size_t)v->nfloors, sizeof(Floor));
    if (!v->floors) return 0;
    for (int i = 0; i < v->nfloors; i++) if (!floor_read(&v->floors[i], &b, v->nbooks, v->books)) return 0;
    v->nresidues = (int)vb_read(&b, 6) + 1;
    v->residues = (Residue *)calloc((size_t)v->nresidues, sizeof(Residue));
    if (!v->residues) return 0;
    for (int i = 0; i < v->nresidues; i++) if (!residue_read(&v->residues[i], &b, v->nbooks, v->books)) return 0;
    v->nmappings = (int)vb_read(&b, 6) + 1;
    v->mappings = (Mapping *)calloc((size_t)v->nmappings, sizeof(Mapping));
    if (!v->mappings) return 0;
    for (int i = 0; i < v->nmappings; i++)
        if (!mapping_read(&v->mappings[i], &b, v->channels, v->nfloors, v->nresidues)) return 0;
    v->nmodes = (int)vb_read(&b, 6) + 1;
    for (int i = 0; i < v->nmodes; i++) {
        v->modes[i].blockflag = (int)vb_read(&b, 1);
        if (vb_read(&b, 16) != 0 || vb_read(&b, 16) != 0) return 0;
        v->modes[i].mapping = (int)vb_read(&b, 8);
        if (v->modes[i].mapping >= v->nmappings) return 0;
    }
    return !b.eop && vb_read(&b, 1) == 1;
}

VorbisDec *vorbis_open(const uint8_t *buf, size_t size, int *rate, int *channels, long *total_samples,
                       const uint8_t **comments, size_t *comments_len) {
    if (size < 58 || memcmp(buf, "OggS", 4)) return NULL;
    VorbisDec *v = (VorbisDec *)calloc(1, sizeof(VorbisDec));
    if (!v) return NULL;
    v->buf = buf;
    v->size = size;
    v->audio_start.pg = -1;
    if (!page_index(v)) goto fail;

    /* Identification: channels, rate, the two block sizes */
    OggPos at = { 0, 0, v->pages[0].body };
    if (!next_packet(v, &at) || v->pkt_len < 30 || v->pkt[0] != 1 || memcmp(v->pkt + 1, "vorbis", 6)) goto fail;
    const uint8_t *id = v->pkt;
    v->channels = id[11];
    v->rate = (int)le32(id + 12);
    v->bs[0] = 1 << (id[28] & 15);
    v->bs[1] = 1 << (id[28] >> 4);
    if (le32(id + 7) != 0 || v->channels < 1 || v->channels > MAX_CH || v->rate < 1000 || v->rate > 768000 ||
        v->bs[0] < 64 || v->bs[1] > 8192 || v->bs[0] > v->bs[1] || !(id[29] & 1)) goto fail;

    /* Comments: handed back as they are */
    if (!next_packet(v, &at) || v->pkt_len < 7 || v->pkt[0] != 3 || memcmp(v->pkt + 1, "vorbis", 6)) goto fail;
    v->comments = (uint8_t *)malloc(v->pkt_len - 7 + 16);
    if (!v->comments) goto fail;
    memcpy(v->comments, v->pkt + 7, v->pkt_len - 7);
    memset(v->comments + v->pkt_len - 7, 0, 16);
    *comments = v->comments;
    *comments_len = v->pkt_len - 7;
    if (!next_packet(v, &at) || !read_setup(v)) goto fail;
    v->audio_start = at;
    v->audio_page = at.pg < v->npages ? at.pg : v->npages - 1;

    for (int k = 0; k < 2; k++) if (!mdct_init(v, k)) goto fail;
    v->block = (float *)malloc(sizeof(float) * (size_t)v->bs[1] * (v->channels > 2 ? v->channels : 2));
    v->work = (float *)malloc(sizeof(float) * (size_t)v->bs[1] * 2);
    v->cls = (uint8_t *)malloc((size_t)MAX_CH * 32768);
    if (!v->block || !v->work || !v->cls) goto fail;
    for (int c = 0; c < v->channels; c++) {
        v->spec[c] = (float *)calloc((size_t)v->bs[1] / 2, sizeof(float));
        v->curve[c] = (float *)calloc(256, sizeof(float));
        v->prev[c] = (float *)calloc((size_t)v->bs[1] / 2, sizeof(float));
        if (!v->spec[c] || !v->curve[c] || !v->prev[c]) goto fail;
    }
    /* Which channels are the front pair (Vorbis orders 3, 5 and more as L C R ...) */
    v->out_ch = v->channels > 1 ? 2 : 1;
    v->ch_left = 0;
    v->ch_right = (v->channels == 3 || v->channels >= 5) ? 2 : 1;

    /* The length: the last granule position */
    for (int i = v->npages - 1; i >= 0; i--)
        if (v->pages[i].granule >= 0) { v->total = (long)v->pages[i].granule; break; }
    if (v->total <= 0) goto fail;
    restart(v, v->audio_page);
    *rate = v->rate;
    *channels = v->channels;
    *total_samples = v->total;
    return v;
fail:
    vorbis_close(v);
    return NULL;
}

int vorbis_probe(const uint8_t *buf, size_t size, int *rate, long *total_samples,
                 uint8_t **comments, size_t *comments_len) {
    if (comments) *comments = NULL;
    if (comments_len) *comments_len = 0;
    if (size < 58 || memcmp(buf, "OggS", 4) || buf[4] != 0) return 0;

    uint32_t serial = le32(buf + 14);
    size_t pos = 0;
    uint8_t *pkt = NULL;
    size_t pkt_len = 0, pkt_cap = 0;
    int got_id = 0, got_comm = 0, sr = 0;

    /* Walk only the opening pages until we have the identification and comment packets */
    while (pos + 27 <= size && (!got_id || !got_comm)) {
        const uint8_t *p = buf + pos;
        if (memcmp(p, "OggS", 4) || p[4] != 0) break;
        int nseg = p[26];
        if (pos + 27 + (size_t)nseg > size) break;
        size_t body_len = 0;
        for (int i = 0; i < nseg; i++) body_len += p[27 + i];
        size_t body_off = pos + 27 + (size_t)nseg;
        if (body_off + body_len > size) break;
        if (le32(p + 14) == serial) {
            if (!(p[5] & 1)) pkt_len = 0;
            size_t data = body_off;
            for (int i = 0; i < nseg && (!got_id || !got_comm); i++) {
                int lace = p[27 + i];
                if (lace > 0) {
                    if (pkt_len + (size_t)lace > pkt_cap) {
                        size_t ncap = (pkt_len + (size_t)lace) * 2 + 256;
                        if (ncap > (16u << 20)) { free(pkt); return 0; }
                        uint8_t *grown = (uint8_t *)realloc(pkt, ncap);
                        if (!grown) { free(pkt); return 0; }
                        pkt = grown;
                        pkt_cap = ncap;
                    }
                    memcpy(pkt + pkt_len, buf + data, (size_t)lace);
                    pkt_len += (size_t)lace;
                    data += (size_t)lace;
                }
                if (lace < 255) {
                    if (!got_id) {
                        int ch = (pkt_len >= 30) ? pkt[11] : 0;
                        sr = (pkt_len >= 30) ? (int)le32(pkt + 12) : 0;
                        int bs0 = (pkt_len >= 30) ? (1 << (pkt[28] & 15)) : 0;
                        int bs1 = (pkt_len >= 30) ? (1 << (pkt[28] >> 4)) : 0;
                        if (pkt_len < 30 || pkt[0] != 1 || memcmp(pkt + 1, "vorbis", 6) || le32(pkt + 7) != 0 ||
                            ch < 1 || ch > MAX_CH || sr < 1000 || sr > 768000 ||
                            bs0 < 64 || bs1 > 8192 || bs0 > bs1 || !(pkt[29] & 1)) {
                            free(pkt);
                            return 0;
                        }
                        got_id = 1;
                    } else if (!got_comm) {
                        if (pkt_len < 7 || pkt[0] != 3 || memcmp(pkt + 1, "vorbis", 6)) {
                            free(pkt);
                            return 0;
                        }
                        if (comments && comments_len) {
                            *comments = (uint8_t *)malloc(pkt_len - 7 + 1);
                            if (*comments) {
                                memcpy(*comments, pkt + 7, pkt_len - 7);
                                (*comments)[pkt_len - 7] = 0;
                                *comments_len = pkt_len - 7;
                            }
                        }
                        got_comm = 1;
                    }
                    pkt_len = 0;
                }
            }
        }
        if (p[5] & 4) break;
        pos = body_off + body_len;
    }
    free(pkt);
    if (!got_id || !got_comm) {
        if (comments) { free(*comments); *comments = NULL; }
        if (comments_len) *comments_len = 0;
        return 0;
    }

    /* Scan backwards from EOF (bounded to the last 128 KB) for the last valid Ogg page with a granule */
    long total = 0;
    size_t scan_end = size - 27;
    size_t scan_min = (scan_end > (128u << 10)) ? scan_end - (128u << 10) : 0;
    for (size_t p = scan_end + 1; p > scan_min; ) {
        p--;
        if (buf[p] != 'O' || buf[p + 1] != 'g' || buf[p + 2] != 'g' || buf[p + 3] != 'S' || buf[p + 4] != 0) continue;
        if (le32(buf + p + 14) != serial) continue;
        int nseg = buf[p + 26];
        if (p + 27 + (size_t)nseg > size) continue;
        size_t body_len = 0;
        for (int i = 0; i < nseg; i++) body_len += buf[p + 27 + i];
        if (p + 27 + (size_t)nseg + body_len > size) continue;
        int64_t g = (int64_t)((uint64_t)le32(buf + p + 6) | ((uint64_t)le32(buf + p + 10) << 32));
        if (g > 0) { total = (long)g; break; }
    }
    if (total <= 0) {
        if (comments) { free(*comments); *comments = NULL; }
        if (comments_len) *comments_len = 0;
        return 0;
    }
    *rate = sr;
    *total_samples = total;
    return 1;
}
