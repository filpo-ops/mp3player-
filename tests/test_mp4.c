/* MP4 files: the packets are found, in order and with their times, however the file
 * is laid out; edit lists; tags; files cut short, and ones that make no sense */
#include "test.h"
#include "m4a.h"
#include "mp4.h"

#define PACKETS 11
#define FRAME 4096

static uint8_t g_data[4096];
static uint32_t g_sizes[PACKETS];

static M4aSpec base_spec(void) {
    M4aSpec s;
    memset(&s, 0, sizeof(s));
    s.rate = 44100;
    s.channels = 2;
    s.bits = 16;
    s.frame = FRAME;
    s.data = g_data;
    s.sizes = g_sizes;
    s.n = PACKETS;
    s.last = 1000;
    return s;
}

/* Every packet is where it should be */
static void check_layout(const char *name, const M4aSpec *s) {
    Buf b = m4a_build(s);
    Mp4 *m = mp4_open(b.p, b.len);
    CHECK(m != NULL, "%s: opens", name);
    if (m) {
        CHECK(m->n == s->n, "%s: %d packets, not %d", name, m->n, s->n);
        size_t at = 0;
        int same = 1, times = 1;
        for (int i = 0; i < m->n && i < s->n; i++) {
            const Mp4Packet *k = &m->packets[i];
            same &= k->len == s->sizes[i] && !memcmp(b.p + k->offset, s->data + at, k->len);
            times &= k->first == (uint64_t)i * FRAME;
            at += s->sizes[i];
        }
        CHECK(same, "%s: the packets' bytes", name);
        CHECK(times, "%s: the packets' times", name);
        CHECK(m->total == (PACKETS - 1) * FRAME + 1000 && m->start == 0 && m->len == m->total,
              "%s: %llu long, %llu from %llu heard", name, (unsigned long long)m->total,
              (unsigned long long)m->len, (unsigned long long)m->start);
        CHECK(m->codec == MP4_ALAC && m->scale == 44100, "%s: codec %08x, %u units a second", name, m->codec, m->scale);
        CHECK(m->config_len >= 24 && be32(m->config) == FRAME && m->config[5] == 16, "%s: the decoder's setup", name);
        mp4_close(m);
    }
    free(b.p);
}

static void layouts(void) {
    M4aSpec s = base_spec();
    check_layout("plain", &s);
    s.moov_first = 1;       check_layout("moov first", &s);
    s.per_chunk = 4;        check_layout("chunks of 4", &s);
    s.per_chunk = PACKETS;  check_layout("one chunk", &s);
    s.wide = 1;             check_layout("64-bit", &s);
    s.video_first = 1;      check_layout("a cover's video track first", &s);
    s.quicktime = 1;        check_layout("QuickTime entry", &s);
    s = base_spec();
    s.stz2 = 16;            check_layout("16-bit sizes", &s);
    s.stz2 = 8;             check_layout("8-bit sizes", &s);
    uint32_t small[PACKETS];
    for (int i = 0; i < PACKETS; i++) small[i] = (uint32_t)(i % 15 + 1);
    s.sizes = small;
    s.stz2 = 4;             check_layout("4-bit sizes", &s);
    for (int i = 0; i < PACKETS; i++) small[i] = 77;
    s.stz2 = 0;
    s.same_size = 1;        check_layout("one size", &s);
}

/* Files made for streaming: the packets are listed in fragments */
static void streamed(void) {
    M4aSpec s = base_spec();
    for (int style = 0; style < 3; style++)
        for (s.fragment = 1; s.fragment <= PACKETS + 1; s.fragment += 3) {
            char name[64];
            snprintf(name, sizeof(name), "fragments of %d, style %d", s.fragment, style);
            s.fragment_style = style;
            check_layout(name, &s);
        }
    s.fragment = 2;
    s.fragment_style = 2;
    Buf b = m4a_build(&s);
    int last = PACKETS + 1, ok = 1;
    for (size_t n = b.len; n-- > 0; ) {   /* cut at every length: ever fewer packets */
        uint8_t *part = (uint8_t *)malloc(n ? n : 1);
        memcpy(part, b.p, n);
        Mp4 *m = mp4_open(part, n);
        int have = m ? m->n : 0;
        ok &= have <= last;
        for (int i = 0; i < have; i++) ok &= m->packets[i].offset + m->packets[i].len <= n;
        last = have;
        mp4_close(m);
        free(part);
    }
    CHECK(ok && last == 0, "a streamed file cut short");
    uint8_t *bad = (uint8_t *)malloc(b.len);
    for (size_t i = 0; i < b.len; i++)
        for (int k = 0; k < 3; k++) {
            memcpy(bad, b.p, b.len);
            bad[i] = (uint8_t)(k == 0 ? 0 : k == 1 ? 0xFF : bad[i] ^ 0x80);
            Mp4 *m = mp4_open(bad, b.len);
            for (int p = 0; m && p < m->n; p++) ok &= m->packets[p].offset <= b.len && m->packets[p].len <= b.len - m->packets[p].offset;
            mp4_close(m);
        }
    CHECK(ok, "a byte of a streamed file wrong: packets outside of the file");
    free(bad);
    free(b.p);
}

static Mp4 *open_spec(const M4aSpec *s, Buf *b) {
    *b = m4a_build(s);
    return mp4_open(b->p, b->len);
}

/* AAC: the setup is in descriptors inside a box */
static void aac_entry(void) {
    static const uint8_t ASC[5] = { 0x12, 0x10, 0x56, 0xE5, 0x00 };
    for (int k = 0; k < 4; k++) {
        M4aSpec s = base_spec();
        Buf b;
        s.asc = ASC;
        s.asc_len = 5;
        s.quicktime = (k == 1);
        s.object = k == 2 ? 0x67 : k == 3 ? 0x6B : 0;   /* MPEG-2's AAC-LC; MP3 */
        Mp4 *m = open_spec(&s, &b);
        if (k == 3) CHECK(!m, "MP3 in an MP4 is not taken for AAC");
        else CHECK(m && m->codec == MP4_AAC && m->n == PACKETS && m->config_len == 5 && !memcmp(m->config, ASC, 5), "AAC's setup, kind %d", k);
        mp4_close(m);
        /* any byte of the setup wrong */
        for (size_t i = 0; i + 60 < b.len; i++) {
            if (memcmp(b.p + i, "esds", 4)) continue;
            for (size_t j = 0; j < 56; j++) {
                uint8_t was = b.p[i + j];
                for (int v = 0; v < 256; v += 17) {
                    b.p[i + j] = (uint8_t)v;
                    m = mp4_open(b.p, b.len);
                    CHECK(!m || (m->config >= b.p && m->config + m->config_len <= b.p + b.len), "a setup outside of the file");
                    mp4_close(m);
                }
                b.p[i + j] = was;
            }
        }
        free(b.p);
    }
}

static void edits(void) {
    const uint64_t total = (PACKETS - 1) * FRAME + 1000;
    M4aSpec s = base_spec();
    Buf b;
    s.edit = 1;
    s.edit_start = 2112;
    s.edit_len = (uint32_t)((total - 2112) * 1000 / 44100);   /* rounded down to milliseconds */
    Mp4 *m = open_spec(&s, &b);
    CHECK(m && m->start == 2112 && m->len == total - 2112, "an edit to the end is to the end, to the sample");
    mp4_close(m);
    free(b.p);
    s.edit_len = 500;
    m = open_spec(&s, &b);
    CHECK(m && m->start == 2112 && m->len == 22050, "an edit of half a second");
    mp4_close(m);
    free(b.p);
    s.edit_len = 0;   /* fragmented files leave it open */
    m = open_spec(&s, &b);
    CHECK(m && m->start == 2112 && m->len == total - 2112, "an edit without a length");
    mp4_close(m);
    free(b.p);
    s.edit_start = 1 << 30;
    m = open_spec(&s, &b);
    CHECK(m && m->start == 0 && m->len == total, "an edit past the end is ignored");
    mp4_close(m);
    free(b.p);
}

static void units(void) {
    M4aSpec s = base_spec();
    Buf b;
    s.scale = 1000;
    s.last = 23;   /* 1014 samples and a bit */
    Mp4 *m = open_spec(&s, &b);
    CHECK(m && m->scale == 1000, "times in milliseconds");
    if (m) {
        mp4_in_samples(m, 44100, FRAME);
        int ok = 1;
        for (int i = 0; i < m->n; i++) ok &= m->packets[i].first == (uint64_t)i * FRAME;
        CHECK(ok && m->scale == 44100, "are counted in samples");
        CHECK(llabs((long long)m->total - ((PACKETS - 1) * FRAME + 1014)) < 60, "%llu samples", (unsigned long long)m->total);
        CHECK(m->start == 0 && m->len == m->total, "all of it is heard");
        mp4_close(m);
    }
    free(b.p);

    s = base_spec();   /* HE-AAC counts in samples with the highs: twice as many */
    s.scale = 88200;
    s.last = 3000;
    m = open_spec(&s, &b);
    if (m) {
        mp4_in_samples(m, 44100, FRAME);
        CHECK(m->n == PACKETS && m->packets[2].first == 2 * FRAME && m->total == (PACKETS - 1) * FRAME + 1500 && m->len == m->total,
              "times at twice the rate: %llu samples", (unsigned long long)m->total);
        mp4_close(m);
    }
    free(b.p);

    s = base_spec();
    m = open_spec(&s, &b);
    if (m) {
        uint64_t total = m->total;
        mp4_in_samples(m, 44100, FRAME);
        CHECK(m->total == total, "times that are samples already are left alone");
        int ok = 1;
        for (uint64_t at = 0; at < total; at += 97)
            for (int near = -1; near <= PACKETS; near++) ok &= mp4_find(m, at, near) == (int)(at / FRAME);
        CHECK(ok, "the packet a time falls in is found from anywhere");
        mp4_close(m);
    }
    free(b.p);
}

/* An item of iTunes' list with one value; kind 1: UTF-8, 13: JPEG, 14: PNG, 0: bytes */
static void item(Buf *b, const char *type, uint32_t kind, const void *value, size_t len) {
    size_t at = box_begin(b, type), d = box_begin(b, "data");
    buf_u32(b, kind);
    buf_u32(b, 0);
    buf_put(b, value, len);
    box_end(b, d);
    box_end(b, at);
}

static void item_text(Buf *b, const char *type, const char *text) { item(b, type, 1, text, strlen(text)); }

static void item_named(Buf *b, const char *name, const char *text) {
    size_t at = box_begin(b, "----"), x = box_begin(b, "mean");
    buf_u32(b, 0);
    buf_put(b, "com.apple.iTunes", 16);
    box_end(b, x);
    x = box_begin(b, "name");
    buf_u32(b, 0);
    buf_put(b, name, strlen(name));
    box_end(b, x);
    x = box_begin(b, "data");
    buf_u32(b, 1);
    buf_u32(b, 0);
    buf_put(b, text, strlen(text));
    box_end(b, x);
    box_end(b, at);
}

static void tags(void) {
    static const uint8_t COVER[40] = "\x89PNG and the rest of a picture";
    Buf list = { NULL, 0, 0 }, b;
    item_text(&list, "\251nam", "T\303\255tulo");
    item_text(&list, "\251ART", "The Artist");
    item_text(&list, "\251alb", "The Album");
    item_text(&list, "aART", "Album's Artist");
    item_text(&list, "\251day", "2011-07-06T07:00:00Z");
    item(&list, "gnre", 0, "\0\22", 2);                 /* 18: Rock, 17 in ID3v1 */
    item_text(&list, "\251gen", "Dream Pop");
    item(&list, "trkn", 0, "\0\0\0\3\0\14\0\0", 8);
    item(&list, "disk", 0, "\0\0\0\2\0\2", 6);
    item_text(&list, "\251lyr", "First line\rSecond line");
    item(&list, "covr", 14, COVER, sizeof(COVER));
    item(&list, "covr", 13, "back", 4);
    item_named(&list, "replaygain_track_gain", "-6.50 dB");
    item_named(&list, "REPLAYGAIN_ALBUM_PEAK", "0.987");
    item_named(&list, "iTunNORM", " 00000A2B 00000A2B");
    item_named(&list, "iTunSMPB", " 00000000 00000840 000001CA 0000000000009000 00000000 00000000");
    M4aSpec s = base_spec();
    s.ilst = &list;
    for (int k = 0; k < 2; k++) {
        s.plain_meta = k;
        Mp4 *m = open_spec(&s, &b);
        CHECK(m != NULL, "a file with tags opens");
        if (!m) break;
        ExtraTags x;
        memset(&x, 0, sizeof(x));
        char *lyrics = NULL;
        mp4_tags(m, &x, &lyrics);
        CHECK(!strcmp(x.title, "T\303\255tulo") && !strcmp(x.artist, "The Artist"), "'%s' by '%s'", x.title, x.artist);
        CHECK(!strcmp(x.album, "The Album") && !strcmp(x.album_artist, "Album's Artist"), "on '%s' by '%s'", x.album, x.album_artist);
        CHECK(!strcmp(x.year, "2011-07-06"), "year '%s'", x.year);
        CHECK(!strcmp(x.genre, "Rock; Dream Pop"), "genre '%s'", x.genre);
        CHECK(x.track_no == 3 && x.track_total == 12 && x.disc_no == 2 && x.disc_total == 2, "track %d/%d, disc %d/%d",
              x.track_no, x.track_total, x.disc_no, x.disc_total);
        CHECK(lyrics && !strcmp(lyrics, "First line\rSecond line"), "lyrics '%s'", lyrics ? lyrics : "");
        CHECK(x.art_len == sizeof(COVER) && !memcmp(x.art, COVER, sizeof(COVER)) && x.art_front, "the first cover");
        CHECK(x.has_replay_gain && fabsf(x.replay_gain + 6.5f) < 1e-4f && !x.has_replay_peak &&
              x.has_album_peak && fabsf(x.album_peak - 0.987f) < 1e-4f && !x.has_album_gain, "ReplayGain");
        CHECK(m->start == 2112 && m->len == 0x9000, "iTunes' gapless field: %llu from %llu",
              (unsigned long long)m->len, (unsigned long long)m->start);
        free(lyrics);
        mp4_close(m);
        free(b.p);
    }
    /* the list cut at every length, and each byte wrong */
    size_t whole = list.len;
    uint8_t *copy = (uint8_t *)malloc(whole);
    memcpy(copy, list.p, whole);
    for (size_t n = 0; n < whole * 2; n++) {
        memcpy(list.p, copy, whole);
        if (n < whole) list.len = n;
        else { list.len = whole; list.p[n - whole] ^= 0xFF; }
        Mp4 *m = open_spec(&s, &b);
        CHECK(m && m->n == PACKETS, "damaged tags do not keep a file from playing");
        ExtraTags x;
        memset(&x, 0, sizeof(x));
        char *lyrics = NULL;
        if (m) mp4_tags(m, &x, &lyrics);
        CHECK(!x.art || (x.art >= b.p && x.art + x.art_len <= b.p + b.len), "a cover outside of the file");
        CHECK(utf8_ok(x.title) && utf8_ok(x.artist) && utf8_ok(x.genre), "text that is not UTF-8");
        free(lyrics);
        mp4_close(m);
        free(b.p);
    }
    free(copy);
    free(list.p);
}

static void broken(void) {
    M4aSpec s = base_spec();
    s.moov_first = 1;
    Buf b = m4a_build(&s);
    size_t data = b.len;
    for (int i = 0; i < PACKETS; i++) data -= g_sizes[i];
    Mp4 *m = mp4_open(b.p, data + g_sizes[0] + g_sizes[1] + 5);
    CHECK(m && m->n == 2 && m->total == 2 * FRAME, "cut short in the third packet: two are left");
    mp4_close(m);
    CHECK(!mp4_open(b.p, data), "without any packet it does not open");
    for (size_t n = 0; n < data; n += 7) {   /* every way of being cut in the tables: no crash */
        uint8_t *part = (uint8_t *)malloc(n ? n : 1);
        memcpy(part, b.p, n);
        mp4_close(mp4_open(part, n));
        free(part);
    }
    /* any one byte wrong */
    uint8_t *bad = (uint8_t *)malloc(b.len);
    for (size_t i = 0; i < data; i++) {
        for (int k = 0; k < 3; k++) {
            memcpy(bad, b.p, b.len);
            bad[i] = (uint8_t)(k == 0 ? 0 : k == 1 ? 0xFF : bad[i] ^ 0x80);
            if ((m = mp4_open(bad, b.len)) != NULL) {
                int inside = 1;
                for (int p = 0; p < m->n; p++) inside &= m->packets[p].offset <= b.len && m->packets[p].len <= b.len - m->packets[p].offset;
                CHECK(inside && m->start < m->total && m->len <= m->total - m->start, "byte %zu wrong: packets outside of the file", i);
                mp4_in_samples(m, 44100, FRAME);
                CHECK(m->start < m->total && m->len <= m->total - m->start, "byte %zu wrong: the part to play", i);
                mp4_close(m);
            }
        }
    }
    free(bad);
    CHECK(!mp4_is(b.p + 4, b.len - 4) && mp4_is(b.p, b.len), "what an MP4 starts with");
    free(b.p);
}

int main(void) {
    uint32_t seed = 7;
    for (size_t i = 0; i < sizeof(g_data); i++) {
        seed = seed * 1664525u + 1013904223u;
        g_data[i] = (uint8_t)(seed >> 24);
    }
    for (int i = 0; i < PACKETS; i++) g_sizes[i] = (uint32_t)(40 + 19 * i);
    layouts();
    streamed();
    edits();
    units();
    aac_entry();
    tags();
    broken();
    return test_done("mp4");
}
