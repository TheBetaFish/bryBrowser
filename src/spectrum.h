/* SPDX-License-Identifier: 0BSD */
/* Sound as the waves that it's made of, and back (a fast Fourier transform). */
#ifndef SPECTRUM_H
#define SPECTRUM_H

struct spectrum;

/* For n numbers, a power of two from 8 */
struct spectrum *spectrum_new(int n);
void spectrum_free(struct spectrum *s);
/* n numbers become n / 2 + 1 pairs. The first and the last have no im. */
void spectrum_do(struct spectrum *s, const float *in, float *re, float *im);
/* Back; what comes out is as large as it was. */
void spectrum_undo(struct spectrum *s, const float *re, const float *im,
    float *out);

#endif
