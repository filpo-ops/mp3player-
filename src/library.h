/* What is known of the music on this computer: every track's tags, kept on disk between
 * runs, and the library, which is all the music in the folders given to it */
#ifndef LIBRARY_H
#define LIBRARY_H

#include "common.h"
#include "playlist.h"

/* The first line of the file of tags. The number goes up when what is read from the music
 * changes, so that all of it is read again. */
#define TAGS_HEAD "mp3_player tags 2"

/* One track: a file, or one of a CUE sheet's stretches of a file. The strings are UTF-8 and
 * never NULL, "" when not known; the numbers are 0 then, and secs is -1. */
typedef struct {
    char *path, *sheet;          /* sheet: the .cue file it comes from, "" for a whole file */
    int start, end;              /* its stretch, as in PlCue; start is -1 for a whole file */
    char *title, *artist, *album, *album_artist;
    int year, track_no, disc_no, secs;
    long long size, mtime;       /* the file as it was when the tags were read; mtime in ns */
    long long added;             /* when it was first seen, in seconds since 1970 */
    int plays;                   /* how often it was heard */
    long long played;            /* and when last, in seconds since 1970 */
    uint8_t liked;               /* a favourite */
    uint8_t here;                /* it is in one of the library's folders */
    uint8_t known;               /* the tags have been read, now or in an earlier run */
    uint8_t gone;                /* the file is not there */
    uint8_t bad;                 /* it is, but cannot be read */
    int by;                      /* whose album it is on: another track's artist, see lib_by() */
    int album_at;                /* and which: g_lib.albums[], -1 while the tags are not known */
    int next;                    /* the next one of the same hash */
} LibTrack;

/* An album: tracks of one album name by one artist */
typedef struct {
    int first;                   /* one of its tracks */
    int year;                    /* the earliest of theirs */
    long long added, mtime;      /* the latest */
} LibAlbum;

typedef struct {
    LibTrack *t;                 /* they keep their places while the player runs */
    int n, cap;
    int *hash, hash_n;           /* by path and start: the first track, or -1 */
    uint64_t rev;                /* bumped whenever a track or a folder changes */
    char **dir;                  /* the library's folders, with all that are in them */
    int dir_n, dir_cap;
    int read_at;                 /* the tracks before this one need no reading */
    LibAlbum *albums;            /* by artist, then year, then name; those without a name last */
    int albums_n;
    uint64_t albums_rev;         /* the rev they are for */
    int sync_due;                /* the folders are to be looked through */
    int first_run;               /* there was no library yet */
    int tags_unsaved, own_unsaved;
} Library;

extern Library g_lib;

/* The track of a file, or with cue of the sheet's track in it; -1 when there is none */
int lib_find(const char *path, const PlCue *cue);
/* The same, with its tags as they are in the file now: that is read only when it is new or
 * has changed. -1 when it is not there or cannot be read. */
int lib_read(const char *path, const PlCue *cue);

/* The library's folders. One that is in another of them adds nothing (0). What is in them
 * shows after the next lib_sync(). */
int lib_folder_add(const char *path);
void lib_folder_remove(int k);
/* Bring the library up to date with its folders: new files, changed ones, those gone. The
 * tracks of a folder that is empty or away for now are only hidden. It reads folders, so
 * the playback lock must not be held; the tags are left to lib_read_next(). */
void lib_sync(void);
/* Are there tracks of the library left to read? Read one; 0 when there was none. */
int lib_pending(void);
int lib_read_next(void);

/* The track of list item i, one that is still to be read if need be; -1 for no item */
int lib_of_item(int i);
int lib_of_track(const Track *trk);
/* Does the library show it? What is in its folders, and favourites and tracks that were
 * played wherever they are, once their tags are read */
int lib_shows(const LibTrack *t);
/* Put the tracks together to albums, when something changed. Then lib_by() is whose album a
 * track is on: its album artist, or the artist of most of the album's tracks in its folder,
 * or "Various Artists"; "" when not known. */
void lib_index(void);
const char *lib_by(const LibTrack *t);
/* The order of two tracks (after lib_index()): by album, disc and track number; then by path */
int lib_order(int a, int b);
/* Make a track a favourite, or one no more; returns which */
int lib_like(int i);
/* The playing track, dur seconds long, is at pos. 1 at the moment it has been heard for
 * half its length or four minutes, whatever was skipped: then it counts as played. Again
 * when it starts over. fresh: it is another track than at the last call. */
int lib_heard(double pos, double dur, int fresh);
void lib_played(int i, long long when);

/* The tags are kept in $XDG_CACHE_HOME/mp3_player/tags, so that a list has its names at
 * once and its files need not be read again, and the folders, favourites and plays in
 * $XDG_CONFIG_HOME/mp3_player/library. Saving does nothing when nothing changed. */
void lib_load(void);
void lib_save(void);
void lib_clear(void);

#endif
