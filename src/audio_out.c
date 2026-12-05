/* Sound output: OSS /dev/dsp when it exists, else raw PCM piped to pw-cat, pacat or aplay */
#include "audio_out.h"
#ifdef __linux__
#include <linux/soundcard.h>
#endif

/* ============================================================================
 * RAW KERNEL / PIPEWIRE AUDIO OUTPUT ENGINE
 * ============================================================================ */

void audio_init(RawAudioOut *ao, int sample_rate, int channels) {
    memset(ao, 0, sizeof(*ao));
    ao->oss_fd = -1;
    ao->sample_rate = sample_rate;
    ao->channels = channels;
#ifdef __linux__
    ao->oss_fd = open("/dev/dsp", O_WRONLY);
    if (ao->oss_fd >= 0) {
        int fmt = AFMT_S16_LE, chs = channels, rate = sample_rate;
        if (ioctl(ao->oss_fd, SNDCTL_DSP_SETFMT, &fmt) < 0 || fmt != AFMT_S16_LE ||
            ioctl(ao->oss_fd, SNDCTL_DSP_CHANNELS, &chs) < 0 || chs != channels ||
            ioctl(ao->oss_fd, SNDCTL_DSP_SPEED, &rate) < 0) {
            close(ao->oss_fd);
            ao->oss_fd = -1;
        } else {
            return;
        }
    }
#endif
    char cmd[320];
    snprintf(cmd, sizeof(cmd),
             "pw-cat -p --raw --format=s16 --channels=%d --rate=%d - 2>/dev/null || "
             "pacat --format=s16le --channels=%d --rate=%d 2>/dev/null || "
             "aplay -q -f S16_LE -c %d -r %d - 2>/dev/null",
             channels, sample_rate, channels, sample_rate, channels, sample_rate);
    ao->pipe_fp = popen(cmd, "we"); /* not inherited by file dialogs */
    if (ao->pipe_fp) {
        /* A small pipe keeps the GUI and the speakers within ~100 ms of each other */
        fcntl(fileno(ao->pipe_fp), F_SETPIPE_SZ, 16384);
    }
}

/* Returns 0 when there is no working sink, so the caller must pace playback itself */
int audio_write(RawAudioOut *ao, const int16_t *pcm, int samples, int channels) {
    int fd = (ao->oss_fd >= 0) ? ao->oss_fd : (ao->pipe_fp ? fileno(ao->pipe_fp) : -1);
    if (fd < 0 || ao->broken) return 0;
    const uint8_t *p = (const uint8_t *)pcm;
    size_t left = (size_t)samples * channels * sizeof(int16_t);
    while (left > 0) {
        ssize_t r = write(fd, p, left);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { ao->broken = 1; return 0; }
        p += r;
        left -= (size_t)r;
    }
    return 1;
}

void audio_close(RawAudioOut *ao) {
    if (ao->oss_fd >= 0) close(ao->oss_fd);
    if (ao->pipe_fp) pclose(ao->pipe_fp);
    ao->oss_fd = -1;
    ao->pipe_fp = NULL;
}

