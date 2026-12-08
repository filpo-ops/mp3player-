/* Playback speed without a change of pitch: WSOLA, waveform-similarity overlap-add.
 * Frames 30 ms long, Hann-windowed, are laid down every 15 ms of the output. Each
 * is taken from the input 15 ms x speed on from where the last one was meant to
 * be, moved by up to 7 ms to where its waveform best continues the input that
 * followed the last frame, so the overlaps add up in phase instead of beating. */
#include "tempo.h"

const double TEMPO_SPEED[TEMPO_STEPS] = { 0.5, 0.75, 0.9, 1.0, 1.1, 1.25, 1.5, 1.75, 2.0 };

struct Tempo {
    int rate, ch, hop, win, tol;
    float *in;              /* input samples, interleaved, from sample in_start on */
    long in_start;
    int in_len, in_cap;
    double next;            /* where the next frame would start, as an input sample */
    long prev;              /* where the last frame did start; -1 before the first */
    float *ola;             /* the output being summed, win samples; its first hop goes out next */
    float *window;
    float *mono;            /* the input around a frame, all channels summed, to compare */
};

Tempo *tempo_new(void) {
    Tempo *t = (Tempo *)calloc(1, sizeof(Tempo));
    if (t) t->prev = -1;
    return t;
}

void tempo_free(Tempo *t) {
    if (!t) return;
    free(t->in);
    free(t->ola);
    free(t->window);
    free(t->mono);
    free(t);
}

void tempo_reset(Tempo *t) {
    t->in_len = 0;
    t->in_start = 0;
    t->next = 0.0;
    t->prev = -1;
    if (t->ola) memset(t->ola, 0, sizeof(float) * (size_t)t->win * (size_t)t->ch);
}

/* Sizes for a sample rate and channel count, and the window */
static int tempo_setup(Tempo *t, int rate, int ch) {
    free(t->ola);
    free(t->window);
    free(t->mono);
    t->rate = rate;
    t->ch = ch;
    t->hop = rate * 15 / 1000;
    if (t->hop < 1) t->hop = 1;
    if (t->hop > 2048) t->hop = 2048;
    t->win = t->hop * 2;
    t->tol = rate * 7 / 1000;
    if (t->tol > t->hop) t->tol = t->hop;
    t->ola = (float *)calloc((size_t)t->win * (size_t)ch, sizeof(float));
    t->window = (float *)malloc(sizeof(float) * (size_t)t->win);
    t->mono = (float *)malloc(sizeof(float) * (size_t)(t->win + 2 * t->tol + t->hop));
    if (!t->ola || !t->window || !t->mono) { t->rate = 0; return 0; }
    for (int i = 0; i < t->win; i++) t->window[i] = (float)(0.5 - 0.5 * cos(2.0 * M_PI * i / t->win));
    tempo_reset(t);
    return 1;
}

/* Input sample s (all channels summed) */
static float mono_at(const Tempo *t, long s) {
    const float *p = &t->in[(size_t)(s - t->in_start) * t->ch];
    float v = 0.0f;
    for (int c = 0; c < t->ch; c++) v += p[c];
    return v;
}

/* The start in lo..hi whose next hop samples look most like those at want: the
 * greatest correlation, for the candidate's loudness. A coarse look at every
 * other start and sample, then the best one's neighbours closely. */
static long best_match(Tempo *t, long lo, long hi, long want) {
    int span = (int)(hi - lo) + t->hop;
    for (int i = 0; i < span; i++) t->mono[i] = mono_at(t, lo + i);
    float ref[4096];
    int len = t->hop < 4096 ? t->hop : 4096;
    for (int i = 0; i < len; i++) ref[i] = mono_at(t, want + i);
    long best = lo;
    for (int pass = 0; pass < 2; pass++) {
        double best_score = -1e300;
        long from = pass ? best - 2 : lo, to = pass ? best + 2 : hi;
        int step = pass ? 1 : 2;
        if (from < lo) from = lo;
        if (to > hi) to = hi;
        for (long s = from; s <= to; s += step) {
            const float *x = &t->mono[s - lo];
            double dot = 0.0, energy = 1e-9;
            for (int i = 0; i < len; i += step) {
                dot += (double)x[i] * ref[i];
                energy += (double)x[i] * x[i];
            }
            double score = dot / sqrt(energy);
            if (score > best_score) { best_score = score; best = s; }
        }
    }
    return best;
}

int tempo_process(Tempo *t, const int32_t *in, int n, int channels, int rate, double speed, int32_t *out, int out_max) {
    if ((rate != t->rate || channels != t->ch) && !tempo_setup(t, rate, channels)) return 0;
    if (out_max < t->hop) return 0;
    int ch = t->ch;
    if (t->in_len + n > t->in_cap) {
        int cap = (t->in_len + n) * 2;
        float *grown = (float *)realloc(t->in, sizeof(float) * (size_t)cap * (size_t)ch);
        if (!grown) return 0;
        t->in = grown;
        t->in_cap = cap;
    }
    for (int i = 0; i < n * ch; i++) t->in[(size_t)t->in_len * ch + i] = (float)in[i];
    t->in_len += n;

    int made = 0;
    long end = t->in_start + t->in_len;
    while (made + t->hop <= out_max) {
        long ideal = (long)floor(t->next), lo = ideal - t->tol, hi = ideal + t->tol;
        if (lo < t->in_start) lo = t->in_start;
        if (hi < lo) hi = lo;
        if (hi + t->win > end || (t->prev >= 0 && t->prev + t->hop + t->hop > end)) break;
        long at = (t->prev >= 0) ? best_match(t, lo, hi, t->prev + t->hop) : ideal;
        const float *seg = &t->in[(size_t)(at - t->in_start) * ch];
        for (int i = 0; i < t->win; i++)
            for (int c = 0; c < ch; c++) t->ola[i * ch + c] += t->window[i] * seg[i * ch + c];
        for (int i = 0; i < t->hop * ch; i++) {
            float v = t->ola[i];
            out[(size_t)made * ch + i] = !isfinite(v) ? 0 : (v >= 8388607.0f) ? 8388607 : (v <= -8388608.0f) ? -8388608 : (int32_t)lrintf(v);
        }
        memmove(t->ola, t->ola + t->hop * ch, sizeof(float) * (size_t)(t->win - t->hop) * ch);
        memset(t->ola + (t->win - t->hop) * ch, 0, sizeof(float) * (size_t)t->hop * ch);
        made += t->hop;
        t->prev = at;
        t->next += t->hop * speed;

        /* What no later frame can reach any more goes */
        long keep = (long)floor(t->next) - t->tol;
        if (t->prev + t->hop < keep) keep = t->prev + t->hop;
        if (keep > t->in_start) {
            int drop = (int)(keep - t->in_start);
            if (drop > t->in_len) drop = t->in_len;
            memmove(t->in, t->in + (size_t)drop * ch, sizeof(float) * (size_t)(t->in_len - drop) * ch);
            t->in_len -= drop;
            t->in_start += drop;
        }
    }
    return made;
}
