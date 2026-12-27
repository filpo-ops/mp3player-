/* The playlist panel: rows, scroll bar and the search that narrows them */
#ifndef PLPANEL_H
#define PLPANEL_H

#include "common.h"
#include "gui.h"

/* The panel's list area in window coordinates, 10 rows of 14 px */
#define PL_ROWS 10
#define PL_ROW_H 14

extern const GuiRect R_PL_PANEL;
extern const GuiRect R_PL_LIST;
extern const GuiRect R_PL_BAR;
extern const GuiRect R_PL_LIBRARY;
extern const GuiRect R_PL_SORT;
extern const GuiRect R_PL_SAVE;
extern const GuiRect R_PL_ADD;
extern const GuiRect R_PL_CLEAR;
extern const GuiRect R_PL_CLOSE;
/* The search: its text, typing it, and the rows it lets through */
extern char g_pl_filter[64];
extern int g_pl_filtering;
extern int *g_pl_matches;
extern int g_pl_matched_n;
extern int g_pl_sel;
extern int g_pl_drag_row;
extern int g_pl_dragging;

void pl_update_filter(void);
void pl_clamp_scroll(void);
void pl_select_current(void);
void gui_playlist(int cur_sec);

#endif
