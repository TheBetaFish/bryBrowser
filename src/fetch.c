/* SPDX-License-Identifier: 0BSD */
/* From the Fetch standard. */
#include "fetch.h"
#include "page.h"

#include <stdlib.h>
#include <string.h>

struct fetch {
	struct request *real;		/* waits until it's allowed */
	char *origin;			/* of the page */
	char *names;			/* of the headers that need a yes */
	char *method;
	bool blind, with_cookies;
	bool media;			/* films and sound may come from
					 * anywhere, as pictures do */
};

/* Is this in a header's list? */
static bool
listed(const char *heads, const char *header, const char *want, bool star)
{
	const char *p = heads;
	size_t n = strlen(header), len = strlen(want);

	while (p != NULL && *p != '\0') {
		const char *end = strchr(p, '\n');

		if (starts(p, header) && p[n] == ':') {
			const char *q = p + n + 1;

			while (q < end) {
				const char *z;

				while (q < end && (*q == ' ' || *q == ','))
					q++;
				for (z = q; z < end && *z != ',' && *z != ' ';
				    z++)
					;
				if (((size_t)(z - q) == len && same_n(q, len,
				    want)) || (star && z - q == 1 && *q ==
				    '*'))
					return true;
				q = z;
			}
		}
		p = end != NULL ? end + 1 : NULL;
	}
	return false;
}

/* Does the other site let this page read its answer? */
static bool
allowed(const struct fetch *k, const char *heads)
{
	return listed(heads, "Access-Control-Allow-Origin", k->origin,
	    !k->with_cookies) && (!k->with_cookies || listed(heads,
	    "Access-Control-Allow-Credentials", "true", false));
}

static bool
forbidden(const char *name, size_t n)
{
	static const char *const names[] = { "accept-charset",
	    "accept-encoding", "access-control-request-headers",
	    "access-control-request-method", "connection", "content-length",
	    "cookie", "cookie2", "date", "dnt", "expect", "host", "keep-alive",
	    "origin", "referer", "set-cookie", "te", "trailer",
	    "transfer-encoding", "upgrade", "user-agent", "via" };
	int i;

	for (i = 0; i < COUNT(names); i++)
		if (same_n(name, n, names[i]))
			return true;
	return starts(name, "proxy-") || starts(name, "sec-");
}

static bool
may(const char *page, const char *url)
{
	/* Scripts from an open connection could be anybody's. */
	return page_allowed(page, url) && !starts(url, "about:") &&
	    !starts(url, "data:") && !(starts(page, "https:") && starts(url,
	    "http:"));
}

struct request *
fetch_file(const char *page, struct reader *m, int *id, char **why)
{
	struct request *r;
	const char *url;
	int what;

	*id = (int)get_int(m);
	what = get_num(m, WHAT_CSS, WHAT_FONT);
	url = get_line(m);
	/* Pictures may come over an open connection. */
	if (m->bad || !page_allowed(page, url) || (what != WHAT_PICTURE &&
	    !may(page, url))) {
		*why = xstrdup("This address isn't allowed here.");
		return NULL;
	}
	r = xcalloc(1, sizeof(*r));
	r->url = xstrdup(url);
	r->referrer = xstrdup(page);
	r->what = what;
	r->picture = what == WHAT_PICTURE;
	if (what == WHAT_FONT && !url_same_origin(page, url)) {
		char *origin = url_origin(page);

		/* The other site has to agree. */
		r->method = xstrdup("GET");
		r->headers = xprintf("Origin: %s\r\n", origin);
		r->blind = r->lasts = true;
		free(origin);
	}
	return r;
}

/* Other sites' pages and data aren't pictures nor scripts. Those could be from
 * the user's own network. Fonts are only for whom that site says. */
void
fetch_check(const char *page, struct request *r)
{
	const char *type = r->type != NULL ? r->type : "";
	bool agreed;

	if (starts(r->url, "file:") || url_same_origin(page, r->final != NULL ?
	    r->final : r->url))
		return;
	if (r->what == WHAT_FONT) {
		char *origin = url_origin(page);

		agreed = r->heads != NULL && listed(r->heads,
		    "Access-Control-Allow-Origin", origin, true);
		free(origin);
	} else		/* What a font is called says little: some are "html". */
		agreed = strstr(type, "svg") != NULL || (strstr(type, "html")
		    == NULL && strstr(type, "json") == NULL && strstr(type,
		    "xml") == NULL);
	if (r->status >= 400 || !agreed) {
		buf_free(&r->data);
		if (r->status < 400)
			r->status = 403;
	}
}

struct request *
fetch_begin(const char *page, struct reader *m, int *id, struct fetch **f,
    char **why)
{
	const char *method, *url, *heads, *body, *p;
	char *type = NULL;
	struct buf lines = { 0 }, names = { 0 };
	bool cross, simple, has;
	struct request *r;
	struct fetch *k;
	size_t len;
	int cred;

	*id = (int)get_int(m);
	method = get_line(m);
	url = get_line(m);
	heads = get_line(m);
	has = get_num(m, 0, 1);
	body = get_bytes(m, &len);
	*f = NULL;
	k = xcalloc(1, sizeof(*k));
	cred = get_num(m, 0, 2);
	k->blind = cred == 1;
	k->media = cred == 2;
	cred = get_num(m, CRED_NONE, CRED_ALL);
	for (p = method; is_alpha(*p) || *p == '-'; p++)
		;
	if (m->bad || *p != '\0' || *method == '\0' || same(method, "CONNECT") ||
	    same(method, "TRACE") || same(method, "TRACK") || !may(page,
	    url)) {
		*why = xstrdup("Failed to fetch: this address isn't allowed "
		    "here.");
		free(k);
		return NULL;
	}
	k->origin = url_origin(page);
	cross = !url_same_origin(page, url);
	k->blind = k->blind && cross;
	k->media = k->media && cross && strcmp(method, "GET") == 0;
	/* Scripts can't read files here. Films and sound can be played. */
	if (starts(url, "file:") && !k->media) {
		*why = xstrdup("Failed to fetch: scripts can't read files.");
		fetch_free(k);
		return NULL;
	}
	simple = strcmp(method, "GET") == 0 || strcmp(method, "HEAD") == 0 ||
	    strcmp(method, "POST") == 0;
	/* Without asking, only what a form could do, too */
	if (k->blind && !simple) {
		*why = xstrdup("That method needs a yes from the other site.");
		fetch_free(k);
		return NULL;
	}
	while (*heads != '\0') {
		size_t n = strcspn(heads, "\n"), vn;
		const char *v = heads + n + (heads[n] == '\n');
		char *name = xstrndup(heads, n), *value;
		bool plain = false;

		vn = strcspn(v, "\n");
		value = xstrndup(v, vn);
		heads = v + vn + (v[vn] == '\n');
		if (n == 0 || strpbrk(name, " \t\r:") != NULL || strchr(value,
		    '\r') != NULL || forbidden(name, n))
			plain = true;
		else if (same(name, "content-type")) {
			plain = find_in(value,
			    "application/x-www-form-urlencoded") == value ||
			    find_in(value, "multipart/form-data") == value ||
			    find_in(value, "text/plain") == value;
			if (plain || !k->blind) {
				free(type);
				type = xstrdup(value);
			}
		} else {
			plain = same(name, "accept") || same(name,
			    "accept-language") || same(name,
			    "content-language") || (same(name, "range") &&
			    starts(value, "bytes="));
			if (plain || !k->blind)
				buf_printf(&lines, "%s: %s\r\n", name, value);
		}
		if (!plain) {
			simple = false;
			buf_printf(&names, "%s%s", names.n > 0 ? "," : "",
			    name);
		}
		free(name);
		free(value);
	}
	if ((cross && !k->media) || (strcmp(method, "GET") != 0 && strcmp(method, "HEAD") !=
	    0))
		buf_printf(&lines, "Origin: %s\r\n", k->origin);
	k->method = xstrdup(method);
	k->names = names.p;
	k->with_cookies = cred == CRED_ALL;
	r = xcalloc(1, sizeof(*r));
	r->url = xstrdup(url);
	r->referrer = xstrdup(page);
	r->what = WHAT_ASK;
	r->method = xstrdup(method);
	r->headers = lines.p;
	r->blind = cred == CRED_NONE || (cross && !k->with_cookies &&
	    !k->media);
	r->flow = !k->blind;
	if (has) {
		r->body = xmalloc(len + 1);
		memcpy(r->body, body, len);
		r->body[len] = '\0';
		r->body_len = len;
		r->body_type = type;
	} else
		free(type);
	*f = k;
	if (cross && !simple && !k->blind) {
		struct request *q = xcalloc(1, sizeof(*q));
		struct buf b = { 0 };

		buf_printf(&b, "Origin: %s\r\nAccess-Control-Request-Method: "
		    "%s\r\n", k->origin, method);
		if (k->names != NULL)
			buf_printf(&b, "Access-Control-Request-Headers: %s\r\n",
			    k->names);
		q->url = xstrdup(url);
		q->referrer = xstrdup(page);
		q->what = WHAT_ASK;
		q->method = xstrdup("OPTIONS");
		q->headers = b.p;
		q->blind = true;
		k->real = r;
		r = q;
	}
	return r;
}

/* Of another site's film, only that's told what's needed to read it; and other
 * files aren't given at all. */
static void
media_check(struct request *r)
{
	static const char *const some[] = { "content-range:", "content-length:",
	    "content-type:", "accept-ranges:" };
	const char *type = r->type != NULL ? r->type : "", *p = r->heads;
	struct buf b = { 0 };
	int i;

	if (!starts(type, "video/") && !starts(type, "audio/") && !starts(type,
	    "application/ogg") && !starts(type, "application/octet-stream") &&
	    !starts(type, "binary/octet-stream") && *type != '\0')
		r->error = xstrdup("That's neither a film nor sound.");
	while (p != NULL && *p != '\0') {
		size_t n = strcspn(p, "\n");

		for (i = 0; i < COUNT(some); i++)
			if (starts(p, some[i]))
				buf_printf(&b, "%.*s\n", (int)n, p);
		p += n + (p[n] == '\n');
	}
	free(r->heads);
	r->heads = b.p;
}

/* The other site was asked: does it agree? */
static bool
agreed(const struct fetch *k, const struct request *r)
{
	char *all = xstrdup(k->names != NULL ? k->names : ""), *p = all;
	bool ok = r->status >= 200 && r->status < 300 && allowed(k, r->heads);

	ok = ok && (strcmp(k->method, "GET") == 0 || strcmp(k->method,
	    "HEAD") == 0 || strcmp(k->method, "POST") == 0 || listed(r->heads,
	    "Access-Control-Allow-Methods", k->method, !k->with_cookies));
	while (ok && *p != '\0') {
		char *z = p + strcspn(p, ",");
		bool more = *z != '\0';

		*z = '\0';
		ok = listed(r->heads, "Access-Control-Allow-Headers", p,
		    !k->with_cookies && !same(p, "authorization"));
		p = more ? z + 1 : z;
	}
	free(all);
	return ok;
}

struct request *
fetch_came(struct fetch *f, struct request *r)
{
	struct request *next;
	const char *to = r->final != NULL ? r->final : r->url;
	char *o;

	if (r->error != NULL || r->status == 0) {
		if (r->error == NULL)
			r->error = xstrdup("There was no answer.");
		return NULL;
	}
	if (f->real != NULL) {
		if (agreed(f, r)) {
			next = f->real;
			f->real = NULL;
			return next;
		}
		r->error = xstrdup("The other site doesn't allow this (CORS).");
	} else if (f->media) {
		media_check(r);
	} else if (f->blind) {
		free(r->heads);
		free(r->type);
		r->heads = r->type = NULL;
		buf_free(&r->data);
	} else {
		o = url_origin(to);
		if (strcmp(o, f->origin) != 0 || strcmp(o, "null") == 0) {
			r->cors = true;
			if (!allowed(f, r->heads))
				r->error = xstrdup("The other site doesn't "
				    "allow this (CORS).");
		}
		free(o);
	}
	if (r->error != NULL)
		buf_free(&r->data);
	return NULL;
}

void
fetch_free(struct fetch *f)
{
	if (f == NULL)
		return;
	net_free(f->real);
	free(f->origin);
	free(f->names);
	free(f->method);
	free(f);
}
