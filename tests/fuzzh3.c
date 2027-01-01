/* SPDX-License-Identifier: 0BSD */
/* Gives broken frames and headers to HTTP/3, to find bytes used that shouldn't
 * be. When nothing is broken, all answers have to be right.
 * usage: fuzzh3 seed times */
#include "../src/h3.c"

static uint64_t state;
static uint32_t wild;			/* one in how many is broken, or 0 */
static unsigned long answers, breaks, given_up, good;

static uint32_t
dice(uint32_t n)
{
	state ^= state << 13;
	state ^= state >> 7;
	state ^= state << 17;
	return (uint32_t)(state >> 20) % n;
}

static bool
odd(void)
{
	return wild > 0 && dice(wild) == 0;
}

/* ---- What it needs from others ---- */

void net_old(const char *key) { (void)key; }
void net_stand_in(void) { }
void conn_free(struct conn *c) { free(c); }
const char *site_of(const char *host) { return host; }
void tls_use(struct tls *t, const struct tls_way *w) { (void)t, (void)w; }
ssize_t tls_some(struct tls *t, void *with, void *to, size_t n)
{ (void)t, (void)with, (void)to, (void)n; return -1; }
bool tls_write(struct tls *t, void *with, const void *p, size_t n)
{ (void)t, (void)with, (void)p, (void)n; return true; }
struct tls *tls_new(const char *host, const struct tls_way *way)
{ (void)host, (void)way; return NULL; }
void tls_part(struct tls *t, const struct tls_apart *way, const uint8_t *p,
    size_t n) { (void)t, (void)way, (void)p, (void)n; }
bool tls_connect(struct tls *t, void *with)
{ (void)t, (void)with; return false; }
void tls_free(struct tls *t) { (void)t; }

/* ---- QUIC without a network ---- */

struct quic_stream {
	struct quic_stream *next;
	struct quic *q;
	uint64_t id, why;
	struct buf in, out;
	size_t at, heard;
	bool ends, broken, given, answered;
	int n;
};
struct quic {
	struct quic_stream *streams;
	uint64_t both, one;
	bool over;
	uint64_t number;
};

static struct quic_stream *
make(struct quic *q, uint64_t id)
{
	struct quic_stream *s = xcalloc(1, sizeof(*s));

	s->q = q;
	s->id = id;
	s->next = q->streams;
	q->streams = s;
	return s;
}

struct quic *quic_new(uint32_t a, uint32_t b, int64_t now)
{ (void)a, (void)b, (void)now; return xcalloc(1, sizeof(struct quic)); }
void quic_take(struct quic *q, uint8_t *p, size_t n, int64_t now)
{ (void)q, (void)p, (void)n, (void)now; }
size_t quic_give(struct quic *q, uint8_t *to, int64_t now)
{ (void)q, (void)to, (void)now; return 0; }
int64_t quic_when(const struct quic *q) { (void)q; return 0; }
void quic_tick(struct quic *q, int64_t now) { (void)q, (void)now; }
bool quic_over(const struct quic *q) { return q->over; }
void quic_ping(struct quic *q) { (void)q; }
int64_t quic_silent(const struct quic *q, int64_t now)
{ (void)q, (void)now; return 0; }
const uint8_t *quic_wishes(struct quic *q, size_t *n)
{ (void)q; *n = 0; return NULL; }
bool quic_heard_wishes(struct quic *q, const uint8_t *p, size_t n)
{ (void)q, (void)p, (void)n; return true; }
void quic_say(struct quic *q, int stage, const uint8_t *p, size_t n)
{ (void)q, (void)stage, (void)p, (void)n; }
size_t quic_hear(struct quic *q, int stage, uint8_t *to, size_t n)
{ (void)q, (void)stage, (void)to, (void)n; return 0; }
void quic_secret(struct quic *q, int stage, bool mine, enum cipher c, int hash,
    const uint8_t *s)
{ (void)q, (void)stage, (void)mine, (void)c, (void)hash, (void)s; }
void quic_allow(struct quic_stream *s, size_t n) { (void)s, (void)n; }
size_t quic_waits(const struct quic_stream *s) { (void)s; return dice(2) <<
    18; }
uint64_t quic_id(const struct quic_stream *s) { return s->id; }

void
quic_close(struct quic *q, bool mine, uint64_t number)
{
	(void)mine;
	if (!q->over)
		q->number = number;
	q->over = true;
}

static void
gone(struct quic_stream *s)
{
	struct quic_stream **p;

	for (p = &s->q->streams; *p != s; p = &(*p)->next)
		;
	*p = s->next;
	buf_free(&s->in);
	buf_free(&s->out);
	free(s);
}

void
quic_free(struct quic *q)
{
	if (q == NULL)
		return;
	while (q->streams != NULL)
		gone(q->streams);
	free(q);
}

struct quic_stream *
quic_open(struct quic *q, bool both)
{
	struct quic_stream *s;

	if (both && dice(8) == 0)
		return NULL;
	s = make(q, both ? q->both++ * 4 : q->one++ * 4 + 2);
	s->given = true;
	return s;
}

struct quic_stream *
quic_came(struct quic *q)
{
	struct quic_stream *s;

	for (s = q->streams; s != NULL && s->given; s = s->next)
		;
	if (s != NULL)
		s->given = true;
	return s;
}

void
quic_write(struct quic_stream *s, const void *p, size_t n, bool end)
{
	(void)end;
	buf_add(&s->out, p, n);
}

/* Each part is a copy, so that nothing beyond it is used. */
static uint8_t *part;

const uint8_t *
quic_ready(const struct quic_stream *s, size_t *n)
{
	*n = s->broken ? 0 : s->in.n - s->at;
	if (*n == 0)
		return NULL;
	free(part);
	part = xmalloc(*n);
	memcpy(part, s->in.p + s->at, *n);
	return part;
}

void
quic_eat(struct quic_stream *s, size_t n)
{
	if (n > s->in.n - s->at)
		printf("too much is eaten\n"), exit(1);
	s->at += n;
}

bool
quic_ended(const struct quic_stream *s)
{
	return s->ends && s->at == s->in.n;
}

bool
quic_broken(const struct quic_stream *s, uint64_t *number)
{
	*number = s->why;
	return s->broken;
}

void
quic_leave(struct quic_stream *s, uint64_t number)
{
	(void)number;
	gone(s);
}

/* ---- The server ---- */

struct server {
	struct quic *q;
	struct quic_stream *ways[3];
	struct qpack in, out;
	struct quic_stream *pack, *unpack;	/* what we get from there */
	size_t pack_at, unpack_at;
};

static void
frame(struct buf *b, uint64_t type, const void *p, size_t n)
{
	if (odd())
		type = dice(16);
	var_add(b, type);
	var_add(b, odd() ? dice(300) : n);
	buf_add(b, p, n);
}

/* It comes in parts of any size. */
static void
come(struct quic *q, struct quic_stream *s, struct buf *b)
{
	struct quic_stream *k;
	size_t i;

	for (k = q->streams; k != NULL && k != s; k = k->next)
		;
	if (k == NULL) {		/* It didn't want that one. */
		buf_free(b);
		return;
	}
	for (i = 0; i < b->n; i++)
		if (wild && dice(wild * 50) == 0)
			b->p[i] = (char)dice(256);
	buf_add(&s->in, b->p, b->n);
	buf_free(b);
}

static bool
nothing(void *with, const char *name, size_t name_n, const char *value,
    size_t n)
{
	(void)with, (void)name, (void)name_n, (void)value, (void)n;
	return true;
}

static void
answer(struct server *v, struct quic_stream *s)
{
	struct buf b = { 0 }, say = { 0 }, first = { 0 }, all = { 0 };
	struct qpack_section k = { 0 };
	char name[40], value[40];
	bool early;
	int i;

	switch (s->n) {
	case 0:
		if ((early = dice(10) == 0))
			s->n--;
		qpack_write(&v->out, &k, &b, ":status", early ? "103" : "200",
		    true, &say);
		for (i = (int)dice(6); i > 0; i--) {
			snprintf(name, sizeof(name), "x-%u", dice(30));
			snprintf(value, sizeof(value), "%0*u", (int)dice(30) +
			    1, dice(4));
			qpack_write(&v->out, &k, &b, name, value, dice(4) != 0,
			    &say);
		}
		snprintf(value, sizeof(value), "%llu",
		    (unsigned long long)s->id);
		qpack_write(&v->out, &k, &b, "id", value, false, &say);
		qpack_end(&v->out, &k, s->id, &first);
		buf_add(&first, b.p, b.n);
		frame(&all, HEADERS, first.p, first.n);
		if (say.n > 0)
			come(v->q, v->ways[1], &say);
		s->n++;
		break;
	case 1:
		if (dice(4) == 0)
			frame(&all, 0x21, "grease", 6);
		if (dice(4) == 0) {
			s->n++;
			break;
		}
		for (i = (int)dice(100); i > 0; i--)
			buf_char(&b, (char)(s->heard++ * 3));
		frame(&all, DATA, b.p, b.n);
		break;
	default:
		s->ends = true;
	}
	if (all.n > 0)
		come(v->q, s, &all);
	buf_free(&b);
	buf_free(&first);
	buf_free(&say);
}

/* It reads what we've said. */
static void
server_reads(struct server *v)
{
	struct quic_stream *s;
	ssize_t k;

	if (v->pack->out.n > v->pack_at) {
		k = qpack_learn(&v->in, (uint8_t *)v->pack->out.p + v->pack_at,
		    v->pack->out.n - v->pack_at);
		if (k < 0)
			printf("what we say can't be read\n"), exit(1);
		v->pack_at += (size_t)k;
	}
	if (v->unpack->out.n > v->unpack_at) {
		k = qpack_heard(&v->out, (uint8_t *)v->unpack->out.p +
		    v->unpack_at, v->unpack->out.n - v->unpack_at);
		if (k < 0 && wild == 0)
			printf("our answer is wrong\n"), exit(1);
		v->unpack_at = k < 0 ? v->unpack->out.n : v->unpack_at +
		    (size_t)k;
	}
	for (s = v->q->streams; s != NULL; s = s->next) {
		const uint8_t *p = (uint8_t *)s->out.p, *end;
		uint64_t type, n;
		bool used;
		struct buf b = { 0 };

		if (s->id % 4 != 0 || s->answered || p == NULL)
			continue;
		end = p + s->out.n;
		if (!var_get(&p, end, &type) || !var_get(&p, end, &n) || type
		    != HEADERS || n > (size_t)(end - p) || !qpack_read(&v->in,
		    p, (size_t)n, nothing, NULL, &used))
			printf("our headers can't be read\n"), exit(1);
		s->answered = true;
		if (used) {
			pack_number_write(&b, 0x80, 7, (size_t)s->id);
			come(v->q, v->ways[2], &b);
		}
	}
	if (v->in.added > 0 && dice(3) == 0) {
		struct buf b = { 0 };
		uint64_t more = v->in.added - v->q->number;

		if (more > 0) {
			pack_number_write(&b, 0, 6, (size_t)more);
			v->q->number = v->in.added;
			come(v->q, v->ways[2], &b);
		}
	}
}

/* Is it what was sent? */
static void
check(struct stream *s, const char *p, size_t n, uint64_t id)
{
	char want[40];
	const char *body = NULL, *at;
	size_t i;

	(void)s;
	snprintf(want, sizeof(want), "\r\nid: %llu\r\n\r\n",
	    (unsigned long long)id);
	for (at = p; (at = memmem(at, (size_t)(p + n - at), want,
	    strlen(want))) != NULL; at += strlen(want))
		body = at + strlen(want);
	if (body == NULL || strncmp(p, "HTTP/1.1 ", 9) != 0)
		printf("the headers are wrong:\n%.*s\n", (int)n, p), exit(1);
	for (i = 0; body + i < p + n; i++)
		if (body[i] != (char)(i * 3))
			printf("the body is wrong at %zu\n", i), exit(1);
	good++;
}

static void
once(void)
{
	struct h3 *h = xcalloc(1, sizeof(*h));
	struct server v = { 0 };
	struct request r = { 0 };
	struct buf b = { 0 };
	struct stream *s, *next;
	struct buf all[40] = { { 0 } };
	struct stream *of[40] = { 0 };
	uint64_t ids[40] = { 0 };
	int turns = (int)dice(400), i, n = 0;

	wild = dice(3) == 0 ? 0 : 3 + dice(200);
	h->fd = -1;
	h->up = true;
	h->r.wake[0] = h->r.wake[1] = -1;
	pthread_mutex_init(&h->r.m, NULL);
	strcpy(h->key, "https a.b 443");
	h->q = v.q = quic_new(0, 0, 0);
	h->control = quic_open(h->q, false);
	h->pack = v.pack = quic_open(h->q, false);
	h->unpack = v.unpack = quic_open(h->q, false);
	for (i = 0; i < 3; i++) {
		v.ways[i] = make(v.q, (uint64_t)i * 4 + 3);
		buf_char(&b, i == 0 ? 0 : i == 1 ? 2 : 3);
		come(v.q, v.ways[i], &b);
	}
	var_add(&b, 1);
	var_add(&b, dice(3) == 0 ? dice(300) : 4096);
	var_add(&b, 7);
	var_add(&b, 0);
	{
		struct buf f = { 0 };

		frame(&f, SETTINGS, b.p, b.n);
		buf_free(&b);
		come(v.q, v.ways[0], &f);
	}
	qpack_limit(&v.out, dice(3) == 0 ? dice(400) : 4096, &b);
	v.out.theirs = 4096;		/* We said so, and it takes less. */
	if (b.n > 0)
		come(v.q, v.ways[1], &b);

	for (; turns > 0 && !h->dead; turns--) {
		struct quic_stream *q;

		if (n < 40 && dice(4) == 0) {
			static const char ask[] = "POST /a HTTP/1.1\r\n"
			    "Host: a.b\r\nUser-Agent: some\r\nX-It: yes\r\n"
			    "Cookie: a=b\r\nContent-Length: 5\r\n\r\n";
			struct conn *c = one_more(h, h->key);

			if (c == NULL)
				break;		/* It's going. */
			lane_write(c, ask, sizeof(ask) - 1);
			lane_write(c, "12345", 5);
			of[n++] = (struct stream *)c->lane;
			free(c);
		}
		server_reads(&v);
		for (q = v.q->streams; q != NULL; q = q->next)
			if (q->id % 4 == 0 && q->answered && !q->ends &&
			    dice(3) == 0)
				answer(&v, q);
		if (odd()) {
			q = v.q->streams;
			for (i = (int)dice(5); i > 0 && q->next != NULL; i--)
				q = q->next;
			if (dice(2))
				q->ends = true;
			else {
				q->broken = true;
				q->why = 0x100 + dice(20);
			}
		}
		if (odd()) {
			frame(&b, GOAWAY, "\4", 1);
			come(v.q, v.ways[0], &b);
		}
		if (odd())
			make(v.q, 4 * (uint64_t)dice(99) + 3);
		came_look(h);
		if (!h->dead)
			streams_look(h);
		for (i = 0; i < n; i++) {
			struct conn c = { 0 };
			char to[500];
			ssize_t k;

			if ((s = of[i]) == NULL || dice(3) != 0)
				continue;
			if (s->q != NULL)
				ids[i] = s->q->id;
			if (s->l.in.n == s->l.in_at && !s->l.ended &&
			    !s->l.broken && dice(100) != 0)
				continue;
			c.lane = &s->l;
			k = s->l.in.n == s->l.in_at && !s->l.ended &&
			    !s->l.broken ? -2 : lane_read(&c, to, sizeof(to),
			    &r, 0);
			if (k > 0) {
				buf_add(&all[i], to, (size_t)k);
				continue;
			}
			answers += k == 0;
			breaks += k == -1;
			if (wild == 0 && k == -1)
				printf("it broke off\n"), exit(1);
			if (wild == 0 && k == 0)
				check(s, all[i].p, all[i].n, ids[i]);
			lane_leave(&s->l, k == 0);
			of[i] = NULL;
		}
	}
	if (wild == 0 && h->dead)
		printf("it's over: %llx\n", (unsigned long long)v.q->number),
		    exit(1);
	given_up += h->dead;
	for (s = h->streams; s != NULL; s = next) {
		next = s->next;
		s->q = NULL;
		stream_free(s);
	}
	for (i = 0; i < 40; i++)
		buf_free(&all[i]);
	qpack_free(&v.in);
	qpack_free(&v.out);
	h3_free(h);
}

int
main(int argc, char **argv)
{
	unsigned long times = argc > 2 ? strtoul(argv[2], NULL, 10) : 1000, i;

	state = (argc > 1 ? strtoull(argv[1], NULL, 10) : 1) *
	    0x9e3779b97f4a7c15u | 1;
	for (i = 0; i < times; i++)
		once();
	free(part);
	printf("%lu times; %lu answers, %lu of them checked, %lu breaks, %lu "
	    "given up\n", times, answers, good, breaks, given_up);
	return 0;
}
