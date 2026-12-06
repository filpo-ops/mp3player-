/* Input handling: action queue ordering and overflow, and Esc closing big cover view */
#include "test.h"
#include "cover.h"
#include "input.h"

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

    return test_done("input");
}
