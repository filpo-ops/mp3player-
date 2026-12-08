/* The format converter: one file to another in-process, and the converter panel's batch job, run in a forked child */
#include "convert.h"
#include "mp3dec.h"
#include "tags.h"
#include "writer.h"

/* ============================================================================
 * FORMAT CONVERTER
 * ============================================================================ */

int format_from_path(const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot) return -1;
    if (!strcasecmp(dot, ".mp3")) return FMT_MP3;
    if (!strcasecmp(dot, ".wav")) return FMT_WAV;
    if (!strcasecmp(dot, ".aif") || !strcasecmp(dot, ".aiff") || !strcasecmp(dot, ".aifc")) return FMT_AIFF;
    if (!strcasecmp(dot, ".flac")) return FMT_FLAC;
    if (!strcasecmp(dot, ".ogg") || !strcasecmp(dot, ".oga")) return FMT_OGG;
    return -1;
}

/* Next to the source, same name with the new extension, never overwriting */
void convert_out_path(const char *in, int format, char *out, size_t out_max) {
    char base[1000];
    snprintf(base, sizeof(base), "%s", in);
    char *slash = strrchr(base, '/'), *dot = strrchr(base, '.');
    if (dot && (!slash || dot > slash)) *dot = '\0';
    snprintf(out, out_max, "%s%s", base, FMT_EXT[format]);
    for (int k = 2; access(out, F_OK) == 0 && k < 1000; k++)
        snprintf(out, out_max, "%s (%d)%s", base, k, FMT_EXT[format]);
}

/* Decode in_path (optionally trimmed to a CUE range in CD frames) and encode it
 * to out_path as format (kbps for MP3). When progress_fd >= 0, "P <per mille>"
 * lines report progress on it. */
static int convert_file_ex(const char *in_path, const char *out_path, int format, int kbps,
                           int progress_fd, const int range[2], const WriterMeta *override_meta,
                           volatile sig_atomic_t *cancel, char *err, size_t err_max) {
    Track t;
    memset(&t, 0, sizeof(t));
    if (!load_track(in_path, &t)) {
        snprintf(err, err_max, "CANNOT READ THE SOURCE FILE");
        return 0;
    }
    if (range && (range[0] > 0 || range[1] > 0)) {
        long first = (long)range[0] * t.sample_rate / 75;
        long count = (range[1] > 0) ? (long)(range[1] - range[0]) * t.sample_rate / 75 : 0;
        if (!track_set_range(&t, first, count)) {
            snprintf(err, err_max, "INVALID CUE TRACK RANGE");
            track_free(&t);
            return 0;
        }
    }
    Mp3Decoder *dec = (Mp3Decoder *)calloc(1, sizeof(Mp3Decoder));
    if (dec) track_start(dec, &t);
    WriterMeta meta = {
        .title = (override_meta && override_meta->title && override_meta->title[0]) ? override_meta->title
                 : (t.tags.title[0] ? t.tags.title : t.song),
        .artist = (override_meta && override_meta->artist && override_meta->artist[0]) ? override_meta->artist
                  : (t.tags.artist[0] ? t.tags.artist : t.artist),
        .album = (override_meta && override_meta->album && override_meta->album[0]) ? override_meta->album
                 : t.tags.album,
        .track_no = (override_meta && override_meta->track_no > 0) ? override_meta->track_no : t.tags.track_no,
        .has_replay_gain = t.tags.has_replay_gain, .replay_gain = t.tags.replay_gain,
        .has_replay_peak = t.tags.has_replay_peak, .replay_peak = t.tags.replay_peak,
        .has_album_gain = t.tags.has_album_gain,   .album_gain = t.tags.album_gain,
        .has_album_peak = t.tags.has_album_peak,   .album_peak = t.tags.album_peak,
        .lyrics = t.lyrics,
        .art = t.tags.art, .art_len = t.tags.art_len
    };
    Writer w;
    errno = 0;
    if (!dec || !writer_open_meta(&w, out_path, format, t.channels, t.sample_rate, t.bits > 16 ? 24 : 16,
                                  kbps, &meta)) {
        snprintf(err, err_max, "CANNOT WRITE (%s)", errno ? strerror(errno) : "ENCODER INIT FAILED");
        free(dec);
        track_free(&t);
        return 0;
    }
    int32_t blk[1152 * 2];
    int cancelled = 0;
    for (int i = 0; i < t.total_frames; i++) {
        if (cancel && *cancel) { cancelled = 1; break; }
        int n = track_read_block(&t, dec, i, blk);
        if (n < 0) break;
        if (n > 0) writer_push(&w, blk, n);
        if (progress_fd >= 0 && (i & 63) == 0 && t.total_frames > 0)
            dprintf(progress_fd, "P %d\n", (int)(i * 1000L / t.total_frames));
    }
    int ok = writer_close(&w) && !cancelled;
    if (cancelled) snprintf(err, err_max, "CANCELLED");
    else if (!ok) snprintf(err, err_max, "WRITE FAILED (DISK FULL?)");
    free(dec);
    track_free(&t);
    return ok;
}

int convert_file(const char *in_path, const char *out_path, int format, int kbps,
                 int progress_fd, char *err, size_t err_max) {
    return convert_file_ex(in_path, out_path, format, kbps, progress_fd, NULL, NULL, NULL, err, err_max);
}
const int CONV_KBPS[CONV_QUALITIES] = { 64, 96, 128, 160, 192, 256, 320, MP3_VBR(2), MP3_VBR(0) };

Converter g_conv = { .format = FMT_MP3, .kbps_i = 2, .fd = -1 };

/* Keep the files picked in the dialog (one path per line), skipping anything
 * that is not a regular file */
void conv_choose(Converter *cv, const char *list) {
    char *keep = (char *)malloc(strlen(list) + 2);
    if (!keep) return;
    size_t n = 0;
    int count = 0;
    long bytes = 0;
    while (*list) {
        size_t len = strcspn(list, "\r\n");
        char path[1024];
        snprintf(path, sizeof(path), "%.*s", (int)len, list);
        struct stat st;
        if (len && len < sizeof(path) && stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
            memcpy(keep + n, list, len);
            n += len;
            keep[n++] = '\n';
            count++;
            bytes += (long)st.st_size;
        }
        list += len;
        while (*list == '\r' || *list == '\n') list++;
    }
    keep[n] = '\0';
    if (count == 0) { free(keep); return; }
    free(cv->chosen);
    cv->chosen = keep;
    cv->n_chosen = count;
    cv->chosen_bytes = bytes;
    cv->use_files = 1;
    cv->state = CONV_IDLE;
}

/* Overall progress in per mille */
int conv_overall(const Converter *cv) {
    return cv->n_files ? (cv->cur * 1000 + cv->progress) / cv->n_files : 0;
}

typedef struct {
    char *list;
    int format, kbps, wfd;
    int has_range;
    int range[2];
    char title[256], artist[256], album[256];
    int track_no;
    volatile sig_atomic_t *cancel;
} ConvJob;

static void *conv_worker(void *arg) {
    ConvJob *job = (ConvJob *)arg;
    const char *list = job->list;
    for (int i = 0; *list && !*job->cancel; i++) {
        size_t len = strcspn(list, "\n");
        char in[1024], out[1024], err[96] = "";
        snprintf(in, sizeof(in), "%.*s", (int)len, list);
        list += len + (list[len] == '\n');
        convert_out_path(in, job->format, out, sizeof(out));
        dprintf(job->wfd, "F %d %s\n", i, out);
        WriterMeta om;
        memset(&om, 0, sizeof(om));
        om.title = job->title;
        om.artist = job->artist;
        om.album = job->album;
        om.track_no = job->track_no;
        int ok = convert_file_ex(in, out, job->format, job->kbps, job->wfd,
                                 job->has_range ? job->range : NULL,
                                 job->has_range ? &om : NULL,
                                 job->cancel, err, sizeof(err));
        if (ok) {
            struct stat st;
            dprintf(job->wfd, "O %ld\n", stat(out, &st) == 0 ? (long)st.st_size : 0L);
        } else {
            unlink(out);
            if (!*job->cancel) {
                const char *base = strrchr(in, '/'), *fname = base ? base + 1 : in;
                char name[64];
                text_utf8((const uint8_t *)fname, strlen(fname), name, sizeof(name));
                dprintf(job->wfd, "X %s: %s\n", name, err);
            }
        }
    }
    if (!*job->cancel) dprintf(job->wfd, "D\n");
    close(job->wfd);
    free(job->list);
    free(job);
    return NULL;
}

void conv_start(Converter *cv, const Track *t) {
    if (cv->state == CONV_RUNNING || cv->running) return;
    char one[1100];
    const char *list;
    int has_range = 0;
    if (cv->use_files && cv->n_chosen) {
        list = cv->chosen;
        cv->n_files = cv->n_chosen;
        cv->src_bytes = cv->chosen_bytes;
        snprintf(cv->src_name, sizeof(cv->src_name), "%d FILES", cv->n_chosen);
    } else {
        if (!t->path[0]) return;
        snprintf(one, sizeof(one), "%s\n", t->path);
        list = one;
        cv->n_files = 1;
        cv->src_bytes = (long)t->size;
        snprintf(cv->src_name, sizeof(cv->src_name), "%s", t->title);
        has_range = (t->range[0] > 0 || t->range[1] > 0);
    }
    cv->cur = cv->n_ok = cv->n_failed = cv->progress = 0;
    cv->out_bytes = 0;
    cv->out_path[0] = cv->first_out[0] = cv->msg[0] = '\0';
    cv->cancel = 0;

    int fds[2];
    if (pipe2(fds, O_CLOEXEC) < 0) return;
    ConvJob *job = (ConvJob *)calloc(1, sizeof(ConvJob));
    if (!job || !(job->list = strdup(list))) {
        free(job);
        close(fds[0]);
        close(fds[1]);
        return;
    }
    job->format = cv->format;
    job->kbps = CONV_KBPS[cv->kbps_i];
    job->wfd = fds[1];
    job->cancel = &cv->cancel;
    if (has_range) {
        job->has_range = 1;
        job->range[0] = t->range[0];
        job->range[1] = t->range[1];
        snprintf(job->title, sizeof(job->title), "%s", t->tags.title[0] ? t->tags.title : t->song);
        snprintf(job->artist, sizeof(job->artist), "%s", t->tags.artist[0] ? t->tags.artist : t->artist);
        snprintf(job->album, sizeof(job->album), "%s", t->tags.album);
        job->track_no = t->tags.track_no;
    }
    if (pthread_create(&cv->worker, NULL, conv_worker, job) != 0) {
        free(job->list);
        free(job);
        close(fds[0]);
        close(fds[1]);
        return;
    }
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL, 0) | O_NONBLOCK);
    cv->running = 1;
    cv->fd = fds[0];
    cv->line_len = 0;
    cv->state = CONV_RUNNING;
    cv->started = now_seconds();
}

static void conv_line(Converter *cv, const char *line) {
    const char *arg = (line[0] && line[1] == ' ') ? line + 2 : "";
    if (line[0] == 'F') {
        cv->cur = atoi(arg);
        cv->progress = 0;
        const char *space = strchr(arg, ' ');
        if (space) snprintf(cv->out_path, sizeof(cv->out_path), "%s", space + 1);
    } else if (line[0] == 'P') {
        cv->progress = atoi(arg);
    } else if (line[0] == 'O') {
        cv->n_ok++;
        cv->out_bytes += atol(arg);
        if (!cv->first_out[0]) memcpy(cv->first_out, cv->out_path, sizeof(cv->first_out));
    } else if (line[0] == 'X') {
        cv->n_failed++;
        if (!cv->msg[0]) snprintf(cv->msg, sizeof(cv->msg), "%s", arg);
    } else if (line[0] == 'D') {
        cv->state = cv->n_ok ? CONV_DONE : CONV_FAILED;
        cv->cur = cv->n_files;
        cv->progress = 0;
        cv->seconds = now_seconds() - cv->started;
    }
}

void conv_poll(Converter *cv) {
    if (!cv->running) return;
    char buf[256];
    for (;;) {
        ssize_t r = read(cv->fd, buf, sizeof(buf));
        if (r < 0 && (errno == EAGAIN || errno == EINTR)) return;
        if (r <= 0) break; /* EOF: the worker is done */
        for (ssize_t i = 0; i < r; i++) {
            if (buf[i] == '\n') {
                cv->line[cv->line_len] = '\0';
                conv_line(cv, cv->line);
                cv->line_len = 0;
            } else if (cv->line_len + 1 < (int)sizeof(cv->line)) {
                cv->line[cv->line_len++] = buf[i];
            }
        }
    }
    close(cv->fd);
    pthread_join(cv->worker, NULL);
    cv->running = 0;
    cv->fd = -1;
    if (cv->state == CONV_RUNNING) {
        cv->state = CONV_FAILED;
        snprintf(cv->msg, sizeof(cv->msg), "THE CONVERTER STOPPED UNEXPECTEDLY");
    }
}

/* Stop a running conversion; the worker unlinks the partial file it was writing,
 * while files already finished stay */
void conv_cancel(Converter *cv) {
    if (!cv->running) return;
    cv->cancel = 1;
    close(cv->fd);
    pthread_join(cv->worker, NULL);
    cv->running = 0;
    cv->fd = -1;
    cv->state = CONV_IDLE;
}

