/* SPDX-License-Identifier: 0BSD */
/* Letters that a page brings along: TrueType, WOFF and WOFF2 */
#ifndef TYPEFACE_H
#define TYPEFACE_H

#include "shape.h"

struct typeface;

/* NULL if it's broken, or something else */
struct typeface *typeface_read(const uint8_t *data, size_t n);
/* A file that's installed: it has to stay where it is as long as that's used.
 * Only what's needed of it is read. at: which one, in a collection */
struct typeface *typeface_open(const uint8_t *data, size_t n, int at);
/* Does one of those have this letter? */
bool typeface_covers(const uint8_t *data, size_t n, int at, uint32_t ch);
void typeface_free(struct typeface *f);
size_t typeface_size(const struct typeface *f);		/* in memory */

/* A number that no other one ever had */
unsigned typeface_id(const struct typeface *f);
bool typeface_bold(const struct typeface *f);
bool typeface_italic(const struct typeface *f);

/* Its number for a letter, or 0 if it has none */
int typeface_find(const struct typeface *f, uint32_t ch);
/* Letters that become one, like fi, or the names of pictures in fonts of them:
 * how many of those that follow it are in it, too. 0 if it stays as it is. */
bool typeface_joins(const struct typeface *f, int glyph);
int typeface_join(const struct typeface *f, int *glyph, const int *more, int n);
/* These are shares of the font's size. */
float typeface_wide(const struct typeface *f, int glyph);
void typeface_high(const struct typeface *f, float *up, float *down,
    float *gap);
/* Its outline, standing on x, y */
void typeface_shape(const struct typeface *f, int glyph, float size, float x,
    float y, struct shape *s);

/* A letter that's a picture: a PNG file, for letters of that size in pixels. x, y
 * is where its left top corner is, and how much room it takes. */
struct pictured {
	const uint8_t *data;
	size_t n;
	int size, x, y, wide;
};
bool typeface_pictures(const struct typeface *f);
bool typeface_picture(const struct typeface *f, int glyph,
    struct pictured *p);

/* From cff.c: letters of cubic curves. m is like that of shape_turn. */
struct cff *cff_read(const uint8_t *data, size_t n, int count, bool stays);
void cff_free(struct cff *c);
size_t cff_size(const struct cff *c);
void cff_shape(const struct cff *c, int glyph, const float *m,
    struct shape *s);

/* From brotli.c: what could be read is in out, even if it returns false. */
bool brotli(const uint8_t *in, size_t n, struct buf *out, size_t most);

#endif
