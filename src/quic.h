/* SPDX-License-Identifier: 0BSD */
/* QUIC, version 1, for the client's side: many streams over UDP, encrypted
 * (RFC 9000, 9001 and 9002). There's no socket in here and no clock: h3.c gives
 * it what came and the time, and asks it for what's to be sent and until when
 * it can wait. Times are in microseconds. */
#ifndef QUIC_H
#define QUIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "crypto.h"

enum {
	QUIC_GIVE = 1200,	/* the most in a datagram that we send */
	QUIC_TAKE = 2048,	/* and that we take */
};

struct quic;
struct quic_stream;

/* windows: how much may come before it's read, for a stream and for all */
struct quic *quic_new(uint32_t window, uint32_t all, int64_t now);
void quic_free(struct quic *q);

/* A datagram that came. It's changed. */
void quic_take(struct quic *q, uint8_t *p, size_t n, int64_t now);
/* The next one to send, with room for QUIC_GIVE. 0 if there's none now */
size_t quic_give(struct quic *q, uint8_t *to, int64_t now);
/* When to call quic_tick(), or INT64_MAX */
int64_t quic_when(const struct quic *q);
void quic_tick(struct quic *q, int64_t now);

/* It's over, and why, or NULL if that's all right */
bool quic_over(const struct quic *q);
const char *quic_why(const struct quic *q);
/* Tell the other side that it's over. mine: the number is HTTP/3's */
void quic_close(struct quic *q, bool mine, uint64_t number);
void quic_ping(struct quic *q);		/* to see whether it's still there */
/* For how long something has been waiting for any answer */
int64_t quic_silent(const struct quic *q, int64_t now);
/* The server proved who it is, and knows that we do, too. */
bool quic_sure(const struct quic *q);

/* ---- For TLS: see struct tls_apart ---- */

const uint8_t *quic_wishes(struct quic *q, size_t *n);
bool quic_heard_wishes(struct quic *q, const uint8_t *p, size_t n);
void quic_say(struct quic *q, int stage, const uint8_t *p, size_t n);
/* What there is for it, maybe 0 */
size_t quic_hear(struct quic *q, int stage, uint8_t *to, size_t n);
void quic_secret(struct quic *q, int stage, bool mine, enum cipher cipher,
    int hash, const uint8_t *secret);

/* ---- Streams ---- */

/* One of ours. both: the other side answers in it. NULL if there are enough
 * of them for now */
struct quic_stream *quic_open(struct quic *q, bool both);
/* One that the other side has opened and that wasn't given out yet */
struct quic_stream *quic_came(struct quic *q);
uint64_t quic_id(const struct quic_stream *s);
void quic_write(struct quic_stream *s, const void *p, size_t n, bool end);
/* How much of it isn't sent yet */
size_t quic_waits(const struct quic_stream *s);
/* What can be read now. It stays there until it's eaten. */
const uint8_t *quic_ready(const struct quic_stream *s, size_t *n);
void quic_eat(struct quic_stream *s, size_t n);
/* So much more may come. What's eaten isn't counted by itself. */
void quic_allow(struct quic_stream *s, size_t n);
bool quic_ended(const struct quic_stream *s);	/* and all is eaten */
/* The other side broke it off, with this number. */
bool quic_broken(const struct quic_stream *s, uint64_t *number);
/* We don't need it any more: what's missing is stopped with this number. It's
 * gone for the caller. */
void quic_leave(struct quic_stream *s, uint64_t number);

#endif
