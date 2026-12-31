/* SPDX-License-Identifier: 0BSD */
#include "tone.h"
#include "base.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { SIDE = 16, FINE = 128 };	/* the filter, for each side; its steps */
enum { HOP = 480, LOOK = 240 };

static float (*
line_more(struct line *l, int n))[2]
{
	if (l->n + n > l->room) {
		l->room = (l->n + n) * 2;
		l->s = xrealloc(l->s, sizeof(*l->s) * (size_t)l->room);
	}
	l->n += n;
	return l->s + l->n - n;
}

static void
line_drop(struct line *l, int n)
{
	l->n -= n;
	memmove(l->s, l->s + n, sizeof(*l->s) * (size_t)l->n);
}

/* ---- Another rate ---- */

/* What's near 0, for a filter that ends softly */
static double
soft(double x)
{
	double c;

	if (x <= -1 || x >= 1)
		return 0;
	c = cos(x * 1.5707963267948966);
	return c * c * (0.6 + 0.4 * c * c);
}

static void
filter_make(struct tone *t)
{
	/* What's higher than either rate can have is left out. */
	double cut = t->step > 1 ? 0.94 / t->step : 0.94, x, v, sum;
	int f, i;

	t->filter = xrealloc(t->filter, sizeof(float) * (FINE + 1) * 2 * SIDE);
	for (f = 0; f <= FINE; f++) {
		float *to = t->filter + f * 2 * SIDE;

		for (sum = 0, i = 0; i < 2 * SIDE; i++) {
			x = i - SIDE + 1 - (double)f / FINE;
			v = 3.141592653589793 * x * cut;
			v = (fabs(v) < 1e-9 ? 1 : sin(v) / v) * soft(x / SIDE);
			to[i] = (float)v;
			sum += v;
		}
		for (i = 0; i < 2 * SIDE; i++)
			to[i] /= (float)sum;
	}
}

static void
rate_do(struct tone *t, struct line *to)
{
	int i, k;

	while (t->at + SIDE + 1 < t->in.n) {
		int whole = (int)t->at;
		float part = (float)(t->at - whole) * FINE, left = 0,
		    right = 0;
		/* It can be rounded up to a whole one. */
		int f = part < FINE ? (int)part : FINE - 1;
		const float *a = t->filter + f * 2 * SIDE, *b = a + 2 * SIDE;
		float (*s)[2] = t->in.s + whole - SIDE + 1;

		part -= (float)f;
		for (i = 0; i < 2 * SIDE; i++) {
			float g = a[i] + (b[i] - a[i]) * part;

			left += s[i][0] * g;
			right += s[i][1] * g;
		}
		s = line_more(to, 1);
		s[0][0] = left;
		s[0][1] = right;
		t->at += t->step;
	}
	k = (int)t->at - SIDE;
	if (k > t->in.n)
		k = t->in.n;
	if (k > 4096) {
		line_drop(&t->in, k);
		t->at -= k;
	}
}

/* ---- Another speed ---- */

/* How much the sound there is like the tail */
static float
alike(const struct tone *t, const float (*s)[2], int by)
{
	float sum = 0, size = 1e-6f;
	int i;

	for (i = 0; i < HOP; i += by) {
		float a = t->tail[i][0] + t->tail[i][1], b = s[i][0] + s[i][1];

		sum += a * b;
		size += b * b;
	}
	return sum / sqrtf(size);
}

/* Pieces of it, each beginning where it's most like the end of the one before:
 * so they go on into each other without a break. */
static void
speed_do(struct tone *t)
{
	int i, d, at, best;
	float v, most, (*to)[2], (*s)[2];

	while ((int)t->from + LOOK + 2 * HOP <= t->even.n) {
		at = (int)t->from;
		best = 0;
		if (t->on) {
			most = -1e30f;
			for (d = at < LOOK ? -at : -LOOK; d <= LOOK; d += 8)
				if ((v = alike(t, (const float (*)[2])t->even.s
				    + at + d, 4)) > most) {
					most = v;
					best = d;
				}
			for (i = best, d = i - 7; d < i + 8; d++)
				if (at + d >= 0 && d <= LOOK && (v = alike(t,
				    (const float (*)[2])t->even.s + at + d,
				    3)) > most) {
					most = v;
					best = d;
				}
		}
		s = t->even.s + at + best;
		to = line_more(&t->out, HOP);
		for (i = 0; i < HOP; i++) {
			v = t->on ? (float)i / HOP : 1;
			to[i][0] = s[i][0] * v + t->tail[i][0] * (1 - v);
			to[i][1] = s[i][1] * v + t->tail[i][1] * (1 - v);
		}
		memcpy(t->tail, s + HOP, sizeof(t->tail));
		t->on = true;
		t->from += HOP * t->speed;
		at = (int)t->from - LOOK;
		if (at > t->even.n)
			at = t->even.n;
		if (at > 4096) {
			line_drop(&t->even, at);
			t->from -= at;
		}
	}
}

static bool
speeds(const struct tone *t)
{
	return t->same_pitch && t->speed != 1;
}

/* ---- All of it ---- */

void
tone_set(struct tone *t, int rate, int channels, double speed, bool same_pitch)
{
	double step = rate / 48000.0;

	t->channels = channels;
	t->rate = rate;
	t->speed = speed;
	t->same_pitch = same_pitch;
	if (!same_pitch)
		step *= speed;
	if (step != t->step || t->filter == NULL) {
		t->step = step;
		filter_make(t);
	}
	t->in.n = t->even.n = t->out.n = 0;
	memset(line_more(&t->in, SIDE), 0, SIDE * sizeof(*t->in.s));
	t->at = SIDE;
	t->from = 0;
	t->on = false;
	memset(t->tail, 0, sizeof(t->tail));
}

static void
go_on(struct tone *t)
{
	rate_do(t, speeds(t) ? &t->even : &t->out);
	if (speeds(t))
		speed_do(t);
}

void
tone_add(struct tone *t, const float *s, int n)
{
	/* How loud the middle and those in the back are in both */
	static const float back = 0.7071f;
	int c = t->channels, i, k;
	float (*to)[2];

	if (n <= 0 || c <= 0)
		return;
	if (t->step == 1 && !speeds(t))
		to = line_more(&t->out, n);
	else
		to = line_more(&t->in, n);
	for (i = 0; i < n; i++, s += c) {
		float l = s[0], r = c > 1 ? s[1] : s[0], all = 1;

		if (c > 2) {
			bool middle = c != 4, deep = c > 5;

			k = 2;
			if (middle) {
				l += s[k] * back;
				r += s[k++] * back;
				all += back;
			}
			k += deep;
			if ((c - k) & 1) {
				l += s[k] * 0.5f;
				r += s[k++] * 0.5f;
				all += 0.5f;
			}
			for (; k + 1 < c; k += 2) {
				l += s[k] * back;
				r += s[k + 1] * back;
				all += back;
			}
		}
		to[i][0] = l / all;
		to[i][1] = r / all;
	}
	if (t->step != 1 || speeds(t))
		go_on(t);
}

void
tone_quiet(struct tone *t, int n)
{
	bool plain = t->step == 1 && !speeds(t);

	if (n <= 0)
		return;
	memset(line_more(plain ? &t->out : &t->in, n), 0, sizeof(*t->in.s) *
	    (size_t)n);
	if (!plain)
		go_on(t);
}

void
tone_end(struct tone *t)
{
	if (t->step != 1 || speeds(t))
		tone_quiet(t, speeds(t) ? SIDE + LOOK + 2 * HOP : SIDE + 1);
}

void
tone_free(struct tone *t)
{
	free(t->in.s);
	free(t->even.s);
	free(t->out.s);
	free(t->filter);
	memset(t, 0, sizeof(*t));
}
