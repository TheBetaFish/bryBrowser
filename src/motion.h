/* SPDX-License-Identifier: 0BSD */
/* Transitions and animations */
#ifndef MOTION_H
#define MOTION_H

#include "css.h"

struct ctx;

/* Something that scripts can hear of */
struct moved {
	struct node *node;
	const char *type;		/* like "animationend" */
	const char *name;		/* the property or the animation */
	float after;			/* ms */
	int id;				/* of one that a script made, or 0 */
};

struct page;
/* Animations that go along with scrolling: how far it is from 0 to 1, below 0
 * before that, or NAN if there's nothing to go along with */
typedef float (*share_fn)(struct page *p, const struct node *n,
    struct span line, struct span from, struct span to);
struct motions *motions_new(share_fn share);
bool motions_lines(const struct motions *all);	/* there are such ones */
/* Nothing begins to move now. */
void motions_calm(struct motions *all, bool calm);
void motions_free(struct motions *m);
bool motions_any(const struct motions *m);

/* For css_style: now they begin to get their styles, and one has its new one.
 * Gives the one to use. What it had before can be NULL. */
void motion_begin(struct motions *m, struct sheet *const *sheets, int n);
struct style *motion_style(struct motions *m, struct ctx *c, struct node *n,
    char pseudo, const struct style *was);

/* What's different: nothing, only how it looks, where things are, or all of
 * the styles have to be made again */
/* MOVES_LIGHT: the same things are drawn in other colors, and the groups of
 * motions_light() elements are different. */
enum moves { MOVES_NOTHING, MOVES_LIGHT, MOVES_LOOK, MOVES_PLACE, MOVES_STYLE };
int motions_light(const struct motions *all, const struct light **styles);
/* Of which elements MOVES_PLACE was. They still are
 * placed in the same way. */
int motions_placed(const struct motions *all, struct node *const **nodes);
enum moves motions_tick(struct motions *m, int64_t now,
    const struct surround *around, struct arena *stays,
    void (*colored)(struct page *p, struct node *svg), struct page *p);
void motions_time(struct motions *m, int64_t now);
/* When it's the time for that again, or 0 */
int64_t motions_when(const struct motions *m, int64_t now);
/* The next thing that happened. False if there's none */
bool motions_next(struct motions *m, struct moved *e);
bool motions_said(const struct motions *m);	/* there's something */
void motions_gone(struct motions *m, struct node *n);

/* A script's: the frames are the inside of @keyframes, the way is like a value
 * of "animation" without a name. */
int motion_add(struct motions *m, struct node *n, const char *frames,
    const char *way);
/* what: 'p' play, 's' stop for a while, 'e' go to the end, 'c' cancel, 't' go
 * to that time, 'r' at that speed; or 'g', which only asks. Gives the time, or
 * -1 if it's gone. */
float motion_do(struct motions *m, int id, char what, float value);

#endif
