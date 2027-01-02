/* SPDX-License-Identifier: 0BSD */
/* What the language does with its values, and the machine that runs it */
#include <stdio.h>
#include <stdlib.h>

#include "jsint.h"

/* ---- Errors ---- */

void
js_throw(js *J, jsv v)
{
	J->error = v;
	if (J->trap == NULL) {
		fprintf(stderr, "bryBrowser: nobody waits for an error of a "
		    "script\n");
		abort();
	}
	_longjmp(J->trap->jump, 1);
}

void
js_stack_text(js *J, struct buf *b)
{
	struct js_frame *f;
	int n = 0;

	for (f = J->frame; f != NULL && n < 20; f = f->outer, n++) {
		int line, column;

		js_code_pos(f->code, (uint32_t)(f->pc - f->code->ins), &line,
		    &column);
		buf_str(b, "\n    at ");
		if (js_is_str(f->code->name) && js_len(f->code->name) > 0) {
			js_buf_str(J, b, f->code->name);
			buf_printf(b, " (%s:%d:%d)", f->code->source->name,
			    line, column);
		} else
			buf_printf(b, "%s:%d:%d", f->code->source->name, line,
			    column);
	}
}

static const char *const error_names[] = { "Error", "TypeError", "RangeError",
	"SyntaxError", "ReferenceError", "EvalError", "URIError",
	"AggregateError" };

jsv
js_error_make(js *J, enum proto kind, const char *text)
{
	struct js_obj *o = js_obj_make(J, OBJ_ERROR, sizeof(*o),
	    J->protos[kind]);
	struct buf b = { 0 };

	js_add(J, o, NAME(message), js_text(J, text), PW | PC);
	buf_printf(&b, "%s: %s", error_names[kind - P_ERROR], text);
	js_stack_text(J, &b);
	js_add(J, o, NAME(stack), js_text_buf(J, &b), PW | PC);
	return js_from_obj(o);
}

void
js_fail(js *J, enum proto kind, const char *fmt, ...)
{
	char text[400];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(text, sizeof(text), fmt, ap);
	va_end(ap);
	/* Don't cut a character in half. */
	if (strlen(text) == sizeof(text) - 1) {
		size_t n = sizeof(text) - 1;

		while (n > 0 && (text[n - 1] & 0xc0) == 0x80)
			n--;
		text[n > 0 ? n - 1 : 0] = '\0';
	}
	js_throw(J, js_error_make(J, kind, text));
}

void
js_out_of_memory(js *J)
{
	bool was = J->collecting;

	J->collecting = false;
	J->fatal = true;
	(void)was;
	js_throw(J, JS_NULL);
}

/* Now and then: has it taken too long? And is there still room to go deeper? */
void
js_tick(js *J)
{
	if ((++J->ticks & 1023) == 0 && J->until != 0 && now_ms() >
	    J->until) {
		J->until = 0;
		J->fatal = true;
		js_throw(J, JS_UNDEF);
	}
}

void
js_deep(js *J)
{
	const char *p = __builtin_frame_address(0);

	if (J->c_stack - p > (ptrdiff_t)J->c_most)
		js_fail(J, P_RANGE_ERROR, "Maximum call stack size exceeded");
}

bool
js_try(js *J, jsv (*f)(js *J, void *with), void *with, jsv *result,
    jsv *error)
{
	struct js_trap t;
	jsv v;

	if (JS_CATCH(J, t)) {
		js_caught(J, &t);
		if (error != NULL)
			*error = J->error;
		return false;
	}
	v = f(J, with);
	js_caught(J, &t);
	if (result != NULL)
		*result = v;
	return true;
}

/* ---- Turning one into another ---- */

bool
js_truth(js *J, jsv v)
{
	(void)J;
	if (js_is_num(v)) {
		double d = js_double(v);

		return d != 0 && d == d;
	}
	if (js_is_str(v))
		return js_len(v) > 0;
	if (js_is_big(v))
		return !js_big_zero(v);
	return v != JS_UNDEF && v != JS_NULL && v != JS_FALSE && v != JS_HOLE;
}

bool
js_blank(unsigned c)
{
	return c == ' ' || (c >= 9 && c <= 13) || c == 0xa0 || c == 0xfeff ||
	    c == 0x1680 || (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c ==
	    0x2029 || c == 0x202f || c == 0x205f || c == 0x3000;
}

double
js_text_num(js *J, jsv v)
{
	const struct js_str *s = js_flat(J, v);
	uint32_t i = 0, n = s->c.len, k;
	char few[64], *p = few, *end;
	double d = 0;
	int base = 0;

	while (i < n && js_blank(js_unit_at(s, i)))
		i++;
	while (n > i && js_blank(js_unit_at(s, n - 1)))
		n--;
	if (i == n)
		return 0;
	n -= i;
	/* Short ones that are only digits */
	if (n < 16) {
		for (k = 0; k < n && is_digit((int)js_unit_at(s, i + k)); k++)
			d = d * 10 + (int)js_unit_at(s, i + k) - '0';
		if (k == n)
			return d;
	}
	if (n >= sizeof(few))
		p = js_bytes(J, n + 1);
	for (k = 0; k < n; k++) {
		unsigned c = js_unit_at(s, i + k);

		if (c >= 128)
			return NAN;
		p[k] = (char)c;
	}
	p[n] = '\0';
	if (p[0] == '0' && n > 2)
		base = lower(p[1]) == 'x' ? 16 : lower(p[1]) == 'o' ? 8 :
		    lower(p[1]) == 'b' ? 2 : 0;
	if (base != 0) {
		for (k = 2; k < n; k++)
			if (hex_digit(p[k]) < 0 || hex_digit(p[k]) >= base)
				return NAN;
		if (n < 14) {
			for (d = 0, k = 2; k < n; k++)
				d = d * base + hex_digit(p[k]);
			return d;
		}
		return js_big_num(js_big_read(J, p + 2, n - 2, base));
	}
	k = p[0] == '+' || p[0] == '-';
	if (strcmp(p + k, "Infinity") == 0)
		return p[0] == '-' ? -INFINITY : INFINITY;
	/* strtod knows more than is allowed here. */
	for (; k < n; k++)
		if (!is_digit(p[k]) && p[k] != '.' && lower(p[k]) != 'e' &&
		    !((p[k] == '+' || p[k] == '-') && lower(p[k - 1]) == 'e'))
			return NAN;
	k = p[0] == '+' || p[0] == '-';
	if (!is_digit(p[k]) && !(p[k] == '.' && is_digit(p[k + 1])))
		return NAN;
	d = js_strtod(p, &end);
	return *end == '\0' ? d : NAN;
}

jsv
js_to_prim(js *J, jsv v, const char *hint)
{
	jsv f, r;
	int i;

	if (!js_is_obj(v))
		return v;
	f = js_get(J, v, SYM(toPrimitive));
	if (!js_is_none(f)) {
		jsv a = js_text(J, hint);

		if (!js_calls(f))
			js_type_error(J, "Symbol.toPrimitive is not a "
			    "function");
		r = js_call(J, f, v, 1, &a);
		if (js_is_obj(r))
			js_type_error(J, "Cannot convert object to primitive "
			    "value");
		return r;
	}
	for (i = 0; i < 2; i++) {
		f = js_get(J, v, (i == 0) == (hint[0] == 's') ?
		    NAME(toString) : NAME(valueOf));
		if (js_calls(f)) {
			r = js_call(J, f, v, 0, NULL);
			if (!js_is_obj(r))
				return r;
		}
	}
	js_type_error(J, "Cannot convert object to primitive value");
}

double
js_to_num(js *J, jsv v)
{
	if (js_is_num(v))
		return js_double(v);
	if (js_is_str(v))
		return js_text_num(J, v);
	if (js_is_obj(v))
		return js_to_num(J, js_to_prim(J, v, "number"));
	if (js_is_sym(v))
		js_type_error(J, "Cannot convert a Symbol value to a number");
	if (js_is_big(v))
		js_type_error(J, "Cannot convert a BigInt value to a number");
	return v == JS_TRUE ? 1 : v == JS_FALSE || v == JS_NULL ? 0 : NAN;
}

jsv
js_to_numeric(js *J, jsv v)
{
	if (js_is_num(v))
		return v;
	v = js_to_prim(J, v, "number");
	return js_is_big(v) ? v : js_num(js_to_num(J, v));
}

double
js_to_int(js *J, jsv v)
{
	double d = js_to_num(J, v);

	return d != d ? 0 : trunc(d) + 0.0;
}

static int32_t
int_of(double d)
{
	int32_t i;

	if (d >= -2147483648.0 && d <= 2147483647.0) {
		i = (int32_t)d;
		return i;
	}
	if (!isfinite(d))
		return 0;
	d = fmod(trunc(d), 4294967296.0);
	if (d < 0)
		d += 4294967296.0;
	return (int32_t)(uint32_t)d;
}

int32_t
js_to_i32(js *J, jsv v)
{
	return int_of(js_is_num(v) ? js_double(v) : js_to_num(J, v));
}

/* An argument that may count from the end: slice(-2) */
double
js_index_arg(js *J, jsv v, double len, double none)
{
	double d;

	if (v == JS_UNDEF)
		return none;
	d = js_to_int(J, v);
	if (d < 0)
		return d + len > 0 ? d + len : 0;
	return d < len ? d : len;
}

static const double tens[] = { 1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9,
	1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21,
	1e22 };

/* With few digits, both parts are exact, and so it's rounded only once. */
double
js_strtod(const char *s, char **end)
{
	const char *p = s;
	uint64_t v = 0;
	int n = 0, e = 0, x = 0;
	bool minus = *p == '-', less, any = false;
	double d;

	if (*p == '-' || *p == '+')
		p++;
	for (; is_digit(*p); p++, any = true)
		if (v != 0 || *p != '0') {
			if (++n > 18)
				return strtod(s, end);
			v = v * 10 + (uint64_t)(*p - '0');
		}
	if (*p == '.')
		for (p++; is_digit(*p); p++, any = true) {
			if (v != 0 || *p != '0')
				n++;
			if (n > 18)
				return strtod(s, end);
			v = v * 10 + (uint64_t)(*p - '0');
			e--;
		}
	if (!any)
		return strtod(s, end);
	if (lower(*p) == 'e') {
		less = p[1] == '-';
		p += p[1] == '-' || p[1] == '+' ? 2 : 1;
		if (!is_digit(*p))
			return strtod(s, end);
		for (; is_digit(*p); p++)
			if (x < 10000)
				x = x * 10 + *p - '0';
		e += less ? -x : x;
	}
	if (v > (uint64_t)1 << 53 || (v != 0 && (e > 22 || e < -22)))
		return strtod(s, end);
	d = (double)v;
	if (v != 0)
		d = e < 0 ? d / tens[-e] : d * tens[e];
	if (end != NULL)
		*end = (char *)p;
	return minus ? -d : d;
}

static char *
digits_say(char *p, uint64_t v, int least)
{
	char back[24];
	int n = 0;

	while (v > 0 || n < least) {
		back[n++] = (char)('0' + v % 10);
		v /= 10;
	}
	while (n > 0)
		*p++ = back[--n];
	return p;
}

/* The shortest digits that are still the same number, the way JavaScript wants
 * them */
char *
js_num_text(double d, char out[40])
{
	char digits[40], *p = out;
	int n, e, i, precision;

	if (d != d)
		return strcpy(out, "NaN");
	if (d == 0)
		return strcpy(out, "0");
	if (isinf(d))
		return strcpy(out, d < 0 ? "-Infinity" : "Infinity");
	if (fabs(d) < 1e15 && d == (double)(int64_t)d) {
		if (d < 0)
			*p++ = '-';
		*digits_say(p, (uint64_t)fabs(d), 1) = '\0';
		return out;
	}
	/* Most have only few digits. With up to 15, no two are the same number,
	 * so the first that fits is right. */
	if (fabs(d) >= 1e-6 && fabs(d) < 1e15)
		for (i = 1; i < 21; i++) {
			double x = floor(fabs(d) * tens[i] + 0.5);

			if (x >= 1e15)
				break;
			if (x / tens[i] != fabs(d))
				continue;
			if (d < 0)
				*p++ = '-';
			x = floor(fabs(d));
			p = digits_say(p, (uint64_t)x, 1);
			*p++ = '.';
			x = floor(fabs(d) * tens[i] + 0.5) - x * tens[i];
			*digits_say(p, (uint64_t)x, i) = '\0';
			return out;
		}
	/* The very smallest have fewer digits to tell them apart. */
	for (precision = fabs(d) < 2.3e-308 ? 0 : 14; precision < 17;
	    precision++) {
		snprintf(digits, sizeof(digits), "%.*e", precision, d);
		if (precision == 16 || strtod(digits, NULL) == d)
			break;
	}
	i = 0;
	if (digits[0] == '-') {
		*p++ = '-';
		i = 1;
	}
	e = atoi(strchr(digits, 'e') + 1);
	/* Only the digits, without zeros at the end */
	n = 0;
	for (; digits[i] != 'e'; i++)
		if (is_digit(digits[i]))
			digits[n++] = digits[i];
	while (n > 1 && digits[n - 1] == '0')
		n--;
	digits[n] = '\0';
	if (e >= 21 || e < -6) {
		*p++ = digits[0];
		if (n > 1) {
			*p++ = '.';
			memcpy(p, digits + 1, (size_t)n - 1);
			p += n - 1;
		}
		sprintf(p, "e%c%d", e < 0 ? '-' : '+', abs(e));
	} else if (e < 0) {
		*p++ = '0';
		*p++ = '.';
		for (i = -1; i > e; i--)
			*p++ = '0';
		memcpy(p, digits, (size_t)n + 1);
	} else {
		for (i = 0; i <= e || i < n; i++) {
			if (i == e + 1)
				*p++ = '.';
			*p++ = i < n ? digits[i] : '0';
		}
		*p = '\0';
	}
	return out;
}

jsv
js_num_str(js *J, double d)
{
	char text[40];

	if (d >= 0 && d < 10 && d == (int)d)
		return J->letters['0' + (int)d];
	return js_text(J, js_num_text(d, text));
}

jsv
js_to_str(js *J, jsv v)
{
	if (js_is_str(v))
		return v;
	if (js_is_num(v))
		return js_num_str(J, js_double(v));
	switch (JS_TAG(v)) {
	case JT_OBJ:
		return js_to_str(J, js_to_prim(J, v, "string"));
	case JT_SYM:
		js_type_error(J, "Cannot convert a Symbol value to a string");
	case JT_BIG:
		return js_big_text(J, v, 10);
	default:
		return v == JS_UNDEF ? NAME(undefined) : J->words[v == JS_NULL
		    ? K_null : v == JS_TRUE ? K_true : K_false];
	}
}

struct js_obj *
js_to_obj(js *J, jsv v)
{
	static const uint8_t kinds[][2] = {
		[JT_STR - JT_WORD] = { OBJ_STR, P_STRING },
		[JT_SYM - JT_WORD] = { OBJ_SYM, P_SYMBOL },
		[JT_BIG - JT_WORD] = { OBJ_BIG, P_BIGINT },
	};
	const uint8_t *k;
	struct js_wrap *w;
	static const uint8_t num[2] = { OBJ_NUM, P_NUMBER }, boolean[2] = {
	    OBJ_BOOL, P_BOOLEAN };

	if (js_is_obj(v))
		return js_obj(v);
	if (js_is_none(v))
		js_type_error(J, "Cannot convert undefined or null to "
		    "object");
	k = js_is_num(v) ? num : js_is_bool(v) ? boolean : kinds[JS_TAG(v) -
	    JT_WORD];
	w = js_obj_make(J, (enum obj_class)k[0], sizeof(*w), J->protos[k[1]]);
	w->v = v;
	if (k[0] == OBJ_STR)
		w->c.flags |= OBJ_ODD;
	return (struct js_obj *)w;
}

/* A string that's a number from 0 up to 4294967294, as it would be written */
static bool
index_of(const struct js_str *s, uint32_t *out)
{
	uint64_t n = 0;
	uint32_t i, c;

	if (s->c.len == 0 || s->c.len > 10)
		return false;
	c = js_unit_at(s, 0);
	if (c < '0' || c > '9' || (c == '0' && s->c.len > 1))
		return false;
	for (i = 0; i < s->c.len; i++) {
		c = js_unit_at(s, i);
		if (c < '0' || c > '9')
			return false;
		n = n * 10 + (c - '0');
	}
	*out = (uint32_t)n;
	return n < 4294967295u;
}

/* Names of properties are atoms, symbols, or numbers for arrays. */
jsv
js_key(js *J, jsv v)
{
	uint32_t i;

	if (js_is_num(v)) {
		double d = js_double(v);

		if (d >= 0 && d < 4294967295.0 && d == (double)(uint32_t)d)
			return js_num((double)(uint32_t)d);
		return js_atom(J, js_num_str(J, d));
	}
	if (js_is_sym(v))
		return v;
	if (!js_is_str(v)) {
		v = js_to_prim(J, v, "string");
		if (!js_is_str(v))
			return js_is_sym(v) || js_is_num(v) ? js_key(J, v) :
			    js_key(J, js_to_str(J, v));
	}
	return index_of(js_flat(J, v), &i) ? js_num(i) : js_atom(J, v);
}

jsv
js_key_str(js *J, jsv key)
{
	return js_is_num(key) ? js_num_str(J, js_double(key)) : key;
}

/* A short word on what it is, for messages */
const char *
js_say(js *J, jsv v)
{
	struct buf b = { 0 };
	jsv s;

	if (js_is_str(v)) {
		buf_char(&b, '"');
		js_buf_str(J, &b, js_part(J, v, 0, 50));
		buf_char(&b, '"');
	} else if (js_is_sym(v)) {
		struct js_sym *y = js_ptr(v);

		if (!y->c.more)
			buf_str(&b, "Symbol(");
		if (js_is_str(y->text))
			js_buf_str(J, &b, y->text);
		if (!y->c.more)
			buf_char(&b, ')');
	} else if (js_is_obj(v)) {
		if (js_calls(v)) {
			struct js_obj *o = js_obj(v);
			int i = js_find(J, o, NAME(name));

			buf_str(&b, "function ");
			if (i >= 0 && js_is_str(o->slot[i]))
				js_buf_str(J, &b, o->slot[i]);
		} else
			buf_str(&b, js_class(js_ptr(v)) == OBJ_ARRAY ?
			    "[object Array]" : "#<Object>");
	} else
		js_buf_str(J, &b, js_to_str(J, v));
	s = js_text_buf(J, &b);
	return js_utf8(J, s, NULL);
}

static const char *
say_key(js *J, jsv key)
{
	return js_is_str(key) ? js_utf8(J, key, NULL) : js_say(J, key);
}

/* ---- Comparing ---- */

bool
js_same(js *J, jsv a, jsv b)
{
	if (js_is_num(a) && js_is_num(b))
		return js_double(a) == js_double(b);
	if (a == b)
		return true;
	if (js_is_str(a) && js_is_str(b))
		return js_same_text(J, a, b);
	return js_is_big(a) && js_is_big(b) && js_big_compare(a, b) == 0;
}

bool
js_same_value(js *J, jsv a, jsv b, bool zero)
{
	if (js_is_num(a) && js_is_num(b)) {
		double x = js_double(a), y = js_double(b);

		if (x != x)
			return y != y;
		return x == y && (zero || x != 0 || signbit(x) == signbit(y));
	}
	return js_same(J, a, b);
}

bool
js_equal(js *J, jsv a, jsv b)
{
	for (;;) {
		if (js_is_num(a) && js_is_num(b))
			return js_double(a) == js_double(b);
		if (js_is_none(a) || js_is_none(b))
			return js_is_none(a) && js_is_none(b);
		if (JS_TAG(a) == JS_TAG(b) && !js_is_num(a) && !js_is_num(b))
			return js_same(J, a, b);
		if (js_is_bool(a))
			a = js_num(a == JS_TRUE);
		else if (js_is_bool(b))
			b = js_num(b == JS_TRUE);
		else if (js_is_obj(a))
			a = js_to_prim(J, a, "default");
		else if (js_is_obj(b))
			b = js_to_prim(J, b, "default");
		else if (js_is_sym(a) || js_is_sym(b))
			return false;
		else if (js_is_big(a) || js_is_big(b)) {
			jsv big = js_is_big(a) ? a : b, x = js_is_big(a) ? b :
			    a;

			if (js_is_str(x)) {
				x = js_big_of_text(J, x);
				return x != JS_UNDEF && js_big_compare(big,
				    x) == 0;
			}
			return js_big_compare_num(big, js_to_num(J, x)) == 0;
		} else
			return js_to_num(J, a) == js_to_num(J, b);
	}
}

/* -1, 0, 1, or 2 if they can't be compared */
static int
compare(js *J, jsv a, jsv b)
{
	double x, y;

	a = js_to_prim(J, a, "number");
	b = js_to_prim(J, b, "number");
	if (js_is_str(a) && js_is_str(b)) {
		int d = js_compare_text(J, a, b);

		return d < 0 ? -1 : d > 0;
	}
	if (js_is_big(a) || js_is_big(b)) {
		if (js_is_big(a) && js_is_big(b))
			return js_big_compare(a, b);
		if (js_is_str(a) || js_is_str(b)) {
			jsv s = js_big_of_text(J, js_is_str(a) ? a : b);

			if (s == JS_UNDEF)
				return 2;
			return js_is_str(a) ? js_big_compare(s, b) :
			    js_big_compare(a, s);
		}
		if (js_is_big(a))
			return js_big_compare_num(a, js_to_num(J, b));
		{
			int d = js_big_compare_num(b, js_to_num(J, a));

			return d == 2 ? 2 : -d;
		}
	}
	x = js_to_num(J, a);
	y = js_to_num(J, b);
	return x < y ? -1 : x > y ? 1 : x == y ? 0 : 2;
}

jsv
js_typeof(js *J, jsv v)
{
	if (js_is_num(v))
		return NAME(number);
	switch (JS_TAG(v)) {
	case JT_STR: return NAME(string);
	case JT_SYM: return NAME(symbol);
	case JT_BIG: return NAME(bigint);
	case JT_OBJ: return js_calls(v) ? J->words[K_function] : NAME(object);
	default: return v == JS_NULL ? NAME(object) : js_is_bool(v) ?
	    NAME(boolean) : NAME(undefined);
	}
}

/* ---- Properties ---- */

/* Is there something special about this name in this object? */
static bool
is_odd(js *J, const struct js_obj *o, jsv key)
{
	if ((o->c.flags & OBJ_ODD) == 0)
		return false;
	switch (js_class(o)) {
	case OBJ_ARRAY: case OBJ_STR:
		return js_is_num(key) || key == NAME(length);
	case OBJ_ARGS: case OBJ_TYPED:
		return js_is_num(key);
	default:
		return true;
	}
}

static jsv
proxy_trap(js *J, struct js_proxy *p, jsv name)
{
	jsv f;

	js_deep(J);
	js_tick(J);
	if (!js_is_obj(p->handler))
		js_type_error(J, "Cannot perform '%s' on a proxy that has "
		    "been revoked", js_utf8(J, name, NULL));
	f = js_get(J, p->handler, name);
	if (js_is_none(f))
		return JS_UNDEF;
	if (!js_calls(f))
		js_type_error(J, "%s is not a function", js_say(J, f));
	return f;
}

/* Only for numbers in arrays and the like. JS_HOLE: not there */
static jsv
element(js *J, struct js_obj *o, uint32_t i)
{
	int slot;

	switch (js_class(o)) {
	case OBJ_ARRAY: case OBJ_ARGS: {
		struct js_arr *a = (struct js_arr *)o;

		if (i < a->n && a->v[i] != JS_HOLE)
			return a->v[i];
		break;
	}
	case OBJ_TYPED: {
		struct js_typed *t = (struct js_typed *)o;

		return i < js_typed_n(t) ? js_typed_get(J, t, i) : JS_HOLE;
	}
	case OBJ_STR: {
		jsv s = ((struct js_wrap *)o)->v;

		if (i < js_len(s))
			return js_unit(J, js_unit_at(js_flat(J, s), i));
		break;
	}
	default:
		break;
	}
	if ((o->c.flags & OBJ_NUMBERED) == 0 || (slot = js_find(J, o, js_num(
	    i))) < 0 || (js_flags(o, slot) & PG))
		return JS_HOLE;
	return o->slot[slot];
}

struct js_obj *
js_proto(js *J, struct js_obj *o)
{
	if (js_class(o) == OBJ_PROXY) {
		struct js_proxy *p = (struct js_proxy *)o;
		jsv f = proxy_trap(J, p, NAME(getPrototypeOf)), r;

		if (f == JS_UNDEF)
			return js_proto(J, js_obj(p->target));
		r = js_call(J, f, p->handler, 1, &p->target);
		if (!js_is_obj(r) && r != JS_NULL)
			js_type_error(J, "'getPrototypeOf' on proxy: trap "
			    "returned neither object nor null");
		if ((js_obj(p->target)->c.flags & OBJ_FIXED) && js_proto(J,
		    js_obj(p->target)) != (r == JS_NULL ? NULL : js_obj(r)))
			js_type_error(J, "'getPrototypeOf' on proxy: proxy "
			    "target is non-extensible but the trap did not "
			    "return its actual prototype");
		return r == JS_NULL ? NULL : js_obj(r);
	}
	return o->shape->proto;
}

jsv
js_get_from(js *J, struct js_obj *o, jsv key, jsv self)
{
	int slot, steps = 0;
	jsv v;

	for (; o != NULL; o = o->shape->proto) {
		if (o->c.flags & OBJ_ODD) {
			switch (js_class(o)) {
			case OBJ_ARRAY:
				if (key == NAME(length))
					return js_num(((struct js_arr *)o)->
					    length);
				break;
			case OBJ_STR:
				if (key == NAME(length))
					return js_num(js_len(((struct js_wrap
					    *)o)->v));
				break;
			case OBJ_PROXY: {
				struct js_proxy *p = (struct js_proxy *)o;
				jsv f = proxy_trap(J, p, NAME(get)), a[3];
				struct js_desc d;

				if (f == JS_UNDEF)
					return js_get_from(J, js_obj(
					    p->target), key, self);
				a[0] = p->target;
				a[1] = js_key_str(J, key);
				a[2] = self;
				v = js_call(J, f, p->handler, 3, a);
				if (js_own(J, js_obj(p->target), key, &d) &&
				    !(d.flags & PC)) {
					if (d.flags & PG ? d.get == JS_UNDEF &&
					    v != JS_UNDEF : !(d.flags & PW) &&
					    !js_same_value(J, v, d.value,
					    false))
						js_type_error(J, "'get' on "
						    "proxy: property '%s' "
						    "can't be reported that "
						    "way", say_key(J, key));
				}
				return v;
			}
			case OBJ_HOST: case OBJ_MODULE: {
				struct js_host *h = (struct js_host *)o;

				if (h->cls != NULL && h->cls->get != NULL &&
				    (v = h->cls->get(J, o, key)) != JS_HOLE)
					return v;
				break;
			}
			default:
				break;
			}
			if (js_is_num(key)) {
				v = element(J, o, (uint32_t)js_double(key));
				if (v != JS_HOLE)
					return v;
				if (js_class(o) == OBJ_TYPED)
					return JS_UNDEF;
			}
		}
		if (js_is_num(key) && (o->c.flags & OBJ_NUMBERED) == 0)
			continue;
		slot = js_find(J, o, key);
		if (slot >= 0) {
			v = o->slot[slot];
			if ((js_flags(o, slot) & PG) == 0)
				return v;
			v = ((struct js_pair *)js_ptr(v))->get;
			return v == JS_UNDEF ? v : js_call(J, v, self, 0,
			    NULL);
		}
		if (++steps > 100000)
			break;
	}
	return JS_UNDEF;
}

/* What has the properties of a value that isn't an object */
static struct js_obj *
base_of(js *J, jsv v, jsv key)
{
	if (js_is_str(v))
		return J->protos[P_STRING];
	if (js_is_num(v))
		return J->protos[P_NUMBER];
	if (js_is_bool(v))
		return J->protos[P_BOOLEAN];
	if (js_is_sym(v))
		return J->protos[P_SYMBOL];
	if (js_is_big(v))
		return J->protos[P_BIGINT];
	js_type_error(J, "Cannot read properties of %s (reading '%s')", v ==
	    JS_NULL ? "null" : "undefined", say_key(J, key));
}

jsv
js_get(js *J, jsv of, jsv key)
{
	if (js_is_obj(of))
		return js_get_from(J, js_obj(of), key, of);
	if (js_is_str(of)) {
		if (key == NAME(length))
			return js_num(js_len(of));
		if (js_is_num(key)) {
			double d = js_double(key);

			if (d < js_len(of))
				return js_unit(J, js_unit_at(js_flat(J, of),
				    (uint32_t)d));
		}
	}
	return js_get_from(J, base_of(J, of, key), key, of);
}

jsv
js_get_text(js *J, jsv of, const char *name)
{
	return js_get(J, of, js_atom_text(J, name, strlen(name)));
}

/* A new element of an array. False if it's better kept as a property. */
static bool
array_put(js *J, struct js_arr *a, uint32_t i, jsv v)
{
	if (i < a->n) {
		a->v[i] = v;
		return true;
	}
	if (i > a->n + 1024 && i > a->n * 2)
		return false;
	if (i >= a->room) {
		uint32_t room = i < 4 ? 4 : i + i / 2 + 1;

		a->v = js_memory(J, a->v, (size_t)a->room * sizeof(jsv),
		    (size_t)room * sizeof(jsv));
		a->room = room;
	}
	while (a->n < i)
		a->v[a->n++] = JS_HOLE;
	a->v[a->n++] = v;
	if (a->n > a->length)
		a->length = a->n;
	return true;
}

/* A property that wasn't there before */
static bool
create(js *J, struct js_obj *o, jsv key, jsv v)
{
	if (o->c.flags & OBJ_FIXED)
		return false;
	if (js_is_num(key) && (js_class(o) == OBJ_ARRAY || js_class(o) ==
	    OBJ_ARGS)) {
		struct js_arr *a = (struct js_arr *)o;
		uint32_t i = (uint32_t)js_double(key);

		if (i >= a->length && js_class(o) == OBJ_ARRAY &&
		    (o->c.flags & OBJ_LENGTH_FIXED))
			return false;
		if (js_class(o) == OBJ_ARGS && a->n == 0)
			;	/* it's an ordinary one */
		else if (array_put(J, a, i, v))
			return true;
		if (i >= a->length)
			a->length = i + 1;
	}
	js_add(J, o, key, v, PW | PE | PC);
	return true;
}

/* arr.length = n */
static bool
length_set(js *J, struct js_arr *a, double d)
{
	uint32_t n = (uint32_t)d;

	if (!(d >= 0) || d != (double)n)
		js_fail(J, P_RANGE_ERROR, "Invalid array length");
	if (n == a->length)
		return true;
	if (a->c.flags & OBJ_LENGTH_FIXED)
		return false;
	if (n < a->length && (a->c.flags & OBJ_NUMBERED)) {
		struct js_obj *o = (struct js_obj *)a;
		uint32_t i, stop = n;

		/* One that can't be removed is where it ends. */
		for (i = 0; i < o->shape->n; i++) {
			struct js_prop *p = &o->shape->t->p[i];

			if (js_is_num(p->key) && js_double(p->key) >= stop &&
			    !(p->flags & PC))
				stop = (uint32_t)js_double(p->key) + 1;
		}
		for (i = o->shape->n; i-- > 0;) {
			struct js_prop *p = &o->shape->t->p[i];

			if (i < o->shape->n && js_is_num(p->key) && js_double(
			    p->key) >= stop)
				js_remove(J, o, (int)i);
		}
		if (stop > n) {
			a->length = stop;
			if (a->n > stop)
				a->n = stop;
			return false;
		}
	}
	if (a->n > n)
		a->n = n;
	a->length = n;
	return true;
}

/* The receiver isn't the one that has the property, or was asked. */
static bool
set_other(js *J, jsv self, jsv key, jsv v)
{
	struct js_desc d;

	if (!js_is_obj(self))
		return false;
	if (js_own(J, js_obj(self), key, &d)) {
		if ((d.flags & PG) || !(d.flags & PW))
			return false;
		d = (struct js_desc){ .value = v, .has = HAS_VALUE };
	} else
		d = (struct js_desc){ .value = v, .has = HAS_VALUE | PW | PE |
		    PC, .flags = PW | PE | PC };
	return js_define(J, js_obj(self), key, &d, false);
}

bool
js_set(js *J, struct js_obj *o, jsv key, jsv v, jsv self)
{
	struct js_obj *p;
	int slot;
	bool direct = self == js_from_obj(o);

	for (p = o; p != NULL; p = p->shape->proto) {
		if (p->c.flags & OBJ_ODD) {
			switch (js_class(p)) {
			case OBJ_ARRAY: case OBJ_ARGS: {
				struct js_arr *a = (struct js_arr *)p;

				if (key == NAME(length) && js_class(p) ==
				    OBJ_ARRAY) {
					double d;

					if (p != o || !direct)
						return !(p->c.flags &
						    OBJ_LENGTH_FIXED) &&
						    set_other(J, self, key, v);
					if (js_is_num(v))
						return length_set(J, a,
						    js_double(v));
					d = (double)(uint32_t)js_to_i32(J, v);
					if (d != js_to_num(J, v))
						d = -1;
					return length_set(J, a, d);
				}
				if (js_is_num(key)) {
					uint32_t i = (uint32_t)js_double(key);

					if (i < a->n && a->v[i] != JS_HOLE) {
						if (p != o || !direct)
							return set_other(J,
							    self, key, v);
						a->v[i] = v;
						return true;
					}
				}
				break;
			}
			case OBJ_TYPED:
				if (!js_is_num(key))
					break;
				if (p == o && direct) {
					js_typed_set(J, (struct js_typed *)p,
					    (size_t)js_double(key), v);
					return true;
				}
				if (js_double(key) >= js_typed_n(
				    (struct js_typed *)p))
					return true;
				return set_other(J, self, key, v);
			case OBJ_STR:
				if (key == NAME(length) || (js_is_num(key) &&
				    js_double(key) < js_len(((struct js_wrap
				    *)p)->v)))
					return false;
				break;
			case OBJ_PROXY: {
				struct js_proxy *x = (struct js_proxy *)p;
				jsv f = proxy_trap(J, x, NAME(set)), a[4];
				struct js_desc d;

				if (f == JS_UNDEF)
					return js_set(J, js_obj(x->target),
					    key, v, self);
				a[0] = x->target;
				a[1] = js_key_str(J, key);
				a[2] = v;
				a[3] = self;
				if (!js_truth(J, js_call(J, f, x->handler, 4,
				    a)))
					return false;
				if (js_own(J, js_obj(x->target), key, &d) &&
				    !(d.flags & PC) && (d.flags & PG ? d.set ==
				    JS_UNDEF : !(d.flags & PW) &&
				    !js_same_value(J, v, d.value, false)))
					js_type_error(J, "'set' on proxy: trap "
					    "returned truish for property "
					    "'%s' which can't be changed",
					    say_key(J, key));
				return true;
			}
			case OBJ_MODULE:
				return false;
			case OBJ_HOST: {
				struct js_host *h = (struct js_host *)p;

				if (p == o && h->cls != NULL && h->cls->set !=
				    NULL && h->cls->set(J, p, key, v))
					return true;
				break;
			}
			default:
				break;
			}
		}
		if (js_is_num(key) && (p->c.flags & OBJ_NUMBERED) == 0)
			continue;
		slot = js_find(J, p, key);
		if (slot >= 0) {
			uint32_t flags = js_flags(p, slot);

			if (flags & PG) {
				jsv f = ((struct js_pair *)js_ptr(
				    p->slot[slot]))->set;

				if (f == JS_UNDEF)
					return false;
				js_call(J, f, self, 1, &v);
				return true;
			}
			if (!(flags & PW))
				return false;
			if (p == o && direct) {
				p->slot[slot] = v;
				return true;
			}
			break;
		}
	}
	return direct ? create(J, o, key, v) : set_other(J, self, key, v);
}

void
js_put(js *J, jsv of, jsv key, jsv v)
{
	if (js_is_obj(of)) {
		if (!js_set(J, js_obj(of), key, v, of))
			js_type_error(J, "Cannot assign to read only property "
			    "'%s' of object '%s'", say_key(J, key), js_say(J,
			    of));
	} else if (js_is_none(of))
		js_type_error(J, "Cannot set properties of %s (setting '%s')",
		    of == JS_NULL ? "null" : "undefined", say_key(J, key));
	else if (!js_set(J, base_of(J, of, key), key, v, of))
		js_type_error(J, "Cannot create property '%s' on %s",
		    say_key(J, key), js_say(J, of));
}

void
js_put_text(js *J, jsv of, const char *name, jsv v)
{
	js_put(J, of, js_atom_text(J, name, strlen(name)), v);
}

static struct js_obj *
desc_obj(js *J, const struct js_desc *d)
{
	struct js_obj *o = js_obj_new(J, P_OBJECT);

	if (d->flags & PG) {
		js_add(J, o, NAME(get), d->get, PW | PE | PC);
		js_add(J, o, NAME(set), d->set, PW | PE | PC);
	} else {
		js_add(J, o, NAME(value), d->value, PW | PE | PC);
		js_add(J, o, NAME(writable), js_bool(d->flags & PW), PW | PE |
		    PC);
	}
	js_add(J, o, NAME(enumerable), js_bool(d->flags & PE), PW | PE | PC);
	js_add(J, o, NAME(configurable), js_bool(d->flags & PC), PW | PE |
	    PC);
	return o;
}

void
js_desc_read(js *J, jsv v, struct js_desc *d)
{
	struct { jsv name; uint32_t flag; } parts[] = {
	    { NAME(enumerable), PE }, { NAME(configurable), PC },
	    { NAME(value), HAS_VALUE }, { NAME(writable), PW },
	    { NAME(get), HAS_GET }, { NAME(set), HAS_SET } };
	int i;

	if (!js_is_obj(v))
		js_type_error(J, "Property description must be an object: %s",
		    js_say(J, v));
	memset(d, 0, sizeof(*d));
	d->value = d->get = d->set = JS_UNDEF;
	for (i = 0; i < COUNT(parts); i++) {
		jsv x;

		if (!js_has(J, js_obj(v), parts[i].name))
			continue;
		x = js_get(J, v, parts[i].name);
		d->has |= parts[i].flag;
		if (parts[i].flag < HAS_VALUE) {
			if (js_truth(J, x))
				d->flags |= parts[i].flag;
		} else if (parts[i].flag == HAS_VALUE)
			d->value = x;
		else {
			if (x != JS_UNDEF && !js_calls(x))
				js_type_error(J, "%s must be a function: %s",
				    parts[i].flag == HAS_GET ? "Getter" :
				    "Setter", js_say(J, x));
			*(parts[i].flag == HAS_GET ? &d->get : &d->set) = x;
			d->flags |= PG;
		}
	}
	if ((d->flags & PG) && (d->has & (HAS_VALUE | PW)))
		js_type_error(J, "Invalid property descriptor. Cannot both "
		    "specify accessors and a value or writable attribute");
}

jsv
js_desc_obj(js *J, const struct js_desc *d)
{
	return js_from_obj(desc_obj(J, d));
}

/* What it has itself under this name */
bool
js_own(js *J, struct js_obj *o, jsv key, struct js_desc *d)
{
	int slot;
	jsv v;

	memset(d, 0, sizeof(*d));
	d->value = d->get = d->set = JS_UNDEF;
	d->flags = PW | PE | PC;
	if (o->c.flags & OBJ_ODD) {
		switch (js_class(o)) {
		case OBJ_ARRAY:
			if (key == NAME(length)) {
				d->value = js_num(((struct js_arr *)o)->
				    length);
				d->flags = o->c.flags & OBJ_LENGTH_FIXED ? 0 :
				    PW;
				return true;
			}
			break;
		case OBJ_STR:
			if (key == NAME(length)) {
				d->value = js_num(js_len(((struct js_wrap *)o)
				    ->v));
				d->flags = 0;
				return true;
			}
			break;
		case OBJ_PROXY: {
			struct js_proxy *p = (struct js_proxy *)o;
			jsv f = proxy_trap(J, p,
			    NAME(getOwnPropertyDescriptor)), a[2], r;
			struct js_desc t;
			bool has;

			if (f == JS_UNDEF)
				return js_own(J, js_obj(p->target), key, d);
			a[0] = p->target;
			a[1] = js_key_str(J, key);
			r = js_call(J, f, p->handler, 2, a);
			if (!js_is_obj(r) && r != JS_UNDEF)
				js_type_error(J, "'getOwnPropertyDescriptor' "
				    "on proxy: trap returned neither object "
				    "nor undefined for property '%s'",
				    say_key(J, key));
			has = js_own(J, js_obj(p->target), key, &t);
			if (r == JS_UNDEF) {
				if (has && (!(t.flags & PC) || (js_obj(
				    p->target)->c.flags & OBJ_FIXED)))
					js_type_error(J, "'getOwnProperty"
					    "Descriptor' on proxy: trap "
					    "returned undefined for property "
					    "'%s' which has to be there",
					    say_key(J, key));
				return false;
			}
			js_desc_read(J, r, d);
			if (!(d->flags & PC) && (!has || (t.flags & PC)))
				js_type_error(J, "'getOwnPropertyDescriptor' "
				    "on proxy: trap reported "
				    "non-configurability for property '%s'",
				    say_key(J, key));
			if (!has && (js_obj(p->target)->c.flags & OBJ_FIXED))
				js_type_error(J, "'getOwnPropertyDescriptor' "
				    "on proxy: property '%s' can't be there",
				    say_key(J, key));
			return true;
		}
		case OBJ_HOST: case OBJ_MODULE: {
			struct js_host *h = (struct js_host *)o;

			if (h->cls != NULL && h->cls->get != NULL && (v =
			    h->cls->get(J, o, key)) != JS_HOLE) {
				d->value = v;
				if (js_class(o) == OBJ_MODULE)
					d->flags = js_is_sym(key) ? 0 : PW |
					    PE;
				return true;
			}
			break;
		}
		default:
			break;
		}
		if (js_is_num(key) && (v = element(J, o, (uint32_t)js_double(
		    key))) != JS_HOLE) {
			if ((js_class(o) == OBJ_ARRAY || js_class(o) ==
			    OBJ_ARGS) && js_double(key) >= ((struct js_arr *)
			    o)->n)
				goto table;
			d->value = v;
			if (js_class(o) == OBJ_STR)
				d->flags = PE;
			return true;
		}
		if (js_class(o) == OBJ_TYPED && js_is_num(key))
			return false;
	}
table:
	slot = js_find(J, o, key);
	if (slot < 0)
		return false;
	d->flags = js_flags(o, slot);
	if (d->flags & PG) {
		struct js_pair *p = js_ptr(o->slot[slot]);

		d->get = p->get;
		d->set = p->set;
	} else
		d->value = o->slot[slot];
	return true;
}

/* Elements of arrays that aren't like all others go to the properties. */
static void
array_to_props(js *J, struct js_arr *a)
{
	uint32_t i, n = a->n;

	a->n = 0;
	for (i = 0; i < n; i++)
		if (a->v[i] != JS_HOLE)
			js_add(J, (struct js_obj *)a, js_num(i), a->v[i],
			    PW | PE | PC);
}

static bool
refuse(js *J, jsv key, bool throws)
{
	if (throws)
		js_type_error(J, "Cannot redefine property: %s", say_key(J,
		    key));
	return false;
}

static jsv
pair_make(js *J, jsv get, jsv set)
{
	struct js_pair *p = js_cell(J, CELL_PAIR, sizeof(*p));

	p->get = get;
	p->set = set;
	return js_of(JT_CELL, p);
}

bool
js_define(js *J, struct js_obj *o, jsv key, struct js_desc *d, bool throws)
{
	struct js_desc was;
	uint32_t flags;
	bool there, accessor = (d->has & (HAS_GET | HAS_SET)) != 0, data =
	    (d->has & (HAS_VALUE | PW)) != 0;
	int slot;
	jsv v;

	if (js_class(o) == OBJ_PROXY) {
		struct js_proxy *p = (struct js_proxy *)o;
		jsv f = proxy_trap(J, p, NAME(defineProperty)), a[3];
		struct js_obj *t = js_obj_new(J, P_OBJECT);

		if (f == JS_UNDEF)
			return js_define(J, js_obj(p->target), key, d, throws);
		if (d->has & HAS_VALUE)
			js_add(J, t, NAME(value), d->value, PW | PE | PC);
		if (d->has & PW)
			js_add(J, t, NAME(writable), js_bool(d->flags & PW),
			    PW | PE | PC);
		if (d->has & HAS_GET)
			js_add(J, t, NAME(get), d->get, PW | PE | PC);
		if (d->has & HAS_SET)
			js_add(J, t, NAME(set), d->set, PW | PE | PC);
		if (d->has & PE)
			js_add(J, t, NAME(enumerable), js_bool(d->flags & PE),
			    PW | PE | PC);
		if (d->has & PC)
			js_add(J, t, NAME(configurable), js_bool(d->flags &
			    PC), PW | PE | PC);
		a[0] = p->target;
		a[1] = js_key_str(J, key);
		a[2] = js_from_obj(t);
		if (!js_truth(J, js_call(J, f, p->handler, 3, a))) {
			if (throws)
				js_type_error(J, "'defineProperty' on proxy: "
				    "trap returned falsish for property '%s'",
				    say_key(J, key));
			return false;
		}
		there = js_own(J, js_obj(p->target), key, &was);
		if (!there && ((js_obj(p->target)->c.flags & OBJ_FIXED) ||
		    ((d->has & PC) && !(d->flags & PC))))
			js_type_error(J, "'defineProperty' on proxy: trap "
			    "returned truish for adding property '%s'",
			    say_key(J, key));
		return true;
	}
	if (js_class(o) == OBJ_HOST && (o->c.flags & OBJ_ODD) && (d->has &
	    HAS_VALUE) && ((struct js_host *)o)->cls->set != NULL &&
	    ((struct js_host *)o)->cls->set(J, o, key, d->value))
		return true;
	if (js_class(o) == OBJ_TYPED && js_is_num(key)) {
		if (js_double(key) >= js_typed_n((struct js_typed *)o) ||
		    accessor || ((d->has & PC) && !(d->flags & PC)) || ((d->has
		    & PE) && !(d->flags & PE)) || ((d->has & PW) && !(d->flags
		    & PW)))
			return refuse(J, key, throws);
		if (d->has & HAS_VALUE)
			js_typed_set(J, (struct js_typed *)o, (size_t)
			    js_double(key), d->value);
		return true;
	}
	if (js_class(o) == OBJ_ARRAY && key == NAME(length)) {
		struct js_arr *a = (struct js_arr *)o;
		bool fine = true;
		double n = 0;

		if (d->has & HAS_VALUE) {
			n = (double)(uint32_t)js_to_i32(J, d->value);
			if (n != js_to_num(J, d->value))
				js_fail(J, P_RANGE_ERROR, "Invalid array "
				    "length");
		}
		if (accessor || ((d->has & PC) && (d->flags & PC)) || ((d->has
		    & PE) && (d->flags & PE)))
			return refuse(J, key, throws);
		if (d->has & HAS_VALUE)
			fine = length_set(J, a, n);
		if ((d->has & PW) && (d->flags & PW) && (o->c.flags &
		    OBJ_LENGTH_FIXED))
			return refuse(J, key, throws);
		if ((d->has & PW) && !(d->flags & PW))
			o->c.flags |= OBJ_LENGTH_FIXED;
		return fine || refuse(J, key, throws);
	}
	there = js_own(J, o, key, &was);
	if (!there) {
		if ((o->c.flags & OBJ_FIXED) || js_class(o) == OBJ_MODULE) {
			if (throws)
				js_type_error(J, "Cannot define property %s, "
				    "object is not extensible", say_key(J,
				    key));
			return false;
		}
		flags = d->flags & (PW | PE | PC);
		if (!accessor && flags == (PW | PE | PC) && js_is_num(key)) {
			if (create(J, o, key, d->value))
				return true;
			return refuse(J, key, throws);
		}
		if (js_is_num(key) && js_class(o) == OBJ_ARRAY) {
			struct js_arr *a = (struct js_arr *)o;
			double i = js_double(key);

			if (i >= a->length) {
				if (o->c.flags & OBJ_LENGTH_FIXED)
					return refuse(J, key, throws);
				a->length = (uint32_t)i + 1;
			}
			array_to_props(J, a);
		}
		if (accessor)
			js_add(J, o, key, pair_make(J, d->has & HAS_GET ?
			    d->get : JS_UNDEF, d->has & HAS_SET ? d->set :
			    JS_UNDEF), (flags & (PE | PC)) | PG);
		else
			js_add(J, o, key, d->value, flags);
		return true;
	}
	if (!(was.flags & PC)) {
		if ((d->has & d->flags & PC) || ((d->has & PE) && (d->flags &
		    PE) != (was.flags & PE)))
			return refuse(J, key, throws);
		if (was.flags & PG) {
			if (data || ((d->has & HAS_GET) && d->get != was.get)
			    || ((d->has & HAS_SET) && d->set != was.set))
				return refuse(J, key, throws);
		} else if (accessor)
			return refuse(J, key, throws);
		else if (!(was.flags & PW) && ((d->has & d->flags & PW) ||
		    ((d->has & HAS_VALUE) && !js_same_value(J, d->value,
		    was.value, false))))
			return refuse(J, key, throws);
	}
	if (js_class(o) == OBJ_MODULE || (js_class(o) == OBJ_STR &&
	    js_find(J, o, key) < 0))
		return true;
	flags = was.flags & ~(d->has & (PW | PE | PC));
	flags |= d->has & d->flags & (PW | PE | PC);
	if (accessor) {
		if (!(was.flags & PG))
			was.get = was.set = JS_UNDEF;
		v = pair_make(J, d->has & HAS_GET ? d->get : was.get, d->has &
		    HAS_SET ? d->set : was.set);
		flags = (flags & (PE | PC)) | PG;
	} else if ((was.flags & PG) && !data)
		v = pair_make(J, was.get, was.set);
	else {
		if (was.flags & PG)
			flags = (flags & (PE | PC)) | (d->has & d->flags & PW);
		v = d->has & HAS_VALUE ? d->value : was.flags & PG ? JS_UNDEF :
		    was.value;
	}
	if (js_is_num(key) && (js_class(o) == OBJ_ARRAY || js_class(o) ==
	    OBJ_ARGS)) {
		struct js_arr *a = (struct js_arr *)o;
		uint32_t i = (uint32_t)js_double(key);

		if (i < a->n && a->v[i] != JS_HOLE) {
			if (flags == (PW | PE | PC)) {
				a->v[i] = v;
				return true;
			}
			array_to_props(J, a);
		}
	}
	slot = js_find(J, o, key);
	if (slot < 0)
		return true;		/* of a host object */
	js_reflag(J, o, slot, flags);
	o->slot[slot] = v;
	js_epoch(J, o);
	return true;
}

void
js_def(js *J, struct js_obj *o, jsv key, jsv v, uint32_t flags)
{
	struct js_desc d = { .value = v, .flags = flags, .has = HAS_VALUE |
	    PW | PE | PC };

	js_define(J, o, key, &d, true);
}

/* Where a look-up with this key, from something like o, is remembered */
static inline struct js_way *
way_of(js *J, const struct js_obj *o, jsv key)
{
	return &J->ways[(((uintptr_t)o->shape >> 4) * 0x9e3779b97f4a7c15u +
	    (key >> 4)) * 0xff51afd7ed558ccdu >> (64 - JS_WAYS)];
}

static inline bool
way_known(const js *J, const struct js_way *w, const struct js_obj *o, jsv key)
{
	return w->shape == o->shape && w->key == key && !(o->c.flags &
	    OBJ_LAZY) && (w->age == J->age || (w->holder == NULL && !w->none));
}

bool
js_has(js *J, struct js_obj *o, jsv key)
{
	struct js_desc d;
	const struct js_way *w = way_of(J, o, key);

	if (way_known(J, w, o, key))
		return !w->none;
	for (; o != NULL; o = o->shape->proto) {
		if (js_class(o) == OBJ_PROXY) {
			struct js_proxy *p = (struct js_proxy *)o;
			jsv f = proxy_trap(J, p, NAME(has)), a[2];

			if (f == JS_UNDEF)
				return js_has(J, js_obj(p->target), key);
			a[0] = p->target;
			a[1] = js_key_str(J, key);
			if (js_truth(J, js_call(J, f, p->handler, 2, a)))
				return true;
			if (js_own(J, js_obj(p->target), key, &d) && (!(d.flags
			    & PC) || (js_obj(p->target)->c.flags & OBJ_FIXED)))
				js_type_error(J, "'has' on proxy: trap "
				    "returned falsish for property '%s' which "
				    "has to be there", say_key(J, key));
			return false;
		}
		if (o->c.flags & OBJ_ODD ? js_own(J, o, key, &d) : js_find(J,
		    o, key) >= 0)
			return true;
		if (js_class(o) == OBJ_TYPED && js_is_num(key))
			return false;
	}
	return false;
}

bool
js_delete(js *J, struct js_obj *o, jsv key)
{
	struct js_desc d;
	int slot;

	if (js_class(o) == OBJ_PROXY) {
		struct js_proxy *p = (struct js_proxy *)o;
		jsv f = proxy_trap(J, p, NAME(deleteProperty)), a[2];

		if (f == JS_UNDEF)
			return js_delete(J, js_obj(p->target), key);
		a[0] = p->target;
		a[1] = js_key_str(J, key);
		if (!js_truth(J, js_call(J, f, p->handler, 2, a)))
			return false;
		if (js_own(J, js_obj(p->target), key, &d) && (!(d.flags & PC)
		    || (js_obj(p->target)->c.flags & OBJ_FIXED)))
			js_type_error(J, "'deleteProperty' on proxy: trap "
			    "returned truish for property '%s' which can't be "
			    "deleted", say_key(J, key));
		return true;
	}
	if (js_class(o) == OBJ_HOST) {
		struct js_host *h = (struct js_host *)o;

		if (h->cls != NULL && h->cls->del != NULL && h->cls->del(J, o,
		    key))
			return true;
	}
	if ((o->c.flags & OBJ_ODD) && js_is_num(key) && (js_class(o) ==
	    OBJ_ARRAY || js_class(o) == OBJ_ARGS)) {
		struct js_arr *a = (struct js_arr *)o;
		uint32_t i = (uint32_t)js_double(key);

		if (i < a->n && a->v[i] != JS_HOLE) {
			a->v[i] = JS_HOLE;
			return true;
		}
	}
	slot = js_find(J, o, key);
	if (slot < 0)
		return !(o->c.flags & OBJ_ODD) || js_class(o) == OBJ_HOST ||
		    !js_own(J, o, key, &d);
	if (!(js_flags(o, slot) & PC))
		return false;
	js_remove(J, o, slot);
	return true;
}

bool
js_set_proto_of(js *J, struct js_obj *o, struct js_obj *proto)
{
	struct js_obj *p;

	if (js_class(o) == OBJ_PROXY) {
		struct js_proxy *x = (struct js_proxy *)o;
		jsv f = proxy_trap(J, x, NAME(setPrototypeOf)), a[2];

		if (f == JS_UNDEF)
			return js_set_proto_of(J, js_obj(x->target), proto);
		a[0] = x->target;
		a[1] = proto != NULL ? js_from_obj(proto) : JS_NULL;
		if (!js_truth(J, js_call(J, f, x->handler, 2, a)))
			return false;
		if ((js_obj(x->target)->c.flags & OBJ_FIXED) && js_proto(J,
		    js_obj(x->target)) != proto)
			js_type_error(J, "'setPrototypeOf' on proxy: trap "
			    "returned truish for setting a new prototype on "
			    "the non-extensible proxy target");
		return true;
	}
	if (o->shape->proto == proto)
		return true;
	if ((o->c.flags & OBJ_FIXED) || o == J->protos[P_OBJECT])
		return false;
	for (p = proto; p != NULL && js_class(p) != OBJ_PROXY; p =
	    p->shape->proto)
		if (p == o)
			return false;
	js_set_proto(J, o, proto);
	return true;
}

static int
by_number(const void *a, const void *b)
{
	double x = js_double(*(const jsv *)a), y = js_double(*(const jsv *)b);

	return x < y ? -1 : x > y;
}

/* All its own ones: numbers in order, then text, then symbols */
struct js_arr *
js_keys(js *J, struct js_obj *o)
{
	struct js_arr *a = js_arr_new(J, 0);
	uint32_t i, k;
	int pass;

	if (o->c.flags & OBJ_LAZY)
		js_fn_ready(J, (struct js_fn *)o);
	switch (js_class(o)) {
	case OBJ_ARRAY: case OBJ_ARGS: {
		struct js_arr *x = (struct js_arr *)o;

		for (i = 0; i < x->n; i++)
			if (x->v[i] != JS_HOLE)
				js_push(J, a, js_num(i));
		break;
	}
	case OBJ_STR:
		for (i = 0; i < js_len(((struct js_wrap *)o)->v); i++)
			js_push(J, a, js_num(i));
		break;
	case OBJ_TYPED:
		for (i = 0; i < js_typed_n((struct js_typed *)o); i++)
			js_push(J, a, js_num(i));
		break;
	case OBJ_PROXY: {
		struct js_proxy *p = (struct js_proxy *)o;
		jsv f = proxy_trap(J, p, NAME(ownKeys)), r;
		struct js_arr *t;
		struct js_map *seen;
		double n;

		if (f == JS_UNDEF)
			return js_keys(J, js_obj(p->target));
		r = js_call(J, f, p->handler, 1, &p->target);
		if (!js_is_obj(r))
			js_type_error(J, "CreateListFromArrayLike called on "
			    "non-object");
		n = js_length(J, r);
		seen = js_map_new(J, OBJ_SET, P_SET);
		for (i = 0; i < n; i++) {
			jsv v = js_get(J, r, js_num(i));

			if (!js_is_str(v) && !js_is_sym(v))
				js_type_error(J, "%s is not a valid property "
				    "name", js_say(J, v));
			v = js_key(J, v);
			if (js_map_find(J, seen, v) != NULL)
				js_type_error(J, "'ownKeys' on proxy: trap "
				    "returned duplicate entries");
			js_map_set(J, seen, v, JS_UNDEF);
			js_push(J, a, v);
		}
		t = js_keys(J, js_obj(p->target));
		for (i = k = 0; i < t->n; i++) {
			struct js_desc d;
			bool fixed = js_own(J, js_obj(p->target), t->v[i], &d)
			    && !(d.flags & PC);

			if (js_map_find(J, seen, t->v[i]) != NULL)
				k++;
			else if (fixed || (js_obj(p->target)->c.flags &
			    OBJ_FIXED))
				js_type_error(J, "'ownKeys' on proxy: trap "
				    "result did not include '%s'", say_key(J,
				    t->v[i]));
		}
		if ((js_obj(p->target)->c.flags & OBJ_FIXED) && k != a->n)
			js_type_error(J, "'ownKeys' on proxy: trap returned "
			    "extra keys but proxy target is non-extensible");
		return a;
	}
	case OBJ_HOST: case OBJ_MODULE: {
		struct js_host *h = (struct js_host *)o;

		if (h->cls != NULL && h->cls->keys != NULL)
			h->cls->keys(J, o, a);
		break;
	}
	default:
		break;
	}
	if (o->c.flags & OBJ_NUMBERED) {
		for (i = 0; i < o->shape->n; i++)
			if (js_is_num(o->shape->t->p[i].key))
				js_push(J, a, o->shape->t->p[i].key);
		for (k = 0; k < a->n && js_is_num(a->v[k]); k++)
			;
		qsort(a->v, k, sizeof(jsv), by_number);
	}
	if (js_class(o) == OBJ_ARRAY || js_class(o) == OBJ_STR)
		js_push(J, a, NAME(length));
	for (pass = 0; pass < 2; pass++)
		for (i = 0; i < o->shape->n; i++) {
			jsv key = o->shape->t->p[i].key;

			if (pass == 0 ? js_is_str(key) : js_is_sym(key) &&
			    !((struct js_sym *)js_ptr(key))->c.more)
				js_push(J, a, key);
		}
	return a;
}

double
js_length(js *J, jsv o)
{
	double d;

	if (js_is(o, OBJ_ARRAY))
		return ((struct js_arr *)js_ptr(o))->length;
	d = js_to_int(J, js_get(J, o, NAME(length)));
	return d < 0 ? 0 : d > 9007199254740991.0 ? 9007199254740991.0 : d;
}

bool
js_is_array(js *J, jsv v)
{
	while (js_is(v, OBJ_PROXY)) {
		v = ((struct js_proxy *)js_ptr(v))->target;
		if (!js_is_obj(v))
			js_type_error(J, "Cannot perform 'IsArray' on a proxy "
			    "that has been revoked");
	}
	return js_is(v, OBJ_ARRAY);
}

bool
js_instance(js *J, jsv v, jsv of)
{
	struct js_obj *o, *proto;
	jsv p;

	if (!js_calls(of))
		return false;
	if (js_class(js_ptr(of)) == OBJ_FN && ((struct js_fn *)js_ptr(of))->
	    bound) {
		struct js_values *b = js_ptr(((struct js_fn *)js_ptr(of))->
		    data);

		return js_truth(J, js_binary(J, B_INSTANCE, v, b->v[0]));
	}
	if (!js_is_obj(v))
		return false;
	p = js_get(J, of, NAME(prototype));
	if (!js_is_obj(p))
		js_type_error(J, "Function has non-object prototype '%s' in "
		    "instanceof check", js_say(J, p));
	proto = js_obj(p);
	for (o = js_proto(J, js_obj(v)); o != NULL; o = js_proto(J, o))
		if (o == proto)
			return true;
	return false;
}

struct js_obj *
js_proto_for(js *J, jsv target, enum proto usual)
{
	jsv p;

	if (!js_is_obj(target))
		return J->protos[usual];
	p = js_get(J, target, NAME(prototype));
	return js_is_obj(p) ? js_obj(p) : J->protos[usual];
}

/* ---- Operators ---- */

static bool
in(js *J, jsv key, jsv of)
{
	if (!js_is_obj(of))
		js_type_error(J, "Cannot use 'in' operator to search for '%s' "
		    "in %s", js_is_sym(key) ? "a symbol" : js_utf8(J,
		    js_to_str(J, key), NULL), js_say(J, of));
	return js_has(J, js_obj(of), js_key(J, key));
}

static bool
instance(js *J, jsv v, jsv of)
{
	jsv f;

	if (!js_is_obj(of))
		js_type_error(J, "Right-hand side of 'instanceof' is not "
		    "callable");
	f = js_get(J, of, SYM(hasInstance));
	if (!js_is_none(f))
		return js_truth(J, js_call(J, f, of, 1, &v));
	if (!js_calls(of))
		js_type_error(J, "Right-hand side of 'instanceof' is not "
		    "callable");
	return js_instance(J, v, of);
}

static double
power(double a, double b)
{
	if (b != b || ((a == 1 || a == -1) && isinf(b)))
		return NAN;
	return pow(a, b);
}

jsv
js_binary(js *J, int op, jsv a, jsv b)
{
	double x, y;
	uint32_t s;
	int d;

	switch ((enum js_binary)op) {
	case B_LT: return js_bool(compare(J, a, b) == -1);
	case B_GT: return js_bool(compare(J, a, b) == 1);
	case B_LE: d = compare(J, a, b); return js_bool(d == -1 || d == 0);
	case B_GE: d = compare(J, a, b); return js_bool(d == 1 || d == 0);
	case B_EQ: return js_bool(js_equal(J, a, b));
	case B_NE: return js_bool(!js_equal(J, a, b));
	case B_SAME: return js_bool(js_same(J, a, b));
	case B_DIFFER: return js_bool(!js_same(J, a, b));
	case B_IN: return js_bool(in(J, a, b));
	case B_INSTANCE: return js_bool(instance(J, a, b));
	case B_ADD:
		a = js_to_prim(J, a, "default");
		b = js_to_prim(J, b, "default");
		if (js_is_str(a) || js_is_str(b)) {
			a = js_to_str(J, a);
			return js_join(J, a, js_to_str(J, b));
		}
		break;
	default:
		break;
	}
	a = js_to_numeric(J, a);
	b = js_to_numeric(J, b);
	if (js_is_big(a) || js_is_big(b)) {
		if (!js_is_big(a) || !js_is_big(b))
			js_type_error(J, "Cannot mix BigInt and other types, "
			    "use explicit conversions");
		return js_big_op(J, op, a, b);
	}
	x = js_double(a);
	y = js_double(b);
	s = (uint32_t)int_of(y) & 31;
	switch ((enum js_binary)op) {
	case B_ADD: return js_num(x + y);
	case B_SUB: return js_num(x - y);
	case B_MUL: return js_num(x * y);
	case B_DIV: return js_num(x / y);
	case B_MOD: return js_num(fmod(x, y));
	case B_POW: return js_num(power(x, y));
	case B_AND: return js_num(int_of(x) & int_of(y));
	case B_OR: return js_num(int_of(x) | int_of(y));
	case B_XOR: return js_num(int_of(x) ^ int_of(y));
	case B_SHL: return js_num((int32_t)((uint32_t)int_of(x) << s));
	case B_SHR: return js_num(int_of(x) >> s);
	case B_USHR: return js_num((uint32_t)int_of(x) >> s);
	default: return JS_UNDEF;
	}
}

/* ---- Going through things ---- */

/* An array that nobody has taught to be gone through differently */
static bool
simple_array(js *J, jsv v)
{
	int slot;

	if (!js_is(v, OBJ_ARRAY) || js_get(J, v, SYM(iterator)) !=
	    J->array_values)
		return false;
	slot = js_find(J, J->protos[P_ARRAY_ITER], NAME(next));
	return slot >= 0 && J->protos[P_ARRAY_ITER]->slot[slot] ==
	    J->iter_next[0];
}

void
js_walk(js *J, struct js_walk *w, jsv of)
{
	jsv f;

	if (simple_array(J, of)) {
		w->iter = of;
		w->next = js_num(0);
		return;
	}
	f = js_is_none(of) ? JS_UNDEF : js_get(J, of, SYM(iterator));
	if (!js_calls(f))
		js_type_error(J, "%s is not iterable", js_say(J, of));
	w->iter = js_call(J, f, of, 0, NULL);
	if (!js_is_obj(w->iter))
		js_type_error(J, "Result of the Symbol.iterator method is not "
		    "an object");
	w->next = js_get(J, w->iter, NAME(next));
}

/* The next one, or false at the end. Once it's over or wrong, *iter is
 * undefined, so that nobody closes it. */
bool
js_step(js *J, jsv *iter, jsv *next, jsv *v)
{
	jsv it = *iter, r;

	if (it == JS_UNDEF) {
		*v = JS_UNDEF;
		return false;
	}
	if (js_is_num(*next)) {
		struct js_arr *a = js_ptr(it);
		uint32_t i = (uint32_t)js_double(*next);

		if (i >= a->length) {
			*iter = *v = JS_UNDEF;
			return false;
		}
		*next = js_num(i + 1.0);
		*v = i < a->n && a->v[i] != JS_HOLE ? a->v[i] : js_get(J, it,
		    js_num(i));
		return true;
	}
	*iter = JS_UNDEF;
	if (js_is(it, OBJ_ITER) && js_is(*next, OBJ_FN) && ((struct js_fn *)
	    js_ptr(*next))->native == js_iter_next) {
		if (!js_iter_step(J, js_ptr(it), v)) {
			*v = JS_UNDEF;
			return false;
		}
		*iter = it;
		return true;
	}
	if (!js_calls(*next))
		js_type_error(J, "%s is not a function", js_say(J, *next));
	r = js_call(J, *next, it, 0, NULL);
	if (!js_is_obj(r))
		js_type_error(J, "Iterator result %s is not an object",
		    js_say(J, r));
	if (js_truth(J, js_get(J, r, NAME(done)))) {
		*v = JS_UNDEF;
		return false;
	}
	*v = js_get(J, r, NAME(value));
	*iter = it;
	return true;
}

static jsv
shut(js *J, void *with)
{
	jsv it = *(jsv *)with, f = js_get(J, it, J->names[N_return_]);

	return js_is_none(f) ? JS_UNDEF : js_call(J, f, it, 0, NULL);
}

/* It's not needed to the end. Quiet: something else went wrong already. */
void
js_shut(js *J, jsv *iter, jsv next, bool quiet)
{
	jsv it = *iter, f, r;

	*iter = JS_UNDEF;
	if (it == JS_UNDEF || js_is_num(next))
		return;
	if (quiet) {
		jsv was = J->error;

		js_try(J, shut, &it, NULL, NULL);
		J->error = was;
		return;
	}
	f = js_get(J, it, J->names[N_return_]);
	if (js_is_none(f))
		return;
	r = js_call(J, f, it, 0, NULL);
	if (!js_is_obj(r))
		js_type_error(J, "%s is not an object", js_say(J, r));
}

bool
js_walk_next(js *J, struct js_walk *w, jsv *v)
{
	return js_step(J, &w->iter, &w->next, v);
}

void
js_walk_end(js *J, struct js_walk *w)
{
	js_shut(J, &w->iter, w->next, true);
}

jsv
js_result(js *J, jsv v, bool done)
{
	struct js_obj *o = js_obj_new(J, P_OBJECT);
	struct js_shape *s = J->result_shape;

	/* They all look the same. */
	if (s != NULL && s->proto == J->protos[P_OBJECT]) {
		o->slot[0] = v;
		o->slot[1] = js_bool(done);
		o->shape = s;
		return js_from_obj(o);
	}
	js_add(J, o, NAME(value), v, PW | PE | PC);
	js_add(J, o, NAME(done), js_bool(done), PW | PE | PC);
	J->result_shape = o->shape;
	return js_from_obj(o);
}

/* for (key in object): all names that can be seen, also inherited ones */
static jsv
names_of(js *J, jsv v)
{
	struct js_iter *it = js_obj_make(J, OBJ_ITER, sizeof(*it),
	    J->protos[P_OBJECT]);
	struct js_arr *all = js_arr_new(J, 0);
	struct js_map *seen = NULL;
	struct js_obj *o;

	it->extra = js_from_obj(all);
	it->of = v;
	if (js_is_none(v))
		return js_from_obj(it);
	for (o = js_to_obj(J, v); o != NULL; o = js_proto(J, o)) {
		struct js_arr *keys;
		uint32_t i;

		/* Usually there's nothing in what's inherited. */
		if (o->shape->n == 0 && !(o->c.flags & OBJ_ODD))
			continue;
		keys = js_keys(J, o);
		for (i = 0; i < keys->n; i++) {
			struct js_desc d;
			jsv key = keys->v[i];
			bool shown;

			if (js_is_sym(key))
				continue;
			if (seen != NULL && js_map_find(J, seen, key) != NULL)
				continue;
			shown = js_own(J, o, key, &d) && (d.flags & PE);
			if (!shown && seen == NULL && js_class(o) !=
			    OBJ_ARRAY && o->shape->proto == NULL)
				continue;
			if (seen != NULL || o->shape->proto != NULL) {
				if (!shown || js_class(o) != OBJ_ARRAY || all->
				    n < 100) {
					if (seen == NULL)
						seen = js_map_new(J, OBJ_SET,
						    P_SET);
					js_map_set(J, seen, key, JS_UNDEF);
				}
			}
			if (shown)
				js_push(J, all, key);
		}
		js_tick(J);
	}
	return js_from_obj(it);
}

static bool
names_next(js *J, jsv v, jsv *key)
{
	struct js_iter *it = js_ptr(v);
	struct js_arr *all = js_ptr(it->extra);

	while (it->at < all->n) {
		jsv k = all->v[it->at++];

		/* It may be gone by now. */
		if (js_is_obj(it->of) && !js_has(J, js_obj(it->of), k))
			continue;
		*key = js_key_str(J, k);
		return true;
	}
	return false;
}

/* ---- Functions ---- */

struct js_fn *
js_fn_new(js *J, js_native native, const char *name, int args)
{
	struct js_fn *f = js_obj_make(J, OBJ_FN, sizeof(*f),
	    J->protos[P_FUNCTION]);

	f->c.flags |= OBJ_CALLS | OBJ_LAZY;
	f->native = native;
	f->data = JS_UNDEF;
	f->name = NAME(empty);
	f->args = (uint16_t)args;
	if (name != NULL)
		f->name = js_atom_text(J, name, strlen(name));
	return f;
}

struct js_fn *
js_fn_data(js *J, js_native native, int args, jsv data)
{
	struct js_fn *f = js_fn_new(J, native, NULL, args);

	f->data = data;
	return f;
}

struct js_fn *
js_closure(js *J, struct js_code *code, struct js_box **up)
{
	enum proto p = code->async ? code->generator ? P_ASYNC_GEN_FN :
	    P_ASYNC_FN : code->generator ? P_GEN_FN : P_FUNCTION;
	/* What it sees of the outside is right behind it. */
	size_t n = up != NULL && code->nup < 400 ? sizeof(*up) *
	    (size_t)code->nup : 0;
	struct js_fn *f = js_obj_make(J, OBJ_FN, sizeof(*f) + n,
	    J->protos[p]);

	f->c.flags |= OBJ_CALLS | OBJ_LAZY;
	if (!code->arrow && !code->method && !code->async && !code->generator)
		f->c.flags |= OBJ_BUILDS;
	f->code = code;
	f->data = JS_UNDEF;
	f->name = code->name == JS_UNDEF ? NAME(empty) : code->name;
	if (code->nup > 0 && up != NULL) {
		f->up = n > 0 ? js_fn_own(f) : xmalloc(sizeof(*up) *
		    (size_t)code->nup);
		memcpy(f->up, up, sizeof(*up) * (size_t)code->nup);
	}
	return f;
}

/* Put the arguments where the function has its variables. */
static void
registers(js *J, struct js_code *c, struct js_fn *fn, jsv *reg, int argc,
    const jsv *argv)
{
	struct js_arr *args = NULL, *rest = NULL;
	int i;

	if (c->args_slot >= 0) {
		struct js_shape **like = &J->args_shape[c->strict];
		struct js_arr *a = js_obj_make(J, OBJ_ARGS, sizeof(*a),
		    J->protos[P_OBJECT]);

		a->c.flags |= OBJ_ODD;
		if (argc > 0) {
			a->v = js_memory(J, NULL, 0, sizeof(jsv) *
			    (size_t)argc);
			memcpy(a->v, argv, sizeof(jsv) * (size_t)argc);
			a->room = a->n = a->length = (uint32_t)argc;
		}
		args = a;
		/* They all look the same. */
		if (*like != NULL && (*like)->proto == J->protos[P_OBJECT]) {
			a->slot = js_memory(J, NULL, 0, sizeof(jsv) * 4);
			a->c.len = 4;
			i = 0;
			a->slot[i++] = js_num(argc);
			if (!c->strict)
				a->slot[i++] = js_from_obj(fn);
			a->slot[i++] = J->array_values;
			a->shape = *like;
			goto rest;
		}
		js_add(J, (struct js_obj *)a, NAME(length), js_num(argc), PW |
		    PC);
		if (!c->strict)
			js_add(J, (struct js_obj *)a, NAME(callee),
			    js_from_obj(fn), PW | PC);
		js_add(J, (struct js_obj *)a, SYM(iterator), J->array_values,
		    PW | PC);
		if (!a->shape->c.more)
			*like = a->shape;
	}
rest:
	if (c->rest_slot >= 0)
		rest = js_arr_of(J, argv + c->nparams, argc - c->nparams);
	if (argc > c->nparams)
		argc = c->nparams;
	/* Never one that's behind them in the same place */
	if (reg != argv)
		for (i = 0; i < argc; i++)
			reg[i] = argv[i];
	for (i = argc; i < c->nlocals; i++)
		reg[i] = JS_UNDEF;
	if (args != NULL)
		reg[c->args_slot] = js_from_obj(args);
	if (rest != NULL)
		reg[c->rest_slot] = js_from_obj(rest);
}

static void
first_time(js *J, struct js_code *c)
{
	if (c->ins == NULL)
		js_code_fill(J, c);
	c->seen = xcalloc((size_t)c->nins, 1);
	if (c->ncaches > 0)
		c->cache = xcalloc((size_t)c->ncaches, sizeof(*c->cache));
}

/* Arguments to where they're wanted. There are mostly few of them. */
static inline void
move(jsv *to, const jsv *from, int n)
{
	int i;

	if (n > 6 || (from < to && from + n > to))
		memmove(to, from, sizeof(jsv) * (size_t)n);
	else
		for (i = 0; i < n; i++)
			to[i] = from[i];
}

/* A new frame. The arguments may be on the stack of the one before. */
static struct js_frame *
enter(js *J, struct js_fn *fn, jsv self, int argc, jsv *argv, jsv target,
    jsv *reg)
{
	struct js_code *c = fn->code;
	struct js_frame *f;

	if (c->seen == NULL)
		first_time(J, c);
	if (J->depth >= JS_DEEPEST || reg + (argc > c->nlocals ? argc :
	    c->nlocals) + c->nstack > J->stack_end - 1024)
		js_fail(J, P_RANGE_ERROR, "Maximum call stack size exceeded");
	js_tick(J);
	f = &J->pool[J->depth];
	f->was = J->sp;
	/* Until they're in their place, the arguments must be seen. */
	if (reg + argc > J->sp)
		J->sp = reg + argc;
	if (c->args_slot < 0 && c->rest_slot < 0 && reg == argv) {
		int i = argc < c->nparams ? argc : c->nparams;

		for (; i < c->nlocals; i++)
			reg[i] = JS_UNDEF;
	} else
		registers(J, c, fn, reg, argc, argv);
	J->depth++;
	f->outer = J->frame;
	f->fn = fn;
	f->code = c;
	f->pc = c->ins;
	f->reg = reg;
	f->sp = reg + c->nlocals;
	f->top = f->sp + c->nstack;
	f->self = self;
	f->target = target;
	f->gen = NULL;
	f->entry = f->makes = false;
	J->sp = f->top > J->sp ? f->top : J->sp;
	J->frame = f;
	return f;
}

static void
pop(js *J, struct js_frame *f)
{
	J->frame = f->outer;
	J->sp = f->was;
	J->depth--;
}

/* From its beginning; from where it is; or only one instruction */
enum how { FROM_START, FROM_HERE, ONLY_ONE };
static jsv execute(js *J, struct js_frame *base, enum how how);

struct js_gen *
js_gen_make(js *J, struct js_fn *fn, jsv self, int argc, jsv *argv)
{
	struct js_code *c = fn->code;
	struct js_gen *g;
	enum proto p = c->async ? P_ASYNC_GEN : P_GENERATOR;

	if (c->seen == NULL)
		first_time(J, c);
	g = js_obj_make(J, OBJ_GEN, sizeof(*g), c->generator ? js_proto_for(J,
	    js_from_obj(fn), p) : J->protos[P_OBJECT]);
	g->fn = fn;
	g->self = self;
	g->promise = JS_UNDEF;
	g->async = c->async;
	g->state = GEN_NEW;
	{
		int n = c->nlocals + c->nstack, i;
		jsv *reg = js_memory(J, NULL, 0, sizeof(jsv) * (size_t)n);

		for (i = 0; i < n; i++)
			reg[i] = JS_UNDEF;
		g->reg = reg;
		g->nreg = n;
	}
	registers(J, c, fn, g->reg, argc, argv);
	return g;
}

static jsv
generator(js *J, struct js_fn *fn, jsv self, int argc, jsv *argv)
{
	struct js_gen *g = js_gen_make(J, fn, self, argc, argv);

	if (!fn->code->generator)
		return js_async_start(J, g);
	js_resume(J, g, GO_ON, JS_UNDEF);	/* up to its real start */
	return js_from_obj(g);
}

/* Run it on, up to where it waits or ends: see its state. */
jsv
js_resume(js *J, struct js_gen *g, int how, jsv v)
{
	struct js_frame *f;
	struct js_code *c = g->fn->code;
	jsv *sp;

	js_deep(J);
	js_tick(J);
	if (J->depth >= JS_DEEPEST)
		js_fail(J, P_RANGE_ERROR, "Maximum call stack size exceeded");
	f = &J->pool[J->depth++];
	f->was = J->sp;
	f->outer = J->frame;
	f->fn = g->fn;
	f->code = c;
	f->pc = c->ins + g->pc;
	f->reg = g->reg;
	f->sp = g->reg + c->nlocals;
	f->top = f->sp + c->nstack;
	f->self = g->self;
	f->target = JS_UNDEF;
	f->gen = g;
	f->entry = true;
	f->makes = false;
	J->frame = f;
	if (g->state != GEN_NEW) {
		/* Its stack is as deep as it was, and on top is what comes in. */
		sp = g->reg + (int)js_double(g->reg[g->nreg - 1]);
		if (g->state != GEN_YIELD || how != GO_ON || v != JS_HOLE)
			*sp++ = v;
		f->sp = sp;
	}
	g->how = how;
	if (g->state == GEN_NEW)
		g->how = GO_ON;
	return execute(J, f, FROM_START);
}

jsv
js_run(js *J, struct js_fn *fn, jsv self, int n, jsv *a, jsv target)
{
	struct js_frame *f;
	jsv *reg = J->sp;

	js_deep(J);
	if (fn->code->async || fn->code->generator)
		return generator(J, fn, self, n, a);
	if (reg + n > J->stack_end - 1024)
		js_fail(J, P_RANGE_ERROR, "Maximum call stack size exceeded");
	move(reg, a, n);
	f = enter(J, fn, self, n, reg, target, reg);
	f->entry = true;
	return execute(J, f, FROM_START);
}

static jsv
call_native(js *J, struct js_fn *f, jsv self, int n, jsv *a, jsv target)
{
	struct js_fn *was = J->callee;
	jsv t = J->target, r;

	js_deep(J);
	J->callee = f;
	J->target = target;
	r = f->native(J, self, n, a);
	J->callee = was;
	J->target = t;
	return r;
}

static jsv
call_bound(js *J, struct js_fn *f, int n, jsv *a, jsv target)
{
	struct js_values *b = js_ptr(f->data);
	int more = (int)b->c.len - 2, i;
	struct js_arr *keep;
	jsv r;

	if (more == 0)
		return target != JS_UNDEF ? js_construct(J, b->v[0], n, a,
		    target == js_from_obj(f) ? b->v[0] : target) : js_call(J,
		    b->v[0], b->v[1], n, a);
	/* As an array, so that nothing in it gets lost */
	keep = js_arr_new(J, (uint32_t)(more + n));
	for (i = 0; i < more; i++)
		js_push(J, keep, b->v[i + 2]);
	for (i = 0; i < n; i++)
		js_push(J, keep, a[i]);
	r = target != JS_UNDEF ? js_construct(J, b->v[0], more + n, keep->v,
	    target == js_from_obj(f) ? b->v[0] : target) : js_call(J, b->v[0],
	    b->v[1], more + n, keep->v);
	(void)*(volatile uint32_t *)&keep->n;
	return r;
}

jsv
js_call(js *J, jsv v, jsv self, int n, jsv *a)
{
	struct js_fn *f;

	if (!js_calls(v))
		js_type_error(J, "%s is not a function", js_say(J, v));
	if (js_class(js_ptr(v)) == OBJ_PROXY) {
		struct js_proxy *p = js_ptr(v);
		jsv t = proxy_trap(J, p, NAME(apply)), args[3];
		struct js_arr *list;
		int i;

		if (t == JS_UNDEF)
			return js_call(J, p->target, self, n, a);
		list = js_arr_new(J, (uint32_t)n);
		for (i = 0; i < n; i++)
			js_push(J, list, a[i]);
		args[0] = p->target;
		args[1] = self;
		args[2] = js_from_obj(list);
		return js_call(J, t, p->handler, 3, args);
	}
	f = js_ptr(v);
	if (f->bound)
		return call_bound(J, f, n, a, JS_UNDEF);
	if (f->code == NULL)
		return call_native(J, f, self, n, a, JS_UNDEF);
	if (f->is_class)
		js_type_error(J, "Class constructor %s cannot be invoked "
		    "without 'new'", js_utf8(J, js_key_str(J, f->name),
		    NULL));
	return js_run(J, f, self, n, a, JS_UNDEF);
}

/* What new starts with; HOLE if super() has to make it */
static jsv
build_this(js *J, struct js_fn *f, jsv target)
{
	jsv self;

	if (f->derived)
		return JS_HOLE;
	self = js_from_obj(js_obj_make(J, OBJ_PLAIN, sizeof(struct js_obj),
	    js_proto_for(J, target, P_OBJECT)));
	if (f->fields != NULL)
		js_run(J, f->fields, self, 0, NULL, JS_UNDEF);
	return self;
}

jsv
js_construct(js *J, jsv v, int n, jsv *a, jsv target)
{
	struct js_fn *f;
	struct js_frame *fr;
	jsv self, *reg;

	if (!js_is_obj(v) || !(js_obj(v)->c.flags & OBJ_BUILDS))
		js_type_error(J, "%s is not a constructor", js_say(J, v));
	if (js_class(js_ptr(v)) == OBJ_PROXY) {
		struct js_proxy *p = js_ptr(v);
		jsv t = proxy_trap(J, p, NAME(construct)), args[3], r;
		struct js_arr *list;
		int i;

		if (t == JS_UNDEF)
			return js_construct(J, p->target, n, a, target == v ?
			    p->target : target);
		list = js_arr_new(J, (uint32_t)n);
		for (i = 0; i < n; i++)
			js_push(J, list, a[i]);
		args[0] = p->target;
		args[1] = js_from_obj(list);
		args[2] = target;
		r = js_call(J, t, p->handler, 3, args);
		if (!js_is_obj(r))
			js_type_error(J, "proxy [[Construct]] must return an "
			    "object");
		return r;
	}
	f = js_ptr(v);
	if (f->bound)
		return call_bound(J, f, n, a, target);
	if (f->code == NULL)
		return call_native(J, f, JS_UNDEF, n, a, target);
	js_deep(J);
	self = build_this(J, f, target);
	reg = J->sp;
	if (reg + n > J->stack_end - 1024)
		js_fail(J, P_RANGE_ERROR, "Maximum call stack size exceeded");
	move(reg, a, n);
	fr = enter(J, f, self, n, reg, target, reg);
	fr->entry = fr->makes = true;
	return execute(J, fr, FROM_START);
}

jsv
js_invoke(js *J, jsv of, jsv name, int n, jsv *a)
{
	jsv f = js_get(J, of, name);

	if (!js_calls(f))
		js_type_error(J, "%s is not a function", say_key(J, name));
	return js_call(J, f, of, n, a);
}

/* ---- The machine ---- */

/* What's written where a call is: for messages */
static const char *
written(js *J, struct js_frame *f)
{
	const struct js_code *c = f->code;
	uint32_t at = (uint32_t)(f->pc - c->ins), pos = 0, from;
	int i;
	const char *text = c->source->text;
	struct buf b = { 0 };
	jsv s;

	for (i = 0; i < c->npos && c->pos[i].ins <= at; i++)
		pos = c->pos[i].pos;
	from = pos;
	/* All of a.b.c */
	while (from > 0 && pos - from < 60 && (is_alpha(text[from - 1]) ||
	    is_digit(text[from - 1]) || text[from - 1] == '_' || text[from -
	    1] == '$' || text[from - 1] == '.'))
		from--;
	while (from < pos && text[from] == '.')
		from++;
	for (; from < c->source->n && (from < pos || is_alpha(text[from]) ||
	    is_digit(text[from]) || text[from] == '_' || text[from] == '$') &&
	    b.n < 80; from++)
		buf_char(&b, text[from]);
	if (b.n == 0)
		return NULL;
	s = js_text_buf(J, &b);
	return js_utf8(J, s, NULL);
}

_Noreturn static void
no_function(js *J, struct js_frame *f, jsv v, const char *what)
{
	const char *s = written(J, f);

	js_type_error(J, "%s is not %s", s != NULL ? s : js_say(J, v), what);
}

/* Get it the long way, and remember the way. */
static jsv
get_slow(js *J, struct js_obj *o, jsv key, jsv self, struct js_cache *c)
{
	struct js_obj *p;
	struct js_way *w = way_of(J, o, key);
	int slot;

	if (way_known(J, w, o, key)) {
		if (w->none)
			return JS_UNDEF;
		c->shape = o->shape;
		c->holder = w->holder;
		c->slot = w->slot;
		c->age = J->age;
		c->flags = w->getter ? PG : 0;
		c->own = w->holder == NULL && !w->getter ? o->shape : NULL;
		c->from = w->holder != NULL && !w->getter ? o->shape : NULL;
		if (!w->getter)
			return (w->holder != NULL ? w->holder : o)->slot[w->
			    slot];
	}
	if (c->shape == o->shape && c->flags == PG && (c->holder == NULL ||
	    c->age == J->age)) {
		jsv f = ((struct js_pair *)js_ptr((c->holder != NULL ?
		    c->holder : o)->slot[c->slot]))->get;

		if (f == JS_UNDEF)
			return f;
		if (js_class(js_ptr(f)) == OBJ_FN && ((struct js_fn *)js_ptr(
		    f))->native != NULL && !((struct js_fn *)js_ptr(f))->
		    bound)
			return call_native(J, js_ptr(f), self, 0, NULL,
			    JS_UNDEF);
		return js_call(J, f, self, 0, NULL);
	}
	for (p = o; p != NULL; p = p->shape->proto) {
		if (is_odd(J, p, key))
			return js_get_from(J, o, key, self);
		slot = js_find(J, p, key);
		if (slot < 0)
			continue;
		/* A shape that's only for this object doesn't tell when it
		 * gets something of its own. */
		if (p == o || !o->shape->c.more) {
			c->shape = o->shape;
			c->holder = p == o ? NULL : p;
			c->slot = (uint32_t)slot;
			c->age = J->age;
			c->flags = js_flags(p, slot) & PG;
			c->own = p == o && c->flags == 0 ? o->shape : NULL;
			c->from = p != o && c->flags == 0 ? o->shape : NULL;
			if (p != o)
				p->c.flags |= OBJ_IS_PROTO;
			*w = (struct js_way){ o->shape, key, c->holder, c->
			    slot, c->age, false, c->flags != 0 };
		}
		if (js_flags(p, slot) & PG) {
			jsv f = ((struct js_pair *)js_ptr(p->slot[slot]))->
			    get;

			return f == JS_UNDEF ? f : js_call(J, f, self, 0,
			    NULL);
		}
		return p->slot[slot];
	}
	if (!o->shape->c.more) {
		for (p = o->shape->proto; p != NULL; p = p->shape->proto)
			p->c.flags |= OBJ_IS_PROTO;
		*w = (struct js_way){ o->shape, key, NULL, 0, J->age, true,
		    false };
	}
	return JS_UNDEF;
}

static jsv
get_cached(js *J, jsv v, jsv key, struct js_cache *c)
{
	struct js_obj *o;

	if (js_is_obj(v))
		o = js_obj(v);
	else {
		if (js_is_str(v) && key == NAME(length))
			return js_num(js_len(v));
		o = base_of(J, v, key);
	}
	if (o->shape == c->shape && c->flags == 0) {
		if (c->holder == NULL)
			return o->slot[c->slot];
		if (c->age == J->age)
			return c->holder->slot[c->slot];
	}
	return get_slow(J, o, key, v, c);
}

static void
set_cached(js *J, jsv of, jsv key, jsv v, struct js_cache *c, bool strict)
{
	struct js_obj *o, *p;
	int slot;

	if (!js_is_obj(of)) {
		if (js_is_none(of) || strict)
			js_put(J, of, key, v);
		else
			js_set(J, base_of(J, of, key), key, v, of);
		return;
	}
	o = js_obj(of);
	if (o->shape == c->shape) {
		if (c->next == NULL) {
			o->slot[c->slot] = v;
			return;
		}
		if (c->age == J->age && !(o->c.flags & (OBJ_FIXED |
		    OBJ_IS_PROTO))) {
			uint32_t n = o->shape->n;

			if (n < (o->c.len > 0 ? o->c.len : js_class(o) ==
			    OBJ_PLAIN ? 4 : 0)) {
				o->slot[n] = v;
				o->shape = c->next;
				return;
			}
			js_add(J, o, key, v, PW | PE | PC);
			return;
		}
	}
	if (is_odd(J, o, key))
		goto slow;
	slot = js_find(J, o, key);
	if (slot >= 0) {
		if ((js_flags(o, slot) & (PG | PW)) != PW)
			goto slow;
		c->shape = c->own = o->shape;
		c->next = c->from = NULL;
		c->slot = (uint32_t)slot;
		o->slot[slot] = v;
		return;
	}
	for (p = o->shape->proto; p != NULL; p = p->shape->proto)
		if (is_odd(J, p, key) || js_find(J, p, key) >= 0)
			break;
	if (p == NULL && !(o->c.flags & (OBJ_FIXED | OBJ_IS_PROTO)) &&
	    !o->shape->c.more && js_is_str(key)) {
		struct js_shape *was = o->shape;

		/* Those that are inherited from tell when they change. */
		for (p = o->shape->proto; p != NULL; p = p->shape->proto)
			p->c.flags |= OBJ_IS_PROTO;
		js_add(J, o, key, v, PW | PE | PC);
		if (!o->shape->c.more) {
			c->shape = c->from = was;
			c->own = NULL;
			c->next = o->shape;
			c->age = J->age;
		}
		return;
	}
slow:
	if (!js_set(J, o, key, v, of) && strict)
		js_put(J, of, key, v);
}

/* A name that isn't a variable of any function */
static jsv
global_get(js *J, jsv name, struct js_cache *c, bool type_only)
{
	int slot = js_find(J, J->lexical, name);
	struct js_obj *o = J->lexical;
	jsv v;

	if (slot < 0) {
		o = J->global;
		slot = js_find(J, o, name);
		if (slot < 0) {
			if (js_has(J, o, name))
				return js_get(J, js_from_obj(o), name);
			if (type_only)
				return JS_UNDEF;
			js_fail(J, P_REFERENCE_ERROR, "%s is not defined",
			    js_utf8(J, name, NULL));
		}
	}
	if (js_flags(o, slot) & PG)
		return js_get(J, js_from_obj(o), name);
	v = o->slot[slot];
	if (v == JS_HOLE)
		js_fail(J, P_REFERENCE_ERROR, "Cannot access '%s' before "
		    "initialization", js_utf8(J, name, NULL));
	c->holder = o;
	c->shape = o->shape;
	c->slot = (uint32_t)slot;
	c->age = J->age;
	return v;
}

static void
global_set(js *J, jsv name, jsv v, struct js_cache *c, bool strict)
{
	int slot = js_find(J, J->lexical, name);
	struct js_obj *o = J->lexical;

	if (slot >= 0) {
		if (o->slot[slot] == JS_HOLE)
			js_fail(J, P_REFERENCE_ERROR, "Cannot access '%s' "
			    "before initialization", js_utf8(J, name, NULL));
		if (!(js_flags(o, slot) & PW))
			js_type_error(J, "Assignment to constant variable.");
	} else {
		o = J->global;
		slot = js_find(J, o, name);
		if (slot < 0 && strict && !js_has(J, o, name))
			js_fail(J, P_REFERENCE_ERROR, "%s is not defined",
			    js_utf8(J, name, NULL));
		if (slot < 0 || (js_flags(o, slot) & (PG | PW)) != PW) {
			if (!js_set(J, o, name, v, js_from_obj(o)) && strict)
				js_put(J, js_from_obj(o), name, v);
			return;
		}
	}
	o->slot[slot] = v;
	c->holder = o;
	c->shape = o->shape;
	c->slot = (uint32_t)slot;
	c->age = J->age;
}

static void
declare_var(js *J, jsv name)
{
	if (js_find(J, J->lexical, name) >= 0)
		js_fail(J, P_SYNTAX_ERROR, "Identifier '%s' has already been "
		    "declared", js_utf8(J, name, NULL));
	if (js_find(J, J->global, name) < 0 && !(J->global->c.flags &
	    OBJ_FIXED))
		js_add(J, J->global, name, JS_UNDEF, PW | PE);
}

static void
declare_let(js *J, jsv name)
{
	int slot = js_find(J, J->global, name);

	if (js_find(J, J->lexical, name) >= 0 || (slot >= 0 && !(js_flags(
	    J->global, slot) & PC)))
		js_fail(J, P_SYNTAX_ERROR, "Identifier '%s' has already been "
		    "declared", js_utf8(J, name, NULL));
	js_add(J, J->lexical, name, JS_HOLE, PW);
	J->age++;
}

static void
declare_fn(js *J, jsv name, jsv f)
{
	int slot = js_find(J, J->global, name);

	if (js_find(J, J->lexical, name) >= 0)
		js_fail(J, P_SYNTAX_ERROR, "Identifier '%s' has already been "
		    "declared", js_utf8(J, name, NULL));
	if (slot >= 0 && !(js_flags(J->global, slot) & PC))
		js_put(J, js_from_obj(J->global), name, f);
	else
		js_def(J, J->global, name, f, PW | PE);
}

/* A private name isn't there for proxies, nor inherited. */
static int
private_slot(js *J, jsv of, jsv key, bool write)
{
	int slot = js_is_obj(of) ? js_find(J, js_obj(of), key) : -1;

	if (slot < 0)
		js_type_error(J, "Cannot %s private member %s an object whose "
		    "class did not declare it", write ? "write" : "read",
		    say_key(J, js_text(J, js_utf8(J, js_join(J, ((struct
		    js_sym *)js_ptr(key))->text, js_text(J, write ? " to" :
		    " from")), NULL))));
	return slot;
}

static jsv
private_get(js *J, jsv of, jsv key)
{
	int slot = private_slot(J, of, key, false);
	struct js_obj *o = js_obj(of);
	jsv f;

	if (!(js_flags(o, slot) & PG))
		return o->slot[slot];
	f = ((struct js_pair *)js_ptr(o->slot[slot]))->get;
	if (f == JS_UNDEF)
		js_type_error(J, "'%s' was defined without a getter",
		    js_say(J, key));
	return js_call(J, f, of, 0, NULL);
}

static void
private_set(js *J, jsv of, jsv key, jsv v)
{
	int slot = private_slot(J, of, key, true);
	struct js_obj *o = js_obj(of);
	uint32_t flags = js_flags(o, slot);

	if (flags & PG) {
		jsv f = ((struct js_pair *)js_ptr(o->slot[slot]))->set;

		if (f == JS_UNDEF)
			js_type_error(J, "'%s' was defined without a setter",
			    js_say(J, key));
		js_call(J, f, of, 1, &v);
	} else if (!(flags & PW))
		js_type_error(J, "Private method '%s' is not writable",
		    js_say(J, key));
	else
		o->slot[slot] = v;
}

static void
private_add(js *J, jsv of, jsv key, jsv v, int kind)
{
	struct js_obj *o = js_obj(of);
	int slot = js_find(J, o, key);

	if (kind & (METHOD_GET | METHOD_SET)) {
		if (slot >= 0 && (js_flags(o, slot) & PG)) {
			struct js_pair *p = js_ptr(o->slot[slot]);
			jsv *half = kind & METHOD_GET ? &p->get : &p->set;

			if (*half != JS_UNDEF)
				goto twice;
			o->slot[slot] = kind & METHOD_GET ? pair_make(J, v,
			    p->set) : pair_make(J, p->get, v);
			return;
		}
		v = kind & METHOD_GET ? pair_make(J, v, JS_UNDEF) :
		    pair_make(J, JS_UNDEF, v);
	}
	if (slot >= 0) {
twice:
		js_type_error(J, "Cannot initialize %s twice on the same "
		    "object", js_say(J, key));
	}
	js_add(J, o, key, v, kind == 0 ? PW : kind == 8 ? 0 : PG);
}

/* class A extends B: leaves the constructor and the prototype. */
static void
class_make(js *J, struct js_code *code, struct js_box **up, jsv *sp)
{
	jsv super = sp[-1];
	struct js_obj *proto_up = J->protos[P_OBJECT], *proto;
	struct js_obj *ctor_up = J->protos[P_FUNCTION];
	struct js_fn *f;

	if (super == JS_NULL)
		proto_up = NULL;
	else if (super != JS_HOLE) {
		jsv p;

		if (!js_is_obj(super) || !(js_obj(super)->c.flags &
		    OBJ_BUILDS))
			js_type_error(J, "Class extends value %s is not a "
			    "constructor or null", js_say(J, super));
		p = js_get(J, super, NAME(prototype));
		if (!js_is_obj(p) && p != JS_NULL)
			js_type_error(J, "Class extends value does not have "
			    "valid prototype property %s", js_say(J, p));
		proto_up = p == JS_NULL ? NULL : js_obj(p);
		ctor_up = js_obj(super);
	}
	proto = js_obj_make(J, OBJ_PLAIN, sizeof(*proto), proto_up);
	f = js_closure(J, code, up);
	f->c.flags |= OBJ_BUILDS;
	f->is_class = true;
	f->derived = code->derived;
	f->home = proto;
	js_set_proto(J, (struct js_obj *)f, ctor_up);
	js_fn_ready(J, f);
	js_add(J, (struct js_obj *)f, NAME(prototype), js_from_obj(proto), 0);
	js_add(J, proto, NAME(constructor), js_from_obj(f), PW | PC);
	sp[-1] = js_from_obj(f);
	sp[0] = js_from_obj(proto);
}

/* The name of a method: with get or set in front of it */
static void
fn_name(js *J, struct js_fn *f, jsv key, int kind)
{
	jsv s = key;
	int slot;

	if (js_is_sym(key)) {
		struct js_sym *y = js_ptr(key);

		s = y->text == JS_UNDEF ? NAME(empty) : js_join(J, js_join(J,
		    js_unit(J, '['), y->text), js_unit(J, ']'));
	} else
		s = js_key_str(J, key);
	if (kind & (METHOD_GET | METHOD_SET))
		s = js_join(J, js_text(J, kind & METHOD_GET ? "get " :
		    "set "), s);
	if (f->c.flags & OBJ_LAZY)
		f->name = js_atom(J, s);
	else if ((slot = js_find(J, (struct js_obj *)f, NAME(name))) >= 0 &&
	    js_is_str(f->slot[slot]) && js_len(f->slot[slot]) == 0)
		f->slot[slot] = s;
}

static void
method(js *J, jsv of, jsv key, jsv v, int kind)
{
	struct js_fn *f = js_ptr(v);
	struct js_desc d = { .value = v, .get = v, .set = v };

	f->home = js_obj(of);
	fn_name(J, f, key, kind);
	d.flags = PC | (kind & METHOD_SHOWN ? PE : 0);
	d.has = PC | PE;
	if (kind & METHOD_GET)
		d.has |= HAS_GET;
	else if (kind & METHOD_SET)
		d.has |= HAS_SET;
	else {
		d.has |= HAS_VALUE | PW;
		d.flags |= PW;
	}
	js_define(J, js_obj(of), key, &d, true);
}

/* { ...from } */
/* What most of them are: without functions to call, or numbers to sort. False
 * if it's not one. */
static bool
copy_plain(js *J, struct js_obj *to, struct js_obj *o, const jsv *not, int nnot)
{
	struct js_shape *s = o->shape;
	const struct js_prop *p = s->t != NULL ? s->t->p : NULL;
	uint32_t i;
	bool all = true;
	int k;

	if (js_class(o) != OBJ_PLAIN || js_class(to) != OBJ_PLAIN || o == to ||
	    ((o->c.flags | to->c.flags) & (OBJ_NUMBERED | OBJ_ODD)))
		return false;
	for (i = 0; i < s->n; i++) {
		if (p[i].key != JS_HOLE && ((p[i].flags & PG) || js_is_sym(
		    p[i].key)))
			return false;
		all = all && p[i].key != JS_HOLE && p[i].flags == (PW | PE |
		    PC);
	}
	if (all && nnot == 0 && !s->c.more && to->shape->n == 0 &&
	    !to->shape->c.more && to->shape->proto == s->proto &&
	    !(to->c.flags & OBJ_IS_PROTO) && to->c.len == 0) {
		if (s->n > COUNT(to->room)) {
			to->slot = js_memory(J, NULL, 0, sizeof(jsv) * s->n);
			to->c.len = s->n;
		}
		if (s->n > 0)
			memcpy(to->slot, o->slot, sizeof(jsv) * s->n);
		to->shape = s;
		return true;
	}
	for (i = 0; i < s->n; i++) {
		jsv key = s->t->p[i].key;

		if (key == JS_HOLE || !(s->t->p[i].flags & PE))
			continue;
		for (k = 0; k < nnot && not[k] != key; k++)
			;
		if (k == nnot)
			js_have(J, to, key, o->slot[i]);
	}
	return true;
}

void
js_copy(js *J, struct js_obj *to, jsv from, const jsv *not, int nnot)
{
	struct js_arr *keys;
	struct js_obj *o;
	uint32_t i;
	int k;

	if (js_is_none(from))
		return;
	o = js_to_obj(J, from);
	if (copy_plain(J, to, o, not, nnot))
		return;
	keys = js_keys(J, o);
	for (i = 0; i < keys->n; i++) {
		struct js_desc d;
		jsv key = keys->v[i];

		for (k = 0; k < nnot && not[k] != key; k++)
			;
		if (k < nnot || !js_own(J, o, key, &d) || !(d.flags & PE))
			continue;
		js_def(J, to, key, js_get_from(J, o, key, js_from_obj(o)), PW |
		    PE | PC);
	}
}

static jsv
template_object(js *J, jsv *at)
{
	struct js_values *v;
	struct js_arr *text, *raw;
	uint32_t i, n;

	if (js_is_obj(*at))
		return *at;
	v = js_ptr(*at);
	n = v->c.len / 2;
	text = js_arr_new(J, n);
	raw = js_arr_new(J, n);
	for (i = 0; i < n; i++) {
		js_push(J, text, v->v[i]);
		js_push(J, raw, v->v[n + i]);
	}
	js_freeze(J, (struct js_obj *)raw, true);
	js_add(J, (struct js_obj *)text, NAME(raw), js_from_obj(raw), 0);
	js_freeze(J, (struct js_obj *)text, true);
	return *at = js_from_obj(text);
}

/* Object.freeze and Object.seal */
void
js_freeze(js *J, struct js_obj *o, bool all)
{
	uint32_t i;

	if (js_class(o) == OBJ_PROXY || js_class(o) == OBJ_HOST) {
		struct js_arr *keys;

		js_prevent(J, o);
		keys = js_keys(J, o);
		for (i = 0; i < keys->n; i++) {
			struct js_desc d;

			if (!js_own(J, o, keys->v[i], &d))
				continue;
			d.has = PC | (all && !(d.flags & PG) ? PW : 0);
			d.flags = 0;
			js_define(J, o, keys->v[i], &d, true);
		}
		return;
	}
	if (js_class(o) == OBJ_TYPED && all && js_typed_n((struct js_typed *)
	    o) > 0)
		js_type_error(J, "Cannot freeze array buffer views with "
		    "elements");
	if (o->c.flags & OBJ_LAZY)
		js_fn_ready(J, (struct js_fn *)o);
	if (js_class(o) == OBJ_ARRAY || js_class(o) == OBJ_ARGS) {
		array_to_props(J, (struct js_arr *)o);
		if (all)
			o->c.flags |= OBJ_LENGTH_FIXED;
	}
	o->c.flags |= OBJ_FIXED;
	for (i = 0; i < o->shape->n; i++) {
		struct js_prop *p = &o->shape->t->p[i];
		uint32_t flags = p->flags & ~(uint32_t)(PC | (all && !(p->flags
		    & PG) ? PW : 0));

		if (js_is_sym(p->key) && ((struct js_sym *)js_ptr(p->key))->
		    c.more)
			continue;
		if (p->key != JS_HOLE)
			js_reflag(J, o, (int)i, flags);
	}
}

bool
js_prevent(js *J, struct js_obj *o)
{
	if (js_class(o) == OBJ_PROXY) {
		struct js_proxy *p = (struct js_proxy *)o;
		jsv f = proxy_trap(J, p, NAME(preventExtensions));

		if (f == JS_UNDEF)
			return js_prevent(J, js_obj(p->target));
		if (!js_truth(J, js_call(J, f, p->handler, 1, &p->target)))
			return false;
		if (js_extensible(J, js_obj(p->target)))
			js_type_error(J, "'preventExtensions' on proxy: trap "
			    "returned truish but the proxy target is "
			    "extensible");
		return true;
	}
	o->c.flags |= OBJ_FIXED;
	return true;
}

bool
js_extensible(js *J, struct js_obj *o)
{
	if (js_class(o) == OBJ_PROXY) {
		struct js_proxy *p = (struct js_proxy *)o;
		jsv f = proxy_trap(J, p, NAME(isExtensible));
		bool r;

		if (f == JS_UNDEF)
			return js_extensible(J, js_obj(p->target));
		r = js_truth(J, js_call(J, f, p->handler, 1, &p->target));
		if (r != js_extensible(J, js_obj(p->target)))
			js_type_error(J, "'isExtensible' on proxy: trap "
			    "result does not reflect extensibility of proxy "
			    "target");
		return r;
	}
	return (o->c.flags & OBJ_FIXED) == 0 && js_class(o) != OBJ_MODULE;
}

static jsv
concat(js *J, jsv *v, int n)
{
	size_t len = 0;
	bool wide = false;
	struct js_str *s;
	jsv r;
	int i;
	uint32_t at = 0;

	for (i = 0; i < n; i++) {
		len += js_len(v[i]);
		wide = wide || js_str(v[i])->c.more;
	}
	if (len > 500) {
		r = v[0];
		for (i = 1; i < n; i++)
			r = js_join(J, r, v[i]);
		return r;
	}
	for (i = 0; i < n; i++)
		js_flat(J, v[i]);
	s = js_str_make(J, len, wide);
	for (i = 0; i < n; i++) {
		const struct js_str *p = js_str(v[i]);
		uint32_t k;

		if (!wide)
			memcpy(s->p8 + at, p->p8, p->c.len);
		else
			for (k = 0; k < p->c.len; k++)
				s->p16[at + k] = (uint16_t)js_unit_at(p, k);
		at += p->c.len;
	}
	return js_from_str(s);
}

static jsv
get_index(js *J, jsv of, jsv k)
{
	if (js_is_none(of))
		base_of(J, of, js_is_obj(k) ? NAME(object) : js_key(J, k));
	k = js_key(J, k);
	if (js_is_obj(of) && !js_is_num(k))
		return get_slow(J, js_obj(of), k, of, &(struct js_cache){ 0 });
	return js_get(J, of, k);
}

static void
set_index(js *J, jsv of, jsv k, jsv v, bool strict)
{
	jsv key;

	if (js_is_none(of))
		js_put(J, of, js_is_obj(k) ? NAME(object) : js_key(J, k), v);
	key = js_key(J, k);
	if (js_is_obj(of) && !js_is_num(key))
		set_cached(J, of, key, v, &(struct js_cache){ 0 }, strict);
	else if (js_is_obj(of)) {
		if (!js_set(J, js_obj(of), key, v, of) && strict)
			js_put(J, of, key, v);
	} else if (!js_set(J, base_of(J, of, key), key, v, of) && strict)
		js_put(J, of, key, v);
}

/* yield*: what the one inside does with what comes in */
static jsv
delegate(js *J, jsv *reg, jsv got, bool async)
{
	int how = (int)js_double(reg[2]);
	jsv f;

	if (how == GO_ON)
		return js_call(J, js_is_num(reg[1]) ? JS_UNDEF : reg[1],
		    reg[0], 1, &got);
	f = js_get(J, reg[0], how == GO_THROW ? J->names[N_throw_] :
	    J->names[N_return_]);
	if (!js_is_none(f))
		return js_call(J, f, reg[0], 1, &got);
	if (how == GO_BACK)
		return js_result(J, got, true);
	(void)async;
	js_shut(J, &reg[0], reg[1], false);
	js_type_error(J, "The iterator does not provide a 'throw' method");
}

/* One of numbers, if it's there: both can be read without asking anybody. */
static inline uint8_t *
number_at(jsv of, jsv k, enum typed *type)
{
	static const uint8_t bits[] = { 0, 0, 0, 1, 1, 2, 2, 2, 3 };
	struct js_typed *t;
	double d;
	size_t i;

	if (!js_is_num(k) || !js_is(of, OBJ_TYPED))
		return NULL;
	t = js_ptr(of);
	d = js_double(k);
	*type = t->type;
	if (t->type > TY_F64 || !(d >= 0 && d < 4294967295.0))
		return NULL;
	i = (size_t)d;
	if ((double)i != d || i >= t->n || t->at + (t->n << bits[t->type]) >
	    t->buf->n)
		return NULL;
	return t->buf->p + t->at + (i << bits[t->type]);
}

/* Something unusual, for jsfast.c. Two different things are anything. */
static inline void
note(struct js_frame *f, int what)
{
	uint8_t *s = &f->code->seen[f->pc - f->code->ins];

	if ((*s & 127) == 0)
		*s |= (uint8_t)what;
	else if ((*s & 127) != what)
		*s = NOTE_ANY;
}

static __attribute__((noinline)) jsv
odd(js *J, struct js_frame *f, int op, jsv a, jsv b)
{
	note(f, NOTE_ANY);
	return js_binary(J, op, a, b);
}

/* Has it been called often enough to be made faster? */
static inline bool
often(js *J, struct js_frame *f)
{
	return f->code->start != NULL || (++f->code->heat >= js_fast_when &&
	    js_fast_call(J, f->code));
}

/* "way" below never changes, so it's still right after an error was thrown. New
 * compilers warn about it all the same. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wclobbered"
#endif
static jsv
execute(js *J, struct js_frame *base, enum how how)
{
	static const void *const labels[] = {
#define O(x) &&L_##x,
		JS_OPS(O)
#undef O
	}, *const enough[] = {
#define O(x) &&L_ENOUGH,
		JS_OPS(O)
#undef O
	};
	const void *const *const way = how == ONLY_ONE ? enough : labels;
	struct js_trap trap;
	struct js_frame *f;
	const uint32_t *pc;
	jsv *sp, *reg, *consts;
	struct js_cache *cache;
	uint32_t w;

#define A (w >> 8)
#define SA ((int32_t)w >> 8)
#define GO do { w = *pc; f->pc = pc++; goto *way[w & 255]; } while (0)
#define LOAD() (pc = f->pc, sp = f->sp, reg = f->reg, consts = \
	f->code->consts, cache = f->code->cache)
#define JUMP(x) (pc = f->code->ins + (x))
#define NUMS js_is_num(sp[-2]) && js_is_num(sp[-1])
#define X js_double(sp[-2])
#define Y js_double(sp[-1])

	if (how == ONLY_ONE) {
		/* What goes wrong isn't caught here. */
		f = base;
		LOAD();
		w = *pc;
		pc++;
		goto *labels[w & 255];
	}
	trap.outer = J->trap;
	trap.frame = J->frame;
	trap.sp = J->sp;
	trap.depth = J->depth;
	trap.wasm_sp = J->wasm_sp;
	trap.wasm_depth = J->wasm_depth;
	J->trap = &trap;
	if (_setjmp(trap.jump) != 0) {
		J->wasm_sp = trap.wasm_sp;
		J->wasm_depth = trap.wasm_depth;
		/* It went on in another execute(), and that has given up. */
		if (J->depth <= base - J->pool) {
			J->trap = trap.outer;
			js_throw(J, J->error);
		}
		/* Somebody threw: who in here catches it? */
		for (f = J->frame;; f = J->frame) {
			const struct js_code *c = f->code;
			uint32_t at = (uint32_t)(f->pc - c->ins);
			int i;

			for (i = 0; !J->fatal && i < c->ncatches; i++)
				if (at >= c->catches[i].from && at <
				    c->catches[i].to)
					break;
			if (!J->fatal && i < c->ncatches) {
				f->sp = f->reg + c->nlocals +
				    c->catches[i].depth;
				*f->sp++ = J->error;
				f->pc = c->ins + c->catches[i].at;
				J->sp = f->gen != NULL ? f->was : f->top >
				    f->was ? f->top : f->was;
				break;
			}
			if (f->gen != NULL)
				f->gen->state = GEN_DONE;
			pop(J, f);
			if (f == base) {
				J->trap = trap.outer;
				js_throw(J, J->error);
			}
		}
	} else {
		f = base;
		if (f->gen != NULL && f->gen->state != GEN_NEW) {
			struct js_gen *g = f->gen;
			int how = g->how, was = (int)g->state;

			g->state = GEN_RUNS;
			if (how == GO_THROW && !((*f->pc & 255) ==
			    OP_YIELDRAW)) {
				/* As if the yield had thrown */
				js_throw(J, f->sp[-1]);
			}
			if (was == GEN_AWAIT)
				f->pc++;
			else if ((*f->pc & 255) == OP_YIELD) {
				/* Skip the way back, or go it. */
				if (how == GO_ON)
					f->pc = f->code->ins + (f->pc[1] >>
					    8);
				else
					f->pc += 2;
			} else if ((*f->pc & 255) == OP_YIELDRAW) {
				f->reg[(*f->pc >> 8) + 2] = js_num(how);
				f->pc++;
			} else
				f->pc++;
		} else if (f->gen != NULL)
			f->gen->state = GEN_RUNS;
		else if (how == FROM_START && often(J, f)) {
			jsv v = js_fast_run(J, f, f->code->start);

			J->trap = trap.outer;
			return v;
		}
	}
	LOAD();
	GO;

	L_ENOUGH:
		f->sp = sp;
		return JS_UNDEF;

	L_CONST: *sp++ = consts[A]; GO;
	L_INT: *sp++ = js_num(SA); GO;
	L_UNDEF: *sp++ = JS_UNDEF; GO;
	L_NULL: *sp++ = JS_NULL; GO;
	L_TRUE: *sp++ = JS_TRUE; GO;
	L_FALSE: *sp++ = JS_FALSE; GO;
	L_HOLE: *sp++ = JS_HOLE; GO;
	L_POP: sp--; GO;
	L_DUP: sp[0] = sp[-1]; sp++; GO;
	L_DUP2: sp[0] = sp[-2]; sp[1] = sp[-1]; sp += 2; GO;
	L_SWAP: { jsv t = sp[-1]; sp[-1] = sp[-2]; sp[-2] = t; } GO;
	/* a b c: c a b */
	L_ROT3: {
		jsv t = sp[-1];

		sp[-1] = sp[-2];
		sp[-2] = sp[-3];
		sp[-3] = t;
		GO;
	}
	L_ROT4: {
		jsv t = sp[-1];

		sp[-1] = sp[-2];
		sp[-2] = sp[-3];
		sp[-3] = sp[-4];
		sp[-4] = t;
		GO;
	}
	L_DEPTH: sp = reg + f->code->nlocals + A; GO;

	/* Variables */
	L_GETL: *sp++ = reg[A]; GO;
	L_GETLC:
		if (reg[A] == JS_HOLE)
			goto too_early;
		*sp++ = reg[A];
		GO;
	L_SETL: reg[A] = *--sp; GO;
	L_SETLC:
		if (reg[A] == JS_HOLE)
			goto too_early;
		reg[A] = *--sp;
		GO;
	L_GETB: *sp++ = ((struct js_box *)js_ptr(reg[A]))->v; GO;
	L_GETBC: {
		jsv v = ((struct js_box *)js_ptr(reg[A]))->v;

		if (v == JS_HOLE)
			goto too_early;
		*sp++ = v;
		GO;
	}
	L_SETB: ((struct js_box *)js_ptr(reg[A]))->v = *--sp; GO;
	L_SETBC: {
		struct js_box *b = js_ptr(reg[A]);

		if (b->v == JS_HOLE)
			goto too_early;
		b->v = *--sp;
		GO;
	}
	L_GETU: *sp++ = f->fn->up[A]->v; GO;
	L_GETUC:
		if (f->fn->up[A]->v == JS_HOLE)
			goto too_early;
		*sp++ = f->fn->up[A]->v;
		GO;
	L_SETU: f->fn->up[A]->v = *--sp; GO;
	L_SETUC:
		if (f->fn->up[A]->v == JS_HOLE)
			goto too_early;
		f->fn->up[A]->v = *--sp;
		GO;
	L_BOX: L_BOXHOLE: L_BOXUNDEF: {
		struct js_box *b = js_cell(J, CELL_BOX, sizeof(*b));

		b->v = (w & 255) == OP_BOX ? reg[A] : (w & 255) == OP_BOXHOLE ?
		    JS_HOLE : JS_UNDEF;
		reg[A] = js_of(JT_CELL, b);
		GO;
	}
	L_HOLEL: reg[A] = JS_HOLE; GO;
	L_UNDEFL: reg[A] = JS_UNDEF; GO;
	L_GETG: L_GETGT: {
		struct js_cache *c = &cache[*pc++];

		if (c->holder != NULL && c->shape == c->holder->shape &&
		    c->age == J->age && c->holder->slot[c->slot] != JS_HOLE)
			*sp++ = c->holder->slot[c->slot];
		else {
			jsv v = global_get(J, consts[A], c, (w & 255) ==
			    OP_GETGT);

			*sp++ = v;
		}
		GO;
	}
	L_SETG: L_SETGS: {
		struct js_cache *c = &cache[*pc++];

		if (c->holder != NULL && c->shape == c->holder->shape &&
		    c->age == J->age && c->holder->slot[c->slot] != JS_HOLE)
			c->holder->slot[c->slot] = sp[-1];
		else
			global_set(J, consts[A], sp[-1], c, (w & 255) ==
			    OP_SETGS);
		sp--;
		GO;
	}
	L_DECLVAR: declare_var(J, consts[A]); GO;
	L_DECLFN: declare_fn(J, consts[A], sp[-1]); sp--; GO;
	L_DECLLET: declare_let(J, consts[A]); GO;
	L_INITLET: L_INITCONST: {
		int slot = js_find(J, J->lexical, consts[A]);

		if (slot >= 0) {
			J->lexical->slot[slot] = sp[-1];
			if ((w & 255) == OP_INITCONST)
				js_reflag(J, J->lexical, slot, 0);
		}
		sp--;
		GO;
	}
	L_CONSTERR:
		if (A == 0xffffff)
			js_fail(J, P_REFERENCE_ERROR, "Invalid left-hand side "
			    "in assignment");
		js_type_error(J, "Assignment to constant variable.");

	/* Properties */
	L_GET: {
		struct js_cache *c = &cache[*pc++];
		jsv v = sp[-1];

		if (js_is_obj(v) && js_obj(v)->shape == c->own)
			sp[-1] = js_obj(v)->slot[c->slot];
		else if (consts[A] == NAME(length) && js_is(v, OBJ_ARRAY))
			sp[-1] = js_num(((struct js_arr *)js_ptr(v))->length);
		else {
			if (!js_is_obj(v) || consts[A] == NAME(length))
				note(f, js_is_str(v) ? NOTE_TEXT : NOTE_ANY);
			v = get_cached(J, v, consts[A], c);
			sp[-1] = v;
		}
		GO;
	}
	L_GETM: {
		struct js_cache *c = &cache[*pc++];
		jsv v = sp[-1];

		if (js_is_obj(v) && js_obj(v)->shape == c->from && c->age ==
		    J->age)
			sp[-1] = c->holder->slot[c->slot];
		else {
			jsv m = get_cached(J, v, consts[A], c);

			if (!js_is_obj(v))
				note(f, js_is_str(v) ? NOTE_TEXT : NOTE_ANY);
			sp[-1] = m;
		}
		*sp++ = v;
		GO;
	}
	L_GETX: {
		jsv o = sp[-2], k = sp[-1], v;
		enum typed type;
		uint8_t *at;

		if (js_is_num(k) && js_is(o, OBJ_ARRAY)) {
			struct js_arr *a = js_ptr(o);
			double d = js_double(k);

			if (d >= 0 && d < a->n && (double)(uint32_t)d == d &&
			    a->v[(uint32_t)d] != JS_HOLE) {
				sp--;
				sp[-1] = a->v[(uint32_t)d];
				GO;
			}
		}
		if ((at = number_at(o, k, &type)) != NULL) {
			union { int16_t i16; uint16_t u16; int32_t i32; uint32_t
			    u32; float f; double d; } u;
			double d;

			note(f, NOTE_TYPED + (int)type);
			switch (type) {
			case TY_I8: d = *(int8_t *)at; break;
			case TY_I16: memcpy(&u, at, 2); d = u.i16; break;
			case TY_U16: memcpy(&u, at, 2); d = u.u16; break;
			case TY_I32: memcpy(&u, at, 4); d = u.i32; break;
			case TY_U32: memcpy(&u, at, 4); d = u.u32; break;
			case TY_F32: memcpy(&u, at, 4); d = (double)u.f; break;
			case TY_F64: memcpy(&u, at, 8); d = u.d; break;
			default: d = *at; break;
			}
			sp--;
			sp[-1] = js_num(d);
			GO;
		}
		note(f, NOTE_ANY);
		v = get_index(J, o, k);
		sp--;
		sp[-1] = v;
		GO;
	}
	L_GETXM: {
		jsv v = get_index(J, sp[-2], sp[-1]);

		sp[-1] = sp[-2];
		sp[-2] = v;
		GO;
	}
	L_SET: {
		struct js_cache *c = &cache[*pc++];
		jsv o = sp[-2];

		if (js_is_obj(o) && js_obj(o)->shape == c->own) {
			js_obj(o)->slot[c->slot] = sp[-1];
			sp -= 2;
			GO;
		}
		if (!js_is_obj(o))
			note(f, NOTE_ANY);
		set_cached(J, o, consts[A], sp[-1], c, f->code->strict);
		sp -= 2;
		GO;
	}
	L_SETX: {
		jsv o = sp[-3], k = sp[-2];
		enum typed type;
		uint8_t *at;

		if (js_is_num(k) && js_is(o, OBJ_ARRAY)) {
			struct js_arr *a = js_ptr(o);
			double d = js_double(k);

			if (d >= 0 && d < a->n && (double)(uint32_t)d == d &&
			    a->v[(uint32_t)d] != JS_HOLE) {
				a->v[(uint32_t)d] = sp[-1];
				sp -= 3;
				GO;
			}
		}
		if (js_is_num(sp[-1]) && (at = number_at(o, k, &type)) !=
		    NULL && type != TY_U8C) {
			double d = js_double(js_num(js_double(sp[-1])));
			float x = (float)d;

			note(f, NOTE_TYPED + (int)type);
			if (type == TY_F64)
				memcpy(at, &d, 8);
			else if (type == TY_F32)
				memcpy(at, &x, 4);
			else {
				uint32_t i = (uint32_t)int_of(d);
				uint16_t few = (uint16_t)i;

				if (type <= TY_U8)
					*at = (uint8_t)i;
				else if (type <= TY_U16)
					memcpy(at, &few, 2);
				else
					memcpy(at, &i, 4);
			}
			sp -= 3;
			GO;
		}
		note(f, NOTE_ANY);
		set_index(J, o, k, sp[-1], f->code->strict);
		sp -= 3;
		GO;
	}
	L_TOKEY: {
		jsv k = js_key(J, sp[-1]);

		sp[-1] = k;
		GO;
	}
	L_DEF: {
		struct js_cache *c = &cache[*pc++];
		struct js_obj *o = js_obj(sp[-2]);
		uint32_t n = o->shape->n;

		if (o->shape == c->shape && n < (o->c.len > 0 ? o->c.len :
		    4)) {
			o->slot[n] = sp[-1];
			o->shape = c->next;
		} else if (js_find(J, o, consts[A]) < 0) {
			struct js_shape *was = o->shape;

			js_add(J, o, consts[A], sp[-1], PW | PE | PC);
			if (!was->c.more && !o->shape->c.more) {
				c->shape = was;
				c->next = o->shape;
			}
		} else
			js_def(J, o, consts[A], sp[-1], PW | PE | PC);
		sp--;
		GO;
	}
	L_DEFX: {
		jsv k = js_key(J, sp[-2]);

		js_def(J, js_obj(sp[-3]), k, sp[-1], PW | PE | PC);
		sp -= 2;
		GO;
	}
	L_DEFPROTO:
		if (js_is_obj(sp[-1]) || sp[-1] == JS_NULL)
			js_set_proto_of(J, js_obj(sp[-2]), sp[-1] == JS_NULL ?
			    NULL : js_obj(sp[-1]));
		sp--;
		GO;
	L_SPREADO: js_copy(J, js_obj(sp[-2]), sp[-1], NULL, 0); sp--; GO;
	L_FNAME: fn_name(J, js_ptr(sp[-1]), js_key(J, sp[-2]), 0); GO;
	L_SGET: {
		struct js_obj *h = f->fn->home;
		jsv k, v;

		if (sp[-2] == JS_HOLE)
			goto too_early;
		k = js_key(J, sp[-1]);
		h = h != NULL ? js_proto(J, h) : NULL;
		v = h != NULL ? js_get_from(J, h, k, sp[-2]) : js_get(J,
		    JS_NULL, k);
		sp--;
		sp[-1] = v;
		GO;
	}
	L_SSET: {
		struct js_obj *h = f->fn->home;
		jsv k;

		if (sp[-3] == JS_HOLE)
			goto too_early;
		k = js_key(J, sp[-2]);
		h = h != NULL ? js_proto(J, h) : NULL;
		if (h == NULL)
			js_put(J, JS_NULL, k, sp[-1]);
		else if (!js_set(J, h, k, sp[-1], sp[-3]) && f->code->strict)
			js_type_error(J, "Cannot assign to read only property "
			    "'%s' of object", say_key(J, k));
		sp -= 3;
		GO;
	}
	L_PGET: {
		jsv v = private_get(J, sp[-2], sp[-1]);

		sp--;
		sp[-1] = v;
		GO;
	}
	L_PGETM: {
		jsv v = private_get(J, sp[-2], sp[-1]);

		sp[-1] = sp[-2];
		sp[-2] = v;
		GO;
	}
	L_PSET: private_set(J, sp[-3], sp[-2], sp[-1]); sp -= 3; GO;
	L_PDEF: private_add(J, sp[-3], sp[-2], sp[-1], 0); sp -= 2; GO;
	L_PMETHOD:
		private_add(J, sp[-3], sp[-2], sp[-1], A == 0 ? 8 : (int)A);
		sp -= 2;
		GO;
	L_PHAS:
		if (!js_is_obj(sp[-1]))
			js_type_error(J, "Cannot use 'in' operator to search "
			    "for a private field in %s", js_say(J, sp[-1]));
		sp[-2] = js_bool(js_find(J, js_obj(sp[-1]), sp[-2]) >= 0);
		sp--;
		GO;
	L_NEWPRIV: *sp = js_symbol(J, consts[A], true); sp++; GO;
	L_DEL: {
		struct js_obj *o;
		jsv k;
		bool done;

		if (js_is_none(sp[-2]))
			js_type_error(J, "Cannot convert undefined or null to "
			    "object");
		o = js_to_obj(J, sp[-2]);
		k = js_key(J, sp[-1]);
		done = js_delete(J, o, k);
		if (!done && A)
			js_type_error(J, "Cannot delete property '%s' of %s",
			    say_key(J, k), js_say(J, sp[-2]));
		sp--;
		sp[-1] = js_bool(done);
		GO;
	}
	L_DELG:
		*sp = js_bool(js_find(J, J->lexical, consts[A]) < 0 &&
		    js_delete(J, J->global, consts[A]));
		sp++;
		GO;
	L_DELS:
		js_fail(J, P_REFERENCE_ERROR, "Unsupported reference to "
		    "'super'");

	/* New things */
	L_ARRAY: {
		uint32_t n = A;
		struct js_arr *a = js_arr_new(J, n);

		if (n > 0)
			memcpy(a->v, sp - n, n * sizeof(jsv));
		a->n = a->length = n;
		sp -= n;
		*sp++ = js_from_obj(a);
		GO;
	}
	L_APUSH: js_push(J, js_ptr(sp[-2]), sp[-1]); sp--; GO;
	L_AHOLE: js_push(J, js_ptr(sp[-1]), JS_HOLE); GO;
	L_ASPREAD: {
		struct js_arr *a = js_ptr(sp[-2]);
		struct js_walk k;
		jsv v;

		if (js_is_none(sp[-1]))
			js_type_error(J, "%s is not iterable (cannot read "
			    "property Symbol(Symbol.iterator))", js_say(J,
			    sp[-1]));
		if (simple_array(J, sp[-1])) {
			struct js_arr *x = js_ptr(sp[-1]);
			uint32_t i;

			for (i = 0; i < x->n && x->v[i] != JS_HOLE; i++)
				;
			if (i == x->length && a->n == a->length) {
				if (a->n + i > a->room) {
					a->v = js_memory(J, a->v, a->room *
					    sizeof(jsv), (a->n + (size_t)i) *
					    sizeof(jsv));
					a->room = a->n + i;
				}
				if (i > 0)
					memcpy(a->v + a->n, x->v, i *
					    sizeof(jsv));
				a->length = a->n += i;
				sp--;
				GO;
			}
		}
		js_walk(J, &k, sp[-1]);
		while (js_walk_next(J, &k, &v)) {
			js_push(J, a, v);
			js_tick(J);
		}
		sp--;
		GO;
	}
	L_OBJECT: *sp = js_from_obj(js_obj_new(J, P_OBJECT)); sp++; GO;
	L_REGEXP:
		*sp = js_regexp_new(J, consts[A], consts[A + 1], JS_UNDEF);
		sp++;
		GO;
	L_TEMPLATE: *sp = template_object(J, &consts[A]); sp++; GO;
	L_TOSTR:
		if (!js_is_str(sp[-1])) {
			jsv v = js_to_str(J, sp[-1]);

			sp[-1] = v;
		}
		GO;
	L_CONCAT: {
		jsv v = concat(J, sp - A, (int)A);

		sp -= A;
		*sp++ = v;
		GO;
	}
	L_CLOSURE: L_CLASS: {
		struct js_code *k = js_ptr(consts[A]);
		struct js_box *few[32], **up = few;
		int i;

		if (k->nup > 32)
			up = js_bytes(J, sizeof(*up) * (size_t)k->nup);
		for (i = 0; i < k->nup; i++)
			up[i] = k->up[i].local ? js_ptr(reg[k->up[i].index]) :
			    f->fn->up[k->up[i].index];
		if ((w & 255) == OP_CLASS)
			class_make(J, k, up, sp);
		else {
			struct js_fn *n = js_closure(J, k, up);

			if (k->arrow)
				n->home = f->fn->home;
			*sp = js_from_obj(n);
		}
		sp++;
		GO;
	}
	L_METHOD: method(J, sp[-3], sp[-2], sp[-1], (int)A); sp -= 2; GO;
	L_SETHOME:
		((struct js_fn *)js_ptr(sp[-1]))->home = js_obj(sp[-2]);
		GO;
	L_FIELDS:
		/* constructor, prototype, function */
		((struct js_fn *)js_ptr(sp[-1]))->home = js_obj(sp[-2]);
		((struct js_fn *)js_ptr(sp[-3]))->fields = js_ptr(sp[-1]);
		sp--;
		GO;
	L_STATICS: {
		struct js_fn *n = js_ptr(sp[-1]);

		n->home = js_obj(sp[-2]);
		js_run(J, n, sp[-2], 0, NULL, JS_UNDEF);
		sp--;
		GO;
	}
	L_INITF: {
		/* this, the constructor */
		struct js_fn *n = js_ptr(sp[-1]);

		if (n->fields != NULL)
			js_run(J, n->fields, sp[-2], 0, NULL, JS_UNDEF);
		sp--;
		GO;
	}

	/* Calls: function, this, arguments */
	L_CALL: {
		int n = (int)A;
		jsv v = sp[-n - 2], r;
		struct js_fn *fn;

		if (js_is(v, OBJ_FN)) {
			fn = js_ptr(v);
			if (fn->code != NULL && !fn->is_class && !fn->code->
			    async && !fn->code->generator) {
				f->sp = sp - n - 2;
				if (f->gen != NULL) {
					jsv *to = J->sp;

					if (to + n > J->stack_end - 1024)
						js_fail(J, P_RANGE_ERROR,
						    "Maximum call stack size "
						    "exceeded");
					memcpy(to, sp - n, sizeof(jsv) *
					    (size_t)n);
					f = enter(J, fn, sp[-n - 1], n, to,
					    JS_UNDEF, to);
				} else
					f = enter(J, fn, sp[-n - 1], n, sp - n,
					    JS_UNDEF, sp - n);
				goto entered;
			}
			if (fn->native != NULL && !fn->bound) {
				note(f, fn->quick != 0 ? NOTE_QUICK +
				    fn->quick : NOTE_ANY);
				r = call_native(J, fn, sp[-n - 1], n, sp - n,
				    JS_UNDEF);
			} else
				r = js_call(J, v, sp[-n - 1], n, sp - n);
		} else {
			if (!js_calls(v))
				no_function(J, f, v, "a function");
			r = js_call(J, v, sp[-n - 1], n, sp - n);
		}
		sp -= n + 1;
		sp[-1] = r;
		GO;
	}
	L_CALLA: {
		struct js_arr *a = js_ptr(sp[-1]);
		jsv r;

		if (!js_calls(sp[-3]))
			no_function(J, f, sp[-3], "a function");
		if (js_is(sp[-3], OBJ_FN) && f->gen == NULL && a->n < 1000 &&
		    sp + a->n < J->stack_end - 1024) {
			struct js_fn *fn = js_ptr(sp[-3]);

			if (fn->code != NULL && !fn->is_class && !fn->code->
			    async && !fn->code->generator) {
				int n = (int)a->n, i;

				/* From here on as if they had been written
				 * there */
				for (i = 0; i < n; i++)
					sp[i - 1] = a->v[i];
				f->sp = sp - 3;
				f = enter(J, fn, sp[-2], n, sp - 1, JS_UNDEF,
				    sp - 1);
				goto entered;
			}
		}
		r = js_call(J, sp[-3], sp[-2], (int)a->n, a->v);
		sp -= 2;
		sp[-1] = r;
		GO;
	}
	L_NEW: {
		int n = (int)A;
		jsv v = sp[-n - 1], r;

		if (!js_is_obj(v) || !(js_obj(v)->c.flags & OBJ_BUILDS))
			no_function(J, f, v, "a constructor");
		if (js_class(js_ptr(v)) == OBJ_FN && ((struct js_fn *)js_ptr(
		    v))->code != NULL && f->gen == NULL) {
			struct js_fn *fn = js_ptr(v);
			jsv self = build_this(J, fn, v);

			f->sp = sp - n - 1;
			f = enter(J, fn, self, n, sp - n, v, sp - n);
			f->makes = true;
			goto entered;
		}
		r = js_construct(J, v, n, sp - n, v);
		sp -= n;
		sp[-1] = r;
		GO;
	}
	L_NEWA: {
		struct js_arr *a = js_ptr(sp[-1]);
		jsv r;

		if (!js_is_obj(sp[-2]) || !(js_obj(sp[-2])->c.flags &
		    OBJ_BUILDS))
			no_function(J, f, sp[-2], "a constructor");
		r = js_construct(J, sp[-2], (int)a->n, a->v, sp[-2]);
		sp--;
		sp[-1] = r;
		GO;
	}
	L_SUPER: L_SUPERA: {
		/* this function, new.target, arguments */
		int n = (w & 255) == OP_SUPERA ? 1 : (int)A;
		struct js_obj *up = js_proto(J, js_obj(sp[-n - 2]));
		struct js_arr *a = (w & 255) == OP_SUPERA ? js_ptr(sp[-1]) :
		    NULL;
		jsv r;

		if (up == NULL || !(up->c.flags & OBJ_BUILDS))
			js_type_error(J, "Super constructor %s of anonymous "
			    "class is not a constructor", up == NULL ? "null" :
			    js_say(J, js_from_obj(up)));
		r = a != NULL ? js_construct(J, js_from_obj(up), (int)a->n,
		    a->v, sp[-n - 1]) : js_construct(J, js_from_obj(up), n,
		    sp - n, sp[-n - 1]);
		sp -= n + 1;
		sp[-1] = r;
		GO;
	}
	L_THISCHECK:
		if (sp[-1] != JS_HOLE)
			js_fail(J, P_REFERENCE_ERROR, "Super constructor may "
			    "only be called once");
		sp--;
		GO;

	/* Jumps */
	L_JMP: JUMP(A); GO;
	L_JT: L_JF: {
		jsv v = *--sp;
		bool t = v == JS_TRUE || (v != JS_FALSE && js_truth(J, v));

		if (t == ((w & 255) == OP_JT))
			JUMP(A);
		GO;
	}
	L_JTK: if (js_truth(J, sp[-1])) JUMP(A); else sp--; GO;
	L_JFK: if (!js_truth(J, sp[-1])) JUMP(A); else sp--; GO;
	L_JNN: if (!js_is_none(sp[-1])) JUMP(A); GO;
	L_JNNK: if (!js_is_none(sp[-1])) JUMP(A); else sp--; GO;
	L_JNU: if (sp[-1] != JS_UNDEF) JUMP(A); else sp--; GO;
	L_LOOP: {
		const void *start;

		if (++f->code->heat >= js_fast_when && way == labels && (start
		    = js_fast_loop(J, f, sp)) != NULL) {
			bool entry = f->entry;
			jsv v = js_fast_run(J, f, start);

			if (entry) {
				J->trap = trap.outer;
				return v;
			}
			f = J->frame;
			LOAD();
			pc++;
			*sp++ = v;
			GO;
		}
		js_tick(J);
		GO;
	}
#define COMPARE(name, how, slow, want) \
	L_##name: { \
		bool r = NUMS ? X how Y : js_truth(J, odd(J, f, slow, \
		    sp[-2], sp[-1])); \
\
		sp -= 2; \
		if (r == (want)) \
			JUMP(A); \
		GO; \
	}
	COMPARE(JLT, <, B_LT, true)
	COMPARE(JNLT, <, B_LT, false)
	COMPARE(JGT, >, B_GT, true)
	COMPARE(JNGT, >, B_GT, false)
	COMPARE(JSAME, ==, B_SAME, true)
	COMPARE(JDIFFER, ==, B_SAME, false)

	/* Operators */
	L_ADD: {
		jsv r;

		if (NUMS)
			r = js_num(X + Y);
		else if (js_is_str(sp[-2]) && js_is_str(sp[-1])) {
			note(f, NOTE_ANY);
			r = js_join(J, sp[-2], sp[-1]);
		} else
			r = odd(J, f, B_ADD, sp[-2], sp[-1]);
		sp--;
		sp[-1] = r;
		GO;
	}
#define MATH(name, how) \
	L_##name: { \
		jsv r = NUMS ? js_num(how) : odd(J, f, B_##name, sp[-2], \
		    sp[-1]); \
\
		sp--; \
		sp[-1] = r; \
		GO; \
	}
	MATH(SUB, X - Y)
	MATH(MUL, X * Y)
	MATH(DIV, X / Y)
	MATH(POW, power(X, Y))
	MATH(AND, int_of(X) & int_of(Y))
	MATH(OR, int_of(X) | int_of(Y))
	MATH(XOR, int_of(X) ^ int_of(Y))
	MATH(SHL, (int32_t)((uint32_t)int_of(X) << (int_of(Y) & 31)))
	MATH(SHR, int_of(X) >> (int_of(Y) & 31))
	MATH(USHR, (uint32_t)int_of(X) >> (int_of(Y) & 31))
	L_MOD: {
		jsv r;

		if (NUMS) {
			double x = X, y = Y;

			/* -0 stays what it is. */
			if (x >= 0 && !signbit(x) && x <= 2147483647 && y >= 1 && y <=
			    2147483647 && x == (int32_t)x && y == (int32_t)y)
				r = js_num((int32_t)x % (int32_t)y);
			else
				r = js_num(fmod(x, y));
		} else
			r = odd(J, f, B_MOD, sp[-2], sp[-1]);
		sp--;
		sp[-1] = r;
		GO;
	}
#define TEST(name, how) \
	L_##name: { \
		jsv r = NUMS ? js_bool(X how Y) : odd(J, f, B_##name, \
		    sp[-2], sp[-1]); \
\
		sp--; \
		sp[-1] = r; \
		GO; \
	}
	TEST(LT, <)
	TEST(GT, >)
	TEST(LE, <=)
	TEST(GE, >=)
	TEST(EQ, ==)
	TEST(NE, !=)
	TEST(SAME, ==)
	TEST(DIFFER, !=)
	L_IN: L_INSTANCE: {
		jsv r = js_binary(J, (w & 255) == OP_IN ? B_IN : B_INSTANCE,
		    sp[-2], sp[-1]);

		sp--;
		sp[-1] = r;
		GO;
	}
	L_NOT: sp[-1] = js_bool(!js_truth(J, sp[-1])); GO;
	L_NEG: {
		jsv v = js_to_numeric(J, sp[-1]);

		if (!js_is_num(sp[-1]))
			note(f, NOTE_ANY);

		v = js_is_big(v) ? js_big_neg(J, v) : js_num(-js_double(v));
		sp[-1] = v;
		GO;
	}
	L_PLUS: {
		double d = js_to_num(J, sp[-1]);

		if (!js_is_num(sp[-1]))
			note(f, NOTE_ANY);
		sp[-1] = js_num(d);
		GO;
	}
	L_TILDE: {
		jsv v = js_to_numeric(J, sp[-1]);

		if (!js_is_num(sp[-1]))
			note(f, NOTE_ANY);
		v = js_is_big(v) ? js_big_op(J, B_SUB, js_big_neg(J, v),
		    js_big(J, 1)) : js_num(~int_of(js_double(v)));
		sp[-1] = v;
		GO;
	}
	L_TYPEOF: sp[-1] = js_typeof(J, sp[-1]); GO;
	L_INC: L_DEC: {
		int by = (w & 255) == OP_INC ? 1 : -1;
		jsv v = sp[-1];

		if (!js_is_num(v)) {
			note(f, NOTE_ANY);
			v = js_to_numeric(J, v);
			if (js_is_big(v)) {
				v = js_big_op(J, B_ADD, v, js_big(J, by));
				sp[-1] = v;
				GO;
			}
		}
		sp[-1] = js_num(js_double(v) + by);
		GO;
	}
	L_INCL: L_DECL: {
		int by = (w & 255) == OP_INCL ? 1 : -1;
		jsv v = reg[A];

		if (!js_is_num(v)) {
			note(f, NOTE_ANY);
			v = js_to_numeric(J, v);
			if (js_is_big(v)) {
				v = js_big_op(J, B_ADD, v, js_big(J, by));
				reg[A] = v;
				GO;
			}
		}
		reg[A] = js_num(js_double(v) + by);
		GO;
	}
	L_NUMERIC:
		if (!js_is_num(sp[-1])) {
			jsv v = js_to_numeric(J, sp[-1]);

			note(f, NOTE_ANY);
			sp[-1] = v;
		}
		GO;

	/* The call that's running */
	L_THIS:
		if (!js_is_obj(f->self) && !f->code->strict)
			f->self = js_is_none(f->self) ? js_from_obj(J->global) :
			    js_from_obj(js_to_obj(J, f->self));
		*sp++ = f->self;
		GO;
	L_TARGET: *sp++ = f->target; GO;
	L_CALLEE: *sp++ = js_from_obj(f->fn); GO;
	L_RETD: {
		/* The value, and this */
		jsv v = js_do_retd(J, f, sp, f->pc);

		sp--;
		sp[-1] = v;
	}
	/* FALLTHROUGH */
	L_RET: {
		jsv v = sp[-1];
		bool entry = f->entry;

		if (f->makes && !js_is_obj(v))
			v = f->self;
		if (f->gen != NULL)
			f->gen->state = GEN_DONE;
		pop(J, f);
		if (entry) {
			J->trap = trap.outer;
			return v;
		}
		f = f->outer;
		LOAD();
		pc++;			/* past the call */
		*sp++ = v;
		GO;
	}
	L_THROW: L_RETHROW: js_throw(J, sp[-1]);

	/* A function has got its frame. */
	entered:
		if (often(J, f)) {
			jsv v = js_fast_run(J, f, f->code->start);

			f = J->frame;
			LOAD();
			pc++;
			*sp++ = v;
			GO;
		}
		LOAD();
		GO;

	/* Loops over things. The slots: what's gone through, and its next */
	L_ITER: {
		struct js_walk k;

		js_walk(J, &k, sp[-1]);
		reg[A] = k.iter;
		reg[A + 1] = k.next;
		sp--;
		GO;
	}
	L_AITER: {
		jsv next, it = js_async_iter(J, sp[-1], &next);

		reg[A] = it;
		reg[A + 1] = next;
		sp--;
		GO;
	}
	L_NEXT: {
		jsv v;

		/* After it, there's a jump for the end. */
		if (js_step(J, &reg[A], &reg[A + 1], &v)) {
			*sp++ = v;
			pc++;
		}
		GO;
	}
	L_ANEXT: {
		jsv it = reg[A], r;

		reg[A] = JS_UNDEF;
		r = js_call(J, reg[A + 1], it, 0, NULL);
		reg[A] = it;
		*sp++ = r;
		GO;
	}
	L_ACHECK: {
		jsv r = sp[-1], it = reg[A];

		reg[A] = JS_UNDEF;
		if (!js_is_obj(r))
			js_type_error(J, "Iterator result %s is not an "
			    "object", js_say(J, r));
		if (js_truth(J, js_get(J, r, NAME(done)))) {
			sp--;
			GO;
		}
		r = js_get(J, r, NAME(value));
		reg[A] = it;
		sp[-1] = r;
		pc++;
		GO;
	}
	L_CLOSE: js_shut(J, &reg[A], reg[A + 1], false); GO;
	L_CLOSEQ: js_shut(J, &reg[A], reg[A + 1], true); GO;
	L_ACLOSE: {
		jsv it = reg[A], r = JS_UNDEF, m;

		reg[A] = JS_UNDEF;
		if (it != JS_UNDEF && !js_is_num(reg[A + 1])) {
			m = js_get(J, it, J->names[N_return_]);
			if (!js_is_none(m))
				r = js_call(J, m, it, 0, NULL);
		}
		*sp++ = r;
		GO;
	}
	L_FORIN: {
		jsv v = names_of(J, sp[-1]);

		reg[A] = v;
		sp--;
		GO;
	}
	L_FORNEXT: {
		jsv v;

		if (names_next(J, reg[A], &v)) {
			*sp++ = v;
			pc++;
		}
		GO;
	}
	L_DNEXT: {
		jsv v;

		js_step(J, &reg[A], &reg[A + 1], &v);
		*sp++ = v;
		GO;
	}
	L_DREST: {
		struct js_arr *a = js_arr_new(J, 0);
		jsv v;

		*sp++ = js_from_obj(a);
		while (js_step(J, &reg[A], &reg[A + 1], &v)) {
			js_push(J, a, v);
			js_tick(J);
		}
		GO;
	}
	L_OREST: {
		struct js_obj *o = js_obj_new(J, P_OBJECT);
		int n = (int)A;

		js_copy(J, o, sp[-n - 1], sp - n, n);
		sp -= n;
		sp[-1] = js_from_obj(o);
		GO;
	}
	L_NEEDOBJ:
		if (js_is_none(sp[-1]))
			js_type_error(J, "Cannot destructure '%s' as it is "
			    "%s.", js_say(J, sp[-1]), js_say(J, sp[-1]));
		GO;

	/* Functions that stop and go on later. The instruction stays the one
	 * where it stopped. */
	L_YIELD: L_YIELDRAW: L_AWAIT: L_INITIAL: {
		struct js_gen *g = f->gen;
		jsv v = JS_UNDEF;

		if (g == NULL)
			js_type_error(J, "Nobody can wait here");
		if ((w & 255) == OP_INITIAL)
			g->state = GEN_YIELD;
		else {
			v = *--sp;
			g->state = (w & 255) == OP_AWAIT ? GEN_AWAIT :
			    GEN_YIELD;
			if (!g->async && (w & 255) == OP_YIELD)
				v = js_result(J, v, false);
		}
		g->pc = (uint32_t)(f->pc - f->code->ins);
		g->reg[g->nreg - 1] = js_num((double)(sp - g->reg));
		pop(J, f);
		J->trap = trap.outer;
		return v;
	}
	L_JRET: GO;
	L_YSTAR: {
		jsv r;

		if (js_is_num(reg[A + 1])) {
			/* A simple array: get what goes through it. */
			jsv it = js_invoke(J, reg[A], SYM(iterator), 0, NULL);

			reg[A] = it;
			it = js_get(J, it, NAME(next));
			reg[A + 1] = it;
		}
		r = delegate(J, &reg[A], sp[-1], f->code->async);
		sp[-1] = r;
		GO;
	}
	L_YSTARGO: {
		jsv r = sp[-1];
		int how = (int)js_double(reg[A + 2]);

		if (!js_is_obj(r))
			js_type_error(J, "Iterator result %s is not an "
			    "object", js_say(J, r));
		if (js_truth(J, js_get(J, r, NAME(done)))) {
			r = js_get(J, r, NAME(value));
			sp[-1] = r;
			if (how == GO_BACK)
				pc++;	/* past the way on: back */
			GO;
		}
		if (f->code->async) {
			r = js_get(J, r, NAME(value));
			sp[-1] = r;
		}
		pc += 2;
		GO;
	}
	L_IMPORT: {
		jsv v = js_module_import(J, f, sp[-1]);

		sp[-1] = v;
		GO;
	}
	L_META: *sp = js_module_about(J, f); sp++; GO;
	L_WITHOBJ: {
		struct js_obj *o = js_to_obj(J, sp[-1]);

		reg[A] = js_from_obj(o);
		sp--;
		GO;
	}
	L_WITHHAS: {
		struct js_obj *o = js_obj(sp[-1]);
		bool has = js_has(J, o, consts[A]);

		if (has) {
			jsv u = js_get(J, sp[-1], SYM(unscopables));

			if (js_is_obj(u) && js_truth(J, js_get(J, u,
			    consts[A])))
				has = false;
		}
		*sp++ = js_bool(has);
		GO;
	}

too_early: {
		/* What's its name? It's where the instruction comes from. */
		const char *s = written(J, f);

		if (s != NULL && (strcmp(s, "this") == 0 || strncmp(s, "super",
		    5) == 0))
			js_fail(J, P_REFERENCE_ERROR, "Must call super "
			    "constructor in derived class before accessing "
			    "'this' or returning from derived constructor");
		js_fail(J, P_REFERENCE_ERROR, "Cannot access '%s' before "
		    "initialization", s != NULL ? s : "it");
	}
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

/* ---- For jsfast.c: single instructions ---- */

#define DO(x) \
jsv \
js_do_##x(js *J, struct js_frame *f, jsv *sp, const uint32_t *pc)
#define CONST(pc) (f->code->consts[*(pc) >> 8])
#define CACHED(pc) (&f->code->cache[(pc)[1]])

DO(getg)
{
	(void)sp;
	f->pc = pc;
	return global_get(J, CONST(pc), CACHED(pc), (*pc & 255) == OP_GETGT);
}

DO(setg)
{
	f->pc = pc;
	global_set(J, CONST(pc), sp[-1], CACHED(pc), (*pc & 255) == OP_SETGS);
	return JS_UNDEF;
}

DO(get)
{
	f->pc = pc;
	if (CONST(pc) == NAME(length) && js_is(sp[-1], OBJ_ARRAY))
		return js_num(((struct js_arr *)js_ptr(sp[-1]))->length);
	return get_cached(J, sp[-1], CONST(pc), CACHED(pc));
}

DO(set)
{
	f->pc = pc;
	set_cached(J, sp[-2], CONST(pc), sp[-1], CACHED(pc), f->code->strict);
	return JS_UNDEF;
}

DO(getx)
{
	jsv o = sp[-2], k = sp[-1];

	f->pc = pc;
	if (js_is_num(k) && js_is(o, OBJ_ARRAY)) {
		struct js_arr *a = js_ptr(o);
		double d = js_double(k);

		if (d >= 0 && d < a->n && (double)(uint32_t)d == d &&
		    a->v[(uint32_t)d] != JS_HOLE)
			return a->v[(uint32_t)d];
	}
	return get_index(J, o, k);
}

DO(setx)
{
	jsv o = sp[-3], k = sp[-2];

	f->pc = pc;
	if (js_is_num(k) && js_is(o, OBJ_ARRAY)) {
		struct js_arr *a = js_ptr(o);
		double d = js_double(k);

		if (d >= 0 && d < a->n && (double)(uint32_t)d == d &&
		    a->v[(uint32_t)d] != JS_HOLE) {
			a->v[(uint32_t)d] = sp[-1];
			return JS_UNDEF;
		}
	}
	set_index(J, o, k, sp[-1], f->code->strict);
	return JS_UNDEF;
}

DO(object)
{
	(void)sp;
	f->pc = pc;
	return js_from_obj(js_obj_new(J, P_OBJECT));
}

/* It has its frame: run it. What goes wrong in there goes to whoever ran f,
 * and that's fine, since nothing here has to be done after it. */
static jsv
run_it(js *J, struct js_frame *f)
{
	if (often(J, f))
		return js_fast_run(J, f, f->code->start);
	f->entry = true;
	return execute(J, f, FROM_HERE);
}

static jsv
any_call(js *J, struct js_frame *f, jsv v, jsv self, int n, jsv *a)
{
	struct js_fn *fn;

	if (js_is(v, OBJ_FN)) {
		fn = js_ptr(v);
		if (fn->code != NULL && !fn->is_class && !fn->code->async &&
		    !fn->code->generator) {
			js_deep(J);
			return run_it(J, enter(J, fn, self, n, a, JS_UNDEF,
			    a));
		}
		if (fn->native != NULL && !fn->bound)
			return call_native(J, fn, self, n, a, JS_UNDEF);
	} else if (!js_calls(v))
		no_function(J, f, v, "a function");
	return js_call(J, v, self, n, a);
}

jsv
js_do_any_call(js *J, jsv *a, int n)
{
	return any_call(J, J->frame, a[-2], a[-1], n, a);
}

DO(call)
{
	int n = (int)(*pc >> 8);

	f->pc = pc;
	f->sp = sp - n - 2;
	return any_call(J, f, sp[-n - 2], sp[-n - 1], n, sp - n);
}

DO(calla)
{
	struct js_arr *a = js_ptr(sp[-1]);

	f->pc = pc;
	if (!js_calls(sp[-3]))
		no_function(J, f, sp[-3], "a function");
	return js_call(J, sp[-3], sp[-2], (int)a->n, a->v);
}

DO(new)
{
	int n = (int)(*pc >> 8);
	jsv v = sp[-n - 1], self;
	struct js_fn *fn;

	f->pc = pc;
	if (!js_is_obj(v) || !(js_obj(v)->c.flags & OBJ_BUILDS))
		no_function(J, f, v, "a constructor");
	fn = js_ptr(v);
	if (js_class(fn) != OBJ_FN || fn->code == NULL)
		return js_construct(J, v, n, sp - n, v);
	js_deep(J);
	self = build_this(J, fn, v);
	f->sp = sp - n - 1;
	f = enter(J, fn, self, n, sp - n, v, sp - n);
	f->makes = true;
	return run_it(J, f);
}

DO(truth)
{
	(void)f, (void)pc;
	return js_truth(J, sp[-1]);
}

DO(same)
{
	f->pc = pc;
	return js_same(J, sp[-2], sp[-1]);
}

DO(binary)
{
	static const uint8_t ops[] = {
#define B(x) [OP_##x] = B_##x,
		B(ADD) B(SUB) B(MUL) B(DIV) B(MOD) B(POW) B(AND) B(OR) B(XOR)
		B(SHL) B(SHR) B(USHR) B(LT) B(GT) B(LE) B(GE) B(EQ) B(NE)
		B(SAME) B(DIFFER)
#undef B
		[OP_JLT] = B_LT, [OP_JNLT] = B_LT, [OP_JGT] = B_GT, [OP_JNGT]
		= B_GT,
	};

	f->pc = pc;
	if ((*pc & 255) == OP_ADD && js_is_str(sp[-2]) && js_is_str(sp[-1]))
		return js_join(J, sp[-2], sp[-1]);
	return js_binary(J, ops[*pc & 255], sp[-2], sp[-1]);
}

DO(typeof)
{
	(void)f, (void)pc;
	return js_typeof(J, sp[-1]);
}

DO(this)
{
	(void)sp;
	f->pc = pc;
	if (!js_is_obj(f->self))
		f->self = js_is_none(f->self) ? js_from_obj(J->global) :
		    js_from_obj(js_to_obj(J, f->self));
	return f->self;
}

/* It has counted already, and now it's time to look at the clock. */
DO(tick)
{
	(void)sp;
	f->pc = pc;
	J->ticks--;
	js_tick(J);
	return JS_UNDEF;
}

/* All bits set: that was the last one. */
DO(next)
{
	jsv v, *at = &f->reg[*pc >> 8];

	(void)sp;
	f->pc = pc;
	return js_step(J, at, at + 1, &v) ? v : ~(jsv)0;
}

DO(fornext)
{
	jsv v;

	(void)sp;
	f->pc = pc;
	return names_next(J, f->reg[*pc >> 8], &v) ? v : ~(jsv)0;
}

DO(def)
{
	struct js_obj *o = js_obj(sp[-2]);
	struct js_cache *c = CACHED(pc);

	f->pc = pc;
	if (js_find(J, o, CONST(pc)) < 0) {
		struct js_shape *was = o->shape;

		js_add(J, o, CONST(pc), sp[-1], PW | PE | PC);
		if (!was->c.more && !o->shape->c.more) {
			c->shape = was;
			c->next = o->shape;
		}
	} else
		js_def(J, o, CONST(pc), sp[-1], PW | PE | PC);
	return JS_UNDEF;
}

/* What a derived class's constructor gives */
DO(retd)
{
	f->pc = pc;
	if (js_is_obj(sp[-2]))
		return sp[-2];
	if (sp[-2] != JS_UNDEF)
		js_type_error(J, "Derived constructors may only return object "
		    "or undefined");
	if (sp[-1] == JS_HOLE)
		js_fail(J, P_REFERENCE_ERROR, "Must call super constructor in "
		    "derived class before accessing 'this' or returning from "
		    "derived constructor");
	return sp[-1];
}

/* Any other one, as the interpreter does it */
DO(step)
{
	f->pc = pc;
	f->sp = sp;
	return execute(J, f, ONLY_ONE);
}

/* Something isn't as usual: the interpreter goes on, up to where the function
 * returns. */
DO(leave)
{
	f->pc = pc;
	f->sp = sp;
	js_fast_lost(f->code, pc);
	js_deep(J);
	f->entry = true;
	return execute(J, f, FROM_HERE);
}
