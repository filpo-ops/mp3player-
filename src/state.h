/* What is kept between runs in $XDG_CONFIG_HOME/mp3_player: volume, modes, equalizer, the last track and position, and the list */
#ifndef STATE_H
#define STATE_H

#include "common.h"
#include "track.h"

/* Saved UI geometry & mode preferences restored across runs */
extern int g_win_pos_valid;
extern int g_win_x, g_win_y;
extern int g_saved_bar_mode;

void state_save(const Track *trk, double position);
void pl_load_saved(void);
void state_load(char *file, size_t file_max, double *position, int *item);

/* Per-file resume map for long mixes, podcasts, and audiobooks (>= 10 min) */
#define RESUME_MIN_DURATION 600.0
void state_resume_put(const char *path, double position, double duration);
double state_resume_get(const char *path);

/* A file of the player's: settings and lists in $XDG_CONFIG_HOME/mp3_player, what can be
 * had again in $XDG_CACHE_HOME/mp3_player. The folders are made first when create is set.
 * 0 without a home. */
int config_file(const char *name, char *out, size_t out_max, int create);
int cache_file(const char *name, char *out, size_t out_max, int create);
/* Write path by way of a temporary file, so that it is never half written: the name of
 * that goes to tmp. atomic_finish() closes f and is 1 when all of it is there. */
FILE *atomic_open(const char *path, char *tmp, size_t tmp_max);
int atomic_finish(FILE *f, const char *tmp, const char *path);

#endif
