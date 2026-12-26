/* The playback engine: decoding and the sound output on their own thread, under one lock shared with the window */
#include "engine.h"
#include "resampler.h"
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
 * waiting at the end. Different sample rates and channel counts are adapted on the fly. */
static int can_crossfade(const Track *t, const Track *next) {
    int straight_on = !strcmp(next->path, t->path) && t->range[1] > 0 && next->range[0] == t->range[1];
    return t->sample_rate > 0 && next->sample_rate > 0 &&
           t->channels >= 1 && t->channels <= 2 && next->channels >= 1 && next->channels <= 2 &&
           !straight_on && g_repeat != REPEAT_ONE && !g_eng.sleep_end && g_eng.loop_state != 2 &&
           t->total_frames > 0 && next->total_samples > 0;
}

static void engine_wake_ui(void) {
    char c = 1;
    if (g_eng.wake_fd[1] >= 0 && write(g_eng.wake_fd[1], &c, 1) < 0) { /* the pipe is already full of wake-ups */ }
}

/* A sound output that stopped working (its program died, the sound server went
 * away) is tried again this often while the music carries on by the clock */
#define SINK_RETRY_SEC 1.0

void *engine_main(void *arg) {
    (void)arg;
    static int32_t vol_pcm[1152 * 2], stretched[4096 * 2], xbuf[8192 * 2];
    static Mp3Decoder dec2;          /* the next track's, during a crossfade */
    Tempo *tempo = tempo_new();
    Resampler *out_rs = (Resampler *)malloc(sizeof(Resampler));
    Resampler *fade_rs = (Resampler *)malloc(sizeof(Resampler));
    int out_rs_active = 0, fade_rs_active = 0;
    int expect_frame = -1;           /* the block that follows on from the last one played */
    int prev_speed = 0;
    sigset_t all;
    sigfillset(&all);
    sigdelset(&all, SIGBUS);         /* a file cut short while it is read: see filemap.c */
    pthread_sigmask(SIG_BLOCK, &all, NULL); /* the other signals belong to the window thread */
    double deadline = now_seconds();
    int sink_retry = 0;
    double sink_retry_at = 0.0;      /* a broken sink is not reopened before this */

    pthread_mutex_lock(&g_lock);
    unsigned expect_serial = g_eng.serial;
    unsigned sink_serial = g_eng.serial;
    while (!g_eng.stop) {
        Track *t = &g_eng.trk;
        if (g_eng.paused || g_eng.ended) {
            if (g_eng.ao.oss_fd >= 0 || g_eng.ao.pid > 0) {
                int drop = g_eng.paused;
                pthread_mutex_unlock(&g_lock);
                if (drop) audio_drop(&g_eng.ao);
                else      audio_close(&g_eng.ao);
                pthread_mutex_lock(&g_lock);
                out_rs_active = 0;
                fade_rs_active = 0;
                if (drop) { g_eng.fading = 0; g_eng.xlen = 0; }
                if (g_eng.stop) break;
                if (!g_eng.paused && !g_eng.ended) continue;
            }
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
            } else if (g_repeat == REPEAT_ONE && !track_cut(t)) {
                g_eng.cur_frame = 0;
                track_start(&g_eng.dec, &g_eng.trk);
                if (out_rs_active && out_rs) rs_reset(out_rs);
            } else if (g_eng.next_ready) {
                /* Straight on into the track read ahead. Keep the audio sink open at its
                 * current rate (resampling on the fly if the rate changed) so mixed-rate
                 * playlists join and crossfade without a seam or sink-reopen gap. */
                int prev_rate = g_eng.ao.sample_rate;
                int prev_ch = g_eng.ao.channels;
                track_free(t);
                *t = g_eng.next;
                memset(&g_eng.next, 0, sizeof(g_eng.next));
                g_eng.next_ready = 0;
                g_eng.hdr = t->first_hdr;
                g_eng.loop_state = 0;
                if (g_eng.fading) {
                    /* Faded in already: hand over fade_rs with exact phase continuity */
                    Resampler *swp = out_rs;
                    out_rs = fade_rs;
                    fade_rs = swp;
                    out_rs_active = fade_rs_active;
                    fade_rs_active = 0;
                    g_eng.cur_frame = g_eng.next_frame;
                    memcpy(&g_eng.dec, &dec2, sizeof(dec2));
                    g_eng.fading = 0;
                } else {
                    g_eng.cur_frame = 0;
                    track_start(&g_eng.dec, &g_eng.trk);
                    if (prev_rate > 0 && t->sample_rate > 0 && t->sample_rate != prev_rate && out_rs) {
                        rs_init(out_rs, prev_ch > 0 ? prev_ch : 2, t->sample_rate, prev_rate);
                        out_rs_active = 1;
                    } else {
                        out_rs_active = 0;
                    }
                }
                expect_frame = g_eng.cur_frame;   /* the sound runs on into it */
                expect_serial = g_eng.serial + 1;
                g_eng.serial++;
                g_eng.swaps++;
                engine_wake_ui();
            } else {
                g_eng.ended = 1;
                engine_wake_ui();
                continue;
            }
        }

        /* The A-B loop: at B, back to A (keep sink open for seamless loop repeat) */
        if (g_eng.loop_state == 2 && g_eng.cur_frame >= g_eng.loop_b && t->total_frames > 0) {
            g_eng.cur_frame = seek_track(&g_eng.dec, t, g_eng.loop_a);
            g_eng.seek_fade = 256;
            expect_frame = g_eng.cur_frame;
            tempo_reset(tempo);
            if (out_rs_active && out_rs) rs_reset(out_rs);
        }

        /* A user seek or track jump: discard stale audio immediately and return to native rate */
        if (g_eng.cur_frame != expect_frame || g_eng.serial != expect_serial) {
            tempo_reset(tempo);
            g_eng.fading = 0;
            g_eng.xlen = 0;
            out_rs_active = 0;
            fade_rs_active = 0;
            if (expect_frame >= 0 && (g_eng.ao.oss_fd >= 0 || g_eng.ao.pid > 0)) {
                expect_frame = -1;
                pthread_mutex_unlock(&g_lock);
                audio_drop(&g_eng.ao);
                pthread_mutex_lock(&g_lock);
                if (g_eng.stop) break;
                continue;
            }
        }

        /* Open or reopen the sound sink when closed, mismatched, or retrying after an error.
         * Mono tracks open a stereo sink (duplicating L=R bit-exactly) so mono<->stereo
         * transitions never drop stereo or force a sink reopen. */
        int track_rate = t->sample_rate > 0 ? t->sample_rate : 44100;
        int track_ch = (t->channels >= 1 && t->channels <= 2) ? t->channels : 2;
        int want_rate = (out_rs_active && g_eng.ao.sample_rate > 0) ? g_eng.ao.sample_rate : track_rate;
        int want_ch = 2;
        int reopen = g_eng.ao.sample_rate != want_rate || g_eng.ao.channels != want_ch ||
                     (g_eng.ao.broken && (sink_serial != g_eng.serial || sink_retry));
        /* One that broke in the middle of a track comes back at the rate it had, so
         * a resampler or a crossfade under way carries on undisturbed */
        int revive = !reopen && g_eng.ao.broken && now_seconds() >= sink_retry_at;
        if (reopen || revive) {
            sink_serial = g_eng.serial;
            sink_retry = 0;
            if (reopen) {
                out_rs_active = 0;
                want_rate = track_rate;
            }
            pthread_mutex_unlock(&g_lock);
            audio_close(&g_eng.ao); /* lets what is already buffered play out */
            audio_init(&g_eng.ao, want_rate, want_ch);
            sink_retry_at = now_seconds() + SINK_RETRY_SEC;
            pthread_mutex_lock(&g_lock);
            if (reopen) eq_reset();
            else        g_eng.seek_fade = 256;   /* in with a ramp, not a click */
            continue;
        }
        int out_rate = g_eng.ao.sample_rate > 0 ? g_eng.ao.sample_rate : track_rate;
        int out_ch = g_eng.ao.channels > 0 ? g_eng.ao.channels : want_ch;

        int n = 1152;
        float rg_scale = track_gain(t);
        if (g_eng.xlen > 0 && !g_eng.fading) {
            /* The track faded in: what was decoded of it during the fade and not played yet */
            n = g_eng.xlen > 1152 ? 1152 : g_eng.xlen;
            memcpy(vol_pcm, xbuf, sizeof(int32_t) * (size_t)n * (size_t)out_ch);
            if (g_eng.xlen > n)
                memmove(xbuf, xbuf + (size_t)n * (size_t)out_ch,
                        sizeof(int32_t) * (size_t)(g_eng.xlen - n) * (size_t)out_ch);
            g_eng.xlen -= n;
        } else {
            int drained = (out_rs_active && out_rs) ? rs_drain_i32(out_rs, vol_pcm, 1152) : 0;
            if (drained > 0) {
                n = drained;
            } else {
                expect_frame = g_eng.cur_frame + 1;
                expect_serial = g_eng.serial;

                /* Crossfade: the next track starts this far from the end of this one */
                if (!g_eng.fading && g_eng.xfade > 0 && g_eng.next_ready && can_crossfade(t, &g_eng.next)) {
                    long played = (long)g_eng.cur_frame * 1152 - t->skip_start;
                    if (played < 0) played = 0;
                    long left = t->total_samples - played;
                    double left_sec = (double)left / (double)track_rate;
                    double want_sec = (double)g_eng.xfade;
                    double t_half = (double)t->total_samples / (2.0 * (double)track_rate);
                    double n_half = (double)g_eng.next.total_samples / (2.0 * (double)g_eng.next.sample_rate);
                    if (want_sec > t_half) want_sec = t_half;
                    if (want_sec > n_half) want_sec = n_half;
                    if (left_sec > 0.0 && left_sec <= want_sec) {
                        g_eng.fading = 1;
                        g_eng.fade_len = (long)llround(left_sec * (double)out_rate);
                        if (g_eng.fade_len < 1) g_eng.fade_len = 1;
                        g_eng.fade_done = 0;
                        g_eng.next_frame = 0;
                        g_eng.xlen = 0;
                        track_start(&dec2, &g_eng.next);
                        if (g_eng.next.sample_rate != out_rate && fade_rs) {
                            rs_init(fade_rs, out_ch, g_eng.next.sample_rate, out_rate);
                            fade_rs_active = 1;
                        } else {
                            fade_rs_active = 0;
                        }
                    }
                }

                Mp3FrameHeader hdr = t->first_hdr;
                int from = 0;
                if (t->total_frames > 0) n = track_play_block(t, &g_eng.dec, g_eng.cur_frame, &hdr, &from);
                else                     run_demo_dsp_frame(&g_eng.dec, &hdr, g_eng.cur_frame);
                if (n < 0) {
                    /* The file was cut short, or its drive is gone: the track ends here. (One
                     * without any blocks would be the demo.) */
                    t->total_frames = g_eng.cur_frame > 0 ? g_eng.cur_frame : 1;
                    g_eng.cur_frame = expect_frame = t->total_frames;
                    continue;
                }
                if (hdr.valid) g_eng.hdr = hdr;
                g_eng.cur_frame++;
                if (n <= 0) continue;
                /* Copy & adapt channels so dec stays clean at full scale for the oscilloscope */
                if (out_rs_active && out_rs) {
                    int32_t adp[1152 * 2];
                    pcm_adapt_channels(g_eng.dec.pcm24 + (size_t)from * (size_t)track_ch, n, track_ch, adp, out_ch);
                    rs_feed_i32(out_rs, adp, n);
                    n = rs_drain_i32(out_rs, vol_pcm, 1152);
                    if (n <= 0) continue;
                } else {
                    pcm_adapt_channels(g_eng.dec.pcm24 + (size_t)from * (size_t)track_ch, n, track_ch, vol_pcm, out_ch);
                }
            }

            if (g_eng.fading) {
                /* The next track comes in as this one goes, equal in power, each at its own ReplayGain */
                while (g_eng.xlen < n) {
                    if (fade_rs_active && fade_rs) {
                        int got = rs_drain_i32(fade_rs, xbuf + (size_t)g_eng.xlen * (size_t)out_ch, 8192 - g_eng.xlen);
                        if (got > 0) { g_eng.xlen += got; continue; }
                    }
                    if (g_eng.next_frame >= g_eng.next.total_frames) break;
                    int n2 = 0;
                    int32_t raw2[1152 * 2], adp2[1152 * 2];
                    int nch2 = (g_eng.next.channels >= 1 && g_eng.next.channels <= 2) ? g_eng.next.channels : 2;
                    if (g_eng.next.format == FMT_MP3) {
                        Mp3FrameHeader h2;
                        int f2 = 0;
                        n2 = track_play_block(&g_eng.next, &dec2, g_eng.next_frame++, &h2, &f2);
                        if (n2 > 0) pcm_adapt_channels(dec2.pcm24 + (size_t)f2 * (size_t)nch2, n2, nch2, adp2, out_ch);
                    } else {
                        /* Non-MP3 fade-in: read raw PCM without disturbing the main spectrum analyzer */
                        n2 = track_read_block(&g_eng.next, &dec2, g_eng.next_frame++, raw2);
                        if (n2 > 0) pcm_adapt_channels(raw2, n2, nch2, adp2, out_ch);
                    }
                    if (n2 < 0) { g_eng.next_frame = g_eng.next.total_frames; break; }   /* cut short */
                    if (n2 == 0) continue;
                    if (fade_rs_active && fade_rs) {
                        rs_feed_i32(fade_rs, adp2, n2);
                    } else {
                        int copy = n2;
                        if (g_eng.xlen + copy > 8192) copy = 8192 - g_eng.xlen;
                        memcpy(xbuf + (size_t)g_eng.xlen * (size_t)out_ch, adp2,
                               sizeof(int32_t) * (size_t)copy * (size_t)out_ch);
                        g_eng.xlen += copy;
                    }
                }
                float gain_out = rg_scale, gain_in = track_gain(&g_eng.next);
                for (int i = 0; i < n; i++) {
                    double p = (double)(g_eng.fade_done + i) / (double)g_eng.fade_len;
                    double go = cos(M_PI / 2 * (p < 1.0 ? p : 1.0)) * (double)gain_out;
                    double gi = sin(M_PI / 2 * (p < 1.0 ? p : 1.0)) * (double)gain_in;
                    for (int c = 0; c < out_ch; c++) {
                        double v = vol_pcm[i * out_ch + c] * go + (i < g_eng.xlen ? xbuf[i * out_ch + c] : 0) * gi;
                        vol_pcm[i * out_ch + c] = !isfinite(v) ? 0 : (v >= 8388607.0) ? 8388607 : (v <= -8388608.0) ? -8388608 : (int32_t)lrint(v);
                    }
                }
                int used = n < g_eng.xlen ? n : g_eng.xlen;
                memmove(xbuf, xbuf + (size_t)used * (size_t)out_ch,
                        sizeof(int32_t) * (size_t)(g_eng.xlen - used) * (size_t)out_ch);
                g_eng.xlen -= used;
                g_eng.fade_done += n;
                rg_scale = 1.0f;   /* in the mix already */
            }
        }
        int32_t *pcm = vol_pcm;
        if (g_eng.speed_step != 0 && out_rate > 0) {
            /* Faster or slower: the samples that come out of the time stretch, if any yet */
            double speed = TEMPO_SPEED[TEMPO_NORMAL + g_eng.speed_step];
            n = tempo_process(tempo, vol_pcm, n, out_ch, out_rate, speed, stretched, 4096);
            pcm = stretched;
            prev_speed = g_eng.speed_step;
            if (n <= 0) continue;
        } else if (prev_speed != 0) {
            tempo_reset(tempo);
            prev_speed = 0;
        }
        rg_scale *= 1.0f - g_eng.sleep_fade;
        dsp_process_block(pcm, n, out_ch, out_rate, rg_scale, &g_eng.seek_fade);

        pthread_mutex_unlock(&g_lock);
        if (!audio_write(&g_eng.ao, pcm, n, out_ch)) {
            /* No audio sink to block on: keep real time with the clock instead */
            deadline += (double)n / (double)out_rate;
            double wait = deadline - now_seconds();
            if (wait > 0) usleep((useconds_t)(wait * 1e6));
            else deadline = now_seconds();
        }
        pthread_mutex_lock(&g_lock);
    }
    pthread_mutex_unlock(&g_lock);
    free(out_rs);
    free(fade_rs);
    tempo_free(tempo);
    return NULL;
}

