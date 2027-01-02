/* SPDX-License-Identifier: 0BSD */
#include "ahead.h"

#include <string.h>

enum { FOUND_MOST = 60, ADDRESS_MOST = 4000 };

/* The value of an attribute: a part of the text */
struct value {
	const char *p;
	size_t n;
	bool there;
};

struct wanted_tag {
	struct value src, href, rel, type, as, media;
	bool nomodule, disabled, crossorigin;
};

static bool
value_is(struct value v, const char *word)
{
	return v.n == strlen(word) && starts(v.p, word);
}

/* Is this word in it? */
static bool
value_has(struct value v, const char *word)
{
	size_t n = strlen(word), i;

	for (i = 0; i + n <= v.n; i++)
		if (starts(v.p + i, word) && (i == 0 || is_space(v.p[i -
		    1])) && (i + n == v.n || is_space(v.p[i + n])))
			return true;
	return false;
}

/* Reads the attributes from p on. Returns the end of the tag, after its '>', or
 * NULL if that didn't come yet. */
static const char *
attributes(const char *p, const char *end, struct wanted_tag *t)
{
	for (;;) {
		struct value name = { 0 }, v = { .there = true };

		while (p < end && (is_space(*p) || *p == '/'))
			p++;
		if (p == end)
			return NULL;
		if (*p == '>')
			return p + 1;
		name.p = p++;
		while (p < end && !is_space(*p) && *p != '=' && *p != '>' &&
		    *p != '/')
			p++;
		name.n = (size_t)(p - name.p);
		while (p < end && is_space(*p))
			p++;
		if (p < end && *p == '=') {
			p++;
			while (p < end && is_space(*p))
				p++;
			if (p < end && (*p == '"' || *p == '\'')) {
				char quote = *p++;

				v.p = p;
				p = memchr(p, quote, (size_t)(end - p));
				if (p == NULL)
					return NULL;
				v.n = (size_t)(p++ - v.p);
			} else {
				v.p = p;
				while (p < end && !is_space(*p) && *p != '>')
					p++;
				v.n = (size_t)(p - v.p);
			}
		}
		if (p == end)
			return NULL;
#define TAKE(what) do { \
		if (!t->what.there && value_is(name, #what)) \
			t->what = v; \
	} while (0)
		TAKE(src);
		TAKE(href);
		TAKE(rel);
		TAKE(type);
		TAKE(as);
		TAKE(media);
#undef TAKE
		t->nomodule |= value_is(name, "nomodule");
		t->disabled |= value_is(name, "disabled");
		t->crossorigin |= value_is(name, "crossorigin");
	}
}

static void
found(struct ahead *a, struct value v, char what, struct buf *out)
{
	size_t i, was = out->n;

	while (v.n > 0 && is_space(*v.p)) {
		v.p++;
		v.n--;
	}
	while (v.n > 0 && is_space(v.p[v.n - 1]))
		v.n--;
	if (v.n == 0 || v.n > ADDRESS_MOST || a->found >= FOUND_MOST)
		return;
	buf_char(out, what);
	for (i = 0; i < v.n; i++) {
		unsigned char c = (unsigned char)v.p[i];

		if (c == '&' && v.n - i >= 5 && memcmp(v.p + i, "&amp;", 5) ==
		    0)
			i += 4;
		else if (c < ' ' || c >= 127 || (c == '&' && i + 1 < v.n &&
		    v.p[i + 1] == '#')) {
			/* The page itself will know what it is. */
			out->n = was;
			return;
		}
		buf_char(out, (char)c);
	}
	buf_char(out, '\n');
	a->found++;
}

static void
script(struct ahead *a, const struct wanted_tag *t, struct buf *out)
{
	struct value type = t->type;

	if (t->src.there && !t->nomodule && (type.n == 0 || value_is(type,
	    "module") || value_is(type, "text/javascript") || value_is(type,
	    "application/javascript")))
		found(a, t->src, '=', out);
}

static void
link(struct ahead *a, const struct wanted_tag *t, struct buf *out)
{
	bool sheet = value_has(t->rel, "stylesheet") && !value_has(t->rel,
	    "alternate"), early = value_has(t->rel, "modulepreload") ||
	    (value_has(t->rel, "preload") && (value_is(t->as, "script") ||
	    value_is(t->as, "style")));

	if (t->href.there && !t->disabled && (sheet || early) && (t->media.n ==
	    0 || !value_is(t->media, "print")))
		found(a, t->href, '=', out);
	else if (t->href.there && value_has(t->rel, "preconnect"))
		found(a, t->href, '-', out);
}

/* The tag that ends this one's text, if that isn't made of tags: what's in
 * those of them that aren't shown isn't needed. */
static const char *
text_until(const char *name, size_t n)
{
	static const char *const tags[] = { "script", "style", "title",
	    "textarea", "template", "noscript", "xmp", "iframe" };
	int i;

	for (i = 0; i < COUNT(tags); i++)
		if (strlen(tags[i]) == n && starts(name, tags[i]))
			return tags[i];
	return NULL;
}

void
ahead_look(struct ahead *a, const char *text, size_t n, struct buf *out)
{
	const char *p = text + a->at, *end = text + n, *q;

	if (a->at == 0 && n >= 2 && (text[0] == '\0' || text[1] == '\0' ||
	    (unsigned char)text[0] >= 0xfe))
		a->strange = true;
	while (!a->strange && a->found < FOUND_MOST && p < end) {
		struct wanted_tag t = { 0 };
		const char *name;
		size_t len;

		p = memchr(p, '<', (size_t)(end - p));
		if (p == NULL) {
			p = end;
			break;
		}
		/* No tag's name is longer, so that's enough to tell. */
		if (end - p < 16)
			break;
		if (a->until != NULL) {
			len = strlen(a->until);
			if (p[1] == '/' && starts(p + 2, a->until) &&
			    !is_alpha(p[2 + len]))
				a->until = NULL;
			p += 2;
			continue;
		}
		if (memcmp(p, "<!--", 4) == 0) {
			q = memmem(p + 4, (size_t)(end - p - 4), "-->", 3);
			if (q == NULL)
				break;
			p = q + 3;
			continue;
		}
		if (!is_alpha(p[1])) {
			p++;
			continue;
		}
		name = p + 1;
		for (q = name; q < end && !is_space(*q) && *q != '>' && *q !=
		    '/'; q++)
			;
		len = (size_t)(q - name);
		q = attributes(q, end, &t);
		if (q == NULL)
			break;
		p = q;
		if (len == 6 && starts(name, "script"))
			script(a, &t, out);
		else if (len == 4 && starts(name, "link"))
			link(a, &t, out);
		else if (len == 4 && starts(name, "base") && t.href.there)
			found(a, t.href, '<', out);
		a->until = text_until(name, len);
	}
	a->at = (size_t)(p - text);
}
