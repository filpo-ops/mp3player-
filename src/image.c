/* Picture decoders for cover art: JPEG (baseline and progressive) and PNG (inflate, every color type, Adam7), to 8-bit RGB */
#include "image.h"
#include "gui.h"

#define IMG_MAX_PIXELS (16u * 1024u * 1024u)
#define IMG_MAX_WORK   (64u * 1024u * 1024u)

/* ---- JPEG: baseline and progressive, Huffman coded, 8 bits per sample ---- */

typedef struct { uint8_t count[17], sym[256]; int maxcode[18], mincode[17], valptr[17], present; } JHuff;

typedef struct {
    int id, h, v, tq, td, ta, dc;
    int bw, bh;         /* size in blocks, padded out to whole MCUs */
    int16_t *coef;      /* bw * bh * 64 coefficients, natural order */
} JComp;

typedef struct {
    const uint8_t *p;
    size_t len, pos;
    uint32_t acc;
    int nacc, marker;   /* marker: entropy data ran into a marker (or the end) */
    uint16_t qt[4][64];
    JHuff dc[4], ac[4];
    JComp c[4];
    int nc, w, h, hmax, vmax, progressive, adobe, restart, eobrun;
} Jpeg;

static const uint8_t JPEG_ZIGZAG[64] = {
     0,  1,  8, 16,  9,  2,  3, 10, 17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63
};

static int jbit(Jpeg *j) {
    if (j->nacc == 0) {
        int byte = 0;
        if (!j->marker) {
            if (j->pos >= j->len) j->marker = 1;
            else {
                byte = j->p[j->pos++];
                if (byte == 0xFF) {
                    int next = (j->pos < j->len) ? j->p[j->pos] : 0xD9;
                    if (next == 0) j->pos++;            /* a stuffed FF */
                    else { j->pos--; j->marker = 1; byte = 0; }
                }
            }
        }
        j->acc = (uint32_t)byte;
        j->nacc = 8;
    }
    return (int)((j->acc >> --j->nacc) & 1);
}

static int jbits(Jpeg *j, int n) {
    int v = 0;
    while (n-- > 0) v = (v << 1) | jbit(j);
    return v;
}

/* n bits read as a signed value, the way JPEG stores magnitudes */
static int jextend(Jpeg *j, int n) {
    if (n == 0) return 0;
    int v = jbits(j, n);
    return (v < (1 << (n - 1))) ? v - (1 << n) + 1 : v;
}

static int jhuff(Jpeg *j, const JHuff *h) {
    int code = 0;
    for (int len = 1; len <= 16; len++) {
        code = (code << 1) | jbit(j);
        if (h->count[len] && code <= h->maxcode[len] && code >= h->mincode[len])
            return h->sym[h->valptr[len] + code - h->mincode[len]];
    }
    return 0;
}

static int jpeg_dht(Jpeg *j, const uint8_t *d, size_t n) {
    while (n >= 17) {
        int cls = d[0] >> 4, id = d[0] & 15, total = 0;
        if (cls > 1 || id > 3) return 0;
        JHuff *h = cls ? &j->ac[id] : &j->dc[id];
        memset(h, 0, sizeof(*h));
        for (int i = 1; i <= 16; i++) { h->count[i] = d[i]; total += d[i]; }
        if (total > 256 || n < (size_t)17 + total) return 0;
        memcpy(h->sym, d + 17, (size_t)total);
        int code = 0, k = 0;
        for (int i = 1; i <= 16; i++) {
            h->valptr[i] = k;
            h->mincode[i] = code;
            code += h->count[i];
            k += h->count[i];
            h->maxcode[i] = code - 1;
            code <<= 1;
        }
        h->present = 1;
        d += 17 + total;
        n -= (size_t)17 + total;
    }
    return 1;
}

static int jpeg_dqt(Jpeg *j, const uint8_t *d, size_t n) {
    while (n >= 1) {
        int wide = d[0] >> 4, id = d[0] & 15;
        size_t need = 1 + (wide ? 128 : 64);
        if (id > 3 || wide > 1 || n < need) return 0;
        for (int i = 0; i < 64; i++)
            j->qt[id][JPEG_ZIGZAG[i]] = wide ? (uint16_t)be16(d + 1 + i * 2) : d[1 + i];
        d += need;
        n -= need;
    }
    return 1;
}

static int jpeg_sof(Jpeg *j, const uint8_t *d, size_t n) {
    if (n < 6 || d[0] != 8) return 0;
    j->h = (int)be16(d + 1);
    j->w = (int)be16(d + 3);
    j->nc = d[5];
    if (j->w < 1 || j->h < 1 || (j->nc != 1 && j->nc != 3 && j->nc != 4) || n < (size_t)6 + j->nc * 3) return 0;
    if ((uint64_t)j->w * (uint64_t)j->h > IMG_MAX_PIXELS) return 0;
    j->hmax = j->vmax = 1;
    for (int i = 0; i < j->nc; i++) {
        JComp *c = &j->c[i];
        c->id = d[6 + i * 3];
        c->h = d[7 + i * 3] >> 4;
        c->v = d[7 + i * 3] & 15;
        c->tq = d[8 + i * 3] & 3;
        if (c->h < 1 || c->h > 4 || c->v < 1 || c->v > 4) return 0;
        if (c->h > j->hmax) j->hmax = c->h;
        if (c->v > j->vmax) j->vmax = c->v;
    }
    int mw = (j->w + 8 * j->hmax - 1) / (8 * j->hmax), mh = (j->h + 8 * j->vmax - 1) / (8 * j->vmax);
    uint64_t work_bytes = (uint64_t)j->w * (uint64_t)j->h * 3;
    for (int i = 0; i < j->nc; i++) {
        uint64_t blocks = (uint64_t)(mw * j->c[i].h) * (uint64_t)(mh * j->c[i].v);
        work_bytes += blocks * 64 * (sizeof(int16_t) + sizeof(uint8_t));
    }
    if (work_bytes > IMG_MAX_WORK) return 0;
    for (int i = 0; i < j->nc; i++) {
        JComp *c = &j->c[i];
        free(c->coef);
        c->bw = mw * c->h;
        c->bh = mh * c->v;
        c->coef = (int16_t *)calloc((size_t)c->bw * c->bh, 64 * sizeof(int16_t));
        if (!c->coef) return 0;
    }
    return 1;
}

/* Corrupt data must not run the DC predictor out of range */
static int jpeg_clamp_dc(int v) {
    return (v < -32768) ? -32768 : (v > 32767) ? 32767 : v;
}

static void jpeg_block_base(Jpeg *j, JComp *c, int16_t *b) {
    int t = jhuff(j, &j->dc[c->td]);
    c->dc = jpeg_clamp_dc(c->dc + jextend(j, t & 15));
    b[0] = (int16_t)c->dc;
    for (int k = 1; k < 64; k++) {
        int rs = jhuff(j, &j->ac[c->ta]), r = rs >> 4, s = rs & 15;
        if (s == 0) {
            if (r != 15) break;
            k += 15;
            continue;
        }
        k += r;
        if (k > 63) break;
        b[JPEG_ZIGZAG[k]] = (int16_t)jextend(j, s);
    }
}

static void jpeg_block_prog(Jpeg *j, JComp *c, int16_t *b, int ss, int se, int ah, int al) {
    if (ss == 0) {
        if (ah == 0) {
            int t = jhuff(j, &j->dc[c->td]);
            c->dc = jpeg_clamp_dc(c->dc + jextend(j, t & 15));
            b[0] = (int16_t)(c->dc * (1 << al));
        } else if (jbit(j)) {
            b[0] |= (int16_t)(1 << al);
        }
        return;
    }
    const JHuff *ac = &j->ac[c->ta];
    if (ah == 0) {
        if (j->eobrun > 0) { j->eobrun--; return; }
        for (int k = ss; k <= se; k++) {
            int rs = jhuff(j, ac), r = rs >> 4, s = rs & 15;
            if (s == 0) {
                if (r < 15) {
                    j->eobrun = (1 << r) - 1 + (r ? jbits(j, r) : 0);
                    break;
                }
                k += 15;
                continue;
            }
            k += r;
            if (k > 63) break;
            b[JPEG_ZIGZAG[k]] = (int16_t)(jextend(j, s) * (1 << al));
        }
        return;
    }
    /* Refinement: one more bit for coefficients already seen, plus newly nonzero ones */
    int p1 = 1 << al, m1 = -(1 << al), k = ss;
    if (j->eobrun == 0) {
        for (; k <= se; k++) {
            int rs = jhuff(j, ac), r = rs >> 4, s = rs & 15, val = 0;
            if (s == 0) {
                if (r < 15) {
                    j->eobrun = (1 << r) + (r ? jbits(j, r) : 0);
                    break;
                }
            } else {
                val = jbit(j) ? p1 : m1;
            }
            for (; k <= se; k++) {
                int16_t *q = &b[JPEG_ZIGZAG[k]];
                if (*q) {
                    if (jbit(j) && !(*q & p1)) *q = (int16_t)(*q + (*q >= 0 ? p1 : m1));
                } else {
                    if (r == 0) {
                        if (val) *q = (int16_t)val;
                        break;
                    }
                    r--;
                }
            }
        }
    }
    if (j->eobrun > 0) {
        for (; k <= se; k++) {
            int16_t *q = &b[JPEG_ZIGZAG[k]];
            if (*q && jbit(j) && !(*q & p1)) *q = (int16_t)(*q + (*q >= 0 ? p1 : m1));
        }
        j->eobrun--;
    }
}

/* One scan. On a marker at a restart point the decoder resynchronises; a marker
 * anywhere else means the data ended early, and the rest of the scan stays zero. */
static int jpeg_scan(Jpeg *j, const uint8_t *d, size_t n) {
    if (n < 1) return 0;
    int ns = d[0];
    if (ns < 1 || ns > 4 || n < (size_t)4 + ns * 2) return 0;
    JComp *sc[4];
    for (int i = 0; i < ns; i++) {
        sc[i] = NULL;
        for (int k = 0; k < j->nc; k++)
            if (j->c[k].id == d[1 + i * 2]) sc[i] = &j->c[k];
        if (!sc[i]) return 0;
        sc[i]->td = (d[2 + i * 2] >> 4) & 3;
        sc[i]->ta = d[2 + i * 2] & 3;
    }
    int ss = d[1 + ns * 2], se = d[2 + ns * 2], ah = d[3 + ns * 2] >> 4, al = d[3 + ns * 2] & 15;
    if (!j->progressive) { ss = 0; se = 63; ah = al = 0; }
    if (ss > se || se > 63 || al > 13 || (ss > 0 && ns != 1)) return 0;
    for (int i = 0; i < ns; i++) {
        if ((ss == 0 && ah == 0 && !j->dc[sc[i]->td].present) || (se > 0 && !j->ac[sc[i]->ta].present)) return 0;
        sc[i]->dc = 0;
    }
    j->nacc = 0;
    j->marker = 0;
    j->eobrun = 0;
    int mw, mh;
    if (ns == 1) { /* not interleaved: the component's own blocks, without MCU padding */
        JComp *c = sc[0];
        mw = (((j->w * c->h + j->hmax - 1) / j->hmax) + 7) / 8;
        mh = (((j->h * c->v + j->vmax - 1) / j->vmax) + 7) / 8;
    } else {
        mw = (j->w + 8 * j->hmax - 1) / (8 * j->hmax);
        mh = (j->h + 8 * j->vmax - 1) / (8 * j->vmax);
    }
    int until_restart = j->restart;
    for (int my = 0; my < mh; my++) {
        for (int mx = 0; mx < mw; mx++) {
            if (j->marker && !j->restart) return 1;
            for (int i = 0; i < ns; i++) {
                JComp *c = sc[i];
                int hn = (ns == 1) ? 1 : c->h, vn = (ns == 1) ? 1 : c->v;
                for (int v = 0; v < vn; v++) {
                    for (int h = 0; h < hn; h++) {
                        int16_t *b = c->coef + ((size_t)(my * vn + v) * c->bw + (size_t)(mx * hn + h)) * 64;
                        if (j->progressive) jpeg_block_prog(j, c, b, ss, se, ah, al);
                        else                jpeg_block_base(j, c, b);
                    }
                }
            }
            if (j->restart && --until_restart == 0) {
                until_restart = j->restart;
                j->nacc = 0;
                j->marker = 0;
                j->eobrun = 0;
                for (int i = 0; i < ns; i++) sc[i]->dc = 0;
                /* step over the RSTn marker, if that is what comes next */
                size_t q = j->pos;
                while (q + 1 < j->len && !(j->p[q] == 0xFF && j->p[q + 1] != 0 && j->p[q + 1] != 0xFF)) q++;
                if (q + 1 < j->len && j->p[q + 1] >= 0xD0 && j->p[q + 1] <= 0xD7) j->pos = q + 2;
                else { j->pos = q; j->marker = 1; return 1; }
            }
        }
    }
    return 1;
}

uint8_t clamp8(float v) {
    if (!isfinite(v) || v <= 0.0f) return 0;
    if (v >= 255.0f) return 255;
    return (uint8_t)lrintf(v);
}

/* Inverse DCT of one block (the AAN floating point factorization) to 8 x 8 samples */
static void jpeg_idct(const int16_t *b, const uint16_t *qt, uint8_t *out, size_t stride) {
    static const float AAN[8] = { 1.0f, 1.387039845f, 1.306562965f, 1.175875602f, 1.0f, 0.785694958f, 0.541196100f, 0.275899379f };
    float w[64];
    int any = 0;
    for (int i = 1; i < 64; i++) any |= b[i];
    if (!any) {
        uint8_t v = clamp8((float)(b[0] * qt[0]) / 8.0f + 128.0f);
        for (int y = 0; y < 8; y++) memset(out + (size_t)y * stride, v, 8);
        return;
    }
    for (int i = 0; i < 64; i++) w[i] = (float)(b[i] * qt[i]) * AAN[i >> 3] * AAN[i & 7] / 8.0f;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < 8; i++) {
            float *s = pass ? &w[i * 8] : &w[i];
            int st = pass ? 1 : 8;
            float t0 = s[0], t1 = s[2 * st], t2 = s[4 * st], t3 = s[6 * st];
            float t10 = t0 + t2, t11 = t0 - t2, t13 = t1 + t3, t12 = (t1 - t3) * 1.414213562f - t13;
            t0 = t10 + t13; t3 = t10 - t13; t1 = t11 + t12; t2 = t11 - t12;
            float t4 = s[st], t5 = s[3 * st], t6 = s[5 * st], t7 = s[7 * st];
            float z13 = t6 + t5, z10 = t6 - t5, z11 = t4 + t7, z12 = t4 - t7;
            t7 = z11 + z13;
            float t21 = (z11 - z13) * 1.414213562f, z5 = (z10 + z12) * 1.847759065f;
            float t20 = z5 - z12 * 1.082392200f, t22 = z5 - z10 * 2.613125930f;
            t6 = t22 - t7; t5 = t21 - t6; t4 = t20 - t5;
            s[0] = t0 + t7; s[7 * st] = t0 - t7; s[st] = t1 + t6; s[6 * st] = t1 - t6;
            s[2 * st] = t2 + t5; s[5 * st] = t2 - t5; s[3 * st] = t3 + t4; s[4 * st] = t3 - t4;
        }
    }
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) out[(size_t)y * stride + x] = clamp8(w[y * 8 + x] + 128.0f);
}

/* Decode to w * h RGB triples, or NULL */
uint8_t *jpeg_decode(const uint8_t *p, size_t len, int *out_w, int *out_h) {
    Jpeg *j = (Jpeg *)calloc(1, sizeof(Jpeg));
    uint8_t *rgb = NULL, *plane[4] = { NULL, NULL, NULL, NULL };
    if (!j) return NULL;
    j->p = p;
    j->len = len;
    j->adobe = -1;
    size_t pos = 2;
    int have_sof = 0, scans = 0, good = 0;
    if (len < 4 || p[0] != 0xFF || p[1] != 0xD8) goto done;
    while (pos + 2 <= len) {
        if (p[pos] != 0xFF) { pos++; continue; }
        int m = p[pos + 1];
        if (m == 0xFF) { pos++; continue; }
        pos += 2;
        if (m == 0xD9) break;
        if (m == 0 || (m >= 0xD0 && m <= 0xD8) || m == 0x01) continue;
        if (pos + 2 > len) break;
        size_t seg = be16(p + pos);
        if (seg < 2 || seg > len - pos) break;
        const uint8_t *d = p + pos + 2;
        size_t n = seg - 2;
        pos += seg;
        if (m == 0xC0 || m == 0xC1 || m == 0xC2) {
            if (have_sof || !jpeg_sof(j, d, n)) goto done;
            have_sof = 1;
            j->progressive = (m == 0xC2);
        } else if (m == 0xC3 || (m >= 0xC5 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC)) {
            goto done; /* lossless, hierarchical or arithmetic coding */
        } else if (m == 0xC4) {
            if (!jpeg_dht(j, d, n)) goto done;
        } else if (m == 0xDB) {
            if (!jpeg_dqt(j, d, n)) goto done;
        } else if (m == 0xDD) {
            if (n >= 2) j->restart = (int)be16(d);
        } else if (m == 0xEE) {
            if (n >= 12 && !memcmp(d, "Adobe", 5)) j->adobe = d[11];
        } else if (m == 0xDA) {
            j->pos = pos; /* the entropy-coded data follows the scan header */
            if (!have_sof || ++scans > 64 || !jpeg_scan(j, d, n)) goto done;
            pos = j->pos;
        }
    }
    if (!have_sof || !scans) goto done;
    for (int i = 0; i < j->nc; i++) {
        JComp *c = &j->c[i];
        plane[i] = (uint8_t *)malloc((size_t)c->bw * c->bh * 64);
        if (!plane[i]) goto done;
        for (int y = 0; y < c->bh; y++)
            for (int x = 0; x < c->bw; x++)
                jpeg_idct(c->coef + ((size_t)y * c->bw + x) * 64, j->qt[c->tq],
                          plane[i] + (size_t)y * 8 * c->bw * 8 + (size_t)x * 8, (size_t)c->bw * 8);
    }
    rgb = (uint8_t *)malloc((size_t)j->w * j->h * 3);
    if (!rgb) goto done;
    int ycc = (j->nc == 3 && j->adobe != 0) || (j->nc == 4 && j->adobe == 2);
    for (int y = 0; y < j->h; y++) {
        uint8_t *o = rgb + (size_t)y * j->w * 3;
        for (int x = 0; x < j->w; x++, o += 3) {
            float v[4];
            for (int i = 0; i < j->nc; i++) {
                const JComp *c = &j->c[i];
                v[i] = plane[i][(size_t)(y * c->v / j->vmax) * c->bw * 8 + (size_t)(x * c->h / j->hmax)];
            }
            if (j->nc == 1) { o[0] = o[1] = o[2] = (uint8_t)v[0]; continue; }
            float r = v[0], g = v[1], b = v[2];
            if (ycc) {
                float cb = v[1] - 128.0f, cr = v[2] - 128.0f;
                r = v[0] + 1.402f * cr;
                g = v[0] - 0.344136f * cb - 0.714136f * cr;
                b = v[0] + 1.772f * cb;
            }
            if (j->nc == 4) { /* Adobe stores CMYK inverted, so these already read as light */
                float k = v[3] / 255.0f;
                r *= k;
                g *= k;
                b *= k;
            }
            o[0] = clamp8(r); o[1] = clamp8(g); o[2] = clamp8(b);
        }
    }
    *out_w = j->w;
    *out_h = j->h;
    good = 1;
done:
    for (int i = 0; i < 4; i++) { free(plane[i]); free(j->c[i].coef); }
    free(j);
    if (!good) { free(rgb); return NULL; }
    return rgb;
}

/* ---- PNG: inflate, the five filters, every color type, Adam7 ---- */

typedef struct { const uint8_t *in; size_t in_len, in_pos; uint32_t acc; int nacc; uint8_t *out; size_t out_len, out_pos; int fail; } Inflate;
typedef struct { uint16_t count[16], sym[320]; } InfHuff;

static int inf_bits(Inflate *z, int n) {
    uint32_t v = z->acc;
    while (z->nacc < n) {
        if (z->in_pos >= z->in_len) { z->fail = 1; return 0; }
        v |= (uint32_t)z->in[z->in_pos++] << z->nacc;
        z->nacc += 8;
    }
    z->acc = (n >= 32) ? 0 : v >> n;
    z->nacc -= n;
    return (int)(v & ((1u << n) - 1));
}

static int inf_build(InfHuff *h, const uint8_t *lens, int n) {
    int offs[16], left = 1;
    memset(h->count, 0, sizeof(h->count));
    for (int i = 0; i < n; i++) h->count[lens[i]]++;
    for (int i = 1; i < 16; i++) {
        left = left * 2 - h->count[i];
        if (left < 0) return 0;
    }
    offs[1] = 0;
    for (int i = 1; i < 15; i++) offs[i + 1] = offs[i] + h->count[i];
    for (int i = 0; i < n; i++)
        if (lens[i]) h->sym[offs[lens[i]]++] = (uint16_t)i;
    return 1;
}

static int inf_sym(Inflate *z, const InfHuff *h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
        code |= inf_bits(z, 1);
        if (z->fail) return -1;
        int c = h->count[len];
        if (code - c < first) return h->sym[index + (code - first)];
        index += c;
        first = (first + c) * 2;
        code *= 2;
    }
    z->fail = 1;
    return -1;
}

static int inf_codes(Inflate *z, const InfHuff *lit, const InfHuff *dist) {
    static const uint16_t LB[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
    static const uint8_t LE[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
    static const uint16_t DB[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
    static const uint8_t DE[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
    for (;;) {
        int s = inf_sym(z, lit);
        if (s < 0) return 0;
        if (s < 256) {
            if (z->out_pos >= z->out_len) return 0;
            z->out[z->out_pos++] = (uint8_t)s;
        } else if (s == 256) {
            return 1;
        } else {
            s -= 257;
            if (s >= 29) return 0;
            int n = LB[s] + inf_bits(z, LE[s]);
            int ds = inf_sym(z, dist);
            if (ds < 0 || ds >= 30) return 0;
            size_t d = (size_t)DB[ds] + (size_t)inf_bits(z, DE[ds]);
            if (z->fail || d > z->out_pos || (size_t)n > z->out_len - z->out_pos) return 0;
            for (int i = 0; i < n; i++, z->out_pos++) z->out[z->out_pos] = z->out[z->out_pos - d];
        }
    }
}

/* zlib stream into out; returns the bytes written, 0 on failure */
static size_t inflate_zlib(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_len) {
    if (in_len < 2 || (in[0] & 15) != 8 || (in[1] & 32) || (in[0] * 256 + in[1]) % 31) return 0;
    Inflate z = { in, in_len, 2, 0, 0, out, out_len, 0, 0 };
    static const uint8_t ORDER[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
    InfHuff *lit = (InfHuff *)malloc(sizeof(InfHuff)), *dist = (InfHuff *)malloc(sizeof(InfHuff));
    size_t result = 0;
    if (!lit || !dist) goto done;
    for (int last = 0; !last; ) {
        last = inf_bits(&z, 1);
        int type = inf_bits(&z, 2);
        if (z.fail) goto done;
        if (type == 0) {
            z.acc = 0;
            z.nacc = 0;
            if (z.in_pos + 4 > in_len) goto done;
            size_t n = le16(in + z.in_pos);
            z.in_pos += 4;
            if (n > in_len - z.in_pos || n > out_len - z.out_pos) goto done;
            memcpy(out + z.out_pos, in + z.in_pos, n);
            z.in_pos += n;
            z.out_pos += n;
        } else if (type == 1) {
            uint8_t lens[320];
            for (int i = 0; i < 288; i++) lens[i] = (i < 144) ? 8 : (i < 256) ? 9 : (i < 280) ? 7 : 8;
            if (!inf_build(lit, lens, 288)) goto done;
            for (int i = 0; i < 30; i++) lens[i] = 5;
            if (!inf_build(dist, lens, 30) || !inf_codes(&z, lit, dist)) goto done;
        } else if (type == 2) {
            uint8_t lens[320];
            int nlen = inf_bits(&z, 5) + 257, ndist = inf_bits(&z, 5) + 1, ncode = inf_bits(&z, 4) + 4;
            if (z.fail || nlen > 286 || ndist > 30) goto done;
            memset(lens, 0, sizeof(lens));
            for (int i = 0; i < ncode; i++) lens[ORDER[i]] = (uint8_t)inf_bits(&z, 3);
            if (z.fail || !inf_build(lit, lens, 19)) goto done;
            uint8_t all[320];
            for (int i = 0; i < nlen + ndist; ) {
                int s = inf_sym(&z, lit); /* for now, lit holds the code-length code */
                if (s < 0) goto done;
                if (s < 16) { all[i++] = (uint8_t)s; continue; }
                int rep, val = 0;
                if (s == 16) {
                    if (i == 0) goto done;
                    val = all[i - 1];
                    rep = 3 + inf_bits(&z, 2);
                } else {
                    rep = (s == 17) ? 3 + inf_bits(&z, 3) : 11 + inf_bits(&z, 7);
                }
                if (z.fail || i + rep > nlen + ndist) goto done;
                while (rep-- > 0) all[i++] = (uint8_t)val;
            }
            if (!inf_build(dist, all + nlen, ndist) || !inf_build(lit, all, nlen) || !inf_codes(&z, lit, dist)) goto done;
        } else {
            goto done;
        }
    }
    result = z.out_pos;
done:
    free(lit);
    free(dist);
    return result;
}

static uint8_t png_paeth(int a, int b, int c) {
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return (uint8_t)((pa <= pb && pa <= pc) ? a : (pb <= pc) ? b : c);
}

/* Undo the filters of one w x h pass at raw; returns the bytes it used, 0 if bad */
static size_t png_unfilter(uint8_t *raw, size_t avail, int row_bytes, int h, int bpp) {
    size_t need = ((size_t)row_bytes + 1) * h;
    if (need > avail) return 0;
    for (int y = 0; y < h; y++) {
        uint8_t *line = raw + (size_t)y * (row_bytes + 1), *cur = line + 1;
        const uint8_t *up = y ? cur - row_bytes - 1 : NULL;
        int f = line[0];
        for (int x = 0; x < row_bytes; x++) {
            int a = (x >= bpp) ? cur[x - bpp] : 0, b = up ? up[x] : 0, c = (up && x >= bpp) ? up[x - bpp] : 0;
            if (f == 1) cur[x] = (uint8_t)(cur[x] + a);
            else if (f == 2) cur[x] = (uint8_t)(cur[x] + b);
            else if (f == 3) cur[x] = (uint8_t)(cur[x] + (a + b) / 2);
            else if (f == 4) cur[x] = (uint8_t)(cur[x] + png_paeth(a, b, c));
            else if (f != 0) return 0;
        }
    }
    return need;
}

/* Sample k of a row, scaled to 8 bits (palette indices are left as they are) */
static int png_sample(const uint8_t *row, int k, int depth, int indexed) {
    if (depth == 8) return row[k];
    if (depth == 16) return row[k * 2];
    int bits = (row[k * depth / 8] >> (8 - depth - (k * depth) % 8)) & ((1 << depth) - 1);
    return indexed ? bits : bits * 255 / ((1 << depth) - 1);
}

/* Decode to w * h RGB triples over the dark screen color, or NULL */
uint8_t *png_decode(const uint8_t *p, size_t len, int *out_w, int *out_h) {
    static const uint8_t SIG[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
    static const uint8_t PX[7] = { 0, 4, 0, 2, 0, 1, 0 }, PY[7] = { 0, 0, 4, 0, 2, 0, 1 };
    static const uint8_t DX[7] = { 8, 8, 4, 4, 2, 2, 1 }, DY[7] = { 8, 8, 8, 4, 4, 2, 2 };
    if (len < 33 || memcmp(p, SIG, 8)) return NULL;
    int w = 0, h = 0, depth = 0, ctype = 0, interlace = 0, n_pal = 0, n_trns = 0;
    const uint8_t *pal = NULL, *trns = NULL;
    uint8_t *idat = NULL, *raw = NULL, *rgb = NULL;
    size_t idat_len = 0, idat_cap = 0, pos = 8;
    int have_hdr = 0;
    while (pos + 12 <= len) {
        size_t n = be32(p + pos);
        const uint8_t *type = p + pos + 4, *d = p + pos + 8;
        if (n > len - pos - 12) break;
        if (!memcmp(type, "IHDR", 4) && n >= 13) {
            w = (int)be32(d);
            h = (int)be32(d + 4);
            depth = d[8];
            ctype = d[9];
            interlace = d[12];
            have_hdr = 1;
        } else if (!memcmp(type, "PLTE", 4)) {
            pal = d;
            n_pal = (int)(n / 3);
        } else if (!memcmp(type, "tRNS", 4)) {
            trns = d;
            n_trns = (int)n;
        } else if (!memcmp(type, "IDAT", 4)) {
            if (n > (64u << 20) || idat_len > (64u << 20) - n) goto fail;
            if (idat_len + n + 1 > idat_cap) {
                size_t cap = idat_cap ? idat_cap : 4096;
                while (cap < idat_len + n + 1) cap *= 2;
                uint8_t *grown = (uint8_t *)realloc(idat, cap);
                if (!grown) goto fail;
                idat = grown;
                idat_cap = cap;
            }
            memcpy(idat + idat_len, d, n);
            idat_len += n;
        } else if (!memcmp(type, "IEND", 4)) {
            break;
        }
        pos += n + 12;
    }
    int chans = (ctype == 0 || ctype == 3) ? 1 : (ctype == 2) ? 3 : (ctype == 4) ? 2 : (ctype == 6) ? 4 : 0;
    if (!have_hdr || !chans || !idat || interlace > 1 || w < 1 || h < 1 || (uint64_t)w * (uint64_t)h > IMG_MAX_PIXELS) goto fail;
    if (depth != 1 && depth != 2 && depth != 4 && depth != 8 && depth != 16) goto fail;
    if ((ctype == 3 && (depth > 8 || !pal)) || ((ctype == 2 || ctype == 4 || ctype == 6) && depth < 8)) goto fail;
    int bits = chans * depth, bpp = (bits + 7) / 8;
    /* The raw size of all passes */
    uint64_t raw_len64 = 0;
    for (int ps = 0; ps < (interlace ? 7 : 1); ps++) {
        int pw = interlace ? (w - PX[ps] + DX[ps] - 1) / DX[ps] : w, ph = interlace ? (h - PY[ps] + DY[ps] - 1) / DY[ps] : h;
        if (pw > 0 && ph > 0) raw_len64 += (((uint64_t)pw * (uint64_t)bits + 7) / 8 + 1) * (uint64_t)ph;
    }
    if (raw_len64 == 0 || raw_len64 + (uint64_t)w * (uint64_t)h * 3 > IMG_MAX_WORK) goto fail;
    size_t raw_len = (size_t)raw_len64;
    raw = (uint8_t *)malloc(raw_len);
    rgb = (uint8_t *)malloc((size_t)w * h * 3);
    if (!raw || !rgb || inflate_zlib(idat, idat_len, raw, raw_len) != raw_len) goto fail;
    size_t at = 0;
    for (int ps = 0; ps < (interlace ? 7 : 1); ps++) {
        int x0 = interlace ? PX[ps] : 0, y0 = interlace ? PY[ps] : 0, dx = interlace ? DX[ps] : 1, dy = interlace ? DY[ps] : 1;
        int pw = (w - x0 + dx - 1) / dx, ph = (h - y0 + dy - 1) / dy;
        if (pw <= 0 || ph <= 0) continue;
        int row_bytes = (int)(((size_t)pw * bits + 7) / 8);
        size_t used = png_unfilter(raw + at, raw_len - at, row_bytes, ph, bpp);
        if (!used) goto fail;
        for (int y = 0; y < ph; y++) {
            const uint8_t *row = raw + at + (size_t)y * (row_bytes + 1) + 1;
            for (int x = 0; x < pw; x++) {
                int v[4] = { 0, 0, 0, 255 };
                int k = x * chans;
                if (ctype == 3) {
                    int i = png_sample(row, x, depth, 1);
                    if (i < n_pal) { v[0] = pal[i * 3]; v[1] = pal[i * 3 + 1]; v[2] = pal[i * 3 + 2]; }
                    if (trns && i < n_trns) v[3] = trns[i];
                } else if (ctype == 0 || ctype == 4) {
                    v[0] = v[1] = v[2] = png_sample(row, k, depth, 0);
                    if (ctype == 4) v[3] = png_sample(row, k + 1, depth, 0);
                } else {
                    for (int c = 0; c < 3; c++) v[c] = png_sample(row, k + c, depth, 0);
                    if (ctype == 6) v[3] = png_sample(row, k + 3, depth, 0);
                }
                const int BG[3] = { (int)((C_SCREEN >> 16) & 255), (int)((C_SCREEN >> 8) & 255), (int)(C_SCREEN & 255) };
                uint8_t *o = rgb + ((size_t)(y0 + y * dy) * w + (size_t)(x0 + x * dx)) * 3;
                for (int c = 0; c < 3; c++) o[c] = (uint8_t)((v[c] * v[3] + BG[c] * (255 - v[3])) / 255);
            }
        }
        at += used;
    }
    free(idat);
    free(raw);
    *out_w = w;
    *out_h = h;
    return rgb;
fail:
    free(idat);
    free(raw);
    free(rgb);
    return NULL;
}

