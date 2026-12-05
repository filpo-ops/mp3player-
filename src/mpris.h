/* Desktop media control: MPRIS over a raw D-Bus socket, for media keys and the desktop's media widget */
#ifndef MPRIS_H
#define MPRIS_H

#include "common.h"

/* The session bus connection, and what the desktop was last told */
typedef struct {
    int fd;
    uint32_t serial;
    uint8_t in[262144];
    size_t in_len, skip;
    uint32_t got_reply_serial, got_reply_value; /* for the handshake's method calls */
    int last_paused, last_volume, last_repeat, last_shuffle, last_n, last_speed;
    unsigned last_track;
    int synced;
} Bus;

extern Bus g_bus;
/* mpris:artUrl of the current track */
extern char g_mpris_art[1200];
/* What the desktop asked for, for the main loop: raise the window, seek to a time (s),
 * open a file */
extern int g_mpris_raise;
extern double g_seek_to;
extern char g_open_uri_path[1024];

void bus_close(void);
void file_url(const char *path, char *out, size_t max);
void bus_poll(void);
void mpris_init(void);
void mpris_sync(void);
void mpris_seeked(void);

#endif
