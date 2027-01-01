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

	pthread_once(&codes_made, codes_make);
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

bool
pack_number_read(const uint8_t **p, const uint8_t *end, int bits, size_t *v)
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

void
pack_number_write(struct buf *b, int first, int bits, size_t v)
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

bool
pack_text_read(const uint8_t **p, const uint8_t *end, int bits, struct buf *to)
{
	bool packed = *p < end && (**p >> bits & 1) != 0;
	size_t n;

	to->n = 0;
	buf_add(to, "", 0);
	if (!pack_number_read(p, end, bits, &n) || n > (size_t)(end - *p))
		return false;
	*p += n;
	if (packed)
		return unpack_text(*p - n, n, to);
	buf_add(to, *p - n, n);
	return true;
}

void
pack_text_write(struct buf *b, int first, int bits_n, const char *s)
{
	size_t n = strlen(s), bits = 0, i;
	uint64_t have = 0;
	int k = 0;

	pthread_once(&codes_made, codes_make);
	for (i = 0; i < n; i++)
		bits += bits_of[(uint8_t)s[i]];
	if ((bits + 7) / 8 >= n) {
		pack_number_write(b, first, bits_n, n);
		buf_add(b, s, n);
		return;
	}
	pack_number_write(b, first | 1 << bits_n, bits_n, (bits + 7) / 8);
	for (i = 0; i < n; i++) {
		have = have << bits_of[(uint8_t)s[i]] | code_of[(uint8_t)s[i]];
		for (k += bits_of[(uint8_t)s[i]]; k >= 8; k -= 8)
			buf_char(b, (char)(have >> (k - 8)));
	}
	if (k > 0)
		buf_char(b, (char)(have << (8 - k) | (0xffu >> k)));
}

struct pack_entry *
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

void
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

		if (!pack_number_read(&p, end, bits, &i)) {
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
		} else if (bits == 7 || !pack_text_read(&p, end, 7, &name)) {
			ok = false;
			break;
		}
		if (bits != 7 && !pack_text_read(&p, end, 7, &value)) {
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
			pack_number_write(b, 128, 7, i);
			return;
		}
		if (same_name == 0)
			same_name = i;
	}
	keep = keep && strlen(name) + strlen(value) + 32 <= k->most / 2;
	pack_number_write(b, keep ? 64 : 0, keep ? 6 : 4, same_name);
	if (same_name == 0)
		pack_text_write(b, 0, 7, name);
	pack_text_write(b, 0, 7, value);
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
	OUT_MOST = 256 * 1024,		/* before we wait until it's gone */
	OUT_FLOOD = 4 << 20,		/* we have to answer and answer */
	IDLE_MS = 60000,
	QUIET_MS = 10000, PING_MS = 6000,
	ID_MOST = 1 << 30,
};

struct stream {
	struct lane l;			/* first, so it's that, too */
	struct stream *next;
	struct h2 *h;
	uint32_t id;			/* 0: the server doesn't know of it */
	size_t body_at;
	int64_t theirs, ours;		/* how much may still be sent */
	bool sent;			/* all of it */
};

struct h2 {
	struct road r;
	struct h2 *next;
	struct conn *c;
	char key[300];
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
	if (s->id != 0 && !(s->l.ended && s->sent) && !s->l.broken)
		s->h->nopen--;
	lane_end(&s->l);
	free(s);
}

/* The server counts it no longer. */
static void
stream_over(struct stream *s, bool broken)
{
	bool was = (s->l.ended && s->sent) || s->l.broken;

	if (broken)
		s->l.broken = true;
	else
		s->l.ended = true;
	if (s->id != 0 && !was && ((s->l.ended && s->sent) || s->l.broken))
		s->h->nopen--;
	pthread_cond_broadcast(&s->l.came);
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

static bool
block_read(struct h2 *h)
{
	struct stream *s = stream_by(h, h->block_id);
	struct answer a = { 0 };
	bool ok = pack_read(&h->in, (const uint8_t *)h->block.p, h->block.n,
	    answer_field, &a);

	h->block_id = 0;
	h->block.n = 0;
	if (ok && s != NULL && !s->l.ended && !s->l.broken) {
		if (!lane_hear(&s->l, &a, h->block_ends))
			stream_reset(s, PROTOCOL_ERROR);
		else if (h->block_ends)
			stream_over(s, false);
	}
	buf_free(&a.b);
	return ok || give_up(h, PACK_ERROR);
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
		if (h->ours < ROAD_WINDOW / 2) {
			frame_number(&h->plain, WINDOW_UPDATE, 0,
			    (uint32_t)(ROAD_WINDOW - h->ours));
			h->ours = ROAD_WINDOW;
		}
		s = stream_by(h, id);
		if (s == NULL || s->l.broken)
			return true;
		s->ours -= (int64_t)all_n;
		if (s->l.ended || !s->l.answered || s->ours < 0) {
			stream_reset(s, s->ours < 0 ? FLOW_ERROR :
			    PROTOCOL_ERROR);
			return true;
		}
		s->l.owed += all_n - n;
		if (s->l.left)
			s->l.owed += n;
		else if (n > 0) {
			buf_add(&s->l.in, p, n);
			pthread_cond_broadcast(&s->l.came);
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
		if (s == NULL || s->l.broken)
			return true;
		if (s->l.ended) {		/* It doesn't want the rest. */
			if (!s->sent)
				h->nopen--;
			s->sent = true;
			return true;
		}
		if (number(p) == REFUSED || number(p) == NEED_1_1)
			s->l.refused = true;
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
				s->l.refused = true;
				if (!s->l.broken)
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
		if (s == NULL || s->l.broken)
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

struct asking { struct h2 *h; struct buf b; };

static void
ask_field(void *with, const char *name, const char *value, bool keep)
{
	struct asking *a = with;

	pack_write(&a->h->out, &a->b, name, value, keep);
}

static void
ask_send(struct h2 *h, struct stream *s)
{
	struct asking a = { h, { 0 } };
	struct buf *b = &a.b;
	bool ends = s->l.body_size == 0;
	size_t at, n;

	h->last_id = h->last_id == 0 ? 1 : h->last_id + 2;
	s->id = h->last_id;
	s->theirs = h->first_window;
	s->ours = LANE_WINDOW;
	h->nopen++;
	if (h->shrink) {
		pack_number_write(b, 32, 5, h->out.most);
		h->shrink = false;
	}
	lane_ask(&s->l, ask_field, &a);
	for (at = 0; at == 0 || at < b->n; at += n) {
		n = b->n - at < FRAME ? b->n - at : FRAME;
		frame(&h->plain, at == 0 ? HEADERS : CONTINUATION, (at == 0 &&
		    ends ? END_STREAM : 0) | (at + n == b->n ? END_HEADERS :
		    0), s->id, b->p + at, n);
	}
	s->sent = ends;
	buf_free(b);
}

static void
body_send(struct h2 *h, struct stream *s)
{
	while (!s->sent && h->plain.n + h->raw.n - h->raw_at < OUT_MOST) {
		size_t n = s->l.body.n - s->body_at;
		int64_t may = h->theirs < s->theirs ? h->theirs : s->theirs;
		bool last;

		if (n > FRAME)
			n = FRAME;
		if ((int64_t)n > may)
			n = may > 0 ? (size_t)may : 0;
		if (n == 0)
			break;
		last = s->body_at + n >= s->l.body_size;
		frame(&h->plain, DATA, last ? END_STREAM : 0, s->id, s->l.body.p
		    + s->body_at, n);
		s->body_at += n;
		h->theirs -= (int64_t)n;
		s->theirs -= (int64_t)n;
		if (last) {
			s->sent = true;
			if (s->l.ended && !s->l.broken)
				h->nopen--;
			buf_free(&s->l.body);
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
		if (s->l.left && (s->id == 0 || s->l.broken || (s->l.ended &&
		    s->sent) || s->l.quit)) {
			if (s->id != 0 && !s->l.broken && !(s->l.ended &&
			    s->sent))
				stream_reset(s, CANCEL);
			stream_free(s);
			continue;
		}
		if (s->l.broken)
			continue;
		if (s->id == 0 && s->l.said && !h->going && h->nopen < h->most)
			ask_send(h, s);
		if (s->id == 0)
			continue;
		body_send(h, s);
		if (s->l.owed > LANE_WINDOW / 2 && !s->l.ended) {
			frame_number(&h->plain, WINDOW_UPDATE, s->id,
			    (uint32_t)s->l.owed);
			s->ours += (int64_t)s->l.owed;
			s->l.owed = 0;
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
		if (s->id != 0 && !s->l.ended && !s->l.broken)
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
	road_end(&h->r);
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
	    0, 4, LANE_WINDOW >> 24, LANE_WINDOW >> 16 & 255, LANE_WINDOW >> 8
	    & 255, LANE_WINDOW & 255,
	    0, 6, HEADS_MOST >> 24, HEADS_MOST >> 16 & 255, HEADS_MOST >> 8 &
	    255, HEADS_MOST & 255 };
	struct h2 *h = arg, **p;
	struct stream *s, *next;
	bool gone = false;

	buf_str(&h->plain, "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n");
	frame(&h->plain, SETTINGS, 0, 0, wishes, sizeof(wishes));
	frame_number(&h->plain, WINDOW_UPDATE, 0, ROAD_WINDOW - 65535);
	h->ours = ROAD_WINDOW;
	h->heard = h->since = now_ms();
	pthread_mutex_lock(&h->r.m);
	take(h);		/* what came with the end of the handshake */
	while (!h->dead) {
		struct pollfd f[2] = { { .fd = h->c->fd, .events = POLLIN },
		    { .fd = h->r.wake[0], .events = POLLIN } };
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
			pthread_mutex_unlock(&h->r.m);
			pthread_mutex_lock(&all_lock);
			pthread_mutex_lock(&h->r.m);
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
		pthread_mutex_unlock(&h->r.m);
		poll(f, 2, h->dry ? 1000 : 0);
		while (f[1].revents != 0 && read(h->r.wake[0], some,
		    sizeof(some)) == (ssize_t)sizeof(some))
			;
		pthread_mutex_lock(&h->r.m);
		if (!h->dry || (f[0].revents & ~POLLOUT))
			take(h);
	}
	give(h);
	pthread_mutex_unlock(&h->r.m);
	if (!gone) {
		pthread_mutex_lock(&all_lock);
		for (p = &all; *p != h; p = &(*p)->next)
			;
		*p = h->next;
		pthread_mutex_unlock(&all_lock);
	}
	/* Nobody can come any more, but some may still be here. */
	pthread_mutex_lock(&h->r.m);
	for (s = h->streams; s != NULL; s = next) {
		next = s->next;
		if (s->id == 0)
			s->l.refused = true;
		if (!s->l.ended && !s->l.broken)
			stream_over(s, true);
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
	if (!road_start(&h->r)) {
		h2_free(h);
		return;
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
	struct h2 *h;

	pthread_mutex_lock(&all_lock);
	for (h = all; h != NULL; h = h->next) {
		if (strcmp(h->key, key) != 0)
			continue;
		pthread_mutex_lock(&h->r.m);
		if (!h->dead && !h->going && h->last_id < ID_MOST)
			break;
		pthread_mutex_unlock(&h->r.m);
	}
	if (h != NULL) {
		s = xcalloc(1, sizeof(*s));
		s->h = h;
		lane_start(&s->l, &h->r);
		for (end = &h->streams; *end != NULL; end = &(*end)->next)
			;
		*end = s;
		pthread_mutex_unlock(&h->r.m);
		c = lane_conn(&s->l, key);
	}
	pthread_mutex_unlock(&all_lock);
	return c;
}
