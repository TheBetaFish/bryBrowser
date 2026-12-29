/* SPDX-License-Identifier: 0BSD */
/* Pictures: PNG, JPEG, GIF, WebP and SVG. */
#ifndef PICTURE_H
#define PICTURE_H

#include "base.h"

struct svg;

/* Pixels are premultiplied 0xAARRGGBB. */
struct picture {
	int w, h;
	uint32_t *px;		/* all frames, one after the other */
	int frames;
	int *ms;		/* how long each one shows, or NULL */
	int loops;		/* 0 is forever */
	struct svg *svg;	/* drawn at the size that's needed */
	bool no_size;		/* an SVG that doesn't say how big it is */
	/* The last one that was scaled */
	uint32_t *scaled;
	int scaled_w, scaled_h, scaled_frame;
	uint32_t scaled_color;
};

struct picture *picture_new(int w, int h);	/* see-through, or NULL */
struct picture *picture_decode(const uint8_t *data, size_t n);
void picture_free(struct picture *p);
/* A frame at another size. It belongs to the picture. The color is what an SVG
 * calls currentColor. */
const uint32_t *picture_at(struct picture *p, int frame, int w, int h,
    uint32_t color);

struct picture *png_read(const uint8_t *data, size_t n);
struct picture *jpeg_read(const uint8_t *data, size_t n);
struct picture *gif_read(const uint8_t *data, size_t n);
struct picture *webp_read(const uint8_t *data, size_t n);
/* extra: more for the style of its root, or NULL. other: the text of a file
 * that a <use> in it names, or NULL. */
struct picture *svg_read(const char *data, size_t n, const char *extra,
    const char *other);
void svg_draw(struct svg *s, uint32_t *px, int w, int h, uint32_t color);
void svg_free(struct svg *s);

static inline uint32_t
premultiply(uint32_t c)
{
	uint32_t a = c >> 24, rb, g;

	if (a == 255)
		return c;
	rb = (c & 0xff00ff) * a + 0x800080;
	rb = (rb + (rb >> 8 & 0xff00ff)) >> 8 & 0xff00ff;
	g = (c >> 8 & 0xff) * a + 0x80;
	g = (g + (g >> 8)) >> 8;
	return a << 24 | rb | g << 8;
}

/* Premultiplied c over what's there, fainter by cover of 0 to 255 */
static inline uint32_t
over(uint32_t below, uint32_t c, unsigned cover)
{
	uint32_t rb, ag, a;

	if (cover != 255) {
		rb = (c & 0xff00ff) * cover + 0x800080;
		ag = (c >> 8 & 0xff00ff) * cover + 0x800080;
		rb = (rb + (rb >> 8 & 0xff00ff)) >> 8 & 0xff00ff;
		ag = (ag + (ag >> 8 & 0xff00ff)) & 0xff00ff00;
		c = rb | ag;
	}
	a = 255 - (c >> 24);
	if (a == 0)
		return c;
	rb = (below & 0xff00ff) * a + 0x800080;
	ag = (below >> 8 & 0xff00ff) * a + 0x800080;
	rb = (rb + (rb >> 8 & 0xff00ff)) >> 8 & 0xff00ff;
	ag = (ag + (ag >> 8 & 0xff00ff)) & 0xff00ff00;
	return c + (rb | ag);
}

#endif
