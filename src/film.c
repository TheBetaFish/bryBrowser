/* SPDX-License-Identifier: 0BSD */
/* Films: what all kinds need, and from their pictures to pixels. */
#include "filmint.h"

#include <stdlib.h>
#include <string.h>

#define MARGIN 32

struct film {
	int kind;
	struct vp8 *vp8;
	struct vp9 *vp9;
	struct av1 *av1;
};

struct film *
film_new(int kind, const uint8_t *head, size_t n)
{
	struct film *f;
	struct frame none;

	if (kind != FILM_VP8 && kind != FILM_VP9 && kind != FILM_AV1)
		return NULL;
	f = xcalloc(1, sizeof *f);
	f->kind = kind;
	if (kind == FILM_VP8)
		f->vp8 = vp8_new();
	else if (kind == FILM_VP9)
		f->vp9 = vp9_new();
	else {
		f->av1 = av1_new();
		if (n > 4)
			av1_read(f->av1, head + 4, n - 4, &none);
	}
	return f;
}

bool
film_read(struct film *f, const uint8_t *data, size_t n, struct frame *out)
{
	return f->kind == FILM_VP8 ? vp8_read(f->vp8, data, n, out) :
	    f->kind == FILM_VP9 ? vp9_read(f->vp9, data, n, out) :
	    av1_read(f->av1, data, n, out);
}

void
film_free(struct film *f)
{
	if (f == NULL)
		return;
	if (f->kind == FILM_VP8)
		vp8_free(f->vp8);
	else if (f->kind == FILM_VP9)
		vp9_free(f->vp9);
	else
		av1_free(f->av1);
	free(f);
}

bool
film_key(int kind, const uint8_t *p, size_t n)
{
	int bits, at;

	if (n == 0)
		return false;
	if (kind == FILM_VP8)
		return (p[0] & 1) == 0;
	/* 2 bits, the profile's two, one more for profile 3, then whether it's
	 * shown again and whether it needs others */
	bits = p[0];
	at = (bits & 0x30) == 0x30 ? 2 : 3;
	return bits >> 6 == 2 && (bits >> at & 1) == 0 &&
	    (bits >> (at - 1) & 1) == 0;
}

/* ---- Room for pictures ---- */
struct image *
image_new(struct images *all, int w, int h, int sx, int sy)
{
	struct image *i, **at;
	size_t s[3], high[3], room = 0, to;
	int k;

	for (k = 0; k < 3; k++) {
		s[k] = (size_t)(k ? (w + sx) >> sx : w) + 2 * MARGIN;
		s[k] = (s[k] + 63) & ~(size_t)63;
		high[k] = (size_t)(k ? (h + sy) >> sy : h) + MARGIN + 1;
		room += s[k] * high[k];
	}
	room += 64;
	for (at = &all->spare; (i = *at) != NULL; at = &i->next)
		if (i->room == room)
			break;
	if (i != NULL) {
		*at = i->next;
		all->n--;
	} else {
		if ((i = calloc(1, sizeof *i)) == NULL)
			return NULL;
		if ((i->mem = malloc(room)) == NULL) {
			free(i);
			return NULL;
		}
		/* What a broken film leaves out is black. */
		memset(i->mem, 0, room);
		i->room = room;
	}
	i->next = NULL;
	i->uses = 0;
	i->w = w;
	i->h = h;
	i->sx = sx;
	i->sy = sy;
	for (to = 0, k = 0; k < 3; k++) {
		i->p[k] = i->mem + to + s[k] * MARGIN + MARGIN;
		i->s[k] = (int)s[k];
		to += s[k] * high[k];
	}
	return i;
}

void
image_keep(struct images *all, struct image **to, struct image *i)
{
	struct image *old = *to;

	if (i != NULL)
		i->uses++;
	*to = i;
	if (old == NULL || --old->uses > 0)
		return;
	old->next = all->spare;
	all->spare = old;
	/* After a change of size the old ones are of no use. */
	if (++all->n > 12) {
		for (to = &all->spare; (*to)->next != NULL; )
			to = &(*to)->next;
		free((*to)->mem);
		free((*to)->more);
		free(*to);
		*to = NULL;
		all->n--;
	}
}

void
images_free(struct images *all)
{
	struct image *i;

	while ((i = all->spare) != NULL) {
		all->spare = i->next;
		free(i->mem);
		free(i->more);
		free(i);
	}
	all->n = 0;
}

/* ---- Moving ---- */
/* Everything is less by 128 while it's counted, so that it fits. */
static inline shorts
mix(const uint8_t *p, int by, const shorts *t)
{
	const shorts less = { 128, 128, 128, 128, 128, 128, 128, 128 };
	shorts v = (shorts_load(p) - less) * t[0];

	v += (shorts_load(p + by) - less) * t[1];
	v += (shorts_load(p + 2 * by) - less) * t[2];
	v += (shorts_load(p + 3 * by) - less) * t[3];
	v += (shorts_load(p + 4 * by) - less) * t[4];
	v += (shorts_load(p + 5 * by) - less) * t[5];
	v += (shorts_load(p + 6 * by) - less) * t[6];
	v += (shorts_load(p + 7 * by) - less) * t[7];
	return ((v + 64) >> 7) + less;
}

static inline void
put(uint8_t *to, shorts v, int n, bool mean)
{
	if (mean) {
		shorts over = v > 255;

		v &= v > 0;
		v = (v & ~over) | (over & 255);
		v = (v + shorts_load(to) + 1) >> 1;
	}
	shorts_store(to, v, n);
}

/* by: from one of the 8 to the next. One pixel wide or two come from VP9's
 * smallest blocks for the colors. */
static void
mixed(uint8_t *to, int ts, const uint8_t *from, int fs, int w, int h, int by,
    const int16_t *taps, bool mean)
{
	shorts t[8];
	uint8_t few[8];
	int i, x;

	for (i = 0; i < 8; i++)
		t[i] = taps[i] - (shorts){ 0 };
	from -= 3 * by;
	for (; h > 0; h--, to += ts, from += fs) {
		if (w >= 8)
			for (x = 0; x < w; x += 8)
				put(to + x, mix(from + x, by, t), 8, mean);
		else if (w == 4) {
			if (mean) {
				memcpy(few, to, 4);
				put(few, mix(from, by, t), 8, true);
				memcpy(to, few, 4);
			} else
				put(to, mix(from, by, t), 4, false);
		} else {
			memset(few, 0, sizeof few);
			memcpy(few, to, (size_t)w);
			put(few, mix(from, by, t), 8, mean);
			memcpy(to, few, (size_t)w);
		}
	}
}

static void
copied(uint8_t *to, int ts, const uint8_t *from, int fs, int w, int h,
    bool mean)
{
	int x;

	for (; h > 0; h--, to += ts, from += fs)
		if (!mean)
			memcpy(to, from, (size_t)w);
		else
			for (x = 0; x < w; x++)
				to[x] = (uint8_t)((to[x] + from[x] + 1) >> 1);
}

void
film_move(uint8_t *to, int ts, const uint8_t *from, int fs, int pw, int ph,
    int x, int y, int w, int h, const int16_t *across, const int16_t *down,
    bool mean)
{
	uint8_t edge[(64 + 8) * (64 + 16)], half[64 * (64 + 8)];
	const uint8_t *row;
	int i, k, at;

	if (x < 3 || y < 3 || x + w + 5 > pw || y + h + 5 > ph) {
		for (i = 0; i < h + 7; i++) {
			at = y - 3 + i;
			row = from + (at < 0 ? 0 : at >= ph ? ph - 1 : at) *
			    (ptrdiff_t)fs;
			for (k = 0; k < w + 7; k++) {
				at = x - 3 + k;
				edge[i * 80 + k] = row[at < 0 ? 0 : at >= pw ?
				    pw - 1 : at];
			}
		}
		from = edge + 3 * 80 + 3;
		fs = 80;
	} else
		from += y * (ptrdiff_t)fs + x;
	if (across && down) {
		mixed(half, 64, from - 3 * fs, fs, w, h + 7, 1, across, false);
		mixed(to, ts, half + 3 * 64, 64, w, h, 64, down, mean);
	} else if (across)
		mixed(to, ts, from, fs, w, h, 1, across, mean);
	else if (down)
		mixed(to, ts, from, fs, w, h, fs, down, mean);
	else
		copied(to, ts, from, fs, w, h, mean);
}

/* ---- Pixels ---- */
/* How red, green and blue follow, in 64ths */
struct mix {
	int base, light, rv, gu, gv, bu;
};

static struct mix
mix_for(const struct frame *f)
{
	/* The shares of red and blue in what's bright */
	static const double share[3][2] = { { 0.299, 0.114 },
	    { 0.2126, 0.0722 }, { 0.2627, 0.0593 } };
	double r = share[f->space > 2 ? 0 : f->space][0];
	double b = share[f->space > 2 ? 0 : f->space][1], g = 1 - r - b;
	double y = f->full ? 64 : 64 * 255 / 219.0;
	double c = f->full ? 64 : 64 * 255 / 224.0;

	return (struct mix){ f->full ? 0 : 16, (int)(y * 256 + 0.5),
	    (int)(2 * (1 - r) * c + 0.5), (int)(2 * b * (1 - b) / g * c +
	    0.5), (int)(2 * r * (1 - r) / g * c + 0.5),
	    (int)(2 * (1 - b) * c + 0.5) };
}

/* u and v are as wide as y here. */
static void
row_paint(uint32_t *px, const uint8_t *y, const uint8_t *u, const uint8_t *v,
    int n, const struct mix *m)
{
	int i, l, cb, cr;

#ifdef __SSE2__
	const __m128i base = _mm_set1_epi16((short)m->base);
	const __m128i light = _mm_set1_epi16((short)m->light);
	const __m128i mid = _mm_set1_epi16(128), zero = _mm_setzero_si128();
	const __m128i rv = _mm_set1_epi16((short)m->rv);
	const __m128i gu = _mm_set1_epi16((short)m->gu);
	const __m128i gv = _mm_set1_epi16((short)m->gv);
	const __m128i bu = _mm_set1_epi16((short)m->bu);
	const __m128i up = _mm_set1_epi16(32), all = _mm_set1_epi8(-1);
	__m128i a, b, c, red, green, blue;

#define EIGHT(p) _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(p)), zero)
	for (i = 0; i + 8 <= n; i += 8) {
		/* In 64ths. What's darker than black is black. */
		a = _mm_slli_epi16(_mm_subs_epu16(EIGHT(y + i), base), 7);
		a = _mm_mulhi_epu16(a, light);
		a = _mm_add_epi16(_mm_slli_epi16(a, 1), up);
		b = _mm_sub_epi16(EIGHT(u + i), mid);
		c = _mm_sub_epi16(EIGHT(v + i), mid);
		red = _mm_srai_epi16(_mm_adds_epi16(a, _mm_mullo_epi16(c,
		    rv)), 6);
		green = _mm_srai_epi16(_mm_subs_epi16(a, _mm_add_epi16(
		    _mm_mullo_epi16(b, gu), _mm_mullo_epi16(c, gv))), 6);
		blue = _mm_srai_epi16(_mm_adds_epi16(a, _mm_mullo_epi16(b,
		    bu)), 6);
		a = _mm_unpacklo_epi8(_mm_packus_epi16(blue, blue),
		    _mm_packus_epi16(green, green));
		b = _mm_unpacklo_epi8(_mm_packus_epi16(red, red), all);
		_mm_storeu_si128((__m128i *)(px + i), _mm_unpacklo_epi16(a,
		    b));
		_mm_storeu_si128((__m128i *)(px + i + 4), _mm_unpackhi_epi16(a,
		    b));
	}
#undef EIGHT
#else
	i = 0;
#endif
	for (; i < n; i++) {
		l = y[i] < m->base ? 0 : y[i] - m->base;
		l = ((l << 7) * m->light >> 16) * 2 + 32;
		cb = u[i] - 128;
		cr = v[i] - 128;
		px[i] = 0xff000000 | (uint32_t)to_byte((l + m->rv * cr) >>
		    6) << 16 | (uint32_t)to_byte((l - m->gu * cb - m->gv *
		    cr) >> 6) << 8 | to_byte((l + m->bu * cb) >> 6);
	}
}

/* Colors for each pixel, when they're only there for each second one */
static void
widen(uint8_t *to, const uint8_t *from, int n)
{
	int i;

	for (i = 0; i + 1 < n; i++) {
		to[2 * i] = from[i];
		to[2 * i + 1] = (uint8_t)((from[i] + from[i + 1] + 1) >> 1);
	}
	to[2 * i] = to[2 * i + 1] = from[i];
}

/* The same from between four pixels: three parts of the nearest row and column,
 * one of the others */
static void
widen_middle(uint8_t *to, const uint8_t *from, const uint8_t *other, int n)
{
	int i, was = 3 * from[0] + other[0], is = was, next;

	for (i = 0; i < n; i++, was = is, is = next) {
		next = i + 1 < n ? 3 * from[i + 1] + other[i + 1] : is;
		to[2 * i] = (uint8_t)((3 * is + was + 8) >> 4);
		to[2 * i + 1] = (uint8_t)((3 * is + next + 8) >> 4);
	}
}

/* From samples of two bytes to those of one */
static void
shallow(uint8_t *to, const uint16_t *from, int n, int bits, bool full)
{
	int i, most = (1 << bits) - 1, up = bits - 8, v;

	if (bits == 8)
		for (i = 0; i < n; i++)
			to[i] = (uint8_t)from[i];
	else if (full)
		for (i = 0; i < n; i++)
			to[i] = (uint8_t)((from[i] * 255 + most / 2) / most);
	else
		for (i = 0; i < n; i++) {
			v = (from[i] + (1 << up >> 1)) >> up;
			to[i] = (uint8_t)(v > 255 ? 255 : v);
		}
}

static void
deep_paint(const struct frame *f, uint32_t *px)
{
	struct mix m = mix_for(f);
	int cw = (f->w + f->sx) >> f->sx, ch = (f->h + f->sy) >> f->sy, x, y, i;
	size_t room = (size_t)f->w + 16;
	uint8_t *mem = xmalloc(room * 7), *l = mem, *c[2], *u, *v;
	const uint16_t *at;

	memset(mem, 128, room * 7);
	for (y = 0; y < f->h; y++, px += f->w) {
		int cy = y >> f->sy, other = cy;

		shallow(l, f->deep[0] + y * (ptrdiff_t)f->ys, f->w, f->bits,
		    f->full);
		if (f->sy && f->middle)
			other = y & 1 ? (cy + 1 < ch ? cy + 1 : cy) : cy > 0 ?
			    cy - 1 : 0;
		for (i = 0; i < 2 && f->deep[1] != NULL; i++) {
			c[i] = mem + (size_t)(1 + i) * room;
			if ((y & f->sy) != 0 && !f->middle)
				continue;
			at = f->deep[1 + i] + cy * (ptrdiff_t)f->uvs;
			u = f->sx ? mem + 3 * room : c[i];
			shallow(u, at, cw, f->bits, f->full);
			if (!f->sx)
				continue;
			if (!f->middle) {
				widen(c[i], u, cw);
				continue;
			}
			v = mem + 4 * room;
			shallow(v, f->deep[1 + i] + other * (ptrdiff_t)f->uvs,
			    cw, f->bits, f->full);
			widen_middle(c[i], u, v, cw);
		}
		u = mem + room;
		v = u + room;
		if (f->space == 3)
			for (x = 0; x < f->w; x++)
				px[x] = 0xff000000 | (uint32_t)v[x] << 16 |
				    (uint32_t)l[x] << 8 | u[x];
		else
			row_paint(px, l, u, v, f->w, &m);
	}
	free(mem);
}

void
frame_paint(const struct frame *f, uint32_t *px)
{
	struct mix m = mix_for(f);
	int cw = (f->w + f->sx) >> f->sx, y, x;
	uint8_t *wide, *u, *v;

	if (f->deep[0] != NULL) {
		deep_paint(f, px);
		return;
	}
	wide = xmalloc((size_t)(cw + 8) * 4);

	for (y = 0; y < f->h; y++, px += f->w) {
		const uint8_t *l = f->y + y * (ptrdiff_t)f->ys;

		u = f->u + (y >> f->sy) * (ptrdiff_t)f->uvs;
		v = f->v + (y >> f->sy) * (ptrdiff_t)f->uvs;
		if (f->space == 3) {
			for (x = 0; x < f->w; x++)
				px[x] = 0xff000000 | (uint32_t)v[x] << 16 |
				    (uint32_t)l[x] << 8 | u[x];
			continue;
		}
		if (f->sx) {
			if ((y & f->sy) == 0) {
				widen(wide, u, cw);
				widen(wide + 2 * cw + 8, v, cw);
			}
			u = wide;
			v = wide + 2 * cw + 8;
		}
		row_paint(px, l, u, v, f->w, &m);
	}
	free(wide);
}
