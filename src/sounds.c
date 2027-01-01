/* SPDX-License-Identifier: 0BSD */
/* Web Audio: what each kind of node does with a block of sound */
#include "graphint.h"
#include "usual.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- What each kind has ---- */

struct usual {
	float usual, least, most;
	bool each;
};
#define ALL -3.4e38f, 3.4e38f
static const struct usual params_gain[] = { { 1, ALL, false } };
static const struct usual params_tone[] = { { 440, ALL, false }, { 0, ALL,
	false } };
static const struct usual params_clip[] = { { 1, ALL, true }, { 0, ALL,
	true } };
static const struct usual params_filter[] = { { 350, ALL, false }, { 0, ALL,
	false }, { 1, ALL, false }, { 0, ALL, false } };
static const struct usual params_delay[] = { { 0, 0, 1, false } };
static const struct usual params_press[] = { { -24, -100, 0, true }, { 30, 0,
	40, true }, { 12, 1, 20, true }, { 0.003f, 0, 1, true }, { 0.25f, 0, 1,
	true } };
static const struct usual params_pan[] = { { 0, -1, 1, false } };
static const struct usual params_place[] = { { 0, ALL, false }, { 0, ALL,
	false }, { 0, ALL, false }, { 1, ALL, false }, { 0, ALL, false }, { 0,
	ALL, false } };
static const struct usual params_ear[] = { { 0, ALL, false }, { 0, ALL, false },
	{ 0, ALL, false }, { 0, ALL, false }, { 0, ALL, false }, { -1, ALL,
	false }, { 0, ALL, false }, { 1, ALL, false }, { 0, ALL, false } };

static const struct {
	const struct usual *p;
	int n;
} has[NODE_KINDS] = {
	[NODE_GAIN] = { params_gain, COUNT(params_gain) },
	[NODE_TONE] = { params_tone, COUNT(params_tone) },
	[NODE_CLIP] = { params_clip, COUNT(params_clip) },
	[NODE_STEADY] = { params_gain, COUNT(params_gain) },
	[NODE_FILTER] = { params_filter, COUNT(params_filter) },
	[NODE_DELAY] = { params_delay, COUNT(params_delay) },
	[NODE_PRESS] = { params_press, COUNT(params_press) },
	[NODE_PAN] = { params_pan, COUNT(params_pan) },
	[NODE_PLACE] = { params_place, COUNT(params_place) },
	[NODE_EAR] = { params_ear, COUNT(params_ear) },
};

/* ---- What they remember ---- */

enum { WAVE = 4096, BANDS = 34, KEEP = 32768, FILTER_MOST = 20 };

struct wave {
	float *re, *im;			/* or NULL: a usual one */
	int n, kind;
	bool as_is;
	float scale;			/* 0: not known yet */
	float *band[BANDS];		/* with fewer and fewer high ones */
};
struct tone_state {
	double phase;
	bool on;
	struct wave own;
};
struct clip_state {
	struct clip *clip;
	double from, lasts, at, played;
	bool on;
};
struct past {				/* of a filter */
	double x1, x2, y1, y2;
};
struct filter_state {
	struct past past[GRAPH_CHANNELS];
	int channels;
};
struct iir_state {
	double b[FILTER_MOST], a[FILTER_MOST];
	int n;
	double past[GRAPH_CHANNELS][FILTER_MOST];
	int channels;
	int quiet;
};
struct delay_state {
	float (*s)[GRAPH_CHANNELS];
	int room, channels;
	int64_t at, heard;		/* when there was something last */
};
struct press_state {
	float (*s)[2];
	int room, at;
	double now;			/* decibels */
	int quiet;
};
struct shape_state {
	float *curve;
	int n;
};
struct place_state {
	float left, right, much;
	bool begun;
};
struct part {			/* of a convolution: all pieces of one size */
	int size, n, at, fill;
	struct spectrum *way;
	float *hre, *him, *xre, *xim, *re, *im, *in, *out;
};
struct conv {
	struct part part[2];
};
struct echo_state {
	struct conv *conv;
	int n, length, quiet, channels;
};
struct look_state {
	float s[KEEP];
	uint32_t at;
	uint64_t block;
	float *smooth;
	int n;
	struct spectrum *way;
};
struct media_state {
	struct voice v;
	_Atomic int64_t late;
	struct tone tone;
	int given;
	uint64_t read;
};
struct work_state {
	int size, fill, nparams;
	int outs[16];			/* 0: as many as come in */
	struct batch {
		int in[16], out[16];
		double time;
		float *s, *params;
	} in, give;
	bool waits;			/* somebody has give */
	struct answer {
		int out[16];
		float *s;
	} next, play;
	bool dead;
};

bool
node_plays(const struct node *n)
{
	return n->kind == NODE_TONE || n->kind == NODE_CLIP || n->kind ==
	    NODE_STEADY;
}

bool
node_early(const struct node *n)
{
	return n->kind == NODE_DELAY;
}

void
node_make(struct graph *g, struct node *n, int params)
{
	static const size_t own[NODE_KINDS] = {
		[NODE_TONE] = sizeof(struct tone_state),
		[NODE_CLIP] = sizeof(struct clip_state),
		[NODE_FILTER] = sizeof(struct filter_state),
		[NODE_IIR] = sizeof(struct iir_state),
		[NODE_DELAY] = sizeof(struct delay_state),
		[NODE_PRESS] = sizeof(struct press_state),
		[NODE_SHAPE] = sizeof(struct shape_state),
		[NODE_PLACE] = sizeof(struct place_state),
		[NODE_ECHO] = sizeof(struct echo_state),
		[NODE_LOOK] = sizeof(struct look_state),
		[NODE_MEDIA] = sizeof(struct media_state),
		[NODE_SCRIPT] = sizeof(struct work_state),
		[NODE_WORKLET] = sizeof(struct work_state),
	};
	int i;

	n->np = has[n->kind].n;
	if (n->kind == NODE_WORKLET)
		n->np = params;
	n->p = xcalloc((size_t)n->np + 1, sizeof(*n->p));
	for (i = 0; i < n->np; i++) {
		struct param *p = &n->p[i];
		const struct usual *u = n->kind == NODE_WORKLET ?
		    &params_gain[0] : &has[n->kind].p[i];

		p->value = p->usual = u->usual;
		p->least = u->least;
		p->most = u->most;
		p->each = u->each;
	}
	if (own[n->kind] > 0)
		n->own = xcalloc(1, own[n->kind]);
	n->num[SAY_LONGEST] = 1;
	n->num[SAY_NORMAL] = 1;
	n->num[SAY_NEAR] = n->num[SAY_FALL] = 1;
	n->num[SAY_MODEL] = 1;
	n->num[SAY_FAR] = 10000;
	n->num[SAY_INNER] = n->num[SAY_OUTER] = 360;
	n->num[SAY_SIZE] = n->kind == NODE_LOOK ? 2048 : 1024;
	if (n->kind == NODE_PRESS) {
		n->press->room = (int)(g->rate * 0.006) + 1;
		n->press->s = xcalloc((size_t)n->press->room,
		    sizeof(*n->press->s));
	}
	if (n->kind == NODE_SCRIPT || n->kind == NODE_WORKLET) {
		n->work->nparams = n->np;
		n->work->size = g->still && n->kind == NODE_WORKLET ? BLOCK :
		    1024;
	}
	if (n->kind == NODE_MEDIA && g->rate != SPEAKER_RATE)
		tone_set(&n->media->tone, SPEAKER_RATE, 2, SPEAKER_RATE /
		    g->rate, false);
}

static void
wave_drop(struct wave *w)
{
	int i;

	free(w->re);
	free(w->im);
	for (i = 0; i < BANDS; i++)
		free(w->band[i]);
	memset(w, 0, sizeof(*w));
}

static void
conv_drop(struct conv *c, int n)
{
	int i, k;

	for (i = 0; i < n; i++)
		for (k = 0; k < 2; k++) {
			struct part *p = &c[i].part[k];

			if (p->n == 0)
				continue;
			spectrum_free(p->way);
			free(p->hre);
			free(p->him);
			free(p->xre);
			free(p->xim);
			free(p->re);
			free(p->im);
			free(p->in);
			free(p->out);
		}
	free(c);
}

void
node_free(struct node *n)
{
	switch (n->kind) {
	case NODE_TONE:
		wave_drop(&n->tone->own);
		break;
	case NODE_CLIP:
		clip_drop(n->clip->clip);
		break;
	case NODE_DELAY:
		free(n->delay->s);
		break;
	case NODE_PRESS:
		free(n->press->s);
		break;
	case NODE_SHAPE:
		free(n->shape->curve);
		break;
	case NODE_ECHO:
		conv_drop(n->echo->conv, n->echo->n);
		break;
	case NODE_LOOK:
		free(n->look->smooth);
		spectrum_free(n->look->way);
		break;
	case NODE_MEDIA:
		tone_free(&n->media->tone);
		break;
	case NODE_SCRIPT:
	case NODE_WORKLET:
		free(n->work->in.s);
		free(n->work->in.params);
		free(n->work->give.s);
		free(n->work->give.params);
		free(n->work->next.s);
		free(n->work->play.s);
		break;
	default:
		break;
	}
	free(n->own);
}

int
node_tail(const struct graph *g, const struct node *n)
{
	double t = n->kind == NODE_DELAY ? n->num[SAY_LONGEST] : n->kind ==
	    NODE_ECHO ? n->echo->length / g->rate : n->kind == NODE_FILTER ||
	    n->kind == NODE_IIR || n->kind == NODE_PRESS ? 1 : 0;

	/* With a loop, it goes on and on, but more and more quietly. */
	return (int)fmin(t * (n->loops ? 20 : 1) * g->rate / BLOCK, 1e6);
}

/* ---- Those that play ---- */

/* Which moments of this block it's on for, from a to b. False: none */
static bool
on_now(const struct graph *g, const struct node *n, int *a, int *b)
{
	double at = (double)g->at, from, to;

	if (!n->started || n->ended)
		return false;
	from = ceil(n->start - 1e-6) - at;
	to = ceil(n->stop - 1e-6) - at;
	*a = from > 0 ? from < BLOCK ? (int)from : BLOCK : 0;
	*b = to < BLOCK ? to > 0 ? (int)to : 0 : BLOCK;
	return *a < *b;
}

/* How strong each of the waves of a usual tone is */
static void
wave_strength(const struct wave *w, int k, float *re, float *im)
{
	double f = 1 / (k * M_PI);

	*re = *im = 0;
	if (w->re != NULL) {
		if (k < w->n) {
			*re = w->re[k];
			*im = w->im[k];
		}
		return;
	}
	switch (w->kind) {
	case 1:					/* square */
		*im = k % 2 != 0 ? (float)(4 * f) : 0;
		break;
	case 2:					/* sawtooth */
		*im = (float)(k % 2 != 0 ? 2 * f : -2 * f);
		break;
	case 3:					/* triangle */
		*im = k % 2 == 0 ? 0 : (float)((k % 4 == 1 ? 8 : -8) * f * f);
		break;
	default:
		*im = k == 1;
	}
}

static int
band_waves(int band)
{
	return (int)(WAVE / 2 * pow(2, -band / 3.0));
}

static const float *
wave_band(struct wave *w, int band)
{
	float *re, *im, *out;
	struct spectrum *s;
	int i, most = band_waves(band);

	if (w->band[band] != NULL)
		return w->band[band];
	if (w->scale == 0 && band != 0)
		wave_band(w, 0);
	re = xcalloc(WAVE / 2 + 1, sizeof(float));
	im = xcalloc(WAVE / 2 + 1, sizeof(float));
	out = xmalloc(sizeof(float) * (WAVE + 1));
	for (i = 1; i < most && i < WAVE / 2; i++) {
		wave_strength(w, i, &re[i], &im[i]);
		re[i] *= WAVE / 2;
		im[i] *= -WAVE / 2;
	}
	s = spectrum_new(WAVE);
	spectrum_undo(s, re, im, out);
	spectrum_free(s);
	free(re);
	free(im);
	if (w->scale == 0) {
		float most_loud = 0;

		for (i = 0; i < WAVE; i++)
			most_loud = fmaxf(most_loud, fabsf(out[i]));
		w->scale = w->as_is || most_loud == 0 ? 1 : 1 / most_loud;
	}
	for (i = 0; i < WAVE; i++)
		out[i] *= w->scale;
	out[WAVE] = out[0];
	w->band[band] = out;
	return out;
}

static void
tone_do(struct graph *g, struct node *n)
{
	struct tone_state *t = n->tone;
	struct wave *w = &t->own;
	struct bus *o = &n->out[0];
	const struct param *f = &n->p[0], *d = &n->p[1];
	const float *s = NULL;
	double step = 0;
	float hz = 0;
	int a, b, i, band = 0;

	bus_zero(o, 1);
	if (!on_now(g, n, &a, &b))
		return;
	o->quiet = false;
	if (w->re == NULL && w->kind != (int)n->num[SAY_KIND]) {
		wave_drop(w);
		w->kind = (int)n->num[SAY_KIND];
	}
	for (i = a; i < b; i++) {
		float at;
		int k;

		if (s == NULL || !f->still || !d->still) {
			hz = f->out[f->still ? 0 : i];
			if (d->out[d->still ? 0 : i] != 0)
				hz *= exp2f(d->out[d->still ? 0 : i] / 1200);
			step = (double)hz / g->rate;
			if (!(fabs(step) < 0.5)) {	/* too high */
				o->s[0][i] = 0;
				continue;
			}
			/* Only waves that the rate has room for */
			for (k = 0; k < BANDS - 1 && (band_waves(k) - 1) *
			    fabs(step) >= 0.5; k++)
				;
			if (k != band || s == NULL)
				s = wave_band(w, band = k);
			if (!t->on) {
				t->on = true;
				t->phase = ((double)(g->at + i) - n->start) *
				    step;
			}
		}
		t->phase -= floor(t->phase);
		at = (float)t->phase * WAVE;
		k = (int)at < WAVE ? (int)at : WAVE - 1;
		o->s[0][i] = s[k] + (s[k + 1] - s[k]) * (at - (float)k);
		t->phase += step;
	}
}

static void
clip_do(struct graph *g, struct node *n)
{
	struct clip_state *t = n->clip;
	const struct clip *c = t->clip;
	struct bus *o = &n->out[0];
	bool loop = n->num[SAY_LOOP] != 0;
	double step, la, lb, end, share;
	int a, b, i, k, j;

	bus_zero(o, c != NULL ? c->channels : 1);
	if (!on_now(g, n, &a, &b) || c == NULL || c->n == 0) {
		/* Without anything, it's over as soon as it begins. */
		if (n->started && (double)g->at + BLOCK > n->start && (c == NULL
		    || c->n == 0))
			n->num[SAY_DONE] = 1;
		return;
	}
	step = (double)n->p[0].out[0];
	if (n->p[1].out[0] != 0)
		step *= exp2((double)n->p[1].out[0] / 1200);
	share = c->rate / g->rate;
	step *= share;
	if (!isfinite(step))
		return;
	la = n->num[SAY_LOOP_START] * c->rate;
	lb = n->num[SAY_LOOP_END] * c->rate;
	if (!(la >= 0 && lb > 0 && la < lb && la < c->n)) {
		la = 0;
		lb = c->n;
	}
	lb = fmin(lb, c->n);
	end = t->lasts >= 0 ? t->lasts * c->rate : 1e300;
	if (!t->on) {
		t->on = true;
		t->at = t->from * c->rate + ((double)(g->at + a) - n->start) *
		    step;
		if (fabs(t->at - round(t->at)) < 1e-4)
			t->at = round(t->at);
		if (loop && t->at > lb)
			t->at = la;
	}
	o->quiet = false;
	for (i = a; i < b; i++) {
		float part;

		if (loop && (step >= 0 ? t->at >= lb : t->at < la)) {
			t->at = la + fmod(t->at - la, lb - la);
			if (t->at < la)
				t->at += lb - la;
		}
		if (t->played >= end - 1e-6 || (!loop && (step >= 0 ? t->at >=
		    c->n : t->at < 0))) {
			n->num[SAY_DONE] = 1;
			break;
		}
		if (t->at >= 0 && t->at < c->n) {
			k = (int)t->at;
			part = (float)(t->at - k);
			j = k + 1;
			if (loop && j >= (int)lb)
				j = (int)la;
			if (j >= c->n)
				j = k;
			for (int q = 0; q < c->channels; q++) {
				const float *s = c->s + (size_t)q *
				    (size_t)c->n;

				o->s[q][i] = part == 0 ? s[k] : s[k] + (s[j] -
				    s[k]) * part;
			}
		}
		t->at += step;
		t->played += fabs(step);
	}
}

static void
steady_do(struct graph *g, struct node *n)
{
	struct bus *o = &n->out[0];
	int a, b, i;

	bus_zero(o, 1);
	if (!on_now(g, n, &a, &b))
		return;
	o->quiet = false;
	for (i = a; i < b; i++)
		o->s[0][i] = n->p[0].out[n->p[0].still ? 0 : i];
}

/* ---- Filters ---- */

/* b0 b1 b2 a1 a2, for the formulas of the specification */
static void
filter_set(int kind, double hz, double q, double gain, double rate, double *c)
{
	double f = hz / (rate / 2), big = pow(10, gain / 40), w, cosine, sine,
	    at, b0, b1, b2, a0, a1, a2, r;

	c[0] = 1;
	c[1] = c[2] = c[3] = c[4] = 0;
	if (!(f > 0) || f >= 1) {
		bool high = f >= 1;

		if (kind == 0 || kind == 1)
			c[0] = high == (kind == 0);
		else if (kind == 2)
			c[0] = 0;
		else if (kind == 3 || kind == 4)
			c[0] = high == (kind == 3) ? big * big : 1;
		return;
	}
	if (q <= 0 && (kind == 2 || kind >= 5)) {
		c[0] = kind == 2 ? 1 : kind == 5 ? big * big : kind == 6 ? 0 :
		    -1;
		return;
	}
	w = M_PI * f;
	cosine = cos(w);
	sine = sin(w);
	at = kind < 2 ? sine / (2 * pow(10, q / 20)) : kind == 3 || kind == 4 ?
	    sine / 2 * M_SQRT2 : sine / (2 * q);
	r = 2 * at * sqrt(big);
	b0 = b2 = 1;
	b1 = a1 = -2 * cosine;
	a0 = 1 + at;
	a2 = 1 - at;
	switch (kind) {
	case 0:
		b0 = b2 = (1 - cosine) / 2;
		b1 = 1 - cosine;
		break;
	case 1:
		b0 = b2 = (1 + cosine) / 2;
		b1 = -(1 + cosine);
		break;
	case 2:
		b0 = at;
		b1 = 0;
		b2 = -at;
		break;
	case 3:
		b0 = big * (big + 1 - (big - 1) * cosine + r);
		b1 = 2 * big * (big - 1 - (big + 1) * cosine);
		b2 = big * (big + 1 - (big - 1) * cosine - r);
		a0 = big + 1 + (big - 1) * cosine + r;
		a1 = -2 * (big - 1 + (big + 1) * cosine);
		a2 = big + 1 + (big - 1) * cosine - r;
		break;
	case 4:
		b0 = big * (big + 1 + (big - 1) * cosine + r);
		b1 = -2 * big * (big - 1 + (big + 1) * cosine);
		b2 = big * (big + 1 + (big - 1) * cosine - r);
		a0 = big + 1 - (big - 1) * cosine + r;
		a1 = 2 * (big - 1 - (big + 1) * cosine);
		a2 = big + 1 - (big - 1) * cosine - r;
		break;
	case 5:
		b0 = 1 + at * big;
		b2 = 1 - at * big;
		a0 = 1 + at / big;
		a2 = 1 - at / big;
		break;
	case 7:
		b0 = 1 - at;
		b2 = 1 + at;
		break;
	default:				/* 6, notch: as it is */
		break;
	}
	c[0] = b0 / a0;
	c[1] = b1 / a0;
	c[2] = b2 / a0;
	c[3] = a1 / a0;
	c[4] = a2 / a0;
}

static void
filter_at(const struct graph *g, const struct node *n, int i, double *c)
{
	double v[4];
	int k;

	for (k = 0; k < 4; k++)
		v[k] = (double)n->p[k].out[n->p[k].still ? 0 : i];
	filter_set((int)n->num[SAY_KIND], v[1] != 0 ? v[0] * exp2(v[1] / 1200) :
	    v[0], v[2], v[3], g->rate, c);
}

static void
filter_do(struct graph *g, struct node *n)
{
	struct filter_state *f = n->filter;
	const struct bus *in = &n->ins[0];
	struct bus *o = &n->out[0];
	bool still = n->p[0].still && n->p[1].still && n->p[2].still &&
	    n->p[3].still, rings = false;
	double c[BLOCK][5];
	int i, k, channels = in->n;

	for (k = 0; k < GRAPH_CHANNELS; k++)
		rings = rings || fabs(f->past[k].y1) + fabs(f->past[k].y2) +
		    fabs(f->past[k].x1) + fabs(f->past[k].x2) > 1e-9;
	if (in->quiet && !rings) {
		memset(f->past, 0, sizeof(f->past));
		f->channels = 0;
		bus_zero(o, channels);
		return;
	}
	if (in->quiet && f->channels > channels)
		channels = f->channels;		/* of what still rings */
	f->channels = channels;
	bus_zero(o, channels);
	o->quiet = false;
	for (i = 0; i < (still ? 1 : BLOCK); i++)
		filter_at(g, n, i, c[i]);
	for (k = 0; k < channels; k++) {
		struct past p = f->past[k];

		for (i = 0; i < BLOCK; i++) {
			const double *q = c[still ? 0 : i];
			double x = k < in->n ? (double)in->s[k][i] : 0, y =
			    q[0] * x + q[1] * p.x1 + q[2] * p.x2 - q[3] * p.y1 -
			    q[4] * p.y2;

			if (!(fabs(y) < 1e30))
				y = 0;
			p.x2 = p.x1;
			p.x1 = x;
			p.y2 = p.y1;
			p.y1 = y;
			o->s[k][i] = (float)y;
		}
		f->past[k] = p;
	}
}

static void
iir_do(struct node *n)
{
	struct iir_state *f = n->iir;
	const struct bus *in = &n->ins[0];
	struct bus *o = &n->out[0];
	int i, j, k, channels = in->n;
	double most = 0;

	if (in->quiet && f->quiet > 0) {
		bus_zero(o, channels);
		return;
	}
	if (in->quiet && f->channels > channels)
		channels = f->channels;
	f->channels = channels;
	bus_zero(o, channels);
	o->quiet = false;
	for (k = 0; k < channels; k++) {
		double *s = f->past[k];

		for (i = 0; i < BLOCK; i++) {
			double x = k < in->n ? (double)in->s[k][i] : 0, y =
			    f->b[0] * x + s[0];

			if (!(fabs(y) < 1e30))
				y = 0;
			for (j = 1; j < f->n; j++)
				s[j - 1] = f->b[j] * x - f->a[j] * y + (j + 1 <
				    f->n ? s[j] : 0);
			o->s[k][i] = (float)y;
		}
		for (j = 0; j + 1 < f->n; j++)
			most = fmax(most, fabs(s[j]));
	}
	f->quiet = in->quiet && most < 1e-9;
	if (f->quiet)
		memset(f->past, 0, sizeof(f->past));
}

/* ---- Later ---- */

static void
delay_write(struct graph *g, struct node *n)
{
	struct delay_state *d = n->delay;
	const struct bus *in = &n->ins[0];
	int i, k;

	if (d->s == NULL) {
		d->room = (int)(fmin(n->num[SAY_LONGEST], 180) * g->rate) +
		    BLOCK * 2 + 2;
		d->s = xcalloc((size_t)d->room, sizeof(*d->s));
		d->heard = -1000000000;
	}
	if (!in->quiet) {
		d->heard = d->at + BLOCK;
		d->channels = in->n;
	}
	for (i = 0; i < BLOCK; i++) {
		float *to = d->s[(d->at + i) % d->room];

		for (k = 0; k < GRAPH_CHANNELS; k++)
			to[k] = k < in->n && !in->quiet ? in->s[k][i] : 0;
	}
	d->at += BLOCK;
}

static void
delay_read(struct graph *g, struct node *n, int64_t now)
{
	struct delay_state *d = n->delay;
	struct bus *o = &n->out[0];
	const struct param *p = &n->p[0];
	int i, k, channels = d->channels > 0 ? d->channels : 1;
	double most = fmin(n->num[SAY_LONGEST], 180) * g->rate;

	bus_zero(o, channels);
	if (d->s == NULL || now - d->heard > (int64_t)most + BLOCK)
		return;
	o->quiet = false;
	for (i = 0; i < BLOCK; i++) {
		float want = p->out[p->still ? 0 : i] * (float)g->rate;
		double at = (double)(now + i) - fmin(fmax((double)want,
		    n->loops ? BLOCK : 0), most);
		int64_t whole = (int64_t)floor(at);
		float part = (float)(at - (double)whole);
		const float *a, *b;

		if (whole + 1 < 0)
			continue;
		if (part < 1e-5f)
			part = 0;
		a = d->s[(whole < 0 ? 0 : whole) % d->room];
		b = d->s[(whole + 1) % d->room];
		for (k = 0; k < channels; k++)
			o->s[k][i] = part == 0 ? whole < 0 ? 0 : a[k] : (whole <
			    0 ? 0 : a[k]) * (1 - part) + b[k] * part;
	}
}

/* ---- Louder and quieter ---- */

static void
gain_do(struct node *n)
{
	const struct bus *in = &n->ins[0];
	const struct param *p = &n->p[0];
	struct bus *o = &n->out[0];
	int i, k;

	bus_zero(o, in->n);
	if (in->quiet || (p->still && p->out[0] == 0))
		return;
	o->quiet = false;
	for (k = 0; k < in->n; k++)
		if (p->still)
			for (i = 0; i < BLOCK; i++)
				o->s[k][i] = in->s[k][i] * p->out[0];
		else
			for (i = 0; i < BLOCK; i++)
				o->s[k][i] = in->s[k][i] * p->out[i];
}

/* What becomes of so many decibels: less of what's over the threshold, and
 * softly so within the knee */
static double
pressed(const struct node *n, double x)
{
	double over = x - (double)n->p[0].out[0], knee = (double)n->p[1].out[0],
	    less = 1 / (double)n->p[2].out[0] - 1;

	if (over <= 0)
		return x;
	if (over < knee)
		return x + less * over * over / (2 * knee);
	return x + less * (over - knee / 2);
}

static void
press_do(struct graph *g, struct node *n)
{
	struct press_state *s = n->press;
	const struct bus *in = &n->ins[0];
	struct bus *o = &n->out[0];
	/* The times are for 10 decibels. */
	double up = exp(-2.3 / (fmax((double)n->p[3].out[0], 1e-4) *
	    g->rate)), down = exp(-2.3 / (fmax((double)n->p[4].out[0], 1e-4) *
	    g->rate)),
	    all = -0.6 * pressed(n, 0), gain = 1, last = 1e9;
	int i, k, channels = in->n > 1 ? 2 : 1;

	s->quiet = in->quiet ? s->quiet + BLOCK : 0;
	bus_zero(o, channels);
	if (s->quiet > s->room + BLOCK) {
		s->now *= pow(down, BLOCK);
		return;
	}
	o->quiet = false;
	for (i = 0; i < BLOCK; i++) {
		float most = 0;
		double x, want;

		for (k = 0; k < channels; k++)
			most = fmaxf(most, fabsf(in->s[k][i]));
		x = most > 1e-5f ? 20 * log10((double)most) : -100;
		want = pressed(n, x) - x;
		s->now = want + (s->now - want) * (want < s->now ? up : down);
		if (fabs(s->now - last) > 0.001) {
			gain = pow(10, (s->now + all) / 20);
			last = s->now;
		}
		for (k = 0; k < channels; k++) {
			o->s[k][i] = s->s[s->at][k] * (float)gain;
			s->s[s->at][k] = in->s[k][i];
		}
		s->at = (s->at + 1) % s->room;
	}
}

static void
shape_do(struct node *n)
{
	const struct shape_state *s = n->shape;
	const struct bus *in = &n->ins[0];
	struct bus *o = &n->out[0];
	int i, k;

	bus_zero(o, in->n);
	o->quiet = in->quiet && s->curve == NULL;
	for (k = 0; k < in->n; k++)
		for (i = 0; i < BLOCK; i++) {
			float x = in->s[k][i], v;
			int at;

			if (s->curve == NULL) {
				o->s[k][i] = x;
				continue;
			}
			v = (float)(s->n - 1) / 2 * (x + 1);
			if (!(v > 0))
				o->s[k][i] = s->curve[0];
			else if (v >= (float)(s->n - 1))
				o->s[k][i] = s->curve[s->n - 1];
			else {
				at = (int)v;
				v -= (float)at;
				o->s[k][i] = (1 - v) * s->curve[at] + v *
				    s->curve[at + 1];
			}
		}
}

/* ---- Left and right ---- */

static void
pan_do(struct node *n)
{
	const struct bus *in = &n->ins[0];
	const struct param *p = &n->p[0];
	struct bus *o = &n->out[0];
	float left = 1, right = 1, at = 0;
	int i;

	bus_zero(o, 2);
	if (in->quiet)
		return;
	o->quiet = false;
	for (i = 0; i < BLOCK; i++) {
		const float *l = in->s[0], *r = in->s[in->n > 1];

		if (i == 0 || !p->still) {
			at = p->out[i];
			left = in->n == 1 ? (at + 1) / 2 : at <= 0 ? at + 1 :
			    at;
			right = sinf(left * (float)M_PI_2);
			left = cosf(left * (float)M_PI_2);
		}
		if (in->n == 1) {
			o->s[0][i] = l[i] * left;
			o->s[1][i] = l[i] * right;
		} else if (at <= 0) {
			o->s[0][i] = l[i] + r[i] * left;
			o->s[1][i] = r[i] * right;
		} else {
			o->s[0][i] = l[i] * left;
			o->s[1][i] = r[i] + l[i] * right;
		}
	}
}

struct way { double x, y, z; };

static struct way
way_of(const struct param *p)
{
	return (struct way){ (double)p[0].out[0], (double)p[1].out[0],
	    (double)p[2].out[0] };
}

static double
dot(struct way a, struct way b)
{
	return a.x * b.x + a.y * b.y + a.z * b.z;
}

static struct way
across(struct way a, struct way b)
{
	return (struct way){ a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x *
	    b.y - a.y * b.x };
}

static struct way
unit(struct way a)
{
	double n = sqrt(dot(a, a));

	return n > 0 ? (struct way){ a.x / n, a.y / n, a.z / n } : (struct
	    way){ 0, 0, 0 };
}

/* How far to the side it is: -90 is left, 90 right */
static double
side_of(struct way to, struct way forward, struct way up)
{
	struct way right = unit(across(forward, up)), ahead = unit(forward),
	    above, flat;
	double lift, turn;

	to = unit(to);
	if (dot(to, to) == 0 || dot(right, right) == 0)
		return 0;
	above = across(right, ahead);
	lift = dot(to, above);
	flat = unit((struct way){ to.x - lift * above.x, to.y - lift * above.y,
	    to.z - lift * above.z });
	turn = atan2(dot(flat, right), dot(flat, ahead)) * 180 / M_PI;
	if (turn < -90)
		turn = -180 - turn;
	else if (turn > 90)
		turn = 180 - turn;
	return turn;
}

static double
far_gain(const struct node *n, double far)
{
	double near = n->num[SAY_NEAR], most = n->num[SAY_FAR], fall =
	    n->num[SAY_FALL], a, b;

	switch ((int)n->num[SAY_MODEL]) {
	case 0:				/* linear */
		a = fmin(near, most);
		b = fmax(near, most);
		fall = fmin(fmax(fall, 0), 1);
		return a == b ? 1 - fall : 1 - fall * (fmax(fmin(far, b), a) -
		    a) / (b - a);
	case 2:				/* exponential */
		return near == 0 ? 0 : pow(fmax(far, near) / near, -fall);
	default:			/* inverse */
		return near == 0 ? 0 : near / (near + fall * (fmax(far, near) -
		    near));
	}
}

static double
cone_gain(const struct node *n, struct way to_ear, struct way points)
{
	double inner = fabs(n->num[SAY_INNER]) / 2, outer =
	    fabs(n->num[SAY_OUTER]) / 2, low = n->num[SAY_OUTER_GAIN], a, x;

	points = unit(points);
	to_ear = unit(to_ear);
	if (dot(points, points) == 0 || (inner == 180 && outer == 180))
		return 1;
	a = fabs(acos(fmin(fmax(dot(to_ear, points), -1), 1)) * 180 / M_PI);
	if (a <= inner)
		return 1;
	if (a >= outer)
		return low;
	x = (a - inner) / (outer - inner);
	return 1 - x + low * x;
}

static void
place_do(struct graph *g, struct node *n)
{
	struct place_state *s = n->place;
	const struct bus *in = &n->ins[0];
	struct bus *o = &n->out[0];
	struct node *ear = g->node[g->ear];
	struct way it = way_of(&n->p[0]), me, to, back;
	double side, x, much;
	float left, right, l, r, m;
	int i;

	node_pull(g, ear);
	me = way_of(&ear->p[0]);
	to = (struct way){ it.x - me.x, it.y - me.y, it.z - me.z };
	back = (struct way){ -to.x, -to.y, -to.z };
	side = side_of(to, way_of(&ear->p[3]), way_of(&ear->p[6]));
	much = far_gain(n, sqrt(dot(to, to))) * cone_gain(n, back, way_of(
	    &n->p[3]));
	x = in->n == 1 ? (side + 90) / 180 : side <= 0 ? (side + 90) / 90 :
	    side / 90;
	left = (float)cos(x * M_PI_2);
	right = (float)sin(x * M_PI_2);
	if (!s->begun) {
		s->begun = true;
		s->left = left;
		s->right = right;
		s->much = (float)much;
	}
	bus_zero(o, 2);
	if (!in->quiet) {
		o->quiet = false;
		for (i = 0; i < BLOCK; i++) {
			const float *a = in->s[0], *b = in->s[in->n > 1];
			float at = (float)(i + 1) / BLOCK;

			/* From where it was, so that it doesn't click */
			l = s->left + (left - s->left) * at;
			r = s->right + (right - s->right) * at;
			m = s->much + ((float)much - s->much) * at;
			if (in->n == 1) {
				o->s[0][i] = a[i] * l * m;
				o->s[1][i] = a[i] * r * m;
			} else if (side <= 0) {
				o->s[0][i] = (a[i] + b[i] * l) * m;
				o->s[1][i] = b[i] * r * m;
			} else {
				o->s[0][i] = a[i] * l * m;
				o->s[1][i] = (b[i] + a[i] * r) * m;
			}
		}
	}
	s->left = left;
	s->right = right;
	s->much = (float)much;
}

/* ---- Rooms: each moment is heard again like the clip says ---- */

/* Pieces of one size, n of them, from h on */
static void
part_new(struct part *p, int size, const float *h, int n, float scale)
{
	float *two;
	int i, k, wide = size + 1;

	memset(p, 0, sizeof(*p));
	if (n <= 0)
		return;
	p->size = size;
	p->n = (n + size - 1) / size;
	p->way = spectrum_new(size * 2);
	p->hre = xcalloc((size_t)p->n * (size_t)wide, sizeof(float));
	p->him = xcalloc((size_t)p->n * (size_t)wide, sizeof(float));
	p->xre = xcalloc((size_t)p->n * (size_t)wide, sizeof(float));
	p->xim = xcalloc((size_t)p->n * (size_t)wide, sizeof(float));
	p->re = xcalloc((size_t)wide, sizeof(float));
	p->im = xcalloc((size_t)wide, sizeof(float));
	p->in = xcalloc((size_t)size * 2, sizeof(float));
	p->out = xcalloc((size_t)size * 2, sizeof(float));
	two = xcalloc((size_t)size * 2, sizeof(float));
	for (i = 0; i < p->n; i++) {
		for (k = 0; k < size; k++)
			two[k] = i * size + k < n ? h[i * size + k] * scale :
			    0;
		spectrum_do(p->way, two, p->hre + (size_t)i * (size_t)wide,
		    p->him + (size_t)i * (size_t)wide);
	}
	free(two);
}

/* A whole piece is there: what becomes of it and those before */
static void
part_step(struct part *p)
{
	int wide = p->size + 1, i, k;

	p->at = (p->at + p->n - 1) % p->n;
	spectrum_do(p->way, p->in, p->xre + (size_t)p->at * (size_t)wide,
	    p->xim + (size_t)p->at * (size_t)wide);
	memset(p->re, 0, sizeof(float) * (size_t)wide);
	memset(p->im, 0, sizeof(float) * (size_t)wide);
	for (i = 0; i < p->n; i++) {
		size_t x = (size_t)((p->at + i) % p->n) * (size_t)wide, h =
		    (size_t)i * (size_t)wide;
		const float *restrict ar = p->xre + x, *restrict ai = p->xim +
		    x, *restrict br = p->hre + h, *restrict bi = p->him + h;
		float *restrict re = p->re, *restrict im = p->im;

		for (k = 0; k < wide; k++) {
			re[k] += ar[k] * br[k] - ai[k] * bi[k];
			im[k] += ar[k] * bi[k] + ai[k] * br[k];
		}
	}
	spectrum_undo(p->way, p->re, p->im, p->out);
	memmove(p->in, p->in + p->size, sizeof(float) * (size_t)p->size);
}

/* Adds to out. Small pieces for the beginning, so that nothing comes late, and
 * large ones for the rest, which is much less work */
static void
conv_do(struct conv *c, const float *in, float *out)
{
	struct part *a = &c->part[0], *b = &c->part[1];
	int i;

	memcpy(a->in + BLOCK, in, sizeof(float) * BLOCK);
	part_step(a);
	for (i = 0; i < BLOCK; i++)
		out[i] += a->out[BLOCK + i];
	if (b->n == 0)
		return;
	memcpy(b->in + b->size + b->fill, in, sizeof(float) * BLOCK);
	for (i = 0; i < BLOCK; i++)
		out[i] += b->out[b->size + b->fill + i];
	b->fill += BLOCK;
	if (b->fill == b->size) {
		b->fill = 0;
		part_step(b);
	}
}

static void
echo_do(struct node *n)
{
	static const float none[BLOCK];
	struct echo_state *e = n->echo;
	const struct bus *in = &n->ins[0];
	struct bus *o = &n->out[0];
	int i;

	e->quiet = in->quiet ? e->quiet + BLOCK : 0;
	if (e->n == 0 || e->quiet > e->length + 2048) {
		bus_zero(o, 1);
		return;
	}
	if (!in->quiet)
		e->channels = in->n;
	/* One for each, or from both to both */
	bus_zero(o, e->n == 1 && e->channels < 2 ? 1 : 2);
	o->quiet = false;
	for (i = 0; i < e->n; i++) {
		int from = e->n == 4 ? i / 2 : i;

		conv_do(&e->conv[i], in->quiet ? none : in->s[from < in->n ?
		    from : 0], o->s[(e->n == 4 ? i % 2 : i) % o->n]);
	}
	/* The same one, heard by both ears */
	if (e->n == 1 && o->n == 2)
		memcpy(o->s[1], o->s[0], sizeof(o->s[0]));
}

/* ---- Looking on ---- */

static void
copy(struct bus *o, const struct bus *in)
{
	bus_set(o, in->n);
	memcpy(o->s, in->s, sizeof(*o->s) * (size_t)in->n);
	o->quiet = in->quiet;
}

static void
look_do(struct node *n)
{
	struct look_state *s = n->look;
	struct bus one = { 0 };
	int i;

	copy(&n->out[0], &n->ins[0]);
	bus_zero(&one, 1);
	bus_add(&one, &n->ins[0], true);
	for (i = 0; i < BLOCK; i++)
		s->s[s->at++ % KEEP] = one.s[0][i];
	free(one.s);
}

/* ---- From somewhere else ---- */

static void
media_do(struct graph *g, struct node *n)
{
	struct media_state *m = n->media;
	struct voice *v = &m->v;
	struct bus *o = &n->out[0];
	uint64_t read = m->read, drop = atomic_load(&v->drop), wrote =
	    atomic_load_explicit(&v->wrote, memory_order_acquire);
	float gain = (float)atomic_load(&v->gain) / 65536;
	bool plain = g->rate == SPEAKER_RATE;
	int i, k;
	int64_t late = atomic_load(g->late);

	if (drop > read) {
		read = drop;
		m->tone.out.n = m->given = 0;
	}
	bus_zero(o, 2);
	if (!atomic_load(&v->on)) {
		m->read = read;
		atomic_store(&v->read, read);
		return;
	}
	if (plain) {
		for (i = 0; i < BLOCK && read < wrote; i++, read++)
			for (k = 0; k < 2; k++)
				o->s[k][i] = v->s[read % VOICE_ROOM][k] * gain;
	} else {
		while (m->tone.out.n - m->given < BLOCK && read < wrote) {
			tone_add(&m->tone, v->s[read % VOICE_ROOM], 1);
			read++;
		}
		for (i = 0; i < BLOCK && m->given < m->tone.out.n; i++,
		    m->given++)
			for (k = 0; k < 2; k++)
				o->s[k][i] = m->tone.out.s[m->given][k] * gain;
		if (m->given == m->tone.out.n)
			m->given = m->tone.out.n = 0;
	}
	o->quiet = i == 0;
	if (g->voice != NULL)
		late += (int64_t)(atomic_load(&g->voice->wrote) - atomic_load(
		    &g->voice->read)) * 1000000 / SPEAKER_RATE;
	atomic_store(&m->late, late);
	m->read = read;
	atomic_store(&v->when, speaker_now());
	atomic_store_explicit(&v->read, read, memory_order_release);
}

static size_t
channels_of(const int *c)
{
	size_t all = 0;
	int i;

	for (i = 0; i < 16; i++)
		all += (size_t)c[i];
	return all;
}

static void
batch_begin(const struct graph *g, const struct node *n)
{
	struct work_state *w = n->work;
	struct batch *b = &w->in;
	int i;

	memset(b->in, 0, sizeof(b->in));
	memset(b->out, 0, sizeof(b->out));
	for (i = 0; i < n->nin && i < 16; i++)
		b->in[i] = n->kind == NODE_SCRIPT ? n->count : n->in[i] == NULL
		    ? 0 : n->ins[i].n;
	for (i = 0; i < n->nout && i < 16; i++)
		b->out[i] = w->outs[i] > 0 ? w->outs[i] : n->nin == 1 &&
		    n->nout == 1 && b->in[0] > 0 ? b->in[0] : 1;
	b->time = (double)g->at / g->rate;
	b->s = xrealloc(b->s, sizeof(float) * (channels_of(b->in) *
	    (size_t)w->size + 1));
	b->params = xrealloc(b->params, sizeof(float) * ((size_t)w->nparams *
	    (size_t)w->size + 1));
}

static void
batch_send(struct graph *g, struct node *n)
{
	struct work_state *w = n->work;
	struct batch b = w->give;

	w->give = w->in;
	w->in = b;
	w->waits = true;
	graph_tell(g, NEWS_WORK, n->id);
}

static void
work_out(struct node *n, int at)
{
	const struct work_state *w = n->work;
	const float *s = w->play.s;
	int i, k;

	for (i = 0; i < n->nout; i++) {
		if (s == NULL || i >= 16) {
			bus_zero(&n->out[i], 1);
			continue;
		}
		bus_zero(&n->out[i], w->play.out[i]);
		n->out[i].quiet = false;
		for (k = 0; k < w->play.out[i]; k++, s += w->size)
			memcpy(n->out[i].s[k], s + at, sizeof(float) * BLOCK);
	}
}

static void
work_do(struct graph *g, struct node *n)
{
	struct work_state *w = n->work;
	struct bus some = { 0 };
	float *to;
	int i, k, j;

	if (w->dead) {
		for (i = 0; i < n->nout; i++)
			bus_zero(&n->out[i], 1);
		return;
	}
	if (w->fill == 0)
		batch_begin(g, n);
	to = w->in.s;
	for (i = 0; i < n->nin && i < 16; i++) {
		if (w->in.in[i] == 0)
			continue;
		bus_zero(&some, w->in.in[i]);
		bus_add(&some, &n->ins[i], true);
		for (k = 0; k < some.n; k++, to += w->size)
			memcpy(to + w->fill, some.s[k], sizeof(some.s[k]));
	}
	free(some.s);
	for (i = 0; i < n->np; i++)
		for (j = 0; j < BLOCK; j++)
			w->in.params[i * w->size + w->fill + j] =
			    n->p[i].out[n->p[i].still ? 0 : j];
	if (!(g->still && n->kind == NODE_WORKLET))
		work_out(n, w->fill);
	w->fill += BLOCK;
	if (w->fill < w->size)
		return;
	w->fill = 0;
	if (g->still) {
		/* Nobody hears it now, so there's time to wait. */
		batch_send(g, n);
		while (w->waits && !g->stop && !w->dead)
			pthread_cond_wait(&g->cond, &g->lock);
	}
	free(w->play.s);
	w->play = w->next;
	w->next.s = NULL;
	if (g->still) {
		if (n->kind == NODE_WORKLET)
			work_out(n, 0);
	} else if (!w->waits)
		batch_send(g, n);
}

/* ---- All of them ---- */

void
node_do(struct graph *g, struct node *n)
{
	int i;

	switch (n->kind) {
	case NODE_OUT:
		copy(&n->out[0], &n->ins[0]);
		break;
	case NODE_GAIN:
		gain_do(n);
		break;
	case NODE_TONE:
		tone_do(g, n);
		break;
	case NODE_CLIP:
		clip_do(g, n);
		break;
	case NODE_STEADY:
		steady_do(g, n);
		break;
	case NODE_FILTER:
		filter_do(g, n);
		break;
	case NODE_IIR:
		iir_do(n);
		break;
	case NODE_DELAY:
		if (!n->loops)
			delay_write(g, n);
		delay_read(g, n, n->delay->at - (n->loops ? 0 : BLOCK));
		break;
	case NODE_PRESS:
		press_do(g, n);
		break;
	case NODE_SHAPE:
		shape_do(n);
		break;
	case NODE_PAN:
		pan_do(n);
		break;
	case NODE_PLACE:
		place_do(g, n);
		break;
	case NODE_ECHO:
		echo_do(n);
		break;
	case NODE_LOOK:
		look_do(n);
		break;
	case NODE_SPLIT:
		for (i = 0; i < n->nout; i++) {
			bus_zero(&n->out[i], 1);
			if (i >= n->ins[0].n || n->ins[0].quiet)
				continue;
			n->out[i].quiet = false;
			memcpy(n->out[i].s[0], n->ins[0].s[i],
			    sizeof(n->out[i].s[0]));
		}
		break;
	case NODE_MERGE:
		bus_zero(&n->out[0], n->nin);
		for (i = 0; i < n->nin; i++) {
			if (n->ins[i].quiet)
				continue;
			n->out[0].quiet = false;
			memcpy(n->out[0].s[i], n->ins[i].s[0],
			    sizeof(n->out[0].s[i]));
		}
		break;
	case NODE_MEDIA:
		media_do(g, n);
		break;
	case NODE_SCRIPT:
	case NODE_WORKLET:
		work_do(g, n);
		break;
	default:
		break;
	}
}

void
node_late(struct graph *g, struct node *n)
{
	delay_write(g, n);
}

/* ---- For scripts ---- */

static struct node *
enter(struct graph *g, int id, enum node_kind kind)
{
	struct node *n;

	graph_enter(g);
	n = graph_find(g, id, kind);
	if (n == NULL)
		graph_leave(g);
	return n;
}

void
graph_say(struct graph *g, int id, enum node_say what, double v)
{
	struct node *n = enter(g, id, NODE_KINDS);

	if (n == NULL)
		return;
	if (!isfinite(v))
		v = 0;
	switch (what) {
	case SAY_COUNT:
		n->count = v < 1 ? 1 : v > GRAPH_CHANNELS ? GRAPH_CHANNELS :
		    (int)v;
		break;
	case SAY_MODE:
		n->mode = (int)v;
		break;
	case SAY_SPEAKERS:
		n->speakers = v != 0;
		break;
	case SAY_SIZE:
		if (n->kind == NODE_SCRIPT && v >= 256 && v <= 16384)
			n->work->size = (int)v & ~(BLOCK - 1);
		n->num[what] = v;
		break;
	case SAY_OUTPUTS:
		if ((n->kind == NODE_SCRIPT || n->kind == NODE_WORKLET) && v >=
		    0 && v < 16 * 256 && (int)v % 256 <= GRAPH_CHANNELS)
			n->work->outs[(int)v / 256] = (int)v % 256;
		break;
	case SAY_LONGEST:
		n->num[what] = v;
		if (n->kind == NODE_DELAY)
			n->p[0].most = (float)v;
		break;
	case SAY_DONE:
		if (n->kind == NODE_WORKLET) {
			n->work->dead = true;
			pthread_cond_broadcast(&g->cond);
		}
		break;
	default:
		n->num[what] = v;
	}
	graph_leave(g);
}

void
graph_clip(struct graph *g, int id, struct clip *c)
{
	struct conv *made = NULL, *old;
	struct node *n;
	struct clip *was;
	int i, many = 0, was_many;
	float scale = 1;

	if ((n = enter(g, id, NODE_CLIP)) != NULL) {
		was = n->clip->clip;
		if (c != NULL)
			atomic_fetch_add(&c->uses, 1);
		n->clip->clip = c;
		graph_leave(g);
		clip_drop(was);
		return;
	}
	if ((n = enter(g, id, NODE_ECHO)) == NULL)
		return;
	if (c != NULL && c->n > 0 && (c->channels == 1 || c->channels == 2 ||
	    c->channels == 4)) {
		bool normal = n->num[SAY_NORMAL] != 0;

		graph_leave(g);
		if (normal) {
			/* As loud as it was, more or less: what's said how */
			double sum = 0;
			size_t k, all = (size_t)c->channels * (size_t)c->n;

			for (k = 0; k < all; k++)
				sum += (double)c->s[k] * (double)c->s[k];
			sum = sqrt(sum / (double)all);
			if (!isfinite(sum) || sum < 0.000125)
				sum = 0.000125;
			scale = (float)(0.00125 / sum * (44100 / c->rate));
			if (c->channels == 4)
				scale /= 2;
		}
		many = c->channels;
		if (many == 1)
			many = 2;	/* for both, if two come in */
		made = xcalloc((size_t)many, sizeof(*made));
		for (i = 0; i < many; i++) {
			const float *h = c->s + (size_t)(i % c->channels) *
			    (size_t)c->n;
			int first = c->n < 1024 ? c->n : 1024;

			part_new(&made[i].part[0], BLOCK, h, first, scale);
			part_new(&made[i].part[1], 1024, h + first, c->n -
			    first, scale);
		}
		if ((n = enter(g, id, NODE_ECHO)) == NULL) {
			conv_drop(made, many);
			return;
		}
	}
	old = n->echo->conv;
	was_many = n->echo->n;
	n->echo->conv = made;
	n->echo->n = many;
	n->echo->length = c != NULL ? c->n : 0;
	n->echo->quiet = 1 << 30;
	graph_leave(g);
	conv_drop(old, was_many);
}

void
graph_curve(struct graph *g, int id, const float *v, int n)
{
	float *copy = NULL, *was;
	struct node *k;

	if (v != NULL && n > 0) {
		copy = xmalloc(sizeof(float) * (size_t)n);
		memcpy(copy, v, sizeof(float) * (size_t)n);
	}
	if ((k = enter(g, id, NODE_SHAPE)) == NULL) {
		free(copy);
		return;
	}
	was = k->shape->curve;
	k->shape->curve = copy;
	k->shape->n = copy != NULL ? n : 0;
	graph_leave(g);
	free(was);
}

void
graph_wave(struct graph *g, int id, const float *re, const float *im, int n,
    bool as_is)
{
	struct node *k = enter(g, id, NODE_TONE);
	struct wave *w;

	if (k == NULL)
		return;
	w = &k->tone->own;
	wave_drop(w);
	if (re == NULL) {			/* a usual one again */
		w->kind = -1;
		graph_leave(g);
		return;
	}
	w->re = xmalloc(sizeof(float) * (size_t)(n + 1));
	w->im = xmalloc(sizeof(float) * (size_t)(n + 1));
	memcpy(w->re, re, sizeof(float) * (size_t)n);
	memcpy(w->im, im, sizeof(float) * (size_t)n);
	w->n = n;
	w->as_is = as_is;
	graph_leave(g);
}

void
graph_iir(struct graph *g, int id, const double *forward, int nforward,
    const double *back, int nback)
{
	struct node *k = enter(g, id, NODE_IIR);
	int i;

	if (k == NULL)
		return;
	for (i = 0; i < nforward && i < FILTER_MOST; i++)
		k->iir->b[i] = forward[i] / back[0];
	for (i = 0; i < nback && i < FILTER_MOST; i++)
		k->iir->a[i] = back[i] / back[0];
	k->iir->n = nforward > nback ? nforward : nback;
	if (k->iir->n > FILTER_MOST)
		k->iir->n = FILTER_MOST;
	graph_leave(g);
}

void
graph_start(struct graph *g, int id, double when, double from, double lasts)
{
	struct node *n = enter(g, id, NODE_KINDS);

	if (n == NULL)
		return;
	if (node_plays(n) && !n->started) {
		n->started = true;
		/* What's past can't be heard any more: it begins now. */
		n->start = fmax(when * g->rate, (double)g->at);
		if (n->kind == NODE_CLIP) {
			n->clip->from = from;
			n->clip->lasts = lasts;
		}
	}
	graph_leave(g);
}

void
graph_stop(struct graph *g, int id, double when)
{
	struct node *n = enter(g, id, NODE_KINDS);

	if (n == NULL)
		return;
	n->stop = fmax(when * g->rate, 0);
	graph_leave(g);
}

void
graph_look(struct graph *g, int id, float *out, int n)
{
	struct node *k = enter(g, id, NODE_LOOK);
	int i;

	memset(out, 0, sizeof(*out) * (size_t)n);
	if (k == NULL)
		return;
	n = n < KEEP ? n : KEEP;
	for (i = 0; i < n; i++)
		out[i] = k->look->s[(k->look->at - (uint32_t)n + (uint32_t)i) %
		    KEEP];
	graph_leave(g);
}

void
graph_waves(struct graph *g, int id, float *out, int n, double smooth)
{
	struct node *k = enter(g, id, NODE_LOOK);
	struct look_state *s;
	float *in, *re, *im;
	int size, i;

	for (i = 0; i < n; i++)
		out[i] = -INFINITY;
	if (k == NULL)
		return;
	s = k->look;
	size = (int)k->num[SAY_SIZE];
	if (size < 32 || size > KEEP || (size & (size - 1)) != 0) {
		graph_leave(g);
		return;
	}
	if (s->n != size) {
		free(s->smooth);
		spectrum_free(s->way);
		s->smooth = xcalloc((size_t)size / 2 + 1, sizeof(float));
		s->way = spectrum_new(size);
		s->n = size;
		s->block = 0;
	}
	/* Asked twice at the same moment, it's the same. */
	if (s->block != g->block + 1) {
		s->block = g->block + 1;
		in = xmalloc(sizeof(float) * (size_t)size);
		re = xmalloc(sizeof(float) * (size_t)(size / 2 + 1));
		im = xmalloc(sizeof(float) * (size_t)(size / 2 + 1));
		for (i = 0; i < size; i++) {
			double at = 2 * M_PI * i / size;

			/* Softer at both ends */
			in[i] = s->s[(s->at - (uint32_t)size + (uint32_t)i) %
			    KEEP] * (float)(0.42 - 0.5 * cos(at) + 0.08 *
			    cos(2 * at));
		}
		spectrum_do(s->way, in, re, im);
		for (i = 0; i < size / 2; i++) {
			float now = hypotf(re[i], im[i]) / (float)size, v =
			    (float)smooth * s->smooth[i] + (1 - (float)smooth) *
			    now;

			s->smooth[i] = isfinite(v) ? v : 0;
		}
		free(in);
		free(re);
		free(im);
	}
	for (i = 0; i < n && i < size / 2; i++)
		out[i] = s->smooth[i] > 0 ? 20 * log10f(s->smooth[i]) :
		    -INFINITY;
	graph_leave(g);
}

double
graph_pressed(struct graph *g, int id)
{
	struct node *n = enter(g, id, NODE_PRESS);
	double v;

	if (n == NULL)
		return 0;
	v = n->press->now;
	graph_leave(g);
	return v;
}

void
graph_answer_to(struct graph *g, int id, const float *hz, float *much,
    float *turned, int count)
{
	struct node *n = enter(g, id, NODE_KINDS);
	double c[5], b[FILTER_MOST] = { 0 }, a[FILTER_MOST] = { 0 };
	int i, k, many = 3;

	for (i = 0; i < count; i++)
		much[i] = turned[i] = NAN;
	if (n == NULL)
		return;
	if (n->kind == NODE_FILTER) {
		filter_set((int)n->num[SAY_KIND], (double)n->p[0].value *
		    exp2((double)n->p[1].value / 1200), (double)n->p[2].value,
		    (double)n->p[3].value, g->rate, c);
		b[0] = c[0];
		b[1] = c[1];
		b[2] = c[2];
		a[0] = 1;
		a[1] = c[3];
		a[2] = c[4];
	} else if (n->kind == NODE_IIR) {
		many = n->iir->n;
		memcpy(b, n->iir->b, sizeof(b));
		memcpy(a, n->iir->a, sizeof(a));
	} else
		many = 0;
	for (i = 0; i < count && many > 0; i++) {
		double w = -2 * M_PI * (double)hz[i] / g->rate, br = 0, bi = 0,
		    ar = 0, ai = 0, d;

		if (!(hz[i] >= 0) || (double)hz[i] > g->rate / 2)
			continue;
		for (k = 0; k < many; k++) {
			br += b[k] * cos(w * k);
			bi += b[k] * sin(w * k);
			ar += a[k] * cos(w * k);
			ai += a[k] * sin(w * k);
		}
		d = ar * ar + ai * ai;
		much[i] = (float)sqrt((br * br + bi * bi) / d);
		turned[i] = (float)atan2((bi * ar - br * ai) / d, (br * ar + bi
		    * ai) / d);
	}
	graph_leave(g);
}

struct voice *
graph_ear(struct graph *g, int id, _Atomic int64_t **late)
{
	struct node *n = enter(g, id, NODE_MEDIA);

	if (n == NULL)
		return NULL;
	*late = &n->media->late;
	graph_leave(g);
	return &n->media->v;
}

bool
graph_take(struct graph *g, int id, struct work *w)
{
	struct node *n = enter(g, id, NODE_KINDS);
	struct work_state *s;
	int i;

	if (n == NULL)
		return false;
	s = n->work;
	if ((n->kind != NODE_SCRIPT && n->kind != NODE_WORKLET) || !s->waits) {
		graph_leave(g);
		return false;
	}
	memset(w, 0, sizeof(*w));
	w->time = s->give.time;
	w->n = s->size;
	w->inputs = n->nin < 16 ? n->nin : 16;
	w->out = n->nout < 16 ? n->nout : 16;
	for (i = 0; i < 16; i++) {
		w->in[i] = s->give.in[i];
		w->outs[i] = s->give.out[i];
	}
	w->s = s->give.s;
	w->params = s->give.params;
	w->nparams = s->nparams;
	graph_leave(g);
	return true;
}

void
graph_give(struct graph *g, int id, const float *v, size_t many)
{
	struct node *n = enter(g, id, NODE_KINDS);
	struct work_state *s;
	size_t all;

	if (n == NULL)
		return;
	s = n->work;
	if ((n->kind == NODE_SCRIPT || n->kind == NODE_WORKLET) && s->waits) {
		all = channels_of(s->give.out) * (size_t)s->size;
		free(s->next.s);
		s->next.s = NULL;
		if (v != NULL && many >= all && all > 0) {
			s->next.s = xmalloc(sizeof(float) * all);
			memcpy(s->next.s, v, sizeof(float) * all);
			memcpy(s->next.out, s->give.out, sizeof(s->next.out));
		}
		s->waits = false;
		pthread_cond_broadcast(&g->cond);
	}
	graph_leave(g);
}
