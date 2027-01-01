/* SPDX-License-Identifier: 0BSD */
/* AV1: from coefficients back to what's added to a block. Sections 7.12.3 and
 * 7.13 of the specification. */
#include "av1pix.h"

#include <stdlib.h>

#ifdef __clang__
#define UNROLL _Pragma("clang loop unroll(full)")
#else
#define UNROLL _Pragma("GCC unroll 64")
#endif

/* 4096 times the cosine of so many 128ths of half a circle */
static const int16_t cosines[65] = {
	4096, 4095, 4091, 4085, 4076, 4065, 4052, 4036, 4017, 3996, 3973, 3948,
	3920, 3889, 3857, 3822, 3784, 3745, 3703, 3659, 3612, 3564, 3513, 3461,
	3406, 3349, 3290, 3229, 3166, 3102, 3035, 2967, 2896, 2824, 2751, 2675,
	2598, 2520, 2440, 2359, 2276, 2191, 2106, 2019, 1931, 1842, 1751, 1660,
	1567, 1474, 1380, 1285, 1189, 1092, 995, 897, 799, 700, 601, 501, 401,
	301, 201, 101, 0
};

INLINE int
cosine(int a)
{
	a &= 255;
	return a <= 64 ? cosines[a] : a <= 128 ? -cosines[128 - a] :
	    a <= 192 ? -cosines[a - 128] : cosines[256 - a];
}

INLINE int
sine(int a)
{
	return cosine(a - 64);
}

/* 6 bits */
INLINE int
backwards(int x)
{
	return (x & 1) << 5 | (x & 2) << 3 | (x & 4) << 1 | (x & 8) >> 1 |
	    (x & 16) >> 3 | (x & 32) >> 5;
}

/* ---- With 16 bits ---- */
INLINE struct wide
products(shorts a, shorts b, int p, int q)
{
	return sums(a, b, all(p), all(q));
}

INLINE void
turn_16(shorts *t, int a, int b, int angle, bool swap)
{
	shorts x = narrow(products(t[a], t[b], cosine(angle), -sine(angle)),
	    2048, 12);
	shorts y = narrow(products(t[a], t[b], sine(angle), cosine(angle)),
	    2048, 12);

	t[a] = swap ? y : x;
	t[b] = swap ? x : y;
}

/* What's too large becomes the largest there is. */
INLINE shorts
plus_most(shorts a, shorts b)
{
#ifdef __SSE2__
	return (shorts)_mm_adds_epi16((__m128i)a, (__m128i)b);
#else
	return narrow(products(a, b, 1, 1), 0, 0);
#endif
}

INLINE shorts
minus_most(shorts a, shorts b)
{
#ifdef __SSE2__
	return (shorts)_mm_subs_epi16((__m128i)a, (__m128i)b);
#else
	return narrow(products(a, b, 1, -1), 0, 0);
#endif
}

INLINE void
cross_16(shorts *t, int a, int b, bool swap)
{
	shorts x = t[a], y = t[b];

	t[a] = swap ? minus_most(y, x) : plus_most(x, y);
	t[b] = swap ? plus_most(x, y) : minus_most(x, y);
}

struct none {
	char none;
};

#define V shorts
#define RANGE struct none
#define NAME(n) n##_16
#define TURN turn_16
#define CROSS(t, a, b, swap, r) cross_16(t, a, b, swap)
#define SUM4(a, b, c, d, p, q, r, s) narrow(both(products(a, b, p, q), \
	products(c, d, r, s)), 2048, 12)
#define LESS(v) minus_most(all(0), v)
#include "av1turn.h"
#undef V
#undef RANGE
#undef NAME
#undef TURN
#undef CROSS
#undef SUM4
#undef LESS

/* ---- With 32 ---- */
INLINE longs
long_times(longs a, int by)
{
	return (longs)((ulongs)a * (ulongs)all_long(by));
}

/* In broken films they can be too large: then they go around. */
INLINE longs
long_plus(longs a, longs b)
{
	return (longs)((ulongs)a + (ulongs)b);
}

INLINE longs
long_minus(longs a, longs b)
{
	return (longs)((ulongs)a - (ulongs)b);
}

INLINE longs
long_round(longs a, int shift)
{
	return (longs)((ulongs)a + (ulongs)all_long(1 << shift >> 1)) >> shift;
}

INLINE longs
long_clip(longs v, int top)
{
	longs most = all_long(top), least = ~most, m = v > most;

	v = (most & m) | (v & ~m);
	m = v < least;
	return (least & m) | (v & ~m);
}

INLINE void
turn_32(longs *t, int a, int b, int angle, bool swap)
{
	longs x = long_round(long_minus(long_times(t[a], cosine(angle)),
	    long_times(t[b], sine(angle))), 12);
	longs y = long_round(long_plus(long_times(t[a], sine(angle)),
	    long_times(t[b], cosine(angle))), 12);

	t[a] = swap ? y : x;
	t[b] = swap ? x : y;
}

INLINE void
cross_32(longs *t, int a, int b, bool swap, int top)
{
	longs x = long_clip(long_plus(t[a], t[b]), top);
	longs y = long_clip(swap ? long_minus(t[b], t[a]) : long_minus(t[a],
	    t[b]), top);

	t[a] = swap ? y : x;
	t[b] = swap ? x : y;
}

#define V longs
#define RANGE int
#define NAME(n) n##_32
#define TURN turn_32
#define CROSS cross_32
#define SUM4(a, b, c, d, p, q, r, s) long_round(long_plus(long_plus( \
	long_times(a, p), long_times(b, q)), long_plus(long_times(c, r), \
	long_times(d, s))), 12)
#define LESS(v) long_minus(all_long(0), v)
#include "av1turn.h"

/* ---- All of it ---- */

enum { COSINES, SINES, NONE };

/* Nothing but a factor, then shifted */
static void
plain(shorts *t, int n, int shift)
{
	int i, by = n == 2 ? 5793 : 11586;
	shorts half = all(1 << shift >> 1);
	struct wide w;

	for (i = 0; i < 1 << n; i++) {
		if (n == 3 || n == 5) {
			/* 2 or 4 times as much */
			if (shift < n / 2)
				t[i] = shift + 1 < n / 2 ? plus_most(plus_most(
				    t[i], t[i]), plus_most(t[i], t[i])) :
				    plus_most(t[i], t[i]);
			else if (shift > n / 2)
				t[i] = plus_most(t[i], all(1 << (shift - n / 2)
				    >> 1)) >> (shift - n / 2);
			continue;
		}
		w = products(t[i], all(1), by, 2048);
		w.a >>= 12;
		w.b >>= 12;
		t[i] = narrow(w, half[0], shift);
	}
}

static void
plain_32(longs *t, int n)
{
	int i;

	for (i = 0; i < 1 << n; i++)
		t[i] = n == 3 ? t[i] + t[i] : n == 5 ? long_times(t[i], 4) :
		    long_round(long_times(t[i], n == 2 ? 5793 : 11586), 12);
}

static void
walsh(int32_t *c, pix *to, ptrdiff_t stride, int top)
{
	int pass, i, a, b, d, e, f;

	for (pass = 0; pass < 2; pass++)
		for (i = 0; i < 4; i++) {
			int by = pass ? 4 : 1, shift = pass ? 0 : 2;
			int32_t *t = c + (pass ? i : 4 * i);

			a = t[0] >> shift;
			f = t[by] >> shift;
			d = t[2 * by] >> shift;
			b = t[3 * by] >> shift;
			a += f;
			d -= b;
			e = (a - d) >> 1;
			b = e - b;
			f = e - f;
			t[0] = a - b;
			t[by] = b;
			t[2 * by] = f;
			t[3 * by] = d + f;
		}
	for (i = 0; i < 16; i++) {
		pix *p = to + (i >> 2) * stride + (i & 3);

		*p = (pix)clip(*p + c[i], 0, top);
	}
	memset(c, 0, 16 * sizeof(*c));
}

/* Add the same everywhere. */
static void
add_one(pix *to, ptrdiff_t stride, int w, int h, int v, int top)
{
	shorts a = all(v), m = all(top);
	int x, y;

	for (y = 0; y < h; y++, to += stride)
		for (x = 0; x < w; x += 8)
			store(to + x, clipped(plus_most(load(to + x), a), m), w
			    - x);
}

static void
rows_16(const int32_t *c, int by, int cols, int16_t *out, int wl, int hl,
    int kind, bool turned, int shift)
{
	int w = 1 << wl, j, k, l;
	shorts t[64];

	for (j = 0; j < w; j += 8) {
		if (j >= cols) {
			memset(t + j, 0, 8 * sizeof(*t));
			continue;
		}
		for (l = 0; l < 8; l++) {
			if (l >= 1 << hl) {
				t[j + l] = all(0);
				continue;
			}
#ifdef __SSE2__
			t[j + l] = (shorts)_mm_packs_epi32(_mm_loadu_si128(
			    (const __m128i *)(c + l * by + j)),
			    w < 8 ? _mm_setzero_si128() : _mm_loadu_si128(
			    (const __m128i *)(c + l * by + j + 4)));
#else
			for (k = 0; k < 8; k++)
				t[j + l][k] = (int16_t)(j + k < w ? c[l * by +
				    j + k] : 0);
#endif
		}
		exchange(t + j);
	}
	if (abs(wl - hl) == 1)
		for (j = 0; j < min(w, cols); j++)
			t[j] = narrow(products(t[j], all(1), 2896, 2048), 0,
			    12);
	if (kind == NONE)
		plain(t, wl, shift);
	else {
		line_16(t, kind, wl, (struct none){ 0 });
		for (j = 0; shift > 0 && j < w; j++)
			t[j] = plus_most(t[j], all(1 << shift >> 1)) >> shift;
	}
	for (j = 0; turned && j < w / 2; j++) {
		shorts s = t[j];

		t[j] = t[w - 1 - j];
		t[w - 1 - j] = s;
	}
	for (j = 0; j < w; j += 8) {
		exchange(t + j);
		for (k = 0; k < 8; k++)
			store(out + k * 64 + j, t[j + k], 8);
	}
}

/* to: 32 bits if wide, or else 16 */
static void
rows_32(const int32_t *c, int by, int cols, int32_t *out, int wl, int hl,
    int kind, bool turned, int shift, int depth)
{
	int w = 1 << wl, j, l, top = (1 << (max(depth + 6, 16) - 1)) - 1;
	longs t[64];

	memset(t, 0, sizeof(*t) * (size_t)w);
	for (j = 0; j < min(w, cols); j++) {
		for (l = 0; l < 4; l++)
			t[j][l] = c[l * by + j];
		if (abs(wl - hl) == 1)
			t[j] = long_round(long_times(t[j], 2896), 12);
	}
	if (kind == NONE)
		plain_32(t, wl);
	else
		line_32(t, kind, wl, (1 << (depth + 7)) - 1);
	for (j = 0; j < w; j++) {
		longs v = long_clip(long_round(t[j], shift), top);

		for (l = 0; l < 4; l++)
			out[l * 64 + (turned ? w - 1 - j : j)] = v[l];
	}
}

void
av1_undo(int32_t *c, int tx, int kind, int rows, int cols, pix *to,
    ptrdiff_t stride, int depth)
{
	static const uint8_t shifts[T_SIZES] = { 0, 1, 2, 2, 2, 0, 0, 1, 1, 1,
	    1, 1, 1, 1, 1, 2, 2, 2, 2 };
	/* Down, across: 2: none; 3: backwards */
	static const uint8_t how[16][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1,
	    1 }, { 3, 0 }, { 0, 3 }, { 3, 3 }, { 1, 3 }, { 3, 1 }, { 2, 2 }, {
	    0, 2 }, { 2, 0 }, { 1, 2 }, { 2, 1 }, { 3, 2 }, { 2, 3 } };
	int wl = t_w[tx], hl = t_h[tx], w = 1 << wl, h = 1 << hl, by = min(w,
	    32), x, y, i, shift = shifts[tx], top = (1 << depth) - 1;
	int down, across;
	bool up, back;
	int16_t out[64 * 64] __attribute__((aligned(32)));

	if (kind == WHT) {
		walsh(c, to, stride, top);
		return;
	}
	if (kind == DCT_DCT && rows == 1 && cols == 1) {
		int64_t v = c[0];
		int most = (1 << (max(depth + 6, 16) - 1)) - 1;

		if (abs(wl - hl) == 1)
			v = (v * 2896 + 2048) >> 12;
		v = (v * 2896 + 2048) >> 12;
		v = (v + (1 << shift >> 1)) >> shift;
		v = clip((int)v, ~most, most);
		v = (v * 2896 + 2048) >> 12;
		add_one(to, stride, w, h, (int)(v + 8) >> 4, top);
		c[0] = 0;
		return;
	}
	down = how[kind][0] & 1 ? SINES : how[kind][0] ? NONE : COSINES;
	across = how[kind][1] & 1 ? SINES : how[kind][1] ? NONE : COSINES;
	up = how[kind][0] == 3;
	back = how[kind][1] == 3;
	if (depth == 8) {
		for (y = 0; y < rows; y += 8)
			rows_16(c + y * by, by, cols, out + y * 64, wl, hl,
			    across, back, shift);
		y = min(y, h);
	} else {
		int32_t out32[64 * 64];

		for (y = 0; y < rows; y += 4)
			rows_32(c + y * by, by, cols, out32 + y * 64, wl, hl,
			    across, back, shift, depth);
		if (depth == 12) {
			memset(out32 + y * 64, 0, (size_t)(h - y) * 64 *
			    sizeof(*out32));
			for (x = 0; x < w; x += 4) {
				longs t[64];

				for (y = 0; y < h; y++)
					memcpy(&t[y], out32 + y * 64 + x,
					    sizeof(*t));
				if (down == NONE)
					plain_32(t, hl);
				else
					line_32(t, down, hl, (1 << 17) - 1);
				for (y = 0; y < h; y++) {
					pix *p = to + (up ? h - 1 - y : y) *
					    stride + x;
					longs v = long_round(t[y], 4);

					for (i = 0; i < 4; i++)
						p[i] = (pix)clip(p[i] + v[i],
						    0, top);
				}
			}
			goto end;
		}
		for (i = 0; i < y; i++)
			for (x = 0; x < w; x++)
				out[i * 64 + x] = (int16_t)out32[i * 64 + x];
	}
	for (x = 0; x < w; x += 8) {
		shorts t[64], m = all(top);

		for (i = 0; i < y; i++)
			t[i] = load(out + i * 64 + x);
		memset(t + y, 0, (size_t)(h - y) * sizeof(*t));
		if (down == NONE)
			plain(t, hl, 4);
		else
			line_16(t, down, hl, (struct none){ 0 });
		for (i = 0; i < h; i++) {
			pix *p = to + (up ? h - 1 - i : i) * stride + x;
			shorts v = down == NONE ? t[i] : plus_most(t[i], all(8))
			    >> 4;

			store(p, clipped(plus_most(load(p), v), m), w - x);
		}
	}
end:
	memset(c, 0, (size_t)(rows * by) * sizeof(*c));
}
