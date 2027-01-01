/* SPDX-License-Identifier: 0BSD */
/* AV1: 8 samples at once */
#ifndef AV1PIX_H
#define AV1PIX_H

#include "av1int.h"

#ifdef __SSE2__
#include <emmintrin.h>
#endif

#define INLINE static inline __attribute__((always_inline))

typedef int16_t shorts __attribute__((vector_size(16)));
typedef uint16_t ushorts __attribute__((vector_size(16)));
typedef int32_t longs __attribute__((vector_size(16)));

typedef uint32_t ulongs __attribute__((vector_size(16)));

struct wide {
	longs a, b;
};

INLINE shorts
load(const void *p)
{
	shorts v;

	memcpy(&v, p, 16);
	return v;
}

INLINE void
store(void *p, shorts v, int n)
{
#ifdef __SSE2__
	if (n >= 8)
		_mm_storeu_si128((__m128i *)p, (__m128i)v);
	else if (n == 4)
		_mm_storel_epi64((__m128i *)p, (__m128i)v);
	else
		memcpy(p, &v, (size_t)n * 2);
#else
	memcpy(p, &v, (size_t)(n < 8 ? n : 8) * 2);
#endif
}

INLINE shorts
all(int v)
{
	return (int16_t)v - (shorts){ 0 };
}

INLINE longs
all_long(int v)
{
	return v - (longs){ 0 };
}

/* What's too large is cut off. */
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

INLINE shorts
times(shorts a, shorts b)
{
	return (shorts)((ushorts)a * (ushorts)b);
}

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
clipped(shorts v, shorts top)
{
	return most(least(v, top), (shorts){ 0 });
}

/* a * p + b * q, each of them */
INLINE struct wide
sums(shorts a, shorts b, shorts p, shorts q)
{
#ifdef __SSE2__
	return (struct wide){ (longs)_mm_madd_epi16(_mm_unpacklo_epi16(
	    (__m128i)a, (__m128i)b), _mm_unpacklo_epi16((__m128i)p,
	    (__m128i)q)), (longs)_mm_madd_epi16(_mm_unpackhi_epi16((__m128i)a,
	    (__m128i)b), _mm_unpackhi_epi16((__m128i)p, (__m128i)q)) };
#else
	struct wide w;
	int i;

	for (i = 0; i < 4; i++) {
		w.a[i] = a[i] * p[i] + b[i] * q[i];
		w.b[i] = a[i + 4] * p[i + 4] + b[i + 4] * q[i + 4];
	}
	return w;
#endif
}

INLINE struct wide
both(struct wide a, struct wide b)
{
	return (struct wide){ a.a + b.a, a.b + b.b };
}

/* Shifted to the right, and cut to what fits */
INLINE shorts
narrow(struct wide w, int add, int shift)
{
	w.a = (w.a + all_long(add)) >> shift;
	w.b = (w.b + all_long(add)) >> shift;
#ifdef __SSE2__
	return (shorts)_mm_packs_epi32((__m128i)w.a, (__m128i)w.b);
#else
	shorts v;
	int i;

	for (i = 0; i < 4; i++) {
		v[i] = (int16_t)clip(w.a[i], -32768, 32767);
		v[i + 4] = (int16_t)clip(w.b[i], -32768, 32767);
	}
	return v;
#endif
}

INLINE bool
any(shorts v)
{
#ifdef __SSE2__
	return _mm_movemask_epi8((__m128i)v) != 0;
#else
	int16_t i[8];
	int k, a = 0;

	memcpy(i, &v, sizeof(i));
	for (k = 0; k < 8; k++)
		a |= i[k];
	return a != 0;
#endif
}

INLINE shorts
apart(shorts a, shorts b)
{
	return most(minus(a, b), minus(b, a));
}

/* a where m is set, or else b */
INLINE shorts
either(shorts m, shorts a, shorts b)
{
	return (a & m) | (b & ~m);
}

/* Rows and columns of 8 times 8 change places. */
INLINE void
exchange(shorts *v)
{
	int i;

#ifdef __SSE2__
	__m128i a[8], b[8];

	for (i = 0; i < 4; i++) {
		a[2 * i] = _mm_unpacklo_epi16((__m128i)v[i], (__m128i)v[i +
		    4]);
		a[2 * i + 1] = _mm_unpackhi_epi16((__m128i)v[i], (__m128i)v[i +
		    4]);
	}
	for (i = 0; i < 4; i++) {
		b[2 * i] = _mm_unpacklo_epi16(a[i], a[i + 4]);
		b[2 * i + 1] = _mm_unpackhi_epi16(a[i], a[i + 4]);
	}
	for (i = 0; i < 4; i++) {
		v[2 * i] = (shorts)_mm_unpacklo_epi16(b[i], b[i + 4]);
		v[2 * i + 1] = (shorts)_mm_unpackhi_epi16(b[i], b[i + 4]);
	}
#else
	shorts w[8];
	int j;

	memcpy(w, v, sizeof(w));
	for (i = 0; i < 8; i++)
		for (j = 0; j < 8; j++)
			v[i][j] = w[j][i];
#endif
}

/* All 8 products together */
INLINE int
dot(shorts a, shorts b)
{
#ifdef __SSE2__
	longs s = (longs)_mm_madd_epi16((__m128i)a, (__m128i)b);

	return s[0] + s[1] + s[2] + s[3];
#else
	int i, s = 0;

	for (i = 0; i < 8; i++)
		s += a[i] * b[i];
	return s;
#endif
}

#endif
