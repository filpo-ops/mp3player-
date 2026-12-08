/* Fuzz state and saved-playlist persistence loaders */
#include "playlist.h"
#include "state.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size > 65536) return 0;
    char dir[128], sub[160], spath[200], ppath[200];
    snprintf(dir, sizeof(dir), "/tmp/mp3_fuzz_st_%d", (int)getpid());
    snprintf(sub, sizeof(sub), "%s/mp3_player", dir);
    snprintf(spath, sizeof(spath), "%s/state", sub);
    snprintf(ppath, sizeof(ppath), "%s/playlist", sub);
    mkdir(dir, 0755);
    mkdir(sub, 0755);
    setenv("XDG_CONFIG_HOME", dir, 1);

    size_t mid = size / 2;
    FILE *f = fopen(spath, "wb");
    if (f) { fwrite(data, 1, mid, f); fclose(f); }
    f = fopen(ppath, "wb");
    if (f) { fwrite(data + mid, 1, size - mid, f); fclose(f); }

    char file[1024];
    double pos = 0.0;
    int item = -1;
    state_load(file, sizeof(file), &pos, &item);
    pl_load_saved();
    if (!isfinite(pos) || pos < 0.0) __builtin_trap();
    pl_clear();

    unlink(spath);
    unlink(ppath);
    rmdir(sub);
    rmdir(dir);
    return 0;
}
