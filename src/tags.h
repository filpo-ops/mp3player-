/* Tags: ID3v2 frames, and the text helpers that turn tag bytes into ASCII and UTF-8 */
#ifndef TAGS_H
#define TAGS_H

#include "common.h"

/* Tags as written, in UTF-8, for the desktop (the GUI font only has ASCII), and
 * where the embedded cover picture is */
typedef struct {
    char title[256], artist[256], album[256];
    int track_no;
    float replay_gain;
    int has_replay_gain;
    const uint8_t *art;
    size_t art_len;
    int art_front;   /* the picture is marked as the front cover */
} ExtraTags;

uint32_t id3_size(const uint8_t *p, int syncsafe);
void text_utf8(const uint8_t *p, size_t len, char *out, size_t out_max);
void utf8_copy(const uint8_t *p, size_t len, char *out, size_t out_max);
size_t parse_id3v2(const uint8_t *data, size_t size, char *artist, size_t artist_max, char *title, size_t title_max, ExtraTags *x);

#endif
