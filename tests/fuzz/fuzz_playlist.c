/* Fuzz playlist URL / M3U / PLS / CUE parsing */
#include "playlist.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    char out[256];
    url_to_path((const char *)data, size, out, sizeof(out));

    if (size == 0 || size > 65536) return 0;
    static const char *const EXTS[3] = { ".m3u8", ".pls", ".cue" };
    const char *ext = EXTS[data[0] % 3];
    char path[128];
    snprintf(path, sizeof(path), "/tmp/mp3_fuzz_pl_%d%s", (int)getpid(), ext);
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    fwrite(data + 1, 1, size - 1, f);
    fclose(f);
    pl_clear();
    pl_add_path(path, 0, 1, 0); /* count_only avoids mutating global state unnecessarily */
    unlink(path);
    return 0;
}
