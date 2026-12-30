/* SPDX-License-Identifier: 0BSD */
/* What net.c and sock.c share: a connection, encrypted or not */
#ifndef NETINT_H
#define NETINT_H

#include <sys/types.h>

#include "net.h"

struct conn {
	int fd;
	struct tls *tls;
	struct stream *stream;	/* or instead of both: see h2.h */
	char key[300];		/* scheme, host and port */
	int64_t since;
	bool used;		/* it has answered something before */
	char in[16384];
	size_t at, n;
};

/* All of these end early when the request's stop is set. */
struct conn *conn_open(const struct url *u, const char *key, struct request *r,
    char **error);
void conn_free(struct conn *c);
/* One line, without its end. False at the end of the connection. */
bool conn_line(struct conn *c, struct buf *line, size_t *most,
    struct request *r);
bool conn_write(struct conn *c, const char *p, size_t n, struct request *r);
/* What's there now, up to n bytes: 0 at the end, -1 if it's broken, and
 * CONN_NOTHING if there was nothing for us in it. */
enum { CONN_NOTHING = -2 };
ssize_t conn_some(struct conn *c, void *to, size_t n, struct request *r);
bool conn_more(const struct conn *c);	/* there's some without waiting */

/* This thread waits for long: another one does the rest meanwhile. */
void net_stand_in(void);
/* This server can't do HTTP/2 after all. The key is as in struct conn. */
void net_old(const char *key);
/* Tell the main thread that there's something for it. */
void net_wake(void);

#endif
