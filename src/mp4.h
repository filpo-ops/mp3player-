/* MP4 files (.m4a, .m4b): the boxes, and where the packets of the sound track are */
#ifndef MP4_H
#define MP4_H

#include "common.h"
#include "tags.h"

#define MP4_4CC(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))
#define MP4_ALAC MP4_4CC('a', 'l', 'a', 'c')
#define MP4_AAC MP4_4CC('m', 'p', '4', 'a')

/* One packet: its bytes in the file, and the time it starts at */
typedef struct {
    size_t offset;
    uint64_t first;
    uint32_t len;
} Mp4Packet;

/* Times are in units of 1 / scale seconds, which nearly always are samples */
typedef struct Mp4 {
    const uint8_t *buf;
    size_t size;
    uint32_t codec;              /* one of these */
    const uint8_t *config;       /* what the decoder is set up with: an ALACSpecificConfig or AudioSpecificConfig */
    size_t config_len;
    uint32_t scale;
    Mp4Packet *packets;
    int n;
    uint64_t total;              /* the length of all packets */
    uint64_t start, len;         /* the part that is to be heard */
    const uint8_t *ilst;         /* the tags */
    size_t ilst_len;
} Mp4;

/* Does the file start like an MP4? */
int mp4_is(const uint8_t *buf, size_t size);
/* The first sound track of the file in buf, which must outlive it, in a codec listed
 * above; NULL when there is none. Of a file cut short, the packets that are there. */
Mp4 *mp4_open(const uint8_t *buf, size_t size);
/* The tags into x, the cover as a pointer into the file; and the lyrics, newly allocated,
 * into *lyrics unless that is NULL */
void mp4_tags(const Mp4 *m, ExtraTags *x, char **lyrics);
/* Count the times in samples from here on: rate of them in a second, frame in a packet */
void mp4_in_samples(Mp4 *m, int rate, int frame);
/* The packet that time at falls in, looking from packet near on when that is before it */
int mp4_find(const Mp4 *m, uint64_t at, int near);
void mp4_close(Mp4 *m);

#endif
