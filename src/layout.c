/* SPDX-License-Identifier: 0BSD */
/* Blocks, floats, and what's placed by itself; and the order that things are
 * drawn in. From the CSS 2 specification. */
#include "layoutint.h"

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
		box_measure(p, b, &least, &most);
		w = fminf(fmaxf(least, space_w), most) - m;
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

void
box_measure(struct place *p, struct box *b, float *least, float *most)
{
	const struct style *st = b->style;
	float lo = 0, hi = 0, w, v, m;

	if (b->least >= 0) {
		*least = b->least;
		*most = b->most;
		return;
	}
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
				break;
			}
			lo += box_extra_w(b);
			hi += box_extra_w(b);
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
}

/* ---- Floats ---- */

void
flow_space(const struct flow *f, float y, float h, float *x0, float *x1)
{
	int i;

	for (i = 0; f != NULL && i < f->n; i++) {
		const struct side *s = &f->v[i];

		if (s->y1 <= y + 0.01f || s->y0 >= y + h - 0.01f ||
		    s->x1 <= s->x0)
			continue;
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
    float x0, float x1, float y, float *at_x, float *at_y)
{
	bool left = b->style->floating != W_right;
	struct side *s;
	float w, h, a, c, next;
	int i;

	box_layout(p, b, space_w, -1, -1, -1, NULL, 0, 0);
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

/* The margin above it, with those of the first ones in it */
static float
margin_above(struct box *b, float space_w)
{
	float m;
	struct box *k;

	box_edges(b, space_w);
	m = b->margin[TOP];
	while (leaks(b, TOP) && (k = first_block(b)) != NULL &&
	    k->style->clear == W_none) {
		box_edges(k, space_w);
		m = collapse(m, k->margin[TOP]);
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
	if (p->nlate == p->late_room) {
		p->late_room = p->late_room > 0 ? p->late_room * 2 : 32;
		p->late = xrealloc(p->late, sizeof(struct box *) *
		    (size_t)p->late_room);
	}
	p->late[p->nlate++] = b;
}

/* Its style was made for something else, or for nothing in particular. */
static bool
nobody(const struct box *b)
{
	return b->made_up && !b->styled;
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
static float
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
			flow_float(p, flow, k, w, x, x + w, y + at + (first &&
			    leaked ? 0 : margin), &fx, &fy);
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
		if (k->base >= 0)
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

/* What's in a button that's higher than it has to be is in its middle. */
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
	if (fabsf(by) < 0.5f)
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
	const struct style *st = b->style;
	struct flow own = { 0 };
	float w, h, inner_w, inner_h, high = 0;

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
		if (b->lines)
			high = lines_layout(p, b, inner_w, flow, x, y);
		else
			high = blocks_layout(p, b, inner_w, b->parent == NULL ?
			    space_h : inner_h, flow, x, y);
		if (flow == &own)
			high = fmaxf(high, flow_end(&own) - y);
		free(own.v);
		break;
	}
	b->full_h = high + box_extra_h(b);
	if (h < 0) {
		h = box_limit_h(b, high + box_extra_h(b), space_h);
		b->h = h;
		if (b->kind == BOX_FLEX && h != high + box_extra_h(b))
			flex_stretch(p, b);
	}
	b->h = h;
	b->done = true;
	button_center(b);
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
	if (h == b->h)
		return;
	b->h = h;
	button_center(b);
	if (b->kind == BOX_FLEX)
		flex_stretch(p, b);
	else if (b->kind == BOX_BLOCK && b->style->height.word != W_length)
		block_stretch(p, b);
}

/* ---- What's placed by itself ---- */

/* How far it's moved from where it would be */
static void
box_shift(const struct box *b, float *dx, float *dy)
{
	const struct style *st = b->style;
	float w = b->from != NULL ? b->from->w : 0, h = b->from != NULL ?
	    b->from->h : 0;

	*dx = len_px(st->move_x, b->w) + len_px(st->also_x, b->w);
	*dy = len_px(st->move_y, b->h) + len_px(st->also_y, b->h);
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
	    b->style->turns || b->style->filter != NULL)
		return true;
	for (i = 0; i < COUNT(l); i++)
		if (l[i]->px != 0 || l[i]->pct != 0)
			return true;
	return false;
}

static void
late_layout(struct place *p, struct box *b, struct box *root)
{
	const struct style *st = b->style;
	struct box *in = b->parent;
	float hx = 0, hy = 0, hw = p->window_w, hh = p->window_h;
	float sx, sy, side[4], tell_w = -1, tell_h = -1, space, ml, mr;
	bool is[4];
	int i;

	/* Where it would have been */
	box_where(b->from, &sx, &sy);
	sx += b->x;
	sy += b->y;
	if (st->position == W_fixed)
		in = NULL;
	else
		while (in != NULL && (!holds_late(in) || nobody(in)))
			in = in->parent;
	if (in != NULL) {
		box_where(in, &hx, &hy);
		hx += in->border[LEFT];
		hy += in->border[TOP];
		hw = in->w - in->border[LEFT] - in->border[RIGHT];
		hh = in->h - in->border[TOP] - in->border[BOTTOM];
	}
	for (i = 0; i < 4; i++) {
		is[i] = len_is(st->inset[i]);
		side[i] = is[i] ? len_px(st->inset[i], i == LEFT || i ==
		    RIGHT ? hw : hh) : 0;
	}
	box_edges(b, hw);
	space = hw - side[LEFT] - side[RIGHT];
	if (is[LEFT] && is[RIGHT] && !len_is(st->width) && b->kind !=
	    BOX_THING && b->kind != BOX_TABLE && st->width.word == W_auto)
		tell_w = box_limit_w(p, b, space - b->margin[LEFT] -
		    b->margin[RIGHT], hw);
	else if (b->kind != BOX_THING) {
		/* Shrinks to the space, but a share is of all of it. */
		if (len_is(st->width))
			tell_w = box_width(p, b, hw);
		else
			tell_w = box_width(p, b, fmaxf(is[LEFT] || is[RIGHT] ?
			    space : hw - (sx - hx > 0 && sx - hx < hw ?
			    sx - hx : 0), 0));
	}
	if (is[TOP] && is[BOTTOM] && !len_is(st->height) && st->ratio <= 0 &&
	    b->kind != BOX_THING) {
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
	if (is[LEFT] && is[RIGHT]) {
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
		if (is[BOTTOM] && left > 0 && !len_is(st->margin[TOP]))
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
	float port[4];			/* what can be seen when something
					 * around it is scrolled */
	float in[4];			/* the inside of what it's in */
	int group;
	int round, late_round;
	float deep[16];			/* how it's turned, with the ones
					 * around it */
	bool in_deep;
};

struct over {				/* drawn on top of the others */
	struct box *box;
	struct view view;
	int z;
	int items;			/* so many has one that's below */
	bool done;
};

struct pile {
	struct over *v;
	int n, room;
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
	return !nobody(b) && ((b->style->position != W_static_ &&
	    !b->style->z_auto) || (b->style->stacks && b->kind !=
	    BOX_INLINE) ||
	    b->style->position == W_fixed || b->style->position == W_sticky);
}

static bool
has_look(const struct style *s)
{
	return (s->bg >> 24) != 0 || s->bg_image != NULL || s->shadow != NULL ||
	    (s->outline_said && s->outline_style != W_none) ||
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
			k.x = k.y = 0;
			k.clip[0] = k.clip[1] = -1e9f;
			k.clip[2] = k.clip[3] = 1e9f;
		} else if (b->from != around) {
			k.x = v->late_x;
			k.y = v->late_y;
		}
	}
	if (b->style->position == W_sticky && !nobody(b))
		stick(w, b, &k);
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
	o->z = b->style->z_auto ? 0 : b->style->z;
	o->items = 0;
	o->done = false;
	pile->below += o->z < 0;
}

static int
pile_next(const struct pile *pile, bool below)
{
	int i, best = -1;

	for (i = 0; i < pile->n; i++)
		if (!pile->v[i].done && (!below || pile->v[i].z < 0) && (best <
		    0 || pile->v[i].z < pile->v[best].z))
			best = i;
	return best;
}

static void
pile_draw(struct walk *w, struct pile *pile, int i)
{
	struct over o = pile->v[i];	/* there may be more by then */

	pile->v[i].done = true;
	pile->below -= o.z < 0;
	draw_box(w, o.box, o.view, pile);
}

/* Those below go first: draw them last, and then turn it around. */
static void
draw_below(struct walk *w, struct pile *pile, int start)
{
	while (pile->below > 0) {
		int from = w->l->nitems, best = pile_next(pile, true), at =
		    start, i, k;
		struct item *t;

		pile_draw(w, pile, best);
		k = w->l->nitems - from;
		for (i = 0; i < pile->n; i++)
			if (pile->v[i].z < 0 && pile->v[i].done && i != best &&
			    pile->v[i].z <= pile->v[best].z)
				at += pile->v[i].items;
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
	int i;

	draw_below(w, pile, start);
	while ((i = pile_next(pile, false)) >= 0) {
		pile_draw(w, pile, i);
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

void
matrix_at(const float *m, float x, float y, float *to_x, float *to_y)
{
	*to_x = m[0] * x + m[2] * y + m[4];
	*to_y = m[1] * x + m[3] * y + m[5];
}

/* Does it have to be drawn on its own first? */
static bool
makes_group(const struct box *b)
{
	const struct style *st = b->style;

	return !nobody(b) && b->kind != BOX_INLINE && b->kind != BOX_ROW &&
	    b->kind != BOX_GROUP && (st->turns || st->filter != NULL ||
	    st->clip_path != NULL || st->nmask > 0 || st->mix != 0 || b->mixes || (st->opacity < 1 && has_look(st) &&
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

/* Draw what's in it on its own. False if there's nothing to see */
static bool
group_open(struct walk *w, struct box *b, struct view *v)
{
	struct layout *l = w->l;
	const struct style *st = b->style;
	struct bundle *g;
	struct item *t;
	float by, x, y, x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f, deep[16];
	int i, k;

	if (l->ngroups == l->groups_room) {
		l->groups_room = l->groups_room > 0 ? l->groups_room * 2 : 16;
		l->groups = xrealloc(l->groups, sizeof(*l->groups) *
		    (size_t)l->groups_room);
	}
	g = &l->groups[l->ngroups++];
	memset(g, 0, sizeof(*g));
	g->box = b;
	g->outer = v->group;
	g->fixed = v->fixed;
	g->opacity = v->opacity;
	g->mix = st->mix;
	g->apart = b->mixes || st->mix != 0;
	memcpy(g->clip, v->clip, sizeof(g->clip));
	g->x = v->x;
	g->y = v->y;
	g->w = b->w;
	g->h = b->h;
	g->m[0] = g->m[3] = 1;
	if (st->turns) {
		css_matrix(st, b->w, b->h, g->m, deep);
		/* Around the corner of the page, not that of the box */
		g->m[4] += v->x - g->m[0] * v->x - g->m[2] * v->y;
		g->m[5] += v->y - g->m[1] * v->x - g->m[3] * v->y;
		if (v->in_deep) {
			float both[16];

			for (i = 0; i < 4; i++)
				for (k = 0; k < 4; k++)
					both[i * 4 + k] = v->deep[k] * deep[i *
					    4] + v->deep[4 + k] * deep[i * 4 +
					    1] + v->deep[8 + k] * deep[i * 4 +
					    2];
			memcpy(deep, both, sizeof(deep));
		}
		memcpy(v->deep, deep, sizeof(deep));
	}
	v->in_deep = st->deep && (st->turns || v->in_deep);
	by = g->m[0] * g->m[3] - g->m[1] * g->m[2];
	g->flat = !(fabsf(by) > 1e-6f) || all_cut(st->clip_path);
	if (!g->flat) {
		g->back[0] = g->m[3] / by;
		g->back[1] = -g->m[1] / by;
		g->back[2] = -g->m[2] / by;
		g->back[3] = g->m[0] / by;
		g->back[4] = (g->m[2] * g->m[5] - g->m[3] * g->m[4]) / by;
		g->back[5] = (g->m[1] * g->m[4] - g->m[0] * g->m[5]) / by;
	}
	for (i = 0; i < 4; i++) {
		matrix_at(g->m, v->x + (i & 1 ? b->w : 0), v->y + (i & 2 ?
		    b->h : 0), &x, &y);
		x0 = fminf(x0, x);
		x1 = fmaxf(x1, x);
		y0 = fminf(y0, y);
		y1 = fmaxf(y1, y);
	}
	t = item_add(w, ITEM_OPEN, b, v, x0, y0, x1 - x0, y1 - y0);
	t->group = v->group = l->ngroups;
	for (i = 0; i < 4; i++)
		v->clip[i] = v->late_clip[i] = i < 2 ? -1e9f : 1e9f;
	v->round = v->late_round = 0;
	v->opacity = 1;
	return !g->flat;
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
	bool turned = b->style->one_sided && !nobody(b), group;
	struct view was = v;

	v.opacity *= nobody(b) ? 1 : b->style->opacity;
	if (v.opacity <= 0.002f && !layout_all)
		return;
	group = makes_group(b);
	if (!group) {
		if (!turned || !v.in_deep || v.deep[10] >= 0)
			draw_alone(w, b, v, outer);
		return;
	}
	if (group_open(w, b, &v) && !(turned && v.deep[10] < 0)) {
		struct pile own = { 0 };
		int start = w->l->nitems;

		draw_alone(w, b, v, &own);
		pile_end(w, &own, start);
	}
	item_add(w, ITEM_SHUT, b, &was, 0, 0, 0, 0)->group = v.group;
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

static void
draw_alone(struct walk *w, struct box *b, struct view v, struct pile *outer)
{
	const struct style *st = b->style;
	struct pile own = { 0 }, *pile = outer;
	bool seen = st->visibility == W_visible, scrolls;
	struct node *n = b->made_up ? NULL : b->node;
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
		b->full_w = b->full_h = 0;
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
	if (pile != &own)
		return;
	pile_end(w, &own, start);
}

void
layout_items(struct layout *l, float window_w, float window_h)
{
	struct walk w = { l, window_w, window_h };
	struct view v = { .opacity = 1, .deep = { [0] = 1, [5] = 1, [10] = 1,
	    [15] = 1 }, .clip = { -1e9f, -1e9f, 1e9f, 1e9f },
	    .late_clip = { -1e9f, -1e9f, 1e9f, 1e9f } };
	struct pile pile = { 0 };
	const struct box *html = l->root->first, *body;

	l->nitems = l->ngroups = l->nrounds = 0;
	l->sticks = false;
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

struct layout *
layout_make(struct doc *d, float window_w, float window_h, float zoom,
    size_fn size)
{
	struct layout *l = xcalloc(1, sizeof(*l));
	struct place p = { .a = &l->arena, .size = size, .window_w = window_w,
	    .window_h = window_h, .zoom = zoom, .tight = d->tight };
	int i;

	l->root = boxes_make(d, &l->arena, size);
	box_layout(&p, l->root, window_w, window_h, window_w, -1, NULL, 0, 0);
	l->root->from = NULL;
	for (i = 0; i < p.nlate; i++)
		late_layout(&p, p.late[i], l->root);
	free(p.late);
	layout_items(l, window_w, window_h);
	return l;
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

bool
layout_rect(const struct node *n, float *r, bool *fixed)
{
	const struct box *b = n->box, *was = NULL;
	float dx, dy, x0 = 0, y0 = 0, x1, y1;

	*fixed = false;
	if (b == NULL)
		return false;
	x1 = b->w;
	y1 = b->h;
	for (; b != NULL; was = b, b = b->from) {
		if (was != NULL && b->node != NULL && !b->made_up &&
		    (b->style->overflow_x != W_visible || b->style->overflow_y
		    != W_visible) && b->node->tag != TAG_html) {
			x0 -= b->node->scroll_x;
			x1 -= b->node->scroll_x;
			y0 -= b->node->scroll_y;
			y1 -= b->node->scroll_y;
		}
		if (b->style != NULL && b->style->turns && !nobody(b) &&
		    b->kind != BOX_INLINE) {
			float m[6], x[4], y[4];
			int i;

			css_matrix(b->style, b->w, b->h, m, NULL);
			for (i = 0; i < 4; i++)
				matrix_at(m, i & 1 ? x1 : x0, i & 2 ? y1 : y0,
				    &x[i], &y[i]);
			x0 = fminf(fminf(x[0], x[1]), fminf(x[2], x[3]));
			x1 = fmaxf(fmaxf(x[0], x[1]), fmaxf(x[2], x[3]));
			y0 = fminf(fminf(y[0], y[1]), fminf(y[2], y[3]));
			y1 = fmaxf(fmaxf(y[0], y[1]), fmaxf(y[2], y[3]));
		}
		box_shift(b, &dx, &dy);
		x0 += b->x + dx;
		x1 += b->x + dx;
		y0 += b->y + dy;
		y1 += b->y + dy;
		if (b->from == NULL && b->style != NULL && b->style->position ==
		    W_fixed)
			*fixed = true;
	}
	r[0] = x0;
	r[1] = y0;
	r[2] = x1 - x0;
	r[3] = y1 - y0;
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
	matrix_at(g->back, x, y, to_x, to_y);
	return true;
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
	free(l);
}
