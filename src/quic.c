/* SPDX-License-Identifier: 0BSD */
#include "quic.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base.h"
#include "tls.h"

enum {
	FIRST_RTT = 333000, GRAIN = 1000,
	ACK_DELAY = 25000,		/* ours: that's what's usual */
	IDLE_MS = 90000,
	RANGES = 32,			/* in an ACK that we send */
	SPANS_MOST = 4096,		/* holes in what came */
	LATER = 32,			/* packets that can't be read yet */
	CRYPTO_MOST = 256 * 1024,
	PARTS = 32,			/* frames in a packet */
	IDS = 4,			/* names for the connection */
	STREAMS_IN = 16,		/* at once, from the server */
	WINDOW_FIRST = 10 * QUIC_GIVE, WINDOW_LEAST = 2 * QUIC_GIVE,
	KEY_MOST = 1 << 22,		/* packets with the same key */
	WRONG_MOST = 1 << 30,		/* that can't be decrypted */
};

/* Why it's over, for the other side */
enum {
	NO_ERROR = 0, FLOW_ERROR = 3, LIMIT_ERROR = 4, STATE_ERROR = 5,
	SIZE_ERROR = 6, FRAME_ERROR = 7, WISHES_ERROR = 8, ID_ERROR = 9,
	VIOLATION = 10, OUR_ERROR = 12, CRYPTO_ERROR = 13, KEY_ERROR = 14,
	AEAD_ERROR = 15,
};

/* Frames */
enum {
	PADDING = 0, PING = 1, ACK = 2, ACK_ECN = 3, RESET = 4, STOP = 5,
	CRYPTO = 6, TOKEN = 7, STREAM = 8, STREAM_LAST = 15, MAX_DATA = 16,
	MAX_STREAM_DATA = 17, MAX_BOTH = 18, MAX_ONE = 19, BLOCKED = 20,
	STREAM_BLOCKED = 21, BOTH_BLOCKED = 22, ONE_BLOCKED = 23, NEW_ID = 24,
	RETIRE = 25, CHALLENGE = 26, RESPONSE = 27, CLOSE = 28, CLOSE_MINE =
	29, DONE = 30,
};

/* ---- Spans: parts of something long, in order and apart ---- */

struct span { uint64_t from, to; };
struct spans { struct span *p; int n, cap; };

static void
spans_room(struct spans *s, int at)
{
	if (s->n == s->cap) {
		s->cap = s->cap == 0 ? 8 : s->cap * 2;
		s->p = xrealloc(s->p, (size_t)s->cap * sizeof(*s->p));
	}
	memmove(s->p + at + 1, s->p + at, (size_t)(s->n - at) * sizeof(*s->p));
	s->n++;
}

static void
spans_cut(struct spans *s, int from, int to)
{
	memmove(s->p + from, s->p + to, (size_t)(s->n - to) * sizeof(*s->p));
	s->n -= to - from;
}

/* The first that ends at or after it */
static int
spans_find(const struct spans *s, uint64_t at)
{
	int a = 0, b = s->n;

	/* It's nearly always the last one. */
	if (b > 0 && s->p[b - 1].from <= at)
		return s->p[b - 1].to < at ? b : b - 1;
	while (a < b) {
		int m = (a + b) / 2;

		if (s->p[m].to < at)
			a = m + 1;
		else
			b = m;
	}
	return a;
}

static void
spans_add(struct spans *s, uint64_t from, uint64_t to)
{
	int i, k;

	if (from >= to)
		return;
	i = spans_find(s, from);
	if (i == s->n || s->p[i].from > to) {
		spans_room(s, i);
		s->p[i] = (struct span){ from, to };
		return;
	}
	if (from < s->p[i].from)
		s->p[i].from = from;
	for (k = i + 1; k < s->n && s->p[k].from <= to; k++)
		;
	if (s->p[k - 1].to > to)
		to = s->p[k - 1].to;
	s->p[i].to = to;
	spans_cut(s, i + 1, k);
}

static void
spans_take(struct spans *s, uint64_t from, uint64_t to)
{
	int i;

	for (i = s->n > 0 ? spans_find(s, from) : 0; i < s->n &&
	    s->p[i].from < to; i++) {
		struct span *p = &s->p[i];

		if (p->from < from && p->to > to) {
			spans_room(s, i);
			s->p[i].to = from;
			s->p[i + 1].from = to;
			return;
		}
		if (p->from < from) {
			if (p->to > from)
				p->to = from;
		} else if (p->to > to)
			p->from = to;
		else
			spans_cut(s, i, i + 1), i--;
	}
}

static bool
spans_has(const struct spans *s, uint64_t at)
{
	int i = s->n > 0 ? spans_find(s, at + 1) : 0;

	return i < s->n && s->p[i].from <= at;
}

static void
spans_free(struct spans *s)
{
	free(s->p);
	memset(s, 0, sizeof(*s));
}

/* ---- What comes, in any order ---- */

struct gather {
	uint8_t *p;			/* what's from base on */
	size_t cap;
	uint64_t base, at, top;		/* read up to at */
	struct spans have;
};

/* False if it's in too many parts. */
static bool
gather_add(struct gather *g, uint64_t from, const uint8_t *p, size_t n)
{
	uint64_t to = from + n;
	size_t need;

	if (to > g->top)
		g->top = to;
	if (from < g->at) {
		if (to <= g->at)
			return true;
		p += g->at - from;
		from = g->at;
	}
	if (from == to)
		return true;
	need = (size_t)(to - g->base);
	if (need > g->cap) {
		g->cap = need < 4096 ? 4096 : need + need / 2;
		g->p = xrealloc(g->p, g->cap);
	}
	memcpy(g->p + (from - g->base), p, (size_t)(to - from));
	spans_add(&g->have, from, to);
	return g->have.n <= SPANS_MOST;
}

static size_t
gather_ready(const struct gather *g)
{
	return g->have.n > 0 && g->have.p[0].from <= g->at ?
	    (size_t)(g->have.p[0].to - g->at) : 0;
}

static void
gather_eat(struct gather *g, size_t n)
{
	uint64_t end = g->have.n > 0 ? g->have.p[g->have.n - 1].to : 0;

	g->at += n;
	if (g->at >= end) {
		g->base = g->at;
		g->have.n = 0;
		if (g->cap > 1 << 16) {
			free(g->p);
			g->p = NULL;
			g->cap = 0;
		}
	} else if (g->at - g->base > 1 << 16 && g->at - g->base > end - g->at) {
		memmove(g->p, g->p + (g->at - g->base), (size_t)(end - g->at));
		g->base = g->at;
	}
}

static void
gather_free(struct gather *g)
{
	free(g->p);
	spans_free(&g->have);
}

/* ---- What goes, until it has arrived ---- */

struct give {
	struct buf b;			/* from base on, but b.p + at is it */
	size_t at;
	uint64_t base, next;		/* next: the first never sent */
	struct spans lost, acked;
	bool fin, fin_sent, fin_acked;
};

static uint64_t
give_end(const struct give *g)
{
	return g->base + (g->b.n - g->at);
}

/* The next part to send, below a limit, with up to n bytes */
static bool
give_pick(const struct give *g, uint64_t limit, size_t *n, uint64_t *from)
{
	uint64_t to = g->lost.n > 0 ? g->lost.p[0].to : give_end(g);

	*from = g->lost.n > 0 ? g->lost.p[0].from : g->next;
	if (g->lost.n == 0 && to > limit)
		to = limit;
	if (to <= *from)
		return false;
	if (*n > to - *from)
		*n = (size_t)(to - *from);
	return *n > 0;
}

static void
give_sent(struct give *g, uint64_t from, size_t n)
{
	spans_take(&g->lost, from, from + n);
	if (from + n > g->next)
		g->next = from + n;
}

static void
give_acked(struct give *g, uint64_t from, size_t n)
{
	uint64_t to;

	spans_take(&g->lost, from, from + n);
	if (from + n > g->base)
		spans_add(&g->acked, from, from + n);
	if (g->acked.n == 0 || g->acked.p[0].from > g->base)
		return;
	to = g->acked.p[0].to;
	spans_cut(&g->acked, 0, 1);
	g->at += (size_t)(to - g->base);
	g->base = to;
	if (g->at == g->b.n) {
		if (g->b.n > 1 << 16)
			buf_free(&g->b);
		g->b.n = g->at = 0;
	} else if (g->at > 1 << 18 && g->at > g->b.n / 2) {
		memmove(g->b.p, g->b.p + g->at, g->b.n - g->at);
		g->b.n -= g->at;
		g->at = 0;
	}
}

static void
give_lost(struct give *g, uint64_t from, size_t n)
{
	int i;

	if (from + n <= g->base)
		return;
	spans_add(&g->lost, from > g->base ? from : g->base, from + n);
	for (i = 0; i < g->acked.n; i++)
		spans_take(&g->lost, g->acked.p[i].from, g->acked.p[i].to);
}

static void
give_free(struct give *g)
{
	buf_free(&g->b);
	spans_free(&g->lost);
	spans_free(&g->acked);
}

/* ---- The connection ---- */

struct keys {
	struct aead aead;
	uint8_t iv[12], secret[HASH_MOST];
};

/* What's in a packet that we've sent, to know what to do if it's lost */
struct part {
	uint8_t kind;
	bool fin;
	uint32_t n;
	uint64_t id, from;
};

struct sent {
	struct sent *next;
	uint64_t number, seen;		/* seen: up to there we said we did */
	int64_t at;
	uint32_t size;
	bool asks;			/* has to be acknowledged */
	int n;
	struct part part[];
};

/* Packets are counted apart for each stage of the handshake. */
struct space {
	bool in_on, out_on, gone;
	struct keys in, out;
	struct aead hide_in, hide_out;

	uint64_t next;			/* number */
	struct sent *first, **last;
	uint64_t acked;			/* the highest + 1 */
	int64_t lost_at;		/* when one is taken for lost, or 0 */
	int64_t asked_at;
	int probes;

	struct spans got;
	uint64_t floor;			/* below that, we don't know */
	uint64_t known;			/* it knows that we've got those */
	int64_t top_at;			/* when the highest one came */
	int owes;			/* to be acknowledged */
	int64_t ack_at;			/* not later than that, or 0 */

	struct gather hear;
	struct give say;
};

struct quic_stream {
	struct quic_stream *next;
	struct quic *q;
	uint64_t id;
	bool given, left;

	/* Our side */
	bool writes;
	struct give out;
	uint64_t may;
	bool halted, reset_say, reset_sent, reset_acked;
	uint64_t reset_why, reset_size;

	/* Theirs */
	bool reads;
	struct gather in;
	uint64_t allowed, size;		/* size: if it's known */
	bool sized, broken, dropped, stop_say, allow_say;
	uint64_t broken_why, stop_why;
};

struct id {
	bool on, has_token;
	uint64_t number;
	uint8_t n, p[20], token[16];
};

struct quic {
	int64_t now;
	struct space space[3];
	enum cipher cipher;
	int hash;
	bool dead, closing, close_mine, heard_any, sure, proved, retried;
	uint64_t close_number;
	const char *why;
	char text[96];

	uint8_t first_id[20], first_n;	/* what we've called the server */
	uint8_t retry_id[20], retry_n;
	struct id ids[IDS];
	int id;				/* the one in use */
	uint64_t id_floor;		/* those below it are to be forgotten */
	struct buf token;
	uint8_t wishes[128];
	size_t wishes_n;

	/* New keys on the way. in_next is there from the start. */
	struct keys in_next, in_old;
	bool phase_in, phase_out, old_on;
	uint64_t phase_from;		/* the first packet with these keys */
	uint64_t key_from;		/* our first one */
	int64_t old_until;
	uint32_t wrong;

	struct { uint8_t *p; size_t n; } later[LATER];
	int later_n;

	/* How long it takes, and how much fits */
	int64_t rtt, rtt_now, rtt_var, rtt_least, rtt_first;
	int64_t ack_delay;		/* theirs, at most */
	int ack_shift, tries;
	uint64_t window, threshold, flight;
	int64_t recovery;		/* when it began */
	bool full;			/* the window was what held us back */
	/* Some only come later than others. Those that were taken for lost
	 * and weren't show how long to wait for that. */
	uint64_t gone[16], gone_window, gone_threshold;
	int gone_n, late_by, late_eighths;
	double credit;
	int64_t credit_at, pace_until;

	int64_t heard, first_asked;
	int64_t idle;
	bool ping;

	struct quic_stream *streams;
	uint32_t window_in, window_all;
	uint64_t both_next, one_next, both_may, one_may;
	uint64_t came_next, came_may, came_over;
	uint64_t in, eaten, in_may;	/* bytes of all streams */
	uint64_t out, out_may;
	uint64_t stream_may, stream_may_one;	/* at first */
	bool max_say, max_one_say;
	uint64_t retire[16];
	int retire_n;
	uint8_t echo[4][8];
	int echo_n;
};

static uint64_t
number16(const uint8_t *p, int n)
{
	uint64_t v = 0;

	while (n-- > 0)
		v = v << 8 | *p++;
	return v;
}

/* The first reason counts. */
static bool
fail(struct quic *q, uint64_t number, const char *why)
{
	if (!q->closing && !q->dead) {
		q->closing = true;
		q->close_mine = false;
		q->close_number = number;
		q->why = why;
	}
	return false;
}

void
quic_close(struct quic *q, bool mine, uint64_t number)
{
	fail(q, number, NULL);
	if (q->closing && q->why == NULL)
		q->close_mine = mine;
}

bool
quic_over(const struct quic *q)
{
	return q->dead || q->closing;
}

const char *
quic_why(const struct quic *q)
{
	return q->why;
}

bool
quic_sure(const struct quic *q)
{
	return q->sure;
}

/* ---- Keys ---- */

static void
keys_from(struct keys *k, enum cipher cipher, int hash)
{
	uint8_t key[32];
	size_t n = cipher == AES_128_GCM ? 16 : 32;

	tls_expand(hash, k->secret, "quic key", NULL, 0, key, n);
	tls_expand(hash, k->secret, "quic iv", NULL, 0, k->iv, 12);
	aead_start(&k->aead, cipher, key);
	wipe(key, sizeof(key));
}

static void
hide_from(struct aead *a, const struct keys *k, enum cipher cipher, int hash)
{
	uint8_t key[32];

	tls_expand(hash, k->secret, "quic hp", NULL, 0, key, cipher ==
	    AES_128_GCM ? 16 : 32);
	aead_start(a, cipher, key);
	wipe(key, sizeof(key));
}

/* The ones that come after these */
static void
keys_next(const struct quic *q, struct keys *to, const struct keys *from)
{
	uint8_t s[HASH_MOST];

	tls_expand(q->hash, from->secret, "quic ku", NULL, 0, s,
	    (size_t)q->hash);
	memcpy(to->secret, s, sizeof(s));
	wipe(s, sizeof(s));
	keys_from(to, q->cipher, q->hash);
}

/* Everybody can know the first ones. They only show that somebody has read
 * what we've sent. */
static void
first_keys(struct quic *q, const uint8_t *id, size_t n)
{
	static const uint8_t salt[] = { 0x38, 0x76, 0x2c, 0xf7, 0xf5, 0x59,
	    0x34, 0xb3, 0x4d, 0x17, 0x9a, 0xe6, 0xa4, 0xc8, 0x0c, 0xad, 0xcc,
	    0xbb, 0x7f, 0x0a };
	struct space *s = &q->space[0];
	uint8_t secret[32];

	hkdf_extract(SHA256, salt, sizeof(salt), id, n, secret);
	tls_expand(SHA256, secret, "client in", NULL, 0, s->out.secret, 32);
	tls_expand(SHA256, secret, "server in", NULL, 0, s->in.secret, 32);
	keys_from(&s->out, AES_128_GCM, SHA256);
	keys_from(&s->in, AES_128_GCM, SHA256);
	hide_from(&s->hide_out, &s->out, AES_128_GCM, SHA256);
	hide_from(&s->hide_in, &s->in, AES_128_GCM, SHA256);
	s->in_on = s->out_on = true;
}

static void later_read(struct quic *q);

void
quic_secret(struct quic *q, int stage, bool mine, enum cipher cipher, int hash,
    const uint8_t *secret)
{
	struct space *s = &q->space[stage];
	struct keys *k = mine ? &s->out : &s->in;

	q->cipher = cipher;
	q->hash = hash;
	memcpy(k->secret, secret, (size_t)hash);
	keys_from(k, cipher, hash);
	hide_from(mine ? &s->hide_out : &s->hide_in, k, cipher, hash);
	if (mine) {
		s->out_on = true;
		return;
	}
	s->in_on = true;
	if (stage == TLS_OPEN)
		keys_next(q, &q->in_next, &s->in);
	later_read(q);
}

/* ---- Numbers of any size ---- */

static size_t
var_size(uint64_t v)
{
	return v < 64 ? 1 : v < 16384 ? 2 : v < 1 << 30 ? 4 : 8;
}

static size_t
var_put(uint8_t *p, uint64_t v)
{
	size_t n = var_size(v), i;

	for (i = 0; i < n; i++)
		p[i] = (uint8_t)(v >> 8 * (n - 1 - i));
	p[0] |= (uint8_t)((n == 1 ? 0 : n == 2 ? 1 : n == 4 ? 2 : 3) << 6);
	return n;
}

struct bytes {
	const uint8_t *p;
	size_t n;
	bool bad;			/* there wasn't enough */
};

static const uint8_t *
get_bytes(struct bytes *b, uint64_t n)
{
	const uint8_t *p = b->p;

	if (b->bad || n > b->n) {
		b->bad = true;
		b->n = 0;
		return p;
	}
	b->p += n;
	b->n -= (size_t)n;
	return p;
}

static uint64_t
get_var(struct bytes *b)
{
	size_t n;
	const uint8_t *p;

	if (b->n == 0) {
		b->bad = true;
		return 0;
	}
	n = (size_t)1 << (b->p[0] >> 6);
	p = get_bytes(b, n);
	return b->bad ? 0 : number16(p, (int)n) & UINT64_MAX >> (66 - 8 * n);
}

/* ---- Streams ---- */

static struct quic_stream *
stream_by(struct quic *q, uint64_t id)
{
	struct quic_stream *s;

	for (s = q->streams; s != NULL; s = s->next)
		if (s->id == id)
			break;
	return s;
}

static struct quic_stream *
stream_new(struct quic *q, uint64_t id)
{
	struct quic_stream *s = xcalloc(1, sizeof(*s)), **end;

	s->q = q;
	s->id = id;
	for (end = &q->streams; *end != NULL; end = &(*end)->next)
		;
	*end = s;
	return s;
}

/* Is there nothing more to do? Then it goes, once the caller has let go. */
static void
stream_look(struct quic_stream *s)
{
	struct quic *q = s->q;
	struct quic_stream **p;

	if (!s->left || (s->writes && !s->reset_acked && !(s->out.fin_acked &&
	    s->out.base == give_end(&s->out))) || (s->reads && !s->broken &&
	    !(s->sized && s->in.top == s->size && (s->dropped ||
	    s->in.at == s->size))))
		return;
	for (p = &q->streams; *p != s; p = &(*p)->next)
		;
	*p = s->next;
	if (s->id % 4 == 3) {
		q->came_over++;
		if (q->came_may - q->came_over < STREAMS_IN / 2) {
			q->came_may = q->came_over + STREAMS_IN;
			q->max_one_say = true;
		}
	}
	give_free(&s->out);
	gather_free(&s->in);
	free(s);
}

/* So many bytes are out of the way: others may come. */
static void
eaten(struct quic *q, uint64_t n)
{
	q->eaten += n;
	if (q->in_may - q->eaten < q->window_all / 2) {
		q->in_may = q->eaten + q->window_all;
		q->max_say = true;
	}
}

struct quic_stream *
quic_open(struct quic *q, bool both)
{
	uint64_t *next = both ? &q->both_next : &q->one_next;
	struct quic_stream *s;

	if (*next >= (both ? q->both_may : q->one_may))
		return NULL;
	s = stream_new(q, *next * 4 + (both ? 0 : 2));
	++*next;
	s->writes = s->given = true;
	s->reads = both;
	s->may = both ? q->stream_may : q->stream_may_one;
	s->allowed = q->window_in;
	return s;
}

struct quic_stream *
quic_came(struct quic *q)
{
	struct quic_stream *s;

	for (s = q->streams; s != NULL; s = s->next)
		if (!s->given) {
			s->given = true;
			return s;
		}
	return NULL;
}

uint64_t
quic_id(const struct quic_stream *s)
{
	return s->id;
}

void
quic_write(struct quic_stream *s, const void *p, size_t n, bool end)
{
	if (s->halted || s->reset_say)
		return;
	buf_add(&s->out.b, p, n);
	s->out.fin = s->out.fin || end;
}

size_t
quic_waits(const struct quic_stream *s)
{
	return s->halted ? 0 : (size_t)(give_end(&s->out) - s->out.next);
}

const uint8_t *
quic_ready(const struct quic_stream *s, size_t *n)
{
	*n = s->broken ? 0 : gather_ready(&s->in);
	return *n > 0 ? s->in.p + (s->in.at - s->in.base) : NULL;
}

void
quic_eat(struct quic_stream *s, size_t n)
{
	gather_eat(&s->in, n);
	eaten(s->q, n);
}

void
quic_allow(struct quic_stream *s, size_t n)
{
	s->allowed += n;
	s->allow_say = !s->sized;
}

bool
quic_ended(const struct quic_stream *s)
{
	return s->sized && s->in.at == s->size;
}

bool
quic_broken(const struct quic_stream *s, uint64_t *number)
{
	*number = s->broken_why;
	return s->broken;
}

void
quic_leave(struct quic_stream *s, uint64_t number)
{
	s->left = true;
	if (s->writes && !s->reset_say && (!s->out.fin || s->out.next <
	    give_end(&s->out))) {
		s->reset_say = true;
		s->reset_why = number;
		s->reset_size = s->out.next;
	}
	if (s->reads && !s->broken && !s->dropped) {
		s->dropped = true;
		if (!s->sized || s->in.top < s->size) {
			s->stop_say = true;
			s->stop_why = number;
		}
		/* Nobody reads it, so it doesn't count. */
		eaten(s->q, s->in.top - s->in.at);
		gather_free(&s->in);
		memset(&s->in.have, 0, sizeof(s->in.have));
		s->in.p = NULL;
		s->in.cap = 0;
		s->in.base = s->in.at = s->in.top;
	}
	stream_look(s);
}

/* ---- What's been lost ---- */

static int64_t
probe_time(const struct quic *q)
{
	int64_t var = 4 * q->rtt_var;

	return q->rtt + (var > GRAIN ? var : GRAIN);
}

static void
part_lost(struct quic *q, int stage, const struct part *p)
{
	struct quic_stream *s;

	switch (p->kind) {
	case CRYPTO:
		give_lost(&q->space[stage].say, p->from, p->n);
		return;
	case MAX_DATA:
		q->max_say = true;
		return;
	case MAX_ONE:
		q->max_one_say = true;
		return;
	case RETIRE:
		if (q->retire_n < COUNT(q->retire))
			q->retire[q->retire_n++] = p->id;
		return;
	case PING:
		return;
	}
	if ((s = stream_by(q, p->id)) == NULL)
		return;
	switch (p->kind) {
	case STREAM:
		if (s->reset_say)
			return;
		give_lost(&s->out, p->from, p->n);
		if (p->fin && !s->out.fin_acked)
			s->out.fin_sent = false;
		break;
	case MAX_STREAM_DATA:
		s->allow_say = !s->sized;
		break;
	case RESET:
		s->reset_sent = s->reset_acked;
		break;
	case STOP:
		s->stop_say = !s->sized && !s->broken;
		break;
	}
}

static void
part_acked(struct quic *q, int stage, const struct part *p)
{
	struct quic_stream *s;

	if (p->kind == CRYPTO) {
		give_acked(&q->space[stage].say, p->from, p->n);
		return;
	}
	if ((p->kind != STREAM && p->kind != RESET) ||
	    (s = stream_by(q, p->id)) == NULL)
		return;
	if (p->kind == RESET)
		s->reset_acked = true;
	else {
		give_acked(&s->out, p->from, p->n);
		s->out.fin_acked = s->out.fin_acked || p->fin;
	}
	stream_look(s);
}

/* The network is too full: send less. */
static void
slower(struct quic *q, int64_t sent_at)
{
	if (sent_at <= q->recovery)
		return;
	q->recovery = q->now;
	q->gone_window = q->window;
	q->gone_threshold = q->threshold;
	q->threshold = q->window / 2;
	q->window = q->threshold > WINDOW_LEAST ? q->threshold : WINDOW_LEAST;
}

/* Those that were sent long before one that has arrived */
static void
lost_find(struct quic *q, int stage, bool all_lost)
{
	struct space *s = &q->space[stage];
	int64_t wait = (q->rtt > q->rtt_now ? q->rtt : q->rtt_now) * (8 +
	    q->late_eighths) / 8, first = 0, last = 0;
	struct sent **p = &s->first, *e;

	if (wait < GRAIN)
		wait = GRAIN;
	s->lost_at = 0;
	while ((e = *p) != NULL && e->number < s->acked) {
		if (s->acked - 1 - e->number < (uint64_t)q->late_by &&
		    e->at + wait > q->now) {
			if (s->lost_at == 0 || e->at + wait < s->lost_at)
				s->lost_at = e->at + wait;
			p = &e->next;
			continue;
		}
		*p = e->next;
		q->flight -= e->size;
		if (e->asks && e->at > q->rtt_first) {
			if (first == 0)
				first = e->at;
			last = e->at;
		}
		if (stage == TLS_OPEN)
			q->gone[q->gone_n++ % COUNT(q->gone)] = e->number + 1;
		slower(q, e->at);
		for (int i = 0; i < e->n; i++)
			part_lost(q, stage, &e->part[i]);
		free(e);
	}
	if (s->first == NULL || *p == NULL)
		s->last = p;
	/* Nothing got through for so long that it's all new now. */
	if (all_lost && first != 0 && q->rtt_first != 0 && last - first > 3 *
	    (probe_time(q) + q->ack_delay)) {
		q->window = WINDOW_LEAST;
		q->recovery = 0;
	}
}

/* A stage is over. */
static void
space_drop(struct quic *q, int stage)
{
	struct space *s = &q->space[stage];
	struct sent *e;

	while ((e = s->first) != NULL) {
		s->first = e->next;
		q->flight -= e->size;
		free(e);
	}
	s->last = &s->first;
	gather_free(&s->hear);
	memset(&s->hear, 0, sizeof(s->hear));
	give_free(&s->say);
	memset(&s->say, 0, sizeof(s->say));
	spans_free(&s->got);
	s->in_on = s->out_on = false;
	s->gone = true;
	s->lost_at = s->ack_at = 0;
	s->owes = s->probes = 0;
	q->tries = 0;
	wipe(&s->in, sizeof(s->in));
	wipe(&s->out, sizeof(s->out));
}

static void
rtt_see(struct quic *q, int64_t took, int64_t waited)
{
	int64_t off;

	if (took < 1)
		took = 1;
	q->rtt_now = took;
	if (q->rtt_first == 0) {
		q->rtt_first = q->now;
		q->rtt = q->rtt_least = took;
		q->rtt_var = took / 2;
		return;
	}
	if (took < q->rtt_least)
		q->rtt_least = took;
	if (q->sure && waited > q->ack_delay)
		waited = q->ack_delay;
	if (took - q->rtt_least >= waited)
		took -= waited;
	off = q->rtt > took ? q->rtt - took : took - q->rtt;
	q->rtt_var = (3 * q->rtt_var + off) / 4;
	q->rtt = (7 * q->rtt + took) / 8;
}

static void
window_grow(struct quic *q, const struct sent *e)
{
	q->flight -= e->size;
	if (!q->full || e->at <= q->recovery)
		return;
	if (q->window < q->threshold)
		q->window += e->size;
	else
		q->window += QUIC_GIVE * (uint64_t)e->size / q->window;
}

/* It wasn't lost after all, so there was no need to be slower. */
static void
came_late(struct quic *q, const struct span *got, int n)
{
	bool any = false;
	int i, k;

	for (i = 0; i < COUNT(q->gone); i++)
		for (k = 0; q->gone[i] != 0 && k < n; k++)
			if (q->gone[i] - 1 >= got[k].from && q->gone[i] <=
			    got[k].to) {
				q->gone[i] = 0;
				any = true;
			}
	if (!any)
		return;
	if (q->late_by < 64)
		q->late_by += 2;
	if (q->late_eighths < 8)
		q->late_eighths++;
	if (q->gone_window > q->window)
		q->window = q->gone_window;
	if (q->gone_threshold > q->threshold)
		q->threshold = q->gone_threshold;
	q->gone_window = q->gone_threshold = 0;
}

static bool
ack_read(struct quic *q, int stage, struct bytes *b, bool ecn)
{
	struct space *s = &q->space[stage];
	struct span got[256];
	uint64_t top = get_var(b), waited = get_var(b), more = get_var(b),
	    n = get_var(b), from, to;
	bool fresh, asked = false, any = false;
	int64_t top_sent = 0;
	struct sent **p, *e;
	int count = 0, i;

	if (b->bad || n > top)
		return fail(q, FRAME_ERROR, "it sent something broken");
	if (top >= s->next)
		return fail(q, VIOLATION,
		    "it got something that wasn't sent");
	from = top - n;
	got[count++] = (struct span){ from, top + 1 };
	while (more-- > 0 && !b->bad) {
		uint64_t hole = get_var(b);

		n = get_var(b);
		if (b->bad || hole + 2 > from || n > from - hole - 2)
			return fail(q, FRAME_ERROR,
			    "it sent something broken");
		to = from - hole - 2;
		from = to - n;
		if (count < COUNT(got))
			got[count++] = (struct span){ from, to + 1 };
	}
	if (ecn)
		get_var(b), get_var(b), get_var(b);
	if (b->bad)
		return fail(q, FRAME_ERROR, "it sent something broken");

	fresh = top + 1 > s->acked;
	if (fresh)
		s->acked = top + 1;
	i = count - 1;
	for (p = &s->first; (e = *p) != NULL && e->number <= top;) {
		while (i > 0 && e->number >= got[i].to)
			i--;
		if (e->number < got[i].from || e->number >= got[i].to) {
			p = &e->next;
			continue;
		}
		*p = e->next;
		if (s->last == &e->next)
			s->last = p;
		any = true;
		asked = asked || e->asks;
		if (e->number == top)
			top_sent = e->at;
		if (e->seen > s->known)
			s->known = e->seen;
		window_grow(q, e);
		for (int k = 0; k < e->n; k++)
			part_acked(q, stage, &e->part[k]);
		free(e);
	}
	if (stage == TLS_OPEN)
		came_late(q, got, count);
	if (stage == TLS_HANDSHAKE)
		q->proved = true;
	if (!any)
		return true;
	if (fresh && top_sent != 0 && asked)
		rtt_see(q, q->now - top_sent, stage == TLS_OPEN ? (int64_t)
		    (waited << q->ack_shift & (UINT64_MAX >> 20)) : 0);
	lost_find(q, stage, count == 1);
	if (q->proved || q->sure)
		q->tries = 0;
	return true;
}

/* ---- Frames ---- */

static bool
id_new(struct quic *q, struct bytes *b)
{
	uint64_t number = get_var(b), before = get_var(b);
	int i, free_one = -1, on = 0;
	size_t n = (size_t)number16(get_bytes(b, 1), b->bad ? 0 : 1);
	const uint8_t *id = get_bytes(b, n), *token = get_bytes(b, 16);

	if (b->bad || n < 1 || n > 20 || before > number)
		return fail(q, FRAME_ERROR, "it sent something broken");
	if (q->ids[q->id].n == 0)
		return fail(q, VIOLATION, "it sent something broken");
	for (i = 0; i < IDS; i++)
		if (q->ids[i].on && q->ids[i].number == number)
			return q->ids[i].n == n && memcmp(q->ids[i].p, id, n)
			    == 0 ? true : fail(q, VIOLATION,
			    "it sent something broken");
	for (i = 0; i < IDS; i++) {
		if (q->ids[i].on && q->ids[i].number < before) {
			if (q->retire_n == COUNT(q->retire))
				return fail(q, ID_ERROR, "it sends too much");
			q->retire[q->retire_n++] = q->ids[i].number;
			q->ids[i].on = false;
		}
		if (q->ids[i].on)
			on++;
		else
			free_one = i;
	}
	if (before > q->id_floor)
		q->id_floor = before;
	if (number < q->id_floor) {	/* It came late, and is old already. */
		if (q->retire_n < COUNT(q->retire))
			q->retire[q->retire_n++] = number;
		return true;
	}
	if (on >= 2 || free_one < 0)
		return fail(q, ID_ERROR, "it sends too much");
	q->ids[free_one] = (struct id){ .on = true, .has_token = true,
	    .number = number, .n = (uint8_t)n };
	memcpy(q->ids[free_one].p, id, n);
	memcpy(q->ids[free_one].token, token, 16);
	if (!q->ids[q->id].on)
		q->id = free_one;
	return true;
}

/* One that the other side writes to, or NULL. ok is false if that's an
 * error. */
static struct quic_stream *
stream_heard(struct quic *q, uint64_t id, bool *ok)
{
	*ok = true;
	if (id % 4 == 0) {
		if (id / 4 >= q->both_next)
			*ok = fail(q, STATE_ERROR, "it sent something broken");
		return stream_by(q, id);
	}
	if (id % 4 != 3 || id / 4 >= q->came_may) {
		*ok = fail(q, id % 4 == 2 ? STATE_ERROR : LIMIT_ERROR,
		    "it opens too much");
		return NULL;
	}
	while (q->came_next <= id / 4) {
		struct quic_stream *s = stream_new(q, q->came_next++ * 4 + 3);

		s->reads = true;
		s->allowed = q->window_in;
	}
	return stream_by(q, id);
}

/* It's as long as that now. */
static bool
stream_longer(struct quic_stream *s, uint64_t to)
{
	struct quic *q = s->q;

	if (to <= s->in.top)
		return true;
	q->in += to - s->in.top;
	if (to > s->allowed || q->in > q->in_may)
		return fail(q, FLOW_ERROR, "it sends too much");
	if (s->dropped) {
		eaten(q, to - s->in.top);
		s->in.top = s->in.at = s->in.base = to;
	}
	return true;
}

static bool
stream_read(struct quic *q, int type, struct bytes *b)
{
	uint64_t id = get_var(b), from = type & 4 ? get_var(b) : 0,
	    n = type & 2 ? get_var(b) : b->n;
	const uint8_t *p = get_bytes(b, n);
	struct quic_stream *s;
	bool ok;

	if (b->bad || from + n > UINT64_MAX >> 2)
		return fail(q, FRAME_ERROR, "it sent something broken");
	s = stream_heard(q, id, &ok);
	if (s == NULL || s->broken)
		return ok;
	if ((s->sized && (from + n > s->size || ((type & 1) && from + n !=
	    s->size))) || ((type & 1) && from + n < s->in.top))
		return fail(q, SIZE_ERROR, "it sent something broken");
	if (!stream_longer(s, from + n))
		return false;
	if (type & 1) {
		s->sized = true;
		s->size = from + n;
		s->allow_say = s->stop_say = false;
	}
	if (!s->dropped && !gather_add(&s->in, from, p, (size_t)n))
		return fail(q, OUR_ERROR, "it sends too little at once");
	stream_look(s);
	return true;
}

static bool
reset_read(struct quic *q, struct bytes *b)
{
	uint64_t id = get_var(b), why = get_var(b), size = get_var(b);
	struct quic_stream *s;
	bool ok;

	if (b->bad)
		return fail(q, FRAME_ERROR, "it sent something broken");
	s = stream_heard(q, id, &ok);
	if (s == NULL || s->broken)
		return ok;
	if (size < s->in.top || (s->sized && size != s->size))
		return fail(q, SIZE_ERROR, "it sent something broken");
	if (!stream_longer(s, size))
		return false;
	s->sized = true;
	s->size = size;
	if (!s->dropped)
		eaten(q, size - s->in.at);
	s->in.top = s->in.at = s->in.base = size;
	s->in.have.n = 0;
	s->broken = true;
	s->broken_why = why;
	s->allow_say = s->stop_say = false;
	stream_look(s);
	return true;
}

/* One that we write to, for what's said about it */
static struct quic_stream *
stream_told(struct quic *q, uint64_t id, bool *ok)
{
	*ok = (id % 4 == 0 && id / 4 < q->both_next) ||
	    (id % 4 == 2 && id / 4 < q->one_next) ||
	    fail(q, STATE_ERROR, "it sent something broken");
	return *ok ? stream_by(q, id) : NULL;
}

/* Does this frame have to be acknowledged? */
static bool
asks(uint64_t type)
{
	return type != PADDING && type != ACK && type != ACK_ECN && type !=
	    CLOSE && type != CLOSE_MINE;
}

static bool
frame_read(struct quic *q, int stage, uint64_t type, struct bytes *b)
{
	struct space *sp = &q->space[stage];
	struct quic_stream *s;
	uint64_t a, n;
	const uint8_t *p;
	bool ok;

	if (stage != TLS_OPEN && type > PING && type != ACK && type != ACK_ECN
	    && type != CRYPTO && type != CLOSE)
		return fail(q, VIOLATION, "it sent something broken");
	switch (type) {
	case PADDING:
		while (b->n > 0 && *b->p == 0)
			b->p++, b->n--;
		break;
	case PING:
		break;
	case ACK:
	case ACK_ECN:
		return ack_read(q, stage, b, type == ACK_ECN);
	case CRYPTO:
		a = get_var(b);
		n = get_var(b);
		p = get_bytes(b, n);
		if (b->bad || a > UINT64_MAX >> 3)
			break;
		if (a + n > sp->hear.at + CRYPTO_MOST ||
		    !gather_add(&sp->hear, a, p, (size_t)n))
			return fail(q, CRYPTO_ERROR, "it sends too much");
		/* Tickets for the next time: we don't have any use for them
		 * yet. */
		if (stage == TLS_OPEN)
			gather_eat(&sp->hear, gather_ready(&sp->hear));
		break;
	case RESET:
		return reset_read(q, b);
	case STOP:
		a = get_var(b);
		n = get_var(b);
		if (b->bad)
			break;
		s = stream_told(q, a, &ok);
		if (s != NULL && !s->reset_say && !(s->out.fin_acked &&
		    s->out.base == give_end(&s->out))) {
			s->halted = s->reset_say = true;
			s->reset_why = n;
			s->reset_size = s->out.next;
		}
		return ok;
	case TOKEN:
		n = get_var(b);
		get_bytes(b, n);
		if (n == 0)
			b->bad = true;
		break;
	case MAX_DATA:
		a = get_var(b);
		if (a > q->out_may)
			q->out_may = a;
		break;
	case MAX_STREAM_DATA:
		a = get_var(b);
		n = get_var(b);
		if (b->bad)
			break;
		s = stream_told(q, a, &ok);
		if (s != NULL && n > s->may)
			s->may = n;
		return ok;
	case MAX_BOTH:
	case MAX_ONE:
		a = get_var(b);
		if (a > (uint64_t)1 << 60)
			b->bad = true;
		else if (type == MAX_BOTH && a > q->both_may)
			q->both_may = a;
		else if (type == MAX_ONE && a > q->one_may)
			q->one_may = a;
		break;
	case STREAM_BLOCKED:
		a = get_var(b);
		get_var(b);
		if (b->bad)
			break;
		stream_heard(q, a, &ok);
		return ok;
	case BLOCKED:
		get_var(b);
		break;
	case BOTH_BLOCKED:
	case ONE_BLOCKED:
		if (get_var(b) > (uint64_t)1 << 60)
			b->bad = true;
		break;
	case NEW_ID:
		return id_new(q, b);
	case RETIRE:		/* We have no name that could be retired. */
		return fail(q, VIOLATION, "it sent something broken");
	case CHALLENGE:
		p = get_bytes(b, 8);
		if (!b->bad && q->echo_n < COUNT(q->echo))
			memcpy(q->echo[q->echo_n++], p, 8);
		break;
	case RESPONSE:
		return fail(q, VIOLATION, "it sent something broken");
	case CLOSE:
	case CLOSE_MINE:
		a = get_var(b);
		if (type == CLOSE)
			get_var(b);
		get_bytes(b, get_var(b));
		if (b->bad)
			break;
		if (!q->closing && !(type == CLOSE && a == NO_ERROR) &&
		    !(type == CLOSE_MINE && a == 0x100)) {
			snprintf(q->text, sizeof(q->text),
			    "it stopped with the number %llu",
			    (unsigned long long)a);
			q->why = q->text;
		}
		q->dead = true;
		return false;
	case DONE:
		if (!q->sure) {
			q->sure = true;
			space_drop(q, TLS_HANDSHAKE);
		}
		break;
	default:
		if (type < STREAM || type > STREAM_LAST)
			return fail(q, FRAME_ERROR,
			    "it sent something broken");
		return stream_read(q, (int)type, b);
	}
	return !b->bad || fail(q, FRAME_ERROR, "it sent something broken");
}

/* ---- Packets that come ---- */

static void
nonce_of(const struct keys *k, uint64_t number, uint8_t nonce[12])
{
	int i;

	memcpy(nonce, k->iv, 12);
	for (i = 0; i < 8; i++)
		nonce[11 - i] ^= (uint8_t)(number >> 8 * i);
}

/* With only the end of it known, it's the one that's nearest to what's
 * expected. */
static uint64_t
number_whole(uint64_t expected, uint64_t part, int bits)
{
	uint64_t size = (uint64_t)1 << bits, v = (expected & ~(size - 1)) |
	    part;

	if (v + size / 2 <= expected && v < ((uint64_t)1 << 62) - size)
		return v + size;
	if (v > expected + size / 2 && v >= size)
		return v - size;
	return v;
}

/* Which keys it takes depends on a bit that changes with them. */
static bool
open_last(struct quic *q, uint8_t *head, size_t head_n, size_t n,
    uint64_t number)
{
	struct space *s = &q->space[TLS_OPEN];
	bool phase = (head[0] & 4) != 0;
	const struct keys *k = &s->in;
	uint8_t nonce[12], *p = head + head_n;

	if (phase != q->phase_in)
		k = q->old_on && number < q->phase_from ? &q->in_old :
		    &q->in_next;
	nonce_of(k, number, nonce);
	if (!aead_open(&k->aead, nonce, head, head_n, p, n, p))
		return false;
	if (k != &q->in_next) {
		if (phase == q->phase_in && number < q->phase_from)
			q->phase_from = number;
		return true;
	}
	/* The other side has changed them, so we do, too. */
	q->in_old = s->in;
	s->in = q->in_next;
	keys_next(q, &q->in_next, &s->in);
	q->old_on = true;
	q->old_until = q->now + 3 * probe_time(q);
	q->phase_in = phase;
	q->phase_from = number;
	if (q->phase_out != phase) {
		struct keys next;

		keys_next(q, &next, &s->out);
		s->out = next;
		wipe(&next, sizeof(next));
		q->phase_out = phase;
		q->key_from = s->next;
	}
	return true;
}

static void
packet_got(struct quic *q, int stage, uint64_t number, bool has_asked)
{
	struct space *s = &q->space[stage];
	uint64_t top = s->got.n > 0 ? s->got.p[s->got.n - 1].to : 0;
	bool odd = number != top && top > 0;

	spans_add(&s->got, number, number + 1);
	if (number >= top)
		s->top_at = q->now;
	if (s->got.n > 2 * RANGES) {
		s->floor = s->got.p[0].to;
		spans_cut(&s->got, 0, 1);
	}
	if (!has_asked)
		return;
	s->owes++;
	if (stage != TLS_OPEN || odd)
		s->ack_at = q->now;		/* It waits for that. */
	else if (s->owes >= 2)
		s->ack_at = q->now;
	else if (s->ack_at == 0)
		s->ack_at = q->now + ACK_DELAY;
}

/* One of a stage whose keys are there. at is where the number is. */
static void
packet_read(struct quic *q, int stage, uint8_t *p, size_t at, size_t n)
{
	struct space *s = &q->space[stage];
	uint8_t mask[5], nonce[12];
	struct bytes b;
	uint64_t number;
	bool has_asked = false, good;
	int size, i;

	if (n < at + 4 + TAG)
		return;
	aead_mask(&s->hide_in, p + at + 4, mask);
	p[0] ^= mask[0] & (stage == TLS_OPEN ? 0x1f : 0x0f);
	size = (p[0] & 3) + 1;
	for (i = 0; i < size; i++)
		p[at + (size_t)i] ^= mask[1 + i];
	number = number_whole(s->got.n > 0 ? s->got.p[s->got.n - 1].to : 0,
	    number16(p + at, size), 8 * size);
	at += (size_t)size;
	if (n < at + TAG)
		return;
	if (stage == TLS_OPEN)
		good = open_last(q, p, at, n - at, number);
	else {
		nonce_of(&s->in, number, nonce);
		good = aead_open(&s->in.aead, nonce, p, at, p + at, n - at, p +
		    at);
	}
	if (!good) {
		if (++q->wrong > WRONG_MOST)
			fail(q, AEAD_ERROR,
			    "too much was changed on the way");
		return;
	}
	if (p[0] & (stage == TLS_OPEN ? 0x18 : 0x0c)) {
		fail(q, VIOLATION, "it sent something broken");
		return;
	}
	if (number < s->floor || spans_has(&s->got, number))
		return;
	q->heard_any = true;
	q->heard = q->now;
	q->first_asked = 0;

	b = (struct bytes){ p + at, n - at - TAG, false };
	if (b.n == 0) {
		fail(q, VIOLATION, "it sent something broken");
		return;
	}
	while (b.n > 0 && !quic_over(q)) {
		uint64_t type = get_var(&b);

		has_asked = has_asked || asks(type);
		if (b.bad)
			fail(q, FRAME_ERROR, "it sent something broken");
		else
			frame_read(q, stage, type, &b);
	}
	if (!q->space[stage].gone)
		packet_got(q, stage, number, has_asked);
}

/* The server wants to see first that we get what's sent to us. */
static void
retry_read(struct quic *q, const uint8_t *p, size_t n, size_t at,
    const uint8_t *id, size_t id_n)
{
	static const uint8_t key[16] = { 0xbe, 0x0c, 0x69, 0x0b, 0x9f, 0x66,
	    0x57, 0x5a, 0x1d, 0x76, 0x6b, 0x54, 0xe3, 0x68, 0xc8, 0x4e },
	    nonce[12] = { 0x46, 0x15, 0x99, 0xd3, 0x5d, 0x63, 0x2b, 0xf2, 0x23,
	    0x98, 0x25, 0xbb };
	struct space *s = &q->space[0];
	struct buf all = { 0 };
	struct aead a;
	struct sent *e;
	uint8_t none[1];
	bool ok;

	if (q->heard_any || q->retried || n < at + TAG + 1)
		return;
	buf_char(&all, (char)q->first_n);
	buf_add(&all, q->first_id, q->first_n);
	buf_add(&all, p, n - TAG);
	aead_start(&a, AES_128_GCM, key);
	ok = aead_open(&a, nonce, all.p, all.n, p + n - TAG, TAG, none);
	buf_free(&all);
	if (!ok)
		return;
	q->retried = true;
	memcpy(q->retry_id, id, id_n);
	q->retry_n = (uint8_t)id_n;
	memcpy(q->ids[0].p, id, id_n);
	q->ids[0].n = (uint8_t)id_n;
	buf_add(&q->token, p + at, n - TAG - at);
	first_keys(q, id, id_n);
	while ((e = s->first) != NULL) {
		s->first = e->next;
		q->flight -= e->size;
		for (int i = 0; i < e->n; i++)
			part_lost(q, 0, &e->part[i]);
		free(e);
	}
	s->last = &s->first;
	q->tries = 0;
}

static void
versions_read(struct quic *q, const uint8_t *p, size_t n)
{
	if (q->heard_any || q->retried)
		return;
	for (; n >= 4; p += 4, n -= 4)
		if (number16(p, 4) == 1)
			return;		/* So this can't be meant. */
	q->dead = true;
	q->why = "it only speaks another version";
}

static void
later_add(struct quic *q, const uint8_t *p, size_t n)
{
	if (q->later_n == LATER)
		return;
	q->later[q->later_n].p = xmalloc(n);
	memcpy(q->later[q->later_n].p, p, n);
	q->later[q->later_n++].n = n;
}

/* One packet of what may be several. Returns how long it is, or 0 if the rest
 * is of no use. */
static size_t
packet_take(struct quic *q, uint8_t *p, size_t n)
{
	struct bytes b = { p + 1, n - 1, false };
	const uint8_t *id, *version, *to;
	size_t id_n, to_n, at;
	uint64_t size;
	int type, stage;

	if (!(p[0] & 0x80)) {
		/* With nothing that says for whom it is: we said that it's
		 * all for us. */
		struct space *s = &q->space[TLS_OPEN];
		uint8_t end[16];
		bool tail = n >= 21;

		if (!(p[0] & 0x40))
			return 0;
		if (!s->in_on) {
			later_add(q, p, n);
			return 0;
		}
		if (tail)
			memcpy(end, p + n - 16, 16);
		size = q->wrong;
		packet_read(q, TLS_OPEN, p, 1, n);
		/* It lost its memory, and proves that it's still itself. */
		for (int i = 0; tail && q->wrong != size && i < IDS; i++)
			if (q->ids[i].on && q->ids[i].has_token &&
			    same_secret(q->ids[i].token, end, 16)) {
				q->dead = true;
				q->why = "it doesn't know us any more";
			}
		return 0;
	}
	version = get_bytes(&b, 4);
	to_n = (size_t)number16(get_bytes(&b, 1), b.bad ? 0 : 1);
	to = get_bytes(&b, to_n);
	id_n = (size_t)number16(get_bytes(&b, 1), b.bad ? 0 : 1);
	id = get_bytes(&b, id_n);
	(void)to;
	if (b.bad || to_n != 0)
		return 0;
	if (number16(version, 4) == 0) {
		versions_read(q, b.p, b.n);
		return 0;
	}
	if (number16(version, 4) != 1 || id_n > 20 || !(p[0] & 0x40))
		return 0;
	type = p[0] >> 4 & 3;
	if (type == 3) {
		retry_read(q, p, n, (size_t)(b.p - p), id, id_n);
		return 0;
	}
	if (type == 0) {
		size = get_var(&b);
		get_bytes(&b, size);
		if (size != 0)
			b.bad = true;
	}
	size = get_var(&b);
	at = (size_t)(b.p - p);
	if (b.bad || size > b.n)
		return 0;
	n = at + (size_t)size;
	if (type == 1)
		return n;
	stage = type == 0 ? TLS_HELLO : TLS_HANDSHAKE;
	if (q->space[stage].gone)
		return n;
	/* From its first packet on, it's called as it wants to be. */
	if (q->heard_any && (id_n != q->ids[0].n || memcmp(id, q->ids[0].p,
	    id_n) != 0))
		return n;
	if (!q->space[stage].in_on) {
		later_add(q, p, n);
		return n;
	}
	if (!q->heard_any) {
		uint8_t name[20];

		memcpy(name, id, id_n);
		packet_read(q, stage, p, at, n);
		if (q->heard_any) {
			memcpy(q->ids[0].p, name, id_n);
			q->ids[0].n = (uint8_t)id_n;
		}
	} else
		packet_read(q, stage, p, at, n);
	return n;
}

static void
later_read(struct quic *q)
{
	int n = q->later_n, i;
	struct { uint8_t *p; size_t n; } old[LATER];

	memcpy(old, q->later, sizeof(old));
	q->later_n = 0;
	for (i = 0; i < n; i++) {
		if (!quic_over(q))
			packet_take(q, old[i].p, old[i].n);
		free(old[i].p);
	}
}

void
quic_take(struct quic *q, uint8_t *p, size_t n, int64_t now)
{
	size_t k;

	q->now = now;
	while (n > 0 && !quic_over(q)) {
		k = packet_take(q, p, n);
		if (k == 0)
			break;
		p += k;
		n -= k;
	}
}

/* ---- Packets to send ---- */

struct out {
	uint8_t *p;
	size_t n, most;
	struct part parts[PARTS];
	int parts_n;
	bool asks;
};

static bool
room_for(const struct out *o, size_t n)
{
	return o->most - o->n >= n && o->parts_n < PARTS;
}

static void
put_var(struct out *o, uint64_t v)
{
	o->n += var_put(o->p + o->n, v);
}

static void
put_bytes(struct out *o, const void *p, size_t n)
{
	memcpy(o->p + o->n, p, n);
	o->n += n;
}

static void
put_part(struct out *o, int kind, uint64_t id, uint64_t from, size_t n,
    bool fin)
{
	o->parts[o->parts_n++] = (struct part){ .kind = (uint8_t)kind,
	    .fin = fin, .n = (uint32_t)n, .id = id, .from = from };
	o->asks = true;
}

static void
put_ack(struct quic *q, struct space *s, struct out *o, bool last)
{
	int i = s->got.n - 1, k, n = 0;
	int64_t waited = q->now - s->top_at;

	for (k = i - 1; k >= 0 && s->got.p[k].to > s->known && n < RANGES - 1;
	    k--)
		n++;
	while (n > 0 && o->most - o->n < 24 + 16 * (size_t)n)
		n--;
	put_var(o, ACK);
	put_var(o, s->got.p[i].to - 1);
	put_var(o, last && waited > 0 ? (uint64_t)waited >> 3 : 0);
	put_var(o, (uint64_t)n);
	put_var(o, s->got.p[i].to - 1 - s->got.p[i].from);
	for (; n > 0; n--, i--) {
		const struct span *a = &s->got.p[i], *b = a - 1;

		put_var(o, a->from - b->to - 1);
		put_var(o, b->to - 1 - b->from);
	}
	s->owes = 0;
	s->ack_at = 0;
}

static void
put_crypto(struct space *s, struct out *o)
{
	size_t n;
	uint64_t from;

	while (room_for(o, 40)) {
		n = o->most - o->n - 20;
		if (!give_pick(&s->say, UINT64_MAX, &n, &from))
			break;
		put_var(o, CRYPTO);
		put_var(o, from);
		put_var(o, n);
		put_bytes(o, s->say.b.p + s->say.at + (from - s->say.base), n);
		put_part(o, CRYPTO, 0, from, n, false);
		give_sent(&s->say, from, n);
	}
}

static bool
data_wants(const struct quic *q, const struct quic_stream *s)
{
	size_t n = 1;
	uint64_t from, limit = s->out.next + (q->out_may - q->out);

	return s->writes && !s->reset_say && (give_pick(&s->out, limit <
	    s->may ? limit : s->may, &n, &from) || (s->out.fin &&
	    !s->out.fin_sent && s->out.lost.n == 0 && s->out.next ==
	    give_end(&s->out)));
}

static void
put_data(struct quic *q, struct quic_stream *s, struct out *o)
{
	while (room_for(o, 40) && data_wants(q, s)) {
		size_t n = o->most - o->n - 20;
		uint64_t from, limit = s->out.next + (q->out_may - q->out);
		bool fin;

		if (!give_pick(&s->out, limit < s->may ? limit : s->may, &n,
		    &from)) {
			n = 0;
			from = s->out.next;
		}
		fin = s->out.fin && from + n == give_end(&s->out);
		put_var(o, STREAM | 2 | (from > 0 ? 4 : 0) | fin);
		put_var(o, s->id);
		if (from > 0)
			put_var(o, from);
		put_var(o, n);
		if (n > 0)
			put_bytes(o, s->out.b.p + s->out.at + (from -
			    s->out.base), n);
		put_part(o, STREAM, s->id, from, n, fin);
		if (from + n > s->out.next)
			q->out += from + n - s->out.next;
		give_sent(&s->out, from, n);
		s->out.fin_sent = s->out.fin_sent || fin;
	}
}

/* What's said about a stream */
static void
put_about(struct quic_stream *s, struct out *o)
{
	if (s->reset_say && !s->reset_sent && room_for(o, 28)) {
		put_var(o, RESET);
		put_var(o, s->id);
		put_var(o, s->reset_why);
		put_var(o, s->reset_size);
		put_part(o, RESET, s->id, 0, 0, false);
		s->reset_sent = true;
	}
	if (s->stop_say && room_for(o, 20)) {
		put_var(o, STOP);
		put_var(o, s->id);
		put_var(o, s->stop_why);
		put_part(o, STOP, s->id, 0, 0, false);
		s->stop_say = false;
	}
	if (s->allow_say && !s->dropped && room_for(o, 20)) {
		put_var(o, MAX_STREAM_DATA);
		put_var(o, s->id);
		put_var(o, s->allowed);
		put_part(o, MAX_STREAM_DATA, s->id, 0, 0, false);
		s->allow_say = false;
	}
}

static void
put_all(struct quic *q, struct out *o)
{
	struct quic_stream *s, **p, **end;

	for (; q->echo_n > 0 && room_for(o, 9); q->echo_n--) {
		put_var(o, RESPONSE);
		put_bytes(o, q->echo[q->echo_n - 1], 8);
		o->asks = true;
	}
	for (; q->retire_n > 0 && room_for(o, 10); q->retire_n--) {
		put_var(o, RETIRE);
		put_var(o, q->retire[q->retire_n - 1]);
		put_part(o, RETIRE, q->retire[q->retire_n - 1], 0, 0, false);
	}
	if (q->max_say && room_for(o, 10)) {
		put_var(o, MAX_DATA);
		put_var(o, q->in_may);
		put_part(o, MAX_DATA, 0, 0, 0, false);
		q->max_say = false;
	}
	if (q->max_one_say && room_for(o, 10)) {
		put_var(o, MAX_ONE);
		put_var(o, q->came_may);
		put_part(o, MAX_ONE, 0, 0, 0, false);
		q->max_one_say = false;
	}
	for (s = q->streams; s != NULL; s = s->next)
		put_about(s, o);
	for (p = &q->streams; (s = *p) != NULL; p = &s->next)
		if (data_wants(q, s))
			break;
	if (s == NULL)
		return;
	for (; s != NULL; s = s->next)
		put_data(q, s, o);
	/* The others have their turn first the next time. */
	s = *p;
	if (s->next != NULL) {
		*p = s->next;
		for (end = p; *end != NULL; end = &(*end)->next)
			;
		*end = s;
		s->next = NULL;
	}
}

/* Is there something that has to be acknowledged, and can go now? */
static bool
wants_data(const struct quic *q, int stage)
{
	const struct space *s = &q->space[stage];
	const struct quic_stream *k;
	size_t n = 1;
	uint64_t from;

	if (give_pick(&s->say, UINT64_MAX, &n, &from))
		return true;
	if (stage != TLS_OPEN)
		return false;
	if (q->echo_n > 0 || q->retire_n > 0 || q->max_say || q->max_one_say ||
	    q->ping)
		return true;
	for (k = q->streams; k != NULL; k = k->next)
		if ((k->reset_say && !k->reset_sent) || k->stop_say ||
		    (k->allow_say && !k->dropped) || data_wants(q, k))
			return true;
	return false;
}

static bool
may_send(const struct quic *q)
{
	return q->flight + QUIC_GIVE <= q->window && q->credit >= QUIC_GIVE;
}

static bool
wants(const struct quic *q, int stage)
{
	const struct space *s = &q->space[stage];

	return s->out_on && ((s->ack_at != 0 && s->ack_at <= q->now) ||
	    s->probes > 0 || (may_send(q) && wants_data(q, stage)));
}

/* One packet, up to most bytes. If it would be less than least, it's filled
 * up. */
static size_t
packet_make(struct quic *q, int stage, uint8_t *to, size_t most, size_t least)
{
	struct space *s = &q->space[stage];
	const struct id *id = &q->ids[q->id];
	uint64_t number = s->next, apart = number - s->acked + 1, seen;
	size_t size = apart < 1 << 14 ? 2 : 4, at, length = 0, i;
	struct out o = { .p = to };
	uint8_t nonce[12], mask[5];
	struct sent *e;
	bool filled = false;

	if (most < 64u + (stage == TLS_HELLO ? q->token.n : 0) + id->n)
		return 0;
	if (stage == TLS_OPEN)
		to[0] = (uint8_t)(0x40 | q->phase_out << 2 | (size - 1));
	else {
		to[0] = (uint8_t)(0xc0 | stage << 5 | (size - 1));
		to[1] = to[2] = to[3] = 0;
		to[4] = 1;
		to[5] = id->n;
	}
	o.n = stage == TLS_OPEN ? 1 : 6;
	put_bytes(&o, id->p, id->n);
	if (stage != TLS_OPEN) {
		to[o.n++] = 0;		/* We have no name. */
		if (stage == TLS_HELLO) {
			put_var(&o, q->token.n);
			if (q->token.n > 0)
				put_bytes(&o, q->token.p, q->token.n);
		}
		length = o.n;
		o.n += 2;
	}
	at = o.n;
	for (i = 0; i < size; i++)
		to[o.n++] = (uint8_t)(number >> 8 * (size - 1 - i));
	o.most = most - TAG;
	i = o.n;

	seen = s->got.n > 0 ? s->got.p[s->got.n - 1].to : 0;
	if (s->owes > 0 || s->ack_at != 0)
		put_ack(q, s, &o, stage == TLS_OPEN);
	else
		seen = 0;
	if (may_send(q) || s->probes > 0) {
		put_crypto(s, &o);
		if (stage == TLS_OPEN)
			put_all(q, &o);
		if (!o.asks && (q->ping || s->probes > 0) && room_for(&o, 1)) {
			put_var(&o, PING);
			put_part(&o, PING, 0, 0, 0, false);
		}
		if (stage == TLS_OPEN)
			q->ping = false;
		if (s->probes > 0)
			s->probes--;
	}
	while (o.n - i < 4 || o.n + TAG < least) {
		to[o.n++] = 0;
		filled = true;
	}
	if (stage != TLS_OPEN) {
		to[length] = (uint8_t)(0x40 | (o.n + TAG - at) >> 8);
		to[length + 1] = (uint8_t)(o.n + TAG - at);
	}
	nonce_of(&s->out, number, nonce);
	aead_seal(&s->out.aead, nonce, to, i, to + i, o.n - i, to + i);
	o.n += TAG;
	aead_mask(&s->hide_out, to + at + 4, mask);
	to[0] ^= mask[0] & (stage == TLS_OPEN ? 0x1f : 0x0f);
	for (i = 0; i < size; i++)
		to[at + i] ^= mask[1 + i];
	s->next++;
	if (!o.asks && !filled)
		return o.n;

	e = xmalloc(sizeof(*e) + (size_t)o.parts_n * sizeof(struct part));
	*e = (struct sent){ .number = number, .seen = seen, .at = q->now,
	    .size = (uint32_t)o.n, .asks = o.asks, .n = o.parts_n };
	memcpy(e->part, o.parts, (size_t)o.parts_n * sizeof(struct part));
	*s->last = e;
	s->last = &e->next;
	q->flight += e->size;
	q->credit -= e->size;
	if (o.asks) {
		s->asked_at = q->now;
		if (q->first_asked == 0)
			q->first_asked = q->now;
	}
	return o.n;
}

/* The same packet over and over would tell others what's in it. */
static void
keys_change(struct quic *q)
{
	struct space *s = &q->space[TLS_OPEN];
	struct keys next;

	if (!q->sure || q->phase_in != q->phase_out || q->cipher ==
	    CHACHA20_POLY1305 || s->next - q->key_from < KEY_MOST ||
	    s->acked <= q->key_from)
		return;
	keys_next(q, &next, &s->out);
	s->out = next;
	wipe(&next, sizeof(next));
	q->phase_out = !q->phase_out;
	q->key_from = s->next;
}

/* That it's over, with all keys that the other side may have */
static size_t
closing_make(struct quic *q, uint8_t *to)
{
	size_t n = 0;
	int i;

	for (i = 0; i < 3; i++) {
		struct space *s = &q->space[i];
		struct out o = { .p = to + n };
		bool mine = q->close_mine && i == TLS_OPEN;
		const struct id *id = &q->ids[q->id];
		uint8_t nonce[12], mask[5];
		size_t at, length = 0, head;

		if (!s->out_on || (i != TLS_OPEN && q->sure))
			continue;
		if (i == TLS_OPEN)
			o.p[0] = (uint8_t)(0x41 | q->phase_out << 2);
		else {
			o.p[0] = (uint8_t)(0xc1 | i << 5);
			memcpy(o.p + 1, "\0\0\0\1", 4);
			o.p[5] = id->n;
		}
		o.n = i == TLS_OPEN ? 1 : 6;
		put_bytes(&o, id->p, id->n);
		if (i != TLS_OPEN) {
			o.p[o.n++] = 0;
			if (i == TLS_HELLO) {
				if (q->token.n > 256)
					continue;
				put_var(&o, q->token.n);
				if (q->token.n > 0)
					put_bytes(&o, q->token.p, q->token.n);
			}
			length = o.n;
			o.n += 2;
		}
		at = o.n;
		o.p[o.n++] = (uint8_t)(s->next >> 8);
		o.p[o.n++] = (uint8_t)s->next;
		head = o.n;
		put_var(&o, mine ? CLOSE_MINE : CLOSE);
		put_var(&o, q->close_mine && !mine ? OUR_ERROR :
		    q->close_number);
		if (!mine)
			put_var(&o, 0);
		put_var(&o, 0);
		while (o.n - head < 4 || (i == TLS_HELLO && !q->space[1].out_on
		    && o.n + TAG < QUIC_GIVE) || (i == TLS_HANDSHAKE &&
		    !q->space[2].out_on && n > 0 && n + o.n + TAG <
		    QUIC_GIVE))
			o.p[o.n++] = 0;
		if (i != TLS_OPEN) {
			o.p[length] = (uint8_t)(0x40 | (o.n + TAG - at) >> 8);
			o.p[length + 1] = (uint8_t)(o.n + TAG - at);
		}
		nonce_of(&s->out, s->next++, nonce);
		aead_seal(&s->out.aead, nonce, o.p, head, o.p + head, o.n -
		    head, o.p + head);
		aead_mask(&s->hide_out, o.p + at + 4, mask);
		o.p[0] ^= mask[0] & (i == TLS_OPEN ? 0x1f : 0x0f);
		o.p[at] ^= mask[1];
		o.p[at + 1] ^= mask[2];
		n += o.n + TAG;
	}
	return n;
}

size_t
quic_give(struct quic *q, uint8_t *to, int64_t now)
{
	double speed, most;
	size_t n = 0, k, room;
	bool first = false;
	int i;

	q->now = now;
	if (q->dead)
		return 0;
	if (q->closing) {
		q->dead = true;
		return closing_make(q, to);
	}
	/* Not all that fits at once, but as fast as it gets through */
	speed = 1.25 * (double)q->window / (double)(q->rtt > 0 ? q->rtt : 1);
	most = speed * 2000 > WINDOW_FIRST ? speed * 2000 : WINDOW_FIRST;
	q->credit += speed * (double)(now - q->credit_at);
	if (q->credit > most)
		q->credit = most;
	q->credit_at = now;
	q->pace_until = 0;
	keys_change(q);

	for (i = 0; i < 3; i++) {
		bool more = false;

		if (!wants(q, i))
			continue;
		for (int j = i + 1; j < 3; j++)
			more = more || wants(q, j);
		/* With one of the first stage, it has to be full size. */
		first = first || i == TLS_HELLO;
		room = QUIC_GIVE - n;
		more = more && room > 400;
		k = packet_make(q, i, to + n, first && more ? room - 200 :
		    room, first && !more ? room : 0);
		n += k;
		/* So it can read what comes after the first stage. */
		if (i == TLS_HANDSHAKE && k > 0 && !q->space[0].gone)
			space_drop(q, TLS_HELLO);
		if (k == 0 || !more)
			break;
	}
	if (n == 0) {
		bool more = false;

		for (i = 0; i < 3; i++)
			more = more || (q->space[i].out_on && wants_data(q,
			    i));
		q->full = more && q->flight + QUIC_GIVE > q->window;
		if (more && !q->full && q->credit < QUIC_GIVE)
			q->pace_until = now + 1 + (int64_t)((QUIC_GIVE -
			    q->credit) / speed);
		if (more && !q->full)
			q->full = q->flight * 2 > q->window;
	}
	return n;
}

/* ---- Time ---- */

/* When something has to be sent again, or at least a probe */
static int64_t
probe_at(const struct quic *q, int *stage)
{
	int64_t at = INT64_MAX, t, wait = probe_time(q) << (q->tries < 10 ?
	    q->tries : 10);
	int i;

	for (i = 0; i < 3; i++) {
		const struct space *s = &q->space[i];
		const struct sent *e;

		for (e = s->first; e != NULL && !e->asks; e = e->next)
			;
		if (e == NULL || (i == TLS_OPEN && !q->sure && !q->proved))
			continue;
		t = s->asked_at + wait + (i == TLS_OPEN ? q->ack_delay <<
		    (q->tries < 10 ? q->tries : 10) : 0);
		if (t < at) {
			at = t;
			*stage = i;
		}
	}
	/* The server may be waiting for more from us before it sends more. */
	if (at == INT64_MAX && !q->proved && !q->sure) {
		*stage = q->space[1].out_on ? 1 : 0;
		at = (q->heard > q->space[*stage].asked_at ? q->heard :
		    q->space[*stage].asked_at) + wait;
	}
	return at;
}

static int64_t
idle_at(const struct quic *q)
{
	int64_t from = q->first_asked > q->heard ? q->first_asked : q->heard,
	    least = 3 * probe_time(q);

	return from + (q->idle > least ? q->idle : least);
}

int64_t
quic_when(const struct quic *q)
{
	int64_t at, t;
	int i, stage;

	if (q->dead)
		return INT64_MAX;
	at = probe_at(q, &stage);
	if ((t = idle_at(q)) < at)
		at = t;
	for (i = 0; i < 3; i++) {
		if (q->space[i].lost_at != 0 && q->space[i].lost_at < at)
			at = q->space[i].lost_at;
		if (q->space[i].ack_at != 0 && q->space[i].out_on &&
		    q->space[i].ack_at < at)
			at = q->space[i].ack_at;
	}
	if (q->pace_until != 0 && q->pace_until < at)
		at = q->pace_until;
	return at;
}

void
quic_tick(struct quic *q, int64_t now)
{
	struct sent *e;
	bool late = false;
	int i, n, stage = 0;

	q->now = now;
	if (q->dead)
		return;
	if (q->old_on && now > q->old_until) {
		q->old_on = false;
		wipe(&q->in_old, sizeof(q->in_old));
	}
	if (now >= idle_at(q)) {	/* without a word: nobody is there */
		q->dead = true;
		q->why = "it doesn't answer";
		return;
	}
	for (i = 0; i < 3; i++)
		if (q->space[i].lost_at != 0 && q->space[i].lost_at <= now) {
			lost_find(q, i, false);
			late = true;
		}
	if (late || now < probe_at(q, &stage))
		return;
	/* No answer at all. Send the oldest again, whatever the window. */
	q->space[stage].probes = 2;
	n = 0;
	for (e = q->space[stage].first; e != NULL && n < 2; e = e->next)
		if (e->asks) {
			for (i = 0; i < e->n; i++)
				part_lost(q, stage, &e->part[i]);
			n++;
		}
	q->space[stage].asked_at = now;
	q->tries++;
}

void
quic_ping(struct quic *q)
{
	q->ping = true;
}

int64_t
quic_silent(const struct quic *q, int64_t now)
{
	return q->first_asked != 0 ? now - q->first_asked : 0;
}

/* ---- For TLS ---- */

void
quic_say(struct quic *q, int stage, const uint8_t *p, size_t n)
{
	buf_add(&q->space[stage].say.b, p, n);
}

size_t
quic_hear(struct quic *q, int stage, uint8_t *to, size_t n)
{
	struct gather *g = &q->space[stage].hear;
	size_t k = gather_ready(g);

	if (k > n)
		k = n;
	if (k > 0) {
		memcpy(to, g->p + (g->at - g->base), k);
		gather_eat(g, k);
	}
	return k;
}

static void
wish(struct quic *q, int id, uint64_t v)
{
	uint8_t *p = q->wishes + q->wishes_n;

	p[0] = (uint8_t)id;
	p[1] = (uint8_t)var_size(v);
	q->wishes_n += 2 + var_put(p + 2, v);
}

const uint8_t *
quic_wishes(struct quic *q, size_t *n)
{
	*n = q->wishes_n;
	return q->wishes;
}

bool
quic_heard_wishes(struct quic *q, const uint8_t *p, size_t n)
{
	struct bytes b = { p, n, false }, v;
	uint32_t seen = 0;
	uint64_t id, size, x;
	struct id *other = &q->ids[1];

	while (b.n > 0) {
		id = get_var(&b);
		size = get_var(&b);
		v = (struct bytes){ get_bytes(&b, size), (size_t)size, false };
		if (b.bad)
			return false;
		if (id > 0x10)
			continue;
		if (seen >> id & 1)
			return false;
		seen |= 1u << id;
		switch (id) {
		case 0:
			if (size != q->first_n || memcmp(v.p, q->first_id,
			    size) != 0)
				return false;
			continue;
		case 2:
			if (size != 16)
				return false;
			memcpy(q->ids[0].token, v.p, 16);
			q->ids[0].has_token = true;
			continue;
		case 12:
			if (size != 0)
				return false;
			continue;
		case 13:	/* another address, and a name that's for it */
			if (size < 41 || v.p[24] < 1 || v.p[24] > 20 || size !=
			    41u + v.p[24] || q->ids[0].n == 0)
				return false;
			*other = (struct id){ .on = true, .has_token = true,
			    .number = 1, .n = v.p[24] };
			memcpy(other->p, v.p + 25, other->n);
			memcpy(other->token, v.p + 25 + other->n, 16);
			continue;
		case 15:
			if (size != q->ids[0].n || memcmp(v.p, q->ids[0].p,
			    size) != 0)
				return false;
			continue;
		case 16:
			if (!q->retried || size != q->retry_n || memcmp(v.p,
			    q->retry_id, size) != 0)
				return false;
			continue;
		}
		x = get_var(&v);
		if (v.bad || v.n != 0)
			return false;
		switch (id) {
		case 1:
			if (x > 0 && x < IDLE_MS)
				q->idle = (int64_t)x * 1000;
			break;
		case 3:
			if (x < QUIC_GIVE)
				return false;
			break;
		case 4:
			q->out_may = x;
			break;
		case 6:
			q->stream_may = x;
			break;
		case 7:
			q->stream_may_one = x;
			break;
		case 8:
		case 9:
			if (x > (uint64_t)1 << 60)
				return false;
			*(id == 8 ? &q->both_may : &q->one_may) = x;
			break;
		case 10:
			if (x > 20)
				return false;
			q->ack_shift = (int)x;
			break;
		case 11:
			if (x >= 1 << 14)
				return false;
			q->ack_delay = (int64_t)x * 1000;
			break;
		case 14:
			if (x < 2)
				return false;
			break;
		}
	}
	/* Who it says it is has to be what's been in its packets. */
	return (seen & 1) && (seen >> 15 & 1) && (seen >> 16 & 1) ==
	    q->retried;
}

/* ---- Its beginning and its end ---- */

struct quic *
quic_new(uint32_t window, uint32_t all, int64_t now)
{
	struct quic *q = xcalloc(1, sizeof(*q));
	int i;

	q->now = q->heard = q->credit_at = now;
	for (i = 0; i < 3; i++)
		q->space[i].last = &q->space[i].first;
	q->rtt = FIRST_RTT;
	q->rtt_var = FIRST_RTT / 2;
	q->ack_delay = ACK_DELAY;
	q->ack_shift = 3;
	q->late_by = 3;
	q->late_eighths = 1;
	q->window = WINDOW_FIRST;
	q->threshold = UINT64_MAX;
	q->credit = WINDOW_FIRST;
	q->idle = (int64_t)IDLE_MS * 1000;
	q->window_in = window;
	q->window_all = all;
	q->in_may = all;
	q->came_may = STREAMS_IN;

	q->first_n = 8;
	random_bytes(q->first_id, q->first_n);
	q->ids[0].on = true;
	q->ids[0].n = q->first_n;
	memcpy(q->ids[0].p, q->first_id, q->first_n);
	first_keys(q, q->first_id, q->first_n);

	wish(q, 1, IDLE_MS);
	wish(q, 3, QUIC_TAKE);
	wish(q, 4, all);
	wish(q, 5, window);
	wish(q, 7, window);
	wish(q, 9, STREAMS_IN);
	q->wishes[q->wishes_n++] = 12;	/* We don't move. */
	q->wishes[q->wishes_n++] = 0;
	q->wishes[q->wishes_n++] = 15;	/* and have no name */
	q->wishes[q->wishes_n++] = 0;
	return q;
}

void
quic_free(struct quic *q)
{
	struct quic_stream *s;
	int i;

	if (q == NULL)
		return;
	for (i = 0; i < 3; i++)
		space_drop(q, i);
	while ((s = q->streams) != NULL) {
		q->streams = s->next;
		give_free(&s->out);
		gather_free(&s->in);
		free(s);
	}
	while (q->later_n > 0)
		free(q->later[--q->later_n].p);
	buf_free(&q->token);
	wipe(q, sizeof(*q));
	free(q);
}
