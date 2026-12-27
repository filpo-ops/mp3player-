/* The playlist panel: rows, scroll bar and the search that narrows them */
#include "plpanel.h"
#include "controls.h"
#include "library.h"
#include "playlist.h"

const GuiRect R_PL_PANEL = PANEL_RECT(12, 132, 696, 178);
const GuiRect R_PL_LIST  = PANEL_RECT(26, 160, 652, PL_ROWS * PL_ROW_H);
const GuiRect R_PL_BAR   = PANEL_RECT(682, 160, 12, PL_ROWS * PL_ROW_H);
const GuiRect R_PL_LIBRARY = PANEL_RECT(374, 136, 74, 16);
const GuiRect R_PL_SORT  = PANEL_RECT(454, 136, 48, 16);
const GuiRect R_PL_SAVE  = PANEL_RECT(508, 136, 46, 16);
const GuiRect R_PL_ADD   = PANEL_RECT(560, 136, 46, 16);
const GuiRect R_PL_CLEAR = PANEL_RECT(612, 136, 58, 16);
const GuiRect R_PL_CLOSE = PANEL_RECT(676, 136, 24, 16);

/* Playlist search / fuzzy filter */
char g_pl_filter[64] = "";
int g_pl_filtering = 0;
int *g_pl_matches = NULL;
int g_pl_matched_n = 0;
int g_pl_sel = -1;
int g_pl_drag_row = -1;
int g_pl_dragging = 0;
static int g_pl_matches_cap = 0;
static uint64_t g_pl_last_rev = UINT64_MAX;
static char g_pl_last_filter[64] = "";

void pl_select_current(void) {
    g_pl_sel = g_pl_matched_n > 0 ? 0 : -1;
    for (int i = 0; i < g_pl_matched_n; i++)
        if (g_pl_matches[i] == g_pl.cur) { g_pl_sel = i; break; }
}

void pl_update_filter(void) {
    int need = g_pl.n > 0 ? g_pl.n : 1;
    if (!g_pl_matches || need > g_pl_matches_cap) {
        int cap = g_pl_matches_cap ? g_pl_matches_cap : 128;
        while (cap < need) cap *= 2;
        int *grown = (int *)realloc(g_pl_matches, sizeof(int) * (size_t)cap);
        if (grown) {
            g_pl_matches = grown;
            g_pl_matches_cap = cap;
        }
    }
    g_pl_matched_n = 0;
    if (!g_pl_matches || g_pl_matches_cap <= 0) return;
    int lim = g_pl.n < g_pl_matches_cap ? g_pl.n : g_pl_matches_cap;
    if (!g_pl_filter[0]) {
        for (int i = 0; i < lim; i++) g_pl_matches[g_pl_matched_n++] = i;
    } else {
        for (int i = 0; i < lim; i++) {
            if (strcasestr(g_pl.it[i].label, g_pl_filter) || strcasestr(g_pl.it[i].path, g_pl_filter)) {
                g_pl_matches[g_pl_matched_n++] = i;
            }
        }
    }
    g_pl_last_rev = g_pl.rev;
    snprintf(g_pl_last_filter, sizeof(g_pl_last_filter), "%s", g_pl_filter);
    int top = g_pl_matched_n - PL_ROWS;
    if (g_pl.scroll > top) g_pl.scroll = top;
    if (g_pl.scroll < 0) g_pl.scroll = 0;
    if (g_pl_matched_n == 0) g_pl_sel = -1;
    else if (g_pl_sel >= g_pl_matched_n) g_pl_sel = g_pl_matched_n - 1;
}

void pl_clamp_scroll(void) {
    int top = (g_pl_filtering || g_pl_filter[0] ? g_pl_matched_n : g_pl.n) - PL_ROWS;
    if (g_pl.scroll > top) g_pl.scroll = top;
    if (g_pl.scroll < 0) g_pl.scroll = 0;
}

void gui_playlist(int cur_sec) {
    const int ox = PANEL_X, oy = PANEL_Y;
    char sub[80], len[16], num[12];
    long total = 0;
    int unknown = 0;
    for (int i = 0; i < g_pl.n; i++) {
        if (g_pl.it[i].secs >= 0) total += g_pl.it[i].secs;
        else unknown = 1;
    }
    fmt_time(len, sizeof(len), (int)total);
    int filter_changed = strcmp(g_pl_filter, g_pl_last_filter) != 0;
    int need_refilter = !g_pl_matches || filter_changed ||
        (g_pl.rev != g_pl_last_rev && (g_pl_filter[0] || g_pl_matched_n != g_pl.n));
    if (need_refilter) pl_update_filter();
    else if (g_pl.rev != g_pl_last_rev) g_pl_last_rev = g_pl.rev;
    if (g_pl.scroll < 0) g_pl.scroll = 0;

    if (g_pl_filtering || g_pl_filter[0]) {
        double now = now_seconds();
        unsigned tick = (unsigned)(now * 20.0);
        snprintf(sub, sizeof(sub), "FIND: %s%s (%d / %d)", g_pl_filter, (tick % 20 < 10) ? "_" : " ", g_pl_matched_n, g_pl.n);
    } else {
        if (g_pl.n == 0) snprintf(sub, sizeof(sub), "EMPTY");
        else if (g_pl.queue_n > 0) snprintf(sub, sizeof(sub), "%d TRK %s%s  Q:%d", g_pl.n, unknown ? "~" : "", len, g_pl.queue_n);
        else snprintf(sub, sizeof(sub), "%d TRACK%s  %s%s", g_pl.n, g_pl.n == 1 ? "" : "S", unknown ? "~" : "", len);
    }

    gui_panel(ox + 12, oy + 132, 696, 178, C_PANEL, C_PANEL_HI, 8);
    gui_heading(ox + 24, oy + 140, 340, "PLAYLIST", sub);
    int push = gui_button(&R_PL_LIBRARY, &BTN_DARK);
    gui_text(R_PL_LIBRARY.x + (R_PL_LIBRARY.w - TEXT_W("LIBRARY", 1)) / 2 + push, R_PL_LIBRARY.y + 4 + push, "LIBRARY", C_ICE, 1);
    push = gui_button(&R_PL_SORT, &BTN_DARK);
    gui_text(R_PL_SORT.x + (R_PL_SORT.w - TEXT_W("SORT", 1)) / 2 + push, R_PL_SORT.y + 4 + push, "SORT", C_YELLOW, 1);
    push = gui_button(&R_PL_SAVE, &BTN_DARK);
    gui_text(R_PL_SAVE.x + (R_PL_SAVE.w - TEXT_W("SAVE", 1)) / 2 + push, R_PL_SAVE.y + 4 + push, "SAVE", C_LIME, 1);
    push = gui_button(&R_PL_ADD, &BTN_DARK);
    gui_text(R_PL_ADD.x + (R_PL_ADD.w - TEXT_W("ADD", 1)) / 2 + push, R_PL_ADD.y + 4 + push, "ADD", C_CYAN, 1);
    push = gui_button(&R_PL_CLEAR, &BTN_DARK);
    gui_text(R_PL_CLEAR.x + (R_PL_CLEAR.w - TEXT_W("CLEAR", 1)) / 2 + push, R_PL_CLEAR.y + 4 + push, "CLEAR", C_PINK, 1);
    push = gui_button(&R_PL_CLOSE, &BTN_DARK);
    gui_icon(&ICON_CLOSE, R_PL_CLOSE.x + 7 + push, R_PL_CLOSE.y + 3 + push, C_ICE, 2);

    gui_screen(ox + 22, oy + 156, 676, 148);
    if (g_pl_matched_n == 0) {
        const char *hint = g_pl_filter[0] ? "NO MATCHING TRACKS FOUND [ESC] CLEAR" : "DROP FILES OR FOLDERS HERE, OR PRESS ADD";
        gui_text(R_PL_LIST.x + (R_PL_LIST.w - TEXT_W(hint, 1)) / 2, R_PL_LIST.y + 64, hint, C_MUTED, 1);
        return;
    }
    for (int r = 0; r < PL_ROWS && g_pl.scroll + r < g_pl_matched_n; r++) {
        int i = g_pl_matches[g_pl.scroll + r], y = R_PL_LIST.y + r * PL_ROW_H;
        const PlItem *it = &g_pl.it[i];
        GuiRect row = { R_PL_LIST.x, y, R_PL_LIST.w, PL_ROW_H };
        int here = gui_hover(&row), cur = (i == g_pl.cur), sel = (g_pl.scroll + r == g_pl_sel);
        int dragged = (g_pl_dragging && g_pl_drag_row == g_pl.scroll + r);
        if (dragged) gui_rect(row.x, y, row.w, PL_ROW_H, C_PANEL_HI);
        else if (cur) gui_rect(row.x, y, row.w, PL_ROW_H, C_BLUE_LO);
        else if (sel || here) gui_rect(row.x, y, row.w, PL_ROW_H, C_PANEL_HOV);
        if (dragged) gui_rect(row.x + 2, y + 1, 3, PL_ROW_H - 2, C_YELLOW);
        else if (sel) gui_rect(row.x + 2, y + 2, 2, PL_ROW_H - 4, C_CYAN);
        uint32_t ink = it->bad ? C_RED : dragged ? C_YELLOW : cur ? C_YELLOW : (sel || here) ? C_WHITE : C_ICE;

        snprintf(num, sizeof(num), "%d", i + 1);
        if (cur) {
            gui_rect(row.x + 20, y + 3, 4, 8, C_YELLOW);
            gui_rect(row.x + 24, y + 5, 2, 4, C_YELLOW);
        } else {
            gui_small(row.x + 30 - SMALL_W(num), y + 4, num, C_MUTED);
        }

        /* Length flush right; Play Next badge Q1/Q2 beside it; under the pointer, X removes */
        int right = row.x + row.w - 4;
        if (here && !g_pl_dragging) {
            gui_icon(&ICON_CLOSE, right - 10, y + 2, C_PINK, 2);
            right -= 16;
        }
        char time_text[48] = "";
        if (it->bad) snprintf(time_text, sizeof(time_text), "UNREADABLE");
        else if (cur) {
            char now[16];
            fmt_time(now, sizeof(now), cur_sec);
            if (it->secs >= 0) { fmt_time(len, sizeof(len), it->secs); snprintf(time_text, sizeof(time_text), "%s / %s", now, len); }
            else snprintf(time_text, sizeof(time_text), "%s", now);
        } else if (it->secs >= 0) fmt_time(time_text, sizeof(time_text), it->secs);
        else snprintf(time_text, sizeof(time_text), "--:--");
        int time_w = SMALL_W(time_text);
        gui_small(right - time_w, y + 4, time_text, it->bad ? C_RED : cur ? C_YELLOW : C_DIM);
        int text_right = right - time_w - 8;
        int qpos = pl_queue_pos(i);
        if (qpos > 0) {
            char qbuf[12];
            snprintf(qbuf, sizeof(qbuf), "Q%d", qpos);
            int qw = SMALL_W(qbuf) + 6;
            gui_rect(text_right - qw, y + 2, qw, 10, C_PANEL_LO);
            gui_small(text_right - qw + 3, y + 4, qbuf, C_LIME);
            text_right -= qw + 6;
        }

        int track = lib_find(it->path, it->cue);
        if (track >= 0 && g_lib.t[track].liked) {
            gui_icon(&ICON_HEART, text_right - 7, y + 4, C_PINK, 1);
            text_right -= 13;
        }

        g_clip = (GuiRect){ row.x + 38, y, text_right - (row.x + 38), PL_ROW_H };
        gui_text(row.x + 38, y + 3, it->label, ink, 1);
        g_clip = FULL_CLIP;
    }
    /* Scroll bar, only when there is more than fits */
    if (g_pl_matched_n > PL_ROWS) {
        const GuiRect *b = &R_PL_BAR;
        gui_rect(b->x + 4, b->y, 4, b->h, C_SEG_OFF);
        int th = b->h * PL_ROWS / g_pl_matched_n;
        if (th < 10) th = 10;
        int ty = b->y + (b->h - th) * g_pl.scroll / (g_pl_matched_n - PL_ROWS);
        gui_rect(b->x + 2, ty & ~1, 8, th, gui_hover(b) ? C_ICE : C_CYAN);
    }
}
