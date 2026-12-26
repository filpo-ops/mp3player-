/* Vorbis comments, as FLAC, Ogg Vorbis and Opus files have them, built and then read */
#include "test.h"
#include "track.h"

/* Read comments ("KEY=value", up to a NULL) into a fresh track */
static void comments(Track *t, const char *const *list) {
    static uint8_t b[4096];
    size_t n = 4, count = 0;
    put_le32(b, 0);              /* no vendor string */
    n += 4;
    for (; list[count]; count++) {
        size_t len = strlen(list[count]);
        put_le32(b + n, (uint32_t)len);
        memcpy(b + n + 4, list[count], len);
        n += 4 + len;
    }
    put_le32(b + 4, (uint32_t)count);
    memset(t, 0, sizeof(*t));
    flac_comments(t, b, n);
}

int main(void) {
    static Track t;

    /* The track total: after a slash, or in a comment of its own under either name */
    comments(&t, (const char *const[]){ "TRACKNUMBER=3/12", NULL });
    CHECK(t.tags.track_no == 3 && t.tags.track_total == 12, "3/12: %d of %d", t.tags.track_no, t.tags.track_total);
    comments(&t, (const char *const[]){ "tracktotal=9", "tracknumber=04", NULL });
    CHECK(t.tags.track_no == 4 && t.tags.track_total == 9, "TRACKTOTAL: %d of %d", t.tags.track_no, t.tags.track_total);
    comments(&t, (const char *const[]){ "TRACKNUMBER=5", "TOTALTRACKS=10", NULL });
    CHECK(t.tags.track_no == 5 && t.tags.track_total == 10, "TOTALTRACKS: %d of %d", t.tags.track_no, t.tags.track_total);
    comments(&t, (const char *const[]){ "TRACKNUMBER=", "TRACKTOTAL=none", NULL });
    CHECK(t.tags.track_no == 0 && t.tags.track_total == 0, "no numbers: %d of %d", t.tags.track_no, t.tags.track_total);

    /* The disc, in the same forms */
    comments(&t, (const char *const[]){ "DISCNUMBER=2/3", "TRACKNUMBER=1", NULL });
    CHECK(t.tags.disc_no == 2 && t.tags.disc_total == 3 && t.tags.track_no == 1 && t.tags.track_total == 0,
          "2/3: disc %d of %d", t.tags.disc_no, t.tags.disc_total);
    comments(&t, (const char *const[]){ "DISCNUMBER=1", "DISCTOTAL=2", NULL });
    CHECK(t.tags.disc_no == 1 && t.tags.disc_total == 2, "DISCTOTAL: disc %d of %d", t.tags.disc_no, t.tags.disc_total);
    comments(&t, (const char *const[]){ "discnumber=2", "totaldiscs=4", NULL });
    CHECK(t.tags.disc_no == 2 && t.tags.disc_total == 4, "TOTALDISCS: disc %d of %d", t.tags.disc_no, t.tags.disc_total);

    /* The album's artist beside the track's, under both names in use */
    comments(&t, (const char *const[]){ "ALBUMARTIST=Bj\xC3\xB6rk", "ARTIST=Guest", NULL });
    CHECK(!strcmp(t.tags.album_artist, "Bj\xC3\xB6rk") && !strcmp(t.tags.artist, "Guest"),
          "ALBUMARTIST: '%s', artist '%s'", t.tags.album_artist, t.tags.artist);
    comments(&t, (const char *const[]){ "album artist=Various", NULL });
    CHECK(!strcmp(t.tags.album_artist, "Various"), "ALBUM ARTIST: '%s'", t.tags.album_artist);

    /* Genres: one comment each, joined; numbers mean nothing here */
    comments(&t, (const char *const[]){ "GENRE=Trip-Hop", "genre=Electronic", "GENRE=trip-hop", NULL });
    CHECK(!strcmp(t.tags.genre, "Trip-Hop; Electronic"), "GENRE: '%s'", t.tags.genre);
    comments(&t, (const char *const[]){ "GENRE=17", NULL });
    CHECK(!strcmp(t.tags.genre, "17"), "GENRE=17: '%s'", t.tags.genre);

    return test_done("comments");
}
