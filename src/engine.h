/* The playback engine: decoding and the sound output on their own thread, under one lock shared with the window */
#ifndef ENGINE_H
#define ENGINE_H

#include "common.h"
#include "audio_out.h"
#include "mp3dec.h"
#include "track.h"

/* Playback modes, saved between runs */
enum { REPEAT_OFF, REPEAT_ALL, REPEAT_ONE };

/* What plays and how far along it is */
typedef struct {
    Track trk;           /* playing */
    Track next;          /* read ahead of time, so the join between tracks has no gap */
    Mp3Decoder dec;
    RawAudioOut ao;
    Mp3FrameHeader hdr;  /* the block just played */
    int cur_frame, paused, stop, demo_frames;
    int next_ready;      /* next holds the track to go on to */
    int ended;           /* the track is over with nothing to go on to: the window thread decides */
    unsigned serial;     /* counts every change of trk */
    unsigned swaps;      /* changes the engine made by itself, not yet noticed by the window thread */
    int wake_fd[2];      /* a byte here wakes the window thread */
    int seek_fade;       /* ramp up over this many samples after seek/unpause */
    /* The sleep timer: when it goes off (now_seconds(); 0 for none), or that it waits
     * for the end of the track; and how far the sound has faded as it goes off, 0 to 1 */
    double sleep_at;
    int sleep_end;
    float sleep_fade;
    /* The A-B loop: 0 off, 1 with A marked, 2 looping; its blocks */
    int loop_state, loop_a, loop_b;
    /* The speed: an offset from TEMPO_NORMAL in TEMPO_SPEED, 0 for as recorded */
    int speed_step;
    /* Crossfade: its length in seconds, 0 for none. While one runs, the next track is
     * decoded alongside: the block of it due, its samples not yet played, and the
     * fade's length and progress in samples. */
    int xfade, fading, next_frame, xlen;
    long fade_len, fade_done;
} Engine;

extern const char *const REPEAT_KEY[3];
extern int g_repeat;
extern int g_shuffle;
extern pthread_mutex_t g_lock;
extern pthread_cond_t g_cond;
extern Engine g_eng;

void *engine_main(void *arg);

#endif
