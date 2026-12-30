/* SPDX-License-Identifier: 0BSD */
/* What scripts find ready: text, and what's known about its characters */
#include <stdio.h>
#include <stdlib.h>

#include "jsint.h"
#include "unicode.h"

#define FN(name) static jsv name(js *J, jsv self, int n, jsv *a)
#define UNUSED (void)self, (void)n, (void)a

/* ---- Characters ---- */

static uint32_t
in_case(const struct case_run *r, int n, uint32_t c)
{
	int low = 0, high = n;

	while (high - low > 1) {
		int mid = (low + high) / 2;

		if (r[mid].from <= c)
			low = mid;
		else
			high = mid;
	}
	r += low;
	if (c < r->from || c > r->to || (c - r->from) % (uint32_t)r->step != 0)
		return c;
	return (uint32_t)((int32_t)c + r->add);
}

uint32_t
js_lower(uint32_t c)
{
	if (c < 128)
		return c >= 'A' && c <= 'Z' ? c + 32 : c;
	return in_case(to_lower, COUNT(to_lower), c);
}

uint32_t
js_upper(uint32_t c)
{
	if (c < 128)
		return c >= 'a' && c <= 'z' ? c - 32 : c;
	return in_case(to_upper, COUNT(to_upper), c);
}

/* All that have another case, one after the other. Returns the next i, or 0. */
int
js_case_runs(uint32_t *c, int i)
{
	/* i counts characters of both tables: found again by going along. */
	static int run, at, last = -1;
	const int nl = COUNT(to_lower), all = nl + COUNT(to_upper);
	const struct case_run *r;

	if (i == 0 || i != last)
		run = at = 0;
	if (run == all) {
		last = -1;
		return 0;
	}
	r = run < nl ? &to_lower[run] : &to_upper[run - nl];
	*c = r->from + (uint32_t)(at * r->step);
	if (*c + (uint32_t)r->step > r->to) {
		run++;
		at = 0;
	} else
		at++;
	return last = i + 1;
}

const char *
js_category(uint32_t c)
{
	int low = 0, high = COUNT(categories);

	while (high - low > 1) {
		int mid = (low + high) / 2;

		if (categories[mid] >> 5 <= c)
			low = mid;
		else
			high = mid;
	}
	return category_names[categories[low] & 31];
}

size_t
js_category_runs(const uint32_t **runs)
{
	*runs = categories;
	return COUNT(categories);
}

const char *
js_category_name(uint32_t run)
{
	return category_names[run & 31];
}

const uint32_t *
js_script(const char *name, int *n)
{
	int i;

	for (i = 0; i < COUNT(scripts); i++)
		if (strcmp(scripts[i].name, name) == 0 || strcmp(
		    scripts[i].code, name) == 0) {
			*n = scripts[i].n;
			return script_runs + scripts[i].from * 2;
		}
	return NULL;
}

const uint32_t *
js_script_nth(int i, int *n)
{
	if (i >= COUNT(scripts))
		return NULL;
	*n = scripts[i].n;
	return script_runs + scripts[i].from * 2;
}

/* ---- Bits of text ---- */

/* The text that a method of strings is called on */
static jsv
text_of(js *J, jsv self, const char *what)
{
	if (js_is_str(self))
		return self;
	if (js_is_none(self))
		js_type_error(J, "String.prototype.%s called on null or "
		    "undefined", what);
	return js_to_str(J, self);
}
#define THIS text_of(J, self, js_utf8(J, js_key_str(J, J->callee->name), NULL))

double
js_text_find(js *J, jsv in, jsv what, double from)
{
	const struct js_str *s = js_flat(J, in), *w = js_flat(J, what);
	uint32_t n = s->c.len, m = w->c.len, i, k;
	unsigned first;

	if (from + m > n)
		return -1;
	i = (uint32_t)from;
	if (m == 0)
		return i;
	first = js_unit_at(w, 0);
	if (!s->c.more) {
		if (w->c.more)
			return -1;
		for (; i + m <= n; i++) {
			const uint8_t *p = memchr(s->p8 + i, (int)first, n - m
			    + 1 - i);

			if (p == NULL)
				return -1;
			i = (uint32_t)(p - s->p8);
			if (memcmp(p, w->p8, m) == 0)
				return i;
		}
		return -1;
	}
	for (; i + m <= n; i++) {
		if (s->p16[i] != first)
			continue;
		for (k = 1; k < m && s->p16[i + k] == js_unit_at(w, k); k++)
			;
		if (k == m)
			return i;
	}
	return -1;
}

static bool
same_at(js *J, jsv in, jsv what, double at)
{
	const struct js_str *s = js_flat(J, in), *w = js_flat(J, what);
	uint32_t k;

	if (at < 0 || at + w->c.len > s->c.len)
		return false;
	for (k = 0; k < w->c.len; k++)
		if (js_unit_at(s, (uint32_t)at + k) != js_unit_at(w, k))
			return false;
	return true;
}

static uint32_t
point_at(const struct js_str *s, uint32_t i, uint32_t *len)
{
	uint32_t c = js_unit_at(s, i), d;

	*len = 1;
	if ((c & 0xfc00) == 0xd800 && i + 1 < s->c.len && ((d = js_unit_at(s, i
	    + 1)) & 0xfc00) == 0xdc00) {
		*len = 2;
		return 0x10000 + ((c & 0x3ff) << 10) + (d & 0x3ff);
	}
	return c;
}

/* Units that become text */
struct units { uint16_t *p; size_t n, room; };

static void
unit_add(js *J, struct units *u, uint32_t c)
{
	if (u->n + 2 > u->room) {
		size_t room = u->room * 2 + 64;
		uint16_t *p = js_bytes(J, room * 2);

		if (u->n > 0)
			memcpy(p, u->p, u->n * 2);
		u->p = p;
		u->room = room;
	}
	if (c > 0xffff) {
		u->p[u->n++] = (uint16_t)(0xd7c0 + (c >> 10));
		c = 0xdc00 | (c & 0x3ff);
	}
	u->p[u->n++] = (uint16_t)c;
}

/* ---- Looking ---- */

FN(text_new)
{
	jsv v = NAME(empty);
	struct js_wrap *w;

	(void)self;
	if (n > 0)
		v = J->target == JS_UNDEF && js_is_sym(a[0]) ? js_text(J,
		    js_say(J, a[0])) : js_to_str(J, a[0]);
	if (J->target == JS_UNDEF)
		return v;
	w = js_obj_make(J, OBJ_STR, sizeof(*w), js_proto_for(J, J->target,
	    P_STRING));
	w->c.flags |= OBJ_ODD;
	w->v = v;
	return js_from_obj(w);
}

FN(text_from_units)
{
	uint16_t *p;
	int i;

	(void)self;
	if (n == 1)
		return js_unit(J, (uint16_t)js_to_i32(J, a[0]));
	p = js_bytes(J, (size_t)n * 2 + 2);
	for (i = 0; i < n; i++)
		p[i] = (uint16_t)js_to_i32(J, a[i]);
	return js_units(J, p, (size_t)n);
}

FN(text_from_points)
{
	struct units u = { 0 };
	int i;

	(void)self;
	for (i = 0; i < n; i++) {
		double d = js_to_num(J, a[i]);

		if (!(d >= 0) || d > 0x10ffff || d != trunc(d))
			js_fail(J, P_RANGE_ERROR, "Invalid code point %s",
			    js_say(J, js_num(d)));
		unit_add(J, &u, (uint32_t)d);
	}
	return js_units(J, u.p, u.n);
}

FN(text_raw)
{
	jsv raw = js_get(J, js_from_obj(js_to_obj(J, ARG(0))), NAME(raw));
	struct js_arr *parts = js_arr_new(J, 0);
	double len, i;

	(void)self;
	raw = js_from_obj(js_to_obj(J, raw));
	len = js_length(J, raw);
	for (i = 0; i < len; i++) {
		js_push(J, parts, js_to_str(J, js_get(J, raw, js_num(i))));
		if (i + 1 < len && i + 1 < n)
			js_push(J, parts, js_to_str(J, a[(int)i + 1]));
	}
	return js_glue(J, parts);
}

FN(text_value)
{
	(void)n, (void)a;
	if (js_is(self, OBJ_STR))
		return ((struct js_wrap *)js_ptr(self))->v;
	if (!js_is_str(self))
		js_type_error(J, "String.prototype.toString requires that "
		    "'this' be a String");
	return self;
}

enum { AT, CHAR_AT, CODE_AT, POINT_AT };

FN(text_at)
{
	jsv s = THIS;
	double i = js_to_int(J, ARG(0)), len = js_len(s);
	uint32_t k;

	if (J->callee->magic == AT && i < 0)
		i += len;
	if (i < 0 || i >= len)
		return J->callee->magic == CHAR_AT ? NAME(empty) :
		    J->callee->magic == CODE_AT ? JS_NAN : JS_UNDEF;
	switch (J->callee->magic) {
	case CODE_AT:
		return js_num(js_unit_at(js_flat(J, s), (uint32_t)i));
	case POINT_AT:
		return js_num(point_at(js_flat(J, s), (uint32_t)i, &k));
	default:
		return js_unit(J, js_unit_at(js_flat(J, s), (uint32_t)i));
	}
}

FN(text_concat)
{
	jsv s = THIS;
	int i;

	for (i = 0; i < n; i++)
		s = js_join(J, s, js_to_str(J, a[i]));
	return s;
}

static bool
is_regexp(js *J, jsv v)
{
	jsv m;

	if (!js_is_obj(v))
		return false;
	m = js_get(J, v, SYM(match));
	return m != JS_UNDEF ? js_truth(J, m) : js_is(v, OBJ_REGEXP);
}

enum { FIND, FIND_LAST, HAS, BEGINS, ENDS };

FN(text_find)
{
	jsv s = THIS, w;
	int what = J->callee->magic;
	double len = js_len(s), at;

	if (what >= HAS && is_regexp(J, ARG(0)))
		js_type_error(J, "First argument to String.prototype.%s must "
		    "not be a regular expression", js_utf8(J, J->callee->name,
		    NULL));
	w = js_to_str(J, ARG(0));
	if (what == FIND_LAST) {
		at = js_to_num(J, ARG(1));
		at = at != at ? len : fmax(0, fmin(trunc(at), len));
		for (at = fmin(at, len - js_len(w)); at >= 0; at--)
			if (same_at(J, s, w, at))
				return js_num(at);
		return js_num(-1);
	}
	at = ARG(1) == JS_UNDEF ? what == ENDS ? len : 0 : js_to_int(J, a[1]);
	at = fmax(0, fmin(at, len));
	switch (what) {
	case FIND: return js_num(js_text_find(J, s, w, at));
	case HAS: return js_bool(js_text_find(J, s, w, at) >= 0);
	case BEGINS: return js_bool(same_at(J, s, w, at));
	default: return js_bool(same_at(J, s, w, at - js_len(w)));
	}
}

FN(text_compare)
{
	jsv s = THIS, t = js_to_str(J, ARG(0));
	const struct js_str *x = js_flat(J, s), *y = js_flat(J, t);
	uint32_t i;
	int pass;

	/* First without looking at accents and capitals, as in a dictionary */
	for (pass = 0; pass < 2; pass++) {
		for (i = 0; i < x->c.len && i < y->c.len; i++) {
			uint32_t c = js_unit_at(x, i), d = js_unit_at(y, i);
			int k, low, high;

			if (c == d)
				continue;
			if (pass == 1)
				/* Small ones come first. */
				return js_num(js_lower(c) == js_lower(d) ? c ==
				    js_lower(c) ? -1 : 1 : c < d ? -1 : 1);
			for (k = 0; k < 2; k++) {
				uint32_t *p = k ? &d : &c;

				for (low = 0, high = COUNT(made_of); high -
				    low > 1;) {
					int mid = (low + high) / 2;

					if (made_of[mid].c <= *p)
						low = mid;
					else
						high = mid;
				}
				if (made_of[low].c == *p)
					*p = made_of[low].a;
				*p = js_lower(*p);
			}
			if (c != d) {
				bool l = js_category(c)[0] == 'L', m =
				    js_category(d)[0] == 'L', nc =
				    js_category(c)[0] == 'N', nd =
				    js_category(d)[0] == 'N';

				/* Signs, then digits, then letters */
				if (l != m)
					return js_num(l ? 1 : -1);
				if (nc != nd)
					return js_num(nc ? 1 : -1);
				return js_num(c < d ? -1 : 1);
			}
		}
		if (x->c.len != y->c.len)
			return js_num(x->c.len < y->c.len ? -1 : 1);
	}
	return js_num(0);
}

/* ---- Parts ---- */

FN(text_part)
{
	jsv s = THIS;
	double len = js_len(s), from, to;

	switch (J->callee->magic) {
	case 0:						/* slice */
		from = js_index_arg(J, ARG(0), len, 0);
		to = js_index_arg(J, ARG(1), len, len);
		break;
	case 1:						/* substring */
		from = fmax(0, fmin(js_to_int(J, ARG(0)), len));
		to = ARG(1) == JS_UNDEF ? len : fmax(0, fmin(js_to_int(J,
		    a[1]), len));
		if (from > to) {
			double t = from;

			from = to;
			to = t;
		}
		break;
	default:					/* substr */
		from = js_index_arg(J, ARG(0), len, 0);
		to = ARG(1) == JS_UNDEF ? len : fmin(from + js_to_int(J, a[1]),
		    len);
	}
	return from < to ? js_part(J, s, (uint32_t)from, (uint32_t)to) :
	    NAME(empty);
}

FN(text_trim)
{
	jsv v = THIS;
	const struct js_str *s = js_flat(J, v);
	uint32_t from = 0, to = s->c.len;

	(void)n, (void)a;
	if (J->callee->magic != 2)
		while (from < to && js_blank(js_unit_at(s, from)))
			from++;
	if (J->callee->magic != 1)
		while (to > from && js_blank(js_unit_at(s, to - 1)))
			to--;
	return js_part(J, v, from, to);
}

static jsv
repeat(js *J, jsv v, double count)
{
	uint32_t len = js_len(v);
	struct js_str *r;
	const struct js_str *s;
	size_t i, all, unit;

	if (len == 0 || count == 0)
		return NAME(empty);
	if (len * count > (1 << 29))
		js_fail(J, P_RANGE_ERROR, "Invalid string length");
	s = js_flat(J, v);
	r = js_str_make(J, (size_t)(len * count), s->c.more);
	unit = (size_t)len << s->c.more;
	all = unit * (size_t)count;
	memcpy(r->p8, s->p8, unit);
	for (i = unit; i < all; i *= 2)
		memcpy(r->p8 + i, r->p8, i * 2 < all ? i : all - i);
	return js_from_str(r);
}

FN(text_repeat)
{
	jsv s = THIS;
	double count = js_to_int(J, ARG(0));

	if (count < 0 || isinf(count))
		js_fail(J, P_RANGE_ERROR, "Invalid count value: %s", js_say(J,
		    ARG(0)));
	return repeat(J, s, count);
}

FN(text_pad)
{
	jsv s = THIS, with;
	double len = js_length(J, js_from_obj(js_obj_new(J, P_OBJECT))),
	    want = js_to_int(J, ARG(0)), missing;

	(void)len;
	if (want <= js_len(s))
		return s;
	with = ARG(1) == JS_UNDEF ? js_unit(J, ' ') : js_to_str(J, a[1]);
	if (js_len(with) == 0)
		return s;
	missing = want - js_len(s);
	if (want > (1 << 29))
		js_fail(J, P_RANGE_ERROR, "Invalid string length");
	with = js_part(J, repeat(J, with, ceil(missing / js_len(with))), 0,
	    (uint32_t)missing);
	return J->callee->magic ? js_join(J, s, with) : js_join(J, with, s);
}

/* ---- Capitals ---- */

/* Is it the last letter of a word? For sigma */
static bool
ends_word(const struct js_str *s, uint32_t i)
{
	uint32_t k;

	for (k = i; k > 0; k--) {
		const char *c = js_category(js_unit_at(s, k - 1));

		if (c[0] == 'L')
			break;
		if (c[0] != 'M' && js_unit_at(s, k - 1) != '\'')
			return false;
	}
	if (k == 0)
		return false;
	for (k = i + 1; k < s->c.len; k++) {
		const char *c = js_category(js_unit_at(s, k));

		if (c[0] == 'L')
			return false;
		if (c[0] != 'M' && js_unit_at(s, k) != '\'')
			break;
	}
	return true;
}

FN(text_case)
{
	jsv v = THIS;
	const struct js_str *s = js_flat(J, v);
	bool up = J->callee->magic;
	struct units u = { 0 };
	uint32_t i, k, len;

	(void)n, (void)a;
	if (!s->c.more) {
		for (i = 0; i < s->c.len && s->p8[i] < 128 && (up ?
		    js_upper(s->p8[i]) : js_lower(s->p8[i])) == s->p8[i]; i++)
			;
		if (i == s->c.len)
			return v;
		for (k = i; k < s->c.len && s->p8[k] < 128; k++)
			;
		if (k == s->c.len) {
			struct js_str *r = js_str_make(J, k, false);

			for (i = 0; i < k; i++)
				r->p8[i] = (uint8_t)(up ? js_upper(s->p8[i]) :
				    js_lower(s->p8[i]));
			return js_from_str(r);
		}
	}
	for (i = 0; i < s->c.len; i += len) {
		uint32_t c = point_at(s, i, &len);

		if (up) {
			int low = 0, high = COUNT(to_upper_more);

			while (high - low > 1) {
				int mid = (low + high) / 2;

				if (to_upper_more[mid].c <= c)
					low = mid;
				else
					high = mid;
			}
			if (to_upper_more[low].c == c) {
				for (k = 0; k < 3; k++)
					if (to_upper_more[low].to[k] != 0)
						unit_add(J, &u,
						    to_upper_more[low].to[k]);
				continue;
			}
			unit_add(J, &u, js_upper(c));
		} else if (c == 0x130) {
			unit_add(J, &u, 'i');
			unit_add(J, &u, 0x307);
		} else
			unit_add(J, &u, c == 0x3a3 && ends_word(s, i) ? 0x3c2 :
			    js_lower(c));
	}
	return js_units(J, u.p, u.n);
}

/* ---- The same text in different ways ---- */

static int
order_of(uint32_t c)
{
	int low = 0, high = COUNT(orders);

	if (c < 0x300 || c > 0xffff)
		return 0;
	while (high - low > 1) {
		int mid = (low + high) / 2;

		if (orders[mid] >> 8 <= c)
			low = mid;
		else
			high = mid;
	}
	return (int)(orders[low] & 255);
}

static void
take_apart(js *J, struct units *u, uint32_t c, bool compat)
{
	int low = 0, high = COUNT(made_of);

	if (c >= 0xac00 && c < 0xd7a4) {
		uint32_t k = c - 0xac00;

		unit_add(J, u, 0x1100 + k / 588);
		unit_add(J, u, 0x1161 + k % 588 / 28);
		if (k % 28 != 0)
			unit_add(J, u, 0x11a7 + k % 28);
		return;
	}
	if (compat) {
		/* The usual ones: wide Latin, and ligatures */
		static const char *const f[] = { "ff", "fi", "fl", "ffi",
		    "ffl", "st", "st" };
		const char *p;

		if (c >= 0xff01 && c <= 0xff5e)
			c -= 0xfee0;
		else if (c == 0x3000 || c == 0xa0 || (c >= 0x2000 && c <=
		    0x200a) || c == 0x202f)
			c = ' ';
		else if (c >= 0xfb00 && c <= 0xfb06) {
			for (p = f[c - 0xfb00]; *p != '\0'; p++)
				unit_add(J, u, (uint32_t)*p);
			return;
		} else if (c == 0xb2 || c == 0xb3 || c == 0xb9)
			c = c == 0xb9 ? '1' : c - 0xb0 + '0';
		else if (c >= 0x2070 && c <= 0x2079)
			c = c - 0x2070 + '0';
		else if (c >= 0x2080 && c <= 0x2089)
			c = c - 0x2080 + '0';
		else if (c >= 0x2460 && c <= 0x2468)
			c = c - 0x2460 + '1';
		else if (c == 0x2026) {
			for (low = 0; low < 3; low++)
				unit_add(J, u, '.');
			return;
		} else if (c == 0x2122) {
			unit_add(J, u, 'T');
			c = 'M';
		}
	}
	if (c < 0xc0 || c > 0xffff) {
		unit_add(J, u, c);
		return;
	}
	while (high - low > 1) {
		int mid = (low + high) / 2;

		if (made_of[mid].c <= c)
			low = mid;
		else
			high = mid;
	}
	if (made_of[low].c != c) {
		unit_add(J, u, c);
		return;
	}
	take_apart(J, u, made_of[low].a, compat);
	if (made_of[low].b != 0)
		take_apart(J, u, made_of[low].b, compat);
}

static int
by_parts(const void *x, const void *y)
{
	const struct made_of *a = &made_of[*(const uint16_t *)x], *b =
	    &made_of[*(const uint16_t *)y];

	return a->a != b->a ? a->a < b->a ? -1 : 1 : a->b != b->b ? a->b <
	    b->b ? -1 : 1 : 0;
}

static uint32_t
put_together(uint32_t a, uint32_t b)
{
	static uint16_t sorted[COUNT(made_of)];
	static int nsorted;
	int low = 0, high, i;

	if (a >= 0x1100 && a < 0x1113 && b >= 0x1161 && b < 0x1176)
		return 0xac00 + ((a - 0x1100) * 21 + b - 0x1161) * 28;
	if (a >= 0xac00 && a < 0xd7a4 && (a - 0xac00) % 28 == 0 && b > 0x11a7
	    && b < 0x11c3)
		return a + b - 0x11a7;
	if (nsorted == 0) {
		for (i = 0; i < COUNT(made_of); i++)
			if (made_of[i].back && made_of[i].b != 0)
				sorted[nsorted++] = (uint16_t)i;
		qsort(sorted, (size_t)nsorted, sizeof(*sorted), by_parts);
	}
	for (high = nsorted; high - low > 0;) {
		int mid = (low + high) / 2;
		const struct made_of *m = &made_of[sorted[mid]];

		if (m->a == a && m->b == b)
			return m->c;
		if (m->a < a || (m->a == a && m->b < b))
			low = mid + 1;
		else
			high = mid;
	}
	return 0;
}

FN(text_normalize)
{
	jsv v = THIS;
	const struct js_str *s;
	const char *form = "NFC";
	struct units u = { 0 };
	uint32_t i, len;
	size_t k;

	if (ARG(0) != JS_UNDEF)
		form = js_utf8(J, js_to_str(J, a[0]), NULL);
	if (strcmp(form, "NFC") != 0 && strcmp(form, "NFD") != 0 && strcmp(form,
	    "NFKC") != 0 && strcmp(form, "NFKD") != 0)
		js_fail(J, P_RANGE_ERROR, "The normalization form should be "
		    "one of NFC, NFD, NFKC, NFKD.");
	s = js_flat(J, v);
	for (i = 0; !s->c.more && i < s->c.len && s->p8[i] < 128; i++)
		;
	if (i == s->c.len)
		return v;
	for (i = 0; i < s->c.len; i += len)
		take_apart(J, &u, point_at(s, i, &len), form[2] == 'K');
	for (k = 1; k < u.n; k++) {
		int o = order_of(u.p[k]);
		size_t to = k;
		uint16_t c = u.p[k];

		if (o == 0)
			continue;
		for (; to > 0 && order_of(u.p[to - 1]) > o; to--)
			u.p[to] = u.p[to - 1];
		u.p[to] = c;
	}
	if (form[strlen(form) - 1] == 'C') {
		size_t out = 0, start = 0;
		int last = -1;
		bool have = false;

		for (k = 0; k < u.n; k++) {
			uint32_t c = u.p[k], r;
			int o = order_of(c);

			if (have && last < o + (last == -1) && (r =
			    put_together(u.p[start], c)) != 0) {
				u.p[start] = (uint16_t)r;
				continue;
			}
			if (o == 0) {
				start = out;
				have = true;
				last = -1;
			} else
				last = o;
			u.p[out++] = (uint16_t)c;
		}
		u.n = out;
	}
	return js_units(J, u.p, u.n);
}

FN(text_well)
{
	jsv v = THIS;
	const struct js_str *s = js_flat(J, v);
	struct units u = { 0 };
	uint32_t i, len;

	(void)n, (void)a;
	for (i = 0; i < s->c.len; i += len) {
		uint32_t c = point_at(s, i, &len);

		if (c >= 0xd800 && c < 0xe000) {
			if (J->callee->magic == 0)
				return JS_FALSE;
			c = 0xfffd;
		}
		if (J->callee->magic == 1)
			unit_add(J, &u, c);
	}
	return J->callee->magic == 0 ? JS_TRUE : js_units(J, u.p, u.n);
}

/* ---- With regular expressions ---- */

/* What $1 and so on stand for */
jsv
js_subst(js *J, jsv s, jsv match, double at, struct js_arr *caps, jsv named,
    jsv with)
{
	struct js_arr *parts;
	const struct js_str *w = js_flat(J, with);
	uint32_t i, from = 0, m = caps != NULL ? caps->n : 0, len = w->c.len;

	for (i = 0; i < len && js_unit_at(w, i) != '$'; i++)
		;
	if (i == len)
		return with;
	parts = js_arr_new(J, 0);
	for (; i < len; i++) {
		uint32_t c, used = 2, k;
		jsv v;

		if (js_unit_at(w, i) != '$' || i + 1 == len)
			continue;
		c = js_unit_at(w, i + 1);
		if (c == '$')
			v = js_unit(J, '$');
		else if (c == '&')
			v = match;
		else if (c == '`')
			v = js_part(J, s, 0, (uint32_t)at);
		else if (c == '\'')
			v = at + js_len(match) < js_len(s) ? js_part(J, s,
			    (uint32_t)at + js_len(match), js_len(s)) :
			    NAME(empty);
		else if (c >= '0' && c <= '9') {
			k = c - '0';
			if (i + 2 < len && js_unit_at(w, i + 2) >= '0' &&
			    js_unit_at(w, i + 2) <= '9' && k * 10 +
			    js_unit_at(w, i + 2) - '0' <= m && k * 10 +
			    js_unit_at(w, i + 2) - '0' > 0) {
				k = k * 10 + js_unit_at(w, i + 2) - '0';
				used = 3;
			}
			if (k == 0 || k > m)
				continue;
			v = caps->v[k - 1];
			if (v == JS_UNDEF)
				v = NAME(empty);
		} else if (c == '<' && named != JS_UNDEF) {
			for (k = i + 2; k < len && js_unit_at(w, k) != '>';
			    k++)
				;
			if (k == len)
				continue;
			v = js_get(J, named, js_key(J, js_part(J, with, i + 2,
			    k)));
			v = v == JS_UNDEF ? NAME(empty) : js_to_str(J, v);
			used = k + 1 - i;
		} else
			continue;
		js_push(J, parts, js_part(J, with, from, i));
		js_push(J, parts, v);
		i += used - 1;
		from = i + 1;
	}
	js_push(J, parts, js_part(J, with, from, len));
	return js_glue(J, parts);
}

FN(text_replace)
{
	bool all = J->callee->magic;
	jsv s, w, f = ARG(1), v;
	struct js_arr *parts;
	double at, from = 0;

	if (js_is_none(self))
		text_of(J, self, all ? "replaceAll" : "replace");
	if (js_is_obj(ARG(0))) {
		if (all && is_regexp(J, a[0]) && js_text_find(J, js_to_str(J,
		    js_get(J, a[0], NAME(flags))), js_unit(J, 'g'), 0) < 0)
			js_type_error(J, "replaceAll must be called with a "
			    "global RegExp");
		v = js_get(J, a[0], SYM(replace));
		if (!js_is_none(v)) {
			jsv args[2] = { self, f };

			return js_call(J, v, a[0], 2, args);
		}
	}
	s = js_to_str(J, self);
	w = js_to_str(J, ARG(0));
	if (!js_calls(f))
		f = js_to_str(J, f);
	at = js_text_find(J, s, w, 0);
	if (at < 0)
		return s;
	parts = js_arr_new(J, 0);
	do {
		js_push(J, parts, js_part(J, s, (uint32_t)from,
		    (uint32_t)at));
		if (js_is_str(f))
			v = js_subst(J, s, w, at, NULL, JS_UNDEF, f);
		else {
			jsv args[3] = { w, js_num(at), s };

			v = js_to_str(J, js_call(J, f, JS_UNDEF, 3, args));
		}
		js_push(J, parts, v);
		from = at + js_len(w);
		at = all ? js_text_find(J, s, w, from + (js_len(w) == 0)) :
		    -1;
	} while (at >= 0);
	if (from < js_len(s))
		js_push(J, parts, js_part(J, s, (uint32_t)from, js_len(s)));
	return js_glue(J, parts);
}

FN(text_split)
{
	jsv s, w, v;
	struct js_arr *r;
	double at, from = 0, most;

	if (js_is_none(self))
		text_of(J, self, "split");
	if (js_is_obj(ARG(0))) {
		v = js_get(J, a[0], SYM(split));
		if (!js_is_none(v)) {
			jsv args[2] = { self, ARG(1) };

			return js_call(J, v, a[0], 2, args);
		}
	}
	s = js_to_str(J, self);
	most = ARG(1) == JS_UNDEF ? 4294967295.0 : (uint32_t)js_to_i32(J,
	    a[1]);
	w = js_to_str(J, ARG(0));
	r = js_arr_new(J, 0);
	if (most == 0)
		return js_from_obj(r);
	if (ARG(0) == JS_UNDEF) {
		js_push(J, r, s);
		return js_from_obj(r);
	}
	if (js_len(w) == 0) {
		const struct js_str *x = js_flat(J, s);
		uint32_t i;

		for (i = 0; i < x->c.len && i < most; i++)
			js_push(J, r, js_unit(J, js_unit_at(x, i)));
		return js_from_obj(r);
	}
	while ((at = js_text_find(J, s, w, from)) >= 0) {
		js_push(J, r, js_part(J, s, (uint32_t)from, (uint32_t)at));
		if (r->n >= most)
			return js_from_obj(r);
		from = at + js_len(w);
	}
	js_push(J, r, js_part(J, s, (uint32_t)from, js_len(s)));
	return js_from_obj(r);
}

FN(text_match)
{
	int what = J->callee->magic;		/* match, search, matchAll */
	jsv sym = what == 0 ? SYM(match) : what == 1 ? SYM(search) :
	    SYM(matchAll), v, rx, s;

	if (js_is_none(self))
		text_of(J, self, what == 0 ? "match" : what == 1 ? "search" :
		    "matchAll");
	if (js_is_obj(ARG(0))) {
		if (what == 2 && is_regexp(J, a[0]) && js_text_find(J,
		    js_to_str(J, js_get(J, a[0], NAME(flags))), js_unit(J,
		    'g'), 0) < 0)
			js_type_error(J, "String.prototype.matchAll called "
			    "with a non-global RegExp argument");
		v = js_get(J, a[0], sym);
		if (!js_is_none(v))
			return js_call(J, v, a[0], 1, &self);
	}
	s = js_to_str(J, self);
	rx = js_regexp_new(J, ARG(0) == JS_UNDEF ? NAME(empty) : js_to_str(J,
	    a[0]), what == 2 ? js_unit(J, 'g') : NAME(empty), JS_UNDEF);
	return js_invoke(J, rx, sym, 1, &s);
}

FN(text_iter)
{
	jsv s = text_of(J, self, "[Symbol.iterator]");

	(void)n, (void)a;
	return js_iter_new(J, P_STRING_ITER, s, 1);
}

static const char *const tags[][3] = { { "anchor", "a", "name" }, { "big",
	"big" }, { "blink", "blink" }, { "bold", "b" }, { "fixed", "tt" }, {
	"fontcolor", "font", "color" }, { "fontsize", "font", "size" }, {
	"italics", "i" }, { "link", "a", "href" }, { "small", "small" }, {
	"strike", "strike" }, { "sub", "sub" }, { "sup", "sup" } };

FN(text_tag)
{
	const char *const *t = tags[J->callee->magic];
	jsv s = text_of(J, self, t[0]);
	struct buf b = { 0 };
	jsv v = t[2] != NULL ? js_to_str(J, ARG(0)) : JS_UNDEF, head;

	(void)n;
	buf_printf(&b, "<%s", t[1]);
	if (t[2] != NULL)
		buf_printf(&b, " %s=\"", t[2]);
	else
		buf_char(&b, '>');
	head = js_text_buf(J, &b);
	if (t[2] != NULL) {
		struct units u = { 0 };
		const struct js_str *x = js_flat(J, v);
		uint32_t i;
		const char *q;

		for (i = 0; i < x->c.len; i++)
			if (js_unit_at(x, i) == '"')
				for (q = "&quot;"; *q != '\0'; q++)
					unit_add(J, &u, (uint32_t)*q);
			else
				unit_add(J, &u, js_unit_at(x, i));
		head = js_join(J, js_join(J, head, js_units(J, u.p, u.n)),
		    js_text(J, "\">"));
	}
	buf_printf(&b, "</%s>", t[1]);
	return js_join(J, js_join(J, head, s), js_text_buf(J, &b));
}

void
js_lib_text(js *J)
{
	static const struct js_def on_ctor[] = {
		{ "fromCharCode", text_from_units, 1, 0, 0 },
		{ "fromCodePoint", text_from_points, 1, 0, 0 },
		{ "raw", text_raw, 1, 0, 0 },
	}, on_proto[] = {
		{ "at", text_at, 1, 0, AT },
		{ "charAt", text_at, 1, 0, CHAR_AT },
		{ "charCodeAt", text_at, 1, 0, CODE_AT },
		{ "codePointAt", text_at, 1, 0, POINT_AT },
		{ "concat", text_concat, 1, 0, 0 },
		{ "endsWith", text_find, 1, 0, ENDS },
		{ "includes", text_find, 1, 0, HAS },
		{ "indexOf", text_find, 1, 0, FIND },
		{ "isWellFormed", text_well, 0, 0, 0 },
		{ "lastIndexOf", text_find, 1, 0, FIND_LAST },
		{ "localeCompare", text_compare, 1, 0, 0 },
		{ "match", text_match, 1, 0, 0 },
		{ "matchAll", text_match, 1, 0, 2 },
		{ "normalize", text_normalize, 0, 0, 0 },
		{ "padEnd", text_pad, 1, 0, 1 },
		{ "padStart", text_pad, 1, 0, 0 },
		{ "repeat", text_repeat, 1, 0, 0 },
		{ "replace", text_replace, 2, 0, 0 },
		{ "replaceAll", text_replace, 2, 0, 1 },
		{ "search", text_match, 1, 0, 1 },
		{ "slice", text_part, 2, 0, 0 },
		{ "split", text_split, 2, 0, 0 },
		{ "startsWith", text_find, 1, 0, BEGINS },
		{ "substr", text_part, 2, 0, 2 },
		{ "substring", text_part, 2, 0, 1 },
		{ "toLocaleLowerCase", text_case, 0, 0, 0 },
		{ "toLocaleUpperCase", text_case, 0, 0, 1 },
		{ "toLowerCase", text_case, 0, 0, 0 },
		{ "toString", text_value, 0, 0, 0 },
		{ "toUpperCase", text_case, 0, 0, 1 },
		{ "toWellFormed", text_well, 0, 0, 1 },
		{ "trim", text_trim, 0, 0, 0 },
		{ "trimEnd", text_trim, 0, 0, 2 },
		{ "trimStart", text_trim, 0, 0, 1 },
		{ "valueOf", text_value, 0, 0, 0 },
		{ "@@iterator", text_iter, 0, 0, 0 },
	};
	struct js_fn *c = js_ctor(J, "String", text_new, 1, P_STRING);
	struct js_obj *p = J->protos[P_STRING];
	int i;

	js_defs(J, (struct js_obj *)c, on_ctor, COUNT(on_ctor));
	js_defs(J, p, on_proto, COUNT(on_proto));
	js_def(J, p, js_atom_text(J, "trimLeft", 8), js_get_text(J,
	    js_from_obj(p), "trimStart"), PW | PC);
	js_def(J, p, js_atom_text(J, "trimRight", 9), js_get_text(J,
	    js_from_obj(p), "trimEnd"), PW | PC);
	for (i = 0; i < COUNT(tags); i++) {
		struct js_def d = { tags[i][0], text_tag, tags[i][2] != NULL,
		    0, (uint8_t)i };

		js_defs(J, p, &d, 1);
	}
}
