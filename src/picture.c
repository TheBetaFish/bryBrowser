/* SPDX-License-Identifier: 0BSD */
/* What all pictures have in common, and the PNG and GIF ones, from their
 * specifications. */
#include "picture.h"

#include <stdlib.h>
#include <string.h>

enum { PIXELS_MOST = 64 * 1024 * 1024 };	/* in one picture */

struct picture *
picture_new(int w, int h)
{
	struct picture *p;

	if (w <= 0 || h <= 0 || w > 32767 || h > 32767 ||
	    (int64_t)w * h > PIXELS_MOST)
		return NULL;
	p = xcalloc(1, sizeof(*p));
	p->w = w;
	p->h = h;
	p->frames = 1;
	p->px = calloc((size_t)w * (size_t)h, sizeof(*p->px));
	if (p->px == NULL) {
		free(p);
		return NULL;
	}
	return p;
}

void
picture_free(struct picture *p)
{
	if (p == NULL)
		return;
	svg_free(p->svg);
	free(p->px);
	free(p->ms);
	free(p->scaled);
	free(p);
}

struct picture *
picture_decode(const uint8_t *data, size_t n)
{
	const char *s = (const char *)data;
	size_t i = 0;

	if (n > 8 && memcmp(data, "\211PNG\r\n\032\n", 8) == 0)
		return png_read(data, n);
	if (n > 6 && memcmp(data, "GIF8", 4) == 0)
		return gif_read(data, n);
	if (n > 3 && data[0] == 0xff && data[1] == 0xd8)
		return jpeg_read(data, n);
	if (n > 20 && memcmp(data, "RIFF", 4) == 0 && memcmp(data + 8, "WEBP",
	    4) == 0)
		return webp_read(data, n);
	if (avif_is(data, n))
		return avif_read(data, n);
	if (n > 26 && memcmp(data, "BM", 2) == 0)
		return bmp_read(data, n);
	if (n > 22 && memcmp(data, "\0\0\1\0", 4) == 0)
		return ico_read(data, n);
	if (n > 3 && memcmp(data, "\xef\xbb\xbf", 3) == 0)
		i = 3;
	while (i < n && is_space(s[i]))
		i++;
	if (i < n && s[i] == '<')
		return svg_read(s, n, NULL, NULL);
	return NULL;
}

/* The average of all the pixels that one covers, or of its neighbors when it's
 * made bigger. One direction at a time. */
struct share {
	int from, n;
	uint32_t at[2];		/* for bigger: the shares of two */
};

static void
scale_row(const uint32_t *in, int step, int from, uint32_t *out, int ostep,
    int to)
{
	int i, k;

	if (to >= from) {
		for (i = 0; i < to; i++) {
			int64_t at = ((int64_t)(2 * i + 1) * from * 128) / to -
			    128;
			int a, f;
			uint32_t p, q, rb, ag;

			at = at < 0 ? 0 : at;
			a = (int)(at >> 8);
			f = (int)(at & 255);
			p = in[(size_t)a * step];
			q = a + 1 < from ? in[(size_t)(a + 1) * step] : p;
			rb = ((p & 0xff00ff) * (256 - f) +
			    (q & 0xff00ff) * f) >> 8 & 0xff00ff;
			ag = ((p >> 8 & 0xff00ff) * (256 - f) +
			    (q >> 8 & 0xff00ff) * f) & 0xff00ff00;
			out[(size_t)i * ostep] = rb | ag;
		}
		return;
	}
	for (i = 0; i < to; i++) {
		/* In 1/to pixels of the source */
		int64_t a = (int64_t)i * from, b = a + from;
		uint64_t sum[4] = { 0 };

		for (k = (int)(a / to); (int64_t)k * to < b; k++) {
			int64_t lo = (int64_t)k * to, hi = lo + to;
			uint32_t p = in[(size_t)k * step];
			uint64_t part;

			lo = lo < a ? a : lo;
			hi = hi > b ? b : hi;
			part = (uint64_t)(hi - lo);
			sum[0] += (p & 255) * part;
			sum[1] += (p >> 8 & 255) * part;
			sum[2] += (p >> 16 & 255) * part;
			sum[3] += (p >> 24) * part;
		}
		out[(size_t)i * ostep] = 0;
		for (k = 0; k < 4; k++)
			out[(size_t)i * ostep] |= (uint32_t)((sum[k] +
			    (uint64_t)from / 2) / (uint64_t)from) << (8 * k);
	}
}

/* Between two pixels each, or the mean of 2 x 2 before that if it gets a lot
 * smaller: for films */
static void
scale_film(const uint32_t *px, int pw, int ph, uint32_t *out, int w, int h)
{
	uint32_t *half = NULL, *mixed, *own = NULL;
	int x, y, i;

	while (w * 2 <= pw && h * 2 <= ph) {
		int hw = pw / 2, hh = ph / 2;

		half = xmalloc((size_t)hw * (size_t)hh * 4);
		for (y = 0; y < hh; y++) {
			const uint32_t *a = px + (size_t)y * 2 * (size_t)pw,
			    *b = a + pw;
			uint32_t *to = half + (size_t)y * (size_t)hw;

			for (x = 0; x < hw; x++, a += 2, b += 2) {
				uint32_t rb = (a[0] & 0xff00ff) + (a[1] &
				    0xff00ff) + (b[0] & 0xff00ff) + (b[1] &
				    0xff00ff) + 0x20002, g = (a[0] & 0xff00) +
				    (a[1] & 0xff00) + (b[0] & 0xff00) + (b[1] &
				    0xff00) + 0x200;

				to[x] = 0xff000000 | (rb >> 2 & 0xff00ff) |
				    (g >> 2 & 0xff00);
			}
		}
		free(own);
		px = own = half;
		pw = hw;
		ph = hh;
	}
	/* One more, for the last pixel's neighbor */
	mixed = xmalloc(((size_t)pw + 1) * 4);
	for (y = 0; y < h; y++, out += w) {
		int64_t at = ((int64_t)(2 * y + 1) * ph * 128) / h - 128, by;
		const uint32_t *a, *b;
		uint32_t f;

		at = at < 0 ? 0 : at;
		a = px + (size_t)(at >> 8) * (size_t)pw;
		b = (at >> 8) + 1 < ph ? a + pw : a;
		f = (uint32_t)(at & 255);
		for (i = 0; i < pw; i++) {
			uint32_t rb = ((a[i] & 0xff00ff) * (256 - f) + (b[i] &
			    0xff00ff) * f) >> 8 & 0xff00ff, g = ((a[i] >> 8 &
			    0xff) * (256 - f) + (b[i] >> 8 & 0xff) * f) &
			    0xff00;

			mixed[i] = rb | g;
		}
		mixed[pw] = mixed[pw - 1];
		by = ((int64_t)pw << 16) / w;
		at = by / 2 - 32768;
		for (x = 0; x < w; x++, at += by) {
			int64_t k = at < 0 ? 0 : at;
			const uint32_t *p = mixed + (k >> 16);
			uint32_t rb, g;

			f = (uint32_t)(k >> 8 & 255);
			rb = ((p[0] & 0xff00ff) * (256 - f) + (p[1] &
			    0xff00ff) * f) >> 8 & 0xff00ff;
			g = ((p[0] >> 8 & 0xff) * (256 - f) + (p[1] >> 8 &
			    0xff) * f) & 0xff00;
			out[x] = 0xff000000 | rb | g;
		}
	}
	free(mixed);
	free(own);
}

/* image-rendering: pixelated */
bool picture_crisp;

const uint32_t *
picture_at(struct picture *p, int frame, int w, int h, uint32_t color)
{
	const uint32_t *px;
	uint32_t *half;
	int i;

	if (w <= 0 || h <= 0 || (int64_t)w * h > PIXELS_MOST)
		return NULL;
	frame = p->frames > 0 ? frame % p->frames : 0;
	if (p->svg == NULL)
		color = 0;
	px = p->px + (size_t)frame * p->w * p->h;
	if (p->svg == NULL && w == p->w && h == p->h)
		return px;
	if (p->scaled != NULL && p->scaled_crisp != picture_crisp) {
		free(p->scaled);
		p->scaled = NULL;
		p->scaled_room = 0;
	}
	p->scaled_crisp = picture_crisp;
	if (p->scaled != NULL && p->scaled_w == w && p->scaled_h == h &&
	    p->scaled_frame == frame && p->scaled_color == color)
		return p->scaled;
	if (p->film && !picture_crisp && p->scaled != NULL && p->scaled_room >= (size_t)w *
	    (size_t)h) {
		p->scaled_w = w;
		p->scaled_h = h;
		p->scaled_frame = frame;
		scale_film(px, p->w, p->h, p->scaled, w, h);
		return p->scaled;
	}
	free(p->scaled);
	p->scaled = calloc((size_t)w * h, sizeof(*p->scaled));
	p->scaled_room = (size_t)w * (size_t)h;
	if (p->scaled == NULL)
		return NULL;
	p->scaled_w = w;
	p->scaled_h = h;
	p->scaled_frame = frame;
	p->scaled_color = color;
	if (p->svg != NULL) {
		svg_draw(p->svg, p->scaled, w, h, color);
		return p->scaled;
	}
	if (p->film && !picture_crisp) {
		scale_film(px, p->w, p->h, p->scaled, w, h);
		return p->scaled;
	}
	if (picture_crisp) {
		for (i = 0; i < w * h; i++)
			p->scaled[i] = px[(size_t)((int64_t)(i / w) * p->h /
			    h) * (size_t)p->w + (size_t)((int64_t)(i % w) *
			    p->w / w)];
		return p->scaled;
	}
	half = xcalloc((size_t)w * p->h, sizeof(*half));
	for (i = 0; i < p->h; i++)
		scale_row(px + (size_t)i * p->w, 1, p->w, half + (size_t)i * w,
		    1, w);
	for (i = 0; i < w; i++)
		scale_row(half + i, w, p->h, p->scaled + i, w, h);
	free(half);
	return p->scaled;
}

/* ---- PNG ---- */

static uint32_t
be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
	    (uint32_t)p[2] << 8 | p[3];
}

static int
paeth(int a, int b, int c)
{
	int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);

	return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

struct png {
	int w, h, depth, type;
	int samples;			/* in a pixel */
	uint32_t palette[256];
	bool clear;			/* one color is see-through */
	int clear_at[3];
};

/* A sample of a row, as it's stored */
static int
sample(const struct png *g, const uint8_t *row, int i)
{
	if (g->depth == 8)
		return row[i];
	if (g->depth == 16)
		return row[2 * i] << 8 | row[2 * i + 1];
	return row[i * g->depth / 8] >> (8 - g->depth - i * g->depth % 8) &
	    ((1 << g->depth) - 1);
}

static uint32_t
pixel(const struct png *g, const uint8_t *row, int x)
{
	int v[4] = { 0 }, i, most = (1 << g->depth) - 1, alpha = 255;

	for (i = 0; i < g->samples; i++)
		v[i] = sample(g, row, x * g->samples + i);
	if (g->type == 3)
		return premultiply(g->palette[v[0]]);
	if (g->clear && v[0] == g->clear_at[0] && (g->type == 0 ||
	    (v[1] == g->clear_at[1] && v[2] == g->clear_at[2])))
		return 0;
	for (i = 0; i < g->samples; i++)
		v[i] = g->depth == 16 ? v[i] >> 8 : v[i] * 255 / most;
	if (g->type == 4)
		alpha = v[1];
	else if (g->type == 6)
		alpha = v[3];
	if (g->type == 0 || g->type == 4)
		v[1] = v[2] = v[0];
	return premultiply((uint32_t)alpha << 24 | (uint32_t)v[0] << 16 |
	    (uint32_t)v[1] << 8 | (uint32_t)v[2]);
}

struct picture *
png_read(const uint8_t *data, size_t n)
{
	/* Interlaced ones come as seven smaller pictures. */
	static const uint8_t x0[7] = { 0, 4, 0, 2, 0, 1, 0 },
	    y0[7] = { 0, 0, 4, 0, 2, 0, 1 }, dx[7] = { 8, 8, 4, 4, 2, 2, 1 },
	    dy[7] = { 8, 8, 8, 4, 4, 2, 2 };
	static const int per_pixel[] = { 1, 0, 3, 1, 2, 0, 4 };
	struct buf packed = { 0 }, raw = { 0 };
	struct picture *s = NULL;
	struct png g = { 0 };
	size_t at, total = 0, bpp;
	bool interlaced = false;
	int i, pass;

	for (i = 0; i < 256; i++)
		g.palette[i] = 0xff000000;
	for (at = 8; at < n && n - at >= 12;) {
		uint32_t len = be32(data + at);
		const uint8_t *id = data + at + 4, *p = data + at + 8;

		if (len > n - at - 12) {
			if (memcmp(id, "IDAT", 4) != 0)
				break;
			len = (uint32_t)(n - at - 12);	/* cut off */
		}
		if (memcmp(id, "IHDR", 4) == 0 && len == 13) {
			if (be32(p) > 32767 || be32(p + 4) > 32767)
				goto out;
			g.w = (int)be32(p);
			g.h = (int)be32(p + 4);
			g.depth = p[8];
			g.type = p[9];
			interlaced = p[12] == 1;
			if (g.type > 6 || per_pixel[g.type] == 0 ||
			    p[12] > 1 || !(g.depth == 8 || (g.depth == 16 &&
			    g.type != 3) || ((g.depth == 1 || g.depth == 2 ||
			    g.depth == 4) && (g.type == 0 || g.type == 3))))
				goto out;
			g.samples = per_pixel[g.type];
		} else if (memcmp(id, "PLTE", 4) == 0) {
			for (i = 0; i < 256 && (uint32_t)i * 3 + 2 < len; i++)
				g.palette[i] = 0xff000000 |
				    (uint32_t)p[i * 3] << 16 |
				    (uint32_t)p[i * 3 + 1] << 8 | p[i * 3 + 2];
		} else if (memcmp(id, "tRNS", 4) == 0) {
			for (i = 0; g.type == 3 && i < 256 && (uint32_t)i <
			    len; i++)
				g.palette[i] = (g.palette[i] & 0xffffff) |
				    (uint32_t)p[i] << 24;
			if ((g.type == 0 && len >= 2) || (g.type == 2 &&
			    len >= 6)) {
				g.clear = true;
				for (i = 0; i < (g.type == 0 ? 1 : 3); i++)
					g.clear_at[i] = p[2 * i] << 8 |
					    p[2 * i + 1];
			}
		} else if (memcmp(id, "IDAT", 4) == 0)
			buf_add(&packed, p, len);
		else if (memcmp(id, "IEND", 4) == 0)
			break;
		at += 12 + (size_t)len;
	}
	if (g.samples == 0 || packed.n == 0)
		goto out;
	s = picture_new(g.w, g.h);
	if (s == NULL)
		goto out;
	for (pass = interlaced ? 0 : 7; pass < (interlaced ? 7 : 8); pass++) {
		size_t w = pass == 7 ? (size_t)g.w :
		    (size_t)(g.w - x0[pass] + dx[pass] - 1) / dx[pass];
		size_t h = pass == 7 ? (size_t)g.h :
		    (size_t)(g.h - y0[pass] + dy[pass] - 1) / dy[pass];

		if (w > 0 && h > 0)
			total += h * ((w * g.samples * g.depth + 7) / 8 + 1);
	}
	inflate((uint8_t *)packed.p, packed.n, INFLATE_ZLIB, &raw, total);
	if (raw.n == 0) {
		picture_free(s);
		s = NULL;
		goto out;
	}
	/* If it's cut off, show the part that's there. */
	if (raw.n < total) {
		size_t had = raw.n;

		raw.p = xrealloc(raw.p, total + 1);
		memset(raw.p + had, 0, total + 1 - had);
		raw.n = total;
		raw.room = total + 1;
		total = had;
	}
	bpp = (size_t)(g.samples * g.depth + 7) / 8;
	at = 0;
	for (pass = interlaced ? 0 : 7; pass < (interlaced ? 7 : 8); pass++) {
		int w = pass == 7 ? g.w : (g.w - x0[pass] + dx[pass] - 1) /
		    dx[pass];
		int h = pass == 7 ? g.h : (g.h - y0[pass] + dy[pass] - 1) /
		    dy[pass];
		size_t row = ((size_t)w * g.samples * g.depth + 7) / 8, x;
		uint8_t *up = NULL;
		int y;

		if (w <= 0 || h <= 0)
			continue;
		for (y = 0; y < h && at < total; y++, at += row + 1) {
			uint8_t *cur = (uint8_t *)raw.p + at + 1;
			int filter = cur[-1];
			uint32_t *to;

			for (x = 0; filter != 0 && x < row; x++) {
				int a = x >= bpp ? cur[x - bpp] : 0;
				int b = up != NULL ? up[x] : 0;
				int c = up != NULL && x >= bpp ? up[x - bpp] :
				    0;

				cur[x] = (uint8_t)(cur[x] + (filter == 1 ? a :
				    filter == 2 ? b : filter == 3 ?
				    (a + b) / 2 : filter == 4 ?
				    paeth(a, b, c) : 0));
			}
			up = cur;
			if (pass == 7) {
				to = s->px + (size_t)y * g.w;
				for (x = 0; x < (size_t)w; x++)
					to[x] = pixel(&g, cur, (int)x);
			} else {
				to = s->px + (size_t)(y0[pass] + y * dy[pass]) *
				    g.w + x0[pass];
				for (x = 0; x < (size_t)w; x++)
					to[x * dx[pass]] = pixel(&g, cur,
					    (int)x);
			}
		}
	}
out:
	buf_free(&packed);
	buf_free(&raw);
	return s;
}

/* ---- GIF ---- */

struct gif {
	const uint8_t *p, *end;
};

/* All the small blocks from here on, as one */
static void
gif_blocks(struct gif *g, struct buf *out)
{
	while (g->p < g->end && *g->p != 0) {
		size_t n = *g->p++;

		if (n > (size_t)(g->end - g->p))
			n = (size_t)(g->end - g->p);
		if (out != NULL)
			buf_add(out, g->p, n);
		g->p += n;
	}
	if (g->p < g->end)
		g->p++;
}

/* LZW: codes stand for longer and longer rows of pixels. */
static void
gif_unpack(const uint8_t *in, size_t n, int bits, uint8_t *out, size_t room)
{
	uint16_t before[4096];
	uint8_t last[4096], first[4096], stack[4097];
	int clear = 1 << bits, next = clear + 2, size = bits + 1, old = -1, i;
	uint32_t hold = 0;
	int have = 0;
	size_t at = 0, k = 0;

	for (i = 0; i < clear; i++) {
		before[i] = 0xffff;
		last[i] = first[i] = (uint8_t)i;
	}
	for (;;) {
		int code, c, depth = 0;

		while (have < size) {
			if (k == n)
				return;
			hold |= (uint32_t)in[k++] << have;
			have += 8;
		}
		code = (int)(hold & ((1u << size) - 1));
		hold >>= size;
		have -= size;
		if (code == clear) {
			next = clear + 2;
			size = bits + 1;
			old = -1;
			continue;
		}
		if (code == clear + 1)
			return;
		if (code > next || (code == next && old < 0) ||
		    (old < 0 && code >= clear))
			return;
		c = code;
		if (code == next) {
			stack[depth++] = first[old];
			c = old;
		}
		while (c != 0xffff && depth < 4097) {
			stack[depth++] = last[c];
			c = before[c];
		}
		if (old >= 0 && next < 4096) {
			before[next] = (uint16_t)old;
			last[next] = stack[depth - 1];
			first[next] = first[old];
			next++;
			if (next == 1 << size && size < 12)
				size++;
		}
		old = code;
		while (depth > 0) {
			if (at == room)
				return;
			out[at++] = stack[--depth];
		}
	}
}

struct picture *
gif_read(const uint8_t *data, size_t n)
{
	struct gif g = { data, data + n };
	uint32_t common[256] = { 0 }, own[256];
	uint32_t *canvas = NULL, *before = NULL;
	struct picture *s = NULL;
	int w, h, i, dispose = 0, clear = -1, delay = 0, room = 0;
	size_t size;

	if (n < 13)
		return NULL;
	w = data[6] | data[7] << 8;
	h = data[8] | data[9] << 8;
	s = picture_new(w, h);
	if (s == NULL)
		return NULL;
	s->loops = 1;
	s->frames = 0;
	size = (size_t)w * h;
	canvas = xcalloc(size, sizeof(*canvas));
	g.p += 13;
	if (data[10] & 128) {
		int count = 2 << (data[10] & 7);

		if (g.end - g.p < count * 3)
			goto out;
		for (i = 0; i < count; i++, g.p += 3)
			common[i] = 0xff000000 | (uint32_t)g.p[0] << 16 |
			    (uint32_t)g.p[1] << 8 | g.p[2];
	}
	while (g.p < g.end && *g.p != 0x3b) {
		int kind = *g.p++;

		if (kind == 0x21 && g.end - g.p >= 2) {
			int label = *g.p++;

			if (label == 0xf9 && g.end - g.p >= 6 && g.p[0] == 4) {
				dispose = g.p[1] >> 2 & 7;
				delay = (g.p[2] | g.p[3] << 8) * 10;
				clear = g.p[1] & 1 ? g.p[4] : -1;
			} else if (label == 0xff && g.end - g.p >= 17 &&
			    memcmp(g.p + 1, "NETSCAPE2.0", 11) == 0) {
				s->loops = g.p[14] | g.p[15] << 8;
				if (s->loops > 0)
					s->loops++;
			}
			gif_blocks(&g, NULL);
		} else if (kind == 0x2c && g.end - g.p >= 10) {
			int fx = g.p[0] | g.p[1] << 8, fy = g.p[2] |
			    g.p[3] << 8, fw = g.p[4] | g.p[5] << 8, fh =
			    g.p[6] | g.p[7] << 8, flags = g.p[8], bits, x, y;
			const uint32_t *colors = common;
			struct buf packed = { 0 };
			uint8_t *px;

			g.p += 9;
			if (flags & 128) {
				int count = 2 << (flags & 7);

				memset(own, 0, sizeof(own));
				if (g.end - g.p < count * 3)
					goto out;
				for (i = 0; i < count; i++, g.p += 3)
					own[i] = 0xff000000 |
					    (uint32_t)g.p[0] << 16 |
					    (uint32_t)g.p[1] << 8 | g.p[2];
				colors = own;
			}
			if (g.p == g.end)
				goto out;
			bits = *g.p++;
			if (bits < 1 || bits > 11 || fw == 0 || fh == 0 ||
			    (int64_t)fw * fh > PIXELS_MOST)
				goto out;
			gif_blocks(&g, &packed);
			px = xcalloc((size_t)fw * fh + 1, 1);
			memset(px, clear >= 0 ? clear : 0, (size_t)fw * fh);
			if (packed.n > 0)
				gif_unpack((uint8_t *)packed.p, packed.n, bits,
				    px, (size_t)fw * fh);
			buf_free(&packed);
			if (dispose == 3) {
				free(before);
				before = xmalloc(size * sizeof(*before));
				memcpy(before, canvas, size * sizeof(*before));
			}
			for (y = 0; y < fh; y++) {
				int to = y;

				if (flags & 64) {	/* rows out of order */
					int a = (fh + 7) / 8, b = (fh + 3) / 8,
					    c = (fh + 1) / 4;

					to = y < a ? y * 8 : y < a + b ?
					    (y - a) * 8 + 4 : y < a + b + c ?
					    (y - a - b) * 4 + 2 :
					    (y - a - b - c) * 2 + 1;
				}
				if (fy + to >= h || to >= fh)
					continue;
				for (x = 0; x < fw && fx + x < w; x++) {
					int v = px[(size_t)y * fw + x];

					if (v != clear)
						canvas[(size_t)(fy + to) * w +
						    fx + x] = colors[v];
				}
			}
			free(px);
			/* Too many would take too much memory. */
			if ((uint64_t)size * (uint64_t)(s->frames + 1) >
			    PIXELS_MOST / 2 && s->frames > 0)
				goto out;
			if (s->frames == room) {
				room = room > 0 ? room * 2 : 1;
				s->px = xrealloc(s->px, size * (size_t)room *
				    sizeof(*s->px));
				s->ms = xrealloc(s->ms, (size_t)room *
				    sizeof(*s->ms));
			}
			memcpy(s->px + size * (size_t)s->frames, canvas, size *
			    sizeof(*canvas));
			s->ms[s->frames++] = delay < 20 ? 100 : delay;
			if (dispose == 2)
				for (y = fy; y < fy + fh && y < h; y++)
					for (x = fx; x < fx + fw && x < w; x++)
						canvas[(size_t)y * w + x] = 0;
			else if (dispose == 3)
				memcpy(canvas, before, size * sizeof(*before));
			dispose = delay = 0;
			clear = -1;
		} else if (kind != 0)
			break;
	}
out:
	free(canvas);
	free(before);
	if (s->frames == 0) {
		picture_free(s);
		return NULL;
	}
	return s;
}
