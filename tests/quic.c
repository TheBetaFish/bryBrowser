/* SPDX-License-Identifier: 0BSD */
/* QUIC and the headers of HTTP/3, with the examples of RFC 9001 and 9204 */
#include "../src/quic.c"

#include "qpack.h"

static int count, bad;

static void
ok(bool good, const char *what)
{
	printf("%sok %d - %s\n", good ? "" : "not ", ++count, what);
	bad += !good;
}

static size_t
hex(const char *s, uint8_t *to)
{
	size_t n = 0;

	for (; *s != '\0'; s++) {
		unsigned v;

		if (*s == ' ')
			continue;
		sscanf(s++, "%2x", &v);
		to[n++] = (uint8_t)v;
	}
	return n;
}

static struct quic *
example(void)
{
	struct quic *q = quic_new(1000, 1000, 1);

	hex("8394c8f03e515708", q->first_id);
	memcpy(q->ids[0].p, q->first_id, 8);
	first_keys(q, q->first_id, 8);
	return q;
}

static void
packets(void)
{
	struct quic *q = example();
	struct space *s = &q->space[0];
	struct keys k;
	struct aead hide;
	uint8_t p[256], want[QUIC_GIVE], mask[5], nonce[12];
	size_t n;

	hex("1f369613dd76d5467730efcbe3b1a22d", want);
	ok(s->out.aead.kind == AES_128_GCM && memcmp(s->out.aead.key[0], want,
	    16) == 0, "the client's first key");
	hex("fa044b2f42a3fd3b46fb255c", want);
	ok(memcmp(s->out.iv, want, 12) == 0, "and where its nonces start");
	hex("d1b1c98dd7689fb8ec11d242b123dc9b", p);
	hex("437b9aec36", want);
	aead_mask(&s->hide_out, p, mask);
	ok(memcmp(mask, want, 5) == 0, "what hides a number, with AES");

	n = hex("cf000000010008f067a5502a4262b5004075c0d95a482cd0991cd25b0aac40"
	    "6a5816b6394100f37a1c69797554780bb38cc5a99f5ede4cf73c3ec2493a1839"
	    "b3dbcba3f6ea46c5b7684df3548e7ddeb9c3bf9c73cc3f3bded74b562bfb19fb"
	    "84022f8ef4cdd93795d77d06edbb7aaf2f58891850abbdca3d20398c276456cb"
	    "c42158407dd074ee", p);
	quic_say(q, 0, (const uint8_t *)"hello", 5);
	quic_give(q, want, 2);
	quic_take(q, p, n, 3);
	n = quic_hear(q, 0, p, sizeof(p));
	hex("020000560303eefce7f7b37ba1d1632e96677825ddf739", want);
	ok(!quic_over(q) && n == 90 && memcmp(p, want, 23) == 0 &&
	    s->first == NULL, "a server's first packet");
	hex("f067a5502a4262b5", want);
	ok(q->ids[0].n == 8 && memcmp(q->ids[0].p, want, 8) == 0,
	    "which gives it its name");
	quic_free(q);

	q = example();
	n = hex("ff000000010008f067a5502a4262b5746f6b656e04a265ba2eff4d829058fb"
	    "3f0f2496ba", p);
	p[20] ^= 1;
	quic_take(q, p, n, 1);
	ok(!q->retried, "a changed retry is ignored");
	p[20] ^= 1;
	quic_take(q, p, n, 1);
	ok(q->retried && q->token.n == 5 && memcmp(q->token.p, "token", 5) == 0
	    && q->ids[0].n == 8 && memcmp(q->ids[0].p, want, 8) == 0,
	    "a right one isn't");
	quic_free(q);

	hex("9ac312a7f877468ebe69422748ad00a15443f18203a07d6060f688f30f21632b",
	    k.secret);
	keys_from(&k, CHACHA20_POLY1305, SHA256);
	hide_from(&hide, &k, CHACHA20_POLY1305, SHA256);
	hex("5e5cd55c41f69080575d7999c25a5bfb", p);
	hex("aefefe7d03", want);
	aead_mask(&hide, p, mask);
	ok(memcmp(mask, want, 5) == 0, "what hides a number, with ChaCha20");
	nonce_of(&k, 654360564, nonce);
	hex("4200bff4", p);
	p[4] = 1;
	aead_seal(&k.aead, nonce, p, 4, p + 4, 1, p + 4);
	for (int i = 0; i < 4; i++)
		p[i] ^= mask[i] & (i == 0 ? 0x1f : 0xff);
	hex("4cfe4189655e5cd55c41f69080575d7999c25a5bfb", want);
	ok(memcmp(p, want, 21) == 0, "a packet of one byte");
	ok(number_whole(0xa82f30eb, 0x9b32, 16) == 0xa82f9b32,
	    "a number from its end");
}

/* ---- Headers ---- */

static bool
list(void *with, const char *name, size_t name_n, const char *value, size_t n)
{
	buf_printf(with, "%.*s=%.*s;", (int)name_n, name, (int)n, value);
	return true;
}

static bool
reads(struct qpack *k, const char *what, const char *want)
{
	struct buf b = { 0 };
	uint8_t p[256];
	bool used, r = qpack_read(k, p, hex(what, p), list, &b, &used);

	buf_add(&b, "", 0);
	r = r && strcmp(b.p, want) == 0;
	buf_free(&b);
	return r;
}

static bool
learns(struct qpack *k, const char *what)
{
	uint8_t p[256];
	size_t n = hex(what, p);

	return qpack_learn(k, p, n) == (ssize_t)n;
}

static void
headers(void)
{
	struct qpack k = { 0 }, us = { 0 };
	struct buf say = { 0 }, b = { 0 }, first = { 0 }, got = { 0 };
	struct qpack_section s = { 0 };
	bool used;

	/* Appendix B of RFC 9204 */
	ok(reads(&k, "0000510b2f696e6465782e68746d6c", ":path=/index.html;"),
	    "a header with a known name");
	ok(learns(&k, "3fbd01c00f7777772e6578616d706c652e636f6dc10c2f73616d706c"
	    "652f70617468") && k.added == 2 && k.t.size == 106,
	    "two to remember");
	ok(reads(&k, "03811011", ":authority=www.example.com;"
	    ":path=/sample/path;"), "and they're used");
	ok(learns(&k, "4a637573746f6d2d6b65790c637573746f6d2d76616c7565") &&
	    k.added == 3 && k.t.size == 160, "one with a new name");
	ok(learns(&k, "02") && k.added == 4 && k.t.size == 217, "once more");
	ok(reads(&k, "050080c181", ":authority=www.example.com;:path=/;"
	    "custom-key=custom-value;"), "counted from the newest");
	ok(learns(&k, "810d637573746f6d2d76616c756532") && k.added == 5 &&
	    k.t.size == 215, "the oldest makes room");
	ok(!reads(&k, "0700", ""), "more than there is isn't waited for");

	qpack_limit(&us, 4096, &say);
	qpack_write(&us, &s, &b, "x-this", "that", true, &say);
	qpack_end(&us, &s, 0, &first);
	ok(us.added == 1 && s.most == 0, "ours isn't used at once");
	ok(qpack_heard(&us, (const uint8_t *)"\1", 1) == 1 && us.known == 1,
	    "until it's known to have arrived");
	b.n = first.n = 0;
	qpack_write(&us, &s, &b, "x-this", "that", true, &say);
	qpack_end(&us, &s, 4, &first);
	ok(b.n == 1 && us.uses_n == 1, "and then it's one byte");
	qpack_free(&k);
	ok(qpack_learn(&k, (const uint8_t *)say.p, say.n) == (ssize_t)say.n,
	    "what we say can be read");
	buf_add(&first, b.p, b.n);
	ok(qpack_read(&k, (const uint8_t *)first.p, first.n, list, &got, &used)
	    && used && strncmp(got.p, "x-this=that;", 12) == 0, "both ways");
	qpack_free(&k);
	qpack_free(&us);
	buf_free(&say);
	buf_free(&b);
	buf_free(&first);
	buf_free(&got);
}

int
main(void)
{
	packets();
	headers();
	printf("1..%d\n", count);
	return bad > 0;
}
