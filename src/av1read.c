/* SPDX-License-Identifier: 0BSD */
/* AV1: reads the blocks of a tile. Sections 5.11 and 8 of the specification. */
#include "av1int.h"
#include "av1tab.h"

#include <pthread.h>
#include <stdlib.h>

const uint8_t b_w4[B_SIZES] = { 1, 1, 2, 2, 2, 4, 4, 4, 8, 8, 8, 16, 16, 16, 32,
	32, 1, 4, 2, 8, 4, 16 };
const uint8_t b_h4[B_SIZES] = { 1, 2, 1, 2, 4, 2, 4, 8, 4, 8, 16, 8, 16, 32, 16,
	32, 4, 1, 8, 2, 16, 4 };
const uint8_t t_w[T_SIZES] = { 2, 3, 4, 5, 6, 2, 3, 3, 4, 4, 5, 5, 6, 2, 4, 3,
	5, 4, 6 };
const uint8_t t_h[T_SIZES] = { 2, 3, 4, 5, 6, 3, 2, 4, 3, 5, 4, 6, 5, 4, 2, 5,
	3, 6, 4 };
const uint8_t t_least[T_SIZES] = { T4, T8, T16, T32, T64, T4, T4, T8, T8, T16,
	T16, T32, T32, T4, T4, T8, T8, T16, T16 };
const uint8_t t_most[T_SIZES] = { T4, T8, T16, T32, T64, T8, T8, T16, T16, T32,
	T32, T64, T64, T16, T16, T32, T32, T64, T64 };

/* ---- Odds ---- */

size_t
av1_odds_size(size_t *coefs)
{
	*coefs = sizeof(struct coef_odds);
	return sizeof(struct odds);
}

void
av1_odds_usual(struct shot *s)
{
	*s->odds = odds_usual;
}

void
av1_coef_odds_usual(struct shot *s, int quant)
{
	*s->coef_odds = coef_odds_usual[(quant > 20) + (quant > 60) + (quant >
	    120)];
}

/* They're used for another picture: begin counting again. */
void
av1_odds_again(struct shot *s)
{
	uint16_t *p = (uint16_t *)s->odds;
	size_t i;
	int k;

	for (i = 0; i < sizeof(odds_counts) / sizeof(*odds_counts); i++)
		for (k = 0; k < odds_counts[i][2]; k++)
			p[odds_counts[i][0] + k * odds_counts[i][1]] = 0;
	p = (uint16_t *)s->coef_odds;
	for (i = 0; i < sizeof(coef_odds_counts) / sizeof(*coef_odds_counts);
	    i++)
		for (k = 0; k < coef_odds_counts[i][2]; k++)
			p[coef_odds_counts[i][0] + k * coef_odds_counts[i][1]] =
			    0;
}

/* ---- Bits with odds ---- */
/* What's read is turned around, and after the end there are only ones. */

static void
bools_more(struct bools *b)
{
	int at = 40 - b->left;

	for (; at >= 0; at -= 8) {
		b->value |= (uint64_t)(b->at < b->end ? *b->at++ ^ 0xff : 0xff)
		    << at;
		b->left += 8;
	}
}

static void
bools_start(struct bools *b, const uint8_t *p, size_t n, bool fixed)
{
	*b = (struct bools){ .at = p, .end = p + n, .range = 1 << 15, .left =
	    -15, .fixed = fixed };
	bools_more(b);
}

static inline void
bools_take(struct bools *b, uint32_t from, uint32_t range)
{
	int n = 15 - high_bit(range);

	b->value = (b->value - ((uint64_t)from << 48)) << n;
	b->range = range << n;
	if ((b->left -= n) < 0)
		bools_more(b);
}

/* One of n things */
static inline int
symbol(struct bools *b, uint16_t *o, int n)
{
	uint32_t is = (uint32_t)(b->value >> 48), by = b->range >> 8, was;
	uint32_t v = b->range;
	int s = -1, i, rate;

	do {
		was = v;
		s++;
		v = (by * (o[s] >> 6) >> 1) + 4 * (uint32_t)(n - 1 - s);
	} while (is < v);
	bools_take(b, v, was - v);
	if (b->fixed)
		return s;
	rate = 3 + (o[n] > 15) + (o[n] > 31) + (n > 3 ? 2 : 1);
	for (i = 0; i < s; i++)
		o[i] = (uint16_t)(o[i] + ((32768 - o[i]) >> rate));
	for (; i < n - 1; i++)
		o[i] = (uint16_t)(o[i] - (o[i] >> rate));
	o[n] = (uint16_t)(o[n] + (o[n] < 32));
	return s;
}

/* One of two, with odds that stay */
static inline bool
fixed_bool(struct bools *b, uint32_t odds)
{
	uint32_t v = ((b->range >> 8) * (odds >> 6) >> 1) + 4;

	if (b->value >> 48 < v) {
		bools_take(b, 0, v);
		return true;
	}
	bools_take(b, v, b->range - v);
	return false;
}

static inline bool
bit(struct here *h)
{
	return fixed_bool(&h->b, 16384);
}

static int
bits(struct here *h, int n)
{
	int v = 0;

	while (n-- > 0)
		v = 2 * v + bit(h);
	return v;
}

/* A number less than n */
static int
below(struct here *h, int n)
{
	int w = high_bit((uint32_t)n) + 1, m = (1 << w) - n, v = bits(h, w - 1);

	return v < m ? v : 2 * v - m + bit(h);
}

/* ---- What everything needs once ---- */

static uint16_t *orders[T_SIZES][3];	/* both, in rows, in columns */
static uint16_t order_room[3 * 2 * 4096];
static uint8_t all_weights[15][2][T_SIZES][1024];

static void
orders_make(void)
{
	uint16_t *to = order_room, *p;
	int t, w, h, d, x, y, k;

	for (t = 0; t < T_SIZES; t++) {
		if (tx_adjusted[t] != t)
			continue;
		w = 1 << t_w[t];
		h = 1 << t_h[t];
		p = orders[t][0] = to;
		for (d = 0; d < w + h - 1; d++) {
			/* From the top right, or else from below */
			bool down = h > w || (h == w && d % 2 == 1);

			for (k = 0; k <= d; k++) {
				x = down ? d - k : k;
				y = d - x;
				if (x < w && y < h)
					*p++ = (uint16_t)(y * w + x);
			}
		}
		orders[t][1] = p;
		for (k = 0; k < w * h; k++)
			*p++ = (uint16_t)k;
		orders[t][2] = p;
		for (x = 0; x < w; x++)
			for (y = 0; y < h; y++)
				*p++ = (uint16_t)(y * w + x);
		to = p;
	}
	for (t = 0; t < T_SIZES; t++)
		for (k = 0; k < 3; k++)
			orders[t][k] = orders[tx_adjusted[t]][k];
}

static void
weights_make(void)
{
	static const uint8_t first[6] = { 0, 0, 0, 1, 3, 0 };
	int l, p, t, x, y, w, h, a, b;

	for (l = 0; l < 15; l++)
		for (p = 0; p < 2; p++)
			for (t = 0; t < T_SIZES; t++) {
				const uint8_t *from = weights[l][p];
				uint8_t *to = all_weights[l][p][t];
				bool across;

				w = min(t_w[t], 5);
				h = min(t_h[t], 5);
				across = w > h;
				if (w == h) {
					a = b = 32 >> w;
				} else {
					from += 528;
					a = 16 >> min(w, h);
					b = 32 >> max(w, h);
				}
				for (y = 0; y < 1 << h; y++)
					for (x = 0; x < 1 << w; x++) {
						int i = across ? y : x, j =
						    across ? x : y, k;

						i = i * a + first[a == 2 && w ==
						    h ? 0 : high_bit((uint32_t)
						    a) + 1];
						j = j * b + first[b == 2 && w ==
						    h ? 0 : high_bit((uint32_t)
						    b) + 1];
						if (w != h) {
							*to++ = from[j * 16 +
							    i];
							continue;
						}
						if (i > j)
							k = i, i = j, j = k;
						*to++ = from[j * (j + 1) / 2 +
						    i];
					}
			}
}

static pthread_once_t once = PTHREAD_ONCE_INIT;
static pthread_once_t weights_once = PTHREAD_ONCE_INIT;

static void
all_make(void)
{
	orders_make();
	make_start();
}

/* cols: how wide the picture is, and how far blocks go beyond */
struct here *
here_new(struct av1 *v, size_t cols)
{
	struct here *h = xcalloc(1, sizeof(*h));
	int i;

	pthread_once(&once, all_make);
	h->v = v;
	h->o = xmalloc(sizeof(*h->o));
	h->co = xmalloc(sizeof(*h->co));
	for (i = 0; i < 3; i++) {
		h->above_level[i] = xcalloc(cols, 1);
		h->above_dc[i] = xcalloc(cols, 1);
	}
	h->above_same = xcalloc(cols, 1);
	h->above_tx = xcalloc(cols, 1);
	h->above_colors = xcalloc(cols, sizeof(*h->above_colors));
	return h;
}

void
here_free(struct here *h)
{
	int i;

	if (h == NULL)
		return;
	for (i = 0; i < 3; i++) {
		free(h->above_level[i]);
		free(h->above_dc[i]);
	}
	free(h->above_same);
	free(h->above_tx);
	free(h->above_colors);
	free(h->o);
	free(h->co);
	free(h);
}

/* ---- Coefficients ---- */

int
quant_for(const struct av1 *v, int segment, int now)
{
	if (v->f.segmented && v->now->has[segment] & 1 << S_QUANT)
		return clip(now + v->now->what[segment][S_QUANT], 0, 255);
	return now;
}

static inline bool
has(const struct here *h, int what)
{
	return h->v->f.segmented && h->v->now->has[h->k->segment] & 1 << what;
}

/* Which kinds of transforms there may be */
static int
kinds_for(const struct here *h, int tx)
{
	int most = t_most[tx], least = t_least[tx];

	if (most > T32)
		return 0;
	if (h->k->moves)
		return h->v->f.tx_few || most == T32 ? 3 : least == T16 ? 2 : 1;
	return most == T32 ? 0 : h->v->f.tx_few || least == T16 ? 2 : 1;
}

static void
kind_keep(struct here *h, int x, int y, int tx, int kind)
{
	int w = 1 << t_w[tx] >> 2, high = 1 << t_h[tx] >> 2, i;

	for (i = 0; i < high; i++)
		memset(&h->tx_kind[((y + i) & 31) * 32 + (x & 31)], kind,
		    (size_t)w);
}

static int
kind_read(struct here *h, int tx)
{
	static const uint8_t still[7] = { PLAIN, DCT_DCT, DCT_PLAIN, PLAIN_DCT,
	    ADST_ADST, ADST_DCT, DCT_ADST }, still_few[5] = { PLAIN, DCT_DCT,
	    ADST_ADST, ADST_DCT, DCT_ADST };
	static const uint8_t all[16] = { PLAIN, DCT_PLAIN, PLAIN_DCT,
	    ADST_PLAIN, PLAIN_ADST, FLIP_PLAIN, PLAIN_FLIP, DCT_DCT, ADST_DCT,
	    DCT_ADST, FLIP_DCT, DCT_FLIP, ADST_ADST, FLIP_FLIP, ADST_FLIP,
	    FLIP_ADST }, most[12] = { PLAIN, DCT_PLAIN, PLAIN_DCT, DCT_DCT,
	    ADST_DCT, DCT_ADST, FLIP_DCT, DCT_FLIP, ADST_ADST, FLIP_FLIP,
	    ADST_FLIP, FLIP_ADST };
	static const uint8_t ways[5] = { W_DC, W_V, W_H, W_157, W_DC };
	const struct av1 *v = h->v;
	int set = kinds_for(h, tx), size = t_least[tx], way;

	if (set == 0 || quant_for(v, h->k->segment, v->f.quant) == 0)
		return DCT_DCT;
	if (h->k->moves)
		return set == 1 ? all[symbol(&h->b, h->o->tx_move[size],
		    16)] : set == 2 ? most[symbol(&h->b, h->o->tx_move_16, 12)] :
		    symbol(&h->b, h->o->tx_move_few[size], 2) ? DCT_DCT : PLAIN;
	way = h->few_way < 5 ? ways[h->few_way] : h->k->way;
	return set == 1 ? still[symbol(&h->b, h->o->tx_still[size][way], 7)]
	    : still_few[symbol(&h->b, h->o->tx_still_few[size][way], 5)];
}

static int
kind_for(const struct here *h, int plane, int tx, int x, int y)
{
	static const uint8_t ways[14] = { DCT_DCT, ADST_DCT, DCT_ADST, DCT_DCT,
	    ADST_ADST, ADST_DCT, DCT_ADST, DCT_ADST, ADST_DCT, ADST_ADST,
	    ADST_DCT, DCT_ADST, ADST_ADST, DCT_DCT };
	static const uint16_t still[3] = { 1, 0xe0f, 0x20f };
	static const uint16_t moving[4] = { 1, 0xffff, 0xfff, 0x201 };
	const struct av1 *v = h->v;
	int kind, set;

	if (h->lossless)
		return WHT;
	if (t_most[tx] > T32)
		return DCT_DCT;
	if (plane == 0)
		return h->tx_kind[(y & 31) * 32 + (x & 31)];
	set = kinds_for(h, tx);
	if (h->k->moves) {
		x = max(h->col, x << v->q.sx);
		y = max(h->row, y << v->q.sy);
		kind = h->tx_kind[(y & 31) * 32 + (x & 31)];
		return moving[set] >> kind & 1 ? kind : DCT_DCT;
	}
	kind = ways[h->k->color_way];
	return still[set] >> kind & 1 ? kind : DCT_DCT;
}

/* How likely it is that there's nothing */
static int
none_kind(const struct here *h, int plane, int tx, int x, int y)
{
	int w = 1 << t_w[tx] >> 2, high = 1 << t_h[tx] >> 2, i, size;
	const uint8_t *above = h->above_level[plane] + x;
	const uint8_t *left = h->left_level[plane] + y;
	int a = 0, l = 0;

	if (plane == 0) {
		if (b_w4[h->k->size] == w && b_h4[h->k->size] == high)
			return 0;
		for (i = 0; i < w; i++)
			a = max(a, above[i]);
		for (i = 0; i < high; i++)
			l = max(l, left[i]);
		if (a == 0 && l == 0)
			return 1;
		if (a == 0 || l == 0)
			return 2 + (max(a, l) > 3);
		return max(a, l) <= 3 ? 4 : min(a, l) <= 3 ? 5 : 6;
	}
	for (i = 0; i < w; i++)
		a |= above[i] | h->above_dc[plane][x + i];
	for (i = 0; i < high; i++)
		l |= left[i] | h->left_dc[plane][y + i];
	size = part_sub[h->k->size][h->v->q.sx][h->v->q.sy];
	return 7 + (a != 0) + (l != 0) + (b_w4[size] * b_h4[size] > w * high ?
	    3 : 0);
}

static int
dc_kind(const struct here *h, int plane, int tx, int x, int y)
{
	static const int8_t adds[3] = { 0, -1, 1 };
	int w = 1 << t_w[tx] >> 2, high = 1 << t_h[tx] >> 2, i, sum = 0;

	for (i = 0; i < w; i++)
		sum += adds[h->above_dc[plane][x + i]];
	for (i = 0; i < high; i++)
		sum += adds[h->left_dc[plane][y + i]];
	return sum < 0 ? 1 : sum > 0 ? 2 : 0;
}

static void
levels_keep(struct here *h, int plane, int tx, int x, int y, int level, int dc)
{
	int w = 1 << t_w[tx] >> 2, high = 1 << t_h[tx] >> 2;
	int cols = h->v->now->cols, rows = h->v->now->rows, in, row;

	/* What's outside of the picture doesn't count. */
	if (plane > 0) {
		cols >>= h->v->q.sx;
		rows >>= h->v->q.sy;
	}
	in = min(w, cols - x);
	memset(h->above_level[plane] + x, level, (size_t)in);
	memset(h->above_dc[plane] + x, dc, (size_t)in);
	if (in < w) {
		memset(h->above_level[plane] + x + in, 0, (size_t)(w - in));
		memset(h->above_dc[plane] + x + in, 0, (size_t)(w - in));
	}
	row = y & (plane > 0 && h->v->q.sy ? 15 : 31);
	in = min(high, rows - y);
	memset(h->left_level[plane] + row, level, (size_t)in);
	memset(h->left_dc[plane] + row, dc, (size_t)in);
	if (in < high) {
		memset(h->left_level[plane] + row + in, 0, (size_t)(high - in));
		memset(h->left_dc[plane] + row + in, 0, (size_t)(high - in));
	}
}

static int
end_read(struct here *h, int tx, int color, int size, bool line)
{
	struct coef_odds *co = h->co;
	int n, i, end;

	switch (min(t_w[tx], 5) + min(t_h[tx], 5) - 4) {
	case 0: n = symbol(&h->b, co->end_16[color][line], 5); break;
	case 1: n = symbol(&h->b, co->end_32[color][line], 6); break;
	case 2: n = symbol(&h->b, co->end_64[color][line], 7); break;
	case 3: n = symbol(&h->b, co->end_128[color][line], 8); break;
	case 4: n = symbol(&h->b, co->end_256[color][line], 9); break;
	case 5: n = symbol(&h->b, co->end_512[color], 10); break;
	default: n = symbol(&h->b, co->end_1024[color], 11); break;
	}
	if (n < 2)
		return n + 1;
	end = (1 << (n - 1)) + 1;
	if (symbol(&h->b, co->end_more[size][color][n - 2], 2))
		end += 1 << (n - 2);
	for (i = n - 3; i >= 0; i--)
		end += bit(h) << i;
	return end;
}

/* More than 14 */
static int
large_read(struct here *h)
{
	int n = 1, x = 1;

	while (!bit(h))
		if (++n > 20) {
			h->bad = true;
			return 0;
		}
	while (--n > 0)
		x = 2 * x + bit(h);
	return x;
}

/* The coefficients of a transform, and what it does. x, y: in 4 pixels */
static void
coefs_read(struct here *h, int plane, int x, int y, int tx)
{
	const struct av1 *v = h->v;
	struct bools *b = &h->b;
	int size = (t_least[tx] + t_most[tx] + 1) >> 1, color = plane > 0;
	int wl = min(t_w[tx], 5), w = 1 << wl, high = 1 << min(t_h[tx], 5);
	int yl = y & (color && v->q.sy ? 15 : 31), by = w + 4;
	int kind, class, end, i, at, level, sum = 0, dc = 0, rows = 0, cols = 0;
	int denom = tx == T32 || tx == T16X32 || tx == T32X16 || tx == T16X64 ||
	    tx == T64X16 ? 1 : tx == T64 || tx == T32X64 || tx == T64X32 ? 2 :
	    0;
	uint8_t *levels = h->levels, *p;
	const uint16_t *order;
	const uint8_t *weigh;
	uint16_t (*base)[5], (*more)[5];
	ptrdiff_t stride = v->now->s[plane];

	if (symbol(b, h->co->none[size][none_kind(h, plane, tx, x, yl)], 2)) {
		if (plane == 0)
			kind_keep(h, x, y, tx, DCT_DCT);
		levels_keep(h, plane, tx, x, y, 0, 0);
		return;
	}
	if (plane == 0)
		kind_keep(h, x, y, tx, kind_read(h, tx));
	kind = kind_for(h, plane, tx, x, y);
	class = kind < DCT_PLAIN || kind == WHT ? 0 : kind % 2 ? 1 : 2;
	order = orders[tx][class == 0 ? 0 : 3 - class];
	end = end_read(h, tx, color, size, class != 0);
	if (end > w * high) {
		h->bad = true;
		return;
	}
	memset(levels, 0, (size_t)(by * (high + 4)));
	base = h->co->base[size][color];
	more = h->co->more[min(size, 3)][color];
	for (i = end - 1; i >= 0; i--) {
		int row, col, near, o;

		at = order[i];
		row = at >> wl;
		col = at & (w - 1);
		p = levels + row * by + col;
		near = min(p[1], 3) + min(p[by], 3);
		if (i == end - 1) {
			o = i == 0 ? 0 : i <= w * high / 8 ? 1 : i <= w * high /
			    4 ? 2 : 3;
			level = 1 + symbol(b, h->co->last[size][color][o], 3);
		} else {
			if (class == 0) {
				near += min(p[by + 1], 3) + min(p[2], 3) +
				    min(p[2 * by], 3);
				o = at == 0 ? 0 : min((near + 1) >> 1, 4) +
				    base_places[tx][min(row, 4)][min(col, 4)];
			} else {
				int s = class == 1 ? 1 : by;

				near += min(p[2 * s], 3) + min(p[3 * s], 3) +
				    min(p[4 * s], 3);
				o = min((near + 1) >> 1, 4) + 26 + 5 *
				    min(class == 1 ? col : row, 2);
			}
			level = symbol(b, base[o], 4);
		}
		if (level > 2) {
			int k, n;

			near = p[1] + p[by] + p[class == 0 ? by + 1 : class == 1
			    ? 2 : 2 * by];
			o = min((near + 1) >> 1, 6) + (at == 0 ? 0 : (class == 0
			    ? row < 2 && col < 2 : class == 1 ? col == 0 : row
			    == 0) ? 7 : 14);
			for (k = 0; k < 4; k++) {
				level += n = symbol(b, more[o], 4);
				if (n < 3)
					break;
			}
		}
		*p = (uint8_t)level;
	}

	weigh = v->f.weighted && kind < PLAIN ? h->weights[plane] : NULL;
	if (weigh != NULL)
		weigh += tx * 1024;
	for (i = 0; i < end; i++) {
		int64_t q;
		bool minus;

		at = order[i];
		level = levels[(at >> wl) * by + (at & (w - 1))];
		if (level == 0)
			continue;
		if (i == 0)
			minus = symbol(b, h->co->dc_sign[color][dc_kind(h,
			    plane, tx, x, yl)], 2);
		else
			minus = bit(h);
		if (level > 14)
			level = (large_read(h) + 14) & 0xfffff;
		if (at == 0)
			dc = level > 0 ? minus ? 1 : 2 : 0;
		sum = min(sum + level, 63);
		q = h->steps[plane][at > 0];
		if (weigh != NULL)
			q = (q * weigh[at] + 16) >> 5;
		q = (q * level & 0xffffff) >> denom;
		q = min((int)q, (1 << (7 + v->q.depth)) - !minus);
		h->coefs[at] = (int32_t)(minus ? -q : q);
		rows |= at >> wl;
		cols |= at & (w - 1);
	}
	levels_keep(h, plane, tx, x, y, sum, dc);
	av1_undo(h->coefs, tx, kind, rows + 1, cols + 1, v->now->p[plane] + y *
	    4 * stride + x * 4, stride, v->q.depth);
}

/* ---- What a block is ---- */

static void
segment_read(struct here *h)
{
	struct shot *now = h->v->now;
	const uint8_t *s = now->segments + (size_t)h->row * (size_t)now->cols +
	    h->col;
	int ul = -1, u = -1, l = -1, guess, kind, n = h->v->f.seg_last + 1, d;

	if (h->above != NULL)
		u = s[-now->cols];
	if (h->left != NULL)
		l = s[-1];
	if (h->above != NULL && h->left != NULL)
		ul = s[-now->cols - 1];
	guess = u < 0 ? l < 0 ? 0 : l : l < 0 || ul == u ? u : l;
	if (h->k->skip) {
		h->k->segment = (uint8_t)guess;
		return;
	}
	kind = ul < 0 ? 0 : ul == u && ul == l ? 2 : ul == u || ul == l || u ==
	    l;
	d = symbol(&h->b, h->o->segment[kind], 8);
	if (guess == 0)
		;
	else if (guess >= n - 1)
		d = n - d - 1;
	else if (d <= 2 * (2 * guess < n ? guess : n - guess - 1))
		d = d & 1 ? guess + ((d + 1) >> 1) : guess - (d >> 1);
	else if (2 * guess >= n)
		d = n - (d + 1);
	h->k->segment = (uint8_t)clip(d, 0, n - 1);
}

static int
segment_past(const struct here *h)
{
	const struct shot *now = h->v->now;
	int w = min(now->cols - h->col, b_w4[h->k->size]), x, y, least = 7;
	int high = min(now->rows - h->row, b_h4[h->k->size]);

	if (h->v->segments == NULL)
		return 0;
	for (y = 0; y < high; y++)
		for (x = 0; x < w; x++)
			least = min(least, h->v->segments[(size_t)(h->row + y) *
			    (size_t)now->cols + (size_t)(h->col + x)]);
	return least;
}

static void
segment_same(struct here *h, int is)
{
	memset(h->above_same + h->col, is, b_w4[h->k->size]);
	memset(h->left_same + (h->row & 31), is, b_h4[h->k->size]);
}

static void
segment_moving(struct here *h, bool first)
{
	const struct picture *f = &h->v->f;
	bool is;

	if (!f->segmented) {
		h->k->segment = 0;
		return;
	}
	if (!f->seg_renew) {
		h->k->segment = (uint8_t)segment_past(h);
		return;
	}
	if (first && !f->seg_first) {
		h->k->segment = 0;
		return;
	}
	if (!first && h->k->skip) {
		segment_same(h, 0);
		segment_read(h);
		return;
	}
	if (!f->seg_past) {
		segment_read(h);
		return;
	}
	is = symbol(&h->b, h->o->same_segment[h->left_same[h->row & 31] +
	    h->above_same[h->col]], 2);
	if (is)
		h->k->segment = (uint8_t)segment_past(h);
	else
		segment_read(h);
	segment_same(h, is);
}

static void
skip_read(struct here *h)
{
	h->k->skip = h->v->f.seg_first && has(h, S_SKIP) ? true :
	    symbol(&h->b, h->o->skip[(h->above != NULL && h->above->skip) +
	    (h->left != NULL && h->left->skip)], 2);
}

static void
cdef_read(struct here *h)
{
	const struct av1 *v = h->v;
	int by = (v->now->cols + 15) >> 4, high = (v->now->rows + 15) >> 4;
	int x = h->col >> 4, y = h->row >> 4, i, j, n;

	if (h->k->skip || v->f.lossless || !v->q.cdef || v->f.copies ||
	    v->cdef[y * by + x] != -1)
		return;
	n = bits(h, v->f.cdef_bits);
	for (i = y; i < min(high, y + max(1, b_h4[h->k->size] >> 4)); i++)
		for (j = x; j < min(by, x + max(1, b_w4[h->k->size] >> 4));
		    j++)
			v->cdef[i * by + j] = (int8_t)n;
}

static int
change_read(struct here *h, uint16_t *odds)
{
	int n = symbol(&h->b, odds, 4);

	if (n == 3) {
		n = bits(h, 3) + 1;
		n = bits(h, n) + (1 << n) + 1;
	}
	return n != 0 && bit(h) ? -n : n;
}

static void
changes_read(struct here *h)
{
	const struct picture *f = &h->v->f;
	int i, n;

	if (!h->read_changes || (h->k->size == (h->v->q.big ? B128 : B64) &&
	    h->k->skip))
		return;
	n = change_read(h, h->o->delta_q);
	if (n != 0)
		h->quant = clip(h->quant + n * (1 << f->quant_shift), 1, 255);
	if (!f->level_change)
		return;
	n = !f->level_many ? 1 : h->v->q.planes > 1 ? 4 : 2;
	for (i = 0; i < n; i++)
		h->smoothing[i] = (int8_t)clip(h->smoothing[i] + change_read(h,
		    h->o->delta_lf[f->level_many ? i : 4]) * (1 <<
		    f->level_shift), -63, 63);
}

static bool
has_angle(int way)
{
	return way >= W_V && way <= W_67;
}

static int
angle_read(struct here *h, int way)
{
	return h->k->size < B8 || !has_angle(way) ? 0 : symbol(&h->b,
	    h->o->angle[way - W_V], 7) - 3;
}

static void
shares_read(struct here *h)
{
	int both = symbol(&h->b, h->o->luma_signs, 8) + 1, u = both / 3;
	int v = both % 3;

	h->shares[0] = h->shares[1] = 0;
	if (u > 0) {
		h->shares[0] = (int8_t)(1 + symbol(&h->b, h->o->luma_share[(u -
		    1) * 3 + v], 16));
		if (u == 1)
			h->shares[0] = (int8_t)-h->shares[0];
	}
	if (v > 0) {
		h->shares[1] = (int8_t)(1 + symbol(&h->b, h->o->luma_share[(v -
		    1) * 3 + u], 16));
		if (v == 1)
			h->shares[1] = (int8_t)-h->shares[1];
	}
}

/* ---- Blocks of a few colors ---- */

/* The colors above and to the left, each once, by size */
static int
colors_near(const struct here *h, int plane, pix *to)
{
	const pix *a = h->above_colors[h->col][plane];
	const pix *l = h->left_colors[h->row & 31][plane];
	int an = h->row % 16 && h->above != NULL ? h->above->palette[plane] : 0;
	int ln = h->left != NULL ? h->left->palette[plane] : 0, n = 0;

	while (an > 0 || ln > 0) {
		pix c;

		if (an == 0 || (ln > 0 && *l < *a)) {
			c = *l++;
			ln--;
		} else {
			c = *a++;
			an--;
		}
		if (n == 0 || to[n - 1] != c)
			to[n++] = c;
	}
	return n;
}

static int
bits_for(int n)
{
	return n < 2 ? 0 : high_bit((uint32_t)n - 1) + 1;
}

static void
colors_read(struct here *h, int plane, int n)
{
	int depth = h->v->q.depth, near_n, i, at = 0, size, k, most;
	pix near[16], *c = h->palette[plane];

	near_n = colors_near(h, plane, near);
	for (i = 0; i < near_n && at < n; i++)
		if (bit(h))
			c[at++] = near[i];
	k = at;
	if (at < n)
		c[at++] = (pix)bits(h, depth);
	if (at < n) {
		size = depth - 3 + bits(h, 2);
		for (; at < n; at++) {
			i = bits(h, size) + (plane == 0);
			c[at] = (pix)min(c[at - 1] + i, (1 << depth) - 1);
			most = (1 << depth) - c[at] - (plane == 0);
			size = min(size, bits_for(most));
		}
	}
	/* Both parts are in order already. */
	for (; k < n; k++)
		for (i = k; i > 0 && c[i - 1] > c[i]; i--) {
			pix was = c[i];

			c[i] = c[i - 1];
			c[i - 1] = was;
		}
}

static void
colors_read_v(struct here *h, int n)
{
	int depth = h->v->q.depth, most = 1 << depth, i, size, by;
	pix *c = h->palette[2];

	if (!bit(h)) {
		for (i = 0; i < n; i++)
			c[i] = (pix)bits(h, depth);
		return;
	}
	size = depth - 4 + bits(h, 2);
	c[0] = (pix)bits(h, depth);
	for (i = 1; i < n; i++) {
		by = bits(h, size);
		if (by != 0 && bit(h))
			by = -by;
		by += c[i - 1];
		by += by < 0 ? most : by >= most ? -most : 0;
		c[i] = (pix)clip(by, 0, most - 1);
	}
}

static void
palette_read(struct here *h)
{
	struct part *k = h->k;
	int size = high_bit(b_w4[k->size]) + high_bit(b_h4[k->size]) - 2, i;

	if (!h->v->f.screen || k->size < B8 || b_w4[k->size] > 16 ||
	    b_h4[k->size] > 16)
		return;
	if (k->way == W_DC && symbol(&h->b, h->o->palette[size][(h->above !=
	    NULL && h->above->palette[0] > 0) + (h->left != NULL &&
	    h->left->palette[0] > 0)], 2)) {
		k->palette[0] = (uint8_t)(symbol(&h->b, h->o->palette_n[size],
		    7) + 2);
		colors_read(h, 0, k->palette[0]);
	}
	if (h->colors && k->color_way == W_DC && symbol(&h->b,
	    h->o->palette_uv[k->palette[0] > 0], 2)) {
		k->palette[1] = (uint8_t)(symbol(&h->b,
		    h->o->palette_uv_n[size], 7) + 2);
		colors_read(h, 1, k->palette[1]);
		colors_read_v(h, k->palette[1]);
	}
	for (i = 0; i < 2; i++) {
		int j;

		if (k->palette[i] == 0)
			continue;
		for (j = 0; j < b_w4[k->size]; j++)
			memcpy(h->above_colors[h->col + j][i], h->palette[i],
			    sizeof(h->palette[i]));
		for (j = 0; j < b_h4[k->size]; j++)
			memcpy(h->left_colors[((h->row & 31) + j)][i],
			    h->palette[i], sizeof(h->palette[i]));
	}
}

/* Which color each pixel has: one is likely that's near it already. */
static int
pick_read(struct here *h, const uint8_t *p, int x, int y, int n,
    uint16_t (*odds)[9])
{
	static const uint8_t kinds[9] = { 0, 0, 0, 0, 0, 4, 3, 2, 1 };
	uint8_t order[8], score[8] = { 0 };
	int i, j, most, sum, is;

	if (x > 0)
		score[p[-1]] = 2;
	if (x > 0 && y > 0)
		score[p[-65]]++;
	if (y > 0)
		score[p[-64]] = (uint8_t)(score[p[-64]] + 2);
	for (i = 0; i < 8; i++)
		order[i] = (uint8_t)i;
	for (i = 0; i < 3; i++) {
		uint8_t s, o;

		for (most = i, j = i + 1; j < n; j++)
			if (score[j] > score[most])
				most = j;
		s = score[most];
		o = order[most];
		for (j = most; j > i; j--) {
			score[j] = score[j - 1];
			order[j] = order[j - 1];
		}
		score[i] = s;
		order[i] = o;
	}
	sum = score[0] + 2 * score[1] + 2 * score[2];
	is = symbol(&h->b, odds[kinds[sum]], n);
	return order[is];
}

static void
picks_read(struct here *h, int i, int w, int high, int in_w, int in_h, int n)
{
	uint8_t *p = h->picks[i];
	uint16_t (*odds)[9] = i ? h->o->pick_uv[n - 2] : h->o->pick[n - 2];
	int d, x, y;

	p[0] = (uint8_t)below(h, n);
	for (d = 1; d < in_w + in_h - 1; d++)
		for (x = min(d, in_w - 1); x >= max(0, d - in_h + 1); x--) {
			y = d - x;
			p[y * 64 + x] = (uint8_t)pick_read(h, p + y * 64 + x, x,
			    y, n, odds);
		}
	for (y = 0; y < in_h; y++)
		memset(p + y * 64 + in_w, p[y * 64 + in_w - 1], (size_t)(w -
		    in_w));
	for (; y < high; y++)
		memcpy(p + y * 64, p + (in_h - 1) * 64, (size_t)w);
}

static void
all_picks_read(struct here *h)
{
	const struct av1 *v = h->v;
	const struct part *k = h->k;
	int w = b_w4[k->size] * 4, high = b_h4[k->size] * 4, x = 0, y = 0;
	int in_w = min(w, (v->now->cols - h->col) * 4);
	int in_h = min(high, (v->now->rows - h->row) * 4);

	if (k->palette[0])
		picks_read(h, 0, w, high, in_w, in_h, k->palette[0]);
	if (!k->palette[1])
		return;
	x = w >> v->q.sx < 4 ? 2 : 0;
	y = high >> v->q.sy < 4 ? 2 : 0;
	picks_read(h, 1, (w >> v->q.sx) + x, (high >> v->q.sy) + y, (in_w >>
	    v->q.sx) + x, (in_h >> v->q.sy) + y, k->palette[1]);
}

/* ---- Blocks out of what's around them ---- */

static void
still_read(struct here *h)
{
	static const uint8_t near[13] = { 0, 1, 2, 3, 4, 4, 4, 4, 3, 0, 1, 2,
	    0 };
	const struct av1 *v = h->v;
	struct part *k = h->k;
	int w = b_w4[k->size], high = b_h4[k->size], sub;
	bool by_luma;

	k->from[0] = FROM_HERE;
	k->from[1] = FROM_NONE;
	if (v->f.still)
		k->way = (uint8_t)symbol(&h->b, h->o->key_way[h->above == NULL ?
		    0 : near[h->above->way]][h->left == NULL ? 0 :
		    near[h->left->way]], 13);
	else
		k->way = (uint8_t)symbol(&h->b, h->o->way[part_group[k->size]],
		    13);
	h->angle[0] = (int8_t)angle_read(h, k->way);
	if (h->colors) {
		sub = part_sub[k->size][v->q.sx][v->q.sy];
		by_luma = h->lossless ? sub == B4 : max(w, high) <= 8;
		k->color_way = (uint8_t)symbol(&h->b, h->o->color_way[by_luma][
		    k->way], 13 + by_luma);
		if (k->color_way == W_LUMA)
			shares_read(h);
		h->angle[1] = (int8_t)angle_read(h, k->color_way);
	}
	palette_read(h);
	if (v->q.filters && k->way == W_DC && !k->palette[0] && max(w, high) <=
	    8 && symbol(&h->b, h->o->filters[k->size], 2))
		h->few_way = (uint8_t)symbol(&h->b, h->o->filter_way, 5);
}

/* ---- Blocks out of earlier pictures ---- */

static int
move_part(struct here *h, int o, int i)
{
	const struct picture *f = &h->v->f;
	struct odds *d = h->o;
	bool minus = symbol(&h->b, d->mv_sign[o][i], 2);
	int class = symbol(&h->b, d->mv_class[o][i], 11), n = 0, j;
	int part = 3, fine = 1;

	if (class == 0) {
		n = symbol(&h->b, d->mv_few[o][i], 2);
		if (!f->whole)
			part = symbol(&h->b, d->mv_few_part[o][i][n], 4);
		if (f->fine)
			fine = symbol(&h->b, d->mv_few_fine[o][i], 2);
	} else {
		for (j = 0; j < class; j++)
			n |= symbol(&h->b, d->mv_bit[o][i][j], 2) << j;
		if (!f->whole)
			part = symbol(&h->b, d->mv_part[o][i], 4);
		if (f->fine)
			fine = symbol(&h->b, d->mv_fine[o][i], 2);
		n += 2 << (class - 1);
	}
	n = (n << 3 | part << 1 | fine) + 1;
	return minus ? -n : n;
}

static struct move
move_read(struct here *h, struct move m)
{
	int kind = symbol(&h->b, h->o->mv_joint[h->copies], 4), x = m.x;
	int y = m.y;

	if (kind & 2)
		y += move_part(h, h->copies, 0);
	if (kind & 1)
		x += move_part(h, h->copies, 1);
	if (abs(x) >= 1 << 14 || abs(y) >= 1 << 14) {
		h->bad = true;
		return (struct move){ 0, 0 };
	}
	return (struct move){ (int16_t)y, (int16_t)x };
}

/* Is that part of the tile there already? */
static bool
copy_good(const struct here *h, struct move m)
{
	int w = b_w4[h->k->size] * 4, high = b_h4[h->k->size] * 4;
	int y = h->row * 4 + (m.y >> 3), x = h->col * 4 + (m.x >> 3);
	int bottom = y + high, right = x + w, big = h->v->q.big ? 7 : 6;
	int row, col, from_row, from_col, n;

	if ((m.x & 7) || (m.y & 7))
		return false;
	if (h->colors && w < 8 && h->v->q.sx)
		x -= 4;
	if (h->colors && high < 8 && h->v->q.sy)
		y -= 4;
	if (y < h->top * 4 || x < h->first * 4 || bottom > h->bottom * 4 ||
	    right > h->end * 4)
		return false;
	row = h->row * 4 >> big;
	col = h->col * 4 >> 6;
	from_row = (bottom - 1) >> big;
	from_col = (right - 1) >> 6;
	n = ((h->end - h->first - 1) >> 4) + 1;
	return from_row * n + from_col < row * n + col - 4 && from_row <= row &&
	    from_col < col - 4 + (5 + h->v->q.big) * (row - from_row);
}

static void
copy_read(struct here *h)
{
	struct part *k = h->k;
	int big = h->v->q.big ? 32 : 16;
	struct move m;

	k->moves = true;
	k->way = k->color_way = W_DC;
	k->from[0] = FROM_HERE;
	k->from[1] = FROM_NONE;
	k->filter[0] = k->filter[1] = 3;
	h->mix = BY_HALF;
	moves_find(h, false);
	m = h->moves[0][0];
	if (m.x == 0 && m.y == 0)
		m = h->moves[1][0];
	if (m.x == 0 && m.y == 0) {
		if (h->row - big < h->top)
			m.x = (int16_t)(-(big * 4 + 256) * 8);
		else
			m.y = (int16_t)(-big * 32);
	}
	k->move[0] = move_read(h, m);
	if (!copy_good(h, k->move[0]))
		h->bad = true;
}

static int
count(const struct here *h, int from)
{
	const struct part *a = h->above, *l = h->left;

	return (a != NULL ? (a->from[0] == from) + (a->from[1] == from) : 0) +
	    (l != NULL ? (l->from[0] == from) + (l->from[1] == from) : 0);
}

static int
more_of(int a, int b)
{
	return a < b ? 0 : a == b ? 1 : 2;
}

static bool
back(int from)
{
	return from >= BACK;
}

static bool
one_only(const struct part *p)
{
	return p->from[1] <= FROM_HERE;
}

static int
two_kind(const struct here *h)
{
	const struct part *a = h->above, *l = h->left;

	if (a != NULL && l != NULL) {
		if (one_only(a) && one_only(l))
			return back(a->from[0]) ^ back(l->from[0]);
		if (one_only(a))
			return 2 + (back(a->from[0]) || a->from[0] <=
			    FROM_HERE);
		if (one_only(l))
			return 2 + (back(l->from[0]) || l->from[0] <=
			    FROM_HERE);
		return 4;
	}
	if (a == NULL)
		a = l;
	return a == NULL ? 1 : one_only(a) ? back(a->from[0]) : 3;
}

static int
two_same_kind(const struct here *h)
{
	const struct part *a = h->above, *l = h->left;
	bool a_two = a != NULL && a->from[0] > FROM_HERE && !one_only(a);
	bool l_two = l != NULL && l->from[0] > FROM_HERE && !one_only(l);
	bool a_same = a_two && back(a->from[0]) == back(a->from[1]);
	bool l_same = l_two && back(l->from[0]) == back(l->from[1]);

	if (a != NULL && l != NULL && a->from[0] > FROM_HERE && l->from[0] >
	    FROM_HERE) {
		bool same = back(a->from[0]) == back(l->from[0]);

		if (!a_two && !l_two)
			return 1 + 2 * same;
		if (!a_two)
			return l_same ? 3 + same : 1;
		if (!l_two)
			return a_same ? 3 + same : 1;
		if (!a_same && !l_same)
			return 0;
		if (!a_same || !l_same)
			return 2;
		return 3 + ((a->from[0] == BACK) == (l->from[0] == BACK));
	}
	if (a != NULL && l != NULL)
		return a_two ? 1 + 2 * a_same : l_two ? 1 + 2 * l_same : 2;
	return a_two ? 4 * a_same : l_two ? 4 * l_same : 2;
}

/* Which pictures */
static void
from_read(struct here *h)
{
	const struct picture *f = &h->v->f;
	struct part *k = h->k;
	struct bools *b = &h->b;
	struct odds *o = h->o;
	int n[FROM_ALL], i, first, all, near, far, both_near, both_far, backs;
	int last_alt, backward;

	k->from[1] = FROM_NONE;
	if (k->skip_way) {
		k->from[0] = f->skip_from[0];
		k->from[1] = f->skip_from[1];
		return;
	}
	if (has(h, S_FROM)) {
		k->from[0] = (int8_t)h->v->now->what[k->segment][S_FROM];
		return;
	}
	if (has(h, S_SKIP) || has(h, S_GLOBAL)) {
		k->from[0] = LAST;
		return;
	}
	for (i = LAST; i < FROM_ALL; i++)
		n[i] = count(h, i);
	near = more_of(n[LAST], n[LAST2]);
	far = more_of(n[LAST3], n[GOLDEN]);
	both_near = n[LAST] + n[LAST2];
	both_far = n[LAST3] + n[GOLDEN];
	first = more_of(both_near, both_far);
	backs = n[BACK] + n[ALT2];
	last_alt = more_of(backs, n[ALT]);
	backward = more_of(n[BACK], n[ALT2]);
	all = more_of(both_near + both_far, backs + n[ALT]);

	if (f->two && min(b_w4[k->size], b_h4[k->size]) >= 2 && symbol(b,
	    o->two[two_kind(h)], 2)) {
		if (symbol(b, o->two_kind[two_same_kind(h)], 2)) {
			if (symbol(b, o->two_first[first][0], 2))
				k->from[0] = symbol(b, o->two_first[far][2], 2)
				    ? GOLDEN : LAST3;
			else
				k->from[0] = symbol(b, o->two_first[near][1],
				    2) ? LAST2 : LAST;
			if (symbol(b, o->two_second[last_alt][0], 2))
				k->from[1] = ALT;
			else
				k->from[1] = symbol(b, o->two_second[backward][
				    1], 2) ? ALT2 : BACK;
			return;
		}
		if (symbol(b, o->two_same[all][0], 2)) {
			k->from[0] = BACK;
			k->from[1] = ALT;
			return;
		}
		k->from[0] = LAST;
		if (!symbol(b, o->two_same[more_of(n[LAST2], both_far)][1], 2))
			k->from[1] = LAST2;
		else
			k->from[1] = symbol(b, o->two_same[far][2], 2) ? GOLDEN
			    : LAST3;
		return;
	}
	if (symbol(b, o->one[all][0], 2)) {
		if (symbol(b, o->one[last_alt][1], 2))
			k->from[0] = ALT;
		else
			k->from[0] = symbol(b, o->one[backward][5], 2) ? ALT2 :
			    BACK;
	} else if (symbol(b, o->one[first][2], 2))
		k->from[0] = symbol(b, o->one[far][4], 2) ? GOLDEN : LAST3;
	else
		k->from[0] = symbol(b, o->one[near][3], 2) ? LAST2 : LAST;
}

static int
way_read(struct here *h, bool two)
{
	static const uint8_t kinds[3][5] = { { 0, 1, 1, 1, 1 }, { 1, 2, 3, 4,
	    4 }, { 4, 4, 5, 6, 7 } };

	if (h->k->skip_way)
		return W_NEAREST2;
	if (has(h, S_SKIP) || has(h, S_GLOBAL))
		return W_GLOBAL;
	if (two)
		return W_NEAREST2 + symbol(&h->b, h->o->two_ways[kinds[
		    h->ref_kind >> 1][min(h->new_kind, 4)]], 8);
	if (!symbol(&h->b, h->o->new_move[h->new_kind], 2))
		return W_NEW;
	if (!symbol(&h->b, h->o->zero_move[h->zero_kind], 2))
		return W_GLOBAL;
	return symbol(&h->b, h->o->ref_move[h->ref_kind], 2) ? W_NEAR :
	    W_NEAREST;
}

/* What the two of a pair are */
static int
way_of(int way, int i)
{
	static const uint8_t pairs[8][2] = { { W_NEAREST, W_NEAREST }, { W_NEAR,
	    W_NEAR }, { W_NEAREST, W_NEW }, { W_NEW, W_NEAREST }, { W_NEAR,
	    W_NEW }, { W_NEW, W_NEAR }, { W_GLOBAL, W_GLOBAL }, { W_NEW,
	    W_NEW } };

	return way < W_NEAREST2 ? way : pairs[way - W_NEAREST2][i];
}

static void
moves_read(struct here *h, bool two)
{
	struct part *k = h->k;
	bool near = k->way == W_NEAR || k->way == W_NEAR2 || k->way ==
	    W_NEAR_NEW || k->way == W_NEW_NEAR;
	int at = near, i, way;

	if (near || k->way == W_NEW || k->way == W_NEW2)
		for (i = near; i < near + 2; i++)
			if (h->moves_n > i + 1) {
				if (!symbol(&h->b, h->o->next_move[
				    h->next_kind[i]], 2)) {
					at = i;
					break;
				}
				at = i + 1;
			}
	for (i = 0; i <= two; i++) {
		struct move m;

		way = way_of(k->way, i);
		m = way == W_GLOBAL ? h->global[i] : h->moves[way == W_NEAREST
		    || (way == W_NEW && h->moves_n <= 1) ? 0 : at][i];
		k->move[i] = way == W_NEW ? move_read(h, m) : m;
	}
}

static void
motion_read(struct here *h, bool two)
{
	const struct av1 *v = h->v;
	const struct part *k = h->k;

	h->motion = SIMPLE;
	if (k->skip_way || !v->f.switchable || min(b_w4[k->size],
	    b_h4[k->size]) < 2 || (!v->f.whole && (k->way == W_GLOBAL || k->way
	    == W_GLOBAL2) && v->now->global[k->from[0]].kind > G_MOVE) || two ||
	    k->from[1] == FROM_HERE || !may_overlap(h))
		return;
	samples_find(h);
	if (v->f.whole || h->samples_n == 0 || !v->f.warped || scaled(v,
	    k->from[0]))
		h->motion = symbol(&h->b, h->o->overlap[k->size], 2) ? OVERLAP :
		    SIMPLE;
	else
		h->motion = (uint8_t)symbol(&h->b, h->o->motion[k->size], 3);
}

static int
near_kind(const struct here *h, bool even)
{
	const struct part *p;
	int i, sum = 0;

	for (i = 0; i < 2; i++) {
		if ((p = i ? h->left : h->above) == NULL)
			continue;
		if (!one_only(p))
			sum += even ? p->even : p->masked;
		else if (p->from[0] == ALT)
			sum += even ? 1 : 3;
	}
	return even ? sum : min(sum, 5);
}

static void
mix_read(struct here *h, bool two)
{
	const struct av1 *v = h->v;
	struct part *k = h->k;
	int a, b;

	k->masked = false;
	k->even = true;
	h->mix = BY_HALF;
	if (k->skip_way)
		return;
	if (!two) {
		if (h->mixed)
			h->mix = h->mixed_wedge ? BY_WEDGE : BY_STILL;
		return;
	}
	if (v->q.masked)
		k->masked = symbol(&h->b, h->o->masked[near_kind(h, false)],
		    2);
	if (!k->masked) {
		if (!v->q.distance)
			return;
		a = abs(time_from(v, v->now->hints[k->from[0]], v->now->hint));
		b = abs(time_from(v, v->now->hints[k->from[1]], v->now->hint));
		k->even = symbol(&h->b, h->o->even[(a == b ? 3 : 0) +
		    near_kind(h, true)], 2);
		h->mix = k->even ? BY_HALF : BY_DISTANCE;
		return;
	}
	h->mix = part_wedge[k->size] ? (uint8_t)symbol(&h->b,
	    h->o->mask[k->size], 2) : BY_DIFFERENCE;
	if (h->mix == BY_WEDGE) {
		h->wedge = (uint8_t)symbol(&h->b, h->o->wedge[k->size], 16);
		h->wedge_sign = bit(h);
	} else
		h->mask_sign = bit(h);
}

static int
filter_kind(const struct here *h, int dir)
{
	const struct part *k = h->k, *p;
	int type[2] = { 3, 3 }, i;

	for (i = 0; i < 2; i++)
		if ((p = i ? h->above : h->left) != NULL && (p->from[0] ==
		    k->from[0] || p->from[1] == k->from[0]))
			type[i] = p->filter[dir];
	return (dir * 2 + (k->from[1] > FROM_HERE)) * 4 + (type[0] == type[1] ?
	    type[0] : type[0] == 3 ? type[1] : type[1] == 3 ? type[0] : 3);
}

static void
filter_read(struct here *h)
{
	const struct av1 *v = h->v;
	struct part *k = h->k;
	bool large = min(b_w4[k->size], b_h4[k->size]) >= 2, need = true;
	int i;

	if (v->f.smooth != SMOOTH_ANY) {
		k->filter[0] = k->filter[1] = v->f.smooth;
		return;
	}
	if (k->skip_way || h->motion == WARP)
		need = false;
	else if (large && k->way == W_GLOBAL)
		need = v->now->global[k->from[0]].kind == G_MOVE;
	else if (large && k->way == W_GLOBAL2)
		need = v->now->global[k->from[0]].kind == G_MOVE ||
		    v->now->global[k->from[1]].kind == G_MOVE;
	k->filter[0] = k->filter[1] = 0;
	for (i = 0; need && i <= v->q.two_filters; i++)
		k->filter[i] = (uint8_t)symbol(&h->b, h->o->smooth[filter_kind(
		    h, i)], 3);
	if (!v->q.two_filters)
		k->filter[1] = k->filter[0];
}

static void
moving_read(struct here *h)
{
	const struct av1 *v = h->v;
	struct part *k = h->k;
	bool two;
	int group;

	from_read(h);
	two = k->from[1] > FROM_HERE;
	moves_find(h, two);
	k->way = (uint8_t)way_read(h, two);
	moves_read(h, two);
	if (!k->skip_way && v->q.mixed && !two && k->size >= B8 && k->size <=
	    B32) {
		group = part_group[k->size] - 1;
		h->mixed = symbol(&h->b, h->o->mixed[group], 2);
		if (h->mixed) {
			h->mixed_way = (uint8_t)symbol(&h->b,
			    h->o->mixed_way[group], 4);
			k->from[1] = FROM_HERE;
			h->mixed_wedge = symbol(&h->b, h->o->mixed_wedge[
			    k->size], 2);
			if (h->mixed_wedge)
				h->wedge = (uint8_t)symbol(&h->b, h->o->wedge[
				    k->size], 16);
			h->wedge_sign = false;
		}
	}
	motion_read(h, two);
	mix_read(h, two);
	filter_read(h);
}

static bool
moves_kind(struct here *h)
{
	const struct part *a = h->above, *l = h->left;
	bool a_still = a != NULL && a->from[0] <= FROM_HERE;
	bool l_still = l != NULL && l->from[0] <= FROM_HERE;
	int kind;

	if (h->k->skip_way)
		return true;
	if (has(h, S_FROM))
		return h->v->now->what[h->k->segment][S_FROM] != FROM_HERE;
	if (has(h, S_GLOBAL))
		return true;
	kind = a != NULL && l != NULL ? a_still && l_still ? 3 : a_still ||
	    l_still : 2 * (a_still || l_still);
	return symbol(&h->b, h->o->moves[kind], 2);
}

/* All but its coefficients */
static void
mode_read(struct here *h)
{
	const struct av1 *v = h->v;
	struct part *k = h->k;
	int w = b_w4[k->size], high = b_h4[k->size];

	if (v->f.still) {
		if (v->f.seg_first && v->f.segmented)
			segment_read(h);
		skip_read(h);
		if (!v->f.seg_first && v->f.segmented)
			segment_read(h);
	} else {
		segment_moving(h, true);
		if (v->f.skip_ok && !has(h, S_SKIP) && !has(h, S_FROM) &&
		    !has(h, S_GLOBAL) && min(w, high) >= 2)
			k->skip_way = symbol(&h->b, h->o->skip_way[(h->above !=
			    NULL && h->above->skip_way) + (h->left != NULL &&
			    h->left->skip_way)], 2);
		if (k->skip_way)
			k->skip = true;
		else
			skip_read(h);
		if (!v->f.seg_first)
			segment_moving(h, false);
	}
	h->lossless = v->f.seg_lossless[k->segment];
	cdef_read(h);
	changes_read(h);
	h->read_changes = false;
	memcpy(k->smoothing, h->smoothing, 4);
	if (v->f.still) {
		h->copies = v->f.copies && symbol(&h->b, h->o->copies, 2);
		if (h->copies)
			copy_read(h);
		else
			still_read(h);
		return;
	}
	k->moves = moves_kind(h);
	if (k->moves)
		moving_read(h);
	else
		still_read(h);
}

/* ---- Sizes of transforms ---- */

/* What's above and to the left, in pixels */
static int
tx_above(const struct here *h, int row, int col)
{
	if (row == h->row) {
		const struct part *p;

		if (h->above == NULL)
			return 64;
		p = part_at(h->v, row - 1, col);
		if (p != NULL && p->skip && p->moves)
			return b_w4[p->size] * 4;
	}
	return 1 << h->above_tx[col];
}

static int
tx_left(const struct here *h, int row, int col)
{
	if (col == h->col) {
		const struct part *p;

		if (h->left == NULL)
			return 64;
		p = part_at(h->v, row, col - 1);
		if (p != NULL && p->skip && p->moves)
			return b_h4[p->size] * 4;
	}
	return 1 << h->left_tx[row & 31];
}

static void
tx_keep(struct here *h, int row, int col, int w, int high, int tx)
{
	memset(h->above_tx + col, t_w[tx], (size_t)w);
	memset(h->left_tx + (row & 31), t_h[tx], (size_t)high);
}

static uint8_t *
tx_cell(const struct here *h, int row, int col)
{
	return h->v->tx[0] + (size_t)row * (size_t)h->v->now->cols + col;
}

static void
tx_tree(struct here *h, int row, int col, int tx, int deep)
{
	const struct shot *now = h->v->now;
	int w = 1 << t_w[tx] >> 2, high = 1 << t_h[tx] >> 2, x, y, most, kind;
	int half;

	if (row >= now->rows || col >= now->cols)
		return;
	if (tx != T4 && deep < 2) {
		most = high_bit((uint32_t)min(16, max(b_w4[h->k->size],
		    b_h4[h->k->size])));
		kind = (t_most[tx] != most) * 3 + (4 - most) * 6 + (tx_above(h,
		    row, col) < w * 4) + (tx_left(h, row, col) < high * 4);
		if (symbol(&h->b, h->o->tx_split[kind], 2)) {
			half = tx_half[tx];
			for (y = 0; y < high; y += 1 << t_h[half] >> 2)
				for (x = 0; x < w; x += 1 << t_w[half] >> 2)
					tx_tree(h, row + y, col + x, half, deep
					    + 1);
			return;
		}
	}
	/* The smoothing wants it in the same place. */
	for (y = 0; y < min(high, now->rows - row); y++)
		memset(tx_cell(h, row + y, col), tx, (size_t)min(w, now->cols -
		    col));
	tx_keep(h, row, col, w, high, tx);
	h->k->tx = (uint8_t)tx;
}

static void
tx_read(struct here *h)
{
	static const uint8_t deep[B_SIZES] = { 0, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4,
	    4, 4, 4, 4, 4, 2, 2, 3, 3, 4, 4 };
	struct part *k = h->k;
	int w = b_w4[k->size], high = b_h4[k->size], tx = part_tx[k->size];
	int x, y, a = 0, l = 0, n, kind;

	if (h->lossless)
		tx = T4;
	else if (h->v->f.tx_any && k->size > B4 && k->moves && !k->skip) {
		for (y = 0; y < high; y += 1 << t_h[tx] >> 2)
			for (x = 0; x < w; x += 1 << t_w[tx] >> 2)
				tx_tree(h, h->row + y, h->col + x, tx, 0);
		return;
	} else if (h->v->f.tx_any && k->size > B4 && !(k->skip && k->moves)) {
		if (h->above != NULL)
			a = h->above->moves ? b_w4[h->above->size] * 4 :
			    tx_above(h, h->row, h->col);
		if (h->left != NULL)
			l = h->left->moves ? b_h4[h->left->size] * 4 :
			    tx_left(h, h->row, h->col);
		kind = (a >= 1 << t_w[tx]) + (l >= 1 << t_h[tx]);
		n = symbol(&h->b, h->o->depth[max(deep[k->size], 1) - 1][kind],
		    deep[k->size] > 1 ? 3 : 2);
		while (n-- > 0)
			tx = tx_half[tx];
	}
	tx_keep(h, h->row, h->col, w, high, tx);
	k->tx = (uint8_t)tx;
}

/* ---- What's in it ---- */

static inline bool
is_done(const struct here *h, int plane, int y, int x)
{
	return h->done[plane][y + 1] >> (x + 1) & 1;
}

static void
predict(struct here *h)
{
	static const uint8_t ways[4] = { W_DC, W_V, W_H, W_SMOOTH };
	const struct av1 *v = h->v;
	const struct part *k = h->k;
	int mask = v->q.big ? 31 : 15, row = h->row & mask, col = h->col & mask;
	int plane, sx, sy, w, high, x, y, by_x, by_y, r, c, size;

	for (plane = 0; plane < 1 + 2 * h->colors; plane++) {
		sx = plane > 0 && v->q.sx;
		sy = plane > 0 && v->q.sy;
		size = part_sub[k->size][sx][sy];
		w = b_w4[size];
		high = b_h4[size];
		x = (h->col >> sx) * 4;
		y = (h->row >> sy) * 4;
		if (h->mixed)
			make_still(h, plane, x, y, plane == 0 ? h->left != NULL
			    : h->left_uv, plane == 0 ? h->above != NULL :
			    h->above_uv, is_done(h, plane, (row >> sy) - 1,
			    (col >> sx) + w), is_done(h, plane, (row >> sy) +
			    high, (col >> sx) - 1), ways[h->mixed_way],
			    high_bit((uint32_t)w) + 2, high_bit((uint32_t)high)
			    + 2);
		by_x = b_w4[k->size] * 4 >> sx;
		by_y = b_h4[k->size] * 4 >> sy;
		if (by_x < 4 || by_y < 4) {
			/* A few small ones share their colors. */
			int first_row = h->row >> sy << sy;
			int first_col = h->col >> sx << sx;
			bool still = false;

			for (r = first_row; r <= h->row; r++)
				for (c = first_col; c <= h->col; c++) {
					const struct part *p = r == h->row && c
					    == h->col ? k : part_at(v, r, c);

					still |= p == NULL || p->from[0] ==
					    FROM_HERE;
				}
			if (!still) {
				for (r = 0; r * by_y < high * 4; r++)
					for (c = 0; c * by_x < w * 4; c++)
						make_moved(h, plane, x + c *
						    by_x, y + r * by_y, by_x,
						    by_y, first_row + r,
						    first_col + c);
				continue;
			}
		}
		make_moved(h, plane, x, y, w * 4, high * 4, h->row, h->col);
	}
}

/* x, y: in 4 pixels of that plane; in_x, in_y: in the block */
static void
block_do(struct here *h, int plane, int x, int y, int in_x, int in_y, int tx)
{
	const struct av1 *v = h->v;
	const struct part *k = h->k;
	int sx = plane > 0 && v->q.sx, sy = plane > 0 && v->q.sy, i;
	int w = 1 << t_w[tx] >> 2, high = 1 << t_h[tx] >> 2;
	int cols = v->now->cols, rows = v->now->rows, row, col, way;
	uint64_t is;
	uint8_t *cell;

	if (x >= cols >> sx || y >= rows >> sy)
		return;
	row = y & ((v->q.big ? 31 : 15) >> sy);
	col = x & ((v->q.big ? 31 : 15) >> sx);
	if (!k->moves) {
		if (k->palette[plane > 0])
			make_palette(h, plane, x * 4, y * 4, in_x, in_y, tx);
		else {
			way = plane == 0 ? k->way : k->color_way;
			make_still(h, plane, x * 4, y * 4, in_x > 0 || (plane ==
			    0 ? h->left != NULL : h->left_uv), in_y > 0 ||
			    (plane == 0 ? h->above != NULL : h->above_uv),
			    is_done(h, plane, row - 1, col + w), is_done(h,
			    plane, row + high, col - 1), way == W_LUMA ? W_DC :
			    way, t_w[tx], t_h[tx]);
			if (way == W_LUMA)
				make_from_luma(h, plane, x * 4, y * 4, tx);
		}
		if (plane == 0) {
			h->luma_w = (x + w) * 4;
			h->luma_h = (y + high) * 4;
		}
	}
	if (!k->skip)
		coefs_read(h, plane, x, y, tx);
	is = ((uint64_t)1 << w) - 1;
	for (i = 0; i < high; i++)
		h->done[plane][row + 1 + i] |= is << (col + 1);
	if (plane == 2)
		return;
	cell = v->tx[plane] + (size_t)y * (size_t)cols + x;
	for (i = 0; i < min(high, (rows >> sy) - y); i++, cell += cols)
		memset(cell, tx, (size_t)min(w, (cols >> sx) - x));
}

static void
tree_do(struct here *h, int x, int y, int w, int high)
{
	static const uint8_t sizes[5][5] = { { T4, T4X8, T4X16, 0, 0 }, { T8X4,
	    T8, T8X16, T8X32, 0 }, { T16X4, T16X8, T16, T16X32, T16X64 }, { 0,
	    T32X8, T32X16, T32, T32X64 }, { 0, 0, T64X16, T64X32, T64 } };
	const struct shot *now = h->v->now;
	int tx;

	if (x >= now->cols || y >= now->rows)
		return;
	tx = *tx_cell(h, y, x);
	if (w <= 1 << t_w[tx] >> 2 && high <= 1 << t_h[tx] >> 2)
		block_do(h, 0, x, y, 0, 0, sizes[high_bit((uint32_t)w)][
		    high_bit((uint32_t)high)]);
	else if (w > high) {
		tree_do(h, x, y, w / 2, high);
		tree_do(h, x + w / 2, y, w / 2, high);
	} else if (w < high) {
		tree_do(h, x, y, w, high / 2);
		tree_do(h, x, y + high / 2, w, high / 2);
	} else {
		tree_do(h, x, y, w / 2, high / 2);
		tree_do(h, x + w / 2, y, w / 2, high / 2);
		tree_do(h, x, y + high / 2, w / 2, high / 2);
		tree_do(h, x + w / 2, y + high / 2, w / 2, high / 2);
	}
}

static int
tx_for(const struct here *h, int plane)
{
	int tx;

	if (h->lossless)
		return T4;
	if (plane == 0)
		return h->k->tx;
	tx = part_tx[part_sub[h->k->size][h->v->q.sx][h->v->q.sy]];
	return t_most[tx] < T64 ? tx : tx == T16X64 ? T16X32 : tx == T64X16 ?
	    T32X16 : T32;
}

static void
residual(struct here *h)
{
	const struct av1 *v = h->v;
	const struct part *k = h->k;
	int wide = max(1, b_w4[k->size] >> 4), tall = max(1, b_h4[k->size] >>
	    4);
	int size = wide > 1 || tall > 1 ? B64 : k->size, x, y, cx, cy, plane;
	bool tree = k->moves && !h->lossless;

	if (tree && (k->skip || !v->f.tx_any || k->size == B4)) {
		/* All the same: it's not in the cells yet. */
		for (y = 0; y < min(b_h4[k->size], v->now->rows - h->row); y++)
			memset(tx_cell(h, h->row + y, h->col), k->tx,
			    (size_t)min(b_w4[k->size], v->now->cols - h->col));
	}
	for (cy = 0; cy < tall; cy++)
	    for (cx = 0; cx < wide; cx++)
		for (plane = 0; plane < 1 + 2 * h->colors; plane++) {
			int sx = plane > 0 && v->q.sx;
			int sy = plane > 0 && v->q.sy;
			int sub = part_sub[size][sx][sy], tx = tx_for(h, plane);
			int w = b_w4[sub], high = b_h4[sub];
			int at_x = cx << 4 >> sx, at_y = cy << 4 >> sy;

			if (plane == 0 && tree) {
				tree_do(h, h->col + at_x, h->row + at_y, w,
				    high);
				continue;
			}
			for (y = 0; y < high; y += 1 << t_h[tx] >> 2)
				for (x = 0; x < w; x += 1 << t_w[tx] >> 2)
					block_do(h, plane, (h->col >> sx) +
					    at_x + x, (h->row >> sy) + at_y +
					    y, at_x + x, at_y + y, tx);
		}
}

static void
steps_set(struct here *h)
{
	const struct av1 *v = h->v;
	int q = quant_for(v, h->k->segment, h->quant), i, d = (v->q.depth - 8) /
	    2, level;

	for (i = 0; i < v->q.planes; i++) {
		h->steps[i][0] = dc_steps[d][clip(q + v->f.quants[i][0], 0,
		    255)];
		h->steps[i][1] = ac_steps[d][clip(q + v->f.quants[i][1], 0,
		    255)];
		if (!v->f.weighted)
			continue;
		level = h->lossless ? 15 : v->f.weights[i];
		h->weights[i] = level == 15 ? NULL : all_weights[level][i > 0][
		    0];
	}
}

static void
skipped(struct here *h)
{
	int plane, w = b_w4[h->k->size], high = b_h4[h->k->size], sx, sy, at, n;

	for (plane = 0; plane < 1 + 2 * h->colors; plane++) {
		sx = plane > 0 && h->v->q.sx;
		sy = plane > 0 && h->v->q.sy;
		at = h->col >> sx;
		n = ((h->col + w) >> sx) - at;
		memset(h->above_level[plane] + at, 0, (size_t)n);
		memset(h->above_dc[plane] + at, 0, (size_t)n);
		at = (h->row & 31) >> sy;
		n = (((h->row & 31) + high) >> sy) - at;
		memset(h->left_level[plane] + at, 0, (size_t)n);
		memset(h->left_dc[plane] + at, 0, (size_t)n);
	}
}

static void
block_read(struct here *h, int row, int col, int size)
{
	struct av1 *v = h->v;
	struct shot *now = v->now;
	size_t at = (size_t)row * (size_t)now->cols + (size_t)col;
	int w = b_w4[size], high = b_h4[size], y, x;
	struct part *k = &v->parts[at];

	if (h->bad)
		return;
	*k = (struct part){ .size = (uint8_t)size };
	h->k = k;
	h->row = row;
	h->col = col;
	h->colors = v->q.planes > 1 && !(high == 1 && v->q.sy && !(row & 1)) &&
	    !(w == 1 && v->q.sx && !(col & 1));
	h->above = inside(h, row - 1, col) ? part_at(v, row - 1, col) : NULL;
	h->left = inside(h, row, col - 1) ? part_at(v, row, col - 1) : NULL;
	h->above_uv = h->colors && inside(h, row - 1 - (v->q.sy && high == 1),
	    col);
	h->left_uv = h->colors && inside(h, row, col - 1 - (v->q.sx && w ==
	    1));
	h->copies = h->mixed = h->mixed_wedge = false;
	h->few_way = 5;
	h->motion = SIMPLE;
	h->angle[0] = h->angle[1] = 0;
	mode_read(h);
	if (h->bad)
		return;
	all_picks_read(h);
	tx_read(h);
	if (k->skip)
		skipped(h);
	else
		steps_set(h);
	if (k->moves)
		predict(h);
	w = min(w, now->cols - col);
	high = min(high, now->rows - row);
	for (y = 0; y < high; y++)
		for (x = 0; x < w; x++)
			v->at[at + (size_t)y * (size_t)now->cols + (size_t)x] =
			    k;
	residual(h);
	for (y = 0; y < high; y++)
		memset(now->segments + at + (size_t)y * (size_t)now->cols,
		    k->segment, (size_t)w);
}

/* ---- How they're divided ---- */

enum { WHOLE, ROWS, COLUMNS, SPLIT, ROWS_A, ROWS_B, COLUMNS_A, COLUMNS_B,
	ROWS_4, COLUMNS_4 };

static uint32_t
chance(const uint16_t *o, int i)
{
	return (i == 0 ? 32768u : o[i - 1]) - o[i];
}

static int
split_read(struct here *h, int row, int col, int size, bool rows, bool cols)
{
	const struct part *a = NULL, *l = NULL;
	int deep = high_bit(b_w4[size]), kind;
	uint16_t *o;
	uint32_t sum;

	if (size < B8)
		return WHOLE;
	if (!rows && !cols)
		return SPLIT;
	if (inside(h, row - 1, col))
		a = part_at(h->v, row - 1, col);
	if (inside(h, row, col - 1))
		l = part_at(h->v, row, col - 1);
	kind = (l != NULL && b_h4[l->size] < 1 << deep) * 2 + (a != NULL &&
	    b_w4[a->size] < 1 << deep);
	o = h->o->split[deep - 1][kind];
	if (rows && cols)
		return symbol(&h->b, o, deep == 1 ? 4 : deep == 5 ? 8 : 10);
	sum = chance(o, SPLIT);
	if (deep > 1)
		sum += chance(o, ROWS_A) + chance(o, COLUMNS_A) + (cols ?
		    chance(o, COLUMNS_B) : chance(o, ROWS_B));
	sum += chance(o, cols ? COLUMNS : ROWS);
	if (deep > 1 && deep < 5)
		sum += chance(o, cols ? COLUMNS_4 : ROWS_4);
	return fixed_bool(&h->b, sum) ? SPLIT : cols ? ROWS : COLUMNS;
}

static void
square_read(struct here *h, int row, int col, int size)
{
	const struct av1 *v = h->v;
	int half = b_w4[size] >> 1, quarter = half >> 1, how, sub, split, i;
	bool rows = row + half < v->now->rows, cols = col + half < v->now->cols;

	if (row >= v->now->rows || col >= v->now->cols || h->bad)
		return;
	how = split_read(h, row, col, size, rows, cols);
	sub = part_split[how][size];
	split = part_split[SPLIT][size];
	if (sub >= B_SIZES || part_sub[sub][v->q.sx][v->q.sy] >= B_SIZES) {
		h->bad = true;
		return;
	}
	switch (how) {
	case WHOLE:
		block_read(h, row, col, sub);
		break;
	case ROWS:
		block_read(h, row, col, sub);
		if (rows)
			block_read(h, row + half, col, sub);
		break;
	case COLUMNS:
		block_read(h, row, col, sub);
		if (cols)
			block_read(h, row, col + half, sub);
		break;
	case SPLIT:
		square_read(h, row, col, sub);
		square_read(h, row, col + half, sub);
		square_read(h, row + half, col, sub);
		square_read(h, row + half, col + half, sub);
		break;
	case ROWS_A:
		block_read(h, row, col, split);
		block_read(h, row, col + half, split);
		block_read(h, row + half, col, sub);
		break;
	case ROWS_B:
		block_read(h, row, col, sub);
		block_read(h, row + half, col, split);
		block_read(h, row + half, col + half, split);
		break;
	case COLUMNS_A:
		block_read(h, row, col, split);
		block_read(h, row + half, col, split);
		block_read(h, row, col + half, sub);
		break;
	case COLUMNS_B:
		block_read(h, row, col, sub);
		block_read(h, row, col + half, split);
		block_read(h, row + half, col + half, split);
		break;
	case ROWS_4:
		for (i = 0; i < 4 && row + quarter * i < v->now->rows; i++)
			block_read(h, row + quarter * i, col, sub);
		break;
	default:
		for (i = 0; i < 4 && col + quarter * i < v->now->cols; i++)
			block_read(h, row, col + quarter * i, sub);
	}
}

/* ---- What makes the whole better afterwards ---- */

static int
recentered(int r, int v)
{
	return v > 2 * r ? v : v & 1 ? r - ((v + 1) >> 1) : r + (v >> 1);
}

/* A number from least to most that's probably near to the one before */
static int
near_read(struct here *h, int least, int most, int k, int was)
{
	int n = most - least + 1, r = was - least, at = 0, i = 0, v, size;

	for (;; i++) {
		size = i ? k + i - 1 : k;
		if (n <= at + 3 * (1 << size)) {
			v = below(h, n - at) + at;
			break;
		}
		if (!bit(h)) {
			v = bits(h, size) + at;
			break;
		}
		at += 1 << size;
	}
	v = 2 * r <= n ? recentered(r, v) : n - 1 - recentered(n - 1 - r, v);
	return clip(v + least, least, most);
}

static void
unit_read(struct here *h, int plane, struct restored *u)
{
	static const int8_t least[3] = { -5, -23, -17 }, most[3] = { 10, 8,
	    46 }, share_least[2] = { -96, -32 }, share_most[2] = { 31, 95 };
	int kind = h->v->f.restore[plane], i, j, v;

	u->kind = (uint8_t)(kind == R_WIENER ? symbol(&h->b, h->o->wiener, 2) ?
	    R_WIENER : R_NONE : kind == R_GUIDED ? symbol(&h->b, h->o->guided,
	    2) ? R_GUIDED : R_NONE : symbol(&h->b, h->o->restore, 3));
	if (u->kind == R_WIENER) {
		for (i = 0; i < 2; i++) {
			u->taps[i][0] = 0;
			for (j = plane > 0; j < 3; j++)
				h->taps[plane][i][j] = u->taps[i][j] = (int8_t)
				    near_read(h, least[j], most[j], j + 1,
				    h->taps[plane][i][j]);
		}
	} else if (u->kind == R_GUIDED) {
		u->set = (uint8_t)bits(h, 4);
		for (i = 0; i < 2; i++) {
			/* Some have only one of both. */
			if (i == 0 ? u->set < 10 || u->set > 13 : u->set < 14)
				v = near_read(h, share_least[i], share_most[i],
				    4, h->share[plane][i]);
			else
				v = i == 0 ? 0 : clip(128 - h->share[plane][0],
				    share_least[i], share_most[i]);
			h->share[plane][i] = u->share[i] = (int8_t)v;
		}
	}
}

static void
units_read(struct here *h, int row, int col)
{
	const struct av1 *v = h->v;
	int n = v->q.big ? 32 : 16, plane, x, y;

	if (v->f.copies || !v->f.restored)
		return;
	for (plane = 0; plane < v->q.planes; plane++) {
		int sx = plane > 0 && v->q.sx, sy = plane > 0 && v->q.sy;
		int unit = v->f.unit[plane], top, bottom, left, right;
		int by = 4 >> sx, of = unit;

		if (v->f.restore[plane] == R_NONE)
			continue;
		if (v->f.denom != 8) {
			by *= v->f.denom;
			of *= 8;
		}
		top = (row * (4 >> sy) + unit - 1) / unit;
		bottom = min(v->units_h[plane], ((row + n) * (4 >> sy) + unit -
		    1) / unit);
		left = (col * by + of - 1) / of;
		right = min(v->units_w[plane], ((col + n) * by + of - 1) / of);
		for (y = top; y < bottom; y++)
			for (x = left; x < right; x++)
				unit_read(h, plane, &v->units[plane][y *
				    v->units_w[plane] + x]);
	}
}

/* ---- Tiles ---- */

static void
done_start(struct here *h, int row, int col, int n)
{
	int plane, y;

	for (plane = 0; plane < h->v->q.planes; plane++) {
		int sx = plane > 0 && h->v->q.sx, sy = plane > 0 && h->v->q.sy;
		int w = min((h->end - col) >> sx, (n >> sx) + 1);
		int high = (h->bottom - row) >> sy;

		h->done[plane][0] = ((uint64_t)1 << (w + 1)) - 1;
		for (y = 0; y <= n >> sy; y++)
			h->done[plane][y + 1] = y < high && y < n >> sy;
	}
}

/* False if it's broken */
bool
tile_read(struct here *h, int row, int col, const uint8_t *data, size_t n)
{
	static const int8_t taps[3] = { 3, -7, 15 };
	struct av1 *v = h->v;
	int big = v->q.big ? 32 : 16, i, j, r, c, w;

	if (v->f.weighted)
		pthread_once(&weights_once, weights_make);
	*h->o = *v->now->odds;
	*h->co = *v->now->coef_odds;
	h->top = v->f.row_at[row];
	h->bottom = v->f.row_at[row + 1];
	h->first = v->f.col_at[col];
	h->end = v->f.col_at[col + 1];
	h->quant = v->f.quant;
	h->bad = false;
	bools_start(&h->b, data, n, v->f.fixed_odds);
	memset(h->smoothing, 0, sizeof(h->smoothing));
	for (i = 0; i < 3; i++) {
		h->share[i][0] = -32;
		h->share[i][1] = 31;
		for (j = 0; j < 2; j++)
			memcpy(h->taps[i][j], taps, 3);
		w = (h->end - h->first) >> (i > 0 && v->q.sx);
		c = h->first >> (i > 0 && v->q.sx);
		memset(h->above_level[i] + c, 0, (size_t)w);
		memset(h->above_dc[i] + c, 0, (size_t)w);
	}
	memset(h->above_same + h->first, 0, (size_t)(h->end - h->first));
	for (r = h->top; r < h->bottom && !h->bad; r += big) {
		memset(h->left_level, 0, sizeof(h->left_level));
		memset(h->left_dc, 0, sizeof(h->left_dc));
		memset(h->left_same, 0, sizeof(h->left_same));
		for (c = h->first; c < h->end && !h->bad; c += big) {
			h->read_changes = v->f.quant_change;
			done_start(h, r, c, big);
			units_read(h, r, c);
			square_read(h, r, c, v->q.big ? B128 : B64);
		}
	}
	return !h->bad;
}

/* The odds that it ended with are for the next picture. */
void
tile_odds(struct here *h, struct shot *to)
{
	*to->odds = *h->o;
	*to->coef_odds = *h->co;
}
