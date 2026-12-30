/* SPDX-License-Identifier: 0BSD */
/* Getting things from the network, in threads of its own. */
#ifndef NET_H
#define NET_H

#define NET_AGENT "Mozilla/5.0 (bryairBSD; amd64) bryBrowser/" VERSION
/* For sites that turn away what they don't know: see compat_for(). It's the
 * version that Mozilla looks after the longest. */
#define NET_COMPAT "Mozilla/5.0 (X11; Linux x86_64; rv:153.0) " \
	"Gecko/20100101 Firefox/153.0"

#include "base.h"

struct picture;

struct request {
	/* What's wanted */
	char *url;
	char *referrer;		/* the page that wants it, or NULL */
	char *body;		/* for a POST, or NULL */
	size_t body_len;
	char *body_type;
	bool picture;		/* that's what it should be */
	bool fresh;		/* not one that was there before */
	/* For fetch() */
	char *method;		/* or NULL: GET, or POST with a body */
	char *headers;		/* whole lines, or NULL */
	bool blind;		/* neither send nor take cookies; from a page:
				 * it knows that it won't see what comes */
	enum { CRED_NONE, CRED_SAME, CRED_ALL } cred;	/* from a page */
	char *top;		/* for what's in another page: the address of
				 * the outermost one, or NULL */
	char *within;		/* and if that's another site, which one: it has
				 * cookies of its own there */
	bool inside;		/* it's for a frame: heads are wanted */
	bool live;		/* the connection stays: through a proxy, too */
	bool flow;		/* it's wanted as it comes: see part */
	void *who;		/* for the one who asked */
	int what;
	int id;
	int64_t since;
	/* What came of it */
	char *final;		/* the address after redirects */
	int status;		/* 200 and so on; 0 if there was no answer */
	char *type;		/* in lower case, like "text/html" */
	char *charset;		/* or NULL */
	char *name;		/* it's a file to save, by this name */
	bool save;
	char *refresh;		/* the header, or NULL */
	char *heads;		/* the answer's headers, if method was given */
	struct buf data;
	struct picture *pic;
	char *error;		/* for the user, or NULL */
	bool secure;
	bool cors;		/* for scripts: it's from another site */
	long keeps;		/* seconds that it's good for */
	bool aged;		/* that was said */
	/* Not the request itself, but a piece of what came for it: the first one
	 * has all of the above, and others only data. What came last is in the
	 * request then. */
	bool part;
	/* What the one who asked didn't use yet. If it's too much, the rest
	 * has to wait. */
	_Atomic size_t ahead;
	/* For the network's threads */
	struct flow *now;
	_Atomic bool stop;
	struct request *next;
};

void net_start(void);
/* The request belongs to the network until net_done gives it back. Fill in what
 * is wanted, with memory from xmalloc. */
void net_ask(struct request *r);
int net_fd(void);			/* can be read when one is done */
struct request *net_done(void);		/* or NULL */
void net_stop(struct request *r);	/* still comes back, but sooner */
void net_free(struct request *r);
void net_forget(void);			/* what was kept to use it again */
/* data:..., which needs no network */
void net_data(struct request *r);

#endif
