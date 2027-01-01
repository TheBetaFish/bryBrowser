/* SPDX-License-Identifier: 0BSD */
#include "spectrum.h"
#include "usual.h"
#include "base.h"

#include <math.h>
#include <stdlib.h>

/* n numbers are taken as half as many complex ones, which a plain transform is
 * enough for; then the two halves are told apart. */
struct spectrum {
	int n, half;
	float *cos, *sin;	/* a whole turn in n steps, half of it */
	float *re, *im;
	int *swap;		/* where each one goes at first */
};

struct spectrum *
spectrum_new(int n)
{
	struct spectrum *s = xcalloc(1, sizeof(*s));
	int i, k, bits = 0;

	s->n = n;
	s->half = n / 2;
	s->cos = xmalloc(sizeof(float) * (size_t)s->half);
	s->sin = xmalloc(sizeof(float) * (size_t)s->half);
	s->re = xmalloc(sizeof(float) * (size_t)s->half);
	s->im = xmalloc(sizeof(float) * (size_t)s->half);
	s->swap = xmalloc(sizeof(int) * (size_t)s->half);
	for (i = 0; i < s->half; i++) {
		s->cos[i] = (float)cos(2 * M_PI * i / n);
		s->sin[i] = (float)sin(2 * M_PI * i / n);
	}
	while (1 << bits < s->half)
		bits++;
	for (i = 0; i < s->half; i++) {
		s->swap[i] = 0;
		for (k = 0; k < bits; k++)
			s->swap[i] |= (i >> k & 1) << (bits - 1 - k);
	}
	return s;
}

void
spectrum_free(struct spectrum *s)
{
	if (s == NULL)
		return;
	free(s->cos);
	free(s->sin);
	free(s->re);
	free(s->im);
	free(s->swap);
	free(s);
}

/* The complex ones in re and im, already in the order of swap */
static void
turn(struct spectrum *s, float sign)
{
	float *re = s->re, *im = s->im;
	int size, i, k;

	for (size = 1; size < s->half; size *= 2) {
		int step = s->half / size;	/* in the table of n */

		for (i = 0; i < s->half; i += size * 2) {
			float *ar = re + i, *ai = im + i, *br = ar + size, *bi =
			    ai + size;

			for (k = 0; k < size; k++) {
				float c = s->cos[k * step], d = s->sin[k *
				    step] * sign, x = br[k] * c - bi[k] * d, y =
				    br[k] * d + bi[k] * c;

				br[k] = ar[k] - x;
				bi[k] = ai[k] - y;
				ar[k] += x;
				ai[k] += y;
			}
		}
	}
}

void
spectrum_do(struct spectrum *s, const float *in, float *re, float *im)
{
	int i, h = s->half;

	for (i = 0; i < h; i++) {
		s->re[s->swap[i]] = in[i * 2];
		s->im[s->swap[i]] = in[i * 2 + 1];
	}
	turn(s, -1);
	re[0] = s->re[0] + s->im[0];
	re[h] = s->re[0] - s->im[0];
	im[0] = im[h] = 0;
	for (i = 1; i < h; i++) {
		float ar = (s->re[i] + s->re[h - i]) / 2, ai = (s->im[i] -
		    s->im[h - i]) / 2, br = (s->im[i] + s->im[h - i]) / 2, bi =
		    (s->re[h - i] - s->re[i]) / 2, c = s->cos[i], d =
		    -s->sin[i];

		re[i] = ar + br * c - bi * d;
		im[i] = ai + br * d + bi * c;
	}
}

void
spectrum_undo(struct spectrum *s, const float *re, const float *im, float *out)
{
	int i, h = s->half;
	float share = 1 / (float)h;

	for (i = 0; i < h; i++) {
		float ar = (re[i] + re[h - i]) / 2, ai = (im[i] - im[h - i]) /
		    2, br = (re[i] - re[h - i]) / 2, bi = (im[i] + im[h - i]) /
		    2, c = s->cos[i], d = s->sin[i], x = br * c - bi * d, y =
		    br * d + bi * c;

		s->re[s->swap[i]] = ar - y;
		s->im[s->swap[i]] = ai + x;
	}
	turn(s, 1);
	for (i = 0; i < h; i++) {
		out[i * 2] = s->re[i] * share;
		out[i * 2 + 1] = s->im[i] * share;
	}
}
