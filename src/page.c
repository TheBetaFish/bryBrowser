/* SPDX-License-Identifier: 0BSD */
#include "world.h"
#include "ads.h"
#include "choose.h"
#include "hands.h"
#include "inner.h"
#include "jsaudio.h"
#include "svgint.h"

#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum {
	CACHE_MOST = 128 * 1024 * 1024,		/* of what isn't in use */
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

void
page_visited(const char *url)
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
	typeface_free(e->font);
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
entry_get(const char *url, int what)
{
	struct entry *e;

	for (e = entries[hash(url) % COUNT(entries)]; e != NULL; e = e->next)
		if (e->what == what && strcmp(e->url, url) == 0)
			return e;
	return NULL;
}

/* The one with this address, asked for if it isn't there */
static struct entry *
entry_use(struct page *p, const char *url, int what)
{
	struct entry *e = entry_get(url, what);
	struct request *r;
	int i;

	if (e == NULL) {
		unsigned h = hash(url) % COUNT(entries);

		e = xcalloc(1, sizeof(*e));
		e->url = xstrdup(url);
		e->what = what;
		e->next = entries[h];
		entries[h] = e;
	}
	if (!e->loading && e->pic == NULL && e->text == NULL &&
	    e->font == NULL && !e->failed) {
		e->loading = true;
		r = xcalloc(1, sizeof(*r));
		r->url = xstrdup(url);
		r->referrer = xstrdup(page_from(p));
		r->picture = what == WHAT_PICTURE;
		r->what = what;
		r->who = e;
		if (about.want != NULL)
			about.want(r);
		else
			net_free(r);		/* it never comes */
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
	struct entry *e = entry_get(url, WHAT_PICTURE);

	return e != NULL ? e->pic : NULL;
}

/* A page that's a file here can use what's in its folder, and further down. */
static bool
beside(const char *from, const char *to)
{
	char *page = url_path(from), *file = url_path(to);
	bool r = page != NULL && file != NULL && hands_beside(page, file);

	free(page);
	free(file);
	return r;
}

/* ---- What the site's own policy says ---- */

const char *
page_nonce(struct page *p, struct node *n)
{
	const char *v = node_attr(n, "nonce");

	if (v != NULL && *v != '\0' && policy_sent(p->policy)) {
		/* Something that got into the page can't read it then, like
		 * script[nonce^=a] in a style sheet. */
		n->nonce = v;
		node_set(p->doc, n, intern("nonce", 5), "");
	}
	return n->nonce != NULL ? n->nonce : v;
}

struct told_of { struct page *p; struct node *n; const struct deed *w; };

static void
refused(void *with, const struct refusal *r)
{
	const struct told_of *t = with;
	struct page *p = t->p;
	struct broken *b, **at;
	uint32_t key = (hash(r->blocked) * 31 + hash(r->rule)) | 1;
	int i, count = 0;

	/* What a style sheet wants is asked for again and again. */
	if (t->n == NULL) {
		for (i = 0; i < COUNT(p->broken_at); i++)
			if (p->broken_at[i] == key)
				return;
		p->broken_at[p->nbroken++ % COUNT(p->broken_at)] = key;
	}
	if (world_talks)
		fprintf(stderr, "%s: %s: %.200s\n", r->only_told ?
		    "the site's policy wouldn't allow" :
		    "the site's policy doesn't allow", r->rule, r->blocked);
	for (at = &p->broken; *at != NULL; at = &(*at)->next)
		if (++count > 200)
			return;
	b = *at = xcalloc(1, sizeof(*b));
	b->node = t->n;
	b->rule = xstrdup(r->rule);
	/* Of these, only what they are */
	if (t->w->what == DUTY_FRAME && !url_same_origin(page_from(p),
	    r->blocked) && starts(r->blocked, "http"))
		b->blocked = url_origin(r->blocked);
	else
		b->blocked = xstrndup(r->blocked, strcspn(r->blocked, starts(
		    r->blocked, "data:") || starts(r->blocked, "blob:") ||
		    starts(r->blocked, "about:") ? ":" : "#"));
	b->policy = xstrdup(r->policy);
	b->sample = r->sample && t->w->text != NULL ? xstrndup(t->w->text,
	    t->w->n < 40 ? t->w->n : 40) : xstrdup("");
	b->only_told = r->only_told;
}

bool
page_lets(struct page *p, struct node *n, struct deed w)
{
	struct told_of t = { p, n, &w };

	if (p->policy == NULL)
		return true;
	if (n != NULL && w.nonce == NULL && (w.what == DUTY_SCRIPT || w.what ==
	    DUTY_STYLE))
		w.nonce = page_nonce(p, n);
	return policy_lets(p->policy, page_from(p), &w, refused, &t);
}

char *
page_join(const struct page *p, const char *link)
{
	char *url = url_join(p->doc->base, link), *safe;

	if (url == NULL || !starts(url, "http:") || !policy_lifts(p->policy))
		return url;
	safe = xprintf("https:%s", url + 5);
	free(url);
	return safe;
}

void
broken_free(struct broken *b)
{
	free(b->rule);
	free(b->blocked);
	free(b->policy);
	free(b->sample);
	free(b);
}

struct broken *
page_broken(struct page *p)
{
	struct broken *b = p->broken;

	if (b != NULL)
		p->broken = b->next;
	return b;
}

/* What the server said, and the page itself in its <head> */
static void
policy_set(struct page *p)
{
	struct node *n;
	const char *v;

	policy_read(&p->policy, p->rules);
	for (n = p->doc->head; n != NULL; n = node_next(n, p->doc->head))
		if (n->tag == TAG_meta && (v = node_attr(n, "http-equiv")) !=
		    NULL && same(v, "content-security-policy") && (v =
		    node_attr(n, "content")) != NULL)
			policy_add(&p->policy, v, strlen(v), false, true);
	if (p->policy == NULL)
		return;
	if (strcmp(p->doc->base, p->doc->url) != 0 && about.kin.base == NULL &&
	    !page_lets(p, NULL, (struct deed){ .what = DUTY_BASE, .url =
	    p->doc->base })) {
		free(p->doc->base);
		p->doc->base = xstrdup(p->doc->url);
	}
	p->doc->no_style_attrs = !policy_lets(p->policy, page_from(p),
	    &(struct deed){ .what = DUTY_STYLE_ATTR }, NULL, NULL);
}

/* Web pages have no business with files here, nor with this program. */
const char *
page_from(const struct page *p)
{
	return about.kin.from != NULL ? about.kin.from : p->url;
}

bool
page_allowed(const char *from, const char *to)
{
	if (starts(to, "data:"))
		return true;
	if (starts(to, "file:"))
		return beside(from, to);
	if (starts(to, "about:"))
		return starts(from, "about:") || strcmp(to, "about:blank") ==
		    0;
	return starts(to, "http:") || starts(to, "https:");
}

bool
page_leads(const char *from, const char *to)
{
	return page_allowed(from, to) || (starts(from, "file:") && starts(to,
	    "file:"));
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

static void effects_drop(struct page *p);

static void
doc_drop(struct page *p)
{
	struct node *n;
	struct wish *w;
	int i;

	struct broken *b;

	world_free(p->world);
	p->world = NULL;
	while ((b = page_broken(p)) != NULL)
		broken_free(b);
	policy_free(p->policy);
	p->policy = NULL;
	p->nbroken = 0;
	memset(p->broken_at, 0, sizeof(p->broken_at));
	effects_drop(p);
	free(p->icon);
	p->icon = NULL;
	inner_free(p);
	while ((w = p->wish) != NULL) {
		p->wish = w->next;
		wish_free(w);
	}
	free(p->waits);
	p->waits = NULL;
	p->scrolled_in = NULL;
	p->scrolled = p->laid = p->soon = p->going.on = false;
	p->wheels = p->wheels_all = false;
	free(p->wheel);
	p->wheel = NULL;
	p->nwheel = 0;
	p->rests = 0;
	p->nwaits = p->waits_room = 0;
	p->doc_id++;
	for (n = p->doc != NULL ? p->doc->root : NULL; n != NULL; n =
	    node_next_all(n, NULL)) {
		field_free(n);
		if (n->pic_own)
			picture_free(n->pic);
	}
	free(p->svgs);
	p->svgs = NULL;
	p->nsvgs = 0;
	for (i = 0; i < p->nslots; i++) {
		css_free(p->slot[i].sheet);
		free(p->slot[i].layer);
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
	typecase_free(p->letters);
	p->letters = NULL;
	seen_free(&p->seen);
	seen_free(&p->seen_top);
	css_free(p->own_faces);
	p->own_faces = NULL;
	css_kept_free(p->styles);
	p->styles = NULL;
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
slot_add(struct page *p, struct entry *e, const char *media, const char *layer,
    int parent)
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
	s->layer = layer != NULL ? xstrdup(layer) : NULL;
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
	css_forget(p->styles);
	css_free(p->slot[i].sheet);
	free(p->slot[i].layer);
	free(p->slot[i].media);
	free(p->slot[i].own);
	memset(&p->slot[i], 0, sizeof(p->slot[i]));
	p->slot[i].parent = -2;
	p->need_style = p->need_all = true;
}

/* Read the sheet that's there now, and ask for what it imports. */
static void
slot_fill(struct page *p, int i, const char *text, size_t len,
    const char *base)
{
	int k, n;

	p->slot[i].sheet = css_parse(text, len, base, p->slot[i].media,
	    p->slot[i].layer);
	p->need_style = p->need_all = true;
	n = css_imports(p->slot[i].sheet);
	for (k = 0; k < n && p->slot[i].deep < 6 && p->nslots < 4000; k++) {
		const char *media, *layer, *link = css_import(p->slot[i].sheet,
		    k, &media, &layer);
		char *url = url_join(base, link);
		struct entry *e;
		int s;

		if (url != NULL && page_allowed(page_from(p), url) &&
		    page_lets(p, NULL, (struct deed){ .what = DUTY_STYLE,
		    .url = url })) {
			e = entry_use(p, url, WHAT_CSS);
			s = slot_add(p, e, media, layer, i);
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
		if (url != NULL && page_allowed(page_from(p), url)) {
			n->pic_other = arena_text(&p->doc->arena, url,
			    strlen(url));
			entry_use(p, url, WHAT_CSS);
		}
		free(url);
		return;
	}
}

/* What the page's style sheets say of something in a picture, where it isn't
 * the same as for what it's in */
static float svg_zoom, svg_wide, svg_high;	/* the viewBox */

static void
svg_look(const struct node *n, struct buf *b)
{
	static const char *const names[] = { [SVG_WIDTH] = "stroke-width",
	    [SVG_FILL_OPACITY] = "fill-opacity", [SVG_STROKE_OPACITY] =
	    "stroke-opacity", [SVG_FILL_RULE] = "fill-rule", [SVG_CAP] =
	    "stroke-linecap", [SVG_JOIN] = "stroke-linejoin", [SVG_DASH] =
	    "stroke-dasharray", [SVG_DASH_AT] = "stroke-dashoffset",
	    [SVG_ANCHOR] = "text-anchor" };
	static const struct style none = { .opacity = 1 };
	const struct style *st = n->style, *up;
	bool top = n->tag == TAG_svg && (n->parent == NULL || n->parent->space
	    != SPACE_SVG);
	int i;

	if (st == NULL || n->space != SPACE_SVG)
		return;
	up = top || n->parent == NULL || n->parent->style == NULL ? &none :
	    n->parent->style;
	/* These two have to come first. */
	if (!top && st->opacity < 1)
		buf_printf(b, "-opacity:%g;", (double)st->opacity);
	if (!top && (st->turns || st->transform != NULL)) {
		double m[16];

		css_matrix(st, svg_wide * svg_zoom, svg_high * svg_zoom, m);
		buf_printf(b, "-turn:matrix(%g %g %g %g %g %g);", m[0], m[1],
		    m[4], m[5], m[12] / (double)svg_zoom, m[13] /
		    (double)svg_zoom);
	}
	if (!top && st->display == W_none)
		buf_str(b, "display:none;");
	if (!top && st->filter != NULL && starts(st->filter, "url("))
		buf_printf(b, "filter:%s;", st->filter);
	if (!top && st->clip_path != NULL && starts(st->clip_path, "url("))
		buf_printf(b, "clip-path:%s;", st->clip_path);
	if (st->svg_fill != up->svg_fill && st->svg_fill != NULL)
		buf_printf(b, "fill:%s;", st->svg_fill);
	if (st->svg_stroke != up->svg_stroke && st->svg_stroke != NULL)
		buf_printf(b, "stroke:%s;", st->svg_stroke);
	for (i = 0; i < SVG_MORE; i++)
		if (st->svg_more[i] != up->svg_more[i] && st->svg_more[i] !=
		    NULL)
			buf_printf(b, "%s:%s;", names[i], st->svg_more[i]);
	if (top)
		return;
	if (st->color != up->color) {
		buf_str(b, "color:");
		color_say(b, st, st->color);
		buf_char(b, ';');
	}
	if (st->font_size != up->font_size)
		buf_printf(b, "font-size:%g;", (double)(st->font_size /
		    svg_zoom));
	if (st->weight != up->weight)
		buf_printf(b, "font-weight:%d;", st->weight);
	if (st->visibility != up->visibility)
		buf_printf(b, "visibility:%s;", st->visibility == W_visible ?
		    "visible" : "hidden");
}

/* The same for all that's in it, as a number. 0 if there's nothing to say */
static uint32_t
svg_looks(const struct node *n)
{
	const struct node *k;
	struct buf b = { 0 };
	uint32_t mix = 2166136261u, i = 0;
	bool any = false;
	size_t at;

	for (k = n->first; k != NULL; k = node_next(k, n), i++) {
		if (k->type != NODE_ELEMENT || k->style == NULL ||
		    k->style == n->style)
			continue;
		b.n = 0;
		svg_look(k, &b);
		if (b.n == 0)
			continue;
		any = true;
		mix = (mix ^ i) * 16777619u;
		for (at = 0; at < b.n; at++)
			mix = (mix ^ (uint8_t)b.p[at]) * 16777619u;
	}
	buf_free(&b);
	return any ? mix | 1 : 0;
}

/* <use href="#plus"> and fill="url(#sky)" can mean something from another <svg>
 * of the page: what they need of it, one after the other */
static void
svg_near(struct page *p, const struct node *n, struct buf *near)
{
	const struct node *had[32], *it, *up;
	const char *text = n->text;
	size_t len = n->text_len, at = 0, k;
	int nhad = 0, i;

	/* What was found may need more. */
	while (nhad < COUNT(had)) {
		const char *q = at < len ? memchr(text + at, '#', len - at) :
		    NULL;

		if (q == NULL) {
			if (text == near->p || near->n == 0)
				return;
			at = 0;
			text = near->p;
			len = near->n;
			continue;
		}
		at = (size_t)(q - text) + 1;
		for (k = at; k < len && text[k] != '"' && text[k] != '\'' &&
		    text[k] != ')' && text[k] != '&' && !is_space(text[k]);
		    k++)
			;
		if (k == at || k >= len || !((q - text >= 6 && starts(q - 6,
		    "href=")) || (q - text >= 4 && starts(q - 4, "url(")) ||
		    (q - text >= 5 && starts(q - 5, "url("))))
			continue;
		it = node_called(p->doc, intern(text + at, k - at));
		for (up = it; up != NULL && up != n; up = up->parent)
			;
		if (it == NULL || up == n)
			continue;
		for (i = 0; i < nhad && had[i] != it; i++)
			;
		if (i < nhad)
			continue;
		had[nhad++] = it;
		k = text == near->p;
		html_write_more(it, near, svg_look);
		if (k) {
			text = near->p;
			len = near->n;
		}
		if (near->n > 1 << 20)
			return;
	}
}

static void
svg_colors(struct page *p, struct node *n)
{
	const char *view = node_attr(n, "viewbox") != NULL ? node_attr(n,
	    "viewbox") : node_attr(n, "viewBox");
	const char *said = NULL;
	struct picture *pic;
	struct entry *e = n->pic_other != NULL ? entry_get(n->pic_other, WHAT_CSS) :
	    NULL;
	struct buf b = { 0 }, near = { 0 }, own = { 0 };
	const char *text = n->text;
	size_t end = n->text_len;
	uint32_t looks;

	svg_zoom = p->zoom > 0 ? p->zoom : 1;
	svg_wide = svg_high = 0;
	if (view == NULL || sscanf(view, "%*f%*[ ,]%*f%*[ ,]%f%*[ ,]%f",
	    &svg_wide, &svg_high) != 2) {
		view = node_attr(n, "width");
		svg_wide = view != NULL ? (float)atof(view) : 0;
		view = node_attr(n, "height");
		svg_high = view != NULL ? (float)atof(view) : 0;
		buf_printf(&b, "-zoom:%.5g;", (double)svg_zoom);
		if (n->style != NULL && n->style->width.word == W_length &&
		    !len_has_pct(n->style->width))
			buf_printf(&b, "-wide:%.5g;", (double)(len_px(
			    n->style->width, 0) / svg_zoom));
		if (n->style != NULL && n->style->height.word == W_length &&
		    !len_has_pct(n->style->height))
			buf_printf(&b, "-high:%.5g;", (double)(len_px(
			    n->style->height, 0) / svg_zoom));
	}
	svg_look(n, &b);
	looks = svg_looks(n);
	if (looks != 0)
		buf_printf(&b, "-looks:%x;", (unsigned)looks);
	/* Only so that it's made anew */
	if (e != NULL && e->text != NULL && *e->text != '\0')
		buf_str(&b, "-other:1;");
	else
		e = NULL;
	svg_near(p, n, &near);
	if (near.n > 0) {
		uint32_t mix = 2166136261u;
		size_t i;

		for (i = 0; i < near.n; i++)
			mix = (mix ^ (uint8_t)near.p[i]) * 16777619u;
		buf_printf(&b, "-near:%x;", (unsigned)mix);
	}
	if (b.n > 0)
		said = intern(b.p, b.n);
	buf_free(&b);
	if (said == n->pic_said) {
		buf_free(&near);
		return;
	}
	if (looks != 0) {
		html_write_more(n, &own, svg_look);
		text = own.p;
		end = own.n;
	}
	/* It's read as if it had been in there. */
	if (near.n > 0) {
		size_t all = end;

		while (end > 0 && !(text[--end] == '<' && starts(text + end,
		    "</svg")))
			;
		if (end > 0) {
			buf_add(&b, text, end);
			buf_str(&b, "<defs>");
			buf_add(&b, near.p, near.n);
			buf_str(&b, "</defs></svg>");
			text = b.p;
			all = b.n;
		}
		end = all;
	}
	buf_free(&near);
	pic = svg_read(text, end, said, e != NULL ? e->text : NULL);
	buf_free(&own);
	buf_free(&b);
	if (pic != NULL) {
		picture_free(n->pic);
		n->pic = pic;
	}
	n->pic_said = said;
}

/* In a <picture>, the first of its sources that fits comes before the image
 * itself: it can be of a newer kind, or meant for small windows. */
static const char *
source_for(struct page *p, const struct node *img)
{
	static const char *const known[] = { "image/png", "image/jpeg",
	    "image/gif", "image/webp", "image/avif", "image/svg+xml",
	    "image/bmp", "image/x-icon" };
	struct surround around = { p->wide, p->h, p->zoom, about.dark,
	    about.print };
	const struct node *n = img->parent;
	const char *type, *media, *v;
	int i;

	/* What was just read from HTML isn't where it belongs yet. */
	if (n == NULL || (n->tag != TAG_picture && n->type != NODE_FRAGMENT))
		return NULL;
	for (n = n->first; n != NULL && n != img; n = n->next) {
		if (n->type != NODE_ELEMENT || n->tag != TAG_source ||
		    (v = node_attr(n, "srcset")) == NULL || *v == '\0')
			continue;
		if ((type = node_attr(n, "type")) != NULL && *type != '\0') {
			for (i = 0; i < COUNT(known) && !starts(type,
			    known[i]); i++)
				;
			if (i == COUNT(known))
				continue;
		}
		media = node_attr(n, "media");
		if (media == NULL || css_media(media, &around))
			return v;
	}
	return NULL;
}

static void
picture_want(struct page *p, struct node *n)
{
	bool film = n->tag == TAG_video, fine;
	const char *src = node_attr(n, film ? "poster" : "src"), *v;
	char *url = NULL, *link = NULL;
	struct entry *e;

	if (n->tag == TAG_img && (v = source_for(p, n)) != NULL)
		src = link = srcset(v);
	/* Many pages leave the real address for a script to put in. */
	else if (!film && (src == NULL || *src == '\0' || starts(src,
	    "data:image/gif") || starts(src, "data:image/svg"))) {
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
	if (!film && (src == NULL || *src == '\0') && (v = node_attr(n,
	    "srcset")) != NULL)
		src = link = srcset(v);
	if (src != NULL && starts(src, "blob:") && p->world != NULL) {
		v = world_blob(p->world, src);
		url = v != NULL ? xstrdup(v) : NULL;
	} else if (src != NULL && *src != '\0')
		url = page_join(p, src);
	fine = url == NULL || (page_allowed(page_from(p), url) && page_lets(p,
	    n, (struct deed){ .what = DUTY_PICTURE, .url = starts(src,
	    "blob:") ? src : url }));
	free(link);
	if (url == NULL) {
		n->pic_failed = true;
		return;
	}
	if (!fine) {
		/* Something that fails, so that scripts hear about it */
		free(url);
		url = xstrdup("data:,");
	}
	e = entry_use(p, url, WHAT_PICTURE);
	n->pic_url = arena_text(&p->doc->arena, url, strlen(url));
	n->pic = e->pic;
	n->pic_failed = e->failed;
	free(url);
	if (p->world_on)
		page_wait(p, n, e);
}

/* How good a <link> is for that, or 0 */
static int
icon_rank(const struct node *n)
{
	const char *rel = node_attr(n, "rel"), *v;
	int size;

	if (n->tag != TAG_link || rel == NULL || find_in(rel, "icon") == NULL ||
	    find_in(rel, "mask-icon") != NULL || (v = node_attr(n, "href")) ==
	    NULL || *v == '\0')
		return 0;
	v = node_attr(n, "sizes");
	size = v != NULL ? atoi(v) : 0;
	if (find_in(rel, "apple") != NULL)
		return 1;
	if ((v = node_attr(n, "media")) != NULL && find_in(v, "dark") != NULL)
		return about.dark ? 6 : 1;
	return size >= 32 && size <= 128 ? 5 : size == 0 ? 4 : 3;
}

const uint32_t *
page_icon(struct page *p, int w, bool *done)
{
	struct node *n, *best = NULL;
	char *url = NULL, *s;
	struct entry *e;
	int rank, most = 0;

	*done = true;
	if (p->doc == NULL || p->url == NULL)
		return NULL;
	if (p->icon == NULL) {
		for (n = p->doc->root; n != NULL; n = node_next(n,
		    p->doc->root))
			if ((rank = icon_rank(n)) > most) {
				most = rank;
				best = n;
			}
		if (best != NULL)
			url = url_join(p->doc->base, node_attr(best, "href"));
		else if (starts(p->url, "http"))
			url = url_join(p->url, "/favicon.ico");
		if (url == NULL || !page_allowed(page_from(p), url) ||
		    !page_lets(p, NULL, (struct deed){ .what = DUTY_PICTURE,
		    .url = url })) {
			free(url);
			return NULL;
		}
		if ((s = strchr(url, '#')) != NULL && !starts(url, "data:"))
			*s = '\0';
		/* The page is done without it. */
		e = entry_get(url, WHAT_PICTURE);
		rank = e == NULL;
		e = entry_use(p, url, WHAT_PICTURE);
		if (rank)
			e->given_up = true;
		p->icon = url;
	}
	e = entry_get(p->icon, WHAT_PICTURE);
	if (e == NULL || e->failed)
		return NULL;
	*done = e->pic != NULL;
	return e->pic != NULL ? picture_at(e->pic, 0, w, w, about.dark ?
	    0xffffffff : 0xff000000) : NULL;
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
	if (url == NULL || !page_allowed(page_from(p), url)) {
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
	if (n->pic_own && !n->pic_listed) {
		n->pic_listed = true;
		if (p->nsvgs % 64 == 0)
			p->svgs = xrealloc(p->svgs, sizeof(*p->svgs) * (size_t)(
			    p->nsvgs + 64));
		p->svgs[p->nsvgs++] = n;
	}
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
			url = page_join(p, t);
			if (url != NULL && page_may(p, url) && page_lets(p, n,
			    (struct deed){ .what = v != NULL && same(v,
			    "style") ? DUTY_STYLE : DUTY_SCRIPT, .url = url,
			    .brought = true }))
				page_wait(p, n, entry_use(p, url, WHAT_CSS));
			free(url);
		}
		return;
	}
	if (!sheet || other || p->nslots >= 3000)
		return;
	url = page_join(p, t);
	v = node_attr(n, "media");
	/* "print" first and all with a script: a trick to load it later */
	if (v != NULL && node_attr(n, "onload") != NULL && same(v, "print") &&
	    !p->world_on)
		v = NULL;
	if (url != NULL && page_allowed(page_from(p), url) && !page_lets(p, n,
	    (struct deed){ .what = DUTY_STYLE, .url = url })) {
		/* Something that fails, so that scripts hear about it */
		if (p->world_on)
			page_wait(p, n, entry_use(p, "about:refused",
			    WHAT_CSS));
	} else if (url != NULL && page_allowed(page_from(p), url)) {
		e = entry_use(p, url, WHAT_CSS);
		s = slot_add(p, e, v, NULL, -1);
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

	if (p->nslots >= 3000)
		return;
	buf_add(&css, "", 0);
	node_text(n, &css);
	/* Those of scripts alone aren't in the page itself. */
	if ((n->parent == NULL || n->parent->host == NULL || n->parent->host->
	    added != n->parent) && !page_lets(p, n, (struct deed){ .what =
	    DUTY_STYLE, .text = css.p, .n = css.n })) {
		buf_free(&css);
		return;
	}
	s = slot_add(p, NULL, node_attr(n, "media"), NULL, -1);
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

	for (n = d->root; n != NULL; n = node_next_all(n, NULL)) {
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
	p->world_on = p->script != NULL || (!plain && !about.no_scripts &&
	    (about.kin.box & BOX_SCRIPTS) == 0 && (about.kin.from != NULL ||
	    !starts(p->url, "about:")) && (find_in(text,
	    "<script") != NULL || find_in(text,
	    "javascript:") != NULL || find_in(text, " onclick=") != NULL ||
	    find_in(text, " onload=") != NULL ||
	    /* What's written in JavaScript of our own */
	    find_in(text, "<video") != NULL || find_in(text, "<audio") !=
	    NULL));
	p->doc = html_parse(text, len, about.kin.base != NULL ? about.kin.base :
	    p->url, p->world_on);
	if (about.kin.base != NULL) {
		free(p->doc->url);
		p->doc->url = xstrdup(p->url);
	}
	if (!plain)
		policy_set(p);
	p->since = now_ms();
	page_layout(p, NULL);
	p->need_style = p->need_all = true;
	p->later = p->rest = 0;
	p->x = p->y = 0;
	if ((t = p->doc->title) != NULL && *t != '\0')
		p->title = xstrdup(t);
	for (n = p->doc->root; n != NULL; n = node_next_all(n, NULL)) {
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
		case TAG_video:
			if (node_attr(n, "poster") != NULL)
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
		case TAG_iframe:
			inner_node(p, n);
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

struct page *
page_new(void)
{
	struct page *p = xcalloc(1, sizeof(*p));

	p->zoom = 1;
	p->w = p->wide = 800;
	p->h = 600;
	p->url = xstrdup("about:blank");
	return p;
}

void
page_free(struct page *p)
{
	doc_drop(p);
	world_kept(p, false, NULL, NULL, false);
	world_kept(p, true, NULL, NULL, false);
	free(p->state);
	free(p->rules);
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

/* This becomes the page. */
static void
show(struct page *p, const char *url, char *text, size_t len, bool plain)
{
	const char *hash_at = strchr(url, '#');
	char *copy = xstrdup(url);

	free(p->url);
	p->url = copy;
	free(p->want);
	p->want = hash_at != NULL ? xstrdup(copy + (hash_at - url) + 1) :
	    NULL;
	page_visited(copy);
	doc_set(p, text, len, plain);
}

static void
say_error(struct page *p, const char *url, const char *why)
{
	struct buf b = { 0 };
	const char *s;

	buf_str(&b, "<!doctype html><meta name=color-scheme content='light "
	    "dark'><title>Can't be shown</title><style>body{max-width:34em;"
	    "margin:12vh auto;padding:0 1em;line-height:1.5}h1{font-size:"
	    "1.5em}code{overflow-wrap:anywhere;opacity:.7}a{display:"
	    "inline-block;margin-top:1em;padding:.5em 1.4em;border-radius:"
	    "8px;background:#3b76d6;color:#fff;"
	    "text-decoration:none;font-weight:bold}</style><h1>This page can't be "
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
	if (starts(url, "http")) {
		buf_str(&b, "<p><a href=\"");
		for (s = url; *s != '\0'; s++)
			if (*s == '"')
				buf_str(&b, "&quot;");
			else if (*s == '&')
				buf_str(&b, "&amp;");
			else
				buf_char(&b, *s);
		buf_str(&b, "\">Try again</a>");
	}
	show(p, url, b.p, b.n, false);
}

/* What's still to come isn't waited for any more. */
void
page_stop(struct page *p)
{
	int i;

	p->refresh_at = 0;
	p->since = 0;
	for (i = 0; i < p->nused; i++)
		if (p->used[i]->loading)
			p->used[i]->given_up = true;
	inner_stop(p);
}

/* A link to another place on the same page. False if it's another page. */
bool
page_jump(struct page *p, const char *url)
{
	const char *h = strchr(url, '#');
	char *copy;
	bool same;

	if (h == NULL || p->doc == NULL || !url_same_page(p->url, url))
		return false;
	copy = xstrdup(url);		/* it may be the page's own */
	h = copy + (h - url) + 1;
	same = strcmp(p->url, copy) == 0;
	free(p->url);
	p->url = copy;
	free(p->doc->url);
	p->doc->url = xstrdup(copy);
	if (!same) {
		p->npast++;
		free(p->state);
		p->state = NULL;
	}
	if (about.moved != NULL)
		about.moved(p, same);
	p->need_style = p->need_all = true;			/* :target */
	page_to(p, h);
	page_visited(copy);
	if (p->world != NULL)
		world_popped(p->world, NULL, NULL);
	return true;
}

/* Back or forward to a place that this same document has made */
void
page_pop(struct page *p, const char *url, const char *state, float x, float y)
{
	char *was = p->url;

	if (p->doc == NULL)
		return;
	p->url = xstrdup(url);
	free(p->doc->url);
	p->doc->url = xstrdup(url);
	free(p->state);
	p->state = state != NULL ? xstrdup(state) : NULL;
	p->need_style = p->need_all = true;
	if (p->world != NULL)
		world_popped(p->world, state != NULL ? state : "", was);
	page_scroll(p, x, y);
	free(was);
}

bool
page_files(const struct page *p)
{
	int i;

	for (i = 0; i < p->nused; i++)
		if (p->used[i]->loading && !p->used[i]->given_up)
			return true;
	return inner_busy(p);
}

bool
page_busy(const struct page *p)
{
	if (page_files(p))
		return true;
	return p->world != NULL && world_loading(p->world);
}

void
page_open(struct page *p, struct request *r)
{
	const char *type = r->type != NULL ? r->type : "";
	const char *url = r->final != NULL ? r->final : r->url;
	char *text;
	size_t len;

	/* A worker has no page, but one is what scripts need here. */
	if (starts(type, "worker/")) {
		p->script_there = strcmp(type, "worker/text") == 0;
		p->script = xmalloc(r->data.n + 1);
		if (r->data.n > 0)
			memcpy(p->script, r->data.p, r->data.n);
		p->script[r->data.n] = '\0';
		p->script_len = r->data.n;
		show(p, url, xstrdup(""), 0, false);
		return;
	}
	if (r->error != NULL && r->data.n == 0) {
		say_error(p, url, r->error);
		return;
	}
	if (r->status >= 400 && r->data.n == 0) {
		char why[80];

		snprintf(why, sizeof(why), "The server answered with error %d "
		    "and nothing else.", r->status);
		say_error(p, url, why);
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
		show(p, url, b.p, b.n, false);
	} else if (net_plays(type)) {
		struct buf b = { 0 }, link = { 0 };

		url_escape(&link, url, strlen(url), false);
		buf_printf(&b, "<!doctype html><title>%s</title><style>body{"
		    "margin:0;background:#111;color:#ddd;font-family:sans-"
		    "serif;height:100vh;display:flex;align-items:center;"
		    "justify-content:center}video{max-width:100vw;max-height:"
		    "100vh}audio{width:min(90vw,600px)}</style><%s controls "
		    "autoplay src=\"%s\"></%s><script>document.body."
		    "firstChild.onerror=e=>{const p=document.createElement("
		    "'p');p.textContent='bryBrowser can\\'t play this: '+e."
		    "target.error.message+'. Ctrl+S saves it.';e.target."
		    "replaceWith(p)}</script>", starts(type, "video/") ?
		    "Film" : "Sound", starts(type, "video/") ? "video" :
		    "audio", link.p, starts(type, "video/") ? "video" :
		    "audio");
		buf_free(&link);
		show(p, url, b.p, b.n, false);
	} else {
		bool plain = !(strstr(type, "html") != NULL || strstr(type,
		    "xml") != NULL || (*type == '\0' && r->data.n > 0 &&
		    find_in(r->data.p, "<html") != NULL));

		buf_add(&r->data, "", 0);
		text = html_utf8(r->data.p, r->data.n, r->charset, &len);
		free(p->rules);
		p->rules = r->rules != NULL ? xstrdup(r->rules) : NULL;
		show(p, url, text, len, plain);
		if (r->refresh != NULL)
			refresh_read(p, r->refresh);
	}
}

/* What's in e is there, or won't ever be. */
static void
entry_came(struct entry *e, struct page *p)
{
	struct node *d;
	bool uses = false;
	int k;

	e->loading = false;
	if (e->what == WHAT_PICTURE) {
		e->failed = e->pic == NULL;
		if (e->pic != NULL)
			e->size = e->pic->svg != NULL ? 10000 : (size_t)
			    e->pic->w * (size_t)e->pic->h * 4 *
			    (size_t)e->pic->frames;
	}
	entries_size += e->size;
	for (k = 0; k < p->nused; k++)
		uses = uses || p->used[k] == e;
	if (!uses || p->doc == NULL)
		return;
	if (e->what == WHAT_FONT) {
		typecase_came(p->letters, e, e->font);
		seen_free(&p->seen);
		seen_free(&p->seen_top);
		page_layout(p, NULL);
		return;
	}
	if (e->what == WHAT_CSS) {
		int was = p->nslots;

		for (k = 0; k < was; k++)
			if (p->slot[k].entry == e && p->slot[k].sheet ==
			    NULL)
				slot_fill(p, k, e->text, e->len,
				    e->base);
		if (p->world != NULL)
			world_entry(p->world, e);
		for (d = p->doc->root; d != NULL; d =
		    node_next_all(d, NULL))
			if (d->pic_other != NULL && strcmp(
			    d->pic_other, e->url) == 0 && d->style !=
			    NULL) {
				svg_colors(p, d);
				p->need_draw = true;
			}
		return;
	}
	p->need_draw = true;
	for (d = p->doc->root; d != NULL; d = node_next_all(d, NULL)) {
		const struct style *st = d->style;
		const char *alt;

		if (d->pic_url == NULL || strcmp(d->pic_url, e->url) !=
		    0)
			continue;
		d->pic = e->pic;
		d->pic_failed = e->failed;
		alt = node_attr(d, "alt");
		/* Nothing moves if its size was known, and isn't some
		 * share of what may depend on it. But unless both
		 * sides were given, its text has stood in for it, and
		 * has to go. */
		if (st == NULL || !len_is(st->width) ||
		    len_has_pct(st->width) || len_has_pct(st->height) ||
		    (!len_is(st->height) && (st->ratio == 0 ||
		    (alt != NULL && *alt != '\0'))) || e->failed)
			page_layout(p, d);
	}
}

/* ---- Pictures are unpacked by other threads, so that the page goes on ---- */

struct pack {
	struct entry *e;	/* it stays for as long as it's loading */
	struct buf data;
	struct picture *pic;
	struct pack *next;
};

static struct {
	pthread_mutex_t lock;
	struct pack *first, *last, *done;
	int threads;
} packs = { .lock = PTHREAD_MUTEX_INITIALIZER };

static void *
unpack(void *unused)
{
	struct pack *k;
	ssize_t sent;

	(void)unused;
	pthread_mutex_lock(&packs.lock);
	while ((k = packs.first) != NULL) {
		packs.first = k->next;
		pthread_mutex_unlock(&packs.lock);
		k->pic = picture_decode((const uint8_t *)k->data.p, k->data.n);
		buf_free(&k->data);
		pthread_mutex_lock(&packs.lock);
		k->next = packs.done;
		packs.done = k;
		sent = write(media_wake(), "", 1);
		(void)sent;
	}
	packs.threads--;
	pthread_mutex_unlock(&packs.lock);
	return NULL;
}

/* False if it has to be done right here. */
static bool
unpack_add(struct entry *e, struct request *r)
{
	struct pack *k = xcalloc(1, sizeof(*k));
	pthread_attr_t apart;
	pthread_t t;
	bool ok = true;

	k->e = e;
	k->data = r->data;
	pthread_mutex_lock(&packs.lock);
	if (packs.threads < 2) {
		pthread_attr_init(&apart);
		pthread_attr_setdetachstate(&apart, PTHREAD_CREATE_DETACHED);
		pthread_attr_setstacksize(&apart, 8 << 20);
		if (pthread_create(&t, &apart, unpack, NULL) == 0)
			packs.threads++;
		pthread_attr_destroy(&apart);
		ok = packs.threads > 0;
	}
	if (ok) {
		memset(&r->data, 0, sizeof(r->data));
		if (packs.first == NULL)
			packs.first = k;
		else
			packs.last->next = k;
		packs.last = k;
	}
	pthread_mutex_unlock(&packs.lock);
	if (!ok)
		free(k);
	return ok;
}

static void
got_entry(struct entry *e, struct request *r, struct page *p)
{
	bool ok = r->error == NULL && r->status < 400;

	if (e->what == WHAT_CSS) {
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
	} else if (e->what == WHAT_FONT) {
		e->font = ok && r->data.n > 0 ? typeface_read((const uint8_t *)
		    r->data.p, r->data.n) : NULL;
		e->failed = e->font == NULL;
		if (e->font != NULL)
			e->size = typeface_size(e->font);
	} else {
		ok = ok && r->data.n > 0 && r->status >= 200 && r->status < 300;
		e->base = xstrdup(r->final != NULL ? r->final : r->url);
		if (ok && picture_slow((const uint8_t *)r->data.p, r->data.n) &&
		    unpack_add(e, r))
			return;
		e->pic = ok ? picture_decode((const uint8_t *)r->data.p,
		    r->data.n) : NULL;
	}
	entry_came(e, p);
}

void
page_unpacked(struct page *p)
{
	struct pack *k, *next, *all = NULL;

	pthread_mutex_lock(&packs.lock);
	k = packs.done;
	packs.done = NULL;
	pthread_mutex_unlock(&packs.lock);
	for (; k != NULL; k = next) {		/* the first ones first */
		next = k->next;
		k->next = all;
		all = k;
	}
	for (k = all; k != NULL; k = next) {
		next = k->next;
		k->e->pic = k->pic;
		entry_came(k->e, p);
		free(k);
	}
}

void
page_got(struct request *r, struct page *p, bool more)
{
	if (r->who == NULL)
		;				/* nobody waits any more */
	else if (r->what == WHAT_ASK)
		world_fetched(r, more);
	else if (r->what == WHAT_PAGE)
		page_open(p, r);
	else
		got_entry(r->who, r, p);
}

/* ---- Style and layout ---- */

static int
by_order(const void *a, const void *b)
{
	const struct slot *const *x = a, *const *y = b;

	return (*x)->order < (*y)->order ? -1 : (*x)->order > (*y)->order;
}

/* The tree that this sheet is for: a shadow tree, or NULL for the page */
static const struct node *
sheet_root(const struct node *n)
{
	while (n != NULL && n->parent != NULL)
		n = n->parent;
	/* Those that scripts have added have a place of their own. */
	if (n != NULL && n->host != NULL && n->host->type != NODE_ELEMENT)
		n = n->host;
	return n != NULL && n->type == NODE_FRAGMENT ? n : NULL;
}

static void
sheet_out(const struct page *p, int i, const struct node *root,
    struct sheet **out, const struct node **roots, int *n)
{
	int k;

	if (p->slot[i].sheet == NULL)
		return;
	for (k = 0; css_imports(p->slot[i].sheet) > 0 && k < p->nslots; k++)
		if (p->slot[k].parent == i)
			sheet_out(p, k, root, out, roots, n);
	if (roots != NULL)
		roots[*n] = root;
	out[(*n)++] = p->slot[i].sheet;
}

/* All sheets as they are in the page now, and what each one is for */
static void
sheets_all(struct page *p, struct sheet **out, const struct node **roots,
    int *count)
{
	struct slot **all = xmalloc(sizeof(*all) * (size_t)(p->nslots + 1));
	struct node *n, *next;
	int i, k = 0, at = 0, added = INT_MAX / 2;

	for (i = 0; i < p->nslots; i++)
		if (p->slot[i].parent == -1) {
			p->slot[i].order = i;
			all[k++] = &p->slot[i];
		}
	for (n = p->doc->root; n != NULL && p->world != NULL && k > 1; n =
	    node_next_all(n, NULL)) {
		/* What scripts have added to this tree comes after the rest. */
		if (n->type != NODE_ELEMENT && n->added != NULL)
			for (next = n->added->first; next != NULL; next =
			    next->next)
				for (i = 0; i < k; i++)
					if (all[i]->node == next)
						all[i]->order = added++;
		if (n->tag == TAG_style || n->tag == TAG_link)
			for (i = 0; i < k; i++)
				if (all[i]->node == n)
					all[i]->order = at++;
	}
	qsort(all, (size_t)k, sizeof(struct slot *), by_order);
	for (i = 0; i < k; i++)
		sheet_out(p, (int)(all[i] - p->slot), sheet_root(all[i]->node),
		    out, roots, count);
	free(all);
}

static void
background_want(struct page *p, const struct style *st)
{
	int i;

	for (i = 0; st != NULL && i < st->nback + st->nmask; i++) {
		const char *image = i < st->nback ? st->back[i].image :
		    st->mask[i - st->nback].image;
		char *url = image != NULL ? css_url((struct span){ image,
		    strlen(image) }) : NULL;

		if (url != NULL && page_allowed(page_from(p), url) &&
		    page_lets(p, NULL, (struct deed){ .what = DUTY_PICTURE,
		    .url = url }))
			entry_use(p, url, WHAT_PICTURE);
		free(url);
	}
}

static void items_make(struct page *p);

void
page_items(const struct page *p)
{
	if (p->layout == NULL || !p->layout->stale)
		return;
	p->layout->stale = false;
	layout_items(p->layout, p->w, p->h);
}

/* The same, if it's what says where this is */
void
page_sticks(const struct page *p, const struct node *n)
{
	if (p->layout == NULL || !p->layout->stale)
		return;
	for (; n != NULL; n = flat_up(n))
		if (n->type == NODE_ELEMENT && n->style != NULL &&
		    n->style->position == W_sticky) {
			page_items(p);
			return;
		}
}

static void
looked(struct page *p, struct node *n)
{
	/* A picture in the page is colored by its style sheets. */
	if (n->tag == TAG_svg && n->pic_own && n->style != NULL &&
	    n->style->display != W_none)
		svg_colors(p, n);
	/* Not for what can't be seen */
	if (n->style != NULL && n->style->display == W_none)
		return;
	background_want(p, n->style);
	background_want(p, n->before);
	background_want(p, n->backdrop);
	background_want(p, n->after);
}

/* The <svg> that it's in */
static struct node *
svg_top(struct node *n)
{
	while (n->parent != NULL && n->parent->space == SPACE_SVG)
		n = n->parent;
	return n;
}

static bool
any_of(const char *is, const char *const *ids, int n)
{
	int i;

	for (i = 0; i < n && i < 32; i++)
		if (ids[i] == is)
			return true;
	return false;
}

/* Does the picture ask for something of these names? More than 32 are too many
 * to look for. */
static bool
uses_one(const struct node *svg, const char *const *ids, int n)
{
	const char *p = svg->text, *end = p != NULL ? p + svg->text_len : p;
	size_t len;
	int i;

	while (p != NULL && (p = memchr(p, '#', (size_t)(end - p))) != NULL) {
		if (n > 32)
			return true;
		p++;
		for (i = 0; i < n; i++) {
			len = strlen(ids[i]);
			if (len <= (size_t)(end - p) && memcmp(p, ids[i],
			    len) == 0)
				return true;
		}
	}
	return false;
}

/* Things can have other sizes and places, because of something about n, or in
 * it. NULL: anywhere */
void
page_layout(struct page *p, struct node *n)
{
	if (n == NULL)
		p->anew = true;
	else
		layout_changed(n);
	p->need_layout = true;
}

/* Only what was marked. False if it takes more than that */
static bool
style_some(struct page *p)
{
	struct node *const *all, *n, *top;
	const struct light *light;
	const struct placed *placed;
	const char *ids[32];
	int i, k, news, nids = 0;

	if (p->need_all || p->styles == NULL || p->moves == NULL || p->letters
	    == NULL)
		return false;
	motions_time(p->moves, now_ms());
	typecase_use(p->letters);
	if (!css_style(p->doc, NULL, NULL, 0, &p->around, &p->styles, p->moves,
	    page_was))
		return false;
	p->dark = css_dark(p->doc);
	news = css_news(p->styles, &all, &k);
	for (i = 0; i < k; i++) {
		n = all[i];
		if (n->space != SPACE_SVG) {
			looked(p, n);
			continue;
		}
		/* Others can use those that have a name, with all in them. */
		for (top = n; top != NULL && top->space == SPACE_SVG; top =
		    top->parent)
			if (top->id != NULL && nids <= COUNT(ids) && !any_of(
			    top->id, ids, nids)) {
				if (nids < COUNT(ids))
					ids[nids] = top->id;
				nids++;
			}
		top = svg_top(n);
		if (top != n || i == 0 || top != all[i - 1])
			looked(p, top);
	}
	for (i = 0; i < p->nsvgs && (nids > 0 || p->need_svg); i++) {
		n = p->svgs[i];
		if (n->style != NULL && (n->pic_said == NULL || (nids > 0 &&
		    uses_one(n, ids, nids))))
			looked(p, n);
	}
	p->need_svg = false;
	if (p->layout == NULL)
		page_layout(p, NULL);
	else if (news == NEWS_PLACE)
		for (k = css_placed(p->styles, &placed), i = 0; i < k; i++)
			page_layout(p, placed[i].n);
	else if (!p->need_layout) {
		k = css_light(p->styles, &light);
		if (news == NEWS_LOOK || (news == NEWS_LIGHT && !layout_light(
		    p->layout, light, k)))
			items_make(p);
	}
	if (news != NEWS_NONE)
		p->need_draw = p->laid = true;
	return true;
}

static void
style(struct page *p)
{
	struct sheet **s = xmalloc(sizeof(*s) * (size_t)(p->nslots + 3));
	const struct node **roots = xcalloc((size_t)p->nslots + 3,
	    sizeof(*roots));
	static struct sheet *no_ads;
	struct node *n;
	int k = 0;

	layout_free(p->layout);
	p->layout = NULL;
	if (p->moves == NULL)
		p->moves = motions_new(page_share);
	motions_time(p->moves, now_ms());
	sheets_all(p, s, roots, &k);
	p->around = (struct surround){ p->wide, p->h, p->zoom, about.dark,
	    about.print };
	if (p->letters == NULL)
		p->letters = typecase_new();
	typecase_use(p->letters);
	css_scripts = !about.no_scripts;
	if (p->own_faces != NULL)
		s[k++] = p->own_faces;
	if (about.no_ads) {
		if (no_ads == NULL)
			no_ads = css_parse(ads_css, strlen(ads_css),
			    "about:ads", NULL, NULL);
		s[k++] = no_ads;
	}
	typecase_rules(p->letters, s, k, &p->around);
	for (n = p->doc->root->first; n != NULL && n->tag != TAG_html; n =
	    n->next)
		;
	letters_tongue(n != NULL ? node_attr(n, "lang") : NULL);
	css_style(p->doc, s, roots, k, &p->around, &p->styles, p->moves,
	    page_was);
	p->dark = css_dark(p->doc);
	free(s);
	free(roots);
	for (n = p->doc->root; n != NULL; n = flat_next(n, NULL))
		looked(p, n);
	p->need_svg = p->need_all = false;
	page_layout(p, NULL);
}

/* Get the fonts that some text turned out to need. True if one was here. */
static bool
letters_want(struct page *p)
{
	struct face *f;
	const char *url;
	bool here = false;

	while ((f = typecase_next(p->letters, &url)) != NULL) {
		struct entry *e = page_allowed(page_from(p), url) &&
		    page_lets(p, NULL, (struct deed){ .what = DUTY_FONT,
		    .url = url }) ? entry_use(p, url, WHAT_FONT) : NULL;

		face_wait(f, e);
		if (e != NULL && !e->loading) {
			typecase_came(p->letters, e, e->font);
			seen_free(&p->seen);
			seen_free(&p->seen_top);
			here = here || e->font != NULL;
		}
	}
	return here;
}

void
page_faces(struct page *p, const char *text)
{
	css_forget(p->styles);
	css_free(p->own_faces);
	p->own_faces = css_parse(text, strlen(text), p->doc->base, NULL,
	    NULL);
	p->need_style = p->need_all = true;
}

/* ---- <filter> for what's not in an <svg> ---- */

struct effect_kept {
	struct effect_kept *next;
	const char *id;
	uint32_t mix;		/* of what it says */
	struct effect *is;	/* or NULL, if there's none */
};

static struct page *effects_of;

static void
effect_look(struct page *p, struct effect_kept *k)
{
	const struct node *n = node_called(p->doc, k->id);
	struct buf b = { 0 };
	uint32_t mix = 2166136261u;
	size_t i;

	if (n != NULL && n->space == SPACE_SVG && strcmp(n->name, "filter") ==
	    0)
		html_write_more(n, &b, svg_look);
	for (i = 0; i < b.n; i++)
		mix = (mix ^ (uint8_t)b.p[i]) * 16777619u;
	if (mix != k->mix) {
		struct mark *t = xmalloc(sizeof(*t));
		struct span text;
		const char *q = b.p;

		effect_free(k->is);
		k->is = b.n > 0 && svg_tag(&q, b.p + b.n, t, &text) ?
		    effect_read(t, q, b.p + b.n) : NULL;
		k->mix = mix;
		p->effects_at++;
		free(t);
	}
	buf_free(&b);
}

static const struct effect *
effect_for(struct span url)
{
	struct page *p = effects_of;
	struct effect_kept *k;
	const char *id, *hash;
	int n = 0;

	while (url.n > 0 && (is_space(*url.s) || *url.s == '"' || *url.s ==
	    '\''))
		url.s++, url.n--;
	while (url.n > 0 && (is_space(url.s[url.n - 1]) || url.s[url.n - 1] ==
	    '"' || url.s[url.n - 1] == '\''))
		url.n--;
	hash = memchr(url.s, '#', url.n);
	if (p == NULL || p->doc == NULL || hash == NULL)
		return NULL;
	id = intern(hash + 1, url.n - (size_t)(hash + 1 - url.s));
	for (k = p->effects; k != NULL; k = k->next, n++)
		if (k->id == id)
			return k->is;
	if (n > 100)
		return NULL;
	k = xcalloc(1, sizeof(*k));
	k->id = id;
	k->next = p->effects;
	p->effects = k;
	effect_look(p, k);
	return k->is;
}

static void
effects_drop(struct page *p)
{
	struct effect_kept *k;

	while ((k = p->effects) != NULL) {
		p->effects = k->next;
		effect_free(k->is);
		free(k);
	}
}

struct sight
page_sight(struct page *p)
{
	struct effect_kept *k;

	if (p->stale)
		page_flush(p, true);
	page_items(p);
	effects_of = p;
	for (k = p->effects; k != NULL && p->doc != NULL; k = k->next)
		effect_look(p, k);
	return (struct sight){ .l = p->layout, .d = p->doc, .x = p->x, .y =
	    p->y, .focus = p->focus, .dark = p->dark, .accent = about.accent,
	    .zoom = p->zoom, .now = now_ms(), .picture = picture_for,
	    .effect = effect_for, .effects = p->effects_at };
}

/* All that's drawn, in its order. While a script runs nobody sees it, and few
 * ask: then it's only made for those. */
static void
items_make(struct page *p)
{
	p->layout->stale = true;
	if (!p->in_script)
		page_items(p);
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
	if (l->stale || l->sticks)
		items_make(p);
}

void
page_scroll(struct page *p, float x, float y)
{
	float most_x, most_y;

	if (p->layout == NULL)
		return;
	page_items(p);
	most_x = fmaxf(p->layout->w - p->w, 0);
	most_y = fmaxf(p->layout->h - p->h, 0);
	x = roundf(fminf(fmaxf(x, 0), most_x));
	y = roundf(fminf(fmaxf(y, 0), most_y));
	if (x == p->x && y == p->y)
		return;
	p->x = x;
	p->y = y;
	p->need_draw = p->laid = p->scrolled = p->lines = true;
	keep_up(p);
}

void
page_to(struct page *p, const char *frag)
{
	char *name;
	struct node *n, *hit = NULL;
	const char *v;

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
	if (hit != NULL && hit->box != NULL)
		page_bring(p, hit, 's', 'n', frag == p->want ? 'i' : 0);
	else if (*name == '\0' || same(name, "top"))
		page_go(p, NULL, 0, 0, frag == p->want ? 'i' : 0);
	free(name);
}

/* Only a page that's taller than the window has a bar, and less room. True if
 * that's different now. */
static bool
bar_change(struct page *p)
{
	bool tall = p->layout->root->h > p->h + 1;

	if (p->bar <= 0 || (tall && p->barred))
		return false;
	/* What sticks out of its box counts, too. */
	page_items(p);
	tall = p->layout->h > p->h + 1;
	if (tall == p->barred)
		return false;
	p->barred = tall;
	p->w = p->wide - (tall ? p->bar : 0);
	return true;
}

/* Without waiting for anything */
void
page_flush(struct page *p, bool layout)
{
	int tries = 0, rooms = 0;
	bool again;

	if (p->doc == NULL || (!p->need_style && !p->need_layout && p->layout !=
	    NULL))
		return;
	if (p->need_style || (p->layout == NULL && !p->need_layout)) {
		if (!style_some(p))
			style(p);
		p->need_style = false;
		if (p->need_layout && !p->anew)
			p->stale = true;
		else if (p->need_layout) {
			layout_free(p->layout);
			p->layout = NULL;
			p->stale = true;
		}
	}
	if (p->layout != NULL)
		/* A shadow can reach farther now. */
		p->layout->nfar = p->layout->layers = -1;
	if (!layout || !p->need_layout)
		return;
	thing_zoom = p->zoom;
	layout_all = p->world != NULL;
	do {
		again = !p->anew;
		p->anew = p->need_layout = false;
		if (!again || p->layout == NULL || about.print ||
		    !layout_again(p->layout, p->doc, p->w, p->h, p->zoom,
		    thing_size, p->x, p->y)) {
			layout_free(p->layout);
			p->layout = layout_make(p->doc, p->w, p->h, p->zoom,
			    thing_size, p->x, p->y);
		}
		items_make(p);
		p->lines = true;
		p->anew = again = letters_want(p) || (tries++ < 2 &&
		    bar_change(p));
		/* What depends on how much room there is in its container */
		if (!again && rooms++ < 4 && css_holders(p->doc)) {
			motions_calm(p->moves, true);
			if (!style_some(p))
				style(p);
			motions_calm(p->moves, false);
			again = p->need_layout;
		}
	} while (again);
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
	struct node *const *all;
	const struct light *light;
	int i, k;

	if (p->moves == NULL || p->styles == NULL || p->need_style)
		return;
	p->moved = now;
	switch (motions_tick(p->moves, now, &p->around, css_arena(
	    p->styles), svg_colors, p)) {
	case MOVES_NOTHING:
		break;
	case MOVES_LIGHT:
		k = motions_light(p->moves, &light);
		if (!p->need_layout && p->layout != NULL && !layout_light(
		    p->layout, light, k))
			items_make(p);
		p->need_draw = p->laid = true;
		break;
	case MOVES_LOOK:
		if (!p->need_layout && p->layout != NULL)
			items_make(p);
		p->need_draw = p->laid = true;
		break;
	case MOVES_PLACE:
		for (i = 0, k = motions_placed(p->moves, &all); i < k; i++)
			page_layout(p, all[i]);
		p->soon = true;
		break;
	case MOVES_STYLE:
		page_layout(p, NULL);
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
	if (p->refresh_at != 0 && now >= p->refresh_at) {
		p->refresh_at = 0;
		if (url_same_page(p->refresh_url, p->url))
			page_wish(p, WISH_RELOAD, NULL)->refresh = true;
		else
			page_wish(p, WISH_GO, p->refresh_url)->refresh = true;
	}
	p->need_draw = false;
	if (p->moves != NULL && !p->need_style) {
		int64_t t = motions_when(p->moves, now);

		if ((t > 0 && t <= now) || (p->lines && p->layout != NULL &&
		    !p->need_layout && motions_lines(p->moves))) {
			p->lines = false;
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
	 * scripts do and what moves is wanted at once, but for a moment to
	 * hear what the user does. */
	if (p->shown && (p->soon ? p->rest : p->later) > now)
		return drawn;
	now = now_ms();
	page_flush(p, true);
	p->cost = (int)(now_ms() - now);
	p->soon = false;
	p->shown = true;
	p->later = now + (p->cost < 100 ? p->cost * 4 : 400) + 100;
	p->rest = now + p->cost + (p->cost < 120 ? p->cost / 8 : 15);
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
		t = p->soon && p->shown ? p->rest : p->later;
	if (t <= 0 && p->doc != NULL && (p->need_style || p->need_layout))
		t = 1;
	if (p->next > 0 && (t == 0 || p->next < t))
		t = p->next;
	if (p->refresh_at > 0 && (t == 0 || p->refresh_at < t))
		t = p->refresh_at;
	if (p->moves != NULL && !p->need_style) {
		int64_t s = motions_when(p->moves, now_ms());

		if (s > 0 && (t == 0 || s < t))
			t = s;
		if (p->lines && p->layout != NULL && !p->need_layout &&
		    motions_lines(p->moves))
			t = 1;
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

	if (p->wide == w && p->h == h && p->zoom == zoom)
		return;
	/* Media queries, and vw */
	p->need_style = p->need_all = p->resized = true;
	p->wide = w;
	p->w = w - (p->barred ? p->bar : 0);
	p->h = h;
	if (zoom != p->zoom || at > 0) {
		p->zoom = zoom;
		p->later = p->rest = 0;
		page_ready(p, now_ms());
		if (p->layout != NULL)
			page_scroll(p, p->x, at * p->layout->h);
		p->need_draw = true;
	}
	p->later = p->rest = 0;
}

/* The cursor in what's edited. True if that stays in the window. */
static bool
cursor_put(struct page *p, struct sight *s)
{
	const struct item *in;
	bool fixed;
	int i;

	if (!page_edits(p) || !p->chosen || p->sel[0].node != p->sel[1].node ||
	    p->sel[0].at != p->sel[1].at || edit_host(p->sel[0].node) !=
	    p->focus || !choose_where(p, p->sel[0], s->caret, &fixed, &in))
		return false;
	s->caret[2] = fmaxf(roundf(p->zoom), 1);
	for (i = 0; i < 4; i++)
		s->caret_cut[i] = in != NULL && in->group == 0 ? in->clip[i] :
		    i < 2 ? -1e9f : 1e9f;
	/* At the end of a line that's full, it may just stand out. */
	s->caret_cut[2] += s->caret[2] * 2;
	if (!fixed)
		for (i = 0; i < 2; i++) {
			float by = i == 0 ? p->x : p->y;

			s->caret[i] -= by;
			s->caret_cut[i] -= by;
			s->caret_cut[i + 2] -= by;
		}
	s->caret_color = p->focus->style == NULL ? 0xff000000 :
	    p->focus->style->caret != 0 ? p->focus->style->caret :
	    p->focus->style->color;
	return fixed || (in != NULL && in->stays);
}

bool
page_edits(const struct page *p)
{
	return p->focus != NULL && edit_host(p->focus) == p->focus;
}

/* What to draw, and what's marked in it: free() that. stays: the cursor does */
static struct range *
draw_what(struct page *p, struct sight *out, bool cursor, bool focused,
    struct places *places, bool *stays)
{
	struct sight s = page_sight(p);
	struct range *g = xmalloc(sizeof(*g) * (size_t)(p->nfound + 1));
	int n = 0, i;

	*stays = false;
	keep_up(p);
	choose_spots(p);
	for (i = 0; i < p->nfound; i++) {
		g[n] = p->found[i];
		g[n].chosen = false;
		g[n++].color = i == p->found_at ? 0xd0ff9a2e : 0x80ffd84a;
	}
	if (p->selected) {
		bool turned = p->sel_b.text < p->sel_a.text ||
		    (p->sel_b.text == p->sel_a.text && p->sel_b.at <
		    p->sel_a.at);

		g[n].a = turned ? p->sel_b : p->sel_a;
		g[n].b = turned ? p->sel_a : p->sel_b;
		g[n].chosen = true;
		g[n++].color = (about.accent & 0xffffff) | 0x60000000;
	}
	s.range = g;
	s.nranges = n;
	s.cursor = cursor;
	if (!focused)
		s.focus = NULL;
	else if (cursor)
		*stays = cursor_put(p, &s);
	s.places = places;
	/* What's behind a frame is seen through it, but if that can be dark and
	 * this page doesn't know of such things, it has to be white. */
	s.clear = about.kin.kind == KIN_FRAME && p->dark == about.dark;
	*out = s;
	return g;
}

bool
page_draw(struct page *p, struct image *im, bool cursor, bool focused,
    struct places *places, const struct image *was, int *at)
{
	struct sight s;
	bool some = true, stays;
	struct range *g = draw_what(p, &s, cursor, focused, places, &stays);

	if (at != NULL)
		some = seen_paint(im, was, &s, &p->seen, about.kin.kind ==
		    KIN_FRAME ? (int)p->bar : 0, at);
	else
		paint(im, &s);
	p->next = s.next;
	free(g);
	return some;
}

/* Can the window scroll it by itself? */
bool
page_reels(struct page *p)
{
	if (p->stale)
		page_flush(p, true);
	if (p->layout == NULL || about.kin.kind != KIN_TAB)
		return false;
	page_items(p);
	keep_up(p);
	return paint_layers(p->layout);
}

/* The same in two layers, if page_reels() says that it can be. */
void
page_draw_reel(struct page *p, struct reeled *o, bool cursor, bool focused,
    struct places *places)
{
	struct sight s, top;
	bool stays, seen;
	struct range *g = draw_what(p, &s, cursor, focused, places, &stays);
	int see = (int)p->y, i;
	float r[4];

	s.view_w = (float)o->to->w;
	s.view_h = (float)o->high;
	top = s;
	s.layer = LAYER_PAGE;
	s.y = 0;
	if (stays)
		s.caret[2] = 0;
	else {
		top.caret[2] = 0;
		for (i = 1; i < 4; i += 2) {
			s.caret[i] += i == 1 ? p->y : 0;
			s.caret_cut[i] += p->y;
		}
	}
	o->page = seen_reel(o->to, o->was, &s, &p->seen, o->y0, o->y1, see,
	    see + o->high, o->at);
	top.layer = LAYER_TOP;
	top.clear = true;
	top.places = NULL;
	top.below = o->page ? o->to : o->was;
	top.below_y = see;
	/* What's behind glass is another thing as soon as that changes. */
	seen = p->below_y != see;
	for (i = 0; i < p->layout->nitems && !seen && o->page; i++) {
		if (p->layout->items[i].kind != ITEM_OPEN)
			continue;
		seen = paint_glass(p->layout, i, r) && r[0] < (float)o->at[2] &&
		    r[2] > (float)o->at[0] && r[1] < (float)(o->at[3] - see) &&
		    r[3] > (float)(o->at[1] - see);
		i = paint_shut(p->layout, i);
	}
	p->below_id += seen;
	p->below_y = see;
	top.below_id = p->below_id;
	o->over = seen_paint(o->top, o->top_was, &top, &p->seen_top, 0,
	    o->top_at);
	o->nwhere = seen_where(p->seen_top, o->top->w, o->top->h, o->where);
	p->next = s.next == 0 || (top.next != 0 && top.next < s.next) ?
	    top.next : s.next;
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
	page_items(p);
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
	page_bring(p, (struct node *)(uintptr_t)n, 'i', 'n', 0);
}

/* ---- Links and forms ---- */

char *
page_link(const struct page *p, const struct node *n)
{
	const char *href;

	for (; n != NULL; n = flat_up(n)) {
		if (n->tag == TAG_embed)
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
	    page_join(p, action);
	*body = NULL;
	*len = 0;
	*type = NULL;
	if (*url == NULL || starts(*url, "mailto:") || !page_lets(p, form,
	    (struct deed){ .what = DUTY_FORM, .url = *url })) {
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
	if (starts(page_from(p), "https:") && starts(url, "http:"))
		return false;
	return page_allowed(page_from(p), url);
}

struct entry *
page_text(struct page *p, const char *url)
{
	return entry_use(p, url, WHAT_CSS);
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

	page_items(p);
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

	page_items(p);
	if (b == NULL || p->layout == NULL || (b->style->overflow_x ==
	    W_visible && b->style->overflow_y == W_visible))
		return;
	x = roundf(fminf(fmaxf(x, 0), fmaxf(b->full_w - b->w, 0)));
	y = roundf(fminf(fmaxf(y, 0), fmaxf(b->full_h - b->h, 0)));
	if (x == n->scroll_x && y == n->scroll_y)
		return;
	n->scroll_x = x;
	n->scroll_y = y;
	p->laid = p->lines = true;
	items_make(p);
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
	css_forget(p->styles);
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
	p->need_style = p->need_svg = true;
}

static void
node_in(struct page *p, struct node *n)
{
	if (n->type != NODE_ELEMENT)
		return;
	if (n->tag == TAG_img && n->pic_url == NULL && !n->pic_failed)
		picture_want(p, n);
	else if (n->tag == TAG_video && n->pic_url == NULL && n->pic == NULL &&
	    node_attr(n, "poster") != NULL)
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
	if (n->tag == TAG_iframe)
		inner_gone(p, n);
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
page_details(struct page *p, struct node *n, bool open)
{
	const char *name = node_attr(n, "name"), *other;
	struct node *k;

	n->open = open;
	if (!open || name == NULL || *name == '\0')
		return;
	for (k = p->doc->root; k != NULL; k = node_next(k, NULL))
		if (k != n && k->tag == TAG_details && k->open && (other =
		    node_attr(k, "name")) != NULL && strcmp(name, other) == 0) {
			k->open = false;
			node_set(p->doc, k, "open", NULL);
			page_layout(p, k);
		}
}

/* Something in a <picture> is new: another source can be the one that fits. */
void
page_source(struct page *p, struct node *n)
{
	struct node *k = n->parent;
	const char *v;
	char *link, *url;

	if (k == NULL || k->tag != TAG_picture)
		return;
	for (k = k->first; k != NULL; k = k->next) {
		if (k->type != NODE_ELEMENT || k->tag != TAG_img || (v =
		    source_for(p, k)) == NULL || (link = srcset(v)) == NULL)
			continue;
		url = url_join(p->doc->base, link);
		free(link);
		if (url != NULL && (k->pic_url == NULL || strcmp(url,
		    k->pic_url) != 0)) {
			k->pic = NULL;
			k->pic_url = NULL;
			k->pic_failed = false;
			picture_want(p, k);
			page_layout(p, k);
		}
		free(url);
	}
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
	case TAG_source:
		page_source(p, n);
		break;
	case TAG_video:
		/* Until there's a picture of the film itself */
		if (strcmp(name, "poster") == 0 && (n->pic == NULL ||
		    !n->pic->film)) {
			n->pic = NULL;
			n->pic_url = NULL;
			n->pic_failed = false;
			if (v != NULL)
				picture_want(p, n);
			page_layout(p, n);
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
			page_details(p, n, v != NULL);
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
	case TAG_iframe:
		if ((strcmp(name, "src") == 0 || strcmp(name, "srcdoc") == 0) &&
		    inner_of(p, n) != NULL)
			inner_node(p, n);
		break;
	default:
		break;
	}
}

struct entry *
page_picture(const struct page *p, const struct node *n)
{
	(void)p;
	return n->pic_url != NULL ? entry_get(n->pic_url, WHAT_PICTURE) : NULL;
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
		if (w.entry->what == WHAT_PICTURE && (w.node->tag != TAG_video
		    || w.node->pic == NULL || !w.node->pic->film)) {
			if (w.node->pic == NULL && w.entry->pic != NULL)
				page_layout(p, w.node);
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
	free(p->url);
	p->url = xstrdup(url);
	free(p->doc->url);
	p->doc->url = xstrdup(url);
	if (!replace)
		p->npast++;
	free(p->state);
	p->state = xstrdup(state);
	p->need_style = p->need_all = true;
	page_visited(p->url);
	if (about.moved != NULL)
		about.moved(p, replace);
}

/* Make the styles again if there are rules for that. */
static void
cares(struct page *p, const struct node *was, const struct node *is, char what)
{
	struct sheet **s = xmalloc(sizeof(*s) * (size_t)(p->nslots + 1));
	const struct node *n, *other;
	int k = 0, i, round;

	sheets_all(p, s, NULL, &k);
	for (round = 0; round < 2; round++)
		for (n = round == 0 ? was : is; n != NULL; n =
		    flat_up(n)) {
			/* Is it the same for this one as before? */
			for (other = round == 0 ? is : was; other != NULL &&
			    other != n; other = flat_up(other))
				;
			if (other != NULL)
				break;
			for (i = 0; n->type == NODE_ELEMENT && i < k; i++)
				if (css_cares(s[i], n, what)) {
					p->need_style = p->soon = true;
					p->need_all = p->need_all ||
					    !css_mark_kind(p->styles,
					    (struct node *)(uintptr_t)n, what);
					break;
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
	for (; n != NULL; n = flat_up(n)) {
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
