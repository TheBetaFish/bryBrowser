/* SPDX-License-Identifier: 0BSD */
/* SVG's <filter>: a chain of steps, each of which makes a picture of those
 * before it. */

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "svgint.h"
#include "usual.h"

enum { STEPS_MOST = 48, FROM_MOST = 16, TABLE_MOST = 64, FINE = 16384 };
enum { THE_PICTURE = -1, ITS_SHAPE = -2, NOTHING = -3 };
#define PIXELS_MOST (24 << 20)

typedef float four __attribute__((vector_size(16)));	/* b g r a */

enum step_kind { STEP_BLUR, STEP_MOVE, STEP_FLOOD, STEP_MATRIX, STEP_COMPOSITE,
	STEP_MERGE, STEP_BLEND, STEP_SHADOW, STEP_TRANSFER, STEP_GROW,
	STEP_NOISE, STEP_SHIFT, STEP_TILE, STEP_AROUND, STEP_SAME };

struct curve {
	char kind;		/* i, t, d, l or g; or none */
	float v[TABLE_MOST];
	int n;
	float slope, add, high, power;
};

struct step {
	enum step_kind kind;
	char name[48];
	int from[FROM_MOST], nfrom;
	bool linear;
	bool has[4];		/* its own x, y, width and height */
	float at[4];
	bool share[4];		/* of the filter's */
	float v[32];		/* whatever it needs */
	int a, b;
	uint32_t color;
	bool current;
	struct curve *curve;	/* r g b a */
};

struct effect {
	bool page;		/* x, y, width and height are lengths */
	float at[4];
	struct step step[STEPS_MOST];
	int n;
};

void
hue_matrix(float degrees, float m[9])
{
	float c = cosf(degrees / 57.29578f), n = sinf(degrees / 57.29578f);

	m[0] = 0.213f + c * 0.787f - n * 0.213f;
	m[1] = 0.715f - c * 0.715f - n * 0.715f;
	m[2] = 0.072f - c * 0.072f + n * 0.928f;
	m[3] = 0.213f - c * 0.213f + n * 0.143f;
	m[4] = 0.715f + c * 0.285f + n * 0.140f;
	m[5] = 0.072f - c * 0.072f - n * 0.283f;
	m[6] = 0.213f - c * 0.213f - n * 0.787f;
	m[7] = 0.715f - c * 0.715f + n * 0.715f;
	m[8] = 0.072f + c * 0.928f + n * 0.072f;
}

/* ---- Reading ---- */

static float
number(const struct mark *t, const char *name, float other)
{
	float v;

	return svg_numbers(svg_get(t, name), &v, 1) == 1 ? v : other;
}

static int
word_of(const struct mark *t, const char *name, const char *words)
{
	struct span s = svg_get(t, name);
	int i;

	for (i = 0; *words != '\0'; i++) {
		size_t n = strcspn(words, " ");

		if (n == s.n && memcmp(words, s.s, n) == 0)
			return i;
		words += n + (words[n] == ' ');
	}
	return -1;
}

static int
from_of(const struct effect *e, struct span s)
{
	int i, last = e->n > 0 ? e->n - 1 : THE_PICTURE;

	if (s.n == 0)
		return last;
	if (same_n(s.s, s.n, "SourceGraphic"))
		return THE_PICTURE;
	if (same_n(s.s, s.n, "SourceAlpha"))
		return ITS_SHAPE;
	for (i = e->n - 1; i >= 0; i--)
		if (same_n(s.s, s.n, e->step[i].name))
			return i;
	return last;
}

/* A property can be an attribute, or in the style of it. */
static struct span
said(const struct mark *t, const char *name)
{
	struct span all = svg_get(t, "style");
	const char *p = all.s, *end = all.s + all.n;
	size_t n = strlen(name);

	while (p < end) {
		const char *stop = memchr(p, ';', (size_t)(end - p)), *q;

		if (stop == NULL)
			stop = end;
		while (p < stop && is_space(*p))
			p++;
		if ((size_t)(stop - p) > n && memcmp(p, name, n) == 0) {
			for (q = p + n; q < stop && is_space(*q); q++)
				;
			if (q < stop && *q == ':') {
				for (q++; q < stop && is_space(*q); q++)
					;
				return (struct span){ q, (size_t)(stop - q) };
			}
		}
		p = stop + 1;
	}
	return svg_get(t, name);
}

static void
color_read(struct step *s, const struct mark *t)
{
	struct span c = said(t, "flood-color");
	float much = 1;
	uint32_t a;

	s->color = 0xff000000;
	if (same_n(c.s, c.n, "currentColor") || same_n(c.s, c.n,
	    "currentcolor"))
		s->current = true;
	else if (c.n > 0)
		css_color_plain(c, &s->color);
	c = said(t, "flood-opacity");
	if (svg_numbers(c, &much, 1) == 1 && c.s[c.n - 1] == '%')
		much /= 100;
	s->v[3] = fminf(fmaxf(much, 0), 1);
	a = (uint32_t)((float)(s->color >> 24) * s->v[3] + 0.5f);
	s->color = (s->color & 0xffffff) | a << 24;
}

static void
matrix_read(struct step *s, const struct mark *t)
{
	static const float light[3] = { 0.213f, 0.715f, 0.072f };
	float v[20] = { 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0,
	    1, 0 }, hue[9], w[20], a;
	struct span in = svg_get(t, "values");
	int i, k;

	switch (word_of(t, "type", "matrix saturate hueRotate "
	    "luminanceToAlpha")) {
	case 1:
		a = 1;
		svg_numbers(in, &a, 1);
		for (i = 0; i < 3; i++)
			for (k = 0; k < 3; k++)
				v[i * 5 + k] = light[k] * (1 - a) + (i == k ?
				    a : 0);
		break;
	case 2:
		a = 0;
		svg_numbers(in, &a, 1);
		hue_matrix(a, hue);
		for (i = 0; i < 9; i++)
			v[i / 3 * 5 + i % 3] = hue[i];
		break;
	case 3:
		memset(v, 0, sizeof(v));
		v[15] = 0.2126f;
		v[16] = 0.7152f;
		v[17] = 0.0722f;
		break;
	default:
		if (svg_numbers(in, w, 20) == 20)
			memcpy(v, w, sizeof(v));
	}
	memcpy(s->v, v, sizeof(v));
}

static void
curve_read(struct step *s, const struct mark *t)
{
	static const char *const names[] = { "feFuncR", "feFuncG", "feFuncB",
	    "feFuncA" };
	struct curve *c;
	int i, kind;

	for (i = 0; i < 4 && !svg_is(t, names[i]); i++)
		;
	if (i == 4 || s->curve == NULL)
		return;
	c = &s->curve[i];
	kind = word_of(t, "type", "identity table discrete linear gamma");
	c->kind = kind < 0 ? 'i' : "itdlg"[kind];
	c->n = svg_numbers(svg_get(t, "tableValues"), c->v, TABLE_MOST);
	c->slope = number(t, "slope", 1);
	c->add = number(t, kind == 4 ? "offset" : "intercept", 0);
	c->high = number(t, "amplitude", 1);
	c->power = number(t, "exponent", 1);
}

static bool
step_read(struct effect *e, struct step *s, const struct mark *t, bool linear)
{
	static const char *const sides[] = { "x", "y", "width", "height" };
	struct span in, way;
	int i, n;

	memset(s, 0, sizeof(*s));
	s->from[0] = from_of(e, svg_get(t, "in"));
	s->nfrom = 1;
	way = said(t, "color-interpolation-filters");
	s->linear = way.n > 0 ? !same_n(way.s, way.n, "sRGB") &&
	    !same_n(way.s, way.n, "srgb") : linear;
	if (svg_is(t, "feGaussianBlur")) {
		s->kind = STEP_BLUR;
		n = svg_numbers(svg_get(t, "stdDeviation"), s->v, 2);
		if (n < 2)
			s->v[1] = s->v[0];
	} else if (svg_is(t, "feOffset")) {
		s->kind = STEP_MOVE;
		s->v[0] = number(t, "dx", 0);
		s->v[1] = number(t, "dy", 0);
	} else if (svg_is(t, "feFlood")) {
		s->kind = STEP_FLOOD;
		s->nfrom = 0;
		color_read(s, t);
	} else if (svg_is(t, "feColorMatrix")) {
		s->kind = STEP_MATRIX;
		matrix_read(s, t);
	} else if (svg_is(t, "feComposite")) {
		s->kind = STEP_COMPOSITE;
		s->from[s->nfrom++] = from_of(e, svg_get(t, "in2"));
		s->a = word_of(t, "operator",
		    "over in out atop xor arithmetic lighter");
		s->v[0] = number(t, "k1", 0);
		s->v[1] = number(t, "k2", 0);
		s->v[2] = number(t, "k3", 0);
		s->v[3] = number(t, "k4", 0);
	} else if (svg_is(t, "feMerge")) {
		s->kind = STEP_MERGE;
		s->nfrom = 0;
	} else if (svg_is(t, "feBlend")) {
		s->kind = STEP_BLEND;
		s->from[s->nfrom++] = from_of(e, svg_get(t, "in2"));
		s->a = word_of(t, "mode", "normal multiply screen overlay "
		    "darken lighten color-dodge color-burn hard-light "
		    "soft-light difference exclusion");
	} else if (svg_is(t, "feDropShadow")) {
		s->kind = STEP_SHADOW;
		color_read(s, t);
		s->v[4] = s->v[5] = 2;
		if (svg_numbers(svg_get(t, "stdDeviation"), s->v + 4, 2) == 1)
			s->v[5] = s->v[4];
		s->v[0] = number(t, "dx", 2);
		s->v[1] = number(t, "dy", 2);
	} else if (svg_is(t, "feComponentTransfer")) {
		s->kind = STEP_TRANSFER;
		s->curve = xcalloc(4, sizeof(*s->curve));
	} else if (svg_is(t, "feMorphology")) {
		s->kind = STEP_GROW;
		s->a = word_of(t, "operator", "erode dilate") == 1;
		if (svg_numbers(svg_get(t, "radius"), s->v, 2) < 2)
			s->v[1] = s->v[0];
	} else if (svg_is(t, "feTurbulence")) {
		s->kind = STEP_NOISE;
		s->nfrom = 0;
		if (svg_numbers(svg_get(t, "baseFrequency"), s->v, 2) < 2)
			s->v[1] = s->v[0];
		s->a = (int)fminf(fmaxf(number(t, "numOctaves", 1), 0), 9);
		s->b = word_of(t, "type", "turbulence fractalNoise") == 1;
		s->v[2] = fminf(fmaxf(number(t, "seed", 0), -2e9f), 2e9f);
	} else if (svg_is(t, "feDisplacementMap")) {
		s->kind = STEP_SHIFT;
		s->from[s->nfrom++] = from_of(e, svg_get(t, "in2"));
		s->v[0] = number(t, "scale", 0);
		s->a = word_of(t, "xChannelSelector", "B G R A");
		s->b = word_of(t, "yChannelSelector", "B G R A");
		s->a = s->a < 0 ? 3 : s->a;
		s->b = s->b < 0 ? 3 : s->b;
	} else if (svg_is(t, "feTile")) {
		s->kind = STEP_TILE;
	} else if (svg_is(t, "feConvolveMatrix")) {
		float order[2] = { 3, 3 }, sum = 0;

		s->kind = STEP_AROUND;
		if (svg_numbers(svg_get(t, "order"), order, 2) == 1)
			order[1] = order[0];
		s->a = (int)fminf(fmaxf(order[0], 1), 5);
		s->b = (int)fminf(fmaxf(order[1], 1), 5);
		if (svg_numbers(svg_get(t, "kernelMatrix"), s->v, 25) != s->a *
		    s->b)
			s->kind = STEP_SAME;
		for (i = 0; i < s->a * s->b; i++)
			sum += s->v[i];
		sum = number(t, "divisor", sum);
		s->v[25] = sum == 0 ? 1 : 1 / sum;
		s->v[26] = number(t, "bias", 0);
		s->v[27] = word_of(t, "preserveAlpha", "true") == 0;
		s->v[28] = (float)(word_of(t, "edgeMode",
		    "duplicate wrap none") == 2);
		s->v[29] = floorf(number(t, "targetX", (float)(s->a / 2)));
		s->v[30] = floorf(number(t, "targetY", (float)(s->b / 2)));
	} else if (t->name_n > 2 && memcmp(t->name, "fe", 2) == 0)
		s->kind = STEP_SAME;	/* not known here */
	else
		return false;
	for (i = 0; i < 32; i++)
		s->v[i] = fminf(fmaxf(s->v[i], -1e6f), 1e6f);
	for (i = 0; i < 4; i++) {
		in = svg_get(t, sides[i]);
		s->has[i] = svg_numbers(in, &s->at[i], 1) == 1;
		s->share[i] = s->has[i] && in.s[in.n - 1] == '%';
	}
	in = svg_get(t, "result");
	if (in.n > 0 && in.n < sizeof(s->name)) {
		memcpy(s->name, in.s, in.n);
		s->name[in.n] = '\0';
	}
	return true;
}

struct effect *
effect_read(const struct mark *t, const char *p, const char *end)
{
	static const char *const sides[] = { "x", "y", "width", "height" };
	static const float usual[4] = { -0.1f, -0.1f, 1.2f, 1.2f };
	struct effect *e = xcalloc(1, sizeof(*e));
	struct mark *k = xmalloc(sizeof(*k));
	struct span text, way = said(t, "color-interpolation-filters");
	bool linear = !same_n(way.s, way.n, "sRGB") && !same_n(way.s, way.n,
	    "srgb");
	struct step *in = NULL;		/* the one whose children these are */
	int i;

	e->page = word_of(t, "filterUnits", "userSpaceOnUse") == 0;
	for (i = 0; i < 4; i++) {
		struct span s = svg_get(t, sides[i]);

		e->at[i] = usual[i];
		if (svg_numbers(s, &e->at[i], 1) == 1 && s.s[s.n - 1] == '%')
			e->at[i] /= 100;
	}
	while (!t->alone && svg_tag(&p, end, k, &text)) {
		if (k->end) {
			if (svg_is(k, "filter") || svg_is(k, "svg"))
				break;
			if (k->name_n > 2 && memcmp(k->name, "fe", 2) == 0 &&
			    !svg_is(k, "feMergeNode") && (k->name_n < 6 ||
			    memcmp(k->name, "feFunc", 6) != 0))
				in = NULL;
			continue;
		}
		if (in != NULL && in->kind == STEP_MERGE && svg_is(k,
		    "feMergeNode")) {
			e->n--;		/* itself isn't before it */
			if (in->nfrom < FROM_MOST)
				in->from[in->nfrom++] = from_of(e, svg_get(k,
				    "in"));
			e->n++;
			continue;
		}
		if (in != NULL && in->kind == STEP_TRANSFER && k->name_n > 6 &&
		    memcmp(k->name, "feFunc", 6) == 0) {
			curve_read(in, k);
			continue;
		}
		if (in != NULL || e->n == STEPS_MOST)
			continue;
		if (step_read(e, &e->step[e->n], k, linear)) {
			if (!k->alone)
				in = &e->step[e->n];
			e->n++;
		}
	}
	free(k);
	return e;
}

void
effect_free(struct effect *e)
{
	int i;

	for (i = 0; e != NULL && i < e->n; i++)
		free(e->step[i].curve);
	free(e);
}

float
effect_space(const struct effect *e, float w, float h)
{
	float r;

	if (e->page)
		return 100;
	r = fmaxf(fmaxf(-e->at[0], e->at[0] + e->at[2] - 1) * w, fmaxf(
	    -e->at[1], e->at[1] + e->at[3] - 1) * h);
	return fminf(fmaxf(r, 0), 600);
}

/* ---- Running ---- */

/* A premultiplied picture of the filter's part */
struct sheet {
	four *px;
	bool linear;
	int x0, y0, x1, y1;	/* the part of it that this step made */
};

struct run {
	const struct effect *e;
	int w, h, x, y;		/* in pixels of the whole */
	float m[6], back[6], sx, sy;
	float part[4];		/* the filter's, in the element's units */
	struct sheet source, shape, done[STEPS_MOST];
};

static float to_line[FINE + 1], to_srgb[FINE + 1];

static void
tables(void)
{
	int i;

	if (to_line[FINE] > 0)
		return;
	for (i = 0; i <= FINE; i++) {
		float v = (float)i / FINE;

		to_line[i] = v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) /
		    1.055f, 2.4f);
		to_srgb[i] = v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1 /
		    2.4f) - 0.055f;
	}
}

static inline float
inside(float v, float most)
{
	return v > 0 ? v < most ? v : most : 0;
}

static four *
paper(const struct run *r)
{
	return xcalloc((size_t)r->w * (size_t)r->h, sizeof(four));
}

static void
convert(const struct run *r, struct sheet *s, bool linear)
{
	const float *t = linear ? to_line : to_srgb;
	size_t i, n = (size_t)r->w * (size_t)r->h;
	int k;

	if (s->linear == linear || s->px == NULL)
		return;
	s->linear = linear;
	for (i = 0; i < n; i++) {
		four c = s->px[i];
		float a = c[3];

		if (a <= 0 || (c[0] <= 0 && c[1] <= 0 && c[2] <= 0))
			continue;
		for (k = 0; k < 3; k++)
			c[k] = t[(int)(inside(c[k] / a, 1) * FINE + 0.5f)] * a;
		s->px[i] = c;
	}
}

static uint32_t
packed(four c)
{
	float a = inside(c[3], 1);

	return (uint32_t)(a * 255 + 0.5f) << 24 | (uint32_t)(inside(c[2], a) *
	    255 + 0.5f) << 16 | (uint32_t)(inside(c[1], a) * 255 + 0.5f) << 8 |
	    (uint32_t)(inside(c[0], a) * 255 + 0.5f);
}

static four
color_of(uint32_t color, bool linear)
{
	float a = (float)(color >> 24) / 255;
	four c = { (float)(color & 255) / 255, (float)(color >> 8 & 255) / 255,
	    (float)(color >> 16 & 255) / 255, 1 };
	int k;

	for (k = 0; k < 3 && linear; k++)
		c[k] = to_line[(int)(c[k] * FINE + 0.5f)];
	return c * a;
}

/* One line of n, "step" apart: each becomes what's around it on average, from
 * "before" ones to "after" ones. Out is somewhere else. */
static void
average(const four *in, four *out, int n, int before, int after)
{
	four sum = { 0 };
	float share = 1 / (float)(before + after + 1);
	int i;

	for (i = 0; i < after && i < n; i++)
		sum += in[i];
	for (i = 0; i < n; i++) {
		if (i + after < n)
			sum += in[i + after];
		if (i - before - 1 >= 0)
			sum -= in[i - before - 1];
		out[i] = sum * share;
	}
}

/* Three averages are nearly the bell curve; the specification says how wide
 * they have to be. Small ones are worked out. */
static void
blur_line(four *line, four *spare, int n, float by)
{
	int d, i, k, reach;

	if (by < 2) {
		float weight[8], sum = 0;

		reach = (int)ceilf(by * 3);
		reach = reach > 7 ? 7 : reach;
		for (i = 0; i <= reach; i++) {
			weight[i] = expf(-(float)(i * i) / (2 * by * by));
			sum += i > 0 ? weight[i] * 2 : weight[i];
		}
		for (i = 0; i < n; i++) {
			four c = line[i] * weight[0];

			for (k = 1; k <= reach; k++) {
				if (i - k >= 0)
					c += line[i - k] * weight[k];
				if (i + k < n)
					c += line[i + k] * weight[k];
			}
			spare[i] = c / sum;
		}
		memcpy(line, spare, sizeof(*line) * (size_t)n);
		return;
	}
	d = (int)(by * 3 * sqrtf(2 * (float)M_PI) / 4 + 0.5f);
	if (d % 2 != 0) {
		average(line, spare, n, d / 2, d / 2);
		average(spare, line, n, d / 2, d / 2);
		average(line, spare, n, d / 2, d / 2);
	} else {
		average(line, spare, n, d / 2, d / 2 - 1);
		average(spare, line, n, d / 2 - 1, d / 2);
		average(line, spare, n, d / 2, d / 2);
	}
	memcpy(line, spare, sizeof(*line) * (size_t)n);
}

enum { BLUR_MOST = 400, AT_ONCE = 8 };

static void
blur(const struct run *r, four *px, float x, float y)
{
	int most = r->w > r->h ? r->w : r->h, i, k, n;
	four *line = xmalloc(sizeof(*line) * (size_t)most * AT_ONCE), *spare =
	    xmalloc(sizeof(*spare) * (size_t)most);

	x = fminf(x, BLUR_MOST);
	y = fminf(y, BLUR_MOST);
	if (x > 0.05f)
		for (i = 0; i < r->h; i++)
			blur_line(px + (size_t)i * (size_t)r->w, spare, r->w,
			    x);
	/* Some columns at a time, to read each row once for them all */
	for (i = 0; i < r->w && y > 0.05f; i += AT_ONCE) {
		int c = r->w - i < AT_ONCE ? r->w - i : AT_ONCE;

		for (k = 0; k < r->h; k++)
			for (n = 0; n < c; n++)
				line[n * most + k] = px[(size_t)k *
				    (size_t)r->w + (size_t)(i + n)];
		for (n = 0; n < c; n++)
			blur_line(line + n * most, spare, r->h, y);
		for (k = 0; k < r->h; k++)
			for (n = 0; n < c; n++)
				px[(size_t)k * (size_t)r->w + (size_t)(i +
				    n)] = line[n * most + k];
	}
	free(line);
	free(spare);
}

/* One pixel of a picture, or nothing outside of it */
static inline four
look(const struct run *r, const four *px, int x, int y)
{
	return x < 0 || y < 0 || x >= r->w || y >= r->h ? (four){ 0 } :
	    px[(size_t)y * (size_t)r->w + (size_t)x];
}

static void
move(const struct run *r, const four *in, four *out, float dx, float dy)
{
	float x = r->m[0] * dx + r->m[2] * dy, y = r->m[1] * dx + r->m[3] * dy;
	int i, k, mx, my;

	if (!(fabsf(x) < 1e5f && fabsf(y) < 1e5f))
		return;
	mx = (int)roundf(x);
	my = (int)roundf(y);
	for (k = 0; k < r->h; k++)
		for (i = 0; i < r->w; i++)
			*out++ = look(r, in, i - mx, k - my);
}

static float
mixed(int mode, float s, float b, float sa, float ba)
{
	/* Both of their own color, not premultiplied */
	float c, d;

	switch (mode) {
	case 1:
		c = s * b;
		break;
	case 2:
		c = s + b - s * b;
		break;
	case 3:
		c = b <= 0.5f ? 2 * s * b : 1 - 2 * (1 - s) * (1 - b);
		break;
	case 4:
		c = fminf(s, b);
		break;
	case 5:
		c = fmaxf(s, b);
		break;
	case 6:
		c = b <= 0 ? 0 : s >= 1 ? 1 : fminf(b / (1 - s), 1);
		break;
	case 7:
		c = b >= 1 ? 1 : s <= 0 ? 0 : 1 - fminf((1 - b) / s, 1);
		break;
	case 8:
		c = s <= 0.5f ? 2 * s * b : 1 - 2 * (1 - s) * (1 - b);
		break;
	case 9:
		d = b <= 0.25f ? ((16 * b - 12) * b + 4) * b : sqrtf(b);
		c = s <= 0.5f ? b - (1 - 2 * s) * b * (1 - b) : b + (2 * s -
		    1) * (d - b);
		break;
	case 10:
		c = fabsf(s - b);
		break;
	case 11:
		c = s + b - 2 * s * b;
		break;
	default:
		c = s;
	}
	return sa * (1 - ba) * s + ba * (1 - sa) * b + sa * ba * c;
}

static four
blend(int mode, four s, four b)
{
	four o;
	int k;

	if (mode <= 0)
		return s + b * (1 - s[3]);
	for (k = 0; k < 3; k++)
		o[k] = mixed(mode, s[3] > 0 ? inside(s[k] / s[3], 1) : 0,
		    b[3] > 0 ? inside(b[k] / b[3], 1) : 0, s[3], b[3]);
	o[3] = s[3] + b[3] - s[3] * b[3];
	return o;
}

static four
composite(const struct step *s, four a, four b)
{
	four c;
	float most;
	int k;

	switch (s->a) {
	case 1:
		return a * b[3];
	case 2:
		return a * (1 - b[3]);
	case 3:
		return a * b[3] + b * (1 - a[3]);
	case 4:
		return a * (1 - b[3]) + b * (1 - a[3]);
	case 5:
		c = a * b * s->v[0] + a * s->v[1] + b * s->v[2] + s->v[3];
		c[3] = most = inside(c[3], 1);
		for (k = 0; k < 3; k++)
			c[k] = inside(c[k], most);
		return c;
	case 6:
		c = a + b;
		for (k = 0; k < 4; k++)
			c[k] = inside(c[k], 1);
		return c;
	default:
		return a + b * (1 - a[3]);
	}
}

static float
curved(const struct curve *c, float v)
{
	float at;
	int k;

	switch (c->kind) {
	case 't':
		if (c->n == 0)
			return v;
		at = v * (float)(c->n - 1);
		k = (int)at;
		if (k >= c->n - 1)
			return inside(c->v[c->n - 1], 1);
		return inside(c->v[k] + (at - (float)k) * (c->v[k + 1] -
		    c->v[k]), 1);
	case 'd':
		if (c->n == 0)
			return v;
		k = (int)(v * (float)c->n);
		return inside(c->v[k >= c->n ? c->n - 1 : k], 1);
	case 'l':
		return inside(c->slope * v + c->add, 1);
	case 'g':
		return inside(c->high * powf(v, c->power) + c->add, 1);
	default:
		return v;
	}
}

static void
transfer(const struct run *r, const struct step *s, const four *in, four *out)
{
	enum { STEPS = 1024 };
	float (*t)[STEPS + 1] = xmalloc(sizeof(*t) * 4);
	size_t i, n = (size_t)r->w * (size_t)r->h;
	int k, j;

	for (k = 0; k < 4; k++)
		for (j = 0; j <= STEPS; j++)
			t[k][j] = curved(&s->curve[k == 3 ? 3 : 2 - k],
			    (float)j / STEPS);
	for (i = 0; i < n; i++) {
		four c = in[i], o;
		float a = inside(c[3], 1);

		o[3] = t[3][(int)(a * STEPS + 0.5f)];
		for (k = 0; k < 3; k++)
			o[k] = o[3] * t[k][a > 0 ? (int)(inside(c[k] / a, 1) *
			    STEPS + 0.5f) : 0];
		out[i] = o;
	}
	free(t);
}

static void
matrix(const struct run *r, const float *v, const four *in, four *out)
{
	size_t i, n = (size_t)r->w * (size_t)r->h;

	for (i = 0; i < n; i++) {
		four c = in[i];
		float a = c[3], x[4] = { 0, 0, 0, a }, o[4];
		int k;

		if (a > 0) {
			x[0] = c[2] / a;
			x[1] = c[1] / a;
			x[2] = c[0] / a;
		}
		for (k = 0; k < 4; k++)
			o[k] = inside(v[k * 5] * x[0] + v[k * 5 + 1] * x[1] +
			    v[k * 5 + 2] * x[2] + v[k * 5 + 3] * x[3] + v[k *
			    5 + 4], 1);
		out[i] = (four){ o[2], o[1], o[0], 1 } * o[3];
	}
}

/* The least or the most of what's around it */
static void
grow(const struct run *r, const four *in, four *out, bool more, int rx, int ry)
{
	four *half = paper(r);
	int x, y, i, k;

	for (y = 0; y < r->h; y++)
		for (x = 0; x < r->w; x++) {
			four c = look(r, in, x - rx, y);

			for (i = -rx + 1; i <= rx; i++) {
				four d = look(r, in, x + i, y);

				for (k = 0; k < 4; k++)
					c[k] = more ? fmaxf(c[k], d[k]) :
					    fminf(c[k], d[k]);
			}
			half[(size_t)y * (size_t)r->w + (size_t)x] = c;
		}
	for (y = 0; y < r->h; y++)
		for (x = 0; x < r->w; x++) {
			four c = look(r, half, x, y - ry);

			for (i = -ry + 1; i <= ry; i++) {
				four d = look(r, half, x, y + i);

				for (k = 0; k < 4; k++)
					c[k] = more ? fmaxf(c[k], d[k]) :
					    fminf(c[k], d[k]);
			}
			*out++ = c;
		}
	free(half);
}

static void
around(const struct run *r, const struct step *s, const four *in, four *out)
{
	int x, y, i, k, n = s->a * s->b;

	for (y = 0; y < r->h; y++)
		for (x = 0; x < r->w; x++) {
			four c = { 0 }, was = look(r, in, x, y);

			for (k = 0; k < s->b; k++)
				for (i = 0; i < s->a; i++) {
					int ax = x + i - (int)s->v[29], ay = y +
					    k - (int)s->v[30];

					if (s->v[28] == 0) {
						ax = ax < 0 ? 0 : ax >= r->w ?
						    r->w - 1 : ax;
						ay = ay < 0 ? 0 : ay >= r->h ?
						    r->h - 1 : ay;
					}
					c += look(r, in, ax, ay) * s->v[n - 1 -
					    (k * s->a + i)];
				}
			c = c * s->v[25] + s->v[26] * was[3];
			if (s->v[27] != 0)
				c[3] = was[3];
			c[3] = inside(c[3], 1);
			for (i = 0; i < 3; i++)
				c[i] = inside(c[i], c[3]);
			*out++ = c;
		}
}

/* ---- feTurbulence ---- */

enum { GRID = 256 };

/* Four fields of directions, one for each of r g b a, in an order that comes
 * from the seed. The specification fixes the random numbers, so that it looks
 * the same everywhere. */
struct noise {
	int order[GRID * 2 + 2];
	float way[GRID * 2 + 2][4][2];
};

static int64_t
chance(int64_t was)
{
	return was * 16807 % 2147483647;
}

static void
noise_begin(struct noise *o, float from)
{
	int64_t seed = (int64_t)from;
	int i, k, j;

	if (seed <= 0)
		seed = -(seed % 2147483646) + 1;
	if (seed > 2147483646)
		seed = 2147483646;
	for (k = 0; k < 4; k++)
		for (i = 0; i < GRID; i++) {
			float *v = o->way[i][k], len;

			for (j = 0; j < 2; j++) {
				seed = chance(seed);
				v[j] = (float)(seed % (GRID * 2) - GRID) /
				    GRID;
			}
			len = hypotf(v[0], v[1]);
			v[0] /= len > 0 ? len : 1;
			v[1] /= len > 0 ? len : 1;
		}
	for (i = 0; i < GRID; i++)
		o->order[i] = i;
	for (i = GRID - 1; i > 0; i--) {
		int was = o->order[i];

		seed = chance(seed);
		j = (int)(seed % GRID);
		o->order[i] = o->order[j];
		o->order[j] = was;
	}
	for (i = 0; i < GRID + 2; i++) {
		o->order[GRID + i] = o->order[i];
		memcpy(o->way[GRID + i], o->way[i], sizeof(o->way[i]));
	}
}

static inline four
toward(const struct noise *o, int at, float x, float y)
{
	const float (*w)[2] = o->way[at];

	return (four){ w[2][0], w[1][0], w[0][0], w[3][0] } * x + (four){
	    w[2][1], w[1][1], w[0][1], w[3][1] } * y;
}

static four
noise_at(const struct noise *o, double x, double y)
{
	double fx, fy;
	float rx, ry, sx, sy;
	int ix, iy, a, b, x1, y1;
	four up, down;

	x += 4096;
	y += 4096;
	if (!(fabs(x) < 1e9 && fabs(y) < 1e9))
		return (four){ 0 };
	fx = floor(x);
	fy = floor(y);
	rx = (float)(x - fx);
	ry = (float)(y - fy);
	ix = (int)fx & (GRID - 1);
	iy = (int)fy & (GRID - 1);
	x1 = (ix + 1) & (GRID - 1);
	y1 = (iy + 1) & (GRID - 1);
	a = o->order[ix];
	b = o->order[x1];
	sx = rx * rx * (3 - 2 * rx);
	sy = ry * ry * (3 - 2 * ry);
	up = toward(o, o->order[a + iy], rx, ry);
	up += (toward(o, o->order[b + iy], rx - 1, ry) - up) * sx;
	down = toward(o, o->order[a + y1], rx, ry - 1);
	down += (toward(o, o->order[b + y1], rx - 1, ry - 1) - down) * sx;
	return up + (down - up) * sy;
}

static void
noise(const struct run *r, const struct step *s, four *out)
{
	struct noise *o = xmalloc(sizeof(*o));
	int x, y, i, k;

	noise_begin(o, s->v[2]);
	for (y = 0; y < r->h; y++)
		for (x = 0; x < r->w; x++) {
			float px = (float)(x + r->x), py = (float)(y + r->y);
			double ux = (r->back[0] * px + r->back[2] * py +
			    r->back[4]) * fmaxf(s->v[0], 0), uy = (r->back[1] *
			    px + r->back[3] * py + r->back[5]) * fmaxf(s->v[1],
			    0);
			four sum = { 0 };
			float share = 1;

			for (i = 0; i < s->a; i++) {
				four v = noise_at(o, ux, uy);

				for (k = 0; k < 4 && !s->b; k++)
					v[k] = fabsf(v[k]);
				sum += v * share;
				ux *= 2;
				uy *= 2;
				share /= 2;
			}
			if (s->b)
				sum = (sum + 1) / 2;
			for (k = 0; k < 4; k++)
				sum[k] = inside(sum[k], 1);
			*out++ = (four){ sum[0], sum[1], sum[2], 1 } * sum[3];
		}
	free(o);
}

/* ---- */

static void
shift(const struct run *r, const struct step *s, const four *in,
    const four *map, four *out)
{
	int x, y;

	for (y = 0; y < r->h; y++)
		for (x = 0; x < r->w; x++) {
			four c = *map++;
			float a = c[3], vx = s->a == 3 ? a : a > 0 ? c[s->a] /
			    a : 0, vy = s->b == 3 ? a : a > 0 ? c[s->b] / a :
			    0, dx = s->v[0] * (vx - 0.5f), dy = s->v[0] * (vy -
			    0.5f);

			dx = inside(r->m[0] * dx + r->m[2] * dy + (float)x +
			    1e5f, 2e5f) - 1e5f;
			dy = inside(r->m[1] * s->v[0] * (vx - 0.5f) + r->m[3] *
			    dy + (float)y + 1e5f, 2e5f) - 1e5f;
			*out++ = look(r, in, (int)floorf(dx + 0.5f),
			    (int)floorf(dy + 0.5f));
		}
}

/* Which pixels a step is about */
static void
part_of(const struct run *r, const struct step *s, struct sheet *out)
{
	float v[4], x0 = FLT_MAX, y0 = FLT_MAX, x1 = -FLT_MAX, y1 = -FLT_MAX;
	int i;

	out->x0 = out->y0 = 0;
	out->x1 = r->w;
	out->y1 = r->h;
	if (!s->has[0] && !s->has[1] && !s->has[2] && !s->has[3])
		return;
	for (i = 0; i < 4; i++)
		v[i] = !s->has[i] ? r->part[i] : s->share[i] ? (i < 2 ?
		    r->part[i] : 0) + r->part[i < 2 ? i + 2 : i] * s->at[i] /
		    100 : s->at[i];
	for (i = 0; i < 4; i++) {
		float x = v[0] + (i & 1 ? v[2] : 0), y = v[1] + (i & 2 ? v[3] :
		    0), px = r->m[0] * x + r->m[2] * y + r->m[4], py = r->m[1] *
		    x + r->m[3] * y + r->m[5];

		x0 = fminf(x0, px);
		x1 = fmaxf(x1, px);
		y0 = fminf(y0, py);
		y1 = fmaxf(y1, py);
	}
	out->x0 = (int)inside(roundf(x0) - (float)r->x, (float)r->w);
	out->x1 = (int)inside(roundf(x1) - (float)r->x, (float)r->w);
	out->y0 = (int)inside(roundf(y0) - (float)r->y, (float)r->h);
	out->y1 = (int)inside(roundf(y1) - (float)r->y, (float)r->h);
}

static struct sheet *
source_of(struct run *r, int from)
{
	return from >= 0 ? &r->done[from] : from == ITS_SHAPE ? &r->shape :
	    &r->source;
}

static void
step_run(struct run *r, int at, uint32_t color)
{
	const struct step *s = &r->e->step[at];
	struct sheet *o = &r->done[at], *a = NULL, *b = NULL;
	size_t i, n = (size_t)r->w * (size_t)r->h;
	uint32_t c = s->color;
	int k, x, y;

	o->px = paper(r);
	o->linear = s->linear;
	part_of(r, s, o);
	for (k = 0; k < s->nfrom; k++) {
		struct sheet *q = source_of(r, s->from[k]);

		convert(r, q, s->linear);
		if (k == 0)
			a = q;
		else if (k == 1)
			b = q;
	}
	if (s->current)			/* v[3] is flood-opacity */
		c = (color & 0xffffff) | (uint32_t)((float)(color >> 24) *
		    s->v[3] + 0.5f) << 24;
	switch (s->kind) {
	case STEP_BLUR:
		memcpy(o->px, a->px, sizeof(four) * n);
		blur(r, o->px, s->v[0] * r->sx, s->v[1] * r->sy);
		break;
	case STEP_MOVE:
		move(r, a->px, o->px, s->v[0], s->v[1]);
		break;
	case STEP_FLOOD:
		{
			four f = color_of(c, s->linear);

			for (i = 0; i < n; i++)
				o->px[i] = f;
		}
		break;
	case STEP_MATRIX:
		matrix(r, s->v, a->px, o->px);
		break;
	case STEP_COMPOSITE:
		for (i = 0; i < n; i++)
			o->px[i] = composite(s, a->px[i], b->px[i]);
		break;
	case STEP_BLEND:
		for (i = 0; i < n; i++)
			o->px[i] = blend(s->a, a->px[i], b->px[i]);
		break;
	case STEP_MERGE:
		for (k = 0; k < s->nfrom; k++) {
			const four *q = source_of(r, s->from[k])->px;

			for (i = 0; i < n; i++)
				o->px[i] = q[i] + o->px[i] * (1 - q[i][3]);
		}
		break;
	case STEP_SHADOW:
		{
			four f = color_of(c, s->linear);

			move(r, a->px, o->px, s->v[0], s->v[1]);
			blur(r, o->px, s->v[4] * r->sx, s->v[5] * r->sy);
			for (i = 0; i < n; i++)
				o->px[i] = a->px[i] + f * o->px[i][3] * (1 -
				    a->px[i][3]);
		}
		break;
	case STEP_TRANSFER:
		transfer(r, s, a->px, o->px);
		break;
	case STEP_GROW:
		grow(r, a->px, o->px, s->a != 0, (int)inside(s->v[0] * r->sx +
		    0.5f, 60), (int)inside(s->v[1] * r->sy + 0.5f, 60));
		break;
	case STEP_NOISE:
		noise(r, s, o->px);
		break;
	case STEP_SHIFT:
		shift(r, s, a->px, b->px, o->px);
		break;
	case STEP_TILE:
		if (a->x1 > a->x0 && a->y1 > a->y0)
			for (y = 0; y < r->h; y++)
				for (x = 0; x < r->w; x++) {
					int w = a->x1 - a->x0, h = a->y1 -
					    a->y0;

					o->px[(size_t)y * (size_t)r->w +
					    (size_t)x] = look(r, a->px, a->x0 +
					    ((x - a->x0) % w + w) % w, a->y0 +
					    ((y - a->y0) % h + h) % h);
				}
		break;
	case STEP_AROUND:
		around(r, s, a->px, o->px);
		break;
	case STEP_SAME:
		memcpy(o->px, a->px, sizeof(four) * n);
		break;
	}
	if (o->x0 > 0 || o->y0 > 0 || o->x1 < r->w || o->y1 < r->h)
		for (i = 0, y = 0; y < r->h; y++)
			for (x = 0; x < r->w; x++, i++)
				if (x < o->x0 || x >= o->x1 || y < o->y0 || y >=
				    o->y1)
					o->px[i] = (four){ 0 };
}

void
effect_run(const struct effect *e, uint32_t *px, int w, int h, const float *m,
    const float *box, uint32_t color)
{
	struct run *r;
	struct step whole = { .has = { true, true, true, true } };
	float det = m[0] * m[3] - m[1] * m[2];
	size_t i, n;
	int k, j, x, y;

	if (e->n == 0 || w <= 0 || h <= 0 || !isfinite(det) || fabsf(det) <
	    1e-12f || !isfinite(m[4]) || !isfinite(m[5])) {
		/* Without steps there's nothing at all to see. */
		if (e->n == 0 && w > 0 && h > 0)
			memset(px, 0, sizeof(*px) * (size_t)w * (size_t)h);
		return;
	}
	tables();
	r = xcalloc(1, sizeof(*r));
	r->e = e;
	memcpy(r->m, m, sizeof(r->m));
	r->back[0] = m[3] / det;
	r->back[1] = -m[1] / det;
	r->back[2] = -m[2] / det;
	r->back[3] = m[0] / det;
	r->back[4] = -(r->back[0] * m[4] + r->back[2] * m[5]);
	r->back[5] = -(r->back[1] * m[4] + r->back[3] * m[5]);
	r->sx = hypotf(m[0], m[1]);
	r->sy = hypotf(m[2], m[3]);
	for (k = 0; k < 4; k++)
		r->part[k] = e->page ? e->at[k] : e->at[k] * box[k < 2 ? k +
		    2 : k] + (k < 2 ? box[k] : 0);
	/* Only the filter's part is worked on. */
	r->w = w;
	r->h = h;
	memcpy(whole.at, r->part, sizeof(whole.at));
	part_of(r, &whole, &r->source);
	r->x = r->source.x0;
	r->y = r->source.y0;
	r->w = r->source.x1 - r->x;
	r->h = r->source.y1 - r->y;
	n = r->w > 0 && r->h > 0 ? (size_t)r->w * (size_t)r->h : 0;
	if (n > PIXELS_MOST) {
		free(r);
		return;			/* as it is */
	}
	if (n > 0) {
		r->source.px = paper(r);
		r->source.x0 = r->source.y0 = 0;
		r->source.x1 = r->w;
		r->source.y1 = r->h;
		r->shape = r->source;
		r->shape.px = paper(r);
		for (i = 0, y = 0; y < r->h; y++)
			for (x = 0; x < r->w; x++, i++) {
				uint32_t c = px[(size_t)(y + r->y) * (size_t)w +
				    (size_t)(x + r->x)];
				four v = { (float)(c & 255), (float)(c >> 8 &
				    255), (float)(c >> 16 & 255), (float)(c >>
				    24) };

				r->source.px[i] = v / 255;
				r->shape.px[i] = (four){ 0, 0, 0, v[3] / 255 };
			}
	}
	memset(px, 0, sizeof(*px) * (size_t)w * (size_t)h);
	for (k = 0; k < e->n && n > 0; k++) {
		step_run(r, k, color);
		/* What nobody needs any more goes. */
		for (j = 0; j < k; j++) {
			bool used = false;
			int a, b;

			for (a = k + 1; a < e->n; a++)
				for (b = 0; b < e->step[a].nfrom; b++)
					used = used || e->step[a].from[b] == j;
			if (!used) {
				free(r->done[j].px);
				r->done[j].px = NULL;
			}
		}
	}
	if (n > 0) {
		struct sheet *last = &r->done[e->n - 1];

		convert(r, last, false);
		for (i = 0, y = 0; y < r->h; y++)
			for (x = 0; x < r->w; x++, i++)
				px[(size_t)(y + r->y) * (size_t)w + (size_t)(x +
				    r->x)] = packed(last->px[i]);
	}
	for (k = 0; k < e->n; k++)
		free(r->done[k].px);
	free(r->source.px);
	free(r->shape.px);
	free(r);
}
