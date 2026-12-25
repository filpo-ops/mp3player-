/* New music in the list's folders joins the list by itself: watching them through inotify */
#include "watch.h"
#include "convert.h"
#include "playlist.h"
#include <sys/inotify.h>

/* What counts: a file that was written and closed, or that came by its name in one go;
 * new folders; and what goes away, to know renames from new files */
#define EVENTS (IN_CLOSE_WRITE | IN_CREATE | IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE | IN_ONLYDIR)

double g_watch_settle = 0.6, g_watch_patience = 3.0;

typedef struct { int wd, deep; char *path; } Watched;
typedef struct { int deep; char *path; } Dirty;

static int g_fd = -1;
static Watched *g_dir;             /* the folders watched */
static int g_dirs, g_dir_cap;
static unsigned g_rev;             /* g_pl_folders.rev they are for */
static Dirty *g_dirty;             /* folders to look for new files in */
static int g_dirties, g_dirty_cap;
static int g_again;                /* folders came, went or were renamed: watch them afresh */
static int g_all;                  /* look through every folder of the list */
static double g_first, g_last;     /* when it began to happen, and when it last did; 0: nothing has */
/* The last file or folder that lost its name: a rename, if the next event gives it another */
static uint32_t g_from_cookie;
static char g_from[PATH_MAX];

static void dirty_add(const char *path, int deep) {
    for (int i = 0; i < g_dirties; i++) {
        if (strcmp(g_dirty[i].path, path)) continue;
        g_dirty[i].deep |= deep;
        return;
    }
    if (g_dirties == g_dirty_cap) {
        int cap = g_dirty_cap ? g_dirty_cap * 2 : 16;
        Dirty *grown = (Dirty *)realloc(g_dirty, sizeof(Dirty) * (size_t)cap);
        if (!grown) return;
        g_dirty = grown;
        g_dirty_cap = cap;
    }
    char *copy = strdup(path);
    if (copy) g_dirty[g_dirties++] = (Dirty){ deep, copy };
}

static void dirty_clear(void) {
    for (int i = 0; i < g_dirties; i++) free(g_dirty[i].path);
    g_dirties = 0;
}

static void unwatch(void) {
    if (g_fd >= 0) close(g_fd);   /* and every watch with it */
    g_fd = -1;
    for (int i = 0; i < g_dirs; i++) free(g_dir[i].path);
    g_dirs = 0;
}

/* Watch a folder, and deep those in it: the ones pl_add_path() goes into. A folder met
 * twice, through a link, keeps the path it had. */
static void watch_dir(const char *path, int deep, int level) {
    int wd = level <= 16 ? inotify_add_watch(g_fd, path, EVENTS) : -1;
    if (wd < 0) return;   /* it is gone, or there are no more watches to be had */
    int i = 0;
    while (i < g_dirs && g_dir[i].wd != wd) i++;
    if (i < g_dirs) {
        if (g_dir[i].deep || !deep) return;
        g_dir[i].deep = 1;
    } else {
        if (g_dirs == g_dir_cap) {
            int cap = g_dir_cap ? g_dir_cap * 2 : 32;
            Watched *grown = (Watched *)realloc(g_dir, sizeof(Watched) * (size_t)cap);
            if (!grown) return;
            g_dir = grown;
            g_dir_cap = cap;
        }
        char *copy = strdup(path);
        if (!copy) return;
        g_dir[g_dirs++] = (Watched){ wd, deep, copy };
    }
    DIR *d = deep ? opendir(path) : NULL;
    if (!d) return;
    for (struct dirent *e; (e = readdir(d)) != NULL; ) {
        char child[1024];
        struct stat st;
        if (e->d_name[0] == '.' || (e->d_type != DT_DIR && e->d_type != DT_LNK && e->d_type != DT_UNKNOWN)) continue;
        int n = snprintf(child, sizeof(child), "%s/%s", path[1] ? path : "", e->d_name);
        if (n < 0 || n >= (int)sizeof(child)) continue;
        if (e->d_type == DT_DIR || (stat(child, &st) == 0 && S_ISDIR(st.st_mode))) watch_dir(child, 1, level + 1);
    }
    closedir(d);
}

static void watch_all(void) {
    unwatch();
    g_rev = g_pl_folders.rev;
    g_again = 0;
    if (!g_pl_folders.n) return;
    g_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (g_fd < 0) return;
    for (int i = 0; i < g_pl_folders.n; i++) watch_dir(g_pl_folders.dir[i].path, g_pl_folders.dir[i].deep, 0);
}

/* A file the list takes from a folder: music, or a CUE sheet */
static int is_music(const char *name) {
    const char *dot = strrchr(name, '.');
    return name[0] != '.' && dot && (format_from_path(name) >= 0 || !strcasecmp(dot, ".cue"));
}

/* One thing that happened to name in the folder dir; 0 when it is of no interest */
static int event(const Watched *dir, uint32_t mask, uint32_t cookie, const char *name) {
    char path[PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/%s", dir->path[1] ? dir->path : "", name), is_dir = (mask & IN_ISDIR) != 0;
    if (n < 0 || n >= (int)sizeof(path)) return 0;
    if (is_dir ? (!dir->deep || name[0] == '.') : (!is_music(name) && !(mask & IN_MOVED_TO))) return 0;
    int renamed = (mask & IN_MOVED_TO) && g_from[0] && cookie == g_from_cookie;
    if (renamed && (is_dir || is_music(name)) && pl_renamed(g_from, path)) {
        g_from[0] = '\0';
        if (is_dir) {   /* until it is watched by its new name, what comes in it is missed */
            dirty_add(path, 1);
            g_again = 1;
        }
        return 1;
    }
    if (mask & (IN_MOVED_FROM | IN_DELETE)) {
        if (!is_dir) pl_left_out_gone(path);
        if (mask & IN_MOVED_FROM) {
            snprintf(g_from, sizeof(g_from), "%s", path);
            g_from_cookie = cookie;
        }
        g_again |= is_dir;
        return is_dir;
    }
    if (is_dir) {
        dirty_add(path, 1);
        g_again = 1;
        return 1;
    }
    if (!is_music(name)) return 0;
    struct stat st;
    /* a file just made is still to be written, but a link is whole at once */
    if ((mask & IN_CREATE) && (lstat(path, &st) != 0 || (!S_ISLNK(st.st_mode) && st.st_nlink < 2))) return 0;
    if (!pl_rewritten(path)) dirty_add(dir->path, 0);
    return 1;
}

int watch_fd(void) { return g_fd; }

int watch_timeout(void) {
    if (g_rev != g_pl_folders.rev || g_pl_folders.unseen) return 0;
    if (g_first <= 0) return -1;
    double due = fmin(g_last + g_watch_settle, g_first + g_watch_patience) - now_seconds();
    return due > 0 ? (int)(due * 1000.0) + 1 : 0;
}

int watch_poll(void) {
    if (g_rev != g_pl_folders.rev) {   /* another list, or a folder more */
        dirty_clear();
        g_first = 0;
        g_from[0] = '\0';
        watch_all();
    }
    if (g_pl_folders.unseen) {
        g_pl_folders.unseen = 0;
        g_all = 1;
        g_first = g_last = now_seconds() - g_watch_patience;   /* at once */
    }
    if (g_fd < 0) { g_all = 0; g_first = 0; return 0; }

    char buf[16384] __attribute__((aligned(__alignof__(struct inotify_event))));
    ssize_t got;
    while ((got = read(g_fd, buf, sizeof(buf))) > 0) {
        for (ssize_t at = 0; at + (ssize_t)sizeof(struct inotify_event) <= got; ) {
            const struct inotify_event *e = (const struct inotify_event *)(buf + at);
            at += (ssize_t)sizeof(*e) + e->len;
            int seen = 0;
            if (e->mask & IN_Q_OVERFLOW) seen = g_all = g_again = 1;   /* some were lost */
            for (int i = 0; e->len && i < g_dirs; i++)
                if (g_dir[i].wd == e->wd) { seen = event(&g_dir[i], e->mask, e->cookie, e->name); break; }
            if (!seen) continue;
            g_last = now_seconds();
            if (g_first <= 0) g_first = g_last;
        }
    }
    if (g_first <= 0 || watch_timeout() > 0) return 0;

    /* Quiet again. The watches first, so that nothing comes in between unnoticed. */
    g_first = 0;
    if (g_again) watch_all();
    int added = 0;
    for (int i = 0; g_all && i < g_pl_folders.n; i++) added += pl_add_new(g_pl_folders.dir[i].path, g_pl_folders.dir[i].deep);
    for (int i = 0; !g_all && i < g_dirties; i++) added += pl_add_new(g_dirty[i].path, g_dirty[i].deep);
    g_all = 0;
    dirty_clear();
    return added;
}

void watch_close(void) {
    unwatch();
    dirty_clear();
    free(g_dir);
    free(g_dirty);
    g_dir = NULL;
    g_dirty = NULL;
    g_dir_cap = g_dirty_cap = 0;
    g_first = 0;
    g_rev = g_pl_folders.rev - 1;
}
