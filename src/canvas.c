/* SPDX-License-Identifier: 0BSD */
#include "canvas.h"
#include "font.h"
#include "page.h"
#include "picture.h"
#include "shape.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FN(name) static jsv name(js *J, jsv self, int n, jsv *a)

/* All numbered as in web.js */
enum op {
	DO_SAVE, DO_RESTORE, DO_SET_TURN, DO_TURN, DO_RESET, DO_BEGIN, DO_CLOSE,
	DO_MOVE, DO_LINE, DO_QUAD, DO_CUBIC, DO_ARC, DO_ARC_TO, DO_ELLIPSE,
	DO_RECT, DO_ROUND_RECT, DO_FILL, DO_STROKE, DO_CLIP, DO_FILL_RECT,
	DO_STROKE_RECT, DO_CLEAR_RECT, DO_IN_PATH, DO_IN_STROKE, DO_SET,
	DO_DASH, DO_PUT_AWAY, DO_TAKE_BACK,
};
enum number {
	N_ALPHA, N_WIDTH, N_MITER, N_DASH_AT, N_BLUR, N_SHADOW_X, N_SHADOW_Y,
	N_CAP, N_JOIN, N_MIX, N_SMOOTH, N_ALIGN, N_BASE, N_ALL
};
enum mix {
	MIX_OVER, MIX_IN, MIX_OUT, MIX_ATOP, MIX_UNDER, MIX_KEEP_IN,
	MIX_KEEP_OUT, MIX_KEEP_ATOP, MIX_XOR, MIX_LIGHTER, MIX_COPY,
	MIX_MULTIPLY, MIX_SCREEN, MIX_OVERLAY, MIX_DARKEN, MIX_LIGHTEN,
	MIX_DODGE, MIX_BURN, MIX_HARD, MIX_SOFT, MIX_DIFFERENCE, MIX_EXCLUDE,
};
enum { MOST = 300 << 20, DASHES = 32, STATES = 4096 };

/* What it's drawn with */
struct paint {
	enum { PAINT_COLOR, PAINT_LINEAR, PAINT_RADIAL, PAINT_CONIC,
	    PAINT_PICTURE } kind;
	uint32_t color;			/* not premultiplied */
	float v[6];
	uint32_t *steps;		/* 256; its own */
	uint32_t *px;			/* a pattern's; its own */
	int w, h, bytes;
	bool across, down, clamp, smooth;
	float m[6];			/* turns a pattern */
	int *uses;
};

struct state {
	float m[6], v[N_ALL], dash[DASHES];
	int ndash;
	struct paint fill, stroke;
	uint32_t shadow;
	struct style *font;
	uint8_t *clip;			/* for each pixel, or NULL */
	int *clip_uses;
};

struct canvas {
	struct node *node;
	struct picture *pic;		/* or NULL, if it's far too large */
	struct state *st;		/* the last one is what counts */
	int n, room;
	struct shape path, away;
	bool foreign;			/* there's something of another site in
					 * it: scripts can't look */
};

/* ---- States ---- */

static void
paint_drop(struct paint *p)
{
	if (p->uses != NULL && --*p->uses == 0) {
		free(p->steps);
		free(p->px);
		free(p->uses);
	}
	memset(p, 0, sizeof(*p));
}

static void
paint_ready(struct paint *p)
{
	p->uses = xcalloc(1, sizeof(*p->uses));
	*p->uses = 1;
}

static void
clip_drop(struct state *s)
{
	if (s->clip_uses != NULL && --*s->clip_uses == 0) {
		free(s->clip);
		free(s->clip_uses);
	}
	s->clip = NULL;
	s->clip_uses = NULL;
}

static void
state_drop(struct state *s)
{
	paint_drop(&s->fill);
	paint_drop(&s->stroke);
	clip_drop(s);
	free(s->font);
}

static void
state_first(struct state *s)
{
	memset(s, 0, sizeof(*s));
	s->m[0] = s->m[3] = s->v[N_ALPHA] = s->v[N_WIDTH] = s->v[N_SMOOTH] = 1;
	s->v[N_MITER] = 10;
	s->fill.color = s->stroke.color = 0xff000000;
	s->font = xmalloc(sizeof(*s->font));
	css_font("10px sans-serif", s->font);
}

static void
canvas_reset(struct canvas *c)
{
	const char *v;
	int w = 300, h = 150;

	while (c->n > 0)
		state_drop(&c->st[--c->n]);
	if (c->room == 0) {
		c->room = 4;
		c->st = xmalloc(sizeof(*c->st) * (size_t)c->room);
	}
	state_first(&c->st[c->n++]);
	c->path.n = 0;
	if ((v = node_attr(c->node, "width")) != NULL && atoi(v) >= 0 &&
	    is_digit(*v))
		w = atoi(v);
	if ((v = node_attr(c->node, "height")) != NULL && atoi(v) >= 0 &&
	    is_digit(*v))
		h = atoi(v);
	if (c->pic == NULL || c->pic->w != w || c->pic->h != h) {
		if (c->pic != NULL)
			picture_free(c->pic);
		c->pic = (int64_t)w * h * 4 > MOST ? NULL : picture_new(w, h);
		c->node->pic = c->pic;
	} else
		memset(c->pic->px, 0, (size_t)w * (size_t)h * 4);
	c->foreign = false;
}

static struct state *now(struct canvas *c) { return &c->st[c->n - 1]; }

static void
save(struct canvas *c)
{
	struct state *s;

	if (c->n >= STATES)
		return;
	if (c->n == c->room) {
		c->room *= 2;
		c->st = xrealloc(c->st, sizeof(*c->st) * (size_t)c->room);
	}
	s = &c->st[c->n];
	*s = c->st[c->n - 1];
	c->n++;
	if (s->fill.uses != NULL)
		++*s->fill.uses;
	if (s->stroke.uses != NULL)
		++*s->stroke.uses;
	if (s->clip_uses != NULL)
		++*s->clip_uses;
	s->font = xmalloc(sizeof(*s->font));
	*s->font = *c->st[c->n - 2].font;
}

/* ---- Pixels ---- */

static bool
turn_back(const float *m, float *r)
{
	float d = m[0] * m[3] - m[1] * m[2];

	if (d == 0 || !isfinite(d))
		return false;
	r[0] = m[3] / d;
	r[1] = -m[1] / d;
	r[2] = -m[2] / d;
	r[3] = m[0] / d;
	r[4] = (m[2] * m[5] - m[3] * m[4]) / d;
	r[5] = (m[1] * m[4] - m[0] * m[5]) / d;
	return true;
}

/* First b, then a */
static void
turn_by(const float *a, const float *b, float *to)
{
	float r[6];

	r[0] = a[0] * b[0] + a[2] * b[1];
	r[1] = a[1] * b[0] + a[3] * b[1];
	r[2] = a[0] * b[2] + a[2] * b[3];
	r[3] = a[1] * b[2] + a[3] * b[3];
	r[4] = a[0] * b[4] + a[2] * b[5] + a[4];
	r[5] = a[1] * b[4] + a[3] * b[5] + a[5];
	memcpy(to, r, sizeof(r));
}

static uint32_t
fade(uint32_t c, unsigned by)		/* 0 to 255 */
{
	uint32_t rb = (c & 0xff00ff) * by + 0x800080, ag = (c >> 8 & 0xff00ff) *
	    by + 0x800080;

	rb = (rb + (rb >> 8 & 0xff00ff)) >> 8 & 0xff00ff;
	ag = (ag + (ag >> 8 & 0xff00ff)) & 0xff00ff00;
	return rb | ag;
}

static uint32_t
picked(const struct paint *p, int x, int y)
{
	if (p->clamp) {
		x = x < 0 ? 0 : x >= p->w ? p->w - 1 : x;
		y = y < 0 ? 0 : y >= p->h ? p->h - 1 : y;
	} else {
		if (p->across) {
			x %= p->w;
			x += x < 0 ? p->w : 0;
		}
		if (p->down) {
			y %= p->h;
			y += y < 0 ? p->h : 0;
		}
		if (x < 0 || y < 0 || x >= p->w || y >= p->h)
			return 0;
	}
	return p->px[(size_t)y * (size_t)p->w + (size_t)x];
}

/* Its color at a place, premultiplied. back: from the canvas to what it's
 * drawn with */
static uint32_t
color_at(const struct paint *p, const float *back, float px, float py)
{
	float x = back[0] * px + back[2] * py + back[4], y = back[1] * px +
	    back[3] * py + back[5], t = 0, v[4] = { 0 };
	uint32_t c = 0;
	int i, k, ix, iy, many;

	switch (p->kind) {
	case PAINT_COLOR:
		return premultiply(p->color);
	case PAINT_LINEAR: {
		float dx = p->v[2] - p->v[0], dy = p->v[3] - p->v[1];

		t = ((x - p->v[0]) * dx + (y - p->v[1]) * dy) / (dx * dx + dy *
		    dy);
		break;
	}
	case PAINT_RADIAL: {
		/* The largest t whose circle goes through it */
		float cx = p->v[3] - p->v[0], cy = p->v[4] - p->v[1], cr =
		    p->v[5] - p->v[2], qx = x - p->v[0], qy = y - p->v[1], a =
		    cx * cx + cy * cy - cr * cr, b = qx * cx + qy * cy + p->v[2]
		    * cr, e = qx * qx + qy * qy - p->v[2] * p->v[2], d;

		if (fabsf(a) < 1e-6f) {
			if (b == 0)
				return 0;
			t = e / (2 * b);
		} else {
			d = b * b - a * e;
			if (d < 0)
				return 0;
			d = sqrtf(d);
			t = fmaxf((b + d) / a, (b - d) / a);
			if (p->v[2] + t * cr < 0)
				t = fminf((b + d) / a, (b - d) / a);
		}
		if (p->v[2] + t * cr < 0)
			return 0;
		break;
	}
	case PAINT_CONIC:
		t = (atan2f(y - p->v[2], x - p->v[1]) - p->v[0]) /
		    6.2831853f;
		t -= floorf(t);
		break;
	case PAINT_PICTURE:
		if (!p->smooth)
			return picked(p, (int)floorf(x), (int)floorf(y));
		/* Smaller than it is: look at more of it. */
		t = fmaxf(fabsf(back[0]) + fabsf(back[2]), fabsf(back[1]) +
		    fabsf(back[3]));
		many = (int)fminf(ceilf(t - 0.5f), 8);
		if (many > 1) {
			for (i = 0; i < many * many; i++) {
				float ox = ((float)(i % many) + 0.5f) /
				    (float)many - 0.5f, oy = ((float)(i / many)
				    + 0.5f) / (float)many - 0.5f;

				c = picked(p, (int)floorf(x + back[0] * ox +
				    back[2] * oy), (int)floorf(y + back[1] * ox
				    + back[3] * oy));
				for (k = 0; k < 4; k++)
					v[k] += (float)(c >> k * 8 & 255);
			}
			for (c = 0, k = 0; k < 4; k++)
				c |= (uint32_t)(v[k] / (float)(many * many) +
				    0.5f) << k * 8;
			return c;
		}
		x -= 0.5f;
		y -= 0.5f;
		ix = (int)floorf(x);
		iy = (int)floorf(y);
		if (fabsf(x - (float)ix) < 0.004f && fabsf(y - (float)iy) <
		    0.004f)
			return picked(p, ix, iy);
		for (i = 0; i < 4; i++) {
			float part = (i & 1 ? x - (float)ix : 1 - x + (float)ix)
			    * (i & 2 ? y - (float)iy : 1 - y + (float)iy);

			c = picked(p, ix + (i & 1), iy + (i >> 1));
			for (k = 0; k < 4; k++)
				v[k] += (float)(c >> k * 8 & 255) * part;
		}
		for (c = 0, k = 0; k < 4; k++)
			c |= (uint32_t)(v[k] + 0.5f) << k * 8;
		return c;
	}
	return p->steps[(int)(fminf(fmaxf(t, 0), 1) * 255 + 0.5f)];
}

/* How two colors mix, 0 to 1 */
static float
mixed(enum mix how, float b, float s)
{
	switch (how) {
	case MIX_MULTIPLY:
		return b * s;
	case MIX_SCREEN:
		return b + s - b * s;
	case MIX_OVERLAY:
		return mixed(MIX_HARD, s, b);
	case MIX_DARKEN:
		return fminf(b, s);
	case MIX_LIGHTEN:
		return fmaxf(b, s);
	case MIX_DODGE:
		return b == 0 ? 0 : s >= 1 ? 1 : fminf(1, b / (1 - s));
	case MIX_BURN:
		return b >= 1 ? 1 : s <= 0 ? 0 : 1 - fminf(1, (1 - b) / s);
	case MIX_HARD:
		return s <= 0.5f ? b * 2 * s : mixed(MIX_SCREEN, b, 2 * s - 1);
	case MIX_SOFT:
		if (s <= 0.5f)
			return b - (1 - 2 * s) * b * (1 - b);
		return b + (2 * s - 1) * ((b <= 0.25f ? ((16 * b - 12) * b + 4)
		    * b : sqrtf(b)) - b);
	case MIX_DIFFERENCE:
		return fabsf(b - s);
	case MIX_EXCLUDE:
		return b + s - 2 * b * s;
	default:
		return s;
	}
}

static uint32_t
mix(enum mix how, uint32_t b, uint32_t s)
{
	unsigned as = s >> 24, ab = b >> 24, fs = 255, fb = 0;
	uint32_t x, y, r = 0;
	int k;

	switch (how) {
	case MIX_OVER:
		return over(b, s, 255);
	case MIX_IN:
		fs = ab;
		break;
	case MIX_OUT:
		fs = 255 - ab;
		break;
	case MIX_ATOP:
		fs = ab;
		fb = 255 - as;
		break;
	case MIX_UNDER:
		return over(s, b, 255);
	case MIX_KEEP_IN:
		fs = 0;
		fb = as;
		break;
	case MIX_KEEP_OUT:
		fs = 0;
		fb = 255 - as;
		break;
	case MIX_KEEP_ATOP:
		fs = 255 - ab;
		fb = as;
		break;
	case MIX_XOR:
		fs = 255 - ab;
		fb = 255 - as;
		break;
	case MIX_LIGHTER:
		fb = 255;
		break;
	case MIX_COPY:
		return s;
	default: {
		float cs, cb, a = (float)as / 255, z = (float)ab / 255, all = a
		    + z - a * z, v;

		if (as == 0 || ab == 0)
			return over(b, s, 255);
		for (k = 0; k < 24; k += 8) {
			cs = (float)(s >> k & 255) / (float)as;
			cb = (float)(b >> k & 255) / (float)ab;
			v = (1 - z) * a * cs + (1 - a) * z * cb + a * z *
			    mixed(how, fminf(cb, 1), fminf(cs, 1));
			r |= (uint32_t)(fminf(fmaxf(v, 0), all) * 255 + 0.5f)
			    << k;
		}
		return r | (uint32_t)(all * 255 + 0.5f) << 24;
	}
	}
	x = fade(s, fs);
	y = fade(b, fb);
	for (k = 0; k < 32; k += 8) {
		uint32_t v = (x >> k & 255) + (y >> k & 255);

		r |= (v > 255 ? 255 : v) << k;
	}
	return r;
}

/* A part of the canvas that something was drawn into first */
struct sheet {
	uint32_t *px;
	int x, y, w, h;
};

static void
lay(struct canvas *c, const struct sheet *l)
{
	const struct state *s = now(c);
	enum mix how = (enum mix)(int)s->v[N_MIX];
	bool all = how == MIX_IN || how == MIX_OUT || how == MIX_KEEP_IN ||
	    how == MIX_KEEP_ATOP || how == MIX_COPY;
	int x0 = all || l->x < 0 ? 0 : l->x, y0 = all || l->y < 0 ? 0 : l->y,
	    x1 = all ? c->pic->w : l->x + l->w, y1 = all ? c->pic->h : l->y +
	    l->h, x, y, k;

	x1 = x1 > c->pic->w ? c->pic->w : x1;
	y1 = y1 > c->pic->h ? c->pic->h : y1;
	for (y = y0; y < y1; y++)
		for (x = x0; x < x1; x++) {
			size_t at = (size_t)y * (size_t)c->pic->w + (size_t)x;
			int lx = x - l->x, ly = y - l->y;
			uint32_t p = lx >= 0 && ly >= 0 && lx < l->w && ly <
			    l->h ? l->px[(size_t)ly * (size_t)l->w + (size_t)
			    lx] : 0, was = c->pic->px[at], r = 0;
			unsigned in = s->clip != NULL ? s->clip[at] : 255;

			if (in == 0 || (p == 0 && !all))
				continue;
			p = mix(how, was, p);
			if (in < 255) {
				for (k = 0; k < 32; k += 8)
					r |= ((p >> k & 255) * in + (was >> k &
					    255) * (255 - in) + 127) / 255 << k;
				p = r;
			}
			c->pic->px[at] = p;
		}
}

static void
soften(uint32_t *px, int w, int h, float by)
{
	int r = (int)(by * 0.94f + 0.5f), i, x, y, k, pass, all = r * 2 + 1,
	    longest = w > h ? w : h;
	uint32_t *row = xmalloc(sizeof(*row) * (size_t)longest);

	/* It's of one color, so only how much is there has to be looked at. */
	for (pass = 0; pass < 6 && r > 0; pass++) {
		bool down = pass >= 3;
		int lines = down ? w : h, len = down ? h : w, step = down ? w :
		    1;

		for (y = 0; y < lines; y++) {
			uint32_t *p = px + (size_t)y * (size_t)(down ? 1 : w);
			unsigned sum = 0;

			for (x = 0; x < len; x++)
				row[x] = p[(size_t)x * (size_t)step] >> 24;
			for (x = 0; x < r && x < len; x++)
				sum += row[x];
			for (x = 0; x < len; x++) {
				sum += x + r < len ? row[x + r] : 0;
				sum -= x - r - 1 >= 0 ? row[x - r - 1] : 0;
				p[(size_t)x * (size_t)step] = sum / (unsigned)
				    all << 24;
			}
		}
	}
	(void)i;
	(void)k;
	free(row);
}

/* A whole picture that isn't turned nor anything else: most are like that, and
 * games draw many. False if it isn't one. */
static bool
put_upright(struct canvas *c, const struct shape *in, const struct paint *p,
    const float *back, float alpha)
{
	const struct state *s = now(c);
	float x0, y0, x1, y1, step;
	int n = in->n, i, k, x, y, ax, ay, bx, by, many;
	struct column {
		int at[8];		/* where to look */
		unsigned part;		/* of the second one, of 256 */
		float cover;
	} *col, row;
	uint32_t *got;

	if (n == 5 && in->p[4].x == in->p[0].x && in->p[4].y == in->p[0].y)
		n = 4;
	if (!p->clamp || n != 4 || back[1] != 0 || back[2] != 0 || in->p[0].y !=
	    in->p[1].y || in->p[1].x != in->p[2].x || in->p[2].y != in->p[3].y
	    || in->p[3].x != in->p[0].x)
		return false;
	x0 = fminf(in->p[0].x, in->p[2].x);
	x1 = fmaxf(in->p[0].x, in->p[2].x);
	y0 = fminf(in->p[0].y, in->p[2].y);
	y1 = fmaxf(in->p[0].y, in->p[2].y);
	ax = (int)floorf(fmaxf(x0, 0));
	ay = (int)floorf(fmaxf(y0, 0));
	bx = (int)ceilf(fminf(x1, (float)c->pic->w));
	by = (int)ceilf(fminf(y1, (float)c->pic->h));
	step = fmaxf(fabsf(back[0]), fabsf(back[3]));
	if (!(x1 > x0) || !(y1 > y0) || bx <= ax || by <= ay)
		return true;
	many = p->smooth ? (int)fminf(ceilf(step - 0.5f), 8) : 0;
#define LOOK(to, v, by, size) do { \
		float at_ = (v); \
		\
		if (many > 1) \
			for (k = 0; k < many; k++) \
				(to).at[k] = (int)floorf(at_ + (by) * (((float) \
				    k + 0.5f) / (float)many - 0.5f)); \
		else { \
			if (p->smooth) \
				at_ -= 0.5f; \
			(to).at[0] = (int)floorf(at_); \
			(to).at[1] = (to).at[0] + 1; \
			(to).part = p->smooth ? (unsigned)((at_ - floorf(at_)) \
			    * 256 + 0.5f) : 0; \
		} \
		for (k = 0; k < (many > 1 ? many : 2); k++) \
			(to).at[k] = (to).at[k] < 0 ? 0 : (to).at[k] >= (size) ? \
			    (size) - 1 : (to).at[k]; \
	} while (0)
	col = xmalloc(sizeof(*col) * (size_t)(bx - ax));
	got = xmalloc(sizeof(*got) * (size_t)(bx - ax));
	for (x = ax; x < bx; x++) {
		LOOK(col[x - ax], ((float)x + 0.5f) * back[0] + back[4],
		    back[0], p->w);
		col[x - ax].cover = fminf(x1, (float)x + 1) - fmaxf(x0,
		    (float)x);
	}
	for (y = ay; y < by; y++) {
		uint32_t *to = c->pic->px + (size_t)y * (size_t)c->pic->w;
		const uint32_t *line[8];
		float high = (fminf(y1, (float)y + 1) - fmaxf(y0, (float)y)) *
		    alpha;

		LOOK(row, ((float)y + 0.5f) * back[3] + back[5], back[3],
		    p->h);
		for (k = 0; k < (many > 1 ? many : 2); k++)
			line[k] = p->px + (size_t)row.at[k] * (size_t)p->w;
		for (x = ax; x < bx; x++) {
			const struct column *l = &col[x - ax];
			uint32_t q;

			if (many > 1) {
				uint32_t rb = 0, ag = 0, all = (uint32_t)(many *
				    many);

				for (i = 0; i < many; i++)
					for (k = 0; k < many; k++) {
						q = line[i][l->at[k]];
						rb += q & 0xff00ff;
						ag += q >> 8 & 0xff00ff;
					}
				q = 0;
				if (ag != 0)
					q = ((rb & 0xffff) + all / 2) / all |
					    ((ag & 0xffff) + all / 2) / all << 8
					    | ((rb >> 16) + all / 2) / all << 16
					    | ((ag >> 16) + all / 2) / all <<
					    24;
			} else if (l->part == 0 && row.part == 0)
				q = line[0][l->at[0]];
			else {
				uint32_t a = line[0][l->at[0]], b = line[0][
				    l->at[1]], d = line[1][l->at[0]], e =
				    line[1][l->at[1]];

				if (a == b && a == d && a == e)
					q = a;
				else {
					unsigned u = l->part, v = row.part;

					for (q = 0, k = 0; k < 32; k += 8)
						q |= (((a >> k & 255) * (256 -
						    u) + (b >> k & 255) * u) *
						    (256 - v) + ((d >> k & 255)
						    * (256 - u) + (e >> k & 255)
						    * u) * v + 32768) >> 16 <<
						    k;
				}
			}
			got[x - ax] = q;
		}
		/* All between the first and the last are covered the same. */
		for (x = ax; x < bx; x++) {
			unsigned cover = (unsigned)(col[x - ax].cover * high *
			    255 + 0.5f);

			if (s->clip != NULL)
				cover = (cover * s->clip[(size_t)y * (size_t)
				    c->pic->w + (size_t)x] + 127) / 255;
			else if (x > ax && x < bx - 1) {
				over_pixels(to + x, got + x - ax, cover, bx -
				    1 - x);
				x = bx - 2;
				continue;
			}
			to[x] = over(to[x], got[x - ax], cover);
		}
	}
#undef LOOK
	free(col);
	free(got);
	return true;
}

/* Everything that's drawn ends here: the shape is where, the paint is what.
 * mask: how much of it, if it's text */
static void
put(struct canvas *c, const struct shape *in, bool evenodd,
    const struct paint *p, const struct sheet *mask)
{
	struct state *s = now(c);
	struct image im = { c->pic->px, c->pic->w, c->pic->h, c->pic->w };
	float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f, back[6], alpha =
	    s->v[N_ALPHA], more, m[6];
	bool shadow = (s->shadow >> 24) != 0 && (s->v[N_BLUR] > 0 ||
	    s->v[N_SHADOW_X] != 0 || s->v[N_SHADOW_Y] != 0);
	struct sheet l;
	int i, x, y;
	size_t n;

	if (!turn_back(s->m, back))
		return;
	if (p->kind == PAINT_PICTURE) {
		float own[6];

		if (!turn_back(p->m, own))
			return;
		turn_by(own, back, back);
	}
	if (mask == NULL && !shadow && s->clip == NULL && s->v[N_MIX] ==
	    MIX_OVER && (p->kind == PAINT_COLOR || p->kind == PAINT_LINEAR)) {
		struct fill f = { .color = p->color };

		if (p->kind == PAINT_LINEAR) {
			float dx = p->v[2] - p->v[0], dy = p->v[3] - p->v[1],
			    d = dx * dx + dy * dy;

			if (d == 0)
				return;
			f.steps = p->steps;
			f.ax = (back[0] * dx + back[1] * dy) / d;
			f.ay = (back[2] * dx + back[3] * dy) / d;
			f.a0 = ((back[4] - p->v[0]) * dx + (back[5] - p->v[1]) *
			    dy) / d;
		}
		shape_fill(&im, in, evenodd, &f, alpha);
		return;
	}
	if (p->kind == PAINT_PICTURE && mask == NULL && !shadow && s->v[N_MIX]
	    == MIX_OVER && put_upright(c, in, p, back, alpha))
		return;
	if (p->kind == PAINT_LINEAR && p->v[0] == p->v[2] && p->v[1] ==
	    p->v[3])
		return;
	if (mask != NULL)
		l = *mask;
	else {
		for (i = 0; i < in->n; i++) {
			x0 = fminf(x0, in->p[i].x);
			y0 = fminf(y0, in->p[i].y);
			x1 = fmaxf(x1, in->p[i].x);
			y1 = fmaxf(y1, in->p[i].y);
		}
		/* A shadow can fall into it from outside. */
		more = 1 + (shadow ? s->v[N_BLUR] * 2 + fmaxf(fabsf(
		    s->v[N_SHADOW_X]), fabsf(s->v[N_SHADOW_Y])) : 0);
		more = fminf(more, 4000);
		x0 = fmaxf(floorf(x0) - 1, -more);
		y0 = fmaxf(floorf(y0) - 1, -more);
		x1 = fminf(ceilf(x1) + 1, (float)c->pic->w + more);
		y1 = fminf(ceilf(y1) + 1, (float)c->pic->h + more);
		if (!(x1 > x0) || !(y1 > y0)) {
			l = (struct sheet){ NULL, 0, 0, 0, 0 };
			lay(c, &l);
			return;
		}
		l = (struct sheet){ NULL, (int)x0, (int)y0, (int)(x1 - x0),
		    (int)(y1 - y0) };
	}
	n = (size_t)l.w * (size_t)l.h;
	if (mask == NULL) {
		struct shape own = { 0 };
		struct fill f = { .color = 0xffffffff };

		l.px = xcalloc(n, sizeof(*l.px));
		own.n = own.room = in->n;
		own.p = xmalloc(sizeof(*own.p) * (size_t)(in->n + 1));
		memcpy(own.p, in->p, sizeof(*own.p) * (size_t)in->n);
		shape_turn(&own, (float[]){ 1, 0, 0, 1, (float)-l.x, (float)
		    -l.y });
		im = (struct image){ l.px, l.w, l.h, l.w };
		shape_fill(&im, &own, evenodd, &f, 1);
		shape_free(&own);
	}
	memcpy(m, back, sizeof(m));
	for (y = 0; y < l.h; y++)
		for (x = 0; x < l.w; x++) {
			uint32_t *q = &l.px[(size_t)y * (size_t)l.w + (size_t)
			    x];

			if (*q != 0)
				*q = fade(color_at(p, m, (float)(x + l.x) +
				    0.5f, (float)(y + l.y) + 0.5f), (unsigned)(
				    (float)(*q >> 24) * alpha + 0.5f));
		}
	if (shadow) {
		float by = s->v[N_BLUR] / 2;
		int pad = (int)(by * 3) + 1;
		struct sheet k = { NULL, l.x - pad, l.y - pad, l.w + pad * 2,
		    l.h + pad * 2 };
		uint32_t color = premultiply(s->shadow | 0xff000000);

		pad = pad > 600 ? 600 : pad;
		k = (struct sheet){ xcalloc((size_t)(l.w + pad * 2) * (size_t)(
		    l.h + pad * 2), 4), l.x - pad, l.y - pad, l.w + pad * 2,
		    l.h + pad * 2 };
		for (y = 0; y < l.h; y++)
			for (x = 0; x < l.w; x++)
				k.px[(size_t)(y + pad) * (size_t)k.w + (size_t)(
				    x + pad)] = l.px[(size_t)y * (size_t)l.w +
				    (size_t)x] & 0xff000000;
		soften(k.px, k.w, k.h, fminf(by, 200));
		for (n = 0; n < (size_t)k.w * (size_t)k.h; n++)
			if (k.px[n] != 0)
				k.px[n] = fade(color, (k.px[n] >> 24) *
				    (s->shadow >> 24) / 255);
		k.x += (int)roundf(s->v[N_SHADOW_X]);
		k.y += (int)roundf(s->v[N_SHADOW_Y]);
		lay(c, &k);
		free(k.px);
	}
	lay(c, &l);
	if (mask == NULL)
		free(l.px);
}

/* ---- Paths ---- */

static void
to(struct canvas *c, float *x, float *y)
{
	const float *m = now(c)->m;
	float px = *x;

	*x = m[0] * px + m[2] * *y + m[4];
	*y = m[1] * px + m[3] * *y + m[5];
}

static void
line(struct canvas *c, struct shape *s, float x, float y)
{
	to(c, &x, &y);
	if (s->n == 0)
		shape_move(s, x, y);
	else
		shape_line(s, x, y);
}

static void
move(struct canvas *c, struct shape *s, float x, float y)
{
	to(c, &x, &y);
	shape_move(s, x, y);
}

static void
rect(struct canvas *c, struct shape *s, float x, float y, float w, float h)
{
	move(c, s, x, y);
	line(c, s, x + w, y);
	line(c, s, x + w, y + h);
	line(c, s, x, y + h);
	shape_close(s);
}

static void
ellipse(struct canvas *c, struct shape *s, float x, float y, float rx, float ry,
    float turn, float from, float till, bool back)
{
	const float round = 6.2831853f;
	float by = till - from, co = cosf(turn), si = sinf(turn), k;
	int i, n;

	if (!back)
		by = by >= round ? round : fmodf(fmodf(by, round) + round,
		    round);
	else
		by = -by >= round ? -round : -fmodf(fmodf(-by, round) + round,
		    round);
	if (by == 0 && till != from)
		by = back ? -round : round;
	n = (int)ceilf(fabsf(by) / 0.7854f);
	n = n < 1 ? 1 : n;
	k = 4 / 3.0f * tanf(by / (float)n / 4);
	line(c, s, x + rx * cosf(from) * co - ry * sinf(from) * si, y + rx *
	    cosf(from) * si + ry * sinf(from) * co);
	for (i = 0; i < n; i++) {
		float a = from + by * (float)i / (float)n, b = from + by *
		    (float)(i + 1) / (float)n;
		float p[6] = { cosf(a) - k * sinf(a), sinf(a) + k * cosf(a),
		    cosf(b) + k * sinf(b), sinf(b) - k * cosf(b), cosf(b),
		    sinf(b) };
		int j;

		for (j = 0; j < 6; j += 2) {
			float ex = p[j] * rx, ey = p[j + 1] * ry;

			p[j] = x + ex * co - ey * si;
			p[j + 1] = y + ex * si + ey * co;
			to(c, &p[j], &p[j + 1]);
		}
		shape_cubic(s, p[0], p[1], p[2], p[3], p[4], p[5]);
	}
}

static void
arc_to(struct canvas *c, struct shape *s, float x1, float y1, float x2,
    float y2, float r)
{
	float back[6], x0, y0, ax, ay, bx, by, la, lb, angle, d, side, a, b;

	if (!turn_back(now(c)->m, back))
		return;
	if (s->n == 0)
		move(c, s, x1, y1);
	x0 = back[0] * s->x + back[2] * s->y + back[4];
	y0 = back[1] * s->x + back[3] * s->y + back[5];
	ax = x0 - x1;
	ay = y0 - y1;
	bx = x2 - x1;
	by = y2 - y1;
	la = hypotf(ax, ay);
	lb = hypotf(bx, by);
	side = ax * by - ay * bx;
	if (la == 0 || lb == 0 || r == 0 || fabsf(side) < 1e-6f * la * lb) {
		line(c, s, x1, y1);
		return;
	}
	ax /= la;
	ay /= la;
	bx /= lb;
	by /= lb;
	angle = acosf(fminf(fmaxf(ax * bx + ay * by, -1), 1));
	d = r / tanf(angle / 2);
	/* The middle of the circle is where both sides are r away. */
	x0 = x1 + ax * d + (side > 0 ? -ay : ay) * r;
	y0 = y1 + ay * d + (side > 0 ? ax : -ax) * r;
	a = atan2f(y1 + ay * d - y0, x1 + ax * d - x0);
	b = atan2f(y1 + by * d - y0, x1 + bx * d - x0);
	ellipse(c, s, x0, y0, r, r, 0, a, b, side > 0);
}

static void
round_rect(struct canvas *c, struct shape *s, const float *v)
{
	float x = v[0], y = v[1], w = v[2], h = v[3], r[4], k = 1;
	const float q = 1.5707963f;
	int i;

	for (i = 0; i < 4; i++)
		r[i] = fmaxf(v[4 + i], 0);
	if (w < 0) {
		x += w;
		w = -w;
	}
	if (h < 0) {
		y += h;
		h = -h;
	}
	for (i = 0; i < 4; i++) {
		float all = r[i] + r[(i + 1) % 4], most = i % 2 == 0 ? w : h;

		if (all > most && all > 0)
			k = fminf(k, most / all);
	}
	for (i = 0; i < 4; i++)
		r[i] *= k;
	move(c, s, x + r[0], y);
	line(c, s, x + w - r[1], y);
	if (r[1] > 0)
		ellipse(c, s, x + w - r[1], y + r[1], r[1], r[1], 0, -q, 0,
		    false);
	line(c, s, x + w, y + h - r[2]);
	if (r[2] > 0)
		ellipse(c, s, x + w - r[2], y + h - r[2], r[2], r[2], 0, 0, q,
		    false);
	line(c, s, x + r[3], y + h);
	if (r[3] > 0)
		ellipse(c, s, x + r[3], y + h - r[3], r[3], r[3], 0, q, 2 * q,
		    false);
	line(c, s, x, y + r[0]);
	if (r[0] > 0)
		ellipse(c, s, x + r[0], y + r[0], r[0], r[0], 0, 2 * q, 3 * q,
		    false);
	shape_close(s);
}

static void
dashes(const struct shape *in, const struct state *s, struct shape *out)
{
	float all = 0, at, left;
	int i, k = 0, first;
	bool on;

	for (i = 0; i < s->ndash; i++)
		all += s->dash[i];
	at = fmodf(s->v[N_DASH_AT], all);
	at += at < 0 ? all : 0;
	for (k = 0; at >= s->dash[k] && at > 0; k = (k + 1) % s->ndash)
		at -= s->dash[k];
	first = k;
	left = s->dash[k] - at;
	on = k % 2 == 0;
	for (i = 0; i < in->n; i++) {
		const struct corner *b = &in->p[i], *a = b - 1;
		float len, done = 0, whole = s->dash[first] - at;

		if (b->up) {
			k = first;
			left = whole;
			on = k % 2 == 0;
			if (on)
				shape_move(out, b->x, b->y);
			continue;
		}
		len = hypotf(b->x - a->x, b->y - a->y);
		while (len - done > left && out->n < 200000) {
			float t = (done += left) / len, x = a->x + (b->x - a->x)
			    * t, y = a->y + (b->y - a->y) * t;

			if (on)
				shape_line(out, x, y);
			else
				shape_move(out, x, y);
			on = !on;
			k = (k + 1) % s->ndash;
			left = s->dash[k];
		}
		left -= len - done;
		if (on)
			shape_line(out, b->x, b->y);
	}
}

/* The line around a path, as a shape */
static bool
outline(struct canvas *c, const struct shape *in, struct shape *out)
{
	const struct state *s = now(c);
	struct shape own = { 0 }, cut = { 0 };
	float back[6];
	int i;

	if (!turn_back(s->m, back) || in->n == 0 || !(s->v[N_WIDTH] > 0))
		return false;
	own.n = own.room = in->n;
	own.p = xmalloc(sizeof(*own.p) * (size_t)in->n);
	memcpy(own.p, in->p, sizeof(*own.p) * (size_t)in->n);
	shape_turn(&own, back);
	/* Turning there and back makes ends that met miss each other. */
	for (i = 0; i < own.n; i++) {
		int k;

		if (!own.p[i].up)
			continue;
		for (k = i; k + 1 < own.n && !own.p[k + 1].up; k++)
			;
		if (in->p[k].x == in->p[i].x && in->p[k].y == in->p[i].y) {
			own.p[k].x = own.p[i].x;
			own.p[k].y = own.p[i].y;
		}
	}
	if (s->ndash > 0) {
		dashes(&own, s, &cut);
		shape_free(&own);
		own = cut;
	}
	shape_stroke(&own, out, s->v[N_WIDTH], s->v[N_CAP] == 1, s->v[N_CAP] ==
	    2, s->v[N_JOIN] == 1);
	shape_turn(out, s->m);
	shape_free(&own);
	return true;
}

static bool
holds(const struct shape *s, float x, float y, bool evenodd)
{
	int i, from = 0, wind = 0;

	for (i = 0; i <= s->n; i++) {
		struct corner a, b;

		if (i == s->n || s->p[i].up) {
			if (i == 0)
				continue;
			a = s->p[i - 1];
			b = s->p[from];
			from = i;
		} else {
			a = s->p[i - 1];
			b = s->p[i];
		}
		if ((a.y <= y) == (b.y <= y) || x >= a.x + (y - a.y) / (b.y -
		    a.y) * (b.x - a.x))
			continue;
		wind += evenodd || b.y > a.y ? 1 : -1;
	}
	return evenodd ? wind & 1 : wind != 0;
}

static void
clip(struct canvas *c, const struct shape *in, bool evenodd)
{
	struct state *s = now(c);
	size_t n = (size_t)c->pic->w * (size_t)c->pic->h, i;
	uint32_t *px = xcalloc(n + 1, 4);
	struct image im = { px, c->pic->w, c->pic->h, c->pic->w };
	struct fill f = { .color = 0xffffffff };
	uint8_t *all = xcalloc(n + 1, 1);
	float top = (float)c->pic->h, bottom = 0;
	int k;

	shape_fill(&im, in, evenodd, &f, 1);
	/* Only the rows it's in */
	for (k = 0; k < in->n; k++) {
		top = fminf(top, in->p[k].y);
		bottom = fmaxf(bottom, in->p[k].y);
	}
	i = (size_t)fmaxf(floorf(top), 0) * (size_t)c->pic->w;
	n = (size_t)fminf(ceilf(bottom), (float)c->pic->h) *
	    (size_t)c->pic->w;
	for (; i < n; i++)
		all[i] = (uint8_t)((px[i] >> 24) * (s->clip != NULL ? s->clip[
		    i] : 255) / 255);
	free(px);
	clip_drop(s);
	s->clip = all;
	s->clip_uses = xcalloc(1, sizeof(*s->clip_uses));
	*s->clip_uses = 1;
}

/* ---- For scripts ---- */

static struct canvas *
canvas_of(js *J, jsv v)
{
	struct world *w = world_of(J);
	int i = (int)js_to_num(J, v);

	if (i < 0 || i >= w->ncanvas)
		js_type_error(J, "It isn't a canvas.");
	return w->canvas[i];
}

static void
drawn(js *J, struct canvas *c)
{
	struct world *w = world_of(J);

	c->pic->scaled_w = 0;
	if (dom_connected(w, c->node))
		w->p->need_draw = true;
}

/* canvas(element): its number */
FN(fn_canvas)
{
	struct world *w = world_of(J);
	struct node *e = dom_node(J, ARG(0));
	struct canvas *c;
	int i;

	(void)self;
	if (e == NULL)
		return js_num(-1);
	for (i = 0; i < w->ncanvas; i++)
		if (w->canvas[i]->node == e)
			return js_num(i);
	w->canvas = xrealloc(w->canvas, sizeof(*w->canvas) * (size_t)(
	    w->ncanvas + 1));
	c = xcalloc(1, sizeof(*c));
	c->node = e;
	canvas_reset(c);
	w->canvas[w->ncanvas] = c;
	return js_num(w->ncanvas++);
}

/* draw(number, what, numbers...) */
FN(fn_draw)
{
	struct canvas *c = canvas_of(J, ARG(0));
	enum op op = (enum op)(int)js_to_num(J, ARG(1));
	struct state *s;
	struct shape own = { 0 }, line_of = { 0 };
	float v[DASHES] = { 0 };
	jsv r = JS_UNDEF;
	int i, k = n - 2;

	(void)self;
	for (i = 0; i < k && i < COUNT(v); i++) {
		double d = js_to_num(J, a[i + 2]);

		/* It does nothing then. */
		if (!isfinite(d))
			return op == DO_IN_PATH || op == DO_IN_STROKE ?
			    JS_FALSE : JS_UNDEF;
		v[i] = (float)d;
	}
	s = now(c);
	if (c->pic == NULL)
		return JS_UNDEF;
	switch (op) {
	case DO_SAVE:
		save(c);
		break;
	case DO_RESTORE:
		if (c->n > 1)
			state_drop(&c->st[--c->n]);
		break;
	case DO_SET_TURN:
		memcpy(s->m, v, sizeof(s->m));
		break;
	case DO_TURN:
		turn_by(s->m, v, s->m);
		break;
	case DO_RESET:
		canvas_reset(c);
		drawn(J, c);
		break;
	case DO_BEGIN:
		c->path.n = 0;
		break;
	case DO_CLOSE:
		shape_close(&c->path);
		break;
	case DO_MOVE:
		move(c, &c->path, v[0], v[1]);
		break;
	case DO_LINE:
		line(c, &c->path, v[0], v[1]);
		break;
	case DO_QUAD:
	case DO_CUBIC:
		if (c->path.n == 0)
			move(c, &c->path, v[0], v[1]);
		to(c, &v[0], &v[1]);
		to(c, &v[2], &v[3]);
		to(c, &v[4], &v[5]);
		if (op == DO_QUAD)
			shape_quad(&c->path, v[0], v[1], v[2], v[3]);
		else
			shape_cubic(&c->path, v[0], v[1], v[2], v[3], v[4],
			    v[5]);
		break;
	case DO_ARC:
		ellipse(c, &c->path, v[0], v[1], v[2], v[2], 0, v[3], v[4],
		    v[5] != 0);
		break;
	case DO_ELLIPSE:
		ellipse(c, &c->path, v[0], v[1], v[2], v[3], v[4], v[5], v[6],
		    v[7] != 0);
		break;
	case DO_ARC_TO:
		arc_to(c, &c->path, v[0], v[1], v[2], v[3], v[4]);
		break;
	case DO_RECT:
		rect(c, &c->path, v[0], v[1], v[2], v[3]);
		break;
	case DO_ROUND_RECT:
		round_rect(c, &c->path, v);
		break;
	case DO_FILL:
		put(c, &c->path, v[0] != 0, &s->fill, NULL);
		drawn(J, c);
		break;
	case DO_STROKE:
		if (outline(c, &c->path, &line_of))
			put(c, &line_of, false, &s->stroke, NULL);
		drawn(J, c);
		break;
	case DO_CLIP:
		clip(c, &c->path, v[0] != 0);
		break;
	case DO_FILL_RECT:
		rect(c, &own, v[0], v[1], v[2], v[3]);
		put(c, &own, false, &s->fill, NULL);
		drawn(J, c);
		break;
	case DO_STROKE_RECT:
		rect(c, &own, v[0], v[1], v[2], v[3]);
		if (outline(c, &own, &line_of))
			put(c, &line_of, false, &s->stroke, NULL);
		drawn(J, c);
		break;
	case DO_CLEAR_RECT: {
		struct paint black = { .color = 0xff000000 };
		float was = s->v[N_MIX], alpha = s->v[N_ALPHA];
		uint32_t shadow = s->shadow;

		if (s->clip == NULL && s->m[1] == 0 && s->m[2] == 0 && v[0] *
		    s->m[0] + s->m[4] <= 0 && v[1] * s->m[3] + s->m[5] <= 0 &&
		    (v[0] + v[2]) * s->m[0] + s->m[4] >= (float)c->pic->w &&
		    (v[1] + v[3]) * s->m[3] + s->m[5] >= (float)c->pic->h) {
			memset(c->pic->px, 0, (size_t)c->pic->w * (size_t)
			    c->pic->h * 4);
			drawn(J, c);
			break;
		}
		rect(c, &own, v[0], v[1], v[2], v[3]);
		s->v[N_MIX] = MIX_KEEP_OUT;
		s->v[N_ALPHA] = 1;
		s->shadow = 0;
		put(c, &own, false, &black, NULL);
		s->v[N_MIX] = was;
		s->v[N_ALPHA] = alpha;
		s->shadow = shadow;
		drawn(J, c);
		break;
	}
	case DO_IN_PATH:
		r = js_bool(holds(&c->path, v[0], v[1], v[2] != 0));
		break;
	case DO_IN_STROKE:
		r = js_bool(outline(c, &c->path, &line_of) && holds(&line_of,
		    v[0], v[1], false));
		break;
	case DO_SET:
		i = (int)v[0];
		if (i >= 0 && i < N_ALL)
			s->v[i] = v[1];
		break;
	case DO_DASH: {
		float all = 0;

		k = k > DASHES ? DASHES : k;
		for (i = 0; i < k; i++)
			all += s->dash[i] = v[i];
		s->ndash = all > 0 ? k : 0;
		break;
	}
	case DO_PUT_AWAY:
		shape_free(&c->away);
		c->away = c->path;
		memset(&c->path, 0, sizeof(c->path));
		break;
	case DO_TAKE_BACK:
		shape_free(&c->path);
		c->path = c->away;
		memset(&c->away, 0, sizeof(c->away));
		break;
	}
	shape_free(&own);
	shape_free(&line_of);
	return r;
}

/* paint(number, 'f' 's' or 'h', color): what it's called now, or null */
FN(fn_paint)
{
	struct canvas *c = canvas_of(J, ARG(0));
	const char *what = js_utf8(J, js_to_str(J, ARG(1)), NULL);
	size_t len;
	const char *v = js_utf8(J, js_to_str(J, ARG(2)), &len);
	static const struct style none = { .color = 0xff000000 };
	struct state *s = now(c);
	uint32_t color;
	char out[60];

	(void)self;
	while (len > 0 && is_space(*v))
		v++, len--;
	while (len > 0 && is_space(v[len - 1]))
		len--;
	if (len == 0 || !css_color(&none, (struct span){ v, len }, &color))
		return JS_NULL;
	if (color == COLOR_CURRENT)
		color = 0xff000000;
	if (*what == 'h')
		s->shadow = color;
	else {
		struct paint *p = *what == 'f' ? &s->fill : &s->stroke;

		paint_drop(p);
		p->color = color;
	}
	if (color >> 24 == 255)
		snprintf(out, sizeof(out), "#%06x", color & 0xffffff);
	else {
		struct buf b = { 0 };

		color_say(&b, &none, color);
		return js_text_buf(J, &b);
	}
	return js_text(J, out);
}

/* blend(number, 'f' or 's', kind, [numbers], [at, color, ...]) */
FN(fn_blend)
{
	struct canvas *c = canvas_of(J, ARG(0));
	const char *what = js_utf8(J, js_to_str(J, ARG(1)), NULL);
	int kind = (int)js_to_num(J, ARG(2)), i, k, j = 0;
	struct js_arr *v = js_list(J, ARG(3)), *stops = js_list(J, ARG(4));
	static const struct style none = { .color = 0xff000000 };
	struct paint p = { 0 }, *to_be;
	float at[256];
	uint32_t color[256];
	int nstops = 0;

	(void)self;
	p.kind = kind == 0 ? PAINT_LINEAR : kind == 1 ? PAINT_RADIAL :
	    PAINT_CONIC;
	for (i = 0; i < 6 && (uint32_t)i < v->n; i++)
		p.v[i] = (float)js_to_num(J, v->v[i]);
	for (i = 0; (uint32_t)i + 1 < stops->n && nstops < 256; i += 2) {
		size_t len;
		const char *text = js_utf8(J, js_to_str(J, stops->v[i + 1]),
		    &len);

		at[nstops] = (float)js_to_num(J, stops->v[i]);
		if (css_color(&none, (struct span){ text, len },
		    &color[nstops])) {
			color[nstops] = color[nstops] == COLOR_CURRENT ?
			    0xff000000 : premultiply(color[nstops]);
			nstops++;
		}
	}
	paint_ready(&p);
	p.steps = xcalloc(256, sizeof(*p.steps));
	for (i = 0; i < 256 && nstops > 0; i++) {
		float x = (float)i / 255, t;
		int q;

		while (j < nstops - 1 && at[j + 1] <= x)
			j++;
		q = j + 1 < nstops ? j + 1 : j;
		t = x <= at[j] || at[q] <= at[j] ? 0 : (x - at[j]) / (at[q] -
		    at[j]);
		for (k = 0; k < 32; k += 8)
			p.steps[i] |= (uint32_t)((float)(color[j] >> k & 255) *
			    (1 - t) + (float)(color[q] >> k & 255) * t + 0.5f)
			    << k;
	}
	to_be = *what == 'f' ? &now(c)->fill : &now(c)->stroke;
	paint_drop(to_be);
	*to_be = p;
	return JS_UNDEF;
}

/* The pixels of an <img> or a canvas, for w x h of them. False: there are
 * none. */
static bool
source(js *J, struct canvas *c, jsv from, int want_w, int want_h,
    struct paint *p)
{
	struct world *w = world_of(J);
	struct node *e = dom_node(J, from);
	struct picture *pic;
	const uint32_t *px;
	int i;

	if (e == NULL)
		js_type_error(J, "It can't be drawn: it isn't a picture.");
	pic = e->pic;
	if (e->tag == TAG_canvas) {
		for (i = 0; i < w->ncanvas; i++)
			if (w->canvas[i]->node == e)
				c->foreign = c->foreign || w->canvas[i]->
				    foreign;
	} else {
		const struct entry *x = page_picture(w->p, e);

		if (pic == NULL && x != NULL)
			pic = x->pic;
		if (e->pic_url != NULL && !starts(e->pic_url, "data:") &&
		    !starts(e->pic_url, "blob:") && !(url_same_origin(e->pic_url,
		    page_from(w->p)) && (x == NULL || x->base == NULL ||
		    url_same_origin(x->base, page_from(w->p)))))
			c->foreign = true;
	}
	if (pic == NULL || pic->w <= 0 || pic->h <= 0)
		return false;
	p->w = pic->w;
	p->h = pic->h;
	if (pic->svg != NULL) {
		p->w = want_w > 0 ? want_w : pic->w;
		p->h = want_h > 0 ? want_h : pic->h;
	}
	px = picture_at(pic, 0, p->w, p->h, 0xff000000);
	if (px == NULL)
		return false;
	p->px = (uint32_t *)px;
	return true;
}

/* pattern(number, 'f' or 's', source, across, down, [matrix]) */
FN(fn_pattern)
{
	struct canvas *c = canvas_of(J, ARG(0));
	const char *what = js_utf8(J, js_to_str(J, ARG(1)), NULL);
	struct paint p = { .kind = PAINT_PICTURE }, *to_be;
	struct js_arr *m = js_list(J, ARG(5));
	uint32_t *px;
	int i;

	(void)self;
	for (i = 0; i < 6; i++)
		p.m[i] = (uint32_t)i < m->n ? (float)js_to_num(J, m->v[i]) :
		    i == 0 || i == 3;
	if (!source(J, c, ARG(2), 0, 0, &p)) {
		p.kind = PAINT_COLOR;
		p.px = NULL;
	} else {
		size_t size = (size_t)p.w * (size_t)p.h * 4;

		px = xmalloc(size);
		memcpy(px, p.px, size);
		p.px = px;
		paint_ready(&p);
	}
	p.across = js_truth(J, ARG(3));
	p.down = js_truth(J, ARG(4));
	p.smooth = now(c)->v[N_SMOOTH] != 0;
	to_be = *what == 'f' ? &now(c)->fill : &now(c)->stroke;
	paint_drop(to_be);
	*to_be = p;
	return JS_UNDEF;
}

/* image(number, source, sx, sy, sw, sh, dx, dy, dw, dh); sw < 0: all of it */
FN(fn_image)
{
	struct canvas *c = canvas_of(J, ARG(0));
	struct state *s = now(c);
	struct paint p = { .kind = PAINT_PICTURE, .clamp = true };
	struct shape own = { 0 };
	float v[8], kx, ky;
	uint32_t *copy = NULL;
	struct node *e = dom_node(J, ARG(1));
	int i, w, h;

	(void)self;
	for (i = 0; i < 8; i++) {
		double d = js_to_num(J, ARG(i + 2));

		if (!isfinite(d))
			return JS_UNDEF;
		v[i] = (float)d;
	}
	if (c->pic == NULL)
		return JS_UNDEF;
	kx = hypotf(s->m[0], s->m[1]);
	ky = hypotf(s->m[2], s->m[3]);
	w = e != NULL && e->pic != NULL ? e->pic->w : 0;
	h = e != NULL && e->pic != NULL ? e->pic->h : 0;
	/* An SVG is drawn as large as it's needed. */
	if (!source(J, c, ARG(1), v[2] < 0 ? (int)fminf(fabsf(v[6]) * kx + 0.5f,
	    4000) : 0, v[2] < 0 ? (int)fminf(fabsf(v[7]) * ky + 0.5f, 4000) :
	    0, &p))
		return JS_UNDEF;
	w = w > 0 ? w : p.w;
	h = h > 0 ? h : p.h;
	if (v[2] < 0) {
		v[0] = v[1] = 0;
		v[2] = (float)w;
		v[3] = (float)h;
	}
	if (v[2] == 0 || v[3] == 0 || v[6] == 0 || v[7] == 0)
		return JS_UNDEF;
	/* Only a part: cut it out, so that nothing of the rest comes in. */
	if (p.w == w && p.h == h && (v[0] > 0 || v[1] > 0 || v[0] + v[2] <
	    (float)w || v[1] + v[3] < (float)h)) {
		int x0 = (int)fmaxf(floorf(v[0]), 0), y0 = (int)fmaxf(floorf(
		    v[1]), 0), x1 = (int)fminf(ceilf(v[0] + v[2]), (float)w),
		    y1 = (int)fminf(ceilf(v[1] + v[3]), (float)h), y;

		if (x1 <= x0 || y1 <= y0)
			return JS_UNDEF;
		copy = xmalloc((size_t)(x1 - x0) * (size_t)(y1 - y0) * 4);
		for (y = y0; y < y1; y++)
			memcpy(copy + (size_t)(y - y0) * (size_t)(x1 - x0), p.px
			    + (size_t)y * (size_t)p.w + (size_t)x0, (size_t)(x1
			    - x0) * 4);
		p.px = copy;
		p.w = x1 - x0;
		p.h = y1 - y0;
		v[0] -= (float)x0;
		v[1] -= (float)y0;
	} else if (e == c->node) {
		copy = xmalloc((size_t)p.w * (size_t)p.h * 4);
		memcpy(copy, p.px, (size_t)p.w * (size_t)p.h * 4);
		p.px = copy;
	}
	if (p.w != w && copy == NULL) {		/* an SVG at its new size */
		v[2] = (float)p.w;
		v[3] = (float)p.h;
	}
	p.smooth = s->v[N_SMOOTH] != 0;
	p.m[0] = v[6] / v[2];
	p.m[3] = v[7] / v[3];
	p.m[4] = v[4] - v[0] * p.m[0];
	p.m[5] = v[5] - v[1] * p.m[3];
	rect(c, &own, v[4], v[5], v[6], v[7]);
	put(c, &own, false, &p, NULL);
	shape_free(&own);
	free(copy);
	drawn(J, c);
	return JS_UNDEF;
}

/* font(number, text): is it one? */
FN(fn_font)
{
	struct canvas *c = canvas_of(J, ARG(0));

	(void)self;
	return js_bool(css_font(js_utf8(J, js_to_str(J, ARG(1)), NULL),
	    now(c)->font));
}

/* The way it's drawn: from the middle, on top of the line, and so on */
static void
text_place(const struct state *s, float wide, float *x, float *y)
{
	float size = s->font->font_size;

	switch ((int)s->v[N_ALIGN]) {
	case 1: case 4:		/* end, right */
		*x -= wide;
		break;
	case 2:
		*x -= wide / 2;
		break;
	}
	switch ((int)s->v[N_BASE]) {
	case 1:			/* top */
		*y += size * 0.9f;
		break;
	case 2:			/* hanging */
		*y += size * 0.75f;
		break;
	case 3:			/* middle */
		*y += size * 0.34f;
		break;
	case 4: case 5:
		*y -= size * 0.21f;
		break;
	}
}

/* text(number, text, x, y, most or -1, stroke) */
FN(fn_text)
{
	struct canvas *c = canvas_of(J, ARG(0));
	struct state *s = now(c);
	size_t len;
	const char *t = js_utf8(J, js_to_str(J, ARG(1)), &len);
	double dx = js_to_num(J, ARG(2)), dy = js_to_num(J, ARG(3)), most =
	    js_to_num(J, ARG(4));
	bool stroke = js_truth(J, ARG(5));
	float x = (float)dx, y = (float)dy, wide, by, m[6], back[6], pad, r;
	struct style st = *s->font;
	struct sheet mask;
	struct image im;
	bool upright = s->m[1] == 0 && s->m[2] == 0 && s->m[0] > 0 &&
	    fabsf(s->m[0] - s->m[3]) < 1e-4f;
	float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
	uint32_t *px;
	int i, w, h, ix, iy;
	size_t k, all;

	(void)self;
	if (!isfinite(dx) || !isfinite(dy) || len == 0 || len > 100000 ||
	    c->pic == NULL || (most == 0))
		return JS_UNDEF;
	by = sqrtf(fabsf(s->m[0] * s->m[3] - s->m[1] * s->m[2]));
	if (!(by > 1e-4f) || !(s->font->font_size * by < 3000))
		return JS_UNDEF;
	wide = font_width(t, (int)len, &st);
	r = stroke ? s->v[N_WIDTH] / 2 : 0;
	memcpy(m, s->m, sizeof(m));
	if (most > 0 && (double)wide > most) {	/* pressed together */
		text_place(s, (float)most, &x, &y);
		turn_by(m, (float[]){ (float)most / wide, 0, 0, 1, x, y }, m);
		upright = false;
	} else {
		text_place(s, wide, &x, &y);
		turn_by(m, (float[]){ 1, 0, 0, 1, x, y }, m);
	}
	/* Now it's at 0, 0 and m says where that is. */
	st.font_size *= by;
	st.letter.px *= by;
	wide = font_width(t, (int)len, &st);
	pad = st.font_size * 0.3f + r * by + 2;
	w = (int)fminf(wide + pad * 2, 8000);
	h = (int)fminf(st.font_size * 1.6f + pad * 2, 8000);
	turn_by(m, (float[]){ 1 / by, 0, 0, 1 / by, 0, 0 }, m);
	/* From the picture of the text to the canvas */
	if (upright) {
		ix = (int)floorf(m[4] - pad);
		iy = (int)floorf(m[5] - st.font_size * 1.1f - pad);
		x = m[4] - (float)ix;
		y = m[5] - (float)iy;
	} else {
		ix = iy = 0;
		x = pad;
		y = st.font_size * 1.1f + pad;
		turn_by(m, (float[]){ 1, 0, 0, 1, -x, -y }, m);
	}
	all = (size_t)w * (size_t)h;
	px = xmalloc(all * 4);
	for (k = 0; k < all; k++)
		px[k] = 0xff000000;
	im = (struct image){ px, w, h, w };
	if (!stroke)
		font_draw(&im, x, y, t, (int)len, &st, 0xffffffff);
	else
		for (i = 0; i < 12; i++)
			font_draw(&im, x + r * by * cosf((float)i * 0.5236f), y
			    + r * by * sinf((float)i * 0.5236f), t, (int)len,
			    &st, 0xffffffff);
	for (k = 0; k < all; k++)
		px[k] = (px[k] & 255) * 0x01010101u;
	mask = (struct sheet){ px, ix, iy, w, h };
	if (!upright) {
		struct paint p = { .kind = PAINT_PICTURE, .px = px, .w = w,
		    .h = h, .smooth = true };

		for (i = 0; i < 4; i++) {
			float cx = i & 1 ? (float)w : 0, cy = i & 2 ? (float)h :
			    0, qx = m[0] * cx + m[2] * cy + m[4], qy = m[1] * cx
			    + m[3] * cy + m[5];

			x0 = fminf(x0, qx);
			y0 = fminf(y0, qy);
			x1 = fmaxf(x1, qx);
			y1 = fmaxf(y1, qy);
		}
		x0 = fmaxf(floorf(x0), -500);
		y0 = fmaxf(floorf(y0), -500);
		x1 = fminf(ceilf(x1), (float)c->pic->w + 500);
		y1 = fminf(ceilf(y1), (float)c->pic->h + 500);
		if (!turn_back(m, back) || !(x1 > x0) || !(y1 > y0)) {
			free(px);
			return JS_UNDEF;
		}
		mask = (struct sheet){ NULL, (int)x0, (int)y0, (int)(x1 - x0),
		    (int)(y1 - y0) };
		mask.px = xmalloc((size_t)mask.w * (size_t)mask.h * 4);
		for (iy = 0; iy < mask.h; iy++)
			for (ix = 0; ix < mask.w; ix++)
				mask.px[(size_t)iy * (size_t)mask.w + (size_t)
				    ix] = color_at(&p, back, (float)(ix +
				    mask.x) + 0.5f, (float)(iy + mask.y) +
				    0.5f);
		free(px);
	}
	put(c, NULL, false, stroke ? &s->stroke : &s->fill, &mask);
	free(mask.px);
	drawn(J, c);
	return JS_UNDEF;
}

/* measure(number, text): how wide; the size of the letters; where x is */
FN(fn_measure)
{
	struct canvas *c = canvas_of(J, ARG(0));
	struct state *s = now(c);
	size_t len;
	const char *t = js_utf8(J, js_to_str(J, ARG(1)), &len);
	struct js_arr *r = js_arr_new(J, 4);
	float x = 0, y = 0, wide = font_width(t, (int)(len > 100000 ? 100000 :
	    len), s->font);

	(void)self;
	text_place(s, wide, &x, &y);
	js_push(J, r, js_num((double)wide));
	js_push(J, r, js_num((double)s->font->font_size));
	js_push(J, r, js_num((double)x));
	js_push(J, r, js_num((double)y));
	return js_from_obj(r);
}

/* look(number, x, y, w, h): the pixels, or null if it's not allowed */
FN(fn_look)
{
	struct canvas *c = canvas_of(J, ARG(0));
	int v[4], i, x, y;
	struct js_bytes *b;

	(void)self;
	for (i = 0; i < 4; i++)
		v[i] = js_to_i32(J, ARG(i + 1));
	if (c->foreign)
		return JS_NULL;
	if (v[2] <= 0 || v[3] <= 0 || (int64_t)v[2] * v[3] * 4 > MOST)
		js_fail(J, P_RANGE_ERROR, "It's too large.");
	b = js_buffer(J, (size_t)v[2] * (size_t)v[3] * 4);
	for (y = 0; y < v[3]; y++)
		for (x = 0; x < v[2]; x++) {
			int64_t px = (int64_t)x + v[0], py = (int64_t)y + v[1];
			uint8_t *q = b->p + ((size_t)y * (size_t)v[2] + (size_t)
			    x) * 4;
			uint32_t p = c->pic != NULL && px >= 0 && py >= 0 && px
			    < c->pic->w && py < c->pic->h ? c->pic->px[(size_t)
			    py * (size_t)c->pic->w + (size_t)px] : 0, al = p >>
			    24;

			if (al == 0)
				continue;
			for (i = 0; i < 3; i++) {
				uint32_t z = ((p >> (16 - i * 8) & 255) * 255 +
				    al / 2) / al;

				q[i] = (uint8_t)(z > 255 ? 255 : z);
			}
			q[3] = (uint8_t)al;
		}
	return js_from_obj(js_typed_new(J, TY_U8C, b, 0, b->n));
}

/* pixels(number, bytes, w, h, x, y, from x, from y, wide, high) */
FN(fn_pixels)
{
	struct canvas *c = canvas_of(J, ARG(0));
	struct js_typed *t;
	int v[8], i, x, y;

	(void)self;
	if (!js_is_obj(ARG(1)) || js_obj(ARG(1))->c.more != OBJ_TYPED)
		js_type_error(J, "It has no pixels.");
	t = (struct js_typed *)js_obj(ARG(1));
	for (i = 0; i < 8; i++)
		v[i] = js_to_i32(J, ARG(i + 2));
	if (c->pic == NULL || v[0] <= 0 || v[1] <= 0 || js_typed_n(t) <
	    (size_t)v[0] * (size_t)v[1] * 4 || t->type != TY_U8C)
		return JS_UNDEF;
	for (y = v[5] < 0 ? 0 : v[5]; y < v[1] && y < v[5] + (int64_t)v[7];
	    y++)
		for (x = v[4] < 0 ? 0 : v[4]; x < v[0] && x < v[4] + (int64_t)
		    v[6]; x++) {
			int64_t px = (int64_t)x + v[2], py = (int64_t)y + v[3];
			const uint8_t *q = t->buf->p + t->at + ((size_t)y *
			    (size_t)v[0] + (size_t)x) * 4;

			if (px >= 0 && py >= 0 && px < c->pic->w && py <
			    c->pic->h)
				c->pic->px[(size_t)py * (size_t)c->pic->w +
				    (size_t)px] = premultiply((uint32_t)q[3] <<
				    24 | (uint32_t)q[0] << 16 | (uint32_t)q[1]
				    << 8 | q[2]);
		}
	drawn(J, c);
	return JS_UNDEF;
}

/* ---- PNG ---- */

static void
png_part(struct buf *b, const char *name, const uint8_t *data, size_t n)
{
	size_t at = b->n + 4, i;
	uint32_t c = ~0u;
	int k;

	for (k = 24; k >= 0; k -= 8)
		buf_char(b, (char)(n >> k & 255));
	buf_add(b, name, 4);
	buf_add(b, (const char *)data, n);
	for (i = at; i < b->n; i++) {
		c ^= (uint8_t)b->p[i];
		for (k = 0; k < 8; k++)
			c = c >> 1 ^ (c & 1 ? 0xedb88320u : 0);
	}
	for (k = 24; k >= 0; k -= 8)
		buf_char(b, (char)(~c >> k & 255));
}

/* png(number): the bytes of a file, or null if it's not allowed. Nothing is
 * packed: it's quick, and only a little larger where it matters. */
FN(fn_png)
{
	struct canvas *c = canvas_of(J, ARG(0));
	struct buf raw = { 0 }, z = { 0 }, b = { 0 };
	uint8_t head[13] = { 0 };
	struct js_bytes *r;
	uint32_t s1 = 1, s2 = 0;
	size_t i, at;
	int x, y;

	(void)self;
	if (c->foreign)
		return JS_NULL;
	if (c->pic == NULL)
		return JS_UNDEF;
	for (y = 0; y < c->pic->h; y++) {
		buf_char(&raw, 0);
		for (x = 0; x < c->pic->w; x++) {
			uint32_t p = c->pic->px[(size_t)y * (size_t)c->pic->w +
			    (size_t)x], al = p >> 24, k;

			for (k = 0; k < 3; k++) {
				uint32_t v = al == 0 ? 0 : ((p >> (16 - k * 8) &
				    255) * 255 + al / 2) / al;

				buf_char(&raw, (char)(v > 255 ? 255 : v));
			}
			buf_char(&raw, (char)al);
		}
	}
	buf_add(&z, "\x78\x01", 2);
	for (at = 0; at < raw.n; at += i) {
		i = raw.n - at > 65535 ? 65535 : raw.n - at;
		buf_char(&z, at + i == raw.n);
		buf_char(&z, (char)(i & 255));
		buf_char(&z, (char)(i >> 8));
		buf_char(&z, (char)(~i & 255));
		buf_char(&z, (char)(~i >> 8 & 255));
		buf_add(&z, raw.p + at, i);
	}
	for (i = 0; i < raw.n; i++) {
		s1 = (s1 + (uint8_t)raw.p[i]) % 65521;
		s2 = (s2 + s1) % 65521;
	}
	for (x = 24; x >= 0; x -= 8)
		buf_char(&z, (char)((s2 << 16 | s1) >> x & 255));
	for (x = 0; x < 4; x++) {
		head[x] = (uint8_t)(c->pic->w >> (24 - x * 8));
		head[4 + x] = (uint8_t)(c->pic->h >> (24 - x * 8));
	}
	head[8] = 8;
	head[9] = 6;
	buf_add(&b, "\x89PNG\r\n\x1a\n", 8);
	png_part(&b, "IHDR", head, 13);
	png_part(&b, "IDAT", (const uint8_t *)z.p, z.n);
	png_part(&b, "IEND", head, 0);
	r = js_buffer(J, b.n);
	memcpy(r->p, b.p, b.n);
	buf_free(&raw);
	buf_free(&z);
	buf_free(&b);
	return js_from_obj(js_typed_new(J, TY_U8, r, 0, r->n));
}

void
canvas_attr(struct world *w, struct node *n)
{
	int i;

	for (i = 0; i < w->ncanvas; i++)
		if (w->canvas[i]->node == n) {
			canvas_reset(w->canvas[i]);
			w->p->need_draw = true;
		}
}

void
canvas_free(struct world *w)
{
	int i;

	for (i = 0; i < w->ncanvas; i++) {
		struct canvas *c = w->canvas[i];

		while (c->n > 0)
			state_drop(&c->st[--c->n]);
		free(c->st);
		shape_free(&c->path);
		shape_free(&c->away);
		c->node->pic = NULL;
		if (c->pic != NULL)
			picture_free(c->pic);
		free(c);
	}
	free(w->canvas);
}

void
canvas_install(struct world *w, struct js_obj *to_be)
{
	static const struct js_def d[] = {
		{ "canvas", fn_canvas, 1, 0, 0 },
		{ "draw", fn_draw, 2, 0, 0 },
		{ "paint", fn_paint, 3, 0, 0 },
		{ "blend", fn_blend, 5, 0, 0 },
		{ "pattern", fn_pattern, 6, 0, 0 },
		{ "image", fn_image, 10, 0, 0 },
		{ "font", fn_font, 2, 0, 0 },
		{ "text", fn_text, 6, 0, 0 },
		{ "measure", fn_measure, 2, 0, 0 },
		{ "see", fn_look, 5, 0, 0 },
		{ "pixels", fn_pixels, 10, 0, 0 },
		{ "png", fn_png, 1, 0, 0 },
	};

	js_defs(w->J, to_be, d, COUNT(d));
}
