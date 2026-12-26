/* ID3v2 tags built byte by byte, in each version and text encoding, then read */
#include "test.h"
#include "tags.h"

typedef struct { uint8_t b[4096]; size_t n; } Buf;

static void put(Buf *t, const void *p, size_t n) { memcpy(t->b + t->n, p, n); t->n += n; }
static void put_byte(Buf *t, uint8_t v) { t->b[t->n++] = v; }

static void put_size(Buf *t, size_t v, int syncsafe) {
    for (int i = 3; i >= 0; i--) put_byte(t, (uint8_t)(syncsafe ? (v >> (7 * i)) & 0x7F : (v >> (8 * i)) & 0xFF));
}

/* A frame: id, then body (n bytes), in version ver's layout */
static void frame(Buf *t, int ver, const char *id, const void *body, size_t n) {
    if (ver == 2) {
        put(t, id, 3);
        put_byte(t, (uint8_t)(n >> 16)); put_byte(t, (uint8_t)(n >> 8)); put_byte(t, (uint8_t)n);
    } else {
        put(t, id, 4);
        put_size(t, n, ver == 4);
        put_byte(t, 0); put_byte(t, 0);
    }
    put(t, body, n);
}

/* A text frame: an encoding byte, then the bytes as given */
static void text(Buf *t, int ver, const char *id, uint8_t enc, const void *s, size_t n) {
    uint8_t body[512];
    body[0] = enc;
    memcpy(body + 1, s, n);
    frame(t, ver, id, body, n + 1);
}

/* The 10-byte header in front of frames already in f */
static void finish(Buf *out, int ver, int flags, const Buf *f) {
    out->n = 0;
    put(out, "ID3", 3);
    put_byte(out, (uint8_t)ver); put_byte(out, 0); put_byte(out, (uint8_t)flags);
    put_size(out, f->n, 1);
    put(out, f->b, f->n);
}

static void parse(const Buf *t, char *artist, char *title, ExtraTags *x, size_t *end) {
    tags_free(x);
    memset(x, 0, sizeof(*x));
    artist[0] = title[0] = '\0';
    *end = parse_id3v2(t->b, t->n, artist, 64, title, 64, x);
}

int main(void) {
    Buf f, t;
    char artist[64], title[64];
    ExtraTags x = { 0 };
    size_t end;

    /* v2.3: UTF-16 with a byte order mark, Latin-1, a track number, ReplayGain and a picture */
    f.n = 0;
    static const uint8_t cafe16[] = { 0xFF, 0xFE, 'C', 0, 'a', 0, 'f', 0, 0xE9, 0, 0, 0 };
    text(&f, 3, "TIT2", 1, cafe16, sizeof(cafe16));
    text(&f, 3, "TPE1", 0, "Bj\xF6rk", 5);
    text(&f, 3, "TALB", 0, "Album", 5);
    text(&f, 3, "TYER", 0, "2024", 4);
    text(&f, 3, "TRCK", 0, "3/12", 4);
    text(&f, 3, "TXXX", 0, "REPLAYGAIN_TRACK_GAIN\0-6.50 dB", 30);
    static const uint8_t apic[] = { 0, 'i', 'm', 'a', 'g', 'e', '/', 'j', 'p', 'e', 'g', 0, 3, 'c', 0, 0xFF, 0xD8, 0xFF, 0xE0 };
    frame(&f, 3, "APIC", apic, sizeof(apic));
    finish(&t, 3, 0, &f);
    parse(&t, artist, title, &x, &end);
    CHECK(end == t.n, "v2.3: tag ends at %zu, not %zu", end, t.n);
    CHECK(!strcmp(title, "Cafe") && !strcmp(artist, "Bjork"), "v2.3 ASCII: '%s' / '%s'", title, artist);
    CHECK(!strcmp(x.title, "Caf\xC3\xA9") && !strcmp(x.artist, "Bj\xC3\xB6rk"), "v2.3 UTF-8: '%s' / '%s'", x.title, x.artist);
    CHECK(!strcmp(x.album, "Album") && x.track_no == 3 && x.track_total == 12 && !strcmp(x.year, "2024"),
          "v2.3: album '%s', track %d of %d, year '%s'", x.album, x.track_no, x.track_total, x.year);
    CHECK(x.has_replay_gain && fabsf(x.replay_gain + 6.5f) < 0.01f, "v2.3: ReplayGain %d %.2f", x.has_replay_gain, x.replay_gain);
    CHECK(x.art && x.art_len == 4 && x.art[0] == 0xFF && x.art[1] == 0xD8 && x.art_front,
          "v2.3: picture %p, %zu bytes, front %d", (const void *)x.art, x.art_len, x.art_front);

    /* The disc and the album's artist, in v2.2 to v2.4 */
    for (int ver = 2; ver <= 4; ver++) {
        f.n = 0;
        text(&f, ver, ver == 2 ? "TPA" : "TPOS", 0, "2/3", 3);
        text(&f, ver, ver == 2 ? "TRK" : "TRCK", 0, "07", 2);
        text(&f, ver, ver == 2 ? "TP1" : "TPE1", 0, "Guest", 5);
        text(&f, ver, ver == 2 ? "TP2" : "TPE2", 0, "Bj\xF6rk", 5);
        finish(&t, ver, 0, &f);
        parse(&t, artist, title, &x, &end);
        CHECK(!strcmp(x.album_artist, "Bj\xC3\xB6rk") && !strcmp(x.artist, "Guest"),
              "v2.%d: album artist '%s', artist '%s'", ver, x.album_artist, x.artist);
        CHECK(x.disc_no == 2 && x.disc_total == 3 && x.track_no == 7 && x.track_total == 0,
              "v2.%d: disc %d of %d, track %d of %d", ver, x.disc_no, x.disc_total, x.track_no, x.track_total);
    }

    /* Genres: ID3's numbers in every form, text, and several at once */
    static const struct { int ver; const char *s; size_t n; const char *want; } GENRE[] = {
        { 3, "(17)", 4, "Rock" }, { 3, "(17)Rock", 8, "Rock" }, { 3, "(4)Eurodisco", 12, "Disco; Eurodisco" },
        { 3, "(51)(39)", 8, "Techno-Industrial; Noise" }, { 3, "(RX)(CR)", 8, "Remix; Cover" }, { 3, "((Odd) name", 11, "(Odd) name" },
        { 3, "(live) Rock", 11, "(live) Rock" }, { 3, "(255)", 5, "" }, { 3, "(999)Rock", 9, "Rock" }, { 3, "(17", 3, "(17" },
        { 2, "(191)", 5, "Psybient" }, { 4, "17", 2, "Rock" }, { 4, "17\0Jazz\0" "8\0RX", 12, "Rock; Jazz; Remix" },
        { 4, "Drum & Bass", 11, "Drum & Bass" }, { 4, "1999", 4, "1999" }, { 4, "Rock\0", 5, "Rock" }, { 4, " Rock \0rock", 11, "Rock" },
        { 4, "\0", 1, "" }
    };
    for (size_t i = 0; i < sizeof(GENRE) / sizeof(GENRE[0]); i++) {
        f.n = 0;
        text(&f, GENRE[i].ver, GENRE[i].ver == 2 ? "TCO" : "TCON", GENRE[i].ver == 4 ? 3 : 0, GENRE[i].s, GENRE[i].n);
        finish(&t, GENRE[i].ver, 0, &f);
        parse(&t, artist, title, &x, &end);
        CHECK(!strcmp(x.genre, GENRE[i].want), "v2.%d genre '%s': '%s'", GENRE[i].ver, GENRE[i].s, x.genre);
    }
    /* UTF-16 of either byte order, with the mark in every string or in the first alone */
    static const uint8_t le_each[] = { 0xFF, 0xFE, '1', 0, '7', 0, 0, 0, 0xFF, 0xFE, 0xE9, 0 };
    static const uint8_t be_once[] = { 0xFE, 0xFF, 0, '1', 0, '7', 0, 0, 0, 0xE9 };
    for (int be = 0; be < 2; be++) {
        f.n = 0;
        text(&f, 4, "TCON", 1, be ? be_once : le_each, be ? sizeof(be_once) : sizeof(le_each));
        finish(&t, 4, 0, &f);
        parse(&t, artist, title, &x, &end);
        CHECK(!strcmp(x.genre, "Rock; \xC3\xA9"), "UTF-16%s genre: '%s'", be ? "BE" : "LE", x.genre);
    }
    /* What does not fit is left out whole */
    char few[12] = "";
    genre_add(few, sizeof(few), "Rock");
    genre_add(few, sizeof(few), "Classical");
    genre_add(few, sizeof(few), "Dub");
    CHECK(!strcmp(few, "Rock; Dub"), "genre_add in 12 bytes: '%s'", few);

    /* TXXX ReplayGain in UTF-16 (with BOMs), and an unterminated frame right at EOF */
    f.n = 0;
    static const uint8_t rg16[] = {
        0xFF, 0xFE, 'r', 0, 'e', 0, 'p', 0, 'l', 0, 'a', 0, 'y', 0, 'g', 0, 'a', 0, 'i', 0, 'n', 0,
        '_', 0, 't', 0, 'r', 0, 'a', 0, 'c', 0, 'k', 0, '_', 0, 'g', 0, 'a', 0, 'i', 0, 'n', 0, 0, 0,
        0xFF, 0xFE, '+', 0, '2', 0, '.', 0, '2', 0, '5', 0, ' ', 0, 'd', 0, 'B', 0
    };
    text(&f, 3, "TXXX", 1, rg16, sizeof(rg16));
    finish(&t, 3, 0, &f);
    parse(&t, artist, title, &x, &end);
    CHECK(x.has_replay_gain && fabsf(x.replay_gain - 2.25f) < 0.01f, "UTF-16 TXXX ReplayGain: %d %.2f", x.has_replay_gain, x.replay_gain);

    /* Unterminated TXXX followed by digits right past the frame must not read past fsize */
    f.n = 0;
    text(&f, 3, "TXXX", 0, "REPLAYGAIN_TRACK_GAIN\0-3", 24);
    finish(&t, 3, 0, &f);
    uint8_t *exact_buf = (uint8_t *)malloc(t.n);
    memcpy(exact_buf, t.b, t.n);
    tags_free(&x);
    memset(&x, 0, sizeof(x));
    parse_id3v2(exact_buf, t.n, artist, 64, title, 64, &x);
    free(exact_buf);
    CHECK(x.has_replay_gain && fabsf(x.replay_gain + 3.0f) < 0.01f, "unterminated TXXX ReplayGain: %d %.2f", x.has_replay_gain, x.replay_gain);

    /* Album gain and track/album peak in TXXX, plus RVA2 with peak */
    f.n = 0;
    text(&f, 3, "TXXX", 0, "REPLAYGAIN_TRACK_GAIN\0+4.00 dB", 30);
    text(&f, 3, "TXXX", 0, "REPLAYGAIN_TRACK_PEAK\0" "0.950000", 30);
    text(&f, 3, "TXXX", 0, "REPLAYGAIN_ALBUM_GAIN\0-2.50 dB", 30);
    text(&f, 3, "TXXX", 0, "REPLAYGAIN_ALBUM_PEAK\0" "0.980000", 30);
    finish(&t, 3, 0, &f);
    parse(&t, artist, title, &x, &end);
    CHECK(x.has_replay_gain && fabsf(x.replay_gain - 4.0f) < 0.01f, "track gain %.2f", x.replay_gain);
    CHECK(x.has_replay_peak && fabsf(x.replay_peak - 0.95f) < 0.001f, "track peak %.4f", x.replay_peak);
    CHECK(x.has_album_gain && fabsf(x.album_gain + 2.5f) < 0.01f, "album gain %.2f", x.album_gain);
    CHECK(x.has_album_peak && fabsf(x.album_peak - 0.98f) < 0.001f, "album peak %.4f", x.album_peak);

    f.n = 0;
    /* RVA2 "album\0", master (1), -1.5 dB (-768 = 0xFD00), 16-bit peak 0.75 (24576 = 0x6000) */
    static const uint8_t rva2[] = { 'a', 'l', 'b', 'u', 'm', 0, 1, 0xFD, 0x00, 16, 0x60, 0x00 };
    frame(&f, 4, "RVA2", rva2, sizeof(rva2));
    finish(&t, 4, 0, &f);
    parse(&t, artist, title, &x, &end);
    CHECK(x.has_album_gain && fabsf(x.album_gain + 1.5f) < 0.01f && x.has_album_peak && fabsf(x.album_peak - 0.75f) < 0.01f,
          "RVA2 album: gain %d %.2f, peak %d %.3f", x.has_album_gain, x.album_gain, x.has_album_peak, x.album_peak);

    /* v2.4: syncsafe frame sizes, UTF-8 and big-endian UTF-16 without a BOM */
    f.n = 0;
    text(&f, 4, "TIT2", 3, "\xE2\x99\xAA Song", 8);
    static const uint8_t utf16be[] = { 0, 'Z', 0, 0xFC, 0, 'r', 0, 'i', 0, 'c', 0, 'h' };
    text(&f, 4, "TPE1", 2, utf16be, sizeof(utf16be));
    uint8_t big[300];
    memset(big, 'a', sizeof(big));
    text(&f, 4, "TALB", 0, big, sizeof(big));   /* longer than 127: the size is syncsafe */
    finish(&t, 4, 0, &f);
    parse(&t, artist, title, &x, &end);
    CHECK(!strcmp(x.title, "\xE2\x99\xAA Song") && !strcmp(title, "? Song"), "v2.4: title '%s' / '%s'", x.title, title);
    CHECK(!strcmp(x.artist, "Z\xC3\xBCrich") && !strcmp(artist, "Zurich"), "v2.4: artist '%s' / '%s'", x.artist, artist);
    CHECK(strlen(x.album) == 255 && x.album[0] == 'a', "v2.4: long album cut to %zu", strlen(x.album));

    /* v2.2: three-letter frames */
    f.n = 0;
    text(&f, 2, "TT2", 0, "Old", 3);
    text(&f, 2, "TP1", 0, "Tag", 3);
    finish(&t, 2, 0, &f);
    parse(&t, artist, title, &x, &end);
    CHECK(!strcmp(title, "Old") && !strcmp(artist, "Tag"), "v2.2: '%s' / '%s'", title, artist);

    /* An extended header (v2.3: its size, then that many bytes) is stepped over */
    Buf ext;
    ext.n = 0;
    put_size(&ext, 6, 0);
    put(&ext, "\0\0\0\0\0\0", 6);
    f.n = 0;
    put(&f, ext.b, ext.n);
    text(&f, 3, "TIT2", 0, "After", 5);
    finish(&t, 3, 0x40, &f);
    parse(&t, artist, title, &x, &end);
    CHECK(!strcmp(title, "After"), "extended header: title '%s'", title);

    /* Padding after the frames ends them; a frame running past the tag is ignored */
    f.n = 0;
    text(&f, 3, "TIT2", 0, "Padded", 6);
    memset(f.b + f.n, 0, 100);
    f.n += 100;
    finish(&t, 3, 0, &f);
    parse(&t, artist, title, &x, &end);
    CHECK(!strcmp(title, "Padded") && end == t.n, "padding: '%s', end %zu of %zu", title, end, t.n);
    f.n = 0;
    text(&f, 3, "TIT2", 0, "Whole", 5);
    text(&f, 3, "TPE1", 0, "Cut short", 9);
    finish(&t, 3, 0, &f);
    t.n -= 4;
    parse(&t, artist, title, &x, &end);
    CHECK(!strcmp(title, "Whole") && artist[0] == '\0' && end == t.n, "truncated: '%s' / '%s'", title, artist);

    /* Lyrics. USLT: UTF-16 with a description, each string with its own byte order mark */
    f.n = 0;
    static const uint8_t uslt[] = { 1, 'e', 'n', 'g', 0xFF, 0xFE, 'd', 0, 0, 0,
                                    0xFE, 0xFF, 0, 'L', 0, 'a', 0, '\n', 0, 0xE9, 0, 0 };
    frame(&f, 3, "USLT", uslt, sizeof(uslt));
    finish(&t, 3, 0, &f);
    parse(&t, artist, title, &x, &end);
    char *ly = id3_lyrics(&x, 44100);
    CHECK(ly && !strcmp(ly, "La\n\xC3\xA9"), "USLT: '%s'", ly ? ly : "(none)");
    free(ly);

    /* SYLT in UTF-8, in milliseconds: one line a piece; it wins over USLT */
    static const uint8_t sylt[] = { 3, 'e', 'n', 'g', 2, 1, 'x', 0,
                                    'H', 'e', 'l', 'l', 'o', 0, 0, 0, 0x03, 0xE8,
                                    'W', 'o', 'r', 'l', 'd', 0, 0, 0, 0xEA, 0x60 };
    frame(&f, 3, "SYLT", sylt, sizeof(sylt));
    finish(&t, 3, 0, &f);
    parse(&t, artist, title, &x, &end);
    ly = id3_lyrics(&x, 44100);
    CHECK(ly && !strcmp(ly, "[00:01.00]Hello\n[01:00.00]World"), "SYLT: '%s'", ly ? ly : "(none)");
    free(ly);

    /* Syllables: pieces after a line break join it, at the time of its first piece */
    f.n = 0;
    static const uint8_t karaoke[] = { 0, 'e', 'n', 'g', 2, 1, 0,
                                       'H', 'e', 'l', 0, 0, 0, 0x03, 0xE8,
                                       'l', 'o', 0, 0, 0, 0x05, 0x14,
                                       '\n', 'W', 0xF6, 'r', 'l', 'd', 0, 0, 0, 0x07, 0xD0,
                                       ' ', 'a', 'g', 'a', 'i', 'n', 0, 0, 0, 0x09, 0xC4,
                                       'c', 'u', 't', 0, 0, 0 };     /* no room for its time */
    frame(&f, 4, "SYLT", karaoke, sizeof(karaoke));
    finish(&t, 4, 0, &f);
    parse(&t, artist, title, &x, &end);
    ly = id3_lyrics(&x, 44100);
    CHECK(ly && !strcmp(ly, "[00:01.00]Hello\n[00:02.00]W\xC3\xB6rld again"), "SYLT syllables: '%s'", ly ? ly : "(none)");
    free(ly);

    /* v2.2 SLT, timed in MPEG frames: 100 frames at 44.1 kHz is 2.61 s */
    f.n = 0;
    static const uint8_t slt[] = { 0, 'e', 'n', 'g', 1, 1, 0, 'O', 'n', 'e', 0, 0, 0, 0, 100 };
    frame(&f, 2, "SLT", slt, sizeof(slt));
    finish(&t, 2, 0, &f);
    parse(&t, artist, title, &x, &end);
    ly = id3_lyrics(&x, 44100);
    CHECK(ly && !strcmp(ly, "[00:02.61]One"), "SLT in frames: '%s'", ly ? ly : "(none)");
    free(ly);

    /* SYLT of another kind (5: events) is not lyrics: the USLT next to it is used */
    f.n = 0;
    static const uint8_t events[] = { 0, 'e', 'n', 'g', 2, 5, 0, 'E', 0, 0, 0, 0, 1 };
    static const uint8_t uslt8[] = { 3, 'e', 'n', 'g', 0, 'W', 'o', 'r', 'd', 's' };
    frame(&f, 3, "SYLT", events, sizeof(events));
    frame(&f, 3, "USLT", uslt8, sizeof(uslt8));
    finish(&t, 3, 0, &f);
    parse(&t, artist, title, &x, &end);
    ly = id3_lyrics(&x, 44100);
    CHECK(ly && !strcmp(ly, "Words"), "SYLT of events: '%s'", ly ? ly : "(none)");
    free(ly);
    static const uint8_t empty[] = { 3, 'e', 'n', 'g', 0 };
    f.n = 0;
    frame(&f, 3, "USLT", empty, sizeof(empty));
    finish(&t, 3, 0, &f);
    parse(&t, artist, title, &x, &end);
    CHECK(!id3_lyrics(&x, 44100), "empty USLT: no lyrics");

    /* Not a tag at all */
    memcpy(t.b, "ID2", 3);
    parse(&t, artist, title, &x, &end);
    CHECK(end == 0, "not a tag: end %zu", end);

    /* ID3v1.1 fallback at the end of a file, without overwriting ID3v2 fields */
    uint8_t v1[128];
    memset(v1, ' ', sizeof(v1));
    memcpy(v1, "TAG", 3);
    memcpy(v1 + 3, "Caf\xE9", 4);
    memcpy(v1 + 33, "Bj\xF6rk", 5);
    memcpy(v1 + 63, "Debut", 5);
    v1[125] = 0;
    v1[126] = 7;
    memset(&x, 0, sizeof(x));
    artist[0] = title[0] = '\0';
    CHECK(parse_id3v1(v1, sizeof(v1), artist, sizeof(artist), title, sizeof(title), &x), "ID3v1.1 recognized");
    CHECK(!strcmp(title, "Cafe") && !strcmp(artist, "Bjork"), "ID3v1 ASCII: '%s' / '%s'", title, artist);
    CHECK(!strcmp(x.title, "Caf\xC3\xA9") && !strcmp(x.artist, "Bj\xC3\xB6rk") && !strcmp(x.album, "Debut") && x.track_no == 7,
          "ID3v1 UTF-8: '%s' / '%s' / '%s' #%d", x.title, x.artist, x.album, x.track_no);
    CHECK(!strcmp(x.genre, "Classical"), "ID3v1 genre %d: '%s'", v1[127], x.genre);
    v1[127] = 17;
    parse_id3v1(v1, sizeof(v1), artist, sizeof(artist), title, sizeof(title), &x);
    CHECK(!strcmp(x.genre, "Classical"), "ID3v1 does not overwrite the genre: '%s'", x.genre);
    v1[127] = 255;
    x.genre[0] = '\0';
    parse_id3v1(v1, sizeof(v1), artist, sizeof(artist), title, sizeof(title), &x);
    CHECK(!x.genre[0], "ID3v1 genre 255 is none: '%s'", x.genre);
    snprintf(title, sizeof(title), "Keep V2");
    snprintf(x.title, sizeof(x.title), "Keep V2");
    parse_id3v1(v1, sizeof(v1), artist, sizeof(artist), title, sizeof(title), &x);
    CHECK(!strcmp(title, "Keep V2") && !strcmp(x.title, "Keep V2"), "ID3v1 does not overwrite ID3v2");

    /* ID3v2.3 tag-level unsynchronisation (0xFF 0x00 inserted after 0xFF in UTF-16 BOM) */
    f.n = 0;
    static const uint8_t cafe_raw[] = { 1, 0xFF, 0xFE, 'C', 0, 'a', 0, 'f', 0, 0xE9, 0 };
    frame(&f, 3, "TIT2", cafe_raw, sizeof(cafe_raw));
    Buf unsynced;
    unsynced.n = 0;
    for (size_t i = 0; i < f.n; i++) {
        put_byte(&unsynced, f.b[i]);
        if (f.b[i] == 0xFF && i + 1 < f.n && (f.b[i + 1] == 0x00 || (f.b[i + 1] & 0xE0) == 0xE0)) put_byte(&unsynced, 0x00);
    }
    finish(&t, 3, 0x80, &unsynced);
    parse(&t, artist, title, &x, &end);
    CHECK(end == t.n && !strcmp(title, "Cafe") && !strcmp(x.title, "Caf\xC3\xA9"),
          "v2.3 unsync: '%s' / '%s'", title, x.title);

    /* ID3v2.4 per-frame unsynchronisation + Data Length Indicator (flags 0x03) */
    f.n = 0;
    static const uint8_t dli_unsync[] = { 0, 0, 0, 11, 1, 0xFF, 0x00, 0xFE, 'O', 0, 'k', 0 };
    put(&f, "TIT2", 4);
    put_size(&f, sizeof(dli_unsync), 1);
    put_byte(&f, 0);
    put_byte(&f, 0x03); /* unsync + DLI */
    put(&f, dli_unsync, sizeof(dli_unsync));
    finish(&t, 4, 0, &f);
    parse(&t, artist, title, &x, &end);
    CHECK(!strcmp(title, "Ok") && !strcmp(x.title, "Ok"), "v2.4 frame unsync+DLI: '%s' / '%s'", title, x.title);

    /* The text helpers on their own */
    char out[16];
    text_utf8((const uint8_t *)"Na\xC3\xAFve \xE2\x80\x99s", 11, out, sizeof(out));
    CHECK(!strcmp(out, "Naive 's"), "text_utf8: '%s'", out);
    char wide[64];
    text_utf8((const uint8_t *)"a\xE2\x80\x94" "b \xE2\x80\x9Cq\xE2\x80\x9D\xC2\xA0x\xE2\x80\xA6 \xC2\xAB\xC2\xBB \xE2\x80\xA2\xE4\xB8\xAD",
              31, wide, sizeof(wide));
    CHECK(!strcmp(wide, "a-b \"q\" x... \"\" *?"), "text_utf8 punctuation: '%s'", wide);
    text_utf8((const uint8_t *)"abcdef\xE2\x80\xA6", 9, out, 8);
    CHECK(!strcmp(out, "abcdef."), "text_utf8: an ellipsis cut short: '%s'", out);
    utf8_copy((const uint8_t *)"ok\xFF\xC3", 4, out, sizeof(out));
    CHECK(!strcmp(out, "ok??"), "utf8_copy keeps only valid UTF-8: '%s'", out);
    utf8_copy((const uint8_t *)"\xE2\x99\xAA\xE2\x99\xAA\xE2\x99\xAA", 9, out, 8);
    CHECK(!strcmp(out, "\xE2\x99\xAA\xE2\x99\xAA"), "utf8_copy does not split a character: %zu bytes", strlen(out));

    /* "3/12" and what else is found in its place */
    static const struct { const char *s; int no, total; } NUM[] = {
        { "3", 3, 0 }, { "03/12", 3, 12 }, { " 3 / 12", 3, 12 }, { "/12", 0, 12 }, { "3/", 3, 0 }, { "", 0, 0 },
        { "A1", 0, 0 }, { "-3/-1", 0, 0 }, { "99999999999", 0, 0 }, { "3/0", 3, 0 }
    };
    for (size_t i = 0; i < sizeof(NUM) / sizeof(NUM[0]); i++) {
        int no = 0, total = 0;
        tag_number(NUM[i].s, &no, &total);
        CHECK(no == NUM[i].no && total == NUM[i].total, "tag_number '%s': %d of %d", NUM[i].s, no, total);
    }

    /* Malformed UTF-8 must not eat subsequent ASCII, and utf8_ok rejects overlong/surrogates/>U+10FFFF */
    text_utf8((const uint8_t *)"\xC3" "abc", 4, out, sizeof(out));
    CHECK(!strcmp(out, "?abc"), "malformed lead byte preserves following ASCII: '%s'", out);
    CHECK(!utf8_ok("\xE0\x80\xAF"), "utf8_ok rejects overlong 3-byte");
    CHECK(!utf8_ok("\xED\xA0\x80"), "utf8_ok rejects UTF-16 surrogate");
    CHECK(!utf8_ok("\xF4\x90\x80\x80"), "utf8_ok rejects >U+10FFFF");
    CHECK(utf8_ok("Caf\xC3\xA9 \xE2\x99\xAA"), "utf8_ok accepts valid UTF-8");

    /* Unsynchronised ID3v2.3 tag with APIC JPEG (0xFF 0x00 0xD8...) and USLT UTF-16 BOM */
    {
        f.n = 0;
        static const uint8_t apic_raw[] = { 0, 'i', 'm', 'a', 'g', 'e', '/', 'j', 'p', 'e', 'g', 0, 3, 0,
                                            0xFF, 0xD8, 0xFF, 0xE0 };
        static const uint8_t uslt_raw[] = { 1, 'e', 'n', 'g', 0, 0, 0xFF, 0xFE, 'H', 0, 'i', 0 };
        frame(&f, 3, "APIC", apic_raw, sizeof(apic_raw));
        frame(&f, 3, "USLT", uslt_raw, sizeof(uslt_raw));
        Buf uf;
        uf.n = 0;
        for (size_t i = 0; i < f.n; i++) {
            put_byte(&uf, f.b[i]);
            if (f.b[i] == 0xFF && i + 1 < f.n && (f.b[i + 1] == 0x00 || (f.b[i + 1] & 0xE0) == 0xE0))
                put_byte(&uf, 0x00);
        }
        finish(&t, 3, 0x80, &uf);
        parse(&t, artist, title, &x, &end);
        CHECK(x.art && x.art_len == 4 && x.art[0] == 0xFF && x.art[1] == 0xD8 && x.art[2] == 0xFF && x.art[3] == 0xE0,
              "unsynced v2.3 preserves APIC JPEG (%zu bytes)", x.art_len);
        char *lyr = id3_lyrics(&x, 44100);
        CHECK(lyr && !strcmp(lyr, "Hi"), "unsynced v2.3 preserves USLT ('%s')", lyr ? lyr : "(null)");
        free(lyr);
    }

    /* ID3v2.3 extended header size wraparound (0xFFFFFFFC) must not wrap to 0 */
    {
        static const uint8_t bad_ext[] = { 'I', 'D', '3', 3, 0, 0x40, 0, 0, 0, 16,
                                           0xFF, 0xFF, 0xFF, 0xFC, 'T', 'I', 'T', '2', 0, 0, 0, 4, 0, 0, 0, 'X' };
        tags_free(&x);
        memset(&x, 0, sizeof(x));
        artist[0] = title[0] = '\0';
        parse_id3v2(bad_ext, sizeof(bad_ext), artist, 64, title, 64, &x);
        CHECK(title[0] == '\0', "v2.3 ext header wraparound does not misparse frames ('%s')", title);
    }

    tags_free(&x);
    return test_done("tags");
}
