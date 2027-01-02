/* SPDX-License-Identifier: 0BSD */
/* Reading style sheets, and finding out which rules are for whom, from the CSS
 * specifications of the W3C. What the values mean is in style.c. */
#include "css.h"
#include "cssint.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Going over text ---- */

/* The first of these characters that isn't in a string or in brackets */
const char *
css_scan(const char *p, const char *end, const char *stop)
{
	/* The first two are looked at here: there are seldom more. */
	char a = stop[0], b = a != '\0' ? stop[1] : '\0';
	const char *more = b != '\0' ? stop + 2 : "";
	int deep = 0;

	for (; p < end; p++) {
		if (deep == 0 && *p != '\0' && (*p == a || *p == b || (*more !=
		    '\0' && strchr(more, *p) != NULL)))
			return p;
		switch (*p) {
		case '\\':
			p++;
			break;
		case '"': case '\'': {
			char quote = *p++;

			while (p < end && *p != quote && *p != '\n') {
				if (*p == '\\')
					p++;
				p++;
			}
			break;
		}
		case '(': case '[': case '{':
			deep++;
			break;
		case ')': case ']': case '}':
			if (deep > 0)
				deep--;
			break;
		}
	}
	return end;
}

static const char *
blanks(const char *p, const char *end)
{
	while (p < end && is_space(*p))
		p++;
	return p;
}

static const char *
trim_end(const char *p, const char *end)
{
	while (end > p && is_space(end[-1]))
		end--;
	return end;
}

static bool
is_name(int c)
{
	return is_alpha(c) || is_digit(c) || c == '-' || c == '_' ||
	    (c & 128) != 0;
}

/* A name, with its \ taken out. NULL if there's none. */
static const char *
name_read(const char **at, const char *end, bool small)
{
	const char *p = *at, *start = p, *r;
	struct buf b = { 0 };

	while (p < end && is_name(*p))
		p++;
	if (p == end || *p != '\\') {
		*at = p;
		if (p == start)
			return NULL;
		return small ? intern_lower(start, (size_t)(p - start)) :
		    intern(start, (size_t)(p - start));
	}
	buf_add(&b, start, (size_t)(p - start));
	while (p < end) {
		if (is_name(*p)) {
			buf_char(&b, *p++);
			continue;
		}
		if (*p != '\\' || p + 1 >= end)
			break;
		p++;
		if (hex_digit(*p) >= 0) {
			uint32_t c = 0;
			int i;

			for (i = 0; i < 6 && p < end && hex_digit(*p) >= 0; i++)
				c = c * 16 + (uint32_t)hex_digit(*p++);
			if (p < end && is_space(*p))
				p++;
			buf_utf8(&b, c);
		} else
			buf_char(&b, *p++);
	}
	*at = p;
	r = small ? intern_lower(b.p, b.n) : intern(b.p, b.n);
	buf_free(&b);
	return r;
}

/* ---- Selectors ---- */

enum test_kind {
	T_NEVER, T_ATTR, T_ROOT, T_EMPTY, T_NTH, T_NTH_LAST, T_NTH_TYPE,
	T_NTH_LAST_TYPE, T_ONLY, T_ONLY_TYPE, T_NOT, T_IS, T_HAS, T_LINK,
	T_VISITED, T_CHECKED, T_DISABLED, T_ENABLED, T_OPEN, T_LANG, T_HOVER,
	T_ACTIVE, T_FOCUS, T_FOCUS_WITHIN, T_REQUIRED, T_OPTIONAL, T_READ_ONLY,
	T_READ_WRITE, T_EMPTY_FIELD, T_TARGET, T_FULL, T_ALWAYS, T_SCOPE, T_MIXED,
	T_HOST, T_HOST_AROUND, T_DIR, T_VALID, T_INVALID, T_IN_RANGE,
	T_OUT_OF_RANGE, T_POPOVER, T_MODAL,
};

struct test {
	struct test *next;
	enum test_kind kind;
	int a, b;			/* every a-th, from b on */
	const char *name, *value;	/* of an attribute */
	char op;
	bool any_case;
	struct selector *list;
	int n;
};

struct part {			/* like li.new#first */
	char how;		/* how it's related to the one after it: one
				 * of " >+~", or '/' in that slot, '|' a part
				 * of what that one is the host of */
	const char *tag, *id;
	const char *tag_is;		/* as it's written, if that's not in
					 * lower case */
	const char *classes[8];
	int nclasses;
	struct test *tests;
};

struct selector {
	struct part *parts;	/* the last one first */
	int n;
	uint32_t weight;
	char pseudo;		/* 0, 'b' before, 'a' after, 'x' others */
	char way;		/* '/' ::slotted(), '|' ::part(), or 0 */
};

struct rule {
	struct selector *sel;
	int nsel;
	struct decl *decls;
	int ndecls;
	const struct media *media;
	int layer;		/* + 1, in the sheet's list, or NO_LAYER */
	bool asks;		/* it depends on what's around the element */
};

enum { NO_LAYER = 1 << 20 };

struct media {			/* what rules are only good for */
	const struct media *outer;
	const char *query;
	bool on;
	char kind;		/* 0, 'c' @container, 's' @scope, 'n' for
				 * what has just come: @starting-style */
	const char *name;	/* of a container, or NULL */
	struct selector *from, *to;
	int nfrom, nto;
};

struct import {
	const char *url, *media;
	const char *layer;	/* or NULL */
};

struct face_at {
	struct face_rule r;
	const struct media *media;
};

struct sheet {
	struct arena arena;
	char *base;
	struct rule *rules;
	int nrules, rules_room;
	struct media *media[512];
	int nmedia;
	struct import imports[32];
	int nimports;
	const char *layers[256];
	int nlayers;
	int depth;
	struct known_var *vars;
	int nvars;
	struct frames *frames;
	int nframes;
	struct face_at *faces;
	int nfaces;
	uint64_t id;
	bool starts;		/* there's @starting-style */
	bool odd;		/* there was a selector that makes no sense */
	bool tests_seen[T_MODAL + 1];	/* some selector has it */
};

static struct selector *selectors_read(struct sheet *s, const char *p,
    const char *end, int *count, int depth);

static uint32_t
heaviest(const struct test *t)
{
	uint32_t most = 0;
	int i;

	for (i = 0; i < t->n; i++)
		if (t->list[i].weight > most)
			most = t->list[i].weight;
	return most;
}

static void
nth_read(const char *p, const char *end, struct test *t)
{
	char v[64];
	size_t n = 0;
	char *q;

	for (; p < end && n < sizeof(v) - 1; p++)
		if (!is_space(*p))
			v[n++] = (char)lower(*p);
	v[n] = '\0';
	if (strcmp(v, "odd") == 0) {
		t->a = 2;
		t->b = 1;
		return;
	}
	if (strcmp(v, "even") == 0) {
		t->a = 2;
		return;
	}
	q = strchr(v, 'n');
	if (q == NULL) {
		t->b = atoi(v);
		return;
	}
	*q = '\0';
	t->a = v[0] == '\0' || strcmp(v, "+") == 0 ? 1 :
	    strcmp(v, "-") == 0 ? -1 : atoi(v);
	t->b = atoi(q + 1);
}

/* After a colon. Adds to the weight what it's worth. */
static const char *
pseudo_read(struct sheet *s, const char *p, const char *end,
    struct selector *sel, struct part *part, struct part *next, int depth)
{
	static const struct { const char *name; enum test_kind kind; int a, b; }
	    simple[] = {
		{ "root", T_ROOT, 0, 0 }, { "empty", T_EMPTY, 0, 0 },
		{ "first-child", T_NTH, 0, 1 },
		{ "last-child", T_NTH_LAST, 0, 1 },
		{ "first-of-type", T_NTH_TYPE, 0, 1 },
		{ "last-of-type", T_NTH_LAST_TYPE, 0, 1 },
		{ "only-child", T_ONLY, 0, 0 },
		{ "only-of-type", T_ONLY_TYPE, 0, 0 },
		{ "link", T_LINK, 0, 0 }, { "any-link", T_LINK, 0, 0 },
		{ "visited", T_VISITED, 0, 0 },
		{ "checked", T_CHECKED, 0, 0 },
		{ "disabled", T_DISABLED, 0, 0 },
		{ "enabled", T_ENABLED, 0, 0 }, { "open", T_OPEN, 0, 0 },
		{ "hover", T_HOVER, 0, 0 }, { "active", T_ACTIVE, 0, 0 },
		{ "focus", T_FOCUS, 0, 0 },
		{ "focus-visible", T_FOCUS, 0, 0 },
		{ "-moz-focusring", T_FOCUS, 0, 0 },
		{ "focus-within", T_FOCUS_WITHIN, 0, 0 },
		{ "required", T_REQUIRED, 0, 0 },
		{ "optional", T_OPTIONAL, 0, 0 },
		{ "read-only", T_READ_ONLY, 0, 0 },
		{ "read-write", T_READ_WRITE, 0, 0 },
		{ "placeholder-shown", T_EMPTY_FIELD, 0, 0 },
		{ "fullscreen", T_FULL, 0, 0 },
		{ "target", T_TARGET, 0, 0 }, { "defined", T_ALWAYS, 0, 0 },
		{ "scope", T_SCOPE, 0, 0 },
		{ "indeterminate", T_MIXED, 0, 0 },
		{ "valid", T_VALID, 0, 0 }, { "invalid", T_INVALID, 0, 0 },
		{ "in-range", T_IN_RANGE, 0, 0 },
		{ "out-of-range", T_OUT_OF_RANGE, 0, 0 },
		/* These never fit, but they aren't mistakes either. */
		{ "user-valid", T_NEVER, 0, 0 },
		{ "user-invalid", T_NEVER, 0, 0 },
		{ "muted", T_NEVER, 0, 0 }, { "blank", T_NEVER, 0, 0 },
		{ "picture-in-picture", T_NEVER, 0, 0 },
		{ "has-slotted", T_NEVER, 0, 0 },
		{ "target-within", T_NEVER, 0, 0 },
		{ "active-view-transition", T_NEVER, 0, 0 },
		{ "default", T_NEVER, 0, 0 },
		{ "modal", T_MODAL, 0, 0 },
		{ "popover-open", T_POPOVER, 0, 0 },
		{ "autofill", T_NEVER, 0, 0 },
		{ "playing", T_NEVER, 0, 0 }, { "paused", T_NEVER, 0, 0 },
	};
	static const struct { const char *name; char pseudo; } parts[] = {
		{ "marker", 'm' }, { "placeholder", 'p' }, { "selection",
		    's' }, { "first-letter", 'l' },
		{ "-webkit-input-placeholder", 'p' },
		{ "-webkit-scrollbar", 'r' },
		{ "-moz-placeholder", 'p' }, { "-moz-selection", 's' },
	};
	const char *name, *arg = NULL, *arg_end = NULL, *q;
	struct test *t;
	bool element = false;
	int i;

	if (p < end && *p == ':') {
		element = true;
		p++;
	}
	name = name_read(&p, end, true);
	if (p < end && *p == '(') {
		arg = p + 1;
		arg_end = css_scan(arg, end, ")");
		p = arg_end < end ? arg_end + 1 : end;
	}
	if (name == NULL)
		name = "";
	if (strcmp(name, "before") == 0 || strcmp(name, "after") == 0) {
		sel->pseudo = name[0];
		sel->weight++;
		return p;
	}
	/* The others that have a look of their own here */
	for (i = 0; i < COUNT(parts) && arg == NULL; i++)
		if (strcmp(name, parts[i].name) == 0 && (element ||
		    parts[i].pseudo == 'l')) {
			sel->pseudo = parts[i].pseudo;
			sel->weight++;
			return p;
		}
	if (element && strcmp(name, "backdrop") == 0) {
		sel->pseudo = 'd';
		sel->weight++;
		return p;
	}
	if (element && arg != NULL && sel->way == 0 && depth == 0 &&
	    (strcmp(name, "slotted") == 0 || strcmp(name, "part") == 0)) {
		/* It's about another element, which is related to this one. */
		sel->way = name[0] == 's' ? '/' : '|';
		sel->weight++;
		memset(next, 0, sizeof(*next));
		next->how = sel->way;
		if (sel->way == '/') {
			t = arena_get(&s->arena, sizeof(*t));
			t->kind = T_IS;
			t->list = selectors_read(s, arg, arg_end, &t->n, depth +
			    1);
			sel->weight += heaviest(t);
			next->tests = t;
		}
		while (sel->way == '|' && (arg = blanks(arg, arg_end)) <
		    arg_end) {
			const char *word = name_read(&arg, arg_end, false);

			if (word == NULL) {
				s->odd = true;
				break;
			}
			t = arena_get(&s->arena, sizeof(*t));
			t->kind = T_ATTR;
			t->name = intern("part", 4);
			t->value = word;
			t->op = '~';
			t->next = next->tests;
			next->tests = t;
		}
		return p;
	}
	if (element || strcmp(name, "first-line") == 0) {
		static const char *const known[] = { "first-line", "backdrop",
		    "cue", "file-selector-button", "part", "slotted",
		    "highlight", "details-content", "target-text",
		    "spelling-error", "grammar-error" };

		for (i = 0; i < COUNT(known) && strcmp(name, known[i]) != 0;
		    i++)
			;
		if (i == COUNT(known) && name[0] != '-' && !starts(name,
		    "view-transition"))
			s->odd = true;
		sel->pseudo = 'x';
		return p;
	}
	t = arena_get(&s->arena, sizeof(*t));
	t->next = part->tests;
	part->tests = t;
	t->kind = T_NEVER;
	sel->weight += 1 << 8;
	for (i = 0; i < COUNT(simple); i++)
		if (strcmp(name, simple[i].name) == 0) {
			t->kind = simple[i].kind;
			s->tests_seen[t->kind] = true;
			t->a = simple[i].a;
			t->b = simple[i].b;
			return p;
		}
	if (strcmp(name, "host") == 0 || (strcmp(name, "host-context") == 0 &&
	    arg != NULL)) {
		t->kind = name[4] == '\0' ? T_HOST : T_HOST_AROUND;
		s->tests_seen[t->kind] = true;
		if (arg != NULL) {
			t->list = selectors_read(s, arg, arg_end, &t->n, depth +
			    1);
			sel->weight += heaviest(t);
			if (t->n == 0)
				t->kind = T_NEVER;
		}
		return p;
	}
	if (arg == NULL) {
		s->odd = s->odd || name[0] != '-';
		return p;
	}
	if (strcmp(name, "nth-child") == 0 ||
	    strcmp(name, "nth-last-child") == 0 ||
	    strcmp(name, "nth-of-type") == 0 ||
	    strcmp(name, "nth-last-of-type") == 0) {
		t->kind = strcmp(name + 4, "child") == 0 ? T_NTH :
		    strcmp(name + 4, "last-child") == 0 ? T_NTH_LAST :
		    strcmp(name + 4, "of-type") == 0 ? T_NTH_TYPE :
		    T_NTH_LAST_TYPE;
		q = find_in(arg, " of ");
		if (q != NULL && q < arg_end && name[4] != 'o' && name[9] !=
		    'o') {
			t->list = selectors_read(s, q + 4, arg_end, &t->n,
			    depth + 1);
			sel->weight += heaviest(t);
			arg_end = q;
		}
		nth_read(arg, arg_end, t);
	} else if (strcmp(name, "not") == 0 || strcmp(name, "is") == 0 ||
	    strcmp(name, "where") == 0 || strcmp(name, "has") == 0 ||
	    strcmp(name, "matches") == 0 || strcmp(name, "-webkit-any") == 0) {
		t->list = selectors_read(s, arg, arg_end, &t->n, depth + 1);
		t->kind = name[0] == 'n' ? T_NOT : name[0] == 'h' ? T_HAS :
		    T_IS;
		sel->weight -= 1 << 8;
		if (name[0] != 'w')
			sel->weight += heaviest(t);
	} else if (strcmp(name, "lang") == 0) {
		t->kind = T_LANG;
		arg = blanks(arg, arg_end);
		t->value = arena_text(&s->arena, arg,
		    (size_t)(arg_end - arg));
	} else if (strcmp(name, "dir") == 0) {
		t->kind = T_DIR;
		t->a = find_in(arg, "rtl") != NULL && find_in(arg, "rtl") <
		    arg_end;
	} else if (strcmp(name, "state") != 0)
		s->odd = true;
	return p;
}

static const char *
attr_read(struct sheet *s, const char *p, const char *end, struct part *part)
{
	struct test *t = arena_get(&s->arena, sizeof(*t));
	const char *close = css_scan(p, end, "]"), *v, *q;

	t->kind = T_NEVER;
	t->next = part->tests;
	part->tests = t;
	p = blanks(p, close);
	t->name = name_read(&p, close, true);
	p = blanks(p, close);
	if (t->name == NULL)
		goto out;
	t->kind = T_ATTR;
	if (p == close)
		goto out;
	t->op = *p;
	if (*p != '=')
		p++;
	if (p == close || *p != '=') {
		t->kind = T_NEVER;
		goto out;
	}
	p = blanks(p + 1, close);
	if (p < close && (*p == '"' || *p == '\'')) {
		for (q = p + 1; q < close && *q != *p; q++)
			if (*q == '\\')
				q++;
		t->value = css_string((struct span){ p, (size_t)(q - p) + 1 });
		v = arena_text(&s->arena, t->value, strlen(t->value));
		free((char *)t->value);
		t->value = v;
		p = q + 1;
	} else
		t->value = name_read(&p, close, false);
	if (t->value == NULL)
		t->value = "";
	p = blanks(p, close);
	t->any_case = p < close && lower(*p) == 'i';
	/* In HTML the case of these never matters. */
	if (strcmp(t->name, "type") == 0)
		t->any_case = true;
out:
	return close < end ? close + 1 : end;
}

static struct selector *
selectors_read(struct sheet *s, const char *p, const char *end, int *count,
    int depth)
{
	struct selector *list;
	const char *comma, *q;
	int n = 1, i;

	for (q = p; (q = css_scan(q, end, ",")) < end; q++)
		n++;
	*count = 0;
	if (depth > 8)
		return NULL;
	list = arena_get(&s->arena, sizeof(*list) * (size_t)n);
	for (i = 0; i < n; i++, p = comma + 1) {
		struct part parts[32];
		struct selector *sel = &list[*count];
		int k = 0;
		char how = ' ';
		bool bad = false, empty = true;

		comma = css_scan(p, end, ",");
		p = blanks(p, comma);
		memset(parts, 0, sizeof(parts));
		if (p < comma && strchr(">+~", *p) != NULL) {
			how = *p;		/* in :has(> x) */
			p++;
			parts[0].how = how;
		}
		while (p < comma && !bad) {
			struct part *part = &parts[k];

			if (is_space(*p) || *p == '>' || *p == '+' ||
			    *p == '~') {
				how = ' ';
				while (p < comma && (is_space(*p) ||
				    strchr(">+~", *p) != NULL)) {
					if (!is_space(*p))
						how = *p;
					p++;
				}
				if (p == comma)
					break;
				if (!empty && ++k == COUNT(parts))
					bad = true;
				else
					parts[k].how = how;
				empty = true;
				continue;
			}
			empty = false;
			if (*p == '*')
				p++;
			else if (*p == '&') {
				struct test *t = arena_get(&s->arena,
				    sizeof(*t));

				p++;
				t->kind = T_SCOPE;
				t->next = part->tests;
				part->tests = t;
			} else if (*p == '#') {
				p++;
				part->id = name_read(&p, comma, false);
				sel->weight += 1 << 16;
				bad = part->id == NULL;
			} else if (*p == '.') {
				const char *c;

				p++;
				c = name_read(&p, comma, false);
				sel->weight += 1 << 8;
				if (c == NULL)
					bad = true;
				else if (part->nclasses < COUNT(part->classes))
					part->classes[part->nclasses++] = c;
			} else if (*p == '[') {
				p = attr_read(s, p + 1, comma, part);
				sel->weight += 1 << 8;
			} else if (*p == ':') {
				char way = sel->way;
				struct part next;

				p = pseudo_read(s, p + 1, comma, sel, part,
				    &next, depth);
				if (sel->way != way) {
					if (++k == COUNT(parts))
						bad = true;
					else
						parts[k] = next;
				}
			}
			else if (*p == '|')
				p++;
			else {
				const char *q = p;

				part->tag = name_read(&p, comma, true);
				part->tag_is = name_read(&q, comma, false);
				if (part->tag_is == part->tag)
					part->tag_is = NULL;
				sel->weight++;
				bad = part->tag == NULL;
			}
		}
		if (bad || empty) {
			s->odd = true;
		}
		if (bad || (empty && k == 0)) {
			memset(sel, 0, sizeof(*sel));
			continue;
		}
		/* Turned around: the last one is what it's about. */
		sel->n = k + 1;
		sel->parts = arena_get(&s->arena, sizeof(*parts) *
		    (size_t)sel->n);
		for (k = 0; k < sel->n; k++)
			sel->parts[k] = parts[sel->n - 1 - k];
		(*count)++;
	}
	return list;
}

/* ---- Does it fit? ---- */

struct match {
	bool (*visited)(const char *);
	const struct doc *d;
	const struct node *scope;
	const struct node *host;	/* of the shadow tree whose sheet it
					 * is, or NULL */
	char way;
	bool starting;			/* it has just come */
	struct told *told;		/* it's for a style: note what it
					 * depends on. Or NULL */
};

static bool fits(const struct match *m, const struct selector *sel, int i,
    const struct node *n);

static const struct node *
before(const struct node *n)
{
	do
		n = n->prev;
	while (n != NULL && n->type != NODE_ELEMENT);
	return n;
}

static const struct node *
after(const struct node *n)
{
	do
		n = n->next;
	while (n != NULL && n->type != NODE_ELEMENT);
	return n;
}

static bool
nth(int a, int b, int at)
{
	if (a == 0)
		return at == b;
	return (at - b) % a == 0 && (at - b) / a >= 0;
}

static bool
attr_fits(const struct test *t, const struct node *n)
{
	const char *v = NULL, *p;
	size_t want, len;
	int i;

	for (i = 0; i < n->nattrs; i++)
		if (n->attrs[i].name == t->name)
			v = n->attrs[i].value;
	if (v == NULL || t->op == 0)
		return v != NULL;
	want = strlen(t->value);
	len = strlen(v);
#define EQ(p) (t->any_case ? same_n(p, want, t->value) : \
	    strncmp(p, t->value, want) == 0)
	switch (t->op) {
	case '=':
		return len == want && EQ(v);
	case '^':
		return want > 0 && len >= want && EQ(v);
	case '$':
		return want > 0 && len >= want && EQ(v + len - want);
	case '|':
		return len >= want && EQ(v) && (v[want] == '\0' ||
		    v[want] == '-');
	case '*':
		for (p = v; want > 0 && p + want <= v + len; p++)
			if (EQ(p))
				return true;
		return false;
	case '~':
		for (p = v; want > 0 && *p != '\0';) {
			while (is_space(*p))
				p++;
			len = strcspn(p, " \t\n\r\f");
			if (len == want && EQ(p))
				return true;
			p += len;
		}
		return false;
	}
#undef EQ
	return false;
}

static bool
any_fits(const struct match *m, const struct test *t, const struct node *n)
{
	int i;

	for (i = 0; i < t->n; i++)
		if (t->list[i].pseudo == 0 && fits(m, &t->list[i], 0, n))
			return true;
	return false;
}

/* The same outside of the shadow tree */
static bool
host_fits(const struct match *m, const struct test *t, const struct node *n)
{
	struct match out = *m;

	out.host = NULL;
	return any_fits(&out, t, n);
}

/* To its own shadow tree, a host is nothing but :host. */
static bool
says_host(const struct part *p)
{
	const struct test *t;
	int i;

	for (t = p->tests; t != NULL; t = t->next) {
		if (t->kind == T_HOST || t->kind == T_HOST_AROUND)
			return true;
		for (i = 0; t->kind == T_IS && i < t->n; i++)
			if (says_host(&t->list[i].parts[0]))
				return true;
	}
	return false;
}

struct told {
	struct answer {
		const struct node *n;
		const struct test *t;
		const struct node *host;
		bool yes, odd;		/* odd: it depends on more */
	} *v;
	size_t n, size;
};

struct told *
told_new(void)
{
	return xcalloc(1, sizeof(struct told));
}

void
told_free(struct told *t)
{
	if (t == NULL)
		return;
	free(t->v);
	free(t);
}

/* Where it is, or can be */
static struct answer *
told_at(const struct told *t, const struct node *n, const struct test *test)
{
	size_t h = (size_t)((((uintptr_t)n >> 4) * 31 + ((uintptr_t)test >>
	    4)) * 11400714819323198485u >> 20) & (t->size - 1);

	while (t->v[h].n != NULL && (t->v[h].n != n || t->v[h].t != test))
		h = (h + 1) & (t->size - 1);
	return &t->v[h];
}

static void
told_put(const struct match *m, const struct test *test, const struct node *n,
    bool yes)
{
	struct told *t = m->told;
	struct answer *a;
	size_t i;

	if (t->n * 2 >= t->size) {
		struct told old = *t;

		t->size = old.size > 0 ? old.size * 2 : 256;
		t->v = xcalloc(t->size, sizeof(*t->v));
		for (i = 0; i < old.size; i++)
			if (old.v[i].n != NULL)
				*told_at(t, old.v[i].n, old.v[i].t) = old.v[i];
		free(old.v);
	}
	a = told_at(t, n, test);
	t->n += a->n == NULL;
	*a = (struct answer){ n, test, m->host, yes, m->scope != NULL };
}

/* What's asked about one that depends on those beside it */
static void
ask(const struct match *m, const struct node *n, int what)
{
	if (m->told != NULL && n->parent != NULL)
		((struct node *)(uintptr_t)n->parent)->asked |= (uint8_t)what;
}

static const struct node *
up_from(const struct match *m, const struct node *n)
{
	const struct node *up = n != m->host ? n->parent : NULL;

	if (up == NULL || up->type == NODE_ELEMENT)
		return up;
	return m->host != NULL && up->host == m->host ? m->host : NULL;
}

static bool
has_fits(const struct match *m, const struct test *t, const struct node *n)
{
	const struct node *k;
	int i;

	for (i = 0; i < t->n; i++) {
		const struct selector *sel = &t->list[i];
		char how = sel->parts[sel->n - 1].how;

		if (how == '+' || how == '~') {
			for (k = after(n); k != NULL; k = how == '+' ? NULL :
			    after(k))
				if (fits(m, sel, 0, k))
					return true;
			continue;
		}
		for (k = n->first; k != NULL; k = how == '>' && sel->n == 1 ?
		    k->next : node_next(k, n))
			if (k != n && k->type == NODE_ELEMENT &&
			    fits(m, sel, 0, k))
				return true;
	}
	return false;
}

bool
css_backwards(const struct node *n)
{
	const char *v;

	for (; n != NULL; n = flat_up(n))
		if (n->type == NODE_ELEMENT && (v = node_attr(n, "dir")) !=
		    NULL && (same(v, "rtl") || same(v, "ltr")))
			return same(v, "rtl");
	return false;
}

/* Is what's in a field what it's for? 1 if not, or -1 if nobody asks */
static int
range_wrong(const struct node *n)
{
	const char *v, *lo, *hi;
	double x;
	char *end;

	if (n->tag != TAG_input || (v = node_attr(n, "type")) == NULL ||
	    (!same(v, "number") && !same(v, "range")))
		return -1;
	lo = node_attr(n, "min");
	hi = node_attr(n, "max");
	if (lo == NULL && hi == NULL)
		return -1;
	v = css_entered(n);
	if (v == NULL || *v == '\0')
		return 0;
	x = strtod(v, &end);
	return end == v || (lo != NULL && *lo != '\0' && x < atof(lo)) ||
	    (hi != NULL && *hi != '\0' && x > atof(hi));
}

static int
field_wrong(const struct node *n)
{
	const struct node *k;
	const char *v, *type, *at;

	if (n->tag == TAG_form || n->tag == TAG_fieldset) {
		for (k = node_next(n, n); k != NULL; k = node_next(k, n))
			if (k->type == NODE_ELEMENT && k->tag != TAG_fieldset &&
			    field_wrong(k) > 0)
				return 1;
		return 0;
	}
	if ((n->tag != TAG_input && n->tag != TAG_textarea && n->tag !=
	    TAG_select) || node_attr(n, "disabled") != NULL || node_attr(n,
	    "readonly") != NULL)
		return -1;
	type = n->tag == TAG_input ? node_attr(n, "type") : NULL;
	if (type != NULL && (same(type, "hidden") || same(type, "submit") ||
	    same(type, "button") || same(type, "reset")))
		return -1;
	if (type != NULL && (same(type, "checkbox") || same(type, "radio")))
		return node_attr(n, "required") != NULL && !css_checked(n);
	v = css_entered(n);
	if (v == NULL || *v == '\0')
		return node_attr(n, "required") != NULL;
	if (type != NULL && same(type, "email")) {
		at = strchr(v, '@');
		return at == NULL || at == v || at[1] == '\0' || at[1] == '.' ||
		    strchr(at + 1, '@') != NULL || strpbrk(v, " ,;") != NULL ||
		    v[strlen(v) - 1] == '.';
	}
	if (type != NULL && same(type, "url")) {
		at = strchr(v, ':');
		return at == NULL || at == v || at[1] == '\0' || !is_alpha(*v);
	}
	return range_wrong(n) > 0;
}

static bool
can_disable(enum tag t)
{
	return t == TAG_input || t == TAG_button || t == TAG_select ||
	    t == TAG_textarea || t == TAG_option || t == TAG_fieldset ||
	    t == TAG_optgroup;
}

static bool
test_fits(const struct match *m, const struct test *t, const struct node *n)
{
	const struct node *k;
	const char *v;
	int at = 1;
	bool r;

	switch (t->kind) {
	case T_NEVER:
		return false;
	case T_ATTR:
		return attr_fits(t, n);
	case T_ROOT:
		return n->tag == TAG_html;
	case T_EMPTY:
		if (m->told != NULL)
			((struct node *)(uintptr_t)n)->asked |= ASKED_EMPTY;
		for (k = n->first; k != NULL && k->type == NODE_COMMENT; k =
		    k->next)
			;
		return k == NULL;
	case T_NTH:
	case T_NTH_LAST:
		ask(m, n, t->a == 0 && t->b == 1 && t->n == 0 ? (t->kind ==
		    T_NTH ? ASKED_FIRST : ASKED_LAST) : t->kind == T_NTH ?
		    ASKED_BEFORE : ASKED_AFTER);
		if (t->n > 0) {
			if (!any_fits(m, t, n))
				return false;
			for (k = t->kind == T_NTH ? before(n) : after(n); k !=
			    NULL; k = t->kind == T_NTH ? before(k) : after(k))
				at += any_fits(m, t, k);
			return nth(t->a, t->b, at);
		}
		if (t->kind == T_NTH_LAST) {
			for (k = after(n); k != NULL; k = after(k))
				at++;
			return nth(t->a, t->b, at);
		}
		if (n->parent != NULL && !n->parent->counted)
			node_count(n->parent);
		return nth(t->a, t->b, n->index);
	case T_NTH_TYPE:
		ask(m, n, ASKED_BEFORE);
		for (k = before(n); k != NULL; k = before(k))
			at += k->name == n->name;
		return nth(t->a, t->b, at);
	case T_NTH_LAST_TYPE:
		ask(m, n, ASKED_AFTER);
		for (k = after(n); k != NULL; k = after(k))
			at += k->name == n->name;
		return nth(t->a, t->b, at);
	case T_ONLY:
		ask(m, n, ASKED_FIRST | ASKED_LAST);
		return before(n) == NULL && after(n) == NULL;
	case T_ONLY_TYPE:
		ask(m, n, ASKED_BEFORE | ASKED_AFTER);
		for (k = n->parent != NULL ? n->parent->first : NULL; k !=
		    NULL; k = k->next)
			if (k != n && k->name == n->name)
				return false;
		return true;
	case T_NOT:
		return !any_fits(m, t, n);
	case T_IS:
		return any_fits(m, t, n);
	case T_HAS:
		r = has_fits(m, t, n);
		if (m->told != NULL)
			told_put(m, t, n, r);
		return r;
	case T_LINK:
		return (n->tag == TAG_a || n->tag == TAG_area) &&
		    node_attr(n, "href") != NULL;
	case T_VISITED:
		if (n->tag != TAG_a || m->visited == NULL ||
		    (v = node_attr(n, "href")) == NULL)
			return false;
		else {
			char *url = url_join(m->d->base, v);

			r = url != NULL && m->visited(url);
			free(url);
			return r;
		}
	case T_CHECKED:
		if (n->tag == TAG_option) {
			k = node_up((struct node *)n, TAG_select);
			return k != NULL && k->field != NULL ?
			    css_picked(k, n) : node_attr(n, "selected") !=
			    NULL;
		}
		return n->field != NULL ? css_checked(n) : node_attr(n,
		    "checked") != NULL;
	case T_HOVER:
		return n->hovered;
	case T_ACTIVE:
		return n->pressed;
	case T_FOCUS:
		return n->focused;
	case T_FOCUS_WITHIN:
		for (k = n; k != NULL; k = node_next(k, n))
			if (k->focused)
				return true;
		return false;
	case T_REQUIRED:
	case T_OPTIONAL:
		return (n->tag == TAG_input || n->tag == TAG_select ||
		    n->tag == TAG_textarea) && (node_attr(n, "required") !=
		    NULL) == (t->kind == T_REQUIRED);
	case T_READ_ONLY:
	case T_READ_WRITE:
		return ((n->tag == TAG_input || n->tag == TAG_textarea) &&
		    node_attr(n, "readonly") == NULL && node_attr(n,
		    "disabled") == NULL) == (t->kind == T_READ_WRITE);
	case T_EMPTY_FIELD:
		return node_attr(n, "placeholder") != NULL && css_empty(n);
	case T_FULL:
		return node_attr(n, "full-screen") != NULL;
	case T_TARGET:
		v = m->d->url != NULL ? strchr(m->d->url, '#') : NULL;
		return v != NULL && n->id != NULL && strcmp(v + 1, n->id) == 0;
	case T_ALWAYS:
		return true;
	case T_SCOPE:
		return m->scope != NULL && m->scope->type == NODE_ELEMENT ? n ==
		    m->scope : n->tag == TAG_html;
	case T_MIXED:
		return false;
	case T_HOST:
		return m->host == n && (t->n == 0 || host_fits(m, t, n));
	case T_HOST_AROUND:
		for (k = m->host == n ? n : NULL; k != NULL; k = flat_up(k))
			if (k->type == NODE_ELEMENT && host_fits(m, t, k))
				return true;
		return false;
	case T_DISABLED:
		return can_disable(n->tag) && node_attr(n, "disabled") != NULL;
	case T_ENABLED:
		return can_disable(n->tag) && node_attr(n, "disabled") == NULL;
	case T_DIR:
		return css_backwards(n) == (t->a != 0);
	case T_VALID:
	case T_INVALID:
		at = field_wrong(n);
		return at >= 0 && (at > 0) == (t->kind == T_INVALID);
	case T_IN_RANGE:
	case T_OUT_OF_RANGE:
		at = range_wrong(n);
		return at >= 0 && (at > 0) == (t->kind == T_OUT_OF_RANGE);
	case T_POPOVER:
		return n->over_kind == OVER_POPOVER;
	case T_MODAL:
		return n->over_kind == OVER_MODAL;
	case T_OPEN:
		return n->open || node_attr(n, "open") != NULL;
	case T_LANG:
		for (k = n; k != NULL; k = k->parent)
			if (k->type == NODE_ELEMENT &&
			    (v = node_attr(k, "lang")) != NULL)
				return starts(v, t->value);
		return false;
	}
	return false;
}

static bool
part_fits(const struct match *m, const struct part *p, const struct node *n)
{
	const struct test *t;
	int i, k;

	if ((p->tag != NULL && p->tag != n->name && (p->tag_is == NULL ||
	    n->space == SPACE_HTML || p->tag_is != n->name)) ||
	    (p->id != NULL && p->id != n->id) || (n == m->host &&
	    !says_host(p)))
		return false;
	for (i = 0; i < p->nclasses; i++) {
		for (k = 0; k < n->nclasses; k++)
			if (n->classes[k] == p->classes[i])
				break;
		if (k == n->nclasses)
			return false;
	}
	for (t = p->tests; t != NULL; t = t->next)
		if (!test_fits(m, t, n))
			return false;
	return true;
}

static bool
fits(const struct match *m, const struct selector *sel, int i,
    const struct node *n)
{
	if (!part_fits(m, &sel->parts[i], n))
		return false;
	if (i + 1 == sel->n)
		return true;
	switch (sel->parts[i].how) {
	case '>':
		n = up_from(m, n);
		return n != NULL && fits(m, sel, i + 1, n);
	case '/':
		/* A slot can itself be in another one. */
		for (n = n->slot; n != NULL; n = n->slot)
			if (fits(m, sel, i + 1, n))
				return true;
		return false;
	case '|':
		while (n->parent != NULL)
			n = n->parent;
		return n->host != NULL && fits(m, sel, i + 1, n->host);
	case '+':
		ask(m, n, ASKED_BEFORE);
		n = before(n);
		return n != NULL && fits(m, sel, i + 1, n);
	case '~':
		ask(m, n, ASKED_BEFORE);
		while ((n = before(n)) != NULL)
			if (fits(m, sel, i + 1, n))
				return true;
		return false;
	default:
		while ((n = up_from(m, n)) != NULL)
			if (fits(m, sel, i + 1, n))
				return true;
		return false;
	}
}

/* ---- Looking for elements ---- */

struct query {
	struct sheet s;			/* only for its memory */
	struct selector *sel;
	int n;
};

struct query *
css_query(const char *text, size_t n)
{
	struct query *q = xcalloc(1, sizeof(*q));
	const char *copy = arena_text(&q->s.arena, text, n);

	q->sel = selectors_read(&q->s, copy, copy + n, &q->n, 0);
	if (q->s.odd || q->n == 0) {
		css_query_free(q);
		return NULL;
	}
	return q;
}

void
css_query_free(struct query *q)
{
	if (q == NULL)
		return;
	arena_free(&q->s.arena);
	free(q);
}

bool
css_query_fits(const struct query *q, const struct doc *d,
    const struct node *n, const struct node *scope)
{
	struct match m = { .d = d, .scope = scope };
	int i;

	for (i = 0; i < q->n; i++)
		if (q->sel[i].pseudo == 0 && fits(&m, &q->sel[i], 0, n))
			return true;
	return false;
}

/* ---- Questions about the screen ---- */

static bool
length_of(const char *p, const char *end, const struct surround *a, float *v)
{
	struct len l;
	struct style st = { .font_size = 16 };
	struct surround plain = *a;
	struct span s;

	plain.zoom = 1;
	plain.width = a->width / a->zoom;
	plain.height = a->height / a->zoom;
	p = blanks(p, end);
	end = trim_end(p, end);
	s = (struct span){ p, (size_t)(end - p) };
	if (!css_length_in(&st, &plain, s, &l) || !len_is(l))
		return false;
	*v = l.px;
	return true;
}

/* 16/9, or 1.5 */
static float
ratio_of(const char *p, const char *end)
{
	const char *q = memchr(p, '/', (size_t)(end - p));
	float over = q != NULL ? (float)atof(q + 1) : 1;

	return over > 0 ? (float)atof(p) / over : 0;
}

/* What's in one pair of brackets */
bool css_scripts, css_still;
static bool deep_in;

/* The element that @container is about just now */
static const struct node *holder;

/* style(--a: b) */
static bool
style_asked(const char *p, const char *end)
{
	const char *colon = css_scan(p, end, ":"), *name, *v;

	p = blanks(p, end);
	if (holder == NULL || holder->style == NULL || end - p < 3 || p[0] !=
	    '-' || p[1] != '-')
		return false;
	name = intern(p, (size_t)(trim_end(p, colon) - p));
	v = css_var(holder->style, name);
	if (colon == end)
		return v != NULL;
	p = blanks(colon + 1, end);
	end = trim_end(p, end);
	if (v == NULL)
		return same_n(p, (size_t)(end - p), "initial");
	v = blanks(v, v + strlen(v));
	return trim_end(v, v + strlen(v)) - v == end - p && strncmp(v, p,
	    (size_t)(end - p)) == 0;
}

static bool
feature(const char *p, const char *end, const struct surround *a)
{
	const char *q, *name, *v;
	float want, have;
	size_t n;

	p = blanks(p, end);
	end = trim_end(p, end);
	if (find_in(p, "inline-size") != NULL || find_in(p, "block-size") !=
	    NULL) {
		struct buf b = { 0 };
		bool r;

		if (deep_in)
			return false;
		buf_add(&b, "", 0);
		for (; p < end; p++)
			if (end - p >= 11 && starts(p, "inline-size")) {
				buf_str(&b, "width");
				p += 10;
			} else if (end - p >= 10 && starts(p, "block-size")) {
				buf_str(&b, "height");
				p += 9;
			} else
				buf_char(&b, *p);
		deep_in = true;
		r = feature(b.p, b.p + b.n, a);
		deep_in = false;
		buf_free(&b);
		return r;
	}
	q = css_scan(p, end, "<>=");
	if (q < end) {			/* (400px <= width < 700px) */
		const char *left = p, *op = q, *next;
		bool first = true;

		for (;;) {
			bool less = *op == '<', more = *op == '>', equal;
			float x, y;

			next = op + 1;
			equal = *op == '=' || (next < end && *next == '=');
			if (*op != '=' && equal)
				next++;
			q = css_scan(next, end, "<>=");
#define SIDE(from, to, v) do { \
	const char *s_ = blanks(from, to), *e_ = trim_end(s_, to); \
	if (same_n(s_, (size_t)(e_ - s_), "width")) \
		(v) = a->width / a->zoom; \
	else if (same_n(s_, (size_t)(e_ - s_), "height")) \
		(v) = a->height / a->zoom; \
	else if (!length_of(s_, e_, a, &(v))) \
		return false; \
} while (0)
			SIDE(left, op, x);
			SIDE(next, q, y);
#undef SIDE
			if (!((less && x < y) || (more && x > y) ||
			    (equal && x == y)))
				return false;
			if (q == end || !first)
				return true;
			first = false;
			left = next;
			op = q;
		}
	}
	q = css_scan(p, end, ":");
	name = p;
	n = (size_t)(trim_end(p, q) - p);
	v = q < end ? blanks(q + 1, end) : end;
#define IS(x) same_n(name, n, x)
#define VALUE(x) same_n(v, (size_t)(end - v), x)
	if (n > 8 && starts(name, "-webkit-")) {
		name += 8;
		n -= 8;
	}
	if (n > 4 && (starts(name, "min-") || starts(name, "max-"))) {
		bool least = lower(name[1]) == 'i';

		name += 4;
		n -= 4;
		if (starts(name, "device-")) {
			name += 7;
			n -= 7;
		}
		if (IS("resolution") || IS("pixel-ratio")) {
			want = (float)atof(v);
			if (find_in(v, "dpi") != NULL && find_in(v, "dpi") <
			    end)
				want /= 96;
			else if (find_in(v, "dpcm") != NULL && find_in(v,
			    "dpcm") < end)
				want /= 96 / 2.54f;
			return least ? 1 >= want : 1 <= want;
		}
		if (IS("color"))
			return least ? atof(v) <= 8 : atof(v) >= 8;
		if (IS("aspect-ratio"))
			return least ? a->width >= ratio_of(v, end) * a->height
			    : a->width <= ratio_of(v, end) * a->height;
		if (IS("monochrome") || IS("color-index"))
			return least ? atof(v) <= 0 : atof(v) >= 0;
		have = IS("height") ? a->height / a->zoom : a->width / a->zoom;
		if ((!IS("width") && !IS("height")) ||
		    !length_of(v, end, a, &want))
			return false;
		return least ? have >= want : have <= want;
	}
	if (IS("width") || IS("height")) {
		have = IS("height") ? a->height / a->zoom : a->width / a->zoom;
		return v == end || (length_of(v, end, a, &want) &&
		    want == have);
	}
	if (IS("orientation"))
		return VALUE(a->width > a->height ? "landscape" : "portrait");
	if (IS("prefers-color-scheme"))
		return VALUE(a->dark ? "dark" : "light");
	if (IS("hover") || IS("any-hover"))
		return v == end || VALUE("hover");
	if (IS("pointer") || IS("any-pointer"))
		return v == end || VALUE("fine");
	if (IS("prefers-reduced-motion"))
		return css_still ? v == end || VALUE("reduce") :
		    VALUE("no-preference");
	if (IS("scripting"))
		return css_scripts ? v == end || VALUE("enabled") :
		    VALUE("none");
	if (IS("color"))
		return v == end || atof(v) == 8;
	if (IS("update"))
		return v == end || VALUE("fast");
	if (IS("aspect-ratio"))
		return v == end || a->width == ratio_of(v, end) * a->height;
	if (IS("resolution"))
		return v == end || VALUE("1dppx") || VALUE("1x") ||
		    VALUE("96dpi");
	if (IS("monochrome") || IS("grid") || IS("color-index"))
		return v < end && atof(v) == 0;
	if (IS("color-gamut"))
		return v == end || VALUE("srgb");
	if (IS("dynamic-range") || IS("video-dynamic-range"))
		return VALUE("standard");
	if (IS("display-mode"))
		return VALUE("browser");
	if (IS("forced-colors") || IS("inverted-colors"))
		return VALUE("none");
	if (IS("prefers-contrast") || IS("prefers-reduced-transparency") ||
	    IS("prefers-reduced-data"))
		return VALUE("no-preference");
	if (IS("overflow-block") || IS("overflow-inline"))
		return v == end || VALUE("scroll");
	return false;
#undef IS
#undef VALUE
}

/* "a and (b or c)"; ask is what tells about one pair of brackets. */
static bool
condition(const char *p, const char *end, const struct surround *a,
    bool (*ask)(const char *, const char *, const struct surround *), int deep)
{
	bool result = true, any = false, flip = false;
	char join = '&';

	if (deep > 12)
		return false;
	while ((p = blanks(p, end)) < end) {
		const char *q = p;
		bool v;

		if (*p == '(') {
			const char *close = css_scan(p + 1, end, ")");

			q = blanks(p + 1, close);
			if (q < close && (*q == '(' || starts(q, "not ") ||
			    starts(q, "not(") || starts(q, "selector(") ||
			    starts(q, "style(")))
				v = condition(q, close, a, ask, deep + 1);
			else
				v = ask(q, close, a);
			p = close + 1;
		} else {
			while (q < end && !is_space(*q) && *q != '(')
				q++;
			if (same_n(p, (size_t)(q - p), "and")) {
				join = '&';
				p = q;
				continue;
			}
			if (same_n(p, (size_t)(q - p), "or")) {
				join = '|';
				p = q;
				continue;
			}
			if (same_n(p, (size_t)(q - p), "not")) {
				flip = true;
				p = q;
				continue;
			}
			if (same_n(p, (size_t)(q - p), "only")) {
				p = q;
				continue;
			}
			v = same_n(p, (size_t)(q - p), a->print ? "print" :
			    "screen") ||
			    same_n(p, (size_t)(q - p), "all");
			if (q < end && *q == '(') {
				const char *in = q + 1;

				q = css_scan(in, end, ")");
				if (same_n(p, (size_t)(in - 1 - p),
				    "selector")) {
					struct query *ok = css_query(in,
					    (size_t)(q - in));

					v = ok != NULL;
					css_query_free(ok);
				} else
					v = same_n(p, (size_t)(in - 1 - p),
					    "style") && style_asked(in, q);
				if (q < end)
					q++;
			}
			if (q == p)
				return false;
			p = q;
		}
		if (flip)
			v = !v;
		flip = false;
		result = !any ? v : join == '&' ? result && v : result || v;
		any = true;
	}
	return result;
}

bool
css_media(const char *query, const struct surround *a)
{
	const char *end, *comma, *p;

	if (query == NULL)
		return true;
	end = query + strlen(query);
	if (blanks(query, end) == end)
		return true;
	for (p = query; p < end; p = comma + 1) {
		const char *q = blanks(p, end);
		bool v;

		comma = css_scan(p, end, ",");
		/* "not" is about all of it here. */
		if (starts(q, "not ") && *blanks(q + 3, end) != '(')
			v = !condition(q + 4, comma, a, feature, 0);
		else
			v = condition(p, comma, a, feature, 0);
		if (v)
			return true;
	}
	return false;
}

static bool supported(const char *p, const char *end,
    const struct surround *a);

/* What's in @supports */
bool
css_supports(const char *p, size_t n)
{
	struct surround nothing = { 1000, 800, 1, false, false };
	const char *end = p + n;

	p = blanks(p, end);
	/* The brackets around a single one may be missing. */
	if (p < end && *p != '(' && css_scan(p, end, ":") < end &&
	    css_scan(p, end, "(") == end)
		return supported(p, end, &nothing);
	return condition(p, end, &nothing, supported, 0);
}

static bool
supported(const char *p, const char *end, const struct surround *a)
{
	const char *colon = css_scan(p, end, ":"), *name;

	(void)a;
	p = blanks(p, end);
	if (colon == end)
		return false;
	name = intern_lower(p, (size_t)(trim_end(p, colon) - p));
	if (name[0] == '-' && name[1] == '-')
		return true;
	p = blanks(colon + 1, end);
	return css_knows(name, (struct span){ p, (size_t)(trim_end(p, end) -
	    p) });
}

/* ---- Rules ---- */

static void rules_read(struct sheet *s, const char *p, const char *end,
    const struct media *media, int layer, const char *parent);

/* Layers in layers have names like "a.b", and a made-up part if they have none.
 * Returns its place in the sheet's list, + 1. */
static int
layer_of(struct sheet *s, const char *p, const char *end, int outer)
{
	const char *name;
	struct buf b = { 0 };
	int i;

	p = blanks(p, end);
	end = trim_end(p, end);
	if (outer != NO_LAYER && outer > 0)
		buf_printf(&b, "%s.", s->layers[outer - 1]);
	if (p == end)
		buf_printf(&b, "%p %d", (void *)s, s->nlayers);
	buf_add(&b, p, (size_t)(end - p));
	name = intern(b.p, b.n);
	buf_free(&b);
	for (i = 0; i < s->nlayers; i++)
		if (s->layers[i] == name)
			return i + 1;
	if (s->nlayers < COUNT(s->layers))
		s->layers[s->nlayers++] = name;
	return s->nlayers;
}

static void
decl_read(struct sheet *s, const char *p, const char *end, struct decl **list,
    int *n, int *room)
{
	const char *colon = memchr(p, ':', (size_t)(end - p)), *name, *v;
	struct decl d = { 0 };

	if (colon == NULL)
		return;
	v = trim_end(p, colon);
	if (v - p > 2 && p[0] == '-' && p[1] == '-')
		name = intern(p, (size_t)(v - p));
	else
		name = intern_lower(p, (size_t)(v - p));
	d.custom = name[0] == '-' && name[1] == '-';
	d.prop = d.custom ? 0 : css_property(name);
	if (!d.custom && d.prop < 0)
		return;
	d.name = name;
	v = blanks(colon + 1, end);
	end = trim_end(v, end);
	/* !important */
	if (end - v > 9 && same_n(end - 9, 9, "important")) {
		const char *q = trim_end(v, end - 9);

		if (q > v && q[-1] == '!') {
			d.important = true;
			end = trim_end(v, q - 1);
		}
	}
	d.value = arena_text(&s->arena, v, (size_t)(end - v));
	d.has_var = memchr(v, '(', (size_t)(end - v)) != NULL &&
	    find_in(d.value, "var(") != NULL;
	if (*n == *room) {
		*room = *room > 0 ? *room * 2 : 8;
		*list = xrealloc(*list, sizeof(**list) * (size_t)*room);
	}
	(*list)[(*n)++] = d;
}

/* What's in a rule's braces. Rules in there are about the parent, too. */
static void
body_read(struct sheet *s, const char *p, const char *end,
    const struct media *media, int layer, const char *sel, struct decl **list,
    int *n, int *room)
{
	while (p < end) {
		const char *q;

		p = blanks(p, end);
		if (p < end && *p == ';') {
			p++;
			continue;
		}
		if (p == end)
			break;
		q = css_scan(p, end, ";{");
		if (q < end && *q == '{' && !(p[0] == '-' && p[1] == '-')) {
			const char *close = css_scan(q + 1, end, "}");

			if (close < end)
				close++;
			if (sel != NULL && s->depth < 8) {
				s->depth++;
				rules_read(s, p, close, media, layer, sel);
				s->depth--;
			}
			p = close;
			continue;
		}
		if (*p != '@')
			decl_read(s, p, css_scan(p, end, ";"), list, n, room);
		p = css_scan(p, end, ";");
	}
}

/* "&:hover, b" inside of "a" is ":is(a):hover, :is(a) b". */
static char *
nested(const char *p, const char *end, const char *parent)
{
	struct buf b = { 0 };
	const char *comma, *q;

	buf_add(&b, "", 0);
	for (; p < end; p = comma + 1) {
		bool any = false;

		comma = css_scan(p, end, ",");
		p = blanks(p, comma);
		for (q = p; q < comma; q++)
			any = any || *q == '&';
		if (b.n > 0)
			buf_char(&b, ',');
		if (!any)
			buf_printf(&b, ":is(%s) ", parent);
		for (q = p; q < comma; q++)
			if (*q == '&')
				buf_printf(&b, ":is(%s)", parent);
			else
				buf_char(&b, *q);
	}
	return b.p;
}

static void
rule_add(struct sheet *s, const char *sel, size_t len, const char *p,
    const char *end, const struct media *media, int layer)
{
	struct decl *list = NULL;
	int n = 0, room = 0, at;
	struct rule r = { .media = media, .layer = layer };
	const struct media *m;
	char *text = NULL;

	for (m = media; m != NULL; m = m->outer)
		r.asks = r.asks || m->kind != 0;

	r.sel = selectors_read(s, sel, sel + len, &r.nsel, 0);
	at = s->nrules;
	if (s->nrules == s->rules_room) {
		s->rules_room = s->rules_room > 0 ? s->rules_room * 2 : 64;
		s->rules = xrealloc(s->rules, sizeof(*s->rules) *
		    (size_t)s->rules_room);
	}
	s->rules[s->nrules++] = r;
	if (memchr(p, '{', (size_t)(end - p)) != NULL && len < 4096)
		text = xstrndup(sel, len);
	body_read(s, p, end, media, layer, text, &list, &n, &room);
	free(text);
	s->rules[at].decls = arena_get(&s->arena, sizeof(*list) * (size_t)n);
	s->rules[at].ndecls = n;
	if (n > 0)
		memcpy(s->rules[at].decls, list, sizeof(*list) * (size_t)n);
	free(list);
}

/* from { left: 0 } 50%, 70% { left: 4px } ... */
static void
keys_read(struct sheet *s, const char *p, const char *end, struct frames *f)
{
	struct key *k = NULL;
	int n = 0, room = 0;

	while ((p = blanks(p, end)) < end) {
		const char *q = css_scan(p, end, "{"), *close;
		struct span all = { p, (size_t)(q - p) }, one;
		struct decl *list = NULL;
		int nd = 0, rd = 0;

		if (q == end)
			break;
		close = css_scan(q + 1, end, "}");
		if (n == room) {
			room = room > 0 ? room * 2 : 8;
			k = xrealloc(k, sizeof(*k) * (size_t)room);
		}
		k[n] = (struct key){ 0 };
		while (span_next(&all, &one, ',') && k[n].nat < COUNT(k->at)) {
			float at = span_is(one, "from") ? 0 : span_is(one,
			    "to") ? 100 : one.n > 1 && one.s[one.n - 1] == '%' ?
			    (float)atof(one.s) : -1;

			if (at >= 0 && at <= 100)
				k[n].at[k[n].nat++] = at / 100;
		}
		body_read(s, q + 1, close, NULL, 0, NULL, &list, &nd, &rd);
		k[n].decls = arena_get(&s->arena, sizeof(*list) * (size_t)(nd +
		    1));
		if (nd > 0)
			memcpy(k[n].decls, list, sizeof(*list) * (size_t)nd);
		free(list);
		k[n].ndecls = nd;
		if (k[n].nat > 0)
			n++;
		p = close < end ? close + 1 : end;
	}
	f->keys = arena_get(&s->arena, sizeof(*k) * (size_t)(n + 1));
	if (n > 0)
		memcpy(f->keys, k, sizeof(*k) * (size_t)n);
	f->nkeys = n;
	free(k);
}

void
css_keys(struct arena *a, const char *text, size_t n, struct frames *f)
{
	struct sheet s = { .arena = *a };

	keys_read(&s, text, text + n, f);
	*a = s.arena;
}

const struct frames *
css_frames(const struct sheet *s, const char *name)
{
	int i;

	for (i = s->nframes - 1; i >= 0; i--)
		if (s->frames[i].name == name)
			return &s->frames[i];
	return NULL;
}

int
css_faces(const struct sheet *s)
{
	return s->nfaces;
}

const struct face_rule *
css_face(const struct sheet *s, int i, const struct surround *around)
{
	const struct media *m;

	for (m = s->faces[i].media; m != NULL; m = m->outer)
		if (!css_media(m->query, around))
			return NULL;
	return &s->faces[i].r;
}

static void
face_read(struct sheet *s, const char *p, const char *end,
    const struct media *media)
{
	struct face_at f = { .r = { .light = 400, .heavy = 400 }, .media =
	    media };
	const char *to, *colon;

	for (; p < end; p = to + 1) {
		struct span what, is, one;

		p = blanks(p, end);
		to = css_scan(p, end, ";");
		colon = css_scan(p, to, ":");
		if (colon >= to)
			continue;
		what = (struct span){ p, (size_t)(trim_end(p, colon) - p) };
		is.s = blanks(colon + 1, to);
		is.n = (size_t)(trim_end(is.s, to) - is.s);
		if (span_is(what, "font-family")) {
			char *name = css_string(is);

			f.r.family = arena_text(&s->arena, name, strlen(name));
			free(name);
		} else if (span_is(what, "src"))
			f.r.src = arena_text(&s->arena, is.s, is.n);
		else if (span_is(what, "unicode-range"))
			f.r.range = arena_text(&s->arena, is.s, is.n);
		else if (span_is(what, "font-style"))
			f.r.italic = starts(is.s, "italic") || starts(is.s,
			    "oblique");
		else if (span_is(what, "font-weight")) {
			int i = 0, v[2] = { 400, 400 };

			while (i < 2 && span_next(&is, &one, ' ')) {
				v[i] = span_is(one, "bold") ? 700 : is_digit(
				    *one.s) ? atoi(one.s) : 400;
				i++;
			}
			if (i == 1)
				v[1] = v[0];
			f.r.light = v[0] < v[1] ? v[0] : v[1];
			f.r.heavy = v[0] < v[1] ? v[1] : v[0];
		}
	}
	if (f.r.family == NULL || f.r.src == NULL)
		return;
	if (s->nfaces % 16 == 0)
		s->faces = xrealloc(s->faces, sizeof(f) * (size_t)(s->nfaces +
		    16));
	s->faces[s->nfaces++] = f;
}

static void
at_rule(struct sheet *s, const char *name, const char *p, const char *q,
    const char *block, const char *close, const struct media *media, int layer,
    const char *parent)
{
	struct surround nothing = { 1000, 800, 1, false, false };
	struct media *m;

	if (block == NULL) {
		if (strcmp(name, "layer") == 0) {
			const char *comma;

			for (; p < q; p = comma + 1) {
				comma = css_scan(p, q, ",");
				layer_of(s, p, comma, layer);
			}
		} else if (strcmp(name, "import") == 0 &&
		    s->nimports < COUNT(s->imports)) {
			struct span all = { p, (size_t)(q - p) }, one;
			struct import *i = &s->imports[s->nimports];
			char *url;

			if (!span_next(&all, &one, ' '))
				return;
			url = css_url(one);
			if (url == NULL)
				url = css_string(one);
			i->url = arena_text(&s->arena, url, strlen(url));
			free(url);
			while (all.n > 0 && is_space(*all.s))
				all.s++, all.n--;
			if (all.n >= 5 && starts(all.s, "layer")) {
				struct span in = { "", 0 };

				span_next(&all, &one, ' ');
				span_call(one, "layer", &in);
				i->layer = arena_text(&s->arena, in.s, in.n);
				while (all.n > 0 && is_space(*all.s))
					all.s++, all.n--;
			}
			if (starts(all.s, "supports(") && all.n > 9) {
				struct span in;

				span_next(&all, &one, ' ');
				if (!span_call(one, "supports", &in) ||
				    !css_supports(in.s, in.n))
					return;
				while (all.n > 0 && is_space(*all.s))
					all.s++, all.n--;
			}
			i->media = all.n > 0 ? arena_text(&s->arena, all.s,
			    all.n) : NULL;
			s->nimports++;
		}
		return;
	}
	if (strcmp(name, "media") == 0) {
		if (s->nmedia == COUNT(s->media))
			return;
		m = arena_get(&s->arena, sizeof(*m));
		m->outer = media;
		m->query = arena_text(&s->arena, p, (size_t)(q - p));
		s->media[s->nmedia++] = m;
		media = m;
	} else if (strcmp(name, "supports") == 0) {
		if (!condition(p, q, &nothing, supported, 0))
			return;
	} else if (strcmp(name, "property") == 0) {
		struct known_var *v;
		const char *to, *colon;

		if (q - p < 3 || p[0] != '-' || p[1] != '-')
			return;
		if (s->nvars % 64 == 0)
			s->vars = xrealloc(s->vars, sizeof(*v) * (size_t)(
			    s->nvars + 64));
		v = &s->vars[s->nvars++];
		*v = (struct known_var){ intern(p, (size_t)(q - p)), NULL,
		    false };
		for (; block < close; block = to + 1) {
			struct span what, is;

			block = blanks(block, close);
			to = css_scan(block, close, ";");
			colon = css_scan(block, to, ":");
			if (colon >= to)
				continue;
			what = (struct span){ block, (size_t)(trim_end(block,
			    colon) - block) };
			is.s = blanks(colon + 1, to);
			is.n = (size_t)(trim_end(is.s, to) - is.s);
			if (span_is(what, "initial-value"))
				v->value = arena_text(&s->arena, is.s, is.n);
			else if (span_is(what, "inherits"))
				v->handed_down = span_is(is, "true");
		}
		return;
	} else if (strcmp(name, "keyframes") == 0 || strcmp(name,
	    "-webkit-keyframes") == 0) {
		struct frames f = { 0 };
		struct span is = { p, (size_t)(q - p) };
		char *text = css_string(is);

		f.name = text != NULL ? intern(text, strlen(text)) :
		    name_read(&p, q, false);
		free(text);
		if (f.name == NULL)
			return;
		keys_read(s, block, close, &f);
		if (s->nframes % 16 == 0)
			s->frames = xrealloc(s->frames, sizeof(f) * (size_t)(
			    s->nframes + 16));
		s->frames[s->nframes++] = f;
		return;
	} else if (strcmp(name, "font-face") == 0) {
		face_read(s, block, close, media);
		return;
	} else if (strcmp(name, "layer") == 0)
		layer = layer_of(s, p, q, layer);
	else if (strcmp(name, "container") == 0 || strcmp(name, "scope") ==
	    0 || strcmp(name, "starting-style") == 0) {
		if (s->nmedia == COUNT(s->media))
			return;
		m = arena_get(&s->arena, sizeof(*m));
		m->outer = media;
		m->kind = name[0] == 'c' ? 'c' : name[1] == 'c' ? 's' : 'n';
		s->media[s->nmedia++] = m;
		media = m;
		if (m->kind == 'n')
			s->starts = true;
		else if (m->kind == 's') {
			const char *to = p < q ? css_scan(p + 1, q, ")") : q;

			if (p < q && *p == '(') {
				m->from = selectors_read(s, p + 1, to,
				    &m->nfrom, 0);
				p = blanks(to < q ? to + 1 : q, q);
			}
			if (starts(p, "to") && (p = blanks(p + 2, q)) < q &&
			    *p == '(')
				m->to = selectors_read(s, p + 1, css_scan(p +
				    1, q, ")"), &m->nto, 0);
			if (m->from != NULL && m->nfrom == 0)
				return;
		} else {
			const char *at = p, *word = name_read(&at, q, false);

			if (word != NULL && *blanks(at, q) != ')' && !(at < q &&
			    *at == '(') && !same(word, "not")) {
				m->name = word;
				p = blanks(at, q);
			}
			m->query = arena_text(&s->arena, p, (size_t)(q - p));
		}
	} else
		return;
	if (s->depth < 32) {
		s->depth++;
		if (parent != NULL) {
			/* Its declarations are the parent's. */
			struct buf b = { 0 };

			buf_str(&b, parent);
			rule_add(s, b.p, b.n, block, close, media, layer);
			buf_free(&b);
		} else
			rules_read(s, block, close, media, layer, NULL);
		s->depth--;
	}
}

static void
rules_read(struct sheet *s, const char *p, const char *end,
    const struct media *media, int layer, const char *parent)
{
	while (p < end) {
		const char *q, *close;

		p = blanks(p, end);
		if (p == end)
			break;
		if (starts(p, "<!--")) {
			p += 4;
			continue;
		}
		if (starts(p, "-->")) {
			p += 3;
			continue;
		}
		if (*p == '}' || *p == ';') {
			p++;
			continue;
		}
		if (*p == '@') {
			const char *name;

			p++;
			name = name_read(&p, end, true);
			q = css_scan(p, end, ";{");
			close = q;
			if (q < end && *q == '{')
				close = css_scan(q + 1, end, "}");
			if (name != NULL)
				at_rule(s, name, blanks(p, q), trim_end(p, q),
				    q < end && *q == '{' ? q + 1 : NULL,
				    close, media, layer, parent);
			p = close < end ? close + 1 : end;
			continue;
		}
		q = css_scan(p, end, "{");
		if (q == end)
			break;
		close = css_scan(q + 1, end, "}");
		if (parent != NULL) {
			char *sel = nested(p, trim_end(p, q), parent);

			if (strlen(sel) < 8192)
				rule_add(s, sel, strlen(sel), q + 1, close,
				    media, layer);
			free(sel);
		} else
			rule_add(s, p, (size_t)(trim_end(p, q) - p), q + 1,
			    close, media, layer);
		p = close < end ? close + 1 : end;
	}
}

struct sheet *
css_parse(const char *text, size_t n, const char *base, const char *media,
    const char *layer)
{
	static uint64_t ids;
	struct sheet *s = xcalloc(1, sizeof(*s));
	const struct media *outer = NULL;
	struct buf b = { 0 };
	size_t i, from = 0;

	s->id = ++ids;
	s->base = xstrdup(base);
	/* Comments go first. */
	buf_add(&b, "", 0);
	for (i = 0; i < n; i++) {
		if (text[i] == '"' || text[i] == '\'') {
			char quote = text[i++];

			while (i < n && text[i] != quote && text[i] != '\n') {
				if (text[i] == '\\')
					i++;
				i++;
			}
		} else if (text[i] == '\\')
			i++;
		else if (text[i] == '/' && i + 1 < n && text[i + 1] == '*') {
			buf_add(&b, text + from, i - from);
			buf_char(&b, ' ');
			for (i += 2; i < n && !(text[i] == '*' && i + 1 < n &&
			    text[i + 1] == '/'); i++)
				;
			from = i + 2;
			i++;
		}
	}
	if (from < n)
		buf_add(&b, text + from, n - from);
	if (media != NULL && *media != '\0') {
		struct media *m = arena_get(&s->arena, sizeof(*m));

		m->query = arena_text(&s->arena, media, strlen(media));
		s->media[s->nmedia++] = m;
		outer = m;
	}
	rules_read(s, b.p, b.p + b.n, outer, layer != NULL ? layer_of(s, layer,
	    layer + strlen(layer), NO_LAYER) : NO_LAYER, NULL);
	buf_free(&b);
	return s;
}

void
css_free(struct sheet *s)
{
	if (s == NULL)
		return;
	arena_free(&s->arena);
	free(s->rules);
	free(s->vars);
	free(s->frames);
	free(s->faces);
	free(s->base);
	free(s);
}

int
css_imports(const struct sheet *s)
{
	return s->nimports;
}

const char *
css_import(const struct sheet *s, int i, const char **media,
    const char **layer)
{
	*layer = s->imports[i].layer;
	*media = s->imports[i].media;
	return s->imports[i].url;
}

const char *
css_base(const struct sheet *s)
{
	return s->base;
}

/* style="..." */
struct decl *
css_inline(const char *text, struct arena *a, int *count)
{
	struct sheet s = { 0 };
	struct decl *list = NULL, *r;
	int n = 0, room = 0;

	s.arena = *a;
	body_read(&s, text, text + strlen(text), NULL, 0, NULL, &list, &n,
	    &room);
	r = arena_get(&s.arena, sizeof(*list) * (size_t)n);
	if (n > 0)
		memcpy(r, list, sizeof(*list) * (size_t)n);
	*a = s.arena;
	free(list);
	*count = n;
	return r;
}

/* ---- Finding the rules for an element ----
 * Each selector waits in one place: with its id, else a class, else the name
 * of an attribute, else its tag. */

struct entry {
	const struct selector *sel;
	const struct rule *rule;
	const char *base;
	int order, layer;
	const char *key;
	int next;			/* + 1, or 0 */
	uint16_t need[3];		/* + 1: bits of the crowd */
	char way;			/* of sel */
	uint64_t own;			/* what the element itself has to have */
	bool asks;			/* of the rule */
};

struct finder {
	struct entry *e;
	int n, room;
	int *first;			/* + 1 */
	int *often;			/* only while it's made */
	int size;
	int rest;			/* those for any element */
	struct surround around;
	bool starts;			/* there's @starting-style */
};

static unsigned
slot(const struct finder *f, const char *key)
{
	uintptr_t v = (uintptr_t)key;

	return (unsigned)((v >> 4) * 2654435761u) & (unsigned)(f->size - 1);
}

static int
crowd_bit(const char *key)
{
	return (int)(((uintptr_t)key >> 4) * 11400714819323198485u >> 55);
}

static void
crowd_put(struct crowd *c, const char *key)
{
	int bit = crowd_bit(key);

	c->bits[bit / 64] |= (uint64_t)1 << bit % 64;
}

void
crowd_add(struct crowd *c, const struct node *n)
{
	int i;

	crowd_put(c, n->name);
	if (n->id != NULL)
		crowd_put(c, n->id);
	for (i = 0; i < n->nclasses; i++)
		crowd_put(c, n->classes[i]);
}

/* One bit of 64 for a name */
static uint64_t
own_bit(const char *key)
{
	return (uint64_t)1 << (((uintptr_t)key >> 4) * 11400714819323198485u >>
	    58);
}

static uint64_t
own_bits(const struct node *n)
{
	uint64_t all = own_bit(n->name);
	int i;

	if (n->id != NULL)
		all |= own_bit(n->id);
	for (i = 0; i < n->nclasses; i++)
		all |= own_bit(n->classes[i]);
	for (i = 0; i < n->nattrs; i++)
		all |= own_bit(n->attrs[i].name);
	return all;
}

/* What an element has to have, and what has to be around it, so that it can fit
 * at all */
static void
needs(struct entry *e)
{
	const struct selector *s = e->sel;
	const struct part *first = &s->parts[0];
	const struct test *t;
	int i, k, n = 0;

	e->own = first->id != NULL ? own_bit(first->id) : 0;
	if (first->tag != NULL && first->tag_is == NULL)
		e->own |= own_bit(first->tag);
	for (i = 0; i < first->nclasses; i++)
		e->own |= own_bit(first->classes[i]);
	for (t = first->tests; t != NULL; t = t->next)
		if (t->kind == T_ATTR)
			e->own |= own_bit(t->name);

	for (i = 1; i < s->n; i++) {
		const struct part *p = &s->parts[i];

		if (s->parts[i - 1].how == '+' || s->parts[i - 1].how == '~')
			continue;	/* it's only beside something */
		if (p->id != NULL && n < COUNT(e->need))
			e->need[n++] = (uint16_t)(crowd_bit(p->id) + 1);
		for (k = 0; k < p->nclasses && n < COUNT(e->need); k++)
			e->need[n++] = (uint16_t)(crowd_bit(p->classes[k]) +
			    1);
		if (p->tag != NULL && p->id == NULL && p->nclasses == 0 &&
		    n < COUNT(e->need))
			e->need[n++] = (uint16_t)(crowd_bit(p->tag) + 1);
	}
	while (n < COUNT(e->need))
		e->need[n++] = 0;
}

static bool
is_around(const struct entry *e, const struct crowd *c)
{
	int i;

	for (i = 0; i < COUNT(e->need) && e->need[i] != 0; i++)
		if (!(c->bits[(e->need[i] - 1) / 64] >> (e->need[i] - 1) % 64 &
		    1))
			return false;
	return true;
}

static const char for_root[] = ":root", for_none[] = "",
    for_over[] = ":over";

/* What an element has to have for a rule to fit. Of its classes, that's the one
 * that the fewest rules have: on some pages, nearly all elements share one. */
static const char *
key_of(const struct finder *f, const struct part *p)
{
	const struct test *t;
	const char *key;
	int i, best = 0;

	if (p->id != NULL)
		return p->id;
	for (i = 1; i < p->nclasses; i++)
		if (f->often[slot(f, p->classes[i])] < f->often[slot(f,
		    p->classes[best])])
			best = i;
	if (p->nclasses > 0)
		return p->classes[best];
	for (t = p->tests; t != NULL; t = t->next)
		if (t->kind == T_ATTR)
			return t->name;
	for (t = p->tests; t != NULL; t = t->next)
		if (t->kind == T_POPOVER || t->kind == T_MODAL)
			return for_over;
		else if (t->kind == T_ROOT || t->kind == T_NEVER)
			return t->kind == T_ROOT ? for_root : for_none;
	if (p->tag != NULL && p->tag_is == NULL)
		return p->tag;
	for (t = p->tests; t != NULL; t = t->next)
		if (t->kind == T_IS && t->n == 1 &&
		    (key = key_of(f, &t->list[0].parts[0])) != NULL)
			return key;
	return NULL;
}

uint64_t
sheet_id(const struct sheet *s)
{
	return s->id;
}

/* ---- Layers: who comes first ---- */

struct layers {
	const char **name;		/* by when they were first heard of */
	int *at;			/* their places, later on */
	int n, room;
};

static int
layer_seen(struct layers *l, const char *name, size_t n)
{
	const char *is = intern(name, n);
	int i;

	for (i = 0; i < l->n; i++)
		if (l->name[i] == is)
			return i;
	if (l->n == l->room) {
		l->room = l->room * 2 + 16;
		l->name = xrealloc(l->name, sizeof(*l->name) *
		    (size_t)l->room);
	}
	l->name[l->n] = is;
	return l->n++;
}

static const struct layers *sorting;

/* What's in a layer inside of another one counts less than what's in that one
 * itself. */
static int
by_layer(const void *a, const void *b)
{
	const char *x = sorting->name[*(const int *)a], *y =
	    sorting->name[*(const int *)b];
	size_t i, n;

	if (x == y)
		return 0;
	for (i = 0; x[i] != '\0' && x[i] == y[i]; i++)
		;
	if (x[i] == '\0' && y[i] == '.')
		return 1;
	if (y[i] == '\0' && x[i] == '.')
		return -1;
	while (i > 0 && x[i - 1] != '.')
		i--;
	n = strcspn(x + i, ".");
	return layer_seen((struct layers *)(uintptr_t)sorting, x, i + n) <
	    layer_seen((struct layers *)(uintptr_t)sorting, y, i + strcspn(y +
	    i, ".")) ? -1 : 1;
}

/* For each layer of each sheet its place among all of them */
static int **
layers_make(struct sheet *const *sheets, int n)
{
	struct layers l = { 0 };
	int **to = xcalloc((size_t)n + 1, sizeof(*to)), *order, i, k;
	const char *dot;

	for (i = 0; i < n; i++)
		for (k = 0; k < sheets[i]->nlayers; k++) {
			const char *name = sheets[i]->layers[k];

			for (dot = name; (dot = strchr(dot, '.')) != NULL;
			    dot++)
				layer_seen(&l, name, (size_t)(dot - name));
			layer_seen(&l, name, strlen(name));
		}
	order = xmalloc(sizeof(*order) * (size_t)(l.n + 1));
	l.at = xmalloc(sizeof(*l.at) * (size_t)(l.n + 1));
	for (i = 0; i < l.n; i++)
		order[i] = i;
	sorting = &l;
	qsort(order, (size_t)l.n, sizeof(*order), by_layer);
	for (i = 0; i < l.n; i++)
		l.at[order[i]] = i + 1;
	for (i = 0; i < n; i++) {
		to[i] = xmalloc(sizeof(**to) * (size_t)(sheets[i]->nlayers +
		    1));
		for (k = 0; k < sheets[i]->nlayers; k++)
			to[i][k] = l.at[layer_seen(&l, sheets[i]->layers[k],
			    strlen(sheets[i]->layers[k]))];
	}
	free(order);
	free(l.at);
	free(l.name);
	return to;
}

/* Those that are looked at one after the other are next to each other. */
static void
in_rows(struct finder *f)
{
	struct entry *new = xmalloc(sizeof(*new) * (size_t)(f->n + 1));
	int i, k, n = 0;

	for (i = -1; i < f->size; i++) {
		int *at = i < 0 ? &f->rest : &f->first[i];

		for (k = *at, *at = k != 0 ? n + 1 : 0; k != 0; k = f->e[k -
		    1].next) {
			new[n] = f->e[k - 1];
			new[n].next = new[n].next != 0 ? n + 2 : 0;
			n++;
		}
	}
	free(f->e);
	f->e = new;
	f->room = f->n + 1;
}

struct finder *
finder_new(struct sheet *const *sheets, int nsheets,
    const struct surround *around)
{
	struct finder *f = xcalloc(1, sizeof(*f));
	int i, k, m, c, total = 0, **layers = layers_make(sheets, nsheets);

	f->around = *around;

	for (i = 0; i < nsheets; i++)
		total += sheets[i]->nrules;
	for (f->size = 64; f->size < total * 2; f->size *= 2)
		;
	f->first = xcalloc((size_t)f->size, sizeof(*f->first));
	f->often = xcalloc((size_t)f->size, sizeof(*f->often));
	for (i = 0; i < nsheets; i++)
		for (k = 0; k < sheets[i]->nrules; k++)
			for (m = 0; m < sheets[i]->rules[k].nsel; m++) {
				const struct part *p = &sheets[i]->rules[k].
				    sel[m].parts[0];

				for (c = 0; c < p->nclasses; c++)
					f->often[slot(f, p->classes[c])]++;
			}
	for (i = 0; i < nsheets; i++) {
		struct sheet *s = sheets[i];

		for (k = 0; k < s->nmedia; k++)
			s->media[k]->on = (s->media[k]->outer == NULL ||
			    s->media[k]->outer->on) && (s->media[k]->kind != 0
			    || css_media(s->media[k]->query, around));
		for (k = 0; k < s->nrules; k++) {
			const struct rule *r = &s->rules[k];

			if ((r->media != NULL && !r->media->on) ||
			    r->ndecls == 0)
				continue;
			for (m = 0; m < r->nsel; m++) {
				const struct part *p = &r->sel[m].parts[0];
				struct entry *e;
				int *at;

				if (r->sel[m].pseudo == 'x')
					continue;
				if (f->n == f->room) {
					f->room = f->room > 0 ? f->room * 2 :
					    64;
					f->e = xrealloc(f->e, sizeof(*f->e) *
					    (size_t)f->room);
				}
				e = &f->e[f->n++];
				e->sel = &r->sel[m];
				e->rule = r;
				e->base = s->base;
				e->order = f->n;
				e->layer = r->layer == NO_LAYER ? NO_LAYER :
				    layers[i][r->layer - 1];
				e->key = e->sel->pseudo == 'd' ? for_over :
				    key_of(f, p);
				at = e->key == NULL ? &f->rest :
				    &f->first[slot(f, e->key)];
				e->next = *at;
				needs(e);
				e->way = e->sel->way;
				e->asks = e->rule->asks;
				*at = f->n;
			}
		}
		f->starts = f->starts || s->starts;
		free(layers[i]);
	}
	free(layers);
	free(f->often);
	f->often = NULL;
	in_rows(f);
	return f;
}

void
finder_free(struct finder *f)
{
	if (f == NULL)
		return;
	free(f->e);
	free(f->first);
	free(f);
}

static int
by_weight(const void *a, const void *b)
{
	const struct found *x = a, *y = b;

	if (x->layer != y->layer)
		return x->layer < y->layer ? -1 : 1;
	if (x->weight != y->weight)
		return x->weight < y->weight ? -1 : 1;
	if (x->near != y->near)
		return x->near > y->near ? -1 : 1;
	return x->order < y->order ? -1 : x->order > y->order;
}

/* ---- What depends on the elements around ---- */

static bool
has_word(const char *s, const char *word)
{
	struct span all = { s, strlen(s) }, one;

	while (span_next(&all, &one, ' '))
		if (one.n == strlen(word) && memcmp(one.s, word, one.n) == 0)
			return true;
	return false;
}

/* The one that a container's question is for, and its answer */
static bool
holder_says(const struct finder *f, const struct media *m,
    const struct node *n)
{
	struct surround a = f->around;
	bool sizes = find_in(m->query, "width") != NULL || find_in(m->query,
	    "height") != NULL || find_in(m->query, "-size") != NULL ||
	    find_in(m->query, "aspect-ratio") != NULL || find_in(m->query,
	    "orientation") != NULL, high = find_in(m->query, "height") !=
	    NULL || find_in(m->query, "block-size") != NULL || find_in(
	    m->query, "aspect-ratio") != NULL || find_in(m->query,
	    "orientation") != NULL, r;
	const struct node *k;

	for (k = flat_up(n); k != NULL; k = flat_up(k)) {
		const struct style *st = k->style;

		if (k->type != NODE_ELEMENT || st == NULL)
			continue;
		if (m->name != NULL && (st->holder_name == NULL || !has_word(
		    st->holder_name, m->name)))
			continue;
		if (sizes && (st->holder == W_normal || (high && st->holder !=
		    W_size)))
			continue;
		break;
	}
	if (k == NULL || (sizes && k->hold_w < 0))
		return false;
	if (*m->query == '\0')
		return true;
	a.width = k->hold_w;
	a.height = k->hold_h;
	holder = k;
	r = condition(m->query, m->query + strlen(m->query), &a, feature, 0);
	holder = NULL;
	return r;
}

static bool
list_fits(const struct match *m, const struct selector *list, int n,
    const struct node *k)
{
	int i;

	for (i = 0; i < n; i++)
		if (list[i].pseudo == 0 && fits(m, &list[i], 0, k))
			return true;
	return false;
}

/* Does a rule that's in @container, @scope and the like fit? */
static bool
asks_fit(const struct finder *f, const struct match *m, const struct entry *e,
    const struct media *is, const struct node *n, int *near)
{
	struct match in = *m;
	const struct node *root, *k;
	int far = 0;

	for (; is != NULL; is = is->outer) {
		if (is->kind == 'n' && !m->starting)
			return false;
		if (is->kind == 'c' && !holder_says(f, is, n))
			return false;
		if (is->kind == 's')
			break;
	}
	if (is == NULL)
		return fits(&in, e->sel, 0, n);
	for (root = n; root != NULL; root = up_from(m, root), far++) {
		if (is->from != NULL ? !list_fits(m, is->from, is->nfrom,
		    root) : root->tag != TAG_html)
			continue;
		in.scope = root;
		for (k = n; k != root && !list_fits(&in, is->to, is->nto, k);
		    k = up_from(m, k))
			;
		if (k != root || !fits(&in, e->sel, 0, n))
			continue;
		*near = far;
		/* What's around that one has its say, too. */
		for (is = is->outer; is != NULL; is = is->outer) {
			if ((is->kind == 'n' && !m->starting) ||
			    (is->kind == 'c' && !holder_says(f, is, n)))
				return false;
			if (is->kind != 's' || is->from == NULL)
				continue;
			for (k = root; k != NULL && !list_fits(m, is->from,
			    is->nfrom, k); k = up_from(m, k))
				;
			if (k == NULL)
				return false;
		}
		return true;
	}
	return false;
}

static void
look(const struct finder *f, const struct match *m, int at, const char *key,
    uint64_t own, const struct crowd *around, const struct node *n,
    struct found *out, int *count, int room)
{
	while (at != 0) {
		const struct entry *e = &f->e[at - 1];
		int near = INT_MAX;

		if (e->key == key && (e->own & ~own) == 0 && *count < room &&
		    is_around(e, around) &&
		    e->way == m->way && (e->asks ? asks_fit(f, m, e,
		    e->rule->media, n, &near) : fits(m, e->sel, 0, n))) {
			struct found *r = &out[(*count)++];

			r->decls = e->rule->decls;
			r->n = e->rule->ndecls;
			r->weight = e->sel->weight;
			r->layer = e->layer;
			r->near = near;
			r->order = e->order;
			r->pseudo = e->sel->pseudo;
			r->base = e->base;
		}
		at = e->next;
	}
}

int
finder_find(const struct finder *f, const struct doc *d,
    bool (*visited)(const char *), const struct crowd *around,
    const struct node *n, const struct node *host, char way,
    bool starting, struct told *told, struct found *out, int room)
{
	struct match m = { visited, d, NULL, host, way, starting, told };
	uint64_t own = own_bits(n);
	int count = 0, i;

	look(f, &m, f->rest, NULL, own, around, n, out, &count, room);
	look(f, &m, f->first[slot(f, n->name)], n->name, own, around, n, out,
	    &count, room);
	for (i = 0; i < n->nclasses; i++)
		look(f, &m, f->first[slot(f, n->classes[i])], n->classes[i],
		    own, around, n, out, &count, room);
	if (n->id != NULL)
		look(f, &m, f->first[slot(f, n->id)], n->id, own, around, n, out,
		    &count, room);
	if (n->parent == NULL || n->parent->type != NODE_ELEMENT)
		look(f, &m, f->first[slot(f, for_root)], for_root, own, around,
		    n, out, &count, room);
	if (n->over != 0)
		look(f, &m, f->first[slot(f, for_over)], for_over, own, around,
		    n, out, &count, room);
	for (i = 0; i < n->nattrs; i++)
		look(f, &m, f->first[slot(f, n->attrs[i].name)],
		    n->attrs[i].name, own, around, n, out, &count, room);
	qsort(out, (size_t)count, sizeof(*out), by_weight);
	return count;
}

bool
finder_starts(const struct finder *f)
{
	return f->starts;
}

int
css_vars(const struct sheet *s, const struct known_var **v)
{
	*v = s->vars;
	return s->nvars;
}

/* ---- What a change reaches ----
 * For each name that some selector has: how far from an element things can be
 * different if that one gets or loses it. */

struct reach {
	struct { const char *key; uint8_t far; } *v;
	int n, size;
	uint8_t kinds[T_MODAL + 1];	/* the same for :hover and so on */
	bool any;			/* :has() of who knows what */
	bool asks;			/* @container style(...) */
	/* All that ask for :has(), :hover and the like, and what they're a
	 * part of: then that one's names have to fit too. */
	struct asker {
		const struct part *p;
		int of;			/* or -1 */
		uint8_t kind, far;
		bool after;		/* :has(+ ...) */
		bool always;		/* any change can matter to it */
		const struct test *has;
		bool now;		/* something like it is different */
	} *askers;
	struct node **had;		/* those that it can matter to */
	int nhad, had_room;
	uint32_t turn;			/* never the same: what's in had has it,
					 * too */
	int nasks, asks_room;
};

int
reach_more(int a, int b)
{
	int far = (a & ~REACH_HAD) > (b & ~REACH_HAD) ? a : b;

	return far | ((a | b) & REACH_HAD);
}

static void
reach_put(struct reach *r, const char *key, uint8_t far)
{
	unsigned h;
	int i;

	if (r->n * 2 >= r->size) {
		struct reach old = *r;

		r->size = old.size > 0 ? old.size * 2 : 1024;
		r->v = xcalloc((size_t)r->size, sizeof(*r->v));
		r->n = 0;
		for (i = 0; i < old.size; i++)
			if (old.v[i].key != NULL)
				reach_put(r, old.v[i].key, old.v[i].far);
		free(old.v);
	}
	h = (unsigned)(((uintptr_t)key >> 4) * 2654435761u);
	for (h &= (unsigned)(r->size - 1); r->v[h].key != NULL && r->v[h].key !=
	    key; h = (h + 1) & (unsigned)(r->size - 1))
		;
	r->n += r->v[h].key == NULL;
	r->v[h].key = key;
	r->v[h].far = (uint8_t)reach_more(r->v[h].far, far);
}

static int
ask_add(struct reach *r, const struct part *p, int of, int kind, uint8_t far)
{
	if (r->nasks == r->asks_room) {
		r->asks_room = r->asks_room * 2 + 64;
		r->askers = xrealloc(r->askers, sizeof(*r->askers) *
		    (size_t)r->asks_room);
	}
	r->askers[r->nasks] = (struct asker){ .p = p, .of = of, .kind =
	    (uint8_t)kind, .far = far };
	return r->nasks++;
}

static void reach_part(struct reach *r, const struct part *p, uint8_t far,
    bool had, int of);

/* far: what the one it ends at can do already. of: the asker whose element
 * that is as well, or -1 */
static void
reach_list(struct reach *r, const struct selector *s, int n, uint8_t far,
    bool had, int of)
{
	int i, k;

	for (i = 0; i < n; i++) {
		uint8_t f = far;
		char first = s[i].n > 0 ? s[i].parts[s[i].n - 1].how : 0;

		if (had && (first == '+' || first == '~'))
			r->any = true;
		for (k = 0; k < s[i].n; k++) {
			char how = k > 0 ? s[i].parts[k - 1].how : 0;

			if (how == '+' || how == '~')
				f = (uint8_t)reach_more(f, REACH_BESIDE);
			else if (how != 0)
				f = (uint8_t)reach_more(f, REACH_INSIDE);
			r->any = r->any || (had && (how == '+' || how == '~'));
			reach_part(r, &s[i].parts[k], f, had, k == 0 ? of :
			    -1);
		}
	}
}

/* :has() of something that comes after it */
static bool
has_after(const struct test *t)
{
	int i;
	char how;

	for (i = 0; i < t->n; i++) {
		how = t->list[i].n > 0 ? t->list[i].parts[t->list[i].n -
		    1].how : 0;
		if (how == '+' || how == '~')
			return true;
	}
	return false;
}

/* Does it ask only for what something is itself? Not where it is, or what those
 * around it are like */
static bool
plain(const struct test *t)
{
	const struct test *in;
	int i, k;

	for (i = 0; i < t->n; i++)
		for (k = 0; k < t->list[i].n; k++) {
			if (t->list[i].parts[k].how == '+' ||
			    t->list[i].parts[k].how == '~')
				return false;
			for (in = t->list[i].parts[k].tests; in != NULL; in =
			    in->next)
				switch (in->kind) {
				case T_ATTR: case T_NOT: case T_IS:
				case T_HAS: case T_LINK: case T_VISITED:
				case T_HOVER: case T_ACTIVE: case T_FOCUS:
				case T_OPEN: case T_NEVER: case T_ALWAYS:
					if (!plain(in))
						return false;
					break;
				default:
					return false;
				}
		}
	return true;
}

static void
reach_part(struct reach *r, const struct part *p, uint8_t far, bool had, int of)
{
	const struct test *t;
	bool named = p->tag != NULL || p->id != NULL || p->nclasses > 0;
	int i;

	if (p->id != NULL)
		reach_put(r, p->id, far);
	for (i = 0; i < p->nclasses; i++)
		reach_put(r, p->classes[i], far);
	if (had && p->tag != NULL)
		reach_put(r, p->tag, far);
	for (t = p->tests; t != NULL; t = t->next) {
		uint8_t f = far;

		named = named || t->kind == T_ATTR;
		if (t->kind == T_ATTR)
			reach_put(r, t->name, far);
		switch (t->kind) {
		case T_HAS:
			/* Who has it is looked for from there upward. */
			i = ask_add(r, p, of, T_HAS, far);
			r->askers[i].after = has_after(t);
			r->askers[i].always = !plain(t);
			r->askers[i].has = t;
			f = REACH_HAD;
			break;
		case T_NTH: case T_NTH_LAST: case T_NTH_TYPE:
		case T_NTH_LAST_TYPE: case T_ONLY: case T_ONLY_TYPE:
		case T_EMPTY:
			/* Where something is changes with those beside it. */
			r->any = r->any || had;
			if (t->kind != T_EMPTY)
				f = (uint8_t)reach_more(f, REACH_BESIDE);
			break;
		case T_HOST_AROUND: case T_FOCUS_WITHIN: case T_LANG:
		case T_DIR:
			f = (uint8_t)reach_more(f, REACH_INSIDE);
			break;
		default:
			break;
		}
		r->kinds[t->kind] = (uint8_t)reach_more(r->kinds[t->kind], f);
		if (t->kind == T_HOVER || t->kind == T_ACTIVE || t->kind ==
		    T_FOCUS || t->kind == T_FOCUS_WITHIN)
			ask_add(r, p, of, t->kind, f);
		if (t->n > 0)
			reach_list(r, t->list, t->n, f, had || t->kind ==
			    T_HAS, t->kind == T_IS || t->kind == T_NOT ?
			    ask_add(r, p, of, T_IS, 0) : -1);
	}
	r->any = r->any || (had && !named);
}

struct reach *
reach_new(struct sheet *const *sheets, int n)
{
	static uint32_t turns;
	struct reach *r = xcalloc(1, sizeof(*r));
	const struct media *m;
	int i, k;

	r->turn = ++turns;

	for (i = 0; i < n; i++) {
		for (k = 0; k < sheets[i]->nrules; k++)
			reach_list(r, sheets[i]->rules[k].sel,
			    sheets[i]->rules[k].nsel, REACH_ITSELF, false,
			    -1);
		for (k = 0; k < sheets[i]->nmedia; k++) {
			m = sheets[i]->media[k];
			reach_list(r, m->from, m->nfrom, REACH_BESIDE, false,
			    -1);
			reach_list(r, m->to, m->nto, REACH_BESIDE, false, -1);
			r->asks = r->asks || (m->kind == 'c' && find_in(
			    m->query, "style(") != NULL);
		}
	}
	return r;
}

void
reach_free(struct reach *r)
{
	if (r == NULL)
		return;
	free(r->v);
	free(r->askers);
	free(r->had);
	free(r);
}

int
reach_of(const struct reach *r, const char *key)
{
	unsigned h;

	if (r->size == 0)
		return REACH_NOTHING;
	h = (unsigned)(((uintptr_t)key >> 4) * 2654435761u);
	for (h &= (unsigned)(r->size - 1); r->v[h].key != NULL; h = (h + 1) &
	    (unsigned)(r->size - 1))
		if (r->v[h].key == key)
			return r->v[h].far;
	return REACH_NOTHING;
}

/* what: 'e' :empty, 'v' what fields are like and what the
 * attributes of links and fields say; 's' if rules ask what the style of
 * something around is */
int
reach_kind(const struct reach *r, char what)
{
	static const uint8_t fields[] = { T_LINK, T_VISITED, T_CHECKED,
	    T_DISABLED, T_ENABLED, T_OPEN, T_LANG, T_REQUIRED, T_OPTIONAL,
	    T_READ_ONLY, T_READ_WRITE, T_EMPTY_FIELD, T_FULL, T_DIR,
	    T_IN_RANGE, T_OUT_OF_RANGE, T_TARGET };
	int i, far = 0;

	switch (what) {
	case 'e':
		return r->kinds[T_EMPTY];
	case 's':
		return r->asks;
	}
	/* A form is wrong if something in it is. */
	if (r->kinds[T_VALID] != 0 || r->kinds[T_INVALID] != 0)
		return REACH_ALL;
	for (i = 0; i < COUNT(fields); i++)
		far = reach_more(far, r->kinds[fields[i]]);
	return far;
}

/* Can :has() be different now that n came or went? */
bool
reach_had(const struct reach *r, const struct node *top)
{
	const struct node *n;
	int i;

	if (r->kinds[T_HAS] == 0)
		return false;
	if (r->any)
		return true;
	for (n = top; n != NULL; n = node_next(n, top)) {
		if (n->type != NODE_ELEMENT)
			continue;
		if ((reach_of(r, n->name) | (n->id != NULL ? reach_of(r,
		    n->id) : 0)) & REACH_HAD)
			return true;
		for (i = 0; i < n->nclasses; i++)
			if (reach_of(r, n->classes[i]) & REACH_HAD)
				return true;
		for (i = 0; i < n->nattrs; i++)
			if (reach_of(r, n->attrs[i].name) & REACH_HAD)
				return true;
	}
	return false;
}

/* ---- Does it matter? ---- */

static bool
part_names(const struct part *p, const struct node *n)
{
	int i, m;

	if ((p->tag != NULL && p->tag != n->name && (p->tag_is == NULL ||
	    n->space == SPACE_HTML || p->tag_is != n->name)) ||
	    (p->id != NULL && p->id != n->id))
		return false;
	for (i = 0; i < p->nclasses; i++) {
		for (m = 0; m < n->nclasses; m++)
			if (n->classes[m] == p->classes[i])
				break;
		if (m == n->nclasses)
			return false;
	}
	return true;
}

static enum test_kind
kind_of(char what)
{
	return what == 'h' ? T_HOVER : what == 'a' ? T_ACTIVE : what == 'f' ?
	    T_FOCUS : T_FOCUS_WITHIN;
}

/* How far it reaches from n, if that one's names fit */
static int
asked(const struct reach *r, const struct node *n, int i)
{
	int k;

	for (k = i; k >= 0; k = r->askers[k].of)
		if (!part_names(r->askers[k].p, n))
			return REACH_NOTHING;
	return r->askers[i].far;
}

/* Now n is where the mouse is, or not anymore; what: as for css_cares() */
int
reach_state(const struct reach *r, const struct node *n, char what)
{
	enum test_kind kind = kind_of(what);
	int i, far = REACH_NOTHING;

	for (i = 0; i < r->nasks; i++)
		if (r->askers[i].kind == kind && reach_more(far, r->askers[
		    i].far) != far)
			far = reach_more(far, asked(r, n, i));
	return far;
}

static bool
part_cares(const struct part *p, const struct node *n, enum test_kind kind)
{
	const struct test *t;
	int i, k;

	for (t = p->tests; t != NULL; t = t->next) {
		bool mine = t->kind == kind;

		for (i = 0; !mine && i < t->n; i++)
			for (k = 0; !mine && k < t->list[i].n; k++) {
				const struct part *q = &t->list[i].parts[k];

				/* :not(:hover) is about p itself. */
				if (part_cares(q, n, kind))
					mine = k > 0 || t->kind == T_HAS ||
					    q->tag != NULL || q->id != NULL ||
					    q->nclasses > 0;
				if (mine)
					return true;
				if (part_cares(q, n, kind))
					mine = true;
			}
		if (mine)
			break;
	}
	return t != NULL && part_names(p, n);
}

static int
names_bit(const char *key)
{
	return (int)(((uintptr_t)key >> 4) * 11400714819323198485u >> 50);
}

void
names_put(struct names *c, const char *key)
{
	int bit = names_bit(key);

	c->bits[bit / 64] |= (uint64_t)1 << bit % 64;
}

static bool
names_had(const struct names *c, const char *key)
{
	int bit = names_bit(key);

	return c->bits[bit / 64] >> bit % 64 & 1;
}

static bool
can_fit(const struct part *p, const struct names *who)
{
	const struct test *in;
	int i;

	for (in = p->tests; in != NULL; in = in->next)
		if (in->kind == T_ATTR && !names_had(who, in->name))
			return false;
	if ((p->tag != NULL && p->tag_is == NULL && !names_had(who, p->tag)) ||
	    (p->id != NULL && !names_had(who, p->id)))
		return false;
	for (i = 0; i < p->nclasses; i++)
		if (!names_had(who, p->classes[i]))
			return false;
	return true;
}

/* Can some of it be about one with these names? New: these came or went, so
 * they matter only if the one that it looks for is one of them. */
static bool
is_about(const struct test *t, const struct names *who, bool new)
{
	const struct test *in;
	int i, k;

	for (i = 0; i < t->n; i++)
		for (k = 0; k < (new ? 1 : t->list[i].n); k++) {
			const struct part *p = &t->list[i].parts[k];

			for (in = new ? NULL : p->tests; in != NULL; in =
			    in->next)
				if (is_about(in, who, false))
					return true;
			if (can_fit(p, who))
				return true;
		}
	return false;
}

static void
had_add(struct reach *r, struct asker *a, struct node *n)
{
	a->now = true;
	if (n->had == r->turn || n->type != NODE_ELEMENT)
		return;
	n->had = r->turn;
	if (r->nhad == r->had_room) {
		r->had_room = r->had_room * 2 + 64;
		r->had = xrealloc(r->had, sizeof(*r->had) * (size_t)
		    r->had_room);
	}
	r->had[r->nhad++] = n;
}

/* Something is different in n that :has() asks for: mark those whose rules say
 * so, above it and beside those. Who: the names of what's different, before and
 * now; new: it came or went */
bool
reach_up(struct reach *r, struct node *n, const struct names *who, bool new)
{
	struct node *up, *k;
	int i;

	for (i = 0; i < r->nasks; i++) {
		struct asker *a = &r->askers[i];

		if (a->kind != T_HAS || (!a->always && !is_about(a->has, who,
		    new)))
			continue;
		for (up = n; up != NULL && up->type != NODE_ROOT; up =
		    up->parent != NULL ? up->parent : up->host) {
			for (k = a->after ? up->first : NULL; k != NULL; k =
			    k->next)
				had_add(r, a, k);
			had_add(r, a, up);
		}
	}
	return true;
}

/* It may have been asked about something that's a part of another one: then its
 * answer doesn't matter, as the other one's would be noted. */
bool
reach_had_now(struct reach *r, struct doc *d, bool (*visited)(const char *),
    struct told *told)
{
	struct match m = { .visited = visited, .d = d };
	struct node *n;
	const struct answer *a;
	int i, far;

	if (r->nhad == 0)
		return true;
	while (r->nhad > 0) {
		n = r->had[--r->nhad];
		n->had = 0;
		if (told->n == 0)
			continue;
		for (i = 0; i < r->nasks; i++) {
			const struct asker *is = &r->askers[i];

			if (!is->now)
				continue;
			a = told_at(told, n, is->has);
			if (a->n == NULL)
				continue;
			m.host = a->host;
			far = asked(r, n, i) & ~REACH_HAD;
			if (far <= n->marked)
				continue;
			if (!a->odd && a->yes == has_fits(&m, is->has, n))
				continue;
			if (!css_mark(n, far))
				return false;
		}
	}
	for (i = 0; i < r->nasks; i++)
		r->askers[i].now = false;
	return true;
}

bool
css_cares(const struct sheet *s, const struct node *n, char what)
{
	enum test_kind kind = kind_of(what);
	int i, k, m;

	if (!s->tests_seen[kind])
		return false;
	for (i = 0; i < s->nrules; i++)
		for (k = 0; k < s->rules[i].nsel; k++)
			for (m = 0; m < s->rules[i].sel[k].n; m++)
				if (s->rules[i].sel[k].parts[m].tests != NULL &&
				    part_cares(&s->rules[i].sel[k].parts[m], n,
				    kind))
					return true;
	return false;
}
