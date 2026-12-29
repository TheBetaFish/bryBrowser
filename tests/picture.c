/* SPDX-License-Identifier: 0BSD */
/* Write the pixels of a picture, premultiplied, as RGBA: picture FILE FRAME
 * prints the size and how many frames there are, then the pixels. */
#include "../src/picture.h"

#include <stdio.h>
#include <stdlib.h>

int
main(int argc, char **argv)
{
	struct buf b = { 0 };
	struct picture *p;
	char part[65536];
	FILE *f = argc > 2 ? fopen(argv[1], "rb") : NULL;
	size_t n, i;
	int k = argc > 2 ? atoi(argv[2]) : 0;

	if (f == NULL)
		return 2;
	while ((n = fread(part, 1, sizeof(part), f)) > 0)
		buf_add(&b, part, n);
	p = picture_decode((uint8_t *)b.p, b.n);
	if (p == NULL || k >= p->frames || p->px == NULL)
		return 1;
	printf("%d %d %d\n", p->w, p->h, p->frames);
	n = (size_t)p->w * (size_t)p->h;
	for (i = 0; i < n; i++) {
		uint32_t c = p->px[n * (size_t)k + i];

		putchar((int)(c >> 16 & 255));
		putchar((int)(c >> 8 & 255));
		putchar((int)(c & 255));
		putchar((int)(c >> 24));
	}
	picture_free(p);
	buf_free(&b);
	fclose(f);
	return 0;
}
