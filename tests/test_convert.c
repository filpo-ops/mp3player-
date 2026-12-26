/* Parallel batch converter tests: thread pool dispatch, collision-free output paths,
 * monotonic atomic progress, GUI Converter pipe lifecycle, and cancellation. */
#include "test.h"
#include "convert.h"
#include "mp3dec.h"
#include "playlist.h"
#include "track.h"
#include "writer.h"

#define RATE 44100

static void make_tone_file(const char *path, int format, double hz, long samples,
                           const char *artist, const char *title) {
    Writer w;
    if (!writer_open(&w, path, format, 2, RATE, 16, 0, artist, title)) {
        CHECK(0, "cannot create test file %s", path);
        return;
    }
    int32_t blk[1152 * 2];
    int32_t amp = (1 << 22);
    for (long i = 0; i < samples; i += 1152) {
        int n = (int)(samples - i < 1152 ? samples - i : 1152);
        for (int k = 0; k < n; k++) {
            double t = (double)(i + k) / RATE;
            int32_t v = (int32_t)(amp * sin(2.0 * M_PI * hz * t));
            blk[k * 2] = v;
            blk[k * 2 + 1] = v;
        }
        writer_push(&w, blk, n);
    }
    CHECK(writer_close(&w), "close %s", path);
}

typedef struct {
    int starts, dones, ticks;
    int last_pm, monotonic;
} ProgSpy;

static void spy_cb(void *ctx, int idx, int done_files, int n_files,
                   int overall_permille, const ConvertItem *it, int event) {
    ProgSpy *s = (ProgSpy *)ctx;
    (void)idx; (void)done_files; (void)n_files; (void)it;
    if (overall_permille < s->last_pm) s->monotonic = 0;
    s->last_pm = overall_permille;
    if (event == CONV_EV_START) s->starts++;
    else if (event == CONV_EV_DONE) s->dones++;
    else s->ticks++;
}

static void test_parallel_batch(void) {
    char dir[640];
    snprintf(dir, sizeof(dir), "%s", test_tmp("par_batch"));
    mkdir(dir, 0700);

    const int N = 6;
    ConvertItem items[6];
    memset(items, 0, sizeof(items));
    for (int i = 0; i < N; i++) {
        /* Give items 0 and 1 the same stem ("dup") in different formats to test collision handling */
        if (i == 0) snprintf(items[i].in_path, sizeof(items[i].in_path), "%s/dup.wav", dir);
        else if (i == 1) snprintf(items[i].in_path, sizeof(items[i].in_path), "%s/dup.flac", dir);
        else snprintf(items[i].in_path, sizeof(items[i].in_path), "%s/trk_%02d.wav", dir, i);

        char title[64];
        snprintf(title, sizeof(title), "Track %d", i + 1);
        make_tone_file(items[i].in_path, i == 1 ? FMT_FLAC : FMT_WAV, 220.0 + 110.0 * i,
                       RATE / 2, "Batch Artist", title);

        const char *slash = strrchr(items[i].in_path, '/');
        char stem[256];
        snprintf(stem, sizeof(stem), "%s", slash ? slash + 1 : items[i].in_path);
        char *dot = strrchr(stem, '.');
        if (dot) *dot = '\0';
        convert_unique_out_path(dir, stem, FMT_MP3, items, i, items[i].out_path, sizeof(items[i].out_path));
    }

    CHECK(strcmp(items[0].out_path, items[1].out_path) != 0,
          "duplicate stems get distinct output paths: '%s' vs '%s'", items[0].out_path, items[1].out_path);

    ProgSpy spy = { 0, 0, 0, 0, 1 };
    int ok = convert_batch(items, N, FMT_MP3, 128, 4, NULL, spy_cb, &spy);
    CHECK(ok == N, "parallel batch converted %d/%d files", ok, N);
    CHECK(spy.starts == N && spy.dones == N, "progress callbacks: starts=%d dones=%d", spy.starts, spy.dones);
    CHECK(spy.monotonic && spy.last_pm == 1000, "monotonic=%d final_pm=%d", spy.monotonic, spy.last_pm);

    for (int i = 0; i < N; i++) {
        CHECK(items[i].ok && items[i].out_bytes > 0, "item %d ok=%d bytes=%ld", i, items[i].ok, items[i].out_bytes);
        Track t;
        memset(&t, 0, sizeof(t));
        CHECK(load_track(items[i].out_path, &t), "load parallel output %s", items[i].out_path);
        CHECK(t.total_samples == RATE / 2, "item %d sample count %ld", i, t.total_samples);
        char expect[64];
        snprintf(expect, sizeof(expect), "Track %d", i + 1);
        CHECK(!strcmp(t.song, expect), "item %d title '%s' != '%s'", i, t.song, expect);
        track_free(&t);
    }
}

static void test_gui_converter_parallel(void) {
    char dir[640];
    snprintf(dir, sizeof(dir), "%s", test_tmp("gui_par"));
    mkdir(dir, 0700);

    char list[4096] = "";
    size_t off = 0;
    for (int i = 0; i < 4; i++) {
        char p[1024];
        snprintf(p, sizeof(p), "%s/g_%d.wav", dir, i);
        make_tone_file(p, FMT_WAV, 440.0 + i * 50.0, RATE / 4, "GUI", "Song");
        off += (size_t)snprintf(list + off, sizeof(list) - off, "%s\n", p);
    }

    Converter cv;
    memset(&cv, 0, sizeof(cv));
    cv.format = FMT_FLAC;
    cv.kbps_i = 2;
    cv.fd = -1;
    conv_choose(&cv, list);
    CHECK(cv.n_chosen == 4 && cv.use_files == 1, "conv_choose picked %d files", cv.n_chosen);

    pl_clear();
    pl_folder(dir, 0);
    Track dummy;
    memset(&dummy, 0, sizeof(dummy));
    conv_start(&cv, &dummy);
    CHECK(cv.running && cv.state == CONV_RUNNING, "conv_start launched worker");

    double deadline = now_seconds() + 15.0;
    while (cv.running && now_seconds() < deadline) {
        struct pollfd pfd = { cv.fd, POLLIN, 0 };
        poll(&pfd, 1, 20);
        conv_poll(&cv);
    }
    CHECK(!cv.running && cv.state == CONV_DONE, "GUI batch finished: state=%d msg='%s'", cv.state, cv.msg);
    CHECK(cv.n_ok == 4 && cv.n_failed == 0 && cv.cur == 4, "n_ok=%d n_failed=%d cur=%d", cv.n_ok, cv.n_failed, cv.cur);
    CHECK(conv_overall(&cv) == 1000, "final overall=%d", conv_overall(&cv));
    CHECK(cv.first_out[0] != '\0' && access(cv.first_out, F_OK) == 0, "first_out exists: %s", cv.first_out);
    CHECK(g_pl_folders.out_n == 4 && pl_add_new(dir, 0) == 4 && pl_find(cv.first_out) < 0,
          "of the folder's 8 files, the 4 converted ones are not new: %d left out, %d listed", g_pl_folders.out_n, g_pl.n);
    pl_clear();
    free(cv.chosen);
}

static void test_batch_cancel(void) {
    char dir[640];
    snprintf(dir, sizeof(dir), "%s", test_tmp("par_cancel"));
    mkdir(dir, 0700);

    ConvertItem items[4];
    memset(items, 0, sizeof(items));
    for (int i = 0; i < 4; i++) {
        snprintf(items[i].in_path, sizeof(items[i].in_path), "%s/c_%d.wav", dir, i);
        snprintf(items[i].out_path, sizeof(items[i].out_path), "%s/c_%d.mp3", dir, i);
        make_tone_file(items[i].in_path, FMT_WAV, 330.0, RATE / 2, "Cancel", "Test");
    }

    volatile sig_atomic_t cancel = 1;
    int ok = convert_batch(items, 4, FMT_MP3, 192, 4, &cancel, NULL, NULL);
    CHECK(ok == 0, "pre-cancelled batch converted %d files", ok);
    for (int i = 0; i < 4; i++)
        CHECK(access(items[i].out_path, F_OK) != 0, "cancelled output %d not left on disk", i);
}

static void test_cue_split_batch(void) {
    char dir[640], out_dir[640];
    snprintf(dir, sizeof(dir), "%s", test_tmp("cue_src"));
    snprintf(out_dir, sizeof(out_dir), "%s", test_tmp("cue_out"));
    mkdir(dir, 0700);
    mkdir(out_dir, 0700);

    /* Create a 1.5-second (44100 * 3 / 2 = 66150 samples = 112.5 CD frames) FLAC album image */
    char album_flac[1024], cue_path[1024];
    snprintf(album_flac, sizeof(album_flac), "%s/Album.flac", dir);
    snprintf(cue_path, sizeof(cue_path), "%s/Album.cue", dir);
    long total = RATE + RATE / 2;
    make_tone_file(album_flac, FMT_FLAC, 440.0, total, "Image Artist", "Image Title");

    FILE *f = fopen(cue_path, "wb");
    CHECK(f != NULL, "write Album.cue");
    if (f) {
        fputs("PERFORMER \"Album Band\"\r\n"
              "TITLE \"Greatest Hits\"\r\n"
              "FILE \"Album.wav\" WAVE\r\n"
              "  TRACK 01 AUDIO\r\n"
              "    TITLE \"Intro / Prelude\"\r\n"
              "    INDEX 01 00:00:00\r\n"
              "  TRACK 02 AUDIO\r\n"
              "    TITLE \"Caf\xC3\xA9: Live?\"\r\n"
              "    PERFORMER \"Guest Star\"\r\n"
              "    INDEX 01 00:00:35\r\n"
              "  TRACK 03 AUDIO\r\n"
              "    TITLE \"Finale\"\r\n"
              "    INDEX 01 00:01:00\r\n", f);
        fclose(f);
    }

    CueEntry *entries = NULL;
    int n_ent = 0;
    CHECK(cue_parse(cue_path, &entries, &n_ent) && n_ent == 3, "cue_parse found %d entries", n_ent);
    if (entries && n_ent == 3) {
        CHECK(!strcmp(entries[0].title, "Intro / Prelude") && !strcmp(entries[0].performer, "Album Band") &&
              entries[0].start == 0 && entries[0].end == 35 && entries[0].number == 1, "entry 0 metadata/range");
        CHECK(!strcmp(entries[1].title, "Caf\xC3\xA9: Live?") && !strcmp(entries[1].performer, "Guest Star") &&
              entries[1].start == 35 && entries[1].end == 75 && entries[1].number == 2, "entry 1 metadata/range");
        CHECK(!strcmp(entries[2].title, "Finale") && !strcmp(entries[2].performer, "Album Band") &&
              entries[2].start == 75 && entries[2].end == -1 && entries[2].number == 3, "entry 2 metadata/range");
    }
    free(entries);

    char safe[64];
    convert_sanitize_filename("  Intro / Prelude: *?\"<>|  .", safe, sizeof(safe));
    CHECK(!strcmp(safe, "Intro _ Prelude_ ______"), "sanitized filename '%s'", safe);

    ConvertItem *items = NULL;
    int n_items = 0;
    CHECK(convert_prepare_cue(cue_path, out_dir, FMT_FLAC, &items, &n_items) && n_items == 3,
          "convert_prepare_cue prepared %d items", n_items);
    if (items && n_items == 3) {
        int ok = convert_batch(items, n_items, FMT_FLAC, 0, 3, NULL, NULL, NULL);
        CHECK(ok == 3, "parallel CUE split converted %d/3 tracks", ok);
        long sum_samples = 0;
        const long want_samples[3] = { 35 * 588, 40 * 588, total - 75 * 588 };
        const char *want_artist[3] = { "Album Band", "Guest Star", "Album Band" };
        const char *want_title[3] = { "Intro / Prelude", "Caf\xC3\xA9: Live?", "Finale" };
        for (int i = 0; i < 3; i++) {
            Track t;
            memset(&t, 0, sizeof(t));
            CHECK(load_track(items[i].out_path, &t), "load split track %d: %s", i + 1, items[i].out_path);
            CHECK(t.total_samples == want_samples[i], "split track %d samples %ld != %ld", i + 1, t.total_samples, want_samples[i]);
            CHECK(!strcmp(t.tags.title, want_title[i]) && !strcmp(t.tags.artist, want_artist[i]) &&
                  !strcmp(t.tags.album, "Greatest Hits") && t.tags.track_no == i + 1 && t.tags.track_total == 3,
                  "split track %d tags: '%s' / '%s' / '%s' #%d of %d", i + 1, t.tags.title, t.tags.artist, t.tags.album,
                  t.tags.track_no, t.tags.track_total);
            sum_samples += t.total_samples;
            track_free(&t);
        }
        CHECK(sum_samples == total, "split tracks partition album losslessly: %ld == %ld", sum_samples, total);
    }
    free(items);
}

static void test_mixed_batch_prepare(void) {
    char dir[640], nested_out[640];
    snprintf(dir, sizeof(dir), "%s", test_tmp("mix_src"));
    snprintf(nested_out, sizeof(nested_out), "%s/sub/out", test_tmp("mix_out"));
    mkdir(dir, 0700);
    CHECK(convert_mkdir_p(nested_out), "convert_mkdir_p creates nested dir");

    char album_wav[1024], extra_wav[1024], cue_path[1024];
    snprintf(album_wav, sizeof(album_wav), "%s/album.wav", dir);
    snprintf(extra_wav, sizeof(extra_wav), "%s/bonus.wav", dir);
    snprintf(cue_path, sizeof(cue_path), "%s/album.cue", dir);
    make_tone_file(album_wav, FMT_WAV, 330.0, RATE, "Mix Band", "Album");
    make_tone_file(extra_wav, FMT_WAV, 660.0, RATE / 2, "Bonus Artist", "Bonus Song");

    FILE *f = fopen(cue_path, "wb");
    if (f) {
        fputs("PERFORMER \"Mix Band\"\nTITLE \"EP\"\nFILE \"album.wav\" WAVE\n"
              "  TRACK 01 AUDIO\n    TITLE \"Part A\"\n    INDEX 01 00:00:00\n"
              "  TRACK 02 AUDIO\n    TITLE \"Part B\"\n    INDEX 01 00:00:35\n", f);
        fclose(f);
    }

    const char *inputs[2] = { cue_path, extra_wav };
    ConvertItem *items = NULL;
    int n_items = 0;
    CHECK(convert_prepare_batch(inputs, 2, nested_out, FMT_MP3, &items, &n_items) && n_items == 3,
          "mixed batch expanded CUE + file into %d items", n_items);
    if (items && n_items == 3) {
        int ok = convert_batch(items, n_items, FMT_MP3, MP3_VBR(4), 3, NULL, NULL, NULL);
        CHECK(ok == 3, "mixed batch converted %d/3 items", ok);
        for (int i = 0; i < 3; i++) {
            Track t;
            memset(&t, 0, sizeof(t));
            CHECK(load_track(items[i].out_path, &t), "load mixed output %d: %s", i, items[i].out_path);
            track_free(&t);
        }
    }
    free(items);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    init_dsp_tables();
    test_parallel_batch();
    test_gui_converter_parallel();
    test_batch_cancel();
    test_cue_split_batch();
    test_mixed_batch_prepare();
    return test_done("convert");
}
