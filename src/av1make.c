/* SPDX-License-Identifier: 0BSD */
/* AV1: makes blocks out of what's around them or earlier pictures. Section 7.11
 * of the specification. */
#include "av1pix.h"
#include "av1maketab.h"

#include <stdlib.h>

/* For 4 pixels, 8, 16, 32 and 64: how much the near side counts */
static const uint8_t soft[124] = {
	255, 149, 85, 64, 255, 197, 146, 105, 73, 50, 37, 32, 255, 225, 196,
	170, 145, 123, 102, 84, 68, 54, 43, 33, 26, 20, 17, 16, 255, 240, 225,
	210, 196, 182, 169, 157, 145, 133, 122, 111, 101, 92, 83, 74, 66, 59,
	52, 45, 39, 34, 29, 25, 21, 17, 14, 12, 10, 9, 8, 8, 255, 248, 240,
	233, 225, 218, 210, 203, 196, 189, 182, 176, 169, 163, 156, 150, 144,
	138, 133, 127, 121, 116, 111, 106, 101, 96, 91, 86, 82, 77, 73, 69,
	65, 61, 57, 54, 50, 47, 44, 41, 38, 35, 32, 29, 27, 25, 22, 20, 18,
	16, 15, 13, 12, 10, 9, 8, 7, 6, 6, 5, 5, 4, 4, 4
};

/* ---- From what's above and to the left ---- */

/* Everywhere one value */
static void
fill(pix *to, ptrdiff_t stride, int w, int h, int v)
{
	shorts all_v = all(v);
	int x, y;

	for (y = 0; y < h; y++, to += stride)
		for (x = 0; x < w; x += 8)
			store(to + x, all_v, w - x);
}

static void
paeth(pix *to, ptrdiff_t stride, int w, int h, const pix *up, const pix *left)
{
	int corner = up[-1], x, y;

	for (y = 0; y < h; y++, to += stride) {
		shorts l = all(left[y]), c = all(corner), by = all(left[y] -
		    corner);
		shorts by_c = all(left[y] - 2 * corner);

		for (x = 0; x < w; x += 8) {
			shorts u = load(up + x), zero = { 0 };
			shorts to_l = minus(u, c), to_u = by;
			shorts to_c = plus(u, by_c), is_l, is_u;

			to_l = most(to_l, minus(zero, to_l));
			to_u = most(to_u, minus(zero, to_u));
			to_c = most(to_c, minus(zero, to_c));
			is_l = ~((to_l > to_u) | (to_l > to_c));
			is_u = ~(to_u > to_c);
			store(to + x, (l & is_l) | (~is_l & ((u & is_u) | (c &
			    ~is_u))), w - x);
		}
	}
}

static void
smooth(pix *to, ptrdiff_t stride, int wl, int hl, int way, const pix *up,
    const pix *left)
{
	const uint8_t *across = soft + (1 << wl) - 4, *down = soft + (1 << hl) -
	    4;
	int w = 1 << wl, h = 1 << hl, x, y, l, u;

	for (y = 0; y < h; y++, to += stride)
		for (x = 0; x < w; x++) {
			l = across[x] * left[y] + (256 - across[x]) * up[w - 1];
			u = down[y] * up[x] + (256 - down[y]) * left[h - 1];
			to[x] = (pix)(way == W_SMOOTH ? (l + u + 256) >> 9 :
			    ((way == W_SMOOTH_V ? u : l) + 128) >> 8);
		}
}

static void
by_filter(pix *to, ptrdiff_t stride, int w, int h, int way, const pix *up,
    const pix *left, int top)
{
	int x, y, i, j, sum, p[7];

	for (y = 0; y < h; y += 2, up = to + stride, to += 2 * stride)
		for (x = 0; x < w; x += 4) {
			for (i = 1; i < 5; i++)
				p[i] = up[x + i - 1];
			p[0] = x > 0 ? up[x - 1] : y > 0 ? left[y - 1] :
			    up[-1];
			p[5] = x > 0 ? to[x - 1] : left[y];
			p[6] = x > 0 ? to[stride + x - 1] : left[y + 1];
			for (i = 0; i < 8; i++) {
				for (sum = j = 0; j < 7; j++)
					sum += still_taps[way][i][j] * p[j];
				to[(i >> 2) * stride + x + (i & 3)] = (pix)clip(
				    (int)rounded(sum, 4), 0, top);
			}
		}
}

static bool
is_smooth(const struct part *p, bool color)
{
	int way;

	if (p == NULL || (color && p->from[0] > FROM_HERE))
		return false;
	way = color ? p->color_way : p->way;
	return way >= W_SMOOTH && way <= W_SMOOTH_H;
}

static bool
smooth_near(const struct here *h, bool color)
{
	const struct av1 *v = h->v;
	int sx = color && v->q.sx, sy = color && v->q.sy;

	if (!color)
		return is_smooth(h->above, false) || is_smooth(h->left, false);
	return (h->above_uv && is_smooth(part_at(v, h->row - 1 - (sy && h->row &
	    1), h->col + (sx && !(h->col & 1))), true)) || (h->left_uv &&
	    is_smooth(part_at(v, h->row + (sy && !(h->row & 1)), h->col - 1 -
	    (sx && h->col & 1)), true));
}

static int
strength(int size, bool smooth, int d)
{
	d = abs(d);
	if (smooth) {
		if (size <= 8)
			return (d >= 40) + (d >= 64);
		if (size <= 16)
			return (d >= 20) + (d >= 48);
		return size > 24 || d >= 4 ? 3 : 0;
	}
	if (size <= 8)
		return d >= 56;
	if (size <= 16)
		return d >= 40;
	if (size <= 24)
		return (d >= 8) + (d >= 16) + (d >= 32);
	return size > 32 ? 3 : 1 + (d >= 4) + (d >= 32);
}

/* p[-1] is the first of n. */
static void
edge_filter(pix *p, int n, int how)
{
	static const uint8_t taps[3][3] = { { 0, 4, 8 }, { 0, 5, 6 }, { 2, 4,
	    4 } };
	const uint8_t *t;
	pix was[160 + 4];
	int i;

	if (how == 0 || n < 2)
		return;
	t = taps[how - 1];
	memcpy(was + 2, p - 1, (size_t)n * sizeof(*p));
	was[0] = was[1] = was[2];
	was[n + 2] = was[n + 3] = was[n + 1];
	for (i = 1; i < n; i++)
		p[i - 1] = (pix)((t[0] * (was[i] + was[i + 4]) + t[1] * (was[i +
		    1] + was[i + 3]) + t[2] * was[i + 2] + 8) >> 4);
}

/* Twice as many */
static void
edge_double(pix *p, int n, int top)
{
	int was[32], i;

	was[0] = p[-1];
	for (i = -1; i < n; i++)
		was[i + 2] = p[i];
	was[n + 2] = p[n - 1];
	p[-2] = (pix)was[0];
	for (i = 0; i < n; i++) {
		p[2 * i - 1] = (pix)clip((9 * (was[i + 1] + was[i + 2]) -
		    was[i] - was[i + 3] + 8) >> 4, 0, top);
		p[2 * i] = (pix)was[i + 2];
	}
}

static inline int
between(const pix *p, int at, int by)
{
	return (p[at] * (32 - by) + p[at + 1] * by + 16) >> 5;
}

/* From one edge only; its last is at end. */
static void
slanted(pix *to, ptrdiff_t stride, int w, int h, const pix *p, int d,
    bool twice, int end)
{
	int x, y, at, by;

	for (y = 0; y < h; y++, to += stride) {
		at = (y + 1) * d >> (6 - twice);
		by = ((y + 1) * d << twice) >> 1 & 31;
		if (twice) {
			for (x = 0; x < w; x++, at += 2)
				to[x] = at < end ? (pix)between(p, at, by) :
				    p[end];
			continue;
		}
		for (x = 0; x < w; x += 8, at += 8)
			store(to + x, narrow(sums(load(p + min(at, end)),
			    load(p + min(at, end) + 1), all(32 - by), all(by)),
			    16, 5), w - x);
	}
}

static void
directed(struct here *h, int plane, int x, int y, bool has_left, bool has_up,
    int way, int w, int high, pix *up, pix *left)
{
	static const uint8_t angles[8] = { 90, 180, 45, 135, 113, 157, 203,
	    67 };
	const struct av1 *v = h->v;
	ptrdiff_t stride = v->now->s[plane];
	pix *to = v->now->p[plane] + y * stride + x, turned[64 * 64];
	int angle = angles[way - W_V] + 3 * h->angle[plane > 0], i, j, dx, dy;
	int cols = v->now->cols * 4, rows = v->now->rows * 4, size = w + high;
	int top = (1 << v->q.depth) - 1, at, by;
	bool up_twice = false, left_twice = false, soft_near;

	if (angle == 90) {
		for (i = 0; i < high; i++, to += stride)
			memcpy(to, up, (size_t)w * sizeof(*to));
		return;
	}
	if (angle == 180) {
		for (i = 0; i < high; i++, to += stride)
			fill(to, stride, w, 1, left[i]);
		return;
	}
	if (plane > 0) {
		cols >>= v->q.sx;
		rows >>= v->q.sy;
	}
	if (v->q.edges) {
		soft_near = smooth_near(h, plane > 0);
		if (angle > 90 && angle < 180 && size >= 24)
			up[-1] = left[-1] = (pix)((left[0] * 5 + up[-1] * 6 +
			    up[0] * 5 + 8) >> 4);
		if (has_up)
			edge_filter(up, min(w, cols - x) + (angle < 90 ? high :
			    0) + 1, strength(size, soft_near, angle - 90));
		if (has_left)
			edge_filter(left, min(high, rows - y) + (angle > 180 ?
			    w : 0) + 1, strength(size, soft_near, angle - 180));
		if (size <= (soft_near ? 8 : 16)) {
			up_twice = abs(angle - 90) < 40;
			left_twice = abs(angle - 180) < 40;
		}
		if (up_twice)
			edge_double(up, w + (angle < 90 ? high : 0), top);
		if (left_twice)
			edge_double(left, high + (angle > 180 ? w : 0), top);
	}
	/* Behind the end it goes on with the same. */
	if (angle < 90) {
		at = (size - 1) << up_twice;
		for (i = 1; i < 18; i++)
			up[at + i] = up[at];
		slanted(to, stride, w, high, up, slope[angle], up_twice, at);
		return;
	}
	if (angle > 180) {
		at = (size - 1) << left_twice;
		for (i = 1; i < 18; i++)
			left[at + i] = left[at];
		slanted(turned, 64, high, w, left, slope[270 - angle],
		    left_twice, 2 * size);
		for (i = 0; i < high; i++, to += stride)
			for (j = 0; j < w; j++)
				to[j] = turned[j * 64 + i];
		return;
	}
	dx = slope[180 - angle];
	dy = slope[angle - 90];
	for (i = 0; i < high; i++, to += stride)
		for (j = 0; j < w; j++) {
			at = j * 64 - (i + 1) * dx;
			by = at * (1 + up_twice) >> 1 & 31;
			at >>= 6 - up_twice;
			if (at >= -(1 << up_twice)) {
				to[j] = (pix)between(up, at, by);
				continue;
			}
			at = i * 64 - (j + 1) * dy;
			by = at * (1 + left_twice) >> 1 & 31;
			at >>= 6 - left_twice;
			to[j] = (pix)between(left, at, by);
		}
}

void
make_still(struct here *h, int plane, int x, int y, bool has_left, bool has_up,
    bool up_right, bool below_left, int way, int wl, int hl)
{
	const struct av1 *v = h->v;
	ptrdiff_t stride = v->now->s[plane];
	pix *to = v->now->p[plane] + y * stride + x;
	pix ups[16 + 128 + 32], lefts[16 + 128 + 32], *up = ups + 16;
	pix *left = lefts + 16;
	int w = 1 << wl, high = 1 << hl, half = 1 << (v->q.depth - 1), i, n;
	int cols = v->now->cols * 4, rows = v->now->rows * 4, sum = 0;
	bool filter = plane == 0 && h->few_way < 5;

	if (plane > 0) {
		cols >>= v->q.sx;
		rows >>= v->q.sy;
	}
	if (way == W_DC && !filter) {
		if (has_up)
			for (i = 0; i < w; i++)
				sum += to[min(i, cols - x - 1) - stride];
		if (has_left)
			for (i = 0; i < high; i++)
				sum += to[min(i, rows - y - 1) * stride - 1];
		n = (has_up ? w : 0) + (has_left ? high : 0);
		fill(to, stride, w, high, n == 0 ? half : (sum + n / 2) / n);
		return;
	}
	if (has_up) {
		n = min(cols - x, up_right ? min(2 * w, w + high) : w);
		memcpy(up, to - stride, (size_t)n * sizeof(*up));
	} else {
		up[0] = (pix)(has_left ? to[-1] : half - 1);
		n = 1;
	}
	for (i = n; i < w + high + 1; i++)
		up[i] = up[n - 1];
	if (has_left) {
		n = min(rows - y, below_left ? min(2 * high, w + high) : high);
		for (i = 0; i < n; i++)
			left[i] = to[i * stride - 1];
	} else {
		left[0] = (pix)(has_up ? to[-stride] : half + 1);
		n = 1;
	}
	for (i = n; i < w + high + 1; i++)
		left[i] = left[n - 1];
	up[-1] = left[-1] = (pix)(has_up ? to[has_left ? -stride - 1 : -stride]
	    : has_left ? to[-1] : half);
	if (filter)
		by_filter(to, stride, w, high, h->few_way, up, left, 2 * half -
		    1);
	else if (way == W_PAETH)
		paeth(to, stride, w, high, up, left);
	else if (way >= W_SMOOTH)
		smooth(to, stride, wl, hl, way, up, left);
	else
		directed(h, plane, x, y, has_left, has_up, way, w, high, up,
		    left);
}

void
make_palette(struct here *h, int plane, int x, int y, int x4, int y4, int tx)
{
	ptrdiff_t stride = h->v->now->s[plane];
	pix *to = h->v->now->p[plane] + y * stride + x;
	const uint8_t *p = h->picks[plane > 0] + y4 * 4 * 64 + x4 * 4;
	int i, j;

	for (i = 0; i < 1 << t_h[tx]; i++, to += stride, p += 64)
		for (j = 0; j < 1 << t_w[tx]; j++)
			to[j] = h->palette[plane][p[j]];
}

/* Colors often change where the brightness does. */
void
make_from_luma(struct here *h, int plane, int x, int y, int tx)
{
	const struct shot *now = h->v->now;
	int sx = h->v->q.sx, sy = h->v->q.sy, w = 1 << t_w[tx], i, j, sum = 0;
	int high = 1 << t_h[tx], share = h->shares[plane - 1], n, mean;
	ptrdiff_t stride = now->s[plane], ls = now->s[0];
	pix *to = now->p[plane] + y * stride + x, *l = h->luma;
	int top = (1 << h->v->q.depth) - 1;

	for (i = 0; i < high; i++, l += w) {
		const pix *p = now->p[0] + min((y + i) << sy, h->luma_h - (1 <<
		    sy)) * ls + (x << sx);

		n = clip((h->luma_w >> sx) - x, 1, w);
		for (j = 0; j < n; j++, p += 1 << sx) {
			int s = p[0];

			if (sx)
				s += p[1];
			if (sy)
				s += p[ls] + p[ls + 1];
			sum += l[j] = (pix)(s << (3 - sx - sy));
		}
		for (; j < w; j++)
			sum += l[j] = l[n - 1];
	}
	mean = (int)rounded(sum, t_w[tx] + t_h[tx]);
	for (i = 0, l = h->luma; i < high; i++, to += stride, l += w)
		for (j = 0; j < w; j++) {
			int d = share * (l[j] - mean);

			d = d < 0 ? -((-d + 32) >> 6) : (d + 32) >> 6;
			to[j] = (pix)clip(to[j] + d, 0, top);
		}
}

/* ---- From other pictures ---- */

/* What two are mixed from is 8192 less than it should be: that way it fits
 * into 16 bits. */
enum { LIFT = 8192, LINE = 136 };

struct taps {
	shorts t[8];			/* for 8 bits only half of it */
	bool four;			/* the others are 0 */
};

static void
taps_set(struct taps *t, const int16_t *from, bool half)
{
	int i;

	for (i = 0; i < 8; i++)
		t->t[i] = all(from[i] >> half);
	t->four = (from[0] | from[1] | from[6] | from[7]) == 0;
}

INLINE shorts
short_sum(const pix *p, ptrdiff_t by, const struct taps *t, bool four)
{
	shorts s = times(load(p + 2 * by), t->t[2]);

	s = plus(s, times(load(p + 3 * by), t->t[3]));
	s = plus(s, times(load(p + 4 * by), t->t[4]));
	s = plus(s, times(load(p + 5 * by), t->t[5]));
	if (four)
		return s;
	s = plus(s, times(load(p), t->t[0]));
	s = plus(s, times(load(p + by), t->t[1]));
	s = plus(s, times(load(p + 6 * by), t->t[6]));
	return plus(s, times(load(p + 7 * by), t->t[7]));
}

INLINE struct wide
long_sum(const void *from, ptrdiff_t by, const struct taps *t, bool four)
{
	const pix *p = from;
	struct wide s = both(sums(load(p + 2 * by), load(p + 3 * by), t->t[2],
	    t->t[3]), sums(load(p + 4 * by), load(p + 5 * by), t->t[4],
	    t->t[5]));

	if (four)
		return s;
	s = both(s, sums(load(p), load(p + by), t->t[0], t->t[1]));
	return both(s, sums(load(p + 6 * by), load(p + 7 * by), t->t[6],
	    t->t[7]));
}

/* One direction, from short ones */
INLINE void
short_rows(int16_t *to, ptrdiff_t ts, const pix *p, ptrdiff_t ps, int w, int h,
    ptrdiff_t by, const struct taps *t, bool four, int add, int shift, int top)
{
	shorts a = all(add), m = all(top), lift = all(LIFT), s;
	int x;

	for (; h > 0; h--, to += ts, p += ps)
		for (x = 0; x < w; x += 8) {
			s = plus(short_sum(p + x, by, t, four), a) >> shift;
			if (top > 0)
				s = clipped(s, m);
			else if (top < 0)
				s = minus(s, lift);
			store(to + x, s, w - x);
		}
}

/* top: the largest sample; 0: they're used for the other direction; -1: two are
 * mixed */
INLINE void
long_rows(int16_t *to, ptrdiff_t ts, const void *from, ptrdiff_t ps, int w,
    int h, ptrdiff_t by, const struct taps *t, bool four, int shift, int top)
{
	const int16_t *p = from;
	int add = (1 << shift >> 1) - (top < 0 ? LIFT << shift : 0), x;
	shorts m = all(top), s;

	for (; h > 0; h--, to += ts, p += ps)
		for (x = 0; x < w; x += 8) {
			s = narrow(long_sum(p + x, by, t, four), add, shift);
			store(to + x, top > 0 ? clipped(s, m) : s, w - x);
		}
}

static void
one_way(int16_t *to, ptrdiff_t ts, const pix *p, ptrdiff_t ps, int w, int h,
    ptrdiff_t by, const struct taps *t, int shift, int top, bool eight)
{
	p -= 3 * by;
	if (!eight) {
		if (t->four)
			long_rows(to, ts, p, ps, w, h, by, t, true, shift, top);
		else
			long_rows(to, ts, p, ps, w, h, by, t, false, shift,
			    top);
	} else if (t->four)
		short_rows(to, ts, p, ps, w, h, by, t, true, 1 << (shift - 1) >>
		    1, shift - 1, top);
	else
		short_rows(to, ts, p, ps, w, h, by, t, false, 1 << (shift - 1)
		    >> 1, shift - 1, top);
}

/* w times h pixels from p on. across, down: NULL if that's just the pixel */
static void
unscaled(struct here *h, int16_t *to, ptrdiff_t ts, const pix *p, ptrdiff_t ps,
    int w, int high, const int16_t *across, const int16_t *down, bool two)
{
	int depth = h->v->q.depth, first = depth == 12 ? 5 : 3, x, y;
	int second = two ? 7 : 14 - first, top = two ? -1 : (1 << depth) - 1;
	shorts m = all(top), lift = all(two ? LIFT : 0);
	struct taps t;
	int16_t *mid = h->mid;

	if (across == NULL && down == NULL) {
		int by = two ? 14 - first - second : 0;

		for (y = 0; y < high; y++, to += ts, p += ps)
			for (x = 0; x < w; x += 8)
				store(to + x, minus(load(p + x) << by, lift),
				    w - x);
		return;
	}
	if (across == NULL) {
		taps_set(&t, down, depth == 8);
		one_way(to, ts, p, ps, w, high, ps, &t, first + second - 7, top,
		    depth == 8);
		return;
	}
	taps_set(&t, across, depth == 8);
	if (down == NULL) {
		one_way(mid, LINE, p, ps, w, high, 1, &t, first, 0, depth ==
		    8);
		second -= 7;
		for (y = 0; y < high; y++, to += ts, mid += LINE)
			for (x = 0; x < w; x += 8) {
				shorts s = plus(load(mid + x), all(1 << second
				    >> 1)) >> second;

				store(to + x, two ? minus(s, lift) : clipped(s,
				    m), w - x);
			}
		return;
	}
	taps_set(&t, across, depth == 8);
	one_way(mid, LINE, p - 3 * ps, ps, w, high + 7, 1, &t, first, 0, depth
	    == 8);
	taps_set(&t, down, false);
	if (t.four)
		long_rows(to, ts, mid, LINE, w, high, LINE, &t, true, second,
		    top);
	else
		long_rows(to, ts, mid, LINE, w, high, LINE, &t, false, second,
		    top);
}

/* A part of a picture, and if it's outside, what's next to it */
static const pix *
part_of(struct here *h, const struct shot *s, int plane, int pw, int ph,
    int x, int y, int w, int high, ptrdiff_t *stride)
{
	const pix *p = s->p[plane];
	pix *to = h->edge;
	int i, before, in, from;

	*stride = s->s[plane];
	if (x >= 0 && y >= 0 && x + w <= pw && y + high <= ph)
		return p + y * *stride + x;
	before = clip(-x, 0, w);
	in = clip(pw - max(x, 0), 0, w - before);
	from = clip(x, 0, pw - 1);
	for (i = 0; i < high; i++, to += EDGE) {
		const pix *row = p + clip(y + i, 0, ph - 1) * *stride;
		int j;

		if (i > 0 && (y + i <= 0 || y + i >= ph)) {
			memcpy(to, to - EDGE, (size_t)w * sizeof(*to));
			continue;
		}
		for (j = 0; j < before; j++)
			to[j] = row[0];
		if (in > 0)
			memcpy(to + before, row + from, (size_t)in *
			    sizeof(*to));
		for (j = before + in; j < w; j++)
			to[j] = row[pw - 1];
	}
	*stride = EDGE;
	return h->edge;
}

static int
ratio(int of, int to)
{
	return (int)((((int64_t)of << 14) + to / 2) / to);
}

bool
scaled(const struct av1 *v, int from)
{
	const struct shot *s;

	if (from <= FROM_HERE)
		return false;
	s = v->old[v->f.from[from - 1]];
	return s->wide != v->now->w || s->h != v->now->h;
}

static void
from_scaled(struct here *h, const struct shot *s, int plane, int x, int y,
    struct move m, int w, int high, const int16_t (*across)[8],
    const int16_t (*down)[8], int pw, int ph, int16_t *to, ptrdiff_t ts,
    bool two)
{
	const struct shot *now = h->v->now;
	int sx = plane > 0 && h->v->q.sx, sy = plane > 0 && h->v->q.sy;
	int by_x = ratio(s->wide, now->w), by_y = ratio(s->h, now->h);
	int64_t at_x, at_y;
	int depth = h->v->q.depth, first = depth == 12 ? 5 : 3, i, j, k, sum;
	int second = two ? 7 : 14 - first, rows, cols, left, top, p;
	int16_t *mid = h->mid;
	const pix *from;
	ptrdiff_t stride;

	at_x = (int64_t)(x * 16 + (2 * m.x >> sx) + 8) * by_x - (8 << 14);
	at_y = (int64_t)(y * 16 + (2 * m.y >> sy) + 8) * by_y - (8 << 14);
	at_x = rounded(at_x, 8) + 32;
	at_y = rounded(at_y, 8) + 32;
	by_x = (by_x + 8) >> 4;
	by_y = (by_y + 8) >> 4;
	left = (int)(at_x >> 10) - 3;
	top = (int)(at_y >> 10) - 3;
	at_x &= 1023;
	at_y &= 1023;
	cols = (((w - 1) * by_x + (int)at_x) >> 10) + 8;
	rows = (((high - 1) * by_y + (int)at_y) >> 10) + 8;
	from = part_of(h, s, plane, pw, ph, left, top, cols, rows, &stride);
	for (i = 0; i < rows; i++, from += stride)
		for (j = 0; j < w; j++) {
			p = (int)at_x + by_x * j;
			sum = dot(load(from + (p >> 10)), load(across[p >> 6 &
			    15]));
			mid[i * LINE + j] = (int16_t)((sum + (1 << first >> 1))
			    >> first);
		}
	for (i = 0; i < high; i++, to += ts) {
		p = (int)at_y + by_y * i;
		for (j = 0; j < w; j++) {
			for (sum = k = 0; k < 8; k++)
				sum += down[p >> 6 & 15][k] * mid[((p >> 10) +
				    k) * LINE + j];
			sum = (sum + (1 << second >> 1)) >> second;
			to[j] = (int16_t)(two ? sum - LIFT : clip(sum, 0, (1 <<
			    depth) - 1));
		}
	}
}

/* A block that only moved. filter: down, across */
static void
from_moved(struct here *h, int plane, int from, struct move m, int x, int y,
    int w, int high, const uint8_t *filter, int16_t *to, ptrdiff_t ts, bool two)
{
	const struct av1 *v = h->v;
	const struct shot *s = from == FROM_HERE ? v->now : v->old[v->f.from[
	    from - 1]];
	int sx = plane > 0 && v->q.sx, sy = plane > 0 && v->q.sy, fx, fy;
	int pw = (s->wide + sx) >> sx, ph = (s->h + sy) >> sy;
	int kind_x = filter[1], kind_y = filter[0];
	const int16_t (*across)[8], (*down)[8];
	const pix *p;
	ptrdiff_t stride;

	if (from == FROM_HERE) {
		pw = s->cols * 4 >> sx;
		ph = s->rows * 4 >> sy;
	}
	if (w <= 4 && kind_x < 3)
		kind_x = kind_x == 1 ? 5 : 4;
	if (high <= 4 && kind_y < 3)
		kind_y = kind_y == 1 ? 5 : 4;
	across = move_taps[kind_x];
	down = move_taps[kind_y];
	if (scaled(v, from)) {
		from_scaled(h, s, plane, x, y, m, w, high, across, down, pw, ph,
		    to, ts, two);
		return;
	}
	fx = 2 * m.x >> sx;
	fy = 2 * m.y >> sy;
	x += fx >> 4;
	y += fy >> 4;
	fx &= 15;
	fy &= 15;
	/* Far outside everything is the same. */
	x = clip(x, -w - 16, pw + 16);
	y = clip(y, -high - 16, ph + 16);
	p = part_of(h, s, plane, pw, ph, x - 3 * (fx > 0), y - 3 * (fy > 0), w +
	    7 * (fx > 0), high + 7 * (fy > 0), &stride);
	unscaled(h, to, ts, p + 3 * (fy > 0) * stride + 3 * (fx > 0), stride, w,
	    high, fx ? across[fx] : NULL, fy ? down[fy] : NULL, two);
}

/* ---- Turned and bent ones ---- */

static int
divide_by(int64_t d, int *shift)
{
	uint64_t a = (uint64_t)(d < 0 ? -d : d), rest;
	int n = 63 - __builtin_clzll(a), f;

	rest = a - ((uint64_t)1 << n);
	f = n > 8 ? (int)((rest + ((uint64_t)1 << (n - 9))) >> (n - 8)) :
	    (int)(rest << (8 - n));
	*shift = n + 14;
	f = ((1 << 22) + (256 + f) / 2) / (256 + f);
	return d < 0 ? -f : f;
}

static int16_t
slope_of(int64_t v)
{
	v = v < -32768 ? -32768 : v > 32767 ? 32767 : v;
	return (int16_t)clip((int)rounded(v, 6) * 64, -32768, 32767);
}

/* As two slants, one after the other. False if it's too much */
bool
warp_slopes(struct warp *w)
{
	const int32_t *by = w->by;
	int shift, f;

	w->ok = false;
	if (by[2] <= 0)
		return false;
	f = divide_by(by[2], &shift);
	w->a = slope_of((int64_t)by[2] - 65536);
	w->b = slope_of(by[3]);
	w->c = slope_of(rounded((int64_t)by[4] * 65536 * f, shift));
	w->d = slope_of(by[5] - rounded((int64_t)by[3] * by[4] * f, shift) -
	    65536);
	return w->ok = 4 * abs(w->a) + 7 * abs(w->b) < 65536 && 4 * abs(w->c) +
	    4 * abs(w->d) < 65536;
}

static int64_t
product(int a, int b)
{
	return (a * b >> 2) + a + b;
}

static int32_t
part_by(int64_t v, int64_t f, int shift, int mid)
{
	v = rounded(v * f, shift);
	return (int32_t)(v < mid - 8191 ? mid - 8191 : v > mid + 8191 ? mid +
	    8191 : v);
}

/* What the neighbors' moves have in common */
void
warp_from(struct here *h)
{
	const struct part *k = h->k;
	int y = h->row * 4 + b_h4[k->size] * 2 - 1, i, shift;
	int x = h->col * 4 + b_w4[k->size] * 2 - 1;
	int my = k->move[0].y, mx = k->move[0].x;
	int64_t a00 = 0, a01 = 0, a11 = 0, x0 = 0, x1 = 0, y0 = 0, y1 = 0, det;
	int64_t f, vx, vy;
	struct warp *w = &h->warp;

	w->ok = false;
	w->kind = G_ALL;
	for (i = 0; i < h->samples_n; i++) {
		const int *s = h->samples[i];
		int sy = s[0] - y * 8, sx = s[1] - x * 8;
		int dy = s[2] - y * 8 - my, dx = s[3] - x * 8 - mx;

		if (abs(sx - dx) >= 256 || abs(sy - dy) >= 256)
			continue;
		a00 += product(sx, sx) + 8;
		a01 += product(sx, sy) + 4;
		a11 += product(sy, sy) + 8;
		x0 += product(sx, dx) + 8;
		x1 += product(sy, dx) + 4;
		y0 += product(sx, dy) + 4;
		y1 += product(sy, dy) + 8;
	}
	if ((det = a00 * a11 - a01 * a01) == 0)
		return;
	f = divide_by(det, &shift);
	shift -= 16;
	if (shift < 0) {
		f *= (int64_t)1 << -shift;
		shift = 0;
	}
	w->by[2] = part_by(a11 * x0 - a01 * x1, f, shift, 65536);
	w->by[3] = part_by(a00 * x1 - a01 * x0, f, shift, 0);
	w->by[4] = part_by(a11 * y0 - a01 * y1, f, shift, 0);
	w->by[5] = part_by(a00 * y1 - a01 * y0, f, shift, 65536);
	vx = mx * 8192 - ((int64_t)x * (w->by[2] - 65536) + (int64_t)y *
	    w->by[3]);
	vy = my * 8192 - ((int64_t)x * w->by[4] + (int64_t)y * (w->by[5] -
	    65536));
	w->by[0] = (int32_t)(vx < -(1 << 23) ? -(1 << 23) : vx >= 1 << 23 ? (1
	    << 23) - 1 : vx);
	w->by[1] = (int32_t)(vy < -(1 << 23) ? -(1 << 23) : vy >= 1 << 23 ? (1
	    << 23) - 1 : vy);
	warp_slopes(w);
}

static void
from_warped(struct here *h, const struct warp *warp, int plane, int from,
    int x, int y, int w, int high, int16_t *to, ptrdiff_t ts, bool two)
{
	const struct av1 *v = h->v;
	const struct shot *s = v->old[v->f.from[from - 1]];
	int sx = plane > 0 && v->q.sx, sy = plane > 0 && v->q.sy, i, j, r, c;
	int pw = (s->wide + sx) >> sx, ph = (s->h + sy) >> sy, sum;
	int first = v->q.depth == 12 ? 5 : 3, second = two ? 7 : 14 - first;
	int top = (1 << v->q.depth) - 1;
	/* Columns, so that they can be used at once */
	int16_t mid[8][16];

	for (i = 0; i < high; i += 8)
	    for (j = 0; j < w; j += 8) {
		int64_t from_x = (int64_t)(x + j + 4) << sx;
		int64_t from_y = (int64_t)(y + i + 4) << sy;
		int64_t at_x = (warp->by[2] * from_x + warp->by[3] * from_y +
		    warp->by[0]) >> sx;
		int64_t at_y = (warp->by[4] * from_x + warp->by[5] * from_y +
		    warp->by[1]) >> sy;
		int fx = (int)(at_x & 65535), fy = (int)(at_y & 65535);
		ptrdiff_t stride;
		const pix *p;

		at_x = (at_x >> 16) - 7;
		at_y = (at_y >> 16) - 7;
		at_x = at_x < -32 ? -32 : at_x > pw + 16 ? pw + 16 : at_x;
		at_y = at_y < -32 ? -32 : at_y > ph + 16 ? ph + 16 : at_y;
		p = part_of(h, s, plane, pw, ph, (int)at_x, (int)at_y, 15, 15,
		    &stride);
		for (r = 0; r < 15; r++, p += stride)
			for (c = 0; c < 8; c++) {
				int t = ((fx + warp->a * (c - 4) + warp->b * (r
				    - 7) + 512) >> 10) + 64;

				sum = dot(load(p + c), load(warp_taps[t]));
				mid[c][r] = (int16_t)((sum + (1 << first >> 1))
				    >> first);
			}
		for (r = 0; r < 8; r++)
			for (c = 0; c < 8; c++) {
				int t = ((fy + warp->c * (c - 4) + warp->d * (r
				    - 4) + 512) >> 10) + 64;

				sum = dot(load(&mid[c][r]), load(
				    warp_taps[t]));
				sum = (sum + (1 << second >> 1)) >> second;
				to[(i + r) * ts + j + c] = (int16_t)(two ? sum
				    - LIFT : clip(sum, 0, top));
			}
	    }
}

/* ---- Two together ---- */

static uint8_t wedges[2 * 16 * (64 + 2 * 128 + 256 + 2 * 512 + 1024 + 2 *
    256)];
static uint32_t wedge_at[B_SIZES];

static void
wedges_make(void)
{
	static const uint8_t sizes[9] = { B8, B8X16, B16X8, B16, B16X32, B32X16,
	    B32, B8X32, B32X8 };
	static uint8_t masks[6][64][64];
	uint8_t *to = wedges;
	int x, y, i, k, n;

	for (y = 0; y < 64; y++)
		for (x = 0; x < 64; x++) {
			const uint8_t *line = wedge_line[y % 2 ? 0 : 1];
			int m = line[clip(x - 16 + (y + 1) / 2, 0, 63)];

			masks[0][y][x] = masks[1][x][y] = wedge_line[2][x];
			masks[3][y][x] = masks[2][x][y] = (uint8_t)m;
			masks[4][y][63 - x] = (uint8_t)(64 - m);
			masks[5][63 - x][y] = (uint8_t)(64 - m);
		}
	for (k = 0; k < 9; k++) {
		int w = b_w4[sizes[k]] * 4, h = b_h4[sizes[k]] * 4;

		wedge_at[sizes[k]] = (uint32_t)(to - wedges);
		for (i = 0; i < 16; i++, to += 2 * w * h) {
			const uint8_t *b = wedge_book[h > w ? 0 : h < w ? 1 :
			    2][i];
			const uint8_t *m = &masks[b[0]][32 - (b[2] * h >> 3)][
			    32 - (b[1] * w >> 3)];
			bool turned;

			for (n = x = 0; x < w; x++)
				n += m[x];
			for (y = 1; y < h; y++)
				n += m[y * 64];
			turned = (n + (w + h - 1) / 2) / (w + h - 1) < 32;
			for (y = 0; y < h; y++)
				for (x = 0; x < w; x++) {
					uint8_t one = m[y * 64 + x];

					to[(turned ? w * h : 0) + y * w + x] =
					    one;
					to[(turned ? 0 : w * h) + y * w + x] =
					    (uint8_t)(64 - one);
				}
		}
	}
}

void
make_start(void)
{
	wedges_make();
}

static void
mask_from_wedge(struct here *h)
{
	int size = h->k->size, w = b_w4[size] * 4, high = b_h4[size] * 4, y;
	const uint8_t *from = wedges + wedge_at[size] + (2 * h->wedge +
	    h->wedge_sign) * w * high;

	for (y = 0; y < high; y++)
		memcpy(h->masks + y * 128, from + y * w, (size_t)w);
}

static void
mask_from_difference(struct here *h, int w, int high)
{
	int depth = h->v->q.depth, shift = depth - 8 + (depth == 12 ? 2 : 4);
	int x, y, d;

	for (y = 0; y < high; y++) {
		const int16_t *a = h->two[0] + y * 128, *b = h->two[1] + y *
		    128;

		for (x = 0; x < w; x++) {
			d = (abs(a[x] - b[x]) + (1 << shift >> 1)) >> shift;
			d = min(38 + d / 16, 64);
			h->masks[y * 128 + x] = (uint8_t)(h->mask_sign ? 64 - d
			    : d);
		}
	}
}

/* For one line of this plane */
static void
mask_row(const struct here *h, int y, int w, int sx, int sy, int16_t *to)
{
	const uint8_t *m = h->masks + (y << sy) * 128;
	int x;

	if (!sx)
		for (x = 0; x < w; x++)
			to[x] = m[x];
	else if (!sy)
		for (x = 0; x < w; x++)
			to[x] = (int16_t)((m[2 * x] + m[2 * x + 1] + 1) >> 1);
	else
		for (x = 0; x < w; x++)
			to[x] = (int16_t)((m[2 * x] + m[2 * x + 1] + m[2 * x +
			    128] + m[2 * x + 129] + 2) >> 2);
}

/* Blocks out of two: m of 1 << bits from the first */
static void
mix(struct here *h, int plane, pix *to, ptrdiff_t stride, int w, int high,
    int first, int second, int bits)
{
	const struct av1 *v = h->v;
	int shift = bits + (v->q.depth == 12 ? 2 : 4), x, y;
	int add = (1 << shift >> 1) + (LIFT << bits);
	int sx = plane > 0 && v->q.sx, sy = plane > 0 && v->q.sy;
	shorts top = all((1 << v->q.depth) - 1), a = all(first), b =
	    all(second), full = all(64);
	int16_t m[128];

	for (y = 0; y < high; y++, to += stride) {
		const int16_t *p = h->two[0] + y * 128, *q = h->two[1] + y *
		    128;

		if (first == 0)
			mask_row(h, y, w, sx, sy, m);
		for (x = 0; x < w; x += 8) {
			if (first == 0) {
				a = load(m + x);
				b = minus(full, a);
			}
			store(to + x, clipped(narrow(sums(load(p + x), load(q +
			    x), a, b), add, shift), top), w - x);
		}
	}
}

/* to: m of 64 of what's there, the rest from p */
INLINE void
mix_rows(pix *to, shorts m, const pix *p, int n)
{
	store(to, narrow(sums(load(to), load(p), m, minus(all(64), m)), 32, 6),
	    n);
}

static void
mix_still(struct here *h, int plane, pix *to, ptrdiff_t stride, const pix *p,
    int w, int high)
{
	int sx = plane > 0 && h->v->q.sx, sy = plane > 0 && h->v->q.sy, x, y;
	int by = 128 / max(w, high);
	int16_t m[128 + 8];

	if (h->mixed_wedge && plane == 0)
		mask_from_wedge(h);
	for (y = 0; y < high; y++, to += stride, p += 128) {
		if (h->mixed_wedge)
			mask_row(h, y, w, sx, sy, m);
		else
			for (x = 0; x < w; x++)
				m[x] = h->mixed_way == 0 ? 32 : blend[by *
				    (h->mixed_way == 1 ? y : h->mixed_way == 2 ?
				    x : min(x, y))];
		for (x = 0; x < w; x += 8)
			mix_rows(to + x, load(m + x), p + x, w - x);
	}
}

static void
distances(const struct here *h, const struct part *p, int *first, int *second)
{
	static const uint8_t weights[3][2] = { { 2, 3 }, { 2, 5 }, { 2, 7 } };
	static const uint8_t shares[4][2] = { { 9, 7 }, { 11, 5 }, { 12, 4 }, {
	    13, 3 } };
	const struct av1 *v = h->v;
	int d[2], i, a, b;
	bool near;

	for (i = 0; i < 2; i++)
		d[1 - i] = min(abs(time_from(v, v->now->hints[p->from[i]],
		    v->now->hint)), 31);
	near = d[0] <= d[1];
	for (i = d[0] == 0 || d[1] == 0 ? 3 : 0; i < 3; i++) {
		a = d[0] * weights[i][near];
		b = d[1] * weights[i][!near];
		if (near ? a > b : a < b)
			break;
	}
	*first = shares[i][near];
	*second = shares[i][!near];
}

/* ---- Over the neighbors' edges ---- */

static void
lap_over(struct here *h, int plane, int w, int high)
{
	const struct av1 *v = h->v;
	const struct shot *now = v->now;
	int sx = plane > 0 && v->q.sx, sy = plane > 0 && v->q.sy, pass, at, n;
	int size4[2] = { b_w4[h->k->size], b_h4[h->k->size] }, x, y;
	ptrdiff_t stride = now->s[plane];

	for (pass = 0; pass < 2; pass++) {
		int first = pass ? h->row : h->col, step;
		int end = min(pass ? now->rows : now->cols, first +
		    size4[pass]);
		int left = min(4, high_bit((uint32_t)size4[pass]));
		const uint8_t *m;

		if (pass ? h->left == NULL : h->above == NULL || w * high < 64)
			continue;
		for (at = first; left > 0 && at < end; at += step) {
			const struct part *p = pass ? part_at(v, at | 1, h->col
			    - 1) : part_at(v, h->row - 1, at | 1);
			int pw, ph;
			pix *to;

			if (p == NULL)
				break;
			step = clip(pass ? b_h4[p->size] : b_w4[p->size], 2,
			    16);
			if (p->from[0] <= FROM_HERE)
				continue;
			left--;
			pw = pass ? min(w >> 1, 32 >> sx) : min(w, step * 4 >>
			    sx);
			ph = pass ? min(high, step * 4 >> sy) : min(high >> 1,
			    32 >> sy);
			x = (pass ? h->col : at) * 4 >> sx;
			y = (pass ? at : h->row) * 4 >> sy;
			from_moved(h, plane, p->from[0], p->move[0], x, y, pw,
			    ph, p->filter, (int16_t *)h->lap, 128, false);
			to = now->p[plane] + y * stride + x;
			m = lap + (pass ? pw : ph) - 2;
			for (y = 0; y < ph; y++, to += stride)
				for (x = 0; x < pw; x += 8) {
					int16_t t[8] = { 0 };

					for (n = 0; pass && n < min(8, pw - x);
					    n++)
						t[n] = m[x + n];
					mix_rows(to + x, pass ? load(t) :
					    all(m[y]), h->lap + y * 128 + x, pw
					    - x);
				}
		}
	}
}

void
make_moved(struct here *h, int plane, int x, int y, int w, int high, int row,
    int col)
{
	const struct av1 *v = h->v;
	const struct part *k = h->k, *p = row == h->row && col == h->col ? k :
	    part_at(v, row, col);
	bool two = p->from[1] > FROM_HERE, global = k->way == W_GLOBAL || k->way
	    == W_GLOBAL2;
	ptrdiff_t stride = v->now->s[plane], ts;
	pix *to = v->now->p[plane] + y * stride + x;
	int i, a, b;
	int16_t *out;

	if (plane == 0 && h->motion == WARP)
		warp_from(h);
	for (i = 0; i <= two; i++) {
		int from = p->from[i];
		const struct warp *g = from > FROM_HERE ? &v->now->global[from]
		    : NULL;

		out = two ? h->two[i] : h->mixed ? (int16_t *)h->lap :
		    (int16_t *)to;
		ts = two || h->mixed ? 128 : stride;
		if (w < 8 || high < 8 || v->f.whole)
			g = NULL;
		else if (h->motion == WARP && h->warp.ok)
			g = &h->warp;
		else if (!global || g == NULL || g->kind <= G_MOVE || !g->ok ||
		    scaled(v, from))
			g = NULL;
		if (g != NULL)
			from_warped(h, g, plane, from, x, y, w, high, out, ts,
			    two);
		else
			from_moved(h, plane, from, p->move[i], x, y, w, high,
			    p->filter, out, ts, two);
	}
	if (two) {
		if (h->mix == BY_DISTANCE) {
			distances(h, p, &a, &b);
			mix(h, plane, to, stride, w, high, a, b, 4);
		} else if (h->mix == BY_HALF)
			mix(h, plane, to, stride, w, high, 1, 1, 1);
		else {
			if (plane == 0 && h->mix == BY_WEDGE)
				mask_from_wedge(h);
			else if (plane == 0)
				mask_from_difference(h, w, high);
			mix(h, plane, to, stride, w, high, 0, 0, 6);
		}
	} else if (h->mixed)
		mix_still(h, plane, to, stride, h->lap, w, high);
	if (h->motion == OVERLAP)
		lap_over(h, plane, w, high);
}
