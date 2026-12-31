/* SPDX-License-Identifier: 0BSD */
/* WebP pictures. The box around them and the kind that loses nothing are
 * written from Google's specifications of them. The other kind is a frame of
 * film, which vp8.c reads. */
#include "picture.h"

#include <stdlib.h>
#include <string.h>

#include "film.h"

/* ---- The kind that loses nothing ---- */

struct bits {
	const uint8_t *p, *end;
	uint64_t hold;
	int n;
	bool over;		/* read past the end */
};

static void
bits_fill(struct bits *b)
{
	while (b->n <= 56) {
		if (b->p < b->end)
			b->hold |= (uint64_t)*b->p++ << b->n;
		else if (b->n == 0)
			b->over = true;
		else if (b->p == b->end)
			break;
		b->n += 8;
		if (b->over)
			break;
	}
}

static uint32_t
bits_get(struct bits *b, int n)
{
	uint32_t v;

	if (n == 0)
		return 0;
	if (b->n < n)
		bits_fill(b);
	if (b->n < n) {
		b->over = true;
		return 0;
	}
	v = (uint32_t)(b->hold & ((1ull << n) - 1));
	b->hold >>= n;
	b->n -= n;
	return v;
}

/* A prefix code. Short ones are looked up, 8 bits at once. */
struct code {
	int only;		/* the one symbol, or -1 */
	uint16_t count[16];
	uint16_t *symbol;
	uint16_t *quick;	/* length << 12 | symbol, or 0 */
};

struct group {
	struct code c[5];	/* green, red, blue, alpha, distance */
};

struct lossless {
	struct bits b;
	size_t room;		/* that the codes may still take */
};

static bool
code_make(struct lossless *l, struct code *c, const uint8_t *len, int n)
{
	int at[17] = { 0 }, i, k, used = 0, left = 1, last = 0, next = 0;

	memset(c, 0, sizeof(*c));
	c->only = -1;
	for (i = 0; i < n; i++)
		if (len[i] > 0) {
			c->count[len[i]]++;
			used++;
			last = i;
		}
	if (used <= 1) {
		c->only = last;
		return true;
	}
	for (i = 1; i < 16; i++) {
		left = left * 2 - c->count[i];
		if (left < 0)
			return false;
		at[i + 1] = at[i] + c->count[i];
	}
	if (left != 0 || l->room < (size_t)used * 2 + 512)
		return false;
	l->room -= (size_t)used * 2 + 512;
	c->symbol = xmalloc((size_t)used * 2);
	for (i = 0; i < n; i++)
		if (len[i] > 0)
			c->symbol[at[len[i]]++] = (uint16_t)i;
	if (used <= 2)
		return true;
	c->quick = xcalloc(256, 2);
	for (i = 1, k = 0; i <= 8; i++, next *= 2) {
		int m;

		for (m = 0; m < c->count[i]; m++, k++, next++) {
			int turned = 0, j;

			for (j = 0; j < i; j++)
				turned |= (next >> j & 1) << (i - 1 - j);
			for (; turned < 256; turned += 1 << i)
				c->quick[turned] = (uint16_t)(i << 12 |
				    c->symbol[k]);
		}
	}
	return true;
}

static int
code_get(struct bits *b, const struct code *c)
{
	int i, at = 0, first = 0, v = 0;

	if (c->only >= 0)
		return c->only;
	if (b->n < 15)
		bits_fill(b);
	if (c->quick != NULL) {
		unsigned q = c->quick[b->hold & 255];

		if (q != 0 && (int)(q >> 12) <= b->n) {
			b->hold >>= q >> 12;
			b->n -= (int)(q >> 12);
			return (int)(q & 4095);
		}
	}
	for (i = 1; i < 16; i++) {
		if (b->n < i) {
			b->over = true;
			return 0;
		}
		v |= (int)(b->hold >> (i - 1) & 1);
		if (v - first < c->count[i]) {
			b->hold >>= i;
			b->n -= i;
			return c->symbol[at + v - first];
		}
		at += c->count[i];
		first = (first + c->count[i]) << 1;
		v <<= 1;
	}
	b->over = true;
	return 0;
}

static void
code_free(struct code *c)
{
	free(c->symbol);
	free(c->quick);
}

static bool
code_read(struct lossless *l, struct code *c, int n)
{
	static const uint8_t order[19] = { 17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7,
	    8, 9, 10, 11, 12, 13, 14, 15 };
	uint8_t len[256 + 24 + 2048] = { 0 }, small[19] = { 0 };
	struct bits *b = &l->b;
	struct code of;
	int i, k, most, before = 8;

	if (bits_get(b, 1)) {
		int two = (int)bits_get(b, 1);

		i = (int)bits_get(b, bits_get(b, 1) ? 8 : 1);
		if (i >= n)
			return false;
		len[i] = 1;
		if (two) {
			i = (int)bits_get(b, 8);
			if (i >= n)
				return false;
			len[i] = 1;
		}
		return !b->over && code_make(l, c, len, n);
	}
	k = 4 + (int)bits_get(b, 4);
	for (i = 0; i < k; i++)
		small[order[i]] = (uint8_t)bits_get(b, 3);
	most = n;
	if (bits_get(b, 1)) {
		k = 2 + 2 * (int)bits_get(b, 3);
		most = 2 + (int)bits_get(b, k);
		if (most > n)
			return false;
	}
	if (!code_make(l, &of, small, 19)) {
		code_free(&of);
		return false;
	}
	for (i = 0; i < n && most-- > 0 && !b->over;) {
		int v = code_get(b, &of), times;

		if (v < 16) {
			len[i++] = (uint8_t)v;
			if (v != 0)
				before = v;
			continue;
		}
		times = v == 16 ? 3 + (int)bits_get(b, 2) : v == 17 ? 3 +
		    (int)bits_get(b, 3) : 11 + (int)bits_get(b, 7);
		if (i + times > n) {
			b->over = true;
			break;
		}
		while (times-- > 0)
			len[i++] = (uint8_t)(v == 16 ? before : 0);
	}
	code_free(&of);
	return !b->over && code_make(l, c, len, n);
}

/* Where the first 120 distances point: columns to the left, rows up */
static const int8_t near[120][2] = {
	{ 0, 1 }, { 1, 0 }, { 1, 1 }, { -1, 1 }, { 0, 2 }, { 2, 0 }, { 1, 2 },
	{ -1, 2 }, { 2, 1 }, { -2, 1 }, { 2, 2 }, { -2, 2 }, { 0, 3 }, { 3, 0 },
	{ 1, 3 }, { -1, 3 }, { 3, 1 }, { -3, 1 }, { 2, 3 }, { -2, 3 }, { 3, 2 },
	{ -3, 2 }, { 0, 4 }, { 4, 0 }, { 1, 4 }, { -1, 4 }, { 4, 1 }, { -4, 1 },
	{ 3, 3 }, { -3, 3 }, { 2, 4 }, { -2, 4 }, { 4, 2 }, { -4, 2 }, { 0, 5 },
	{ 3, 4 }, { -3, 4 }, { 4, 3 }, { -4, 3 }, { 5, 0 }, { 1, 5 }, { -1, 5 },
	{ 5, 1 }, { -5, 1 }, { 2, 5 }, { -2, 5 }, { 5, 2 }, { -5, 2 }, { 4, 4 },
	{ -4, 4 }, { 3, 5 }, { -3, 5 }, { 5, 3 }, { -5, 3 }, { 0, 6 }, { 6, 0 },
	{ 1, 6 }, { -1, 6 }, { 6, 1 }, { -6, 1 }, { 2, 6 }, { -2, 6 }, { 6, 2 },
	{ -6, 2 }, { 4, 5 }, { -4, 5 }, { 5, 4 }, { -5, 4 }, { 3, 6 }, { -3, 6 },
	{ 6, 3 }, { -6, 3 }, { 0, 7 }, { 7, 0 }, { 1, 7 }, { -1, 7 }, { 5, 5 },
	{ -5, 5 }, { 7, 1 }, { -7, 1 }, { 4, 6 }, { -4, 6 }, { 6, 4 }, { -6, 4 },
	{ 2, 7 }, { -2, 7 }, { 7, 2 }, { -7, 2 }, { 3, 7 }, { -3, 7 }, { 7, 3 },
	{ -7, 3 }, { 5, 6 }, { -5, 6 }, { 6, 5 }, { -6, 5 }, { 8, 0 }, { 4, 7 },
	{ -4, 7 }, { 7, 4 }, { -7, 4 }, { 8, 1 }, { 8, 2 }, { 6, 6 }, { -6, 6 },
	{ 8, 3 }, { 5, 7 }, { -5, 7 }, { 7, 5 }, { -7, 5 }, { 8, 4 }, { 6, 7 },
	{ -6, 7 }, { 7, 6 }, { -7, 6 }, { 8, 5 }, { 7, 7 }, { -7, 7 }, { 8, 6 },
	{ 8, 7 }
};

static int
long_get(struct bits *b, int v)
{
	int more;

	if (v < 4)
		return v + 1;
	more = (v - 2) >> 1;
	return ((2 + (v & 1)) << more) + (int)bits_get(b, more) + 1;
}

/* One array of pixels, of any of the roles they have. NULL if it's broken */
static uint32_t *
array_read(struct lossless *l, int w, int h, bool main)
{
	struct bits *b = &l->b;
	uint32_t *px = NULL, *which = NULL, *cache = NULL;
	struct group *g = NULL;
	int bits = 0, by = 0, across = 0, groups = 1, i, k;
	size_t at = 0, all = (size_t)w * (size_t)h, kept = 0;
	bool ok = false;

	if (bits_get(b, 1)) {
		bits = (int)bits_get(b, 4);
		if (bits < 1 || bits > 11)
			return NULL;
		cache = xcalloc((size_t)1 << bits, 4);
	}
	if (main && bits_get(b, 1)) {
		int high;

		by = (int)bits_get(b, 3) + 2;
		across = (w + (1 << by) - 1) >> by;
		high = (h + (1 << by) - 1) >> by;
		which = array_read(l, across, high, false);
		if (which == NULL)
			goto out;
		for (i = 0; i < across * high; i++) {
			which[i] = which[i] >> 8 & 0xffff;
			if ((int)which[i] >= groups)
				groups = (int)which[i] + 1;
		}
	}
	g = calloc((size_t)groups, sizeof(*g));
	px = calloc(all, 4);
	if (g == NULL || px == NULL)
		goto out;
	for (i = 0; i < groups; i++)
		for (k = 0; k < 5; k++)
			if (!code_read(l, &g[i].c[k], k == 0 ? 256 + 24 +
			    (bits > 0 ? 1 << bits : 0) : k == 4 ? 40 : 256))
				goto out;
	while (at < all && !b->over) {
		int x = (int)(at % (size_t)w), y = (int)(at / (size_t)w), v;
		const struct group *u = which != NULL ? &g[which[(y >> by) *
		    across + (x >> by)]] : g;

		v = code_get(b, &u->c[0]);
		if (v < 256) {
			uint32_t red = (uint32_t)code_get(b, &u->c[1]);
			uint32_t blue = (uint32_t)code_get(b, &u->c[2]);
			uint32_t alpha = (uint32_t)code_get(b, &u->c[3]);

			px[at++] = alpha << 24 | red << 16 | (uint32_t)v << 8 |
			    blue;
		} else if (v < 256 + 24) {
			int len = long_get(b, v - 256);
			int64_t far = long_get(b, code_get(b, &u->c[4]));

			if (far > 120)
				far -= 120;
			else {
				far = near[far - 1][0] + (int64_t)near[far -
				    1][1] * w;
				if (far < 1)
					far = 1;
			}
			if ((size_t)far > at || (size_t)len > all - at)
				goto out;
			while (len-- > 0) {
				px[at] = px[at - (size_t)far];
				at++;
			}
		} else {
			/* The cache is only brought up to date for this. */
			for (; kept < at; kept++)
				cache[(0x1e35a7bdu * px[kept]) >> (32 -
				    bits)] = px[kept];
			px[at++] = cache[v - 256 - 24];
		}
	}
	ok = !b->over;
out:
	for (i = 0; g != NULL && i < groups; i++)
		for (k = 0; k < 5; k++)
			code_free(&g[i].c[k]);
	free(g);
	free(which);
	free(cache);
	if (!ok) {
		free(px);
		px = NULL;
	}
	return px;
}

static uint32_t
add(uint32_t a, uint32_t b)
{
	return (((a & 0xff00ff00) + (b & 0xff00ff00)) & 0xff00ff00) |
	    (((a & 0xff00ff) + (b & 0xff00ff)) & 0xff00ff);
}

static uint32_t
half(uint32_t a, uint32_t b)
{
	return (a & b) + (((a ^ b) & 0xfefefefe) >> 1);
}

static int
limit(int v)
{
	return v < 0 ? 0 : v > 255 ? 255 : v;
}

static uint32_t
guess(int mode, uint32_t left, const uint32_t *up)
{
	uint32_t t = up[0], tr = up[1], tl = up[-1], r = 0, a;
	int i, to_left = 0, to_top = 0;

	switch (mode) {
	case 1:
		return left;
	case 2:
		return t;
	case 3:
		return tr;
	case 4:
		return tl;
	case 5:
		return half(half(left, tr), t);
	case 6:
		return half(left, tl);
	case 7:
		return half(left, t);
	case 8:
		return half(tl, t);
	case 9:
		return half(t, tr);
	case 10:
		return half(half(left, tl), half(t, tr));
	case 11:
		for (i = 0; i < 32; i += 8) {
			int c = (int)(tl >> i & 255);

			/* The guess is left + t - tl. */
			to_left += abs((int)(t >> i & 255) - c);
			to_top += abs((int)(left >> i & 255) - c);
		}
		return to_left < to_top ? left : t;
	case 12:
		for (i = 0; i < 32; i += 8)
			r |= (uint32_t)limit((int)(left >> i & 255) + (int)(t >>
			    i & 255) - (int)(tl >> i & 255)) << i;
		return r;
	case 13:
		a = half(left, t);
		for (i = 0; i < 32; i += 8) {
			int c = (int)(a >> i & 255);

			r |= (uint32_t)limit(c + (c - (int)(tl >> i & 255)) /
			    2) << i;
		}
		return r;
	default:
		return 0xff000000;
	}
}

static int
part(uint32_t by, uint32_t c)
{
	return (int8_t)(by & 255) * (int8_t)(c & 255) >> 5;
}

struct change {
	int kind, by, w;	/* w: how wide it was before the change */
	int colors;
	uint32_t *data;
};

static void
change_undo(const struct change *c, uint32_t *px, int h)
{
	int w = c->w, x, y, across = (w + (1 << c->by) - 1) >> c->by;

	switch (c->kind) {
	case 0:
		for (y = 0; y < h; y++) {
			uint32_t *row = px + (size_t)y * (size_t)w;

			row[0] = add(row[0], y == 0 ? 0xff000000 : row[-w]);
			for (x = 1; x < w; x++) {
				int mode = y == 0 ? 1 : (int)(c->data[(y >>
				    c->by) * across + (x >> c->by)] >> 8 & 15);

				/* After the end of the row above comes the
				 * start of this one, as it should be. */
				row[x] = add(row[x], mode == 1 ? row[x - 1] :
				    guess(mode, row[x - 1], row + x - w));
			}
		}
		break;
	case 1:
		for (y = 0; y < h; y++)
			for (x = 0; x < w; x++) {
				uint32_t *p = &px[(size_t)y * (size_t)w +
				    (size_t)x];
				uint32_t e = c->data[(y >> c->by) * across +
				    (x >> c->by)], v = *p;
				int red = (int)(v >> 16 & 255);
				int blue = (int)(v & 255);

				red = (red + part(e, v >> 8)) & 255;
				blue += part(e >> 8, v >> 8) + part(e >> 16,
				    (uint32_t)red);
				*p = (v & 0xff00ff00) | (uint32_t)red << 16 |
				    (uint32_t)(blue & 255);
			}
		break;
	case 2:
		for (y = 0; y < h; y++)
			for (x = 0; x < w; x++) {
				uint32_t *p = &px[(size_t)y * (size_t)w +
				    (size_t)x], g = *p >> 8 & 255;

				*p = (*p & 0xff00ff00) | (((*p & 0xff00ff) +
				    (g << 16 | g)) & 0xff00ff);
			}
		break;
	case 3:
		/* Backwards, since it may get wider in place */
		for (y = h - 1; y >= 0; y--)
			for (x = w - 1; x >= 0; x--) {
				uint32_t v = px[(size_t)y * (size_t)across +
				    (size_t)(x >> c->by)] >> 8 & 255;
				int bits = 8 >> c->by;

				v = v >> ((x & ((1 << c->by) - 1)) * bits) &
				    ((1u << bits) - 1);
				px[(size_t)y * (size_t)w + (size_t)x] =
				    (int)v < c->colors ? c->data[v] : 0;
			}
		break;
	}
}

/* The image stream after the header. The pixels aren't premultiplied. */
static uint32_t *
lossless_read(const uint8_t *data, size_t n, int w, int h)
{
	struct lossless l = { { data, data + n, 0, 0, false }, 64 << 20 };
	struct change c[4];
	int k = 0, i, wide = w;
	unsigned seen = 0;
	uint32_t *px = NULL, *more;

	while (bits_get(&l.b, 1)) {
		struct change *t = &c[k];

		t->kind = (int)bits_get(&l.b, 2);
		t->by = 0;
		t->w = w;
		t->data = NULL;
		if (l.b.over || seen >> t->kind & 1)
			goto out;
		seen |= 1u << t->kind;
		if (t->kind < 2) {
			t->by = (int)bits_get(&l.b, 3) + 2;
			t->data = array_read(&l, (w + (1 << t->by) - 1) >>
			    t->by, (h + (1 << t->by) - 1) >> t->by, false);
		} else if (t->kind == 3) {
			t->colors = (int)bits_get(&l.b, 8) + 1;
			t->data = array_read(&l, t->colors, 1, false);
			for (i = 1; t->data != NULL && i < t->colors; i++)
				t->data[i] = add(t->data[i], t->data[i - 1]);
			t->by = t->colors <= 2 ? 3 : t->colors <= 4 ? 2 :
			    t->colors <= 16 ? 1 : 0;
			w = (w + (1 << t->by) - 1) >> t->by;
		}
		k++;
		if (t->kind != 2 && t->data == NULL)
			goto out;
	}
	px = array_read(&l, w, h, true);
	if (px != NULL && w != wide) {
		more = realloc(px, (size_t)wide * (size_t)h * 4);
		if (more == NULL) {
			free(px);
			px = NULL;
		} else
			px = more;
	}
	for (i = k - 1; px != NULL && i >= 0; i--)
		change_undo(&c[i], px, h);
out:
	while (k-- > 0)
		free(c[k].data);
	return px;
}

/* ---- The kind that's a frame of film, see vp8.c ---- */
/* A color between the four that are nearest: 9, 3, 3 and 1 parts of 16 */
static int
between(const uint8_t *p, int stride, int x, int y, int w, int h)
{
	int cx = x / 2, cy = y / 2, ox = cx + (x % 2 != 0 ? 1 : -1);
	int oy = cy + (y % 2 != 0 ? 1 : -1);

	ox = ox < 0 ? 0 : ox >= w ? w - 1 : ox;
	oy = oy < 0 ? 0 : oy >= h ? h - 1 : oy;
	return (9 * p[cy * stride + cx] + 3 * p[cy * stride + ox] + 3 * p[oy *
	    stride + cx] + p[oy * stride + ox] + 8) >> 4;
}

static uint32_t *
film_part_read(const uint8_t *data, size_t n, int *w, int *h)
{
	struct vp8 *v;
	struct frame f;
	uint32_t *px = NULL, *to;
	int x, y, cw, ch, l, cb, cr;

	if (!film_key(FILM_VP8, data, n))
		return NULL;
	v = vp8_new();
	if (vp8_read(v, data, n, &f))
		px = malloc((size_t)f.w * (size_t)f.h * 4);
	if (px != NULL) {
		cw = (f.w + 1) / 2;
		ch = (f.h + 1) / 2;
		for (to = px, y = 0; y < f.h; y++)
			for (x = 0; x < f.w; x++) {
				l = 76309 * (f.y[y * f.ys + x] - 16) + 32768;
				cb = between(f.u, f.uvs, x, y, cw, ch) - 128;
				cr = between(f.v, f.uvs, x, y, cw, ch) - 128;
				*to++ = 0xff000000 | (uint32_t)limit((l +
				    104597 * cr) >> 16) << 16 |
				    (uint32_t)limit((l - 25675 * cb - 53279 *
				    cr) >> 16) << 8 | (uint32_t)limit((l +
				    132201 * cb) >> 16);
			}
		*w = f.w;
		*h = f.h;
	}
	vp8_free(v);
	return px;
}

/* How opaque each pixel is */
static void
alpha_add(uint32_t *px, int w, int h, const uint8_t *data, size_t n)
{
	int way = data[0] >> 2 & 3, x, y;
	size_t all = (size_t)w * (size_t)h, i;
	uint32_t *more = NULL;
	uint8_t *a;

	if ((data[0] & 3) == 1)
		more = lossless_read(data + 1, n - 1, w, h);
	else if ((data[0] & 3) != 0 || n - 1 < all)
		return;
	if ((data[0] & 3) == 1 && more == NULL)
		return;
	a = xmalloc(all);
	for (i = 0; i < all; i++)
		a[i] = more != NULL ? (uint8_t)(more[i] >> 8) : data[1 + i];
	free(more);
	for (y = 0; way != 0 && y < h; y++)
		for (x = 0; x < w; x++) {
			uint8_t *p = a + (size_t)y * (size_t)w + x;
			int v;

			if (x == 0 && y == 0)
				continue;
			if (y == 0)
				v = p[-1];
			else if (x == 0)
				v = p[-w];
			else
				v = way == 1 ? p[-1] : way == 2 ? p[-w] :
				    limit(p[-1] + p[-w] - p[-w - 1]);
			*p = (uint8_t)(*p + v);
		}
	for (i = 0; i < all; i++)
		px[i] = (px[i] & 0xffffff) | (uint32_t)a[i] << 24;
	free(a);
}

/* ---- The box around it ---- */

static uint32_t
le(const uint8_t *p, int n)
{
	uint32_t v = 0;

	while (n-- > 0)
		v = v << 8 | p[n];
	return v;
}

/* The next part, or false. What's cut off is given as far as it goes. */
static bool
chunk(const uint8_t **at, const uint8_t *end, const uint8_t **name,
    const uint8_t **data, size_t *n)
{
	size_t left = (size_t)(end - *at), len;

	if (left < 8)
		return false;
	*name = *at;
	*data = *at + 8;
	left -= 8;
	len = le(*at + 4, 4);
	*n = len < left ? len : left;
	len += len & 1;
	*at = *data + (len < left ? len : left);
	return true;
}

/* One picture: maybe ALPH, then VP8 or VP8L */
static uint32_t *
one_read(const uint8_t *p, const uint8_t *end, int *w, int *h)
{
	const uint8_t *name, *data, *alpha = NULL;
	size_t n, an = 0;
	uint32_t *px;

	while (chunk(&p, end, &name, &data, &n)) {
		if (memcmp(name, "ALPH", 4) == 0 && n > 1) {
			alpha = data;
			an = n;
		} else if (memcmp(name, "VP8 ", 4) == 0) {
			if (n < 10)
				return NULL;
			px = film_part_read(data, n, w, h);
			if (px != NULL && alpha != NULL)
				alpha_add(px, *w, *h, alpha, an);
			return px;
		} else if (memcmp(name, "VP8L", 4) == 0) {
			uint32_t v;

			if (n < 6 || data[0] != 0x2f)
				return NULL;
			v = le(data + 1, 4);
			*w = (int)(v & 0x3fff) + 1;
			*h = (int)(v >> 14 & 0x3fff) + 1;
			if (v >> 29 != 0)
				return NULL;
			return lossless_read(data + 5, n - 5, *w, *h);
		}
	}
	return NULL;
}

struct picture *
webp_read(const uint8_t *data, size_t n)
{
	const uint8_t *at = data + 12, *end = data + n, *name, *part;
	struct picture *p = NULL;
	uint32_t *px, *all = NULL, *before = NULL;
	size_t len, i, one;
	int w, h, most, x, y;
	bool clear = false;
	int box[4] = { 0 };

	if (n >= 30 && memcmp(at, "VP8X", 4) == 0 && (data[20] & 2) != 0) {
		w = (int)le(data + 24, 3) + 1;
		h = (int)le(data + 27, 3) + 1;
		p = picture_new(w, h);
		if (p == NULL)
			return NULL;
		one = (size_t)w * (size_t)h;
		/* As many frames as there's room for */
		most = (int)(64 * 1024 * 1024 / one);
		if (most > 2000)
			most = 2000;
		p->frames = 0;
		p->ms = xcalloc((size_t)(most > 0 ? most : 1), sizeof(int));
		while (p->frames < most && chunk(&at, end, &name, &part,
		    &len)) {
			int fx, fy;

			if (memcmp(name, "ANIM", 4) == 0 && len >= 6)
				p->loops = (int)le(part + 4, 2);
			if (memcmp(name, "ANMF", 4) != 0 || len < 24)
				continue;
			px = one_read(part + 16, part + len, &w, &h);
			if (px == NULL)
				break;
			fx = (int)le(part, 3) * 2;
			fy = (int)le(part + 3, 3) * 2;
			if (fx + w > p->w || fy + h > p->h) {
				free(px);
				break;
			}
			all = realloc(p->px, one * 4 * (size_t)(p->frames +
			    1));
			if (all == NULL) {
				free(px);
				break;
			}
			p->px = all;
			all += one * (size_t)p->frames;
			if (p->frames == 0)
				memset(all, 0, one * 4);
			else {
				before = all - one;
				memcpy(all, before, one * 4);
			}
			for (y = 0; clear && y < box[3]; y++)
				memset(all + (size_t)(box[1] + y) *
				    (size_t)p->w + box[0], 0, (size_t)box[2] *
				    4);
			for (y = 0; y < h; y++)
				for (x = 0; x < w; x++) {
					uint32_t *to = all + (size_t)(fy + y) *
					    (size_t)p->w + fx + x;
					uint32_t c = premultiply(px[(size_t)y *
					    (size_t)w + (size_t)x]);

					*to = (part[15] & 2) != 0 ? c :
					    over(*to, c, 255);
				}
			free(px);
			clear = (part[15] & 1) != 0;
			box[0] = fx;
			box[1] = fy;
			box[2] = w;
			box[3] = h;
			p->ms[p->frames++] = (int)le(part + 12, 3);
		}
		if (p->frames == 0) {
			picture_free(p);
			return NULL;
		}
		return p;
	}
	px = one_read(at, end, &w, &h);
	if (px == NULL)
		return NULL;
	p = picture_new(w, h);
	for (i = 0; p != NULL && i < (size_t)w * (size_t)h; i++)
		p->px[i] = premultiply(px[i]);
	free(px);
	return p;
}
