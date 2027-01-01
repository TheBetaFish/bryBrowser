/* SPDX-License-Identifier: 0BSD */
/* AV1: what's done with the whole picture once its blocks are there. Sections
 * 7.14 to 7.17 of the specification. */
#include "av1pix.h"

#include <stdlib.h>

static const int16_t wide_taps[64][8] = {
	{ 0, 0, 0, 128, 0, 0, 0, 0 }, { 0, 0, -1, 128, 2, -1, 0, 0 }, { 0, 1,
	-3, 127, 4, -2, 1, 0 }, { 0, 1, -4, 127, 6, -3, 1, 0 }, { 0, 2, -6,
	126, 8, -3, 1, 0 }, { 0, 2, -7, 125, 11, -4, 1, 0 }, { -1, 2, -8, 125,
	13, -5, 2, 0 }, { -1, 3, -9, 124, 15, -6, 2, 0 }, { -1, 3, -10, 123,
	18, -6, 2, -1 }, { -1, 3, -11, 122, 20, -7, 3, -1 }, { -1, 4, -12,
	121, 22, -8, 3, -1 }, { -1, 4, -13, 120, 25, -9, 3, -1 }, { -1, 4,
	-14, 118, 28, -9, 3, -1 }, { -1, 4, -15, 117, 30, -10, 4, -1 }, { -1,
	5, -16, 116, 32, -11, 4, -1 }, { -1, 5, -16, 114, 35, -12, 4, -1 }, {
	-1, 5, -17, 112, 38, -12, 4, -1 }, { -1, 5, -18, 111, 40, -13, 5, -1
	}, { -1, 5, -18, 109, 43, -14, 5, -1 }, { -1, 6, -19, 107, 45, -14, 5,
	-1 }, { -1, 6, -19, 105, 48, -15, 5, -1 }, { -1, 6, -19, 103, 51, -16,
	5, -1 }, { -1, 6, -20, 101, 53, -16, 6, -1 }, { -1, 6, -20, 99, 56,
	-17, 6, -1 }, { -1, 6, -20, 97, 58, -17, 6, -1 }, { -1, 6, -20, 95,
	61, -18, 6, -1 }, { -2, 7, -20, 93, 64, -18, 6, -2 }, { -2, 7, -20,
	91, 66, -19, 6, -1 }, { -2, 7, -20, 88, 69, -19, 6, -1 }, { -2, 7,
	-20, 86, 71, -19, 6, -1 }, { -2, 7, -20, 84, 74, -20, 7, -2 }, { -2,
	7, -20, 81, 76, -20, 7, -1 }, { -2, 7, -20, 79, 79, -20, 7, -2 }, {
	-1, 7, -20, 76, 81, -20, 7, -2 }, { -2, 7, -20, 74, 84, -20, 7, -2 },
	{ -1, 6, -19, 71, 86, -20, 7, -2 }, { -1, 6, -19, 69, 88, -20, 7, -2
	}, { -1, 6, -19, 66, 91, -20, 7, -2 }, { -2, 6, -18, 64, 93, -20, 7,
	-2 }, { -1, 6, -18, 61, 95, -20, 6, -1 }, { -1, 6, -17, 58, 97, -20,
	6, -1 }, { -1, 6, -17, 56, 99, -20, 6, -1 }, { -1, 6, -16, 53, 101,
	-20, 6, -1 }, { -1, 5, -16, 51, 103, -19, 6, -1 }, { -1, 5, -15, 48,
	105, -19, 6, -1 }, { -1, 5, -14, 45, 107, -19, 6, -1 }, { -1, 5, -14,
	43, 109, -18, 5, -1 }, { -1, 5, -13, 40, 111, -18, 5, -1 }, { -1, 4,
	-12, 38, 112, -17, 5, -1 }, { -1, 4, -12, 35, 114, -16, 5, -1 }, { -1,
	4, -11, 32, 116, -16, 5, -1 }, { -1, 4, -10, 30, 117, -15, 4, -1 }, {
	-1, 3, -9, 28, 118, -14, 4, -1 }, { -1, 3, -9, 25, 120, -13, 4, -1 },
	{ -1, 3, -8, 22, 121, -12, 4, -1 }, { -1, 3, -7, 20, 122, -11, 3, -1
	}, { -1, 2, -6, 18, 123, -10, 3, -1 }, { 0, 2, -6, 15, 124, -9, 3, -1
	}, { 0, 2, -5, 13, 125, -8, 2, -1 }, { 0, 1, -4, 11, 125, -7, 2, 0 },
	{ 0, 1, -3, 8, 126, -6, 2, 0 }, { 0, 1, -3, 6, 127, -4, 1, 0 }, { 0,
	1, -2, 4, 127, -3, 1, 0 }, { 0, 0, -1, 2, 128, -1, 0, 0 }
};

/* For two boxes: how large, how strong */
static const uint8_t guide[16][4] = {
	{ 2, 12, 1, 4 }, { 2, 15, 1, 6 }, { 2, 18, 1, 8 }, { 2, 21, 1, 9 }, {
	2, 24, 1, 10 }, { 2, 29, 1, 11 }, { 2, 36, 1, 12 }, { 2, 45, 1, 13 },
	{ 2, 56, 1, 14 }, { 2, 68, 1, 15 }, { 0, 0, 1, 5 }, { 0, 0, 1, 8 }, {
	0, 0, 1, 11 }, { 0, 0, 1, 14 }, { 2, 30, 0, 0 }, { 2, 75, 0, 0 }
};

/* ---- Edges of blocks ---- */

struct levels {
	uint8_t level[8][FROM_ALL][2][4];
	uint8_t limit[64];
};

static int
level_for(const struct av1 *v, const struct part *k, int segment, int from,
    bool moved, int i)
{
	const struct picture *f = &v->f;
	const struct shot *now = v->now;
	int l = f->level[i], by;

	if (k != NULL)
		l += k->smoothing[f->level_many ? i : 0];
	l = clip(l, 0, 63);
	if (f->segmented && now->has[segment] & 1 << (S_SMOOTH + i))
		l = clip(l + now->what[segment][S_SMOOTH + i], 0, 63);
	if (f->level_by) {
		by = now->from_change[from];
		if (from > FROM_HERE)
			by += now->way_change[moved];
		l = clip(l + by * (1 << (l >> 5)), 0, 63);
	}
	return l;
}

static void
levels_set(const struct av1 *v, struct levels *l)
{
	int s, from, m, i, sharp = v->f.sharp, shift = (sharp > 0) + (sharp >
	    4);

	for (s = 0; s < 8; s++)
		for (from = 0; from < FROM_ALL; from++)
			for (m = 0; m < 2; m++)
				for (i = 0; i < 4; i++)
					l->level[s][from][m][i] = (uint8_t)
					    level_for(v, NULL, s, from, m, i);
	for (i = 0; i < 64; i++)
		l->limit[i] = (uint8_t)clip(i >> shift, 1, sharp > 0 ? 9 - sharp
		    : 63);
}

static int
level_of(const struct av1 *v, const struct levels *l, const struct part *k,
    int i)
{
	bool moved = k->way >= W_NEAREST && k->way != W_GLOBAL && k->way !=
	    W_GLOBAL2;
	int from = max(k->from[0], 0);

	return v->f.level_change ? level_for(v, k, k->segment, from, moved, i) :
	    l->level[k->segment][from][moved][i];
}

/* The mean of what's around each: n on each side, those within twice count
 * double */
INLINE void
flatten(shorts *to, const shorts *s, int n, int twice, int shift)
{
	int i, j;

	for (i = -n; i < n; i++) {
		ushorts t = (ushorts)all(1 << shift >> 1);

		for (j = -n; j <= n; j++) {
			ushorts p = (ushorts)s[7 + clip(i + j, -n - 1, n)];

			t += abs(j) <= twice ? p + p : p;
		}
		to[7 + i] = (shorts)(t >> shift);
	}
}

/* s: the 7 before and the 7 behind an edge, for 8 places next to each other;
 * those that aren't used are anything. size: 0, 4, 8 or 16 for 4 each */
INLINE void
smooth_8(shorts *s, const int *level, const int *size, bool color, int depth,
    const uint8_t *limits)
{
#define TWO(a, b) ((shorts){ (int16_t)(a), (int16_t)(a), (int16_t)(a), \
	(int16_t)(a), (int16_t)(b), (int16_t)(b), (int16_t)(b), (int16_t)(b) })
	const int up = depth - 8;
	shorts limit = TWO(limits[level[0]], limits[level[1]]);
	shorts levels = TWO(level[0], level[1]);
	shorts edge = (2 * (levels + 2) + limit) << up;
	shorts high = (levels >> 4) << up, one = all(1 << up);
	shorts is_8 = TWO(-(size[0] >= 8), -(size[1] >= 8));
	shorts is_16 = TWO(-(size[0] >= 16), -(size[1] >= 16));
	shorts on = TWO(-(size[0] > 0), -(size[1] > 0));
	shorts p0 = s[6], p1 = s[5], q0 = s[7], q1 = s[8], flat = { 0 };
	shorts flat2 = { 0 }, dp = apart(p1, p0), dq = apart(q1, q0), sharp;
	shorts f, f1, f2, top = all((1 << (depth - 1)) - 1), least_ = ~top;
	shorts mid = all(1 << (depth - 1)), to[14];
	int most_size = max(size[0], size[1]), i;

	limit <<= up;
	on &= ~((dp > limit) | (dq > limit) | (plus(times(apart(p0, q0),
	    all(2)), apart(p1, q1) >> 1) > edge));
	if (most_size >= 8) {
		on &= ~(is_8 & ((apart(s[4], p1) > limit) | (apart(s[9], q1) >
		    limit)));
		flat = is_8 & ~((dp > one) | (dq > one) | (apart(s[4], p0) >
		    one) | (apart(s[9], q0) > one));
		if (!color) {
			on &= ~(is_8 & ((apart(s[3], s[4]) > limit) |
			    (apart(s[10], s[9]) > limit)));
			flat &= ~((apart(s[3], p0) > one) | (apart(s[10], q0) >
			    one));
		}
	}
	if (!any(on))
		return;
	flat &= on;
	if (most_size >= 16 && any(flat)) {
		flat2 = is_16 & flat;
		for (i = 0; i < 3; i++)
			flat2 &= ~((apart(s[i], p0) > one) | (apart(s[13 - i],
			    q0) > one));
	}
	if (any(on & ~flat)) {
		shorts m = on & ~flat, a = p1 - mid, b = p0 - mid, c = q0 - mid;
		shorts d = q1 - mid;

		sharp = (dp > high) | (dq > high);
#define CUT(v) most(least(v, top), least_)
		f = CUT(a - d) & sharp;
		/* (What's beyond the edge is too large for this, but unused.) */
		f = CUT(plus(f, times(minus(c, b), all(3))));
		f1 = least(f + 4, top) >> 3;
		f2 = least(f + 3, top) >> 3;
		to[7] = either(m, CUT(c - f1) + mid, q0);
		to[6] = either(m, CUT(b + f2) + mid, p0);
		m &= ~sharp;
		f = (f1 + 1) >> 1;
		to[8] = either(m, CUT(d - f) + mid, q1);
		to[5] = either(m, CUT(a + f) + mid, p1);
#undef CUT
	} else {
		to[5] = p1;
		to[6] = p0;
		to[7] = q0;
		to[8] = q1;
	}
	if (any(flat & ~flat2)) {
		shorts m = flat & ~flat2, t[14];

		flatten(t, s, color ? 2 : 3, color ? 1 : 0, 3);
		for (i = color ? 5 : 4; i < (color ? 9 : 10); i++)
			to[i] = either(m, t[i], i > 4 && i < 9 ? to[i] : s[i]);
	} else {
		to[4] = s[4];
		to[9] = s[9];
	}
	if (any(flat2)) {
		shorts t[14];

		flatten(t, s, 6, 1, 4);
		for (i = 1; i < 13; i++)
			s[i] = either(flat2, t[i], i > 3 && i < 10 ? to[i] :
			    s[i]);
		return;
	}
	for (i = color ? 5 : 4; i < (color ? 9 : 10); i++)
		s[i] = to[i];
#undef TWO
}

/* Edges across or down, 8 samples at p */
static void
smooth_at(pix *p, ptrdiff_t stride, bool down, const int *level,
    const int *size, bool color, int depth, const uint8_t *limits)
{
	int n = max(size[0], size[1]), i, reach = n >= 16 ? 7 : n < 8 ? 2 :
	    color ? 3 : 4;
	shorts s[16];

	if (down) {
		for (i = 7 - reach; i < 7 + reach; i++)
			s[i] = load(p + (i - 7) * stride);
		smooth_8(s, level, size, color, depth, limits);
		for (i = 7 - reach; i < 7 + reach; i++)
			store(p + (i - 7) * stride, s[i], 8);
		return;
	}
	if (reach <= 4) {
		for (i = 0; i < 8; i++)
			s[3 + i] = load(p + i * stride - 4);
		exchange(s + 3);
		smooth_8(s, level, size, color, depth, limits);
		exchange(s + 3);
		for (i = 0; i < 8; i++)
			store(p + i * stride - 4, s[3 + i], 8);
	} else {
		shorts a[16];

		for (i = 0; i < 8; i++) {
			a[i] = load(p + i * stride - 8);
			a[i + 8] = load(p + i * stride);
		}
		exchange(a);
		exchange(a + 8);
		smooth_8(a + 1, level, size, color, depth, limits);
		exchange(a);
		exchange(a + 8);
		for (i = 0; i < 8; i++) {
			store(p + i * stride - 8, a[i], 8);
			store(p + i * stride, a[i + 8], 8);
		}
	}
}

/* How far an edge is smoothed: 0 if it isn't. x, y: in 4 samples */
static inline int
edge_size(const struct av1 *v, const struct levels *l, int plane, bool down,
    int x, int y, int sx, int sy, int *level)
{
	const struct shot *now = v->now;
	const uint8_t *tx = v->tx[plane > 0] + (size_t)y * (size_t)now->cols +
	    x;
	int t = *tx, is = down ? t_h[t] : t_w[t], was, at = down ? y : x;
	const struct part *k, *b;
	int row = y << sy | sy, col = x << sx | sx, size;

	if (at & ((1 << is >> 2) - 1))
		return 0;
	k = part_at(v, row, col);
	b = down ? part_at(v, row - (1 << sy), col) : part_at(v, row, col - (1
	    << sx));
	if (k == NULL || b == NULL)
		return 0;
	if (k->skip && k->from[0] > FROM_HERE) {
		size = down ? b_h4[k->size] >> sy : b_w4[k->size] >> sx;
		if (at & (max(size, 1) - 1))
			return 0;
	}
	*level = level_of(v, l, k, plane == 0 ? down : plane + 1);
	if (*level == 0)
		*level = level_of(v, l, b, plane == 0 ? down : plane + 1);
	if (*level == 0)
		return 0;
	t = down ? tx[-now->cols] : tx[-1];
	was = down ? t_h[t] : t_w[t];
	return 1 << min(min(is, was), plane == 0 ? 4 : 3);
}

struct smoothing {
	struct av1 *v;
	struct levels l;
	bool down;
};

/* A band of 64 pixels: rows for the edges across, columns for those down, so
 * that no other band touches the same pixels */
static void
smooth_band(void *arg, int band, int who)
{
	const struct smoothing *s = arg;
	const struct av1 *v = s->v;
	struct shot *now = v->now;
	bool down = s->down;
	int plane, x, y, w, h, sx, sy, x0, y0, xs = down ? 2 : 1, ys = down ? 1
	    : 2;

	(void)who;
	for (plane = 0; plane < v->q.planes; plane++) {
		if (plane > 0 && v->f.level[plane + 1] == 0)
			continue;
		sx = plane > 0 && v->q.sx;
		sy = plane > 0 && v->q.sy;
		w = (((now->w + 3) >> 2) + sx) >> sx;
		h = (((now->h + 3) >> 2) + sy) >> sy;
		x0 = y0 = 1;
		if (down) {
			x0 = band * 16 >> sx;
			w = min(w, (band + 1) * 16 >> sx);
		} else {
			y0 = band * 16 >> sy;
			h = min(h, (band + 1) * 16 >> sy);
		}
		for (y = y0; y < h; y += ys)
			for (x = x0; x < w; x += xs) {
				int level[2] = { 0, 0 }, size[2] = { 0, 0 };

				size[0] = edge_size(v, &s->l, plane, down, x, y,
				    sx, sy, &level[0]);
				if (down ? x + 1 < w : y + 1 < h)
					size[1] = edge_size(v, &s->l, plane,
					    down, x + down, y + !down, sx, sy,
					    &level[1]);
				if (size[0] | size[1])
					smooth_at(now->p[plane] + y * 4 *
					    now->s[plane] + x * 4,
					    now->s[plane], down, level, size,
					    plane > 0, v->q.depth, s->l.limit);
			}
	}
}

static void
smooth(struct av1 *v)
{
	struct smoothing s = { .v = v };

	levels_set(v, &s.l);
	crew_do(v->crew, smooth_band, &s, (v->now->rows + 15) >> 4);
	s.down = true;
	crew_do(v->crew, smooth_band, &s, (v->now->cols + 15) >> 4);
}

/* ---- Rings ---- */

enum { OUTSIDE = 30000, BEFORE = 16 };

#ifdef __SSE2__
/* Along each of the 8 directions. Rows are shifted so that what belongs
 * together is in the same place. */
static inline void
sums_along(const pix *p, ptrdiff_t stride, int shift, int part[8][15])
{
	__m128i v[8], a[8], b[8], t, pairs, back;
	const __m128i zero = _mm_setzero_si128(), one = _mm_set1_epi16(1);
	int16_t out[16];
	int i, j;

	for (i = 0; i < 8; i++)
		a[i] = b[i] = zero;
	for (i = 0; i < 8; i++) {
		v[i] = (__m128i)((load(p + i * stride) >> shift) - 128);
		t = _mm_madd_epi16(v[i], one);
		t = _mm_add_epi32(t, _mm_shuffle_epi32(t, 0x4e));
		t = _mm_add_epi32(t, _mm_shuffle_epi32(t, 0xb1));
		part[2][i] = _mm_cvtsi128_si32(t);
		a[6] = _mm_add_epi16(a[6], v[i]);
	}
#define TO(k, v, by) do { a[k] = _mm_add_epi16(a[k], _mm_slli_si128(v, 2 * \
	(by))); b[k] = _mm_add_epi16(b[k], _mm_srli_si128(v, 16 - 2 * (by))); \
	} while (0)
#define ROW(i) do { \
	TO(0, v[i], i); \
	pairs = _mm_madd_epi16(v[i], one); \
	back = _mm_shuffle_epi32(pairs, 0x1b); \
	TO(1, _mm_packs_epi32(pairs, zero), i); \
	TO(3, _mm_packs_epi32(back, zero), i); \
	back = _mm_shufflelo_epi16(_mm_shufflehi_epi16(_mm_shuffle_epi32(v[i], \
	    0x4e), 0x1b), 0x1b); \
	TO(4, back, i); \
	TO(5, v[i], 3 - (i) / 2); \
	TO(7, v[i], (i) / 2); \
	} while (0)
	ROW(0);
	ROW(1);
	ROW(2);
	ROW(3);
	ROW(4);
	ROW(5);
	ROW(6);
	ROW(7);
#undef ROW
#undef TO
	for (i = 0; i < 8; i++) {
		if (i == 2)
			continue;
		_mm_storeu_si128((__m128i *)out, a[i]);
		_mm_storeu_si128((__m128i *)(out + 8), b[i]);
		for (j = 0; j < (i == 6 ? 8 : i & 1 ? 11 : 15); j++)
			part[i][j] = out[j];
	}
}
#endif

/* Where most lines go in 8 times 8 pixels, and how clear that is */
static int
direction(const pix *p, ptrdiff_t stride, int shift, int *clear)
{
	static const uint16_t div[9] = { 0, 840, 420, 280, 210, 168, 140, 120,
	    105 };
	int part[8][15] = { { 0 } }, cost[8] = { 0 }, i, j, best = 0;
#ifndef __SSE2__
	int x;

	for (i = 0; i < 8; i++, p += stride)
		for (j = 0; j < 8; j++) {
			x = (p[j] >> shift) - 128;
			part[0][i + j] += x;
			part[1][i + j / 2] += x;
			part[2][i] += x;
			part[3][3 + i - j / 2] += x;
			part[4][7 + i - j] += x;
			part[5][3 - i / 2 + j] += x;
			part[6][j] += x;
			part[7][i / 2 + j] += x;
		}
#else
	sums_along(p, stride, shift, part);
#endif
	for (i = 0; i < 8; i++) {
		cost[2] += part[2][i] * part[2][i] * 105;
		cost[6] += part[6][i] * part[6][i] * 105;
	}
	for (j = 0; j < 8; j += 4) {
		for (i = 0; i < 7; i++)
			cost[j] += (part[j][i] * part[j][i] + part[j][14 - i] *
			    part[j][14 - i]) * div[i + 1];
		cost[j] += part[j][7] * part[j][7] * 105;
	}
	for (i = 1; i < 8; i += 2) {
		for (j = 3; j < 8; j++)
			cost[i] += part[i][j] * part[i][j] * 105;
		for (j = 0; j < 3; j++)
			cost[i] += (part[i][j] * part[i][j] + part[i][10 - j] *
			    part[i][10 - j]) * div[2 * j + 2];
	}
	for (i = 1; i < 8; i++)
		if (cost[i] > cost[best])
			best = i;
	*clear = (cost[best] - cost[(best + 4) & 7]) >> 10;
	return best;
}

/* How much another pixel changes it */
INLINE shorts
pulled(shorts d, shorts by, int shift)
{
	shorts s = d >> 15, a = (d ^ s) - s;

	a = least(a, most(by - (a >> shift), (shorts){ 0 }));
	return (a ^ s) - s;
}

INLINE void
ring_block(pix *to, const pix *p, ptrdiff_t stride, int w, int h, int first,
    int second, int damp, int dir, int depth)
{
	static const int8_t ways[8][2][2] = { { { -1, 1 }, { -2, 2 } }, { { 0,
	    1 }, { -1, 2 } }, { { 0, 1 }, { 0, 2 } }, { { 0, 1 }, { 1, 2 } }, {
	    { 1, 1 }, { 2, 2 } }, { { 1, 0 }, { 2, 1 } }, { { 1, 0 }, { 2, 0 }
	    }, { { 1, 0 }, { 2, -1 } } };
	int shift1 = first ? max(0, damp - high_bit((uint32_t)first)) : 0;
	int shift2 = second ? max(0, damp - high_bit((uint32_t)second)) : 0;
	shorts by1 = all(first), by2 = all(second), out = all(OUTSIDE);
	bool odd = first >> (depth - 8) & 1;
	int k, i, y;

	for (y = 0; y < h; y++, to += stride, p += stride) {
		shorts x = load(p), sum = { 0 }, high = x, low = x;

		for (k = 0; k < 2; k++) {
			shorts one = { 0 }, two = { 0 };

			for (i = -2; i <= 2; i += 2) {
				const int8_t *d = ways[(dir + i) & 7][k];
				ptrdiff_t at = d[0] * stride + d[1];
				shorts a = load(p + at), b = load(p - at);
				shorts is;

				low = least(low, least(a, b));
				is = a == out;
				high = most(high, a & ~is);
				a = either(is, x, a);
				is = b == out;
				high = most(high, b & ~is);
				b = either(is, x, b);
				if (i == 0)
					one = pulled(a - x, by1, shift1) +
					    pulled(b - x, by1, shift1);
				else
					two += pulled(a - x, by2, shift2) +
					    pulled(b - x, by2, shift2);
			}
			sum += one * all(odd ? 3 : 4 - 2 * k) + two * all(2 -
			    k);
		}
		sum = x + ((8 + sum + (sum < 0)) >> 4);
		store(to, most(least(sum, high), low), w);
	}
}

/* Outside of the picture there's nothing to look at. */
static void
outside_set(pix *p, ptrdiff_t stride, int w, int h)
{
	int x, y;

	for (y = -2; y < h + 2; y++) {
		pix *row = p + y * stride;

		if (y < 0 || y >= h)
			for (x = -2; x < w + 2; x++)
				row[x] = OUTSIDE;
		else
			row[-2] = row[-1] = row[w] = row[w + 1] = OUTSIDE;
	}
}

static bool
rings_any(const struct av1 *v)
{
	int i;

	for (i = 0; i < 1 << v->f.cdef_bits; i++)
		if (v->f.cdef[0][i][0] | v->f.cdef[0][i][1] | v->f.cdef[1][i][0]
		    | v->f.cdef[1][i][1])
			return v->q.cdef && !v->f.copies && !v->f.lossless;
	return false;
}

struct two {
	struct av1 *v;
	pix *to[3];
	bool rings;
};

/* 64 rows */
static void
rings_band(void *arg, int band, int who)
{
	static const uint8_t ways[2][2][8] = { { { 0, 1, 2, 3, 4, 5, 6, 7 }, {
	    1, 2, 2, 2, 3, 4, 6, 0 } }, { { 7, 0, 2, 4, 5, 6, 6, 6 }, { 0, 1,
	    2, 3, 4, 5, 6, 7 } } };
	const struct two *t = arg;
	const struct av1 *v = t->v;
	struct shot *now = v->now;
	pix *const *to = t->to;
	int plane, row, col, up = v->q.depth - 8, sx, sy, by = (now->cols + 15)
	    >> 4, end = min((band + 1) * 16, now->rows);

	(void)who;
	for (plane = 0; plane < v->q.planes; plane++) {
		ptrdiff_t s = now->s[plane];

		sy = plane > 0 && v->q.sy;
		memcpy(to[plane] - BEFORE + (band * 64 >> sy) * s,
		    now->p[plane] - BEFORE + (band * 64 >> sy) * s,
		    (size_t)((end * 4 >> sy) - (band * 64 >> sy)) * (size_t)s *
		    sizeof(pix));
	}
	if (!t->rings)
		return;
	for (row = band * 16; row < end; row += 2)
	    for (col = 0; col < now->cols; col += 2) {
		int i = v->cdef[(row >> 4) * by + (col >> 4)], dir = -1, clear;
		struct part *const *k = &v->at[(size_t)row * (size_t)now->cols
		    + (size_t)col];
		int first;

		if (i < 0 || (k[0]->skip && k[1]->skip && k[now->cols]->skip &&
		    k[now->cols + 1]->skip))
			continue;
		for (plane = 0; plane < v->q.planes; plane++) {
			const uint8_t *how = v->f.cdef[plane > 0][i];
			ptrdiff_t stride = now->s[plane], at;

			if (how[0] == 0 && how[1] == 0)
				continue;
			sx = plane > 0 && v->q.sx;
			sy = plane > 0 && v->q.sy;
			at = (row * 4 >> sy) * stride + (col * 4 >> sx);
			if (dir < 0 && how[0] > 0)
				dir = direction(now->p[0] + row * 4 * now->s[0]
				    + col * 4, now->s[0], up, &clear);
			first = how[0] << up;
			if (plane == 0 && first > 0) {
				int c = clear >> 6;

				c = c ? min(high_bit((uint32_t)c), 12) : 0;
				first = clear ? (first * (4 + c) + 8) >> 4 : 0;
			}
			if (sx)
				ring_block(to[plane] + at, now->p[plane] + at,
				    stride, 4, 8 >> sy, first, how[1] << up,
				    v->f.cdef_damp + up - 1, how[0] == 0 ? 0 :
				    ways[sx][sy][dir], v->q.depth);
			else
				ring_block(to[plane] + at, now->p[plane] + at,
				    stride, 8, 8 >> sy, first, how[1] << up,
				    v->f.cdef_damp + up - (plane > 0), how[0]
				    == 0 ? 0 : plane == 0 ? dir :
				    ways[sx][sy][dir], v->q.depth);
		}
	    }
}

/* ---- Wider again ---- */

static void
widen(struct av1 *v, pix *const *planes)
{
	struct shot *now = v->now;
	int plane, x, y, top = (1 << v->q.depth) - 1;
	pix *line = xmalloc(((size_t)now->cols * 4 + 24) * sizeof(*line));

	for (plane = 0; plane < v->q.planes; plane++) {
		int sx = plane > 0 && v->q.sx, sy = plane > 0 && v->q.sy;
		int was = (now->w + sx) >> sx, w = (now->wide + sx) >> sx;
		int h = (now->h + sy) >> sy, end = now->cols * 4 >> sx;
		int step = ((was << 14) + w / 2) / w, off = w * step - (was <<
		    14);
		int first = ((-((w - was) * (1 << 13)) + w / 2) / w + 128 - off
		    / 2) & 16383;
		pix *p = planes[plane];

		for (y = 0; y < h; y++, p += now->s[plane]) {
			memcpy(line + 8, p, (size_t)end * sizeof(*p));
			for (x = 0; x < 8; x++) {
				line[x] = p[0];
				line[8 + end + x] = p[end - 1];
			}
			for (x = 0; x < w; x++) {
				int at = first + x * step;

				p[x] = (pix)clip((dot(load(line + 4 + (at >>
				    14)), load(wide_taps[(at & 16383) >> 8])) +
				    64) >> 7, 0, top);
			}
		}
	}
	free(line);
}

/* ---- Back to what it was ---- */

/* Rows of the picture with 3 more on each side; what's above and below the
 * band is from before the rings were removed. */
struct band {
	pix *rows[64 + 6];
	pix *mem;
	int32_t *more;
	int h;
};

static void
by_wiener(const struct band *b, int at, int w, const struct restored *u,
    pix *to, ptrdiff_t stride, int depth, int16_t *mid)
{
	int first = depth == 12 ? 5 : 3, second = 14 - first, x, y, i, pass;
	shorts taps[2][4], low = all(-(1 << (depth + 6 - first)));
	shorts high = all((1 << (depth + 8 - first)) - 1 - (1 << (depth + 6 -
	    first)));
	shorts top = all((1 << depth) - 1);

	for (pass = 0; pass < 2; pass++) {
		int sum = 128;

		for (i = 0; i < 3; i++) {
			taps[pass][i] = all(u->taps[pass][i]);
			sum -= 2 * u->taps[pass][i];
		}
		taps[pass][3] = all(sum);
	}
	/* Both sides have the same factors: add them first. */
	for (y = 0; y < b->h + 6; y++)
		for (x = 0; x < w; x += 8) {
			const pix *p = b->rows[y] + at + x;
			struct wide s = both(sums(load(p - 3) + load(p + 3),
			    load(p - 2) + load(p + 2), taps[1][0], taps[1][1]),
			    sums(load(p - 1) + load(p + 1), load(p), taps[1][2],
			    taps[1][3]));

			store(mid + y * 400 + x, most(least(narrow(s, 1 << first
			    >> 1, first), high), low), 8);
		}
	for (y = 0; y < b->h; y++, to += stride)
		for (x = 0; x < w; x += 8) {
			const int16_t *p = mid + y * 400 + x;
			struct wide s = both(both(sums(load(p), load(p + 2400),
			    taps[0][0], taps[0][0]), sums(load(p + 400), load(p
			    + 2000), taps[0][1], taps[0][1])), both(sums(load(p
			    + 800), load(p + 1600), taps[0][2], taps[0][2]),
			    sums(load(p + 1200), (shorts){ 0 }, taps[0][3],
			    (shorts){ 0 })));

			store(to + x, clipped(narrow(s, 1 << second >> 1,
			    second), top), w - x);
		}
}

/* Of these four, the last ones can be beyond the edge: what comes out of them
 * isn't used, but it can be anything, so it has to be able to go around. */
INLINE ulongs
all_ulong(int v)
{
	return (ulongs)all_long(v);
}

INLINE ulongs
long_load(const int32_t *p)
{
	ulongs v;

	memcpy(&v, p, 16);
	return v;
}

INLINE ulongs
long_times(ulongs a, ulongs b)
{
#ifdef __SSE2__
	__m128i x = _mm_mul_epu32((__m128i)a, (__m128i)b);
	__m128i y = _mm_mul_epu32(_mm_srli_si128((__m128i)a, 4),
	    _mm_srli_si128((__m128i)b, 4));

	return (ulongs)_mm_unpacklo_epi32(_mm_shuffle_epi32(x, 8),
	    _mm_shuffle_epi32(y, 8));
#else
	return a * b;
#endif
}

/* How even boxes of 2 * r + 1 pixels are, and what's their mean. a and b begin
 * one before, in both directions. */
static void
boxes(const struct av1 *v, const struct band *band, int at, int w, int r, int strength, int depth,
    int32_t *a, int32_t *b)
{
	int n = (2 * r + 1) * (2 * r + 1), by = n * n * strength, x, y, i, k;
	int s = ((1 << 20) + by / 2) / by, part = ((1 << 12) + n / 2) / n;
	int up = depth - 8, add2 = 1 << (2 * up) >> 1, add = 1 << up >> 1;
	int32_t sums_[400], squares[400];

	/* With the larger box only each second row counts. */
	for (y = 0; y < band->h + 2; y += r, a += r * 400, b += r * 400) {
		for (x = 0; x < w + 8; x += 8) {
			struct wide sum = { { 0 }, { 0 } }, square = sum;

			for (k = -r; k <= r; k++) {
				shorts p = load(band->rows[y + 2 + k] + at + x -
				    3);

				sum = both(sum, sums(p, (shorts){ 0 }, all(1),
				    (shorts){ 0 }));
				square = both(square, sums(p, (shorts){ 0 }, p,
				    (shorts){ 0 }));
			}
			memcpy(sums_ + x, &sum, sizeof(sum));
			memcpy(squares + x, &square, sizeof(square));
		}
		/* x 0 is one before, and there are 2 more before that. */
		for (x = 0; x < w + 2; x += 4) {
			ulongs sum = long_load(sums_ + x + 2), d, z;
			ulongs square = long_load(squares + x + 2);
			longs p;
			int32_t zs[4];

			for (k = 1; k <= r; k++) {
				sum += long_load(sums_ + x + 2 - k) +
				    long_load(sums_ + x + 2 + k);
				square += long_load(squares + x + 2 - k) +
				    long_load(squares + x + 2 + k);
			}
			d = (sum + add) >> up;
			p = (longs)(long_times((square + add2) >> (2 * up),
			    all_ulong(n)) - long_times(d, d));
			p &= p > 0;
			z = (long_times((ulongs)p, all_ulong(s)) + (1 << 19)) >>
			    20;
			memcpy(zs, &z, sizeof(zs));
			for (i = 0; i < 4; i++)
				zs[i] = v->evens[clip(zs[i], 0, 255)];
			memcpy(a + x, zs, sizeof(zs));
			z = long_times(long_times(all_ulong(256) -
			    long_load(zs), sum), all_ulong(part));
			z = (z + (1 << 11)) >> 12;
			memcpy(b + x, &z, sizeof(z));
		}
	}
}

INLINE ulongs
pixels_4(const pix *p)
{
#ifdef __SSE2__
	return (ulongs)_mm_unpacklo_epi16(_mm_loadl_epi64((const __m128i *)p),
	    _mm_setzero_si128());
#else
	return (ulongs){ p[0], p[1], p[2], p[3] };
#endif
}

/* 6 and 5 of those above and below, or 4 and 3 of all around */
INLINE ulongs
around(const int32_t *p, bool second)
{
	const int s = 400;
	ulongs a = long_load(p - s) + long_load(p + s), b;

	b = long_load(p - s - 1) + long_load(p - s + 1) + long_load(p + s - 1) +
	    long_load(p + s + 1);
	if (second) {
		a += long_load(p - 1) + long_load(p) + long_load(p + 1);
		return ((a + b) << 2) - b;
	}
	return ((a + b) << 2) + (a << 1) + b;
}

static void
by_guide(const struct av1 *a1, const struct band *band, int at, int w, const struct restored *u,
    pix *to, ptrdiff_t stride, int depth, int32_t *mem)
{
	const uint8_t *g = guide[u->set];
	int32_t *a = mem, *b = mem + 66 * 400, *c = b + 66 * 400, *d = c + 66 *
	    400;
	int w0 = u->share[0], w1 = u->share[1], w2 = 128 - w0 - w1, x, y, top =
	    (1 << depth) - 1;

	if (g[0])
		boxes(a1, band, at, w, 2, g[1], depth, a, b);
	if (g[2])
		boxes(a1, band, at, w, 1, g[3], depth, c, d);
	for (y = 0; y < band->h; y++, to += stride) {
		const pix *from = band->rows[y + 3] + at;
		size_t row = (size_t)(y + 1) * 400 + 1;

		for (x = 0; x < w; x += 4) {
			ulongs p = pixels_4(from + x), v, t;
			size_t i = row + (size_t)x;
			int32_t out[4];
			longs all;
			int k;

			v = long_times(p, all_ulong(16 * (w1 + (g[0] ? 0 : w0) +
			    (g[2] ? 0 : w2))));
			if (g[0] && y % 2 == 0) {
				t = long_times(around(a + i, false), p) +
				    around(b + i, false);
				v += long_times((t + 256) >> 9, all_ulong(w0));
			} else if (g[0]) {
#define ROW(q) (((long_load(q - 1) + long_load(q) + long_load(q + 1)) * 5) + \
	long_load(q))
				t = long_times(ROW(a + i), p) + ROW(b + i);
				v += long_times((t + 128) >> 8, all_ulong(w0));
#undef ROW
			}
			if (g[2]) {
				t = long_times(around(c + i, true), p) +
				    around(d + i, true);
				v += long_times((t + 256) >> 9, all_ulong(w2));
			}
			all = (longs)(v + 1024) >> 11;
			memcpy(out, &all, sizeof(out));
			for (k = 0; k < min(4, w - x); k++)
				to[x + k] = (pix)clip(out[k], 0, top);
		}
	}
}

/* to: what there's to see in the end, with what was before the rings went in
 * it; from: without them */
struct restoring {
	struct av1 *v;
	pix *const *from, *const *to;
	size_t stride;
	pix *near[3];	/* the 4 lines around where two of them meet */
	struct band all[CREW_MOST];
};

/* Rows from top on, up to end, of 64 that begin 8 further up */
static void
restore_band(void *arg, int n, int who)
{
	struct restoring *r = arg;
	struct band *b = &r->all[who];
	const struct av1 *v = r->v;
	const struct shot *now = v->now;
	int plane, x, i, j;

	if (b->mem == NULL) {
		b->mem = xcalloc((64 + 6) * r->stride, sizeof(*b->mem));
		b->more = xmalloc(4 * 66 * 400 * sizeof(*b->more));
	}
	for (plane = 0; plane < v->q.planes; plane++) {
		int sx = plane > 0 && v->q.sx, sy = plane > 0 && v->q.sy;
		int w = (now->wide + sx) >> sx, h = (now->h + sy) >> sy;
		int start = (64 * n - 8) >> sy, stop = start + (64 >> sy);
		int top = max(start, 0), end = min(h, stop), row, unit =
		    v->f.unit[plane];
		const pix *from = r->from[plane];
		pix *to = r->to[plane];
		ptrdiff_t s = now->s[plane];

		if (top >= h)
			continue;
		if (v->f.restore[plane] == R_NONE) {
			for (i = top; i < end; i++)
				memcpy(to + i * s, from + i * s, (size_t)w *
				    sizeof(pix));
			continue;
		}
		b->h = end - top;
		for (i = 0; i < b->h + 6; i++) {
			int l = clip(top + i - 3, 0, h - 1);
			pix *out = b->mem + (size_t)i * r->stride + 8;
			const pix *p = from + l * s;

			if (l < start)
				p = r->near[plane] + (size_t)((n - 1) * 4 +
				    max(l - start + 2, 0)) * r->stride;
			else if (l >= stop)
				p = r->near[plane] + (size_t)(n * 4 + 2 + min(l
				    - stop, 1)) * r->stride;
			b->rows[i] = out;
			memcpy(out, p, (size_t)w * sizeof(*p));
			for (x = 1; x < 4; x++) {
				out[-x] = p[0];
				out[w - 1 + x] = p[w - 1];
			}
		}
		row = min(v->units_h[plane] - 1, (top + (8 >> sy)) / unit);
		for (i = 0; i < v->units_w[plane]; i++) {
			const struct restored *u = &v->units[plane][row *
			    v->units_w[plane] + i];
			int last = i + 1 == v->units_w[plane] ? w : (i + 1) *
			    unit;
			pix *out = to + top * s + i * unit;

			x = i * unit;
			if (u->kind == R_WIENER)
				by_wiener(b, x, last - x, u, out, s, v->q.depth,
				    (int16_t *)b->more);
			else if (u->kind == R_GUIDED)
				by_guide(v, b, x, last - x, u, out, s, v->q.depth,
				    b->more);
			else
				for (j = 0; j < b->h; j++)
					memcpy(out + j * s, b->rows[j + 3] + x,
					    (size_t)(last - x) * sizeof(*out));
		}
	}
}

static void
restore(struct av1 *v, pix *const *from, pix *const *to)
{
	const struct shot *now = v->now;
	struct restoring r = { .v = v, .from = from, .to = to };
	int plane, i, k, n = (now->h + 8 + 63) >> 6;

	r.stride = (size_t)now->wide + 32;
	for (plane = 0; plane < v->q.planes; plane++) {
		int sx = plane > 0 && v->q.sx, sy = plane > 0 && v->q.sy;
		int h = (now->h + sy) >> sy, l;

		if (v->f.restore[plane] == R_NONE)
			continue;
		r.near[plane] = xmalloc((size_t)n * 4 * r.stride * sizeof(pix));
		for (i = 0; i < n; i++)
			for (k = 0; k < 4; k++) {
				l = ((64 * i + 56) >> sy) + k - 2;
				if (l < h)
					memcpy(r.near[plane] + (size_t)(i * 4 +
					    k) * r.stride, to[plane] + l *
					    now->s[plane], (size_t)((now->wide +
					    sx) >> sx) * sizeof(pix));
			}
	}
	crew_do(v->crew, restore_band, &r, n);
	for (i = 0; i < 3; i++)
		free(r.near[i]);
	for (i = 0; i < CREW_MOST; i++) {
		free(r.all[i].mem);
		free(r.all[i].more);
	}
}

void
av1_after(struct av1 *v)
{
	struct shot *now = v->now;
	bool wide = now->wide != now->w;
	struct two t = { .v = v, .rings = rings_any(v) };
	int i;

	if (v->f.level[0] || v->f.level[1])
		smooth(v);
	if (t.rings || v->f.restored) {
		if (v->second_room != now->room) {
			free(v->second);
			v->second = xcalloc(now->room, sizeof(pix));
			v->second_room = now->room;
		}
		for (i = 0; i < v->q.planes; i++) {
			t.to[i] = v->second + (now->p[i] - now->mem);
			if (t.rings)
				outside_set(now->p[i], now->s[i], now->cols * 4
				    >> (i > 0 && v->q.sx), now->rows * 4 >> (i >
				    0 && v->q.sy));
		}
		crew_do(v->crew, rings_band, &t, (now->rows + 15) >> 4);
		if (wide && v->f.restored)
			widen(v, t.to);
	}
	if (t.rings && !v->f.restored) {
		pix *mem = now->mem;

		for (i = 0; i < 3; i++)
			now->p[i] = t.to[i];
		now->mem = v->second;
		v->second = mem;
	}
	if (wide)
		widen(v, now->p);
	if (v->f.restored)
		restore(v, t.to, now->p);
}
