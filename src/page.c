/* SPDX-License-Identifier: 0BSD */
#include "world.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
	CACHE_MOST = 128 * 1024 * 1024,		/* of what isn't in use */
	PAST_MOST = 32 * 1024 * 1024,		/* of text, for each tab */
	CSS_WAIT = 4000,			/* ms until it's shown anyway */
};

struct about about;

/* ---- What was visited ---- */

static struct { char *url[4096]; } been;

static unsigned
hash(const char *s)
{
	unsigned h = 2166136261u;

	for (; *s != '\0'; s++)
		h = (h ^ (uint8_t)*s) * 16777619u;
	return h;
}

bool
page_was(const char *url)
{
	const char *s = been.url[hash(url) % COUNT(been.url)];

	return s != NULL && strcmp(s, url) == 0;
}

static void
visit(const char *url)
{
	char **s = &been.url[hash(url) % COUNT(been.url)];

	free(*s);
	*s = xstrdup(url);
}

/* ---- Pictures and style sheets ---- */

static struct entry *entries[1024];
static size_t entries_size;

static void
entry_free(struct entry *e)
{
	picture_free(e->pic);
	free(e->text);
	free(e->base);
	free(e->url);
	free(e);
}

/* Throw away the oldest ones that nothing uses, if there's too much. */
static void
entries_trim(void)
{
	while (entries_size > CACHE_MOST) {
		struct entry **p, **old = NULL, *e;
		int i;

		for (i = 0; i < COUNT(entries); i++)
			for (p = &entries[i]; *p != NULL; p = &(*p)->next)
				if ((*p)->uses == 0 && !(*p)->loading &&
				    (old == NULL || (*p)->when < (*old)->when))
					old = p;
		if (old == NULL)
			return;
		e = *old;
		*old = e->next;
		entries_size -= e->size;
		entry_free(e);
	}
}

static struct entry *
entry_get(const char *url, bool css)
{
	struct entry *e;

	for (e = entries[hash(url) % COUNT(entries)]; e != NULL; e = e->next)
		if (e->css == css && strcmp(e->url, url) == 0)
			return e;
	return NULL;
}

/* The one with this address, asked for if it isn't there */
static struct entry *
entry_use(struct page *p, const char *url, bool css)
{
	struct entry *e = entry_get(url, css);
	struct request *r;
	int i;

	if (e == NULL) {
		unsigned h = hash(url) % COUNT(entries);

		e = xcalloc(1, sizeof(*e));
		e->url = xstrdup(url);
		e->css = css;
		e->next = entries[h];
		entries[h] = e;
	}
	if (!e->loading && e->pic == NULL && e->text == NULL && !e->failed) {
		e->loading = true;
		r = xcalloc(1, sizeof(*r));
		r->url = xstrdup(url);
		r->referrer = xstrdup(p->url);
		r->picture = !css;
		r->what = css ? WHAT_CSS : WHAT_PICTURE;
		r->who = e;
		net_ask(r);
	}
	for (i = 0; i < p->nused; i++)
		if (p->used[i] == e)
			return e;
	if (p->nused == p->used_room) {
		p->used_room = p->used_room > 0 ? p->used_room * 2 : 32;
		p->used = xrealloc(p->used, sizeof(e) *
		    (size_t)p->used_room);
	}
	p->used[p->nused++] = e;
	e->uses++;
	return e;
}

static struct picture *
picture_for(const char *url)
{
	struct entry *e = entry_get(url, false);

	return e != NULL ? e->pic : NULL;
}

/* Web pages have no business with files here, nor with this program. */
static bool
may(const char *from, const char *to)
{
	if (starts(to, "data:"))
		return true;
	if (starts(to, "file:"))
		return from == NULL || starts(from, "file:");
	if (starts(to, "about:"))
		return from == NULL || starts(from, "about:") || strcmp(to,
		    "about:blank") == 0;
	return starts(to, "http:") || starts(to, "https:");
}

/* ---- The document ---- */

static void
wish_free(struct wish *w)
{
	free(w->url);
	free(w->body);
	free(w->type);
	free(w);
}

static void
doc_drop(struct page *p)
{
	struct node *n;
	struct wish *w;
	int i;

	world_free(p->world);
	p->world = NULL;
	while ((w = p->wish) != NULL) {
		p->wish = w->next;
		wish_free(w);
	}
	free(p->waits);
	p->waits = NULL;
	p->scrolled_in = NULL;
	p->scrolled = p->laid = p->soon = false;
	p->nwaits = p->waits_room = 0;
	p->doc_id++;
	for (n = p->doc != NULL ? p->doc->root : NULL; n != NULL; n =
	    node_next(n, NULL)) {
		field_free(n);
		if (n->pic_own)
			picture_free(n->pic);
	}
	for (i = 0; i < p->nslots; i++) {
		css_free(p->slot[i].sheet);
		free(p->slot[i].media);
		free(p->slot[i].own);
	}
	free(p->slot);
	p->slot = NULL;
	p->nslots = 0;
	for (i = 0; i < p->nused; i++) {
		p->used[i]->uses--;
		p->used[i]->when = now_ms();
	}
	p->nused = 0;
	layout_free(p->layout);
	p->layout = NULL;
	motions_free(p->moves);
	p->moves = NULL;
	arena_free(&p->styles);
	doc_free(p->doc);
	p->doc = NULL;
	free(p->text);
	p->text = NULL;
	free(p->title);
	p->title = NULL;
	free(p->found);
	p->found = NULL;
	p->nfound = 0;
	p->focus = p->hover = p->pressed = NULL;
	p->selected = false;
	free(p->refresh_url);
	p->refresh_url = NULL;
	p->refresh_at = 0;
	p->shown = false;
	p->next = 0;
}

static int
slot_add(struct page *p, struct entry *e, const char *media, int parent)
{
	struct slot *s;
	int i;

	for (i = 0; i < p->nslots && p->slot[i].parent != -2; i++)
		;
	if (i == p->nslots) {
		p->slot = xrealloc(p->slot, sizeof(*p->slot) *
		    (size_t)(p->nslots + 1));
		p->nslots++;
	}
	s = &p->slot[i];
	memset(s, 0, sizeof(*s));
	s->entry = e;
	s->media = media != NULL ? xstrdup(media) : NULL;
	s->parent = parent;
	s->deep = parent >= 0 ? p->slot[parent].deep + 1 : 0;
	return i;
}

/* It and what it imports isn't there any more. */
static void
slot_drop(struct page *p, int i)
{
	int k;

	for (k = 0; k < p->nslots; k++)
		if (p->slot[k].parent == i)
			slot_drop(p, k);
	css_free(p->slot[i].sheet);
	free(p->slot[i].media);
	free(p->slot[i].own);
	memset(&p->slot[i], 0, sizeof(p->slot[i]));
	p->slot[i].parent = -2;
	p->need_style = true;
}

/* Read the sheet that's there now, and ask for what it imports. */
static void
slot_fill(struct page *p, int i, const char *text, size_t len,
    const char *base)
{
	int k, n;

	p->slot[i].sheet = css_parse(text, len, base, p->slot[i].media);
	p->need_style = true;
	n = css_imports(p->slot[i].sheet);
	for (k = 0; k < n && p->slot[i].deep < 6 && p->nslots < 500; k++) {
		const char *media, *link = css_import(p->slot[i].sheet, k,
		    &media);
		char *url = url_join(base, link);
		struct entry *e;
		int s;

		if (url != NULL && may(p->url, url)) {
			e = entry_use(p, url, true);
			s = slot_add(p, e, media, i);
			if (e->text != NULL)
				slot_fill(p, s, e->text, e->len, e->base);
		}
		free(url);
	}
}

/* The first address of a srcset that isn't larger than it has to be */
static char *
srcset(const char *v)
{
	const char *best = NULL;
	size_t best_n = 0;
	float best_w = 0;

	while (*v != '\0') {
		const char *url;
		size_t n;
		float w = 1;

		while (is_space(*v) || *v == ',')
			v++;
		url = v;
		while (*v != '\0' && !is_space(*v))
			v++;
		n = (size_t)(v - url);
		while (n > 0 && url[n - 1] == ',')
			n--;
		while (is_space(*v))
			v++;
		if (is_digit(*v) && v[-1] != ',') {
			char *end;

			w = strtof(v, &end);
			v = end;
			if (*v == 'x')
				w *= 1000;
			while (*v != '\0' && *v != ',')
				v++;
		} else
			w = 1000;
		if (n > 0 && (best == NULL || (best_w < 800 && w > best_w) ||
		    (w >= 800 && w < best_w))) {
			best = url;
			best_n = n;
			best_w = w;
		}
	}
	return best != NULL ? xstrndup(best, best_n) : NULL;
}

/* <use href="icons.svg#home">: many pages keep their icons in one file. */
static void
svg_other(struct page *p, struct node *n)
{
	const char *q = n->text, *end = q + n->text_len, *from;
	char *link, *url;

	for (; q < end && (q = memchr(q, '<', (size_t)(end - q))) != NULL; q++) {
		if (!starts(q, "<use"))
			continue;
		for (; q < end && *q != '>' && !starts(q, "href="); q++)
			;
		if (q + 7 > end || *q == '>' || (q[5] != '"' && q[5] != '\''))
			continue;
		from = q + 6;
		for (q = from; q < end && *q != from[-1] && *q != '#'; q++)
			;
		if (q >= end || *q != '#' || q == from)
			continue;
		link = xstrndup(from, (size_t)(q - from));
		url = url_join(p->doc->base, link);
		free(link);
		if (url != NULL && may(p->url, url)) {
			n->pic_other = arena_text(&p->doc->arena, url,
			    strlen(url));
			entry_use(p, url, true);
		}
		free(url);
		return;
	}
}

static void
svg_colors(struct node *n)
{
	const struct style *st = n->style;
	const char *said = NULL;
	struct picture *pic;
	struct entry *e = n->pic_other != NULL ? entry_get(n->pic_other, true) :
	    NULL;
	struct buf b = { 0 };

	if (st->svg_fill != NULL)
		buf_printf(&b, "fill:%s;", st->svg_fill);
	if (st->svg_stroke != NULL)
		buf_printf(&b, "stroke:%s;", st->svg_stroke);
	/* Only so that it's made anew */
	if (e != NULL && e->text != NULL && *e->text != '\0')
		buf_str(&b, "-other:1;");
	else
		e = NULL;
	if (b.n > 0)
		said = intern(b.p, b.n);
	buf_free(&b);
	if (said == n->pic_said)
		return;
	pic = svg_read(n->text, n->text_len, said, e != NULL ? e->text : NULL);
	if (pic != NULL) {
		picture_free(n->pic);
		n->pic = pic;
	}
	n->pic_said = said;
}

static void
picture_want(struct page *p, struct node *n)
{
	const char *src = node_attr(n, "src"), *v;
	char *url = NULL, *link = NULL;
	struct entry *e;

	/* Many pages leave the real address for a script to put in. */
	if (src == NULL || *src == '\0' || starts(src, "data:image/gif") ||
	    starts(src, "data:image/svg")) {
		static const char *const later[] = { "data-src",
		    "data-lazy-src", "data-original", "data-srcset" };
		int i;

		for (i = 0; i < COUNT(later); i++)
			if ((v = node_attr(n, later[i])) != NULL && *v !=
			    '\0') {
				src = v;
				break;
			}
		if (i == 3)
			src = link = srcset(src);
	}
	if ((src == NULL || *src == '\0') && (v = node_attr(n, "srcset")) !=
	    NULL)
		src = link = srcset(v);
	if (src != NULL && starts(src, "blob:") && p->world != NULL) {
		v = world_blob(p->world, src);
		url = v != NULL ? xstrdup(v) : NULL;
	} else if (src != NULL && *src != '\0')
		url = url_join(p->doc->base, src);
	free(link);
	if (url == NULL || !may(p->url, url)) {
		free(url);
		n->pic_failed = true;
		return;
	}
	e = entry_use(p, url, false);
	n->pic_url = arena_text(&p->doc->arena, url, strlen(url));
	n->pic = e->pic;
	n->pic_failed = e->failed;
	free(url);
	if (p->world_on)
		page_wait(p, n, e);
}

static void
refresh_read(struct page *p, const char *v)
{
	double wait;
	char *end, *url;
	size_t n;

	while (is_space(*v))
		v++;
	wait = strtod(v, &end);
	if (end == v || !(wait >= 0) || wait > 86400 || p->refreshed > 5)
		return;
	while (is_space(*end) || *end == ';' || *end == ',')
		end++;
	if (starts(end, "url")) {
		end += 3;
		while (is_space(*end) || *end == '=')
			end++;
	}
	if (*end == '"' || *end == '\'')
		end++;
	n = strcspn(end, "\"'");
	end = xstrndup(end, n);
	url = *end != '\0' ? url_join(p->doc->base, end) : xstrdup(p->url);
	free(end);
	if (url == NULL || !may(p->url, url)) {
		free(url);
		return;
	}
	free(p->refresh_url);
	p->refresh_url = url;
	p->refresh_at = now_ms() + (int64_t)(wait * 1000);
}

static void
svg_in(struct page *p, struct node *n)
{
	if (n->text == NULL)
		return;
	svg_other(p, n);
	n->pic = svg_read(n->text, n->text_len, NULL, NULL);
	n->pic_own = n->pic != NULL;
}

/* The page's own style sheets, or those that it links to */
static void
link_in(struct page *p, struct node *n)
{
	struct span all, one;
	bool sheet = false, other = false, early = false;
	const char *v = node_attr(n, "rel"), *t = node_attr(n, "href");
	struct entry *e;
	char *url;
	int s;

	if (v == NULL || t == NULL || node_attr(n, "disabled") != NULL)
		return;
	all = (struct span){ v, strlen(v) };
	while (span_next(&all, &one, ' ')) {
		sheet = sheet || span_is(one, "stylesheet");
		other = other || span_is(one, "alternate");
		early = early || span_is(one, "preload") || span_is(one,
		    "modulepreload");
	}
	if (early && !sheet && p->world_on) {
		/* Get it already. Some have a script that waits for it. */
		v = node_attr(n, "as");
		if (v == NULL || same(v, "script") || same(v, "style")) {
			url = url_join(p->doc->base, t);
			if (url != NULL && page_may(p, url))
				page_wait(p, n, entry_use(p, url, true));
			free(url);
		}
		return;
	}
	if (!sheet || other || p->nslots >= 400)
		return;
	url = url_join(p->doc->base, t);
	v = node_attr(n, "media");
	/* "print" first and all with a script: a trick to load it later */
	if (v != NULL && node_attr(n, "onload") != NULL && same(v, "print") &&
	    !p->world_on)
		v = NULL;
	if (url != NULL && may(p->url, url)) {
		e = entry_use(p, url, true);
		s = slot_add(p, e, v, -1);
		p->slot[s].node = n;
		if (e->text != NULL)
			slot_fill(p, s, e->text, e->len, e->base);
		if (p->world_on)
			page_wait(p, n, e);
	}
	free(url);
}

static void
style_in(struct page *p, struct node *n)
{
	struct buf css = { 0 };
	int s;

	if (p->nslots >= 400)
		return;
	buf_add(&css, "", 0);
	node_text(n, &css);
	s = slot_add(p, NULL, node_attr(n, "media"), -1);
	p->slot[s].node = n;
	slot_fill(p, s, css.p, css.n, p->doc->base);
	buf_free(&css);
}

/* Is there next to nothing to see, but a lot of script? */
static bool
needs_scripts(struct doc *d)
{
	struct node *n;
	size_t letters = 0;
	int scripts = 0, others = 0;

	for (n = d->root; n != NULL; n = node_next(n, NULL)) {
		if (n->tag == TAG_script)
			scripts++;
		else if (n->tag == TAG_img || n->tag == TAG_input || n->tag ==
		    TAG_iframe)
			others++;
		else if (n->type == NODE_TEXT && n->parent->tag !=
		    TAG_script && n->parent->tag != TAG_style &&
		    n->parent->tag != TAG_title && n->parent->tag !=
		    TAG_noscript) {
			size_t i;

			for (i = 0; i < n->text_len; i++)
				letters += !is_space(n->text[i]);
		}
	}
	return scripts > 0 && letters < 120 && others < 2;
}

/* The text becomes the page. It's UTF-8, and belongs to the page. */
static void
doc_set(struct page *p, char *text, size_t len, bool plain)
{
	struct node *n;
	const char *t;
	struct buf b = { 0 };
	size_t i;

	doc_drop(p);
	if (plain) {
		/* Text as a page */
		buf_str(&b, "<!doctype html><meta name=color-scheme "
		    "content='light dark'><style>pre{white-space:pre-wrap;"
		    "font-size:14px;margin:12px}</style><pre>");
		for (i = 0; i < len; i++)
			if (text[i] == '<')
				buf_str(&b, "&lt;");
			else if (text[i] == '&')
				buf_str(&b, "&amp;");
			else
				buf_char(&b, text[i]);
		free(text);
		text = b.p;
		len = b.n;
	}
	p->text = text;
	p->plain = plain;
	p->world_on = !plain && !about.no_scripts && !starts(p->url, "about:")
	    && (find_in(text, "<script") != NULL || find_in(text,
	    "javascript:") != NULL || find_in(text, " onclick=") != NULL ||
	    find_in(text, " onload=") != NULL);
	p->doc = html_parse(text, len, p->url, p->world_on);
	p->since = now_ms();
	p->need_style = p->need_layout = true;
	p->later = 0;
	p->x = p->y = 0;
	if ((t = p->doc->title) != NULL && *t != '\0')
		p->title = xstrdup(t);
	for (n = p->doc->root; n != NULL; n = node_next(n, NULL)) {
		if (n->type != NODE_ELEMENT)
			continue;
		switch (n->tag) {
		case TAG_link:
			link_in(p, n);
			break;
		case TAG_style:
			style_in(p, n);
			break;
		case TAG_img:
			picture_want(p, n);
			break;
		case TAG_input:
			if (field_kind(n) == FIELD_IMAGE)
				picture_want(p, n);
			break;
		case TAG_svg:
			svg_in(p, n);
			break;
		case TAG_details:
			n->open = node_attr(n, "open") != NULL;
			break;
		default:
			break;
		}
	}
	if (p->doc->refresh != NULL)
		refresh_read(p, p->doc->refresh);
	p->scripts = !starts(p->url, "about:") && !p->world_on &&
	    needs_scripts(p->doc);
	entries_trim();
	if (p->world_on)
		p->world = world_new(p);
}

/* ---- Where it's been ---- */

static void
past_free(struct past *q)
{
	free(q->url);
	free(q->title);
	free(q->text);
	free(q->state);
	memset(q, 0, sizeof(*q));
}

/* Remember the page as it is, before it's left. */
static void
past_leave(struct page *p)
{
	struct past *q;

	if (p->npast == 0)
		return;
	q = &p->past[p->at];
	q->x = p->x;
	q->y = p->y;
	free(q->title);
	q->title = xstrdup(page_title(p));
}

static void
past_add(struct page *p, const char *text, size_t len, bool plain,
    bool posted)
{
	struct past *q;
	size_t all = 0;
	int i;

	if (p->npast > 0)
		for (i = p->at + 1; i < p->npast; i++)
			past_free(&p->past[i]);
	p->npast = p->npast > 0 ? p->at + 1 : 0;
	if (p->npast >= 200) {
		past_free(&p->past[0]);
		memmove(p->past, p->past + 1, sizeof(*p->past) *
		    (size_t)--p->npast);
	}
	p->past = xrealloc(p->past, sizeof(*p->past) *
	    (size_t)(p->npast + 1));
	p->at = p->npast++;
	q = &p->past[p->at];
	memset(q, 0, sizeof(*q));
	q->url = xstrdup(p->url);
	q->text = len < PAST_MOST / 4 ? xstrndup(text, len) : NULL;
	q->len = len;
	q->plain = plain;
	q->posted = posted;
	q->secure = p->secure;
	q->doc_id = p->doc_id;
	for (i = p->npast - 1; i >= 0; i--) {
		if (p->past[i].text != NULL)
			all += p->past[i].len;
		if (all > PAST_MOST) {
			free(p->past[i].text);
			p->past[i].text = NULL;
		}
	}
}

struct page *
page_new(void)
{
	struct page *p = xcalloc(1, sizeof(*p));

	p->zoom = 1;
	p->w = 800;
	p->h = 600;
	p->url = xstrdup("about:blank");
	return p;
}

void
page_free(struct page *p)
{
	struct store *s;
	int i;

	page_stop(p);
	doc_drop(p);
	while ((s = p->session) != NULL) {
		p->session = s->next;
		free(s->origin);
		free(s->key);
		free(s->value);
		free(s);
	}
	for (i = 0; i < p->npast; i++)
		past_free(&p->past[i]);
	free(p->past);
	free(p->used);
	free(p->url);
	free(p->want);
	free(p);
}

const char *
page_title(const struct page *p)
{
	return p->title != NULL ? p->title : p->url;
}

/* Show this in the page. New: it's not a step back, nor a reload. */
static void
show(struct page *p, const char *url, char *text, size_t len, bool plain,
    bool secure, bool posted, bool new)
{
	const char *hash_at = strchr(url, '#');
	char *copy = xstrdup(url);

	if (new)
		past_leave(p);
	free(p->url);
	p->url = copy;
	p->secure = secure;
	free(p->want);
	p->want = hash_at != NULL ? xstrdup(copy + (hash_at - url) + 1) :
	    NULL;
	if (new || p->npast == 0)
		past_add(p, text, len, plain, posted);
	else {
		struct past *q = &p->past[p->at];

		if (q->text != text) {	/* it was reloaded */
			free(q->text);
			q->text = xstrndup(text, len);
			q->len = len;
			q->plain = plain;
			q->secure = secure;
		}
	}
	doc_set(p, text, len, plain);
	p->past[p->at].doc_id = p->doc_id;
	if (!starts(p->url, "about:")) {
		visit(p->url);
		if (about.visited != NULL && !posted)
			about.visited(p->url, page_title(p));
	}
}

static void
say_error(struct page *p, const char *url, const char *why, bool new)
{
	struct buf b = { 0 };
	const char *s;

	buf_str(&b, "<!doctype html><meta name=color-scheme content='light "
	    "dark'><title>Can't be shown</title><style>body{max-width:34em;"
	    "margin:12vh auto;padding:0 1em;line-height:1.5}h1{font-size:"
	    "1.5em}code{overflow-wrap:anywhere}</style><h1>This page can't be "
	    "shown</h1><p>");
	for (s = why; *s != '\0'; s++)
		if (*s == '<')
			buf_str(&b, "&lt;");
		else if (*s == '&')
			buf_str(&b, "&amp;");
		else
			buf_char(&b, *s);
	buf_str(&b, "<p><code>");
	for (s = url; *s != '\0'; s++)
		if (*s == '<')
			buf_str(&b, "&lt;");
		else if (*s == '&')
			buf_str(&b, "&amp;");
		else
			buf_char(&b, *s);
	buf_str(&b, "</code>");
	show(p, url, b.p, b.n, false, false, false, new);
}

void
page_stop(struct page *p)
{
	if (p->loading != NULL) {
		p->loading->who = NULL;
		net_stop(p->loading);
		p->loading = NULL;
	}
	free(p->going);
	p->going = NULL;
	p->step = 0;
	p->again = p->replace = false;
	p->refresh_at = 0;
}

struct request *
page_given(const char *url, const char *path)
{
	struct request *r = xcalloc(1, sizeof(*r));
	const char *dot = strrchr(path, '.');
	char part[8192];
	FILE *f = fopen(path, "rb");
	size_t n;

	r->url = xstrdup(url);
	r->status = 200;
	r->type = xstrdup(dot == NULL ? "text/plain" : starts(dot, ".htm") ||
	    same(dot, ".xhtml") ? "text/html" : same(dot, ".png") || same(dot,
	    ".jpg") || same(dot, ".jpeg") || same(dot, ".gif") || same(dot,
	    ".svg") || same(dot, ".webp") ? "image/any" : "text/plain");
	while (f != NULL && r->data.n < 64 * 1024 * 1024 && (n = fread(part, 1,
	    sizeof(part), f)) > 0)
		buf_add(&r->data, part, n);
	if (f != NULL)
		fclose(f);
	return r;
}

static void got_page(struct page *p, struct request *r);

static void
load(struct page *p, const char *url, char *body, size_t len,
    const char *type, bool linked)
{
	struct request *r = xcalloc(1, sizeof(*r));

	r->url = xstrdup(url);
	if (linked && !starts(p->url, "about:"))
		r->referrer = xstrdup(p->url);
	r->body = body;
	r->body_len = len;
	r->body_type = type != NULL ? xstrdup(type) : NULL;
	r->who = p;
	p->loading = r;
	p->going = xstrdup(url);
	net_ask(r);
}

void
page_go(struct page *p, const char *to, char *body, size_t len,
    const char *type, bool linked)
{
	char *url = xstrdup(to), *text;	/* it may be the page's own */
	const char *h;

	if (linked && !may(p->url, url)) {
		free(body);
		free(url);
		return;
	}
	h = strchr(url, '#');
	if (body == NULL && h != NULL && linked && p->doc != NULL &&
	    url_same_page(p->url, url)) {
		/* Only another place on the same page */
		char *t = p->text != NULL && p->npast > 0 && p->past[p->at].text
		    != NULL ? xstrndup(p->past[p->at].text,
		    p->past[p->at].len) : NULL;

		past_leave(p);
		free(p->url);
		p->url = xstrdup(url);
		if (t != NULL)
			past_add(p, t, p->past[p->at].len, p->plain, false);
		else
			past_add(p, "", 0, p->plain, false);
		if (t == NULL) {
			free(p->past[p->at].text);
			p->past[p->at].text = NULL;
		}
		free(t);
		free(p->doc->url);
		p->doc->url = xstrdup(p->url);
		p->need_style = true;		/* :target */
		page_to(p, h + 1);
		visit(p->url);
		if (p->world != NULL)
			world_popped(p->world, NULL, NULL);
		free(url);
		return;
	}
	page_stop(p);
	p->refreshed = 0;
	if (starts(url, "about:")) {
		free(body);
		text = about.make != NULL ? about.make(url) : NULL;
		if (text == NULL)
			text = xstrdup("");
		show(p, url, text, strlen(text), false, false, false, true);
	} else if (about.given != NULL && !linked && strcmp(url,
	    about.given->url) == 0 && !starts(about.given->type, "image/")) {
		free(body);
		got_page(p, about.given);
	} else
		load(p, url, body, len, type, linked);
	free(url);
}

void
page_step(struct page *p, int by)
{
	struct past *q;
	int to = p->at + by;

	if (to < 0 || to >= p->npast)
		return;
	page_stop(p);
	past_leave(p);
	q = &p->past[to];
	if (q->doc_id == p->doc_id && p->doc != NULL && q->doc_id != 0) {
		/* Another place in the same document */
		char *was = p->url;

		p->at = to;
		p->url = xstrdup(q->url);
		free(p->doc->url);
		p->doc->url = xstrdup(q->url);
		p->need_style = true;
		if (p->world != NULL)
			world_popped(p->world, q->state != NULL ? q->state :
			    "", was);
		page_scroll(p, p->past[p->at].x, p->past[p->at].y);
		free(was);
		return;
	}
	if (starts(q->url, "about:")) {
		char *t = about.make != NULL ? about.make(q->url) : NULL;

		p->at = to;
		if (t == NULL)
			t = xstrdup("");
		show(p, q->url, t, strlen(t), false, false, false, false);
	} else if (q->text != NULL) {
		p->at = to;
		show(p, q->url, xstrndup(q->text, q->len), q->len, q->plain,
		    q->secure, q->posted, false);
	} else {
		p->step = by;
		load(p, q->url, NULL, 0, NULL, false);
		return;
	}
	free(p->want);			/* where it was is better */
	p->want = NULL;
	p->x = p->past[p->at].x;
	p->y = p->past[p->at].y;
}

void
page_reload(struct page *p)
{
	int i;

	if (p->npast == 0)
		return;
	page_stop(p);
	if (starts(p->url, "about:")) {
		char *t = about.make != NULL ? about.make(p->url) : NULL;
		char *url = xstrdup(p->url);

		if (t == NULL)
			t = xstrdup("");
		show(p, url, t, strlen(t), false, false, false, false);
		free(url);
		return;
	}
	/* Pictures that failed get another chance. */
	for (i = 0; i < p->nused; i++)
		p->used[i]->failed = false;
	p->again = true;
	past_leave(p);
	load(p, p->url, NULL, 0, NULL, false);
}

bool
page_files(const struct page *p)
{
	int i;

	for (i = 0; i < p->nused; i++)
		if (p->used[i]->loading)
			return true;
	return false;
}

bool
page_busy(const struct page *p)
{
	if (p->loading != NULL || page_files(p))
		return true;
	return p->world != NULL && world_loading(p->world);
}

/* The page itself came. */
static void
got_page(struct page *p, struct request *r)
{
	bool new = p->step == 0 && !p->again && !p->replace;
	const char *type = r->type != NULL ? r->type : "";
	const char *url = r->final != NULL ? r->final : r->url;
	float x = p->x, y = p->y;
	bool again = p->again;
	char *text;
	size_t len;

	p->loading = NULL;
	free(p->going);
	p->going = NULL;
	if (p->step != 0) {
		p->at += p->step;
		x = p->past[p->at].x;
		y = p->past[p->at].y;
		again = true;
		p->step = 0;
	}
	p->again = p->replace = false;
	if (r->error != NULL && r->data.n == 0) {
		say_error(p, url, r->error, new);
		return;
	}
	if (r->status >= 400 && r->data.n == 0) {
		char why[80];

		snprintf(why, sizeof(why), "The server answered with error %d "
		    "and nothing else.", r->status);
		say_error(p, url, why, new);
		return;
	}
	if (r->save) {
		if (about.save != NULL)
			about.save(r);
		return;
	}
	if (starts(type, "image/")) {
		struct buf b = { 0 };
		struct buf link = { 0 };

		url_escape(&link, url, strlen(url), false);
		buf_printf(&b, "<!doctype html><title>Picture</title><style>"
		    "body{margin:0;background:#222;text-align:center}img{"
		    "max-width:100%%}</style><img src=\"%s\">", link.p);
		buf_free(&link);
		show(p, url, b.p, b.n, false, r->secure, false, new);
	} else {
		bool plain = !(strstr(type, "html") != NULL || strstr(type,
		    "xml") != NULL || (*type == '\0' && r->data.n > 0 &&
		    find_in(r->data.p, "<html") != NULL));

		buf_add(&r->data, "", 0);
		text = html_utf8(r->data.p, r->data.n, r->charset, &len);
		show(p, url, text, len, plain, r->secure, r->body != NULL,
		    new);
		if (r->refresh != NULL)
			refresh_read(p, r->refresh);
	}
	if (again) {
		p->x = x;
		p->y = y;
	}
}

static void
got_entry(struct entry *e, struct request *r, struct page *const *all, int n)
{
	int i, k;
	bool ok = r->error == NULL && r->status < 400;

	e->loading = false;
	if (e->css) {
		/* Strictly it has to be text/css; errors come as HTML. */
		if (r->type != NULL && strstr(r->type, "html") != NULL)
			ok = false;
		buf_add(&r->data, "", 0);
		if (ok) {
			e->text = html_utf8(r->data.p, r->data.n, r->charset !=
			    NULL ? r->charset : "utf-8", &e->len);
			e->base = xstrdup(r->final != NULL ? r->final :
			    r->url);
			e->size = e->len;
		} else {
			e->text = xstrdup("");
			e->base = xstrdup(e->url);
			e->failed = true;
		}
	} else {
		e->pic = r->pic;
		r->pic = NULL;
		e->base = xstrdup(r->final != NULL ? r->final : r->url);
		e->failed = e->pic == NULL;
		if (e->pic != NULL)
			e->size = e->pic->svg != NULL ? 10000 : (size_t)
			    e->pic->w * (size_t)e->pic->h * 4 *
			    (size_t)e->pic->frames;
	}
	entries_size += e->size;
	for (i = 0; i < n; i++) {
		struct page *p = all[i];
		struct node *d;
		bool uses = false;

		for (k = 0; k < p->nused; k++)
			uses = uses || p->used[k] == e;
		if (!uses || p->doc == NULL)
			continue;
		if (e->css) {
			int was = p->nslots;

			for (k = 0; k < was; k++)
				if (p->slot[k].entry == e && p->slot[k].sheet ==
				    NULL)
					slot_fill(p, k, e->text, e->len,
					    e->base);
			if (p->world != NULL)
				world_entry(p->world, e);
			for (d = p->doc->root; d != NULL; d = node_next(d,
			    NULL))
				if (d->pic_other != NULL && strcmp(
				    d->pic_other, e->url) == 0 && d->style !=
				    NULL) {
					svg_colors(d);
					p->need_draw = true;
				}
			continue;
		}
		p->need_draw = true;
		for (d = p->doc->root; d != NULL; d = node_next(d, NULL)) {
			const struct style *st = d->style;
			const char *alt;

			if (d->pic_url == NULL || strcmp(d->pic_url, e->url) !=
			    0)
				continue;
			d->pic = e->pic;
			d->pic_failed = e->failed;
			alt = node_attr(d, "alt");
			/* Nothing moves if its size was known. But unless both
			 * sides were given, its text has stood in for it, and
			 * has to go. */
			if (st == NULL || !len_is(st->width) || (!len_is(
			    st->height) && (st->ratio == 0 || (alt != NULL &&
			    *alt != '\0'))) || e->failed)
				p->need_layout = true;
		}
	}
}

void
page_got(struct request *r, struct page *const *all, int n)
{
	if (r->who == NULL)
		;				/* nobody waits any more */
	else if (r->what == WHAT_ASK)
		world_fetched(r);
	else if (r->what == WHAT_PAGE)
		got_page(r->who, r);
	else
		got_entry(r->who, r, all, n);
}

/* ---- Style and layout ---- */

/* Where the sheets are in the page now */
static void
sheets_sort(struct page *p)
{
	struct node *n;
	int i, k = 0;

	for (i = 0; i < p->nslots; i++)
		p->slot[i].order = i;
	for (n = p->doc->root; n != NULL && p->world != NULL; n = node_next(n,
	    NULL))
		if (n->tag == TAG_style || n->tag == TAG_link)
			for (i = 0; i < p->nslots; i++)
				if (p->slot[i].node == n && p->slot[i].parent
				    == -1)
					p->slot[i].order = k++;
}

static void
sheets_in_order(const struct page *p, int parent, struct sheet **out, int *n)
{
	int i, k;

	if (parent == -1) {
		for (k = 0; k < p->nslots; k++)
			for (i = 0; i < p->nslots; i++)
				if (p->slot[i].parent == -1 &&
				    p->slot[i].order == k) {
					sheets_in_order(p, i, out, n);
					if (p->slot[i].sheet != NULL)
						out[(*n)++] = p->slot[i].sheet;
				}
		return;
	}
	for (i = 0; i < p->nslots; i++)
		if (p->slot[i].parent == parent) {
			sheets_in_order(p, i, out, n);
			if (p->slot[i].sheet != NULL)
				out[(*n)++] = p->slot[i].sheet;
		}
}

static void
background_want(struct page *p, const struct style *st)
{
	int i;

	for (i = 0; st != NULL && i < st->nback; i++) {
		const char *image = st->back[i].image;
		char *url = image != NULL ? css_url((struct span){ image,
		    strlen(image) }) : NULL;

		if (url != NULL && may(p->url, url))
			entry_use(p, url, false);
		free(url);
	}
}

static void
style(struct page *p)
{
	struct sheet **s = xmalloc(sizeof(*s) * (size_t)(p->nslots + 1));
	struct node *n;
	int k = 0;
	struct arena old = p->styles;	/* to see what's different */

	layout_free(p->layout);
	p->layout = NULL;
	if (p->moves == NULL)
		p->moves = motions_new();
	motions_time(p->moves, now_ms());
	memset(&p->styles, 0, sizeof(p->styles));
	sheets_sort(p);
	sheets_in_order(p, -1, s, &k);
	p->around = (struct surround){ p->w, p->h, p->zoom, about.dark };
	css_style(p->doc, s, k, &p->around, &p->styles, p->moves, page_was);
	arena_free(&old);
	p->dark = css_dark(p->doc);
	free(s);
	for (n = p->doc->root; n != NULL; n = node_next(n, NULL)) {
		/* A picture in the page is colored by its style sheets. */
		if (n->tag == TAG_svg && n->pic_own && n->style != NULL &&
		    n->style->display != W_none)
			svg_colors(n);
		/* Not for what can't be seen */
		if (n->style != NULL && n->style->display == W_none)
			continue;
		background_want(p, n->style);
		background_want(p, n->before);
		background_want(p, n->after);
	}
}

struct sight
page_sight(struct page *p)
{
	if (p->stale)
		page_flush(p, true);
	return (struct sight){ .l = p->layout, .d = p->doc, .x = p->x, .y =
	    p->y, .focus = p->focus, .dark = p->dark, .accent = about.accent,
	    .zoom = p->zoom, .now = now_ms(), .picture = picture_for };
}

/* What sticks somewhere goes along when the page is scrolled. */
static void
keep_up(struct page *p)
{
	struct layout *l = p->layout;

	if (l == NULL || (l->x == p->x && l->y == p->y))
		return;
	l->x = p->x;
	l->y = p->y;
	if (l->sticks)
		layout_items(l, p->w, p->h);
}

void
page_scroll(struct page *p, float x, float y)
{
	float most_x, most_y;

	if (p->layout == NULL)
		return;
	most_x = fmaxf(p->layout->w - p->w, 0);
	most_y = fmaxf(p->layout->h - p->h, 0);
	x = roundf(fminf(fmaxf(x, 0), most_x));
	y = roundf(fminf(fmaxf(y, 0), most_y));
	if (x == p->x && y == p->y)
		return;
	p->x = x;
	p->y = y;
	p->need_draw = p->laid = p->scrolled = true;
	keep_up(p);
}

void
page_to(struct page *p, const char *frag)
{
	char *name;
	struct node *n, *hit = NULL;
	const char *v;
	float x, y;

	if (p->doc == NULL || p->layout == NULL) {
		if (frag != p->want) {
			free(p->want);
			p->want = xstrdup(frag);
		}
		return;
	}
	name = url_unescape(frag, strlen(frag), NULL);
	for (n = p->doc->root; n != NULL && hit == NULL; n = node_next(n,
	    NULL))
		if ((n->id != NULL && strcmp(n->id, name) == 0) || (n->tag ==
		    TAG_a && (v = node_attr(n, "name")) != NULL && strcmp(v,
		    name) == 0))
			hit = n;
	if (hit != NULL && layout_where(hit, &x, &y))
		page_scroll(p, p->x, y);
	else if (*name == '\0' || same(name, "top"))
		page_scroll(p, 0, 0);
	free(name);
}

/* Without waiting for anything */
void
page_flush(struct page *p, bool layout)
{
	if (p->doc == NULL || (!p->need_style && !p->need_layout && p->layout !=
	    NULL))
		return;
	if (p->need_style || (p->layout == NULL && !p->need_layout)) {
		style(p);
		p->need_style = false;
		p->need_layout = p->stale = true;
	}
	if (!layout || !p->need_layout)
		return;
	layout_free(p->layout);
	thing_zoom = p->zoom;
	layout_all = p->world != NULL;
	p->layout = layout_make(p->doc, p->w, p->h, p->zoom, thing_size);
	keep_up(p);
	p->need_layout = p->stale = false;
	p->need_draw = p->laid = true;
	p->selected = false;
	free(p->found);
	p->found = NULL;
	p->nfound = 0;
}

/* What moves is somewhere else by now. */
void
page_moves(struct page *p, int64_t now)
{
	if (p->moves == NULL || p->need_style)
		return;
	switch (motions_tick(p->moves, now, &p->around, svg_colors)) {
	case MOVES_NOTHING:
		break;
	case MOVES_LOOK:
		if (!p->need_layout && p->layout != NULL)
			layout_items(p->layout, p->w, p->h);
		p->need_draw = p->laid = true;
		break;
	case MOVES_PLACE:
		p->need_layout = p->soon = true;
		break;
	case MOVES_STYLE:
		p->need_style = p->soon = true;
		break;
	}
}

bool
page_ready(struct page *p, int64_t now)
{
	int i;
	bool waits = false, drawn;

	if (p->world != NULL)
		world_work(p->world, now);
	now = now_ms();
	drawn = p->need_draw;
	if (p->refresh_at != 0 && now >= p->refresh_at && p->loading ==
	    NULL) {
		char *url = p->refresh_url;
		int times = p->refreshed + 1;

		p->refresh_at = 0;
		p->refresh_url = NULL;
		if (url_same_page(url, p->url))
			page_reload(p);
		else
			page_go(p, url, NULL, 0, NULL, true);
		p->refreshed = times;
		free(url);
	}
	p->need_draw = false;
	if (p->moves != NULL && !p->need_style) {
		int64_t t = motions_when(p->moves, now);

		if (t > 0 && t <= now) {
			page_moves(p, now);
			drawn = drawn || p->need_draw;
			p->need_draw = false;
		}
	}
	if (p->doc == NULL || (!p->need_style && !p->need_layout))
		return drawn;
	/* Wait for the style sheets, but not forever. */
	for (i = 0; i < p->nslots; i++)
		waits = waits || (p->slot[i].entry != NULL &&
		    p->slot[i].entry->loading);
	if (waits && !p->shown && now - p->since < CSS_WAIT) {
		p->later = p->since + CSS_WAIT;
		return drawn;
	}
	/* Pictures come one after the other: not a new layout for each. What
	 * scripts do is wanted at once. */
	if (p->shown && p->later > now && (!p->soon || p->cost > 100))
		return drawn;
	now = now_ms();
	page_flush(p, true);
	p->cost = (int)(now_ms() - now);
	p->soon = false;
	p->shown = true;
	p->later = now + (now_ms() - now) * 4 + 100;
	i = (int)p->y;
	p->x = fminf(p->x, fmaxf(p->layout->w - p->w, 0));
	p->y = fminf(p->y, fmaxf(p->layout->h - p->h, 0));
	if (p->want != NULL) {
		page_to(p, p->want);
		if (!page_busy(p)) {
			free(p->want);
			p->want = NULL;
		}
	} else if ((float)i > p->y && page_busy(p))
		p->y = (float)i;	/* it still grows */
	p->need_draw = false;
	return true;
}

int64_t
page_when(const struct page *p)
{
	int64_t t = 0;

	if (p->doc != NULL && (p->need_style || p->need_layout))
		t = p->later > 0 && !(p->soon && p->shown && p->cost <= 100) ?
		    p->later : 1;
	if (p->next > 0 && (t == 0 || p->next < t))
		t = p->next;
	if (p->refresh_at > 0 && (t == 0 || p->refresh_at < t))
		t = p->refresh_at;
	if (p->moves != NULL && !p->need_style) {
		int64_t s = motions_when(p->moves, now_ms());

		if (s > 0 && (t == 0 || s < t))
			t = s;
	}
	if (p->world != NULL) {
		int64_t s = world_when(p->world);

		if (s > 0 && (t == 0 || s < t))
			t = s;
	}
	return t;
}

void
page_size(struct page *p, float w, float h, float zoom)
{
	float at = p->layout != NULL && p->layout->h > 0 ? p->y /
	    p->layout->h : 0;

	if (p->w == w && p->h == h && p->zoom == zoom)
		return;
	p->need_style = p->resized = true;	/* media queries, and vw */
	p->w = w;
	p->h = h;
	if (zoom != p->zoom || at > 0) {
		p->zoom = zoom;
		p->later = 0;
		page_ready(p, now_ms());
		if (p->layout != NULL)
			page_scroll(p, p->x, at * p->layout->h);
		p->need_draw = true;
	}
	p->later = 0;
}

void
page_draw(struct page *p, struct image *im, bool cursor, bool focused)
{
	struct sight s = page_sight(p);
	struct range *g = xmalloc(sizeof(*g) * (size_t)(p->nfound + 1));
	int n = 0, i;

	keep_up(p);
	for (i = 0; i < p->nfound; i++) {
		g[n] = p->found[i];
		g[n++].color = i == p->found_at ? 0xd0ff9a2e : 0x80ffd84a;
	}
	if (p->selected) {
		bool turned = p->sel_b.text < p->sel_a.text ||
		    (p->sel_b.text == p->sel_a.text && p->sel_b.at <
		    p->sel_a.at);

		g[n].a = turned ? p->sel_b : p->sel_a;
		g[n].b = turned ? p->sel_a : p->sel_b;
		g[n++].color = (about.accent & 0xffffff) | 0x60000000;
	}
	s.range = g;
	s.nranges = n;
	s.cursor = cursor;
	if (!focused)
		s.focus = NULL;
	paint(im, &s);
	p->next = s.next;
	free(g);
}

/* ---- Looking for words ---- */

void
page_find(struct page *p, const char *what)
{
	struct buf all = { 0 };
	struct { int text, at; } *map = NULL;
	size_t room = 0, i, n = strlen(what);
	const struct item *was = NULL;
	int k;

	free(p->found);
	p->found = NULL;
	p->nfound = 0;
	p->need_draw = true;
	if (n == 0 || p->layout == NULL)
		return;
	/* All the text, and where each byte is from */
	for (k = 0; k < p->layout->nitems; k++) {
		const struct item *t = &p->layout->items[k];
		const char *s;

		if (t->kind != ITEM_TEXT)
			continue;
		s = t->piece->box->text + t->piece->start;
		if (all.n + (size_t)t->piece->len + 2 > room) {
			room = (all.n + (size_t)t->piece->len + 2) * 2;
			map = xrealloc(map, sizeof(*map) * room);
		}
		if (was != NULL && (t->y > was->y + 1 || t->x > was->x + was->w
		    + 1)) {
			map[all.n].text = was->text_order;
			map[all.n].at = was->piece->len;
			buf_char(&all, was->box == t->box ? ' ' : '\n');
		}
		for (i = 0; i < (size_t)t->piece->len; i++) {
			map[all.n].text = t->text_order;
			map[all.n].at = (int)i;
			buf_char(&all, s[i]);
		}
		was = t;
	}
	for (i = 0; all.n >= n && i <= all.n - n && p->nfound < 5000; i++) {
		size_t j;

		for (j = 0; j < n && lower(all.p[i + j]) == lower(what[j]);
		    j++)
			;
		if (j < n)
			continue;
		if (p->nfound % 64 == 0)
			p->found = xrealloc(p->found, sizeof(*p->found) *
			    (size_t)(p->nfound + 64));
		p->found[p->nfound].a = (struct spot){ map[i].text,
		    map[i].at };
		p->found[p->nfound++].b = (struct spot){ map[i + n - 1].text,
		    map[i + n - 1].at + 1 };
		i += n - 1;
	}
	free(map);
	buf_free(&all);
	/* The first one that's below the top of the window */
	p->found_at = 0;
	for (k = 0; k < p->nfound; k++) {
		const struct item *t = item_of_text(p->layout,
		    p->found[k].a.text);

		if (t != NULL && t->y >= p->y) {
			p->found_at = k;
			break;
		}
	}
	page_found(p, 0);
}

void
page_found(struct page *p, int by)
{
	const struct item *t;

	if (p->nfound == 0)
		return;
	p->found_at = (p->found_at + by + p->nfound) % p->nfound;
	t = item_of_text(p->layout, p->found[p->found_at].a.text);
	p->need_draw = true;
	if (t == NULL || t->fixed)
		return;
	if (t->y < p->y || t->y + t->h > p->y + p->h - 50)
		page_scroll(p, p->x, t->y - p->h / 3);
}

void
page_show(struct page *p, const struct node *n)
{
	float x, y;

	if (!layout_where(n, &x, &y))
		return;
	if (y < p->y || y + 40 > p->y + p->h)
		page_scroll(p, p->x, y - p->h / 3);
}

/* ---- Links and forms ---- */

char *
page_link(const struct page *p, const struct node *n)
{
	const char *href;

	for (; n != NULL; n = n->parent) {
		if (n->tag == TAG_iframe || n->tag == TAG_embed)
			href = node_attr(n, "src");
		else if (n->tag == TAG_a || n->tag == TAG_area)
			href = node_attr(n, "href");
		else
			continue;
		if (href != NULL && !starts(href, "javascript:"))
			return url_join(p->doc->base, href);
	}
	return NULL;
}

bool
page_send(struct page *p, struct node *form, struct node *button, char **url,
    char **body, size_t *len, char **type)
{
	const char *action = NULL, *method = NULL, *enc = NULL;
	struct buf data = { 0 };
	bool post, files;

	if (button != NULL) {
		action = node_attr(button, "formaction");
		method = node_attr(button, "formmethod");
		enc = node_attr(button, "formenctype");
	}
	if (action == NULL)
		action = node_attr(form, "action");
	if (method == NULL)
		method = node_attr(form, "method");
	if (enc == NULL)
		enc = node_attr(form, "enctype");
	*url = action == NULL || *action == '\0' ? xstrdup(p->url) :
	    url_join(p->doc->base, action);
	*body = NULL;
	*len = 0;
	*type = NULL;
	if (*url == NULL || starts(*url, "mailto:")) {
		free(*url);
		*url = NULL;
		return false;
	}
	post = method != NULL && same(method, "post");
	files = post && enc != NULL && starts(enc, "multipart/");
	if (files) {
		static const char line[] = "----bryBrowser7d1f0a5c3e9b2846";

		form_data(form, p->doc, button, true, line, &data);
		*type = xprintf("multipart/form-data; boundary=%s", line);
	} else {
		form_data(form, p->doc, button, false, NULL, &data);
		if (post)
			*type = xstrdup("application/x-www-form-urlencoded");
	}
	if (post) {
		*body = data.p;
		*len = data.n;
		return true;
	}
	/* The data takes the place of what's after the ? */
	(*url)[strcspn(*url, "?#")] = '\0';
	{
		char *whole = xprintf("%s?%s", *url, data.p);

		free(*url);
		*url = whole;
	}
	buf_free(&data);
	return true;
}

/* ---- For the page's scripts ---- */

bool
page_may(const struct page *p, const char *url)
{
	/* Scripts from an open connection could be anybody's. */
	if (starts(p->url, "https:") && starts(url, "http:"))
		return false;
	return may(p->url, url);
}

struct entry *
page_text(struct page *p, const char *url)
{
	return entry_use(p, url, true);
}

const struct style *
page_style(struct page *p, struct node *n)
{
	page_flush(p, false);
	return n->style;
}

bool
page_where(const struct page *p, const struct node *n, float *x, float *y)
{
	bool fixed;
	float r[4];

	if (p->layout == NULL || !layout_rect(n, r, &fixed))
		return false;
	*x = r[0];
	*y = r[1];
	if (!fixed) {
		*x -= p->x;
		*y -= p->y;
	}
	return true;
}

void
page_scroll_in(struct page *p, struct node *n, float x, float y)
{
	const struct box *b = n->box;

	if (b == NULL || p->layout == NULL || (b->style->overflow_x ==
	    W_visible && b->style->overflow_y == W_visible))
		return;
	x = roundf(fminf(fmaxf(x, 0), fmaxf(b->full_w - b->w, 0)));
	y = roundf(fminf(fmaxf(y, 0), fmaxf(b->full_h - b->h, 0)));
	if (x == n->scroll_x && y == n->scroll_y)
		return;
	n->scroll_x = x;
	n->scroll_y = y;
	p->laid = true;
	layout_items(p->layout, p->w, p->h);
	p->need_draw = true;
	p->scrolled_in = n;
}

static int
slot_of(const struct page *p, const struct node *n)
{
	int i;

	for (i = 0; i < p->nslots; i++)
		if (p->slot[i].node == n && p->slot[i].parent == -1)
			return i;
	return -1;
}

static bool
in_page(const struct page *p, const struct node *n)
{
	while (n->parent != NULL || n->host != NULL)
		n = n->parent != NULL ? n->parent : n->host;
	return n == p->doc->root;
}

void
page_sheet(struct page *p, struct node *n)
{
	int i = slot_of(p, n);

	if (i >= 0)
		slot_drop(p, i);
	if (n->space != SPACE_HTML || !in_page(p, n))
		return;
	if (n->tag == TAG_link)
		link_in(p, n);
	else
		style_in(p, n);
}

/* Scripts can say what's in a sheet without changing its text. */
void
page_sheet_text(struct page *p, struct node *n, const char *text)
{
	int i = slot_of(p, n), k;

	if (i < 0)
		return;
	for (k = 0; k < p->nslots; k++)
		if (p->slot[k].parent == i)
			slot_drop(p, k);
	css_free(p->slot[i].sheet);
	p->slot[i].sheet = NULL;
	free(p->slot[i].own);
	p->slot[i].own = xstrdup(text);
	slot_fill(p, i, text, strlen(text), p->slot[i].entry != NULL &&
	    p->slot[i].entry->base != NULL ? p->slot[i].entry->base :
	    p->doc->base);
}

const char *
page_sheet_said(const struct page *p, const struct node *n)
{
	int i = slot_of(p, n);

	if (i < 0)
		return NULL;
	return p->slot[i].own != NULL ? p->slot[i].own : p->slot[i].entry !=
	    NULL ? p->slot[i].entry->text : NULL;
}

/* An <svg> is drawn from its text: write it down again. */
void
page_svg(struct page *p, struct node *n)
{
	struct buf b = { 0 };

	html_write(n, &b, false);
	n->text = arena_text(&p->doc->arena, b.p, b.n);
	n->text_len = b.n;
	buf_free(&b);
	if (n->pic_own)
		picture_free(n->pic);
	n->pic = NULL;
	n->pic_own = false;
	n->pic_said = NULL;
	n->pic_other = NULL;
	svg_in(p, n);
	p->need_style = true;
}

static void
node_in(struct page *p, struct node *n)
{
	if (n->type != NODE_ELEMENT)
		return;
	if (n->tag == TAG_img && n->pic_url == NULL && !n->pic_failed)
		picture_want(p, n);
	else if (n->tag == TAG_svg && !n->pic_own)
		svg_in(p, n);
	else if (n->tag == TAG_details)
		n->open = node_attr(n, "open") != NULL;
	else if (n->tag == TAG_input && n->pic_url == NULL && field_kind(n) ==
	    FIELD_IMAGE)
		picture_want(p, n);
}

void
page_nodes(struct page *p, struct node *in)
{
	struct node *n;

	for (n = in; n != NULL; n = node_next(n, in))
		node_in(p, n);
}

void
page_gone(struct page *p, struct node *n)
{
	int i;

	if (n == p->focus) {
		p->focus = NULL;
		n->focused = false;
	}
	if (n == p->hover)
		p->hover = NULL;
	if (n == p->pressed)
		p->pressed = NULL;
	if (n->moves && p->moves != NULL)
		motions_gone(p->moves, n);
	if ((n->tag == TAG_style || n->tag == TAG_link) && (i = slot_of(p,
	    n)) >= 0)
		slot_drop(p, i);
}

void
page_retitle(struct page *p)
{
	struct node *n = node_find(p->doc->root, TAG_title);
	struct buf b = { 0 };
	size_t i, k = 0;

	free(p->title);
	p->title = NULL;
	if (n == NULL)
		return;
	buf_add(&b, "", 0);
	node_text(n, &b);
	for (i = 0; i < b.n; i++)
		if (!is_space(b.p[i]))
			b.p[k++] = b.p[i];
		else if (k > 0 && b.p[k - 1] != ' ')
			b.p[k++] = ' ';
	while (k > 0 && b.p[k - 1] == ' ')
		k--;
	b.p[k] = '\0';
	if (k > 0)
		p->title = b.p;
	else
		buf_free(&b);
}

/* What's in a <textarea> or <select> is different. */
void
page_field(struct page *p, struct node *n)
{
	struct node *s = n->tag == TAG_textarea ? n : node_up(n, TAG_select),
	    *o;
	struct field *f;
	bool there = false, several;

	if (s == NULL || s->field == NULL)
		return;
	f = s->field;
	several = node_attr(s, "multiple") != NULL;
	if (s->tag == TAG_textarea) {
		if (!f->changed)
			field_free(s);
		return;
	}
	for (o = option_next(s, NULL); o != NULL; o = option_next(s, o)) {
		there = there || o == f->option;
		if (o->listed ? !o->picked || several : node_attr(o, "selected")
		    == NULL) {
			o->listed = true;
			continue;
		}
		o->listed = there = true;
		o->picked = false;
		option_pick(s, o, true);
	}
	if (!there && several)
		f->option = NULL;	/* it's only the first of them */
	else if (!there)
		field_free(s);
	(void)p;
}

void
page_attr(struct page *p, struct node *n, const char *name, const char *was)
{
	const char *v = node_attr(n, name);
	struct node *s;

	(void)was;
	if (n->space != SPACE_HTML)
		return;
	switch (n->tag) {
	case TAG_img:
		if (strcmp(name, "src") == 0 || strcmp(name, "srcset") == 0) {
			n->pic = NULL;
			n->pic_url = NULL;
			n->pic_failed = false;
			if (v != NULL)
				picture_want(p, n);
		}
		break;
	case TAG_link:
		if (strcmp(name, "href") == 0 || strcmp(name, "rel") == 0 ||
		    strcmp(name, "media") == 0 || strcmp(name, "disabled") ==
		    0)
			page_sheet(p, n);
		break;
	case TAG_style:
		if (strcmp(name, "media") == 0)
			page_sheet(p, n);
		break;
	case TAG_details:
		if (strcmp(name, "open") == 0)
			n->open = v != NULL;
		break;
	case TAG_input:
		if (strcmp(name, "type") == 0 && n->field != NULL) {
			char *text = xstrdup(n->field->edit.text.p != NULL ?
			    n->field->edit.text.p : "");

			field_free(n);
			if (field_kind(n) == FIELD_TEXT)
				edit_set(&field_get(n)->edit, text);
			free(text);
		} else if (n->field != NULL && !n->field->changed && strcmp(
		    name, "value") == 0 && field_kind(n) != FIELD_FILE)
			edit_set(&n->field->edit, v != NULL ? v : "");
		else if (n->field != NULL && strcmp(name, "checked") == 0)
			n->field->checked = v != NULL;
		break;
	case TAG_option:
		s = node_up(n, TAG_select);
		if (s != NULL && s->field != NULL && strcmp(name, "selected") ==
		    0) {
			option_pick(s, n, v != NULL);
		}
		break;
	default:
		break;
	}
}

struct entry *
page_picture(const struct page *p, const struct node *n)
{
	(void)p;
	return n->pic_url != NULL ? entry_get(n->pic_url, false) : NULL;
}

void
page_wait(struct page *p, struct node *n, struct entry *e)
{
	int i;

	for (i = 0; i < p->nwaits; i++)
		if (p->waits[i].node == n) {
			p->waits[i].entry = e;
			return;
		}
	if (p->nwaits == p->waits_room) {
		p->waits_room = p->waits_room > 0 ? p->waits_room * 2 : 16;
		p->waits = xrealloc(p->waits, sizeof(*p->waits) *
		    (size_t)p->waits_room);
	}
	p->waits[p->nwaits++] = (struct waiting){ n, e };
}

struct node *
page_came(struct page *p, bool *failed)
{
	int i;

	for (i = 0; i < p->nwaits; i++) {
		struct waiting w = p->waits[i];

		if (w.entry->loading)
			continue;
		memmove(p->waits + i, p->waits + i + 1, sizeof(*p->waits) *
		    (size_t)(p->nwaits - i - 1));
		p->nwaits--;
		*failed = w.entry->failed;
		if (!w.entry->css) {
			if (w.node->pic == NULL && w.entry->pic != NULL)
				p->need_layout = true;
			w.node->pic = w.entry->pic;
			w.node->pic_failed = w.entry->failed;
		}
		return w.node;
	}
	return NULL;
}

bool
page_rushed(const struct page *p)
{
	int i;

	for (i = 0; i < p->nslots; i++)
		if (p->slot[i].entry != NULL && p->slot[i].entry->loading &&
		    p->slot[i].sheet == NULL)
			return now_ms() - p->since < CSS_WAIT;
	return false;
}

void
page_push(struct page *p, const char *url, const char *state, bool replace)
{
	struct past *q;

	if (p->npast == 0)
		return;
	past_leave(p);
	q = &p->past[p->at];
	free(p->url);
	p->url = xstrdup(url);
	free(p->doc->url);
	p->doc->url = xstrdup(url);
	if (!replace) {
		/* The same page's text again could be another page, going by
		 * the address: ask for it if it's needed. */
		past_add(p, "", 0, p->plain, false);
		q = &p->past[p->at];
		free(q->text);
		q->text = NULL;
	} else {
		free(q->url);
		q->url = xstrdup(url);
	}
	free(q->state);
	q->state = xstrdup(state);
	p->need_style = true;
	visit(url);
}

/* Make the styles again if there are rules for that. */
static void
cares(struct page *p, const struct node *was, const struct node *is, char what)
{
	struct sheet **s = xmalloc(sizeof(*s) * (size_t)(p->nslots + 1));
	const struct node *n, *other;
	int k = 0, i, round;

	sheets_in_order(p, -1, s, &k);
	for (round = 0; round < 2; round++)
		for (n = round == 0 ? was : is; n != NULL; n = n->parent) {
			/* Is it the same for this one as before? */
			for (other = round == 0 ? is : was; other != NULL &&
			    other != n; other = other->parent)
				;
			if (other != NULL)
				break;
			for (i = 0; n->type == NODE_ELEMENT && i < k; i++)
				if (css_cares(s[i], n, what)) {
					p->need_style = p->soon = true;
					free(s);
					return;
				}
			if (what == 'f')
				break;
		}
	free(s);
}

void
page_focus(struct page *p, struct node *n)
{
	struct node *was = p->focus;
	struct happening h = { 0 };

	if (was == n)
		return;
	p->focus = n;
	p->need_draw = true;
	if (was != NULL)
		was->focused = false;
	if (n != NULL)
		n->focused = true;
	cares(p, was, n, 'f');
	cares(p, was, n, 'w');
	if (p->world == NULL)
		return;
	if (was != NULL) {
		h.at = was;
		h.other = n;
		if (was->field != NULL && was->field->typed) {
			was->field->typed = false;
			h.type = "change";
			world_event(p->world, &h);
		}
		h.type = "blur";
		world_event(p->world, &h);
	}
	if (n != NULL && p->focus == n) {
		h.at = n;
		h.other = was;
		h.type = "focus";
		world_event(p->world, &h);
	}
}

struct wish *
page_wish(struct page *p, int what, const char *url)
{
	struct wish *w = xcalloc(1, sizeof(*w)), **at;

	w->what = what;
	w->url = url != NULL ? xstrdup(url) : NULL;
	for (at = &p->wish; *at != NULL; at = &(*at)->next)
		;
	*at = w;
	return w;
}

void
page_wishes(struct page *p)
{
	struct wish *w, *all = p->wish;
	int id = p->doc_id;

	p->wish = NULL;
	while ((w = all) != NULL) {
		all = w->next;
		w->next = NULL;
		/* After one that leaves the page, the others are void. */
		if (p->doc_id == id && about.wish != NULL)
			about.wish(p, w);
		wish_free(w);
	}
}

static void
mark_up(struct node *n, bool on, bool press)
{
	for (; n != NULL; n = n->parent != NULL ? n->parent : n->host) {
		if (press)
			n->pressed = on;
		else
			n->hovered = on;
	}
}

void
page_over(struct page *p, struct node *n)
{
	if (p->hover == n)
		return;
	mark_up(p->hover, false, false);
	mark_up(n, true, false);
	cares(p, p->hover, n, 'h');
	p->hover = n;
}

void
page_press(struct page *p, struct node *n)
{
	if (p->pressed == n)
		return;
	mark_up(p->pressed, false, true);
	mark_up(n, true, true);
	cares(p, p->pressed, n, 'a');
	p->pressed = n;
}
