/* SPDX-License-Identifier: 0BSD */
/* Connections that stay open and carry messages both ways: WebSocket, from
 * RFC 6455. Each one has a thread of its own. */
#ifndef SOCK_H
#define SOCK_H

#include "base.h"

struct sock;

struct sock_wish {
	const char *url;		/* ws:... or wss:... */
	const char *origin;		/* the page's */
	const char *kinds;		/* "a, b", or "" */
	const char *agent;
	const char *within;		/* as in struct request */
	bool blind;			/* no cookies */
};
/* It tells of what happens by sock_next(). NULL if there can't be one. */
struct sock *sock_open(const struct sock_wish *w, void *who, int id);
void sock_send(struct sock *s, bool text, const void *p, size_t n);
void sock_close(struct sock *s, int code, const char *why, size_t n);
/* It ends, and nothing more is heard of it. */
void sock_drop(struct sock *s);

enum { SOCK_OPEN, SOCK_TEXT, SOCK_BYTES, SOCK_SENT, SOCK_ENDED };
struct heard {
	struct heard *next;
	struct sock *sock;
	void *who;
	int id, what;
	struct buf data;		/* what came; the kind; or why it ended */
	int code;			/* why, or how many bytes were sent */
	bool clean;			/* both agreed to end it */
};
struct heard *sock_next(void);		/* or NULL */
void sock_heard(struct heard *h);	/* that was enough of it */

#endif
