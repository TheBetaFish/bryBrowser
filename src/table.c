/* SPDX-License-Identifier: 0BSD */
/* Tables, from the CSS 2 specification */
#include "layoutint.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { COLUMNS = 1000 };

struct row {
	struct box *b, *group;
	float at, h;
};

struct column {
	float least, most, pct, set;
	float at, w;
};

struct table {
	struct row *row;
	int rows;
	struct column *col;
	int cols;
	struct box **cell;
	int ncells;
	float gap_x, gap_y;
	bool shared;		/* the borders are shared */
};

static void
rows_add(struct table *t, struct box *group, struct box *first)
{
	struct box *k;

	for (k = first; k != NULL; k = k->next) {
		if (k->kind != BOX_ROW || k->out)
			continue;
		t->row = xrealloc(t->row, sizeof(*t->row) *
		    (size_t)(t->rows + 1));
		memset(&t->row[t->rows], 0, sizeof(*t->row));
		t->row[t->rows].b = k;
		t->row[t->rows++].group = group;
	}
}

static struct table *
table_new(struct box *b)
{
	struct table *t = xcalloc(1, sizeof(*t));
	struct box *k, *c;
	int *down, r, x, pass, room = 0, i;

	t->shared = b->style->collapse == W_collapse;
	if (!t->shared) {
		t->gap_x = fmaxf(b->style->spacing_x.px, 0);
		t->gap_y = fmaxf(b->style->spacing_y.px, 0);
	}
	/* The head first and the foot last, wherever they were written */
	for (pass = 0; pass < 3; pass++)
		for (k = b->first; k != NULL; k = k->next) {
			int when = k->style->display == W_table_header_group ?
			    0 : k->style->display == W_table_footer_group ? 2 :
			    1;

			if (when != pass)
				continue;
			if (k->kind == BOX_GROUP)
				rows_add(t, k, k->first);
			else if (k->kind == BOX_ROW && pass == 1) {
				struct box *next = k->next;

				k->next = NULL;
				rows_add(t, NULL, k);
				k->next = next;
			}
		}
	down = xcalloc(COLUMNS, sizeof(*down));
	for (r = 0; r < t->rows; r++) {
		x = 0;
		for (c = t->row[r].b->first; c != NULL; c = c->next) {
			if (c->kind != BOX_CELL || c->out)
				continue;
			while (x < COLUMNS - 1 && down[x] > 0)
				x++;
			c->column = x;
			c->row = r;
			if (x + c->span_x > COLUMNS)
				c->span_x = COLUMNS - x;
			if (c->span_y > t->rows - r)
				c->span_y = t->rows - r;
			for (i = x; i < x + c->span_x; i++)
				down[i] = c->span_y;
			if (t->ncells == room) {
				room = room > 0 ? room * 2 : 64;
				t->cell = xrealloc(t->cell, sizeof(c) *
				    (size_t)room);
			}
			t->cell[t->ncells++] = c;
			x += c->span_x;
			if (x > t->cols)
				t->cols = x;
			if (x >= COLUMNS)
				break;
		}
		for (i = 0; i < COLUMNS; i++)
			down[i] -= down[i] > 0;
	}
	free(down);
	t->col = xcalloc((size_t)t->cols + 1, sizeof(*t->col));
	for (i = 0; i < t->cols; i++)
		t->col[i].pct = t->col[i].set = -1;
	return t;
}

static void
table_free(struct table *t)
{
	free(t->row);
	free(t->col);
	free(t->cell);
	free(t);
}

/* Of two borders side by side only one is left. */
static void
share_borders(struct table *t, struct box *b)
{
	int i;

	if (!t->shared)
		return;
	for (i = 0; i < t->ncells; i++) {
		struct box *c = t->cell[i];
		const struct style *st = c->style;

		/* The left and the top one are drawn by the one before. */
		c->border[LEFT] = c->column > 0 && st->border_width[RIGHT] >
		    0 ? 0 : st->border_width[LEFT];
		c->border[TOP] = c->row > 0 && st->border_width[BOTTOM] > 0 ?
		    0 : st->border_width[TOP];
		if (c->column == 0 && b->border[LEFT] > 0)
			c->border[LEFT] = 0;
		if (c->row == 0 && b->border[TOP] > 0)
			c->border[TOP] = 0;
		if (c->column + c->span_x == t->cols && b->border[RIGHT] > 0)
			c->border[RIGHT] = 0;
		if (c->row + c->span_y == t->rows && b->border[BOTTOM] > 0)
			c->border[BOTTOM] = 0;
	}
}

/* Rows can have borders if they're shared: they're drawn by the cells. */
static void
columns_measure(struct place *p, struct table *t, struct box *b)
{
	struct column *col = t->col;
	const struct node *n;
	int i, k, wide, most = 1, x = 0;

	/* <col width=...> */
	for (n = b->node != NULL && !b->made_up ? b->node->first : NULL;
	    n != NULL; n = n->next) {
		const struct node *c = n->tag == TAG_colgroup && n->first !=
		    NULL ? n->first : n;

		for (; c != NULL && x < t->cols; c = c == n ? NULL :
		    c->next) {
			const char *v;
			int times;

			if (c->type != NODE_ELEMENT || c->style == NULL ||
			    (c->tag != TAG_col && c->tag != TAG_colgroup))
				continue;
			times = (v = node_attr(c, "span")) != NULL ? atoi(v) :
			    1;
			for (times = times < 1 ? 1 : times; times > 0 && x <
			    t->cols; times--, x++) {
				if (len_is(c->style->width) &&
				    len_has_pct(c->style->width))
					col[x].pct = c->style->width.pct;
				else if (len_is(c->style->width))
					col[x].set = c->style->width.px;
			}
		}
	}
	for (i = 0; i < t->ncells; i++)
		most = t->cell[i]->span_x > most ? t->cell[i]->span_x : most;
	for (wide = 1; wide <= most; wide = wide == 1 ? 2 : most + 1)
		for (i = 0; i < t->ncells; i++) {
			struct box *c = t->cell[i];
			const struct style *st = c->style;
			struct column *v = &col[c->column];
			float lo, hi, sum_lo = 0, sum_hi = 0;

			if (wide == 1 ? c->span_x != 1 : c->span_x == 1)
				continue;
			box_measure(p, c, &lo, &hi);
			box_edges(c, 0);
			if (st->white_space == W_nowrap)
				lo = hi;
			if (c->span_x == 1) {
				if (len_is(st->width) && len_has_pct(
				    st->width))
					v->pct = fmaxf(v->pct, st->width.pct);
				else if (len_is(st->width)) {
					float w = box_size_w(c, st->width, -1),
					    least, x2;

					/* It's never less than its words. */
					least = box_extra_w(c);
					if (c->lines)
						box_inside(p, c, &least, &x2);
					lo = hi = fmaxf(w, least);
					v->set = fmaxf(v->set, lo);
				}
				v->least = fmaxf(v->least, lo);
				v->most = fmaxf(v->most, hi);
				continue;
			}
			if (len_is(st->width) && !len_has_pct(st->width))
				lo = hi = fmaxf(lo, box_size_w(c, st->width,
				    -1));
			for (k = 0; k < c->span_x; k++) {
				sum_lo += v[k].least + (k > 0 ? t->gap_x : 0);
				sum_hi += v[k].most + (k > 0 ? t->gap_x : 0);
			}
			for (k = 0; k < c->span_x; k++) {
				float part = sum_hi > 0 ? v[k].most / sum_hi :
				    1 / (float)c->span_x;

				if (lo > sum_lo)
					v[k].least += (lo - sum_lo) * part;
				if (hi > sum_hi)
					v[k].most += (hi - sum_hi) * part;
			}
		}
	for (i = 0; i < t->cols; i++) {
		if (col[i].set >= 0) {
			col[i].least = fmaxf(col[i].least, 0);
			col[i].most = fmaxf(col[i].least, col[i].set);
		}
		col[i].most = fmaxf(col[i].most, col[i].least);
	}
}

void
table_measure(struct place *p, struct box *b, float *least, float *most)
{
	struct table *t = table_new(b);
	struct box *k;
	float w = 0, pct = 0, lo, hi;
	int i;

	columns_measure(p, t, b);
	*least = *most = t->gap_x * (float)(t->cols + 1);
	for (i = 0; i < t->cols; i++) {
		*least += t->col[i].least;
		*most += t->col[i].most;
		if (t->col[i].pct > 0) {
			pct += t->col[i].pct;
			w = fmaxf(w, t->col[i].most * 100 / t->col[i].pct);
		}
	}
	if (pct > 0 && pct <= 100)
		*most = fmaxf(*most, fminf(w, 10000));
	for (k = b->first; k != NULL; k = k->next)
		if (k->style->display == W_table_caption && !k->out) {
			box_measure(p, k, &lo, &hi);
			*least = fmaxf(*least, lo);
			*most = fmaxf(*most, *least);
		}
	table_free(t);
}

static void
columns_fit(struct table *t, float w, bool fixed)
{
	struct column *col = t->col;
	float least = 0, most = 0, left, open = 0;
	int i, k, nopen = 0;

	w -= t->gap_x * (float)(t->cols + 1);
	if (fixed) {
		/* The first row decides. */
		float sum = 0;

		for (i = 0; i < t->cols; i++)
			col[i].w = -1;
		for (i = 0; i < t->ncells && t->cell[i]->row == 0; i++) {
			struct box *c = t->cell[i];
			float v = box_size_w(c, c->style->width, w);

			for (k = 0; v >= 0 && k < c->span_x; k++)
				col[c->column + k].w = v / (float)c->span_x;
		}
		for (i = 0; i < t->cols; i++) {
			if (col[i].w < 0 && col[i].set >= 0)
				col[i].w = col[i].set;
			if (col[i].w < 0 && col[i].pct >= 0)
				col[i].w = col[i].pct * w / 100;
			if (col[i].w < 0)
				nopen++;
			else
				sum += col[i].w;
		}
		for (i = 0; i < t->cols; i++)
			if (col[i].w < 0)
				col[i].w = fmaxf(w - sum, 0) / (float)nopen;
			else if (nopen == 0 && sum > 0)
				col[i].w *= w / sum;
		return;
	}
	for (i = 0; i < t->cols; i++) {
		if (col[i].pct > 0)
			col[i].most = fmaxf(col[i].least, col[i].pct * w /
			    100);
		col[i].w = col[i].least;
		least += col[i].least;
		most += col[i].most;
	}
	left = w - least;
	if (left <= 0)
		return;
	if (most > w) {
		/* Not all can have what they'd like. Shares go first. */
		float want = 0;

		for (i = 0; i < t->cols; i++)
			if (col[i].pct > 0)
				want += col[i].most - col[i].least;
		if (want > 0) {
			float part = fminf(1, left / want);

			for (i = 0; i < t->cols; i++)
				if (col[i].pct > 0)
					col[i].w += (col[i].most -
					    col[i].least) * part;
			left -= want * part;
		}
		want = 0;
		for (i = 0; i < t->cols; i++)
			if (col[i].pct <= 0)
				want += col[i].most - col[i].least;
		for (i = 0; i < t->cols && want > 0; i++)
			if (col[i].pct <= 0)
				col[i].w += (col[i].most - col[i].least) *
				    left / want;
		return;
	}
	for (i = 0; i < t->cols; i++) {
		col[i].w = col[i].most;
		if (col[i].pct <= 0 && col[i].set < 0) {
			open += col[i].most;
			nopen++;
		}
	}
	left = w - most;
	for (i = 0; i < t->cols && left > 0; i++) {
		if (nopen > 0) {
			if (col[i].pct <= 0 && col[i].set < 0)
				col[i].w += open > 0 ? left * col[i].most /
				    open : left / (float)nopen;
		} else
			col[i].w += most > 0 ? left * col[i].most / most :
			    left / (float)t->cols;
	}
}

static float
caption(struct place *p, struct box *b, float w, float y, enum word side)
{
	struct box *k;

	for (k = b->first; k != NULL; k = k->next) {
		if (k->style->display != W_table_caption || k->out ||
		    k->style->caption_side != side)
			continue;
		box_layout(p, k, w, -1, w, -1, NULL, 0, 0);
		k->from = b;
		k->x = b->border[LEFT] + b->padding[LEFT] + k->margin[LEFT];
		k->y = b->border[TOP] + b->padding[TOP] + y + k->margin[TOP];
		y += k->h + k->margin[TOP] + k->margin[BOTTOM];
	}
	return y;
}

float
table_layout(struct place *p, struct box *b, float w)
{
	struct table *t = table_new(b);
	float y, x, left = b->border[LEFT] + b->padding[LEFT], top =
	    b->border[TOP] + b->padding[TOP], end;
	struct box *k;
	int i, r;

	for (r = 0; r < t->rows; r++)
		if (t->row[r].group != NULL)
			t->row[r].group->from = NULL;
	columns_measure(p, t, b);
	columns_fit(t, w, b->style->table_layout == W_fixed && len_is(
	    b->style->width));
	x = t->gap_x;
	for (i = 0; i < t->cols; i++) {
		t->col[i].at = x;
		x += t->col[i].w + t->gap_x;
	}
	y = caption(p, b, w, 0, W_top);
	for (i = 0; i < t->ncells; i++) {
		struct box *c = t->cell[i];
		struct column *last = &t->col[c->column + c->span_x - 1];
		float space = last->at + last->w - t->col[c->column].at;

		box_edges(c, w);
		box_layout(p, c, w, -1, space, -1, NULL, 0, 0);
		if (c->span_y == 1)
			t->row[c->row].h = fmaxf(t->row[c->row].h, c->h);
	}
	for (r = 0; r < t->rows; r++) {
		float h, base = 0;

		h = box_size_h(t->row[r].b, t->row[r].b->style->height, -1);
		t->row[r].h = fmaxf(t->row[r].h, h);
		/* On one line, if they say nothing else */
		for (i = 0; i < t->ncells; i++) {
			struct box *c = t->cell[i];

			if (c->row == r && c->style->valign == W_baseline &&
			    c->base_first > 0)
				base = fmaxf(base, c->base_first);
		}
		for (i = 0; base > 0 && i < t->ncells; i++) {
			struct box *c = t->cell[i];

			if (c->row == r && c->span_y == 1 && c->style->valign
			    == W_baseline && c->base_first > 0)
				t->row[r].h = fmaxf(t->row[r].h, c->h + base -
				    c->base_first);
		}
	}
	/* Those that go over some rows */
	for (i = 0; i < t->ncells; i++) {
		struct box *c = t->cell[i];
		float h = t->gap_y * (float)(c->span_y - 1);

		if (c->span_y == 1)
			continue;
		for (r = c->row; r < c->row + c->span_y; r++)
			h += t->row[r].h;
		if (c->h > h)
			t->row[c->row + c->span_y - 1].h += c->h - h;
	}
	/* A table that's told to be higher gives it to the rows. */
	end = y + t->gap_y;
	for (r = 0; r < t->rows; r++)
		end += t->row[r].h + t->gap_y;
	if (b->want_h - box_extra_h(b) > end && t->rows > 0)
		for (r = 0; r < t->rows; r++)
			t->row[r].h += (b->want_h - box_extra_h(b) - end) /
			    (float)t->rows;
	y += t->rows > 0 ? t->gap_y : 0;
	for (r = 0; r < t->rows; r++) {
		t->row[r].at = y;
		y += t->row[r].h + t->gap_y;
	}
	for (r = 0; r < t->rows; r++) {
		struct box *row = t->row[r].b, *g = t->row[r].group;

		box_edges(row, w);
		if (g != NULL && g->from == NULL) {
			box_edges(g, w);
			g->from = b;
			g->x = left + t->gap_x;
			g->y = top + t->row[r].at;
			g->w = w - 2 * t->gap_x;
		}
		if (g != NULL)
			g->h = top + t->row[r].at + t->row[r].h - g->y;
		row->from = g != NULL ? g : b;
		row->x = g != NULL ? 0 : left + t->gap_x;
		row->y = top + t->row[r].at - (g != NULL ? g->y : 0);
		row->w = w - 2 * t->gap_x;
		row->h = t->row[r].h;
	}
	{
		float *base = xcalloc((size_t)t->rows + 1, sizeof(*base));

		for (i = 0; i < t->ncells; i++) {
			struct box *c = t->cell[i];

			if (c->style->valign == W_baseline && c->base_first >
			    0)
				base[c->row] = fmaxf(base[c->row],
				    c->base_first);
		}
		for (i = 0; i < t->ncells; i++) {
			struct box *c = t->cell[i];
			struct row *last = &t->row[c->row + c->span_y - 1];
			float h = last->at + last->h - t->row[c->row].at,
			    down = 0;
			struct box *q;
			int n;

			if (c->style->valign == W_middle)
				down = (h - c->h) / 2;
			else if (c->style->valign == W_bottom)
				down = h - c->h;
			else if (c->style->valign == W_baseline &&
			    c->base_first > 0)
				down = base[c->row] - c->base_first;
			down = fminf(down, h - c->h);
			if (down > 0.5f) {
				/* Move all that's in it. */
				for (q = c->first; q != NULL && !c->lines;
				    q = q->next)
					q->y += down;
				for (n = 0; n < c->npieces; n++) {
					struct piece *z = &c->pieces[n];

					z->y += down;
					z->base += down;
					if (z->kind == PIECE_BOX)
						z->box->y += down;
				}
				c->base += down;
				c->base_first += down;
			}
			c->h = h;
			c->from = t->row[c->row].b;
			c->x = t->col[c->column].at - t->gap_x;
			c->y = 0;
			if (c->row == 0 && c->base_first >= 0 &&
			    b->base_first < 0)
				b->base = b->base_first = top + t->row[0].at +
				    c->base_first;
		}
		free(base);
	}
	share_borders(t, b);
	for (k = b->first; k != NULL; k = k->next)
		if (k->out)
			box_late(p, k, b, left, top);
	y = caption(p, b, w, y, W_bottom);
	table_free(t);
	return y;
}
