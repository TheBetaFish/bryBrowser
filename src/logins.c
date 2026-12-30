/* SPDX-License-Identifier: 0BSD */
#include "logins.h"
#include "crypto.h"
#include "keeper.h"
#include "recall.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
	MAGIC = 0x6272796c,
	ROUNDS = 600000,	/* so that guessing takes long */
	MOST = 5000, TEXT_MOST = 2000,
};

struct login *logins;
int nlogins;
unsigned logins_turn;

static struct {
	bool on, open;
	uint8_t salt[16], key[32];
	int rounds;
	char *sealed;			/* the file, while it's shut */
	size_t n;
} guard;

static void
secret_free(char *s)
{
	wipe(s, strlen(s));
	free(s);
}

static void
empty(void)
{
	while (nlogins > 0) {
		struct login *l = &logins[--nlogins];

		free(l->origin);
		free(l->name);
		secret_free(l->word);
	}
	free(logins);
	logins = NULL;
}

static int
order(const struct login *l, const char *origin, const char *name)
{
	int c = strcmp(l->origin, origin);

	return c != 0 ? c : strcmp(l->name, name);
}

static void
put(const char *origin, const char *name, const char *word, int64_t used)
{
	struct login *all;
	int i;

	if (nlogins % 64 == 0) {
		/* No copy with passwords stays behind. */
		all = xmalloc(sizeof(*all) * (size_t)(nlogins + 64));
		if (nlogins > 0)
			memcpy(all, logins, sizeof(*all) * (size_t)nlogins);
		free(logins);
		logins = all;
	}
	for (i = nlogins; i > 0 && order(&logins[i - 1], origin, name) > 0; i--)
		logins[i] = logins[i - 1];
	logins[i] = (struct login){ xstrdup(origin), xstrdup(name), xstrdup(
	    word), used };
	nlogins++;
}

static bool
list_read(const void *p, size_t n)
{
	struct reader r = { p, (const uint8_t *)p + n, false };

	while (r.p < r.end && nlogins < MOST) {
		const char *origin = get_line(&r), *name = get_line(&r),
		    *word = get_line(&r);
		int64_t used = get_int(&r);

		if (r.bad)
			return false;
		put(origin, name, word, used);
	}
	return true;
}

static bool
write_all(void)
{
	struct buf b = { 0 }, all = { 0 };
	uint8_t nonce[12];
	size_t need = TAG + 1;
	struct aead a;
	int i, e;
	bool ok;

	logins_turn++;
	if (settings.private || (guard.on && !guard.open)) {
		errno = EACCES;
		return false;
	}
	/* All at once, so that nothing is left behind when it grows */
	for (i = 0; i < nlogins; i++)
		need += strlen(logins[i].origin) + strlen(logins[i].name) +
		    strlen(logins[i].word) + 100;
	b.p = xcalloc(need, 1);
	b.room = need;
	for (i = 0; i < nlogins; i++) {
		put_text(&b, logins[i].origin);
		put_text(&b, logins[i].name);
		put_text(&b, logins[i].word);
		put_int(&b, logins[i].used);
	}
	put_int(&all, MAGIC);
	put_int(&all, guard.on);
	if (guard.on) {
		random_bytes(nonce, sizeof(nonce));
		put_bytes(&all, guard.salt, sizeof(guard.salt));
		put_int(&all, guard.rounds);
		put_bytes(&all, nonce, sizeof(nonce));
		aead_start(&a, CHACHA20_POLY1305, guard.key);
		aead_seal(&a, nonce, "bryBrowser", 10, (uint8_t *)b.p, b.n,
		    (uint8_t *)b.p);
		wipe(&a, sizeof(a));
		b.n += TAG;
	}
	put_bytes(&all, b.p, b.n);
	ok = keeper_write("passwords", all.p, all.n);
	e = errno;
	wipe(b.p, b.n);
	wipe(all.p, all.n);
	buf_free(&b);
	buf_free(&all);
	errno = e;
	return ok;
}

void
logins_load(void)
{
	size_t n, len;
	char *all = keeper_read("passwords", &n);
	const char *p;
	struct reader r;

	if (all == NULL)
		return;
	r = (struct reader){ (uint8_t *)all, (uint8_t *)all + n, false };
	if (get_int(&r) == MAGIC) {
		guard.on = get_int(&r) != 0;
		if (guard.on) {
			guard.sealed = all;
			guard.n = n;
			return;
		}
		p = get_bytes(&r, &len);
		if (!r.bad)
			list_read(p, len);
	}
	wipe(all, n);
	free(all);
}

bool
logins_guarded(void)
{
	return guard.on;
}

bool
logins_shut(void)
{
	return guard.on && !guard.open;
}

bool
logins_open(const char *master)
{
	struct reader r = { (uint8_t *)guard.sealed, (uint8_t *)guard.sealed +
	    guard.n, false };
	const char *salt, *nonce, *data;
	size_t salt_n, nonce_n, n;
	uint8_t *plain;
	struct aead a;
	int rounds;
	bool ok;

	if (!guard.on || guard.open)
		return true;
	get_int(&r);
	get_int(&r);
	salt = get_bytes(&r, &salt_n);
	rounds = get_num(&r, 1, 20000000);
	nonce = get_bytes(&r, &nonce_n);
	data = get_bytes(&r, &n);
	if (r.bad || salt_n != sizeof(guard.salt) || nonce_n != 12 || n < TAG)
		return false;
	memcpy(guard.salt, salt, salt_n);
	guard.rounds = rounds;
	key_from_word(master, guard.salt, 16, rounds, guard.key);
	aead_start(&a, CHACHA20_POLY1305, guard.key);
	plain = xmalloc(n);
	ok = aead_open(&a, (const uint8_t *)nonce, "bryBrowser", 10,
	    (const uint8_t *)data, n, plain) && list_read(plain, n - TAG);
	wipe(&a, sizeof(a));
	wipe(plain, n);
	free(plain);
	if (!ok) {
		wipe(guard.key, sizeof(guard.key));
		empty();
		return false;
	}
	guard.open = true;
	logins_turn++;
	free(guard.sealed);
	guard.sealed = NULL;
	return true;
}

/* Only the file still has them. */
void
logins_close(void)
{
	if (!guard.on || !guard.open || !write_all())
		return;
	empty();
	wipe(guard.key, sizeof(guard.key));
	guard.on = guard.open = false;
	logins_load();
}

bool
logins_guard(const char *master)
{
	if (logins_shut()) {
		errno = EACCES;
		return false;
	}
	wipe(guard.key, sizeof(guard.key));
	guard.on = guard.open = master != NULL;
	if (master != NULL) {
		random_bytes(guard.salt, sizeof(guard.salt));
		guard.rounds = ROUNDS;
		key_from_word(master, guard.salt, 16, ROUNDS, guard.key);
	}
	return write_all();
}

int
login_find(const char *origin, const char *name)
{
	int i;

	for (i = 0; i < nlogins; i++)
		if (order(&logins[i], origin, name) == 0)
			return i;
	return -1;
}

int
login_next(const char *origin, const bool *not)
{
	int i, best = -1;

	for (i = 0; i < nlogins; i++)
		if (strcmp(logins[i].origin, origin) == 0 && (not == NULL ||
		    !not[i]) && (best < 0 || logins[i].used >
		    logins[best].used))
			best = i;
	return best;
}

bool
login_keep(const char *origin, const char *name, const char *word)
{
	int i = login_find(origin, name);

	if (logins_shut()) {
		errno = EACCES;
		return false;
	}
	if (strlen(name) > TEXT_MOST || strlen(word) > TEXT_MOST || (i < 0 &&
	    nlogins == MOST)) {
		errno = EFBIG;
		return false;
	}
	if (i < 0)
		put(origin, name, word, (int64_t)time(NULL));
	else {
		secret_free(logins[i].word);
		logins[i].word = xstrdup(word);
		logins[i].used = (int64_t)time(NULL);
	}
	return write_all();
}

void
login_used(int i)
{
	logins[i].used = (int64_t)time(NULL);
	write_all();
}

bool
login_drop(int i)
{
	struct login *l = &logins[i];

	free(l->origin);
	free(l->name);
	secret_free(l->word);
	memmove(l, l + 1, sizeof(*l) * (size_t)(--nlogins - i));
	return write_all();
}

bool
logins_forget(void)
{
	empty();
	logins_turn++;
	if (guard.sealed != NULL)
		free(guard.sealed);
	wipe(&guard, sizeof(guard));
	keeper_remove("passwords");
	return true;
}

char *
login_origin(const char *url)
{
	struct url u;

	if (!url_split(url, &u) || u.host[0] == '\0')
		return NULL;
	/* What comes from this computer goes over no network. */
	if (strcmp(u.scheme, "https") != 0 && (strcmp(u.scheme, "http") != 0 ||
	    (strcmp(u.host, "localhost") != 0 && strcmp(u.host, "127.0.0.1") !=
	    0 && strcmp(u.host, "::1") != 0)))
		return NULL;
	return url_origin(url);
}
