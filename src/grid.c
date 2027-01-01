/* SPDX-License-Identifier: 0BSD */
/* Grids, from the CSS Grid Layout specification: columns and rows with sizes,
 * names for areas, and things that find a place for themselves */
#include "layoutint.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { TRACKS = 200 };

struct track {
	float least, most;	/* px, or below 0 if what's in it decides */
	float share;		/* fr */
	bool min_words, max_words;	/* min-content as a word */
	float size, limit;
	float at;
};

struct cell {
	struct box *b;
	int x, y, w, h;		/* x and y are -1 until it's found */
	int order;
};

struct grid {
	struct track col[TRACKS], row[TRACKS];
	int cols, rows;
	int said_cols, said_rows;
	struct cell *cell;
	int ncells;
	bool fits;		/* auto-fit: empty columns take no space */
	const char *areas;
	uint8_t *used;		/* rows by TRACKS */
	int used_rows;
};

/* grid-template-columns: subgrid. It has the ones of the grid that it's in. */
static bool
is_sub(const struct box *b, bool rows)
{
	const char *said = rows ? b->style->grid_rows : b->style->grid_columns;

	return b->kind == BOX_GRID && said != NULL && starts(said,
	    "subgrid") && b->parent != NULL && b->parent->kind == BOX_GRID;
}

static float
gap_of(struct len l, float w)
{
	return len_is(l) ? fmaxf(len_px(l, w), 0) : 0;
}

static void
one_size(const struct style *st, struct span s, float space, struct track *t,
    bool top)
{
	struct len l;

	if (s.n > 2 && lower(s.s[s.n - 1]) == 'r' && lower(s.s[s.n - 2]) ==
	    'f') {
		if (top)
			t->share = fmaxf(strtof(s.s, NULL), 0);
		else
			t->least = 0;
		return;
	}
	if (css_length(st, s, &l) && !(space < 0 && len_has_pct(l))) {
		if (top)
			t->most = fmaxf(len_px(l, space), 0);
		else
			t->least = fmaxf(len_px(l, space), 0);
		return;
	}
	if (top)
		t->max_words = span_is(s, "min-content");
	else
		t->min_words = span_is(s, "min-content");
}

static bool
inside(struct span s, const char *name, struct span *in)
{
	size_t n = strlen(name);

	if (s.n < n + 2 || !same_n(s.s, n, name) || s.s[n] != '(')
		return false;
	in->s = s.s + n + 1;
	in->n = s.n - n - 2;
	return true;
}

/* "200px repeat(3, minmax(0, 1fr))" */
static int
tracks_read(const struct style *st, struct span all, float space, float gap,
    struct track *t, int n, bool *fits)
{
	struct span s, in, a;

	while (n < TRACKS && span_next(&all, &s, ' ')) {
		if (*s.s == '[')
			continue;
		if (inside(s, "repeat", &in)) {
			int times, from = n, k, one;
			bool fill;

			if (!span_next(&in, &a, ','))
				continue;
			fill = span_is(a, "auto-fill") || span_is(a,
			    "auto-fit");
			if (fill && fits != NULL)
				*fits = span_is(a, "auto-fit");
			times = fill ? 1 : atoi(a.s);
			n = tracks_read(st, in, space, gap, t, n, NULL);
			one = n - from;
			if (fill && one > 0) {
				float w = 0;

				for (k = from; k < n; k++)
					w += fmaxf(t[k].most >= 0 ? fmaxf(
					    t[k].most, t[k].least) :
					    t[k].least, 1) + gap;
				times = space < 0 ? 1 : (int)((space + gap +
				    0.01f) / w);
			}
			for (times--; times > 0 && n + one <= TRACKS && one >
			    0; times--)
				for (k = 0; k < one; k++, n++)
					t[n] = t[n - one];
			continue;
		}
		memset(&t[n], 0, sizeof(t[n]));
		t[n].least = t[n].most = -1;
		if (inside(s, "minmax", &in)) {
			if (span_next(&in, &a, ','))
				one_size(st, a, space, &t[n], false);
			if (span_next(&in, &a, ','))
				one_size(st, a, space, &t[n], true);
		} else if (inside(s, "fit-content", &in))
			one_size(st, in, space, &t[n], true);
		else {
			one_size(st, s, space, &t[n], false);
			one_size(st, s, space, &t[n], true);
			if (t[n].share > 0)
				t[n].least = -1;
		}
		n++;
	}
	return n;
}

/* "a b.""c" is fine too, but this way it's simpler to read. */
static const char *
areas_apart(struct place *p, const char *s)
{
	struct buf b = { 0 };
	const char *r;
	bool in = false;

	if (s == NULL)
		return NULL;
	for (; *s != '\0'; s++) {
		if (*s == '"' || *s == '\'') {
			if (!in)
				buf_char(&b, ' ');
			buf_char(&b, '"');
			in = !in;
		} else if (*s == '.') {
			if (b.n > 0 && b.p[b.n - 1] != '"')
				buf_char(&b, ' ');
			while (s[1] == '.')
				s++;
			buf_char(&b, '.');
			if (s[1] != '"' && s[1] != '\'' && s[1] != '\0')
				buf_char(&b, ' ');
		} else
			buf_char(&b, *s);
	}
	buf_add(&b, "", 0);
	r = arena_text(p->a, b.p, b.n);
	buf_free(&b);
	return r;
}

/* Where an area with this name is. In "a a b" "a a c", a is 2 by 2. */
static bool
area_find(const char *areas, struct span name, int *x, int *y, int *w, int *h)
{
	struct span all, row, one;
	int x0 = TRACKS, y0 = TRACKS, x1 = -1, y1 = -1, r = 0, c;

	if (areas == NULL)
		return false;
	all = (struct span){ areas, strlen(areas) };
	while (span_next(&all, &row, ' ')) {
		if (row.n < 2)
			continue;
		row.s++;
		row.n -= 2;
		for (c = 0; span_next(&row, &one, ' '); c++)
			if (one.n == name.n && memcmp(one.s, name.s, one.n) ==
			    0) {
				x0 = c < x0 ? c : x0;
				x1 = c > x1 ? c : x1;
				y0 = r < y0 ? r : y0;
				y1 = r > y1 ? r : y1;
			}
		r++;
	}
	if (x1 < 0)
		return false;
	*x = x0;
	*y = y0;
	*w = x1 - x0 + 1;
	*h = y1 - y0 + 1;
	return true;
}

/* A line has a number, or a name in the list of sizes. 0 if it's neither */
static int
line_find(struct span s, const char *sizes, int tracks, const char *areas,
    bool rows, bool end)
{
	int v, x, y, w, h;
	struct span all, one;

	if (s.n == 0)
		return 0;
	if (is_digit(*s.s) || *s.s == '-') {
		v = atoi(s.s);
		return v < 0 ? tracks + 2 + v : v;
	}
	if (area_find(areas, s, &x, &y, &w, &h))
		return (rows ? y + (end ? h : 0) : x + (end ? w : 0)) + 1;
	if (sizes == NULL)
		return 0;
	all = (struct span){ sizes, strlen(sizes) };
	for (v = 1; span_next(&all, &one, ' ');) {
		struct span in = { one.s + 1, one.n - 2 }, name;

		if (*one.s != '[') {
			v++;
			continue;
		}
		if (one.n < 3)
			continue;
		while (span_next(&in, &name, ' '))
			if (name.n == s.n && memcmp(name.s, s.s, s.n) == 0)
				return v;
	}
	return 0;
}

static void
lines_read(const char *start, const char *end, const char *sizes, int tracks,
    const char *areas, bool rows, int *at, int *span)
{
	struct span a = { start != NULL ? start : "", start != NULL ?
	    strlen(start) : 0 }, b = { end != NULL ? end : "", end != NULL ?
	    strlen(end) : 0 };
	int from = 0, to = 0, n = 0;

	if (a.n > 5 && starts(a.s, "span "))
		n = atoi(a.s + 5);
	else
		from = line_find(a, sizes, tracks, areas, rows, false);
	if (b.n > 5 && starts(b.s, "span "))
		n = atoi(b.s + 5);
	else
		to = line_find(b, sizes, tracks, areas, rows, true);
	if (from > 0 && to > 0) {
		if (to < from) {
			int t = to;

			to = from;
			from = t;
		}
		n = to - from;
	} else if (to > 0) {
		n = n < 1 ? 1 : n;
		from = to - n;
	}
	n = n < 1 ? 1 : n > TRACKS ? TRACKS : n;
	*span = n;
	*at = from > 0 && from <= TRACKS ? from - 1 : -1;
}

static bool
is_free(const struct grid *g, int x, int y, int w, int h)
{
	int i, k;

	for (k = y; k < y + h && k < g->used_rows; k++)
		for (i = x; i < x + w && i < TRACKS; i++)
			if (g->used[k * TRACKS + i])
				return false;
	return true;
}

static void
take(struct grid *g, struct cell *c)
{
	int i, k;

	if (c->x + c->w > TRACKS)
		c->w = TRACKS - c->x;
	if (c->y + c->h > g->used_rows) {
		int n = c->y + c->h + 16;

		g->used = xrealloc(g->used, (size_t)n * TRACKS);
		memset(g->used + g->used_rows * TRACKS, 0, (size_t)(n -
		    g->used_rows) * TRACKS);
		g->used_rows = n;
	}
	for (k = c->y; k < c->y + c->h; k++)
		for (i = c->x; i < c->x + c->w; i++)
			g->used[k * TRACKS + i] = 1;
	if (c->x + c->w > g->cols)
		g->cols = c->x + c->w;
	if (c->y + c->h > g->rows)
		g->rows = c->y + c->h;
}

/* Those that come after what's said: grid-auto-rows */
static void
more_tracks(const struct style *st, const char *said, float space,
    struct track *t, int from, int n)
{
	struct track some[TRACKS];
	int i, many = 0;

	if (said != NULL && from < n)
		many = tracks_read(st, (struct span){ said, strlen(said) },
		    space, 0, some, 0, NULL);
	for (i = from; i < n; i++)
		t[i] = many > 0 ? some[(i - from) % many] : (struct track){
		    .least = -1, .most = -1 };
}

/* Its columns or rows are the ones around it: as large as those are, or as
 * they'd be for what's in it if that isn't known yet */
static int
lend(const struct box *b, bool rows, struct track *t)
{
	int i, n = b->nlent[rows] < 1 ? 1 : b->nlent[rows];
	const float *edge = b->padding, *line = b->border;
	float start = rows ? edge[TOP] + line[TOP] + b->margin[TOP] :
	    edge[LEFT] + line[LEFT] + b->margin[LEFT], end = rows ?
	    edge[BOTTOM] + line[BOTTOM] + b->margin[BOTTOM] : edge[RIGHT] +
	    line[RIGHT] + b->margin[RIGHT];

	for (i = 0; i < n; i++) {
		t[i] = (struct track){ .least = -1, .most = -1 };
		if (b->lent[rows] == NULL)
			continue;
		t[i].least = b->lent[rows][i] - (i == 0 ? start : 0) -
		    (i == n - 1 ? end : 0);
		t[i].least = t[i].most = fmaxf(t[i].least, 0);
	}
	return n;
}

/* Read what the grid is and give everything a place. */
static void grid_free(struct grid *g);

static struct grid *
grid_new(struct place *p, struct box *b, float w, float h, bool late)
{
	struct grid *g = xcalloc(1, sizeof(*g));
	const struct style *st = b->style;
	struct box *k;
	int n = 0, i, x = 0, y = 0, pass;
	bool down = st->grid_flow == W_column, dense = st->grid_flow ==
	    W_dense;

	g->areas = areas_apart(p, st->grid_areas);
	if (is_sub(b, false))
		g->cols = lend(b, false, g->col);
	else if (st->grid_columns != NULL)
		g->cols = tracks_read(st, (struct span){ st->grid_columns,
		    strlen(st->grid_columns) }, w, gap_of(st->gap_column, w),
		    g->col, 0, &g->fits);
	if (is_sub(b, true))
		g->rows = lend(b, true, g->row);
	else if (st->grid_rows != NULL)
		g->rows = tracks_read(st, (struct span){ st->grid_rows,
		    strlen(st->grid_rows) }, h, gap_of(st->gap_row, h > 0 ? h :
		    0), g->row, 0, NULL);
	g->said_cols = g->cols;
	g->said_rows = g->rows;
	if (g->areas != NULL) {
		struct span all = { g->areas, strlen(g->areas) }, row, one;
		int r = 0, c;

		for (; span_next(&all, &row, ' '); r++) {
			if (row.n < 2)
				continue;
			row.s++;
			row.n -= 2;
			for (c = 0; span_next(&row, &one, ' '); c++)
				;
			if (c > g->cols && c <= TRACKS)
				g->cols = c;
		}
		if (r > g->rows && r <= TRACKS)
			g->rows = r;
	}
	if (g->cols == 0 && !down)
		g->cols = 1;
	if (g->rows == 0 && down)
		g->rows = 1;
	for (k = b->first; k != NULL; k = k->next)
		n++;
	g->cell = xcalloc((size_t)n + 1, sizeof(*g->cell));
	for (k = b->first; k != NULL; k = k->next) {
		struct cell c = { .b = k, .order = k->style->order };
		const struct style *s = k->style;

		if (s->position == W_absolute || s->position == W_fixed) {
			if (late)
				box_late(p, k, b, b->border[LEFT] +
				    b->padding[LEFT], b->border[TOP] +
				    b->padding[TOP]);
			continue;
		}
		if (s->area == NULL || !area_find(g->areas, (struct span){
		    s->area, strlen(s->area) }, &c.x, &c.y, &c.w, &c.h)) {
			lines_read(s->column_start, s->column_end,
			    st->grid_columns, g->cols, g->areas, false, &c.x,
			    &c.w);
			lines_read(s->row_start, s->row_end, st->grid_rows,
			    g->rows, g->areas, true, &c.y, &c.h);
		}
		for (i = g->ncells++; i > 0 && g->cell[i - 1].order > c.order;
		    i--)
			g->cell[i] = g->cell[i - 1];
		g->cell[i] = c;
	}
	/* First those that know, then those that know their row, then all */
	for (pass = 0; pass < 3; pass++)
		for (i = 0; i < g->ncells; i++) {
			struct cell *c = &g->cell[i];

			if (pass == 0) {
				if (c->x >= 0 && c->y >= 0)
					take(g, c);
				else if (c->x < 0 && c->w > g->cols && !down)
					g->cols = c->w;
				continue;
			}
			if (c->x >= 0 && c->y >= 0)
				continue;
			if (pass == 1) {
				if (down ? c->x < 0 : c->y < 0)
					continue;
				if (down)
					for (c->y = 0; !is_free(g, c->x, c->y,
					    c->w, c->h); c->y++)
						;
				else
					for (c->x = 0; c->x < TRACKS - 1 &&
					    !is_free(g, c->x, c->y, c->w,
					    c->h); c->x++)
						;
				take(g, c);
				continue;
			}
			if (dense)
				x = y = 0;
			if (down) {
				if (c->y >= 0) {
					if (c->y < y)
						x++;
					y = c->y;
					while (x < TRACKS - 1 && !is_free(g, x,
					    y, c->w, c->h))
						x++;
				} else
					while (x < TRACKS - 1 && ((y + c->h >
					    g->rows && y > 0) || !is_free(g, x,
					    y, c->w, c->h)))
						if (++y + c->h > g->rows) {
							y = 0;
							x++;
						}
			} else if (c->x >= 0) {
				if (c->x < x)
					y++;
				x = c->x;
				while (!is_free(g, x, y, c->w, c->h))
					y++;
			} else
				while ((x + c->w > g->cols && x > 0) ||
				    !is_free(g, x, y, c->w, c->h))
					if (++x + c->w > g->cols) {
						x = 0;
						y++;
					}
			c->x = x;
			c->y = y;
			take(g, c);
			if (down)
				y += c->h;
			else
				x += c->w;
		}
	if (g->rows > TRACKS) {		/* too many: the last ones share */
		g->rows = TRACKS;
		for (i = 0; i < g->ncells; i++) {
			struct cell *c = &g->cell[i];

			if (c->y >= TRACKS)
				c->y = TRACKS - 1;
			if (c->y + c->h > TRACKS)
				c->h = TRACKS - c->y;
		}
	}
	more_tracks(st, st->auto_columns, w, g->col, g->said_cols, g->cols);
	more_tracks(st, st->auto_rows, h, g->row, g->said_rows, g->rows);
	for (i = 0; i < g->ncells; i++) {
		struct cell *c = &g->cell[i];

		c->b->nlent[0] = c->w;
		c->b->nlent[1] = c->h;
	}
	return g;
}

static void
grid_free(struct grid *g)
{
	free(g->cell);
	free(g->used);
	free(g);
}

/* Something this large is in n tracks from t on: make them larger. */
static void
widen(struct track *t, int n, float want, float gap, bool top)
{
	float sum = gap * (float)(n - 1);
	int i, open = 0;

	for (i = 0; i < n; i++) {
		sum += top ? t[i].limit : t[i].size;
		if (t[i].share > 0 && n > 1)
			return;		/* the share takes it */
		open += top ? t[i].most < 0 : t[i].least < 0;
	}
	if (sum >= want || open == 0)
		return;
	for (i = 0; i < n; i++)
		if (top ? t[i].most < 0 : t[i].least < 0) {
			if (top)
				t[i].limit += (want - sum) / (float)open;
			else
				t[i].size += (want - sum) / (float)open;
		}
}

/* Share out the space. Below 0 it's as large as it wants to be. */
static void
tracks_fit(struct track *t, int n, float space, float gap, bool stretch)
{
	float left, shares = 0, sum;
	int i, open = 0, round;

	for (i = 0; i < n; i++) {
		if (t[i].least >= 0)
			t[i].size = fmaxf(t[i].size, t[i].least);
		if (t[i].most >= 0)
			t[i].limit = t[i].most;
		t[i].limit = fmaxf(t[i].limit, t[i].size);
		shares += t[i].share;
	}
	if (space < 0) {
		float one = 0;

		for (i = 0; i < n; i++)
			if (t[i].share > 0)
				one = fmaxf(one, t[i].limit / fmaxf(
				    t[i].share, 1));
			else
				t[i].size = t[i].limit;
		for (i = 0; i < n; i++)
			if (t[i].share > 0)
				t[i].size = fmaxf(t[i].size, one *
				    t[i].share);
		return;
	}
	/* Up to what they'd like, as far as there's room */
	for (round = 0; round < n + 1; round++) {
		sum = gap * (float)(n - 1);
		open = 0;
		for (i = 0; i < n; i++) {
			sum += t[i].size;
			open += t[i].share == 0 && t[i].size < t[i].limit -
			    0.01f;
		}
		left = space - sum;
		if (open == 0 || left <= 0.01f)
			break;
		for (i = 0; i < n; i++)
			if (t[i].share == 0 && t[i].size < t[i].limit - 0.01f)
				t[i].size = fminf(t[i].limit, t[i].size +
				    left / (float)open);
	}
	if (shares > 0) {
		/* fr: those that need more than their part take it first. */
		bool full[TRACKS] = { false };

		for (round = 0; round <= n; round++) {
			bool again = false;

			left = space - gap * (float)(n - 1);
			shares = 0;
			for (i = 0; i < n; i++)
				if (t[i].share == 0 || full[i])
					left -= t[i].size;
				else
					shares += t[i].share;
			if (shares <= 0)
				break;
			for (i = 0; i < n; i++)
				if (t[i].share > 0 && !full[i] && left *
				    t[i].share / fmaxf(shares, 1) <
				    t[i].size) {
					full[i] = again = true;
				}
			if (again)
				continue;
			for (i = 0; i < n; i++)
				if (t[i].share > 0 && !full[i])
					t[i].size = left * t[i].share /
					    fmaxf(shares, 1);
			break;
		}
		return;
	}
	open = 0;
	for (i = 0; i < n; i++)
		open += t[i].most < 0;
	sum = gap * (float)(n - 1);
	for (i = 0; i < n; i++)
		sum += t[i].size;
	if (stretch && sum < space && open > 0)
		for (i = 0; i < n; i++)
			if (t[i].most < 0)
				t[i].size += (space - sum) / (float)open;
}

static void
columns_measure(struct place *p, struct grid *g, float gap)
{
	int i, wide;
	float lo, hi;

	for (wide = 1; wide <= g->cols; wide++)
		for (i = 0; i < g->ncells; i++) {
			struct cell *c = &g->cell[i];

			if (c->w != wide)
				continue;
			if (is_sub(c->b, false)) {
				/* What's in it makes ours wider. */
				struct grid *in;
				float edge;
				int k;

				box_edges(c->b, 0);
				in = grid_new(p, c->b, -1, -1, false);
				columns_measure(p, in, gap);
				for (k = 0; k < c->w && k < in->cols; k++) {
					edge = (k == 0 ? c->b->margin[LEFT] +
					    c->b->border[LEFT] +
					    c->b->padding[LEFT] : 0) + (k ==
					    c->w - 1 ? c->b->margin[RIGHT] +
					    c->b->border[RIGHT] +
					    c->b->padding[RIGHT] : 0);
					widen(&g->col[c->x + k], 1,
					    in->col[k].size + edge, gap,
					    false);
					widen(&g->col[c->x + k], 1, fmaxf(
					    in->col[k].limit, in->col[k].size)
					    + edge, gap, true);
				}
				grid_free(in);
				continue;
			}
			box_measure(p, c->b, &lo, &hi);
			widen(&g->col[c->x], c->w, lo, gap, false);
			widen(&g->col[c->x], c->w, g->col[c->x].max_words ?
			    lo : hi, gap, true);
		}
}

void
grid_measure(struct place *p, struct box *b, float *least, float *most)
{
	struct grid *g = grid_new(p, b, -1, -1, false);
	float gap = gap_of(b->style->gap_column, 0);
	int i;

	columns_measure(p, g, gap);
	*least = *most = gap * (float)(g->cols - 1);
	for (i = 0; i < g->cols; i++) {
		struct track *t = &g->col[i];

		*least += fmaxf(t->size, t->least);
	}
	tracks_fit(g->col, g->cols, -1, gap, false);
	for (i = 0; i < g->cols; i++)
		*most += g->col[i].size;
	*most = fmaxf(*most, *least);
	grid_free(g);
}

/* Where the tracks begin. Returns how large it all is. */
static float
tracks_place(struct track *t, int n, float space, float gap, enum word how)
{
	float at = 0, between = 0, sum = gap * (float)(n - 1);
	int i;

	for (i = 0; i < n; i++)
		sum += t[i].size;
	if (space > sum && n > 0) {
		float left = space - sum;

		if (how == W_center)
			at = left / 2;
		else if (how == W_end || how == W_right || how == W_flex_end)
			at = left;
		else if (how == W_space_between && n > 1)
			between = left / (float)(n - 1);
		else if (how == W_space_around) {
			between = left / (float)n;
			at = between / 2;
		} else if (how == W_space_evenly)
			at = between = left / (float)(n + 1);
	}
	for (i = 0; i < n; i++) {
		t[i].at = at;
		at += t[i].size + gap + between;
	}
	return fmaxf(sum, 0);
}

/* Tell the grids in this one how large their columns or rows are. */
static void
lend_out(struct place *p, struct grid *g, bool rows)
{
	struct track *t = rows ? g->row : g->col;
	float *all = NULL;
	int i, n = rows ? g->rows : g->cols;

	for (i = 0; i < g->ncells; i++) {
		struct cell *c = &g->cell[i];

		if (!is_sub(c->b, rows))
			continue;
		if (all == NULL) {
			int k;

			all = arena_get(p->a, sizeof(*all) * (size_t)(n + 1));
			for (k = 0; k < n; k++)
				all[k] = t[k].size;
		}
		c->b->lent[rows] = all + (rows ? c->y : c->x);
	}
}

/* Scripts can ask how large they are. */
static void
tracks_keep(struct place *p, const struct grid *g, struct box *b, bool rows)
{
	const struct track *t = rows ? g->row : g->col;
	int n = rows ? g->rows : g->cols, i;

	if (n > b->tracks_room[rows]) {
		b->tracks[rows] = arena_get(p->a, sizeof(float) * (size_t)n);
		b->tracks_room[rows] = n;
	}
	b->ntracks[rows] = n;
	for (i = 0; i < n; i++)
		b->tracks[rows][i] = t[i].size;
}

/* The gap of the grid around it, unless it has its own */
static float
sub_gap(const struct box *b, bool rows, float w)
{
	const struct len *l = rows ? &b->style->gap_row :
	    &b->style->gap_column;

	while (is_sub(b, rows) && !len_is(*l)) {
		b = b->parent;
		l = rows ? &b->style->gap_row : &b->style->gap_column;
	}
	return gap_of(*l, w);
}

float
grid_layout(struct place *p, struct box *b, float w, float h)
{
	struct grid *g = grid_new(p, b, w, h, b->want_h < 0 || !is_sub(b, true)
	    || b->lent[1] != NULL);
	const struct style *st = b->style;
	float gap = sub_gap(b, false, w), row_gap = sub_gap(b, true, h > 0 ?
	    h : 0), r;
	int i, high;

	if (g->fits)			/* empty columns are no columns */
		while (g->cols > 1) {
			for (i = 0; i < g->ncells; i++)
				if (g->cell[i].x + g->cell[i].w >= g->cols)
					break;
			if (i < g->ncells)
				break;
			g->cols--;
		}
	columns_measure(p, g, gap);
	tracks_fit(g->col, g->cols, w, gap, st->justify_content == W_normal ||
	    st->justify_content == W_stretch);
	tracks_place(g->col, g->cols, w, gap, st->justify_content);
	lend_out(p, g, false);
	for (i = 0; i < g->ncells; i++) {
		struct cell *c = &g->cell[i];
		struct box *k = c->b;
		const struct style *s = k->style;
		struct track *last = &g->col[c->x + c->w - 1];
		float space = last->at + last->size - g->col[c->x].at, lo, hi,
		    tell = -1, m, left;
		enum word how = s->justify_self == W_auto ?
		    st->justify_items : s->justify_self;

		box_edges(k, space);
		if (k->kind != BOX_THING && !len_is(s->width)) {
			m = k->margin[LEFT] + k->margin[RIGHT];
			if ((how == W_normal || how == W_stretch || how ==
			    W_auto) && len_is(s->margin[LEFT]) && len_is(
			    s->margin[RIGHT]) && s->width.word == W_auto)
				tell = box_limit_w(p, k, space - m, space);
			else {
				box_measure(p, k, &lo, &hi);
				box_edges(k, space);
				tell = box_limit_w(p, k, fminf(fmaxf(lo,
				    space), hi) - m, space);
			}
		}
		k->lent[1] = NULL;
		box_layout(p, k, space, -1, tell, -1, NULL, 0, 0);
		k->from = b;
		left = space - k->w - k->margin[LEFT] - k->margin[RIGHT];
		k->x = b->border[LEFT] + b->padding[LEFT] + g->col[c->x].at +
		    k->margin[LEFT];
		if (!len_is(s->margin[LEFT]))
			k->x += left > 0 ? len_is(s->margin[RIGHT]) ? left :
			    left / 2 : 0;
		else if (how == W_center)
			k->x += left / 2;
		else if (how == W_end || how == W_right || how == W_flex_end ||
		    how == W_self_end)
			k->x += left;
	}
	for (high = 1; high <= g->rows; high++)
		for (i = 0; i < g->ncells; i++) {
			struct cell *c = &g->cell[i];
			float want;

			if (c->h != high)
				continue;
			if (is_sub(c->b, true) && c->b->own_rows != NULL) {
				int k;

				for (k = 0; k < c->h; k++) {
					want = c->b->own_rows[k];
					if (k == 0)
						want += c->b->margin[TOP] +
						    c->b->border[TOP] +
						    c->b->padding[TOP];
					if (k == c->h - 1)
						want += c->b->margin[BOTTOM] +
						    c->b->border[BOTTOM] +
						    c->b->padding[BOTTOM];
					widen(&g->row[c->y + k], 1, want,
					    row_gap, false);
					widen(&g->row[c->y + k], 1, want,
					    row_gap, true);
				}
				continue;
			}
			want = c->b->h + c->b->margin[TOP] +
			    c->b->margin[BOTTOM];
			widen(&g->row[c->y], c->h, want, row_gap, false);
			widen(&g->row[c->y], c->h, want, row_gap, true);
		}
	tracks_fit(g->row, g->rows, h, row_gap, st->align_content == W_normal ||
	    st->align_content == W_stretch);
	r = tracks_place(g->row, g->rows, h, row_gap, st->align_content);
	lend_out(p, g, true);
	if (is_sub(b, true)) {
		b->own_rows = arena_get(p->a, sizeof(*b->own_rows) *
		    (size_t)(g->rows + b->nlent[1] + 1));
		for (i = 0; i < g->rows; i++)
			b->own_rows[i] = g->row[i].size;
	}
	for (i = 0; i < g->ncells; i++) {
		struct cell *c = &g->cell[i];
		struct box *k = c->b;
		const struct style *s = k->style;
		struct track *last = &g->row[c->y + c->h - 1];
		float space = last->at + last->size - g->row[c->y].at, left,
		    m = k->margin[TOP] + k->margin[BOTTOM];
		enum word how = s->align_self == W_auto ? st->align_items :
		    s->align_self;

		if (is_sub(k, true)) {
			float x = k->x;

			box_layout(p, k, g->col[c->x].size, space, k->w,
			    fmaxf(space - m, 0), NULL, 0, 0);
			k->x = x;
			m = k->margin[TOP] + k->margin[BOTTOM];
		} else if (len_has_pct(s->height) && k->kind != BOX_THING)
			box_layout(p, k, g->col[c->x].size, space, k->w,
			    box_size_h(k, s->height, space), NULL, 0, 0);
		else if ((how == W_normal || how == W_stretch) &&
		    !len_is(s->height) && k->kind != BOX_THING &&
		    s->ratio == 0 && len_is(s->margin[TOP]) &&
		    len_is(s->margin[BOTTOM]))
			box_stretch(p, k, box_limit_h(k, space - m, -1));
		left = space - k->h - m;
		k->y = b->border[TOP] + b->padding[TOP] + g->row[c->y].at +
		    k->margin[TOP];
		if (!len_is(s->margin[TOP]))
			k->y += left > 0 ? len_is(s->margin[BOTTOM]) ? left :
			    left / 2 : 0;
		else if (how == W_center)
			k->y += left / 2;
		else if (how == W_end || how == W_flex_end || how ==
		    W_self_end)
			k->y += left;
		if (i == 0 && k->base_first >= 0)
			b->base = b->base_first = k->y + k->base_first;
	}
	if (b->node != NULL) {
		tracks_keep(p, g, b, false);
		tracks_keep(p, g, b, true);
	}
	grid_free(g);
	return r;
}
