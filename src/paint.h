/* SPDX-License-Identifier: 0BSD */
/* Pages as pixels */
#ifndef PAINT_H
#define PAINT_H

#include "layout.h"
#include "shape.h"

/* A place in the text of a page: which text it's in, and the byte */
struct spot {
	int text, at;
};

struct range {			/* from a up to b */
	struct spot a, b;
	uint32_t color;
	bool chosen;		/* it's the selection */
};

/* Frames are drawn by others, below the page: it has holes there. */
struct place {
	struct node *node;
	int x, y, w, h;
	int cut[4];		/* the part of it that's seen */
	uint32_t back;		/* the color behind it */
	float zoom;		/* how much larger it's drawn than it is */
};
struct places {
	struct place p[64];
	int n;
	/* Is there something? Or it's as empty as it looks. */
	bool (*there)(const struct node *n);
};

struct seen;
struct image;
struct effect;

/* The window can scroll a page by itself, without waiting for it. For that what
 * stays where it is in the window is drawn on a picture of its own, which is
 * see-through elsewhere, and goes on top of the rest. */
enum layer { LAYER_ALL, LAYER_PAGE, LAYER_TOP };

/* A part of the page that's as wide as the window, but can be much higher. Row
 * y of the page is the row y % rows of the picture, so that nothing in there
 * has to move when the page is scrolled. */
struct reel {
	uint32_t *px;
	int w, rows;
	int y0, y1;		/* what's in it */
	unsigned stamp;		/* from seen.c: which picture that was */
};

struct sight {
	struct layout *l;
	struct doc *d;
	float x, y;		/* how far it's scrolled */
	float fixed_x, fixed_y;	/* the same for what's fixed: 0 but for parts */
	float still_x, still_y;	/* the window's corner, in the picture */
	bool lost;		/* no one knows where that is */
	const struct range *range;	/* what's selected or was found */
	int nranges;
	struct node *focus;
	bool cursor;		/* it's there, not in between two blinks */
	float caret[4];		/* where it is in what's edited, if it's wide */
	float caret_cut[4];
	uint32_t caret_color;
	bool dark;
	uint32_t accent;
	float zoom;
	int64_t now;
	struct picture *(*picture)(const char *url);
	/* A <filter> of the page, and a number that changes when one does */
	const struct effect *(*effect)(struct span url);
	uint32_t effects;
	int64_t next;		/* out: when a picture moves again, or 0 */
	struct sheet_of_paper *papers;	/* parts that are drawn already */
	struct places *places;	/* out, or NULL: no holes */
	struct holes *holes;	/* those of the part that's drawn now */
	bool clear;		/* without white below it */
	enum layer layer;
	/* For LAYER_TOP: what can be seen through frosted glass. Its first row
	 * is row below_y of that. */
	const struct reel *below;
	int below_y;
	unsigned below_id;	/* another one when that has changed */
	float view_w, view_h;	/* of all, if this is only a part; or 0 */
	struct seen *seen;	/* what to keep from one time to the next, or
				 * NULL */
	bool bare;		/* no backgrounds, and dark letters: for paper */
};

void paint(struct image *im, struct sight *s);
/* What's at a point of the window, or NULL */
struct box *paint_bar(const struct sight *s, float x, float y, bool *aside);
/* None of the items from i to i + FAR_ITEMS is in r, which is a part of the
 * page, and none of them is fixed or begins or ends a group. */
bool paint_far(struct layout *l, int i, const float *r);
/* Can it be drawn in layers, and look the same? */
bool paint_layers(struct layout *l);
/* Where the glass is that this one begins, in the window, or false */
bool paint_glass(const struct layout *l, int item, float *r);
struct item *paint_at(const struct sight *s, float x, float y);
/* The place in the text that's nearest to a point */
bool paint_spot(const struct sight *s, float x, float y, struct spot *spot);
/* The text part of a field, on the page */
void paint_inner(const struct item *t, float *x, float *y, float *w, float *h);
/* ---- For seen.c ---- */
/* How much space some items need: left, top, right, bottom are made wider. */
void paint_space(const struct layout *l, int from, int to, float *r);
int paint_shut(const struct layout *l, int item);	/* its group's end */
/* The corners that something with round ones cuts off, as left, top, right and
 * bottom. x and y are where the page's corner is in the picture. Returns how
 * many there are: up to 4, or 1 with all of it */
int paint_corners(const struct rounded *o, float x, float y, int at[4][4]);
float paint_reach(const struct shadows *s);	/* how far out they go */
float paint_filter_space(const struct style *st);
bool paint_moved(const struct bundle *g, float ox, float oy, float *x,
    float *y);
bool paint_still(const struct style *st);
/* What's selected, as text */
void paint_text(const struct layout *l, struct spot a, struct spot b,
    struct buf *out);
struct item *item_of_text(const struct layout *l, int text);

#endif
