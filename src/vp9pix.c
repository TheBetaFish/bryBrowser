/* SPDX-License-Identifier: 0BSD */
/* VP9: everything that's done with pixels, 8 at once. Written from the
 * specification of its bitstream and decoding process, sections 8.5 to 8.8. */
#include "filmint.h"

#include <stdlib.h>
#include <string.h>

#ifdef __clang__
#define UNROLL _Pragma("clang loop unroll(full)")
#else
#define UNROLL _Pragma("GCC unroll 16")
#endif
#define INLINE static inline __attribute__((always_inline))

typedef int32_t longs __attribute__((vector_size(16)));

/* 8 products, or sums of two */
struct wide {
	longs a, b;
};

INLINE shorts
all(int v)
{
	return (int16_t)v - (shorts){ 0 };
}

/* Broken films may go over 16 bits; it doesn't matter what comes out then. */
typedef uint16_t ushorts __attribute__((vector_size(16)));

INLINE shorts
plus(shorts a, shorts b)
{
	return (shorts)((ushorts)a + (ushorts)b);
}

INLINE shorts
minus(shorts a, shorts b)
{
	return (shorts)((ushorts)a - (ushorts)b);
}

/* a * by + b * and */
INLINE struct wide
products(shorts a, shorts b, int by, int and)
{
#ifdef __SSE2__
	__m128i k = _mm_set1_epi32((int)((uint32_t)and << 16 |
	    (uint16_t)by));

	return (struct wide){ (longs)_mm_madd_epi16(_mm_unpacklo_epi16(
	    (__m128i)a, (__m128i)b), k), (longs)_mm_madd_epi16(
	    _mm_unpackhi_epi16((__m128i)a, (__m128i)b), k) };
#else
	struct wide w;
	int i;

	for (i = 0; i < 4; i++) {
		w.a[i] = a[i] * by + b[i] * and;
		w.b[i] = a[i + 4] * by + b[i + 4] * and;
	}
	return w;
#endif
}

/* Without the 14 bits that all factors have */
INLINE shorts
narrow(struct wide w)
{
	const longs half = { 8192, 8192, 8192, 8192 };

	w.a = (w.a + half) >> 14;
	w.b = (w.b + half) >> 14;
#ifdef __SSE2__
	return (shorts)_mm_packs_epi32((__m128i)w.a, (__m128i)w.b);
#else
	return (shorts){ (int16_t)w.a[0], (int16_t)w.a[1], (int16_t)w.a[2],
	    (int16_t)w.a[3], (int16_t)w.b[0], (int16_t)w.b[1],
	    (int16_t)w.b[2], (int16_t)w.b[3] };
#endif
}

/* ---- Turns ---- */
/* 16384 times the cosine of so many 64ths of half a circle */
static const int16_t cosines[33] = {
	16384, 16364, 16305, 16207, 16069, 15893, 15679, 15426, 15137, 14811,
	14449, 14053, 13623, 13160, 12665, 12140, 11585, 11003, 10394, 9760,
	9102, 8423, 7723, 7005, 6270, 5520, 4756, 3981, 3196, 2404, 1606, 804, 0
};

INLINE int
cosine(int a)
{
	a &= 127;
	return a <= 32 ? cosines[a] : a <= 64 ? -cosines[64 - a] :
	    a <= 96 ? -cosines[a - 64] : cosines[128 - a];
}

INLINE int
sine(int a)
{
	return cosine(a - 32);
}

INLINE int
backwards(int bits, int x)
{
	int i, t = 0;

	UNROLL
	for (i = 0; i < 5; i++)
		if (i < bits)
			t += (x >> i & 1) << (bits - 1 - i);
	return t;
}

INLINE void
turn(shorts *t, int a, int b, int angle, bool swap)
{
	shorts x = narrow(products(t[a], t[b], cosine(angle), -sine(angle)));
	shorts y = narrow(products(t[a], t[b], sine(angle), cosine(angle)));

	t[a] = swap ? y : x;
	t[b] = swap ? x : y;
}

INLINE void
cross(shorts *t, int a, int b, bool swap)
{
	shorts x = t[a], y = t[b];

	t[a] = swap ? minus(y, x) : plus(x, y);
	t[b] = swap ? plus(x, y) : minus(x, y);
}

/* One round of the cosine transform, for 1 << n numbers, after that for half
 * as many has been done: 8.7.1.3 */
INLINE void
cosine_round(shorts *t, const int n)
{
	const int n0 = 1 << n, n1 = n0 >> 1, n2 = n0 >> 2, n3 = n0 >> 3;
	int i, j;

	UNROLL
	for (i = 0; i < n2; i++)
		turn(t, n1 + i, n0 - 1 - i, 32 - backwards(5, n1 + i), false);
	UNROLL
	for (i = 0; i < n3; i++)
		UNROLL
		for (j = 0; j < 2; j++)
			cross(t, n1 + 4 * i + 2 * j, n1 + 1 + 4 * i + 2 * j,
			    j);
	if (n == 5) {
		UNROLL
		for (i = 0; i < 2; i++)
			UNROLL
			for (j = 0; j < 2; j++)
				turn(t, n0 - n + 3 - n2 * j - 4 * i, n1 + n -
				    4 + n2 * j + 4 * i, 28 - 16 * i + 56 * j,
				    true);
		UNROLL
		for (i = 0; i < 2; i++)
			UNROLL
			for (j = 0; j < 4; j++)
				cross(t, n1 + n3 * j + i, n1 + n2 - 5 + n3 *
				    j - i, j & 1);
	}
	if (n >= 4) {
		UNROLL
		for (i = 0; i <= (n == 5); i++)
			UNROLL
			for (j = 0; j < 2; j++)
				turn(t, n0 - n + 2 - i - n2 * j, n1 + n - 3 +
				    i + n2 * j, 24 + 48 * j, true);
		UNROLL
		for (i = 0; i < 2 * n - 6; i++)
			UNROLL
			for (j = 0; j < 2; j++)
				cross(t, n1 + n2 * j + i, n1 + n2 - 1 + n2 *
				    j - i, j & 1);
	}
	UNROLL
	for (i = 0; i < n3; i++)
		turn(t, n0 - n3 - 1 - i, n1 + n3 + i, 16, true);
	UNROLL
	for (i = 0; i < n1; i++)
		cross(t, i, n0 - 1 - i, false);
}

INLINE void
cosine_4(shorts *t)
{
	turn(t, 0, 1, 16, true);
	turn(t, 2, 3, 32 - backwards(5, 2), false);
	cross(t, 0, 3, false);
	cross(t, 1, 2, false);
}

/* The cosine transform wants its input in another order. */
INLINE void
mixed_up(shorts *t, const shorts *in, const int n)
{
	int i;

	UNROLL
	for (i = 0; i < 1 << n; i++)
		t[i] = in[backwards(n, i)];
}

/* ---- With sines ---- */
INLINE void
sine_turn(const shorts *t, struct wide *s, int a, int b, int angle)
{
	s[b] = products(t[a], t[b], cosine(angle), -sine(angle));
	s[a] = products(t[a], t[b], sine(angle), cosine(angle));
}

INLINE void
sine_cross(shorts *t, const struct wide *s, int a, int b)
{
	t[a] = narrow((struct wide){ s[a].a + s[b].a, s[a].b + s[b].b });
	t[b] = narrow((struct wide){ s[a].a - s[b].a, s[a].b - s[b].b });
}

INLINE void
sine_4(shorts *t)
{
	struct wide a, b;
	shorts r[4];

#define TWO(x, y, z, w) (a = products(t[0], t[2], x, y), \
	b = products(t[3], t[1], z, w), \
	narrow((struct wide){ a.a + b.a, a.b + b.b }))
	r[0] = TWO(5283, 15212, 9929, 13377);
	r[1] = TWO(9929, -5283, -15212, 13377);
	r[2] = TWO(13377, -13377, 13377, 0);
	r[3] = TWO(15212, 9929, -5283, -13377);
#undef TWO
	memcpy(t, r, sizeof r);
}

INLINE void
sine_8(shorts *t)
{
	struct wide s[8];
	shorts c[8];
	int i;

	UNROLL
	for (i = 0; i < 4; i++) {
		c[2 * i] = t[7 - 2 * i];
		c[2 * i + 1] = t[2 * i];
	}
	UNROLL
	for (i = 0; i < 4; i++)
		sine_turn(c, s, 2 * i, 1 + 2 * i, 30 - 8 * i);
	UNROLL
	for (i = 0; i < 4; i++)
		sine_cross(c, s, i, 4 + i);
	UNROLL
	for (i = 0; i < 2; i++)
		sine_turn(c, s, 4 + 3 * i, 5 + i, 24 - 16 * i);
	UNROLL
	for (i = 0; i < 2; i++)
		sine_cross(c, s, 4 + i, 6 + i);
	UNROLL
	for (i = 0; i < 2; i++)
		cross(c, i, 2 + i, false);
	UNROLL
	for (i = 0; i < 2; i++)
		turn(c, 2 + 4 * i, 3 + 4 * i, 16, true);
	UNROLL
	for (i = 0; i < 8; i++) {
		int a = i >> 2, b = i >> 1 & 1, d = i & 1;

		t[i] = c[4 * (d ^ b) + 2 * (b ^ a) + a];
		if (d)
			t[i] = minus(all(0), t[i]);
	}
}

INLINE void
sine_16(shorts *t)
{
	struct wide s[16];
	shorts c[16];
	int i, j;

	UNROLL
	for (i = 0; i < 8; i++) {
		c[2 * i] = t[15 - 2 * i];
		c[2 * i + 1] = t[2 * i];
	}
	UNROLL
	for (i = 0; i < 8; i++)
		sine_turn(c, s, 2 * i, 1 + 2 * i, 31 - 4 * i);
	UNROLL
	for (i = 0; i < 8; i++)
		sine_cross(c, s, i, 8 + i);
	UNROLL
	for (i = 0; i < 4; i++)
		sine_turn(c, s, 8 + 2 * i, 9 + 2 * i, 28 - 16 * i);
	UNROLL
	for (i = 0; i < 4; i++)
		sine_cross(c, s, 8 + i, 12 + i);
	UNROLL
	for (i = 0; i < 4; i++)
		cross(c, i, 4 + i, false);
	UNROLL
	for (i = 0; i < 2; i++)
		UNROLL
		for (j = 0; j < 2; j++)
			sine_turn(c, s, 4 + 8 * i + 3 * j, 5 + 8 * i + j, 24 -
			    16 * j);
	UNROLL
	for (i = 0; i < 2; i++)
		UNROLL
		for (j = 0; j < 2; j++)
			sine_cross(c, s, 4 + 8 * j + i, 6 + 8 * j + i);
	UNROLL
	for (i = 0; i < 2; i++)
		UNROLL
		for (j = 0; j < 2; j++)
			cross(c, 8 * j + i, 2 + 8 * j + i, false);
	UNROLL
	for (i = 0; i < 2; i++)
		UNROLL
		for (j = 0; j < 2; j++)
			turn(c, 2 + 4 * j + 8 * i, 3 + 4 * j + 8 * i, 48 +
			    64 * (i ^ j), false);
	UNROLL
	for (i = 0; i < 16; i++) {
		int a = i >> 3, b = i >> 2 & 1, d = i >> 1 & 1, e = i & 1;

		t[i] = c[8 * (e ^ d) + 4 * (d ^ b) + 2 * (b ^ a) + a];
		if (i == 1 || i == 3 || i == 13 || i == 15)
			t[i] = minus(all(0), t[i]);
	}
}

/* ---- Both ways ---- */
static void
line_4(shorts *t, bool sines)
{
	shorts c[4];

	if (sines) {
		sine_4(t);
		return;
	}
	mixed_up(c, t, 2);
	cosine_4(c);
	memcpy(t, c, sizeof c);
}

static void
line_8(shorts *t, bool sines)
{
	shorts c[8];

	if (sines) {
		sine_8(t);
		return;
	}
	mixed_up(c, t, 3);
	cosine_4(c);
	cosine_round(c, 3);
	memcpy(t, c, sizeof c);
}

static void
line_16(shorts *t, bool sines)
{
	shorts c[16];

	if (sines) {
		sine_16(t);
		return;
	}
	mixed_up(c, t, 4);
	cosine_4(c);
	cosine_round(c, 3);
	cosine_round(c, 4);
	memcpy(t, c, sizeof c);
}

static void
line_32(shorts *t, bool sines)
{
	shorts c[32];

	(void)sines;
	mixed_up(c, t, 5);
	cosine_4(c);
	cosine_round(c, 3);
	cosine_round(c, 4);
	cosine_round(c, 5);
	memcpy(t, c, sizeof c);
}

/* Rows and columns of 8 by 8 change places. */
INLINE void
exchange(shorts *v)
{
#ifdef __SSE2__
	__m128i a[8], b[8];
	int i;

	UNROLL
	for (i = 0; i < 4; i++) {
		a[2 * i] = _mm_unpacklo_epi16((__m128i)v[i], (__m128i)v[i +
		    4]);
		a[2 * i + 1] = _mm_unpackhi_epi16((__m128i)v[i], (__m128i)v[i +
		    4]);
	}
	UNROLL
	for (i = 0; i < 4; i++) {
		b[2 * i] = _mm_unpacklo_epi16(a[i], a[i + 4]);
		b[2 * i + 1] = _mm_unpackhi_epi16(a[i], a[i + 4]);
	}
	UNROLL
	for (i = 0; i < 4; i++) {
		v[2 * i] = (shorts)_mm_unpacklo_epi16(b[i], b[i + 4]);
		v[2 * i + 1] = (shorts)_mm_unpackhi_epi16(b[i], b[i + 4]);
	}
#else
	int16_t t[8][8], u[8][8];
	int i, k;

	memcpy(t, v, sizeof t);
	for (i = 0; i < 8; i++)
		for (k = 0; k < 8; k++)
			u[k][i] = t[i][k];
	memcpy(v, u, sizeof u);
#endif
}

/* Four numbers without any loss */
static void
line_exact(int *t, int step, int shift)
{
	int a = t[0] >> shift, c = t[step] >> shift, d = t[2 * step] >> shift;
	int b = t[3 * step] >> shift, e;

	a += c;
	d -= b;
	e = (a - d) >> 1;
	b = e - b;
	c = e - c;
	t[0] = a - b;
	t[step] = b;
	t[2 * step] = c;
	t[3 * step] = d + c;
}

static void
undo_exact(int16_t *c, uint8_t *to, int stride)
{
	int t[16], i, k;

	for (i = 0; i < 16; i++)
		t[i] = c[(i & 3) * 4 + (i >> 2)];
	for (i = 0; i < 4; i++)
		line_exact(t + i * 4, 1, 2);
	for (i = 0; i < 4; i++)
		line_exact(t + i, 4, 0);
	for (i = 0; i < 4; i++, to += stride)
		for (k = 0; k < 4; k++)
			to[k] = to_byte(to[k] + t[i * 4 + k]);
	memset(c, 0, 16 * sizeof *c);
}

void
film_undo(int16_t *c, int size, bool across, bool down, int rows, uint8_t *to,
    int stride)
{
	static void (*const line[4])(shorts *, bool) = { line_4, line_8,
	    line_16, line_32 };
	/* All of the first pass, as strips of 8 columns */
	shorts t[32], v[4][32], add;
	int n, i, k, x, shift, v0;

	if (size < 0) {
		undo_exact(c, to, stride);
		return;
	}
	n = 4 << size;
	shift = size == 3 ? 6 : size + 4;
	if (rows == 1 && !across && !down) {
		/* Perhaps there's only one coefficient. */
		for (i = 1; i < n && c[i * n] == 0; i++)
			;
		if (i == n) {
			v0 = (c[0] * 11585 + 8192) >> 14;
			v0 = (v0 * 11585 + 8192) >> 14;
			add = all((v0 + (1 << (shift - 1))) >> shift);
			c[0] = 0;
			for (i = 0; i < n; i++, to += stride)
				if (n == 4)
					shorts_store(to, shorts_load4(to) + add,
					    4);
				else
					for (x = 0; x < n; x += 8)
						shorts_store(to + x,
						    shorts_load(to + x) + add,
						    8);
			return;
		}
	}
	if (n == 4) {
		shorts u[8] = { { 0 } };

		for (k = 0; k < 4; k++) {
			memcpy(&u[k], c + k * 4, 8);
			memset(c + k * 4, 0, 8);
		}
		line_4(u, across);
		exchange(u);
		line_4(u, down);
		add = all(1 << (shift - 1));
		for (i = 0; i < 4; i++, to += stride)
			shorts_store(to, shorts_load4(to) + (plus(u[i], add) >>
			    shift), 4);
		return;
	}
	for (i = 0; i < n; i += 8) {
		if (i >= rows) {
			for (x = 0; x < n; x += 8)
				memset(&v[x / 8][i], 0, 8 * sizeof t[0]);
			continue;
		}
		for (k = 0; k < n; k++) {
			memcpy(&t[k], c + k * n + i, sizeof t[0]);
			memset(c + k * n + i, 0, sizeof t[0]);
		}
		line[size](t, across);
		for (x = 0; x < n; x += 8) {
			memcpy(&v[x / 8][i], t + x, 8 * sizeof t[0]);
			exchange(&v[x / 8][i]);
		}
	}
	add = all(1 << (shift - 1));
	for (x = 0; x < n; x += 8) {
		line[size](v[x / 8], down);
		for (i = 0; i < n; i++)
			shorts_store(to + i * stride + x, shorts_load(to + i *
			    stride + x) + (plus(v[x / 8][i], add) >> shift),
			    8);
	}
}

/* ---- Guesses ---- */
static uint8_t
of2(int a, int b)
{
	return (uint8_t)((a + b + 1) >> 1);
}

static uint8_t
of3(int a, int b, int c)
{
	return (uint8_t)((a + 2 * b + c + 2) >> 2);
}

static void
guess_mean(uint8_t *to, int stride, int bits, const uint8_t *up,
    const uint8_t *left, bool has_up, bool has_left)
{
	int n = 1 << bits, i, sum = 0, v = 128;

	for (i = 0; i < n; i++)
		sum += (has_up ? up[i] : 0) + (has_left ? left[i] : 0);
	if (has_up && has_left)
		v = (sum + n) >> (bits + 1);
	else if (has_up || has_left)
		v = (sum + n / 2) >> bits;
	for (i = 0; i < n; i++)
		memset(to + i * stride, v, (size_t)n);
}

/* All that go down to the right have the same pixels on each such line: e goes
 * from the lowest one on the left up, over the corner and to the right, and
 * how that's mixed depends on the angle. */
static void
guess_down(uint8_t *to, int stride, int n, int way, const uint8_t *up,
    const uint8_t *left)
{
	uint8_t edge[65], *e = edge + 32, line[32 + 32], two[32 + 32];
	int i, k;

	for (i = 0; i < n; i++)
		e[-1 - i] = left[i];
	memcpy(e, up - 1, (size_t)n + 1);
	switch (way) {
	case 4:			/* 135 degrees */
		for (i = 1 - n; i < n; i++)
			line[32 + i] = of3(e[i - 1], e[i], e[i + 1]);
		for (i = 0; i < n; i++)
			memcpy(to + i * stride, line + 32 - i, (size_t)n);
		break;
	case 5:			/* 117 */
		for (k = 0; k < n; k++) {
			line[32 + k] = of2(e[k], e[k + 1]);
			two[32 + k] = of3(e[k - 1], e[k], e[k + 1]);
		}
		for (i = 2; i < n; i++)
			(i & 1 ? two : line)[32 - i / 2] = of3(e[-i], e[1 -
			    i], e[2 - i]);
		for (i = 0; i < n; i++)
			memcpy(to + i * stride, (i & 1 ? two : line) + 32 -
			    i / 2, (size_t)n);
		break;
	default:		/* 153 */
		for (i = 0; i < n; i++) {
			/* From the lowest line on, two for each */
			two[2 * (n - 1 - i)] = of2(e[-i], e[-1 - i]);
			two[2 * (n - 1 - i) + 1] = of3(e[1 - i], e[-i], e[-1 -
			    i]);
		}
		for (k = 2; k < n; k++)
			line[k - 2] = of3(e[k - 2], e[k - 1], e[k]);
		for (i = 0; i < n; i++)
			for (k = 0; k < n; k++) {
				int at = 2 * (n - 1 - i) + k;

				to[i * stride + k] = at < 2 * n ? two[at] :
				    line[at - 2 * n];
			}
		break;
	}
}

void
film_guess(uint8_t *to, int stride, int bits, int way, const uint8_t *up,
    const uint8_t *left, bool has_up, bool has_left)
{
	int n = 4 << ((bits - 2) & 3), i, k;	/* from 4 to 32 */
	uint8_t line[2][64 + 32];

	switch (way) {
	case 0:
		guess_mean(to, stride, bits, up, left, has_up, has_left);
		break;
	case 1:
		for (i = 0; i < n; i++)
			memcpy(to + i * stride, up, (size_t)n);
		break;
	case 2:
		for (i = 0; i < n; i++)
			memset(to + i * stride, left[i], (size_t)n);
		break;
	case 3:			/* 45 degrees */
		for (i = 0; i < 2 * n - 2; i++)
			line[0][i] = of3(up[i], up[i + 1], up[i + 2]);
		line[0][i] = up[2 * n - 1];
		for (i = 0; i < n; i++)
			memcpy(to + i * stride, line[0] + i, (size_t)n);
		break;
	case 7:			/* 207 */
		for (i = 0; i < n; i++) {
			int b = left[i + 1 < n ? i + 1 : n - 1];

			line[0][2 * i] = of2(left[i], b);
			line[0][2 * i + 1] = of3(left[i], b, left[i + 2 < n ?
			    i + 2 : n - 1]);
		}
		memset(line[0] + 2 * n, left[n - 1], (size_t)n);
		for (i = 0; i < n; i++)
			memcpy(to + i * stride, line[0] + 2 * i, (size_t)n);
		break;
	case 8:			/* 63 */
		for (i = 0; i < n + n / 2; i++) {
			line[0][i] = of2(up[i], up[i + 1]);
			line[1][i] = of3(up[i], up[i + 1], up[i + 2 < 2 * n ?
			    i + 2 : 2 * n - 1]);
		}
		for (i = 0; i < n; i++)
			memcpy(to + i * stride, line[i & 1] + i / 2,
			    (size_t)n);
		break;
	case 9:
		for (i = 0; i < n; i++, to += stride) {
			shorts by = all(left[i] - up[-1]);

			if (n == 4)
				shorts_store(to, shorts_load(up) + by, 4);
			else
				for (k = 0; k < n; k += 8)
					shorts_store(to + k, shorts_load(up +
					    k) + by, 8);
		}
		break;
	default:
		guess_down(to, stride, n, way, up, left);
		break;
	}
}

/* ---- Smoothing ---- */
INLINE shorts
least(shorts a, shorts b)
{
#ifdef __SSE2__
	return (shorts)_mm_min_epi16((__m128i)a, (__m128i)b);
#else
	shorts m = a < b;

	return (a & m) | (b & ~m);
#endif
}

INLINE shorts
most(shorts a, shorts b)
{
#ifdef __SSE2__
	return (shorts)_mm_max_epi16((__m128i)a, (__m128i)b);
#else
	shorts m = a > b;

	return (a & m) | (b & ~m);
#endif
}

INLINE shorts
apart(shorts a, shorts b)
{
	return most(a, b) - least(a, b);
}

INLINE shorts
in_range(shorts v)
{
	return least(most(v, all(-128)), all(127));
}

INLINE bool
any(shorts v)
{
#ifdef __SSE2__
	return _mm_movemask_epi8((__m128i)v) != 0;
#else
	int64_t q[2];

	memcpy(q, &v, sizeof q);
	return (q[0] | q[1]) != 0;
#endif
}

INLINE shorts
either(shorts mask, shorts yes, shorts no)
{
	return (yes & mask) | (no & ~mask);
}

/* The mean of 1 << bits around each of the n on both sides */
INLINE void
wide_mean(const shorts *q, shorts *to, const int n, const int bits)
{
	shorts sum = all(1 << (bits - 1)) + q[-n - 1] * all(n);
	int i;

	/* For the first one: itself twice, n before and n after */
	UNROLL
	for (i = -n; i <= 0; i++)
		sum += q[i];
	sum += q[-n];
	UNROLL
	for (i = -n; i < n; i++) {
		to[i] = sum >> bits;
		if (i + 1 < n)
			sum += q[i + 1] - q[i] + q[i + n + 1 > n ? n : i + n +
			    1] - q[i - n < -n - 1 ? -n - 1 : i - n];
	}
}

/* q has the pixels before the edge, down to -8, and after it. How many on each
 * side have changed? */
INLINE int
smooth_them(shorts *q, int wide, int level, int in)
{
	const shorts one = all(1), middle = all(128);
	shorts limit = all(in), rough, over, flat, flat2 = { 0 }, f, f1, f2;
	shorts p1, p0, q0, q1, n[8], m3[8], m7[16];
	int i;

	over = most(most(apart(q[-4], q[-3]), apart(q[-3], q[-2])),
	    most(apart(q[2], q[1]), apart(q[3], q[2])));
	rough = most(apart(q[-2], q[-1]), apart(q[1], q[0]));
	over = most(over, rough) > limit;
	over |= apart(q[-1], q[0]) * all(2) + (apart(q[-2], q[1]) >> 1) >
	    all(2 * (level + 2) + in);
	if (!any(~over))
		return 0;
	rough = rough > all(level >> 4);
	/* Few pixels */
	p1 = q[-2] - middle;
	p0 = q[-1] - middle;
	q0 = q[0] - middle;
	q1 = q[1] - middle;
	f = in_range(p1 - q1) & rough;
	f = in_range(f + all(3) * (q0 - p0));
	f1 = least(f + all(4), all(127)) >> 3;
	f2 = least(f + all(3), all(127)) >> 3;
	f = ((f1 + one) >> 1) & ~rough;
	n[2] = in_range(p1 + f) + middle;
	n[3] = in_range(p0 + f2) + middle;
	n[4] = in_range(q0 - f1) + middle;
	n[5] = in_range(q1 - f) + middle;
	if (wide == 0) {
		UNROLL
		for (i = 2; i < 6; i++)
			q[i - 4] = either(over, q[i - 4], n[i]);
		return 2;
	}
	n[1] = q[-3];
	n[6] = q[2];
	flat = most(most(apart(q[-2], q[-1]), apart(q[1], q[0])),
	    most(apart(q[-3], q[-1]), apart(q[2], q[0])));
	flat = most(flat, most(apart(q[-4], q[-1]), apart(q[3], q[0])));
	flat = (flat <= one) & ~over;
	if (!any(flat)) {
		UNROLL
		for (i = 2; i < 6; i++)
			q[i - 4] = either(over, q[i - 4], n[i]);
		return 2;
	}
	wide_mean(q, m3 + 4, 3, 3);
	if (wide == 2) {
		UNROLL
		for (i = 4; i < 8; i++)
			flat2 = most(flat2, most(apart(q[-i - 1], q[-1]),
			    apart(q[i], q[0])));
		flat2 = (flat2 <= one) & flat;
		if (any(flat2)) {
			wide_mean(q, m7 + 8, 7, 4);
			UNROLL
			for (i = -7; i < 7; i++) {
				f = i < -3 || i > 2 ? q[i] : either(over, q[i],
				    either(flat, m3[4 + i], n[4 + i]));
				q[i] = either(flat2, m7[8 + i], f);
			}
			return 7;
		}
	}
	UNROLL
	for (i = -3; i < 3; i++)
		q[i] = either(over, q[i], either(flat, m3[4 + i], n[4 + i]));
	return 3;
}

/* 8 lines of 8 pixels to 8 columns, and back */
INLINE void
sideways_load(shorts *v, const uint8_t *p, int stride)
{
#ifdef __SSE2__
	__m128i a[4], b[4], c;
	const __m128i zero = _mm_setzero_si128();
	int i;

	UNROLL
	for (i = 0; i < 4; i++)
		a[i] = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(p +
		    i * stride)), _mm_loadl_epi64((const __m128i *)(p + (i +
		    4) * stride)));
	b[0] = _mm_unpacklo_epi8(a[0], a[2]);
	b[1] = _mm_unpackhi_epi8(a[0], a[2]);
	b[2] = _mm_unpacklo_epi8(a[1], a[3]);
	b[3] = _mm_unpackhi_epi8(a[1], a[3]);
	UNROLL
	for (i = 0; i < 2; i++) {
		c = _mm_unpacklo_epi8(b[i], b[i + 2]);
		v[4 * i] = (shorts)_mm_unpacklo_epi8(c, zero);
		v[4 * i + 1] = (shorts)_mm_unpackhi_epi8(c, zero);
		c = _mm_unpackhi_epi8(b[i], b[i + 2]);
		v[4 * i + 2] = (shorts)_mm_unpacklo_epi8(c, zero);
		v[4 * i + 3] = (shorts)_mm_unpackhi_epi8(c, zero);
	}
#else
	int i;

	for (i = 0; i < 8; i++)
		v[i] = shorts_load(p + i * stride);
	exchange(v);
#endif
}

INLINE void
sideways_store(uint8_t *p, int stride, const shorts *v)
{
	shorts t[8];
	int i;

	memcpy(t, v, sizeof t);
	exchange(t);
	UNROLL
	for (i = 0; i < 8; i++)
		shorts_store(p + i * stride, t[i], 8);
}

void
film_smooth(uint8_t *p, int stride, bool flat, int wide, int level, int in)
{
	shorts v[16];
	int i, n, from = wide == 2 ? 8 : 4;

	if (flat) {
		for (i = -from; i < from; i++)
			v[8 + i] = shorts_load(p + i * stride);
		n = smooth_them(v + 8, wide, level, in);
		for (i = -n; i < n; i++)
			shorts_store(p + i * stride, v[8 + i], 8);
		return;
	}
	if (wide < 2) {
		sideways_load(v + 4, p - 4, stride);
		if (smooth_them(v + 8, wide, level, in) > 0)
			sideways_store(p - 4, stride, v + 4);
		return;
	}
	sideways_load(v, p - 8, stride);
	sideways_load(v + 8, p, stride);
	n = smooth_them(v + 8, wide, level, in);
	if (n == 7) {
		sideways_store(p - 8, stride, v);
		sideways_store(p, stride, v + 8);
	} else if (n > 0)
		sideways_store(p - 4, stride, v + 4);
}
