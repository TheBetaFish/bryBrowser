/* SPDX-License-Identifier: 0BSD */
/* From the standard for Content Security Policy, level 3. */
#include "crypto.h"
#include "policy.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct policy {
	struct policy *next;
	char *text;
	bool only_told, meta;
};

struct part { const char *p; size_t n; };

/* Where each thing is said, and where else if it isn't */
static const char *const said_in[DUTY_COUNT][5] = {
	[DUTY_SCRIPT] = { "script-src-elem", "script-src", "default-src" },
	[DUTY_HANDLER] = { "script-src-attr", "script-src", "default-src" },
	[DUTY_EVAL] = { "script-src", "default-src" },
	[DUTY_WASM] = { "script-src", "default-src" },
	[DUTY_STYLE] = { "style-src-elem", "style-src", "default-src" },
	[DUTY_STYLE_ATTR] = { "style-src-attr", "style-src", "default-src" },
	[DUTY_PICTURE] = { "img-src", "default-src" },
	[DUTY_FONT] = { "font-src", "default-src" },
	[DUTY_MEDIA] = { "media-src", "default-src" },
	[DUTY_ASK] = { "connect-src", "default-src" },
	[DUTY_FRAME] = { "frame-src", "child-src", "default-src" },
	[DUTY_WORKER] = { "worker-src", "child-src", "script-src",
	    "default-src" },
	[DUTY_FORM] = { "form-action" },
	[DUTY_BASE] = { "base-uri" },
};

/* The next word, up to a space or the end */
static bool
word_next(struct part *all, struct part *w)
{
	while (all->n > 0 && is_space(*all->p))
		all->p++, all->n--;
	w->p = all->p;
	while (all->n > 0 && !is_space(*all->p))
		all->p++, all->n--;
	w->n = (size_t)(all->p - w->p);
	return w->n > 0;
}

/* The words after this one's name. Only the first of a name counts. */
static bool
rule_find(const struct policy *p, const char *name, struct part *v)
{
	const char *s = p->text;

	while (*s != '\0') {
		struct part all = { s, strcspn(s, ";") }, w;

		s += all.n + (s[all.n] == ';');
		if (word_next(&all, &w) && same_n(w.p, w.n, name)) {
			*v = all;
			return true;
		}
	}
	return false;
}

void
policy_add(struct policy **all, const char *text, size_t n, bool only_told,
    bool meta)
{
	/* A comma is between two, as if there were two headers. */
	while (n > 0) {
		const char *comma = memchr(text, ',', n);
		size_t len = comma != NULL ? (size_t)(comma - text) : n, i;
		struct policy *p = xcalloc(1, sizeof(*p));

		p->text = xstrndup(text, len);
		for (i = 0; i < len; i++)
			if (p->text[i] == '\n' || p->text[i] == '\r')
				p->text[i] = ' ';
		p->only_told = only_told;
		p->meta = meta;
		while (*all != NULL)
			all = &(*all)->next;
		*all = p;
		text += len + (comma != NULL);
		n -= len + (comma != NULL);
	}
}

void
policy_read(struct policy **all, const char *heads)
{
	static const char name[] = "content-security-policy", told[] =
	    "content-security-policy-report-only";

	while (heads != NULL && *heads != '\0') {
		size_t n = strcspn(heads, "\n"), k;

		k = strcspn(heads, ":\n");
		if (heads[k] == ':' && (same_n(heads, k, name) || same_n(heads,
		    k, told)))
			policy_add(all, heads + k + 1, n - k - 1, k ==
			    sizeof(told) - 1, false);
		heads += n + (heads[n] == '\n');
	}
}

void
policy_free(struct policy *all)
{
	struct policy *p;

	while ((p = all) != NULL) {
		all = p->next;
		free(p->text);
		free(p);
	}
}

void
policy_write(const struct policy *all, struct buf *b)
{
	for (; all != NULL; all = all->next)
		buf_printf(b, "content-security-policy%s:%s\n", all->only_told ?
		    "-report-only" : "", all->text);
}

bool
policy_sent(const struct policy *all)
{
	for (; all != NULL; all = all->next)
		if (!all->meta)
			return true;
	return false;
}

bool
policy_lifts(const struct policy *all)
{
	struct part v;

	for (; all != NULL; all = all->next)
		if (!all->only_told && rule_find(all,
		    "upgrade-insecure-requests", &v))
			return true;
	return false;
}

/* ---- Addresses ---- */

/* As url_split(), but ws: and wss: have their usual ports, too. */
static bool
take_apart(const char *url, struct url *u)
{
	if (!url_split(url, u))
		return false;
	if (u->port == 0)
		u->port = same(u->scheme, "wss") || same(u->scheme, "https") ?
		    443 : 80;
	return true;
}

/* A page over http: may have what comes over https: instead. */
static bool
scheme_fits(const char *s, size_t n, const char *scheme)
{
	if (same_n(s, n, scheme))
		return true;
	if (same_n(s, n, "http"))
		return same(scheme, "https") || same(scheme, "ws") ||
		    same(scheme, "wss");
	if (same_n(s, n, "https"))
		return same(scheme, "wss");
	return same_n(s, n, "ws") && (same(scheme, "wss") || same(scheme,
	    "http") || same(scheme, "https"));
}

static bool
is_secure(const char *scheme)
{
	return same(scheme, "https") || same(scheme, "wss");
}

static bool
port_usual(const struct url *u)
{
	return u->port == (is_secure(u->scheme) ? 443 : 80);
}

/* What's %-written in a path is the same as what it stands for. */
static int
letter_of(const char **s, const char *end)
{
	static const char digits[] = "0123456789abcdef";
	const char *p = *s, *a, *b;

	if (*p == '%' && end - p > 2 && p[1] != '\0' && p[2] != '\0' && (a =
	    strchr(digits, lower(p[1]))) != NULL && (b = strchr(digits,
	    lower(p[2]))) != NULL) {
		*s += 3;
		return (int)((a - digits) * 16 + (b - digits));
	}
	(*s)++;
	return (unsigned char)*p;
}

static bool
path_fits(const char *rule, size_t n, const struct url *u)
{
	const char *p = rule, *end = rule + n, *q = u->path, *stop = u->path +
	    u->path_len;
	bool all_in = n > 0 && end[-1] == '/';

	if (n == 0 || (n == 1 && *rule == '/'))
		return true;
	q = u->path_len > 0 ? memchr(u->path, '?', u->path_len) : NULL;
	if (q != NULL)
		stop = q;
	q = u->path;
	while (p < end && q < stop)
		if (letter_of(&p, end) != letter_of(&q, stop))
			return false;
	return p == end && (all_in || q == stop);
}

/* Does a rule like *.site.test:8080/this/ mean that address? */
static bool
place_fits(struct part r, const struct url *u, const char *self)
{
	const char *s = r.p, *end = r.p + r.n, *host, *port = NULL, *path;
	const char *p;
	size_t n, k;
	struct url own;

	host = s;
	for (p = s; p + 2 < end; p++)
		if (p[0] == ':' && p[1] == '/' && p[2] == '/') {
			if (!scheme_fits(s, (size_t)(p - s), u->scheme))
				return false;
			host = p + 3;
			break;
		}
	if (host == s && (!take_apart(self, &own) || !scheme_fits(own.scheme,
	    strlen(own.scheme), u->scheme)))
		return false;
	for (path = host; path < end && *path != '/'; path++)
		;
	for (p = host; p < path; p++)
		if (*p == ':' && (*host != '[' || p[-1] == ']'))
			port = p;
	n = (size_t)((port != NULL ? port : path) - host);
	if (*host == '[' && n > 1)		/* struct url has no [] */
		host++, n -= 2;
	k = strlen(u->host);
	if (n == 1 && *host == '*')
		;
	else if (n > 1 && host[0] == '*' && host[1] == '.') {
		if (k <= n - 1 || !same_n(host + 1, n - 1, u->host + k - (n -
		    1)))
			return false;
	} else if (!same_n(host, n, u->host))
		return false;
	if (port == NULL) {
		if (!port_usual(u))
			return false;
	} else if (path - port != 2 || port[1] != '*') {
		int want = atoi(port + 1);

		if (want != u->port && !(want == 80 && u->port == 443 &&
		    is_secure(u->scheme)))
			return false;
	}
	return path_fits(path, (size_t)(end - path), u);
}

/* Is this word of a rule about that address? */
static bool
source_fits(struct part r, const char *url, const char *self)
{
	char scheme[32];
	size_t n = strcspn(url, ":");
	struct url u, own;
	bool usual;

	snprintf(scheme, sizeof(scheme), "%.*s", (int)(n < 31 ? n : 31), url);
	usual = same(scheme, "http") || same(scheme, "https") || same(scheme,
	    "ws") || same(scheme, "wss");
	if (r.n > 1 && r.p[r.n - 1] == ':')
		return scheme_fits(r.p, r.n - 1, scheme);
	if (r.n == 1 && *r.p == '*')
		return usual || (take_apart(self, &own) && same(own.scheme,
		    scheme));
	if (same_n(r.p, r.n, "'self'")) {
		if (url_same_origin(self, url) || (starts(self, "file:") &&
		    starts(url, "file:")))
			return true;
		/* Or the same host, but safer */
		if (!usual || !take_apart(url, &u) || !take_apart(self, &own) ||
		    !same(u.host, own.host) || !scheme_fits(own.scheme,
		    strlen(own.scheme), u.scheme))
			return false;
		return u.port == own.port || (port_usual(&u) &&
		    port_usual(&own));
	}
	if (*r.p == '\'' || !usual || !take_apart(url, &u))
		return false;
	return place_fits(r, &u, self);
}

/* ---- What's written in the page ---- */

static bool
is_hash(struct part r, int *size, struct part *code)
{
	static const struct { const char *name; int size; } kinds[] = {
	    { "'sha256-", 32 }, { "'sha384-", 48 }, { "'sha512-", 64 } };
	int i;

	for (i = 0; i < COUNT(kinds); i++)
		if (r.n > 9 && same_n(r.p, 8, kinds[i].name) && r.p[r.n - 1] ==
		    '\'') {
			*size = kinds[i].size;
			*code = (struct part){ r.p + 8, r.n - 9 };
			return true;
		}
	return false;
}

/* Is that code, in base64, what this text comes to? */
static bool
hash_fits(struct part code, int size, const char *text, size_t n)
{
	static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmn"
	    "opqrstuvwxyz0123456789+/";
	uint8_t h[64];
	size_t i, at = 0;

	hash_of(size, text, n, h);
	while (code.n > 0 && code.p[code.n - 1] == '=')
		code.n--;
	if (code.n != ((size_t)size * 8 + 5) / 6)
		return false;
	for (i = 0; i < code.n; i++, at += 6) {
		unsigned two = (unsigned)h[at / 8] << 8 | (at / 8 + 1 <
		    (size_t)size ? h[at / 8 + 1] : 0);
		char want = digits[two >> (10 - at % 8) & 63], c = code.p[i];

		if (c != want && !(c == '-' && want == '+') && !(c == '_' &&
		    want == '/'))
			return false;
	}
	return true;
}

static bool
has_word(struct part all, const char *word)
{
	struct part w;

	while (word_next(&all, &w))
		if (same_n(w.p, w.n, word))
			return true;
	return false;
}

static bool
nonce_fits(struct part all, const char *nonce)
{
	size_t n = nonce != NULL ? strlen(nonce) : 0;
	struct part w;

	while (n > 0 && word_next(&all, &w))
		if (w.n == n + 8 && same_n(w.p, 7, "'nonce-") && w.p[w.n - 1] ==
		    '\'' && memcmp(w.p + 7, nonce, n) == 0)
			return true;
	return false;
}

static bool
inline_fits(struct part all, const struct deed *w)
{
	bool exact = false, any = has_word(all, "'unsafe-inline'"), attr =
	    w->what == DUTY_HANDLER || w->what == DUTY_STYLE_ATTR;
	struct part rest = all, one, code;
	int size;

	if (!attr && nonce_fits(all, w->nonce))
		return true;
	while (word_next(&rest, &one)) {
		bool hash = is_hash(one, &size, &code);

		/* Who names what's fine doesn't mean all. */
		exact = exact || hash || (one.n > 8 && same_n(one.p, 7,
		    "'nonce-")) || (w->what <= DUTY_HANDLER && same_n(one.p,
		    one.n, "'strict-dynamic'"));
		if (hash && w->text != NULL && (!attr || has_word(all,
		    "'unsafe-hashes'")) && hash_fits(code, size, w->text,
		    w->n))
			return true;
	}
	return any && !exact;
}

static bool
rule_fits(struct part all, const struct deed *w, const char *self)
{
	struct part one;

	if (w->what == DUTY_EVAL)
		return has_word(all, "'unsafe-eval'");
	if (w->what == DUTY_WASM)
		return has_word(all, "'unsafe-eval'") || has_word(all,
		    "'wasm-unsafe-eval'");
	if (w->url == NULL)
		return inline_fits(all, w);
	if ((w->what == DUTY_SCRIPT || w->what == DUTY_STYLE) && nonce_fits(all,
	    w->nonce))
		return true;
	/* Scripts that are trusted can bring others, and only they can. */
	if ((w->what == DUTY_SCRIPT || w->what == DUTY_WORKER) && has_word(all,
	    "'strict-dynamic'"))
		return w->brought;
	while (word_next(&all, &one))
		if (source_fits(one, w->url, self))
			return true;
	return false;
}

bool
policy_lets(const struct policy *all, const char *self, const struct deed *w,
    void (*no)(void *with, const struct refusal *r), void *with)
{
	bool fine = true;

	for (; all != NULL; all = all->next) {
		struct part v;
		int i;

		for (i = 0; said_in[w->what][i] != NULL; i++)
			if (rule_find(all, said_in[w->what][i], &v))
				break;
		if (said_in[w->what][i] == NULL || rule_fits(v, w, self))
			continue;
		if (no != NULL) {
			struct refusal r = { .rule = said_in[w->what][0],
			    .blocked = w->what == DUTY_EVAL ? "eval" :
			    w->what == DUTY_WASM ? "wasm-eval" : w->url ==
			    NULL ? "inline" : w->url, .policy = all->text,
			    .only_told = all->only_told, .sample = has_word(v,
			    "'report-sample'") };

			no(with, &r);
		}
		fine = fine && all->only_told;
	}
	return fine;
}
