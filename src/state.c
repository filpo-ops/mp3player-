/* What is kept between runs in $XDG_CONFIG_HOME/mp3_player: volume, modes, equalizer, the last track and position, and the list */
#include "state.h"
#include "engine.h"
#include "playlist.h"
#include "sound.h"

/* The state file: $XDG_CONFIG_HOME (or ~/.config) /mp3_player/state, its folders
 * made first when create is set; 0 without a home */
static int state_file(char *out, size_t out_max, int create) {
    const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    char dir[1024];
    if (xdg && xdg[0] == '/') snprintf(dir, sizeof(dir), "%s", xdg);
    else if (home && home[0]) snprintf(dir, sizeof(dir), "%s/.config", home);
    else return 0;
    if (create) mkdir(dir, 0755);
    size_t len = strlen(dir);
    snprintf(dir + len, sizeof(dir) - len, "/mp3_player");
    if (create) mkdir(dir, 0755);
    snprintf(out, out_max, "%s/state", dir);
    return 1;
}

static FILE *atomic_open(const char *path, char *tmp, size_t tmp_max) {
    int n = snprintf(tmp, tmp_max, "%s.tmp.%ld", path, (long)getpid());
    if (n < 0 || (size_t)n >= tmp_max) return NULL;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) return NULL;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); unlink(tmp); return NULL; }
    return f;
}

static void atomic_finish(FILE *f, const char *tmp, const char *path) {
    int bad = ferror(f) || fflush(f) != 0 || fsync(fileno(f)) != 0;
    if (fclose(f) != 0 || bad || rename(tmp, path) != 0) unlink(tmp);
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
    fprintf(f, "crossfade=%d\n", g_eng.xfade);
    fprintf(f, "eq_on=%d\neq_bands=%d,%d,%d,%d,%d\nreplaygain=%d\n",
            g_eq.enabled, g_eq.gain_db[0], g_eq.gain_db[1], g_eq.gain_db[2], g_eq.gain_db[3], g_eq.gain_db[4], g_replay_gain);
    atomic_finish(f, tmp, path);

    /* The list beside it, one path per line (skip rewriting if unchanged for the same config path) */
    char *slash = strrchr(path, '/');
    if (!slash) return;
    snprintf(slash + 1, sizeof(path) - (size_t)(slash + 1 - path), "playlist");
    if (g_saved_pl_rev == g_pl.rev && !strcmp(g_saved_pl_path, path)) return;
    f = atomic_open(path, tmp, sizeof(tmp));
    if (!f) return;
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
        if (line[0] == '/') {
            if (cued) pl_append_cue(line, &cue);
            else      pl_append(line);
        }
        cued = 0;
    }
    fclose(f);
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
        else if (!strcmp(line, "eq_bands")) {
            sscanf(val, "%d,%d,%d,%d,%d", &g_eq.gain_db[0], &g_eq.gain_db[1], &g_eq.gain_db[2], &g_eq.gain_db[3], &g_eq.gain_db[4]);
            for (int b = 0; b < EQ_BANDS; b++) {
                if (g_eq.gain_db[b] < -12) g_eq.gain_db[b] = -12;
                if (g_eq.gain_db[b] > 12)  g_eq.gain_db[b] = 12;
            }
            g_eq.dirty = 1;
        }
        else if (!strcmp(line, "repeat"))
            for (int i = 0; i < 3; i++)
                if (!strcmp(val, REPEAT_KEY[i])) g_repeat = i;
    }
    fclose(f);
}
