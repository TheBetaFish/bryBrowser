/* SPDX-License-Identifier: 0BSD */
/* What a site lets its own pages load and run: its Content-Security-Policy.
 * If somebody gets to write something into a page that wasn't meant to be
 * there, this keeps it from doing anything. */
#ifndef POLICY_H
#define POLICY_H

#include "base.h"

enum duty { DUTY_SCRIPT, DUTY_HANDLER, DUTY_EVAL, DUTY_WASM, DUTY_STYLE,
	DUTY_STYLE_ATTR, DUTY_PICTURE, DUTY_FONT, DUTY_MEDIA, DUTY_ASK,
	DUTY_FRAME, DUTY_WORKER, DUTY_FORM, DUTY_BASE, DUTY_COUNT };

struct policy;			/* one or more of them, or NULL */

/* Something that a page wants to do */
struct deed {
	enum duty what;
	const char *url;	/* or NULL: it's written in the page */
	const char *text;	/* then this is it, or NULL */
	size_t n;
	const char *nonce;	/* of the element, or NULL */
	bool brought;		/* a script did it, not the page itself */
};

/* It may not, or the site only wants to know of it. */
struct refusal {
	const char *rule;	/* "script-src-elem" */
	const char *blocked;	/* an address, or "inline" and the like */
	const char *policy;	/* all of it */
	bool only_told;
	bool sample;		/* it wants the start of the text, too */
};

/* What a server said, or a <meta>: then some of it doesn't count. */
void policy_add(struct policy **all, const char *text, size_t n, bool
    only_told, bool meta);
/* All that's in lines of headers: see rules in struct request */
void policy_read(struct policy **all, const char *heads);
void policy_free(struct policy *all);
/* As headers again, for a frame that has none of its own */
void policy_write(const struct policy *all, struct buf *b);
/* Is there one that the server sent? Then scripts can't read a nonce="". */
bool policy_sent(const struct policy *all);
/* Everything over http: should come over https: */
bool policy_lifts(const struct policy *all);
/* May it? self is the address of the page. Each policy that says no is told. */
bool policy_lets(const struct policy *all, const char *self,
    const struct deed *w, void (*no)(void *with, const struct refusal *r),
    void *with);

#endif
