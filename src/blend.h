/* SPDX-License-Identifier: 0BSD */
/* Colors that mix with what's below them, instead of covering it */
#ifndef BLEND_H
#define BLEND_H

#include <stddef.h>
#include <stdint.h>

/* The canvas counts on this order. */
enum blend {
	BLEND_NOT,
	BLEND_MULTIPLY, BLEND_SCREEN, BLEND_OVERLAY, BLEND_DARKEN,
	BLEND_LIGHTEN, BLEND_DODGE, BLEND_BURN, BLEND_HARD, BLEND_SOFT,
	BLEND_DIFFERENCE, BLEND_EXCLUDE, BLEND_HUE, BLEND_SATURATION,
	BLEND_COLOR, BLEND_LUMINOSITY,
	BLEND_ADD,			/* plus-lighter */
};

/* What mix-blend-mode calls it, n letters long. BLEND_NOT if it's unknown */
enum blend blend_named(const char *s, size_t n);
/* Premultiplied s on top of b */
uint32_t blend_one(enum blend how, uint32_t b, uint32_t s);
/* n of them, fainter by cover of 0 to 255 */
void blend_pixels(enum blend how, uint32_t *to, const uint32_t *from,
    unsigned cover, int n);

#endif
