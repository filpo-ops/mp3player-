/* Lyrics: LRC and plain text parsed, the line being sung found, and lyrics taken
 * from Vorbis comments and from an MP3's ID3 tag */
#include "test.h"
#include "lyrics.h"
#include "track.h"

static int parse(Lyrics *l, const char *text) { return lyrics_parse(l, text, strlen(text)); }

static int line_is(const Lyrics *l, int i, double t, const char *text) {
    return i < l->n && fabs(l->line[i].t - t) < 1e-9 && !strcmp(l->line[i].text, text);
}

/* A Vorbis comment block (as FLAC and Ogg keep them) of the given NUL-terminated
 * comments, ended by an empty string */
static size_t comments(uint8_t *out, const char *const *c) {
    size_t n = 0, count = 0;
    put_le32(out, 6);
    memcpy(out + 4, "vendor", 6);
    n = 14;
    for (; c[count][0]; count++) {
        size_t len = strlen(c[count]);
        put_le32(out + n, (uint32_t)len);
        memcpy(out + n + 4, c[count], len);
        n += 4 + len;
    }
    put_le32(out + 10, (uint32_t)count);
    return n;
}

static void write_file(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (f) { fputs(text, f); fclose(f); }
}

static int comment_lyrics(const char *const *c, const char *want) {
    static uint8_t block[4096];
    Track t;
    memset(&t, 0, sizeof(t));
    flac_comments(&t, block, comments(block, c));
    int ok = want ? t.lyrics && !strcmp(t.lyrics, want) : !t.lyrics;
    if (!ok) printf("  comments gave '%s'\n", t.lyrics ? t.lyrics : "(none)");
    free(t.lyrics);
    return ok;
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

    /* Vorbis comments: LYRICS or UNSYNCEDLYRICS, and synced ones win whichever comes first */
    static const char *const plain_first[] = { "TITLE=x", "LYRICS=just words", "UNSYNCEDLYRICS=[00:01.00]timed", "" };
    static const char *const synced_first[] = { "lyrics=[00:01.00]timed", "UNSYNCEDLYRICS=just words", "" };
    static const char *const two_plain[] = { "UNSYNCEDLYRICS=first", "LYRICS=second", "" };
    static const char *const none[] = { "TITLE=x", "LYRICIST=someone", "" };
    CHECK(comment_lyrics(plain_first, "[00:01.00]timed"), "comments: synced after plain");
    CHECK(comment_lyrics(synced_first, "[00:01.00]timed"), "comments: synced before plain");
    CHECK(comment_lyrics(two_plain, "first"), "comments: the first of two plain");
    CHECK(comment_lyrics(none, NULL), "comments: no lyrics");

    /* Where lyrics come from: song.lrc beside song.mp3, or the tags */
    const char *song = test_tmp("song.mp3"), *lrc = test_tmp("song.lrc"), *upper = test_tmp("other.LRC");
    CHECK(!lyrics_load(&l, song, NULL) && l.n == 0, "load: nothing anywhere");
    CHECK(lyrics_load(&l, song, "[00:01.00]tags") && !strcmp(l.source, "TAGS") && l.synced, "load: the tags alone");
    write_file(lrc, "[00:02.00]file\n");
    CHECK(lyrics_load(&l, song, "[00:01.00]tags") && !strcmp(l.source, "song.lrc") && line_is(&l, 0, 2.0, "file"),
          "load: a synced file over synced tags ('%s')", l.source);
    write_file(lrc, "plain file\n");
    CHECK(lyrics_load(&l, song, "[00:01.00]tags") && !strcmp(l.source, "TAGS"), "load: synced tags over a plain file");
    CHECK(lyrics_load(&l, song, "plain tags") && !strcmp(l.source, "song.lrc"), "load: a plain file over plain tags");
    write_file(lrc, "[00:03.00]Caf\xE9 na\xEFve\n");
    CHECK(lyrics_load(&l, song, NULL) && line_is(&l, 0, 3.0, "Caf\xC3\xA9 na\xC3\xAFve"), "load: a Latin-1 file ('%s')",
          l.n ? l.line[0].text : "");
    write_file(upper, "[00:04.00]upper\n");
    CHECK(lyrics_load(&l, test_tmp("other.flac"), NULL) && !strcmp(l.source, "other.LRC"), "load: .LRC");
    CHECK(lyrics_load(&l, test_tmp("other"), NULL) && !strcmp(l.source, "other.LRC"), "load: a file without an extension");
    CHECK(!lyrics_load(&l, "", NULL), "load: no track");
    lyrics_free(&l);

    /* An MP3 with lyrics in its ID3 tag, loaded as the player loads it */
    FILE *f = fopen("tests/data/tones_44.mp3", "rb");
    static uint8_t mp3[1 << 20];
    size_t got = f ? fread(mp3 + 64, 1, sizeof(mp3) - 128, f) : 0;
    if (f) fclose(f);
    static const uint8_t tag[] = { 'I', 'D', '3', 3, 0, 0, 0, 0, 0, 39 - 10 + 1,
                                   'S', 'Y', 'L', 'T', 0, 0, 0, 20, 0, 0,
                                   3, 'e', 'n', 'g', 2, 1, 0, 'S', 'u', 'n', 'g', 0, 0, 0, 0x30, 0x39,
                                   'O', 'K', 0, 0 };
    memcpy(mp3 + 64 - sizeof(tag), tag, sizeof(tag));
    size_t size = got + sizeof(tag);
    uint8_t *buf = (uint8_t *)malloc(size + 16);
    memcpy(buf, mp3 + 64 - sizeof(tag), size);
    Track t;
    memset(&t, 0, sizeof(t));
    CHECK(got > 0 && track_from_memory("tones.mp3", buf, size, &t), "MP3 with a tag: loads");
    CHECK(t.lyrics && !strcmp(t.lyrics, "[00:12.35]Sung"), "MP3 with a tag: lyrics '%s'", t.lyrics ? t.lyrics : "(none)");
    Track copy;
    memset(&copy, 0, sizeof(copy));
    CHECK(track_share(&t, &copy) && copy.lyrics == t.lyrics, "a shared track shares the lyrics");
    track_free(&copy);
    track_free(&t);

    /* [offset:nan] / [offset:inf] must be ignored rather than corrupting timestamps */
    {
        const char *nan_lrc = "[offset:nan]\n[00:05.00]Second\n[00:01.00]First\n";
        CHECK(lyrics_parse(&l, nan_lrc, strlen(nan_lrc)) && l.n == 2, "offset:nan still parses lines");
        CHECK(isfinite(l.line[0].t) && isfinite(l.line[1].t) && l.line[0].t < l.line[1].t,
              "offset:nan produces finite sorted timestamps");
        lyrics_free(&l);

        /* Non-NUL-terminated exact slice ending in [offset:500 must not read out of bounds */
        const char *raw_slice = "[00:02.00]Line\n[offset:500";
        size_t slen = strlen(raw_slice);
        char *exact = (char *)malloc(slen);
        memcpy(exact, raw_slice, slen);
        CHECK(lyrics_parse(&l, exact, slen) && l.n == 1 && fabs(l.line[0].t - 1.5) < 0.01,
              "non-NUL slice [offset:500 parsed safely (t=%.2f)", l.n ? l.line[0].t : -1.0);
        free(exact);
        lyrics_free(&l);
    }

    return test_done("lyrics");
}
