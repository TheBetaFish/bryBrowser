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

#include "net.h"
#include "picture.h"
#include "tls.h"

enum {
	THREADS = 8,
	WAIT_CONNECT = 15000,
	WAIT_READ = 30000,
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

/* ---- Connections ---- */

struct conn {
	int fd;
	struct tls *tls;
	char key[300];		/* scheme, host and port */
	int64_t since;
	bool used;		/* it has answered something before */
	char in[16384];
	size_t at, n;
};

static struct conn *idle[IDLE_MOST];

static void
conn_free(struct conn *c)
{
	if (c == NULL)
		return;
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

/* What a connection is used for right now */
struct wire {
	struct conn *c;
	struct request *r;
	int ms;				/* the longest to wait */
};

static ssize_t
wire_get(void *with, void *to, size_t n)
{
	struct wire *w = with;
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
	struct wire *w = with;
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
	struct wire w = { c, r, WAIT_READ };

	return c->tls != NULL ? tls_read(c->tls, &w, to, n) :
	    wire_get(&w, to, n);
}

static bool
conn_write(struct conn *c, const char *p, size_t n, struct request *r)
{
	struct wire w = { c, r, WAIT_READ };

	return c->tls != NULL ? tls_write(c->tls, &w, p, n) :
	    wire_send(&w, p, n);
}

/* One line, without its end. False at the end of the connection. */
static bool
conn_line(struct conn *c, struct buf *line, size_t *most, struct request *r)
{
	line->n = 0;
	buf_add(line, "", 0);
	for (;;) {
		if (c->at == c->n) {
			ssize_t n = conn_read(c, c->in, sizeof(c->in), r);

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
			ssize_t got = conn_read(c, c->in, sizeof(c->in), r);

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

static struct conn *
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
	if (!https)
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
	c->tls = tls_new(u->host, &way);
	if (!tls_connect(c->tls, &(struct wire){ c, r, WAIT_CONNECT })) {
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

/* ---- Cookies ---- */

struct cookie {
	struct cookie *next;
	char *name, *value, *domain, *path;
	bool exact;		/* only for this very host */
	bool secure;
	bool hidden;		/* from scripts */
	time_t until;		/* 0 is until the browser ends */
};

static struct cookie *cookies;

static bool
domain_fits(const char *host, const char *domain)
{
	size_t h = strlen(host), d = strlen(domain);

	return h == d ? strcmp(host, domain) == 0 : h > d &&
	    strcmp(host + h - d, domain) == 0 && host[h - d - 1] == '.' &&
	    !is_digit(host[h - 1]);
}

static bool
path_fits(const char *path, size_t len, const char *want)
{
	size_t n = strlen(want);

	return len >= n && strncmp(path, want, n) == 0 && (len == n ||
	    want[n - 1] == '/' || path[n] == '/' || path[n] == '?');
}

/* "Wed, 21 Oct 2026 07:28:00 GMT", and the older ways to write it */
static time_t
date_read(const char *s)
{
	static const char months[] = "janfebmaraprmayjunjulaugsepoctnovdec";
	int day = 0, month = -1, year = -1, h = 0, m = 0, sec = 0, n, k, i;
	int64_t days;

	while (*s != '\0') {
		if (is_digit(*s)) {
			n = 0;
			for (k = 0; is_digit(s[k]) && k < 5; k++)
				n = n * 10 + s[k] - '0';
			if (s[k] == ':') {
				if (sscanf(s, "%2d:%2d:%2d", &h, &m,
				    &sec) != 3)
					return 0;
				s += strspn(s, "0123456789:");
				continue;
			}
			if (day == 0 && k <= 2)
				day = n;
			else if (year < 0)
				year = n < 70 ? n + 2000 : n < 100 ? n + 1900 :
				    n;
			s += k;
		} else if (is_alpha(*s)) {
			for (k = 0; is_alpha(s[k]); k++)
				;
			for (i = 0; k >= 3 && i < 12; i++)
				if (same_n(s, 3, (char[]){ months[3 * i],
				    months[3 * i + 1], months[3 * i + 2],
				    '\0' }))
					month = i;
			s += k;
		} else
			s++;
	}
	if (day < 1 || day > 31 || month < 0 || year < 1970 || year > 9999)
		return 0;
	/* Days since 1970; a year begins in March here. */
	n = month < 2 ? year - 1 : year;
	k = month < 2 ? month + 10 : month - 2;
	days = 365ll * n + n / 4 - n / 100 + n / 400 + (153 * k + 2) / 5 + day -
	    1 - 719468;
	return (time_t)(days * 86400 + h * 3600 + m * 60 + sec);
}

/* Domains that many share: a site may not set a cookie for all of them. It's a
 * guess that covers names like co.uk; github.io and its like are listed. */
static bool
is_public(const char *domain)
{
	static const char *const shared[] = { "github.io", "gitlab.io",
	    "pages.dev", "workers.dev", "netlify.app", "vercel.app",
	    "herokuapp.com", "web.app", "firebaseapp.com", "blogspot.com",
	    "neocities.org", "codeberg.page", "fly.dev", "onrender.com",
	    "azurewebsites.net", "cloudfront.net", "s3.amazonaws.com" };
	const char *dot = strchr(domain, '.');
	int i;

	if (dot == NULL)
		return true;
	for (i = 0; i < COUNT(shared); i++)
		if (strcmp(domain, shared[i]) == 0)
			return true;
	return strchr(dot + 1, '.') == NULL && strlen(dot + 1) == 2 &&
	    dot - domain <= 3;
}

static void
cookie_set(const struct url *u, const char *line, bool script)
{
	const char *p = line + strcspn(line, ";"), *eq;
	struct cookie *c, **at, *old;
	size_t n;
	bool gone = false, refused = false, aged = false;

	eq = memchr(line, '=', (size_t)(p - line));
	if (eq == NULL || eq == line || strlen(line) > 8192)
		return;
	c = xcalloc(1, sizeof(*c));
	while (is_space(*line))
		line++;
	for (n = (size_t)(eq - line); n > 0 && is_space(line[n - 1]); n--)
		;
	c->name = xstrndup(line, n);
	eq++;
	while (eq < p && is_space(*eq))
		eq++;
	for (n = (size_t)(p - eq); n > 0 && is_space(eq[n - 1]); n--)
		;
	c->value = xstrndup(eq, n);
	while (*p == ';') {
		const char *name = p + 1 + strspn(p + 1, " \t"), *value;
		char *v;

		p = name + strcspn(name, ";");
		value = memchr(name, '=', (size_t)(p - name));
		n = (size_t)((value != NULL ? value : p) - name);
		v = value == NULL ? xstrdup("") :
		    xstrndup(value + 1, (size_t)(p - value - 1));
		if (same_n(name, n, "secure"))
			c->secure = true;
		else if (same_n(name, n, "httponly"))
			c->hidden = true;
		else if (same_n(name, n, "path") && v[0] == '/') {
			free(c->path);
			c->path = xstrdup(v);
		} else if (same_n(name, n, "domain") && v[0] != '\0') {
			char *d = v[0] == '.' ? v + 1 : v, *q;

			for (q = d; *q != '\0'; q++)
				*q = (char)lower(*q);
			if (!domain_fits(u->host, d))
				refused = true;
			else if (is_public(d))
				refused = strcmp(u->host, d) != 0;
			else {
				free(c->domain);
				c->domain = xstrdup(d);
			}
		} else if (same_n(name, n, "max-age")) {
			long age = strtol(v, NULL, 10);

			gone = age <= 0;
			aged = true;
			c->until = time(NULL) + (age > 34560000 ? 34560000 :
			    age);
		} else if (same_n(name, n, "expires") && !aged) {
			c->until = date_read(v);
			gone = c->until != 0 && c->until <= time(NULL);
		}
		free(v);
	}
	if (c->domain == NULL) {
		c->domain = xstrdup(u->host);
		c->exact = true;
	}
	if (c->path == NULL) {
		for (n = 0; n < u->path_len && u->path[n] != '?'; n++)
			;
		while (n > 1 && u->path[n - 1] != '/')
			n--;
		c->path = n > 1 ? xstrndup(u->path, n - 1) : xstrdup("/");
	}
	if ((c->secure && strcmp(u->scheme, "https") != 0) || (script &&
	    c->hidden))
		refused = true;
	pthread_mutex_lock(&lock);
	for (at = &cookies; !refused && *at != NULL; at = &(*at)->next)
		if (strcmp((*at)->name, c->name) == 0 &&
		    strcmp((*at)->domain, c->domain) == 0 &&
		    strcmp((*at)->path, c->path) == 0) {
			old = *at;
			if (script && old->hidden) {
				refused = true;
				break;
			}
			*at = old->next;
			free(old->name);
			free(old->value);
			free(old->domain);
			free(old->path);
			free(old);
			break;
		}
	if (refused || gone) {
		free(c->name);
		free(c->value);
		free(c->domain);
		free(c->path);
		free(c);
	} else {
		c->next = cookies;
		cookies = c;
	}
	pthread_mutex_unlock(&lock);
}

/* The registrable part of a host, roughly: to tell whose cookies they are. */
static const char *
site_of(const char *host)
{
	const char *p = host + strlen(host), *last = host;
	const char *digits = p > host && is_digit(p[-1]) ? host : NULL;

	if (digits != NULL)
		return host;
	while (p > host) {
		p--;
		if (p == host || p[-1] == '.') {
			last = p;
			if (!is_public(p))
				return p;
		}
	}
	return last;
}

static bool
cookie_fits(const struct cookie *c, const struct url *u, time_t now)
{
	return (c->until == 0 || c->until > now) && (!c->secure ||
	    strcmp(u->scheme, "https") == 0) && (c->exact ?
	    strcmp(c->domain, u->host) == 0 : domain_fits(u->host,
	    c->domain)) && path_fits(u->path, u->path_len, c->path);
}

char *
net_cookies(const char *url)
{
	time_t now = time(NULL);
	struct buf b = { 0 };
	struct cookie *c;
	struct url u;

	buf_add(&b, "", 0);
	if (!url_split(url, &u) || !starts(url, "http"))
		return b.p;
	pthread_mutex_lock(&lock);
	for (c = cookies; c != NULL; c = c->next)
		if (!c->hidden && cookie_fits(c, &u, now))
			buf_printf(&b, "%s%s=%s", b.n > 0 ? "; " : "", c->name,
			    c->value);
	pthread_mutex_unlock(&lock);
	return b.p;
}

void
net_cookie_set(const char *url, const char *line)
{
	struct url u;
	const char *p;

	for (p = line; *p != '\0'; p++)
		if ((uint8_t)*p < 32 || *p == 127)
			return;
	if (url_split(url, &u) && starts(url, "http"))
		cookie_set(&u, line, true);
}

static void
cookies_add(struct buf *ask, const struct url *u, const char *referrer)
{
	time_t now = time(NULL);
	struct cookie *c;
	struct url from;
	bool any = false;

	/* Those of other sites aren't sent, so nobody is followed around. */
	if (referrer != NULL && url_split(referrer, &from) &&
	    strcmp(site_of(from.host), site_of(u->host)) != 0)
		return;
	pthread_mutex_lock(&lock);
	for (c = cookies; c != NULL; c = c->next) {
		if (!cookie_fits(c, u, now))
			continue;
		buf_printf(ask, "%s%s=%s", any ? "; " : "Cookie: ", c->name,
		    c->value);
		any = true;
	}
	pthread_mutex_unlock(&lock);
	if (any)
		buf_str(ask, "\r\n");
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

/* Ask once. AGAIN means that an old connection turned out to be closed. */
static enum result
ask_once(struct request *r, const char *url, bool post, bool fresh,
    char **redirect)
{
	struct buf ask = { 0 }, line = { 0 }, heads = { 0 };
	char key[300], *location = NULL, *packed = NULL;
	size_t most = HEAD_MOST, length = SIZE_MAX;
	bool chunked = false, keep = true, ok, secure;
	struct conn *c = NULL;
	struct url u, proxy;
	enum result result = FAILED;

	*redirect = NULL;
	if (!url_split(url, &u))
		return FAILED;
	secure = strcmp(u.scheme, "https") == 0;
	snprintf(key, sizeof(key), "%s %s %d", u.scheme, u.host, u.port);
	if (!fresh)
		c = conn_kept(key);
	if (c == NULL)
		c = conn_open(&u, key, r, &r->error);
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
	buf_str(&ask, "\r\nUser-Agent: " NET_AGENT "\r\nAccept: ");
	buf_str(&ask, r->method != NULL ? "*/*" : r->picture ? "image/webp,image/png,image/jpeg,"
	    "image/gif,image/svg+xml,*/*;q=0.1" : r->what != 0 ?
	    "text/css,*/*;q=0.5" :
	    "text/html,application/xhtml+xml,*/*;q=0.8");
	buf_str(&ask, "\r\nAccept-Language: en;q=0.9,*;q=0.5\r\n"
	    "Accept-Encoding: gzip, deflate\r\nConnection: keep-alive\r\n");
	if (!r->blind)
		cookies_add(&ask, &u, r->picture || r->what != 0 ?
		    r->referrer : NULL);
	if (r->headers != NULL)
		buf_str(&ask, r->headers);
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
			if (r->method != NULL && !same_n(line.p, n,
			    "set-cookie"))
				buf_printf(&heads, "%.*s: %s\n", (int)n,
				    line.p, v);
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
			} else if (same_n(line.p, n, "location")) {
				free(location);
				location = xstrdup(v);
			} else if (same_n(line.p, n, "refresh")) {
				free(r->refresh);
				r->refresh = xstrdup(v);
			} else if (same_n(line.p, n, "set-cookie")) {
				if (!r->blind)
					cookie_set(&u, v, false);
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
	if (r->status == 204 || r->status == 304 || (r->method != NULL &&
	    strcmp(r->method, "HEAD") == 0)) {
		length = 0;
		chunked = false;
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
		if (!r->stop && (r->data.n == 0 || why != NULL || r->save ||
		    r->type == NULL || (!starts(r->type, "text/") &&
		    !starts(r->type, "image/")))) {
			r->error = xprintf("The connection to %s broke off%s%s"
			    ".", u.host, why != NULL ? ": " : "", why != NULL ?
			    why : "");
			buf_free(&r->data);
			goto out;
		}
	}
	if (packed != NULL && !unpack(r, packed)) {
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
	free(r->heads);
	r->heads = heads.p;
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
	r->type = r->charset = r->name = r->refresh = NULL;
	r->save = false;
	r->status = 0;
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
	};
	size_t n = strlen(path);
	int i;

	for (i = 0; i < COUNT(types); i++)
		if (n > strlen(types[i].end) &&
		    same(path + n - strlen(types[i].end), types[i].end))
			return types[i].type;
	return "text/plain";
}

static void
get_file(struct request *r)
{
	struct url u;
	struct stat st;
	char part[16384], *path;
	size_t n;
	ssize_t got;
	int fd;

	r->final = xstrdup(r->url);
	if (!url_split(r->url, &u))
		return;
	for (n = 0; n < u.path_len && u.path[n] != '?'; n++)
		;
	path = url_unescape(u.path, n, NULL);
	/* Not to wait for a pipe or a device. */
	fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
		r->error = xprintf("%s can't be opened: %s.", path, fd < 0 ?
		    strerror(errno) : "it isn't a file");
		if (fd >= 0)
			close(fd);
		free(path);
		return;
	}
	while ((got = read(fd, part, sizeof(part))) > 0 && !r->stop &&
	    r->data.n < BODY_MOST)
		buf_add(&r->data, part, (size_t)got);
	close(fd);
	r->status = 200;
	r->type = xstrdup(type_by_name(path));
	free(path);
}

/* data:text/plain;base64,SGVsbG8= */
static void
get_data(struct request *r)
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

static void *
work(void *arg)
{
	(void)arg;
	for (;;) {
		struct request *r;

		pthread_mutex_lock(&lock);
		while (todo == NULL)
			pthread_cond_wait(&wake, &lock);
		r = todo;
		todo = r->next;
		if (todo == NULL)
			todo_end = &todo;
		pthread_mutex_unlock(&lock);

		if (r->stop)
			;
		else if (starts(r->url, "file:"))
			get_file(r);
		else if (starts(r->url, "data:"))
			get_data(r);
		else if (starts(r->url, "http:") || starts(r->url, "https:"))
			get_http(r);
		else
			r->error = xprintf("bryBrowser doesn't know what to do with "
			    "\"%.*s\" addresses.",
			    (int)strcspn(r->url, ":") > 40 ? 40 :
			    (int)strcspn(r->url, ":"), r->url);
		if (r->final == NULL)
			r->final = xstrdup(r->url);
		if (r->save && r->name == NULL)
			r->name = name_of(r->final);
		if (r->picture && !r->stop && r->data.n > 0 &&
		    r->status >= 200 && r->status < 300) {
			r->pic = picture_decode((const uint8_t *)r->data.p,
			    r->data.n);
			if (r->pic != NULL)
				buf_free(&r->data);
		}

		pthread_mutex_lock(&lock);
		r->next = NULL;
		*done_end = r;
		done_end = &r->next;
		pthread_mutex_unlock(&lock);
		/* If it's full, the reader wakes up anyway. */
		while (write(pipe_fd[1], "", 1) < 0 && errno == EINTR)
			continue;
	}
	return NULL;
}

void
net_start(void)
{
	pthread_attr_t attr;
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
	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	pthread_attr_setstacksize(&attr, 1 << 20);
	for (i = 0; i < THREADS; i++)
		if (pthread_create(&t, &attr, work, NULL) != 0 && i == 0) {
			fputs("bryBrowser: no thread can be started\n", stderr);
			exit(1);
		}
	pthread_attr_destroy(&attr);
}

void
net_ask(struct request *r)
{
	r->since = now_ms();
	r->next = NULL;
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
	return r;
}

void
net_stop(struct request *r)
{
	r->stop = true;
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
	free(r);
}
