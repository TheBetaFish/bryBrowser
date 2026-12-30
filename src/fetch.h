/* SPDX-License-Identifier: 0BSD */
/* What pages want from the network. A page's process can't be trusted to keep
 * to the rules, so this is done outside of it: which addresses it may ask for,
 * what's sent along, and what it gets to see of the answer. */
#ifndef FETCH_H
#define FETCH_H

#include "net.h"
#include "wire.h"

struct fetch;

/* What a page at this address says in FROM_WANT or FROM_FETCH, as a request for
 * net_ask(). NULL if it can't have that; then why says so. For the latter,
 * there's a fetch, too. */
struct request *fetch_file(const char *page, struct reader *m, int *id,
    char **why);
struct request *fetch_begin(const char *page, struct reader *m, int *id,
    struct fetch **f, char **why);
/* The answer came. If it was only whether that's allowed, this gives the real
 * request, and it goes on. Otherwise NULL: what's left in r is for the page. */
struct request *fetch_came(struct fetch *f, struct request *r);
void fetch_free(struct fetch *f);
/* The same for a style sheet, a script or a picture */
void fetch_check(const char *page, struct request *r);

#endif
