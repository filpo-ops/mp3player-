/* State persistence and cover art unit tests */
#include "test.h"
#include "cover.h"
#include "engine.h"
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
    g_pl.cur = 1;
    g_volume = 73;
    g_muted = 1;
    g_repeat = REPEAT_ALL;
    g_shuffle = 1;
    g_eng.xfade = 6;
    g_eq.enabled = 0;
    g_eq.gain_db[0] = 5;
    g_eq.gain_db[2] = -4;
    g_eq.gain_db[4] = 9;
    g_replay_gain = RG_ALBUM;

    Track trk;
    memset(&trk, 0, sizeof(trk));
    snprintf(trk.path, sizeof(trk.path), "/music/b.flac");
    state_save(&trk, 42.75);

    /* Reset everything, then reload */
    pl_clear();
    g_volume = 0; g_muted = 0; g_repeat = REPEAT_OFF; g_shuffle = 0;
    g_eng.xfade = 0; g_eq.enabled = 1; g_replay_gain = RG_OFF;
    memset(g_eq.gain_db, 0, sizeof(g_eq.gain_db));

    char file[1024];
    double pos = -1.0;
    int item = -99;
    state_load(file, sizeof(file), &pos, &item);
    pl_load_saved();
    CHECK(!strcmp(file, "/music/b.flac"), "state_load file: '%s'", file);
    CHECK(fabs(pos - 42.75) < 0.02 && item == 1, "state_load pos=%.2f item=%d", pos, item);
    CHECK(g_volume == 73 && g_muted == 1 && g_repeat == REPEAT_ALL && g_shuffle == 1,
          "state_load modes: vol=%d muted=%d rep=%d shuf=%d", g_volume, g_muted, g_repeat, g_shuffle);
    CHECK(g_eng.xfade == 6 && g_eq.enabled == 0 && g_replay_gain == RG_ALBUM,
          "state_load xfade=%d eq=%d rg=%d", g_eng.xfade, g_eq.enabled, g_replay_gain);
    CHECK(g_eq.gain_db[0] == 5 && g_eq.gain_db[2] == -4 && g_eq.gain_db[4] == 9,
          "state_load eq_bands: %d %d %d", g_eq.gain_db[0], g_eq.gain_db[2], g_eq.gain_db[4]);
    CHECK(g_pl.n == 2 && !strcmp(g_pl.it[0].path, "/music/a.mp3") && !strcmp(g_pl.it[1].path, "/music/b.flac"),
          "pl_load_saved restored %d items", g_pl.n);

    /* Malformed state file: NaN position and bad CUE range must be rejected */
    char spath[320], ppath[320];
    snprintf(spath, sizeof(spath), "%s/mp3_player/state", xdg);
    snprintf(ppath, sizeof(ppath), "%s/mp3_player/playlist", xdg);
    FILE *f = fopen(spath, "w");
    if (f) { fprintf(f, "file=/music/x.mp3\nposition=nan\nvolume=999\n"); fclose(f); }
    f = fopen(ppath, "w");
    if (f) { fprintf(f, "#cue\t100\t50\t1\t/a.cue\tAlb\tArt\tBadRange\n/music/x.mp3\n"); fclose(f); }
    state_load(file, sizeof(file), &pos, &item);
    pl_load_saved();
    CHECK(isfinite(pos) && pos == 0.0 && g_volume == 100, "malformed NaN pos rejected (pos=%f vol=%d)", pos, g_volume);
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

    unlink(spath);
    unlink(ppath);
    char sub[300];
    snprintf(sub, sizeof(sub), "%s/mp3_player", xdg);
    rmdir(sub);
    rmdir(xdg);
    pl_clear();
    return test_done("state");
}
