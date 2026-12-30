/* A file's tags and length without decoding it, or reading more of it than it takes */
#include "probe.h"
#include "convert.h"
#include "filemap.h"
#include "mp3dec.h"
#include "mp4.h"
#include "opus.h"
#include "tags.h"
#include "track.h"
#include "vorbis.h"

/* Mapping the file brings in only the pages that are touched */
int probe_file(const char *path, TagInfo *out) {
    memset(out, 0, sizeof(*out));
    out->secs = -1;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return 0;
    struct stat st;
    uint8_t *map = (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 16)
        ? filemap_open(fd, (size_t)st.st_size) : NULL;
    close(fd);
    if (!map) return 0;
    static Track t;
    memset(&t, 0, sizeof(t));
    t.probe_only = 1;
    t.buf = map;
    t.size = (size_t)st.st_size;
    const uint8_t *b = t.buf;
    size_t size = t.size;
    long seconds = -1;
    if (mp4_is(b, size)) {
        Mp4 *m = mp4_open(b, size);
        if (m) {
            seconds = (long)(m->len / m->scale);
            mp4_tags(m, &t.tags, NULL);
            mp4_close(m);
        }
    } else if (wav_open(&t) || aiff_open(&t)) {
        seconds = t.total_samples / t.sample_rate;
    } else {
        size_t pos = 0;
        if (!memcmp(b, "ID3", 3)) {
            pos = parse_id3v2(b, size, t.artist, sizeof(t.artist), t.song, sizeof(t.song), &t.tags);
        }
        if (pos == 0 && !memcmp(b, "OggS", 4)) {
            int rate = 0;
            long total = 0;
            uint8_t *comments = NULL;
            size_t comments_len = 0;
            if (vorbis_probe(b, size, &rate, &total, &comments, &comments_len) ||
                opus_probe(b, size, &rate, &total, &comments, &comments_len)) {
                seconds = total / rate;
                if (comments) flac_comments(&t, comments, comments_len);
                free(comments);
            }
        } else if (pos + 8 <= size && !memcmp(b + pos, "fLaC", 4)) {
            pos += 4;
            for (int last = 0; !last && pos + 4 <= size; ) {
                const uint8_t *m = b + pos;
                size_t len = be24(m + 1);
                last = m[0] >> 7;
                if (len > size - pos - 4) break;
                if ((m[0] & 0x7F) == 0 && len >= 34) {
                    const uint8_t *d = m + 4;
                    long rate = (long)(be24(d + 10) >> 4);
                    double samples = (double)(d[13] & 15) * 4294967296.0 + (double)be32(d + 14);
                    if (rate > 0 && samples > 0) seconds = (long)(samples / (double)rate);
                } else if ((m[0] & 0x7F) == 4) {
                    flac_comments(&t, m + 4, len);
                }
                pos += 4 + len;
            }
        } else if (format_from_path(path) == FMT_MP3) {
            parse_id3v1(b, size, t.artist, sizeof(t.artist), t.song, sizeof(t.song), &t.tags);
            /* The first frame: a Xing tag gives the exact length, its bitrate a good guess */
            size_t lim = (size - pos > 262144) ? pos + 262144 : size;
            Mp3FrameHeader h;
            for (; pos + 4 <= lim; pos++) {
                if (!parse_frame_header(b + pos, &h)) continue;
                size_t off = pos + 4 + (h.crc_protected ? 2 : 0) + (size_t)h.side_info_size;
                if (off + 12 <= size && (!memcmp(b + off, "Xing", 4) || !memcmp(b + off, "Info", 4)) && (be32(b + off + 4) & 1))
                    seconds = (long)((double)be32(b + off + 8) * (h.lsf ? 576.0 : 1152.0) / h.sample_rate);
                else
                    seconds = (long)((double)(size - pos) * 8.0 / h.bitrate);
                break;
            }
        }
    }
    if (seconds >= 0 && seconds < INT_MAX) out->secs = (int)seconds;
    snprintf(out->title, sizeof(out->title), "%s", t.tags.title[0] ? t.tags.title : t.song);
    snprintf(out->artist, sizeof(out->artist), "%s", t.tags.artist[0] ? t.tags.artist : t.artist);
    snprintf(out->album, sizeof(out->album), "%s", t.tags.album);
    snprintf(out->album_artist, sizeof(out->album_artist), "%s", t.tags.album_artist);
    snprintf(out->year, sizeof(out->year), "%s", t.tags.year);
    out->track_no = t.tags.track_no;
    out->disc_no = t.tags.disc_no;
    tags_free(&t.tags);
    free(t.art_buf);   /* a cover or lyrics out of a comment: not wanted here */
    free(t.lyrics);
    filemap_close(map);
    return 1;
}
