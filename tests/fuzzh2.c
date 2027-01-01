/* SPDX-License-Identifier: 0BSD */
/* Gives broken frames and headers to HTTP/2, to find bytes used that shouldn't
 * be. And what's packed has to be the same when it's unpacked.
 * usage: fuzzh2 seed times */
#include "../src/h2.c"

#include <stdio.h>

static uint64_t state;
static uint32_t wild;			/* one in how many is broken */
static unsigned long answers, resets, ends, given_up;

static uint32_t
dice(uint32_t n)
{
	state ^= state << 13;
	state ^= state >> 7;
	state ^= state << 17;
	return (uint32_t)(state >> 20) % n;
}

/* ---- What it needs from others ---- */

void net_old(const char *key) { (void)key; }
void net_stand_in(void) { }
void conn_free(struct conn *c) { free(c); }
void tls_use(struct tls *t, const struct tls_way *w) { (void)t, (void)w; }
ssize_t tls_some(struct tls *t, void *with, void *to, size_t n)
{ (void)t, (void)with, (void)to, (void)n; return -1; }
bool tls_write(struct tls *t, void *with, const void *p, size_t n)
{ (void)t, (void)with, (void)p, (void)n; return true; }

/* ---- Headers ---- */

static struct buf want, got;

static bool
one(void *with, const char *name, size_t name_n, const char *value, size_t n)
{
	(void)with;
	buf_add(&got, name, name_n);
	buf_str(&got, "=");
	buf_add(&got, value, n);
	buf_str(&got, "\n");
	return true;
}

static void
some_text(char *to, int most)
{
	int n = (int)dice((uint32_t)most), i;

	for (i = 0; i < n; i++)
		to[i] = (char)(dice(9) ? 'a' + dice(26) : 1 + dice(255));
	to[i] = '\0';
}

static void
round_trip(struct pack *out, struct pack *in)
{
	struct buf b = { 0 };
	char name[40], value[400];
	int n = (int)dice(12);

	want.n = got.n = 0;
	buf_add(&want, "", 0);
	buf_add(&got, "", 0);
	if (dice(9) == 0) {
		pack_limit(out, dice(4097));
		pack_number_write(&b, 32, 5, out->most);
	}
	while (n-- > 0) {
		if (dice(2)) {
			strcpy(name, fixed[dice(COUNT(fixed))].name);
			strcpy(value, fixed[dice(COUNT(fixed))].value);
		} else {
			some_text(name + 1, 30);
			name[0] = 'x';
			some_text(value, dice(5) ? 9 : 390);
		}
		if (dice(3) == 0 && out->n > 0) {
			struct pack_entry *e = pack_at(out, (int)dice((uint32_t)
			    out->n));

			snprintf(name, sizeof(name), "%s", e->name);
			if (dice(2))
				snprintf(value, sizeof(value), "%s", e->value);
		}
		buf_printf(&want, "%s=%s\n", name, value);
		pack_write(out, &b, name, value, dice(4) > 0);
	}
	if (!pack_read(in, (const uint8_t *)b.p, b.n, one, NULL) || strcmp(
	    want.p, got.p) != 0 || in->n != out->n || in->size != out->size) {
		printf("not the same:\n%s---\n%s", want.p, got.p);
		abort();
	}
	buf_free(&b);
}

/* ---- Frames ---- */

static void
ask(struct h2 *h)
{
	static const char *const some[] = {
		"GET / HTTP/1.1\r\nHost: a.b\r\nConnection: keep-alive\r\n"
		    "Accept: */*\r\n\r\n",
		"POST /up?x=y HTTP/1.1\r\nHost: a.b\r\nContent-Length: 70000"
		    "\r\nCookie: a=b\r\n\r\n",
	};
	int which = (int)dice(2);
	struct conn *c = h2_more("a.b"), hold;
	static char body[70000];

	if (c == NULL)
		return;
	hold = *c;
	free(c);
	lane_write(&hold, some[which], strlen(some[which]));
	if (which == 1)
		lane_write(&hold, body, sizeof(body));
	(void)h;
}

static void
frame_make(struct h2 *h, struct pack *out, struct buf *b)
{
	static const uint8_t kinds[] = { DATA, DATA, DATA, HEADERS, HEADERS,
	    HEADERS, CONTINUATION, RST_STREAM, SETTINGS, PING, GOAWAY,
	    WINDOW_UPDATE, WINDOW_UPDATE, PRIORITY, PUSH_PROMISE };
	int type = kinds[dice(COUNT(kinds))], flags = (int)dice(256);
	uint32_t id = h->last_id > 0 ? dice(h->last_id + 1) | 1 : 1, n, i;
	struct buf p = { 0 };

	buf_add(&p, "", 0);
	if (type == HEADERS && dice(wild)) {
		flags = END_HEADERS | (int)dice(2);
		pack_write(out, &p, ":status", dice(5) || (flags & 1) ? "200" : "103", true);
		if (dice(3))
			pack_write(out, &p, "content-type", "text/html", true);
		if (dice(9) == 0)
			pack_write(out, &p, dice(2) ? "A b" : "te\r\nst",
			    dice(2) ? "c\r\nd" : "e", dice(2));
	} else if (type == DATA && dice(wild)) {
		flags = dice(4) == 0;
		n = dice(FRAME + 1);
		for (i = 0; i < n; i++)
			buf_char(&p, 'd');
	} else if (type == RST_STREAM || type == WINDOW_UPDATE) {
		for (i = 0; i < 4; i++)
			buf_char(&p, (char)(i < 2 ? 0 : 1 + dice(255)));
		if (type == WINDOW_UPDATE && dice(2))
			id = 0;
	} else if (type == SETTINGS) {
		flags = 0;
		id = 0;
		for (i = dice(4) * 6; i > 0; i--)
			buf_char(&p, (char)(i % 6 == 5 ? dice(7) : i % 6 != 3 ?
			    0 : dice(9) ? 64 : dice(256)));
	} else if (type == CONTINUATION ? dice(wild) : type == GOAWAY &&
	    dice(20))
		type = PING;
	if (type == PING) {
		flags = (int)dice(2);
		buf_str(&p, "12345678");
	}
	if (type == GOAWAY)
		buf_str(&p, "\1\1\1\1\1\1\1\1");
	if (dice(wild) == 0)
		for (n = dice(60), i = 0; i < n; i++)
			buf_char(&p, (char)dice(256));
	if (p.n > 0 && dice(wild) == 0)
		p.p[dice((uint32_t)p.n)] = (char)dice(256);
	if (p.n > 0 && dice(wild) == 0)
		p.n = dice((uint32_t)p.n);
	if (type == PING || type == GOAWAY || (dice(wild) == 0 && type !=
	    PUSH_PROMISE))
		id = dice(wild) ? 0 : dice(12);
	if (type == PUSH_PROMISE && dice(wild))
		type = 77;
	if (p.n <= FRAME)
		frame(b, type, flags, id, p.p, p.n);
	buf_free(&p);
}

static void
check(struct h2 *h)
{
	struct stream *s;
	int n = 0;

	for (s = h->streams; s != NULL; s = s->next)
		n += s->id != 0 && !s->l.broken && !(s->l.ended && s->sent);
	if (n != h->nopen && !h->dead) {
		printf("%d open, not %d\n", n, h->nopen);
		abort();
	}
}

static void
talk(void)
{
	struct h2 *h = xcalloc(1, sizeof(*h));
	struct pack out = { .most = 4096 };
	struct stream *s, *next;
	struct request r = { 0 };
	static char to[70000];
	int i, k;

	h->c = xcalloc(1, sizeof(*h->c));
	strcpy(h->key, "a.b");
	h->most = 100;
	h->first_window = h->theirs = 65535;
	h->ours = ROAD_WINDOW;
	h->in.most = h->out.most = 4096;
	pthread_mutex_init(&h->r.m, NULL);
	h->r.wake[0] = h->r.wake[1] = -1;
	all = h;
	wild = 5 + dice(3) * dice(400);
	ask(h);
	streams_look(h);
	for (i = (int)dice(200); i > 0 && !h->dead; i--) {
		if (dice(4) == 0)
			ask(h);
		for (k = (int)dice(5); k > 0; k--)
			frame_make(h, &out, &h->got);
		frames_read(h);
		check(h);
		streams_look(h);
		check(h);
		h->plain.n = 0;
		for (s = h->streams; s != NULL; s = next) {
			struct conn c = { .lane = &s->l };

			next = s->next;
			if (!s->l.left && (s->l.in.n > s->l.in_at || s->l.ended ||
			    s->l.broken)) {
				ssize_t n = lane_read(&c, to, 1 + dice(sizeof(
				    to)), &r, 0);

				answers += n > 0;
				ends += n == 0;
				resets += n < 0;
			}
			if (!s->l.left && dice(s->l.ended || s->l.broken ? 2 : 40)
			    == 0)
				lane_leave(&s->l, dice(2));
		}
	}
	given_up += h->dead;
	while (h->streams != NULL)
		stream_free(h->streams);
	all = NULL;
	pack_free(&out);
	h2_free(h);
}

int
main(int argc, char **argv)
{
	long n, i;
	struct pack out = { .most = 4096 }, in = { .most = 4096 };

	state = argc > 1 ? strtoull(argv[1], NULL, 10) * 2654435761u + 1 : 1;
	n = argc > 2 ? atol(argv[2]) : 10000;
	for (i = 0; i < n; i++) {
		round_trip(&out, &in);
		if (i % 10 == 0)
			talk();
	}
	pack_free(&out);
	pack_free(&in);
	printf("%ld times; %lu answers, %lu ends, %lu breaks, %lu given up\n",
	    n, answers, ends, resets, given_up);
	return 0;
}
