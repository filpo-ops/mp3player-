/* The format converter: one file to another in-process, parallel batch conversion, and the GUI converter job */
#ifndef CONVERT_H
#define CONVERT_H

#include "common.h"
#include "track.h"

/* The GUI converts on a background coordinator (which dispatches multi-file batches
 * across a worker thread pool) and follows progress over a pipe:
 *   "F <i> <out path>"      file i started
 *   "P <overall per mille>" overall batch progress (0..1000)
 *   "O <bytes> <out path>"  a file succeeded
 *   "X <message>"           a file failed
 *   "D"                     the batch finished */
enum { CONV_IDLE, CONV_RUNNING, CONV_DONE, CONV_FAILED };

typedef struct {
    int open, format, kbps_i, state, progress, fd, line_len;
    int use_files, picking;      /* source: the playing track, or files chosen in a dialog */
    int n_chosen, n_files, cur, n_ok, n_failed, n_jobs;
    int running;
    pthread_t worker;
    volatile sig_atomic_t cancel;
    char *chosen;                /* the chosen files, one path per line */
    long chosen_bytes;
    char line[1100];
    char src_name[168], out_path[1024], first_out[1024], msg[128];
    long out_bytes, src_bytes;
    double started, seconds;
} Converter;

/* One item in a batch conversion (single file or CUE track slice) */
typedef struct {
    char in_path[1024];
    char out_path[1024];
    int has_range;
    int range[2];                /* CD frames (1/75 s): [start, end], end <= 0 means to EOF */
    char title[256], artist[256], album[256];
    int track_no, track_total;
    /* Results populated by convert_batch() */
    int ok;
    long in_bytes, out_bytes;
    char err[96];
} ConvertItem;

enum { CONV_EV_PROGRESS = 0, CONV_EV_START = 1, CONV_EV_DONE = 2 };

typedef void (*ConvertProgressFn)(void *ctx, int idx, int done_files, int n_files,
                                  int overall_permille, const ConvertItem *item, int event);

#define CONV_QUALITIES 9
extern const int CONV_KBPS[CONV_QUALITIES];
extern Converter g_conv;

int format_from_path(const char *path);
int format_from_name(const char *name);
int convert_default_jobs(int n_items);
void convert_sanitize_filename(const char *src, char *dst, size_t max);
void convert_out_path(const char *in, int format, char *out, size_t out_max);
void convert_unique_out_path(const char *dir, const char *stem, int format,
                             const ConvertItem *existing, int n_existing,
                             char *out, size_t out_max);
int convert_prepare_cue(const char *cue_path, const char *out_dir, int format,
                        ConvertItem **out_items, int *out_count);
int convert_prepare_batch(const char *const *in_paths, int n_in, const char *out_dir, int format,
                          ConvertItem **out_items, int *out_count);
int convert_mkdir_p(const char *dir);
int convert_file(const char *in_path, const char *out_path, int format, int kbps, int progress_fd, char *err, size_t err_max);
int convert_batch(ConvertItem *items, int n_items, int format, int kbps, int max_jobs,
                  volatile sig_atomic_t *cancel, ConvertProgressFn on_progress, void *ctx);
void conv_choose(Converter *cv, const char *list);
int conv_overall(const Converter *cv);
void conv_start(Converter *cv, const Track *t);
void conv_poll(Converter *cv);
void conv_cancel(Converter *cv);

#endif
