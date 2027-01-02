/* SPDX-License-Identifier: 0BSD */
/* From the text of a script to a tree, and to what each name in it means */
#include <stdio.h>
#include <stdlib.h>

#include "jsint.h"

struct token {
	enum tok type;
	int word;		/* K_..., if it's written without \ */
	bool nl;		/* a new line came before it */
	bool octal, bad;	/* 010 or "\1"; a broken \ in a template */
	uint32_t from, to;
	jsv v;			/* a name, text, number; `text` for templates */
	jsv raw;		/* only of templates */
	bool more;		/* the template goes on after ${ } */
};

struct parse {
	js *J;
	struct js_tree *t;
	const char *text, *p, *end;
	struct token tok;
	uint32_t last;			/* where the token before ended */
	struct scope *scope;
	struct fnc *fn;
	bool strict, module, no_in, in_statics;
	struct node **refs;
	size_t nrefs, refs_room;
	struct fnc *evals;		/* what's for eval() to see */
	uint32_t *memo;			/* places where no arrow function is */
	uint32_t nmemo, memo_size;
	uint32_t cover;			/* where a { a = 1 } is */
	jmp_buf *fail;
	int deep;
	struct label { jsv name; struct label *outer; bool loop; } *labels;
	int loops, switches, withs;
	uint32_t soon;			/* a function here runs at once */
	bool eager;			/* compile all of it now */
	struct name { jsv name; uint32_t when; } *names;	/* a hash */
	uint32_t when, names_size;
	jsv *free;			/* names used and not found */
	size_t nfree, free_room;
	char error[200];
	uint32_t error_at;
};

static struct node *assignment(struct parse *p);
static struct node *expression(struct parse *p);
static struct node *statement(struct parse *p, bool decl);
static struct node *function(struct parse *p, uint32_t from, bool async,
    bool expr);
static struct node *class(struct parse *p, bool expr);
static struct node *pattern(struct parse *p, int kind);
static struct node *left_side(struct parse *p);

_Noreturn static void __attribute__((format(printf, 3, 4)))
fail(struct parse *p, uint32_t at, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(p->error, sizeof(p->error), fmt, ap);
	va_end(ap);
	p->error_at = at;
	_longjmp(*p->fail, 1);
}

_Noreturn static void
unexpected(struct parse *p)
{
	uint32_t n = p->tok.to - p->tok.from;

	if (p->tok.type == T_EOF)
		fail(p, p->tok.from, "Unexpected end of input");
	if (p->tok.type == T_STR)
		fail(p, p->tok.from, "Unexpected string");
	fail(p, p->tok.from, "Unexpected token '%.*s'", n < 60 ? (int)n : 60,
	    p->text + p->tok.from);
}

/* ---- Tokens ---- */

static bool
id_start(uint32_t c)
{
	if (c < 128)
		return is_alpha((int)c) || c == '$' || c == '_';
	/* All other letters, more or less: what isn't one, isn't used. */
	return !(c < 0xaa || c == 0xab || c == 0xac || c == 0xae || c ==
	    0xaf || (c > 0xaf && c < 0xc0 && c != 0xb5 && c != 0xba) || c ==
	    0xd7 || c == 0xf7 || (c >= 0x2000 && c < 0x2071 && c != 0x203f &&
	    c != 0x2040) || (c >= 0x2190 && c < 0x2c00) || (c >= 0x2e00 && c <
	    0x3005 && c != 0x2e2f) || c == 0xfeff || (c >= 0xd800 && c <
	    0xf900) || c == 0x1680 || c == 0x180e || c == 0x3030 || (c >=
	    0x300 && c < 0x370) || (c >= 0x1f000 && c < 0x20000));
}

static bool
id_part(uint32_t c)
{
	if (c < 128)
		return is_alpha((int)c) || is_digit((int)c) || c == '$' || c ==
		    '_';
	return id_start(c) || c == 0x200c || c == 0x200d || c == 0xb7 ||
	    (c >= 0x300 && c < 0x370);
}

/* The text after a \u, if it's right */
static bool
unicode_escape(const char **at, const char *end, uint32_t *out)
{
	const char *q = *at;
	uint32_t c = 0;
	int i;

	if (q < end && *q == '{') {
		for (q++; q < end && hex_digit(*q) >= 0; q++) {
			c = c * 16 + (uint32_t)hex_digit(*q);
			if (c > 0x10ffff)
				return false;
		}
		if (q >= end || *q != '}' || q[-1] == '{')
			return false;
		q++;
	} else
		for (i = 0; i < 4; i++, q++) {
			if (q >= end || hex_digit(*q) < 0)
				return false;
			c = c * 16 + (uint32_t)hex_digit(*q);
		}
	*at = q;
	*out = c;
	return true;
}

/* What's simply a part of a name */
static bool in_name[256];

/* Letters may be written as \u0061, too. */
static jsv
name_slow(struct parse *p, const char *from)
{
	struct buf b = { 0 };
	const char *q = from;
	bool first = true;
	uint32_t c;
	jsv v;

	while (q < p->end) {
		const char *was = q;

		if (*q == '\\') {
			if (q + 1 >= p->end || q[1] != 'u' || (q += 2,
			    !unicode_escape(&q, p->end, &c)) || !(first ?
			    id_start(c) : id_part(c)))
				fail(p, (uint32_t)(was - p->text),
				    "Invalid Unicode escape sequence");
		} else {
			c = utf8_get(&q, p->end);
			if (!(first ? id_start(c) : id_part(c))) {
				q = was;
				break;
			}
		}
		buf_utf8(&b, c);
		first = false;
	}
	if (first)
		fail(p, (uint32_t)(from - p->text), "Invalid or unexpected "
		    "token");
	p->p = q;
	v = js_atom_text(p->J, b.p, b.n);
	buf_free(&b);
	return v;
}

static jsv
name(struct parse *p, bool *escaped)
{
	const char *q = p->p, *from = q;
	uint32_t h = JS_HASH_START;

	/* There's a 0 at the end. */
	for (; in_name[(uint8_t)*q]; q++)
		h = JS_HASH_NEXT(h, *q);
	*escaped = false;
	if (*q == '\\' || (*q & 0x80)) {
		jsv v = name_slow(p, from);

		*escaped = memchr(from, '\\', (size_t)(p->p - from)) != NULL;
		return v;
	}
	p->p = q;
	if (q - from > 2)
		return js_atom_hashed(p->J, from, (size_t)(q - from), h);
	return js_atom_text(p->J, from, (size_t)(q - from));
}

struct units { uint16_t *p; size_t n, room; };

static void
unit(struct units *u, uint32_t c)
{
	if (u->n + 2 > u->room) {
		u->room = u->room > 0 ? u->room * 2 : 64;
		u->p = xrealloc(u->p, u->room * 2);
	}
	if (c > 0xffff) {
		u->p[u->n++] = (uint16_t)(0xd7c0 + (c >> 10));
		c = 0xdc00 | (c & 0x3ff);
	}
	u->p[u->n++] = (uint16_t)c;
}

/* All that's simple up to q. */
static void
units_run(struct units *u, const char *p, const char *q)
{
	size_t n = (size_t)(q - p), i;

	if (u->n + n + 2 > u->room) {
		u->room = (u->n + n) * 2 + 64;
		u->p = xrealloc(u->p, u->room * 2);
	}
	for (i = 0; i < n; i++)
		u->p[u->n + i] = (uint8_t)p[i];
	u->n += n;
}

/* One character of text, maybe with a \. False if that's broken. */
static bool
text_char(struct parse *p, struct units *u, bool template)
{
	uint32_t c;

	if (*p->p != '\\') {
		unit(u, utf8_get(&p->p, p->end));
		return true;
	}
	p->p++;
	if (p->p >= p->end)
		return false;
	c = utf8_get(&p->p, p->end);
	switch (c) {
	case 'n': unit(u, '\n'); break;
	case 't': unit(u, '\t'); break;
	case 'r': unit(u, '\r'); break;
	case 'b': unit(u, '\b'); break;
	case 'f': unit(u, '\f'); break;
	case 'v': unit(u, '\v'); break;
	case '\r':
		if (p->p < p->end && *p->p == '\n')
			p->p++;
		break;
	case '\n': case 0x2028: case 0x2029:
		break;
	case 'x':
		if (p->end - p->p < 2 || hex_digit(p->p[0]) < 0 ||
		    hex_digit(p->p[1]) < 0)
			return false;
		unit(u, (uint32_t)(hex_digit(p->p[0]) * 16 +
		    hex_digit(p->p[1])));
		p->p += 2;
		break;
	case 'u':
		if (!unicode_escape(&p->p, p->end, &c))
			return false;
		unit(u, c);
		break;
	case '0': case '1': case '2': case '3': case '4': case '5':
	case '6': case '7': {
		uint32_t v = c - '0';
		bool more = p->p < p->end && is_digit(*p->p);

		if (c == '0' && !more) {
			unit(u, 0);
			break;
		}
		if (template)
			return false;
		p->tok.octal = true;
		if (p->p < p->end && *p->p >= '0' && *p->p <= '7')
			v = v * 8 + (uint32_t)(*p->p++ - '0');
		if (c < '4' && p->p < p->end && *p->p >= '0' && *p->p <= '7')
			v = v * 8 + (uint32_t)(*p->p++ - '0');
		unit(u, v);
		break;
	}
	case '8': case '9':
		if (template)
			return false;
		p->tok.octal = true;
		unit(u, c);
		break;
	default:
		unit(u, c);
	}
	return true;
}

static void
string(struct parse *p, char quote)
{
	const char *q;
	struct units u = { 0 };
	uint32_t h = JS_HASH_START;
	int all = 0;

	/* Most of it is simple. */
	for (q = p->p; q < p->end && *q != quote && *q != '\\' && *q != '\n' &&
	    *q != '\r'; q++) {
		h = JS_HASH_NEXT(h, *q);
		all |= *q;
	}
	if (q < p->end && *q == quote) {
		size_t n = (size_t)(q - p->p);

		p->tok.v = n >= 64 ? js_text_n(p->J, p->p, n) : n > 2 &&
		    (all & 0x80) == 0 ? js_atom_hashed(p->J, p->p, n, h) :
		    js_atom_text(p->J, p->p, n);
		p->p = q + 1;
		return;
	}
	for (;;) {
		for (q = p->p; q < p->end && *q != quote && *q != '\\' &&
		    *q != '\n' && *q != '\r' && !(*q & 0x80); q++)
			;
		units_run(&u, p->p, q);
		p->p = q;
		if (p->p >= p->end || *p->p == '\n' || *p->p == '\r') {
			free(u.p);
			fail(p, p->tok.from, "Invalid or unexpected token");
		}
		if (*p->p == quote)
			break;
		if (!text_char(p, &u, false)) {
			free(u.p);
			fail(p, p->tok.from, "Invalid escape sequence");
		}
	}
	p->p++;
	p->tok.v = js_atom(p->J, js_units(p->J, u.p, u.n));
	free(u.p);
}

/* From after ` or }: up to ${ or ` */
static void
template(struct parse *p)
{
	struct units u = { 0 }, raw = { 0 };
	const char *q;
	bool bad = false;

	p->tok.type = T_TEMPL;
	p->tok.from = (uint32_t)(p->p - p->text) - 1;
	for (;;) {
		const char *from;

		for (q = p->p; q < p->end && *q != '`' && *q != '$' && *q !=
		    '\\' && *q != '\r' && !(*q & 0x80); q++)
			;
		units_run(&u, p->p, q);
		units_run(&raw, p->p, q);
		from = p->p = q;
		if (p->p >= p->end) {
			free(u.p);
			free(raw.p);
			fail(p, p->tok.from, "Unterminated template literal");
		}
		if (*p->p == '`')
			break;
		if (*p->p == '$' && p->p + 1 < p->end && p->p[1] == '{')
			break;
		if (*p->p == '\r') {
			p->p++;
			if (p->p < p->end && *p->p == '\n')
				p->p++;
			unit(&u, '\n');
			unit(&raw, '\n');
			continue;
		}
		if (!text_char(p, &u, true))
			bad = true;
		for (q = from; q < p->p;) {
			if (*q == '\r') {
				q += q + 1 < p->p && q[1] == '\n' ? 2 : 1;
				unit(&raw, '\n');
			} else
				unit(&raw, utf8_get(&q, p->p));
		}
	}
	p->tok.more = *p->p == '$';
	p->p += p->tok.more ? 2 : 1;
	p->tok.bad = bad;
	p->tok.v = bad ? JS_UNDEF : js_units(p->J, u.p, u.n);
	p->tok.raw = js_units(p->J, raw.p, raw.n);
	p->tok.to = (uint32_t)(p->p - p->text);
	free(u.p);
	free(raw.p);
}

static void
number(struct parse *p)
{
	const char *from = p->p, *q = from;
	struct buf b = { 0 };
	int base = 10;
	bool big = false, simple = false;
	double d = 0;

	if (*q == '0' && q + 1 < p->end) {
		int c = lower(q[1]);

		base = c == 'x' ? 16 : c == 'o' ? 8 : c == 'b' ? 2 : 10;
		if (base != 10)
			q += 2;
		else if (is_digit(q[1])) {
			const char *r;

			p->tok.octal = simple = true;
			for (r = q + 1; r < p->end && is_digit(*r); r++)
				if (*r > '7')
					break;
			if (r >= p->end || !is_digit(*r))
				base = 8;
		}
	}
	for (from = q; q < p->end; q++) {
		if (*q == '_' && !simple) {
			if (q == from || q[-1] == '_' || q + 1 >= p->end ||
			    hex_digit(q[1]) < 0)
				goto bad;
			continue;
		}
		if (hex_digit(*q) < 0 || hex_digit(*q) >= base)
			break;
		buf_char(&b, *q);
	}
	if (base != 10 && b.n == 0)
		goto bad;
	if (q < p->end && *q == 'n' && !simple) {
		big = true;
		q++;
	} else if (base == 10) {
		if (q < p->end && *q == '.') {
			buf_char(&b, *q++);
			for (; q < p->end && (is_digit(*q) || (*q == '_' &&
			    is_digit(q[-1]) && q + 1 < p->end && is_digit(
			    q[1]))); q++)
				if (*q != '_')
					buf_char(&b, *q);
		}
		if (q < p->end && lower(*q) == 'e') {
			buf_char(&b, *q++);
			if (q < p->end && (*q == '+' || *q == '-'))
				buf_char(&b, *q++);
			if (q >= p->end || !is_digit(*q))
				goto bad;
			for (; q < p->end && (is_digit(*q) || (*q == '_' &&
			    is_digit(q[-1]) && q + 1 < p->end && is_digit(
			    q[1]))); q++)
				if (*q != '_')
					buf_char(&b, *q);
		}
	}
	if (q < p->end && (is_digit(*q) || (id_start((uint8_t)*q) && !(*q &
	    0x80)) || *q ==
	    '\\'))
		goto bad;
	p->p = q;
	buf_add(&b, "", 0);
	if (big) {
		p->tok.type = T_BIG;
		p->tok.v = js_big_read(p->J, b.p, b.n, base);
	} else {
		size_t i;

		p->tok.type = T_NUM;
		if (base == 10)
			d = js_strtod(b.p, NULL);
		else if (b.n > 12) {
			p->tok.v = js_num(js_big_num(js_big_read(p->J, b.p,
			    b.n, base)));
			buf_free(&b);
			return;
		} else
			for (i = 0; i < b.n; i++)
				d = d * base + hex_digit(b.p[i]);
		p->tok.v = js_num(d);
	}
	buf_free(&b);
	return;
bad:
	buf_free(&b);
	fail(p, p->tok.from, "Invalid or unexpected token");
}

static void
blanks(struct parse *p)
{
	const char *q = p->p;

	for (;;) {
		if (q >= p->end)
			break;
		if (*q == ' ' || *q == '\t' || *q == '\v' || *q == '\f')
			q++;
		else if (*q == '\n' || *q == '\r') {
			p->tok.nl = true;
			q++;
		} else if (*q == '/' && q + 1 < p->end && q[1] == '/') {
line:
			while (q < p->end && *q != '\n' && *q != '\r' && !(
			    (uint8_t)*q == 0xe2 && p->end - q > 2 &&
			    (uint8_t)q[1] == 0x80 && ((uint8_t)q[2] | 1) ==
			    0xa9))
				q++;
		} else if (*q == '/' && q + 1 < p->end && q[1] == '*') {
			const char *from = q;

			for (q += 2; q + 1 < p->end && !(*q == '*' && q[1] ==
			    '/'); q++)
				if (*q == '\n' || *q == '\r')
					p->tok.nl = true;
			if (q + 1 >= p->end)
				fail(p, (uint32_t)(from - p->text),
				    "Unterminated comment");
			q += 2;
		} else if (*q & 0x80) {
			const char *was = q;
			uint32_t c = utf8_get(&q, p->end);

			if (c == 0x2028 || c == 0x2029)
				p->tok.nl = true;
			else if (c != 0xa0 && c != 0xfeff && c != 0x1680 &&
			    !(c >= 0x2000 && c <= 0x200a) && c != 0x202f &&
			    c != 0x205f && c != 0x3000) {
				q = was;
				break;
			}
		} else if (*q == '<' && !p->module && p->end - q > 3 &&
		    memcmp(q, "<!--", 4) == 0)
			goto line;
		else if (*q == '-' && !p->module && p->end - q > 2 && memcmp(
		    q, "-->", 3) == 0 && (p->tok.nl || p->last == 0))
			goto line;
		else if (*q == '#' && q == p->text && p->end - q > 1 && q[1] ==
		    '!')
			goto line;
		else
			break;
	}
	p->p = q;
}

static void
next(struct parse *p)
{
	const char *q;
	enum tok t;
	bool escaped;
	int c, d, e;

	p->last = p->tok.to;
	p->tok.nl = p->tok.octal = p->tok.bad = false;
	p->tok.word = K_none;
	blanks(p);
	q = p->p;
	p->tok.from = (uint32_t)(q - p->text);
	if (q >= p->end) {
		p->tok.type = T_EOF;
		p->tok.to = p->tok.from;
		return;
	}
	c = *q;
	d = q + 1 < p->end ? q[1] : 0;
	e = q + 2 < p->end ? q[2] : 0;
#define ONE(x) (p->p += 1, x)
#define TWO(x) (p->p += 2, x)
#define THREE(x) (p->p += 3, x)
	switch (c) {
	case '"': case '\'':
		p->p++;
		string(p, (char)c);
		t = T_STR;
		break;
	case '`':
		p->p++;
		template(p);
		return;
	case '0': case '1': case '2': case '3': case '4': case '5':
	case '6': case '7': case '8': case '9':
		number(p);
		t = p->tok.type;
		break;
	case '{': t = ONE(T_LBRACE); break;
	case '}': t = ONE(T_RBRACE); break;
	case '(': t = ONE(T_LPAREN); break;
	case ')': t = ONE(T_RPAREN); break;
	case '[': t = ONE(T_LBRACK); break;
	case ']': t = ONE(T_RBRACK); break;
	case ';': t = ONE(T_SEMI); break;
	case ',': t = ONE(T_COMMA); break;
	case ':': t = ONE(T_COLON); break;
	case '~': t = ONE(T_TILDE); break;
	case '.':
		if (is_digit(d)) {
			number(p);
			t = p->tok.type;
		} else
			t = d == '.' && e == '.' ? THREE(T_DOTS) : ONE(T_DOT);
		break;
	case '?':
		t = d == '?' ? (e == '=' ? THREE(T_NULLISH_SET) :
		    TWO(T_NULLISH)) : d == '.' && !is_digit(e) ? TWO(T_OPT) :
		    ONE(T_QUEST);
		break;
	case '=':
		t = d == '=' ? (e == '=' ? THREE(T_SAME) : TWO(T_EQ)) :
		    d == '>' ? TWO(T_ARROW) : ONE(T_ASSIGN);
		break;
	case '!':
		t = d == '=' ? (e == '=' ? THREE(T_DIFFER) : TWO(T_NE)) :
		    ONE(T_NOT);
		break;
	case '+':
		t = d == '+' ? TWO(T_INC) : d == '=' ? TWO(T_PLUS_SET) :
		    ONE(T_PLUS);
		break;
	case '-':
		t = d == '-' ? TWO(T_DEC) : d == '=' ? TWO(T_MINUS_SET) :
		    ONE(T_MINUS);
		break;
	case '*':
		t = d == '*' ? (e == '=' ? THREE(T_POW_SET) : TWO(T_POW)) :
		    d == '=' ? TWO(T_MUL_SET) : ONE(T_MUL);
		break;
	case '/': t = d == '=' ? TWO(T_DIV_SET) : ONE(T_DIV); break;
	case '%': t = d == '=' ? TWO(T_MOD_SET) : ONE(T_MOD); break;
	case '^': t = d == '=' ? TWO(T_XOR_SET) : ONE(T_XOR); break;
	case '&':
		t = d == '&' ? (e == '=' ? THREE(T_ANDAND_SET) :
		    TWO(T_ANDAND)) : d == '=' ? TWO(T_AND_SET) : ONE(T_AND);
		break;
	case '|':
		t = d == '|' ? (e == '=' ? THREE(T_OROR_SET) : TWO(T_OROR)) :
		    d == '=' ? TWO(T_OR_SET) : ONE(T_OR);
		break;
	case '<':
		t = d == '<' ? (e == '=' ? THREE(T_SHL_SET) : TWO(T_SHL)) :
		    d == '=' ? TWO(T_LE) : ONE(T_LT);
		break;
	case '>':
		if (d == '>' && e == '>')
			t = q + 3 < p->end && q[3] == '=' ? (p->p += 4,
			    T_USHR_SET) : THREE(T_USHR);
		else
			t = d == '>' ? (e == '=' ? THREE(T_SHR_SET) :
			    TWO(T_SHR)) : d == '=' ? TWO(T_GE) : ONE(T_GT);
		break;
	case '#':
		p->p++;
		p->tok.v = name(p, &escaped);
		if (js_len(p->tok.v) == 0 || is_digit(d))
			fail(p, p->tok.from, "Invalid or unexpected token");
		p->tok.v = js_atom(p->J, js_join(p->J, js_unit(p->J, '#'),
		    p->tok.v));
		t = T_PRIVATE;
		break;
	default:
		p->tok.v = name(p, &escaped);
		if (js_len(p->tok.v) == 0)
			fail(p, p->tok.from, "Invalid or unexpected token");
		p->tok.word = (int)js_str(p->tok.v)->word;
		if (escaped && p->tok.word != K_none) {
			/* It's not the word, but still can't be a name. */
			if (p->tok.word < K_let && p->tok.word != K_await &&
			    p->tok.word != K_yield)
				p->tok.bad = true;
			p->tok.word = K_none;
		}
		t = T_WORD;
	}
	p->tok.type = t;
	p->tok.to = (uint32_t)(p->p - p->text);
}

static bool
is(const struct parse *p, int word)
{
	return p->tok.type == T_WORD && p->tok.word == word;
}

static bool
take(struct parse *p, enum tok t)
{
	if (p->tok.type != t)
		return false;
	next(p);
	return true;
}

static bool
take_word(struct parse *p, int word)
{
	if (!is(p, word))
		return false;
	next(p);
	return true;
}

static void
need(struct parse *p, enum tok t)
{
	if (p->tok.type != t)
		unexpected(p);
	next(p);
}

static void
semicolon(struct parse *p)
{
	if (p->tok.type == T_SEMI)
		next(p);
	else if (p->tok.type != T_RBRACE && p->tok.type != T_EOF &&
	    !p->tok.nl)
		unexpected(p);
}

struct saved {
	const char *p;
	struct token tok;
	uint32_t last, cover;
	struct scope *scope;
	struct fnc *fn;
	bool strict, no_in;
	size_t nrefs;
	int deep, loops, switches;
	struct label *labels;
	bool in_statics;
	struct fnc *evals;
};

static void
save(const struct parse *p, struct saved *s)
{
	*s = (struct saved){ p->p, p->tok, p->last, p->cover, p->scope, p->fn,
	    p->strict, p->no_in, p->nrefs, p->deep, p->loops, p->switches,
	    p->labels, p->in_statics, p->evals };
}

static void
restore(struct parse *p, const struct saved *s)
{
	p->p = s->p;
	p->tok = s->tok;
	p->last = s->last;
	p->cover = s->cover;
	p->scope = s->scope;
	p->fn = s->fn;
	p->strict = s->strict;
	p->no_in = s->no_in;
	p->nrefs = s->nrefs;
	p->deep = s->deep;
	p->loops = s->loops;
	p->switches = s->switches;
	p->labels = s->labels;
	p->in_statics = s->in_statics;
	p->evals = s->evals;
}

/* What comes after this token, without going there */
static struct token
peek(struct parse *p)
{
	struct saved s;
	struct token t;

	save(p, &s);
	next(p);
	t = p->tok;
	restore(p, &s);
	return t;
}

/* ---- The tree, and who's called what ---- */

static struct node *
node(struct parse *p, enum node_type type, uint32_t pos)
{
	struct node *n = arena_get(&p->t->arena, sizeof(*n));

	n->type = (uint8_t)type;
	n->pos = pos;
	return n;
}

static struct scope *
scope_new(struct parse *p, enum scope_kind kind)
{
	struct scope *s = arena_get(&p->t->arena, sizeof(*s));

	s->outer = p->scope;
	s->fn = p->fn;
	s->kind = kind;
	s->last = &s->vars;
	s->fns_last = &s->fns;
	return s;
}

static struct scope *
scope_push(struct parse *p, enum scope_kind kind)
{
	return p->scope = scope_new(p, kind);
}

static void
scope_pop(struct parse *p)
{
	p->scope = p->scope->outer;
}

static unsigned
var_hash(jsv name)
{
	return (unsigned)(name >> 4 ^ name >> 13) * 2654435769u >> 7;
}

struct var *
js_var_find(struct scope *s, jsv name)
{
	struct var *v;

	if (s->hash != NULL) {
		for (v = s->hash[var_hash(name) & (unsigned)(s->hash_size -
		    1)]; v != NULL; v = v->same)
			if (v->name == name)
				return v;
		return NULL;
	}
	for (v = s->vars; v != NULL; v = v->next)
		if (v->name == name)
			return v;
	return NULL;
}

static struct var *
var_add(struct parse *p, struct scope *s, jsv name, enum var_kind kind,
    uint32_t pos)
{
	/* Those of a function around this one stay when this one's gone. */
	struct arena *a = s->fn == p->fn ? &p->t->arena : &p->t->stays;
	struct var *v = arena_get(a, sizeof(*v)), *w;
	unsigned h;

	v->name = name;
	v->kind = (uint8_t)kind;
	v->scope = s;
	v->pos = pos;
	v->slot = -1;
	*s->last = v;
	s->last = &v->next;
	s->nvars++;
	if (s->nvars > 8 && s->nvars > s->hash_size) {
		s->hash_size = s->hash_size > 0 ? s->hash_size * 4 : 32;
		s->hash = arena_get(a, sizeof(*s->hash) * (size_t)
		    s->hash_size);
		for (w = s->vars; w != NULL; w = w->next) {
			h = var_hash(w->name) & (unsigned)(s->hash_size - 1);
			w->same = s->hash[h];
			s->hash[h] = w;
		}
	} else if (s->hash != NULL) {
		h = var_hash(name) & (unsigned)(s->hash_size - 1);
		v->same = s->hash[h];
		s->hash[h] = v;
	}
	return v;
}

static struct var *
hidden(struct parse *p, struct scope *s)
{
	return var_add(p, s, JS_HOLE, V_HIDDEN, 0);
}

_Noreturn static void
twice(struct parse *p, jsv name, uint32_t at)
{
	fail(p, at, "Identifier '%.60s' has already been declared", js_utf8(
	    p->J, name, NULL));
}

static struct var *
declare(struct parse *p, jsv name, enum var_kind kind, uint32_t at)
{
	struct scope *s = p->scope, *f = p->fn->scope;
	struct var *v;

	if (kind == V_VAR) {
		/* Through all blocks up to the function */
		for (; ; s = s->outer) {
			v = js_var_find(s, name);
			if (v != NULL && (v->kind == V_LET || v->kind ==
			    V_CONST || v->kind == V_CLASS || v->kind ==
			    V_IMPORT || (v->kind == V_FN && s != f)))
				twice(p, name, at);
			if (s == f)
				break;
		}
		if (v != NULL) {
			v->soft = false;
			return v;
		}
		return var_add(p, f, name, V_VAR, 0);
	}
	v = js_var_find(s, name);
	if (kind == V_FN && s == f) {
		if (v == NULL)
			return var_add(p, s, name, V_FN, 0);
		if (v->kind != V_VAR && v->kind != V_FN && v->kind != V_PARAM)
			twice(p, name, at);
		if (v->kind != V_PARAM)
			v->kind = V_FN;
		return v;
	}
	if (v != NULL && v->soft) {
		v->soft = false;
		v->kind = (uint8_t)kind;
		v->pos = at;
		return v;
	}
	if (v != NULL && !(kind == V_FN && v->kind == V_FN && !p->strict))
		twice(p, name, at);
	/* catch (e) { let e } */
	if (v == NULL && s->outer != NULL && s->outer->kind == SC_CATCH &&
	    s->fn == s->outer->fn && js_var_find(s->outer, name) != NULL)
		twice(p, name, at);
	if (v != NULL)
		return v;
	return var_add(p, s, name, kind, at);
}

static struct node *
ref(struct parse *p, jsv name, uint32_t pos)
{
	struct node *n = node(p, N_ID, pos);

	n->v = name;
	n->a = (struct node *)(void *)p->scope;	/* until it's resolved */
	if (p->nrefs == p->refs_room) {
		p->refs_room = p->refs_room > 0 ? p->refs_room * 2 : 1024;
		p->refs = xrealloc(p->refs, p->refs_room * sizeof(*p->refs));
	}
	p->refs[p->nrefs++] = n;
	return n;
}

/* this, new.target and so on: arrow functions use those from outside. */
static struct node *
implicit(struct parse *p, int which, uint32_t pos)
{
	static const enum node_type types[] = { N_THIS, N_TARGET, N_ID,
	    N_CALLEE };
	struct fnc *f = p->fn;
	struct node *n;

	while (f->arrow && f->outer != NULL) {
		f->uses |= 1 << which;
		f = f->outer;
	}
	if (f == p->fn && which != IMP_ARGS && f->imp[which] == NULL && !(
	    which == IMP_THIS && f->derived))
		return node(p, types[which], pos);
	if (f->imp[which] == NULL)
		f->imp[which] = hidden(p, f->scope);
	if (f != p->fn)
		f->imp[which]->captured = true;
	n = node(p, N_ID, pos);
	n->v = which == IMP_THIS ? p->J->words[K_this] : JS_HOLE;
	n->var = f->imp[which];
	return n;
}

/* What an eval() inside of f can see */
static void
eval_sees(struct parse *p, struct fnc *f)
{
	struct scope *s, *in;
	struct fnc *g = f->outer;
	struct var *v;
	int room = 0;

	for (s = f->scope->outer; s != NULL; s = s->outer)
		room += s->nvars;
	f->seen = arena_get(&p->t->arena, sizeof(*f->seen) * (size_t)(room +
	    1));
	while (g->arrow && g->outer != NULL)
		g = g->outer;
	f->seen[f->nseen++] = g->imp[IMP_THIS];
	for (s = f->scope->outer; s != NULL; s = s->outer) {
		if (s->fn->script && s == s->fn->scope)
			break;			/* found by name */
		for (v = s->vars; v != NULL; v = v->next) {
			if (v->name == JS_HOLE || js_var_find(s, v->name) !=
			    v)
				continue;
			for (in = f->scope->outer; in != s && js_var_find(in,
			    v->name) == NULL; in = in->outer)
				;
			if (in != s)
				continue;	/* another one is nearer */
			v->captured = v->checked = true;
			f->seen[f->nseen++] = v;
		}
	}
}

/* A function that stands for all that's around some text: code has the names
 * of what's used there, and what they are. */
static void
surround(struct parse *p, const struct js_code *code)
{
	struct fnc *all = arena_get(&p->t->arena, sizeof(*all)), *f;
	int i;

	p->scope = NULL;
	p->fn = all;
	all->script = all->simple = all->direct = true;
	all->name = JS_UNDEF;
	all->scope = scope_push(p, SC_FN);
	f = p->fn = arena_get(&p->t->arena, sizeof(*f));
	f->outer = all;
	f->simple = f->direct = true;
	f->name = JS_UNDEF;
	f->scope = scope_push(p, SC_FN);
	f->nseen = code->nconsts / 2;
	f->seen = arena_get(&p->t->arena, sizeof(struct var *) *
	    (size_t)(f->nseen + 1));
	for (i = 0; i < f->nseen; i++) {
		int what = (int)js_double(code->consts[i * 2 + 1]);
		struct var *v = var_add(p, p->scope, code->consts[i * 2],
		    (enum var_kind)(what & 255), 0);

		v->slot = i;
		v->captured = true;
		f->seen[i] = v;
		if (what & SEEN_DERIVED)
			f->derived = true;
		if (what >= SEEN_IMP)
			f->imp[what / SEEN_IMP - 1] = v;
	}
}

static void
eval_around(struct parse *p, const struct js_code *code)
{
	struct fnc *f = p->fn;

	surround(p, code);
	f->outer = p->fn;
	p->fn = f;
	f->script = false;
	f->arrow = f->direct = true;
	p->strict = f->strict = code->strict;
}

/* In old scripts, a var in the text is one of the function around it. One that
 * isn't there yet has to be a global one. */
static void
eval_vars(struct parse *p)
{
	struct fnc *f = p->fn, *all = f->outer->outer;
	struct var *v, *next, *w;
	struct node *n;

	if (f->strict)
		return;
	v = f->scope->vars;
	f->scope->vars = NULL;
	f->scope->last = &f->scope->vars;
	f->scope->hash = NULL;
	f->scope->hash_size = f->scope->nvars = 0;
	for (; v != NULL; v = next) {
		next = v->next;
		v->next = NULL;
		if (v->kind != V_VAR && v->kind != V_FN) {
			*f->scope->last = v;
			f->scope->last = &v->next;
			continue;
		}
		w = js_var_find(f->outer->scope, v->name);
		if (w == NULL)
			w = var_add(p, all->scope, v->name, (enum var_kind)
			    v->kind, 0);
		w->fn = v->fn;
		for (n = f->scope->fns; n != NULL; n = n->next)
			if (n->var == v)
				n->var = w;
	}
}

static void
resolve(struct parse *p)
{
	size_t i;

	for (i = 0; i < p->nrefs; i++) {
		struct node *n = p->refs[i];
		struct scope *s = (struct scope *)(void *)n->a, *from = s;
		struct var *v = NULL;

		n->a = NULL;
		n->var = NULL;
		for (; s != NULL; s = s->outer) {
			if (s->kind == SC_WITH) {
				/* Asked at every step on the way */
				n->a = (struct node *)(void *)from;
				if (s->with != NULL && s->fn != from->fn)
					s->with->captured = true;
			}
			if ((v = js_var_find(s, n->v)) != NULL)
				break;
			if (n->v == p->J->names[N_arguments] && s->kind == SC_FN &&
			    !s->fn->arrow && !s->fn->script && !s->fn->module &&
			    !s->fn->direct) {
				if (s->fn->imp[IMP_ARGS] == NULL) {
					v = var_add(p, s, n->v, V_VAR, 0);
					s->fn->imp[IMP_ARGS] = v;
				}
				v = s->fn->imp[IMP_ARGS];
				break;
			}
		}
		if (v == NULL && js_len(n->v) > 0 && js_unit_at(js_str(n->v),
		    0) == '#')
			fail(p, n->pos, "Private field '%.60s' must be "
			    "declared in an enclosing class", js_utf8(p->J,
			    n->v, NULL));
		n->var = v;
		if (v == NULL)
			continue;
		if (v->scope->fn != from->fn)
			v->captured = true;
		if (!(n->flags & F_INIT) && (v->scope->fn != from->fn ||
		    n->pos < v->pos || v->scope->kind == SC_SWITCH))
			v->checked = true;
	}
	for (; p->evals != NULL; p->evals = p->evals->next_eval)
		eval_sees(p, p->evals);
}

/* ---- Names ---- */

static bool
is_name(const struct parse *p)
{
	int w = p->tok.word;

	if (p->tok.type != T_WORD || p->tok.bad)
		return false;
	if (w == K_none || w >= K_async)
		return true;
	if (w == K_await)
		return !p->module && !p->fn->async && !p->in_statics;
	if (w == K_yield)
		return !p->strict && !p->fn->generator;
	return w >= K_let && !p->strict;
}

static jsv
binding(struct parse *p)
{
	jsv v = p->tok.v;

	if (!is_name(p))
		unexpected(p);
	if (p->strict && (p->tok.word == K_eval || p->tok.word == K_arguments))
		fail(p, p->tok.from, "Unexpected eval or arguments in strict "
		    "mode");
	next(p);
	return v;
}

/* ---- Patterns ---- */

/* An expression turns out to be what's assigned to. */
static void
to_pattern(struct parse *p, struct node *n, bool top)
{
	struct node *k;

	switch ((enum node_type)n->type) {
	case N_ID:
		if (p->strict && js_is_str(n->v) && (js_str(n->v)->word ==
		    K_eval || js_str(n->v)->word == K_arguments))
			fail(p, n->pos, "Unexpected eval or arguments in "
			    "strict mode");
		if (n->v == p->J->words[K_this])
			break;
		return;
	case N_DOT: case N_INDEX: case N_PRIVATE: case N_SUPER_DOT:
	case N_SUPER_INDEX:
		return;
	case N_ARRAY:
		if (n->flags & F_PAREN)
			break;
		for (k = n->a; k != NULL; k = k->next) {
			if (k->type == N_HOLE)
				continue;
			if (k->type == N_SPREAD) {
				if (k->next != NULL || k->a->type == N_ASSIGN)
					fail(p, k->pos, "Rest element must be "
					    "last element");
				to_pattern(p, k->a, false);
			} else
				to_pattern(p, k, false);
		}
		return;
	case N_OBJECT:
		if (n->flags & F_PAREN)
			break;
		for (k = n->a; k != NULL; k = k->next) {
			if (k->type == N_SPREAD) {
				if (k->next != NULL || k->a->type == N_ARRAY ||
				    k->a->type == N_OBJECT)
					fail(p, k->pos, "Rest element must be "
					    "last element");
				to_pattern(p, k->a, false);
			} else if (k->flags & (F_GET | F_SET | F_METHOD))
				fail(p, k->pos, "Invalid destructuring "
				    "assignment target");
			else
				to_pattern(p, k->b, false);
		}
		return;
	case N_ASSIGN:
		if (top || n->op != 0 || (n->flags & F_PAREN))
			break;
		return;			/* its left side is one already */
	case N_CALL:
		if (top && !p->strict)
			return;		/* fails when it's run */
		break;
	default:
		break;
	}
	fail(p, n->pos, top ? "Invalid left-hand side in assignment" :
	    "Invalid destructuring assignment target");
}

/* The name of a property: into v, or an expression in a if it's computed */
static void
prop_name(struct parse *p, struct node *n)
{
	switch (p->tok.type) {
	case T_WORD: case T_STR: case T_NUM:
		n->v = js_key(p->J, p->tok.v);
		next(p);
		break;
	case T_BIG:
		n->v = js_key(p->J, js_big_text(p->J, p->tok.v, 10));
		next(p);
		break;
	case T_LBRACK: {
		bool no_in = p->no_in;

		next(p);
		p->no_in = false;
		n->a = assignment(p);
		p->no_in = no_in;
		n->flags |= F_COMPUTED;
		need(p, T_RBRACK);
		break;
	}
	default:
		unexpected(p);
	}
}

static struct node *
with_default(struct parse *p, struct node *to)
{
	struct node *n;
	bool no_in = p->no_in;

	if (p->tok.type != T_ASSIGN)
		return to;
	n = node(p, N_ASSIGN, to->pos);
	next(p);
	p->no_in = false;
	n->a = to;
	n->b = assignment(p);
	p->no_in = no_in;
	return n;
}

/* What's declared: a name, [a, b] or { a, b }. A kind of -1 is a parameter. */
static struct node *
pattern(struct parse *p, int kind)
{
	uint32_t pos = p->tok.from;
	struct node *n, *k, **last;

	if (++p->deep > 400)
		fail(p, pos, "Too deep");
	if (p->tok.type == T_LBRACK) {
		next(p);
		n = node(p, N_ARRAY, pos);
		last = &n->a;
		while (p->tok.type != T_RBRACK) {
			uint32_t at = p->tok.from;

			if (take(p, T_COMMA)) {
				k = node(p, N_HOLE, at);
				*last = k;
				last = &k->next;
				continue;
			}
			if (take(p, T_DOTS)) {
				k = node(p, N_SPREAD, at);
				k->a = pattern(p, kind);
				*last = k;
				if (p->tok.type != T_RBRACK)
					fail(p, p->tok.from, "Rest element "
					    "must be last element");
				break;
			}
			k = with_default(p, pattern(p, kind));
			*last = k;
			last = &k->next;
			if (p->tok.type != T_RBRACK)
				need(p, T_COMMA);
		}
		need(p, T_RBRACK);
	} else if (p->tok.type == T_LBRACE) {
		next(p);
		n = node(p, N_OBJECT, pos);
		last = &n->a;
		while (p->tok.type != T_RBRACE) {
			uint32_t at = p->tok.from;

			if (take(p, T_DOTS)) {
				k = node(p, N_SPREAD, at);
				if (!is_name(p))
					unexpected(p);
				k->a = pattern(p, kind);
				*last = k;
				if (p->tok.type != T_RBRACE)
					fail(p, p->tok.from, "Rest element "
					    "must be last element");
				break;
			}
			k = node(p, N_PROP, at);
			if (p->tok.type == T_WORD) {
				struct token t = peek(p);

				if (t.type != T_COLON) {
					k->v = p->tok.v;
					k->b = pattern(p, kind);
				} else
					prop_name(p, k);
			} else
				prop_name(p, k);
			if (k->b == NULL) {
				need(p, T_COLON);
				k->b = pattern(p, kind);
			}
			k->b = with_default(p, k->b);
			*last = k;
			last = &k->next;
			if (p->tok.type != T_RBRACE)
				need(p, T_COMMA);
		}
		need(p, T_RBRACE);
	} else {
		bool let = is(p, K_let);
		jsv v = binding(p);
		struct var *old;

		if (let && kind >= V_LET)
			fail(p, pos, "let is disallowed as a lexically bound "
			    "name");
		if (kind == V_PARAM) {
			old = js_var_find(p->scope, v);
			if (old != NULL && old->kind == V_PARAM)
				old->param_dup = true;
			else
				var_add(p, p->scope, v, V_PARAM, 0);
		} else
			declare(p, v, (enum var_kind)kind, kind >= V_LET &&
			    kind != V_CATCH ? UINT32_MAX : 0);
		n = ref(p, v, pos);
		n->flags |= F_INIT;
	}
	p->deep--;
	return n;
}

/* The names in it have their values from here on. */
static void
now_known(struct parse *p, struct node *n)
{
	struct node *k;

	switch ((enum node_type)n->type) {
	case N_ID: {
		struct var *v = js_var_find(p->scope, n->v);

		if (v != NULL && v->pos == UINT32_MAX)
			v->pos = p->last;
		break;
	}
	case N_ARRAY: case N_OBJECT:
		for (k = n->a; k != NULL; k = k->next)
			if (k->type != N_HOLE)
				now_known(p, k);
		break;
	case N_SPREAD: case N_ASSIGN:
		now_known(p, n->a);
		break;
	case N_PROP:
		now_known(p, n->b);
		break;
	default:
		break;
	}
}

/* ---- Functions ---- */

static struct fnc *
fn_new(struct parse *p, uint32_t from)
{
	struct fnc *f = arena_get(&p->t->arena, sizeof(*f));

	f->outer = p->fn;
	f->from = from;
	f->name = JS_UNDEF;
	f->strict = p->strict;
	f->scope = arena_get(&p->t->arena, sizeof(*f->scope));
	f->scope->outer = p->scope;
	f->scope->fn = f;
	f->scope->kind = SC_FN;
	f->scope->last = &f->scope->vars;
	f->scope->fns_last = &f->scope->fns;
	return f;
}

struct around {
	struct scope *scope;
	struct fnc *fn;
	bool strict, no_in, in_statics;
	struct label *labels;
	int loops, switches;
	struct arena_mark mark;
	size_t nrefs;
	bool soon;
};

static struct around
enter(struct parse *p, struct fnc *f)
{
	struct around a = { p->scope, p->fn, p->strict, p->no_in,
	    p->in_statics, p->labels, p->loops, p->switches, arena_here(
	    &p->t->arena), p->nrefs, f->from == p->soon };

	p->fn = f;
	p->scope = f->scope;
	p->no_in = false;
	if (!f->arrow)
		p->in_statics = false;
	p->labels = NULL;
	p->loops = p->switches = 0;
	return a;
}

static void
leave(struct parse *p, struct around a)
{
	p->scope = a.scope;
	p->fn = a.fn;
	p->strict = a.strict;
	p->no_in = a.no_in;
	p->in_statics = a.in_statics;
	p->labels = a.labels;
	p->loops = a.loops;
	p->switches = a.switches;
}

/* Was this name not in the list yet? */
static bool
free_add(struct parse *p, jsv name)
{
	struct name *t;
	uint32_t i;

	if (p->nfree * 2 >= p->names_size) {
		p->names_size = p->names_size > 0 ? p->names_size * 4 : 256;
		free(p->names);
		p->names = xcalloc(p->names_size, sizeof(*p->names));
		p->when = 1;
		for (i = 0; i < p->nfree; i++) {
			unsigned h = var_hash(p->free[i]);

			while ((t = &p->names[h & (p->names_size - 1)])->when
			    != 0)
				h++;
			*t = (struct name){ p->free[i], p->when };
		}
	}
	for (i = var_hash(name); (t = &p->names[i & (p->names_size - 1)])->
	    when == p->when; i++)
		if (t->name == name)
			return false;
	*t = (struct name){ name, p->when };
	if (p->nfree == p->free_room) {
		p->free_room = p->free_room > 0 ? p->free_room * 2 : 256;
		p->free = xrealloc(p->free, p->free_room * sizeof(*p->free));
	}
	p->free[p->nfree++] = name;
	return true;
}

/* Is it something of this function, or of one in it? */
static bool
found_in(struct parse *p, const struct node *n, const struct fnc *f)
{
	struct scope *s = (struct scope *)(void *)n->a;

	for (; ; s = s->outer) {
		if (js_var_find(s, n->v) != NULL)
			return true;
		if (n->v == p->J->names[N_arguments] && s->kind == SC_FN &&
		    !s->fn->arrow)
			return true;
		if (s == f->scope)
			return false;
	}
}

/* Most functions of a page never run. So now that it's known to be right, its
 * tree goes, and only what it uses of what's around it is kept. When it runs
 * it's read again: js_parse_later(). Short ones aren't worth that. */
#define SHORT 100

static void
put_off(struct parse *p, struct fnc *f, const struct around *a)
{
	struct scope *s = f->scope;
	size_t i;

	if (f->hard || p->eager || p->withs > 0 || a->soon || a->no_in ||
	    a->in_statics || f == p->t->fn || f->to - f->open < SHORT)
		return;
	p->nfree = 0;
	if (++p->when == 0) {
		free(p->names);
		p->names = NULL;
		p->names_size = 0;
	}
	for (i = a->nrefs; i < p->nrefs; i++) {
		struct node *n = p->refs[i];

		if (found_in(p, n, f))
			continue;
		if (js_len(n->v) > 0 && js_unit_at(js_str(n->v), 0) == '#')
			return;
		free_add(p, n->v);
	}
	arena_back(&p->t->arena, a->mark);
	p->nrefs = a->nrefs;
	f->params = f->body = f->value = NULL;
	memset(f->imp, 0, sizeof(f->imp));
	s->vars = NULL;
	s->last = &s->vars;
	s->fns = NULL;
	s->fns_last = &s->fns;
	s->hash = NULL;
	s->hash_size = s->nvars = 0;
	p->scope = s;
	f->later = true;
	f->nfree = (int)p->nfree;
	f->free = arena_get(&p->t->arena, sizeof(*f->free) * (p->nfree + 1));
	for (i = 0; i < p->nfree; i++)
		f->free[i] = ref(p, p->free[i], f->from);
}

/* eval("...") can see all that's there: it gets a function that has it. */
static void
eval_here(struct parse *p, struct node *n)
{
	struct fnc *f = fn_new(p, n->pos), *g;
	struct around a;

	for (g = p->fn; g != NULL; g = g->outer)
		g->hard = true;

	f->to = f->from;
	f->arrow = f->simple = true;
	a = enter(p, f);
	implicit(p, IMP_THIS, n->pos);
	ref(p, p->J->names[N_arguments], n->pos);
	leave(p, a);
	f->next_eval = p->evals;
	p->evals = f;
	n->fn = f;
}

/* After the (, up to and with the ) */
static void
params(struct parse *p, struct fnc *f)
{
	struct node **last = &f->params, *n;
	bool counts = true;

	f->simple = true;
	while (p->tok.type != T_RPAREN) {
		uint32_t at = p->tok.from;

		if (take(p, T_DOTS)) {
			n = node(p, N_SPREAD, at);
			n->a = pattern(p, V_PARAM);
			f->simple = false;
			*last = n;
			if (p->tok.type != T_RPAREN)
				fail(p, p->tok.from, "Rest parameter must be "
				    "last formal parameter");
			break;
		}
		n = with_default(p, pattern(p, V_PARAM));
		if (n->type != N_ID)
			f->simple = false;
		if (n->type == N_ASSIGN)
			counts = false;
		if (counts)
			f->length++;
		f->nparams++;
		*last = n;
		last = &n->next;
		if (p->tok.type != T_RPAREN)
			need(p, T_COMMA);
	}
	next(p);
	if (f->nparams > 60000)
		fail(p, f->from, "Too many parameters");
}

/* After the {, up to and with the } or the end */
static void
statements(struct parse *p, struct node **last, enum tok end)
{
	bool start = true;

	while (p->tok.type != end) {
		if (start && p->tok.type == T_STR) {
			uint32_t from = p->tok.from, to = p->tok.to;
			struct node *n = statement(p, true);

			if (n->type == N_EXPR && n->a->type == N_CONST &&
			    n->a->pos == from && !(n->a->flags & F_PAREN) &&
			    to - from == 12 && memcmp(p->text + from + 1,
			    "use strict", 10) == 0 && p->last <= to + 1) {
				if (!p->fn->simple && !p->fn->script)
					fail(p, from, "Illegal 'use strict' "
					    "directive in function with "
					    "non-simple parameter list");
				p->strict = p->fn->strict = true;
			}
			if (n->a == NULL || n->a->type != N_CONST)
				start = false;
			*last = n;
			last = &n->next;
			continue;
		}
		start = false;
		*last = statement(p, true);
		last = &(*last)->next;
	}
}

static void
body(struct parse *p, struct fnc *f)
{
	struct var *v;

	need(p, T_LBRACE);
	statements(p, &f->body, T_RBRACE);
	f->to = p->tok.to;
	if (f->strict || f->arrow || !f->simple || f->method)
		for (v = f->scope->vars; v != NULL; v = v->next)
			if (v->param_dup)
				fail(p, f->from, "Duplicate parameter name "
				    "not allowed in this context");
}

/* The token after the body belongs to what's outside again. */
static void
finish(struct parse *p, struct fnc *f, struct around a)
{
	(void)f;
	leave(p, a);
	next(p);
}

/* From the word function on */
static struct node *
function(struct parse *p, uint32_t from, bool async, bool expr)
{
	struct fnc *f;
	struct node *n;
	struct around a;
	jsv name = JS_UNDEF;
	uint32_t at;
	bool star;

	next(p);
	star = take(p, T_MUL);
	at = p->tok.from;
	if (++p->deep > 400)
		fail(p, at, "Too deep");
	if (p->tok.type == T_WORD) {
		if (expr) {
			/* Its own await and yield count for its name. */
			if ((async && is(p, K_await)) || (star && is(p,
			    K_yield)))
				unexpected(p);
			if (is(p, K_await) && !p->module) {
				name = p->tok.v;
				next(p);
			} else
				name = binding(p);
		} else
			name = binding(p);
	} else if (!expr)
		unexpected(p);
	n = node(p, expr ? N_FN : N_FN_DECL, from);
	n->v = name;
	f = n->fn = fn_new(p, from);
	f->name = name;
	f->async = async;
	f->generator = star;
	f->is_expr = expr;
	f->own_name = expr && name != JS_UNDEF;
	a = enter(p, f);
	f->open = p->tok.from;
	need(p, T_LPAREN);
	params(p, f);
	body(p, f);
	if (f->own_name && js_var_find(f->scope, name) == NULL)
		var_add(p, f->scope, name, V_SELF, 0);
	put_off(p, f, &a);
	finish(p, f, a);
	p->deep--;
	return n;
}

/* A method, getter or setter: from its ( on */
static struct fnc *
method(struct parse *p, uint32_t from, int flags, bool async, bool star,
    bool ctor, bool derived)
{
	struct fnc *f = fn_new(p, from);
	struct around a;

	f->method = true;
	f->async = async;
	f->generator = star;
	f->getter = (flags & F_GET) != 0;
	f->setter = (flags & F_SET) != 0;
	f->is_ctor = ctor;
	f->derived = derived;
	f->hard = ctor;
	if (++p->deep > 400)
		fail(p, from, "Too deep");
	a = enter(p, f);
	f->open = p->tok.from;
	need(p, T_LPAREN);
	params(p, f);
	if ((f->getter && f->params != NULL) || (f->setter && (f->nparams !=
	    1 || f->params->next != NULL)))
		fail(p, from, f->getter ? "Getter must not have any formal "
		    "parameters" : "Setter must have exactly one formal "
		    "parameter");
	body(p, f);
	put_off(p, f, &a);
	finish(p, f, a);
	p->deep--;
	return f;
}

static struct node *
arrow_body(struct parse *p, struct fnc *f, struct around a)
{
	struct node *n;

	f->is_expr = true;
	if (p->tok.nl)
		unexpected(p);
	next(p);			/* => */
	if (p->tok.type == T_LBRACE) {
		body(p, f);
		put_off(p, f, &a);
		finish(p, f, a);
	} else {
		p->no_in = a.no_in;
		f->value = assignment(p);
		f->to = p->last;
		put_off(p, f, &a);
		leave(p, a);
	}
	n = node(p, N_FN, f->from);
	n->v = JS_UNDEF;
	n->fn = f;
	return n;
}

static bool
memo_has(struct parse *p, uint32_t at)
{
	uint32_t i;

	if (p->memo_size == 0)
		return false;
	for (i = at * 2654435769u & (p->memo_size - 1); p->memo[i] != 0;
	    i = (i + 1) & (p->memo_size - 1))
		if (p->memo[i] == at + 1)
			return true;
	return false;
}

static void
memo_add(struct parse *p, uint32_t at)
{
	uint32_t i;

	if (p->nmemo * 2 >= p->memo_size) {
		uint32_t *old = p->memo, was = p->memo_size;

		p->memo_size = was > 0 ? was * 2 : 1024;
		p->memo = xcalloc(p->memo_size, sizeof(*old));
		p->nmemo = 0;
		for (i = 0; i < was; i++)
			if (old[i] != 0)
				memo_add(p, old[i] - 1);
		free(old);
	}
	for (i = at * 2654435769u & (p->memo_size - 1); p->memo[i] != 0;
	    i = (i + 1) & (p->memo_size - 1))
		;
	p->memo[i] = at + 1;
	p->nmemo++;
}

/* At a (: is it the start of an arrow function? Then it's all of it. */
static struct node *
arrow(struct parse *p, uint32_t from, bool async)
{
	struct saved s;
	struct token t;
	struct fnc *f;
	struct around a;
	struct arena_mark mark;
	jmp_buf here, *was = p->fail;
	uint32_t at = p->tok.from;

	if (memo_has(p, at))
		return NULL;
	t = peek(p);
	if (t.type != T_RPAREN && t.type != T_DOTS && t.type != T_LBRACE &&
	    t.type != T_LBRACK && t.type != T_WORD)
		return NULL;
	if (++p->deep > 400)
		fail(p, at, "Too deep");
	save(p, &s);
	mark = arena_here(&p->t->arena);
	f = fn_new(p, from);
	f->arrow = true;
	f->async = async;
	f->open = at;
	p->fail = &here;
	if (_setjmp(here) != 0) {
		p->fail = was;
		arena_back(&p->t->arena, mark);
		restore(p, &s);
		p->deep--;
		memo_add(p, at);
		return NULL;
	}
	a = enter(p, f);
	next(p);
	params(p, f);
	if (p->tok.type != T_ARROW || p->tok.nl)
		fail(p, at, "It isn't one");
	p->fail = was;
	{
		struct node *n = arrow_body(p, f, a);

		p->deep--;
		return n;
	}
}

/* x => ..., after the name */
static struct node *
arrow_short(struct parse *p, uint32_t from, uint32_t pos, jsv name, bool async)
{
	struct fnc *f = fn_new(p, from);
	struct around a;
	struct node *n;

	if (++p->deep > 400)
		fail(p, pos, "Too deep");
	f->arrow = f->simple = true;
	f->async = async;
	f->length = f->nparams = 1;
	f->open = pos;
	a = enter(p, f);
	if (p->strict && (js_str(name)->word == K_eval || js_str(name)->word ==
	    K_arguments))
		fail(p, pos, "Unexpected eval or arguments in strict mode");
	var_add(p, p->scope, name, V_PARAM, 0);
	f->params = ref(p, name, pos);
	f->params->flags |= F_INIT;
	n = arrow_body(p, f, a);
	p->deep--;
	return n;
}

/* ---- Classes ---- */

static void
default_ctor(struct parse *p, struct cls *c)
{
	struct fnc *f = fn_new(p, c->from);
	struct around a;
	struct node *n, *k, *args;

	f->to = c->from;
	f->method = f->is_ctor = f->simple = f->strict = true;
	f->derived = c->super != NULL;
	c->ctor = f;
	if (!f->derived)
		return;
	a = enter(p, f);
	k = node(p, N_SPREAD, c->from);
	args = node(p, N_ID, c->from);
	args->v = JS_HOLE;
	args->var = f->imp[IMP_ARGS] = hidden(p, f->scope);
	k->a = args;
	n = node(p, N_SUPER_CALL, c->from);
	n->a = k;
	n->b = implicit(p, IMP_CALLEE, c->from);
	n->c = implicit(p, IMP_THIS, c->from);
	n->d = implicit(p, IMP_TARGET, c->from);
	k = node(p, N_EXPR, c->from);
	k->a = n;
	f->body = k;
	leave(p, a);
}

static struct fnc *
member_fn(struct parse *p, uint32_t at)
{
	struct fnc *f = fn_new(p, at);

	f->to = at;
	f->method = f->simple = f->fields = true;
	return f;
}

static void
private_declare(struct parse *p, struct scope *s, jsv name, int flags,
    uint32_t at)
{
	struct var *v = js_var_find(s, name);
	int kind = flags & (F_GET | F_SET), is_static = flags & F_STATIC;

	if (js_str(name)->c.len == 12 && js_same_text(p->J, name, js_text(p->J,
	    "#constructor")))
		fail(p, at, "Classes may not have a private field named "
		    "'#constructor'");
	if (v != NULL) {
		/* Only a getter and a setter can share a name. */
		if (kind == 0 || (v->slot & kind) != 0 || (v->slot & (F_GET |
		    F_SET)) == 0 || (v->slot & F_STATIC) != is_static)
			twice(p, name, at);
		v->slot |= kind;
		return;
	}
	v = var_add(p, s, name, V_HIDDEN, 0);
	v->slot = kind | is_static;
}

static struct node *
class(struct parse *p, bool expr)
{
	uint32_t from = p->tok.from;
	struct cls *c = arena_get(&p->t->arena, sizeof(*c));
	struct node *n = node(p, expr ? N_CLASS : N_CLASS_DECL, from), *k,
	    **last = &c->members, **fields, **statics, *made = NULL,
	    **made_last = &made;
	bool strict = p->strict;
	struct scope *s;
	struct var *v;

	next(p);
	p->strict = true;
	if (++p->deep > 400)
		fail(p, from, "Too deep");
	c->name = n->v = JS_UNDEF;
	c->from = from;
	n->cls = c;
	if (p->tok.type == T_WORD && !is(p, K_extends))
		c->name = n->v = binding(p);
	else if (!expr)
		unexpected(p);
	s = c->scope = scope_push(p, SC_CLASS);
	if (c->name != JS_UNDEF)
		c->self = var_add(p, s, c->name, V_NAME, UINT32_MAX);
	if (take_word(p, K_extends)) {
		/* Not all expressions: those without operators */
		c->super = left_side(p);
	}
	c->fields = member_fn(p, from);
	c->statics = member_fn(p, from);
	fields = &c->fields->body;
	statics = &c->statics->body;
	need(p, T_LBRACE);
	while (p->tok.type != T_RBRACE) {
		uint32_t at = p->tok.from;
		bool async = false, star = false, private = false;
		struct token t;
		int flags = 0;
		struct around a;

		if (take(p, T_SEMI))
			continue;
		k = node(p, N_MEMBER, at);
		if (is(p, K_static)) {
			t = peek(p);
			if (t.type != T_LPAREN && t.type != T_ASSIGN &&
			    t.type != T_SEMI && t.type != T_RBRACE) {
				next(p);
				flags |= F_STATIC;
				if (p->tok.type == T_LBRACE) {
					struct node *b = node(p, N_BLOCK, at);

					next(p);
					a = enter(p, c->statics);
					p->in_statics = true;
					b->scope = scope_push(p, SC_BLOCK);
					/* var stays in here, too */
					p->fn->scope = b->scope;
					statements(p, &b->a, T_RBRACE);
					p->fn->scope = c->statics->scope =
					    b->scope->outer;
					leave(p, a);
					next(p);
					*statics = b;
					statics = &b->next;
					continue;
				}
			}
		}
		if (is(p, K_async)) {
			t = peek(p);
			if (!t.nl && t.type != T_LPAREN && t.type != T_ASSIGN &&
			    t.type != T_SEMI && t.type != T_RBRACE) {
				next(p);
				async = true;
			}
		}
		if (take(p, T_MUL))
			star = true;
		if (!async && !star && (is(p, K_get) || is(p, K_set))) {
			t = peek(p);
			if (t.type != T_LPAREN && t.type != T_ASSIGN &&
			    t.type != T_SEMI && t.type != T_RBRACE && !(t.nl &&
			    t.type == T_MUL)) {
				flags |= is(p, K_get) ? F_GET : F_SET;
				next(p);
			}
		}
		if (p->tok.type == T_PRIVATE) {
			private = true;
			k->v = p->tok.v;
			flags |= F_PRIVATE;
			next(p);
		} else {
			prop_name(p, k);
			flags |= k->flags;
		}
		k->flags = (uint16_t)flags;
		if (p->tok.type == T_LPAREN) {
			bool ctor = !(flags & (F_STATIC | F_COMPUTED |
			    F_PRIVATE)) && k->v == p->J->names[N_constructor];
			struct fnc *f;

			if (ctor && (flags & (F_GET | F_SET) || async || star))
				fail(p, at, "Class constructor may not be "
				    "%s", flags != 0 ? "an accessor" : async ?
				    "an async method" : "a generator");
			if (ctor && c->ctor != NULL)
				fail(p, at, "A class may only have one "
				    "constructor");
			if ((flags & F_STATIC) && !(flags & (F_COMPUTED |
			    F_PRIVATE)) && k->v == p->J->names[N_prototype])
				fail(p, at, "Classes may not have a static "
				    "property named 'prototype'");
			if (!(flags & (F_GET | F_SET)))
				k->flags |= F_METHOD;
			if (private)
				private_declare(p, s, k->v, flags | F_METHOD,
				    at);
			f = method(p, at, flags, async, star, ctor, ctor &&
			    c->super != NULL);
			if (ctor) {
				c->ctor = f;
				continue;
			}
			k->b = node(p, N_FN, at);
			k->b->v = JS_UNDEF;
			k->b->fn = f;
			if (!private) {
				*last = k;
				last = &k->next;
				continue;
			}
			/* Made once, and put into each object */
			k->c = node(p, N_ID, at);
			k->c->v = JS_HOLE;
			k->c->var = hidden(p, s);
			*last = k;
			last = &k->next;
			a = enter(p, flags & F_STATIC ? c->statics :
			    c->fields);
			{
				struct node *m = node(p, N_PRIVATE_METHOD, at);

				m->flags = k->flags;
				m->a = ref(p, k->v, at);
				m->b = node(p, N_ID, at);
				m->b->v = JS_HOLE;
				m->b->var = k->c->var;
				k->c->var->captured = true;
				*made_last = m;
				made_last = &m->next;
			}
			leave(p, a);
			continue;
		}
		if (async || star || (flags & (F_GET | F_SET)))
			unexpected(p);
		if (!(flags & (F_COMPUTED | F_PRIVATE)) && (k->v ==
		    p->J->names[N_constructor] || ((flags & F_STATIC) && k->v ==
		    p->J->names[N_prototype])))
			fail(p, at, "Classes may not have a field named "
			    "'%s'", js_utf8(p->J, k->v, NULL));
		if (private)
			private_declare(p, s, k->v, flags, at);
		{
			struct node *f = node(p, N_FIELD, at);

			f->flags = k->flags;
			f->v = k->v;
			if (flags & F_COMPUTED) {
				k->c = node(p, N_ID, at);
				k->c->v = JS_HOLE;
				k->c->var = hidden(p, s);
				k->c->var->captured = true;
				f->a = node(p, N_ID, at);
				f->a->v = JS_HOLE;
				f->a->var = k->c->var;
				*last = k;
				last = &k->next;
			}
			a = enter(p, flags & F_STATIC ? c->statics :
			    c->fields);
			if (private)
				f->a = ref(p, k->v, at);
			if (take(p, T_ASSIGN))
				f->b = assignment(p);
			leave(p, a);
			if (flags & F_STATIC) {
				*statics = f;
				statics = &f->next;
			} else {
				*fields = f;
				fields = &f->next;
			}
		}
		semicolon(p);
	}
	c->to = p->tok.to;
	/* Methods with # are there before all fields. */
	while (made != NULL) {
		struct fnc *f = made->flags & F_STATIC ? c->statics :
		    c->fields;

		k = made->next;
		made->next = f->body;
		f->body = made;
		made = k;
	}
	if (c->ctor == NULL)
		default_ctor(p, c);
	c->ctor->from = c->from;
	c->ctor->to = c->to;
	for (v = s->vars; v != NULL; v = v->next) {
		if (js_is_str(v->name) && js_unit_at(js_str(v->name), 0) ==
		    '#')
			v->slot = -1;
	}
	scope_pop(p);
	p->strict = strict;
	p->deep--;
	next(p);
	return n;
}

/* ---- Expressions ---- */

static struct node *
constant(struct parse *p, jsv v, uint32_t pos)
{
	struct node *n = node(p, N_CONST, pos);

	n->v = v;
	return n;
}

/* After the (, up to and with the ) */
static struct node *
arguments(struct parse *p)
{
	struct node *list = NULL, **last = &list, *n;
	bool no_in = p->no_in;
	int count = 0;

	p->no_in = false;
	while (p->tok.type != T_RPAREN) {
		uint32_t at = p->tok.from;

		if (take(p, T_DOTS)) {
			n = node(p, N_SPREAD, at);
			n->a = assignment(p);
		} else
			n = assignment(p);
		*last = n;
		last = &n->next;
		if (++count > 60000)
			fail(p, at, "Too many arguments");
		if (p->tok.type != T_RPAREN)
			need(p, T_COMMA);
	}
	p->no_in = no_in;
	next(p);
	return list;
}

static struct node *
template_parts(struct parse *p, bool tagged)
{
	struct node *n = node(p, N_TEMPLATE, p->tok.from), **last = &n->a, *k;

	for (;;) {
		bool more = p->tok.more;

		if (p->tok.bad && !tagged)
			fail(p, p->tok.from, "Invalid escape sequence in "
			    "template");
		k = node(p, N_CONST, p->tok.from);
		k->v = p->tok.v;
		if (tagged) {
			k->a = constant(p, p->tok.raw, k->pos);
		}
		*last = k;
		last = &k->next;
		if (!more)
			break;
		next(p);
		{
			bool no_in = p->no_in;

			p->no_in = false;
			k = expression(p);
			p->no_in = no_in;
		}
		*last = k;
		last = &k->next;
		if (p->tok.type != T_RBRACE)
			unexpected(p);
		/* Go on right after the }. */
		p->p = p->text + p->tok.to;
		template(p);
	}
	next(p);
	return n;
}

static struct node *
regexp(struct parse *p)
{
	const char *q = p->text + p->tok.from + 1, *from = q;
	struct node *n = node(p, N_REGEXP, p->tok.from);
	bool set = false;

	for (;; q++) {
		if (q >= p->end || *q == '\n' || *q == '\r')
			fail(p, p->tok.from, "Invalid regular expression: "
			    "missing /");
		if (*q == '\\' && q + 1 < p->end && q[1] != '\n')
			q++;
		else if (*q == '[')
			set = true;
		else if (*q == ']')
			set = false;
		else if (*q == '/' && !set)
			break;
	}
	n->v = js_atom_text(p->J, from, (size_t)(q - from));
	from = ++q;
	while (q < p->end && id_part((uint8_t)*q) && !(*q & 0x80))
		q++;
	n->a = constant(p, js_atom_text(p->J, from, (size_t)(q - from)),
	    n->pos);
	{
		struct js_trap t;
		js *J = p->J;

		if (JS_CATCH(J, t)) {
			js_caught(J, &t);
			fail(p, n->pos, "Invalid regular expression: /%.60s/",
			    js_utf8(J, n->v, NULL));
		}
		js_regexp_check(J, n->v, n->a->v);
		js_caught(J, &t);
	}
	p->p = q;
	p->tok.to = (uint32_t)(q - p->text);
	next(p);
	return n;
}

static struct node *
object(struct parse *p)
{
	struct node *n = node(p, N_OBJECT, p->tok.from), **last = &n->a, *k;
	bool no_in = p->no_in, proto = false;

	p->no_in = false;
	next(p);
	while (p->tok.type != T_RBRACE) {
		uint32_t at = p->tok.from;
		bool async = false, star = false, can_short;
		struct token first = p->tok, t;

		if (take(p, T_DOTS)) {
			k = node(p, N_SPREAD, at);
			k->a = assignment(p);
			goto add;
		}
		k = node(p, N_PROP, at);
		can_short = is_name(p);
		if (is(p, K_async)) {
			t = peek(p);
			if (!t.nl && t.type != T_LPAREN && t.type != T_COLON &&
			    t.type != T_COMMA && t.type != T_RBRACE &&
			    t.type != T_ASSIGN) {
				next(p);
				async = true;
				can_short = false;
			}
		}
		if (take(p, T_MUL)) {
			star = true;
			can_short = false;
		}
		if (!async && !star && (is(p, K_get) || is(p, K_set))) {
			t = peek(p);
			if (t.type != T_LPAREN && t.type != T_COLON &&
			    t.type != T_COMMA && t.type != T_RBRACE &&
			    t.type != T_ASSIGN) {
				k->flags |= is(p, K_get) ? F_GET : F_SET;
				next(p);
				can_short = false;
			}
		}
		prop_name(p, k);
		if (p->tok.type == T_LPAREN || (k->flags & (F_GET | F_SET))) {
			struct node *f = node(p, N_FN, at);

			if (!(k->flags & (F_GET | F_SET)))
				k->flags |= F_METHOD;
			f->v = JS_UNDEF;
			f->fn = method(p, at, k->flags, async, star, false,
			    false);
			k->b = f;
		} else if (async || star)
			unexpected(p);
		else if (take(p, T_COLON)) {
			if (!(k->flags & F_COMPUTED) && js_is_str(k->v) &&
			    js_len(k->v) == 9 && js_same_text(p->J, k->v,
			    js_text(p->J, "__proto__"))) {
				if (proto)
					p->cover = p->cover != 0 ? p->cover :
					    at + 1;
				proto = true;
				k->flags |= F_PROTO;
			}
			k->b = assignment(p);
		} else {
			if (!can_short || first.type != T_WORD)
				unexpected(p);
			k->flags |= F_SHORT;
			k->b = ref(p, first.v, at);
			if (p->tok.type == T_ASSIGN) {
				/* Only right if this becomes a pattern */
				if (p->cover == 0)
					p->cover = p->tok.from + 1;
				k->b = with_default(p, k->b);
			}
		}
add:
		*last = k;
		last = &k->next;
		if (p->tok.type != T_RBRACE)
			need(p, T_COMMA);
	}
	p->no_in = no_in;
	next(p);
	return n;
}

static struct node *
array(struct parse *p)
{
	struct node *n = node(p, N_ARRAY, p->tok.from), **last = &n->a, *k;
	bool no_in = p->no_in;

	p->no_in = false;
	next(p);
	while (p->tok.type != T_RBRACK) {
		uint32_t at = p->tok.from;

		if (take(p, T_COMMA)) {
			k = node(p, N_HOLE, at);
			*last = k;
			last = &k->next;
			continue;
		}
		if (take(p, T_DOTS)) {
			k = node(p, N_SPREAD, at);
			k->a = assignment(p);
		} else
			k = assignment(p);
		*last = k;
		last = &k->next;
		if (p->tok.type != T_RBRACK)
			need(p, T_COMMA);
	}
	p->no_in = no_in;
	next(p);
	return n;
}

static struct node *
super(struct parse *p)
{
	uint32_t at = p->tok.from;
	struct fnc *f = p->fn;
	struct node *n;

	for (; f->arrow && f->outer != NULL; f = f->outer)
		f->hard = true;
	next(p);
	if (p->tok.type == T_LPAREN) {
		if (!f->derived)
			fail(p, at, "'super' keyword unexpected here");
		next(p);
		n = node(p, N_SUPER_CALL, at);
		n->a = arguments(p);
		n->b = implicit(p, IMP_CALLEE, at);
		n->c = implicit(p, IMP_THIS, at);
		n->d = implicit(p, IMP_TARGET, at);
		return n;
	}
	if (!f->method)
		fail(p, at, "'super' keyword unexpected here");
	if (take(p, T_DOT)) {
		n = node(p, N_SUPER_DOT, at);
		if (p->tok.type != T_WORD)
			unexpected(p);
		n->v = p->tok.v;
		next(p);
	} else {
		n = node(p, N_SUPER_INDEX, at);
		need(p, T_LBRACK);
		n->b = expression(p);
		need(p, T_RBRACK);
	}
	n->c = implicit(p, IMP_THIS, at);
	return n;
}

static struct node *
primary(struct parse *p)
{
	uint32_t at = p->tok.from;
	struct node *n;
	jsv v;

	switch (p->tok.type) {
	case T_NUM: case T_STR: case T_BIG:
		if (p->strict && p->tok.octal)
			fail(p, at, "Octal literals are not allowed in strict "
			    "mode");
		n = constant(p, p->tok.v, at);
		next(p);
		return n;
	case T_TEMPL:
		return template_parts(p, false);
	case T_DIV: case T_DIV_SET:
		return regexp(p);
	case T_LBRACK:
		return array(p);
	case T_LBRACE:
		return object(p);
	case T_LPAREN:
		if ((n = arrow(p, at, false)) != NULL)
			return n;
		next(p);
		{
			bool no_in = p->no_in;

			p->no_in = false;
			p->soon = p->tok.from;
			n = expression(p);
			p->no_in = no_in;
		}
		need(p, T_RPAREN);
		n->flags |= F_PAREN;
		return n;
	case T_WORD:
		break;
	default:
		unexpected(p);
	}
	switch (p->tok.word) {
	case K_function:
		return function(p, at, false, true);
	case K_class:
		return class(p, true);
	case K_this:
		next(p);
		return implicit(p, IMP_THIS, at);
	case K_null: case K_true: case K_false:
		n = constant(p, p->tok.word == K_null ? JS_NULL : js_bool(
		    p->tok.word == K_true), at);
		next(p);
		return n;
	case K_super:
		return super(p);
	case K_import:
		next(p);
		if (take(p, T_DOT)) {
			if (!is(p, K_meta) || !p->module)
				fail(p, at, "Cannot use 'import.meta' outside "
				    "a module");
			next(p);
			return node(p, N_META, at);
		}
		need(p, T_LPAREN);
		n = node(p, N_IMPORT, at);
		n->a = assignment(p);
		if (take(p, T_COMMA) && p->tok.type != T_RPAREN) {
			assignment(p);
			take(p, T_COMMA);
		}
		need(p, T_RPAREN);
		return n;
	case K_async: {
		struct token t = peek(p);

		if (t.type == T_WORD && t.word == K_function && !t.nl) {
			next(p);
			return function(p, at, true, true);
		}
		if (t.type == T_WORD && !t.nl && t.word != K_in && t.word !=
		    K_instanceof && t.word != K_of) {
			next(p);
			v = p->tok.v;
			if (!is_name(p) || is(p, K_await))
				unexpected(p);
			next(p);
			if (p->tok.type != T_ARROW)
				unexpected(p);
			return arrow_short(p, at, t.from, v, true);
		}
		if (t.type == T_LPAREN && !t.nl) {
			struct saved s;

			save(p, &s);
			next(p);
			if ((n = arrow(p, at, true)) != NULL)
				return n;
			restore(p, &s);
		}
		break;
	}
	default:
		break;
	}
	if (!is_name(p))
		unexpected(p);
	v = p->tok.v;
	next(p);
	if (p->tok.type == T_ARROW && !p->tok.nl)
		return arrow_short(p, at, at, v, false);
	return ref(p, v, at);
}

static struct node *
member(struct parse *p, struct node *of, bool call, bool *chain);

static struct node *
new(struct parse *p)
{
	uint32_t at = p->tok.from;
	struct node *n;
	bool chain = false;

	next(p);
	if (take(p, T_DOT)) {
		struct fnc *f = p->fn;

		if (!is(p, K_target))
			unexpected(p);
		while (f->arrow && f->outer != NULL)
			f = f->outer;
		if ((f->script || f->module || f->direct) && f->imp[
		    IMP_TARGET] == NULL)
			fail(p, at, "new.target expression is not allowed "
			    "here");
		next(p);
		return implicit(p, IMP_TARGET, at);
	}
	n = node(p, N_NEW, at);
	if (++p->deep > 400)
		fail(p, at, "Too deep");
	if (is(p, K_new))
		n->a = member(p, new(p), false, &chain);
	else if (is(p, K_import))
		unexpected(p);
	else
		n->a = member(p, primary(p), false, &chain);
	p->deep--;
	if (p->tok.type == T_OPT)
		fail(p, p->tok.from, "Invalid optional chain from new "
		    "expression");
	if (take(p, T_LPAREN))
		n->b = arguments(p);
	return n;
}

/* .a, [a], (a) and `a` after something */
static struct node *
member(struct parse *p, struct node *of, bool call, bool *chain)
{
	struct node *n;
	int flags;

	for (;;) {
		uint32_t at = p->tok.from;

		if (of->type == N_FN && of->fn->arrow && !(of->flags &
		    F_PAREN))
			return of;
		flags = 0;
		if (p->tok.type == T_OPT) {
			if (!call)
				return of;
			next(p);
			*chain = true;
			flags = F_OPT;
			if (p->tok.type == T_TEMPL)
				fail(p, at, "Invalid tagged template on "
				    "optional chain");
			if (p->tok.type != T_LPAREN && p->tok.type !=
			    T_LBRACK)
				goto name;
		}
		switch (p->tok.type) {
		case T_DOT:
			next(p);
name:
			if (p->tok.type == T_PRIVATE) {
				n = node(p, N_PRIVATE, p->tok.from);
				n->b = ref(p, p->tok.v, p->tok.from);
			} else {
				if (p->tok.type != T_WORD)
					unexpected(p);
				n = node(p, N_DOT, p->tok.from);
				n->v = p->tok.v;
			}
			n->a = of;
			next(p);
			break;
		case T_LBRACK: {
			bool no_in = p->no_in;

			next(p);
			p->no_in = false;
			n = node(p, N_INDEX, at);
			n->a = of;
			n->b = expression(p);
			if (n->b->type == N_CONST && js_is_str(n->b->v)) {
				jsv k = js_key(p->J, n->b->v);

				if (js_is_str(k)) {
					n->type = N_DOT;
					n->v = k;
				}
			}
			p->no_in = no_in;
			need(p, T_RBRACK);
			break;
		}
		case T_LPAREN:
			if (!call)
				return of;
			next(p);
			/* At the name, which tells more */
			n = node(p, N_CALL, of->type == N_DOT ? of->pos : of->
			    type == N_ID ? of->pos : at);
			n->a = of;
			n->b = arguments(p);
			if (of->type == N_ID && of->v == p->J->words[K_eval] &&
			    flags == 0)
				eval_here(p, n);
			break;
		case T_TEMPL:
			if (*chain)
				fail(p, at, "Invalid tagged template on "
				    "optional chain");
			n = node(p, N_TAGGED, at);
			n->a = of;
			n->b = template_parts(p, true);
			break;
		default:
			return of;
		}
		n->flags |= (uint16_t)flags;
		of = n;
	}
}

static struct node *
left_side(struct parse *p)
{
	struct node *n = is(p, K_new) ? new(p) : primary(p), *c;
	bool chain = false;

	n = member(p, n, true, &chain);
	if (!chain)
		return n;
	c = node(p, N_CHAIN, n->pos);
	c->a = n;
	return c;
}

static struct node *
unary(struct parse *p)
{
	uint32_t at = p->tok.from;
	enum tok t = p->tok.type;
	struct node *n;
	int op = 0;

	if (++p->deep > 400)
		fail(p, at, "Too deep");
	switch (t) {
	case T_NOT: op = OP_NOT; break;
	case T_TILDE: op = OP_TILDE; break;
	case T_PLUS: op = OP_PLUS; break;
	case T_MINUS: op = OP_NEG; break;
	case T_INC: case T_DEC:
		next(p);
		n = node(p, N_UPDATE, at);
		n->op = t == T_INC ? OP_INC : OP_DEC;
		n->flags |= F_PREFIX;
		n->a = unary(p);
		if (n->a->type == N_ARRAY || n->a->type == N_OBJECT)
			fail(p, at, "Invalid left-hand side expression in "
			    "prefix operation");
		to_pattern(p, n->a, true);
		p->deep--;
		return n;
	case T_WORD:
		if (p->tok.word == K_typeof)
			op = OP_TYPEOF;
		else if (p->tok.word == K_void)
			op = OP_POP;
		else if (p->tok.word == K_delete)
			op = OP_DEL;
		else if (p->tok.word == K_await && (p->fn->async || (p->module
		    && p->fn->module))) {
			next(p);
			n = node(p, N_AWAIT, at);
			n->a = unary(p);
			p->deep--;
			return n;
		}
		break;
	default:
		break;
	}
	if (op != 0) {
		next(p);
		n = node(p, N_UNARY, at);
		n->op = (uint8_t)op;
		p->soon = p->tok.from;
		n->a = unary(p);
		if (op == OP_DEL && p->strict && n->a->type == N_ID && n->a->v
		    != p->J->words[K_this])
			fail(p, at, "Delete of an unqualified identifier in "
			    "strict mode.");
		if (op == OP_DEL && n->a->type == N_PRIVATE)
			fail(p, at, "Private fields can not be deleted");
		if (op == OP_NEG && n->a->type == N_CONST && js_is_num(
		    n->a->v)) {
			n->a->v = js_num(-js_double(n->a->v));
			n->a->flags = 0;
			n = n->a;
			if (p->tok.type == T_POW)
				unexpected(p);
		}
		if (p->tok.type == T_POW)
			unexpected(p);
		p->deep--;
		return n;
	}
	n = left_side(p);
	if ((p->tok.type == T_INC || p->tok.type == T_DEC) && !p->tok.nl) {
		struct node *u = node(p, N_UPDATE, at);

		if (n->type == N_ARRAY || n->type == N_OBJECT)
			fail(p, at, "Invalid left-hand side expression in "
			    "postfix operation");
		to_pattern(p, n, true);
		u->op = p->tok.type == T_INC ? OP_INC : OP_DEC;
		u->a = n;
		next(p);
		n = u;
	}
	p->deep--;
	return n;
}

static int
precedence(const struct parse *p)
{
	static const uint8_t level[] = {
		[T_PLUS] = 10, [T_MINUS] = 10, [T_MUL] = 11, [T_DIV] = 11,
		[T_MOD] = 11, [T_POW] = 12, [T_AND] = 6, [T_OR] = 4, [T_XOR] =
		5, [T_SHL] = 9, [T_SHR] = 9, [T_USHR] = 9, [T_LT] = 8,
		[T_GT] = 8, [T_LE] = 8, [T_GE] = 8, [T_EQ] = 7, [T_NE] = 7,
		[T_SAME] = 7, [T_DIFFER] = 7, [T_ANDAND] = 3, [T_OROR] = 2,
		[T_NULLISH] = 1,
	};

	if (p->tok.type == T_WORD)
		return (p->tok.word == K_in && !p->no_in) || p->tok.word ==
		    K_instanceof ? 8 : 0;
	return p->tok.type <= T_NULLISH ? level[p->tok.type] : 0;
}

static struct node *
binary(struct parse *p, int least)
{
	struct node *left, *n;
	int level;

	if (p->tok.type == T_PRIVATE) {
		/* #a in b */
		left = node(p, N_HAS_PRIVATE, p->tok.from);
		left->a = ref(p, p->tok.v, p->tok.from);
		next(p);
		if (!is(p, K_in) || p->no_in || least > 8)
			unexpected(p);
		next(p);
		left->b = binary(p, 9);
	} else
		left = unary(p);
	while ((level = precedence(p)) >= least && level > 0) {
		enum tok t = p->tok.type;
		int word = p->tok.word;

		if (left->type == N_FN && left->fn->arrow && !(left->flags &
		    F_PAREN))
			break;
		n = node(p, t >= T_ANDAND && t <= T_NULLISH ? N_LOGIC :
		    N_BINARY, left->pos);
		n->op = t == T_WORD ? (word == K_in ? B_IN : B_INSTANCE) :
		    t >= T_ANDAND ? (uint8_t)t : (uint8_t)(t - T_PLUS);
		next(p);
		n->a = left;
		n->b = binary(p, t == T_POW ? level : level + 1);
		/* a ?? b || c is neither one nor the other. */
		if (n->type == N_LOGIC) {
			struct node *k[2] = { n->a, n->b };
			int i;

			for (i = 0; i < 2; i++)
				if (k[i]->type == N_LOGIC && !(k[i]->flags &
				    F_PAREN) && (t == T_NULLISH) != (k[i]->op
				    == T_NULLISH))
					unexpected(p);
		}
		left = n;
	}
	return left;
}

static struct node *
assignment(struct parse *p)
{
	uint32_t at = p->tok.from, cover = p->cover;
	struct node *n, *left;
	enum tok t;

	if (++p->deep > 400)
		fail(p, at, "Too deep");
	if (is(p, K_yield) && p->fn->generator) {
		next(p);
		n = node(p, N_YIELD, at);
		if (!p->tok.nl) {
			if (take(p, T_MUL)) {
				n->type = N_YIELD_ALL;
				n->a = assignment(p);
			} else if (p->tok.type != T_RPAREN && p->tok.type !=
			    T_RBRACK && p->tok.type != T_RBRACE && p->tok.type
			    != T_COMMA && p->tok.type != T_SEMI && p->tok.type
			    != T_COLON && p->tok.type != T_EOF && !is(p, K_in))
				n->a = assignment(p);
		}
		p->deep--;
		return n;
	}
	p->cover = 0;
	left = binary(p, 1);
	t = p->tok.type;
	if (left->type == N_FN && left->fn->arrow && !(left->flags &
	    F_PAREN)) {
		p->cover = cover;
		p->deep--;
		return left;
	}
	if (t == T_QUEST) {
		bool no_in = p->no_in;

		n = node(p, N_COND, at);
		next(p);
		n->a = left;
		p->no_in = false;
		n->b = assignment(p);
		p->no_in = no_in;
		need(p, T_COLON);
		n->c = assignment(p);
		left = n;
	} else if (t >= T_ASSIGN) {
		if (t == T_ASSIGN)
			p->cover = 0;	/* it was right after all */
		else if (left->type == N_ARRAY || left->type == N_OBJECT)
			fail(p, at, "Invalid left-hand side in assignment");
		to_pattern(p, left, true);
		if (left->type == N_CHAIN)
			fail(p, at, "Invalid left-hand side in assignment");
		next(p);
		n = node(p, N_ASSIGN, left->pos);
		n->op = t == T_ASSIGN ? 0 : (uint8_t)t;
		n->a = left;
		{
			uint32_t c = p->cover;

			p->cover = 0;
			n->b = assignment(p);
			p->cover = c != 0 ? c : p->cover;
		}
		left = n;
	}
	if (p->cover == 0)
		p->cover = cover;
	p->deep--;
	return left;
}

static struct node *
expression(struct parse *p)
{
	struct node *n = assignment(p), *s, **last;

	if (p->tok.type != T_COMMA)
		return n;
	s = node(p, N_SEQ, n->pos);
	s->a = n;
	last = &n->next;
	while (take(p, T_COMMA)) {
		*last = assignment(p);
		last = &(*last)->next;
	}
	return s;
}

/* ---- Statements ---- */

static struct node *
block(struct parse *p)
{
	struct node *n = node(p, N_BLOCK, p->tok.from), **last = &n->a;

	need(p, T_LBRACE);
	n->scope = scope_push(p, SC_BLOCK);
	while (p->tok.type != T_RBRACE) {
		*last = statement(p, true);
		last = &(*last)->next;
	}
	scope_pop(p);
	next(p);
	return n;
}

/* After var, let or const. In a for, there may be no value yet. */
static struct node *
declarations(struct parse *p, enum var_kind kind, uint32_t at, bool in_for)
{
	struct node *n = node(p, N_VAR, at), **last = &n->a, *k;

	n->op = (uint8_t)kind;
	do {
		k = node(p, N_DECL, p->tok.from);
		k->a = pattern(p, (int)kind);
		if (take(p, T_ASSIGN))
			k->b = assignment(p);
		else if (!(in_for && (is(p, K_of) || is(p, K_in)) && last ==
		    &n->a)) {
			if (k->a->type != N_ID)
				fail(p, k->pos, "Missing initializer in "
				    "destructuring declaration");
			if (kind == V_CONST)
				fail(p, p->tok.from, "Missing initializer in "
				    "const declaration");
		}
		if (kind != V_VAR)
			now_known(p, k->a);
		*last = k;
		last = &k->next;
	} while (take(p, T_COMMA));
	return n;
}

/* Is it let as a declaration, and not a name? */
static bool
let_starts(struct parse *p)
{
	struct token t;

	if (!is(p, K_let))
		return false;
	if (p->strict)
		return true;
	t = peek(p);
	return t.type == T_LBRACK || t.type == T_LBRACE || (t.type == T_WORD &&
	    t.word != K_in && t.word != K_instanceof && t.word != K_of) ||
	    (t.type == T_WORD && t.word == K_of);
}

static struct node *
loop_body(struct parse *p)
{
	struct node *n;

	p->loops++;
	n = statement(p, false);
	p->loops--;
	return n;
}

static struct node *
for_loop(struct parse *p)
{
	uint32_t at = p->tok.from;
	struct node *n, *first = NULL;
	struct scope *s;
	bool await = false, starts_let = false, starts_async = false;

	next(p);
	if (is(p, K_await)) {
		if (!p->fn->async && !p->fn->module)
			unexpected(p);
		await = true;
		next(p);
	}
	need(p, T_LPAREN);
	s = scope_push(p, SC_LOOP);
	p->no_in = true;
	if (p->tok.type == T_SEMI)
		;
	else if (is(p, K_var)) {
		uint32_t from = p->tok.from;

		next(p);
		first = declarations(p, V_VAR, from, true);
	} else if (is(p, K_const) || let_starts(p)) {
		uint32_t from = p->tok.from;
		enum var_kind k = is(p, K_const) ? V_CONST : V_LET;

		next(p);
		first = declarations(p, k, from, true);
	} else {
		starts_let = is(p, K_let);
		starts_async = is(p, K_async);
		first = expression(p);
	}
	p->no_in = false;
	if (first != NULL && (is(p, K_of) || (is(p, K_in) && !await))) {
		bool of = is(p, K_of);

		if (first->type == N_VAR) {
			if (first->a->next != NULL || (first->a->b != NULL &&
			    (of || p->strict || first->op != V_VAR ||
			    first->a->a->type != N_ID)))
				fail(p, at, "Invalid left-hand side in for-%s "
				    "loop", of ? "of" : "in");
		} else {
			if ((of && starts_let) || (of && !await &&
			    starts_async && first->type == N_ID))
				fail(p, at, "Invalid left-hand side in for "
				    "loop");
			to_pattern(p, first, true);
			p->cover = 0;
		}
		next(p);
		n = node(p, of ? N_FOR_OF : N_FOR_IN, at);
		n->flags = await ? F_AWAIT : 0;
		n->a = first;
		n->b = of ? assignment(p) : expression(p);
	} else {
		if (await)
			unexpected(p);
		n = node(p, N_FOR, at);
		n->a = first;
		need(p, T_SEMI);
		{
			/* One node for the test and the step */
			struct node *t = node(p, N_SEQ, at);

			if (p->tok.type != T_SEMI)
				t->a = expression(p);
			need(p, T_SEMI);
			if (p->tok.type != T_RPAREN)
				t->b = expression(p);
			n->b = t;
		}
	}
	need(p, T_RPAREN);
	n->c = loop_body(p);
	n->scope = s;
	scope_pop(p);
	return n;
}

static struct node *
try(struct parse *p)
{
	struct node *n = node(p, N_TRY, p->tok.from);

	next(p);
	n->a = block(p);
	if (is(p, K_catch)) {
		struct node *c = node(p, N_DECL, p->tok.from);

		next(p);
		c->scope = scope_push(p, SC_CATCH);
		if (take(p, T_LPAREN)) {
			c->a = pattern(p, V_CATCH);
			need(p, T_RPAREN);
		}
		c->b = block(p);
		scope_pop(p);
		n->b = c;
	}
	if (take_word(p, K_finally))
		n->c = block(p);
	else if (n->b == NULL)
		fail(p, p->tok.from, "Missing catch or finally after try");
	return n;
}

static struct node *
switch_(struct parse *p)
{
	struct node *n = node(p, N_SWITCH, p->tok.from), **last = &n->b, *c;
	bool other = false;

	next(p);
	need(p, T_LPAREN);
	n->a = expression(p);
	need(p, T_RPAREN);
	need(p, T_LBRACE);
	n->scope = scope_push(p, SC_SWITCH);
	p->switches++;
	while (p->tok.type != T_RBRACE) {
		struct node **k;

		c = node(p, N_CASE, p->tok.from);
		if (take_word(p, K_default)) {
			if (other)
				fail(p, c->pos, "More than one default clause "
				    "in switch statement");
			other = true;
		} else if (take_word(p, K_case))
			c->a = expression(p);
		else
			unexpected(p);
		need(p, T_COLON);
		k = &c->b;
		while (p->tok.type != T_RBRACE && !is(p, K_case) && !is(p,
		    K_default)) {
			*k = statement(p, true);
			k = &(*k)->next;
		}
		*last = c;
		last = &c->next;
	}
	p->switches--;
	scope_pop(p);
	next(p);
	return n;
}

static void
fn_note(struct parse *p, struct node *n)
{
	struct scope *s = p->scope, *f = p->fn->scope, *o;
	struct var *v = declare(p, n->v, V_FN, n->pos), *w;

	v->fn = n;
	*s->fns_last = arena_get(&p->t->arena, sizeof(struct node));
	(*s->fns_last)->type = N_FN_DECL;
	(*s->fns_last)->a = n;
	(*s->fns_last)->var = v;
	s->fns_last = &(*s->fns_last)->next;
	if (s == f)
		return;
	/* Old scripts expect it outside of the block, too. */
	if (p->strict || n->fn->async || n->fn->generator || p->fn->direct)
		return;
	for (o = s->outer; ; o = o->outer) {
		w = js_var_find(o, n->v);
		if (o == f)
			break;
		if (w != NULL && w->kind != V_CATCH)
			return;
	}
	if (w != NULL && w->kind != V_VAR && w->kind != V_FN)
		return;
	if (w == NULL) {
		w = var_add(p, f, n->v, V_VAR, 0);
		w->soft = true;
	}
	n->a = node(p, N_ID, n->pos);
	n->a->v = n->v;
	n->a->var = v;
	n->b = node(p, N_ID, n->pos);
	n->b->v = n->v;
	n->b->var = w;
}

static struct node *
jump(struct parse *p)
{
	bool stop = is(p, K_break);
	struct node *n = node(p, stop ? N_BREAK : N_CONTINUE, p->tok.from);
	struct label *l;

	next(p);
	n->v = JS_UNDEF;
	if (p->tok.type == T_WORD && !p->tok.nl && is_name(p)) {
		n->v = p->tok.v;
		for (l = p->labels; l != NULL && l->name != n->v; l = l->outer)
			;
		if (l == NULL)
			fail(p, p->tok.from, "Undefined label '%.60s'",
			    js_utf8(p->J, n->v, NULL));
		if (!stop && !l->loop)
			fail(p, n->pos, "Illegal continue statement: '%.60s' "
			    "does not denote an iteration statement",
			    js_utf8(p->J, n->v, NULL));
		next(p);
	} else if (p->loops == 0 && !(stop && p->switches > 0))
		fail(p, n->pos, "Illegal %s statement", stop ? "break" :
		    "continue");
	semicolon(p);
	return n;
}

static struct node *
statement_in(struct parse *p, bool decl)
{
	uint32_t at = p->tok.from;
	struct node *n;
	struct token t;

	switch (p->tok.type) {
	case T_LBRACE:
		return block(p);
	case T_SEMI:
		next(p);
		return node(p, N_EMPTY, at);
	case T_WORD:
		break;
	default:
		goto other;
	}
	switch (p->tok.word) {
	case K_var:
		next(p);
		n = declarations(p, V_VAR, at, false);
		semicolon(p);
		return n;
	case K_const:
		if (!decl)
			fail(p, at, "Lexical declaration cannot appear in a "
			    "single-statement context");
		next(p);
		n = declarations(p, V_CONST, at, false);
		semicolon(p);
		return n;
	case K_let:
		if (!let_starts(p))
			break;
		if (!decl) {
			t = peek(p);
			if (t.nl && t.type != T_LBRACK)
				break;
			fail(p, at, "Lexical declaration cannot appear in a "
			    "single-statement context");
		}
		next(p);
		n = declarations(p, V_LET, at, false);
		semicolon(p);
		return n;
	case K_async:
		t = peek(p);
		if (t.type != T_WORD || t.word != K_function || t.nl)
			break;
		if (!decl)
			fail(p, at, "Async functions can only be declared at "
			    "the top level or inside a block.");
		next(p);
		n = function(p, at, true, false);
		fn_note(p, n);
		return n;
	case K_function:
		if (!decl && p->strict)
			fail(p, at, "In strict mode code, functions can only "
			    "be declared at top level or inside a block.");
		if (!decl) {
			/* if (a) function b() {} */
			struct node *b = node(p, N_BLOCK, at);

			b->scope = scope_push(p, SC_BLOCK);
			b->a = n = function(p, at, false, false);
			fn_note(p, n);
			scope_pop(p);
			return b;
		}
		n = function(p, at, false, false);
		fn_note(p, n);
		return n;
	case K_class:
		if (!decl)
			unexpected(p);
		n = class(p, false);
		declare(p, n->v, V_CLASS, p->last);
		n->a = ref(p, n->v, at);
		n->a->flags |= F_INIT;
		return n;
	case K_if:
		n = node(p, N_IF, at);
		next(p);
		need(p, T_LPAREN);
		n->a = expression(p);
		need(p, T_RPAREN);
		n->b = statement(p, false);
		if (take_word(p, K_else))
			n->c = statement(p, false);
		return n;
	case K_for:
		return for_loop(p);
	case K_while:
		n = node(p, N_WHILE, at);
		next(p);
		need(p, T_LPAREN);
		n->a = expression(p);
		need(p, T_RPAREN);
		n->b = loop_body(p);
		return n;
	case K_do:
		n = node(p, N_DO, at);
		next(p);
		n->b = loop_body(p);
		if (!take_word(p, K_while))
			unexpected(p);
		need(p, T_LPAREN);
		n->a = expression(p);
		need(p, T_RPAREN);
		take(p, T_SEMI);
		return n;
	case K_return:
		if (p->fn->script || p->fn->module || p->fn->fields ||
		    p->fn->direct)
			fail(p, at, "Illegal return statement");
		n = node(p, N_RETURN, at);
		next(p);
		if (p->tok.type != T_SEMI && p->tok.type != T_RBRACE &&
		    p->tok.type != T_EOF && !p->tok.nl)
			n->a = expression(p);
		semicolon(p);
		return n;
	case K_break: case K_continue:
		return jump(p);
	case K_throw:
		n = node(p, N_THROW, at);
		next(p);
		if (p->tok.nl)
			fail(p, at, "Illegal newline after throw");
		n->a = expression(p);
		semicolon(p);
		return n;
	case K_try:
		return try(p);
	case K_switch:
		return switch_(p);
	case K_with:
		if (p->strict)
			fail(p, at, "Strict mode code may not include a with "
			    "statement");
		n = node(p, N_WITH, at);
		next(p);
		need(p, T_LPAREN);
		n->a = expression(p);
		need(p, T_RPAREN);
		n->scope = scope_push(p, SC_WITH);
		n->scope->with = hidden(p, n->scope);
		p->withs++;
		n->b = statement(p, false);
		p->withs--;
		scope_pop(p);
		return n;
	case K_debugger:
		next(p);
		semicolon(p);
		return node(p, N_EMPTY, at);
	case K_import:
		t = peek(p);
		if (t.type == T_LPAREN || t.type == T_DOT)
			break;
		fail(p, at, "Cannot use import statement outside a module");
	case K_export:
		unexpected(p);
	default:
		break;
	}
other:
	if (is_name(p)) {
		t = peek(p);
		if (t.type == T_COLON) {
			struct label l = { p->tok.v, p->labels, false }, *o;

			for (o = p->labels; o != NULL; o = o->outer)
				if (o->name == l.name)
					fail(p, at, "Label '%.60s' has "
					    "already been declared", js_utf8(
					    p->J, l.name, NULL));
			n = node(p, N_LABEL, at);
			n->v = p->tok.v;
			next(p);
			next(p);
			/* What the labels are on: a loop can be continued. */
			{
				struct saved s;

				save(p, &s);
				while (is_name(p) && peek(p).type ==
				    T_COLON) {
					next(p);
					next(p);
				}
				l.loop = is(p, K_for) || is(p, K_while) ||
				    is(p, K_do);
				restore(p, &s);
			}
			p->labels = &l;
			n->a = statement(p, false);
			p->labels = l.outer;
			return n;
		}
	}
	n = node(p, N_EXPR, at);
	n->a = expression(p);
	semicolon(p);
	return n;
}

static struct node *
statement(struct parse *p, bool decl)
{
	struct node *n;
	uint32_t cover = p->cover;

	if (++p->deep > 400)
		fail(p, p->tok.from, "Too deep");
	p->cover = 0;
	n = statement_in(p, decl);
	if (p->cover != 0)
		fail(p, p->cover - 1, "Invalid shorthand property initializer");
	p->cover = cover;
	p->deep--;
	return n;
}

/* ---- Modules ---- */

#define GROW(list, n) ((list) = xrealloc((list), sizeof(*(list)) * \
	(size_t)((n) + 1)), &(list)[(n)++])

static jsv
module_from(struct parse *p)
{
	struct mod_info *m = &p->t->mod;
	jsv v = p->tok.v;
	int i;

	if (p->tok.type != T_STR)
		unexpected(p);
	next(p);
	if ((is(p, K_with)) && !p->tok.nl) {
		next(p);
		need(p, T_LBRACE);
		while (p->tok.type != T_RBRACE)
			next(p);
		next(p);
	}
	for (i = 0; i < m->nasks; i++)
		if (m->asks[i] == v)
			return v;
	*GROW(m->asks, m->nasks) = v;
	return v;
}

static void
import(struct parse *p)
{
	struct mod_info *m = &p->t->mod;
	int first = m->nimports;
	jsv from;

	next(p);
	if (p->tok.type == T_STR) {
		module_from(p);
		semicolon(p);
		return;
	}
	if (p->tok.type == T_WORD && !is(p, K_from) ? true : is(p, K_from) &&
	    peek(p).type == T_WORD) {
		uint32_t at = p->tok.from;
		jsv local = binding(p);

		declare(p, local, V_IMPORT, at);
		*GROW(m->imports, m->nimports) = (struct mod_import){
		    JS_UNDEF, p->J->names[N_default_], 0, NULL };
		*GROW(m->later, m->nlater) = (__typeof__(*m->later)){ local,
		    m->nimports - 1 };
		if (!take(p, T_COMMA))
			goto end;
	}
	if (take(p, T_MUL)) {
		uint32_t at;
		jsv local;

		if (!take_word(p, K_as))
			unexpected(p);
		at = p->tok.from;
		local = binding(p);
		declare(p, local, V_IMPORT, at);
		*GROW(m->imports, m->nimports) = (struct mod_import){
		    JS_UNDEF, JS_HOLE, 0, NULL };
		*GROW(m->later, m->nlater) = (__typeof__(*m->later)){ local,
		    m->nimports - 1 };
	} else {
		need(p, T_LBRACE);
		while (p->tok.type != T_RBRACE) {
			uint32_t at = p->tok.from;
			jsv name = js_atom(p->J, p->tok.v), local = name;

			if (p->tok.type != T_WORD && p->tok.type != T_STR)
				unexpected(p);
			if (peek(p).type == T_WORD || p->tok.type == T_STR) {
				next(p);
				if (!take_word(p, K_as))
					unexpected(p);
				local = binding(p);
			} else
				binding(p);
			declare(p, local, V_IMPORT, at);
			*GROW(m->imports, m->nimports) = (struct mod_import){
			    JS_UNDEF, name, 0, NULL };
			*GROW(m->later, m->nlater) = (__typeof__(*m->later)){
			    local, m->nimports - 1 };
			if (p->tok.type != T_RBRACE)
				need(p, T_COMMA);
		}
		next(p);
	}
end:
	if (!take_word(p, K_from))
		unexpected(p);
	from = module_from(p);
	for (; first < m->nimports; first++)
		m->imports[first].from = from;
	semicolon(p);
}

static void
export_add(struct parse *p, jsv as, jsv local, jsv from, uint32_t at)
{
	struct mod_info *m = &p->t->mod;
	struct mod_export *e;
	int i;

	for (i = 0; as != JS_HOLE && i < m->nexports; i++)
		if (m->exports[i].as == as)
			fail(p, at, "Duplicate export of '%.60s'", js_utf8(
			    p->J, as, NULL));
	e = GROW(m->exports, m->nexports);
	e->as = as;
	e->name = local;
	e->up = -1;
	e->from = -1;
	for (i = 0; from != JS_UNDEF && i < m->nasks; i++)
		if (m->asks[i] == from)
			e->from = i;
}

static void
export_names(struct parse *p, struct node *n)
{
	struct node *k;

	switch ((enum node_type)n->type) {
	case N_ID:
		export_add(p, n->v, n->v, JS_UNDEF, n->pos);
		break;
	case N_ARRAY: case N_OBJECT:
		for (k = n->a; k != NULL; k = k->next)
			if (k->type != N_HOLE)
				export_names(p, k);
		break;
	case N_SPREAD: case N_ASSIGN:
		export_names(p, n->a);
		break;
	case N_PROP:
		export_names(p, n->b);
		break;
	default:
		break;
	}
}

static struct node *
export(struct parse *p)
{
	uint32_t at = p->tok.from;
	struct node *n, *k;
	jsv star = js_text(p->J, "*default*");

	next(p);
	if (take_word(p, K_default)) {
		struct token t = peek(p);

		star = js_atom(p->J, star);
		if (is(p, K_function) || (is(p, K_async) && t.type == T_WORD &&
		    t.word == K_function && !t.nl)) {
			bool async = is(p, K_async);
			uint32_t from = p->tok.from;

			if (async)
				next(p);
			n = function(p, from, async, true);
			n->type = N_FN_DECL;
			n->fn->is_expr = false;
			n->fn->own_name = false;
			if (n->v == JS_UNDEF) {
				n->v = star;
				n->fn->name = p->J->names[N_default_];
			}
			fn_note(p, n);
			export_add(p, p->J->names[N_default_], n->v, JS_UNDEF,
			    at);
			return n;
		}
		if (is(p, K_class)) {
			n = class(p, true);
			if (n->v != JS_UNDEF) {
				n->type = N_CLASS_DECL;
				declare(p, n->v, V_CLASS, p->last);
				n->a = ref(p, n->v, at);
				n->a->flags |= F_INIT;
				export_add(p, p->J->names[N_default_], n->v,
				    JS_UNDEF, at);
				return n;
			}
			k = n;
		} else {
			k = assignment(p);
			semicolon(p);
		}
		declare(p, star, V_LET, p->last);
		n = node(p, N_EXPORT_DEFAULT, at);
		n->a = ref(p, star, at);
		n->a->flags |= F_INIT;
		n->b = k;
		export_add(p, p->J->names[N_default_], star, JS_UNDEF, at);
		return n;
	}
	if (take(p, T_MUL)) {
		jsv as = JS_HOLE, from;

		if (take_word(p, K_as)) {
			as = js_atom(p->J, p->tok.v);
			next(p);
		}
		if (!take_word(p, K_from))
			unexpected(p);
		from = module_from(p);
		export_add(p, as, JS_HOLE, from, at);
		semicolon(p);
		return node(p, N_EMPTY, at);
	}
	if (take(p, T_LBRACE)) {
		struct mod_info *m = &p->t->mod;
		int first = m->nexports, i;

		while (p->tok.type != T_RBRACE) {
			jsv local = js_atom(p->J, p->tok.v), as = local;
			uint32_t where = p->tok.from;

			if (p->tok.type != T_WORD && p->tok.type != T_STR)
				unexpected(p);
			next(p);
			if (take_word(p, K_as)) {
				if (p->tok.type != T_WORD && p->tok.type !=
				    T_STR)
					unexpected(p);
				as = js_atom(p->J, p->tok.v);
				next(p);
			}
			export_add(p, as, local, JS_UNDEF, where);
			if (p->tok.type != T_RBRACE)
				need(p, T_COMMA);
		}
		next(p);
		if (take_word(p, K_from)) {
			jsv from = module_from(p);
			int at_ask;

			for (at_ask = 0; m->asks[at_ask] != from; at_ask++)
				;
			for (i = first; i < m->nexports; i++)
				m->exports[i].from = at_ask;
		}
		semicolon(p);
		return node(p, N_EMPTY, at);
	}
	n = statement(p, true);
	if (n->type == N_VAR)
		for (k = n->a; k != NULL; k = k->next)
			export_names(p, k->a);
	else if (n->type == N_FN_DECL || n->type == N_CLASS_DECL)
		export_add(p, n->v, n->v, JS_UNDEF, at);
	else
		unexpected(p);
	return n;
}

static void
module(struct parse *p)
{
	struct node **last = &p->fn->body;
	struct mod_info *m = &p->t->mod;
	int i, slot = 0;
	struct var *v;

	while (p->tok.type != T_EOF) {
		if (is(p, K_import)) {
			struct token t = peek(p);

			if (t.type != T_LPAREN && t.type != T_DOT) {
				import(p);
				continue;
			}
		}
		*last = is(p, K_export) ? export(p) : statement(p, true);
		last = &(*last)->next;
	}
	/* Everything outside of functions is in boxes that come from outside,
	 * so that other modules can see it. */
	for (v = p->fn->scope->vars; v != NULL; v = v->next)
		v->slot = slot++;
	for (i = 0; i < m->nlater; i++)
		m->imports[m->later[i].at].up = js_var_find(p->fn->scope,
		    m->later[i].local)->slot;
	for (i = 0; i < m->nexports; i++) {
		struct mod_export *e = &m->exports[i];

		if (e->from >= 0)
			continue;
		v = js_var_find(p->fn->scope, e->name);
		if (v == NULL)
			fail(p, 0, "Export '%.60s' is not defined in module",
			    js_utf8(p->J, e->name, NULL));
		e->up = v->slot;
	}
}

/* ---- All of it ---- */

void
js_source_pos(struct js_source *s, uint32_t pos, int *line, int *column)
{
	int low = 0, high;

	if (s->lines == NULL) {
		const char *q = s->text, *end = q + s->n;
		size_t n = 1, room = 64;

		s->lines = xmalloc(room * sizeof(*s->lines));
		s->lines[0] = 0;
		while ((q = memchr(q, '\n', (size_t)(end - q))) != NULL) {
			if (n == room) {
				room *= 2;
				s->lines = xrealloc(s->lines, room *
				    sizeof(*s->lines));
			}
			s->lines[n++] = (uint32_t)(++q - s->text);
		}
		s->nlines = (int)n;
	}
	for (high = s->nlines; high - low > 1;) {
		int mid = (low + high) / 2;

		if (s->lines[mid] <= pos)
			low = mid;
		else
			high = mid;
	}
	*line = s->line + low;
	*column = (int)(pos - s->lines[low]) + 1;
}

/* A function again, from its parameters on. It was all right before. */
static void
once_more(struct parse *p, const struct js_code *k)
{
	struct fnc *f;
	jsv name;

	surround(p, k);
	p->strict = k->strict;
	f = p->t->fn = fn_new(p, k->from);
	f->name = k->name;
	f->arrow = k->arrow;
	f->async = k->async;
	f->generator = k->generator;
	f->method = k->method;
	enter(p, f);
	p->p = p->text + k->open;
	next(p);
	if (p->tok.type == T_LPAREN) {
		next(p);
		params(p, f);
	} else {
		f->simple = true;
		f->length = f->nparams = 1;
		name = p->tok.v;
		var_add(p, p->scope, name, V_PARAM, 0);
		f->params = ref(p, name, p->tok.from);
		f->params->flags |= F_INIT;
		next(p);
	}
	if (f->arrow) {
		need(p, T_ARROW);
		if (p->tok.type != T_LBRACE) {
			f->value = assignment(p);
			f->to = p->last;
			return;
		}
	}
	body(p, f);
	if (k->own_name && js_var_find(f->scope, k->name) == NULL)
		var_add(p, f->scope, k->name, V_SELF, 0);
}

/* as_function: the text is a single function, for the one who asked. */
static void
parse(js *J, struct js_tree *t, struct js_source *s, bool module_,
    int as_function, const struct js_code *around, const struct js_code *later)
{
	struct parse *p = xcalloc(1, sizeof(*p));
	bool was = J->collecting;
	jmp_buf here;

	memset(t, 0, sizeof(*t));
	t->J = J;
	t->source = s;
	p->J = J;
	p->t = t;
	p->text = p->p = s->text;
	p->end = s->text + s->n;
	p->module = p->strict = module_;
	p->soon = UINT32_MAX;
	if (!in_name['z'])
		for (int i = 0; i < 128; i++)
			in_name[i] = is_alpha(i) || is_digit(i) || i == '_' ||
			    i == '$';
	p->eager = around != NULL;
	p->fail = &here;
	J->collecting = true;		/* the tree isn't searched for values */
	if (_setjmp(here) != 0) {
		char error[260];
		struct js_source *src = s;
		int line, column;
		jsv e;

		js_source_pos(src, p->error_at, &line, &column);
		memcpy(error, p->error, sizeof(p->error));
		free(p->refs);
		free(p->memo);
		free(p->names);
		free(p->free);
		free(p);
		free(t->mod.imports);
		free(t->mod.exports);
		free(t->mod.asks);
		free(t->mod.later);
		arena_free(&t->arena);
		arena_free(&t->stays);
		J->collecting = was;
		e = js_error_make(J, P_SYNTAX_ERROR, error);
		{
			struct buf b = { 0 };

			buf_printf(&b, "SyntaxError: %s\n    at %s:%d:%d",
			    error, src->name, line, column);
			js_stack_text(J, &b);
			js_put_text(J, e, "stack", js_text_buf(J, &b));
		}
		js_throw(J, e);
	}
	if (later != NULL) {
		once_more(p, later);
		goto done;
	}
	p->fn = t->fn = arena_get(&t->arena, sizeof(*t->fn));
	p->fn->script = !module_;
	p->fn->module = p->fn->async = module_;
	p->fn->simple = true;
	p->fn->strict = module_;
	p->fn->name = JS_UNDEF;
	p->fn->to = (uint32_t)s->n;
	if (around != NULL)
		eval_around(p, around);
	p->fn->scope = scope_push(p, SC_FN);
	next(p);
	if (module_)
		module(p);
	else if (as_function) {
		struct node *n = node(p, N_EXPR, 0);

		p->soon = p->tok.from;
		n->a = assignment(p);
		if (p->tok.type != T_EOF || n->a->type != N_FN)
			unexpected(p);
		p->fn->body = n;
	} else
		statements(p, &p->fn->body, T_EOF);
	if (around != NULL)
		eval_vars(p);
done:
	resolve(p);
	J->collecting = was;
	free(p->refs);
	free(p->memo);
	free(p->names);
	free(p->free);
	free(p);
}

void
js_parse(js *J, struct js_tree *t, struct js_source *s, bool module_,
    int as_function, const struct js_code *around)
{
	s->module = module_;
	parse(J, t, s, module_, as_function, around, NULL);
}

void
js_parse_later(js *J, struct js_tree *t, const struct js_code *k)
{
	parse(J, t, k->source, k->source->module, 0, NULL, k);
}
