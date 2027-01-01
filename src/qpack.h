/* SPDX-License-Identifier: 0BSD */
/* Packed headers for HTTP/3 (RFC 9204): as in h2.h, but streams can overtake
 * each other here. So what's to be remembered goes in a stream of its own, and
 * is only used once it's known to have arrived. */
#ifndef QPACK_H
#define QPACK_H

#include "h2.h"

enum { QPACK_MOST = 4096 };		/* bytes to remember, for each side */

struct qpack {
	struct pack t;
	uint64_t added;			/* so many were, ever */
	/* When it's ours that the other side remembers */
	uint64_t known;			/* it has got those */
	size_t theirs;			/* how much it would remember */
	struct { uint64_t stream, least, most; } *uses;	/* not read yet */
	int uses_n, uses_cap;
};

void qpack_free(struct qpack *k);

/* ---- To unpack ---- */

/* What came in the stream for that. Returns how much of it was used: the rest
 * isn't all there yet. -1 if it's broken. */
ssize_t qpack_learn(struct qpack *k, const uint8_t *p, size_t n);
/* Headers. used: whether the other side has to be told that they were read */
bool qpack_read(struct qpack *k, const uint8_t *p, size_t n, pack_field f,
    void *with, bool *used);

/* ---- To pack ---- */

/* The other side's wish. What it has to be told is added to say. */
void qpack_limit(struct qpack *k, size_t most, struct buf *say);
/* One header more in b. qpack_end() puts what has to come first in first. */
struct qpack_section { uint64_t least, most; };
void qpack_write(struct qpack *k, struct qpack_section *s, struct buf *b,
    const char *name, const char *value, bool keep, struct buf *say);
void qpack_end(struct qpack *k, const struct qpack_section *s, uint64_t stream,
    struct buf *first);
/* What it answers, as in qpack_learn() */
ssize_t qpack_heard(struct qpack *k, const uint8_t *p, size_t n);

#endif
