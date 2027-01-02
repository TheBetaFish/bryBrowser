/* SPDX-License-Identifier: 0BSD */
/* Pictures: PNG, JPEG, GIF, WebP, AVIF, BMP, ICO and SVG. */
#ifndef PICTURE_H
#define PICTURE_H

#include <string.h>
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
	uint64_t id;		/* from seen.c: addresses can come again */
	bool scaled_crisp;
	bool film;		/* it's another one soon, so it has to be
				 * scaled fast; and nothing shines through */
	/* The player has scaled it already, to the size that was wanted for the
	 * last one: or else NULL */
	const uint32_t *fit;
	int fit_w, fit_h, want_w, want_h;
	/* The last one that was scaled */
	uint32_t *scaled;
	int scaled_w, scaled_h, scaled_frame;
	size_t scaled_room;	/* in pixels */
	uint32_t scaled_color;
};

struct picture *picture_new(int w, int h);	/* see-through, or NULL */
struct picture *picture_decode(const uint8_t *data, size_t n);
/* It's made of pixels, and there are so many bytes that it can take a while:
 * any thread can do it. */
bool picture_slow(const uint8_t *data, size_t n);
void picture_free(struct picture *p);
/* A frame at another size. It belongs to the picture. The color is what an SVG
 * calls currentColor. */
extern bool picture_crisp;		/* large pixels stay square */
const uint32_t *picture_at(struct picture *p, int frame, int w, int h,
    uint32_t color);

struct picture *png_read(const uint8_t *data, size_t n);
struct picture *jpeg_read(const uint8_t *data, size_t n);
struct picture *gif_read(const uint8_t *data, size_t n);
struct picture *webp_read(const uint8_t *data, size_t n);
bool avif_is(const uint8_t *data, size_t n);
struct picture *avif_read(const uint8_t *data, size_t n);
struct picture *bmp_read(const uint8_t *data, size_t n);
struct picture *ico_read(const uint8_t *data, size_t n);
/* extra: more for the style of its root, or NULL. other: the text of a file
 * that a <use> in it names, or NULL. */
struct picture *svg_read(const char *data, size_t n, const char *extra,
    const char *other);
/* Where the shapes in it are: x, y, w and h, how long their lines are together,
 * and the place that's so far along them. False if there are none */
bool svg_measure(const char *data, size_t n, float at, float out[7]);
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

/* The same for many at once, four at a time */
typedef uint32_t four_pixels __attribute__((vector_size(16)));
typedef uint16_t their_halves __attribute__((vector_size(16)));

static inline four_pixels
four_fade(four_pixels v, their_halves by)
{
	their_halves rb = (their_halves)(v & 0xff00ff) * by + 128, ag =
	    (their_halves)(v >> 8 & 0xff00ff) * by + 128;

	rb = (rb + (rb >> 8)) >> 8;
	ag = (ag + (ag >> 8)) >> 8;
	return (four_pixels)rb | (four_pixels)ag << 8;
}

/* n pixels of one color */
static inline void
over_row(uint32_t *to, uint32_t c, unsigned cover, int n)
{
	four_pixels all, v;
	their_halves left = { 0 };
	int i = 0;

	c = over(0, c, cover);
	if (c == 0)
		return;
	all = c - (four_pixels){ 0 };
	left += (uint16_t)(255 - (c >> 24));
	for (; i + 4 <= n; i += 4) {
		memcpy(&v, to + i, sizeof(v));
		v = all + four_fade(v, left);
		memcpy(to + i, &v, sizeof(v));
	}
	for (; i < n; i++)
		to[i] = over(to[i], c, 255);
}

/* n pixels from others */
static inline void
over_pixels(uint32_t *to, const uint32_t *from, unsigned cover, int n)
{
	four_pixels v, c, a;
	their_halves by = { 0 };
	int i = 0;

	by += (uint16_t)cover;
	for (; i + 4 <= n; i += 4) {
		if ((from[i] | from[i + 1] | from[i + 2] | from[i + 3]) == 0)
			continue;
		memcpy(&c, from + i, sizeof(c));
		memcpy(&v, to + i, sizeof(v));
		if (cover != 255)
			c = four_fade(c, by);
		a = 255 - (c >> 24);
		v = c + four_fade(v, (their_halves)(a | a << 16));
		memcpy(to + i, &v, sizeof(v));
	}
	for (; i < n; i++)
		to[i] = over(to[i], from[i], cover);
}

#endif
