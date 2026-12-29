/* SPDX-License-Identifier: 0BSD */
/* Reads JPEG pictures, both baseline and progressive ones, from the ITU's
 * recommendation T.81 and the JFIF specification. This is BDE's reader. */
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "picture.h"

struct table {			/* a Huffman code */
	uint8_t count[17], symbol[256];
	int16_t quick[512];	/* the first 9 bits: length << 8 | symbol */
	bool there;
};

struct component {
	int id, h, v, quant;
	int dc, ac;		/* which tables */
	int last;		/* DC of the block before */
	int blocks_w, blocks_h;	/* with the padding */
	int real_w, real_h;	/* without */
	int16_t *coef;
	uint8_t *px;
};

struct jpeg {
	const uint8_t *in, *end;
	uint32_t hold;
	int count;
	bool marker;		/* no more bits before the next marker */
	uint16_t quant[4][64];
	struct table dc[4], ac[4];
	struct component comp[3];
	int ncomp, w, h, hmax, vmax, restart;
	bool progressive, adobe_rgb;
	int from, to, high, low;	/* the progressive scan's part */
	int run;			/* blocks that are all zero */
};

static const uint8_t zigzag[64] = {
	0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33,
	40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28, 35, 42, 49, 56, 57, 50,
	43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46,
	53, 60, 61, 54, 47, 55, 62, 63 };

static void
fill_bits(struct jpeg *j)
{
	while (j->count <= 24) {
		uint32_t b = 0;

		if (!j->marker && j->in < j->end) {
			b = *j->in;
			if (b == 0xff) {
				if (j->in + 1 < j->end && j->in[1] == 0)
					j->in += 2;
				else {
					/* Zeros from here on. */
					j->marker = true;
					b = 0;
				}
			} else
				j->in++;
		}
		j->hold |= b << (24 - j->count);
		j->count += 8;
	}
}

static int
get_bits(struct jpeg *j, int n)
{
	int v;

	if (n == 0)
		return 0;
	if (j->count < n)
		fill_bits(j);
	v = (int)(j->hold >> (32 - n));
	j->hold <<= n;
	j->count -= n;
	return v;
}

/* A number whose size in bits came first. */
static int
get_number(struct jpeg *j, int n)
{
	int v = get_bits(j, n);

	return n > 0 && v < 1 << (n - 1) ? v - (1 << n) + 1 : v;
}

static int
get_symbol(struct jpeg *j, struct table *t)
{
	int code = 0, first = 0, index = 0, len, q;

	if (j->count < 16)
		fill_bits(j);
	q = t->quick[j->hold >> 23];
	if (q != 0) {
		get_bits(j, q >> 8);
		return q & 255;
	}
	for (len = 1; len <= 16; len++) {
		code |= get_bits(j, 1);
		if (code - first < t->count[len])
			return t->symbol[(index + code - first) & 255];
		index += t->count[len];
		first = (first + t->count[len]) << 1;
		code <<= 1;
	}
	return 0;
}

static void
make_quick(struct table *t)
{
	int code = 0, index = 0, len, i, k;

	memset(t->quick, 0, sizeof(t->quick));
	for (len = 1; len <= 9; len++) {
		for (i = 0; i < t->count[len]; i++, code++, index++)
			for (k = 0; k < 1 << (9 - len); k++) {
				int at = (code << (9 - len)) + k;

				if (at < 512 && index < 256)
					t->quick[at] = len << 8 |
					    t->symbol[index];
			}
		code <<= 1;
	}
	t->there = true;
}

static void
block_baseline(struct jpeg *j, struct component *c, int16_t *b)
{
	int k = 1, s = get_symbol(j, &j->dc[c->dc]) & 15;

	c->last += get_number(j, s);
	b[0] = (int16_t)c->last;
	while (k < 64) {
		int rs = get_symbol(j, &j->ac[c->ac]);

		s = rs & 15;
		if (s == 0) {
			if (rs >> 4 != 15)
				break;
			k += 16;
			continue;
		}
		k += rs >> 4;
		if (k > 63)
			break;
		b[zigzag[k++]] = (int16_t)get_number(j, s);
	}
}

/* One more bit for a number that isn't zero any more. */
static void
refine(struct jpeg *j, int16_t *v)
{
	int bit = 1 << j->low;

	if (get_bits(j, 1) && (*v & bit) == 0)
		*v += *v > 0 ? bit : -bit;
}

static void
block_progressive(struct jpeg *j, struct component *c, int16_t *b)
{
	int k = j->from, s, r;

	if (k == 0) {
		if (j->high == 0) {
			s = get_symbol(j, &j->dc[c->dc]) & 15;
			c->last += get_number(j, s);
			b[0] = (int16_t)((unsigned)c->last << j->low);
		} else if (get_bits(j, 1))
			b[0] |= 1 << j->low;
		return;
	}
	if (j->high == 0) {
		if (j->run > 0) {
			j->run--;
			return;
		}
		while (k <= j->to) {
			int rs = get_symbol(j, &j->ac[c->ac]);

			s = rs & 15;
			r = rs >> 4;
			if (s == 0) {
				if (r < 15) {
					j->run = (1 << r) - 1 +
					    get_bits(j, r);
					break;
				}
				k += 16;
				continue;
			}
			k += r;
			if (k > 63)
				break;
			b[zigzag[k++]] = (int16_t)((unsigned)get_number(j,
			    s) << j->low);
		}
		return;
	}
	/* A later pass over the same numbers. */
	if (j->run == 0) {
		while (k <= j->to) {
			int rs = get_symbol(j, &j->ac[c->ac]), v = 0;

			s = rs & 15;
			r = rs >> 4;
			if (s == 0 && r < 15) {
				j->run = (1 << r) + get_bits(j, r);
				break;
			}
			if (s != 0)
				v = get_bits(j, 1) ? 1 << j->low :
				    -(1 << j->low);
			while (k <= j->to) {
				int16_t *p = &b[zigzag[k++]];

				if (*p != 0)
					refine(j, p);
				else if (r-- == 0) {
					*p = (int16_t)v;
					break;
				}
			}
		}
	}
	if (j->run > 0) {
		for (; k <= j->to; k++)
			if (b[zigzag[k]] != 0)
				refine(j, &b[zigzag[k]]);
		j->run--;
	}
}

static void
restart(struct jpeg *j)
{
	int i;

	j->hold = 0;
	j->count = 0;
	j->run = 0;
	for (i = 0; i < 3; i++)
		j->comp[i].last = 0;
	/* Go on after the restart marker, if that's what's next. */
	while (j->in + 1 < j->end && !(j->in[0] == 0xff && j->in[1] != 0 &&
	    j->in[1] != 0xff))
		j->in++;
	if (j->in + 1 < j->end && j->in[1] >= 0xd0 && j->in[1] <= 0xd7) {
		j->in += 2;
		j->marker = false;
	} else
		j->marker = true;
}

static bool
scan(struct jpeg *j, const uint8_t *p, int len)
{
	struct component *in[3];
	int n = p[0], i, k, x, y, w, h, left = j->restart;

	if (n < 1 || n > 3 || len < 4 + 2 * n)
		return false;
	for (i = 0; i < n; i++) {
		in[i] = NULL;
		for (k = 0; k < j->ncomp; k++)
			if (j->comp[k].id == p[1 + 2 * i])
				in[i] = &j->comp[k];
		if (in[i] == NULL)
			return false;
		in[i]->dc = p[2 + 2 * i] >> 4 & 3;
		in[i]->ac = p[2 + 2 * i] & 3;
	}
	j->from = p[1 + 2 * n];
	j->to = p[2 + 2 * n];
	j->high = p[3 + 2 * n] >> 4;
	j->low = p[3 + 2 * n] & 15;
	if (j->progressive && (j->from > j->to || j->to > 63 || j->low > 13 ||
	    (j->from > 0 && n > 1)))
		return false;
	j->hold = 0;
	j->count = 0;
	j->marker = false;
	j->run = 0;
	for (i = 0; i < 3; i++)
		j->comp[i].last = 0;
	/* One component alone isn't interleaved, and has no padding. */
	w = n == 1 ? in[0]->real_w : in[0]->blocks_w / in[0]->h;
	h = n == 1 ? in[0]->real_h : in[0]->blocks_h / in[0]->v;
	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++) {
			if (j->restart > 0 && left-- == 0) {
				restart(j);
				left = j->restart - 1;
			}
			for (i = 0; i < n; i++) {
				struct component *c = in[i];
				int bw = n == 1 ? 1 : c->h;
				int bh = n == 1 ? 1 : c->v;

				for (k = 0; k < bw * bh; k++) {
					int16_t *b = c->coef + 64 *
					    ((size_t)(y * bh + k / bw) *
					    c->blocks_w + x * bw + k % bw);

					if (j->progressive)
						block_progressive(j, c, b);
					else
						block_baseline(j, c, b);
				}
			}
		}
	return true;
}

static float cosines[8][8];
static pthread_once_t cosines_once = PTHREAD_ONCE_INIT;

static void
cosines_make(void)
{
	int x, u;

	for (x = 0; x < 8; x++)
		for (u = 0; u < 8; u++)
			cosines[x][u] = cosf((2 * x + 1) * u * (float)M_PI /
			    16) * (u == 0 ? sqrtf(0.125f) : 0.5f);
}

/* From frequencies to pixels, eight at a time in one direction. */
static void
idct8(const float *in, int step, float *out, int ostep)
{
	int x, u;

	for (x = 0; x < 4; x++) {
		float even = 0, odd = 0;

		for (u = 0; u < 8; u += 2) {
			even += in[u * step] * cosines[x][u];
			odd += in[(u + 1) * step] * cosines[x][u + 1];
		}
		out[x * ostep] = even + odd;
		out[(7 - x) * ostep] = even - odd;
	}
}

static bool
component_draw(struct jpeg *j, struct component *c)
{
	const uint16_t *q = j->quant[c->quant];
	size_t stride = (size_t)c->blocks_w * 8;
	int bx, by, i;

	c->px = malloc(stride * c->blocks_h * 8);
	if (c->px == NULL)
		return false;
	for (by = 0; by < c->blocks_h; by++)
		for (bx = 0; bx < c->blocks_w; bx++) {
			const int16_t *b = c->coef + 64 * ((size_t)by *
			    c->blocks_w + bx);
			uint8_t *to = c->px + by * 8 * stride + bx * 8;
			float f[64], half[64], done[64];
			bool flat = true;

			for (i = 0; i < 64; i++) {
				f[i] = (float)b[i] * q[i];
				if (i > 0 && b[i] != 0)
					flat = false;
			}
			if (flat)
				for (i = 0; i < 64; i++)
					done[i] = f[0] / 8;
			else {
				for (i = 0; i < 8; i++)
					idct8(f + i, 8, half + i, 8);
				for (i = 0; i < 8; i++)
					idct8(half + 8 * i, 1, done + 8 * i,
					    1);
			}
			for (i = 0; i < 64; i++) {
				float v = done[i] + 128.5f;

				to[(i / 8) * stride + i % 8] = v < 0 ? 0 :
				    v > 255 ? 255 : (uint8_t)v;
			}
		}
	return true;
}

/* A component's value at a pixel, smoothed when it has fewer of them. */
static inline int
sample(const struct jpeg *j, const struct component *c, int x, int y)
{
	int stride = c->blocks_w * 8, fx, fy, x0, y0, x1, y1, a, b;

	if (c->h == j->hmax && c->v == j->vmax)
		return c->px[(size_t)y * stride + x];
	/* In 1/256 pixels of the component. */
	fx = ((2 * x + 1) * c->h * 128) / j->hmax - 128;
	fy = ((2 * y + 1) * c->v * 128) / j->vmax - 128;
	fx = fx < 0 ? 0 : fx;
	fy = fy < 0 ? 0 : fy;
	x0 = fx >> 8;
	y0 = fy >> 8;
	x1 = x0 + 1 < stride ? x0 + 1 : x0;
	y1 = y0 + 1 < c->blocks_h * 8 ? y0 + 1 : y0;
	fx &= 255;
	fy &= 255;
	a = c->px[(size_t)y0 * stride + x0] * (256 - fx) +
	    c->px[(size_t)y0 * stride + x1] * fx;
	b = c->px[(size_t)y1 * stride + x0] * (256 - fx) +
	    c->px[(size_t)y1 * stride + x1] * fx;
	return (a * (256 - fy) + b * fy + 32768) >> 16;
}

static int
byte(float v)
{
	return v < 0 ? 0 : v > 255 ? 255 : (int)(v + 0.5f);
}

static struct picture *
finish(struct jpeg *j)
{
	struct picture *s;
	int i, x, y;

	for (i = 0; i < j->ncomp; i++)
		if (!component_draw(j, &j->comp[i]))
			return NULL;
	s = picture_new(j->w, j->h);
	for (y = 0; s != NULL && y < j->h; y++)
		for (x = 0; x < j->w; x++) {
			int a = sample(j, &j->comp[0], x, y), r = a, g = a,
			    b = a;

			if (j->ncomp == 3) {
				int cb = sample(j, &j->comp[1], x, y);
				int cr = sample(j, &j->comp[2], x, y);

				if (j->adobe_rgb) {
					g = cb;
					b = cr;
				} else {
					r = byte(a + 1.402f * (cr - 128));
					g = byte(a - 0.344136f * (cb - 128) -
					    0.714136f * (cr - 128));
					b = byte(a + 1.772f * (cb - 128));
				}
			}
			s->px[(size_t)y * s->w + x] = 0xff000000 |
			    r << 16 | g << 8 | b;
		}
	return s;
}

static bool
frame(struct jpeg *j, const uint8_t *p, int len)
{
	int i;

	if (len < 6 || p[0] != 8 || j->ncomp != 0)
		return false;
	j->h = p[1] << 8 | p[2];
	j->w = p[3] << 8 | p[4];
	if (j->w == 0 || j->h == 0 || (int64_t)j->w * j->h > 60000000 ||
	    (p[5] != 1 && p[5] != 3) || len < 6 + 3 * p[5])
		return false;
	for (i = 0; i < p[5]; i++) {
		struct component *c = &j->comp[i];

		c->id = p[6 + 3 * i];
		c->h = p[7 + 3 * i] >> 4;
		c->v = p[7 + 3 * i] & 15;
		c->quant = p[8 + 3 * i] & 3;
		if (c->h < 1 || c->h > 4 || c->v < 1 || c->v > 4)
			return false;
		if (p[5] == 1)
			c->h = c->v = 1;
		j->hmax = c->h > j->hmax ? c->h : j->hmax;
		j->vmax = c->v > j->vmax ? c->v : j->vmax;
	}
	for (i = 0; i < p[5]; i++) {
		struct component *c = &j->comp[i];
		int mw = (j->w + 8 * j->hmax - 1) / (8 * j->hmax);
		int mh = (j->h + 8 * j->vmax - 1) / (8 * j->vmax);

		c->blocks_w = mw * c->h;
		c->blocks_h = mh * c->v;
		c->real_w = ((j->w * c->h + j->hmax - 1) / j->hmax + 7) / 8;
		c->real_h = ((j->h * c->v + j->vmax - 1) / j->vmax + 7) / 8;
		c->coef = calloc((size_t)c->blocks_w * c->blocks_h,
		    64 * sizeof(*c->coef));
		if (c->coef == NULL)
			return false;
	}
	j->ncomp = p[5];
	return true;
}

struct picture *
jpeg_read(const uint8_t *data, size_t size)
{
	struct jpeg *j;
	struct picture *s = NULL;
	bool scanned = false;
	int i, k;

	if (size < 4 || data[0] != 0xff || data[1] != 0xd8)
		return NULL;
	pthread_once(&cosines_once, cosines_make);
	j = calloc(1, sizeof(*j));
	if (j == NULL)
		return NULL;
	j->in = data + 2;
	j->end = data + size;
	while (j->end - j->in >= 4) {
		const uint8_t *p = j->in + 4;
		int type = j->in[1], len;

		if (j->in[0] != 0xff || type == 0 || type == 0xff ||
		    (type >= 0xd0 && type <= 0xd7)) {
			j->in++;	/* what's left of the last scan */
			continue;
		}
		if (type == 0xd9)
			break;
		len = (j->in[2] << 8 | j->in[3]) - 2;
		if (len < 0 || len > j->end - p)
			break;
		j->in = p + len;
		if (type == 0xc0 || type == 0xc1 || type == 0xc2) {
			j->progressive = type == 0xc2;
			if (!frame(j, p, len))
				goto out;
		} else if (type >= 0xc3 && type <= 0xcf && type != 0xc4 &&
		    type != 0xcc)
			goto out;	/* lossless and other rare kinds */
		else if (type == 0xc4) {
			while (len >= 17) {
				struct table *t = p[0] >> 4 ? &j->ac[p[0] & 3] :
				    &j->dc[p[0] & 3];
				int n = 0;

				for (i = 1; i <= 16; i++)
					n += t->count[i] = p[i];
				if (n > 256 || len < 17 + n)
					goto out;
				memcpy(t->symbol, p + 17, n);
				make_quick(t);
				p += 17 + n;
				len -= 17 + n;
			}
		} else if (type == 0xdb) {
			while (len >= 65) {
				int wide = p[0] >> 4 ? 2 : 1;

				if (len < 1 + 64 * wide)
					break;
				for (k = 0; k < 64; k++)
					j->quant[p[0] & 3][zigzag[k]] =
					    wide == 2 ? p[1 + 2 * k] << 8 |
					    p[2 + 2 * k] : p[1 + k];
				len -= 1 + 64 * wide;
				p += 1 + 64 * wide;
			}
		} else if (type == 0xdd && len >= 2)
			j->restart = p[0] << 8 | p[1];
		else if (type == 0xee && len >= 12 &&
		    memcmp(p, "Adobe", 5) == 0)
			j->adobe_rgb = p[11] == 0;
		else if (type == 0xda) {
			if (j->ncomp == 0 || len < 1 || !scan(j, p, len))
				goto out;
			scanned = true;
		}
	}
	if (scanned)
		s = finish(j);
out:
	for (i = 0; i < 3; i++) {
		free(j->comp[i].coef);
		free(j->comp[i].px);
	}
	free(j);
	return s;
}
