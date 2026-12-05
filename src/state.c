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

/* Remember the track, where it was, the volume and the modes. Written to a
 * temporary file and renamed over the old one, so it is never half written. */
void state_save(const Track *trk, double position) {
    char path[1100], tmp[1110], abs_path[PATH_MAX];
    if (!state_file(path, sizeof(path), 1)) return;
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "# MP3 player state, rewritten on every new track and when the player quits\n");
    pl_absolute(trk->path, abs_path, sizeof(abs_path));
    if (trk->path[0] && !strchr(abs_path, '\n'))
        fprintf(f, "file=%s\nposition=%.2f\n", abs_path, position);
    fprintf(f, "volume=%d\nmuted=%d\nrepeat=%s\nshuffle=%d\n", g_volume, g_muted, REPEAT_KEY[g_repeat], g_shuffle);
    fprintf(f, "eq_on=%d\neq_bands=%d,%d,%d,%d,%d\nreplaygain=%d\n",
            g_eq.enabled, g_eq.gain_db[0], g_eq.gain_db[1], g_eq.gain_db[2], g_eq.gain_db[3], g_eq.gain_db[4], g_replay_gain);
    if (fclose(f) == 0) rename(tmp, path);
    else                unlink(tmp);

    /* The list beside it, one path per line */
    char *slash = strrchr(path, '/');
    if (!slash) return;
    snprintf(slash + 1, sizeof(path) - (size_t)(slash + 1 - path), "playlist");
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    f = fopen(tmp, "w");
    if (!f) return;
    for (int i = 0; i < g_pl.n; i++)
        if (!strchr(g_pl.it[i].path, '\n')) fprintf(f, "%s\n", g_pl.it[i].path);
    if (fclose(f) == 0) rename(tmp, path);
    else                unlink(tmp);
}

/* The saved list, as it stood when the player last ran */
void pl_load_saved(void) {
    char path[1100], line[1100];
    if (!state_file(path, sizeof(path), 0)) return;
    char *slash = strrchr(path, '/');
    if (!slash) return;
    snprintf(slash + 1, sizeof(path) - (size_t)(slash + 1 - path), "playlist");
    FILE *f = fopen(path, "r");
    if (!f) return;
    pl_clear();
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] == '/') pl_append(line);
    }
    fclose(f);
}

/* Restore the volume and modes, and hand back the track and position to resume */
void state_load(char *file, size_t file_max, double *position) {
    char path[1100], line[1200];
    file[0] = '\0';
    *position = 0.0;
    if (!state_file(path, sizeof(path), 0)) return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *val = strchr(line, '=');
        if (line[0] == '#' || !val) continue;
        *val++ = '\0';
        if (!strcmp(line, "file"))          snprintf(file, file_max, "%s", val);
        else if (!strcmp(line, "position")) *position = atof(val);
        else if (!strcmp(line, "volume"))   g_volume = (atoi(val) < 0) ? 0 : (atoi(val) > 100) ? 100 : atoi(val);
        else if (!strcmp(line, "muted"))    g_muted = atoi(val) != 0;
        else if (!strcmp(line, "shuffle"))  g_shuffle = atoi(val) != 0;
        else if (!strcmp(line, "eq_on"))    g_eq.enabled = atoi(val) != 0;
        else if (!strcmp(line, "replaygain")) g_replay_gain = atoi(val) != 0;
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
