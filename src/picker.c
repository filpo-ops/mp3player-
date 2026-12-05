/* The desktop's file dialog (kdialog or zenity) run as a child process, polled without blocking */
#include "picker.h"

#define AUDIO_PATTERNS "*.mp3 *.flac *.wav *.aif *.aiff *.ogg *.oga *.m3u *.m3u8 *.pls *.cue " \
                       "*.MP3 *.FLAC *.WAV *.AIF *.AIFF *.OGG *.OGA *.M3U *.M3U8 *.PLS *.CUE"

/* Run the dialog command cmd in a shell, its output into a pipe; start, if given,
 * is in $PICK_START for it, so no quoting is needed */
static void picker_spawn(FilePicker *pk, const char *cmd, const char *start, int multi, int purpose) {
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
        if (start) setenv("PICK_START", start, 1);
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

void picker_open(FilePicker *pk, int multi, int purpose) {
    /* exec replaces the shell, so killing pid closes the dialog itself; zenity's
     * separator is a quoted newline */
    char cmd[1024];
    snprintf(cmd, sizeof(cmd),
             "exec 2>/dev/null; "
             "if command -v kdialog >/dev/null; then exec kdialog --getopenfilename \"$HOME\" 'Audio (%s)'%s; "
             "elif command -v zenity >/dev/null; then exec zenity --file-selection%s --file-filter='Audio | %s'; fi",
             AUDIO_PATTERNS, multi ? " --multiple --separate-output" : "",
             multi ? " --multiple --separator='\n'" : "", AUDIO_PATTERNS);
    picker_spawn(pk, cmd, NULL, multi, purpose);
}

/* A dialog asking where to save a playlist, suggesting the path suggest */
void picker_save_list(FilePicker *pk, const char *suggest) {
    picker_spawn(pk,
                 "exec 2>/dev/null; "
                 "if command -v kdialog >/dev/null; then exec kdialog --getsavefilename \"$PICK_START\" 'Playlist (*.m3u8 *.m3u)'; "
                 "elif command -v zenity >/dev/null; then exec zenity --file-selection --save --confirm-overwrite "
                 "--filename=\"$PICK_START\" --file-filter='Playlist | *.m3u8 *.m3u'; fi",
                 suggest, 0, PICK_SAVE_LIST);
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

void picker_cancel(FilePicker *pk) {
    if (pk->pid <= 0) return;
    kill(pk->pid, SIGTERM);
    picker_finish(pk);
}

