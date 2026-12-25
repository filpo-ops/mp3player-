/* The panels drawn over the visualizers: the equalizer, the spectrum, the big cover, the converter, the lyrics and the keys */
#ifndef PANELS_H
#define PANELS_H

#include "common.h"
#include "gui.h"
#include "track.h"

/* The equalizer panel is open; its selected band; the band being dragged (-1: none) */
extern int g_eq_open;
extern int g_eq_sel_band;
extern int g_eq_drag;
/* SAVE was pressed: the slot picked next takes the bands as they are */
extern int g_eq_saving;

void gui_equalizer(void);
/* Where a band's slider takes clicks, and the gain a height on it stands for */
GuiRect eq_band_rect(int band);
int eq_gain_at(int y);
void gui_spectrum_panel(void);
void gui_visualizer_panel(const Mp3Decoder *dec, const Mp3FrameHeader *hdr, int paused);
void gui_cover_panel(const Track *trk);
void gui_converter(const Track *trk, unsigned tick);

/* The keys, shown over the panels until the next key or click */
extern int g_help_open;
void gui_help(void);

/* The lyrics panel: synced lines are timed in sec from the start of the file,
 * plain text scrolls with progress through the track, 0 to 1 */
extern int g_lyrics_scroll;
extern const GuiRect R_LYRICS_PANEL, R_LYRICS_CLOSE;
void gui_lyrics(double sec, double progress);

/* Read-only metadata inspector overlay */
extern int g_info_open;
extern const GuiRect R_INFO_PANEL, R_INFO_CLOSE;
void gui_info_panel(const Track *trk, const Mp3FrameHeader *hdr);

#endif
