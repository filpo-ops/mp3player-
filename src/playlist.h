/* The playlist: its items, shuffle and repeat walks, adding files and folders, and jumping the engine to an item */
#ifndef PLAYLIST_H
#define PLAYLIST_H

#include "common.h"
#include "track.h"

/* A track of a CUE sheet: a stretch of an album's one file */
typedef struct {
    char *sheet;            /* the .cue file it came from */
    int start, end;         /* CD frames (75 a second) into the file; end -1: to its end */
    int number;
    char title[100], performer[64], album[100];
} PlCue;

/* Parsed CUE track entry for standalone tools (e.g. CLI CUE splitting) */
typedef struct {
    char file[1024];        /* resolved audio file path */
    int start, end;         /* CD frames (75 a second); end -1: to EOF */
    int number;
    char title[100], performer[64], album[100];
} CueEntry;

typedef struct {
    char *path;
    PlCue *cue;        /* NULL but for a CUE sheet's track */
    char label[200];   /* the file name, then "ARTIST - TITLE" once the tags are read */
    int secs;          /* -1 until known */
    uint8_t probed;    /* the file has been looked into for tags and length */
    uint8_t bad;       /* it would not load: playback steps over it */
} PlItem;

enum { PL_SORT_ARTIST = 0, PL_SORT_ALBUM, PL_SORT_TITLE, PL_SORT_DURATION, PL_SORT_FILENAME, PL_SORT_COUNT };

/* The list: its items, the playing one, the shuffled order, and the Play Next queue */
typedef struct {
    PlItem *it;
    int n, cap;
    int cur, gap;      /* the playing item; -1 once it was removed, with gap where it stood */
    int *order;        /* shuffle: every index in a random order, walked from pos */
    int order_n, pos;
    int *queue;        /* "Play Next" queue of playlist indices, played ahead of normal/shuffle walk */
    int queue_n, queue_cap;
    int sort_mode;     /* last sort mode applied (0..PL_SORT_COUNT-1) */
    int scroll;
    uint64_t rev;      /* bumped whenever items or their labels change */
} Playlist;

/* The folders the list was made from, and the files in them that it goes without: the
 * tracks taken out of the list, and what the converter wrote. A new file in one of the
 * folders is one that is neither listed nor among these. */
typedef struct { char *path; int deep; } PlFolder;
typedef struct {
    PlFolder *dir;
    int n, cap;
    char **out;
    int out_n, out_cap;
    unsigned rev;      /* bumped whenever a folder comes or goes */
    int unseen;        /* the list is from an earlier run: files may have come since */
} PlFolders;

extern Playlist g_pl;
extern PlFolders g_pl_folders;
extern int g_pl_open;

void pl_clear(void);
int pl_append(const char *path);
int name_order(const char *a, const char *b);
int name_cmp(const char *a, const char *b);
int url_to_path(const char *url, size_t url_len, char *out, size_t max);
void pl_absolute(const char *path, char *out, size_t out_max);
int pl_is_list(const char *path);
void pl_common_dir(char *out, size_t max);
int pl_save_m3u(const char *path);
int pl_add_path(const char *path, int deep, int count_only, int level);
int pl_append_cue(const char *path, const PlCue *cue);
/* What a folder and those in it hold, as adding it would list it, without touching the list.
 * Not while another thread looks at the list. */
int pl_scan(const char *dir, PlItem **out);
void pl_scan_free(PlItem *it, int n);
/* Is path in the folder dir, or, deep, in one of those in it? */
int pl_in_folder(const char *path, const char *dir, int deep);
/* Remember a folder of the list (deep: with those in it); leave a file in one out of it */
void pl_folder(const char *path, int deep);
void pl_leave_out(const char *path);
int pl_left_out(const char *path);
/* A file left out is gone: another of its name would be a new one */
void pl_left_out_gone(const char *path);
/* A file, or a folder, has another name now: the list follows, the playing track too.
 * Returns how many items it was; 0 also when the new name is listed already. Takes the
 * playback lock. */
int pl_renamed(const char *from, const char *to);
/* A listed file was written anew: its tags are read again. 0 when it is not listed. */
int pl_rewritten(const char *path);
/* Add what is new in a folder to the end of the list; returns how many tracks. A shuffle
 * under way goes on, with them somewhere in what is left of it. */
int pl_add_new(const char *dir, int deep);
int cue_parse(const char *cue_path, CueEntry **out_entries, int *out_count);
int pl_load(int i, Track *t, Track *playing);
int pl_shares(int i, const Track *playing);
int pl_item_is(int i, const Track *t);
int pl_find(const char *path);
int pl_walk(int step, int ended, int commit);
void pl_set_cur(int i);
void pl_remove(int i);
int pl_move(int from, int to);
void pl_sort(int mode);
int pl_queue_pos(int idx);
int pl_queue_add(int idx);
void pl_queue_remove(int idx);
int pl_queue_toggle(int idx);
void pl_queue_clear(void);
void pl_set_folder(const char *file);
void pl_show_current(void);
void pl_probe(PlItem *it);
int engine_jump(int idx, int dir);

#endif
