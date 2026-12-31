/* SPDX-License-Identifier: 0BSD */
#include "picture.h"

/* BMP files, and the icons of Windows that have those or a PNG in them */

struct bits {
	const uint8_t *p;		/* the rows; the lowest first, mostly */
	size_t n;
	int w, h, depth;
	bool from_top;
	uint32_t mask[4];		/* red, green, blue, alpha */
	const uint8_t *colors;
	int ncolors, color_size;
};

static uint32_t
get16(const uint8_t *p)
{
	return (uint32_t)(p[0] | p[1] << 8);
}

static uint32_t
get32(const uint8_t *p)
{
	return get16(p) | get16(p + 2) << 16;
}

/* The bits of v that are in the mask, as 0 to 255 */
static uint32_t
masked(uint32_t v, uint32_t mask)
{
	uint32_t most;

	if (mask == 0)
		return 0;
	while ((mask & 1) == 0) {
		mask >>= 1;
		v >>= 1;
	}
	most = mask;
	return (uint32_t)(((uint64_t)(v & mask) * 255 + most / 2) / most);
}

static uint32_t
color_at(const struct bits *b, uint32_t i)
{
	const uint8_t *c = b->colors + i * (uint32_t)b->color_size;

	if (i >= (uint32_t)b->ncolors)
		return 0xff000000;
	return 0xff000000 | (uint32_t)c[2] << 16 | (uint32_t)c[1] << 8 | c[0];
}

/* Runs of the same number, with 8 or 4 bits each */
static void
unpack(const struct bits *b, struct picture *pic)
{
	const uint8_t *p = b->p, *end = p + b->n;
	int x = 0, y = 0, i;

	while (end - p >= 2 && y < b->h) {
		int many = *p++, v = *p++;

		if (many == 0 && v == 0) {		/* the next row */
			x = 0;
			y++;
			continue;
		}
		if (many == 0 && v == 1)
			return;
		if (many == 0 && v == 2) {		/* somewhere else */
			if (end - p < 2)
				return;
			x += *p++;
			y += *p++;
			continue;
		}
		if (many > 0) {
			for (i = 0; i < many; i++, x++)
				if (x < b->w)
					pic->px[(size_t)(b->h - 1 - y) *
					    (size_t)b->w + (size_t)x] =
					    color_at(b, b->depth == 8 ?
					    (uint32_t)v : i % 2 == 0 ?
					    (uint32_t)v >> 4 : (uint32_t)v &
					    15);
			continue;
		}
		/* v of them as they are, and then on to an even place */
		many = b->depth == 8 ? v : (v + 1) / 2;
		if (end - p < many)
			return;
		for (i = 0; i < v; i++, x++)
			if (x < b->w)
				pic->px[(size_t)(b->h - 1 - y) * (size_t)b->w +
				    (size_t)x] = color_at(b, b->depth == 8 ?
				    p[i] : i % 2 == 0 ? (uint32_t)p[i / 2] >>
				    4 : p[i / 2] & 15u);
		p += many;
		if (many % 2 != 0 && p < end)
			p++;
	}
}

/* What comes after the head of the file. at is where the rows are, or 0. An
 * icon is said to be twice as high: below it is what can be seen of it. */
static struct picture *
bits_read(const uint8_t *data, size_t n, size_t at, bool icon)
{
	struct bits b = { 0 };
	struct picture *pic;
	size_t row, head, k;
	uint32_t how = 0, used = 0;
	bool any = false;
	int x, y, i;

	if (n < 12 || (head = get32(data)) > n || head < 12)
		return NULL;
	if (head < 40) {			/* the oldest kind */
		b.w = (int)get16(data + 4);
		b.h = (int)get16(data + 6);
		b.depth = (int)get16(data + 10);
		b.color_size = 3;
	} else {
		b.w = (int)get32(data + 4);
		b.h = (int)get32(data + 8);
		b.depth = (int)get16(data + 14);
		how = get32(data + 16);
		used = get32(data + 32);
		b.color_size = 4;
	}
	if (b.h < 0 && b.h > -(1 << 20)) {
		b.h = -b.h;
		b.from_top = true;
	}
	if (icon)
		b.h /= 2;
	if (b.w <= 0 || b.h <= 0 || b.w > 1 << 15 || b.h > 1 << 15 ||
	    (b.depth != 1 && b.depth != 4 && b.depth != 8 && b.depth != 16 &&
	    b.depth != 24 && b.depth != 32))
		return NULL;
	if (how == 1 ? b.depth != 8 : how == 2 ? b.depth != 4 : how != 0 &&
	    how != 3 && how != 6)
		return NULL;
	k = head;
	if (b.depth == 16) {
		b.mask[0] = 0x7c00;
		b.mask[1] = 0x3e0;
		b.mask[2] = 0x1f;
	} else if (b.depth == 32) {
		b.mask[0] = 0xff0000;
		b.mask[1] = 0xff00;
		b.mask[2] = 0xff;
		b.mask[3] = icon ? 0xff000000 : 0;
	}
	if ((how == 3 || how == 6) && b.depth >= 16) {
		int many = how == 6 || head >= 56 ? 4 : 3;

		if (n < 40 + (size_t)many * 4)
			return NULL;
		for (i = 0; i < many; i++)
			b.mask[i] = get32(data + 40 + i * 4);
		if (head == 40)
			k += (size_t)many * 4;
	}
	if (b.depth <= 8) {
		b.ncolors = used > 0 && used <= 256 ? (int)used : 1 << b.depth;
		if (k + (size_t)b.ncolors * (size_t)b.color_size > n)
			return NULL;
		b.colors = data + k;
		k += (size_t)b.ncolors * (size_t)b.color_size;
	}
	if (at == 0)
		at = k;
	if (at >= n)
		return NULL;
	b.p = data + at;
	b.n = n - at;
	row = ((size_t)b.w * (size_t)b.depth + 31) / 32 * 4;
	/* Don't ask for much memory if there's nothing for it. */
	if ((how == 0 || how == 3 || how == 6) && b.n < row)
		return NULL;
	if ((size_t)b.w * (size_t)b.h > 100 << 20 || ((how == 1 || how == 2) &&
	    (size_t)b.h > b.n * 256))
		return NULL;
	if ((pic = picture_new(b.w, b.h)) == NULL)
		return NULL;
	if (how == 1 || how == 2) {
		unpack(&b, pic);
		return pic;
	}
	for (y = 0; y < b.h && ((size_t)y + 1) * row <= b.n; y++) {
		const uint8_t *p = b.p + (size_t)y * row;
		uint32_t *to = pic->px + (size_t)(b.from_top ? y : b.h - 1 - y)
		    * (size_t)b.w;

		for (x = 0; x < b.w; x++) {
			uint32_t v, a = 255;

			if (b.depth <= 8) {
				v = p[x * b.depth / 8];
				v = v >> (8 - b.depth - x * b.depth % 8) & ((1u
				    << b.depth) - 1);
				to[x] = color_at(&b, v);
				continue;
			}
			if (b.depth == 24) {
				to[x] = 0xff000000 | (uint32_t)p[x * 3 + 2] <<
				    16 | (uint32_t)p[x * 3 + 1] << 8 | p[x * 3];
				continue;
			}
			v = b.depth == 16 ? get16(p + x * 2) : get32(p + x * 4);
			if (b.mask[3] != 0)
				a = masked(v, b.mask[3]);
			any = any || a != 0;
			to[x] = a << 24 | masked(v, b.mask[0]) << 16 | masked(v,
			    b.mask[1]) << 8 | masked(v, b.mask[2]);
		}
	}
	for (k = 0; k < (size_t)b.w * (size_t)b.h && b.mask[3] != 0; k++)
		/* If nothing could be seen, they didn't mean it. */
		pic->px[k] = any ? premultiply(pic->px[k]) : pic->px[k] |
		    0xff000000;
	if (!icon || (b.mask[3] != 0 && any))
		return pic;
	/* One bit for each pixel: is it see-through? */
	at = (size_t)b.h * row;
	row = ((size_t)b.w + 31) / 32 * 4;
	for (y = 0; y < b.h && at + ((size_t)y + 1) * row <= b.n; y++)
		for (x = 0; x < b.w; x++)
			if (b.p[at + (size_t)y * row + (size_t)x / 8] >> (7 -
			    x % 8) & 1)
				pic->px[(size_t)(b.h - 1 - y) * (size_t)b.w +
				    (size_t)x] = 0;
	return pic;
}

struct picture *
bmp_read(const uint8_t *data, size_t n)
{
	size_t at;

	if (n < 26)
		return NULL;
	at = get32(data + 10);
	return at < 14 || at >= n ? NULL : bits_read(data + 14, n - 14, at - 14,
	    false);
}

/* The largest one of those in it, and with the most colors */
struct picture *
ico_read(const uint8_t *data, size_t n)
{
	int many, i;
	uint32_t best = 0, at = 0, size = 0;

	if (n < 22)
		return NULL;
	many = (int)get16(data + 4);
	for (i = 0; i < many && (size_t)i * 16 + 22 <= n; i++) {
		const uint8_t *p = data + 6 + i * 16;
		uint32_t w = p[0] == 0 ? 256 : p[0], from = get32(p + 12), len =
		    get32(p + 8), worth = w * 64 + (get16(p + 6) & 63);

		if (from >= n || len > n - from || worth <= best)
			continue;
		best = worth;
		at = from;
		size = len;
	}
	if (size < 12)
		return NULL;
	if (memcmp(data + at, "\211PNG", 4) == 0)
		return size > 8 ? png_read(data + at, size) : NULL;
	return bits_read(data + at, size, 0, true);
}
