/* SPDX-License-Identifier: 0BSD */
/* Sound is mostly kept as how strong each of its waves is. This adds the waves
 * together again: a DCT of the fourth kind, done with a fast Fourier transform
 * of half its length. */
#include "sound.h"

#include <math.h>
#include <stdlib.h>

#define PI 3.14159265358979323846

struct pair { float re, im; };

struct waves {
	int n;
	int by[16];		/* 2, 3, 4 or 5 that make up n / 2 */
	struct pair *turn;	/* for before and after */
	struct pair *round;	/* n / 2 steps around a circle */
	struct pair *room;
};

struct waves *
waves_new(int n)
{
	struct waves *w = xcalloc(1, sizeof(*w));
	int half = n / 2, rest = half, i, k = 0;

	w->n = n;
	while (rest % 5 == 0)
		w->by[k++] = 5, rest /= 5;
	while (rest % 3 == 0)
		w->by[k++] = 3, rest /= 3;
	while (rest % 4 == 0)
		w->by[k++] = 4, rest /= 4;
	if (rest == 2)
		w->by[k++] = 2;
	w->turn = xmalloc(sizeof(struct pair) * (size_t)half * 4);
	w->round = w->turn + half;
	w->room = w->round + half;
	for (i = 0; i < half; i++) {
		double a = -PI * (8 * i + 1) / (8 * n), c = -2 * PI * i / half;

		w->turn[i] = (struct pair){ (float)cos(a), (float)sin(a) };
		w->round[i] = (struct pair){ (float)cos(c), (float)sin(c) };
	}
	return w;
}

void
waves_free(struct waves *w)
{
	if (w != NULL)
		free(w->turn);
	free(w);
}

static inline struct pair
times(struct pair a, struct pair b)
{
	return (struct pair){ a.re * b.re - a.im * b.im, a.re * b.im + a.im *
	    b.re };
}

static inline struct pair
plus(struct pair a, struct pair b)
{
	return (struct pair){ a.re + b.re, a.im + b.im };
}

static inline struct pair
minus(struct pair a, struct pair b)
{
	return (struct pair){ a.re - b.re, a.im - b.im };
}

/* Each part of n first, and then they're put together. */
static void
fourier(const struct waves *w, const int *by, int n, const struct pair *in,
    int step, struct pair *out)
{
	int r = *by, m, i, j;
	const struct pair *round = w->round;

	if (n == 1) {
		*out = *in;
		return;
	}
	m = n / r;
	if (m == 1)
		for (j = 0; j < r; j++)
			out[j] = in[j * step];
	else
		for (j = 0; j < r; j++)
			fourier(w, by + 1, m, in + j * step, step * r, out +
			    j * m);
	for (i = 0; i < m; i++, out++) {
		struct pair a = out[0], b = times(out[m], round[i * step]), c,
		    d, e, p, q, s, t;

		if (r == 2) {
			out[0] = plus(a, b);
			out[m] = minus(a, b);
			continue;
		}
		c = times(out[2 * m], round[2 * i * step]);
		if (r == 3) {
			const float h = 0.86602540378443865f;

			p = plus(b, c);
			q = minus(b, c);
			out[0] = plus(a, p);
			a.re -= p.re * 0.5f;
			a.im -= p.im * 0.5f;
			out[m] = (struct pair){ a.re + h * q.im, a.im - h *
			    q.re };
			out[2 * m] = (struct pair){ a.re - h * q.im, a.im + h *
			    q.re };
			continue;
		}
		d = times(out[3 * m], round[3 * i * step]);
		if (r == 4) {
			p = plus(a, c);
			q = minus(a, c);
			s = plus(b, d);
			t = minus(b, d);
			out[0] = plus(p, s);
			out[m] = (struct pair){ q.re + t.im, q.im - t.re };
			out[2 * m] = minus(p, s);
			out[3 * m] = (struct pair){ q.re - t.im, q.im + t.re };
			continue;
		}
		e = times(out[4 * m], round[4 * i * step]);
		{
			const float c1 = 0.30901699437494742f, c2 =
			    -0.80901699437494742f, s1 = 0.95105651629515357f,
			    s2 = 0.58778525229247313f;
			struct pair u, v;

			p = plus(b, e);
			q = minus(b, e);
			s = plus(c, d);
			t = minus(c, d);
			out[0] = plus(a, plus(p, s));
			u = (struct pair){ a.re + c1 * p.re + c2 * s.re, a.im +
			    c1 * p.im + c2 * s.im };
			v = (struct pair){ s1 * q.re + s2 * t.re, s1 * q.im +
			    s2 * t.im };
			out[m] = (struct pair){ u.re + v.im, u.im - v.re };
			out[4 * m] = (struct pair){ u.re - v.im, u.im + v.re };
			u = (struct pair){ a.re + c2 * p.re + c1 * s.re, a.im +
			    c2 * p.im + c1 * s.im };
			v = (struct pair){ s2 * q.re - s1 * t.re, s2 * q.im -
			    s1 * t.im };
			out[2 * m] = (struct pair){ u.re + v.im, u.im - v.re };
			out[3 * m] = (struct pair){ u.re - v.im, u.im + v.re };
		}
	}
}

void
waves_do(const struct waves *w, const float *in, int step, float *out)
{
	int n = w->n, half = n / 2, i;
	struct pair *a = w->room, *b = a + half;

	for (i = 0; i < half; i++)
		a[i] = times((struct pair){ in[2 * i * step], in[(n - 1 - 2 *
		    i) * step] }, w->turn[i]);
	fourier(w, w->by, half, a, 1, b);
	for (i = 0; i < half; i++) {
		struct pair v = times(b[i], w->turn[i]);

		out[2 * i] = v.re;
		out[n - 1 - 2 * i] = -v.im;
	}
}
