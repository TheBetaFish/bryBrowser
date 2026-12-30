/* SPDX-License-Identifier: 0BSD */
/* What sites keep in IndexedDB. The window only knows names and values, as
 * bytes, in the order of the names; what they are is up to web.js. It also
 * sees to it that those who write are alone with what they write, and that all
 * of it is written or nothing. */
#ifndef VAULT_H
#define VAULT_H

#include "tab.h"

/* For FROM_KEEP: a number for the answer, a lock's number, a, b, and a list */
enum {
	KEEP_LOCK,		/* a: 1 to write, 2 only if it's free now, or
				 * else it's answered with 2; b: for who's in the way; what's
				 * locked. Answered once it is; the lock has the
				 * answer's number */
	KEEP_GET,		/* a: KEEP_...; b: how many; from, to. Answered
				 * with names and values; 1 if there's more */
	KEEP_FETCH,		/* names: answered with the values, or NULL */
	KEEP_COUNT,		/* from, to */
	KEEP_PUT,		/* name, value or NULL... No answer: it's in
				 * that of the end if there was no room */
	KEEP_CLEAR,		/* from, to: no answer */
	KEEP_END,		/* a: it was fine, or else nothing of it counts;
				 * answered with 1 if it couldn't be kept */
};
enum { KEEP_BACK = 1, KEEP_NAMES = 2 };
/* For TO_KEPT */
enum { KEPT_ANSWER, KEPT_WANTED };

void vault_hear(struct tab *t, struct reader *r);
void vault_leave(struct tab *t);		/* its page is gone */
/* As in recall.h */
void vault_hosts(void (*f)(const char *host, void *with), void *with);
void vault_forget(const char *host);
void vault_load(void);

#endif
