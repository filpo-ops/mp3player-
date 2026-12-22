/* Files mapped into memory that may shrink, or stop being readable, while in use.
 *
 * Reading a page of a mapping that the file no longer has raises SIGBUS, which ends
 * the program. The handler here puts zeros in place of the missing pages instead,
 * and notes it, so the reader carries on and can find out afterwards. */
#include "filemap.h"

#define FILEMAPS 256

/* start is 0 for a free slot. The handler reads these without a lock: start is set
 * last and cleared first. */
typedef struct {
    uintptr_t start;
    size_t len;          /* whole pages of the file, then FILEMAP_ROOM */
    int cut;
} FileMap;

static FileMap g_maps[FILEMAPS];
static pthread_mutex_t g_maps_lock = PTHREAD_MUTEX_INITIALIZER;
static struct sigaction g_old_bus;
static uintptr_t g_page;

static FileMap *map_at(uintptr_t at) {
    for (int i = 0; i < FILEMAPS; i++) {
        uintptr_t start = __atomic_load_n(&g_maps[i].start, __ATOMIC_ACQUIRE);
        if (start && at >= start && at - start < g_maps[i].len) return &g_maps[i];
    }
    return NULL;
}

/* mmap is not on the list of calls safe in a handler, but on Linux it is a bare
 * system call. SIGBUS from a mapping comes from the very read that failed, so no
 * lock can be half taken here. */
static void on_bus_error(int sig, siginfo_t *info, void *ctx) {
    (void)ctx;
    int saved = errno;
    uintptr_t at = (uintptr_t)info->si_addr;
    FileMap *m = (info->si_code > 0) ? map_at(at) : NULL;   /* not one sent by kill() */
    if (m) {
        uintptr_t page = at & ~(g_page - 1);
        __atomic_store_n(&m->cut, 1, __ATOMIC_RELEASE);
        /* What comes after it is as good as lost too: the track ends here */
        if (mmap((void *)page, m->start + m->len - page, PROT_READ,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != MAP_FAILED) {
            errno = saved;
            return;
        }
    }
    /* Somebody else's: as it would have gone without this handler */
    sigaction(SIGBUS, &g_old_bus, NULL);
    raise(sig);
    errno = saved;
}

static void install(void) {
    g_page = (uintptr_t)sysconf(_SC_PAGESIZE);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = on_bus_error;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGBUS, &sa, &g_old_bus);
}

uint8_t *filemap_open(int fd, size_t size) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, install);
    if (size == 0 || size > SIZE_MAX / 2) return NULL;
    size_t len = ((size + g_page - 1) & ~(size_t)(g_page - 1)) + FILEMAP_ROOM;
    /* Zeros for all of it, then the file over the front */
    void *p = mmap(NULL, len, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) return NULL;
    if (mmap(p, size, PROT_READ, MAP_PRIVATE | MAP_FIXED, fd, 0) == MAP_FAILED) {
        munmap(p, len);
        return NULL;
    }
    pthread_mutex_lock(&g_maps_lock);
    FileMap *m = NULL;
    for (int i = 0; i < FILEMAPS && !m; i++)
        if (!g_maps[i].start) m = &g_maps[i];
    if (m) {
        m->len = len;
        __atomic_store_n(&m->cut, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&m->start, (uintptr_t)p, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_maps_lock);
    if (!m) munmap(p, len);
    return m ? (uint8_t *)p : NULL;
}

int filemap_cut(const uint8_t *p) {
    const FileMap *m = map_at((uintptr_t)p);
    return m && __atomic_load_n(&m->cut, __ATOMIC_ACQUIRE);
}

void filemap_close(uint8_t *p) {
    if (!p) return;
    pthread_mutex_lock(&g_maps_lock);
    FileMap *m = map_at((uintptr_t)p);
    size_t len = m ? m->len : 0;
    if (m) __atomic_store_n(&m->start, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_maps_lock);
    if (m) munmap(p, len);
}
