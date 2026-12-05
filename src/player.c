/*
 * ISO/IEC 11172-3 From-Scratch MP3 Decoder & Zero-Library Graphical Player
 * Plays and converts MP3, WAV, AIFF and FLAC: every decoder and encoder (MP3 included) is here
 * Draws its own window over the raw X11 protocol (Xorg, or XWayland under Wayland); no args needed
 *
 * Compile: gcc src/player.c -o mp3_player -lm -O2 -pthread
 * Run:     ./mp3_player [file.mp3|.flac|.wav|.aiff]   (one file: it and its folder; no file: the last track, paused where it stopped)
 *          ./mp3_player a.flac b.mp3 some/folder ...  (a playlist of exactly these)
 * Convert: ./mp3_player --convert in.flac out.mp3 [kbps]   (output format from the extension)
 * Test:    ./mp3_player --decode in.mp3 out.raw   (headless, raw s16le PCM)
 */

#include "common.h"

/* module headers */
#include "tags.h"
#include "mp3dec.h"
#include "filterbank.h"
#include "track.h"
#include "bitwriter.h"
#include "flacenc.h"
#include "mp3enc.h"
#include "writer.h"
#include "convert.h"
#include "audio_out.h"
#include "sound.h"
#include "engine.h"
#include "gui.h"
#include "art.h"
#include "controls.h"
#include "image.h"
#include "cover.h"
#include "playlist.h"
#include "plpanel.h"
#include "browser.h"
#include "panels.h"
#include "screen.h"
#include "input.h"
#include "x11.h"




/* ============================================================================
 * TRACK LOADING, SEEKING & MAIN LOOP
 * ============================================================================ */

/* Headless decode of any supported file to raw s16le PCM */
static int decode_to_file(const char *in_path, const char *out_path) {
    Track trk;
    memset(&trk, 0, sizeof(trk));
    if (!load_track(in_path, &trk)) { fprintf(stderr, "cannot load %s\n", in_path); return 1; }
    FILE *out = fopen(out_path, "wb");
    if (!out) { fprintf(stderr, "cannot write %s\n", out_path); track_free(&trk); return 1; }
    Mp3Decoder *dec = (Mp3Decoder *)calloc(1, sizeof(Mp3Decoder));
    static int32_t blk[1152 * 2];
    int16_t pcm[1152 * 2];
    for (int i = 0; i < trk.total_frames; i++) {
        int n = track_read_block(&trk, dec, i, blk);
        for (int k = 0; k < n * trk.channels; k++) pcm[k] = (int16_t)to16(blk[k]);
        fwrite(pcm, sizeof(int16_t), (size_t)n * trk.channels, out);
    }
    fprintf(stderr, "%s: %s, %ld samples, %d Hz, %d ch\n", trk.title, trk.kind, trk.total_samples,
            trk.sample_rate, trk.channels);
    fclose(out);
    free(dec);
    track_free(&trk);
    return 0;
}

/* Headless conversion: the output format follows the output file's extension */
static int convert_cli(const char *in_path, const char *out_path, int kbps) {
    int format = format_from_path(out_path);
    if (format < 0) { fprintf(stderr, "unknown output format: use .mp3 .wav .aiff or .flac\n"); return 1; }
    int valid = 0;
    for (int b = 1; b < 15; b++) valid |= (BITRATE_TAB[b] == kbps);
    if (format == FMT_MP3 && !valid) { fprintf(stderr, "MP3 bitrates: 32 40 48 56 64 80 96 112 128 160 192 224 256 320\n"); return 1; }
    char err[96] = "";
    double t0 = now_seconds();
    if (!convert_file(in_path, out_path, format, kbps, -1, err, sizeof(err))) {
        fprintf(stderr, "%s -> %s: %s\n", in_path, out_path, err);
        return 1;
    }
    struct stat in_st, out_st;
    if (stat(in_path, &in_st) == 0 && stat(out_path, &out_st) == 0)
        fprintf(stderr, "%s -> %s: %.1f MB -> %.1f MB (%.0f%%) in %.1f s\n", in_path, out_path,
                in_st.st_size / 1048576.0, out_st.st_size / 1048576.0,
                100.0 * out_st.st_size / (in_st.st_size ? in_st.st_size : 1), now_seconds() - t0);
    return 0;
}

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
static void state_save(const Track *trk, double position) {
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
static void pl_load_saved(void) {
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
static void state_load(char *file, size_t file_max, double *position) {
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

/* Native desktop file dialog run as a child process and polled without blocking,
 * so playback and the window keep running while the dialog is open. With multi
 * set it allows several files, printed one per line. */
enum { PICK_OPEN, PICK_CONVERT, PICK_ADD };
typedef struct {
    pid_t pid;
    int fd, len, multi, purpose;
    char out[65536];
} FilePicker;

static void picker_open(FilePicker *pk, int multi, int purpose) {
    if (pk->pid > 0) return;
    pk->purpose = purpose;
    int fds[2];
    if (pipe(fds) < 0) return;
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return; }
    if (pid == 0) {
        dup2(fds[1], STDOUT_FILENO);
        close(fds[0]);
        close(fds[1]);
        /* exec replaces the shell, so killing pid closes the dialog itself; zenity's
         * separator is a quoted newline */
        char cmd[1024];
        snprintf(cmd, sizeof(cmd),
                 "exec 2>/dev/null; "
                 "if command -v kdialog >/dev/null; then exec kdialog --getopenfilename \"$HOME\" 'Audio (%s)'%s; "
                 "elif command -v zenity >/dev/null; then exec zenity --file-selection%s --file-filter='Audio | %s'; fi",
                 "*.mp3 *.flac *.wav *.aif *.aiff *.MP3 *.FLAC *.WAV *.AIF *.AIFF", multi ? " --multiple --separate-output" : "",
                 multi ? " --multiple --separator='\n'" : "", "*.mp3 *.flac *.wav *.aif *.aiff *.MP3 *.FLAC *.WAV *.AIF *.AIFF");
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    close(fds[1]);
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL, 0) | O_NONBLOCK);
    pk->pid = pid;
    pk->fd = fds[0];
    pk->len = 0;
    pk->multi = multi;
}

static void picker_finish(FilePicker *pk) {
    close(pk->fd);
    waitpid(pk->pid, NULL, 0);
    pk->pid = 0;
    pk->fd = -1;
}

/* Returns 1 once the dialog has closed with something chosen: pk->out then holds
 * the path (or, for multi, the paths one per line) */
static int picker_poll(FilePicker *pk) {
    if (pk->pid <= 0) return 0;
    for (;;) {
        ssize_t r = read(pk->fd, pk->out + pk->len, sizeof(pk->out) - 1 - pk->len);
        if (r > 0 && pk->len + r < (int)sizeof(pk->out) - 1) { pk->len += (int)r; continue; }
        if (r < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
        if (r > 0) pk->len += (int)r;
        break; /* EOF: the dialog closed */
    }
    picker_finish(pk);
    pk->out[pk->len] = '\0';
    if (!pk->multi) pk->out[strcspn(pk->out, "\r\n")] = '\0';
    return pk->out[0] != '\0' && pk->out[0] != '\n';
}

static void picker_cancel(FilePicker *pk) {
    if (pk->pid <= 0) return;
    kill(pk->pid, SIGTERM);
    picker_finish(pk);
}

static volatile sig_atomic_t g_quit = 0;

static void on_signal(int sig) {
    (void)sig;
    g_quit = 1;
}

/* ============================================================================
 * DESKTOP MEDIA CONTROL: MPRIS OVER A RAW D-BUS SOCKET
 * ============================================================================
 * This is what makes the keyboard's media keys work from anywhere and puts the
 * track in the desktop's media widget. D-Bus is one more binary protocol over a
 * Unix socket, spoken here the same way as X11. All of it runs on the window
 * thread. */

#define DBUS_BUF 65536
typedef struct { uint8_t b[DBUS_BUF]; size_t n; int over; } DBuf;

static struct {
    int fd;
    uint32_t serial;
    uint8_t in[262144];
    size_t in_len, skip;
    uint32_t got_reply_serial, got_reply_value; /* for the handshake's method calls */
    int last_paused, last_volume, last_repeat, last_shuffle, last_n;
    unsigned last_track;
    int synced;
} g_bus = { .fd = -1 };

static char g_mpris_art[1200];  /* mpris:artUrl of the current track */
static int g_mpris_raise;       /* the desktop asked to bring the window up */
static double g_seek_to = -1.0; /* seconds, set by Seek / SetPosition */
static char g_open_uri_path[1024];

static void db_pad(DBuf *d, size_t a) {
    while (d->n % a) {
        if (d->n >= DBUS_BUF) { d->over = 1; return; }
        d->b[d->n++] = 0;
    }
}
static void db_raw(DBuf *d, const void *p, size_t n) {
    if (n > DBUS_BUF - d->n) { d->over = 1; return; }
    memcpy(d->b + d->n, p, n);
    d->n += n;
}
static void db_u8(DBuf *d, uint8_t v) { db_raw(d, &v, 1); }
static void db_u32(DBuf *d, uint32_t v) { db_pad(d, 4); db_raw(d, &v, 4); }
static void db_i64(DBuf *d, int64_t v) { db_pad(d, 8); db_raw(d, &v, 8); }
static void db_f64(DBuf *d, double v) { db_pad(d, 8); db_raw(d, &v, 8); }
static void db_str(DBuf *d, const char *s) {
    uint32_t n = (uint32_t)strlen(s);
    db_u32(d, n);
    db_raw(d, s, n + 1);
}
static void db_sig(DBuf *d, const char *s) {
    db_u8(d, (uint8_t)strlen(s));
    db_raw(d, s, strlen(s) + 1);
}
/* An array: begin returns where its length goes; the length excludes the padding
 * in front of the first element */
static size_t db_array_begin(DBuf *d, size_t elem_align, size_t *start) {
    db_u32(d, 0);
    size_t at = d->n - 4;
    db_pad(d, elem_align);
    *start = d->n;
    return at;
}
static void db_array_end(DBuf *d, size_t at, size_t start) {
    if (d->over) return;
    uint32_t len = (uint32_t)(d->n - start);
    memcpy(d->b + at, &len, 4);
}
/* Entries of an a{sv} dictionary, each a string key and a variant */
static void db_key(DBuf *d, const char *key, const char *sig) {
    db_pad(d, 8);
    db_str(d, key);
    db_sig(d, sig);
}
static void db_kv_str(DBuf *d, const char *key, const char *v) { db_key(d, key, "s"); db_str(d, v); }
static void db_kv_obj(DBuf *d, const char *key, const char *v) { db_key(d, key, "o"); db_str(d, v); }
static void db_kv_i64(DBuf *d, const char *key, int64_t v) { db_key(d, key, "x"); db_i64(d, v); }
static void db_kv_i32(DBuf *d, const char *key, int32_t v) { db_key(d, key, "i"); db_u32(d, (uint32_t)v); }
static void db_kv_as1(DBuf *d, const char *key, const char *v) {
    db_key(d, key, "as");
    size_t start, at = db_array_begin(d, 4, &start);
    db_str(d, v);
    db_array_end(d, at, start);
}

static void bus_close(void) {
    if (g_bus.fd >= 0) close(g_bus.fd);
    g_bus.fd = -1;
}

/* type: 1 method call, 2 return, 3 error, 4 signal. Unused strings are NULL. */
static uint32_t bus_send(int type, const char *path, const char *iface, const char *member, const char *dest,
                         uint32_t reply_serial, const char *err, const char *sig, const DBuf *body) {
    if (g_bus.fd < 0) return 0;
    static DBuf h;
    h.n = 0;
    h.over = 0;
    uint32_t serial = ++g_bus.serial;
    db_u8(&h, 'l');
    db_u8(&h, (uint8_t)type);
    db_u8(&h, 0);
    db_u8(&h, 1);
    db_u32(&h, body ? (uint32_t)body->n : 0);
    db_u32(&h, serial);
    size_t start, at = db_array_begin(&h, 8, &start);
#define BUS_FIELD_STR(code, sigc, val) do { db_pad(&h, 8); db_u8(&h, code); db_sig(&h, sigc); db_str(&h, val); } while (0)
    if (path) BUS_FIELD_STR(1, "o", path);
    if (iface) BUS_FIELD_STR(2, "s", iface);
    if (member) BUS_FIELD_STR(3, "s", member);
    if (err) BUS_FIELD_STR(4, "s", err);
    if (reply_serial) { db_pad(&h, 8); db_u8(&h, 5); db_sig(&h, "u"); db_u32(&h, reply_serial); }
    if (dest) BUS_FIELD_STR(6, "s", dest);
    if (sig && sig[0]) { db_pad(&h, 8); db_u8(&h, 8); db_sig(&h, "g"); db_sig(&h, sig); }
#undef BUS_FIELD_STR
    db_array_end(&h, at, start);
    db_pad(&h, 8);
    if (h.over || (body && body->over)) return 0;
    for (int part = 0; part < 2; part++) {
        const uint8_t *p = part ? (body ? body->b : NULL) : h.b;
        size_t left = part ? (body ? body->n : 0) : h.n;
        while (left > 0) {
            ssize_t r = send(g_bus.fd, p, left, MSG_NOSIGNAL);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) { bus_close(); return 0; } /* a send timeout too: better no media keys than a stuck window */
            p += r;
            left -= (size_t)r;
        }
    }
    return serial;
}

/* The track's D-Bus object path, or the spec's "no track" */
static void mpris_track_id(char *out, size_t max) {
    if (g_eng.trk.path[0]) snprintf(out, max, "/org/mpris/MediaPlayer2/track/%u", g_eng.serial);
    else snprintf(out, max, "/org/mpris/MediaPlayer2/TrackList/NoTrack");
}

/* A path as a file:// URL, percent-encoded */
static void file_url(const char *path, char *out, size_t max) {
    size_t n = (size_t)snprintf(out, max, "file://");
    for (const unsigned char *p = (const unsigned char *)path; *p && n + 4 < max; p++) {
        int safe = (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || strchr("/-_.~", *p);
        if (safe) out[n++] = (char)*p;
        else n += (size_t)snprintf(out + n, max - n, "%%%02X", *p);
    }
    out[n] = '\0';
}

static double mpris_position_us(void) {
    const Track *t = &g_eng.trk;
    if (t->sample_rate <= 0) return 0.0;
    double samples = (double)g_eng.cur_frame * 1152.0 - (double)t->skip_start;
    return (samples > 0) ? samples * 1e6 / t->sample_rate : 0.0;
}

static void mpris_put_metadata(DBuf *d) {
    const Track *t = &g_eng.trk;
    char id[64], text[320], url[3200];
    mpris_track_id(id, sizeof(id));
    db_sig(d, "a{sv}");
    size_t start, at = db_array_begin(d, 8, &start);
    db_kv_obj(d, "mpris:trackid", id);
    if (t->path[0]) {
        db_kv_i64(d, "mpris:length", (int64_t)((double)t->total_samples * 1e6 / t->sample_rate));
        if (t->tags.title[0]) {
            db_kv_str(d, "xesam:title", t->tags.title);
        } else {
            const char *base = strrchr(t->path, '/');
            base = base ? base + 1 : t->path;
            utf8_copy((const uint8_t *)base, strlen(base), text, sizeof(text));
            char *dot = strrchr(text, '.');
            if (dot && dot != text) *dot = '\0';
            db_kv_str(d, "xesam:title", text);
        }
        if (t->tags.artist[0]) db_kv_as1(d, "xesam:artist", t->tags.artist);
        if (t->tags.album[0]) db_kv_str(d, "xesam:album", t->tags.album);
        if (t->tags.track_no > 0) db_kv_i32(d, "xesam:trackNumber", t->tags.track_no);
        file_url(t->path, url, sizeof(url));
        db_kv_str(d, "xesam:url", url);
        if (g_mpris_art[0]) db_kv_str(d, "mpris:artUrl", g_mpris_art);
    }
    db_array_end(d, at, start);
}

/* The value of one property as a variant; 0 when there is no such property */
static int mpris_put_prop(DBuf *d, const char *name) {
#define PROP_B(n, v) if (!strcmp(name, n)) { db_sig(d, "b"); db_u32(d, (v) ? 1 : 0); return 1; }
#define PROP_S(n, v) if (!strcmp(name, n)) { db_sig(d, "s"); db_str(d, v); return 1; }
#define PROP_D(n, v) if (!strcmp(name, n)) { db_sig(d, "d"); db_f64(d, v); return 1; }
    /* org.mpris.MediaPlayer2 */
    PROP_B("CanQuit", 1)
    PROP_B("CanRaise", 1)
    PROP_B("HasTrackList", 0)
    PROP_S("Identity", "MP3 Player")
    if (!strcmp(name, "SupportedUriSchemes") || !strcmp(name, "SupportedMimeTypes")) {
        static const char *const MIME[] = { "audio/mpeg", "audio/flac", "audio/x-flac", "audio/wav", "audio/x-wav", "audio/aiff", "audio/x-aiff" };
        db_sig(d, "as");
        size_t start, at = db_array_begin(d, 4, &start);
        if (name[9] == 'U') db_str(d, "file");
        else for (size_t i = 0; i < sizeof(MIME) / sizeof(MIME[0]); i++) db_str(d, MIME[i]);
        db_array_end(d, at, start);
        return 1;
    }
    /* org.mpris.MediaPlayer2.Player */
    int have = g_eng.trk.path[0] != '\0';
    PROP_S("PlaybackStatus", g_eng.paused ? "Paused" : "Playing")
    PROP_S("LoopStatus", g_repeat == REPEAT_ONE ? "Track" : g_repeat == REPEAT_ALL ? "Playlist" : "None")
    PROP_D("Rate", 1.0)
    PROP_D("MinimumRate", 1.0)
    PROP_D("MaximumRate", 1.0)
    PROP_B("Shuffle", g_shuffle)
    PROP_D("Volume", g_muted ? 0.0 : g_volume / 100.0)
    PROP_B("CanGoNext", g_pl.n > 0)
    PROP_B("CanGoPrevious", g_pl.n > 0)
    PROP_B("CanPlay", 1)
    PROP_B("CanPause", 1)
    PROP_B("CanSeek", have)
    PROP_B("CanControl", 1)
    if (!strcmp(name, "Position")) { db_sig(d, "x"); db_i64(d, (int64_t)mpris_position_us()); return 1; }
    if (!strcmp(name, "Metadata")) { mpris_put_metadata(d); return 1; }
#undef PROP_B
#undef PROP_S
#undef PROP_D
    return 0;
}

static const char *const MPRIS_ROOT_PROPS[] = { "CanQuit", "CanRaise", "HasTrackList", "Identity", "SupportedUriSchemes", "SupportedMimeTypes", NULL };
static const char *const MPRIS_PLAYER_PROPS[] = {
    "PlaybackStatus", "LoopStatus", "Rate", "MinimumRate", "MaximumRate", "Shuffle", "Volume", "CanGoNext", "CanGoPrevious",
    "CanPlay", "CanPause", "CanSeek", "CanControl", "Position", "Metadata", NULL
};
#define MPRIS_ROOT "org.mpris.MediaPlayer2"
#define MPRIS_PLAYER "org.mpris.MediaPlayer2.Player"
#define DBUS_PROPS "org.freedesktop.DBus.Properties"
#define MPRIS_PATH "/org/mpris/MediaPlayer2"

static const char MPRIS_XML[] =
    "<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\" "
    "\"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n<node>"
    "<interface name=\"org.freedesktop.DBus.Introspectable\"><method name=\"Introspect\"><arg type=\"s\" direction=\"out\"/></method></interface>"
    "<interface name=\"" DBUS_PROPS "\">"
    "<method name=\"Get\"><arg type=\"s\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/><arg type=\"v\" direction=\"out\"/></method>"
    "<method name=\"GetAll\"><arg type=\"s\" direction=\"in\"/><arg type=\"a{sv}\" direction=\"out\"/></method>"
    "<method name=\"Set\"><arg type=\"s\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/><arg type=\"v\" direction=\"in\"/></method>"
    "<signal name=\"PropertiesChanged\"><arg type=\"s\"/><arg type=\"a{sv}\"/><arg type=\"as\"/></signal></interface>"
    "<interface name=\"" MPRIS_ROOT "\"><method name=\"Raise\"/><method name=\"Quit\"/>"
    "<property name=\"CanQuit\" type=\"b\" access=\"read\"/><property name=\"CanRaise\" type=\"b\" access=\"read\"/>"
    "<property name=\"HasTrackList\" type=\"b\" access=\"read\"/><property name=\"Identity\" type=\"s\" access=\"read\"/>"
    "<property name=\"SupportedUriSchemes\" type=\"as\" access=\"read\"/><property name=\"SupportedMimeTypes\" type=\"as\" access=\"read\"/></interface>"
    "<interface name=\"" MPRIS_PLAYER "\"><method name=\"Next\"/><method name=\"Previous\"/><method name=\"Pause\"/>"
    "<method name=\"PlayPause\"/><method name=\"Stop\"/><method name=\"Play\"/>"
    "<method name=\"Seek\"><arg type=\"x\" direction=\"in\"/></method>"
    "<method name=\"SetPosition\"><arg type=\"o\" direction=\"in\"/><arg type=\"x\" direction=\"in\"/></method>"
    "<method name=\"OpenUri\"><arg type=\"s\" direction=\"in\"/></method>"
    "<signal name=\"Seeked\"><arg type=\"x\"/></signal>"
    "<property name=\"PlaybackStatus\" type=\"s\" access=\"read\"/><property name=\"LoopStatus\" type=\"s\" access=\"readwrite\"/>"
    "<property name=\"Rate\" type=\"d\" access=\"readwrite\"/><property name=\"Shuffle\" type=\"b\" access=\"readwrite\"/>"
    "<property name=\"Metadata\" type=\"a{sv}\" access=\"read\"/><property name=\"Volume\" type=\"d\" access=\"readwrite\"/>"
    "<property name=\"Position\" type=\"x\" access=\"read\"/><property name=\"MinimumRate\" type=\"d\" access=\"read\"/>"
    "<property name=\"MaximumRate\" type=\"d\" access=\"read\"/><property name=\"CanGoNext\" type=\"b\" access=\"read\"/>"
    "<property name=\"CanGoPrevious\" type=\"b\" access=\"read\"/><property name=\"CanPlay\" type=\"b\" access=\"read\"/>"
    "<property name=\"CanPause\" type=\"b\" access=\"read\"/><property name=\"CanSeek\" type=\"b\" access=\"read\"/>"
    "<property name=\"CanControl\" type=\"b\" access=\"read\"/></interface></node>";

/* Reading a message body: every read checks the bounds */
typedef struct { const uint8_t *b; size_t n, pos; int bad; } BusRd;

static void rd_align(BusRd *r, size_t a) {
    r->pos = (r->pos + a - 1) & ~(a - 1);
    if (r->pos > r->n) r->bad = 1;
}
static uint32_t rd_u32(BusRd *r) {
    rd_align(r, 4);
    if (r->bad || r->pos + 4 > r->n) { r->bad = 1; return 0; }
    uint32_t v;
    memcpy(&v, r->b + r->pos, 4);
    r->pos += 4;
    return v;
}
static int64_t rd_i64(BusRd *r) {
    rd_align(r, 8);
    if (r->bad || r->pos + 8 > r->n) { r->bad = 1; return 0; }
    int64_t v;
    memcpy(&v, r->b + r->pos, 8);
    r->pos += 8;
    return v;
}
static double rd_f64(BusRd *r) {
    int64_t v = rd_i64(r);
    double d;
    memcpy(&d, &v, 8);
    return d;
}
static const char *rd_str(BusRd *r) {
    uint32_t len = rd_u32(r);
    if (r->bad || len >= r->n - r->pos || r->b[r->pos + len]) { r->bad = 1; return ""; }
    const char *s = (const char *)r->b + r->pos;
    r->pos += (size_t)len + 1;
    return s;
}
static const char *rd_sig(BusRd *r) {
    if (r->pos >= r->n) { r->bad = 1; return ""; }
    size_t len = r->b[r->pos++];
    if (len >= r->n - r->pos || r->b[r->pos + len]) { r->bad = 1; return ""; }
    const char *s = (const char *)r->b + r->pos;
    r->pos += len + 1;
    return s;
}

static void mpris_method(const char *member, const char *sig, const char *sender, uint32_t serial, int no_reply, BusRd *r) {
    static DBuf body;
    body.n = 0;
    body.over = 0;
    const char *out_sig = NULL, *err = NULL;
    if (!strcmp(member, "Ping")) {
        /* org.freedesktop.DBus.Peer */
    } else if (!strcmp(member, "GetMachineId")) {
        char id[64] = "00000000000000000000000000000000";
        FILE *f = fopen("/etc/machine-id", "r");
        if (f) { if (!fgets(id, sizeof(id), f)) id[0] = '\0'; fclose(f); }
        id[strcspn(id, "\r\n")] = '\0';
        db_str(&body, id);
        out_sig = "s";
    } else if (!strcmp(member, "Introspect")) {
        db_str(&body, MPRIS_XML);
        out_sig = "s";
    } else if (!strcmp(member, "Get") && !strcmp(sig, "ss")) {
        rd_str(r);
        const char *name = rd_str(r);
        if (r->bad || !mpris_put_prop(&body, name)) err = "org.freedesktop.DBus.Error.UnknownProperty";
        else out_sig = "v";
    } else if (!strcmp(member, "GetAll") && !strcmp(sig, "s")) {
        const char *which = rd_str(r);
        const char *const *names = !strcmp(which, MPRIS_ROOT) ? MPRIS_ROOT_PROPS : !strcmp(which, MPRIS_PLAYER) ? MPRIS_PLAYER_PROPS : NULL;
        size_t start, at = db_array_begin(&body, 8, &start);
        for (; names && *names; names++) {
            db_pad(&body, 8);
            db_str(&body, *names);
            mpris_put_prop(&body, *names);
        }
        db_array_end(&body, at, start);
        out_sig = "a{sv}";
    } else if (!strcmp(member, "Set") && !strcmp(sig, "ssv")) {
        rd_str(r);
        const char *name = rd_str(r), *vs = rd_sig(r);
        if (!strcmp(name, "Volume") && !strcmp(vs, "d")) {
            double v = rd_f64(r);
            if (!r->bad && v == v) g_volume = (v <= 0.0) ? 0 : (v >= 1.0) ? 100 : (int)(v * 100.0 + 0.5);
            if (!r->bad) g_muted = 0;
        } else if (!strcmp(name, "LoopStatus") && !strcmp(vs, "s")) {
            const char *v = rd_str(r);
            if (!r->bad) g_repeat = !strcmp(v, "Track") ? REPEAT_ONE : !strcmp(v, "Playlist") ? REPEAT_ALL : REPEAT_OFF;
        } else if (!strcmp(name, "Shuffle") && !strcmp(vs, "b")) {
            uint32_t v = rd_u32(r);
            if (!r->bad) g_shuffle = v != 0;
        } else if (strcmp(name, "Rate")) {
            err = "org.freedesktop.DBus.Error.PropertyReadOnly";
        }
    } else if (!strcmp(member, "Raise")) { g_mpris_raise = 1;
    } else if (!strcmp(member, "Quit")) { g_gui_action = 5;
    } else if (!strcmp(member, "Next")) { g_gui_action = 41;
    } else if (!strcmp(member, "Previous")) { g_gui_action = 40;
    } else if (!strcmp(member, "PlayPause")) { g_gui_action = 1;
    } else if (!strcmp(member, "Play")) { if (g_eng.paused) g_gui_action = 1;
    } else if (!strcmp(member, "Pause")) { if (!g_eng.paused) g_gui_action = 1;
    } else if (!strcmp(member, "Stop")) {
        if (!g_eng.paused) g_gui_action = 1;
        g_seek_to = 0.0;
    } else if (!strcmp(member, "Seek") && !strcmp(sig, "x")) {
        int64_t off = rd_i64(r);
        const Track *t = &g_eng.trk;
        if (!r->bad && t->path[0]) {
            double to = (mpris_position_us() + (double)off) / 1e6, len = (double)t->total_samples / t->sample_rate;
            if (to >= len) g_gui_action = 41; /* the spec: past the end acts like Next */
            else g_seek_to = (to < 0.0) ? 0.0 : to;
        }
    } else if (!strcmp(member, "SetPosition") && !strcmp(sig, "ox")) {
        const char *id = rd_str(r);
        int64_t pos = rd_i64(r);
        char mine[64];
        mpris_track_id(mine, sizeof(mine));
        const Track *t = &g_eng.trk;
        if (!r->bad && !strcmp(id, mine) && pos >= 0 && t->path[0] && (double)pos / 1e6 < (double)t->total_samples / t->sample_rate)
            g_seek_to = (double)pos / 1e6;
    } else if (!strcmp(member, "OpenUri") && !strcmp(sig, "s")) {
        const char *uri = rd_str(r);
        if (r->bad || !url_to_path(uri, strlen(uri), g_open_uri_path, sizeof(g_open_uri_path)))
            err = "org.freedesktop.DBus.Error.InvalidArgs";
    } else {
        err = "org.freedesktop.DBus.Error.UnknownMethod";
    }
    if (no_reply) return;
    if (err) bus_send(3, NULL, NULL, NULL, sender, serial, err, NULL, NULL);
    else bus_send(2, NULL, NULL, NULL, sender, serial, NULL, out_sig, out_sig ? &body : NULL);
}

/* One whole incoming message */
static void bus_dispatch(const uint8_t *m, size_t len, size_t fields_len, size_t body_off) {
    int type = m[1], flags = m[2];
    uint32_t serial;
    memcpy(&serial, m + 8, 4);
    const char *path = "", *iface = "", *member = "", *sender = "", *sig = "";
    uint32_t reply_serial = 0;
    BusRd f = { m, 16 + fields_len, 16, 0 };
    while (!f.bad && f.pos < f.n) {
        rd_align(&f, 8);
        if (f.bad || f.pos + 2 > f.n) break;
        int code = m[f.pos++];
        const char *vs = rd_sig(&f);
        if (f.bad || !vs[0] || vs[1]) return;
        if (vs[0] == 's' || vs[0] == 'o') {
            const char *s = rd_str(&f);
            if (code == 1) path = s;
            else if (code == 2) iface = s;
            else if (code == 3) member = s;
            else if (code == 7) sender = s;
        } else if (vs[0] == 'g') {
            const char *s = rd_sig(&f);
            if (code == 8) sig = s;
        } else if (vs[0] == 'u') {
            uint32_t v = rd_u32(&f);
            if (code == 5) reply_serial = v;
        } else {
            return;
        }
    }
    if (f.bad) return;
    BusRd body = { m + body_off, len - body_off, 0, 0 };
    if (type == 2 || type == 3) {
        g_bus.got_reply_serial = reply_serial;
        g_bus.got_reply_value = (type == 2 && !strcmp(sig, "u")) ? rd_u32(&body) : 0;
    } else if (type == 1 && member[0] && sender[0]) {
        /* Only the player's own object, plus the bus's standard pings on any path */
        size_t plen = strlen(path);
        if (!strcmp(iface, "org.freedesktop.DBus.Peer") || !strcmp(path, MPRIS_PATH)) {
            mpris_method(member, sig, sender, serial, flags & 1, &body);
        } else if (!strcmp(member, "Introspect") && !(flags & 1) && path[0] == '/' &&
                   !strncmp(path, MPRIS_PATH, plen) && (plen == 1 || MPRIS_PATH[plen] == '/')) {
            /* A path on the way down to the player: name the next step */
            const char *next = &MPRIS_PATH[plen == 1 ? 1 : plen + 1];
            static DBuf xml;
            char text[160];
            snprintf(text, sizeof(text), "<node><node name=\"%.*s\"/></node>", (int)strcspn(next, "/"), next);
            xml.n = 0;
            xml.over = 0;
            db_str(&xml, text);
            bus_send(2, NULL, NULL, NULL, sender, serial, NULL, "s", &xml);
        } else if (!(flags & 1))
            bus_send(3, NULL, NULL, NULL, sender, serial, "org.freedesktop.DBus.Error.UnknownObject", NULL, NULL);
    }
}

/* Take in whatever the socket has, and act on every whole message */
static void bus_poll(void) {
    while (g_bus.fd >= 0) {
        ssize_t r = recv(g_bus.fd, g_bus.in + g_bus.in_len, sizeof(g_bus.in) - g_bus.in_len, MSG_DONTWAIT);
        if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) { bus_close(); return; }
        if (r < 0) {
            if (errno == EINTR) continue;
            return;
        }
        g_bus.in_len += (size_t)r;
        size_t at = 0;
        for (;;) {
            size_t have = g_bus.in_len - at;
            if (g_bus.skip) { /* the tail of a message too big to keep */
                size_t drop = have < g_bus.skip ? have : g_bus.skip;
                at += drop;
                g_bus.skip -= drop;
                if (g_bus.skip) break;
                continue;
            }
            if (have < 16) break;
            const uint8_t *m = g_bus.in + at;
            if (m[0] != 'l') { bus_close(); return; } /* a big-endian peer: nothing here speaks that */
            uint32_t body_len, fields_len;
            memcpy(&body_len, m + 4, 4);
            memcpy(&fields_len, m + 12, 4);
            size_t body_off = (16 + (size_t)fields_len + 7) & ~(size_t)7, total = body_off + body_len;
            if (total > sizeof(g_bus.in)) { g_bus.skip = total; continue; }
            if (have < total) break;
            bus_dispatch(m, total, fields_len, body_off);
            if (g_bus.fd < 0) return;
            at += total;
        }
        memmove(g_bus.in, g_bus.in + at, g_bus.in_len - at);
        g_bus.in_len -= at;
    }
}

/* Wait (briefly) for the reply to one of the handshake's calls; its u32, or 0 */
static uint32_t bus_wait_reply(uint32_t serial) {
    double give_up = now_seconds() + 1.0;
    g_bus.got_reply_serial = 0;
    while (g_bus.fd >= 0 && g_bus.got_reply_serial != serial && now_seconds() < give_up) {
        struct pollfd p = { g_bus.fd, POLLIN, 0 };
        if (poll(&p, 1, 100) > 0) bus_poll();
    }
    return (g_bus.got_reply_serial == serial) ? g_bus.got_reply_value : 0;
}

/* Join the session bus and take the player's name. Without a bus the player simply
 * has no media keys: nothing else depends on it. */
static void mpris_init(void) {
    const char *addr = getenv("DBUS_SESSION_BUS_ADDRESS"), *runtime = getenv("XDG_RUNTIME_DIR");
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    socklen_t sa_len = 0;
    const char *found = addr ? strstr(addr, "unix:") : NULL;
    const char *key = found ? strstr(found, "path=") : NULL, *abs_key = found ? strstr(found, "abstract=") : NULL;
    if (abs_key) {
        const char *v = abs_key + 9;
        size_t n = strcspn(v, ",;");
        if (n + 1 >= sizeof(sa.sun_path)) return;
        memcpy(sa.sun_path + 1, v, n); /* the leading NUL marks an abstract socket */
        sa_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n);
    } else if (key) {
        const char *v = key + 5;
        size_t n = strcspn(v, ",;");
        if (n + 1 >= sizeof(sa.sun_path)) return;
        memcpy(sa.sun_path, v, n);
        sa_len = (socklen_t)sizeof(sa);
    } else if (runtime && runtime[0] && !addr) {
        if (strlen(runtime) + 5 >= sizeof(sa.sun_path)) return;
        snprintf(sa.sun_path, sizeof(sa.sun_path), "%s/bus", runtime);
        sa_len = (socklen_t)sizeof(sa);
    } else {
        return;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    if (connect(fd, (struct sockaddr *)&sa, sa_len) < 0) { close(fd); return; }
    /* Never let the bus hold the window up for long */
    struct timeval tv = { 0, 500000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    /* Authenticate as ourselves: AUTH EXTERNAL with the uid, spelled in hex digits of its decimal text */
    char uid[24], hex[64], line[128];
    snprintf(uid, sizeof(uid), "%u", (unsigned)getuid());
    for (size_t i = 0; uid[i]; i++) snprintf(hex + i * 2, 3, "%02x", (unsigned char)uid[i]);
    int n = snprintf(line, sizeof(line), "AUTH EXTERNAL %s\r\n", hex);
    char ok[128];
    size_t got = 0;
    if (send(fd, "", 1, MSG_NOSIGNAL) != 1 || send(fd, line, (size_t)n, MSG_NOSIGNAL) != n) { close(fd); return; }
    while (got + 1 < sizeof(ok)) {
        ssize_t r = recv(fd, ok + got, sizeof(ok) - 1 - got, 0);
        if (r <= 0) { close(fd); return; }
        got += (size_t)r;
        if (got >= 2 && ok[got - 1] == '\n') break;
    }
    ok[got] = '\0';
    if (strncmp(ok, "OK ", 3) || send(fd, "BEGIN\r\n", 7, MSG_NOSIGNAL) != 7) { close(fd); return; }
    g_bus.fd = fd;

    #define BUS_DEST "org.freedesktop.DBus"
    uint32_t s = bus_send(1, "/org/freedesktop/DBus", BUS_DEST, "Hello", BUS_DEST, 0, NULL, NULL, NULL);
    bus_wait_reply(s);
    /* A second player running takes an instance name, as the spec says */
    static DBuf body;
    for (int attempt = 0; attempt < 2 && g_bus.fd >= 0; attempt++) {
        char name[96];
        if (attempt) snprintf(name, sizeof(name), MPRIS_ROOT ".mp3_player.instance%d", (int)getpid());
        else         snprintf(name, sizeof(name), MPRIS_ROOT ".mp3_player");
        body.n = 0;
        body.over = 0;
        db_str(&body, name);
        db_u32(&body, 4); /* DBUS_NAME_FLAG_DO_NOT_QUEUE */
        s = bus_send(1, "/org/freedesktop/DBus", BUS_DEST, "RequestName", BUS_DEST, 0, NULL, "su", &body);
        if (bus_wait_reply(s) == 1) break; /* the primary owner now */
    }
}

/* Tell the desktop what has changed since last time */
static void mpris_sync(void) {
    if (g_bus.fd < 0) return;
    int paused = g_eng.paused, vol = g_muted ? 0 : g_volume;
    unsigned track = g_eng.serial;
    int fresh = !g_bus.synced;
    int ch_status = fresh || paused != g_bus.last_paused, ch_vol = fresh || vol != g_bus.last_volume;
    int ch_loop = fresh || g_repeat != g_bus.last_repeat, ch_shuffle = fresh || g_shuffle != g_bus.last_shuffle;
    int ch_track = fresh || track != g_bus.last_track, ch_n = fresh || g_pl.n != g_bus.last_n;
    if (!(ch_status || ch_vol || ch_loop || ch_shuffle || ch_track || ch_n)) return;
    g_bus.synced = 1;
    g_bus.last_paused = paused;
    g_bus.last_volume = vol;
    g_bus.last_repeat = g_repeat;
    g_bus.last_shuffle = g_shuffle;
    g_bus.last_track = track;
    g_bus.last_n = g_pl.n;
    static DBuf body;
    body.n = 0;
    body.over = 0;
    db_str(&body, MPRIS_PLAYER);
    size_t start, at = db_array_begin(&body, 8, &start);
#define CHANGED(flag, name) if (flag) { db_pad(&body, 8); db_str(&body, name); mpris_put_prop(&body, name); }
    CHANGED(ch_status, "PlaybackStatus")
    CHANGED(ch_vol, "Volume")
    CHANGED(ch_loop, "LoopStatus")
    CHANGED(ch_shuffle, "Shuffle")
    CHANGED(ch_track, "Metadata")
    CHANGED(ch_track, "CanSeek")
    CHANGED(ch_n, "CanGoNext")
    CHANGED(ch_n, "CanGoPrevious")
#undef CHANGED
    db_array_end(&body, at, start);
    size_t s2, a2 = db_array_begin(&body, 4, &s2); /* no properties merely invalidated */
    db_array_end(&body, a2, s2);
    bus_send(4, MPRIS_PATH, DBUS_PROPS, "PropertiesChanged", NULL, 0, NULL, "sa{sv}as", &body);
}

/* The position jumped: position itself is not signalled except by this */
static void mpris_seeked(void) {
    if (g_bus.fd < 0) return;
    static DBuf body;
    body.n = 0;
    body.over = 0;
    db_i64(&body, (int64_t)mpris_position_us());
    bus_send(4, MPRIS_PATH, MPRIS_PLAYER, "Seeked", NULL, 0, NULL, "x", &body);
}


/* Bring the cover for the track up to date, for the window and the desktop. The
 * lock is let go while the picture is decoded. */
static void art_track_changed(void) {
    static unsigned file_no;
    const Track *t = &g_eng.trk;
    char path[1024], found[1100] = "";
    snprintf(path, sizeof(path), "%s", t->path);
    size_t len = 0;
    uint8_t *data = NULL;
    int embedded = 0;
    if (t->tags.art && t->tags.art_len > 0 && (data = (uint8_t *)malloc(t->tags.art_len))) {
        memcpy(data, t->tags.art, t->tags.art_len);
        len = t->tags.art_len;
        embedded = 1;
    }
    pthread_mutex_unlock(&g_lock);

    if (!data && path[0]) data = art_folder_image(path, &len, found, sizeof(found));
    uint64_t hash = 14695981039346656037ULL; /* FNV-1a */
    for (size_t i = 0; i < len; i++) hash = (hash ^ data[i]) * 1099511628211ULL;
    /* The same picture as just now, as on any album: nothing to do */
    if (!data || !g_albumart.ok || hash != g_albumart.hash) {
        if (g_albumart.file_is_temp) unlink(g_albumart.file);
        g_albumart.file[0] = '\0';
        g_albumart.file_is_temp = 0;
        g_mpris_art[0] = '\0';
        g_albumart.ok = data && art_set_image(data, len);
        g_albumart.hash = hash;
        if (g_albumart.ok && embedded) {
            /* The desktop reads covers from files. A new name for each, or it would keep showing the old one. */
            const char *runtime = getenv("XDG_RUNTIME_DIR");
            const char *ext = (len > 2 && data[0] == 0xFF) ? "jpg" : "png";
            snprintf(g_albumart.file, sizeof(g_albumart.file), "%s/mp3_player-%d-%u.%s",
                     (runtime && runtime[0] == '/') ? runtime : "/tmp", (int)getpid(), ++file_no, ext);
            int fd = open(g_albumart.file, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
            if (fd >= 0 && write(fd, data, len) == (ssize_t)len) g_albumart.file_is_temp = 1;
            else g_albumart.file[0] = '\0';
            if (fd >= 0) close(fd);
        } else if (g_albumart.ok) {
            snprintf(g_albumart.file, sizeof(g_albumart.file), "%s", found);
        }
        if (g_albumart.file[0]) file_url(g_albumart.file, g_mpris_art, sizeof(g_mpris_art));
    }
    free(data);
    pthread_mutex_lock(&g_lock);
}

int main(int argc, char *argv[]) {
    init_dsp_tables();
    signal(SIGPIPE, SIG_IGN);

    if (argc >= 4 && strcmp(argv[1], "--decode") == 0) return decode_to_file(argv[2], argv[3]);
    if (argc >= 4 && strcmp(argv[1], "--convert") == 0) return convert_cli(argv[2], argv[3], argc >= 5 ? atoi(argv[4]) : 192);

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    Track *trk = &g_eng.trk;
    Mp3Decoder *dec = &g_eng.dec;
    Mp3FrameHeader demo_hdr = { 1, 3, 0, 128000, 44100, 0, 0, 1, 2, 2, 417, 32 };
    trk->first_hdr = demo_hdr;
    trk->sample_rate = 44100;
    trk->channels = 2;
    snprintf(trk->title, sizeof(trk->title), "PRESS O TO OPEN A FILE - SYNTH DEMO");
    snprintf(trk->kind, sizeof(trk->kind), "SYNTH DEMO");

    /* Volume and modes always come back; the last track and list only when no file is given */
    char resume[1024];
    double resume_at;
    state_load(resume, sizeof(resume), &resume_at);
    int resumed = 0;
    struct stat arg_st;
    if (argc == 2 && stat(argv[1], &arg_st) == 0 && !S_ISDIR(arg_st.st_mode)) {
        /* One file: it, with its folder as the list */
        pl_set_folder(argv[1]);
        if (g_pl.cur < 0 || !load_track(g_pl.it[g_pl.cur].path, trk))
            fprintf(stderr, "Could not load '%s' (MP3, WAV, AIFF and FLAC are supported)\n", argv[1]);
    } else if (argc >= 2) {
        /* Several, or a folder: a list of exactly these */
        for (int i = 1; i < argc; i++) {
            char abs_path[1024];
            pl_absolute(argv[i], abs_path, sizeof(abs_path));
            if (!pl_add_path(abs_path, 1, 0, 0)) fprintf(stderr, "Nothing to play in '%s'\n", argv[i]);
        }
        for (int i = 0; i < g_pl.n; i++) {
            if (load_track(g_pl.it[i].path, trk)) { g_pl.cur = i; break; }
            g_pl.it[i].bad = 1;
        }
    } else if (resume[0]) {
        pl_load_saved();
        int i = pl_find(resume);
        if (i >= 0) g_pl.cur = i;
        else pl_set_folder(resume);
        resumed = g_pl.cur >= 0 && load_track(g_pl.it[g_pl.cur].path, trk);
    }

    GuiWindow gui;
    g_eng.demo_frames = 2000;
    g_eng.hdr = trk->first_hdr;
    audio_init(&g_eng.ao, trk->sample_rate, trk->channels);
    gui_init(&gui);
    fbrowse_init();
    pl_update_filter();
    mpris_init();

    if (resumed) {
        /* Back where it stopped, paused: one press of play carries on */
        g_eng.cur_frame = seek_track(dec, trk, (int)(resume_at * trk->sample_rate / 1152.0));
        g_eng.paused = 1;
    }
    if (pipe2(g_eng.wake_fd, O_NONBLOCK | O_CLOEXEC) < 0) g_eng.wake_fd[0] = g_eng.wake_fd[1] = -1;

    pthread_t engine;
    if (pthread_create(&engine, NULL, engine_main, NULL) != 0) {
        fprintf(stderr, "Could not start the playback thread\n");
        gui_close(&gui);
        return 1;
    }

    static Mp3Decoder view;       /* what the window draws: the decoder as of this frame */
    static FilePicker picker = { .fd = -1 };
    unsigned seen_serial = g_eng.serial;
    int first_pass = 1, probe_at = 0;
    double next_frame = 0.0, last_frame = 0.0;

    pthread_mutex_lock(&g_lock);
    while (!g_quit) {
        /* Sleep until the next frame, or until something happens */
        double now = now_seconds();
        int timeout = (next_frame > now) ? (int)((next_frame - now) * 1000.0) + 1 : 0;
        struct pollfd fds[3] = {
            { gui_fd(&gui), POLLIN, 0 }, { g_eng.wake_fd[0], POLLIN, 0 }, { g_bus.fd, POLLIN, 0 }
        };
        pthread_mutex_unlock(&g_lock);
        poll(fds, 3, timeout);
        pthread_mutex_lock(&g_lock);
        if (fds[1].revents & POLLIN) {
            char drain[64];
            while (read(g_eng.wake_fd[0], drain, sizeof(drain)) > 0) { }
        }

        gui_poll(&gui);
        bus_poll();
        if (g_input_seen && last_frame + 0.016 < next_frame) next_frame = last_frame + 0.016; /* answer soon */
        g_input_seen = 0;
        char *dropped = x11_dnd_fetch(&gui);

        if (g_mpris_raise && gui.mode == 1) {
            uint32_t data[5] = { 2 /* a pager-like source */, 0, 0, 0, 0 };
            x11_send_wm_message(&gui, gui.atom_active, data);
        }
        g_mpris_raise = 0;

        /* The engine moved on to the track read ahead: the list follows */
        if (g_eng.swaps) {
            g_eng.swaps = 0;
            pl_walk(1, 1, 1);
        }

        const char *to_load = NULL;   /* a file to open, its folder becoming the list */
        int step = 0;                 /* -1 / 1: to the previous / next list item */
        int did_seek = 0;
        int act = g_gui_action;
        g_gui_action = 0;
        if (act == 5) break;
        if (act != 0) {
            int rate = trk->sample_rate > 0 ? trk->sample_rate : 44100;
            int total = (trk->total_frames > 0) ? trk->total_frames : g_eng.demo_frames;
            int skip = (int)(5.0 * rate / 1152.0 + 0.5);
            int target = 0, do_seek = 0;
            if (act == 1) {
                g_eng.paused = !g_eng.paused;
                if (!g_eng.paused) g_eng.seek_fade = 256;
            }
            else if (act == 3) { target = g_eng.cur_frame - skip; do_seek = 1; }
            else if (act == 4) { target = g_eng.cur_frame + skip; do_seek = 1; }
            else if (act == 6) picker_open(&picker, 0, PICK_OPEN);
            else if (act == 7) gui_set_bar(&gui, !g_bar_mode);
            else if (act == 8) { g_conv.open = !g_conv.open; g_pl_open = 0; }
            else if (act == 9) {
                if (g_conv.state == CONV_RUNNING)   conv_cancel(&g_conv);
                else if (g_conv.state == CONV_DONE) to_load = g_conv.first_out; /* hear the (first) result */
                else                                conv_start(&g_conv, trk);
            } else if (act >= 10 && act < 10 + FMT_COUNT && g_conv.state != CONV_RUNNING) {
                g_conv.format = act - 10;
                g_conv.state = CONV_IDLE;
            } else if (act >= 20 && act < 27 && g_conv.state != CONV_RUNNING) {
                g_conv.kbps_i = act - 20;
                g_conv.state = CONV_IDLE;
            } else if (act >= 30 && act <= 32 && g_conv.state != CONV_RUNNING) {
                g_conv.state = CONV_IDLE;
                g_conv.use_files = (act != 30);
                if (act == 32 || (act == 31 && !g_conv.n_chosen)) picker_open(&picker, 1, PICK_CONVERT);
            } else if (act == 40 || act == 41) {
                /* Like a CD player, PREV first goes back to the start of a track
                 * that has been playing for more than three seconds */
                if (act == 40 && g_eng.cur_frame * 1152.0 / rate > 3.0) do_seek = 1;
                else step = (act == 40) ? -1 : 1;
            } else if (act == 50) {
                g_pl_open = !g_pl_open;
                g_conv.open = 0;
                pl_show_current();
            } else if (act == 51) {
                pl_clear();
            } else if (act == 52) {
                picker_open(&picker, 1, PICK_ADD);
            } else if (act == 53) {
                g_albumart.show_big = !g_albumart.show_big;
            } else if (act >= 2000 && act - 2000 < g_pl.n) {
                int i = act - 2000;
                g_pl.it[i].bad = 0; /* asked for by name: worth another try */
                pl_set_cur(i);
                if (engine_jump(i, 0)) g_eng.paused = 0;
                else osd_show("CANNOT READ THAT FILE");
            } else if (act < 0) {
                pl_remove(-act - 1);
                pl_clamp_scroll();
            } else if (act >= 1000 && act < 2000) {
                target = (int)(((long)total * (act - 1000)) / 1000);
                do_seek = 1;
            }
            if (do_seek) {
                if (target < 0) target = 0;
                if (target >= total) target = total - 1;
                g_eng.cur_frame = (trk->total_frames > 0) ? seek_track(dec, trk, target) : target;
                g_eng.ended = 0;
                did_seek = 1;
            }
        }
        if (g_seek_to >= 0.0 && trk->total_frames > 0) {
            int target = (int)((g_seek_to * trk->sample_rate + (double)trk->skip_start) / 1152.0);
            g_eng.cur_frame = seek_track(dec, trk, target);
            g_eng.ended = 0;
            did_seek = 1;
        }
        g_seek_to = -1.0;
        if (did_seek) {
            g_eng.seek_fade = 256;
            eq_reset();
            mpris_seeked();
        }
        if (g_open_uri_path[0]) to_load = g_open_uri_path;

        conv_poll(&g_conv);
        if (picker_poll(&picker)) {
            if (picker.purpose == PICK_CONVERT) {
                conv_choose(&g_conv, picker.out);
            } else if (picker.purpose == PICK_OPEN) {
                to_load = picker.out;
            } else {
                /* Add: the files chosen, one per line, onto the end of the list */
                int before = g_pl.n, added = 0;
                for (char *p = picker.out; *p; ) {
                    size_t len = strcspn(p, "\r\n");
                    char one = p[len];
                    p[len] = '\0';
                    added += pl_add_path(p, 1, 0, 0);
                    p[len] = one;
                    p += len;
                    while (*p == '\r' || *p == '\n') p++;
                }
                char note[32];
                snprintf(note, sizeof(note), "%d ADDED", added);
                osd_show(note);
                if (added && !trk->path[0]) { pl_set_cur(before); engine_jump(before, 1); g_eng.paused = 0; }
            }
        }
        g_conv.picking = (picker.pid > 0 && picker.purpose == PICK_CONVERT);

        /* A drop: onto the open list it adds; anywhere else it becomes the list and plays */
        if (dropped) {
            int found = 0;
            for (char *p = dropped; *p; ) {
                char *nl = strchr(p, '\n');
                if (nl) *nl = '\0';
                found += pl_add_path(p, 1, 1, 0);
                if (nl) { *nl = '\n'; p = nl + 1; } else break;
            }
            if (!found) {
                osd_show("NOTHING TO PLAY THERE");
            } else {
                int adding = g_pl_open, before = adding ? g_pl.n : 0;
                if (!adding) pl_clear();
                for (char *p = dropped; *p; ) {
                    char *nl = strchr(p, '\n');
                    if (nl) *nl = '\0';
                    pl_add_path(p, 1, 0, 0);
                    if (nl) p = nl + 1; else break;
                }
                char note[32];
                snprintf(note, sizeof(note), "%d ADDED", found);
                osd_show(note);
                if (!adding || !trk->path[0]) {
                    pl_set_cur(before);
                    if (engine_jump(before, 1)) g_eng.paused = 0;
                }
            }
            free(dropped);
        }

        if (to_load) {
            char path[1024];
            snprintf(path, sizeof(path), "%.*s", (int)sizeof(path) - 1, to_load);
            pl_set_folder(path);
            if (g_pl.cur >= 0 && engine_jump(g_pl.cur, 0)) g_eng.paused = 0;
            else osd_show("CANNOT READ THAT FILE");
            g_open_uri_path[0] = '\0';
        }

        if (step) engine_jump(pl_walk(step, 0, 1), step);

        /* The track is over and nothing was read ahead for it */
        if (g_eng.ended) {
            if (g_eng.next_ready) {
                g_eng.ended = 0; /* it arrived just now: the engine takes it */
            } else {
                int was = g_pl.cur, i = pl_walk(1, 1, 1);
                if (i >= 0 && i == was) {
                    /* Repeating a list of one */
                    g_eng.cur_frame = 0;
                    g_eng.ended = 0;
                    memset(dec, 0, sizeof(*dec));
                } else if (i < 0 || !engine_jump(i, 1)) {
                    /* Repeat off and the list is done: stop at the start of the last track */
                    g_eng.cur_frame = 0;
                    g_eng.ended = 0;
                    g_eng.paused = 1;
                    memset(dec, 0, sizeof(*dec));
                }
            }
        }

        /* A different track from the one on screen, however it came about */
        if (g_eng.serial != seen_serial || first_pass) {
            seen_serial = g_eng.serial;
            if (!first_pass) state_save(trk, 0.0);
            first_pass = 0;
            if (g_conv.state == CONV_DONE || g_conv.state == CONV_FAILED) g_conv.state = CONV_IDLE;
            if (g_pl.cur >= 0 && trk->path[0]) {
                PlItem *it = &g_pl.it[g_pl.cur];
                if (trk->sample_rate > 0) it->secs = (int)(trk->total_samples / trk->sample_rate);
            }
            pl_show_current();
            art_track_changed();
            if (g_eng.serial != seen_serial) continue;
        }

        /* Read the next track ahead of time, so the two join without a gap */
        int upcoming = (trk->path[0] && !g_eng.paused && !g_eng.ended && g_repeat != REPEAT_ONE) ? pl_walk(1, 1, 0) : -1;
        if (g_eng.next_ready && (upcoming < 0 || strcmp(g_eng.next.path, g_pl.it[upcoming].path))) {
            track_free(&g_eng.next);
            g_eng.next_ready = 0;
        }
        if (!g_eng.next_ready && upcoming >= 0 && upcoming != g_pl.cur && trk->sample_rate > 0 &&
            (trk->total_frames - g_eng.cur_frame) * 1152.0 / trk->sample_rate < 8.0) {
            char path[1024];
            snprintf(path, sizeof(path), "%s", g_pl.it[upcoming].path);
            static Track ahead;
            memset(&ahead, 0, sizeof(ahead));
            pthread_mutex_unlock(&g_lock);
            int ok = load_track(path, &ahead);
            pthread_mutex_lock(&g_lock);
            if (ok) {
                g_eng.next = ahead;
                g_eng.next_ready = 1;
            } else {
                g_pl.it[upcoming].bad = 1;
            }
        }

        /* One more list item's tags and length each time around */
        if (probe_at >= g_pl.n) probe_at = 0;
        for (int tries = 0; tries < 64 && probe_at < g_pl.n; tries++, probe_at++) {
            if (g_pl.it[probe_at].probed) continue;
            pthread_mutex_unlock(&g_lock);
            pl_probe(&g_pl.it[probe_at]);
            pthread_mutex_lock(&g_lock);
            break;
        }

        mpris_sync();
        pthread_cond_signal(&g_cond);

        now = now_seconds();
        if (now >= next_frame) {
            int total = (trk->total_frames > 0) ? trk->total_frames : g_eng.demo_frames;
            Mp3FrameHeader hdr = g_eng.hdr;
            memcpy(&view, dec, sizeof(view));
            if (g_bar_mode) render_bar_frame(&view, trk, g_eng.cur_frame, total, trk->sample_rate, g_eng.paused);
            else            render_gui_frame(&view, &hdr, trk, g_eng.cur_frame, total, g_eng.paused, picker.pid > 0 && picker.purpose == PICK_OPEN);
            last_frame = now;
            next_frame = now + (g_eng.paused ? 0.1 : 0.05);
            pthread_mutex_unlock(&g_lock);
            gui_present(&gui);
            pthread_mutex_lock(&g_lock);
        }
    }

    g_eng.stop = 1;
    pthread_cond_signal(&g_cond);
    double position = (trk->sample_rate > 0) ? g_eng.cur_frame * 1152.0 / trk->sample_rate : 0.0;
    pthread_mutex_unlock(&g_lock);
    pthread_join(engine, NULL);

    state_save(trk, position);
    picker_cancel(&picker);
    conv_cancel(&g_conv);
    if (g_albumart.file_is_temp) unlink(g_albumart.file);

    gui_close(&gui);
    audio_close(&g_eng.ao);
    bus_close();
    track_free(trk);
    track_free(&g_eng.next);
    return 0;
}
