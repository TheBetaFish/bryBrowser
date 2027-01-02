/* SPDX-License-Identifier: 0BSD */
/* Flexible boxes, from the CSS Flexible Box Layout specification */
#include "layoutint.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

struct unit {
	struct box *b;
	float base, size;	/* along the line, with borders but no margin */
	float least, most;
	float margins;		/* along the line */
	float cross;		/* with margins */
	bool set;
};

static bool
is_row(const struct box *b)
{
	return b->style->flex_direction == W_row ||
	    b->style->flex_direction == W_row_reverse;
}

static float
gap_of(struct len l, float w)
{
	return len_is(l) ? fmaxf(len_px(l, w), 0) : 0;
}

/* The children in the order that they want */
static int
items(struct place *p, struct box *b, struct unit **out, bool late)
{
	struct box *k;
	struct unit *v;
	int n = 0, i;

	for (k = b->first; k != NULL; k = k->next)
		n++;
	*out = v = xcalloc((size_t)n + 1, sizeof(*v));
	n = 0;
	for (k = b->first; k != NULL; k = k->next) {
		if (k->style->position == W_absolute || k->style->position ==
		    W_fixed) {
			if (late)
				box_late(p, k, b, b->border[LEFT] +
				    b->padding[LEFT], b->border[TOP] +
				    b->padding[TOP]);
			continue;
		}
		for (i = n++; i > 0 && v[i - 1].b->style->order >
		    k->style->order; i--)
			v[i] = v[i - 1];
		memset(&v[i], 0, sizeof(v[i]));
		v[i].b = k;
	}
	return n;
}

void
flex_measure(struct place *p, struct box *b, float *least, float *most)
{
	struct unit *v;
	int n = items(p, b, &v, false), i;
	float lo, hi, gap = gap_of(b->style->gap_column, 0);

	*least = *most = 0;
	for (i = 0; i < n; i++) {
		const struct style *st = v[i].b->style;

		box_measure(p, v[i].b, &lo, &hi);
		box_edges(v[i].b, 0);
		if (is_row(b)) {
			if (len_is(st->basis) && !len_has_pct(st->basis) &&
			    st->grow == 0) {
				float w = box_size_w(v[i].b, st->basis, -1) +
				    v[i].b->margin[LEFT] +
				    v[i].b->margin[RIGHT];

				hi = fmaxf(w, lo);
				if (st->shrink == 0)
					lo = hi;
			}
			hi += i > 0 ? gap : 0;
			if (b->style->flex_wrap == W_nowrap)
				*least += lo + (i > 0 ? gap : 0);
			else
				*least = fmaxf(*least, lo);
			*most += hi;
		} else {
			*least = fmaxf(*least, lo);
			*most = fmaxf(*most, hi);
		}
	}
	free(v);
}

/* Make the ones in a line longer or shorter, so that it's full. */
static void
fit(struct unit *v, int n, float room)
{
	float sum = 0, factor, left, over;
	bool grows;
	int i, round;

	for (i = 0; i < n; i++) {
		sum += fminf(fmaxf(v[i].base, v[i].least), v[i].most) +
		    v[i].margins;
		v[i].size = v[i].base;
		v[i].set = false;
	}
	grows = sum < room;
	for (i = 0; i < n; i++)
		if ((grows ? v[i].b->style->grow : v[i].b->style->shrink) ==
		    0 || (grows && v[i].base > v[i].most) || (!grows &&
		    v[i].base < v[i].least)) {
			v[i].set = true;
			v[i].size = fminf(fmaxf(v[i].base, v[i].least),
			    v[i].most);
		}
	for (round = 0; round <= n; round++) {
		bool any = false;

		left = room;
		factor = 0;
		for (i = 0; i < n; i++) {
			left -= v[i].margins + (v[i].set ? v[i].size :
			    v[i].base);
			if (!v[i].set) {
				any = true;
				factor += grows ? v[i].b->style->grow :
				    v[i].b->style->shrink * v[i].base;
			}
		}
		if (!any)
			return;
		if (grows && factor < 1)
			left *= factor;
		over = 0;
		for (i = 0; i < n; i++) {
			float want = v[i].base;

			if (v[i].set)
				continue;
			if (factor > 0 && (grows ? left > 0 : left < 0))
				want += left * (grows ? v[i].b->style->grow :
				    v[i].b->style->shrink * v[i].base) /
				    factor;
			v[i].size = fminf(fmaxf(want, v[i].least),
			    v[i].most);
			over += v[i].size - want;
		}
		for (i = 0; i < n; i++) {
			float share, want;

			if (v[i].set)
				continue;
			share = grows ? v[i].b->style->grow :
			    v[i].b->style->shrink * v[i].base;
			want = v[i].base + (factor > 0 && (grows ? left > 0 :
			    left < 0) ? left * share / factor : 0);
			if (over == 0 || (over > 0 && v[i].size > want) ||
			    (over < 0 && v[i].size < want))
				v[i].set = true;
		}
	}
}

static enum word
align_of(const struct box *b, const struct box *k)
{
	enum word a = k->style->align_self;

	if (a == W_auto)
		a = b->style->align_items;
	return a == W_normal ? W_stretch : a;
}

/* Where the first one goes, and what comes between them */
static void
spread(enum word how, float left, int n, float *start, float *between)
{
	*start = *between = 0;
	switch (how) {
	case W_center:
		*start = left / 2;
		break;
	case W_flex_end: case W_end: case W_right:
		*start = left;
		break;
	case W_space_between:
		if (left > 0 && n > 1)
			*between = left / (float)(n - 1);
		break;
	case W_space_around:
		if (left > 0) {
			*between = left / (float)n;
			*start = *between / 2;
		}
		break;
	case W_space_evenly:
		if (left > 0)
			*start = *between = left / (float)(n + 1);
		break;
	default:
		break;
	}
}

/* Put the ones in a line where they go in the other direction. */
static void
cross(struct place *p, struct box *b, struct unit *v, int n, float at,
    float high, bool row)
{
	float base = 0;
	int i;

	for (i = 0; row && i < n; i++)
		if (align_of(b, v[i].b) == W_baseline)
			base = fmaxf(base, v[i].b->margin[TOP] +
			    (v[i].b->base_first >= 0 ? v[i].b->base_first :
			    v[i].b->h));
	for (i = 0; i < n; i++) {
		struct box *k = v[i].b;
		const struct style *st = k->style;
		int s = row ? TOP : LEFT, e = row ? BOTTOM : RIGHT;
		float size = row ? k->h : k->w;
		float left = high - size - k->margin[s] - k->margin[e];
		bool auto_s = !len_is(st->margin[s]), auto_e =
		    !len_is(st->margin[e]);
		enum word a = align_of(b, k);
		float to = k->margin[s];

		if (a == W_stretch && row && !len_is(st->height) && !auto_s &&
		    !auto_e && st->ratio == 0 && k->kind != BOX_THING) {
			box_stretch(p, k, box_limit_h(k, high - k->margin[s] -
			    k->margin[e], -1));
			left = 0;
		}
		if (auto_s || auto_e) {
			if (left > 0)
				to += auto_s && auto_e ? left / 2 : auto_s ?
				    left : 0;
		} else if (a == W_center)
			to += left / 2;
		else if (a == W_flex_end || a == W_end || a == W_self_end)
			to += left;
		else if (a == W_baseline && row)
			to = base - (k->base_first >= 0 ? k->base_first :
			    k->h);
		if (row)
			k->y = b->border[TOP] + b->padding[TOP] + at + to;
		else
			k->x = b->border[LEFT] + b->padding[LEFT] + at + to;
	}
}

/* Put them along the line. */
static void
along(struct box *b, struct unit *v, int n, float room, float gap, bool row)
{
	const struct style *st = b->style;
	bool back = st->flex_direction == W_row_reverse ||
	    st->flex_direction == W_column_reverse;
	float left = room - gap * (float)(n - 1), start, between, at;
	int i, autos = 0, s = row ? LEFT : TOP, e = row ? RIGHT : BOTTOM;

	for (i = 0; i < n; i++) {
		struct box *k = v[i].b;

		left -= v[i].size + k->margin[s] + k->margin[e];
		autos += !len_is(k->style->margin[s]);
		autos += !len_is(k->style->margin[e]);
	}
	if (autos > 0 && left > 0) {
		for (i = 0; i < n; i++) {
			if (!len_is(v[i].b->style->margin[s]))
				v[i].b->margin[s] = left / (float)autos;
			if (!len_is(v[i].b->style->margin[e]))
				v[i].b->margin[e] = left / (float)autos;
		}
		left = 0;
	}
	spread(st->justify_content, left, n, &start, &between);
	at = start;
	for (i = 0; i < n; i++) {
		struct box *k = v[i].b;
		float to = at + k->margin[s];

		if (back)
			to = room - to - v[i].size;
		if (row)
			k->x = b->border[LEFT] + b->padding[LEFT] + to;
		else
			k->y = b->border[TOP] + b->padding[TOP] + to;
		at += k->margin[s] + v[i].size + k->margin[e] + gap + between;
	}
}

static float
flex_row(struct place *p, struct box *b, struct unit *v, int n, float w,
    float h)
{
	const struct style *st = b->style;
	float gap = gap_of(st->gap_column, w), row_gap = gap_of(st->gap_row,
	    h > 0 ? h : 0), at = 0, start = 0, between = 0;
	struct { int from, n; float high; } *line;
	int i, k, nlines = 0;
	bool turned = st->flex_wrap == W_wrap_reverse;

	line = xcalloc((size_t)n + 1, sizeof(*line));
	for (i = 0; i < n; i++) {
		struct unit *u = &v[i];
		const struct style *s = u->b->style;
		float lo, hi, m, v2;

		box_measure(p, u->b, &lo, &hi);
		box_edges(u->b, w);
		m = u->b->margin[LEFT] + u->b->margin[RIGHT];
		u->margins = m;
		u->base = box_size_w(u->b, s->basis, w);
		if (u->base < 0)
			u->base = box_size_w(u->b, s->width, w);
		if (u->base < 0 && u->b->kind == BOX_THING) {
			box_layout(p, u->b, w, h, -1, -1, NULL, 0, 0);
			u->base = u->b->w;
		}
		if (u->base < 0)
			u->base = hi - m;
		if (len_is(s->min_width))
			u->least = box_size_w(u->b, s->min_width, w);
		else {
			u->least = lo - m;
			v2 = box_size_w(u->b, s->width, w);
			if (v2 >= 0 && u->b->kind != BOX_THING && u->b->kind !=
			    BOX_TABLE)
				box_inside(p, u->b, &u->least, &hi);
			if (v2 >= 0)
				u->least = fminf(u->least, v2);
			if (s->overflow_x != W_visible)
				u->least = 0;
		}
		u->most = len_is(s->max_width) ? box_size_w(u->b,
		    s->max_width, w) : 1e9f;
		u->least = fmaxf(fminf(u->least, len_is(s->min_width) ? 1e9f :
		    u->most), box_extra_w(u->b));
		u->most = fmaxf(u->most, u->least);
	}
	/* Break them into lines. */
	for (i = 0; i < n; i = k) {
		float sum = 0;

		for (k = i; k < n; k++) {
			float one = fminf(fmaxf(v[k].base, v[k].least),
			    v[k].most) + v[k].margins + (k > i ? gap : 0);

			if (st->flex_wrap != W_nowrap && k > i && sum + one >
			    w + 0.02f)
				break;
			sum += one;
		}
		line[nlines].from = i;
		line[nlines++].n = k - i;
	}
	for (i = 0; i < nlines; i++) {
		struct unit *u = v + line[i].from;
		float up = 0, down = 0, high = 0;

		fit(u, line[i].n, w - gap * (float)(line[i].n - 1));
		for (k = 0; k < line[i].n; k++) {
			struct box *c = u[k].b;
			float m, tell = -1;

			if (h >= 0 && nlines == 1 && align_of(b, c) ==
			    W_stretch && !len_is(c->style->height) &&
			    c->style->ratio == 0 && c->kind != BOX_THING &&
			    len_is(c->style->margin[TOP]) &&
			    len_is(c->style->margin[BOTTOM]))
				tell = box_limit_h(c, h - c->margin[TOP] -
				    c->margin[BOTTOM], h);
			box_layout(p, c, w, h, u[k].size, tell, NULL, 0, 0);
			c->from = b;
			m = c->margin[TOP] + c->margin[BOTTOM];
			if (align_of(b, c) == W_baseline) {
				float base = c->margin[TOP] + (c->base_first >=
				    0 ? c->base_first : c->h);

				up = fmaxf(up, base);
				down = fmaxf(down, c->h + m - base);
			} else
				high = fmaxf(high, c->h + m);
		}
		line[i].high = fmaxf(high, up + down);
	}
	if (nlines == 1 && h >= 0 && st->flex_wrap == W_nowrap)
		line[0].high = h;
	else if (h >= 0) {
		float left = h - row_gap * (float)(nlines - 1);

		for (i = 0; i < nlines; i++)
			left -= line[i].high;
		if (st->align_content == W_normal || st->align_content ==
		    W_stretch) {
			for (i = 0; left > 0 && i < nlines; i++)
				line[i].high += left / (float)nlines;
		} else
			spread(st->align_content, left, nlines, &start,
			    &between);
	}
	at = start;
	for (k = 0; k < nlines; k++) {
		i = turned ? nlines - 1 - k : k;
		along(b, v + line[i].from, line[i].n, w, gap, true);
		cross(p, b, v + line[i].from, line[i].n, at, line[i].high,
		    true);
		at += line[i].high + (k < nlines - 1 ? row_gap + between : 0);
	}
	if (n > 0) {
		b->base_first = v[0].b->base_first >= 0 ? v[0].b->y +
		    v[0].b->base_first : -1;
		b->base = b->base_first;
	}
	free(line);
	return at;
}

static float
flex_column(struct place *p, struct box *b, struct unit *v, int n, float w,
    float h)
{
	float gap = gap_of(b->style->gap_row, h > 0 ? h : 0), sum = 0;
	float room;
	int i;

	for (i = 0; i < n; i++) {
		struct box *k = v[i].b;
		const struct style *s = k->style;
		float tell = -1, space, lo, hi;
		enum word a = align_of(b, k);

		box_edges(k, w);
		space = w - k->margin[LEFT] - k->margin[RIGHT];
		if (k->kind != BOX_THING && !len_is(s->width)) {
			if (a == W_stretch && len_is(s->margin[LEFT]) &&
			    len_is(s->margin[RIGHT]) && s->width.word ==
			    W_auto)
				tell = box_limit_w(p, k, space, w);
			else {
				box_measure(p, k, &lo, &hi);
				box_edges(k, w);
				hi -= k->margin[LEFT] + k->margin[RIGHT];
				lo -= k->margin[LEFT] + k->margin[RIGHT];
				tell = box_limit_w(p, k, fminf(fmaxf(lo,
				    space), hi), w);
			}
		}
		box_layout(p, k, w, h, tell, -1, NULL, 0, 0);
		k->from = b;
		v[i].margins = k->margin[TOP] + k->margin[BOTTOM];
		v[i].base = box_size_h(k, s->basis, h);
		if (v[i].base < 0)
			v[i].base = k->h;
		v[i].least = len_is(s->min_height) ? fmaxf(box_size_h(k,
		    s->min_height, h), 0) : s->overflow_y != W_visible ?
		    box_extra_h(k) : fminf(k->h, fmaxf(k->full_h,
		    box_extra_h(k)));
		v[i].most = len_is(s->max_height) ? box_size_h(k,
		    s->max_height, h) : -1;
		if (v[i].most < 0)
			v[i].most = 1e9f;
		v[i].most = fmaxf(v[i].most, v[i].least);
		v[i].size = fminf(fmaxf(v[i].base, v[i].least), v[i].most);
		sum += v[i].size + v[i].margins + (i > 0 ? gap : 0);
	}
	room = h >= 0 ? h : box_limit_h(b, sum + box_extra_h(b), -1) -
	    box_extra_h(b);
	if (room != sum)
		fit(v, n, room - gap * (float)(n - 1));
	for (i = 0; i < n; i++)
		if (v[i].size != v[i].b->h) {
			if (v[i].b->kind == BOX_THING)
				v[i].b->h = v[i].size;
			else
				box_layout(p, v[i].b, w, h, v[i].b->w,
				    v[i].size, NULL, 0, 0);
		}
	along(b, v, n, room, gap, false);
	cross(p, b, v, n, 0, w, false);
	if (n > 0 && v[0].b->base_first >= 0)
		b->base = b->base_first = v[0].b->y + v[0].b->base_first;
	return sum;
}

float
flex_layout(struct place *p, struct box *b, float w, float h)
{
	struct unit *v;
	int n = items(p, b, &v, true);
	float r = is_row(b) ? flex_row(p, b, v, n, w, h) :
	    flex_column(p, b, v, n, w, h);

	free(v);
	return r;
}

/* The box became higher after it was done. */
void
flex_stretch(struct place *p, struct box *b)
{
	struct unit *v;
	int n = items(p, b, &v, false), i;
	float h = b->h - box_extra_h(b), w = b->w - box_extra_w(b);

	/* Now it's known what 100% is. */
	for (i = 0; i < n; i++) {
		struct box *k = v[i].b;

		if (len_has_pct(k->style->height) && k->kind != BOX_THING)
			box_layout(p, k, w, h, k->w, box_limit_h(k,
			    box_size_h(k, k->style->height, h), h), NULL, 0, 0);
	}
	if (is_row(b)) {
		if (b->style->flex_wrap == W_nowrap)
			cross(p, b, v, n, 0, h, true);
	} else {
		float gap = gap_of(b->style->gap_row, h), sum = gap *
		    (float)(n - 1);
		bool grows = false;

		for (i = 0; i < n; i++) {
			struct box *k = v[i].b;
			const struct style *s = k->style;

			v[i].base = v[i].least = v[i].size = k->h;
			v[i].most = len_is(s->max_height) &&
			    !len_has_pct(s->max_height) ? box_size_h(k,
			    s->max_height, -1) : 1e9f;
			v[i].margins = k->margin[TOP] + k->margin[BOTTOM];
			sum += v[i].size + v[i].margins;
			grows = grows || s->grow > 0;
		}
		if (grows && sum < h) {
			fit(v, n, h - gap * (float)(n - 1));
			for (i = 0; i < n; i++)
				if (v[i].size != v[i].b->h)
					box_layout(p, v[i].b, w, h, v[i].b->w,
					    v[i].size, NULL, 0, 0);
		}
		along(b, v, n, h, gap, false);
	}
	free(v);
}

void
flex_alone(const struct box *in, const struct box *b, float *x, float *y)
{
	const struct style *st = in->style;
	bool row = is_row(in), back = st->flex_direction == W_row_reverse ||
	    st->flex_direction == W_column_reverse;
	float w = in->w - box_extra_w(in) - b->w - b->margin[LEFT] -
	    b->margin[RIGHT];
	float h = in->h - box_extra_h(in) - b->h - b->margin[TOP] -
	    b->margin[BOTTOM];
	enum word a = align_of(in, b), j = st->justify_content;
	float main, across;

	main = j == W_center || j == W_space_around || j == W_space_evenly ?
	    0.5f : j == W_flex_end || j == W_end ? 1 : 0;
	if (back && j != W_end && j != W_start)
		main = 1 - main;
	across = a == W_center ? 0.5f : a == W_flex_end || a == W_end ||
	    a == W_self_end ? 1 : 0;
	*x = (row ? main : across) * w;
	*y = (row ? across : main) * h;
}
