/* SPDX-License-Identifier: 0BSD */
/* A server that encrypts well but says broken things, for QUIC, to find bytes
 * used that shouldn't be. And when it says nothing wrong, all has to arrive.
 * usage: fuzzquic seed times */
#include "../src/quic.c"

static uint64_t state;
static unsigned long taken, given, over, whole;

static uint32_t
dice(uint32_t n)
{
	state ^= state << 13;
	state ^= state >> 7;
	state ^= state << 17;
	return (uint32_t)(state >> 20) % n;
}

/* ---- What it needs from tls.c ---- */

void
tls_expand(int hash, const uint8_t *secret, const char *label,
    const uint8_t *with, size_t with_n, uint8_t *out, size_t n)
{
	(void)with, (void)with_n;
	hkdf_expand(hash, secret, label, strlen(label), out, n);
}

/* ---- The server ---- */

static uint64_t numbers[3], saw[3];
static uint32_t wild;

/* Something that makes sense, or nearly */
static uint64_t
some(uint64_t right)
{
	switch (wild > 0 ? dice(wild) : 9) {
	case 0:
		return (uint64_t)dice(1 << 30) << dice(33);
	case 1:
		return right + dice(5) - 2;
	case 2:
		return (UINT64_MAX >> 2) - dice(3);
	default:
		return right & UINT64_MAX >> 2;
	}
}

static size_t
frame(struct quic *q, int stage, uint8_t *p, size_t most)
{
	static const uint8_t kinds[] = { 0, 1, 2, 2, 2, 3, 6, 6, 6, 4, 5, 7, 8,
	    10, 12, 14, 15, 14, 14, 16, 17, 18, 19, 20, 21, 22, 23, 24, 26, 30,
	    14, 14, 25, 27, 28, 29, 31, 48 };
	size_t n = 0, k, i;
	int type = kinds[dice(dice(300) == 0 ? sizeof(kinds) : stage == 2 ?
	    sizeof(kinds) - 6 : 9)];
	uint64_t a;
	struct quic_stream *s = q->streams;

	if (most < 64)
		return 0;
	for (i = dice(8); s != NULL && s->next != NULL && i > 0; i--)
		s = s->next;
	a = s != NULL ? s->id : 0;
	if (dice(8) == 0)
		a = q->came_next * 4 + 3;
	if ((type == STOP || type == MAX_STREAM_DATA) && (s == NULL || a % 4 ==
	    3) && dice(300))
		return 0;
	if ((type == RESET || (type >= STREAM && type <= STREAM_LAST)) &&
	    (s == NULL || a % 4 == 2))
		a = q->came_next * 4 + 3;
	p[n++] = (uint8_t)type;
#define PUT(v) n += var_put(p + n, some(v))
	switch (type) {
	case ACK:
	case ACK_ECN:
		saw[stage] = q->space[stage].next;
		if (saw[stage] == 0)
			return 0;
		PUT(saw[stage] - 1);
		PUT(dice(1000));
		if (saw[stage] > 9 && dice(3) == 0) {
			PUT(1);
			PUT(dice(3));
			PUT(dice(3));
			PUT(dice(3));
		} else {
			PUT(0);
			PUT(dice((uint32_t)saw[stage]));
		}
		if (type == ACK_ECN) {
			PUT(1);
			PUT(1);
			PUT(1);
		}
		break;
	case RESET:
		PUT(a);
		PUT(dice(9));
		PUT(s != NULL && s->id == a ? s->in.top + dice(9) : 0);
		break;
	case STREAM_BLOCKED:
		a = (uint64_t)dice(4) * 4 + 3;
		/* FALLTHROUGH */
	case STOP:
	case MAX_STREAM_DATA:
		PUT(a);
		PUT(dice(1 << 20));
		break;
	case CRYPTO:
		k = dice(40);
		PUT(q->space[stage].hear.at + dice(40));
		PUT(k);
		n += k;
		break;
	case TOKEN:
		PUT(5);
		n += 5;
		break;
	case MAX_DATA:
	case MAX_BOTH:
	case MAX_ONE:
	case BLOCKED:
	case BOTH_BLOCKED:
	case ONE_BLOCKED:
		PUT(dice(1 << dice(20)));
		break;
	case NEW_ID:
		a = q->id_floor + dice(4);
		PUT(a + dice(2));
		PUT(a);
		p[n++] = wild && dice(wild) == 0 ? (uint8_t)dice(256) : 8;
		memset(p + n, 7, 24);
		n += 24;
		break;
	case RETIRE:
		PUT(0);
		break;
	case CHALLENGE:
	case RESPONSE:
		n += 8;
		break;
	case CLOSE:
		if (dice(20) != 0)
			return 0;
		PUT(1);
		PUT(1);
		PUT(0);
		break;
	case CLOSE_MINE:
		if (dice(20) != 0)
			return 0;
		PUT(0x100);
		PUT(0);
		break;
	default:
		if (type < STREAM || type > STREAM_LAST)
			break;
		k = dice(most > 300 ? 200 : 20);
		PUT(a);
		if (type & 4)
			PUT(s != NULL && s->id == a ? s->in.at + dice(400) :
			    0);
		if (type & 2)
			PUT(k);
		memset(p + n, 'a', k);
		n += k;
		if (!(type & 2) && dice(2))
			return n | 1 << 16;
	}
	return n;
}

/* One packet with all that in it, as the server would make it */
static size_t
packet(struct quic *q, int stage, uint8_t *to, const uint8_t *what, size_t n)
{
	struct space *s = &q->space[stage];
	uint64_t number = numbers[stage]++;
	uint8_t nonce[12], mask[5];
	size_t at = 1, length = 0;
	const struct keys *k = &s->in;

	if (stage == 2) {
		bool next = dice(200) == 0;

		k = next ? &q->in_next : k;
		to[0] = (uint8_t)(0x43 | (q->phase_in ^ next) << 2);
	} else {
		to[0] = (uint8_t)(0xc3 | stage << 5);
		memcpy(to + 1, "\0\0\0\1\0", 5);
		at = 6;
		to[at++] = q->ids[0].n;
		memcpy(to + at, q->ids[0].p, q->ids[0].n);
		at += q->ids[0].n;
		if (stage == 0)
			to[at++] = 0;
		length = at;
		at += 2;
		to[length] = (uint8_t)(0x40 | (4 + n + TAG) >> 8);
		to[length + 1] = (uint8_t)(4 + n + TAG);
	}
	length = at;
	to[at++] = (uint8_t)(number >> 24);
	to[at++] = (uint8_t)(number >> 16);
	to[at++] = (uint8_t)(number >> 8);
	to[at++] = (uint8_t)number;
	memcpy(to + at, what, n);
	nonce_of(k, number, nonce);
	aead_seal(&k->aead, nonce, to, at, to + at, n, to + at);
	aead_mask(&s->hide_in, to + length + 4, mask);
	to[0] ^= mask[0] & (stage == 2 ? 0x1f : 0x0f);
	for (int i = 0; i < 4; i++)
		to[length + (size_t)i] ^= mask[i + 1];
	return at + n + TAG;
}

static void
check(const struct quic *q)
{
	uint64_t flight = 0;

	for (int i = 0; i < 3; i++) {
		const struct sent *e;

		for (e = q->space[i].first; e != NULL; e = e->next) {
			flight += e->size;
			if (e->next == NULL && q->space[i].last != &e->next)
				printf("the list is broken\n"), exit(1);
		}
		if (q->space[i].first == NULL && q->space[i].last !=
		    &q->space[i].first)
			printf("the empty list is broken\n"), exit(1);
	}
	if (flight != q->flight) {
		printf("%llu on the way, not %llu\n",
		    (unsigned long long)flight, (unsigned long long)q->flight);
		exit(1);
	}
}

static void
once(void)
{
	int64_t now = 1000000 + dice(1000);
	struct quic *q = quic_new(1 << 16, 1 << 18, now);
	struct quic_stream *mine[12] = { 0 };
	static const uint8_t secret[48] = "not a secret at all";
	uint8_t out[QUIC_GIVE], in[4096], what[2048], sum[64];
	size_t n, k;
	int i, stage = 0, turns = (int)dice(300);

	memset(numbers, 0, sizeof(numbers));
	memset(saw, 0, sizeof(saw));
	wild = dice(3) == 0 ? 0 : 5 + dice(300);
	quic_say(q, 0, (const uint8_t *)"hello", 5);
	q->both_may = dice(20);
	q->one_may = 3;
	q->stream_may = q->stream_may_one = dice(1 << 17);
	q->out_may = dice(1 << 18);
	for (; turns > 0; turns--) {
		now += dice(3) ? dice(3000) : dice(400000);
		switch (dice(12)) {
		case 0:
			if (stage < 2) {
				stage++;
				quic_secret(q, stage, true, AES_128_GCM,
				    SHA256, secret);
				quic_secret(q, stage, false, AES_128_GCM,
				    SHA256, secret);
				quic_say(q, 1, (const uint8_t *)"done", 4);
			}
			break;
		case 1:
			n = dice(200);
			for (k = 0; k < n; k++)
				in[k] = (uint8_t)dice(256);
			quic_take(q, in, n, now);
			break;
		case 2:
			quic_tick(q, now);
			break;
		case 3:
		case 4:
			i = (int)dice(12);
			if (stage < 2)
				break;
			if (mine[i] == NULL)
				mine[i] = dice(5) ? quic_open(q, dice(4) != 0) :
				    quic_came(q);
			else if (dice(6) == 0) {
				quic_leave(mine[i], dice(9));
				mine[i] = NULL;
			} else if (mine[i]->writes && !mine[i]->out.fin)
				quic_write(mine[i], what, dice(2048), dice(5)
				    == 0);
			if (mine[i] != NULL && quic_ready(mine[i], &n) !=
			    NULL) {
				n = dice((uint32_t)n + 1);
				quic_eat(mine[i], n);
				if (dice(2))
					quic_allow(mine[i], n);
			}
			break;
		default:
			n = 0;
			for (i = (int)dice(6) + 1; i > 0; i--) {
				k = frame(q, stage, what + n, 1400 - n);
				n += k & 0xffff;
				if (k >> 16)
					break;
			}
			if (n < 4 || !q->space[stage].in_on)
				break;
			n = packet(q, stage, in, what, n);
			if (wild && dice(wild) == 0)
				in[dice((uint32_t)n)] ^= (uint8_t)dice(256);
			quic_take(q, in, n, now);
			taken += !quic_over(q);
		}
		if (!q->dead)
			check(q);
		while (dice(8) && (n = quic_give(q, out, now)) > 0) {
			if (n > QUIC_GIVE)
				printf("%zu bytes\n", n), exit(1);
			hash_of(SHA256, out, n, sum);
			given++;
		}
		quic_when(q);
	}
	over += quic_over(q);
	quic_free(q);
}

/* ---- And a good one: what's sent arrives, whatever is lost ---- */

static void
all_of_it(void)
{
	static const uint8_t secret[48] = "nor is this one";
	struct quic *q[2];
	struct quic_stream *s[2];
	int64_t now = 1000000;
	uint32_t loss = dice(40), size[2], at[2] = { 0 }, turns = 0;
	struct { uint8_t p[QUIC_GIVE]; size_t n; int to; int64_t at; } *way;
	int way_n = 0;

	way = xcalloc(2000, sizeof(*way));
	for (int i = 0; i < 2; i++) {
		q[i] = quic_new(1 << 16, 1 << 17, now);
		space_drop(q[i], 0);
		space_drop(q[i], 1);
		quic_secret(q[i], 2, true, AES_128_GCM, SHA256, secret);
		quic_secret(q[i], 2, false, AES_128_GCM, SHA256, secret);
		q[i]->sure = true;
		q[i]->both_may = 1;
		q[i]->stream_may = 1 << 16;
		q[i]->out_may = 1 << 17;
		q[i]->ids[0].n = 0;
		/* Both are clients here, so both think that it's theirs. */
		s[i] = quic_open(q[i], true);
		size[i] = dice(200000);
		for (uint32_t k = 0; k < size[i]; k++) {
			uint8_t c = (uint8_t)(k * 7 + (k >> 8));

			quic_write(s[i], &c, 1, k + 1 == size[i]);
		}
		if (size[i] == 0)
			quic_write(s[i], "", 0, true);
	}
	while (!quic_ended(s[0]) || !quic_ended(s[1])) {
		int64_t next = INT64_MAX;

		if (++turns > 200000 || q[0]->dead || q[1]->dead) {
			printf("only %u of %u and %u of %u arrived (%s, %s)\n",
			    at[0], size[1], at[1], size[0], q[0]->why,
			    q[1]->why);
			exit(1);
		}
		for (int i = 0; i < 2; i++) {
			size_t n;

			while (way_n < 2000 && (n = quic_give(q[i],
			    way[way_n].p, now)) > 0) {
				if (dice(100) < loss)
					continue;
				way[way_n].n = n;
				way[way_n].to = !i;
				way[way_n++].at = now + 10000 + (dice(10) == 0
				    ? dice(20000) : dice(100));
			}
			if (quic_when(q[i]) < next)
				next = quic_when(q[i]);
		}
		for (int i = 0; i < way_n; i++)
			if (way[i].at < next)
				next = way[i].at;
		now = next > now ? next : now;
		for (int i = 0; i < way_n; i++)
			if (way[i].at <= now) {
				quic_take(q[way[i].to], way[i].p, way[i].n,
				    now);
				way[i--] = way[--way_n];
			}
		for (int i = 0; i < 2; i++) {
			const uint8_t *p;
			size_t n;

			quic_tick(q[i], now);
			check(q[i]);
			p = quic_ready(s[i], &n);
			for (size_t k = 0; k < n; k++, at[i]++)
				if (p[k] != (uint8_t)(at[i] * 7 + (at[i] >>
				    8)))
					printf("it's wrong at %u\n", at[i]),
					    exit(1);
			if (n > 0) {
				quic_eat(s[i], n);
				quic_allow(s[i], n);
			}
		}
	}
	if (at[0] != size[1] || at[1] != size[0])
		printf("too much or too little arrived\n"), exit(1);
	whole++;
	quic_free(q[0]);
	quic_free(q[1]);
	free(way);
}

int
main(int argc, char **argv)
{
	unsigned long times = argc > 2 ? strtoul(argv[2], NULL, 10) : 1000, i;

	state = (argc > 1 ? strtoull(argv[1], NULL, 10) : 1) *
	    0x9e3779b97f4a7c15u | 1;
	for (i = 0; i < times; i++) {
		once();
		if (i % 50 == 0)
			all_of_it();
	}
	printf("%lu times; %lu packets taken, %lu given, %lu over, %lu times "
	    "all arrived\n", times, taken, given, over, whole);
	return 0;
}
