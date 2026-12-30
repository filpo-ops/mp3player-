/* Files cut short while they are open: every format ends there instead of crashing or
 * playing on, the engine goes on to the next track, and the converter reports it */
#include "test.h"
#include "convert.h"
#include "engine.h"
#include "track.h"

#define RATE 44100

/* secs of a tone, as a WAV; returns its size */
static size_t tone_wav(const char *path, int secs) {
    long n = (long)RATE * secs;
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    uint8_t h[44];
    memcpy(h, "RIFF", 4);
    put_le32(h + 4, (uint32_t)(36 + n * 4));
    memcpy(h + 8, "WAVEfmt ", 8);
    put_le32(h + 16, 16);
    put_le16(h + 20, 1);
    put_le16(h + 22, 2);
    put_le32(h + 24, RATE);
    put_le32(h + 28, RATE * 4);
    put_le16(h + 32, 4);
    put_le16(h + 34, 16);
    memcpy(h + 36, "data", 4);
    put_le32(h + 40, (uint32_t)(n * 4));
    fwrite(h, 1, 44, f);
    for (long i = 0; i < n; i++) {
        int16_t v = (int16_t)(9000 * sin(2 * M_PI * 440 * (double)i / RATE));
        uint8_t s[4];
        put_le16(s, (uint16_t)v);
        put_le16(s + 2, (uint16_t)v);
        fwrite(s, 1, 4, f);
    }
    return fclose(f) == 0 ? (size_t)(44 + n * 4) : 0;
}

static int copy_file(const char *from, const char *to) {
    FILE *a = fopen(from, "rb"), *b = fopen(to, "wb");
    int c, ok = a && b;
    while (ok && (c = fgetc(a)) != EOF) fputc(c, b);
    if (a) fclose(a);
    if (b && fclose(b) != 0) ok = 0;
    return ok;
}

/* Read a copy of the file block by block next to the file itself, and cut the copy in
 * half (at a page, so nothing in between is zeros) after the first block */
static void format_cut(const char *file) {
    static Mp3Decoder da, db;
    static int32_t a[1152 * 2], b[1152 * 2];
    const char *copy = test_tmp("copy.bin");
    Track ta, tb;
    memset(&ta, 0, sizeof(ta));
    memset(&tb, 0, sizeof(tb));
    if (!copy_file(file, copy) || !load_track(file, &ta) || !load_track(copy, &tb)) {
        CHECK(0, "%s does not load", file);
        return;
    }
    size_t page = (size_t)sysconf(_SC_PAGESIZE), left = tb.size / 2 / page * page;
    track_start(&da, &ta);
    track_start(&db, &tb);
    int played = 0, differ = 0, n = 0;
    for (int i = 0; i < tb.total_frames; i++) {
        if (i == 1) CHECK(truncate(copy, (off_t)left) == 0 && !track_cut(&tb), "%s: cut", file);
        int na = track_read_block(&ta, &da, i, a);
        n = track_read_block(&tb, &db, i, b);
        if (n < 0) break;
        if (n != na || memcmp(a, b, sizeof(int32_t) * (size_t)n * (size_t)tb.channels)) differ++;
        played++;
    }
    CHECK(n == -1 && track_cut(&tb), "%s: ends early (%d of %d blocks)", file, played, tb.total_frames);
    CHECK(played >= 1 && played < tb.total_frames && !differ, "%s: %d of the %d blocks before that differ", file, differ, played);
    int from;
    Mp3FrameHeader hdr;
    CHECK(track_play_block(&tb, &db, played, &hdr, &from) == -1, "%s: nor does it play on", file);
    seek_track(&db, &tb, tb.total_frames - 1);
    CHECK(track_read_block(&tb, &db, tb.total_frames - 1, b) == -1, "%s: nor from a later place", file);
    CHECK(!track_cut(&ta), "%s: the file itself is whole", file);
    track_free(&ta);
    track_free(&tb);
}

/* Until the engine is through with trk: on to another, or stopped at its end */
static double wait_over(unsigned swaps) {
    double t0 = now_seconds();
    for (int over = 0; !over && now_seconds() - t0 < 10.0; ) {
        usleep(5000);
        pthread_mutex_lock(&g_lock);
        over = g_eng.ended || g_eng.swaps != swaps;
        pthread_mutex_unlock(&g_lock);
    }
    return now_seconds() - t0;
}

/* Give the engine a track and the one after it (or none), from block at */
static void engine_give(const char *path, const char *next, int at) {
    pthread_mutex_lock(&g_lock);
    CHECK(load_track(path, &g_eng.trk), "%s loads", path);
    if (g_eng.next_ready) track_free(&g_eng.next);
    g_eng.next_ready = next && load_track(next, &g_eng.next);
    g_eng.cur_frame = seek_track(&g_eng.dec, &g_eng.trk, at);
    g_eng.ended = 0;
    g_eng.serial++;
    pthread_cond_signal(&g_cond);
    pthread_mutex_unlock(&g_lock);
}

static void engine_cut(const char *tone) {
    setenv("MP3_PLAYER_AUDIO", "none", 1);
    const char *one = test_tmp("one.wav"), *two = test_tmp("two.wav");
    g_eng.demo_frames = 2000;
    g_eng.ao.oss_fd = g_eng.ao.pipe_fd = -1;
    pthread_t engine;
    copy_file(tone, one);
    engine_give(one, tone, 0);
    if (pthread_create(&engine, NULL, engine_main, NULL) != 0) { CHECK(0, "engine thread"); return; }

    usleep(100000);
    CHECK(truncate(one, 4096) == 0, "truncate");
    double took = wait_over(0);
    pthread_mutex_lock(&g_lock);
    CHECK(g_eng.swaps == 1 && !strcmp(g_eng.trk.path, tone) && !g_eng.ended, "on to the next track");
    CHECK(took < 3.0, "at once (%.1f s)", took);
    pthread_mutex_unlock(&g_lock);

    /* Repeating it would end at the same place over and over */
    g_repeat = REPEAT_ONE;
    copy_file(tone, one);
    engine_give(one, NULL, 0);
    usleep(100000);
    CHECK(truncate(one, 0) == 0, "truncate");
    took = wait_over(1);
    pthread_mutex_lock(&g_lock);
    CHECK(g_eng.ended && g_eng.swaps == 1 && took < 3.0, "repeat one: stops there (%.1f s)", took);
    CHECK(g_eng.trk.total_frames > 0, "the track keeps some length");
    pthread_mutex_unlock(&g_lock);
    g_repeat = REPEAT_OFF;

    /* The track that fades in is the one cut */
    copy_file(tone, two);
    pthread_mutex_lock(&g_lock);
    g_eng.xfade = 1;
    pthread_mutex_unlock(&g_lock);
    engine_give(tone, two, 20 * RATE / 1152 - 60);
    CHECK(truncate(two, 0) == 0, "truncate");
    took = wait_over(1);
    CHECK(took < 5.0, "the fade runs to its end (%.1f s)", took);
    double t0 = now_seconds();
    for (int over = 0; !over && now_seconds() - t0 < 5.0; usleep(5000)) {
        pthread_mutex_lock(&g_lock);
        over = g_eng.ended;
        pthread_mutex_unlock(&g_lock);
    }
    pthread_mutex_lock(&g_lock);
    CHECK(g_eng.ended && g_eng.swaps == 2, "and the track cut short is over at once");
    g_eng.stop = 1;
    pthread_cond_signal(&g_cond);
    pthread_mutex_unlock(&g_lock);
    pthread_join(engine, NULL);
    track_free(&g_eng.trk);
    if (g_eng.next_ready) track_free(&g_eng.next);
}

static void cut_source(void *ctx, int idx, int done, int n, int permille, const ConvertItem *it, int event) {
    (void)idx; (void)done; (void)n; (void)permille;
    if (event == CONV_EV_PROGRESS && truncate(it->in_path, 4096) == 0) ++*(int *)ctx;
}

static void convert_cut(const char *tone) {
    static ConvertItem it;
    const char *in = test_tmp("in.wav"), *out = test_tmp("out.flac");
    copy_file(tone, in);
    snprintf(it.in_path, sizeof(it.in_path), "%s", in);
    snprintf(it.out_path, sizeof(it.out_path), "%s", out);
    int cuts = 0;
    int ok = convert_batch(&it, 1, FMT_FLAC, 0, 1, NULL, cut_source, &cuts);
    CHECK(cuts > 0, "cut while it converts");
    CHECK(ok == 0 && !it.ok, "that is no success");
    CHECK(strstr(it.err, "CUT SHORT") != NULL, "it says why: \"%s\"", it.err);
    CHECK(access(out, F_OK) != 0, "and no half of a file stays behind");
}

int main(void) {
    init_dsp_tables();
    char tone[640], out[640], err[96];
    snprintf(tone, sizeof(tone), "%s", test_tmp("tone.wav"));
    CHECK(tone_wav(tone, 20) > 0, "write the tone");
    format_cut(tone);
    const char *const names[] = { "tone.aiff", "tone.flac", "tone.mp3" };
    for (int i = 0; i < 3; i++) {
        snprintf(out, sizeof(out), "%s", test_tmp(names[i]));
        CHECK(convert_file(tone, out, format_from_path(out), 192, -1, err, sizeof(err)), "%s: %s", names[i], err);
        format_cut(out);
    }
    format_cut("tests/data/tones_22.mp3");
    format_cut("tests/data/tones_vorbis.ogg");
    format_cut("tests/data/tones_opus.opus");
    format_cut("tests/data/alac_24.m4a");
    format_cut("tests/data/aac_stereo.m4a");
    convert_cut(tone);
    engine_cut(tone);
    return test_done("cut");
}
