/* The two frames the window shows: the full player and the mini bar, drawn from the playback state */
#include "screen.h"
#include "cjk.h"
#include <stdarg.h>
#include "pixel_art.h"
#include "art.h"
#include "browser.h"
#include "controls.h"
#include "convert.h"
#include "cover.h"
#include "gui.h"
#include "libpanel.h"
#include "library.h"
#include "lyrics.h"
#include "panels.h"
#include "playlist.h"
#include "plpanel.h"
#include "engine.h"
#include "sound.h"
#include "tempo.h"

typedef struct { int16_t x, y; uint8_t phase, big; } GuiStar;

static void append_fmt(char *out, size_t *n, size_t max, const char *fmt, ...) {
    if (*n + 1 >= max) return;
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(out + *n, max - *n, fmt, ap);
    va_end(ap);
    if (w > 0) *n += ((size_t)w < max - *n) ? (size_t)w : (max - *n - 1);
}

/* The listening modes that are on, for the title bar ("" when none): "// SLEEP 29M" */
static void modes_text(char *out, size_t max) {
    size_t n = 0;
    out[0] = '\0';
    if (g_eng.sleep_at > 0) {
        int left = (int)ceil((g_eng.sleep_at - now_seconds()) / 60.0);
        append_fmt(out, &n, max, "%sSLEEP %dM", n ? "  " : "// ", left > 0 ? left : 0);
    } else if (g_eng.sleep_end) {
        append_fmt(out, &n, max, "%sSLEEP AT END", n ? "  " : "// ");
    }
    if (g_eng.speed_step) append_fmt(out, &n, max, "%s%gX", n ? "  " : "// ", TEMPO_SPEED[TEMPO_NORMAL + g_eng.speed_step]);
    if (g_eng.xfade) append_fmt(out, &n, max, "%sFADE %dS", n ? "  " : "// ", g_eng.xfade);
    if (g_eng.loop_state) append_fmt(out, &n, max, "%s%s", n ? "  " : "// ", g_eng.loop_state == 2 ? "A-B" : "A-");
}

/* How far into its file the track is, in seconds: synced lyrics are timed from
 * the start of the file, which a CUE sheet's track is not */
static double file_seconds(const Track *trk, int cur_frame, int rate) {
    return (trk->base + (trk->skip_start - trk->whole_skip) + cur_frame * 1152.0) / rate;
}

/* Where the A-B loop's ends fall on the seek bar, 0 to 1; -1 when not set */
static void loop_ends(int total_frames, float *a, float *b) {
    int on = g_eng.loop_state && total_frames > 0;
    *a = on ? (float)g_eng.loop_a / total_frames : -1.0f;
    *b = on && g_eng.loop_state == 2 ? (float)g_eng.loop_b / total_frames : -1.0f;
}

void render_gui_frame(const Mp3Decoder *dec, const Mp3FrameHeader *hdr, const Track *trk,
                             int cur_frame, int total_frames, int paused, int picking) {
    static GuiStar stars[110];
    static int16_t trace[3][160]; /* oscilloscope, newest first: older traces fade out */
    static uint32_t bg_cache[GUI_W * GUI_H];
    static uint32_t earth[(EARTH_D + 2) * (EARTH_D + 2)];
    static int earth_step = -1;
    static double anim_time = 0.0, last_wall = 0.0;
    static int ready, cached_theme = -1;
    const int ox = PANEL_X, oy = PANEL_Y;
    if (!ready) {
        ready = 1;
        uint32_t seed = 0x2077u;
        for (int i = 0; i < 110; i++) {
            seed = seed * 1664525u + 1013904223u;
            stars[i].x = (int16_t)(PANEL_X + 6 + ((seed >> 8) % (PANEL_W - 12)) / 2 * 2);
            seed = seed * 1664525u + 1013904223u;
            stars[i].y = (int16_t)(PANEL_Y + 34 + ((seed >> 8) % (PANEL_H - 70)) / 2 * 2);
            stars[i].phase = (uint8_t)(seed >> 24);
            stars[i].big = (seed & 0x700) == 0;
        }
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 160; j++) trace[i][j] = (int16_t)(PANEL_Y + 191);
        art_dish();
        art_ground();
    }
    if (cached_theme != g_theme_idx) {
        cached_theme = g_theme_idx;
        /* Render static base layer per theme: shadow, metallic bezel, dithered night sky, moon ground */
        memset(g_fb, 0, sizeof(g_fb));
        gui_rect(ox + 8, oy + 8, PANEL_W, PANEL_H, C_SHADOW);
        gui_rect(ox, oy, PANEL_W, PANEL_H, C_OUTLINE);
        gui_rect(ox + 2, oy + 2, PANEL_W - 4, PANEL_H - 4, C_RIM_LO);
        gui_rect(ox + 2, oy + 2, PANEL_W - 6, PANEL_H - 6, C_RIM);
        gui_dither_vgrad(ox + 4, oy + 4, PANEL_W - 8, PANEL_H - 8, C_VOID, C_SKY);
        gui_bitmap(g_ground, GROUND_W, GROUND_H, ox + 4, oy + PANEL_H - 4 - GROUND_H * 2, 2);
        memcpy(bg_cache, g_fb, sizeof(bg_cache));
    }
    /* Animations step at 20 ticks/sec while playing and hold still when paused so idle CPU stays near 0% */
    double now = now_seconds();
    if (last_wall > 0.0 && !paused) {
        double dt = now - last_wall;
        if (dt > 0.0 && dt < 0.5) anim_time += dt;
    }
    last_wall = now;
    unsigned tick = (unsigned)(anim_time * 20.0);
    if (g_pressed_frames > 0) g_pressed_frames--;
    spectrum_update(dec);
    vu_update(dec, hdr->channels);
    memcpy(g_fb, bg_cache, sizeof(g_fb));

    for (int i = 0; i < 110; i++) {
        int t = (int)((tick + stars[i].phase) & 63);
        gui_rect(stars[i].x, stars[i].y, 2, 2, (t < 6) ? C_WHITE : (stars[i].phase & 1) ? C_DIM : C_PANEL_HI);
        if (stars[i].big && t < 6) gui_sparkle(stars[i].x + 1, stars[i].y + 1, 2, C_CYAN, C_WHITE);
    }

    /* Title bar; clicking anywhere that is not a control drags the window */
    gui_rect(ox + 4, oy + 4, PANEL_W - 8, 26, C_TITLEBAR);
    gui_rect(ox + 4, oy + 30, PANEL_W - 8, 2, C_YELLOW);
    gui_text(ox + 48, oy + 13, "MP3 PLAYER", C_WHITE, 1);
    /* After the name, the listening modes that are on, if any */
    char modes[64];
    modes_text(modes, sizeof(modes));
    if (modes[0]) {
        /* the small font when the big one would run under the buttons */
        if (ox + 48 + 11 * 9 + TEXT_W(modes, 1) < R_HELP.x - 6) gui_text(ox + 48 + 11 * 9, oy + 13, modes, C_YELLOW, 1);
        else                                                    gui_small(ox + 48 + 11 * 9, oy + 13, modes, C_YELLOW);
    } else {
        gui_text(ox + 48 + 11 * 9, oy + 13, "// LAYER III DECODER", C_DIM, 1);
        for (int i = 0; i < 6; i++) gui_line(ox + 340 + i * 8, oy + 22, ox + 346 + i * 8, oy + 10, C_PANEL_HI, 2);
    }
    int push = gui_button(&R_HELP, g_help_open ? &BTN_LIT : &BTN_DARK);
    gui_icon(&ICON_HELP, R_HELP.x + 6 + push, R_HELP.y + 4 + push, g_help_open ? C_YELLOW : C_ICE, 2);
    push = gui_button(&R_MIN, &BTN_DARK);
    gui_icon(&ICON_MIN, R_MIN.x + 6 + push, R_MIN.y + 4 + push, C_ICE, 2);
    push = gui_button(&R_CLOSE, &BTN_RED);
    gui_icon(&ICON_CLOSE, R_CLOSE.x + 6 + push, R_CLOSE.y + 4 + push, C_WHITE, 2);

    /* Header: prefer full UTF-8 tags so accents/Unicode render cleanly, else split trk->title */
    gui_panel(ox + 12, oy + 40, 462, 82, C_PANEL, C_PANEL_HI, 8);
    char artist[256] = "", name[256] = "";
    if (trk->tags.title[0]) {
        snprintf(name, sizeof(name), "%s", trk->tags.title);
        snprintf(artist, sizeof(artist), "%s", trk->tags.artist);
    } else {
        const char *title = trk->title, *dash = strstr(title, " - ");
        if (dash) snprintf(artist, sizeof(artist), "%.*s", (int)(dash - title), title);
        snprintf(name, sizeof(name), "%s", dash ? dash + 3 : title);
    }
    if (g_albumart.ok) {
        gui_rect(R_ART.x - 2, R_ART.y - 2, R_ART.w + 4, R_ART.h + 4, gui_hover(&R_ART) ? C_YELLOW : C_PANEL_HI);
        gui_bitmap(g_albumart.thumb, ART_THUMB, ART_THUMB, R_ART.x, R_ART.y, 2);
    }
    const int text_x = g_albumart.ok ? ox + 98 : ox + 26, text_w = g_albumart.ok ? 364 : 436;
    gui_marquee(text_x, oy + 50, text_w, name, C_WHITE, 2, (tick % 120 < 2) ? 3 : 1, tick);
    g_clip = (GuiRect){ text_x, oy + 72, text_w, 12 };
    const char *by = artist[0] ? artist : "UNKNOWN ARTIST";
    int track = lib_of_track(trk), liked = track >= 0 && g_lib.t[track].liked;
    if (liked) g_clip.w -= 22;   /* a heart after the artist, or at the end of the line */
    gui_text(text_x, oy + 74, by, artist[0] ? C_CYAN : C_MUTED, 1);
    int heart_x = text_x + TEXT_W(by, 1) + 8;
    g_clip = FULL_CLIP;
    if (liked) gui_icon(&ICON_HEART, heart_x < text_x + text_w - 14 ? heart_x : text_x + text_w - 14, oy + 72, C_PINK, 2);

    char kbps[16], khz[16];
    snprintf(kbps, sizeof(kbps), "%d KBPS", trk->path[0] ? trk->kbps : hdr->bitrate / 1000);
    if (hdr->sample_rate % 1000) snprintf(khz, sizeof(khz), "%d.%d KHZ", hdr->sample_rate / 1000, hdr->sample_rate % 1000 / 100);
    else                         snprintf(khz, sizeof(khz), "%d KHZ", hdr->sample_rate / 1000);
    const char *mode = (hdr->channels == 1) ? "MONO" : (hdr->channel_mode == 2 ? "DUAL CHANNEL" : "STEREO");
    if (hdr->channel_mode == 1) {
        if (g_albumart.ok) /* the picture takes up room in this row */
            mode = (hdr->mode_ext == 3) ? "JOINT MS+IS" : (hdr->mode_ext == 2) ? "JOINT MS" :
                   (hdr->mode_ext == 1) ? "JOINT IS" : "JOINT";
        else
            mode = (hdr->mode_ext == 3) ? "JOINT STEREO MS+IS" : (hdr->mode_ext == 2) ? "JOINT STEREO MS" :
                   (hdr->mode_ext == 1) ? "JOINT STEREO IS" : "JOINT STEREO";
    }
    /* Transport state, flush right: compute state_x first so left info chips never overlap it */
    const char *state = (now < g_osd_until) ? g_osd : picking ? "CHOOSING FILE" : paused ? "PAUSED" : "   PLAYING";
    int state_x = text_x + text_w - SMALL_W(state) - 12;
    g_clip = (GuiRect){ text_x, oy + 94, (state_x - 4 > text_x) ? state_x - 4 - text_x : 0, 18 };
    int chip_x = gui_chip(text_x, oy + 96, trk->kind, C_MUTED, 0);
    chip_x = gui_chip(chip_x, oy + 96, kbps, C_DIM, 0);
    chip_x = gui_chip(chip_x, oy + 96, khz, C_DIM, 0);
    chip_x = gui_chip(chip_x, oy + 96, mode, C_PINK, 0);
    if (g_replay_gain && (trk->has_replay_gain || trk->tags.has_album_gain)) {
        int album = (g_replay_gain == RG_ALBUM && trk->tags.has_album_gain) || (!trk->has_replay_gain && trk->tags.has_album_gain);
        char rg_buf[20];
        snprintf(rg_buf, sizeof(rg_buf), "%s %+.1fDB", album ? "RGA" : "RG", album ? trk->tags.album_gain : trk->replay_gain);
        chip_x = gui_chip(chip_x, oy + 96, rg_buf, C_CYAN, 0);
    }
    g_clip = FULL_CLIP;
    if (state == g_osd) gui_chip(state_x, oy + 96, state, C_CYAN, 1);
    else if (picking) gui_chip(state_x, oy + 96, state, C_CYAN, 0);
    else if (paused) {
        gui_chip(state_x, oy + 96, state, C_YELLOW, 0);
        if ((tick >> 3) & 1) gui_rect(state_x + 2, oy + 98, SMALL_W(state) + 8, 10, C_PANEL_LO);
    } else {
        gui_chip(state_x, oy + 96, state, C_YELLOW, 1);
        static const int METER_BANDS[3] = { 1, 6, 14 };
        for (int i = 0; i < 3; i++) {
            int mh = 1 + (int)(g_spec_bar[METER_BANDS[i]] * 7.0f / SPEC_SEGS);
            gui_rect(state_x + 6 + i * 4, oy + 96 + 11 - mh, 2, mh, C_OUTLINE);
        }
    }

    int rate = hdr->sample_rate ? hdr->sample_rate : 44100;
    int cur_sec = (int)((cur_frame * 1152.0) / rate), tot_sec = (int)((total_frames * 1152.0) / rate);
    if (g_help_open) {
        gui_help();
    } else if (g_info_open) {
        gui_info_panel(trk, hdr);
    } else if (g_lyrics_open) {
        gui_lyrics(file_seconds(trk, cur_frame, rate), total_frames > 0 ? (double)cur_frame / total_frames : 0.0);
    } else if (g_conv.open) {
        gui_converter(trk, tick);
    } else if (g_libp.open) {
        gui_library(track);
    } else if (g_pl_open) {
        gui_playlist(cur_sec);
    } else if (g_fbrowse.open) {
        gui_file_browser();
    } else if (g_eq_open) {
        gui_equalizer();
    } else {
        /* Left Panel: the active visualizer, or the cover at its biggest */
        if (g_albumart.ok && g_albumart.show_big) gui_cover_panel(trk);
        else                                      gui_visualizer_panel(dec, hdr, paused);

        /* Right Panel: oscilloscope with phosphor afterglow */
        gui_panel(ox + 364, oy + 132, 344, 100, C_PANEL, C_PANEL_HI, 8);
        gui_heading(ox + 376, oy + 143, 320, "WAVEFORM", trk->format == FMT_MP3 ? "IMDCT > PCM OUT" : "PCM OUT");
        gui_screen(ox + 374, oy + 158, 324, 66);
        const int cy = oy + 191;
        for (int gx = ox + 376; gx < ox + 696; gx += 4) gui_rect(gx, cy, 2, 2, C_SEG_OFF);
        for (int gx = ox + 416; gx < ox + 696; gx += 40)
            for (int gy = oy + 163; gy < oy + 221; gy += 6) gui_rect(gx, gy, 2, 2, C_SEG_OFF);
        /* Trigger on a rising zero crossing so steady tones stand still on the screen */
        const int16_t *pcm = dec->pcm_out;
        int nch = hdr->channels, start = 0;
        for (int i = 1; i < 480; i++)
            if (pcm[(i - 1) * nch] < 0 && pcm[i * nch] >= 0) { start = i; break; }
        memmove(trace[1], trace[0], sizeof(trace[0]) * 2);
        for (int i = 0; i < 160; i++) {
            int py = cy - pcm[(start + i * 4) * nch] / 1000;
            if (py < cy - 28) py = cy - 28;
            if (py > cy + 28) py = cy + 28;
            trace[0][i] = (int16_t)(py & ~1);
        }
        g_clip = (GuiRect){ ox + 376, oy + 160, 320, 62 };
        for (int i = 1; i < 160; i++) {
            int x0 = ox + 376 + i * 2 - 2, x1 = x0 + 2;
            gui_line(x0, trace[2][i - 1], x1, trace[2][i], C_SEG_OFF, 2);
            gui_line(x0, trace[1][i - 1], x1, trace[1][i], C_BLUE_LO, 2);
        }
        for (int i = 1; i < 160; i++)
            gui_line(ox + 375 + i * 2 - 2, trace[0][i - 1] - 1, ox + 375 + i * 2, trace[0][i] - 1, C_BLUE, 4);
        for (int i = 1; i < 160; i++)
            gui_line(ox + 376 + i * 2 - 2, trace[0][i - 1], ox + 376 + i * 2, trace[0][i], C_ICE, 2);
        g_clip = FULL_CLIP;

        /* Clock: elapsed time on a seven-segment LCD (blinking while paused), telemetry beside it */
        gui_panel(ox + 364, oy + 240, 344, 70, C_PANEL, C_PANEL_HI, 8);
        gui_screen(ox + 374, oy + 250, 126, 50);
        int show = !paused || ((tick >> 3) & 1);
        int digits[4] = { cur_sec / 600 % 10, cur_sec / 60 % 10, cur_sec % 60 / 10, cur_sec % 10 };
        for (int i = 0; i < 4; i++) gui_lcd_digit(ox + 382 + i * 26 + (i >= 2 ? 10 : 0), oy + 257, show ? digits[i] : -1);
        gui_rect(ox + 434, oy + 267, 4, 4, C_YELLOW);
        gui_rect(ox + 434, oy + 279, 4, 4, C_YELLOW);

        char length[16], frames[32], row3[24], row4[24];
        fmt_time(length, sizeof(length), tot_sec);
        snprintf(frames, sizeof(frames), "%d / %d", cur_frame, total_frames);
        gui_readout(ox + 512, oy + 254, 184, "LENGTH", length, C_WHITE);
        if (trk->format == FMT_MP3) {
            snprintf(row3, sizeof(row3), "-%d B", dec->last_main_data_begin);
            snprintf(row4, sizeof(row4), "%d / %d", dec->last_global_gain, dec->last_block_type);
            gui_readout(ox + 512, oy + 266, 184, "FRAME", frames, C_CYAN);
            gui_readout(ox + 512, oy + 278, 184, "BIT RESERVOIR", row3, C_YELLOW);
            gui_readout(ox + 512, oy + 290, 184, "GAIN / BLOCK", row4, C_LIME);
        } else {
            if (trk->is_float) snprintf(row3, sizeof(row3), "32-BIT FLOAT");
            else               snprintf(row3, sizeof(row3), "%d-BIT", trk->bits);
            fmt_size(row4, sizeof(row4), (double)trk->size);
            gui_readout(ox + 512, oy + 266, 184, "BLOCK", frames, C_CYAN);
            gui_readout(ox + 512, oy + 278, 184, "BIT DEPTH", row3, C_YELLOW);
            gui_readout(ox + 512, oy + 290, 184, "FILE SIZE", row4, C_LIME);
        }
    }

    float loop_a, loop_b;
    loop_ends(total_frames, &loop_a, &loop_b);
    gui_seekbar(&R_SEEK, (total_frames > 0) ? (float)cur_frame / (float)total_frames : 0.0f, tot_sec, loop_a, loop_b);
    gui_playback_modes();

    /* Bottom transport bar: the play button is the one bright control */
    char conv_label[16];
    if (g_conv.state == CONV_RUNNING) snprintf(conv_label, sizeof(conv_label), "%d%%", conv_overall(&g_conv) / 10);
    else                              snprintf(conv_label, sizeof(conv_label), "CONVERT");
    gui_control(&R_PREV, &BTN_DARK, &ICON_PREV, "PREV", C_ICE, "P");
    gui_control(&R_PLAY, &BTN_YELLOW, paused ? &ICON_PLAY : &ICON_PAUSE, paused ? "PLAY" : "PAUSE", C_OUTLINE, "SPACE");
    gui_control(&R_NEXT, &BTN_DARK, &ICON_NEXT, "NEXT", C_ICE, "N");
    gui_control(&R_OPEN, g_fbrowse.open ? &BTN_LIT : &BTN_DARK, &ICON_EJECT, "OPEN", C_CYAN, "O");
    gui_control(&R_LIST, g_pl_open ? &BTN_LIT : &BTN_DARK, &ICON_LIST, "LIST", C_YELLOW, "L");
    gui_control(&R_EQ, g_eq_open ? &BTN_LIT : &BTN_DARK, &ICON_EQ, "EQ", C_CYAN, "E");
    gui_control(&R_CONV, g_conv.open ? &BTN_LIT : &BTN_DARK, &ICON_CONVERT, conv_label, C_LIME, "C");
    gui_control(&R_QUIT, &BTN_DARK, &ICON_POWER, NULL, C_PINK, "Q");

    /* The art breaks out of the frame: helmet over the top-right edge, the
     * turning Earth on the top-left corner, a moon boulder over the bottom-right,
     * sparkles in the margin. Sparkles only change color and the Earth keeps its
     * disc, so the window shape taken from frame one holds. */
    int step = (int)(anim_time * 10.0);
    if (step != earth_step) {
        earth_step = step;
        art_earth((float)fmod(anim_time * 0.25, 2.0 * M_PI), earth);
    }
    gui_sprite(&SPR_HERO, ox + 480, oy + 132 - SPR_HERO.h * 2, 2);
    gui_bitmap(earth, EARTH_D + 2, EARTH_D + 2, ox - 20, oy - 24, 2);
    gui_bitmap(g_dish, DISH_W + 2, DISH_H + 2, ox + 640, oy + 400, 2);
    /* the beacon (outline offset of one sprite pixel) blinks pink */
    gui_rect(ox + 640 + (g_dish_led_x + 1) * 2, oy + 400 + (g_dish_led_y + 1) * 2, 2, 2, (tick % 20 < 3) ? C_PINK : (tick % 20 < 5) ? C_RED_LO : METAL[3]);
    static const int16_t SPARKLES[5][2] = {
        { 64, -30 }, { 330, -40 }, { -18, 214 }, { PANEL_W + 16, 262 }, { 210, PANEL_H + 24 }
    };
    for (int i = 0; i < 5; i++) {
        int t = (int)((tick / 4 + i * 5) % 12);
        gui_sparkle(ox + SPARKLES[i][0], oy + SPARKLES[i][1], 4, t < 6 ? C_WHITE : C_CYAN, t < 3 ? C_PINK : C_WHITE);
    }

    /* A drag over the window: what letting go will do */
    if (g_dnd_over) {
        const char *text = g_pl_open ? "DROP TO ADD TO THE LIST" : "DROP TO PLAY";
        int w = TEXT_W(text, 2) + 28, x = ox + (PANEL_W - w) / 2, y = oy + 190;
        for (int i = 0; i < 2; i++) {
            gui_rect(ox + 6 + i * 2, oy + 6 + i * 2, PANEL_W - 12 - i * 4, 2, C_YELLOW);
            gui_rect(ox + 6 + i * 2, oy + PANEL_H - 8 - i * 2, PANEL_W - 12 - i * 4, 2, C_YELLOW);
            gui_rect(ox + 6 + i * 2, oy + 6 + i * 2, 2, PANEL_H - 12 - i * 4, C_YELLOW);
            gui_rect(ox + PANEL_W - 8 - i * 2, oy + 6 + i * 2, 2, PANEL_H - 12 - i * 4, C_YELLOW);
        }
        gui_rect(x, y, w, 36, C_OUTLINE);
        gui_rect(x + 2, y + 2, w - 4, 32, C_YELLOW);
        gui_text(x + 14, y + 11, text, C_OUTLINE, 2);
    }
}

/* The minimized player, a single row: transport, title, seek bar, time, a small
 * spectrum, and buttons to open a file, restore the full player, or quit */
void render_bar_frame(const Mp3Decoder *dec, const Track *trk, int cur_frame, int total_frames,
                             int sample_rate, int paused) {
    double now = now_seconds();
    unsigned tick = (unsigned)(now * 20.0);
    if (g_pressed_frames > 0) g_pressed_frames--;
    spectrum_update(dec);
    memset(g_fb, 0, sizeof(uint32_t) * GUI_W * BAR_H);

    gui_rect(2, 0, BAR_W - 4, BAR_H, C_OUTLINE);
    gui_rect(0, 2, BAR_W, BAR_H - 4, C_OUTLINE);
    gui_rect(2, 2, BAR_W - 4, BAR_H - 4, C_RIM_LO);
    gui_dither_vgrad(4, 4, BAR_W - 8, BAR_H - 8, C_VOID, C_TITLEBAR);
    gui_rect(4, BAR_H - 6, BAR_W - 8, 2, C_YELLOW);
    static uint32_t earth[(EARTH_D + 2) * (EARTH_D + 2)];
    art_earth((float)fmod(now * 0.25, 2.0 * M_PI), earth);
    gui_bitmap(earth, EARTH_D + 2, EARTH_D + 2, 7, 6, 1);

    gui_control(&RB_PREV, &BTN_DARK, &ICON_PREV, NULL, C_ICE, NULL);
    gui_control(&RB_PLAY, &BTN_YELLOW, paused ? &ICON_PLAY : &ICON_PAUSE, NULL, C_OUTLINE, NULL);
    gui_control(&RB_NEXT, &BTN_DARK, &ICON_NEXT, NULL, C_ICE, NULL);

    int rate = sample_rate ? sample_rate : 44100;
    int cur_sec = (int)((cur_frame * 1152.0) / rate), tot_sec = (int)((total_frames * 1152.0) / rate);
    /* With lyrics on, the line being sung stands in for the title */
    int sung = (g_lyrics_open && g_lyrics.synced) ? lyrics_at(&g_lyrics, file_seconds(trk, cur_frame, rate)) : -1;
    char line[256] = "";
    if (sung >= 0) utf8_copy((const uint8_t *)g_lyrics.line[sung].text, strlen(g_lyrics.line[sung].text), line, sizeof(line));
    if (SMALL_W(line) > 364) {   /* too long even small: cut at a space on a UTF-8 boundary, with an ellipsis */
        size_t pos = gui_fit(line, 364 - 3 * 6, 0), sp = pos;
        while (sp > 0 && line[sp] != ' ') sp--;
        if (sp > 20) pos = sp;
        if (pos > sizeof(line) - 4) pos = sizeof(line) - 4;
        snprintf(line + pos, sizeof(line) - pos, "...");
    }
    char bar_title[320];
    if (trk->tags.title[0] && trk->tags.artist[0])
        snprintf(bar_title, sizeof(bar_title), "%s - %s", trk->tags.artist, trk->tags.title);
    else if (trk->tags.title[0])
        snprintf(bar_title, sizeof(bar_title), "%s", trk->tags.title);
    else
        snprintf(bar_title, sizeof(bar_title), "%s", trk->title);
    if (now < g_osd_until) gui_text(164, 9, g_osd, C_YELLOW, 1);
    else if (line[0] && TEXT_W(line, 1) <= 364) gui_text(164, 9, line, C_YELLOW, 1);
    else if (line[0]) gui_small(164, 9, line, C_YELLOW);
    else gui_marquee(164, 9, 364, bar_title, C_WHITE, 1, (tick % 120 < 2) ? 2 : 1, tick);
    float loop_a, loop_b;
    loop_ends(total_frames, &loop_a, &loop_b);
    gui_seekbar(&RB_SEEK, (total_frames > 0) ? (float)cur_frame / (float)total_frames : 0.0f, tot_sec, loop_a, loop_b);
    char now_str[16], total[20];
    fmt_time(now_str, sizeof(now_str), cur_sec);
    fmt_time(total, sizeof(total), tot_sec);
    int show = !paused || ((tick >> 3) & 1);
    if (show) gui_small(454, 28, now_str, C_WHITE);
    gui_small(454 + SMALL_W(now_str) + 2, 28, "/", C_MUTED);
    gui_small(454 + SMALL_W(now_str) + 10, 28, total, C_DIM);

    /* Twelve-band LED spectrum: each column shows the louder of two subbands */
    gui_screen(536, 6, 76, 32);
    for (int b = 0; b < 12; b++) {
        float v = fmaxf(g_spec_bar[2 * b], g_spec_bar[2 * b + 1]) * 9.0f / SPEC_SEGS;
        int lit = (int)(v + 0.5f);
        for (int k = 0; k < 9; k++) {
            uint32_t col = (k >= lit) ? C_SEG_OFF : (k >= 7) ? C_PINK : (k >= 5) ? C_ICE : (k >= 3) ? C_CYAN : C_BLUE;
            gui_rect(540 + b * 6, 33 - k * 3, 4, 2, col);
        }
    }
    gui_control(&RB_OPEN, &BTN_DARK, &ICON_EJECT, NULL, C_CYAN, NULL);
    gui_control(&RB_RESTORE, &BTN_DARK, &ICON_RESTORE, NULL, C_ICE, NULL);
    gui_control(&RB_CLOSE, &BTN_RED, &ICON_CLOSE, NULL, C_WHITE, NULL);
    if (g_dnd_over) {
        gui_rect(2, 2, BAR_W - 4, 2, C_YELLOW);
        gui_rect(2, BAR_H - 4, BAR_W - 4, 2, C_YELLOW);
    }
}

char g_tui_buf[8192];

/* The columns a character takes in a terminal: two for Japanese, Chinese and Korean ones
 * and for emoji, none for a mark on the one before */
static int tui_columns(uint32_t cp) {
    if ((cp >= 0x0300 && cp <= 0x036F) || cp == 0x3099 || cp == 0x309A || (cp >= 0x1160 && cp <= 0x11FF)) return 0;
    return (cp >= 0x1100 && cp <= 0x115F) || cjk_width(cp) == CJK_SIZE || (cp >= 0x1F300 && cp <= 0x1FAFF) ? 2 : 1;
}

/* Sanitize untrusted UTF-8 text for terminal display: strips C0/C1 control codes
 * (blocking ANSI/OSC escape injection) and truncates cleanly on whole code points, to
 * max_cols columns. Returns the columns it takes. */
static int tui_sanitize(const char *src, char *out, size_t out_max, int max_cols) {
    size_t n = 0;
    int cols = 0;
    const uint8_t *p = (const uint8_t *)src;
    while (*p && n + 1 < out_max) {
        uint8_t c = *p;
        if (c < 0x80) {
            p++;
            if (c < 0x20 || c == 0x7F) continue; /* strip ESC, CR, LF, BEL, DEL, etc. */
            if (cols + 1 > max_cols) break;
            out[n++] = (char)c;
            cols++;
            continue;
        }
        int extra = (c >= 0xC2 && c < 0xE0) ? 1 : (c >= 0xE0 && c < 0xF0) ? 2 : (c >= 0xF0 && c < 0xF5) ? 3 : -1;
        int ok = extra > 0;
        for (int k = 1; ok && k <= extra; k++) ok = (p[k] & 0xC0) == 0x80;
        if (ok && extra == 1 && c == 0xC2 && p[1] < 0xA0) { p += 2; continue; } /* C1 controls U+0080..U+009F */
        if (!ok) { p++; continue; }
        const char *q = (const char *)p;
        int w = tui_columns(gui_utf8_next(&q));
        if (n + (size_t)extra + 1 >= out_max || cols + w > max_cols) break;
        for (int k = 0; k <= extra; k++) out[n++] = (char)p[k];
        p += extra + 1;
        cols += w;
    }
    out[n] = '\0';
    return cols;
}

/* Readable ANSI terminal view for headless / SSH fallback (mode 3) */
void render_tui_frame(const Mp3Decoder *dec, const Mp3FrameHeader *hdr, const Track *trk,
                      int cur_frame, int total_frames, int paused) {
    spectrum_update(dec);
    vu_update(dec, hdr->channels);
    double now = now_seconds();
    int rate = hdr->sample_rate ? hdr->sample_rate : 44100;
    int cur_sec = (int)((cur_frame * 1152.0) / rate), tot_sec = (int)((total_frames * 1152.0) / rate);
    float progress = (total_frames > 0) ? (float)cur_frame / (float)total_frames : 0.0f;
    if (progress < 0.0f) progress = 0.0f;
    if (progress > 1.0f) progress = 1.0f;

    char modes[64], ctime[16], ttime[16], khz[16];
    char s_title[320], s_artist[320], s_album[320];
    modes_text(modes, sizeof(modes));
    fmt_time(ctime, sizeof(ctime), cur_sec);
    fmt_time(ttime, sizeof(ttime), tot_sec);
    if (rate % 1000) snprintf(khz, sizeof(khz), "%d.%d kHz", rate / 1000, rate % 1000 / 100);
    else             snprintf(khz, sizeof(khz), "%d kHz", rate / 1000);

    const char *raw_title = trk->tags.title[0] ? trk->tags.title : trk->title;
    const char *raw_artist = trk->tags.artist[0] ? trk->tags.artist : trk->artist;
    const char *raw_album = trk->tags.album;
    tui_sanitize(raw_title[0] ? raw_title : "NO TRACK LOADED", s_title, sizeof(s_title), 76);
    tui_sanitize(raw_artist, s_artist, sizeof(s_artist), raw_album[0] ? 36 : 76);
    tui_sanitize(raw_album, s_album, sizeof(s_album), 36);
    const char *status = (now < g_osd_until) ? g_osd : paused ? "PAUSED" : "PLAYING";
    const char *status_col = (now < g_osd_until) ? "36" : paused ? "33" : "32";

    size_t n = 0, cap = sizeof(g_tui_buf);
#define TUI(...) do { \
        if (n < cap) { \
            int w_ = snprintf(g_tui_buf + n, cap - n, __VA_ARGS__); \
            if (w_ > 0) n = (n + (size_t)w_ < cap) ? n + (size_t)w_ : cap - 1; \
        } \
    } while (0)
    TUI("\033[H");
    TUI("\033[1;36m MP3 PLAYER\033[0m  \033[1;%sm[%s]\033[0m", status_col, status);
    if (modes[0]) TUI("  \033[33m%s\033[0m", modes);
    TUI("\033[K\n");
    TUI("\033[90m ──────────────────────────────────────────────────────────────────────────────\033[0m\033[K\n");

    TUI(" \033[1;97m%s\033[0m\033[K\n", s_title[0] ? s_title : "NO TRACK LOADED");
    if (s_artist[0] && s_album[0]) TUI(" \033[36m%s\033[0m \033[90m—\033[0m \033[33m%s\033[0m\033[K\n", s_artist, s_album);
    else if (s_artist[0])          TUI(" \033[36m%s\033[0m\033[K\n", s_artist);
    else                           TUI(" \033[90mUnknown Artist\033[0m\033[K\n");

    int kbps = trk->path[0] ? trk->kbps : hdr->bitrate / 1000;
    TUI(" \033[90m%s  •  %d kbps  •  %s  •  %s", trk->kind, kbps, khz, hdr->channels == 1 ? "MONO" : "STEREO");
    if (g_pl.n > 0 && g_pl.cur >= 0) TUI("  •  Track %d / %d", g_pl.cur + 1, g_pl.n);
    if (g_replay_gain && (trk->has_replay_gain || trk->tags.has_album_gain)) {
        int alb = (g_replay_gain == RG_ALBUM && trk->tags.has_album_gain) || (!trk->has_replay_gain && trk->tags.has_album_gain);
        TUI("  •  %s %+.1f dB", alb ? "RGA" : "RG", alb ? trk->tags.album_gain : trk->replay_gain);
    }
    TUI("\033[0m\033[K\n\033[K\n");

    /* Compact visualizer: 32-band spectrum or stereo VU meters (toggle with W) */
    if (g_viz_mode == VIZ_VU) {
        static const char *const CH_LBL[2] = { "L", "R" };
        for (int ch = 0; ch < 2; ch++) {
            float db = (g_vu_rms[ch] > 1e-5f) ? 20.0f * log10f(g_vu_rms[ch]) : -60.0f;
            float pk_db = (g_vu_peak[ch] > 1e-5f) ? 20.0f * log10f(g_vu_peak[ch]) : -60.0f;
            int lit = (int)((db + 48.0f) / 48.0f * 50.0f + 0.5f);
            int pk = (int)((pk_db + 48.0f) / 48.0f * 50.0f + 0.5f);
            if (lit < 0) lit = 0;
            if (lit > 50) lit = 50;
            if (pk < 0) pk = 0;
            if (pk > 50) pk = 50;
            TUI("  \033[1;36m%s\033[0m [", CH_LBL[ch]);
            for (int k = 0; k < 50; k++) {
                if (k < lit) {
                    const char *col = (k >= 44) ? "95" : (k >= 36) ? "33" : (k >= 22) ? "36" : "34";
                    TUI("\033[%sm█\033[0m", col);
                } else if (k == pk - 1 && pk > 0) {
                    TUI("\033[1;97m│\033[0m");
                } else {
                    TUI("\033[90m░\033[0m");
                }
            }
            if (db <= -59.0f) TUI("] \033[90m -inf dB\033[0m\033[K\n");
            else              TUI("] \033[37m%+5.1f dB\033[0m\033[K\n", db);
        }
        TUI("\033[K\n\033[K\n");
    } else {
        static const char *const BLK[9] = { " ", "▁", "▂", "▃", "▄", "▅", "▆", "▇", "█" };
        for (int row = 3; row >= 0; row--) {
            TUI("  ");
            for (int sb = 0; sb < 32; sb++) {
                float h = g_spec_bar[sb] * (32.0f / SPEC_SEGS);
                int level = (int)(h - row * 8.0f + 0.5f);
                if (level < 0) level = 0;
                if (level > 8) level = 8;
                const char *col = (row == 3) ? "95" : (row == 2) ? "96" : (row == 1) ? "36" : "34";
                TUI("\033[%sm%s%s", col, BLK[level], BLK[level]);
            }
            TUI("\033[0m\033[K\n");
        }
    }
    TUI("\033[K\n");

    /* Progress bar with optional A-B loop markers */
    const int bar_w = 52;
    int pos = (int)(progress * bar_w);
    if (pos > bar_w) pos = bar_w;
    float la, lb;
    loop_ends(total_frames, &la, &lb);
    int ma = (la >= 0.0f) ? (int)(la * bar_w) : -1;
    int mb = (lb >= 0.0f) ? (int)(lb * bar_w) : -1;
    TUI(" \033[1;33m%s\033[0m [", ctime);
    for (int i = 0; i < bar_w; i++) {
        if (i == pos)                TUI("\033[1;33m●\033[0m");
        else if (i == ma || i == mb) TUI("\033[1;35m│\033[0m");
        else if (i < pos)            TUI("\033[36m━\033[0m");
        else                         TUI("\033[90m─\033[0m");
    }
    TUI("] \033[37m%s\033[0m\033[K\n", ttime);

    /* Volume, Repeat, Shuffle */
    int vfill = g_muted ? 0 : (g_volume * 14 + 50) / 100;
    TUI(" VOL [");
    for (int i = 0; i < 14; i++) TUI("%s", i < vfill ? "\033[36m█\033[0m" : "\033[90m░\033[0m");
    if (g_muted) TUI("] \033[35mMUTED\033[0m");
    else         TUI("] \033[37m%3d%%\033[0m", g_volume);
    TUI("   REPEAT: \033[%sm%-3s\033[0m   SHUFFLE: \033[%sm%-3s\033[0m\033[K\n",
        g_repeat ? "36" : "90", g_repeat == REPEAT_ONE ? "ONE" : g_repeat == REPEAT_ALL ? "ALL" : "OFF",
        g_shuffle ? "36" : "90", g_shuffle ? "ON" : "OFF");

    /* Compact playlist view when L is toggled, else synced lyric line */
    if (g_pl_open && g_pl.n > 0) {
        TUI("\033[90m ── PLAYLIST (%d tracks) ─────────────────────────────────────────────────────\033[0m\033[K\n", g_pl.n);
        int rows = 6;
        int focus = (g_pl_sel >= 0 && g_pl_sel < g_pl.n) ? g_pl_sel : (g_pl.cur >= 0 ? g_pl.cur : 0);
        int start = focus - rows / 2;
        if (start > g_pl.n - rows) start = g_pl.n - rows;
        if (start < 0) start = 0;
        for (int i = start; i < start + rows && i < g_pl.n; i++) {
            char slbl[256], dur[16] = "--:--";
            int cols = tui_sanitize(g_pl.it[i].label, slbl, sizeof(slbl), 58);
            if (g_pl.it[i].secs >= 0) fmt_time(dur, sizeof(dur), g_pl.it[i].secs);
            int is_cur = (i == g_pl.cur), is_sel = (i == focus);
            TUI(" %s%3d. %s%*s %s\033[0m\033[K\n",
                is_cur ? "\033[1;33m▶" : is_sel ? "\033[1;36m›" : "\033[37m ",
                i + 1, slbl, 58 - cols, "", dur);
        }
    } else if (g_lyrics.n > 0 && g_lyrics.synced) {
        int li = lyrics_at(&g_lyrics, file_seconds(trk, cur_frame, rate));
        if (li >= 0) {
            char s_lyric[320];
            tui_sanitize(g_lyrics.line[li].text, s_lyric, sizeof(s_lyric), 74);
            TUI("\033[K\n \033[3;97m♪ %s\033[0m\033[K\n", s_lyric);
        } else {
            TUI("\033[K\n\033[K\n");
        }
    } else {
        TUI("\033[K\n\033[K\n");
    }

    TUI("\033[90m ──────────────────────────────────────────────────────────────────────────────\033[0m\033[K\n");
    TUI(" [SPACE] Play/Pause  [←/→] Seek  [P/N] Prev/Next  [+/-] Vol  [V] Mute  [L] List\033[K\n");
    TUI(" [R] Repeat  [S] Shuffle  [G] RG  [W] Viz  [Z] Sleep  [B] A-B  [[/]] Speed  [Q]\033[K\n\033[J");
#undef TUI
}

