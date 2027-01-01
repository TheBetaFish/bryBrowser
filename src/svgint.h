/* SPDX-License-Identifier: 0BSD */
/* What the files that read SVG share */

#ifndef SVGINT_H
#define SVGINT_H

#include "css.h"

struct mark_bit {
	const char *name, *value;
	size_t name_n, value_n;
};

struct mark {
	const char *name;
	size_t name_n;
	struct mark_bit attr[48];
	int n;
	bool end, alone;
};

/* The next tag. What was before it is in text. */
bool svg_tag(const char **p, const char *end, struct mark *t,
    struct span *text);
struct span svg_get(const struct mark *t, const char *name);
bool svg_is(const struct mark *t, const char *name);
int svg_numbers(struct span s, float *v, int n);

/* ---- <filter> (effect.c) ---- */

struct effect;

/* Read what's after the tag t, up to its end. */
struct effect *effect_read(const struct mark *t, const char *p,
    const char *end);
/* Change these premultiplied pixels. m leads from the element's own units to
 * pixels; box is the element, x y w h in its own units. */
void effect_run(const struct effect *e, uint32_t *px, int w, int h,
    const float *m, const float *box, uint32_t color);
/* How far it reaches out of a box of this size */
float effect_space(const struct effect *e, float w, float h);
void effect_free(struct effect *e);

void hue_matrix(float degrees, float m[9]);

#endif
