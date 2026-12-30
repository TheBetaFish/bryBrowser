/* SPDX-License-Identifier: 0BSD */
/* HTTP/2. A thread for each connection does all of its reading and writing;
 * those who ask leave what they want in a stream and wait for what comes. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "h2.h"
#include "tls.h"

/* ---- Packed headers (HPACK) ---- */

/* The ones that both sides know from the start */
static const struct { const char *name, *value; } fixed[] = {
	{ ":authority", "" }, { ":method", "GET" }, { ":method", "POST" },
	{ ":path", "/" }, { ":path", "/index.html" }, { ":scheme", "http" },
	{ ":scheme", "https" }, { ":status", "200" }, { ":status", "204" },
	{ ":status", "206" }, { ":status", "304" }, { ":status", "400" },
	{ ":status", "404" }, { ":status", "500" }, { "accept-charset", "" },
	{ "accept-encoding", "gzip, deflate" }, { "accept-language", "" },
	{ "accept-ranges", "" }, { "accept", "" },
	{ "access-control-allow-origin", "" }, { "age", "" }, { "allow", "" },
	{ "authorization", "" }, { "cache-control", "" },
	{ "content-disposition", "" }, { "content-encoding", "" },
	{ "content-language", "" }, { "content-length", "" },
	{ "content-location", "" }, { "content-range", "" },
	{ "content-type", "" }, { "cookie", "" }, { "date", "" },
	{ "etag", "" }, { "expect", "" }, { "expires", "" }, { "from", "" },
	{ "host", "" }, { "if-match", "" }, { "if-modified-since", "" },
	{ "if-none-match", "" }, { "if-range", "" },
	{ "if-unmodified-since", "" }, { "last-modified", "" },
	{ "link", "" }, { "location", "" }, { "max-forwards", "" },
	{ "proxy-authenticate", "" }, { "proxy-authorization", "" },
	{ "range", "" }, { "referer", "" }, { "refresh", "" },
	{ "retry-after", "" }, { "server", "" }, { "set-cookie", "" },
	{ "strict-transport-security", "" }, { "transfer-encoding", "" },
	{ "user-agent", "" }, { "vary", "" }, { "via", "" },
	{ "www-authenticate", "" },
};

/* How many bits each character takes. The codes go up with that, and with the
 * character. The last one is the end. */
static const uint8_t bits_of[257] = {
	13, 23, 28, 28, 28, 28, 28, 28, 28, 24, 30, 28, 28, 30, 28, 28,
	28, 28, 28, 28, 28, 28, 30, 28, 28, 28, 28, 28, 28, 28, 28, 28,
	6, 10, 10, 12, 13, 6, 8, 11, 10, 10, 8, 11, 8, 6, 6, 6,
	5, 5, 5, 6, 6, 6, 6, 6, 6, 6, 7, 8, 15, 6, 12, 10,
	13, 6, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
	7, 7, 7, 7, 7, 7, 7, 7, 8, 7, 8, 13, 19, 13, 14, 6,
	15, 5, 6, 5, 6, 5, 6, 6, 6, 5, 7, 7, 6, 6, 6, 5,
	6, 7, 6, 5, 5, 6, 7, 7, 7, 7, 7, 15, 11, 14, 13, 28,
	20, 22, 20, 20, 22, 22, 22, 23, 22, 23, 23, 23, 23, 23, 24, 23,
	24, 24, 22, 23, 24, 23, 23, 23, 23, 21, 22, 23, 22, 23, 23, 24,
	22, 21, 20, 22, 22, 23, 23, 21, 23, 22, 22, 24, 21, 22, 23, 23,
	21, 21, 22, 21, 23, 22, 23, 23, 20, 22, 22, 22, 23, 22, 22, 23,
	26, 26, 20, 19, 22, 23, 22, 25, 26, 26, 26, 27, 27, 26, 24, 25,
	19, 21, 26, 27, 27, 26, 27, 24, 21, 21, 26, 26, 28, 27, 27, 27,
	20, 24, 20, 21, 22, 21, 21, 23, 22, 22, 25, 25, 24, 24, 26, 23,
	26, 27, 26, 26, 27, 27, 27, 27, 27, 28, 27, 27, 27, 27, 27, 26,
	30,
};
static uint32_t code_of[257];
static uint32_t first_code[32];		/* of each length */
static uint16_t first_at[32], order[257];
static pthread_once_t codes_made = PTHREAD_ONCE_INIT;

static void
codes_make(void)
{
	uint32_t code = 0;
	int len, i, n = 0;

	for (len = 1; len < 32; len++) {
		code <<= 1;
		first_code[len] = code;
		first_at[len] = (uint16_t)n;
		for (i = 0; i < 257; i++)
			if (bits_of[i] == len) {
				code_of[i] = code++;
				order[n++] = (uint16_t)i;
			}
	}
}

static bool
unpack_text(const uint8_t *p, size_t n, struct buf *to)
{
	uint32_t code = 0;
	int len = 0, k;
	size_t i;

	for (i = 0; i < n * 8; i++) {
		code = code << 1 | (p[i / 8] >> (7 - i % 8) & 1);
		if (++len > 30)
			return false;
		k = (len < 31 ? first_at[len + 1] : 257) - first_at[len];
		if (code >= first_code[len] && code - first_code[len] <
		    (uint32_t)k) {
			int c = order[first_at[len] + (int)(code -
			    first_code[len])];

			if (c == 256)
				return false;
			buf_char(to, (char)c);
			code = 0;
			len = 0;
		}
	}
	/* What's left over is ones, and less than a byte. */
	return len < 8 && code == (1u << len) - 1;
}

static bool
number_read(const uint8_t **p, const uint8_t *end, int bits, size_t *v)
{
	size_t most = ((size_t)1 << bits) - 1;
	int shift = 0;
	uint8_t c;

	if (*p == end)
		return false;
	*v = *(*p)++ & most;
	if (*v < most)
		return true;
	do {
		if (*p == end || shift > 21)
			return false;
		c = *(*p)++;
		*v += (size_t)(c & 127) << shift;
		shift += 7;
	} while (c & 128);
	return true;
}

static void
number_write(struct buf *b, int first, int bits, size_t v)
{
	size_t most = ((size_t)1 << bits) - 1;

	if (v < most) {
		buf_char(b, (char)(first | (int)v));
		return;
	}
	buf_char(b, (char)(first | (int)most));
	for (v -= most; v > 127; v >>= 7)
		buf_char(b, (char)(128 | (v & 127)));
	buf_char(b, (char)v);
}

static bool
text_read(const uint8_t **p, const uint8_t *end, struct buf *to)
{
	bool packed = *p < end && (**p & 128) != 0;
	size_t n;

	to->n = 0;
	buf_add(to, "", 0);
	if (!number_read(p, end, 7, &n) || n > (size_t)(end - *p))
		return false;
	*p += n;
	if (packed)
		return unpack_text(*p - n, n, to);
	buf_add(to, *p - n, n);
	return true;
}

static void
text_write(struct buf *b, const char *s)
{
	size_t n = strlen(s), bits = 0, i;
	uint64_t have = 0;
	int k = 0;

	for (i = 0; i < n; i++)
		bits += bits_of[(uint8_t)s[i]];
	if ((bits + 7) / 8 >= n) {
		number_write(b, 0, 7, n);
		buf_add(b, s, n);
		return;
	}
	number_write(b, 128, 7, (bits + 7) / 8);
	for (i = 0; i < n; i++) {
		have = have << bits_of[(uint8_t)s[i]] | code_of[(uint8_t)s[i]];
		for (k += bits_of[(uint8_t)s[i]]; k >= 8; k -= 8)
			buf_char(b, (char)(have >> (k - 8)));
	}
	if (k > 0)
		buf_char(b, (char)(have << (8 - k) | (0xffu >> k)));
}

static struct pack_entry *
pack_at(struct pack *k, int i)
{
	return &k->e[(k->first + i) % COUNT(k->e)];
}

void
pack_limit(struct pack *k, size_t most)
{
	k->most = most;
	while (k->n > 0 && k->size > most) {
		struct pack_entry *e = pack_at(k, --k->n);

		k->size -= strlen(e->name) + strlen(e->value) + 32;
		free(e->name);
		free(e->value);
	}
}

void
pack_free(struct pack *k)
{
	pack_limit(k, 0);
}

static void
pack_add(struct pack *k, const char *name, const char *value)
{
	size_t size = strlen(name) + strlen(value) + 32, most = k->most;
	char *a = xstrdup(name), *b = xstrdup(value);

	pack_limit(k, size > most ? 0 : most - size);
	k->most = most;
	if (size > most) {
		free(a);
		free(b);
		return;
	}
	k->first = (k->first + COUNT(k->e) - 1) % COUNT(k->e);
	k->e[k->first] = (struct pack_entry){ a, b };
	k->n++;
	k->size += size;
}

/* Everything in it, one after the other. False if it's broken. */
bool
pack_read(struct pack *k, const uint8_t *p, size_t n, pack_field f, void *with)
{
	const uint8_t *end = p + n;
	struct buf name = { 0 }, value = { 0 };
	bool ok = true, begun = false;

	pthread_once(&codes_made, codes_make);
	while (ok && p < end) {
		int c = *p, bits = c & 128 ? 7 : c & 64 ? 6 : c & 32 ? 5 : 4;
		size_t i;

		if (!number_read(&p, end, bits, &i)) {
			ok = false;
			break;
		}
		if (bits == 5) {	/* how much to remember from now on */
			if ((ok = !begun && i <= 4096))
				pack_limit(k, i);
			continue;
		}
		begun = true;
		name.n = value.n = 0;
		if (i > 0 && i <= (size_t)COUNT(fixed)) {
			buf_str(&name, fixed[i - 1].name);
			buf_str(&value, fixed[i - 1].value);
		} else if (i > 0) {
			struct pack_entry *e;

			i -= (size_t)COUNT(fixed) + 1;
			if (i >= (size_t)k->n) {
				ok = false;
				break;
			}
			e = pack_at(k, (int)i);
			buf_str(&name, e->name);
			buf_str(&value, e->value);
		} else if (bits == 7 || !text_read(&p, end, &name)) {
			ok = false;
			break;
		}
		if (bits != 7 && !text_read(&p, end, &value)) {
			ok = false;
			break;
		}
		/* None of those may be in there, so they're texts from here
		 * on. */
		if (memchr(name.p, 0, name.n) != NULL || (value.n > 0 &&
		    memchr(value.p, 0, value.n) != NULL)) {
			ok = false;
			break;
		}
		buf_add(&value, "", 0);
		if (bits == 6)
			pack_add(k, name.p, value.p);
		ok = f(with, name.p, name.n, value.p, value.n);
	}
	buf_free(&name);
	buf_free(&value);
	return ok;
}

void
pack_write(struct pack *k, struct buf *b, const char *name, const char *value,
    bool keep)
{
	size_t i, same_name = 0;

	pthread_once(&codes_made, codes_make);
	for (i = 1; i <= (size_t)(COUNT(fixed) + k->n); i++) {
		const struct pack_entry *e = i <= (size_t)COUNT(fixed) ? NULL :
		    pack_at(k, (int)i - COUNT(fixed) - 1);

		if (strcmp(e != NULL ? e->name : fixed[i - 1].name, name) != 0)
			continue;
		if (strcmp(e != NULL ? e->value : fixed[i - 1].value, value) ==
		    0) {
			number_write(b, 128, 7, i);
			return;
		}
		if (same_name == 0)
			same_name = i;
	}
	keep = keep && strlen(name) + strlen(value) + 32 <= k->most / 2;
	number_write(b, keep ? 64 : 0, keep ? 6 : 4, same_name);
	if (same_name == 0)
		text_write(b, name);
	text_write(b, value);
	if (keep)
		pack_add(k, name, value);
}

/* ---- Connections ---- */

enum {
	DATA, HEADERS, PRIORITY, RST_STREAM, SETTINGS, PUSH_PROMISE, PING,
	GOAWAY, WINDOW_UPDATE, CONTINUATION
};
enum { END_STREAM = 1, ACK = 1, END_HEADERS = 4, PADDED = 8, WITH_PRIORITY =
	32 };
enum { NO_ERROR = 0, PROTOCOL_ERROR = 1, FLOW_ERROR = 3, SIZE_ERROR = 6,
	REFUSED = 7, CANCEL = 8, PACK_ERROR = 9, CALM_DOWN = 11, NEED_1_1 =
	13 };
enum {
	FRAME = 16384,			/* the longest */
	HEADS_MOST = 256 * 1024,
	OURS = 4 << 20,			/* that may come before it's read */
	OURS_ALL = 32 << 20,		/* for all streams */
	OUT_MOST = 256 * 1024,		/* before we wait until it's gone */
	OUT_FLOOD = 4 << 20,		/* somebody makes us answer and answer */
	IDLE_MS = 60000,
	QUIET_MS = 10000, PING_MS = 6000,
	ID_MOST = 1 << 30,
};

struct stream {
	struct stream *next;
	struct h2 *h;
	uint32_t id;			/* 0: the server doesn't know of it */
	pthread_cond_t came;
	struct buf ask, body;
	size_t body_at, body_size;	/* body_size: as announced */
	int64_t theirs, ours;		/* how much may still be sent */
	struct buf in;
	size_t in_at, owed;
	bool said;			/* all of what's asked is in ask */
	bool sent;			/* all of it */
	bool answered, ended, broken, refused, left, quit;
};

struct h2 {
	struct h2 *next;
	struct conn *c;
	char key[300];
	pthread_mutex_t m;
	int wake[2];
	struct stream *streams;
	int nopen, most;
	uint32_t last_id;
	bool dead, going;		/* going: no new ones */
	struct pack in, out;
	int64_t theirs, ours, first_window;
	struct buf plain, raw, got, block;
	size_t raw_at, got_at;
	uint32_t block_id;		/* whose headers are only half here */
	bool block_ends, dry;
	int64_t heard, pinged, since;
	bool shrink;
};

static pthread_mutex_t all_lock = PTHREAD_MUTEX_INITIALIZER;
static struct h2 *all;

static void
poke(struct h2 *h)
{
	if (write(h->wake[1], "", 1) < 0)
		return;			/* it's full, so it's awake */
}

static void
frame(struct buf *b, int type, int flags, uint32_t id, const void *p, size_t n)
{
	uint8_t head[9] = { (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n,
	    (uint8_t)type, (uint8_t)flags, (uint8_t)(id >> 24), (uint8_t)(id >>
	    16), (uint8_t)(id >> 8), (uint8_t)id };

	buf_add(b, head, 9);
	if (n > 0)
		buf_add(b, p, n);
}

static void
frame_number(struct buf *b, int type, uint32_t id, uint32_t v)
{
	uint8_t p[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >>
	    8), (uint8_t)v };

	frame(b, type, 0, id, p, 4);
}

static uint32_t
number(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] <<
	    8 | p[3];
}

static struct stream *
stream_by(struct h2 *h, uint32_t id)
{
	struct stream *s;

	for (s = h->streams; s != NULL; s = s->next)
		if (s->id == id)
			break;
	return s;
}

static void
stream_free(struct stream *s)
{
	struct stream **p;

	for (p = &s->h->streams; *p != s; p = &(*p)->next)
		;
	*p = s->next;
	if (s->id != 0 && !(s->ended && s->sent) && !s->broken)
		s->h->nopen--;
	pthread_cond_destroy(&s->came);
	buf_free(&s->ask);
	buf_free(&s->body);
	buf_free(&s->in);
	free(s);
}

/* The server counts it no longer. */
static void
stream_over(struct stream *s, bool broken)
{
	bool was = (s->ended && s->sent) || s->broken;

	if (broken)
		s->broken = true;
	else
		s->ended = true;
	if (s->id != 0 && !was && ((s->ended && s->sent) || s->broken))
		s->h->nopen--;
	pthread_cond_broadcast(&s->came);
}

static void
stream_reset(struct stream *s, uint32_t why)
{
	if (s->id != 0)
		frame_number(&s->h->plain, RST_STREAM, s->id, why);
	stream_over(s, true);
}

/* All is lost. */
static bool
give_up(struct h2 *h, uint32_t why)
{
	uint8_t p[8] = { 0, 0, 0, 0, 0, 0, 0, (uint8_t)why };

	if (!h->dead)
		frame(&h->plain, GOAWAY, 0, 0, p, 8);
	h->dead = true;
	return false;
}

/* A header, in the form of HTTP/1.1 */
struct writer { struct buf b; bool bad, status, plain; int number; };

static bool
field(void *with, const char *name, size_t name_n, const char *value, size_t n)
{
	static const char *const not[] = { "connection", "keep-alive",
	    "proxy-connection", "transfer-encoding", "upgrade" };
	struct writer *w = with;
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

static bool
block_read(struct h2 *h)
{
	struct stream *s = stream_by(h, h->block_id);
	struct writer w = { 0 };
	bool ok = pack_read(&h->in, (const uint8_t *)h->block.p, h->block.n,
	    field, &w);

	h->block_id = 0;
	h->block.n = 0;
	if (!ok) {
		buf_free(&w.b);
		return give_up(h, PACK_ERROR);
	}
	if (s != NULL && !s->ended && !s->broken) {
		if (s->answered) {	/* after the end: nobody wants those */
			if (w.status || !h->block_ends)
				stream_reset(s, PROTOCOL_ERROR);
		} else if (w.bad || !w.status || (w.number < 200 &&
		    h->block_ends))
			stream_reset(s, PROTOCOL_ERROR);
		else {
			buf_add(&s->in, w.b.p, w.b.n);
			buf_str(&s->in, "\r\n");
			s->answered = w.number >= 200;
			pthread_cond_broadcast(&s->came);
		}
		if (h->block_ends && !s->broken)
			stream_over(s, false);
	}
	buf_free(&w.b);
	return true;
}

static bool
settings_read(struct h2 *h, const uint8_t *p, size_t n)
{
	struct stream *s;

	for (; n > 0; p += 6, n -= 6) {
		uint32_t v = number(p + 2);

		switch (p[0] << 8 | p[1]) {
		case 1:
			pack_limit(&h->out, v < 4096 ? v : 4096);
			h->shrink = true;
			break;
		case 3:
			h->most = v < 100 ? (int)v : 100;
			break;
		case 4:
			if (v > INT32_MAX)
				return give_up(h, FLOW_ERROR);
			for (s = h->streams; s != NULL; s = s->next)
				s->theirs += (int64_t)v - h->first_window;
			h->first_window = v;
			break;
		case 5:
			if (v < FRAME || v > 0xffffff)
				return give_up(h, PROTOCOL_ERROR);
			break;
		}
	}
	frame(&h->plain, SETTINGS, ACK, 0, NULL, 0);
	return true;
}

static bool
frame_read(struct h2 *h, int type, int flags, uint32_t id, const uint8_t *p,
    size_t n)
{
	size_t all_n = n, pad = 0;
	struct stream *s;

	if (h->block_id != 0 && (type != CONTINUATION || id != h->block_id))
		return give_up(h, PROTOCOL_ERROR);
	if ((type == DATA || type == HEADERS) && (id == 0 || id % 2 == 0 ||
	    id > h->last_id))
		return give_up(h, PROTOCOL_ERROR);
	if ((type == DATA || type == HEADERS) && (flags & PADDED)) {
		if (n == 0 || (pad = p[0]) >= n)
			return give_up(h, PROTOCOL_ERROR);
		p++;
		n -= 1 + pad;
	}
	switch (type) {
	case DATA:
		h->ours -= (int64_t)all_n;
		if (h->ours < 0)
			return give_up(h, FLOW_ERROR);
		if (h->ours < OURS_ALL / 2) {
			frame_number(&h->plain, WINDOW_UPDATE, 0,
			    (uint32_t)(OURS_ALL - h->ours));
			h->ours = OURS_ALL;
		}
		s = stream_by(h, id);
		if (s == NULL || s->broken)
			return true;
		s->ours -= (int64_t)all_n;
		if (s->ended || !s->answered || s->ours < 0) {
			stream_reset(s, s->ours < 0 ? FLOW_ERROR :
			    PROTOCOL_ERROR);
			return true;
		}
		s->owed += all_n - n;
		if (s->left)
			s->owed += n;
		else if (n > 0) {
			buf_add(&s->in, p, n);
			pthread_cond_broadcast(&s->came);
		}
		if (flags & END_STREAM)
			stream_over(s, false);
		return true;
	case HEADERS:
		if (flags & WITH_PRIORITY) {
			if (n < 5)
				return give_up(h, SIZE_ERROR);
			p += 5;
			n -= 5;
		}
		h->block_id = id;
		h->block_ends = (flags & END_STREAM) != 0;
		/* FALLTHROUGH */
	case CONTINUATION:
		if (h->block_id == 0)
			return give_up(h, PROTOCOL_ERROR);
		if (h->block.n + n > HEADS_MOST)
			return give_up(h, CALM_DOWN);
		buf_add(&h->block, p, n);
		return !(flags & END_HEADERS) || block_read(h);
	case RST_STREAM:
		if (n != 4 || id == 0 || id > h->last_id)
			return give_up(h, PROTOCOL_ERROR);
		s = stream_by(h, id);
		if (s == NULL || s->broken)
			return true;
		if (s->ended) {		/* It doesn't want the rest. */
			if (!s->sent)
				h->nopen--;
			s->sent = true;
			return true;
		}
		if (number(p) == REFUSED || number(p) == NEED_1_1)
			s->refused = true;
		if (number(p) == NEED_1_1) {
			net_old(h->key);
			h->going = true;
		}
		stream_over(s, true);
		return true;
	case SETTINGS:
		if (id != 0 || n % 6 != 0 || ((flags & ACK) && n > 0))
			return give_up(h, PROTOCOL_ERROR);
		return (flags & ACK) || settings_read(h, p, n);
	case PUSH_PROMISE:		/* We said that we don't want any. */
		return give_up(h, PROTOCOL_ERROR);
	case PING:
		if (id != 0 || n != 8)
			return give_up(h, PROTOCOL_ERROR);
		if (!(flags & ACK))
			frame(&h->plain, PING, ACK, 0, p, 8);
		return true;
	case GOAWAY:
		if (id != 0 || n < 8)
			return give_up(h, PROTOCOL_ERROR);
		h->going = true;
		for (s = h->streams; s != NULL; s = s->next)
			if (s->id == 0 || s->id > (number(p) & INT32_MAX)) {
				s->refused = true;
				if (!s->broken)
					stream_over(s, true);
			}
		if (number(p + 4) == NEED_1_1)
			net_old(h->key);
		return true;
	case WINDOW_UPDATE: {
		uint32_t v = n == 4 ? number(p) & INT32_MAX : 0;

		if (n != 4 || id > h->last_id)
			return give_up(h, PROTOCOL_ERROR);
		if (id == 0) {
			h->theirs += v;
			return (v != 0 && h->theirs <= INT32_MAX) ||
			    give_up(h, v == 0 ? PROTOCOL_ERROR : FLOW_ERROR);
		}
		s = stream_by(h, id);
		if (s == NULL || s->broken)
			return true;
		s->theirs += v;
		if (v == 0 || s->theirs > INT32_MAX)
			stream_reset(s, v == 0 ? PROTOCOL_ERROR : FLOW_ERROR);
		return true;
	}
	default:
		return true;
	}
}

static void
frames_read(struct h2 *h)
{
	while (!h->dead) {
		const uint8_t *p = (const uint8_t *)h->got.p + h->got_at;
		size_t left = h->got.n - h->got_at, n;

		if (left < 9)
			break;
		n = (size_t)p[0] << 16 | (size_t)p[1] << 8 | p[2];
		if (n > FRAME) {
			give_up(h, SIZE_ERROR);
			break;
		}
		if (left < 9 + n)
			break;
		h->got_at += 9 + n;
		frame_read(h, p[3], p[4], number(p + 5) & INT32_MAX, p + 9, n);
	}
	if (h->got_at == h->got.n)
		h->got.n = h->got_at = 0;
	else if (h->got_at > 1 << 16) {
		memmove(h->got.p, h->got.p + h->got_at, h->got.n - h->got_at);
		h->got.n -= h->got_at;
		h->got_at = 0;
	}
}

/* From what's written in the form of HTTP/1.1 */
static void
ask_send(struct h2 *h, struct stream *s)
{
	char *line = s->ask.p, *next, *path, *end, *host = NULL, *p, *v;
	struct buf b = { 0 };
	bool ends = s->body_size == 0;
	size_t at, n;

	h->last_id = h->last_id == 0 ? 1 : h->last_id + 2;
	s->id = h->last_id;
	s->theirs = h->first_window;
	s->ours = OURS;
	h->nopen++;
	if (h->shrink) {
		number_write(&b, 32, 5, h->out.most);
		h->shrink = false;
	}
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
	pack_write(&h->out, &b, ":method", line, true);
	pack_write(&h->out, &b, ":scheme", "https", true);
	v = host != NULL ? xstrndup(host, strcspn(host, "\r")) : xstrdup("");
	pack_write(&h->out, &b, ":authority", v, true);
	free(v);
	pack_write(&h->out, &b, ":path", path, false);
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
		pack_write(&h->out, &b, line, v, strcmp(line, "authorization")
		    != 0 && strcmp(line, "content-length") != 0);
	}
	for (at = 0; at == 0 || at < b.n; at += n) {
		n = b.n - at < FRAME ? b.n - at : FRAME;
		frame(&h->plain, at == 0 ? HEADERS : CONTINUATION, (at == 0 &&
		    ends ? END_STREAM : 0) | (at + n == b.n ? END_HEADERS : 0),
		    s->id, b.p + at, n);
	}
	s->sent = ends;
	buf_free(&b);
	buf_free(&s->ask);
}

static void
body_send(struct h2 *h, struct stream *s)
{
	while (!s->sent && h->plain.n + h->raw.n - h->raw_at < OUT_MOST) {
		size_t n = s->body.n - s->body_at;
		int64_t may = h->theirs < s->theirs ? h->theirs : s->theirs;
		bool last;

		if (n > FRAME)
			n = FRAME;
		if ((int64_t)n > may)
			n = may > 0 ? (size_t)may : 0;
		if (n == 0)
			break;
		last = s->body_at + n >= s->body_size;
		frame(&h->plain, DATA, last ? END_STREAM : 0, s->id, s->body.p
		    + s->body_at, n);
		s->body_at += n;
		h->theirs -= (int64_t)n;
		s->theirs -= (int64_t)n;
		if (last) {
			s->sent = true;
			if (s->ended && !s->broken)
				h->nopen--;
			buf_free(&s->body);
		}
	}
}

/* What the ones who ask have left for us */
static void
streams_look(struct h2 *h)
{
	struct stream *s, *next;

	for (s = h->streams; s != NULL; s = next) {
		next = s->next;
		if (s->left && (s->id == 0 || s->broken || (s->ended &&
		    s->sent) || s->quit)) {
			if (s->id != 0 && !s->broken && !(s->ended && s->sent))
				stream_reset(s, CANCEL);
			stream_free(s);
			continue;
		}
		if (s->broken)
			continue;
		if (s->id == 0 && s->said && !h->going && h->nopen < h->most)
			ask_send(h, s);
		if (s->id == 0)
			continue;
		body_send(h, s);
		if (s->owed > OURS / 2 && !s->ended) {
			frame_number(&h->plain, WINDOW_UPDATE, s->id,
			    (uint32_t)s->owed);
			s->ours += (int64_t)s->owed;
			s->owed = 0;
		}
	}
}

/* ---- Its thread ---- */

static ssize_t
raw_take(void *with, void *to, size_t n)
{
	struct h2 *h = with;
	ssize_t got;

	do
		got = read(h->c->fd, to, n);
	while (got < 0 && errno == EINTR);
	if (got >= 0)
		return got;
	if (errno != EAGAIN && errno != EWOULDBLOCK)
		return -1;
	h->dry = true;
	return TLS_NOTHING;
}

static bool
raw_give(void *with, const void *p, size_t n)
{
	struct h2 *h = with;

	buf_add(&h->raw, p, n);
	return true;
}

static void
take(struct h2 *h)
{
	char part[FRAME];
	ssize_t n;
	int i;

	h->dry = false;
	for (i = 0; i < 64 && !h->dead; i++) {
		n = tls_some(h->c->tls, h, part, sizeof(part));
		if (n == TLS_NOTHING && h->dry)
			break;
		if (n == TLS_NOTHING)
			continue;
		if (n <= 0) {
			h->dead = true;
			break;
		}
		h->heard = now_ms();
		h->pinged = 0;
		buf_add(&h->got, part, (size_t)n);
		frames_read(h);
	}
}

/* False if it's broken. */
static bool
give(struct h2 *h)
{
	ssize_t n;

	if (h->plain.n > 0) {
		if (!tls_write(h->c->tls, h, h->plain.p, h->plain.n))
			return false;
		h->plain.n = 0;
	}
	while (h->raw_at < h->raw.n) {
		n = send(h->c->fd, h->raw.p + h->raw_at, h->raw.n - h->raw_at,
		    MSG_NOSIGNAL);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			return errno == EAGAIN || errno == EWOULDBLOCK;
		h->raw_at += (size_t)n;
	}
	h->raw.n = h->raw_at = 0;
	return true;
}

/* Is there still somebody at the other end? */
static void
listen_for(struct h2 *h)
{
	static const uint8_t some[8] = "bryping";
	struct stream *s;
	int64_t now = now_ms();

	for (s = h->streams; s != NULL; s = s->next)
		if (s->id != 0 && !s->ended && !s->broken)
			break;
	if (s == NULL)
		return;
	if (h->pinged != 0 && now - h->pinged > PING_MS)
		h->dead = true;
	else if (h->pinged == 0 && now - h->heard > QUIET_MS) {
		frame(&h->plain, PING, 0, 0, some, 8);
		h->pinged = now;
	}
}

static void
h2_free(struct h2 *h)
{
	conn_free(h->c);
	pthread_mutex_destroy(&h->m);
	close(h->wake[0]);
	close(h->wake[1]);
	pack_free(&h->in);
	pack_free(&h->out);
	buf_free(&h->plain);
	buf_free(&h->raw);
	buf_free(&h->got);
	buf_free(&h->block);
	free(h);
}

static void *
run(void *arg)
{
	static const uint8_t wishes[] = { 0, 2, 0, 0, 0, 0,	/* no pushing */
	    0, 4, OURS >> 24, OURS >> 16 & 255, OURS >> 8 & 255, OURS & 255,
	    0, 6, HEADS_MOST >> 24, HEADS_MOST >> 16 & 255, HEADS_MOST >> 8 &
	    255, HEADS_MOST & 255 };
	struct h2 *h = arg, **p;
	struct stream *s, *next;
	bool gone = false;

	buf_str(&h->plain, "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n");
	frame(&h->plain, SETTINGS, 0, 0, wishes, sizeof(wishes));
	frame_number(&h->plain, WINDOW_UPDATE, 0, OURS_ALL - 65535);
	h->ours = OURS_ALL;
	h->heard = h->since = now_ms();
	pthread_mutex_lock(&h->m);
	take(h);		/* what came with the end of the handshake */
	while (!h->dead) {
		struct pollfd f[2] = { { .fd = h->c->fd, .events = POLLIN },
		    { .fd = h->wake[0], .events = POLLIN } };
		char some[64];

		streams_look(h);
		listen_for(h);
		if (!give(h) || h->raw.n - h->raw_at > OUT_FLOOD)
			h->dead = true;
		if (h->dead)
			break;
		if (h->raw_at < h->raw.n)
			f[0].events |= POLLOUT;
		if (h->streams != NULL)
			h->since = now_ms();
		else if (h->going || now_ms() - h->since > IDLE_MS) {
			/* Not while somebody is about to ask for more */
			pthread_mutex_unlock(&h->m);
			pthread_mutex_lock(&all_lock);
			pthread_mutex_lock(&h->m);
			if (h->streams == NULL) {
				for (p = &all; *p != h; p = &(*p)->next)
					;
				*p = h->next;
				gone = true;
				give_up(h, NO_ERROR);
				give(h);
			}
			pthread_mutex_unlock(&all_lock);
			if (gone)
				break;
			continue;
		}
		pthread_mutex_unlock(&h->m);
		poll(f, 2, h->dry ? 1000 : 0);
		while (f[1].revents != 0 && read(h->wake[0], some,
		    sizeof(some)) == (ssize_t)sizeof(some))
			;
		pthread_mutex_lock(&h->m);
		if (!h->dry || (f[0].revents & ~POLLOUT))
			take(h);
	}
	give(h);
	pthread_mutex_unlock(&h->m);
	if (!gone) {
		pthread_mutex_lock(&all_lock);
		for (p = &all; *p != h; p = &(*p)->next)
			;
		*p = h->next;
		pthread_mutex_unlock(&all_lock);
	}
	/* Nobody can come any more, but some may still be here. */
	pthread_mutex_lock(&h->m);
	for (s = h->streams; s != NULL; s = next) {
		next = s->next;
		if (s->id == 0)
			s->refused = true;
		if (!s->ended && !s->broken)
			stream_over(s, true);
	}
	while (h->streams != NULL) {
		char c;

		for (s = h->streams; s != NULL; s = next) {
			next = s->next;
			if (s->left)
				stream_free(s);
		}
		if (h->streams == NULL)
			break;
		pthread_mutex_unlock(&h->m);
		poll(&(struct pollfd){ .fd = h->wake[0], .events = POLLIN }, 1,
		    1000);
		if (read(h->wake[0], &c, 1) < 0)
			errno = 0;
		pthread_mutex_lock(&h->m);
	}
	pthread_mutex_unlock(&h->m);
	h2_free(h);
	return NULL;
}

/* ---- For net.c ---- */

void
h2_start(struct conn *c)
{
	static const struct tls_way way = { raw_take, raw_give };
	struct h2 *h = xcalloc(1, sizeof(*h));
	pthread_attr_t apart;
	pthread_t t;
	int i;

	h->c = c;
	snprintf(h->key, sizeof(h->key), "%s", c->key);
	h->most = 100;
	h->first_window = h->theirs = 65535;
	h->in.most = h->out.most = 4096;
	pthread_mutex_init(&h->m, NULL);
	if (pipe(h->wake) != 0) {
		h->wake[0] = h->wake[1] = -1;
		h2_free(h);
		return;
	}
	for (i = 0; i < 2; i++) {
		fcntl(h->wake[i], F_SETFL, O_NONBLOCK);
		fcntl(h->wake[i], F_SETFD, FD_CLOEXEC);
	}
	tls_use(c->tls, &way);
	pthread_mutex_lock(&all_lock);
	h->next = all;
	all = h;
	pthread_mutex_unlock(&all_lock);
	pthread_attr_init(&apart);
	pthread_attr_setdetachstate(&apart, PTHREAD_CREATE_DETACHED);
	pthread_attr_setstacksize(&apart, 1 << 18);
	i = pthread_create(&t, &apart, run, h);
	pthread_attr_destroy(&apart);
	if (i != 0) {
		h->dead = true;
		run(h);			/* Nobody asks it for anything. */
	}
}

struct conn *
h2_more(const char *key)
{
	struct conn *c = NULL;
	struct stream *s, **end;
	pthread_condattr_t how;
	struct h2 *h;

	pthread_mutex_lock(&all_lock);
	for (h = all; h != NULL; h = h->next) {
		if (strcmp(h->key, key) != 0)
			continue;
		pthread_mutex_lock(&h->m);
		if (!h->dead && !h->going && h->last_id < ID_MOST)
			break;
		pthread_mutex_unlock(&h->m);
	}
	if (h != NULL) {
		s = xcalloc(1, sizeof(*s));
		s->h = h;
		pthread_condattr_init(&how);
		pthread_condattr_setclock(&how, CLOCK_MONOTONIC);
		pthread_cond_init(&s->came, &how);
		pthread_condattr_destroy(&how);
		for (end = &h->streams; *end != NULL; end = &(*end)->next)
			;
		*end = s;
		pthread_mutex_unlock(&h->m);
		c = xcalloc(1, sizeof(*c));
		c->fd = -1;
		c->stream = s;
		snprintf(c->key, sizeof(c->key), "%s", key);
	}
	pthread_mutex_unlock(&all_lock);
	return c;
}

bool
h2_write(struct conn *c, const char *p, size_t n)
{
	struct stream *s = c->stream;
	bool ok;

	pthread_mutex_lock(&s->h->m);
	ok = !s->broken;
	if (!s->said) {
		const char *size;

		buf_add(&s->ask, p, n);
		if (s->ask.n >= 4 && strcmp(s->ask.p + s->ask.n - 4,
		    "\r\n\r\n") == 0) {
			s->said = true;
			size = strstr(s->ask.p, "\r\nContent-Length: ");
			if (size != NULL)
				s->body_size = strtoull(size + 18, NULL, 10);
		}
	} else
		buf_add(&s->body, p, n);
	pthread_mutex_unlock(&s->h->m);
	poke(s->h);
	return ok;
}

ssize_t
h2_read(struct conn *c, void *to, size_t n, struct request *r, int ms)
{
	struct stream *s = c->stream;
	struct h2 *h = s->h;
	int64_t end = now_ms() + ms;
	size_t k;

	pthread_mutex_lock(&h->m);
	while (s->in.n == s->in_at && !s->ended && !s->broken) {
		struct timespec t;

		if (r->stop || now_ms() > end) {
			pthread_mutex_unlock(&h->m);
			return -1;
		}
		/* That's no reason for others to wait. */
		pthread_mutex_unlock(&h->m);
		net_stand_in();
		pthread_mutex_lock(&h->m);
		if (s->in.n > s->in_at || s->ended || s->broken)
			break;
		clock_gettime(CLOCK_MONOTONIC, &t);
		t.tv_nsec += 200000000;
		if (t.tv_nsec >= 1000000000) {
			t.tv_nsec -= 1000000000;
			t.tv_sec++;
		}
		pthread_cond_timedwait(&s->came, &h->m, &t);
	}
	k = s->in.n - s->in_at;
	if (k > n)
		k = n;
	if (k > 0) {
		memcpy(to, s->in.p + s->in_at, k);
		s->in_at += k;
		s->owed += k;
		if (s->in_at == s->in.n)
			s->in_at = s->in.n = 0;
		if (s->owed > OURS / 2)
			poke(h);
	} else if (s->broken)
		/* It can be asked again if that can't do any harm. */
		c->used = s->refused || (s->body_size == 0 && !s->answered);
	pthread_mutex_unlock(&h->m);
	return k > 0 ? (ssize_t)k : s->broken ? -1 : 0;
}

bool
h2_here(const struct stream *s)
{
	bool r;

	pthread_mutex_lock(&s->h->m);
	r = s->in.n > s->in_at;
	pthread_mutex_unlock(&s->h->m);
	return r;
}

void
h2_leave(struct stream *s, bool read)
{
	struct h2 *h = s->h;

	pthread_mutex_lock(&h->m);
	s->left = true;
	s->quit = !read;
	/* Not after this: it can be gone as soon as it's unlocked. */
	poke(h);
	pthread_mutex_unlock(&h->m);
}
