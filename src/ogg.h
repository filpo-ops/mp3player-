/* Shared Ogg container (RFC 3533) page indexer, packet reassembler, and fast probe.
 * Used by both Ogg Vorbis (vorbis.c) and Ogg Opus (opus.c). */
#ifndef OGG_H
#define OGG_H

#include "common.h"

typedef struct {
    size_t off;          /* byte offset of the page header */
    size_t body;         /* byte offset of the page payload */
    int nseg;            /* number of lacing segments */
    int continued;       /* begins with the continuation of a packet from the previous page */
    int last;            /* ends the logical bitstream */
    int64_t granule;     /* granule position at the end of the last packet ending here; -1 none */
} OggPage;

/* Position of a packet reader inside an OggStream */
typedef struct {
    int pg, seg;
    size_t data;
} OggPos;

typedef struct {
    const uint8_t *buf;
    size_t size;
    OggPage *pages;
    int npages;
    uint8_t *pkt;
    size_t pkt_len, pkt_cap;
    int pkt_page;        /* page index where the last returned packet ended */
} OggStream;

/* Index all pages of the first logical bitstream in buf[0..size). Returns 1 on success. */
int ogg_stream_init(OggStream *s, const uint8_t *buf, size_t size);

void ogg_stream_free(OggStream *s);

/* Read the next complete packet into s->pkt (length s->pkt_len, ending on s->pkt_page).
 * Returns 1 if a packet was read, 0 at end of stream or on allocation error. */
int ogg_next_packet(OggStream *s, OggPos *at);

/* Position of the first packet that begins on page pg. */
OggPos ogg_pos_at_page(const OggStream *s, int pg);

/* Returns 1 if no further packet ends on s->pkt_page after position `after_pkt`. */
int ogg_is_last_pkt_on_page(const OggStream *s, const OggPos *after_pkt);

/* Binary search for the highest page in [audio_page, npages-1] whose granule <= target. */
int ogg_find_page_for_granule(const OggStream *s, int audio_page, int64_t target);

/* Lightweight probe: extract the first two complete packets of the first logical Ogg
 * bitstream without indexing all pages. Caller frees *pkt0 and *pkt1. Returns 1 on success. */
int ogg_probe_headers(const uint8_t *buf, size_t size, uint32_t *out_serial,
                      uint8_t **pkt0, size_t *pkt0_len,
                      uint8_t **pkt1, size_t *pkt1_len);

/* Scan backwards from EOF (bounded to the last 128 KB) for the last valid Ogg page
 * belonging to `serial` with a positive granule position. Returns -1 if none found. */
int64_t ogg_probe_last_granule(const uint8_t *buf, size_t size, uint32_t serial);

#endif
