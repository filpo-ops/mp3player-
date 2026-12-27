/* The file browser: going into folders and back, and folders whose real path is a long one */
#include "test.h"
#include "browser.h"

static int row(const char *name) {
    for (int i = 0; i < g_fbrowse.n; i++) if (!strcmp(g_fbrowse.entries[i].name, name)) return i;
    return -1;
}

static void touch(const char *path) {
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "cannot write %s", path);
    if (f) fclose(f);
}

static void test_walk(void) {
    char top[PATH_MAX], sub[PATH_MAX + 8];
    CHECK(mkdir(test_tmp("walk"), 0700) == 0 && realpath(test_tmp("walk"), top), "a folder");
    snprintf(sub, sizeof(sub), "%s/sub", top);
    mkdir(sub, 0700);
    touch(test_tmp("walk/sub/a.mp3"));
    fbrowse_scan(top);
    CHECK(!strcmp(g_fbrowse.dir, top) && g_fbrowse.n == 2 && row("sub") == 1, "its rows: %d", g_fbrowse.n);
    fbrowse_activate(row("sub"));
    CHECK(!strcmp(g_fbrowse.dir, sub) && row("a.mp3") == 1, "into a row's folder: %s", g_fbrowse.dir);
    fbrowse_activate(row(".."));
    CHECK(!strcmp(g_fbrowse.dir, top) && row("sub") == 1, "and back: %s", g_fbrowse.dir);

    /* A folder that went away while it was shown keeps its name */
    fbrowse_activate(row("sub"));
    remove(test_tmp("walk/sub/a.mp3"));
    rmdir(sub);
    fbrowse_scan(g_fbrowse.dir);
    CHECK(!strcmp(g_fbrowse.dir, sub) && g_fbrowse.n == 1, "gone: '%s'", g_fbrowse.dir);
    fbrowse_go_parent();
    CHECK(!strcmp(g_fbrowse.dir, top), "up from there: %s", g_fbrowse.dir);
}

/* A short link to a folder with a path longer than a row holds */
static void test_long(void) {
    char deep[PATH_MAX], part[202];
    size_t len = (size_t)snprintf(deep, sizeof(deep), "%s", test_tmp("long"));
    mkdir(deep, 0700);
    memset(part, 'd', sizeof(part));
    part[0] = '/';
    part[sizeof(part) - 1] = '\0';
    for (int k = 0; k < 7; k++) {
        len += (size_t)snprintf(deep + len, sizeof(deep) - len, "%s", part);
        CHECK(mkdir(deep, 0700) == 0, "folder %d", k);
    }
    snprintf(deep + len, sizeof(deep) - len, "/a.mp3");
    touch(deep);
    deep[len] = '\0';
    char link[640];
    snprintf(link, sizeof(link), "%s", test_tmp("link"));
    CHECK(len > sizeof(g_fbrowse.dir) && symlink(deep, link) == 0, "a link to it");
    fbrowse_scan(link);
    CHECK(!strcmp(g_fbrowse.dir, link) && row("a.mp3") == 1, "shown by the link's name: %s", g_fbrowse.dir);
}

int main(int argc, char **argv) {
    if (argc < 2 || !strcmp(argv[1], "walk")) test_walk();
    if (argc < 2 || !strcmp(argv[1], "long")) test_long();
    return test_done("browser");
}
