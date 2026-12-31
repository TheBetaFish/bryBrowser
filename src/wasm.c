/* SPDX-License-Identifier: 0BSD */
/* Reading a WebAssembly module, checking all of it, and translating its
 * functions. */
#include "wasm.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Reading ---- */

struct in {
	const uint8_t *all, *p, *end;
	struct wmodule *m;
	jmp_buf out;
	char *why;
	void *hold;			/* freed if something's wrong */
};

_Noreturn static void fail(struct in *in, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
_Noreturn static void
fail(struct in *in, const char *fmt, ...)
{
	struct buf b = { 0 };
	char text[300];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(text, sizeof(text), fmt, ap);
	va_end(ap);
	buf_printf(&b, "%s @+%zu", text, (size_t)(in->p - in->all));
	in->why = b.p;
	longjmp(in->out, 1);
}

static uint8_t
byte(struct in *in)
{
	if (in->p >= in->end)
		fail(in, "it ends too early");
	return *in->p++;
}

static uint64_t
number(struct in *in, int bits, bool sign)
{
	uint64_t v = 0;
	int at = 0;
	uint8_t c;

	do {
		c = byte(in);
		if (at + 7 > bits) {
			/* The rest has to be nothing, or all sign. */
			int left = bits - at;
			uint8_t rest = (uint8_t)((c & 0x7f) >> (sign ? left - 1
			    : left)), all = (uint8_t)(0x7f >> (sign ? left - 1 :
			    left));

			if ((c & 0x80) != 0)
				fail(in, "a number is too long");
			if (rest != 0 && !(sign && rest == all))
				fail(in, "a number is too large");
		}
		v |= (uint64_t)(c & 0x7f) << at;
		at += 7;
	} while (c & 0x80);
	if (sign && at < 64 && (c & 0x40))
		v |= ~(uint64_t)0 << at;
	return v;
}

static uint32_t u32(struct in *in) { return (uint32_t)number(in, 32, false); }

uint64_t
wasm_leb(const uint8_t **p, bool sign)
{
	uint64_t v = 0;
	int at = 0;
	uint8_t c;

	do {
		c = *(*p)++;
		v |= (uint64_t)(c & 0x7f) << at;
		at += 7;
	} while (c & 0x80);
	if (sign && at < 64 && (c & 0x40))
		v |= ~(uint64_t)0 << at;
	return v;
}

/* How many of something follow. Each takes a byte at least. */
static uint32_t
count(struct in *in, uint32_t most)
{
	uint32_t n = u32(in);

	if (n > (size_t)(in->end - in->p))
		fail(in, "there can't be %u of them", n);
	if (n > most)
		fail(in, "%u are too many", n);
	return n;
}

static bool
is_type(uint8_t t)
{
	return (t >= T_F64 && t <= T_I32) || t == T_FUNC || t == T_EXTERN;
}

static bool is_ref(uint8_t t) { return t == T_FUNC || t == T_EXTERN; }

static uint8_t
type(struct in *in)
{
	uint8_t t = byte(in);

	if (!is_type(t)) {
		in->p--;
		fail(in, "0x%02x is no type that's known", t);
	}
	return t;
}

static char *
name(struct in *in, size_t *n)
{
	uint32_t len = u32(in);
	const char *q, *end;
	char *s;

	if (len > (size_t)(in->end - in->p))
		fail(in, "a name is too long");
	q = (const char *)in->p;
	end = q + len;
	while (q < end) {
		const char *was = q;
		uint32_t c = utf8_get(&q, end);

		if (c == 0xfffd && !(q - was == 3 && memcmp(was, "\357\277\275",
		    3) == 0))
			fail(in, "a name isn't UTF-8");
	}
	s = xmalloc((size_t)len + 1);
	memcpy(s, in->p, len);
	s[len] = '\0';
	in->p += len;
	*n = len;
	return s;
}

static struct wlimits
limits(struct in *in, uint64_t most)
{
	struct wlimits l = { 0 };
	uint8_t how = byte(in);

	if (how > 1)
		fail(in, how == 3 ? "shared memory isn't known" :
		    "0x%02x is no kind of limits", how);
	l.min = u32(in);
	l.max = (uint32_t)most;
	if (how == 1) {
		l.ends = true;
		l.max = u32(in);
		if (l.max < l.min)
			fail(in, "it can't be larger than %u, but not less than "
			    "%u", l.max, l.min);
	}
	if (l.min > most || (l.ends && l.max > most))
		fail(in, "that's too large");
	return l;
}

/* Each signature exists only once, so comparing addresses is enough. */
static struct wsig *
sig_of(const uint8_t *t, int np, int nr)
{
	static struct wsig *all[256];
	struct wsig *s, **row;
	size_t n = (size_t)(np + nr), i;
	uint32_t h = (uint32_t)np;

	for (i = 0; i < n; i++)
		h = h * 31 + t[i];
	row = &all[(h ^ h >> 8) & 255];
	for (s = *row; s != NULL; s = s->next)
		if (s->np == np && s->nr == nr && (n == 0 || memcmp(s->t, t, n)
		    == 0))
			return s;
	s = xmalloc(sizeof(*s));
	s->np = np;
	s->nr = nr;
	s->t = xmalloc(n + 1);
	if (n > 0)
		memcpy(s->t, t, n);
	s->next = *row;
	return *row = s;
}

/* A block that has nothing, or one value of this type as its result */
static const struct wsig *
sig_one(uint8_t t)
{
	static const struct wsig *all[128];

	if (all[t & 127] == NULL)
		all[t & 127] = sig_of(&t, 0, t != T_BLOCK);
	return all[t & 127];
}

/* ---- What's worked out at the start ---- */

static struct wexpr
expr(struct in *in, uint8_t want)
{
	struct wexpr e = { in->p, NULL };
	const struct wmodule *m = in->m;
	uint8_t stack[64], t;
	int n = 0;

	for (;;) {
		uint8_t op = byte(in);
		uint32_t i;

		if (op == 0x0b)
			break;
		t = T_NONE;
		switch (op) {
		case 0x41:
			number(in, 32, true);
			t = T_I32;
			break;
		case 0x42:
			number(in, 64, true);
			t = T_I64;
			break;
		case 0x43: case 0x44:
			t = op == 0x43 ? T_F32 : T_F64;
			if (in->end - in->p < (op == 0x43 ? 4 : 8))
				fail(in, "it ends too early");
			in->p += op == 0x43 ? 4 : 8;
			break;
		case 0x23:
			i = u32(in);
			if (i >= m->nglobals || m->globals[i].mut)
				fail(in, "global %u can't be used here", i);
			t = m->globals[i].type;
			break;
		case 0xd0:
			t = type(in);
			if (!is_ref(t))
				fail(in, "that's no reference");
			break;
		case 0xd2:
			i = u32(in);
			if (i >= m->nfuncs)
				fail(in, "there's no function %u", i);
			m->named[i] = 1;
			t = T_FUNC;
			break;
		case 0x6a: case 0x6b: case 0x6c:
		case 0x7c: case 0x7d: case 0x7e:
			t = op < 0x70 ? T_I32 : T_I64;
			if (n < 2 || stack[n - 1] != t || stack[n - 2] != t)
				fail(in, "a constant has the wrong type");
			n -= 2;
			break;
		default:
			in->p--;
			fail(in, "0x%02x isn't constant", op);
		}
		if (n == COUNT(stack))
			fail(in, "a constant is too complicated");
		stack[n++] = t;
	}
	if (n != 1 || stack[0] != want)
		fail(in, "a constant has the wrong type");
	e.end = in->p;
	return e;
}

/* ---- Translating a function ----
 * It's gone through once, for checking (the module is read) or for making it
 * (it's called for the first time). What's on the stack is known: it's in its
 * own slot, or it's still in a local, or it's a constant. Only where ways come
 * together, everything has to be in its own slot. */

struct val {
	uint8_t type;			/* or T_NONE: any */
	enum { IN_SLOT, IN_LOCAL, IN_K } in;
	uint32_t local;
	uint64_t k;
};

struct block {
	uint8_t op;
	const struct wsig *sig;
	int height;			/* of the stack */
	bool poly;			/* what follows is never reached */
	bool was_off;
	uint32_t start;			/* of a loop */
	uint32_t patches;		/* + 1: words with how far to jump here;
					 * each has the one before it in it */
	uint32_t other;			/* the same for else */
};

struct make {
	struct in *in;
	struct wmodule *m;
	struct wcode *code;		/* or NULL: only look */
	uint8_t *local;			/* types */
	uint32_t nlocals, locals_room;
	struct val *v;
	int n, room, most;
	int loose;			/* so many aren't in their slots */
	struct block *b;
	int nb, b_room;
	bool off;
	uint32_t out_room;
	uint32_t last;			/* + 1: the last instruction, if what it
					 * did can be changed */
	const struct wsig *sig;
};

static void
put(struct make *c, uint32_t w)
{
	struct wcode *o = c->code;

	if (c->off || o == NULL)
		return;
	if (o->n == c->out_room) {
		c->out_room = c->out_room * 2 + 64;
		o->ins = xrealloc(o->ins, (size_t)c->out_room * 4);
	}
	o->ins[o->n++] = w;
}

static void
op_put(struct make *c, uint32_t op, uint32_t d)
{
	put(c, op | d << 16);
	c->last = 0;
}

static uint32_t
slot(const struct make *c, int i)
{
	return c->nlocals + (uint32_t)i;
}

static void
put_k(struct make *c, uint32_t d, uint64_t k)
{
	if (k >> 32 == 0) {
		op_put(c, W_K32, d);
		put(c, (uint32_t)k);
	} else {
		op_put(c, W_K64, d);
		put(c, (uint32_t)k);
		put(c, (uint32_t)(k >> 32));
	}
}

/* Put v into slot d. */
static void
place(struct make *c, const struct val *v, uint32_t own, uint32_t d)
{
	uint32_t from = v->in == IN_LOCAL ? v->local : own;

	if (v->in == IN_K)
		put_k(c, d, v->k);
	else if (from != d) {
		op_put(c, W_MOVE, d);
		put(c, from);
	}
}

static void
home(struct make *c, int i)
{
	struct val *v = &c->v[i];

	if (v->in == IN_SLOT)
		return;
	place(c, v, 0, slot(c, i));
	v->in = IN_SLOT;
	c->loose--;
}

/* All but the topmost ones */
static void
home_all(struct make *c, int but)
{
	int i;

	for (i = c->n - 1 - but; i >= 0 && c->loose > 0; i--)
		home(c, i);
}

static const char *
type_name(uint8_t t)
{
	return t == T_I32 ? "i32" : t == T_I64 ? "i64" : t == T_F32 ? "f32" :
	    t == T_F64 ? "f64" : t == T_FUNC ? "funcref" : t == T_EXTERN ?
	    "externref" : "nothing";
}

static struct val *
push(struct make *c, uint8_t type)
{
	struct val *v;

	if (c->n == c->room) {
		c->room = c->room * 2 + 16;
		c->v = xrealloc(c->v, sizeof(*c->v) * (size_t)c->room);
	}
	v = &c->v[c->n++];
	*v = (struct val){ .type = type };
	if (c->n > c->most)
		c->most = c->n;
	if (slot(c, c->n) > 65000)
		fail(c->in, "a function is too large");
	return v;
}

static struct val
pop(struct make *c, uint8_t want)
{
	const struct block *b = &c->b[c->nb - 1];
	struct val v;

	if (c->n == b->height) {
		if (!b->poly)
			fail(c->in, "a value is missing");
		return (struct val){ .type = want };
	}
	v = c->v[--c->n];
	if (v.in != IN_SLOT)
		c->loose--;
	if (v.type != want && want != T_NONE && v.type != T_NONE)
		fail(c->in, "%s is needed, but it's %s", type_name(want),
		    type_name(v.type));
	if (v.type == T_NONE)
		v.type = want;
	return v;
}

/* Where the value is that was just taken from the stack; it's got to be in some
 * slot. i: which one it was, from the top on */
static uint32_t
where(struct make *c, const struct val *v, int i)
{
	uint32_t own = slot(c, c->n + i);

	if (v->in == IN_LOCAL)
		return v->local;
	if (v->in == IN_K)
		put_k(c, own, v->k);
	return own;
}

static bool
is_small(const struct val *v, bool wide)
{
	return v->in == IN_K && (!wide || (int64_t)v->k == (int32_t)v->k);
}

/* The result of what was just put is on the stack. */
static void
result(struct make *c, uint8_t type, uint32_t at)
{
	push(c, type);
	c->last = c->off || c->code == NULL ? 0 : at + 1;
}

static uint32_t
here(const struct make *c)
{
	return c->code != NULL ? c->code->n : 0;
}

/* op d, a, b, for two of the same type */
static void
two(struct make *c, uint32_t op, uint8_t in, uint8_t out)
{
	struct val b = pop(c, in), a = pop(c, in);
	uint32_t x, y, at;
	bool k = (in == T_I32 || in == T_I64) && is_small(&b, in == T_I64);

	x = where(c, &a, 0);
	y = k ? 0 : where(c, &b, 1);
	at = here(c);
	op_put(c, k ? op + W_TO_K : op, slot(c, c->n));
	if (k) {
		put(c, x);
		put(c, (uint32_t)b.k);
	} else
		put(c, x | y << 16);
	result(c, out, at);
}

static void
one(struct make *c, uint32_t op, uint8_t in, uint8_t out)
{
	struct val a = pop(c, in);
	uint32_t x = where(c, &a, 0), at = here(c);

	op_put(c, op, slot(c, c->n));
	put(c, x);
	result(c, out, at);
}

static bool
is_pair(uint32_t op)
{
	return (op >= W_EQ32 && op <= W_LEU64) || (op >= W_K_EQ32 && op <=
	    W_K_LEU64);
}

static uint32_t
opposite(uint32_t op)
{
	uint32_t first = op >= W_K_EQ32 ? W_K_EQ32 : W_EQ32;

	return first + ((op - first) ^ 1);
}

/* Is it what the last instruction has just compared? */
static bool
compared(const struct make *c, const struct val *v, int i)
{
	uint32_t w;

	if (v->in != IN_SLOT || c->last == 0)
		return false;
	w = c->code->ins[c->last - 1];
	return w >> 16 == slot(c, c->n + i) && is_pair(w & 0xffff);
}

/* Jump if v, which was just taken from the stack, is something (or nothing).
 * Returns where the word is that says how far. */
static uint32_t
jump_if(struct make *c, const struct val *v, bool yes)
{
	uint32_t w[3], op, at;

	if (compared(c, v, 0)) {
		at = c->last - 1;
		memcpy(w, c->code->ins + at, sizeof(w[0]) * 2);
		op = w[0] & 0xffff;
		if (!yes)
			op = opposite(op);
		if (op >= W_K_EQ32) {
			w[2] = c->code->ins[at + 2];
			c->code->n = at;
			op_put(c, op - W_K_EQ32 + W_FIRST_IFK, w[1]);
			put(c, w[2]);
		} else {
			c->code->n = at;
			op_put(c, op - W_EQ32 + W_FIRST_IF, w[1] & 0xffff);
			put(c, w[1] >> 16);
		}
	} else {
		at = where(c, v, 0);
		op_put(c, yes ? W_JUMP_IF : W_JUMP_NOT, at);
	}
	put(c, 0);
	return here(c) - 1;
}

/* The word there says how far it is to a block. */
static void
aim(struct make *c, uint32_t at, struct block *b)
{
	if (c->off || c->code == NULL)
		return;
	c->code->loops |= b->op == 0x03;
	if (b->op == 0x03)
		c->code->ins[at] = (uint32_t)((int32_t)b->start - (int32_t)at);
	else {
		c->code->ins[at] = b->patches;
		b->patches = at + 1;
	}
}

/* Those that jump here */
static void
land(struct make *c, uint32_t list)
{
	c->last = 0;
	while (list != 0 && c->code != NULL) {
		uint32_t at = list - 1;

		list = c->code->ins[at];
		c->code->ins[at] = c->code->n - at;
	}
}

static int
wants(const struct block *b, const uint8_t **t)
{
	bool loop = b->op == 0x03;

	*t = loop ? b->sig->t : b->sig->t + b->sig->np;
	return loop ? b->sig->np : b->sig->nr;
}

/* What a block wants is on the stack: put it into its place. If it's only to
 * be known whether there's something to do, look. */
static bool
carry(struct make *c, const struct block *b, int n, bool look)
{
	int i;

	if (c->off || c->code == NULL)
		return false;
	for (i = 0; i < n; i++) {
		int at = c->n - n + i;
		const struct val *v = &c->v[at];

		if (v->in == IN_SLOT && at == b->height + i)
			continue;
		if (look)
			return true;
		place(c, v, slot(c, at), slot(c, b->height + i));
	}
	return false;
}

/* Look whether these are on the stack, and leave them there. maybe: where
 * nothing is known, it stays so. */
static void
look_at(struct make *c, const uint8_t *t, int n, bool maybe)
{
	const struct block *b = &c->b[c->nb - 1];
	int i;

	for (i = 0; i < n; i++) {
		int at = c->n - 1 - i;
		uint8_t want = t[n - 1 - i];

		if (at < b->height) {
			if (!b->poly)
				fail(c->in, "a value is missing");
			break;
		}
		if (c->v[at].type != want && c->v[at].type != T_NONE)
			fail(c->in, "%s is needed, but it's %s", type_name(want),
			    type_name(c->v[at].type));
	}
	if (b->poly) {
		/* It's never reached. */
		int have = i;

		for (; i < n; i++)
			push(c, T_NONE);
		for (i = 0; i < n; i++) {
			struct val *v = &c->v[c->n - 1 - i];

			if (!maybe)
				v->type = t[n - 1 - i];
			else
				v->type = i < have ? v[have - n].type : T_NONE;
		}
	}
}

static void
check(struct make *c, const uint8_t *t, int n)
{
	look_at(c, t, n, false);
}

static void
never(struct make *c)
{
	struct block *b = &c->b[c->nb - 1];

	while (c->n > b->height)
		if (c->v[--c->n].in != IN_SLOT)
			c->loose--;
	b->poly = true;
	c->off = true;
	c->last = 0;
}

static void
go_back(struct make *c)
{
	int n = c->sig->nr, i;

	check(c, c->sig->t + c->sig->np, n);
	if (n == 1 && !c->off && c->code != NULL) {
		const struct val *v = &c->v[c->n - 1];

		if (v->in == IN_K)
			home(c, c->n - 1);
		op_put(c, W_BACK, v->in == IN_LOCAL ? v->local : slot(c, c->n -
		    1));
		return;
	}
	for (i = 0; i < n && !c->off; i++)
		home(c, c->n - n + i);
	op_put(c, W_BACK, slot(c, c->n - n));
}

static struct block *
target(struct make *c, uint32_t up)
{
	if (up >= (uint32_t)c->nb)
		fail(c->in, "there's no block %u", up);
	return &c->b[c->nb - 1 - (int)up];
}

static void
jump_to(struct make *c, struct block *b)
{
	const uint8_t *t;
	int n = wants(b, &t);

	check(c, t, n);
	if (b == c->b) {
		go_back(c);
		return;
	}
	carry(c, b, n, false);
	op_put(c, W_JUMP, 0);
	put(c, 0);
	aim(c, here(c) - 1, b);
}

static void
jump_some(struct make *c, struct block *b)
{
	struct val v = pop(c, T_I32), was = { 0 };
	const uint8_t *t;
	int n = wants(b, &t), loose = c->loose, i;
	uint32_t at;

	check(c, t, n);
	if (b != c->b && !carry(c, b, n, true)) {
		at = jump_if(c, &v, true);
		aim(c, at, b);
		return;
	}
	for (i = 0; i < n && b == c->b && n > 1; i++)
		home(c, c->n - n + i);
	at = jump_if(c, &v, false);
	if (b == c->b) {
		/* If one is put into its place there, it isn't on this way. */
		if (n == 1 && c->n > 0)
			was = c->v[c->n - 1];
		go_back(c);
		if (n == 1 && c->n > 0) {
			c->v[c->n - 1] = was;
			c->loose = loose;
		}
	} else {
		carry(c, b, n, false);
		op_put(c, W_JUMP, 0);
		put(c, 0);
		aim(c, here(c) - 1, b);
	}
	if (!c->off && c->code != NULL)
		c->code->ins[at] = c->code->n - at;
	c->last = 0;
}

static void
jump_table(struct make *c)
{
	uint32_t n = count(c->in, 65520), i, at, first, *up;
	struct val v = pop(c, T_I32);
	const uint8_t *t;
	int many = -1, k;

	up = c->in->hold = xmalloc(((size_t)n + 1) * 4);
	for (i = 0; i <= n; i++) {
		k = wants(target(c, up[i] = u32(c->in)), &t);
		if (many >= 0 && k != many)
			fail(c->in, "blocks want different values");
		many = k;
		look_at(c, t, k, true);
	}
	if (!c->off && c->code != NULL) {
		/* They have to be the same on all of the ways. */
		for (k = 0; k < many; k++)
			home(c, c->n - many + k);
		at = where(c, &v, 0);
		op_put(c, W_JUMP_TABLE, at);
		put(c, n);
		first = here(c);
		for (i = 0; i <= n; i++)
			put(c, 0);
		for (i = 0; i <= n; i++) {
			struct block *b = target(c, up[i]);

			if (b != c->b && !carry(c, b, many, true)) {
				aim(c, first + i, b);
				continue;
			}
			c->code->ins[first + i] = here(c) - (first + i);
			if (b == c->b) {
				go_back(c);
				continue;
			}
			carry(c, b, many, false);
			op_put(c, W_JUMP, 0);
			put(c, 0);
			aim(c, here(c) - 1, b);
		}
	}
	c->in->hold = NULL;
	free(up);
	never(c);
}

static void
open(struct make *c, uint8_t op, const struct wsig *sig)
{
	struct block *b;

	if (c->nb == c->b_room) {
		c->b_room = c->b_room * 2 + 8;
		c->b = xrealloc(c->b, sizeof(*c->b) * (size_t)c->b_room);
	}
	b = &c->b[c->nb++];
	memset(b, 0, sizeof(*b));
	b->op = op;
	b->sig = sig;
	b->was_off = c->off;
	b->height = c->n - b->sig->np;
	b->start = here(c);
	c->last = 0;
}

static void
open_read(struct make *c, uint8_t op)
{
	struct in *in = c->in;
	const struct wsig *sig;
	uint8_t t = in->p < in->end ? *in->p : 0;
	struct val v = { 0 };
	uint32_t at = 0;

	if (t == T_BLOCK || is_type(t)) {
		in->p++;
		sig = sig_one(t);
	} else {
		int64_t i = (int64_t)number(in, 33, true);

		if (i < 0 || i >= c->m->ntypes)
			fail(in, "there's no type %lld", (long long)i);
		sig = c->m->types[i];
	}
	if (op == 0x04) {
		home_all(c, 1);
		v = pop(c, T_I32);
	} else
		home_all(c, 0);
	check(c, sig->t, sig->np);
	if (op == 0x04)
		at = jump_if(c, &v, false);
	open(c, op, sig);
	if (op == 0x04 && !c->off && c->code != NULL) {
		c->code->ins[at] = 0;
		c->b[c->nb - 1].other = at + 1;
	}
}

/* What a block leaves behind */
static void
leave(struct make *c, struct block *b)
{
	const uint8_t *t = b->sig->t + b->sig->np;
	int n = b->sig->nr;

	check(c, t, n);
	if (c->n != b->height + n)
		fail(c->in, "there are values left");
	if (!b->poly)
		carry(c, b, n, false);
	while (c->n > b->height)
		if (c->v[--c->n].in != IN_SLOT)
			c->loose--;
}

static void
turn_else(struct make *c)
{
	struct block *b = &c->b[c->nb - 1];
	int i;

	if (b->op != 0x04)
		fail(c->in, "there's no if for this else");
	leave(c, b);
	if (!c->off) {
		op_put(c, W_JUMP, 0);
		put(c, 0);
		aim(c, here(c) - 1, b);
	}
	c->off = b->was_off;
	land(c, b->other);
	b->other = 0;
	b->op = 0x05;
	b->poly = false;
	for (i = 0; i < b->sig->np; i++)
		push(c, b->sig->t[i]);
}

/* True if that was the end of the function */
static bool
shut(struct make *c)
{
	struct block *b = &c->b[c->nb - 1];
	int i;

	if (c->nb == 1) {
		/* Others don't jump here: they go back by themselves. */
		if (!b->poly || !c->off)
			go_back(c);
		check(c, b->sig->t + b->sig->np, b->sig->nr);
		if (c->n != b->sig->nr)
			fail(c->in, "there are values left");
		return true;
	}
	leave(c, b);
	if (b->op == 0x04 && (b->sig->np != b->sig->nr || memcmp(b->sig->t,
	    b->sig->t + b->sig->np, (size_t)b->sig->np) != 0))
		fail(c->in, "an if without else can't have a result");
	c->off = b->was_off;
	land(c, b->patches);
	land(c, b->other);
	c->nb--;
	for (i = 0; i < b->sig->nr; i++)
		push(c, b->sig->t[b->sig->np + i]);
	return false;
}

static void
call(struct make *c, uint32_t op, const struct wsig *sig, uint32_t x,
    uint32_t y)
{
	int i, n;

	check(c, sig->t, sig->np);
	/* They have to be in a row. Those below can stay where they are: the
	 * locals aren't touched. */
	for (i = c->n - sig->np; i < c->n; i++)
		if (i >= 0)
			home(c, i);
	n = c->n - sig->np;
	op_put(c, op, slot(c, n));
	put(c, x);
	if (op == W_CALL_TABLE)
		put(c, y);
	for (i = 0; i < sig->np; i++)
		pop(c, T_NONE);
	for (i = 0; i < sig->nr; i++)
		push(c, sig->t[sig->np + i]);
}

static void
set_local(struct make *c, uint32_t i, bool tee)
{
	struct val v = pop(c, c->local[i]);
	uint32_t own = slot(c, c->n);
	int k;

	/* Others that are still in there */
	for (k = c->n - 1; k >= 0 && c->loose > 0; k--)
		if (c->v[k].in == IN_LOCAL && c->v[k].local == i)
			home(c, k);
	if (!c->off && c->code != NULL) {
		if (v.in == IN_SLOT && c->last != 0 && c->code->ins[c->last -
		    1] >> 16 == own) {
			uint32_t *w = &c->code->ins[c->last - 1];

			*w = (*w & 0xffff) | i << 16;
		} else
			place(c, &v, own, i);
	}
	c->last = 0;
	if (tee) {
		push(c, c->local[i]);
		c->v[c->n - 1].in = IN_LOCAL;
		c->v[c->n - 1].local = i;
		c->loose++;
	}
}

static uint32_t
address(struct make *c, int most)
{
	struct in *in = c->in;
	uint32_t align = u32(in);

	if (!c->m->has_memory)
		fail(in, "there's no memory");
	if (align > (uint32_t)most)
		fail(in, "it can't be aligned to that");
	return u32(in);
}

static void
load(struct make *c, uint32_t op, uint8_t t, int most)
{
	uint32_t off = address(c, most), x, at;
	struct val a = pop(c, T_I32);

	x = where(c, &a, 0);
	at = here(c);
	op_put(c, op, slot(c, c->n));
	put(c, x);
	put(c, off);
	result(c, t, at);
}

static void
store(struct make *c, uint32_t op, uint8_t t, int most)
{
	uint32_t off = address(c, most), x, y;
	struct val v = pop(c, t), a = pop(c, T_I32);

	x = where(c, &a, 0);
	y = where(c, &v, 1);
	op_put(c, op, y);
	put(c, x);
	put(c, off);
}

static uint32_t
want_table(struct make *c, uint32_t i)
{
	if (i >= c->m->ntables)
		fail(c->in, "there's no table %u", i);
	return i;
}

/* Those that take their values from their slots: x and y go with it. */
static void
large(struct make *c, uint32_t op, const char *in, uint8_t ref, uint8_t out,
    uint32_t x, uint32_t y)
{
	int n = (int)strlen(in), i;

	for (i = c->n - n; i < c->n; i++)
		if (i >= 0)
			home(c, i);
	for (i = n - 1; i >= 0; i--)
		pop(c, in[i] == 'r' ? ref : T_I32);
	op_put(c, op, slot(c, c->n));
	put(c, x);
	put(c, y);
	if (out != T_NONE)
		push(c, out);
}

static void
more(struct make *c)
{
	struct in *in = c->in;
	struct wmodule *m = c->m;
	uint32_t op = u32(in), x, y;
	static const uint8_t to[] = { T_I32, T_I32, T_I32, T_I32, T_I64, T_I64,
	    T_I64, T_I64 };

	if (op < 8) {
		one(c, W_SAT_F_S32 + op, op & 2 ? T_F64 : T_F32, to[op]);
		return;
	}
	if (op >= 8 && op <= 11 && op != 9 && !m->has_memory)
		fail(in, "there's no memory");
	switch (op) {
	case 8: case 9:
		x = u32(in);
		if (op == 8 && byte(in) != 0)
			fail(in, "there's only one memory");
		if (!m->counted)
			fail(in, "it isn't said how many data there are");
		if (x >= m->ndatas)
			fail(in, "there's no data %u", x);
		large(c, op == 8 ? W_MEM_INIT : W_DATA_DROP, op == 8 ? "iii" :
		    "", 0, T_NONE, x, 0);
		break;
	case 10:
		if (byte(in) != 0 || byte(in) != 0)
			fail(in, "there's only one memory");
		large(c, W_MEM_COPY, "iii", 0, T_NONE, 0, 0);
		break;
	case 11:
		if (byte(in) != 0)
			fail(in, "there's only one memory");
		large(c, W_MEM_FILL, "iii", 0, T_NONE, 0, 0);
		break;
	case 12: case 13:
		x = u32(in);
		y = op == 12 ? want_table(c, u32(in)) : 0;
		if (x >= m->nelems)
			fail(in, "there are no elements %u", x);
		if (op == 12 && m->elems[x].type != m->tables[y].type)
			fail(in, "the types of a table are different");
		large(c, op == 12 ? W_TABLE_INIT : W_ELEM_DROP, op == 12 ?
		    "iii" : "", 0, T_NONE, x, y);
		break;
	case 14:
		x = want_table(c, u32(in));
		y = want_table(c, u32(in));
		if (m->tables[x].type != m->tables[y].type)
			fail(in, "the types of a table are different");
		large(c, W_TABLE_COPY, "iii", 0, T_NONE, x, y);
		break;
	case 15:
		x = want_table(c, u32(in));
		large(c, W_TABLE_GROW, "ri", m->tables[x].type, T_I32, x, 0);
		break;
	case 16:
		x = want_table(c, u32(in));
		large(c, W_TABLE_SIZE, "", 0, T_I32, x, 0);
		break;
	case 17:
		x = want_table(c, u32(in));
		large(c, W_TABLE_FILL, "iri", m->tables[x].type, T_NONE, x, 0);
		break;
	default:
		fail(in, "0xfc 0x%02x isn't known", op);
	}
}

/* What to do with the simple ones */
struct plain { uint16_t op; uint8_t two, in, out, align; };
#define T_U32 T_I32
#define T_U64 T_I64
#define T_B32 T_F32		/* only its bits matter */
#define T_B64 T_F64
static const struct plain plain[256] = {
#define X(n, i, e) [i] = { W_##n, 2, T_I32, T_I32, 0 },
	W_BIN32(X) W_CMP32(X)
#undef X
#define X(n, i, e) [i] = { W_##n, 2, T_I64, T_I64, 0 },
	W_BIN64(X)
#undef X
#define X(n, i, e) [i] = { W_##n, 2, T_I64, T_I32, 0 },
	W_CMP64(X)
#undef X
#define X(n, i) [i] = { W_##n, 2, i < 0x7f ? T_I32 : T_I64, i < 0x7f ? T_I32 : \
	T_I64, 0 },
	W_DIV(X)
#undef X
#define X(n, i, e) [i] = { W_##n, 2, T_F32, T_F32, 0 },
	W_FBIN(X)
#undef X
#define X(n, i, e) [i] = { W_##n, 2, T_F64, T_F64, 0 },
	W_DBIN(X)
#undef X
#define X(n, i, e) [i] = { W_##n, 2, T_F32, T_I32, 0 },
	W_FCMP(X)
#undef X
#define X(n, i, e) [i] = { W_##n, 2, T_F64, T_I32, 0 },
	W_DCMP(X)
#undef X
#define X(n, i, f, t, e) [i & 255] = { i < 256 ? W_##n : 0, i < 256 ? 1 : 0, \
	T_##f, T_##t, 0 },
	W_ONE(X)
#undef X
#define X(n, i, f, t, c, e) [i] = { W_##n, 1, T_##f, T_##t, 0 },
	W_CUT(X)
#undef X
	/* Loading (3) and storing (4) */
	[0x28] = { W_LOAD32, 3, 0, T_I32, 2 },
	[0x29] = { W_LOAD64, 3, 0, T_I64, 3 },
	[0x2a] = { W_LOAD32, 3, 0, T_F32, 2 },
	[0x2b] = { W_LOAD64, 3, 0, T_F64, 3 },
	[0x2c] = { W_LOAD8S32, 3, 0, T_I32, 0 },
	[0x2d] = { W_LOAD8U32, 3, 0, T_I32, 0 },
	[0x2e] = { W_LOAD16S32, 3, 0, T_I32, 1 },
	[0x2f] = { W_LOAD16U32, 3, 0, T_I32, 1 },
	[0x30] = { W_LOAD8S64, 3, 0, T_I64, 0 },
	[0x31] = { W_LOAD8U32, 3, 0, T_I64, 0 },
	[0x32] = { W_LOAD16S64, 3, 0, T_I64, 1 },
	[0x33] = { W_LOAD16U32, 3, 0, T_I64, 1 },
	[0x34] = { W_LOAD32S64, 3, 0, T_I64, 2 },
	[0x35] = { W_LOAD32, 3, 0, T_I64, 2 },
	[0x36] = { W_STORE32, 4, T_I32, 0, 2 },
	[0x37] = { W_STORE64, 4, T_I64, 0, 3 },
	[0x38] = { W_STORE32, 4, T_F32, 0, 2 },
	[0x39] = { W_STORE64, 4, T_F64, 0, 3 },
	[0x3a] = { W_STORE8, 4, T_I32, 0, 0 },
	[0x3b] = { W_STORE16, 4, T_I32, 0, 1 },
	[0x3c] = { W_STORE8, 4, T_I64, 0, 0 },
	[0x3d] = { W_STORE16, 4, T_I64, 0, 1 },
	[0x3e] = { W_STORE32, 4, T_I64, 0, 2 },
};

/* One instruction. True if it was the last one */
static bool
step(struct make *c)
{
	struct in *in = c->in;
	struct wmodule *m = c->m;
	uint8_t op = byte(in);
	const struct plain *q = &plain[op];
	struct val a, b, v;
	struct block *k;
	uint32_t i, x, y, z, at;

	if (q->two != 0) {
		if (q->two == 2)
			two(c, q->op, q->in, q->out);
		else if (q->two == 1)
			one(c, q->op, q->in, q->out);
		else if (q->two == 3)
			load(c, q->op, q->out, q->align);
		else
			store(c, q->op, q->in, q->align);
		return false;
	}
	switch (op) {
	case 0x00:
		op_put(c, W_STOP, 0);
		never(c);
		break;
	case 0x01:
		break;
	case 0x02: case 0x03: case 0x04:
		open_read(c, op);
		break;
	case 0x05:
		turn_else(c);
		break;
	case 0x0b:
		return shut(c);
	case 0x0c:
		jump_to(c, target(c, u32(in)));
		never(c);
		break;
	case 0x0d:
		k = target(c, u32(in));
		jump_some(c, k);
		break;
	case 0x0e:
		jump_table(c);
		break;
	case 0x0f:
		go_back(c);
		never(c);
		break;
	case 0x10:
		i = u32(in);
		if (i >= m->nfuncs)
			fail(in, "there's no function %u", i);
		call(c, W_CALL, m->funcs[i], i, 0);
		break;
	case 0x11:
		i = u32(in);
		if (i >= m->ntypes)
			fail(in, "there's no type %u", i);
		x = want_table(c, u32(in));
		if (m->tables[x].type != T_FUNC)
			fail(in, "that table isn't for functions");
		v = pop(c, T_I32);
		if (v.in == IN_LOCAL)
			y = v.local;
		else
			y = where(c, &v, 0);
		if (x > 65535)
			fail(in, "there are too many tables");
		call(c, W_CALL_TABLE, m->types[i], i, x | y << 16);
		break;
	case 0x1a:
		pop(c, T_NONE);
		break;
	case 0x1b: case 0x1c:
		if (op == 0x1c) {
			if (u32(in) != 1)
				fail(in, "select has only one result");
			i = type(in);
		} else
			i = T_NONE;
		v = pop(c, T_I32);
		b = pop(c, (uint8_t)i);
		a = pop(c, (uint8_t)i);
		if (op == 0x1b) {
			if (is_ref(a.type) || is_ref(b.type))
				fail(in, "select needs numbers");
			if (a.type != b.type && a.type != T_NONE && b.type !=
			    T_NONE)
				fail(in, "select needs two of the same type");
		}
		z = where(c, &v, 2);
		x = where(c, &a, 0);
		y = where(c, &b, 1);
		at = here(c);
		op_put(c, W_SELECT, slot(c, c->n));
		put(c, x | y << 16);
		put(c, z);
		result(c, a.type != T_NONE ? a.type : b.type, at);
		break;
	case 0x20: case 0x21: case 0x22:
		i = u32(in);
		if (i >= c->nlocals)
			fail(in, "there's no local %u", i);
		if (op != 0x20) {
			set_local(c, i, op == 0x22);
			break;
		}
		push(c, c->local[i]);
		if (!c->off) {
			c->v[c->n - 1].in = IN_LOCAL;
			c->v[c->n - 1].local = i;
			c->loose++;
		}
		break;
	case 0x23:
		i = u32(in);
		if (i >= m->nglobals)
			fail(in, "there's no global %u", i);
		at = here(c);
		op_put(c, W_GLOBAL, slot(c, c->n));
		put(c, i);
		result(c, m->globals[i].type, at);
		break;
	case 0x24:
		i = u32(in);
		if (i >= m->nglobals || !m->globals[i].mut)
			fail(in, "global %u can't be set", i);
		v = pop(c, m->globals[i].type);
		x = where(c, &v, 0);
		op_put(c, W_SET_GLOBAL, x);
		put(c, i);
		break;
	case 0x25: case 0x26:
		i = want_table(c, u32(in));
		if (op == 0x25) {
			a = pop(c, T_I32);
			x = where(c, &a, 0);
			op_put(c, W_TABLE_GET, slot(c, c->n));
			put(c, x);
			put(c, i);
			push(c, m->tables[i].type);
		} else {
			v = pop(c, m->tables[i].type);
			a = pop(c, T_I32);
			x = where(c, &a, 0);
			y = where(c, &v, 1);
			op_put(c, W_TABLE_SET, y);
			put(c, x);
			put(c, i);
		}
		break;
	case 0x3f: case 0x40:
		if (byte(in) != 0)
			fail(in, "there's only one memory");
		if (!m->has_memory)
			fail(in, "there's no memory");
		if (op == 0x3f) {
			at = here(c);
			op_put(c, W_SIZE, slot(c, c->n));
			result(c, T_I32, at);
		} else
			one(c, W_GROW, T_I32, T_I32);
		break;
	case 0x41: case 0x42: case 0x43: case 0x44: {
		uint64_t n = 0;

		if (op == 0x41)
			n = (uint32_t)number(in, 32, true);
		else if (op == 0x42)
			n = number(in, 64, true);
		else {
			size_t many = op == 0x43 ? 4 : 8;

			if ((size_t)(in->end - in->p) < many)
				fail(in, "it ends too early");
			memcpy(&n, in->p, many);
			in->p += many;
		}
		push(c, (uint8_t)(T_I32 - (op - 0x41)));
		if (!c->off) {
			c->v[c->n - 1].in = IN_K;
			c->v[c->n - 1].k = n;
			c->loose++;
		}
		break;
	}
	case 0x45: {
		v = pop(c, T_I32);
		if (compared(c, &v, 0)) {
			uint32_t *w = &c->code->ins[c->last - 1];

			*w = (*w & 0xffff0000) | opposite(*w & 0xffff);
			at = c->last - 1;
		} else {
			x = where(c, &v, 0);
			at = here(c);
			op_put(c, W_K_EQ32, slot(c, c->n));
			put(c, x);
			put(c, 0);
		}
		result(c, T_I32, at);
		break;
	}
	case 0xbc: case 0xbd: case 0xbe: case 0xbf: {
		/* The same bits as another type */
		static const uint8_t from[] = { T_F32, T_F64, T_I32, T_I64 },
		    to[] = { T_I32, T_I64, T_F32, T_F64 };

		v = pop(c, from[op - 0xbc]);
		push(c, to[op - 0xbc]);
		if (v.in != IN_SLOT) {
			c->v[c->n - 1] = v;
			c->v[c->n - 1].type = to[op - 0xbc];
			c->loose++;
		}
		break;
	}
	case 0xd0:
		i = type(in);
		if (!is_ref((uint8_t)i))
			fail(in, "that's no reference");
		put_k(c, slot(c, c->n), i == T_FUNC ? 0 : JS_NULL);
		push(c, (uint8_t)i);
		break;
	case 0xd1:
		v = pop(c, T_NONE);
		if (v.type != T_NONE && !is_ref(v.type))
			fail(in, "that's no reference");
		/* Two words are compared: the null of scripts isn't 0. */
		x = where(c, &v, 0);
		if (v.type != T_EXTERN) {
			at = here(c);
			op_put(c, W_K_EQ64, slot(c, c->n));
			put(c, x);
			put(c, 0);
		} else {
			put_k(c, slot(c, c->n + 1), JS_NULL);
			if (c->n + 2 > c->most)
				c->most = c->n + 2;
			at = here(c);
			op_put(c, W_EQ64, slot(c, c->n));
			put(c, x | slot(c, c->n + 1) << 16);
		}
		result(c, T_I32, at);
		break;
	case 0xd2:
		i = u32(in);
		if (i >= m->nfuncs || !m->named[i])
			fail(in, "function %u can't be used like that", i);
		op_put(c, W_REF_FUNC, slot(c, c->n));
		put(c, i);
		push(c, T_FUNC);
		break;
	case 0xfc:
		more(c);
		break;
	default:
		in->p--;
		fail(in, "0x%02x isn't known", op);
	}
	return false;
}

/* The function's locals, and all it does. What's in c has to be freed. */
static void
body(struct make *c, uint32_t at)
{
	struct in *in = c->in;
	struct wmodule *m = c->m;
	uint32_t groups, i;

	c->sig = m->funcs[m->outer_funcs + at];
	in->p = m->bodies[at].from;
	in->end = m->bodies[at].end;
	c->nlocals = (uint32_t)c->sig->np;
	c->locals_room = c->nlocals + 16;
	c->local = xmalloc(c->locals_room);
	memcpy(c->local, c->sig->t, c->nlocals);
	for (groups = count(in, 50000); groups > 0; groups--) {
		uint32_t n = u32(in);
		uint8_t t = type(in);

		if (n > 50000 || c->nlocals + n > 50000)
			fail(in, "there are too many locals");
		if (c->nlocals + n > c->locals_room) {
			c->locals_room = (c->nlocals + n) * 2;
			c->local = xrealloc(c->local, c->locals_room);
		}
		for (i = 0; i < n; i++)
			c->local[c->nlocals++] = t;
	}
	open(c, 0x02, sig_of(c->sig->t + c->sig->np, 0, c->sig->nr));
	/* What's 0 is nothing for the others. */
	for (i = (uint32_t)c->sig->np; i < c->nlocals; i++)
		if (c->local[i] == T_EXTERN)
			put_k(c, i, JS_NULL);
	while (!step(c))
		;
	if (in->p != in->end)
		fail(in, "there's more after the end of a function");
	if (c->code != NULL) {
		c->code->nlocals = c->nlocals;
		c->code->nslots = c->nlocals + (uint32_t)c->most + 1;
		if (c->code->nslots < (uint32_t)c->sig->nr + 1)
			c->code->nslots = (uint32_t)c->sig->nr + 1;
	}
}

static void
make_free(struct make *c)
{
	free(c->local);
	free(c->v);
	free(c->b);
}

struct wcode *
wasm_code(struct wmodule *m, uint32_t func)
{
	struct wbody *b = &m->bodies[func - m->outer_funcs];
	struct in in = { .all = m->bytes, .m = m };
	struct make c = { .in = &in, .m = m };

	if (b->code != NULL)
		return b->code;
	b->code = c.code = xcalloc(1, sizeof(*c.code));
	/* It was checked before, so nothing goes wrong. */
	if (setjmp(in.out) != 0)
		abort();
	body(&c, func - m->outer_funcs);
	make_free(&c);
	/* With room after it, so that nobody has to look before reading on */
	c.code->ins = xrealloc(c.code->ins, ((size_t)c.code->n + 2) * 4);
	c.code->ins[c.code->n] = c.code->ins[c.code->n + 1] = 0;
	return b->code;
}

/* ---- The sections of a module ---- */

#define ROOM(m, what, n) \
	((m)->what = xcalloc((size_t)(n) + 1, sizeof(*(m)->what)))

static void
read_types(struct in *in)
{
	struct wmodule *m = in->m;
	uint32_t n = count(in, 1000000), i;

	ROOM(m, types, n);
	for (i = 0; i < n; i++) {
		uint8_t t[2000];
		uint32_t np, nr, k;

		if (byte(in) != 0x60)
			fail(in, "a type isn't that of a function");
		np = count(in, 1000);
		for (k = 0; k < np; k++)
			t[k] = type(in);
		nr = count(in, 1000);
		for (k = 0; k < nr; k++)
			t[np + k] = type(in);
		m->types[m->ntypes++] = sig_of(t, (int)np, (int)nr);
	}
}

static struct wsig *
read_sig(struct in *in)
{
	uint32_t i = u32(in);

	if (i >= in->m->ntypes)
		fail(in, "there's no type %u", i);
	return in->m->types[i];
}

static struct wtable_type
read_table(struct in *in)
{
	struct wtable_type t = { 0 };

	t.type = type(in);
	if (!is_ref(t.type))
		fail(in, "a table needs references");
	t.size = limits(in, UINT32_MAX);
	return t;
}

static struct wglobal_type
read_global(struct in *in)
{
	struct wglobal_type g = { 0 };
	uint8_t mut;

	g.type = type(in);
	mut = byte(in);
	if (mut > 1)
		fail(in, "a global can change, or not");
	g.mut = mut;
	return g;
}

static void
read_imports(struct in *in)
{
	struct wmodule *m = in->m;
	uint32_t n = count(in, 1000000), i;

	ROOM(m, imports, n);
	ROOM(m, funcs, n);
	ROOM(m, tables, n);
	ROOM(m, globals, n);
	for (i = 0; i < n; i++) {
		struct wimport *p = &m->imports[m->nimports++];

		p->module = name(in, &p->nmodule);
		p->name = name(in, &p->nname);
		p->kind = byte(in);
		switch (p->kind) {
		case K_FUNC:
			p->at = m->nfuncs;
			m->funcs[m->nfuncs] = read_sig(in);
			m->nfuncs++;
			break;
		case K_TABLE:
			p->at = m->ntables;
			m->tables[m->ntables] = read_table(in);
			m->ntables++;
			break;
		case K_MEMORY:
			if (m->has_memory)
				fail(in, "there can only be one memory");
			m->memory = limits(in, MOST_PAGES);
			m->has_memory = m->outer_memory = true;
			break;
		case K_GLOBAL:
			p->at = m->nglobals;
			m->globals[m->nglobals] = read_global(in);
			m->nglobals++;
			break;
		default:
			fail(in, "something unknown is needed");
		}
	}
	m->outer_funcs = m->nfuncs;
	m->outer_tables = m->ntables;
	m->outer_globals = m->nglobals;
}

static void
read_exports(struct in *in)
{
	struct wmodule *m = in->m;
	uint32_t n = count(in, 1000000), i, size = 16, *hash;

	ROOM(m, exports, n);
	while (size < n * 2)
		size *= 2;
	hash = in->hold = xcalloc(size, sizeof(*hash));
	for (i = 0; i < n; i++) {
		struct wexport *e = &m->exports[m->nexports++];
		uint32_t h = 5381, all[] = { m->nfuncs, m->ntables,
		    m->has_memory, m->nglobals };
		size_t k;

		e->name = name(in, &e->nname);
		e->kind = byte(in);
		e->at = u32(in);
		for (k = 0; k < e->nname; k++)
			h = h * 33 + (uint8_t)e->name[k];
		for (h &= size - 1; hash[h] != 0; h = (h + 1) & (size - 1)) {
			const struct wexport *o = &m->exports[hash[h] - 1];

			if (o->nname == e->nname && memcmp(o->name, e->name,
			    e->nname) == 0)
				fail(in, "\"%.80s\" is there twice", e->name);
		}
		hash[h] = i + 1;
		if (e->kind > K_GLOBAL || e->at >= all[e->kind])
			fail(in, "\"%.80s\" is something that isn't there",
			    e->name);
		if (e->kind == K_FUNC)
			m->named[e->at] = 1;
	}
	in->hold = NULL;
	free(hash);
}

static void
read_elems(struct in *in)
{
	struct wmodule *m = in->m;
	uint32_t n = count(in, 10000000), i, k;

	ROOM(m, elems, n);
	for (i = 0; i < n; i++) {
		struct welem *e = &m->elems[m->nelems++];
		uint32_t how = u32(in);

		if (how > 7)
			fail(in, "elements of a kind that isn't known");
		e->type = T_FUNC;
		e->mode = !(how & 1) ? PART_ACTIVE : how & 2 ? PART_DECLARED :
		    PART_PASSIVE;
		if (!(how & 1)) {
			e->table = how & 2 ? u32(in) : 0;
			if (e->table >= m->ntables)
				fail(in, "there's no table %u", e->table);
			e->at = expr(in, T_I32);
		}
		if (how & 3) {
			uint8_t t = byte(in);

			if (how & 4) {
				in->p--;
				t = type(in);
				if (!is_ref(t))
					fail(in, "elements are references");
				e->type = t;
			} else if (t != 0)
				fail(in, "elements of a kind that isn't known");
		}
		if (e->mode == PART_ACTIVE && m->tables[e->table].type !=
		    e->type)
			fail(in, "elements of the wrong type");
		e->n = count(in, 10000000);
		if (how & 4)
			e->items = xcalloc((size_t)e->n + 1, sizeof(*e->items));
		else
			e->funcs = xmalloc(((size_t)e->n + 1) * 4);
		for (k = 0; k < e->n; k++) {
			if (how & 4) {
				e->items[k] = expr(in, e->type);
				continue;
			}
			e->funcs[k] = u32(in);
			if (e->funcs[k] >= m->nfuncs)
				fail(in, "there's no function %u", e->funcs[k]);
			m->named[e->funcs[k]] = 1;
		}
	}
}

static void
read_section(struct in *in, int id)
{
	struct wmodule *m = in->m;
	uint32_t n, i;

	switch (id) {
	case 1:
		read_types(in);
		break;
	case 2:
		read_imports(in);
		break;
	case 3:
		n = count(in, 1000000);
		m->funcs = xrealloc(m->funcs, sizeof(*m->funcs) *
		    ((size_t)m->nfuncs + n + 1));
		ROOM(m, bodies, n);
		for (i = 0; i < n; i++)
			m->funcs[m->nfuncs + i] = read_sig(in);
		m->nfuncs += n;
		break;
	case 4:
		n = count(in, 100000);
		m->tables = xrealloc(m->tables, sizeof(*m->tables) *
		    ((size_t)m->ntables + n + 1));
		for (i = 0; i < n; i++) {
			struct wtable_type t;
			bool first = in->end - in->p > 1 && in->p[0] == 0x40 &&
			    in->p[1] == 0;

			if (first)
				in->p += 2;
			t = read_table(in);
			if (first)
				t.first = expr(in, t.type);
			m->tables[m->ntables++] = t;
		}
		break;
	case 5:
		n = count(in, 100000);
		if (n + m->has_memory > 1)
			fail(in, "there can only be one memory");
		if (n == 1) {
			m->memory = limits(in, MOST_PAGES);
			m->has_memory = true;
		}
		break;
	case 6:
		n = count(in, 1000000);
		m->globals = xrealloc(m->globals, sizeof(*m->globals) *
		    ((size_t)m->nglobals + n + 1));
		for (i = 0; i < n; i++) {
			struct wglobal_type g = read_global(in);

			g.first = expr(in, g.type);
			m->globals[m->nglobals++] = g;
		}
		break;
	case 7:
		read_exports(in);
		break;
	case 8:
		m->start = u32(in);
		m->has_start = true;
		if (m->start >= m->nfuncs || m->funcs[m->start]->np != 0 ||
		    m->funcs[m->start]->nr != 0)
			fail(in, "it can't begin with function %u", m->start);
		break;
	case 9:
		read_elems(in);
		break;
	case 12:
		m->ndatas = u32(in);
		m->counted = true;
		break;
	case 10:
		n = count(in, 1000000);
		if (n != m->nfuncs - m->outer_funcs)
			fail(in, "%u functions were promised, but there are %u",
			    m->nfuncs - m->outer_funcs, n);
		for (i = 0; i < n; i++) {
			struct wbody *b = &m->bodies[m->nbodies];
			uint32_t len = u32(in);

			if (len > (size_t)(in->end - in->p))
				fail(in, "a function is too long");
			b->from = in->p;
			b->end = in->p += len;
			m->nbodies++;
		}
		break;
	case 11:
		n = count(in, 10000000);
		if (m->counted && n != m->ndatas)
			fail(in, "%u data were promised, but there are %u",
			    m->ndatas, n);
		ROOM(m, datas, n);
		m->ndatas = n;
		for (i = 0; i < n; i++) {
			struct wdata *d = &m->datas[i];
			uint32_t how = u32(in);

			if (how > 2)
				fail(in, "data of a kind that isn't known");
			d->mode = how == 1 ? PART_PASSIVE : PART_ACTIVE;
			if (how != 1) {
				if ((how == 2 && u32(in) != 0) ||
				    !m->has_memory)
					fail(in, "there's no memory for data");
				d->at = expr(in, T_I32);
			}
			d->n = u32(in);
			d->p = in->p;
			if (d->n > (size_t)(in->end - in->p))
				fail(in, "data are too long");
			in->p += d->n;
		}
		break;
	default:
		fail(in, "section %d isn't known", id);
	}
}

static void
read_all(struct in *in, struct make *c)
{
	/* The order they come in; the number of data is before the code. */
	static const uint8_t order[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 12,
	    10 };
	struct wmodule *m = in->m;
	const uint8_t *end = in->end;
	int last = 0;
	uint32_t i;

	if (in->end - in->p < 8 || memcmp(in->p, "\0asm\1\0\0\0", 8) != 0)
		fail(in, "it isn't a WebAssembly module");
	in->p += 8;
	while (in->p < end) {
		int id = byte(in);
		uint32_t n = u32(in);

		if (n > (size_t)(end - in->p))
			fail(in, "a section is too long");
		in->end = in->p + n;
		if (id == 0) {
			struct wcustom *q;

			m->customs = xrealloc(m->customs, sizeof(*m->customs) *
			    ((size_t)m->ncustoms + 1));
			q = &m->customs[m->ncustoms];
			q->name = name(in, &q->nname);
			q->p = in->p;
			q->n = (size_t)(in->end - in->p);
			m->ncustoms++;
			in->p = in->end;
		} else {
			if (id >= COUNT(order))
				fail(in, "section %d isn't known", id);
			if (order[id] <= last)
				fail(in, "sections are in the wrong order");
			last = order[id];
			/* What can be used is known by now. */
			if (id > 3 && m->named == NULL)
				m->named = xcalloc((size_t)m->nfuncs + 1, 1);
			read_section(in, id);
		}
		if (in->p != in->end)
			fail(in, "a section has more in it than it should");
		in->end = end;
	}
	if (m->nbodies != m->nfuncs - m->outer_funcs)
		fail(in, "functions are missing");
	if (m->counted && m->datas == NULL && m->ndatas != 0)
		fail(in, "data are missing");
	if (m->named == NULL)
		m->named = xcalloc((size_t)m->nfuncs + 1, 1);
	for (i = 0; i < m->nbodies; i++) {
		make_free(c);
		*c = (struct make){ .in = in, .m = m };
		body(c, i);
	}
}

struct wmodule *
wasm_read(const uint8_t *p, size_t n, char **why)
{
	struct wmodule *volatile m = xcalloc(1, sizeof(*m));
	static struct make c;		/* jumping back leaves this alone */
	struct in in = { .m = m };
	bool ok;

	m->bytes = xmalloc(n + 1);
	if (n > 0)
		memcpy(m->bytes, p, n);
	m->n = n;
	in.all = in.p = m->bytes;
	in.end = m->bytes + n;
	c = (struct make){ 0 };
	ok = setjmp(in.out) == 0;
	if (ok)
		read_all(&in, &c);
	make_free(&c);
	if (ok)
		return m;
	*why = in.why;
	free(in.hold);
	wasm_free(m);
	return NULL;
}

void
wasm_free(struct wmodule *m)
{
	uint32_t i;

	for (i = 0; i < m->nimports; i++) {
		free(m->imports[i].module);
		free(m->imports[i].name);
	}
	for (i = 0; i < m->nexports; i++)
		free(m->exports[i].name);
	for (i = 0; i < m->nelems; i++) {
		free(m->elems[i].funcs);
		free(m->elems[i].items);
	}
	for (i = 0; i < m->ncustoms; i++)
		free(m->customs[i].name);
	for (i = 0; i < m->nbodies; i++)
		if (m->bodies[i].code != NULL) {
			free(m->bodies[i].code->ins);
			free(m->bodies[i].code);
		}
	wasm_fast_drop(m);
	free(m->bytes);
	free(m->types);
	free(m->funcs);
	free(m->tables);
	free(m->globals);
	free(m->imports);
	free(m->exports);
	free(m->elems);
	free(m->datas);
	free(m->bodies);
	free(m->customs);
	free(m->named);
	free(m);
}
