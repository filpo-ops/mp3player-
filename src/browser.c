/* The built-in file browser: folders and playable files, to open one or add many to the list */
#include "browser.h"
#include "controls.h"
#include "convert.h"
#include "engine.h"
#include "gui.h"
#include "libpanel.h"
#include "library.h"
#include "playlist.h"
#include "plpanel.h"
#include "track.h"

FileBrowser g_fbrowse = { .dir = "" };

void fb_clamp_scroll(void) {
    int top = g_fbrowse.n - PL_ROWS;
    if (g_fbrowse.scroll > top) g_fbrowse.scroll = top;
    if (g_fbrowse.scroll < 0) g_fbrowse.scroll = 0;
}

static void fbrowse_free(void) {
    free(g_fbrowse.entries);
    g_fbrowse.entries = NULL;
    g_fbrowse.n = g_fbrowse.cap = 0;
    g_fbrowse.scroll = g_fbrowse.sel = 0;
}

static void fbrowse_add(const char *name, const char *path, int is_dir, int fmt, long size) {
    if (g_fbrowse.n == g_fbrowse.cap) {
        int cap = g_fbrowse.cap ? g_fbrowse.cap * 2 : 128;
        FBEntry *grown = (FBEntry *)realloc(g_fbrowse.entries, sizeof(FBEntry) * (size_t)cap);
        if (!grown) return;
        g_fbrowse.entries = grown;
        g_fbrowse.cap = cap;
    }
    FBEntry *e = &g_fbrowse.entries[g_fbrowse.n++];
    snprintf(e->name, sizeof(e->name), "%s", name);
    snprintf(e->path, sizeof(e->path), "%s", path);
    e->is_dir = (uint8_t)is_dir;
    e->format = (uint8_t)fmt;
    e->size = size;
}

/* The folder above dir: its path without the last part ("/" stays "/") */
static void fb_parent_of(const char *dir, char *out, size_t n) {
    snprintf(out, n, "%s", dir);
    char *slash = strrchr(out, '/');
    if (slash == out) out[1] = 0;
    else if (slash) *slash = 0;
}

static int fb_entry_cmp(const void *a, const void *b) {
    const FBEntry *ea = (const FBEntry *)a, *eb = (const FBEntry *)b;
    if (!strcmp(ea->name, "..")) return -1;
    if (!strcmp(eb->name, "..")) return 1;
    if (ea->is_dir != eb->is_dir) return ea->is_dir ? -1 : 1;
    return name_cmp(ea->name, eb->name);
}

static int g_fb_err;

void fbrowse_scan(const char *dir) {
    /* realpath() writes up to PATH_MAX. A real path too long to hold would name some other
     * folder: that one keeps the name it was given. */
    char resolved[PATH_MAX], at[sizeof(g_fbrowse.dir)];
    snprintf(at, sizeof(at), "%s", dir);
    size_t len = realpath(dir, resolved) ? strlen(resolved) : sizeof(at);
    if (len < sizeof(at)) memcpy(at, resolved, len + 1);
    /* Only now: dir can be a row's path, or the browser's own */
    fbrowse_free();
    g_fb_err = 0;
    snprintf(g_fbrowse.dir, sizeof(g_fbrowse.dir), "%s", at);

    if (strcmp(g_fbrowse.dir, "/") != 0) {
        char parent[1024];
        fb_parent_of(g_fbrowse.dir, parent, sizeof(parent));
        fbrowse_add("..", parent, 1, 0, 0);
    }

    DIR *d = opendir(g_fbrowse.dir);
    if (!d) { g_fb_err = 1; return; }

    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (de->d_name[0] == '.') continue;

        char full[1024];
        /* A path too long to hold would name some other file: leave it out */
        if (snprintf(full, sizeof(full), "%s/%s", g_fbrowse.dir, de->d_name) >= (int)sizeof(full)) continue;
        struct stat st;
        if (stat(full, &st) != 0) continue;

        if (S_ISDIR(st.st_mode)) {
            fbrowse_add(de->d_name, full, 1, 0, 0);
        } else if (S_ISREG(st.st_mode)) {
            int fmt = pl_is_list(de->d_name) ? FB_LIST : format_from_path(de->d_name);
            if (fmt >= 0) fbrowse_add(de->d_name, full, 0, fmt, st.st_size);
        }
    }
    closedir(d);

    if (g_fbrowse.n > 1) {
        qsort(g_fbrowse.entries, (size_t)g_fbrowse.n, sizeof(FBEntry), fb_entry_cmp);
    }
}

void fbrowse_go_parent(void) {
    char parent[1024];
    fb_parent_of(g_fbrowse.dir, parent, sizeof(parent));
    fbrowse_scan(parent);
    g_fbrowse.scroll = 0;
    g_fbrowse.sel = 0;
}

void fbrowse_go_home(void) {
    const char *home = getenv("HOME");
    fbrowse_scan(home ? home : ".");
    g_fbrowse.scroll = 0;
    g_fbrowse.sel = 0;
}

void fbrowse_activate(int idx) {
    if (idx < 0 || idx >= g_fbrowse.n) return;
    FBEntry *e = &g_fbrowse.entries[idx];
    if (e->is_dir) {
        fbrowse_scan(e->path);
        g_fbrowse.scroll = 0;
        g_fbrowse.sel = 0;
    } else {
        if (g_fbrowse.purpose == 0) {
            char chosen[1024];
            snprintf(chosen, sizeof(chosen), "%s", e->path);
            g_fbrowse.open = 0;
            pl_set_folder(chosen);
            if (g_pl.cur >= 0 && engine_jump(g_pl.cur, 0)) g_eng.paused = 0;
            else osd_show("CANNOT READ THAT FILE");
        } else if (g_fbrowse.purpose == 1) {
            int added = pl_add_path(e->path, 1, 0, 0);
            pl_update_filter();
            char note[64];
            snprintf(note, sizeof(note), added == 1 ? "ADDED 1 TRACK" : "%d ADDED", added);
            osd_show(note);
        } else {
            osd_show("PICK A FOLDER, THEN ADD THIS");
        }
    }
}

void fbrowse_all(void) {
    if (g_fbrowse.purpose == 2) {   /* the folder shown, with all in it */
        osd_show(lib_folder_add(g_fbrowse.dir) ? "FOLDER ADDED" : "IT IS IN THE LIBRARY ALREADY");
        g_fbrowse.open = 0;
        g_libp.open = 1;
        libp_set_view(LIB_FOLDERS);
        return;
    }
    int count = 0;
    for (int i = 0; i < g_fbrowse.n; i++)
        if (!g_fbrowse.entries[i].is_dir && g_fbrowse.entries[i].format != FB_LIST) count++;
    if (count == 0) return;
    if (g_fbrowse.purpose == 0) pl_clear();
    int added = 0, first_added = -1;
    for (int i = 0; i < g_fbrowse.n; i++) {
        if (!g_fbrowse.entries[i].is_dir && g_fbrowse.entries[i].format != FB_LIST) {
            if (first_added < 0) first_added = g_pl.n;
            if (pl_append(g_fbrowse.entries[i].path)) added++;
        }
    }
    if (added > 0) pl_folder(g_fbrowse.dir, 0);   /* all of it, as the folder itself would add */
    pl_update_filter();
    if (added > 0) {
        char note[64];
        snprintf(note, sizeof(note), g_fbrowse.purpose == 0 ? "PLAYING %d TRACKS" : "%d ADDED", added);
        osd_show(note);
        if (g_fbrowse.purpose == 0 && first_added >= 0) {
            g_fbrowse.open = 0;
            pl_set_cur(first_added);
            if (engine_jump(first_added, 1)) g_eng.paused = 0;
        }
    }
}

void fbrowse_init(void) {
    if (g_fbrowse.dir[0]) return;
    const char *home = getenv("HOME");
    snprintf(g_fbrowse.dir, sizeof(g_fbrowse.dir), "%s", home ? home : ".");
}

void gui_file_browser(void) {
    const int ox = PANEL_X, oy = PANEL_Y;
    fb_clamp_scroll();
    gui_panel(ox + 12, oy + 132, 696, 178, C_PANEL, C_PANEL_HI, 8);

    char dir_utf8[256], heading[264];
    utf8_copy((const uint8_t *)g_fbrowse.dir, strlen(g_fbrowse.dir), dir_utf8, sizeof(dir_utf8));
    if (SMALL_W(dir_utf8) > 42 * 6) {
        /* Skip leading UTF-8 code points until tail fits in 39 columns */
        const char *p = dir_utf8;
        while (*p && SMALL_W(p) > 39 * 6) gui_utf8_next(&p);
        snprintf(heading, sizeof(heading), "...%s", p);
    } else {
        snprintf(heading, sizeof(heading), "%s", dir_utf8);
    }
    gui_heading(ox + 24, oy + 140, 400, g_fbrowse.purpose == 2 ? "MUSIC FOLDER" : g_fbrowse.purpose == 1 ? "ADD TRACKS" : "BROWSER", heading);

    int push = gui_button(&R_FB_UP, &BTN_DARK);
    gui_text(R_FB_UP.x + 8 + push, R_FB_UP.y + 4 + push, "UP", C_CYAN, 1);

    push = gui_button(&R_FB_HOME, &BTN_DARK);
    gui_text(R_FB_HOME.x + 6 + push, R_FB_HOME.y + 4 + push, "HOME", C_ICE, 1);

    const char *all_label = (g_fbrowse.purpose == 2) ? "ADD THIS" : (g_fbrowse.purpose == 1) ? "ADD ALL" : "PLAY ALL";
    push = gui_button(&R_FB_ALL, &BTN_DARK);
    gui_text(R_FB_ALL.x + (R_FB_ALL.w - TEXT_W(all_label, 1)) / 2 + push, R_FB_ALL.y + 4 + push, all_label, C_YELLOW, 1);

    push = gui_button(&R_FB_CLOSE, &BTN_DARK);
    gui_icon(&ICON_CLOSE, R_FB_CLOSE.x + 7 + push, R_FB_CLOSE.y + 3 + push, C_ICE, 2);

    gui_screen(ox + 22, oy + 156, 676, 148);

    if (g_fbrowse.n == 0 || (g_fb_err && g_fbrowse.n <= 1)) {
        const char *empty_msg = g_fb_err ? "CANNOT OPEN DIRECTORY (PERMISSION DENIED)" : "NO AUDIO FILES FOUND IN THIS DIRECTORY";
        if (g_fbrowse.n == 0) {
            gui_text(R_FB_LIST.x + (R_FB_LIST.w - TEXT_W(empty_msg, 1)) / 2, R_FB_LIST.y + 64, empty_msg, g_fb_err ? C_PINK : C_MUTED, 1);
            return;
        }
        gui_text(R_FB_LIST.x + (R_FB_LIST.w - TEXT_W(empty_msg, 1)) / 2, R_FB_LIST.y + 64, empty_msg, C_PINK, 1);
    }

    for (int r = 0; r < PL_ROWS && g_fbrowse.scroll + r < g_fbrowse.n; r++) {
        int idx = g_fbrowse.scroll + r;
        int y = R_FB_LIST.y + r * PL_ROW_H;
        const FBEntry *e = &g_fbrowse.entries[idx];
        GuiRect row = { R_FB_LIST.x, y, R_FB_LIST.w, PL_ROW_H };
        int here = gui_hover(&row), sel = (idx == g_fbrowse.sel);

        if (sel) gui_rect(row.x, y, row.w, PL_ROW_H, C_BLUE_LO);
        else if (here) gui_rect(row.x, y, row.w, PL_ROW_H, C_PANEL_HOV);

        if (sel) {
            gui_rect(row.x + 4, y + 3, 4, 8, C_YELLOW);
            gui_rect(row.x + 8, y + 5, 2, 4, C_YELLOW);
        }

        int chip_x = row.x + 16;
        if (e->is_dir) {
            gui_chip(chip_x, y + 1, "DIR", C_CYAN, 0);
        } else {
            gui_chip(chip_x, y + 1, e->format == FB_LIST ? "LIST" : FMT_NAME[e->format],
                     e->format == FB_LIST ? C_YELLOW : e->format == FMT_FLAC ? C_LIME : e->format == FMT_MP3 ? C_PINK : C_ICE, 0);
        }

        char sz_str[24] = "";
        int right = row.x + row.w - 4;
        if (!e->is_dir && e->size > 0) {
            fmt_size(sz_str, sizeof(sz_str), (double)e->size);
            gui_small(right - SMALL_W(sz_str), y + 4, sz_str, C_DIM);
            right -= SMALL_W(sz_str) + 8;
        }

        int name_x = chip_x + 44;
        char name_utf8[256];
        utf8_copy((const uint8_t *)e->name, strlen(e->name), name_utf8, sizeof(name_utf8));
        g_clip = (GuiRect){ name_x, y, right - name_x, PL_ROW_H };
        uint32_t name_col = e->is_dir ? (sel ? C_YELLOW : here ? C_WHITE : C_CYAN) : (sel ? C_YELLOW : here ? C_WHITE : C_ICE);
        gui_text(name_x, y + 3, name_utf8, name_col, 1);
        g_clip = FULL_CLIP;
    }

    if (g_fbrowse.n > PL_ROWS) {
        const GuiRect *b = &R_FB_BAR;
        gui_rect(b->x + 4, b->y, 4, b->h, C_SEG_OFF);
        int th = b->h * PL_ROWS / g_fbrowse.n;
        if (th < 10) th = 10;
        int ty = b->y + (b->h - th) * g_fbrowse.scroll / (g_fbrowse.n - PL_ROWS);
        gui_rect(b->x + 2, ty & ~1, 8, th, gui_hover(b) ? C_ICE : C_CYAN);
    }
}
