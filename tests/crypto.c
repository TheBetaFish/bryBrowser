/* SPDX-License-Identifier: 0BSD */
/* Tries the cryptography. Without a file, it's what the standards have for
 * examples; with one, lines of "kind result number values...", the way
 * tests/wycheproof.py makes them. */
#include "../src/crypto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct bytes { uint8_t *p; size_t n; };

static int tried, bad;

static struct bytes
hex(const char *s)
{
	struct bytes b = { malloc(strlen(s) / 2 + 1), 0 };
	unsigned v;

	if (strcmp(s, "-") != 0)
		for (; sscanf(s, "%2x", &v) == 1; s += 2)
			b.p[b.n++] = (uint8_t)v;
	return b;
}

static void
result(bool ok, const char *what)
{
	tried++;
	if (!ok) {
		bad++;
		printf("bad: %.60s\n", what);
	}
}

static void
same(const uint8_t *got, size_t n, const char *want, const char *what)
{
	struct bytes w = hex(want);

	result(w.n == n && memcmp(w.p, got, n) == 0, what);
	free(w.p);
}

static void
examples(void)
{
	uint8_t out[80], key[32] = { 0 }, nonce[12] = { 0 }, text[16] = { 0 };
	struct aead a;
	int i;

	hash_of(SHA256, "abc", 3, out);
	same(out, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff6"
	    "1f20015ad", "SHA-256");
	hash_of(SHA384, "abc", 3, out);
	same(out, 48, "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605"
	    "a43ff5bed8086072ba1e7cc2358baeca134c825a7", "SHA-384");
	hash_of(SHA512, "abc", 3, out);
	same(out, 64, "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee"
	    "64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94f"
	    "a54ca49f", "SHA-512");
	aead_start(&a, AES_128_GCM, key);
	aead_seal(&a, nonce, NULL, 0, text, 16, out);
	same(out, 32, "0388dace60b6a392f328c2b971b2fe78ab6e47d42cec13bdf53a67b"
	    "21257bddf", "AES-128-GCM");
	result(aead_open(&a, nonce, NULL, 0, out, 32, text), "opening it");
	out[3] ^= 1;
	result(!aead_open(&a, nonce, NULL, 0, out, 32, text), "a changed one");
	for (i = 0; i < 3; i++) {
		static const enum group g[3] = { X25519, P256, P384 };
		struct exchange x, y;
		uint8_t s[48], t[48];
		size_t n;

		exchange_start(&x, g[i]);
		exchange_start(&y, g[i]);
		n = exchange_end(&x, y.open, y.open_n, s);
		result(n > 0 && exchange_end(&y, x.open, x.open_n, t) == n &&
		    memcmp(s, t, n) == 0, "agreeing on a secret");
	}
}

static void
line(char *l)
{
	char *w[12] = { 0 }, *p, name[80];
	struct bytes v[12] = { 0 };
	bool want, ok = false, open;
	uint8_t out[8192];
	int n = 0, i;

	for (p = strtok(l, " \n"); p != NULL && n < 12; p = strtok(NULL, " \n"))
		w[n++] = p;
	if (n < 6)
		return;
	for (i = 3; i < n; i++)
		v[i] = hex(w[i]);
	want = w[1][0] != 'i';
	open = w[1][0] == 'a';		/* both are all right */
	snprintf(name, sizeof(name), "%s %s %s", w[0], w[1], w[2]);
	switch (w[0][0]) {
	case 'X':
	case 'D': {
		struct exchange e = { .group = w[0][0] == 'X' ? X25519 :
		    w[0][1] == '2' ? P256 : P384 };
		size_t size = e.group == P384 ? 48 : 32, k, z = 0;

		while (v[3].n - z > size)
			z++;
		k = v[3].n - z;
		memcpy(e.secret + size - k, v[3].p + z, k);
		k = exchange_end(&e, v[4].p, v[4].n, out);
		ok = k > 0 && k == v[5].n && memcmp(out, v[5].p, k) == 0;
		open = open && k == 0;
		break;
	}
	case 'A': {
		size_t m = v[7].n + v[8].n;
		uint8_t *box = malloc(m + 1), *back = malloc(m + 1);
		struct aead a;

		memcpy(box, v[7].p, v[7].n);
		memcpy(box + v[7].n, v[8].p, v[8].n);
		aead_start(&a, (enum cipher)(w[0][1] - '0'), v[3].p);
		ok = aead_open(&a, v[4].p, v[5].p, v[5].n, box, m, back) &&
		    memcmp(back, v[6].p, v[6].n) == 0;
		if (ok) {
			aead_seal(&a, v[4].p, v[5].p, v[5].n, v[6].p, v[6].n,
			    back);
			ok = memcmp(back, box, m) == 0;
		}
		free(box);
		free(back);
		break;
	}
	case 'E':
	case 'R': {
		struct public_key k = { w[0][0] == 'R' ? KEY_RSA : w[0][1] ==
		    '2' ? KEY_P256 : KEY_P384, v[4].p, v[5].p, v[4].n,
		    v[5].n };
		int hash = atoi(w[3]);

		hash_of(hash, v[6].p, v[6].n, out);
		ok = signature_fits(&k, w[0][0] == 'E' ? SIG_ECDSA : w[0][1] ==
		    '1' ? SIG_PSS : SIG_PKCS1, hash, out, v[7].p, v[7].n);
		break;
	}
	case 'K': {
		uint8_t key[HASH_MOST];

		hkdf_extract(SHA256, v[4].p, v[4].n, v[3].p, v[3].n, key);
		hkdf_expand(SHA256, key, v[5].p, v[5].n, out, v[6].n);
		ok = memcmp(out, v[6].p, v[6].n) == 0;
		break;
	}
	case 'H': {
		struct hmac h;

		hmac_start(&h, SHA384, v[3].p, v[3].n);
		hmac_add(&h, v[4].p, v[4].n);
		hmac_end(&h, out);
		ok = memcmp(out, v[5].p, v[5].n) == 0;
		break;
	}
	}
	result(ok == want || open, name);
	for (i = 3; i < n; i++)
		free(v[i].p);
}

int
main(int argc, char **argv)
{
	static char l[1 << 20];
	FILE *f;

	examples();
	if (argc > 1) {
		f = fopen(argv[1], "r");
		if (f == NULL) {
			perror(argv[1]);
			return 1;
		}
		while (fgets(l, sizeof(l), f) != NULL)
			line(l);
		fclose(f);
	}
	printf("%d tried, %d bad\n", tried, bad);
	return bad > 0;
}
