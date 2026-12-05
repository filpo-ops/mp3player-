/* Writing audio files: one interface over the WAV, AIFF, FLAC and MP3 writers, and the resampler MP3 output needs */
#include "writer.h"
#include "track.h"

static void rs_init(Resampler *r, int channels, int from, int to) {
    memset(r, 0, sizeof(*r));
    r->channels = channels;
    r->step = (double)from / to;
    double fc = 0.46 * (to < from ? (double)to / from : 1.0); /* cutoff, cycles per input sample */
    for (int p = 0; p < RS_PHASES; p++) {
        double sum = 0.0;
        for (int j = 0; j < RS_TAPS; j++) {
            double t = j - (RS_TAPS / 2 - 1) - (double)p / RS_PHASES;
            double sinc = (t == 0.0) ? 2.0 * fc : sin(2.0 * M_PI * fc * t) / (M_PI * t);
            double win = 0.42 + 0.5 * cos(M_PI * t / (RS_TAPS / 2)) + 0.08 * cos(2.0 * M_PI * t / (RS_TAPS / 2));
            r->kernel[p][j] = (float)(sinc * win);
            sum += sinc * win;
        }
        for (int j = 0; j < RS_TAPS; j++) r->kernel[p][j] = (float)(r->kernel[p][j] / sum);
    }
    r->len = RS_TAPS / 2 - 1; /* history of silence before the first sample */
    r->pos = r->len;
}

/* Feed n interleaved samples (n <= 1152); emits through the MP3 encoder */
static void rs_push(Resampler *r, const float *in, int n, Mp3Enc *e) {
    for (int i = 0; i < n; i++)
        for (int c = 0; c < r->channels; c++) r->hist[c][r->len + i] = in[i * r->channels + c];
    r->len += n;
    float out[2];
    while ((int)r->pos + RS_TAPS / 2 + 1 < r->len) {
        int base = (int)r->pos;
        const float *k = r->kernel[(int)((r->pos - base) * RS_PHASES)];
        for (int c = 0; c < r->channels; c++) {
            const float *h = &r->hist[c][base - (RS_TAPS / 2 - 1)];
            float sum = 0.0f;
            for (int j = 0; j < RS_TAPS; j++) sum += h[j] * k[j];
            out[c] = sum;
        }
        mp3enc_push(e, out, 1);
        r->pos += r->step;
    }
    int drop = (int)r->pos - (RS_TAPS / 2 - 1);
    for (int c = 0; c < r->channels; c++) memmove(r->hist[c], r->hist[c] + drop, sizeof(float) * (size_t)(r->len - drop));
    r->len -= drop;
    r->pos -= drop;
}

static size_t riff_info(uint8_t *p, const char *artist, const char *song) {
    size_t n = 12;
    const char *ids[2] = { "INAM", "IART" }, *texts[2] = { song, artist };
    for (int k = 0; k < 2; k++) {
        size_t len = strlen(texts[k]) + 1;
        if (len == 1) continue;
        memcpy(p + n, ids[k], 4);
        put_le32(p + n + 4, (uint32_t)len);
        memcpy(p + n + 8, texts[k], len);
        n += 8 + len;
        if (len & 1) p[n++] = 0;
    }
    if (n == 12) return 0;
    memcpy(p, "LIST", 4);
    put_le32(p + 4, (uint32_t)(n - 8));
    memcpy(p + 8, "INFO", 4);
    return n;
}

/* Header for the WAV / AIFF data written so far (rewritten at the end with the sizes) */
static void pcm_header(Writer *w) {
    uint8_t h[512];
    size_t n = 0;
    uint32_t bytes = (uint32_t)(w->samples * w->channels * (w->bits / 8)), align = (uint32_t)w->channels * (w->bits / 8);
    if (w->format == FMT_WAV) {
        uint8_t info[300];
        size_t il = riff_info(info, w->artist, w->song);
        memcpy(h, "RIFF", 4);
        put_le32(h + 4, (uint32_t)(4 + 24 + il + 8 + bytes + (bytes & 1)));
        memcpy(h + 8, "WAVEfmt ", 8);
        put_le32(h + 16, 16);
        put_le16(h + 20, 1);
        put_le16(h + 22, (uint32_t)w->channels);
        put_le32(h + 24, (uint32_t)w->sample_rate);
        put_le32(h + 28, (uint32_t)w->sample_rate * align);
        put_le16(h + 32, align);
        put_le16(h + 34, (uint32_t)w->bits);
        memcpy(h + 36, info, il);
        n = 36 + il;
        memcpy(h + n, "data", 4);
        put_le32(h + n + 4, bytes);
        n += 8;
    } else {
        memcpy(h, "FORM", 4);
        memcpy(h + 8, "AIFFCOMM", 8);
        put_be32(h + 16, 18);
        put_be16(h + 20, (uint32_t)w->channels);
        put_be32(h + 22, (uint32_t)w->samples);
        put_be16(h + 26, (uint32_t)w->bits);
        /* sample rate as an 80-bit extended float */
        int e;
        double m = frexp((double)w->sample_rate, &e);
        uint64_t mant = (uint64_t)ldexp(m, 64);
        put_be16(h + 28, (uint32_t)(e + 16382));
        put_be32(h + 30, (uint32_t)(mant >> 32));
        put_be32(h + 34, (uint32_t)mant);
        n = 38;
        const char *ids[2] = { "NAME", "AUTH" }, *texts[2] = { w->song, w->artist };
        for (int k = 0; k < 2; k++) {
            size_t len = strlen(texts[k]);
            if (!len) continue;
            memcpy(h + n, ids[k], 4);
            put_be32(h + n + 4, (uint32_t)len);
            memcpy(h + n + 8, texts[k], len);
            n += 8 + len;
            if (len & 1) h[n++] = 0;
        }
        memcpy(h + n, "SSND", 4);
        put_be32(h + n + 4, 8 + bytes);
        memset(h + n + 8, 0, 8); /* offset, block size */
        n += 16;
        put_be32(h + 4, (uint32_t)(n - 8 + bytes + (bytes & 1)));
    }
    fwrite(h, 1, n, w->f);
}

int writer_open(Writer *w, const char *path, int format, int channels, int rate, int bits,
                       int kbps, const char *artist, const char *song) {
    memset(w, 0, sizeof(*w));
    w->format = format;
    w->channels = channels;
    w->sample_rate = rate;
    w->bits = bits;
    snprintf(w->artist, sizeof(w->artist), "%s", artist);
    snprintf(w->song, sizeof(w->song), "%s", song);
    if (format == FMT_MP3) {
        /* Resample rates MPEG-1 cannot carry to the nearest family member */
        int to = (rate == 32000 || rate == 44100 || rate == 48000) ? rate :
                 (rate % 11025 == 0) ? 44100 : (rate <= 16000 && rate % 8000 == 0) ? 32000 : 48000;
        w->mp3 = (Mp3Enc *)malloc(sizeof(Mp3Enc));
        if (!w->mp3 || !mp3enc_init(w->mp3, channels, to, kbps)) { free(w->mp3); return 0; }
        if (to != rate) {
            w->rs = (Resampler *)malloc(sizeof(Resampler));
            if (!w->rs) { free(w->mp3); return 0; }
            rs_init(w->rs, channels, rate, to);
        }
    }
    w->f = fopen(path, "wb");
    if (!w->f) { free(w->mp3); free(w->rs); return 0; }
    if (format == FMT_WAV || format == FMT_AIFF) pcm_header(w);
    if (format == FMT_FLAC) {
        w->flac = (FlacEnc *)calloc(1, sizeof(FlacEnc));
        if (!w->flac) { fclose(w->f); return 0; }
        w->flac->channels = channels;
        w->flac->bits = bits;
        w->flac->sample_rate = rate;
        md5_init(&w->flac->md5);
        uint8_t head[8 + 34];
        memcpy(head, "fLaC", 4);
        int has_tags = artist[0] || song[0];
        head[4] = has_tags ? 0x00 : 0x80; /* STREAMINFO, last block unless tags follow */
        head[5] = 0; head[6] = 0; head[7] = 34;
        flac_streaminfo(w->flac, head + 8);
        fwrite(head, 1, sizeof(head), w->f);
        if (has_tags) {
            uint8_t vc[256];
            static const char VENDOR[] = "mp3_player";
            size_t n = 4;
            put_le32(vc + n, sizeof(VENDOR) - 1);
            memcpy(vc + n + 4, VENDOR, sizeof(VENDOR) - 1);
            n += 4 + sizeof(VENDOR) - 1;
            size_t count_at = n;
            n += 4;
            uint32_t count = 0;
            const char *keys[2] = { "TITLE=", "ARTIST=" }, *texts[2] = { w->song, w->artist };
            for (int k = 0; k < 2; k++) {
                if (!texts[k][0]) continue;
                size_t kl = strlen(keys[k]), tl = strlen(texts[k]);
                put_le32(vc + n, (uint32_t)(kl + tl));
                memcpy(vc + n + 4, keys[k], kl);
                memcpy(vc + n + 4 + kl, texts[k], tl);
                n += 4 + kl + tl;
                count++;
            }
            put_le32(vc + count_at, count);
            vc[0] = 0x84; /* VORBIS_COMMENT, last block */
            vc[1] = (uint8_t)((n - 4) >> 16); vc[2] = (uint8_t)((n - 4) >> 8); vc[3] = (uint8_t)(n - 4);
            fwrite(vc, 1, n, w->f);
        }
    }
    return 1;
}

int32_t to16(int32_t v) {
    v = (v + 128) >> 8;
    return (v > 32767) ? 32767 : (v < -32768) ? -32768 : v;
}

/* n samples per channel, interleaved, 24-bit */
void writer_push(Writer *w, const int32_t *pcm, int n) {
    int ch = w->channels;
    if (w->format == FMT_WAV || w->format == FMT_AIFF) {
        uint8_t out[1152 * 2 * 3];
        size_t k = 0;
        for (int i = 0; i < n * ch; i++) {
            int32_t v = (w->bits == 16) ? to16(pcm[i]) : pcm[i];
            for (int b = 0; b < w->bits / 8; b++) {
                int shift = (w->format == FMT_WAV) ? 8 * b : w->bits - 8 - 8 * b;
                out[k++] = (uint8_t)(v >> shift);
            }
        }
        fwrite(out, 1, k, w->f);
    } else if (w->format == FMT_FLAC) {
        FlacEnc *e = w->flac;
        for (int i = 0; i < n; i++) {
            for (int c = 0; c < ch; c++) {
                int32_t v = (w->bits == 16) ? to16(pcm[i * ch + c]) : pcm[i * ch + c];
                uint8_t le[3] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16) };
                md5_update(&e->md5, le, (size_t)w->bits / 8); /* the signature covers little-endian samples */
                e->in[c][e->fill] = v;
            }
            if (++e->fill == FLAC_BLOCK) flac_frame(e, w->f);
        }
    } else {
        float in[1152 * 2];
        for (int i = 0; i < n * ch; i++) in[i] = (float)pcm[i] / 8388608.0f;
        if (w->rs) rs_push(w->rs, in, n, w->mp3);
        else       mp3enc_push(w->mp3, in, n);
    }
    w->samples += n;
}

/* Finish the file: flush encoders and patch headers; 1 when it was all written */
int writer_close(Writer *w) {
    if (w->format == FMT_WAV || w->format == FMT_AIFF) {
        long bytes = w->samples * w->channels * (w->bits / 8);
        if (bytes & 1) fputc(0, w->f);
        fseek(w->f, 0, SEEK_SET);
        pcm_header(w);
    } else if (w->format == FMT_FLAC) {
        flac_frame(w->flac, w->f);
        uint8_t info[34];
        flac_streaminfo(w->flac, info);
        md5_final(&w->flac->md5, info + 18);
        fseek(w->f, 8, SEEK_SET);
        fwrite(info, 1, sizeof(info), w->f);
        free(w->flac->bw.buf);
        free(w->flac);
    } else {
        if (w->rs) {
            float silence[RS_TAPS * 2];
            memset(silence, 0, sizeof(silence));
            rs_push(w->rs, silence, RS_TAPS, w->mp3);
            free(w->rs);
        }
        mp3enc_finish(w->mp3, w->f, w->artist, w->song);
        free(w->mp3);
    }
    int ok = !ferror(w->f);
    return (fclose(w->f) == 0) && ok;
}

