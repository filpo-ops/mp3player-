/* Fuzz the library's two files, and what is made of them: albums, rows, and the files again */
#include "library.h"
#include "libpanel.h"
#include "state.h"

static void put(const char *path, const uint8_t *data, size_t size, const char *head) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fputs(head, f);
    fwrite(data, 1, size, f);
    fclose(f);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size > 65536) return 0;
    char dir[128], sub[160], tags[200], own[200];
    snprintf(dir, sizeof(dir), "/tmp/mp3_fuzz_lib_%d", (int)getpid());
    snprintf(sub, sizeof(sub), "%s/mp3_player", dir);
    snprintf(tags, sizeof(tags), "%s/tags", sub);
    snprintf(own, sizeof(own), "%s/library", sub);
    mkdir(dir, 0755);
    mkdir(sub, 0755);
    setenv("XDG_CONFIG_HOME", dir, 1);
    setenv("XDG_CACHE_HOME", dir, 1);

    /* the tags up to an empty line, then the folders and plays */
    const uint8_t *cut = size ? memmem(data, size, "\n\n", 2) : NULL;
    size_t mid = cut ? (size_t)(cut - data) + 1 : size;
    put(tags, data, mid, "mp3_player tags 1\n");
    put(own, data + mid, size - mid, "");
    lib_load();
    /* (what is damaged is left out, so there is little to see without a folder around it) */
    for (int i = 0; i < g_lib.n; i++) g_lib.t[i].here = 1;
    lib_index();
    for (int i = 0; i < g_lib.n; i++) {
        const LibTrack *t = &g_lib.t[i];
        if (lib_find(t->path, t->start < 0 ? NULL : &(PlCue){ .start = t->start }) != i) __builtin_trap();
        if (t->known && (t->album_at < 0 || t->album_at >= g_lib.albums_n || !lib_by(t))) __builtin_trap();
    }
    for (int v = 0; v < LIB_VIEWS; v++) {
        libp_set_view(v);
        int tracks = 0;
        for (int i = 0; i < g_libp.n; i++) tracks += g_libp.row[i].n;
        if (tracks != g_libp.tracks) __builtin_trap();
        libp_enter(v == LIB_ARTISTS || v == LIB_ALBUMS || v == LIB_NEW ? 0 : -1);
        gui_library(0);
        libp_back();
    }
    int n = g_lib.n;
    g_lib.tags_unsaved = g_lib.own_unsaved = 1;
    lib_save();
    lib_load();
    if (g_lib.n > n) __builtin_trap();
    lib_clear();

    unlink(tags);
    unlink(own);
    rmdir(sub);
    rmdir(dir);
    return 0;
}
