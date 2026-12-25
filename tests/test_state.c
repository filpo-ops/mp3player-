/* State persistence and cover art unit tests */
#include "test.h"
#include "controls.h"
#include "cover.h"
#include "engine.h"
#include "gui.h"
#include "playlist.h"
#include "sound.h"
#include "state.h"

int main(void) {
    char xdg[256];
    snprintf(xdg, sizeof(xdg), "%s", test_tmp("xdg_state"));
    mkdir(xdg, 0755);
    setenv("XDG_CONFIG_HOME", xdg, 1);

    /* Round-trip state and playlist */
    pl_clear();
    pl_append("/music/a.mp3");
    pl_append("/music/b.flac");
    pl_folder("/music", 1);
    pl_folder("/more", 0);
    pl_leave_out("/music/sub/gone.mp3");
    pl_leave_out("/elsewhere/x.mp3");
    g_pl.cur = 1;
    g_volume = 73;
    g_muted = 1;
    g_repeat = REPEAT_ALL;
    g_shuffle = 1;
    g_eng.xfade = 6;
    g_eq.enabled = 0;
    g_eq.gain_db[0] = 5;
    g_eq.gain_db[2] = -4;
    g_eq.gain_db[9] = 9;
    eq_user_save(1);
    g_replay_gain = RG_ALBUM;
    g_eng.speed_step = 2;
    g_bar_mode = 1;
    g_albumart.show_big = 1;
    gui_set_theme(THEME_SYNTHWAVE);
    g_viz_mode = VIZ_WATERFALL;
    g_win_pos_valid = 1; g_win_x = 340; g_win_y = 180;

    Track trk;
    memset(&trk, 0, sizeof(trk));
    snprintf(trk.path, sizeof(trk.path), "/music/b.flac");
    state_save(&trk, 42.75);

    /* Reset everything, then reload */
    pl_clear();
    g_volume = 0; g_muted = 0; g_repeat = REPEAT_OFF; g_shuffle = 0;
    g_eng.xfade = 0; g_eng.speed_step = 0; g_eq.enabled = 1; g_replay_gain = RG_OFF;
    g_bar_mode = 0; g_saved_bar_mode = 0; g_albumart.show_big = 0;
    gui_set_theme(THEME_SPACE);
    g_viz_mode = VIZ_SPECTRUM;
    g_win_pos_valid = 0; g_win_x = 0; g_win_y = 0;
    memset(g_eq.gain_db, 0, sizeof(g_eq.gain_db));
    memset(g_eq_user, 0, sizeof(g_eq_user));

    char file[1024];
    double pos = -1.0;
    int item = -99;
    state_load(file, sizeof(file), &pos, &item);
    pl_load_saved();
    CHECK(!strcmp(file, "/music/b.flac"), "state_load file: '%s'", file);
    CHECK(fabs(pos - 42.75) < 0.02 && item == 1, "state_load pos=%.2f item=%d", pos, item);
    CHECK(g_volume == 73 && g_muted == 1 && g_repeat == REPEAT_ALL && g_shuffle == 1,
          "state_load modes: vol=%d muted=%d rep=%d shuf=%d", g_volume, g_muted, g_repeat, g_shuffle);
    CHECK(g_eng.xfade == 6 && g_eng.speed_step == 2 && g_eq.enabled == 0 && g_replay_gain == RG_ALBUM,
          "state_load xfade=%d speed=%d eq=%d rg=%d", g_eng.xfade, g_eng.speed_step, g_eq.enabled, g_replay_gain);
    CHECK(g_saved_bar_mode == 1 && g_albumart.show_big == 1 && g_theme_idx == THEME_SYNTHWAVE && g_viz_mode == VIZ_WATERFALL,
          "state_load UI: bar=%d big=%d theme=%d viz=%d", g_saved_bar_mode, g_albumart.show_big, g_theme_idx, g_viz_mode);
    CHECK(g_win_pos_valid && g_win_x == 340 && g_win_y == 180,
          "state_load win_pos: valid=%d (%d,%d)", g_win_pos_valid, g_win_x, g_win_y);

    /* Per-file resume map: saves long tracks (>=10m), skips short tracks, clears near end */
    state_resume_put("/music/short.mp3", 90.0, 240.0);
    CHECK(state_resume_get("/music/short.mp3") == 0.0, "short track not stored in resume map");
    state_resume_put("/music/mix_a.mp3", 1234.5, 3600.0);
    state_resume_put("/music/podcast_b.flac", 450.25, 1800.0);
    CHECK(fabs(state_resume_get("/music/mix_a.mp3") - 1234.5) < 0.02, "resume map hit mix_a");
    CHECK(fabs(state_resume_get("/music/podcast_b.flac") - 450.25) < 0.02, "resume map hit podcast_b");
    state_resume_put("/music/mix_a.mp3", 3592.0, 3600.0); /* within 15s of end -> cleared */
    CHECK(state_resume_get("/music/mix_a.mp3") == 0.0, "resume map clears finished track");
    CHECK(fabs(state_resume_get("/music/podcast_b.flac") - 450.25) < 0.02, "other resume entry preserved");

    gui_set_theme(THEME_SPACE);
    g_viz_mode = VIZ_SPECTRUM;
    CHECK(g_eq.gain_db[0] == 5 && g_eq.gain_db[2] == -4 && g_eq.gain_db[9] == 9,
          "state_load eq_bands: %d %d %d", g_eq.gain_db[0], g_eq.gain_db[2], g_eq.gain_db[9]);
    CHECK(g_eq_user[1].set && eq_is_set_to(g_eq_user[1].gain_db) && !g_eq_user[0].set && !g_eq_user[2].set,
          "the user's preset came back, in its slot only");
    eq_set_all(NULL);
    CHECK(!eq_user_load(0) && eq_is_set_to((int[EQ_BANDS]){ 0 }), "an empty slot changes nothing");
    CHECK(eq_user_load(1) && g_eq.gain_db[9] == 9, "and the saved one sets the bands");
    CHECK(g_pl.n == 2 && !strcmp(g_pl.it[0].path, "/music/a.mp3") && !strcmp(g_pl.it[1].path, "/music/b.flac"),
          "pl_load_saved restored %d items", g_pl.n);

    CHECK(g_pl_folders.n == 2 && !strcmp(g_pl_folders.dir[0].path, "/music") && g_pl_folders.dir[0].deep &&
          !strcmp(g_pl_folders.dir[1].path, "/more") && !g_pl_folders.dir[1].deep && g_pl_folders.unseen,
          "the list's folders came back: %d", g_pl_folders.n);
    CHECK(g_pl_folders.out_n == 1 && pl_left_out("/music/sub/gone.mp3"), "and what was taken out of them, but nothing from elsewhere");

    /* Malformed state file: NaN position and bad CUE range must be rejected */
    char spath[320], ppath[320];
    snprintf(spath, sizeof(spath), "%s/mp3_player/state", xdg);
    snprintf(ppath, sizeof(ppath), "%s/mp3_player/playlist", xdg);
    FILE *f = fopen(spath, "w");
    if (f) { fprintf(f, "file=/music/x.mp3\nposition=nan\nvolume=999\neq_bands=6,6,6,6,6,6,6,6,6,99\n"); fclose(f); }
    f = fopen(ppath, "w");
    if (f) { fprintf(f, "#cue\t100\t50\t1\t/a.cue\tAlb\tArt\tBadRange\n#folder\t7\t/x\n#folder\t1\nx\n#out\t\n/music/x.mp3\n"); fclose(f); }
    state_load(file, sizeof(file), &pos, &item);
    pl_load_saved();
    CHECK(isfinite(pos) && pos == 0.0 && g_volume == 100, "malformed NaN pos rejected (pos=%f vol=%d)", pos, g_volume);
    CHECK(g_pl_folders.n == 0 && g_pl_folders.out_n == 0 && !g_pl_folders.unseen, "folder lines that make no sense are passed over");
    CHECK(g_eq.gain_db[0] == 5 && g_eq.gain_db[9] == 9, "eq_bands out of range are not taken");
    f = fopen(spath, "w");
    if (f) { fprintf(f, "eq_bands=6,2,0,-4,8\n"); fclose(f); }
    state_load(file, sizeof(file), &pos, &item);
    CHECK(g_eq.gain_db[0] == 6 && g_eq.gain_db[3] == 2 && g_eq.gain_db[7] == -4 && g_eq.gain_db[9] == 8,
          "a state file with five bands is read as the same curve");
    CHECK(g_pl.n == 1 && g_pl.it[0].cue == NULL, "invalid CUE range (end <= start) ignored");

    /* Cover art decoding & folder lookup */
    FILE *pf = fopen("tests/data/grad.png", "rb");
    CHECK(pf != NULL, "open tests/data/grad.png");
    if (pf) {
        uint8_t img[65536];
        size_t len = fread(img, 1, sizeof(img), pf);
        fclose(pf);
        CHECK(art_set_image(img, len), "art_set_image decodes grad.png");
        CHECK((g_albumart.thumb[0] & 0xFF000000u) == 0xFF000000u && (g_albumart.big[0] & 0xFF000000u) == 0xFF000000u,
              "art_set_image populated opaque thumb and big bitmaps");

        char covdir[256], covfile[320], trkpath[320], found[1024];
        snprintf(covdir, sizeof(covdir), "%s", test_tmp("covdir"));
        mkdir(covdir, 0755);
        snprintf(covfile, sizeof(covfile), "%s/cover.png", covdir);
        snprintf(trkpath, sizeof(trkpath), "%s/track.mp3", covdir);
        FILE *cf = fopen(covfile, "wb");
        if (cf) { fwrite(img, 1, len, cf); fclose(cf); }
        size_t flen = 0;
        uint8_t *got = art_folder_image(trkpath, &flen, found, sizeof(found));
        CHECK(got != NULL && flen == len && !strcmp(found, covfile), "art_folder_image finds cover.png (%zu bytes)", flen);
        free(got);
        unlink(covfile);
        rmdir(covdir);
    }

    char rpath[320];
    snprintf(rpath, sizeof(rpath), "%s/mp3_player/resume", xdg);
    unlink(rpath);
    unlink(spath);
    unlink(ppath);
    char sub[300];
    snprintf(sub, sizeof(sub), "%s/mp3_player", xdg);
    rmdir(sub);
    rmdir(xdg);
    pl_clear();
    return test_done("state");
}
