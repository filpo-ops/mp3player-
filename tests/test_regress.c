/* Files that once crashed a parser or hit undefined behaviour, found by the
 * fuzzers: each goes through every reader again. A plain build only notices a
 * crash; build/fuzz/fuzz_* tests/fuzz/regress/<file> replays one under the
 * sanitizers. */
#include "test.h"
#include "cover.h"
#include "image.h"
#include "mp3dec.h"
#include "tags.h"
#include "track.h"

int main(void) {
    init_dsp_tables();
    DIR *d = opendir("tests/fuzz/regress");
    CHECK(d != NULL, "cannot open tests/fuzz/regress");
    if (!d) return test_done("regress");
    struct dirent *e;
    int files = 0;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char path[512];
        snprintf(path, sizeof(path), "tests/fuzz/regress/%s", e->d_name);
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        uint8_t *buf = (uint8_t *)malloc((1 << 20) + 16);
        size_t n = fread(buf, 1, 1 << 20, f);
        fclose(f);
        files++;

        int w, h;
        free(png_decode(buf, n, &w, &h));
        free(jpeg_decode(buf, n, &w, &h));
        art_set_image(buf, n);
        char artist[64], title[64];
        ExtraTags x;
        memset(&x, 0, sizeof(x));
        memset(buf + n, 0, 16);
        parse_id3v2(buf, n, artist, sizeof(artist), title, sizeof(title), &x);
        tags_free(&x);

        Track t;
        memset(&t, 0, sizeof(t));
        if (track_from_memory(e->d_name, buf, n, &t)) {   /* takes buf over */
            static Mp3Decoder dec;
            static int32_t blk[1152 * 2];
            memset(&dec, 0, sizeof(dec));
            for (int b = 0; b < t.total_frames && b < 4000; b++) track_read_block(&t, &dec, b, blk);
            track_free(&t);
        }
        CHECK(1, "%s", path);
    }
    closedir(d);
    CHECK(files > 0, "no files in tests/fuzz/regress");
    return test_done("regress");
}
