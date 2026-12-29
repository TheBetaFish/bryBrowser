/* SPDX-License-Identifier: 0BSD */
#include "paint.h"
#include "edit.h"
#include "font.h"
#include "picture.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Rectangles, with round corners and all ---- */

struct round {
	float x0, y0, x1, y1;
	float r[4];		/* top left, and around */
	bool any;
};

static uint32_t
fainter(uint32_t c, float by)
{
	return (c & 0xffffff) | (uint32_t)((float)(c >> 24) * by + 0.5f) << 24;
}

static uint32_t
blend(uint32_t a, uint32_t b, float t)
{
	uint32_t r = 0;
	int i;

	for (i = 0; i < 32; i += 8)
		r |= (uint32_t)((float)(a >> i & 255) * (1 - t) + (float)(b >>
		    i & 255) * t + 0.5f) << i;
	return r;
}

static struct round
round_new(float x, float y, float w, float h)
{
	struct round r = { .x0 = roundf(x), .y0 = roundf(y), .x1 = roundf(x +
	    w), .y1 = roundf(y + h) };

	return r;
}

static void
round_fit(struct round *r)
{
	float w = r->x1 - r->x0, h = r->y1 - r->y0, by = 1;
	int i;

	for (i = 0; i < 4; i++) {
		float side = i % 2 == 0 ? w : h, sum = r->r[i] + r->r[(i + 1) %
		    4];

		if (sum > side && sum > 0)
			by = fminf(by, fmaxf(side, 0) / sum);
	}
	r->any = false;
	for (i = 0; i < 4; i++) {
		r->r[i] *= by;
		r->any = r->any || r->r[i] > 0.5f;
	}
}

static struct round
round_of(const struct style *st, float x, float y, float w, float h)
{
	struct round r = round_new(x, y, w, h);
	int i;

	for (i = 0; i < 4; i++)
		r.r[i] = fmaxf(len_px(st->radius[i], fminf(w, h)), 0);
	round_fit(&r);
	return r;
}

/* How much of the pixel is inside, from 0 to 1 */
static float
inside(const struct round *r, int x, int y)
{
	float px = (float)x + 0.5f, py = (float)y + 0.5f, cx, cy, dx, dy, d,
	    v;
	int i;

	if (px < r->x0 || px > r->x1 || py < r->y0 || py > r->y1)
		return 0;
	if (!r->any)
		return 1;
	for (i = 0; i < 4; i++) {
		v = r->r[i];
		if (v <= 0)
			continue;
		cx = i == 0 || i == 3 ? r->x0 + v : r->x1 - v;
		cy = i < 2 ? r->y0 + v : r->y1 - v;
		dx = i == 0 || i == 3 ? cx - px : px - cx;
		dy = i < 2 ? cy - py : py - cy;
		if (dx <= 0 || dy <= 0)
			continue;
		d = v + 0.5f - sqrtf(dx * dx + dy * dy);
		return d <= 0 ? 0 : d >= 1 ? 1 : d;
	}
	return 1;
}

struct limits {
	int x0, y0, x1, y1;
};

static struct limits
limit(const struct image *im, float x0, float y0, float x1, float y1)
{
	struct limits l;

	l.x0 = x0 > 0 ? (int)fminf(x0, (float)im->w) : 0;
	l.y0 = y0 > 0 ? (int)fminf(y0, (float)im->h) : 0;
	l.x1 = x1 < (float)im->w ? (int)ceilf(fmaxf(x1, 0)) : im->w;
	l.y1 = y1 < (float)im->h ? (int)ceilf(fmaxf(y1, 0)) : im->h;
	return l;
}

static void
fill_round(struct image *im, const struct round *r, uint32_t color)
{
	struct limits l = limit(im, r->x0, r->y0, r->x1, r->y1);
	uint32_t p = premultiply(color);
	float edge = r->any ? fmaxf(fmaxf(r->r[0], r->r[1]), fmaxf(r->r[2],
	    r->r[3])) + 1 : 0;
	int x, y;

	if (p >> 24 == 0)
		return;
	for (y = l.y0; y < l.y1; y++) {
		uint32_t *row = im->px + (size_t)y * (size_t)im->stride;
		bool ends = r->any && ((float)y < r->y0 + edge || (float)y >
		    r->y1 - edge - 1);

		for (x = l.x0; x < l.x1; x++)
			if (ends) {
				float c = inside(r, x, y);

				if (c > 0)
					row[x] = over(row[x], p, (unsigned)(c *
					    255));
			} else
				row[x] = over(row[x], p, 255);
	}
}

static void
fill(struct image *im, float x, float y, float w, float h, uint32_t color)
{
	struct round r = round_new(x, y, w, h);

	fill_round(im, &r, color);
}

static uint32_t
shade_of(uint32_t c, enum word style, int side, bool outer)
{
	bool dark;

	if (style == W_groove || style == W_ridge)
		dark = (side == TOP || side == LEFT) == (outer == (style ==
		    W_groove));
	else if (style == W_inset)
		dark = side == TOP || side == LEFT;
	else if (style == W_outset)
		dark = side == BOTTOM || side == RIGHT;
	else
		return c;
	return dark ? (c & 0xff000000) | (blend(c, 0, 0.35f) & 0xffffff) : (c &
	    0xff000000) | (blend(c, 0xffffffff, 0.35f) & 0xffffff);
}

static void
borders(struct image *im, const struct round *out, const float *w,
    const uint32_t *color, const uint8_t *style, float opacity)
{
	struct round in = *out;
	struct limits l = limit(im, out->x0, out->y0, out->x1, out->y1);
	int x, y, i;

	if (w[0] + w[1] + w[2] + w[3] <= 0)
		return;
	in.x0 += w[LEFT];
	in.y0 += w[TOP];
	in.x1 -= w[RIGHT];
	in.y1 -= w[BOTTOM];
	for (i = 0; i < 4; i++)
		in.r[i] = fmaxf(out->r[i] - fmaxf(w[i == 0 || i == 3 ? LEFT :
		    RIGHT], w[i < 2 ? TOP : BOTTOM]), 0);
	for (y = l.y0; y < l.y1; y++) {
		uint32_t *row = im->px + (size_t)y * (size_t)im->stride;
		float py = (float)y + 0.5f;
		float round = out->any ? fmaxf(out->r[0], fmaxf(out->r[1],
		    fmaxf(out->r[2], out->r[3]))) : 0;
		bool middle = py > in.y0 + round && py < in.y1 - round;

		for (x = l.x0; x < l.x1; x++) {
			float px = (float)x + 0.5f, c, d[4], best = 2, along;
			int side = -1;
			uint32_t k;

			if (middle && px > in.x0 && px < in.x1) {
				x = (int)in.x1 - 1;
				continue;
			}
			c = inside(out, x, y);
			if (c <= 0)
				continue;
			if (in.x1 > in.x0 && in.y1 > in.y0)
				c -= inside(&in, x, y);
			if (c <= 0.004f)
				continue;
			d[TOP] = py - out->y0;
			d[BOTTOM] = out->y1 - py;
			d[LEFT] = px - out->x0;
			d[RIGHT] = out->x1 - px;
			for (i = 0; i < 4; i++) {
				float share = w[i] > 0 ? d[i] / w[i] : 1e9f;

				if (share < best || side < 0) {
					best = share;
					side = i;
				}
			}
			if (w[side] <= 0)
				continue;
			along = side == TOP || side == BOTTOM ? px - out->x0 :
			    py - out->y0;
			if (style[side] == W_dashed && w[side] < 40) {
				float part = fmaxf(w[side] * 3, 3);

				if (fmodf(along, part * 2) > part)
					continue;
			} else if (style[side] == W_dotted) {
				float part = w[side] * 2, u = fmodf(along,
				    part) - w[side] / 2, v = d[side] -
				    w[side] / 2;

				if (w[side] < 2.5f ? u > w[side] / 2 : u * u +
				    v * v > w[side] * w[side] / 4)
					continue;
			} else if (style[side] == W_double_ && w[side] >= 3 &&
			    best > 0.34f && best < 0.66f)
				continue;
			k = fainter(shade_of(color[side], style[side], side,
			    best < 0.5f), opacity);
			row[x] = over(row[x], premultiply(k), (unsigned)(c *
			    255));
		}
	}
}

/* A shadow is the box, blurred. Its two directions are independent. */
static void
shadow(struct image *im, const struct round *r, float dx, float dy, float s,
    float blur, uint32_t color, bool hole)
{
	float sigma = fmaxf(blur / 2, 0.01f);
	struct round o = *r;
	struct limits l;
	uint32_t p = premultiply(color);
	float *across;
	int x, y, i;

	o.x0 += dx - s;
	o.y0 += dy - s;
	o.x1 += dx + s;
	o.y1 += dy + s;
	for (i = 0; i < 4; i++)
		o.r[i] = o.r[i] > 0 ? fmaxf(o.r[i] + s, 0) : 0;
	round_fit(&o);
	if (o.x1 <= o.x0 || o.y1 <= o.y0 || p >> 24 == 0)
		return;
	l = limit(im, o.x0 - blur, o.y0 - blur, o.x1 + blur, o.y1 + blur);
	if (l.x1 <= l.x0 || l.y1 <= l.y0)
		return;
	across = xmalloc(sizeof(*across) * (size_t)(l.x1 - l.x0));
	for (x = l.x0; x < l.x1; x++)
		across[x - l.x0] = (erff(((float)x + 0.5f - o.x0) / (sigma *
		    1.41421f)) - erff(((float)x + 0.5f - o.x1) / (sigma *
		    1.41421f))) / 2;
	for (y = l.y0; y < l.y1; y++) {
		uint32_t *row = im->px + (size_t)y * (size_t)im->stride;
		float down = (erff(((float)y + 0.5f - o.y0) / (sigma *
		    1.41421f)) - erff(((float)y + 0.5f - o.y1) / (sigma *
		    1.41421f))) / 2;

		for (x = l.x0; x < l.x1; x++) {
			float c = blur < 1 ? inside(&o, x, y) : across[x -
			    l.x0] * down;

			if (hole && (float)x >= r->x0 + 1 && (float)x < r->x1 - 1 &&
			    (float)y >= r->y0 + 1 && (float)y < r->y1 - 1) {
				c *= 1 - inside(r, x, y);
				if (!r->any) {
					x = (int)r->x1 - 2;
					continue;
				}
			}
			if (c > 0.003f)
				row[x] = over(row[x], p, (unsigned)(c * 255));
		}
	}
	free(across);
}

/* ---- Pictures ---- */

static const uint32_t *
pixels(struct sight *s, struct picture *p, int w, int h, uint32_t color)
{
	int frame = 0;

	if (p->frames > 1 && p->ms != NULL) {
		int64_t all = 0, at;

		for (frame = 0; frame < p->frames; frame++)
			all += p->ms[frame];
		at = all > 0 ? s->now % all : 0;
		for (frame = 0; frame < p->frames - 1 && at >= p->ms[frame];
		    frame++)
			at -= p->ms[frame];
		at = s->now + p->ms[frame] - at;
		if (s->next == 0 || at < s->next)
			s->next = at;
	}
	return picture_at(p, frame, w, h, color);
}

/* Pixels at x, y, only where r is. Tiled if they're told to be. */
static void
pixels_draw(struct image *im, const uint32_t *px, int w, int h, float x,
    float y, bool tile_x, bool tile_y, const struct round *r, float opacity)
{
	struct limits l = limit(im, r->x0, r->y0, r->x1, r->y1);
	int ox = (int)roundf(x), oy = (int)roundf(y), i, k;
	unsigned most = (unsigned)(opacity * 255 + 0.5f);

	if (px == NULL || w <= 0 || h <= 0)
		return;
	if (!tile_x) {
		l.x0 = l.x0 > ox ? l.x0 : ox;
		l.x1 = l.x1 < ox + w ? l.x1 : ox + w;
	}
	if (!tile_y) {
		l.y0 = l.y0 > oy ? l.y0 : oy;
		l.y1 = l.y1 < oy + h ? l.y1 : oy + h;
	}
	for (k = l.y0; k < l.y1; k++) {
		uint32_t *row = im->px + (size_t)k * (size_t)im->stride;
		const uint32_t *from = px + (size_t)(((k - oy) % h + h) % h) *
		    (size_t)w;
		int at = l.x0 < l.x1 ? ((l.x0 - ox) % w + w) % w : 0;

		for (i = l.x0; i < l.x1; i++) {
			unsigned c = most;

			if (r->any)
				c = (unsigned)((float)c * inside(r, i, k));
			if (c > 0)
				row[i] = over(row[i], from[at], c);
			if (++at == w)
				at = 0;
		}
	}
}

static void
gradient_draw(struct image *im, const struct round *r, const struct gradient *g,
    float x, float y, float w, float h, float opacity)
{
	struct limits l = limit(im, r->x0, r->y0, r->x1, r->y1);
	uint32_t *steps;
	float at[16], a, dx, dy, len;
	int i, k, n = g->n, j;

	/* Where the colors are, from 0 to 1 */
	a = g->angle * (float)M_PI / 180;
	dx = sinf(a);
	dy = -cosf(a);
	if (g->to_x != 0 || g->to_y != 0) {
		dx = (float)g->to_x * h;	/* the middle goes corner to */
		dy = (float)g->to_y * w;	/* corner */
		len = sqrtf(dx * dx + dy * dy);
		if (len > 0) {
			dx /= len;
			dy /= len;
		}
	}
	len = fabsf(w * dx) + fabsf(h * dy);
	if (g->radial)
		len = sqrtf(w * w + h * h) / 2;
	if (len <= 0)
		return;
	for (i = 0; i < n; i++)
		at[i] = g->stop[i].at.word == W_length ? len_px(g->stop[i].at,
		    len) / len : i == 0 ? 0 : i == n - 1 ? 1 : -1e9f;
	for (i = 1; i < n; i++) {
		if (at[i] == -1e9f) {
			for (k = i; at[k] == -1e9f; k++)
				;
			for (j = i; j < k; j++)
				at[j] = at[i - 1] + (at[k] - at[i - 1]) *
				    (float)(j - i + 1) / (float)(k - i + 1);
		}
		at[i] = fmaxf(at[i], at[i - 1]);
	}
	steps = xmalloc(sizeof(*steps) * 1024);
	for (i = 0, k = 0; i < 1024; i++) {
		float t = (float)i / 1023, v;

		while (k < n - 1 && at[k + 1] <= t)
			k++;
		if (t <= at[0])
			steps[i] = premultiply(g->stop[0].color);
		else if (k >= n - 1)
			steps[i] = premultiply(g->stop[n - 1].color);
		else {
			v = (t - at[k]) / (at[k + 1] - at[k]);
			steps[i] = blend(premultiply(g->stop[k].color),
			    premultiply(g->stop[k + 1].color), fminf(fmaxf(v,
			    0), 1));
		}
	}
	for (k = l.y0; k < l.y1; k++) {
		uint32_t *row = im->px + (size_t)k * (size_t)im->stride;
		float v = (float)k + 0.5f - y - h / 2;

		for (i = l.x0; i < l.x1; i++) {
			float u = (float)i + 0.5f - x - w / 2, t, c = opacity;

			if (g->radial)
				t = sqrtf(u * u * h / w + v * v * w / h) /
				    sqrtf(w * h) * 1.41421f;
			else
				t = (u * dx + v * dy) / len + 0.5f;
			if (r->any)
				c *= inside(r, i, k);
			if (c > 0)
				row[i] = over(row[i], steps[t <= 0 ? 0 : t >=
				    1 ? 1023 : (int)(t * 1023)], (unsigned)(c *
				    255 + 0.5f));
		}
	}
	free(steps);
}

/* One picture of a background, in a box at x, y, where r is */
static void
back_draw(struct image *im, struct sight *s, const struct style *st,
    const struct back *k, const struct round *r, float x, float y, float w,
    float h, float opacity)
{
	struct gradient g;
	struct span v;
	struct picture *p;
	char *url;
	float pw, ph, by;

	if (k->image == NULL || w <= 0 || h <= 0)
		return;
	v = (struct span){ k->image, strlen(k->image) };
	if (css_gradient(st, v, &g)) {
		uint32_t *px;
		struct image t;
		struct round all;

		pw = len_is(k->w) ? len_px(k->w, w) : w;
		ph = len_is(k->h) ? len_px(k->h, h) : h;
		if (pw >= w && ph >= h) {
			gradient_draw(im, r, &g, x, y, w, h, opacity);
			return;
		}
		/* A smaller one, like a line under text, or stripes */
		pw = roundf(pw);
		ph = roundf(ph);
		if (pw < 1 || ph < 1 || pw * ph > 16e6f)
			return;
		px = xcalloc((size_t)pw * (size_t)ph, 4);
		t = (struct image){ px, (int)pw, (int)ph, (int)pw };
		all = round_new(0, 0, pw, ph);
		gradient_draw(&t, &all, &g, 0, 0, pw, ph, 1);
		pixels_draw(im, px, t.w, t.h, x + len_px(k->x, w - pw), y +
		    len_px(k->y, h - ph), k->repeat == W_repeat || k->repeat ==
		    W_repeat_x, k->repeat == W_repeat || k->repeat ==
		    W_repeat_y, r, opacity);
		free(px);
		return;
	}
	url = css_url(v);
	p = url != NULL ? s->picture(url) : NULL;
	free(url);
	if (p == NULL || p->w <= 0 || p->h <= 0)
		return;
	pw = (float)p->w * s->zoom;
	ph = (float)p->h * s->zoom;
	if (p->no_size && k->size == W_auto && !len_is(k->w) &&
	    !len_is(k->h)) {
		by = fminf(w / pw, h / ph);
		pw *= by;
		ph *= by;
	}
	if (k->size == W_cover || k->size == W_contain) {
		by = k->size == W_cover ? fmaxf(w / pw, h / ph) :
		    fminf(w / pw, h / ph);
		pw *= by;
		ph *= by;
	} else if (len_is(k->w)) {
		by = len_px(k->w, w);
		ph = len_is(k->h) ? len_px(k->h, h) : ph * by / pw;
		pw = by;
	} else if (len_is(k->h)) {
		by = len_px(k->h, h);
		pw *= by / ph;
		ph = by;
	}
	pw = roundf(pw);
	ph = roundf(ph);
	if (pw < 1 || ph < 1 || pw > 20000 || ph > 20000)
		return;
	pixels_draw(im, pixels(s, p, (int)pw, (int)ph, st->color), (int)pw,
	    (int)ph, x + len_px(k->x, w - pw), y + len_px(k->y, h - ph),
	    k->repeat == W_repeat || k->repeat == W_repeat_x, k->repeat ==
	    W_repeat || k->repeat == W_repeat_y, r, opacity);
}

/* One color for a background that's blurred beyond recognition */
static uint32_t
middle_color(const struct style *st)
{
	struct gradient g;

	if (st->nback > 0 && st->back[0].image != NULL && css_gradient(st,
	    (struct span){ st->back[0].image, strlen(st->back[0].image) },
	    &g) && g.n > 0)
		return fainter(g.stop[0].color, 0.5f);
	return st->bg;
}

static void
background(struct image *im, struct sight *s, const struct style *st,
    const struct round *r, float x, float y, float w, float h, float opacity)
{
	int i;

	if (st->bg_clip == W_text)
		return;
	fill_round(im, r, fainter(st->bg, opacity));
	for (i = st->nback - 1; i >= 0; i--)
		back_draw(im, s, st, &st->back[i], r, x, y, w, h, opacity);
}

/* ---- Things ---- */

void
paint_inner(const struct item *t, float *x, float *y, float *w, float *h)
{
	const struct box *b = t->box;

	*x = t->x + b->border[LEFT] + b->padding[LEFT];
	*y = t->y + b->border[TOP] + b->padding[TOP];
	*w = b->w - b->border[LEFT] - b->border[RIGHT] - b->padding[LEFT] -
	    b->padding[RIGHT];
	*h = b->h - b->border[TOP] - b->border[BOTTOM] - b->padding[TOP] -
	    b->padding[BOTTOM];
}

static void
words(struct image *im, float x, float y, float w, float h, const char *s,
    const struct style *st, uint32_t color, bool middle)
{
	int n = (int)strlen(s), k = n;
	float wide = font_width(s, n, st), base = y + h / 2 + st->font_size *
	    0.34f;

	if (wide > w) {
		k = font_at(s, n, st, w - st->font_size);
		wide = font_width(s, k, st);
		font_draw(im, x + wide, base, "\xe2\x80\xa6", 3, st, color);
	} else if (middle)
		x += (w - wide) / 2;
	font_draw(im, x, base, s, k, st, color);
}

static void
mark(struct image *im, const char *path, float x, float y, float size,
    uint32_t color)
{
	struct shape p = { 0 };
	struct fill f = { .color = color };
	float m[6] = { size / 100, 0, 0, size / 100, x, y };

	shape_path(&p, path, strlen(path));
	shape_turn(&p, m);
	shape_fill(im, &p, false, &f, 1);
	shape_free(&p);
}

static void
picture_fit(struct image *im, struct sight *s, struct picture *p,
    const struct style *st, const struct round *r, float x, float y, float w,
    float h, float opacity)
{
	float pw = w, ph = h, by;
	enum word fit = st->object_fit;

	if (p->w <= 0 || p->h <= 0 || w < 1 || h < 1)
		return;
	if (fit == W_none || (fit == W_scale_down && (float)p->w * s->zoom <=
	    w && (float)p->h * s->zoom <= h)) {
		pw = (float)p->w * s->zoom;
		ph = (float)p->h * s->zoom;
	} else if (fit != W_fill && p->svg == NULL) {
		by = fit == W_cover ? fmaxf(w / (float)p->w, h / (float)p->h) :
		    fminf(w / (float)p->w, h / (float)p->h);
		pw = (float)p->w * by;
		ph = (float)p->h * by;
	}
	x += (w - pw) / 2;
	y += (h - ph) / 2;
	/* Its edges, on whole pixels */
	pw = roundf(x + pw) - roundf(x);
	ph = roundf(y + ph) - roundf(y);
	if (pw < 1 || ph < 1 || pw > 30000 || ph > 30000)
		return;
	pixels_draw(im, pixels(s, p, (int)pw, (int)ph, st->color), (int)pw,
	    (int)ph, x, y, false, false, r, opacity);
}

static float
number_of(const struct node *n, const char *name, float other)
{
	const char *v = node_attr(n, name);
	char *end;
	float f;

	if (v == NULL)
		return other;
	f = strtof(v, &end);
	return end == v || !isfinite(f) ? other : f;
}

static void
thing(struct image *im, struct sight *s, const struct item *t, float ox,
    float oy)
{
	struct box *b = t->box;
	struct node *n = b->node;
	const struct style *st = b->style;
	float x, y, w, h, v, o = t->opacity * (field_off(n) ? 0.5f : 1);
	uint32_t ink = fainter(st->color, o), soft = fainter(st->color, o *
	    0.55f), accent = fainter(s->accent, o);
	struct round r, in;
	struct field *f;
	const char *a;
	char *text;
	bool focus = s->focus == n;

	paint_inner(t, &x, &y, &w, &h);
	x += ox;
	y += oy;
	r = round_of(st, t->x + ox, t->y + oy, b->w, b->h);
	in = r;
	in.x0 = fmaxf(in.x0, roundf(x));
	in.y0 = fmaxf(in.y0, roundf(y));
	in.x1 = fminf(in.x1, roundf(x + w));
	in.y1 = fminf(in.y1, roundf(y + h));
	round_fit(&in);
	switch (n->tag) {
	case TAG_img:
	case TAG_svg:
		if (n->pic != NULL) {
			picture_fit(im, s, n->pic, st, &in, x, y, w, h, o);
			return;
		}
		if (n->tag == TAG_svg || !n->pic_failed || w < 8 || h < 8)
			return;
		borders(im, &in, (float[]){ 1, 1, 1, 1 }, (uint32_t[]){ soft,
		    soft, soft, soft }, (uint8_t[]){ W_solid, W_solid, W_solid,
		    W_solid }, 0.5f);
		a = node_attr(n, "alt");
		if (a != NULL && h > st->font_size * 1.2f)
			words(im, x + 6, y, w - 12, h, a, st, soft, false);
		return;
	case TAG_progress:
	case TAG_meter:
		r = round_new(x, y, w, h);
		r.r[0] = r.r[1] = r.r[2] = r.r[3] = h / 2;
		round_fit(&r);
		fill_round(im, &r, fainter(st->color, 0.15f * o));
		v = number_of(n, "value", 0) - number_of(n, "min", 0);
		v /= fmaxf(number_of(n, "max", 1) - number_of(n, "min", 0),
		    1e-6f);
		r.x1 = r.x0 + roundf((r.x1 - r.x0) * fminf(fmaxf(v, 0), 1));
		if (r.x1 > r.x0)
			fill_round(im, &r, accent);
		return;
	case TAG_iframe:
	case TAG_embed:
		a = node_attr(n, "title");
		if (a == NULL || *a == '\0')
			a = node_attr(n, "src");
		if (a != NULL && w > 60 && h > 20) {
			text = xprintf("Open: %s", a);
			words(im, x + 8, y, w - 16, h, text, st, soft, true);
			free(text);
		}
		return;
	default:
		break;
	}
	f = field_get(n);
	switch (field_kind(n)) {
	case FIELD_CHECK:
	case FIELD_RADIO: {
		bool round = field_kind(n) == FIELD_RADIO;
		uint32_t edge = f->checked ? accent : soft;
		float q = fminf(w, h);
		struct round k = round_new(x, y, q, q);

		k.r[0] = k.r[1] = k.r[2] = k.r[3] = round ? q / 2 : q * 0.2f;
		round_fit(&k);
		fill_round(im, &k, f->checked ? accent : fainter(s->dark ?
		    0xff2b2b2e : 0xffffffff, o));
		borders(im, &k, (float[]){ 1, 1, 1, 1 }, (uint32_t[]){ edge,
		    edge, edge, edge }, (uint8_t[]){ W_solid, W_solid, W_solid,
		    W_solid }, 1);
		if (f->checked && round) {
			k = round_new(x + q * 0.3f, y + q * 0.3f, q * 0.4f, q *
			    0.4f);
			k.r[0] = k.r[1] = k.r[2] = k.r[3] = q;
			round_fit(&k);
			fill_round(im, &k, 0xffffffff);
		} else if (f->checked)
			mark(im, "M18 52L30 40 43 54 71 24 83 36 43 78z", k.x0,
			    k.y0, q, 0xffffffff);
		break;
	}
	case FIELD_SELECT:
		text = f->option != NULL ? option_text(f->option) :
		    xstrdup("");
		v = st->font_size;
		words(im, x, y, w - v, h, text, st, ink, false);
		free(text);
		mark(im, "M10 35L22 23 50 51 78 23 90 35 50 75z", x + w - v *
		    0.7f, y + h / 2 - v * 0.3f, v * 0.6f, soft);
		break;
	case FIELD_SUBMIT:
	case FIELD_BUTTON:
	case FIELD_RESET:
	case FIELD_FILE:
		words(im, x, y, w, h, field_label(n, NULL), st, ink, true);
		break;
	case FIELD_IMAGE:
		if (n->pic != NULL)
			picture_fit(im, s, n->pic, st, &in, x, y, w, h, o);
		break;
	case FIELD_RANGE: {
		float lo = number_of(n, "min", 0), hi = number_of(n, "max",
		    100), at = f->edit.text.n > 0 ? strtof(f->edit.text.p,
		    NULL) : (lo + hi) / 2;

		at = hi > lo ? fminf(fmaxf((at - lo) / (hi - lo), 0), 1) : 0;
		fill(im, x, y + h / 2 - 2, w, 4, fainter(st->color, 0.25f));
		fill(im, x, y + h / 2 - 2, w * at, 4, accent);
		r = round_new(x + (w - 14) * at, y + h / 2 - 7, 14, 14);
		r.r[0] = r.r[1] = r.r[2] = r.r[3] = 7;
		round_fit(&r);
		fill_round(im, &r, accent);
		break;
	}
	case FIELD_COLOR: {
		uint32_t c = 0xff000000;

		if (f->edit.text.n > 0)
			css_color_plain((struct span){ f->edit.text.p,
			    f->edit.text.n }, &c);
		fill(im, x + 3, y + 3, w - 6, h - 6, c);
		break;
	}
	default:
		edit_draw(im, &f->edit, x, y, w, h, st, ink, fainter(s->accent,
		    0.35f), focus && s->cursor, node_attr(n, "placeholder"),
		    soft);
		break;
	}
	if (focus) {
		r.x0 -= 1;
		r.y0 -= 1;
		r.x1 += 1;
		r.y1 += 1;
		borders(im, &r, (float[]){ 2, 2, 2, 2 }, (uint32_t[]){
		    s->accent, s->accent, s->accent, s->accent }, (uint8_t[]){
		    W_solid, W_solid, W_solid, W_solid }, 1);
	}
}

/* ---- Text ---- */

static void
bullet(struct image *im, const struct item *t, float x, float y)
{
	const struct style *st = t->box->style;
	uint32_t c = fainter(st->color, t->opacity);
	float s = st->font_size, d = fmaxf(roundf(s * 0.36f), 3);
	struct node *n = t->box->node;
	char text[64];
	struct round r;
	int i;

	if (n != NULL && n->tag == TAG_summary) {
		mark(im, n->parent != NULL && n->parent->open ?
		    "M10 25L90 25 50 80z" : "M25 10L80 50 25 90z", x + 1 +
		    t->box->border[LEFT] + t->box->padding[LEFT], y - s *
		    0.72f, s * 0.7f, c);
		return;
	}
	if (st->list_type != W_disc && st->list_type != W_circle &&
	    st->list_type != W_square) {
		struct style plain = *st;

		plain.letter.word = W_normal;
		number_text(st->list_type, t->box->number, text, sizeof(text));
		strcat(text, ".");
		font_draw(im, x - font_width(text, (int)strlen(text), &plain) -
		    s * 0.4f, y, text, (int)strlen(text), &plain, c);
		return;
	}
	r = round_new(x - s * 0.55f - d, y - s * 0.34f - d / 2, d, d);
	for (i = 0; i < 4; i++)
		r.r[i] = st->list_type == W_square ? 0 : d / 2;
	round_fit(&r);
	if (st->list_type == W_circle)
		borders(im, &r, (float[]){ 1, 1, 1, 1 }, (uint32_t[]){ c, c, c,
		    c }, (uint8_t[]){ W_solid, W_solid, W_solid, W_solid }, 1);
	else
		fill_round(im, &r, c);
}

/* The bytes of a text that are in a range */
static bool
part_of(const struct range *g, const struct item *t, int *from, int *to)
{
	int k = t->text_order;

	if (k < g->a.text || k > g->b.text)
		return false;
	*from = k == g->a.text ? g->a.at : 0;
	*to = k == g->b.text ? g->b.at : t->piece->len;
	*to = *to < t->piece->len ? *to : t->piece->len;
	return *from < *to;
}

/* Letters that show the background of the box they're in */
static void
clipped(struct image *im, struct sight *s, const struct item *t, float x,
    float base, const char *p)
{
	const struct piece *q = t->piece;
	struct style st = *t->piece->box->style->clip_from;
	struct box *b = q->box;
	struct limits l = limit(im, x - 2, base - b->style->font_size * 1.2f, x +
	    t->w + 2, base + b->style->font_size * 0.5f);
	size_t n = (size_t)(l.x1 - l.x0) * (size_t)(l.y1 - l.y0), i;
	struct image a = { NULL, l.x1 - l.x0, l.y1 - l.y0, l.x1 - l.x0 };
	struct image z = a;
	struct round all = round_new(0, 0, (float)a.w, (float)a.h);
	float bx = t->x, by = t->y, bw = t->w, bh = t->h;
	int y, k;

	if (l.x1 <= l.x0 || l.y1 <= l.y0)
		return;
	while (b != NULL && b->style != q->box->style->clip_from)
		b = b->parent;
	if (b != NULL && b->kind != BOX_INLINE && b->node != NULL &&
	    layout_where(b->node, &bx, &by)) {
		bw = b->w;
		bh = b->h;
	}
	st.bg_clip = W_border_box;
	a.px = xcalloc(n, 4);
	z.px = xcalloc(n, 4);
	font_draw(&a, x - (float)l.x0, base - (float)l.y0, p, q->len,
	    q->box->style, 0xffffffff);
	background(&z, s, &st, &all, bx - t->x + x - (float)l.x0, by - t->y +
	    (base - q->base + q->y) - (float)l.y0, bw, bh, t->opacity);
	for (y = l.y0, i = 0; y < l.y1; y++)
		for (k = l.x0; k < l.x1; k++, i++) {
			uint32_t *to = im->px + (size_t)y * (size_t)im->stride +
			    k;

			*to = over(*to, z.px[i], a.px[i] >> 24);
		}
	free(a.px);
	free(z.px);
}

static void
text(struct image *im, struct sight *s, const struct item *t, float ox,
    float oy)
{
	const struct piece *q = t->piece;
	const struct style *st = q->box->style;
	const char *p = q->box->text + q->start;
	float x = t->x + ox, base = q->base + t->y - q->y + oy, up =
	    st->font_size * 0.98f, high = st->font_size * 1.3f;
	uint32_t c = fainter(st->fill == COLOR_CURRENT ? st->color : st->fill,
	    t->opacity);
	int i, from, to;

	for (i = 0; i < s->nranges; i++)
		if (part_of(&s->range[i], t, &from, &to))
			fill(im, x + font_width(p, from, st), base - up,
			    font_width(p + from, to - from, st), high,
			    s->range[i].color);
	if (c >> 24 < 8 && st->clip_from != NULL)
		clipped(im, s, t, x, base, p);
	else
		font_draw(im, x, base, p, q->len, st, c);
	if (q->dots)
		font_draw(im, x + font_width(p, q->len, st), base,
		    "\xe2\x80\xa6", 3, st, c);
	if (st->deco_all != 0) {
		float thick = fmaxf(roundf(st->font_size / 15), 1);
		uint32_t d = fainter(st->deco_color, t->opacity);

		if (st->deco_all & DECO_UNDER)
			fill(im, x, base + fmaxf(roundf(st->font_size * 0.12f),
			    1) + 1, t->w, thick, d);
		if (st->deco_all & DECO_THROUGH)
			fill(im, x, base - st->font_size * 0.28f, t->w, thick,
			    d);
		if (st->deco_all & DECO_OVER)
			fill(im, x, base - st->font_size * 0.9f, t->w, thick,
			    d);
	}
}

/* ---- The page ---- */

static void
item_draw(struct image *im, struct sight *s, const struct item *t)
{
	float ox = t->fixed ? 0 : -s->x, oy = t->fixed ? 0 : -s->y;
	const struct style *st = t->box->style;
	struct limits l = limit(im, floorf(t->clip[0] + ox + 0.5f),
	    floorf(t->clip[1] + oy + 0.5f), floorf(t->clip[2] + ox + 0.5f),
	    floorf(t->clip[3] + oy + 0.5f));
	struct image part;
	struct round r;
	float w = t->w, h = t->h;

	if (l.x1 <= l.x0 || l.y1 <= l.y0)
		return;
	if (t->kind != ITEM_MARK && !st->shadow.on &&
	    st->blur == 0 && (t->y + oy > (float)l.y1 +
	    40 || t->y + h + oy < (float)l.y0 - 40 || t->x + ox > (float)l.x1 +
	    40 || t->x + w + ox < (float)l.x0 - 40))
		return;
	part = (struct image){ im->px + (size_t)l.y0 * (size_t)im->stride +
	    l.x0, l.x1 - l.x0, l.y1 - l.y0, im->stride };
	ox -= (float)l.x0;
	oy -= (float)l.y0;
	switch (t->kind) {
	case ITEM_BOX:
	case ITEM_AREA:
		r = round_of(st, t->x + ox, t->y + oy, w, h);
		if (t->kind == ITEM_AREA) {
			float b[4];

			/* Only the first piece has a left edge. */
			if (!t->piece->first)
				r.r[0] = r.r[3] = 0;
			if (!t->piece->last)
				r.r[1] = r.r[2] = 0;
			background(&part, s, st, &r, t->x + ox, t->y + oy, w,
			    h, t->opacity);
			memcpy(b, t->box->border, sizeof(b));
			if (!t->piece->first)
				b[LEFT] = 0;
			if (!t->piece->last)
				b[RIGHT] = 0;
			borders(&part, &r, b, st->border_color,
			    st->border_style, t->opacity);
			break;
		}
		if (st->shadow.on)
			shadow(&part, &r, st->shadow.x, st->shadow.y,
			    st->shadow.spread, st->shadow.blur, fainter(
			    st->shadow.color, t->opacity), true);
		if (st->blur > 0) {
			/* Like the shadow of itself */
			uint32_t c = middle_color(st);

			shadow(&part, &r, 0, 0, 0, st->blur * 2, fainter(c,
			    t->opacity), false);
			break;
		}
		background(&part, s, st, &r, t->x + ox + t->box->border[LEFT],
		    t->y + oy + t->box->border[TOP], w - t->box->border[LEFT] -
		    t->box->border[RIGHT], h - t->box->border[TOP] -
		    t->box->border[BOTTOM], t->opacity);
		borders(&part, &r, t->box->border, st->border_color,
		    st->border_style, t->opacity);
		break;
	case ITEM_THING:
		thing(&part, s, t, ox, oy);
		break;
	case ITEM_TEXT:
		text(&part, s, t, ox, oy);
		break;
	case ITEM_MARK:
		bullet(&part, t, t->x + ox, t->y + oy);
		break;
	}
}

void
paint(struct image *im, struct sight *s)
{
	const struct layout *l = s->l;
	struct round all = { 0, 0, (float)im->w, (float)im->h, { 0 }, false };
	int i;

	s->next = 0;
	fill_round(im, &all, s->dark ? 0xff1c1c1e : 0xffffffff);
	if (l == NULL)
		return;
	if (l->canvas_box != NULL) {
		const struct style *st = l->canvas_box->style;

		bool whole = st->nback > 0 && st->back[0].size == W_cover;

		background(im, s, st, &all, whole ? 0 : -s->x, whole ? 0 :
		    -s->y, whole ? all.x1 : fmaxf(l->w, all.x1), whole ?
		    all.y1 : fmaxf(l->h, all.y1), 1);
	}
	for (i = 0; i < l->nitems; i++)
		item_draw(im, s, &l->items[i]);
	/* A frame around what Tab went to */
	for (i = 0; s->focus != NULL && i < l->nitems; i++) {
		const struct item *t = &l->items[i];
		float ox = t->fixed ? 0 : -s->x, oy = t->fixed ? 0 : -s->y;
		struct round r;

		if (t->kind != ITEM_BOX || t->box->node != s->focus ||
		    t->box->made_up)
			continue;
		r = round_of(t->box->style, t->x + ox - 2, t->y + oy - 2, t->w +
		    4, t->h + 4);
		borders(im, &r, (float[]){ 2, 2, 2, 2 }, (uint32_t[]){
		    s->accent, s->accent, s->accent, s->accent }, (uint8_t[]){
		    W_solid, W_solid, W_solid, W_solid }, 1);
		return;
	}
	for (i = 0; s->focus != NULL && i < l->nitems; i++) {
		const struct item *t = &l->items[i];
		const struct node *n = t->box->node;
		float ox = t->fixed ? 0 : -s->x, oy = t->fixed ? 0 : -s->y;

		if (t->kind != ITEM_TEXT)
			continue;
		while (n != NULL && n != s->focus)
			n = n->parent;
		if (n != NULL)
			fill(im, t->x + ox, t->y + oy + t->h - 2, t->w, 2,
			    s->accent);
	}
}

struct item *
paint_at(const struct sight *s, float x, float y)
{
	int i;

	for (i = s->l != NULL ? s->l->nitems - 1 : -1; i >= 0; i--) {
		struct item *t = &s->l->items[i];
		float px = t->fixed ? x : x + s->x, py = t->fixed ? y : y +
		    s->y;

		if (t->kind != ITEM_MARK && px >= t->x && px < t->x + t->w &&
		    py >= t->y && py < t->y + t->h && px >= t->clip[0] && px <
		    t->clip[2] && py >= t->clip[1] && py < t->clip[3])
			return t;
	}
	return NULL;
}

bool
paint_spot(const struct sight *s, float x, float y, struct spot *spot)
{
	const struct item *best = NULL;
	float least = 1e30f, px = 0;
	int i;

	for (i = 0; s->l != NULL && i < s->l->nitems; i++) {
		const struct item *t = &s->l->items[i];
		float qx = t->fixed ? x : x + s->x, qy = t->fixed ? y : y +
		    s->y, dx, dy, d;

		if (t->kind != ITEM_TEXT || t->w <= 0)
			continue;
		dx = qx < t->x ? t->x - qx : qx > t->x + t->w ? qx - t->x -
		    t->w : 0;
		dy = qy < t->y ? t->y - qy : qy > t->y + t->h ? qy - t->y -
		    t->h : 0;
		d = dx + dy * 20;
		if (d < least) {
			least = d;
			best = t;
			px = qx;
			if (d == 0)
				break;
		}
	}
	if (best == NULL)
		return false;
	spot->text = best->text_order;
	spot->at = font_at(best->piece->box->text + best->piece->start,
	    best->piece->len, best->piece->box->style, px - best->x);
	return true;
}

struct item *
item_of_text(const struct layout *l, int k)
{
	int i;

	for (i = 0; i < l->nitems; i++)
		if (l->items[i].kind == ITEM_TEXT && l->items[i].text_order ==
		    k)
			return &l->items[i];
	return NULL;
}

void
paint_text(const struct layout *l, struct spot a, struct spot b,
    struct buf *out)
{
	const struct item *was = NULL;
	struct range g = { a, b, 0 };
	int i, from, to;

	buf_add(out, "", 0);
	/* They were numbered in the order that they're drawn in. */
	for (i = 0; i < l->nitems; i++) {
		const struct item *t = &l->items[i];

		if (t->kind != ITEM_TEXT || !part_of(&g, t, &from, &to))
			continue;
		if (was != NULL) {
			if (t->y > was->y + was->h * 0.6f || t->y < was->y -
			    1) {
				bool same_text = t->box == was->box &&
				    t->box->style->white_space == W_normal;

				/* A broken line is still one. */
				buf_char(out, same_text ? ' ' : '\n');
			} else if (t->x > was->x + was->w + 1)
				buf_char(out, t->x > was->x + was->w + 12 ?
				    '\t' : ' ');
		}
		buf_add(out, t->piece->box->text + t->piece->start + from,
		    (size_t)(to - from));
		was = t;
	}
}
