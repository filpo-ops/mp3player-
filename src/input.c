/* What the player does with input: mouse clicks on the layout, drags, and keys, turned into actions for the main loop */
#include "input.h"
#include "lyrics.h"
#include "browser.h"
#include "controls.h"
#include "convert.h"
#include "cover.h"
#include "engine.h"
#include "gui.h"
#include "panels.h"
#include "playlist.h"
#include "plpanel.h"
#include "sound.h"
#include "track.h"

enum { ACTION_Q_CAP = 32 };
static int g_act_q[ACTION_Q_CAP];
static int g_act_head, g_act_tail;

void input_push(int action) {
    if (!action) return;
    int next = (g_act_tail + 1) % ACTION_Q_CAP;
    if (next == g_act_head) g_act_head = (g_act_head + 1) % ACTION_Q_CAP;
    g_act_q[g_act_tail] = action;
    g_act_tail = next;
}

int input_pop(void) {
    if (g_act_head == g_act_tail) return 0;
    int act = g_act_q[g_act_head];
    g_act_head = (g_act_head + 1) % ACTION_Q_CAP;
    return act;
}

/* Show a button pushed in for a few frames */
static void gui_push(const GuiRect *r) {
    g_pressed = r;
    g_pressed_frames = 4;
}

/* Fire an action and show its button pushed in */
static void gui_press(const GuiRect *r, int action) {
    input_push(action);
    gui_push(r);
}

/* Set while the left button, pressed on a draggable control, is held down */
static int g_vol_drag, g_seek_drag, g_seek_last_pct = -1;
static int g_pl_bar_drag, g_fb_bar_drag;

static int seek_pct_at(const GuiRect *r, int mx) {
    int pct = ((mx - r->x) * 1000) / r->w;
    return (pct < 0) ? 0 : (pct > 999) ? 999 : pct;
}

static int bar_scroll_at(const GuiRect *r, int my, int count) {
    int top = count - PL_ROWS;
    if (top <= 0) return 0;
    int s = (my - r->y) * top / (r->h > 1 ? r->h - 1 : 1);
    return (s < 0) ? 0 : (s > top) ? top : s;
}

/* Returns 0 when a left click hit no control, so the caller can drag the window instead */
int handle_mouse_click(int button, int mx, int my) {
    g_vol_drag = g_seek_drag = g_pl_bar_drag = g_fb_bar_drag = 0;
    if (button == 4 || button == 5) {
        if (!g_bar_mode && g_pl_open && in_rect(&R_PL_PANEL, mx, my)) {
            g_pl.scroll += (button == 4) ? -3 : 3;
            pl_clamp_scroll();
            return 1;
        }
        if (!g_bar_mode && g_fbrowse.open && in_rect(&R_FB_PANEL, mx, my)) {
            g_fbrowse.scroll += (button == 4) ? -3 : 3;
            fb_clamp_scroll();
            return 1;
        }
        /* Over the equalizer the wheel raises or lowers the band under the pointer, 1 dB a notch */
        if (!g_bar_mode && g_eq_open && in_rect(&R_EQ_PANEL, mx, my)) {
            for (int b = 0; b < EQ_BANDS; b++) {
                GuiRect hit = PANEL_RECT(50 + b * 135, 160, 52, 120);
                if (!in_rect(&hit, mx, my)) continue;
                int gain = g_eq.gain_db[b] + (button == 4 ? 1 : -1);
                if (gain >= -12 && gain <= 12) {
                    g_eq.gain_db[b] = gain;
                    g_eq.dirty = 1;
                }
                g_eq_sel_band = b;
            }
            return 1;
        }
        /* The wheel turns the volume over the volume controls, and seeks 5 s anywhere else */
        if (g_bar_mode ? in_rect(&RB_VOL, mx, my) : (in_rect(&R_VOL, mx, my) || in_rect(&R_MUTE, mx, my)))
            set_volume(g_volume + (button == 4 ? 5 : -5));
        else
            input_push((button == 4) ? 4 : 3);
        return 1;
    }
    if (button == 3 && !g_bar_mode && g_pl_open && in_rect(&R_PL_LIST, mx, my)) {
        int row = (my - R_PL_LIST.y) / PL_ROW_H + g_pl.scroll;
        if (row < g_pl_matched_n) input_push(-g_pl_matches[row] - 1);
        return 1;
    }
    if (button != 1) return 1;
    /* A click closes the keys; one on them does nothing else */
    if (g_help_open && !g_bar_mode) {
        g_help_open = 0;
        if (in_rect(&R_HELP_PANEL, mx, my) || in_rect(&R_HELP, mx, my)) return 1;
    }
    if (g_bar_mode) {
        if (in_rect(&RB_SEEK, mx, my)) {
            int pct = seek_pct_at(&RB_SEEK, mx);
            input_push(1000 + pct);
            g_seek_drag = 1;
            g_seek_last_pct = pct;
            return 1;
        }
        if (in_rect(&RB_PREV, mx, my))    { gui_press(&RB_PREV, 40); return 1; }
        if (in_rect(&RB_PLAY, mx, my))    { gui_press(&RB_PLAY, 1); return 1; }
        if (in_rect(&RB_NEXT, mx, my))    { gui_press(&RB_NEXT, 41); return 1; }
        if (in_rect(&RB_OPEN, mx, my))    { gui_press(&RB_OPEN, 6); return 1; }
        if (in_rect(&RB_RESTORE, mx, my)) { gui_press(&RB_RESTORE, 7); return 1; }
        if (in_rect(&RB_CLOSE, mx, my))   { input_push(5); return 1; }
        return 0;
    }
    if (in_rect(&R_SEEK, mx, my)) {
        int pct = seek_pct_at(&R_SEEK, mx);
        input_push(1000 + pct);
        g_seek_drag = 1;
        g_seek_last_pct = pct;
        return 1;
    }
    if (in_rect(&R_REPEAT, mx, my))  { gui_push(&R_REPEAT); cycle_repeat(); return 1; }
    if (in_rect(&R_SHUFFLE, mx, my)) { gui_push(&R_SHUFFLE); toggle_shuffle(); return 1; }
    if (in_rect(&R_MUTE, mx, my))    { gui_push(&R_MUTE); toggle_mute(); return 1; }
    if (in_rect(&R_VOL, mx, my))     { set_volume(volume_at(mx)); g_vol_drag = 1; return 1; }
    if (g_albumart.ok && in_rect(&R_ART, mx, my)) { input_push(53); return 1; }
    if (g_pl_open) {
        if (in_rect(&R_PL_CLOSE, mx, my)) { gui_press(&R_PL_CLOSE, 50); return 1; }
        if (in_rect(&R_PL_ADD, mx, my))   {
            g_fbrowse.open = 1;
            g_fbrowse.purpose = 1;
            g_pl_open = g_conv.open = g_eq_open = g_lyrics_open = 0;
            if (!g_fbrowse.n) fbrowse_scan(g_fbrowse.dir[0] ? g_fbrowse.dir : ".");
            return 1;
        }
        if (in_rect(&R_PL_CLEAR, mx, my)) { gui_press(&R_PL_CLEAR, 51); return 1; }
        if (in_rect(&R_PL_SAVE, mx, my))  { gui_press(&R_PL_SAVE, 54); return 1; }
        if (in_rect(&R_PL_LIST, mx, my)) {
            int row = (my - R_PL_LIST.y) / PL_ROW_H + g_pl.scroll;
            if (row < g_pl_matched_n) {
                int real_idx = g_pl_matches[row];
                input_push((mx >= R_PL_LIST.x + R_PL_LIST.w - 16) ? -real_idx - 1 : 2000 + real_idx);
            }
            return 1;
        }
        if (in_rect(&R_PL_BAR, mx, my) && g_pl_matched_n > PL_ROWS) {
            g_pl.scroll = bar_scroll_at(&R_PL_BAR, my, g_pl_matched_n);
            g_pl_bar_drag = 1;
            return 1;
        }
    }
    if (g_fbrowse.open) {
        if (in_rect(&R_FB_CLOSE, mx, my)) { g_fbrowse.open = 0; return 1; }
        if (in_rect(&R_FB_UP, mx, my))    { fbrowse_go_parent(); return 1; }
        if (in_rect(&R_FB_HOME, mx, my))  { fbrowse_go_home(); return 1; }
        if (in_rect(&R_FB_ALL, mx, my))   { fbrowse_all(); return 1; }
        if (in_rect(&R_FB_LIST, mx, my)) {
            int row = (my - R_FB_LIST.y) / PL_ROW_H + g_fbrowse.scroll;
            if (row >= 0 && row < g_fbrowse.n) {
                fbrowse_activate(row);
                return 1;
            }
        }
        if (in_rect(&R_FB_BAR, mx, my) && g_fbrowse.n > PL_ROWS) {
            g_fbrowse.scroll = bar_scroll_at(&R_FB_BAR, my, g_fbrowse.n);
            g_fb_bar_drag = 1;
            return 1;
        }
    }
    if (g_eq_open) {
        if (in_rect(&R_EQ_CLOSE, mx, my))  { g_eq_open = 0; return 1; }
        if (in_rect(&R_EQ_BYPASS, mx, my)) { g_eq.enabled = !g_eq.enabled; return 1; }
        if (in_rect(&R_EQ_FLAT, mx, my)) {
            for (int b = 0; b < EQ_BANDS; b++) g_eq.gain_db[b] = 0;
            g_eq.dirty = 1;
            return 1;
        }
        for (int p = 0; p < 4; p++) {
            if (in_rect(&R_EQ_PRESET[p], mx, my)) {
                static const int PRESETS[4][5] = {
                    { 6, 3, 0, 0, 1 },    /* Bass */
                    { 4, 2, -1, 2, 5 },   /* Rock */
                    { -2, 1, 4, 2, -1 },  /* Vocal */
                    { 5, 3, -1, 2, 4 }    /* Elec */
                };
                for (int b = 0; b < EQ_BANDS; b++) g_eq.gain_db[b] = PRESETS[p][b];
                g_eq.dirty = 1;
                return 1;
            }
        }
        for (int b = 0; b < EQ_BANDS; b++) {
            GuiRect hit = PANEL_RECT(50 + b * 135, 160, 52, 120);
            if (in_rect(&hit, mx, my)) {
                int gain = (PANEL_Y + 222 - my) * 12 / 44;
                if (gain > 12) gain = 12;
                if (gain < -12) gain = -12;
                g_eq.gain_db[b] = gain;
                g_eq.dirty = 1;
                g_eq_drag = b;
                g_eq_sel_band = b;
                return 1;
            }
        }
    }
    if (g_conv.open) {
        if (in_rect(&R_CV_CLOSE, mx, my)) { gui_press(&R_CV_CLOSE, 8); return 1; }
        if (in_rect(&R_CV_GO, mx, my))    { gui_press(&R_CV_GO, 9); return 1; }
        if (in_rect(&R_CV_SRC[0], mx, my)) { gui_press(&R_CV_SRC[0], 30); return 1; }
        if (in_rect(&R_CV_SRC[1], mx, my)) { gui_press(&R_CV_SRC[1], 31); return 1; }
        if (g_conv.use_files && in_rect(&R_CV_CHOOSE, mx, my)) { gui_press(&R_CV_CHOOSE, 32); return 1; }
        for (int i = 0; i < FMT_COUNT; i++)
            if (in_rect(&R_CV_FMT[i], mx, my)) { gui_press(&R_CV_FMT[i], 10 + FMT_ORDER[i]); return 1; }
        for (int i = 0; i < CONV_QUALITIES && g_conv.format == FMT_MP3; i++)
            if (in_rect(&R_CV_KBPS[i], mx, my)) { gui_press(&R_CV_KBPS[i], 20 + i); return 1; }
    }
    if (in_rect(&R_CONV, mx, my))  { gui_press(&R_CONV, 8); return 1; }
    if (in_rect(&R_LIST, mx, my))  {
        g_pl_open = !g_pl_open;
        if (g_pl_open) {
            g_conv.open = g_eq_open = g_fbrowse.open = g_lyrics_open = 0;
            pl_update_filter();
            pl_select_current();
            pl_show_current();
        }
        return 1;
    }
    if (in_rect(&R_EQ, mx, my))    {
        g_eq_open = !g_eq_open;
        if (g_eq_open) g_pl_open = g_conv.open = g_fbrowse.open = g_lyrics_open = 0;
        return 1;
    }
    if (in_rect(&R_PREV, mx, my))  { gui_press(&R_PREV, 40); return 1; }
    if (in_rect(&R_PLAY, mx, my))  { gui_press(&R_PLAY, 1); return 1; }
    if (in_rect(&R_NEXT, mx, my))  { gui_press(&R_NEXT, 41); return 1; }
    if (in_rect(&R_OPEN, mx, my))  {
        g_fbrowse.open = !g_fbrowse.open;
        g_fbrowse.purpose = 0;
        if (g_fbrowse.open) {
            g_pl_open = g_conv.open = g_eq_open = g_lyrics_open = 0;
            if (!g_fbrowse.n) fbrowse_scan(g_fbrowse.dir[0] ? g_fbrowse.dir : ".");
        }
        return 1;
    }
    if (in_rect(&R_QUIT, mx, my) || in_rect(&R_CLOSE, mx, my)) { input_push(5); return 1; }
    if (in_rect(&R_MIN, mx, my))   { gui_press(&R_MIN, 7); return 1; }
    if (in_rect(&R_HELP, mx, my))  { g_help_open = 1; return 1; }
    return 0;
}

/* The pointer moved: with the left button held (held), an active drag goes on;
 * without, it is over */
void handle_drag(int held) {
    if (g_vol_drag) {
        if (held) set_volume(volume_at(g_mouse_x));
        else g_vol_drag = 0;
    }
    if (g_seek_drag) {
        if (held) {
            int pct = seek_pct_at(g_bar_mode ? &RB_SEEK : &R_SEEK, g_mouse_x);
            if (pct != g_seek_last_pct) {
                input_push(1000 + pct);
                g_seek_last_pct = pct;
            }
        } else {
            g_seek_drag = 0;
            g_seek_last_pct = -1;
        }
    }
    if (g_pl_bar_drag) {
        if (held && g_pl_open && g_pl_matched_n > PL_ROWS)
            g_pl.scroll = bar_scroll_at(&R_PL_BAR, g_mouse_y, g_pl_matched_n);
        else g_pl_bar_drag = 0;
    }
    if (g_fb_bar_drag) {
        if (held && g_fbrowse.open && g_fbrowse.n > PL_ROWS)
            g_fbrowse.scroll = bar_scroll_at(&R_FB_BAR, g_mouse_y, g_fbrowse.n);
        else g_fb_bar_drag = 0;
    }
    if (g_eq_drag >= 0 && g_eq_drag < EQ_BANDS) {
        if (held) {
            int gain = (PANEL_Y + 222 - g_mouse_y) * 12 / 44;
            if (gain > 12) gain = 12;
            if (gain < -12) gain = -12;
            g_eq.gain_db[g_eq_drag] = gain;
            g_eq.dirty = 1;
        } else {
            g_eq_drag = -1;
        }
    }
}

/* A mouse button came up: any drag is over */
void handle_release(void) {
    g_vol_drag = g_seek_drag = g_pl_bar_drag = g_fb_bar_drag = 0;
    g_seek_last_pct = -1;
    g_eq_drag = -1;
}

/* A key press, as an X keysym. An open panel or the search gets first look. */
void handle_key(uint32_t key) {
    int bar = g_bar_mode;

    /* Shift, Ctrl, Alt, AltGr and the locks on their own do nothing: ? takes a Shift */
    if ((key >= 0xFFE1 && key <= 0xFFEE) || (key >= 0xFE01 && key <= 0xFE0F) || key == 0xFF7E || key == 0xFF7F) return;
    /* Any key closes the keys; ?, F1 and Esc do only that */
    if (g_help_open) {
        g_help_open = 0;
        if (key == '?' || key == 0xFFBE || key == 0xFF1B) return;
    }

    if (g_pl_filtering && !bar) {
        if (key == 0xFF1B) { /* Esc */
            g_pl_filtering = 0;
            g_pl_filter[0] = '\0';
            pl_update_filter();
            return;
        }
        if (key == 0xFF08) { /* Backspace */
            size_t flen = strlen(g_pl_filter);
            if (flen > 0) {
                g_pl_filter[flen - 1] = '\0';
                pl_update_filter();
            }
            return;
        }
        if (key == 0xFF0D) { /* Enter */
            if (g_pl_matched_n > 0) {
                int pick = (g_pl_sel >= 0 && g_pl_sel < g_pl_matched_n) ? g_pl_sel : 0;
                input_push(2000 + g_pl_matches[pick]);
            }
            g_pl_filtering = 0;
            return;
        }
        if (key == 0xFF52) { /* Up */
            if (g_pl_sel > 0) g_pl_sel--;
            else if (g_pl_matched_n > 0) g_pl_sel = 0;
            if (g_pl_sel >= 0 && g_pl_sel < g_pl.scroll) g_pl.scroll = g_pl_sel;
            return;
        }
        if (key == 0xFF54) { /* Down */
            if (g_pl_sel + 1 < g_pl_matched_n) g_pl_sel++;
            if (g_pl_sel >= g_pl.scroll + PL_ROWS) g_pl.scroll = g_pl_sel - PL_ROWS + 1;
            return;
        }
        if (key >= 32 && key <= 126) {
            size_t flen = strlen(g_pl_filter);
            if (flen + 1 < sizeof(g_pl_filter)) {
                g_pl_filter[flen] = (char)key;
                g_pl_filter[flen + 1] = '\0';
                g_pl.scroll = 0;
                g_pl_sel = 0;
                pl_update_filter();
            }
            return;
        }
        return;
    }

    if (g_pl_open && !bar && g_pl_matched_n > 0) {
        if (key == 0xFF52) { /* Up */
            if (g_pl_sel < 0) pl_select_current();
            else if (g_pl_sel > 0) g_pl_sel--;
            if (g_pl_sel < g_pl.scroll) g_pl.scroll = g_pl_sel;
            return;
        }
        if (key == 0xFF54) { /* Down */
            if (g_pl_sel < 0) pl_select_current();
            else if (g_pl_sel + 1 < g_pl_matched_n) g_pl_sel++;
            if (g_pl_sel >= g_pl.scroll + PL_ROWS) g_pl.scroll = g_pl_sel - PL_ROWS + 1;
            return;
        }
        if (key == 0xFF50) { /* Home */
            g_pl_sel = 0;
            g_pl.scroll = 0;
            return;
        }
        if (key == 0xFF57) { /* End */
            g_pl_sel = g_pl_matched_n - 1;
            g_pl.scroll = g_pl_matched_n - PL_ROWS;
            pl_clamp_scroll();
            return;
        }
        if (key == 0xFF55) { /* PageUp */
            g_pl.scroll -= PL_ROWS;
            pl_clamp_scroll();
            g_pl_sel = g_pl.scroll;
            return;
        }
        if (key == 0xFF56) { /* PageDown */
            g_pl.scroll += PL_ROWS;
            pl_clamp_scroll();
            g_pl_sel = g_pl.scroll;
            return;
        }
        if (key == 0xFF0D) { /* Enter: play selected row */
            if (g_pl_sel < 0) pl_select_current();
            if (g_pl_sel >= 0 && g_pl_sel < g_pl_matched_n) input_push(2000 + g_pl_matches[g_pl_sel]);
            return;
        }
    }

    if (g_fbrowse.open && !bar) {
        if (key == 0xFF1B) { /* Esc */
            g_fbrowse.open = 0;
            return;
        }
        if (key == 0xFF08) { /* Backspace */
            fbrowse_go_parent();
            return;
        }
        if (key == 0xFF52) { /* Up */
            if (g_fbrowse.sel > 0) {
                g_fbrowse.sel--;
                if (g_fbrowse.sel < g_fbrowse.scroll) g_fbrowse.scroll = g_fbrowse.sel;
            }
            return;
        }
        if (key == 0xFF54) { /* Down */
            if (g_fbrowse.sel + 1 < g_fbrowse.n) {
                g_fbrowse.sel++;
                if (g_fbrowse.sel >= g_fbrowse.scroll + PL_ROWS) g_fbrowse.scroll = g_fbrowse.sel - PL_ROWS + 1;
            }
            return;
        }
        if (key == 0xFF55) { /* PageUp */
            g_fbrowse.scroll -= PL_ROWS;
            if (g_fbrowse.scroll < 0) g_fbrowse.scroll = 0;
            g_fbrowse.sel = g_fbrowse.scroll;
            return;
        }
        if (key == 0xFF56) { /* PageDown */
            int top = g_fbrowse.n - PL_ROWS;
            if (top < 0) top = 0;
            g_fbrowse.scroll += PL_ROWS;
            if (g_fbrowse.scroll > top) g_fbrowse.scroll = top;
            g_fbrowse.sel = g_fbrowse.scroll;
            return;
        }
        if (key == 0xFF0D) { /* Enter */
            fbrowse_activate(g_fbrowse.sel);
            return;
        }
    }

    if (g_eq_open && !bar) {
        if (key == 0xFF1B) { /* Esc */
            g_eq_open = 0;
            return;
        }
        if (key == 0xFF51) { /* Left */
            if (g_eq_sel_band > 0) g_eq_sel_band--;
            return;
        }
        if (key == 0xFF53) { /* Right */
            if (g_eq_sel_band + 1 < EQ_BANDS) g_eq_sel_band++;
            return;
        }
        if (key == 0xFF52) { /* Up */
            if (g_eq.gain_db[g_eq_sel_band] < 12) {
                g_eq.gain_db[g_eq_sel_band]++;
                g_eq.dirty = 1;
            }
            return;
        }
        if (key == 0xFF54) { /* Down */
            if (g_eq.gain_db[g_eq_sel_band] > -12) {
                g_eq.gain_db[g_eq_sel_band]--;
                g_eq.dirty = 1;
            }
            return;
        }
        if (key == 'f' || key == 'F') {
            for (int b = 0; b < EQ_BANDS; b++) g_eq.gain_db[b] = 0;
            g_eq.dirty = 1;
            return;
        }
    }

    switch (key) {
    case ' ':        gui_press(bar ? &RB_PLAY : &R_PLAY, 1); break;
    case 'o':
        if (bar) gui_press(&RB_OPEN, 6);
        else {
            g_fbrowse.open = !g_fbrowse.open;
            g_fbrowse.purpose = 0;
            if (g_fbrowse.open) {
                g_pl_open = g_conv.open = g_eq_open = g_lyrics_open = 0;
                if (!g_fbrowse.n) fbrowse_scan(g_fbrowse.dir[0] ? g_fbrowse.dir : ".");
            }
        }
        break;
    case '/':
        if (!bar) {
            if (!g_pl_open) { g_pl_open = 1; g_conv.open = g_eq_open = g_fbrowse.open = g_lyrics_open = 0; }
            g_pl_filtering = 1;
            g_pl_filter[0] = '\0';
            pl_update_filter();
        }
        break;
    case 'e':
        if (!bar) {
            g_eq_open = !g_eq_open;
            if (g_eq_open) g_pl_open = g_conv.open = g_fbrowse.open = g_lyrics_open = 0;
        }
        break;
    case 0xFF51:     input_push(3); break;                         /* Left = 5 s back */
    case 0xFF53:     input_push(4); break;                         /* Right = 5 s forward */
    case 'p':        gui_press(bar ? &RB_PREV : &R_PREV, 40); break;  /* Previous track */
    case 'n':        gui_press(bar ? &RB_NEXT : &R_NEXT, 41); break;  /* Next track */
    case 'm':        gui_press(bar ? &RB_RESTORE : &R_MIN, 7); break; /* Mini bar */
    case 'c':        if (!bar) gui_press(&R_CONV, 8); break;
    case 'l':        if (!bar) gui_press(&R_LIST, 50); break;
    case 'a':        if (!bar && g_albumart.ok) input_push(53); break; /* Big cover */
    case 'y':        /* Lyrics: a panel, or in the mini bar the line being sung */
        g_lyrics_open = !g_lyrics_open;
        if (g_lyrics_open && !bar) g_pl_open = g_conv.open = g_eq_open = g_fbrowse.open = 0;
        if (bar) osd_show(!g_lyrics_open ? "LYRICS OFF" : !g_lyrics.n ? "NO LYRICS" : g_lyrics.synced ? "LYRICS ON" : "LYRICS NOT SYNCED");
        break;
    case 'z':        input_push(60); break;                        /* Sleep timer */
    case 'b':        input_push(61); break;                        /* A-B loop */
    case '[':        input_push(62); break;                        /* Slower */
    case ']':        input_push(63); break;                        /* Faster */
    case 'x':        input_push(64); break;                        /* Crossfade */
    case 0xFF52: case '+': case '=': case 0xFFAB: set_volume(g_volume + 5); break; /* Up, +, keypad + */
    case 0xFF54: case '-': case 0xFFAD:           set_volume(g_volume - 5); break; /* Down, -, keypad - */
    case 'r':        if (!bar) gui_push(&R_REPEAT); cycle_repeat(); break;
    case 's':        if (!bar) gui_push(&R_SHUFFLE); toggle_shuffle(); break;
    case 0xFF55:     if (g_pl_open) { g_pl.scroll -= PL_ROWS; pl_clamp_scroll(); } break; /* Page Up */
    case 0xFF56:     if (g_pl_open) { g_pl.scroll += PL_ROWS; pl_clamp_scroll(); } break; /* Page Down */
    case 0xFFFF:     /* Delete: row under the pointer, else the keyboard selection */
        if (g_pl_open && !bar) {
            if (in_rect(&R_PL_LIST, g_mouse_x, g_mouse_y)) {
                int row = (g_mouse_y - R_PL_LIST.y) / PL_ROW_H + g_pl.scroll;
                if (row < g_pl_matched_n) input_push(-g_pl_matches[row] - 1);
            } else if (g_pl_sel >= 0 && g_pl_sel < g_pl_matched_n) {
                input_push(-g_pl_matches[g_pl_sel] - 1);
            }
        }
        break;
    case 0x1008FF14: input_push(1); break;                         /* Media keys, when they reach us */
    case 0x1008FF16: input_push(40); break;
    case 0x1008FF17: input_push(41); break;
    case 0xFF1B:     /* Esc closes a panel, else quits */
        if (g_conv.open && !bar) gui_press(&R_CV_CLOSE, 8);
        else if (g_pl_open && !bar) {
            if (g_pl_filtering || g_pl_filter[0]) {
                g_pl_filtering = 0;
                g_pl_filter[0] = '\0';
                pl_update_filter();
            } else {
                gui_press(&R_PL_CLOSE, 50);
            }
        } else if (g_fbrowse.open && !bar) g_fbrowse.open = 0;
        else if (g_eq_open && !bar) g_eq_open = 0;
        else if (g_lyrics_open && !bar) g_lyrics_open = 0;
        else if (g_albumart.ok && g_albumart.show_big && !bar) g_albumart.show_big = 0;
        else input_push(5);
        break;
    case '?': case 0xFFBE: if (!bar) g_help_open = 1; break;     /* ? or F1: the keys */
    case 'q':        input_push(5); break;
    default: break;
    }
}
