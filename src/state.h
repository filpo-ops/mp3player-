/* What is kept between runs in $XDG_CONFIG_HOME/mp3_player: volume, modes, equalizer, the last track and position, and the list */
#ifndef STATE_H
#define STATE_H

#include "common.h"
#include "track.h"

void state_save(const Track *trk, double position);
void pl_load_saved(void);
void state_load(char *file, size_t file_max, double *position, int *item);

#endif
