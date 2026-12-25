/* The font for Japanese, Chinese and Korean text: 12 x 12 pixels to a character */
#include "cjk.h"
#include "cjk_font.h"

/* Where in CJK_GLYPH each run starts */
static int g_run_at[CJK_RUNS];

static void runs_init(void) {
    int at = 0;
    for (int i = 0; i < CJK_RUNS; i++) {
        g_run_at[i] = at;
        at += CJK_RUN[i].count;
    }
}

/* cp's place in CJK_GLYPH, or -1 */
static int glyph_index(uint32_t cp) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, runs_init);
    int lo = 0, hi = CJK_RUNS - 1;
    if (cp < CJK_RUN[0].first || cp > 0xFFFF) return -1;
    while (lo < hi) {   /* the last run that starts at or before cp */
        int mid = (lo + hi + 1) / 2;
        if (CJK_RUN[mid].first <= cp) lo = mid;
        else hi = mid - 1;
    }
    int in = (int)(cp - CJK_RUN[lo].first);
    return in < CJK_RUN[lo].count ? g_run_at[lo] + in : -1;
}

int cjk_glyph(uint32_t cp, uint16_t rows[CJK_SIZE]) {
    int at = glyph_index(cp);
    if (at < 0) return 0;
    const char *p = CJK_GLYPH[at / 4] + at % 4 * CJK_SIZE * 2;
    for (int r = 0; r < CJK_SIZE; r++, p += 2) rows[r] = (uint16_t)((p[0] - '0') << 6 | (p[1] - '0'));
    return 1;
}

int cjk_width(uint32_t cp) {
    if (glyph_index(cp) < 0) return 0;
    return cp >= 0xFF61 && cp <= 0xFFDC ? CJK_SIZE / 2 : CJK_SIZE;
}
