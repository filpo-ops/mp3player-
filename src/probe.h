/* A file's tags and length without decoding it, or reading more of it than it takes */
#ifndef PROBE_H
#define PROBE_H

#include "common.h"

/* What a list and the library want to know of a file; text in UTF-8, "" when not known */
typedef struct {
    char title[256], artist[256], album[256], album_artist[256];
    char year[16];
    int track_no, disc_no;   /* 0: not known */
    int secs;                /* -1: not known */
} TagInfo;

/* 0 when the file cannot be read at all; one that is no music has no tags and no length */
int probe_file(const char *path, TagInfo *out);

#endif
