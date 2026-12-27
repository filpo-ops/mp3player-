/* The library panel: artists, their albums, the tracks of these, and other ways to look at the music */
#ifndef LIBPANEL_H
#define LIBPANEL_H

#include "common.h"
#include "gui.h"

enum { LIB_ARTISTS, LIB_ALBUMS, LIB_TRACKS, LIB_LIKED, LIB_TOP, LIB_NEW, LIB_FOLDERS, LIB_VIEWS };
enum { ROW_ARTIST, ROW_ALBUM, ROW_TRACK, ROW_FOLDER };

/* A row stands for n of the tracks shown, from the at-th on; or for folder at */
typedef struct { int kind, at, n; } LibRow;

typedef struct {
    int open;
    int view;                          /* LIB_* */
    int level;                         /* 0: the view, 1: an artist's albums, 2: an album's tracks */
    char artist[256], album[256];      /* those gone into */
    char filter[64];                   /* searching: the tracks with all of its words */
    int typing;                        /* keys go into it */
    int *track;                        /* the tracks shown, in order: indexes into g_lib.t */
    int tracks;
    LibRow *row;
    int n, sel, scroll;
    int stale;                         /* the rows are for another view than this */
    int came_from[2][2];               /* the row and scroll to go back to, by level */
} LibPanel;

extern LibPanel g_libp;

/* Bring the rows up to date with the library and the view */
void libp_update(void);
void libp_clamp_scroll(void);
/* Select a row, and scroll to it */
void libp_select(int i);
void libp_set_view(int view);
/* Go into a row: an artist, an album, or for a track play what is shown from it on */
void libp_enter(int i);
/* Back out of an album or artist; 0 when at the top already */
int libp_back(void);
/* Of all that is shown make the list and play it, or add it to the list */
void libp_play_all(void);
void libp_add_all(void);
/* A row's tracks are to play next */
void libp_play_next(int i);

/* Open or close the panel; opening it has the folders looked through */
void libp_toggle(void);
/* A click in the panel (not the wheel's, nor on the scroll bar), and a key while it is
 * open: 0 when it means nothing there */
int libp_click(int button, int mx, int my);
int libp_key(uint32_t key);
/* playing: the track that is, in g_lib.t, or -1 */
void gui_library(int playing);

extern const GuiRect R_LB_PANEL;
extern const GuiRect R_LB_VIEWS;
extern const GuiRect R_LB_LIST;
extern const GuiRect R_LB_BAR;
extern const GuiRect R_LB_BACK;
extern const GuiRect R_LB_ADD;
extern const GuiRect R_LB_PLAY;
extern const GuiRect R_LB_FOLDER;
extern const GuiRect R_LB_CLOSE;

#endif
