/*
 * MP3 Player: a music player and converter written from scratch in plain C.
 * Plays MP3, Ogg Vorbis, Ogg Opus, M4A (ALAC, AAC), FLAC, WAV and AIFF (converts to MP3/FLAC/WAV/AIFF),
 * opens M3U and PLS playlists, and draws its own pixel-art window over native Wayland or raw X11.
 *
 * Build:   make
 * Run:     ./mp3_player [file.mp3|.flac|.ogg|.opus|.m4a|.wav|.aiff]   (one file: it and its folder; no file: the last track, paused where it stopped)
 *          ./mp3_player a.flac b.mp3 some/folder ...  (a playlist of exactly these)
 * Convert: ./mp3_player --convert in.flac out.mp3 [kbps]   (output format from the extension)
 * Test:    ./mp3_player --decode in.mp3 out.raw   (headless, raw s16le PCM)
 *
 * This file is the main loop. The rest, by layer:
 *   audio files  tags.c mp3dec.c ogg.c vorbis.c opus.c opus_celt.c opus_silk.c mp4.c alac.c aac.c track.c (readers), lyrics.c, filterbank.c
 *                bitwriter.c id3.c flacenc.c mp3enc.c writer.c (encoders), convert.c
 *   playback     engine.c (its own thread), sound.c (volume, EQ), tempo.c (speed),
 *                audio_out.c
 *   the list     playlist.c, state.c (kept between runs), library.c (all music and its tags) over probe.c
 *   the window   gui.c (renderer, layout, widgets), art.c, controls.c, image.c,
 *                cover.c, plpanel.c, libpanel.c, browser.c, panels.c, screen.c (the frames),
 *                input.c (what clicks and keys do), x11.c (the protocol)
 *   the desktop  mpris.c (D-Bus), picker.c (file dialogs)
 */

#include "common.h"
#include "audio_out.h"
#include "browser.h"
#include "controls.h"
#include "convert.h"
#include "cover.h"
#include "engine.h"
#include "gui.h"
#include "input.h"
#include "ipc.h"
#include "libpanel.h"
#include "library.h"
#include "lyrics.h"
#include "mp3dec.h"
#include "mpris.h"
#include "panels.h"
#include "picker.h"
#include "playlist.h"
#include "plpanel.h"
#include "rg.h"
#include "screen.h"
#include "sound.h"
#include "state.h"
#include "tempo.h"
#include "track.h"
#include "watch.h"
#include "writer.h"
#include "x11.h"

static void print_usage(FILE *out) {
    fprintf(out,
            "Usage:\n"
            "  mp3_player [--enqueue] [--new-instance] [file|folder|playlist ...]\n"
            "  mp3_player --convert <in> <out> [kbps|vbr|V0..V9]\n"
            "  mp3_player --convert <album.cue|in ...> <out_dir/> [mp3|flac|wav|aiff] [kbps|vbr|V0..V9]\n"
            "  mp3_player --convert [-f fmt] [-q qual] [-j jobs] -o <out_dir> <in|album.cue ...>\n"
            "  mp3_player --decode <in> <out.raw>\n"
            "  mp3_player --replaygain <file ...>\n"
            "  mp3_player --help | --version\n");
}

/* Headless decode of any supported file to raw s16le PCM */
static int decode_to_file(const char *in_path, const char *out_path) {
    Track trk;
    memset(&trk, 0, sizeof(trk));
    if (!load_track(in_path, &trk)) { fprintf(stderr, "cannot load %s\n", in_path); return 1; }
    FILE *out = fopen(out_path, "wb");
    if (!out) { fprintf(stderr, "cannot write %s\n", out_path); track_free(&trk); return 1; }
    Mp3Decoder *dec = (Mp3Decoder *)calloc(1, sizeof(Mp3Decoder));
    if (!dec) { fclose(out); track_free(&trk); return 1; }
    int32_t blk[1152 * 2];
    int16_t pcm[1152 * 2];
    int ok = 1;
    for (int i = 0; i < trk.total_frames && ok; i++) {
        int n = track_read_block(&trk, dec, i, blk);
        if (n < 0) break;
        for (int k = 0; k < n * trk.channels; k++) pcm[k] = (int16_t)to16(blk[k]);
        if (n > 0 && fwrite(pcm, sizeof(int16_t), (size_t)n * (size_t)trk.channels, out) != (size_t)n * (size_t)trk.channels)
            ok = 0;
    }
    if (fclose(out) != 0) ok = 0;
    int cut = track_cut(&trk);
    if (cut)
        fprintf(stderr, "%s was cut short while it was read\n", in_path);
    else if (ok)
        fprintf(stderr, "%s: %s, %ld samples, %d Hz, %d ch\n", trk.title, trk.kind, trk.total_samples,
                trk.sample_rate, trk.channels);
    else
        fprintf(stderr, "write failed: %s\n", out_path);
    free(dec);
    track_free(&trk);
    return ok && !cut ? 0 : 1;
}

/* Parse CLI MP3 quality: a CBR bitrate (32..320), "vbr" (V2), or "V0".."V9" */
static int parse_mp3_quality(const char *s) {
    if (!strcasecmp(s, "vbr")) return MP3_VBR(2);
    if ((s[0] == 'v' || s[0] == 'V') && s[1] >= '0' && s[1] <= '9' && !s[2]) return MP3_VBR(s[1] - '0');
    char *endp = NULL;
    long v = strtol(s, &endp, 10);
    if (endp == s || *endp != '\0' || v <= 0 || v > 1000) return 0;
    return (int)v;
}

static int is_valid_mp3_quality(int kbps) {
    if (MP3_IS_VBR(kbps)) return 1;
    for (int b = 1; b < 15; b++) if (BITRATE_TAB[b] == kbps) return 1;
    return 0;
}

static int is_cue_arg(const char *path) {
    const char *dot = strrchr(path, '.');
    return dot && !strcasecmp(dot, ".cue");
}

static int path_is_dir(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static void cli_batch_progress(void *ctx, int idx, int done_files, int n_files,
                               int overall_permille, const ConvertItem *it, int event) {
    (void)ctx; (void)idx; (void)overall_permille;
    if (event != CONV_EV_DONE) return;
    if (it->ok) {
        fprintf(stderr, "[%d/%d] -> %s (%.1f MB)\n", done_files, n_files,
                it->out_path, it->out_bytes / 1048576.0);
    } else {
        fprintf(stderr, "[%d/%d] FAILED %s -> %s: %s\n", done_files, n_files,
                it->in_path, it->out_path, it->err);
    }
}

/* Headless conversion: single file, CUE album splitting, or multi-file parallel batch */
static int convert_cli_args(int argc, char *argv[]) {
    const char *out_dir = NULL;
    int format = -1, kbps = 192, has_quality = 0, max_jobs = 0;
    const char **pos = (const char **)calloc((size_t)(argc + 1), sizeof(char *));
    if (!pos) return 1;
    int npos = 0;

    for (int i = 0; i < argc; i++) {
        if ((!strcmp(argv[i], "-f") || !strcmp(argv[i], "--format")) && i + 1 < argc) {
            format = format_from_name(argv[++i]);
            if (format < 0 || format >= FMT_COUNT) {
                fprintf(stderr, "unknown output format '%s': use mp3, flac, wav, or aiff\n", argv[i]);
                free(pos);
                return 1;
            }
        } else if ((!strcmp(argv[i], "-q") || !strcmp(argv[i], "--quality")) && i + 1 < argc) {
            kbps = parse_mp3_quality(argv[++i]);
            has_quality = 1;
        } else if ((!strcmp(argv[i], "-o") || !strcmp(argv[i], "--out-dir")) && i + 1 < argc) {
            out_dir = argv[++i];
        } else if ((!strcmp(argv[i], "-j") || !strcmp(argv[i], "--jobs")) && i + 1 < argc) {
            max_jobs = atoi(argv[++i]);
            if (max_jobs < 1) max_jobs = 1;
        } else {
            pos[npos++] = argv[i];
        }
    }

    if (npos < (out_dir ? 1 : 2)) {
        print_usage(stderr);
        free(pos);
        return 2;
    }

    /* Pop optional trailing [format] and [quality] tokens in positional form */
    if (!out_dir) {
        if (npos >= 3 && !has_quality) {
            struct stat st;
            if (stat(pos[npos - 1], &st) != 0) {
                int q = parse_mp3_quality(pos[npos - 1]);
                if (q != 0) {
                    kbps = q;
                    has_quality = 1;
                    npos--;
                }
            }
        }
        if (npos >= 3 && format < 0) {
            struct stat st;
            if (stat(pos[npos - 1], &st) != 0) {
                int f = format_from_name(pos[npos - 1]);
                if (f >= 0 && f < FMT_COUNT) {
                    format = f;
                    npos--;
                }
            }
        }
    }

    /* Decide single-file mode vs CUE / multi-file batch mode */
    int batch = (out_dir != NULL);
    if (!batch) {
        if (npos > 2) {
            /* Could be "in out.mp3 badqual" vs "in1 in2 ... out_dir" */
            if (npos == 3 && !is_cue_arg(pos[0]) && format_from_path(pos[1]) >= 0 &&
                !path_is_dir(pos[1]) && pos[1][strlen(pos[1]) - 1] != '/' &&
                access(pos[2], F_OK) != 0 && !has_quality && format < 0) {
                fprintf(stderr, "MP3 quality: V0..V9, vbr, or CBR 32 40 48 56 64 80 96 112 128 160 192 224 256 320\n");
                free(pos);
                return 1;
            }
            batch = 1;
        } else {
            size_t olen = strlen(pos[1]);
            int ends_slash = (olen > 0 && pos[1][olen - 1] == '/');
            if (is_cue_arg(pos[0]) || ends_slash || path_is_dir(pos[1]) || format >= 0)
                batch = 1;
        }
    }

    if (!batch) {
        const char *in_path = pos[0], *out_path = pos[1];
        free(pos);
        format = format_from_path(out_path);
        if (format < 0 || format >= FMT_COUNT) {
            fprintf(stderr, "unknown output format: use .mp3 .wav .aiff or .flac\n");
            return 1;
        }
        if (format == FMT_MP3 && !is_valid_mp3_quality(kbps)) {
            fprintf(stderr, "MP3 quality: V0..V9, vbr, or CBR 32 40 48 56 64 80 96 112 128 160 192 224 256 320\n");
            return 1;
        }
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

    /* Batch / CUE splitting mode */
    if (!out_dir) out_dir = pos[--npos];
    if (format < 0) format = FMT_MP3;
    if (format == FMT_MP3 && !is_valid_mp3_quality(kbps)) {
        fprintf(stderr, "MP3 quality: V0..V9, vbr, or CBR 32 40 48 56 64 80 96 112 128 160 192 224 256 320\n");
        free(pos);
        return 1;
    }
    if (!convert_mkdir_p(out_dir)) {
        fprintf(stderr, "cannot create output directory '%s': %s\n", out_dir, strerror(errno));
        free(pos);
        return 1;
    }

    ConvertItem *items = NULL;
    int n_items = 0;
    if (!convert_prepare_batch(pos, npos, out_dir, format, &items, &n_items) || n_items <= 0) {
        fprintf(stderr, "no convertible tracks found\n");
        free(pos);
        return 1;
    }
    free(pos);

    int jobs = max_jobs > 0 ? max_jobs : convert_default_jobs(n_items);
    if (jobs > n_items) jobs = n_items;
    fprintf(stderr, "Converting %d track%s to %s (%d thread%s) -> %s\n",
            n_items, n_items == 1 ? "" : "s", FMT_NAME[format],
            jobs, jobs == 1 ? "" : "s", out_dir);

    double t0 = now_seconds();
    int ok = convert_batch(items, n_items, format, kbps, jobs, NULL, cli_batch_progress, NULL);
    long total_out = 0;
    for (int i = 0; i < n_items; i++) if (items[i].ok) total_out += items[i].out_bytes;
    fprintf(stderr, "Done: %d/%d succeeded (%.1f MB) in %.1f s\n",
            ok, n_items, total_out / 1048576.0, now_seconds() - t0);
    free(items);
    return (ok == n_items) ? 0 : 1;
}

/* Headless EBU R128 / ReplayGain 2.0 (-18 LUFS) loudness scan for one or more files */
static int replaygain_cli(int nfiles, char *files[]) {
    RgScanner **scanners = (RgScanner **)calloc((size_t)nfiles, sizeof(RgScanner *));
    if (!scanners) return 1;
    int scanned = 0, failed = 0;
    for (int i = 0; i < nfiles; i++) {
        RgScanner *s = (RgScanner *)calloc(1, sizeof(RgScanner));
        if (!s) { failed++; continue; }
        RgResult r;
        if (!rg_scan_file(files[i], s, &r)) {
            fprintf(stderr, "cannot scan %s\n", files[i]);
            free(s);
            failed++;
            continue;
        }
        if (r.valid)
            printf("%+6.2f dB  peak %.6f  (%6.2f LUFS)  %s\n", r.gain_db, r.peak, r.lufs, files[i]);
        else
            printf("   n/a     peak %.6f  (  silent  )  %s\n", r.peak, files[i]);
        scanners[scanned++] = s;
    }
    if (scanned > 1) {
        RgResult alb = rg_album_finish((const RgScanner *const *)scanners, scanned);
        if (alb.valid)
            printf("%+6.2f dB  peak %.6f  (%6.2f LUFS)  [Album: %d tracks]\n",
                   alb.gain_db, alb.peak, alb.lufs, scanned);
        else
            printf("   n/a     peak %.6f  (  silent  )  [Album: %d tracks]\n", alb.peak, scanned);
    }
    for (int i = 0; i < scanned; i++) {
        rg_free(scanners[i]);
        free(scanners[i]);
    }
    free(scanners);
    return (scanned > 0 && failed == 0) ? 0 : 1;
}

static volatile sig_atomic_t g_quit = 0;
static volatile sig_atomic_t g_suspend = 0;

static void on_signal(int sig) {
    (void)sig;
    g_quit = 1;
}

static void on_tstp(int sig) {
    (void)sig;
    g_suspend = 1;
}


/* Find the lyrics for the track. The lock is let go while a .lrc file is read. */
static void lyrics_track_changed(void) {
    g_lyrics_scroll = 0;
    char path[1024];
    snprintf(path, sizeof(path), "%s", g_eng.trk.path);
    char *embedded = g_eng.trk.lyrics ? strdup(g_eng.trk.lyrics) : NULL;
    pthread_mutex_unlock(&g_lock);
    lyrics_load(&g_lyrics, path, embedded);
    free(embedded);
    pthread_mutex_lock(&g_lock);
}

/* Bring the cover for the track up to date, for the window and the desktop. The
 * lock is let go while the picture is decoded. */
static int write_all_fd(int fd, const uint8_t *data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return 0;
        off += (size_t)w;
    }
    return 1;
}

static void art_track_changed(void) {
    static unsigned file_no;
    static char cached_dir[1024] = "";
    static int cached_folder_checked = 0;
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

    if (!embedded && path[0]) {
        const char *slash = strrchr(path, '/');
        char dir[1024];
        if (slash == path) snprintf(dir, sizeof(dir), "/");
        else snprintf(dir, sizeof(dir), "%.*s", slash ? (int)(slash - path) : 1, slash ? path : ".");
        if (cached_folder_checked && !strcmp(dir, cached_dir)) {
            pthread_mutex_lock(&g_lock);
            return;
        }
        data = art_folder_image(path, &len, found, sizeof(found));
        snprintf(cached_dir, sizeof(cached_dir), "%s", dir);
        cached_folder_checked = 1;
    } else {
        cached_folder_checked = 0;
    }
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
            int fd = open(g_albumart.file, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
            if (fd >= 0 && write_all_fd(fd, data, len)) g_albumart.file_is_temp = 1;
            else {
                if (fd >= 0) unlink(g_albumart.file);
                g_albumart.file[0] = '\0';
            }
            if (fd >= 0) close(fd);
        } else if (g_albumart.ok) {
            snprintf(g_albumart.file, sizeof(g_albumart.file), "%s", found);
        }
        if (g_albumart.file[0]) file_url(g_albumart.file, g_mpris_art, sizeof(g_mpris_art));
    }
    free(data);
    pthread_mutex_lock(&g_lock);
}

static int g_sleep_step;   /* the sleep timer: 0 off, 1 to 6 its minutes, 7 the end of the track */

/* While there are files whose tags are to be read: how long to read, and how long at most
 * to wait before going on */
#define PROBE_MS 5

int main(int argc, char *argv[]) {
    init_dsp_tables();
    signal(SIGPIPE, SIG_IGN);

    if (argc >= 2 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) { print_usage(stdout); return 0; }
    if (argc >= 2 && (!strcmp(argv[1], "--version") || !strcmp(argv[1], "-V"))) { printf("mp3_player 1.0\n"); return 0; }
    if (argc >= 2 && !strcmp(argv[1], "--decode")) {
        if (argc < 4) { print_usage(stderr); return 2; }
        return decode_to_file(argv[2], argv[3]);
    }
    if (argc >= 2 && !strcmp(argv[1], "--convert")) {
        if (argc < 4) { print_usage(stderr); return 2; }
        return convert_cli_args(argc - 2, argv + 2);
    }
    if (argc >= 2 && !strcmp(argv[1], "--replaygain")) {
        if (argc < 3) { print_usage(stderr); return 2; }
        return replaygain_cli(argc - 2, argv + 2);
    }

    int opt_enqueue = 0, opt_new_instance = 0, arg_i = 1;
    while (arg_i < argc && argv[arg_i][0] == '-' && argv[arg_i][1] != '\0') {
        if (!strcmp(argv[arg_i], "--")) { arg_i++; break; }
        if (!strcmp(argv[arg_i], "--enqueue") || !strcmp(argv[arg_i], "-e")) { opt_enqueue = 1; arg_i++; continue; }
        if (!strcmp(argv[arg_i], "--new-instance")) { opt_new_instance = 1; arg_i++; continue; }
        fprintf(stderr, "Unknown option '%s'\n", argv[arg_i]);
        print_usage(stderr);
        return 2;
    }
    int n_files = argc - arg_i;
    char **file_args = argv + arg_i;

    /* Single-instance forwarding: hand paths (or raise) to an already-running player */
    if (!opt_new_instance && ipc_forward(opt_enqueue, n_files, file_args))
        return 0;

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);
    signal(SIGTSTP, on_tstp);

    Track *trk = &g_eng.trk;
    Mp3Decoder *dec = &g_eng.dec;
    Mp3FrameHeader demo_hdr = { 1, 3, 0, 128000, 44100, 0, 0, 1, 2, 2, 417, 32, 0 };
    trk->first_hdr = demo_hdr;
    trk->sample_rate = 44100;
    trk->channels = 2;
    snprintf(trk->title, sizeof(trk->title), "PRESS O TO OPEN A FILE - SYNTH DEMO");
    snprintf(trk->kind, sizeof(trk->kind), "SYNTH DEMO");

    /* Volume and modes always come back; the last track and list only when no file is given */
    char resume[1024];
    double resume_at;
    int resume_item;
    state_load(resume, sizeof(resume), &resume_at, &resume_item);
    lib_load();
    int resumed = 0;
    struct stat arg_st;
    if (n_files == 1 && !opt_enqueue && stat(file_args[0], &arg_st) == 0 && !S_ISDIR(arg_st.st_mode)) {
        /* One file: it, with its folder as the list (or, for a playlist file, its first playable entry) */
        pl_set_folder(file_args[0]);
        int loaded = 0;
        if (g_pl.cur >= 0 && pl_load(g_pl.cur, trk, NULL)) {
            loaded = 1;
        } else if (pl_is_list(file_args[0])) {
            for (int i = 0; i < g_pl.n; i++) {
                if (pl_load(i, trk, NULL)) { g_pl.cur = i; loaded = 1; break; }
                g_pl.it[i].bad = 1;
            }
        }
        if (!loaded)
            fprintf(stderr, "Could not load '%s' (MP3, Ogg Vorbis, FLAC, WAV, AIFF, and M3U, PLS and CUE lists, are supported)\n", file_args[0]);
    } else if (n_files >= 1) {
        /* Several, a folder, or --enqueue: build a list of these (appending to saved list if --enqueue) */
        if (opt_enqueue) pl_load_saved();
        int start_idx = g_pl.n;
        for (int i = 0; i < n_files; i++) {
            char abs_path[1024];
            pl_absolute(file_args[i], abs_path, sizeof(abs_path));
            if (!pl_add_path(abs_path, 1, 0, 0)) fprintf(stderr, "Nothing to play in '%s'\n", file_args[i]);
        }
        int load_from = (opt_enqueue && start_idx < g_pl.n) ? start_idx : 0;
        for (int i = load_from; i < g_pl.n; i++) {
            if (pl_load(i, trk, NULL)) { g_pl.cur = i; break; }
            g_pl.it[i].bad = 1;
        }
    } else if (resume[0]) {
        pl_load_saved();
        for (int k = 0; g_lib.first_run && k < g_pl_folders.n; k++)   /* from before there was a library */
            if (g_pl_folders.dir[k].deep) lib_folder_add(g_pl_folders.dir[k].path);
        int i = (resume_item >= 0 && resume_item < g_pl.n && !strcmp(g_pl.it[resume_item].path, resume)) ? resume_item : pl_find(resume);
        if (i >= 0) g_pl.cur = i;
        else pl_set_folder(resume);
        resumed = g_pl.cur >= 0 && pl_load(g_pl.cur, trk, NULL);
    }

    GuiWindow gui;
    g_eng.demo_frames = 2000;
    g_eng.hdr = trk->first_hdr;
    g_eng.ao.oss_fd = -1;
    g_eng.ao.pipe_fd = -1;
    gui_init(&gui);
    if (g_saved_bar_mode && gui.mode != 3) gui_set_bar(&gui, 1);
    fbrowse_init();
    pl_update_filter();
    mpris_init();
    if (!opt_new_instance) ipc_listen();

    if (resumed) {
        /* Back where it stopped, paused: one press of play carries on */
        g_eng.cur_frame = seek_track(dec, trk, (int)(resume_at * trk->sample_rate / 1152.0));
        g_eng.paused = 1;
    } else if (trk->path[0] && trk->sample_rate > 0) {
        double dur = (double)trk->total_samples / trk->sample_rate;
        double saved_pos = (dur >= RESUME_MIN_DURATION) ? state_resume_get(trk->path) : 0.0;
        if (saved_pos >= 10.0 && saved_pos < dur - 15.0) {
            g_eng.cur_frame = seek_track(dec, trk, (int)(saved_pos * trk->sample_rate / 1152.0));
            char tbuf[16], note[32];
            fmt_time(tbuf, sizeof(tbuf), (int)saved_pos);
            snprintf(note, sizeof(note), "RESUMED AT %s", tbuf);
            osd_show(note);
        }
    }
    if (pipe2(g_eng.wake_fd, O_NONBLOCK | O_CLOEXEC) < 0) g_eng.wake_fd[0] = g_eng.wake_fd[1] = -1;

    pthread_t engine;
    if (pthread_create(&engine, NULL, engine_main, NULL) != 0) {
        fprintf(stderr, "Could not start the playback thread\n");
        if (g_eng.wake_fd[0] >= 0) close(g_eng.wake_fd[0]);
        if (g_eng.wake_fd[1] >= 0) close(g_eng.wake_fd[1]);
        ipc_close();
    gui_close(&gui);
        audio_close(&g_eng.ao);
        bus_close();
        track_free(trk);
        return 1;
    }

    static Mp3Decoder view;       /* what the window draws: the decoder as of this frame */
    static FilePicker picker = { .fd = -1 };
    unsigned seen_serial = g_eng.serial;
    int first_pass = 1, probe_at = 0, need_draw = 1;
    double next_frame = 0.0, last_frame = 0.0;
    char prev_track_path[1024] = "";
    double prev_track_pos = 0.0, prev_track_dur = 0.0;

    pthread_mutex_lock(&g_lock);
    while (!g_quit) {
        /* Sleep until the next frame, or indefinitely when paused & completely idle */
        double now = now_seconds();
        int has_unprobed = 0;
        for (int i = 0; i < g_pl.n; i++) if (!g_pl.it[i].probed) { has_unprobed = 1; break; }
        has_unprobed |= g_lib.sync_due || lib_pending();
        int active_ui = !g_eng.paused || need_draw || g_pressed_frames > 0 || g_dnd_over ||
                        g_conv.running || g_pl_filtering || g_eng.sleep_at > 0 || has_unprobed ||
                        (now < g_osd_until);
        int timeout;
        if (!active_ui) {
            timeout = -1; /* fully idle: sleep until X11 / stdin / MPRIS / picker / engine wakes us */
        } else if (!gui_is_visible(&gui) && !has_unprobed && !g_conv.running) {
            /* Minimized or occluded while playing: wake at 4 Hz for sleep timer / gapless / MPRIS */
            timeout = 250;
        } else {
            timeout = (next_frame > now) ? (int)((next_frame - now) * 1000.0) + 1 : 0;
            if (g_eng.paused && !need_draw && now < g_osd_until) {
                int osd_ms = (int)((g_osd_until - now) * 1000.0) + 5;
                if (osd_ms > timeout) timeout = osd_ms;
            }
        }
        if (has_unprobed && timeout > PROBE_MS) timeout = PROBE_MS;
        int watch_ms = watch_timeout();
        if (watch_ms >= 0 && (timeout < 0 || watch_ms < timeout)) timeout = watch_ms;
        struct pollfd fds[7] = {
            { gui_fd(&gui), POLLIN, 0 }, { g_eng.wake_fd[0], POLLIN, 0 }, { g_bus.fd, POLLIN, 0 },
            { picker.fd, POLLIN, 0 }, { g_conv.fd, POLLIN, 0 }, { ipc_fd(), POLLIN, 0 },
            { watch_fd(), POLLIN, 0 }
        };
        pthread_mutex_unlock(&g_lock);
        poll(fds, 7, timeout);
        if (g_suspend) {
            g_suspend = 0;
            gui_tui_suspend(&gui);
            signal(SIGTSTP, SIG_DFL);
            raise(SIGTSTP);
            signal(SIGTSTP, on_tstp);
            gui_tui_resume(&gui);
            next_frame = 0.0;
            need_draw = 1;
        }
        if (g_quit) { pthread_mutex_lock(&g_lock); break; }
        pthread_mutex_lock(&g_lock);
        if (fds[1].revents & POLLIN) {
            char drain[64];
            while (read(g_eng.wake_fd[0], drain, sizeof(drain)) > 0) { }
            need_draw = 1;
        }
        if (fds[2].revents & POLLIN || fds[3].revents & (POLLIN | POLLHUP) || fds[4].revents & (POLLIN | POLLHUP) || fds[5].revents & POLLIN)
            need_draw = 1;

        gui_poll(&gui);
        bus_poll();
        if (g_input_seen) {
            need_draw = 1;
            if (last_frame + 0.016 < next_frame) next_frame = last_frame + 0.016; /* answer soon */
        }
        g_input_seen = 0;
        pthread_mutex_unlock(&g_lock);
        gui_sync(&gui);
        char *dropped = x11_dnd_fetch(&gui);
        int ipc_enqueue = 0, ipc_raise = 0;
        char *ipc_paths = (fds[5].revents & POLLIN) ? ipc_poll(&ipc_enqueue, &ipc_raise) : NULL;
        pthread_mutex_lock(&g_lock);
        if (ipc_raise) g_mpris_raise = 1;

        if (g_mpris_raise && gui.mode == 1) {
            uint32_t data[5] = { 2 /* a pager-like source */, 0, 0, 0, 0 };
            x11_send_wm_message(&gui, gui.atom_active, data);
        }
        g_mpris_raise = 0;

        /* The engine moved on to the track read ahead: the list follows */
        if (g_eng.swaps) {
            g_eng.swaps = 0;
            pl_walk(1, 1, 1);
            /* a track that joined the list just now may stand between the two */
            for (int i = 0; i < g_pl.n && !pl_item_is(g_pl.cur, trk); i++)
                if (pl_item_is(i, trk)) pl_set_cur(i);
        }

        const char *to_load = NULL;   /* a file to open, its folder becoming the list */
        int did_seek = 0, quit = 0;
        for (int act; (act = input_pop()) != 0; ) {
            if (act == 5) { quit = 1; break; }
            int rate = trk->sample_rate > 0 ? trk->sample_rate : 44100;
            int total = (trk->total_frames > 0) ? trk->total_frames : g_eng.demo_frames;
            int skip = (int)(5.0 * rate / 1152.0 + 0.5);
            int target = 0, do_seek = 0;
            if (act == 1) {
                g_eng.paused = !g_eng.paused;
                if (!g_eng.paused) g_eng.seek_fade = 256;
            } else if (act == 65) {
                if (g_eng.paused) { g_eng.paused = 0; g_eng.seek_fade = 256; }
            } else if (act == 66) {
                g_eng.paused = 1;
            } else if (act == 67) {
                g_eng.paused = 1;
                target = 0;
                do_seek = 1;
            }
            else if (act == 3) { target = g_eng.cur_frame - skip; do_seek = 1; }
            else if (act == 4) { target = g_eng.cur_frame + skip; do_seek = 1; }
            else if (act == 6) picker_open(&picker, 0, PICK_OPEN);
            else if (act == 7) {
                int want_bar = !g_bar_mode;
                pthread_mutex_unlock(&g_lock);
                gui_set_bar(&gui, want_bar);
                pthread_mutex_lock(&g_lock);
            }
            else if (act == 8) {
                g_conv.open = !g_conv.open;
                if (g_conv.open) g_pl_open = g_eq_open = g_fbrowse.open = g_lyrics_open = g_info_open = g_libp.open = 0;
            }
            else if (act == 9) {
                if (g_conv.state == CONV_RUNNING)   conv_cancel(&g_conv);
                else if (g_conv.state == CONV_DONE) to_load = g_conv.first_out; /* hear the (first) result */
                else                                conv_start(&g_conv, trk);
            } else if (act >= 10 && act < 10 + FMT_COUNT && g_conv.state != CONV_RUNNING) {
                g_conv.format = act - 10;
                g_conv.state = CONV_IDLE;
            } else if (act >= 20 && act < 20 + CONV_QUALITIES && g_conv.state != CONV_RUNNING) {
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
                else {
                    int dir = (act == 40) ? -1 : 1;
                    engine_jump(pl_walk(dir, 0, 1), dir);
                }
            } else if (act == 50) {
                g_pl_open = !g_pl_open;
                if (g_pl_open) {
                    g_conv.open = g_eq_open = g_fbrowse.open = g_lyrics_open = g_info_open = g_libp.open = 0;
                    pl_update_filter();
                    pl_select_current();
                    pl_show_current();
                }
            } else if (act == ACT_PL_CLEAR) {
                pl_clear();
                pl_update_filter();
            } else if (act == ACT_PL_SORT) {
                static const char *const SORT_OSD[PL_SORT_COUNT] = {
                    "SORT: ARTIST", "SORT: ALBUM", "SORT: TITLE", "SORT: DURATION", "SORT: FILENAME"
                };
                static int next_sort = 0;
                int mode = next_sort % PL_SORT_COUNT;
                next_sort = (next_sort + 1) % PL_SORT_COUNT;
                pl_sort(mode);
                pl_update_filter();
                pl_select_current();
                pl_show_current();
                osd_show(SORT_OSD[mode]);
            } else if (act == ACT_BIG_COVER) {
                g_albumart.show_big = !g_albumart.show_big;
            } else if (act == ACT_REPLAYGAIN) {
                static const char *const RG_OSD[3] = { "REPLAYGAIN: OFF", "REPLAYGAIN: TRACK", "REPLAYGAIN: ALBUM" };
                g_replay_gain = (g_replay_gain + 1) % 3;
                osd_show(RG_OSD[g_replay_gain]);
            } else if (act == ACT_THEME) {
                gui_set_theme((g_theme_idx + 1) % THEME_COUNT);
                char note[32];
                snprintf(note, sizeof(note), "THEME: %s", g_theme.name);
                osd_show(note);
            } else if (act == ACT_VIZ_MODE) {
                g_viz_mode = (g_viz_mode + 1) % VIZ_COUNT;
                char note[32];
                snprintf(note, sizeof(note), "VIZ: %s", VIZ_NAME[g_viz_mode]);
                osd_show(note);
            } else if (act == ACT_AB_LOOP && trk->total_frames > 0) {
                /* The A-B loop: a press marks A, the next B and loops, the next ends it */
                char note[40], a[16], b[16];
                int here = g_eng.cur_frame;
                fmt_time(a, sizeof(a), (int)(here * 1152.0 / rate));
                if (g_eng.loop_state == 1 && here > g_eng.loop_a) {
                    g_eng.loop_b = here;
                    g_eng.loop_state = 2;
                    fmt_time(a, sizeof(a), (int)(g_eng.loop_a * 1152.0 / rate));
                    fmt_time(b, sizeof(b), (int)(here * 1152.0 / rate));
                    snprintf(note, sizeof(note), "LOOP %s - %s", a, b);
                } else if (g_eng.loop_state == 2) {
                    g_eng.loop_state = 0;
                    snprintf(note, sizeof(note), "LOOP OFF");
                } else {
                    g_eng.loop_a = here;   /* (again, if B would come before it) */
                    g_eng.loop_state = 1;
                    snprintf(note, sizeof(note), "LOOP FROM %s", a);
                }
                osd_show(note);
            } else if (act == 64) {
                /* Crossfade: off, 2, 4, 6, 8 seconds */
                char note[24];
                g_eng.xfade = (g_eng.xfade >= 8) ? 0 : g_eng.xfade + 2;
                if (g_eng.xfade) snprintf(note, sizeof(note), "CROSSFADE %d S", g_eng.xfade);
                else             snprintf(note, sizeof(note), "CROSSFADE OFF");
                osd_show(note);
            } else if (act == 62 || act == 63) {
                /* Speed: a step slower or faster, at the same pitch */
                int s = g_eng.speed_step + (act == 63 ? 1 : -1);
                if (s >= -TEMPO_NORMAL && s < TEMPO_STEPS - TEMPO_NORMAL) g_eng.speed_step = s;
                char note[24];
                snprintf(note, sizeof(note), "SPEED %gX", TEMPO_SPEED[TEMPO_NORMAL + g_eng.speed_step]);
                osd_show(note);
            } else if (act == 60) {
                /* The sleep timer: off, in 15 to 120 minutes, at the end of the track, off */
                static const int MINUTES[6] = { 15, 30, 45, 60, 90, 120 };
                char note[32];
                g_sleep_step = (g_sleep_step + 1) % 8;
                g_eng.sleep_fade = 0.0f;
                g_eng.sleep_end = (g_sleep_step == 7);
                g_eng.sleep_at = (g_sleep_step >= 1 && g_sleep_step <= 6) ? now_seconds() + MINUTES[g_sleep_step - 1] * 60.0 : 0.0;
                if (g_eng.sleep_at > 0)  snprintf(note, sizeof(note), "SLEEP IN %d MIN", MINUTES[g_sleep_step - 1]);
                else if (g_eng.sleep_end) snprintf(note, sizeof(note), "SLEEP AT TRACK END");
                else                     snprintf(note, sizeof(note), "SLEEP OFF");
                osd_show(note);
            } else if (act == 54) {
                /* Save the list: offered in the folder that holds all of it */
                char suggest[1100], dir[1024];
                pl_common_dir(dir, sizeof(dir));
                const char *home = getenv("HOME");
                snprintf(suggest, sizeof(suggest), "%s/playlist.m3u8", dir[0] ? dir : home ? home : ".");
                if (g_pl.n) picker_save_list(&picker, suggest);
                else osd_show("THE LIST IS EMPTY");
            } else if (act >= 2000 && act - 2000 < g_pl.n) {
                int i = act - 2000;
                g_pl.it[i].bad = 0; /* asked for by name: worth another try */
                pl_set_cur(i);
                if (engine_jump(i, 0)) g_eng.paused = 0;
                else osd_show("CANNOT READ THAT FILE");
            } else if (act < 0) {
                pl_remove(-act - 1);
                pl_update_filter();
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
        if (quit) break;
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
            } else if (picker.purpose == PICK_SAVE_LIST) {
                /* without .m3u or .m3u8 at the end of its name, it gets .m3u8 */
                char path[1100], note[32];
                const char *dot = strrchr(picker.out, '.');
                int named = dot && !strchr(dot, '/') && (!strcasecmp(dot, ".m3u") || !strcasecmp(dot, ".m3u8"));
                snprintf(path, sizeof(path), "%.*s%s", (int)sizeof(path) - 8, picker.out, named ? "" : ".m3u8");
                int n = strlen(picker.out) < sizeof(path) - 8 ? pl_save_m3u(path) : -1;
                if (n < 0) snprintf(note, sizeof(note), "CANNOT SAVE THERE");
                else       snprintf(note, sizeof(note), "SAVED %d TRACK%s", n, n == 1 ? "" : "S");
                osd_show(note);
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

        /* Single-instance CLI forwarding: open or enqueue paths sent by another invocation */
        if (ipc_paths) {
            int nlines = 0;
            char *first_line = NULL;
            for (char *p = ipc_paths; *p; ) {
                char *nl = strchr(p, '\n');
                size_t l = nl ? (size_t)(nl - p) : strlen(p);
                if (l > 0) {
                    if (!first_line) first_line = p;
                    nlines++;
                }
                if (nl) p = nl + 1; else break;
            }
            struct stat ist;
            if (!ipc_enqueue && nlines == 1 && first_line) {
                char *nl = strchr(first_line, '\n');
                if (nl) *nl = '\0';
                if (stat(first_line, &ist) == 0 && !S_ISDIR(ist.st_mode)) {
                    pl_set_folder(first_line);
                    if (g_pl.cur >= 0 && engine_jump(g_pl.cur, 0)) g_eng.paused = 0;
                    else osd_show("CANNOT READ THAT FILE");
                } else {
                    pl_clear();
                    int added = pl_add_path(first_line, 1, 0, 0);
                    pl_update_filter();
                    if (added > 0) { pl_set_cur(0); if (engine_jump(0, 1)) g_eng.paused = 0; }
                    else osd_show("NOTHING TO PLAY THERE");
                }
            } else if (nlines > 0) {
                int before = ipc_enqueue ? g_pl.n : 0;
                if (!ipc_enqueue) pl_clear();
                int added = 0;
                for (char *p = ipc_paths; *p; ) {
                    char *nl = strchr(p, '\n');
                    if (nl) *nl = '\0';
                    if (*p) added += pl_add_path(p, 1, 0, 0);
                    if (nl) p = nl + 1; else break;
                }
                pl_update_filter();
                if (added > 0) {
                    char note[32];
                    snprintf(note, sizeof(note), ipc_enqueue ? "%d ENQUEUED" : "%d TRACKS", added);
                    osd_show(note);
                    if (!ipc_enqueue || !trk->path[0]) {
                        pl_set_cur(before);
                        if (engine_jump(before, 1)) g_eng.paused = 0;
                    }
                } else {
                    osd_show("NOTHING TO PLAY THERE");
                }
            }
            free(ipc_paths);
            need_draw = 1;
        }

        if (to_load) {
            char path[1024];
            snprintf(path, sizeof(path), "%.*s", (int)sizeof(path) - 1, to_load);
            pl_set_folder(path);
            if (g_pl.cur >= 0 && engine_jump(g_pl.cur, 0)) g_eng.paused = 0;
            else osd_show("CANNOT READ THAT FILE");
            g_open_uri_path[0] = '\0';
        }

        /* The library's folders are looked through once the panel is on the screen saying so,
         * as that can take a moment on a slow disk */
        static int sync_said;
        if (g_lib.sync_due && !sync_said) {
            sync_said = need_draw = 1;
        } else if (g_lib.sync_due) {
            sync_said = 0;
            pthread_mutex_unlock(&g_lock);
            lib_sync();
            pthread_mutex_lock(&g_lock);
            need_draw = 1;
        }

        /* New files in the list's folders. Without the lock, as it reads the disk; a renamed
         * file's track goes on under its new name. */
        if ((fds[6].revents & POLLIN) || watch_timeout() == 0) {
            unsigned rev = (unsigned)g_pl.rev;
            pthread_mutex_unlock(&g_lock);
            int fresh = watch_poll();
            pthread_mutex_lock(&g_lock);
            if (fresh > 0) {
                char note[32];
                snprintf(note, sizeof(note), "%d NEW TRACK%s", fresh, fresh == 1 ? "" : "S");
                osd_show(note);
            }
            if ((unsigned)g_pl.rev != rev) need_draw = g_lib.sync_due = 1;   /* the library has it too */
            if (g_eng.serial == seen_serial && !first_pass) snprintf(prev_track_path, sizeof(prev_track_path), "%s", trk->path);
        }

        /* The sleep timer: as it goes off the sound fades out over 8 s, then pauses */
        now = now_seconds();
        if (g_eng.sleep_at > 0 && now >= g_eng.sleep_at) {
            float faded = g_eng.paused ? 1.0f : (float)((now - g_eng.sleep_at) / 8.0);
            if (faded >= 1.0f) {
                g_eng.sleep_at = 0;
                g_eng.sleep_fade = 0.0f;
                g_sleep_step = 0;
                if (!g_eng.paused) osd_show("SLEEP: PAUSED");
                g_eng.paused = 1;
            } else {
                g_eng.sleep_fade = faded;
            }
        }

        /* The track is over and nothing was read ahead for it */
        if (g_eng.ended) {
            if (g_eng.sleep_end) {
                /* the sleep timer's end of the track: on to the next, and paused there */
                g_eng.sleep_end = 0;
                g_sleep_step = 0;
                g_eng.ended = 0;
                int i = pl_walk(1, 1, 1);
                if (i < 0 || !engine_jump(i, 1)) {
                    g_eng.cur_frame = 0;
                    track_start(dec, trk);
                }
                g_eng.paused = 1;
                osd_show("SLEEP: PAUSED");
            } else if (g_eng.next_ready) {
                g_eng.ended = 0; /* it arrived just now: the engine takes it */
            } else {
                int was = g_pl.cur, i = pl_walk(1, 1, 1);
                /* A file cut short while it played is read again to start over with what is
                 * in it now; if nothing changed, it would only end at the same place */
                int again = 1;
                if (track_cut(trk) && was >= 0 && (i < 0 || i == was)) {
                    size_t had = trk->size;
                    again = engine_jump(was, 0) && trk->size != had;
                }
                if (i >= 0 && i == was) {
                    /* Repeating a list of one */
                    g_eng.cur_frame = 0;
                    g_eng.ended = 0;
                    if (!again) g_eng.paused = 1;
                    track_start(dec, trk);
                } else if (i < 0 || !engine_jump(i, 1)) {
                    /* Repeat off and the list is done: stop at the start of the last track */
                    g_eng.cur_frame = 0;
                    g_eng.ended = 0;
                    g_eng.paused = 1;
                    track_start(dec, trk);
                }
            }
        }

        /* A different track from the one on screen, however it came about */
        if (g_eng.serial != seen_serial || first_pass) {
            seen_serial = g_eng.serial;
            if (!first_pass) {
                if (prev_track_path[0] && prev_track_dur >= RESUME_MIN_DURATION)
                    state_resume_put(prev_track_path, prev_track_pos, prev_track_dur);
                if (trk->path[0] && trk->sample_rate > 0 && g_eng.cur_frame == 0) {
                    double dur = (double)trk->total_samples / trk->sample_rate;
                    double rp = (dur >= RESUME_MIN_DURATION) ? state_resume_get(trk->path) : 0.0;
                    if (rp >= 10.0 && rp < dur - 15.0) {
                        g_eng.cur_frame = seek_track(dec, trk, (int)(rp * trk->sample_rate / 1152.0));
                        char tbuf[16], note[32];
                        fmt_time(tbuf, sizeof(tbuf), (int)rp);
                        snprintf(note, sizeof(note), "RESUMED AT %s", tbuf);
                        osd_show(note);
                    }
                }
                state_save(trk, (trk->sample_rate > 0) ? g_eng.cur_frame * 1152.0 / trk->sample_rate : 0.0);
            }
            first_pass = 0;
            snprintf(prev_track_path, sizeof(prev_track_path), "%s", trk->path);
            prev_track_dur = (trk->sample_rate > 0) ? (double)trk->total_samples / trk->sample_rate : 0.0;
            prev_track_pos = (trk->sample_rate > 0) ? g_eng.cur_frame * 1152.0 / trk->sample_rate : 0.0;
            if (g_conv.state == CONV_DONE || g_conv.state == CONV_FAILED) g_conv.state = CONV_IDLE;
            if (g_pl.cur >= 0 && trk->path[0]) {
                PlItem *it = &g_pl.it[g_pl.cur];
                if (trk->sample_rate > 0) it->secs = (int)(trk->total_samples / trk->sample_rate);
            }
            pl_show_current();
            art_track_changed();
            lyrics_track_changed();
            pthread_mutex_unlock(&g_lock);
            lib_save();
            pthread_mutex_lock(&g_lock);
            if (g_eng.serial != seen_serial) continue;
        }
        if (trk->path[0] && trk->sample_rate > 0 && !strcmp(prev_track_path, trk->path))
            prev_track_pos = g_eng.cur_frame * 1152.0 / trk->sample_rate;

        if (trk->path[0] && trk->sample_rate > 0) {
            static unsigned heard_serial = UINT_MAX;
            int fresh = heard_serial != g_eng.serial;
            heard_serial = g_eng.serial;
            if (lib_heard(g_eng.cur_frame * 1152.0 / trk->sample_rate, (double)trk->total_samples / trk->sample_rate, fresh))
                lib_played(lib_of_track(trk), (long long)time(NULL));
        }

        /* Read the next track ahead of time, so the two join without a gap */
        int upcoming = (trk->path[0] && !g_eng.paused && !g_eng.ended && g_repeat != REPEAT_ONE) ? pl_walk(1, 1, 0) : -1;
        if (g_eng.next_ready && !g_eng.fading && (upcoming < 0 || !pl_item_is(upcoming, &g_eng.next))) {
            track_free(&g_eng.next);
            g_eng.next_ready = 0;
        }
        if (!g_eng.next_ready && upcoming >= 0 && upcoming != g_pl.cur && trk->sample_rate > 0 &&
            (trk->total_frames - g_eng.cur_frame) * 1152.0 / trk->sample_rate < 8.0 + g_eng.xfade) {
            static Track ahead;
            memset(&ahead, 0, sizeof(ahead));
            int shared = pl_shares(upcoming, trk);   /* the next of a sheet's tracks: quick, so under the lock */
            if (!shared) pthread_mutex_unlock(&g_lock);
            int ok = pl_load(upcoming, &ahead, shared ? trk : NULL);   /* the list changes only on this thread */
            if (!shared) pthread_mutex_lock(&g_lock);
            if (ok) {
                g_eng.next = ahead;
                g_eng.next_ready = 1;
            } else {
                g_pl.it[upcoming].bad = 1;
            }
        }

        /* The tags and lengths of more list items, for a few milliseconds each time around */
        if (probe_at >= g_pl.n) probe_at = 0;
        uint64_t names = g_pl.rev;
        double enough = now_seconds() + PROBE_MS / 1000.0;
        for (; probe_at < g_pl.n; probe_at++) {
            if (g_pl.it[probe_at].probed) continue;
            pthread_mutex_unlock(&g_lock);
            pl_probe(&g_pl.it[probe_at]);
            pthread_mutex_lock(&g_lock);
            if (now_seconds() >= enough) break;
        }
        /* ... and when that is done, of the library */
        while (now_seconds() < enough && lib_pending()) {
            pthread_mutex_unlock(&g_lock);
            lib_read_next();
            pthread_mutex_lock(&g_lock);
        }
        if (g_pl_open && g_pl.rev != names && now_seconds() >= next_frame) need_draw = 1;

        mpris_sync();
        pthread_cond_signal(&g_cond);

        now = now_seconds();
        int should_draw = gui_is_visible(&gui) && (need_draw || (!g_eng.paused && now >= next_frame) ||
                          (g_pressed_frames > 0 && now >= next_frame) ||
                          (g_pl_filtering && now >= next_frame) ||
                          (g_conv.running && now >= next_frame) ||
                          (g_osd_until > 0.0 && now >= g_osd_until && last_frame < g_osd_until));
        if (should_draw) {
            int total = (trk->total_frames > 0) ? trk->total_frames : g_eng.demo_frames;
            Mp3FrameHeader hdr = g_eng.hdr;
            memcpy(&view, dec, sizeof(view));
            if (gui.mode == 3) render_tui_frame(&view, &hdr, trk, g_eng.cur_frame, total, g_eng.paused);
            else if (g_bar_mode) render_bar_frame(&view, trk, g_eng.cur_frame, total, trk->sample_rate, g_eng.paused);
            else                 render_gui_frame(&view, &hdr, trk, g_eng.cur_frame, total, g_eng.paused, picker.pid > 0 && picker.purpose == PICK_OPEN);
            last_frame = now;
            next_frame = now + (g_eng.paused ? 0.1 : 0.05);
            need_draw = 0;
            pthread_mutex_unlock(&g_lock);
            gui_present(&gui);
            pthread_mutex_lock(&g_lock);
        }
    }

    g_eng.stop = 1;
    pthread_cond_signal(&g_cond);
    double position = (trk->sample_rate > 0) ? g_eng.cur_frame * 1152.0 / trk->sample_rate : 0.0;
    double duration = (trk->sample_rate > 0) ? (double)trk->total_samples / trk->sample_rate : 0.0;
    pthread_mutex_unlock(&g_lock);
    pthread_join(engine, NULL);

    gui_save_pos(&gui);
    if (trk->path[0] && duration >= RESUME_MIN_DURATION)
        state_resume_put(trk->path, position, duration);
    state_save(trk, position);
    lib_save();
    picker_cancel(&picker);
    conv_cancel(&g_conv);
    watch_close();
    if (g_albumart.file_is_temp) unlink(g_albumart.file);

    ipc_close();
    gui_close(&gui);
    if (g_eng.wake_fd[0] >= 0) close(g_eng.wake_fd[0]);
    if (g_eng.wake_fd[1] >= 0) close(g_eng.wake_fd[1]);
    audio_close(&g_eng.ao);
    bus_close();
    track_free(trk);
    track_free(&g_eng.next);
    return 0;
}
