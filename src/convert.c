/* The format converter: one file to another in-process, parallel batch conversion, and the GUI converter job */
#include "convert.h"
#include "mp3dec.h"
#include "playlist.h"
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
    if (!strcasecmp(dot, ".opus")) return FMT_OPUS;
    if (!strcasecmp(dot, ".m4a") || !strcasecmp(dot, ".m4b")) return FMT_M4A;
    return -1;
}

int format_from_name(const char *name) {
    if (!name || !name[0]) return -1;
    if (name[0] == '.') name++;
    if (!strcasecmp(name, "mp3")) return FMT_MP3;
    if (!strcasecmp(name, "wav")) return FMT_WAV;
    if (!strcasecmp(name, "aif") || !strcasecmp(name, "aiff") || !strcasecmp(name, "aifc")) return FMT_AIFF;
    if (!strcasecmp(name, "flac")) return FMT_FLAC;
    return -1;
}

int convert_default_jobs(int n_items) {
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    int jobs = (cpus > 0) ? (int)cpus : 1;
    if (jobs > 16) jobs = 16;
    if (n_items > 0 && jobs > n_items) jobs = n_items;
    return jobs < 1 ? 1 : jobs;
}

static int out_path_taken(const char *path, const ConvertItem *existing, int n_existing) {
    if (access(path, F_OK) == 0) return 1;
    for (int i = 0; i < n_existing; i++)
        if (!strcmp(existing[i].out_path, path)) return 1;
    return 0;
}

/* Build a collision-free output path inside dir (or next to stem when dir is NULL),
 * avoiding both existing files on disk and earlier items in the same batch. */
void convert_unique_out_path(const char *dir, const char *stem, int format,
                             const ConvertItem *existing, int n_existing,
                             char *out, size_t out_max) {
    char base[1000];
    if (dir && dir[0]) {
        size_t dlen = strlen(dir);
        while (dlen > 1 && dir[dlen - 1] == '/') dlen--;
        snprintf(base, sizeof(base), "%.*s/%s", (int)dlen, dir, stem);
    } else {
        snprintf(base, sizeof(base), "%s", stem);
    }
    snprintf(out, out_max, "%s%s", base, FMT_EXT[format]);
    for (int k = 2; out_path_taken(out, existing, n_existing) && k < 1000; k++)
        snprintf(out, out_max, "%s (%d)%s", base, k, FMT_EXT[format]);
}

/* Sanitize a tag/track title into a portable filename stem (preserving UTF-8) */
void convert_sanitize_filename(const char *src, char *dst, size_t max) {
    if (!max) return;
    size_t n = 0;
    int prev_space = 1;
    for (const unsigned char *p = (const unsigned char *)src; p && *p && n + 1 < max; p++) {
        unsigned char c = *p;
        if (c < 0x20 || c == 0x7F) continue;
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|') {
            c = '_';
        }
        if (c == ' ') {
            if (prev_space) continue;
            prev_space = 1;
        } else {
            prev_space = 0;
        }
        dst[n++] = (char)c;
    }
    while (n > 0 && (dst[n - 1] == ' ' || dst[n - 1] == '.')) n--;
    size_t start = 0;
    while (start < n && (dst[start] == ' ' || dst[start] == '.')) start++;
    if (start > 0) {
        n -= start;
        memmove(dst, dst + start, n);
    }
    /* Avoid splitting a multi-byte UTF-8 sequence if truncated */
    if (n > 0 && n + 1 == max) {
        size_t back = n;
        while (back > 0 && ((unsigned char)dst[back - 1] & 0xC0) == 0x80) back--;
        if (back > 0 && ((unsigned char)dst[back - 1] & 0x80)) {
            unsigned char lead = (unsigned char)dst[back - 1];
            size_t seq = (lead >= 0xF0) ? 4 : (lead >= 0xE0) ? 3 : 2;
            if (n - (back - 1) < seq) n = back - 1;
        }
    }
    dst[n] = '\0';
}

/* Build a batch of ConvertItems from a CUE sheet, outputting each track into out_dir. */
int convert_prepare_cue(const char *cue_path, const char *out_dir, int format,
                        ConvertItem **out_items, int *out_count) {
    *out_items = NULL;
    *out_count = 0;
    if (format < 0 || format >= FMT_COUNT) return 0;
    CueEntry *entries = NULL;
    int n = 0;
    if (!cue_parse(cue_path, &entries, &n) || n <= 0) return 0;

    ConvertItem *items = (ConvertItem *)calloc((size_t)n, sizeof(ConvertItem));
    if (!items) { free(entries); return 0; }

    for (int i = 0; i < n; i++) {
        ConvertItem *it = &items[i];
        snprintf(it->in_path, sizeof(it->in_path), "%s", entries[i].file);
        it->has_range = 1;
        it->range[0] = entries[i].start;
        it->range[1] = entries[i].end > 0 ? entries[i].end : 0;
        snprintf(it->title, sizeof(it->title), "%s", entries[i].title);
        snprintf(it->artist, sizeof(it->artist), "%s", entries[i].performer);
        snprintf(it->album, sizeof(it->album), "%s", entries[i].album);
        it->track_no = entries[i].number;
        it->track_total = entries[n - 1].number;

        char safe_title[180], stem[220];
        convert_sanitize_filename(entries[i].title, safe_title, sizeof(safe_title));
        if (safe_title[0])
            snprintf(stem, sizeof(stem), "%02d - %s", entries[i].number > 0 ? entries[i].number : i + 1, safe_title);
        else
            snprintf(stem, sizeof(stem), "%02d - Track %02d", entries[i].number > 0 ? entries[i].number : i + 1, i + 1);
        convert_unique_out_path(out_dir, stem, format, items, i, it->out_path, sizeof(it->out_path));
    }

    free(entries);
    *out_items = items;
    *out_count = n;
    return 1;
}

static int is_cue_path(const char *path) {
    const char *dot = strrchr(path, '.');
    return dot && !strcasecmp(dot, ".cue");
}

int convert_mkdir_p(const char *dir) {
    if (!dir || !dir[0]) return 0;
    char tmp[1024];
    size_t len = strlen(dir);
    if (len >= sizeof(tmp)) return 0;
    memcpy(tmp, dir, len + 1);
    while (len > 1 && tmp[len - 1] == '/') tmp[--len] = '\0';
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return 0;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return 0;
    struct stat st;
    return stat(tmp, &st) == 0 && S_ISDIR(st.st_mode);
}

/* Prepare a batch of ConvertItems from a mix of regular audio files and .cue sheets,
 * writing all outputs into out_dir without filename collisions. */
int convert_prepare_batch(const char *const *in_paths, int n_in, const char *out_dir, int format,
                          ConvertItem **out_items, int *out_count) {
    *out_items = NULL;
    *out_count = 0;
    if (!in_paths || n_in <= 0 || !out_dir || !out_dir[0] || format < 0 || format >= FMT_COUNT) return 0;

    ConvertItem *items = NULL;
    int n = 0, cap = 0;

    for (int i = 0; i < n_in; i++) {
        const char *in = in_paths[i];
        if (!in || !in[0]) continue;
        if (is_cue_path(in)) {
            CueEntry *entries = NULL;
            int nc = 0;
            if (!cue_parse(in, &entries, &nc) || nc <= 0) {
                free(entries);
                free(items);
                return 0;
            }
            if (n + nc > cap) {
                int ncap = cap ? cap * 2 : 16;
                while (ncap < n + nc) ncap *= 2;
                ConvertItem *grown = (ConvertItem *)realloc(items, sizeof(ConvertItem) * (size_t)ncap);
                if (!grown) { free(entries); free(items); return 0; }
                items = grown;
                cap = ncap;
            }
            for (int k = 0; k < nc; k++) {
                ConvertItem *it = &items[n];
                memset(it, 0, sizeof(*it));
                snprintf(it->in_path, sizeof(it->in_path), "%s", entries[k].file);
                it->has_range = 1;
                it->range[0] = entries[k].start;
                it->range[1] = entries[k].end > 0 ? entries[k].end : 0;
                snprintf(it->title, sizeof(it->title), "%s", entries[k].title);
                snprintf(it->artist, sizeof(it->artist), "%s", entries[k].performer);
                snprintf(it->album, sizeof(it->album), "%s", entries[k].album);
                it->track_no = entries[k].number;
                it->track_total = entries[nc - 1].number;

                char safe_title[180], stem[220];
                convert_sanitize_filename(entries[k].title, safe_title, sizeof(safe_title));
                if (safe_title[0])
                    snprintf(stem, sizeof(stem), "%02d - %s", entries[k].number > 0 ? entries[k].number : k + 1, safe_title);
                else
                    snprintf(stem, sizeof(stem), "%02d - Track %02d", entries[k].number > 0 ? entries[k].number : k + 1, k + 1);
                convert_unique_out_path(out_dir, stem, format, items, n, it->out_path, sizeof(it->out_path));
                n++;
            }
            free(entries);
        } else {
            if (n == cap) {
                int ncap = cap ? cap * 2 : 16;
                ConvertItem *grown = (ConvertItem *)realloc(items, sizeof(ConvertItem) * (size_t)ncap);
                if (!grown) { free(items); return 0; }
                items = grown;
                cap = ncap;
            }
            ConvertItem *it = &items[n];
            memset(it, 0, sizeof(*it));
            snprintf(it->in_path, sizeof(it->in_path), "%s", in);
            const char *slash = strrchr(in, '/'), *base = slash ? slash + 1 : in;
            char stem[512];
            snprintf(stem, sizeof(stem), "%s", base);
            char *dot = strrchr(stem, '.');
            if (dot && dot != stem) *dot = '\0';
            convert_unique_out_path(out_dir, stem, format, items, n, it->out_path, sizeof(it->out_path));
            n++;
        }
    }

    if (n == 0) { free(items); return 0; }
    *out_items = items;
    *out_count = n;
    return 1;
}

/* Next to the source, same name with the new extension, never overwriting */
void convert_out_path(const char *in, int format, char *out, size_t out_max) {
    char base[1000];
    snprintf(base, sizeof(base), "%s", in);
    char *slash = strrchr(base, '/'), *dot = strrchr(base, '.');
    if (dot && (!slash || dot > slash)) *dot = '\0';
    convert_unique_out_path(NULL, base, format, NULL, 0, out, out_max);
}

typedef void (*FileProgFn)(void *ctx, int permille);

/* Decode in_path (optionally trimmed to a CUE range in CD frames) and encode it
 * to out_path as format (kbps for MP3). Reports per-mille progress either via
 * progress_fd ("P <per mille>\n") or prog_fn callback. */
static int convert_file_ex(const char *in_path, const char *out_path, int format, int kbps,
                           int progress_fd, FileProgFn prog_fn, void *prog_ctx,
                           const int range[2], const WriterMeta *override_meta,
                           volatile sig_atomic_t *cancel, char *err, size_t err_max) {
    Track t;
    memset(&t, 0, sizeof(t));
    if (!load_track(in_path, &t)) {
        snprintf(err, err_max, "CANNOT READ THE SOURCE FILE");
        return 0;
    }
    if (range && (range[0] > 0 || range[1] > 0)) {
        double rate = (double)t.sample_rate;
        long first = lround((double)range[0] * rate / 75.0);
        long last = (range[1] > 0) ? lround((double)range[1] * rate / 75.0) : 0;
        long count = (range[1] > 0) ? (last - first) : 0;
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
        .album_artist = t.tags.album_artist, .year = t.tags.year, .genre = t.tags.genre,
        .track_no = (override_meta && override_meta->track_no > 0) ? override_meta->track_no : t.tags.track_no,
        /* the source's total is for its own number, not for one out of a CUE sheet */
        .track_total = (override_meta && override_meta->track_no > 0) ? override_meta->track_total : t.tags.track_total,
        .disc_no = t.tags.disc_no, .disc_total = t.tags.disc_total,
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
        if (cancel && __atomic_load_n(cancel, __ATOMIC_ACQUIRE)) { cancelled = 1; break; }
        int n = track_read_block(&t, dec, i, blk);
        if (n < 0) break;
        if (n > 0) writer_push(&w, blk, n);
        if ((i & 63) == 0 && t.total_frames > 0) {
            int pm = (int)(i * 1000L / t.total_frames);
            if (pm > 999) pm = 999;
            if (progress_fd >= 0) dprintf(progress_fd, "P %d\n", pm);
            if (prog_fn) prog_fn(prog_ctx, pm);
        }
    }
    int cut = track_cut(&t);
    int ok = writer_close(&w) && !cancelled && !cut;
    if (cancelled) snprintf(err, err_max, "CANCELLED");
    else if (cut) snprintf(err, err_max, "THE SOURCE FILE WAS CUT SHORT");
    else if (!ok) snprintf(err, err_max, "WRITE FAILED (DISK FULL?)");
    free(dec);
    track_free(&t);
    return ok;
}

int convert_file(const char *in_path, const char *out_path, int format, int kbps,
                 int progress_fd, char *err, size_t err_max) {
    return convert_file_ex(in_path, out_path, format, kbps, progress_fd, NULL, NULL, NULL, NULL, NULL, err, err_max);
}

/* ============================================================================
 * PARALLEL BATCH CONVERTER THREAD POOL
 * ============================================================================ */

typedef struct {
    ConvertItem *items;
    int n_items;
    int format, kbps;
    volatile sig_atomic_t *cancel;
    ConvertProgressFn on_progress;
    void *cb_ctx;
    int next_idx;
    int done_files;
    int ok_count;
    long total_prog;             /* sum of per-file permille (0..1000 * n_items), atomic */
    pthread_mutex_t cb_lock;
} BatchPool;

typedef struct {
    BatchPool *pool;
    int idx;
    int last_pm;
} WorkerItemCtx;

static void batch_item_progress(void *arg, int pm) {
    WorkerItemCtx *wc = (WorkerItemCtx *)arg;
    BatchPool *p = wc->pool;
    if (pm <= wc->last_pm) return;
    int delta = pm - wc->last_pm;
    wc->last_pm = pm;
    long tot = __atomic_add_fetch(&p->total_prog, (long)delta, __ATOMIC_RELAXED);
    if (p->on_progress) {
        int overall = (int)(tot / p->n_items);
        if (overall > 1000) overall = 1000;
        int done = __atomic_load_n(&p->done_files, __ATOMIC_RELAXED);
        pthread_mutex_lock(&p->cb_lock);
        p->on_progress(p->cb_ctx, wc->idx, done, p->n_items, overall, &p->items[wc->idx], CONV_EV_PROGRESS);
        pthread_mutex_unlock(&p->cb_lock);
    }
}

static void *batch_thread(void *arg) {
    BatchPool *p = (BatchPool *)arg;
    for (;;) {
        if (p->cancel && __atomic_load_n(p->cancel, __ATOMIC_ACQUIRE)) break;
        int idx = __atomic_fetch_add(&p->next_idx, 1, __ATOMIC_RELAXED);
        if (idx >= p->n_items) break;

        ConvertItem *it = &p->items[idx];
        it->ok = 0;
        it->out_bytes = 0;
        it->err[0] = '\0';
        struct stat st;
        it->in_bytes = (stat(it->in_path, &st) == 0) ? (long)st.st_size : 0L;

        if (p->on_progress) {
            int done = __atomic_load_n(&p->done_files, __ATOMIC_RELAXED);
            int overall = (int)(__atomic_load_n(&p->total_prog, __ATOMIC_RELAXED) / p->n_items);
            pthread_mutex_lock(&p->cb_lock);
            p->on_progress(p->cb_ctx, idx, done, p->n_items, overall, it, CONV_EV_START);
            pthread_mutex_unlock(&p->cb_lock);
        }

        WriterMeta om;
        memset(&om, 0, sizeof(om));
        om.title = it->title;
        om.artist = it->artist;
        om.album = it->album;
        om.track_no = it->track_no;
        om.track_total = it->track_total;
        int use_meta = (it->has_range || it->title[0] || it->artist[0] || it->album[0] || it->track_no > 0);

        WorkerItemCtx wc = { p, idx, 0 };
        int ok = convert_file_ex(it->in_path, it->out_path, p->format, p->kbps,
                                 -1, batch_item_progress, &wc,
                                 it->has_range ? it->range : NULL,
                                 use_meta ? &om : NULL,
                                 p->cancel, it->err, sizeof(it->err));
        if (ok) {
            it->ok = 1;
            it->out_bytes = (stat(it->out_path, &st) == 0) ? (long)st.st_size : 0L;
            __atomic_fetch_add(&p->ok_count, 1, __ATOMIC_RELAXED);
        } else {
            unlink(it->out_path);
        }

        int delta = 1000 - wc.last_pm;
        long tot = __atomic_add_fetch(&p->total_prog, (long)delta, __ATOMIC_RELAXED);
        int done = __atomic_add_fetch(&p->done_files, 1, __ATOMIC_RELAXED);

        if (p->on_progress && !(p->cancel && __atomic_load_n(p->cancel, __ATOMIC_ACQUIRE))) {
            int overall = (int)(tot / p->n_items);
            if (overall > 1000) overall = 1000;
            pthread_mutex_lock(&p->cb_lock);
            p->on_progress(p->cb_ctx, idx, done, p->n_items, overall, it, CONV_EV_DONE);
            pthread_mutex_unlock(&p->cb_lock);
        }
    }
    return NULL;
}

int convert_batch(ConvertItem *items, int n_items, int format, int kbps, int max_jobs,
                  volatile sig_atomic_t *cancel, ConvertProgressFn on_progress, void *ctx) {
    if (!items || n_items <= 0) return 0;
    int jobs = (max_jobs > 0) ? max_jobs : convert_default_jobs(n_items);
    if (jobs > n_items) jobs = n_items;
    if (jobs < 1) jobs = 1;

    BatchPool pool;
    memset(&pool, 0, sizeof(pool));
    pool.items = items;
    pool.n_items = n_items;
    pool.format = format;
    pool.kbps = kbps;
    pool.cancel = cancel;
    pool.on_progress = on_progress;
    pool.cb_ctx = ctx;
    pthread_mutex_init(&pool.cb_lock, NULL);

    if (jobs == 1) {
        batch_thread(&pool);
    } else {
        pthread_t *threads = (pthread_t *)calloc((size_t)jobs, sizeof(pthread_t));
        int spawned = 0;
        if (threads) {
            for (int t = 0; t < jobs; t++) {
                if (pthread_create(&threads[spawned], NULL, batch_thread, &pool) == 0) spawned++;
            }
            if (spawned == 0) batch_thread(&pool);
            for (int t = 0; t < spawned; t++) pthread_join(threads[t], NULL);
            free(threads);
        } else {
            batch_thread(&pool);
        }
    }

    pthread_mutex_destroy(&pool.cb_lock);
    return pool.ok_count;
}

/* ============================================================================
 * GUI CONVERTER STATE & BACKGROUND COORDINATOR
 * ============================================================================ */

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

/* Overall progress in per mille (0..1000) */
int conv_overall(const Converter *cv) {
    if (cv->progress < 0) return 0;
    if (cv->progress > 1000) return 1000;
    return cv->progress;
}

typedef struct {
    ConvertItem *items;
    int n_items;
    int format, kbps, n_jobs, wfd;
    volatile sig_atomic_t *cancel;
    int last_reported_pm;
} ConvJob;

static void conv_gui_progress(void *ctx, int idx, int done_files, int n_files,
                              int overall_permille, const ConvertItem *it, int event) {
    ConvJob *job = (ConvJob *)ctx;
    (void)n_files;
    if (job->cancel && __atomic_load_n(job->cancel, __ATOMIC_ACQUIRE)) return;
    if (event == CONV_EV_START) {
        dprintf(job->wfd, "F %d %s\n", idx, it->out_path);
    } else if (event == CONV_EV_PROGRESS) {
        if (overall_permille != job->last_reported_pm) {
            job->last_reported_pm = overall_permille;
            dprintf(job->wfd, "P %d\n", overall_permille);
        }
    } else if (event == CONV_EV_DONE) {
        if (it->ok) {
            dprintf(job->wfd, "O %ld %s\n", it->out_bytes, it->out_path);
        } else {
            const char *base = strrchr(it->in_path, '/'), *fname = base ? base + 1 : it->in_path;
            char name[64];
            utf8_line((const uint8_t *)fname, strlen(fname), name, sizeof(name));
            dprintf(job->wfd, "X %s: %s\n", name, it->err);
        }
        if (overall_permille != job->last_reported_pm) {
            job->last_reported_pm = overall_permille;
            dprintf(job->wfd, "P %d\n", overall_permille);
        }
        (void)done_files;
    }
}

static void *conv_worker(void *arg) {
    ConvJob *job = (ConvJob *)arg;
    convert_batch(job->items, job->n_items, job->format, job->kbps, job->n_jobs,
                  job->cancel, conv_gui_progress, job);
    if (!(job->cancel && __atomic_load_n(job->cancel, __ATOMIC_ACQUIRE)))
        dprintf(job->wfd, "D\n");
    close(job->wfd);
    free(job->items);
    free(job);
    return NULL;
}

void conv_start(Converter *cv, const Track *t) {
    if (cv->state == CONV_RUNNING || cv->running) return;
    char one[1100];
    const char *list;
    int has_range = 0, n_files = 0;
    if (cv->use_files && cv->n_chosen) {
        list = cv->chosen;
        n_files = cv->n_chosen;
        cv->src_bytes = cv->chosen_bytes;
        snprintf(cv->src_name, sizeof(cv->src_name), "%d FILES", cv->n_chosen);
    } else {
        if (!t->path[0]) return;
        snprintf(one, sizeof(one), "%s\n", t->path);
        list = one;
        n_files = 1;
        cv->src_bytes = (long)t->size;
        snprintf(cv->src_name, sizeof(cv->src_name), "%s", t->title);
        has_range = (t->range[0] > 0 || t->range[1] > 0);
    }

    ConvertItem *items = (ConvertItem *)calloc((size_t)n_files, sizeof(ConvertItem));
    if (!items) return;
    int count = 0;
    for (const char *p = list; *p && count < n_files; ) {
        size_t len = strcspn(p, "\n");
        if (len > 0 && len < sizeof(items[count].in_path)) {
            snprintf(items[count].in_path, sizeof(items[count].in_path), "%.*s", (int)len, p);
            char base[1024];
            memcpy(base, items[count].in_path, sizeof(base));
            char *slash = strrchr(base, '/'), *dot = strrchr(base, '.');
            if (dot && (!slash || dot > slash)) *dot = '\0';
            convert_unique_out_path(NULL, base, cv->format, items, count,
                                    items[count].out_path, sizeof(items[count].out_path));
            if (has_range && count == 0) {
                items[count].has_range = 1;
                items[count].range[0] = t->range[0];
                items[count].range[1] = t->range[1];
                snprintf(items[count].title, sizeof(items[count].title), "%s", t->tags.title[0] ? t->tags.title : t->song);
                snprintf(items[count].artist, sizeof(items[count].artist), "%s", t->tags.artist[0] ? t->tags.artist : t->artist);
                snprintf(items[count].album, sizeof(items[count].album), "%s", t->tags.album);
                items[count].track_no = t->tags.track_no;
                items[count].track_total = t->tags.track_total;
            }
            count++;
        }
        p += len + (p[len] == '\n');
    }
    if (count == 0) { free(items); return; }

    cv->n_files = count;
    cv->n_jobs = convert_default_jobs(count);
    cv->cur = cv->n_ok = cv->n_failed = cv->progress = 0;
    cv->out_bytes = 0;
    cv->out_path[0] = cv->first_out[0] = cv->msg[0] = '\0';
    __atomic_store_n(&cv->cancel, 0, __ATOMIC_RELEASE);

    int fds[2];
    if (pipe2(fds, O_CLOEXEC) < 0) { free(items); return; }
    ConvJob *job = (ConvJob *)calloc(1, sizeof(ConvJob));
    if (!job) {
        free(items);
        close(fds[0]);
        close(fds[1]);
        return;
    }
    job->items = items;
    job->n_items = count;
    job->format = cv->format;
    job->kbps = CONV_KBPS[cv->kbps_i];
    job->n_jobs = cv->n_jobs;
    job->wfd = fds[1];
    job->cancel = &cv->cancel;
    job->last_reported_pm = -1;

    if (pthread_create(&cv->worker, NULL, conv_worker, job) != 0) {
        free(job->items);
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
        const char *space = strchr(arg, ' ');
        if (space) {
            snprintf(cv->out_path, sizeof(cv->out_path), "%s", space + 1);
            pl_leave_out(cv->out_path);   /* no new track: it is one of the list again */
        }
    } else if (line[0] == 'P') {
        int pm = atoi(arg);
        if (pm < 0) pm = 0;
        if (pm > 1000) pm = 1000;
        cv->progress = pm;
    } else if (line[0] == 'O') {
        cv->n_ok++;
        cv->cur = cv->n_ok + cv->n_failed;
        cv->out_bytes += atol(arg);
        const char *space = strchr(arg, ' ');
        if (!cv->first_out[0]) {
            if (space && space[1]) snprintf(cv->first_out, sizeof(cv->first_out), "%s", space + 1);
            else memcpy(cv->first_out, cv->out_path, sizeof(cv->first_out));
        }
    } else if (line[0] == 'X') {
        cv->n_failed++;
        cv->cur = cv->n_ok + cv->n_failed;
        if (!cv->msg[0]) snprintf(cv->msg, sizeof(cv->msg), "%s", arg);
    } else if (line[0] == 'D') {
        cv->state = cv->n_ok ? CONV_DONE : CONV_FAILED;
        cv->cur = cv->n_files;
        cv->progress = 1000;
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

/* Stop a running conversion; workers unlink partial files they were writing,
 * while files already finished stay */
void conv_cancel(Converter *cv) {
    if (!cv->running) return;
    __atomic_store_n(&cv->cancel, 1, __ATOMIC_RELEASE);
    close(cv->fd);
    pthread_join(cv->worker, NULL);
    cv->running = 0;
    cv->fd = -1;
    cv->state = CONV_IDLE;
}

