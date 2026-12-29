/* SPDX-License-Identifier: 0BSD */
/* Getting things from the network, in threads of its own. */
#ifndef NET_H
#define NET_H

#define NET_AGENT "Mozilla/5.0 (bryairBSD; amd64) bryBrowser/" VERSION

#include "base.h"

struct picture;

struct request {
	/* What's wanted */
	char *url;
	char *referrer;
	char *body;		/* for a POST, or NULL */
	size_t body_len;
	char *body_type;
	bool picture;		/* decode it, too */
	/* For fetch() */
	char *method;		/* or NULL: GET, or POST with a body */
	char *headers;		/* whole lines, or NULL */
	bool blind;		/* neither send nor take cookies */
	void *who;		/* for the one who asked */
	int what;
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
	/* For the network's threads */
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
/* The cookies that scripts can see, as "a=1; b=2", and one that they set */
char *net_cookies(const char *url);
void net_cookie_set(const char *url, const char *line);

#endif
