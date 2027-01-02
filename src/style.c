/* SPDX-License-Identifier: 0BSD */
/* What the values in style sheets mean, and the style that each element ends up
 * with. */
#include "blend.h"
#include "js.h"
#include "css.h"
#include "cssint.h"
#include "font.h"
#include "layout.h"
#include "motion.h"
#include "colors.h"
#include "letters.h"
#include "usual.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Colors that are filled in at the end. No page can write these. */

static const char *const word_text[W_COUNT] = {
#define W(name, text) text,
	WORDS(W)
#undef W
};

/* ---- Pieces of values ---- */

bool
span_next(struct span *all, struct span *piece, char sep)
{
	const char *p = all->s, *end = p + all->n, *q;

	while (p < end && is_space(*p))
		p++;
	if (p == end)
		return false;
	if (sep == ' ')
		q = css_scan(p, end, " \t\n\r\f");
	else
		q = css_scan(p, end, (char[]){ sep, '\0' });
	piece->s = p;
	piece->n = (size_t)(q - p);
	while (piece->n > 0 && is_space(piece->s[piece->n - 1]))
		piece->n--;
	if (q < end)
		q++;
	all->s = q;
	all->n = (size_t)(end - q);
	return true;
}

bool
span_is(struct span s, const char *word)
{
	return same_n(s.s, s.n, word);
}

static struct span
span_of(const char *s)
{
	return (struct span){ s, strlen(s) };
}

/* "name(inside)": true if it's this function */
bool
span_call(struct span s, const char *name, struct span *inside)
{
	size_t n = strlen(name);

	if (s.n < n + 2 || s.s[n] != '(' || !same_n(s.s, n, name))
		return false;
	inside->s = s.s + n + 1;
	inside->n = (size_t)(css_scan(inside->s, s.s + s.n, ")") - inside->s);
	return true;
}

char *
css_string(struct span s)
{
	const char *p = s.s, *end = p + s.n;
	struct buf b = { 0 };

	buf_add(&b, "", 0);
	if (s.n >= 2 && (*p == '"' || *p == '\'')) {
		if (end[-1] == *p)
			end--;
		p++;
	}
	while (p < end) {
		if (*p != '\\' || p + 1 >= end) {
			buf_char(&b, *p++);
			continue;
		}
		p++;
		if (*p == '\n')
			p++;
		else if (hex_digit(*p) >= 0) {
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
	return b.p;
}

char *
css_url(struct span s)
{
	struct span in;

	if (!span_call(s, "url", &in) && !span_call(s, "src", &in))
		return NULL;
	while (in.n > 0 && is_space(*in.s))
		in.s++, in.n--;
	while (in.n > 0 && is_space(in.s[in.n - 1]))
		in.n--;
	return css_string(in);
}

/* ---- Numbers and lengths ---- */

struct value {
	float n;			/* a plain number */
	struct len l;
	bool length;
	bool angle;			/* n is in degrees */
};

struct calc {
	const char *p, *end;
	const struct style *st;
	const struct surround *around;
	float root;
	int deep;
	bool bad;
};

static struct value calc_sum(struct calc *c);

static struct len
px(float v)
{
	return (struct len){ .px = v, .word = W_length };
}

static struct len
word_len(enum word w)
{
	return (struct len){ .word = (uint8_t)w };
}

static float
number(const char **p, const char *end, bool *ok)
{
	const char *s = *p;
	char small[40];
	size_t n = 0;
	char *stop;
	float v;

	/* Only digits, so that "inf" and "0x" aren't read as numbers. */
	while (s + n < end && n < sizeof(small) - 1 && (is_digit(s[n]) ||
	    s[n] == '.' || ((s[n] == '-' || s[n] == '+') && (n == 0 ||
	    lower(s[n - 1]) == 'e')) || (lower(s[n]) == 'e' && n > 0 &&
	    s + n + 1 < end && (is_digit(s[n + 1]) || ((s[n + 1] == '-' ||
	    s[n + 1] == '+') && s + n + 2 < end && is_digit(s[n + 2])))))) {
		small[n] = s[n];
		n++;
	}
	small[n] = '\0';
	v = strtof(small, &stop);
	*ok = stop != small;
	v = fminf(fmaxf(v, -1e9f), 1e9f);
	*p = s + (stop - small);
	return *ok ? v : 0;
}

/* How wide a 0 is */
static float
zero_wide(const struct style *st)
{
	struct style k = *st;

	k.letter = word_len(W_normal);
	k.faces = faces_for(k.family, k.weight, k.italic);
	return font_width("0", 1, &k);
}

static bool
unit(struct calc *c, float v, const char *u, size_t n, struct value *out)
{
	const struct surround *a = c->around;
	float size = c->st->font_size, by;

	*out = (struct value){ .n = v };
#define U(x) same_n(u, n, x)
	if (n == 0)
		return true;
	out->length = true;
	if (U("%")) {
		out->l = (struct len){ .pct = v, .word = W_length };
		return true;
	}
	if (U("px"))
		by = a->zoom * (c->st->zoom > 0 ? c->st->zoom : 1);
	else if (U("em"))
		by = size;
	else if (U("rem"))
		by = c->root;
	else if (U("ex"))
		by = size * 0.5f;
	else if (U("ch"))
		by = zero_wide(c->st);
	else if (U("cap"))
		by = size * 0.7f;
	else if (U("ic"))
		by = size;
	else if (U("lh"))
		by = c->st->line_height.word == W_auto ? c->st->line_height.px *
		    size : len_is(c->st->line_height) ? len_px(
		    c->st->line_height, size) : size * 1.3f;
	else if (U("rlh"))
		by = c->root * 1.3f;
	else if (U("rex") || U("rch"))
		by = c->root * 0.5f;
	else if (U("rcap"))
		by = c->root * 0.7f;
	else if (U("ric"))
		by = c->root;
	else if (n >= 2 && lower(u[n - 2]) == 'v' && lower(u[n - 1]) == 'w')
		by = a->width / 100;	/* vw, svw, dvw, lvw */
	else if (n >= 2 && lower(u[n - 2]) == 'v' && lower(u[n - 1]) == 'h')
		by = a->height / 100;
	else if (U("vi"))
		by = a->width / 100;
	else if (U("vb"))
		by = a->height / 100;
	else if (n > 2 && starts(u, "cq")) {
		/* Of the container, or of the window if there's none */
		float w = c->st->in_w > 0 ? c->st->in_w : a->width, h =
		    c->st->in_h > 0 ? c->st->in_h : a->height;

		if (U("cqw") || U("cqi"))
			by = w / 100;
		else if (U("cqh") || U("cqb"))
			by = h / 100;
		else if (U("cqmin"))
			by = fminf(w, h) / 100;
		else if (U("cqmax"))
			by = fmaxf(w, h) / 100;
		else
			return false;
	}
	else if (U("vmin"))
		by = fminf(a->width, a->height) / 100;
	else if (U("vmax"))
		by = fmaxf(a->width, a->height) / 100;
	else if (U("pt"))
		by = a->zoom * 4 / 3;
	else if (U("pc"))
		by = a->zoom * 16;
	else if (U("in"))
		by = a->zoom * 96;
	else if (U("cm"))
		by = a->zoom * 96 / 2.54f;
	else if (U("mm"))
		by = a->zoom * 96 / 25.4f;
	else if (U("q"))
		by = a->zoom * 96 / 101.6f;
	else {
		/* Angles and times are just numbers here. */
		out->length = false;
		out->angle = U("deg") || U("rad") || U("grad") || U("turn");
		if (U("deg") || U("fr") || U("ms") || U("dppx") || U("x"))
			return true;
		if (U("s"))
			out->n = v * 1000;
		else if (U("rad"))
			out->n = v * 180 / (float)M_PI;
		else if (U("grad"))
			out->n = v * 0.9f;
		else if (U("turn"))
			out->n = v * 360;
		else
			return false;
		return true;
	}
#undef U
	out->l = px(v * by);
	return true;
}

static void
calc_blank(struct calc *c)
{
	while (c->p < c->end && is_space(*c->p))
		c->p++;
}

static struct len
len_scale(struct len l, float by)
{
	l.px *= by;
	l.pct *= by;
	l.px2 *= by;
	l.pct2 *= by;
	if (by < 0 && l.op != 0)
		l.op = l.op == '<' ? '>' : '<';
	return l;
}

static struct len
len_add(struct len a, struct len b)
{
	if (b.op != 0 && a.op == 0) {
		struct len t = a;

		a = b;
		b = t;
	}
	a.px2 += b.px;
	a.pct2 += b.pct;
	a.px += b.px;
	a.pct += b.pct;
	return a;
}

/* The smaller or the larger one. If that can't be known yet, both are kept. */
static struct value
pick(struct calc *c, struct value a, struct value b, char op)
{
	float x, y;

	if (!a.length || !b.length) {
		x = a.length ? a.l.px : a.n;
		y = b.length ? b.l.px : b.n;
		if (a.length != b.length)
			return a.length ? a : b;
		return (op == '<') == (x < y) ? a : b;
	}
	if (a.l.op == 0 && b.l.op == 0 && (a.l.pct != 0 || b.l.pct != 0)) {
		a.l.op = op;
		a.l.px2 = b.l.px;
		a.l.pct2 = b.l.pct;
		return a;
	}
	x = len_px(a.l, c->around->width);
	y = len_px(b.l, c->around->width);
	return (op == '<') == (x < y) ? a : b;
}

/* All of them as numbers of the same kind: px if they're lengths. The first
 * one may be a word, like in round(up, 7, 2). */
static int
calc_list(struct calc *c, double *v, int room, struct value *first,
    struct span *word)
{
	int n = 0;

	*word = (struct span){ "", 0 };
	calc_blank(c);
	if (c->p < c->end && is_alpha(*c->p)) {
		const char *p = c->p;

		while (p < c->end && (is_alpha(*p) || *p == '-'))
			p++;
		if (p < c->end && *css_scan(p, c->end, ",)") == ',' && *p !=
		    '(') {
			*word = (struct span){ c->p, (size_t)(p - c->p) };
			c->p = css_scan(p, c->end, ",") + 1;
		}
	}
	while (n < room) {
		struct value x = calc_sum(c);

		if (n == 0)
			*first = x;
		else if (x.length != first->length)
			c->bad = true;
		v[n++] = (double)(x.length ? len_px(x.l, c->around->width) :
		    x.n);
		calc_blank(c);
		if (c->bad || c->p >= c->end || *c->p != ',')
			break;
		c->p++;
	}
	return n;
}

/* sin() and all the others. False if there's no such function */
static bool
calc_maths(struct calc *c, const char *name, size_t len, struct value *out)
{
	static const char *const names[] = { "sin", "cos", "tan", "asin",
	    "acos", "atan", "atan2", "sqrt", "pow", "hypot", "exp", "log",
	    "sign", "abs", "round", "mod", "rem" };
	enum { SIN, COS, TAN, ASIN, ACOS, ATAN, ATAN2, SQRT, POW, HYPOT, EXP,
	    LOG, SIGN, ABS, ROUND, MOD, REM };
	double v[16] = { 0 }, r = 0, by;
	struct value first = { 0 };
	struct span word;
	int i, n, k;

	for (i = 0; i < COUNT(names) && !same_n(name, len, names[i]); i++)
		;
	if (i == COUNT(names))
		return false;
	n = calc_list(c, v, COUNT(v), &first, &word);
	by = i <= TAN && first.angle ? M_PI / 180 : 1;
	if ((first.length && (i < ATAN2 || (i > ATAN2 && i < HYPOT) || i ==
	    EXP || i == LOG)) || (word.n > 0 && i != ROUND))
		c->bad = true;
	*out = (struct value){ 0 };
	switch (i) {
	case SIN: r = sin(v[0] * by); break;
	case COS: r = cos(v[0] * by); break;
	case TAN: r = tan(v[0] * by); break;
	case ASIN: r = asin(v[0]) * 180 / M_PI; break;
	case ACOS: r = acos(v[0]) * 180 / M_PI; break;
	case ATAN: r = atan(v[0]) * 180 / M_PI; break;
	case ATAN2: r = atan2(v[0], v[1]) * 180 / M_PI; break;
	case SQRT: r = sqrt(v[0]); break;
	case POW: r = pow(v[0], v[1]); break;
	case HYPOT:
		for (k = 0; k < n; k++)
			r = hypot(r, v[k]);
		break;
	case EXP: r = exp(v[0]); break;
	case LOG: r = n > 1 ? log(v[0]) / log(v[1]) : log(v[0]); break;
	case SIGN: r = (v[0] > 0) - (v[0] < 0); break;
	case ABS: r = fabs(v[0]); break;
	case ROUND:
		by = n > 1 ? fabs(v[1]) : 1;
		r = by == 0 ? v[0] : span_is(word, "up") ? ceil(v[0] / by -
		    1e-6) * by : span_is(word, "down") ? floor(v[0] / by +
		    1e-6) * by : span_is(word, "to-zero") ? trunc(v[0] / by) *
		    by : floor(v[0] / by + 0.5) * by;
		break;
	case MOD:
		r = v[1] == 0 ? 0 : v[0] - v[1] * floor(v[0] / v[1]);
		break;
	case REM:
		r = v[1] == 0 ? 0 : fmod(v[0], v[1]);
		break;
	}
	if (isnan(r))
		r = 0;
	r = fmin(fmax(r, -1e9), 1e9);
	if (first.length && i != SIGN && i != ATAN2) {
		out->length = true;
		out->l = px((float)r);
	} else
		out->n = (float)r;
	out->angle = (i >= ASIN && i <= ATAN2) || (first.angle && i >= ABS);
	return true;
}

static struct value
calc_one(struct calc *c)
{
	struct value v = { 0 }, w;
	const char *s;
	bool ok, minus = false;

	calc_blank(c);
	if (c->p >= c->end || c->deep > 24) {
		c->bad = true;
		return v;
	}
	if ((*c->p == '-' || *c->p == '+') && c->p + 1 < c->end &&
	    (is_alpha(c->p[1]) || c->p[1] == '(') &&
	    !starts(c->p, "-webkit-"))
		minus = *c->p++ == '-';
	c->deep++;
	if (*c->p == '(') {
		c->p++;
		v = calc_sum(c);
		calc_blank(c);
		if (c->p < c->end && *c->p == ')')
			c->p++;
		else
			c->bad = true;
	} else if (is_alpha(*c->p) || (*c->p == '-' && c->p + 1 < c->end &&
	    c->p[1] == 'w')) {
		size_t n;

		for (s = c->p; c->p < c->end && (is_alpha(*c->p) ||
		    *c->p == '-' || is_digit(*c->p)); c->p++)
			;
		n = (size_t)(c->p - s);
		if (c->p < c->end && *c->p == '(') {
			c->p++;
			if (same_n(s, n, "env")) {
				/* There's nothing at the edges here. */
				c->p = css_scan(c->p, c->end, ")");
				v.length = true;
				v.l = px(0);
			} else if (same_n(s, n, "calc") ||
			    same_n(s, n, "-webkit-calc"))
				v = calc_sum(c);
			else if (same_n(s, n, "min") || same_n(s, n, "max")) {
				char op = lower(s[1]) == 'i' ? '<' : '>';

				v = calc_sum(c);
				for (calc_blank(c); c->p < c->end &&
				    *c->p == ',' && !c->bad; calc_blank(c)) {
					c->p++;
					w = calc_sum(c);
					v = pick(c, v, w, op);
				}
			} else if (same_n(s, n, "clamp")) {
				struct value low = calc_sum(c), high;

				calc_blank(c);
				if (c->p < c->end && *c->p == ',')
					c->p++;
				v = calc_sum(c);
				calc_blank(c);
				if (c->p < c->end && *c->p == ',')
					c->p++;
				high = calc_sum(c);
				v = pick(c, pick(c, v, high, '<'), low, '>');
			} else if (!calc_maths(c, s, n, &v))
				c->bad = true;
			calc_blank(c);
			if (c->p < c->end && *c->p == ')')
				c->p++;
			else
				c->bad = true;
		} else if (same_n(s, n, "pi"))
			v.n = (float)M_PI;
		else if (same_n(s, n, "e"))
			v.n = (float)M_E;
		else if (same_n(s, n, "infinity"))
			v.n = 1e9f;
		else if (!same_n(s, n, "nan"))
			c->bad = true;
	} else {
		float x = number(&c->p, c->end, &ok);

		for (s = c->p; c->p < c->end && (is_alpha(*c->p) ||
		    *c->p == '%'); c->p++)
			;
		if (!ok || !unit(c, x, s, (size_t)(c->p - s), &v))
			c->bad = true;
	}
	c->deep--;
	if (minus) {
		v.n = -v.n;
		v.l = len_scale(v.l, -1);
	}
	return v;
}

static struct value
calc_product(struct calc *c)
{
	struct value v = calc_one(c), w;

	for (;;) {
		char op;

		calc_blank(c);
		if (c->bad || c->p >= c->end || (*c->p != '*' && *c->p != '/'))
			return v;
		op = *c->p++;
		w = calc_one(c);
		if (op == '/') {
			if (w.length || w.n == 0) {
				c->bad = true;
				return v;
			}
			v.n /= w.n;
			v.l = len_scale(v.l, 1 / w.n);
		} else if (v.length && !w.length)
			v.l = len_scale(v.l, w.n);
		else if (!v.length && w.length) {
			w.l = len_scale(w.l, v.n);
			v = w;
		} else if (!v.length) {
			v.n *= w.n;
			v.angle = v.angle || w.angle;
		} else
			c->bad = true;
	}
}

static struct value
calc_sum(struct calc *c)
{
	struct value v = calc_product(c), w;

	for (;;) {
		char op;

		calc_blank(c);
		if (c->bad || c->p >= c->end || (*c->p != '+' && *c->p != '-'))
			return v;
		op = *c->p++;
		w = calc_product(c);
		if (op == '-') {
			w.n = -w.n;
			w.l = len_scale(w.l, -1);
		}
		if (v.length != w.length) {
			/* 0 is fine as a length. */
			if (!v.length && v.n == 0)
				v = w;
			else if (w.length || w.n != 0)
				c->bad = true;
			continue;
		}
		v.n += w.n;
		if (v.length)
			v.l = len_add(v.l, w.l);
	}
}

/* The size of the root's letters, for rem. There's only one page in work at a
 * time. */
static float root_size = 16;

/* ---- What styles are made of is there only once ----
 * So two of them are the same if their bytes are. */

struct pool {
	struct { uint64_t hash; const void *p; size_t n; } *v;
	int n, size;			/* a power of 2, or 0 */
};

/* These bytes, and always the same place for the same ones. copy: they don't
 * stay where they are. */
static const void *
pooled(struct pool *k, struct arena *a, const void *p, size_t n, bool copy)
{
	uint64_t h = 14695981039346656037u ^ n, v;
	unsigned i;
	size_t at;

	if (k == NULL)
		return copy ? arena_text(a, p, n) : p;
	for (at = 0; at + 8 <= n; at += 8) {
		memcpy(&v, (const char *)p + at, 8);
		h = (h ^ v) * 11400714819323198485u;
		h ^= h >> 32;
	}
	for (; at < n; at++)
		h = (h ^ ((const uint8_t *)p)[at]) * 1099511628211u;
	h ^= h >> 32;
	if (k->n * 2 >= k->size) {
		struct pool old = *k;
		int m;

		k->size = old.size > 0 ? old.size * 2 : 256;
		k->v = xcalloc((size_t)k->size, sizeof(*k->v));
		for (m = 0; m < old.size; m++) {
			if (old.v[m].p == NULL)
				continue;
			for (i = (unsigned)old.v[m].hash; k->v[i &
			    (unsigned)(k->size - 1)].p != NULL; i++)
				;
			k->v[i & (unsigned)(k->size - 1)] = old.v[m];
		}
		free(old.v);
	}
	for (i = (unsigned)h & (unsigned)(k->size - 1); k->v[i].p != NULL;
	    i = (i + 1) & (unsigned)(k->size - 1))
		if (k->v[i].hash == h && k->v[i].n == n && memcmp(k->v[i].p, p,
		    n) == 0)
			return k->v[i].p;
	k->v[i].hash = h;
	k->v[i].n = n;
	k->v[i].p = copy ? arena_text(a, p, n) : p;
	k->n++;
	return k->v[i].p;
}

static const char *
text_in(struct ctx *c, const char *s, size_t n)
{
	return pooled(c->pool, c->a, s, n, true);
}

static bool
value_read(const struct style *st, const struct surround *around, float root,
    struct span s, struct value *v)
{
	struct calc c = { .p = s.s, .end = s.s + s.n, .st = st,
	    .around = around, .root = root };

	if (s.n == 0 || !(is_digit(*s.s) || *s.s == '.' || *s.s == '-' ||
	    *s.s == '+' || s.s[s.n - 1] == ')'))
		return false;
	*v = calc_one(&c);
	return !c.bad && c.p == c.end;
}

bool
css_length_in(const struct style *st, const struct surround *around,
    struct span s, struct len *l)
{
	struct value v;

	if (!value_read(st, around, 16 * around->zoom, s, &v))
		return false;
	if (!v.length && v.n != 0)
		return false;
	*l = v.length ? v.l : px(0);
	return true;
}

static struct surround last_around = { 1000, 800, 1, false, false };

bool
css_length(const struct style *st, struct span s, struct len *l)
{
	struct value v;

	if (!value_read(st, &last_around, root_size, s, &v) ||
	    (!v.length && v.n != 0))
		return false;
	*l = v.length ? v.l : px(0);
	return true;
}

/* ---- Colors ---- */

static uint32_t
rgb(float r, float g, float b, float a)
{
#define BYTE(v) ((uint32_t)((v) <= 0 ? 0 : (v) >= 1 ? 255 : (v) * 255 + 0.5f))
	return BYTE(a) << 24 | BYTE(r) << 16 | BYTE(g) << 8 | BYTE(b);
#undef BYTE
}

static float
gamma_on(float v)
{
	return v <= 0.0031308f ? v * 12.92f :
	    1.055f * powf(v, 1 / 2.4f) - 0.055f;
}

static uint32_t
oklab(float l, float a, float b, float alpha)
{
	float x = l + 0.3963377774f * a + 0.2158037573f * b;
	float y = l - 0.1055613458f * a - 0.0638541728f * b;
	float z = l - 0.0894841775f * a - 1.2914855480f * b;

	x = x * x * x;
	y = y * y * y;
	z = z * z * z;
	return rgb(gamma_on(4.0767416621f * x - 3.3077115913f * y +
	    0.2309699292f * z), gamma_on(-1.2684380046f * x +
	    2.6097574011f * y - 0.3413193965f * z),
	    gamma_on(-0.0041960863f * x - 0.7034186147f * y +
	    1.7076147010f * z), alpha);
}

static float
gamma_off(float v)
{
	return v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f);
}

/* The other way: how light it is, and two numbers for the color */
static void
to_oklab(uint32_t c, float *v)
{
	float r = gamma_off((float)(c >> 16 & 255) / 255), g = gamma_off(
	    (float)(c >> 8 & 255) / 255), b = gamma_off((float)(c & 255) / 255);
	float x = cbrtf(0.4122214708f * r + 0.5363325363f * g + 0.0514459929f *
	    b), y = cbrtf(0.2119034982f * r + 0.6806995451f * g + 0.1073969566f
	    * b), z = cbrtf(0.0883024619f * r + 0.2817188376f * g +
	    0.6299787005f * b);

	v[0] = 0.2104542553f * x + 0.7936177850f * y - 0.0040720468f * z;
	v[1] = 1.9779984951f * x - 2.4285922050f * y + 0.4505937099f * z;
	v[2] = 0.0259040371f * x + 0.7827717662f * y - 0.8086757660f * z;
}

static int
mix_space(struct span s)
{
	return span_is(s, "oklab") || span_is(s, "lab") ? MIX_IN_OKLAB :
	    span_is(s, "oklch") || span_is(s, "lch") ? MIX_IN_OKLCH :
	    span_is(s, "hsl") || span_is(s, "hwb") ? MIX_IN_HSL :
	    span_is(s, "longer") ? MIX_LONGER : MIX_IN_RGB;
}

/* A color as the numbers that these functions take, and how much of it is
 * there */
enum color_kind { KIND_RGB, KIND_HSL, KIND_HWB, KIND_LAB, KIND_LCH, KIND_OKLAB,
    KIND_OKLCH };

static void
color_split(uint32_t c, enum color_kind kind, float *v)
{
	float r = (float)(c >> 16 & 255) / 255, g = (float)(c >> 8 & 255) /
	    255, b = (float)(c & 255) / 255, x, y, z, hi, lo, d;
	int i;

	v[3] = (float)(c >> 24) / 255;
	switch (kind) {
	case KIND_RGB:
		v[0] = r * 255;
		v[1] = g * 255;
		v[2] = b * 255;
		return;
	case KIND_HSL:
	case KIND_HWB:
		hi = fmaxf(r, fmaxf(g, b));
		lo = fminf(r, fminf(g, b));
		d = hi - lo;
		v[0] = d == 0 ? 0 : hi == r ? 60 * fmodf((g - b) / d + 6, 6) :
		    hi == g ? 60 * ((b - r) / d + 2) : 60 * ((r - g) / d + 4);
		if (kind == KIND_HWB) {
			v[1] = lo * 100;
			v[2] = (1 - hi) * 100;
			return;
		}
		v[2] = (hi + lo) * 50;
		v[1] = d == 0 ? 0 : d / (1 - fabsf(hi + lo - 1)) * 100;
		return;
	case KIND_LAB:
	case KIND_LCH:
		r = gamma_off(r);
		g = gamma_off(g);
		b = gamma_off(b);
		x = (0.4360747f * r + 0.3850649f * g + 0.1430804f * b) /
		    0.9642f;			/* D50 */
		y = 0.2225045f * r + 0.7168786f * g + 0.0606169f * b;
		z = (0.0139322f * r + 0.0971045f * g + 0.7141733f * b) /
		    0.8251f;
#define BENT(v) ((v) > 0.008856f ? cbrtf(v) : (903.3f * (v) + 16) / 116)
		x = BENT(x);
		y = BENT(y);
		z = BENT(z);
#undef BENT
		v[0] = 116 * y - 16;
		v[1] = 500 * (x - y);
		v[2] = 200 * (y - z);
		break;
	case KIND_OKLAB:
	case KIND_OKLCH:
		to_oklab(c, v);
		break;
	}
	/* Hardly any color is none at all. */
	for (i = 1; i < 3; i++)
		if (fabsf(v[i]) < (kind < KIND_OKLAB ? 0.02f : 0.0001f))
			v[i] = 0;
	if (kind == KIND_LCH || kind == KIND_OKLCH) {
		float a = v[1], e = v[2];

		v[1] = hypotf(a, e);
		v[2] = atan2f(e, a) * 180 / (float)M_PI;
		if (v[2] < 0)
			v[2] += 360;
	}
}

static uint32_t hsl(float h, float s, float l, float alpha);

uint32_t
css_blend(int space, uint32_t a, uint32_t b, float share_a, float share_b)
{
	float aa = (float)(a >> 24) / 255 * share_a, ab = (float)(b >> 24) /
	    255 * share_b, all = aa + ab, v[3], w[3], r[3];
	bool longer;
	int i;

	if (all <= 0)
		return 0;
	if (space == MIX_IN_RGB) {
		for (i = 0; i < 3; i++)
			r[i] = ((float)(a >> (16 - 8 * i) & 255) * aa + (float)
			    (b >> (16 - 8 * i) & 255) * ab) / 255 / all;
		return rgb(r[0], r[1], r[2], all);
	}
	longer = space & MIX_LONGER;
	space &= ~MIX_LONGER;
	if (space == MIX_IN_HSL) {
		float x[4], y[4], by, share = ab / all;

		color_split(a, KIND_HSL, x);
		color_split(b, KIND_HSL, y);
		if (x[1] < 0.5f || a >> 24 == 0)
			x[0] = y[0];
		if (y[1] < 0.5f || b >> 24 == 0)
			y[0] = x[0];
		by = y[0] - x[0];
		if (longer ? by > 0 && by < 180 : by > 180)
			by -= 360;
		else if (longer ? by <= 0 && by > -180 : by < -180)
			by += 360;
		return hsl(x[0] + by * share_b / (share_a + share_b), (x[1] +
		    (y[1] - x[1]) * share) / 100, (x[2] + (y[2] - x[2]) *
		    share) / 100, all);
	}
	to_oklab(a, v);
	to_oklab(b, w);
	if (space == MIX_IN_OKLCH) {
		float ca = hypotf(v[1], v[2]), cb = hypotf(w[1], w[2]), ha =
		    atan2f(v[2], v[1]), hb = atan2f(w[2], w[1]), c, h, by;

		/* Gray has no direction of its own. */
		if (ca < 0.002f || a >> 24 == 0)
			ha = hb;
		if (cb < 0.002f || b >> 24 == 0)
			hb = ha;
		by = hb - ha;
		if (longer ? by > 0 && by < (float)M_PI : by > (float)M_PI)
			by -= 2 * (float)M_PI;
		else if (longer ? by <= 0 && by > -(float)M_PI : by <
		    -(float)M_PI)
			by += 2 * (float)M_PI;
		c = (ca * aa + cb * ab) / all;
		/* That one isn't made less by what's see-through. */
		h = ha + by * share_b / (share_a + share_b);
		return oklab((v[0] * aa + w[0] * ab) / all, c * cosf(h), c *
		    sinf(h), all);
	}
	for (i = 0; i < 3; i++)
		r[i] = (v[i] * aa + w[i] * ab) / all;
	return oklab(r[0], r[1], r[2], all);
}

static uint32_t
lab(float l, float a, float b, float alpha)
{
	float fy = (l + 16) / 116, fx = fy + a / 500, fz = fy - b / 200;
	float x = fx > 6.0f / 29 ? fx * fx * fx : (fx - 16.0f / 116) / 7.787f;
	float y = l > 8 ? fy * fy * fy : l / 903.3f;
	float z = fz > 6.0f / 29 ? fz * fz * fz : (fz - 16.0f / 116) / 7.787f;

	x *= 0.9642f;			/* D50 */
	z *= 0.8251f;
	return rgb(gamma_on(3.1341359f * x - 1.6172206f * y - 0.4906601f * z),
	    gamma_on(-0.9787684f * x + 1.9161415f * y + 0.0334540f * z),
	    gamma_on(0.0719453f * x - 0.2289914f * y + 1.4052427f * z), alpha);
}

static float
hue(float h, float s, float l, float n)
{
	float k = fmodf(n + h / 30, 12), a = s * fminf(l, 1 - l);

	return l - a * fmaxf(-1, fminf(fminf(k - 3, 9 - k), 1));
}

static uint32_t
hsl(float h, float s, float l, float alpha)
{
	h = fmodf(fmodf(h, 360) + 360, 360);
	return rgb(hue(h, s, l, 0), hue(h, s, l, 8), hue(h, s, l, 4), alpha);
}

static int color_numbers(struct span in, float *v, bool *pct);

/* rgb(from red r g calc(b + 10)): with the numbers instead of the names */
static bool
color_from(struct span in, uint32_t c, enum color_kind kind, struct buf *out)
{
	static const char *const names[] = { "rgb", "hsl", "hwb", "lab", "lch",
	    "lab", "lch" };
	const char *p = in.s, *end = p + in.n;
	float v[4];
	int i;

	color_split(c, kind, v);
	buf_add(out, "", 0);
	while (p < end) {
		size_t n = 0;

		while (p + n < end && is_alpha(p[n]))
			n++;
		if (n == 0) {
			if (is_digit(*p) || *p == '.')	/* and its unit */
				while (p + n + 1 < end && (is_digit(p[n + 1]) ||
				    p[n + 1] == '.' || is_alpha(p[n + 1])))
					n++;
			buf_add(out, p, n + 1);
			p += n + 1;
			continue;
		}
		for (i = 0; i < 3 && (n != 1 || lower(*p) !=
		    names[kind][i]); i++)
			;
		if (same_n(p, n, "alpha"))
			i = 3;
		else if (i == 3)
			i = -1;
		if (i >= 0)
			buf_printf(out, "%.5f", (double)v[i]);
		else
			buf_add(out, p, n);
		p += n;
	}
	return true;
}

/* color(display-p3 1 0 0): into sRGB, cut off where that has no such color */
static bool
color_named(struct span in, struct span space, uint32_t *out)
{
	/* From the linear numbers of each one, by way of XYZ */
	static const struct {
		const char *name;
		char bend;	/* how its numbers aren't linear */
		float m[9];
	} spaces[] = {
		{ "srgb", 's', { 1, 0, 0, 0, 1, 0, 0, 0, 1 } },
		{ "srgb-linear", 0, { 1, 0, 0, 0, 1, 0, 0, 0, 1 } },
		{ "display-p3", 's', { 1.2249402f, -0.2249402f, 0, -0.0420570f,
		    1.0420570f, 0, -0.0196376f, -0.0786361f, 1.0982737f } },
		{ "a98-rgb", 'a', { 1.3983558f, -0.3983558f, 0, 0, 1, 0, 0,
		    -0.0429290f, 1.0429290f } },
		{ "rec2020", 'r', { 1.6604910f, -0.5876411f, -0.0728499f,
		    -0.1245505f, 1.1328999f, -0.0083494f, -0.0181508f,
		    -0.1005789f, 1.1187297f } },
		{ "prophoto-rgb", 'p', { 2.0343682f, -0.7275761f, -0.3067921f,
		    -0.2288258f, 1.2317426f, -0.0029168f, -0.0085649f,
		    -0.1532727f, 1.1618376f } },
		{ "xyz", 0, { 3.2409699f, -1.5373832f, -0.4986108f,
		    -0.9692436f, 1.8759675f, 0.0415551f, 0.0556301f,
		    -0.2039770f, 1.0569715f } },
		{ "xyz-d65", 0, { 3.2409699f, -1.5373832f, -0.4986108f,
		    -0.9692436f, 1.8759675f, 0.0415551f, 0.0556301f,
		    -0.2039770f, 1.0569715f } },
		{ "xyz-d50", 0, { 3.1341359f, -1.6172206f, -0.4906601f,
		    -0.9787684f, 1.9161415f, 0.0334540f, 0.0719453f,
		    -0.2289914f, 1.4052427f } },
	};
	float v[5], r[3];
	bool pct[5];
	int i, k, n = color_numbers(in, v, pct);

	for (i = 0; i < COUNT(spaces) && !span_is(space, spaces[i].name); i++)
		;
	if (i == COUNT(spaces) || n < 3)
		return false;
	for (k = 0; k < 3; k++) {
		float a = pct[k] ? v[k] / 100 : v[k], b = fabsf(a);

		b = spaces[i].bend == 's' ? gamma_off(b) : spaces[i].bend ==
		    'a' ? powf(b, 563.0f / 256) : spaces[i].bend == 'r' ?
		    (b < 0.08124286f ? b / 4.5f : powf((b + 0.09929683f) /
		    1.09929683f, 1 / 0.45f)) : spaces[i].bend == 'p' ? (b <
		    16.0f / 512 ? b / 16 : powf(b, 1.8f)) : b;
		v[k] = a < 0 ? -b : b;
	}
	for (k = 0; k < 3; k++)
		r[k] = gamma_on(spaces[i].m[k * 3] * v[0] + spaces[i].m[k * 3 +
		    1] * v[1] + spaces[i].m[k * 3 + 2] * v[2]);
	*out = rgb(r[0], r[1], r[2], n < 4 ? 1 : pct[3] ? v[3] / 100 : v[3]);
	return true;
}

/* The numbers in rgb(1 2 3 / 50%) or rgba(1, 2, 3, .5) */
static int
color_numbers(struct span in, float *v, bool *pct)
{
	const char *p = in.s, *end = p + in.n;
	int n = 0;

	while (p < end && n < 5) {
		bool ok;

		while (p < end && (is_space(*p) || *p == ',' || *p == '/'))
			p++;
		if (p == end)
			break;
		pct[n] = false;
		if (starts(p, "none")) {
			v[n++] = 0;
			p += 4;
			continue;
		}
		if (is_alpha(*p)) {
			struct surround one = { 100, 100, 1, false, false };
			struct style st = { .font_size = 16 };
			struct value x;
			const char *q = css_scan(p, end, " ,/");

			if (!value_read(&st, &one, 16, (struct span){ p,
			    (size_t)(q - p) }, &x))
				return 0;
			v[n] = x.length ? x.l.pct : x.n;
			pct[n++] = x.length;
			p = q;
			continue;
		}
		v[n] = number(&p, end, &ok);
		if (!ok)
			return 0;
		if (p < end && *p == '%') {
			pct[n] = true;
			p++;
		} else if (starts(p, "turn"))
			v[n] *= 360;
		else if (starts(p, "rad"))
			v[n] *= 180 / (float)M_PI;
		while (p < end && is_alpha(*p))
			p++;
		n++;
	}
	return n;
}

static bool
color_read(struct span s, uint32_t current, bool dark, uint32_t *out, int deep)
{
	struct span in, one;
	float v[5];
	bool pct[5];
	int lo = 0, hi = COUNT(color_names) - 1, i, n;
	char name[32];

	if (s.n == 0 || deep > 4)
		return false;
	if (*s.s == '#') {
		uint32_t c = 0;

		for (i = 1; i < (int)s.n; i++) {
			if (hex_digit(s.s[i]) < 0)
				return false;
			c = c << 4 | (uint32_t)hex_digit(s.s[i]);
		}
		if (s.n == 4 || s.n == 5) {
			uint32_t w = 0;

			if (s.n == 4)
				c = c << 4 | 15;
			for (i = 12; i >= 0; i -= 4)
				w = w << 8 | (c >> i & 15) * 17;
			c = w;
		} else if (s.n == 7)
			c = c << 8 | 255;
		else if (s.n != 9)
			return false;
		*out = c >> 8 | c << 24;
		return true;
	}
	if (s.s[s.n - 1] == ')') {
		static const char *const kinds[] = { "rgb", "hsl", "hwb",
		    "lab", "lch", "oklab", "oklch" };
		const char *open = memchr(s.s, '(', s.n);
		size_t len = open != NULL ? (size_t)(open - s.s) : 0;

		if (len > 0 && starts(open + 1, "from ")) {
			struct buf b = { 0 };
			uint32_t c;
			bool ok;

			for (i = 0; i < COUNT(kinds) && !same_n(s.s, len,
			    kinds[i]); i++)
				;
			in = (struct span){ open + 6, s.n - len - 7 };
			if (!span_next(&in, &one, ' ') || !color_read(one,
			    current, dark, &c, deep + 1))
				return false;
			if (i == COUNT(kinds)) {	/* color(from ...) */
				struct span space;

				if (!same_n(s.s, len, "color") || !span_next(
				    &in, &space, ' '))
					return false;
				/* Only from sRGB into sRGB the names mean
				 * something here. */
				color_from(in, c, KIND_RGB, &b);
				ok = color_numbers((struct span){ b.p, b.n },
				    v, pct) >= 3 && span_is(space, "srgb");
				if (ok)
					*out = rgb(v[0] / 255, v[1] / 255,
					    v[2] / 255, 1);
				buf_free(&b);
				return ok;
			}
			buf_printf(&b, "%s(", kinds[i]);
			color_from(in, c, (enum color_kind)i, &b);
			buf_char(&b, ')');
			ok = color_read((struct span){ b.p, b.n }, current,
			    dark, out, deep + 1);
			buf_free(&b);
			/* Without a word about it, it's as much there as the
			 * one that it's from. */
			if (ok && memchr(in.s, '/', in.n) == NULL)
				*out = (*out & 0xffffff) | (c & 0xff000000);
			return ok;
		}
		if (span_call(s, "color", &in))
			return span_next(&in, &one, ' ') && color_named(in, one,
			    out);
		if (span_call(s, "contrast-color", &in)) {
			uint32_t c;
			float y;

			if (!color_read(in, current, dark, &c, deep + 1))
				return false;
			y = 0.2126f * gamma_off((float)(c >> 16 & 255) / 255) +
			    0.7152f * gamma_off((float)(c >> 8 & 255) / 255) +
			    0.0722f * gamma_off((float)(c & 255) / 255);
			*out = y > 0.179f ? 0xff000000 : 0xffffffff;
			return true;
		}
		if (span_call(s, "rgb", &in) || span_call(s, "rgba", &in)) {
			n = color_numbers(in, v, pct);
			if (n < 3)
				return false;
			for (i = 0; i < 3; i++)
				v[i] /= pct[i] ? 100 : 255;
			*out = rgb(v[0], v[1], v[2], n < 4 ? 1 : pct[3] ?
			    v[3] / 100 : v[3]);
			return true;
		}
		if (span_call(s, "hsl", &in) || span_call(s, "hsla", &in) ||
		    span_call(s, "hwb", &in)) {
			n = color_numbers(in, v, pct);
			if (n < 3)
				return false;
			v[0] = fmodf(fmodf(v[0], 360) + 360, 360);
			v[1] = fminf(fmaxf(v[1] / 100, 0), 1);
			v[2] = fminf(fmaxf(v[2] / 100, 0), 1);
			if (lower(s.s[1]) == 'w') {
				float w = v[1], b = v[2], c[3];

				if (w + b > 1) {
					w /= v[1] + v[2];
					b /= v[1] + v[2];
				}
				for (i = 0; i < 3; i++)
					c[i] = hue(v[0], 1, 0.5f, i == 0 ? 0 :
					    i == 1 ? 8 : 4) * (1 - w - b) + w;
				*out = rgb(c[0], c[1], c[2], n < 4 ? 1 :
				    pct[3] ? v[3] / 100 : v[3]);
				return true;
			}
			*out = rgb(hue(v[0], v[1], v[2], 0), hue(v[0], v[1],
			    v[2], 8), hue(v[0], v[1], v[2], 4), n < 4 ? 1 :
			    pct[3] ? v[3] / 100 : v[3]);
			return true;
		}
		if (span_call(s, "oklch", &in) || span_call(s, "oklab", &in) ||
		    span_call(s, "lch", &in) || span_call(s, "lab", &in)) {
			bool ok = lower(*s.s) == 'o', polar = lower(s.s[ok ?
			    3 : 1]) == 'c';
			float a, b, alpha;

			n = color_numbers(in, v, pct);
			if (n < 3)
				return false;
			if (ok && pct[0])
				v[0] /= 100;
			if (pct[1])
				v[1] *= ok ? 0.004f : polar ? 1.5f : 1.25f;
			if (pct[2] && !polar)
				v[2] *= ok ? 0.004f : 1.25f;
			a = polar ? v[1] * cosf(v[2] * (float)M_PI / 180) :
			    v[1];
			b = polar ? v[1] * sinf(v[2] * (float)M_PI / 180) :
			    v[2];
			alpha = n < 4 ? 1 : pct[3] ? v[3] / 100 : v[3];
			*out = ok ? oklab(v[0], a, b, alpha) : lab(v[0], a, b,
			    alpha);
			return true;
		}
		if (span_call(s, "light-dark", &in)) {
			if (!span_next(&in, &one, ','))
				return false;
			if (dark && !span_next(&in, &one, ','))
				return false;
			return color_read(one, current, dark, out, deep + 1);
		}
		if (span_call(s, "color-mix", &in)) {
			uint32_t c[2];
			float share[2] = { -1, -1 };
			struct span how;
			int space = MIX_IN_RGB;

			if (!span_next(&in, &how, ','))	/* in srgb */
				return false;
			while (span_next(&how, &one, ' '))
				space |= mix_space(one);
			for (i = 0; i < 2; i++) {
				struct span part, piece;
				bool any = false;

				if (!span_next(&in, &part, ','))
					return false;
				while (span_next(&part, &piece, ' ')) {
					const char *p = piece.s;
					bool ok;

					if (piece.s[piece.n - 1] == '%')
						share[i] = number(&p, p +
						    piece.n, &ok) / 100;
					else if (color_read(piece, current,
					    dark, &c[i], deep + 1))
						any = true;
				}
				if (!any)
					return false;
			}
			if (share[0] < 0)
				share[0] = share[1] < 0 ? 0.5f : 1 - share[1];
			if (share[1] < 0)
				share[1] = 1 - share[0];
			/* What's missing from 100 % is see-through. */
			if (share[0] + share[1] > 1) {
				share[0] /= share[0] + share[1];
				share[1] = 1 - share[0];
			}
			*out = css_blend(space, c[0], c[1], share[0], share[1]);
			return true;
		}
		return false;
	}
	if (s.n >= sizeof(name))
		return false;
	for (i = 0; i < (int)s.n; i++)
		name[i] = (char)lower(s.s[i]);
	name[i] = '\0';
	while (lo <= hi) {
		int mid = (lo + hi) / 2, c = strcmp(name,
		    color_names[mid].name);

		if (c == 0) {
			*out = 0xff000000 | color_names[mid].rgb;
			return true;
		}
		if (c < 0)
			hi = mid - 1;
		else
			lo = mid + 1;
	}
	if (strcmp(name, "transparent") == 0)
		*out = 0;
	else if (strcmp(name, "currentcolor") == 0)
		*out = current;
	else if (strcmp(name, "canvastext") == 0 ||
	    strcmp(name, "-field-text") == 0 ||
	    strcmp(name, "fieldtext") == 0 || strcmp(name, "buttontext") == 0)
		*out = dark ? 0xffe6e6e6 : 0xff000000;
	else if (strcmp(name, "canvas") == 0)
		*out = dark ? 0xff1c1c1e : 0xffffffff;
	else if (strcmp(name, "-field") == 0 || strcmp(name, "field") == 0)
		*out = dark ? 0xff2b2b2e : 0xffffffff;
	else if (strcmp(name, "-field-edge") == 0 ||
	    strcmp(name, "graytext") == 0)
		*out = dark ? 0xff6a6a6e : 0xff8a8a8e;
	else if (strcmp(name, "-button") == 0 ||
	    strcmp(name, "buttonface") == 0)
		*out = dark ? 0xff3b3b3f : 0xffececee;
	else if (strcmp(name, "-link") == 0 || strcmp(name, "linktext") == 0)
		*out = dark ? 0xff8ab4ff : 0xff1a4fc4;
	else if (strcmp(name, "-visited") == 0)
		*out = dark ? 0xffc9a4f5 : 0xff6b2fa0;
	else if (strcmp(name, "highlight") == 0 || strcmp(name,
	    "selecteditem") == 0 || strcmp(name, "accentcolor") == 0)
		*out = 0xff3b76d6;
	else if (strcmp(name, "highlighttext") == 0 || strcmp(name,
	    "selecteditemtext") == 0 || strcmp(name, "accentcolortext") == 0)
		*out = 0xffffffff;
	else if (strcmp(name, "mark") == 0)
		*out = 0xffffff00;
	else if (strcmp(name, "marktext") == 0)
		*out = 0xff000000;
	else if (strcmp(name, "buttonborder") == 0)
		*out = dark ? 0xff6a6a6e : 0xff8a8a8e;
	else if (strcmp(name, "visitedtext") == 0)
		*out = dark ? 0xffc9a4f5 : 0xff6b2fa0;
	else if (strcmp(name, "activetext") == 0)
		*out = 0xffe00000;
	else
		return false;
	return true;
}

bool
css_color(const struct style *st, struct span s, uint32_t *color)
{
	return color_read(s, st->color, last_around.dark, color, 0);
}

bool
css_color_plain(struct span s, uint32_t *color)
{
	return color_read(s, 0xff000000, false, color, 0);
}

/* "30% 20px", "top right" or "right 10px bottom 20%" */
static bool
place_in(const struct style *st, const struct surround *around, struct span v,
    struct len *x, struct len *y)
{
	const struct len end = { .pct = 100, .word = W_length };
	struct span one[4];
	struct len l;
	int n = 0, i;
	bool have_x = false;

	*x = *y = (struct len){ .pct = 50, .word = W_length };
	while (n < 4 && span_next(&v, &one[n], ' '))
		n++;
	for (i = 0; i < n; i++) {
		struct len *to = NULL;
		bool back = false;

		if (span_is(one[i], "left") || span_is(one[i], "right"))
			to = x;
		else if (span_is(one[i], "top") || span_is(one[i], "bottom"))
			to = y;
		if (to != NULL) {
			back = span_is(one[i], "right") || span_is(one[i],
			    "bottom");
			*to = back ? end : px(0);
			have_x = have_x || to == x;
			/* How far from there */
			if (n < 3 || i + 1 == n || !css_length_in(st, around,
			    one[i + 1], &l))
				continue;
			i++;
			if (back && l.op == 0)
				l = (struct len){ .px = -l.px, .pct = 100 -
				    l.pct, .word = W_length };
			*to = l;
		} else if (span_is(one[i], "center"))
			have_x = true;
		else if (css_length_in(st, around, one[i], &l)) {
			*(have_x || i > 0 ? y : x) = l;
			have_x = true;
		} else
			return false;
	}
	return n > 0;
}

/* What's before the colors. False if it's a color already */
static bool
gradient_start(const struct style *st, struct span v, struct gradient *g,
    bool old)
{
	struct surround a = { 100, 100, 1, false, false };
	struct span one, at = { v.s + v.n, 0 };
	struct value angle;
	struct len l;
	uint32_t color;
	bool any = false, first = true;
	int sizes = 0, by = old ? -1 : 1;

	while (span_next(&v, &one, ' ')) {
		if (first && css_color(st, one, &color))
			return false;
		first = false;
		any = true;
		if (span_is(one, "in")) {	/* a way to mix, like oklch */
			if (!span_next(&v, &one, ' '))
				break;
			g->space |= mix_space(one);
		} else if (span_is(one, "at")) {
			at = v;
			break;
		} else if (span_is(one, "longer"))
			g->space |= MIX_LONGER;
		else if (span_is(one, "from") || span_is(one, "to") ||
		    span_is(one, "shorter") || span_is(one, "hue"))
			continue;
		else if (!g->radial && span_is(one, "top"))
			g->to_y = -by;
		else if (!g->radial && span_is(one, "bottom"))
			g->to_y = by;
		else if (!g->radial && span_is(one, "left"))
			g->to_x = -by;
		else if (!g->radial && span_is(one, "right"))
			g->to_x = by;
		else if (!g->radial && value_read(st, &a, 16, one, &angle) &&
		    !angle.length)
			g->angle = old ? 90 - angle.n : angle.n;
		else if (span_is(one, "circle"))
			g->circle = true;
		else if (span_is(one, "farthest-corner") || span_is(one,
		    "cover"))
			g->up_to = UP_TO_FAR_CORNER;
		else if (span_is(one, "closest-corner"))
			g->up_to = UP_TO_NEAR_CORNER;
		else if (span_is(one, "farthest-side"))
			g->up_to = UP_TO_FAR_SIDE;
		else if (span_is(one, "closest-side") || span_is(one,
		    "contain"))
			g->up_to = UP_TO_NEAR_SIDE;
		else if (span_is(one, "hue") || span_is(one, "shorter"))
			continue;
		else if (g->radial && css_length(st, one, &l)) {
			g->up_to = UP_TO_THIS;
			*(sizes++ == 0 ? &g->w : &g->h) = l;
		} else if (old && g->radial) {
			/* It says where first, without an "at". */
			at = (struct span){ one.s, (size_t)(v.s + v.n -
			    one.s) };
			break;
		}
	}
	if (sizes == 1) {
		g->circle = true;
		g->h = g->w;
	}
	if (at.n > 0)
		place_in(st, &last_around, at, &g->x, &g->y);
	if (!g->radial && !g->conic && (g->to_x != 0) != (g->to_y != 0)) {
		g->angle = g->to_y < 0 ? 0 : g->to_x > 0 ? 90 : g->to_y > 0 ?
		    180 : 270;
		g->to_x = g->to_y = 0;
	}
	return any;
}

/* Where a color is. All around is 100 %. */
static bool
stop_read(const struct style *st, const struct gradient *g, struct span s,
    struct len *l)
{
	struct value v;

	if (!g->conic || s.s[s.n - 1] == '%')
		return css_length(st, s, l);
	if (!value_read(st, &last_around, root_size, s, &v))
		return false;
	*l = v.length ? v.l : (struct len){ .pct = v.n / 3.6f, .word =
	    W_length };
	return true;
}

bool
css_gradient(const struct style *st, struct span s, struct gradient *g)
{
	struct span in, piece, one;
	bool first = true, old = false;

	memset(g, 0, sizeof(*g));
	g->x = g->y = (struct len){ .pct = 50, .word = W_length };
	if (starts(s.s, "-webkit-") && s.n > 8) {
		s.s += 8;
		s.n -= 8;
		old = true;
	}
	if (starts(s.s, "repeating-") && s.n > 10) {
		g->again = true;
		s.s += 10;
		s.n -= 10;
	}
	if (span_call(s, "radial-gradient", &in))
		g->radial = true;
	else if (span_call(s, "conic-gradient", &in))
		g->conic = true;
	else if (span_call(s, "linear-gradient", &in))
		g->angle = 180;
	else
		return false;
	while (span_next(&in, &piece, ',') && g->n < COUNT(g->stop)) {
		struct span rest = piece;
		struct len l;
		uint32_t color;
		int marks = 0;

		if (first) {
			first = false;
			if (gradient_start(st, piece, g, old))
				continue;
		}
		if (!span_next(&rest, &one, ' '))
			continue;
		if (!css_color(st, one, &color)) {
			if (g->n > 0 && stop_read(st, g, one, &l)) {
				g->stop[g->n].hint = true;
				g->stop[g->n++].at = l;
			}
			continue;
		}
		while (span_next(&rest, &one, ' ') && marks < 2 &&
		    g->n < COUNT(g->stop)) {
			if (!stop_read(st, g, one, &l))
				break;
			g->stop[g->n].color = color;
			g->stop[g->n++].at = l;
			marks++;
		}
		if (marks == 0) {
			g->stop[g->n].color = color;
			g->stop[g->n++].at = word_len(W_auto);
		}
	}
	while (g->n > 0 && g->stop[g->n - 1].hint)
		g->n--;
	return g->n > 0;
}

/* ---- Properties ---- */

enum kind { K_WORD, K_LEN, K_COLOR, K_NUMBER, K_INT, K_TEXT, K_CALL,
    K_HINT };

struct prop {
	const char *name;
	enum kind kind;
	size_t at, size;
	bool handed_down;	/* from the parent, if nothing is said */
	/* The words that it takes; or for K_CALL, what it's made of */
	const char *words;
	bool (*call)(struct ctx *c, const struct prop *p, struct span v);
	bool early;		/* others depend on it */
};

static bool set(struct ctx *c, int prop, struct span v);
static const char *keep(struct ctx *c, struct span v);
static bool place_read(struct ctx *c, struct span v, struct len *x,
    struct len *y);

/* Is it one of these words? */
static bool
in_list(struct span s, const char *words)
{
	struct span all = span_of(words), one;

	while (span_next(&all, &one, ' '))
		if (one.n == s.n && strncasecmp(one.s, s.s, s.n) == 0)
			return true;
	return false;
}

/* Set the i-th of the properties that this one is made of. */
static bool
set_part(struct ctx *c, const struct prop *p, int i, struct span v)
{
	struct span all = span_of(p->words), one;

	do
		if (!span_next(&all, &one, ' '))
			return false;
	while (i-- > 0);
	return set(c, css_property(intern(one.s, one.n)), v);
}

/* 1 to 4 values for the top, right, bottom and left */
static bool
call_sides(struct ctx *c, const struct prop *p, struct span v)
{
	struct span s[4];
	int n = 0;
	bool ok = true;

	while (n < 4 && span_next(&v, &s[n], ' '))
		n++;
	if (n == 0)
		return false;
	if (n < 2)
		s[1] = s[0];
	if (n < 3)
		s[2] = s[0];
	if (n < 4)
		s[3] = s[1];
	for (n = 0; n < 4; n++)
		ok = set_part(c, p, n, s[n]) && ok;
	return ok;
}

static bool
call_pair(struct ctx *c, const struct prop *p, struct span v)
{
	struct span a, b;

	if (!span_next(&v, &a, ' '))
		return false;
	if (!span_next(&v, &b, ' '))
		b = a;
	return (int)set_part(c, p, 0, a) + set_part(c, p, 1, b) > 0;
}

/* The same value for all, for other names of a property */
static bool
call_same(struct ctx *c, const struct prop *p, struct span v)
{
	int i;

	for (i = 0; set_part(c, p, i, v); i++)
		;
	return i > 0;
}

static bool
call_radius(struct ctx *c, const struct prop *p, struct span v)
{
	/* After the slash there's how high they are, if they aren't circles. */
	const char *end = v.s + v.n, *slash = css_scan(v.s, end, "/");
	struct len *l = c->st->radius_down;
	int n = 0;

	v.n = (size_t)(slash - v.s);
	c->st->ovals = false;
	if (!call_sides(c, p, v))
		return false;
	if (slash == end)
		return true;
	v = (struct span){ slash + 1, (size_t)(end - slash - 1) };
	for (struct span one; n < 4 && span_next(&v, &one, ' '); n++)
		if (!css_length_in(c->st, c->around, one, &l[n]))
			return false;
	if (n == 0)
		return false;
	if (n < 2)
		l[1] = l[0];
	if (n < 3)
		l[2] = l[0];
	if (n < 4)
		l[3] = l[1];
	c->st->ovals = true;
	return true;
}

static bool
width_word(struct span s, struct len *l, float zoom)
{
	if (span_is(s, "thin"))
		*l = px(zoom);
	else if (span_is(s, "medium"))
		*l = px(3 * zoom);
	else if (span_is(s, "thick"))
		*l = px(5 * zoom);
	else
		return false;
	return true;
}

int
word_find(struct span s, const char *words)
{
	struct span all = span_of(words), one;
	int i;

	while (span_next(&all, &one, ' ')) {
		if (one.n != s.n || !same_n(s.s, s.n, intern(one.s, one.n)))
			continue;
		for (i = 0; i < W_COUNT; i++)
			if (same_n(one.s, one.n, word_text[i]))
				return i;
	}
	return -1;
}

static const char border_words[] = "none hidden solid dashed dotted double "
    "groove ridge inset outset";

/* border: 1px solid red, for the sides whose numbers are in words */
static bool
call_border(struct ctx *c, const struct prop *p, struct span v)
{
	struct len width = px(3 * c->around->zoom);
	uint32_t color = COLOR_CURRENT;
	int style = W_none;
	const char *side;
	struct span s;

	while (span_next(&v, &s, ' ')) {
		int w = word_find(s, border_words);

		if (w >= 0)
			style = w;
		else if (!width_word(s, &width, c->around->zoom) &&
		    !css_length_in(c->st, c->around, s, &width) &&
		    !color_read(s, COLOR_CURRENT, c->dark, &color, 0))
			return false;
	}
	for (side = p->words; *side != '\0'; side++) {
		int i = *side - '0';

		c->st->border_width[i] = fmaxf(width.px, 0);
		c->st->border_style[i] = (uint8_t)style;
		c->st->border_color[i] = color;
	}
	return true;
}

/* words: which part of it, or NULL */
static bool
call_outline(struct ctx *c, const struct prop *p, struct span v)
{
	struct style *st = c->st;
	struct len l;
	struct span s;
	char part = p->words != NULL ? *p->words : 'a';

	if (part == 'a') {
		st->outline_width = 3 * c->around->zoom;
		st->outline_style = W_none;
		st->outline_color = COLOR_CURRENT;
	}
	while (span_next(&v, &s, ' ')) {
		int w = word_find(s, border_words);

		if (part == 'o') {
			if (!css_length_in(st, c->around, s, &l))
				return false;
			st->outline_off = l.px;
		} else if ((part == 'a' || part == 's') && (w >= 0 ||
		    span_is(s, "auto")))
			st->outline_style = w >= 0 ? (uint8_t)w : W_solid;
		else if ((part == 'a' || part == 'w') && (width_word(s, &l,
		    c->around->zoom) || css_length_in(st, c->around, s, &l)))
			st->outline_width = fmaxf(l.px, 0);
		else if ((part != 'a' && part != 'c') || !color_read(s,
		    COLOR_CURRENT, c->dark, &st->outline_color, 0))
			return false;
	}
	st->outline_said = true;
	return true;
}

static bool
call_border_width(struct ctx *c, const struct prop *p, struct span v)
{
	struct len l;

	if (!width_word(v, &l, c->around->zoom) &&
	    (!css_length_in(c->st, c->around, v, &l) || l.px < 0))
		return false;
	c->st->border_width[*p->words - '0'] = l.px;
	return true;
}

static bool
call_font_size(struct ctx *c, const struct prop *p, struct span v)
{
	static const struct { const char *name; float px; } sizes[] = {
		{ "xx-small", 9 }, { "x-small", 10 }, { "small", 13 },
		{ "medium", 16 }, { "large", 18 }, { "x-large", 24 },
		{ "xx-large", 32 }, { "xxx-large", 48 },
	};
	float size = c->parent->font_size;
	struct value x;
	int i;

	(void)p;
	for (i = 0; i < COUNT(sizes); i++)
		if (span_is(v, sizes[i].name)) {
			c->st->font_size = sizes[i].px * c->around->zoom;
			return true;
		}
	if (span_is(v, "smaller"))
		c->st->font_size = size / 1.2f;
	else if (span_is(v, "larger"))
		c->st->font_size = size * 1.2f;
	else {
		const struct style *em = c->parent;
		struct style own;

		/* An em is the parent's size here. */
		if (c->st->in_w != em->in_w || c->st->in_h != em->in_h) {
			own = *em;
			own.in_w = c->st->in_w;
			own.in_h = c->st->in_h;
			em = &own;
		}
		if (!value_read(em, c->around, c->root_size, v, &x) ||
		    (!x.length && x.n != 0))
			return false;
		c->st->font_size = x.length ? len_px(x.l, size) : 0;
	}
	c->st->font_size = fminf(fmaxf(c->st->font_size, 0), 1000);
	return true;
}

static bool
call_font_weight(struct ctx *c, const struct prop *p, struct span v)
{
	int was = c->parent->weight, w;

	(void)p;
	if (span_is(v, "bold"))
		w = 700;
	else if (span_is(v, "normal"))
		w = 400;
	else if (span_is(v, "bolder"))
		w = was < 350 ? 400 : was < 550 ? 700 : 900;
	else if (span_is(v, "lighter"))
		w = was < 550 ? 100 : was < 750 ? 400 : 700;
	else if (v.n > 0 && v.n < 9 && is_digit(*v.s))
		w = atoi(v.s);
	else
		return false;
	if (w < 1 || w > 1000)
		return false;
	c->st->weight = w;
	c->st->bold = w >= 600;
	return true;
}

static bool
call_font_style(struct ctx *c, const struct prop *p, struct span v)
{
	(void)p;
	if (span_is(v, "normal"))
		c->st->italic = false;
	else if (starts(v.s, "italic") || starts(v.s, "oblique"))
		c->st->italic = true;
	else
		return false;
	return true;
}

static bool
call_font_family(struct ctx *c, const struct prop *p, struct span v)
{
	static const char *const fixed[] = { "mono", "courier", "consolas",
	    "menlo", "monaco", "terminal", "source code", "fira code",
	    "cascadia code" };
	static const char *const pictures[] = { "material icons",
	    "material symbols", "google symbols", "google material icons",
	    "luminous symbols",
	    "fontawesome", "font awesome", "icomoon",
	    "glyphicons", "dashicons", "eicons" };
	struct span one;
	bool first = true;
	int i;

	(void)p;
	c->st->mono = false;
	c->st->icons = false;
	c->st->family = text_in(c, v.s, v.n);
	while (span_next(&v, &one, ',')) {
		char *name = css_string(one);
		bool known = same(name, "sans-serif") || same(name, "serif") ||
		    same(name, "system-ui") || starts(name, "arial") ||
		    starts(name, "helvetica") || starts(name, "times");

		for (i = 0; i < COUNT(fixed); i++)
			if (find_in(name, fixed[i]) != NULL) {
				c->st->mono = true;
				known = true;
			}
		for (i = 0; first && i < COUNT(pictures); i++)
			if (starts(name, pictures[i]))
				c->st->icons = known = true;
		free(name);
		first = false;
		if (known)
			break;
	}
	return true;
}

static bool
call_line_height(struct ctx *c, const struct prop *p, struct span v)
{
	struct value x;

	(void)p;
	if (span_is(v, "normal")) {
		c->st->line_height = word_len(W_normal);
		return true;
	}
	if (!value_read(c->st, c->around, c->root_size, v, &x))
		return false;
	if (!x.length) {
		/* Times the size of the letters, wherever that is */
		if (x.n < 0)
			return false;
		c->st->line_height = (struct len){ .px = x.n, .word = W_auto };
	} else
		c->st->line_height = px(len_px(x.l, c->st->font_size));
	return true;
}

/* font: italic bold 12px/1.5 Arial, sans-serif */
static bool
call_font(struct ctx *c, const struct prop *p, struct span v)
{
	struct style was = *c->st;
	struct span one;

	(void)p;
	c->st->bold = c->st->italic = false;
	c->st->weight = 400;
	c->st->line_height = word_len(W_normal);
	while (span_next(&v, &one, ' ')) {
		const char *slash;
		struct span size, high = { 0 };

		if (span_is(one, "normal") || span_is(one, "small-caps"))
			continue;
		if (call_font_style(c, NULL, one) || (one.n <= 6 &&
		    !(one.n > 3 && is_digit(*one.s)) &&
		    call_font_weight(c, NULL, one)) || (one.n == 3 &&
		    is_digit(one.s[2]) && call_font_weight(c, NULL, one)))
			continue;
		slash = css_scan(one.s, one.s + one.n, "/");
		size = (struct span){ one.s, (size_t)(slash - one.s) };
		if (!call_font_size(c, NULL, size)) {
			*c->st = was;
			return false;
		}
		if (slash < one.s + one.n) {
			high = (struct span){ slash + 1, one.n - size.n - 1 };
			if (high.n == 0)
				span_next(&v, &high, ' ');
		} else {
			struct span peek = v;

			if (span_next(&peek, &one, ' ') && *one.s == '/') {
				v = peek;
				high = (struct span){ one.s + 1, one.n - 1 };
				if (high.n == 0)
					span_next(&v, &high, ' ');
			}
		}
		if (high.n > 0)
			call_line_height(c, NULL, high);
		return call_font_family(c, NULL, v);
	}
	*c->st = was;
	return false;		/* like "menu" */
}

static bool set(struct ctx *c, int prop, struct span v);

static bool
call_deco(struct ctx *c, const struct prop *p, struct span v)
{
	struct span one;
	uint8_t deco = 0, way = W_solid;
	uint32_t color = COLOR_CURRENT;
	struct len thick = word_len(W_auto);
	int w;

	(void)p;
	while (span_next(&v, &one, ' ')) {
		w = word_find(one, "solid double dotted dashed wavy");
		if (w >= 0) {
			way = (uint8_t)w;
			continue;
		}
		if (is_digit(*one.s) || *one.s == '.') {
			set(c, css_property(intern("text-decoration-thickness",
			    25)), one);
			thick = c->st->deco_thick;
			continue;
		}
		if (span_is(one, "underline"))
			deco |= DECO_UNDER;
		else if (span_is(one, "overline"))
			deco |= DECO_OVER;
		else if (span_is(one, "line-through"))
			deco |= DECO_THROUGH;
		else
			color_read(one, COLOR_CURRENT, c->dark, &color, 0);
	}
	c->st->deco = deco;
	if (p->name[15] == '-')		/* only the line */
		return true;
	c->st->deco_color = color;
	c->st->deco_style = way;
	c->st->deco_thick = thick;
	return true;
}

static bool
call_valign(struct ctx *c, const struct prop *p, struct span v)
{
	int w = word_find(v, "baseline sub super top bottom middle text-top "
	    "text-bottom");
	struct value x;

	(void)p;
	if (w >= 0) {
		c->st->valign = (uint8_t)w;
		return true;
	}
	if (!value_read(c->st, c->around, c->root_size, v, &x) ||
	    (!x.length && x.n != 0))
		return false;
	c->st->valign = W_length;
	c->st->valign_by = x.length ? x.l : px(0);
	return true;
}

static bool
call_z(struct ctx *c, const struct prop *p, struct span v)
{
	struct value x;

	(void)p;
	c->st->z_auto = span_is(v, "auto");
	c->st->z = 0;
	if (c->st->z_auto)
		return true;
	if (!value_read(c->st, c->around, c->root_size, v, &x) || x.length)
		return false;
	c->st->z = (int)fmaxf(fminf(x.n, 2e9f), -2e9f);
	return true;
}

static bool
call_flex(struct ctx *c, const struct prop *p, struct span v)
{
	struct span one;
	struct value x;
	int numbers = 0;

	(void)p;
	if (span_is(v, "none")) {
		c->st->grow = c->st->shrink = 0;
		c->st->basis = word_len(W_auto);
		return true;
	}
	c->st->grow = 1;
	c->st->shrink = 1;
	c->st->basis = px(0);
	if (span_is(v, "auto")) {
		c->st->basis = word_len(W_auto);
		return true;
	}
	if (span_is(v, "initial"))
		c->st->grow = 0;
	while (span_next(&v, &one, ' ')) {
		if (span_is(one, "auto") || span_is(one, "content") ||
		    span_is(one, "max-content") || span_is(one, "min-content"))
			c->st->basis = word_len(W_auto);
		else if (value_read(c->st, c->around, c->root_size, one, &x)) {
			if (x.length || numbers == 2)
				c->st->basis = x.length ? x.l : px(0);
			else if (numbers++ == 0)
				c->st->grow = fmaxf(x.n, 0);
			else
				c->st->shrink = fmaxf(x.n, 0);
		}
	}
	return true;
}

static bool
call_flex_flow(struct ctx *c, const struct prop *p, struct span v)
{
	struct span one;

	while (span_next(&v, &one, ' '))
		if (!set_part(c, p, 0, one) && !set_part(c, p, 1, one))
			return false;
	return true;
}

static bool
call_list(struct ctx *c, const struct prop *p, struct span v)
{
	struct span one;

	while (span_next(&v, &one, ' '))
		if (!set_part(c, p, 0, one))
			set_part(c, p, 1, one);
	return true;
}

static const char *
keep(struct ctx *c, struct span v)
{
	return text_in(c, v.s, v.n);
}

/* An address is about where the style sheet is, not the page. */
static const char *
keep_image(struct ctx *c, struct span v)
{
	char *link = css_url(v), *url;
	const char *r = NULL;

	if (link == NULL)
		return keep(c, v);
	url = c->base != NULL ? url_join(c->base, link) : NULL;
	if (url != NULL) {
		char *whole = xprintf("url(\"%s\")", url);

		r = keep(c, span_of(whole));
		free(whole);
	}
	free(url);
	free(link);
	return r;
}

/* A list of images, with whole addresses. */
static bool
call_bg_image(struct ctx *c, const struct prop *p, struct span v)
{
	const char **to = (const char **)((char *)c->st + p->at);
	struct buf b = { 0 };
	struct span one;

	*to = NULL;
	if (span_is(v, "none"))
		return true;
	while (span_next(&v, &one, ',')) {
		const char *image = keep_image(c, one);

		if (b.n > 0)
			buf_str(&b, ",");
		buf_str(&b, image != NULL ? image : "none");
	}
	if (b.n > 0)
		*to = text_in(c, b.p, b.n);
	buf_free(&b);
	return true;
}

static bool
place_read(struct ctx *c, struct span v, struct len *x, struct len *y)
{
	return place_in(c->st, c->around, v, x, y);
}

static void
size_read(struct ctx *c, struct span v, struct back *k)
{
	struct span a;

	k->size = W_auto;
	k->w = k->h = word_len(W_auto);
	if (span_is(v, "cover") || span_is(v, "contain")) {
		k->size = span_is(v, "cover") ? W_cover : W_contain;
		return;
	}
	if (span_next(&v, &a, ' ') && !span_is(a, "auto"))
		css_length_in(c->st, c->around, a, &k->w);
	if (span_next(&v, &a, ' ') && !span_is(a, "auto"))
		css_length_in(c->st, c->around, a, &k->h);
}

static uint8_t
repeat_read(struct span v)
{
	struct span a;
	int w;

	if (span_is(v, "repeat no-repeat"))
		return W_repeat_x;
	if (span_is(v, "no-repeat repeat"))
		return W_repeat_y;
	span_next(&v, &a, ' ');
	w = word_find(a, "repeat repeat-x repeat-y no-repeat");
	return w < 0 ? W_repeat : (uint8_t)w;
}

/* The i-th of a list, which begins again if it's too short */
static struct span
list_at(const char *list, int i)
{
	struct span all = { list, strlen(list) }, one = { "", 0 };
	int n = 0;

	while (span_next(&all, &one, ','))
		if (n++ == i)
			return one;
	if (n < 2)
		return one;
	all = (struct span){ list, strlen(list) };
	for (i %= n; i >= 0 && span_next(&all, &one, ','); i--)
		;
	return one;
}

static uint8_t
box_named(struct span s, enum word other)
{
	return span_is(s, "content-box") ? W_content_box : span_is(s,
	    "padding-box") ? W_padding_box : span_is(s, "border-box") ?
	    W_border_box : (uint8_t)other;
}

static const struct back *
back_list(struct ctx *c, const char *image, const char *place,
    const char *sizes, const char *repeats, const char *clips,
    const char *origins, const char *stills, int *count)
{
	struct span all, one;
	struct back *k;
	int n = 0;

	*count = 0;
	if (image == NULL)
		return NULL;
	all = (struct span){ image, strlen(image) };
	while (n < 32 && span_next(&all, &one, ','))
		n++;
	k = arena_get(c->a, sizeof(*k) * (size_t)n);
	all = (struct span){ image, strlen(image) };
	while (*count < n && span_next(&all, &one, ',')) {
		int i = (*count)++;

		k[i].image = span_is(one, "none") ? NULL : keep(c, one);
		k[i].x = k[i].y = px(0);
		if (place != NULL)
			place_read(c, list_at(place, i), &k[i].x, &k[i].y);
		size_read(c, sizes != NULL ? list_at(sizes, i) :
		    span_of("auto"), &k[i]);
		k[i].repeat = repeats != NULL ? repeat_read(list_at(repeats,
		    i)) : W_repeat;
		one = clips != NULL ? list_at(clips, i) : span_of("");
		k[i].clip = box_named(one, W_border_box);
		k[i].origin = box_named(origins != NULL ? list_at(origins, i) :
		    span_of(""), W_padding_box);
		k[i].still = stills != NULL && span_is(list_at(stills, i),
		    "fixed");
	}
	return pooled(c->pool, c->a, k, sizeof(*k) * (size_t)n, false);
}

/* Put the lists together, once the size of the letters is known. */
static void
backs(struct ctx *c)
{
	struct style *st = c->st;

	st->back = back_list(c, st->bg_image, st->bg_place, st->bg_sizes,
	    st->bg_repeats, st->bg_clips, st->bg_origins, st->bg_stills,
	    &st->nback);
	/* The color's is that of the last one. */
	st->bg_clip = W_border_box;
	if (st->bg_clips != NULL)
		st->bg_clip = find_in(st->bg_clips, "text") != NULL ? W_text :
		    box_named(list_at(st->bg_clips, st->nback > 0 ? st->nback -
		    1 : 0), W_border_box);
	st->mask = back_list(c, st->mask_image, st->mask_place,
	    st->mask_sizes, st->mask_repeats, st->mask_clips, NULL, NULL,
	    &st->nmask);
}

/* url(...) or some-gradient(...) */
static bool
is_image(struct span s)
{
	size_t n = (size_t)(css_scan(s.s, s.s + s.n, "(") - s.s);

	return n < s.n && (same_n(s.s, n, "url") || (n > 9 &&
	    same_n(s.s + n - 9, 9, "-gradient")));
}

/* background and mask */
static bool
call_background(struct ctx *c, const struct prop *p, struct span v)
{
	struct buf image = { 0 }, place = { 0 }, size = { 0 }, repeat = { 0 },
	    clip = { 0 }, origin = { 0 }, still = { 0 };
	struct span layer, one;
	bool any = false, clips = false, mask = p->words == NULL && strstr(p->name, "mask") !=
	    NULL;
	const char *with = NULL;

	if (mask)
		c->st->mask_image = c->st->mask_place = c->st->mask_sizes =
		    c->st->mask_repeats = c->st->mask_clips =
		    c->st->mask_with = NULL;
	else {
		c->st->bg = 0;
		c->st->bg_image = c->st->bg_place = c->st->bg_sizes =
		    c->st->bg_repeats = c->st->bg_clips = c->st->bg_origins =
		    c->st->bg_stills = NULL;
	}
	buf_add(&place, "", 0);
	buf_add(&size, "", 0);
	buf_add(&repeat, "", 0);
	while (span_next(&v, &layer, ',')) {
		bool sized = false, has = false, placed = false, told = false,
		    cut = false, fixed = false;
		size_t clip_at;

		if (image.n > 0) {
			buf_char(&image, ',');
			buf_char(&place, ',');
			buf_char(&size, ',');
			buf_char(&repeat, ',');
			buf_char(&clip, ',');
			buf_char(&origin, ',');
			buf_char(&still, ',');
		}
		clip_at = clip.n;
		while (span_next(&layer, &one, ' ')) {
			const char *slash;
			uint32_t color;

			if (is_image(one)) {
				const char *t = keep_image(c, one);

				buf_str(&image, t != NULL ? t : "none");
				has = any = true;
				continue;
			}
			if (word_find(one, "repeat repeat-x repeat-y "
			    "no-repeat") >= 0) {
				buf_add(&repeat, one.s, one.n);
				buf_char(&repeat, ' ');
				told = true;
				continue;
			}
			if (mask && word_find(one, "add subtract intersect "
			    "exclude") >= 0) {
				with = with != NULL ? with : keep(c, one);
				continue;
			}
			if (mask && word_find(one, "alpha luminance "
			    "match-source no-clip") >= 0)
				continue;
			if (mask && word_find(one, "padding-box content-box")
			    >= 0) {
				if (!cut)
					buf_add(&clip, one.s, one.n);
				cut = true;
				continue;
			}
			if (!mask && word_find(one, "padding-box content-box "
			    "border-box text") >= 0) {
				/* One is for both, or origin and clip. */
				if (!cut)
					buf_add(&origin, one.s, one.n);
				else
					clip.n = clip_at;
				buf_add(&clip, one.s, one.n);
				cut = true;
				continue;
			}
			if (!mask && span_is(one, "fixed")) {
				buf_str(&still, "fixed");
				fixed = true;
				continue;
			}
			if (span_is(one, "none") || span_is(one, "scroll") ||
			    span_is(one, "local") || span_is(one,
			    "border-box"))
				continue;
			if (!mask && color_read(one, COLOR_CURRENT, c->dark,
			    &color, 0)) {
				c->st->bg = color;
				continue;
			}
			slash = css_scan(one.s, one.s + one.n, "/");
			if (!sized && slash > one.s) {
				buf_add(&place, one.s, (size_t)(slash -
				    one.s));
				buf_char(&place, ' ');
				placed = true;
			} else if (sized) {
				buf_add(&size, one.s, one.n);
				buf_char(&size, ' ');
			}
			if (!sized && slash < one.s + one.n) {
				sized = true;
				buf_add(&size, slash + 1, one.n - (size_t)(
				    slash - one.s) - 1);
				buf_char(&size, ' ');
			}
		}
		if (!has)
			buf_str(&image, "none");
		if (!placed)
			buf_str(&place, "0 0");
		if (!sized)
			buf_str(&size, "auto");
		if (!told)
			buf_str(&repeat, "repeat");
		if (!cut) {
			buf_str(&clip, "border-box");
			buf_str(&origin, "padding-box");
		}
		clips = clips || cut;
		if (!fixed)
			buf_str(&still, "scroll");
	}
	if (any && mask) {
		c->st->mask_image = text_in(c, image.p, image.n);
		c->st->mask_place = text_in(c, place.p, place.n);
		c->st->mask_sizes = text_in(c, size.p, size.n);
		c->st->mask_repeats = text_in(c, repeat.p, repeat.n);
		c->st->mask_clips = text_in(c, clip.p, clip.n);
		c->st->mask_with = with;
	} else if (any) {
		c->st->bg_image = text_in(c, image.p, image.n);
		c->st->bg_place = text_in(c, place.p, place.n);
		c->st->bg_sizes = text_in(c, size.p, size.n);
		c->st->bg_repeats = text_in(c, repeat.p, repeat.n);
		c->st->bg_stills = text_in(c, still.p, still.n);
	}
	if (!mask && clips) {
		c->st->bg_clips = text_in(c, clip.p, clip.n);
		c->st->bg_origins = text_in(c, origin.p, origin.n);
	}
	buf_free(&origin);
	buf_free(&still);
	buf_free(&image);
	buf_free(&place);
	buf_free(&size);
	buf_free(&repeat);
	buf_free(&clip);
	return true;
}

static const struct shadows *
shadows_of(const struct prop *p, const struct style *st)
{
	return *(const struct shadows *const *)((const char *)st + p->at);
}

static struct shadows *
shadows_new(struct arena *a, int n)
{
	struct shadows *s = arena_get(a, sizeof(*s) + sizeof(s->s[0]) *
	    (size_t)n);

	s->n = n;
	return s;
}

/* box-shadow and text-shadow */
static bool
call_shadow(struct ctx *c, const struct prop *p, struct span v)
{
	struct span all = v, one, piece;
	struct shadows *s;
	const struct shadows **to = (const struct shadows **)((char *)c->st +
	    p->at);
	int n = 0;

	if (span_is(v, "none")) {
		*to = NULL;
		return true;
	}
	while (span_next(&all, &one, ','))
		n++;
	if (n == 0 || n > 200)
		return false;
	s = shadows_new(c->a, n);
	for (n = 0; span_next(&v, &one, ','); n++) {
		float x[4] = { 0 };
		struct shadow *k = &s->s[n];
		struct len l;
		int i = 0;

		k->color = COLOR_CURRENT;
		while (span_next(&one, &piece, ' ')) {
			if (span_is(piece, "inset") && !p->handed_down)
				k->inside = true;
			else if (i < 4 && css_length_in(c->st, c->around,
			    piece, &l))
				x[i++] = l.px;
			else if (!color_read(piece, COLOR_CURRENT, c->dark,
			    &k->color, 0))
				return false;
		}
		if (i < 2 || (p->handed_down && i > 3) || x[2] < 0)
			return false;
		k->x = x[0];
		k->y = x[1];
		k->blur = fminf(x[2], 300);
		k->spread = x[3];
	}
	*to = pooled(c->pool, c->a, s, sizeof(*s) + sizeof(s->s[0]) *
	    (size_t)s->n, false);
	return true;
}

static bool
call_ratio(struct ctx *c, const struct prop *p, struct span v)
{
	const char *q = v.s, *end = v.s + v.n;
	bool ok;
	float a, b = 1;

	(void)p;
	if (starts(q, "auto"))
		q += 4;
	while (q < end && is_space(*q))
		q++;
	if (q >= end) {
		c->st->ratio = 0;
		return true;
	}
	a = number(&q, end, &ok);
	if (!ok)
		return false;
	while (q < end && (is_space(*q) || *q == '/'))
		q++;
	if (q < end)
		b = number(&q, end, &ok);
	if (!ok || a <= 0 || b <= 0)
		return false;
	c->st->ratio = a / b;
	return true;
}

/* If it only moves things, that's simple. */
static bool
call_transform(struct ctx *c, const struct prop *p, struct span v)
{
	struct span all = v, in, one, s;
	struct style *st = c->st;
	struct len x, y, z;

	(void)p;
	st->move_x = st->move_y = px(0);
	st->turns = false;
	st->transform = NULL;
	if (span_is(v, "none"))
		return true;
	while (span_next(&v, &s, ' ')) {
		x = y = px(0);
		if (span_call(s, "translate", &in) ||
		    span_call(s, "translate3d", &in)) {
			if (span_next(&in, &one, ','))
				css_length_in(st, c->around, one, &x);
			if (span_next(&in, &one, ','))
				css_length_in(st, c->around, one, &y);
			if (span_next(&in, &one, ',') && css_length_in(st,
			    c->around, one, &z) && z.px != 0)
				st->turns = true;
		} else if (span_call(s, "translateX", &in))
			css_length_in(st, c->around, in, &x);
		else if (span_call(s, "translateY", &in))
			css_length_in(st, c->around, in, &y);
		else if (span_call(s, "translateZ", &in)) {
			if (css_length_in(st, c->around, in, &z) && z.px != 0)
				st->turns = true;
		} else {
			if (memchr(s.s, '(', s.n) == NULL)
				return false;
			st->turns = true;
		}
		st->move_x = len_add(st->move_x, x);
		st->move_y = len_add(st->move_y, y);
	}
	st->transform = keep(c, all);
	return true;
}

static bool
call_origin(struct ctx *c, const struct prop *p, struct span v)
{
	struct pivot *to = (struct pivot *)((char *)c->st + p->at);
	struct span one, two, rest = v;
	struct len z = px(0);

	if (!span_next(&rest, &one, ' '))
		return false;
	/* The third one is the depth. */
	if (span_next(&rest, &two, ' ')) {
		v.n = (size_t)(two.s + two.n - v.s);
		if (span_next(&rest, &one, ' '))
			css_length_in(c->st, c->around, one, &z);
	}
	if (!place_read(c, v, &to->x, &to->y))
		return false;
	to->z = z;
	return true;
}

static bool
call_side(struct ctx *c, const struct prop *p, struct span v)
{
	*(bool *)((char *)c->st + p->at) = span_is(v, p->words);
	return true;
}

static double
turn_read(struct ctx *c, struct span v)
{
	struct value x;

	return value_read(c->st, c->around, c->root_size, v, &x) &&
	    !x.length ? (double)x.n * M_PI / 180 : 0;
}

static float
factor_read(struct ctx *c, struct span v)
{
	struct value x;

	if (!value_read(c->st, c->around, c->root_size, v, &x))
		return 1;
	return x.length ? x.l.pct / 100 : x.n;
}

void
css_times(double *m, const double *k)
{
	double r[16];
	int i, j;

	for (i = 0; i < 4; i++)
		for (j = 0; j < 4; j++)
			r[i * 4 + j] = m[j] * k[i * 4] + m[4 + j] * k[i * 4 +
			    1] + m[8 + j] * k[i * 4 + 2] + m[12 + j] * k[i * 4 +
			    3];
	memcpy(m, r, sizeof(r));
}

#define NOTHING { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 }

/* Around the axis (x, y, z) */
static void
turn_by(double *m, double x, double y, double z, double by)
{
	double len = sqrt(x * x + y * y + z * z), s = sin(by), c = cos(by),
	    u = 1 - c;
	double k[16] = NOTHING;

	if (len == 0)
		return;
	x /= len;
	y /= len;
	z /= len;
	k[0] = x * x * u + c;
	k[1] = y * x * u + z * s;
	k[2] = z * x * u - y * s;
	k[4] = x * y * u - z * s;
	k[5] = y * y * u + c;
	k[6] = z * y * u + x * s;
	k[8] = x * z * u + y * s;
	k[9] = y * z * u - x * s;
	k[10] = z * z * u + c;
	css_times(m, k);
}

static void
transform_read(struct ctx *c, struct span v, float w, float h, double *m)
{
	struct span s, in, one;

	while (span_next(&v, &s, ' ')) {
		double k[16] = NOTHING, n[16] = { 0 };
		struct len l;
		int i = 0;

		if (span_call(s, "matrix", &in)) {
			while (i < 6 && span_next(&in, &one, ','))
				n[i++] = factor_read(c, one);
			if (i < 6)
				continue;
			k[0] = n[0], k[1] = n[1], k[4] = n[2], k[5] = n[3];
			k[12] = n[4] * c->around->zoom;
			k[13] = n[5] * c->around->zoom;
			css_times(m, k);
		} else if (span_call(s, "matrix3d", &in)) {
			while (i < 16 && span_next(&in, &one, ','))
				n[i++] = factor_read(c, one);
			if (i < 16)
				continue;
			for (i = 0; i < 3; i++) {
				n[12 + i] *= c->around->zoom;
				n[3 + i * 4] /= c->around->zoom;
			}
			i = 16;
			css_times(m, n);
		} else if (span_call(s, "translate", &in) || span_call(s,
		    "translate3d", &in) || span_call(s, "translateX", &in)) {
			for (; i < 3 && span_next(&in, &one, ','); i++)
				if (css_length_in(c->st, c->around, one, &l))
					k[12 + i] = len_px(l, i == 0 ? w : i ==
					    1 ? h : 0);
			css_times(m, k);
		} else if (span_call(s, "translateY", &in) || span_call(s,
		    "translateZ", &in)) {
			i = lower(s.s[9]) == 'y' ? 13 : 14;
			if (css_length_in(c->st, c->around, in, &l))
				k[i] = len_px(l, i == 13 ? h : 0);
			css_times(m, k);
		} else if (span_call(s, "scale", &in) || span_call(s,
		    "scale3d", &in)) {
			for (; i < 3 && span_next(&in, &one, ','); i++)
				k[i * 5] = factor_read(c, one);
			if (i == 1)
				k[5] = k[0];
			css_times(m, k);
		} else if (span_call(s, "scaleX", &in) || span_call(s,
		    "scaleY", &in) || span_call(s, "scaleZ", &in)) {
			k[(lower(s.s[5]) - 'x') * 5] = factor_read(c, in);
			css_times(m, k);
		} else if (span_call(s, "rotate", &in) || span_call(s,
		    "rotateZ", &in))
			turn_by(m, 0, 0, 1, turn_read(c, in));
		else if (span_call(s, "rotateX", &in))
			turn_by(m, 1, 0, 0, turn_read(c, in));
		else if (span_call(s, "rotateY", &in))
			turn_by(m, 0, 1, 0, turn_read(c, in));
		else if (span_call(s, "rotate3d", &in)) {
			for (; i < 4 && span_next(&in, &one, ','); i++)
				n[i] = i < 3 ? factor_read(c, one) :
				    turn_read(c, one);
			turn_by(m, n[0], n[1], n[2], n[3]);
		} else if (span_call(s, "skew", &in) || span_call(s, "skewX",
		    &in)) {
			if (span_next(&in, &one, ','))
				k[4] = tan(turn_read(c, one));
			if (span_next(&in, &one, ','))
				k[1] = tan(turn_read(c, one));
			css_times(m, k);
		} else if (span_call(s, "perspective", &in)) {
			if (css_length_in(c->st, c->around, in, &l) &&
			    l.word == W_length)
				k[11] = -1 / (double)fmaxf(l.px,
				    c->around->zoom);
			css_times(m, k);
		} else if (span_call(s, "skewY", &in)) {
			k[1] = tan(turn_read(c, in));
			css_times(m, k);
		}
	}
}

void
css_matrix(const struct style *st, float w, float h, double *m)
{
	struct style copy = *st;
	struct ctx c = { .around = &last_around, .st = &copy, .root_size =
	    root_size };
	double k[16] = NOTHING, x = (double)len_px(st->origin.x, w), y =
	    (double)len_px(st->origin.y, h), z = (double)st->origin.z.px;
	struct span one, v;
	int i;

	if (st->rotate != NULL) {
		double n[4];
		struct span angle = { 0 };

		i = 0;
		v = span_of(st->rotate);
		while (i < 4 && span_next(&v, &one, ' ')) {
			if (span_is(one, "x") || span_is(one, "y") ||
			    span_is(one, "z")) {
				n[0] = lower(*one.s) == 'x';
				n[1] = lower(*one.s) == 'y';
				n[2] = lower(*one.s) == 'z';
				i = 3;
				continue;
			}
			if (is_alpha(one.s[one.n - 1]))
				angle = one;
			else if (i < 3)
				n[i++] = factor_read(&c, one);
		}
		if (i < 3)
			n[0] = n[1] = 0, n[2] = 1;
		if (angle.n > 0)
			turn_by(k, n[0], n[1], n[2], turn_read(&c, angle));
	}
	if (st->scale != NULL) {
		double by[16] = NOTHING;

		v = span_of(st->scale);
		for (i = 0; i < 3 && span_next(&v, &one, ' '); i++)
			by[i * 5] = factor_read(&c, one);
		if (i == 1)
			by[5] = by[0];
		css_times(k, by);
	}
	if (st->transform != NULL)
		transform_read(&c, span_of(st->transform), w, h, k);
	/* Around the origin */
	for (i = 0; i < 4; i++)
		k[12 + i] -= k[i] * x + k[4 + i] * y + k[8 + i] * z;
	for (i = 0; i < 4; i++) {
		k[i * 4] += k[i * 4 + 3] * x;
		k[i * 4 + 1] += k[i * 4 + 3] * y;
		k[i * 4 + 2] += k[i * 4 + 3] * z;
	}
	memcpy(m, k, sizeof(k));
}

bool
css_turned(const char *s, double *m)
{
	struct style st = { .font_size = 16 };
	struct arena a = { 0 };
	struct surround plain = { 0, 0, 1, false, false };
	struct ctx c = { .around = &plain, .st = &st, .root_size = 16, .a = &a };
	bool ok = call_transform(&c, NULL, span_of(s));

	if (ok) {
		static const double k[16] = NOTHING;

		memcpy(m, k, sizeof(k));
		transform_read(&c, span_of(s), 0, 0, m);
	}
	arena_free(&a);
	return ok;
}

/* As matrix(...), or matrix3d(...) if that's needed */
void
css_matrix_say(const double *m, float zoom, struct buf *b)
{
	static const char flat[6] = { 0, 1, 4, 5, 12, 13 };
	bool deep = m[2] != 0 || m[3] != 0 || m[6] != 0 || m[7] != 0 || m[8] !=
	    0 || m[9] != 0 || m[10] != 1 || m[11] != 0 || m[14] != 0 || m[15] !=
	    1;
	int i, k, many = deep ? 16 : 6;

	buf_str(b, deep ? "matrix3d(" : "matrix(");
	for (i = 0; i < many; i++) {
		double v = m[k = deep ? i : flat[i]];
		char s[40];

		if (k >= 12 && k < 15)
			v /= (double)zoom;
		if (k % 4 == 3 && k != 15)
			v *= (double)zoom;
		buf_printf(b, "%s%s", js_num_text(fabs(v) < 1e-3 ? round(v *
		    1e12) / 1e12 : round(v * 1e6) / 1e6, s), i < many - 1 ?
		    ", " : ")");
	}
}

/* translate: 10px 50% */
static bool
call_translate(struct ctx *c, const struct prop *p, struct span v)
{
	struct span one;

	(void)p;
	c->st->also_x = c->st->also_y = px(0);
	if (span_is(v, "none"))
		return true;
	if (span_next(&v, &one, ' '))
		css_length_in(c->st, c->around, one, &c->st->also_x);
	if (span_next(&v, &one, ' '))
		css_length_in(c->st, c->around, one, &c->st->also_y);
	return true;
}

/* transition: width 1s, color .2s ease-in; and the same for animations. Each
 * of the properties that it's made of gets a list. */
static bool
call_motion(struct ctx *c, const struct prop *p, struct span v)
{
	static const char *const eases = "ease linear ease-in ease-out "
	    "ease-in-out step-start step-end";
	static const char *const first[8] = { NULL, "0s", "0s", "ease", "1",
	    "normal", "none", "running" };
	bool anim = p->name[0] == 'a' || p->name[1] == 'w' || strstr(p->name,
	    "animation") != NULL;
	struct buf b[8] = { { 0 } }, ways = { 0 };
	int n = anim ? 8 : 4, i;
	bool any = false;
	struct span one, piece, in;

	while (span_next(&v, &one, ',')) {
		struct span is[8] = { { 0 } };
		int times_read = 0;
		bool whole = false;

		while (span_next(&one, &piece, ' ')) {
			int c0 = *piece.s, last = lower(piece.s[piece.n - 1]);

			if ((is_digit(c0) || c0 == '.' || c0 == '-' || c0 ==
			    '+') && last == 's' && times_read < 2)
				is[++times_read] = piece;
			else if (span_call(piece, "cubic-bezier", &in) ||
			    span_call(piece, "steps", &in) || span_call(piece,
			    "linear", &in) || in_list(piece, eases))
				is[3] = piece;
			else if (!anim) {
				if (span_is(piece, "allow-discrete"))
					any = whole = true;
				else if (!span_is(piece, "normal"))
					is[0] = piece;
			} else if (is_digit(c0) || span_is(piece, "infinite"))
				is[4] = piece;
			else if (in_list(piece, "normal reverse alternate "
			    "alternate-reverse"))
				is[5] = piece;
			else if (is[6].n == 0 && in_list(piece, "none forwards "
			    "backwards both"))
				is[6] = piece;
			else if (in_list(piece, "running paused"))
				is[7] = piece;
			else
				is[0] = piece;
		}
		for (i = 0; i < n; i++) {
			if (b[i].n > 0)
				buf_str(&b[i], ", ");
			if (is[i].n > 0)
				buf_add(&b[i], is[i].s, is[i].n);
			else
				buf_str(&b[i], i > 0 ? first[i] : anim ?
				    "none" : "all");
		}
		buf_printf(&ways, "%s%s", ways.n > 0 ? ", " : "", whole ?
		    "allow-discrete" : "normal");
	}
	/* These aren't said here, but begin anew. */
	if (anim)
		c->st->anim_lines = c->st->anim_from = c->st->anim_to = NULL;
	else
		c->st->trans_ways = any ? text_in(c, ways.p, ways.n) : NULL;
	buf_free(&ways);
	for (i = 0; i < n; i++) {
		if (b[i].n > 0)
			set_part(c, p, i, (struct span){ b[i].p, b[i].n });
		buf_free(&b[i]);
	}
	return true;
}

/* grid-column: 1 / span 2 */
static bool
call_lines(struct ctx *c, const struct prop *p, struct span v)
{
	struct span one;

	if (!span_next(&v, &one, '/'))
		return false;
	set_part(c, p, 0, one);
	if (!span_next(&v, &one, '/'))
		one = is_alpha(*one.s) && !starts(one.s, "span") ? one :
		    span_of("auto");
	return set_part(c, p, 1, one);
}

static bool
call_area(struct ctx *c, const struct prop *p, struct span v)
{
	struct span one[4];
	int n = 0, i;

	(void)p;
	while (n < 4 && span_next(&v, &one[n], '/'))
		n++;
	if (n == 1 && !is_digit(*one[0].s) && *one[0].s != '-') {
		c->st->area = span_is(one[0], "auto") ? NULL : keep(c, one[0]);
		return true;
	}
	for (i = n; i < 4; i++)
		one[i] = span_of("auto");
	c->st->row_start = keep(c, one[0]);
	c->st->column_start = keep(c, one[1]);
	c->st->row_end = keep(c, one[2]);
	c->st->column_end = keep(c, one[3]);
	return n > 0;
}

/* grid-template: rows / columns, with the areas between */
static bool
call_template(struct ctx *c, const struct prop *p, struct span v)
{
	const char *end = v.s + v.n, *slash = css_scan(v.s, end, "/");
	struct buf areas = { 0 }, rows = { 0 };
	struct span top = { v.s, (size_t)(slash - v.s) }, one;

	(void)p;
	c->st->grid_columns = c->st->grid_rows = c->st->grid_areas = NULL;
	if (span_is(v, "none"))
		return true;
	if (slash < end)
		c->st->grid_columns = keep(c, (struct span){ slash + 1,
		    (size_t)(end - slash - 1) });
	while (span_next(&top, &one, ' ')) {
		struct buf *to = *one.s == '"' || *one.s == '\'' ? &areas :
		    &rows;

		buf_add(to, one.s, one.n);
		buf_char(to, ' ');
	}
	if (areas.n > 0)
		c->st->grid_areas = keep(c, (struct span){ areas.p, areas.n });
	if (rows.n > 0 && !starts(rows.p, "auto-flow"))
		c->st->grid_rows = keep(c, (struct span){ rows.p, rows.n });
	buf_free(&areas);
	buf_free(&rows);
	return true;
}

static bool
call_place(struct ctx *c, const struct prop *p, struct span v)
{
	struct span a, b;

	if (!span_next(&v, &a, ' '))
		return false;
	if (!span_next(&v, &b, ' '))
		b = a;
	set_part(c, p, 0, a);
	set_part(c, p, 1, b);
	return true;
}

static bool
call_scheme(struct ctx *c, const struct prop *p, struct span v)
{
	struct span one;
	bool dark = false, light = false;

	(void)p;
	while (span_next(&v, &one, ' ')) {
		dark = dark || span_is(one, "dark");
		light = light || span_is(one, "light") ||
		    span_is(one, "normal");
	}
	c->dark = dark && (!light || c->around->dark);
	return true;
}

/* As it is, for svg.c */
static bool
call_svg(struct ctx *c, const struct prop *p, struct span v)
{
	*(const char **)((char *)c->st + p->at) = keep(c, v);
	return true;
}

static bool
call_opacity(struct ctx *c, const struct prop *p, struct span v)
{
	struct value x;

	(void)p;
	if (!value_read(c->st, c->around, c->root_size, v, &x))
		return false;
	c->st->opacity = fminf(fmaxf(x.length ? x.l.pct / 100 : x.n, 0), 1);
	return true;
}

/* columns: 3 12em, or one of them: a number is how many there are. */
static bool
call_columns(struct ctx *c, const struct prop *p, struct span v)
{
	struct span one;
	struct value x;
	int many = 0;
	struct len w = word_len(W_auto);
	bool only = p->name[6] == '-';		/* column-count */

	while (span_next(&v, &one, ' ')) {
		if (span_is(one, "auto"))
			continue;
		if (!value_read(c->st, c->around, c->root_size, one, &x))
			return false;
		if (x.length && !only && x.l.px >= 0)
			w = x.l;
		else if (!x.length && x.n >= 1)
			many = (int)fminf(x.n, 1000);
		else
			return false;
	}
	c->st->columns = many;
	if (!only)
		c->st->column_w = w;
	return true;
}

static bool
call_rule(struct ctx *c, const struct prop *p, struct span v)
{
	struct span one;
	uint32_t color = COLOR_CURRENT;
	int way = W_none, w;
	struct len wide = px(3 * c->around->zoom);

	(void)p;
	while (span_next(&v, &one, ' ')) {
		struct value x;

		if ((w = word_find(one, "none hidden solid dashed dotted "
		    "double groove ridge inset outset")) >= 0)
			way = w;
		else if (span_is(one, "thin"))
			wide = px(c->around->zoom);
		else if (span_is(one, "thick"))
			wide = px(5 * c->around->zoom);
		else if (span_is(one, "medium"))
			;
		else if (value_read(c->st, c->around, c->root_size, one, &x) &&
		    x.length)
			wide = x.l;
		else if (!color_read(one, COLOR_CURRENT, c->dark, &color, 0))
			return false;
	}
	c->st->rule_w = wide;
	c->st->rule_style = (uint8_t)way;
	c->st->rule_color = color;
	return true;
}

/* scroll-timeline: --name x, and animation-range: entry 0% exit 50% */
static bool
call_named(struct ctx *c, const struct prop *p, struct span v)
{
	struct span one, rest;

	if (p->words[0] == 'a') {
		struct span a = v, b;
		const char *mid = NULL;
		int n = 0;

		for (rest = v; span_next(&rest, &one, ' '); n++)
			if (n > 0 && mid == NULL && (is_alpha(*one.s) || n ==
			    2 || (n == 1 && !is_alpha(*v.s))))
				mid = one.s;
		b = v;
		if (mid != NULL) {
			a.n = (size_t)(mid - v.s);
			while (a.n > 0 && is_space(a.s[a.n - 1]))
				a.n--;
			b = (struct span){ mid, (size_t)(v.s + v.n - mid) };
		}
		set_part(c, p, 0, a);
		set_part(c, p, 1, mid != NULL ? b : is_alpha(*v.s) &&
		    memchr(v.s, ' ', v.n) == NULL ? v : span_of("normal"));
		return true;
	}
	if (!span_next(&v, &one, ' '))
		return false;
	set_part(c, p, 0, one);
	set_part(c, p, 1, span_next(&v, &one, ' ') ? one : span_of("block"));
	return true;
}

/* container: name / type */
static bool
call_holder(struct ctx *c, const struct prop *p, struct span v)
{
	struct span name;

	(void)p;
	if (!span_next(&v, &name, '/'))
		return false;
	while (v.n > 0 && is_space(*v.s))
		v.s++, v.n--;
	set(c, css_property(intern("container-name", 14)), name);
	c->st->holder = W_normal;
	return v.n == 0 || set(c, css_property(intern("container-type", 14)),
	    v);
}

/* text-wrap and the like are parts of white-space. */
static bool
call_wrap(struct ctx *c, const struct prop *p, struct span v)
{
	uint8_t *is = &c->st->white_space;
	struct span one;
	int w;

	(void)p;
	while (span_next(&v, &one, ' ')) {
		if (span_is(one, "wrap"))
			*is = *is == W_nowrap ? W_normal : *is == W_pre ?
			    W_pre_wrap : *is;
		else if (span_is(one, "nowrap"))
			*is = *is == W_normal ? W_nowrap : *is == W_pre_wrap ?
			    W_pre : *is;
		else if (span_is(one, "collapse"))
			*is = *is == W_pre ? W_nowrap : *is == W_nowrap ?
			    W_nowrap : W_normal;
		else if (span_is(one, "preserve"))
			*is = *is == W_nowrap || *is == W_pre ? W_pre :
			    W_pre_wrap;
		else if (span_is(one, "preserve-breaks"))
			*is = W_pre_line;
		else if (span_is(one, "break-spaces"))
			*is = W_break_spaces;
		else if ((w = word_find(one, "auto balance pretty stable")) >=
		    0)
			c->st->wrap_style = (uint8_t)w;
		else
			return false;
	}
	return true;
}

/* So many spaces, or a length */
static bool
call_tab(struct ctx *c, const struct prop *p, struct span v)
{
	struct value x;

	(void)p;
	if (!value_read(c->st, c->around, c->root_size, v, &x) || x.n < 0 ||
	    x.l.px < 0)
		return false;
	c->st->tab = x.length ? -x.l.px : x.n;
	return true;
}

static bool
call_clamp(struct ctx *c, const struct prop *p, struct span v)
{
	struct value x = { 0 };

	(void)p;
	if (!span_is(v, "none") && (!value_read(c->st, c->around, c->root_size,
	    v, &x) || x.length || x.n < 1))
		return false;
	c->st->clamp = (int)fminf(x.n, 10000);
	return true;
}

static bool
call_zoom(struct ctx *c, const struct prop *p, struct span v)
{
	struct value x = { .n = 1 };

	(void)p;
	if (!span_is(v, "normal") && !span_is(v, "reset") && !value_read(c->st,
	    c->around, c->root_size, v, &x))
		return false;
	if (x.length)
		x.n = x.l.pct / 100;
	if (x.n <= 0)
		return false;
	x.n = fminf(fmaxf(x.n, 0.05f), 20);
	/* The letters came from outside, where it was another one. */
	c->st->font_size *= x.n * c->parent->zoom / c->st->zoom;
	c->st->zoom = c->parent->zoom * x.n;
	return true;
}

#define AT(f) offsetof(struct style, f), sizeof(((struct style *)0)->f)
/* all: unset, and so on. What it does is in apply(). */
static bool
call_all(struct ctx *c, const struct prop *p, struct span v)
{
	(void)c;
	(void)p;
	(void)v;
	return false;
}

#define WORD(name, f, down, words) { name, K_WORD, AT(f), down, words, NULL, 0 }
#define LEN(name, f, down, words) { name, K_LEN, AT(f), down, words, NULL, 0 }
#define COLOR(name, f, down, early) \
	{ name, K_COLOR, AT(f), down, NULL, NULL, early }
#define NUMBER(name, f) { name, K_NUMBER, AT(f), false, NULL, NULL, 0 }
#define TEXT(name, f) { name, K_TEXT, AT(f), false, NULL, NULL, 0 }
#define CALL(name, f, down, fn, words, early) \
	{ name, K_CALL, AT(f), down, words, fn, early }
#define PARTS(name, fn, words) \
	{ name, K_CALL, 0, 0, false, words, fn, false }
#define DOWN(name, f) { name, K_TEXT, AT(f), true, NULL, NULL, 0 }
/* What there's nothing to do about here */
#define HINT(name, words) { name, K_HINT, 0, 0, false, words, NULL, 0 }
#define PAINT(name, f) { name, K_COLOR, AT(f), true, "auto", NULL, 0 }
#define SIZES "auto none min-content max-content fit-content"

static const struct prop props[] = {
	PARTS("all", call_all, NULL),
	CALL("color-scheme", ruby, true, call_scheme, NULL, true),
	COLOR("color", color, true, true),
	COLOR("-webkit-text-fill-color", fill, true, false),
	TEXT("background-clip", bg_clips),
	TEXT("-webkit-background-clip", bg_clips),
	TEXT("background-origin", bg_origins),
	TEXT("background-attachment", bg_stills),
	TEXT("filter", filter),
	TEXT("isolation", isolation),
	TEXT("will-change", will_change),
	TEXT("contain", contain),
	TEXT("mix-blend-mode", mixed),
	TEXT("background-blend-mode", bg_mixed),
	TEXT("clip", cut),
	WORD("content-visibility", content_seen, false, "visible auto hidden"),
	TEXT("-webkit-filter", filter),
	TEXT("clip-path", clip_path),
	TEXT("-webkit-clip-path", clip_path),
	CALL("font-size", font_size, true, call_font_size, NULL, true),
	CALL("font", font_size, true, call_font, NULL, true),
	CALL("font-weight", weight, true, call_font_weight, NULL, true),
	CALL("font-style", italic, true, call_font_style, NULL, true),
	CALL("font-family", mono, true, call_font_family, NULL, true),
	CALL("line-height", line_height, true, call_line_height, NULL, false),
	WORD("display", display, false, "none block inline inline-block flex "
	    "inline-flex grid inline-grid table inline-table table-row "
	    "table-row-group table-header-group table-footer-group table-cell "
	    "table-column table-column-group table-caption list-item "
	    "flow-root contents"),
	WORD("position", position, false,
	    "static relative absolute fixed sticky"),
	WORD("float", floating, false, "none left right"),
	WORD("clear", clear, false, "none left right both"),
	WORD("visibility", visibility, true, "visible hidden collapse"),
	WORD("overflow-x", overflow_x, false,
	    "visible hidden auto scroll clip"),
	WORD("overflow-y", overflow_y, false,
	    "visible hidden auto scroll clip"),
	PARTS("overflow", call_pair, "overflow-x overflow-y"),
	WORD("white-space", white_space, true, "normal nowrap pre pre-wrap "
	    "pre-line break-spaces"),
	WORD("text-align", text_align, true,
	    "left right center justify start end"),
	WORD("text-transform", text_transform, true,
	    "none uppercase lowercase capitalize"),
	WORD("list-style-type", list_type, true, "none disc circle square "
	    "decimal decimal-leading-zero lower-alpha upper-alpha lower-latin "
	    "upper-latin lower-roman upper-roman"),
	WORD("list-style-position", list_place, true, "inside outside"),
	PARTS("list-style", call_list, "list-style-position list-style-type"),
	WORD("break-before", break_before, false, "auto avoid avoid-page always "
	    "all page left right recto verso column avoid-column"),
	WORD("page-break-before", break_before, false, "auto avoid always left "
	    "right"),
	WORD("break-after", break_after, false, "auto avoid avoid-page always "
	    "all page left right recto verso column avoid-column"),
	WORD("page-break-after", break_after, false, "auto avoid always left "
	    "right"),
	WORD("break-inside", break_inside, false, "auto avoid avoid-page avoid-column"),
	WORD("page-break-inside", break_inside, false, "auto avoid"),
	WORD("box-sizing", box_sizing, false, "content-box border-box"),
	WORD("flex-direction", flex_direction, false,
	    "row row-reverse column column-reverse"),
	WORD("flex-wrap", flex_wrap, false, "nowrap wrap wrap-reverse"),
	PARTS("flex-flow", call_flex_flow, "flex-direction flex-wrap"),
#define ALIGN "normal auto start end center left right flex-start flex-end " \
	"stretch baseline space-between space-around space-evenly self-start " \
	"self-end"
	WORD("justify-content", justify_content, false, ALIGN),
	WORD("align-content", align_content, false, ALIGN),
	WORD("align-items", align_items, false, ALIGN),
	WORD("align-self", align_self, false, ALIGN),
	WORD("justify-items", justify_items, false, ALIGN),
	WORD("justify-self", justify_self, false, ALIGN),
	PARTS("place-content", call_place, "align-content justify-content"),
	PARTS("place-items", call_place, "align-items justify-items"),
	PARTS("place-self", call_place, "align-self justify-self"),
	WORD("border-collapse", collapse, true, "separate collapse"),
	WORD("object-fit", object_fit, false,
	    "fill contain cover none scale-down"),
	WORD("table-layout", table_layout, false, "auto fixed"),
	WORD("caption-side", caption_side, true, "top bottom"),
	WORD("word-break", word_break, true,
	    "normal break-all keep-all break-word"),
	WORD("overflow-wrap", overflow_wrap, true,
	    "normal break-word anywhere"),
	PARTS("word-wrap", call_same, "overflow-wrap"),
	WORD("text-overflow", text_overflow, false, "clip ellipsis"),
	CALL("vertical-align", valign, false, call_valign, NULL, false),
	CALL("text-decoration", deco, false, call_deco, NULL, false),
	CALL("text-decoration-line", deco, false, call_deco, NULL, false),
	COLOR("text-decoration-color", deco_color, false, false),
	CALL("z-index", z, false, call_z, NULL, false),
	CALL("opacity", opacity, false, call_opacity, NULL, false),
	LEN("margin-top", margin[TOP], false, "auto"),
	LEN("margin-right", margin[RIGHT], false, "auto"),
	LEN("margin-bottom", margin[BOTTOM], false, "auto"),
	LEN("margin-left", margin[LEFT], false, "auto"),
	PARTS("margin", call_sides,
	    "margin-top margin-right margin-bottom margin-left"),
	PARTS("margin-inline", call_pair, "margin-left margin-right"),
	PARTS("margin-block", call_pair, "margin-top margin-bottom"),
	PARTS("margin-inline-start", call_same, "margin-left"),
	PARTS("margin-inline-end", call_same, "margin-right"),
	PARTS("margin-block-start", call_same, "margin-top"),
	PARTS("margin-block-end", call_same, "margin-bottom"),
	LEN("padding-top", padding[TOP], false, "+"),
	LEN("padding-right", padding[RIGHT], false, "+"),
	LEN("padding-bottom", padding[BOTTOM], false, "+"),
	LEN("padding-left", padding[LEFT], false, "+"),
	PARTS("padding", call_sides,
	    "padding-top padding-right padding-bottom padding-left"),
	PARTS("padding-inline", call_pair, "padding-left padding-right"),
	PARTS("padding-block", call_pair, "padding-top padding-bottom"),
	PARTS("padding-inline-start", call_same, "padding-left"),
	PARTS("padding-inline-end", call_same, "padding-right"),
	PARTS("padding-block-start", call_same, "padding-top"),
	PARTS("padding-block-end", call_same, "padding-bottom"),
	LEN("top", inset[TOP], false, "auto"),
	LEN("right", inset[RIGHT], false, "auto"),
	LEN("bottom", inset[BOTTOM], false, "auto"),
	LEN("left", inset[LEFT], false, "auto"),
	PARTS("inset", call_sides, "top right bottom left"),
	PARTS("inset-inline", call_pair, "left right"),
	PARTS("inset-block", call_pair, "top bottom"),
	PARTS("inset-inline-start", call_same, "left"),
	PARTS("inset-inline-end", call_same, "right"),
	PARTS("inset-block-start", call_same, "top"),
	PARTS("inset-block-end", call_same, "bottom"),
	LEN("width", width, false, "+" SIZES),
	LEN("height", height, false, "+" SIZES),
	LEN("min-width", min_width, false, "+" SIZES),
	LEN("max-width", max_width, false, "+" SIZES),
	LEN("min-height", min_height, false, "+" SIZES),
	LEN("max-height", max_height, false, "+" SIZES),
	PARTS("inline-size", call_same, "width"),
	PARTS("block-size", call_same, "height"),
	PARTS("min-inline-size", call_same, "min-width"),
	PARTS("max-inline-size", call_same, "max-width"),
	PARTS("min-block-size", call_same, "min-height"),
	PARTS("max-block-size", call_same, "max-height"),
	CALL("border-top-width", border_width[TOP], false, call_border_width,
	    "0", false),
	CALL("border-right-width", border_width[RIGHT], false,
	    call_border_width, "1", false),
	CALL("border-bottom-width", border_width[BOTTOM], false,
	    call_border_width, "2", false),
	CALL("border-left-width", border_width[LEFT], false,
	    call_border_width, "3", false),
#define LINES "none hidden solid dashed dotted double groove ridge inset outset"
	WORD("border-top-style", border_style[TOP], false, LINES),
	WORD("border-right-style", border_style[RIGHT], false, LINES),
	WORD("border-bottom-style", border_style[BOTTOM], false, LINES),
	WORD("border-left-style", border_style[LEFT], false, LINES),
	COLOR("border-top-color", border_color[TOP], false, false),
	COLOR("border-right-color", border_color[RIGHT], false, false),
	COLOR("border-bottom-color", border_color[BOTTOM], false, false),
	COLOR("border-left-color", border_color[LEFT], false, false),
	PARTS("border-width", call_sides, "border-top-width "
	    "border-right-width border-bottom-width border-left-width"),
	PARTS("border-style", call_sides, "border-top-style "
	    "border-right-style border-bottom-style border-left-style"),
	PARTS("border-color", call_sides, "border-top-color "
	    "border-right-color border-bottom-color border-left-color"),
	PARTS("border", call_border, "0123"),
	PARTS("border-top", call_border, "0"),
	PARTS("border-right", call_border, "1"),
	PARTS("border-bottom", call_border, "2"),
	PARTS("border-left", call_border, "3"),
	PARTS("border-inline", call_border, "13"),
	PARTS("border-block", call_border, "02"),
	PARTS("border-inline-start", call_border, "3"),
	PARTS("border-inline-end", call_border, "1"),
	PARTS("border-block-start", call_border, "0"),
	PARTS("border-block-end", call_border, "2"),
	PARTS("border-inline-start-width", call_same, "border-left-width"),
	PARTS("border-inline-end-width", call_same, "border-right-width"),
	PARTS("border-block-start-width", call_same, "border-top-width"),
	PARTS("border-block-end-width", call_same, "border-bottom-width"),
	PARTS("border-inline-width", call_same,
	    "border-left-width border-right-width"),
	PARTS("border-block-width", call_same,
	    "border-top-width border-bottom-width"),
	PARTS("border-inline-style", call_same,
	    "border-left-style border-right-style"),
	PARTS("border-block-style", call_same,
	    "border-top-style border-bottom-style"),
	PARTS("border-inline-start-color", call_same, "border-left-color"),
	PARTS("border-inline-color", call_same,
	    "border-left-color border-right-color"),
	PARTS("border-block-color", call_same,
	    "border-top-color border-bottom-color"),
	LEN("border-top-left-radius", radius[0], false, "+"),
	LEN("border-top-right-radius", radius[1], false, "+"),
	LEN("border-bottom-right-radius", radius[2], false, "+"),
	LEN("border-bottom-left-radius", radius[3], false, "+"),
	PARTS("border-radius", call_radius, "border-top-left-radius "
	    "border-top-right-radius border-bottom-right-radius "
	    "border-bottom-left-radius"),
	COLOR("background-color", bg, false, false),
	CALL("background-image", bg_image, false, call_bg_image, NULL, false),
	TEXT("background-position", bg_place),
	TEXT("background-size", bg_sizes),
	TEXT("background-repeat", bg_repeats),
	PARTS("background", call_background, NULL),
#define MASK(at) \
	CALL(at "mask-image", mask_image, false, call_bg_image, NULL, false), \
	TEXT(at "mask-position", mask_place), \
	TEXT(at "mask-size", mask_sizes), \
	TEXT(at "mask-repeat", mask_repeats), \
	TEXT(at "mask-clip", mask_clips), \
	TEXT(at "mask-composite", mask_with), \
	PARTS(at "mask", call_background, NULL)
	MASK(""),
	MASK("-webkit-"),
#undef MASK
	CALL("box-shadow", shadow, false, call_shadow, NULL, false),
	CALL("text-shadow", glow, true, call_shadow, NULL, false),
	CALL("outline", outline_width, false, call_outline, NULL, false),
	CALL("outline-width", outline_width, false, call_outline, "w", false),
	CALL("outline-style", outline_style, false, call_outline, "s", false),
	CALL("outline-color", outline_color, false, call_outline, "c", false),
	CALL("outline-offset", outline_off, false, call_outline, "o", false),
	WORD("pointer-events", pointer, true, "auto none all "
	    "visible fill stroke painted visiblepainted"),
	LEN("flex-basis", basis, false, "auto"),
	NUMBER("flex-grow", grow),
	NUMBER("flex-shrink", shrink),
	PARTS("flex", call_flex, NULL),
	{ "order", K_INT, AT(order), false, NULL, NULL, false },
	LEN("row-gap", gap_row, false, "normal"),
	LEN("column-gap", gap_column, false, "normal"),
	PARTS("gap", call_pair, "row-gap column-gap"),
	PARTS("grid-gap", call_pair, "row-gap column-gap"),
	PARTS("grid-row-gap", call_same, "row-gap"),
	PARTS("grid-column-gap", call_same, "column-gap"),
	LEN("text-indent", indent, true, NULL),
	LEN("letter-spacing", letter, true, "normal"),
	LEN("border-spacing", spacing_x, true, NULL),
	CALL("aspect-ratio", ratio, false, call_ratio, NULL, false),
	CALL("transform", move_x, false, call_transform, NULL, false),
	CALL("translate", also_x, false, call_translate, NULL, false),
	PARTS("-webkit-transform", call_same, "transform"),
	TEXT("rotate", rotate),
	TEXT("scale", scale),
	CALL("transform-origin", origin, false, call_origin, NULL, false),
	LEN("perspective", eye, false, "none"),
	PARTS("-webkit-perspective", call_same, "perspective"),
	CALL("perspective-origin", eye_at, false, call_origin, NULL, false),
	PARTS("-webkit-perspective-origin", call_same, "perspective-origin"),
	PARTS("-webkit-transform-origin", call_same, "transform-origin"),
	CALL("backface-visibility", one_sided, false, call_side, "hidden",
	    false),
	PARTS("-webkit-backface-visibility", call_same, "backface-visibility"),
	CALL("transform-style", deep, false, call_side, "preserve-3d", false),
	PARTS("-webkit-transform-style", call_same, "transform-style"),
	TEXT("transition-property", trans_props),
	TEXT("transition-duration", trans_times),
	TEXT("transition-delay", trans_waits),
	TEXT("transition-timing-function", trans_eases),
	PARTS("transition", call_motion, "transition-property "
	    "transition-duration transition-delay transition-timing-function"),
	PARTS("-webkit-transition", call_same, "transition"),
	TEXT("animation-name", anim_names),
	TEXT("animation-duration", anim_times),
	TEXT("animation-delay", anim_waits),
	TEXT("animation-timing-function", anim_eases),
	TEXT("animation-iteration-count", anim_counts),
	TEXT("animation-direction", anim_ways),
	TEXT("animation-fill-mode", anim_fills),
	TEXT("animation-play-state", anim_stops),
	PARTS("animation", call_motion, "animation-name animation-duration "
	    "animation-delay animation-timing-function "
	    "animation-iteration-count animation-direction "
	    "animation-fill-mode animation-play-state"),
	PARTS("-webkit-animation", call_same, "animation"),
	TEXT("content", content),
	TEXT("counter-reset", count_reset),
	TEXT("counter-set", count_set),
	TEXT("counter-increment", count_add),
	{ "fill", K_CALL, AT(svg_fill), true, NULL, call_svg, 0 },
	{ "stroke", K_CALL, AT(svg_stroke), true, NULL, call_svg, 0 },
#define MORE(name, i) \
	{ name, K_CALL, AT(svg_more[i]), true, NULL, call_svg, 0 }
	MORE("stroke-width", SVG_WIDTH),
	MORE("fill-opacity", SVG_FILL_OPACITY),
	MORE("stroke-opacity", SVG_STROKE_OPACITY),
	MORE("fill-rule", SVG_FILL_RULE),
	MORE("stroke-linecap", SVG_CAP),
	MORE("stroke-linejoin", SVG_JOIN),
	MORE("stroke-dasharray", SVG_DASH),
	MORE("stroke-dashoffset", SVG_DASH_AT),
	MORE("text-anchor", SVG_ANCHOR),
#undef MORE
	TEXT("grid-template-columns", grid_columns),
	TEXT("grid-template-rows", grid_rows),
	TEXT("grid-template-areas", grid_areas),
	TEXT("grid-auto-columns", auto_columns),
	TEXT("grid-auto-rows", auto_rows),
	PARTS("grid-template", call_template, NULL),
	PARTS("grid", call_template, NULL),
	WORD("grid-auto-flow", grid_flow, false, "row column dense"),
	TEXT("grid-column-start", column_start),
	TEXT("grid-column-end", column_end),
	TEXT("grid-row-start", row_start),
	TEXT("grid-row-end", row_end),
	PARTS("grid-column", call_lines, "grid-column-start grid-column-end"),
	PARTS("grid-row", call_lines, "grid-row-start grid-row-end"),
	PARTS("grid-area", call_area, NULL),
	PARTS("columns", call_columns, NULL),
	CALL("column-count", columns, false, call_columns, NULL, false),
	LEN("column-width", column_w, false, "+auto"),
	PARTS("column-rule", call_rule, NULL),
	LEN("column-rule-width", rule_w, false, "+"),
	WORD("column-rule-style", rule_style, false, LINES),
	COLOR("column-rule-color", rule_color, false, false),
	WORD("column-span", span_all, false, "none all"),
	WORD("column-fill", column_fill, false, "balance auto balance-all"),
	WORD("container-type", holder, false, "normal size inline-size"),
	TEXT("container-name", holder_name),
	PARTS("container", call_holder, NULL),
	TEXT("backdrop-filter", behind),
	TEXT("-webkit-backdrop-filter", behind),
	WORD("text-wrap-style", wrap_style, true, "auto balance pretty stable"),
	PARTS("text-wrap", call_wrap, NULL),
	PARTS("text-wrap-mode", call_wrap, NULL),
	PARTS("white-space-collapse", call_wrap, NULL),
	WORD("text-decoration-style", deco_style, false,
	    "solid double dotted dashed wavy"),
	LEN("text-decoration-thickness", deco_thick, false, "auto"),
	LEN("text-underline-offset", deco_off, true, "auto"),
	LEN("word-spacing", word_gap, true, "normal"),
	CALL("tab-size", tab, true, call_tab, NULL, false),
	PARTS("-moz-tab-size", call_same, "tab-size"),
	CALL("-webkit-line-clamp", clamp, false, call_clamp, NULL, false),
	PARTS("line-clamp", call_same, "-webkit-line-clamp"),
	HINT("-webkit-box-orient", "horizontal vertical"),
	WORD("text-align-last", last_align, true,
	    "auto left right center justify start end"),
	CALL("object-position", spot, false, call_origin, NULL, false),
	PAINT("accent-color", accent),
	PAINT("caret-color", caret),
	WORD("user-select", choose, true, "auto none text all contain"),
	PARTS("-webkit-user-select", call_same, "user-select"),
	PARTS("-moz-user-select", call_same, "user-select"),
	WORD("appearance", appearance, false, "auto none"),
	PARTS("-webkit-appearance", call_same, "appearance"),
	PARTS("-moz-appearance", call_same, "appearance"),
	WORD("image-rendering", crisp, true, "auto pixelated crisp-edges "
	    "smooth high-quality"),
	WORD("field-sizing", field_size, false, "fixed content"),
	CALL("zoom", zoom, true, call_zoom, NULL, true),
	/* Scrolling */
	WORD("scroll-behavior", glides, false, "auto smooth"),
	TEXT("scroll-snap-type", snap_type),
	TEXT("scroll-snap-align", snap_align),
	WORD("scroll-snap-stop", snap_stop, false, "normal always"),
	LEN("scroll-padding-top", scroll_pad[TOP], false, "+auto"),
	LEN("scroll-padding-right", scroll_pad[RIGHT], false, "+auto"),
	LEN("scroll-padding-bottom", scroll_pad[BOTTOM], false, "+auto"),
	LEN("scroll-padding-left", scroll_pad[LEFT], false, "+auto"),
	PARTS("scroll-padding", call_sides, "scroll-padding-top "
	    "scroll-padding-right scroll-padding-bottom scroll-padding-left"),
	PARTS("scroll-padding-inline", call_pair,
	    "scroll-padding-left scroll-padding-right"),
	PARTS("scroll-padding-block", call_pair,
	    "scroll-padding-top scroll-padding-bottom"),
	LEN("scroll-margin-top", scroll_margin[TOP], false, NULL),
	LEN("scroll-margin-right", scroll_margin[RIGHT], false, NULL),
	LEN("scroll-margin-bottom", scroll_margin[BOTTOM], false, NULL),
	LEN("scroll-margin-left", scroll_margin[LEFT], false, NULL),
	PARTS("scroll-margin", call_sides, "scroll-margin-top "
	    "scroll-margin-right scroll-margin-bottom scroll-margin-left"),
	PARTS("scroll-margin-inline", call_pair,
	    "scroll-margin-left scroll-margin-right"),
	PARTS("scroll-margin-block", call_pair,
	    "scroll-margin-top scroll-margin-bottom"),
	WORD("overscroll-behavior-x", over_x, false, "auto contain none"),
	WORD("overscroll-behavior-y", over_y, false, "auto contain none"),
	PARTS("overscroll-behavior", call_pair,
	    "overscroll-behavior-x overscroll-behavior-y"),
	WORD("scrollbar-width", bar_width, false, "auto thin none"),
	DOWN("scrollbar-color", bar_color),
	/* What's placed by something else */
	TEXT("anchor-name", anchor_name),
	TEXT("position-anchor", anchor),
	TEXT("position-area", anchor_area),
	TEXT("position-try-fallbacks", anchor_tries),
	PARTS("position-try", call_same, "position-try-fallbacks"),
	TEXT("shape-outside", shape_outside),
	LEN("shape-margin", shape_margin, false, "+"),
	/* Animations by how far something is scrolled */
	TEXT("animation-timeline", anim_lines),
	TEXT("animation-range-start", anim_from),
	TEXT("animation-range-end", anim_to),
	PARTS("animation-range", call_named,
	    "animation-range-start animation-range-end"),
	TEXT("scroll-timeline-name", line_name),
	TEXT("scroll-timeline-axis", line_axis),
	PARTS("scroll-timeline", call_named,
	    "scroll-timeline-name scroll-timeline-axis"),
	TEXT("view-timeline-name", seen_name),
	TEXT("view-timeline-axis", seen_axis),
	PARTS("view-timeline", call_named,
	    "view-timeline-name view-timeline-axis"),
	TEXT("transition-behavior", trans_ways),
	PARTS("border-start-start-radius", call_same,
	    "border-top-left-radius"),
	PARTS("border-start-end-radius", call_same, "border-top-right-radius"),
	PARTS("border-end-end-radius", call_same,
	    "border-bottom-right-radius"),
	PARTS("border-end-start-radius", call_same,
	    "border-bottom-left-radius"),
	HINT("touch-action", "auto"),
	HINT("text-rendering", "auto"),
	HINT("text-size-adjust", "auto"),
	HINT("-webkit-text-size-adjust", "auto"),
	HINT("-webkit-tap-highlight-color", "rgba(0, 0, 0, 0)"),
	HINT("-webkit-font-smoothing", "auto"),
	HINT("print-color-adjust", "economy"),
	HINT("-webkit-print-color-adjust", "economy"),
	HINT("forced-color-adjust", "auto"),
	HINT("font-optical-sizing", "auto"),
};

static struct { const char *name; int prop; } prop_table[1024];

static void
props_start(void)
{
	size_t i, h;

	if (prop_table[0].name != NULL)
		return;
	prop_table[0].name = "";	/* it's been done */
	for (i = 0; i < COUNT(props); i++) {
		const char *name = intern(props[i].name,
		    strlen(props[i].name));

		for (h = ((uintptr_t)name >> 4) % 1021 + 1;
		    prop_table[h].name != NULL; h = h % 1023 + 1)
			;
		prop_table[h].name = name;
		prop_table[h].prop = (int)i;
	}
}

int
css_property(const char *name)
{
	size_t h;

	props_start();
	for (h = ((uintptr_t)name >> 4) % 1021 + 1; prop_table[h].name != NULL;
	    h = h % 1023 + 1)
		if (prop_table[h].name == name)
			return prop_table[h].prop;
	return -1;
}

static struct style first_style;	/* before anything is said */

static void
first_make(void)
{
	struct style *s = &first_style;
	int i;

	memset(s, 0, sizeof(*s));
	s->display = W_inline;
	s->position = W_static_;
	s->visibility = s->overflow_x = s->overflow_y = W_visible;
	s->white_space = W_normal;
	s->text_align = W_start;
	s->list_type = W_disc;
	s->list_place = W_outside;
	s->box_sizing = W_content_box;
	s->flex_direction = W_row;
	s->flex_wrap = W_nowrap;
	s->justify_content = s->align_content = s->align_items = W_normal;
	s->justify_items = W_normal;
	s->align_self = s->justify_self = W_auto;
	s->collapse = W_separate;
	s->object_fit = W_fill;
	s->table_layout = s->pointer = W_auto;
	s->caption_side = W_top;
	s->word_break = s->overflow_wrap = W_normal;
	s->text_overflow = W_clip;
	s->grid_flow = W_row;
	s->valign = W_baseline;
	s->z_auto = true;
	s->font_size = 16;
	s->weight = 400;
	s->opacity = s->shrink = 1;
	s->color = 0xff000000;
	s->deco_color = s->fill = COLOR_CURRENT;
	s->bg_clip = W_border_box;
	s->outline_color = COLOR_CURRENT;
	s->outline_width = 3;
	s->line_height = word_len(W_normal);
	for (i = 0; i < 4; i++) {
		s->border_color[i] = COLOR_CURRENT;
		s->border_width[i] = 3;
		s->margin[i] = s->padding[i] = s->radius[i] = px(0);
		s->inset[i] = word_len(W_auto);
	}
	s->width = s->height = s->min_width = s->min_height = word_len(W_auto);
	s->max_width = s->max_height = word_len(W_none);
	s->basis = word_len(W_auto);
	s->gap_row = s->gap_column = word_len(W_normal);
	s->indent = px(0);
	s->letter = word_len(W_normal);
	s->move_x = s->move_y = s->also_x = s->also_y = px(0);
	s->spacing_x = s->spacing_y = px(0);
	s->origin.x = s->origin.y = (struct len){ .pct = 50, .word =
	    W_length };
	s->origin.z = px(0);
	s->eye_at = s->origin;
	s->eye = word_len(W_none);
	s->holder = s->snap_stop = W_normal;
	s->wrap_style = s->last_align = s->choose = s->crisp = s->appearance =
	    s->glides = s->bar_width = s->over_x = s->over_y = W_auto;
	s->deco_style = W_solid;
	s->rule_style = s->span_all = W_none;
	s->column_fill = W_balance;
	s->field_size = W_fixed;
	s->tab = 8;
	s->zoom = 1;
	s->rule_color = COLOR_CURRENT;
	s->deco_off = s->deco_thick = s->column_w = word_len(W_auto);
	s->word_gap = word_len(W_normal);
	s->rule_w = px(3);
	s->shape_margin = px(0);
	for (i = 0; i < 4; i++) {
		s->scroll_pad[i] = word_len(W_auto);
		s->scroll_margin[i] = px(0);
	}
	s->spot = s->origin;
}

/* What isn't handed down is as it was in the beginning. */
static void
inherit(struct style *st, const struct style *parent)
{
	size_t i;

	*st = first_style;
	for (i = 0; i < COUNT(props); i++)
		if (props[i].handed_down)
			memcpy((char *)st + props[i].at, (const char *)parent +
			    props[i].at, props[i].size);
	st->icons = parent->icons;
	st->bold = parent->bold;
	st->family = parent->family;
	st->faces = parent->faces;
	st->spacing_y = parent->spacing_y;
	st->vars = parent->vars;
	st->deco_all = parent->deco_all;
	st->deco_color = parent->deco_color;
	st->deco_style = parent->deco_style;
	st->deco_thick = parent->deco_thick;
	st->clip_from = parent->clip_from;
	st->in_w = parent->in_w;
	st->in_h = parent->in_h;
}

/* Lengths with anchor() in them wait until it's known where that is. What they
 * say, or NULL; from: take that one's instead */
static void
by_anchor(struct style *st, const struct prop *p, const char *said,
    const struct style *from)
{
	size_t at = p->at;

	if (at >= offsetof(struct style, inset) && at < offsetof(struct style,
	    inset) + sizeof(st->inset)) {
		at = (at - offsetof(struct style, inset)) /
		    sizeof(st->inset[0]);
		st->by_anchor[at] = from != NULL ? from->by_anchor[at] : said;
	} else if (at == offsetof(struct style, width) || at == offsetof(struct
	    style, height)) {
		at = at == offsetof(struct style, height);
		st->size_anchor[at] = from != NULL ? from->size_anchor[at] :
		    said;
	}
}

static bool
set_from(struct ctx *c, const struct prop *p, const struct style *from)
{
	if (p->size > 0) {
		memcpy((char *)c->st + p->at, (const char *)from + p->at,
		    p->size);
		if (p->call == call_valign)
			c->st->valign_by = from->valign_by;
		else if (p->call == call_z)
			c->st->z_auto = from->z_auto;
		else if (p->call == call_font) {
			c->st->bold = from->bold;
			c->st->weight = from->weight;
			c->st->family = from->family;
			c->st->italic = from->italic;
			c->st->mono = from->mono;
			c->st->icons = from->icons;
			c->st->line_height = from->line_height;
		} else if (p->call == call_font_family) {
			c->st->icons = from->icons;
			c->st->family = from->family;
		} else if (p->call == call_font_weight)
			c->st->bold = from->bold;
		else if (p->call == call_transform) {
			c->st->move_y = from->move_y;
			c->st->transform = from->transform;
			c->st->turns = from->turns;
		}
		else if (p->call == call_translate)
			c->st->also_y = from->also_y;
		if (p->kind == K_LEN)
			by_anchor(c->st, p, NULL, from);
		return true;
	}
	if (p->kind == K_HINT)
		return true;
	if (p->call == call_wrap) {
		c->st->white_space = from->white_space;
		c->st->wrap_style = from->wrap_style;
		return true;
	}
	if (p->call == call_rule) {
		c->st->rule_w = from->rule_w;
		c->st->rule_style = from->rule_style;
		c->st->rule_color = from->rule_color;
		return true;
	}
	if (p->call == call_holder) {
		c->st->holder = from->holder;
		c->st->holder_name = from->holder_name;
		return true;
	}
	if (p->call == call_columns) {
		c->st->columns = from->columns;
		c->st->column_w = from->column_w;
		return true;
	}
	if (p->call == call_border) {
		const char *side;

		for (side = p->words; *side != '\0'; side++) {
			int i = *side - '0';

			c->st->border_width[i] = from->border_width[i];
			c->st->border_style[i] = from->border_style[i];
			c->st->border_color[i] = from->border_color[i];
		}
	} else if (p->call == call_background && strstr(p->name, "mask") !=
	    NULL) {
		c->st->mask_image = from->mask_image;
		c->st->mask_place = from->mask_place;
		c->st->mask_sizes = from->mask_sizes;
		c->st->mask_repeats = from->mask_repeats;
		c->st->mask_clips = from->mask_clips;
		c->st->mask_with = from->mask_with;
	} else if (p->words == NULL && p->call != call_flex) {
		c->st->bg = from->bg;
		c->st->bg_image = from->bg_image;
		c->st->bg_place = from->bg_place;
		c->st->bg_sizes = from->bg_sizes;
		c->st->bg_repeats = from->bg_repeats;
		c->st->bg_clips = from->bg_clips;
		c->st->bg_origins = from->bg_origins;
		c->st->bg_stills = from->bg_stills;
	} else if (p->call == call_flex) {
		c->st->grow = from->grow;
		c->st->shrink = from->shrink;
		c->st->basis = from->basis;
	}
	return true;
}

static uint32_t
shadow_color(const struct shadow *s, const struct style *st)
{
	return s->color == COLOR_CURRENT ? st->color : s->color;
}

/* What a value points to can go before the value does. So it gets its own copy,
 * unless what it's put on has the same already. */
static const char *
own_text(struct arena *a, const char *s, const char *same)
{
	if (s == NULL || s == same)
		return s;
	return same != NULL && strcmp(s, same) == 0 ? same : arena_text(a, s,
	    strlen(s));
}

static void
own_value(struct arena *a, const struct prop *p, struct style *to,
    const struct style *from, const struct style *base)
{
	int i;

#define OWN(f) to->f = own_text(a, to->f, base != NULL ? base->f : NULL)
	if (p->call == call_transform)
		OWN(transform);
	else if (p->kind == K_TEXT || p->call == call_svg || p->call ==
	    call_bg_image) {
		const char **s = (const char **)((char *)to + p->at);

		*s = own_text(a, *s, base != NULL ? *(const char *const *)(
		    (const char *)base + p->at) : NULL);
	} else if (p->call == call_font_family || p->call == call_font)
		OWN(family);
	else if (p->kind == K_LEN) {
		for (i = 0; i < 4; i++)
			OWN(by_anchor[i]);
		for (i = 0; i < 2; i++)
			OWN(size_anchor[i]);
	} else if (p->call == call_shadow && shadows_of(p, to) != NULL &&
	    (base == NULL || shadows_of(p, to) != shadows_of(p, base))) {
		const struct shadows *had = shadows_of(p, to);
		struct shadows *copy = shadows_new(a, had->n);

		memcpy(copy->s, had->s, sizeof(had->s[0]) * (size_t)had->n);
		for (i = 0; i < had->n; i++)
			copy->s[i].color = shadow_color(&had->s[i], from);
		*(const struct shadows **)((char *)to + p->at) = copy;
	}
#undef OWN
}

static bool
set(struct ctx *c, int prop, struct span v)
{
	const struct prop *p;
	void *to;
	struct value x;
	uint32_t color;
	int w;

	if (prop < 0 || v.n == 0)
		return false;
	p = &props[prop];
	if (c->marks != NULL && p->size > 0)
		c->marks[prop] = 1;
	to = (char *)c->st + p->at;
	if (span_is(v, "inherit") || span_is(v, "initial") ||
	    span_is(v, "unset") || span_is(v, "revert") ||
	    span_is(v, "revert-layer")) {
		if (lower(v.s[0]) == 'r')
			return true;
		if (p->size == 0 && p->words != NULL && p->call !=
		    call_border) {
			struct span all = span_of(p->words), one;

			while (span_next(&all, &one, ' '))
				set(c, css_property(intern(one.s, one.n)), v);
			return true;
		}
		if (!span_is(v, "inherit") && !(span_is(v, "unset") &&
		    p->handed_down))
			return set_from(c, p, &first_style);
		set_from(c, p, c->parent);
		/* It may be about to change there. */
		if (!p->handed_down)
			own_value(c->a, p, c->st, c->parent, NULL);
		return true;
	}
	switch (p->kind) {
	case K_WORD:
		if (v.n > 8 && starts(v.s, "-webkit-")) {
			v.s += 8;
			v.n -= 8;
		}
		if (span_is(v, "overlay"))
			v = span_of("auto");
		if (p->at == offsetof(struct style, display))
			c->st->old_box = span_is(v, "box") || span_is(v,
			    "inline-box");
		if (p->at == offsetof(struct style, floating) || p->at ==
		    offsetof(struct style, clear))
			v = span_is(v, "inline-start") ? span_of("left") :
			    span_is(v, "inline-end") ? span_of("right") : v;
		if (p->at == offsetof(struct style, appearance) && !span_is(v,
		    "none"))
			v = span_of("auto");
		if (span_is(v, "box") || span_is(v, "-ms-flexbox"))
			v = span_of("flex");
		if (span_is(v, "inline-box"))
			v = span_of("inline-flex");
		if (starts(v.s, "safe ") || starts(v.s, "last ")) {
			v.s += 5;
			v.n -= 5;
		} else if (starts(v.s, "first ") && v.n > 6) {
			v.s += 6;
			v.n -= 6;
		} else if (starts(v.s, "unsafe ") && v.n > 7) {
			v.s += 7;
			v.n -= 7;
		}
		w = word_find(v, p->words);
		if (w < 0 && p->at == offsetof(struct style, grid_flow))
			w = starts(v.s, "column") ? W_column : find_in(v.s,
			    "dense") != NULL ? W_dense : -1;
		if (w < 0)
			return false;
		*(uint8_t *)to = (uint8_t)w;
		return true;
	case K_LEN: {
		const char *words = p->words;
		bool positive = words != NULL && *words == '+';
		struct span in, one, two;

		if (positive)
			words++;
		/* calc-size(auto, size) is auto, as nothing moves here. */
		if (span_call(v, "calc-size", &in) && span_next(&in, &one,
		    ','))
			v = one;
		w = words != NULL ? word_find(v, words) : -1;
		if (w >= 0) {
			by_anchor(c->st, p, NULL, NULL);
			*(struct len *)to = word_len((enum word)w);
			return true;
		}
		if (positive && *words != '\0' && (span_is(v, "stretch") ||
		    span_is(v, "-webkit-fill-available") ||
		    span_is(v, "-moz-available"))) {
			*(struct len *)to = (struct len){ .pct = 100,
			    .word = W_length };
			return true;
		}
		by_anchor(c->st, p, NULL, NULL);
		if (v.s[v.n - 1] == ')' && find_in(v.s, "anchor") != NULL &&
		    find_in(v.s, "anchor") < v.s + v.n) {
			bool side = p->at >= offsetof(struct style, inset) &&
			    p->at < offsetof(struct style, inset) +
			    sizeof(c->st->inset);

			if (!side && p->at != offsetof(struct style, width) &&
			    p->at != offsetof(struct style, height))
				return false;
			by_anchor(c->st, p, keep(c, v), NULL);
			*(struct len *)to = side ? px(0) : word_len(W_auto);
			return true;
		}
		if (span_call(v, "fit-content", &in)) {
			*(struct len *)to = word_len(W_fit_content);
			return true;
		}
		if (p->at == offsetof(struct style, spacing_x) &&
		    span_next(&v, &one, ' ')) {
			two = one;
			span_next(&v, &two, ' ');
			if (!value_read(c->st, c->around, c->root_size, one,
			    &x))
				return false;
			c->st->spacing_x = x.length ? x.l : px(0);
			if (value_read(c->st, c->around, c->root_size, two,
			    &x))
				c->st->spacing_y = x.length ? x.l : px(0);
			return true;
		}
		if (positive && *words == '\0' && span_next(&v, &one, ' '))
			v = one;	/* the first radius of two */
		if (!value_read(c->st, c->around, c->root_size, v, &x) ||
		    (!x.length && x.n != 0))
			return false;
		if (!x.length)
			x.l = px(0);
		if (positive && x.l.op == 0 && (x.l.px < 0 || x.l.pct < 0) &&
		    x.l.px * x.l.pct >= 0) {
			if (v.s[v.n - 1] != ')')
				return false;
			x.l = px(0);
		}
		*(struct len *)to = x.l;
		return true;
	}
	case K_HINT:
		return true;
	case K_COLOR:
		if (p->words != NULL && span_is(v, p->words)) {
			*(uint32_t *)to = 0;
			return true;
		}
		if (!color_read(v, p->early ? c->parent->color : COLOR_CURRENT,
		    c->dark, &color, 0))
			return false;
		*(uint32_t *)to = color;
		return true;
	case K_NUMBER:
	case K_INT:
		if (!value_read(c->st, c->around, c->root_size, v, &x) ||
		    x.length)
			return false;
		if (p->kind == K_INT)
			*(int *)to = (int)fmaxf(fminf(x.n, 1e6f), -1e6f);
		else
			*(float *)to = fmaxf(x.n, 0);
		return true;
	case K_TEXT:
		*(const char **)to = span_is(v, "none") || span_is(v,
		    "auto") ? NULL : keep(c, v);
		return true;
	case K_CALL:
		return p->call(c, p, v);
	}
	return false;
}

bool
css_font(const char *text, struct style *to)
{
	struct surround around = { 1000, 800, 1, false, false };
	struct arena a = { 0 };
	struct ctx c = { .around = &around, .a = &a, .st = to, .parent =
	    &first_style, .root_size = 16 };
	struct style was = *to;
	bool r;

	first_make();
	*to = first_style;
	r = set(&c, css_property(intern("font", 4)), (struct span){ text, strlen(text) });
	if (!r)
		*to = was;
	else
		to->faces = faces_for(to->family, to->weight, to->italic);
	to->family = NULL;		/* it goes away */
	arena_free(&a);
	return r;
}

bool
css_knows(const char *name, struct span value)
{
	struct surround around = { 1000, 800, 1, false, false };
	struct arena a = { 0 };
	struct style st;
	struct ctx c = { .around = &around, .a = &a, .st = &st, .parent =
	    &first_style, .root_size = 16 };
	bool r;

	first_make();
	st = first_style;
	r = set(&c, css_property(name), value);
	arena_free(&a);
	return r;
}


/* ---- Variables ---- */

struct vars {
	const struct vars *outer;
	const struct style *of;		/* the element that they were set on */
	int size;			/* a power of 2 */
	struct { const char *name, *value; } v[];
};

static unsigned
var_slot(const char *name, int size)
{
	return (unsigned)(((uintptr_t)name >> 4) * 2654435761u >> 7) &
	    (unsigned)(size - 1);
}

/* What @property said: a table like the others, in which \2 before the value
 * is for one that isn't handed down. */
static struct vars *known;

static const char *
var_get(const struct vars *vars, const char *name, const struct style *st)
{
	const char *value = NULL;
	unsigned h;

	if (known != NULL)
		for (h = var_slot(name, known->size); known->v[h].name != NULL;
		    h = (h + 1) & (unsigned)(known->size - 1))
			if (known->v[h].name == name) {
				value = known->v[h].value;
				break;
			}
	if (value != NULL && *value == '\2') {
		value++;
		if (vars == NULL || vars->of != st)
			return value;
		for (h = var_slot(name, vars->size); vars->v[h].name != NULL;
		    h = (h + 1) & (unsigned)(vars->size - 1))
			if (vars->v[h].name == name)
				return *vars->v[h].value == '\1' ? value :
				    vars->v[h].value;
		return value;
	}
	for (; vars != NULL; vars = vars->outer)
		for (h = var_slot(name, vars->size); vars->v[h].name != NULL;
		    h = (h + 1) & (unsigned)(vars->size - 1))
			if (vars->v[h].name == name)
				return *vars->v[h].value == '\1' && value !=
				    NULL ? value : vars->v[h].value;
	return value;
}

const char *
css_var(const struct style *st, const char *name)
{
	const char *v = var_get(st->vars, name, st);

	return v != NULL && *v == '\1' ? NULL : v;
}

/* From all sheets */
static void
known_make(struct arena *a, struct sheet *const *sheets, int nsheets)
{
	int n = 0, size, i, k, many;
	const struct known_var *v;
	unsigned h;

	known = NULL;
	for (i = 0; i < nsheets; i++)
		n += css_vars(sheets[i], &v);
	if (n == 0)
		return;
	for (size = 4; size < n * 2; size *= 2)
		;
	known = arena_get(a, sizeof(*known) + sizeof(known->v[0]) *
	    (size_t)size);
	known->size = size;
	for (i = 0; i < nsheets; i++) {
		many = css_vars(sheets[i], &v);
		for (k = 0; k < many; k++, v++) {
			struct buf b = { 0 };

			for (h = var_slot(v->name, size); known->v[h].name !=
			    NULL && known->v[h].name != v->name; h = (h + 1) &
			    (unsigned)(size - 1))
				;
			if (!v->handed_down)
				buf_char(&b, '\2');
			buf_str(&b, v->value != NULL ? v->value : "\1");
			known->v[h].name = v->name;
			known->v[h].value = arena_text(a, b.p, b.n);
			buf_free(&b);
		}
	}
}

/* Put in what the variables stand for. False if one is missing. */
static bool
var_fill(const struct vars *vars, const struct style *st, const char *p,
    const char *end, struct buf *out, int deep)
{
	const char *q, *close, *name_end, *value;

	if (deep > 20 || out->n > 32768)
		return false;
	while (p < end) {
		struct buf b = { 0 };
		bool ok;

		for (q = p; q < end && !(lower(*q) == 'v' && starts(q,
		    "var(") && (q == p || !(is_alpha(q[-1]) || q[-1] ==
		    '-'))); q++)
			;
		buf_add(out, p, (size_t)(q - p));
		if (q >= end)
			return true;
		q += 4;
		close = css_scan(q, end, ")");
		while (q < close && is_space(*q))
			q++;
		name_end = css_scan(q, close, ",");
		p = close < end ? close + 1 : end;
		for (close = name_end; close > q && is_space(close[-1]);
		    close--)
			;
		value = var_get(vars, intern(q, (size_t)(close - q)), st);
		if (value != NULL && *value != '\1') {
			buf_add(&b, "", 0);
			ok = var_fill(vars, st, value, value + strlen(value), &b,
			    deep + 1);
			if (ok)
				buf_add(out, b.p, b.n);
			buf_free(&b);
			if (ok)
				continue;
		}
		if (name_end >= p || *name_end != ',')
			return false;
		close = p > name_end && p[-1] == ')' ? p - 1 : p;
		if (!var_fill(vars, st, name_end + 1, close, out, deep + 1))
			return false;
	}
	return true;
}

/* ---- An element's style ---- */

enum { FOUND_MOST = 1024 };

struct job {
	struct ctx c;
	struct finder *usual, *own;
	const struct doc *d;
	bool (*visited)(const char *);
	struct motions *moving;
	struct found found[FOUND_MOST];
	struct found usual_found[256];
	/* For what's made already: where that is (or NULL), what was found for
	 * this one, and what stands for the style of its parent */
	struct ready_made *ready;
	uint64_t from;
	const struct style *like;
};

static void
apply(struct ctx *c, const struct decl *d, bool early)
{
	float size = c->st->font_size;

	if (!d->custom && props[d->prop].call == call_all) {
		int i;

		for (i = 0; i < COUNT(props); i++)
			if (props[i].size > 0 && props[i].early == early)
				set(c, i, span_of(d->value));
		if (!early)
			c->st->font_size = size;
		return;
	}
	/* font is more than the size, and all that has its turn later. */
	if (d->custom || (props[d->prop].early != early && props[d->prop].call
	    != call_font))
		return;
	if (d->has_var) {
		struct buf b = { 0 };
		const char *p, *end;

		buf_add(&b, "", 0);
		if (var_fill(c->st->vars, c->st, d->value, d->value +
		    strlen(d->value), &b, 0)) {
			for (p = b.p; is_space(*p); p++)
				;
			for (end = b.p + b.n; end > p && is_space(end[-1]);
			    end--)
				;
			set(c, d->prop, (struct span){ p, (size_t)(end - p) });
		}
		buf_free(&b);
	} else
		set(c, d->prop, span_of(d->value));
	if (!early)
		c->st->font_size = size;
}

static void
set_name(struct ctx *c, const char *name, const char *value)
{
	set(c, css_property(intern(name, strlen(name))), span_of(value));
}

/* width="50%" and so on */
static void
set_size(struct ctx *c, const char *name, const char *v)
{
	char text[48];
	float n;
	char *end;

	while (is_space(*v))
		v++;
	if (!is_digit(*v) && *v != '.')
		return;
	n = strtof(v, &end);
	if (*end == '*' || !isfinite(n))
		return;
	snprintf(text, sizeof(text), "%g%s", n, *end == '%' ? "%" : "px");
	set_name(c, name, text);
}

static void
old_color(struct ctx *c, const char *name, const char *v)
{
	char text[16];
	uint32_t color;

	while (is_space(*v))
		v++;
	if (color_read(span_of(v), 0, false, &color, 0))
		set_name(c, name, v);
	else if (strlen(v) == 6 && strspn(v, "0123456789abcdefABCDEF") == 6) {
		snprintf(text, sizeof(text), "#%s", v);
		set_name(c, name, text);
	}
}

/* What old pages say with attributes */
static void
old_ways(struct ctx *c, const struct node *n)
{
	const struct node *up;
	const char *v;
	enum tag t = n->tag;
	bool cell = t == TAG_td || t == TAG_th;

	/* In a picture, things turn around its corner. */
	if (n->space == SPACE_SVG && t != TAG_svg) {
		c->st->origin.x = c->st->origin.y = px(0);
		return;
	}
	if (n->nattrs == 0 && !cell && t != TAG_li)
		return;
	if (t == TAG_img || t == TAG_table || cell || t == TAG_video || t == TAG_iframe || t == TAG_hr || t == TAG_col ||
	    t == TAG_colgroup || t == TAG_svg || t == TAG_object ||
	    t == TAG_embed || t == TAG_tr || t == TAG_marquee || (t ==
	    TAG_input && (v = node_attr(n, "type")) != NULL && same(v,
	    "image"))) {
		if ((v = node_attr(n, "width")) != NULL && t != TAG_tr)
			set_size(c, "width", v);
		if ((v = node_attr(n, "height")) != NULL)
			set_size(c, "height", v);
	}
	if (t == TAG_iframe && (v = node_attr(n, "frameborder")) != NULL &&
	    atoi(v) == 0 && !same(v, "yes"))
		set_name(c, "border-width", "0");
	if (t == TAG_img || t == TAG_video || t == TAG_canvas) {
		const char *w = node_attr(n, "width"), *h =
		    node_attr(n, "height");

		if (w != NULL && h != NULL && atof(w) > 0 && atof(h) > 0 &&
		    strchr(w, '%') == NULL && strchr(h, '%') == NULL)
			c->st->ratio = (float)(atof(w) / atof(h));
	}
	if ((v = node_attr(n, "bgcolor")) != NULL)
		old_color(c, "background-color", v);
	if ((v = node_attr(n, "background")) != NULL && (t == TAG_body ||
	    t == TAG_table || cell || t == TAG_tr) && *v != '\0') {
		char *url = xprintf("url(\"%s\")", v);

		set_name(c, "background-image", url);
		free(url);
	}
	if (t == TAG_body && (v = node_attr(n, "text")) != NULL)
		old_color(c, "color", v);
	if (t == TAG_a)
		for (up = n->parent; up != NULL; up = up->parent)
			if (up->tag == TAG_body && (v = node_attr(up,
			    "link")) != NULL)
				old_color(c, "color", v);
	if (t == TAG_font) {
		static const char *const sizes[] = { "10px", "13px", "16px",
		    "18px", "24px", "32px", "48px" };

		if ((v = node_attr(n, "color")) != NULL)
			old_color(c, "color", v);
		if ((v = node_attr(n, "face")) != NULL)
			set_name(c, "font-family", v);
		if ((v = node_attr(n, "size")) != NULL) {
			int k = atoi(v);

			if (*v == '+' || *v == '-')
				k += 3;
			k = k < 1 ? 1 : k > 7 ? 7 : k;
			set_name(c, "font-size", sizes[k - 1]);
		}
	}
	if ((v = node_attr(n, "align")) != NULL) {
		if (t == TAG_img || t == TAG_iframe || t == TAG_object) {
			if (same(v, "left") || same(v, "right"))
				set_name(c, "float", v);
			else if (same(v, "middle") || same(v, "top"))
				set_name(c, "vertical-align", v);
		} else if (t == TAG_table) {
			if (same(v, "center")) {
				set_name(c, "margin-left", "auto");
				set_name(c, "margin-right", "auto");
			} else if (same(v, "left") || same(v, "right"))
				set_name(c, "float", v);
		} else if (t == TAG_hr) {
			if (same(v, "left"))
				set_name(c, "margin-left", "0");
			else if (same(v, "right"))
				set_name(c, "margin-right", "0");
		} else if (t != TAG_input)
			set_name(c, "text-align", same(v, "middle") ?
			    "center" : v);
	}
	if ((v = node_attr(n, "valign")) != NULL)
		set_name(c, "vertical-align", same(v, "center") ? "middle" :
		    v);
	if (node_attr(n, "nowrap") != NULL && cell)
		set_name(c, "white-space", "nowrap");
	if (t == TAG_hr && ((v = node_attr(n, "color")) != NULL)) {
		old_color(c, "border-color", v);
		old_color(c, "background-color", v);
	}
	if (t == TAG_hr && (v = node_attr(n, "size")) != NULL)
		set_size(c, "height", v);
	if (t == TAG_br && (v = node_attr(n, "clear")) != NULL)
		set_name(c, "clear", same(v, "all") ? "both" : v);
	if ((t == TAG_ol || t == TAG_li || t == TAG_ul) &&
	    (v = node_attr(n, "type")) != NULL)
		set_name(c, "list-style-type", strcmp(v, "a") == 0 ?
		    "lower-alpha" : strcmp(v, "A") == 0 ? "upper-alpha" :
		    strcmp(v, "i") == 0 ? "lower-roman" : strcmp(v, "I") == 0 ?
		    "upper-roman" : strcmp(v, "1") == 0 ? "decimal" : v);
	if (t == TAG_img) {
		if ((v = node_attr(n, "hspace")) != NULL) {
			set_size(c, "margin-left", v);
			set_size(c, "margin-right", v);
		}
		if ((v = node_attr(n, "vspace")) != NULL) {
			set_size(c, "margin-top", v);
			set_size(c, "margin-bottom", v);
		}
		if ((v = node_attr(n, "border")) != NULL && atoi(v) > 0) {
			set_name(c, "border-style", "solid");
			set_size(c, "border-top-width", v);
			set_size(c, "border-right-width", v);
			set_size(c, "border-bottom-width", v);
			set_size(c, "border-left-width", v);
		}
	}
	if (t == TAG_table) {
		if ((v = node_attr(n, "cellspacing")) != NULL)
			set_size(c, "border-spacing", v);
		if ((v = node_attr(n, "border")) != NULL && atoi(v) > 0) {
			set_name(c, "border-style", "outset");
			set_name(c, "border-color", "#999");
			set_size(c, "border-top-width", v);
			set_size(c, "border-right-width", v);
			set_size(c, "border-bottom-width", v);
			set_size(c, "border-left-width", v);
		}
	}
	if (cell) {
		for (up = n->parent; up != NULL && up->tag != TAG_table;
		    up = up->parent)
			;
		if (up != NULL && up->nattrs > 0) {
			if ((v = node_attr(up, "cellpadding")) != NULL) {
				set_size(c, "padding-top", v);
				set_size(c, "padding-right", v);
				set_size(c, "padding-bottom", v);
				set_size(c, "padding-left", v);
			}
			v = node_attr(up, "border");
			if (v != NULL && (atoi(v) > 0 || *v == '\0'))
				set_name(c, "border", "1px inset #999");
		}
	}

}

/* The variables that these rules set, on top of the ones from outside */
static void
vars_make(struct job *j, struct style *st, const struct found *found, int n,
    const struct decl *own, int nown, char pseudo)
{
	struct arena *a = j->c.a;
	int count = 0, size, i, k;
	struct vars *v;

	for (i = 0; i < n; i++)
		if (found[i].pseudo == pseudo)
			for (k = 0; k < found[i].n; k++)
				count += found[i].decls[k].custom;
	for (k = 0; k < nown; k++)
		count += own[k].custom;
	if (count == 0)
		return;
	for (size = 4; size < count * 2; size *= 2)
		;
	v = arena_get(a, sizeof(*v) + sizeof(v->v[0]) * (size_t)size);
	v->outer = st->vars;
	v->of = st;
	v->size = size;
	for (i = 0; i <= n; i++) {
		const struct decl *d = i < n ? found[i].decls : own;
		int nd = i < n ? found[i].n : nown;

		if (i < n && found[i].pseudo != pseudo)
			continue;
		for (k = 0; k < nd; k++) {
			unsigned h;

			if (!d[k].custom)
				continue;
			for (h = var_slot(d[k].name, size); v->v[h].name !=
			    NULL && v->v[h].name != d[k].name; h = (h + 1) &
			    (unsigned)(size - 1))
				;
			v->v[h].name = d[k].name;
			v->v[h].value = same(d[k].value, "initial") ? "\1" :
			    same(d[k].value, "inherit") ?
			    var_get(v->outer, d[k].name, st) : d[k].value;
			if (v->v[h].value == NULL)
				v->v[h].value = "\1";
		}
	}
	/* What they're made of is known here, not further in. */
	for (i = 0; i < size; i++) {
		struct buf b = { 0 };

		if (v->v[i].name == NULL || find_in(v->v[i].value, "var(") ==
		    NULL)
			continue;
		buf_add(&b, "", 0);
		if (var_fill(v, st, v->v[i].value, v->v[i].value +
		    strlen(v->v[i].value), &b, 0))
			v->v[i].value = arena_text(a, b.p, b.n);
		else
			v->v[i].value = "\1";
		buf_free(&b);
	}
	st->vars = v;
}

static void
finish(struct ctx *c, const struct node *n, bool pseudo)
{
	struct style *s = c->st;
	int i;

	for (i = 0; i < 4; i++) {
		if (s->border_color[i] == COLOR_CURRENT)
			s->border_color[i] = s->color;
		if (s->border_style[i] == W_none || s->border_style[i] ==
		    W_hidden)
			s->border_width[i] = 0;
		else if (s->border_width[i] > 0 && s->border_width[i] < 1)
			s->border_width[i] = 1;
		else
			s->border_width[i] = floorf(s->border_width[i]);
	}
	if (s->bg == COLOR_CURRENT)
		s->bg = s->color;
	s->inline_level = s->display == W_inline || s->display ==
	    W_inline_block || s->display == W_inline_flex ||
	    s->display == W_inline_grid || s->display == W_inline_table;
	if (s->position == W_absolute || s->position == W_fixed)
		s->floating = W_none;
	if (s->deco != 0 || s->deco_color == COLOR_CURRENT) {
		if (s->deco_color == COLOR_CURRENT)
			s->deco_color = s->deco != 0 || c->parent->deco_all ==
			    0 ? s->color : c->parent->deco_color;
	}
	/* Lines under text go through what's inside, but not into boxes. */
	if (s->floating != W_none || s->position == W_absolute ||
	    s->position == W_fixed || s->display == W_inline_block ||
	    s->display == W_inline_flex || s->display == W_inline_table)
		s->deco_all = 0;
	s->deco_all |= s->deco;
	if (s->clamp > 0 && s->old_box)
		s->display = s->inline_level ? W_inline_block : W_flow_root;
	else
		s->clamp = 0;
	backs(c);
	css_settle(s);
	if (s->bg_clip == W_text)
		s->clip_from = s;
	if (n->over != 0 && !pseudo) {
		if (s->position != W_fixed)
			s->position = W_absolute;
		if (s->display == W_contents)
			s->display = W_block;
	}
	if (s->floating != W_none || s->position == W_absolute ||
	    s->position == W_fixed || (!pseudo && n->tag == TAG_html) ||
	    c->parent->items)
		switch (s->display) {
		case W_inline: case W_inline_block:
			s->display = W_block;
			break;
		case W_inline_flex:
			s->display = W_flex;
			break;
		case W_inline_grid:
			s->display = W_grid;
			break;
		case W_inline_table:
			s->display = W_table;
			break;
		case W_table_row: case W_table_cell: case W_table_row_group:
			s->display = W_block;
			break;
		case W_contents:	/* has no box to place */
			if (!pseudo && n->tag == TAG_html)
				s->display = W_block;
			break;
		default:
			break;
		}
	s->items = s->display == W_flex || s->display == W_inline_flex ||
	    s->display == W_grid || s->display == W_inline_grid ||
	    (s->display == W_contents && c->parent->items);
	/* One that scrolls in one direction can't be open in the other. */
	if (s->overflow_x == W_visible && s->overflow_y != W_visible &&
	    s->overflow_y != W_clip)
		s->overflow_x = W_auto;
	if (s->overflow_y == W_visible && s->overflow_x != W_visible &&
	    s->overflow_x != W_clip)
		s->overflow_y = W_auto;
}

/* Does it say how a field's edge or inside looks? */
static bool
looks_own(const struct decl *d)
{
	const char *name = d->name;

	return (strncmp(name, "border", 6) == 0 && strstr(name, "radius") ==
	    NULL) || strncmp(name, "background", 10) == 0 || strstr(name,
	    "appearance") != NULL;
}

/* Ours have more room around their text than what pages are made for, so one
 * that a page draws itself gets the usual one. */
static void
field_room(struct job *j, const struct decl *own, int nown, int nfound)
{
	struct style *st = j->c.st;
	float zoom = j->c.around->zoom, side = st->padding[LEFT].px / zoom;
	bool looks = false;
	int i, k;

	if (side < 5.9f)
		return;
	for (i = 0; i < nown && !looks; i++)
		looks = looks_own(&own[i]);
	for (i = 0; i < nfound && !looks; i++)
		for (k = 0; j->found[i].pseudo == 0 && k < j->found[i].n &&
		    !looks; k++)
			looks = looks_own(&j->found[i].decls[k]);
	if (!looks)
		return;
	st->padding[TOP].px = st->padding[BOTTOM].px = zoom;
	st->padding[LEFT].px = st->padding[RIGHT].px = side > 7 ? 6 * zoom : 2 *
	    zoom;
}

/* The room in the nearest container, for lengths like 50cqw */
static void
holder_room(struct style *st, const struct node *n)
{
	const struct node *up = flat_up(n);

	if (up == NULL || up->style == NULL || up->style->holder == W_normal ||
	    up->hold_w <= 0)
		return;
	st->in_w = up->hold_w;
	if (up->style->holder == W_size)
		st->in_h = up->hold_h;
}

static uint64_t
stir(uint64_t h, uint64_t v)
{
	h = (h ^ v) * 11400714819323198485u;
	return h ^ h >> 29;
}

/* ---- The same again ----
 * Most elements look like others: with the same rules, and in one that looks
 * the same, it comes out the same. So each style is kept as it was made. */

struct ready_made {
	struct one_ready {
		uint64_t key;
		struct style *st;	/* or NULL: none */
		bool dark, own_vars;
	} *all;
	int n, room;			/* a power of 2 */
};

/* Does old_ways() do anything for it? */
static bool
in_old_ways(const struct node *n)
{
	static const char *const said[] = { "width", "height", "frameborder",
	    "bgcolor", "background", "text", "link", "color", "face", "size",
	    "align", "valign", "nowrap", "clear", "type", "hspace", "vspace",
	    "border", "cellpadding", "cellspacing", "dir", "hidden", "start",
	    "value", "rows", "cols", "wrap", "lang", "fill", "stroke" };
	static const char *name[COUNT(said)];
	int i, k;

	if (n->space == SPACE_SVG)
		return true;
	if (n->tag == TAG_td || n->tag == TAG_th || n->tag == TAG_li)
		return true;
	if (name[0] == NULL)
		for (i = 0; i < COUNT(said); i++)
			name[i] = intern(said[i], strlen(said[i]));
	for (i = 0; i < n->nattrs; i++)
		for (k = 0; k < COUNT(said); k++)
			if (n->attrs[i].name == name[k])
				return true;
	return false;
}

static struct one_ready *
ready_find(struct ready_made *r, uint64_t key)
{
	size_t i, k;
	int room = r->room;

	if (r->n * 2 >= room) {
		struct one_ready *old = r->all;

		r->room = room > 0 ? room * 2 : 1024;
		r->all = xcalloc((size_t)r->room, sizeof(*r->all));
		for (i = 0; i < (size_t)room; i++) {
			if (old[i].st == NULL)
				continue;
			for (k = old[i].key >> 20; r->all[k & (size_t)(r->room -
			    1)].st != NULL; k++)
				;
			r->all[k & (size_t)(r->room - 1)] = old[i];
		}
		free(old);
	}
	for (k = key >> 20; r->all[k & (size_t)(r->room - 1)].st != NULL &&
	    r->all[k & (size_t)(r->room - 1)].key != key; k++)
		;
	return &r->all[k & (size_t)(r->room - 1)];
}

/* What was made before, for st. True if there's such a one */
static bool
ready_take(struct job *j, struct style *st, const struct style *parent,
    const struct one_ready *r)
{
	const struct vars *v;
	struct vars *own;
	size_t size;

	if (r->st == NULL)
		return false;
	*st = *r->st;
	j->c.dark = r->dark;
	if (!r->own_vars) {
		st->vars = parent->vars;
		return true;
	}
	/* The variables are its own. */
	v = r->st->vars;
	size = sizeof(*v) + sizeof(v->v[0]) * (size_t)v->size;
	own = arena_get(j->c.a, size);
	memcpy(own, v, size);
	own->of = st;
	own->outer = parent->vars;
	st->vars = own;
	return true;
}

static struct style *
make(struct job *j, const struct node *n, const struct style *parent,
    int nusual, int nfound, char pseudo, const struct style *was)
{
	struct ctx *c = &j->c;
	struct style *st = arena_get(c->a, sizeof(*st));
	struct decl *own = NULL;
	struct one_ready *ready = NULL;
	const struct node *up;
	const char *text;
	int nown = 0, i, k, early, from, to;
	uint64_t key = 0;
	bool dark = c->dark;

	if (pseudo == 0)
		((struct node *)(uintptr_t)n)->like = NULL;
	up = pseudo == 0 ? flat_up(n) : NULL;
	if (j->ready != NULL && j->like != NULL && parent->clip_from == NULL &&
	    n->over == 0 && (pseudo != 0 || (!in_old_ways(n) && (up == NULL ||
	    up->style == NULL || up->style->holder == W_normal)))) {
		union { float f; uint32_t u; } size = { c->root_size };

		key = stir(stir(j->from, (uintptr_t)j->like), (uint64_t)n->tag
		    << 16 | (uint64_t)n->space << 9 | (uint64_t)dark << 8 |
		    (uint8_t)pseudo);
		/* That of <html> is what it is without any. */
		if (n->tag != TAG_html || pseudo != 0)
			key = stir(key, size.u);
		text = pseudo == 0 ? node_attr(n, "style") : NULL;
		if (text != NULL && (!j->d->no_style_attrs ||
		    n->styled_by_script))
			for (; *text != '\0'; text++)
				key = (key ^ (uint8_t)*text) * 1099511628211u;
		key = stir(key, 77);
		ready = ready_find(j->ready, key);
		if (ready_take(j, st, parent, ready)) {
			c->st = st;
			c->parent = parent;
			c->base = j->d->base;
			if (pseudo == 0 && n->tag == TAG_html) {
				c->root_size = root_size = st->font_size;
				last_around.dark = c->dark;
			}
			goto made;
		}
	}
	c->st = st;
	c->parent = parent;
	inherit(st, parent);
	if (pseudo == 0)
		holder_room(st, n);
	if (pseudo == 0 && (text = node_attr(n, "style")) != NULL &&
	    (!j->d->no_style_attrs || n->styled_by_script))
		own = css_inline(text, c->a, &nown);
	vars_make(j, st, j->found, nfound, own, nown, pseudo);
	/* First what others depend on, like the size of letters. */
	for (early = 1; early >= 0; early--) {
		c->base = j->d->base;
		for (i = 0; i < nusual; i++)
			if (j->usual_found[i].pseudo == pseudo)
				for (k = 0; k < j->usual_found[i].n; k++)
					apply(c, &j->usual_found[i].decls[k],
					    early);
		if (pseudo == 0)
			old_ways(c, n);
		if (pseudo == 0 && !early && (n->tag == TAG_input || n->tag ==
		    TAG_button || n->tag == TAG_select || n->tag ==
		    TAG_textarea))
			field_room(j, own, nown, nfound);
		for (i = 0; i < nfound; i++) {
			if (j->found[i].pseudo != pseudo)
				continue;
			c->base = j->found[i].base;
			for (k = 0; k < j->found[i].n; k++)
				if (!j->found[i].decls[k].important)
					apply(c, &j->found[i].decls[k], early);
		}
		c->base = j->d->base;
		for (k = 0; k < nown; k++)
			if (!own[k].important)
				apply(c, &own[k], early);
		/* With !important, the layers count the other way around. */
		for (to = nfound; to > 0; to = from) {
			for (from = to; from > 0 && j->found[from - 1].layer ==
			    j->found[to - 1].layer; from--)
				;
			for (i = from; i < to; i++) {
				const struct found *f = &j->found[i];

				if (f->pseudo != pseudo)
					continue;
				c->base = f->base;
				for (k = 0; k < f->n; k++)
					if (f->decls[k].important)
						apply(c, &f->decls[k], early);
			}
		}
		c->base = j->d->base;
		for (k = 0; k < nown; k++)
			if (own[k].important)
				apply(c, &own[k], early);
		for (i = 0; i < nusual; i++)
			for (k = 0; j->usual_found[i].pseudo == pseudo && k <
			    j->usual_found[i].n; k++)
				if (j->usual_found[i].decls[k].important)
					apply(c, &j->usual_found[i].decls[k],
					    early);
		if (early && pseudo == 0 && n->tag == TAG_html) {
			c->root_size = root_size = st->font_size;
			last_around.dark = c->dark;
		}
	}
	finish(c, n, pseudo != 0);
	if (ready != NULL && st->clip_from == NULL) {
		ready->key = key;
		ready->st = arena_get(c->a, sizeof(*st));
		*ready->st = *st;
		ready->dark = c->dark;
		ready->own_vars = st->vars != NULL && st->vars->of == st;
		j->ready->n++;
	} else
		ready = NULL;
made:
	if (ready != NULL && pseudo == 0)
		((struct node *)(uintptr_t)n)->like = ready->st;
	if (j->moving != NULL) {
		struct style *now = motion_style(j->moving, c, (struct node *)
		    (uintptr_t)n, pseudo, was);

		if (now != st && pseudo == 0)
			((struct node *)(uintptr_t)n)->like = NULL;
		st = now;
	}
	return st;
}

static struct sheet *usual_sheet;
static bool any_holders;	/* some element is a container */
static bool page_dark;

/* ::selection is often for all elements, so the last one made is likely to be
 * the right one. Its color is COLOR_CURRENT if it doesn't say one. */
struct chosen {
	uint64_t from;
	const struct vars *vars;
	struct style *st;
};

static struct style *
chosen_look(struct job *j, const struct node *n, int nfound,
    struct chosen *last)
{
	struct style blank = first_style;
	uint64_t h = 1;
	int i;

	for (i = 0; i < nfound; i++)
		if (j->found[i].pseudo == 's')
			h = (h ^ (uintptr_t)j->found[i].decls) *
			    11400714819323198485u;
	if (last->st != NULL && last->from == h && last->vars ==
	    n->style->vars)
		return last->st;
	blank.color = COLOR_CURRENT;
	blank.vars = n->style->vars;
	j->like = NULL;
	last->st = make(j, n, &blank, 0, nfound, 's', NULL);
	j->like = n->like;
	last->from = h;
	last->vars = n->style->vars;
	return last->st;
}

/* The index of its root says which one it is: + 1, or 0. */
struct scope {
	const struct node *root;
	struct finder *f;
	uint64_t ids;			/* of its sheets, mixed */
};

/* What stays from one time to the next one: the styles, as long as what they're
 * made from is the same */
struct kept {
	struct arena a;
	struct pool pool;
	size_t size;			/* of all styles, when they were new */
	uint32_t run;
	uint64_t *ids;			/* of the sheets */
	int nids;
	struct surround around;
	const struct doc *d;
	char *base;
	bool dark;
	struct finder *usual, *own;
	struct scope *scopes;		/* of shadow trees that have sheets */
	int nscopes;
	struct vars *known;
	struct { const struct node *n, *root; struct crowd c; } *above;
	int room;
	struct reach *reach;
	struct told *told;
	int turn;			/* of the fonts */
	bool dark_said;			/* what <meta> says */
	int news;			/* NEWS_... */
	struct node **new;		/* these have other styles */
	int nnew, new_room;
	struct placed *placed;		/* some of them */
	int nplaced, placed_room;
	struct light *light;		/* see css_light() */
	int nlight, light_room;
	struct ready_made ready;
};

void
css_kept_free(struct kept *k)
{
	if (k == NULL)
		return;
	arena_free(&k->a);
	free(k->pool.v);
	finder_free(k->usual);
	finder_free(k->own);
	while (k->nscopes > 0)
		finder_free(k->scopes[--k->nscopes].f);
	free(k->scopes);
	free(k->ids);
	free(k->base);
	free(k->above);
	reach_free(k->reach);
	told_free(k->told);
	free(k->new);
	free(k->placed);
	free(k->light);
	free(k->ready.all);
	free(k);
}

/* Until all is styled the next time, what's marked doesn't matter. */
void
css_forget(struct kept *k)
{
	if (k == NULL)
		return;
	reach_free(k->reach);
	k->reach = NULL;
}

/* One finder for the page and one for each shadow tree. Those whose sheets
 * are the same stay, unless all is new. */
static void
finders_make(struct kept *k, struct sheet *const *sheets,
    const struct node *const *roots, int n, const struct surround *around,
    bool all)
{
	struct scope *old = k->scopes, *new = xcalloc((size_t)n + 1,
	    sizeof(*new));
	struct sheet **mine = xmalloc(sizeof(*mine) * (size_t)(n + 1));
	int i, j, m, count = 0, nold = k->nscopes, at;

	for (i = m = 0; i < n; i++)
		if (roots[i] == NULL)
			mine[m++] = sheets[i];
	finder_free(k->own);
	k->own = finder_new(mine, m, around);
	for (i = 0; i < n; i++) {
		struct node *root = (struct node *)(uintptr_t)roots[i];

		if (root == NULL || root->index < 0)
			continue;
		at = root->index - 1;
		root->index = -1;	/* It had its turn. */
		for (j = i, m = 0; j < n; j++)
			if (roots[j] == root) {
				mine[m++] = sheets[j];
				new[count].ids = stir(new[count].ids, sheet_id(
				    sheets[j]));
			}
		new[count].root = root;
		if (at >= 0 && at < nold && old[at].root == root && !all &&
		    old[at].ids == new[count].ids) {
			new[count].f = old[at].f;
			old[at].f = NULL;
		} else
			new[count].f = finder_new(mine, m, around);
		count++;
	}
	for (i = 0; i < nold; i++) {
		finder_free(old[i].f);
		((struct node *)(uintptr_t)old[i].root)->index = 0;
	}
	for (i = 0; i < count; i++)
		((struct node *)(uintptr_t)new[i].root)->index = i + 1;
	free(old);
	free(mine);
	k->scopes = new;
	k->nscopes = count;
}

struct arena *
css_arena(struct kept *k)
{
	return &k->a;
}

/* All elements are looked at after this, so all answers are noted again. */
static void
reach_make(struct kept *k, struct sheet *const *sheets, int n)
{
	reach_free(k->reach);
	k->reach = reach_new(sheets, n);
	told_free(k->told);
	k->told = told_new();
}

/* Is most of it from before, so that it's time to start again? */
static bool
mostly_old(const struct kept *k)
{
	return k->a.total > k->size * 4 + (8 << 20);
}

/* Is there anything that all styles depend on, and that's different now? */
static bool
all_new(struct kept *k, const struct doc *d, struct sheet *const *sheets,
    const struct node *const *roots, int n, const struct surround *around,
    bool dark)
{
	bool other = k->nids != n, all;
	const struct known_var *v;
	int i, at = 0;

	all = k->usual == NULL || k->around.width != around->width ||
	    k->around.height != around->height || k->around.zoom !=
	    around->zoom || k->around.dark != around->dark ||
	    k->around.print != around->print || k->d != d ||
	    k->dark != dark || strcmp(k->base, d->base) != 0 ||
	    mostly_old(k);
	/* There may be new ones between the others, as long as those are still
	 * there: styles have parts of them. */
	for (i = 0; i < n; i++)
		if (at < k->nids && k->ids[at] == sheet_id(sheets[i]))
			at++;
		else {
			other = true;
			all = all || css_vars(sheets[i], &v) > 0;
		}
	all = all || at < k->nids;
	if (!other && !all) {
		if (k->reach == NULL)
			reach_make(k, sheets, n);
		return false;
	}
	k->nids = n;
	k->ids = xrealloc(k->ids, sizeof(*k->ids) * (size_t)(n + 1));
	for (i = 0; i < n; i++)
		k->ids[i] = sheet_id(sheets[i]);
	k->around = *around;
	if (all) {
		finder_free(k->usual);
		k->usual = finder_new(&usual_sheet, 1, around);
	}
	finders_make(k, sheets, roots, n, around, all);
	reach_make(k, sheets, n);
	return all;
}

/* The rules for an element: what's in shadow trees counts less than what's
 * around them. */
static int
rules_find(struct kept *k, const struct job *j, const struct crowd *around,
    const struct node *n, const struct node *root, bool starting,
    struct found *out)
{
	const struct node *s;
	int count = 0;

#define SCOPE(r, way) do { \
	const struct node *at = (r); \
	if (at != NULL && at->index > 0) \
		count += finder_find(k->scopes[at->index - 1].f, j->d, \
		    j->visited, around, n, at->host, way, starting, k->told, \
		    out + count, FOUND_MOST - count); \
} while (0)
	for (s = n->slot; s != NULL; s = s->slot) {
		const struct node *r = s;

		while (r->parent != NULL)
			r = r->parent;
		SCOPE(r, '/');
	}
	SCOPE(n->shadow, 0);
	if (root != NULL)
		SCOPE(root, 0);
	else
		count += finder_find(k->own, j->d, j->visited, around, n, NULL,
		    0, starting, k->told, out + count, FOUND_MOST - count);
	if (root != NULL && node_attr(n, "part") != NULL) {
		for (s = root->host; s->parent != NULL; s = s->parent)
			;
		if (s->type == NODE_FRAGMENT)
			SCOPE(s, '|');
		else
			count += finder_find(k->own, j->d, j->visited, around,
			    n, NULL, '|', starting, k->told, out + count,
			    FOUND_MOST - count);
	}
#undef SCOPE
	return count;
}

/* Is there any @starting-style that could be about it? */
static bool
may_start(const struct kept *k, const struct node *n, const struct node *root)
{
	(void)n;
	return root != NULL ? root->index > 0 && finder_starts(k->scopes[
	    root->index - 1].f) : finder_starts(k->own);
}

static uint64_t
found_mix(uint64_t h, const struct found *f, int n)
{
	int i;

	for (i = 0; i < n; i++)
		h = stir(stir(h, (uintptr_t)f[i].decls), (uint64_t)f[i].pseudo);
	return stir(h, (uint64_t)n);
}

/* It came out the same as before: so everything inside can stay, too. */
static bool
still(struct style *st, const struct style *was)
{
	const struct vars *v = st->vars, *w = was->vars;
	bool same_all;
	int i;

	if (v != w && v != NULL && w != NULL && v->of == st && v->outer ==
	    w->outer && v->size == w->size) {
		for (i = 0; i < v->size; i++)
			if (v->v[i].name != w->v[i].name || (v->v[i].name !=
			    NULL && strcmp(v->v[i].value, w->v[i].value) != 0))
				return false;
		st->vars = w;
	}
	same_all = memcmp(st, was, sizeof(*st)) == 0;
	st->vars = v;
	return same_all;
}

/* Does what's in it have to go elsewhere? Not for what's only looked at when
 * it's drawn, or when it's found out what's above what. */
static bool
holds(const struct style *s)
{
	return s->transform != NULL || s->turns || s->filter != NULL ||
	    s->deep || s->eye.word == W_length || s->move_x.px != 0 ||
	    s->move_x.pct != 0 || s->move_y.px != 0 || s->move_y.pct != 0 ||
	    s->also_x.px != 0 || s->also_x.pct != 0 || s->also_y.px != 0 ||
	    s->also_y.pct != 0;
}

static int
news_of(const struct style *was, const struct style *is)
{
	struct style a, b;

	if (was == NULL || is == NULL)
		return was == is ? NEWS_NONE : NEWS_PLACE;
	if (was->display == W_none && is->display == W_none)
		return NEWS_NONE;
	if (was->display != is->display || holds(was) != holds(is) ||
	    (is->display == W_inline && css_filled(was) != css_filled(is)))
		return NEWS_PLACE;
	memcpy(&a, was, sizeof(a));
	memcpy(&b, is, sizeof(b));
#define SAME(f) memcpy(&a.f, &b.f, sizeof(a.f))
	SAME(bg); SAME(border_color); SAME(bg_clip); SAME(outline_style);
	SAME(outline_said); SAME(outline_color); SAME(outline_width);
	SAME(outline_off); SAME(opacity); SAME(z); SAME(z_auto);
	SAME(radius); SAME(radius_down); SAME(ovals); SAME(turns);
	SAME(stacks); SAME(mix); SAME(mixed); SAME(one_sided); SAME(space);
	SAME(move_x); SAME(move_y); SAME(also_x); SAME(also_y); SAME(origin);
	SAME(transform); SAME(rotate); SAME(scale); SAME(filter);
	SAME(clip_path); SAME(bg_image); SAME(bg_place); SAME(bg_sizes);
	SAME(bg_repeats); SAME(bg_clips); SAME(bg_origins); SAME(bg_stills);
	SAME(back); SAME(nback); SAME(mask_image); SAME(mask_place);
	SAME(mask_sizes); SAME(mask_repeats); SAME(mask_clips);
	SAME(mask_with); SAME(mask); SAME(nmask); SAME(shadow);
	SAME(isolation); SAME(will_change); SAME(bg_mixed); SAME(behind);
	SAME(spot); SAME(trans_ways); SAME(trans_props); SAME(trans_times);
	SAME(trans_waits); SAME(trans_eases); SAME(anim_names);
	SAME(anim_times); SAME(anim_waits); SAME(anim_eases);
	SAME(anim_counts); SAME(anim_ways); SAME(anim_fills);
	SAME(anim_stops); SAME(vars); SAME(base); SAME(slides);
#undef SAME
	return memcmp(&a, &b, sizeof(a)) != 0 ? NEWS_PLACE : css_alike(was,
	    is) ? NEWS_LIGHT : NEWS_LOOK;
}

int
css_alike(const struct style *was, const struct style *is)
{
	struct style a, b;
	bool group;

#define BOTH(f) ((was->f != NULL) == (is->f != NULL))
	if ((was->bg >> 24 != 0) != (is->bg >> 24 != 0) || !BOTH(bg_image) ||
	    !BOTH(shadow) || !BOTH(filter) || !BOTH(clip_path) || !BOTH(
	    mask_image) || !BOTH(behind) || was->nmask != is->nmask)
		return 0;
#undef BOTH
	memcpy(&a, was, sizeof(a));
	memcpy(&b, is, sizeof(b));
	group = was->opacity != is->opacity || was->transform != is->transform ||
	    was->rotate != is->rotate || was->scale != is->scale || memcmp(
	    &was->origin, &is->origin, sizeof(was->origin)) != 0 ||
	    was->clip_path != is->clip_path;
#define SAME(f) memcpy(&a.f, &b.f, sizeof(a.f))
	SAME(opacity); SAME(transform); SAME(rotate); SAME(scale);
	SAME(origin); SAME(clip_path);
	if (was->slides && is->slides) {
		group = group || memcmp(&was->also_x, &is->also_x, sizeof(
		    was->also_x)) != 0 || memcmp(&was->also_y, &is->also_y,
		    sizeof(was->also_y)) != 0;
		SAME(also_x); SAME(also_y);
	}
	if (is->overflow_x == W_visible || is->overflow_y == W_visible) {
		SAME(radius); SAME(radius_down); SAME(ovals);
	}
	SAME(bg); SAME(border_color); SAME(outline_color); SAME(color);
	SAME(deco_color); SAME(bg_image); SAME(bg_place); SAME(bg_sizes);
	SAME(bg_repeats); SAME(bg_clips); SAME(bg_clip); SAME(bg_origins);
	SAME(bg_mixed); SAME(mask_place); SAME(mask_sizes); SAME(mask_image);
	SAME(mask); SAME(shadow); SAME(filter); SAME(behind); SAME(spot);
	SAME(back); SAME(nback); SAME(bg_stills);
	SAME(trans_ways); SAME(trans_props); SAME(trans_times);
	SAME(trans_waits); SAME(trans_eases); SAME(anim_names);
	SAME(anim_times); SAME(anim_waits); SAME(anim_eases);
	SAME(anim_counts); SAME(anim_ways); SAME(anim_fills);
	SAME(anim_stops); SAME(vars); SAME(base);
	if (is->outline_style == W_none)
		SAME(outline_said);
#undef SAME
	return memcmp(&a, &b, sizeof(a)) != 0 ? 0 : group ? 2 : 1;
}

static void
node_add(struct node ***all, int *n, int *room, struct node *new)
{
	if (*n == *room) {
		*room = *room * 2 + 64;
		*all = xrealloc(*all, sizeof(**all) * (size_t)*room);
	}
	(*all)[(*n)++] = new;
}

static void
news_place(struct kept *k, struct node *n, bool same)
{
	k->news = NEWS_PLACE;
	if (k->nplaced > 0 && k->placed[k->nplaced - 1].n == n) {
		k->placed[k->nplaced - 1].same &= same;
		return;
	}
	if (k->nplaced == k->placed_room) {
		k->placed_room = k->placed_room * 2 + 64;
		k->placed = xrealloc(k->placed, sizeof(*k->placed) * (size_t)
		    k->placed_room);
	}
	k->placed[k->nplaced++] = (struct placed){ n, same };
}

/* The new one, in the old one's place if only the look is different: then the
 * boxes still have the right one. */
static struct style *
news_add(struct kept *k, struct node *n, const struct style *was,
    struct style *is)
{
	struct style *old = (struct style *)(uintptr_t)was;
	int news;

	if (was != NULL && is != NULL && still(is, was))
		return old;
	news = news_of(was, is);
	if (news == NEWS_PLACE)
		/* What's before or after it is in it. */
		news_place(k, n, is != n->style || (was != NULL &&
		    was->position == is->position && was->display ==
		    is->display && was->inline_level == is->inline_level &&
		    was->floating == is->floating && was->order == is->order));
	else if (news > k->news)
		k->news = news;
	if (news == NEWS_PLACE || was == NULL)
		return is;
	if (is->vars != NULL && is->vars->of == is)
		((struct vars *)(uintptr_t)is->vars)->of = old;
	if (news == NEWS_LIGHT && css_alike(was, is) == 2) {
		if (k->nlight == k->light_room) {
			k->light_room = k->light_room * 2 + 16;
			k->light = xrealloc(k->light, sizeof(*k->light) *
			    (size_t)k->light_room);
		}
		k->light[k->nlight++] = (struct light){ old, is == n->style ? n
		    : NULL };
	}
	*old = *is;
	return old;
}

int
css_light(const struct kept *k, const struct light **all)
{
	*all = k->light;
	return k->nlight;
}

int
css_news(const struct kept *k, struct node *const **nodes, int *n)
{
	*nodes = k->new;
	*n = k->nnew;
	return k->news;
}

int
css_placed(const struct kept *k, const struct placed **all)
{
	*all = k->placed;
	return k->nplaced;
}

/* ---- What can be different ---- */

bool
css_mark(struct node *n, int reach)
{
	/* There's nothing beside <html>. */
	if (reach == REACH_BESIDE && (n->parent == NULL || n->parent->type !=
	    NODE_ROOT)) {
		if (n->parent == NULL)
			return false;
		n = n->parent;
		if (n->type == NODE_FRAGMENT && n->host != NULL)
			n = n->host;
	}
	if (reach == REACH_ALL || (n->type != NODE_ELEMENT && reach !=
	    REACH_NOTHING))
		return false;
	reach = reach > REACH_INSIDE ? REACH_INSIDE : reach;
	if (n->marked < reach)
		n->marked = (uint8_t)reach;
	node_look(n);
	return true;
}

static bool names(const char *s, const char *words);

static void
all_names(struct names *who, const struct node *n)
{
	int i;

	names_put(who, n->name);
	if (n->id != NULL)
		names_put(who, n->id);
	for (i = 0; i < n->nclasses; i++)
		names_put(who, n->classes[i]);
	for (i = 0; i < n->nattrs; i++)
		names_put(who, n->attrs[i].name);
}

/* The same, and for what's found with :has(). Name: the attribute that was
 * something else, or NULL; came: what came into it or went */
static bool
mark(const struct kept *k, struct node *n, int far, const char *name,
    const char *was, const struct node *came)
{
	struct names who = { 0 };
	const struct node *in;
	int i;

	if (!css_mark(n, far & ~REACH_HAD))
		return false;
	if (!(far & REACH_HAD))
		return true;
	if (came == NULL)
		all_names(&who, n);
	if (name != NULL)
		names_put(&who, intern(name, strlen(name)));
	if (name == NULL || (strcmp(name, "class") != 0 && strcmp(name, "id") !=
	    0))
		was = NULL;
	while (was != NULL && *(was += strspn(was, " \t\n\r\f")) != '\0') {
		size_t len = strcspn(was, " \t\n\r\f");

		names_put(&who, intern(was, len));
		was += len;
	}
	for (in = came, i = 0; in != NULL && i < 3000; in = node_next(in, came))
		if (in->type == NODE_ELEMENT) {
			all_names(&who, in);
			i++;
		}
	if (in != NULL)
		memset(&who, 255, sizeof(who));
	return reach_up(k->reach, n, &who, came != NULL);
}

/* Those classes that are in only one of two lists */
static int
reach_classes(const struct reach *r, const char *in, const char *other)
{
	int far = REACH_NOTHING;
	size_t n, k;
	const char *p;

	for (; in != NULL && *(in += strspn(in, " \t\n\r\f")) != '\0'; in +=
	    n) {
		n = strcspn(in, " \t\n\r\f");
		for (p = other; p != NULL && *(p += strspn(p, " \t\n\r\f")) !=
		    '\0'; p += k) {
			k = strcspn(p, " \t\n\r\f");
			if (k == n && memcmp(p, in, n) == 0)
				break;
		}
		if (p == NULL || *p == '\0')
			far = reach_more(far, reach_of(r, intern(in, n)));
	}
	return far;
}

bool
css_mark_attr(const struct kept *k, struct node *n, const char *name,
    const char *was)
{
	static const char *const others = "href checked selected disabled "
	    "required readonly placeholder open type min max value multiple "
	    "full-screen";
	const char *is = node_attr(n, name);
	const struct reach *r;
	int far;

	if (k == NULL || (r = k->reach) == NULL)
		return false;
	far = reach_more(REACH_ITSELF, reach_of(r, intern(name, strlen(name))));
	if (strcmp(name, "class") == 0)
		far = reach_more(far, reach_more(reach_classes(r, was, is),
		    reach_classes(r, is, was)));
	else if (strcmp(name, "id") == 0) {
		if (was != NULL)
			far = reach_more(far, reach_of(r, intern(was,
			    strlen(was))));
		if (is != NULL)
			far = reach_more(far, reach_of(r, intern(is,
			    strlen(is))));
		far = reach_more(far, reach_kind(r, 'v'));
	} else if (names(name, others) || strcmp(name, "lang") == 0 ||
	    strcmp(name, "dir") == 0)
		far = reach_more(reach_more(far, REACH_INSIDE), reach_kind(r,
		    'v'));
	else if (strcmp(name, "part") == 0 || (n->space == SPACE_HTML &&
	    (n->tag == TAG_table || n->tag == TAG_body)))
		far = reach_more(far, REACH_INSIDE);
	return mark(k, n, far, name, was, NULL);
}

bool
css_mark_kind(const struct kept *k, struct node *n, char what)
{
	if (k == NULL || k->reach == NULL)
		return false;
	return mark(k, n, reach_more(REACH_ITSELF, what == 'v' ? reach_kind(
	    k->reach, what) : reach_state(k->reach, n, what)), NULL, NULL,
	    NULL);
}

/* One came into n, or went: mark those whose rules asked where they are. */
static void
mark_beside(struct node *n, const struct node *came)
{
	struct node *k;
	bool all = n->asked & ASKED_AFTER || (n->asked & ASKED_BEFORE &&
	    came->parent != n);
	int i;

	for (k = all ? n->first : n->asked & ASKED_BEFORE ? came->next : NULL;
	    k != NULL; k = k->next)
		if (k->type == NODE_ELEMENT)
			css_mark(k, REACH_INSIDE);
	/* And the one that was the first or the last until now */
	for (i = 0, k = n->asked & ASKED_FIRST && !all ? n->first : NULL; k !=
	    NULL && i < 2; k = k->next)
		if (k->type == NODE_ELEMENT) {
			css_mark(k, REACH_INSIDE);
			i++;
		}
	for (i = 0, k = n->asked & ASKED_LAST && !all ? n->last : NULL; k !=
	    NULL && i < 2; k = k->prev)
		if (k->type == NODE_ELEMENT) {
			css_mark(k, REACH_INSIDE);
			i++;
		}
}

bool
css_mark_inside(const struct kept *k, struct node *n, const struct node *came)
{
	int far;

	if (k == NULL || k->reach == NULL || n->type == NODE_ROOT)
		return false;
	if (n->type == NODE_FRAGMENT) {
		if (n->host == NULL)
			return false;
		n = n->host;
	}
	far = n->asked & ASKED_EMPTY ? reach_kind(k->reach, 'e') :
	    REACH_NOTHING;
	if (came != NULL && came->type == NODE_ELEMENT) {
		if (reach_had(k->reach, came))
			far |= REACH_HAD;
		css_mark((struct node *)(uintptr_t)came, REACH_INSIDE);
		mark_beside(n, came);
	}
	return mark(k, n, n->shadow != NULL ? reach_more(far, REACH_INSIDE) :
	    far, NULL, NULL, came);
}

bool
css_style(struct doc *d, struct sheet *const *sheets,
    const struct node *const *roots, int nsheets,
    const struct surround *around, struct kept **keep, struct motions *moving,
    bool (*visited)(const char *))
{
	static uint32_t runs;
	struct job *j = xcalloc(1, sizeof(*j));
	struct arena old = { 0 };
	struct kept *kept;
	struct chosen chosen = { 0 };
	const struct style *start;
	struct node *n, *next;
	const char *v;
	bool fresh, all = sheets != NULL, asks, each;
	int up = 0, crowded = 0, nmarks = 0, marks_room = 0;
	struct node **marks = NULL;

	if (!all && (*keep == NULL || (*keep)->reach == NULL || (*keep)->d !=
	    d || (*keep)->turn != typecase_turn() || mostly_old(
	    *keep)))
		return false;
	first_make();
	first_style.font_size = 16 * around->zoom;
	for (int i = 0; i < 4; i++)
		first_style.border_width[i] = 3 * around->zoom;
	if (usual_sheet == NULL)
		usual_sheet = css_parse(usual_css, sizeof(usual_css) - 1, "",
		    NULL, NULL);
	if (*keep == NULL)
		*keep = xcalloc(1, sizeof(**keep));
	kept = *keep;
	last_around = *around;
	last_around.dark = false;
	root_size = first_style.font_size;
	j->c.around = around;
	j->c.a = &kept->a;
	j->c.pool = &kept->pool;
	j->c.root_size = root_size;
	j->d = d;
	j->visited = visited;
	j->moving = moving;
	j->ready = &kept->ready;
	if (moving != NULL && all)
		motion_begin(moving, sheets, nsheets);
	for (n = d->root; n != NULL && all; n = node_next(n, NULL))
		if (n->tag == TAG_meta && (v = node_attr(n, "name")) != NULL &&
		    same(v, "color-scheme") &&
		    (v = node_attr(n, "content")) != NULL) {
			struct ctx *c = &j->c;

			call_scheme(c, NULL, span_of(v));
			last_around.dark = c->dark;
		}
	if (all)
		kept->dark_said = j->c.dark;
	j->c.dark = kept->dark_said;
	last_around.dark = j->c.dark;
	fresh = all && all_new(kept, d, sheets, roots, nsheets, around,
	    j->c.dark);
	asks = reach_kind(kept->reach, 's');
	kept->turn = typecase_turn();
	kept->news = all ? NEWS_PLACE : NEWS_NONE;
	kept->nnew = kept->nplaced = kept->nlight = 0;
	if (fresh) {
		free(kept->ready.all);
		memset(&kept->ready, 0, sizeof(kept->ready));
		old = kept->a;		/* to see what's different */
		memset(&kept->a, 0, sizeof(kept->a));
		free(kept->pool.v);
		memset(&kept->pool, 0, sizeof(kept->pool));
		kept->d = d;
		kept->dark = j->c.dark;
		free(kept->base);
		kept->base = xstrdup(d->base);
		known_make(&kept->a, sheets, nsheets);
		kept->known = known;
	} else
		known = kept->known;
	if (all || !d->slots_full)
		slots_fill(d);
	if (!all && !reach_had_now(kept->reach, d, visited, kept->told)) {
		free(j);
		return false;
	}
	/* Or else only where something was marked. */
	each = all || d->slots_new;
	d->slots_new = false;
	page_dark = kept->dark_said;
	kept->run = runs = runs == UINT32_MAX ? 1 : runs + 1;
	for (n = d->root; n != NULL; n = next) {
		const struct style *parent;
		const struct node *over, *root;
		int nusual, nfound, i;
		bool before = false, after = false;
		const struct style *was = n->style, *was_before = n->before,
		    *was_after = n->after, *was_backdrop = NULL;
		struct style *was_looks[LOOKS] = { NULL };
		const struct crowd none = { 0 };
		bool looks[LOOKS] = { false }, below;
		uint64_t from, seed = (uint64_t)typecase_turn() << 1 |
		    j->c.dark;
		int k;

		next = flat_next(n, NULL);
		below = n->below;
		n->below = false;
		if (n->type != NODE_ELEMENT) {
			n->style = n->before = n->after = n->backdrop = NULL;
			memset(n->looks, 0, sizeof(n->looks));
			continue;
		}
		over = flat_up(n);
		parent = over->style != NULL ? over->style : &first_style;
		j->c.dark = over->style != NULL ? over->dark : kept->dark_said;
		while (up > 0 && kept->above[up - 1].n != over)
			up--;
		root = up > 0 ? kept->above[up - 1].root : NULL;
		if (n->parent->type == NODE_FRAGMENT)
			root = n->parent;
		else if (n->slot != NULL)
			for (i = up; i > 0; i--)
				if (kept->above[i - 1].n == n->parent) {
					root = kept->above[i - 1].root;
					break;
				}
		if (up + 1 >= kept->room) {
			kept->room = kept->room * 2 + 32;
			kept->above = xrealloc(kept->above,
			    sizeof(*kept->above) * (size_t)kept->room);
		}
		kept->above[up].n = n;
		kept->above[up].root = root;
		if (n->marked < REACH_INSIDE && (n->held || (over->marked ==
		    REACH_INSIDE || (n->parent->type == NODE_ELEMENT &&
		    n->parent->marked == REACH_INSIDE) || (asks &&
		    over->remade == kept->run))))
			n->marked = REACH_INSIDE;
		if (all)
			n->marked = 0;
		/* Nothing that it's made from is different. */
		if (!all && n->marked == 0 && was != NULL && n->styled != 0 &&
		    over->remade != kept->run) {
			n->styled = kept->run;
			up++;
			crowded = crowded < up ? crowded : up;
			if (n->tag == TAG_html) {
				j->c.root_size = root_size = was->font_size;
				page_dark = last_around.dark = n->dark;
			}
			if (!each && !below)
				next = flat_past(n, NULL);
			continue;
		}
		if (!all)
			node_add(&marks, &nmarks, &marks_room, n);
		/* What's around it: only known where it was needed */
		crowded = crowded < up + 1 ? crowded : up + 1;
		for (; crowded <= up; crowded++) {
			kept->above[crowded].c = crowded > 0 ?
			    kept->above[crowded - 1].c : none;
			if (crowded > 0)
				crowd_add(&kept->above[crowded].c,
				    kept->above[crowded - 1].n);
		}
		nusual = finder_find(kept->usual, d, visited,
		    &kept->above[up].c, n, NULL, 0, false, kept->told,
		    j->usual_found, COUNT(j->usual_found));
		nfound = rules_find(kept, j, &kept->above[up].c, n, root,
		    false, j->found);
		up++;
		from = found_mix(found_mix(seed, j->usual_found, nusual),
		    j->found, nfound);
		/* There may be frames for an animation now. */
		if (!fresh && was != NULL && !n->moves && was->anim_names ==
		    NULL && n->styled != 0 &&
		    n->made_from == from &&
		    over->remade != kept->run &&
		    (was_before == NULL || was_before->anim_names == NULL) &&
		    (was_after == NULL || was_after->anim_names == NULL)) {
			n->styled = kept->run;
			if (n->held)
				n->remade = kept->run;
			n->held = false;
			if (n->tag == TAG_html) {
				j->c.root_size = root_size = was->font_size;
				page_dark = last_around.dark = n->dark;
			}
			continue;
		}
		n->styled = n->remade = kept->run;
		n->made_from = from;
		n->before = n->after = NULL;
		if (all) {
			n->backdrop = NULL;
			memset(n->looks, 0, sizeof(n->looks));
		}
		n->style = NULL;
		start = NULL;
		if (moving != NULL && (was == NULL || was->display == W_none) &&
		    may_start(kept, n, root)) {
			/* What it's like before it comes */
			int some = rules_find(kept, j, &kept->above[up - 1].c, n, root,
			    true, j->found);

			if (some > nfound) {
				j->moving = NULL;
				j->like = NULL;
				start = make(j, n, parent, nusual, some, 0,
				    NULL);
				j->moving = moving;
				nfound = rules_find(kept, j, &kept->above[up - 1].c, n,
				    root, false, j->found);
			}
		}
		/* Only until the next time, if it can be a different one. */
		j->like = over->style == NULL ? &first_style : over->like !=
		    NULL ? over->like : parent;
		j->from = j->like == parent && parent != &first_style ? stir(
		    from, kept->run) : from;
		n->style = make(j, n, parent, nusual, nfound, 0, start != NULL
		    && start->display != W_none ? start : was);
		n->dark = j->c.dark;
		if (n->tag == TAG_html)
			page_dark = n->dark;
		any_holders = any_holders || n->style->holder != W_normal;
		for (i = 0; i < nusual; i++) {
			before = before || j->usual_found[i].pseudo == 'b';
			after = after || j->usual_found[i].pseudo == 'a';
		}
		for (i = 0; i < nfound; i++) {
			char is = j->found[i].pseudo;

			before = before || is == 'b';
			after = after || is == 'a';
			for (k = 0; k < LOOKS; k++)
				looks[k] = looks[k] || is == "mpslr"[k];
		}
		if (!fresh && was != NULL && !n->moves && still(n->style, was)) {
			n->style = (struct style *)was;
			n->remade = n->held ? kept->run : 0;
		} else if (!all) {
			/* What asks for room asks somebody else now. */
			if (was == NULL || was->holder != n->style->holder ||
			    was->holder_name != n->style->holder_name)
				n->marked = REACH_INSIDE;
			n->style = news_add(kept, n, was, n->style);
		}
		if (!all) {
			node_add(&kept->new, &kept->nnew, &kept->new_room, n);
			memcpy(was_looks, n->looks, sizeof(was_looks));
			was_backdrop = n->backdrop;
			memset(n->looks, 0, sizeof(n->looks));
			n->backdrop = NULL;
		}
		n->held = false;
		j->like = n->like;
		j->from = from;
		if (n->style->display == W_none) {
			if (!all && (was_before != NULL || was_after != NULL) &&
			    was->display != W_none)
				news_place(kept, n, true);
			continue;
		}
		if (n->over != 0)
			n->backdrop = make(j, n, n->style, nusual, nfound, 'd',
			    NULL);
		if (looks[LOOK_MARKER] && n->style->display == W_list_item)
			n->looks[LOOK_MARKER] = make(j, n, n->style, 0, nfound,
			    'm', NULL);
		if (looks[LOOK_HINT] && (n->tag == TAG_input || n->tag ==
		    TAG_textarea))
			n->looks[LOOK_HINT] = make(j, n, n->style, 0, nfound,
			    'p', NULL);
		if (looks[LOOK_LETTER])
			n->looks[LOOK_LETTER] = make(j, n, n->style, 0, nfound,
			    'l', NULL);
		if (looks[LOOK_BAR] && (n->style->overflow_x != W_visible ||
		    n->style->overflow_y != W_visible))
			n->looks[LOOK_BAR] = make(j, n, n->style, 0, nfound,
			    'r', NULL);
		if (looks[LOOK_CHOSEN])
			n->looks[LOOK_CHOSEN] = chosen_look(j, n, nfound,
			    &chosen);
		if (before) {
			n->before = make(j, n, n->style, nusual, nfound, 'b',
			    was_before);
			if (n->before->content == NULL)
				n->before = NULL;
		}
		if (after) {
			n->after = make(j, n, n->style, nusual, nfound, 'a',
			    was_after);
			if (n->after->content == NULL)
				n->after = NULL;
		}
		if (all)
			continue;
		n->before = news_add(kept, n, was_before, n->before);
		n->after = news_add(kept, n, was_after, n->after);
		n->backdrop = news_add(kept, n, was_backdrop,
		    n->backdrop);
		for (k = 0; k < LOOKS; k++)
			if (k != LOOK_CHOSEN)
				n->looks[k] = news_add(kept, n, was_looks[k],
				    n->looks[k]);
			else if (n->looks[k] != was_looks[k] && kept->news ==
			    NEWS_NONE)
				kept->news = NEWS_LOOK;
	}
	while (nmarks > 0)
		marks[--nmarks]->marked = 0;
	free(marks);
	if (fresh)
		kept->size = kept->a.total;
	arena_free(&old);
	known = NULL;
	free(j);
	return true;
}

bool
css_dark(const struct doc *d)
{
	(void)d;
	return page_dark;
}

struct style *
css_plain(const struct style *parent, struct arena *a, enum word display)
{
	struct style *s = arena_get(a, sizeof(*s));
	int i;

	inherit(s, parent != NULL ? parent : &first_style);
	s->display = (uint8_t)display;
	for (i = 0; i < 4; i++)
		s->border_width[i] = 0;
	return s;
}

/* ---- Back to text ---- */

void
number_say(struct buf *b, float v)
{
	char s[40];
	size_t n;

	/* Mostly it's a whole one. */
	if (fabsf(v) < 1e6f && v == (float)(int)v) {
		unsigned k = (unsigned)abs((int)v);

		n = sizeof(s);
		do
			s[--n] = (char)('0' + k % 10);
		while ((k /= 10) > 0);
		if (v < 0)
			s[--n] = '-';
		buf_add(b, s + n, sizeof(s) - n);
		return;
	}
	snprintf(s, sizeof(s), "%.4f", (double)v);
	n = strlen(s);
	while (n > 0 && s[n - 1] == '0')
		s[--n] = '\0';
	if (n > 0 && s[n - 1] == '.')
		s[--n] = '\0';
	buf_str(b, strcmp(s, "-0") == 0 ? "0" : s);
}


void
css_tidy(const char *name, struct span v, struct buf *b)
{
	static const struct style none;
	const char *p = v.s, *end = v.s + v.n;
	int i = css_property(name);
	char quote = '\0';

	buf_add(b, "", 0);
	if (starts(name, "--")) {
		buf_add(b, v.s, v.n);
		return;
	}
	if (i >= 0 && props[i].kind == K_LEN && v.n == 1 && *p == '0') {
		buf_str(b, "0px");
		return;
	}
	for (; p < end; p++) {
		bool first = p == v.s || is_space(p[-1]) || p[-1] == '(' ||
		    p[-1] == ',';
		struct span one = { p, 1 };
		uint32_t c;

		if (quote != '\0') {
			quote = *p == quote ? '\0' : quote;
			buf_char(b, *p);
			continue;
		}
		if (*p == '"' || *p == '\'')
			quote = *p;
		if (*p == '#' && first && b->n > 0 && b->p[b->n - 1] == '(' &&
		    b->n > 3 && strncmp(b->p + b->n - 4, "url", 3) == 0)
			first = false;		/* url(#x) */
		if (first && *p == '#') {
			while (p + one.n < end && (is_alpha(p[one.n]) || is_digit(p[one.n])))
				one.n++;
			if (css_color(&none, one, &c)) {
				color_say(b, &none, c);
				p += one.n - 1;
				continue;
			}
		}
		if (is_space(*p)) {
			if (b->n > 0 && b->p[b->n - 1] != ' ' && p + 1 < end &&
			    !is_space(p[1]))
				buf_char(b, ' ');
			continue;
		}
		if (first && *p == '.' && p + 1 < end && is_digit(p[1]))
			buf_char(b, '0');
		buf_char(b, *p);
		if (*p == ',' && p + 1 < end && !is_space(p[1]) && quote ==
		    '\0' && memchr(v.s, '/', v.n) == NULL)
			buf_char(b, ' ');
	}
}

static const char *
word_say(int w)
{
	static const char *const words[] = {
#define W(name, text) text,
		WORDS(W)
#undef W
	};

	return w >= 0 && w < W_length ? words[w] : "";
}

static void
len_say(struct buf *b, struct len l, float zoom)
{
	if (l.word != W_length) {
		buf_str(b, word_say(l.word));
		return;
	}
	if (l.op != 0)
		buf_str(b, l.op == '<' ? "min(" : "max(");
	else if (l.pct != 0 && l.px != 0)
		buf_str(b, "calc(");
	if (l.pct != 0) {
		number_say(b, l.pct);
		buf_str(b, "%");
	}
	if (l.px != 0 || l.pct == 0) {
		if (l.pct != 0)
			buf_str(b, l.px < 0 ? " - " : " + ");
		number_say(b, (l.pct != 0 ? fabsf(l.px) : l.px) / zoom);
		buf_str(b, "px");
	}
	if (l.op != 0) {
		buf_str(b, ", ");
		len_say(b, (struct len){ .px = l.px2, .pct = l.pct2, .word =
		    W_length }, zoom);
	}
	if (l.op != 0 || (l.pct != 0 && l.px != 0))
		buf_char(b, ')');
}

void
color_say(struct buf *b, const struct style *st, uint32_t c)
{
	if (c == COLOR_CURRENT)
		c = st->color;
	buf_printf(b, c >> 24 == 255 ? "rgb(%d, %d, %d" : "rgba(%d, %d, %d",
	    (int)(c >> 16 & 255), (int)(c >> 8 & 255), (int)(c & 255));
	if (c >> 24 != 255) {
		buf_str(b, ", ");
		float a = (float)(c >> 24) / 255, two = roundf(a * 100) / 100;

		/* As short as it can be and still be the same */
		number_say(b, roundf(two * 255) == (float)(c >> 24) ? two :
		    roundf(a * 1000) / 1000);
	}
	buf_char(b, ')');
}

bool
css_known(const char *name)
{
	const char *copy = intern(name, strlen(name));

	return css_property(copy) >= 0;
}

static const char *
text_of(const struct prop *p, const struct style *st)
{
	return p->call == call_transform ? st->transform : p->kind == K_TEXT ||
	    p->call == call_svg ?
	    *(const char *const *)((const char *)st + p->at) : NULL;
}

bool
css_value(const struct style *st, const char *name, float zoom,
    struct buf *b)
{
	const struct prop *p;
	const void *at;
	int i;

	buf_add(b, "", 0);
	name = intern(name, strlen(name));
	if (starts(name, "--")) {
		const char *v = var_get(st->vars, name, st);

		if (v != NULL)
			buf_str(b, v);
		return v != NULL;
	}
	i = css_property(name);
	if (i < 0)
		return false;
	p = &props[i];
	at = (const char *)st + p->at;
	switch (p->kind) {
	case K_WORD:
		buf_str(b, word_say(*(const uint8_t *)at));
		return true;
	case K_LEN:
		len_say(b, *(const struct len *)at, zoom);
		if (p->at == offsetof(struct style, spacing_x)) {
			buf_char(b, ' ');
			len_say(b, st->spacing_y, zoom);
		}
		return true;
	case K_HINT:
		buf_str(b, p->words);
		return true;
	case K_COLOR:
		if (p->words != NULL && *(const uint32_t *)at == 0)
			buf_str(b, p->words);
		else
			color_say(b, st, *(const uint32_t *)at);
		return true;
	case K_NUMBER:
		number_say(b, *(const float *)at);
		return true;
	case K_INT:
		buf_printf(b, "%d", *(const int *)at);
		return true;
	case K_TEXT:
		if (*(const char *const *)at != NULL && (strstr(name,
		    "-duration") != NULL || strstr(name, "-delay") != NULL)) {
			struct span all = { *(const char *const *)at,
			    strlen(*(const char *const *)at) }, one;

			for (i = 0; span_next(&all, &one, ','); i++) {
				if (i > 0)
					buf_str(b, ", ");
				number_say(b, (float)atof(one.s) / (one.n > 2 &&
				    lower(one.s[one.n - 2]) == 'm' ? 1000 : 1));
				buf_char(b, 's');
			}
			return true;
		}
		buf_str(b, *(const char *const *)at != NULL ? *(const char *
		    const *)at : strcmp(name, "content") == 0 ? "normal" :
		    strncmp(name, "grid-", 5) == 0 && strstr(name,
		    "template") == NULL ? "auto" : strcmp(name,
		    "transition-property") == 0 ? "all" : strstr(name,
		    "-duration") != NULL || strstr(name, "-delay") != NULL ?
		    "0s" : strstr(name, "-timing-function") != NULL ? "ease" :
		    strcmp(name, "animation-iteration-count") == 0 ? "1" :
		    strcmp(name, "animation-direction") == 0 ? "normal" :
		    strcmp(name, "animation-play-state") == 0 ? "running" :
		    "none");
		return true;
	case K_CALL:
		break;
	}
	if (p->call == call_outline) {
		char part = p->words != NULL ? *p->words : 'a';

		if (part == 'a' || part == 'c')
			color_say(b, st, st->outline_said ? st->outline_color :
			    COLOR_CURRENT);
		if (part == 'a' || part == 's') {
			buf_str(b, part == 'a' ? " " : "");
			buf_str(b, st->outline_said ? word_say(
			    st->outline_style) : "none");
		}
		if (part == 'a' || part == 'w') {
			buf_str(b, part == 'a' ? " " : "");
			number_say(b, !st->outline_said ? 3 : st->outline_style
			    == W_none ? 0 : st->outline_width / zoom);
			buf_str(b, "px");
		}
		if (part == 'o') {
			number_say(b, st->outline_off / zoom);
			buf_str(b, "px");
		}
		return true;
	}
	if (p->call == call_svg) {
		const char *said = text_of(p, st);
		uint32_t color;

		if (said == NULL)
			said = p->at == offsetof(struct style, svg_fill) ?
			    "#000" : p->at == offsetof(struct style,
			    svg_stroke) || strcmp(name, "stroke-dasharray") ==
			    0 ? "none" : strcmp(name, "stroke-width") == 0 ?
			    "1px" : strcmp(name, "stroke-dashoffset") == 0 ?
			    "0px" : strcmp(name, "fill-rule") == 0 ?
			    "nonzero" : strcmp(name, "stroke-linecap") == 0 ?
			    "butt" : strcmp(name, "stroke-linejoin") == 0 ?
			    "miter" : strcmp(name, "text-anchor") == 0 ?
			    "start" : "1";
		if (css_color_plain(span_of(said), &color))
			color_say(b, st, color);
		else if (same(said, "currentcolor"))
			color_say(b, st, st->color);
		else {
			buf_str(b, said);
			if ((strcmp(name, "stroke-width") == 0 || strcmp(name,
			    "stroke-dashoffset") == 0) && is_digit(said[strlen(
			    said) - 1]))
				buf_str(b, "px");
		}
		return true;
	}
	if (p->call == call_font_size) {
		number_say(b, st->font_size / zoom);
		buf_str(b, "px");
	} else if (p->call == call_font_weight)
		buf_printf(b, "%d", st->weight);
	else if (p->call == call_font_style)
		buf_str(b, st->italic ? "italic" : "normal");
	else if (p->call == call_font_family)
		buf_str(b, st->family != NULL ? st->family : "sans-serif");
	else if (p->call == call_line_height) {
		if (st->line_height.word == W_auto) {
			number_say(b, st->line_height.px * st->font_size /
			    zoom);
			buf_str(b, "px");
		} else
			len_say(b, st->line_height, zoom);
	} else if (p->call == call_border_width) {
		i = p->words[0] - '0';
		number_say(b, st->border_style[i] == W_none ||
		    st->border_style[i] == W_hidden ? 0 : st->border_width[i] /
		    zoom);
		buf_str(b, "px");
	} else if (p->call == call_z) {
		if (st->z_auto)
			buf_str(b, "auto");
		else
			buf_printf(b, "%d", st->z);
	} else if (p->call == call_opacity)
		number_say(b, st->opacity);
	else if (p->call == call_zoom)
		number_say(b, st->zoom);
	else if (p->call == call_tab) {
		number_say(b, st->tab < 0 ? -st->tab / zoom : st->tab);
		buf_str(b, st->tab < 0 ? "px" : "");
	} else if (p->call == call_clamp) {
		if (st->clamp > 0)
			buf_printf(b, "%d", st->clamp);
		else
			buf_str(b, "none");
	} else if (p->call == call_columns) {
		if (st->columns > 0)
			buf_printf(b, "%d", st->columns);
		else if (p->size > 0)
			buf_str(b, "auto");
		if (p->size > 0)
			return true;
		buf_str(b, st->columns > 0 ? " " : "");
		len_say(b, st->column_w, zoom);
	} else if (p->call == call_rule) {
		len_say(b, st->rule_w, zoom);
		buf_printf(b, " %s ", word_say(st->rule_style));
		color_say(b, st, st->rule_color);
	} else if (p->call == call_holder)
		buf_printf(b, "%s%s%s", st->holder_name != NULL ?
		    st->holder_name : "none", st->holder != W_normal ? " / " :
		    "", st->holder != W_normal ? word_say(st->holder) : "");
	else if (p->call == call_wrap)
		buf_str(b, strstr(name, "collapse") != NULL ?
		    (st->white_space == W_pre || st->white_space == W_pre_wrap ?
		    "preserve" : "collapse") : st->white_space == W_nowrap ||
		    st->white_space == W_pre ? "nowrap" : st->wrap_style !=
		    W_auto && strstr(name, "mode") == NULL ?
		    word_say(st->wrap_style) : "wrap");
	else if (p->call == call_valign) {
		if (st->valign == W_length)
			len_say(b, st->valign_by, zoom);
		else
			buf_str(b, word_say(st->valign));
	} else if (p->call == call_deco)
		buf_str(b, st->deco & DECO_UNDER ? "underline" : st->deco &
		    DECO_THROUGH ? "line-through" : st->deco & DECO_OVER ?
		    "overline" : "none");
	else if (p->call == call_bg_image)
		buf_str(b, at != NULL && *(const char *const *)at != NULL ?
		    *(const char *const *)at : "none");
	else if (p->call == call_ratio) {
		if (st->ratio > 0)
			number_say(b, st->ratio);
		else
			buf_str(b, "auto");
	} else if (p->call == call_shadow) {
		const struct shadows *s = shadows_of(p, st);

		for (i = 0; s != NULL && i < s->n; i++) {
			const struct shadow *k = &s->s[i];

			buf_str(b, i > 0 ? ", " : "");
			color_say(b, st, k->color);
			buf_printf(b, " %gpx %gpx %gpx", (double)(k->x / zoom),
			    (double)(k->y / zoom), (double)(k->blur / zoom));
			if (!p->handed_down)
				buf_printf(b, " %gpx%s", (double)(k->spread /
				    zoom), k->inside ? " inset" : "");
		}
		if (s == NULL)
			buf_str(b, "none");
	} else if ((p->call == call_sides || p->call == call_pair ||
	    p->call == call_same || p->call == call_radius || p->call ==
	    call_named) && p->words !=
	    NULL) {
		struct span all = span_of(p->words), one;
		struct buf part[4] = { { 0 } };
		int n = 0, k;

		while (n < 4 && span_next(&all, &one, ' ')) {
			char *w = xstrndup(one.s, one.n);

			css_value(st, w, zoom, &part[n++]);
			free(w);
		}
		if (n == 4 && strcmp(part[1].p, part[3].p) == 0)
			n = strcmp(part[0].p, part[2].p) == 0 ? 2 : 3;
		if (n == 2 && strcmp(part[0].p, part[1].p) == 0)
			n = 1;
		for (k = 0; k < 4; k++) {
			if (k < n)
				buf_printf(b, "%s%s", k > 0 ? " " : "",
				    part[k].p);
			buf_free(&part[k]);
		}
	} else if (p->call == call_border) {
		i = p->words[0] - '0';
		number_say(b, st->border_style[i] == W_none ? 0 :
		    st->border_width[i] / zoom);
		buf_printf(b, "px %s ", word_say(st->border_style[i]));
		color_say(b, st, st->border_color[i]);
	} else if (strcmp(name, "background") == 0) {
		color_say(b, st, st->bg);
		if (st->bg_image != NULL)
			buf_printf(b, " %s", st->bg_image);
	} else if (strcmp(name, "flex") == 0) {
		number_say(b, st->grow);
		buf_char(b, ' ');
		number_say(b, st->shrink);
		buf_char(b, ' ');
		len_say(b, st->basis, zoom);
	} else if (p->call == call_transform)
		buf_str(b, st->transform != NULL ? st->transform : "none");
	else if (p->call == call_origin || p->call == call_translate) {
		bool o = p->call == call_origin;
		const struct pivot *spot = o ? at : NULL;

		if (!o && st->also_x.px == 0 && st->also_x.pct == 0 &&
		    st->also_y.px == 0 && st->also_y.pct == 0) {
			buf_str(b, "none");
			return true;
		}
		len_say(b, o ? spot->x : st->also_x, zoom);
		buf_char(b, ' ');
		len_say(b, o ? spot->y : st->also_y, zoom);
		if (o && spot->z.px != 0) {
			buf_char(b, ' ');
			len_say(b, spot->z, zoom);
		}
	} else if (p->call == call_side)
		buf_str(b, *(const bool *)at ? p->words : p->words[0] == 'h' ?
		    "visible" : "flat");
	else
		return false;
	return true;
}

/* ---- Between two values ---- */

int
css_count(void)
{
	return COUNT(props);
}

const char *
css_name_of(int i)
{
	return props[i].name;
}

bool
css_moves(int i)
{
	const struct prop *p = &props[i];

	return p->call == call_svg || p->kind == K_LEN || p->kind == K_COLOR || p->kind == K_NUMBER ||
	    p->kind == K_INT || p->call == call_font_size || p->call ==
	    call_opacity || p->call == call_border_width || p->call ==
	    call_line_height || p->call == call_z || p->call ==
	    call_transform || p->call == call_translate || p->call ==
	    call_origin || p->call == call_shadow || p->at == offsetof(struct
	    style, visibility) || (p->kind == K_TEXT && (p->at == offsetof(
	    struct style, rotate) || p->at == offsetof(struct style, scale) ||
	    p->at == offsetof(struct style, filter) || p->at == offsetof(struct
	    style, clip_path) || p->at == offsetof(struct style, bg_place) ||
	    p->at == offsetof(struct style, bg_sizes) || p->at == offsetof(
	    struct style, mask_place) || p->at == offsetof(struct style,
	    mask_sizes) || p->at == offsetof(struct style, grid_columns) || p->at == offsetof(struct style,
	    grid_rows)));
}

bool
css_handed(int i)
{
	return props[i].handed_down;
}

bool
css_draws(int i)
{
	return props[i].call == call_svg;
}

int
css_weight(int i)
{
	const struct prop *p = &props[i];

	if (p->call == call_svg)
		return 0;
	if (p->at == offsetof(struct style, display))
		return 2;
	if (p->handed_down && !(p->kind == K_COLOR && p->early) && p->at !=
	    offsetof(struct style, visibility))
		return 2;
	return p->kind == K_COLOR || p->call == call_opacity || p->at ==
	    offsetof(struct style, eye) || p->call == call_transform || p->call == call_translate || p->call ==
	    call_origin || p->call == call_shadow || p->call == call_z ||
	    (p->kind == K_TEXT && p->at != offsetof(struct style,
	    grid_columns) && p->at != offsetof(struct style, grid_rows) &&
	    p->at != offsetof(struct style, bg_place) && p->at != offsetof(
	    struct style, bg_sizes) && p->at != offsetof(struct style,
	    mask_place) && p->at != offsetof(struct style, mask_sizes)) || (p->at >= offsetof(struct style,
	    radius) && p->at < offsetof(struct style, radius) + sizeof(((struct
	    style *)0)->radius)) || p->handed_down ? 0 : 1;
}

static uint32_t
color_at(const struct prop *p, const struct style *st)
{
	uint32_t c = *(const uint32_t *)((const char *)st + p->at);

	return c == COLOR_CURRENT ? st->color : c;
}

bool
css_differs(int i, const struct style *a, const struct style *b)
{
	const struct prop *p = &props[i];

	if (p->kind == K_TEXT || p->call == call_transform) {
		const char *s = text_of(p, a), *t = text_of(p, b);

		return (s == NULL) != (t == NULL) || (s != NULL && strcmp(s,
		    t) != 0);
	}
	if (p->kind == K_COLOR)
		return color_at(p, a) != color_at(p, b);
	if (p->kind == K_LEN || p->call == call_translate || p->call ==
	    call_origin || p->call == call_line_height) {
		const struct len *s = (const void *)((const char *)a + p->at),
		    *t = (const void *)((const char *)b + p->at);
		int k, n = p->call == call_translate || p->call ==
		    call_origin ? 2 : 1;

		for (k = 0; k < n; k++)
			if (s[k].word != t[k].word || (s[k].word == W_length &&
			    (s[k].px != t[k].px || s[k].pct != t[k].pct ||
			    s[k].op != t[k].op || s[k].px2 != t[k].px2 ||
			    s[k].pct2 != t[k].pct2)))
				return true;
		return false;
	}
	if (p->call == call_shadow) {
		const struct shadows *s = shadows_of(p, a), *u = shadows_of(p,
		    b);
		int k;

		if (s == NULL || u == NULL || s->n != u->n)
			return s != u;
		for (k = 0; k < s->n; k++) {
			const struct shadow *x = &s->s[k], *y = &u->s[k];

			if (x->x != y->x || x->y != y->y || x->blur != y->blur
			    || x->spread != y->spread || x->inside != y->inside
			    || shadow_color(x, a) != shadow_color(y, b))
				return true;
		}
		return false;
	}
	return p->size > 0 && memcmp((const char *)a + p->at, (const char *)b +
	    p->at, p->size) != 0;
}

/* What from has of this, for later: nothing of it belongs to others. */
void
css_take(struct arena *a, int i, struct style *to, const struct style *from)
{
	const struct prop *p = &props[i];
	struct ctx c = { .st = to };

	set_from(&c, p, from);
	if (p->kind == K_COLOR)
		*(uint32_t *)((char *)to + p->at) = color_at(p, from);
	if (p->kind == K_LEN)
		by_anchor(to, p, NULL, NULL);
	own_value(a, p, to, from, NULL);
}

void
css_own(struct arena *a, struct style *st, const uint8_t *which)
{
	int i;

	for (i = 0; i < COUNT(props); i++)
		if (which[i])
			own_value(a, &props[i], st, st, NULL);
}

static bool
len_mix(struct len a, struct len b, float t, struct len *out)
{
	if (a.word != W_length || b.word != W_length || a.op != 0 || b.op != 0)
		return false;
	out->px = a.px + (b.px - a.px) * t;
	out->pct = a.pct + (b.pct - a.pct) * t;
	out->word = W_length;
	out->op = 0;
	return true;
}

static uint32_t
color_mix(uint32_t a, uint32_t b, float t)
{
	float fa, fb, all;
	uint32_t c;
	int i;

	t = fminf(fmaxf(t, 0), 1);
	fa = (float)(a >> 24) * (1 - t);
	fb = (float)(b >> 24) * t;
	all = fa + fb;
	if (all < 0.5f)
		return 0;
	c = (uint32_t)(all + 0.5f) << 24;
	for (i = 0; i < 24; i += 8)
		c |= (uint32_t)(((float)(a >> i & 255) * fa + (float)(b >> i &
		    255) * fb) / all + 0.5f) << i;
	return c;
}

/* The same functions, but doing nothing */
static char *
text_nothing(const char *s)
{
	struct buf b = { 0 };
	bool one = false, plain = false;
	int k = 0;

	buf_add(&b, "", 0);
	while (*s != '\0') {
		bool ok;
		const char *q = s, *name = s;

		if (is_alpha(*s) || (*s == '-' && is_alpha(s[1]))) {
			while (is_alpha(*s) || is_digit(*s) || *s == '-')
				s++;
			buf_add(&b, name, (size_t)(s - name));
			if (*s == '(') {
				k = 0;
				plain = starts(name, "matrix");
				one = starts(name, "scale") || starts(name,
				    "brightness") || starts(name, "contrast") ||
				    starts(name, "saturate") || starts(name,
				    "opacity");
			}
			continue;
		}
		number(&q, s + strlen(s), &ok);
		if (!ok || is_space(*s)) {
			buf_char(&b, *s++);
			continue;
		}
		buf_str(&b, one || (plain && (k == 0 || k == 3)) ? "1" : "0");
		k++;
		s = q;
		while (is_alpha(*s) || *s == '%')
			buf_char(&b, *s++);
	}
	return b.p;
}

/* If they're the same but for the numbers, go in between those. */
static bool
text_mix(const char *a, const char *b, float t, struct buf *out)
{
	while (*a != '\0' || *b != '\0') {
		const char *p = a, *q = b, *u, *v;
		bool ok = false, too = false;
		float x = 0, y = 0;

		while (is_space(*a) && is_space(a[1]))
			a++;
		while (is_space(*b) && is_space(b[1]))
			b++;
		if (is_digit(*a) || *a == '.' || *a == '-' || *a == '+')
			p = a, x = number(&p, a + strlen(a), &ok);
		if (is_digit(*b) || *b == '.' || *b == '-' || *b == '+')
			q = b, y = number(&q, b + strlen(b), &too);
		if (!ok || !too) {
			if (*a != *b)
				return false;
			buf_char(out, *a);
			/* rotate3d( has a number that isn't one. */
			if (is_alpha(*a))
				while (is_digit(a[1]) && a[1] == b[1]) {
					buf_char(out, *++a);
					b++;
				}
			a++;
			b++;
			continue;
		}
		for (u = p; is_alpha(*u) || *u == '%'; u++)
			;
		for (v = q; is_alpha(*v) || *v == '%'; v++)
			;
		if (u - p == v - q && strncmp(p, q, (size_t)(u - p)) == 0)
			buf_printf(out, "%.5f%.*s", (double)(x + (y - x) * t),
			    (int)(u - p), p);
		else if (x == 0 && u == p)
			buf_printf(out, "%.5f%.*s", (double)(y * t), (int)(v -
			    q), q);
		else if (y == 0 && v == q)
			buf_printf(out, "%.5f%.*s", (double)(x * (1 - t)),
			    (int)(u - p), p);
		else if (u == p || v == q)
			return false;
		else
			buf_printf(out, "calc(%.5f%.*s + %.5f%.*s)", (double)(x
			    * (1 - t)), (int)(u - p), p, (double)(y * t),
			    (int)(v - q), q);
		a = u;
		b = v;
	}
	return true;
}

static bool
mix(struct ctx *c, int i, const struct style *a, const struct style *b,
    float t)
{
	const struct prop *p = &props[i];
	struct style *st = c->st;
	void *to = (char *)st + p->at;
	const void *x = (const char *)a + p->at, *y = (const char *)b + p->at;
	struct buf out = { 0 };
	const char *s, *u;
	char *other = NULL;
	bool ok;

	switch (p->kind) {
	case K_LEN:
		if (!len_mix(*(const struct len *)x, *(const struct len *)y, t,
		    to))
			return false;
		if (p->words != NULL && *p->words == '+' && ((struct len *)to)->
		    pct == 0)
			((struct len *)to)->px = fmaxf(((struct len *)to)->px,
			    0);
		return true;
	case K_COLOR:
		*(uint32_t *)to = color_mix(color_at(p, a), color_at(p, b), t);
		return true;
	case K_NUMBER:
		*(float *)to = fmaxf(*(const float *)x + (*(const float *)y -
		    *(const float *)x) * t, 0);
		return true;
	case K_INT:
		*(int *)to = (int)roundf((float)*(const int *)x + (float)(
		    *(const int *)y - *(const int *)x) * t);
		return true;
	case K_WORD:
		if (p->at != offsetof(struct style, visibility) || t <= 0 ||
		    t >= 1)
			return false;
		*(uint8_t *)to = a->visibility == W_visible || b->visibility ==
		    W_visible ? W_visible : a->visibility;
		return true;
	default:
		break;
	}
	if (p->call == call_font_size || p->call == call_opacity || p->call ==
	    call_border_width) {
		*(float *)to = fmaxf(*(const float *)x + (*(const float *)y -
		    *(const float *)x) * t, 0);
		if (p->call == call_opacity)
			st->opacity = fminf(st->opacity, 1);
		if (p->call == call_border_width)
			*(float *)to = floorf(*(float *)to);
		return true;
	}
	if (p->call == call_line_height)
		return len_mix(a->line_height, b->line_height, t,
		    &st->line_height);
	if (p->call == call_translate)
		return len_mix(a->also_x, b->also_x, t, &st->also_x) &&
		    len_mix(a->also_y, b->also_y, t, &st->also_y);
	if (p->call == call_origin) {
		const struct pivot *q = x, *r = y;
		struct pivot *o = to;

		return len_mix(q->x, r->x, t, &o->x) && len_mix(q->y, r->y, t,
		    &o->y) && len_mix(q->z, r->z, t, &o->z);
	}
	if (p->call == call_z) {
		if (a->z_auto || b->z_auto)
			return false;
		st->z = (int)roundf((float)a->z + (float)(b->z - a->z) * t);
		st->z_auto = false;
		return true;
	}
	if (p->call == call_shadow) {
		const struct shadows *k[2] = { shadows_of(p, a), shadows_of(p,
		    b) };
		struct shadows *new;
		int m, n = k[0] != NULL ? k[0]->n : 0;

		if (k[1] != NULL && k[1]->n > n)
			n = k[1]->n;
		if (n == 0)
			return false;
		new = shadows_new(c->a, n);
		for (m = 0; m < n; m++) {
			struct shadow q[2] = { { 0 } };
			int j;

			for (j = 0; j < 2; j++)
				if (k[j] != NULL && m < k[j]->n) {
					q[j] = k[j]->s[m];
					q[j].color = shadow_color(&q[j], j == 0
					    ? a : b);
				}
			for (j = 0; j < 2; j++)
				if (k[j] == NULL || m >= k[j]->n) {
					q[j].inside = q[!j].inside;
					q[j].color = q[!j].color & 0xffffff;
				}
			if (q[0].inside != q[1].inside)
				return false;
#define MIX(f) new->s[m].f = q[0].f + (q[1].f - q[0].f) * t
			MIX(x);
			MIX(y);
			MIX(blur);
			MIX(spread);
#undef MIX
			new->s[m].blur = fmaxf(new->s[m].blur, 0);
			new->s[m].inside = q[0].inside;
			new->s[m].color = color_mix(q[0].color, q[1].color, t);
		}
		*(const struct shadows **)to = new;
		return true;
	}
	s = text_of(p, a);
	u = text_of(p, b);
	if ((p->kind != K_TEXT && p->call != call_transform && p->call !=
	    call_svg) || (s == NULL &&
	    u == NULL))
		return false;
	if (s == NULL)
		s = other = p->at == offsetof(struct style, scale) ?
		    xstrdup("1 1") : text_nothing(u);
	else if (u == NULL)
		u = other = p->at == offsetof(struct style, scale) ?
		    xstrdup("1 1") : text_nothing(s);
	buf_add(&out, "", 0);
	ok = text_mix(s, u, t, &out);
	if (!ok && p->call == call_transform) {
		/* Different ones: by what they come to */
		struct style l = { .transform = s, .font_size = a->font_size },
		    r = { .transform = u, .font_size = b->font_size };
		double m[16], n[16];
		int k;

		css_matrix(&l, 0, 0, m);
		css_matrix(&r, 0, 0, n);
		for (k = 0; k < 16; k++)
			m[k] += (n[k] - m[k]) * (double)t;
		buf_free(&out);
		css_matrix_say(m, last_around.zoom, &out);
		ok = true;
	}
	if (ok)
		ok = set(c, i, (struct span){ out.p, out.n });
	buf_free(&out);
	free(other);
	return ok;
}

bool
css_mixes(int i, const struct style *a, const struct style *b)
{
	struct arena mem = { 0 };
	struct style st = *a;
	struct ctx c = { .around = &last_around, .a = &mem, .st = &st,
	    .parent = a, .base = "", .root_size = root_size };
	bool ok = mix(&c, i, a, b, 0.5f);

	arena_free(&mem);
	return ok;
}

void
css_mix(struct ctx *c, int i, const struct style *a, const struct style *b,
    float t)
{
	const struct prop *p = &props[i];

	if (!mix(c, i, a, b, t)) {
		a = t < 0.5f ? a : b;
		set_from(c, p, a);
		if (a != c->st->base)
			own_value(c->a, p, c->st, a, c->st->base);
	}
	if (p->at == offsetof(struct style, bg_image) || p->at == offsetof(
	    struct style, bg_place) || p->at == offsetof(struct style,
	    bg_sizes) || p->at == offsetof(struct style, mask_image) ||
	    p->at == offsetof(struct style, mask_place) || p->at == offsetof(
	    struct style, mask_sizes))
		backs(c);
}

void
css_apply(struct ctx *c, const struct decl *d, int n)
{
	int i, early;

	for (early = 1; early >= 0; early--)
		for (i = 0; i < n; i++)
			apply(c, &d[i], early);
	for (i = 0; i < 4; i++)
		if (c->st->border_style[i] == W_none || c->st->border_style[i]
		    == W_hidden)
			c->st->border_width[i] = 0;
}

/* Is one of these in it? */
static bool
names(const char *s, const char *words)
{
	struct span all, one, those, word;

	if (s == NULL)
		return false;
	all = (struct span){ s, strlen(s) };
	while (span_next(&all, &one, ' ')) {
		if (one.n > 0 && one.s[one.n - 1] == ',')
			one.n--;
		those = (struct span){ words, strlen(words) };
		while (span_next(&those, &word, ' '))
			if (one.n == word.n && memcmp(one.s, word.s, word.n) ==
			    0)
				return true;
	}
	return false;
}

void
css_settle(struct style *s)
{
	s->faces = faces_for(s->family, s->weight, s->italic);
	/* The old way to show a part of something */
	if (s->cut != NULL && s->clip_path == NULL && (s->position ==
	    W_absolute || s->position == W_fixed) && starts(s->cut, "rect("))
		s->clip_path = s->cut;
	if (s->overflow_x == W_visible && s->overflow_y == W_visible && names(
	    s->contain, "strict content paint"))
		s->overflow_x = s->overflow_y = W_clip;
	s->mix = s->mixed != NULL ? (uint8_t)blend_named(s->mixed, strlen(
	    s->mixed)) : BLEND_NOT;
	s->turns = s->turns || s->rotate != NULL || s->scale != NULL;
	if (s->turns)
		s->move_x = s->move_y = px(0);
	s->space = s->deep && s->opacity >= 1 && s->filter == NULL &&
	    s->clip_path == NULL && s->mask_image == NULL && s->mix ==
	    BLEND_NOT && s->overflow_x == W_visible && s->overflow_y ==
	    W_visible && !names(s->isolation, "isolate");
	s->stacks = s->turns || s->deep || s->eye.word == W_length || s->transform != NULL || s->filter != NULL ||
	    s->clip_path != NULL || s->mask_image != NULL || s->opacity < 1 ||
	    names(s->isolation, "isolate") ||
	    names(s->will_change, "transform opacity filter position top") ||
	    names(s->contain, "strict content paint layout") ||
	    s->mix != BLEND_NOT || s->behind != NULL;
}

/* After a layout: is there more or less room in some container than its rules
 * were made for? */
bool
css_holders(struct doc *d)
{
	struct node *n;
	float w, h;
	bool other = false;

	if (!any_holders)
		return false;
	for (n = d->root; n != NULL; n = flat_next(n, NULL)) {
		if (n->type != NODE_ELEMENT || n->style == NULL ||
		    n->style->holder == W_normal)
			continue;
		if (!layout_room(n, &w, &h))
			continue;
		if (fabsf(w - n->hold_w) < 0.5f && (n->style->holder != W_size
		    || fabsf(h - n->hold_h) < 0.5f))
			continue;
		n->hold_w = w;
		n->hold_h = h;
		n->held = other = true;
		node_look(n);
	}
	return other;
}
