/* Sound output: OSS /dev/dsp when it exists, else raw PCM piped to pw-cat, pacat or aplay.
 * 24-bit samples go out as 32-bit words; a sink that only takes 16 gets them dithered. */
#include "audio_out.h"
#ifdef __linux__
#include <linux/soundcard.h>
#ifndef AFMT_S32_LE
#define AFMT_S32_LE 0x00001000   /* OSS 4's value; older headers lack it */
#endif
#endif

/* ============================================================================
 * RAW KERNEL / PIPEWIRE AUDIO OUTPUT ENGINE
 * ============================================================================ */

/* Search $PATH for an executable before fork(), so the child stays async-signal-safe */
static int find_exec(const char *prog, char *out, size_t max) {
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

static int spawn_sink(const char *exe, char *const argv[], int *fd_out, pid_t *pid_out) {
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) < 0) return 0;
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return 0; }
    if (pid == 0) {
        /* Unblock signals inherited from engine_main and restore SIGPIPE */
        sigset_t empty;
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, NULL);
        signal(SIGPIPE, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        dup2(fds[0], STDIN_FILENO);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        close(fds[0]);
        close(fds[1]);
        execv(exe, argv);
        _exit(127);
    }
    close(fds[0]);
    /* A small pipe keeps the GUI and the speakers within ~100 ms of each other */
    fcntl(fds[1], F_SETPIPE_SZ, 16384);
    *fd_out = fds[1];
    *pid_out = pid;
    return 1;
}

static int socket_exists(const char *path) {
    struct stat st;
    return path && path[0] && stat(path, &st) == 0;
}

static int audio_try_oss(RawAudioOut *ao, int sample_rate, int channels) {
#ifdef __linux__
    ao->oss_fd = open("/dev/dsp", O_WRONLY | O_CLOEXEC);
    if (ao->oss_fd >= 0) {
        /* 32-bit words if the device takes them, else 16 */
        int fmt = AFMT_S32_LE, chs = channels, rate = sample_rate;
        if (ioctl(ao->oss_fd, SNDCTL_DSP_SETFMT, &fmt) < 0 || fmt != AFMT_S32_LE) {
            fmt = AFMT_S16_LE;
            ao->bits = 16;
        }
        if ((ao->bits == 16 && (ioctl(ao->oss_fd, SNDCTL_DSP_SETFMT, &fmt) < 0 || fmt != AFMT_S16_LE)) ||
            ioctl(ao->oss_fd, SNDCTL_DSP_CHANNELS, &chs) < 0 || chs != channels ||
            ioctl(ao->oss_fd, SNDCTL_DSP_SPEED, &rate) < 0 ||
            abs(rate - sample_rate) * 20 > sample_rate) {
            close(ao->oss_fd);
            ao->oss_fd = -1;
            ao->bits = 32;
        } else {
            return 1;
        }
    }
#else
    (void)ao; (void)sample_rate; (void)channels;
#endif
    return 0;
}

static int audio_try_pw(RawAudioOut *ao, char *ch_eq, char *rate_eq) {
    char exe[512];
    if (!find_exec("pw-cat", exe, sizeof(exe))) return 0;
    char *argv[] = { "pw-cat", "-p", "--raw", "--format=s32", "--latency=30ms", ch_eq, rate_eq, "-", NULL };
    return spawn_sink(exe, argv, &ao->pipe_fd, &ao->pid);
}

static int audio_try_pa(RawAudioOut *ao, char *ch_eq, char *rate_eq) {
    char exe[512];
    if (!find_exec("pacat", exe, sizeof(exe))) return 0;
    char *argv[] = { "pacat", "--format=s32le", "--latency-msec=30", ch_eq, rate_eq, NULL };
    return spawn_sink(exe, argv, &ao->pipe_fd, &ao->pid);
}

static int audio_try_alsa(RawAudioOut *ao, char *ch_s, char *rate_s) {
    char exe[512];
    if (!find_exec("aplay", exe, sizeof(exe))) return 0;
    char *argv[] = { "aplay", "-q", "-D", "plug:default", "-B", "40000", "-f", "S32_LE", "-c", ch_s, "-r", rate_s, "-", NULL };
    return spawn_sink(exe, argv, &ao->pipe_fd, &ao->pid);
}

void audio_init(RawAudioOut *ao, int sample_rate, int channels) {
    memset(ao, 0, sizeof(*ao));
    ao->oss_fd = -1;
    ao->pipe_fd = -1;
    ao->sample_rate = sample_rate;
    ao->channels = channels;
    ao->bits = 32;
    ao->dither = 0x9E3779B9u;

    char ch_s[16], rate_s[16], ch_eq[32], rate_eq[32];
    snprintf(ch_s, sizeof(ch_s), "%d", channels);
    snprintf(rate_s, sizeof(rate_s), "%d", sample_rate);
    snprintf(ch_eq, sizeof(ch_eq), "--channels=%d", channels);
    snprintf(rate_eq, sizeof(rate_eq), "--rate=%d", sample_rate);

    /* Optional backend override: MP3_PLAYER_AUDIO=pipewire|pulse|alsa|oss|none */
    const char *pref = getenv("MP3_PLAYER_AUDIO");
    if (pref && pref[0]) {
        if (!strcasecmp(pref, "none") || !strcasecmp(pref, "null")) { ao->broken = 1; return; }
        if (!strcasecmp(pref, "oss")) { if (audio_try_oss(ao, sample_rate, channels)) return; ao->broken = 1; return; }
        if (!strcasecmp(pref, "pipewire") || !strcasecmp(pref, "pw-cat")) { if (audio_try_pw(ao, ch_eq, rate_eq)) return; ao->broken = 1; return; }
        if (!strcasecmp(pref, "pulse") || !strcasecmp(pref, "pacat")) { if (audio_try_pa(ao, ch_eq, rate_eq)) return; ao->broken = 1; return; }
        if (!strcasecmp(pref, "alsa") || !strcasecmp(pref, "aplay")) { if (audio_try_alsa(ao, ch_s, rate_s)) return; ao->broken = 1; return; }
    }

    if (audio_try_oss(ao, sample_rate, channels)) return;

    /* Prefer whichever sound server is actually running: PipeWire -> PulseAudio -> ALSA */
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    char pw_sock[512] = "", pa_sock[512] = "";
    if (runtime && runtime[0]) {
        snprintf(pw_sock, sizeof(pw_sock), "%s/pipewire-0", runtime);
        snprintf(pa_sock, sizeof(pa_sock), "%s/pulse/native", runtime);
    }
    int have_pw = getenv("PIPEWIRE_REMOTE") || socket_exists(pw_sock);
    int have_pa = getenv("PULSE_SERVER") || socket_exists(pa_sock);

    if (have_pw && audio_try_pw(ao, ch_eq, rate_eq)) return;
    if (have_pa && audio_try_pa(ao, ch_eq, rate_eq)) return;
    if (!have_pw && audio_try_pw(ao, ch_eq, rate_eq)) return;
    if (!have_pa && audio_try_pa(ao, ch_eq, rate_eq)) return;
    if (audio_try_alsa(ao, ch_s, rate_s)) return;
    ao->broken = 1;
}

/* Returns 0 when there is no working sink, so the caller must pace playback itself */
int audio_write(RawAudioOut *ao, const int32_t *pcm, int samples, int channels) {
    int fd = (ao->oss_fd >= 0) ? ao->oss_fd : (ao->pid > 0 ? ao->pipe_fd : -1);
    if (fd < 0 || ao->broken) return 0;
    union { int32_t w32[1152 * 2]; int16_t w16[1152 * 2]; } out;
    int total = samples * channels;
    for (int off = 0; off < total; ) {
        int n = total - off;
        if (n > 1152 * 2) n = 1152 * 2;
        for (int i = 0; i < n; i++) {
            if (ao->bits == 32) {
                out.w32[i] = (int32_t)((uint32_t)pcm[off + i] << 8);
            } else {
                /* TPDF dither: the sum of two uniform random numbers in -128..+127 */
                ao->dither = ao->dither * 1664525u + 1013904223u;
                int32_t r1 = (int32_t)(ao->dither >> 24) - 128;
                ao->dither = ao->dither * 1664525u + 1013904223u;
                int32_t r2 = (int32_t)(ao->dither >> 24) - 128;
                int32_t s = (pcm[off + i] + r1 + r2 + 128) >> 8;   /* + 128: rounded, not floored */
                out.w16[i] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
            }
        }
        const uint8_t *p = (const uint8_t *)out.w32;
        size_t left = (size_t)n * (size_t)(ao->bits / 8);
        while (left > 0) {
            ssize_t r = write(fd, p, left);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) { ao->broken = 1; return 0; }
            p += r;
            left -= (size_t)r;
        }
        off += n;
    }
    return 1;
}

static void audio_shutdown(RawAudioOut *ao, int drain) {
    if (ao->oss_fd >= 0) {
#ifdef __linux__
        if (!drain) ioctl(ao->oss_fd, SNDCTL_DSP_RESET, 0);
#endif
        close(ao->oss_fd);
        ao->oss_fd = -1;
    }
    if (ao->pid > 0) {
        if (ao->pipe_fd >= 0) { close(ao->pipe_fd); ao->pipe_fd = -1; }
        int reaped = 0;
        if (drain) {
            /* Give the sink up to ~200 ms to drain buffered audio, then terminate it cleanly */
            for (int tries = 0; tries < 20; tries++) {
                pid_t w = waitpid(ao->pid, NULL, WNOHANG);
                if (w == ao->pid || (w < 0 && errno == ECHILD)) { reaped = 1; break; }
                usleep(10000);
            }
        }
        if (!reaped) {
            kill(ao->pid, SIGTERM);
            int limit = drain ? 20 : 10;
            for (int tries = 0; tries < limit; tries++) {
                pid_t w = waitpid(ao->pid, NULL, WNOHANG);
                if (w == ao->pid || (w < 0 && errno == ECHILD)) { reaped = 1; break; }
                usleep(drain ? 10000 : 5000);
            }
            if (!reaped) { kill(ao->pid, SIGKILL); waitpid(ao->pid, NULL, 0); }
        }
        ao->pid = 0;
    }
    ao->sample_rate = 0;
    ao->channels = 0;
    ao->broken = 0;
}

void audio_close(RawAudioOut *ao) {
    audio_shutdown(ao, 1);
}

void audio_drop(RawAudioOut *ao) {
    audio_shutdown(ao, 0);
}

