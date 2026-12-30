/* SPDX-License-Identifier: 0BSD */
#include "cookies.h"
#include "crypto.h"
#include "netint.h"
#include "sock.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum {
	ONE_MOST = 64 << 20,		/* bytes in a message */
	QUEUE_MOST = 128 << 20,		/* that the other side doesn't take */
	WAIT_END = 5000,		/* ms for the other side to agree */
	MORE = 0, TEXT = 1, BYTES = 2, END = 8, PING = 9, PONG = 10,
};

struct part {
	struct part *next;
	int kind;
	struct buf data;
};

struct sock {
	int refs;			/* its thread, its owner, what's heard */
	void *who;			/* or NULL: nobody listens */
	int id;
	char *url, *origin, *kinds, *agent, *within;
	bool blind;
	struct request r;		/* only to stop it */
	int wake[2];
	/* What's to be sent */
	struct part *out, **out_end;
	size_t waits;
	bool ending;			/* we have said that it ends */
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct heard *heard, **heard_end = &heard;

static void
release(struct sock *s)
{
	struct part *p;
	bool last;

	pthread_mutex_lock(&lock);
	last = --s->refs == 0;
	pthread_mutex_unlock(&lock);
	if (!last)
		return;
	while ((p = s->out) != NULL) {
		s->out = p->next;
		buf_free(&p->data);
		free(p);
	}
	close(s->wake[0]);
	close(s->wake[1]);
	free(s->url);
	free(s->origin);
	free(s->kinds);
	free(s->agent);
	free(s->within);
	free(s->r.error);
	free(s);
}

static void
say(struct sock *s, int what, const void *p, size_t n, int code, bool clean)
{
	struct heard *h = xcalloc(1, sizeof(*h));

	h->sock = s;
	h->what = what;
	h->code = code;
	h->clean = clean;
	buf_add(&h->data, p, n);
	pthread_mutex_lock(&lock);
	s->refs++;
	*heard_end = h;
	heard_end = &h->next;
	pthread_mutex_unlock(&lock);
	net_wake();
}

struct heard *
sock_next(void)
{
	struct heard *h;

	for (;;) {
		pthread_mutex_lock(&lock);
		h = heard;
		if (h != NULL) {
			heard = h->next;
			if (heard == NULL)
				heard_end = &heard;
			h->who = h->sock->who;
			h->id = h->sock->id;
		}
		pthread_mutex_unlock(&lock);
		if (h == NULL || h->who != NULL)
			return h;
		sock_heard(h);
	}
}

void
sock_heard(struct heard *h)
{
	release(h->sock);
	buf_free(&h->data);
	free(h);
}

/* ---- Saying hello ---- */

/* SHA-1, from FIPS 180-4. It's too weak for secrets, and there are none here:
 * it only shows that the server knows what a WebSocket is. */
static void
sha1(const void *data, size_t n, uint8_t out[20])
{
	uint32_t h[5] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476,
	    0xc3d2e1f0 };
	size_t all = (n + 8) / 64 * 64 + 64, at, i;
	uint8_t *m = xcalloc(1, all);

	memcpy(m, data, n);
	m[n] = 0x80;
	for (i = 0; i < 8; i++)
		m[all - 1 - i] = (uint8_t)((uint64_t)n * 8 >> 8 * i);
	for (at = 0; at < all; at += 64) {
		uint32_t w[80], a = h[0], b = h[1], c = h[2], d = h[3], e =
		    h[4];

		for (i = 0; i < 80; i++) {
			uint32_t f, x;

			if (i < 16)
				w[i] = (uint32_t)m[at + i * 4] << 24 |
				    (uint32_t)m[at + i * 4 + 1] << 16 |
				    (uint32_t)m[at + i * 4 + 2] << 8 |
				    m[at + i * 4 + 3];
			else {
				x = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16];
				w[i] = x << 1 | x >> 31;
			}
			f = i < 20 ? ((b & c) | (~b & d)) + 0x5a827999 : i <
			    40 ? (b ^ c ^ d) + 0x6ed9eba1 : i < 60 ? ((b & c) |
			    (b & d) | (c & d)) + 0x8f1bbcdc : (b ^ c ^ d) +
			    0xca62c1d6;
			x = (a << 5 | a >> 27) + f + e + w[i];
			e = d;
			d = c;
			c = b << 30 | b >> 2;
			b = a;
			a = x;
		}
		h[0] += a;
		h[1] += b;
		h[2] += c;
		h[3] += d;
		h[4] += e;
	}
	for (i = 0; i < 20; i++)
		out[i] = (uint8_t)(h[i / 4] >> (24 - i % 4 * 8));
	free(m);
}

static void
base64(const uint8_t *p, size_t n, char *to)
{
	static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmn"
	    "opqrstuvwxyz0123456789+/";
	size_t i;

	for (i = 0; i < n; i += 3) {
		uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ?
		    (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);

		*to++ = digits[v >> 18];
		*to++ = digits[v >> 12 & 63];
		*to++ = i + 1 < n ? digits[v >> 6 & 63] : '=';
		*to++ = i + 2 < n ? digits[v & 63] : '=';
	}
	*to = '\0';
}

/* Is this word in a list like "a, b"? */
static bool
in_list(const char *list, const char *word, size_t n, bool any_case)
{
	while (*list != '\0') {
		size_t len;

		list += strspn(list, " \t,");
		len = strcspn(list, " \t,");
		if (len == n && n > 0 && (any_case ? same_n(list, n, word) :
		    memcmp(list, word, n) == 0))
			return true;
		list += len;
	}
	return false;
}

static struct conn *
hello(struct sock *s, struct buf *kind)
{
	struct url u;
	char *url = xprintf("http%s", s->url + 2), *error = NULL, key[300],
	    ours[25], theirs[29], *joined;
	uint8_t some[16], sum[20];
	struct buf ask = { 0 }, line = { 0 };
	size_t most = 65536;
	struct conn *c = NULL;
	bool upgrade = false, connection = false, accepted = false, ok, secure;

	if (!url_split(url, &u))
		goto out;
	secure = strcmp(u.scheme, "https") == 0;
	snprintf(key, sizeof(key), "%s %s %d", u.scheme, u.host, u.port);
	s->r.live = true;
	c = conn_open(&u, key, &s->r, &error);
	if (c == NULL)
		goto out;
	random_bytes(some, sizeof(some));
	base64(some, sizeof(some), ours);
	joined = xprintf("%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", ours);
	sha1(joined, strlen(joined), sum);
	free(joined);
	base64(sum, sizeof(sum), theirs);
	buf_str(&ask, "GET ");
	if (u.path_len == 0 || u.path[0] != '/')
		buf_char(&ask, '/');
	buf_add(&ask, u.path, u.path_len);
	buf_printf(&ask, strchr(u.host, ':') != NULL ? " HTTP/1.1\r\nHost: "
	    "[%s]" : " HTTP/1.1\r\nHost: %s", u.host);
	if (u.port != (secure ? 443 : 80))
		buf_printf(&ask, ":%d", u.port);
	buf_printf(&ask, "\r\nUser-Agent: %s\r\nAccept-Language: en;q=0.9,"
	    "*;q=0.5\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
	    "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: %s\r\n"
	    "Origin: %s\r\nPragma: no-cache\r\nCache-Control: no-cache\r\n",
	    s->agent, ours, s->origin);
	if (*s->kinds != '\0')
		buf_printf(&ask, "Sec-WebSocket-Protocol: %s\r\n", s->kinds);
	if (!s->blind)
		cookies_add(&ask, &u, false, false, s->within);
	buf_str(&ask, "\r\n");
	ok = conn_write(c, ask.p, ask.n, &s->r) && conn_line(c, &line, &most,
	    &s->r) && starts(line.p, "HTTP/1.1 101");
	while (ok && (ok = conn_line(c, &line, &most, &s->r)) && line.n > 0) {
		char *v = strchr(line.p, ':');
		size_t n;

		if (v == NULL)
			continue;
		n = (size_t)(v++ - line.p);
		while (is_space(*v))
			v++;
		while (line.n > 0 && is_space(line.p[line.n - 1]))
			line.p[--line.n] = '\0';
		if (same_n(line.p, n, "upgrade"))
			upgrade = same(v, "websocket");
		else if (same_n(line.p, n, "connection"))
			connection = in_list(v, "upgrade", 7, true);
		else if (same_n(line.p, n, "sec-websocket-accept"))
			accepted = strcmp(v, theirs) == 0;
		else if (same_n(line.p, n, "sec-websocket-extensions"))
			ok = false;		/* we asked for none */
		else if (same_n(line.p, n, "sec-websocket-protocol")) {
			ok = in_list(s->kinds, v, strlen(v), false);
			kind->n = 0;
			buf_str(kind, v);
		} else if (same_n(line.p, n, "set-cookie") && !s->blind)
			cookie_set(&u, v, false, s->within);
	}
	if (!ok || !upgrade || !connection || !accepted) {
		conn_free(c);
		c = NULL;
	}
out:
	free(url);
	free(error);
	buf_free(&ask);
	buf_free(&line);
	return c;
}

/* ---- Messages ---- */

static bool
send_part(struct sock *s, struct conn *c, int kind, const char *p, size_t n)
{
	struct buf b = { 0 };
	uint8_t head[14], mask[4];
	size_t k = 2, i, from;
	bool ok;

	head[0] = (uint8_t)(0x80 | kind);
	if (n < 126)
		head[1] = (uint8_t)(0x80 | n);
	else if (n < 65536) {
		head[1] = 0x80 | 126;
		head[k++] = (uint8_t)(n >> 8);
		head[k++] = (uint8_t)n;
	} else {
		head[1] = 0x80 | 127;
		for (i = 0; i < 8; i++)
			head[k++] = (uint8_t)((uint64_t)n >> (56 - 8 * i));
	}
	/* So that no page can make this look like something else on its way */
	random_bytes(mask, sizeof(mask));
	memcpy(head + k, mask, 4);
	buf_add(&b, head, k + 4);
	from = b.n;
	buf_add(&b, p, n);
	for (i = 0; i < n; i++)
		b.p[from + i] ^= (char)mask[i & 3];
	ok = conn_write(c, b.p, b.n, &s->r);
	buf_free(&b);
	return ok;
}

struct coming {
	struct buf in;			/* not read yet */
	struct buf whole;		/* a message, so far */
	int kind;			/* its kind, or 0 */
};

static bool
send_end(struct sock *s, struct conn *c, int code, const char *why, size_t n)
{
	char b[125];

	if (code == 0)
		return send_part(s, c, END, "", 0);
	n = n < 123 ? n : 123;
	b[0] = (char)(code >> 8);
	b[1] = (char)code;
	if (n > 0)
		memcpy(b + 2, why, n);
	return send_part(s, c, END, b, n + 2);
}

/* Read what has come. Returns 0 to go on, 1 when the other side said it's the
 * end, which is in whole then, or a number that says what's wrong. */
static int
read_parts(struct sock *s, struct conn *c, struct coming *m)
{
	size_t at = 0;
	int r = 0;

	while (r == 0) {
		const uint8_t *p = (const uint8_t *)m->in.p + at;
		size_t left = m->in.n - at, k = 2, i;
		uint64_t n;
		int kind;
		bool last;

		if (left < 2)
			break;
		kind = p[0] & 15;
		last = (p[0] & 0x80) != 0;
		n = p[1] & 127;
		if ((p[0] & 0x70) != 0 || (p[1] & 0x80) != 0 || (kind > 2 &&
		    kind < 8) || kind > 10 || (kind >= 8 && (!last || n >
		    125))) {
			r = 1002;
			break;
		}
		if (n >= 126) {
			k += n == 126 ? 2 : 8;
			if (left < k)
				break;
			n = 0;
			for (i = 2; i < k; i++)
				n = n << 8 | p[i];
		}
		if (n > ONE_MOST || m->whole.n + n > ONE_MOST) {
			r = 1009;
			break;
		}
		if (left - k < n)
			break;
		p += k;
		at += k + (size_t)n;
		if (kind == PING) {
			if (!send_part(s, c, PONG, (const char *)p, (size_t)n))
				r = 1006;
		} else if (kind == END) {
			m->whole.n = 0;
			buf_add(&m->whole, p, (size_t)n);
			r = n == 1 || (n > 2 && !utf8_valid((const char *)p + 2,
			    (size_t)n - 2)) ? 1002 : 1;
		} else if (kind != PONG) {
			if ((kind == MORE) != (m->kind != 0)) {
				r = 1002;
				break;
			}
			if (kind != MORE) {
				m->kind = kind;
				m->whole.n = 0;
			}
			buf_add(&m->whole, p, (size_t)n);
			if (!last)
				continue;
			if (m->kind == TEXT && !utf8_valid(m->whole.p,
			    m->whole.n)) {
				r = 1007;
				break;
			}
			say(s, m->kind == TEXT ? SOCK_TEXT : SOCK_BYTES,
			    m->whole.p, m->whole.n, 0, false);
			m->kind = 0;
			buf_free(&m->whole);
		}
	}
	if (at > 0) {
		memmove(m->in.p, m->in.p + at, m->in.n - at);
		m->in.n -= at;
		if (m->in.n == 0 && m->in.room > 1 << 20)
			buf_free(&m->in);
	}
	return r;
}

/* Until it's over. Returns why, with the words for it in m->whole. */
static int
talk(struct sock *s, struct conn *c, struct coming *m, bool *clean)
{
	int64_t until = 0;			/* when we've waited enough */
	int r = 0;

	for (;;) {
		struct pollfd f[2] = { { c->fd, POLLIN, 0 }, { s->wake[0],
		    POLLIN, 0 } };
		struct part *p;
		char some[16384];
		ssize_t n;
		int wait = 60000;

		/* What there is to send, one at a time */
		for (;;) {
			bool ok;

			pthread_mutex_lock(&lock);
			p = s->out;
			if (p != NULL) {
				s->out = p->next;
				if (s->out == NULL)
					s->out_end = &s->out;
				s->waits -= p->data.n;
			}
			pthread_mutex_unlock(&lock);
			if (p == NULL)
				break;
			ok = until != 0 || send_part(s, c, p->kind, p->data.p,
			    p->data.n);
			if (p->kind == END && until == 0)
				until = now_ms() + WAIT_END;
			else if (ok && p->kind != END)
				say(s, SOCK_SENT, "", 0, (int)p->data.n, false);
			buf_free(&p->data);
			free(p);
			if (!ok)
				return 1006;
		}
		if (s->r.stop) {
			if (until == 0)
				send_end(s, c, 1001, "", 0);
			return 1006;
		}
		if (until != 0) {
			int64_t left = until - now_ms();

			if (left <= 0)
				return 1006;
			wait = (int)left;
		}
		if (c->at == c->n && !conn_more(c)) {
			poll(f, 2, wait);
			if (f[1].revents != 0)
				while (read(s->wake[0], some, sizeof(some)) > 0)
					;
			if (f[0].revents == 0)
				continue;
		}
		if (c->at < c->n) {		/* it came with the hello */
			buf_add(&m->in, c->in + c->at, c->n - c->at);
			c->at = c->n;
		} else {
			n = conn_some(c, some, sizeof(some), &s->r);
			if (n == CONN_NOTHING)
				continue;
			if (n <= 0)
				return 1006;
			buf_add(&m->in, some, (size_t)n);
		}
		r = read_parts(s, c, m);
		if (r == 0)
			continue;
		if (r == 1) {
			int code = m->whole.n >= 2 ? (uint8_t)m->whole.p[0] << 8
			    | (uint8_t)m->whole.p[1] : 0;

			if (code != 0 && (code < 1000 || (code > 1003 && code <
			    1007) || (code > 1014 && code < 3000) || code >
			    4999))
				r = 1002;
			else {
				if (until == 0)
					send_end(s, c, code, "", 0);
				*clean = true;
				if (code == 0)
					m->whole.n = 0;
				else {
					m->whole.n -= 2;
					memmove(m->whole.p, m->whole.p + 2,
					    m->whole.n);
				}
				return code != 0 ? code : 1005;
			}
		}
		if (until == 0 && r != 1006)
			send_end(s, c, r, "", 0);
		return 1006;
	}
}

static void *
run(void *arg)
{
	struct sock *s = arg;
	struct coming m = { 0 };
	struct buf kind = { 0 };
	struct conn *c = hello(s, &kind);
	bool clean = false;
	int code = 1006;

	if (c != NULL && !s->r.stop) {
		say(s, SOCK_OPEN, kind.p, kind.n, 0, false);
		code = talk(s, c, &m, &clean);
	}
	say(s, SOCK_ENDED, m.whole.p, clean ? m.whole.n : 0, code, clean);
	conn_free(c);
	buf_free(&m.in);
	buf_free(&m.whole);
	buf_free(&kind);
	release(s);
	return NULL;
}

/* ---- What the main thread does ---- */

struct sock *
sock_open(const struct sock_wish *w, void *who, int id)
{
	struct sock *s = xcalloc(1, sizeof(*s));
	pthread_attr_t attr;
	pthread_t t;
	bool ok;
	int i;

	if (pipe(s->wake) != 0) {
		free(s);
		return NULL;
	}
	for (i = 0; i < 2; i++) {
		fcntl(s->wake[i], F_SETFL, O_NONBLOCK);
		fcntl(s->wake[i], F_SETFD, FD_CLOEXEC);
	}
	s->who = who;
	s->id = id;
	s->url = xstrdup(w->url);
	s->origin = xstrdup(w->origin);
	s->kinds = xstrdup(w->kinds);
	s->agent = xstrdup(w->agent);
	s->within = w->within != NULL ? xstrdup(w->within) : NULL;
	s->blind = w->blind;
	s->out_end = &s->out;
	s->refs = 2;
	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	pthread_attr_setstacksize(&attr, 1 << 20);
	ok = pthread_create(&t, &attr, run, s) == 0;
	pthread_attr_destroy(&attr);
	if (ok)
		return s;
	s->refs = 1;
	release(s);
	return NULL;
}

static void
add(struct sock *s, int kind, const void *p, size_t n)
{
	struct part *x = xcalloc(1, sizeof(*x));

	x->kind = kind;
	buf_add(&x->data, p, n);
	pthread_mutex_lock(&lock);
	if (s->ending || s->waits + n > QUEUE_MOST) {
		pthread_mutex_unlock(&lock);
		buf_free(&x->data);
		free(x);
		return;
	}
	s->ending = kind == END;
	s->waits += n;
	*s->out_end = x;
	s->out_end = &x->next;
	pthread_mutex_unlock(&lock);
	while (write(s->wake[1], "", 1) < 0 && errno == EINTR)
		;
}

void
sock_send(struct sock *s, bool text, const void *p, size_t n)
{
	add(s, text ? TEXT : BYTES, p, n);
}

void
sock_close(struct sock *s, int code, const char *why, size_t n)
{
	char b[125];

	n = n < 123 ? n : 123;
	b[0] = (char)(code >> 8);
	b[1] = (char)code;
	if (n > 0)
		memcpy(b + 2, why, n);
	add(s, END, b, code == 0 ? 0 : n + 2);
}

void
sock_drop(struct sock *s)
{
	pthread_mutex_lock(&lock);
	s->who = NULL;
	pthread_mutex_unlock(&lock);
	s->r.stop = true;
	while (write(s->wake[1], "", 1) < 0 && errno == EINTR)
		;
	release(s);
}
