/* SPDX-License-Identifier: 0BSD */
/* Writing PDF files: pages that are pictures, with their text over it. Nobody
 * sees that, but it can be found, selected and copied. All sizes are points,
 * and y goes down from the top as elsewhere. */
#ifndef PDF_H
#define PDF_H

#include "shape.h"

struct pdf;

/* What's written is added to out, which can be emptied at any time. */
struct pdf *pdf_new(struct buf *out, float w, float h);
void pdf_page(struct pdf *f);
/* This many pixels are one point. What's white all around is left out. */
void pdf_picture(struct pdf *f, const struct image *im, float x, float y,
    float dense);
/* y is what the letters stand on, w how wide all of it is. */
void pdf_text(struct pdf *f, float x, float y, float w, float size,
    const char *s, size_t n);
void pdf_link(struct pdf *f, float x, float y, float w, float h,
    const char *url);
void pdf_end(struct pdf *f, const char *title);		/* and free it */

#endif
