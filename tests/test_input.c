/* Input handling: action queue ordering and overflow, dragging, and Esc closing big cover view */
#include "test.h"
#include "cover.h"
#include "gui.h"
#include "input.h"
#include "panels.h"
#include "playlist.h"
#include "plpanel.h"
#include "sound.h"

int main(void) {
    /* Empty queue pops 0; pushing 0 is a no-op */
    CHECK(input_pop() == 0, "empty queue pops 0");
    input_push(0);
    CHECK(input_pop() == 0, "pushing 0 is ignored");

    /* Concurrent key presses keep FIFO order instead of clobbering each other */
    handle_key('n');
    handle_key(' ');
    handle_key('z');
    CHECK(input_pop() == 41, "first queued action is Next (41)");
    CHECK(input_pop() == 1, "second queued action is Play/Pause (1)");
    CHECK(input_pop() == 60, "third queued action is Sleep timer (60)");
    CHECK(input_pop() == 0, "queue drains back to 0");

    /* Overflow drops the oldest entries and preserves the newest (including quit) */
    for (int i = 1; i <= 40; i++) input_push(i);
    input_push(5);
    int last = 0, count = 0, act;
    while ((act = input_pop()) != 0) { last = act; count++; }
    CHECK(count == 31, "ring buffer holds capacity - 1 entries (%d)", count);
    CHECK(last == 5, "newest action survives overflow (%d)", last);

    /* Esc closes big cover view rather than queueing quit */
    g_albumart.ok = 1;
    g_albumart.show_big = 1;
    handle_key(0xFF1B);
    CHECK(g_albumart.show_big == 0, "Esc closes big cover view");
    CHECK(input_pop() == 0, "Esc closing big cover does not quit");

    /* Esc with nothing open queues quit (5) */
    handle_key(0xFF1B);
    CHECK(input_pop() == 5, "Esc with no panel open queues quit");

    /* Seek bar click-and-drag: tracks movement, clamps at edges, stops on release */
    g_bar_mode = 0;
    CHECK(handle_mouse_click(1, R_SEEK.x + R_SEEK.w / 2, R_SEEK.y + R_SEEK.h / 2) == 1, "seek bar click handled");
    int s0 = input_pop();
    CHECK(s0 >= 1495 && s0 <= 1505, "seek click midpoint (%d)", s0);
    g_mouse_x = R_SEEK.x + R_SEEK.w + 50;
    handle_drag(1);
    CHECK(input_pop() == 1999, "seek drag clamps at 999");
    handle_drag(1);
    CHECK(input_pop() == 0, "seek drag deduplicates unchanged pct");
    handle_release();
    g_mouse_x = R_SEEK.x;
    handle_drag(1);
    CHECK(input_pop() == 0, "seek drag stops after release");

    /* The equalizer: S or SAVE, then a slot, keeps the bands; the slot alone brings them
     * back; without SAVE an empty slot changes nothing, and Esc only takes SAVE back */
    handle_key('e');
    handle_key('2');
    CHECK(g_eq_open && eq_is_set_to(EQ_PRESET[1].gain_db), "2 is the second preset");
    handle_key('5');
    CHECK(eq_is_set_to(EQ_PRESET[1].gain_db), "an empty slot leaves the bands");
    handle_key('s');
    handle_key(0xFF1B);
    CHECK(g_eq_open && !g_eq_saving, "Esc takes SAVE back and leaves the panel open");
    handle_key('s');
    handle_key('5');
    CHECK(g_eq_user[0].set && !g_eq_saving, "S 5 saves as M1");
    eq_set_band(9, -7);
    handle_mouse_click(1, R_EQ_SAVE.x + 4, R_EQ_SAVE.y + 4);
    handle_mouse_click(1, R_EQ_USER[2].x + 4, R_EQ_USER[2].y + 4);
    handle_key('f');
    CHECK(eq_is_set_to((int[EQ_BANDS]){ 0 }), "F is flat");
    handle_mouse_click(1, R_EQ_USER[2].x + 4, R_EQ_USER[2].y + 4);
    CHECK(g_eq.gain_db[9] == -7, "M3 has the bands saved with the mouse (%d)", g_eq.gain_db[9]);
    handle_key('5');
    CHECK(eq_is_set_to(EQ_PRESET[1].gain_db), "and M1 those saved with the keys");
    for (int b = 0; b < EQ_BANDS; b++) {
        GuiRect r = eq_band_rect(b);
        handle_mouse_click(1, r.x + r.w / 2, r.y + 2);
        CHECK(g_eq.gain_db[b] == 12, "a click at the top of slider %d gives %d dB", b, g_eq.gain_db[b]);
        handle_release();
    }
    eq_set_all(NULL);
    handle_key(0xFF1B);
    CHECK(!g_eq_open && input_pop() == 0, "Esc closes the panel");

    /* Playlist scrollbar drag clamps within 0..matched - PL_ROWS */
    pl_clear();
    for (int i = 0; i < 20; i++) {
        char p[32];
        snprintf(p, sizeof(p), "/tmp/track_%02d.mp3", i);
        pl_append(p);
    }
    pl_update_filter();
    g_pl_open = 1;
    CHECK(handle_mouse_click(1, R_PL_BAR.x + 2, R_PL_BAR.y) == 1, "playlist scrollbar click");
    CHECK(g_pl.scroll == 0, "playlist scrollbar top = 0");
    g_mouse_y = R_PL_BAR.y + R_PL_BAR.h + 20;
    handle_drag(1);
    CHECK(g_pl.scroll == 20 - PL_ROWS, "playlist scrollbar drag clamps at bottom (%d)", g_pl.scroll);
    handle_release();

    /* Playlist keyboard navigation: Up/Down/End/Enter/Delete */
    g_mouse_x = g_mouse_y = -1;
    g_pl.scroll = 0;
    g_pl_sel = 0;
    handle_key(0xFF54); /* Down -> 1 */
    handle_key(0xFF54); /* Down -> 2 */
    CHECK(g_pl_sel == 2, "playlist Down moves selection to 2 (%d)", g_pl_sel);
    handle_key(0xFF0D); /* Enter -> play item 2 */
    CHECK(input_pop() == 2002, "playlist Enter queues item 2");
    handle_key(0xFF57); /* End -> 19 */
    CHECK(g_pl_sel == 19 && g_pl.scroll == 20 - PL_ROWS, "playlist End jumps to last row (%d, scroll %d)", g_pl_sel, g_pl.scroll);
    handle_key(0xFFFF); /* Delete -> remove item 19 */
    CHECK(input_pop() == -20, "playlist Delete removes selected row");
    handle_key(0xFF50); /* Home -> 0 */
    CHECK(g_pl_sel == 0 && g_pl.scroll == 0, "playlist Home returns to top");

    /* Alt+Down / Alt+Up reorder tracks; 'u' toggles Play Next; 'f' triggers Sort */
    char first_path[64], second_path[64];
    snprintf(first_path, sizeof(first_path), "%s", g_pl.it[0].path);
    snprintf(second_path, sizeof(second_path), "%s", g_pl.it[1].path);
    handle_key(KEY_ALT_DOWN);
    CHECK(g_pl_sel == 1 && !strcmp(g_pl.it[0].path, second_path) && !strcmp(g_pl.it[1].path, first_path),
          "Alt+Down reorders track 0 to 1");
    handle_key(KEY_ALT_UP);
    CHECK(g_pl_sel == 0 && !strcmp(g_pl.it[0].path, first_path), "Alt+Up restores track 0");
    handle_key('u');
    CHECK(pl_queue_pos(0) == 1, "'u' enqueues selected row as Play Next #1");
    handle_key('u');
    CHECK(pl_queue_pos(0) == 0, "'u' again unqueues selected row");
    handle_key('f');
    CHECK(input_pop() == ACT_PL_SORT, "'f' pushes ACT_PL_SORT");

    /* Mouse drag on playlist row reorders without firing play */
    g_mouse_x = R_PL_LIST.x + 60;
    g_mouse_y = R_PL_LIST.y + 4;
    CHECK(handle_mouse_click(1, g_mouse_x, g_mouse_y) == 1, "playlist row press");
    g_mouse_y = R_PL_LIST.y + PL_ROW_H * 2 + 4;
    handle_drag(1);
    handle_release();
    CHECK(!strcmp(g_pl.it[2].path, first_path), "mouse drag moved track 0 to 2");
    CHECK(input_pop() == 0, "dragging a playlist row does not start playback");

    g_pl_open = 0;
    pl_clear();

    return test_done("input");
}
