/* Controls shared by the full player and the mini bar: the spectrum, seek bar, marquee and notice chip, and the volume and mode controls */
#include "controls.h"
#include "engine.h"
#include "sound.h"

float g_spec_bar[32];
float g_spec_peak[32];
static int g_spec_hold[32];
float g_vu_rms[2];
float g_vu_peak[2];
static int g_vu_hold[2];
float g_vu_corr;
int g_viz_mode = VIZ_SPECTRUM;
const char *const VIZ_KEY[VIZ_COUNT]  = { "spectrum", "vu", "waterfall", "lissajous" };
const char *const VIZ_NAME[VIZ_COUNT] = { "SPECTRUM", "STEREO VU", "WATERFALL", "LISSAJOUS" };

int viz_mode_by_key(const char *key) {
    if (!key || !key[0]) return VIZ_SPECTRUM;
    for (int i = 0; i < VIZ_COUNT; i++)
        if (!strcasecmp(VIZ_KEY[i], key)) return i;
    return VIZ_SPECTRUM;
}

void spectrum_update(const Mp3Decoder *dec) {
    for (int sb = 0; sb < 32; sb++) {
        float target = dec->subband_energy[sb] * SPEC_SEGS, *bar = &g_spec_bar[sb], *peak = &g_spec_peak[sb];
        *bar = (target > *bar) ? target : fmaxf(target, *bar - 0.8f);
        if (*bar >= *peak) { *peak = *bar; g_spec_hold[sb] = 10; }
        else if (g_spec_hold[sb] > 0) g_spec_hold[sb]--;
        else *peak = fmaxf(0.0f, *peak - 0.4f);
    }
}

void vu_update(const Mp3Decoder *dec, int channels) {
    int nch = (channels == 1) ? 1 : 2;
    double sum2[2] = { 0.0, 0.0 }, dot = 0.0;
    const int n = 576;
    for (int i = 0; i < n; i++) {
        double l = dec->pcm_out[i * nch] / 32768.0;
        double r = (nch == 2) ? dec->pcm_out[i * nch + 1] / 32768.0 : l;
        sum2[0] += l * l;
        sum2[1] += r * r;
        dot += l * r;
    }
    for (int c = 0; c < 2; c++) {
        float rms = (float)sqrt(sum2[c] / n);
        g_vu_rms[c] = (rms > g_vu_rms[c]) ? g_vu_rms[c] * 0.35f + rms * 0.65f : fmaxf(rms, g_vu_rms[c] * 0.86f);
        if (g_vu_rms[c] >= g_vu_peak[c]) { g_vu_peak[c] = g_vu_rms[c]; g_vu_hold[c] = 18; }
        else if (g_vu_hold[c] > 0) g_vu_hold[c]--;
        else g_vu_peak[c] = fmaxf(0.0f, g_vu_peak[c] * 0.94f);
    }
    double denom = sqrt(sum2[0] * sum2[1]);
    float corr = (denom > 1e-9) ? (float)(dot / denom) : 0.0f;
    g_vu_corr = g_vu_corr * 0.8f + corr * 0.2f;
}

void fmt_time(char *out, size_t n, int sec) {
    if (sec >= 3600) snprintf(out, n, "%d:%02d:%02d", sec / 3600, sec / 60 % 60, sec % 60);
    else             snprintf(out, n, "%02d:%02d", sec / 60, sec % 60);
}

void fmt_size(char *out, size_t n, double bytes) {
    if (bytes >= 1048576.0) snprintf(out, n, "%.1f MB", bytes / 1048576.0);
    else                    snprintf(out, n, "%.0f KB", bytes / 1024.0);
}

/* LED seek bar: segments lit up to the playhead, brightest just behind it. Under
 * the pointer a ghost playhead shows the time a click would jump to. */
/* A seek bar at progress (0 to 1), with the A-B loop's ends at a and b if they are
 * set (0 to 1; less than 0 when not) */
void gui_seekbar(const GuiRect *sk, float progress, int tot_sec, float a, float b) {
    int inset = (sk->h >= 20) ? 6 : 3;
    gui_rect(sk->x + 2, sk->y, sk->w - 4, sk->h, C_OUTLINE);
    gui_rect(sk->x, sk->y + 2, sk->w, sk->h - 4, C_OUTLINE);
    gui_rect(sk->x + 2, sk->y + 2, sk->w - 4, sk->h - 4, C_SCREEN);
    int head = (sk->x + 2 + (int)((sk->w - 4) * progress)) & ~1;
    for (int sx = sk->x + 7; sx + 4 <= sk->x + sk->w - 6; sx += 6) {
        int behind = head - sx;
        uint32_t col = (behind < 0) ? C_SEG_OFF : (behind < 18) ? C_ICE : (behind < 60) ? C_CYAN : C_BLUE;
        gui_rect(sx, sk->y + inset, 4, sk->h - 2 * inset, col);
    }
    if (gui_hover(sk)) {
        int mx = g_mouse_x & ~1, hs = (int)((long)tot_sec * (g_mouse_x - sk->x) / sk->w);
        char tip[16];
        fmt_time(tip, sizeof(tip), hs);
        int tip_w = SMALL_W(tip) + 8, tip_x = mx + 6;
        int tip_y = (sk->h >= 20) ? sk->y + 5 : sk->y - 1;
        if (tip_x + tip_w > sk->x + sk->w - 4) tip_x = mx - 4 - tip_w;
        gui_rect(mx, sk->y + 2, 2, sk->h - 4, C_DIM);
        gui_rect(tip_x, tip_y, tip_w, (sk->h >= 20) ? 16 : 14, C_OUTLINE);
        gui_small(tip_x + 4, tip_y + ((sk->h >= 20) ? 4 : 3), tip, C_WHITE);
    }
    float at[2] = { a, b };
    for (int i = 0; i < 2 && at[i] >= 0.0f; i++) {
        int x = (sk->x + 2 + (int)((sk->w - 4) * at[i])) & ~1;
        gui_rect(x - 2, sk->y - 2, 6, sk->h + 4, C_OUTLINE);
        gui_rect(x, sk->y, 2, sk->h, C_PINK);
    }
    gui_rect(head - 4, sk->y - 4, 8, sk->h + 8, C_OUTLINE);
    gui_rect(head - 2, sk->y - 2, 4, sk->h + 4, C_YELLOW);
    gui_rect(head - 2, sk->y - 2, 4, 2, C_YELLOW_HI);
}

/* Text that scrolls through a clip box when it does not fit, pausing at the start */
void gui_marquee(int x, int y, int w, const char *text, uint32_t col, int scale, int split, unsigned tick) {
    int tw = TEXT_W(text, scale), span = tw + 64, scroll = 0;
    if (tw > w) {
        int t = (int)((tick * 2) % (unsigned)(span + 160));
        scroll = (t < 160) ? 0 : t - 160;
    }
    GuiRect saved = g_clip;
    g_clip = (GuiRect){ x, y - 4, w, 8 * scale + 8 };
    gui_text_glitch(x - scroll, y, text, col, scale, split);
    if (scroll) gui_text_glitch(x - scroll + span, y, text, col, scale, split);
    g_clip = saved;
}

/* Segmented choice button: yellow when selected */
void gui_toggle(const GuiRect *r, const char *label, int selected) {
    int push = gui_button(r, selected ? &BTN_YELLOW : &BTN_DARK);
    gui_text(r->x + (r->w - TEXT_W(label, 1)) / 2 + push, r->y + (r->h - 8) / 2 + push, label,
             selected ? C_OUTLINE : C_ICE, 1);
}

/* A short notice (volume, modes) shown in place of the transport state for a moment */
char g_osd[32];
double g_osd_until;

void osd_show(const char *text) {
    snprintf(g_osd, sizeof(g_osd), "%.*s", (int)sizeof(g_osd) - 1, text);
    g_osd_until = now_seconds() + 1.5;
}

void set_volume(int v) {
    g_volume = (v < 0) ? 0 : (v > 100) ? 100 : v;
    g_muted = 0;
    char text[32];
    snprintf(text, sizeof(text), "VOLUME %d%%", g_volume);
    osd_show(text);
}

void toggle_mute(void) {
    if (g_muted) set_volume(g_volume);
    else { g_muted = 1; osd_show("MUTED"); }
}

void cycle_repeat(void) {
    static const char *const NAME[3] = { "REPEAT OFF", "REPEAT ALL", "REPEAT ONE" };
    g_repeat = (g_repeat + 1) % 3;
    osd_show(NAME[g_repeat]);
}

void toggle_shuffle(void) {
    g_shuffle = !g_shuffle;
    osd_show(g_shuffle ? "SHUFFLE ON" : "SHUFFLE OFF");
}

/* The volume a click at window x on the wedge sets */
int volume_at(int x) {
    int v = ((x - R_VOL.x - 6) * 100 + (R_VOL.w - 12) / 2) / (R_VOL.w - 12);
    return (v < 0) ? 0 : (v > 100) ? 100 : v;
}

/* Small label over a control, at the pointer */
static void gui_tip(const GuiRect *r, const char *text) {
    int w = SMALL_W(text) + 8, x = (g_mouse_x & ~1) - w / 2;
    if (x + w > PANEL_X + PANEL_W - 4) x = PANEL_X + PANEL_W - 4 - w;
    gui_rect(x, r->y - 20, w, 16, C_OUTLINE);
    gui_small(x + 4, r->y - 16, text, C_WHITE);
}

/* Beside the seek bar: repeat and shuffle, lit while on, then the speaker (mute)
 * and the volume as a rising wedge of LED bars */
void gui_playback_modes(void) {
    static const char *const TIP[3] = { "REPEAT OFF  R", "REPEAT ALL  R", "REPEAT ONE  R" };
    /* The 20 x 14 icons sit centered; repeat one adds a "1" beside the loop */
    int push = gui_button(&R_REPEAT, g_repeat ? &BTN_LIT : &BTN_DARK);
    int one = (g_repeat == REPEAT_ONE) ? 6 : 0;
    gui_icon(&ICON_REPEAT, R_REPEAT.x + 10 - one + push, R_REPEAT.y + 6 + push, g_repeat ? C_CYAN : C_MUTED, 2);
    if (one) gui_text(R_REPEAT.x + 27 + push, R_REPEAT.y + 9 + push, "1", C_YELLOW, 1);
    push = gui_button(&R_SHUFFLE, g_shuffle ? &BTN_LIT : &BTN_DARK);
    gui_icon(&ICON_SHUFFLE, R_SHUFFLE.x + 5 + push, R_SHUFFLE.y + 6 + push, g_shuffle ? C_CYAN : C_MUTED, 2);
    push = gui_button(&R_MUTE, &BTN_DARK);
    gui_icon(g_muted ? &ICON_MUTED : &ICON_SPEAKER, R_MUTE.x + 5 + push, R_MUTE.y + 6 + push, g_muted ? C_PINK : C_ICE, 2);

    const GuiRect *r = &R_VOL;
    gui_rect(r->x + 2, r->y, r->w - 4, r->h, C_OUTLINE);
    gui_rect(r->x, r->y + 2, r->w, r->h - 4, C_OUTLINE);
    gui_rect(r->x + 2, r->y + 2, r->w - 4, r->h - 4, C_SCREEN);
    int lit = (g_volume * 15 + 50) / 100;
    for (int k = 0; k < 15; k++) {
        int bh = (4 + k * 12 / 14) & ~1;
        uint32_t col = (k >= lit) ? C_SEG_OFF : g_muted ? C_MUTED :
                       (k >= 12) ? C_PINK : (k >= 8) ? C_ICE : (k >= 4) ? C_CYAN : C_BLUE;
        gui_rect(r->x + 7 + k * 6, r->y + r->h - 5 - bh, 4, bh, col);
    }

    char tip[16];
    if (gui_hover(&R_REPEAT)) gui_tip(&R_REPEAT, TIP[g_repeat]);
    if (gui_hover(&R_SHUFFLE)) gui_tip(&R_SHUFFLE, g_shuffle ? "SHUFFLE ON  S" : "SHUFFLE OFF  S");
    if (gui_hover(&R_MUTE)) gui_tip(&R_MUTE, g_muted ? "UNMUTE" : "MUTE");
    if (gui_hover(r)) {
        snprintf(tip, sizeof(tip), "%d%%", volume_at(g_mouse_x));
        gui_rect(g_mouse_x & ~1, r->y + 2, 2, r->h - 4, C_DIM);
        gui_tip(r, tip);
    }
}

