/* SPDX-License-Identifier: 0BSD */
/* What the kinds of film share */
#ifndef FILMINT_H
#define FILMINT_H

#include <string.h>

#include "film.h"

/* A picture that others are made from */
struct image {
	int uses;
	int w, h;		/* of the first plane; the others are smaller */
	int sx, sy;
	int space;
	bool full;
	uint8_t *p[3];
	int s[3];		/* bytes from one line to the next */
	size_t room;
	uint8_t *mem;
	struct image *next;	/* of those that aren't used */
	void *more;		/* free()d with it */
	size_t more_room;
};

/* Those that aren't used now: a film needs new ones all the time. */
struct images {
	struct image *spare;
	int n;
};

/* For w times h pixels and a border on the left and above of 32. NULL if
 * there's no room. */
struct image *image_new(struct images *all, int w, int h, int sx, int sy);
void image_keep(struct images *all, struct image **to, struct image *i);
void images_free(struct images *all);

/* w times h pixels moved from x, y in another picture of size pw, ph: outside
 * of that it goes on with the last pixel. Each new one is a mix of 8 across and
 * 8 down, from 3 before it on; NULL if it's just the one. mean: together with
 * what's there. */
void film_move(uint8_t *to, int ts, const uint8_t *from, int fs, int pw,
    int ph, int x, int y, int w, int h, const int16_t *across,
    const int16_t *down, bool mean);

/* ---- VP9, all on pixels ---- */
/* c has the coefficients of 4 << size pixels on each side, with columns and
 * rows exchanged, in the first rows only; afterwards it's all 0. across, down:
 * with sines in that direction. size -1: 4 without any loss. */
void film_undo(int16_t *c, int size, bool across, bool down, int rows,
    uint8_t *to, int stride);
/* Guess 1 << bits pixels on each side from those above, from up[-1] on, twice
 * as many as that, and to the left. The rest as in vp9.c. */
void film_guess(uint8_t *to, int stride, int bits, int way, const uint8_t *up,
    const uint8_t *left, bool has_up, bool has_left);
/* Eight pixels along an edge, before p. by: over it. wide: 0 to 2 */
void film_smooth(uint8_t *p, int stride, bool flat, int wide, int level,
    int in);

static inline uint8_t
to_byte(int v)
{
	return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/* ---- 8 at once ---- */
typedef int16_t shorts __attribute__((vector_size(16)));
typedef uint8_t bytes8 __attribute__((vector_size(8)));

#ifdef __SSE2__
#include <emmintrin.h>
#endif

static inline shorts
shorts_load(const uint8_t *p)
{
#ifdef __SSE2__
	return (shorts)_mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)p),
	    _mm_setzero_si128());
#else
	bytes8 b;

	memcpy(&b, p, 8);
	return __builtin_convertvector(b, shorts);
#endif
}

/* Only 4: what's next to them may be another thread's. */
static inline shorts
shorts_load4(const uint8_t *p)
{
	uint8_t few[8] = { 0 };

	memcpy(few, p, 4);
	return shorts_load(few);
}

/* n of them, 4 or 8, cut to what a byte can have */
static inline void
shorts_store(uint8_t *p, shorts v, int n)
{
#ifdef __SSE2__
	__m128i b = _mm_packus_epi16((__m128i)v, (__m128i)v);

	if (n == 8)
		_mm_storel_epi64((__m128i *)p, b);
	else {
		int32_t i = _mm_cvtsi128_si32(b);

		memcpy(p, &i, 4);
	}
#else
	bytes8 b;

	v &= v > 0;
	v |= v > 255;		/* its low byte is then 255 */
	b = __builtin_convertvector(v, bytes8);
	memcpy(p, &b, (size_t)n);
#endif
}

#endif
