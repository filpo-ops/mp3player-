/* What is kept between runs in $XDG_CONFIG_HOME/mp3_player: volume, modes, equalizer, theme, visualizer, speed, geometry, resume map, the last track and position, and the list */
#include "state.h"
#include "controls.h"
#include "cover.h"
#include "engine.h"
#include "gui.h"
#include "playlist.h"
#include "sound.h"
#include "tempo.h"

int g_win_pos_valid;
int g_win_x, g_win_y;
int g_saved_bar_mode;

/* A file of the player's in the folder $env names, or else in ~/<fallback> */
static int user_file(const char *env, const char *fallback, const char *name, char *out, size_t out_max, int create) {
    const char *xdg = getenv(env), *home = getenv("HOME");
    char dir[1024];
    if (xdg && xdg[0] == '/') snprintf(dir, sizeof(dir), "%s", xdg);
    else if (home && home[0]) snprintf(dir, sizeof(dir), "%s/%s", home, fallback);
    else return 0;
    if (create) mkdir(dir, 0755);
    size_t len = strlen(dir);
    snprintf(dir + len, sizeof(dir) - len, "/mp3_player");
    if (create) mkdir(dir, 0755);
    snprintf(out, out_max, "%s/%s", dir, name);
    return 1;
}

int config_file(const char *name, char *out, size_t out_max, int create) {
    return user_file("XDG_CONFIG_HOME", ".config", name, out, out_max, create);
}

int cache_file(const char *name, char *out, size_t out_max, int create) {
    return user_file("XDG_CACHE_HOME", ".cache", name, out, out_max, create);
}

static int state_file(char *out, size_t out_max, int create) {
    return config_file("state", out, out_max, create);
}

FILE *atomic_open(const char *path, char *tmp, size_t tmp_max) {
    int n = snprintf(tmp, tmp_max, "%s.tmp.%ld", path, (long)getpid());
    if (n < 0 || (size_t)n >= tmp_max) return NULL;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) return NULL;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); unlink(tmp); return NULL; }
    return f;
}

int atomic_finish(FILE *f, const char *tmp, const char *path) {
    int bad = ferror(f) || fflush(f) != 0 || fsync(fileno(f)) != 0;
    if (fclose(f) == 0 && !bad && rename(tmp, path) == 0) return 1;
    unlink(tmp);
    return 0;
}

/* The equalizer's bands, as key=5,3,0,... */
static void put_gains(FILE *f, const char *key, const int *gain_db) {
    fprintf(f, "%s=", key);
    for (int b = 0; b < EQ_BANDS; b++) fprintf(f, "%s%d", b ? "," : "", gain_db[b]);
    fputc('\n', f);
}

/* ... and back: how many there are, none if one of them is not a gain */
static int get_gains(const char *val, int gain_db[EQ_BANDS]) {
    int n = 0;
    while (n < EQ_BANDS) {
        char *end = NULL;
        long v = strtol(val, &end, 10);
        if (end == val || v < -12 || v > 12) return 0;
        gain_db[n++] = (int)v;
        if (*end != ',') return *end ? 0 : n;
        val = end + 1;
    }
    return 0;   /* more than there are bands */
}

static uint64_t g_saved_pl_rev = UINT64_MAX;
static char g_saved_pl_path[1100] = "";

/* Remember the track, where it was, the volume and the modes. Written to a
 * temporary file and renamed over the old one, so it is never half written. */
void state_save(const Track *trk, double position) {
    char path[1100], tmp[1132], abs_path[PATH_MAX];
    if (!state_file(path, sizeof(path), 1)) return;
    FILE *f = atomic_open(path, tmp, sizeof(tmp));
    if (!f) return;
    fprintf(f, "# MP3 player state, rewritten on every new track and when the player quits\n");
    pl_absolute(trk->path, abs_path, sizeof(abs_path));
    if (trk->path[0] && abs_path[0] && !strpbrk(abs_path, "\r\n")) {
        double pos = (isfinite(position) && position >= 0.0 && position < 1e9) ? position : 0.0;
        fprintf(f, "file=%s\nposition=%.2f\n", abs_path, pos);
    }
    if (trk->path[0] && pl_item_is(g_pl.cur, trk)) fprintf(f, "item=%d\n", g_pl.cur);   /* which, of a CUE sheet's tracks */
    fprintf(f, "volume=%d\nmuted=%d\nrepeat=%s\nshuffle=%d\n", g_volume, g_muted, REPEAT_KEY[g_repeat], g_shuffle);
    fprintf(f, "crossfade=%d\nspeed=%d\n", g_eng.xfade, g_eng.speed_step);
    fprintf(f, "eq_on=%d\nreplaygain=%d\n", g_eq.enabled, g_replay_gain);
    put_gains(f, "eq_bands", g_eq.gain_db);
    for (int i = 0; i < EQ_USER; i++) {
        char key[24];
        snprintf(key, sizeof(key), "eq_user%d", i + 1);
        if (g_eq_user[i].set) put_gains(f, key, g_eq_user[i].gain_db);
    }
    fprintf(f, "bar_mode=%d\nbig_cover=%d\ntheme=%s\nviz=%s\n",
            g_bar_mode ? 1 : 0, g_albumart.show_big ? 1 : 0,
            GUI_THEMES[g_theme_idx].key, VIZ_KEY[g_viz_mode]);
    if (g_win_pos_valid) fprintf(f, "win_pos=%d,%d\n", g_win_x, g_win_y);
    atomic_finish(f, tmp, path);

    /* The list beside it, one path per line (skip rewriting if unchanged for the same config path) */
    char *slash = strrchr(path, '/');
    if (!slash) return;
    snprintf(slash + 1, sizeof(path) - (size_t)(slash + 1 - path), "playlist");
    if (g_saved_pl_rev == g_pl.rev && !strcmp(g_saved_pl_path, path)) return;
    f = atomic_open(path, tmp, sizeof(tmp));
    if (!f) return;
    for (int i = 0; i < g_pl_folders.n; i++)
        if (!strpbrk(g_pl_folders.dir[i].path, "\r\n")) fprintf(f, "#folder\t%d\t%s\n", g_pl_folders.dir[i].deep, g_pl_folders.dir[i].path);
    for (int i = 0; i < g_pl_folders.out_n; i++)
        if (!strpbrk(g_pl_folders.out[i], "\r\n")) fprintf(f, "#out\t%s\n", g_pl_folders.out[i]);
    for (int i = 0; i < g_pl.n; i++) {
        const PlItem *it = &g_pl.it[i];
        if (strpbrk(it->path, "\r\n")) continue;
        /* A CUE sheet's track: a line before it with the stretch and the names */
        if (it->cue) {
            if (strpbrk(it->cue->sheet, "\t\r\n")) continue;
            fprintf(f, "#cue\t%d\t%d\t%d\t%s\t%s\t%s\t%s\n", it->cue->start, it->cue->end, it->cue->number,
                    it->cue->sheet, it->cue->album, it->cue->performer, it->cue->title);
        }
        fprintf(f, "%s\n", it->path);
    }
    atomic_finish(f, tmp, path);
    g_saved_pl_rev = g_pl.rev;
    snprintf(g_saved_pl_path, sizeof(g_saved_pl_path), "%s", path);
}

/* The saved list, as it stood when the player last ran */
void pl_load_saved(void) {
    char path[1100], line[PATH_MAX + 512], sheet[PATH_MAX];
    if (!state_file(path, sizeof(path), 0)) return;
    char *slash = strrchr(path, '/');
    if (!slash) return;
    snprintf(slash + 1, sizeof(path) - (size_t)(slash + 1 - path), "playlist");
    FILE *f = fopen(path, "r");
    if (!f) return;
    pl_clear();
    PlCue cue;
    int cued = 0;
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (!strncmp(line, "#cue\t", 5)) {
            /* start, end, number, sheet, album, performer, title: tab-separated */
            char *field[7], *p = line + 5;
            int k = 0;
            for (; k < 7 && p; k++) {
                field[k] = p;
                p = strchr(p, '\t');
                if (p) *p++ = '\0';
            }
            memset(&cue, 0, sizeof(cue));
            cued = (k == 7);
            if (cued) {
                cue.start = atoi(field[0]);
                cue.end = atoi(field[1]);
                cue.number = atoi(field[2]);
                if (cue.start < 0 || (cue.end >= 0 && cue.end <= cue.start)) { cued = 0; continue; }
                snprintf(cue.album, sizeof(cue.album), "%.*s", (int)sizeof(cue.album) - 1, field[4]);
                snprintf(cue.performer, sizeof(cue.performer), "%.*s", (int)sizeof(cue.performer) - 1, field[5]);
                snprintf(cue.title, sizeof(cue.title), "%.*s", (int)sizeof(cue.title) - 1, field[6]);
                snprintf(sheet, sizeof(sheet), "%s", field[3]);
                cue.sheet = sheet;
            }
            continue;
        }
        /* its folders, and what was taken out of them; before the tracks */
        if (!strncmp(line, "#folder\t", 8) && (line[8] == '0' || line[8] == '1') && line[9] == '\t' && line[10] == '/')
            pl_folder(line + 10, line[8] == '1');
        else if (!strncmp(line, "#out\t/", 6)) pl_leave_out(line + 5);
        else if (line[0] == '/') {
            if (cued) pl_append_cue(line, &cue);
            else      pl_append(line);
        }
        cued = 0;
    }
    fclose(f);
    g_pl_folders.unseen = g_pl_folders.n > 0;
}

/* Restore the volume and modes, and hand back the track and position to resume */
void state_load(char *file, size_t file_max, double *position, int *item) {
    char path[1100], line[PATH_MAX + 512];
    file[0] = '\0';
    *position = 0.0;
    *item = -1;
    if (!state_file(path, sizeof(path), 0)) return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *val = strchr(line, '=');
        if (line[0] == '#' || !val) continue;
        *val++ = '\0';
        if (!strcmp(line, "file"))          snprintf(file, file_max, "%s", val);
        else if (!strcmp(line, "position")) {
            char *endp = NULL;
            double v = strtod(val, &endp);
            *position = (endp != val && isfinite(v) && v >= 0.0 && v < 1e9) ? v : 0.0;
        }
        else if (!strcmp(line, "item"))     *item = atoi(val);
        else if (!strcmp(line, "volume"))   g_volume = (atoi(val) < 0) ? 0 : (atoi(val) > 100) ? 100 : atoi(val);
        else if (!strcmp(line, "muted"))    g_muted = atoi(val) != 0;
        else if (!strcmp(line, "shuffle"))  g_shuffle = atoi(val) != 0;
        else if (!strcmp(line, "eq_on"))    g_eq.enabled = atoi(val) != 0;
        else if (!strcmp(line, "replaygain")) { int v = atoi(val); g_replay_gain = (v < 0) ? 0 : (v > 2) ? 2 : v; }
        else if (!strcmp(line, "crossfade")) g_eng.xfade = (atoi(val) / 2 * 2 < 0) ? 0 : (atoi(val) / 2 * 2 > 8) ? 8 : atoi(val) / 2 * 2;
        else if (!strcmp(line, "speed")) {
            int s = atoi(val);
            if (s < -TEMPO_NORMAL) s = -TEMPO_NORMAL;
            if (s >= TEMPO_STEPS - TEMPO_NORMAL) s = TEMPO_STEPS - TEMPO_NORMAL - 1;
            g_eng.speed_step = s;
        }
        else if (!strcmp(line, "bar_mode"))  g_saved_bar_mode = atoi(val) != 0;
        else if (!strcmp(line, "big_cover")) g_albumart.show_big = atoi(val) != 0;
        else if (!strcmp(line, "theme"))     gui_set_theme(gui_theme_by_key(val));
        else if (!strcmp(line, "viz"))       g_viz_mode = viz_mode_by_key(val);
        else if (!strcmp(line, "win_pos")) {
            int wx = 0, wy = 0;
            if (sscanf(val, "%d,%d", &wx, &wy) == 2 && wx >= -4096 && wx <= 16384 && wy >= -4096 && wy <= 16384) {
                g_win_x = wx;
                g_win_y = wy;
                g_win_pos_valid = 1;
            }
        }
        else if (!strcmp(line, "eq_bands")) {
            int gains[EQ_BANDS], n = get_gains(val, gains);
            if (n == EQ_BANDS)          eq_set_all(gains);
            else if (n == EQ_OLD_BANDS) eq_set_old(gains);   /* from before there were ten */
        }
        else if (!strncmp(line, "eq_user", 7)) {
            int slot = atoi(line + 7) - 1, gains[EQ_BANDS];
            if (slot >= 0 && slot < EQ_USER && get_gains(val, gains) == EQ_BANDS) {
                memcpy(g_eq_user[slot].gain_db, gains, sizeof(gains));
                g_eq_user[slot].set = 1;
            }
        }
        else if (!strcmp(line, "repeat"))
            for (int i = 0; i < 3; i++)
                if (!strcmp(val, REPEAT_KEY[i])) g_repeat = i;
    }
    fclose(f);
}

/* Per-file resume map ($XDG_CONFIG_HOME/mp3_player/resume), LRU-capped at 256 entries */
#define RESUME_MAX_ENTRIES 256

typedef struct {
    double pos;
    char path[PATH_MAX];
} ResumeEntry;

static int resume_load_all(const char *rpath, ResumeEntry *entries, int cap) {
    FILE *f = fopen(rpath, "r");
    if (!f) return 0;
    int n = 0;
    char line[PATH_MAX + 64];
    while (n < cap && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *tab = strchr(line, '\t');
        if (!tab || tab == line || tab[1] != '/') continue;
        *tab = '\0';
        char *endp = NULL;
        double pos = strtod(line, &endp);
        if (endp == line || !isfinite(pos) || pos <= 0.0 || pos >= 1e9) continue;
        entries[n].pos = pos;
        snprintf(entries[n].path, sizeof(entries[n].path), "%s", tab + 1);
        n++;
    }
    fclose(f);
    return n;
}

void state_resume_put(const char *path, double position, double duration) {
    if (!path || !path[0] || !isfinite(duration) || duration < RESUME_MIN_DURATION) return;
    char abs_path[PATH_MAX], rpath[1100], tmp[1132];
    pl_absolute(path, abs_path, sizeof(abs_path));
    if (!abs_path[0] || strpbrk(abs_path, "\t\r\n")) return;
    if (!config_file("resume", rpath, sizeof(rpath), 1)) return;

    ResumeEntry *entries = (ResumeEntry *)calloc(RESUME_MAX_ENTRIES, sizeof(ResumeEntry));
    if (!entries) return;
    int n = resume_load_all(rpath, entries, RESUME_MAX_ENTRIES);

    /* Remove any existing entry for this file */
    int out_n = 0;
    for (int i = 0; i < n; i++) {
        if (strcmp(entries[i].path, abs_path) != 0) entries[out_n++] = entries[i];
    }

    int keep = isfinite(position) && position >= 10.0 && position < duration - 15.0;
    FILE *f = atomic_open(rpath, tmp, sizeof(tmp));
    if (f) {
        int written = 0;
        if (keep) {
            fprintf(f, "%.2f\t%s\n", position, abs_path);
            written++;
        }
        for (int i = 0; i < out_n && written < RESUME_MAX_ENTRIES; i++, written++)
            fprintf(f, "%.2f\t%s\n", entries[i].pos, entries[i].path);
        atomic_finish(f, tmp, rpath);
    }
    free(entries);
}

double state_resume_get(const char *path) {
    if (!path || !path[0]) return 0.0;
    char abs_path[PATH_MAX], rpath[1100];
    pl_absolute(path, abs_path, sizeof(abs_path));
    if (!abs_path[0] || !config_file("resume", rpath, sizeof(rpath), 0)) return 0.0;
    FILE *f = fopen(rpath, "r");
    if (!f) return 0.0;
    double found = 0.0;
    char line[PATH_MAX + 64];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *tab = strchr(line, '\t');
        if (!tab || tab == line) continue;
        if (strcmp(tab + 1, abs_path) != 0) continue;
        *tab = '\0';
        char *endp = NULL;
        double pos = strtod(line, &endp);
        if (endp != line && isfinite(pos) && pos > 0.0 && pos < 1e9) found = pos;
        break;
    }
    fclose(f);
    return found;
}
