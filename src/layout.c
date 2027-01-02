/* SPDX-License-Identifier: 0BSD */
/* Blocks, floats, and what's placed by itself; and the order that things are
 * drawn in. From the CSS 2 specification. */
#include "layoutint.h"
#include "cssint.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- Sizes ---- */

float
box_extra_w(const struct box *b)
{
	return b->border[LEFT] + b->border[RIGHT] + b->padding[LEFT] +
	    b->padding[RIGHT];
}

float
box_extra_h(const struct box *b)
{
	return b->border[TOP] + b->border[BOTTOM] + b->padding[TOP] +
	    b->padding[BOTTOM];
}

void
box_edges(struct box *b, float space_w)
{
	const struct style *st = b->style;
	int i;

	if (space_w < 0)
		space_w = 0;
	for (i = 0; i < 4; i++) {
		b->margin[i] = len_is(st->margin[i]) ?
		    len_px(st->margin[i], space_w) : 0;
		b->padding[i] = fmaxf(len_px(st->padding[i], space_w), 0);
		b->border[i] = st->border_width[i];
	}
	if (b->kind == BOX_ROW || b->kind == BOX_GROUP) {
		memset(b->margin, 0, sizeof(b->margin));
		memset(b->padding, 0, sizeof(b->padding));
		memset(b->border, 0, sizeof(b->border));
	}
	if (b->kind == BOX_CELL && !b->in_line)
		memset(b->margin, 0, sizeof(b->margin));
	if (b->kind == BOX_TABLE && st->collapse == W_collapse)
		memset(b->padding, 0, sizeof(b->padding));
}

/* What the shares of the space in margins and paddings come to. They count as
 * nothing when a box is measured. */
static float
shares(const struct style *st, float space_w)
{
	const struct len *all[4] = { &st->margin[LEFT], &st->margin[RIGHT],
	    &st->padding[LEFT], &st->padding[RIGHT] };
	float sum = 0;
	int i;

	for (i = 0; i < 4; i++)
		if (len_has_pct(*all[i]))
			sum += len_px(*all[i], space_w) - len_px(*all[i], 0);
	return sum;
}

float
box_size_w(const struct box *b, struct len l, float space_w)
{
	float v;

	if (!len_is(l) || (space_w < 0 && len_has_pct(l)))
		return -1;
	v = len_px(l, space_w);
	if (b->style->box_sizing == W_content_box)
		return fmaxf(v, 0) + box_extra_w(b);
	return fmaxf(v, box_extra_w(b));
}

float
box_size_h(const struct box *b, struct len l, float space_h)
{
	float v;

	if (!len_is(l) || (space_h < 0 && len_has_pct(l)))
		return -1;
	v = len_px(l, space_h);
	if (b->style->box_sizing == W_content_box)
		return fmaxf(v, 0) + box_extra_h(b);
	return fmaxf(v, box_extra_h(b));
}

/* A width that's a word */
static float
word_width(struct place *p, struct box *b, struct len l, float space_w)
{
	float least, most, m = b->margin[LEFT] + b->margin[RIGHT];

	if (l.word != W_min_content && l.word != W_max_content &&
	    l.word != W_fit_content)
		return -1;
	box_measure(p, b, &least, &most);
	m -= shares(b->style, fmaxf(space_w, 0));
	least -= m;
	most -= m;
	if (l.word == W_min_content)
		return least;
	if (l.word == W_max_content || space_w < 0)
		return most;
	return fminf(fmaxf(least, space_w - m), most);
}

float
box_limit_w(struct place *p, struct box *b, float w, float space_w)
{
	float v = box_size_w(b, b->style->max_width, space_w);

	if (v < 0)
		v = word_width(p, b, b->style->max_width, space_w);
	if (v >= 0 && w > v)
		w = v;
	v = box_size_w(b, b->style->min_width, space_w);
	if (v < 0)
		v = word_width(p, b, b->style->min_width, space_w);
	if (v >= 0 && w < v)
		w = v;
	return fmaxf(w, box_extra_w(b));
}

float
box_limit_h(const struct box *b, float h, float space_h)
{
	float v = box_size_h(b, b->style->max_height, space_h);

	if (v >= 0 && h > v)
		h = v;
	v = box_size_h(b, b->style->min_height, space_h);
	if (v >= 0 && h < v)
		h = v;
	return fmaxf(h, box_extra_h(b));
}

static void
edges_keep(const struct box *b, float *was)
{
	memcpy(was, b->margin, sizeof(b->margin));
	memcpy(was + 4, b->border, sizeof(b->border));
	memcpy(was + 8, b->padding, sizeof(b->padding));
}

static void
edges_back(struct box *b, const float *was)
{
	memcpy(b->margin, was, sizeof(b->margin));
	memcpy(b->border, was + 4, sizeof(b->border));
	memcpy(b->padding, was + 8, sizeof(b->padding));
}

/* ---- What's known from before ----
 * A box that's laid out in the same space comes out the same. Often that's
 * asked several times, and mostly nothing in it has changed since the whole
 * page was laid out the last time. So what came out for the last few spaces is
 * kept. What's in the box is only right for one of them, though. */

struct fit {
	float space[4];		/* what box_layout() was told */
	float w, h, want_h, base, base_first, below, full_h, flow_h;
};

struct fits {
	struct fit fit[4];
	int n, next;
	int has, want;		/* what's inside is for that one; and that was
				 * asked for the last time. Or -1 */
	/* After that, its height was changed to this: -1 if it wasn't, and -2
	 * if it was more than once */
	float has_h, want_h;
	struct fit after;	/* what came out of that */
	bool listed;		/* as unsure */
};

static bool nobody(const struct box *b);
static bool holds_late(const struct box *b);
static void layout_new(struct place *p, struct box *b, float space_w,
    float space_h, float tell_w, float tell_h, struct flow *flow, float x,
    float y);
static void fits_add(struct place *p, struct box *b, const float *space);

static bool
fits_inside(const struct fits *f)
{
	return f->want < 0 || (f->has == f->want && f->has_h == f->want_h);
}

static void
unsure_add(struct place *p, struct box *b)
{
	if (b->fits->listed)
		return;
	b->fits->listed = true;
	if (p->nunsure == p->unsure_room) {
		p->unsure_room = p->unsure_room * 2 + 32;
		p->unsure = xrealloc(p->unsure, sizeof(*p->unsure) *
		    (size_t)p->unsure_room);
	}
	p->unsure[p->nunsure++] = b;
}

/* What's in it was used for something else. */
static void
unfit(struct place *p, struct box *b)
{
	if (b->fits == NULL)
		return;
	b->fits->has = -1;
	if (b->fits->want >= 0)
		unsure_add(p, b);
}

static void
fit_take(const struct box *b, struct fit *t)
{
	t->w = b->w;
	t->h = b->h;
	t->want_h = b->want_h;
	t->base = b->base;
	t->base_first = b->base_first;
	t->below = b->below;
	t->full_h = b->full_h;
	t->flow_h = b->flow_h;
}

static void
fit_give(struct box *b, const struct fit *t)
{
	b->w = t->w;
	b->h = t->h;
	b->want_h = t->want_h;
	b->base = t->base;
	b->base_first = t->base_first;
	b->below = t->below;
	b->full_h = t->full_h;
	b->flow_h = t->flow_h;
}

/* Now what's in it is needed as it was asked for the last time. */
static void
fits_make(struct place *p, struct box *b)
{
	struct fits *f = b->fits;
	float margin[4], s[4], h = f->want_h == -1 ? -1 : b->h;

	memcpy(s, f->fit[f->want].space, sizeof(s));
	memcpy(margin, b->margin, sizeof(margin));
	layout_new(p, b, s[0], s[1], s[2], s[3], NULL, 0, 0);
	fits_add(p, b, s);
	if (h >= 0)
		box_stretch(p, b, h);
	memcpy(b->margin, margin, sizeof(margin));
}

/* All that was only looked up, but wasn't the last thing that was done */
static void
settle(struct place *p)
{
	struct box *b;

	while (p->nunsure > 0) {
		b = p->unsure[--p->nunsure];
		b->fits->listed = false;
		if (!fits_inside(b->fits))
			fits_make(p, b);
	}
}

/* Does it go by where something else is? */
static bool
is_tied(const struct style *st)
{
	return st->anchor_area != NULL || st->by_anchor[0] != NULL ||
	    st->by_anchor[1] != NULL || st->by_anchor[2] != NULL ||
	    st->by_anchor[3] != NULL || st->size_anchor[0] != NULL ||
	    st->size_anchor[1] != NULL;
}

/* Those in k that are placed in something outside of b, or next to something
 * that could have moved, are placed again. */
static void
late_again(struct place *p, struct box *b, struct box *in)
{
	struct box *k, *up;

	for (k = in->first; k != NULL; k = k->next) {
		if (k->late_from != NULL) {
			up = k->style->position == W_fixed ? NULL : k->parent;
			while (up != NULL && up != b && (!holds_late(up) ||
			    nobody(up)))
				up = up->parent;
			if (up == NULL || (up == b && (!holds_late(b) ||
			    nobody(b))) || is_tied(k->style)) {
				if (!k->waits)
					box_late(p, k, k->late_from,
					    k->late_x, k->late_y);
				continue;
			}
		}
		if (k->leaks)
			late_again(p, b, k);
	}
}

/* There's another height for those that are placed in b. */
static void
lates_again(struct place *p, struct box *b)
{
	struct box *k;

	for (k = b->first; k != NULL; k = k->next)
		if (k->waits)
			;
		else if (k->late_from != NULL)
			box_late(p, k, k->late_from, k->late_x, k->late_y);
		else if (k->lates)
			lates_again(p, k);
}

static void
lates_tell(struct box *b)
{
	for (b = b->parent; b != NULL; b = b->parent)
		b->lates = true;
}

/* Floats outside of it would matter, and so would those in it for others. */
static bool
fits_same(struct place *p, struct box *b, const float *space,
    const struct flow *flow)
{
	struct fits *f = b->fits;
	int i;

	if (f == NULL || p->cut > 0 || (flow != NULL && flow->n > 0 &&
	    !b->own_flow) || b->lent[0] != NULL || b->lent[1] != NULL)
		return false;
	for (i = 0; i < f->n; i++)
		if (memcmp(f->fit[i].space, space, sizeof(f->fit[i].space)) ==
		    0)
			break;
	if (i == f->n)
		return false;
	fit_give(b, &f->fit[i]);
	f->want = i;
	f->want_h = -1;
	b->done = true;
	if (!fits_inside(f))
		unsure_add(p, b);
	if (b->lates)
		lates_tell(b);
	if (b->leaks)
		late_again(p, b, b);
	return true;
}

static void
fits_add(struct place *p, struct box *b, const float *space)
{
	struct fits *f = b->fits;
	int i;

	if (f == NULL) {
		f = b->fits = arena_get(p->a, sizeof(*f));
		f->has = -1;
	}
	for (i = 0; i < f->n; i++)
		if (memcmp(f->fit[i].space, space, sizeof(f->fit[i].space)) ==
		    0)
			break;
	if (i == f->n) {
		i = f->next;
		f->next = (i + 1) % COUNT(f->fit);
		f->n = f->n < COUNT(f->fit) ? f->n + 1 : f->n;
		memcpy(f->fit[i].space, space, sizeof(f->fit[i].space));
	}
	fit_take(b, &f->fit[i]);
	f->has = f->want = i;
	f->has_h = f->want_h = -1;
}

/* Its style was made for something else, or for nothing in particular. */
static bool
nobody(const struct box *b)
{
	return b->made_up && !b->styled;
}

/* Is it only as wide as what's in it? */
static bool
shrinks(const struct box *b)
{
	return b->out || b->in_line || b->kind == BOX_TABLE || (b->node != NULL
	    && !b->made_up && b->node->tag == TAG_button);
}

/* The width of the box, when nothing around it decides that */
static float
box_width(struct place *p, struct box *b, float space_w)
{
	const struct style *st = b->style;
	float w, least, most, m = b->margin[LEFT] + b->margin[RIGHT];

	w = box_size_w(b, st->width, space_w);
	if (w < 0)
		w = word_width(p, b, st->width, space_w);
	if (w < 0 && st->ratio > 0 && len_is(st->height) && shrinks(b) &&
	    !len_has_pct(st->height))
		w = (box_size_h(b, st->height, -1) - box_extra_h(b)) *
		    st->ratio + box_extra_w(b);
	if (w < 0 && shrinks(b)) {
		float more = shares(st, space_w);

		box_measure(p, b, &least, &most);
		w = fminf(fmaxf(least + more, space_w), most + more) - m;
	} else if (w < 0)
		w = space_w - m;
	w = box_limit_w(p, b, w, space_w);
	if (b->kind == BOX_TABLE) {	/* never narrower than its words */
		box_measure(p, b, &least, &most);
		w = fmaxf(w, least - m);
	}
	return w;
}

/* Pictures and fields */
static void
thing_layout(struct place *p, struct box *b, float space_w, float space_h,
    float tell_w, float tell_h)
{
	const struct style *st = b->style;
	float nw = 0, nh = 0, ratio = 0, w, h, v, ew = box_extra_w(b), eh =
	    box_extra_h(b);
	bool auto_w, auto_h;

	p->size(b->node, st, &nw, &nh, &ratio);
	if (st->ratio > 0)
		ratio = st->ratio;
	w = tell_w >= 0 ? tell_w : box_size_w(b, st->width, space_w);
	h = tell_h >= 0 ? tell_h : box_size_h(b, st->height, space_h);
	auto_w = w < 0;
	auto_h = h < 0;
	if (auto_w && auto_h) {
		w = nw + ew;
		h = nh + eh;
		if (nw <= 0 && ratio > 0 && b->node->tag == TAG_svg)
			w = space_w;
		if (ratio > 0)
			h = (w - ew) / ratio + eh;
	} else if (auto_w)
		w = ratio > 0 ? (h - eh) * ratio + ew : nw + ew;
	else if (auto_h)
		h = ratio > 0 ? (w - ew) / ratio + eh : nh + eh;
	if (tell_w < 0) {
		v = box_limit_w(p, b, w, space_w);
		if (v != w && ratio > 0 && auto_h)
			h = (v - ew) / ratio + eh;
		w = v;
	}
	if (tell_h < 0) {
		v = box_limit_h(b, h, space_h);
		if (v != h && ratio > 0 && auto_w && tell_w < 0)
			w = box_limit_w(p, b, (v - eh) * ratio + ew, space_w);
		h = v;
	}
	b->w = w;
	b->h = h;
	b->base = b->base_first = -1;
	/* Fields have text in them, which stands on the line. */
	if (b->node->tag == TAG_input || b->node->tag == TAG_select) {
		const char *type = node_attr(b->node, "type");

		if (type == NULL || !(same(type, "checkbox") ||
		    same(type, "radio") || same(type, "image")))
			b->base = b->base_first = h / 2 + st->font_size *
			    0.34f;
	}
}

/* The same for what's in it, whatever width it says itself */
void
box_inside(struct place *p, struct box *b, float *least, float *most)
{
	float lo = 0, hi = 0;

	if (b->style->holder != W_normal && !nobody(b)) {
		/* What's in a container doesn't make it wide. */
		*least = *most = box_extra_w(b);
		return;
	}
	if (b->in_least >= 0) {
		*least = b->in_least + box_extra_w(b);
		*most = b->in_most + box_extra_w(b);
		return;
	}
	unfit(p, b);
	switch (b->kind) {
	case BOX_FLEX:
		flex_measure(p, b, &lo, &hi);
		break;
	case BOX_GRID:
		grid_measure(p, b, &lo, &hi);
		break;
	case BOX_TABLE:
		table_measure(p, b, &lo, &hi);
		break;
	default:
		if (b->lines)
			lines_measure(p, b, &lo, &hi);
		else {
			struct box *k;
			float a, c, floats = 0;

			for (k = b->first; k != NULL;
			    k = k->next) {
				if (k->out && k->style->
				    floating == W_none)
					continue;
				box_measure(p, k, &a, &c);
				lo = fmaxf(lo, a);
				if (k->out) {
					floats += c;
					hi = fmaxf(hi, floats);
				} else {
					hi = fmaxf(hi, c +
					    (k->own_flow ?
					    floats : 0));
					floats = 0;
				}
			}
		}
		if (columns_has(b))
			columns_measure_in(b, &lo, &hi);
		break;
	}
	b->in_least = lo;
	b->in_most = hi;
	*least = lo + box_extra_w(b);
	*most = hi + box_extra_w(b);
}

void
box_measure(struct place *p, struct box *b, float *least, float *most)
{
	const struct style *st = b->style;
	float lo = 0, hi = 0, w, v, m, was[12];

	if (b->least >= 0) {
		*least = b->least;
		*most = b->most;
		return;
	}
	unfit(p, b);
	edges_keep(b, was);
	box_edges(b, 0);
	if (b->kind == BOX_THING) {
		thing_layout(p, b, -1, -1, -1, -1);
		lo = hi = b->w;
		/* One that's as wide as there's room can be narrow. */
		if (len_has_pct(st->width) || len_has_pct(st->max_width))
			lo = 0;
	} else {
		w = box_size_w(b, st->width, -1);
		if (w >= 0 && b->kind != BOX_TABLE)
			lo = hi = w;
		else {
			box_inside(p, b, &lo, &hi);
			if (w >= 0) {
				lo = fmaxf(lo, w);
				hi = lo;
			}
			if (st->overflow_x != W_visible && b->kind !=
			    BOX_TABLE && b->kind != BOX_CELL)
				lo = box_extra_w(b);
		}
		v = box_size_w(b, st->max_width, -1);
		if (v >= 0) {
			hi = fminf(hi, v);
			lo = fminf(lo, v);
		}
		v = box_size_w(b, st->min_width, -1);
		if (v >= 0) {
			lo = fmaxf(lo, v);
			hi = fmaxf(hi, v);
		}
	}
	m = b->margin[LEFT] + b->margin[RIGHT];
	b->least = *least = fmaxf(ceilf(lo + m - 0.01f), 0);
	b->most = *most = fmaxf(ceilf(hi + m - 0.01f), b->least);
	edges_back(b, was);
}

/* ---- Floats ---- */

/* shape-outside: the outline as points, from the corner of the box with its
 * margins. NULL if there's none that's known here. more: the margin, or 0 if
 * it's in there already */
static const float *
shape_read(struct place *p, const struct box *b, float w, float h, int *n,
    float *more)
{
	enum { ROUND = 48 };
	const struct style *st = b->style;
	struct span all = { st->shape_outside, strlen(st->shape_outside) },
	    one, in, s;
	float x0 = 0, y0 = 0, x1 = w, y1 = h, *v, rx, ry, cx, cy;
	struct span shape = { NULL, 0 };
	struct len l[4];
	int i, k, room;

	/* The box that it's measured from may be said, too. */
	while (span_next(&all, &one, ' ')) {
		int in_by = span_is(one, "border-box") ? 1 : span_is(one,
		    "padding-box") ? 2 : span_is(one, "content-box") ? 3 : 0;

		if (one.s[one.n - 1] == ')')
			shape = one;
		if (in_by > 0) {
			x0 += b->margin[LEFT];
			y0 += b->margin[TOP];
			x1 -= b->margin[RIGHT];
			y1 -= b->margin[BOTTOM];
		}
		if (in_by > 1) {
			x0 += b->border[LEFT];
			y0 += b->border[TOP];
			x1 -= b->border[RIGHT];
			y1 -= b->border[BOTTOM];
		}
		if (in_by > 2) {
			x0 += b->padding[LEFT];
			y0 += b->padding[TOP];
			x1 -= b->padding[RIGHT];
			y1 -= b->padding[BOTTOM];
		}
	}
	w = x1 - x0;
	h = y1 - y0;
	if (shape.s == NULL || span_call(shape, "inset", &in)) {
		for (i = 0; i < 4; i++)
			l[i] = (struct len){ .word = W_length };
		if (shape.s != NULL) {
			for (i = 0; i < 4 && span_next(&in, &one, ' ') &&
			    !span_is(one, "round"); i++)
				if (!css_length(st, one, &l[i]))
					return NULL;
			if (i == 1)
				l[1] = l[0];
			if (i < 3)
				l[2] = l[0];
			if (i < 4)
				l[3] = l[1];
		}
		x0 += len_px(l[3], w);
		y0 += len_px(l[0], h);
		x1 -= len_px(l[1], w);
		y1 -= len_px(l[2], h);
		v = arena_get(p->a, sizeof(*v) * 8);
		v[0] = v[6] = x0;
		v[2] = v[4] = x1;
		v[1] = v[3] = y0;
		v[5] = v[7] = y1;
		*n = 4;
		return v;
	}
	if (span_call(shape, "polygon", &in)) {
		for (room = 1, i = 0; i < (int)in.n; i++)
			room += in.s[i] == ',';
		v = arena_get(p->a, sizeof(*v) * 2 * (size_t)room);
		for (*n = 0; span_next(&in, &one, ',') && *n < room;) {
			if (!span_next(&one, &s, ' ') || !css_length(st, s,
			    &l[0]) || !span_next(&one, &s, ' ') || !css_length(
			    st, s, &l[1]))
				continue;	/* like evenodd */
			v[*n * 2] = x0 + len_px(l[0], w);
			v[*n * 2 + 1] = y0 + len_px(l[1], h);
			(*n)++;
		}
		return *n > 2 ? v : NULL;
	}
	k = span_call(shape, "circle", &in) ? 1 : span_call(shape, "ellipse",
	    &in) ? 2 : 0;
	if (k == 0)
		return NULL;
	l[0] = l[1] = (struct len){ .word = W_none };
	l[2] = l[3] = (struct len){ .pct = 50, .word = W_length };
	for (i = 0; span_next(&in, &one, ' ');) {
		if (span_is(one, "at")) {
			i = 2;
			continue;
		}
		if (i >= 4)
			break;
		if (i >= 2) {
			bool end = span_is(one, "right") || span_is(one,
			    "bottom"), start = span_is(one, "left") || span_is(
			    one, "top");
			int to = span_is(one, "top") || span_is(one,
			    "bottom") ? 3 : span_is(one, "left") || span_is(
			    one, "right") ? 2 : i;

			if (end || start)
				l[to] = (struct len){ .pct = end ? 100 : 0,
				    .word = W_length };
			else if (!span_is(one, "center"))
				css_length(st, one, &l[to]);
			i++;
			continue;
		}
		if (!css_length(st, one, &l[i]))
			l[i].word = span_is(one, "farthest-side") ? W_cover :
			    W_none;
		i++;
	}
	cx = x0 + len_px(l[2], w);
	cy = y0 + len_px(l[3], h);
#define SIDE(l, a, c) ((l).word == W_cover ? fmaxf(a, c) : fminf(a, c))
	rx = len_is(l[0]) ? len_px(l[0], k == 1 ? hypotf(w, h) / sqrtf(2) :
	    w) : SIDE(l[0], cx - x0, x1 - cx);
	ry = k == 1 ? rx : len_is(l[1]) ? len_px(l[1], h) : SIDE(l[1], cy - y0,
	    y1 - cy);
	if (k == 1 && !len_is(l[0]))
		rx = ry = SIDE(l[0], rx, SIDE(l[0], cy - y0, y1 - cy));
#undef SIDE
	rx += *more;
	ry += *more;
	*more = 0;
	v = arena_get(p->a, sizeof(*v) * 2 * ROUND);
	for (i = 0; i < ROUND; i++) {
		v[i * 2] = cx + rx * cosf((float)i * 2 * (float)M_PI / ROUND);
		v[i * 2 + 1] = cy + ry * sinf((float)i * 2 * (float)M_PI /
		    ROUND);
	}
	*n = ROUND;
	return v;
}

/* How far the shape goes to both sides between y0 and y1. False: it isn't
 * there */
static bool
shape_reach(const struct side *s, float y0, float y1, float *x0, float *x1)
{
	float lo = 1e30f, hi = -1e30f;
	int i;

	y0 -= s->y0 + s->around;
	y1 -= s->y0 - s->around;
	for (i = 0; i < s->nshape; i++) {
		const float *a = s->shape + i * 2, *c = s->shape + (i + 1) %
		    s->nshape * 2;
		float top = fminf(a[1], c[1]), end = fmaxf(a[1], c[1]), t;
		float at[2];
		int k;

		if (end < y0 || top > y1)
			continue;
		at[0] = fmaxf(top, y0);
		at[1] = fminf(end, y1);
		for (k = 0; k < 2; k++) {
			float x;

			t = c[1] == a[1] ? (float)k : (at[k] - a[1]) / (c[1] -
			    a[1]);
			x = a[0] + (c[0] - a[0]) * t;
			lo = fminf(lo, x);
			hi = fmaxf(hi, x);
		}
	}
	if (hi < lo)
		return false;
	/* Never more than the box itself */
	*x0 = fmaxf(s->x0 + lo - s->around, *x0);
	*x1 = fminf(s->x0 + hi + s->around, *x1);
	return true;
}

void
flow_space(const struct flow *f, float y, float h, float *x0, float *x1)
{
	int i;

	for (i = 0; f != NULL && i < f->n; i++) {
		const struct side *s = &f->v[i];

		if (s->y1 <= y + 0.01f || s->y0 >= y + h - 0.01f ||
		    s->x1 <= s->x0)
			continue;
		if (s->shape != NULL) {
			float a = s->x0, c = s->x1;

			if (!shape_reach(s, y, y + h, &a, &c))
				continue;
			if (s->left)
				*x0 = fmaxf(*x0, c);
			else
				*x1 = fminf(*x1, a);
			continue;
		}
		if (s->left)
			*x0 = fmaxf(*x0, s->x1);
		else
			*x1 = fminf(*x1, s->x0);
	}
}

float
flow_below(const struct flow *f, float y)
{
	float next = 1e30f;
	int i;

	for (i = 0; f != NULL && i < f->n; i++)
		if (f->v[i].y1 > y + 0.01f && f->v[i].y1 < next)
			next = f->v[i].y1;
	return next < 1e30f ? next : y;
}

float
flow_clear(const struct flow *f, enum word which, float y)
{
	int i;

	for (i = 0; f != NULL && i < f->n; i++)
		if (which == W_both || (which == W_left) == f->v[i].left)
			y = fmaxf(y, f->v[i].y1);
	return y;
}

float
flow_end(const struct flow *f)
{
	return flow_clear(f, W_both, 0);
}

/* Lay out a float and find its place, at y or below. */
void
flow_float(struct place *p, struct flow *f, struct box *b, float space_w,
    float space_h, float x0, float x1, float y, float *at_x, float *at_y)
{
	bool left = b->style->floating != W_right;
	struct side *s;
	float w, h, a, c, next;
	int i;

	box_layout(p, b, space_w, space_h, -1, -1, NULL, 0, 0);
	w = b->w + b->margin[LEFT] + b->margin[RIGHT];
	h = b->h + b->margin[TOP] + b->margin[BOTTOM];
	y = fmaxf(y, f->last);
	if (b->style->clear != W_none)
		y = flow_clear(f, b->style->clear, y);
	for (i = 0; i < 10000; i++) {
		a = x0;
		c = x1;
		flow_space(f, y, 1, &a, &c);
		if (w <= c - a + 0.01f || (a <= x0 && c >= x1))
			break;
		next = flow_below(f, y);
		if (next <= y)
			break;
		y = next;
	}
	if (f->n == f->room) {
		f->room = f->room > 0 ? f->room * 2 : 8;
		f->v = xrealloc(f->v, sizeof(*f->v) * (size_t)f->room);
	}
	s = &f->v[f->n++];
	s->shape = NULL;
	if (b->style->shape_outside != NULL) {
		s->around = len_px(b->style->shape_margin, space_w);
		s->shape = shape_read(p, b, w, h, &s->nshape, &s->around);
	}
	s->left = left;
	s->x0 = left ? a : c - w;
	s->x1 = s->x0 + w;
	s->y0 = y;
	s->y1 = y + fmaxf(h, 0);
	f->last = y;
	*at_x = s->x0 + b->margin[LEFT];
	*at_y = y + b->margin[TOP];
}

/* ---- Blocks ---- */

static float
collapse(float a, float b)
{
	return a >= 0 && b >= 0 ? fmaxf(a, b) : a < 0 && b < 0 ?
	    fminf(a, b) : a + b;
}

/* Does the margin of its first or last child stick out of it? */
static bool
leaks(const struct box *b, int side)
{
	return b->kind == BOX_BLOCK && !b->own_flow && !b->lines &&
	    b->border[side] == 0 && b->padding[side] == 0;
}

static struct box *
first_block(struct box *b)
{
	struct box *k;

	for (k = b->first; k != NULL && k->out; k = k->next)
		;
	return k;
}

/* The margin above it, with those of the first ones in it. The edges of those
 * stay as they are: they may not be laid out again. */
static float
margin_above(struct box *b, float space_w)
{
	float m, was[12];
	struct box *k, *top = b;

	box_edges(b, space_w);
	m = b->margin[TOP];
	while ((b != top || leaks(b, TOP)) && (k = first_block(b)) != NULL &&
	    k->style->clear == W_none) {
		bool ends;

		edges_keep(k, was);
		box_edges(k, space_w);
		m = collapse(m, k->margin[TOP]);
		ends = !leaks(k, TOP);
		edges_back(k, was);
		if (ends)
			break;
		b = k;
	}
	return m;
}

void
box_late(struct place *p, struct box *b, struct box *from, float x, float y)
{
	b->from = from;
	b->x = x;
	b->y = y;
	b->waits = true;
	lates_tell(b);
	if (p->nlate == p->late_room) {
		p->late_room = p->late_room > 0 ? p->late_room * 2 : 32;
		p->late = xrealloc(p->late, sizeof(struct box *) *
		    (size_t)p->late_room);
	}
	p->late[p->nlate++] = b;
}

/* <center> and align=center put blocks in the middle, too. */
static bool
old_center(const struct box *b)
{
	const char *v;

	for (; b != NULL && b->style->text_align == W_center; b = b->parent) {
		if (b->node == NULL || b->made_up)
			continue;
		if (b->node->tag == TAG_center)
			return true;
		v = node_attr(b->node, "align");
		if (v != NULL && same(v, "center") && b->node->tag !=
		    TAG_table)
			return true;
	}
	return false;
}

/* The children of b in a space w wide that begins at x, y in the flow. Returns
 * how high that is. */
float
blocks_layout(struct place *p, struct box *b, float w, float h,
    struct flow *flow, float x, float y)
{
	float left = b->border[LEFT] + b->padding[LEFT];
	float top = b->border[TOP] + b->padding[TOP];
	float at = 0, margin = 0;
	bool leaked = leaks(b, TOP), first = true, centered = old_center(b);
	struct box *k;

	for (k = b->first; k != NULL; k = k->next) {
		float m, gap, here, kw, kx, free_w, fx, fy;
		const struct style *st = k->style;

		if (k->out && st->floating == W_none) {
			box_late(p, k, b, left, top + at + (first && leaked ?
			    0 : margin));
			continue;
		}
		if (k->out) {
			flow_float(p, flow, k, w, h, x, x + w, y + at + (first
			    && leaked ? 0 : margin), &fx, &fy);
			k->from = b;
			k->x = left + fx - x;
			k->y = top + fy - y;
			continue;
		}
		m = margin_above(k, w);
		box_edges(k, w);
		gap = first && leaked ? 0 : collapse(margin, m);
		here = at + gap;
		if (st->clear != W_none) {
			float c = flow_clear(flow, st->clear, y + here) - y;

			if (c > here + 0.01f)
				here = c;
		}
		kw = k->kind == BOX_THING ? -1 : box_width(p, k, w);
		kx = 0;
		free_w = w;
		if (k->own_flow && flow->n > 0) {
			/* Next to the floats, or below if it's too wide */
			for (;;) {
				float x0 = x, x1 = x + w, next, need;

				flow_space(flow, y + here, 1, &x0, &x1);
				if (x0 <= x && x1 >= x + w)
					break;
				need = kw + k->margin[LEFT] + k->margin[RIGHT];
				if (!len_is(st->width) && !shrinks(k) &&
				    k->kind != BOX_THING) {
					float least, most;

					box_measure(p, k, &least, &most);
					need = fminf(least, x1 - x0);
					if (least <= x1 - x0)
						kw = box_limit_w(p, k, x1 -
						    x0 - k->margin[LEFT] -
						    k->margin[RIGHT], w);
					else
						need = least;
				}
				if (need <= x1 - x0 + 0.01f) {
					kx = x0 - x;
					free_w = x1 - x0;
					break;
				}
				next = flow_below(flow, y + here) - y;
				if (next <= here)
					break;
				here = next;
				kw = box_width(p, k, w);
			}
		}
		if (k->kind == BOX_THING) {
			thing_layout(p, k, w, h, -1, -1);
			kw = k->w;
		}
		free_w -= kw + k->margin[LEFT] + k->margin[RIGHT];
		if (free_w > 0) {
			bool l = !len_is(st->margin[LEFT]), r =
			    !len_is(st->margin[RIGHT]);

			if (l && r)
				k->margin[LEFT] = k->margin[RIGHT] = free_w /
				    2;
			else if (l)
				k->margin[LEFT] = free_w;
			else if (centered && !r && k->margin[LEFT] == 0)
				k->margin[LEFT] = free_w / 2;
		}
		k->from = b;
		k->x = left + kx + k->margin[LEFT];
		k->y = top + here;
		if (k->kind != BOX_THING) {
			float ml = k->margin[LEFT], mr = k->margin[RIGHT];

			box_layout(p, k, w, h, kw, -1, flow, x + kx + ml,
			    y + here);
			k->margin[LEFT] = ml;
			k->margin[RIGHT] = mr;
		} else
			k->below = k->margin[BOTTOM];
		/* All browsers look past tables there. */
		if (k->base >= 0 && k->kind != BOX_TABLE)
			b->base = k->y + k->base;
		if (k->base_first >= 0 && b->base_first < 0)
			b->base_first = k->y + k->base_first;
		if (k->h == 0 && !k->own_flow && here == at + gap &&
		    k->kind == BOX_BLOCK && box_extra_h(k) == 0) {
			/* Nothing in it: its margins are one. */
			if (!(first && leaked))
				margin = collapse(gap, k->below);
			continue;
		}
		at = here + k->h;
		margin = k->below;
		first = false;
	}
	if (leaks(b, BOTTOM) && b->want_h < 0 && !first) {
		b->below = collapse(b->margin[BOTTOM], margin);
		return at;
	}
	return at + (first && leaked ? 0 : fmaxf(margin, -at));
}

/* What's in a button that's higher than it has to be is in its middle. What's
 * too high for it begins at its top. */
static void
button_center(struct box *b)
{
	struct box *k;
	float by;
	int i;

	if (b->kind != BOX_BLOCK || b->node == NULL || b->node->tag !=
	    TAG_button)
		return;
	by = (b->h - b->full_h) / 2;
	if (by < 0.5f)
		return;
	b->full_h += 2 * by;
	if (b->lines) {
		for (i = 0; i < b->npieces; i++) {
			struct piece *q = &b->pieces[i];

			if (q->kind == PIECE_BOX && !q->box->out)
				q->box->y += by;
			q->y += by;
			q->base += by;
		}
	} else
		for (k = b->first; k != NULL; k = k->next)
			if (!k->out)
				k->y += by;
	b->base += by;
	b->base_first += by;
}

void
box_layout(struct place *p, struct box *b, float space_w, float space_h,
    float tell_w, float tell_h, struct flow *flow, float x, float y)
{
	const float space[4] = { space_w, space_h, tell_w, tell_h };

	if (b->kind != BOX_THING && fits_same(p, b, space, flow))
		box_edges(b, space_w);
	else
		layout_new(p, b, space_w, space_h, tell_w, tell_h, flow, x, y);
}

static void
layout_new(struct place *p, struct box *b, float space_w, float space_h,
    float tell_w, float tell_h, struct flow *flow, float x, float y)
{
	const struct style *st = b->style;
	struct flow own = { 0 };
	const struct flow *outer = flow;
	const float space[4] = { space_w, space_h, tell_w, tell_h };
	float w, h, inner_w, inner_h, high = 0;
	bool alone = flow == NULL || flow->n == 0 || b->own_flow;

	box_edges(b, space_w);
	b->below = b->margin[BOTTOM];
	b->base = b->base_first = -1;
	if (b->kind == BOX_THING) {
		thing_layout(p, b, space_w, space_h, tell_w, tell_h);
		return;
	}
	w = tell_w >= 0 ? fmaxf(tell_w, box_extra_w(b)) :
	    box_width(p, b, space_w);
	h = tell_h;
	if (h < 0)
		h = box_size_h(b, st->height, space_h);
	if (h < 0 && st->ratio > 0 && !len_is(st->height))
		h = (w - box_extra_w(b)) / st->ratio + box_extra_h(b);
	if (h >= 0 && tell_h < 0)
		h = box_limit_h(b, h, space_h);
	b->w = w;
	b->want_h = h;
	inner_w = fmaxf(w - box_extra_w(b), 0);
	inner_h = h >= 0 ? fmaxf(h - box_extra_h(b), 0) : -1;
	switch (b->kind) {
	case BOX_FLEX:
		high = flex_layout(p, b, inner_w, inner_h);
		break;
	case BOX_GRID:
		high = grid_layout(p, b, inner_w, inner_h);
		break;
	case BOX_TABLE:
		high = table_layout(p, b, inner_w);
		if (h >= 0)		/* as high as it has to be */
			h = b->want_h = fmaxf(h, high + box_extra_h(b));
		break;
	default:
		if (b->own_flow || flow == NULL) {
			flow = &own;
			x = y = 0;
		}
		x += b->border[LEFT] + b->padding[LEFT];
		y += b->border[TOP] + b->padding[TOP];
		if (columns_has(b)) {
			p->cut++;
			high = columns_layout(p, b, inner_w, inner_h);
			p->cut--;
		} else if (b->lines)
			high = lines_layout(p, b, inner_w, flow, x, y);
		else
			high = blocks_layout(p, b, inner_w, b->parent == NULL ?
			    space_h : inner_h, flow, x, y);
		if (flow == &own)
			high = fmaxf(high, flow_end(&own) - y);
		free(own.v);
		break;
	}
	b->full_h = b->flow_h = high + box_extra_h(b);
	if (h < 0 && st->holder == W_size && !nobody(b))
		high = 0;
	if (h < 0) {
		h = box_limit_h(b, high + box_extra_h(b), space_h);
		b->h = h;
		if (b->kind == BOX_FLEX && h != high + box_extra_h(b))
			flex_stretch(p, b);
	}
	b->h = h;
	b->done = true;
	button_center(b);
	/* A table moves what's in its cells, and columns tear it apart. */
	if (p->cut == 0 && alone && (b->own_flow || (outer != NULL &&
	    outer->n == 0)) && b->kind != BOX_CELL && b->lent[0] == NULL &&
	    b->lent[1] == NULL)
		fits_add(p, b, space);
	else if (b->fits != NULL)
		b->fits->has = b->fits->want = -1;
}

/* Now it's known what 100% is, for what's in it. */
static void
block_stretch(struct place *p, struct box *b)
{
	float h = b->h - box_extra_h(b), w = b->w - box_extra_w(b), more = 0;
	struct box *k;

	for (k = b->first; k != NULL; k = k->next) {
		float x = k->x, y = k->y + more, was = k->h;

		if (k->kind != BOX_THING && k->kind != BOX_INLINE && k->kind !=
		    BOX_TEXT && !k->out && !k->in_line && !nobody(k) &&
		    len_has_pct(k->style->height)) {
			box_layout(p, k, w, h, k->w, box_limit_h(k, box_size_h(
			    k, k->style->height, h), h), NULL, 0, 0);
			more += k->h - was;
			k->x = x;
		}
		if (!k->out)
			k->y = y;
	}
}

void
box_stretch(struct place *p, struct box *b, float h)
{
	struct fits *f = b->fits;

	if (h == b->h)
		return;
	if (f != NULL && f->want >= 0) {
		if (f->has == f->want && f->has_h == h && f->want_h == -1) {
			fit_give(b, &f->after);
			f->want_h = h;
			return;
		}
		if (!fits_inside(f))
			fits_make(p, b);
		if (b->lates)
			lates_again(p, b);
	}
	b->h = h;
	button_center(b);
	if (b->kind == BOX_FLEX)
		flex_stretch(p, b);
	else if (b->kind == BOX_GRID && b->want_h < 0) {
		/* Its rows can share what it has more. */
		b->want_h = h;
		grid_layout(p, b, fmaxf(b->w - box_extra_w(b), 0), fmaxf(h -
		    box_extra_h(b), 0));
	} else if (b->kind == BOX_BLOCK && b->style->height.word != W_length)
		block_stretch(p, b);
	if (f != NULL && f->want >= 0) {
		f->has_h = f->want_h = f->has_h == -1 ? h : -2;
		fit_take(b, &f->after);
	}
}

/* ---- What's placed by itself ---- */

/* How far it's moved from where it would be */
static void
box_shift(const struct box *b, float *dx, float *dy)
{
	const struct style *st = b->style;
	float w = b->from != NULL ? b->from->w : 0, h = b->from != NULL ?
	    b->from->h : 0;

	*dx = len_px(st->move_x, b->w);
	*dy = len_px(st->move_y, b->h);
	if (!st->slides || !st->turns) {
		*dx += len_px(st->also_x, b->w);
		*dy += len_px(st->also_y, b->h);
	}
	if (st->position == W_sticky && !nobody(b)) {
		*dx += b->stuck_x;
		*dy += b->stuck_y;
	}
	if (st->position != W_relative || nobody(b))
		return;
	if (len_is(st->inset[LEFT]))
		*dx += len_px(st->inset[LEFT], w);
	else if (len_is(st->inset[RIGHT]))
		*dx -= len_px(st->inset[RIGHT], w);
	if (len_is(st->inset[TOP]))
		*dy += len_px(st->inset[TOP], h);
	else if (len_is(st->inset[BOTTOM]))
		*dy -= len_px(st->inset[BOTTOM], h);
}

static void
box_where(const struct box *b, float *x, float *y)
{
	float dx, dy;

	*x = *y = 0;
	for (; b != NULL; b = b->from) {
		box_shift(b, &dx, &dy);
		*x += b->x + dx;
		*y += b->y + dy;
	}
}

static bool
holds_late(const struct box *b)
{
	const struct len *l[] = { &b->style->move_x, &b->style->move_y,
	    &b->style->also_x, &b->style->also_y };
	int i;

	if (b->style->position != W_static_ || b->style->transform != NULL ||
	    b->style->turns || b->style->filter != NULL || b->style->deep ||
	    b->style->eye.word == W_length)
		return true;
	for (i = 0; i < COUNT(l); i++)
		if (l[i]->px != 0 || l[i]->pct != 0)
			return true;
	return false;
}

/* ---- Next to something else: CSS Anchor Positioning ---- */

static void
anchors_find(struct place *p, struct box *b)
{
	struct box *k;

	if (b->style != NULL && b->style->anchor_name != NULL && !nobody(b) &&
	    b->kind != BOX_TEXT) {
		if (p->nanchors % 16 == 0)
			p->anchor = xrealloc(p->anchor, sizeof(*p->anchor) *
			    (size_t)(p->nanchors + 16));
		p->anchor[p->nanchors++] = b;
	}
	for (k = b->first; k != NULL; k = k->next)
		anchors_find(p, k);
}

/* The last one of that name that has a place already: x0, y0, x1, y1 on the
 * page. Fixed: it's for something that doesn't scroll. */
static bool
anchor_at(struct place *p, struct span name, const struct box *for_b,
    bool fixed, float *at)
{
	struct span all, one;
	int i;

	if (p->nanchors < 0) {
		p->nanchors = 0;
		anchors_find(p, p->root);
	}
	for (i = p->nanchors - 1; i >= 0; i--) {
		const struct box *b = p->anchor[i], *k, *was = NULL;
		float dx, dy, x = 0, y = 0;
		bool has = false, stays = false;

		all = (struct span){ b->style->anchor_name, strlen(
		    b->style->anchor_name) };
		while (span_next(&all, &one, ','))
			has = has || (one.n == name.n && memcmp(one.s, name.s,
			    one.n) == 0);
		/* Not what's in it, nor what waits for its place */
		for (k = b; k != NULL && !k->waits && k != for_b; k =
		    k->parent)
			;
		if (!has || k != NULL || (b->kind != BOX_INLINE &&
		    !b->done && b->kind != BOX_THING))
			continue;
		for (k = b; k != NULL; was = k, k = k->from) {
			if (was != NULL && k->node != NULL && !k->made_up &&
			    (k->style->overflow_x != W_visible ||
			    k->style->overflow_y != W_visible) &&
			    k->node->tag != TAG_html) {
				x -= k->node->scroll_x;
				y -= k->node->scroll_y;
			}
			box_shift(k, &dx, &dy);
			x += k->x + dx;
			y += k->y + dy;
			if (k->from == NULL && k->style->position == W_fixed)
				stays = true;
		}
		if (fixed && !stays) {
			x -= p->scroll_x;
			y -= p->scroll_y;
		} else if (!fixed && stays) {
			x += p->scroll_x;
			y += p->scroll_y;
		}
		at[0] = x;
		at[1] = y;
		at[2] = x + b->w;
		at[3] = y + b->h;
		return true;
	}
	return false;
}

struct tie {
	struct place *p;
	const struct box *b;
	bool fixed;
	float hold[4];		/* what it's placed in, as x0, y0, x1, y1 */
	bool flip_x, flip_y;	/* to the other side, as there's no room */
};

/* "calc(anchor(--a bottom) + 5px)" for one side, or anchor-size() */
static bool
tie_length(const struct tie *t, const char *said, int side, struct len *out)
{
	const char *s = said, *end = said + strlen(said);
	struct buf b = { 0 };
	bool ok = true, flip = side == TOP || side == BOTTOM ? t->flip_y :
	    t->flip_x;

	buf_add(&b, "", 0);
	while (s < end && ok) {
		const char *close;
		struct span in, one, other = { NULL, 0 }, name = { NULL, 0 },
		    word = { "", 0 };
		bool size = starts(s, "anchor-size("), down = side == TOP ||
		    side == BOTTOM;
		float at[4], v = 0;

		if (!size && !starts(s, "anchor(")) {
			buf_char(&b, *s++);
			continue;
		}
		s += size ? 12 : 7;
		close = css_scan(s, end, ")");
		in = (struct span){ s, (size_t)(close - s) };
		s = close < end ? close + 1 : end;
		other = in;
		span_next(&other, &in, ',');
		while (span_next(&in, &one, ' '))
			if (one.n > 2 && one.s[0] == '-' && one.s[1] == '-')
				name = one;
			else
				word = one;
		if (name.s == NULL && t->b->style->anchor != NULL)
			name = (struct span){ t->b->style->anchor, strlen(
			    t->b->style->anchor) };
		if (name.s == NULL || !anchor_at(t->p, name, t->b, t->fixed,
		    at)) {
			while (other.n > 0 && is_space(*other.s))
				other.s++, other.n--;
			if (other.n == 0)
				ok = false;
			else
				buf_add(&b, other.s, other.n);
			continue;
		}
		if (size) {
			bool high = span_is(word, "height") || span_is(word,
			    "block") || span_is(word, "self-block") ||
			    (word.n == 0 && side == TOP);

			v = high ? at[3] - at[1] : at[2] - at[0];
		} else {
			float lo = at[down], hi = at[2 + down], share = 0.5f;
			bool start = span_is(word, "top") || span_is(word,
			    "left") || span_is(word, "start") || span_is(word,
			    "self-start") || (span_is(word, "inside") && (side
			    == TOP || side == LEFT)) || (span_is(word,
			    "outside") && (side == BOTTOM || side == RIGHT));
			struct len l;

			if (start)
				share = 0;
			else if (word.n > 0 && word.s[word.n - 1] == '%' &&
			    css_length(t->b->style, word, &l))
				share = l.pct / 100;
			else if (!span_is(word, "center"))
				share = 1;
			if (flip)
				share = 1 - share;
			v = lo + (hi - lo) * share;
			v = side == TOP || side == LEFT ? v - t->hold[down] :
			    t->hold[2 + down] - v;
		}
		buf_printf(&b, "%.3fpx", (double)(v / t->p->zoom));
	}
	if (ok)
		ok = css_length(t->b->style, (struct span){ b.p, b.n }, out);
	buf_free(&b);
	return ok;
}

/* position-area: which part of the nine around the anchor it's in. It gets that
 * as the space, and how[] says to which side of it it goes: 's', 'c' or
 * 'e' */
static bool
tie_area(const struct tie *t, struct span said, float *space, char *how)
{
	float at[4];
	struct span one, name = { t->b->style->anchor, 0 };
	/* From and to, of the lines 0 to 3, for both directions */
	int from[2] = { 0, 0 }, to[2] = { 3, 3 }, i, n = 0;
	char is[2] = { 'c', 'c' };
	bool set[2] = { false, false };

	if (name.s == NULL)
		return false;
	name.n = strlen(name.s);
	if (!anchor_at(t->p, name, t->b, t->fixed, at))
		return false;
	for (; span_next(&said, &one, ' '); n++) {
		bool span = one.n > 5 && starts(one.s, "span-");
		struct span w = span ? (struct span){ one.s + 5, one.n - 5 } :
		    one;
		int d, far;

		if (span_is(w, "all")) {
			continue;
		}
		if (span_is(w, "center")) {
			d = !set[1] && n == 0 ? 1 : 0;
			if (set[d])
				d = !d;
			from[d] = 1;
			to[d] = 2;
			set[d] = true;
			continue;
		}
		if (span_is(w, "left") || span_is(w, "right") || find_in(w.s,
		    "inline") == w.s || find_in(w.s, "x-") == w.s)
			d = 0;
		else if (span_is(w, "top") || span_is(w, "bottom") ||
		    find_in(w.s, "block") == w.s || find_in(w.s, "y-") == w.s)
			d = 1;
		else			/* start end: first block, then inline */
			d = n == 0 ? 1 : 0;
		far = span_is(w, "right") || span_is(w, "bottom") || (w.n > 3
		    && same_n(w.s + w.n - 3, 3, "end")) || span_is(w, "end");
		if (d == 0 ? t->flip_x : t->flip_y)
			far = !far;
		from[d] = far ? span ? 1 : 2 : 0;
		to[d] = far ? 3 : span ? 2 : 1;
		is[d] = far ? 's' : 'e';
		set[d] = true;
	}
	/* One word for both, like center, or top with all of the width */
	for (i = 0; i < 2; i++) {
		float line[4] = { t->hold[i], at[i], at[2 + i], t->hold[2 +
		    i] };

		line[0] = fminf(line[0], line[1]);
		line[3] = fmaxf(line[3], line[2]);
		space[i] = line[from[i]];
		space[2 + i] = line[to[i]];
		how[i] = is[i];
		if (is[i] == 'c') {	/* around the anchor's middle */
			float mid = (at[i] + at[2 + i]) / 2, half = fminf(mid -
			    space[i], space[2 + i] - mid);

			if (half > 0 && from[i] == 0) {
				space[i] = mid - half;
				space[2 + i] = mid + half;
			}
		}
	}
	return true;
}

/* Is it where it can be seen? */
static bool
tied_fits(const struct box *b, const struct tie *t)
{
	float x, y;

	box_where(b, &x, &y);
	return x - b->margin[LEFT] >= t->hold[0] - 0.5f && y - b->margin[TOP]
	    >= t->hold[1] - 0.5f && x + b->w + b->margin[RIGHT] <= t->hold[2] +
	    0.5f && y + b->h + b->margin[BOTTOM] <= t->hold[3] + 0.5f;
}

/* All that's needed to place one box, for one way to do it */
static void tied_layout(struct place *p, struct box *b, struct box *root,
    struct tie *t, struct span area);

static void
late_layout(struct place *p, struct box *b, struct box *root)
{
	const struct style *st = b->style;
	struct tie t = { .p = p, .b = b, .fixed = st->position == W_fixed };
	struct span area = { st->anchor_area, st->anchor_area != NULL ?
	    strlen(st->anchor_area) : 0 }, all, one, word;
	struct box *up;
	bool tied = is_tied(st);

	/* What's around it may have been laid out more than once. */
	if (!b->waits)
		return;
	b->waits = false;
	b->late_from = b->from;
	b->late_x = b->x;
	b->late_y = b->y;
	tied_layout(p, b, root, tied ? &t : NULL, area);
	if (!tied)
		return;
	for (up = b->parent; up != NULL; up = up->parent)
		up->leaks = true;
	b->tied = t.fixed;
	if (st->anchor_tries == NULL || tied_fits(b, &t))
		return;
	all = (struct span){ st->anchor_tries, strlen(st->anchor_tries) };
	while (span_next(&all, &one, ',')) {
		struct tie k = t;
		struct span here = area;

		if (!starts(one.s, "flip-"))
			here = one;
		while (span_next(&one, &word, ' ')) {
			k.flip_y = k.flip_y || span_is(word, "flip-block");
			k.flip_x = k.flip_x || span_is(word, "flip-inline");
		}
		tied_layout(p, b, root, &k, here);
		if (tied_fits(b, &k))
			return;
	}
	/* None is any better. */
	tied_layout(p, b, root, &t, area);
}

static void
tied_layout(struct place *p, struct box *b, struct box *root, struct tie *t,
    struct span area)
{
	const struct style *st = b->style;
	struct len inset[4], width = st->width, height = st->height;
	char how[2] = { 0 };
	struct box *in = b->parent;
	float hx = 0, hy = 0, hw = p->window_w, hh = p->window_h;
	float sx, sy, side[4], tell_w = -1, tell_h = -1, space, ml, mr;
	bool is[4];
	int i;

	/* Where it would have been */
	box_where(b->from, &sx, &sy);
	sx += b->x;
	sy += b->y;
	if (st->position == W_fixed) {
		for (; in != NULL; in = in->parent)
			in->leaks = true;
	} else
		while (in != NULL && (!holds_late(in) || nobody(in))) {
			in->leaks = true;
			in = in->parent;
		}
	if (in != NULL) {
		box_where(in, &hx, &hy);
		hx += in->border[LEFT];
		hy += in->border[TOP];
		hw = in->w - in->border[LEFT] - in->border[RIGHT];
		hh = in->h - in->border[TOP] - in->border[BOTTOM];
	}
	memcpy(inset, st->inset, sizeof(inset));
	if (t != NULL) {
		float space[4];

		t->hold[0] = hx;
		t->hold[1] = hy;
		t->hold[2] = hx + hw;
		t->hold[3] = hy + hh;
		for (i = 0; i < 4; i++) {
			/* With the sides swapped, the other one's words */
			int from = (i == TOP || i == BOTTOM ? t->flip_y :
			    t->flip_x) ? i ^ 2 : i;

			inset[i] = st->inset[from];
			if (st->by_anchor[from] != NULL && !tie_length(t,
			    st->by_anchor[from], i, &inset[i]))
				inset[i] = (struct len){ .word = W_auto };
		}
		if (st->size_anchor[0] != NULL)
			tie_length(t, st->size_anchor[0], LEFT, &width);
		if (st->size_anchor[1] != NULL)
			tie_length(t, st->size_anchor[1], TOP, &height);
		if (area.n > 0 && tie_area(t, area, space, how)) {
			hx = space[0];
			hy = space[1];
			hw = fmaxf(space[2] - space[0], 0);
			hh = fmaxf(space[3] - space[1], 0);
			for (i = 0; i < 4; i++)
				if (!len_is(inset[i]))
					inset[i] = (struct len){ .word =
					    W_length };
		}
	}
	for (i = 0; i < 4; i++) {
		is[i] = len_is(inset[i]);
		side[i] = is[i] ? len_px(inset[i], i == LEFT || i ==
		    RIGHT ? hw : hh) : 0;
	}
	box_edges(b, hw);
	space = hw - side[LEFT] - side[RIGHT];
	if (how[0] == 0 && is[LEFT] && is[RIGHT] && !len_is(width) &&
	    b->kind != BOX_THING && b->kind != BOX_TABLE && width.word ==
	    W_auto)
		tell_w = box_limit_w(p, b, space - b->margin[LEFT] -
		    b->margin[RIGHT], hw);
	else if (b->kind != BOX_THING) {
		/* Shrinks to the space, but a share is of all of it. */
		if (len_is(st->width))
			tell_w = box_width(p, b, hw);
		else if (len_is(width))
			tell_w = box_limit_w(p, b, box_size_w(b, width, hw),
			    hw);
		else
			tell_w = box_width(p, b, fmaxf(is[LEFT] || is[RIGHT] ?
			    space : hw - (sx - hx > 0 && sx - hx < hw ?
			    sx - hx : 0), 0));
	}
	if (len_is(height) && !len_is(st->height))
		tell_h = box_limit_h(b, box_size_h(b, height, hh), hh);
	else if (how[0] == 0 && is[TOP] && is[BOTTOM] && !len_is(st->height) &&
	    st->height.word == W_auto && st->ratio <= 0 && b->kind !=
	    BOX_THING) {
		tell_h = box_limit_h(b, hh - side[TOP] - side[BOTTOM] -
		    b->margin[TOP] - b->margin[BOTTOM], hh);
	}
	box_layout(p, b, hw, hh, tell_w, tell_h, NULL, 0, 0);
	if (b->parent != NULL && b->parent->kind == BOX_FLEX) {
		float to_x, to_y;

		flex_alone(b->parent, b, &to_x, &to_y);
		sx += to_x;
		sy += to_y;
	}
	ml = b->margin[LEFT];
	mr = b->margin[RIGHT];
	if (how[0] != 0) {
		/* To the side where the anchor is, unless it says otherwise */
		float left = space - b->w - ml - mr, down = hh - side[TOP] -
		    side[BOTTOM] - b->h - b->margin[TOP] - b->margin[BOTTOM];
		uint8_t x = st->justify_self, y = st->align_self;

		side[LEFT] += x == W_start || x == W_left ? 0 : x == W_end ||
		    x == W_right ? left : x == W_center || how[0] == 'c' ?
		    left / 2 : how[0] == 'e' ? left : 0;
		side[TOP] += y == W_start ? 0 : y == W_end ? down : y ==
		    W_center || how[1] == 'c' ? down / 2 : how[1] == 'e' ?
		    down : 0;
		/* If there's too little room, it stays where it's seen. */
		if (left < 0)
			side[LEFT] = fmaxf(fminf(side[LEFT], t->hold[2] - hx -
			    b->w - ml - mr), t->hold[0] - hx);
		if (down < 0)
			side[TOP] = fmaxf(fminf(side[TOP], t->hold[3] - hy -
			    b->h - b->margin[TOP] - b->margin[BOTTOM]),
			    t->hold[1] - hy);
	} else if (is[LEFT] && is[RIGHT]) {
		float left = space - b->w - ml - mr;

		if (left > 0 && !len_is(st->margin[LEFT]))
			ml += len_is(st->margin[RIGHT]) ? left : left / 2;
	}
	if (is[LEFT])
		sx = hx + side[LEFT] + ml;
	else if (is[RIGHT])
		sx = hx + hw - side[RIGHT] - mr - b->w;
	else
		sx += ml;
	if (is[TOP]) {
		float left = hh - side[TOP] - side[BOTTOM] - b->h -
		    b->margin[TOP] - b->margin[BOTTOM];

		sy = hy + side[TOP] + b->margin[TOP];
		if (how[0] == 0 && is[BOTTOM] && left > 0 && !len_is(st->margin[TOP]))
			sy += len_is(st->margin[BOTTOM]) ? left : left / 2;
	} else if (is[BOTTOM])
		sy = hy + hh - side[BOTTOM] - b->margin[BOTTOM] - b->h;
	else
		sy += b->margin[TOP];
	if (st->position == W_fixed)
		b->from = NULL;
	else {
		/* An inline box has no place in the tree: its line has. */
		b->from = in == NULL ? root : in->kind == BOX_INLINE ?
		    in->from : in;
		box_where(b->from, &hx, &hy);
		sx -= hx;
		sy -= hy;
	}
	b->x = sx;
	b->y = sy;
}

/* ---- The order of drawing ---- */

bool layout_all;

struct view {
	float x, y;			/* where the box around begins */
	float late_x, late_y;		/* the one that late ones go by */
	const struct box *late_box;
	float clip[4], late_clip[4];
	float opacity;
	bool fixed, link;
	bool inner;			/* in something that scrolls */
	bool stuck;			/* it sticks to the window */
	float port[4];			/* what can be seen when something
					 * around it is scrolled */
	float in[4];			/* the inside of what it's in */
	int group;
	int round, late_round;
	/* If it shares its depth with what's around it: what that is in, and
	 * how it's turned by then */
	const struct view *space;
	const double *turned;
	int space_id;
	bool behind;			/* one sees that from behind */
	const double *eye;		/* the perspective of the one around */
};

struct over {				/* drawn on top of the others */
	struct box *box;
	struct view view;
	int z;
	int items;			/* so many has one that's below */
	int waits;			/* the heap of those that wait: not
					 * about this one, see pile_wait() */
	int under;			/* the same for those below that are
					 * drawn */
};

struct pile {
	struct over *v;
	int n, room, waits, under;
	int below;			/* so many of those have to be drawn */
};

struct walk {
	struct layout *l;
	float window_w, window_h;
};

static struct item *
item_add(struct walk *w, enum item_kind kind, struct box *b,
    const struct view *v, float x, float y, float width, float height)
{
	struct layout *l = w->l;
	struct item *t;

	if (l->nitems == l->room) {
		l->room = l->room > 0 ? l->room * 2 : 256;
		l->items = xrealloc(l->items, sizeof(*l->items) *
		    (size_t)l->room);
	}
	t = &l->items[l->nitems++];
	memset(t, 0, sizeof(*t));
	t->kind = kind;
	t->box = b;
	t->fixed = v->fixed;
	t->stays = v->fixed || v->stuck;
	t->x = x;
	t->y = y;
	t->w = width;
	t->h = height;
	memcpy(t->clip, v->clip, sizeof(t->clip));
	t->opacity = v->opacity;
	t->group = v->group;
	t->round = v->round;
	if (v->group == 0 && !v->fixed && width > 0 && height > 0) {
		l->w = fmaxf(l->w, fminf(x + width, v->clip[2]));
		l->h = fmaxf(l->h, fminf(y + height, v->clip[3]));
	}
	return t;
}

static void
clip_to(float *clip, float x0, float y0, float x1, float y1)
{
	clip[0] = fmaxf(clip[0], x0);
	clip[1] = fmaxf(clip[1], y0);
	clip[2] = fminf(clip[2], x1);
	clip[3] = fminf(clip[3], y1);
}

static bool
stands_out(const struct box *b)
{
	return !nobody(b) && (b->style->position != W_static_ ||
	    (b->style->stacks && b->kind != BOX_INLINE) || (!b->style->z_auto && b->parent != NULL &&
	    (b->parent->kind == BOX_FLEX || b->parent->kind == BOX_GRID)));
}

static bool
makes_pile(const struct box *b)
{
	return !nobody(b) && (b->on_top || (b->style->position != W_static_ &&
	    !b->style->z_auto) || (b->style->stacks && b->kind !=
	    BOX_INLINE) ||
	    b->style->position == W_fixed || b->style->position == W_sticky);
}

static bool
has_look(const struct style *s)
{
	return (s->bg >> 24) != 0 || s->bg_image != NULL || s->shadow != NULL ||
	    s->rule_style != W_none || (s->outline_said && s->outline_style != W_none) ||
	    s->border_width[0] + s->border_width[1] + s->border_width[2] +
	    s->border_width[3] > 0;
}

static void draw_box(struct walk *w, struct box *b, struct view v,
    struct pile *pile);
static void draw_alone(struct walk *w, struct box *b, struct view v,
    struct pile *pile);

/* It goes along when its place is scrolled away. */
static void
stick(struct walk *w, struct box *b, const struct view *v)
{
	const struct len *in = b->style->inset;
	float x = v->x + b->x, y = v->y + b->y, dx = 0, dy = 0, wide =
	    v->port[2] - v->port[0], high = v->port[3] - v->port[1];

	w->l->sticks = true;
	if (len_is(in[2]))
		dy = fminf(v->port[3] - len_px(in[2], high) - b->h - y, 0);
	if (len_is(in[0]))
		dy = fmaxf(v->port[1] + len_px(in[0], high) - y, dy);
	if (len_is(in[1]))
		dx = fminf(v->port[2] - len_px(in[1], wide) - b->w - x, 0);
	if (len_is(in[3]))
		dx = fmaxf(v->port[0] + len_px(in[3], wide) - x, dx);
	if (dy > 0)
		dy = fmaxf(fminf(dy, v->in[3] - b->margin[2] - b->h - y), 0);
	else
		dy = fminf(fmaxf(dy, v->in[1] + b->margin[0] - y), 0);
	if (dx > 0)
		dx = fmaxf(fminf(dx, v->in[2] - b->margin[1] - b->w - x), 0);
	else
		dx = fminf(fmaxf(dx, v->in[0] + b->margin[3] - x), 0);
	b->stuck_x = dx;
	b->stuck_y = dy;
}

/* Does this one come before that one? */
static bool
goes_first(const struct pile *pile, int a, int b)
{
	return pile->v[a].z != pile->v[b].z ? pile->v[a].z < pile->v[b].z :
	    a < b;
}

/* Those that wait are in a heap: each comes before the two that are at twice
 * its place, so that the next one is always at the top. */
static void
pile_wait(struct pile *pile, int is)
{
	int i, up;

	for (i = pile->waits++; i > 0; i = up) {
		up = (i - 1) / 2;
		if (!goes_first(pile, is, pile->v[up].waits))
			break;
		pile->v[i].waits = pile->v[up].waits;
	}
	pile->v[i].waits = is;
}

/* A child: now, or on top of the others later */
static void
draw_child(struct walk *w, struct box *b, const struct box *around,
    const struct view *v, struct pile *pile)
{
	struct view k = *v;
	struct over *o;
	float dx, dy;

	if (b->out && b->style->floating == W_none) {
		memcpy(k.clip, v->late_clip, sizeof(k.clip));
		k.round = v->late_round;
		if (b->style->position == W_fixed) {
			k.fixed = true;
			k.round = 0;
			k.x = b->tied ? w->l->tied_x - w->l->x : 0;
			k.y = b->tied ? w->l->tied_y - w->l->y : 0;
			w->l->sticks = w->l->sticks || b->tied;
			k.clip[0] = k.clip[1] = -1e9f;
			k.clip[2] = k.clip[3] = 1e9f;
		} else if (b->from != around) {
			k.x = v->late_x;
			k.y = v->late_y;
		}
	}
	if (b->style->position == W_sticky && !nobody(b))
	{
		stick(w, b, &k);
		k.stuck = k.stuck || (!k.inner && b->stuck_y != 0);
	}
	box_shift(b, &dx, &dy);
	k.x += b->x + dx;
	k.y += b->y + dy;
	if (b->kind != BOX_ROW && b->kind != BOX_GROUP && !nobody(b)) {
		/* For what sticks in it: only as far as it goes */
		k.in[0] = k.x + b->border[3] + b->padding[3];
		k.in[1] = k.y + b->border[0] + b->padding[0];
		k.in[2] = k.x + b->w - b->border[1] - b->padding[1];
		k.in[3] = k.y + b->h - b->border[2] - b->padding[2];
	}
	if (!stands_out(b)) {
		draw_box(w, b, k, pile);
		return;
	}
	if (pile->n == pile->room) {
		pile->room = pile->room > 0 ? pile->room * 2 : 16;
		pile->v = xrealloc(pile->v, sizeof(*pile->v) *
		    (size_t)pile->room);
	}
	o = &pile->v[pile->n++];
	o->box = b;
	o->view = k;
	o->z = b->on_top ? INT_MAX : b->style->z_auto ? 0 : b->style->z;
	o->items = 0;
	pile->below += o->z < 0;
	pile_wait(pile, pile->n - 1);
}

static int
pile_next(struct pile *pile)
{
	int best = pile->v[0].waits, last = pile->v[--pile->waits].waits, i, k;

	for (i = 0; (k = 2 * i + 1) < pile->waits; i = k) {
		if (k + 1 < pile->waits && goes_first(pile, pile->v[k +
		    1].waits, pile->v[k].waits))
			k++;
		if (!goes_first(pile, pile->v[k].waits, last))
			break;
		pile->v[i].waits = pile->v[k].waits;
	}
	pile->v[i].waits = last;
	return best;
}

static void
pile_draw(struct walk *w, struct pile *pile, int i)
{
	struct over o = pile->v[i];	/* there may be more by then */

	pile->below -= o.z < 0;
	draw_box(w, o.box, o.view, pile);
}

/* Those below go first: draw them last, and then turn it around. */
static void
draw_below(struct walk *w, struct pile *pile, int start)
{
	while (pile->below > 0) {
		int from = w->l->nitems, best = pile_next(pile), at = start,
		    i, k;
		struct item *t;

		pile_draw(w, pile, best);
		k = w->l->nitems - from;
		for (i = 0; i < pile->under; i++)
			if (pile->v[pile->v[i].under].z <= pile->v[best].z)
				at += pile->v[pile->v[i].under].items;
		pile->v[pile->under++].under = best;
		pile->v[best].items = k;
		if (k == 0 || at >= from)
			continue;
		t = xmalloc(sizeof(*t) * (size_t)k);
		memcpy(t, w->l->items + from, sizeof(*t) * (size_t)k);
		memmove(w->l->items + at + k, w->l->items + at, sizeof(*t) *
		    (size_t)(from - at));
		memcpy(w->l->items + at, t, sizeof(*t) * (size_t)k);
		free(t);
	}
}

static void
pile_end(struct walk *w, struct pile *pile, int start)
{
	draw_below(w, pile, start);
	while (pile->waits > 0) {
		pile_draw(w, pile, pile_next(pile));
		/* One that isn't a wall can hold some that go below it. */
		draw_below(w, pile, start);
	}
	free(pile->v);
}

static void
draw_inside(struct walk *w, struct box *b, struct view *v, struct pile *pile)
{
	struct box *k;
	int i;

	if (b->lines) {
		for (i = 0; i < b->npieces; i++) {
			const struct piece *q = &b->pieces[i];
			struct item *t;

			if (q->kind == PIECE_BOX) {
				draw_child(w, q->box, b, v, pile);
				continue;
			}
			if (q->box->style->visibility != W_visible)
				continue;
			t = item_add(w, q->kind == PIECE_TEXT ? ITEM_TEXT :
			    q->kind == PIECE_BREAK ? ITEM_BREAK : ITEM_AREA,
			    q->box, v, v->x + q->x, v->y + q->y, q->w, q->h);
			t->piece = q;
			if (q->kind == PIECE_TEXT)
				t->text_order = w->l->texts++;
		}
		return;
	}
	for (k = b->first; k != NULL; k = k->next)
		if (!k->out || k->style->floating == W_none)
			draw_child(w, k, b, v, pile);
	for (k = b->first; k != NULL; k = k->next)
		if (k->out && k->style->floating != W_none)
			draw_child(w, k, b, v, pile);
}

bool
matrix_at(const double *m, float x, float y, float *to_x, float *to_y)
{
	double a = (double)x, b = (double)y, k = 1;

	if (m[6] != 0 || m[7] != 0 || m[8] != 1) {
		k = m[6] * a + m[7] * b + m[8];
		if (k < 1e-6) {
			*to_x = *to_y = -1e9f;
			return false;
		}
		k = 1 / k;
	}
	*to_x = (float)((m[0] * a + m[2] * b + m[4]) * k);
	*to_y = (float)((m[1] * a + m[3] * b + m[5]) * k);
	return true;
}

void
matrix_rect(const double *m, float x0, float y0, float x1, float y1, float *r)
{
	double p[4][3];
	const double near = 0.02;
	int i, k;

	for (i = 0; i < 4; i++) {
		double x = (double)(i == 1 || i == 2 ? x1 : x0), y = (double)(i
		    > 1 ? y1 : y0);

		p[i][0] = m[0] * x + m[2] * y + m[4];
		p[i][1] = m[1] * x + m[3] * y + m[5];
		p[i][2] = m[6] * x + m[7] * y + m[8];
	}
	for (i = 0; i < 4; i++) {
		const double *a = p[i], *b = p[(i + 1) % 4];
		double q[2][3], t;
		int n = 0;

		/* It ends where it would be too near. */
		if (a[2] >= near)
			memcpy(q[n++], a, sizeof(q[0]));
		if ((a[2] >= near) != (b[2] >= near)) {
			t = (near - a[2]) / (b[2] - a[2]);
			q[n][0] = a[0] + (b[0] - a[0]) * t;
			q[n][1] = a[1] + (b[1] - a[1]) * t;
			q[n++][2] = near;
		}
		for (k = 0; k < n; k++) {
			float x = (float)(q[k][0] / q[k][2]), y = (float)(
			    q[k][1] / q[k][2]);

			r[0] = fminf(r[0], x);
			r[1] = fminf(r[1], y);
			r[2] = fmaxf(r[2], x);
			r[3] = fmaxf(r[3], y);
		}
	}
}

float
matrix_grows(const double *m, float x, float y)
{
	float a, b, c[2], d[2];

	if (m[6] == 0 && m[7] == 0)
		return (float)fmax(fabs(m[0]) + fabs(m[1]), fabs(m[2]) +
		    fabs(m[3]));
	if (!matrix_at(m, x, y, &a, &b) || !matrix_at(m, x + 1, y, &c[0], &c[1])
	    || !matrix_at(m, x, y + 1, &d[0], &d[1]))
		return 1;
	return fmaxf(fabsf(c[0] - a) + fabsf(c[1] - b), fabsf(d[0] - a) +
	    fabsf(d[1] - b));
}

/* Does it have to be drawn on its own first? */
static bool
makes_group(const struct box *b)
{
	const struct style *st = b->style;

	return !nobody(b) && b->kind != BOX_INLINE && b->kind != BOX_ROW &&
	    b->kind != BOX_GROUP && (st->turns || st->space || st->filter !=
	    NULL || st->behind != NULL ||
	    st->clip_path != NULL || st->nmask > 0 || st->mix != 0 ||
	    b->mixes || st->slides || (st->opacity < 1 && has_look(st) &&
	    b->first != NULL));
}

/* Pages hide what's only for reading aloud like this: rect(0 0 0 0) */
static bool
all_cut(const char *s)
{
	float v[4];
	int i;

	if (s == NULL)
		return false;
	if (starts(s, "inset(50%") || starts(s, "inset(100%"))
		return true;
	if (!starts(s, "rect("))
		return false;
	s += 5;
	for (i = 0; i < 4; i++) {
		char *end;

		s += strspn(s, " ,\t\n");
		v[i] = strtof(s, &end);
		if (end == s)
			return false;
		s = end + strspn(end, "pxemr%");
	}
	return v[2] <= v[0] || v[1] <= v[3];
}

/* 16 numbers: around (x, y) instead of (0, 0) */
static void
matrix_around(double *m, float x, float y)
{
	double a = (double)x, b = (double)y;
	int i;

	for (i = 0; i < 4; i++)
		m[12 + i] -= m[i] * a + m[4 + i] * b;
	for (i = 0; i < 4; i++) {
		m[i * 4] += m[i * 4 + 3] * a;
		m[i * 4 + 1] += m[i * 4 + 3] * b;
	}
}

static double
small_det(const double *m, int a, int b, int c, int d, int e, int f, int g,
    int h, int i)
{
	return m[a] * (m[e] * m[i] - m[f] * m[h]) - m[b] * (m[d] * m[i] - m[f] *
	    m[g]) + m[c] * (m[d] * m[h] - m[e] * m[g]);
}

/* What's left of 16 numbers if it's looked at from the front, and whether
 * that's the back of it */
static bool
flatten(struct bundle *g, const double *k)
{
	const double *m = g->m;
	double by = small_det(k, 0, 4, 12, 1, 5, 13, 3, 7, 15), all;
	int i;

	g->m[0] = k[0], g->m[1] = k[1], g->m[2] = k[4], g->m[3] = k[5];
	g->m[4] = k[12], g->m[5] = k[13];
	g->m[6] = k[3], g->m[7] = k[7], g->m[8] = k[15];
	g->flat = !(fabs(by) > 1e-9);
	if (!g->flat) {
		g->back[0] = (m[3] * m[8] - m[5] * m[7]) / by;
		g->back[2] = (m[4] * m[7] - m[2] * m[8]) / by;
		g->back[4] = (m[2] * m[5] - m[4] * m[3]) / by;
		g->back[1] = (m[5] * m[6] - m[1] * m[8]) / by;
		g->back[3] = (m[0] * m[8] - m[4] * m[6]) / by;
		g->back[5] = (m[4] * m[1] - m[0] * m[5]) / by;
		g->back[6] = (m[1] * m[7] - m[3] * m[6]) / by;
		g->back[7] = (m[2] * m[6] - m[0] * m[7]) / by;
		g->back[8] = (m[0] * m[3] - m[2] * m[1]) / by;
	}
	all = 0;
	for (i = 0; i < 4; i++) {
		static const char rest[4][3] = { { 4, 8, 12 }, { 0, 8, 12 },
		    { 0, 4, 12 }, { 0, 4, 8 } };
		const char *c = rest[i];

		all += (i % 2 == 0 ? 1 : -1) * k[i * 4 + 2] * small_det(k,
		    c[0], c[1], c[2], c[0] + 1, c[1] + 1, c[2] + 1, c[0] + 3,
		    c[1] + 3, c[2] + 3);
	}
	return by * all < 0;
}

static const double nothing[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0,
	1 };

/* How b is turned, which is at (x, y) */
static void
turned_by(const struct box *b, float x, float y, double *k)
{
	const struct style *st = b->style;
	float also[2];
	int i;

	memcpy(k, nothing, sizeof(nothing));
	if (!st->turns)
		return;
	css_matrix(st, b->w, b->h, k);
	if (st->slides) {
		also[0] = len_px(st->also_x, b->w);
		also[1] = len_px(st->also_y, b->h);
		for (i = 0; i < 16; i++)
			if (i % 4 < 2)
				k[i] += k[i / 4 * 4 + 3] * (double)also[i % 4];
	}
	/* Around the corner of the page, not that of the box */
	matrix_around(k, x, y);
}

/* The perspective that b gives to those in it */
static void
eye_of(const struct box *b, const struct view *v, double *m)
{
	const struct style *st = b->style;

	memcpy(m, nothing, sizeof(nothing));
	m[11] = -1 / (double)fmaxf(st->eye.px, 1);
	matrix_around(m, v->x + len_px(st->eye_at.x, b->w), v->y + len_px(
	    st->eye_at.y, b->h));
}

/* Draw what's in it on its own. all becomes how it's turned. False if there's
 * nothing to see */
static bool
group_open(struct walk *w, struct box *b, struct view *v, double *all)
{
	struct layout *l = w->l;
	const struct style *st = b->style;
	const struct view *in = v->space != NULL ? v->space : v;
	struct bundle *g;
	struct item *t;
	float r[4] = { 1e9f, 1e9f, -1e9f, -1e9f };
	double k[16];
	int i;

	if (l->ngroups == l->groups_room) {
		l->groups_room = l->groups_room > 0 ? l->groups_room * 2 : 16;
		l->groups = xrealloc(l->groups, sizeof(*l->groups) *
		    (size_t)l->groups_room);
	}
	g = &l->groups[l->ngroups++];
	memset(g, 0, sizeof(*g));
	g->box = b;
	g->outer = in->group;
	g->fixed = in->fixed;
	g->stays = in->fixed || in->stuck;
	g->opacity = v->opacity * (in != v ? in->opacity : 1);
	g->own = st->opacity;
	g->mix = st->mix;
	g->apart = b->mixes || st->mix != 0;
	memcpy(g->clip, in->clip, sizeof(g->clip));
	g->x = v->x;
	g->y = v->y;
	g->w = b->w;
	g->h = b->h;
	g->item = l->nitems;
	g->deep = v->space != NULL || v->eye != NULL || st->space;
	turned_by(b, v->x, v->y, k);
	memcpy(all, nothing, sizeof(k));
	if (v->space != NULL)
		memcpy(all, v->turned, sizeof(k));
	if (v->eye != NULL)
		css_times(all, v->eye);
	css_times(all, k);
	v->behind = flatten(g, all);
	g->flat = g->flat || all_cut(st->clip_path) || (st->one_sided &&
	    v->behind);
	if (v->space != NULL)
		g->space = v->space_id;
	else if (st->space)
		g->space = l->ngroups;
	for (i = 0; i < 4 && g->space != 0; i++) {
		double x = (double)(v->x + (i == 1 || i == 2 ? b->w : 0)), y =
		    (double)(v->y + (i > 1 ? b->h : 0)), far = fmax(all[3] * x +
		    all[7] * y + all[15], 0.02);
		int j;

		for (j = 0; j < 3; j++)
			g->corner[i][j] = (float)((all[j] * x + all[4 + j] * y +
			    all[12 + j]) / far);
	}
	matrix_rect(g->m, v->x, v->y, v->x + b->w, v->y + b->h, r);
	if (r[0] > r[2] || r[1] > r[3])
		r[0] = r[2] = v->x, r[1] = r[3] = v->y;
	t = item_add(w, ITEM_OPEN, b, in, r[0], r[1], r[2] - r[0], r[3] - r[1]);
	t->group = v->group = l->ngroups;
	for (i = 0; i < 4; i++)
		v->clip[i] = v->late_clip[i] = i < 2 ? -1e9f : 1e9f;
	v->round = v->late_round = 0;
	v->opacity = 1;
	return !g->flat;
}

/* ---- Things that share their depth ----
 * Each one is a group. They come one in the other, but have to be next to each
 * other, and what's behind has to come first. */

struct plane {
	const struct bundle *g;
	int id, n, at;		/* its items, and where they go */
	float way[3];		/* what's in front of it is that way */
};

static float
plane_side(const struct plane *a, const struct plane *b, bool *cuts)
{
	float all = 0, d, low = 0, high = 0;
	int i, k;

	for (i = 0; i < 4; i++) {
		for (d = 0, k = 0; k < 3; k++)
			d += (b->g->corner[i][k] - a->g->corner[0][k]) *
			    a->way[k];
		all += d;
		low = fminf(low, d);
		high = fmaxf(high, d);
	}
	*cuts = low < -0.1f && high > 0.1f;
	return low > -0.1f && high < 0.1f ? 0 : all;
}

/* One of them is taken, and the others are behind it or in front of it. */
static void
planes_order(struct plane **p, int n, int depth)
{
	struct plane **all, *first;
	int i, k, best = 0, least = n, at = 0, from[3];
	bool cuts;

	if (n < 2 || depth > 200)
		return;
	/* One that doesn't go through others, if there is one */
	for (i = 0; i < n && n < 60 && least > 0; i++) {
		int many = 0;

		for (k = 0; k < n; k++) {
			plane_side(p[i], p[k], &cuts);
			many += cuts;
		}
		if (many < least) {
			least = many;
			best = i;
		}
	}
	first = p[best];
	all = xmalloc(sizeof(*all) * (size_t)n);
	for (k = -1; k <= 1; k++) {
		from[k + 1] = at;
		for (i = 0; i < n; i++) {
			float d = i == best ? 0 : plane_side(first, p[i],
			    &cuts);

			if ((d > 0) - (d < 0) == k)
				all[at++] = p[i];
		}
	}
	memcpy(p, all, sizeof(*all) * (size_t)n);
	free(all);
	planes_order(p, from[1], depth + 1);
	planes_order(p + from[2], n - from[2], depth + 1);
}

static void
planes_sort(struct layout *l, int from)
{
	int many = l->nitems - from, n = 0, i, k, id = l->items[from].group,
	    now = -1, *in;
	struct plane *p, **row;
	struct item *t;

	for (i = from; i < l->nitems; i++)
		n += l->items[i].kind == ITEM_OPEN && l->groups[
		    l->items[i].group - 1].space == id;
	if (n < 2)
		return;
	l->sorted = true;
	p = xcalloc((size_t)n, sizeof(*p));
	row = xmalloc(sizeof(*row) * (size_t)n);
	in = xmalloc(sizeof(*in) * (size_t)(many + n));
	/* Which plane is each thing in? The rest of "in" is for the way back. */
	for (n = 0, i = 0; i < many; i++) {
		const struct item *o = &l->items[from + i];
		const struct bundle *g = o->group > 0 ? &l->groups[o->group -
		    1] : NULL;

		if (o->kind == ITEM_OPEN && g->space == id) {
			float a[3], b[3], len = 0;

			in[many + n] = now;
			now = n++;
			p[now].g = g;
			for (k = 0; k < 3; k++) {
				a[k] = g->corner[1][k] - g->corner[0][k];
				b[k] = g->corner[3][k] - g->corner[0][k];
			}
			for (k = 0; k < 3; k++) {
				p[now].way[k] = a[(k + 1) % 3] * b[(k + 2) % 3]
				    - a[(k + 2) % 3] * b[(k + 1) % 3];
				len += p[now].way[k] * p[now].way[k];
			}
			len = sqrtf(len);
			if (!(len > 1e-6f)) {
				p[now].way[0] = p[now].way[1] = 0;
				p[now].way[2] = len = 1;
			}
			if (p[now].way[2] < 0)
				len = -len;
			for (k = 0; k < 3; k++)
				p[now].way[k] /= len;
		}
		in[i] = now;
		p[now].n++;
		if (o->kind == ITEM_SHUT && g->space == id)
			now = in[many + now];
	}
	for (i = 0; i < n; i++)
		row[i] = &p[i];
	planes_order(row, n, 0);
	for (i = 0, k = 0; i < n; i++) {
		row[i]->at = k;
		k += row[i]->n;
	}
	t = xmalloc(sizeof(*t) * (size_t)many);
	for (i = 0; i < many; i++)
		t[p[in[i]].at++] = l->items[from + i];
	memcpy(l->items + from, t, sizeof(*t) * (size_t)many);
	free(t);
	free(in);
	free(row);
	free(p);
}

/* Something that mixes with what's below only does so with what's in the same
 * pile: those with such a thing in them have to be drawn on their own. */
static bool
find_mixes(struct box *b)
{
	struct box *k;
	bool any = false;

	for (k = b->first; k != NULL; k = k->next)
		any = find_mixes(k) || any;
	b->mixes = any && b->parent != NULL && makes_pile(b) && b->kind !=
	    BOX_INLINE;
	return (!nobody(b) && b->style->mix != 0) || (any && !b->mixes);
}

static void
draw_box(struct walk *w, struct box *b, struct view v, struct pile *outer)
{
	const struct style *st = b->style;
	struct view was = v;
	double eye[16], turned[16];
	bool hidden, own = !nobody(b);
	int from = w->l->nitems;

	v.opacity *= own ? st->opacity : 1;
	if (v.opacity <= 0.002f && !layout_all)
		return;
	if (own && st->eye.word == W_length && st->eye.px > 0)
		eye_of(b, &v, eye);
	else
		eye[15] = 0;
	if (!makes_group(b)) {
		hidden = own && st->one_sided && v.space != NULL && v.behind;
		if (own) {
			v.space = NULL;
			v.eye = eye[15] != 0 ? eye : NULL;
		}
		if (!hidden)
			draw_alone(w, b, v, outer);
		return;
	}
	if (group_open(w, b, &v, turned) || st->space) {
		struct pile pile = { 0 };
		int start = w->l->nitems;

		v.eye = eye[15] != 0 ? eye : NULL;
		if (!st->space)
			v.space = NULL;
		else if (v.space == NULL) {
			v.space = &was;
			v.space_id = v.group;
		}
		v.turned = turned;
		draw_alone(w, b, v, &pile);
		pile_end(w, &pile, start);
	}
	item_add(w, ITEM_SHUT, b, &was, 0, 0, 0, 0)->group = v.group;
	if (st->space && was.space == NULL)
		planes_sort(w->l, from);
}

/* What's in it is cut off at its corners, too. */
static void
round_in(struct layout *l, const struct box *b, struct view *v)
{
	const struct style *st = b->style;
	int i;

	if (st->overflow_x == W_visible || st->overflow_y == W_visible)
		return;
	for (i = 0; i < 4 && len_px(st->radius[i], fmaxf(b->w,
	    b->h)) < 1; i++)
		;
	if (i == 4)
		return;
	if (l->nrounds == l->rounds_room) {
		l->rounds_room = l->rounds_room * 2 + 16;
		l->rounds = xrealloc(l->rounds, sizeof(*l->rounds) *
		    (size_t)l->rounds_room);
	}
	l->rounds[l->nrounds++] = (struct rounded){ b, v->round, v->fixed, v->x,
	    v->y };
	v->round = l->nrounds;
}

/* Where the handle of its scroll bar is, from its corner: x, y, w, h. False if
 * it has none */
bool
layout_bar(const struct box *b, bool aside, float *r)
{
	const struct style *st = b->style, *own = b->node != NULL ?
	    b->node->looks[LOOK_BAR] : NULL;
	enum word how = aside ? st->overflow_x : st->overflow_y;
	float all = aside ? b->full_w : b->full_h, size = aside ? b->w : b->h,
	    wide = 1.0f * (st->bar_width == W_thin ? 4 : 7), room,
	    high, at;

	if ((how != W_auto && how != W_scroll) || all < size + 2 || b->kind ==
	    BOX_THING || st->bar_width == W_none || (own != NULL &&
	    (own->display == W_none || (len_is(own->width) && own->width.px ==
	    0 && !aside) || (len_is(own->height) && own->height.px == 0 &&
	    aside))))
		return false;
	room = size - b->border[aside ? LEFT : TOP] - b->border[aside ? RIGHT :
	    BOTTOM] - 4;
	high = fmaxf(room * size / all, fminf(24, room));
	if (room < 16)
		return false;
	at = (room - high) * fminf((aside ? b->node->scroll_x :
	    b->node->scroll_y) / (all - size), 1) + 2;
	r[0] = aside ? b->border[LEFT] + at : b->w - b->border[RIGHT] - wide -
	    2;
	r[1] = aside ? b->h - b->border[BOTTOM] - wide - 2 : b->border[TOP] +
	    at;
	r[2] = aside ? high : wide;
	r[3] = aside ? wide : high;
	return true;
}

static bool
makes_bars(const struct walk *w, const struct box *b)
{
	float r[4];

	return b != w->l->canvas_box && b->node->tag != TAG_html &&
	    (layout_bar(b, false, r) || layout_bar(b, true, r));
}

static void
keep_add(struct layout *l, const float *r, int group, bool stays)
{
	if (l->nkeep < KEEPS)
		l->keep[l->nkeep] = (struct wheeled){ { r[0], r[1], r[2],
		    r[3] }, group, stays };
	if (l->nkeep <= KEEPS)
		l->nkeep++;
}

static void
draw_alone(struct walk *w, struct box *b, struct view v, struct pile *outer)
{
	const struct style *st = b->style;
	struct pile own = { 0 }, *pile = outer;
	bool seen = st->visibility == W_visible, scrolls;
	struct node *n = b->made_up ? NULL : b->node;
	struct view around = v;
	int start, k;

	if (n != NULL && n->tag == TAG_a)
		v.link = true;
	scrolls = st->overflow_x != W_visible || st->overflow_y != W_visible;
	if (seen && b != w->l->canvas_box && ((layout_all && n != NULL) ||
	    has_look(st) || v.link ||
	    scrolls || (n != NULL && (n->tag == TAG_button || n->tag ==
	    TAG_summary || n->tag == TAG_label || n->id != NULL))))
		item_add(w, ITEM_BOX, b, &v, v.x, v.y, b->w, b->h);
	if (b->kind == BOX_THING) {
		if (seen && n != NULL && n->tag == TAG_textarea)
			keep_add(w->l, (float[]){ v.x, v.y, v.x + b->w, v.y +
			    b->h }, v.group, v.fixed || v.stuck);
		if (seen)
			item_add(w, ITEM_THING, b, &v, v.x, v.y, b->w, b->h);
		return;
	}
	if (b->marked && seen)
		item_add(w, ITEM_MARK, b, &v, v.x - 1, v.y + (b->base_first >=
		    0 ? b->base_first : st->font_size), 0, 0);
	if (makes_pile(b))
		pile = &own;
	start = w->l->nitems;
	if (!nobody(b) && st->position != W_static_) {
		v.late_x = v.x;
		v.late_y = v.y;
		v.late_box = b;
	}
	if (scrolls && b->kind != BOX_ROW && b->kind != BOX_GROUP &&
	    !(n != NULL && (n->tag == TAG_html || n->tag == TAG_body))) {
		round_in(w->l, b, &v);
		clip_to(v.clip, st->overflow_x == W_visible ? -1e9f : v.x +
		    b->border[LEFT], st->overflow_y == W_visible ? -1e9f :
		    v.y + b->border[TOP], st->overflow_x == W_visible ? 1e9f :
		    v.x + b->w - b->border[RIGHT], st->overflow_y ==
		    W_visible ? 1e9f : v.y + b->h - b->border[BOTTOM]);
	}
	if (n != NULL && scrolls) {
		v.inner = true;
		v.port[0] = v.x + b->border[LEFT];
		v.port[1] = v.y + b->border[TOP];
		v.port[2] = v.x + b->w - b->border[RIGHT];
		v.port[3] = v.y + b->h - b->border[BOTTOM];
		v.in[0] = v.in[1] = -1e9f;
		v.in[2] = v.in[3] = 1e9f;
		v.x -= n->scroll_x;
		v.y -= n->scroll_y;
		if (st->position != W_static_) {
			v.late_x = v.x;
			v.late_y = v.y;
		}
	}
	if (!nobody(b) && st->position != W_static_) {
		memcpy(v.late_clip, v.clip, sizeof(v.clip));
		v.late_round = v.round;
	}
	draw_inside(w, b, &v, pile);
	if (scrolls && n != NULL) {	/* how far it can be scrolled */
		b->full_w = 0;
		b->full_h = b->flow_h;
		for (k = start; k < w->l->nitems; k++) {
			const struct item *t = &w->l->items[k];

			if (t->group != v.group && !(t->kind == ITEM_OPEN &&
			    w->l->groups[t->group - 1].outer == v.group))
				continue;
			b->full_w = fmaxf(b->full_w, t->x + t->w - v.x +
			    b->padding[RIGHT] + b->border[RIGHT]);
			b->full_h = fmaxf(b->full_h, t->y + t->h - v.y +
			    b->padding[BOTTOM] + b->border[BOTTOM]);
		}
	}
	if (scrolls && n != NULL && n->tag != TAG_html && n->tag != TAG_body &&
	    (st->overflow_y == W_auto || st->overflow_y == W_scroll) &&
	    b->full_h > b->h + 1)
		keep_add(w->l, (float[]){ around.x, around.y, around.x +
		    b->w, around.y + b->h }, around.group, around.fixed ||
		    around.stuck);
	if (pile == &own)
		pile_end(w, &own, start);
	if (scrolls && seen && n != NULL && !makes_bars(w, b))
		return;
	if (scrolls && seen && n != NULL)
		item_add(w, ITEM_BAR, b, &around, around.x, around.y, b->w,
		    b->h);
}

void
layout_items(struct layout *l, float window_w, float window_h)
{
	struct walk w = { l, window_w, window_h };
	struct view v = { .opacity = 1, .clip = { -1e9f, -1e9f, 1e9f, 1e9f },
	    .late_clip = { -1e9f, -1e9f, 1e9f, 1e9f } };
	struct pile pile = { 0 };
	const struct box *html = l->root->first, *body;

	l->nitems = l->ngroups = l->nrounds = 0;
	l->nfar = l->layers = -1;
	l->nkeep = 0;
	l->nkept = -1;
	l->sticks = l->sorted = false;
	l->texts = 0;
	l->w = 0;
	l->h = l->root->h;
	/* The background of the page is that of <html>, or else of <body>. */
	l->canvas_box = NULL;
	if (html != NULL) {
		if (has_look(html->style) && ((html->style->bg >> 24) != 0 ||
		    html->style->bg_image != NULL))
			l->canvas_box = html;
		else
			for (body = html->first; body != NULL;
			    body = body->next)
				if (body->node != NULL && body->node->tag ==
				    TAG_body && ((body->style->bg >> 24) != 0 ||
				    body->style->bg_image != NULL))
					l->canvas_box = body;
	}
	v.port[0] = l->x;
	v.port[1] = l->y;
	v.port[2] = l->x + window_w;
	v.port[3] = l->y + window_h;
	v.in[2] = l->root->w;
	v.in[3] = l->root->h;
	find_mixes(l->root);
	draw_box(&w, l->root, v, &pile);
	pile_end(&w, &pile, 0);
}

bool
layout_light(struct layout *l, const struct light *which, int n)
{
	struct bundle *g;
	struct item *t;
	struct box *b;
	const struct style *st;
	double k[16];
	int i, j;
	bool any, behind;

	if (l->stale)
		return true;
	for (i = 0; i < n; i++) {
		for (j = 0, any = false; j < l->ngroups; j++) {
			float r[4] = { 1e9f, 1e9f, -1e9f, -1e9f };

			g = &l->groups[j];
			b = g->box;
			st = b->style;
			if (st != which[i].st)
				continue;
			/* It wouldn't be one, or nothing of it would be there,
			 * or its place among others is another one. */
			if (!makes_group(b) || g->deep || l->sorted || g->own <=
			    0.002f || st->opacity <= 0.002f)
				return false;
			any = true;
			g->opacity *= st->opacity / g->own;
			g->own = st->opacity;
			turned_by(b, g->x, g->y, k);
			behind = flatten(g, k);
			g->flat = g->flat || all_cut(st->clip_path) ||
			    (st->one_sided && behind);
			matrix_rect(g->m, g->x, g->y, g->x + b->w, g->y + b->h,
			    r);
			if (r[0] > r[2] || r[1] > r[3])
				r[0] = r[2] = g->x, r[1] = r[3] = g->y;
			t = &l->items[g->item];
			t->x = r[0];
			t->y = r[1];
			t->w = r[2] - r[0];
			t->h = r[3] - r[1];
			if (g->outer == 0 && !g->fixed && t->w > 0 && t->h >
			    0) {
				l->w = fmaxf(l->w, fminf(r[2], t->clip[2]));
				l->h = fmaxf(l->h, fminf(r[3], t->clip[3]));
			}
		}
		/* There's none if what it's in isn't to be seen. */
		b = which[i].n != NULL ? which[i].n->box : NULL;
		if (!any && (which[i].n == NULL || (b != NULL && !makes_group(
		    b))))
			return false;
	}
	l->layers = l->nkept = -1;
	return true;
}

/* Is a before b in the page? */
static bool
is_before(const struct box *a, const struct box *b)
{
	const struct box *k;
	int na = 0, nb = 0, deeper;

	for (k = a; k != NULL; k = k->parent)
		na++;
	for (k = b; k != NULL; k = k->parent)
		nb++;
	deeper = na - nb;
	for (; na > nb; na--)
		a = a->parent;
	for (; nb > na; nb--)
		b = b->parent;
	if (a == b)
		return deeper < 0;
	while (a->parent != b->parent) {
		a = a->parent;
		b = b->parent;
	}
	for (k = a->next; k != NULL && k != b; k = k->next)
		;
	return k != NULL;
}

/* The first in the page comes first. */
static struct box *
ties_next(struct box **ties, int n)
{
	struct box *first;
	int i, at = 0;

	for (i = 1; i < n; i++)
		if (is_before(ties[i], ties[at]))
			at = i;
	first = ties[at];
	ties[at] = ties[0];
	return first;
}

static void
lay(struct layout *l, struct doc *d, float window_w, float window_h, float zoom,
    size_fn size, float scroll_x, float scroll_y, bool again)
{
	struct place p = { .a = &l->arena, .size = size, .window_w = window_w,
	    .window_h = window_h, .zoom = zoom, .tight = d->tight, .nanchors =
	    -1, .scroll_x = scroll_x, .scroll_y = scroll_y };
	struct box **ties = NULL;
	int i = 0, k = 0, nties = 0;

	l->root = p.root = boxes_make(d, &l->arena, size, again);
	l->x = l->tied_x = scroll_x;
	l->y = l->tied_y = scroll_y;
	box_layout(&p, l->root, window_w, window_h, window_w, -1, NULL, 0, 0);
	settle(&p);
	l->root->from = NULL;
	/* Those that go by where others are wait until the others are there. */
	while (i < p.nlate || k < nties) {
		if (i == p.nlate) {
			late_layout(&p, ties_next(ties + k, nties - k),
			    l->root);
			k++;
		} else if (is_tied(p.late[i]->style)) {
			if (nties % 16 == 0)
				ties = xrealloc(ties, sizeof(*ties) * (size_t)(
				    nties + 16));
			ties[nties++] = p.late[i++];
		} else
			late_layout(&p, p.late[i++], l->root);
		settle(&p);
	}
	free(ties);
	free(p.late);
	free(p.anchor);
	free(p.unsure);
	l->w = 0;
	l->h = l->root->h;
}

struct layout *
layout_make(struct doc *d, float window_w, float window_h, float zoom,
    size_fn size, float scroll_x, float scroll_y)
{
	struct layout *l = xcalloc(1, sizeof(*l));

	lay(l, d, window_w, window_h, zoom, size, scroll_x, scroll_y, false);
	l->size = l->arena.total;
	return l;
}

bool
layout_again(struct layout *l, struct doc *d, float window_w, float window_h,
    float zoom, size_fn size, float scroll_x, float scroll_y)
{
	/* What isn't used any more is still there. */
	if (l->arena.total > l->size * 3 + (4 << 20))
		return false;
	lay(l, d, window_w, window_h, zoom, size, scroll_x, scroll_y, true);
	return true;
}

void
layout_forget(struct node *n)
{
	struct node *k;

	for (k = n; k != NULL; k = node_next_all(k, n))
		k->same = false;
}

void
layout_changed(struct node *n)
{
	struct node *up;

	for (; n != NULL; n = up) {
		n->same = false;
		/* Nobody knows right now which slot it's in. */
		if (n->slot == NULL && n->parent != NULL && n->parent->shadow !=
		    NULL)
			layout_forget(n->parent);
		up = n->type == NODE_FRAGMENT ? n->host : flat_up(n);
	}
}

bool
layout_room(const struct node *n, float *w, float *h)
{
	const struct box *b = n->box;

	if (b == NULL || b->kind == BOX_INLINE)
		return false;
	*w = fmaxf(b->w - box_extra_w(b), 0);
	*h = fmaxf(b->h - box_extra_h(b), 0);
	return true;
}

bool
layout_where(const struct node *n, float *x, float *y)
{
	if (n->box == NULL)
		return false;
	box_where(n->box, x, y);
	return true;
}

bool
layout_seen(const struct node *n, float *x, float *y, bool *fixed)
{
	const struct box *b = n->box, *was = NULL;
	float dx, dy;

	*x = *y = 0;
	*fixed = false;
	for (; b != NULL; was = b, b = b->from) {
		if (was != NULL && b->node != NULL && !b->made_up &&
		    (b->style->overflow_x != W_visible || b->style->overflow_y
		    != W_visible) && b->node->tag != TAG_html) {
			*x -= b->node->scroll_x;
			*y -= b->node->scroll_y;
		}
		box_shift(b, &dx, &dy);
		*x += b->x + dx;
		*y += b->y + dy;
		if (b->from == NULL && b->style != NULL && b->style->position ==
		    W_fixed)
			*fixed = true;
	}
	return n->box != NULL;
}

/* What's moved after it's turned */
static void
matrix_move(double *m, float x, float y)
{
	int i;

	for (i = 0; i < 4; i++) {
		m[i * 4] += m[i * 4 + 3] * (double)x;
		m[i * 4 + 1] += m[i * 4 + 3] * (double)y;
	}
}

bool
layout_rect(const struct node *n, float *r, bool *fixed)
{
	const struct box *b = n->box, *was = NULL, *up;
	float x = 0, y = 0;
	double m[16], k[16];
	bool turned = false;
	int i;

	*fixed = false;
	if (b == NULL)
		return false;
	r[2] = b->w;
	r[3] = b->h;
	for (; b != NULL; was = b, b = b->from) {
		const struct style *st = b->style;
		float dx = 0, dy = 0;

		for (up = was; up != NULL && up->parent != NULL && nobody(
		    up->parent); up = up->parent)
			;
		if (up != NULL && up->parent == b && !nobody(b)) {
			if (st->eye.word == W_length && st->eye.px > 0) {
				struct view v = { 0 };

				if (!turned)
					memcpy(m, nothing, sizeof(m));
				turned = true;
				matrix_move(m, x, y);
				x = y = 0;
				eye_of(b, &v, k);
				css_times(k, m);
				memcpy(m, k, sizeof(m));
			}
			/* It's as if painted on that, if it isn't deep. */
			for (i = 0; i < 4 && turned && !st->space; i++)
				m[i * 4 + 2] = m[8 + i] = i == 2;
		}
		if (was != NULL && b->node != NULL && !b->made_up &&
		    (st->overflow_x != W_visible || st->overflow_y !=
		    W_visible) && b->node->tag != TAG_html) {
			dx = -b->node->scroll_x;
			dy = -b->node->scroll_y;
		}
		x += dx;
		y += dy;
		if (st != NULL && st->turns && !nobody(b) && b->kind !=
		    BOX_INLINE) {
			if (!turned)
				memcpy(m, nothing, sizeof(m));
			turned = true;
			matrix_move(m, x, y);
			x = y = 0;
			turned_by(b, 0, 0, k);
			css_times(k, m);
			memcpy(m, k, sizeof(m));
		}
		box_shift(b, &dx, &dy);
		x += b->x + dx;
		y += b->y + dy;
		if (b->from == NULL && st != NULL && st->position == W_fixed)
			*fixed = true;
	}
	if (turned) {
		struct bundle g;
		float all[4] = { 1e9f, 1e9f, -1e9f, -1e9f };

		flatten(&g, m);
		matrix_rect(g.m, 0, 0, r[2], r[3], all);
		if (all[0] > all[2])
			all[0] = all[1] = all[2] = all[3] = 0;
		x += all[0];
		y += all[1];
		r[2] = all[2] - all[0];
		r[3] = all[3] - all[1];
	}
	r[0] = x;
	r[1] = y;
	return true;
}

bool
layout_into(const struct layout *l, int group, float x, float y,
    float scroll_x, float scroll_y, float *to_x, float *to_y)
{
	const struct bundle *g;

	*to_x = x;
	*to_y = y;
	if (group == 0)
		return true;
	g = &l->groups[group - 1];
	if (g->outer != 0) {
		if (!layout_into(l, g->outer, x, y, scroll_x, scroll_y, &x, &y))
			return false;
	} else if (!g->fixed) {
		x += scroll_x;
		y += scroll_y;
	}
	if (g->flat || x < g->clip[0] || y < g->clip[1] || x >= g->clip[2] ||
	    y >= g->clip[3])
		return false;
	return matrix_at(g->back, x, y, to_x, to_y);
}

void
layout_free(struct layout *l)
{
	if (l == NULL)
		return;
	arena_free(&l->arena);
	free(l->items);
	free(l->groups);
	free(l->rounds);
	free(l->far);
	free(l);
}
