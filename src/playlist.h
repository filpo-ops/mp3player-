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

typedef struct {
    char *path;
    PlCue *cue;        /* NULL but for a CUE sheet's track */
    char label[100];   /* the file name, then "ARTIST - TITLE" once the tags are read */
    int secs;          /* -1 until known */
    uint8_t probed;    /* the file has been looked into for tags and length */
    uint8_t bad;       /* it would not load: playback steps over it */
} PlItem;

/* The list: its items, the playing one, and the shuffled order */
typedef struct {
    PlItem *it;
    int n, cap;
    int cur, gap;      /* the playing item; -1 once it was removed, with gap where it stood */
    int *order;        /* shuffle: every index in a random order, walked from pos */
    int order_n, pos;
    int scroll;
    uint64_t rev;      /* bumped whenever items or their labels change */
} Playlist;

extern Playlist g_pl;
extern int g_pl_open;

void pl_clear(void);
int pl_append(const char *path);
int name_cmp(const char *a0, const char *b0);
int url_to_path(const char *url, size_t url_len, char *out, size_t max);
void pl_absolute(const char *path, char *out, size_t out_max);
int pl_is_list(const char *path);
void pl_common_dir(char *out, size_t max);
int pl_save_m3u(const char *path);
int pl_add_path(const char *path, int deep, int count_only, int level);
int pl_append_cue(const char *path, const PlCue *cue);
int pl_load(int i, Track *t, Track *playing);
int pl_shares(int i, const Track *playing);
int pl_item_is(int i, const Track *t);
int pl_find(const char *path);
int pl_walk(int step, int ended, int commit);
void pl_set_cur(int i);
void pl_remove(int i);
void pl_set_folder(const char *file);
void pl_show_current(void);
void pl_probe(PlItem *it);
int engine_jump(int idx, int dir);

#endif
