/* SPDX-License-Identifier: 0BSD */
/* Getting things from the network, in threads of its own. */
#ifndef NET_H
#define NET_H

#define NET_AGENT "Mozilla/5.0 (bryairBSD; amd64) bryBrowser/" VERSION
/* For sites that turn away what they don't know: see compat_for(). It's the
 * version that Mozilla looks after the longest. */
#define NET_COMPAT "Mozilla/5.0 (X11; Linux x86_64; rv:162.0) " \
	"Gecko/20100101 Firefox/162.0"

#include "base.h"

struct picture;

/* Files to save come in pieces, for down_piece(). */
extern bool net_saves;
bool net_plays(const char *type);	/* a film or sound */

struct request {
	/* What's wanted */
	char *url;
	char *referrer;		/* the page that wants it, or NULL */
	char *body;		/* for a POST, or NULL */
	size_t body_len;
	char *body_type;
	bool picture;		/* that's what it should be */
	bool lasts;		/* it can be kept, in spite of its method */
	int64_t newer;		/* if it was there before, then only since this
				 * moment: the page was loaded again */
	/* For fetch() */
	char *method;		/* or NULL: GET, or POST with a body */
	char *headers;		/* whole lines, or NULL */
	bool blind;		/* neither send nor take cookies; from a page:
				 * it knows that it won't see what comes */
	enum { CRED_NONE, CRED_SAME, CRED_ALL } cred;	/* from a page */
	bool media;		/* a film or sound: it can be from any site, if
				 * it's that */
	char *top;		/* for what's in another page: the address of
				 * the outermost one, or NULL */
	char *within;		/* and if that's another site, which one: it has
				 * cookies of its own there */
	bool inside;		/* it's for a frame: heads are wanted */
	bool live;		/* the connection stays: through a proxy, too */
	bool flow;		/* it's wanted as it comes: see part */
	bool peeks;		/* what the page needs is told while it comes:
				 * see part, and ahead.h */
	bool early;		/* asked for before the page does */
	bool greets;		/* see net_greet() */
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
	int64_t size;		/* of a file to save, or -1 */
	char *refresh;		/* the header, or NULL */
	char *rules;		/* of a page: lines of headers that say what it
				 * may do, or NULL */
	char *heads;		/* the answer's headers, if method was given */
	struct buf data;
	struct picture *pic;
	char *error;		/* for the user, or NULL */
	bool secure;
	bool cors;		/* for scripts: it's from another site */
	int64_t keeps;		/* seconds that it's good for */
	bool aged, said;	/* that was said, and by whom */
	bool never;		/* don't keep it at all */
	char *etag, *changed;	/* to ask later if it's still the same */
	/* Not the request itself, but a piece of what came for it: the first one
	 * has all of the above, and others only data. What came last is in the
	 * request then. Or, for a page that's read ahead: lines about what it
	 * needs. */
	bool part;
	struct request *whole;	/* of a piece of a file to save */
	/* What the one who asked didn't use yet. If it's too much, the rest
	 * has to wait. */
	_Atomic size_t ahead;
	/* For the network's threads */
	struct flow *now;
	char *key;		/* what it's kept under, or NULL */
	unsigned turn;		/* see shelf_turn() */
	struct shelved *old;	/* it's there, but may have changed */
	_Atomic bool stop;
	struct request *next;
	struct request *joined;	/* others that want the same */
	struct request *mate;	/* the next one of those, or that's on its way */
};

void net_start(void);
/* The request belongs to the network until net_done gives it back. Fill in what
 * is wanted, with memory from xmalloc. */
void net_ask(struct request *r);
/* Something from this server will probably be wanted soon: make the connection,
 * but ask for nothing yet. */
void net_greet(const char *url);
int net_fd(void);			/* can be read when one is done */
struct request *net_done(void);		/* or NULL */
void net_stop(struct request *r);	/* still comes back, but sooner */
void net_free(struct request *r);
/* What was kept to use it again, for this host's site or with NULL for all */
void net_forget(const char *host);
/* data:..., which needs no network */
void net_data(struct request *r);

#endif
