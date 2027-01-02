/* SPDX-License-Identifier: 0BSD */
#include "wire.h"

#include <sys/socket.h>
#include <sys/uio.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { MESSAGE_MOST = 128 << 20, WAITING_MOST = 512 << 20 };

void
put_int(struct buf *b, int64_t v)
{
	buf_add(b, &v, sizeof(v));
}

void
put_real(struct buf *b, double v)
{
	buf_add(b, &v, sizeof(v));
}

void
put_bytes(struct buf *b, const void *p, size_t n)
{
	put_int(b, (int64_t)n);
	if (n > 0)
		buf_add(b, p, n);
}

/* With a zero at the end, so that it can be used where it is */
void
put_text(struct buf *b, const char *s)
{
	if (s == NULL)
		put_int(b, -1);
	else {
		put_int(b, (int64_t)strlen(s));
		buf_add(b, s, strlen(s) + 1);
	}
}

static const void *
take(struct reader *r, size_t n)
{
	const void *p = r->p;

	if (r->bad || (size_t)(r->end - r->p) < n) {
		r->bad = true;
		return NULL;
	}
	r->p += n;
	return p;
}

int64_t
get_int(struct reader *r)
{
	const void *p = take(r, 8);
	int64_t v = 0;

	if (p != NULL)
		memcpy(&v, p, 8);
	return v;
}

int
get_num(struct reader *r, int least, int most)
{
	int64_t v = get_int(r);

	if (v >= least && v <= most)
		return (int)v;
	r->bad = true;
	return least;
}

double
get_real(struct reader *r)
{
	const void *p = take(r, 8);
	double v = 0;

	if (p != NULL)
		memcpy(&v, p, 8);
	if (!isfinite(v) || fabs(v) > 1e15) {
		r->bad = true;
		return 0;
	}
	return v;
}

const char *
get_bytes(struct reader *r, size_t *n)
{
	int64_t len = get_int(r);

	*n = 0;
	if (len < 0 || len > r->end - r->p)
		r->bad = true;
	if (r->bad)
		return "";
	*n = (size_t)len;
	return take(r, *n);
}

const char *
get_text(struct reader *r)
{
	int64_t len = get_int(r);
	const char *s;

	if (len == -1 || r->bad)
		return NULL;
	if (len < 0 || len >= r->end - r->p) {
		r->bad = true;
		return NULL;
	}
	s = take(r, (size_t)len + 1);
	if (s == NULL || s[len] != '\0' || memchr(s, 0, (size_t)len) != NULL) {
		r->bad = true;
		return NULL;
	}
	return s;
}

const char *
get_line(struct reader *r)
{
	const char *s = get_text(r);

	return s != NULL ? s : "";
}

/* ---- Messages: their kind and length, and then what's in them ---- */

enum { HEAD = 8 };

struct buf *
wire_begin(struct wire *w, int what)
{
	uint32_t head[2] = { (uint32_t)what, 0 };

	w->begun = w->out.n;
	buf_add(&w->out, head, HEAD);
	return &w->out;
}

void
wire_end(struct wire *w)
{
	uint32_t n = (uint32_t)(w->out.n - w->begun - HEAD);

	memcpy(w->out.p + w->begun + 4, &n, 4);
	/* One that asks and never listens can't have more and more kept. */
	if (w->out.n - w->sent > WAITING_MOST)
		w->dead = true;
	if (w->dead)
		w->out.n = w->sent = 0;
}

void
wire_say(struct wire *w, int what)
{
	wire_begin(w, what);
	wire_end(w);
}

void
wire_give(struct wire *w, int fd)
{
	if (w->ngive == COUNT(w->give) || w->dead) {
		close(fd);
		return;
	}
	w->give[w->ngive].at = w->begun;
	w->give[w->ngive++].fd = fd;
}

bool
wire_waits(const struct wire *w)
{
	return !w->dead && w->sent < w->out.n;
}

void
wire_flush(struct wire *w, bool wait)
{
	while (wire_waits(w)) {
		size_t end = w->out.n;
		bool gives = w->ngive > 0 && w->give[0].at <= w->sent;
		struct iovec v;
		struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1 };
		union {
			struct cmsghdr head;
			char room[CMSG_SPACE(sizeof(int))];
		} c = { 0 };
		ssize_t n;
		int i;

		/* A file goes with the first byte that's sent with it. */
		if (gives) {
			m.msg_control = c.room;
			m.msg_controllen = sizeof(c.room);
			c.head.cmsg_level = SOL_SOCKET;
			c.head.cmsg_type = SCM_RIGHTS;
			c.head.cmsg_len = CMSG_LEN(sizeof(int));
			memcpy(CMSG_DATA(&c.head), &w->give[0].fd,
			    sizeof(int));
			if (w->ngive > 1 && w->give[1].at < end)
				end = w->give[1].at;
		} else if (w->ngive > 0)
			end = w->give[0].at;
		v.iov_base = w->out.p + w->sent;
		v.iov_len = end - w->sent;
		n = sendmsg(w->fd, &m, MSG_NOSIGNAL | MSG_DONTWAIT);
		if (n < 0 && errno == EINTR)
			continue;
		/* FreeBSD says ENOBUFS when too many files are under way. */
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK ||
		    errno == ENOBUFS)) {
			struct pollfd p = { w->fd, POLLOUT, 0 };

			if (!wait)
				return;
			poll(&p, 1, 1000);
			continue;
		}
		if (n <= 0) {
			w->dead = true;
			break;
		}
		if (gives) {
			close(w->give[0].fd);
			w->ngive--;
			for (i = 0; i < w->ngive; i++)
				w->give[i] = w->give[i + 1];
		}
		w->sent += (size_t)n;
	}
	if (w->sent == w->out.n || w->dead) {
		if (w->out.room > 1 << 20)
			buf_free(&w->out);
		w->out.n = w->sent = 0;
	} else if (w->sent > 1 << 20) {
		size_t by = w->sent;
		int i;

		memmove(w->out.p, w->out.p + by, w->out.n - by);
		w->out.n -= by;
		w->sent = 0;
		for (i = 0; i < w->ngive; i++)
			w->give[i].at -= by;
	}
}

void
wire_read(struct wire *w, bool wait)
{
	static char part[1 << 17];
	bool any = false;

	if (w->taken > 0) {
		memmove(w->in.p, w->in.p + w->taken, w->in.n - w->taken);
		w->in.n -= w->taken;
		w->taken = 0;
		if (w->in.n == 0 && w->in.room > 1 << 20)
			buf_free(&w->in);
	}
	while (!w->dead) {
		struct iovec v = { part, sizeof(part) };
		union {
			struct cmsghdr head;
			char room[CMSG_SPACE(sizeof(int) * 4)];
		} c;
		struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1,
		    .msg_control = c.room, .msg_controllen = sizeof(c.room) };
		struct cmsghdr *h;
		ssize_t n = recvmsg(w->fd, &m, (wait && !any ? 0 :
		    MSG_DONTWAIT) | MSG_CMSG_CLOEXEC);

		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
			return;
		if (n <= 0) {
			w->dead = true;
			return;
		}
		for (h = CMSG_FIRSTHDR(&m); h != NULL; h = CMSG_NXTHDR(&m, h)) {
			int fd[4], i, k;

			if (h->cmsg_level != SOL_SOCKET || h->cmsg_type !=
			    SCM_RIGHTS)
				continue;
			k = (int)((h->cmsg_len - CMSG_LEN(0)) / sizeof(int));
			memcpy(fd, CMSG_DATA(h), sizeof(int) * (size_t)(k < 4 ?
			    k : 4));
			for (i = 0; i < k && i < 4; i++)
				if (w->ngot < COUNT(w->got))
					w->got[w->ngot++] = fd[i];
				else
					close(fd[i]);
		}
		buf_add(&w->in, part, (size_t)n);
		any = true;
		/* Others want to be heard, too. */
		if ((size_t)n < sizeof(part) || w->in.n > 8 << 20)
			return;
	}
}

struct msg *
wire_next(struct wire *w)
{
	uint32_t head[2];
	struct msg *m;
	size_t all;

	if (w->in.n - w->taken < HEAD)
		return NULL;
	memcpy(head, w->in.p + w->taken, HEAD);
	if (head[1] > MESSAGE_MOST) {
		w->dead = true;
		return NULL;
	}
	all = HEAD + (size_t)head[1];
	if (w->in.n - w->taken < all)
		return NULL;
	m = xmalloc(sizeof(*m) + head[1]);
	m->next = NULL;
	m->what = (int)head[0];
	memcpy(m + 1, w->in.p + w->taken + HEAD, head[1]);
	m->r = (struct reader){ (uint8_t *)(m + 1), (uint8_t *)(m + 1) +
	    head[1], false };
	w->taken += all;
	return m;
}

int
wire_file_from(struct wire *w, int i)
{
	int fd;

	if (i < 0 || i >= w->ngot)
		return -1;
	fd = w->got[i];
	for (w->ngot--; i < w->ngot; i++)
		w->got[i] = w->got[i + 1];
	return fd;
}

int
wire_file(struct wire *w)
{
	return wire_file_from(w, 0);
}

void
wire_close(struct wire *w)
{
	int fd;

	while ((fd = wire_file(w)) >= 0)
		close(fd);
	while (w->ngive > 0)
		close(w->give[--w->ngive].fd);
	buf_free(&w->in);
	buf_free(&w->out);
	if (w->fd >= 0)
		close(w->fd);
	memset(w, 0, sizeof(*w));
	w->fd = -1;
	w->dead = true;
}
