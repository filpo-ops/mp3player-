/* The tags in WAV and AIFF files: their own fields, and an ID3 tag in a chunk */
#include "test.h"
#include "track.h"

typedef struct { uint8_t b[4096]; size_t n; int be; } Buf;

/* A chunk, padded to an even length; its size in the file's byte order */
static void chunk(Buf *f, const char *id, const void *body, size_t n) {
    memcpy(f->b + f->n, id, 4);
    if (f->be) put_be32(f->b + f->n + 4, (uint32_t)n);
    else       put_le32(f->b + f->n + 4, (uint32_t)n);
    memcpy(f->b + f->n + 8, body, n);
    f->n += 8 + n;
    if (n & 1) f->b[f->n++] = 0;
}

/* The start of a file, and its chunks but for the tags: 16-bit mono with 100 samples */
static void begin(Buf *f, int aiff) {
    static const uint8_t fmt[16] = { 1, 0, 1, 0, 0x44, 0xAC, 0, 0, 0x88, 0x58, 1, 0, 2, 0, 16, 0 };
    static const uint8_t comm[18] = { 0, 1, 0, 0, 0, 100, 0, 16, 0x40, 0x0E, 0xAC, 0x44 };
    memset(f, 0, sizeof(*f));
    f->be = aiff;
    memcpy(f->b, aiff ? "FORM\0\0\0\0AIFF" : "RIFF\0\0\0\0WAVE", 12);
    f->n = 12;
    if (aiff) chunk(f, "COMM", comm, sizeof(comm));
    else      chunk(f, "fmt ", fmt, sizeof(fmt));
}

static void sound(Buf *f) {
    static const uint8_t silence[208];
    chunk(f, f->be ? "SSND" : "data", silence, f->be ? 208 : 200);
}

static int load(const Buf *f, Track *t) {
    uint8_t *buf = (uint8_t *)malloc(f->n + 16);
    memcpy(buf, f->b, f->n);
    track_free(t);
    return track_from_memory("chunks", buf, f->n, t);
}

/* An ID3v2.3 tag of Latin-1 text frames, given as id, text, ... NULL */
static size_t id3(uint8_t *out, const char *const *list) {
    size_t n = 10;
    for (; list[0]; list += 2) {
        size_t len = strlen(list[1]);
        memcpy(out + n, list[0], 4);
        put_be32(out + n + 4, (uint32_t)len + 1);
        memset(out + n + 8, 0, 3);
        memcpy(out + n + 11, list[1], len);
        n += 11 + len;
    }
    memcpy(out, "ID3\3\0\0\0\0", 8);
    out[8] = (uint8_t)((n - 10) >> 7);
    out[9] = (uint8_t)((n - 10) & 0x7F);
    return n;
}

int main(void) {
    static Track t;
    Buf f;

    /* INFO alone, as ffmpeg writes it: the track in IPRT */
    static const char info[] = "INFO" "INAM\5\0\0\0Song\0\0" "IGNR\4\0\0\0Dub\0" "ICRD\5\0\0\0" "1998\0\0" "IPRT\4\0\0\0" "5/9";
    begin(&f, 0);
    chunk(&f, "LIST", info, sizeof(info));
    sound(&f);
    CHECK(load(&f, &t) && !strcmp(t.tags.title, "Song") && !strcmp(t.tags.genre, "Dub") && !strcmp(t.tags.year, "1998") &&
          t.tags.track_no == 5 && t.tags.track_total == 9,
          "INFO: '%s', '%s', %s, %d of %d", t.tags.title, t.tags.genre, t.tags.year, t.tags.track_no, t.tags.track_total);

    static const char *const FRAMES[] = {
        "TIT2", "Fuller Song", "TPE2", "Band", "TYER", "2001", "TCON", "(17)", "TPOS", "1/2", NULL
    };
    uint8_t tag[512];
    size_t tn = id3(tag, FRAMES);
    /* Before or after the sound and the INFO list, and under either name, the ID3 tag wins;
     * what it leaves out stays */
    for (int k = 0; k < 4; k++) {
        begin(&f, 0);
        if (k & 1) chunk(&f, k & 2 ? "id3 " : "ID3 ", tag, tn);
        chunk(&f, "LIST", info, sizeof(info));
        sound(&f);
        if (!(k & 1)) chunk(&f, k & 2 ? "id3 " : "ID3 ", tag, tn);
        CHECK(load(&f, &t) && t.total_samples == 100 && !strcmp(t.tags.title, "Fuller Song") && !strcmp(t.song, "Fuller Song") &&
              !strcmp(t.tags.album_artist, "Band") && !strcmp(t.tags.year, "2001") && !strcmp(t.tags.genre, "Rock") &&
              t.tags.disc_no == 1 && t.tags.disc_total == 2 && t.tags.track_no == 5,
              "WAV with ID3, case %d: '%s', '%s', %s, '%s', disc %d, track %d", k, t.tags.title, t.tags.album_artist, t.tags.year,
              t.tags.genre, t.tags.disc_no, t.tags.track_no);
    }
    for (int k = 0; k < 2; k++) {
        begin(&f, 1);
        if (k) chunk(&f, "ID3 ", tag, tn);
        chunk(&f, "NAME", "Song", 4);
        chunk(&f, "AUTH", "Someone", 7);
        sound(&f);
        if (!k) chunk(&f, "ID3 ", tag, tn);
        CHECK(load(&f, &t) && t.total_samples == 100 && !strcmp(t.tags.title, "Fuller Song") && !strcmp(t.tags.artist, "Someone") &&
              !strcmp(t.tags.album_artist, "Band") && !strcmp(t.tags.year, "2001") && !strcmp(t.tags.genre, "Rock"),
              "AIFF with ID3, case %d: '%s', '%s', '%s', %s, '%s'", k, t.tags.title, t.tags.artist, t.tags.album_artist,
              t.tags.year, t.tags.genre);
    }

    /* A chunk that is no tag, and one the file ends in the middle of, do no harm */
    begin(&f, 0);
    chunk(&f, "LIST", info, sizeof(info));
    sound(&f);
    chunk(&f, "id3 ", "nothing", 7);
    CHECK(load(&f, &t) && !strcmp(t.tags.title, "Song") && !strcmp(t.tags.year, "1998"), "no tag in the chunk: '%s'", t.tags.title);
    begin(&f, 0);
    chunk(&f, "LIST", info, sizeof(info));
    sound(&f);
    chunk(&f, "id3 ", tag, tn);
    f.n -= tn - 30;
    CHECK(load(&f, &t) && !strcmp(t.tags.title, "Song") && !strcmp(t.tags.year, "1998"), "a cut tag: '%s'", t.tags.title);

    track_free(&t);
    return test_done("chunks");
}
