/* SPDX-License-Identifier: 0BSD */
#include "qpack.h"

#include <stdlib.h>
#include <string.h>

/* The ones that both sides know from the start */
static const struct { const char *name, *value; } fixed[] = {
	{ ":authority", "" }, { ":path", "/" }, { "age", "0" },
	{ "content-disposition", "" }, { "content-length", "0" },
	{ "cookie", "" }, { "date", "" }, { "etag", "" },
	{ "if-modified-since", "" }, { "if-none-match", "" },
	{ "last-modified", "" }, { "link", "" }, { "location", "" },
	{ "referer", "" }, { "set-cookie", "" }, { ":method", "CONNECT" },
	{ ":method", "DELETE" }, { ":method", "GET" }, { ":method", "HEAD" },
	{ ":method", "OPTIONS" }, { ":method", "POST" }, { ":method", "PUT" },
	{ ":scheme", "http" }, { ":scheme", "https" }, { ":status", "103" },
	{ ":status", "200" }, { ":status", "304" }, { ":status", "404" },
	{ ":status", "503" }, { "accept", "*/*" },
	{ "accept", "application/dns-message" },
	{ "accept-encoding", "gzip, deflate, br" },
	{ "accept-ranges", "bytes" },
	{ "access-control-allow-headers", "cache-control" },
	{ "access-control-allow-headers", "content-type" },
	{ "access-control-allow-origin", "*" },
	{ "cache-control", "max-age=0" },
	{ "cache-control", "max-age=2592000" },
	{ "cache-control", "max-age=604800" }, { "cache-control", "no-cache" },
	{ "cache-control", "no-store" },
	{ "cache-control", "public, max-age=31536000" },
	{ "content-encoding", "br" }, { "content-encoding", "gzip" },
	{ "content-type", "application/dns-message" },
	{ "content-type", "application/javascript" },
	{ "content-type", "application/json" },
	{ "content-type", "application/x-www-form-urlencoded" },
	{ "content-type", "image/gif" }, { "content-type", "image/jpeg" },
	{ "content-type", "image/png" }, { "content-type", "text/css" },
	{ "content-type", "text/html; charset=utf-8" },
	{ "content-type", "text/plain" },
	{ "content-type", "text/plain;charset=utf-8" }, { "range", "bytes=0-" },
	{ "strict-transport-security", "max-age=31536000" },
	{ "strict-transport-security", "max-age=31536000; includesubdomains" },
	{ "strict-transport-security",
	    "max-age=31536000; includesubdomains; preload" },
	{ "vary", "accept-encoding" }, { "vary", "origin" },
	{ "x-content-type-options", "nosniff" },
	{ "x-xss-protection", "1; mode=block" }, { ":status", "100" },
	{ ":status", "204" }, { ":status", "206" }, { ":status", "302" },
	{ ":status", "400" }, { ":status", "403" }, { ":status", "421" },
	{ ":status", "425" }, { ":status", "500" }, { "accept-language", "" },
	{ "access-control-allow-credentials", "FALSE" },
	{ "access-control-allow-credentials", "TRUE" },
	{ "access-control-allow-headers", "*" },
	{ "access-control-allow-methods", "get" },
	{ "access-control-allow-methods", "get, post, options" },
	{ "access-control-allow-methods", "options" },
	{ "access-control-expose-headers", "content-length" },
	{ "access-control-request-headers", "content-type" },
	{ "access-control-request-method", "get" },
	{ "access-control-request-method", "post" }, { "alt-svc", "clear" },
	{ "authorization", "" },
	{ "content-security-policy",
	    "script-src 'none'; object-src 'none'; base-uri 'none'" },
	{ "early-data", "1" }, { "expect-ct", "" }, { "forwarded", "" },
	{ "if-range", "" }, { "origin", "" }, { "purpose", "prefetch" },
	{ "server", "" }, { "timing-allow-origin", "*" },
	{ "upgrade-insecure-requests", "1" }, { "user-agent", "" },
	{ "x-forwarded-for", "" }, { "x-frame-options", "deny" },
	{ "x-frame-options", "sameorigin" },
};

void
qpack_free(struct qpack *k)
{
	pack_free(&k->t);
	free(k->uses);
	memset(k, 0, sizeof(*k));
}

/* The one that was added as the i-th, or NULL if it's forgotten */
static const struct pack_entry *
entry_at(struct qpack *k, uint64_t i)
{
	return i < k->added && k->added - i <= (uint64_t)k->t.n ?
	    pack_at(&k->t, (int)(k->added - i - 1)) : NULL;
}

/* ---- To unpack ---- */

static bool
add(struct qpack *k, const char *name, const char *value, size_t n)
{
	if (strlen(name) + n + 32 > k->t.most)
		return false;
	pack_add(&k->t, name, value);
	k->added++;
	return true;
}

/* None of those may be in there, so they're strings from here on. */
static bool
no_zero(const struct buf *b)
{
	return b->n == 0 || memchr(b->p, 0, b->n) == NULL;
}

ssize_t
qpack_learn(struct qpack *k, const uint8_t *all, size_t n)
{
	const uint8_t *p = all, *end = all + n, *at = all;
	struct buf name = { 0 }, value = { 0 };
	const struct pack_entry *e;
	bool ok = true;

	while (ok && p < end) {
		int c = *p, bits = c & 128 ? 6 : 5;
		size_t i;

		at = p;
		if ((c & 0xc0) == 0x40) {		/* a new name */
			if (!pack_text_read(&p, end, 5, &name) ||
			    !pack_text_read(&p, end, 7, &value))
				break;
			ok = name.n > 0 && no_zero(&name) &&
			    no_zero(&value) && add(k, name.p, value.p,
			    value.n);
		} else if (!pack_number_read(&p, end, bits, &i))
			break;
		else if (c & 128) {
			name.n = 0;
			if (!(c & 64)) {
				e = i < k->added ? entry_at(k, k->added - 1 -
				    i) : NULL;
				if ((ok = e != NULL))
					buf_str(&name, e->name);
			} else if ((ok = i < (size_t)COUNT(fixed)))
				buf_str(&name, fixed[i].name);
			if (!ok)
				break;
			if (!pack_text_read(&p, end, 7, &value))
				break;
			ok = no_zero(&value) && add(k, name.p, value.p,
			    value.n);
		} else if (c & 32) {			/* how much */
			if ((ok = i <= QPACK_MOST))
				pack_limit(&k->t, i);
		} else {				/* once more */
			e = i < k->added ? entry_at(k, k->added - 1 - i) :
			    NULL;
			if ((ok = e != NULL)) {
				name.n = value.n = 0;
				buf_str(&name, e->name);
				buf_str(&value, e->value);
				ok = add(k, name.p, value.p, value.n);
			}
		}
		if (ok)
			at = p;
	}
	buf_free(&name);
	buf_free(&value);
	return ok ? at - all : -1;
}

bool
qpack_read(struct qpack *k, const uint8_t *p, size_t n, pack_field f,
    void *with, bool *used)
{
	const uint8_t *end = p + n;
	struct buf name = { 0 }, value = { 0 };
	uint64_t need, base, i = 0, range = 2 * (QPACK_MOST / 32), most;
	size_t v;
	bool ok = true, before;

	*used = false;
	if (!pack_number_read(&p, end, 8, &v) || v > range)
		return false;
	need = 0;
	if (v != 0) {
		most = k->added + range / 2;
		need = most / range * range + v - 1;
		if (need > most) {
			if (need <= range)
				return false;
			need -= range;
		}
		/* We said that we don't wait for what's still on its way. */
		if (need == 0 || need > k->added)
			return false;
		*used = true;
	}
	before = p < end && (*p & 128) != 0;
	if (!pack_number_read(&p, end, 7, &v) || (before && need <= v))
		return false;
	base = before ? need - v - 1 : need + v;

	while (ok && p < end) {
		const struct pack_entry *e = NULL;
		const char *a = NULL, *b = NULL;
		int c = *p;
		bool is_fixed = false, whole = false;

		name.n = value.n = 0;
		if ((c & 0xe0) == 0x20)			/* all is new */
			ok = pack_text_read(&p, end, 3, &name);
		else {
			whole = (c & 128) || (c & 0xf0) == 0x10;
			is_fixed = c & 128 ? (c & 64) != 0 : (c & 64) &&
			    (c & 16);
			ok = pack_number_read(&p, end, c & 128 ? 6 : c & 64 ?
			    4 : whole ? 4 : 3, &v);
			if (ok && is_fixed) {
				ok = v < (size_t)COUNT(fixed);
				a = ok ? fixed[v].name : NULL;
				b = ok ? fixed[v].value : NULL;
			} else if (ok) {
				if (c & 0xc0) {
					ok = v < base;
					i = base - 1 - v;
				} else
					i = base + v;
				ok = ok && i < need;
				e = ok ? entry_at(k, i) : NULL;
				ok = e != NULL;
				a = ok ? e->name : NULL;
				b = ok ? e->value : NULL;
			}
			if (ok)
				buf_str(&name, a);
		}
		if (ok && whole)
			buf_str(&value, b);
		else
			ok = ok && pack_text_read(&p, end, 7, &value);
		ok = ok && no_zero(&name) && no_zero(&value);
		if (ok) {
			buf_add(&name, "", 0);
			buf_add(&value, "", 0);
			ok = f(with, name.p, name.n, value.p, value.n);
		}
	}
	buf_free(&name);
	buf_free(&value);
	return ok;
}

/* ---- To pack ---- */

void
qpack_limit(struct qpack *k, size_t most, struct buf *say)
{
	k->theirs = most;
	k->t.most = most < QPACK_MOST ? most : QPACK_MOST;
	if (k->t.most > 0)
		pack_number_write(say, 32, 5, k->t.most);
}

/* Is there room for one more, without those that somebody may still need? */
static bool
room(struct qpack *k, size_t need)
{
	uint64_t oldest = k->added - (uint64_t)k->t.n, least = k->known;
	size_t size = k->t.size;
	int i;

	for (i = 0; i < k->uses_n; i++)
		if (k->uses[i].least < least)
			least = k->uses[i].least;
	for (i = k->t.n - 1; size + need > k->t.most; i--) {
		const struct pack_entry *e = pack_at(&k->t, i);

		if (i < 0 || oldest++ >= least)
			return false;
		size -= strlen(e->name) + strlen(e->value) + 32;
	}
	return true;
}

static void
use(struct qpack_section *s, uint64_t i)
{
	if (s->most == 0 || i < s->least)
		s->least = i;
	if (i + 1 > s->most)
		s->most = i + 1;
}

/* Numbers are counted from what's known to have arrived when the section
 * began, and that's what qpack_end() says. */
void
qpack_write(struct qpack *k, struct qpack_section *s, struct buf *b,
    const char *name, const char *value, bool keep, struct buf *say)
{
	size_t n = strlen(name) + strlen(value) + 32;
	int i, same_name = -1, on_way = -1;
	uint64_t own_name = UINT64_MAX;

	for (i = 0; i < COUNT(fixed); i++)
		if (strcmp(fixed[i].name, name) == 0) {
			if (strcmp(fixed[i].value, value) == 0) {
				pack_number_write(b, 0xc0, 6, (size_t)i);
				return;
			}
			if (same_name < 0)
				same_name = i;
		}
	for (i = 0; i < k->t.n; i++) {
		const struct pack_entry *e = pack_at(&k->t, i);
		uint64_t at = k->added - 1 - (uint64_t)i;

		if (strcmp(e->name, name) != 0)
			continue;
		if (strcmp(e->value, value) == 0) {
			if (at < k->known) {
				pack_number_write(b, 0x80, 6, (size_t)(k->known
				    - 1 - at));
				use(s, at);
				return;
			}
			on_way = i;
		}
		if (at < k->known && own_name == UINT64_MAX)
			own_name = at;
	}
	/* This time it's sent in full, and the next time it's there. */
	if (keep && on_way < 0 && n <= k->t.most / 2) {
		/* What this section uses may not go, either. */
		uint64_t known = k->known;

		if (s->most > 0 && s->least < k->known)
			k->known = s->least;
		if (room(k, n)) {
			if (same_name >= 0)
				pack_number_write(say, 0xc0, 6,
				    (size_t)same_name);
			else
				pack_text_write(say, 0x40, 5, name);
			pack_text_write(say, 0, 7, value);
			pack_add(&k->t, name, value);
			k->added++;
		}
		k->known = known;
		if (own_name != UINT64_MAX && entry_at(k, own_name) == NULL)
			own_name = UINT64_MAX;
	}
	/* 0x20: nobody on the way may remember what's secret. */
	if (same_name >= 0)
		pack_number_write(b, keep ? 0x50 : 0x70, 4, (size_t)same_name);
	else if (own_name != UINT64_MAX) {
		pack_number_write(b, keep ? 0x40 : 0x60, 4, (size_t)(k->known -
		    1 - own_name));
		use(s, own_name);
	} else
		pack_text_write(b, keep ? 0x20 : 0x30, 3, name);
	pack_text_write(b, 0, 7, value);
}

void
qpack_end(struct qpack *k, const struct qpack_section *s, uint64_t stream,
    struct buf *first)
{
	if (s->most == 0) {
		buf_add(first, "\0\0", 2);
		return;
	}
	pack_number_write(first, 0, 8, (size_t)(s->most % (2 * (k->theirs /
	    32)) + 1));
	pack_number_write(first, 0, 7, (size_t)(k->known - s->most));
	if (k->uses_n == k->uses_cap) {
		k->uses_cap = k->uses_cap == 0 ? 16 : 2 * k->uses_cap;
		k->uses = xrealloc(k->uses, (size_t)k->uses_cap *
		    sizeof(*k->uses));
	}
	k->uses[k->uses_n].stream = stream;
	k->uses[k->uses_n].least = s->least;
	k->uses[k->uses_n++].most = s->most;
}

ssize_t
qpack_heard(struct qpack *k, const uint8_t *all, size_t n)
{
	const uint8_t *p = all, *end = all + n, *at = all;
	size_t v;
	int i;

	while (p < end) {
		int c = *p;

		if (!pack_number_read(&p, end, c & 128 ? 7 : 6, &v))
			break;
		at = p;
		if (!(c & 0xc0)) {			/* so many more */
			if (v == 0 || v > k->added - k->known)
				return -1;
			k->known += v;
			continue;
		}
		for (i = 0; i < k->uses_n && k->uses[i].stream != v; i++)
			;
		if (i == k->uses_n) {
			if (c & 128)
				return -1;
			continue;
		}
		if ((c & 128) && k->uses[i].most > k->known)
			k->known = k->uses[i].most;
		k->uses[i] = k->uses[--k->uses_n];
	}
	return at - all;
}
