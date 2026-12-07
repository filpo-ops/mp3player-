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

/* Decode in_path and encode it to out_path as format (kbps for MP3). When
 * progress_fd >= 0, "P <per mille>" lines report progress on it. */
int convert_file(const char *in_path, const char *out_path, int format, int kbps,
                        int progress_fd, char *err, size_t err_max) {
    Track t;
    memset(&t, 0, sizeof(t));
    if (!load_track(in_path, &t)) {
        snprintf(err, err_max, "CANNOT READ THE SOURCE FILE");
        return 0;
    }
    Mp3Decoder *dec = (Mp3Decoder *)calloc(1, sizeof(Mp3Decoder));
    WriterMeta meta = {
        .title = t.tags.title[0] ? t.tags.title : t.song,
        .artist = t.tags.artist[0] ? t.tags.artist : t.artist,
        .album = t.tags.album,
        .track_no = t.tags.track_no,
        .has_replay_gain = t.tags.has_replay_gain, .replay_gain = t.tags.replay_gain,
        .has_replay_peak = t.tags.has_replay_peak, .replay_peak = t.tags.replay_peak,
        .has_album_gain = t.tags.has_album_gain,   .album_gain = t.tags.album_gain,
        .has_album_peak = t.tags.has_album_peak,   .album_peak = t.tags.album_peak,
        .lyrics = t.lyrics,
        .art = t.tags.art, .art_len = t.tags.art_len
    };
    Writer w;
    if (!dec || !writer_open_meta(&w, out_path, format, t.channels, t.sample_rate, t.bits > 16 ? 24 : 16,
                                  kbps, &meta)) {
        snprintf(err, err_max, "CANNOT WRITE %s", strerror(errno));
        free(dec);
        track_free(&t);
        return 0;
    }
    static int32_t blk[1152 * 2];
    for (int i = 0; i < t.total_frames; i++) {
        int n = track_read_block(&t, dec, i, blk);
        if (n < 0) break;
        if (n > 0) writer_push(&w, blk, n);
        if (progress_fd >= 0 && (i & 63) == 0) dprintf(progress_fd, "P %d\n", (int)(i * 1000L / t.total_frames));
    }
    int ok = writer_close(&w);
    if (!ok) snprintf(err, err_max, "WRITE FAILED (DISK FULL?)");
    free(dec);
    track_free(&t);
    return ok;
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

void conv_start(Converter *cv, const Track *t) {
    if (cv->state == CONV_RUNNING) return;
    char one[1100];
    const char *list;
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
    }
    cv->cur = cv->n_ok = cv->n_failed = cv->progress = 0;
    cv->out_bytes = 0;
    cv->out_path[0] = cv->first_out[0] = cv->msg[0] = '\0';
    int fds[2];
    if (pipe(fds) < 0) return;
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return; }
    if (pid == 0) {
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        /* Nothing of the parent's stays open here: holding its sound pipe, say, would
         * keep the sound server waiting on this child */
        for (int fd = 3; fd < 1024; fd++)
            if (fd != fds[1]) close(fd);
        for (int i = 0; *list; i++) {
            size_t len = strcspn(list, "\n");
            char in[1024], out[1024], err[96] = "";
            snprintf(in, sizeof(in), "%.*s", (int)len, list);
            list += len + (list[len] == '\n');
            convert_out_path(in, cv->format, out, sizeof(out));
            dprintf(fds[1], "F %d %s\n", i, out);
            if (convert_file(in, out, cv->format, CONV_KBPS[cv->kbps_i], fds[1], err, sizeof(err))) {
                struct stat st;
                dprintf(fds[1], "O %ld\n", stat(out, &st) == 0 ? (long)st.st_size : 0L);
            } else {
                unlink(out);
                const char *base = strrchr(in, '/'), *fname = base ? base + 1 : in;
                char name[64];
                text_utf8((const uint8_t *)fname, strlen(fname), name, sizeof(name));
                dprintf(fds[1], "X %s: %s\n", name, err);
            }
        }
        dprintf(fds[1], "D\n");
        _exit(0);
    }
    close(fds[1]);
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL, 0) | O_NONBLOCK);
    cv->pid = pid;
    cv->fd = fds[0];
    cv->line_len = 0;
    cv->state = CONV_RUNNING;
    cv->started = now_seconds();
}

static void conv_line(Converter *cv, const char *line) {
    const char *arg = line[0] ? line + 2 : line;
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
    if (cv->pid <= 0) return;
    char buf[256];
    for (;;) {
        ssize_t r = read(cv->fd, buf, sizeof(buf));
        if (r < 0 && (errno == EAGAIN || errno == EINTR)) return;
        if (r <= 0) break; /* EOF: the child is done */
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
    waitpid(cv->pid, NULL, 0);
    cv->pid = 0;
    cv->fd = -1;
    if (cv->state == CONV_RUNNING) {
        cv->state = CONV_FAILED;
        snprintf(cv->msg, sizeof(cv->msg), "THE CONVERTER STOPPED UNEXPECTEDLY");
    }
}

/* Stop a running conversion and delete the file it was writing; files already
 * finished stay */
void conv_cancel(Converter *cv) {
    if (cv->pid <= 0) return;
    kill(cv->pid, SIGTERM);
    close(cv->fd);
    waitpid(cv->pid, NULL, 0);
    unlink(cv->out_path);
    cv->pid = 0;
    cv->fd = -1;
    cv->state = CONV_IDLE;
}

