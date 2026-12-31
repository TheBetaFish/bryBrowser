/* SPDX-License-Identifier: 0BSD */
/* Pictures made of shapes: the part of SVG that logos, icons and badges use.
 * This runs in the network's threads, so nothing here may use intern(). */
#include "css.h"
#include "font.h"
#include "picture.h"
#include "shape.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { PAINT_NONE, PAINT_COLOR, PAINT_CURRENT, PAINT_GRADIENT };
enum { OPS_MOST = 20000, DEEP = 24 };

struct paint {
	int kind;
	uint32_t color;
	char id[64];		/* of the gradient */
};

struct look {
	struct paint fill, stroke;
	uint32_t color;		/* currentColor here, if it's set */
	bool has_color;
	float fill_opacity, stroke_opacity, opacity;
	float width, font_size;
	bool evenodd, round_cap, square_cap, round_join, bold, mono, hidden;
	char anchor;		/* s, m or e */
	float dash[8], dash_at;
	int ndash;
	float m[6];
};

/* A masked part: OP_MASK, the mask itself, OP_MASKED, the part, OP_END */
enum op_kind { OP_DRAW, OP_MASK, OP_CLIP, OP_MASKED, OP_END };

struct op {
	enum op_kind kind;
	bool by_alpha;		/* mask-type */
	struct shape shape;
	struct look look;
	char *text;		/* instead of a shape */
	float x, y, length;
	float path_length;	/* what dashes are measured with */
};

struct stop {
	float at;
	uint32_t color;
	bool current;
};

struct blend {
	char id[64], from[64];		/* from: the one with the colors */
	bool radial, page;		/* page: in the units of the shape */
	float v[5];			/* x1 y1 x2 y2, or cx cy r */
	float m[6];
	struct stop stop[16];
	int n;
};

struct svg {
	float x, y, w, h;		/* the viewBox */
	bool stretch;
	float zoom;			/* it has none: only the page's zoom */
	struct op *op;
	int nops, room;
	struct blend *blend;
	int nblends;
};

struct bit {
	const char *name, *value;
	size_t name_n, value_n;
};

struct mark {
	const char *name;
	size_t name_n;
	struct bit attr[48];
	int n;
	bool end, alone;
};

struct reader {
	struct svg *s;
	const char *all, *end;
	const char *css;		/* what's in <style> */
	size_t css_n;
	struct picture *pic;
	const char *other;		/* another file, for <use> */
	struct span extra;		/* what style sheets say of it */
	int uses;
	bool begun;
};

static void
times(const float *a, const float *b, float *out)
{
	float r[6] = {
		a[0] * b[0] + a[2] * b[1], a[1] * b[0] + a[3] * b[1],
		a[0] * b[2] + a[2] * b[3], a[1] * b[2] + a[3] * b[3],
		a[0] * b[4] + a[2] * b[5] + a[4],
		a[1] * b[4] + a[3] * b[5] + a[5],
	};

	memcpy(out, r, sizeof(r));
}

/* ---- Reading ---- */

/* The next tag. What was before it is in text. */
static bool
tag_next(const char **p, const char *end, struct mark *t, struct span *text)
{
	const char *s = *p, *from = s;

	memset(t, 0, sizeof(*t));
	for (;;) {
		while (s < end && *s != '<')
			s++;
		if (s >= end)
			return false;
		text->s = from;
		text->n = (size_t)(s - from);
		if (end - s >= 4 && memcmp(s, "<!--", 4) == 0) {
			s += 4;
			while (s + 2 < end && memcmp(s, "-->", 3) != 0)
				s++;
			from = s = s + 3 < end ? s + 3 : end;
		} else if (end - s >= 9 && memcmp(s, "<![CDATA[", 9) == 0) {
			s += 9;
		} else if (s + 1 < end && (s[1] == '!' || s[1] == '?')) {
			int deep = 0;

			for (; s < end; s++)
				if (*s == '[')
					deep++;
				else if (*s == ']')
					deep--;
				else if (*s == '>' && deep <= 0)
					break;
			from = s = s < end ? s + 1 : end;
		} else
			break;
	}
	s++;
	if (s < end && *s == '/') {
		t->end = true;
		s++;
	}
	t->name = s;
	while (s < end && !is_space(*s) && *s != '>' && *s != '/')
		s++;
	t->name_n = (size_t)(s - t->name);
	if (t->name_n > 4 && memcmp(t->name, "svg:", 4) == 0) {
		t->name += 4;
		t->name_n -= 4;
	}
	while (s < end && *s != '>') {
		struct bit a = { 0 };

		if (is_space(*s) || *s == '/') {
			t->alone = *s == '/';
			s++;
			continue;
		}
		t->alone = false;
		a.name = s;
		while (s < end && !is_space(*s) && *s != '=' && *s != '>' &&
		    *s != '/')
			s++;
		a.name_n = (size_t)(s - a.name);
		if (a.name_n == 0) {
			s++;
			continue;
		}
		while (s < end && is_space(*s))
			s++;
		if (s < end && *s == '=') {
			s++;
			while (s < end && is_space(*s))
				s++;
			if (s < end && (*s == '"' || *s == '\'')) {
				char q = *s++;

				a.value = s;
				while (s < end && *s != q)
					s++;
				a.value_n = (size_t)(s - a.value);
				if (s < end)
					s++;
			} else {
				a.value = s;
				while (s < end && !is_space(*s) && *s != '>')
					s++;
				a.value_n = (size_t)(s - a.value);
			}
		}
		if (a.value != NULL && t->n < COUNT(t->attr))
			t->attr[t->n++] = a;
	}
	*p = s < end ? s + 1 : end;
	return true;
}

static struct span
get(const struct mark *t, const char *name)
{
	int i;

	for (i = 0; i < t->n; i++)
		if (same_n(t->attr[i].name, t->attr[i].name_n, name))
			return (struct span){ t->attr[i].value,
			    t->attr[i].value_n };
	return (struct span){ "", 0 };
}

static bool
is(const struct mark *t, const char *name)
{
	return same_n(t->name, t->name_n, name);
}

/* Up to n numbers. Returns how many there were. */
static int
numbers(struct span s, float *v, int n)
{
	const char *p = s.s, *end = s.s + s.n;
	int i = 0;

	while (i < n && p < end) {
		char text[32], *stop;
		size_t k;

		while (p < end && !is_digit(*p) && *p != '-' && *p != '.' &&
		    *p != '+')
			p++;
		k = (size_t)(end - p) < 31 ? (size_t)(end - p) : 31;
		if (k == 0)
			break;
		memcpy(text, p, k);
		text[k] = '\0';
		v[i] = strtof(text, &stop);
		if (stop == text) {
			p++;
			continue;
		}
		if (!isfinite(v[i]))
			v[i] = 0;
		i++;
		p += stop - text;
	}
	return i;
}

/* A length; a share is of "of" */
static float
size(const struct mark *t, const char *name, float of, float other)
{
	struct span s = get(t, name);
	float v;

	if (numbers(s, &v, 1) == 0)
		return other;
	if (s.s[s.n - 1] == '%')
		return v * of / 100;
	if (s.n > 2 && same_n(s.s + s.n - 2, 2, "em"))
		return v * 16;
	if (s.n > 2 && same_n(s.s + s.n - 2, 2, "pt"))
		return v * 4 / 3;
	if (s.n > 2 && same_n(s.s + s.n - 2, 2, "mm"))
		return v * 96 / 25.4f;
	if (s.n > 2 && same_n(s.s + s.n - 2, 2, "cm"))
		return v * 96 / 2.54f;
	return v;
}

static void
turn(struct span s, float *m)
{
	const char *p = s.s, *end = s.s + s.n;

	while (p < end) {
		const char *name, *open, *close;
		float v[6] = { 0 }, k[6] = { 1, 0, 0, 1, 0, 0 };
		int n;

		while (p < end && !is_alpha(*p))
			p++;
		name = p;
		while (p < end && *p != '(')
			p++;
		open = p;
		while (p < end && *p != ')')
			p++;
		if (p >= end)
			return;
		close = p++;
		n = numbers((struct span){ open + 1, (size_t)(close - open -
		    1) }, v, 6);
		if (starts(name, "matrix") && n == 6)
			memcpy(k, v, sizeof(k));
		else if (starts(name, "translate")) {
			k[4] = v[0];
			k[5] = v[1];
		} else if (starts(name, "scale")) {
			k[0] = v[0];
			k[3] = n > 1 ? v[1] : v[0];
		} else if (starts(name, "rotate")) {
			float a = v[0] * (float)M_PI / 180;

			k[0] = k[3] = cosf(a);
			k[1] = sinf(a);
			k[2] = -k[1];
			k[4] = v[1] - k[0] * v[1] - k[2] * v[2];
			k[5] = v[2] - k[1] * v[1] - k[3] * v[2];
		} else if (starts(name, "skewX"))
			k[2] = tanf(v[0] * (float)M_PI / 180);
		else if (starts(name, "skewY"))
			k[1] = tanf(v[0] * (float)M_PI / 180);
		times(m, k, m);
	}
}

static struct span
trim(struct span s)
{
	while (s.n > 0 && is_space(*s.s))
		s.s++, s.n--;
	while (s.n > 0 && is_space(s.s[s.n - 1]))
		s.n--;
	return s;
}

/* url(#name) or #name */
static bool
name_of(struct span s, char *out, size_t room)
{
	const char *p = memchr(s.s, '#', s.n);
	size_t n = 0;

	if (p == NULL)
		return false;
	for (p++; p < s.s + s.n && *p != ')' && *p != '"' && *p != '\'' && n <
	    room - 1; p++)
		out[n++] = *p;
	out[n] = '\0';
	return n > 0;
}

static void
paint_read(struct span s, struct paint *p)
{
	uint32_t c;

	if (same_n(s.s, s.n, "none"))
		p->kind = PAINT_NONE;
	else if (same_n(s.s, s.n, "currentColor") ||
	    same_n(s.s, s.n, "context-fill"))
		p->kind = PAINT_CURRENT;
	else if (s.n > 4 && starts(s.s, "url(") && name_of(s, p->id,
	    sizeof(p->id)))
		p->kind = PAINT_GRADIENT;
	else if (css_color_plain(s, &c)) {
		p->kind = PAINT_COLOR;
		p->color = c;
	}
}

static void
say(struct look *l, struct span name, struct span v)
{
	float n = 0;
	bool has;

	v = trim(v);
	if (v.n > 10 && same_n(v.s + v.n - 10, 10, "!important"))
		v = trim((struct span){ v.s, v.n - 10 });
	if (v.n == 0 || same_n(v.s, v.n, "inherit"))
		return;
	has = numbers(v, &n, 1) == 1;
#define IS(x) same_n(name.s, name.n, x)
	if (IS("fill"))
		paint_read(v, &l->fill);
	else if (IS("stroke"))
		paint_read(v, &l->stroke);
	else if (IS("color") && !same_n(v.s, v.n, "currentColor"))
		l->has_color = css_color_plain(v, &l->color) || l->has_color;
	else if (IS("fill-rule"))
		l->evenodd = same_n(v.s, v.n, "evenodd");
	else if (IS("stroke-linecap")) {
		l->round_cap = same_n(v.s, v.n, "round");
		l->square_cap = same_n(v.s, v.n, "square");
	} else if (IS("stroke-linejoin"))
		l->round_join = same_n(v.s, v.n, "round");
	else if (IS("display"))
		l->hidden = l->hidden || same_n(v.s, v.n, "none");
	else if (IS("visibility"))
		l->hidden = same_n(v.s, v.n, "hidden");
	else if (IS("text-anchor"))
		l->anchor = v.s[0];
	else if (IS("stroke-dasharray")) {
		l->ndash = v.n > 0 && *v.s != 'n' ? numbers(v, l->dash,
		    COUNT(l->dash)) : 0;
		n = 0;
		for (int i = 0; i < l->ndash; i++)
			n = l->dash[i] < 0 ? -1e9f : n + l->dash[i];
		if (!(n > 0))
			l->ndash = 0;
	} else if (IS("stroke-dashoffset"))
		l->dash_at = n;
	else if (IS("font-weight"))
		l->bold = same_n(v.s, v.n, "bold") || n >= 600;
	else if (IS("font-family"))
		l->mono = find_in(v.s, "mono") != NULL && find_in(v.s, "mono") <
		    v.s + v.n;
	else if (!has)
		return;
	else if (IS("fill-opacity"))
		l->fill_opacity = v.s[v.n - 1] == '%' ? n / 100 : n;
	else if (IS("stroke-opacity"))
		l->stroke_opacity = v.s[v.n - 1] == '%' ? n / 100 : n;
	else if (IS("opacity"))
		l->opacity *= fminf(fmaxf(v.s[v.n - 1] == '%' ? n / 100 : n,
		    0), 1);
	else if (IS("stroke-width"))
		l->width = fmaxf(n, 0);
	else if (IS("font-size"))
		l->font_size = fmaxf(n, 0);
#undef IS
}

static void
say_all(struct look *l, struct span s)
{
	const char *p = s.s, *end = s.s + s.n;

	while (p < end) {
		const char *from = p, *colon = NULL;

		while (p < end && *p != ';') {
			if (*p == ':' && colon == NULL)
				colon = p;
			p++;
		}
		if (colon != NULL)
			say(l, trim((struct span){ from, (size_t)(colon -
			    from) }), (struct span){ colon + 1, (size_t)(p -
			    colon - 1) });
		p++;
	}
}

/* The number after such a name, or 0 */
static float
said_number(struct span s, const char *name)
{
	size_t n = strlen(name), i;

	for (i = 0; i + n < s.n; i++)
		if ((i == 0 || s.s[i - 1] == ';') && memcmp(s.s + i, name, n) ==
		    0)
			return (float)atof(s.s + i + n);
	return 0;
}

/* Rules like ".a,.b{fill:red}", for one class or name */
static void
say_rules(const struct reader *r, struct look *l, struct span want, char mark)
{
	const char *p = r->css, *end = p + r->css_n;

	while (p < end) {
		const char *head = p, *open, *close, *q;

		while (p < end && *p != '{')
			p++;
		open = p;
		while (p < end && *p != '}')
			p++;
		close = p;
		if (p >= end)
			return;
		p++;
		for (q = head; q < open; q++) {
			const char *from;
			bool hit;

			while (q < open && (is_space(*q) || *q == ','))
				q++;
			from = q;
			while (q < open && *q != ',' && !is_space(*q))
				q++;
			hit = mark == 0 ? (size_t)(q - from) == want.n &&
			    memcmp(from, want.s, want.n) == 0 : (size_t)(q -
			    from) == want.n + 1 && *from == mark &&
			    memcmp(from + 1, want.s, want.n) == 0;
			if (hit) {
				say_all(l, (struct span){ open + 1,
				    (size_t)(close - open - 1) });
				break;
			}
		}
	}
}

static void
look_read(const struct reader *r, const struct mark *t, struct look *l)
{
	struct span all, one, more = get(t, "-look");
	float before = l->opacity;
	int i;

	for (i = 0; i < t->n; i++)
		say(l, (struct span){ t->attr[i].name, t->attr[i].name_n },
		    (struct span){ t->attr[i].value, t->attr[i].value_n });
	if (r->css != NULL) {
		say_rules(r, l, (struct span){ t->name, t->name_n }, 0);
		all = get(t, "class");
		while (span_next(&all, &one, ' '))
			say_rules(r, l, one, '.');
		one = get(t, "id");
		if (one.n > 0)
			say_rules(r, l, one, '#');
	}
	say_all(l, get(t, "style"));
	/* What the page says of it goes before all that. */
	if (more.n > 9 && starts(more.s, "-opacity:")) {
		l->opacity = before * strtof(more.s + 9, NULL);
		one.s = memchr(more.s, ';', more.n);
		more.n -= (size_t)(one.s + 1 - more.s);
		more.s = one.s + 1;
	}
	if (more.n > 6 && starts(more.s, "-turn:")) {
		one.s = memchr(more.s, ';', more.n);
		turn((struct span){ more.s + 6, (size_t)(one.s - more.s) - 6 },
		    l->m);
	} else
		turn(get(t, "transform"), l->m);
	say_all(l, more);
}

static struct op *
op_add(struct svg *s, const struct look *l)
{
	struct op *o;

	if (s->nops == s->room) {
		s->room = s->room > 0 ? s->room * 2 : 16;
		s->op = xrealloc(s->op, sizeof(*s->op) * (size_t)s->room);
	}
	o = &s->op[s->nops++];
	memset(o, 0, sizeof(*o));
	o->look = *l;
	return o;
}

static bool
shape_read(struct svg *s, const struct mark *t, struct shape *p)
{
	float w = s->w, h = s->h, x, y, rx, ry, v[2];

	if (is(t, "path")) {
		struct span d = get(t, "d");

		shape_path(p, d.s, d.n);
	} else if (is(t, "rect")) {
		x = size(t, "x", w, 0);
		y = size(t, "y", h, 0);
		w = size(t, "width", w, 0);
		h = size(t, "height", h, 0);
		rx = size(t, "rx", w, -1);
		ry = size(t, "ry", h, rx);
		if (rx < 0)
			rx = fmaxf(ry, 0);
		rx = fminf(rx, w / 2);
		ry = fminf(fmaxf(ry, 0), h / 2);
		if (w <= 0 || h <= 0)
			return true;
		shape_move(p, x + rx, y);
		shape_line(p, x + w - rx, y);
		if (rx > 0)
			shape_arc(p, rx, ry, 0, false, true, x + w, y + ry);
		shape_line(p, x + w, y + h - ry);
		if (rx > 0)
			shape_arc(p, rx, ry, 0, false, true, x + w - rx, y +
			    h);
		shape_line(p, x + rx, y + h);
		if (rx > 0)
			shape_arc(p, rx, ry, 0, false, true, x, y + h - ry);
		shape_line(p, x, y + ry);
		if (rx > 0)
			shape_arc(p, rx, ry, 0, false, true, x + rx, y);
		shape_close(p);
	} else if (is(t, "circle") || is(t, "ellipse")) {
		x = size(t, "cx", w, 0);
		y = size(t, "cy", h, 0);
		rx = size(t, is(t, "circle") ? "r" : "rx", w, 0);
		ry = is(t, "circle") ? rx : size(t, "ry", h, rx);
		if (rx <= 0 || ry <= 0)
			return true;
		shape_move(p, x + rx, y);
		shape_arc(p, rx, ry, 0, false, true, x, y + ry);
		shape_arc(p, rx, ry, 0, false, true, x - rx, y);
		shape_arc(p, rx, ry, 0, false, true, x, y - ry);
		shape_arc(p, rx, ry, 0, false, true, x + rx, y);
		shape_close(p);
	} else if (is(t, "line")) {
		shape_move(p, size(t, "x1", w, 0), size(t, "y1", h, 0));
		shape_line(p, size(t, "x2", w, 0), size(t, "y2", h, 0));
	} else if (is(t, "polygon") || is(t, "polyline")) {
		struct span d = get(t, "points");
		const char *q = d.s, *end = d.s + d.n;
		bool first = true;

		while (q < end) {
			int k = 0;

			while (k < 2 && q < end) {
				const char *from;

				while (q < end && (is_space(*q) || *q == ','))
					q++;
				from = q;
				if (q < end && (*q == '-' || *q == '+'))
					q++;
				while (q < end && !is_space(*q) && *q != ',' &&
				    (*q != '-' || lower(q[-1]) == 'e'))
					q++;
				if (q == from || numbers((struct span){ from,
				    (size_t)(q - from) }, &v[k], 1) != 1)
					break;
				k++;
			}
			if (k < 2)
				break;
			if (first)
				shape_move(p, v[0], v[1]);
			else
				shape_line(p, v[0], v[1]);
			first = false;
		}
		if (is(t, "polygon"))
			shape_close(p);
	} else
		return false;
	return true;
}

static void
blend_read(struct reader *r, const struct mark *t, bool radial)
{
	struct svg *s = r->s;
	struct blend *b;
	struct span id = get(t, "id"), from;
	float one;

	if (id.n == 0 || s->nblends >= 1000)
		return;
	s->blend = xrealloc(s->blend, sizeof(*b) * (size_t)(s->nblends + 1));
	b = &s->blend[s->nblends++];
	memset(b, 0, sizeof(*b));
	memcpy(b->id, id.s, id.n < 63 ? id.n : 63);
	from = get(t, "href");
	if (from.n == 0)
		from = get(t, "xlink:href");
	name_of(from, b->from, sizeof(b->from));
	b->radial = radial;
	b->page = same_n(get(t, "gradientUnits").s, get(t, "gradientUnits").n,
	    "userSpaceOnUse");
	b->m[0] = b->m[3] = 1;
	turn(get(t, "gradientTransform"), b->m);
	one = b->page ? s->w : 1;
	if (radial) {
		b->v[0] = size(t, "cx", one, one / 2);
		b->v[1] = size(t, "cy", b->page ? s->h : 1, b->page ? s->h /
		    2 : 0.5f);
		b->v[2] = size(t, "r", one, one / 2);
	} else {
		b->v[0] = size(t, "x1", one, 0);
		b->v[1] = size(t, "y1", b->page ? s->h : 1, 0);
		b->v[2] = size(t, "x2", one, one);
		b->v[3] = size(t, "y2", b->page ? s->h : 1, 0);
	}
}

static void
stop_read(struct reader *r, const struct mark *t, struct blend *b)
{
	struct look l = { .fill = { PAINT_COLOR, 0xff000000, "" },
	    .fill_opacity = 1, .opacity = 1, .m = { 1, 0, 0, 1, 0, 0 } };
	struct span o = get(t, "offset"), v, name;
	const char *p, *end;
	float at = 0;
	int i;

	if (b->n == COUNT(b->stop))
		return;
	if (numbers(o, &at, 1) == 1 && o.s[o.n - 1] == '%')
		at /= 100;
	for (i = 0; i < 2; i++) {
		name = i == 0 ? get(t, "stop-color") : get(t, "stop-opacity");
		if (name.n > 0)
			say(&l, i == 0 ? (struct span){ "fill", 4 } :
			    (struct span){ "fill-opacity", 12 }, name);
	}
	v = get(t, "style");
	for (p = v.s, end = v.s + v.n; p < end; p++) {
		if (starts(p, "stop-color:") || starts(p, "stop-opacity:")) {
			bool color = lower(p[5]) == 'c';
			const char *from;

			while (*p != ':')
				p++;
			from = ++p;
			while (p < end && *p != ';')
				p++;
			say(&l, color ? (struct span){ "fill", 4 } :
			    (struct span){ "fill-opacity", 12 },
			    (struct span){ from, (size_t)(p - from) });
		}
	}
	(void)r;
	b->stop[b->n].at = fminf(fmaxf(at, 0), 1);
	b->stop[b->n].current = l.fill.kind == PAINT_CURRENT;
	b->stop[b->n++].color = (l.fill.color & 0xffffff) | (uint32_t)(
	    (float)(l.fill.color >> 24) * fminf(fmaxf(l.fill_opacity, 0), 1)) <<
	    24;
}

static bool
no_show(const struct mark *t)
{
	return is(t, "defs") || is(t, "symbol") || is(t, "clipPath") ||
	    is(t, "mask") || is(t, "pattern") || is(t, "marker") ||
	    is(t, "filter") || is(t, "title") || is(t, "desc") ||
	    is(t, "metadata") || is(t, "foreignObject") || is(t, "script");
}

/* How far: to the end, one element, or what's in the one around it */
enum far { READ_ALL, READ_ONE, READ_INSIDE };
static void read_some(struct reader *r, const char *p, const char *end,
    const struct look *look, enum far far, int deep);

/* If the element is masked or clipped, begin that. */
static bool
mask_begin(struct reader *r, const struct mark *t, const struct look *l,
    int deep)
{
	struct look plain = { .fill = { PAINT_COLOR, 0xff000000, "" },
	    .fill_opacity = 1, .stroke_opacity = 1, .opacity = 1, .width = 1,
	    .font_size = 16, .anchor = 's' };
	bool clip = false;
	struct span v = get(t, "mask"), text;
	const char *p;
	struct mark *k;
	char id[64];

	if (v.n == 0) {
		v = get(t, "clip-path");
		clip = true;
	}
	if (v.n < 5 || !starts(v.s, "url(") || !name_of(v, id, sizeof(id)) ||
	    deep > 4 || r->uses++ > 500)
		return false;
	memcpy(plain.m, l->m, sizeof(plain.m));
	k = xmalloc(sizeof(*k));
	for (p = r->all; tag_next(&p, r->end, k, &text);) {
		struct span name = get(k, "id"), type;
		struct op *o;
		bool alpha;

		if (k->end || name.n != strlen(id) || memcmp(name.s, id,
		    name.n) != 0 || (!is(k, "mask") && !is(k, "clipPath")))
			continue;
		type = get(k, is(k, "mask") ? "maskContentUnits" :
		    "clipPathUnits");
		if (same_n(type.s, type.n, "objectBoundingBox"))
			break;		/* not done */
		type = get(k, "style");
		alpha = clip || (type.n > 14 && find_in(type.s,
		    "mask-type:alpha") == type.s) || same_n(get(k,
		    "mask-type").s, get(k, "mask-type").n, "alpha");
		o = op_add(r->s, &plain);
		o->kind = clip ? OP_CLIP : OP_MASK;
		o->by_alpha = alpha;
		if (!k->alone) {
			look_read(r, k, &plain);
			/* Its children, up to its own end */
			read_some(r, p, r->end, &plain, READ_INSIDE,
			    deep + 1);
		}
		op_add(r->s, &plain)->kind = OP_MASKED;
		free(k);
		return true;
	}
	free(k);
	return false;
}

static void
use_find(struct reader *r, const struct mark *t, struct look *l, int deep)
{
	struct span link = get(t, "href");
	char id[64];
	const char *p, *was;
	struct mark k;
	struct span text;
	float move[6] = { 1, 0, 0, 1, 0, 0 };

	if (link.n == 0)
		link = get(t, "xlink:href");
	if (!name_of(link, id, sizeof(id)) || deep > 6 || r->uses++ > 500)
		return;
	move[4] = size(t, "x", r->s->w, 0);
	move[5] = size(t, "y", r->s->h, 0);
	times(l->m, move, l->m);
	if (*link.s != '#') {
		if (r->other == NULL)
			return;
		r->all = r->other;
		r->end = r->all + strlen(r->all);
	}
	for (p = was = r->all; tag_next(&p, r->end, &k, &text); was = p) {
		struct span name = get(&k, "id");

		if (k.end || name.n != strlen(id) || memcmp(name.s, id,
		    name.n) != 0)
			continue;
		if (is(&k, "symbol")) {
			float v[4], m[6] = { 1, 0, 0, 1, 0, 0 };

			if (numbers(get(&k, "viewBox"), v, 4) == 4 && v[2] >
			    0 && v[3] > 0) {
				float w = size(t, "width", r->s->w, r->s->w),
				    h = size(t, "height", r->s->h, r->s->h);
				float by = fminf(w / v[2], h / v[3]);

				m[0] = m[3] = by;
				m[4] = (w - v[2] * by) / 2 - v[0] * by;
				m[5] = (h - v[3] * by) / 2 - v[1] * by;
				times(l->m, m, l->m);
			}
			look_read(r, &k, l);
			if (!k.alone)
				read_some(r, p, r->end, l, READ_INSIDE, deep +
				    1);
		} else {
			while (*was != '<' && was < r->end)
				was++;
			read_some(r, was, r->end, l, READ_ONE, deep + 1);
		}
		return;
	}
}

static void
use_read(struct reader *r, const struct mark *t, struct look *l, int deep)
{
	const char *all = r->all, *end = r->end;

	use_find(r, t, l, deep);
	r->all = all;
	r->end = end;
}

static void
read_some(struct reader *r, const char *p, const char *end,
    const struct look *look, enum far far, int deep)
{
	struct look stack[DEEP], *l;
	bool hidden[DEEP] = { false }, masked[DEEP] = { false };
	struct svg *s = r->s;
	struct mark *t = xmalloc(sizeof(*t));
	struct span text;
	struct blend *blend = NULL;
	int at = 0, skip = 0, first = -1;

	stack[0] = *look;
	while (s->nops < OPS_MOST && tag_next(&p, end, t, &text)) {
		if (t->end) {
			if (skip > 0) {
				skip--;
				continue;
			}
			if (at > 0) {
				if (masked[at])
					op_add(s, &stack[at])->kind = OP_END;
				masked[at] = false;
				at--;
			} else if (far != READ_ALL)
				break;
			if (far == READ_ONE && at == first)
				break;
			continue;
		}
		if (skip > 0) {
			skip += !t->alone;
			continue;
		}
		if (is(t, "linearGradient") || is(t, "radialGradient")) {
			if (deep == 0) {
				int n = s->nblends;

				blend_read(r, t, is(t, "radialGradient"));
				blend = s->nblends > n ? &s->blend[n] : NULL;
			}
			if (!t->alone && at < DEEP - 1) {
				stack[at + 1] = stack[at];
				hidden[at + 1] = hidden[at];
				masked[at + 1] = false;
				at++;
			} else if (!t->alone)
				skip = 1;
			continue;
		}
		if (is(t, "stop")) {
			if (blend != NULL && deep == 0)
				stop_read(r, t, blend);
			skip = !t->alone;
			continue;
		}
		if (is(t, "style")) {
			const char *q = p;

			if (r->css == NULL && !t->alone) {
				while (q < end && !starts(q, "</style"))
					q++;
				r->css = p;
				r->css_n = (size_t)(q - p);
				p = q;
			}
			if (!t->alone)
				skip = 1;
			continue;
		}
		if (at == DEEP - 1) {
			skip = !t->alone;
			continue;
		}
		l = &stack[at + 1];
		*l = stack[at];
		hidden[at + 1] = hidden[at] || no_show(t);
		look_read(r, t, l);
		masked[at + 1] = r->begun && !hidden[at + 1] && !l->hidden &&
		    mask_begin(r, t, l, deep);
		if (is(t, "svg") && !r->begun) {
			if (r->extra.n > 0)
				say_all(l, r->extra);
			static const char *const rooms[] = { "-zoom:", "-wide:",
			    "-high:" };
			float v[4], room[3];
			int i;
			struct span box = get(t, "viewBox"), keep_ratio =
			    get(t, "preserveAspectRatio"), w = get(t, "width"),
			    h = get(t, "height");

			r->begun = true;
			for (i = 0; i < COUNT(room); i++)
				room[i] = said_number(r->extra, rooms[i]);
			s->w = w.n > 0 && w.s[w.n - 1] != '%' ? size(t,
			    "width", 0, 0) : 0;
			s->h = h.n > 0 && h.s[h.n - 1] != '%' ? size(t,
			    "height", 0, 0) : 0;
			r->pic->no_size = s->w <= 0 && s->h <= 0;
			if (numbers(box, v, 4) == 4 && v[2] > 0 && v[3] > 0) {
				if (s->w <= 0 && s->h > 0)
					s->w = s->h * v[2] / v[3];
				else if (s->h <= 0 && s->w > 0)
					s->h = s->w * v[3] / v[2];
				else if (s->w <= 0) {
					s->w = v[2];
					s->h = v[3];
				}
				r->pic->w = (int)ceilf(fminf(s->w, 30000));
				r->pic->h = (int)ceilf(fminf(s->h, 30000));
				s->x = v[0];
				s->y = v[1];
				s->w = v[2];
				s->h = v[3];
			} else {
				if (s->w <= 0)
					s->w = 300;
				if (s->h <= 0)
					s->h = 150;
				r->pic->w = (int)ceilf(fminf(s->w, 30000));
				r->pic->h = (int)ceilf(fminf(s->h, 30000));
				/* On a page it isn't made to fit. */
				s->zoom = room[0];
				if (s->zoom > 0 && room[1] > 0)
					s->w = room[1];
				if (s->zoom > 0 && room[2] > 0)
					s->h = room[2];
			}
			s->stretch = same_n(keep_ratio.s, keep_ratio.n,
			    "none");
			l->m[0] = l->m[3] = 1;
			l->m[1] = l->m[2] = l->m[4] = l->m[5] = 0;
		} else if (!hidden[at + 1] && !l->hidden) {
			struct shape shape = { 0 };

			if (is(t, "use"))
				use_read(r, t, l, deep);
			else if (is(t, "text") || is(t, "tspan")) {
				/* Up to the next tag */
				const char *q = p, *e;
				struct op *o;
				struct buf b = { 0 };

				while (q < end && *q != '<')
					q++;
				buf_add(&b, "", 0);
				for (e = p; e < q; e++)
					if (*e == '&') {
						static const char *const n[] = {
						    "&amp;", "&", "&lt;", "<",
						    "&gt;", ">", "&quot;",
						    "\"", "&apos;", "'" };
						int i;

						for (i = 0; i < 10; i += 2)
							if (starts(e, n[i]))
								break;
						if (i < 10) {
							buf_str(&b, n[i + 1]);
							e += strlen(n[i]) - 1;
						} else
							buf_char(&b, '&');
					} else if (is_space(*e)) {
						if (b.n > 0 && b.p[b.n - 1] !=
						    ' ')
							buf_char(&b, ' ');
					} else
						buf_char(&b, *e);
				if (b.n > 0 && utf8_valid(b.p, b.n)) {
					o = op_add(s, l);
					o->text = b.p;
					o->x = size(t, "x", s->w, 0);
					o->y = size(t, "y", s->h, 0);
					o->length = size(t, "textLength",
					    s->w, 0);
				} else
					buf_free(&b);
			} else if (shape_read(s, t, &shape)) {
				if (shape.n > 0) {
					struct op *o = op_add(s, l);

					o->shape = shape;
					o->path_length = size(t, "pathLength",
					    0, 0);
				} else
					shape_free(&shape);
			}
		}
		if (t->alone && masked[at + 1])
			op_add(s, l)->kind = OP_END;
		if (!t->alone) {
			at++;
			if (first < 0 && far == READ_ONE)
				first = at - 1;
		} else if (far == READ_ONE && at == 0 && first < 0 && deep >
		    0 && !is(t, "svg"))
			break;
	}
	for (; at > 0; at--)
		if (masked[at])
			op_add(s, &stack[at])->kind = OP_END;
	free(t);
}

struct picture *
svg_read(const char *data, size_t n, const char *extra, const char *other)
{
	struct picture *p;
	char *all;
	struct look l = { .fill = { PAINT_COLOR, 0xff000000, "" },
	    .fill_opacity = 1, .stroke_opacity = 1, .opacity = 1, .width = 1,
	    .font_size = 16, .anchor = 's', .m = { 1, 0, 0, 1, 0, 0 } };
	struct reader r = { 0 };

	p = xcalloc(1, sizeof(*p));
	p->frames = 1;
	p->svg = xcalloc(1, sizeof(*p->svg));
	r.s = p->svg;
	r.pic = p;
	r.other = other;
	if (extra != NULL)
		r.extra = (struct span){ extra, strlen(extra) };
	/* It has to end with a zero. */
	r.all = all = xstrndup(data, n);
	r.end = r.all + strlen(r.all);
	read_some(&r, r.all, r.end, &l, READ_ALL, 0);
	free(all);
	if (!r.begun || p->w <= 0 || p->h <= 0) {
		picture_free(p);
		return NULL;
	}
	return p;
}

bool
svg_measure(const char *data, size_t n, float at, float out[7])
{
	struct picture *p = svg_read(data, n, NULL, NULL);
	float r[4] = { 1e9f, 1e9f, -1e9f, -1e9f }, all = 0;
	int i, k;

	memset(out, 0, sizeof(*out) * 7);
	for (i = 0; p != NULL && i < p->svg->nops; i++) {
		const struct op *o = &p->svg->op[i];
		const struct look *l = &o->look;

		if (o->kind != OP_DRAW)
			continue;
		if (o->text != NULL) {
			struct style st = { .font_size = l->font_size,
			    .bold = l->bold, .mono = l->mono };
			float w = font_width(o->text, (int)strlen(o->text),
			    &st), x = o->x - (l->anchor == 'm' ? w / 2 :
			    l->anchor == 'e' ? w : 0), y = o->y - l->font_size *
			    0.9f;

			for (k = 0; k < 4; k++) {
				float a = x + (k & 1 ? w : 0), b = y + (k & 2 ?
				    l->font_size * 1.2f : 0), c = l->m[0] * a +
				    l->m[2] * b + l->m[4], d = l->m[1] * a +
				    l->m[3] * b + l->m[5];

				r[0] = fminf(r[0], c);
				r[1] = fminf(r[1], d);
				r[2] = fmaxf(r[2], c);
				r[3] = fmaxf(r[3], d);
			}
			all += w;
			continue;
		}
		shape_turn(&p->svg->op[i].shape, l->m);
		for (k = 0; k < o->shape.n; k++) {
			const struct corner *c = &o->shape.p[k];
			float len = k == 0 || c->up ? 0 : hypotf(c->x - c[-1].x,
			    c->y - c[-1].y);

			r[0] = fminf(r[0], c->x);
			r[1] = fminf(r[1], c->y);
			r[2] = fmaxf(r[2], c->x);
			r[3] = fmaxf(r[3], c->y);
			if (all <= at) {
				float t = len > 0 ? fminf(fmaxf((at - all) /
				    len, 0), 1) : 1;

				out[5] = c->x - (len > 0 ? (c->x - c[-1].x) *
				    (1 - t) : 0);
				out[6] = c->y - (len > 0 ? (c->y - c[-1].y) *
				    (1 - t) : 0);
			}
			all += len;
		}
	}
	picture_free(p);
	if (r[2] < r[0])
		return false;
	out[0] = r[0];
	out[1] = r[1];
	out[2] = r[2] - r[0];
	out[3] = r[3] - r[1];
	out[4] = all;
	return true;
}

void
svg_free(struct svg *s)
{
	int i;

	if (s == NULL)
		return;
	for (i = 0; i < s->nops; i++) {
		shape_free(&s->op[i].shape);
		free(s->op[i].text);
	}
	free(s->op);
	free(s->blend);
	free(s);
}

/* ---- Drawing ---- */

static const struct blend *
blend_find(const struct svg *s, const char *id)
{
	int i;

	for (i = 0; i < s->nblends; i++)
		if (strcmp(s->blend[i].id, id) == 0)
			return &s->blend[i];
	return NULL;
}

/* The gradient's colors, and where they are on the image */
static bool
blend_fill(const struct svg *s, const struct blend *b, const struct shape *p,
    const float *m, uint32_t current, uint32_t *steps, struct fill *f)
{
	const struct blend *c = b;
	float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f, k[6], d, in[6];
	int i, hops;

	for (hops = 0; c != NULL && c->n == 0 && hops < 8; hops++)
		c = c->from[0] != '\0' ? blend_find(s, c->from) : NULL;
	if (c == NULL || c->n == 0)
		return false;
	for (i = 0; i < 256; i++) {
		float at = (float)i / 255, t;
		uint32_t a, z;
		int j = 0, q;

		while (j < c->n - 1 && c->stop[j + 1].at < at)
			j++;
		a = c->stop[j].current ? current : c->stop[j].color;
		q = j + 1 < c->n ? j + 1 : j;
		z = c->stop[q].current ? current : c->stop[q].color;
		t = at <= c->stop[j].at || c->stop[q].at <= c->stop[j].at ? (at
		    <= c->stop[j].at ? 0 : 1) : (at - c->stop[j].at) /
		    (c->stop[q].at - c->stop[j].at);
		t = fminf(fmaxf(t, 0), 1);
		a = premultiply(a);
		z = premultiply(z);
		steps[i] = 0;
		for (q = 0; q < 32; q += 8)
			steps[i] |= (uint32_t)((float)(a >> q & 255) * (1 -
			    t) + (float)(z >> q & 255) * t + 0.5f) << q;
	}
	memcpy(k, m, sizeof(k));
	if (!b->page) {
		float box[6];

		for (i = 0; i < p->n; i++) {
			x0 = fminf(x0, p->p[i].x);
			y0 = fminf(y0, p->p[i].y);
			x1 = fmaxf(x1, p->p[i].x);
			y1 = fmaxf(y1, p->p[i].y);
		}
		box[0] = x1 - x0;
		box[1] = box[2] = 0;
		box[3] = y1 - y0;
		box[4] = x0;
		box[5] = y0;
		times(k, box, k);
	}
	times(k, b->m, k);
	d = k[0] * k[3] - k[1] * k[2];
	if (d == 0 || !isfinite(d))
		return false;
	in[0] = k[3] / d;
	in[1] = -k[1] / d;
	in[2] = -k[2] / d;
	in[3] = k[0] / d;
	in[4] = (k[2] * k[5] - k[3] * k[4]) / d;
	in[5] = (k[1] * k[4] - k[0] * k[5]) / d;
	f->steps = steps;
	f->radial = b->radial;
	if (b->radial) {
		if (b->v[2] <= 0)
			return false;
		f->ax = in[0] / b->v[2];
		f->ay = in[2] / b->v[2];
		f->a0 = (in[4] - b->v[0]) / b->v[2];
		f->bx = in[1] / b->v[2];
		f->by = in[3] / b->v[2];
		f->b0 = (in[5] - b->v[1]) / b->v[2];
	} else {
		float dx = b->v[2] - b->v[0], dy = b->v[3] - b->v[1], l = dx *
		    dx + dy * dy;

		if (l == 0)
			return false;
		f->ax = (in[0] * dx + in[1] * dy) / l;
		f->ay = (in[2] * dx + in[3] * dy) / l;
		f->a0 = ((in[4] - b->v[0]) * dx + (in[5] - b->v[1]) * dy) / l;
	}
	return true;
}

static void
op_fill(const struct svg *s, const struct op *o, struct image *im,
    const struct shape *shape, const float *m, bool stroke, uint32_t current)
{
	const struct paint *p = stroke ? &o->look.stroke : &o->look.fill;
	struct fill f = { 0 };
	uint32_t steps[256];
	const struct blend *b;

	if (o->look.has_color)
		current = o->look.color;
	if (p->kind == PAINT_NONE)
		return;
	f.color = p->kind == PAINT_CURRENT ? current : p->color;
	if (p->kind == PAINT_GRADIENT) {
		b = blend_find(s, p->id);
		if (b == NULL || !blend_fill(s, b, &o->shape, m, current, steps,
		    &f)) {
			if (b == NULL || b->n == 0)
				return;
			f.color = b->stop[b->n - 1].color;
			f.steps = NULL;
		}
	}
	shape_fill(im, shape, o->look.evenodd && !stroke, &f, o->look.opacity *
	    fminf(fmaxf(stroke ? o->look.stroke_opacity :
	    o->look.fill_opacity, 0), 1));
}

enum { MASKS_DEEP = 4 };

struct layer {
	uint32_t *under, *mask, *part;
	bool by_alpha;
};

/* Begin a mask, go on to what's masked, or put it together. */
static void
mask_step(const struct op *o, struct image *im, struct layer *lay, int *nlays,
    const struct op *all, int n, int *at)
{
	size_t size = (size_t)im->w * (size_t)im->h, i;
	struct layer *l;

	switch (o->kind) {
	case OP_MASK:
	case OP_CLIP:
		if (*nlays == MASKS_DEEP) {
			/* Too deep: without the mask, and its end */
			int deep = 0;

			for (; *at < n; ++*at) {
				deep += all[*at].kind == OP_MASK || all[*at]
				    .kind == OP_CLIP;
				if (all[*at].kind == OP_END && --deep == 0)
					break;
			}
			return;
		}
		l = &lay[(*nlays)++];
		l->under = im->px;
		l->by_alpha = o->by_alpha;
		l->mask = xcalloc(size, 4);
		l->part = NULL;
		im->px = l->mask;
		break;
	case OP_MASKED:
		if (*nlays == 0)
			break;
		l = &lay[*nlays - 1];
		l->part = xcalloc(size, 4);
		im->px = l->part;
		break;
	case OP_END:
		if (*nlays == 0)
			break;
		l = &lay[--*nlays];
		im->px = l->under;
		for (i = 0; l->part != NULL && i < size; i++) {
			uint32_t c = l->mask[i], v = c >> 24;

			if (l->part[i] == 0 || v == 0)
				continue;
			if (!l->by_alpha)
				v = ((c >> 16 & 255) * 54 + (c >> 8 & 255) *
				    183 + (c & 255) * 19) >> 8;
			im->px[i] = over(im->px[i], l->part[i], v);
		}
		free(l->mask);
		free(l->part);
		break;
	default:
		break;
	}
}

static void
dash(const struct op *o, struct shape *out)
{
	float by = o->path_length > 0 ? shape_length(&o->shape) /
	    o->path_length : 1, v[COUNT(o->look.dash)];
	int i;

	for (i = 0; i < o->look.ndash; i++)
		v[i] = o->look.dash[i] * by;
	if (by > 0)
		shape_dash(&o->shape, v, i, o->look.dash_at * by, out);
}

void
svg_draw(struct svg *s, uint32_t *px, int w, int h, uint32_t color)
{
	struct image im = { px, w, h, w };
	float fit[6] = { 1, 0, 0, 1, 0, 0 }, m[6];
	struct layer lay[MASKS_DEEP];
	int i, nlays = 0;

	fit[0] = (float)w / s->w;
	fit[3] = (float)h / s->h;
	if (!s->stretch)
		fit[0] = fit[3] = fminf(fit[0], fit[3]);
	fit[4] = ((float)w - s->w * fit[0]) / 2 - s->x * fit[0];
	fit[5] = ((float)h - s->h * fit[3]) / 2 - s->y * fit[3];
	if (s->zoom > 0) {
		fit[0] = fit[3] = s->zoom;
		fit[4] = fit[5] = 0;
	}
	for (i = 0; i < s->nops; i++) {
		struct op *o = &s->op[i];
		struct shape t = { 0 };
		const struct look *l = &o->look;

		if (o->kind != OP_DRAW) {
			mask_step(o, &im, lay, &nlays, s->op, s->nops, &i);
			continue;
		}
		times(fit, l->m, m);
		if (o->text != NULL) {
			float by = sqrtf(fabsf(m[0] * m[3] - m[1] * m[2])),
			    x = m[0] * o->x + m[2] * o->y + m[4], y = m[1] *
			    o->x + m[3] * o->y + m[5], wide, a;
			uint32_t c = l->fill.kind == PAINT_COLOR ?
			    l->fill.color : l->has_color ? l->color : color;
			struct style st = { .font_size = l->font_size * by,
			    .bold = l->bold, .mono = l->mono };

			if (l->fill.kind == PAINT_NONE || by <= 0)
				continue;
			wide = font_width(o->text, (int)strlen(o->text), &st);
			if (o->length > 0 && wide > o->length * by) {
				st.font_size *= o->length * by / wide;
				wide = font_width(o->text,
				    (int)strlen(o->text), &st);
			}
			x -= l->anchor == 'm' ? wide / 2 : l->anchor == 'e' ?
			    wide : 0;
			a = (float)(c >> 24) * l->opacity * l->fill_opacity;
			font_draw(&im, x, y, o->text, (int)strlen(o->text),
			    &st, (c & 0xffffff) | (uint32_t)fminf(fmaxf(a, 0),
			    255) << 24);
			continue;
		}
		t.p = xmalloc(sizeof(*t.p) * (size_t)o->shape.n);
		memcpy(t.p, o->shape.p, sizeof(*t.p) * (size_t)o->shape.n);
		t.n = t.room = o->shape.n;
		shape_turn(&t, m);
		op_fill(s, o, &im, &t, m, false, color);
		shape_free(&t);
		if (l->stroke.kind != PAINT_NONE && l->width > 0) {
			struct shape cut = { 0 };

			if (l->ndash > 0)
				dash(o, &cut);
			shape_stroke(l->ndash > 0 ? &cut : &o->shape, &t,
			    l->width, l->round_cap, l->square_cap,
			    l->round_join);
			shape_free(&cut);
			/* A mirror turns all parts around alike. */
			shape_turn(&t, m);
			op_fill(s, o, &im, &t, m, true, color);
			shape_free(&t);
		}
	}
	while (nlays > 0) {
		nlays--;
		free(lay[nlays].mask);
		free(lay[nlays].part);
	}
}
