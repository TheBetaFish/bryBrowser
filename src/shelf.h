/* SPDX-License-Identifier: 0BSD */
/* Style sheets, scripts, fonts and pictures that sites said may be used again,
 * from one start of the browser to the next. Only what came encrypted, and
 * apart for each site that asks. The network's threads use this. */
#ifndef SHELF_H
#define SHELF_H

#include "net.h"

struct shelved;

/* What's under this name, or NULL. Fresh: it can be used without asking. */
struct shelved *shelf_get(const char *key, bool *fresh);
void shelf_free(struct shelved *s);
/* Lines for a request, so that the server only says if it has changed */
void shelf_ask(const struct shelved *s, struct buf *ask);
/* It hasn't, or nobody had to ask: what the request wanted is there. */
void shelf_use(struct shelved *s, struct request *r);
/* What came, as a file. False if it shouldn't be kept. */
bool shelf_pack(const struct request *r, struct buf *b);
void shelf_put(const char *key, const struct buf *b, unsigned turn);
/* It goes up when something is forgotten: what was asked for before that isn't
 * put there any more. */
unsigned shelf_turn(void);
/* Of one site, or all of it with NULL */
void shelf_forget(const char *site);

#endif
