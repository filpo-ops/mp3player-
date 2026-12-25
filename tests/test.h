/* A few lines of test harness: CHECK counts and reports, test_tmp names a file in
 * a fresh folder, test_done cleans up, prints the total and gives the exit status. */
#ifndef TEST_H
#define TEST_H

#include "common.h"
#include <ftw.h>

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

/* The run's temporary folder under $TMPDIR */
static char t_dir[512];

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
    return path;
}

static int test_remove(const char *path, const struct stat *st, int kind, struct FTW *at) {
    (void)st; (void)kind; (void)at;
    remove(path);
    return 0;
}

static int test_done(const char *name) {
    if (t_dir[0]) nftw(t_dir, test_remove, 16, FTW_DEPTH | FTW_PHYS);
    printf("%-14s %4d checks, %d failed\n", name, t_checks, t_failed);
    return t_failed ? 1 : 0;
}

#endif
