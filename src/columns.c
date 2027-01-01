/* SPDX-License-Identifier: 0BSD */
/* Text in several columns, from the CSS Multi-column Layout specification: all
 * of it is laid out in one long column first, which is then cut into pieces
 * that go side by side. */
#include "layoutint.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* What can't be cut: a line, a picture... from y0 to y1 in the long column */
struct atom {
	float y0, y1;
	bool cut;			/* a new column has to begin with it */
	int column;
	float from;			/* where that column begins */
};

struct atoms {
	struct atom *v;
	int n, room;
};

bool
columns_has(const struct box *b)
{
	return b->kind == BOX_BLOCK && !b->made_up && (b->style->columns > 0 ||
	    len_is(b->style->column_w));
}

static float
gap_of(const struct style *st, float w)
{
	return len_is(st->gap_column) ? fmaxf(len_px(st->gap_column, w), 0) :
	    st->font_size;
}

/* How many, and how wide */
static int
columns_count(const struct style *st, float w, float *wide)
{
	float gap = gap_of(st, w), want = len_is(st->column_w) ? fmaxf(
	    len_px(st->column_w, w), 1) : 0;
	int n = st->columns;

	if (want > 0) {
		int most = (int)floorf((w + gap) / (want + gap) + 0.001f);

		most = most < 1 ? 1 : most;
		n = n > 0 && n < most ? n : most;
	}
	n = n < 1 ? 1 : n > 1000 ? 1000 : n;
	while (n > 1 && (w - gap * (float)(n - 1)) / (float)n < 1)
		n--;
	*wide = fmaxf((w - gap * (float)(n - 1)) / (float)n, 1);
	return n;
}

static struct atom *
atom_add(struct atoms *a, float y0, float y1)
{
	if (a->n == a->room) {
		a->room = a->room > 0 ? a->room * 2 : 64;
		a->v = xrealloc(a->v, sizeof(*a->v) * (size_t)a->room);
	}
	a->v[a->n] = (struct atom){ .y0 = y0, .y1 = y1 };
	return &a->v[a->n++];
}

static bool
is_whole(const struct box *b)
{
	const struct style *st = b->style;

	return b->kind != BOX_BLOCK || b->in_line || b->out ||
	    st->break_inside == W_avoid || st->break_inside == W_avoid_column ||
	    (st->overflow_y != W_visible && st->overflow_y != W_clip) ||
	    columns_has(b);
}

static bool
cuts(uint8_t how)
{
	return how == W_column || how == W_always || how == W_all;
}

static void
atoms_find(struct atoms *a, const struct box *b, float top)
{
	const struct box *k;
	int i, first;
	bool cut = false;

	if (b->lines) {
		for (i = 0; i < b->npieces; i++) {
			const struct piece *q = &b->pieces[i];

			if (q->kind == PIECE_TEXT || q->kind == PIECE_BREAK)
				atom_add(a, top + q->y, top + q->y + q->h);
			else if (q->kind == PIECE_BOX && (!q->box->out ||
			    q->box->style->floating != W_none))
				atom_add(a, top + q->box->y -
				    q->box->margin[TOP], top + q->box->y +
				    q->box->h + q->box->margin[BOTTOM]);
		}
		return;
	}
	for (k = b->first; k != NULL; k = k->next) {
		float y = top + k->y;

		if (k->out && k->style->floating == W_none)
			continue;
		first = a->n;
		if (is_whole(k))
			atom_add(a, y - (k->out ? k->margin[TOP] : 0), y +
			    k->h + (k->out ? k->margin[BOTTOM] : 0));
		else {
			atoms_find(a, k, y);
			if (a->n == first)
				atom_add(a, y, y + k->h);
			/* Its own top and bottom stay with what's next to
			 * them. */
			if (a->v[first].y0 > y)
				a->v[first].y0 = y;
			if (a->v[a->n - 1].y1 < y + k->h)
				a->v[a->n - 1].y1 = y + k->h;
		}
		if (!k->out && !k->made_up) {
			a->v[first].cut = cut || cuts(k->style->break_before);
			cut = cuts(k->style->break_after);
		}
	}
}

static int
by_top(const void *a, const void *b)
{
	const struct atom *x = a, *y = b;

	return x->y0 < y->y0 ? -1 : x->y0 > y->y0;
}

/* Give each one a column. Returns how many columns that makes. */
static int
atoms_place(struct atoms *a, float high)
{
	int i, column = 0;
	float from = 0;

	for (i = 0; i < a->n; i++) {
		struct atom *t = &a->v[i];

		if (i > 0 && (t->cut || t->y1 - from > high + 0.01f)) {
			column++;
			from = t->y0;
		}
		t->column = column;
		t->from = from;
	}
	return column + 1;
}

static const struct atom *
atom_at(const struct atoms *a, float y)
{
	int lo = 0, hi = a->n - 1;

	while (lo < hi) {
		int mid = (lo + hi + 1) / 2;

		if (a->v[mid].y0 <= y + 0.01f)
			lo = mid;
		else
			hi = mid - 1;
	}
	return &a->v[lo];
}

struct moving {
	const struct atoms *a;
	float top, step;	/* from one column to the next */
};

/* Put everything in b where it belongs. Where b was and is, from the box with
 * the columns; in: what its children's places are measured from. */
static void
move(const struct moving *m, struct box *b, float was_y, float dx, float dy)
{
	struct box *k;
	int i;

	for (i = 0; i < b->npieces && b->lines; i++) {
		struct piece *q = &b->pieces[i];
		const struct atom *t;
		float y = q->y + (q->kind == PIECE_AREA ? q->h / 2 : 0);

		if (q->kind == PIECE_BOX)
			continue;
		t = atom_at(m->a, was_y + y - m->top);
		q->x += (float)t->column * m->step - dx;
		q->y += -t->from - dy;
		q->base += -t->from - dy;
	}
	for (k = b->first; k != NULL; k = k->next) {
		const struct atom *t;
		float to_x, to_y, y;

		if (k->kind == BOX_TEXT || k->kind == BOX_BREAK)
			continue;
		if (k->from == NULL) {
			if (k->kind == BOX_INLINE)
				move(m, k, was_y, dx, dy);
			continue;
		}
		y = was_y + k->y;
		t = atom_at(m->a, y + (k->kind == BOX_INLINE ? k->h / 2 : 0) -
		    m->top);
		to_x = (float)t->column * m->step;
		to_y = -t->from;
		k->x += to_x - dx;
		k->y += to_y - dy;
		if (k->kind == BOX_INLINE)
			/* What's in it is measured from the lines' box. */
			move(m, k, was_y, dx, dy);
		else if (!is_whole(k)) {
			const struct atom *end = t;

			move(m, k, y, to_x, to_y);
			while (end < m->a->v + m->a->n - 1 && end->column ==
			    t->column)
				end++;
			/* It goes on in the next one. */
			if (end->column != t->column && end->from + m->top <
			    y + k->h)
				k->h = end->from + m->top - y;
		}
	}
}

/* The children from "first" on are in columns; the space is w by h, or h is
 * below 0. Returns how high they are. */
static float
run_layout(struct place *p, struct box *b, float w, float h, float at)
{
	const struct style *st = b->style;
	struct atoms a = { 0 };
	struct flow own = { 0 };
	struct moving m = { .a = &a, .top = b->border[TOP] + b->padding[TOP] };
	struct box *k2;
	float wide, high, lo, hi, all = 0;
	int n = columns_count(st, w, &wide), i, k;

	all = b->lines ? lines_layout(p, b, wide, &own, 0, 0) :
	    blocks_layout(p, b, wide, -1, &own, 0, 0);
	all = fmaxf(all, flow_end(&own));
	free(own.v);
	m.step = wide + gap_of(st, w);
	atoms_find(&a, b, 0);
	for (i = 0; i < a.n; i++) {
		a.v[i].y0 -= m.top;
		a.v[i].y1 -= m.top;
	}
	if (a.n == 0)
		return all;
	/* What's side by side is one. */
	qsort(a.v, (size_t)a.n, sizeof(*a.v), by_top);
	for (i = k = 0; i < a.n; i++)
		if (k > 0 && a.v[i].y0 < a.v[k - 1].y1 - 0.5f) {
			a.v[k - 1].y1 = fmaxf(a.v[k - 1].y1, a.v[i].y1);
			a.v[k - 1].cut = a.v[k - 1].cut || a.v[i].cut;
		} else
			a.v[k++] = a.v[i];
	a.n = k;
	high = h;
	if (h < 0 || st->column_fill != W_auto) {
		/* As low as it can be with that many */
		lo = all / (float)n;
		hi = all;
		for (i = 0; i < a.n; i++)
			lo = fmaxf(lo, a.v[i].y1 - a.v[i].y0);
		if (atoms_place(&a, hi) < n || n == 1)
			for (i = 0; i < 24 && hi - lo > 0.5f; i++) {
				float mid = (lo + hi) / 2;

				if (atoms_place(&a, mid) <= n)
					hi = mid;
				else
					lo = mid;
			}
		high = h >= 0 && hi > h ? h : hi;
	}
	atoms_place(&a, high);
	move(&m, b, 0, 0, 0);
	for (i = 0, high = 0; i < a.n; i++)
		high = fmaxf(high, a.v[i].y1 - a.v[i].from);
	if (st->rule_style != W_none && a.v[a.n - 1].column > 0) {
		struct rules *r = arena_get(p->a, sizeof(*r));

		*r = (struct rules){ b->rules, wide + m.step - wide - (m.step -
		    wide) / 2, m.step, at, high, a.v[a.n - 1].column };
		b->rules = r;
	}
	free(a.v);
	for (k2 = b->first; at != 0 && k2 != NULL; k2 = k2->next)
		k2->y += at;
	b->base = b->base_first;
	return high;
}

float
columns_layout(struct place *p, struct box *b, float w, float h)
{
	struct box *all = b->first, *last = b->last, *k, *next, *from, *end;
	float at = 0;
	bool spans = false;

	b->rules = NULL;
	for (k = all; k != NULL && !b->lines; k = k->next)
		spans = spans || (!k->out && k->style->span_all == W_all);
	if (!spans)
		return run_layout(p, b, w, h, 0);
	/* Each part between those that go across all has columns of its own. */
	for (from = all; from != NULL; from = next) {
		bool across = !from->out && from->style->span_all == W_all;

		end = from;
		while (!across && end->next != NULL && (end->next->out ||
		    end->next->style->span_all != W_all))
			end = end->next;
		next = end->next;
		end->next = NULL;
		b->first = from;
		b->last = end;
		if (across) {
			struct flow own = { 0 };
			float was = at;

			at += blocks_layout(p, b, w, -1, &own, 0, 0);
			from->y += was;
			free(own.v);
		} else
			at += run_layout(p, b, w, -1, at);
		end->next = next;
	}
	b->first = all;
	b->last = last;
	return at;
}

void
columns_measure_in(const struct box *b, float *least, float *most)
{
	const struct style *st = b->style;
	float gap = gap_of(st, 0), want = len_is(st->column_w) ? len_px(
	    st->column_w, 0) : 0;

	if (want > 0)
		*least = fminf(*least, want);
	if (st->columns > 0)
		*most = fmaxf(*most, want) * (float)st->columns + gap * (float)
		    (st->columns - 1);
	*most = fmaxf(*most, *least);
}
