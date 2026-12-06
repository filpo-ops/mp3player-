/* Lyrics: LRC files and tags, synced to the second or plain text, and the line being sung */
#ifndef LYRICS_H
#define LYRICS_H

#include "common.h"

typedef struct {
    double t;           /* seconds from the start of the file (synced lyrics only) */
    const char *text;   /* UTF-8, inside the Lyrics' store; "" for a pause */
} LyricLine;

typedef struct {
    int n, synced;
    LyricLine *line;    /* synced: in time order */
    char *store;
    char source[48];    /* where they came from, for the panel */
} Lyrics;

/* Parse len bytes of text: LRC when any line starts with a [mm:ss] time, else plain
 * lines. 0 when there is no text at all. Frees what out held. */
int lyrics_parse(Lyrics *out, const char *text, size_t len);
void lyrics_free(Lyrics *l);
/* Whether text has an LRC time tag at the start of a line */
int lyrics_looks_synced(const char *text, size_t len);
/* The line being sung at sec: the last one whose time has come, -1 before the first */
int lyrics_at(const Lyrics *l, double sec);

#endif
