/* What the player does with input: mouse clicks on the layout, drags, and keys, turned into actions for the main loop */
#ifndef INPUT_H
#define INPUT_H

#include "common.h"

/* Actions input asks the main loop for, queued in order (0 when empty):
 * 1=Pause, 3=Back 5 s, 4=Forward 5 s, 5=Quit, 6=OpenFile, 7=Toggle the top bar,
 * 8=Toggle the converter, 9=Converter button, 10+format=Pick output format,
 * 20+i=Pick MP3 bitrate, 30=Convert the playing track, 31=Convert chosen files,
 * 32=Choose files, 40=Previous track, 41=Next track, 50=Toggle the playlist,
 * 51=Clear it, 52=Add files to it, 53=Toggle the big cover,
 * 54=Save the playlist, 60=Sleep timer, 61=A-B loop, 62/63=Speed, 64=Crossfade,
 * 1000..1999=Seek (per mille), >=2000=Play list item (n - 2000),
 * <0=Remove list item (-n - 1) */
void input_push(int action);
int input_pop(void);

/* Returns 0 when a left click hit no control, so the window can be dragged instead */
int handle_mouse_click(int button, int mx, int my);
void handle_drag(int held);
void handle_release(void);
void handle_key(uint32_t key);

#endif
