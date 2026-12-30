/* SPDX-License-Identifier: 0BSD */
/* What a page knows of others: its frames and workers, what it's inside of,
 * and its connections. The others have processes of their own: all of this
 * goes through the window. */
#ifndef INNER_H
#define INNER_H

#include "page.h"
#include "wire.h"

struct inner {
	struct inner *next;
	int id;
	struct node *node;		/* the <iframe>, or NULL for a worker */
	char *text;			/* what a script wrote as its page */
	bool wanted;			/* it has to be told to the window */
	bool there;			/* the window knows it */
	bool loaded, lazy;
	bool fire;			/* scripts have to hear that it's
					 * loaded */
};

/* It's in the page now, or has another address. */
void inner_node(struct page *p, struct node *n);
void inner_gone(struct page *p, struct node *n);
struct inner *inner_of(const struct page *p, const struct node *n);
struct inner *inner_named(const struct page *p, const char *name);
/* Have it there, even if there's nothing in it yet. */
void inner_need(struct page *p, struct inner *in);
bool inner_busy(const struct page *p);
void inner_stop(struct page *p);
/* Ask for those that are due. True if there were some */
bool inner_work(struct page *p, bool now);
void inner_free(struct page *p);
/* What the window says of all this. False if it's something else. */
bool inner_hear(struct page *p, int what, struct reader *r);

struct js_obj;
struct world;
void inner_install(struct world *w, struct js_obj *to);

#endif
