/* SPDX-License-Identifier: 0BSD */
#include "h3.h"

#include <sys/socket.h>
#include <netinet/in.h>
#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "cookies.h"
#include "qpack.h"
#include "quic.h"
#include "tls.h"

/* Frames, and streams that go one way */
enum { DATA = 0, HEADERS = 1, CANCEL_PUSH = 3, SETTINGS = 4, PUSH_PROMISE = 5,
	GOAWAY = 7, MAX_PUSH_ID = 13 };
enum { CONTROL = 0, PUSH = 1, PACK = 2, UNPACK = 3, ONE_WAYS,
	UNKNOWN = ONE_WAYS, NOT_SAID };
/* What a frame is when its type isn't read yet */
#define NO_FRAME UINT64_MAX

enum {
	NO_ERROR = 0x100, PROTOCOL_ERROR, INTERNAL_ERROR, CREATION_ERROR,
	CLOSED_CRITICAL, UNEXPECTED, FRAME_ERROR, CALM_DOWN, ID_ERROR,
	SETTINGS_ERROR, MISSING_SETTINGS, REJECTED, CANCELLED, INCOMPLETE,
	MESSAGE_ERROR, CONNECT_ERROR, VERSION_ERROR,
	PACK_ERROR = 0x200, LEARN_ERROR, HEARD_ERROR,
};

enum {
	FRAME_MOST = 64 * 1024,		/* of a kind that's read as a whole */
	BODY_AHEAD = 256 * 1024,	/* of a request */
	AT_ONCE = 64,			/* datagrams */
	CONNECT_MS = 4000, HOPELESS_MS = 1500,
	IDLE_MS = 60000, QUIET_MS = 10000, SILENT_MS = 4000,
	FAR = 24 * 3600 * 1000,
	PAUSE_MS = 5 * 60 * 1000,	/* after it didn't work, and longer */
};

struct stream {
	struct lane l;			/* first, so it's that, too */
	struct stream *next;
	struct h3 *h;
	struct quic_stream *q;		/* or NULL: nobody has asked yet */
	size_t body_at;
	bool sent;
	struct buf block;		/* headers that are half here */
	uint64_t type, left_n;		/* the frame that's being read */
};

/* One that the server has opened */
struct one_way {
	struct one_way *next;
	struct quic_stream *q;
	int kind;
	struct buf in;
};

struct h3 {
	struct road r;
	struct h3 *next;
	char key[300], host[256];
	int port, fd;
	struct quic *q;
	struct tls *tls;
	struct stream *streams;
	struct one_way *ways;
	struct quic_stream *control, *pack, *unpack;
	bool has[ONE_WAYS];		/* the server's */
	bool up, dead, going, set;
	int64_t since, heard;
	struct qpack in, out;
	uint8_t stuck[QUIC_GIVE];	/* a datagram that didn't go yet */
	size_t stuck_n;
};

/* Servers that said they can do it */
struct said {
	struct said *next;
	char key[300];
	int port;
	int64_t until, pause;		/* not before pause, if it isn't 0 */
	int fails;
};

static pthread_mutex_t all_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static struct h3 *all;
static struct said *said;

static int64_t
now_us(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static bool
give_up(struct h3 *h, uint64_t why)
{
	quic_close(h->q, true, why);
	h->dead = true;
	return false;
}

/* ---- Numbers and frames ---- */

static void
var_add(struct buf *b, uint64_t v)
{
	int n = v < 64 ? 1 : v < 16384 ? 2 : v < 1 << 30 ? 4 : 8, i;
	int mark = n == 1 ? 0 : n == 2 ? 1 : n == 4 ? 2 : 3;

	for (i = n - 1; i >= 0; i--)
		buf_char(b, (char)((int)(v >> 8 * i & 255) | (i == n - 1 ?
		    mark << 6 : 0)));
}

/* False if it isn't all there. */
static bool
var_get(const uint8_t **p, const uint8_t *end, uint64_t *v)
{
	int n, i;

	if (*p == end)
		return false;
	n = 1 << (**p >> 6);
	if (end - *p < n)
		return false;
	*v = **p & 63;
	for (i = 1; i < n; i++)
		*v = *v << 8 | (*p)[i];
	*p += n;
	return true;
}

/* ---- Requests ---- */

static void
stream_free(struct stream *s)
{
	struct stream **p;

	for (p = &s->h->streams; *p != s; p = &(*p)->next)
		;
	*p = s->next;
	buf_free(&s->block);
	lane_end(&s->l);
	free(s);
}

/* QUIC does what's left of it. */
static void
stream_drop(struct stream *s, uint64_t why)
{
	struct buf b = { 0 };

	if (s->q == NULL)
		return;
	/* Headers that weren't read may have used what's remembered. */
	if (!s->l.ended && s->h->unpack != NULL) {
		pack_number_write(&b, 0x40, 6, (size_t)quic_id(s->q));
		quic_write(s->h->unpack, b.p, b.n, false);
		buf_free(&b);
	}
	quic_leave(s->q, why);
	s->q = NULL;
}

static void
stream_over(struct stream *s, bool broken, uint64_t why)
{
	if (broken) {
		s->l.broken = true;
		stream_drop(s, why);
	} else
		s->l.ended = true;
	pthread_cond_broadcast(&s->l.came);
}

struct asking {
	struct h3 *h;
	struct qpack_section section;
	struct buf b, say;
};

static void
ask_field(void *with, const char *name, const char *value, bool keep)
{
	struct asking *a = with;

	qpack_write(&a->h->out, &a->section, &a->b, name, value, keep,
	    &a->say);
}

static void
ask_send(struct h3 *h, struct stream *s)
{
	struct asking a = { .h = h };
	struct buf first = { 0 }, head = { 0 };

	lane_ask(&s->l, ask_field, &a);
	qpack_end(&h->out, &a.section, quic_id(s->q), &first);
	if (a.say.n > 0)
		quic_write(h->pack, a.say.p, a.say.n, false);
	var_add(&head, HEADERS);
	var_add(&head, first.n + a.b.n);
	buf_add(&head, first.p, first.n);
	buf_add(&head, a.b.p, a.b.n);
	if (s->l.body_size > 0) {
		var_add(&head, DATA);
		var_add(&head, s->l.body_size);
	}
	s->sent = s->l.body_size == 0;
	quic_write(s->q, head.p, head.n, s->sent);
	buf_free(&a.b);
	buf_free(&a.say);
	buf_free(&first);
	buf_free(&head);
}

static void
body_send(struct stream *s)
{
	size_t n = s->l.body.n - s->body_at, room = quic_waits(s->q);

	room = room < BODY_AHEAD ? BODY_AHEAD - room : 0;
	if (n > room)
		n = room;
	if (n == 0)
		return;
	s->sent = s->body_at + n >= s->l.body_size;
	quic_write(s->q, s->l.body.p + s->body_at, n, s->sent);
	s->body_at += n;
	if (s->sent)
		buf_free(&s->l.body);
}

/* What the ones who ask have left for us */
static void
streams_look(struct h3 *h)
{
	struct stream *s, *next;

	for (s = h->streams; s != NULL; s = next) {
		next = s->next;
		if (s->l.left && (s->q == NULL || s->l.quit || s->l.ended)) {
			stream_drop(s, CANCELLED);
			stream_free(s);
			continue;
		}
		if (s->l.broken)
			continue;
		if (s->q == NULL && s->l.said && !h->going && (s->q =
		    quic_open(h->q, true)) != NULL)
			ask_send(h, s);
		if (s->q == NULL)
			continue;
		if (!s->sent)
			body_send(s);
		if (s->l.owed > LANE_WINDOW / 2 && !s->l.ended) {
			quic_allow(s->q, s->l.owed);
			s->l.owed = 0;
		}
	}
}

/* ---- Answers ---- */

static bool
block_read(struct stream *s)
{
	struct h3 *h = s->h;
	struct answer a = { 0 };
	struct buf b = { 0 };
	bool used, ok = qpack_read(&h->in, (const uint8_t *)s->block.p,
	    s->block.n, answer_field, &a, &used);

	s->block.n = 0;
	if (!ok) {
		buf_free(&a.b);
		return give_up(h, PACK_ERROR);
	}
	if (used) {
		pack_number_write(&b, 0x80, 7, (size_t)quic_id(s->q));
		quic_write(h->unpack, b.p, b.n, false);
		buf_free(&b);
	}
	/* Whether this was the end isn't known yet. */
	if (!lane_hear(&s->l, &a, s->l.answered))
		stream_over(s, true, MESSAGE_ERROR);
	buf_free(&a.b);
	return !s->l.broken;
}

/* All that's there. Nothing of what it uses may be used after it's over. */
static void
answer_read(struct stream *s)
{
	struct h3 *h = s->h;
	const uint8_t *p, *at, *end;
	uint64_t why;
	size_t n, k;

	while (!s->l.broken && !h->dead && (p = quic_ready(s->q, &n)) !=
	    NULL) {
		at = p;
		end = p + n;
		if (s->type == NO_FRAME) {
			uint64_t type, size;

			if (!var_get(&at, end, &type) || !var_get(&at, end,
			    &size)) {
				/* At the end, it stays half. */
				break;
			}
			if (type == CANCEL_PUSH || type == SETTINGS || type ==
			    GOAWAY || type == MAX_PUSH_ID || type == 2 || type
			    == 6 || type == 8 || type == 9 || (type == DATA &&
			    !s->l.answered)) {
				give_up(h, UNEXPECTED);
				return;
			}
			if (type == PUSH_PROMISE) {
				give_up(h, ID_ERROR);	/* We want none. */
				return;
			}
			if (type == HEADERS && size > HEADS_MOST) {
				stream_over(s, true, CALM_DOWN);
				return;
			}
			s->type = type;
			s->left_n = size;
			k = (size_t)(at - p);
			quic_eat(s->q, k);
			quic_allow(s->q, k);
			if (size == 0) {
				s->type = NO_FRAME;
				if (type == HEADERS) {
					give_up(h, PACK_ERROR);
					return;
				}
			}
			continue;
		}
		k = n < s->left_n ? n : (size_t)s->left_n;
		if (s->type == DATA) {
			if (s->l.left)
				quic_allow(s->q, k);
			else {
				buf_add(&s->l.in, p, k);
				pthread_cond_broadcast(&s->l.came);
			}
		} else {
			if (s->type == HEADERS)
				buf_add(&s->block, p, k);
			quic_allow(s->q, k);
		}
		quic_eat(s->q, k);
		s->left_n -= k;
		if (s->left_n > 0)
			continue;
		if (s->type == HEADERS && !block_read(s))
			return;
		s->type = NO_FRAME;
	}
	if (s->l.broken || h->dead)
		return;
	if (quic_broken(s->q, &why)) {
		s->l.refused = why == REJECTED || why == VERSION_ERROR;
		if (why == VERSION_ERROR)
			h->going = true;
		stream_over(s, true, CANCELLED);
	} else if (quic_ended(s->q)) {
		if (!s->l.answered || s->type != NO_FRAME)
			stream_over(s, true, INCOMPLETE);
		else
			stream_over(s, false, 0);
	} else if ((p = quic_ready(s->q, &n)) != NULL && n >= 16)
		stream_over(s, true, FRAME_ERROR);
}

/* ---- What else the server says ---- */

static bool
settings_read(struct h3 *h, const uint8_t *p, const uint8_t *end)
{
	struct buf say = { 0 };
	uint64_t id, v, most = 0;
	uint32_t seen = 0;

	while (p < end) {
		if (!var_get(&p, end, &id) || !var_get(&p, end, &v))
			return give_up(h, FRAME_ERROR);
		if (id > 31)
			continue;
		if ((seen >> id & 1) || (id >= 2 && id <= 5) || id == 0)
			return give_up(h, SETTINGS_ERROR);
		seen |= 1u << id;
		if (id == 1)
			most = v;
	}
	h->set = true;
	qpack_limit(&h->out, most < 1 << 24 ? (size_t)most : 1 << 24, &say);
	if (say.n > 0)
		quic_write(h->pack, say.p, say.n, false);
	buf_free(&say);
	return true;
}

static bool
control_frame(struct h3 *h, uint64_t type, const uint8_t *p, size_t n)
{
	const uint8_t *end = p + n;
	struct stream *s;
	uint64_t id;

	if (!h->set && type != SETTINGS)
		return give_up(h, MISSING_SETTINGS);
	switch (type) {
	case SETTINGS:
		if (h->set)
			return give_up(h, UNEXPECTED);
		return settings_read(h, p, end);
	case GOAWAY:
		if (!var_get(&p, end, &id) || p != end)
			return give_up(h, FRAME_ERROR);
		if (id % 4 != 0)
			return give_up(h, ID_ERROR);
		h->going = true;
		for (s = h->streams; s != NULL; s = s->next)
			if (!s->l.broken && !s->l.ended && (s->q == NULL ||
			    quic_id(s->q) >= id)) {
				s->l.refused = true;
				stream_over(s, true, CANCELLED);
			}
		return true;
	case CANCEL_PUSH:		/* There was never any. */
		return give_up(h, ID_ERROR);
	case DATA:
	case HEADERS:
	case PUSH_PROMISE:
	case MAX_PUSH_ID:
	case 2:
	case 6:
	case 8:
	case 9:
		return give_up(h, UNEXPECTED);
	default:
		return true;
	}
}

static void
buf_drop(struct buf *b, size_t n)
{
	if (n == 0)
		return;
	memmove(b->p, b->p + n, b->n - n);
	b->n -= n;
}

static bool
way_read(struct h3 *h, struct one_way *w)
{
	const uint8_t *p, *at, *end;
	uint64_t type, size, why;
	struct buf b = { 0 };
	size_t n;
	ssize_t k;

	while ((p = quic_ready(w->q, &n)) != NULL) {
		if (w->kind != UNKNOWN)
			buf_add(&w->in, p, n);
		quic_eat(w->q, n);
		quic_allow(w->q, n);
	}
	if (w->kind == NOT_SAID && w->in.n > 0) {
		p = at = (const uint8_t *)w->in.p;
		if (var_get(&at, p + w->in.n, &type)) {
			if (type == PUSH)
				return give_up(h, ID_ERROR);
			w->kind = type < ONE_WAYS ? (int)type : UNKNOWN;
			if (w->kind != UNKNOWN && h->has[w->kind])
				return give_up(h, CREATION_ERROR);
			if (w->kind != UNKNOWN)
				h->has[w->kind] = true;
			buf_drop(&w->in, (size_t)(at - p));
		}
	}
	if (w->kind < ONE_WAYS && (quic_broken(w->q, &why) ||
	    quic_ended(w->q)))
		return give_up(h, CLOSED_CRITICAL);
	if (w->in.n == 0)
		return true;
	p = at = (const uint8_t *)w->in.p;
	end = p + w->in.n;
	switch (w->kind) {
	case CONTROL:
		for (;;) {
			p = at;
			if (!var_get(&at, end, &type) || !var_get(&at, end,
			    &size))
				break;
			if (size > FRAME_MOST)
				return give_up(h, CALM_DOWN);
			if (size > (uint64_t)(end - at))
				break;
			if (!control_frame(h, type, at, (size_t)size))
				return false;
			at += size;
		}
		buf_drop(&w->in, (size_t)(p - (const uint8_t *)w->in.p));
		break;
	case PACK:
		size = h->in.added;
		k = qpack_learn(&h->in, p, w->in.n);
		if (k < 0)
			return give_up(h, LEARN_ERROR);
		if (h->in.added > size) {
			pack_number_write(&b, 0, 6, (size_t)(h->in.added -
			    size));
			quic_write(h->unpack, b.p, b.n, false);
			buf_free(&b);
		}
		buf_drop(&w->in, (size_t)k);
		break;
	case UNPACK:
		k = qpack_heard(&h->out, p, w->in.n);
		if (k < 0)
			return give_up(h, HEARD_ERROR);
		buf_drop(&w->in, (size_t)k);
		break;
	}
	return w->in.n <= 2 * FRAME_MOST || give_up(h, CALM_DOWN);
}

static void
came_look(struct h3 *h)
{
	struct quic_stream *q;
	struct one_way *w, **p;
	struct stream *s, *next;
	uint64_t why;

	while ((q = quic_came(h->q)) != NULL) {
		w = xcalloc(1, sizeof(*w));
		w->q = q;
		w->kind = NOT_SAID;
		w->next = h->ways;
		h->ways = w;
	}
	/* First of all, what headers may need */
	for (p = &h->ways; (w = *p) != NULL && !h->dead;) {
		if (!way_read(h, w))
			return;
		if (w->kind >= ONE_WAYS && (w->kind == UNKNOWN ||
		    quic_broken(w->q, &why) || quic_ended(w->q))) {
			quic_leave(w->q, CREATION_ERROR);
			buf_free(&w->in);
			*p = w->next;
			free(w);
		} else
			p = &w->next;
	}
	for (s = h->streams; s != NULL && !h->dead; s = next) {
		next = s->next;
		if (s->q != NULL && !s->l.ended && !s->l.broken)
			answer_read(s);
	}
}

/* ---- The socket ---- */

/* As many datagrams as there are */
static void
take(struct h3 *h)
{
	uint8_t in[QUIC_TAKE];
	ssize_t n;
	int i;

	for (i = 0; i < AT_ONCE; i++) {
		n = recv(h->fd, in, sizeof(in), MSG_DONTWAIT);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0) {
			/* Anybody can say that nobody is there, but at the
			 * start there's nothing to lose. */
			if (errno == ECONNREFUSED && !h->up)
				h->dead = true;
			break;
		}
		h->heard = now_ms();
		quic_take(h->q, in, (size_t)n, now_us());
	}
}

static bool
send_one(struct h3 *h)
{
	while (send(h->fd, h->stuck, h->stuck_n, MSG_DONTWAIT | MSG_NOSIGNAL) <
	    0) {
		if (errno == EINTR)
			continue;
		if (errno == EAGAIN || errno == EWOULDBLOCK || errno ==
		    ENOBUFS)
			return false;
		break;			/* It's lost, as any can be. */
	}
	h->stuck_n = 0;
	return true;
}

static void
give(struct h3 *h)
{
	if (h->stuck_n > 0 && !send_one(h))
		return;
	while ((h->stuck_n = quic_give(h->q, h->stuck, now_us())) > 0)
		if (!send_one(h))
			return;
}

/* Until something comes or has to be done. locked: others may leave something
 * for us meanwhile. */
static void
wait_for(struct h3 *h, bool locked)
{
	struct pollfd f[2] = { { .fd = h->fd, .events = POLLIN },
	    { .fd = h->r.wake[0], .events = POLLIN } };
	int64_t us = quic_when(h->q);
	struct timespec t;
	char some[64];

	us = us == INT64_MAX ? 1000000 : us - now_us();
	if (us < 0)
		us = 0;
	if (us > 1000000)
		us = 1000000;
	if (h->stuck_n > 0) {
		f[0].events |= POLLOUT;
		if (us < 1000)
			us = 1000;
	}
	t.tv_sec = us / 1000000;
	t.tv_nsec = us % 1000000 * 1000;
	if (locked)
		pthread_mutex_unlock(&h->r.m);
	ppoll(f, 2, &t, NULL);
	while (f[1].revents != 0 && read(h->r.wake[0], some, sizeof(some)) ==
	    (ssize_t)sizeof(some))
		;
	if (locked)
		pthread_mutex_lock(&h->r.m);
	if (f[0].revents != 0)
		take(h);
	quic_tick(h->q, now_us());
}

/* ---- The handshake ---- */

static bool
tls_say(void *with, int stage, const uint8_t *p, size_t n)
{
	struct h3 *h = with;

	quic_say(h->q, stage, p, n);
	return true;
}

static ssize_t
tls_hear(void *with, int stage, uint8_t *to, size_t n)
{
	struct h3 *h = with;
	size_t k;

	for (;;) {
		if ((k = quic_hear(h->q, stage, to, n)) > 0)
			return (ssize_t)k;
		give(h);
		if (h->dead || quic_over(h->q) || now_ms() - h->since >
		    (h->heard == 0 ? HOPELESS_MS : CONNECT_MS))
			return -1;
		wait_for(h, false);
	}
}

static void
tls_secret(void *with, int stage, bool mine, enum cipher cipher, int hash,
    const uint8_t *secret)
{
	struct h3 *h = with;

	quic_secret(h->q, stage, mine, cipher, hash, secret);
}

static bool
tls_wishes(void *with, const uint8_t *p, size_t n)
{
	struct h3 *h = with;

	return quic_heard_wishes(h->q, p, n);
}

static void
tls_stop(void *with, int alert)
{
	struct h3 *h = with;

	quic_close(h->q, false, 0x100 | (uint64_t)alert);
}

static const struct tls_apart apart = { tls_say, tls_hear, tls_secret,
    tls_wishes, tls_stop };

static int
dial(const struct addrinfo *a)
{
	int fd = socket(a->ai_family, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK,
	    0), most = 4 << 20, no = 1;

	if (fd < 0)
		return -1;
	if (connect(fd, a->ai_addr, a->ai_addrlen) != 0) {
		close(fd);
		return -1;
	}
	setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &most, sizeof(most));
	setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &most, sizeof(most));
	/* Nobody on the way may cut it in two. */
#ifdef IP_MTU_DISCOVER
	no = IP_PMTUDISC_DO;
	setsockopt(fd, IPPROTO_IP, IP_MTU_DISCOVER, &no, sizeof(no));
#ifdef IPV6_MTU_DISCOVER
	setsockopt(fd, IPPROTO_IPV6, IPV6_MTU_DISCOVER, &no, sizeof(no));
#endif
#elif defined(IP_DONTFRAG)
	setsockopt(fd, IPPROTO_IP, IP_DONTFRAG, &no, sizeof(no));
#endif
	(void)no;
	return fd;
}

/* One try, with one address */
static bool
meet(struct h3 *h, const struct addrinfo *a)
{
	static const struct tls_way none;
	static const uint8_t wishes[] = { SETTINGS, 8, 1, 0x50, 0x00, 6, 0x80,
	    HEADS_MOST >> 16, HEADS_MOST >> 8 & 255, HEADS_MOST & 255 };
	const uint8_t *p;
	size_t n;

	h->fd = dial(a);
	if (h->fd < 0)
		return false;
	h->dead = false;
	h->heard = 0;
	h->since = now_ms();
	h->q = quic_new(LANE_WINDOW, ROAD_WINDOW, now_us());
	h->tls = tls_new(h->host, &none);
	p = quic_wishes(h->q, &n);
	tls_part(h->tls, &apart, p, n);
	if (tls_connect(h->tls, h) &&
	    (h->control = quic_open(h->q, false)) != NULL &&
	    (h->pack = quic_open(h->q, false)) != NULL &&
	    (h->unpack = quic_open(h->q, false)) != NULL) {
		quic_write(h->control, "\0", 1, false);
		quic_write(h->control, wishes, sizeof(wishes), false);
		quic_write(h->pack, "\2", 1, false);
		quic_write(h->unpack, "\3", 1, false);
		tls_free(h->tls);
		h->tls = NULL;
		return true;
	}
	quic_close(h->q, false, 0);
	give(h);
	tls_free(h->tls);
	h->tls = NULL;
	quic_free(h->q);
	h->q = NULL;
	close(h->fd);
	h->fd = -1;
	return false;
}

static bool
connect_any(struct h3 *h)
{
	struct addrinfo hints = { .ai_socktype = SOCK_DGRAM,
	    .ai_family = AF_UNSPEC }, *list, *a;
	char number[16];
	bool ok = false;
	int i = 0;

	snprintf(number, sizeof(number), "%d", h->port);
	if (getaddrinfo(h->host, number, &hints, &list) != 0)
		return false;
	for (a = list; a != NULL && !ok && i < 3; a = a->ai_next, i++)
		ok = meet(h, a);
	freeaddrinfo(list);
	return ok;
}

/* ---- Its thread ---- */

static void
host_of(char name[256], const char *key)
{
	const char *p = strchr(key, ' ');

	snprintf(name, 256, "%.*s", p != NULL ? (int)strcspn(p + 1, " ") : 0,
	    p != NULL ? p + 1 : "");
}

static struct said *
said_by(const char *key)
{
	struct said *k;

	for (k = said; k != NULL; k = k->next)
		if (strcmp(k->key, key) == 0)
			break;
	return k;
}

/* How it went, so that it isn't tried over and over when it can't work */
static void
went(const char *key, bool well)
{
	struct said *k = said_by(key);

	if (k == NULL)
		return;
	if (well) {
		k->fails = 0;
		k->pause = 0;
		return;
	}
	if (k->fails < 8)
		k->fails++;
	k->pause = now_ms() + ((int64_t)PAUSE_MS << (k->fails - 1));
}

static void
out_of_list(struct h3 *h)
{
	struct h3 **p;

	for (p = &all; *p != h; p = &(*p)->next)
		;
	*p = h->next;
}

static void
h3_free(struct h3 *h)
{
	struct one_way *w;

	while ((w = h->ways) != NULL) {
		h->ways = w->next;
		buf_free(&w->in);
		free(w);
	}
	quic_free(h->q);
	tls_free(h->tls);
	if (h->fd >= 0)
		close(h->fd);
	qpack_free(&h->in);
	qpack_free(&h->out);
	road_end(&h->r);
	free(h);
}

/* Is there still somebody at the other end? */
static void
listen_for(struct h3 *h)
{
	struct stream *s;

	for (s = h->streams; s != NULL; s = s->next)
		if (s->q != NULL && !s->l.ended && !s->l.broken)
			break;
	if (s != NULL && quic_silent(h->q, now_us()) > (int64_t)SILENT_MS *
	    1000)
		h->dead = true;
	else if (s != NULL && now_ms() - h->heard > QUIET_MS)
		quic_ping(h->q);
}

static void
work(struct h3 *h)
{
	struct stream *s, *next;
	bool gone = false, silent = false;

	pthread_mutex_lock(&h->r.m);
	while (!h->dead) {
		came_look(h);
		streams_look(h);
		listen_for(h);
		silent = h->dead;
		give(h);
		if (quic_over(h->q))
			h->dead = true;
		if (h->dead)
			break;
		if (h->streams != NULL)
			h->since = now_ms();
		else if (h->going || now_ms() - h->since > IDLE_MS) {
			/* Not while somebody is about to ask for more */
			pthread_mutex_unlock(&h->r.m);
			pthread_mutex_lock(&all_lock);
			pthread_mutex_lock(&h->r.m);
			if (h->streams == NULL) {
				out_of_list(h);
				gone = true;
				give_up(h, NO_ERROR);
				give(h);
			}
			pthread_mutex_unlock(&all_lock);
			if (gone)
				break;
			continue;
		}
		wait_for(h, true);
	}
	if (!gone) {
		quic_close(h->q, true, NO_ERROR);
		give(h);
	}
	pthread_mutex_unlock(&h->r.m);
	if (!gone) {
		pthread_mutex_lock(&all_lock);
		out_of_list(h);
		if (silent)
			went(h->key, false);
		pthread_mutex_unlock(&all_lock);
	}

	/* Nobody can come any more, but some may still be here. */
	pthread_mutex_lock(&h->r.m);
	for (s = h->streams; s != NULL; s = s->next) {
		if (s->q == NULL && !s->l.ended)
			s->l.refused = true;
		if (!s->l.ended && !s->l.broken)
			stream_over(s, true, CANCELLED);
	}
	while (h->streams != NULL) {
		char c;

		for (s = h->streams; s != NULL; s = next) {
			next = s->next;
			if (s->l.left)
				stream_free(s);
		}
		if (h->streams == NULL)
			break;
		pthread_mutex_unlock(&h->r.m);
		poll(&(struct pollfd){ .fd = h->r.wake[0], .events = POLLIN },
		    1, 1000);
		if (read(h->r.wake[0], &c, 1) < 0)
			errno = 0;
		pthread_mutex_lock(&h->r.m);
	}
	pthread_mutex_unlock(&h->r.m);
}

static void *
run(void *arg)
{
	struct h3 *h = arg;
	bool ok = connect_any(h);

	pthread_mutex_lock(&all_lock);
	went(h->key, ok);
	h->up = ok;
	h->since = now_ms();
	if (!ok)
		out_of_list(h);
	pthread_cond_broadcast(&changed);
	pthread_mutex_unlock(&all_lock);
	if (ok)
		work(h);
	h3_free(h);
	return NULL;
}

/* ---- For net.c ---- */

/* With all_lock */
static void
start(const struct said *k)
{
	struct h3 *h = xcalloc(1, sizeof(*h));
	pthread_attr_t how;
	pthread_t t;

	h->fd = -1;
	h->port = k->port;
	snprintf(h->key, sizeof(h->key), "%s", k->key);
	host_of(h->host, k->key);
	if (!road_start(&h->r)) {
		h3_free(h);
		return;
	}
	h->next = all;
	all = h;
	pthread_attr_init(&how);
	pthread_attr_setdetachstate(&how, PTHREAD_CREATE_DETACHED);
	pthread_attr_setstacksize(&how, 1 << 18);
	if (pthread_create(&t, &how, run, h) != 0) {
		out_of_list(h);
		h3_free(h);
	}
	pthread_attr_destroy(&how);
}

static struct conn *
one_more(struct h3 *h, const char *key)
{
	struct stream *s, **end;
	struct conn *c = NULL;

	pthread_mutex_lock(&h->r.m);
	if (!h->dead && !h->going) {
		s = xcalloc(1, sizeof(*s));
		s->h = h;
		s->type = NO_FRAME;
		lane_start(&s->l, &h->r);
		for (end = &h->streams; *end != NULL; end = &(*end)->next)
			;
		*end = s;
		c = lane_conn(&s->l, key);
	}
	pthread_mutex_unlock(&h->r.m);
	return c;
}

struct conn *
h3_more(const char *key, struct request *r, int ms)
{
	int64_t end = now_ms() + ms;
	struct conn *c = NULL;
	struct said *k;
	struct h3 *h;

	pthread_mutex_lock(&all_lock);
	for (;;) {
		bool coming = false;

		for (h = all; h != NULL && c == NULL; h = h->next)
			if (strcmp(h->key, key) == 0) {
				if (h->up)
					c = one_more(h, key);
				else
					coming = true;
			}
		if (c != NULL)
			break;
		k = said_by(key);
		if (k != NULL && k->until < now_ms())
			k = NULL;
		if (!coming && k != NULL && k->pause < now_ms()) {
			start(k);
			coming = all != NULL;
		}
		if (!coming || r->stop || now_ms() >= end)
			break;
		{
			struct timespec t;

			clock_gettime(CLOCK_REALTIME, &t);
			t.tv_nsec += 50000000;
			if (t.tv_nsec >= 1000000000) {
				t.tv_nsec -= 1000000000;
				t.tv_sec++;
			}
			pthread_cond_timedwait(&changed, &all_lock, &t);
		}
	}
	pthread_mutex_unlock(&all_lock);
	return c;
}

/* Like: h3=":443"; ma=86400, h3-29=":443"; ma=86400. Only the same host: no
 * other one is asked for what belongs to this one. */
static int
port_of(const char *v, const struct url *u, int64_t *ms)
{
	*ms = FAR;
	while (*v != '\0') {
		const char *end = v, *p, *q;
		bool in = false;
		int port = 0;

		for (; *end != '\0' && (in || *end != ','); end++)
			if (*end == '"')
				in = !in;
		v += strspn(v, " \t");
		if (starts(v, "h3=\"")) {
			p = v + 4;
			q = strchr(p, ':');
			while (q != NULL && strchr(q + 1, ':') != NULL &&
			    strchr(q + 1, ':') < strchr(p, '"'))
				q = strchr(q + 1, ':');
			if (q != NULL && strchr(p, '"') > q && (q == p ||
			    same_n(p, (size_t)(q - p), u->host)))
				port = atoi(q + 1);
			if ((p = strstr(v, "ma=")) != NULL && p < end) {
				long long s = strtoll(p + 3, NULL, 10);

				*ms = s < 0 ? 0 : s > 30 * 86400 ? (int64_t)30
				    * 86400 * 1000 : (int64_t)s * 1000;
			}
		}
		/* A port that anybody may open can't speak for one that only
		 * the owner may. */
		if (port > 0 && port < 65536 && (port < 1024 || u->port >=
		    1024))
			return port;
		v = *end == ',' ? end + 1 : end;
	}
	return 0;
}

static void
said_free(struct said **p)
{
	struct said *k = *p;

	*p = k->next;
	free(k);
}

void
h3_heard(const char *key, const struct url *u, const char *value)
{
	struct said *k, **p;
	int64_t ms;
	int port = port_of(value, u, &ms), n = 0;

	pthread_mutex_lock(&all_lock);
	k = said_by(key);
	if (port == 0 || ms == 0) {
		if (k != NULL)
			k->until = 0;
	} else {
		if (k == NULL) {
			k = xcalloc(1, sizeof(*k));
			snprintf(k->key, sizeof(k->key), "%s", key);
			k->next = said;
			said = k;
			for (p = &said; *p != NULL;)
				if (++n > 500)
					said_free(p);
				else
					p = &(*p)->next;
		}
		k->port = port;
		k->until = now_ms() + ms;
	}
	pthread_mutex_unlock(&all_lock);
}

void
h3_forget(const char *host)
{
	struct said **p;
	char name[256];

	pthread_mutex_lock(&all_lock);
	for (p = &said; *p != NULL;) {
		host_of(name, (*p)->key);
		if (host == NULL || strcmp(site_of(name), site_of(host)) == 0)
			said_free(p);
		else
			p = &(*p)->next;
	}
	pthread_mutex_unlock(&all_lock);
}
