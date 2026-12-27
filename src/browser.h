/* The built-in file browser: folders and playable files, to open one or add many to the list */
#ifndef BROWSER_H
#define BROWSER_H

#include "common.h"

/* One row: a folder, or a file the player can read */
#define FB_LIST 255   /* the format of a playlist file */
typedef struct {
    char name[128];
    char path[1024];
    uint8_t is_dir;
    uint8_t format;              /* FMT_*, or FB_LIST for a playlist file */
    long size;
} FBEntry;

/* The browser: the folder shown and its rows */
typedef struct {
    int open;
    int purpose; /* 0 = OPEN & PLAY, 1 = ADD TO PLAYLIST, 2 = CHOOSE A FOLDER FOR THE LIBRARY */
    char dir[1024];
    FBEntry *entries;
    int n, cap;
    int scroll;
    int sel;
} FileBrowser;

extern FileBrowser g_fbrowse;

void fb_clamp_scroll(void);
void fbrowse_scan(const char *dir);
void fbrowse_go_parent(void);
void fbrowse_go_home(void);
void fbrowse_activate(int idx);
void fbrowse_all(void);
void fbrowse_init(void);
void gui_file_browser(void);

#endif
