/* SPDX-License-Identifier: 0BSD */
/* Cookies, from RFC 6265 and what's to follow it. Any thread may use this. */
#ifndef COOKIES_H
#define COOKIES_H

#include "wire.h"

/* What a server or a script says that should be kept */
/* Within: the site that has this one in a frame, or NULL. What's kept there is
 * apart from the rest, so that nobody can be followed from site to site. */
void cookie_set(const struct url *u, const char *line, bool script,
    const char *within);
/* The Cookie: line for a request, if there are any. Cross: another site asked
 * for it; post: and it isn't just following a link. */
void cookies_add(struct buf *ask, const struct url *u, bool cross, bool post,
    const char *within);
/* The cookies that scripts can see, as "a=1; b=2" */
char *cookies_seen(const char *url, const char *within);

/* The part of a host that one owner has, roughly */
const char *site_of(const char *host);
bool site_same(const char *url, const char *other);

/* For a file; those that end with the browser only if all is true. */
void cookies_save(struct buf *b, bool all);
void cookies_load(struct reader *r);
unsigned cookies_turn(void);		/* goes up when there are others */
/* The host and all that belongs to its site, or NULL for every site */
void cookies_forget(const char *host);
/* Call it for each host that has some. */
void cookies_hosts(void (*one)(const char *host, void *with), void *with);

#endif
