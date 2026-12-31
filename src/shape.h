/* SPDX-License-Identifier: 0BSD */
/* Shapes made of lines and curves, filled with smooth edges */
#ifndef SHAPE_H
#define SHAPE_H

#include "base.h"

struct image {			/* the same as BDE's */
	uint32_t *px;
	int w, h, stride;
};

/* The nearest whole pixel. What's half way goes to the right, and so does what
 * would be there if the numbers were exact: so it's the same if everything is
 * moved by some pixels, as when only a part of the page is drawn. */
#define HALF 0.50390625f
#define whole(v) floorf((v) + HALF)

struct corner {
	float x, y;
	bool up;		/* the pen is up: a new part begins here */
};

struct shape {
	struct corner *p;
	int n, room;
	float x, y, sx, sy;	/* where the pen is, and where it came down */
};

struct fill {
	uint32_t color;			/* not premultiplied */
	const uint32_t *steps;		/* 256 premultiplied, for gradients */
	bool radial;
	float ax, ay, a0;		/* how far x, y is from 0 to 1 */
	float bx, by, b0;		/* for radial: the other direction */
};

void shape_move(struct shape *s, float x, float y);
void shape_line(struct shape *s, float x, float y);
void shape_cubic(struct shape *s, float x1, float y1, float x2, float y2,
    float x, float y);
void shape_quad(struct shape *s, float x1, float y1, float x, float y);
void shape_arc(struct shape *s, float rx, float ry, float turn, bool large,
    bool sweep, float x, float y);
void shape_close(struct shape *s);
/* The d of an SVG path */
void shape_path(struct shape *s, const char *d, size_t n);
void shape_free(struct shape *s);
/* m is a, b, c, d, e, f as in SVG. */
void shape_turn(struct shape *s, const float *m);
void shape_stroke(const struct shape *s, struct shape *out, float width,
    bool round_caps, bool square_caps, bool round_joins);
/* Only parts of the lines: so long, a gap so long, and so on, from "at" on */
void shape_dash(const struct shape *s, const float *dash, int n, float at,
    struct shape *out);
float shape_length(const struct shape *s);
void shape_fill(struct image *im, const struct shape *s, bool evenodd,
    const struct fill *f, float opacity);

#endif
