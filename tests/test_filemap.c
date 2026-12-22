/* Mapped files: read whole, cut short while mapped, with room after the end, and on
 * several threads at once */
#include "test.h"
#include "filemap.h"
#include <sys/resource.h>

static size_t PAGE;   /* what a mapping is made of */

static uint8_t byte_at(size_t i) { return (uint8_t)(i * 7 + i / 251 + 1); }

static int make_file(const char *path, size_t size) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    for (size_t i = 0; i < size; i++) fputc(byte_at(i), f);
    return fclose(f) == 0;
}

static uint8_t *map_file(const char *path, size_t size) {
    int fd = open(path, O_RDONLY);
    uint8_t *p = (fd >= 0) ? filemap_open(fd, size) : NULL;
    if (fd >= 0) close(fd);
    return p;
}

/* The bytes from a to b that are what the file held, and those that are zero */
static void count(const uint8_t *p, size_t a, size_t b, size_t *same, size_t *zero) {
    *same = *zero = 0;
    for (size_t i = a; i < b; i++) {
        uint8_t v = ((const volatile uint8_t *)p)[i];
        if (v == byte_at(i)) (*same)++;
        if (v == 0) (*zero)++;
    }
}

static void whole(size_t size) {
    const char *path = test_tmp("whole.bin");
    uint8_t *p = make_file(path, size) ? map_file(path, size) : NULL;
    CHECK(p, "%zu bytes: maps", size);
    if (!p) return;
    size_t same, zero, none;
    count(p, 0, size, &same, &none);
    count(p, size, size + FILEMAP_ROOM, &none, &zero);
    CHECK(same == size, "%zu bytes: %zu read back", size, same);
    CHECK(zero == FILEMAP_ROOM, "%zu bytes: %zu zeros after the end", size, zero);
    CHECK(!filemap_cut(p), "%zu bytes: not cut", size);
    filemap_close(p);
}

static void cut_to(size_t size, size_t left) {
    const char *path = test_tmp("cut.bin"), *other = test_tmp("other.bin");
    uint8_t *p = make_file(path, size) ? map_file(path, size) : NULL;
    uint8_t *q = make_file(other, size) ? map_file(other, size) : NULL;
    CHECK(p && q, "two files map");
    if (!p || !q) return;
    size_t same, zero, none;
    count(p, 0, size, &same, &none);   /* in memory already: a cut takes it away again */
    CHECK(truncate(path, (off_t)left) == 0, "truncate");
    CHECK(!filemap_cut(p), "cut to %zu: not noticed before it is read", left);
    errno = 1234;
    count(p, 0, left, &same, &none);
    CHECK(same == left && !filemap_cut(p), "cut to %zu: what is left reads the same (%zu)", left, same);
    count(p, left, size + FILEMAP_ROOM, &none, &zero);
    CHECK(zero == size + FILEMAP_ROOM - left, "cut to %zu: zeros from there on (%zu)", left, zero);
    CHECK(filemap_cut(p), "cut to %zu: noticed", left);
    CHECK(errno == 1234, "errno is left alone");
    count(q, 0, size, &same, &none);
    CHECK(same == size && !filemap_cut(q), "the other file is none the worse");
    filemap_close(p);
    filemap_close(q);
}

/* More files than there is room for: refused, not lost track of */
static void too_many(void) {
    const char *path = test_tmp("many.bin");
    static uint8_t *p[1000];
    int n = 0;
    if (!make_file(path, 100)) return;
    while (n < 1000 && (p[n] = map_file(path, 100))) n++;
    CHECK(n > 64 && n < 1000, "%d maps at once", n);
    for (int i = 0; i < n; i++) filemap_close(p[i]);
    uint8_t *again = map_file(path, 100);
    CHECK(again != NULL, "room again once they are closed");
    filemap_close(again);
}

/* Each thread with files of its own, cutting them as it reads */
static void *cutter(void *arg) {
    size_t size = 40 * PAGE, bad = 0;
    for (int k = 0; k < 50; k++) {
        uint8_t *p = make_file((const char *)arg, size) ? map_file((const char *)arg, size) : NULL;
        size_t left = (size_t)(k % 40) * PAGE, same, zero, none;
        if (!p || truncate((const char *)arg, (off_t)left) != 0) { bad++; continue; }
        count(p, 0, left, &same, &none);
        count(p, left, size, &none, &zero);
        if (same != left || zero != size - left || !filemap_cut(p)) bad++;
        filemap_close(p);
    }
    return (void *)bad;
}

static void threads(void) {
    pthread_t th[4];
    static char path[4][640];
    for (int i = 0; i < 4; i++) {
        char name[32];
        snprintf(name, sizeof(name), "thread%d.bin", i);
        snprintf(path[i], sizeof(path[i]), "%s", test_tmp(name));
    }
    for (int i = 0; i < 4; i++) pthread_create(&th[i], NULL, cutter, path[i]);
    for (int i = 0; i < 4; i++) {
        void *bad;
        pthread_join(th[i], &bad);
        CHECK(!bad, "thread %d: %zu of 50 went wrong", i, (size_t)bad);
    }
}

/* A bus error that has nothing to do with a mapped file still ends the program */
static void not_ours(void) {
    pid_t pid = fork();
    if (pid == 0) {
        struct rlimit none = { 0, 0 };
        setrlimit(RLIMIT_CORE, &none);
        if (!freopen("/dev/null", "w", stderr)) _exit(0);   /* a sanitizer has a lot to say about it */
        signal(SIGALRM, SIG_DFL);
        alarm(10);
        kill(getpid(), SIGBUS);
        _exit(0);
    }
    int st = 0;
    waitpid(pid, &st, 0);
#ifndef __SANITIZE_ADDRESS__
    CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGBUS, "killed by SIGBUS (status %x)", (unsigned)st);
#else
    CHECK(!WIFEXITED(st) || WEXITSTATUS(st) != 0, "not carried on after (status %x)", (unsigned)st);
#endif
}

int main(void) {
    PAGE = (size_t)sysconf(_SC_PAGESIZE);
    whole(1);
    whole(PAGE - 1);
    whole(4 * PAGE);
    whole(4 * PAGE + 1);
    cut_to(40 * PAGE, 9 * PAGE);
    cut_to(40 * PAGE + 77, 9 * PAGE + 500);
    cut_to(40 * PAGE, 0);
    too_many();
    threads();
    not_ours();
    return test_done("filemap");
}
