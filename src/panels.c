/* The panels drawn over the visualizers: the equalizer, the spectrum, the big cover, the converter, the lyrics and the keys */
#include "panels.h"
#include "cjk.h"
#include "controls.h"
#include "convert.h"
#include "cover.h"
#include "gui.h"
#include "lyrics.h"
#include "mp3enc.h"
#include "sound.h"
#include "tags.h"

int g_eq_open = 0;
int g_eq_sel_band = 0;
int g_eq_drag = -1;
int g_eq_saving = 0;

/* The sliders: the first one's middle, and the way from one to the next */
#define EQ_X0   63
#define EQ_STEP 66

GuiRect eq_band_rect(int band) {
    return (GuiRect)PANEL_RECT(EQ_X0 - 26 + band * EQ_STEP, 160, 52, 120);
}

int eq_gain_at(int y) {
    int gain = (PANEL_Y + 222 - y) * 12 / 44;
    return gain > 12 ? 12 : gain < -12 ? -12 : gain;
}

void gui_equalizer(void) {
    const int ox = PANEL_X, oy = PANEL_Y;
    gui_panel(ox + 12, oy + 132, 696, 178, C_PANEL, C_PANEL_HI, 8);
    gui_heading(ox + 24, oy + 140, 164, "EQUALIZER", g_eq.enabled ? "10 BANDS" : "BYPASSED");

    int push = gui_button(&R_EQ_BYPASS, g_eq.enabled ? &BTN_LIT : &BTN_DARK);
    gui_text(R_EQ_BYPASS.x + 8 + push, R_EQ_BYPASS.y + 4 + push, g_eq.enabled ? "EQ: ON" : "BYPASS", g_eq.enabled ? C_YELLOW : C_MUTED, 1);

    push = gui_button(&R_EQ_FLAT, &BTN_DARK);
    gui_text(R_EQ_FLAT.x + 8 + push, R_EQ_FLAT.y + 4 + push, "FLAT", C_ICE, 1);

    /* The preset the bands stand at is lit; of the user's, an empty one is dim, and all
     * of them wait in yellow for SAVE */
    push = gui_button(&R_EQ_SAVE, g_eq_saving ? &BTN_YELLOW : &BTN_DARK);
    gui_text(R_EQ_SAVE.x + (R_EQ_SAVE.w - TEXT_W("SAVE", 1)) / 2 + push, R_EQ_SAVE.y + 4 + push, "SAVE", g_eq_saving ? C_OUTLINE : C_LIME, 1);
    for (int i = 0; i < EQ_USER; i++) {
        const char name[3] = { 'M', (char)('1' + i), '\0' };
        int set = g_eq_user[i].set;
        push = gui_button(&R_EQ_USER[i], set && eq_is_set_to(g_eq_user[i].gain_db) ? &BTN_LIT : &BTN_DARK);
        gui_text(R_EQ_USER[i].x + (R_EQ_USER[i].w - TEXT_W(name, 1)) / 2 + push, R_EQ_USER[i].y + 4 + push, name,
                 g_eq_saving ? C_YELLOW : set ? C_CYAN : C_MUTED, 1);
    }

    for (int p = 0; p < EQ_PRESETS; p++) {
        push = gui_button(&R_EQ_PRESET[p], eq_is_set_to(EQ_PRESET[p].gain_db) ? &BTN_LIT : &BTN_DARK);
        gui_text(R_EQ_PRESET[p].x + (R_EQ_PRESET[p].w - TEXT_W(EQ_PRESET[p].name, 1)) / 2 + push,
                 R_EQ_PRESET[p].y + 4 + push, EQ_PRESET[p].name, C_CYAN, 1);
    }

    push = gui_button(&R_EQ_CLOSE, &BTN_DARK);
    gui_icon(&ICON_CLOSE, R_EQ_CLOSE.x + 7 + push, R_EQ_CLOSE.y + 3 + push, C_ICE, 2);

    gui_screen(ox + 22, oy + 156, 676, 148);
    gui_line(ox + 30, oy + 222, ox + 690, oy + 222, C_SEG_OFF, 2);

    for (int b = 0; b < EQ_BANDS; b++) {
        int cx = ox + EQ_X0 + b * EQ_STEP;
        GuiRect hit = eq_band_rect(b);
        int hover = gui_hover(&hit) || (g_eq_drag == b) || (g_eq_sel_band == b);

        gui_rect(cx - 2, oy + 172, 4, 100, C_OUTLINE);
        gui_rect(cx - 1, oy + 173, 2, 98, C_SEG_OFF);
        gui_rect(cx - 6, oy + 221, 12, 2, C_MUTED);

        char val_str[16];
        int gain = g_eq.gain_db[b];
        if (gain > 0) snprintf(val_str, sizeof(val_str), "+%d DB", gain);
        else if (gain < 0) snprintf(val_str, sizeof(val_str), "%d DB", gain);
        else snprintf(val_str, sizeof(val_str), " 0 DB");
        uint32_t val_col = !g_eq.enabled ? C_MUTED : (gain > 0) ? C_PINK : (gain < 0) ? C_CYAN : C_ICE;
        gui_small(cx - SMALL_W(val_str) / 2, oy + 160, val_str, val_col);

        int hy = oy + 222 - (gain * 44 / 12) - 6;
        uint32_t handle_col = !g_eq.enabled ? C_PANEL_LO : hover ? C_PANEL_HOV : C_PANEL;
        uint32_t handle_rim = !g_eq.enabled ? C_SEG_OFF : hover ? C_YELLOW : C_RIM;
        gui_rect(cx - 16, hy, 32, 12, C_OUTLINE);
        gui_rect(cx - 15, hy + 1, 30, 10, handle_col);
        gui_rect(cx - 15, hy + 1, 30, 1, handle_rim);
        gui_rect(cx - 15, hy + 10, 30, 1, C_SHADOW);
        gui_rect(cx - 8, hy + 3, 2, 6, handle_rim);
        gui_rect(cx - 2, hy + 3, 4, 6, hover ? C_YELLOW : C_ICE);
        gui_rect(cx + 6, hy + 3, 2, 6, handle_rim);

        gui_text(cx - TEXT_W(EQ_LABELS[b], 1) / 2, oy + 284, EQ_LABELS[b], hover ? C_YELLOW : C_DIM, 1);
    }
}

/* Left panel, usual view: 32-band polyphase spectrum as LED columns with falling peak caps */
void gui_spectrum_panel(void) {
    const int ox = PANEL_X, oy = PANEL_Y;
    gui_panel(ox + 12, oy + 132, 344, 178, C_PANEL, C_PANEL_HI, 8);
    gui_heading(ox + 24, oy + 143, 320, "SPECTRUM", "32 POLYPHASE SUBBANDS");
    gui_screen(ox + 22, oy + 158, 324, 142);
    const int base = oy + 296;
    for (int sb = 0; sb < 32; sb++) {
        int lit = (int)(g_spec_bar[sb] + 0.5f), pk = (int)(g_spec_peak[sb] + 0.5f);
        int cap = (pk > lit) ? pk - 1 : lit;
        int bx = ox + 25 + sb * 10;
        for (int k = 0; k < SPEC_SEGS; k++) {
            uint32_t col = C_SEG_OFF;
            if (k < lit) col = (k >= 18) ? C_PINK : (k >= 13) ? C_ICE : (k >= 7) ? C_CYAN : C_BLUE;
            else if (k == cap && pk > 0) col = C_YELLOW;
            gui_rect(bx, base - k * 6 - 4, 8, 4, col);
        }
    }
}

/* Stereo VU meters with dBFS scale, peak hold, and stereo phase correlation bar */
static void gui_vu_panel(void) {
    const int ox = PANEL_X, oy = PANEL_Y;
    gui_panel(ox + 12, oy + 132, 344, 178, C_PANEL, C_PANEL_HI, 8);
    gui_heading(ox + 24, oy + 143, 320, "STEREO VU", "RMS + PEAK DBFS");
    gui_screen(ox + 22, oy + 158, 324, 142);

    static const char *const CH_NAME[2] = { "L", "R" };
    const int segs = 36, bx0 = ox + 52;
    /* dB scale ticks across top: -42 to 0 dB */
    static const struct { const char *lbl; float db; } TICKS[] = {
        { "-40", -40.0f }, { "-24", -24.0f }, { "-12", -12.0f }, { "-6", -6.0f }, { "0", 0.0f }
    };
    for (size_t i = 0; i < sizeof(TICKS) / sizeof(TICKS[0]); i++) {
        float frac = (TICKS[i].db + 48.0f) / 48.0f;
        int tx = bx0 + (int)(frac * (segs * 7 - 2));
        gui_small(tx - SMALL_W(TICKS[i].lbl) / 2, oy + 166, TICKS[i].lbl, TICKS[i].db >= -3.0f ? C_PINK : C_MUTED);
        gui_rect(tx, oy + 175, 2, 4, C_PANEL_HI);
    }

    for (int ch = 0; ch < 2; ch++) {
        int ry = oy + 186 + ch * 36;
        float db = (g_vu_rms[ch] > 1e-5f) ? 20.0f * log10f(g_vu_rms[ch]) : -60.0f;
        float pk_db = (g_vu_peak[ch] > 1e-5f) ? 20.0f * log10f(g_vu_peak[ch]) : -60.0f;
        int lit = (int)((db + 48.0f) / 48.0f * segs + 0.5f);
        int pk = (int)((pk_db + 48.0f) / 48.0f * segs + 0.5f);
        if (lit < 0) lit = 0;
        if (lit > segs) lit = segs;
        if (pk < 0) pk = 0;
        if (pk > segs) pk = segs;

        gui_text(ox + 32, ry + 5, CH_NAME[ch], C_CYAN, 1);
        for (int k = 0; k < segs; k++) {
            uint32_t col = C_SEG_OFF;
            if (k < lit) col = (k >= 32) ? C_PINK : (k >= 27) ? C_YELLOW : (k >= 16) ? C_CYAN : C_BLUE;
            else if (k == pk - 1 && pk > 0) col = C_WHITE;
            gui_rect(bx0 + k * 7, ry, 5, 18, col);
        }
        char db_str[16];
        if (db <= -59.0f) snprintf(db_str, sizeof(db_str), "-INF DB");
        else              snprintf(db_str, sizeof(db_str), "%+5.1f DB", db);
        gui_small(bx0 + segs * 7 - SMALL_W(db_str), ry + 21, db_str, db >= -3.0f ? C_PINK : C_DIM);
    }

    /* Stereo phase correlation bar (-1 .. 0 .. +1) */
    int cy = oy + 266;
    gui_small(ox + 32, cy + 2, "PHASE", C_MUTED);
    gui_small(bx0 - 12, cy + 2, "-", C_PINK);
    gui_small(bx0 + segs * 7 + 4, cy + 2, "+", C_LIME);
    int pw = segs * 7 - 2, mid = bx0 + pw / 2;
    gui_rect(bx0, cy + 3, pw, 8, C_PANEL_LO);
    gui_rect(mid - 1, cy + 1, 2, 12, C_MUTED);
    float c = g_vu_corr;
    if (c < -1.0f) c = -1.0f;
    if (c > 1.0f) c = 1.0f;
    int px = mid + (int)(c * (pw / 2 - 4));
    uint32_t pcol = (c < -0.2f) ? C_PINK : (c > 0.2f) ? C_LIME : C_YELLOW;
    if (px >= mid) gui_rect(mid, cy + 4, px - mid + 2, 6, pcol);
    else           gui_rect(px, cy + 4, mid - px, 6, pcol);
    gui_rect(px - 1, cy + 2, 4, 10, C_WHITE);
}

/* Scrolling waterfall spectrogram (time x 32 polyphase subbands) */
static void gui_waterfall_panel(int paused) {
    static uint8_t hist[68][32];
    static int head = 0;
    const int ox = PANEL_X, oy = PANEL_Y;
    if (!paused) {
        head = (head + 67) % 68;
        for (int sb = 0; sb < 32; sb++) {
            float v = g_spec_bar[sb] * (255.0f / SPEC_SEGS);
            if (v < 0.0f) v = 0.0f;
            if (v > 255.0f) v = 255.0f;
            hist[head][sb] = (uint8_t)v;
        }
    }
    gui_panel(ox + 12, oy + 132, 344, 178, C_PANEL, C_PANEL_HI, 8);
    gui_heading(ox + 24, oy + 143, 320, "WATERFALL", "TIME X 32 SUBBANDS");
    gui_screen(ox + 22, oy + 158, 324, 142);

    const uint32_t ramp[7] = { C_SCREEN, C_PANEL_LO, C_BLUE_LO, C_BLUE, C_CYAN, C_YELLOW, C_PINK };
    for (int row = 0; row < 68; row++) {
        int idx = (head + row) % 68;
        int py = oy + 161 + row * 2;
        for (int sb = 0; sb < 32; sb++) {
            int v = hist[idx][sb];
            int stop = (v == 0) ? 0 : 1 + (v * 5) / 255;
            if (stop > 6) stop = 6;
            uint32_t col = (v > 235) ? C_WHITE : ramp[stop];
            gui_rect(ox + 24 + sb * 10, py, 10, 2, col);
        }
    }
}

/* Lissajous X-Y stereo goniometer (Mid vertical, Side horizontal) with phosphor afterglow */
static void gui_lissajous_panel(const Mp3Decoder *dec, const Mp3FrameHeader *hdr, int paused) {
    static int16_t pts[3][256][2];
    static int has_pts = 0;
    const int ox = PANEL_X, oy = PANEL_Y;
    const int cx = ox + 184, cy = oy + 229, rad = 60;
    gui_panel(ox + 12, oy + 132, 344, 178, C_PANEL, C_PANEL_HI, 8);
    gui_heading(ox + 24, oy + 143, 320, "LISSAJOUS", "X-Y STEREO PHASE");
    gui_screen(ox + 22, oy + 158, 324, 142);

    /* Reticle: center crosshair + L/R 45-degree guide axes + diamond */
    for (int d = -rad; d <= rad; d += 4) {
        gui_rect(cx + d, cy, 2, 2, C_SEG_OFF);
        gui_rect(cx, cy + d, 2, 2, C_SEG_OFF);
        gui_rect(cx + (d * 7) / 10, cy - (d * 7) / 10, 2, 2, C_PANEL_LO);
        gui_rect(cx - (d * 7) / 10, cy - (d * 7) / 10, 2, 2, C_PANEL_LO);
    }
    gui_small(cx - 48, cy - 56, "L", C_MUTED);
    gui_small(cx + 44, cy - 56, "R", C_MUTED);
    gui_small(cx - 3, oy + 162, "M", C_MUTED);

    if (!paused || !has_pts) {
        if (has_pts) memmove(pts[1], pts[0], sizeof(pts[0]) * 2);
        int nch = (hdr->channels == 1) ? 1 : 2;
        for (int i = 0; i < 256; i++) {
            float l = dec->pcm_out[i * 2 * nch] / 32768.0f;
            float r = (nch == 2) ? dec->pcm_out[i * 2 * nch + 1] / 32768.0f : l;
            /* Rotate 45 deg: side = (r - l) * 0.707, mid = (l + r) * 0.707 */
            int px = cx + (int)((r - l) * 0.7071f * rad);
            int py = cy - (int)((l + r) * 0.7071f * rad);
            if (px < ox + 26) px = ox + 26;
            if (px > ox + 340) px = ox + 340;
            if (py < oy + 162) py = oy + 162;
            if (py > oy + 294) py = oy + 294;
            pts[0][i][0] = (int16_t)(px & ~1);
            pts[0][i][1] = (int16_t)(py & ~1);
        }
        if (!has_pts) {
            memcpy(pts[1], pts[0], sizeof(pts[0]));
            memcpy(pts[2], pts[0], sizeof(pts[0]));
            has_pts = 1;
        }
    }
    g_clip = (GuiRect){ ox + 24, oy + 160, 320, 138 };
    for (int i = 0; i < 256; i++) gui_rect(pts[2][i][0], pts[2][i][1], 2, 2, C_SEG_OFF);
    for (int i = 0; i < 256; i++) gui_rect(pts[1][i][0], pts[1][i][1], 2, 2, C_BLUE_LO);
    for (int i = 0; i < 256; i++) {
        gui_rect(pts[0][i][0] - 1, pts[0][i][1] - 1, 4, 4, C_BLUE);
        gui_rect(pts[0][i][0], pts[0][i][1], 2, 2, C_ICE);
    }
    g_clip = FULL_CLIP;
}

void gui_visualizer_panel(const Mp3Decoder *dec, const Mp3FrameHeader *hdr, int paused) {
    switch (g_viz_mode) {
        case VIZ_VU:        gui_vu_panel(); break;
        case VIZ_WATERFALL: gui_waterfall_panel(paused); break;
        case VIZ_LISSAJOUS: gui_lissajous_panel(dec, hdr, paused); break;
        default:            gui_spectrum_panel(); break;
    }
}

/* Text over up to max_lines lines of width w, broken at spaces, or beside a Japanese,
 * Chinese or Korean character, which are written without; returns the y below it */
static int gui_wrapped(int x, int y, int w, const char *text, uint32_t col, int max_lines) {
    int step = 11;
    for (const char *p = text; *p; ) if (cjk_width(gui_utf8_char(&p))) step = 13;
    for (int line = 0; line < max_lines && *text; line++) {
        const char *take_end = text + gui_fit(text, w, 1), *brk = NULL;
        if (take_end == text) gui_utf8_char(&take_end);   /* always some, however narrow */
        if (*take_end && line + 1 < max_lines) {
            for (const char *p = text; p < take_end; ) {
                const char *at = p;
                int wide = cjk_width(gui_utf8_char(&p)) > 0;
                if (*at == ' ' || (wide && at > text)) brk = at;
                if (wide) brk = p;
            }
            if (*take_end == ' ') brk = take_end;
            if (brk) take_end = brk;
        }
        size_t bytes = (size_t)(take_end - text);
        char buf[256];
        if (bytes >= sizeof(buf)) bytes = sizeof(buf) - 1;
        memcpy(buf, text, bytes);
        buf[bytes] = '\0';
        gui_text(x, y, buf, col, 1);
        y += step;
        text = take_end;
        while (*text == ' ') text++;
    }
    return y;
}

/* Left panel, cover view: the picture at its biggest and the tags beside it */
void gui_cover_panel(const Track *trk) {
    const int ox = PANEL_X, oy = PANEL_Y;
    char text[256];
    gui_panel(ox + 12, oy + 132, 344, 178, C_PANEL, C_PANEL_HI, 8);
    gui_heading(ox + 24, oy + 143, 320, "COVER", "");
    gui_screen(ox + 22, oy + 158, 140, 142);
    gui_bitmap(g_albumart.big, ART_BIG, ART_BIG, ox + 24, oy + 161, 2);
    int x = ox + 172, w = 176, y = oy + 160;

    gui_small(x, y, "TITLE", C_MUTED);
    utf8_copy((const uint8_t *)trk->tags.title, strnlen(trk->tags.title, sizeof(trk->tags.title)), text, sizeof(text));
    y = gui_wrapped(x, y + 10, w, text[0] ? text : trk->title, C_WHITE, 3) + 4;
    if (trk->tags.artist[0]) {
        gui_small(x, y, "ARTIST", C_MUTED);
        utf8_copy((const uint8_t *)trk->tags.artist, strnlen(trk->tags.artist, sizeof(trk->tags.artist)), text, sizeof(text));
        y = gui_wrapped(x, y + 10, w, text, C_CYAN, 2) + 4;
    }
    if (trk->tags.album[0]) {
        gui_small(x, y, "ALBUM", C_MUTED);
        utf8_copy((const uint8_t *)trk->tags.album, strnlen(trk->tags.album, sizeof(trk->tags.album)), text, sizeof(text));
        y = gui_wrapped(x, y + 10, w, text, C_YELLOW, 2) + 4;
    }
    if (trk->tags.track_no > 0 && y + 18 < oy + 300) {
        snprintf(text, sizeof(text), "%d", trk->tags.track_no);
        gui_readout(x, y, w, "TRACK", text, C_LIME);
    }
}

/* Rough output size: exact for PCM and CBR MP3, typical ratio for VBR MP3 and FLAC */
static double conv_estimate(const Track *t, int format, int kbps) {
    static const int VBR_EST[10] = { 245, 225, 190, 175, 165, 145, 130, 115, 100, 80 };
    double pcm = (double)t->total_samples * t->channels * (t->bits > 16 ? 3 : 2);
    if (format == FMT_MP3) {
        int rate_k = MP3_IS_VBR(kbps) ? VBR_EST[-1 - kbps] : kbps;
        return (double)t->total_samples / t->sample_rate * rate_k * 125.0;
    }
    if (format == FMT_FLAC) return (t->format == FMT_FLAC) ? (double)t->size : pcm * 0.6;
    return pcm + 64.0;
}

/* The converter: source (the playing track or chosen files), output format, MP3
 * bitrate, destination, progress */
void gui_converter(const Track *trk, unsigned tick) {
    static const char *const FMT_INFO[FMT_COUNT] = {
        "LOSSY: MUCH SMALLER FILES", "UNCOMPRESSED PCM", "UNCOMPRESSED PCM (APPLE)", "LOSSLESS: SMALLER, BIT-EXACT"
    };
    static const char *const KBPS_INFO[CONV_QUALITIES] = {
        "SPEECH", "FAIR", "GOOD", "GOOD", "VERY GOOD", "EXCELLENT", "MAXIMUM", "TRANSPARENT", "BEST"
    };
    const Converter *cv = &g_conv;
    const int ox = PANEL_X, oy = PANEL_Y, lx = ox + 26, cx = ox + 116, right = ox + 696;
    int busy = (cv->state == CONV_RUNNING), files = cv->use_files;
    int has_src = files ? cv->n_chosen > 0 : trk->path[0] != '\0';
    char buf[200], size[24];

    gui_panel(ox + 12, oy + 132, 696, 178, C_PANEL, C_PANEL_HI, 8);
    gui_heading(ox + 24, oy + 140, 640, "CONVERTER", "DECODE > ENCODE, ALL IN PLAIN C");
    int push = gui_button(&R_CV_CLOSE, &BTN_DARK);
    gui_icon(&ICON_CLOSE, R_CV_CLOSE.x + 7 + push, R_CV_CLOSE.y + 3 + push, C_ICE, 2);

    /* Source: the playing track, or a set of files from the dialog */
    gui_small(lx, oy + 164, "SOURCE", C_MUTED);
    gui_toggle(&R_CV_SRC[0], "PLAYING", !files);
    gui_toggle(&R_CV_SRC[1], "FILES", files);
    int sx = ox + 290, send = right;
    if (files) {
        push = gui_button(&R_CV_CHOOSE, &BTN_DARK);
        gui_text(R_CV_CHOOSE.x + (R_CV_CHOOSE.w - TEXT_W("CHOOSE...", 1)) / 2 + push, R_CV_CHOOSE.y + 7 + push, "CHOOSE...", C_CYAN, 1);
        send = R_CV_CHOOSE.x - 10;
    }
    if (cv->picking) {
        gui_text(sx, oy + 163, "CHOOSING FILES...", C_CYAN, 1);
    } else if (files && cv->n_chosen) {
        /* "12 FILES  name, name, ...  340.2 MB" */
        snprintf(buf, sizeof(buf), "%d FILE%s", cv->n_chosen, cv->n_chosen == 1 ? "" : "S");
        gui_text(sx, oy + 163, buf, C_WHITE, 1);
        fmt_size(size, sizeof(size), (double)cv->chosen_bytes);
        int size_x = send - SMALL_W(size), nx = sx + TEXT_W(buf, 1) + 10;
        gui_small(size_x, oy + 164, size, C_DIM);
        char names[200];
        names[0] = '\0';
        size_t n = 0;
        for (const char *p = cv->chosen; *p && n + 4 < sizeof(names); ) {
            size_t len = strcspn(p, "\n");
            const char *base = p;
            for (const char *q = p; q < p + len; q++) if (*q == '/') base = q + 1;
            const char *end = p + len, *dot = end;
            for (const char *q = base; q < end; q++) if (*q == '.') dot = q;
            if (end - dot <= 5) end = dot; /* drop the extension */
            char name[80];
            utf8_line((const uint8_t *)base, (size_t)(end - base), name, sizeof(name));
            int w = snprintf(names + n, sizeof(names) - n, "%s%s", n ? ", " : "", name);
            if (w > 0) n += ((size_t)w < sizeof(names) - n) ? (size_t)w : (sizeof(names) - n - 1);
            p += len + (p[len] == '\n');
        }
        g_clip = (GuiRect){ nx, oy + 158, size_x - nx - 10, 18 };
        gui_small(nx, oy + 164, names, C_CYAN);
        g_clip = FULL_CLIP;
    } else if (files) {
        gui_text(sx, oy + 163, "PICK SOME FILES", C_MUTED, 1);
    } else if (has_src) {
        fmt_size(size, sizeof(size), (double)trk->size);
        snprintf(buf, sizeof(buf), "%s  %s", trk->kind, size);
        int info_x = send - SMALL_W(buf);
        gui_small(info_x, oy + 164, buf, C_DIM);
        g_clip = (GuiRect){ sx, oy + 158, info_x - sx - 10, 18 };
        gui_text(sx, oy + 163, trk->title, C_WHITE, 1);
        g_clip = FULL_CLIP;
    } else {
        gui_text(sx, oy + 163, "NOTHING PLAYING: OPEN A FILE", C_PINK, 1);
    }

    gui_small(lx, oy + 192, "FORMAT", C_MUTED);
    for (int i = 0; i < FMT_COUNT; i++) gui_toggle(&R_CV_FMT[i], FMT_NAME[FMT_ORDER[i]], cv->format == FMT_ORDER[i]);
    gui_small(ox + 436, oy + 192, FMT_INFO[cv->format], cv->format == FMT_MP3 ? C_YELLOW : C_LIME);

    gui_small(lx, oy + 220, "QUALITY", C_MUTED);
    if (cv->format == FMT_MP3) {
        for (int i = 0; i < CONV_QUALITIES; i++) {
            if (MP3_IS_VBR(CONV_KBPS[i])) snprintf(buf, sizeof(buf), "V%d", -1 - CONV_KBPS[i]);
            else                          snprintf(buf, sizeof(buf), "%d", CONV_KBPS[i]);
            gui_toggle(&R_CV_KBPS[i], buf, cv->kbps_i == i);
        }
        int is_vbr = MP3_IS_VBR(CONV_KBPS[cv->kbps_i]);
        gui_small(ox + 534, oy + 220, is_vbr ? "VBR" : "KBPS", is_vbr ? C_YELLOW : C_MUTED);
        gui_small(ox + (is_vbr ? 560 : 564), oy + 220, KBPS_INFO[cv->kbps_i], C_DIM);
    } else if (cv->format == FMT_FLAC) {
        gui_small(cx, oy + 220, "LOSSLESS: DECODES TO EXACTLY THE SAME SAMPLES, 16 OR 24-BIT AS THE SOURCE", C_DIM);
    } else {
        gui_small(cx, oy + 220, "PCM, NO COMPRESSION, 16 OR 24-BIT AS THE SOURCE", C_DIM);
    }

    /* Output: where it goes and how big it gets */
    gui_small(lx, oy + 246, "OUTPUT", C_MUTED);
    char out_path[1024] = "";
    buf[0] = '\0';
    if (busy) {
        memcpy(out_path, cv->out_path, sizeof(out_path));
        if (cv->n_files > 1) {
            if (cv->n_jobs > 1)
                snprintf(buf, sizeof(buf), "%d / %d DONE (%d THREADS)", cv->cur, cv->n_files, cv->n_jobs);
            else
                snprintf(buf, sizeof(buf), "FILE %d OF %d", cv->cur < cv->n_files ? cv->cur + 1 : cv->n_files, cv->n_files);
        }
    } else if (cv->state == CONV_DONE) {
        memcpy(out_path, cv->n_files > 1 ? cv->first_out : cv->out_path, sizeof(out_path));
        char before[24];
        fmt_size(before, sizeof(before), (double)cv->src_bytes);
        fmt_size(size, sizeof(size), (double)cv->out_bytes);
        snprintf(buf, sizeof(buf), "%s > %s  =  %.0f%% OF THE SOURCE", before, size,
                 100.0 * cv->out_bytes / (cv->src_bytes ? cv->src_bytes : 1));
    } else if (files) {
        buf[0] = '\0';
    } else if (has_src) {
        convert_out_path(trk->path, cv->format, out_path, sizeof(out_path));
        double est = conv_estimate(trk, cv->format, CONV_KBPS[cv->kbps_i]);
        fmt_size(size, sizeof(size), est);
        snprintf(buf, sizeof(buf), "~%s  =  %.0f%% OF THE SOURCE", size, 100.0 * est / (double)(trk->size ? trk->size : 1));
    }
    int info_x = right - SMALL_W(buf);
    gui_small(info_x, oy + 246, buf, cv->state == CONV_DONE ? C_LIME : C_WHITE);
    if (out_path[0]) {
        const char *base = strrchr(out_path, '/'), *fname = base ? base + 1 : out_path;
        char name[100];
        utf8_line((const uint8_t *)fname, strlen(fname), name, sizeof(name));
        if (cv->state == CONV_DONE && cv->n_files > 1) {
            char first[110];
            snprintf(first, sizeof(first), "%s, ...", name);
            memcpy(name, first, sizeof(name) - 1);
            name[sizeof(name) - 1] = '\0';
        }
        g_clip = (GuiRect){ cx, oy + 241, info_x - cx - 12, 18 };
        gui_small(cx, oy + 246, name, C_CYAN);
        g_clip = FULL_CLIP;
    } else if (files && has_src && !busy) {
        snprintf(buf, sizeof(buf), "EACH FILE NEXT TO ITS SOURCE, SAME NAME%s", FMT_EXT[cv->format]);
        gui_small(cx, oy + 246, buf, C_CYAN);
    }

    /* Status and progress beside the action button */
    if (busy) {
        GuiRect bar = { cx, oy + 264, 420, 26 };
        gui_rect(bar.x + 2, bar.y, bar.w - 4, bar.h, C_OUTLINE);
        gui_rect(bar.x, bar.y + 2, bar.w, bar.h - 4, C_OUTLINE);
        gui_rect(bar.x + 2, bar.y + 2, bar.w - 4, bar.h - 4, C_SCREEN);
        int overall = conv_overall(cv), head = bar.x + 4 + (bar.w - 8) * overall / 1000;
        for (int x = bar.x + 6; x + 4 <= bar.x + bar.w - 6; x += 6)
            gui_rect(x, bar.y + 6, 4, bar.h - 12, (x < head) ? (((x - head) / 6 + (int)tick) % 8 == 0 ? C_ICE : C_LIME) : C_SEG_OFF);
        if (cv->n_files > 1) snprintf(buf, sizeof(buf), "%d / %d   %d%%", cv->cur, cv->n_files, overall / 10);
        else                 snprintf(buf, sizeof(buf), "%d%%", overall / 10);
        int tx = bar.x + (bar.w - SMALL_W(buf)) / 2;
        gui_rect(tx - 4, bar.y + 6, SMALL_W(buf) + 8, 14, C_OUTLINE);
        gui_small(tx, bar.y + 9, buf, C_WHITE);
    } else if (cv->state == CONV_DONE) {
        if (cv->n_files == 1)  snprintf(buf, sizeof(buf), "DONE IN %.1f S. SAVED NEXT TO THE SOURCE.", cv->seconds);
        else if (!cv->n_failed) snprintf(buf, sizeof(buf), "ALL %d FILES DONE IN %.1f S.", cv->n_files, cv->seconds);
        else                   snprintf(buf, sizeof(buf), "%d OF %d DONE IN %.1f S.", cv->n_ok, cv->n_files, cv->seconds);
        gui_text(cx, cv->n_failed ? oy + 266 : oy + 273, buf, C_LIME, 1);
        if (cv->n_failed) {
            g_clip = (GuiRect){ cx, oy + 278, 420, 12 };
            gui_small(cx, oy + 281, cv->msg, C_PINK);
            g_clip = FULL_CLIP;
        }
    } else if (cv->state == CONV_FAILED) {
        g_clip = (GuiRect){ cx, oy + 262, 420, 30 };
        gui_text(cx, oy + 266, cv->n_files > 1 ? "NOTHING COULD BE CONVERTED" : "CONVERSION FAILED", C_PINK, 1);
        gui_small(cx, oy + 281, cv->msg, C_PINK);
        g_clip = FULL_CLIP;
    } else {
        gui_small(cx, oy + 269, "SAVED NEXT TO THE SOURCE FILE; THE ORIGINAL IS NEVER CHANGED.", C_MUTED);
        gui_small(cx, oy + 281, "IT RUNS IN THE BACKGROUND: KEEP LISTENING MEANWHILE.", C_MUTED);
    }
    if (busy)                          gui_control(&R_CV_GO, &BTN_RED, &ICON_CLOSE, "CANCEL", C_WHITE, NULL);
    else if (cv->state == CONV_DONE)   gui_control(&R_CV_GO, &BTN_YELLOW, &ICON_PLAY, "PLAY IT", C_OUTLINE, NULL);
    else if (has_src)                  gui_control(&R_CV_GO, &BTN_YELLOW, &ICON_CONVERT, "CONVERT", C_OUTLINE, NULL);
    else                               gui_control(&R_CV_GO, &BTN_DARK, &ICON_CONVERT, "CONVERT", C_MUTED, NULL);
}

/* The keys, in three columns over the middle of the player. ? or F1 opens it and
 * any key or click closes it, so it can cover whichever panel was open. */
int g_help_open = 0;
void gui_help(void) {
    /* rows of { key, what it does }; a row with no key is a column heading */
    static const char *const HELP[3][12][2] = {
        { { NULL, "PLAYBACK" },
          { "SPACE", "PLAY / PAUSE" },
          { "<- ->", "SEEK 5 S BACK / FORWARD" },
          { "P N", "PREVIOUS / NEXT TRACK" },
          { "+ -", "VOLUME, ALSO UP / DOWN" },
          { "V G", "MUTE / REPLAYGAIN" },
          { "R", "REPEAT: OFF, ALL, ONE" },
          { "S", "SHUFFLE" },
          { "Z", "SLEEP TIMER" },
          { "B", "A-B LOOP" },
          { "[ ]", "SLOWER / FASTER" },
          { "X", "CROSSFADE" } },
        { { NULL, "PANELS & VIEW" },
          { "O L", "BROWSER / PLAYLIST" },
          { "J H", "LIBRARY / FAVOURITE" },
          { "/ I", "SEARCH / TRACK INFO" },
          { "E C", "EQUALIZER / CONVERTER" },
          { "A Y", "BIG COVER / LYRICS" },
          { "T W", "THEME / VISUALIZER MODE" },
          { "M", "MINI BAR" },
          { "? F1", "THESE KEYS" },
          { "ESC", "CLOSE PANEL, OR QUIT" },
          { "Q", "QUIT" },
          { NULL, NULL } },
        { { NULL, "PLAYLIST & MOUSE" },
          { "ALT+U/D", "REORDER TRACK (OR DRAG)" },
          { "F U", "SORT LIST / PLAY NEXT" },
          { "M-CLICK", "QUEUE TRACK PLAY NEXT" },
          { "R-CLICK", "REMOVE A PLAYLIST ROW" },
          { "WHEEL", "SEEK; VOL OVER WEDGE" },
          { "DRAG", "MOVE WINDOW / DROP FILES" },
          { NULL, "IN THE EQUALIZER" },
          { "<- ->", "PICK A BAND" },
          { "UP DN", "RAISE / LOWER IT" },
          { "1-4 F", "PRESETS / FLAT" },
          { "5-7 S", "YOUR OWN / SAVE ONE" } },
    };
    const int ox = PANEL_X, oy = PANEL_Y;
    gui_panel(ox + 12, oy + 132, 696, 178, C_PANEL, C_PANEL_HI, 8);
    gui_heading(ox + 24, oy + 140, 672, "KEYS", "ANY KEY OR CLICK CLOSES THIS");
    gui_screen(ox + 22, oy + 156, 676, 148);
    for (int c = 0; c < 3; c++) {
        int x = ox + 34 + c * 222, y = oy + 162;
        for (int r = 0; r < 12 && HELP[c][r][1]; r++, y += 11) {
            if (!HELP[c][r][0]) {
                gui_small(x, y, HELP[c][r][1], C_CYAN);
                gui_rect(x, y + 8, SMALL_W(HELP[c][r][1]), 1, C_PANEL_HI);
                continue;
            }
            gui_small(x, y, HELP[c][r][0], C_YELLOW);
            gui_small(x + 48, y, HELP[c][r][1], C_ICE);
        }
    }
}

/* One lyric line centered in the panel at y: the line being sung in the big font
 * when it fits, the others small. Renders UTF-8 directly via the extended bitmap fonts. */
static void lyric_row(const char *utf8, int y, int big, uint32_t col) {
    const int left = PANEL_X + 28, width = 664;
    char text[256];
    utf8_copy((const uint8_t *)utf8, strlen(utf8), text, sizeof(text));
    if (!text[0] && g_lyrics.synced) snprintf(text, sizeof(text), "~ ~ ~");   /* a pause */
    if (big && TEXT_W(text, 1) <= width) {
        gui_text(left + (width - TEXT_W(text, 1)) / 2, y, text, col, 1);
    } else {
        int w = SMALL_W(text);
        gui_small(w <= width ? left + (width - w) / 2 : left, y, text, col);
    }
}

int g_lyrics_scroll;
const GuiRect R_LYRICS_PANEL = PANEL_RECT(12, 132, 696, 178);
const GuiRect R_LYRICS_CLOSE = PANEL_RECT(676, 136, 24, 16);

/* The lyrics, over the visualizers. Synced ones scroll the line being sung to the
 * middle as its time comes; plain ones scroll through the song at an even pace. */
void gui_lyrics(double sec, double progress) {
    const int ox = PANEL_X, oy = PANEL_Y;
    gui_panel(ox + 12, oy + 132, 696, 178, C_PANEL, C_PANEL_HI, 8);
    char sub[64];
    if (!g_lyrics.n) snprintf(sub, sizeof(sub), "NONE FOUND");
    else snprintf(sub, sizeof(sub), "%s, FROM %.40s", g_lyrics.synced ? "SYNCED" : "NOT SYNCED", g_lyrics.source);
    for (char *c = sub; *c; c++) if (*c >= 'a' && *c <= 'z') *c -= 32;
    gui_heading(ox + 24, oy + 140, 640, "LYRICS", sub);
    int push = gui_button(&R_LYRICS_CLOSE, &BTN_DARK);
    gui_icon(&ICON_CLOSE, R_LYRICS_CLOSE.x + 7 + push, R_LYRICS_CLOSE.y + 3 + push, C_ICE, 2);
    gui_screen(ox + 22, oy + 156, 676, 148);
    if (!g_lyrics.n) {
        lyric_row("NO LYRICS FOR THIS TRACK", oy + 214, 1, C_MUTED);   /* (g_lyrics.synced is 0) */
        lyric_row("PUT A .LRC FILE OF THE SAME NAME BESIDE IT", oy + 232, 0, C_MUTED);
        return;
    }
    g_clip = (GuiRect){ ox + 24, oy + 158, 672, 144 };
    if (g_lyrics.synced) {
        /* where the list stands, in lines: the line being sung, sliding in over 0.2 s */
        int cur = lyrics_at(&g_lyrics, sec);
        double at = cur + g_lyrics_scroll;
        if (cur >= 0 && g_lyrics_scroll == 0 && sec - g_lyrics.line[cur].t < 0.2)
            at = cur - 1 + (sec - g_lyrics.line[cur].t) / 0.2;
        if (at < 0.0) at = 0.0;
        if (at > g_lyrics.n - 1) at = g_lyrics.n - 1;
        const int mid = oy + 226, step = 16;
        for (int i = (int)at - 6; i <= (int)at + 6; i++) {
            if (i < 0 || i >= g_lyrics.n) continue;
            int y = mid + (int)lround((i - at) * step);
            double away = fabs(i - at);
            uint32_t col = (i == cur) ? C_YELLOW : away < 1.5 ? C_ICE : away < 3.5 ? C_DIM : C_MUTED;
            lyric_row(g_lyrics.line[i].text, y & ~1, i == cur, col);
        }
    } else {
        /* the whole text passes once over the length of the song, plus any manual wheel offset */
        const int rows = 12, step = 12;
        double frac = progress < 0 ? 0 : progress > 1 ? 1 : progress;
        double max_top = (g_lyrics.n > rows) ? (double)(g_lyrics.n - rows) : 0.0;
        double top = frac * max_top + g_lyrics_scroll;
        if (top < 0.0) top = 0.0;
        if (top > max_top) top = max_top;
        for (int i = (int)top; i <= (int)top + rows && i < g_lyrics.n; i++) {
            int y = oy + 162 + (int)lround((i - top) * step);
            lyric_row(g_lyrics.line[i].text, y & ~1, 0, C_ICE);
        }
    }
    g_clip = FULL_CLIP;
}

int g_info_open = 0;
const GuiRect R_INFO_PANEL = PANEL_RECT(12, 132, 696, 178);
const GuiRect R_INFO_CLOSE = PANEL_RECT(676, 136, 24, 16);

/* Clipped label + value row for the metadata inspector */
static void info_row(int x, int y, int w, const char *label, const char *val, uint32_t col) {
    gui_small(x, y, label, C_MUTED);
    int vx = x + 68;
    int vw = w - 68;
    if (vw <= 0) return;
    GuiRect saved = g_clip;
    g_clip = (GuiRect){ vx, y - 1, vw, 11 };
    gui_small(vx, y, val[0] ? val : "-", val[0] ? col : C_MUTED);
    g_clip = saved;
}

/* "4", "4/10" or "?/10"; "" when neither is known */
static void info_number(char *out, size_t max, int no, int total) {
    out[0] = '\0';
    if (no > 0 && total > 0) snprintf(out, max, "%d/%d", no, total);
    else if (no > 0)         snprintf(out, max, "%d", no);
    else if (total > 0)      snprintf(out, max, "?/%d", total);
}

/* Compact read-only metadata inspector overlay showing tags, audio properties,
 * ReplayGain, cover art dimensions, and full file path */
void gui_info_panel(const Track *trk, const Mp3FrameHeader *hdr) {
    const int ox = PANEL_X, oy = PANEL_Y;
    gui_panel(ox + 12, oy + 132, 696, 178, C_PANEL, C_PANEL_HI, 8);
    gui_heading(ox + 24, oy + 140, 640, "TRACK INFO", trk->kind[0] ? trk->kind : "METADATA INSPECTOR");
    int push = gui_button(&R_INFO_CLOSE, &BTN_DARK);
    gui_icon(&ICON_CLOSE, R_INFO_CLOSE.x + 7 + push, R_INFO_CLOSE.y + 3 + push, C_ICE, 2);
    gui_screen(ox + 22, oy + 156, 676, 148);

    /* Rows of 13 pixels: eight in each column */
    const int y0 = oy + 163, step = 13;
    const int lx = ox + 32, lw = 320, rx = ox + 368, rw = 320;
    gui_rect(ox + 358, oy + 162, 2, 118, C_PANEL_LO);

    /* Left column: tags, ReplayGain */
    const char *title = trk->tags.title[0] ? trk->tags.title : trk->title;
    const char *artist = trk->tags.artist[0] ? trk->tags.artist : trk->artist;
    info_row(lx, y0, lw, "TITLE", title, C_WHITE);
    info_row(lx, y0 + step, lw, "ARTIST", artist, C_CYAN);
    info_row(lx, y0 + 2 * step, lw, "ALBUM", trk->tags.album, C_YELLOW);

    info_row(lx, y0 + 3 * step, lw, "ALB ARTIST", trk->tags.album_artist, C_CYAN);
    info_row(lx, y0 + 4 * step, lw, "GENRE", trk->tags.genre, C_PINK);

    char nums[96] = "", part[32];
    info_number(part, sizeof(part), trk->tags.track_no, trk->tags.track_total);
    if (part[0]) snprintf(nums, sizeof(nums), "#%s   ", part);
    info_number(part, sizeof(part), trk->tags.disc_no, trk->tags.disc_total);
    if (part[0]) snprintf(nums + strlen(nums), sizeof(nums) - strlen(nums), "DISC %s   ", part);
    if (trk->tags.year[0]) snprintf(nums + strlen(nums), sizeof(nums) - strlen(nums), "YEAR %s", trk->tags.year);
    info_row(lx, y0 + 5 * step, lw, "TRACK/YR", nums, C_ICE);

    char rg_t[64] = "", rg_a[64] = "";
    if (trk->has_replay_gain) {
        if (trk->tags.has_replay_peak)
            snprintf(rg_t, sizeof(rg_t), "%+.2f dB  PK %.4f", trk->replay_gain, trk->tags.replay_peak);
        else
            snprintf(rg_t, sizeof(rg_t), "%+.2f dB", trk->replay_gain);
    }
    if (trk->tags.has_album_gain) {
        if (trk->tags.has_album_peak)
            snprintf(rg_a, sizeof(rg_a), "%+.2f dB  PK %.4f", trk->tags.album_gain, trk->tags.album_peak);
        else
            snprintf(rg_a, sizeof(rg_a), "%+.2f dB", trk->tags.album_gain);
    }
    info_row(lx, y0 + 6 * step, lw, "RG TRACK", rg_t, C_LIME);
    info_row(lx, y0 + 7 * step, lw, "RG ALBUM", rg_a, C_LIME);

    /* Right column: codec, audio format, file size, lyrics, cover art */
    info_row(rx, y0, rw, "CODEC", trk->kind, C_WHITE);
    char depth[32];
    if (trk->format == FMT_MP3 || trk->format == FMT_OGG || trk->format == FMT_OPUS || trk->aac) snprintf(depth, sizeof(depth), "LOSSY (FLOAT DSP)");
    else if (trk->is_float) snprintf(depth, sizeof(depth), "32-BIT FLOAT");
    else snprintf(depth, sizeof(depth), "%d-BIT PCM", trk->bits ? trk->bits : 16);
    info_row(rx, y0 + step, rw, "FORMAT", depth, C_CYAN);

    int rate = trk->sample_rate > 0 ? trk->sample_rate : (hdr->sample_rate ? hdr->sample_rate : 44100);
    int ch = trk->channels > 0 ? trk->channels : hdr->channels;
    char sr[48];
    snprintf(sr, sizeof(sr), "%d HZ  %s", rate, ch == 1 ? "MONO" : "STEREO");
    info_row(rx, y0 + 2 * step, rw, "SAMPLE", sr, C_ICE);

    char br[48];
    int kbps = trk->path[0] ? trk->kbps : hdr->bitrate / 1000;
    snprintf(br, sizeof(br), "%d KBPS", kbps);
    info_row(rx, y0 + 3 * step, rw, "BITRATE", br, C_YELLOW);

    char dur[64], tstr[16], sz[24];
    int tot_sec = (rate > 0 && trk->total_samples > 0) ? (int)(trk->total_samples / rate) : 0;
    fmt_time(tstr, sizeof(tstr), tot_sec);
    fmt_size(sz, sizeof(sz), (double)trk->size);
    snprintf(dur, sizeof(dur), "%s   (%s)", tstr, sz);
    info_row(rx, y0 + 4 * step, rw, "LENGTH", dur, C_ICE);

    char lyr[48];
    if (g_lyrics.n > 0) snprintf(lyr, sizeof(lyr), "%s (%d LINES)", g_lyrics.synced ? "SYNCED" : "PLAIN", g_lyrics.n);
    else                snprintf(lyr, sizeof(lyr), "NONE");
    info_row(rx, y0 + 5 * step, rw, "LYRICS", lyr, g_lyrics.n > 0 ? C_LIME : C_MUTED);

    char frames[48];
    snprintf(frames, sizeof(frames), "%d BLOCKS  (%ld SAMPLES)", trk->total_frames, trk->total_samples);
    info_row(rx, y0 + 6 * step, rw, "FRAMES", frames, C_DIM);

    char art_str[64] = "NONE";
    if (g_albumart.ok && g_albumart.orig_w > 0 && g_albumart.orig_h > 0) {
        snprintf(art_str, sizeof(art_str), "%d x %d (%s)", g_albumart.orig_w, g_albumart.orig_h,
                 g_albumart.file_is_temp ? "EMBEDDED" : "FOLDER");
    } else if (g_albumart.ok) {
        snprintf(art_str, sizeof(art_str), "PRESENT");
    }
    info_row(rx, y0 + 7 * step, rw, "COVER", art_str, g_albumart.ok ? C_PINK : C_MUTED);

    /* Bottom bar: full path */
    gui_rect(ox + 28, oy + 266, 664, 2, C_PANEL_LO);
    gui_small(lx, oy + 276, "PATH", C_MUTED);
    const char *path = trk->path[0] ? trk->path : "(SYNTH DEMO)";
    char disp[512];
    utf8_copy((const uint8_t *)path, strlen(path), disp, sizeof(disp));
    const char *show_p = disp;
    if (SMALL_W(show_p) > 610) {
        while (*show_p && SMALL_W(show_p) > 590) gui_utf8_next(&show_p);
        char ell[520];
        snprintf(ell, sizeof(ell), "...%s", show_p);
        g_clip = (GuiRect){ lx + 40, oy + 274, 616, 12 };
        gui_small(lx + 40, oy + 276, ell, C_DIM);
        g_clip = FULL_CLIP;
    } else {
        g_clip = (GuiRect){ lx + 40, oy + 274, 616, 12 };
        gui_small(lx + 40, oy + 276, show_p, C_DIM);
        g_clip = FULL_CLIP;
    }
}
