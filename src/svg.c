/* SPDX-License-Identifier: 0BSD */
/* Pictures made of shapes: the part of SVG that logos, icons and badges use.
 * This runs in the network's threads, so nothing here may use intern(). */
#include "css.h"
#include "font.h"
#include "picture.h"
#include "shape.h"
#include "svgint.h"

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
	/* Only its own: what hides parts of it, and a <filter> */
	char mask[64], clip[64], effect[64];
};

/* A masked part: OP_MASK, the mask itself, OP_MASKED, the part, OP_END.
 * OP_EFFECT also goes up to an OP_END. */
enum op_kind { OP_DRAW, OP_MASK, OP_CLIP, OP_MASKED, OP_EFFECT, OP_END };

struct op {
	enum op_kind kind;
	bool by_alpha;		/* mask-type */
	struct shape shape;
	struct look look;
	char *text;		/* instead of a shape */
	struct picture *pic;	/* or this, as large as w and h */
	float x, y, length, w, h;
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
	struct {
		char id[64];
		struct effect *is;
	} *effect;
	int neffects;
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
bool
svg_tag(const char **p, const char *end, struct mark *t, struct span *text)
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
		struct mark_bit a = { 0 };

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

struct span
svg_get(const struct mark *t, const char *name)
{
	int i;

	for (i = 0; i < t->n; i++)
		if (same_n(t->attr[i].name, t->attr[i].name_n, name))
			return (struct span){ t->attr[i].value,
			    t->attr[i].value_n };
	return (struct span){ "", 0 };
}

bool
svg_is(const struct mark *t, const char *name)
{
	return same_n(t->name, t->name_n, name);
}

/* Up to n numbers. Returns how many there were. */
int
svg_numbers(struct span s, float *v, int n)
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
	struct span s = svg_get(t, name);
	float v;

	if (svg_numbers(s, &v, 1) == 0)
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
		n = svg_numbers((struct span){ open + 1, (size_t)(close - open -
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
	has = svg_numbers(v, &n, 1) == 1;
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
		l->ndash = v.n > 0 && *v.s != 'n' ? svg_numbers(v, l->dash,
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
	else if (IS("mask") || IS("clip-path") || IS("filter")) {
		char *to = IS("mask") ? l->mask : IS("filter") ? l->effect :
		    l->clip;

		if (v.n < 5 || !starts(v.s, "url(") || !name_of(v, to,
		    sizeof(l->mask)))
			*to = '\0';
	}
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
	struct span all, one, more = svg_get(t, "-look");
	float before = l->opacity;
	int i;

	*l->mask = *l->clip = *l->effect = '\0';
	for (i = 0; i < t->n; i++)
		say(l, (struct span){ t->attr[i].name, t->attr[i].name_n },
		    (struct span){ t->attr[i].value, t->attr[i].value_n });
	if (r->css != NULL) {
		say_rules(r, l, (struct span){ t->name, t->name_n }, 0);
		all = svg_get(t, "class");
		while (span_next(&all, &one, ' '))
			say_rules(r, l, one, '.');
		one = svg_get(t, "id");
		if (one.n > 0)
			say_rules(r, l, one, '#');
	}
	say_all(l, svg_get(t, "style"));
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
		turn(svg_get(t, "transform"), l->m);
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

	if (svg_is(t, "path")) {
		struct span d = svg_get(t, "d");

		shape_path(p, d.s, d.n);
	} else if (svg_is(t, "rect")) {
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
	} else if (svg_is(t, "circle") || svg_is(t, "ellipse")) {
		x = size(t, "cx", w, 0);
		y = size(t, "cy", h, 0);
		rx = size(t, svg_is(t, "circle") ? "r" : "rx", w, 0);
		ry = svg_is(t, "circle") ? rx : size(t, "ry", h, rx);
		if (rx <= 0 || ry <= 0)
			return true;
		shape_move(p, x + rx, y);
		shape_arc(p, rx, ry, 0, false, true, x, y + ry);
		shape_arc(p, rx, ry, 0, false, true, x - rx, y);
		shape_arc(p, rx, ry, 0, false, true, x, y - ry);
		shape_arc(p, rx, ry, 0, false, true, x + rx, y);
		shape_close(p);
	} else if (svg_is(t, "line")) {
		shape_move(p, size(t, "x1", w, 0), size(t, "y1", h, 0));
		shape_line(p, size(t, "x2", w, 0), size(t, "y2", h, 0));
	} else if (svg_is(t, "polygon") || svg_is(t, "polyline")) {
		struct span d = svg_get(t, "points");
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
				if (q == from || svg_numbers((struct span){ from,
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
		if (svg_is(t, "polygon"))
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
	struct span id = svg_get(t, "id"), from;
	float one;

	if (id.n == 0 || s->nblends >= 1000)
		return;
	s->blend = xrealloc(s->blend, sizeof(*b) * (size_t)(s->nblends + 1));
	b = &s->blend[s->nblends++];
	memset(b, 0, sizeof(*b));
	memcpy(b->id, id.s, id.n < 63 ? id.n : 63);
	from = svg_get(t, "href");
	if (from.n == 0)
		from = svg_get(t, "xlink:href");
	name_of(from, b->from, sizeof(b->from));
	b->radial = radial;
	b->page = same_n(svg_get(t, "gradientUnits").s, svg_get(t, "gradientUnits").n,
	    "userSpaceOnUse");
	b->m[0] = b->m[3] = 1;
	turn(svg_get(t, "gradientTransform"), b->m);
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
	struct span o = svg_get(t, "offset"), v, name;
	const char *p, *end;
	float at = 0;
	int i;

	if (b->n == COUNT(b->stop))
		return;
	if (svg_numbers(o, &at, 1) == 1 && o.s[o.n - 1] == '%')
		at /= 100;
	for (i = 0; i < 2; i++) {
		name = i == 0 ? svg_get(t, "stop-color") : svg_get(t, "stop-opacity");
		if (name.n > 0)
			say(&l, i == 0 ? (struct span){ "fill", 4 } :
			    (struct span){ "fill-opacity", 12 }, name);
	}
	v = svg_get(t, "style");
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
	return svg_is(t, "defs") || svg_is(t, "symbol") || svg_is(t, "clipPath") ||
	    svg_is(t, "mask") || svg_is(t, "pattern") || svg_is(t, "marker") ||
	    svg_is(t, "filter") || svg_is(t, "title") || svg_is(t, "desc") ||
	    svg_is(t, "metadata") || svg_is(t, "foreignObject") || svg_is(t, "script");
}

/* How far: to the end, one element, or what's in the one around it */
enum far { READ_ALL, READ_ONE, READ_INSIDE };
static void read_some(struct reader *r, const char *p, const char *end,
    const struct look *look, enum far far, int deep);

/* Something is masked or clipped: begin that. */
static bool
mask_begin(struct reader *r, const struct look *l, const char *id, bool clip,
    int deep)
{
	struct look plain = { .fill = { PAINT_COLOR, 0xff000000, "" },
	    .fill_opacity = 1, .stroke_opacity = 1, .opacity = 1, .width = 1,
	    .font_size = 16, .anchor = 's' };
	struct span text;
	const char *p;
	struct mark *k;

	if (*id == '\0' || deep > 4 || r->uses++ > 500)
		return false;
	memcpy(plain.m, l->m, sizeof(plain.m));
	k = xmalloc(sizeof(*k));
	for (p = r->all; svg_tag(&p, r->end, k, &text);) {
		struct span name = svg_get(k, "id"), type;
		struct op *o;
		bool alpha;
		int from;

		if (k->end || name.n != strlen(id) || memcmp(name.s, id,
		    name.n) != 0 || (!svg_is(k, "mask") && !svg_is(k, "clipPath")))
			continue;
		type = svg_get(k, svg_is(k, "mask") ? "maskContentUnits" :
		    "clipPathUnits");
		if (same_n(type.s, type.n, "objectBoundingBox"))
			break;		/* not done */
		type = svg_get(k, "style");
		alpha = clip || (type.n > 14 && find_in(type.s,
		    "mask-type:alpha") == type.s) || same_n(svg_get(k,
		    "mask-type").s, svg_get(k, "mask-type").n, "alpha");
		o = op_add(r->s, &plain);
		o->kind = clip ? OP_CLIP : OP_MASK;
		from = r->s->nops;
		o->by_alpha = alpha;
		if (!k->alone) {
			look_read(r, k, &plain);
			/* Its children, up to its own end */
			read_some(r, p, r->end, &plain, READ_INSIDE,
			    deep + 1);
		}
		/* How it would look doesn't matter for clipping. */
		for (; clip && from < r->s->nops; from++) {
			struct look *q = &r->s->op[from].look;

			q->fill = (struct paint){ PAINT_COLOR, 0xff000000, "" };
			q->stroke.kind = PAINT_NONE;
			q->fill_opacity = q->opacity = 1;
		}
		op_add(r->s, &plain)->kind = OP_MASKED;
		free(k);
		return true;
	}
	free(k);
	return false;
}

/* All that has to be begun for an element. Returns how many it ends with. */
static int
layers_begin(struct reader *r, const struct look *l, int deep)
{
	int n = mask_begin(r, l, l->clip, true, deep);

	n += mask_begin(r, l, l->mask, false, deep);
	if (*l->effect != '\0') {
		struct op *o = op_add(r->s, l);

		o->kind = OP_EFFECT;
		o->text = xstrdup(l->effect);
		n++;
	}
	return n;
}

static void
layers_end(struct svg *s, const struct look *l, int *n)
{
	for (; *n > 0; --*n)
		op_add(s, l)->kind = OP_END;
}

/* An <svg> in an <svg>: a part with units of its own, and cut off */
static int
inner_begin(struct reader *r, const struct mark *t, struct look *l)
{
	float x = size(t, "x", r->s->w, 0), y = size(t, "y", r->s->h, 0), w =
	    size(t, "width", r->s->w, r->s->w), h = size(t, "height", r->s->h,
	    r->s->h), v[4], m[6] = { 1, 0, 0, 1, x, y };
	struct look plain = *l;
	struct span keep = svg_get(t, "preserveAspectRatio"), over = svg_get(t,
	    "overflow");
	struct op *o;
	int n = 0;

	if (!same_n(over.s, over.n, "visible")) {
		plain.fill = (struct paint){ PAINT_COLOR, 0xff000000, "" };
		plain.stroke.kind = PAINT_NONE;
		plain.fill_opacity = plain.opacity = 1;
		o = op_add(r->s, &plain);
		o->kind = OP_CLIP;
		o->by_alpha = true;
		o = op_add(r->s, &plain);
		shape_move(&o->shape, x, y);
		shape_line(&o->shape, x + fmaxf(w, 0), y);
		shape_line(&o->shape, x + fmaxf(w, 0), y + fmaxf(h, 0));
		shape_line(&o->shape, x, y + fmaxf(h, 0));
		op_add(r->s, &plain)->kind = OP_MASKED;
		n = 1;
	}
	if (svg_numbers(svg_get(t, "viewBox"), v, 4) == 4 && v[2] > 0 && v[3] >
	    0) {
		m[0] = w / v[2];
		m[3] = h / v[3];
		if (!same_n(keep.s, keep.n, "none"))
			m[0] = m[3] = fminf(m[0], m[3]);
		m[4] += (w - v[2] * m[0]) / 2 - v[0] * m[0];
		m[5] += (h - v[3] * m[3]) / 2 - v[1] * m[3];
	}
	times(l->m, m, l->m);
	return n;
}

static void
effect_add(struct reader *r, const struct mark *t, const char *p)
{
	struct svg *s = r->s;
	struct span id = svg_get(t, "id");

	if (id.n == 0 || id.n >= sizeof(s->effect->id) || s->neffects == 64)
		return;
	s->effect = xrealloc(s->effect, sizeof(*s->effect) *
	    (size_t)(s->neffects + 1));
	memcpy(s->effect[s->neffects].id, id.s, id.n);
	s->effect[s->neffects].id[id.n] = '\0';
	s->effect[s->neffects++].is = effect_read(t, p, r->end);
}

/* <image>, if the picture is in there, as a data: address */
static void
image_read(struct reader *r, const struct mark *t, const struct look *l)
{
	struct span s = svg_get(t, "href"), keep = svg_get(t,
	    "preserveAspectRatio");
	const char *comma;
	struct buf b = { 0 };
	struct picture *pic;
	struct op *o;
	float w, h, by;
	char *raw;
	size_t n, i;

	if (s.n == 0)
		s = svg_get(t, "xlink:href");
	if (s.n < 6 || !starts(s.s, "data:") || (comma = memchr(s.s, ',',
	    s.n)) == NULL || r->uses++ > 500)
		return;
	raw = xstrndup(comma + 1, s.n - (size_t)(comma + 1 - s.s));
	if (comma - s.s > 7 && memcmp(comma - 7, ";base64", 7) == 0) {
		uint32_t hold = 0;
		int bits = 0;

		n = strlen(raw);
		for (i = 0; i < n; i++) {
			char c = raw[i];
			int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' &&
			    c <= 'z' ? c - 'a' + 26 : is_digit(c) ? c - '0' +
			    52 : c == '+' ? 62 : c == '/' ? 63 : -1;

			if (v < 0)
				continue;
			hold = hold << 6 | (uint32_t)v;
			if ((bits += 6) >= 8)
				buf_char(&b, (char)(hold >> (bits -= 8)));
		}
	} else {
		char *plain = url_unescape(raw, strlen(raw), &n);

		buf_add(&b, plain, n);
		free(plain);
	}
	free(raw);
	pic = b.n > 0 ? picture_decode((const uint8_t *)b.p, b.n) : NULL;
	buf_free(&b);
	if (pic == NULL || pic->w <= 0 || pic->h <= 0) {
		picture_free(pic);
		return;
	}
	w = size(t, "width", r->s->w, (float)pic->w);
	h = size(t, "height", r->s->h, (float)pic->h);
	o = op_add(r->s, l);
	o->pic = pic;
	o->x = size(t, "x", r->s->w, 0);
	o->y = size(t, "y", r->s->h, 0);
	o->w = fmaxf(w, 0);
	o->h = fmaxf(h, 0);
	if (!same_n(keep.s, keep.n, "none")) {
		by = fminf(o->w / (float)pic->w, o->h / (float)pic->h);
		o->w = (float)pic->w * by;
		o->h = (float)pic->h * by;
		o->x += (w - o->w) / 2;
		o->y += (h - o->h) / 2;
	}
	/* Its outline, to know how large it is */
	shape_move(&o->shape, o->x, o->y);
	shape_line(&o->shape, o->x + o->w, o->y);
	shape_line(&o->shape, o->x + o->w, o->y + o->h);
	shape_line(&o->shape, o->x, o->y + o->h);
}

static void
use_find(struct reader *r, const struct mark *t, struct look *l, int deep)
{
	struct span link = svg_get(t, "href");
	char id[64];
	const char *p, *was;
	struct mark k;
	struct span text;
	float move[6] = { 1, 0, 0, 1, 0, 0 };

	if (link.n == 0)
		link = svg_get(t, "xlink:href");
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
	for (p = was = r->all; svg_tag(&p, r->end, &k, &text); was = p) {
		struct span name = svg_get(&k, "id");

		if (k.end || name.n != strlen(id) || memcmp(name.s, id,
		    name.n) != 0)
			continue;
		if (svg_is(&k, "symbol")) {
			float v[4], m[6] = { 1, 0, 0, 1, 0, 0 };

			if (svg_numbers(svg_get(&k, "viewBox"), v, 4) == 4 && v[2] >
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
	bool hidden[DEEP] = { false };
	int layers[DEEP] = { 0 };
	struct svg *s = r->s;
	struct mark *t = xmalloc(sizeof(*t));
	struct span text;
	struct blend *blend = NULL;
	int at = 0, skip = 0, first = -1;

	stack[0] = *look;
	while (s->nops < OPS_MOST && svg_tag(&p, end, t, &text)) {
		if (t->end) {
			if (skip > 0) {
				skip--;
				continue;
			}
			if (at > 0) {
				layers_end(s, &stack[at], &layers[at]);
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
		if (svg_is(t, "linearGradient") || svg_is(t, "radialGradient")) {
			if (deep == 0) {
				int n = s->nblends;

				blend_read(r, t, svg_is(t, "radialGradient"));
				blend = s->nblends > n ? &s->blend[n] : NULL;
			}
			if (!t->alone && at < DEEP - 1) {
				stack[at + 1] = stack[at];
				hidden[at + 1] = hidden[at];
				layers[at + 1] = 0;
				at++;
			} else if (!t->alone)
				skip = 1;
			continue;
		}
		if (svg_is(t, "stop")) {
			if (blend != NULL && deep == 0)
				stop_read(r, t, blend);
			skip = !t->alone;
			continue;
		}
		if (svg_is(t, "style")) {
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
		if (svg_is(t, "filter") && deep == 0)
			effect_add(r, t, p);
		layers[at + 1] = r->begun && !hidden[at + 1] && !l->hidden ?
		    layers_begin(r, l, deep) : 0;
		if (svg_is(t, "svg") && !r->begun) {
			if (r->extra.n > 0)
				say_all(l, r->extra);
			static const char *const rooms[] = { "-zoom:", "-wide:",
			    "-high:" };
			float v[4], room[3];
			int i;
			struct span box = svg_get(t, "viewBox"), keep_ratio =
			    svg_get(t, "preserveAspectRatio"), w = svg_get(t, "width"),
			    h = svg_get(t, "height");

			r->begun = true;
			for (i = 0; i < COUNT(room); i++)
				room[i] = said_number(r->extra, rooms[i]);
			s->w = w.n > 0 && w.s[w.n - 1] != '%' ? size(t,
			    "width", 0, 0) : 0;
			s->h = h.n > 0 && h.s[h.n - 1] != '%' ? size(t,
			    "height", 0, 0) : 0;
			r->pic->no_size = s->w <= 0 && s->h <= 0;
			if (svg_numbers(box, v, 4) == 4 && v[2] > 0 && v[3] > 0) {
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

			if (svg_is(t, "use"))
				use_read(r, t, l, deep);
			else if (svg_is(t, "image"))
				image_read(r, t, l);
			else if (svg_is(t, "svg"))
				layers[at + 1] += inner_begin(r, t, l);
			else if (svg_is(t, "text") || svg_is(t, "tspan")) {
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
		if (t->alone)
			layers_end(s, l, &layers[at + 1]);
		if (!t->alone) {
			at++;
			if (first < 0 && far == READ_ONE)
				first = at - 1;
		} else if (far == READ_ONE && at == 0 && first < 0 && deep >
		    0 && !svg_is(t, "svg"))
			break;
	}
	for (; at > 0; at--)
		layers_end(s, &stack[at], &layers[at]);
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
		picture_free(s->op[i].pic);
	}
	for (i = 0; i < s->neffects; i++)
		effect_free(s->effect[i].is);
	free(s->effect);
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

enum { LAYERS_DEEP = 8 };

struct layer {
	uint32_t *under, *mask, *part;
	bool by_alpha;
	const struct op *effect;
};

/* A picture, wherever m puts it */
static void
op_image(const struct op *o, struct image *im, const float *m, uint32_t color)
{
	float det = m[0] * m[3] - m[1] * m[2], x0 = 1e9f, y0 = 1e9f, x1 =
	    -1e9f, y1 = -1e9f, much = fminf(fmaxf(o->look.opacity, 0), 1);
	float wide = o->w * hypotf(m[0], m[1]), high = o->h * hypotf(m[2],
	    m[3]);
	const uint32_t *px;
	int w, h, i, x, y, xa, xb, ya, yb;

	if (!isfinite(det) || fabsf(det) < 1e-12f || !(wide > 0) || !(high >
	    0) || !isfinite(wide) || !isfinite(high))
		return;
	/* As large as it'll be, but not more than makes sense */
	w = (int)fminf(fmaxf(roundf(wide), 1), fmaxf((float)im->w,
	    (float)o->pic->w) * 2);
	h = (int)fminf(fmaxf(roundf(high), 1), fmaxf((float)im->h,
	    (float)o->pic->h) * 2);
	if ((int64_t)w * h > 40000000 || (px = picture_at(o->pic, 0, w, h,
	    color)) == NULL)
		return;
	for (i = 0; i < 4; i++) {
		const struct corner *c = &o->shape.p[i];
		float a = m[0] * c->x + m[2] * c->y + m[4], b = m[1] * c->x +
		    m[3] * c->y + m[5];

		x0 = fminf(x0, a);
		x1 = fmaxf(x1, a);
		y0 = fminf(y0, b);
		y1 = fmaxf(y1, b);
	}
	xa = (int)fminf(fmaxf(x0, 0), (float)im->w);
	xb = (int)fminf(fmaxf(ceilf(x1), 0), (float)im->w);
	ya = (int)fminf(fmaxf(y0, 0), (float)im->h);
	yb = (int)fminf(fmaxf(ceilf(y1), 0), (float)im->h);
	for (y = ya; y < yb; y++) {
		uint32_t *to = im->px + (size_t)y * (size_t)im->stride;

		for (x = xa; x < xb; x++) {
			float a = (float)x + 0.5f - m[4], b = (float)y + 0.5f -
			    m[5], u = ((m[3] * a - m[2] * b) / det - o->x) /
			    o->w * (float)w, v = ((m[0] * b - m[1] * a) / det -
			    o->y) / o->h * (float)h;

			if (u < 0 || v < 0 || u >= (float)w || v >= (float)h)
				continue;
			to[x] = over(to[x], px[(size_t)v * (size_t)w +
			    (size_t)u], (uint32_t)(much * 255 + 0.5f));
		}
	}
}

/* How large what's from here to its end is, in the units of o */
static void
layer_box(const struct op *o, const struct op *end, float *box)
{
	const float *m = o->look.m;
	float det = m[0] * m[3] - m[1] * m[2], r[4] = { 1e9f, 1e9f, -1e9f,
	    -1e9f }, back[6];
	const struct op *q;
	int deep = 0, hide = 0, i;

	memset(box, 0, sizeof(*box) * 4);
	if (!isfinite(det) || fabsf(det) < 1e-12f)
		return;
	back[0] = m[3] / det;
	back[1] = -m[1] / det;
	back[2] = -m[2] / det;
	back[3] = m[0] / det;
	back[4] = -(back[0] * m[4] + back[2] * m[5]);
	back[5] = -(back[1] * m[4] + back[3] * m[5]);
	for (q = o + 1; q < end; q++) {
		float k[6];

		if (q->kind == OP_END && --deep < 0)
			break;
		deep += q->kind == OP_MASK || q->kind == OP_CLIP || q->kind ==
		    OP_EFFECT;
		/* What hides parts of it doesn't count. */
		hide += q->kind == OP_MASK || q->kind == OP_CLIP;
		hide -= q->kind == OP_MASKED;
		if (q->kind != OP_DRAW || hide > 0)
			continue;
		times(back, q->look.m, k);
		if (q->text != NULL) {
			struct style st = { .font_size = q->look.font_size,
			    .bold = q->look.bold, .mono = q->look.mono };
			float w = font_width(q->text, (int)strlen(q->text),
			    &st), x = q->x - (q->look.anchor == 'm' ? w / 2 :
			    q->look.anchor == 'e' ? w : 0);

			for (i = 0; i < 4; i++) {
				float a = x + (i & 1 ? w : 0), b = q->y +
				    q->look.font_size * (i & 2 ? 0.3f : -0.9f),
				    c = k[0] * a + k[2] * b + k[4], d = k[1] *
				    a + k[3] * b + k[5];

				r[0] = fminf(r[0], c);
				r[1] = fminf(r[1], d);
				r[2] = fmaxf(r[2], c);
				r[3] = fmaxf(r[3], d);
			}
			continue;
		}
		for (i = 0; i < q->shape.n; i++) {
			const struct corner *p = &q->shape.p[i];
			float c = k[0] * p->x + k[2] * p->y + k[4], d = k[1] *
			    p->x + k[3] * p->y + k[5];

			r[0] = fminf(r[0], c);
			r[1] = fminf(r[1], d);
			r[2] = fmaxf(r[2], c);
			r[3] = fmaxf(r[3], d);
		}
	}
	if (r[2] < r[0])
		return;
	box[0] = r[0];
	box[1] = r[1];
	box[2] = r[2] - r[0];
	box[3] = r[3] - r[1];
}

static void
layer_effect(const struct svg *s, const struct op *o, struct image *im,
    const float *fit, uint32_t color)
{
	float m[6], box[4];
	int i;

	for (i = 0; i < s->neffects && strcmp(s->effect[i].id, o->text) != 0;
	    i++)
		;
	if (i == s->neffects)
		return;
	layer_box(o, s->op + s->nops, box);
	times(fit, o->look.m, m);
	effect_run(s->effect[i].is, im->px, im->w, im->h, m, box,
	    o->look.has_color ? o->look.color : color);
}

/* Begin a mask, go on to what's masked, or put it together. */
static void
layer_step(const struct svg *s, int *at, struct image *im, struct layer *lay,
    int *nlays, const float *fit, uint32_t color)
{
	const struct op *all = s->op, *o = &all[*at];
	int n = s->nops;
	size_t size = (size_t)im->w * (size_t)im->h, i;
	struct layer *l;

	switch (o->kind) {
	case OP_MASK:
	case OP_CLIP:
	case OP_EFFECT:
		if (*nlays == LAYERS_DEEP) {
			/* Too deep: without the mask, and its end */
			int deep = 0;

			for (; *at < n; ++*at) {
				deep += all[*at].kind == OP_MASK || all[*at]
				    .kind == OP_CLIP || all[*at].kind ==
				    OP_EFFECT;
				if (all[*at].kind == OP_END && --deep == 0)
					break;
			}
			return;
		}
		l = &lay[(*nlays)++];
		l->under = im->px;
		l->by_alpha = o->by_alpha;
		l->mask = l->part = NULL;
		l->effect = o->kind == OP_EFFECT ? o : NULL;
		if (l->effect != NULL)
			im->px = l->part = xcalloc(size, 4);
		else
			im->px = l->mask = xcalloc(size, 4);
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
		if (l->effect != NULL)
			layer_effect(s, l->effect, im, fit, color);
		im->px = l->under;
		for (i = 0; l->part != NULL && i < size; i++) {
			uint32_t c = l->mask != NULL ? l->mask[i] : 0xffffffff,
			    v = c >> 24;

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
	struct layer lay[LAYERS_DEEP];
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
			layer_step(s, &i, &im, lay, &nlays, fit, color);
			continue;
		}
		times(fit, l->m, m);
		if (o->pic != NULL) {
			op_image(o, &im, m, color);
			continue;
		}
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
