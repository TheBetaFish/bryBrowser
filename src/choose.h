/* SPDX-License-Identifier: 0BSD */
/* What's selected in a page, and where the cursor stands in what can be
 * edited. That's a place in the document, so it stays when the page is laid
 * out again, and it moves along when things are put in or taken out. */
#ifndef CHOOSE_H
#define CHOOSE_H

#include "jsdom.h"

/* The part of the page that's edited with this in it, or NULL */
struct node *edit_host(struct node *n);
/* Where a cursor there is: x, y, 0 and its height; on the page, or in the
 * window. In: what's around it that cuts it off. False if it isn't shown */
bool choose_where(struct page *p, struct where m, float *r, bool *fixed,
    const struct item **in);
/* The place that's nearest to a point of the window, in this or anywhere */
bool choose_at(struct page *p, float x, float y, struct node *in,
    struct where *m);
void choose(struct page *p, struct where a, struct where b);
void choose_none(struct page *p);
/* From the document to what's drawn, and back */
void choose_spots(struct page *p);
void choose_nodes(struct page *p);
/* Before a node is taken out, and after it was put in. And when a text becomes
 * another one */
void choose_out(struct page *p, const struct node *n);
void choose_in(struct page *p, const struct node *n);
void choose_text(struct page *p, const struct node *n, const char *text,
    size_t len);
/* What scripts can do with it */
void choose_install(struct world *w, struct js_obj *to);

#endif
