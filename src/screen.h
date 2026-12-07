/* The two frames the window shows: the full player and the mini bar, drawn from the playback state */
#ifndef SCREEN_H
#define SCREEN_H

#include "common.h"
#include "mp3dec.h"
#include "track.h"

extern char g_tui_buf[8192];

void render_gui_frame(const Mp3Decoder *dec, const Mp3FrameHeader *hdr, const Track *trk, int cur_frame, int total_frames, int paused, int picking);
void render_bar_frame(const Mp3Decoder *dec, const Track *trk, int cur_frame, int total_frames, int sample_rate, int paused);
void render_tui_frame(const Mp3Decoder *dec, const Mp3FrameHeader *hdr, const Track *trk, int cur_frame, int total_frames, int paused);

#endif
