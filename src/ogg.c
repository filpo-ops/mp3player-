/* Shared Ogg container (RFC 3533) page indexer, packet reassembler, and fast probe. */
#include "ogg.h"

int ogg_stream_init(OggStream *s, const uint8_t *buf, size_t size) {
    memset(s, 0, sizeof(*s));
    s->buf = buf;
    s->size = size;
    uint32_t serial = 0;
    int cap = 0, have_serial = 0;
    size_t pos = 0;
    while (pos + 27 <= size) {
        const uint8_t *p = buf + pos;
        if (memcmp(p, "OggS", 4) || p[4] != 0) {
            /* resynchronise on the next capture pattern */
            const uint8_t *next = (const uint8_t *)memmem(p + 1, size - pos - 1, "OggS", 4);
            if (!next) break;
            pos = (size_t)(next - buf);
            continue;
        }
        int nseg = p[26];
        if (pos + 27 + (size_t)nseg > size) break;
        size_t body = 0;
        for (int i = 0; i < nseg; i++) body += p[27 + i];
        if (pos + 27 + (size_t)nseg + body > size) break;
        uint32_t ser = le32(p + 14);
        if (!have_serial) { serial = ser; have_serial = 1; }
        if (ser == serial) {
            if (s->npages == cap) {
                cap = cap ? cap * 2 : 256;
                OggPage *grown = (OggPage *)realloc(s->pages, sizeof(OggPage) * (size_t)cap);
                if (!grown) { ogg_stream_free(s); return 0; }
                s->pages = grown;
            }
            OggPage *pg = &s->pages[s->npages++];
            pg->off = pos;
            pg->body = pos + 27 + (size_t)nseg;
            pg->nseg = nseg;
            pg->continued = p[5] & 1;
            pg->last = (p[5] & 4) != 0;
            pg->granule = (int64_t)((uint64_t)le32(p + 6) | ((uint64_t)le32(p + 10) << 32));
            if (p[5] & 4) {   /* end of stream: what follows belongs to another */
                pos += 27 + (size_t)nseg + body;
                break;
            }
        }
        pos += 27 + (size_t)nseg + body;
    }
    if (s->npages) s->pages[s->npages - 1].last = 1;
    return s->npages > 0;
}

void ogg_stream_free(OggStream *s) {
    if (!s) return;
    free(s->pages);
    free(s->pkt);
    memset(s, 0, sizeof(*s));
}

static int ogg_pkt_append(OggStream *s, const uint8_t *d, size_t n) {
    if (n == 0) return 1;
    if (n > (16u << 20) || s->pkt_len > (16u << 20) - n) return 0;
    if (s->pkt_len + n > s->pkt_cap) {
        size_t cap = (s->pkt_len + n) * 2 + 4096;
        uint8_t *grown = (uint8_t *)realloc(s->pkt, cap);
        if (!grown) return 0;
        s->pkt = grown;
        s->pkt_cap = cap;
    }
    memcpy(s->pkt + s->pkt_len, d, n);
    s->pkt_len += n;
    return 1;
}

int ogg_next_packet(OggStream *s, OggPos *at) {
    s->pkt_len = 0;
    int partial = 0;
    while (at->pg < s->npages) {
        const OggPage *pg = &s->pages[at->pg];
        if (at->seg >= pg->nseg) {
            at->pg++;
            at->seg = 0;
            if (at->pg < s->npages) {
                at->data = s->pages[at->pg].body;
                /* a packet left unfinished, and the next page does not carry it on: lost */
                if (partial && !s->pages[at->pg].continued) { s->pkt_len = 0; partial = 0; }
            }
            continue;
        }
        int lace = s->buf[pg->off + 27 + at->seg];
        if (!ogg_pkt_append(s, s->buf + at->data, (size_t)lace)) return 0;
        at->data += (size_t)lace;
        at->seg++;
        partial = 1;
        if (lace < 255) {
            s->pkt_page = at->pg;
            return 1;
        }
    }
    return 0;
}

OggPos ogg_pos_at_page(const OggStream *s, int pg) {
    OggPos at = { pg, 0, s->pages[pg].body };
    if (s->pages[pg].continued) {
        /* step over the end of a packet begun earlier; it may run over whole pages */
        while (at.pg < s->npages) {
            const OggPage *p = &s->pages[at.pg];
            while (at.seg < p->nseg) {
                int lace = s->buf[p->off + 27 + at.seg++];
                at.data += (size_t)lace;
                if (lace < 255) return at;
            }
            if (++at.pg >= s->npages) break;
            at.seg = 0;
            at.data = s->pages[at.pg].body;
            if (!s->pages[at.pg].continued) return at;
        }
    }
    return at;
}

int ogg_is_last_pkt_on_page(const OggStream *s, const OggPos *after_pkt) {
    const OggPage *p = &s->pages[s->pkt_page];
    if (after_pkt->pg != s->pkt_page) return 1;
    for (int seg = after_pkt->seg; seg < p->nseg; seg++)
        if (s->buf[p->off + 27 + seg] < 255) return 0;
    return 1;
}

int ogg_find_page_for_granule(const OggStream *s, int audio_page, int64_t target) {
    int lo = audio_page, hi = s->npages - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        int64_t g = s->pages[mid].granule;
        for (int k = mid; g < 0 && k > lo; k--) g = s->pages[k - 1].granule;
        if (g >= 0 && g <= target) lo = mid; else hi = mid - 1;
    }
    return lo;
}

int ogg_probe_headers(const uint8_t *buf, size_t size, uint32_t *out_serial,
                      uint8_t **pkt0, size_t *pkt0_len,
                      uint8_t **pkt1, size_t *pkt1_len) {
    *pkt0 = NULL; *pkt0_len = 0;
    *pkt1 = NULL; *pkt1_len = 0;
    if (size < 28 || memcmp(buf, "OggS", 4) || buf[4] != 0) return 0;

    uint32_t serial = le32(buf + 14);
    if (out_serial) *out_serial = serial;
    size_t pos = 0;
    uint8_t *pkt = NULL;
    size_t pkt_len = 0, pkt_cap = 0;
    int got = 0;

    while (pos + 27 <= size && got < 2) {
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
            for (int i = 0; i < nseg && got < 2; i++) {
                int lace = p[27 + i];
                if (lace > 0) {
                    if (pkt_len + (size_t)lace > pkt_cap) {
                        size_t ncap = (pkt_len + (size_t)lace) * 2 + 256;
                        if (ncap > (16u << 20)) { free(pkt); goto fail; }
                        uint8_t *grown = (uint8_t *)realloc(pkt, ncap);
                        if (!grown) { free(pkt); goto fail; }
                        pkt = grown;
                        pkt_cap = ncap;
                    }
                    memcpy(pkt + pkt_len, buf + data, (size_t)lace);
                    pkt_len += (size_t)lace;
                    data += (size_t)lace;
                }
                if (lace < 255) {
                    uint8_t *copy = (uint8_t *)malloc(pkt_len + 1);
                    if (!copy) { free(pkt); goto fail; }
                    if (pkt_len) memcpy(copy, pkt, pkt_len);
                    copy[pkt_len] = 0;
                    if (got == 0) { *pkt0 = copy; *pkt0_len = pkt_len; }
                    else          { *pkt1 = copy; *pkt1_len = pkt_len; }
                    got++;
                    pkt_len = 0;
                }
            }
        }
        if (p[5] & 4) break;
        pos = body_off + body_len;
    }
    free(pkt);
    if (got == 2) return 1;
fail:
    free(*pkt0); *pkt0 = NULL; *pkt0_len = 0;
    free(*pkt1); *pkt1 = NULL; *pkt1_len = 0;
    return 0;
}

int64_t ogg_probe_last_granule(const uint8_t *buf, size_t size, uint32_t serial) {
    if (size < 27) return -1;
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
        if (g > 0) return g;
    }
    return -1;
}
