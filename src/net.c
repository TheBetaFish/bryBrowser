/* SPDX-License-Identifier: 0BSD */
/* HTTP/1.1, from RFC 9110, 9112 and 6265. Encryption is in tls.c. */
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "cookies.h"
#include "h2.h"
#include "h3.h"
#include "ahead.h"
#include "netint.h"
#include "hands.h"
#include "page.h"
#include "picture.h"
#include "recall.h"
#include "shelf.h"
#include "tls.h"

enum {
	THREADS = 8,
	EXTRA_MOST = 100,	/* threads in place of those that wait long */
	WAIT_CONNECT = 15000,
	WAIT_NEW = 300,
	WAIT_READ = 30000,
	WAIT_FLOW = 300000,	/* for somebody who thinks before he answers */
	PEEK_MOST = 16 * 1024,
	FLOW_MOST = 256 * 1024,		/* at once */
	AHEAD_MOST = 4 * 1024 * 1024,
	IDLE_MOST = 16,		/* connections kept for later */
	IDLE_MS = 20000,
	HEAD_MOST = 256 * 1024,
	BODY_MOST = 96 * 1024 * 1024,
	HOPS = 20,
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
static struct request *todo, **todo_end = &todo, *done, **done_end = &done;
static int pipe_fd[2] = { -1, -1 };
static pthread_attr_t apart;
static int extra;
static _Thread_local bool worker, replaced;

static void *work(void *arg);

/* This one waits for long. Another one does the rest meanwhile. */
static void
stand_in(void)
{
	pthread_t t;
	bool ok;

	if (!worker || replaced)
		return;
	pthread_mutex_lock(&lock);
	if ((ok = extra < EXTRA_MOST))
		extra++;
	pthread_mutex_unlock(&lock);
	if (!ok)
		return;
	replaced = pthread_create(&t, &apart, work, NULL) == 0;
	if (!replaced) {
		pthread_mutex_lock(&lock);
		extra--;
		pthread_mutex_unlock(&lock);
	}
}

/* Done, or a part of it */
static void
hand_over(struct request *r)
{
	pthread_mutex_lock(&lock);
	r->next = NULL;
	*done_end = r;
	done_end = &r->next;
	pthread_mutex_unlock(&lock);
	net_wake();
}

/* ---- Connections ---- */

static struct conn *idle[IDLE_MOST];

void
conn_free(struct conn *c)
{
	if (c == NULL)
		return;
	if (c->lane != NULL)
		lane_leave(c->lane, false);
	tls_free(c->tls);
	if (c->fd >= 0)
		close(c->fd);
	free(c);
}

static struct conn *
conn_kept(const char *key)
{
	struct conn *c = NULL;
	int64_t now = now_ms();
	int i;

	pthread_mutex_lock(&lock);
	for (i = 0; i < IDLE_MOST; i++) {
		if (idle[i] == NULL)
			continue;
		if (now - idle[i]->since > IDLE_MS) {
			conn_free(idle[i]);
			idle[i] = NULL;
		} else if (c == NULL && strcmp(idle[i]->key, key) == 0) {
			c = idle[i];
			idle[i] = NULL;
		}
	}
	pthread_mutex_unlock(&lock);
	return c;
}

static void
conn_keep(struct conn *c)
{
	struct conn *old;
	int i, oldest = 0;

	if (c->lane != NULL) {	/* It has been the last of it. */
		lane_leave(c->lane, true);
		c->lane = NULL;
		conn_free(c);
		return;
	}
	c->since = now_ms();
	c->used = true;
	pthread_mutex_lock(&lock);
	for (i = 0; i < IDLE_MOST; i++) {
		if (idle[i] == NULL) {
			oldest = i;
			break;
		}
		if (idle[i]->since < idle[oldest]->since)
			oldest = i;
	}
	old = idle[oldest];
	idle[oldest] = c;
	pthread_mutex_unlock(&lock);
	conn_free(old);
}

static bool
ready(int fd, short what, int ms, struct request *r)
{
	int64_t end = now_ms() + ms;

	for (;;) {
		struct pollfd p = { .fd = fd, .events = what };
		int n = poll(&p, 1, 200);

		if (r->stop)
			return false;
		if (n > 0)
			return true;
		if ((n < 0 && errno != EINTR) || now_ms() > end)
			return false;
		if (now_ms() > end - ms + 1000)
			stand_in();
	}
}

static int
dial(const char *host, int port, struct request *r, char **error)
{
	struct addrinfo hints = { .ai_socktype = SOCK_STREAM,
	    .ai_family = AF_UNSPEC }, *all, *a;
	char number[16];
	int fd = -1, e, one = 1;
	socklen_t len;

	snprintf(number, sizeof(number), "%d", port);
	e = getaddrinfo(host, number, &hints, &all);
	if (e != 0) {
		*error = e == EAI_NONAME ?
		    xprintf("There is no site called %s.", host) :
		    xprintf("The address of %s can't be looked up: %s.", host,
		    e == EAI_SYSTEM ? strerror(errno) : gai_strerror(e));
		return -1;
	}
	for (a = all; a != NULL && !r->stop; a = a->ai_next) {
		fd = socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC |
		    SOCK_NONBLOCK, a->ai_protocol);
		if (fd < 0)
			continue;
		e = 0;
		if (connect(fd, a->ai_addr, a->ai_addrlen) == 0)
			break;
		e = errno;
		if (e == EINPROGRESS) {
			len = sizeof(e);
			if (!ready(fd, POLLOUT, a->ai_next != NULL ? 5000 :
			    WAIT_CONNECT, r))
				e = ETIMEDOUT;
			else if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &e,
			    &len) != 0)
				e = errno;
			if (e == 0)
				break;
		}
		close(fd);
		fd = -1;
	}
	freeaddrinfo(all);
	if (fd < 0)
		*error = xprintf("%s doesn't answer: %s.", host, strerror(e));
	else
		setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
	return fd;
}

void
net_stand_in(void)
{
	bool more;

	pthread_mutex_lock(&lock);
	more = todo != NULL;
	pthread_mutex_unlock(&lock);
	if (more)
		stand_in();
}

/* What a connection is used for right now */
struct talk {
	struct conn *c;
	struct request *r;
	int ms;				/* the longest to wait */
};

static ssize_t
wire_get(void *with, void *to, size_t n)
{
	struct talk *w = with;
	ssize_t got;

	while (!w->r->stop) {
		got = read(w->c->fd, to, n);
		if (got >= 0)
			return got;
		if (errno == EAGAIN || errno == EWOULDBLOCK) {
			if (!ready(w->c->fd, POLLIN, w->ms, w->r))
				return -1;
		} else if (errno != EINTR)
			return -1;
	}
	return -1;
}

static bool
wire_send(void *with, const void *from, size_t n)
{
	struct talk *w = with;
	const char *p = from;
	ssize_t k;

	while (n > 0) {
		if (w->r->stop)
			return false;
		k = send(w->c->fd, p, n, MSG_NOSIGNAL);
		if (k < 0) {
			if (errno == EINTR)
				continue;
			if ((errno != EAGAIN && errno != EWOULDBLOCK) ||
			    !ready(w->c->fd, POLLOUT, w->ms, w->r))
				return false;
			continue;
		}
		p += k;
		n -= (size_t)k;
	}
	return true;
}

static ssize_t
conn_read(struct conn *c, void *to, size_t n, struct request *r)
{
	struct talk w = { c, r, r->flow ? WAIT_FLOW : WAIT_READ };

	if (c->lane != NULL)
		return lane_read(c, to, n, r, w.ms);
	return c->tls != NULL ? tls_read(c->tls, &w, to, n) :
	    wire_get(&w, to, n);
}

bool
conn_write(struct conn *c, const char *p, size_t n, struct request *r)
{
	struct talk w = { c, r, WAIT_READ };

	if (c->lane != NULL)
		return lane_write(c, p, n);
	return c->tls != NULL ? tls_write(c->tls, &w, p, n) :
	    wire_send(&w, p, n);
}

ssize_t
conn_some(struct conn *c, void *to, size_t n, struct request *r)
{
	struct talk w = { c, r, WAIT_READ };
	ssize_t got = c->tls != NULL ? tls_some(c->tls, &w, to, n) :
	    wire_get(&w, to, n);

	return got == TLS_NOTHING ? CONN_NOTHING : got;
}

bool
conn_more(const struct conn *c)
{
	return c->lane != NULL ? lane_here(c->lane) : c->tls != NULL &&
	    tls_more(c->tls);
}

/* ---- What's wanted as it comes ---- */

bool net_saves;

struct flow {
	const char *url;		/* after redirects, without its #part */
	const char *part;		/* or NULL */
	struct gunzip *z;		/* or NULL */
	struct buf out;			/* what it made, for what comes */
	bool begun;
	bool pieces;			/* of a file to save */
	struct ahead ahead;		/* of a page */
	size_t seen;			/* so much of it */
	bool bad;
};

/* Look at what came of a page already. */
static void
flow_peek(struct request *r)
{
	struct flow *f = r->now;
	struct buf found = { 0 };
	struct request *q;

	if (f->z != NULL && !f->bad)
		f->bad = !gunzip_more(f->z, r->data.p + f->seen, r->data.n -
		    f->seen, &f->out, BODY_MOST);
	f->seen = r->data.n;
	if (f->z != NULL)
		ahead_look(&f->ahead, f->out.p, f->out.n, &found);
	else
		ahead_look(&f->ahead, r->data.p, r->data.n, &found);
	if (found.n == 0)
		return;
	q = xcalloc(1, sizeof(*q));
	q->part = q->early = true;
	q->whole = r;
	q->what = r->what;
	q->url = xstrdup(f->url);
	q->data = found;
	hand_over(q);
}

/* What there is now, as it's meant */
static bool
flow_take(struct request *r, struct buf *to)
{
	struct flow *f = r->now;
	size_t was = f->out.n;
	bool ok;

	if (f->z == NULL) {
		*to = r->data;
		memset(&r->data, 0, sizeof(r->data));
		return true;
	}
	ok = gunzip_more(f->z, r->data.p, r->data.n, &f->out, was + BODY_MOST);
	buf_free(&r->data);
	buf_add(to, f->out.n > was ? f->out.p + was : "", f->out.n - was);
	if (f->out.n > 1 << 20) {
		memmove(f->out.p, f->out.p + f->out.n - (1 << 15), 1 << 15);
		f->out.n = 1 << 15;
	}
	return ok;
}

/* It would have to wait for more, so hand over what's there. */
static bool
flow_on(struct conn *c, struct request *r)
{
	struct pollfd p = { .fd = c->fd, .events = POLLIN };
	struct flow *f = r->now;
	struct request *q;
	int64_t since = now_ms();
	bool ok;

	if (f != NULL && r->peeks) {
		if (r->data.n > f->seen && (r->data.n - f->seen >= PEEK_MOST ||
		    !(conn_more(c) || poll(&p, 1, 0) > 0)))
			flow_peek(r);
		return true;
	}
	if (f == NULL || (r->data.n < FLOW_MOST && (conn_more(c) || poll(&p, 1,
	    0) > 0)) || (r->data.n == 0 && f->begun))
		return true;
	q = xcalloc(1, sizeof(*q));
	ok = flow_take(r, &q->data);
	if (f->begun && q->data.n == 0) {
		net_free(q);
		return ok;
	}
	q->part = true;
	q->who = r->who;
	q->what = r->what;
	q->save = r->save;
	q->whole = f->pieces ? r : NULL;
	q->url = xstrdup(f->url);
	if (!f->begun) {
		q->final = xprintf("%s%s", f->url, f->part != NULL ? f->part :
		    "");
		q->status = r->status;
		q->type = r->type != NULL ? xstrdup(r->type) : NULL;
		q->charset = r->charset != NULL ? xstrdup(r->charset) : NULL;
		q->heads = r->heads != NULL ? xstrdup(r->heads) : NULL;
		q->name = r->name != NULL ? xstrdup(r->name) : NULL;
		q->size = r->size;
	}
	f->begun = true;
	r->ahead += q->data.n;
	hand_over(q);
	while (ok && !r->stop && r->ahead > AHEAD_MOST) {
		poll(NULL, 0, 20);
		if (now_ms() > since + 1000)
			stand_in();
	}
	return ok && !r->stop;
}

bool
conn_line(struct conn *c, struct buf *line, size_t *most, struct request *r)
{
	line->n = 0;
	buf_add(line, "", 0);
	for (;;) {
		if (c->at == c->n) {
			ssize_t n = !flow_on(c, r) ? -1 : conn_read(c, c->in,
			    sizeof(c->in), r);

			if (n <= 0)
				return false;
			c->at = 0;
			c->n = (size_t)n;
		}
		if ((*most)-- == 0)
			return false;
		if (c->in[c->at] == '\n') {
			c->at++;
			if (line->n > 0 && line->p[line->n - 1] == '\r')
				line->p[--line->n] = '\0';
			return true;
		}
		buf_char(line, c->in[c->at++]);
	}
}

/* Up to n bytes of the body, or up to the end if n is SIZE_MAX. */
static bool
conn_body(struct conn *c, struct buf *to, size_t n, struct request *r)
{
	while (n > 0) {
		size_t k = c->n - c->at;

		if (k == 0) {
			ssize_t got = !flow_on(c, r) ? -1 : conn_read(c,
			    c->in, sizeof(c->in), r);

			if (got == 0 && n >= SIZE_MAX / 2)
				return true;
			if (got <= 0)
				return false;
			c->at = 0;
			c->n = k = (size_t)got;
		}
		if (k > n)
			k = n;
		if (to->n + k > BODY_MOST)
			return false;
		buf_add(to, c->in + c->at, k);
		c->at += k;
		n -= k;
	}
	return true;
}

/* Is there a proxy in the environment for this? */
static bool
proxy_for(const struct url *u, struct url *proxy)
{
	bool https = strcmp(u->scheme, "https") == 0;
	const char *p = getenv(https ? "https_proxy" : "http_proxy");
	const char *no = getenv("no_proxy");
	size_t len = strlen(u->host);

	if (p == NULL && https)
		p = getenv("HTTPS_PROXY");
	if (no == NULL)
		no = getenv("NO_PROXY");
	if (p == NULL || *p == '\0' || !url_split(p, proxy) ||
	    strcmp(proxy->scheme, "http") != 0)
		return false;
	while (no != NULL && *no != '\0') {
		size_t n = strcspn(no, ", ");
		const char *s = no;

		if (n == 1 && s[0] == '*')
			return false;
		if (n > 0 && s[0] == '*')
			s++, n--;
		if (n > 0 && n <= len && same_n(s, n, u->host + len - n) &&
		    (n == len || s[0] == '.' || u->host[len - n - 1] == '.'))
			return false;
		no += strcspn(no, ", ");
		no += strspn(no, ", ");
	}
	return true;
}

/* What's known about servers: whether they do HTTP/2. One can push out
 * another, which only takes a little longer then. */
enum { SERVER_NEW, SERVER_OLD, SERVER_H2, SERVER_FAILED, SERVER_ASKED };
static struct { uint64_t key; int is; } servers[512];
static pthread_cond_t server_known = PTHREAD_COND_INITIALIZER;

/* set isn't -1: that's what it is from now on, but it's only asked if it's
 * worth to wait for that. The answer is what it was. */
static int
server_is(const char *key, int set)
{
	uint64_t h = 14695981039346656037u;
	int i, was;

	for (; *key != '\0'; key++)
		h = (h ^ (uint8_t)*key) * 1099511628211u;
	i = (int)(h >> 40) % COUNT(servers);
	pthread_mutex_lock(&lock);
	was = servers[i].key == h ? servers[i].is : SERVER_NEW;
	if (set != -1 && (set != SERVER_ASKED || was == SERVER_NEW || was ==
	    SERVER_H2)) {
		servers[i].key = h;
		servers[i].is = set;
		pthread_cond_broadcast(&server_known);
	}
	pthread_mutex_unlock(&lock);
	return was;
}

void
net_old(const char *key)
{
	server_is(key, SERVER_OLD);
}

struct conn *
conn_open(const struct url *u, const char *key, struct request *r,
    char **error)
{
	bool https = strcmp(u->scheme, "https") == 0, through;
	static const struct tls_way way = { wire_get, wire_send };
	struct url proxy;
	struct conn *c;

	c = xcalloc(1, sizeof(*c));
	snprintf(c->key, sizeof(c->key), "%s", key);
	through = proxy_for(u, &proxy);
	c->fd = through ? dial(proxy.host, proxy.port, r, error) :
	    dial(u->host, u->port, r, error);
	if (c->fd < 0)
		goto bad;
	if (!https && !(through && r->live))
		return c;
	if (through) {
		char *ask = xprintf("CONNECT %s:%d HTTP/1.1\r\n"
		    "Host: %s:%d\r\n\r\n", u->host, u->port, u->host, u->port);
		struct buf line = { 0 };
		size_t most = HEAD_MOST;
		bool ok = conn_write(c, ask, strlen(ask), r) &&
		    conn_line(c, &line, &most, r);
		int status = ok && line.n > 9 ? atoi(line.p + 9) : 0;

		free(ask);
		while (ok && line.n > 0)
			ok = conn_line(c, &line, &most, r);
		buf_free(&line);
		if (!ok || status != 200) {
			*error = xprintf("The proxy doesn't allow a connection "
			    "to %s (%d).", u->host, status);
			goto bad;
		}
	}
	if (!https)
		return c;
	c->tls = tls_new(u->host, &way);
	if (!r->live && server_is(key, -1) != SERVER_OLD)
		tls_offer_h2(c->tls);
	if (!tls_connect(c->tls, &(struct talk){ c, r, WAIT_CONNECT })) {
		bool unsafe;
		const char *why = tls_error(c->tls, &unsafe);

		if (unsafe)
			*error = xprintf("The connection to %s isn't safe, so "
			    "nothing was sent: %s.", u->host, why);
		else
			*error = xprintf("No encrypted connection to %s could "
			    "be made%s%s.", u->host, why != NULL ? ": " : "",
			    why != NULL ? why : "");
		goto bad;
	}
	return c;
bad:
	conn_free(c);
	return NULL;
}

/* One that's there, or a new one. fresh: not one that has been idle */
static struct conn *
conn_get(const struct url *u, const char *key, struct request *r, bool fresh,
    char **error)
{
	struct conn *c = NULL;
	struct timespec t;
	struct url proxy;
	bool new;
	int is;

	if (strcmp(u->scheme, "https") != 0) {
		if (!fresh)
			c = conn_kept(key);
		return c != NULL ? c : conn_open(u, key, r, error);
	}
	/* HTTP/3 if it's there, and if it isn't but could be, it only gets a
	 * moment: where its packets are thrown away, nobody says so. */
	new = !fresh && !proxy_for(u, &proxy);
	for (;;) {
		if (new && (c = h3_more(key, r, 0)) != NULL)
			return c;
		if ((c = h2_more(key)) != NULL)
			return c;
		if (!fresh && (c = conn_kept(key)) != NULL)
			return c;
		if (new && (c = h3_more(key, r, WAIT_NEW)) != NULL)
			return c;
		new = false;
		/* While somebody finds out what it is, wait for that: there
		 * may be no need for another connection. */
		is = server_is(key, SERVER_ASKED);
		if (is != SERVER_ASKED)
			break;
		net_stand_in();
		clock_gettime(CLOCK_REALTIME, &t);
		t.tv_nsec += 100000000;
		if (t.tv_nsec >= 1000000000) {
			t.tv_nsec -= 1000000000;
			t.tv_sec++;
		}
		pthread_mutex_lock(&lock);
		pthread_cond_timedwait(&server_known, &lock, &t);
		pthread_mutex_unlock(&lock);
		if (r->stop)
			return NULL;
	}
	c = conn_open(u, key, r, error);
	if (c != NULL && tls_took_h2(c->tls)) {
		h2_start(c);
		c = h2_more(key);
		server_is(key, SERVER_H2);
		if (c == NULL)
			*error = xprintf("The connection to %s broke off.",
			    u->host);
	} else if (is != SERVER_OLD)
		/* If it didn't work, the others needn't wait for each other
		 * to find that out. */
		server_is(key, c != NULL ? SERVER_OLD : r->stop ? SERVER_NEW :
		    SERVER_FAILED);
	return c;
}

/* ---- One request ---- */

static char *
trimmed(const char *s, size_t n)
{
	while (n > 0 && is_space(*s))
		s++, n--;
	while (n > 0 && is_space(s[n - 1]))
		n--;
	return xstrndup(s, n);
}

/* The value of name= in a header like text/html; charset=utf-8 */
static char *
parameter(const char *s, const char *name)
{
	size_t len = strlen(name);

	while ((s = strchr(s, ';')) != NULL) {
		s++;
		while (is_space(*s))
			s++;
		if (!starts(s, name) || s[len] != '=')
			continue;
		s += len + 1;
		if (*s == '"')
			return xstrndup(s + 1, strcspn(s + 1, "\""));
		return trimmed(s, strcspn(s, ";"));
	}
	return NULL;
}

static void
type_set(struct request *r, const char *v)
{
	char *p;

	free(r->type);
	free(r->charset);
	r->type = trimmed(v, strcspn(v, ";"));
	for (p = r->type; *p != '\0'; p++)
		*p = (char)lower(*p);
	r->charset = parameter(v, "charset");
}

bool
net_plays(const char *type)
{
	return starts(type, "video/") || starts(type, "audio/") || starts(type,
	    "application/ogg");
}

/* Can a page be made of it? */
static bool
shows(const char *type)
{
	return starts(type, "text/") || starts(type, "image/") || find_in(type,
	    "xml") != NULL || find_in(type, "json") != NULL || find_in(type,
	    "javascript") != NULL || *type == '\0' || strchr(type, '/') ==
	    NULL;
}

/* The last part of an address, as the name for a file. */
static char *
name_of(const char *url)
{
	struct url u;
	size_t n, k;
	char *s;

	if (!url_split(url, &u))
		return xstrdup("download");
	for (n = 0; n < u.path_len && u.path[n] != '?'; n++)
		;
	for (k = n; k > 0 && u.path[k - 1] != '/'; k--)
		;
	s = url_unescape(u.path + k, n - k, NULL);
	if (s[0] == '\0') {
		free(s);
		return xstrdup("download");
	}
	return s;
}

/* For how long can it be used again? */
static void
keep_said(struct request *r, const char *v)
{
	const char *age = find_in(v, "max-age=");

	r->never = r->never || find_in(v, "no-store") != NULL;
	r->said = true;
	if (find_in(v, "no-store") != NULL || find_in(v, "no-cache") != NULL) {
		r->keeps = 0;
		r->aged = true;
	} else if (age != NULL && !r->aged) {
		r->keeps = strtoll(age + 8 + (age[8] == '"'), NULL, 10);
		r->aged = true;
	}
}

/* Is it only for those who asked in the same way? What's always the same here,
 * or part of the key, doesn't matter. */
static bool
only_for_some(const char *v)
{
	static const char *const fine[] = { "accept", "accept-encoding",
	    "accept-language", "origin", "referer", "user-agent" };
	size_t n;
	int i;

	for (; *(v += strspn(v, " ,")) != '\0'; v += n) {
		n = strcspn(v, " ,");
		for (i = 0; i < COUNT(fine) && !same_n(v, n, fine[i]); i++)
			;
		/* "sec-..." and others that bryBrowser doesn't send */
		if (i == COUNT(fine) && (same_n(v, n, "cookie") || same_n(v, n,
		    "*")))
			return true;
	}
	return false;
}

/* Undo what the server did to make it smaller. */
static bool
unpack(struct request *r, const char *how)
{
	struct buf out = { 0 };
	const uint8_t *p = (const uint8_t *)r->data.p;
	bool ok = true;

	if (r->data.n == 0)
		return true;
	if (same(how, "gzip") || same(how, "x-gzip"))
		ok = inflate(p, r->data.n, INFLATE_GZIP, &out, BODY_MOST);
	else if (same(how, "deflate")) {
		ok = inflate(p, r->data.n, INFLATE_ZLIB, &out, BODY_MOST);
		if (!ok && out.n == 0)
			ok = inflate(p, r->data.n, INFLATE_RAW, &out,
			    BODY_MOST);
	} else
		return same(how, "identity") || how[0] == '\0';
	if (!ok && out.n == 0) {
		buf_free(&out);
		return false;
	}
	buf_free(&r->data);
	r->data = out;
	return true;
}

enum result { DONE, AGAIN, FAILED };

/* Headers that say what a page may do, or how long it took to make */
static bool
is_rule(const char *name, size_t n)
{
	static const char *const rules[] = { "content-security-policy",
	    "content-security-policy-report-only", "server-timing" };
	int i;

	for (i = 0; i < COUNT(rules); i++)
		if (same_n(name, n, rules[i]))
			return true;
	return false;
}

static void
rule_add(struct request *r, const char *name, size_t n, const char *v)
{
	char *was = r->rules;

	if (was != NULL && strlen(was) > 256 * 1024)
		return;
	r->rules = xprintf("%s%.*s:%s\n", was != NULL ? was : "", (int)n,
	    name, v);
	free(was);
}

/* Ask once. AGAIN means that an old connection turned out to be closed. */
static enum result
ask_once(struct request *r, const char *url, bool post, bool fresh,
    char **redirect)
{
	struct buf ask = { 0 }, line = { 0 }, heads = { 0 };
	char key[300], *location = NULL, *packed = NULL;
	size_t most = HEAD_MOST, length = SIZE_MAX;
	int64_t age = 0;
	bool chunked = false, keep = true, ok, secure;
	struct conn *c = NULL;
	struct url u, proxy, outer;
	enum result result = FAILED;
	bool cross = r->referrer != NULL && !site_same(r->referrer, url);
	const char *within = r->within;
	bool pieces = false;
	struct flow flow = { .url = url, .part = strchr(r->url, '#') };

	*redirect = NULL;
	free(r->heads);
	r->heads = NULL;
	if (!url_split(url, &u))
		return FAILED;
	if (within == NULL && r->top != NULL && !site_same(r->top, url))
		within = url_split(r->top, &outer) && outer.host[0] != '\0' ?
		    site_of(outer.host) : "local";
	secure = strcmp(u.scheme, "https") == 0;
	snprintf(key, sizeof(key), "%s %s %d", u.scheme, u.host, u.port);
	c = conn_get(&u, key, r, fresh, &r->error);
	if (c == NULL)
		return FAILED;

	buf_printf(&ask, "%s ", r->method != NULL ? r->method : post ? "POST" :
	    "GET");
	if (!secure && proxy_for(&u, &proxy))
		buf_printf(&ask, "http://%s:%d", u.host, u.port);
	if (u.path_len == 0 || u.path[0] != '/')
		buf_char(&ask, '/');
	buf_add(&ask, u.path, u.path_len);
	buf_str(&ask, " HTTP/1.1\r\nHost: ");
	buf_printf(&ask, strchr(u.host, ':') != NULL ? "[%s]" : "%s", u.host);
	if (u.port != (secure ? 443 : 80))
		buf_printf(&ask, ":%d", u.port);
	/* What a page loads is asked for as the page itself was. */
	buf_printf(&ask, "\r\nUser-Agent: %s\r\nAccept: ", compat_for(r->top !=
	    NULL ? r->top : r->what != 0 && r->referrer != NULL ? r->referrer :
	    url) ? NET_COMPAT : NET_AGENT);
	buf_str(&ask, r->method != NULL ? "*/*" : r->picture ? "image/avif,"
	    "image/webp,image/png,image/jpeg,image/gif,image/svg+xml,*/*;q=0.1" :
	    r->what != 0 ?
	    "text/css,*/*;q=0.5" :
	    "text/html,application/xhtml+xml,*/*;q=0.8");
	buf_str(&ask, "\r\nAccept-Language: en;q=0.9,*;q=0.5\r\n"
	    "Connection: keep-alive\r\n");
	/* A part of what's packed would be useless. */
	buf_printf(&ask, "Accept-Encoding: %s\r\n", r->headers != NULL &&
	    find_in(r->headers, "Range:") != NULL ? "identity" :
	    "gzip, deflate");
	/* Another site's page gets nothing that's meant for the user. */
	if (!r->blind && !(cross && r->what != 0))
		cookies_add(&ask, &u, cross, post, within);
	if (r->headers != NULL)
		buf_str(&ask, r->headers);
	if (r->old != NULL)
		shelf_ask(r->old, &ask);
	if (r->referrer != NULL) {
		struct url from;

		/* Only the site, not which page of it. */
		if (url_split(r->referrer, &from) && from.port != 0 &&
		    (secure || strcmp(from.scheme, "http") == 0)) {
			buf_printf(&ask, "Referer: %s://%s", from.scheme,
			    from.host);
			if (from.port != (strcmp(from.scheme, "https") == 0 ?
			    443 : 80))
				buf_printf(&ask, ":%d", from.port);
			buf_str(&ask, "/\r\n");
		}
	}
	if (post && r->body_type != NULL)
		buf_printf(&ask, "Content-Type: %s\r\n", r->body_type);
	if (post || (r->method != NULL && strcmp(r->method, "GET") != 0 &&
	    strcmp(r->method, "HEAD") != 0 && strcmp(r->method, "OPTIONS") !=
	    0))
		buf_printf(&ask, "Content-Length: %zu\r\n", post ?
		    r->body_len : 0);
	buf_str(&ask, "\r\n");
	ok = conn_write(c, ask.p, ask.n, r) && (!post ||
	    conn_write(c, r->body, r->body_len, r));
	do {
		ok = ok && conn_line(c, &line, &most, r);
		if (!ok || !starts(line.p, "HTTP/")) {
			/* Sending something twice could buy it twice, but a
			 * closed connection hasn't taken it. */
			if (c->used && !r->stop && line.n == 0)
				result = AGAIN;
			else if (!r->stop)
				r->error = xprintf("%s closed the connection "
				    "without an answer.", u.host);
			goto out;
		}
		keep = !starts(line.p, "HTTP/1.0");
		r->status = line.p[strcspn(line.p, " ")] != '\0' ?
		    atoi(line.p + strcspn(line.p, " ")) : 0;
		while ((ok = conn_line(c, &line, &most, r)) && line.n > 0) {
			char *colon = strchr(line.p, ':'), *v;
			size_t n;

			if (colon == NULL)
				continue;
			n = (size_t)(colon - line.p);
			v = trimmed(colon + 1, strlen(colon + 1));
			if ((r->method != NULL || r->inside) && !same_n(line.p, n,
			    "set-cookie"))
				buf_printf(&heads, "%.*s: %s\n", (int)n,
				    line.p, v);
			if (r->what == WHAT_PAGE && is_rule(line.p, n))
				rule_add(r, line.p, n, v);
			if (same_n(line.p, n, "content-length"))
				length = strtoull(v, NULL, 10);
			else if (same_n(line.p, n, "transfer-encoding"))
				chunked = find_in(v, "chunked") != NULL;
			else if (same_n(line.p, n, "connection"))
				keep = find_in(v, "close") == NULL;
			else if (same_n(line.p, n, "content-type"))
				type_set(r, v);
			else if (same_n(line.p, n, "content-encoding")) {
				free(packed);
				packed = xstrdup(v);
			} else if (same_n(line.p, n, "alt-svc") && secure)
				h3_heard(key, &u, v);
			else if (same_n(line.p, n, "location")) {
				free(location);
				location = xstrdup(v);
			} else if (same_n(line.p, n, "refresh")) {
				free(r->refresh);
				r->refresh = xstrdup(v);
			} else if (same_n(line.p, n, "set-cookie")) {
				if (!r->blind && !(cross && r->what != 0))
					cookie_set(&u, v, false,
					    within);
			} else if (same_n(line.p, n, "cache-control"))
				keep_said(r, v);
			else if (same_n(line.p, n, "expires") && !r->aged) {
				r->keeps = date_read(v) - time(NULL);
				r->said = true;
			} else if (same_n(line.p, n, "age"))
				age = strtoll(v, NULL, 10);
			else if (same_n(line.p, n, "vary"))
				r->never = r->never || only_for_some(v);
			else if (same_n(line.p, n, "etag")) {
				free(r->etag);
				r->etag = xstrdup(v);
			} else if (same_n(line.p, n, "last-modified")) {
				free(r->changed);
				r->changed = xstrdup(v);
			}
			else if (same_n(line.p, n, "content-disposition") &&
			    starts(v, "attachment")) {
				r->save = true;
				free(r->name);
				r->name = parameter(v, "filename");
			}
			free(v);
		}
	} while (ok && r->status >= 100 && r->status < 200);
	/* It was on its way, or somewhere in between, for so long. */
	if (r->said && age > 0)
		r->keeps -= age < r->keeps ? age : r->keeps;
	if (r->status == 204 || r->status == 304 || (r->method != NULL &&
	    strcmp(r->method, "HEAD") == 0)) {
		length = 0;
		chunked = false;
	}
	/* As a page, a film or sound is asked for again by its player, and what
	 * can't be shown is a file. */
	if (ok && r->what == 0 && r->method == NULL && r->type != NULL &&
	    r->status >= 200 && r->status < 300 && !r->save) {
		if (net_plays(r->type)) {
			length = 0;
			chunked = keep = false;
		} else
			r->save = !shows(r->type);
	}
	free(r->heads);
	r->heads = heads.p;
	memset(&heads, 0, sizeof(heads));
	r->save = r->save || r->what == WHAT_SAVE;
	r->size = packed == NULL && !chunked && length < SIZE_MAX / 2 ?
	    (int64_t)length : -1;
	if (net_saves && r->save && (r->what == WHAT_PAGE || r->what ==
	    WHAT_SAVE)) {
		pieces = true;
		r->flow = true;
		stand_in();		/* This can take long. */
	}
	if (r->flow && ok && (location == NULL || r->status < 300 ||
	    r->status >= 400) && (packed == NULL || same(packed, "gzip"))) {
		flow.z = packed != NULL ? gunzip_new() : NULL;
		flow.pieces = pieces;
		r->now = &flow;
	} else if (r->peeks && ok && r->status == 200 && !r->save && r->type !=
	    NULL && starts(r->type, "text/html") && (packed == NULL ||
	    same(packed, "gzip"))) {
		flow.z = packed != NULL ? gunzip_new() : NULL;
		r->now = &flow;
	}
	if (chunked) {
		for (;;) {
			char *end;
			size_t n;

			ok = ok && conn_line(c, &line, &most, r);
			if (!ok)
				break;
			n = strtoull(line.p, &end, 16);
			if (end == line.p || n > BODY_MOST) {
				ok = false;
				break;
			}
			if (n == 0) {
				while ((ok = conn_line(c, &line, &most, r)) &&
				    line.n > 0)
					;
				break;
			}
			most = HEAD_MOST;
			ok = conn_body(c, &r->data, n, r) &&
			    conn_line(c, &line, &most, r);
		}
	} else {
		if (length == SIZE_MAX)
			keep = false;
		ok = ok && conn_body(c, &r->data, length, r);
	}
	if (!ok) {
		const char *why = NULL;
		bool unsafe;

		/* A part of a page or picture is better than nothing, but not
		 * a part of a file, nor what somebody has changed. */
		keep = false;
		if (c->tls != NULL)
			why = tls_error(c->tls, &unsafe);
		if (!r->stop && (r->data.n == 0 || flow.begun || why != NULL || r->save ||
		    r->type == NULL || (!starts(r->type, "text/") &&
		    !starts(r->type, "image/")))) {
			r->error = xprintf("The connection to %s broke off%s%s"
			    ".", u.host, why != NULL ? ": " : "", why != NULL ?
			    why : "");
			buf_free(&r->data);
			goto out;
		}
	}
	if (flow.begun) {
		struct buf rest = { 0 };

		ok = flow_take(r, &rest);
		buf_free(&r->data);
		r->data = rest;
	} else if (flow.seen > 0 && flow.z != NULL) {
		/* Much of it is unpacked already. */
		ok = (!flow.bad && gunzip_more(flow.z, r->data.p + flow.seen,
		    r->data.n - flow.seen, &flow.out, BODY_MOST)) ||
		    flow.out.n > 0;
		buf_free(&r->data);
		r->data = flow.out;
		memset(&flow.out, 0, sizeof(flow.out));
	} else
		ok = packed == NULL || unpack(r, packed);
	if (!ok) {
		r->error = xprintf("%s sent something that can't be "
		    "unpacked.", u.host);
		goto out;
	}
	r->secure = secure;
	if (keep && c->at == c->n) {
		conn_keep(c);
		c = NULL;
	}
	if (location != NULL && r->status >= 300 && r->status < 400) {
		*redirect = url_join(url, location);
		if (*redirect != NULL && !starts(*redirect, "http")) {
			free(*redirect);
			*redirect = NULL;
		}
	}
	result = DONE;
out:
	r->now = NULL;
	gunzip_free(flow.z);
	buf_free(&flow.out);
	buf_free(&heads);
	conn_free(c);
	free(location);
	free(packed);
	buf_free(&line);
	buf_free(&ask);
	return result;
}

/* Forget what a redirect said besides where to go. */
static void
clean(struct request *r)
{
	buf_free(&r->data);
	free(r->type);
	free(r->charset);
	free(r->name);
	free(r->refresh);
	free(r->rules);
	free(r->etag);
	free(r->changed);
	r->type = r->charset = r->name = r->refresh = r->etag = r->changed =
	    r->rules = NULL;
	r->save = false;
	r->status = 0;
	r->keeps = 600;
	r->aged = r->said = r->never = false;
}

static void
get_http(struct request *r)
{
	bool post = r->body != NULL;
	char *url = xstrndup(r->url, strcspn(r->url, "#")), *next = NULL;
	const char *frag = strchr(r->url, '#');
	bool was_secure = false;
	int hop;

	for (hop = 0; hop < HOPS && !r->stop; hop++) {
		enum result result = ask_once(r, url, post, false, &next);

		if (result == AGAIN) {
			clean(r);
			result = ask_once(r, url, post, true, &next);
			if (result == AGAIN && r->error == NULL)
				r->error = xstrdup("The connection broke off.");
		}
		if (result != DONE || next == NULL)
			break;
		/* From an encrypted page to one that isn't: only if it's the
		 * page itself, where the user can see it. */
		was_secure = was_secure || r->secure;
		if (was_secure && r->what != 0 && !starts(next, "https:")) {
			free(next);
			next = NULL;
			break;
		}
		if (r->status != 307 && r->status != 308) {
			post = false;
			if (r->method != NULL && strcmp(r->method, "HEAD") !=
			    0) {
				free(r->method);
				r->method = xstrdup("GET");
			}
		}
		if (r->method != NULL) {
			struct url a, b;

			/* What was for one site isn't for another. */
			if (!url_split(url, &a) || !url_split(next, &b) ||
			    strcmp(a.host, b.host) != 0) {
				free(r->headers);
				r->headers = NULL;
			}
		}
		clean(r);
		shelf_free(r->old);	/* That was for the first address. */
		r->old = NULL;
		if (strchr(next, '#') != NULL)
			frag = NULL;
		free(url);
		url = next;
		next = NULL;
	}
	if (hop == HOPS)
		r->error = xstrdup("The site only sends from one address to "
		    "the next, without an end.");
	r->final = frag != NULL ? xprintf("%s%s", url, frag) : xstrdup(url);
	free(url);
}

static const char *
type_by_name(const char *path)
{
	static const struct { const char *end, *type; } types[] = {
		{ ".html", "text/html" }, { ".htm", "text/html" },
		{ ".xhtml", "text/html" }, { ".css", "text/css" },
		{ ".png", "image/png" }, { ".jpg", "image/jpeg" },
		{ ".jpeg", "image/jpeg" }, { ".gif", "image/gif" },
		{ ".svg", "image/svg+xml" }, { ".webp", "image/webp" },
		{ ".avif", "image/avif" },
		{ ".webm", "video/webm" }, { ".mkv", "video/x-matroska" },
		{ ".mp4", "video/mp4" }, { ".m4v", "video/mp4" },
		{ ".m4a", "audio/mp4" }, { ".aac", "audio/aac" }, { ".mp3", "audio/mpeg" },
		{ ".ogg", "audio/ogg" }, { ".oga", "audio/ogg" },
		{ ".opus", "audio/ogg" }, { ".flac", "audio/flac" },
		{ ".wav", "audio/wav" }, { ".mka", "audio/x-matroska" },
		{ ".js", "text/javascript" }, { ".mjs", "text/javascript" },
		{ ".json", "application/json" }, { ".bmp", "image/bmp" },
		{ ".ico", "image/x-icon" }, { ".woff2", "font/woff2" },
		{ ".woff", "font/woff" }, { ".ttf", "font/ttf" },
		{ ".otf", "font/otf" },
	};
	size_t n = strlen(path);
	int i;

	for (i = 0; i < COUNT(types); i++)
		if (n > strlen(types[i].end) &&
		    same(path + n - strlen(types[i].end), types[i].end))
			return types[i].type;
	return "text/plain";
}

/* A page can only ask for what it could use. So what it can't is never in its
 * process, not even for a moment. */
static bool
file_fits(const struct request *r)
{
	return r->what == WHAT_CSS ? starts(r->type, "text/css") || starts(
	    r->type, "text/javascript") : r->what == WHAT_PICTURE ? starts(
	    r->type, "image/") : r->what == WHAT_FONT ? starts(r->type,
	    "font/") : r->what != WHAT_ASK || net_plays(r->type);
}

static void
get_file(struct request *r)
{
	struct stat st;
	char part[16384], *path, *page = NULL;
	const char *range;
	size_t most = BODY_MOST;
	off_t from = 0;
	ssize_t got;
	int fd = -1;

	r->final = xstrdup(r->url);
	path = url_path(r->url);
	if (path == NULL) {
		r->error = xstrdup("That isn't a file.");
		return;
	}
	/* What the user wants to see can be anywhere, but what a page wants is
	 * only looked for around it. */
	if ((r->what != WHAT_PAGE && r->what != WHAT_SAVE) || r->inside) {
		page = r->referrer != NULL ? url_path(r->referrer) : NULL;
		if (page == NULL)
			page = xstrdup("/");
	}
	r->type = xstrdup(type_by_name(path));
	if (!file_fits(r))
		r->error = xstrdup("That's another kind of file.");
	else
		fd = hands_open(path, page, &r->error);
	free(page);
	if (fd < 0 || fstat(fd, &st) != 0) {
		if (fd >= 0)
			close(fd);
		free(path);
		return;
	}
	r->status = 200;
	if (r->what == 0 && r->method == NULL && net_plays(r->type))
		most = 0;	/* Its player asks for it. */
	/* A film can be too large to have all of it. */
	range = r->headers != NULL ? find_in(r->headers, "range: bytes=") :
	    NULL;
	if (range != NULL) {
		from = (off_t)strtoll(range + 13, NULL, 10);
		most = 4 << 20;
		r->status = from >= 0 && from < st.st_size && lseek(fd, from,
		    SEEK_SET) == from ? 206 : 416;
		if (r->status == 416)
			most = 0;
	}
	while (r->data.n < most && !r->stop && (got = read(fd, part,
	    most - r->data.n < sizeof(part) ? most - r->data.n :
	    sizeof(part))) > 0)
		buf_add(&r->data, part, (size_t)got);
	close(fd);
	if (r->status == 206)
		r->heads = xprintf("Content-Range: bytes %lld-%lld/%lld\n",
		    (long long)from, (long long)from + (long long)r->data.n -
		    1, (long long)st.st_size);
	free(path);
}

/* data:text/plain;base64,SGVsbG8= */
void
net_data(struct request *r)
{
	const char *head = r->url + 5, *comma = strchr(head, ','), *p;
	char *type, *raw;
	size_t n, i;

	r->final = xstrdup(r->url);
	if (comma == NULL)
		return;
	type = xstrndup(head, (size_t)(comma - head));
	raw = url_unescape(comma + 1, strcspn(comma + 1, "#"), &n);
	p = find_in(type, ";base64");
	r->heads = xprintf("Content-Type: %s%.*s\r\n", type[0] == '\0' ?
	    "text/plain;charset=US-ASCII" : type[0] == ';' ? "text/plain" : "",
	    (int)(p != NULL ? (size_t)(p - type) : strlen(type)), type);
	type_set(r, type[0] == '\0' || type[0] == ';' ? "text/plain" : type);
	if (p != NULL) {
		uint32_t hold = 0;
		int bits = 0;

		for (i = 0; i < n; i++) {
			int c = (uint8_t)raw[i], v;

			v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' &&
			    c <= 'z' ? c - 'a' + 26 : is_digit(c) ?
			    c - '0' + 52 : c == '+' || c == '-' ? 62 :
			    c == '/' || c == '_' ? 63 : -1;
			if (v < 0)
				continue;
			hold = hold << 6 | (uint32_t)v;
			bits += 6;
			if (bits >= 8) {
				bits -= 8;
				buf_char(&r->data, (char)(hold >> bits));
			}
		}
	} else
		buf_add(&r->data, raw, n);
	r->status = 200;
	free(raw);
	free(type);
}

/* It's all there: whoever asked can have it. */
static void
finish(struct request *r)
{
	if (r->final == NULL)
		r->final = xstrdup(r->url);
	if (r->save && r->name == NULL)
		r->name = name_of(r->final);
	hand_over(r);
}

/* From the shelf, or the network, and then onto the shelf */
static void
get_kept(struct request *r)
{
	struct buf b = { 0 };
	struct shelved *s = NULL;
	bool fresh = false, asked = false, put;
	unsigned turn = r->turn;
	char *key;

	s = shelf_get(r->key, &fresh);
	if (s != NULL && fresh && r->newer == 0) {
		shelf_use(s, r);
		shelf_free(s);
		finish(r);
		return;
	}
	r->old = s;
	get_http(r);
	s = r->old;
	r->old = NULL;
	if (s != NULL && r->status == 304 && r->error == NULL) {
		shelf_use(s, r);
		asked = true;
	}
	shelf_free(s);
	/* One that's asked about every time doesn't have to be written every
	 * time. */
	put = !(asked && r->keeps <= 0) && shelf_pack(r, &b);
	key = xstrdup(r->key);
	finish(r);	/* The one who waits for it comes first. */
	if (put)
		shelf_put(key, &b, turn);
	free(key);
	buf_free(&b);
}

/* A connection for whoever comes next */
static void
greet(struct request *r)
{
	struct conn *c;
	struct url u;
	char key[300];

	if (!url_split(r->url, &u))
		return;
	snprintf(key, sizeof(key), "%s %s %d", u.scheme, u.host, u.port);
	c = conn_get(&u, key, r, false, &r->error);
	if (c != NULL && c->lane == NULL)
		conn_keep(c);
	else
		conn_free(c);		/* only its lane */
}

static void *
work(void *arg)
{
	(void)arg;
	worker = true;
	while (!replaced) {
		struct request *r;

		pthread_mutex_lock(&lock);
		while (todo == NULL)
			pthread_cond_wait(&wake, &lock);
		r = todo;
		todo = r->next;
		if (todo == NULL)
			todo_end = &todo;
		pthread_mutex_unlock(&lock);

		if (r->greets) {
			greet(r);
			net_free(r);
			continue;
		}
		if (r->stop)
			;
		else if (starts(r->url, "file:"))
			get_file(r);
		else if (starts(r->url, "data:"))
			net_data(r);
		else if (r->key != NULL) {
			get_kept(r);
			continue;
		} else if (starts(r->url, "http:") || starts(r->url, "https:"))
			get_http(r);
		else
			r->error = xprintf("bryBrowser doesn't know what to do with "
			    "\"%.*s\" addresses.",
			    (int)strcspn(r->url, ":") > 40 ? 40 :
			    (int)strcspn(r->url, ":"), r->url);
		finish(r);
	}
	pthread_mutex_lock(&lock);
	extra--;
	pthread_mutex_unlock(&lock);
	return NULL;
}

void
net_start(void)
{
	pthread_t t;
	int i;

	if (pipe(pipe_fd) != 0) {
		perror("bryBrowser: pipe");
		exit(1);
	}
	for (i = 0; i < 2; i++) {
		fcntl(pipe_fd[i], F_SETFL, O_NONBLOCK);
		fcntl(pipe_fd[i], F_SETFD, FD_CLOEXEC);
	}
	pthread_attr_init(&apart);
	pthread_attr_setdetachstate(&apart, PTHREAD_CREATE_DETACHED);
	pthread_attr_setstacksize(&apart, 1 << 20);
	for (i = 0; i < THREADS; i++)
		if (pthread_create(&t, &apart, work, NULL) != 0 && i == 0) {
			fputs("bryBrowser: no thread can be started\n", stderr);
			exit(1);
		}
}

/* ---- Style sheets and pictures that were there before ----
 * Kept apart for each site that asks: another one could find out from how fast
 * it comes where the user has been. */

struct again {
	struct again *next;
	char *key;
	char *final, *type, *charset, *heads;
	struct buf data;
	int64_t until, when, came;
	int status;
	bool secure;
	bool once;		/* only for the page that it came early for */
};

enum { KEPT_MOST = 96 << 20, KEPT_ONE = 12 << 20 };

static struct again *kept;
static size_t kept_size;

/* What it's kept under: the site that it's for, the address, and what else
 * makes a difference. NULL if it isn't kept. */
static char *
key_of(const struct request *r)
{
	/* What's kept for one site isn't used for another, not even in a
	 * frame. */
	const char *from = r->top != NULL ? r->top : r->referrer;
	struct url u;

	/* Fonts from other sites come with a line that says who may. */
	if (r->what == 0 || (r->method != NULL && !r->lasts) ||
	    r->body != NULL || from == NULL || !starts(r->url, "http") ||
	    !url_split(from, &u))
		return NULL;
	return xprintf("%s\n%s\n%s%s", site_of(u.host), r->url, r->headers !=
	    NULL ? r->headers : "", compat_for(from) ? "+" : "");
}

static char *
text_or(const char *s)
{
	return s != NULL ? xstrdup(s) : NULL;
}

static void
kept_free(struct again *k)
{
	kept_size -= k->data.n;
	free(k->key);
	free(k->final);
	free(k->type);
	free(k->heads);
	free(k->charset);
	buf_free(&k->data);
	free(k);
}

static struct again **
kept_find(const char *key)
{
	struct again **at;

	for (at = &kept; *at != NULL; at = &(*at)->next)
		if (strcmp((*at)->key, key) == 0)
			return at;
	return NULL;
}

/* Only the main thread does this. */
static void
kept_add(const struct request *r)
{
	struct again *k, **at, **old;

	if (r->key == NULL || r->turn != shelf_turn() || r->status != 200 ||
	    r->error != NULL || r->stop || (r->keeps <= 0 && !r->early) ||
	    r->data.n > KEPT_ONE || r->data.n == 0)
		return;
	if ((at = kept_find(r->key)) != NULL) {
		k = *at;
		*at = k->next;
		kept_free(k);
	}
	k = xcalloc(1, sizeof(*k));
	k->key = xstrdup(r->key);
	k->final = text_or(r->final);
	k->type = text_or(r->type);
	k->charset = text_or(r->charset);
	k->heads = text_or(r->heads);
	buf_add(&k->data, r->data.p, r->data.n);
	k->status = r->status;
	k->secure = r->secure;
	k->when = k->came = now_ms();
	k->once = r->keeps <= 0;
	k->until = k->when + (k->once ? 30 : r->keeps < 1000000 ? r->keeps :
	    1000000) * 1000;
	k->next = kept;
	kept = k;
	kept_size += k->data.n;
	while (kept_size > KEPT_MOST) {
		for (old = at = &kept; *at != NULL; at = &(*at)->next)
			if ((*at)->when < (*old)->when)
				old = at;
		k = *old;
		*old = k->next;
		kept_free(k);
	}
}

void
net_forget(const char *host)
{
	const char *site = host != NULL ? site_of(host) : "";
	size_t n = strlen(site);
	struct again *k, **at;

	for (at = &kept; (k = *at) != NULL;)
		if (host == NULL || (strncmp(k->key, site, n) == 0 &&
		    k->key[n] == '\n')) {
			*at = k->next;
			kept_free(k);
		} else
			at = &k->next;
	shelf_forget(host != NULL ? site : NULL);
	h3_forget(host);
}

static void
kept_use(const struct again *k, struct request *r)
{
	r->final = text_or(k->final);
	r->type = text_or(k->type);
	r->charset = text_or(k->charset);
	r->heads = text_or(k->heads);
	buf_add(&r->data, k->data.p, k->data.n);
	r->status = k->status;
	r->secure = k->secure;
	r->keeps = 0;
}

static bool
kept_get(struct request *r)
{
	struct again **at, *k;

	if (r->key == NULL || (at = kept_find(r->key)) == NULL)
		return false;
	k = *at;
	if (k->until < now_ms() || k->came < r->newer) {
		*at = k->next;
		kept_free(k);
		return false;
	}
	k->when = now_ms();
	kept_use(k, r);
	if (k->once && !r->early) {
		*at = k->next;
		kept_free(k);
	}
	return true;
}

/* ---- Those that are on their way ----
 * Two that want the same get it at once. Only the main thread looks at these. */

static struct request *asked;

static bool
join(struct request *r)
{
	struct request *q;

	for (q = asked; q != NULL; q = q->mate)
		if (!q->stop && q->since >= r->newer && strcmp(q->key, r->key)
		    == 0) {
			r->mate = q->joined;
			q->joined = r;
			return true;
		}
	r->mate = asked;
	asked = r;
	return false;
}

/* It came, so the others have it, too. */
static void
joined_give(struct request *r)
{
	struct request **at, *q;

	for (at = &asked; *at != r; at = &(*at)->mate)
		if (*at == NULL)
			return;
	*at = r->mate;
	while ((q = r->joined) != NULL) {
		r->joined = q->mate;
		q->mate = NULL;
		if (r->status != 0 && r->error == NULL && !r->stop) {
			kept_use(&(struct again){ .final = r->final, .type =
			    r->type, .charset = r->charset, .heads = r->heads,
			    .data = r->data, .status = r->status, .secure =
			    r->secure }, q);
			hand_over(q);
		} else if (r->stop || r->early || r->error == NULL)
			net_ask(q);
		else {
			q->error = xstrdup(r->error);
			hand_over(q);
		}
	}
}

void
net_wake(void)
{
	/* If it's full, the reader wakes up anyway. */
	while (write(pipe_fd[1], "", 1) < 0 && errno == EINTR)
		continue;
}

void
net_ask(struct request *r)
{
	r->since = now_ms();
	r->next = NULL;
	r->keeps = 600;
	r->key = key_of(r);
	r->turn = shelf_turn();
	if (kept_get(r)) {
		hand_over(r);
		return;
	}
	if (r->key != NULL && join(r))
		return;
	pthread_mutex_lock(&lock);
	*todo_end = r;
	todo_end = &r->next;
	pthread_cond_signal(&wake);
	pthread_mutex_unlock(&lock);
}

void
net_greet(const char *url)
{
	static struct { char key[300]; int64_t then; } lately[16];
	char key[300];
	struct request *r;
	struct url u;
	int64_t now = now_ms();
	int i, oldest = 0;

	if ((!starts(url, "https:") && !starts(url, "http:")) ||
	    !url_split(url, &u) || u.host[0] == '\0')
		return;
	snprintf(key, sizeof(key), "%s %s %d", u.scheme, u.host, u.port);
	for (i = 0; i < COUNT(lately); i++) {
		if (strcmp(lately[i].key, key) == 0 && now -
		    lately[i].then < IDLE_MS)
			return;
		if (lately[i].then < lately[oldest].then)
			oldest = i;
	}
	strcpy(lately[oldest].key, key);
	lately[oldest].then = now;
	r = xcalloc(1, sizeof(*r));
	r->url = xstrdup(url);
	r->greets = true;
	pthread_mutex_lock(&lock);
	*todo_end = r;
	todo_end = &r->next;
	pthread_cond_signal(&wake);
	pthread_mutex_unlock(&lock);
}

int
net_fd(void)
{
	return pipe_fd[0];
}

struct request *
net_done(void)
{
	struct request *r;
	char some[64];

	while (read(pipe_fd[0], some, sizeof(some)) > 0)
		;
	pthread_mutex_lock(&lock);
	r = done;
	if (r != NULL) {
		done = r->next;
		if (done == NULL)
			done_end = &done;
	}
	pthread_mutex_unlock(&lock);
	if (r != NULL && !r->part && r->key != NULL) {
		kept_add(r);
		joined_give(r);
	}
	return r;
}

void
net_stop(struct request *r)
{
	/* Others may still want it. */
	r->stop = r->joined == NULL;
}

void
net_free(struct request *r)
{
	if (r == NULL)
		return;
	clean(r);
	picture_free(r->pic);
	free(r->url);
	free(r->referrer);
	free(r->body);
	free(r->body_type);
	free(r->method);
	free(r->headers);
	free(r->heads);
	free(r->final);
	free(r->error);
	free(r->top);
	free(r->within);
	free(r->key);
	free(r);
}
