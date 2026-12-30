/* SPDX-License-Identifier: 0BSD */
/* What's packed has to be the same when it's unpacked, and a JPEG nearly. */
#include "../src/pack.h"
#include "../src/picture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t seed = 1;

static uint32_t
any(uint32_t most)
{
	seed = seed * 1103515245 + 12345;
	return (seed >> 8) % most;
}

/* Data of different kinds: noise, few letters, long runs, things that come
 * again from far away */
static void
fill(uint8_t *p, size_t n, int kind)
{
	size_t i = 0, k, far;

	while (i < n) {
		if (kind == 0 || i == 0 || any(kind == 4 ? 400 : 8) == 0)
			p[i++] = (uint8_t)any(kind == 1 ? 3 : 256);
		else if (kind == 1)
			p[i++] = (uint8_t)any(3);
		else {
			far = kind == 2 ? 1 : 1 + any((uint32_t)(i < 40000 ? i :
			    40000));
			for (k = any(kind == 4 ? 3000 : 20); k > 0 && i < n;
			    k--, i++)
				p[i] = p[i - far];
		}
	}
}

int
main(void)
{
	static const size_t sizes[] = { 0, 1, 2, 3, 4, 5, 100, 257, 258, 259,
	    32767, 32768, 32769, 70000, 1000000 };
	int kind, i, k, bad = 0, tried = 0, x, y;
	struct picture *q;
	struct buf z = { 0 };
	uint32_t *px;

	for (kind = 0; kind < 5; kind++)
		for (i = 0; i < COUNT(sizes); i++, tried++) {
			size_t n = sizes[i];
			uint8_t *data = xmalloc(n + 1);
			struct buf back = { 0 };

			fill(data, n, kind);
			z.n = 0;
			pack(data, n, &z);
			if (!inflate((const uint8_t *)z.p, z.n, INFLATE_ZLIB,
			    &back, n +
			    100) || back.n != n || memcmp(back.p != NULL ?
			    back.p : "", data, n) != 0) {
				printf("not ok: kind %d, %zu bytes\n", kind, n);
				bad++;
			}
			if (kind > 0 && n > 1000 && z.n > n / 2) {
				printf("not ok: kind %d, %zu bytes are still "
				    "%zu\n", kind, n, z.n);
				bad++;
			}
			buf_free(&back);
			free(data);
		}
	for (i = 0; i < 4; i++, tried++) {
		static const int size[][2] = { { 64, 64 }, { 1, 1 }, { 130,
		    77 }, { 9, 200 } };
		int w = size[i][0], h = size[i][1], worst = 0;

		px = xmalloc((size_t)w * (size_t)h * 4);
		for (y = 0; y < h; y++)
			for (x = 0; x < w; x++)
				px[y * w + x] = 0xff000000 | (uint32_t)(x * 255
				    / w) << 16 | (uint32_t)(y * 255 / h) << 8 |
				    (x / 16 + y / 16) % 2 * 200;
		z.n = 0;
		jpeg_write(px, w, h, w, 95, &z);
		q = jpeg_read((const uint8_t *)z.p, z.n);
		for (k = 0; q != NULL && k < w * h; k++)
			for (x = 0; x < 24; x += 8) {
				int d = abs((int)(q->px[k] >> x & 255) - (int)
				    (px[k] >> x & 255));

				worst = d > worst ? d : worst;
			}
		if (q == NULL || q->w != w || q->h != h || worst > 40) {
			printf("not ok: a JPEG of %d by %d, off by %d\n", w, h,
			    worst);
			bad++;
		}
		picture_free(q);
		free(px);
	}
	buf_free(&z);
	printf("packing: %d tried, %d bad\n", tried, bad);
	return bad > 0;
}
