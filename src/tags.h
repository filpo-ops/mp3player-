/* Tags: ID3v2 frames, and the text helpers that turn tag bytes into ASCII and UTF-8 */
#ifndef TAGS_H
#define TAGS_H

#include "common.h"

/* Tags as written, in UTF-8, for the window and the desktop, and
 * where the embedded cover picture is */
typedef struct {
    char title[256], artist[256], album[256], album_artist[256];
    char year[16];
    char genre[128];             /* several are joined with "; " */
    int track_no, track_total, disc_no, disc_total;   /* 0: not known */
    float replay_gain, replay_peak;
    int has_replay_gain, has_replay_peak;
    float album_gain, album_peak;
    int has_album_gain, has_album_peak;
    const uint8_t *art;
    size_t art_len;
    int art_front;   /* the picture is marked as the front cover */
    /* the first lyrics frames, plain (USLT) and synced (SYLT), as found */
    const uint8_t *uslt, *sylt;
    size_t uslt_len, sylt_len;
    /* owned copies when de-unsynchronised frames cannot borrow from the file buffer */
    uint8_t *owned_art, *owned_uslt, *owned_sylt;
} ExtraTags;

void tags_free(ExtraTags *x);

/* Metadata passed into audio encoders (UTF-8; empty/NULL fields are omitted) */
typedef struct {
    const char *title, *artist, *album, *album_artist, *year, *genre;
    int track_no, track_total, disc_no, disc_total;   /* 0: left out */
    int has_replay_gain, has_replay_peak;
    float replay_gain, replay_peak;
    int has_album_gain, has_album_peak;
    float album_gain, album_peak;
    const char *lyrics;
    const uint8_t *art;
    size_t art_len;
} WriterMeta;

uint32_t id3_size(const uint8_t *p, int syncsafe);
void text_utf8(const uint8_t *p, size_t len, char *out, size_t out_max);
void utf8_copy(const uint8_t *p, size_t len, char *out, size_t out_max);
/* The same as one line of text: line breaks and other control characters become spaces */
void utf8_line(const uint8_t *p, size_t len, char *out, size_t out_max);
/* "3" or "3/12" (up to 15 bytes of it): the number, and the total when there is one */
void tag_number(const char *s, int *no, int *total);
/* A ReplayGain field ("replaygain_track_gain" and the like, in any case; len bytes) and its
 * value ("-6.50 dB") into x; 0 when name is none of them */
int tag_replay_gain(ExtraTags *x, const char *name, size_t len, const char *value);
/* Add a genre to those in out, unless it is there already or does not fit */
void genre_add(char *out, size_t out_max, const char *genre);
/* The genre ID3v1 has this number for, or "" */
const char *genre_number(int v);
int utf8_ok(const char *s);
int latin1_utf8(const char *in, char *out, size_t max);
size_t parse_id3v2(const uint8_t *data, size_t size, char *artist, size_t artist_max, char *title, size_t title_max, ExtraTags *x);
int parse_id3v1(const uint8_t *data, size_t size, char *artist, size_t artist_max, char *title, size_t title_max, ExtraTags *x);
/* The lyrics in the tag's frames as UTF-8 text, newly allocated: SYLT as LRC (its
 * times in frames are counted at sample_rate), else USLT; NULL when there are none */
char *id3_lyrics(const ExtraTags *x, int sample_rate);

#endif
