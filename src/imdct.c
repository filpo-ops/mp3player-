/* The inverse MDCT: a DCT-IV of n/2 points through a complex FFT of half that, then unfolded */
#include "imdct.h"
#include "common.h"

int imdct_init(Imdct *t, int n) {
    int m = n / 2, h = m / 2;   /* DCT-IV of m points via an FFT of h */
    t->n = n;
    t->twiddle = (float *)malloc(sizeof(float) * (size_t)h * 4);
    t->fft = (float *)malloc(sizeof(float) * (size_t)h);
    t->bitrev = (int *)malloc(sizeof(int) * (size_t)h);
    if (!t->twiddle || !t->fft || !t->bitrev) return 0;
    for (int i = 0; i < h; i++) {
        double pre = -M_PI * (i + 0.25) / m, post = -M_PI * i / m;
        t->twiddle[i * 4 + 0] = (float)cos(pre);
        t->twiddle[i * 4 + 1] = (float)sin(pre);
        t->twiddle[i * 4 + 2] = (float)cos(post);
        t->twiddle[i * 4 + 3] = (float)sin(post);
    }
    for (int i = 0; i < h / 2; i++) {
        t->fft[i * 2] = (float)cos(-2.0 * M_PI * i / h);
        t->fft[i * 2 + 1] = (float)sin(-2.0 * M_PI * i / h);
    }
    for (int i = 0; i < h; i++) {
        int r = 0;
        for (int a = 1, b = h / 2; b; a <<= 1, b >>= 1) if (i & a) r |= b;
        t->bitrev[i] = r;
    }
    return 1;
}

void imdct_free(Imdct *t) {
    free(t->twiddle);
    free(t->fft);
    free(t->bitrev);
    t->twiddle = t->fft = NULL;
    t->bitrev = NULL;
}

void imdct(const Imdct *t, const float *x, float *out, float *work) {
    int n = t->n, m = n / 2, h = m / 2;
    float *z = work;   /* h complex values */
    const float *tw = t->twiddle;
    for (int i = 0; i < h; i++) {
        float re = x[2 * i], im = x[m - 1 - 2 * i];
        int j = t->bitrev[i];
        z[j * 2] = re * tw[i * 4] - im * tw[i * 4 + 1];
        z[j * 2 + 1] = re * tw[i * 4 + 1] + im * tw[i * 4];
    }
    for (int len = 2; len <= h; len <<= 1) {
        int step = h / len;
        for (int s = 0; s < h; s += len)
            for (int j = 0; j < len / 2; j++) {
                float wr = t->fft[j * step * 2], wi = t->fft[j * step * 2 + 1];
                float *a = &z[(s + j) * 2], *b = &z[(s + j + len / 2) * 2];
                float tr = b[0] * wr - b[1] * wi, ti = b[0] * wi + b[1] * wr;
                b[0] = a[0] - tr; b[1] = a[1] - ti;
                a[0] += tr; a[1] += ti;
            }
    }
    /* the DCT-IV u: u[2i] = Re, u[m - 1 - 2i] = -Im, after the post-twiddle */
    float *u = z + 2 * h;
    for (int i = 0; i < h; i++) {
        float re = z[i * 2] * tw[i * 4 + 2] - z[i * 2 + 1] * tw[i * 4 + 3];
        float im = z[i * 2] * tw[i * 4 + 3] + z[i * 2 + 1] * tw[i * 4 + 2];
        u[2 * i] = re;
        u[m - 1 - 2 * i] = -im;
    }
    /* unfold the m points into n */
    for (int i = 0; i < m / 2; i++) out[i] = u[m / 2 + i];
    for (int i = m / 2; i < 3 * m / 2; i++) out[i] = -u[3 * m / 2 - 1 - i];
    for (int i = 3 * m / 2; i < 2 * m; i++) out[i] = -u[i - 3 * m / 2];
}
