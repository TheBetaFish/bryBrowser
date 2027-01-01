/* SPDX-License-Identifier: 0BSD */
#include "lane.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* ---- The road ---- */

bool
road_start(struct road *r)
{
	int i;

	pthread_mutex_init(&r->m, NULL);
	if (pipe(r->wake) != 0) {
		r->wake[0] = r->wake[1] = -1;
		return false;
	}
	for (i = 0; i < 2; i++) {
		fcntl(r->wake[i], F_SETFL, O_NONBLOCK);
		fcntl(r->wake[i], F_SETFD, FD_CLOEXEC);
	}
	return true;
}

void
road_poke(struct road *r)
{
	if (write(r->wake[1], "", 1) < 0)
		return;			/* it's full, so it's awake */
}

void
road_end(struct road *r)
{
	pthread_mutex_destroy(&r->m);
	if (r->wake[0] >= 0) {
		close(r->wake[0]);
		close(r->wake[1]);
	}
}

/* ---- Its lanes ---- */

void
lane_start(struct lane *l, struct road *r)
{
	pthread_condattr_t how;

	l->road = r;
	pthread_condattr_init(&how);
	pthread_condattr_setclock(&how, CLOCK_MONOTONIC);
	pthread_cond_init(&l->came, &how);
	pthread_condattr_destroy(&how);
}

void
lane_end(struct lane *l)
{
	pthread_cond_destroy(&l->came);
	buf_free(&l->ask);
	buf_free(&l->body);
	buf_free(&l->in);
}

struct conn *
lane_conn(struct lane *l, const char *key)
{
	struct conn *c = xcalloc(1, sizeof(*c));

	c->fd = -1;
	c->lane = l;
	snprintf(c->key, sizeof(c->key), "%s", key);
	return c;
}

void
lane_ask(struct lane *l, lane_field f, void *with)
{
	char *line = l->ask.p, *next, *path, *end, *host = NULL, *p, *v;

	next = strstr(line, "\r\n") + 2;
	next[-2] = '\0';
	path = strchr(line, ' ');
	*path++ = '\0';
	end = strrchr(path, ' ');
	*end = '\0';
	for (p = next; (p = strchr(p, '\n')) != NULL; p++)
		if (starts(p + 1, "Host: "))
			host = p + 7;
	if (starts(next, "Host: "))
		host = next + 6;
	f(with, ":method", line, true);
	f(with, ":scheme", "https", true);
	v = host != NULL ? xstrndup(host, strcspn(host, "\r")) : xstrdup("");
	f(with, ":authority", v, true);
	free(v);
	f(with, ":path", path, false);
	for (line = next; *line != '\0' && *line != '\r'; line = next) {
		next = strstr(line, "\r\n");
		*next = '\0';
		next += 2;
		v = strchr(line, ':');
		if (v == NULL)
			continue;
		*v++ = '\0';
		while (*v == ' ')
			v++;
		for (p = line; *p != '\0'; p++)
			*p = (char)lower(*p);
		if (strcmp(line, "host") == 0 || strcmp(line, "connection") ==
		    0)
			continue;
		f(with, line, v, strcmp(line, "authorization") != 0 &&
		    strcmp(line, "content-length") != 0);
	}
	buf_free(&l->ask);
}

/* A header, in the form of HTTP/1.1 */
bool
answer_field(void *with, const char *name, size_t name_n, const char *value,
    size_t n)
{
	static const char *const not[] = { "connection", "keep-alive",
	    "proxy-connection", "transfer-encoding", "upgrade" };
	struct answer *w = with;
	size_t i;

	if (w->bad || w->b.n + name_n + n > HEADS_MOST) {
		w->bad = true;
		return true;		/* The rest has to be unpacked, too. */
	}
	for (i = 0; i < n; i++)
		if (value[i] == '\r' || value[i] == '\n')
			w->bad = true;
	for (i = 1; i < name_n; i++)
		if ((uint8_t)name[i] <= ' ' || name[i] == ':' || (uint8_t)
		    name[i] >= 127)
			w->bad = true;
	if (name_n == 0 || (uint8_t)name[0] <= ' ' || w->bad) {
		w->bad = true;
		return true;
	}
	if (name[0] == ':') {
		if (strcmp(name, ":status") != 0 || w->status || w->plain ||
		    n != 3 || !is_digit(value[0]) || !is_digit(value[1]) ||
		    !is_digit(value[2])) {
			w->bad = true;
			return true;
		}
		w->status = true;
		w->number = atoi(value);
		buf_printf(&w->b, "HTTP/1.1 %s \r\n", value);
		return true;
	}
	w->plain = true;
	for (i = 0; i < (size_t)COUNT(not); i++)
		if (same(name, not[i]))
			return true;
	buf_add(&w->b, name, name_n);
	buf_str(&w->b, ": ");
	buf_add(&w->b, value, n);
	buf_str(&w->b, "\r\n");
	return true;
}

bool
lane_hear(struct lane *l, const struct answer *a, bool ends)
{
	if (l->answered)	/* after the end: nobody wants those */
		return !a->status && ends;
	if (a->bad || !a->status || (a->number < 200 && ends))
		return false;
	buf_add(&l->in, a->b.p, a->b.n);
	buf_str(&l->in, "\r\n");
	l->answered = a->number >= 200;
	pthread_cond_broadcast(&l->came);
	return true;
}

/* ---- For net.c ---- */

bool
lane_write(struct conn *c, const char *p, size_t n)
{
	struct lane *l = c->lane;
	bool ok;

	pthread_mutex_lock(&l->road->m);
	ok = !l->broken;
	if (!l->said) {
		const char *size;

		buf_add(&l->ask, p, n);
		if (l->ask.n >= 4 && strcmp(l->ask.p + l->ask.n - 4,
		    "\r\n\r\n") == 0) {
			l->said = true;
			size = strstr(l->ask.p, "\r\nContent-Length: ");
			if (size != NULL)
				l->body_size = strtoull(size + 18, NULL, 10);
		}
	} else
		buf_add(&l->body, p, n);
	pthread_mutex_unlock(&l->road->m);
	road_poke(l->road);
	return ok;
}

ssize_t
lane_read(struct conn *c, void *to, size_t n, struct request *r, int ms)
{
	struct lane *l = c->lane;
	struct road *road = l->road;
	int64_t end = now_ms() + ms;
	size_t k;

	pthread_mutex_lock(&road->m);
	while (l->in.n == l->in_at && !l->ended && !l->broken) {
		struct timespec t;

		if (r->stop || now_ms() > end) {
			pthread_mutex_unlock(&road->m);
			return -1;
		}
		/* That's no reason for others to wait. */
		pthread_mutex_unlock(&road->m);
		net_stand_in();
		pthread_mutex_lock(&road->m);
		if (l->in.n > l->in_at || l->ended || l->broken)
			break;
		clock_gettime(CLOCK_MONOTONIC, &t);
		t.tv_nsec += 200000000;
		if (t.tv_nsec >= 1000000000) {
			t.tv_nsec -= 1000000000;
			t.tv_sec++;
		}
		pthread_cond_timedwait(&l->came, &road->m, &t);
	}
	k = l->in.n - l->in_at;
	if (k > n)
		k = n;
	if (k > 0) {
		memcpy(to, l->in.p + l->in_at, k);
		l->in_at += k;
		l->owed += k;
		if (l->in_at == l->in.n)
			l->in_at = l->in.n = 0;
		if (l->owed > LANE_WINDOW / 2)
			road_poke(road);
	} else if (l->broken)
		/* It can be asked again if that can't do any harm. */
		c->used = l->refused || (l->body_size == 0 && !l->answered);
	pthread_mutex_unlock(&road->m);
	return k > 0 ? (ssize_t)k : l->broken ? -1 : 0;
}

bool
lane_here(const struct lane *l)
{
	bool r;

	pthread_mutex_lock(&l->road->m);
	r = l->in.n > l->in_at;
	pthread_mutex_unlock(&l->road->m);
	return r;
}

void
lane_leave(struct lane *l, bool read)
{
	struct road *road = l->road;

	pthread_mutex_lock(&road->m);
	l->left = true;
	l->quit = !read;
	/* Not after this: it can be gone as soon as it's unlocked. */
	road_poke(road);
	pthread_mutex_unlock(&road->m);
}
