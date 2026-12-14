/* Cover art: the picture embedded in the track or found beside it, redrawn as pixel art in the theme's palette */
#ifndef COVER_H
#define COVER_H

#include "common.h"

#define ART_THUMB 34   /* drawn 2x in the header */
#define ART_BIG   68   /* drawn 2x beside the track details */

/* The cover of the playing track, as pixel art, and as a file for the desktop */
typedef struct {
    int ok, show_big;
    int orig_w, orig_h;                   /* decoded source image dimensions */
    uint64_t hash;                        /* of the image file, to skip one seen just before */
    uint32_t thumb[ART_THUMB * ART_THUMB];
    uint32_t big[ART_BIG * ART_BIG];
    char file[1100];                      /* the image as a file, for the desktop */
    int file_is_temp;
} AlbumArt;

extern AlbumArt g_albumart;

int art_set_image(const uint8_t *data, size_t len);
uint8_t *art_folder_image(const char *track_path, size_t *len, char *found, size_t found_max);

#endif
