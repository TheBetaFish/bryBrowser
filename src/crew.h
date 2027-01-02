/* SPDX-License-Identifier: 0BSD */
/* Work that can be done by several threads at once, as there are mostly several
 * processors. */
#ifndef CREW_H
#define CREW_H

#include <stdatomic.h>

enum { CREW_MOST = 4 };

/* How many processors there are. Before a page's process is locked up, as it
 * can't ask later. */
void crew_look(void);

struct crew;
/* They wait until there's something to do. NULL if there's only one processor:
 * that's fine for the others, too. */
struct crew *crew_new(void);
void crew_free(struct crew *c);
int crew_size(const struct crew *c);	/* with the one that asks */
/* Calls it for each from 0 to n - 1, in any order, and is back when all are
 * done. who: 0 to CREW_MOST - 1, never the same at the same time. */
void crew_do(struct crew *c, void (*f)(void *arg, int i, int who), void *arg,
    int n);

/* For those that need what the one before them has done: they say how far they
 * are, and wait for others to be as far as that. The one that's waited for has
 * to have a lower number. c can be NULL. */
void crew_tell(struct crew *c, _Atomic int *at, int far);
void crew_wait(struct crew *c, _Atomic int *at, int far);

#endif
