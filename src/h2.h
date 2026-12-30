/* SPDX-License-Identifier: 0BSD */
/* HTTP/2: many requests at once over one connection (RFC 9113 and 7541). For
 * net.c, each of them looks like a connection of its own that speaks HTTP/1.1:
 * it writes a request in that form, and reads an answer. */
#ifndef H2_H
#define H2_H

#include "netint.h"

struct stream;

/* From now on, the connection belongs to HTTP/2. */
void h2_start(struct conn *c);
/* One more request to this server, or NULL if there's no connection to it */
struct conn *h2_more(const char *key);

/* What's behind such a one: like conn_read() and so on */
ssize_t h2_read(struct conn *c, void *to, size_t n, struct request *r, int ms);
bool h2_write(struct conn *c, const char *p, size_t n);
bool h2_here(const struct stream *s);	/* there's some without waiting */
/* No more of it. If it's not at its end, the server is told to stop, unless
 * what's missing is only that end. */
void h2_leave(struct stream *s, bool read);

/* Packing headers: also for the tests */
struct pack_entry { char *name, *value; };
struct pack {
	struct pack_entry e[128];	/* a ring: the newest is at first */
	int first, n;
	size_t size, most;
};
typedef bool (*pack_field)(void *with, const char *name, size_t name_n,
    const char *value, size_t n);
bool pack_read(struct pack *k, const uint8_t *p, size_t n, pack_field f,
    void *with);
void pack_write(struct pack *k, struct buf *b, const char *name,
    const char *value, bool keep);
void pack_limit(struct pack *k, size_t most);
void pack_free(struct pack *k);

#endif
