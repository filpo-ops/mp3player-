/* A few lines of test harness: CHECK counts and reports, test_tmp names a file in
 * a fresh folder, test_done cleans up, prints the total and gives the exit status. */
#ifndef TEST_H
#define TEST_H

#include "common.h"

static int t_checks, t_failed;

#define CHECK(cond, ...) do { \
    t_checks++; \
    if (!(cond)) { \
        t_failed++; \
        printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
        printf(__VA_ARGS__); \
        printf("\n"); \
    } \
} while (0)

/* The run's temporary folder under $TMPDIR, and the files named in it so far */
static char t_dir[512];
static char t_paths[64][640];
static int t_npaths;

/* A path in the temporary folder, made on first use. The last eight stay valid. */
static inline const char *test_tmp(const char *file) {
    static char ring[8][640];
    static int next;
    char *path = ring[next++ % 8];
    if (!t_dir[0]) {
        const char *base = getenv("TMPDIR");
        snprintf(t_dir, sizeof(t_dir), "%s/mp3_player_test_XXXXXX", base && base[0] ? base : "/tmp");
        if (!mkdtemp(t_dir)) { perror("mkdtemp"); exit(2); }
    }
    snprintf(path, 640, "%s/%s", t_dir, file);
    if (t_npaths < 64) snprintf(t_paths[t_npaths++], 640, "%s", path);
    return path;
}

static int test_done(const char *name) {
    for (int i = 0; i < t_npaths; i++) unlink(t_paths[i]);
    if (t_dir[0]) rmdir(t_dir);
    printf("%-14s %4d checks, %d failed\n", name, t_checks, t_failed);
    return t_failed ? 1 : 0;
}

#endif
