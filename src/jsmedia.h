/* SPDX-License-Identifier: 0BSD */
/* <video> and <audio>: what connects scripts, the page and player.h. What
 * they do is mostly in web.js; this has a player for each element. */
#ifndef JSMEDIA_H
#define JSMEDIA_H

#include "jsdom.h"
#include "paint.h"

void media_install(struct world *w, struct js_obj *to);
void media_free(struct world *w);		/* all of them */
/* Before the lock: a pipe, whose end has something when there's news */
int media_ready(void);
void media_heard(void);				/* empty it */
/* Bring them up to date. When to do that again, or 0 */
int64_t media_work(struct world *w);
bool media_plays(const struct world *w);	/* something's running */
void media_sound(int file);			/* TO_SOUND came */

/* The things to press at the bottom, or all of an <audio> */
void media_bar(struct image *im, const struct node *n, const struct style *st,
    float x, float y, float w, float h, float zoom, float opacity);
bool media_keys(const struct node *n);	/* it wants the keyboard */
bool media_foreign(const struct node *n);
uint64_t media_key(const struct node *n);	/* what the bar looks like */

#endif
