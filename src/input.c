/* What the player does with input: mouse clicks on the layout, drags, and keys, turned into actions for the main loop */
#include "input.h"
#include "lyrics.h"
#include "browser.h"
#include "controls.h"
#include "convert.h"
#include "cover.h"
#include "engine.h"
#include "gui.h"
#include "libpanel.h"
#include "library.h"
#include "panels.h"
#include "playlist.h"
#include "plpanel.h"
#include "sound.h"
#include "track.h"

enum { ACTION_Q_CAP = 32 };
static int g_act_q[ACTION_Q_CAP];
static int g_act_head, g_act_tail;

static void lib_like_show(int track) {
    if (track >= 0) osd_show(lib_like(track) ? "FAVOURITE" : "NO FAVOURITE ANY MORE");
}

void input_push(int action) {
    if (!action) return;
    /* Coalesce consecutive seek-bar drags so rapid dragging never overflows the queue */
    if (action >= 1000 && action < 2000 && g_act_head != g_act_tail) {
        int prev = (g_act_tail + ACTION_Q_CAP - 1) % ACTION_Q_CAP;
        if (g_act_q[prev] >= 1000 && g_act_q[prev] < 2000) {
            g_act_q[prev] = action;
            return;
        }
    }
    int next = (g_act_tail + 1) % ACTION_Q_CAP;
    if (next == g_act_head) g_act_head = (g_act_head + 1) % ACTION_Q_CAP;
    g_act_q[g_act_tail] = action;
    g_act_tail = next;
}

static void close_all_panels(void) {
    g_pl_open = g_conv.open = g_eq_open = g_fbrowse.open = g_lyrics_open = g_info_open = g_libp.open = 0;
    g_eq_saving = 0;
}

/* One of the user's own equalizer presets: after SAVE it takes the bands as they are,
 * otherwise it sets them */
static void eq_user_pick(int slot) {
    char note[32];
    if (g_eq_saving) {
        eq_user_save(slot);
        snprintf(note, sizeof(note), "SAVED AS M%d", slot + 1);
        osd_show(note);
    } else if (!eq_user_load(slot)) {
        snprintf(note, sizeof(note), "M%d IS EMPTY", slot + 1);
        osd_show(note);
    }
    g_eq_saving = 0;
}

static void eq_save_toggle(void) {
    g_eq_saving = !g_eq_saving;
    if (g_eq_saving) osd_show("SAVE AS M1, M2 OR M3?");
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
static int g_pl_bar_drag, g_fb_bar_drag, g_lib_bar_drag;
static int g_pl_drag_start_y, g_pl_drag_real_idx = -1;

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
    g_vol_drag = g_seek_drag = g_pl_bar_drag = g_fb_bar_drag = g_lib_bar_drag = 0;
    g_pl_drag_row = -1; g_pl_dragging = 0; g_pl_drag_real_idx = -1;
    g_eq_drag = -1;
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
        if (!g_bar_mode && g_libp.open && in_rect(&R_LB_PANEL, mx, my)) {
            g_libp.scroll += (button == 4) ? -3 : 3;
            libp_clamp_scroll();
            return 1;
        }
        if (!g_bar_mode && g_lyrics_open && in_rect(&R_LYRICS_PANEL, mx, my)) {
            g_lyrics_scroll += (button == 4) ? -2 : 2;
            if (g_lyrics_scroll < -g_lyrics.n) g_lyrics_scroll = -g_lyrics.n;
            if (g_lyrics_scroll > g_lyrics.n) g_lyrics_scroll = g_lyrics.n;
            return 1;
        }
        /* Over the equalizer the wheel raises or lowers the band under the pointer, 1 dB a notch */
        if (!g_bar_mode && g_eq_open && in_rect(&R_EQ_PANEL, mx, my)) {
            for (int b = 0; b < EQ_BANDS; b++) {
                GuiRect hit = eq_band_rect(b);
                if (!in_rect(&hit, mx, my)) continue;
                eq_set_band(b, g_eq.gain_db[b] + (button == 4 ? 1 : -1));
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
    if ((button == 2 || button == 3) && !g_bar_mode && g_libp.open) return libp_click(button, mx, my) || 1;
    if (button == 2 && !g_bar_mode && g_pl_open && in_rect(&R_PL_LIST, mx, my)) {
        int row = (my - R_PL_LIST.y) / PL_ROW_H + g_pl.scroll;
        if (row >= 0 && row < g_pl_matched_n) {
            int pos = pl_queue_toggle(g_pl_matches[row]);
            char note[32];
            if (pos > 0) snprintf(note, sizeof(note), "PLAY NEXT #%d", pos);
            else         snprintf(note, sizeof(note), "REMOVED FROM QUEUE");
            osd_show(note);
        }
        return 1;
    }
    if (button == 3 && !g_bar_mode && g_pl_open && in_rect(&R_PL_LIST, mx, my)) {
        int row = (my - R_PL_LIST.y) / PL_ROW_H + g_pl.scroll;
        if (row >= 0 && row < g_pl_matched_n) input_push(-g_pl_matches[row] - 1);
        return 1;
    }
    if (button != 1) return 1;
    /* A click anywhere closes the keys overlay without dragging the window */
    if (g_help_open && !g_bar_mode) {
        g_help_open = 0;
        return 1;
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
    if (g_albumart.ok && in_rect(&R_ART, mx, my)) {
        if (!g_albumart.show_big) close_all_panels();
        input_push(ACT_BIG_COVER);
        return 1;
    }
    if (g_info_open) {
        if (in_rect(&R_INFO_CLOSE, mx, my)) { g_info_open = 0; return 1; }
    }
    if (g_lyrics_open) {
        if (in_rect(&R_LYRICS_CLOSE, mx, my)) { g_lyrics_open = 0; return 1; }
    }
    if (g_pl_open) {
        if (in_rect(&R_PL_CLOSE, mx, my)) { gui_press(&R_PL_CLOSE, ACT_TOGGLE_PL); return 1; }
        if (in_rect(&R_PL_ADD, mx, my))   {
            close_all_panels();
            g_fbrowse.open = 1;
            g_fbrowse.purpose = 1;
            if (!g_fbrowse.n) fbrowse_scan(g_fbrowse.dir[0] ? g_fbrowse.dir : ".");
            return 1;
        }
        if (in_rect(&R_PL_LIBRARY, mx, my)) { close_all_panels(); libp_toggle(); return 1; }
        if (in_rect(&R_PL_SORT, mx, my))  { gui_press(&R_PL_SORT, ACT_PL_SORT); return 1; }
        if (in_rect(&R_PL_CLEAR, mx, my)) { gui_press(&R_PL_CLEAR, ACT_PL_CLEAR); return 1; }
        if (in_rect(&R_PL_SAVE, mx, my))  { gui_press(&R_PL_SAVE, ACT_PL_SAVE); return 1; }
        if (in_rect(&R_PL_LIST, mx, my)) {
            int row = (my - R_PL_LIST.y) / PL_ROW_H + g_pl.scroll;
            if (row >= 0 && row < g_pl_matched_n) {
                int real_idx = g_pl_matches[row];
                if (mx >= R_PL_LIST.x + R_PL_LIST.w - 16) {
                    input_push(-real_idx - 1);
                } else if (!g_pl_filter[0] && !g_pl_filtering && g_pl_matched_n == g_pl.n) {
                    /* Defer play until mouse release so vertical dragging reorders the row */
                    g_pl_drag_row = row;
                    g_pl_drag_real_idx = real_idx;
                    g_pl_drag_start_y = my;
                    g_pl_dragging = 0;
                    g_pl_sel = row;
                } else {
                    input_push(2000 + real_idx);
                }
            }
            return 1;
        }
        if (in_rect(&R_PL_BAR, mx, my) && g_pl_matched_n > PL_ROWS) {
            g_pl.scroll = bar_scroll_at(&R_PL_BAR, my, g_pl_matched_n);
            g_pl_bar_drag = 1;
            return 1;
        }
    }
    if (g_libp.open) {
        if (in_rect(&R_LB_BAR, mx, my) && g_libp.n > PL_ROWS) {
            g_libp.scroll = bar_scroll_at(&R_LB_BAR, my, g_libp.n);
            g_lib_bar_drag = 1;
            return 1;
        }
        if (libp_click(button, mx, my)) return 1;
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
        if (in_rect(&R_EQ_FLAT, mx, my)) { eq_set_all(NULL); return 1; }
        if (in_rect(&R_EQ_SAVE, mx, my)) { gui_push(&R_EQ_SAVE); eq_save_toggle(); return 1; }
        for (int i = 0; i < EQ_USER; i++)
            if (in_rect(&R_EQ_USER[i], mx, my)) { gui_push(&R_EQ_USER[i]); eq_user_pick(i); return 1; }
        for (int p = 0; p < EQ_PRESETS; p++)
            if (in_rect(&R_EQ_PRESET[p], mx, my)) { eq_set_all(EQ_PRESET[p].gain_db); return 1; }
        for (int b = 0; b < EQ_BANDS; b++) {
            GuiRect hit = eq_band_rect(b);
            if (in_rect(&hit, mx, my)) {
                eq_set_band(b, eq_gain_at(my));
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
        int open = !g_pl_open;
        close_all_panels();
        g_pl_open = open;
        if (g_pl_open) {
            pl_update_filter();
            pl_select_current();
            pl_show_current();
        }
        gui_push(&R_LIST);
        return 1;
    }
    if (in_rect(&R_EQ, mx, my))    {
        int open = !g_eq_open;
        close_all_panels();
        g_eq_open = open;
        gui_push(&R_EQ);
        return 1;
    }
    if (in_rect(&R_PREV, mx, my))  { gui_press(&R_PREV, ACT_PREV); return 1; }
    if (in_rect(&R_PLAY, mx, my))  { gui_press(&R_PLAY, ACT_PLAY_PAUSE); return 1; }
    if (in_rect(&R_NEXT, mx, my))  { gui_press(&R_NEXT, ACT_NEXT); return 1; }
    if (in_rect(&R_OPEN, mx, my))  {
        int open = !g_fbrowse.open;
        close_all_panels();
        g_fbrowse.open = open;
        g_fbrowse.purpose = 0;
        if (g_fbrowse.open && !g_fbrowse.n) fbrowse_scan(g_fbrowse.dir[0] ? g_fbrowse.dir : ".");
        gui_push(&R_OPEN);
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
    if (g_pl_drag_row >= 0) {
        if (held && g_pl_open && !g_pl_filter[0] && g_pl_matched_n == g_pl.n) {
            if (!g_pl_dragging && abs(g_mouse_y - g_pl_drag_start_y) >= 6) g_pl_dragging = 1;
            if (g_pl_dragging) {
                int target = (g_mouse_y - R_PL_LIST.y) / PL_ROW_H + g_pl.scroll;
                if (g_mouse_y < R_PL_LIST.y) { g_pl.scroll--; pl_clamp_scroll(); target = g_pl.scroll; }
                else if (g_mouse_y >= R_PL_LIST.y + R_PL_LIST.h) { g_pl.scroll++; pl_clamp_scroll(); target = g_pl.scroll + PL_ROWS - 1; }
                if (target < 0) target = 0;
                if (target >= g_pl.n) target = g_pl.n - 1;
                if (target != g_pl_drag_row && pl_move(g_pl_drag_row, target)) {
                    g_pl_drag_row = target;
                    g_pl_sel = target;
                    pl_update_filter();
                }
            }
        } else {
            g_pl_drag_row = -1;
            g_pl_dragging = 0;
            g_pl_drag_real_idx = -1;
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
    if (g_lib_bar_drag) {
        if (held && g_libp.open && g_libp.n > PL_ROWS)
            g_libp.scroll = bar_scroll_at(&R_LB_BAR, g_mouse_y, g_libp.n);
        else g_lib_bar_drag = 0;
    }
    if (g_eq_drag >= 0 && g_eq_drag < EQ_BANDS) {
        if (held) eq_set_band(g_eq_drag, eq_gain_at(g_mouse_y));
        else      g_eq_drag = -1;
    }
}

/* A mouse button came up: any drag is over; a non-dragged playlist click plays the row */
void handle_release(void) {
    if (g_pl_drag_row >= 0 && !g_pl_dragging && g_pl_drag_real_idx >= 0 && g_pl_drag_real_idx < g_pl.n)
        input_push(2000 + g_pl_drag_real_idx);
    g_vol_drag = g_seek_drag = g_pl_bar_drag = g_fb_bar_drag = g_lib_bar_drag = 0;
    g_pl_drag_row = -1;
    g_pl_dragging = 0;
    g_pl_drag_real_idx = -1;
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

    if (g_pl_open && !bar) {
        if ((key == KEY_ALT_UP || key == KEY_ALT_DOWN) && !g_pl_filter[0] && g_pl_matched_n == g_pl.n && g_pl.n > 1) {
            if (g_pl_sel < 0) pl_select_current();
            int dir = (key == KEY_ALT_UP) ? -1 : 1;
            int dst = g_pl_sel + dir;
            if (g_pl_sel >= 0 && dst >= 0 && dst < g_pl.n && pl_move(g_pl_sel, dst)) {
                g_pl_sel = dst;
                if (g_pl_sel < g_pl.scroll) g_pl.scroll = g_pl_sel;
                if (g_pl_sel >= g_pl.scroll + PL_ROWS) g_pl.scroll = g_pl_sel - PL_ROWS + 1;
                pl_update_filter();
            }
            return;
        }
        if (key == 'f' || key == 'F') {
            gui_press(&R_PL_SORT, ACT_PL_SORT);
            return;
        }
        if (key == 'u' || key == 'U') {
            if (g_pl_matched_n > 0) {
                if (g_pl_sel < 0) pl_select_current();
                if (g_pl_sel >= 0 && g_pl_sel < g_pl_matched_n) {
                    int pos = pl_queue_toggle(g_pl_matches[g_pl_sel]);
                    char note[32];
                    if (pos > 0) snprintf(note, sizeof(note), "PLAY NEXT #%d", pos);
                    else         snprintf(note, sizeof(note), "REMOVED FROM QUEUE");
                    osd_show(note);
                }
            }
            return;
        }
        if (key == 0xFF52 || key == 0xFF54 || key == 0xFF50 || key == 0xFF57 ||
            key == 0xFF55 || key == 0xFF56 || key == 0xFF0D) {
            if (g_pl_matched_n <= 0) return;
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
    }

    if (g_libp.open && !bar && libp_key(key)) return;

    if (g_fbrowse.open && !bar) {
        if (key == 0xFF1B) { g_fbrowse.open = 0; return; }
        if (key == 0xFF08) { fbrowse_go_parent(); return; }
        if (key == 0xFF50 && g_fbrowse.n > 0) { g_fbrowse.sel = 0; g_fbrowse.scroll = 0; return; }
        if (key == 0xFF57 && g_fbrowse.n > 0) {
            g_fbrowse.sel = g_fbrowse.n - 1;
            g_fbrowse.scroll = g_fbrowse.n - PL_ROWS;
            fb_clamp_scroll();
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
            fb_clamp_scroll();
            g_fbrowse.sel = g_fbrowse.scroll;
            return;
        }
        if (key == 0xFF56) { /* PageDown */
            g_fbrowse.scroll += PL_ROWS;
            fb_clamp_scroll();
            g_fbrowse.sel = g_fbrowse.scroll;
            return;
        }
        if (key == 0xFF0D) { fbrowse_activate(g_fbrowse.sel); return; }
    }

    if (g_lyrics_open && !bar) {
        if (key == 0xFF52) { g_lyrics_scroll -= 2; return; }
        if (key == 0xFF54) { g_lyrics_scroll += 2; return; }
        if (key == 0xFF50) { g_lyrics_scroll = 0; return; }
    }

    if (g_conv.open && !bar) {
        if (key == 0xFF0D) { gui_press(&R_CV_GO, ACT_CONV_GO); return; }
        if (key == 0xFF51 && g_conv.state != CONV_RUNNING) {
            int idx = 0;
            for (int i = 0; i < FMT_COUNT; i++) if (FMT_ORDER[i] == g_conv.format) idx = i;
            input_push(ACT_CONV_FMT + FMT_ORDER[(idx + FMT_COUNT - 1) % FMT_COUNT]);
            return;
        }
        if (key == 0xFF53 && g_conv.state != CONV_RUNNING) {
            int idx = 0;
            for (int i = 0; i < FMT_COUNT; i++) if (FMT_ORDER[i] == g_conv.format) idx = i;
            input_push(ACT_CONV_FMT + FMT_ORDER[(idx + 1) % FMT_COUNT]);
            return;
        }
    }

    if (g_eq_open && !bar) {
        if (key == 0xFF1B) {   /* Esc: out of saving first */
            if (g_eq_saving) g_eq_saving = 0;
            else             g_eq_open = 0;
            return;
        }
        if (key == 0xFF51) { if (g_eq_sel_band > 0) g_eq_sel_band--; return; }
        if (key == 0xFF53) { if (g_eq_sel_band + 1 < EQ_BANDS) g_eq_sel_band++; return; }
        if (key == 0xFF52) { eq_set_band(g_eq_sel_band, g_eq.gain_db[g_eq_sel_band] + 1); return; }
        if (key == 0xFF54) { eq_set_band(g_eq_sel_band, g_eq.gain_db[g_eq_sel_band] - 1); return; }
        if (key == 'f' || key == 'F') { eq_set_all(NULL); return; }
        if (key == 'b' || key == 'B') { g_eq.enabled = !g_eq.enabled; return; }
        if (key == 's' || key == 'S') { eq_save_toggle(); return; }
        if (key >= '5' && key < '5' + EQ_USER) { eq_user_pick((int)key - '5'); return; }
        if (key >= '1' && key < '1' + EQ_PRESETS) { eq_set_all(EQ_PRESET[key - '1'].gain_db); return; }
    }

    switch (key) {
    case ' ':        gui_press(bar ? &RB_PLAY : &R_PLAY, ACT_PLAY_PAUSE); break;
    case 'o':
        if (bar) gui_press(&RB_OPEN, ACT_OPEN_FILE);
        else {
            int open = !g_fbrowse.open;
            close_all_panels();
            g_fbrowse.open = open;
            g_fbrowse.purpose = 0;
            if (g_fbrowse.open && !g_fbrowse.n) fbrowse_scan(g_fbrowse.dir[0] ? g_fbrowse.dir : ".");
        }
        break;
    case '/':
        if (!bar) {
            if (!g_pl_open) { close_all_panels(); g_pl_open = 1; }
            g_pl_filtering = 1;
            g_pl_filter[0] = '\0';
            pl_update_filter();
        }
        break;
    case 'e':
        if (!bar) {
            int open = !g_eq_open;
            close_all_panels();
            g_eq_open = open;
        }
        break;
    case 0xFF51:     input_push(ACT_SEEK_BACK); break;                     /* Left = 5 s back */
    case 0xFF53:     input_push(ACT_SEEK_FWD); break;                      /* Right = 5 s forward */
    case 'p':        gui_press(bar ? &RB_PREV : &R_PREV, ACT_PREV); break; /* Previous track */
    case 'n':        gui_press(bar ? &RB_NEXT : &R_NEXT, ACT_NEXT); break; /* Next track */
    case 'm':        gui_press(bar ? &RB_RESTORE : &R_MIN, ACT_TOGGLE_BAR); break; /* Mini bar */
    case 'v':        if (!bar) gui_push(&R_MUTE); toggle_mute(); break;    /* Mute */
    case 't':        input_push(ACT_THEME); break;                         /* Cycle color theme */
    case 'w': case 'V': input_push(ACT_VIZ_MODE); break;                   /* Cycle visualizer mode */
    case 'g':        input_push(ACT_REPLAYGAIN); break;                    /* ReplayGain mode */
    case 'c':        if (!bar) gui_press(&R_CONV, ACT_TOGGLE_CONV); break;
    case 'l':        if (!bar) gui_press(&R_LIST, ACT_TOGGLE_PL); break;
    case 'a':
        if (!bar && g_albumart.ok) {
            if (!g_albumart.show_big) close_all_panels();
            input_push(ACT_BIG_COVER);
        }
        break;
    case 'j':        /* The library */
        if (!bar) {
            int open = g_libp.open;
            close_all_panels();
            if (!open) libp_toggle();
        }
        break;
    case 'h':        /* Favourite: the list's selected row, else the playing track */
        if (g_pl_open && !bar && g_pl_sel >= 0 && g_pl_sel < g_pl_matched_n) lib_like_show(lib_of_item(g_pl_matches[g_pl_sel]));
        else lib_like_show(lib_of_track(&g_eng.trk));
        break;
    case 'i':        /* Metadata inspector overlay */
        if (!bar) {
            int open = !g_info_open;
            close_all_panels();
            g_info_open = open;
        }
        break;
    case 'y':        /* Lyrics: a panel, or in the mini bar the line being sung */
        if (!bar) {
            int open = !g_lyrics_open;
            close_all_panels();
            g_lyrics_open = open;
            if (open) g_lyrics_scroll = 0;
        } else {
            g_lyrics_open = !g_lyrics_open;
            osd_show(!g_lyrics_open ? "LYRICS OFF" : !g_lyrics.n ? "NO LYRICS" : g_lyrics.synced ? "LYRICS ON" : "LYRICS NOT SYNCED");
        }
        break;
    case 'z':        input_push(ACT_SLEEP); break;                         /* Sleep timer */
    case 'b':        input_push(ACT_AB_LOOP); break;                       /* A-B loop */
    case '[':        input_push(ACT_SLOWER); break;                        /* Slower */
    case ']':        input_push(ACT_FASTER); break;                        /* Faster */
    case 'x':        input_push(ACT_XFADE); break;                         /* Crossfade */
    case 0xFF52: case '+': case '=': case 0xFFAB: set_volume(g_volume + 5); break; /* Up, +, keypad + */
    case 0xFF54: case '-': case 0xFFAD:           set_volume(g_volume - 5); break; /* Down, -, keypad - */
    case 'r':        if (!bar) gui_push(&R_REPEAT); cycle_repeat(); break;
    case 's':        if (!bar) gui_push(&R_SHUFFLE); toggle_shuffle(); break;
    case 0xFFFF:     /* Delete: row under the pointer, else the keyboard selection */
        if (g_pl_open && !bar) {
            if (in_rect(&R_PL_LIST, g_mouse_x, g_mouse_y)) {
                int row = (g_mouse_y - R_PL_LIST.y) / PL_ROW_H + g_pl.scroll;
                if (row >= 0 && row < g_pl_matched_n) input_push(-g_pl_matches[row] - 1);
            } else if (g_pl_sel >= 0 && g_pl_sel < g_pl_matched_n) {
                input_push(-g_pl_matches[g_pl_sel] - 1);
            }
        }
        break;
    case 0x1008FF14: input_push(ACT_PLAY_PAUSE); break;                    /* Media keys, when they reach us */
    case 0x1008FF16: input_push(ACT_PREV); break;
    case 0x1008FF17: input_push(ACT_NEXT); break;
    case 0xFF1B:     /* Esc closes a panel, else quits */
        if (g_conv.open && !bar) gui_press(&R_CV_CLOSE, ACT_TOGGLE_CONV);
        else if (g_pl_open && !bar) {
            if (g_pl_filtering || g_pl_filter[0]) {
                g_pl_filtering = 0;
                g_pl_filter[0] = '\0';
                pl_update_filter();
            } else {
                gui_press(&R_PL_CLOSE, ACT_TOGGLE_PL);
            }
        } else if (g_fbrowse.open && !bar) g_fbrowse.open = 0;
        else if (g_eq_open && !bar) g_eq_open = 0;
        else if (g_lyrics_open && !bar) g_lyrics_open = 0;
        else if (g_info_open && !bar) g_info_open = 0;
        else if (g_albumart.ok && g_albumart.show_big && !bar) g_albumart.show_big = 0;
        else input_push(ACT_QUIT);
        break;
    case '?': case 0xFFBE: if (!bar) g_help_open = 1; break;     /* ? or F1: the keys */
    case 'q':        input_push(ACT_QUIT); break;
    default: break;
    }
}
