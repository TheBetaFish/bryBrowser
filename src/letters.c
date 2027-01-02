/* SPDX-License-Identifier: 0BSD */
/* From CSS Fonts: which font a letter comes from */
#include "letters.h"

#include <sys/mman.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct face {
	struct face *next;		/* of all there ever were */
	char *key;			/* what the rule says */
	char *family;
	bool italic;
	int light, heavy;		/* weights it's for */
	uint32_t *range;		/* pairs; none is everything */
	int nranges;
	char **url;
	int nurls, at;
	bool wanted;
	const void *who;
	const struct typeface *font;
	int ticket;			/* of an installed one; or 0 */
};

struct use {
	struct face *f;
	bool bold, slant;
};

struct faces {
	struct faces *next;
	char *family;
	int weight, turn;
	bool italic;
	struct use *use;
	int n, room;
	struct {			/* what was found before */
		uint32_t ch;
		int turn, glyph, use;
	} hit[256];
};

struct typecase {
	char *said;			/* all the rules, to see changes */
	struct face **now;
	int n;
	struct face *all;
	struct faces *made;
	int turn;			/* of the rules */
};

static int
hex_value(char c)
{
	return is_digit(c) ? c - '0' : lower(c) >= 'a' && lower(c) <= 'f' ?
	    lower(c) - 'a' + 10 : -1;
}

static struct typecase *here, plain;	/* before the page has any rules */
static int came = 1;			/* goes up with each new font */
static bool wants;

enum { INSTALLED_MOST = 400, SPARES_MOST = 48 };
int (*letters_ask)(int ticket, const char *what, size_t *size, int *at);
static char *names_all;			/* of installed ones */
static const char **names;
static int nnames, names_turn;
static char tongue[24];
static struct face *asked[INSTALLED_MOST];	/* by ticket, from 1 */
static int nasked;
static struct spare { struct face *f; bool bold, italic; } spare[SPARES_MOST];
static int nspares;

/* ---- The rules ---- */

static void
ranges_read(struct face *f, const char *text)
{
	struct span all = { text, strlen(text) }, one;

	while (span_next(&all, &one, ',') && f->nranges < 10000) {
		const char *p = one.s, *end = one.s + one.n;
		uint32_t a = 0, b = 0;
		int v;

		if (end - p < 3 || lower(p[0]) != 'u' || p[1] != '+')
			continue;
		for (p += 2; p < end && (*p == '?' || hex_value(*p) >= 0) && b <
		    0x1000000; p++) {
			v = *p == '?' ? 0 : hex_value(*p);
			a = a * 16 + (uint32_t)v;
			b = b * 16 + (*p == '?' ? 15 : (uint32_t)v);
		}
		if (p < end && *p == '-')
			for (b = 0, p++; p < end && hex_value(*p) >= 0 && b <
			    0x1000000; p++)
				b = b * 16 + (uint32_t)hex_value(*p);
		if (f->nranges % 16 == 0)
			f->range = xrealloc(f->range, sizeof(*f->range) * 2 *
			    (size_t)(f->nranges + 16));
		f->range[f->nranges * 2] = a;
		f->range[f->nranges * 2 + 1] = b;
		f->nranges++;
	}
	if (f->nranges == 0) {		/* it made no sense */
		f->range = xrealloc(f->range, sizeof(*f->range) * 2);
		f->range[0] = 0;
		f->range[1] = 0x10ffff;
		f->nranges = 1;
	}
}

/* src: url(a.woff2) format("woff2"), url(a.ttf). Fonts of the system are the
 * desktop's, whatever their name is. */
static void
sources_read(struct face *f, const char *text, const char *base)
{
	struct span all = { text, strlen(text) }, one, piece, in;

	while (span_next(&all, &one, ',') && f->nurls < 16) {
		char *link = NULL, *url;
		bool good = true, told = false;

		while (span_next(&one, &piece, ' ')) {
			if (link == NULL)
				link = css_url(piece);
			else if (span_call(piece, "format", &in)) {
				char *kind = css_string(in);

				told = true;
				good = starts(kind, "woff") || starts(kind,
				    "truetype") || starts(kind, "opentype");
				free(kind);
			}
		}
		if (link == NULL)
			continue;
		if (!told && (find_in(link, ".eot") != NULL || find_in(link,
		    ".svg") != NULL))
			good = false;
		url = good ? url_join(base, link) : NULL;
		free(link);
		if (url == NULL)
			continue;
		f->url = xrealloc(f->url, sizeof(*f->url) * (size_t)(f->nurls +
		    1));
		f->url[f->nurls++] = url;
	}
}

int
letters_turn(void)
{
	return came;
}

struct typecase *
typecase_new(void)
{
	came++;
	return xcalloc(1, sizeof(struct typecase));
}

void
typecase_free(struct typecase *t)
{
	struct face *f;
	struct faces *g;
	int i;

	if (t == NULL)
		return;
	if (here == t)
		here = NULL;
	while ((f = t->all) != NULL) {
		t->all = f->next;
		for (i = 0; i < f->nurls; i++)
			free(f->url[i]);
		free(f->url);
		free(f->range);
		free(f->family);
		free(f->key);
		free(f);
	}
	while ((g = t->made) != NULL) {
		t->made = g->next;
		free(g->use);
		free(g->family);
		free(g);
	}
	free(t->now);
	free(t->said);
	free(t);
}

void
typecase_use(struct typecase *t)
{
	here = t;
}

int
typecase_turn(void)
{
	return (here != NULL ? here->turn : 0) + names_turn * 1000000;
}

static void
rule_say(struct buf *b, const struct face_rule *r, const char *base)
{
	buf_printf(b, "%s\n%s\n%s\n%s\n%d %d %d\n", r->family, r->src, base,
	    r->range != NULL ? r->range : "", r->light, r->heavy, r->italic);
}

void
typecase_rules(struct typecase *t, struct sheet *const *sheets, int n,
    const struct surround *around)
{
	struct buf all = { 0 }, key = { 0 };
	const struct face_rule *r;
	struct face *f;
	int i, k, room = 0;

	buf_add(&all, "", 0);
	for (i = 0; i < n; i++)
		for (k = 0; k < css_faces(sheets[i]); k++)
			if ((r = css_face(sheets[i], k, around)) != NULL)
				rule_say(&all, r, css_base(sheets[i]));
	if (strcmp(t->said != NULL ? t->said : "", all.p) == 0) {
		buf_free(&all);
		return;
	}
	free(t->said);
	t->said = all.p;
	t->turn++;
	t->n = 0;
	for (i = 0; i < n; i++)
		for (k = 0; k < css_faces(sheets[i]); k++) {
			r = css_face(sheets[i], k, around);
			if (r == NULL || t->n >= 20000)
				continue;
			key.n = 0;
			rule_say(&key, r, css_base(sheets[i]));
			for (f = t->all; f != NULL; f = f->next)
				if (strcmp(f->key, key.p) == 0)
					break;
			if (f == NULL) {
				f = xcalloc(1, sizeof(*f));
				f->key = xstrdup(key.p);
				f->family = xstrdup(r->family);
				f->italic = r->italic;
				f->light = r->light;
				f->heavy = r->heavy;
				if (r->range != NULL)
					ranges_read(f, r->range);
				sources_read(f, r->src, css_base(sheets[i]));
				f->next = t->all;
				t->all = f;
			}
			if (t->n == room) {
				room = room > 0 ? room * 2 : 16;
				t->now = xrealloc(t->now, sizeof(*t->now) *
				    (size_t)room);
			}
			t->now[t->n++] = f;
		}
	buf_free(&key);
}

/* ---- Finding ---- */

/* ---- What's installed ---- */

void
letters_tongue(const char *lang)
{
	size_t i;

	for (i = 0; i + 1 < sizeof(tongue) && lang != NULL && (is_digit(lang[i])
	    || (lower(lang[i]) >= 'a' && lower(lang[i]) <= 'z') || lang[i] ==
	    '-'); i++)
		tongue[i] = (char)lower(lang[i]);
	tongue[i] = '\0';
}

static int
name_order(const void *a, const void *b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

void
letters_installed(const char *list)
{
	int room = 0;
	char *s;

	if (strcmp(list, names_all != NULL ? names_all : "") == 0)
		return;
	free(names_all);
	names_all = xstrdup(list);
	free(names);
	names = NULL;
	nnames = 0;
	s = xstrdup(list);		/* until the end */
	while (*s != '\0') {
		if (nnames == room) {
			room = room > 0 ? room * 2 : 64;
			names = xrealloc(names, sizeof(*names) * (size_t)room);
		}
		names[nnames++] = s;
		s += strcspn(s, "\n");
		if (*s != '\0')
			*s++ = '\0';
	}
	if (nnames > 0)
		qsort(names, (size_t)nnames, sizeof(*names), name_order);
	names_turn++;
	came++;
}

static bool
installed(const char *name)
{
	return nnames > 0 && bsearch(&name, names, (size_t)nnames,
	    sizeof(*names), name_order) != NULL;
}

static void
file_put(struct face *f, int fd, size_t size, int at)
{
	void *p = fd >= 0 && size > 0 ? mmap(NULL, size, PROT_READ, MAP_PRIVATE,
	    fd, 0) : MAP_FAILED;

	if (fd >= 0)
		close(fd);
	f->at = 1;
	if (p == MAP_FAILED)
		return;
	f->font = typeface_open(p, size, at);
	if (f->font == NULL)
		munmap(p, size);
	else
		f->italic = typeface_italic(f->font);
}

void
letters_came(int ticket, int fd, size_t size, int at)
{
	if (ticket < 1 || ticket > nasked || asked[ticket - 1]->font != NULL) {
		if (fd >= 0)
			close(fd);
		return;
	}
	file_put(asked[ticket - 1], fd, size, at);
	came++;
}

/* The one that is the answer to this, which is asked when it's needed */
static struct face *
face_ask(const char *what, const char *name, int weight, bool italic)
{
	char *q = xprintf("%s\n%s\n%d\n%d\n%s", what, name, weight, italic,
	    tongue);
	struct face *f;
	int i;

	for (i = 0; i < nasked; i++)
		if (strcmp(asked[i]->key, q) == 0) {
			free(q);
			return asked[i];
		}
	if (nasked == INSTALLED_MOST || letters_ask == NULL) {
		free(q);
		return NULL;
	}
	f = xcalloc(1, sizeof(*f));
	f->key = q;
	f->nurls = 1;
	f->italic = italic;
	asked[nasked++] = f;
	f->ticket = nasked;
	return f;
}

/* True if it's there by now */
static bool
face_here(struct face *f)
{
	size_t size = 0;
	int at = 0, fd;

	if (!f->wanted && f->font == NULL) {
		f->wanted = true;
		fd = letters_ask(f->ticket, f->key, &size, &at);
		if (fd != FONT_LATER)
			file_put(f, fd, size, at);
	}
	return f->font != NULL;
}

bool
letters_spare(uint32_t ch, int weight, bool italic, bool picture,
    struct glyph_of *g)
{
	static struct { uint32_t ch; int turn, spare, glyph; } known[1024];
	/* How often nobody had one of these, to ask no more some day */
	static uint8_t none[0x400][2];
	bool bold = weight >= 600 && !picture;
	unsigned k;
	int i, glyph = 0;
	struct face *f;
	char text[16];

	if (nnames == 0 || ch > 0x3ffff)
		return false;
	italic = italic && !picture;
	k = ((ch * 2 + bold) * 2 + italic) * 2 + picture;
	if (known[k % COUNT(known)].ch == k && known[k % COUNT(known)].turn ==
	    came) {
		i = known[k % COUNT(known)].spare;
		glyph = known[k % COUNT(known)].glyph;
	} else {
		for (i = 0; i < nspares; i++)
			if (spare[i].bold == bold && spare[i].italic == italic
			    && spare[i].f->font != NULL && (!picture ||
			    typeface_pictures(spare[i].f->font)) && (glyph =
			    typeface_find(spare[i].f->font, ch)) != 0)
				break;
		if (glyph == 0 && nspares < SPARES_MOST && none[ch >> 8]
		    [picture] < 4) {
			snprintf(text, sizeof(text), "%x", ch);
			f = face_ask(picture ? "picture" : "letter", text,
			    bold ? 700 : 400, italic);
			if (f != NULL && !f->wanted) {
				if (face_here(f))
					glyph = typeface_find(f->font, ch);
				i = nspares;
				/* Later, it's a letter of that one. */
				if (glyph != 0 || f->at == 0)
					spare[nspares++] = (struct spare){ f,
					    bold, italic };
				else
					none[ch >> 8][picture]++;
			}
		}
		known[k % COUNT(known)].ch = k;
		known[k % COUNT(known)].turn = came;
		known[k % COUNT(known)].spare = i;
		known[k % COUNT(known)].glyph = glyph;
	}
	if (glyph == 0)
		return false;
	g->font = spare[i].f->font;
	g->glyph = glyph;
	g->bold = bold && !typeface_bold(g->font) && !typeface_pictures(
	    g->font);
	g->slant = italic && !typeface_italic(g->font) && !typeface_pictures(
	    g->font);
	return true;
}

/* How far off it is: the smaller, the better */
static int
off_by(const struct face *f, int weight, bool italic)
{
	int by = f->italic != italic ? 10000 : 0;

	if (weight >= f->light && weight <= f->heavy)
		return by;
	if (weight >= 400 && weight <= 500) {
		if (f->light > weight && f->light <= 500)
			return by + f->light - weight;
		return by + (f->heavy < weight ? 1000 + weight - f->heavy :
		    2000 + f->light);
	}
	if (weight < 400)
		return by + (f->heavy < weight ? weight - f->heavy : 2000 +
		    f->light);
	return by + (f->light > weight ? f->light - weight : 2000 + weight -
	    f->heavy);
}

/* The desktop's own letters are meant: nothing after this counts. If there are
 * others that fit the name better, those are used. */
static bool
ends(const char *name)
{
	static const char *const names[] = { "sans-serif", "serif",
	    "monospace", "cursive", "fantasy", "system-ui", "ui-sans-serif",
	    "ui-serif", "ui-monospace", "ui-rounded", "-apple-system",
	    "blinkmacsystemfont", "arial", "helvetica", "times",
	    "times new roman", "courier", "courier new" };
	int i;

	for (i = 0; i < COUNT(names); i++)
		if (same(name, names[i]))
			return true;
	return false;
}

static void
use_add(struct faces *g, struct face *f, bool bold, bool slant)
{
	if (g->n == g->room) {
		g->room = g->room > 0 ? g->room * 2 : 4;
		g->use = xrealloc(g->use, sizeof(*g->use) * (size_t)g->room);
	}
	g->use[g->n++] = (struct use){ f, bold, slant };
}

/* One that no rule of the page is about. True if nothing after it counts */
static bool
installed_add(struct faces *g, const char *said, int weight, bool italic)
{
	static const char *const last[] = { "serif", "sans-serif", "monospace",
	    "cursive", "fantasy", "math", "emoji", "ui-serif",
	    "ui-monospace", "ui-rounded", "ui-sans-serif", "system-ui" };
	char *name = xstrdup(said);
	struct face *f = NULL;
	int i, kind = -1;
	char *p;

	for (p = name; *p != '\0'; p++)
		*p = (char)lower(*p);
	for (i = 0; i < COUNT(last); i++)
		if (strcmp(name, last[i]) == 0)
			kind = i;
	/* The last ones are the desktop's. */
	if (kind < 8 && installed(kind == 3 || kind == 4 ? "sans-serif" :
	    name))
		f = face_ask("name", kind == 3 || kind == 4 ? "sans-serif" :
		    name, (weight + 50) / 100 * 100, italic);
	if (f != NULL)
		use_add(g, f, weight >= 600, italic);
	free(name);
	return kind >= 0;
}

const struct faces *
faces_for(const char *family, int weight, bool italic)
{
	struct faces *g;
	struct span all, one;
	bool last = false;

	if (here == NULL)
		here = &plain;
	if (nnames == 0 && (here->n == 0 || family == NULL))
		return NULL;
	if (family == NULL)
		family = "serif";
	for (g = here->made; g != NULL; g = g->next)
		if (g->turn == typecase_turn() && g->weight == weight &&
		    g->italic ==
		    italic && strcmp(g->family, family) == 0)
			return g->n > 0 ? g : NULL;
	g = xcalloc(1, sizeof(*g));
	g->family = xstrdup(family);
	g->weight = weight;
	g->italic = italic;
	g->turn = typecase_turn();
	g->next = here->made;
	here->made = g;
	all = (struct span){ family, strlen(family) };
	while (!last && span_next(&all, &one, ',')) {
		char *name = css_string(one);
		int i, best = 1 << 30, off;

		for (i = 0; i < here->n; i++)
			if (here->now[i]->nurls > 0 && same(here->now[i]->
			    family, name) && (off = off_by(here->now[i], weight,
			    italic)) < best)
				best = off;
		/* The last rule comes first. */
		for (i = here->n - 1; i >= 0; i--) {
			struct face *f = here->now[i];

			if (f->nurls == 0 || !same(f->family, name) ||
			    off_by(f, weight, italic) != best)
				continue;
			use_add(g, f, weight >= 600, italic && !f->italic);
		}
		if (best == 1 << 30)
			last = nnames > 0 ? installed_add(g, name, weight,
			    italic) : ends(name);
		free(name);
	}
	if (!last && nnames > 0)
		installed_add(g, "serif", weight, italic);
	return g->n > 0 ? g : NULL;
}

static bool
covers(const struct face *f, uint32_t ch)
{
	int i;

	for (i = 0; i < f->nranges; i++)
		if (ch >= f->range[i * 2] && ch <= f->range[i * 2 + 1])
			return true;
	return f->nranges == 0;
}

bool
faces_find(const struct faces *f, uint32_t ch, struct glyph_of *g)
{
	/* It's only what was found before that changes. */
	struct faces *own = (struct faces *)f;
	int at = (int)(ch % COUNT(f->hit)), i, glyph = 0;

	if (f->hit[at].ch != ch || f->hit[at].turn != came) {
		for (i = 0; i < f->n; i++) {
			struct face *k = f->use[i].f;

			if (!covers(k, ch))
				continue;
			if (k->font == NULL && !(k->ticket != 0 &&
			    face_here(k))) {
				if (k->ticket == 0 && !k->wanted && k->at <
				    k->nurls)
					k->wanted = wants = true;
				continue;
			}
			glyph = typeface_find(k->font, ch);
			if (glyph != 0)
				break;
		}
		own->hit[at].ch = ch;
		own->hit[at].turn = came;
		own->hit[at].glyph = glyph;
		own->hit[at].use = i;
	}
	if (f->hit[at].glyph == 0)
		return false;
	i = f->hit[at].use;
	g->font = f->use[i].f->font;
	g->glyph = f->hit[at].glyph;
	g->bold = f->use[i].bold && !typeface_bold(g->font);
	g->slant = f->use[i].slant && !(f->use[i].f->ticket != 0 &&
	    f->use[i].f->italic);
	return true;
}

const struct typeface *
faces_first(const struct faces *f)
{
	int i;

	for (i = 0; i < f->n; i++)
		if ((f->use[i].f->font != NULL || (f->use[i].f->ticket != 0 &&
		    face_here(f->use[i].f))) && covers(f->use[i].f, ' '))
			return f->use[i].f->font;
	return NULL;
}

/* ---- Getting them ---- */

struct face *
typecase_next(struct typecase *t, const char **url)
{
	struct face *f;

	if (!wants || t == NULL)
		return NULL;
	for (f = t->all; f != NULL; f = f->next)
		if (f->wanted && f->who == NULL && f->font == NULL && f->at <
		    f->nurls) {
			*url = f->url[f->at];
			return f;
		}
	wants = false;
	return NULL;
}

void
face_wait(struct face *f, const void *who)
{
	f->who = who;
	if (who == NULL)		/* nobody gets it from there */
		f->at++;
}

void
typecase_came(struct typecase *t, const void *who, const struct typeface *font)
{
	struct face *f;

	for (f = t != NULL ? t->all : NULL; f != NULL; f = f->next) {
		if (f->who != who || f->font != NULL)
			continue;
		if (font != NULL)
			f->font = font;
		else {
			f->who = NULL;
			f->at++;
			wants = true;
		}
		came++;
	}
}

bool
typecase_busy(const struct typecase *t)
{
	const struct face *f;

	for (f = t != NULL ? t->all : NULL; f != NULL; f = f->next)
		if (f->wanted && f->font == NULL && f->at < f->nurls)
			return true;
	return false;
}
