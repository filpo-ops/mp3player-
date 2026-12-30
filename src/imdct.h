/* The inverse MDCT of any power of two from 64 on, for the Vorbis and AAC decoders */
#ifndef IMDCT_H
#define IMDCT_H

typedef struct {
    int n;                 /* time samples; half as many lines */
    float *twiddle, *fft;
    int *bitrev;
} Imdct;

/* 0 when there is no memory; to be freed in any case */
int imdct_init(Imdct *t, int n);
/* The n / 2 spectral lines in x become n time samples in out, neither scaled nor
 * windowed. work has room for n floats. */
void imdct(const Imdct *t, const float *x, float *out, float *work);
void imdct_free(Imdct *t);

#endif
