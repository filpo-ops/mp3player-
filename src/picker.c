/* The desktop's file dialog (kdialog or zenity) run as a child process, polled without blocking */
#include "picker.h"

#define AUDIO_PATTERNS "*.mp3 *.flac *.wav *.aif *.aiff *.aifc *.ogg *.oga *.opus *.m4a *.m4b *.m3u *.m3u8 *.pls *.cue " \
                       "*.MP3 *.FLAC *.WAV *.AIF *.AIFF *.AIFC *.OGG *.OGA *.OPUS *.M4A *.M4B *.M3U *.M3U8 *.PLS *.CUE"

static int find_dialog(const char *prog, char *out, size_t max) {
    const char *path = getenv("PATH");
    if (!path || !path[0]) path = "/usr/local/bin:/usr/bin:/bin";
    while (*path) {
        size_t len = strcspn(path, ":");
        int n = len ? snprintf(out, max, "%.*s/%s", (int)len, path, prog)
                    : snprintf(out, max, "./%s", prog);
        if (n > 0 && (size_t)n < max && access(out, X_OK) == 0) return 1;
        path += len + (path[len] == ':');
    }
    return 0;
}

/* Run the dialog directly with execv (no shell, no setenv after fork, O_CLOEXEC pipe) */
static void picker_spawn_argv(FilePicker *pk, const char *exe, char *const argv[], int multi, int purpose) {
    if (pk->pid > 0) return;
    pk->purpose = purpose;
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) < 0) return;
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return; }
    if (pid == 0) {
        sigset_t empty;
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, NULL);
        signal(SIGPIPE, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        dup2(fds[1], STDOUT_FILENO);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        close(fds[0]);
        close(fds[1]);
        execv(exe, argv);
        _exit(127);
    }
    close(fds[1]);
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL, 0) | O_NONBLOCK);
    pk->pid = pid;
    pk->fd = fds[0];
    pk->len = 0;
    pk->multi = multi;
}

void picker_open(FilePicker *pk, int multi, int purpose) {
    char exe[512];
    const char *home = getenv("HOME");
    if (!home || !home[0]) home = ".";
    if (find_dialog("kdialog", exe, sizeof(exe))) {
        char filt[320];
        snprintf(filt, sizeof(filt), "Audio (%s)", AUDIO_PATTERNS);
        if (multi) {
            char *argv[] = { "kdialog", "--getopenfilename", (char *)home, filt, "--multiple", "--separate-output", NULL };
            picker_spawn_argv(pk, exe, argv, multi, purpose);
        } else {
            char *argv[] = { "kdialog", "--getopenfilename", (char *)home, filt, NULL };
            picker_spawn_argv(pk, exe, argv, multi, purpose);
        }
    } else if (find_dialog("zenity", exe, sizeof(exe))) {
        char filt[340];
        snprintf(filt, sizeof(filt), "--file-filter=Audio | %s", AUDIO_PATTERNS);
        if (multi) {
            char *argv[] = { "zenity", "--file-selection", "--multiple", "--separator=\n", filt, NULL };
            picker_spawn_argv(pk, exe, argv, multi, purpose);
        } else {
            char *argv[] = { "zenity", "--file-selection", filt, NULL };
            picker_spawn_argv(pk, exe, argv, multi, purpose);
        }
    }
}

/* A dialog asking where to save a playlist, suggesting the path suggest */
void picker_save_list(FilePicker *pk, const char *suggest) {
    char exe[512];
    if (!suggest) suggest = "playlist.m3u8";
    if (find_dialog("kdialog", exe, sizeof(exe))) {
        char *argv[] = { "kdialog", "--getsavefilename", (char *)suggest, "Playlist (*.m3u8 *.m3u)", NULL };
        picker_spawn_argv(pk, exe, argv, 0, PICK_SAVE_LIST);
    } else if (find_dialog("zenity", exe, sizeof(exe))) {
        char fn[1200];
        snprintf(fn, sizeof(fn), "--filename=%s", suggest);
        char *argv[] = { "zenity", "--file-selection", "--save", "--confirm-overwrite", fn, "--file-filter=Playlist | *.m3u8 *.m3u", NULL };
        picker_spawn_argv(pk, exe, argv, 0, PICK_SAVE_LIST);
    }
}

static void picker_finish(FilePicker *pk) {
    close(pk->fd);
    waitpid(pk->pid, NULL, 0);
    pk->pid = 0;
    pk->fd = -1;
}

/* Returns 1 once the dialog has closed with something chosen: pk->out then holds
 * the path (or, for multi, the paths one per line) */
int picker_poll(FilePicker *pk) {
    if (pk->pid <= 0) return 0;
    char discard[512];
    for (;;) {
        size_t avail = sizeof(pk->out) - 1 - (size_t)pk->len;
        ssize_t r = avail > 0 ? read(pk->fd, pk->out + pk->len, avail) : read(pk->fd, discard, sizeof(discard));
        if (r > 0) {
            if (avail > 0) pk->len += (int)r;
            continue;
        }
        if (r < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
        break; /* EOF: the dialog closed */
    }
    picker_finish(pk);
    pk->out[pk->len] = '\0';
    if (!pk->multi) pk->out[strcspn(pk->out, "\r\n")] = '\0';
    else if (pk->len >= (int)sizeof(pk->out) - 1) {
        /* If truncated at 64 KB, drop the incomplete trailing line */
        char *nl = strrchr(pk->out, '\n');
        if (nl) nl[1] = '\0';
    }
    return pk->out[0] != '\0' && pk->out[0] != '\n';
}

void picker_cancel(FilePicker *pk) {
    if (pk->pid <= 0) return;
    kill(pk->pid, SIGTERM);
    close(pk->fd);
    int reaped = 0;
    for (int tries = 0; tries < 20; tries++) {
        pid_t w = waitpid(pk->pid, NULL, WNOHANG);
        if (w == pk->pid || (w < 0 && errno == ECHILD)) { reaped = 1; break; }
        usleep(10000);
    }
    if (!reaped) { kill(pk->pid, SIGKILL); waitpid(pk->pid, NULL, 0); }
    pk->pid = 0;
    pk->fd = -1;
}

