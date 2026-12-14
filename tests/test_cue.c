/* CUE sheets: reading one (tracks, names, where each starts, the files it names),
 * a folder's sheet standing in for the file it splits, saving and restoring its
 * tracks; and a track cut out of a file plays exactly that file's samples, in
 * every format, so one track runs on into the next without a seam. */
#include "test.h"
#include "engine.h"
#include "mp3dec.h"
#include "convert.h"
#include "playlist.h"
#include "state.h"
#include "track.h"

static void write_text(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (f) { fputs(text, f); fclose(f); }
}

/* Every sample of a track, interleaved; *n gets the count per channel */
static int32_t *decode_all(Track *t, long *n) {
    Mp3Decoder *dec = (Mp3Decoder *)malloc(sizeof(Mp3Decoder));
    int32_t *all = (int32_t *)calloc((size_t)t->total_frames * 1152 * 2 + 1, sizeof(int32_t));
    static int32_t blk[1152 * 2];
    track_start(dec, t);
    *n = 0;
    for (int f = 0; f < t->total_frames; f++) {
        int got = track_read_block(t, dec, f, blk);
        if (got > 0) memcpy(all + *n * t->channels, blk, sizeof(int32_t) * (size_t)got * t->channels);
        if (got > 0) *n += got;
    }
    free(dec);
    return all;
}

/* Stretches of a file played alone are the file's own samples at those places */
static void check_ranges(const char *path, const char *what) {
    Track whole, part;
    memset(&whole, 0, sizeof(whole));
    memset(&part, 0, sizeof(part));
    if (!load_track(path, &whole)) { CHECK(0, "%s does not load", what); return; }
    long n, m;
    int32_t *all = decode_all(&whole, &n);
    int ch = whole.channels;
    /* not on a block's edge, then one running to the end */
    const long cuts[3][2] = { { 0, 3001 }, { 3001, 9000 }, { 12001, 0 } };
    for (int k = 0; k < 3; k++) {
        load_track(path, &part);
        long first = cuts[k][0], count = cuts[k][1] ? cuts[k][1] : n - first;
        CHECK(track_set_range(&part, first, cuts[k][1]), "%s: range %ld+%ld refused", what, first, count);
        int32_t *got = decode_all(&part, &m);
        CHECK(m == count && part.total_samples == count, "%s: range %ld+%ld gives %ld samples", what, first, count, m);
        CHECK(m == count && !memcmp(got, all + first * ch, sizeof(int32_t) * (size_t)(count * ch)),
              "%s: range %ld+%ld differs from the whole file there", what, first, count);
        free(got);
    }
    load_track(path, &part);
    CHECK(!track_set_range(&part, n, 0), "%s: a range past the end is refused", what);

    /* The next track had from this one without reading the file again: the same
     * samples, and still there once the first is gone */
    Track next;
    memset(&next, 0, sizeof(next));
    track_set_range(&part, 0, 3001);
    CHECK(track_share(&part, &next) && next.buf == part.buf && *part.shares == 2, "%s: sharing the file", what);
    CHECK(track_set_range(&next, 3001, 9000), "%s: a range of the shared file", what);
    int32_t *got = decode_all(&next, &m);
    CHECK(m == 9000 && !memcmp(got, all + 3001 * ch, sizeof(int32_t) * 9000 * (size_t)ch), "%s: the shared file's range differs", what);
    free(got);
    track_free(&part);
    got = decode_all(&next, &m);
    CHECK(m == 9000 && !memcmp(got, all + 3001 * ch, sizeof(int32_t) * 9000 * (size_t)ch), "%s: the shared file, alone", what);
    free(got);
    track_free(&next);
    track_free(&whole);
    free(all);
}

int main(void) {
    init_dsp_tables();

    /* Ranges, in all the formats: MP3 (MPEG-1 and 2, from their file's middle frames),
     * Ogg Vorbis, and WAV and FLAC made from it */
    check_ranges("tests/data/tones_44.mp3", "MPEG-1");
    check_ranges("tests/data/tones_22.mp3", "MPEG-2");
    check_ranges("tests/data/tones_vorbis.ogg", "Vorbis");
    char err[96] = "";
    const char *wav = test_tmp("tones.wav"), *flac = test_tmp("tones.flac");
    CHECK(convert_file("tests/data/tones_vorbis.ogg", wav, FMT_WAV, 0, -1, err, sizeof(err)), "to WAV: %s", err);
    CHECK(convert_file("tests/data/tones_vorbis.ogg", flac, FMT_FLAC, 0, -1, err, sizeof(err)), "to FLAC: %s", err);
    check_ranges(wav, "WAV");
    check_ranges(flac, "FLAC");

    /* A sheet: album names, one track's own performer, a pregap, a data track,
     * an INDEX 00 alone, Latin-1 text, and a FILE named .wav that is now .flac */
    char dir[640], path[1024], sheet[1024];
    snprintf(dir, sizeof(dir), "%s", test_tmp("album"));
    mkdir(dir, 0700);
    char album_flac[1024], other_mp3[1024], bonus[1024];
    snprintf(album_flac, sizeof(album_flac), "%s/Album.flac", dir);
    snprintf(other_mp3, sizeof(other_mp3), "%s/Other.mp3", dir);
    snprintf(bonus, sizeof(bonus), "%s/Bonus.mp3", dir);
    if (link(flac, album_flac) != 0) CHECK(symlink(flac, album_flac) == 0, "cannot make %s", album_flac);
    write_text(other_mp3, "");
    write_text(bonus, "");
    snprintf(sheet, sizeof(sheet), "%s/Album.cue", dir);
    write_text(sheet,
               "REM GENRE Test\r\n"
               "PERFORMER \"Band\"\r\n"
               "TITLE \"The Album\"\r\n"
               "FILE \"Album.wav\" WAVE\r\n"
               "  TRACK 01 AUDIO\r\n"
               "    TITLE \"One\"\r\n"
               "    INDEX 01 00:00:00\r\n"
               "  TRACK 02 AUDIO\r\n"
               "    TITLE \"Caf\xE9\"\r\n"
               "    PERFORMER \"Guest\"\r\n"
               "    INDEX 00 00:00:10\r\n"
               "    INDEX 01 00:00:15\r\n"
               "  TRACK 03 MODE1/2352\r\n"
               "    INDEX 01 00:00:30\r\n"
               "  TRACK 04 AUDIO\r\n"
               "    INDEX 00 00:00:40\r\n"
               "FILE \"Bonus.mp3\" MP3\r\n"
               "  TRACK 05 AUDIO\r\n"
               "    TITLE \"Five\"\r\n"
               "    INDEX 01 01:02:03\r\n"
               "FILE \"Gone.wav\" WAVE\r\n"
               "  TRACK 06 AUDIO\r\n"
               "    INDEX 01 00:00:00\r\n");
    pl_clear();
    CHECK(pl_add_path(sheet, 1, 1, 0) == 4 && g_pl.n == 0, "counting a sheet's tracks");
    CHECK(pl_add_path(sheet, 1, 0, 0) == 4 && g_pl.n == 4, "a sheet's tracks: %d", g_pl.n);
    if (g_pl.n == 4) {
        const PlItem *it = g_pl.it;
        CHECK(!strcmp(it[0].path, album_flac) && !strcmp(it[3].path, bonus), "the files: %s, %s", it[0].path, it[3].path);
        CHECK(it[0].cue->start == 0 && it[0].cue->end == 15 && it[1].cue->start == 15 && it[1].cue->end == 30 &&
              it[2].cue->start == 40 && it[2].cue->end == -1 && it[3].cue->start == (62 * 75 + 3),
              "where they start and end: %d-%d %d-%d %d-%d %d", it[0].cue->start, it[0].cue->end, it[1].cue->start,
              it[1].cue->end, it[2].cue->start, it[2].cue->end, it[3].cue->start);
        CHECK(!strcmp(it[0].label, "Band - One") && !strcmp(it[1].cue->title, "Caf\xC3\xA9") &&
              !strcmp(it[1].cue->performer, "Guest") && !strcmp(it[2].cue->title, "Track 04") &&
              !strcmp(it[3].cue->album, "The Album"), "names: '%s' '%s' '%s' '%s'", it[0].label, it[1].cue->title,
              it[1].cue->performer, it[2].cue->title);
        CHECK(it[0].secs == 0 && it[2].secs == -1 && it[0].probed && !it[2].probed, "lengths: %d %d", it[0].secs, it[2].secs);
    }

    /* Playing a sheet's track: its stretch of the file, under its names */
    Track t;
    memset(&t, 0, sizeof(t));
    long rate = 0;
    if (g_pl.n == 4 && pl_load(1, &t, NULL)) {
        rate = t.sample_rate;
        CHECK(t.total_samples == 15 * rate / 75 && t.base == 15 * rate / 75, "track 2: %ld samples from %ld", t.total_samples, t.base);
        CHECK(!strcmp(t.title, "Guest - Caf\xC3\xA9") && !strcmp(t.tags.album, "The Album") && t.tags.track_no == 2,
              "track 2's names: '%s' '%s' %d", t.title, t.tags.album, t.tags.track_no);
        CHECK(pl_item_is(1, &t) && !pl_item_is(0, &t) && !pl_item_is(2, &t), "which item the track is");
        Track u;
        memset(&u, 0, sizeof(u));
        CHECK(pl_shares(2, &t) && !pl_shares(3, &t) && pl_load(2, &u, &t) && u.buf == t.buf && pl_item_is(2, &u),
              "the sheet's next track shares the file");
        track_free(&u);
    } else {
        CHECK(0, "track 2 does not load");
    }
    CHECK(g_pl.n == 4 && pl_load(2, &t, NULL) && t.total_samples == 26460 - 40 * 588, "track 4 runs to the end: %ld", t.total_samples);
    track_free(&t);

    /* A folder with a sheet: its tracks in place of the file it splits */
    pl_clear();
    CHECK(pl_add_path(dir, 1, 0, 0) == 5, "the folder: %d", g_pl.n);
    CHECK(g_pl.n == 5 && g_pl.it[0].cue && g_pl.it[3].cue && !g_pl.it[4].cue && !strcmp(g_pl.it[4].path, other_mp3),
          "the folder's items: the sheet's four, then Other.mp3");
    pl_set_folder(album_flac);
    CHECK(g_pl.cur == 0 && g_pl.it[0].cue, "opening the album's file starts at its first track");

    /* Saved and restored with the list; an M3U names the sheet once */
    char xdg[700];
    snprintf(xdg, sizeof(xdg), "%s/config", dir);
    mkdir(xdg, 0700);
    setenv("XDG_CONFIG_HOME", xdg, 1);
    memset(&t, 0, sizeof(t));
    g_pl.cur = 1;
    pl_load(1, &t, NULL);
    state_save(&t, 0.25);
    pl_clear();
    pl_load_saved();
    char resume[1024];
    double at;
    int item;
    state_load(resume, sizeof(resume), &at, &item);
    CHECK(g_pl.n == 5 && g_pl.it[1].cue && g_pl.it[1].cue->start == 15 && !strcmp(g_pl.it[1].label, "Guest - Caf\xC3\xA9") &&
          !strcmp(g_pl.it[1].cue->sheet, sheet) && !g_pl.it[4].cue, "the list restored: %d items, '%s' from '%s'", g_pl.n,
          g_pl.n > 1 ? g_pl.it[1].label : "", g_pl.n > 1 && g_pl.it[1].cue ? g_pl.it[1].cue->sheet : "-");
    CHECK(item == 1 && !strcmp(resume, album_flac) && fabs(at - 0.25) < 1e-6, "the playing item restored: %d", item);
    track_free(&t);
    const char *m3u = test_tmp("cue.m3u8");
    CHECK(pl_save_m3u(m3u) == 5, "saving the list");
    FILE *f = fopen(m3u, "rb");
    char text[4096] = "", want[4096];
    if (f) { text[fread(text, 1, sizeof(text) - 1, f)] = '\0'; fclose(f); }
    snprintf(want, sizeof(want), "#EXTM3U\nalbum/Album.cue\n#EXTINF:-1,Other\nalbum/Other.mp3\n");
    CHECK(!strcmp(text, want), "the M3U:\n%s", text);
    pl_clear();
    CHECK(pl_add_path(m3u, 1, 0, 0) == 5 && g_pl.it[2].cue, "the M3U read back");
    pl_clear();

    snprintf(path, sizeof(path), "%s/mp3_player/state", xdg);
    unlink(path);
    snprintf(path, sizeof(path), "%s/mp3_player/playlist", xdg);
    unlink(path);
    snprintf(path, sizeof(path), "%s/mp3_player", xdg);
    rmdir(path);
    rmdir(xdg);
    unlink(album_flac);
    unlink(other_mp3);
    unlink(bonus);
    unlink(sheet);
    rmdir(dir);
    return test_done("cue");
}
