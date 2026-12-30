/* SPDX-License-Identifier: 0BSD */
#include "wire.h"
#include "cookies.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { MOST = 3000, SITE_MOST = 180, AGE_MOST = 34560000, YOUNG = 120 };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned turn;

struct cookie {
	struct cookie *next;
	char *name, *value, *domain, *path;
	char *within;		/* the site around it, or "" */
	bool exact;		/* only for this very host */
	bool secure;
	bool hidden;		/* from scripts */
	/* When another site leads here: always, for links, never. Unsaid is
	 * like for links, but at first it's always, as signing in needs it. */
	enum { SAME_UNSAID, SAME_NONE, SAME_LAX, SAME_STRICT } same;
	time_t until;		/* 0 is until the browser ends */
	time_t since;
};

static struct cookie *cookies;

static bool
domain_fits(const char *host, const char *domain)
{
	size_t h = strlen(host), d = strlen(domain);

	return h == d ? strcmp(host, domain) == 0 : h > d &&
	    strcmp(host + h - d, domain) == 0 && host[h - d - 1] == '.' &&
	    !is_digit(host[h - 1]);
}

static bool
path_fits(const char *path, size_t len, const char *want)
{
	size_t n = strlen(want);

	return len >= n && strncmp(path, want, n) == 0 && (len == n ||
	    want[n - 1] == '/' || path[n] == '/' || path[n] == '?');
}

/* "Wed, 21 Oct 2026 07:28:00 GMT", and the older ways to write it */
time_t
date_read(const char *s)
{
	static const char months[] = "janfebmaraprmayjunjulaugsepoctnovdec";
	int day = 0, month = -1, year = -1, h = 0, m = 0, sec = 0, n, k, i;
	int64_t days;

	while (*s != '\0') {
		if (is_digit(*s)) {
			n = 0;
			for (k = 0; is_digit(s[k]) && k < 5; k++)
				n = n * 10 + s[k] - '0';
			if (s[k] == ':') {
				if (sscanf(s, "%2d:%2d:%2d", &h, &m,
				    &sec) != 3)
					return 0;
				s += strspn(s, "0123456789:");
				continue;
			}
			if (day == 0 && k <= 2)
				day = n;
			else if (year < 0)
				year = n < 70 ? n + 2000 : n < 100 ? n + 1900 :
				    n;
			s += k;
		} else if (is_alpha(*s)) {
			for (k = 0; is_alpha(s[k]); k++)
				;
			for (i = 0; k >= 3 && i < 12; i++)
				if (same_n(s, 3, (char[]){ months[3 * i],
				    months[3 * i + 1], months[3 * i + 2],
				    '\0' }))
					month = i;
			s += k;
		} else
			s++;
	}
	if (day < 1 || day > 31 || month < 0 || year < 1970 || year > 9999)
		return 0;
	/* Days since 1970; a year begins in March here. */
	n = month < 2 ? year - 1 : year;
	k = month < 2 ? month + 10 : month - 2;
	days = 365ll * n + n / 4 - n / 100 + n / 400 + (153 * k + 2) / 5 + day -
	    1 - 719468;
	return (time_t)(days * 86400 + h * 3600 + m * 60 + sec);
}

/* Domains that many share: a site may not set a cookie for all of them. It's a
 * guess that covers names like co.uk; github.io and its like are listed. */
static bool
is_public(const char *domain)
{
	static const char *const shared[] = { "github.io", "gitlab.io",
	    "pages.dev", "workers.dev", "netlify.app", "vercel.app",
	    "herokuapp.com", "web.app", "firebaseapp.com", "blogspot.com",
	    "neocities.org", "codeberg.page", "fly.dev", "onrender.com",
	    "azurewebsites.net", "cloudfront.net", "s3.amazonaws.com" };
	const char *dot = strchr(domain, '.');
	int i;

	if (dot == NULL)
		return true;
	for (i = 0; i < COUNT(shared); i++)
		if (strcmp(domain, shared[i]) == 0)
			return true;
	return strchr(dot + 1, '.') == NULL && strlen(dot + 1) == 2 &&
	    dot - domain <= 3;
}

static void
cookie_free(struct cookie *c)
{
	free(c->name);
	free(c->value);
	free(c->domain);
	free(c->path);
	free(c->within);
	free(c);
}

/* Too many: the oldest have to go. */
static void
trim(const struct cookie *new)
{
	int all = 0, here = 0;
	struct cookie **at, *c;

	for (c = cookies; c != NULL; c = c->next) {
		all++;
		here += strcmp(c->domain, new->domain) == 0;
	}
	/* They are in front. */
	for (at = &cookies; (c = *at) != NULL && (all > MOST || here >
	    SITE_MOST);) {
		bool same = strcmp(c->domain, new->domain) == 0;

		if (c != new && (all > MOST || same)) {
			all--;
			here -= same;
			*at = c->next;
			cookie_free(c);
		} else
			at = &c->next;
	}
}

/* Things that would mean something else in a header or in the file */
static bool
clean(const char *s)
{
	for (; *s != '\0'; s++)
		if ((uint8_t)*s < 32 || *s == 127)
			return false;
	return true;
}

void
cookie_set(const struct url *u, const char *line, bool script,
    const char *within)
{
	const char *p = line + strcspn(line, ";"), *eq;
	struct cookie *c, **at, *old;
	size_t n;
	bool gone = false, refused = false, aged = false;

	eq = memchr(line, '=', (size_t)(p - line));
	if (eq == NULL || eq == line || strlen(line) > 8192 || !clean(line))
		return;
	c = xcalloc(1, sizeof(*c));
	c->since = time(NULL);
	c->within = xstrdup(within != NULL ? within : "");
	while (is_space(*line))
		line++;
	for (n = (size_t)(eq - line); n > 0 && is_space(line[n - 1]); n--)
		;
	c->name = xstrndup(line, n);
	eq++;
	while (eq < p && is_space(*eq))
		eq++;
	for (n = (size_t)(p - eq); n > 0 && is_space(eq[n - 1]); n--)
		;
	c->value = xstrndup(eq, n);
	while (*p == ';') {
		const char *name = p + 1 + strspn(p + 1, " \t"), *value;
		char *v;

		p = name + strcspn(name, ";");
		value = memchr(name, '=', (size_t)(p - name));
		n = (size_t)((value != NULL ? value : p) - name);
		v = value == NULL ? xstrdup("") :
		    xstrndup(value + 1, (size_t)(p - value - 1));
		if (same_n(name, n, "secure"))
			c->secure = true;
		else if (same_n(name, n, "httponly"))
			c->hidden = true;
		else if (same_n(name, n, "samesite"))
			c->same = same(v, "strict") ? SAME_STRICT : same(v,
			    "lax") ? SAME_LAX : same(v, "none") ? SAME_NONE :
			    SAME_UNSAID;
		else if (same_n(name, n, "path") && v[0] == '/') {
			free(c->path);
			c->path = xstrdup(v);
		} else if (same_n(name, n, "domain") && v[0] != '\0') {
			char *d = v[0] == '.' ? v + 1 : v, *q;

			for (q = d; *q != '\0'; q++)
				*q = (char)lower(*q);
			if (!domain_fits(u->host, d))
				refused = true;
			else if (is_public(d))
				refused = strcmp(u->host, d) != 0;
			else {
				free(c->domain);
				c->domain = xstrdup(d);
			}
		} else if (same_n(name, n, "max-age")) {
			long age = strtol(v, NULL, 10);

			gone = age <= 0;
			aged = true;
			c->until = time(NULL) + (age > AGE_MOST ? AGE_MOST :
			    age);
		} else if (same_n(name, n, "expires") && !aged) {
			c->until = date_read(v);
			gone = c->until != 0 && c->until <= time(NULL);
			if (c->until > time(NULL) + AGE_MOST)
				c->until = time(NULL) + AGE_MOST;
		}
		free(v);
	}
	if (c->domain == NULL) {
		c->domain = xstrdup(u->host);
		c->exact = true;
	}
	if (c->path == NULL) {
		for (n = 0; n < u->path_len && u->path[n] != '?'; n++)
			;
		while (n > 1 && u->path[n - 1] != '/')
			n--;
		c->path = n > 1 ? xstrndup(u->path, n - 1) : xstrdup("/");
	}
	if ((c->secure && strcmp(u->scheme, "https") != 0) || (script &&
	    c->hidden))
		refused = true;
	/* Names that promise how it was set */
	if ((starts(c->name, "__Secure-") && !c->secure) || (starts(c->name,
	    "__Host-") && (!c->secure || !c->exact || strcmp(c->path, "/") !=
	    0)))
		refused = true;
	pthread_mutex_lock(&lock);
	for (at = &cookies; !refused && *at != NULL; at = &(*at)->next)
		if (strcmp((*at)->name, c->name) == 0 &&
		    strcmp((*at)->domain, c->domain) == 0 &&
		    strcmp((*at)->within, c->within) == 0 &&
		    strcmp((*at)->path, c->path) == 0) {
			old = *at;
			if (script && old->hidden) {
				refused = true;
				break;
			}
			*at = old->next;
			c->since = old->since;
			cookie_free(old);
			break;
		}
	if (!refused)
		turn++;
	if (refused || gone)
		cookie_free(c);
	else {
		/* At the end or where the old one was: the oldest are first,
		 * also when they're sent. */
		c->next = *at;
		*at = c;
		trim(c);
	}
	pthread_mutex_unlock(&lock);
}

/* The registrable part of a host, roughly: to tell whose cookies they are. */
const char *
site_of(const char *host)
{
	const char *p = host + strlen(host), *last = host;
	const char *digits = p > host && is_digit(p[-1]) ? host : NULL;

	if (digits != NULL)
		return host;
	while (p > host) {
		p--;
		if (p == host || p[-1] == '.') {
			last = p;
			if (!is_public(p))
				return p;
		}
	}
	return last;
}

static bool
cookie_fits(const struct cookie *c, const struct url *u, time_t now,
    const char *within)
{
	return strcmp(c->within, within != NULL ? within : "") == 0 && (c->until
	    == 0 || c->until > now) && (!c->secure ||
	    strcmp(u->scheme, "https") == 0) && (c->exact ?
	    strcmp(c->domain, u->host) == 0 : domain_fits(u->host,
	    c->domain)) && path_fits(u->path, u->path_len, c->path);
}

char *
cookies_seen(const char *url, const char *within)
{
	time_t now = time(NULL);
	struct buf b = { 0 };
	struct cookie *c;
	struct url u;

	buf_add(&b, "", 0);
	if (!url_split(url, &u) || !starts(url, "http"))
		return b.p;
	pthread_mutex_lock(&lock);
	for (c = cookies; c != NULL; c = c->next)
		if (!c->hidden && cookie_fits(c, &u, now, within))
			buf_printf(&b, "%s%s=%s", b.n > 0 ? "; " : "", c->name,
			    c->value);
	pthread_mutex_unlock(&lock);
	return b.p;
}

bool
site_same(const char *url, const char *other)
{
	struct url a, b;

	return url_split(url, &a) && url_split(other, &b) && strcmp(
	    site_of(a.host), site_of(b.host)) == 0;
}

void
cookies_add(struct buf *ask, const struct url *u, bool cross, bool post,
    const char *within)
{
	time_t now = time(NULL);
	struct cookie *c;
	bool any = false;

	pthread_mutex_lock(&lock);
	for (c = cookies; c != NULL; c = c->next) {
		if (!cookie_fits(c, u, now, within))
			continue;
		if (cross && (c->same == SAME_STRICT || (post && c->same !=
		    SAME_NONE && (c->same != SAME_UNSAID || now - c->since >
		    YOUNG))))
			continue;
		buf_printf(ask, "%s%s=%s", any ? "; " : "Cookie: ", c->name,
		    c->value);
		any = true;
	}
	pthread_mutex_unlock(&lock);
	if (any)
		buf_str(ask, "\r\n");
}

/* ---- What stays when the browser ends ---- */

void
cookies_save(struct buf *b, bool all)
{
	time_t now = time(NULL);
	const struct cookie *c;

	pthread_mutex_lock(&lock);
	for (c = cookies; c != NULL; c = c->next) {
		if (c->until == 0 ? !all : c->until <= now)
			continue;
		put_text(b, c->name);
		put_text(b, c->value);
		if (*c->within != '\0') {
			char *both = xprintf("%s within %s", c->domain,
			    c->within);

			put_text(b, both);
			free(both);
		} else
			put_text(b, c->domain);
		put_text(b, c->path);
		put_int(b, c->exact | c->secure << 1 | c->hidden << 2 |
		    (int)c->same << 3);
		put_int(b, c->until);
		put_int(b, c->since);
	}
	pthread_mutex_unlock(&lock);
}

void
cookies_load(struct reader *r)
{
	struct cookie **at = &cookies;
	time_t now = time(NULL);

	pthread_mutex_lock(&lock);
	while (*at != NULL)
		at = &(*at)->next;
	while (r->p < r->end) {
		const char *name = get_line(r), *value = get_line(r),
		    *domain = get_line(r), *path = get_line(r);
		int how = get_num(r, 0, 31);
		int64_t until = get_int(r), since = get_int(r);
		struct cookie *c;
		const char *split;

		if (r->bad)
			break;
		if (until != 0 && until <= now)
			continue;
		c = xcalloc(1, sizeof(*c));
		c->name = xstrdup(name);
		c->value = xstrdup(value);
		split = strstr(domain, " within ");
		c->domain = split != NULL ? xstrndup(domain, (size_t)(split -
		    domain)) : xstrdup(domain);
		c->within = xstrdup(split != NULL ? split + 8 : "");
		c->path = xstrdup(path);
		c->exact = how & 1;
		c->secure = (how & 2) != 0;
		c->hidden = (how & 4) != 0;
		c->same = how >> 3;
		c->until = (time_t)until;
		c->since = (time_t)since;
		*at = c;
		at = &c->next;
	}
	pthread_mutex_unlock(&lock);
}

unsigned
cookies_turn(void)
{
	unsigned n;

	pthread_mutex_lock(&lock);
	n = turn;
	pthread_mutex_unlock(&lock);
	return n;
}

void
cookies_forget(const char *host)
{
	struct cookie **at, *c;

	pthread_mutex_lock(&lock);
	for (at = &cookies; (c = *at) != NULL;)
		if (host == NULL || strcmp(site_of(c->domain), site_of(host))
		    == 0) {
			*at = c->next;
			cookie_free(c);
		} else
			at = &c->next;
	turn++;
	pthread_mutex_unlock(&lock);
}

void
cookies_hosts(void (*one)(const char *host, void *with), void *with)
{
	const struct cookie *c;

	pthread_mutex_lock(&lock);
	for (c = cookies; c != NULL; c = c->next)
		one(c->domain, with);
	pthread_mutex_unlock(&lock);
}
