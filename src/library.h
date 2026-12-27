/* What is known of the music on this computer: every track's tags, kept on disk between runs */
#ifndef LIBRARY_H
#define LIBRARY_H

#include "common.h"
#include "playlist.h"

/* One track: a file, or one of a CUE sheet's stretches of a file. The strings are UTF-8 and
 * never NULL, "" when not known; the numbers are 0 then, and secs is -1. */
typedef struct {
    char *path, *sheet;          /* sheet: the .cue file it comes from, "" for a whole file */
    int start, end;              /* its stretch, as in PlCue; start is -1 for a whole file */
    char *title, *artist, *album, *album_artist;
    int year, track_no, disc_no, secs;
    long long size, mtime;       /* the file as it was when the tags were read; mtime in ns */
    long long added;             /* when it was first seen, in seconds since 1970 */
    uint8_t known;               /* the tags have been read, now or in an earlier run */
    uint8_t gone;                /* the file is not there */
    uint8_t bad;                 /* it is, but cannot be read */
    int next;                    /* the next one of the same hash */
} LibTrack;

typedef struct {
    LibTrack *t;                 /* they keep their places while the player runs */
    int n, cap;
    int *hash, hash_n;           /* by path and start: the first track, or -1 */
    uint64_t rev;                /* bumped whenever a track changes */
    int tags_unsaved;
} Library;

extern Library g_lib;

/* The track of a file, or with cue of the sheet's track in it; -1 when there is none */
int lib_find(const char *path, const PlCue *cue);
/* The same, with its tags as they are in the file now: that is read only when it is new or
 * has changed. -1 when it is not there or cannot be read. */
int lib_read(const char *path, const PlCue *cue);

/* The tags are kept in $XDG_CACHE_HOME/mp3_player/tags, so that a list has its names at
 * once and its files need not be read again. Saving does nothing when nothing changed. */
void lib_load(void);
void lib_save(void);
void lib_clear(void);

#endif
