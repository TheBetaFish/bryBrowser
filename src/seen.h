/* SPDX-License-Identifier: 0BSD */
/* What the last picture of a page was made of, so that the next one only needs
 * to have what's different drawn */
#ifndef SEEN_H
#define SEEN_H

#include "paint.h"

struct seen;

/* Draw what s says into im. "was" is the picture from last time, with the same
 * size, or NULL if there's none; *seen says what's in it, and is changed to
 * what's in im. The last "bar" pixels of each row are drawn on by others.
 * False if nothing is different: then im isn't touched. "at" is the part that
 * is: left, top, right, bottom. */
bool seen_paint(struct image *im, const struct image *was, struct sight *s,
    struct seen **seen, int bar, int *at);
/* The same for the rows from y0 to y1 of the page, of which those from see0 to
 * see1 can be seen now: the others may be left out, if they'd take long. What's
 * in "was" has to come from the last call, and "to" says what it got then. s->x
 * is how far the page is scrolled to the side, and s->y is 0. */
bool seen_reel(struct reel *to, const struct reel *was, struct sight *s,
    struct seen **seen, int y0, int y1, int see0, int see1, int *at);
/* Where there's something at all, in a few parts. Returns how many. */
enum { SEEN_RECTS = 8 };
int seen_where(const struct seen *seen, int w, int h, int at[SEEN_RECTS][4]);
void seen_free(struct seen **seen);

/* ---- For paint.c: parts that were drawn for themselves ---- */
/* Will this one stay? Then all of it should be drawn: "all" is where. */
bool seen_whole(const struct seen *s, int group, const float *all);
/* Its pixels, if they are here and there's enough of them */
uint32_t *seen_find(struct seen *s, int group, float *x, float *y, int *w,
    int *h);
/* Keep them. False if they aren't wanted. */
bool seen_keep(struct seen *s, int group, uint32_t *px, float x, float y,
    int w, int h);

#endif
