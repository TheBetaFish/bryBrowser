/* SPDX-License-Identifier: 0BSD */
/* From text to a tree, along the lines of the HTML standard. Real pages are full
 * of mistakes, and the standard says what's meant by most of them; here is what
 * matters of that. */
#include "dom.h"

#include <stdlib.h>
#include <string.h>

#include "entities.h"

enum {
	DEEP = 400,		/* no deeper than this */
	NODES = 600000,
};

static const char *const tag_names[] = {
	"",
#define T(name) #name,
	TAGS(T)
#undef T
};

static const char *tag_words[TAG_COUNT];	/* interned */

struct parser {
	struct doc *d;
	const char *p, *end;
	struct node *open[DEEP + 8];	/* what isn't closed yet */
	int nopen;
	struct node *format[32];	/* <b> and the like, that go on */
	int nformat;
	struct node *form;
	bool in_head;		/* nothing of the body has come yet */
	enum { AT_START, AT_HTML, AT_HEAD, AT_NECK, AT_BODY, AT_FEET, AT_END }
	    where;		/* for comments and spaces */
	bool part;		/* it's for the inside of an element */
	bool skip_newline;
};

/* ---- The tree ---- */

const char *
node_attr(const struct node *n, const char *name)
{
	int i;

	for (i = 0; i < n->nattrs; i++)
		if (n->attrs[i].name[0] == name[0] && strcmp(n->attrs[i].name,
		    name) == 0)
			return n->attrs[i].value;
	return NULL;
}

struct node *
node_next(const struct node *n, const struct node *within)
{
	if (n->first != NULL)
		return n->first;
	while (n != within && n != NULL) {
		if (n->next != NULL)
			return n->next;
		n = n->parent;
	}
	return NULL;
}

struct node *
node_next_all(const struct node *n, const struct node *within)
{
	if (n->shadow != NULL)
		return n->shadow;
	if (n->first != NULL)
		return n->first;
	while (n != within && n != NULL) {
		if (n->type == NODE_FRAGMENT && n->host != NULL) {
			n = n->host;
			if (n->first != NULL)
				return n->first;
			continue;
		}
		if (n->next != NULL)
			return n->next;
		n = n->parent != NULL ? n->parent : n->host;
	}
	return NULL;
}

struct node *
flat_up(const struct node *n)
{
	struct node *up = n->slot != NULL ? n->slot : n->parent;

	return up != NULL && up->type == NODE_FRAGMENT && up->host != NULL ?
	    up->host : up;
}

struct node *
flat_next(const struct node *n, const struct node *within)
{
	struct node *k = flat_first(n);

	return k != NULL ? k : flat_past(n, within);
}

/* The one after n and all in it */
struct node *
flat_past(const struct node *n, const struct node *within)
{
	struct node *k;

	while (n != within && n != NULL) {
		if ((k = flat_beside(n)) != NULL)
			return k;
		n = flat_up(n);
	}
	return NULL;
}

void
node_look(struct node *n)
{
	while ((n = flat_up(n)) != NULL && !n->below)
		n->below = true;
}

void
slots_clear(struct doc *d)
{
	struct node *n, *next;
	int i;

	d->slots_full = false;
	for (i = 0; i < d->nslots; i++) {
		for (n = d->slots[i]->slotted; n != NULL; n = next) {
			next = n->slot_next;
			n->slot = n->slot_next = NULL;
		}
		d->slots[i]->slotted = NULL;
	}
	d->nslots = 0;
}

/* Nothing in there is shown. */
static void
unseen(struct node *top)
{
	struct node *n;

	for (n = top; n != NULL; n = node_next_all(n, top))
		n->style = n->before = n->after = n->backdrop = NULL;
}

static void
slots_of(struct doc *d, struct node *host)
{
	struct node *slot[64], *last[64], *n;
	const char *name[64], *v;
	int nslots = 0, i;

	for (n = host->shadow->first; n != NULL && nslots < COUNT(slot); n =
	    node_next(n, host->shadow)) {
		if (n->type != NODE_ELEMENT || n->tag != TAG_slot)
			continue;
		v = node_attr(n, "name");
		slot[nslots] = n;
		last[nslots] = NULL;
		name[nslots++] = v != NULL ? v : "";
	}
	for (n = host->first; n != NULL; n = n->next) {
		if (n->type != NODE_ELEMENT && n->type != NODE_TEXT)
			continue;
		v = n->type == NODE_ELEMENT ? node_attr(n, "slot") : NULL;
		for (i = 0; i < nslots && strcmp(name[i], v != NULL ? v :
		    "") != 0; i++)
			;
		if (i == nslots) {
			unseen(n);
			continue;
		}
		n->slot = slot[i];
		if (last[i] != NULL)
			last[i]->slot_next = n;
		else
			slot[i]->slotted = n;
		last[i] = n;
	}
	for (i = 0; i < nslots; i++) {
		if (slot[i]->slotted == NULL)
			continue;
		for (n = slot[i]->first; n != NULL; n = n->next)
			unseen(n);
		if (d->nslots == d->slots_room) {
			d->slots_room = d->slots_room * 2 + 16;
			d->slots = xrealloc(d->slots, sizeof(*d->slots) *
			    (size_t)d->slots_room);
		}
		d->slots[d->nslots++] = slot[i];
	}
}

void
slots_fill(struct doc *d)
{
	struct node *n;

	slots_clear(d);
	d->slots_full = d->slots_new = true;
	if (d->shadows == 0)
		return;
	for (n = d->root; n != NULL; n = node_next_all(n, NULL))
		if (n->shadow != NULL)
			slots_of(d, n);
}

struct node *
node_after(const struct node *n, const struct node *within)
{
	while (n != within && n != NULL) {
		if (n->next != NULL)
			return n->next;
		n = n->parent;
	}
	return NULL;
}

struct node *
node_find(struct node *within, enum tag tag)
{
	struct node *n;

	for (n = within; n != NULL; n = node_next(n, within))
		if (n->type == NODE_ELEMENT && n->tag == tag)
			return n;
	return NULL;
}

struct node *
node_up(struct node *n, enum tag tag)
{
	while (n != NULL && !(n->type == NODE_ELEMENT && n->tag == tag))
		n = n->parent;
	return n;
}

void
node_text(const struct node *n, struct buf *out)
{
	const struct node *k;

	for (k = n; k != NULL; k = node_next(k, n))
		if (k->type == NODE_TEXT)
			buf_add(out, k->text, k->text_len);
}

static void
append(struct node *to, struct node *n)
{
	n->parent = to;
	n->prev = to->last;
	n->next = NULL;
	if (to->last != NULL)
		to->last->next = n;
	else
		to->first = n;
	to->last = n;
}

static void
insert_before(struct node *at, struct node *n)
{
	n->parent = at->parent;
	n->next = at;
	n->prev = at->prev;
	if (at->prev != NULL)
		at->prev->next = n;
	else
		at->parent->first = n;
	at->prev = n;
}

static struct node *
element(struct parser *s, enum tag tag, const char *name)
{
	struct node *n = arena_get(&s->d->arena, sizeof(*n));

	n->type = NODE_ELEMENT;
	n->tag = tag;
	n->name = name;
	s->d->nodes++;
	return n;
}

static enum tag
tag_of(const char *word)
{
	static struct { const char *word; enum tag tag; } table[512];
	unsigned h, i;

	if (tag_words[1] == NULL)
		for (i = 1; i < TAG_COUNT; i++) {
			tag_words[i] = intern(tag_names[i],
			    strlen(tag_names[i]));
			for (h = (unsigned)((uintptr_t)tag_words[i] >> 3) %
			    512; table[h].word != NULL; h = (h + 1) % 512)
				;
			table[h].word = tag_words[i];
			table[h].tag = (enum tag)i;
		}
	for (h = (unsigned)((uintptr_t)word >> 3) % 512; table[h].word != NULL;
	    h = (h + 1) % 512)
		if (table[h].word == word)
			return table[h].tag;
	return TAG_OTHER;
}

bool
node_is_block(enum tag t)
{
	switch (t) {
	case TAG_address: case TAG_article: case TAG_aside: case TAG_blockquote:
	case TAG_center: case TAG_details: case TAG_dialog: case TAG_dir:
	case TAG_div: case TAG_dl: case TAG_fieldset: case TAG_figcaption:
	case TAG_figure: case TAG_footer: case TAG_form: case TAG_h1:
	case TAG_h2: case TAG_h3: case TAG_h4: case TAG_h5: case TAG_h6:
	case TAG_header: case TAG_hgroup: case TAG_hr: case TAG_main:
	case TAG_menu: case TAG_nav: case TAG_ol: case TAG_p:
	case TAG_plaintext: case TAG_pre: case TAG_search: case TAG_section:
	case TAG_summary: case TAG_table: case TAG_ul: case TAG_xmp:
		return true;
	default:
		return false;
	}
}

static bool
is_void(enum tag t)
{
	switch (t) {
	case TAG_area: case TAG_base: case TAG_basefont: case TAG_bgsound:
	case TAG_br: case TAG_col: case TAG_embed: case TAG_frame: case TAG_hr:
	case TAG_img: case TAG_input: case TAG_link: case TAG_meta:
	case TAG_param: case TAG_source: case TAG_track: case TAG_wbr:
		return true;
	default:
		return false;
	}
}

static bool
is_format(enum tag t)
{
	switch (t) {
	case TAG_a: case TAG_b: case TAG_big: case TAG_code: case TAG_em:
	case TAG_font: case TAG_i: case TAG_nobr: case TAG_s: case TAG_small:
	case TAG_strike: case TAG_strong: case TAG_tt: case TAG_u:
		return true;
	default:
		return false;
	}
}

static bool
is_heading(enum tag t)
{
	return t >= TAG_h1 && t <= TAG_h6;
}

/* Belongs before the body */
static bool
is_head(enum tag t)
{
	switch (t) {
	case TAG_base: case TAG_basefont: case TAG_bgsound: case TAG_link:
	case TAG_meta: case TAG_noframes: case TAG_script: case TAG_style:
	case TAG_template: case TAG_title:
		return true;
	default:
		return false;
	}
}

/* What's inside of these can't see further out. */
static bool
is_wall(enum tag t)
{
	switch (t) {
	case TAG_button: case TAG_caption: case TAG_html: case TAG_object:
	case TAG_marquee: case TAG_table: case TAG_td: case TAG_template:
	case TAG_th:
		return true;
	default:
		return false;
	}
}

static struct node *
now(struct parser *s)
{
	return s->open[s->nopen - 1];
}

static void
pop(struct parser *s)
{
	if (s->nopen > 1)
		s->nopen--;
}

/* Is there such an open element, before a wall? Its place, or -1 */
static int
in_scope(struct parser *s, enum tag t)
{
	int i;

	for (i = s->nopen - 1; i > 0; i--) {
		if (s->open[i]->tag == t)
			return i;
		if (is_wall(s->open[i]->tag))
			return -1;
	}
	return -1;
}

static void
close_to(struct parser *s, int i)
{
	if (i > 0)
		s->nopen = i;
}

static void
close_p(struct parser *s)
{
	close_to(s, in_scope(s, TAG_p));
}

static void
format_drop(struct parser *s, struct node *n)
{
	int i;

	for (i = 0; i < s->nformat; i++)
		if (s->format[i] == n) {
			memmove(s->format + i, s->format + i + 1,
			    (size_t)(s->nformat - i - 1) *
			    sizeof(*s->format));
			s->nformat--;
			return;
		}
}

static bool
is_open(struct parser *s, const struct node *n)
{
	int i;

	for (i = s->nopen - 1; i > 0; i--)
		if (s->open[i] == n)
			return true;
	return false;
}

static void
push(struct parser *s, struct node *n)
{
	if (s->nopen < DEEP)
		s->open[s->nopen++] = n;
}

/* Who has had an id, so that it isn't looked for in all of the page. Nodes stay
 * for as long as their document does. Where too many have the same one, the
 * first of them is found soon anyway. */
struct called {
	struct called *next;
	const char *id;
	int n;
	struct node *is[6];
};

static struct called **
called_at(struct doc *d, const char *id)
{
	struct called **at = &d->called[((uintptr_t)id >> 4) * 2654435761u >>
	    7 & (d->called_room - 1)];

	while (*at != NULL && (*at)->id != id)
		at = &(*at)->next;
	return at;
}

static void
set_id(struct doc *d, struct node *n, const char *id)
{
	struct called *c, **at;
	size_t i;

	n->id = id;
	if (id == NULL)
		return;
	if (d->ncalled >= d->called_room) {
		struct called **was = d->called, *next;
		size_t room = d->called_room;

		d->called_room = room > 0 ? room * 2 : 64;
		d->called = xcalloc(d->called_room, sizeof(*d->called));
		for (i = 0; i < room; i++)
			for (c = was[i]; c != NULL; c = next) {
				next = c->next;
				at = called_at(d, c->id);
				c->next = *at;
				*at = c;
			}
		free(was);
	}
	at = called_at(d, id);
	if ((c = *at) == NULL) {
		c = *at = arena_get(&d->arena, sizeof(*c));
		c->id = id;
		d->ncalled++;
	}
	for (i = 0; i < COUNT(c->is) && (int)i < c->n; i++)
		if (c->is[i] == n)
			return;
	if (c->n < COUNT(c->is))
		c->is[c->n] = n;
	if (c->n <= COUNT(c->is))
		c->n++;
}

/* Scripts can find these by their names, too: window.search */
static void
set_name(struct doc *d, const struct node *n)
{
	if (n->tag == TAG_form || n->tag == TAG_img || n->tag == TAG_embed ||
	    n->tag == TAG_object)
		d->named = true;
}

/* <b> that a closed paragraph was in the middle of goes on in the next one. */
static void
reopen(struct parser *s)
{
	int i;

	for (i = 0; i < s->nformat; i++) {
		struct node *was = s->format[i], *n;

		if (was == NULL || is_open(s, was) || s->nopen >= DEEP)
			continue;
		n = element(s, was->tag, was->name);
		n->attrs = was->attrs;
		n->nattrs = was->nattrs;
		set_id(s->d, n, was->id);
		n->classes = was->classes;
		n->nclasses = was->nclasses;
		append(now(s), n);
		push(s, n);
		s->format[i] = n;
	}
}

/* Formats from inside of a wall don't go on outside. A NULL stands for one. */
static void
format_wall(struct parser *s)
{
	if (s->nformat < COUNT(s->format))
		s->format[s->nformat++] = NULL;
}

static void
format_unwall(struct parser *s)
{
	while (s->nformat > 0 && s->format[--s->nformat] != NULL)
		;
}

static void
body_begin(struct parser *s)
{
	struct doc *d = s->d;

	s->in_head = false;
	s->where = AT_BODY;
	if (d->body == NULL) {
		d->body = element(s, TAG_body, tag_words[TAG_body]);
		append(d->html, d->body);
	}
	s->nopen = 1;
	push(s, d->html);
	push(s, d->body);
}

/* Is it a template that parts of a table would go into? */
static bool
in_template(struct parser *s)
{
	int i;

	for (i = s->nopen - 1; i > 0; i--)
		if (s->open[i]->tag == TAG_table)
			return false;
		else if (s->open[i]->tag == TAG_template)
			return true;
	return false;
}

/* In a table, but not in a cell */
static bool
between_cells(struct parser *s)
{
	switch (now(s)->tag) {
	case TAG_table: case TAG_tbody: case TAG_thead: case TAG_tfoot:
	case TAG_tr:
		return true;
	default:
		return false;
	}
}

/* Things that aren't part of the table go in front of it. */
static void
place(struct parser *s, struct node *n)
{
	int i;

	if (between_cells(s)) {
		for (i = s->nopen - 1; i > 0 && s->open[i]->tag != TAG_table;
		    i--)
			;
		if (i > 0 && s->open[i]->parent != NULL) {
			insert_before(s->open[i], n);
			return;
		}
	}
	append(now(s), n);
}

/* ---- Characters ---- */

static int
entity_compare(const char *s, size_t n, const char *name)
{
	int c = strncmp(s, name, n);

	return c != 0 ? c : name[n] != '\0' ? -1 : 0;
}

static const char *
entity_find(const char *s, size_t n, bool *bare)
{
	int lo = 0, hi = COUNT(entities) - 1;

	while (lo <= hi) {
		int mid = (lo + hi) / 2;
		int c = entity_compare(s, n, entities[mid].name);

		if (c == 0) {
			*bare = entities[mid].bare;
			return entities[mid].text;
		}
		if (c < 0)
			hi = mid - 1;
		else
			lo = mid + 1;
	}
	return NULL;
}

/* After an &. Adds what it stands for, and returns where to go on, or NULL if
 * it doesn't stand for anything. */
static const char *
entity(const char *p, const char *end, struct buf *out, bool in_attr)
{
	/* Numbers from 128 to 159 mean the characters of Windows. */
	static const uint16_t windows[32] = { 0x20ac, 0x81, 0x201a, 0x192,
	    0x201e, 0x2026, 0x2020, 0x2021, 0x2c6, 0x2030, 0x160, 0x2039, 0x152,
	    0x8d, 0x17d, 0x8f, 0x90, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022,
	    0x2013, 0x2014, 0x2dc, 0x2122, 0x161, 0x203a, 0x153, 0x9d, 0x17e,
	    0x178 };
	const char *s = p, *text;
	bool bare;
	size_t n;

	if (p < end && *p == '#') {
		bool hex = p + 1 < end && lower(p[1]) == 'x';
		uint32_t c = 0;

		p += hex ? 2 : 1;
		for (s = p; p < end && (hex ? hex_digit(*p) >= 0 :
		    is_digit(*p)); p++)
			if (c < 0x110000)
				c = hex ? c * 16 + (uint32_t)hex_digit(*p) :
				    c * 10 + (uint32_t)(*p - '0');
		if (p == s)
			return NULL;
		if (p < end && *p == ';')
			p++;
		if (c >= 128 && c < 160)
			c = windows[c - 128];
		buf_utf8(out, c);
		return p;
	}
	while (p < end && p - s < 32 && (is_alpha(*p) || is_digit(*p)))
		p++;
	n = (size_t)(p - s);
	if (n == 0)
		return NULL;
	if (p < end && *p == ';' && (text = entity_find(s, n, &bare)) != NULL) {
		buf_str(out, text);
		return p + 1;
	}
	if (in_attr && p < end && *p == '=')
		return NULL;
	for (; n > 1; n--) {
		text = entity_find(s, n, &bare);
		if (text != NULL && bare && (!in_attr || s + n == p)) {
			buf_str(out, text);
			return s + n;
		}
	}
	return NULL;
}

static const char *
decoded(struct parser *s, const char *p, const char *end, size_t *len,
    bool in_attr)
{
	struct buf b = { 0 };
	const char *amp, *next, *r;

	if (memchr(p, '&', (size_t)(end - p)) == NULL &&
	    memchr(p, '\r', (size_t)(end - p)) == NULL) {
		*len = (size_t)(end - p);
		return arena_text(&s->d->arena, p, *len);
	}
	buf_add(&b, "", 0);
	while (p < end) {
		for (amp = p; amp < end && *amp != '&' && *amp != '\r'; amp++)
			;
		buf_add(&b, p, (size_t)(amp - p));
		p = amp;
		if (p == end)
			break;
		if (*p == '\r') {
			buf_char(&b, '\n');
			p += p + 1 < end && p[1] == '\n' ? 2 : 1;
			continue;
		}
		next = entity(p + 1, end, &b, in_attr);
		if (next == NULL) {
			buf_char(&b, '&');
			next = p + 1;
		}
		p = next;
	}
	r = arena_text(&s->d->arena, b.p, b.n);
	*len = b.n;
	buf_free(&b);
	return r;
}

static void
text_add(struct parser *s, const char *p, const char *end, bool raw)
{
	struct node *n, *last;
	const char *q;
	bool blank = true;
	size_t len;

	if (s->skip_newline) {
		s->skip_newline = false;
		if (p < end && *p == '\r')
			p++;
		if (p < end && *p == '\n')
			p++;
	}
	for (q = p; q < end && blank; q++)
		blank = is_space(*q);
	if (p < end && blank && s->in_head && s->d->scripts && now(s) ==
	    s->d->html && (s->where == AT_HEAD || s->where == AT_NECK)) {
		struct node *in = s->where == AT_HEAD ? s->d->head :
		    s->d->html;

		n = node_new(s->d, NODE_TEXT);
		n->text = arena_text(&s->d->arena, p, n->text_len = (size_t)
		    (end - p));
		append(in, n);
		return;
	}
	if (!blank && s->where > AT_BODY)
		s->where = AT_BODY;
	if (p == end || (blank && (s->in_head || now(s) == s->d->html)) ||
	    (blank && between_cells(s)))
		return;
	if (s->in_head || (now(s) == s->d->html && s->d->body != NULL))
		body_begin(s);
	if (!raw && !blank)
		reopen(s);
	last = now(s)->last;
	n = arena_get(&s->d->arena, sizeof(*n));
	n->type = NODE_TEXT;
	n->text = decoded(s, p, end, &len, false);
	n->text_len = len;
	if (raw)
		n->text = arena_text(&s->d->arena, p, n->text_len =
		    (size_t)(end - p));
	/* One text, not two in a row */
	if (last != NULL && last->type == NODE_TEXT && !between_cells(s) &&
	    last->text_len + len < 65536) {
		char *both = arena_get(&s->d->arena, last->text_len +
		    n->text_len + 1);

		memcpy(both, last->text, last->text_len);
		memcpy(both + last->text_len, n->text, n->text_len);
		last->text = both;
		last->text_len += n->text_len;
		return;
	}
	s->d->nodes++;
	place(s, n);
}

/* ---- Tags ---- */

static void
split_classes(struct parser *s, struct node *n, const char *v)
{
	const char *p;
	size_t most = 0;

	/* As many as there are: some pages give one thing a hundred. */
	for (p = v; *p != '\0'; p++)
		if (!is_space(*p) && (p == v || is_space(p[-1])))
			most++;
	n->classes = arena_get(&s->d->arena, sizeof(*n->classes) * most);
	while (*v != '\0') {
		while (is_space(*v))
			v++;
		for (p = v; *p != '\0' && !is_space(*p); p++)
			;
		if (p > v)
			n->classes[n->nclasses++] = intern(v, (size_t)(p - v));
		v = p;
	}
}

/* From after the name to after the >. */
static const char *
attributes(struct parser *s, const char *p, struct node *n, bool *closed)
{
	const char *end = s->end, *name, *value;
	struct attr list[64];
	size_t len;
	int i;

	*closed = false;
	for (;;) {
		while (p < end && (is_space(*p) || *p == '/')) {
			*closed = *p == '/';
			p++;
		}
		if (p >= end) {
			if (n != NULL)
				n->nattrs = 0;
			return end;
		}
		if (*p == '>')
			break;
		*closed = false;
		name = p++;
		while (p < end && !is_space(*p) && *p != '=' && *p != '>' &&
		    *p != '/')
			p++;
		len = (size_t)(p - name);
		while (p < end && is_space(*p))
			p++;
		value = "";
		i = n != NULL ? n->nattrs : COUNT(list);
		if (i < COUNT(list)) {
			int k;

			list[i].name = n->space != SPACE_HTML ? intern(name,
			    len) : intern_lower(name, len);
			for (k = 0; k < i; k++)
				if (list[k].name == list[i].name) {
					i = COUNT(list);	/* it's there */
					break;
				}
		}
		if (p < end && *p == '=') {
			p++;
			while (p < end && is_space(*p))
				p++;
			if (p < end && (*p == '"' || *p == '\'')) {
				char quote = *p++;

				value = p;
				while (p < end && *p != quote)
					p++;
				len = (size_t)(p - value);
				if (p < end)
					p++;
			} else {
				value = p;
				while (p < end && !is_space(*p) && *p != '>')
					p++;
				len = (size_t)(p - value);
			}
			if (i < COUNT(list))
				value = decoded(s, value, value + len, &len,
				    true);
		}
		if (i < COUNT(list)) {
			list[i].value = value;
			n->nattrs = i + 1;
		}
	}
	if (n != NULL && n->nattrs > 0) {
		n->attrs = arena_get(&s->d->arena, sizeof(*list) *
		    (size_t)n->nattrs);
		memcpy(n->attrs, list, sizeof(*list) * (size_t)n->nattrs);
		value = node_attr(n, "id");
		if (value != NULL && *value != '\0')
			set_id(s->d, n, intern(value, strlen(value)));
		if (node_attr(n, "name") != NULL)
			set_name(s->d, n);
		value = node_attr(n, "class");
		if (value != NULL)
			split_classes(s, n, value);
	}
	return p + 1;
}

/* <html> or <body> once more: only what's new counts. */
static void
merge(struct parser *s, struct node *to, const struct node *n)
{
	struct attr *all;
	int i, k = to->nattrs;

	if (n->nattrs == 0)
		return;
	all = arena_get(&s->d->arena, sizeof(*all) *
	    (size_t)(to->nattrs + n->nattrs));
	if (k > 0)
		memcpy(all, to->attrs, sizeof(*all) * (size_t)k);
	for (i = 0; i < n->nattrs; i++)
		if (node_attr(to, n->attrs[i].name) == NULL)
			all[k++] = n->attrs[i];
	to->attrs = all;
	to->nattrs = k;
	if (to->id == NULL)
		set_id(s->d, to, n->id);
	if (to->nclasses == 0) {
		to->classes = n->classes;
		to->nclasses = n->nclasses;
	}
}

static void
end_tag(struct parser *s, enum tag t, const char *name)
{
	int i;

	switch (t) {
	case TAG_html: case TAG_body:
		/* There may be more after it anyway. */
		if (s->where >= AT_BODY)
			s->where = t == TAG_html ? AT_END : AT_FEET;
		return;
	case TAG_head:
		if (s->where < AT_NECK)
			s->where = AT_NECK;
		return;
	case TAG_p:
		if (in_scope(s, TAG_p) < 0) {
			struct node *n;

			if (s->in_head)
				return;
			n = element(s, TAG_p, tag_words[TAG_p]);
			place(s, n);
			return;
		}
		close_p(s);
		return;
	case TAG_br:
		if (s->in_head)
			body_begin(s);
		place(s, element(s, TAG_br, tag_words[TAG_br]));
		return;
	case TAG_form:
		s->form = NULL;
		break;
	case TAG_table:
		for (i = s->nopen - 1; i > 0 && s->open[i]->tag != TAG_table;
		    i--)
			;
		if (i == 0)
			return;
		while (s->nopen > i + 1) {
			t = now(s)->tag;
			pop(s);
			if (t == TAG_td || t == TAG_th || t == TAG_caption)
				format_unwall(s);
		}
		pop(s);
		return;
	case TAG_td: case TAG_th: case TAG_caption: case TAG_tr: case TAG_tbody:
	case TAG_thead: case TAG_tfoot:
		for (i = s->nopen - 1; i > 0 && s->open[i]->tag != t; i--)
			if (s->open[i]->tag == TAG_table)
				return;
		if (i == 0)
			return;
		while (s->nopen > i) {
			t = now(s)->tag;
			pop(s);
			if (t == TAG_td || t == TAG_th || t == TAG_caption)
				format_unwall(s);
		}
		return;
	default:
		break;
	}
	if (is_heading(t)) {
		for (i = s->nopen - 1; i > 0; i--) {
			if (is_heading(s->open[i]->tag)) {
				close_to(s, i);
				return;
			}
			if (is_wall(s->open[i]->tag))
				return;
		}
		return;
	}
	if (is_format(t)) {
		struct node *n = NULL;
		int k;

		for (k = s->nformat - 1; k >= 0 && s->format[k] != NULL; k--)
			if (s->format[k]->tag == t) {
				n = s->format[k];
				break;
			}
		if (n == NULL)
			return;
		format_drop(s, n);
		for (i = s->nopen - 1; i > 0 && s->open[i] != n; i--)
			;
		if (i == 0)
			return;
		for (k = i + 1; k < s->nopen; k++)
			if (node_is_block(s->open[k]->tag) ||
			    is_wall(s->open[k]->tag) ||
			    s->open[k]->tag == TAG_li)
				break;
		if (k < s->nopen) {
			/* <b><p>x</b>y: the paragraph goes on without it. */
			memmove(s->open + i, s->open + i + 1,
			    (size_t)(s->nopen - i - 1) * sizeof(*s->open));
			s->nopen--;
		} else
			close_to(s, i);
		return;
	}
	for (i = s->nopen - 1; i > 0; i--) {
		if (s->open[i]->name == name && s->open[i]->tag != TAG_body &&
		    s->open[i]->tag != TAG_html) {
			if (is_wall(t))
				format_unwall(s);
			close_to(s, i);
			return;
		}
		if ((t == TAG_OTHER || !node_is_block(t)) &&
		    (node_is_block(s->open[i]->tag) ||
		    is_wall(s->open[i]->tag)))
			return;
		if (s->open[i]->tag == TAG_table || s->open[i]->tag ==
		    TAG_td || s->open[i]->tag == TAG_th)
			return;
	}
}

/* Make room for a part of a table, and close what's in the way. */
static bool
table_part(struct parser *s, enum tag t)
{
	int i, table;

	if (in_template(s)) {
		while (now(s)->tag != TAG_template) {
			enum tag o = now(s)->tag;

			if (((t == TAG_td || t == TAG_th) && o == TAG_tr) ||
			    (t == TAG_tr && (o == TAG_tbody || o ==
			    TAG_thead || o == TAG_tfoot)) || (t == TAG_col &&
			    o == TAG_colgroup))
				break;
			pop(s);
			if (o == TAG_td || o == TAG_th || o == TAG_caption)
				format_unwall(s);
		}
		return true;
	}
	for (table = s->nopen - 1; table > 0 && s->open[table]->tag !=
	    TAG_table; table--)
		;
	if (table == 0)
		return false;
	for (i = s->nopen - 1; i > table; i--) {
		enum tag o = s->open[i]->tag;

		if ((t == TAG_td || t == TAG_th) && o == TAG_tr)
			break;
		if (t == TAG_tr && (o == TAG_tbody || o == TAG_thead ||
		    o == TAG_tfoot))
			break;
		if (t == TAG_col && o == TAG_colgroup)
			break;
	}
	while (s->nopen > i + 1) {
		enum tag o = now(s)->tag;

		pop(s);
		if (o == TAG_td || o == TAG_th || o == TAG_caption)
			format_unwall(s);
	}
	if ((t == TAG_tr || t == TAG_td || t == TAG_th) && i == table) {
		struct node *n = element(s, TAG_tbody, tag_words[TAG_tbody]);

		append(now(s), n);
		push(s, n);
	}
	if ((t == TAG_td || t == TAG_th) && now(s)->tag != TAG_tr) {
		struct node *n = element(s, TAG_tr, tag_words[TAG_tr]);

		append(now(s), n);
		push(s, n);
	}
	return true;
}

/* Up to the end tag, whatever is in between */
static const char *
raw_end(struct parser *s, const char *p, const char *name)
{
	size_t n = strlen(name);

	for (; p < s->end; p++)
		if (p[0] == '<' && s->end - p > (ptrdiff_t)n + 2 &&
		    p[1] == '/' && same_n(p + 2, n, name) &&
		    (is_space(p[n + 2]) || p[n + 2] == '>' || p[n + 2] == '/'))
			return p;
	return s->end;
}

static void
start_tag(struct parser *s, struct node *n, bool closed)
{
	enum tag t = n->tag;
	int i;

	if (s->part && (t == TAG_html || t == TAG_head || t == TAG_body))
		return;
	if (t == TAG_html) {
		merge(s, s->d->html, n);
		if (s->where == AT_START)
			s->where = AT_HTML;
		return;
	}
	if (s->where < AT_HEAD)
		s->where = AT_HEAD;
	else if (s->where > AT_BODY)
		s->where = AT_BODY;
	if (t == TAG_head) {
		merge(s, s->d->head, n);
		return;
	}
	if (t == TAG_body) {
		if (s->in_head)
			body_begin(s);
		merge(s, s->d->body, n);
		return;
	}
	if (s->in_head) {
		if (is_head(t) || t == TAG_noscript) {
			/* Without scripts, all of it counts. */
			if (t == TAG_noscript && !s->d->scripts)
				return;
			append(s->d->head, n);
			if (!is_void(t))
				push(s, n);
			return;
		}
		body_begin(s);
	}
	switch (t) {
	case TAG_noscript:
		break;
	case TAG_table:
		if (!s->d->quirks)
			close_p(s);
		if (between_cells(s))
			end_tag(s, TAG_table, n->name);
		append(now(s), n);
		push(s, n);
		return;
	case TAG_caption: case TAG_colgroup: case TAG_col: case TAG_tbody:
	case TAG_thead: case TAG_tfoot: case TAG_tr: case TAG_td: case TAG_th:
		if (!table_part(s, t))
			return;
		append(now(s), n);
		if (t == TAG_col)
			return;
		push(s, n);
		if (t == TAG_td || t == TAG_th || t == TAG_caption)
			format_wall(s);
		return;
	case TAG_li:
		for (i = s->nopen - 1; i > 0; i--) {
			enum tag o = s->open[i]->tag;

			if (o == TAG_li) {
				close_to(s, i);
				break;
			}
			if (is_wall(o) || (node_is_block(o) && o != TAG_p &&
			    o != TAG_div && o != TAG_address))
				break;
		}
		close_p(s);
		break;
	case TAG_dd: case TAG_dt:
		for (i = s->nopen - 1; i > 0; i--) {
			enum tag o = s->open[i]->tag;

			if (o == TAG_dd || o == TAG_dt) {
				close_to(s, i);
				break;
			}
			if (is_wall(o) || (node_is_block(o) && o != TAG_p &&
			    o != TAG_div && o != TAG_address))
				break;
		}
		close_p(s);
		break;
	case TAG_option: case TAG_optgroup:
		if (now(s)->tag == TAG_option)
			pop(s);
		if (t == TAG_optgroup && now(s)->tag == TAG_optgroup)
			pop(s);
		break;
	case TAG_rt: case TAG_rp:
		if (now(s)->tag == TAG_rt || now(s)->tag == TAG_rp)
			pop(s);
		break;
	case TAG_button:
		i = in_scope(s, TAG_button);
		if (i > 0)
			end_tag(s, TAG_button, n->name);
		break;
	case TAG_form:
		if (s->form != NULL)
			return;
		s->form = n;
		break;
	case TAG_a: case TAG_nobr:
		for (i = s->nformat - 1; i >= 0 && s->format[i] != NULL; i--)
			if (s->format[i]->tag == t) {
				end_tag(s, t, n->name);
				break;
			}
		break;
	default:
		break;
	}
	if (is_heading(t) && is_heading(now(s)->tag))
		pop(s);
	if (node_is_block(t))
		close_p(s);
	else if (t != TAG_option && t != TAG_optgroup && !is_head(t) &&
	    t != TAG_li && t != TAG_dd && t != TAG_dt)
		reopen(s);
	n->form = s->form;
	n->open = t == TAG_details && node_attr(n, "open") != NULL;
	if (t == TAG_input && between_cells(s) && node_attr(n, "type") !=
	    NULL && same(node_attr(n, "type"), "hidden")) {
		append(now(s), n);
		return;
	}
	if (t == TAG_form && between_cells(s)) {
		append(now(s), n);	/* holds nothing, but is there */
		return;
	}
	if (is_head(t) && between_cells(s))
		append(now(s), n);
	else
		place(s, n);
	if (is_void(t) || (closed && t == TAG_OTHER))
		return;
	push(s, n);
	if (is_wall(t))
		format_wall(s);
	if (is_format(t)) {
		if (s->nformat == COUNT(s->format))
			format_drop(s, s->format[0]);
		if (s->nformat < COUNT(s->format))
			s->format[s->nformat++] = n;
	}
	s->skip_newline = t == TAG_pre || t == TAG_textarea;
}

/* An SVG in the page is a tree of its own, and is drawn from its text. */
static const char *
svg_end(struct parser *s, const char *p)
{
	int depth = 1;

	for (; p < s->end; p++) {
		if (*p != '<')
			continue;
		if (starts(p, "</svg")) {
			if (--depth == 0) {
				while (p < s->end && *p != '>')
					p++;
				return p < s->end ? p + 1 : p;
			}
		} else if (starts(p, "<svg") && (is_space(p[4]) ||
		    p[4] == '>'))
			depth++;
	}
	return s->end;
}

/* What's in it, as a tree for scripts: it has no rules but its own. */
static void
foreign(struct parser *s, struct node *top, const char *p, const char *end)
{
	const char *was_end = s->end;
	struct node *at = top;
	int deep = 0;

	s->end = end;
	while (p < end) {
		const char *q = memchr(p, '<', (size_t)(end - p));
		struct node *n;
		bool closed;
		size_t len;

		if (q == NULL)
			q = end;
		if (q > p) {
			n = node_new(s->d, NODE_TEXT);
			n->text = decoded(s, p, q, &n->text_len, false);
			append(at, n);
		}
		p = q;
		if (p >= end)
			break;
		if (starts(p, "<!--")) {
			for (q = p + 4; q < end && !starts(q, "-->"); q++)
				;
			n = node_new(s->d, NODE_COMMENT);
			n->text = arena_text(&s->d->arena, p + 4, n->text_len =
			    (size_t)(q - p - 4));
			append(at, n);
			p = q + 3;
			continue;
		}
		if (p + 1 < end && p[1] == '/') {
			if (at != top) {
				at = at->parent;
				deep--;
			}
			while (p < end && *p != '>')
				p++;
			p++;
			continue;
		}
		if (p + 1 >= end || !is_alpha(p[1])) {
			while (p < end && *p != '>')
				p++;
			p++;
			continue;
		}
		for (q = ++p; p < end && !is_space(*p) && *p != '/' && *p !=
		    '>'; p++)
			;
		len = (size_t)(p - q);
		n = node_new(s->d, NODE_ELEMENT);
		n->name = intern(q, len);
		n->space = top->space;
		p = attributes(s, p, n, &closed);
		append(at, n);
		if (!closed && deep < DEEP) {
			at = n;
			deep++;
		}
	}
	s->end = was_end;
}

/* What's in a template isn't in the page. */
static void
template_move(struct doc *d, struct node *t)
{
	struct node *f = node_new(d, NODE_FRAGMENT), *n;

	f->first = t->first;
	f->last = t->last;
	f->counted = t->counted;
	for (n = f->first; n != NULL; n = n->next)
		n->parent = f;
	t->first = t->last = NULL;
	t->inside = f;
	for (n = f->first; n != NULL; n = node_next(n, NULL)) {
		node_count(n);
		if (n->tag == TAG_template)
			template_move(d, n);
	}
}

/* <template shadowrootmode=open>: a shadow tree for what it's in */
static void
shadows_declared(struct doc *d, struct node *top)
{
	struct node *n, *host, *next;
	const char *v;

	for (n = top; n != NULL; n = next) {
		next = node_next(n, top);
		host = n->parent;
		if (n->tag != TAG_template || n->inside == NULL || host == NULL ||
		    host->type != NODE_ELEMENT || host->shadow != NULL ||
		    (v = node_attr(n, "shadowrootmode")) == NULL ||
		    (!same(v, "open") && !same(v, "closed")))
			continue;
		host->shadow = n->inside;
		host->shadow->host = host;
		host->shadow->name = same(v, "open") ? "open" : "closed";
		d->shadows++;
		node_take(n);
		node_count(host);
		shadows_declared(d, host->shadow);
	}
}

static void
finish(struct parser *s)
{
	struct doc *d = s->d;
	struct buf b = { 0 };
	struct node *n;
	const char *v;

	if (d->body == NULL)
		body_begin(s);
	n = node_find(d->root, TAG_title);
	buf_add(&b, "", 0);
	if (n != NULL) {
		size_t i, k = 0;

		node_text(n, &b);
		for (i = 0; i < b.n; i++)	/* spaces: never two */
			if (!is_space(b.p[i]))
				b.p[k++] = b.p[i];
			else if (k > 0 && b.p[k - 1] != ' ')
				b.p[k++] = ' ';
		while (k > 0 && b.p[k - 1] == ' ')
			k--;
		b.p[k] = '\0';
		b.n = k;
	}
	d->title = arena_text(&d->arena, b.p, b.n);
	buf_free(&b);
	d->base = xstrdup(d->url);
	n = node_find(d->root, TAG_base);
	if (n != NULL && (v = node_attr(n, "href")) != NULL) {
		char *base = url_join(d->url, v);

		if (base != NULL && starts(base, "http")) {
			free(d->base);
			d->base = base;
		} else
			free(base);
	}
	for (n = d->root; n != NULL; n = node_next(n, NULL)) {
		if (n->tag == TAG_meta && (v = node_attr(n, "http-equiv")) !=
		    NULL && same(v, "refresh") && d->refresh == NULL)
			d->refresh = node_attr(n, "content");
		node_count(n);
		if (n->tag == TAG_template && d->scripts)
			template_move(d, n);
	}
}

static void
comment_add(struct parser *s, const char *from, const char *to)
{
	struct doc *d = s->d;
	struct node *n;

	if (!d->scripts)		/* nobody would see it */
		return;
	n = node_new(d, NODE_COMMENT);
	n->text_len = to > from ? (size_t)(to - from) : 0;
	n->text = arena_text(&d->arena, from, n->text_len);
	if (s->part || now(s) != (s->in_head ? d->html : d->body))
		append(now(s), n);
	else if (s->where == AT_START)
		insert_before(d->html, n);
	else if (s->where == AT_HTML)
		insert_before(d->head, n);
	else
		append(s->where == AT_HEAD ? d->head : s->where == AT_BODY ?
		    now(s) : s->where == AT_END ? d->root : d->html, n);
}

static void
parse(struct parser *s, const char *p, const char *end)
{
	struct doc *d = s->d;
	const char *q;

	s->end = end;
	while (p < end && d->nodes < NODES) {
		const char *name, *word;
		struct node *n;
		enum tag t;
		bool closed;

		q = memchr(p, '<', (size_t)(end - p));
		if (q == NULL)
			q = end;
		while (q < end && !(q + 1 < end && (is_alpha(q[1]) ||
		    q[1] == '/' || q[1] == '!' || q[1] == '?'))) {
			q = memchr(q + 1, '<', (size_t)(end - q - 1));
			if (q == NULL)
				q = end;
		}
		if (q > p)
			text_add(s, p, q, false);
		p = q;
		if (p >= end)
			break;
		if (p[1] == '!' && end - p >= 4 && p[2] == '-' &&
		    p[3] == '-') {
			const char *from = p + 4;

			for (p += 4; p < end; p++)
				if (*p == '>' && ((p[-1] == '-' && p[-2] ==
				    '-') || (p[-1] == '!' && p[-2] == '-' &&
				    p[-3] == '-')))
					break;
			comment_add(s, from, p < end ? p - (p[-1] == '!' ? 3 :
			    2) : p);
			p++;
			continue;
		}
		if (p[1] == '!' && starts(p, "<!doctype")) {
			d->quirks = d->tight = false;
			for (q = p; q < end && *q != '>'; q++) {
				if (starts(q, "//dtd html 3") || starts(q,
				    "//dtd html 4.0 t") || starts(q,
				    "//dtd html 2"))
					d->quirks = d->tight = true;
				if (starts(q, "//dtd html 4.01 t") || starts(q,
				    "//dtd html 4.01 f") || starts(q,
				    "//dtd xhtml 1.0 t") || starts(q,
				    "//dtd xhtml 1.0 f"))
					d->tight = true;
			}
			p = q + 1;
			continue;
		}
		if (p[1] == '!' && now(s)->space != SPACE_HTML && starts(p,
		    "<![CDATA[")) {
			for (q = p + 9; q < end && !starts(q, "]]>"); q++)
				;
			text_add(s, p + 9, q, true);
			p = q + 3;
			continue;
		}
		if (p[1] == '!' || p[1] == '?' || (p[1] == '/' && !(p + 2 <
		    end && is_alpha(p[2])))) {
			/* "<!>", "<?php ?>" and "</ b>" are comments too. */
			const char *from = p + (p[1] == '?' ? 1 : 2);
			bool nothing = starts(p, "</>");

			while (p < end && *p != '>')
				p++;
			if (!nothing)
				comment_add(s, from, p);
			p++;
			continue;
		}
		closed = p[1] == '/';
		name = p += closed ? 2 : 1;
		while (p < end && !is_space(*p) && *p != '/' && *p != '>')
			p++;
		word = intern_lower(name, (size_t)(p - name));
		t = tag_of(word);
		if (closed) {
			p = attributes(s, p, NULL, &closed);
			end_tag(s, t, word);
			continue;
		}
		if (t == TAG_OTHER && strcmp(word, "image") == 0) {
			t = TAG_img;
			word = tag_words[t];
		}
		n = element(s, t, word);
		if (t == TAG_svg)
			n->space = SPACE_SVG;
		else if (strcmp(word, "math") == 0)
			n->space = SPACE_MATH;
		p = attributes(s, p, n, &closed);
		if (t == TAG_svg) {
			q = closed ? p : svg_end(s, p);
			if (s->in_head)
				body_begin(s);
			reopen(s);
			place(s, n);
			n->text = name - 1;
			n->text_len = (size_t)(q - (name - 1));
			if (s->part)
				n->text = arena_text(&d->arena, n->text,
				    n->text_len);
			if (!closed) {
				const char *last = q;

				while (last > p && *last != '<')
					last--;
				foreign(s, n, p, last);
			}
			p = q;
			continue;
		}
		start_tag(s, n, closed);
		if (t == TAG_script || t == TAG_style || t == TAG_title ||
		    t == TAG_textarea || t == TAG_xmp || t == TAG_iframe ||
		    t == TAG_noembed || t == TAG_noframes || (d->scripts &&
		    t == TAG_noscript)) {
			/* Text up to the end tag, whatever it looks like */
			q = raw_end(s, p, word);
			if (now(s) == n) {
				bool head = s->in_head;

				s->in_head = false;
				if (t != TAG_script || d->scripts)
					text_add(s, p, q, t != TAG_title &&
					    t != TAG_textarea);
				s->in_head = head;
				pop(s);
				s->skip_newline = false;
			}
			while (q < end && *q != '>')
				q++;
			p = q + 1;
		}
	}
}

static void
parse_all(struct doc *d, const char *text, size_t len)
{
	struct parser *s = xcalloc(1, sizeof(*s));

	d->quirks = d->tight = true;
	s->d = d;
	s->in_head = true;
	d->root = arena_get(&d->arena, sizeof(*d->root));
	d->root->type = NODE_ROOT;
	d->html = element(s, TAG_html, tag_words[TAG_html]);
	append(d->root, d->html);
	d->head = element(s, TAG_head, tag_words[TAG_head]);
	append(d->html, d->head);
	push(s, d->root);
	push(s, d->html);
	parse(s, text, text + len);
	finish(s);
	free(s);
}

struct doc *
html_parse(const char *text, size_t len, const char *url, bool scripts)
{
	struct doc *d = xcalloc(1, sizeof(*d));

	tag_of("");
	d->url = xstrdup(url);
	d->scripts = scripts;
	parse_all(d, text, len);
	shadows_declared(d, d->root);
	return d;
}

struct node *
html_other(struct doc *d, const char *text, size_t len)
{
	struct doc o = { .arena = d->arena, .url = d->url, .scripts = true,
	    .nodes = d->nodes };

	parse_all(&o, arena_text(&o.arena, text, len), len);
	free(o.base);
	d->arena = o.arena;
	d->nodes = o.nodes;
	return o.root;
}

struct node *
html_part(struct doc *d, const struct node *in, const char *text, size_t len)
{
	struct parser *s = xcalloc(1, sizeof(*s));
	struct node *f = node_new(d, NODE_FRAGMENT), *n;
	enum tag t = in != NULL ? in->tag : TAG_div;
	struct node *to;

	if (in != NULL && in->type == NODE_ELEMENT && t == TAG_html &&
	    in->space == SPACE_HTML) {
		/* A head and a body, whatever it says */
		to = html_other(d, text, len)->first;
		while (to->tag != TAG_html || to->type != NODE_ELEMENT)
			to = to->next;
		goto done;
	}
	s->d = d;
	s->part = true;
	push(s, node_new(d, NODE_FRAGMENT));
	/* What has to be around it, so that a cell can be a cell */
	if (t == TAG_tr || t == TAG_tbody || t == TAG_thead || t == TAG_tfoot)
		push(s, element(s, TAG_table, tag_words[TAG_table]));
	if (t == TAG_tr)
		push(s, element(s, TAG_tbody, tag_words[TAG_tbody]));
	if (in == NULL || in->type != NODE_ELEMENT)
		t = TAG_template;
	/* The element itself isn't open here, so nothing in it can close it,
	 * like a <p> another one. */
	switch (t) {
	case TAG_a: case TAG_b: case TAG_button: case TAG_dd: case TAG_dt:
	case TAG_em: case TAG_form: case TAG_h1: case TAG_h2: case TAG_h3:
	case TAG_h4: case TAG_h5: case TAG_h6: case TAG_i: case TAG_li:
	case TAG_p: case TAG_span: case TAG_strong:
		t = TAG_div;
		break;
	default:
		break;
	}
	to = element(s, t, tag_words[t]);
	push(s, to);
	for (n = (struct node *)in; n != NULL && s->form == NULL; n =
	    n->parent)
		if (n->tag == TAG_form)
			s->form = n;
	if (in != NULL && in->space != SPACE_HTML) {
		to->space = in->space;
		s->end = text + len;
		foreign(s, to, text, text + len);
	} else if (t == TAG_script || t == TAG_style || t == TAG_title ||
	    t == TAG_textarea || t == TAG_xmp || t == TAG_noscript) {
		if (len > 0)
			text_add(s, text, text + len, t != TAG_title && t !=
			    TAG_textarea);
	} else
		parse(s, text, text + len);
done:
	f->first = to->first;
	f->last = to->last;
	for (n = f->first; n != NULL; n = n->next)
		n->parent = f;
	node_count(f);
	for (n = f->first; n != NULL; n = node_next(n, NULL)) {
		node_count(n);
		if (n->tag == TAG_template && n->inside == NULL)
			template_move(d, n);
	}
	free(s);
	return f;
}

/* ---- Changes by scripts ---- */

struct node *
node_called(struct doc *d, const char *id)
{
	const struct called *c = d->ncalled > 0 ? *called_at(d, id) : NULL;
	const struct node *up;
	struct node *n, *hit = NULL;
	int i, hits = 0;

	if (c == NULL)
		return NULL;
	for (i = 0; c->n <= COUNT(c->is) && i < c->n; i++) {
		if (c->is[i]->id != id)
			continue;
		for (up = c->is[i]; up->parent != NULL; up = up->parent)
			;
		if (up == d->root) {
			hit = c->is[i];
			hits++;
		}
	}
	if (c->n <= COUNT(c->is) && hits < 2)
		return hit;
	for (n = d->root; n != NULL; n = node_next(n, NULL))
		if (n->id == id)
			return n;
	return NULL;
}

struct node *
node_new(struct doc *d, enum node_type type)
{
	struct node *n = arena_get(&d->arena, sizeof(*n));

	n->type = type;
	n->counted = true;
	n->hold_w = n->hold_h = -1;
	d->nodes++;
	return n;
}

struct node *
node_element(struct doc *d, const char *name, int space)
{
	struct node *n = node_new(d, NODE_ELEMENT);

	n->name = name;
	n->space = (uint8_t)space;
	n->tag = space == SPACE_HTML || strcmp(name, "svg") == 0 ?
	    tag_of(name) : TAG_OTHER;
	if (n->tag == TAG_template)
		n->inside = node_new(d, NODE_FRAGMENT);
	return n;
}

void
node_count(struct node *n)
{
	struct node *k;
	int i = 0;

	for (k = n->first; k != NULL; k = k->next)
		if (k->type == NODE_ELEMENT)
			k->index = ++i;
	n->counted = true;
}

void
node_put(struct node *to, struct node *n, struct node *before)
{
	struct node *k;

	if (before != NULL) {
		insert_before(before, n);
		to->counted = false;
		return;
	}
	append(to, n);
	if (to->counted && n->type == NODE_ELEMENT) {
		for (k = n->prev; k != NULL && k->type != NODE_ELEMENT; k =
		    k->prev)
			;
		n->index = k != NULL ? k->index + 1 : 1;
	}
}

void
node_take(struct node *n)
{
	struct node *p = n->parent;

	if (p == NULL)
		return;
	if (n->next != NULL)
		p->counted = false;
	if (n->prev != NULL)
		n->prev->next = n->next;
	else
		p->first = n->next;
	if (n->next != NULL)
		n->next->prev = n->prev;
	else
		p->last = n->prev;
	n->parent = n->next = n->prev = NULL;
}

void
node_set(struct doc *d, struct node *n, const char *name, const char *value)
{
	struct parser s = { .d = d };
	struct attr *all;
	int i;

	n->styled = 0;
	node_look(n);
	for (i = 0; i < n->nattrs && strcmp(n->attrs[i].name, name) != 0; i++)
		;
	if (value == NULL) {
		if (i == n->nattrs)
			return;
		/* A copy of the element may have the same list. */
		all = arena_get(&d->arena, sizeof(*all) * (size_t)n->nattrs);
		memcpy(all, n->attrs, sizeof(*all) * (size_t)i);
		memcpy(all + i, n->attrs + i + 1, sizeof(*all) *
		    (size_t)(n->nattrs - i - 1));
		n->attrs = all;
		n->nattrs--;
	} else if (i < n->nattrs && n->own_attrs)
		n->attrs[i].value = value;
	else {
		all = arena_get(&d->arena, sizeof(*all) *
		    (size_t)(n->nattrs + 1));
		if (n->nattrs > 0)
			memcpy(all, n->attrs, sizeof(*all) *
			    (size_t)n->nattrs);
		n->attrs = all;
		n->own_attrs = true;
		if (i == n->nattrs)
			n->nattrs++;
		all[i].name = name;
		all[i].value = value;
	}
	if (strcmp(name, "id") == 0)
		set_id(d, n, value != NULL && *value != '\0' ? intern(value,
		    strlen(value)) : NULL);
	else if (strcmp(name, "name") == 0)
		set_name(d, n);
	else if (strcmp(name, "class") == 0) {
		n->nclasses = 0;
		if (value != NULL)
			split_classes(&s, n, value);
	}
}

struct node *
node_copy(struct doc *d, const struct node *n, bool all)
{
	struct node *c = node_new(d, n->type), *at = c;
	const struct node *k = n;

	for (;;) {
		at->tag = k->tag;
		at->name = k->name;
		at->space = k->space;
		at->space_name = k->space_name;
		at->attrs = k->attrs;
		at->nattrs = k->nattrs;
		set_id(d, at, k->id);
		at->classes = k->classes;
		at->nclasses = k->nclasses;
		at->text = k->text;
		at->text_len = k->text_len;
		at->open = k->open;
		at->ran = k->ran;
		at->nonce = k->nonce;
		at->styled_by_script = k->styled_by_script;
		/* Now the list is shared. */
		at->own_attrs = false;
		((struct node *)k)->own_attrs = false;
		if (k->inside != NULL)
			at->inside = node_copy(d, k->inside, all);
		if (!all)
			return c;
		if (k->first != NULL) {
			struct node *m = node_new(d, k->first->type);

			k = k->first;
			append(at, m);
			at->counted = false;
			at = m;
			continue;
		}
		while (k != n && k->next == NULL) {
			k = k->parent;
			at = at->parent;
		}
		if (k == n)
			return c;
		k = k->next;
		append(at->parent, node_new(d, k->type));
		at = at->next;
	}
}

static void
write_text(struct buf *b, const char *s, size_t n, bool attr)
{
	const char *end = s + n;

	for (; s < end; s++)
		if (*s == '&')
			buf_str(b, "&amp;");
		else if (attr && *s == '"')
			buf_str(b, "&quot;");
		else if (*s == '<')
			buf_str(b, "&lt;");
		else if (*s == '>')
			buf_str(b, "&gt;");
		else if (*s == '\xc2' && s + 1 < end && s[1] == '\xa0') {
			buf_str(b, "&nbsp;");
			s++;
		} else
			buf_char(b, *s);
}

static bool
is_raw(const struct node *n)
{
	return n != NULL && n->type == NODE_ELEMENT && (n->tag == TAG_script ||
	    n->tag == TAG_style || n->tag == TAG_xmp || n->tag == TAG_iframe ||
	    n->tag == TAG_noembed || n->tag == TAG_noframes || n->tag ==
	    TAG_noscript || n->tag == TAG_plaintext);
}

/* Has something to say in one more attribute, or NULL */
static void (*write_more)(const struct node *, struct buf *);

static void
write_begin(const struct node *n, struct buf *b)
{
	struct buf more = { 0 };
	int i;

	switch (n->type) {
	case NODE_TEXT:
		if (is_raw(n->parent))
			buf_add(b, n->text, n->text_len);
		else
			write_text(b, n->text, n->text_len, false);
		break;
	case NODE_COMMENT:
		buf_str(b, "<!--");
		buf_add(b, n->text, n->text_len);
		buf_str(b, "-->");
		break;
	case NODE_ELEMENT:
		buf_char(b, '<');
		buf_str(b, n->name);
		for (i = 0; i < n->nattrs; i++) {
			buf_char(b, ' ');
			buf_str(b, n->attrs[i].name);
			buf_str(b, "=\"");
			write_text(b, n->attrs[i].value, strlen(
			    n->attrs[i].value), true);
			buf_char(b, '"');
		}
		if (write_more != NULL)
			write_more(n, &more);
		if (more.n > 0) {
			buf_str(b, " -look=\"");
			write_text(b, more.p, more.n, true);
			buf_char(b, '"');
		}
		buf_free(&more);
		buf_char(b, '>');
		if (n->inside != NULL)
			html_write(n->inside, b, true);
		break;
	default:
		break;
	}
}

static void
write_end(const struct node *n, struct buf *b)
{
	if (n->type != NODE_ELEMENT || is_void(n->tag))
		return;
	buf_str(b, "</");
	buf_str(b, n->name);
	buf_char(b, '>');
}

void
html_write(const struct node *n, struct buf *b, bool only_inside)
{
	const struct node *k = n;

	buf_add(b, "", 0);
	if (only_inside && n->inside != NULL) {
		html_write(n->inside, b, true);
		return;
	}
	if (!only_inside)
		write_begin(n, b);
	for (;;) {
		if (k->first != NULL) {
			k = k->first;
			write_begin(k, b);
			continue;
		}
		if (k != n)
			write_end(k, b);
		while (k != n && k->next == NULL) {
			k = k->parent;
			if (k != n)
				write_end(k, b);
		}
		if (k == n)
			break;
		k = k->next;
		write_begin(k, b);
	}
	if (!only_inside)
		write_end(n, b);
}

void
html_write_more(const struct node *n, struct buf *b, void (*more)(
    const struct node *, struct buf *))
{
	write_more = more;
	html_write(n, b, false);
	write_more = NULL;
}

void
doc_free(struct doc *d)
{
	if (d == NULL)
		return;
	arena_free(&d->arena);
	free(d->slots);
	free(d->called);
	free(d->url);
	free(d->base);
	free(d);
}

/* ---- What it's written in ---- */

/* The charset in a <meta> near the beginning */
static char *
meta_charset(const char *data, size_t n)
{
	char *head = xstrndup(data, n < 4096 ? n : 4096), *r = NULL;
	const char *p, *q;
	size_t i;

	for (i = 0; i < 4096 && i < n; i++)
		if (head[i] == '\0')
			head[i] = ' ';
	for (p = head; r == NULL && (p = find_in(p, "<meta")) != NULL; p++) {
		q = find_in(p, "charset");
		if (q == NULL || memchr(p, '>', (size_t)(q - p)) != NULL)
			continue;
		q += 7;
		while (is_space(*q))
			q++;
		if (*q++ != '=')
			continue;
		while (is_space(*q) || *q == '"' || *q == '\'')
			q++;
		r = xstrndup(q, strcspn(q, " \"'/>;\t\r\n"));
	}
	free(head);
	return r;
}

char *
html_utf8(const char *data, size_t n, const char *charset, size_t *len)
{
	static const uint16_t windows[32] = { 0x20ac, 0x81, 0x201a, 0x192,
	    0x201e, 0x2026, 0x2020, 0x2021, 0x2c6, 0x2030, 0x160, 0x2039, 0x152,
	    0x8d, 0x17d, 0x8f, 0x90, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022,
	    0x2013, 0x2014, 0x2dc, 0x2122, 0x161, 0x203a, 0x153, 0x9d, 0x17e,
	    0x178 };
	const uint8_t *p = (const uint8_t *)data;
	struct buf out = { 0 };
	char *own = NULL;
	bool latin = false;
	size_t i;

	buf_add(&out, "", 0);
	if (n >= 2 && ((p[0] == 0xff && p[1] == 0xfe) || (p[0] == 0xfe &&
	    p[1] == 0xff))) {
		int hi = p[0] == 0xff ? 1 : 0;

		for (i = 2; i + 1 < n; i += 2) {
			uint32_t c = (uint32_t)p[i + hi] << 8 | p[i + 1 - hi];

			if (c >= 0xd800 && c < 0xdc00 && i + 3 < n) {
				uint32_t d = (uint32_t)p[i + 2 + hi] << 8 |
				    p[i + 3 - hi];

				if (d >= 0xdc00 && d < 0xe000) {
					c = 0x10000 + ((c - 0xd800) << 10) +
					    d - 0xdc00;
					i += 2;
				}
			}
			buf_utf8(&out, c);
		}
		*len = out.n;
		return out.p;
	}
	if (n >= 3 && memcmp(p, "\xef\xbb\xbf", 3) == 0) {
		p += 3;
		n -= 3;
	} else {
		if (charset == NULL)
			charset = own = meta_charset(data, n);
		if (charset != NULL)
			latin = starts(charset, "iso-8859-1") ||
			    starts(charset, "windows-1252") ||
			    same(charset, "latin1") || same(charset,
			    "us-ascii") || same(charset, "ascii");
		if (latin || charset == NULL)
			latin = !utf8_valid((const char *)p, n);
		free(own);
	}
	for (i = 0; i < n; i++) {
		const char *s, *end;
		uint32_t c;

		if (p[i] != 0 && p[i] < 128) {
			size_t k = i;

			while (k < n && p[k] != 0 && p[k] < 128)
				k++;
			buf_add(&out, p + i, k - i);
			i = k - 1;
			continue;
		}
		if (latin) {
			buf_utf8(&out, p[i] >= 128 && p[i] < 160 ?
			    windows[p[i] - 128] : p[i]);
			continue;
		}
		s = (const char *)p + i;
		end = (const char *)p + n;
		c = utf8_get(&s, end);
		buf_utf8(&out, c);
		i = (size_t)(s - (const char *)p) - 1;
	}
	*len = out.n;
	return out.p;
}
