/* SPDX-License-Identifier: 0BSD */
/* What the parts of the layout know of each other */
#ifndef LAYOUTINT_H
#define LAYOUTINT_H

#include "font.h"
#include "layout.h"

/* Floats that lines and blocks have to go around */
struct side {
	float x0, x1, y0, y1;		/* with the margins */
	bool left;
	const float *shape;		/* text goes around this: x, y, x, y..
					 * from x0, y0 on */
	int nshape;
	float around;			/* and this far from it */
};

struct flow {
	struct side *v;
	int n, room;
	float last;			/* no float begins above this one */
};

struct place {				/* where layout is at */
	struct arena *a;
	size_fn size;
	float window_w, window_h, zoom;
	bool tight;			/* as the page's kind wants it */
	bool tied;			/* one goes by where another is */
	struct box **late;		/* placed when all else is done */
	int nlate, late_room;
	struct box **anchor;		/* those with a name, in order */
	int nanchors;			/* -1 before anyone asked */
	struct box *root;
	float scroll_x, scroll_y;	/* of the page */
};

struct box *boxes_make(struct doc *d, struct arena *a, size_fn size);
/* Make only the one of n anew, and what's in it: it's placed by itself. False
 * if what's around it has to do with that; then all have to be made. */
bool boxes_again(struct doc *d, struct node *n, struct arena *a, size_fn size);

/* Lay out a box whose margins are known by the one around it. The width is
 * that of the space for it with its margins; the height is -1 if it isn't known.
 * With tell_w and tell_h of 0 or more the box has that size. Floats around it
 * are in flow, where it's at x, y. */
void box_layout(struct place *p, struct box *b, float space_w, float space_h,
    float tell_w, float tell_h, struct flow *flow, float x, float y);
/* How narrow and how wide it wants to be, with its margins */
void box_measure(struct place *p, struct box *b, float *least, float *most);
void box_inside(struct place *p, struct box *b, float *least, float *most);
/* Make it higher or lower, after it's done. */
void box_stretch(struct place *p, struct box *b, float h);
/* The margins, borders and padding, for a space of this width */
void box_edges(struct box *b, float space_w);
/* Where a box would be if it were the only one in this flexbox */
void flex_alone(const struct box *in, const struct box *b, float *x, float *y);
void box_late(struct place *p, struct box *b, struct box *from, float x,
    float y);
float box_extra_w(const struct box *b);	/* borders and padding */
float box_extra_h(const struct box *b);
/* A length for the whole box, or -1 if it says nothing */
float box_size_w(const struct box *b, struct len l, float space_w);
float box_size_h(const struct box *b, struct len l, float space_h);
float box_limit_w(struct place *p, struct box *b, float w, float space_w);
float box_limit_h(const struct box *b, float h, float space_h);

float blocks_layout(struct place *p, struct box *b, float w, float h,
    struct flow *flow, float x, float y);
bool columns_has(const struct box *b);
float columns_layout(struct place *p, struct box *b, float w, float h);
/* From what one column wants to what all of them do */
void columns_measure_in(const struct box *b, float *least, float *most);
float lines_layout(struct place *p, struct box *b, float w, struct flow *flow,
    float x, float y);
void lines_measure(struct place *p, struct box *b, float *least, float *most);
float flex_layout(struct place *p, struct box *b, float w, float h);
void flex_measure(struct place *p, struct box *b, float *least, float *most);
void flex_stretch(struct place *p, struct box *b);
float grid_layout(struct place *p, struct box *b, float w, float h);
void grid_measure(struct place *p, struct box *b, float *least, float *most);
float table_layout(struct place *p, struct box *b, float w);
void table_measure(struct place *p, struct box *b, float *least, float *most);

/* The space for a line at y that's this high, and wide enough if it can be */
void flow_space(const struct flow *f, float y, float h, float *x0, float *x1);
float flow_below(const struct flow *f, float y);	/* where the next one ends */
float flow_clear(const struct flow *f, enum word which, float y);
void flow_float(struct place *p, struct flow *f, struct box *b, float space_w,
    float space_h, float x0, float x1, float y, float *at_x, float *at_y);
float flow_end(const struct flow *f);

#endif
