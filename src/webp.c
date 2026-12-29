/* SPDX-License-Identifier: 0BSD */
/* WebP pictures. The box around them and the kind that loses nothing are
 * written from Google's specifications of them, and the kind that's like a
 * frame of video from the text of RFC 6386 (VP8, only its key frames). */
#include "picture.h"

#include <stdlib.h>
#include <string.h>

#include "webptab.h"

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

/* ---- The kind that's a frame of video ---- */

struct bools {
	const uint8_t *p, *end;
	uint32_t value, range;
	int count;
	int past;		/* bytes that were needed after the end */
};

static uint32_t
bools_byte(struct bools *b)
{
	if (b->p < b->end)
		return *b->p++;
	b->past++;
	return 0;
}

static void
bools_new(struct bools *b, const uint8_t *p, size_t n)
{
	*b = (struct bools){ p, p + n, 0, 255, 0, 0 };
	b->value = bools_byte(b) << 8;
	b->value |= bools_byte(b);
}

static int
flip(struct bools *b, int odds)
{
	uint32_t split = 1 + ((b->range - 1) * (uint32_t)odds >> 8);
	int v = b->value >= split << 8;

	if (v) {
		b->range -= split;
		b->value -= split << 8;
	} else
		b->range = split;
	while (b->range < 128) {
		b->value <<= 1;
		b->range <<= 1;
		if (++b->count == 8) {
			b->count = 0;
			b->value |= bools_byte(b);
		}
	}
	return v;
}

static int
number(struct bools *b, int n)
{
	int v = 0;

	while (n-- > 0)
		v = v << 1 | flip(b, 128);
	return v;
}

static int
with_sign(struct bools *b, int n)
{
	int v = number(b, n);

	return flip(b, 128) ? -v : v;
}

static int
maybe(struct bools *b, int n)
{
	return flip(b, 128) ? with_sign(b, n) : 0;
}

enum way { WAY_DC, WAY_V, WAY_H, WAY_TM, WAY_B };
enum small_way { B_DC, B_TM, B_VE, B_HE, B_LD, B_RD, B_VR, B_VL, B_HD, B_HU };

struct block {			/* 16x16 pixels */
	uint8_t way, way_uv, part;
	bool skip, inner;	/* inner: smooth its inside too */
	uint8_t small[16];
};

struct factors {
	int y[2], y2[2], uv[2];	/* the first coefficient, the others */
};

struct vp8 {
	int w, h, mw, mh;
	uint8_t *y, *u, *v;	/* with 32 more on the left, one row above */
	int ys, us;		/* bytes to the next row */
	struct bools b, token[8];
	int tokens;
	uint8_t odds[4 * 8 * 3 * 11];
	struct factors f[4];
	bool parts, parts_map, simple;
	uint8_t part_odds[3];
	int level[4], sharp;
	bool adjust;
	int ref_by[4], mode_by[4];
	struct block *block;
};

static const int dc_factor[128] = {
	4, 5, 6, 7, 8, 9, 10, 10, 11, 12, 13, 14, 15, 16, 17, 17, 18, 19, 20,
	20, 21, 21, 22, 22, 23, 23, 24, 25, 25, 26, 27, 28, 29, 30, 31, 32, 33,
	34, 35, 36, 37, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 46, 47, 48, 49,
	50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 67,
	68, 69, 70, 71, 72, 73, 74, 75, 76, 76, 77, 78, 79, 80, 81, 82, 83, 84,
	85, 86, 87, 88, 89, 91, 93, 95, 96, 98, 100, 101, 102, 104, 106, 108,
	110, 112, 114, 116, 118, 122, 124, 126, 128, 130, 132, 134, 136, 138,
	140, 143, 145, 148, 151, 154, 157
};
static const int ac_factor[128] = {
	4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22,
	23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40,
	41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58,
	60, 62, 64, 66, 68, 70, 72, 74, 76, 78, 80, 82, 84, 86, 88, 90, 92, 94,
	96, 98, 100, 102, 104, 106, 108, 110, 112, 114, 116, 119, 122, 125, 128,
	131, 134, 137, 140, 143, 146, 149, 152, 155, 158, 161, 164, 167, 170,
	173, 177, 181, 185, 189, 193, 197, 201, 205, 209, 213, 217, 221, 225,
	229, 234, 239, 245, 249, 254, 259, 264, 269, 274, 279, 284
};

static int
factor(const int *table, int i)
{
	return table[i < 0 ? 0 : i > 127 ? 127 : i];
}

static bool
header_read(struct vp8 *v, const uint8_t *data, size_t n)
{
	struct bools *b = &v->b;
	size_t first;
	const uint8_t *p, *end = data + n;
	int i, base, by[5], q[4] = { 0 }, level[4] = { 0 };
	bool whole = false;

	if (n < 10 || (data[0] & 1) != 0 || data[3] != 0x9d || data[4] != 1 ||
	    data[5] != 0x2a)
		return false;
	first = (size_t)(data[0] | data[1] << 8 | data[2] << 16) >> 5;
	v->w = (data[6] | data[7] << 8) & 0x3fff;
	v->h = (data[8] | data[9] << 8) & 0x3fff;
	if (first > n - 10 || v->w == 0 || v->h == 0)
		return false;
	v->mw = (v->w + 15) / 16;
	v->mh = (v->h + 15) / 16;
	bools_new(b, data + 10, first);
	number(b, 2);			/* kind of color, and of clamping */
	v->parts = number(b, 1) != 0;
	memset(v->part_odds, 255, sizeof(v->part_odds));
	if (v->parts) {
		v->parts_map = number(b, 1) != 0;
		if (number(b, 1)) {
			whole = number(b, 1) != 0;
			for (i = 0; i < 4; i++)
				q[i] = maybe(b, 7);
			for (i = 0; i < 4; i++)
				level[i] = maybe(b, 6);
		}
		if (v->parts_map)
			for (i = 0; i < 3; i++)
				if (number(b, 1))
					v->part_odds[i] = (uint8_t)number(b,
					    8);
	}
	v->simple = number(b, 1) != 0;
	base = number(b, 6);
	v->sharp = number(b, 3);
	for (i = 0; i < 4; i++)
		v->level[i] = !v->parts ? base : whole ? level[i] : base +
		    level[i];
	v->adjust = number(b, 1) != 0;
	if (v->adjust && number(b, 1)) {
		for (i = 0; i < 4; i++)
			if (number(b, 1))
				v->ref_by[i] = with_sign(b, 6);
		for (i = 0; i < 4; i++)
			if (number(b, 1))
				v->mode_by[i] = with_sign(b, 6);
	}
	v->tokens = 1 << number(b, 2);
	base = number(b, 7);
	for (i = 0; i < 5; i++)
		by[i] = maybe(b, 4);
	for (i = 0; i < 4; i++) {
		struct factors *f = &v->f[i];
		int at = !v->parts ? base : whole ? q[i] : base + q[i];

		at = at < 0 ? 0 : at > 127 ? 127 : at;
		f->y[0] = factor(dc_factor, at + by[0]);
		f->y[1] = factor(ac_factor, at);
		f->y2[0] = factor(dc_factor, at + by[1]) * 2;
		f->y2[1] = factor(ac_factor, at + by[2]) * 155 / 100;
		if (f->y2[1] < 8)
			f->y2[1] = 8;
		f->uv[0] = factor(dc_factor, at + by[3]);
		if (f->uv[0] > 132)
			f->uv[0] = 132;
		f->uv[1] = factor(ac_factor, at + by[4]);
	}
	number(b, 1);			/* there's no next frame */
	memcpy(v->odds, first_odds, sizeof(v->odds));
	for (i = 0; i < (int)sizeof(v->odds); i++)
		if (flip(b, odds_odds[i]))
			v->odds[i] = (uint8_t)number(b, 8);
	/* The other partitions */
	p = data + 10 + first;
	if ((size_t)(end - p) < (size_t)(v->tokens - 1) * 3)
		return false;
	data = p;
	p += (v->tokens - 1) * 3;
	for (i = 0; i < v->tokens; i++, data += 3) {
		size_t len = (size_t)(end - p);

		if (i + 1 < v->tokens) {
			size_t said = (size_t)(data[0] | data[1] << 8 |
			    data[2] << 16);

			len = said < len ? said : len;
		}
		bools_new(&v->token[i], p, len);
		p += len;
	}
	return b->past < 3;
}

static int
small_way(struct bools *b, const uint8_t *o)
{
	if (!flip(b, o[0]))
		return B_DC;
	if (!flip(b, o[1]))
		return B_TM;
	if (!flip(b, o[2]))
		return B_VE;
	if (!flip(b, o[3])) {
		if (!flip(b, o[4]))
			return B_HE;
		return flip(b, o[5]) ? B_VR : B_RD;
	}
	if (!flip(b, o[6]))
		return B_LD;
	if (!flip(b, o[7]))
		return B_VL;
	return flip(b, o[8]) ? B_HU : B_HD;
}

static void
modes_read(struct vp8 *v)
{
	static const uint8_t same[4] = { B_DC, B_VE, B_HE, B_TM };
	struct bools *b = &v->b;
	uint8_t *up = xcalloc((size_t)v->mw, 4), left[4];
	int skip = number(b, 1) ? number(b, 8) : -1, x, y, i;

	for (y = 0; y < v->mh; y++) {
		memset(left, 0, sizeof(left));
		for (x = 0; x < v->mw; x++) {
			struct block *k = &v->block[y * v->mw + x];
			uint8_t *over = up + x * 4;

			if (v->parts_map)
				k->part = (uint8_t)(flip(b, v->part_odds[0]) ?
				    2 + flip(b, v->part_odds[2]) : flip(b,
				    v->part_odds[1]));
			if (skip >= 0)
				k->skip = flip(b, skip) != 0;
			if (!flip(b, 145))
				k->way = WAY_B;
			else if (!flip(b, 156))
				k->way = flip(b, 163) ? WAY_V : WAY_DC;
			else
				k->way = flip(b, 128) ? WAY_TM : WAY_H;
			for (i = 0; i < 16; i++) {
				int m = k->way == WAY_B ? small_way(b,
				    mode_odds + (over[i & 3] * 10 + left[i >>
				    2]) * 9) : same[k->way];

				k->small[i] = over[i & 3] = left[i >> 2] =
				    (uint8_t)m;
			}
			k->way_uv = (uint8_t)(!flip(b, 142) ? WAY_DC : !flip(b,
			    114) ? WAY_V : flip(b, 183) ? WAY_TM : WAY_H);
		}
	}
	free(up);
}

/* The coefficients of 4x4 pixels. Gives how far they go. */
static int
residue(struct bools *b, const uint8_t *odds, int near_ones, int i,
    const int *by, int16_t *out)
{
	static const uint8_t band[16] = { 0, 1, 2, 3, 6, 4, 5, 6, 6, 6, 6, 6, 6,
	    6, 6, 7 };
	static const uint8_t place[16] = { 0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13,
	    10, 7, 11, 14, 15 };
	static const uint8_t more[6][12] = { { 159 }, { 165, 145 }, { 173, 148,
	    140 }, { 176, 155, 140, 135 }, { 180, 157, 141, 134, 130 }, { 254,
	    254, 243, 230, 196, 177, 153, 140, 133, 130, 129 } };
	static const int from[6] = { 5, 7, 11, 19, 35, 67 };
	bool zero = false;

	for (; i < 16; i++) {
		const uint8_t *o = odds + (band[i] * 3 + near_ones) * 11;
		int v;

		if (!zero && !flip(b, o[0]))
			return i;
		zero = !flip(b, o[1]);
		if (zero) {
			near_ones = 0;
			continue;
		}
		if (!flip(b, o[2]))
			v = 1;
		else if (!flip(b, o[3]))
			v = !flip(b, o[4]) ? 2 : 3 + flip(b, o[5]);
		else {
			const uint8_t *m;
			int kind, extra = 0;

			if (!flip(b, o[6]))
				kind = flip(b, o[7]);
			else if (!flip(b, o[8]))
				kind = 2 + flip(b, o[9]);
			else
				kind = 4 + flip(b, o[10]);
			for (m = more[kind]; *m != 0; m++)
				extra = extra * 2 + flip(b, *m);
			v = from[kind] + extra;
		}
		near_ones = v == 1 ? 1 : 2;
		if (flip(b, 128))
			v = -v;
		out[place[i]] = (int16_t)(v * by[i > 0]);
	}
	return 16;
}

/* From coefficients to differences, first of the averages of 16 parts */
static void
unwalsh(const int16_t *in, int16_t *out)
{
	int t[16], i;

	for (i = 0; i < 4; i++) {
		int a = in[i] + in[12 + i], b = in[4 + i] + in[8 + i];
		int c = in[4 + i] - in[8 + i], d = in[i] - in[12 + i];

		t[i] = a + b;
		t[4 + i] = c + d;
		t[8 + i] = a - b;
		t[12 + i] = d - c;
	}
	for (i = 0; i < 16; i += 4) {
		int a = t[i] + t[i + 3], b = t[i + 1] + t[i + 2];
		int c = t[i + 1] - t[i + 2], d = t[i] - t[i + 3];

		out[(i + 0) * 16] = (int16_t)((a + b + 3) >> 3);
		out[(i + 1) * 16] = (int16_t)((c + d + 3) >> 3);
		out[(i + 2) * 16] = (int16_t)((a - b + 3) >> 3);
		out[(i + 3) * 16] = (int16_t)((d - c + 3) >> 3);
	}
}

static int
big(int v)
{
	return v + (int)((int64_t)v * 20091 >> 16);
}

static int
little(int v)
{
	return (int)((int64_t)v * 35468 >> 16);
}

static void
undct(const int16_t *in, uint8_t *to, int stride)
{
	int t[16], i, k;

	for (i = 0; i < 4; i++) {
		int a = in[i] + in[8 + i], b = in[i] - in[8 + i];
		int c = little(in[4 + i]) - big(in[12 + i]);
		int d = big(in[4 + i]) + little(in[12 + i]);

		t[i] = a + d;
		t[12 + i] = a - d;
		t[4 + i] = b + c;
		t[8 + i] = b - c;
	}
	for (i = 0; i < 4; i++, to += stride) {
		const int *p = t + i * 4;
		int a = p[0] + p[2], b = p[0] - p[2];
		int c = little(p[1]) - big(p[3]), d = big(p[1]) + little(p[3]);
		int r[4] = { a + d, b + c, b - c, a - d };

		for (k = 0; k < 4; k++)
			to[k] = (uint8_t)limit(to[k] + ((r[k] + 4) >> 3));
	}
}

/* Guess a whole square from what's above and to the left. */
static void
square(uint8_t *p, int stride, int n, int way, bool top, bool side)
{
	const uint8_t *up = p - stride;
	int i, k, sum = 0, v = 128, many = (top ? 0 : n) + (side ? 0 : n);

	switch (way) {
	case WAY_DC:
		for (i = 0; i < n; i++)
			sum += (top ? 0 : up[i]) + (side ? 0 : p[i * stride -
			    1]);
		if (many > 0)
			v = (sum + many / 2) / many;
		for (i = 0; i < n; i++)
			memset(p + i * stride, v, (size_t)n);
		break;
	case WAY_V:
		for (i = 0; i < n; i++)
			memcpy(p + i * stride, up, (size_t)n);
		break;
	case WAY_H:
		for (i = 0; i < n; i++)
			memset(p + i * stride, p[i * stride - 1], (size_t)n);
		break;
	default:
		for (i = 0; i < n; i++)
			for (k = 0; k < n; k++)
				p[i * stride + k] = (uint8_t)limit(p[i *
				    stride - 1] + up[k] - up[-1]);
		break;
	}
}

static uint8_t
of3(int a, int b, int c)
{
	return (uint8_t)((a + 2 * b + c + 2) >> 2);
}

/* Guess 4x4 pixels. The right ones are the 4 above and to the right. */
static void
small_square(uint8_t *p, int stride, int way, const uint8_t *right)
{
	/* What's around, from the bottom left up and then to the right */
	uint8_t e[13], s[13], h[13], row[4][4];
	int i, k, v = 4;

	for (i = 0; i < 4; i++) {
		e[i] = p[(3 - i) * stride - 1];
		e[5 + i] = p[i - stride];
		e[9 + i] = right[i];
	}
	e[4] = p[-stride - 1];
	for (i = 0; i < 12; i++) {
		s[i] = of3(i > 0 ? e[i - 1] : e[0], e[i], e[i + 1]);
		h[i] = (uint8_t)((e[i] + e[i + 1] + 1) >> 1);
	}
	s[12] = of3(e[11], e[12], e[12]);
	h[12] = e[12];
	for (i = 0; i < 4; i++)
		for (k = 0; k < 4; k++) {
			int r = 0;

			switch (way) {
			case B_DC:
				break;
			case B_TM:
				r = limit(e[3 - i] + e[5 + k] - e[4]);
				break;
			case B_VE:
				r = s[5 + k];
				break;
			case B_HE:
				r = s[3 - i];
				break;
			case B_LD:
				r = s[6 + i + k];
				break;
			case B_RD:
				r = s[4 - i + k];
				break;
			case B_VR:
				r = 2 * k - i;
				r = r >= 0 ? (r % 2 == 0 ? h[4 + r / 2] : s[4 +
				    (r + 1) / 2]) : r == -1 ? s[4] : s[5 - i];
				break;
			case B_VL:
				r = i / 2 + k;
				r = i % 2 == 0 ? h[5 + r] : s[6 + r];
				if (k == 3 && i >= 2)
					r = s[8 + i];
				break;
			case B_HD:
				r = 2 * i - k;
				r = r >= 0 ? (r % 2 == 0 ? h[3 - r / 2] : s[4 -
				    (r + 1) / 2]) : r == -1 ? s[4] : s[3 + k];
				break;
			case B_HU:
				r = 2 * i + k;
				r = r > 5 ? e[0] : r == 5 ? s[0] : r % 2 == 0 ?
				    h[2 - r / 2] : s[2 - r / 2];
				break;
			}
			row[i][k] = (uint8_t)r;
		}
	if (way == B_DC) {
		for (i = 0; i < 4; i++)
			v += e[i] + e[5 + i];
		memset(row, v >> 3, sizeof(row));
	}
	for (i = 0; i < 4; i++)
		memcpy(p + i * stride, row[i], 4);
}

static bool
blocks_make(struct vp8 *v)
{
	/* If the ones above and to the left had coefficients: 4 for Y, 2 for
	 * U, 2 for V, 1 for the averages */
	uint8_t *up = xcalloc((size_t)v->mw, 9), left[9];
	int x, y, i, k;

	for (y = 0; y < v->mh; y++) {
		struct bools *b = &v->token[y % v->tokens];

		memset(left, 0, sizeof(left));
		for (x = 0; x < v->mw; x++) {
			struct block *m = &v->block[y * v->mw + x];
			const struct factors *f = &v->f[m->part];
			uint8_t *over = up + x * 9, corner[4];
			uint8_t *at = v->y + y * 16 * v->ys + x * 16;
			int16_t c[24][16];
			int far[24] = { 0 }, first = 0, kind = 3;
			bool any = false;

			memset(c, 0, sizeof(c));
			if (m->skip) {
				memset(over, 0, m->way == WAY_B ? 8 : 9);
				memset(left, 0, m->way == WAY_B ? 8 : 9);
			} else {
				if (m->way != WAY_B) {
					int16_t sum[16] = { 0 };

					i = residue(b, v->odds + 264, over[8] +
					    left[8], 0, f->y2, sum);
					over[8] = left[8] = i > 0;
					any = i > 0;
					unwalsh(sum, c[0]);
					first = 1;
					kind = 0;
				}
				for (i = 0; i < 24; i++) {
					uint8_t *o, *l;

					if (i < 16) {
						o = &over[i & 3];
						l = &left[i >> 2];
					} else {
						k = 4 + (i - 16) / 4 * 2;
						o = &over[k + (i & 1)];
						l = &left[k + (i >> 1 & 1)];
					}
					far[i] = residue(b, v->odds + (i < 16 ?
					    kind : 2) * 264, *o + *l, i < 16 ?
					    first : 0, i < 16 ? f->y : f->uv,
					    c[i]);
					*o = *l = far[i] > (i < 16 ? first :
					    0);
					any |= *o;
				}
			}
			m->inner = any || m->way == WAY_B;
			/* The pixels above and to the right */
			if (y == 0)
				memset(corner, 127, 4);
			else if (x + 1 < v->mw)
				memcpy(corner, at - v->ys + 16, 4);
			else
				memset(corner, at[15 - v->ys], 4);
			if (m->way != WAY_B)
				square(at, v->ys, 16, m->way, y == 0, x == 0);
			for (i = 0; i < 16; i++) {
				uint8_t *p = at + (i >> 2) * 4 * v->ys + (i &
				    3) * 4;

				if (m->way == WAY_B)
					small_square(p, v->ys, m->small[i], (i &
					    3) == 3 ? corner : p - v->ys + 4);
				if (far[i] > 0 || c[i][0] != 0)
					undct(c[i], p, v->ys);
			}
			for (k = 0; k < 2; k++) {
				at = (k == 0 ? v->u : v->v) + y * 8 * v->us +
				    x * 8;
				square(at, v->us, 8, m->way_uv, y == 0, x ==
				    0);
				for (i = 0; i < 4; i++)
					if (far[16 + k * 4 + i] > 0)
						undct(c[16 + k * 4 + i], at +
						    (i >> 1) * 4 * v->us + (i &
						    1) * 4, v->us);
			}
		}
		if (b->past > 64) {	/* the file was cut off */
			free(up);
			return y > 0;
		}
	}
	free(up);
	return true;
}

/* ---- Smoothing the edges ---- */

static int
s8(int v)
{
	return v < -128 ? -128 : v > 127 ? 127 : v;
}

static uint8_t
u8(int v)
{
	return (uint8_t)(s8(v) + 128);
}

/* p is the first pixel after the edge, and by goes across it. */
static int
nudge(uint8_t *p, int by, bool outer)
{
	int p1 = p[-2 * by] - 128, p0 = p[-by] - 128, q0 = p[0] - 128;
	int q1 = p[by] - 128, a = s8((outer ? s8(p1 - q1) : 0) + 3 * (q0 -
	    p0));
	int b = s8(a + 3) >> 3;

	a = s8(a + 4) >> 3;
	p[0] = u8(q0 - a);
	p[-by] = u8(p0 + b);
	return a;
}

static bool
flat(const uint8_t *p, int by, int most)
{
	return abs(p[-by] - p[0]) * 2 + abs(p[-2 * by] - p[by]) / 2 <= most;
}

static void
edge_simple(uint8_t *p, int by, int along, int n, int most)
{
	for (; n > 0; n--, p += along)
		if (flat(p, by, most))
			nudge(p, by, true);
}

static void
edge(uint8_t *p, int by, int along, int n, int most, int in, int steep,
    bool inner)
{
	for (; n > 0; n--, p += along) {
		int p2, p1, p0, q0, q1, q2, a, w;
		bool high;

		if (!flat(p, by, most) || abs(p[-4 * by] - p[-3 * by]) > in ||
		    abs(p[-3 * by] - p[-2 * by]) > in || abs(p[-2 * by] -
		    p[-by]) > in || abs(p[3 * by] - p[2 * by]) > in ||
		    abs(p[2 * by] - p[by]) > in || abs(p[by] - p[0]) > in)
			continue;
		high = abs(p[-2 * by] - p[-by]) > steep || abs(p[by] - p[0]) >
		    steep;
		p2 = p[-3 * by] - 128;
		p1 = p[-2 * by] - 128;
		p0 = p[-by] - 128;
		q0 = p[0] - 128;
		q1 = p[by] - 128;
		q2 = p[2 * by] - 128;
		if (inner) {
			a = (nudge(p, by, high) + 1) >> 1;
			if (!high) {
				p[by] = u8(q1 - a);
				p[-2 * by] = u8(p1 + a);
			}
			continue;
		}
		if (high) {
			nudge(p, by, true);
			continue;
		}
		w = s8(s8(p1 - q1) + 3 * (q0 - p0));
		a = s8((27 * w + 63) >> 7);
		p[0] = u8(q0 - a);
		p[-by] = u8(p0 + a);
		a = s8((18 * w + 63) >> 7);
		p[by] = u8(q1 - a);
		p[-2 * by] = u8(p1 + a);
		a = s8((9 * w + 63) >> 7);
		p[2 * by] = u8(q2 - a);
		p[-3 * by] = u8(p2 + a);
	}
}

static void
smooth(struct vp8 *v)
{
	int x, y, i;

	for (y = 0; y < v->mh; y++)
		for (x = 0; x < v->mw; x++) {
			const struct block *m = &v->block[y * v->mw + x];
			int level = v->level[m->part], in, steep, outer, inner;
			uint8_t *p = v->y + y * 16 * v->ys + x * 16;
			uint8_t *c[2] = { v->u + y * 8 * v->us + x * 8, v->v +
			    y * 8 * v->us + x * 8 };

			if (v->adjust)
				level += v->ref_by[0] + (m->way == WAY_B ?
				    v->mode_by[0] : 0);
			level = level < 0 ? 0 : level > 63 ? 63 : level;
			if (level == 0)
				continue;
			in = level;
			if (v->sharp > 0) {
				in >>= v->sharp > 4 ? 2 : 1;
				if (in > 9 - v->sharp)
					in = 9 - v->sharp;
			}
			if (in == 0)
				in = 1;
			steep = level >= 40 ? 2 : level >= 15 ? 1 : 0;
			outer = (level + 2) * 2 + in;
			inner = level * 2 + in;
			if (v->simple) {
				if (x > 0)
					edge_simple(p, 1, v->ys, 16, outer);
				for (i = 4; m->inner && i < 16; i += 4)
					edge_simple(p + i, 1, v->ys, 16,
					    inner);
				if (y > 0)
					edge_simple(p, v->ys, 1, 16, outer);
				for (i = 4; m->inner && i < 16; i += 4)
					edge_simple(p + i * v->ys, v->ys, 1,
					    16, inner);
				continue;
			}
			if (x > 0) {
				edge(p, 1, v->ys, 16, outer, in, steep, false);
				for (i = 0; i < 2; i++)
					edge(c[i], 1, v->us, 8, outer, in,
					    steep, false);
			}
			if (m->inner) {
				for (i = 4; i < 16; i += 4)
					edge(p + i, 1, v->ys, 16, inner, in,
					    steep, true);
				for (i = 0; i < 2; i++)
					edge(c[i] + 4, 1, v->us, 8, inner, in,
					    steep, true);
			}
			if (y > 0) {
				edge(p, v->ys, 1, 16, outer, in, steep, false);
				for (i = 0; i < 2; i++)
					edge(c[i], v->us, 1, 8, outer, in,
					    steep, false);
			}
			if (m->inner) {
				for (i = 4; i < 16; i += 4)
					edge(p + i * v->ys, v->ys, 1, 16,
					    inner, in, steep, true);
				for (i = 0; i < 2; i++)
					edge(c[i] + 4 * v->us, v->us, 1, 8,
					    inner, in, steep, true);
			}
		}
}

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
vp8_read(const uint8_t *data, size_t n, int *w, int *h)
{
	struct vp8 v = { 0 };
	uint32_t *px = NULL;
	uint8_t *room[3] = { NULL };
	size_t ys, us, high;
	int x, y, i;

	if (!header_read(&v, data, n))
		return NULL;
	ys = (size_t)v.mw * 16 + 32;
	us = (size_t)v.mw * 8 + 32;
	high = (size_t)v.mh * 16 + 1;
	v.ys = (int)ys;
	v.us = (int)us;
	v.block = calloc((size_t)v.mw * (size_t)v.mh, sizeof(*v.block));
	room[0] = malloc(ys * high);
	room[1] = malloc(us * (high / 2 + 1));
	room[2] = malloc(us * (high / 2 + 1));
	px = malloc((size_t)v.w * (size_t)v.h * 4);
	if (v.block == NULL || room[0] == NULL || room[1] == NULL || room[2] ==
	    NULL || px == NULL)
		goto bad;
	/* Outside of it, everything is 127 above and 129 to the left. */
	for (i = 0; i < 3; i++) {
		size_t s = i == 0 ? ys : us;
		size_t rows = i == 0 ? high : high / 2 + 1;

		memset(room[i], 127, s);
		memset(room[i] + s, 129, s * (rows - 1));
	}
	v.y = room[0] + ys + 16;
	v.u = room[1] + us + 16;
	v.v = room[2] + us + 16;
	modes_read(&v);
	if (!blocks_make(&v))
		goto bad;
	smooth(&v);
	for (y = 0; y < v.h; y++)
		for (x = 0; x < v.w; x++) {
			int l = 76309 * (v.y[y * v.ys + x] - 16);
			int cb = between(v.u, v.us, x, y, (v.w + 1) / 2, (v.h +
			    1) / 2) - 128;
			int cr = between(v.v, v.us, x, y, (v.w + 1) / 2, (v.h +
			    1) / 2) - 128;

			px[(size_t)y * (size_t)v.w + (size_t)x] = 0xff000000 |
			    (uint32_t)limit((l + 104597 * cr + 32768) >> 16) <<
			    16 | (uint32_t)limit((l - 25675 * cb - 53279 * cr +
			    32768) >> 16) << 8 | (uint32_t)limit((l + 132201 *
			    cb + 32768) >> 16);
		}
	*w = v.w;
	*h = v.h;
	goto out;
bad:
	free(px);
	px = NULL;
out:
	for (i = 0; i < 3; i++)
		free(room[i]);
	free(v.block);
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
			px = vp8_read(data, n, w, h);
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
