/* SPDX-License-Identifier: 0BSD */
/* AV1: its headers, and which pictures are kept for later ones. What's in the
 * pictures is read in av1read.c. Written from the specification of its
 * bitstream and decoding process. */
#include "av1int.h"

#include <stdlib.h>

enum { O_SEQUENCE = 1, O_TIME, O_HEADER, O_TILES, O_META, O_PICTURE,
	O_HEADER_AGAIN };

static const int8_t changes_usual[FROM_ALL] = { 1, 0, 0, 0, -1, 0, -1, -1 };

/* ---- Bits without odds ---- */

struct bits {
	const uint8_t *p;
	size_t n, at;		/* at: in bits */
	bool bad;
};

static uint32_t
get(struct bits *b, int n)
{
	uint32_t v = 0;

	for (; n > 0; n--) {
		if (b->at >> 3 >= b->n) {
			b->bad = true;
			return 0;
		}
		v = v << 1 | (b->p[b->at >> 3] >> (7 - (b->at & 7)) & 1);
		b->at++;
	}
	return v;
}

static inline int
geti(struct bits *b, int n)
{
	return (int)get(b, n);
}

/* n bits and one for whether it's less than 0 */
static int
get_signed(struct bits *b, int n)
{
	int v = geti(b, n + 1);

	return v >= 1 << n ? v - (2 << n) : v;
}

/* One of n, which need not be a power of two */
static int
get_of(struct bits *b, int n)
{
	int w = high_bit((uint32_t)n) + 1, m = (1 << w) - n, v = geti(b, w - 1);

	return v < m ? v : (v << 1) - m + geti(b, 1);
}

static size_t
get_size(struct bits *b)
{
	uint64_t v = 0;
	int i;
	uint32_t c;

	for (i = 0; i < 8; i++) {
		c = get(b, 8);
		v |= (uint64_t)(c & 127) << (7 * i);
		if (c < 128)
			break;
	}
	if (v > UINT32_MAX)
		b->bad = true;
	return b->bad ? 0 : (size_t)v;
}

/* ---- The sequence ---- */

static void
colors_read(struct bits *b, struct sequence *q)
{
	bool deep = get(b, 1);

	q->depth = q->profile == 2 && deep ? (get(b, 1) ? 12 : 10) : deep ? 10 :
	    8;
	q->planes = q->profile != 1 && get(b, 1) ? 1 : 3;
	q->colors = q->curve = q->matrix = 2;
	if (get(b, 1)) {
		q->colors = (uint8_t)get(b, 8);
		q->curve = (uint8_t)get(b, 8);
		q->matrix = (uint8_t)get(b, 8);
	}
	q->sx = q->sy = q->planes == 1;
	if (q->planes == 1) {
		q->full = get(b, 1);
		return;
	}
	if (q->colors == 1 && q->curve == 13 && q->matrix == 0)
		q->full = true;
	else {
		q->full = get(b, 1);
		if (q->profile == 0)
			q->sx = q->sy = 1;
		else if (q->profile == 2 && q->depth == 12) {
			q->sx = (uint8_t)get(b, 1);
			q->sy = q->sx && get(b, 1);
		} else if (q->profile == 2)
			q->sx = 1;
		if (q->sx && q->sy)
			get(b, 2);
	}
	q->separate_uv = get(b, 1);
}

static bool
sequence_read(struct bits *b, struct sequence *q)
{
	int i, n = 0;

	memset(q, 0, sizeof(*q));
	q->profile = (uint8_t)get(b, 3);
	q->still = get(b, 1);
	q->short_header = get(b, 1);
	q->points_n = 1;
	q->screen = q->whole = 2;
	if (q->short_header)
		get(b, 5);
	else {
		bool wait;

		if (get(b, 1)) {
			get(b, 32);
			get(b, 32);
			q->equal_times = get(b, 1);
			if (q->equal_times) {
				while (!b->bad && !get(b, 1))
					n++;
				get(b, min(n, 32));
			}
			q->model = get(b, 1);
			if (q->model) {
				q->delay_bits = geti(b, 5) + 1;
				get(b, 32);
				q->removal_bits = geti(b, 5) + 1;
				q->time_bits = geti(b, 5) + 1;
			}
		}
		wait = get(b, 1);
		q->points_n = geti(b, 5) + 1;
		for (i = 0; i < q->points_n; i++) {
			q->points[i].layers = geti(b, 12);
			if (get(b, 5) > 7)
				get(b, 1);
			if (q->model && get(b, 1)) {
				q->points[i].model = true;
				get(b, q->delay_bits);
				get(b, q->delay_bits);
				get(b, 1);
			}
			if (wait && get(b, 1))
				get(b, 4);
		}
	}
	q->w_bits = geti(b, 4) + 1;
	q->h_bits = geti(b, 4) + 1;
	q->w = geti(b, q->w_bits) + 1;
	q->h = geti(b, q->h_bits) + 1;
	q->ids = !q->short_header && get(b, 1);
	if (q->ids) {
		q->id_bits = geti(b, 4) + 2;
		q->id_more = geti(b, 3) + 1;
	}
	q->big = get(b, 1);
	q->filters = get(b, 1);
	q->edges = get(b, 1);
	if (!q->short_header) {
		q->mixed = get(b, 1);
		q->masked = get(b, 1);
		q->warped = get(b, 1);
		q->two_filters = get(b, 1);
		q->order = get(b, 1);
		if (q->order) {
			q->distance = get(b, 1);
			q->past = get(b, 1);
		}
		if (!get(b, 1))
			q->screen = (uint8_t)get(b, 1);
		if (q->screen > 0 && !get(b, 1))
			q->whole = (uint8_t)get(b, 1);
		if (q->order)
			q->order_bits = geti(b, 3) + 1;
	}
	q->stretched = get(b, 1);
	q->cdef = get(b, 1);
	q->restored = get(b, 1);
	colors_read(b, q);
	q->grain = get(b, 1);
	return !b->bad && q->profile <= 2 && q->w <= FILM_SIDE && q->h <=
	    FILM_SIDE;
}

/* ---- Room for pictures ---- */

static void
shot_end(struct shot *s)
{
	free(s->mem);
	free(s->past);
	free(s->segments);
	free(s->odds);
	free(s->coef_odds);
	free(s);
}

static void
shot_drop(struct av1 *v, struct shot **at)
{
	struct shot *s = *at;

	*at = NULL;
	if (s == NULL || --s->uses > 0)
		return;
	if (v->spare_n >= 2) {
		shot_end(s);
		return;
	}
	s->next = v->spare;
	v->spare = s;
	v->spare_n++;
}

/* Blocks are made whole beyond the right and the bottom side, and a few more
 * samples are touched all around. */
enum { BESIDE = 16, BEYOND = 48, ABOVE = 3 };

static bool
planes_make(struct shot *s, size_t *had)
{
	size_t at[3], room = 0;
	int i;

	for (i = 0; i < s->planes; i++) {
		int sx = i > 0 && s->sx, sy = i > 0 && s->sy;
		size_t w = (size_t)((max(s->cols * 4, s->wide) + 127) & ~127) >>
		    sx;
		size_t h = (size_t)((s->rows * 4 + 127) & ~127) >> sy;
		size_t stride = (w + BESIDE + BEYOND + 31) & ~(size_t)31;

		s->s[i] = (ptrdiff_t)stride;
		at[i] = room + ABOVE * stride + BESIDE;
		room += stride * (h + 2 * ABOVE);
	}
	room += 64;
	if (*had != room) {
		free(s->mem);
		*had = 0;
		/* What a broken film leaves out is black. */
		if ((s->mem = calloc(room, sizeof(pix))) == NULL)
			return false;
		*had = room;
	}
	for (i = 0; i < 3; i++)
		s->p[i] = i < s->planes ? s->mem + at[i] : NULL;
	return true;
}

static struct shot *
shot_new(struct av1 *v, int w, int h, int wide)
{
	const struct sequence *q = &v->q;
	struct shot *s = v->spare;
	size_t cells, coefs, n = av1_odds_size(&coefs);

	if (s != NULL) {
		v->spare = s->next;
		v->spare_n--;
	} else {
		s = xcalloc(1, sizeof(*s));
		s->odds = xmalloc(n);
		s->coef_odds = xmalloc(coefs);
	}
	s->next = NULL;
	s->uses = 1;
	s->w = w;
	s->h = h;
	s->wide = wide;
	s->cols = 2 * ((w + 7) >> 3);
	s->rows = 2 * ((h + 7) >> 3);
	s->sx = q->sx;
	s->sy = q->sy;
	s->depth = q->depth;
	s->planes = q->planes;
	s->space = q->planes == 1 ? 0 : q->matrix == 0 ? 3 : q->matrix == 1 ?
	    1 : q->matrix == 9 || q->matrix == 10 ? 2 : 0;
	s->full = q->full;
	cells = (size_t)s->cols * (size_t)s->rows;
	if (s->cells != cells) {
		free(s->past);
		free(s->segments);
		s->past = xcalloc(cells / 4, sizeof(*s->past));
		s->segments = xcalloc(cells, 1);
		s->cells = cells;
	}
	if (!planes_make(s, &s->room)) {
		shot_end(s);
		return NULL;
	}
	return s;
}

/* What's known of each 4 times 4 pixels while a picture is read */
static void
cells_make(struct av1 *v)
{
	const struct shot *now = v->now;
	size_t n = now->cells;
	int i;

	if (v->cells != n) {
		free(v->parts);
		free(v->at);
		free(v->tx[0]);
		free(v->tx[1]);
		free(v->field);
		free(v->cdef);
		v->parts = xcalloc(n, sizeof(*v->parts));
		v->at = xmalloc(n * sizeof(struct part *));
		v->tx[0] = xmalloc(n);
		v->tx[1] = xmalloc(n);
		v->field = xmalloc(n / 4 * sizeof(*v->field));
		v->cdef = xmalloc(((size_t)now->cols + 15) / 16 *
		    (((size_t)now->rows + 15) / 16));
		v->cells = n;
		v->cols = 0;
	}
	if (v->cols != now->cols) {
		for (i = 0; i < CREW_MOST; i++) {
			here_free(v->here[i]);
			v->here[i] = NULL;
		}
		v->cols = now->cols;
	}
	memset(v->at, 0, n * sizeof(struct part *));
	memset(v->tx[0], 0, n);
	memset(v->tx[1], 0, n);
	memset(v->cdef, -1, ((size_t)now->cols + 15) / 16 *
	    (((size_t)now->rows + 15) / 16));
}

/* ---- A picture's header ---- */

/* When the picture in that place is shown */
static int
time_of(const struct av1 *v, int i)
{
	return v->old[i] == NULL ? 0 : v->old[i]->hint;
}

/* The last one before (or the first one after) this, of those that aren't
 * taken */
static int
pick(const struct av1 *v, unsigned taken, bool after, bool last)
{
	int i, t, best = -1, best_t = 0;

	for (i = 0; i < 8; i++) {
		t = time_from(v, time_of(v, i), v->f.order);
		if (taken >> i & 1 || after != (t >= 0))
			continue;
		if (best < 0 || (last ? t >= best_t : t < best_t)) {
			best = i;
			best_t = t;
		}
	}
	return best;
}

static void
from_guess(struct av1 *v, int last, int golden)
{
	static const uint8_t rest[5] = { LAST2, LAST3, BACK, ALT2, ALT };
	unsigned taken = 1u << last | 1u << golden;
	int at[FROM_ALL], i, k, t, best = 0;

	for (i = 0; i < FROM_ALL; i++)
		at[i] = -1;
	at[LAST] = last;
	at[GOLDEN] = golden;
	for (i = 0; i < 3; i++) {
		k = pick(v, taken, true, i == 0);
		if (k >= 0) {
			at[i == 0 ? ALT : i == 1 ? BACK : ALT2] = k;
			taken |= 1u << k;
		}
	}
	for (i = 0; i < 5; i++)
		if (at[rest[i]] < 0 && (k = pick(v, taken, false, true)) >= 0) {
			at[rest[i]] = k;
			taken |= 1u << k;
		}
	t = time_from(v, time_of(v, 0), v->f.order);
	for (i = 1; i < 8; i++) {
		k = time_from(v, time_of(v, i), v->f.order);
		if (k < t) {
			t = k;
			best = i;
		}
	}
	for (i = LAST; i < FROM_ALL; i++)
		v->f.from[i - LAST] = (uint8_t)(at[i] < 0 ? best : at[i]);
}

struct size {
	int w, h, wide;
};

static void
stretch_read(struct av1 *v, struct bits *b, struct size *s)
{
	v->f.denom = 8;
	if (v->q.stretched && get(b, 1))
		v->f.denom = geti(b, 3) + 9;
	s->wide = s->w;
	s->w = (s->wide * 8 + v->f.denom / 2) / v->f.denom;
}

static void
size_read(struct av1 *v, struct bits *b, bool other, struct size *s)
{
	s->w = v->q.w;
	s->h = v->q.h;
	if (other) {
		s->w = geti(b, v->q.w_bits) + 1;
		s->h = geti(b, v->q.h_bits) + 1;
	}
	stretch_read(v, b, s);
	/* How large it should be shown: nobody does that. */
	if (get(b, 1))
		get(b, 32);
}

/* How often n has to be doubled to be as much as v */
static int
doublings(int n, int v)
{
	int k = 0;

	while (n << k < v)
		k++;
	return k;
}

static void
tiles_read(struct picture *f, struct bits *b, const struct shot *now, bool big)
{
	int shift = big ? 5 : 4, cols = (now->cols + (1 << shift) - 1) >> shift;
	int rows = (now->rows + (1 << shift) - 1) >> shift, i, at, n;
	int widest = 4096 >> (shift + 2), area = (4096 * 2304) >> (2 * shift +
	    4);
	int least = doublings(widest, cols);
	int least_all = max(least, doublings(area, rows * cols));
	int most = doublings(1, min(cols, 64));

	if (get(b, 1)) {
		for (f->cols_bits = least; f->cols_bits < most && get(b, 1);)
			f->cols_bits++;
		n = (cols + (1 << f->cols_bits) - 1) >> f->cols_bits;
		for (i = 0, at = 0; at < cols && i < 64; at += n)
			f->col_at[i++] = at << shift;
		f->cols_n = i;
		most = doublings(1, min(rows, 64));
		for (f->rows_bits = max(least_all - f->cols_bits, 0);
		    f->rows_bits < most && get(b, 1);)
			f->rows_bits++;
		n = (rows + (1 << f->rows_bits) - 1) >> f->rows_bits;
		for (i = 0, at = 0; at < rows && i < 64; at += n)
			f->row_at[i++] = at << shift;
		f->rows_n = i;
	} else {
		int wide = 0, high;

		for (i = 0, at = 0; at < cols && i < 64; at += n) {
			f->col_at[i++] = at << shift;
			n = get_of(b, min(cols - at, widest)) + 1;
			wide = max(wide, n);
		}
		if (at < cols)
			b->bad = true;
		f->cols_n = i;
		f->cols_bits = doublings(1, i);
		area = rows * cols;
		if (least_all > 0)
			area >>= least_all + 1;
		high = max(area / wide, 1);
		for (i = 0, at = 0; at < rows && i < 64; at += n) {
			f->row_at[i++] = at << shift;
			n = get_of(b, min(rows - at, high)) + 1;
		}
		if (at < rows)
			b->bad = true;
		f->rows_n = i;
		f->rows_bits = doublings(1, i);
	}
	f->col_at[f->cols_n] = now->cols;
	f->row_at[f->rows_n] = now->rows;
	f->odds_tile = 0;
	if (f->cols_bits + f->rows_bits > 0) {
		f->odds_tile = geti(b, f->cols_bits + f->rows_bits);
		f->size_bytes = geti(b, 2) + 1;
	}
}

static int
quant_change(struct bits *b)
{
	return get(b, 1) ? get_signed(b, 6) : 0;
}

static void
quants_read(struct picture *f, struct bits *b, const struct sequence *q)
{
	bool apart_;

	f->quant = geti(b, 8);
	f->quants[0][0] = quant_change(b);
	if (q->planes > 1) {
		apart_ = q->separate_uv && get(b, 1);
		f->quants[1][0] = quant_change(b);
		f->quants[1][1] = quant_change(b);
		f->quants[2][0] = apart_ ? quant_change(b) : f->quants[1][0];
		f->quants[2][1] = apart_ ? quant_change(b) : f->quants[1][1];
	}
	f->weighted = get(b, 1);
	if (f->weighted) {
		f->weights[0] = (uint8_t)get(b, 4);
		f->weights[1] = (uint8_t)get(b, 4);
		f->weights[2] = q->separate_uv ? (uint8_t)get(b, 4) :
		    f->weights[1];
	}
}

static void
segments_read(struct picture *f, struct bits *b, struct shot *now)
{
	static const uint8_t bits[8] = { 8, 6, 6, 6, 6, 3, 0, 0 };
	static const uint8_t most[8] = { 255, 63, 63, 63, 63, 7, 0, 0 };
	bool renew = true;
	int i, j;

	f->segmented = get(b, 1);
	if (f->segmented) {
		f->seg_renew = true;
		if (f->primary != 7) {
			f->seg_renew = get(b, 1);
			f->seg_past = f->seg_renew && get(b, 1);
			renew = get(b, 1);
		}
	}
	if (renew) {
		memset(now->has, 0, sizeof(now->has));
		memset(now->what, 0, sizeof(now->what));
	}
	if (f->segmented && renew)
		for (i = 0; i < 8; i++)
			for (j = 0; j < 8; j++) {
				int v;

				if (!get(b, 1))
					continue;
				now->has[i] |= (uint8_t)(1 << j);
				v = j < S_FROM ? get_signed(b, bits[j]) :
				    geti(b, bits[j]);
				now->what[i][j] = (int16_t)clip(v, j < S_FROM ?
				    -most[j] : 0, most[j]);
			}
	for (i = 0; i < 8; i++)
		if (now->has[i]) {
			f->seg_last = (uint8_t)i;
			f->seg_first |= now->has[i] >> S_FROM != 0;
		}
}

static void
smoothing_read(struct picture *f, struct bits *b, struct shot *now)
{
	int i;

	if (f->lossless || f->copies) {
		memcpy(now->from_change, changes_usual, sizeof(changes_usual));
		memset(now->way_change, 0, sizeof(now->way_change));
		return;
	}
	f->level[0] = (uint8_t)get(b, 6);
	f->level[1] = (uint8_t)get(b, 6);
	if (now->planes > 1 && (f->level[0] || f->level[1])) {
		f->level[2] = (uint8_t)get(b, 6);
		f->level[3] = (uint8_t)get(b, 6);
	}
	f->sharp = (uint8_t)get(b, 3);
	f->level_by = get(b, 1);
	if (f->level_by && get(b, 1)) {
		for (i = 0; i < FROM_ALL; i++)
			if (get(b, 1))
				now->from_change[i] = (int8_t)get_signed(b, 6);
		for (i = 0; i < 2; i++)
			if (get(b, 1))
				now->way_change[i] = (int8_t)get_signed(b, 6);
	}
}

static void
rings_read(struct picture *f, struct bits *b, const struct sequence *q)
{
	int i, k;

	f->cdef_damp = 3;
	if (f->lossless || f->copies || !q->cdef)
		return;
	f->cdef_damp = (uint8_t)(get(b, 2) + 3);
	f->cdef_bits = (uint8_t)get(b, 2);
	for (i = 0; i < 1 << f->cdef_bits; i++)
		for (k = 0; k < (q->planes > 1 ? 2 : 1); k++) {
			f->cdef[k][i][0] = (uint8_t)get(b, 4);
			f->cdef[k][i][1] = (uint8_t)get(b, 2);
			f->cdef[k][i][1] += f->cdef[k][i][1] == 3;
		}
}

static void
restoring_read(struct av1 *v, struct bits *b)
{
	static const uint8_t kinds[4] = { R_NONE, R_EITHER, R_WIENER,
	    R_GUIDED };
	struct picture *f = &v->f;
	const struct shot *now = v->now;
	bool colors = false;
	int i, shift;
	size_t n;

	if (f->all_lossless || f->copies || !v->q.restored)
		return;
	for (i = 0; i < v->q.planes; i++) {
		f->restore[i] = kinds[get(b, 2)];
		f->restored |= f->restore[i] != R_NONE;
		colors |= i > 0 && f->restore[i] != R_NONE;
	}
	if (!f->restored)
		return;
	shift = geti(b, 1);
	if (v->q.big)
		shift++;
	else if (shift)
		shift += geti(b, 1);
	f->unit[0] = 64 << shift;
	f->unit[1] = f->unit[2] = f->unit[0] >> (v->q.sx && v->q.sy && colors &&
	    get(b, 1));
	for (i = 0; i < v->q.planes; i++) {
		int sx = i > 0 && v->q.sx, sy = i > 0 && v->q.sy, half =
		    f->unit[i] / 2;

		v->units_w[i] = max((((now->wide + sx) >> sx) + half) /
		    f->unit[i], 1);
		v->units_h[i] = max((((now->h + sy) >> sy) + half) / f->unit[i],
		    1);
		n = (size_t)v->units_w[i] * (size_t)v->units_h[i];
		if (n > v->units_room[i]) {
			free(v->units[i]);
			v->units[i] = xmalloc(n * sizeof(*v->units[i]));
			v->units_room[i] = n;
		}
		memset(v->units[i], 0, n * sizeof(*v->units[i]));
	}
}

/* Blocks that need not say anything: made from the pictures right before and
 * after this, or the two before */
static void
skip_ways_read(struct av1 *v, struct bits *b)
{
	struct picture *f = &v->f;
	int before = -1, after = -1, second = -1, i, t, times[7];
	int before_t = 0, after_t = 0, second_t = 0;

	if (f->still || !f->two || !v->q.order)
		return;
	for (i = 0; i < 7; i++) {
		times[i] = time_of(v, f->from[i]);
		t = time_from(v, times[i], f->order);
		if (t < 0 && (before < 0 || time_from(v, times[i], before_t) >
		    0)) {
			before = i;
			before_t = times[i];
		} else if (t > 0 && (after < 0 || time_from(v, times[i],
		    after_t) < 0)) {
			after = i;
			after_t = times[i];
		}
	}
	if (before < 0)
		return;
	if (after < 0) {
		for (i = 0; i < 7; i++)
			if (time_from(v, times[i], before_t) < 0 && (second < 0
			    || time_from(v, times[i], second_t) > 0)) {
				second = i;
				second_t = times[i];
			}
		if (second < 0)
			return;
		after = second;
	}
	f->skip_from[0] = (int8_t)(LAST + min(before, after));
	f->skip_from[1] = (int8_t)(LAST + max(before, after));
	f->skip_ok = get(b, 1);
}

static int
nearer(int r, int v)
{
	return v > 2 * r ? v : v & 1 ? r - ((v + 1) >> 1) : r + (v >> 1);
}

/* One of most, mostly near r */
static int
get_near(struct bits *b, int most, int r)
{
	int i = 0, at = 0, bits, v;

	for (;;) {
		bits = i ? 2 + i : 3;
		if (most <= at + 3 * (1 << bits)) {
			v = get_of(b, most - at) + at;
			break;
		}
		if (!get(b, 1)) {
			v = geti(b, bits) + at;
			break;
		}
		i++;
		at += 1 << bits;
	}
	return 2 * r <= most ? nearer(r, v) : most - 1 - nearer(most - 1 - r,
	    v);
}

static void
global_part(struct bits *b, struct warp *w, const struct warp *was, int i,
    bool fine)
{
	int all = 12, part = 15, less, one, r, most;

	if (i < 2) {
		part = 6;
		if (w->kind == G_MOVE) {
			all = 9 - !fine;
			part = 3 - !fine;
		}
	}
	less = 16 - part;
	one = i % 3 == 2;
	most = 1 << all;
	r = (was->by[i] >> less) - (one << part);
	w->by[i] = (get_near(b, 2 * most + 1, clip(r, -most, most) + most) -
	    most) * (1 << less) + (one << 16);
}

static void
globals_usual(struct warp *w)
{
	int i;

	memset(w, 0, FROM_ALL * sizeof(*w));
	for (i = 0; i < FROM_ALL; i++) {
		w[i].by[2] = w[i].by[5] = 1 << 16;
		w[i].ok = true;
	}
}

static void
globals_read(struct av1 *v, struct bits *b)
{
	struct warp usual[FROM_ALL], *w;
	const struct warp *was = usual;
	bool fine = v->f.fine;
	int i;

	globals_usual(v->now->global);
	globals_usual(usual);
	if (v->f.still)
		return;
	if (v->f.primary != 7)
		was = v->old[v->f.from[v->f.primary]]->global;
	for (i = LAST; i < FROM_ALL; i++) {
		w = &v->now->global[i];
		if (!get(b, 1))
			continue;
		w->kind = get(b, 1) ? G_TURN : get(b, 1) ? G_MOVE : G_ALL;
		if (w->kind != G_MOVE) {
			global_part(b, w, was + i, 2, fine);
			global_part(b, w, was + i, 3, fine);
			if (w->kind == G_ALL) {
				global_part(b, w, was + i, 4, fine);
				global_part(b, w, was + i, 5, fine);
			} else {
				w->by[4] = -w->by[3];
				w->by[5] = w->by[2];
			}
		}
		global_part(b, w, was + i, 0, fine);
		global_part(b, w, was + i, 1, fine);
		w->ok = warp_slopes(w);
	}
}

static void
grain_read(struct av1 *v, struct bits *b)
{
	struct grain *g = &v->now->grain;
	const struct sequence *q = &v->q;
	int i, k, n;

	memset(g, 0, sizeof(*g));
	if (!q->grain || (!v->f.shown && !v->f.shown_later) || !get(b, 1))
		return;
	g->on = true;
	g->seed = (uint16_t)get(b, 16);
	if (v->f.kind == F_MOVES && !get(b, 1)) {
		uint16_t seed = g->seed;

		i = geti(b, 3);
		if (v->old[i] == NULL) {
			b->bad = true;
			return;
		}
		*g = v->old[i]->grain;
		g->seed = seed;
		return;
	}
	for (i = 0; i < q->planes; i++) {
		if (i == 1) {
			g->from_luma = get(b, 1);
			if (g->from_luma || (q->sx && q->sy && g->n[0] == 0))
				break;
		}
		g->n[i] = (uint8_t)get(b, 4);
		if (g->n[i] > (i ? 10 : 14)) {
			b->bad = true;
			g->n[i] = 0;
		}
		for (k = 0; k < g->n[i]; k++) {
			g->at[i][k] = (uint8_t)get(b, 8);
			g->much[i][k] = (uint8_t)get(b, 8);
			if (k > 0 && g->at[i][k] <= g->at[i][k - 1])
				b->bad = true;
		}
	}
	g->shift = (uint8_t)(get(b, 2) + 8);
	g->lag = (uint8_t)get(b, 2);
	n = 2 * g->lag * (g->lag + 1);
	for (i = 0; i < 3; i++)
		if (g->n[i] || (i > 0 && g->from_luma))
			for (k = 0; k < n + (i > 0 && g->n[0]); k++)
				g->coefs[i][k] = (int8_t)(geti(b, 8) - 128);
	g->coef_shift = (uint8_t)(get(b, 2) + 6);
	g->scale_shift = (uint8_t)get(b, 2);
	for (i = 1; i < 3; i++)
		if (g->n[i]) {
			g->mult[i] = geti(b, 8) - 128;
			g->luma_mult[i] = geti(b, 8) - 128;
			g->offset[i] = geti(b, 9) - 256;
		}
	g->overlap = get(b, 1);
	g->limit = get(b, 1);
}

/* Is what it's made from there, and not of another kind? */
static bool
from_good(const struct av1 *v, const struct size *z)
{
	int i;

	for (i = 0; i < 7; i++) {
		const struct shot *s = v->old[v->f.from[i]];

		if (s == NULL || s->depth != v->q.depth || s->planes !=
		    v->q.planes || s->sx != v->q.sx || s->sy != v->q.sy || 2 *
		    z->w < s->wide || 2 * z->h < s->h || z->w > 16 * s->wide ||
		    z->h > 16 * s->h)
			return false;
	}
	return true;
}

/* False: it can't be read. */
static bool
picture_read(struct av1 *v, struct bits *b)
{
	const struct sequence *q = &v->q;
	struct picture *f = &v->f;
	struct shot *now, *was = NULL;
	struct size z = { 0, 0, 0 };
	size_t coefs, n = av1_odds_size(&coefs);
	bool other, old_hints = false;
	int i, id_bits = q->id_bits + q->id_more, hints[FROM_ALL] = { 0 };

	memset(f, 0, sizeof(*f));
	shot_drop(v, &v->now);
	f->shown = f->still = true;
	f->kind = F_KEY;
	if (!q->short_header) {
		if (get(b, 1)) {
			/* One that's there already */
			i = geti(b, 3);
			if (b->bad || v->old[i] == NULL)
				return false;
			v->now = v->old[i];
			v->now->uses++;
			f->again = true;
			if (v->now->kind == F_KEY)
				f->renew = 0xff;
			return true;
		}
		f->kind = (uint8_t)get(b, 2);
		f->still = f->kind == F_KEY || f->kind == F_STILL;
		f->shown = get(b, 1);
		if (f->shown && q->model && !q->equal_times)
			get(b, q->time_bits);
		f->shown_later = f->shown ? f->kind != F_KEY : get(b, 1);
		f->resilient = f->kind == F_SWITCH || (f->kind == F_KEY &&
		    f->shown) || get(b, 1);
	}
	f->fixed_odds = get(b, 1);
	f->screen = q->screen == 2 ? get(b, 1) : q->screen;
	if (f->screen)
		f->whole = q->whole == 2 ? get(b, 1) : q->whole;
	f->whole |= f->still;
	if (q->ids)
		get(b, id_bits);
	other = f->kind == F_SWITCH || (!q->short_header && get(b, 1));
	f->order = geti(b, q->order_bits);
	f->primary = f->still || f->resilient ? 7 : (uint8_t)get(b, 3);
	if (q->model && get(b, 1))
		for (i = 0; i < q->points_n; i++) {
			int l = q->points[i].layers;

			if (q->points[i].model && (l == 0 || (l >> v->layer[0] &
			    1 && l >> (v->layer[1] + 8) & 1)))
				get(b, q->removal_bits);
		}
	f->renew = f->kind == F_SWITCH || (f->kind == F_KEY && f->shown) ?
	    0xff : (uint8_t)get(b, 8);
	if ((!f->still || f->renew != 0xff) && f->resilient && q->order)
		for (i = 0; i < 8; i++)
			if (geti(b, q->order_bits) != time_of(v, i) &&
			    v->old[i] != NULL)
				shot_drop(v, &v->old[i]);
	if (f->still) {
		size_read(v, b, other, &z);
		f->copies = f->screen && z.w == z.wide && get(b, 1);
	} else {
		bool few = q->order && get(b, 1);

		if (few) {
			int last = geti(b, 3);

			from_guess(v, last, geti(b, 3));
		}
		for (i = 0; i < 7; i++) {
			if (!few)
				f->from[i] = (uint8_t)get(b, 3);
			if (q->ids)
				get(b, q->id_bits);
		}
		for (i = 0; i < 7 && other && !f->resilient; i++)
			if (get(b, 1)) {
				const struct shot *s = v->old[f->from[i]];

				if (s == NULL)
					return false;
				z.w = s->wide;
				z.h = s->h;
				stretch_read(v, b, &z);
				break;
			}
		if (z.w == 0)
			size_read(v, b, other, &z);
		if (b->bad || !from_good(v, &z))
			return false;
		f->fine = !f->whole && get(b, 1);
		f->smooth = get(b, 1) ? SMOOTH_ANY : (uint8_t)get(b, 2);
		f->switchable = get(b, 1);
		f->use_past = !f->resilient && q->past && get(b, 1);
		for (i = LAST; i < FROM_ALL; i++) {
			hints[i] = time_of(v, f->from[i - 1]);
			f->backward[i] = time_from(v, hints[i], f->order) > 0;
		}
		old_hints = true;
	}
	f->keep_odds = !q->short_header && !f->fixed_odds && !get(b, 1);
	if (b->bad || z.w > FILM_SIDE || z.h > FILM_SIDE || z.wide > FILM_SIDE)
		return false;
	if (f->primary != 7)
		was = v->old[f->from[f->primary]];
	if ((now = v->now = shot_new(v, z.w, z.h, z.wide)) == NULL)
		return false;
	now->kind = f->kind;
	now->shown_later = f->shown_later;
	now->hint = f->order;
	if (old_hints || (f->kind == F_KEY && f->shown))
		memcpy(v->hints, hints, sizeof(hints));
	memcpy(now->hints, v->hints, sizeof(hints));
	cells_make(v);
	/* For a small one they'd be slower. */
	if (!v->has_crew && now->cells > 20000) {
		v->crew = crew_new();
		v->has_crew = true;
	}
	if (was == NULL) {
		av1_odds_usual(now);
		memcpy(now->from_change, changes_usual, sizeof(changes_usual));
		memset(now->way_change, 0, sizeof(now->way_change));
		memset(now->has, 0, sizeof(now->has));
		memset(now->what, 0, sizeof(now->what));
	} else {
		memcpy(now->odds, was->odds, n);
		memcpy(now->coef_odds, was->coef_odds, coefs);
		memcpy(now->from_change, was->from_change,
		    sizeof(now->from_change));
		memcpy(now->way_change, was->way_change,
		    sizeof(now->way_change));
		memcpy(now->has, was->has, sizeof(now->has));
		memcpy(now->what, was->what, sizeof(now->what));
	}
	if (f->use_past)
		past_moves(v);
	tiles_read(f, b, now, q->big);
	quants_read(f, b, q);
	segments_read(f, b, now);
	f->quant_change = f->quant > 0 && get(b, 1);
	if (f->quant_change) {
		f->quant_shift = (uint8_t)get(b, 2);
		f->level_change = !f->copies && get(b, 1);
		if (f->level_change) {
			f->level_shift = (uint8_t)get(b, 2);
			f->level_many = get(b, 1);
		}
	}
	if (was == NULL)
		av1_coef_odds_usual(now, f->quant);
	av1_odds_again(now);
	v->segments = was != NULL && f->segmented && was->cols == now->cols &&
	    was->rows == now->rows ? was->segments : NULL;
	f->lossless = true;
	for (i = 0; i < 8; i++) {
		f->seg_lossless[i] = quant_for(v, i, f->quant) == 0 &&
		    !f->quants[0][0] && !f->quants[1][0] && !f->quants[1][1] &&
		    !f->quants[2][0] && !f->quants[2][1];
		f->lossless &= f->seg_lossless[i];
	}
	if (f->lossless && f->quant_change)
		return false;
	f->all_lossless = f->lossless && z.w == z.wide;
	smoothing_read(f, b, now);
	rings_read(f, b, q);
	restoring_read(v, b);
	f->tx_any = !f->lossless && get(b, 1);
	f->two = !f->still && get(b, 1);
	skip_ways_read(v, b);
	f->warped = !f->still && !f->resilient && q->warped && get(b, 1);
	f->tx_few = get(b, 1);
	globals_read(v, b);
	grain_read(v, b);
	v->tile = 0;
	return !b->bad;
}

/* ---- What's in it ---- */

static bool
show(struct av1 *v, struct frame *out)
{
	const struct shot *s = v->now;
	struct shot *o = &v->out;
	int i;

	if (s->grain.on) {
		o->cols = s->cols;
		o->rows = s->rows;
		o->wide = s->wide;
		o->sx = s->sx;
		o->sy = s->sy;
		o->planes = s->planes;
		if (!planes_make(o, &v->out_room))
			return false;
		grain_add(v, s, o);
	} else {
		if (v->shown != s) {
			shot_drop(v, &v->shown);
			v->shown = v->now;
			v->shown->uses++;
		}
		o = v->shown;
	}
	*out = (struct frame){ .w = s->wide, .h = s->h, .sx = s->sx, .sy =
	    s->sy, .bits = s->depth, .space = s->space, .full = s->full };
	for (i = 0; i < 3; i++)
		out->deep[i] = o->p[i];
	out->ys = (int)o->s[0];
	out->uvs = (int)o->s[1];
	return true;
}

static void
keep(struct av1 *v)
{
	int i;

	for (i = 0; i < 8; i++)
		if (v->f.renew >> i & 1 && v->old[i] != v->now) {
			shot_drop(v, &v->old[i]);
			v->old[i] = v->now;
			v->now->uses++;
		}
}

static void
picture_end(struct av1 *v)
{
	struct shot *now = v->now;
	struct odds *o = now->odds;
	struct coef_odds *co = now->coef_odds;

	if (v->f.keep_odds) {
		now->odds = v->odds;
		now->coef_odds = v->coef_odds;
		v->odds = o;
		v->coef_odds = co;
	}
	av1_after(v);
	moves_keep(v);
	if (v->f.segmented && !v->f.seg_renew) {
		if (v->segments != NULL)
			memcpy(now->segments, v->segments, now->cells);
		else
			memset(now->segments, 0, now->cells);
	}
	v->segments = NULL;
	keep(v);
}

struct tiles {
	struct av1 *v;
	const uint8_t *at[65];
	int first;
	size_t n[64];
	bool bad[64];
};

static void
tile_do(void *arg, int i, int who)
{
	struct tiles *t = arg;
	struct av1 *v = t->v;
	struct shot after = { .odds = v->odds, .coef_odds = v->coef_odds };
	int k = t->first + i;

	if (v->here[who] == NULL)
		v->here[who] = here_new(v, (size_t)v->cols + 64);
	t->bad[i] = !tile_read(v->here[who], k / v->f.cols_n, k % v->f.cols_n,
	    t->at[i], t->n[i]);
	if (k == v->f.odds_tile && v->f.keep_odds)
		tile_odds(v->here[who], &after);
}

/* True if that was the last of them */
static bool
tiles(struct av1 *v, struct bits *b)
{
	struct picture *f = &v->f;
	int n = f->cols_n * f->rows_n, first = 0, last = n - 1, i, k, m;
	struct tiles t = { .v = v };
	const uint8_t *p, *end = b->p + b->n;
	size_t size;

	if (n > 1 && get(b, 1)) {
		first = geti(b, f->cols_bits + f->rows_bits);
		last = geti(b, f->cols_bits + f->rows_bits);
	}
	p = b->p + ((b->at + 7) >> 3);
	if (b->bad || first != v->tile || last < first || last >= n) {
		v->has_f = false;
		return false;
	}
	for (i = first, m = 0; i <= last; i++) {
		size = (size_t)(end - p);
		if (i < last) {
			if (size < (size_t)f->size_bytes)
				break;
			for (k = 0, size = 1; k < f->size_bytes; k++)
				size += (size_t)*p++ << (8 * k);
			if (size > (size_t)(end - p))
				break;
		}
		t.at[m] = p;
		t.n[m++] = size;
		p += size;
		if (m == 64 || i == last) {
			t.first = i - m + 1;
			crew_do(v->crew, tile_do, &t, m);
			while (m > 0 && !t.bad[m - 1])
				m--;
			if (m > 0)
				break;
		}
	}
	v->tile = last + 1;
	if (i <= last) {
		v->has_f = false;
		return false;
	}
	return v->tile == n;
}

struct av1 *
av1_new(void)
{
	struct av1 *v = xcalloc(1, sizeof(*v));
	size_t coefs, n = av1_odds_size(&coefs);
	int i;

	for (i = 0; i < 256; i++)
		v->evens[i] = (uint16_t)(i == 0 ? 1 : i == 255 ? 256 : (i * 256
		    + i / 2) / (i + 1));
	v->odds = xmalloc(n);
	v->coef_odds = xmalloc(coefs);
	return v;
}

/* data has the OBUs of one moment. Several can only be shown if they're layers
 * of the same: the last one counts. */
bool
av1_read(struct av1 *v, const uint8_t *data, size_t n, struct frame *out)
{
	struct bits b = { .p = data, .n = n };
	bool any = false;

	v->has_f = false;
	while (b.at >> 3 < n && !b.bad) {
		int kind, layers[2] = { 0, 0 };
		bool more, sized, mine = true;
		size_t size;
		struct bits o;

		get(&b, 1);
		kind = geti(&b, 4);
		more = get(&b, 1);
		sized = get(&b, 1);
		get(&b, 1);
		if (more) {
			layers[0] = geti(&b, 3);
			layers[1] = geti(&b, 2);
			get(&b, 3);
		}
		size = sized ? get_size(&b) : n - (b.at >> 3);
		if (b.bad || size > n - (b.at >> 3))
			break;
		o = (struct bits){ .p = data + (b.at >> 3), .n = size };
		b.at += size * 8;
		if (more && v->has_q && v->q.points[0].layers != 0)
			mine = v->q.points[0].layers >> layers[0] & 1 &&
			    v->q.points[0].layers >> (layers[1] + 8) & 1;
		v->layer[0] = layers[0];
		v->layer[1] = layers[1];
		if (kind == O_SEQUENCE) {
			struct sequence q;

			if (!sequence_read(&o, &q))
				continue;
			v->q = q;
			v->has_q = true;
			v->has_f = false;
			continue;
		}
		if (!mine || !v->has_q)
			continue;
		if ((kind == O_HEADER || kind == O_HEADER_AGAIN || kind ==
		    O_PICTURE) && !v->has_f) {
			if (!picture_read(v, &o)) {
				shot_drop(v, &v->now);
				continue;
			}
			if (v->f.again) {
				keep(v);
				any |= show(v, out);
				continue;
			}
			v->has_f = true;
			o.at = (o.at + 7) & ~(size_t)7;
		}
		if ((kind == O_TILES || kind == O_PICTURE) && v->has_f &&
		    tiles(v, &o)) {
			picture_end(v);
			v->has_f = false;
			if (v->f.shown)
				any |= show(v, out);
		}
	}
	return any;
}

struct crew *
av1_crew(const struct av1 *v)
{
	return v->crew;
}

void
av1_free(struct av1 *v)
{
	struct shot *s;
	int i;

	if (v == NULL)
		return;
	for (i = 0; i < 8; i++)
		shot_drop(v, &v->old[i]);
	shot_drop(v, &v->now);
	shot_drop(v, &v->shown);
	while ((s = v->spare) != NULL) {
		v->spare = s->next;
		shot_end(s);
	}
	crew_free(v->crew);
	for (i = 0; i < CREW_MOST; i++)
		here_free(v->here[i]);
	for (i = 0; i < 3; i++)
		free(v->units[i]);
	free(v->parts);
	free(v->at);
	free(v->tx[0]);
	free(v->tx[1]);
	free(v->field);
	free(v->cdef);
	free(v->odds);
	free(v->coef_odds);
	free(v->second);
	free(v->out.mem);
	free(v);
}
