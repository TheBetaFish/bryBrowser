/* SPDX-License-Identifier: 0BSD */
/* Where everything on a page goes */
#ifndef LAYOUT_H
#define LAYOUT_H

#include "css.h"

enum box_kind {
	BOX_BLOCK,		/* with blocks or with lines in it */
	BOX_INLINE,		/* a part of lines, like <b> */
	BOX_TEXT,
	BOX_BREAK,		/* <br> */
	BOX_THING,		/* a picture or a field: nothing's in it */
	BOX_FLEX, BOX_GRID,
	BOX_TABLE, BOX_GROUP, BOX_ROW, BOX_CELL,
};

/* A piece of a line. Positions are from the block that the line is in. */
enum piece_kind { PIECE_TEXT, PIECE_AREA, PIECE_BOX,
	PIECE_BREAK };			/* the end of a line, for a cursor */
struct piece {
	enum piece_kind kind;
	struct box *box;
	int start, len;		/* of its text */
	float x, y, w, h;	/* y and h are the line's, for text */
	float base;		/* what the letters stand on */
	bool first, last;	/* of the pieces of an area */
	bool dots;		/* cut off, and ends in "..." */
};

/* column-rule: lines between columns, for each part of a box that has some */
struct rules {
	struct rules *next;
	float x, step, y, h;	/* the first one; from the inside of the box */
	int n;
};

struct box {
	enum box_kind kind;
	bool in_line;		/* it's in a line of the box around it */
	bool lines;		/* what's in it goes in lines */
	bool made_up;		/* no element stands for it */
	bool styled;		/* made up, but from :before or :after */
	bool own_flow;		/* floats don't get in or out */
	bool marked;		/* a list item, with a bullet or number */
	bool out;		/* a float, or placed by itself */
	bool on_top;		/* over all of the page */
	bool odd;		/* something counts in it, or is in it and shown
				 * elsewhere */
	bool waits;		/* it's to be placed by itself */
	bool lates;		/* there are such ones in it, */
	bool leaks;		/* which are placed in what's outside of it */
	const struct style *style;
	struct node *node;
	struct box *parent, *first, *last, *next;
	struct fits *fits;	/* see fits_same(); or NULL */
	bool was_in_line, was_own_flow;	/* before the one around it saw it */
	uint8_t made_in;	/* the kind of that one */
	struct box *from;	/* whose top left x and y are measured from */
	float x, y, w, h;	/* with border and padding, but no margin */
	struct box *late_from;	/* for one that's placed by itself: where it */
	float late_x, late_y;	/* would have been, or NULL */
	float margin[4], border[4], padding[4];
	float least, most;	/* how narrow or wide it wants to be, or -1 */
	float in_least, in_most;	/* the same for what's in it */
	float base;		/* of its last line, from the top; or -1 */
	float base_first;
	float below;		/* the margin that sticks out at the bottom */
	float stuck_x, stuck_y;	/* position: sticky, for now */
	float full_w, full_h;	/* of what's in it, if it scrolls */
	float flow_h;		/* with the last margin */
	const char *text;
	int text_len;
	struct piece *pieces;
	int npieces;
	int number;		/* of a list item */
	int span_x, span_y;	/* of a cell */
	int column, row;	/* where a cell or a grid's item begins */
	struct rules *rules;	/* between columns, or NULL */
	/* For a grid in another one that has the same columns or rows: how
	 * large those are, or NULL; how many; and what its own would be */
	const float *lent[2];
	int nlent[2];
	float *own_rows;
	float *tracks[2];	/* a grid's: how large they came to be */
	int ntracks[2], tracks_room[2];
	bool tied;		/* fixed, but next to something that scrolls */
	float want_h;		/* the height it was told to have, or -1 */
	bool done;
	bool mixes;		/* something in it mixes with what's below */
};

/* Things to draw, in order. Positions are on the page, or in the window for
 * fixed ones. */
enum item_kind { ITEM_BOX, ITEM_AREA, ITEM_TEXT, ITEM_THING, ITEM_MARK,
	ITEM_BREAK,
	/* What's in between is drawn on its own first, and then turned... */
	ITEM_OPEN, ITEM_SHUT,
	ITEM_BAR };		/* the scroll bars of a box */
struct item {
	enum item_kind kind;
	bool fixed;
	bool stays;		/* fixed, or it sticks to the window now */
	struct box *box;
	const struct piece *piece;
	float x, y, w, h;
	float clip[4];		/* left, top, right, bottom */
	float opacity;
	int text_order;		/* for selecting: among all texts */
	int group;		/* + 1, that it's in, or 0; of an ITEM_OPEN and
				 * an ITEM_SHUT their own */
	int round;		/* + 1, of what cuts it off, or 0 */
};

/* A box with round corners that cuts off what's in it */
struct rounded {
	const struct box *box;
	int outer;		/* + 1, or 0: another one around it */
	bool fixed;
	float x, y;
};

struct bundle {
	struct box *box;
	int outer;		/* + 1, or 0 */
	bool fixed, flat;	/* flat: there's nothing to see of it */
	bool stays;		/* as in struct item */
	double m[9], back[9];	/* from inside to outside, and back */
	float corner[4][3];	/* outside, with how near they are */
	int space;		/* + 1: the group it shares its depth with */
	int end;		/* its ITEM_SHUT, as soon as there's far */
	float clip[4];		/* outside */
	float x, y, w, h;	/* the box, inside */
	float opacity, own;	/* own: the part of it that's the box's */
	uint8_t mix;		/* with what's below, from blend.h */
	int item;		/* its ITEM_OPEN */
	bool deep;		/* there's more to how it's turned */
	bool apart;		/* what's in it only mixes with the rest that's
				 * in it */
};

/* Where a few items in a row are drawn. Most of a long page isn't seen, and so
 * there's no need to look at each of them. */
enum { FAR_ITEMS = 16 };

struct far {
	bool plain;		/* none of them stays or is in a group */
	bool round;		/* something round cuts off one of them */
	float r[4];		/* on the page, with some space around it */
};

/* Parts where the wheel isn't for the page, or a script decides that */
enum { KEEPS = 64 };
struct wheeled {
	float r[4];
	int group;
	bool stays;
};

struct layout {
	struct arena arena;
	struct box *root;
	struct item *items;
	int nitems, room;
	struct bundle *groups;
	struct rounded *rounds;
	int nrounds, rounds_room;
	struct far *far;	/* paint_far() makes them */
	int nfar, far_room;	/* nfar: -1 if they aren't made */
	int layers;		/* paint_layers(), or -1 */
	struct wheeled keep[KEEPS];
	bool sorted;		/* groups aren't in their order */
	int nkeep;		/* more than KEEPS: all of it */
	int nkept;		/* with those of page_keeps(), or -1 */
	float x, y;		/* how far the page is scrolled */
	float tied_x, tied_y;	/* the same when it was laid out */
	bool anchors;		/* something goes by where another thing is */
	size_t size;		/* of the arena when all of it was new */
	bool sticks;		/* something moves along with that */
	bool stale;		/* the items aren't made yet: page_items() */
	int ngroups, groups_room;
	float w, h;		/* of the whole page */
	int texts;
	uint32_t canvas;	/* the color behind everything */
	const struct box *canvas_box;
};

/* The size that a picture or a field has by itself. False if it has none. */
typedef bool (*size_fn)(struct node *n, const struct style *st, float *w,
    float *h, float *ratio);

/* The styles have to be there. The window is what fixed things are placed in.
 * What's drawn of it isn't there before layout_items(). */
bool layout_bar(const struct box *b, bool aside, float *r);
struct layout *layout_make(struct doc *d, float window_w, float window_h,
    float zoom, size_fn size, float scroll_x, float scroll_y);
/* The same for a page whose layout is there already, in the same window: all
 * that's in an element stays as it is, unless something in there has changed
 * since then. False if all of it has to be made anew: then this one is of no
 * use any more. */
bool layout_again(struct layout *l, struct doc *d, float window_w,
    float window_h, float zoom, size_fn size, float scroll_x, float scroll_y);
/* Something's different about n, or it's in there, or gone from there. */
void layout_changed(struct node *n);
/* It's somewhere else in the shown tree now, or what's in it is. */
void layout_forget(struct node *n);
/* Collect the items again, after something was scrolled. */
void layout_items(struct layout *l, float window_w, float window_h);
/* The groups of these are different, and for the rest only colors are new.
 * False if the items have to be collected again. */
bool layout_light(struct layout *l, const struct light *which, int n);
/* Where an element is on the page. False if it isn't shown */
/* iv, d, 12 and so on: up to 40 bytes */
void number_text(enum word type, int v, char *out, size_t room);
bool layout_room(const struct node *n, float *w, float *h);	/* inside */
bool layout_where(const struct node *n, float *x, float *y);
/* The same, but scrolled along with what it's in. Fixed: it's in the window */
bool layout_seen(const struct node *n, float *x, float *y, bool *fixed);
/* With all the turning: the smallest upright box around it, as x, y, w, h */
bool layout_rect(const struct node *n, float *r, bool *fixed);
/* Where a point of the page is in what a group shows. False if it's cut off */
bool layout_into(const struct layout *l, int group, float x, float y,
    float scroll_x, float scroll_y, float *to_x, float *to_y);
/* m is { a, b, c, d, e, f } like in CSS, and three more that say how far away it
 * is. False if it's behind the one who looks. */
bool matrix_at(const double *m, float x, float y, float *to_x, float *to_y);
/* Make r = { left, top, right, bottom } large enough for where that goes */
void matrix_rect(const double *m, float x0, float y0, float x1, float y1,
    float *r);
/* How much larger it gets around there, at most */
float matrix_grows(const double *m, float x, float y);
void layout_free(struct layout *l);
/* For each byte of a text as it's shown, and its end: which one of the
 * document it's from. free() it; NULL if that has changed meanwhile */
int *text_map(const struct box *b);
/* Items for all elements, not only for those that there's something to see of */
extern bool layout_all;

#endif
