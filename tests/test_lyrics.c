/* Lyrics: LRC and plain text parsed, and the line being sung found */
#include "test.h"
#include "lyrics.h"

static int parse(Lyrics *l, const char *text) { return lyrics_parse(l, text, strlen(text)); }

static int line_is(const Lyrics *l, int i, double t, const char *text) {
    return i < l->n && fabs(l->line[i].t - t) < 1e-9 && !strcmp(l->line[i].text, text);
}

int main(void) {
    Lyrics l = { 0 };

    /* Plain LRC: tags skipped, every time form, blanks trimmed, a pause kept */
    CHECK(parse(&l, "[ar:Someone]\n[ti:Song]\n[00:01.00]First line  \n[00:02.5]Second\n"
                    "[00:03:25]Third\n[00:04]Fourth\n[00:05.123]  Fifth\n[00:06.00]\n[1:07.00]Last") && l.synced,
          "LRC: parsed %d synced %d", l.n, l.synced);
    CHECK(l.n == 7, "LRC: %d lines", l.n);
    CHECK(line_is(&l, 0, 1.0, "First line") && line_is(&l, 1, 2.5, "Second") && line_is(&l, 2, 3.25, "Third"),
          "LRC: first lines '%s' '%s' '%s'", l.line[0].text, l.line[1].text, l.line[2].text);
    CHECK(line_is(&l, 3, 4.0, "Fourth") && line_is(&l, 4, 5.123, "Fifth") && line_is(&l, 5, 6.0, ""),
          "LRC: later lines %.3f '%s', pause '%s'", l.line[4].t, l.line[4].text, l.line[5].text);
    CHECK(line_is(&l, 6, 67.0, "Last"), "LRC: last line %.2f '%s'", l.line[6].t, l.line[6].text);

    /* The line being sung */
    CHECK(lyrics_at(&l, 0.5) == -1 && lyrics_at(&l, 1.0) == 0 && lyrics_at(&l, 2.49) == 0 && lyrics_at(&l, 2.5) == 1,
          "at: %d %d %d %d", lyrics_at(&l, 0.5), lyrics_at(&l, 1.0), lyrics_at(&l, 2.49), lyrics_at(&l, 2.5));
    CHECK(lyrics_at(&l, 66.9) == 5 && lyrics_at(&l, 500.0) == 6, "at the end: %d %d", lyrics_at(&l, 66.9), lyrics_at(&l, 500.0));

    /* A line sung twice, lines out of order, CR LF and a byte order mark */
    CHECK(parse(&l, "\xEF\xBB\xBF[00:10.00]B\r\n[00:05.00][00:20.00]Chorus\r\n[00:15.00]C\r\n"), "repeats: parsed");
    CHECK(l.n == 4 && line_is(&l, 0, 5.0, "Chorus") && line_is(&l, 1, 10.0, "B") && line_is(&l, 2, 15.0, "C") &&
          line_is(&l, 3, 20.0, "Chorus"), "repeats: %d lines, '%s' first", l.n, l.n ? l.line[0].text : "");
    CHECK(l.line[0].text == l.line[3].text, "repeats: one copy of the text");

    /* Lines at the same time keep their order; old Mac line ends */
    CHECK(parse(&l, "[00:01.00]one\r[00:01.00]two\r[00:00.50]zero"), "same time: parsed");
    CHECK(l.n == 3 && line_is(&l, 0, 0.5, "zero") && line_is(&l, 1, 1.0, "one") && line_is(&l, 2, 1.0, "two"),
          "same time: '%s' '%s' '%s'", l.line[0].text, l.line[1].text, l.line[2].text);

    /* [offset:+500] brings every line half a second sooner; word times are dropped */
    CHECK(parse(&l, "[offset:+500]\n[00:02.00]<00:02.00>Hel<00:02.40>lo <00:02.80>there\n[00:04.00]x"), "offset: parsed");
    CHECK(l.n == 2 && line_is(&l, 0, 1.5, "Hello there") && line_is(&l, 1, 3.5, "x"),
          "offset: %.2f '%s'", l.line[0].t, l.line[0].text);
    CHECK(parse(&l, "[offset: -250]\n[00:02.00]y") && line_is(&l, 0, 2.25, "y"), "negative offset: %.2f", l.line[0].t);

    /* Not time tags: these stay text in a plain file */
    CHECK(parse(&l, "[Chorus]\n[0:60.00]no\n[:12.00]\n") && !l.synced && l.n == 3, "not times: synced %d, %d lines", l.synced, l.n);

    /* Plain text: blank lines trimmed at the ends and squeezed between verses */
    CHECK(parse(&l, "\n\n  Verse one  \nline two\n\n\n\nVerse two\n\n") && !l.synced, "plain: parsed");
    CHECK(l.n == 4 && !strcmp(l.line[0].text, "Verse one") && !strcmp(l.line[1].text, "line two") &&
          !strcmp(l.line[2].text, "") && !strcmp(l.line[3].text, "Verse two"), "plain: %d lines", l.n);
    CHECK(lyrics_at(&l, 10.0) == -1, "plain: no line is being sung");

    /* Nothing to show */
    CHECK(!parse(&l, "") && l.n == 0 && !l.store, "empty text");
    CHECK(!parse(&l, "\n \n\t\n"), "blank text");
    CHECK(!parse(&l, "[ar:Only tags]\n[00:01.00]\n[00:05.00]  "), "tags and pauses but no words");
    CHECK(lyrics_parse(&l, "[00:01.00]in\0[00:02.00]out", 26) && l.n == 1, "text ends at a NUL: %d lines", l.n);

    CHECK(lyrics_looks_synced("x\n  [00:01.00]y", 15) && !lyrics_looks_synced("x [00:01.00]y", 13), "looks synced");

    /* Long and odd input does not overrun: a line with many time tags */
    char many[2000];
    size_t n = 0;
    for (int i = 0; i < 100; i++) n += (size_t)snprintf(many + n, sizeof(many) - n, "[00:%02d.00]", i % 60);
    snprintf(many + n, sizeof(many) - n, "la");
    CHECK(parse(&l, many) && l.n == 32 && !strcmp(l.line[31].text, "la"), "many tags: %d lines", l.n);
    lyrics_free(&l);
    return test_done("lyrics");
}
