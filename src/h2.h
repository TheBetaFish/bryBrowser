/* SPDX-License-Identifier: 0BSD */
/* HTTP/2: many requests at once over one connection (RFC 9113 and 7541), each
 * of them as in lane.h */
#ifndef H2_H
#define H2_H

#include "lane.h"

/* From now on, the connection belongs to HTTP/2. */
void h2_start(struct conn *c);
/* One more request to this server, or NULL if there's no connection to it */
struct conn *h2_more(const char *key);

/* Packing headers: for h3.c, too, which has its own way to do that */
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
void pack_add(struct pack *k, const char *name, const char *value);
struct pack_entry *pack_at(struct pack *k, int i);	/* 0 is the newest */
/* A number in what's left of its first byte, and then a text whose size is
 * such a number, after a bit that says whether it's packed itself. to has an
 * end like any string then, too. False if it isn't all there. */
bool pack_number_read(const uint8_t **p, const uint8_t *end, int bits,
    size_t *v);
void pack_number_write(struct buf *b, int first, int bits, size_t v);
bool pack_text_read(const uint8_t **p, const uint8_t *end, int bits,
    struct buf *to);
void pack_text_write(struct buf *b, int first, int bits_n, const char *s);

#endif
