/* The playback engine: decoding and the sound output on their own thread, under one lock shared with the window */
#include "engine.h"
#include "sound.h"
#include "tempo.h"

/* Built-in Stage 4/5 IMDCT + Polyphase Synthesizer Demo when no MP3 file is loaded yet */
static void run_demo_dsp_frame(Mp3Decoder *dec, Mp3FrameHeader *hdr, int frame_idx) {
    hdr->valid = 1;
    hdr->bitrate = 128000;
    hdr->sample_rate = 44100;
    hdr->channels = 2;
    hdr->channel_mode = 1;
    hdr->frame_size = 417;
    dec->last_global_gain = 172;
    dec->last_block_type = 0;
    dec->last_main_data_begin = 128;

    GranuleInfo g;
    memset(&g, 0, sizeof(g));
    float t = frame_idx * 0.02612f;

    for (int gr = 0; gr < 2; gr++) {
        float xr[2][576];
        memset(xr, 0, sizeof(xr));
        int active_sb = (frame_idx / 8) % 12 + 1;
        xr[0][active_sb * 18 + 2] = 0.035f * sinf(t * 6.0f);
        xr[1][active_sb * 18 + 2] = 0.035f * cosf(t * 6.0f);
        xr[0][2 * 18 + 4] = 0.025f;
        xr[1][2 * 18 + 4] = 0.025f;

        for (int sb = 0; sb < 32; sb++) {
            float wave = 0.45f * sinf(t * 4.0f + sb * 0.3f) + 0.45f;
            dec->subband_energy[sb] = dec->subband_energy[sb] * 0.7f + (wave * (32 - sb) / 32.0f) * 0.3f;
        }
        for (int ch = 0; ch < 2; ch++) {
            float sb_samples[18][32];
            imdct_granule(dec, ch, &g, xr[ch], sb_samples);
            polyphase_synthesis(dec, ch, 2, sb_samples, gr * 576 * 2);
        }
    }
}
const char *const REPEAT_KEY[3] = { "off", "all", "one" };
int g_repeat = REPEAT_OFF;
int g_shuffle;
/* ============================================================================
 * PLAYBACK ENGINE: DECODING AND THE SOUND OUTPUT ON THEIR OWN THREAD
 * ============================================================================
 * One lock guards all of this. The window thread holds it while it works and lets
 * go only to sleep, to read a file or to talk to the X server; the engine lets go
 * only to write to the sound device. So neither a slow X server nor a slow disk can
 * interrupt the music. */

pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;

Engine g_eng = { .wake_fd = { -1, -1 } };

/* A track's ReplayGain, when it is on, as a factor (capped at +6 dB and peak-limited) */
static float track_gain(const Track *t) {
    if (g_replay_gain == RG_OFF) return 1.0f;
    int use_album = (g_replay_gain == RG_ALBUM && t->tags.has_album_gain) ||
                    (!t->has_replay_gain && t->tags.has_album_gain);
    if (use_album) return replay_gain_factor(t->tags.album_gain, t->tags.has_album_peak, t->tags.album_peak);
    if (t->has_replay_gain) return replay_gain_factor(t->replay_gain, t->tags.has_replay_peak, t->tags.replay_peak);
    return 1.0f;
}

/* Can t fade into next? Not when one runs straight on into the other (a CUE sheet's
 * tracks of one file), not into itself, and not with the sleep timer or the loop
 * waiting at the end; and only between sounds of one format */
static int can_crossfade(const Track *t, const Track *next) {
    int straight_on = !strcmp(next->path, t->path) && t->range[1] > 0 && next->range[0] == t->range[1];
    return next->sample_rate == t->sample_rate && next->channels == t->channels && !straight_on &&
           g_repeat != REPEAT_ONE && !g_eng.sleep_end && g_eng.loop_state != 2 && t->total_frames > 0;
}

static void engine_wake_ui(void) {
    char c = 1;
    if (g_eng.wake_fd[1] >= 0 && write(g_eng.wake_fd[1], &c, 1) < 0) { /* the pipe is already full of wake-ups */ }
}

void *engine_main(void *arg) {
    (void)arg;
    static int32_t vol_pcm[1152 * 2], stretched[4096 * 2], xbuf[1152 * 2 * 2];
    static Mp3Decoder dec2;          /* the next track's, during a crossfade */
    Tempo *tempo = tempo_new();
    int expect_frame = -1;           /* the block that follows on from the last one played */
    int prev_speed = 0;
    sigset_t all;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, NULL); /* signals belong to the window thread */
    double deadline = now_seconds();
    int sink_retry = 0;

    pthread_mutex_lock(&g_lock);
    unsigned expect_serial = g_eng.serial;
    unsigned sink_serial = g_eng.serial;
    while (!g_eng.stop) {
        Track *t = &g_eng.trk;
        if (g_eng.paused || g_eng.ended) {
            if (g_eng.ao.broken) sink_retry = 1;
            pthread_cond_wait(&g_cond, &g_lock);
            deadline = now_seconds();
            continue;
        }
        int total = (t->total_frames > 0) ? t->total_frames : g_eng.demo_frames;
        if (g_eng.cur_frame >= total) {
            if (t->total_frames <= 0) {
                g_eng.cur_frame = 0;
            } else if (g_eng.sleep_end) {
                g_eng.ended = 1;   /* the sleep timer: the window thread pauses at the next track */
                engine_wake_ui();
                continue;
            } else if (g_repeat == REPEAT_ONE) {
                g_eng.cur_frame = 0;
                track_start(&g_eng.dec, &g_eng.trk);
            } else if (g_eng.next_ready) {
                /* Straight on into the track read ahead. No fade in, and the equalizer
                 * keeps its state unless the sound's format changes: music that runs
                 * on across the join (a live album, a DJ mix) has no seam. */
                int same = g_eng.next.sample_rate == t->sample_rate && g_eng.next.channels == t->channels;
                track_free(t);
                *t = g_eng.next;
                memset(&g_eng.next, 0, sizeof(g_eng.next));
                g_eng.next_ready = 0;
                g_eng.hdr = t->first_hdr;
                g_eng.loop_state = 0;
                if (g_eng.fading) {
                    /* faded in already: it goes on from where the fade got to */
                    g_eng.cur_frame = g_eng.next_frame;
                    memcpy(&g_eng.dec, &dec2, sizeof(dec2));
                    g_eng.fading = 0;
                } else {
                    g_eng.cur_frame = 0;
                    track_start(&g_eng.dec, &g_eng.trk);
                }
                expect_frame = g_eng.cur_frame;   /* the sound runs on into it */
                expect_serial = g_eng.serial + 1;
                if (!same) {
                    g_eng.seek_fade = 256;
                    eq_reset();
                }
                g_eng.serial++;
                g_eng.swaps++;
                engine_wake_ui();
            } else {
                g_eng.ended = 1;
                engine_wake_ui();
                continue;
            }
        }

        /* The A-B loop: at B, back to A */
        if (g_eng.loop_state == 2 && g_eng.cur_frame >= g_eng.loop_b && t->total_frames > 0) {
            g_eng.cur_frame = seek_track(&g_eng.dec, t, g_eng.loop_a);
            g_eng.seek_fade = 256;
        }

        /* The sound device must suit the track; a failed one gets a new try on each new track or resume */
        int rate = t->sample_rate, ch = t->channels;
        if (g_eng.ao.sample_rate != rate || g_eng.ao.channels != ch ||
            (g_eng.ao.broken && (sink_serial != g_eng.serial || sink_retry))) {
            sink_serial = g_eng.serial;
            sink_retry = 0;
            pthread_mutex_unlock(&g_lock);
            audio_close(&g_eng.ao); /* lets what is already buffered play out */
            audio_init(&g_eng.ao, rate, ch);
            pthread_mutex_lock(&g_lock);
            continue;
        }

        int n = 1152;
        float rg_scale = track_gain(t);
        /* A jump (a seek, another track, the loop) breaks the stream the speed change
         * works on, and discards any stale crossfade tail */
        if (g_eng.cur_frame != expect_frame || g_eng.serial != expect_serial) {
            tempo_reset(tempo);
            g_eng.fading = 0;
            g_eng.xlen = 0;
        }
        if (g_eng.xlen > 0 && !g_eng.fading) {
            /* The track faded in: what was decoded of it during the fade and not played yet */
            n = g_eng.xlen;
            memcpy(vol_pcm, xbuf, sizeof(int32_t) * (size_t)n * ch);
            g_eng.xlen = 0;
        } else {
            expect_frame = g_eng.cur_frame + 1;
            expect_serial = g_eng.serial;

            /* Crossfade: the next track starts this far from the end of this one */
            if (!g_eng.fading && g_eng.xfade > 0 && g_eng.next_ready && can_crossfade(t, &g_eng.next)) {
                long played = (long)g_eng.cur_frame * 1152 - t->skip_start;
                if (played < 0) played = 0;
                long left = t->total_samples - played, want = (long)g_eng.xfade * rate;
                if (want > t->total_samples / 2) want = t->total_samples / 2;
                if (want > g_eng.next.total_samples / 2) want = g_eng.next.total_samples / 2;
                if (left > 0 && left <= want) {
                    g_eng.fading = 1;
                    g_eng.fade_len = left;
                    g_eng.fade_done = 0;
                    g_eng.next_frame = 0;
                    g_eng.xlen = 0;
                    track_start(&dec2, &g_eng.next);
                }
            }

            Mp3FrameHeader hdr = t->first_hdr;
            int from = 0;
            if (t->total_frames > 0) n = track_play_block(t, &g_eng.dec, g_eng.cur_frame, &hdr, &from);
            else                     run_demo_dsp_frame(&g_eng.dec, &hdr, g_eng.cur_frame);
            if (hdr.valid) g_eng.hdr = hdr;
            g_eng.cur_frame++;
            if (n <= 0) continue;
            /* The 24-bit samples, copied so dec stays clean at full scale for the oscilloscope */
            for (int i = 0; i < n * ch; i++) vol_pcm[i] = g_eng.dec.pcm24[from * ch + i];

            if (g_eng.fading) {
                /* The next track comes in as this one goes, equal in power, each at its own ReplayGain */
                while (g_eng.xlen < n && g_eng.next_frame < g_eng.next.total_frames) {
                    int n2 = 0;
                    if (g_eng.next.format == FMT_MP3) {
                        Mp3FrameHeader h2;
                        int f2 = 0;
                        n2 = track_play_block(&g_eng.next, &dec2, g_eng.next_frame++, &h2, &f2);
                        if (n2 > 0) memcpy(xbuf + (size_t)g_eng.xlen * ch, dec2.pcm24 + f2 * ch, sizeof(int32_t) * (size_t)n2 * ch);
                    } else {
                        /* Non-MP3 fade-in: read raw PCM without disturbing the main spectrum analyzer */
                        int32_t tmp2[1152 * 2];
                        n2 = track_read_block(&g_eng.next, &dec2, g_eng.next_frame++, tmp2);
                        if (n2 > 0) memcpy(xbuf + (size_t)g_eng.xlen * ch, tmp2, sizeof(int32_t) * (size_t)n2 * ch);
                    }
                    if (n2 > 0) g_eng.xlen += n2;
                }
                float gain_out = rg_scale, gain_in = track_gain(&g_eng.next);
                for (int i = 0; i < n; i++) {
                    double p = (double)(g_eng.fade_done + i) / (double)g_eng.fade_len;
                    double go = cos(M_PI / 2 * (p < 1.0 ? p : 1.0)) * (double)gain_out;
                    double gi = sin(M_PI / 2 * (p < 1.0 ? p : 1.0)) * (double)gain_in;
                    for (int c = 0; c < ch; c++) {
                        double v = vol_pcm[i * ch + c] * go + (i < g_eng.xlen ? xbuf[i * ch + c] : 0) * gi;
                        vol_pcm[i * ch + c] = !isfinite(v) ? 0 : (v >= 8388607.0) ? 8388607 : (v <= -8388608.0) ? -8388608 : (int32_t)lrint(v);
                    }
                }
                int used = n < g_eng.xlen ? n : g_eng.xlen;
                memmove(xbuf, xbuf + (size_t)used * ch, sizeof(int32_t) * (size_t)(g_eng.xlen - used) * ch);
                g_eng.xlen -= used;
                g_eng.fade_done += n;
                rg_scale = 1.0f;   /* in the mix already */
            }
        }
        int32_t *pcm = vol_pcm;
        if (g_eng.speed_step != 0 && rate > 0) {
            /* Faster or slower: the samples that come out of the time stretch, if any yet */
            double speed = TEMPO_SPEED[TEMPO_NORMAL + g_eng.speed_step];
            n = tempo_process(tempo, vol_pcm, n, ch, rate, speed, stretched, 4096);
            pcm = stretched;
            prev_speed = g_eng.speed_step;
            if (n <= 0) continue;
        } else if (prev_speed != 0) {
            tempo_reset(tempo);
            prev_speed = 0;
        }
        rg_scale *= 1.0f - g_eng.sleep_fade;
        dsp_process_block(pcm, n, ch, rate > 0 ? rate : 44100, rg_scale, &g_eng.seek_fade);

        pthread_mutex_unlock(&g_lock);
        if (!audio_write(&g_eng.ao, pcm, n, ch)) {
            /* No audio sink to block on: keep real time with the clock instead */
            deadline += (double)n / rate;
            double wait = deadline - now_seconds();
            if (wait > 0) usleep((useconds_t)(wait * 1e6));
            else deadline = now_seconds();
        }
        pthread_mutex_lock(&g_lock);
    }
    pthread_mutex_unlock(&g_lock);
    tempo_free(tempo);
    return NULL;
}

