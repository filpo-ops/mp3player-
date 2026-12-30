/* MP4 files: the packets are found, in order and with their times, however the file
 * is laid out; edit lists; files cut short, and ones that make no sense */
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

static Mp4 *open_spec(const M4aSpec *s, Buf *b) {
    *b = m4a_build(s);
    return mp4_open(b->p, b->len);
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
    edits();
    units();
    broken();
    return test_done("mp4");
}
