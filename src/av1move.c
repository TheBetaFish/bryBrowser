/* SPDX-License-Identifier: 0BSD */
/* AV1: guesses where a block comes from, out of the blocks around it and those
 * of earlier pictures. Sections 7.9, 7.10 and 7.19 of the specification. */
#include "av1int.h"

#include <stdlib.h>

/* ---- Moves of earlier pictures ---- */

static struct move
project(struct move m, int over, int of)
{
	static const int16_t div[32] = { 0, 16384, 8192, 5461, 4096, 3276, 2730,
	    2340, 2048, 1820, 1638, 1489, 1365, 1260, 1170, 1092, 1024, 963,
	    910, 862, 819, 780, 744, 712, 682, 655, 630, 606, 585, 564, 546,
	    528 };
	int by = clip(over, -31, 31) * div[min(of, 31)];

	return (struct move){ (int16_t)clip((int)rounded((int64_t)m.y * by,
	    14), -16383, 16383), (int16_t)clip((int)rounded((int64_t)m.x * by,
	    14), -16383, 16383) };
}

/* Where a move in 8 times 8 pixels goes, or -1 */
static int
lands(int at, int by, int sign, int n, int off)
{
	int base = at & ~7, to = by >= 0 ? by >> 6 : -(-by >> 6);

	to = at + sign * to;
	return to < 0 || to >= n || to < base - off || to >= base + 8 + off ?
	    -1 : to;
}

static bool
past_take(struct av1 *v, int from, int sign)
{
	const struct shot *s = v->old[v->f.from[from - 1]];
	int w = v->now->cols >> 1, h = v->now->rows >> 1, x, y, k;
	int here = time_from(v, v->now->hints[from], v->now->hint), apart[8];

	if (s->rows != v->now->rows || s->cols != v->now->cols || s->kind ==
	    F_STILL || s->kind == F_KEY || s->past == NULL)
		return false;
	for (k = LAST; k < FROM_ALL; k++) {
		apart[k] = time_from(v, v->now->hints[from], s->hints[k]);
		if (apart[k] > 31 || apart[k] < 0 || abs(here) > 31)
			apart[k] = 0;
	}
	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++) {
			const struct past *p = &s->past[y * w + x];
			struct past *to;
			struct move m;
			int tx, ty;

			if (p->from <= FROM_HERE || apart[p->from] == 0)
				continue;
			m = project(p->move, here * sign, apart[p->from]);
			ty = lands(y, m.y, sign, h, 0);
			tx = lands(x, m.x, sign, w, 8);
			if (tx < 0 || ty < 0)
				continue;
			to = &v->field[ty * w + tx];
			to->move = p->move;
			to->from = (int8_t)apart[p->from];
		}
	return true;
}

void
past_moves(struct av1 *v)
{
	const struct shot *now = v->now, *last = v->old[v->f.from[0]];
	int left = 1;

	memset(v->field, 0, now->cells / 4 * sizeof(*v->field));
	if (last->hints[ALT] != now->hints[GOLDEN])
		past_take(v, LAST, -1);
	if (time_from(v, now->hints[BACK], now->hint) > 0)
		left -= past_take(v, BACK, 1);
	if (time_from(v, now->hints[ALT2], now->hint) > 0)
		left -= past_take(v, ALT2, 1);
	if (time_from(v, now->hints[ALT], now->hint) > 0 && left >= 0)
		left -= past_take(v, ALT, 1);
	if (left >= 0)
		past_take(v, LAST2, -1);
}

/* For later pictures */
void
moves_keep(struct av1 *v)
{
	struct shot *now = v->now;
	bool good[FROM_ALL] = { false };
	int x, y, i;

	for (i = LAST; i < FROM_ALL; i++)
		good[i] = v->f.kind != F_KEY && v->f.kind != F_STILL &&
		    time_from(v, now->hints[i], now->hint) < 0;
	for (y = 0; y < now->rows >> 1; y++)
		for (x = 0; x < now->cols >> 1; x++) {
			const struct part *k = part_at(v, 2 * y + 1, 2 * x +
			    1);
			struct past *to = &now->past[y * (now->cols >> 1) + x];

			*to = (struct past){ { 0, 0 }, FROM_NONE };
			for (i = 0; k != NULL && i < 2; i++)
				if (k->from[i] > FROM_HERE && good[k->from[i]]
				    && abs(k->move[i].y) <= 4095 &&
				    abs(k->move[i].x) <= 4095)
					*to = (struct past){ k->move[i],
					    k->from[i] };
		}
}

/* ---- Candidates ---- */

static inline bool
equal(struct move a, struct move b)
{
	return a.x == b.x && a.y == b.y;
}

static inline int16_t
coarse(const struct av1 *v, int m)
{
	int a;

	if (v->f.fine)
		return (int16_t)m;
	if (v->f.whole) {
		a = (abs(m) + 3) >> 3 << 3;
		return (int16_t)(m > 0 ? a : -a);
	}
	return (int16_t)(m & 1 ? m > 0 ? m - 1 : m + 1 : m);
}

static struct move
coarser(const struct av1 *v, struct move m)
{
	return (struct move){ coarse(v, m.y), coarse(v, m.x) };
}

static struct move
global_for(const struct here *h, int from)
{
	const struct av1 *v = h->v;
	const struct warp *g;
	int64_t x, y, to_x, to_y;
	int bits = v->f.fine ? 13 : 14;

	if (from <= FROM_HERE || (g = &v->now->global[from])->kind == G_NONE)
		return (struct move){ 0, 0 };
	if (g->kind == G_MOVE)
		return coarser(v, (struct move){ (int16_t)(g->by[0] >> 13),
		    (int16_t)(g->by[1] >> 13) });
	x = h->col * 4 + b_w4[h->k->size] * 2 - 1;
	y = h->row * 4 + b_h4[h->k->size] * 2 - 1;
	to_x = (g->by[2] - 65536) * x + g->by[3] * y + g->by[0];
	to_y = g->by[4] * x + (g->by[5] - 65536) * y + g->by[1];
	to_x = rounded(to_x, bits) * (v->f.fine ? 1 : 2);
	to_y = rounded(to_y, bits) * (v->f.fine ? 1 : 2);
	return coarser(v, (struct move){ (int16_t)to_y, (int16_t)to_x });
}

static void
moves_add(struct here *h, const struct move *m, bool two, int weight)
{
	int i;

	for (i = 0; i < h->moves_n; i++)
		if (equal(m[0], h->moves[i][0]) && (!two || equal(m[1],
		    h->moves[i][1]))) {
			h->moves_weight[i] += weight;
			return;
		}
	if (i == MOVES_MOST)
		return;
	h->moves[i][0] = m[0];
	if (two)
		h->moves[i][1] = m[1];
	h->moves_weight[i] = weight;
	h->moves_n++;
}

static inline bool
is_new(int way)
{
	return way == W_NEW || way == W_NEW2 || (way >= W_NEAREST_NEW && way <=
	    W_NEW_NEAR);
}

/* From a block nearby */
static void
near_add(struct here *h, const struct part *p, bool two, int weight)
{
	const struct av1 *v = h->v;
	const struct part *k = h->k;
	struct move m[2];
	int i;

	if (!p->moves)
		return;
	if (two) {
		if (p->from[0] != k->from[0] || p->from[1] != k->from[1])
			return;
		for (i = 0; i < 2; i++) {
			m[i] = p->way == W_GLOBAL2 && v->now->global[
			    k->from[i]].kind > G_MOVE ? h->global[i] :
			    p->move[i];
			m[i] = coarser(v, m[i]);
		}
		h->match = true;
		moves_add(h, m, true, weight);
		h->moves_new += is_new(p->way);
		return;
	}
	for (i = 0; i < 2; i++) {
		if (p->from[i] != k->from[0])
			continue;
		m[0] = p->move[i];
		if ((p->way == W_GLOBAL || p->way == W_GLOBAL2) && k->from[0] >
		    FROM_HERE && v->now->global[k->from[0]].kind > G_MOVE &&
		    min(b_w4[p->size], b_h4[p->size]) >= 2)
			m[0] = h->global[0];
		m[0] = coarser(v, m[0]);
		h->match = true;
		moves_add(h, m, false, weight);
		h->moves_new += is_new(p->way);
	}
}

static void
row_scan(struct here *h, int dy, bool two)
{
	const struct av1 *v = h->v;
	int w = b_w4[h->k->size], dx = 0, i, n, by = dy;
	int end = min(min(w, v->now->cols - h->col), 16);

	if (by < -1) {
		dy += h->row & 1;
		dx = 1 - (h->col & 1);
	}
	for (i = 0; i < end; i += n) {
		const struct part *p;

		if (!inside(h, h->row + dy, h->col + dx + i) || (p = part_at(v,
		    h->row + dy, h->col + dx + i)) == NULL)
			break;
		n = min(w, b_w4[p->size]);
		if (dy < -1)
			n = max(2, n);
		if (w >= 16)
			n = max(4, n);
		near_add(h, p, two, n * 2);
	}
}

static void
col_scan(struct here *h, int dx, bool two)
{
	const struct av1 *v = h->v;
	int high = b_h4[h->k->size], dy = 0, i, n, by = dx;
	int end = min(min(high, v->now->rows - h->row), 16);

	if (by < -1) {
		dy = 1 - (h->row & 1);
		dx += h->col & 1;
	}
	for (i = 0; i < end; i += n) {
		const struct part *p;

		if (!inside(h, h->row + dy + i, h->col + dx) || (p = part_at(v,
		    h->row + dy + i, h->col + dx)) == NULL)
			break;
		n = min(high, b_h4[p->size]);
		if (dx < -1)
			n = max(2, n);
		if (high >= 16)
			n = max(4, n);
		near_add(h, p, two, n * 2);
	}
}

static void
point_scan(struct here *h, int dy, int dx, bool two)
{
	const struct part *p;

	if (inside(h, h->row + dy, h->col + dx) && (p = part_at(h->v, h->row +
	    dy, h->col + dx)) != NULL)
		near_add(h, p, two, 4);
}

static void
past_add(struct here *h, int dy, int dx, bool two)
{
	const struct av1 *v = h->v;
	const struct shot *now = v->now;
	int row = (h->row + dy) | 1, col = (h->col + dx) | 1, i;
	bool first = dy == 0 && dx == 0;
	const struct past *p;
	struct move m[2];

	if (!inside(h, row, col))
		return;
	if (first)
		h->zero_kind = 1;
	p = &v->field[(row >> 1) * (now->cols >> 1) + (col >> 1)];
	if (p->from == 0)
		return;
	for (i = 0; i <= two; i++)
		m[i] = coarser(v, project(p->move, time_from(v, now->hint,
		    now->hints[h->k->from[i]]), p->from));
	if (first) {
		h->zero_kind = 0;
		for (i = 0; i <= two; i++)
			if (abs(m[i].y - h->global[i].y) >= 16 || abs(m[i].x -
			    h->global[i].x) >= 16)
				h->zero_kind = 1;
	}
	moves_add(h, m, two, 2);
}

static void
past_scan(struct here *h, bool two)
{
	int w = b_w4[h->k->size], high = b_h4[h->k->size], x, y, i;
	int by_x = w >= 16 ? 4 : 2, by_y = high >= 16 ? 4 : 2;
	const int more[3][2] = { { high, -2 }, { high, w }, { high - 2, w } };

	for (y = 0; y < min(high, 16); y += by_y)
		for (x = 0; x < min(w, 16); x += by_x)
			past_add(h, y, x, two);
	if (high < 2 || high >= 16 || w < 2 || w >= 16)
		return;
	for (i = 0; i < 3; i++) {
		y = (h->row & 15) + more[i][0];
		x = (h->col & 15) + more[i][1];
		if (y >= 0 && y < 16 && x >= 0 && x < 16)
			past_add(h, more[i][0], more[i][1], two);
	}
}

static void
moves_sort(struct here *h, int start, int end)
{
	int i, last, weight;
	struct move m[2];

	for (; end > start; end = last) {
		last = start;
		for (i = start + 1; i < end; i++) {
			if (h->moves_weight[i - 1] >= h->moves_weight[i])
				continue;
			weight = h->moves_weight[i];
			h->moves_weight[i] = h->moves_weight[i - 1];
			h->moves_weight[i - 1] = weight;
			memcpy(m, h->moves[i], sizeof(m));
			memcpy(h->moves[i], h->moves[i - 1], sizeof(m));
			memcpy(h->moves[i - 1], m, sizeof(m));
			last = i;
		}
	}
}

/* When there are too few: also from blocks that look at other pictures */
struct others {
	struct move same[2][2], other[2][2];
	int same_n[2], other_n[2];
};

static void
other_add(struct here *h, const struct part *p, bool two, struct others *o)
{
	const bool *back = h->v->f.backward;
	const struct part *k = h->k;
	struct move m;
	int i, j;

	for (i = 0; i < 2; i++) {
		int from = p->from[i];

		if (from <= FROM_HERE)
			continue;
		for (j = 0; j <= two; j++) {
			m = p->move[i];
			if (two && from == k->from[j] && o->same_n[j] < 2) {
				o->same[j][o->same_n[j]++] = m;
				continue;
			}
			if (two && o->other_n[j] == 2)
				continue;
			if (k->from[j] >= 0 && back[from] != back[k->from[j]])
				m = (struct move){ -m.y, -m.x };
			if (two)
				o->other[j][o->other_n[j]++] = m;
			else
				moves_add(h, &m, false, 0);
		}
	}
}

static void
others_scan(struct here *h, bool two)
{
	const struct av1 *v = h->v;
	struct others o = { 0 };
	struct move all[2][2];
	const struct part *p;
	int w = min(min(16, b_w4[h->k->size]), v->now->cols - h->col), pass;
	int high = min(min(16, b_h4[h->k->size]), v->now->rows - h->row);
	int i, j, n, row, col, was;

	for (pass = 0; pass < 2; pass++)
		for (i = 0; i < min(w, high) && h->moves_n < 2; ) {
			row = pass ? h->row + i : h->row - 1;
			col = pass ? h->col - 1 : h->col + i;
			if (!inside(h, row, col) || (p = part_at(v, row, col))
			    == NULL)
				break;
			was = h->moves_n;
			other_add(h, p, two, &o);
			for (; was < h->moves_n; was++)
				h->moves_weight[was] = 2;
			i += pass ? b_h4[p->size] : b_w4[p->size];
		}
	if (!two) {
		for (i = h->moves_n; i < 2; i++)
			h->moves[i][0] = h->global[0];
		return;
	}
	for (j = 0; j < 2; j++) {
		n = 0;
		for (i = 0; i < o.same_n[j]; i++)
			all[n++][j] = o.same[j][i];
		for (i = 0; i < o.other_n[j] && n < 2; i++)
			all[n++][j] = o.other[j][i];
		while (n < 2)
			all[n++][j] = h->global[j];
	}
	if (h->moves_n == 1) {
		i = equal(all[0][0], h->moves[0][0]) && equal(all[0][1],
		    h->moves[0][1]);
		memcpy(h->moves[1], all[i], sizeof(all[i]));
		h->moves_weight[1] = 2;
	} else {
		memcpy(h->moves, all, sizeof(all));
		h->moves_weight[0] = h->moves_weight[1] = 2;
	}
	h->moves_n = 2;
}

/* All candidates, the best first, and what the odds depend on */
void
moves_find(struct here *h, bool two)
{
	const struct shot *now = h->v->now;
	int w = b_w4[h->k->size], high = b_h4[h->k->size], i, j, near, fresh;
	bool above, left;
	int all;

	h->moves_n = h->moves_new = 0;
	h->global[0] = global_for(h, h->k->from[0]);
	if (two)
		h->global[1] = global_for(h, h->k->from[1]);
	h->match = false;
	row_scan(h, -1, two);
	above = h->match;
	h->match = false;
	col_scan(h, -1, two);
	left = h->match;
	h->match = false;
	if (max(w, high) <= 16)
		point_scan(h, -1, w, two);
	above |= h->match;
	h->close = above + left;
	near = h->moves_n;
	fresh = h->moves_new;
	for (i = 0; i < near; i++)
		h->moves_weight[i] += 640;
	h->zero_kind = 0;
	if (h->v->f.use_past)
		past_scan(h, two);
	h->match = false;
	point_scan(h, -1, -1, two);
	above |= h->match;
	h->match = false;
	row_scan(h, -3, two);
	above |= h->match;
	h->match = false;
	col_scan(h, -3, two);
	left |= h->match;
	h->match = false;
	if (high > 1)
		row_scan(h, -5, two);
	above |= h->match;
	h->match = false;
	if (w > 1)
		col_scan(h, -5, two);
	left |= h->match;
	all = above + left;
	moves_sort(h, 0, near);
	moves_sort(h, near, h->moves_n);
	if (h->moves_n < 2)
		others_scan(h, two);

	for (i = 0; i < h->moves_n; i++)
		h->next_kind[i] = i + 1 == h->moves_n ? 0 :
		    h->moves_weight[i] < 640 ? 2 : h->moves_weight[i + 1] <
		    640;
	for (i = 0; i < h->moves_n; i++)
		for (j = 0; j <= two; j++) {
			struct move *m = &h->moves[i][j];

			m->y = (int16_t)clip(m->y, -h->row * 32 - 128 - high *
			    32, (now->rows - high - h->row) * 32 + 128 + high *
			    32);
			m->x = (int16_t)clip(m->x, -h->col * 32 - 128 - w * 32,
			    (now->cols - w - h->col) * 32 + 128 + w * 32);
		}
	h->new_kind = (uint8_t)(h->close == 0 ? min(all, 1) : h->close * 2 + 1 -
	    min(fresh, 1));
	h->ref_kind = (uint8_t)(h->close == 0 ? all : h->close == 1 ? 2 + all :
	    5);
}

/* ---- Neighbors that move ---- */

bool
may_overlap(const struct here *h)
{
	const struct av1 *v = h->v;
	const struct part *p;
	int i, end;

	end = min(v->now->cols, h->col + b_w4[h->k->size]);
	for (i = h->col; h->above != NULL && i < end; i += 2)
		if ((p = part_at(v, h->row - 1, i | 1)) != NULL && p->from[0] >
		    FROM_HERE)
			return true;
	end = min(v->now->rows, h->row + b_h4[h->k->size]);
	for (i = h->row; h->left != NULL && i < end; i += 2)
		if ((p = part_at(v, i | 1, h->col - 1)) != NULL && p->from[0] >
		    FROM_HERE)
			return true;
	return false;
}

static void
sample_add(struct here *h, int dy, int dx)
{
	int row = h->row + dy, col = h->col + dx, most, x, y, *s;
	const struct part *p, *k = h->k;
	bool good;

	if (h->samples_seen >= 8 || !inside(h, row, col) || (p = part_at(h->v,
	    row, col)) == NULL || p->from[0] != k->from[0] || p->from[1] !=
	    FROM_NONE)
		return;
	y = (row & ~(b_h4[p->size] - 1)) * 4 + b_h4[p->size] * 2 - 1;
	x = (col & ~(b_w4[p->size] - 1)) * 4 + b_w4[p->size] * 2 - 1;
	most = clip(max(b_w4[k->size], b_h4[k->size]) * 4, 16, 112);
	good = abs(p->move[0].y - k->move[0].y) + abs(p->move[0].x -
	    k->move[0].x) <= most;
	if (++h->samples_seen > 1 && !good)
		return;
	s = h->samples[h->samples_n];
	s[0] = y * 8;
	s[1] = x * 8;
	s[2] = y * 8 + p->move[0].y;
	s[3] = x * 8 + p->move[0].x;
	h->samples_n += good;
}

void
samples_find(struct here *h)
{
	const struct av1 *v = h->v;
	const struct part *p;
	int w = b_w4[h->k->size], high = b_h4[h->k->size], i, n;
	bool top_left = true, top_right = true;

	h->samples_n = h->samples_seen = 0;
	if (h->above != NULL) {
		n = b_w4[h->above->size];
		if (w <= n) {
			i = -(h->col & (n - 1));
			if (i < 0)
				top_left = false;
			if (i + n > w)
				top_right = false;
			sample_add(h, -1, 0);
		} else
			for (i = 0; i < min(w, v->now->cols - h->col); i +=
			    min(w, b_w4[p->size])) {
				p = part_at(v, h->row - 1, h->col + i);
				if (p == NULL)
					break;
				sample_add(h, -1, i);
			}
	}
	if (h->left != NULL) {
		n = b_h4[h->left->size];
		if (high <= n) {
			if (h->row & (n - 1))
				top_left = false;
			sample_add(h, 0, -1);
		} else
			for (i = 0; i < min(high, v->now->rows - h->row); i +=
			    min(high, b_h4[p->size])) {
				p = part_at(v, h->row + i, h->col - 1);
				if (p == NULL)
					break;
				sample_add(h, i, -1);
			}
	}
	if (top_left)
		sample_add(h, -1, -1);
	if (top_right && max(w, high) <= 16)
		sample_add(h, -1, w);
	if (h->samples_n == 0 && h->samples_seen > 0)
		h->samples_n = 1;
}
