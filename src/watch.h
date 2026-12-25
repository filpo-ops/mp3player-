/* New music in the list's folders joins the list by itself: watching them through inotify */
#ifndef WATCH_H
#define WATCH_H

#include "common.h"

/* Readable when something happened in a folder; -1 when nothing is watched */
int watch_fd(void);
/* Milliseconds until watch_poll() has something to do even without that; -1 for never */
int watch_timeout(void);
/* Take note of what happened, and once it has been quiet for a moment bring the list up
 * to date. Returns how many tracks it added. It reads folders, so the playback lock must
 * not be held; the list changes on this thread only. */
int watch_poll(void);
void watch_close(void);

/* How long it must be quiet, and how long at most to wait for that, in seconds */
extern double g_watch_settle, g_watch_patience;

#endif
