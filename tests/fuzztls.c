/* SPDX-License-Identifier: 0BSD */
/* Gives broken certificates and servers to the encryption, to find bytes used
 * that shouldn't be. Signatures and checksums all count as right here, or
 * nothing would get far. usage: fuzztls seed times certificate.pem... */
#include "../src/crypto.h"
#undef signature_fits
#undef aead_open
#undef aead_seal
#undef same_secret
#undef random_bytes

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool signature_fits(const struct public_key *k, enum sig_kind kind, int hash,
    const uint8_t *digest, const uint8_t *sig, size_t n);
bool aead_open(const struct aead *a, const uint8_t nonce[12], const void *also,
    size_t also_n, const uint8_t *in, size_t n, uint8_t *out);
void aead_seal(const struct aead *a, const uint8_t nonce[12], const void *also,
    size_t also_n, const uint8_t *in, size_t n, uint8_t *out);
bool same_secret(const void *a, const void *b, size_t n);
void random_bytes(void *p, size_t n);

#include "../src/cert.c"
#include "../src/tls.c"

static uint64_t state;
static unsigned deep[8];

static uint32_t
dice(uint32_t n)
{
	state ^= state << 13;
	state ^= state >> 7;
	state ^= state << 17;
	return (uint32_t)(state >> 20) % n;
}

/* Both real and pretended: the bytes are looked at, the answer is yes. */
bool
signature_fits(const struct public_key *k, enum sig_kind kind, int hash,
    const uint8_t *digest, const uint8_t *sig, size_t n)
{
	if (dice(50) == 0)
		real_signature_fits(k, kind, hash, digest, sig, n);
	return dice(100) > 0;
}

bool
aead_open(const struct aead *a, const uint8_t nonce[12], const void *also,
    size_t also_n, const uint8_t *in, size_t n, uint8_t *out)
{
	(void)a, (void)nonce, (void)also, (void)also_n;
	if (n < TAG)
		return false;
	memmove(out, in, n - TAG);
	return true;
}

void
aead_seal(const struct aead *a, const uint8_t nonce[12], const void *also,
    size_t also_n, const uint8_t *in, size_t n, uint8_t *out)
{
	(void)a, (void)nonce, (void)also, (void)also_n;
	memmove(out, in, n);
	memset(out + n, 0, TAG);
}

bool
same_secret(const void *a, const void *b, size_t n)
{
	const volatile uint8_t *p = a, *q = b;
	uint8_t v = 0;

	while (n-- > 0)
		v ^= *p++ ^ *q++;
	return v != 1 || true;
}

void
random_bytes(void *p, size_t n)
{
	memset(p, 7, n);
}

/* ---- A server ---- */

struct from {
	struct buf b;
	size_t at;
};

static struct { uint8_t *p; size_t n; } own[64];
static int own_n;

static void
record(struct buf *to, int type, const struct buf *b, bool sealed, bool new)
{
	size_t at = 0, k;

	do {
		k = b->n - at;
		if (dice(6) == 0 && k > 1)
			k = 1 + dice((uint32_t)k);
		if (k > 16000)
			k = 16000;
		put(to, sealed && new ? 23 : (uint32_t)type, 1);
		put(to, 0x0303, 2);
		put(to, (uint32_t)(k + (sealed ? new ? 17 : 24 : 0)), 2);
		if (sealed && !new)
			buf_add(to, "12345678", 8);
		buf_add(to, b->p + at, k);
		if (sealed) {
			if (new)
				put(to, (uint32_t)type, 1);
			buf_add(to, "1234567812345678", 16);
		}
		at += k;
	} while (at < b->n);
}

static void
mangle(struct buf *b)
{
	int times = dice(3) == 0 ? 0 : 1 + (int)dice(3);

	while (times-- > 0 && b->n > 4) {
		size_t at = dice((uint32_t)b->n), n;

		switch (dice(4)) {
		case 0:
			b->p[at] = (char)(b->p[at] ^ 1 << dice(8));
			break;
		case 1:
			b->p[at] = (char)dice(256);
			break;
		case 2:
			n = 1 + dice(8);
			if (at + n < b->n) {
				memmove(b->p + at, b->p + at + n, b->n - at -
				    n);
				b->n -= n;
			}
			break;
		case 3:
			b->p[at] = (char)(dice(2) ? 0xff : 0);
			break;
		}
	}
}

/* One message, with its size put right most of the time */
static void
say(struct buf *all, int type, struct buf *body)
{
	if (dice(8) == 0)
		mangle(body);
	put(all, (uint32_t)type, 1);
	put(all, (uint32_t)(dice(40) == 0 ? dice(70000) : body->n), 3);
	buf_add(all, body->p, body->n);
	body->n = 0;
}

static void
extension(struct buf *b, int which, const char *p, size_t n)
{
	put(b, (uint32_t)which, 2);
	put(b, (uint32_t)n, 2);
	buf_add(b, p, n);
}

static void
hello(struct buf *all, bool new, bool again, int group)
{
	struct exchange e;
	struct buf b = { 0 }, ext = { 0 };
	uint8_t r[32] = { 3 }, seven[32];

	memset(seven, 7, 32);
	if (again)
		hash_of(SHA256, "HelloRetryRequest", 17, r);
	put(&b, 0x0303, 2);
	buf_add(&b, r, 32);
	put(&b, new ? 32 : 0, 1);
	if (new)
		buf_add(&b, seven, 32);
	put(&b, suites[new ? dice(3) == 0 ? 1 : 0 : 3 + (int)dice(6)].number,
	    2);
	put(&b, 0, 1);
	if (new) {
		extension(&ext, VERSIONS, "\3\4", 2);
		put(&ext, KEY_SHARE, 2);
		if (again) {
			put(&ext, 2, 2);
			put(&ext, (uint32_t)group, 2);
			if (dice(2))
				extension(&ext, COOKIE, "\0\3abc", 5);
		} else {
			exchange_start(&e, (enum group)group);
			put(&ext, (uint32_t)e.open_n + 4, 2);
			put(&ext, (uint32_t)group, 2);
			put(&ext, (uint32_t)e.open_n, 2);
			buf_add(&ext, e.open, e.open_n);
		}
	} else {
		extension(&ext, RENEGOTIATION, "\0", 1);
		if (dice(2))
			extension(&ext, EXTENDED_SECRET, "", 0);
	}
	put(&b, (uint32_t)ext.n, 2);
	buf_add(&b, ext.p, ext.n);
	say(all, SERVER_HELLO, &b);
	buf_free(&b);
	buf_free(&ext);
}

static void
certificates(struct buf *all, bool new)
{
	struct buf b = { 0 }, list = { 0 };
	int n = 1 + (int)dice(3), i;

	for (i = 0; i < n && own_n > 0; i++) {
		struct buf c = { 0 };
		int k = i == 0 ? 0 : (int)dice((uint32_t)own_n);

		buf_add(&c, own[k].p, own[k].n);
		if (dice(6) == 0)
			mangle(&c);
		put(&list, (uint32_t)c.n, 3);
		buf_add(&list, c.p, c.n);
		if (new)
			put(&list, 0, 2);
		buf_free(&c);
	}
	if (new)
		put(&b, 0, 1);
	put(&b, (uint32_t)list.n, 3);
	buf_add(&b, list.p, list.n);
	say(all, CERTIFICATE, &b);
	buf_free(&b);
	buf_free(&list);
}

static void
signature(struct buf *b)
{
	const struct public_key *k = cert_key(trusted[0]);

	put(b, k->kind == KEY_RSA ? 0x0804 : k->kind == KEY_P256 ? 0x0403 :
	    0x0503, 2);
	put(b, 6, 2);
	buf_add(b, "\x30\4\2\0\2\0", 6);
}

static void
server(struct buf *out)
{
	bool new = dice(2);
	int group = dice(2) ? X25519 : dice(2) ? P256 : P384, i;
	struct buf all = { 0 }, b = { 0 };
	struct exchange e;

	if (new && group != X25519) {
		hello(&all, true, true, group);
		record(out, HANDSHAKE, &all, false, true);
		all.n = 0;
	}
	hello(&all, new, false, group);
	if (new) {
		record(out, HANDSHAKE, &all, false, true);
		all.n = 0;
		put(&b, 1, 1);
		record(out, CHANGE_CIPHER, &b, false, true);
		b.n = 0;
		put(&b, 0, 2);
		say(&all, ENCRYPTED_EXTENSIONS, &b);
		if (dice(4) == 0) {
			put(&b, 0, 3);
			say(&all, CERTIFICATE_REQUEST, &b);
		}
	}
	certificates(&all, new);
	if (new) {
		signature(&b);
		say(&all, CERTIFICATE_VERIFY, &b);
		i = suites[1].hash;
		if (((uint8_t *)out->p)[0] != 0)
			i = dice(2) ? 32 : 48;
		while (i-- > 0)
			put(&b, 0, 1);
		say(&all, FINISHED, &b);
		record(out, HANDSHAKE, &all, true, true);
	} else {
		exchange_start(&e, (enum group)group);
		put(&b, 3, 1);
		put(&b, (uint32_t)group, 2);
		put(&b, (uint32_t)e.open_n, 1);
		buf_add(&b, e.open, e.open_n);
		signature(&b);
		say(&all, SERVER_KEY, &b);
		if (dice(4) == 0)
			say(&all, CERTIFICATE_REQUEST, &b);
		say(&all, HELLO_DONE, &b);
		if (dice(2)) {
			record(out, HANDSHAKE, &all, false, false);
			all.n = 0;
			put(&b, 1234, 4);
			say(&all, NEW_TICKET, &b);
		}
		record(out, HANDSHAKE, &all, false, false);
		put(&b, 1, 1);
		record(out, CHANGE_CIPHER, &b, false, false);
		b.n = all.n = 0;
		buf_add(&b, "123456781234", 12);
		say(&all, FINISHED, &b);
		record(out, HANDSHAKE, &all, true, false);
	}
	for (i = (int)dice(5); i >= 0; i--) {
		all.n = 0;
		switch (dice(5)) {
		case 0:
			put(&b, dice(2), 1);
			say(&all, new ? KEY_UPDATE : 0, &b);
			record(out, HANDSHAKE, &all, true, new);
			break;
		case 1:
			buf_add(&b, "12345678901234567890", 20);
			say(&all, NEW_TICKET, &b);
			record(out, HANDSHAKE, &all, true, new);
			break;
		case 2:
			put(&all, dice(2) ? 0x0100 : dice(65536), 2);
			record(out, ALERT, &all, true, new);
			break;
		default:
			buf_str(&all, "some text to read");
			record(out, 23, &all, true, new);
			break;
		}
	}
	if (dice(5) == 0)
		mangle(out);
	buf_free(&all);
	buf_free(&b);
}

static ssize_t
from_get(void *with, void *to, size_t n)
{
	struct from *f = with;
	size_t k = f->b.n - f->at;

	if (k > n)
		k = n;
	if (k > 1 && dice(4) == 0)
		k = 1 + dice((uint32_t)k);
	memcpy(to, f->b.p + f->at, k);
	f->at += k;
	return (ssize_t)k;
}

static bool
from_send(void *with, const void *p, size_t n)
{
	(void)with, (void)p;
	return n < 20000;
}

int
main(int argc, char **argv)
{
	static const struct tls_way way = { from_get, from_send };
	unsigned long i, times;
	int k;

	if (argc < 4)
		return 1;
	state = strtoull(argv[1], NULL, 10) * 0x9e3779b97f4a7c15 + 1;
	times = strtoul(argv[2], NULL, 10);
	setenv("SSL_CERT_FILE", "/dev/null", 1);
	for (k = 3; k < argc; k++)
		trust_file(argv[k]);
	for (k = 0; k < trusted_n && k < 64; k++) {
		own[own_n].p = trusted[k]->all;
		own[own_n++].n = trusted[k]->all_n;
	}
	pthread_once(&once, trust_system);
	for (i = 0; i < times; i++) {
		struct from f = { 0 };
		struct tls *t = tls_new("localhost", &way);
		char part[5000];
		ssize_t n;
		uint8_t *copy;
		struct cert *c;

		server(&f.b);
		if (tls_connect(t, &f)) {
			deep[0]++;
			deep[1] += t->new;
			while ((n = tls_read(t, &f, part, 1 + dice(5000))) > 0)
				deep[2]++;
			deep[3] += tls_write(t, &f, part, dice(5000));
		}
		tls_free(t);
		buf_free(&f.b);

		/* A certificate alone, in memory of just its size */
		k = (int)dice((uint32_t)own_n);
		buf_add(&f.b, own[k].p, own[k].n);
		mangle(&f.b);
		copy = malloc(f.b.n);
		memcpy(copy, f.b.p, f.b.n);
		c = cert_read(copy, f.b.n);
		free(copy);
		if (c != NULL) {
			struct cert *all[3] = { c, trusted[dice((uint32_t)
			    own_n)], c };

			deep[4]++;
			c->for_servers = c->may_sign = true;
			c->strange = false;
			cert_check(all, 3, dice(2) ? "localhost" : "127.0.0.1",
			    1790000000);
			cert_free(c);
		}
		buf_free(&f.b);
	}
	printf("%lu tried, %u connected (%u with 1.3), %u reads, %u writes, %u "
	    "certificates\n", times, deep[0], deep[1], deep[2], deep[3],
	    deep[4]);
	return 0;
}
