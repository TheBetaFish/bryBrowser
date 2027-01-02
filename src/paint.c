/* SPDX-License-Identifier: 0BSD */
#include "paint.h"
#include "jsmedia.h"
#include "blend.h"
#include "edit.h"
#include "font.h"
#include "letters.h"
#include "picture.h"
#include "seen.h"
#include "svgint.h"

#ifdef __SSE2__
#include <emmintrin.h>
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Rectangles, with round corners and all ---- */

struct round {
	float x0, y0, x1, y1;
	float r[4];		/* top left, and around */
	float down[4];		/* how high they are, or 0 for circles */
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
	struct round r = { .x0 = whole(x), .y0 = whole(y), .x1 = whole(x +
	    w), .y1 = whole(y + h) };

	return r;
}

/* How high a corner is */
static inline float
corner_down(const struct round *r, int i)
{
	return r->down[i] > 0 ? r->down[i] : r->r[i];
}

/* The largest corner, in any direction */
static float
round_most(const struct round *r)
{
	float most = 0;
	int i;

	for (i = 0; i < 4 && r->any; i++)
		most = fmaxf(most, fmaxf(r->r[i], r->down[i]));
	return most;
}

static void
round_fit(struct round *r)
{
	float w = r->x1 - r->x0, h = r->y1 - r->y0, by = 1;
	int i;

	for (i = 0; i < 4; i++) {
		int k = (i + 1) % 4;
		float side = i % 2 == 0 ? w : h, sum = i % 2 == 0 ? r->r[i] +
		    r->r[k] : corner_down(r, i) + corner_down(r, k);

		if (sum > side && sum > 0)
			by = fminf(by, fmaxf(side, 0) / sum);
	}
	r->any = false;
	for (i = 0; i < 4; i++) {
		r->r[i] *= by;
		r->down[i] *= by;
		r->any = r->any || r->r[i] > 0.5f;
	}
}

/* Make the corners smaller by what's between two edges, or larger. */
static void
round_by(struct round *r, const float *w, float sign)
{
	int i;

	for (i = 0; i < 4; i++) {
		float x = w[i == 0 || i == 3 ? LEFT : RIGHT] * sign, y = w[i <
		    2 ? TOP : BOTTOM] * sign, down;

		if (r->r[i] <= 0)
			continue;
		down = corner_down(r, i) + y;
		r->r[i] += x;
		if (r->r[i] <= 0 || down <= 0)
			r->r[i] = r->down[i] = 0;
		else
			r->down[i] = fabsf(down - r->r[i]) < 0.01f ? 0 : down;
	}
}

static struct round
round_of(const struct style *st, float x, float y, float w, float h)
{
	struct round r = round_new(x, y, w, h);
	int i;

	for (i = 0; i < 4; i++) {
		float across = len_px(st->radius[i], w), down = len_px(st->ovals
		    ? st->radius_down[i] : st->radius[i], h);

		if (across <= 0 || down <= 0)
			continue;
		r.r[i] = across;
		r.down[i] = fabsf(down - across) < 0.01f ? 0 : down;
	}
	round_fit(&r);
	return r;
}

/* The same without its border */
static struct round
round_within(struct round r, const float *w)
{
	r.x0 += w[LEFT];
	r.y0 += w[TOP];
	r.x1 -= w[RIGHT];
	r.y1 -= w[BOTTOM];
	round_by(&r, w, -1);
	round_fit(&r);
	return r;
}

/* About how far (dx, dy) is from an oval, with a and b from its middle */
static inline float
from_oval(float dx, float dy, float a, float b)
{
	float x = dx / a, y = dy / b, f = sqrtf(x * x + y * y), g;

	x /= a;
	y /= b;
	g = sqrtf(x * x + y * y);
	return g > 0 ? f * (f - 1) / g : -fminf(a, b);
}

/* How much of the pixel is inside, from 0 to 1 */
static float
inside(const struct round *r, int x, int y)
{
	float px = (float)x + 0.5f, py = (float)y + 0.5f, cx, cy, dx, dy, d,
	    v, u;
	int i;

	if (px < r->x0 || px > r->x1 || py < r->y0 || py > r->y1)
		return 0;
	if (!r->any)
		return 1;
	for (i = 0; i < 4; i++) {
		v = r->r[i];
		if (v <= 0)
			continue;
		u = corner_down(r, i);
		cx = i == 0 || i == 3 ? r->x0 + v : r->x1 - v;
		cy = i < 2 ? r->y0 + u : r->y1 - u;
		dx = i == 0 || i == 3 ? cx - px : px - cx;
		dy = i < 2 ? cy - py : py - cy;
		if (dx <= 0 || dy <= 0)
			continue;
		d = u != v ? 0.5f - from_oval(dx, dy, v, u) : v + 0.5f -
		    sqrtf(dx * dx + dy * dy);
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
	float edge = r->any ? round_most(r) + 1 : 0;
	int x, y, in0 = (int)fmaxf(ceilf(r->x0 + edge), (float)l.x0), in1 =
	    (int)fminf(floorf(r->x1 - edge), (float)l.x1);

	if (p >> 24 == 0)
		return;
	for (y = l.y0; y < l.y1; y++) {
		uint32_t *row = im->px + (size_t)y * (size_t)im->stride;
		bool ends = r->any && ((float)y < r->y0 + edge || (float)y >
		    r->y1 - edge - 1);

		if (!ends && l.x1 > l.x0)
			over_row(row + l.x0, p, 255, l.x1 - l.x0);
		/* Only the corners need a look at each pixel. */
		for (x = l.x0; x < l.x1 && ends; x++) {
			float c;

			if (x >= in0 && x < in1) {
				over_row(row + x, p, 255, in1 - x);
				x = in1 - 1;
				continue;
			}
			c = inside(r, x, y);
			if (c > 0)
				row[x] = over(row[x], p, (unsigned)(c * 255));
		}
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
	struct round in = round_within(*out, w);
	struct limits l = limit(im, out->x0, out->y0, out->x1, out->y1);
	int x, y, i;

	if (w[0] + w[1] + w[2] + w[3] <= 0)
		return;
	for (y = l.y0; y < l.y1; y++) {
		uint32_t *row = im->px + (size_t)y * (size_t)im->stride;
		float py = (float)y + 0.5f;
		float round = round_most(out);
		bool middle = py > in.y0 + round && py < in.y1 - round;

		for (x = l.x0; x < l.x1; x++) {
			float px = (float)x + 0.5f, c, d[4], best = 2, along;
			int side = -1;
			uint32_t k;

			if (middle && px > in.x0 && px < in.x1) {
				/* On to the other side, and never back */
				if (in.x1 >= (float)l.x1)
					break;
				if ((int)in.x1 - 1 > x)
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

/* How far x, y is from the edge; less than 0 is inside. */
static float
away(const struct round *r, float x, float y)
{
	int i = y < (r->y0 + r->y1) / 2 ? (x < (r->x0 + r->x1) / 2 ? 0 : 1) :
	    x < (r->x0 + r->x1) / 2 ? 3 : 2;
	float v = r->r[i], u = corner_down(r, i);
	float dx = fmaxf(r->x0 - x, x - r->x1) + v;
	float dy = fmaxf(r->y0 - y, y - r->y1) + u;
	float ox = fmaxf(dx, 0), oy = fmaxf(dy, 0);

	if (u != v)
		return dx > 0 && dy > 0 ? from_oval(dx, dy, v, u) : fmaxf(dx -
		    v, dy - u);
	return sqrtf(ox * ox + oy * oy) + fminf(fmaxf(dx, dy), 0) - v;
}

/* (1 - erf(v)) / 2, from a table */
static float
faded(float v)
{
	static float table[1025];
	static bool made;
	int i;

	if (!made) {
		for (i = 0; i < COUNT(table); i++)
			table[i] = (1 - erff((float)(i - 512) / 128)) / 2;
		made = true;
	}
	if (v <= -4 || v >= 4)
		return v < 0 ? 1 : 0;
	i = (int)(v * 128 + 512);
	v = v * 128 + 512 - (float)i;
	return table[i] * (1 - v) + table[i + 1] * v;
}

/* A shadow is the box, blurred. Its two directions are independent, but for
 * round corners. An inner one is all around a smaller box, inside r. */
static void
shadow(struct image *im, const struct round *r, const struct shadow *k,
    uint32_t color)
{
	float sigma = fmaxf(k->blur / 2, 0.01f), root = sigma * 1.41421f;
	float s = k->inside ? -k->spread : k->spread, blur = k->blur;
	struct round o = *r;
	struct limits l;
	uint32_t p = premultiply(color);
	float *across, edge = r->any ? round_most(r) + 1 : 1, turn, reach =
	    blur < 1 ? 1 : root * 2.2f + 1;
	bool round;
	int x, y;

	o.x0 += k->x - s;
	o.y0 += k->y - s;
	o.x1 += k->x + s;
	o.y1 += k->y + s;
	round_by(&o, (float[]){ s, s, s, s }, 1);
	if (p >> 24 == 0)
		return;
	if (o.x1 <= o.x0 || o.y1 <= o.y0) {
		if (k->inside)
			fill_round(im, r, color);
		return;
	}
	round_fit(&o);
	/* Where it's round the distance to the edge says it well enough,
	 * unless there's more blur than box. */
	turn = o.any ? round_most(&o) + 1 : 0;
	round = o.any && blur >= 1 && fminf(o.x1 - o.x0, o.y1 - o.y0) > blur *
	    1.5f;
	l = k->inside ? limit(im, r->x0, r->y0, r->x1, r->y1) : limit(im, o.x0
	    - blur * 1.3f, o.y0 - blur * 1.3f, o.x1 + blur * 1.3f, o.y1 + blur
	    * 1.3f);
	if (l.x1 <= l.x0 || l.y1 <= l.y0)
		return;
	across = xmalloc(sizeof(*across) * (size_t)(l.x1 - l.x0));
	for (x = l.x0; x < l.x1; x++)
		across[x - l.x0] = (erff(((float)x + 0.5f - o.x0) / root) -
		    erff(((float)x + 0.5f - o.x1) / root)) / 2;
	for (y = l.y0; y < l.y1; y++) {
		uint32_t *row = im->px + (size_t)y * (size_t)im->stride;
		float cy = (float)y + 0.5f, down = (erff((cy - o.y0) / root) -
		    erff((cy - o.y1) / root)) / 2;

		/* Nothing of it is seen below the box. */
		bool level = (float)y >= r->y0 + edge && (float)y < r->y1 -
		    edge;
		float side = level ? 1 : edge;
		int hide0 = (int)ceilf(r->x0 + side), hide1 = (int)floorf(
		    r->x1 - side);

		if (k->inside) {
			/* Deep inside there's nothing of an inner one. */
			float in = (float)y >= o.y0 + reach + turn && (float)y <
			    o.y1 - reach - turn - 1 ? reach : reach + turn;

			hide0 = (int)ceilf(fmaxf(o.x0 + in, (float)l.x0));
			hide1 = (int)floorf(fminf(o.x1 - in, (float)l.x1));
			if ((float)y < o.y0 + reach || (float)y >= o.y1 - reach
			    - 1)
				hide0 = hide1 = 0;
		} else if ((float)y < r->y0 + 1 || (float)y >= r->y1 - 1)
			hide0 = hide1 = 0;
		for (x = l.x0; x < l.x1; x++) {
			float c;

			if (x >= hide0 && x < hide1) {
				x = hide1 - 1;
				continue;
			}
			if (blur < 1)
				c = inside(&o, x, y);
			else if (round)
				c = faded(away(&o, (float)x + 0.5f, cy) /
				    root);
			else
				c = across[x - l.x0] * down;
			c = k->inside ? (1 - c) * inside(r, x, y) : c * (1 -
			    inside(r, x, y));
			if (c > 0.003f)
				row[x] = over(row[x], p, (unsigned)(c * 255));
		}
	}
	free(across);
}

static uint32_t
shadow_color(const struct shadow *s, const struct style *st, float opacity)
{
	return fainter(s->color == COLOR_CURRENT ? st->color : s->color,
	    opacity);
}

static void
shadows(struct image *im, const struct round *r, const struct style *st,
    bool inside, float opacity)
{
	int i;

	for (i = st->shadow != NULL ? st->shadow->n - 1 : -1; i >= 0; i--)
		if (st->shadow->s[i].inside == inside)
			shadow(im, r, &st->shadow->s[i], shadow_color(
			    &st->shadow->s[i], st, opacity));
}

/* How far they reach out of what they're for */
float
paint_reach(const struct shadows *s)
{
	float most = 0;
	int i;

	for (i = 0; s != NULL && i < s->n; i++)
		if (!s->s[i].inside)
			most = fmaxf(most, s->s[i].blur * 1.3f + fmaxf(
			    s->s[i].spread, 0) + fmaxf(fabsf(s->s[i].x), fabsf(
			    s->s[i].y)));
	return most;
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

/* Pixels at x, y, only where r is. Tiled if they're told to be. solid: nothing
 * shines through them. */
static void
pixels_draw(struct image *im, const uint32_t *px, int w, int h, float x,
    float y, bool tile_x, bool tile_y, const struct round *r, float opacity,
    bool solid)
{
	struct limits l = limit(im, r->x0, r->y0, r->x1, r->y1);
	int ox = (int)whole(x), oy = (int)whole(y), i, k;
	unsigned most = (unsigned)(opacity * 255 + 0.5f);
	float edge = r->any ? round_most(r) + 1 : 0;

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

		bool ends = r->any && ((float)k < r->y0 + edge || (float)k >
		    r->y1 - edge - 1);

		for (i = l.x0; i < l.x1 && !ends; at = 0) {
			int many = l.x1 - i < w - at ? l.x1 - i : w - at;

			if (solid && most == 255)
				memcpy(row + i, from + at, (size_t)many * 4);
			else
				over_pixels(row + i, from + at, most, many);
			i += many;
		}
		if (!ends)
			continue;
		for (i = l.x0; i < l.x1; i++) {
			unsigned c = (unsigned)((float)most * inside(r, i, k));

			if (c > 0)
				row[i] = over(row[i], from[at], c);
			if (++at == w)
				at = 0;
		}
	}
}

/* Large gradients that aren't simply up or down: they mostly stay the same, and
 * it takes long to work one out. */
struct wash {
	uint32_t *steps, *px;
	int w, h;
	float v[9];
	unsigned used;
};

/* How a gradient goes on: v[0] and v[1] are from its middle to the first pixel,
 * v[2] is its kind, and v[3] and v[4] how fast it goes. v[5] and v[6] are for
 * those that begin again. Returns where a place is between its ends. */
enum { GO_STRAIGHT, GO_OUT, GO_AROUND };

static inline float
wash_at(const float *v, float a, float b)
{
	float t;

	if (v[2] == GO_STRAIGHT)
		t = a * v[3] + b * v[4] + 0.5f;
	else if (v[2] == GO_OUT) {
		a *= v[3];
		b *= v[4];
		t = sqrtf(a * a + b * b);
	} else {
		t = atan2f(a, -b) / (2 * (float)M_PI) - v[3];
		t -= floorf(t);
	}
	if (v[6] != 0) {
		t = (t - v[5]) / v[6];
		t -= floorf(t);
	}
	return t;
}

static inline uint32_t
step_at(const uint32_t *steps, float t)
{
	return steps[t <= 0 ? 0 : t >= 1 ? 1023 : (int)(t * 1023)];
}

static const uint32_t *
wash_of(const uint32_t *steps, const float *v, int w, int h)
{
	static struct wash all[6];
	static unsigned now;
	struct wash *k = &all[0];
	size_t size = 1024 * sizeof(*steps);
	int i, x, y;

	for (i = 0; i < COUNT(all); i++) {
		if (all[i].px != NULL && all[i].w == w && all[i].h == h &&
		    memcmp(all[i].v, v, sizeof(all[i].v)) == 0 && memcmp(
		    all[i].steps, steps, size) == 0) {
			all[i].used = ++now;
			return all[i].px;
		}
		if (all[i].used < k->used)
			k = &all[i];
	}
	free(k->px);
	free(k->steps);
	k->steps = xmalloc(size);
	memcpy(k->steps, steps, size);
	memcpy(k->v, v, sizeof(k->v));
	k->w = w;
	k->h = h;
	k->used = ++now;
	k->px = xmalloc((size_t)w * (size_t)h * 4);
	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++)
			k->px[(size_t)y * (size_t)w + (size_t)x] = step_at(
			    steps, wash_at(v, (float)x + v[0], (float)y +
			    v[1]));
	return k->px;
}

/* How far a radial one reaches, across and down. (x, y) is its middle. */
static void
gradient_size(const struct gradient *g, float x, float y, float w, float h,
    float *rx, float *ry)
{
	float near_x = fminf(fabsf(x), fabsf(w - x)), near_y = fminf(fabsf(y),
	    fabsf(h - y)), far_x = fmaxf(fabsf(x), fabsf(w - x)), far_y =
	    fmaxf(fabsf(y), fabsf(h - y));
	bool near = g->up_to == UP_TO_NEAR_SIDE || g->up_to ==
	    UP_TO_NEAR_CORNER, corner = g->up_to == UP_TO_FAR_CORNER ||
	    g->up_to == UP_TO_NEAR_CORNER;
	float a = near ? near_x : far_x, b = near ? near_y : far_y;

	if (g->up_to == UP_TO_THIS) {
		a = len_px(g->w, w);
		b = len_px(g->h, h);
	} else if (g->circle)
		a = b = corner ? sqrtf(a * a + b * b) : near ? fminf(a, b) :
		    fmaxf(a, b);
	else if (corner) {
		a *= 1.41421356f;
		b *= 1.41421356f;
	}
	*rx = fmaxf(a, 0.01f);
	*ry = fmaxf(b, 0.01f);
}

/* The 1024 colors that it goes through. from and all: if it begins again, what
 * part of it does. len is how long it is in pixels. */
static uint32_t *
gradient_steps(const struct gradient *g, float len, float *from, float *all)
{
	uint32_t *steps, color[COUNT(g->stop)];
	float at[COUNT(g->stop)], v;
	int n = g->n, i, k, j;

	*from = *all = 0;
	for (i = 0; i < n; i++) {
		at[i] = g->stop[i].at.word == W_length ? len_px(g->stop[i].at,
		    len) / len : i == 0 ? 0 : i == n - 1 ? 1 : -1e9f;
		color[i] = premultiply(g->stop[i].color);
	}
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
	for (i = 1; i < n - 1; i++)
		if (g->stop[i].hint)
			color[i] = blend(color[i - 1], color[i + 1], 0.5f);
	if (g->again && at[n - 1] > at[0]) {
		/* What's between the first and the last, over and over */
		*from = at[0];
		*all = at[n - 1] - at[0];
		for (i = 0; i < n; i++)
			at[i] = (at[i] - *from) / *all;
	}
	steps = xmalloc(sizeof(*steps) * 1024);
	for (i = 0, k = 0; i < 1024; i++) {
		float t = (float)i / 1023;

		while (k < n - 1 && at[k + 1] <= t)
			k++;
		if (t <= at[0])
			steps[i] = color[0];
		else if (k >= n - 1)
			steps[i] = color[n - 1];
		else {
			v = fminf(fmaxf((t - at[k]) / (at[k + 1] - at[k]), 0),
			    1);
			steps[i] = g->space == MIX_IN_RGB || g->stop[k].hint ||
			    g->stop[k + 1].hint ? blend(color[k], color[k + 1],
			    v) : premultiply(css_blend(g->space, g->stop[k].color,
			    g->stop[k + 1].color, 1 - v, v));
		}
	}
	return steps;
}

static void
gradient_draw(struct image *im, const struct round *r, const struct gradient *g,
    float x, float y, float w, float h, float opacity)
{
	struct limits l = limit(im, r->x0, r->y0, r->x1, r->y1);
	uint32_t *steps;
	float a = g->angle * (float)M_PI / 180, dx = sinf(a), dy = -cosf(a),
	    len, mx = w / 2, my = h / 2, v[9] = { 0 };
	int i, k;

	if (g->radial || g->conic) {
		mx = len_px(g->x, w);
		my = len_px(g->y, h);
	}
	if (g->radial) {
		gradient_size(g, mx, my, w, h, &dx, &dy);
		len = dx;
		v[2] = GO_OUT;
		v[3] = 1 / dx;
		v[4] = 1 / dy;
	} else if (g->conic) {
		len = 1;
		v[2] = GO_AROUND;
		v[3] = g->angle / 360;
	} else {
		if (g->to_x != 0 || g->to_y != 0) {
			/* The color of the middle goes corner to corner. */
			dx = (float)g->to_x * h;
			dy = (float)g->to_y * w;
			len = sqrtf(dx * dx + dy * dy);
			if (len > 0) {
				dx /= len;
				dy /= len;
			}
		}
		len = fabsf(w * dx) + fabsf(h * dy);
		if (len <= 0)
			return;
		v[2] = GO_STRAIGHT;
		v[3] = dx / len;
		v[4] = dy / len;
	}
	steps = gradient_steps(g, len, &v[5], &v[6]);
	if ((v[2] != GO_STRAIGHT || fabsf(dx) >= 1e-6f) && w * h > 64 * 64 &&
	    w * h < 1 << 21 && w < 4096 && h < 4096 && (float)(l.x1 - l.x0) *
	    (float)(l.y1 - l.y0) > w * h / 3) {
		float left = floorf(x), high = floorf(y);
		int many_w = (int)ceilf(x + w - left), many_h = (int)ceilf(y +
		    h - high);

		v[0] = left + 0.5f - x - mx;
		v[1] = high + 0.5f - y - my;
		pixels_draw(im, wash_of(steps, v, many_w, many_h), many_w,
		    many_h, left, high, false, false, r, opacity,
		    false);
		free(steps);
		return;
	}
	for (k = l.y0; k < l.y1; k++) {
		uint32_t *row = im->px + (size_t)k * (size_t)im->stride;
		float down = (float)k + 0.5f - y - my;

		/* Up or down, a row is all the same. */
		if (v[2] == GO_STRAIGHT && fabsf(dx) < 1e-6f && !r->any) {
			if (l.x1 > l.x0)
				over_row(row + l.x0, step_at(steps, wash_at(v,
				    0, down)), (unsigned)(opacity * 255 + 0.5f),
				    l.x1 - l.x0);
			continue;
		}
		for (i = l.x0; i < l.x1; i++) {
			float c = opacity;

			if (r->any)
				c *= inside(r, i, k);
			if (c > 0)
				row[i] = over(row[i], step_at(steps, wash_at(v,
				    (float)i + 0.5f - x - mx, down)),
				    (unsigned)(c * 255 + 0.5f));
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
		pw = whole(pw);
		ph = whole(ph);
		if (pw < 1 || ph < 1 || pw * ph > 16e6f)
			return;
		px = xcalloc((size_t)pw * (size_t)ph, 4);
		t = (struct image){ px, (int)pw, (int)ph, (int)pw };
		all = round_new(0, 0, pw, ph);
		gradient_draw(&t, &all, &g, 0, 0, pw, ph, 1);
		pixels_draw(im, px, t.w, t.h, x + len_px(k->x, w - pw), y +
		    len_px(k->y, h - ph), k->repeat == W_repeat || k->repeat ==
		    W_repeat_x, k->repeat == W_repeat || k->repeat ==
		    W_repeat_y, r, opacity, false);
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
	pw = whole(pw);
	ph = whole(ph);
	if (pw < 1 || ph < 1 || pw > 20000 || ph > 20000)
		return;
	picture_crisp = st->crisp == W_pixelated || st->crisp == W_crisp_edges;
	pixels_draw(im, pixels(s, p, (int)pw, (int)ph, st->color), (int)pw,
	    (int)ph, x + len_px(k->x, w - pw), y + len_px(k->y, h - ph),
	    k->repeat == W_repeat || k->repeat == W_repeat_x, k->repeat ==
	    W_repeat || k->repeat == W_repeat_y, r, opacity, p->film);
	picture_crisp = false;
}

/* Its pictures mix with each other, and the color below them. */
static void
background_mixed(struct image *im, struct sight *s, const struct style *st,
    const struct round *r, float x, float y, float w, float h, float opacity)
{
	struct limits l = limit(im, r->x0, r->y0, r->x1, r->y1);
	int many_w = l.x1 - l.x0, many_h = l.y1 - l.y0, i, k, n;
	size_t size;
	uint32_t *all, *one;
	struct image to;
	struct round here = *r;
	struct span names, name;
	enum blend how[32];

	if (many_w <= 0 || many_h <= 0)
		return;
	size = (size_t)many_w * (size_t)many_h;
	all = xcalloc(size, 4);
	one = xmalloc(size * 4);
	here.x0 -= (float)l.x0;
	here.x1 -= (float)l.x0;
	here.y0 -= (float)l.y0;
	here.y1 -= (float)l.y0;
	names = (struct span){ st->bg_mixed, strlen(st->bg_mixed) };
	for (n = 0; n < COUNT(how) && span_next(&names, &name, ','); n++)
		how[n] = blend_named(name.s, name.n);
	to = (struct image){ all, many_w, many_h, many_w };
	fill_round(&to, &here, st->bg);
	to.px = one;
	for (i = st->nback - 1; i >= 0; i--) {
		memset(one, 0, size * 4);
		back_draw(&to, s, st, &st->back[i], &here, x - (float)l.x0, y -
		    (float)l.y0, w, h, 1);
		blend_pixels(n > 0 ? how[i % n] : BLEND_NOT, all, one, 255,
		    (int)size);
	}
	for (k = 0; k < many_h; k++)
		over_pixels(im->px + (size_t)(l.y0 + k) * (size_t)im->stride +
		    l.x0, all + (size_t)k * (size_t)many_w, (unsigned)(opacity *
		    255 + 0.5f), many_w);
	free(all);
	free(one);
}

/* background-clip: it ends before the border, or the space within that. */
static struct round
back_within(const struct round *r, const struct box *b, enum word clip)
{
	float by[4];
	int i;

	for (i = 0; i < 4; i++)
		by[i] = clip == W_border_box ? 0 : b->border[i] + (clip ==
		    W_content_box ? b->padding[i] : 0);
	return round_within(*r, by);
}

static void
background(struct image *im, struct sight *s, const struct style *st,
    const struct round *r, float x, float y, float w, float h, float opacity,
    const struct box *b)
{
	int i;

	if (st->bg_clip == W_text || s->bare)
		return;
	if (st->bg_mixed != NULL && st->nback > 0 && strcmp(st->bg_mixed,
	    "normal") != 0) {
		background_mixed(im, s, st, r, x, y, w, h, opacity);
		return;
	}
	if (st->bg_clip != W_border_box && b != NULL) {
		struct round in = back_within(r, b, st->bg_clip);

		fill_round(im, &in, fainter(st->bg, opacity));
	} else
		fill_round(im, r, fainter(st->bg, opacity));
	for (i = st->nback - 1; i >= 0; i--) {
		const struct back *k = &st->back[i];
		struct round in = b != NULL && k->clip != W_border_box ?
		    back_within(r, b, k->clip) : *r;
		float e[4] = { 0, 0, 0, 0 };
		int j;

		if (in.x1 <= in.x0 || in.y1 <= in.y0)
			continue;
		if (k->still && !s->lost && b != NULL) {
			back_draw(im, s, st, k, &in, s->still_x, s->still_y,
			    s->view_w, s->view_h, opacity);
			continue;
		}
		for (j = 0; j < 4 && b != NULL; j++)
			e[j] = k->origin == W_border_box ? -b->border[j] :
			    k->origin == W_content_box ? b->padding[j] : 0;
		back_draw(im, s, st, k, &in, x + e[LEFT], y + e[TOP], w -
		    e[LEFT] - e[RIGHT], h - e[TOP] - e[BOTTOM], opacity);
	}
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
	} else if (fit != W_fill) {
		by = fit == W_cover ? fmaxf(w / (float)p->w, h / (float)p->h) :
		    fminf(w / (float)p->w, h / (float)p->h);
		pw = (float)p->w * by;
		ph = (float)p->h * by;
	}
	x += len_px(st->spot.x, w - pw);
	y += len_px(st->spot.y, h - ph);
	/* Its edges, on whole pixels */
	pw = whole(x + pw) - whole(x);
	ph = whole(y + ph) - whole(y);
	if (pw < 1 || ph < 1 || pw > 30000 || ph > 30000)
		return;
	picture_crisp = st->crisp == W_pixelated || st->crisp == W_crisp_edges;
	pixels_draw(im, pixels(s, p, (int)pw, (int)ph, st->color), (int)pw,
	    (int)ph, x, y, false, false, r, opacity, p->film);
	picture_crisp = false;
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

/* The place of a frame, on its way to the window: in parts that are drawn by
 * themselves, it's not known yet where on the page that is. */
struct hole {
	struct node *node;
	float w, h;			/* how large its page is */
	struct round r;
	float clip[4], opacity, zoom;
};
struct holes { struct hole p[16]; int n; };

/* Take out what's drawn there. */
static void
cut_out(struct image *im, struct sight *s, const struct hole *o)
{
	struct places *all = s->places;
	struct limits l = limit(im, fmaxf(o->clip[0], o->r.x0), fmaxf(
	    o->clip[1], o->r.y0), fminf(o->clip[2], o->r.x1), fminf(
	    o->clip[3], o->r.y1));
	struct place *p;
	int x, y, i;

	if (l.x1 <= l.x0 || l.y1 <= l.y0 || all->n == COUNT(all->p))
		return;
	for (i = 0; i < all->n; i++)
		if (all->p[i].node == o->node)
			return;
	p = &all->p[all->n++];
	*p = (struct place){ o->node, (int)o->r.x0, (int)o->r.y0, (int)whole(
	    o->w), (int)whole(o->h), { l.x0, l.y0, l.x1, l.y1 }, im->px[
	    (size_t)((l.y0 + l.y1) / 2) * (size_t)im->stride + (size_t)((l.x0 +
	    l.x1) / 2)], o->zoom };
	for (y = l.y0; y < l.y1; y++) {
		uint32_t *row = im->px + (size_t)y * (size_t)im->stride;

		if (!o->r.any && o->opacity > 0.998f) {
			memset(row + l.x0, 0, (size_t)(l.x1 - l.x0) * 4);
			continue;
		}
		for (x = l.x0; x < l.x1; x++)
			row[x] = over(0, row[x], (unsigned)((1 - inside(&o->r,
			    x, y) * o->opacity) * 255 + 0.5f));
	}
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
	    0.55f), accent = fainter(st->accent != 0 ? st->accent : s->accent,
	    o);
	/* On it */
	uint32_t bright = (st->accent != 0 && ((st->accent >> 16 & 255) * 54 +
	    (st->accent >> 8 & 255) * 183 + (st->accent & 255) * 19) / 256 >
	    170) ? 0xff000000 : 0xffffffff;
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
	in.x0 = fmaxf(in.x0, whole(x));
	in.y0 = fmaxf(in.y0, whole(y));
	in.x1 = fminf(in.x1, whole(x + w));
	in.y1 = fminf(in.y1, whole(y + h));
	round_fit(&in);
	switch (n->tag) {
	case TAG_video:
	case TAG_audio:
		if (n->pic != NULL && n->tag == TAG_video)
			picture_fit(im, s, n->pic, st, &in, x, y, w, h, o);
		media_bar(im, n, st, x, y, w, h, s->zoom, o);
		return;
	case TAG_canvas:
		if (n->pic != NULL)
			picture_fit(im, s, n->pic, st, &in, x, y, w, h, o);
		return;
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
		r.x1 = r.x0 + whole((r.x1 - r.x0) * fminf(fmaxf(v, 0), 1));
		if (r.x1 > r.x0)
			fill_round(im, &r, accent);
		return;
	case TAG_iframe:
		if (s->places != NULL && !s->places->there(n))
			return;
		if (s->places != NULL) {
			/* From the part that isn't cut off to the whole */
			struct hole hole = { n, w, h, in, { 0, 0, 0, 0 }, o, 1 };
			float dx = (t->fixed ? -s->fixed_x : -s->x) - ox, dy =
			    (t->fixed ? -s->fixed_y : -s->y) - oy;
			struct image all = *im;

			hole.r.x0 += dx;
			hole.r.x1 += dx;
			hole.r.y0 += dy;
			hole.r.y1 += dy;
			hole.clip[0] = floorf(t->clip[0] + ox + dx + HALF);
			hole.clip[1] = floorf(t->clip[1] + oy + dy + HALF);
			hole.clip[2] = floorf(t->clip[2] + ox + dx + HALF);
			hole.clip[3] = floorf(t->clip[3] + oy + dy + HALF);
			if (s->holes != NULL) {
				if (s->holes->n < COUNT(s->holes->p))
					s->holes->p[s->holes->n++] = hole;
				return;
			}
			all.px -= (ptrdiff_t)dy * im->stride + (ptrdiff_t)dx;
			all.w += (int)dx;
			all.h += (int)dy;
			cut_out(&all, s, &hole);
			return;
		}
		/* fallthrough */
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

		if (st->appearance == W_none)
			break;		/* The page draws it. */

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
			fill_round(im, &k, bright);
		} else if (f->checked)
			mark(im, "M18 52L30 40 43 54 71 24 83 36 43 78z", k.x0,
			    k.y0, q, bright);
		break;
	}
	case FIELD_SELECT:
		text = options_text(n);
		v = st->font_size;
		words(im, x, y, w - (st->appearance == W_none ? 0 : v), h,
		    text, st, ink, false);
		free(text);
		if (st->appearance != W_none)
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
		edit_hint = n->looks[LOOK_HINT];
		if (edit_hint != NULL)
			soft = fainter(edit_hint->color, o *
			    edit_hint->opacity);
		edit_draw(im, &f->edit, x, y, w, h, st, ink, n->looks[
		    LOOK_CHOSEN] != NULL && n->looks[LOOK_CHOSEN]->bg >> 24 > 0
		    ? n->looks[LOOK_CHOSEN]->bg : fainter(s->accent, 0.35f),
		    focus && s->cursor, node_attr(n, "placeholder"), soft);
		edit_hint = NULL;
		break;
	}
	if (focus && !st->outline_said) {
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
	struct node *n = t->box->node;
	const struct style *own = n != NULL ? n->looks[LOOK_MARKER] : NULL,
	    *st = own != NULL ? own : t->box->style;
	uint32_t c = fainter(st->color, t->opacity);
	float s = st->font_size, d = fmaxf(whole(s * 0.36f), 3);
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
	if (own != NULL && own->content != NULL) {
		struct span all = { own->content, strlen(own->content) }, one;
		struct buf b = { 0 };

		buf_add(&b, "", 0);
		while (span_next(&all, &one, ' ')) {
			char *q;

			if (*one.s == '/')
				break;
			if (*one.s == '"' || *one.s == '\'') {
				q = css_string(one);
				buf_str(&b, q);
				free(q);
			} else if (starts(one.s, "counter(")) {
				number_text(st->list_type == W_disc ? W_decimal
				    : st->list_type, t->box->number, text,
				    sizeof(text));
				buf_str(&b, text);
			}
		}
		font_draw(im, x - font_width(b.p, (int)b.n, st), y, b.p,
		    (int)b.n, st, c);
		buf_free(&b);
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
	    (base - q->base + q->y) - (float)l.y0, bw, bh, t->opacity, NULL);
	for (y = l.y0, i = 0; y < l.y1; y++)
		for (k = l.x0; k < l.x1; k++, i++) {
			uint32_t *to = im->px + (size_t)y * (size_t)im->stride +
			    k;

			*to = over(*to, z.px[i], a.px[i] >> 24);
		}
	free(a.px);
	free(z.px);
}

struct sheet_of_paper {
	struct sheet_of_paper *next;
	int item, w, h;
	float x, y;		/* on the page */
	uint32_t *px;		/* already multiplied by how much is there */
	bool kept;		/* it isn't ours, see seen.h */
	struct holes holes;	/* from its own corner */
};

/* The four parts of a pixel, with room to add many up */
typedef uint32_t four_sums __attribute__((vector_size(16)));

#ifdef __SSE2__
static inline four_sums
parts_of(uint32_t c)
{
	__m128i none = _mm_setzero_si128();

	return (four_sums)_mm_unpacklo_epi16(_mm_unpacklo_epi8(
	    _mm_cvtsi32_si128((int)c), none), none);
}

static inline uint32_t
whole_of(four_sums v)
{
	__m128i half = _mm_packs_epi32((__m128i)v, (__m128i)v);

	return (uint32_t)_mm_cvtsi128_si32(_mm_packus_epi16(half, half));
}
#else
static inline four_sums
parts_of(uint32_t c)
{
	return (four_sums){ c & 255, c >> 8 & 255, c >> 16 & 255, c >> 24 };
}

static inline uint32_t
whole_of(four_sums v)
{
	return v[0] | v[1] << 8 | v[2] << 16 | v[3] << 24;
}
#endif

static inline uint32_t
shared(four_sums sum, uint32_t by)
{
	return whole_of(sum * by >> 24);
}

/* Each pixel becomes what's around it on average: "by" of them to both sides.
 * Three times, that's nearly a round blur. */
static void
blur_across(uint32_t *px, int w, int h, int by)
{
	uint32_t *copy = xmalloc(sizeof(*copy) * (size_t)w), share =
	    (1u << 24) / (uint32_t)(by * 2 + 1);
	int i, y;

	for (y = 0; y < h; y++, px += w) {
		four_sums sum = { 0 };

		memcpy(copy, px, sizeof(*copy) * (size_t)w);
		for (i = 0; i < by && i < w; i++)
			sum += parts_of(copy[i]);
		sum += (uint32_t)by;
		for (i = 0; i < w; i++) {
			if (i + by < w)
				sum += parts_of(copy[i + by]);
			if (i - by - 1 >= 0)
				sum -= parts_of(copy[i - by - 1]);
			px[i] = shared(sum, share);
		}
	}
	free(copy);
}

/* The same down, but row by row: going down each column takes much longer. */
static void
blur_down(uint32_t *px, int w, int h, int by)
{
	int keep = by + 1, y, i;
	uint32_t *copy = xmalloc(sizeof(*copy) * (size_t)w * (size_t)keep),
	    share = (1u << 24) / (uint32_t)(by * 2 + 1);
	four_sums *sum = xmalloc(sizeof(*sum) * (size_t)w);

	for (i = 0; i < w; i++)
		sum[i] = (four_sums){ 0 } + (uint32_t)by;
	for (y = 0; y < by && y < h; y++)
		for (i = 0; i < w; i++)
			sum[i] += parts_of(px[(size_t)y * (size_t)w +
			    (size_t)i]);
	for (y = 0; y < h; y++) {
		uint32_t *row = px + (size_t)y * (size_t)w, *old = copy +
		    (size_t)(y % keep) * (size_t)w;
		const uint32_t *in = y + by < h ? row + (size_t)by * (size_t)w :
		    NULL;

		if (y >= keep)
			for (i = 0; i < w; i++)
				sum[i] -= parts_of(old[i]);
		if (in != NULL)
			for (i = 0; i < w; i++)
				sum[i] += parts_of(in[i]);
		memcpy(old, row, sizeof(*old) * (size_t)w);
		for (i = 0; i < w; i++)
			row[i] = shared(sum[i], share);
	}
	free(sum);
	free(copy);
}

static void
blur_whole(uint32_t *px, int w, int h, float by)
{
	int r = (int)(by * 0.94f + 0.5f), i;

	for (i = 0; i < 3 && r > 0; i++) {
		blur_across(px, w, h, r);
		blur_down(px, w, h, r);
	}
}

/* Each "step" by "step" pixels as one */
static void
made_small(const struct sheet_of_paper *p, int step, uint32_t *to, int w,
    int h)
{
	int x, y, i, k;

	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++) {
			four_sums sum = { 0 };
			int high = p->h - y * step, wide = p->w - x * step;

			high = high < step ? high : step;
			wide = wide < step ? wide : step;
			for (i = 0; i < high; i++)
				for (k = 0; k < wide; k++)
					sum += parts_of(p->px[(size_t)(y *
					    step + i) * (size_t)p->w +
					    (size_t)(x * step + k)]);
			sum += (uint32_t)(high * wide / 2);
			*to++ = whole_of(sum / (uint32_t)(high * wide));
		}
}

/* Which two of the small ones a pixel is between, and how far (of 256) */
static int
small_at(int at, int step, int n, int *next)
{
	int far = (at * 2 + 1 - step) * 128 / step, i = far >> 8;

	*next = i + 1 < 0 ? 0 : i + 1 < n ? i + 1 : n - 1;
	return (i < 0 ? 0 : i) << 8 | (far & 255);
}

static void
made_large(const uint32_t *from, int w, int h, int step,
    struct sheet_of_paper *p)
{
	/* Times 128, so that it still fits into 16 bits with a sign */
	int16_t (*row)[4] = xmalloc(sizeof(*row) * (size_t)w);
	int x, y, next, at, k;
	struct { int a, b; int16_t f[8]; } *where = xmalloc(sizeof(*where) *
	    (size_t)p->w);

	for (x = 0; x < p->w; x++) {
		at = small_at(x, step, w, &where[x].b);
		where[x].a = at >> 8;
		for (k = 0; k < 8; k += 2) {
			where[x].f[k] = (int16_t)(256 - (at & 255));
			where[x].f[k + 1] = (int16_t)(at & 255);
		}
	}
	for (y = 0; y < p->h; y++) {
		uint32_t *to = p->px + (size_t)y * (size_t)p->w;
		const uint32_t *a, *b;
		int f;

		at = small_at(y, step, h, &next);
		a = from + (size_t)(at >> 8) * (size_t)w;
		b = from + (size_t)next * (size_t)w;
		f = at & 255;
		for (x = 0; x < w; x++)
			for (k = 0; k < 4; k++)
				row[x][k] = (int16_t)(((int)(a[x] >> k * 8 &
				    255) * (256 - f) + (int)(b[x] >> k * 8 &
				    255) * f) >> 1);
		for (x = 0; x < p->w; x++) {
			const int16_t *c = row[where[x].a], *d = row[where[
			    x].b], *by = where[x].f;
#ifdef __SSE2__
			__m128i v = _mm_madd_epi16(_mm_unpacklo_epi16(
			    _mm_loadl_epi64((const __m128i *)(const void *)c),
			    _mm_loadl_epi64((const __m128i *)(const void *)d)),
			    _mm_loadu_si128((const __m128i *)(const void *)
			    by));

			to[x] = whole_of((four_sums)_mm_srli_epi32(
			    _mm_add_epi32(v, _mm_set1_epi32(1 << 14)), 15));
#else
			to[x] = 0;
			for (k = 0; k < 4; k++)
				to[x] |= (uint32_t)((c[k] * by[0] + d[k] *
				    by[1] + (1 << 14)) >> 15) << k * 8;
#endif
		}
	}
	free(where);
	free(row);
}

/* A wide blur leaves nothing small to be seen, so a smaller copy will do. */
static void
blur(struct sheet_of_paper *p, float by)
{
	int step = by >= 16 ? 4 : by >= 6 ? 2 : 1, w, h;
	uint32_t *px;

	if (step == 1) {
		blur_whole(p->px, p->w, p->h, by);
		return;
	}
	w = (p->w + step - 1) / step;
	h = (p->h + step - 1) / step;
	px = xmalloc(sizeof(*px) * (size_t)w * (size_t)h);
	made_small(p, step, px, w, h);
	blur_whole(px, w, h, by / (float)step);
	made_large(px, w, h, step, p);
	free(px);
}

/* One line under, through or over text. along: where it is on the page, so that
 * dots and waves go on from one piece to the next */
static void
text_line(struct image *im, enum word way, float x, float y, float w,
    float thick, float along, uint32_t color)
{
	float step, i;
	struct limits l;
	int k;

	switch (way) {
	case W_double_:
		fill(im, x, y, w, thick, color);
		fill(im, x, y + thick * 2, w, thick, color);
		break;
	case W_dotted:
	case W_dashed:
		step = way == W_dotted ? thick * 2 : thick * 4;
		for (i = -fmodf(fabsf(along), step); i < w; i += step) {
			float a = fmaxf(i, 0), b = fminf(i + (way == W_dotted ?
			    thick : thick * 2.5f), w);
			struct round dot = round_new(whole(x + i), whole(y),
			    thick, thick);

			if (x + b < 0 || x + a > (float)im->w || b <= a)
				continue;
			if (way == W_dotted && thick > 2) {
				dot.r[0] = dot.r[1] = dot.r[2] = dot.r[3] =
				    thick / 2;
				round_fit(&dot);
				fill_round(im, &dot, color);
			} else
				fill(im, x + a, y, b - a, thick, color);
		}
		break;
	case W_wavy:
		l = limit(im, x, y - thick * 3, x + w, y + thick * 4);
		step = thick * 2 + 2;		/* half of a wave */
		for (k = l.x0; k < l.x1; k++) {
			float at = ((float)k + 0.5f - x + along) * (float)M_PI /
			    step, mid = y + thick / 2 + sinf(at) * (thick +
			    0.5f), half = thick * 0.5f * sqrtf(1 + cosf(at) *
			    cosf(at) * 0.6f);
			int j;

			for (j = l.y0; j < l.y1; j++) {
				float in = fminf((float)j + 1, mid + half) -
				    fmaxf((float)j, mid - half);

				if (in > 0)
					im->px[(size_t)j * (size_t)im->stride +
					    (size_t)k] = blend(im->px[(size_t)j
					    * (size_t)im->stride + (size_t)k],
					    over(im->px[(size_t)j *
					    (size_t)im->stride + (size_t)k],
					    premultiply(color), 255), fminf(in,
					    1));
			}
		}
		break;
	default:
		fill(im, x, y, w, thick, color);
	}
}

/* Lines under, through and over text */
static void
text_lines(struct image *im, const struct item *t, float x, float base,
    uint32_t color)
{
	const struct style *st = t->piece->box->style;
	float thick = len_is(st->deco_thick) ? whole(len_px(st->deco_thick,
	    st->font_size)) : whole(st->font_size / 15), y;

	thick = fmaxf(thick, 1);
	if (st->deco_all & DECO_UNDER) {
		y = len_is(st->deco_off) ? whole(st->font_size * 0.06f +
		    len_px(st->deco_off, st->font_size)) : fmaxf(whole(
		    st->font_size * 0.12f), 1) + 1;
		text_line(im, st->deco_style, x, base + y, t->w, thick, t->x,
		    color);
	}
	if (st->deco_all & DECO_THROUGH)
		text_line(im, st->deco_style, x, base - st->font_size * 0.28f,
		    t->w, thick, t->x, color);
	if (st->deco_all & DECO_OVER)
		text_line(im, st->deco_style, x, base - st->font_size * 0.9f,
		    t->w, thick, t->x, color);
}

/* A blurred copy of some letters: how much of each pixel it covers. Pages move
 * all the time, and mostly these stay the same, so they're kept. */
struct haze {
	char *text;
	int n;
	const struct faces *faces;
	float size, letter, wide, blur, thick;
	int turn, shift, lines;
	bool bold, italic, mono;
	int x, y, w, h;			/* from where the text begins */
	uint8_t *px;
	unsigned used;
};

/* One direction of a blur, over whole rows of bytes */
static void
haze_blur(uint8_t *px, int w, int h, int by)
{
	unsigned *sum = xcalloc((size_t)w, sizeof(*sum));
	uint8_t *copy = xmalloc((size_t)w * (size_t)h);
	unsigned all = (unsigned)by * 2 + 1, part = (1u << 24) / all + 1;
	int x, y;

	memcpy(copy, px, (size_t)w * (size_t)h);
	for (y = 0; y < h; y++) {
		const uint8_t *from = copy + (size_t)y * (size_t)w;
		uint8_t *to = px + (size_t)y * (size_t)w;
		unsigned s = 0;

		for (x = 0; x < by && x < w; x++)
			s += from[x];
		for (x = 0; x < w; x++) {
			s += x + by < w ? from[x + by] : 0;
			s -= x - by - 1 >= 0 ? from[x - by - 1] : 0;
			to[x] = (uint8_t)((uint64_t)s * part >> 24);
		}
	}
	memcpy(copy, px, (size_t)w * (size_t)h);
	for (y = 0; y < by && y < h; y++)
		for (x = 0; x < w; x++)
			sum[x] += copy[(size_t)y * (size_t)w + (size_t)x];
	for (y = 0; y < h; y++) {
		const uint8_t *in = y + by < h ? copy + (size_t)(y + by) *
		    (size_t)w : NULL, *out = y - by - 1 >= 0 ? copy +
		    (size_t)(y - by - 1) * (size_t)w : NULL;
		uint8_t *to = px + (size_t)y * (size_t)w;

		for (x = 0; x < w; x++) {
			sum[x] += in != NULL ? in[x] : 0;
			sum[x] -= out != NULL ? out[x] : 0;
			to[x] = (uint8_t)((uint64_t)sum[x] * part >> 24);
		}
	}
	free(copy);
	free(sum);
}

/* The one for a piece of text that begins that many quarters of a pixel after
 * a whole one, or NULL if it would be huge */
static const struct haze *
haze_of(const struct item *t, const char *p, float blur, int shift)
{
	static struct haze all[128];
	static unsigned now;
	const struct piece *q = t->piece;
	const struct style *st = q->box->style;
	struct haze want = { .n = q->len, .faces = st->faces, .size =
	    st->font_size, .letter = st->letter.word == W_length ?
	    st->letter.px : 0, .wide = t->w, .blur = blur, .turn =
	    letters_turn(), .shift = shift, .lines = st->deco_all, .bold =
	    st->bold, .italic = st->italic, .mono = st->mono }, *h = &all[0];
	float more = ceilf(blur * 1.5f) + ceilf(st->font_size);
	struct image a;
	int i, by = (int)(blur / 2 * 0.94f + 0.5f);

	for (i = 0; i < COUNT(all); i++) {
		struct haze *k = &all[i];

		if (k->text != NULL && k->n == want.n && k->faces == want.faces
		    && k->size == want.size && k->letter == want.letter &&
		    k->wide == want.wide && k->blur == want.blur && k->turn ==
		    want.turn && k->shift == want.shift && k->lines ==
		    want.lines && k->bold == want.bold && k->italic ==
		    want.italic && k->mono == want.mono && memcmp(k->text, p,
		    (size_t)want.n) == 0) {
			k->used = ++now;
			return k;
		}
		if (k->used < h->used)
			h = k;
	}
	want.x = -(int)more;
	want.y = -(int)(more + ceilf(st->font_size / 2));
	a.w = a.stride = (int)ceilf(t->w) - want.x * 2;
	a.h = (int)more - want.y;
	if (a.w > 4000 || a.h > 2000 || a.w * a.h > 1 << 21)
		return NULL;
	a.px = xcalloc((size_t)a.w * (size_t)a.h, 4);
	font_draw(&a, (float)shift / 4 - (float)want.x, (float)-want.y, p,
	    q->len, st, 0xffffffff);
	text_lines(&a, t, (float)shift / 4 - (float)want.x, (float)-want.y,
	    0xffffffff);
	want.w = a.w;
	want.h = a.h;
	want.px = xmalloc((size_t)a.w * (size_t)a.h);
	for (i = 0; i < a.w * a.h; i++)
		want.px[i] = (uint8_t)(a.px[i] >> 24);
	free(a.px);
	for (i = 0; i < 3 && by > 0; i++)
		haze_blur(want.px, want.w, want.h, by);
	free(h->text);
	free(h->px);
	want.text = xstrndup(p, (size_t)want.n);
	want.used = ++now;
	*h = want;
	return h;
}

/* The shadows of letters: the same letters, blurred */
static void
glow(struct image *im, const struct item *t, float x, float base, const char *p)
{
	const struct style *st = t->piece->box->style;
	int i, u, v;

	for (i = st->glow->n - 1; i >= 0; i--) {
		const struct shadow *k = &st->glow->s[i];
		uint32_t c, color = shadow_color(k, st, t->opacity);
		float gx = x + k->x, gy = base + k->y, left;
		const struct haze *h;
		int x0, y0;

		if (color >> 24 == 0)
			continue;
		left = floorf(gx + 0.125f);
		h = k->blur < 1 || fabsf(gx) > 1e6f || fabsf(gy) > 1e6f ? NULL :
		    haze_of(t, p, k->blur, (int)((gx + 0.125f - left) * 4));
		if (h == NULL) {
			font_draw(im, gx, gy, p, t->piece->len, st, color);
			text_lines(im, t, gx, gy, color);
			continue;
		}
		x0 = (int)left + h->x;
		y0 = (int)whole(gy) + h->y;
		c = premultiply(color);
		for (v = y0 < 0 ? -y0 : 0; v < h->h && y0 + v < im->h; v++) {
			uint32_t *row = im->px + (size_t)(y0 + v) *
			    (size_t)im->stride + x0;
			const uint8_t *from = h->px + (size_t)v * (size_t)h->w;

			for (u = x0 < 0 ? -x0 : 0; u < h->w && x0 + u < im->w;
			    u++)
				if (from[u] != 0)
					row[u] = over(row[u], c, from[u]);
		}
	}
}

/* Letters that would be hard to see on white get darker. */
static uint32_t
readable(uint32_t c)
{
	uint32_t light = ((c >> 16 & 255) * 54 + (c >> 8 & 255) * 183 + (c &
	    255) * 19) / 256;

	return light < 150 ? c : (c & 0xff000000) | ((c >> 16 & 255) * 100 /
	    light) << 16 | ((c >> 8 & 255) * 100 / light) << 8 | (c & 255) *
	    100 / light;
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
	int i, from, to, cut0 = 0, cut1 = 0;
	const struct style *chosen = NULL;

	if (s->bare)
		c = readable(c);
	for (i = 0; i < s->nranges; i++)
		if (part_of(&s->range[i], t, &from, &to)) {
			const struct node *n = q->box->node;

			if (s->range[i].chosen && st->choose == W_none)
				continue;
			/* ::selection */
			while (s->range[i].chosen && n != NULL && n->type !=
			    NODE_ELEMENT)
				n = flat_up(n);
			if (s->range[i].chosen && n != NULL &&
			    n->looks[LOOK_CHOSEN] != NULL) {
				chosen = n->looks[LOOK_CHOSEN];
				cut0 = from;
				cut1 = to;
				if (chosen->bg >> 24 > 0) {
					fill(im, x + font_width(p, from, st),
					    base - up, font_width(p + from, to -
					    from, st), high, chosen->bg);
					continue;
				}
			}
			fill(im, x + font_width(p, from, st), base - up,
			    font_width(p + from, to - from, st), high,
			    s->range[i].color);
		}
	if (st->glow != NULL)
		glow(im, t, x, base, p);
	if (c >> 24 < 8 && st->clip_from != NULL)
		clipped(im, s, t, x, base, p);
	else if (chosen != NULL && chosen->color != st->color) {
		if (cut0 > 0)
			font_draw(im, x, base, p, cut0, st, c);
		font_draw(im, x + font_width(p, cut0, st), base, p + cut0, cut1
		    - cut0, st, fainter(chosen->color, t->opacity));
		if (cut1 < q->len)
			font_draw(im, x + font_width(p, cut1, st), base, p +
			    cut1, q->len - cut1, st, c);
	} else
		font_draw(im, x, base, p, q->len, st, c);
	if (q->dots)
		font_draw(im, x + font_width(p, q->len, st), base,
		    "\xe2\x80\xa6", 3, st, c);
	if (st->deco_all != 0)
		text_lines(im, t, x, base, fainter(st->deco_color,
		    t->opacity));
}

/* Scroll bars lie on top of what's scrolled. */
static void
bars_draw(struct image *im, const struct sight *s, const struct item *t,
    float x, float y)
{
	const struct style *st = t->box->style;
	uint32_t thumb = s->dark ? 0x80e0e0e0 : 0x70505050, track = 0;
	int i, k;

	if (st->bar_color != NULL) {
		struct span all = { st->bar_color, strlen(st->bar_color) }, one;

		if (span_next(&all, &one, ' ') && css_color_plain(one, &thumb)
		    && span_next(&all, &one, ' '))
			css_color_plain(one, &track);
	}
	for (i = 0; i < 2; i++) {
		float r[4];
		struct round q;

		if (!layout_bar(t->box, i, r))
			continue;
		if (track >> 24 > 0) {
			const float *b = t->box->border;

			if (i)
				fill(im, x + b[LEFT], y + r[1] - 2, t->box->w -
				    b[LEFT] - b[RIGHT], r[3] + 4, track);
			else
				fill(im, x + r[0] - 2, y + b[TOP], r[2] + 4,
				    t->box->h - b[TOP] - b[BOTTOM], track);
		}
		q = round_new(x + r[0], y + r[1], r[2], r[3]);
		for (k = 0; k < 4; k++)
			q.r[k] = fminf(r[2], r[3]) / 2;
		round_fit(&q);
		fill_round(im, &q, fainter(thumb, t->opacity));
	}
}

/* The lines between columns */
static void
rules_draw(struct image *im, const struct item *t, float x, float y)
{
	const struct box *b = t->box;
	const struct style *st = b->style;
	const struct rules *r;
	uint32_t c = fainter(st->rule_color == COLOR_CURRENT ? st->color :
	    st->rule_color, t->opacity);
	float w = fmaxf(whole(len_px(st->rule_w, 0)), 1);
	int i;

	x += b->border[LEFT] + b->padding[LEFT] - w / 2;
	y += b->border[TOP] + b->padding[TOP];
	for (r = b->rules; r != NULL; r = r->next)
		for (i = 0; i < r->n; i++) {
			struct round k = round_new(whole(x + r->x + r->step *
			    (float)i), whole(y + r->y), w, whole(r->h));

			borders(im, &k, (float[]){ 0, 0, 0, w }, (uint32_t[]){
			    c, c, c, c }, (uint8_t[]){ W_none, W_none, W_none,
			    st->rule_style }, 1);
		}
}

/* ---- The page ---- */

static void
item_draw(struct image *im, struct sight *s, const struct item *t)
{
	float ox = t->fixed ? -s->fixed_x : -s->x, oy = t->fixed ?
	    -s->fixed_y : -s->y;
	const struct style *st = t->box->style;
	struct limits l = limit(im, floorf(t->clip[0] + ox + HALF),
	    floorf(t->clip[1] + oy + HALF), floorf(t->clip[2] + ox + HALF),
	    floorf(t->clip[3] + oy + HALF));
	struct image part;
	struct round r;
	float w = t->w, h = t->h, far;

	if (l.x1 <= l.x0 || l.y1 <= l.y0)
		return;
	far = 40 + paint_reach(t->kind == ITEM_TEXT ? st->glow : st->shadow);
	if (t->kind != ITEM_MARK && (t->y + oy > (float)l.y1 + far || t->y + h
	    + oy < (float)l.y0 - far || t->x + ox > (float)l.x1 + far || t->x +
	    w + ox < (float)l.x0 - far))
		return;
	part = (struct image){ im->px + (size_t)l.y0 * (size_t)im->stride +
	    l.x0, l.x1 - l.x0, l.y1 - l.y0, im->stride };
	ox -= (float)l.x0;
	oy -= (float)l.y0;
	s->still_x -= (float)l.x0;
	s->still_y -= (float)l.y0;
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
			    h, t->opacity, NULL);
			memcpy(b, t->box->border, sizeof(b));
			if (!t->piece->first)
				b[LEFT] = 0;
			if (!t->piece->last)
				b[RIGHT] = 0;
			borders(&part, &r, b, st->border_color,
			    st->border_style, t->opacity);
			break;
		}
		shadows(&part, &r, st, false, t->opacity);
		background(&part, s, st, &r, t->x + ox + t->box->border[LEFT],
		    t->y + oy + t->box->border[TOP], w - t->box->border[LEFT] -
		    t->box->border[RIGHT], h - t->box->border[TOP] -
		    t->box->border[BOTTOM], t->opacity, t->box);
		if (st->shadow != NULL) {
			struct round in = round_within(r, t->box->border);

			if (in.x1 > in.x0 && in.y1 > in.y0)
				shadows(&part, &in, st, true, t->opacity);
		}
		borders(&part, &r, t->box->border, st->border_color,
		    st->border_style, t->opacity);
		rules_draw(&part, t, t->x + ox, t->y + oy);
		if (st->outline_said && st->outline_style != W_none &&
		    st->outline_width > 0) {
			float by = st->outline_width, off = by +
			    st->outline_off;
			uint32_t color = st->outline_color == COLOR_CURRENT ?
			    st->color : st->outline_color;

			r.x0 -= off;
			r.y0 -= off;
			r.x1 += off;
			r.y1 += off;
			round_by(&r, (float[]){ off, off, off, off }, 1);
			round_fit(&r);
			borders(&part, &r, (float[]){ by, by, by, by },
			    (uint32_t[]){ color, color, color, color },
			    (uint8_t[]){ st->outline_style, st->outline_style,
			    st->outline_style, st->outline_style }, t->opacity);
		}
		break;
	case ITEM_THING:
		thing(&part, s, t, ox, oy);
		break;
	case ITEM_TEXT:
		text(&part, s, t, ox, oy);
		break;
	case ITEM_BAR:
		bars_draw(&part, s, t, t->x + ox, t->y + oy);
		break;
	case ITEM_MARK:
		bullet(&part, t, t->x + ox, t->y + oy);
		break;
	default:
		break;
	}
	s->still_x += (float)l.x0;
	s->still_y += (float)l.y0;
}

/* ---- Parts that are drawn on their own ----
 * They begin see-through, and what's drawn says how much of it is there. */

static void items_draw(struct image *im, struct sight *s, int from, int to);

/* Where a group ends */
int
paint_shut(const struct layout *l, int i)
{
	int group = l->items[i].group;

	if (l->nfar >= 0)
		return l->groups[group - 1].end;
	while (++i < l->nitems && !(l->items[i].kind == ITEM_SHUT &&
	    l->items[i].group == group))
		;
	return i;
}

static void
wider(float *r, float x0, float y0, float x1, float y1)
{
	r[0] = fminf(r[0], x0);
	r[1] = fminf(r[1], y0);
	r[2] = fmaxf(r[2], x1);
	r[3] = fmaxf(r[3], y1);
}

/* How much space it needs, before it's turned */
void
paint_space(const struct layout *l, int from, int to, float *r)
{
	int i, end;

	for (i = from; i < to; i++) {
		const struct item *t = &l->items[i];
		float all[4] = { 1e9f, 1e9f, -1e9f, -1e9f }, more = 2;

		if (t->kind == ITEM_OPEN) {
			const struct bundle *g = &l->groups[t->group - 1];

			end = paint_shut(l, i);
			paint_space(l, i + 1, end, all);
			if (g->box->style->filter != NULL)
				more = paint_filter_space(g->box->style);
			if (all[0] < all[2])
				matrix_rect(g->m, all[0] - more, all[1] - more,
				    all[2] + more, all[3] + more, r);
			i = end;
			continue;
		}
		if (t->kind == ITEM_SHUT)
			continue;
		if (t->kind == ITEM_BOX)
			more += paint_reach(t->box->style->shadow);
		else if (t->kind == ITEM_TEXT || t->kind == ITEM_MARK)
			more = t->box->style->font_size * (t->kind == ITEM_MARK
			    ? 3 : 1) + paint_reach(t->box->style->glow);
		wider(r, fmaxf(t->x - more, t->clip[0]), fmaxf(t->y - more,
		    t->clip[1]), fminf(t->x + t->w + more, t->clip[2]),
		    fminf(t->y + t->h + more, t->clip[3]));
	}
}

static void
far_make(struct layout *l)
{
	int i, k, n = (l->nitems + FAR_ITEMS - 1) / FAR_ITEMS;

	l->nfar = -1;
	for (i = 0; i < l->nitems; i++)
		if (l->items[i].kind == ITEM_SHUT)
			l->groups[l->items[i].group - 1].end = i;
	if (l->far_room < n) {
		l->far_room = n + n / 4;
		l->far = xrealloc(l->far, sizeof(*l->far) * (size_t)
		    l->far_room);
	}
	l->nfar = n;
	for (i = 0; i < n; i++) {
		struct far *f = &l->far[i];
		int to = (i + 1) * FAR_ITEMS;
		float more = 48;

		*f = (struct far){ .plain = true, .r = { 1e9f, 1e9f, -1e9f,
		    -1e9f } };
		if (to > l->nitems)
			to = l->nitems;
		for (k = i * FAR_ITEMS; k < to && f->plain; k++) {
			const struct item *t = &l->items[k];

			f->round |= t->round != 0;
			f->plain = !t->stays && t->group == 0 && t->kind !=
			    ITEM_OPEN && t->kind != ITEM_SHUT;
			if (f->plain && t->box->style->outline_said)
				more = fmaxf(more, 48 + t->box->style->
				    outline_width + t->box->style->outline_off);
		}
		if (!f->plain)
			continue;
		paint_space(l, i * FAR_ITEMS, to, f->r);
		f->r[0] -= more;
		f->r[1] -= more;
		f->r[2] += more;
		f->r[3] += more;
	}
}

/* A box that nothing is drawn for */
static bool
blank(const struct item *t)
{
	const struct style *st = t->box->style;
	const float *b = t->box->border;

	return t->kind == ITEM_BOX && st->bg >> 24 == 0 && st->nback == 0 &&
	    st->shadow == NULL && t->box->rules == NULL && b[0] <= 0 && b[1] <=
	    0 && b[2] <= 0 && b[3] <= 0 && !(st->outline_said &&
	    st->outline_style != W_none && st->outline_width > 0);
}

/* Things that stay have to be on top of all that isn't, wherever the page is
 * scrolled to, and nothing may mix with what's below it. */
bool
paint_layers(struct layout *l)
{
	struct { float x0, x1, y0; } on[12];
	const struct style *st = l->canvas_box != NULL ? l->canvas_box->style :
	    NULL;
	int i, k, n = 0;

	if (l->layers >= 0)
		return l->layers > 0;
	l->layers = 0;
	if (l->h > 900000 || (st != NULL && paint_still(st)))
		return false;
	for (i = 0; i < l->nitems; i++) {
		const struct item *t = &l->items[i];
		float r[4] = { 1e9f, 1e9f, -1e9f, -1e9f };
		int end = i;

		for (k = 0; k < t->box->style->nback; k++)
			if (t->box->style->back[k].still)
				return false;
		if (t->kind == ITEM_OPEN) {
			const struct bundle *g = &l->groups[t->group - 1];

			end = paint_shut(l, i);
			if (g->mix != 0 && (t->stays || n > 0))
				return false;
			for (k = i + 1; k < end && t->stays; k++)
				if (l->items[k].kind == ITEM_OPEN && l->groups[
				    l->items[k].group - 1].box->style->behind !=
				    NULL)
					return false;
			if (g->flat || g->opacity <= 0.002f) {
				i = end;
				continue;
			}
		}
		if (!t->stays && n == 0) {
			i = end;
			continue;
		}
		for (k = i; k <= end && (blank(&l->items[k]) || l->items[k].kind
		    == ITEM_SHUT || (l->items[k].kind == ITEM_OPEN &&
		    l->groups[l->items[k].group - 1].box->style->behind ==
		    NULL)); k++)
			;
		if (k <= end)
			paint_space(l, i, end + 1, r);
		i = end;
		if (r[0] >= r[2] || r[1] >= r[3])
			continue;
		if (t->kind == ITEM_THING && t->stays && t->box->node->tag ==
		    TAG_iframe)
			return false;
		/* What sticks can be anywhere. */
		if (!t->fixed)
			r[1] = -1e9f;
		if (!t->stays) {
			for (k = 0; k < n; k++)
				/* The page can only go up from there. */
				if (r[0] < on[k].x1 && r[2] > on[k].x0 && r[3] >
				    on[k].y0)
					return false;
			continue;
		}
		for (k = 0; k < n && (on[k].x0 > r[0] + 8 || on[k].x1 < r[2] -
		    8); k++)
			;
		if (k == (int)COUNT(on))
			k--;
		if (k == n)
			on[n].x0 = r[0], on[n].x1 = r[2], on[n++].y0 = r[1];
		else {
			on[k].y0 = fminf(on[k].y0, r[1]);
			on[k].x0 = fminf(on[k].x0, r[0]);
			on[k].x1 = fmaxf(on[k].x1, r[2]);
		}
	}
	l->layers = 1;
	return true;
}

bool
paint_glass(const struct layout *l, int i, float *r)
{
	const struct bundle *g;
	float x, y;

	if (l->items[i].kind != ITEM_OPEN || !l->items[i].stays)
		return false;
	g = &l->groups[l->items[i].group - 1];
	if (g->box->style->behind == NULL)
		return false;
	x = g->fixed ? 0 : -l->x;
	y = g->fixed ? 0 : -l->y;
	r[0] = r[1] = 1e9f;
	r[2] = r[3] = -1e9f;
	matrix_rect(g->m, g->x, g->y, g->x + g->w, g->y + g->h, r);
	r[0] = floorf(fmaxf(r[0], g->clip[0]) + x) - 3;
	r[1] = floorf(fmaxf(r[1], g->clip[1]) + y) - 3;
	r[2] = ceilf(fminf(r[2], g->clip[2]) + x) + 3;
	r[3] = ceilf(fminf(r[3], g->clip[3]) + y) + 3;
	return r[2] > r[0] && r[3] > r[1];
}

/* What's behind the glass is below the rest of this layer. */
static void
glass_below(struct image *im, const struct sight *s)
{
	const struct layout *l = s->l;
	const struct reel *b = s->below;
	float r[4];
	int i, x0, x1, y;

	for (i = 0; i < l->nitems; i++) {
		if (l->items[i].kind != ITEM_OPEN)
			continue;
		if (paint_glass(l, i, r)) {
			x0 = (int)fmaxf(r[0] - s->fixed_x, 0);
			x1 = (int)fminf(r[2] - s->fixed_x, (float)im->w);
			for (y = (int)fmaxf(r[1] - s->fixed_y, 0); y < im->h &&
			    (float)y < r[3] - s->fixed_y && x1 > x0; y++) {
				int from = y + (int)s->fixed_y + s->below_y;

				if (from >= b->y0 && from < b->y1)
					memcpy(im->px + (size_t)y * (size_t)
					    im->stride + x0, b->px + (size_t)(
					    from % b->rows) * (size_t)b->w + x0
					    + (int)s->fixed_x, (size_t)(x1 - x0)
					    * 4);
			}
		}
		i = paint_shut(l, i);
	}
}

bool
paint_far(struct layout *l, int i, const float *r)
{
	const struct far *f;

	if (l->nfar < 0)
		far_make(l);
	f = &l->far[i / FAR_ITEMS];
	return i % FAR_ITEMS == 0 && f->plain && (f->r[0] > r[2] || f->r[2] <
	    r[0] || f->r[1] > r[3] || f->r[3] < r[1]);
}

/* filter: 9 numbers that mix the colors, and one to add */
static void
colors_mix(struct sheet_of_paper *p, const float *m, float add, float faint)
{
	size_t i, n = (size_t)p->w * (size_t)p->h;
	int k;

	for (i = 0; i < n; i++) {
		uint32_t c = p->px[i], a = c >> 24, out = 0;
		float v[3], x;

		if (a == 0)
			continue;
		for (k = 0; k < 3; k++)
			v[k] = (float)(c >> (16 - k * 8) & 255);
		for (k = 0; k < 3; k++) {
			x = v[0] * m[k * 3] + v[1] * m[k * 3 + 1] + v[2] * m[k *
			    3 + 2] + add * (float)a;
			x = fminf(fmaxf(x, 0), (float)a) * faint;
			out |= (uint32_t)(x + 0.5f) << (16 - k * 8);
		}
		p->px[i] = out | (uint32_t)((float)a * faint + 0.5f) << 24;
	}
}

static float
filter_number(const struct span *in, float usual)
{
	float v;

	if (in->n == 0)
		return usual;
	v = (float)atof(in->s);
	if (in->s[in->n - 1] == '%')
		v /= 100;
	return v;
}

static float filter_space(const struct style *st, const char *said);

/* How many pixels it needs around it */
float
paint_filter_space(const struct style *st)
{
	return filter_space(st, st->filter);
}

static float
filter_space(const struct style *st, const char *said)
{
	struct span all = { said, strlen(said) }, one, in, part;
	struct len l;
	float r = 0;

	while (span_next(&all, &one, ' '))
		if (span_call(one, "blur", &in)) {
			if (css_length(st, in, &l))
				r += fminf(fmaxf(l.px, 0), 200) * 3;
		} else if (span_call(one, "url", &in)) {
			r += 100;	/* no one knows */
		} else if (span_call(one, "drop-shadow", &in))
			while (span_next(&in, &part, ' '))
				if (css_length(st, part, &l))
					r += fminf(fabsf(l.px), 200) * 2;
	return r;
}

/* The last two are only for an SVG's <filter>; they may be NULL. */
static void
filter(struct sheet_of_paper *p, const struct style *st, const char *said,
    const struct sight *sight, const struct bundle *of)
{
	struct span all = { said, strlen(said) }, one, in, part;
	struct len l;

	while (span_next(&all, &one, ' ')) {
		float v, m[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 }, add = 0, a = 1;
		const float g[3] = { 0.2126f, 0.7152f, 0.0722f };
		const float s[9] = { 0.393f, 0.769f, 0.189f, 0.349f, 0.686f,
		    0.168f, 0.272f, 0.534f, 0.131f };
		int i;

		if (span_call(one, "url", &in)) {
			const struct effect *e = sight != NULL &&
			    sight->effect != NULL ? sight->effect(in) : NULL;
			float z = sight != NULL && sight->zoom > 0 ?
			    sight->zoom : 1;

			if (e != NULL)
				effect_run(e, p->px, p->w, p->h, (float[]){ z,
				    0, 0, z, of->x - p->x, of->y - p->y },
				    (float[]){ 0, 0, of->w / z, of->h / z },
				    st->color);
			continue;
		}
		if (span_call(one, "blur", &in)) {
			if (css_length(st, in, &l) && l.px > 0)
				blur(p, fminf(l.px, 200));
			continue;
		}
		if (span_call(one, "drop-shadow", &in)) {
			struct sheet_of_paper q = *p;
			float x[3] = { 0 };
			uint32_t color = st->color;
			int k = 0, px, py;

			while (span_next(&in, &part, ' '))
				if (k < 3 && css_length(st, part, &l))
					x[k++] = l.px;
				else
					css_color(st, part, &color);
			q.px = xcalloc((size_t)p->w * (size_t)p->h, 4);
			for (py = 0; py < p->h; py++)
				for (px = 0; px < p->w; px++) {
					int fx = px - (int)x[0], fy = py -
					    (int)x[1];
					uint32_t c = 0;

					if (fx >= 0 && fy >= 0 && fx < p->w &&
					    fy < p->h)
						c = p->px[fy * p->w + fx] >> 24;
					c = c * (color >> 24) / 255;
					q.px[py * p->w + px] = c << 24 | (c *
					    (color >> 16 & 255) / 255) << 16 |
					    (c * (color >> 8 & 255) / 255) <<
					    8 | c * (color & 255) / 255;
				}
			if (x[2] > 0)
				blur(&q, x[2] / 2);
			for (i = 0; i < p->w * p->h; i++) {
				uint32_t under = q.px[i], over = p->px[i],
				    left = 255 - (over >> 24), c = 0;

				for (k = 0; k < 32; k += 8)
					c |= ((over >> k & 255) + (under >> k &
					    255) * left / 255) << k;
				p->px[i] = c;
			}
			free(q.px);
			continue;
		}
		if (span_call(one, "brightness", &in))
			m[0] = m[4] = m[8] = filter_number(&in, 1);
		else if (span_call(one, "contrast", &in)) {
			v = filter_number(&in, 1);
			m[0] = m[4] = m[8] = v;
			add = 0.5f - v / 2;
		} else if (span_call(one, "opacity", &in))
			a = fminf(fmaxf(filter_number(&in, 1), 0), 1);
		else if (span_call(one, "invert", &in)) {
			v = fminf(filter_number(&in, 1), 1);
			m[0] = m[4] = m[8] = 1 - 2 * v;
			add = v;
		} else if (span_call(one, "grayscale", &in) || span_call(one,
		    "saturate", &in)) {
			v = filter_number(&in, 1);
			if (lower(*one.s) == 'g')
				v = 1 - fminf(v, 1);
			for (i = 0; i < 9; i++)
				m[i] = g[i % 3] * (1 - v) + (i % 4 == 0 ? v :
				    0);
		} else if (span_call(one, "sepia", &in)) {
			v = fminf(filter_number(&in, 1), 1);
			for (i = 0; i < 9; i++)
				m[i] = s[i] * v + (i % 4 == 0 ? 1 - v : 0);
		} else if (span_call(one, "hue-rotate", &in)) {
			v = (float)atof(in.s);
			if (in.n > 3 && lower(in.s[in.n - 1]) == 'n')
				v *= 360;	/* turn */
			else if (in.n > 3 && lower(in.s[in.n - 1]) == 'd')
				v *= 57.29578f;	/* rad */
			hue_matrix(v, m);
		} else
			continue;
		colors_mix(p, m, add, a);
	}
}

static float
clip_length(const struct style *st, struct span s, float of)
{
	struct len l;

	if (span_is(s, "center"))
		return of / 2;
	if (span_is(s, "left") || span_is(s, "top"))
		return 0;
	if (span_is(s, "right") || span_is(s, "bottom"))
		return of;
	return css_length(st, s, &l) ? len_px(l, of) : 0;
}

/* clip-path: only some of it is there. Each pixel is asked at 4 places. */
static void
clip(struct sheet_of_paper *p, const struct bundle *g, const struct style *st)
{
	struct span v = { st->clip_path, strlen(st->clip_path) }, s, in, one;
	enum { SHAPE_BOX, SHAPE_OVAL, SHAPE_POINTS } shape;
	float x0 = g->x, y0 = g->y, side[4], round = 0, pt[128][2];
	int n = 0, i, k, x, y, inside_of;
	bool odd = false;

	if (!span_next(&v, &s, ' '))
		return;
	if (span_call(s, "inset", &in)) {
		shape = SHAPE_BOX;
		while (n < 4 && span_next(&in, &one, ' ')) {
			if (span_is(one, "round")) {
				if (span_next(&in, &one, ' '))
					round = clip_length(st, one, g->w);
				break;
			}
			side[n] = clip_length(st, one, n % 2 == 0 ? g->h :
			    g->w);
			n++;
		}
		if (span_next(&in, &one, ' ') && span_is(one, "round") &&
		    span_next(&in, &one, ' '))
			round = clip_length(st, one, g->w);
		if (n == 0)
			return;
		if (n < 2)
			side[1] = side[0];
		if (n < 3)
			side[2] = side[0];
		if (n < 4)
			side[3] = side[1];
		side[0] = y0 + side[0];
		side[1] = x0 + g->w - side[1];
		side[2] = y0 + g->h - side[2];
		side[3] = x0 + side[3];
		round = fminf(round, fminf(side[1] - side[3], side[2] -
		    side[0]) / 2);
	} else if (span_call(s, "rect", &in) || span_call(s, "xywh", &in)) {
		bool xywh = lower(*s.s) == 'x';
		char by = memchr(in.s, ',', in.n) != NULL ? ',' : ' ';

		shape = SHAPE_BOX;
		while (n < 4 && span_next(&in, &one, by)) {
			bool high = (n % 2 == 0) != xywh;

			side[n] = span_is(one, "auto") ? (n == 1 ? g->w : n ==
			    2 ? g->h : 0) : clip_length(st, one, high ? g->h :
			    g->w);
			n++;
		}
		if (n < 4)
			return;
		if (span_next(&in, &one, ' ') && span_is(one, "round") &&
		    span_next(&in, &one, ' '))
			round = clip_length(st, one, g->w);
		if (xywh) {
			float w = side[2], h = side[3];

			side[3] = side[0];
			side[0] = side[1];
			side[1] = side[3] + w;
			side[2] = side[0] + h;
		}
		side[0] += y0;
		side[1] += x0;
		side[2] += y0;
		side[3] += x0;
		round = fmaxf(fminf(round, fminf(side[1] - side[3], side[2] -
		    side[0]) / 2), 0);
	} else if (span_call(s, "circle", &in) || span_call(s, "ellipse",
	    &in)) {
		bool circle = lower(*s.s) == 'c';
		float r[2] = { -1, -1 }, c[2] = { g->w / 2, g->h / 2 };
		char word[2] = { 'c', 'c' };	/* closest-side */

		shape = SHAPE_OVAL;
		while (span_next(&in, &one, ' ')) {
			if (span_is(one, "at")) {
				for (k = 0; k < 2 && span_next(&in, &one, ' ');
				    k++)
					c[k] = clip_length(st, one, k == 0 ?
					    g->w : g->h);
				break;
			}
			if (n < 2 && one.n > 5 && lower(one.s[one.n - 1]) ==
			    'e' && is_alpha(*one.s))
				word[n++] = lower(*one.s);
			else if (n < 2) {
				r[n] = clip_length(st, one, circle ? sqrtf((g->w
				    * g->w + g->h * g->h) / 2) : n == 0 ? g->w :
				    g->h);
				n++;
			}
		}
		for (k = 0; k < 2; k++) {
			float a = k == 0 ? g->w : g->h;

			if (r[k] < 0)
				r[k] = word[k] == 'f' ? fmaxf(c[k], a - c[k]) :
				    fminf(c[k], a - c[k]);
		}
		if (circle)
			r[1] = r[0] = n > 0 && word[0] != 'f' ? r[0] :
			    word[0] == 'f' ? fmaxf(r[0], r[1]) : fminf(r[0],
			    r[1]);
		side[0] = x0 + c[0];
		side[1] = y0 + c[1];
		side[2] = fmaxf(r[0], 0.001f);
		side[3] = fmaxf(r[1], 0.001f);
	} else if (span_call(s, "polygon", &in)) {
		shape = SHAPE_POINTS;
		while (n < 128 && span_next(&in, &one, ',')) {
			struct span a, b;

			if (span_is(one, "evenodd") || span_is(one,
			    "nonzero")) {
				odd = span_is(one, "evenodd");
				continue;
			}
			if (!span_next(&one, &a, ' ') || !span_next(&one, &b,
			    ' '))
				continue;
			pt[n][0] = x0 + clip_length(st, a, g->w);
			pt[n++][1] = y0 + clip_length(st, b, g->h);
		}
	} else
		return;
	for (y = 0; y < p->h; y++)
		for (x = 0; x < p->w; x++) {
			uint32_t *c = &p->px[y * p->w + x], out = 0;

			if (*c >> 24 == 0)
				continue;
			inside_of = 0;
			for (k = 0; k < 4; k++) {
				float px = p->x + (float)x + 0.25f + (float)(k &
				    1) / 2, py = p->y + (float)y + 0.25f +
				    (float)(k >> 1) / 2;
				float dx, dy;
				int turns = 0;

				switch (shape) {
				case SHAPE_BOX:
					dx = fmaxf(side[3] + round - px, px -
					    side[1] + round);
					dy = fmaxf(side[0] + round - py, py -
					    side[2] + round);
					turns = dx > 0 && dy > 0 ? dx * dx + dy
					    * dy <= round * round : dx <= round
					    && dy <= round;
					break;
				case SHAPE_OVAL:
					dx = (px - side[0]) / side[2];
					dy = (py - side[1]) / side[3];
					turns = dx * dx + dy * dy <= 1;
					break;
				default:
					for (i = 0; i < n; i++) {
						const float *a = pt[i], *b =
						    pt[(i + 1) % n];

						if ((a[1] <= py) == (b[1] <=
						    py) || px >= a[0] + (py -
						    a[1]) / (b[1] - a[1]) *
						    (b[0] - a[0]))
							continue;
						turns += odd || b[1] > a[1] ?
						    1 : -1;
					}
					if (odd)
						turns &= 1;
				}
				inside_of += turns != 0;
			}
			if (inside_of == 4)
				continue;
			for (k = 0; k < 32; k += 8)
				out |= (*c >> k & 255) * (uint32_t)inside_of /
				    4 << k;
			*c = out;
		}
}

/* mask: it can be seen where some pictures have something. */
static void
mask(struct sheet_of_paper *p, struct sight *s, const struct bundle *g,
    const struct style *st)
{
	size_t size = (size_t)p->w * (size_t)p->h, k;
	uint32_t *all = xcalloc(size, 4), *one = NULL;
	const struct box *b = g->box;
	float x = g->x - p->x, y = g->y - p->y, w = g->w, h = g->h;
	bool out = st->mask_with != NULL && (starts(st->mask_with, "exclude") ||
	    starts(st->mask_with, "xor")), both = st->mask_with != NULL &&
	    (starts(st->mask_with, "intersect") || starts(st->mask_with,
	    "source-in"));
	int i, c;

	for (i = st->nmask - 1; i >= 0; i--) {
		const struct back *m = &st->mask[i];
		struct image im = { all, p->w, p->h, p->w };
		float in[4] = { 0 };
		struct round r;

		if (i < st->nmask - 1 && (out || both)) {
			one = xcalloc(size, 4);
			im.px = one;
		}
		for (c = 0; c < 4 && m->clip != W_border_box; c++)
			in[c] = b->border[c] + (m->clip == W_content_box ?
			    b->padding[c] : 0);
		r = round_within(round_of(st, x, y, w, h), in);
		back_draw(&im, s, st, m, &r, x, y, w, h, 1);
		for (k = 0; one != NULL && k < size; k++) {
			uint32_t u = all[k] >> 24, v = one[k] >> 24;

			all[k] = (out ? (u * (255 - v) + v * (255 - u)) / 255 :
			    u * v / 255) << 24;
		}
		free(one);
		one = NULL;
	}
	for (k = 0; k < size; k++) {
		uint32_t v = all[k] >> 24, o = 0;

		if (p->px[k] == 0 || v == 255)
			continue;
		for (c = 0; v > 0 && c < 32; c += 8)
			o |= ((p->px[k] >> c & 255) * v + 127) / 255 << c;
		p->px[k] = o;
	}
	free(all);
}

/* Draw a group for itself. The part of the page that matters is given. */
static struct sheet_of_paper *
paper(struct sight *s, int item, const float *want)
{
	const struct layout *l = s->l;
	const struct bundle *g = &l->groups[l->items[item].group - 1];
	const struct style *st = g->box->style;
	struct sheet_of_paper *p;
	float r[4] = { 1e9f, 1e9f, -1e9f, -1e9f }, more = st->filter != NULL ?
	    paint_filter_space(st) : 0;
	struct image im;
	struct sight own = *s;
	int i;

	for (p = s->papers; p != NULL; p = p->next)
		if (p->item == item)
			return p;
	paint_space(l, item + 1, paint_shut(l, item), r);
	for (i = 0; i < 4; i++)
		r[i] = i < 2 ? floorf(r[i] - more) : ceilf(r[i] + more);
	/* It's kept if it's the same each time: then all of it is drawn. */
	if (s->seen == NULL || !seen_whole(s->seen, l->items[item].group, r))
		for (i = 0; i < 4; i++)
			r[i] = i < 2 ? fmaxf(r[i], floorf(want[i] - more - 1)) :
			    fminf(r[i], ceilf(want[i] + more + 1));
	if (r[2] <= r[0] || r[3] <= r[1])
		return NULL;
	r[2] = fminf(r[2], r[0] + 6000);
	r[3] = fminf(r[3], r[1] + 6000);
	p = xcalloc(1, sizeof(*p));
	p->item = item;
	p->x = r[0];
	p->y = r[1];
	p->w = (int)(r[2] - r[0]);
	p->h = (int)(r[3] - r[1]);
	if (s->seen != NULL && (p->px = seen_find(s->seen, l->items[item].group,
	    &p->x, &p->y, &p->w, &p->h)) != NULL) {
		p->kept = true;
		p->next = s->papers;
		s->papers = p;
		return p;
	}
	p->px = xcalloc((size_t)p->w * (size_t)p->h, 4);
	own.x = own.fixed_x = r[0];
	own.y = own.fixed_y = r[1];
	own.lost = true;
	im = (struct image){ p->px, p->w, p->h, p->w };
	own.holes = &p->holes;
	items_draw(&im, &own, item + 1, paint_shut(l, item));
	s->papers = own.papers;
	if (own.next != 0)
		s->next = own.next;
	if (st->filter != NULL)
		filter(p, st, st->filter, s, g);
	if (st->clip_path != NULL)
		clip(p, g, st);
	if (st->nmask > 0)
		mask(p, s, g, st);
	if (s->seen != NULL && p->holes.n == 0)
		p->kept = seen_keep(s->seen, l->items[item].group, p->px, p->x,
		    p->y, p->w, p->h);
	p->next = s->papers;
	s->papers = p;
	return p;
}

/* The color at a place between pixels, as four numbers */
static inline void
between(const struct sheet_of_paper *p, float x, float y, float *v)
{
	int ix = (int)floorf(x), iy = (int)floorf(y), i, k;
	float fx = x - (float)ix, fy = y - (float)iy;

	for (i = 0; i < 4; i++) {
		int px = ix + (i & 1), py = iy + (i >> 1);
		float part = (i & 1 ? fx : 1 - fx) * (i & 2 ? fy : 1 - fy);
		uint32_t c;

		if (px < 0 || py < 0 || px >= p->w || py >= p->h || part == 0)
			continue;
		c = p->px[(size_t)py * (size_t)p->w + (size_t)px];
		for (k = 0; k < 4; k++)
			v[k] += (float)(c >> k * 8 & 255) * part;
	}
}

/* The frames in a part of the page, once it's drawn at its place */
static void
holes_on(struct image *im, struct sight *s, const struct sheet_of_paper *p,
    const struct bundle *g, float ox, float oy, struct limits lim)
{
	int i, k;

	for (i = 0; s->places != NULL && i < p->holes.n; i++) {
		struct hole o = p->holes.p[i];
		float r[4] = { 1e9f, 1e9f, -1e9f, -1e9f }, c[4] = { 1e9f, 1e9f,
		    -1e9f, -1e9f };

		matrix_rect(g->m, p->x + o.r.x0, p->y + o.r.y0, p->x + o.r.x1,
		    p->y + o.r.y1, r);
		matrix_rect(g->m, p->x + o.clip[0], p->y + o.clip[1], p->x +
		    o.clip[2], p->y + o.clip[3], c);
		if (r[0] > r[2] || c[0] > c[2])
			continue;
		for (k = 0; k < 4; k++) {
			r[k] += k & 1 ? oy : ox;
			c[k] += k & 1 ? oy : ox;
		}
		o.r.x0 = whole(r[0]);
		o.r.y0 = whole(r[1]);
		o.r.x1 = whole(r[2]);
		o.r.y1 = whole(r[3]);
		o.clip[0] = fmaxf(whole(c[0]), (float)lim.x0);
		o.clip[1] = fmaxf(whole(c[1]), (float)lim.y0);
		o.clip[2] = fminf(whole(c[2]), (float)lim.x1);
		o.clip[3] = fminf(whole(c[3]), (float)lim.y1);
		o.opacity *= g->opacity;
		/* It can't be turned, only made larger or smaller. */
		o.zoom *= (float)sqrt(fabs(g->m[0] * g->m[3] - g->m[1] *
		    g->m[2]));
		if (s->holes == NULL)
			cut_out(im, s, &o);
		else if (s->holes->n < COUNT(s->holes->p))
			s->holes->p[s->holes->n++] = o;
	}
}

static bool
has_frame(const struct layout *l, int item)
{
	int i, end = paint_shut(l, item);

	for (i = item + 1; i < end; i++)
		if (l->items[i].kind == ITEM_THING && l->items[i].box->node->tag
		    == TAG_iframe)
			return true;
	return false;
}

/* Is the group only moved, and not turned or anything? Then this is by how
 * much, from the page to the picture. */
bool
paint_moved(const struct bundle *g, float ox, float oy, float *x, float *y)
{
	if (g->m[0] != 1 || g->m[1] != 0 || g->m[2] != 0 || g->m[3] != 1 ||
	    g->m[6] != 0 || g->m[7] != 0 || g->m[8] != 1 || fabs(g->m[4]) > 1e6
	    || fabs(g->m[5]) > 1e6)
		return false;
	*x = whole((float)g->m[4]) + ox;
	*y = whole((float)g->m[5]) + oy;
	return *x == floorf(*x) && *y == floorf(*y);
}

/* How many places across to look at for each pixel */
static int
spots_for(const double *back, float x, float y)
{
	float many = ceilf(matrix_grows(back, x, y) - 0.5f);

	return many > 8 ? 8 : many < 1 ? 1 : (int)many;
}

/* What came out of filters not long ago. Most of the time, what's behind a box
 * is the same in the next picture. */
struct filtered {
	char *said;
	float size;		/* of the letters: for "em" */
	uint32_t color;
	int w, h, more;
	uint32_t *from, *to;
	unsigned used;
};

static uint32_t *
filtered(const struct style *st, const uint32_t *from, size_t stride, int w,
    int h, int more)
{
	static struct filtered had[6];
	static unsigned now;
	struct filtered *f, *old = had;
	struct sheet_of_paper p = { 0 };
	size_t line = (size_t)w * 4;
	int i, k;

	now++;
	for (f = had; f < had + COUNT(had); f++) {
		if (f->used < old->used)
			old = f;
		if (f->said == NULL || f->w != w || f->h != h || f->more !=
		    more || f->color != st->color || f->size != st->font_size ||
		    strcmp(f->said, st->behind) != 0)
			continue;
		for (i = 0; i < h && memcmp(f->from + (size_t)i * (size_t)w,
		    from + (size_t)i * stride, line) == 0; i++)
			;
		if (i == h) {
			f->used = now;
			return f->to;
		}
	}
	f = old;
	free(f->said);
	free(f->from);
	free(f->to);
	*f = (struct filtered){ xstrdup(st->behind), st->font_size, st->color,
	    w, h, more, xmalloc(line * (size_t)h), xmalloc(line * (size_t)h),
	    now };
	/* Around it, it goes on like at the edge. */
	p.w = w + more * 2;
	p.h = h + more * 2;
	p.px = xmalloc((size_t)p.w * (size_t)p.h * 4);
	for (i = 0; i < h; i++)
		memcpy(f->from + (size_t)i * (size_t)w, from + (size_t)i *
		    stride, line);
	for (i = 0; i < p.h; i++) {
		int at = i - more < 0 ? 0 : i - more >= h ? h - 1 : i - more;
		const uint32_t *row = f->from + (size_t)at * (size_t)w;
		uint32_t *to = p.px + (size_t)i * (size_t)p.w;

		for (k = 0; k < more; k++) {
			to[k] = row[0];
			to[more + w + k] = row[w - 1];
		}
		memcpy(to + more, row, line);
	}
	filter(&p, st, st->behind, NULL, NULL);
	for (i = 0; i < h; i++)
		memcpy(f->to + (size_t)i * (size_t)w, p.px + (size_t)(i +
		    more) * (size_t)p.w + more, line);
	free(p.px);
	return f->to;
}

/* backdrop-filter: what's behind the box gets blurred, darker or the like. */
static void
backdrop(struct image *im, const struct bundle *g, float x, float y,
    struct limits cut)
{
	const struct style *st = g->box->style;
	struct round r = round_of(st, x, y, g->w, g->h);
	struct limits l = limit(im, r.x0, r.y0, r.x1, r.y1);
	int more = (int)fminf(ceilf(filter_space(st, st->behind)), 300), i, k,
	    w, h;
	const uint32_t *from;
	float side = 0, high = 0;

	l.x0 = l.x0 > cut.x0 ? l.x0 : cut.x0;
	l.y0 = l.y0 > cut.y0 ? l.y0 : cut.y0;
	l.x1 = l.x1 < cut.x1 ? l.x1 : cut.x1;
	l.y1 = l.y1 < cut.y1 ? l.y1 : cut.y1;
	w = l.x1 - l.x0;
	h = l.y1 - l.y0;
	if (w <= 0 || h <= 0)
		return;
	from = filtered(st, im->px + (size_t)l.y0 * (size_t)im->stride + l.x0,
	    (size_t)im->stride, w, h, more);
	for (i = 0; i < 4; i++) {
		side = fmaxf(side, r.any ? r.r[i] : 0);
		high = fmaxf(high, r.any ? corner_down(&r, i) : 0);
	}
	for (i = 0; i < h; i++, from += w) {
		uint32_t *to = im->px + (size_t)(l.y0 + i) *
		    (size_t)im->stride + l.x0;
		float y = (float)(l.y0 + i) + 0.5f;
		/* Away from the corners, all of it is inside. */
		bool flat = (r.x1 - r.x0 >= 1 && y > r.y0 && y < r.y1) &&
		    (side <= 0 || (y > r.y0 + high && y < r.y1 - high));

		if (flat && g->opacity >= 1) {
			memcpy(to, from, (size_t)w * 4);
			continue;
		}
		for (k = 0; k < w; k++) {
			float x = (float)(l.x0 + k) + 0.5f, t = g->opacity *
			    (flat || (r.any && x > r.x0 + side && x < r.x1 -
			    side && y > r.y0 && y < r.y1) || !r.any ? 1 :
			    inside(&r, l.x0 + k, l.y0 + i));

			to[k] = t >= 1 ? from[k] : t <= 0 ? to[k] : blend(
			    to[k], from[k], t);
		}
	}
}

#ifdef __SSE2__
/* The sum of the four pixels around a place, each channel up to 255 * 128 *
 * 128. The place is in 32 bits for the pixel and 32 for what's between. */
static inline __m128i
around(const struct sheet_of_paper *p, int64_t x, int64_t y)
{
	__m128i none = _mm_setzero_si128(), up, down;
	int ix = (int)(x >> 32), iy = (int)(y >> 32), fx = (int)(x >> 25 & 127),
	    fy = (int)(y >> 25 & 127);
	const uint32_t *at;
	uint32_t c[4] = { 0 };
	int i;

	if (ix >= 0 && iy >= 0 && ix + 1 < p->w && iy + 1 < p->h) {
		at = p->px + (size_t)iy * (size_t)p->w + ix;
		up = _mm_loadl_epi64((const __m128i *)(const void *)at);
		down = _mm_loadl_epi64((const __m128i *)(const void *)(at +
		    p->w));
	} else {
		for (i = 0; i < 4; i++)
			if (ix + (i & 1) >= 0 && ix + (i & 1) < p->w && iy + (i
			    >> 1) >= 0 && iy + (i >> 1) < p->h)
				c[i] = p->px[(size_t)(iy + (i >> 1)) * (size_t)
				    p->w + (size_t)(ix + (i & 1))];
		up = _mm_loadl_epi64((const __m128i *)(const void *)c);
		down = _mm_loadl_epi64((const __m128i *)(const void *)(c + 2));
	}
	/* Left and right beside each other, for each channel */
	up = _mm_unpacklo_epi8(up, _mm_srli_si128(up, 4));
	down = _mm_unpacklo_epi8(down, _mm_srli_si128(down, 4));
	up = _mm_madd_epi16(_mm_unpacklo_epi8(up, none), _mm_set1_epi32(fx <<
	    16 | (128 - fx)));
	down = _mm_madd_epi16(_mm_unpacklo_epi8(down, none), _mm_set1_epi32(fx
	    << 16 | (128 - fx)));
	return _mm_madd_epi16(_mm_or_si128(up, _mm_slli_epi32(down, 16)),
	    _mm_set1_epi32(fy << 16 | (128 - fy)));
}

/* A row of a group that's turned, but not in depth. back is how it goes from
 * the picture to the paper, and many as in spots_for(). */
static void
row_turned(uint32_t *to, int x0, int x1, double y, const struct sheet_of_paper
    *p, const double *back, int many, float faint)
{
	const double one = 4294967296.0;
	__m128i none = _mm_setzero_si128(), sum, c;
	__m128 by = _mm_set1_ps(faint / (float)(many * many) / 16384), v, left;
	int64_t at[64][2], dx = (int64_t)(back[0] * one), dy = (int64_t)(
	    back[1] * one), w = (int64_t)p->w << 32, h = (int64_t)p->h << 32;
	int i, k, n = many * many;

	for (i = 0; i < n; i++) {
		double u = (double)x0 + ((double)(i % many) + 0.5) / many, t =
		    y + ((double)(i / many) + 0.5) / many;

		at[i][0] = (int64_t)((back[0] * u + back[2] * t + back[4] -
		    (double)p->x - 0.5) * one);
		at[i][1] = (int64_t)((back[1] * u + back[3] * t + back[5] -
		    (double)p->y - 0.5) * one);
	}
	for (k = x0; k < x1; k++) {
		sum = none;
		for (i = 0; i < n; i++) {
			if (at[i][0] > -(1LL << 32) && at[i][1] > -(1LL << 32)
			    && at[i][0] < w && at[i][1] < h)
				sum = _mm_add_epi32(sum, around(p, at[i][0],
				    at[i][1]));
			at[i][0] += dx;
			at[i][1] += dy;
		}
		if (_mm_movemask_epi8(_mm_cmpeq_epi32(sum, none)) == 0xffff)
			continue;
		v = _mm_mul_ps(_mm_cvtepi32_ps(sum), by);
		c = _mm_unpacklo_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128(
		    (int)to[k]), none), none);
		left = _mm_sub_ps(_mm_set1_ps(1), _mm_mul_ps(_mm_shuffle_ps(v,
		    v, 0xff), _mm_set1_ps(1.0f / 255)));
		v = _mm_add_ps(v, _mm_mul_ps(_mm_cvtepi32_ps(c), left));
		c = _mm_cvttps_epi32(_mm_add_ps(v, _mm_set1_ps(0.5f)));
		c = _mm_packs_epi32(c, c);
		to[k] = (uint32_t)_mm_cvtsi128_si32(_mm_packus_epi16(c, c));
	}
}
#endif

static void
group_draw(struct image *im, struct sight *s, int item)
{
	const struct item *t = &s->l->items[item];
	const struct bundle *g = &s->l->groups[t->group - 1];
	struct sheet_of_paper *p;
	float ox = g->fixed ? -s->fixed_x : -s->x, oy = g->fixed ? -s->fixed_y :
	    -s->y, want[4] = { 1e9f, 1e9f, -1e9f, -1e9f }, x, y, r[4] = { 1e9f,
	    1e9f, -1e9f, -1e9f }, down;
	bool deep;
	struct limits lim;
	struct sight own;
	int i, k, px, py, many, shift = (int)floorf(fminf(fmaxf(ox, -1e8f),
	    1e8f));

	if (g->flat || g->opacity <= 0.002f)
		return;
	lim = limit(im, floorf(g->clip[0] + ox + HALF), floorf(g->clip[1] + oy +
	    HALF), floorf(g->clip[2] + ox + HALF), floorf(g->clip[3] + oy +
	    HALF));
	if (lim.x1 <= lim.x0 || lim.y1 <= lim.y0)
		return;
	if (paint_moved(g, ox, oy, &x, &y)) {
		if (g->box->style->behind != NULL)
			backdrop(im, g, g->x + x, g->y + y, lim);
		/* It's only somewhere else, by whole pixels. */
		if (g->opacity > 0.998f && !g->apart && g->box->style->filter == NULL &&
		    g->box->style->clip_path == NULL && g->box->style->nmask ==
		    0) {
			struct image part = { im->px + (size_t)lim.y0 *
			    (size_t)im->stride + lim.x0, lim.x1 - lim.x0,
			    lim.y1 - lim.y0, im->stride };

			/* A frame's hole is made once it's known where. */
			if (s->places != NULL && has_frame(s->l, item))
				goto apart;
			own = *s;
			own.x = own.fixed_x = (float)lim.x0 - x;
			own.y = own.fixed_y = (float)lim.y0 - y;
			own.still_x -= (float)lim.x0;
			own.still_y -= (float)lim.y0;
			items_draw(&part, &own, item + 1, paint_shut(s->l,
			    item));
			s->papers = own.papers;
			if (own.next != 0)
				s->next = own.next;
			return;
		}
apart:
		want[0] = (float)lim.x0 - x;
		want[1] = (float)lim.y0 - y;
		want[2] = (float)lim.x1 - x;
		want[3] = (float)lim.y1 - y;
		p = paper(s, item, want);
		if (p == NULL)
			return;
		k = (int)(p->x + x);	/* where it is in the picture */
		many = (int)(p->y + y);
		lim.x0 = lim.x0 > k ? lim.x0 : k;
		lim.x1 = lim.x1 < p->w + k ? lim.x1 : p->w + k;
		lim.y0 = lim.y0 > many ? lim.y0 : many;
		lim.y1 = lim.y1 < p->h + many ? lim.y1 : p->h + many;
		for (py = lim.y0; py < lim.y1 && lim.x1 > lim.x0; py++)
			blend_pixels((enum blend)g->mix, im->px + (size_t)py *
			    (size_t)im->stride + lim.x0, p->px + (size_t)(py -
			    many) * (size_t)p->w + lim.x0 - k, (unsigned)(g->opacity * 255 + 0.5f),
			    lim.x1 - lim.x0);
		holes_on(im, s, p, g, ox, oy, lim);
		return;
	}
	matrix_rect(g->back, (float)lim.x0 - ox, (float)lim.y0 - oy,
	    (float)lim.x1 - ox, (float)lim.y1 - oy, want);
	if (want[0] > want[2])
		return;
	p = paper(s, item, want);
	if (p == NULL)
		return;
	matrix_rect(g->m, p->x, p->y, p->x + (float)p->w, p->y + (float)p->h,
	    r);
	if (r[0] > r[2])
		return;
	lim.x0 = (int)fmaxf((float)lim.x0, floorf(r[0] + ox) - 1);
	lim.y0 = (int)fmaxf((float)lim.y0, floorf(r[1] + oy) - 1);
	lim.x1 = (int)fminf((float)lim.x1, ceilf(r[2] + ox) + 1);
	lim.y1 = (int)fminf((float)lim.y1, ceilf(r[3] + oy) + 1);
	/* If it gets smaller, look at more than one place for each pixel. */
	many = spots_for(g->back, 0, 0);
	deep = g->back[6] != 0 || g->back[7] != 0;
	down = 1 / (float)many;
	for (py = lim.y0; py < lim.y1; py++) {
		uint32_t *to = im->px + (size_t)py * (size_t)im->stride;

#ifdef __SSE2__
		if (!deep && g->mix == BLEND_NOT && fabs(g->back[4]) < 1e8 &&
		    fabs(g->back[5]) < 1e8 && fabs(g->back[0]) + fabs(
		    g->back[1]) + fabs(g->back[2]) + fabs(g->back[3]) < 1e3) {
			double b[6];

			/* From the picture's corner, not that of the page */
			for (k = 0; k < 6; k++)
				b[k] = g->back[k] / g->back[8];
			b[4] -= b[0] * (double)ox + b[2] * (double)oy;
			b[5] -= b[1] * (double)ox + b[3] * (double)oy;
			row_turned(to, lim.x0, lim.x1, py, p, b, many,
			    g->opacity);
			continue;
		}
#endif
		for (px = lim.x0; px < lim.x1; px++) {
			float v[4] = { 0 }, left;
			uint32_t c = to[px], out = 0;

			/* The same wherever this part of the picture begins */
			k = px - shift;
			if (deep && ((k & 7) == 0 || px == lim.x0)) {
				many = spots_for(g->back, (float)((k & ~7) +
				    shift) - ox, (float)py - oy);
				down = 1 / (float)many;
			}
			for (i = 0; i < many * many; i++) {
				if (!matrix_at(g->back, (float)px + ((float)(i %
				    many) + 0.5f) * down - ox, (float)py +
				    ((float)(i / many) + 0.5f) * down - oy, &x,
				    &y))
					continue;
				x -= p->x + 0.5f;
				y -= p->y + 0.5f;
				if (x > -1 && y > -1 && x < (float)p->w && y <
				    (float)p->h)
					between(p, x, y, v);
			}
			if (v[3] == 0)
				continue;
			left = g->opacity * down * down;
			for (k = 0; k < 4; k++)
				v[k] *= left;
			if (g->mix != BLEND_NOT) {
				for (k = 0; k < 4; k++)
					out |= (uint32_t)fminf(v[k] + 0.5f, 255)
					    << k * 8;
				to[px] = blend_one((enum blend)g->mix, c, out);
				continue;
			}
			left = 1 - v[3] / 255;
			for (k = 0; k < 4; k++)
				out |= (uint32_t)fminf(v[k] + (float)(c >> k * 8
				    & 255) * left + 0.5f, 255) << k * 8;
			to[px] = out;
		}
	}
	holes_on(im, s, p, g, ox, oy, lim);
}

/* ---- Round corners that cut off what's in a box ----
 * What was there before is remembered, and put back outside of them. */

enum { ROUNDS = 12 };		/* one in the other */

struct opened {
	int id;
	struct round r;
	struct { struct limits l; uint32_t *px; } at[4];
	int n;
};

static struct round
round_inner(const struct rounded *o, float ox, float oy)
{
	const struct box *b = o->box;

	return round_within(round_of(b->style, o->x + ox, o->y + oy, b->w,
	    b->h), b->border);
}

int
paint_corners(const struct rounded *o, float x, float y, int at[4][4])
{
	struct round r = round_inner(o, x, y);
	float c[4], d[4], w = r.x1 - r.x0, h = r.y1 - r.y0;
	int i, n = 0;

	if (!r.any || !(r.x1 - r.x0 < 1e6f && r.y1 - r.y0 < 1e6f && fabsf(
	    r.x0) < 1e6f && fabsf(r.y0) < 1e6f) || r.x1 <= r.x0 || r.y1 <=
	    r.y0)
		return 0;
	for (i = 0; i < 4; i++) {
		c[i] = ceilf(r.r[i]);
		d[i] = ceilf(corner_down(&r, i));
	}
	/* Do they have pixels in common? */
	if (c[0] + c[1] > w || c[2] + c[3] > w || d[0] + d[3] > h || d[1] +
	    d[2] > h || (c[0] + c[2] > w && d[0] + d[2] > h) || (c[1] + c[3] >
	    w && d[1] + d[3] > h)) {
		at[0][0] = (int)floorf(r.x0);
		at[0][1] = (int)floorf(r.y0);
		at[0][2] = (int)ceilf(r.x1);
		at[0][3] = (int)ceilf(r.y1);
		return 1;
	}
	for (i = 0; i < 4; i++) {
		bool left = i == 0 || i == 3, top = i < 2;

		if (c[i] <= 0)
			continue;
		at[n][0] = (int)floorf(left ? r.x0 : r.x1 - c[i]);
		at[n][1] = (int)floorf(top ? r.y0 : r.y1 - d[i]);
		at[n][2] = (int)ceilf(left ? r.x0 + c[i] : r.x1);
		at[n++][3] = (int)ceilf(top ? r.y0 + d[i] : r.y1);
	}
	return n;
}

static void
round_open(struct image *im, const struct sight *s, struct opened *o, int id)
{
	const struct rounded *q = &s->l->rounds[id - 1];
	float ox = q->fixed ? -s->fixed_x : -s->x, oy = q->fixed ? -s->fixed_y :
	    -s->y;
	int at[4][4], i, y, n = paint_corners(q, ox, oy, at);

	o->id = id;
	o->n = 0;
	o->r = round_inner(q, ox, oy);
	for (i = 0; i < n; i++) {
		struct limits l = limit(im, (float)at[i][0], (float)at[i][1],
		    (float)at[i][2], (float)at[i][3]);
		size_t w = (size_t)(l.x1 - l.x0);
		uint32_t *px;

		if (l.x1 <= l.x0 || l.y1 <= l.y0)
			continue;
		px = xmalloc(w * (size_t)(l.y1 - l.y0) * 4);
		for (y = l.y0; y < l.y1; y++)
			memcpy(px + (size_t)(y - l.y0) * w, im->px + (size_t)y *
			    (size_t)im->stride + l.x0, w * 4);
		o->at[o->n].l = l;
		o->at[o->n++].px = px;
	}
}

static void
round_shut(struct image *im, struct opened *o)
{
	int i, x, y;

	for (i = 0; i < o->n; i++) {
		struct limits l = o->at[i].l;
		const uint32_t *was = o->at[i].px;

		for (y = l.y0; y < l.y1; y++) {
			uint32_t *row = im->px + (size_t)y * (size_t)im->stride;

			for (x = l.x0; x < l.x1; x++, was++) {
				float in;

				if (row[x] == *was)
					continue;
				in = inside(&o->r, x, y);
				if (in < 1)
					row[x] = blend(*was, row[x], in);
			}
		}
		free(o->at[i].px);
	}
}

/* Is something cut off by this one, or by one in it? */
static bool
round_has(const struct layout *l, int id, int round)
{
	while (round != 0 && round != id)
		round = l->rounds[round - 1].outer;
	return round != 0;
}

static void
items_draw(struct image *im, struct sight *s, int from, int to)
{
	struct opened open[ROUNDS];
	int i, k, n = 0;
	float here[4] = { s->x, s->y, s->x + (float)im->w, s->y + (float)
	    im->h };

	if (s->layer == LAYER_TOP)
		here[0] = here[1] = 3e9f;

	for (i = from; i < to; i++) {
		const struct item *t = &s->l->items[i];
		int want[ROUNDS], many = 0, id;

		if (i % FAR_ITEMS == 0 && from == 0 && to == s->l->nitems &&
		    paint_far(s->l, i, here)) {
			/* What isn't for all of these ends here. */
			for (k = i; k < i + FAR_ITEMS && k < to && n > 0; k++)
				while (n > 0 && !round_has(s->l, open[n - 1].id,
				    s->l->items[k].round))
					round_shut(im, &open[--n]);
			i += FAR_ITEMS - 1;
			continue;
		}

		if (s->layer != LAYER_ALL && from == 0 && t->stays != (s->layer
		    == LAYER_TOP)) {
			if (t->kind == ITEM_OPEN)
				i = paint_shut(s->l, i);
			continue;
		}
		if (t->round != (n > 0 ? open[n - 1].id : 0)) {
			for (id = t->round; id != 0 && many < ROUNDS; id =
			    s->l->rounds[id - 1].outer)
				want[many++] = id;
			/* Those that are the same stay. */
			for (k = 0; k < n && k < many && open[k].id ==
			    want[many - 1 - k]; k++)
				;
			while (n > k)
				round_shut(im, &open[--n]);
			for (; n < many; n++)
				round_open(im, s, &open[n], want[many - 1 - n]);
		}
		if (t->kind == ITEM_OPEN) {
			group_draw(im, s, i);
			i = paint_shut(s->l, i);
		} else
			item_draw(im, s, t);
	}
	while (n > 0)
		round_shut(im, &open[--n]);
}

void
paint(struct image *im, struct sight *s)
{
	const struct layout *l = s->l;
	struct round all = { .x1 = (float)im->w, .y1 = (float)im->h };
	float view_w = s->view_w > 0 ? s->view_w : all.x1, view_h = s->view_h >
	    0 ? s->view_h : all.y1;
	int i;

	s->next = 0;
	if (s->clear)
		for (i = 0; i < im->h; i++)
			memset(im->px + (size_t)i * (size_t)im->stride, 0,
			    (size_t)im->w * 4);
	if (s->clear && s->below != NULL && l != NULL)
		glass_below(im, s);
	if (s->clear)
		;
	else if (l == NULL || l->canvas_box == NULL || s->bare ||
	    l->canvas_box->style->bg >> 24 != 255 ||
	    l->canvas_box->style->bg_clip == W_text ||
	    l->canvas_box->style->bg_mixed != NULL)
		/* Or else the page has its own, which covers it. */
		fill_round(im, &all, s->dark ? 0xff1c1c1e : 0xffffffff);
	s->holes = NULL;
	if (s->places != NULL)
		s->places->n = 0;
	if (l == NULL)
		return;
	if (l->canvas_box != NULL && s->layer != LAYER_TOP) {
		const struct style *st = l->canvas_box->style;

		bool still = paint_still(st);

		background(im, s, st, &all, still ? -s->fixed_x : -s->x, still ?
		    -s->fixed_y : -s->y, still ? view_w : fmaxf(l->w, view_w),
		    still ? view_h : fmaxf(l->h, view_h), 1, NULL);
	}
	s->papers = NULL;
	s->still_x = -s->fixed_x;
	s->still_y = -s->fixed_y;
	s->lost = false;
	s->view_w = view_w;
	s->view_h = view_h;
	items_draw(im, s, 0, l->nitems);
	while (s->papers != NULL) {
		struct sheet_of_paper *p = s->papers;

		s->papers = p->next;
		if (!p->kept)
			free(p->px);
		free(p);
	}
	if (s->caret[2] > 0) {
		float x0 = fmaxf(s->caret[0], s->caret_cut[0]), y0 = fmaxf(
		    s->caret[1], s->caret_cut[1]), x1 = fminf(s->caret[0] +
		    s->caret[2], s->caret_cut[2]), y1 = fminf(s->caret[1] +
		    s->caret[3], s->caret_cut[3]);

		if (x1 > x0 && y1 > y0)
			fill(im, whole(x0), whole(y0), x1 - x0, whole(y1 -
			    y0), s->caret_color);
	}
	/* A frame around what Tab went to */
	for (i = 0; s->focus != NULL && i < l->nitems; i++) {
		const struct item *t = &l->items[i];
		float ox = t->fixed ? -s->fixed_x : -s->x, oy = t->fixed ?
		    -s->fixed_y : -s->y;
		struct round r;

		if (t->kind != ITEM_BOX || t->group != 0 || t->box->node !=
		    s->focus || t->box->made_up || (s->layer != LAYER_ALL &&
		    t->stays != (s->layer == LAYER_TOP)))
			continue;
		if (t->box->style->outline_said)
			return;		/* It has its own, or wants none. */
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
		float ox = t->fixed ? -s->fixed_x : -s->x, oy = t->fixed ?
		    -s->fixed_y : -s->y;

		if (t->kind != ITEM_TEXT || t->group != 0 || (s->layer !=
		    LAYER_ALL && t->stays != (s->layer == LAYER_TOP)))
			continue;
		while (n != NULL && n != s->focus)
			n = flat_up(n);
		if (n != NULL)
			fill(im, t->x + ox, t->y + oy + t->h - 2, t->w, 2,
			    s->accent);
	}
}

/* Does the page's background stay where it is when it's scrolled? */
bool
paint_still(const struct style *st)
{
	return st->nback > 0 && st->back[0].still;
}

/* The box whose scroll bar is there. aside: it's the one below it */
struct box *
paint_bar(const struct sight *s, float x, float y, bool *aside)
{
	const struct item *on = paint_at(s, x, y);
	int i, k;

	for (i = s->l != NULL ? s->l->nitems - 1 : -1; i >= 0; i--) {
		const struct item *t = &s->l->items[i];
		float px = t->fixed ? x : x + s->x, py = t->fixed ? y : y +
		    s->y, gx, gy, r[4];
		const struct box *b;

		if (t->kind != ITEM_BAR)
			continue;
		if (t->group != 0) {
			if (!layout_into(s->l, t->group, x, y, s->x, s->y, &gx,
			    &gy))
				continue;
			px = gx;
			py = gy;
		}
		if (px < t->clip[0] || px >= t->clip[2] || py < t->clip[1] || py
		    >= t->clip[3] || px < t->x || py < t->y || px >= t->x +
		    t->w || py >= t->y + t->h)
			continue;
		/* Nothing else may be in front of it. */
		for (b = on != NULL ? on->box : NULL; b != NULL && b != t->box;
		    b = b->parent)
			;
		if (on != NULL && b == NULL)
			continue;
		for (k = 0; k < 2; k++)
			if (layout_bar(t->box, k, r) && (k ? py >= t->y + r[1] -
			    3 : px >= t->x + r[0] - 3)) {
				*aside = k;
				return t->box;
			}
	}
	return NULL;
}

struct item *
paint_at(const struct sight *s, float x, float y)
{
	int i, group = 0;
	float gx = 0, gy = 0, here[4] = { x + s->x, y + s->y, x + s->x, y +
	    s->y };
	bool in = false;

	for (i = s->l != NULL ? s->l->nitems - 1 : -1; i >= 0; i--) {
		struct item *t = &s->l->items[i];
		float px = t->fixed ? x : x + s->x, py = t->fixed ? y : y +
		    s->y;

		/* Beginning at the last one of them */
		if (i % FAR_ITEMS == FAR_ITEMS - 1 && paint_far(s->l, i -
		    FAR_ITEMS + 1, here)) {
			i -= FAR_ITEMS - 1;
			continue;
		}
		if (t->kind >= ITEM_OPEN || t->box->style->pointer == W_none)
			continue;
		if (t->group != 0) {
			if (t->group != group) {
				group = t->group;
				in = layout_into(s->l, group, x, y, s->x, s->y,
				    &gx, &gy);
			}
			if (!in)
				continue;
			px = gx;
			py = gy;
		}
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
		if (t->group != 0 && !layout_into(s->l, t->group, x, y, s->x,
		    s->y, &qx, &qy))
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
	struct range g = { .a = a, .b = b };
	int i, from, to;

	buf_add(out, "", 0);
	/* They were numbered in the order that they're drawn in. */
	for (i = 0; i < l->nitems; i++) {
		const struct item *t = &l->items[i];

		if (t->kind != ITEM_TEXT || !part_of(&g, t, &from, &to) ||
		    t->piece->box->style->choose == W_none)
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
