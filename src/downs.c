/* SPDX-License-Identifier: 0BSD */
#include "downs.h"
#include "keeper.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct down downs[DOWNS_MOST];
int ndowns;
void (*downs_news)(const struct down *d);

static void
news(const struct down *d)
{
	if (downs_news != NULL)
		downs_news(d);
}

static void
take_out(int i)
{
	free(downs[i].url);
	free(downs[i].name);
	free(downs[i].why);
	memmove(&downs[i], &downs[i + 1], sizeof(*downs) * (size_t)(ndowns - i -
	    1));
	ndowns--;
}

/* The last part of the address, as a file's name */
static char *
name_from(const char *url, const char *type)
{
	struct url u;
	size_t n;
	const char *end, *p;
	char *name;

	if (!url_split(url, &u) || starts(url, "data:"))
		return xstrdup("download");
	end = memchr(u.path, '?', u.path_len);
	end = end != NULL ? end : u.path + u.path_len;
	for (p = end; p > u.path && p[-1] != '/'; p--)
		;
	n = (size_t)(end - p);
	name = n > 0 ? url_unescape(p, n, NULL) : xstrdup(u.host);
	if (type != NULL && strstr(type, "html") != NULL && strstr(name,
	    ".htm") == NULL) {
		char *more = xprintf("%s.html", name);

		free(name);
		name = more;
	}
	return name;
}

static struct down *
begin(struct request *r, const struct request *first)
{
	static int last;
	struct down *d;
	char *name, *got = NULL;
	int i;

	for (i = 0; i < ndowns && ndowns == DOWNS_MOST; i++)
		if (downs[i].is != DOWN_COMES)
			take_out(i);
	if (ndowns == DOWNS_MOST)
		return NULL;
	d = &downs[ndowns++];
	memset(d, 0, sizeof(*d));
	d->id = ++last;
	d->url = xstrdup(first->final != NULL ? first->final : first->url);
	d->since = d->then = now_ms();
	d->size = first->size;
	d->fd = -1;
	name = first->name != NULL ? xstrdup(first->name) : name_from(d->url,
	    first->type);
	if (first->error == NULL || first->data.n > 0) {
		d->r = r;
		d->fd = keeper_download(name, &got);
	}
	d->name = got != NULL ? got : name;
	if (got != NULL)
		free(name);
	if (d->fd < 0) {
		d->is = DOWN_FAILED;
		d->ended = d->since;
		d->why = d->r == NULL ? xstrdup(first->error) : xprintf(
		    "It can't be written: %s", strerror(errno));
		d->r = NULL;
	}
	return d;
}

static void
failed(struct down *d, const char *why)
{
	if (d->fd >= 0) {
		close(d->fd);
		keeper_download_end(d->name, false);
	}
	d->fd = -1;
	d->r = NULL;
	d->ended = now_ms();
	d->is = why != NULL ? DOWN_FAILED : DOWN_STOPPED;
	d->why = why != NULL ? xstrdup(why) : NULL;
	news(d);
}

static bool
put(struct down *d, const struct buf *b)
{
	const char *p = b->p;
	size_t n = b->n;
	int64_t now = now_ms();

	while (n > 0) {
		ssize_t k = write(d->fd, p, n);

		if (k < 0 && errno == EINTR)
			continue;
		if (k <= 0) {
			char *why = xprintf("It can't be written: %s",
			    strerror(errno));

			failed(d, why);
			free(why);
			return false;
		}
		p += k;
		n -= (size_t)k;
	}
	d->got += (int64_t)b->n;
	if (now - d->then >= 1000) {
		double s = (double)(d->got - d->then_got) * 1000 / (double)(now -
		    d->then);

		d->speed = d->speed == 0 ? s : d->speed * 0.7 + s * 0.3;
		d->then = now;
		d->then_got = d->got;
	}
	return true;
}

static struct down *
of_request(const struct request *r)
{
	int i;

	for (i = 0; i < ndowns; i++)
		if (downs[i].r == r)
			return &downs[i];
	return NULL;
}

struct down *
down_piece(struct request *q)
{
	struct request *r = q->whole;
	struct down *d = of_request(r);
	bool new = d == NULL;

	/* It can have been stopped while this was on its way. */
	if (new && !r->stop)
		d = begin(r, q);
	if (d != NULL && d->is == DOWN_COMES)
		put(d, &q->data);
	if (d == NULL || d->is != DOWN_COMES)
		r->stop = true;
	r->ahead -= q->data.n;
	if (new && d != NULL)
		news(d);
	return d;
}

bool
down_end(struct request *r)
{
	struct down *d = of_request(r);

	if (d == NULL)
		return false;
	if (r->error != NULL) {
		failed(d, r->error);
		return true;
	}
	if (!put(d, &r->data))
		return true;
	if (close(d->fd) != 0) {
		d->fd = -1;
		failed(d, strerror(errno));
		return true;
	}
	d->fd = -1;
	d->r = NULL;
	d->is = DOWN_THERE;
	d->size = d->got;
	d->ended = now_ms();
	keeper_download_end(d->name, true);
	news(d);
	return true;
}

void
down_all(struct request *r)
{
	struct down *d = begin(r, r);

	if (d == NULL)
		return;
	if (d->is == DOWN_COMES)
		down_end(r);
	else
		news(d);
}

void
down_stop(struct down *d)
{
	if (d->is != DOWN_COMES)
		return;
	d->r->stop = true;
	failed(d, NULL);
}

void
downs_clear(void)
{
	int i;

	for (i = ndowns - 1; i >= 0; i--)
		if (downs[i].is != DOWN_COMES)
			take_out(i);
}

int
downs_coming(float *part)
{
	double got = 0, size = 0;
	int i, n = 0;

	for (i = 0; i < ndowns; i++)
		if (downs[i].is == DOWN_COMES) {
			n++;
			if (downs[i].size > 0) {
				got += (double)downs[i].got;
				size += (double)downs[i].size;
			}
		}
	*part = size > 0 ? (float)(got / size) : 0;
	return n;
}

static void
size_say(double n, char *to, size_t room)
{
	static const char *const unit[] = { "bytes", "KB", "MB", "GB", "TB" };
	int i = 0;

	while (n >= 1000 && i < COUNT(unit) - 1) {
		n /= 1000;
		i++;
	}
	snprintf(to, room, i == 0 || n >= 100 ? "%.0f %s" : "%.1f %s", n,
	    unit[i]);
}

void
down_say(const struct down *d, char *to, size_t room)
{
	char got[30], size[30], left[60] = "";

	size_say((double)d->got, got, sizeof(got));
	switch (d->is) {
	case DOWN_FAILED:
		snprintf(to, room, "%s", d->why != NULL ? d->why : "It failed");
		return;
	case DOWN_STOPPED:
		snprintf(to, room, "Stopped");
		return;
	case DOWN_THERE:
		snprintf(to, room, "%s", got);
		return;
	default:
		break;
	}
	if (d->size <= 0) {
		snprintf(to, room, "%s so far", got);
		return;
	}
	size_say((double)d->size, size, sizeof(size));
	if (d->speed > 1) {
		double s = (double)(d->size - d->got) / d->speed;

		if (s < 60)
			snprintf(left, sizeof(left), ", %d s left", (int)s + 1);
		else if (s < 3600)
			snprintf(left, sizeof(left), ", %d min left", (int)(s /
			    60) + 1);
		else
			snprintf(left, sizeof(left), ", %.1f h left", s / 3600);
	}
	snprintf(to, room, "%s of %s%s", got, size, left);
}
