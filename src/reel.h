/* SPDX-License-Identifier: 0BSD */
/* A page's picture that's higher than the window. The window scrolls that by
 * itself, for each picture on the screen, and the page only hears where it is:
 * then it doesn't matter how long that takes to do anything. */
#ifndef REEL_H
#define REEL_H

#include "spring.h"
#include "wire.h"

struct tab;

struct reeling {
	bool on;		/* that's what the page's last picture is */
	int y0, y1, rows;	/* rows of the page that are there; and how
				 * many it has room for: row y is at y % rows */
	int over;		/* which one has what's on top */
	int where[REEL_PARTS][4], nwhere;	/* where there's some */
	struct {
		int at[4];	/* on the page, or in the window if it stays */
		bool stays;
	} keep[REEL_KEEPS];	/* the wheel is for the page there */
	int nkeep;		/* or -1: everywhere */
	int doc;
	double own;		/* how far the page went by itself */

	int shown;		/* the row that's at the top of the window */
	int told;		/* what the page knows of that */
	struct spring s;
	double to;
	bool goes;		/* it isn't there yet */
	bool fine;		/* by fingers, and not by a wheel with steps */
	bool flies;		/* they let go of it */
	double then, beat;	/* the last picture, and the time between two */
	double fine_at, speed;
};

void reel_hear(struct tab *t, struct reader *r);
/* The page sent another kind of picture, or is another one. */
void reel_end(struct tab *t);
/* For the next picture: true if the page is somewhere else now */
bool reel_step(struct tab *t);
uint32_t reel_pixel(const struct tab *t, int x, int y);
/* Draw a part of the window, of which px is the corner. */
void reel_draw(const struct tab *t, uint32_t *px, int stride, int x0, int y0,
    int x1, int y1);
/* False if the wheel isn't for the window there */
bool reel_wheel(struct tab *t, int x, int y, float wheel);
void reel_by(struct tab *t, double by);
void reel_to(struct tab *t, double y);	/* at once */
float reel_y(const struct tab *t);	/* where the page is scrolled to */

#endif
