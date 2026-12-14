/* Controls shared by the full player and the mini bar: the spectrum, seek bar, marquee and notice chip, and the volume and mode controls */
#ifndef CONTROLS_H
#define CONTROLS_H

#include "common.h"
#include "gui.h"
#include "mp3dec.h"

/* Spectrum smoothing shared by the full player and the bar: bars fall with
 * gravity, peak caps hang for a moment and then drop */
#define SPEC_SEGS 22

enum { VIZ_SPECTRUM = 0, VIZ_VU, VIZ_WATERFALL, VIZ_LISSAJOUS, VIZ_COUNT };

extern float g_spec_bar[32];
extern float g_spec_peak[32];
extern float g_vu_rms[2];
extern float g_vu_peak[2];
extern float g_vu_corr;
extern int g_viz_mode;
extern const char *const VIZ_KEY[VIZ_COUNT];
extern const char *const VIZ_NAME[VIZ_COUNT];
extern char g_osd[32];
extern double g_osd_until;

void spectrum_update(const Mp3Decoder *dec);
void vu_update(const Mp3Decoder *dec, int channels);
int viz_mode_by_key(const char *key);
void fmt_time(char *out, size_t n, int sec);
void fmt_size(char *out, size_t n, double bytes);
void gui_seekbar(const GuiRect *sk, float progress, int tot_sec, float a, float b);
void gui_marquee(int x, int y, int w, const char *text, uint32_t col, int scale, int split, unsigned tick);
void gui_toggle(const GuiRect *r, const char *label, int selected);
void osd_show(const char *text);
void set_volume(int v);
void toggle_mute(void);
void cycle_repeat(void);
void toggle_shuffle(void);
int volume_at(int x);
void gui_playback_modes(void);

#endif
