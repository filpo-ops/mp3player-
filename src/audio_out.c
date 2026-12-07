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

void audio_init(RawAudioOut *ao, int sample_rate, int channels) {
    memset(ao, 0, sizeof(*ao));
    ao->oss_fd = -1;
    ao->sample_rate = sample_rate;
    ao->channels = channels;
    ao->bits = 32;
    ao->dither = 0x9E3779B9u;
#ifdef __linux__
    ao->oss_fd = open("/dev/dsp", O_WRONLY);
    if (ao->oss_fd >= 0) {
        /* 32-bit words if the device takes them, else 16 */
        int fmt = AFMT_S32_LE, chs = channels, rate = sample_rate;
        if (ioctl(ao->oss_fd, SNDCTL_DSP_SETFMT, &fmt) < 0 || fmt != AFMT_S32_LE) {
            fmt = AFMT_S16_LE;
            ao->bits = 16;
        }
        if ((ao->bits == 16 && (ioctl(ao->oss_fd, SNDCTL_DSP_SETFMT, &fmt) < 0 || fmt != AFMT_S16_LE)) ||
            ioctl(ao->oss_fd, SNDCTL_DSP_CHANNELS, &chs) < 0 || chs != channels ||
            ioctl(ao->oss_fd, SNDCTL_DSP_SPEED, &rate) < 0) {
            close(ao->oss_fd);
            ao->oss_fd = -1;
            ao->bits = 32;
        } else {
            return;
        }
    }
#endif
    char cmd[448];
    snprintf(cmd, sizeof(cmd),
             "pw-cat -p --raw --format=s32 --channels=%d --rate=%d - 2>/dev/null || "
             "pacat --format=s32le --channels=%d --rate=%d 2>/dev/null || "
             "aplay -q -f S32_LE -c %d -r %d - 2>/dev/null || "
             "aplay -q -D plug:default -f S32_LE -c %d -r %d - 2>/dev/null",
             channels, sample_rate, channels, sample_rate, channels, sample_rate, channels, sample_rate);
    ao->pipe_fp = popen(cmd, "we"); /* not inherited by file dialogs */
    if (ao->pipe_fp) {
        /* A small pipe keeps the GUI and the speakers within ~100 ms of each other */
        fcntl(fileno(ao->pipe_fp), F_SETPIPE_SZ, 16384);
    }
}

/* Returns 0 when there is no working sink, so the caller must pace playback itself */
int audio_write(RawAudioOut *ao, const int32_t *pcm, int samples, int channels) {
    int fd = (ao->oss_fd >= 0) ? ao->oss_fd : (ao->pipe_fp ? fileno(ao->pipe_fp) : -1);
    if (fd < 0 || ao->broken) return 0;
    static union { int32_t w32[1152 * 2]; int16_t w16[1152 * 2]; } out;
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
        size_t left = (size_t)n * (ao->bits / 8);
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

void audio_close(RawAudioOut *ao) {
    if (ao->oss_fd >= 0) close(ao->oss_fd);
    if (ao->pipe_fp) pclose(ao->pipe_fp);
    ao->oss_fd = -1;
    ao->pipe_fp = NULL;
}

