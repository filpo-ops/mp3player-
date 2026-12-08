/* The format converter: one file to another in-process, and the converter panel's batch job on a worker thread */
#ifndef CONVERT_H
#define CONVERT_H

#include "common.h"
#include "track.h"

/* The GUI converts on a background thread, one file after another, and follows it
 * over a pipe: "F <i> <out path>" starts file i, "P <per mille>" is progress within
 * it, "O <bytes>" or "X <message>" ends it, and "D" ends the batch */
enum { CONV_IDLE, CONV_RUNNING, CONV_DONE, CONV_FAILED };

typedef struct {
    int open, format, kbps_i, state, progress, fd, line_len;
    int use_files, picking;      /* source: the playing track, or files chosen in a dialog */
    int n_chosen, n_files, cur, n_ok, n_failed;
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

#define CONV_QUALITIES 9
extern const int CONV_KBPS[CONV_QUALITIES];
extern Converter g_conv;

int format_from_path(const char *path);
void convert_out_path(const char *in, int format, char *out, size_t out_max);
int convert_file(const char *in_path, const char *out_path, int format, int kbps, int progress_fd, char *err, size_t err_max);
void conv_choose(Converter *cv, const char *list);
int conv_overall(const Converter *cv);
void conv_start(Converter *cv, const Track *t);
void conv_poll(Converter *cv);
void conv_cancel(Converter *cv);

#endif
