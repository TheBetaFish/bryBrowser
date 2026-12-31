/* SPDX-License-Identifier: 0BSD */
/* What scripts find ready: numbers, large whole numbers, and Math */
#include <stdio.h>
#include <stdlib.h>

#include "jsint.h"

#define FN(name) static jsv name(js *J, jsv self, int n, jsv *a)
#define UNUSED (void)self, (void)n, (void)a

/* ---- Whole numbers of any size: 32 bits at a time, the low ones first ---- */

struct big {
	struct cell c;			/* more: below zero; len: how many */
	uint32_t d[];
};
enum { BIG_MOST = 1 << 15 };		/* a million bits */

static struct big *
big(jsv v)
{
	return js_ptr(v);
}

static struct big *
big_make(js *J, size_t n)
{
	struct big *b;

	if (n > BIG_MOST + 2)
		js_fail(J, P_RANGE_ERROR, "Maximum BigInt size exceeded");
	b = js_cell(J, CELL_BIG, sizeof(*b) + n * sizeof(uint32_t));
	b->c.len = (uint32_t)n;
	memset(b->d, 0, n * sizeof(uint32_t));
	return b;
}

static jsv
big_done(struct big *b)
{
	while (b->c.len > 0 && b->d[b->c.len - 1] == 0)
		b->c.len--;
	if (b->c.len == 0)
		b->c.more = 0;
	return js_of(JT_BIG, b);
}

bool
js_big_zero(jsv v)
{
	return big(v)->c.len == 0;
}

jsv
js_big(js *J, double d)
{
	struct big *b;
	double x = fabs(d);
	int e;
	uint64_t m;
	uint32_t at, bit;

	if (x < 1)
		return big_done(big_make(J, 0));
	frexp(x, &e);			/* x < 2^e */
	b = big_make(J, (size_t)e / 32 + 3);
	b->c.more = d < 0;
	if (e <= 53) {
		m = (uint64_t)x;
		b->d[0] = (uint32_t)m;
		b->d[1] = (uint32_t)(m >> 32);
		return big_done(b);
	}
	m = (uint64_t)ldexp(x, 53 - e);
	at = (uint32_t)(e - 53) / 32;
	bit = (uint32_t)(e - 53) % 32;
	b->d[at] = (uint32_t)(m << bit);
	b->d[at + 1] = (uint32_t)(m << bit >> 32);
	b->d[at + 2] = bit == 0 ? 0 : (uint32_t)(m >> (64 - bit));
	return big_done(b);
}

/* The nearest one; ties go to the even one */
double
js_big_num(jsv v)
{
	const struct big *b = big(v);
	uint32_t n = b->c.len, i;
	uint64_t m = 0;
	int shift, e;
	double d;
	bool rest = false;

	if (n == 0)
		return 0;
	if (n > 33)
		return b->c.more ? -INFINITY : INFINITY;
	/* The top 64 bits, and whether something is below them */
	shift = __builtin_clz(b->d[n - 1]);
	for (i = 0; i < 3; i++) {
		uint64_t part = i < n ? b->d[n - 1 - i] : 0;
		int to = 32 - (int)i * 32 + shift;

		if (to >= 0)
			m |= part << to;
		else {
			m |= part >> -to;
			rest = rest || (part << (32 + to) & 0xffffffff) != 0;
		}
	}
	for (i = 3; i < n; i++)
		rest = rest || b->d[n - 1 - i] != 0;
	e = (int)n * 32 - shift - 64;
	{
		uint64_t top = m >> 11, low = m & 0x7ff;

		if (low > 0x400 || (low == 0x400 && (rest || (top & 1))))
			top++;
		d = ldexp((double)top, e + 11);
	}
	return b->c.more ? -d : d;
}

static int
size_compare(const struct big *a, const struct big *b)
{
	uint32_t i;

	if (a->c.len != b->c.len)
		return a->c.len < b->c.len ? -1 : 1;
	for (i = a->c.len; i-- > 0;)
		if (a->d[i] != b->d[i])
			return a->d[i] < b->d[i] ? -1 : 1;
	return 0;
}

int
js_big_compare(jsv x, jsv y)
{
	const struct big *a = big(x), *b = big(y);
	int d;

	if (a->c.more != b->c.more)
		return a->c.more ? -1 : 1;
	d = size_compare(a, b);
	return a->c.more ? -d : d;
}

int
js_big_compare_num(jsv x, double d)
{
	const struct big *a = big(x);
	double whole, t;
	uint32_t i;

	if (d != d)
		return 2;
	if (isinf(d))
		return d < 0 ? 1 : -1;
	if ((d < 0) != a->c.more && !(a->c.len == 0 && d == 0))
		return a->c.more ? -1 : d < 0 ? 1 : a->c.len == 0 ? -1 : 1;
	/* Both on the same side of zero: compare from the top. */
	whole = fabs(trunc(d));
	if (a->c.len > 33)
		return a->c.more ? -1 : 1;
	for (i = 33; i-- > 0;) {
		uint32_t digit = i < a->c.len ? a->d[i] : 0;

		t = floor(ldexp(whole, -(int)i * 32));
		if (t != digit)
			return (digit < t) == !a->c.more ? -1 : 1;
		whole -= ldexp(t, (int)i * 32);
	}
	if (fabs(d) > fabs(trunc(d)))
		return a->c.more ? 1 : -1;
	return 0;
}

static jsv
size_add(js *J, const struct big *a, const struct big *b, bool minus)
{
	struct big *r;
	uint64_t carry = 0;
	uint32_t i, n = a->c.len > b->c.len ? a->c.len : b->c.len;

	r = big_make(J, n + 1);
	for (i = 0; i <= n; i++) {
		carry += (uint64_t)(i < a->c.len ? a->d[i] : 0) + (i <
		    b->c.len ? b->d[i] : 0);
		r->d[i] = (uint32_t)carry;
		carry >>= 32;
	}
	r->c.more = minus;
	return big_done(r);
}

/* a must be the larger one. */
static jsv
size_sub(js *J, const struct big *a, const struct big *b, bool minus)
{
	struct big *r = big_make(J, a->c.len);
	int64_t carry = 0;
	uint32_t i;

	for (i = 0; i < a->c.len; i++) {
		carry += (int64_t)a->d[i] - (i < b->c.len ? b->d[i] : 0);
		r->d[i] = (uint32_t)carry;
		carry >>= 32;
	}
	r->c.more = minus;
	return big_done(r);
}

static jsv
add(js *J, jsv x, jsv y, bool sub)
{
	const struct big *a = big(x), *b = big(y);
	bool minus = b->c.more ^ sub;

	if (a->c.more == minus)
		return size_add(J, a, b, minus);
	return size_compare(a, b) >= 0 ? size_sub(J, a, b, a->c.more) :
	    size_sub(J, b, a, minus);
}

jsv
js_big_neg(js *J, jsv v)
{
	const struct big *a = big(v);
	struct big *r = big_make(J, a->c.len);

	memcpy(r->d, a->d, a->c.len * sizeof(uint32_t));
	r->c.more = !a->c.more;
	return big_done(r);
}

static jsv
mul(js *J, jsv x, jsv y)
{
	const struct big *a = big(x), *b = big(y);
	struct big *r = big_make(J, (size_t)a->c.len + b->c.len);
	uint32_t i, k;

	for (i = 0; i < a->c.len; i++) {
		uint64_t carry = 0, by = a->d[i];

		for (k = 0; k < b->c.len; k++) {
			carry += by * b->d[k] + r->d[i + k];
			r->d[i + k] = (uint32_t)carry;
			carry >>= 32;
		}
		r->d[i + k] = (uint32_t)carry;
		js_tick(J);
	}
	r->c.more = a->c.more ^ b->c.more;
	return big_done(r);
}

/* By one digit, in place; what's left over */
static uint32_t
short_div(uint32_t *d, uint32_t n, uint32_t by)
{
	uint64_t left = 0;

	while (n-- > 0) {
		left = left << 32 | d[n];
		d[n] = (uint32_t)(left / by);
		left %= by;
	}
	return (uint32_t)left;
}

/* As on paper: guess each digit from the top two, and correct it. */
static jsv
divide(js *J, jsv x, jsv y, bool rest)
{
	const struct big *a = big(x), *b = big(y);
	struct big *q, *u, *v;
	uint32_t n = b->c.len, m, i, k;
	int s;

	if (n == 0)
		js_fail(J, P_RANGE_ERROR, "Division by zero");
	if (size_compare(a, b) < 0)
		return rest ? x : big_done(big_make(J, 0));
	if (n == 1) {
		uint32_t left;

		q = big_make(J, a->c.len);
		memcpy(q->d, a->d, a->c.len * sizeof(uint32_t));
		left = short_div(q->d, a->c.len, b->d[0]);
		if (rest) {
			q = big_make(J, 1);
			q->d[0] = left;
			q->c.more = a->c.more;
		} else
			q->c.more = a->c.more ^ b->c.more;
		return big_done(q);
	}
	m = a->c.len - n;
	s = __builtin_clz(b->d[n - 1]);
	u = big_make(J, a->c.len + 1);
	v = big_make(J, n);
	q = big_make(J, m + 1);
	for (i = n; i-- > 0;)
		v->d[i] = b->d[i] << s | (s > 0 && i > 0 ? b->d[i - 1] >> (32 -
		    s) : 0);
	u->d[a->c.len] = s > 0 ? a->d[a->c.len - 1] >> (32 - s) : 0;
	for (i = a->c.len; i-- > 0;)
		u->d[i] = a->d[i] << s | (s > 0 && i > 0 ? a->d[i - 1] >> (32 -
		    s) : 0);
	for (i = m + 1; i-- > 0;) {
		uint64_t top = (uint64_t)u->d[i + n] << 32 | u->d[i + n - 1];
		uint64_t guess = top / v->d[n - 1], left = top % v->d[n - 1],
		    carry = 0;
		int64_t t, borrow = 0;

		while (guess >> 32 || guess * v->d[n - 2] > (left << 32 |
		    u->d[i + n - 2])) {
			guess--;
			left += v->d[n - 1];
			if (left >> 32)
				break;
		}
		for (k = 0; k < n; k++) {
			carry += guess * v->d[k];
			t = (int64_t)u->d[i + k] - (uint32_t)carry + borrow;
			u->d[i + k] = (uint32_t)t;
			borrow = t >> 32;
			carry >>= 32;
		}
		t = (int64_t)u->d[i + n] - (int64_t)carry + borrow;
		u->d[i + n] = (uint32_t)t;
		if (t < 0) {
			uint64_t c = 0;

			guess--;
			for (k = 0; k < n; k++) {
				c += (uint64_t)u->d[i + k] + v->d[k];
				u->d[i + k] = (uint32_t)c;
				c >>= 32;
			}
			u->d[i + n] += (uint32_t)c;
		}
		q->d[i] = (uint32_t)guess;
		js_tick(J);
	}
	if (!rest) {
		q->c.more = a->c.more ^ b->c.more;
		return big_done(q);
	}
	for (i = 0; i < n; i++)
		v->d[i] = u->d[i] >> s | (s > 0 ? (uint32_t)((uint64_t)u->d[i +
		    1] << (32 - s)) : 0);
	v->c.more = a->c.more;
	return big_done(v);
}

static jsv
shift(js *J, jsv x, double by)
{
	const struct big *a = big(x);
	struct big *r;
	uint32_t i, words, bits;

	if (a->c.len == 0 || by == 0)
		return x;
	if (by > 0) {
		if (by > BIG_MOST * 32.0)
			js_fail(J, P_RANGE_ERROR, "Maximum BigInt size "
			    "exceeded");
		words = (uint32_t)by / 32;
		bits = (uint32_t)by % 32;
		r = big_make(J, (size_t)a->c.len + words + 1);
		for (i = 0; i < a->c.len; i++) {
			uint64_t t = (uint64_t)a->d[i] << bits;

			r->d[i + words] |= (uint32_t)t;
			r->d[i + words + 1] = (uint32_t)(t >> 32);
		}
		r->c.more = a->c.more;
		return big_done(r);
	}
	by = -by;
	if (by >= a->c.len * 32.0)
		return js_big(J, a->c.more ? -1 : 0);
	words = (uint32_t)by / 32;
	bits = (uint32_t)by % 32;
	r = big_make(J, a->c.len - words);
	{
		bool lost = false;

		for (i = 0; i < words; i++)
			lost = lost || a->d[i] != 0;
		lost = lost || (a->d[words] & ((1u << bits) - 1)) != 0;
		for (i = words; i < a->c.len; i++) {
			uint64_t t = a->d[i] | (uint64_t)(i + 1 < a->c.len ?
			    a->d[i + 1] : 0) << 32;

			r->d[i - words] = (uint32_t)(t >> bits);
		}
		r->c.more = a->c.more;
		x = big_done(r);
		/* Down, also below zero */
		if (a->c.more && lost)
			x = add(J, x, js_big(J, 1), true);
	}
	return x;
}

/* One digit as if it went on forever in two's complement. *carry starts as 1. */
static uint32_t
twos(const struct big *a, uint32_t i, uint32_t *carry)
{
	uint32_t d = i < a->c.len ? a->d[i] : 0;

	if (!a->c.more)
		return d;
	d = ~d + *carry;
	*carry = *carry && d == 0;
	return d;
}

static void
negate(struct big *r)
{
	uint32_t i, carry = 1;

	for (i = 0; i < r->c.len; i++) {
		r->d[i] = ~r->d[i] + carry;
		carry = carry && r->d[i] == 0;
	}
}

static jsv
bits(js *J, int op, jsv x, jsv y)
{
	const struct big *a = big(x), *b = big(y);
	uint32_t n = (a->c.len > b->c.len ? a->c.len : b->c.len) + 1, i, ca = 1,
	    cb = 1;
	struct big *r = big_make(J, n);

	for (i = 0; i < n; i++) {
		uint32_t p = twos(a, i, &ca), q = twos(b, i, &cb);

		r->d[i] = op == B_AND ? p & q : op == B_OR ? p | q : p ^ q;
	}
	if (r->d[n - 1] >> 31) {
		negate(r);
		r->c.more = 1;
	}
	return big_done(r);
}

static jsv
wrap(js *J, jsv x, double count, bool sign)
{
	const struct big *a = big(x);
	struct big *r;
	uint32_t n, i, c = 1, left;

	if (count == 0)
		return js_big(J, 0);
	if (count > a->c.len * 32.0 + 32 && (!a->c.more || sign))
		return x;
	if (count > BIG_MOST * 32.0)
		js_fail(J, P_RANGE_ERROR, "Maximum BigInt size exceeded");
	n = ((uint32_t)count + 31) / 32;
	left = (uint32_t)count % 32;
	r = big_make(J, n);
	for (i = 0; i < n; i++)
		r->d[i] = twos(a, i, &c);
	if (left != 0)
		r->d[n - 1] &= (1u << left) - 1;
	if (sign && (r->d[n - 1] >> ((left + 31) % 32) & 1)) {
		if (left != 0)
			r->d[n - 1] |= ~((1u << left) - 1);
		negate(r);
		r->c.more = 1;
	}
	return big_done(r);
}

static jsv
power(js *J, jsv x, jsv y)
{
	const struct big *b = big(y);
	jsv r = js_big(J, 1);
	uint32_t e;

	if (b->c.more)
		js_fail(J, P_RANGE_ERROR, "Exponent must be non-negative");
	if (b->c.len == 0)
		return r;
	if (big(x)->c.len == 0 || (big(x)->c.len == 1 && big(x)->d[0] == 1))
		return big(x)->c.more && !(b->d[0] & 1) ? r : x;
	if (b->c.len > 1)
		js_fail(J, P_RANGE_ERROR, "Maximum BigInt size exceeded");
	for (e = b->d[0];;) {
		if (e & 1)
			r = mul(J, r, x);
		if ((e >>= 1) == 0)
			return r;
		x = mul(J, x, x);
	}
}

jsv
js_big_op(js *J, int op, jsv a, jsv b)
{
	switch (op) {
	case B_ADD: case B_SUB: return add(J, a, b, op == B_SUB);
	case B_MUL: return mul(J, a, b);
	case B_DIV: case B_MOD: return divide(J, a, b, op == B_MOD);
	case B_POW: return power(J, a, b);
	case B_AND: case B_OR: case B_XOR: return bits(J, op, a, b);
	case B_SHL: return shift(J, a, js_big_num(b));
	case B_SHR: return shift(J, a, -js_big_num(b));
	default: js_type_error(J, "BigInts have no unsigned right shift, use "
	    ">> instead");
	}
}

jsv
js_big_read(js *J, const char *digits, size_t n, int base)
{
	struct big *b = big_make(J, (size_t)((double)n * log2(base) / 32) +
	    2);
	uint32_t used = 1, k;
	size_t i;

	for (i = 0; i < n; i++) {
		uint64_t carry = (uint64_t)hex_digit(digits[i]);

		for (k = 0; k < used; k++) {
			carry += (uint64_t)b->d[k] * (uint32_t)base;
			b->d[k] = (uint32_t)carry;
			carry >>= 32;
		}
		if (carry != 0)
			b->d[used++] = (uint32_t)carry;
		js_tick(J);
	}
	return big_done(b);
}

jsv
js_big_text(js *J, jsv v, int base)
{
	const struct big *a = big(v);
	struct big *left = big_make(J, a->c.len);
	size_t room = (size_t)(a->c.len * 32 / log2(base)) + 12, at = room;
	char *out = js_bytes(J, room);
	uint32_t n = a->c.len, by = (uint32_t)base, count = 1;

	if (n == 0)
		return js_unit(J, '0');
	memcpy(left->d, a->d, n * sizeof(uint32_t));
	while ((uint64_t)by * (uint32_t)base < 0xffffffff) {
		by *= (uint32_t)base;
		count++;
	}
	while (n > 0) {
		uint32_t d = short_div(left->d, n, by), i;

		while (n > 0 && left->d[n - 1] == 0)
			n--;
		for (i = 0; i < count && (n > 0 || d > 0); i++) {
			out[--at] = "0123456789abcdefghijklmnopqrstuvwxyz"[d %
			    (uint32_t)base];
			d /= (uint32_t)base;
		}
		js_tick(J);
	}
	if (a->c.more)
		out[--at] = '-';
	return js_text_n(J, out + at, room - at);
}

/* Undefined if it isn't one */
jsv
js_big_of_text(js *J, jsv s)
{
	const char *p;
	size_t n, i;
	int base = 10;
	bool minus = false, sign = false;
	jsv v;

	p = js_utf8(J, s, &n);
	while (n > 0) {			/* blanks can be several bytes */
		const char *q = p;

		if (!js_blank(utf8_get(&q, p + n)))
			break;
		n -= (size_t)(q - p);
		p = q;
	}
	while (n > 0) {
		const char *q = p + n - 1, *end;

		while (q > p && (*q & 0xc0) == 0x80)
			q--;
		end = q;
		if (!js_blank(utf8_get(&end, p + n)))
			break;
		n = (size_t)(q - p);
	}
	if (n > 2 && p[0] == '0' && !is_digit(p[1])) {
		base = lower(p[1]) == 'x' ? 16 : lower(p[1]) == 'o' ? 8 :
		    lower(p[1]) == 'b' ? 2 : 0;
		if (base == 0)
			return JS_UNDEF;
		p += 2;
		n -= 2;
	} else if (n > 1 && (p[0] == '-' || p[0] == '+')) {
		minus = p[0] == '-';
		sign = true;
		p++;
		n--;
	}
	if (n == 0)
		return sign ? JS_UNDEF : js_big(J, 0);
	for (i = 0; i < n; i++)
		if (hex_digit(p[i]) < 0 || hex_digit(p[i]) >= base)
			return JS_UNDEF;
	v = js_big_read(J, p, n, base);
	return minus ? js_big_neg(J, v) : v;
}

static jsv
to_big(js *J, jsv v)
{
	jsv r;

	v = js_to_prim(J, v, "number");
	if (js_is_big(v))
		return v;
	if (js_is_bool(v))
		return js_big(J, v == JS_TRUE);
	if (js_is_str(v)) {
		r = js_big_of_text(J, v);
		if (r == JS_UNDEF)
			js_fail(J, P_SYNTAX_ERROR, "Cannot convert %s to a "
			    "BigInt", js_utf8(J, v, NULL));
		return r;
	}
	js_type_error(J, "Cannot convert %s to a BigInt", js_say(J, v));
}

uint64_t
js_big_bits(js *J, jsv v)
{
	const struct big *b;
	uint32_t c = 1;
	uint64_t low;

	v = to_big(J, v);
	b = big(v);
	low = twos(b, 0, &c);
	return low | (uint64_t)twos(b, 1, &c) << 32;
}

jsv
js_big_of_bits(js *J, uint64_t v, bool sign)
{
	struct big *b = big_make(J, 2);

	if (sign && (int64_t)v < 0) {
		b->c.more = 1;
		v = 0 - v;
	}
	b->d[0] = (uint32_t)v;
	b->d[1] = (uint32_t)(v >> 32);
	return big_done(b);
}

FN(bigint_new)
{
	jsv v;

	(void)self;
	if (J->target != JS_UNDEF)
		js_type_error(J, "BigInt is not a constructor");
	v = js_to_prim(J, ARG(0), "number");
	if (js_is_num(v)) {
		double d = js_double(v);

		if (!isfinite(d) || d != trunc(d))
			js_fail(J, P_RANGE_ERROR, "The number %s cannot be "
			    "converted to a BigInt because it is not an "
			    "integer", js_say(J, v));
		return js_big(J, d);
	}
	return to_big(J, v);
}

static double
index_of(js *J, jsv v)
{
	double d = js_to_int(J, v);

	if (d < 0 || d > 9007199254740991.0)
		js_fail(J, P_RANGE_ERROR, "Invalid value: not (convertible "
		    "to) a safe integer");
	return d;
}

FN(bigint_wrap)
{
	double count = index_of(J, ARG(0));

	(void)self;
	return wrap(J, to_big(J, ARG(1)), count, J->callee->magic == 0);
}

static int
radix(js *J, jsv v)
{
	double d = v == JS_UNDEF ? 10 : js_to_int(J, v);

	if (d < 2 || d > 36)
		js_fail(J, P_RANGE_ERROR, "toString() radix must be between 2 "
		    "and 36");
	return (int)d;
}

static jsv
grouped(js *J, const char *s)
{
	struct buf b = { 0 };
	size_t whole = strcspn(s, ".eIN"), i;
	bool minus = s[0] == '-';

	for (i = 0; i < whole; i++) {
		if (i > (size_t)minus && (whole - i) % 3 == 0)
			buf_char(&b, ',');
		buf_char(&b, s[i]);
	}
	if (s[whole] == 'I') {
		buf_free(&b);
		return js_text(J, minus ? "-\xe2\x88\x9e" : "\xe2\x88\x9e");
	}
	buf_str(&b, s + whole);
	return js_text_buf(J, &b);
}

FN(bigint_text)
{
	jsv v = js_is(self, OBJ_BIG) ? ((struct js_wrap *)js_ptr(self))->v :
	    self;

	if (!js_is_big(v))
		js_type_error(J, "BigInt.prototype.toString requires that "
		    "'this' be a BigInt");
	if (J->callee->magic == 1)
		return v;
	if (J->callee->magic == 2)
		return grouped(J, js_utf8(J, js_big_text(J, v, 10), NULL));
	return js_big_text(J, v, radix(J, ARG(0)));
}

/* ---- Number ---- */

/* The first so many digits of what it is exactly, and its exponent. Halves go
 * up. */
static int
digits_of(double d, int count, char *out)
{
	char all[1200];
	int e, n, i;

	snprintf(all, sizeof(all), "%.1100e", d);
	e = atoi(strchr(all, 'e') + 1);
	n = 0;
	for (i = 0; all[i] != 'e'; i++)
		if (is_digit(all[i]))
			all[n++] = all[i];
	if (count < 0) {
		out[0] = '\0';
		return e;
	}
	if (all[count] >= '5') {
		for (i = count - 1; i >= 0 && all[i] == '9'; i--)
			all[i] = '0';
		if (i >= 0)
			all[i]++;
		else {
			memmove(all + 1, all, (size_t)count);
			all[0] = '1';
			e++;
			if (count == 0)
				count = 1;
		}
	}
	memcpy(out, all, (size_t)count);
	out[count] = '\0';
	return e;
}

static double
number_of(js *J, jsv v, const char *what)
{
	if (js_is(v, OBJ_NUM))
		v = ((struct js_wrap *)js_ptr(v))->v;
	if (!js_is_num(v))
		js_type_error(J, "Number.prototype.%s requires that 'this' be "
		    "a Number", what);
	return js_double(v);
}

/* The same for usual numbers, without all their digits: what they're made of
 * fits into 128 bits */
static bool
fixed_short(double d, int places, char *out)
{
	static const uint64_t ten[] = { 1, 10, 100, 1000, 10000, 100000, 1000000,
	    10000000, 100000000, 1000000000, 10000000000 };
	unsigned __int128 all;
	uint64_t whole, rest;
	double m = fabs(d);
	int e, i;
	char s[32];
	size_t n = sizeof(s);

	if (places > 10 || !(m < 1e9))
		return false;
	/* d is m / 2^e, and m has no more than 53 bits. */
	m = ldexp(frexp(m, &e), 53);
	e = 53 - e;
	all = (unsigned __int128)(uint64_t)m * ten[places];
	if (e > 100)
		all = 0;	/* it's far less than half */
	else
		all = (all + ((unsigned __int128)1 << (e - 1))) >> e;
	whole = (uint64_t)all / ten[places];
	rest = (uint64_t)all % ten[places];
	s[--n] = '\0';
	for (i = 0; i < places; i++, rest /= 10)
		s[--n] = (char)('0' + rest % 10);
	if (places > 0)
		s[--n] = '.';
	do
		s[--n] = (char)('0' + whole % 10);
	while ((whole /= 10) != 0);
	if (d < 0)
		s[--n] = '-';
	memcpy(out, s + n, sizeof(s) - n);
	return true;
}

static void
fixed(double d, int places, char *out)
{
	char digits[1200], *p = out;
	int e, i, count;

	if (fixed_short(d, places, out))
		return;
	if (d < 0) {
		*p++ = '-';
		d = -d;
	}
	if (d == 0) {
		e = -1;
		count = 0;
		digits[0] = '\0';
	} else {
		e = digits_of(d, 0, digits);
		if (digits[0] != '\0')
			e--;		/* only rounded up to look */
		count = e + 1 + places;
		if (count < 0)
			count = 0, digits[0] = '\0';
		else {
			int was = e;

			e = digits_of(d, count, digits);
			if (e > was && count > 0)
				digits[count++] = '0';
			count = (int)strlen(digits);
			if (count == 0)
				e = -1;
		}
	}
	for (i = e < 0 ? e + 1 : 0; i <= e || i < 1; i++) {
		if (e < 0) {
			*p++ = '0';
			break;
		}
		*p++ = i < count ? digits[i] : '0';
	}
	if (places > 0) {
		*p++ = '.';
		for (i = 1; i <= places; i++) {
			int k = e + i;

			*p++ = k >= 0 && k < count ? digits[k] : '0';
		}
	}
	*p = '\0';
	/* -0.00 only comes from what's below zero. */
}

FN(number_fixed)
{
	double d = number_of(J, self, "toFixed"), places = js_to_int(J,
	    ARG(0));
	char out[1300];

	if (places < 0 || places > 100)
		js_fail(J, P_RANGE_ERROR, "toFixed() digits argument must be "
		    "between 0 and 100");
	if (!isfinite(d) || fabs(d) >= 1e21)
		return js_num_str(J, d);
	fixed(d == 0 ? 0 : d, (int)places, out);
	return js_text(J, out);
}

FN(number_exponential)
{
	double d = number_of(J, self, "toExponential"), places = js_to_int(J,
	    ARG(0));
	char digits[1200], out[300], *p = out;
	int e, count;

	if (!isfinite(d))
		return js_num_str(J, d);
	if (places < 0 || places > 100)
		js_fail(J, P_RANGE_ERROR, "toExponential() argument must be "
		    "between 0 and 100");
	if (d < 0) {
		*p++ = '-';
		d = -d;
	}
	if (ARG(0) == JS_UNDEF) {
		/* As many as it takes */
		for (count = 1; count < 17; count++) {
			snprintf(digits, sizeof(digits), "%.*e", count - 1, d);
			if (strtod(digits, NULL) == d)
				break;
		}
	} else
		count = (int)places + 1;
	if (d == 0) {
		memset(digits, '0', (size_t)count);
		digits[count] = '\0';
		e = 0;
	} else if (ARG(0) == JS_UNDEF) {
		char *q = digits;
		int k = 0;

		snprintf(out + 100, 100, "%.*e", count - 1, d);
		for (q = out + 100; *q != 'e'; q++)
			if (is_digit(*q))
				digits[k++] = *q;
		e = atoi(q + 1);
	} else
		e = digits_of(d, count, digits);
	*p++ = digits[0];
	if (count > 1) {
		*p++ = '.';
		memcpy(p, digits + 1, (size_t)count - 1);
		p += count - 1;
	}
	sprintf(p, "e%c%d", e < 0 ? '-' : '+', abs(e));
	return js_text(J, out);
}

FN(number_precision)
{
	double d = number_of(J, self, "toPrecision"), want;
	char digits[1200], out[300], *p = out;
	int e, count, i;

	if (ARG(0) == JS_UNDEF)
		return js_num_str(J, d);
	want = js_to_int(J, a[0]);
	if (!isfinite(d))
		return js_num_str(J, d);
	if (want < 1 || want > 100)
		js_fail(J, P_RANGE_ERROR, "toPrecision() argument must be "
		    "between 1 and 100");
	count = (int)want;
	if (d < 0) {
		*p++ = '-';
		d = -d;
	}
	if (d == 0) {
		memset(digits, '0', (size_t)count);
		e = 0;
	} else
		e = digits_of(d, count, digits);
	if (e < -6 || e >= count) {
		*p++ = digits[0];
		if (count > 1) {
			*p++ = '.';
			memcpy(p, digits + 1, (size_t)count - 1);
			p += count - 1;
		}
		sprintf(p, "e%c%d", e < 0 ? '-' : '+', abs(e));
		return js_text(J, out);
	}
	if (e < 0) {
		*p++ = '0';
		*p++ = '.';
		for (i = -1; i > e; i--)
			*p++ = '0';
	}
	for (i = 0; i < count; i++) {
		*p++ = digits[i];
		if (i == e && i + 1 < count)
			*p++ = '.';
	}
	*p = '\0';
	return js_text(J, out);
}

/* In another base: as many digits as it takes to tell it from the next one */
static jsv
in_base(js *J, double d, int base)
{
	static const char digit[] = "0123456789abcdefghijklmnopqrstuvwxyz";
	char out[2400];
	int at = 1200, end = 1200;
	double whole, part, delta;
	bool minus = d < 0;

	if (!isfinite(d))
		return js_num_str(J, d);
	d = fabs(d);
	whole = floor(d);
	part = d - whole;
	delta = fmax(0.5 * (nextafter(d, INFINITY) - d), 5e-324);
	if (part >= delta) {
		out[end++] = '.';
		do {
			int k;

			part *= base;
			delta *= base;
			k = (int)part;
			out[end++] = digit[k];
			part -= k;
			if (part > 0.5 || (part == 0.5 && (k & 1))) {
				if (part + delta <= 1)
					continue;
				/* Up: that may go on to the left. */
				for (;;) {
					end--;
					if (out[end] == '.') {
						whole += 1;
						break;
					}
					k = (int)(strchr(digit, out[end]) -
					    digit) + 1;
					if (k < base) {
						out[end++] = digit[k];
						break;
					}
				}
				break;
			}
		} while (part >= delta && end < 2390);
	}
	do {
		double left = fmod(whole, base);

		out[--at] = digit[(int)left];
		whole = (whole - left) / base;
	} while (whole > 0);
	if (minus)
		out[--at] = '-';
	return js_text_n(J, out + at, (size_t)(end - at));
}

FN(number_text)
{
	double d = number_of(J, self, "toString");
	int base = radix(J, ARG(0));

	if (base == 10)
		return js_num_str(J, d);
	return in_base(J, d, base);
}

FN(number_value)
{
	return UNUSED, js_num(number_of(J, self, "valueOf"));
}

/* 1,234.568; the options that are used most are known. */
FN(number_locale)
{
	double d = number_of(J, self, "toLocaleString"), least = 0, most = 3;
	char out[1300], *p;
	jsv v, o = ARG(1), r;
	bool percent = false;
	const char *before = "";

	if (js_is_obj(o)) {
		v = js_get_text(J, o, "style");
		if (js_is_str(v)) {
			const char *s = js_utf8(J, v, NULL);

			percent = strcmp(s, "percent") == 0;
			if (percent)
				most = 0;
			if (strcmp(s, "currency") == 0) {
				static const char *const signs[][2] = {
				    { "USD", "$" }, { "EUR", "\xe2\x82\xac" },
				    { "GBP", "\xc2\xa3" }, { "JPY",
				    "\xc2\xa5" } };
				int i;

				least = most = 2;
				v = js_to_str(J, js_get_text(J, o,
				    "currency"));
				before = js_utf8(J, js_join(J, v, js_text(J,
				    "\xc2\xa0")), NULL);
				for (i = 0; i < 4; i++)
					if (strncmp(before, signs[i][0], 3) ==
					    0)
						before = signs[i][1];
				if (strcmp(before, "\xc2\xa5") == 0)
					least = most = 0;
			}
		}
		v = js_get_text(J, o, "minimumFractionDigits");
		if (v != JS_UNDEF) {
			least = js_to_int(J, v);
			most = fmax(most, least);
		}
		v = js_get_text(J, o, "maximumFractionDigits");
		if (v != JS_UNDEF) {
			most = js_to_int(J, v);
			least = fmin(most, least);
		}
		if (!(least >= 0 && most <= 100))
			js_fail(J, P_RANGE_ERROR, "maximumFractionDigits "
			    "value is out of range.");
		if (js_get_text(J, o, "useGrouping") == JS_FALSE &&
		    isfinite(d) && fabs(d) < 1e21) {
			fixed(d, (int)most, out);
			goto trim;
		}
	}
	if (percent)
		d *= 100;
	if (!isfinite(d) || fabs(d) >= 1e21)
		return grouped(J, js_utf8(J, js_num_str(J, d), NULL));
	fixed(d == 0 ? 0 : d, (int)most, out);
trim:
	p = out + strlen(out);
	while (most > least && p > out && p[-1] == '0') {
		*--p = '\0';
		most--;
	}
	if (p > out && p[-1] == '.')
		p[-1] = '\0';
	r = js_is_obj(o) && js_get_text(J, o, "useGrouping") == JS_FALSE ?
	    js_text(J, out) : grouped(J, out);
	if (before[0] != '\0')
		r = out[0] == '-' ? js_join(J, js_join(J, js_unit(J, '-'),
		    js_text(J, before)), js_part(J, r, 1, js_len(r))) :
		    js_join(J, js_text(J, before), r);
	return percent ? js_join(J, r, js_unit(J, '%')) : r;
}

FN(number_new)
{
	jsv v = js_num(0);
	struct js_wrap *w;

	(void)self;
	if (n > 0) {
		v = js_to_numeric(J, a[0]);
		if (js_is_big(v))
			v = js_num(js_big_num(v));
	}
	if (J->target == JS_UNDEF)
		return v;
	w = js_obj_make(J, OBJ_NUM, sizeof(*w), js_proto_for(J, J->target,
	    P_NUMBER));
	w->v = v;
	return js_from_obj(w);
}

FN(number_is)
{
	jsv v = ARG(0);
	double d;

	(void)self;
	if (J->callee->magic >= 4)		/* the old global ones */
		v = js_num(js_to_num(J, v));
	if (!js_is_num(v))
		return JS_FALSE;
	d = js_double(v);
	switch (J->callee->magic & 3) {
	case 0: return js_bool(d != d);
	case 1: return js_bool(isfinite(d));
	case 2: return js_bool(isfinite(d) && d == trunc(d));
	default: return js_bool(d == trunc(d) && fabs(d) <=
	    9007199254740991.0);
	}
}

FN(parse_int)
{
	jsv v = js_to_str(J, ARG(0));
	const struct js_str *s = js_flat(J, v);
	uint32_t i = 0, len = s->c.len, from;
	int base = js_to_i32(J, ARG(1));
	bool minus = false;
	double d = 0;

	(void)self;
	while (i < len && js_blank(js_unit_at(s, i)))
		i++;
	if (i < len && (js_unit_at(s, i) == '-' || js_unit_at(s, i) == '+'))
		minus = js_unit_at(s, i++) == '-';
	if ((base == 0 || base == 16) && i + 1 < len && js_unit_at(s, i) ==
	    '0' && (js_unit_at(s, i + 1) | 32) == 'x') {
		i += 2;
		base = 16;
	} else if (base == 0)
		base = 10;
	if (base < 2 || base > 36)
		return JS_NAN;
	from = i;
	for (; i < len; i++) {
		unsigned c = js_unit_at(s, i);
		int k = c >= '0' && c <= '9' ? (int)c - '0' : c < 128 &&
		    is_alpha((int)c) ? (int)(c | 32) - 'a' + 10 : 99;

		if (k >= base)
			break;
		d = d * base + k;
	}
	if (i == from)
		return JS_NAN;
	if (d >= 9007199254740992.0 && base == 10 && i - from < 1000) {
		char *t = js_bytes(J, i - from + 1);
		uint32_t k;

		for (k = from; k < i; k++)
			t[k - from] = (char)js_unit_at(s, k);
		t[i - from] = '\0';
		d = strtod(t, NULL);
	} else if (d >= 9007199254740992.0 && base <= 16 && i - from < 1000) {
		char *t = js_bytes(J, i - from + 1);
		uint32_t k;

		for (k = from; k < i; k++)
			t[k - from] = (char)js_unit_at(s, k);
		d = js_big_num(js_big_read(J, t, i - from, base));
	}
	return js_num(minus ? -d : d);
}

FN(parse_float)
{
	jsv v = js_to_str(J, ARG(0));
	const struct js_str *s = js_flat(J, v);
	uint32_t i = 0, len = s->c.len, k = 0, digits = 0;
	char *t;
	double d;

	(void)self;
	while (i < len && js_blank(js_unit_at(s, i)))
		i++;
	t = js_bytes(J, len - i + 1);
	/* Only as much of it as looks like a number */
	if (i < len && (js_unit_at(s, i) == '-' || js_unit_at(s, i) == '+'))
		t[k++] = (char)js_unit_at(s, i++);
	if (len - i >= 8) {
		const char *w = "Infinity";
		uint32_t q = 0;

		while (q < 8 && js_unit_at(s, i + q) == (unsigned)w[q])
			q++;
		if (q == 8)
			return js_num(k > 0 && t[0] == '-' ? -INFINITY :
			    INFINITY);
	}
#define DIGIT(at) ((at) < len && js_unit_at(s, at) >= '0' && js_unit_at(s, at) \
	<= '9')
	for (; DIGIT(i); digits++)
		t[k++] = (char)js_unit_at(s, i++);
	if (i < len && js_unit_at(s, i) == '.') {
		t[k++] = '.';
		i++;
		for (; DIGIT(i); digits++)
			t[k++] = (char)js_unit_at(s, i++);
	}
	if (digits == 0)
		return JS_NAN;
	if (i < len && (js_unit_at(s, i) | 32) == 'e') {
		uint32_t q = i + 1;

		if (q < len && (js_unit_at(s, q) == '-' || js_unit_at(s, q) ==
		    '+'))
			q++;
		if (DIGIT(q)) {
			while (i < q)
				t[k++] = (char)js_unit_at(s, i++);
			while (DIGIT(i))
				t[k++] = (char)js_unit_at(s, i++);
		}
	}
	t[k] = '\0';
	d = js_strtod(t, NULL);
	return js_num(d);
}

/* ---- Math ---- */

FN(math_one)
{
	double x = js_to_num(J, ARG(0));

	(void)self;
	switch (J->callee->magic) {
	case 0: return js_num(fabs(x));
	case 1: return js_num(acos(x));
	case 2: return js_num(acosh(x));
	case 3: return js_num(asin(x));
	case 4: return js_num(asinh(x));
	case 5: return js_num(atan(x));
	case 6: return js_num(atanh(x));
	case 7: return js_num(cbrt(x));
	case 8: return js_num(ceil(x));
	case 9: return js_num(cos(x));
	case 10: return js_num(cosh(x));
	case 11: return js_num(exp(x));
	case 12: return js_num(expm1(x));
	case 13: return js_num(floor(x));
	case 14: return js_num((double)(float)x);
	case 15: return js_num(log(x));
	case 16: return js_num(log1p(x));
	case 17: return js_num(log10(x));
	case 18: return js_num(log2(x));
	case 19:
		/* Halves go up. */
		if (fabs(x) >= 4503599627370496.0 || x != x)
			return js_num(x);
		return js_num(copysign(floor(x) + (x - floor(x) >= 0.5), x));
	case 20: return js_num(x > 0 ? 1 : x < 0 ? -1 : x);
	case 21: return js_num(sin(x));
	case 22: return js_num(sinh(x));
	case 23: return js_num(sqrt(x));
	case 24: return js_num(tan(x));
	case 25: return js_num(tanh(x));
	case 26: return js_num(trunc(x));
	default: {
		uint32_t u = (uint32_t)js_to_i32(J, js_num(x));

		return js_num(u == 0 ? 32 : __builtin_clz(u));
	}
	}
}

FN(math_two)
{
	double x, y;

	(void)self;
	if (J->callee->magic == 2)
		return js_num((int32_t)((uint32_t)js_to_i32(J, ARG(0)) *
		    (uint32_t)js_to_i32(J, ARG(1))));
	x = js_to_num(J, ARG(0));
	y = js_to_num(J, ARG(1));
	if (J->callee->magic == 0)
		return js_num(atan2(x, y));
	return js_binary(J, B_POW, js_num(x), js_num(y));
}

FN(math_most)
{
	bool max = J->callee->magic == 1, none = false;
	double r = max ? -INFINITY : INFINITY;
	int i;

	(void)self;
	for (i = 0; i < n; i++) {
		double x = js_to_num(J, a[i]);

		if (x != x)
			none = true;
		else if (max ? x > r || (x == 0 && r == 0 && !signbit(x)) : x <
		    r || (x == 0 && r == 0 && signbit(x)))
			r = x;
	}
	return none ? JS_NAN : js_num(r);
}

FN(math_hypot)
{
	double most = 0, sum = 0, rest = 0;
	bool none = false, inf = false;
	jsv *v = js_bytes(J, sizeof(jsv) * (size_t)(n + 1));
	int i;

	(void)self;
	for (i = 0; i < n; i++) {
		double x = fabs(js_to_num(J, a[i]));

		inf = inf || isinf(x);
		none = none || x != x;
		most = fmax(most, x);
		v[i] = js_num(x);
	}
	if (inf || none || most == 0)
		return js_num(inf ? INFINITY : none ? NAN : 0);
	for (i = 0; i < n; i++) {
		double x = js_double(v[i]) / most, add = x * x - rest, t = sum +
		    add;

		rest = (t - sum) - add;
		sum = t;
	}
	return js_num(sqrt(sum) * most);
}

FN(math_random)
{
	uint64_t x = J->rnd[0], y = J->rnd[1];

	UNUSED;
	J->rnd[0] = y;
	x ^= x << 23;
	J->rnd[1] = x ^ y ^ (x >> 17) ^ (y >> 26);
	return js_num((double)((J->rnd[1] + y) >> 11) / 9007199254740992.0);
}

void
js_lib_num(js *J)
{
	static const struct js_def on_number[] = {
		{ "isNaN", number_is, 1, 0, 0 },
		{ "isFinite", number_is, 1, 0, 1 },
		{ "isInteger", number_is, 1, 0, 2 },
		{ "isSafeInteger", number_is, 1, 0, 3 },
	}, number_proto[] = {
		{ "toExponential", number_exponential, 1, 0, 0 },
		{ "toFixed", number_fixed, 1, 0, 0 },
		{ "toLocaleString", number_locale, 0, 0, 0 },
		{ "toPrecision", number_precision, 1, 0, 0 },
		{ "toString", number_text, 1, 0, 0 },
		{ "valueOf", number_value, 0, 0, 0 },
	}, global[] = {
		{ "isNaN", number_is, 1, 0, 4 },
		{ "isFinite", number_is, 1, 0, 5 },
		{ "parseInt", parse_int, 2, 0, 0 },
		{ "parseFloat", parse_float, 1, 0, 0 },
	}, on_bigint[] = {
		{ "asIntN", bigint_wrap, 2, 0, 0 },
		{ "asUintN", bigint_wrap, 2, 0, 1 },
	}, bigint_proto[] = {
		{ "toString", bigint_text, 0, 0, 0 },
		{ "valueOf", bigint_text, 0, 0, 1 },
		{ "toLocaleString", bigint_text, 0, 0, 2 },
	}, math[] = {
		{ "atan2", math_two, 2, 0, 0 }, { "pow", math_two, 2, 0, 1 },
		{ "imul", math_two, 2, 0, 2 }, { "min", math_most, 2, 0, 0 },
		{ "max", math_most, 2, 0, 1 }, { "hypot", math_hypot, 2, 0, 0
		}, { "random", math_random, 0, 0, 0 },
	};
	static const char *const ones[] = { "abs", "acos", "acosh", "asin",
	    "asinh", "atan", "atanh", "cbrt", "ceil", "cos", "cosh", "exp",
	    "expm1", "floor", "fround", "log", "log1p", "log10", "log2",
	    "round", "sign", "sin", "sinh", "sqrt", "tan", "tanh", "trunc",
	    "clz32" };
	static const struct { const char *name; double d; } numbers[] = {
		{ "MAX_SAFE_INTEGER", 9007199254740991.0 },
		{ "MIN_SAFE_INTEGER", -9007199254740991.0 },
		{ "MAX_VALUE", 1.7976931348623157e308 },
		{ "MIN_VALUE", 5e-324 }, { "EPSILON", 2.220446049250313e-16 },
		{ "POSITIVE_INFINITY", INFINITY },
		{ "NEGATIVE_INFINITY", -INFINITY }, { "NaN", NAN },
	}, maths[] = {
		{ "E", 2.718281828459045 }, { "LN10", 2.302585092994046 },
		{ "LN2", 0.6931471805599453 }, { "LOG10E", 0.4342944819032518
		}, { "LOG2E", 1.4426950408889634 },
		{ "PI", 3.141592653589793 }, { "SQRT1_2", 0.7071067811865476
		}, { "SQRT2", 1.4142135623730951 },
	};
	struct js_obj *c = (struct js_obj *)js_ctor(J, "Number", number_new, 1,
	    P_NUMBER), *m;
	int i;

	js_defs(J, c, on_number, COUNT(on_number));
	js_defs(J, J->protos[P_NUMBER], number_proto, COUNT(number_proto));
	js_defs(J, J->global, global, COUNT(global));
	for (i = 0; i < COUNT(numbers); i++)
		js_def(J, c, js_atom_text(J, numbers[i].name, strlen(
		    numbers[i].name)), js_num(numbers[i].d), 0);
	/* These two are the same as the global ones. */
	js_def(J, c, js_atom_text(J, "parseInt", 8), js_get_text(J,
	    js_from_obj(J->global), "parseInt"), PW | PC);
	js_def(J, c, js_atom_text(J, "parseFloat", 10), js_get_text(J,
	    js_from_obj(J->global), "parseFloat"), PW | PC);

	c = (struct js_obj *)js_ctor(J, "BigInt", bigint_new, 1, P_BIGINT);
	js_defs(J, c, on_bigint, COUNT(on_bigint));
	js_defs(J, J->protos[P_BIGINT], bigint_proto, COUNT(bigint_proto));
	js_def(J, J->protos[P_BIGINT], SYM(toStringTag), js_text(J, "BigInt"),
	    PC);

	m = js_obj_new(J, P_OBJECT);
	js_def(J, J->global, js_atom_text(J, "Math", 4), js_from_obj(m), PW |
	    PC);
	js_defs(J, m, math, COUNT(math));
	for (i = 0; i < COUNT(ones); i++) {
		struct js_def d = { ones[i], math_one, 1, 0, (uint8_t)i };

		js_defs(J, m, &d, 1);
	}
	for (i = 0; i < COUNT(maths); i++)
		js_def(J, m, js_atom_text(J, maths[i].name, strlen(
		    maths[i].name)), js_num(maths[i].d), 0);
	js_def(J, m, SYM(toStringTag), js_text(J, "Math"), PC);
}
