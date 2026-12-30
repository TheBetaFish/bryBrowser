/* SPDX-License-Identifier: 0BSD */
/* Which of the fonts that a page brings along its text is drawn with */
#ifndef LETTERS_H
#define LETTERS_H

#include "css.h"
#include "typeface.h"

/* All that the page has. Styles point into it, so it stays with them. */
struct typecase;
struct face;			/* one @font-face */
struct faces;			/* what one style's text uses, best first */

struct typecase *typecase_new(void);
void typecase_free(struct typecase *t);
/* This one counts from now on; NULL is none. */
void typecase_use(struct typecase *t);
int typecase_turn(void);	/* another one when the rules are others */
void typecase_rules(struct typecase *t, struct sheet *const *sheets, int n,
    const struct surround *around);

/* NULL if the page brings none of these. */
const struct faces *faces_for(const char *family, int weight, bool italic);

struct glyph_of {
	const struct typeface *font;
	int glyph;
	bool bold, slant;	/* it has to be made so */
};
/* False if it isn't there, or not yet */
bool faces_find(const struct faces *f, uint32_t ch, struct glyph_of *g);
/* The one that says how high lines are, or NULL */
const struct typeface *faces_first(const struct faces *f);

/* It's another number whenever a letter could look different. */
int letters_turn(void);

/* One that some text needs, and where it is. NULL if there are no more */
struct face *typecase_next(struct typecase *t, const char **url);
/* Who's going to have it: any address */
void face_wait(struct face *f, const void *who);
/* It came; with NULL, it's no good, so that the next address is tried. */
void typecase_came(struct typecase *t, const void *who,
    const struct typeface *font);
/* Some are still to come. */
bool typecase_busy(const struct typecase *t);

#endif
