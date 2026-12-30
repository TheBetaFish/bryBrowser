/* SPDX-License-Identifier: 0BSD */
#include "shelf.h"
#include "crypto.h"
#include "keeper.h"
#include "wire.h"

#include <sys/stat.h>

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { MAGIC = 0x62727931, ONE_MOST = 12 << 20, YEAR = 365 * 24 * 3600 };

struct shelved {
	char *all;			/* the file, with all that follows */
	const char *final, *type, *charset, *heads, *etag, *changed;
	const char *data;
	size_t n;
	int64_t until, keeps;
};

/* One at a time talks to the helper. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic unsigned turn;

/* "site\naddress..." as the site's 16 digits, and 32 for all of it */
static void
file_name(const char *key, char name[56])
{
	uint8_t site[64], all[64];
	int i;

	hash_of(32, key, strcspn(key, "\n"), site);
	hash_of(32, key, strlen(key), all);
	for (i = 0; i < 8; i++)
		snprintf(name + 2 * i, 3, "%02x", site[i]);
	name[16] = '-';
	for (i = 0; i < 16; i++)
		snprintf(name + 17 + 2 * i, 3, "%02x", all[i]);
}

/* Was it written to the end? That's not to keep anybody out. */
static int64_t
sum_of(const char *p, size_t n)
{
	uint64_t h = 14695981039346656037u ^ n, v;

	for (; n >= 8; p += 8, n -= 8) {
		memcpy(&v, p, 8);
		h = (h ^ v) * 11400714819323198485u;
		h ^= h >> 32;
	}
	for (; n > 0; p++, n--)
		h = (h ^ (uint8_t)*p) * 1099511628211u;
	return (int64_t)(h ^ h >> 32);
}

static char *
file_all(int fd, size_t *n)
{
	struct stat st;
	size_t got = 0;
	char *p;

	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
	    st.st_size > ONE_MOST * 2)
		return NULL;
	*n = (size_t)st.st_size;
	p = xmalloc(*n + 1);
	while (got < *n) {
		ssize_t r = read(fd, p + got, *n - got);

		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0) {
			free(p);
			return NULL;
		}
		got += (size_t)r;
	}
	p[*n] = '\0';
	return p;
}

struct shelved *
shelf_get(const char *key, bool *fresh)
{
	struct shelved *s;
	struct reader r;
	char name[56], *all;
	const char *was;
	int64_t now = time(NULL), sum;
	size_t n;
	int fd;

	file_name(key, name);
	pthread_mutex_lock(&lock);
	fd = keeper_shelf_open(name);
	pthread_mutex_unlock(&lock);
	if (fd < 0)
		return NULL;
	all = file_all(fd, &n);
	close(fd);
	if (all == NULL)
		return NULL;
	r = (struct reader){ (const uint8_t *)all, (const uint8_t *)all + n,
	    false };
	s = xcalloc(1, sizeof(*s));
	s->all = all;
	if (get_int(&r) != MAGIC)
		r.bad = true;
	was = get_line(&r);
	s->final = get_line(&r);
	s->type = get_text(&r);
	s->charset = get_text(&r);
	s->heads = get_text(&r);
	s->etag = get_text(&r);
	s->changed = get_text(&r);
	s->until = get_int(&r);
	s->keeps = get_int(&r);
	sum = get_int(&r);
	s->data = get_bytes(&r, &s->n);
	if (r.bad || strcmp(was, key) != 0 || s->n == 0 || sum != sum_of(
	    s->data, s->n)) {
		shelf_free(s);
		return NULL;
	}
	/* If the clock was wrong back then, that's not for years. */
	*fresh = s->until > now && s->until <= now + YEAR;
	if (!*fresh && s->etag == NULL && s->changed == NULL) {
		shelf_free(s);
		return NULL;
	}
	return s;
}

void
shelf_free(struct shelved *s)
{
	if (s == NULL)
		return;
	free(s->all);
	free(s);
}

void
shelf_ask(const struct shelved *s, struct buf *ask)
{
	if (s->etag != NULL)
		buf_printf(ask, "If-None-Match: %s\r\n", s->etag);
	if (s->changed != NULL)
		buf_printf(ask, "If-Modified-Since: %s\r\n", s->changed);
}

static char *
copy_of(const char *s)
{
	return s != NULL ? xstrdup(s) : NULL;
}

/* This is in place of what there is. */
static void
take(char **to, const char *s)
{
	char *was = *to;

	*to = copy_of(s);
	free(was);
}

void
shelf_use(struct shelved *s, struct request *r)
{
	int64_t now = time(NULL);

	take(&r->final, s->final);
	take(&r->type, s->type);
	take(&r->charset, s->charset);
	take(&r->heads, s->heads);
	if (r->status == 304) {
		/* It may have said something new about that. */
		if (r->etag == NULL)
			take(&r->etag, s->etag);
		if (r->changed == NULL)
			take(&r->changed, s->changed);
		if (!r->said)
			r->keeps = s->keeps;
		r->said = true;
	} else
		r->keeps = s->until - now;
	r->status = 200;
	r->secure = true;
	buf_free(&r->data);
	buf_add(&r->data, s->data, s->n);
}

/* As it can be sent back in a line of its own */
static const char *
one_line(const char *s)
{
	const char *p;

	for (p = s; p != NULL && *p != '\0'; p++)
		if ((uint8_t)*p < 32 || *p == 127)
			return NULL;
	return s != NULL && *s != '\0' && p - s < 1000 ? s : NULL;
}

bool
shelf_pack(const struct request *r, struct buf *b)
{
	const char *etag = one_line(r->etag), *changed = one_line(r->changed);
	int64_t keeps = r->said ? r->keeps : 0;

	/* Where another address sends to can be somewhere else the next time. */
	if (r->final == NULL || strncmp(r->final, r->url, strcspn(r->url,
	    "#")) != 0 || (r->final[strcspn(r->url, "#")] != '\0' &&
	    r->final[strcspn(r->url, "#")] != '#'))
		return false;
	/* What came over an open connection could be anybody's. */
	if (r->status != 200 || r->error != NULL || r->stop || !r->secure ||
	    r->never || r->data.n == 0 || r->data.n > ONE_MOST || r->key ==
	    NULL || (keeps <= 0 && etag == NULL && changed == NULL))
		return false;
	keeps = keeps < 0 ? 0 : keeps > YEAR ? YEAR : keeps;
	put_int(b, MAGIC);
	put_text(b, r->key);
	put_text(b, r->final);
	put_text(b, r->type);
	put_text(b, r->charset);
	put_text(b, r->heads);
	put_text(b, etag);
	put_text(b, changed);
	put_int(b, time(NULL) + keeps);
	put_int(b, keeps);
	put_int(b, sum_of(r->data.p, r->data.n));
	put_bytes(b, r->data.p, r->data.n);
	return true;
}

unsigned
shelf_turn(void)
{
	return turn;
}

void
shelf_put(const char *key, const struct buf *b, unsigned was)
{
	char name[56];

	file_name(key, name);
	pthread_mutex_lock(&lock);
	if (was == turn)
		keeper_shelf_put(name, b->p, b->n);
	pthread_mutex_unlock(&lock);
}

void
shelf_forget(const char *site)
{
	char name[56] = "";

	if (site != NULL) {
		file_name(site, name);
		name[17] = '\0';
	}
	pthread_mutex_lock(&lock);
	turn++;
	keeper_shelf_forget(name);
	pthread_mutex_unlock(&lock);
}
