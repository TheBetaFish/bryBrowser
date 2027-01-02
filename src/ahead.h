/* SPDX-License-Identifier: 0BSD */
/* What a page will need, told from its text while that's still on its way */
#ifndef AHEAD_H
#define AHEAD_H

#include "base.h"

struct ahead {
	size_t at;		/* all before it was looked at */
	const char *until;	/* in here, only this tag ends it; or NULL */
	bool strange;		/* it isn't in a charset like ASCII */
	int found;
};

/* Look at more of it: text is all that has come, from the beginning. For each
 * file a line is added to out: the address as it's written there, after a '=',
 * after a '-' if it's only a server that will be needed, or after a '<' for
 * what <base> says that others start from. */
void ahead_look(struct ahead *a, const char *text, size_t n, struct buf *out);

#endif
