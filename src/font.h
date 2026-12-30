/* SPDX-License-Identifier: 0BSD */
/* Text in BDE's letters, with what they don't have */
#ifndef FONT_H
#define FONT_H

#include "css.h"
#include "shape.h"

float font_width(const char *s, int n, const struct style *st);
/* y is what the letters stand on. */
void font_draw(struct image *im, float x, float y, const char *s, int n,
    const struct style *st, uint32_t color);
/* How far letters go up and down from the line, and what's between lines */
void font_high(const struct style *st, float *up, float *down, float *gap);
/* How many bytes there are up to x, to the nearest gap between letters */
int font_at(const char *s, int n, const struct style *st, float x);

#endif
