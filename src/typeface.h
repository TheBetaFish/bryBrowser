/* SPDX-License-Identifier: 0BSD */
/* Letters that a page brings along: TrueType, WOFF and WOFF2 */
#ifndef TYPEFACE_H
#define TYPEFACE_H

#include "shape.h"

struct typeface;

/* NULL if it's broken, or something else */
struct typeface *typeface_read(const uint8_t *data, size_t n);
void typeface_free(struct typeface *f);
size_t typeface_size(const struct typeface *f);		/* in memory */

/* A number that no other one ever had */
unsigned typeface_id(const struct typeface *f);
bool typeface_bold(const struct typeface *f);

/* Its number for a letter, or 0 if it has none */
int typeface_find(const struct typeface *f, uint32_t ch);
/* These are shares of the font's size. */
float typeface_wide(const struct typeface *f, int glyph);
void typeface_high(const struct typeface *f, float *up, float *down,
    float *gap);
/* Its outline, standing on x, y */
void typeface_shape(const struct typeface *f, int glyph, float size, float x,
    float y, struct shape *s);

/* From brotli.c: what could be read is in out, even if it returns false. */
bool brotli(const uint8_t *in, size_t n, struct buf *out, size_t most);

#endif
