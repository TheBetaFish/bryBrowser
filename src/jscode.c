/* SPDX-License-Identifier: 0BSD */
/* From the tree of a script to instructions for a machine with a stack */
#include <stdio.h>
#include <stdlib.h>

#include "jsint.h"

/* A place to jump to. Until it's known, the jumps there are a chain. */
struct lab { int at, last, depth; };
#define LAB (struct lab){ -1, -1, -1 }

/* What a break, a continue or a return goes through */
enum ctl_kind { C_LOOP, C_SWITCH, C_LABEL, C_FINALLY, C_ITER, C_ASYNC_ITER };
struct ctl {
	struct ctl *outer;
	enum ctl_kind kind;
	jsv names[8];			/* its labels */
	int nnames;
	struct lab stop, again;
	int slot;			/* of an iterator; of a finally */
	/* What goes on after a finally */
	struct after { struct ctl *to; int what; } *after;
	int nafter;
};
enum { GO_STOP, GO_AGAIN, GO_RETURN };

struct cg {
	js *J;
	struct js_tree *t;
	struct cg *outer;
	struct fnc *f;
	uint32_t *ins;
	int nins, ins_room;
	jsv *consts;
	int nconsts, consts_room;
	int *hash, hash_size;
	int ncaches;
	struct js_catch *catches;
	int ncatches;
	struct js_up *up;
	struct var **up_var;
	int nup;
	struct js_pos *pos;
	int npos, pos_room;
	uint32_t at;			/* in the source */
	int depth, most, slots, nslots;
	struct ctl *ctl;
	int completion;			/* a slot, or -1 */
	jsv names[8];			/* labels before a loop */
	int nnames;
};

static void expr(struct cg *c, struct node *n);
static void effect(struct cg *c, struct node *n);
static void statement(struct cg *c, struct node *n);
static void assign(struct cg *c, struct node *to, bool init);
static void closure(struct cg *c, struct fnc *f);
static struct js_code *function(struct cg *outer, struct js_tree *t,
    struct fnc *f, struct js_code *fill);

/* ---- Instructions ---- */

/* How much more is on the stack after it. What depends on something is in
 * emit(). */
static const int8_t effects[OP_COUNT] = {
	[OP_CONST] = 1, [OP_INT] = 1, [OP_UNDEF] = 1, [OP_NULL] = 1,
	[OP_TRUE] = 1, [OP_FALSE] = 1, [OP_HOLE] = 1, [OP_POP] = -1,
	[OP_DUP] = 1, [OP_DUP2] = 2, [OP_GETL] = 1, [OP_GETLC] = 1,
	[OP_SETL] = -1, [OP_SETLC] = -1, [OP_GETB] = 1, [OP_GETBC] = 1,
	[OP_SETB] = -1, [OP_SETBC] = -1, [OP_GETU] = 1, [OP_GETUC] = 1,
	[OP_SETU] = -1, [OP_SETUC] = -1, [OP_GETG] = 1, [OP_GETGT] = 1,
	[OP_SETG] = -1, [OP_SETGS] = -1, [OP_DECLFN] = -1, [OP_INITLET] = -1,
	[OP_INITCONST] = -1, [OP_GETM] = 1, [OP_GETX] = -1, [OP_SET] = -2,
	[OP_SETX] = -3, [OP_DEF] = -1, [OP_DEFX] = -2, [OP_DEFPROTO] = -1,
	[OP_SPREADO] = -1, [OP_SGET] = -1, [OP_SSET] = -3, [OP_PGET] = -1,
	[OP_PSET] = -3, [OP_PDEF] = -2, [OP_PHAS] = -1, [OP_PMETHOD] = -2,
	[OP_NEWPRIV] = 1, [OP_DEL] = -1, [OP_DELG] = 1, [OP_APUSH] = -1,
	[OP_ASPREAD] = -1, [OP_OBJECT] = 1, [OP_REGEXP] = 1, [OP_TEMPLATE] =
	1, [OP_CLOSURE] = 1, [OP_CLASS] = 1, [OP_METHOD] = -2, [OP_FIELDS] =
	-1, [OP_STATICS] = -1, [OP_INITF] = -1, [OP_CALLA] = -2, [OP_NEWA] =
	-1, [OP_SUPERA] = -2, [OP_THISCHECK] = -1, [OP_JT] = -1, [OP_JF] = -1,
	[OP_JTK] = -1, [OP_JFK] = -1, [OP_JNNK] = -1, [OP_JNU] = -1,
	[OP_ADD] = -1, [OP_SUB] = -1, [OP_MUL] = -1, [OP_DIV] = -1, [OP_MOD] =
	-1, [OP_POW] = -1, [OP_AND] = -1, [OP_OR] = -1, [OP_XOR] = -1,
	[OP_SHL] = -1, [OP_SHR] = -1, [OP_USHR] = -1, [OP_LT] = -1, [OP_GT] =
	-1, [OP_LE] = -1, [OP_GE] = -1, [OP_EQ] = -1, [OP_NE] = -1, [OP_SAME] =
	-1, [OP_DIFFER] = -1, [OP_IN] = -1, [OP_INSTANCE] = -1, [OP_JLT] = -2,
	[OP_JNLT] = -2, [OP_JGT] = -2, [OP_JNGT] = -2, [OP_JSAME] = -2,
	[OP_JDIFFER] = -2, [OP_THIS] = 1, [OP_TARGET] = 1, [OP_CALLEE] = 1,
	[OP_RET] = -1, [OP_RETD] = -2, [OP_THROW] = -1, [OP_RETHROW] = -1,
	[OP_ITER] = -1, [OP_AITER] = -1, [OP_NEXT] = 1, [OP_ANEXT] = 1,
	[OP_ACLOSE] = 1, [OP_FORIN] = -1, [OP_FORNEXT] = 1, [OP_DNEXT] = 1,
	[OP_DREST] = 1, [OP_META] = 1, [OP_WITHOBJ] = -1, [OP_WITHHAS] = 1,
};

static void
word(struct cg *c, uint32_t w)
{
	if (c->nins == c->ins_room) {
		c->ins_room = c->ins_room > 0 ? c->ins_room * 2 : 64;
		c->ins = xrealloc(c->ins, (size_t)c->ins_room * 4);
	}
	c->ins[c->nins++] = w;
}

static void
deeper(struct cg *c, int by)
{
	c->depth += by;
	if (c->depth > c->most)
		c->most = c->depth;
}

int
js_effect(enum js_op op, int arg, int depth)
{
	switch (op) {
	case OP_CALL: return -arg - 1;
	case OP_NEW: return -arg;
	case OP_SUPER: return -arg - 1;
	case OP_ARRAY: return 1 - arg;
	case OP_CONCAT: return 1 - arg;
	case OP_OREST: return -arg;
	case OP_DEPTH: return arg - depth;
	default: return effects[op];
	}
}

static void
emit(struct cg *c, enum js_op op, int arg)
{
	int by = js_effect(op, arg, c->depth);

	if (arg >= 1 << 24 || arg < -(1 << 23))
		js_fail(c->J, P_RANGE_ERROR, "Function is too large");
	if (c->npos == 0 || c->pos[c->npos - 1].pos != c->at) {
		if (c->npos == c->pos_room) {
			c->pos_room = c->pos_room > 0 ? c->pos_room * 2 : 16;
			c->pos = xrealloc(c->pos, sizeof(*c->pos) *
			    (size_t)c->pos_room);
		}
		c->pos[c->npos++] = (struct js_pos){ (uint32_t)c->nins,
		    c->at };
	}
	word(c, (uint32_t)op | (uint32_t)arg << 8);
	/* DUP2 needs two, and so on, but never more than what's left. */
	deeper(c, by);
}

#define OP(op) emit(c, OP_##op, 0)
#define OPA(op, arg) emit(c, OP_##op, arg)

static int
constant(struct cg *c, jsv v)
{
	unsigned h, i;

	if (c->nconsts * 2 >= c->hash_size) {
		/* Others were added that aren't in here. */
		do
			c->hash_size = c->hash_size > 0 ? c->hash_size * 2 :
			    32;
		while (c->nconsts * 2 >= c->hash_size);
		free(c->hash);
		c->hash = xcalloc((size_t)c->hash_size, sizeof(*c->hash));
		for (i = 0; i < (unsigned)c->nconsts; i++) {
			h = (unsigned)(c->consts[i] * 0x9e3779b97f4a7c15u >>
			    40);
			while (c->hash[h & (unsigned)(c->hash_size - 1)] != 0)
				h++;
			c->hash[h & (unsigned)(c->hash_size - 1)] = (int)i +
			    1;
		}
	}
	for (h = (unsigned)(v * 0x9e3779b97f4a7c15u >> 40); (i = (unsigned)
	    c->hash[h & (unsigned)(c->hash_size - 1)]) != 0; h++)
		if (c->consts[i - 1] == v)
			return (int)i - 1;
	if (c->nconsts == c->consts_room) {
		c->consts_room = c->consts_room > 0 ? c->consts_room * 2 : 16;
		c->consts = xrealloc(c->consts, sizeof(jsv) *
		    (size_t)c->consts_room);
	}
	c->hash[h & (unsigned)(c->hash_size - 1)] = c->nconsts + 1;
	c->consts[c->nconsts] = v;
	return c->nconsts++;
}

/* One that isn't shared, since it changes */
static int
constant_new(struct cg *c, jsv v)
{
	if (c->nconsts == c->consts_room) {
		c->consts_room = c->consts_room > 0 ? c->consts_room * 2 : 16;
		c->consts = xrealloc(c->consts, sizeof(jsv) *
		    (size_t)c->consts_room);
	}
	c->consts[c->nconsts] = v;
	return c->nconsts++;
}

static void
value(struct cg *c, jsv v)
{
	double d;

	if (v == JS_UNDEF)
		OP(UNDEF);
	else if (v == JS_NULL)
		OP(NULL);
	else if (v == JS_TRUE)
		OP(TRUE);
	else if (v == JS_FALSE)
		OP(FALSE);
	else if (js_is_num(v) && (d = js_double(v)) > -8e6 && d < 8e6 && d ==
	    (double)(int)d && !(d == 0 && signbit(d)))
		OPA(INT, (int)d);
	else
		OPA(CONST, constant(c, v));
}

/* With a cache of its own */
static void
cached(struct cg *c, enum js_op op, jsv name)
{
	emit(c, op, constant(c, name));
	word(c, (uint32_t)c->ncaches++);
}

static void
jump(struct cg *c, enum js_op op, struct lab *l)
{
	int before = c->depth, keep;

	if (l->at >= 0) {
		emit(c, op, l->at);
		return;
	}
	emit(c, op, l->last + 1);
	l->last = c->nins - 1;
	keep = op == OP_JTK || op == OP_JFK || op == OP_JNNK || op == OP_JNU ?
	    before : c->depth;
	if (l->depth < 0)
		l->depth = keep;
}

static void
here(struct cg *c, struct lab *l)
{
	int i, next;

	l->at = c->nins;
	for (i = l->last; i >= 0; i = next) {
		next = (int)(c->ins[i] >> 8) - 1;
		c->ins[i] = (c->ins[i] & 255) | (uint32_t)l->at << 8;
	}
	l->last = -1;
	if (l->depth >= 0)
		c->depth = l->depth;
}

static void
catch(struct cg *c, int from, int to, int depth)
{
	if (from == to)
		return;
	c->catches = xrealloc(c->catches, sizeof(*c->catches) *
	    (size_t)(c->ncatches + 1));
	c->catches[c->ncatches++] = (struct js_catch){ (uint32_t)from,
	    (uint32_t)to, (uint32_t)c->nins, depth };
	/* What went wrong is on the stack. */
	c->depth = depth;
	deeper(c, 1);
}

static int
slots(struct cg *c, int n)
{
	int at = c->slots;

	c->slots += n;
	if (c->slots > c->nslots)
		c->nslots = c->slots;
	if (c->slots > 60000)
		js_fail(c->J, P_RANGE_ERROR, "Too many variables");
	return at;
}

/* ---- Variables ---- */

/* Those of a script that others see */
static bool
is_global(const struct var *v)
{
	return v->scope->fn->script && v->scope == v->scope->fn->scope &&
	    v->kind != V_HIDDEN;
}

static bool
is_lexical(const struct var *v)
{
	return v->kind == V_LET || v->kind == V_CONST || v->kind == V_CLASS ||
	    v->kind == V_NAME || v->kind == V_IMPORT;
}

static int
up_of(struct cg *c, struct var *v)
{
	struct fnc *f = v->scope->fn;
	int i, at;
	bool local;

	if (c->f == f)
		return v->slot;		/* of a module */
	for (i = c->nup - 1; i >= 0; i--)
		if (c->up_var[i] == v)
			return i;
	local = c->outer->f == f && !(f->module && v->scope == f->scope);
	at = local ? v->slot : up_of(c->outer, v);
	c->up = xrealloc(c->up, sizeof(*c->up) * (size_t)(c->nup + 1));
	c->up_var = xrealloc(c->up_var, sizeof(*c->up_var) *
	    (size_t)(c->nup + 1));
	c->up[c->nup] = (struct js_up){ local, 0, at };
	c->up_var[c->nup] = v;
	return c->nup++;
}

/* 0: a slot; 1: a box in a slot; 2: a box from outside */
static int
where(struct cg *c, struct var *v, int *at)
{
	if (v->scope->fn == c->f && !(c->f->module && v->scope ==
	    c->f->scope)) {
		*at = v->slot;
		return v->captured;
	}
	*at = up_of(c, v);
	return 2;
}

static void
var_get(struct cg *c, struct var *v, bool check)
{
	static const enum js_op ops[] = { OP_GETL, OP_GETB, OP_GETU };
	int at, how = where(c, v, &at);

	emit(c, (enum js_op)(ops[how] + check), at);
}

static void
var_set(struct cg *c, struct var *v, bool check)
{
	static const enum js_op ops[] = { OP_SETL, OP_SETB, OP_SETU };
	int at, how = where(c, v, &at);

	emit(c, (enum js_op)(ops[how] + check), at);
}

static bool
needs_check(struct cg *c, const struct node *n)
{
	const struct var *v = n->var;

	if (!is_lexical(v))
		return v->kind == V_HIDDEN && v == v->scope->fn->imp[IMP_THIS]
		    && v->scope->fn->derived;
	return v->scope->fn != c->f || n->pos < v->pos || v->scope->kind ==
	    SC_SWITCH || c->f->module;
}

/* In a with: ask each object first. It leaves the jump to the end in *end. The
 * object with the name is on the stack when found() is called. */
static void
with_each(struct cg *c, struct node *n, struct lab *end,
    void (*found)(struct cg *c, struct node *n))
{
	struct scope *s = (struct scope *)(void *)n->a;

	for (; s != NULL && !(n->var != NULL && s == n->var->scope); s =
	    s->outer) {
		struct lab no = LAB;
		int depth;

		if (s->kind != SC_WITH || !s->live)
			continue;
		var_get(c, s->with, false);
		OPA(WITHHAS, constant(c, n->v));
		jump(c, OP_JF, &no);
		depth = c->depth;
		found(c, n);
		jump(c, OP_JMP, end);
		here(c, &no);
		c->depth = depth;
		OP(POP);
	}
}

static void
with_get(struct cg *c, struct node *n)
{
	cached(c, OP_GET, n->v);
}

static void
id_get(struct cg *c, struct node *n, bool type_only)
{
	struct lab end = LAB;

	c->at = n->pos;
	if (n->a != NULL && js_is_str(n->v))
		with_each(c, n, &end, with_get);
	if (n->var == NULL || is_global(n->var))
		cached(c, type_only ? OP_GETGT : OP_GETG, n->v);
	else
		var_get(c, n->var, needs_check(c, n));
	here(c, &end);
}

static void
with_set(struct cg *c, struct node *n)
{
	/* value, object */
	OP(SWAP);
	cached(c, OP_SET, n->v);
}

/* The value goes from the stack into the variable. */
static void
id_set(struct cg *c, struct node *n, bool init)
{
	struct var *v = n->var;
	struct lab end = LAB;

	if (n->a != NULL && !init && js_is_str(n->v))
		with_each(c, n, &end, with_set);
	if (v == NULL)
		cached(c, c->f->strict ? OP_SETGS : OP_SETG, n->v);
	else if (is_global(v)) {
		if (init && is_lexical(v))
			OPA(INITLET, constant(c, n->v));
		else
			cached(c, c->f->strict ? OP_SETGS : OP_SETG, n->v);
	} else if (init)
		var_set(c, v, false);
	else if (v->kind == V_CONST || v->kind == V_IMPORT || v->kind ==
	    V_NAME || (v->kind == V_SELF && c->f->strict)) {
		if (needs_check(c, n)) {
			var_get(c, v, true);
			OP(POP);
		}
		OPA(CONSTERR, constant(c, n->v));
		OP(POP);
	} else if (v->kind == V_SELF)
		OP(POP);
	else
		var_set(c, v, needs_check(c, n));
	here(c, &end);
}

/* Functions without a name get that of what they're assigned to. */
static bool
nameless(const struct node *n)
{
	return (n->type == N_FN && n->fn->name == JS_UNDEF && !n->fn->method)
	    || (n->type == N_CLASS && n->cls->name == JS_UNDEF);
}

static void
named(struct cg *c, struct node *n, jsv name)
{
	if (js_is_str(name) || js_is_num(name)) {
		if (n->type == N_FN && nameless(n))
			n->fn->name = name;
		else if (n->type == N_CLASS && nameless(n))
			n->cls->ctor->name = name;
	}
	expr(c, n);
}

/* ---- Scopes ---- */

static void
fn_declare(struct cg *c, struct node *list)
{
	struct node *n;

	for (n = list; n != NULL; n = n->next) {
		struct node *f = n->a;
		struct var *v = n->var;

		if (v->fn != f)
			continue;	/* there's a later one */
		c->at = f->pos;
		OPA(CLOSURE, constant_new(c, js_of(JT_CELL, function(c, c->t,
		    f->fn, NULL))));
		if (is_global(v))
			OPA(DECLFN, constant(c, f->v));
		else
			var_set(c, v, false);
	}
}

static void
scope_enter(struct cg *c, struct scope *s)
{
	struct var *v;

	s->live = true;
	for (v = s->vars; v != NULL; v = v->next) {
		if (v->slot >= 0)
			continue;
		v->slot = slots(c, 1);
		if (v->captured)
			emit(c, is_lexical(v) ? OP_BOXHOLE : OP_BOXUNDEF,
			    v->slot);
		else if (is_lexical(v) && v->checked)
			OPA(HOLEL, v->slot);
		else if (v->kind == V_VAR)
			OPA(UNDEFL, v->slot);
	}
	fn_declare(c, s->fns);
}

static void
scope_leave(struct cg *c, struct scope *s, int was)
{
	s->live = false;
	c->slots = was;
}

/* ---- Patterns ---- */

/* The value on the stack is what to take apart. A default counts if there's
 * none. */
static void
assign_default(struct cg *c, struct node *to, bool init)
{
	if (to->type == N_ASSIGN && to->op == 0) {
		struct lab end = LAB;

		jump(c, OP_JNU, &end);
		if (to->a->type == N_ID)
			named(c, to->b, to->a->v);
		else
			expr(c, to->b);
		here(c, &end);
		to = to->a;
	}
	assign(c, to, init);
}

static bool
all_simple(const struct node *n)
{
	const struct node *k;

	for (k = n->a; k != NULL; k = k->next)
		if (k->type != N_HOLE && k->type != N_ID && !(k->type ==
		    N_SPREAD && k->a->type == N_ID))
			return false;
	return true;
}

static void
array_pattern(struct cg *c, struct node *n, bool init)
{
	int was = c->slots, s = slots(c, 2), from, depth;
	struct node *k;
	struct ctl ctl = { .outer = c->ctl, .kind = C_ITER, .slot = s };
	struct lab end = LAB;

	OPA(ITER, s);
	from = c->nins;
	depth = c->depth;
	ctl.stop = ctl.again = LAB;
	c->ctl = &ctl;
	for (k = n->a; k != NULL; k = k->next) {
		c->at = k->pos;
		if (k->type == N_HOLE) {
			OPA(DNEXT, s);
			OP(POP);
		} else if (k->type == N_SPREAD) {
			OPA(DREST, s);
			assign(c, k->a, init);
		} else {
			OPA(DNEXT, s);
			assign_default(c, k, init);
		}
	}
	c->ctl = ctl.outer;
	c->at = n->pos;
	OPA(CLOSE, s);
	if (!all_simple(n)) {
		int to = c->nins;

		jump(c, OP_JMP, &end);
		catch(c, from, to, depth);
		OPA(CLOSEQ, s);
		OP(RETHROW);
		here(c, &end);
	}
	c->slots = was;
}

static void
object_pattern(struct cg *c, struct node *n, bool init)
{
	struct node *k;
	int was = c->slots, keys = 0, count = 0;
	bool rest = false;

	for (k = n->a; k != NULL; k = k->next) {
		count++;
		rest = rest || k->type == N_SPREAD;
	}
	if (rest)
		keys = slots(c, count);
	count = 0;
	OP(NEEDOBJ);
	for (k = n->a; k != NULL; k = k->next) {
		c->at = k->pos;
		if (k->type == N_SPREAD) {
			int i;

			OP(DUP);
			for (i = 0; i < count; i++)
				OPA(GETL, keys + i);
			OPA(OREST, count);
			assign(c, k->a, init);
			break;
		}
		OP(DUP);
		if (k->flags & F_COMPUTED) {
			expr(c, k->a);
			OP(TOKEY);
			if (rest) {
				OP(DUP);
				OPA(SETL, keys + count++);
			}
			OP(GETX);
		} else {
			if (rest) {
				value(c, k->v);
				OPA(SETL, keys + count++);
			}
			if (js_is_str(k->v))
				cached(c, OP_GET, k->v);
			else {
				value(c, k->v);
				OP(GETX);
			}
		}
		assign_default(c, k->b, init);
	}
	OP(POP);
	c->slots = was;
}

/* Takes the value from the stack. */
static void
assign(struct cg *c, struct node *to, bool init)
{
	c->at = to->pos;
	switch ((enum node_type)to->type) {
	case N_ID:
		id_set(c, to, init);
		break;
	case N_DOT:
		expr(c, to->a);
		OP(SWAP);
		c->at = to->pos;
		cached(c, OP_SET, to->v);
		break;
	case N_INDEX:
		expr(c, to->a);
		expr(c, to->b);
		OP(ROT3);
		OP(ROT3);
		c->at = to->pos;
		OP(SETX);
		break;
	case N_PRIVATE:
		expr(c, to->a);
		id_get(c, to->b, false);
		OP(ROT3);
		OP(ROT3);
		OP(PSET);
		break;
	case N_SUPER_DOT:
		expr(c, to->c);
		value(c, to->v);
		OP(ROT3);
		OP(ROT3);
		OP(SSET);
		break;
	case N_SUPER_INDEX:
		expr(c, to->c);
		expr(c, to->b);
		OP(ROT3);
		OP(ROT3);
		OP(SSET);
		break;
	case N_ARRAY:
		array_pattern(c, to, init);
		break;
	case N_OBJECT:
		object_pattern(c, to, init);
		break;
	default:
		/* A call: it's run, and then it's an error. */
		expr(c, to);
		OP(POP);
		OP(POP);
		OPA(CONSTERR, 0xffffff);
	}
}

/* ---- Expressions ---- */

/* Jump if it's true, or if it's false. */
static void
cond(struct cg *c, struct node *n, bool when, struct lab *l)
{
	if (n->type == N_UNARY && n->op == OP_NOT) {
		cond(c, n->a, !when, l);
		return;
	}
	if (n->type == N_LOGIC && n->op != T_NULLISH) {
		bool and = n->op == T_ANDAND;

		if (and != when) {
			cond(c, n->a, when, l);
			cond(c, n->b, when, l);
		} else {
			struct lab skip = LAB;

			cond(c, n->a, !when, &skip);
			cond(c, n->b, when, l);
			here(c, &skip);
		}
		return;
	}
	if (n->type == N_CONST && (js_is_bool(n->v) || js_is_num(n->v))) {
		if (js_truth(c->J, n->v) == when)
			jump(c, OP_JMP, l);
		return;
	}
	if (n->type == N_BINARY && (n->op == B_LT || n->op == B_GT || n->op ==
	    B_SAME || n->op == B_DIFFER)) {
		expr(c, n->a);
		expr(c, n->b);
		c->at = n->pos;
		if (n->op == B_LT)
			jump(c, when ? OP_JLT : OP_JNLT, l);
		else if (n->op == B_GT)
			jump(c, when ? OP_JGT : OP_JNGT, l);
		else
			jump(c, (n->op == B_SAME) == when ? OP_JSAME :
			    OP_JDIFFER, l);
		return;
	}
	expr(c, n);
	jump(c, when ? OP_JT : OP_JF, l);
}

static bool
has_spread(const struct node *n)
{
	for (; n != NULL; n = n->next)
		if (n->type == N_SPREAD)
			return true;
	return false;
}

/* All of them as an array */
static void
list(struct cg *c, struct node *n)
{
	int count = 0;

	for (; n != NULL && n->type != N_SPREAD && n->type != N_HOLE && count <
	    1000; n = n->next, count++)
		expr(c, n);
	OPA(ARRAY, count);
	for (; n != NULL; n = n->next)
		if (n->type == N_SPREAD) {
			expr(c, n->a);
			c->at = n->a->pos;
			OP(ASPREAD);
		} else if (n->type == N_HOLE)
			OP(AHOLE);
		else {
			expr(c, n);
			OP(APUSH);
		}
}

static int
args(struct cg *c, struct node *n)
{
	int count = 0;

	for (; n != NULL; n = n->next, count++)
		expr(c, n);
	return count;
}

/* Within a ?. chain: where it goes if there's nothing */
static void
maybe(struct cg *c, struct lab *none, int drop)
{
	struct lab go = LAB;
	int depth = c->depth;

	jump(c, OP_JNN, &go);
	while (drop-- > 0)
		OP(POP);
	jump(c, OP_JMP, none);
	here(c, &go);
	c->depth = depth;
}

static void
with_call(struct cg *c, struct node *n)
{
	cached(c, OP_GETM, n->v);
}

static void chain(struct cg *c, struct node *n, struct lab *none);

/* What's called, and its this */
static void
callee(struct cg *c, struct node *n, struct lab *none)
{
	struct lab out = LAB;
	bool inner = n->type == N_CHAIN && (n->flags & F_PAREN);

	/* (a?.b)() still has a as its this. */
	if (inner) {
		n = n->a;
		none = &out;
	}
	switch ((enum node_type)n->type) {
	case N_DOT:
		chain(c, n->a, none);
		if (n->flags & F_OPT)
			maybe(c, none, 1);
		c->at = n->pos;
		cached(c, OP_GETM, n->v);
		break;
	case N_INDEX:
		chain(c, n->a, none);
		if (n->flags & F_OPT)
			maybe(c, none, 1);
		expr(c, n->b);
		c->at = n->pos;
		OP(GETXM);
		break;
	case N_PRIVATE:
		chain(c, n->a, none);
		if (n->flags & F_OPT)
			maybe(c, none, 1);
		id_get(c, n->b, false);
		OP(PGETM);
		break;
	case N_SUPER_DOT: case N_SUPER_INDEX:
		expr(c, n);
		expr(c, n->c);
		break;
	case N_ID:
		if (n->a != NULL && js_is_str(n->v)) {
			struct lab end = LAB;
			struct node *from = n->a;

			with_each(c, n, &end, with_call);
			n->a = NULL;
			id_get(c, n, false);
			n->a = from;
			OP(UNDEF);
			here(c, &end);
			break;
		}
		/* FALLTHROUGH */
	default:
		chain(c, n, none);
		OP(UNDEF);
	}
	if (inner && out.last >= 0) {
		struct lab end = LAB;

		jump(c, OP_JMP, &end);
		here(c, &out);
		OP(UNDEF);
		OP(UNDEF);
		here(c, &end);
	}
}

/* An expression that may be part of a ?. chain */
static void
chain(struct cg *c, struct node *n, struct lab *none)
{
	switch ((enum node_type)n->type) {
	case N_DOT:
		chain(c, n->a, none);
		if (n->flags & F_OPT)
			maybe(c, none, 1);
		c->at = n->pos;
		cached(c, OP_GET, n->v);
		break;
	case N_INDEX:
		chain(c, n->a, none);
		if (n->flags & F_OPT)
			maybe(c, none, 1);
		expr(c, n->b);
		c->at = n->pos;
		OP(GETX);
		break;
	case N_PRIVATE:
		chain(c, n->a, none);
		if (n->flags & F_OPT)
			maybe(c, none, 1);
		id_get(c, n->b, false);
		OP(PGET);
		break;
	case N_CALL:
		if (n->fn != NULL && !has_spread(n->b)) {
			int count;

			/* eval(...) */
			value(c, c->J->direct_fn);
			OP(UNDEF);
			id_get(c, n->a, false);
			closure(c, n->fn);
			count = args(c, n->b);
			c->at = n->pos;
			OPA(CALL, count + 2);
			break;
		}
		callee(c, n->a, none);
		if (n->flags & F_OPT) {
			/* function, this */
			OP(SWAP);
			maybe(c, none, 2);
			OP(SWAP);
		}
		if (has_spread(n->b)) {
			list(c, n->b);
			c->at = n->pos;
			OP(CALLA);
		} else {
			int count = args(c, n->b);

			c->at = n->pos;
			OPA(CALL, count);
		}
		break;
	default:
		expr(c, n);
	}
}

static void
closure(struct cg *c, struct fnc *f)
{
	OPA(CLOSURE, constant_new(c, js_of(JT_CELL, function(c, c->t, f,
	    NULL))));
}

static void
key(struct cg *c, struct node *n)
{
	if (n->flags & F_COMPUTED) {
		expr(c, n->a);
		OP(TOKEY);
	} else
		value(c, n->v);
}

static void
object(struct cg *c, struct node *n)
{
	struct node *k;

	OP(OBJECT);
	for (k = n->a; k != NULL; k = k->next) {
		c->at = k->pos;
		if (k->type == N_SPREAD) {
			expr(c, k->a);
			OP(SPREADO);
		} else if (k->flags & (F_GET | F_SET | F_METHOD)) {
			key(c, k);
			closure(c, k->b->fn);
			OPA(METHOD, METHOD_SHOWN | (k->flags & F_GET ?
			    METHOD_GET : k->flags & F_SET ? METHOD_SET : 0));
		} else if (k->flags & F_PROTO) {
			expr(c, k->b);
			OP(DEFPROTO);
		} else if ((k->flags & F_COMPUTED) || js_is_num(k->v)) {
			key(c, k);
			if (nameless(k->b)) {
				expr(c, k->b);
				OP(FNAME);
			} else
				expr(c, k->b);
			OP(DEFX);
		} else {
			named(c, k->b, k->v);
			cached(c, OP_DEF, k->v);
		}
	}
}

static void
class(struct cg *c, struct node *n)
{
	struct cls *k = n->cls;
	struct scope *s = k->scope;
	int was = c->slots;
	struct node *m;
	struct var *v;

	c->at = n->pos;
	scope_enter(c, s);
	for (v = s->vars; v != NULL; v = v->next)
		if (js_is_str(v->name) && js_unit_at(js_str(v->name), 0) ==
		    '#') {
			OPA(NEWPRIV, constant(c, v->name));
			var_set(c, v, false);
		}
	if (k->super != NULL)
		expr(c, k->super);
	else
		OP(HOLE);
	if (k->name != JS_UNDEF)
		k->ctor->name = k->name;
	if (k->ctor->name == JS_UNDEF)
		k->ctor->name = c->J->names[N_empty];
	k->ctor->strict = true;
	OPA(CLASS, constant_new(c, js_of(JT_CELL, function(c, c->t,
	    k->ctor, NULL))));
	for (m = k->members; m != NULL; m = m->next) {
		bool is_static = (m->flags & F_STATIC) != 0;

		c->at = m->pos;
		if (m->b == NULL) {
			/* A field: only the name now */
			expr(c, m->a);
			OP(TOKEY);
			var_set(c, m->c->var, false);
			continue;
		}
		if (is_static)
			OP(SWAP);
		if (m->flags & F_PRIVATE) {
			m->b->fn->name = m->v;
			closure(c, m->b->fn);
			OP(SETHOME);
			var_set(c, m->c->var, false);
		} else {
			key(c, m);
			closure(c, m->b->fn);
			OPA(METHOD, m->flags & F_GET ? METHOD_GET : m->flags &
			    F_SET ? METHOD_SET : 0);
		}
		if (is_static)
			OP(SWAP);
	}
	if (k->fields->body != NULL) {
		closure(c, k->fields);
		OP(FIELDS);
	}
	OP(POP);
	if (k->self != NULL) {
		OP(DUP);
		var_set(c, k->self, false);
	}
	if (k->statics->body != NULL) {
		closure(c, k->statics);
		OP(STATICS);
	}
	scope_leave(c, s, was);
}

static void
return_(struct cg *c);

/* After a YIELD: if the one outside wants it to end, it's a return. */
static void
yielded(struct cg *c)
{
	struct lab go = LAB;
	int depth = c->depth;

	jump(c, OP_JRET, &go);
	if (c->f->async)
		OP(AWAIT);
	if (depth > 1) {
		int was = c->slots, s = slots(c, 1);

		OPA(SETL, s);
		OPA(DEPTH, 0);
		OPA(GETL, s);
		return_(c);
		c->slots = was;
	} else
		return_(c);
	c->depth = depth;
	here(c, &go);
	c->depth = depth;
}

static void
yield_all(struct cg *c, struct node *n)
{
	int was = c->slots, s = slots(c, 3), depth;
	struct lab again = LAB, end = LAB, back = LAB;

	expr(c, n->a);
	emit(c, c->f->async ? OP_AITER : OP_ITER, s);
	OPA(INT, 0);
	OPA(SETL, s + 2);
	OP(UNDEF);
	depth = c->depth;
	here(c, &again);
	OPA(YSTAR, s);
	if (c->f->async)
		OP(AWAIT);
	OPA(YSTARGO, s);
	jump(c, OP_JMP, &end);
	jump(c, OP_JMP, &back);
	OPA(YIELDRAW, s);
	jump(c, OP_JMP, &again);
	here(c, &back);
	c->depth = depth;
	if (depth > 1) {
		OPA(SETL, s);
		OPA(DEPTH, 0);
		OPA(GETL, s);
	}
	return_(c);
	here(c, &end);
	c->depth = depth;
	c->slots = was;
}

static enum js_op
set_op(int t)
{
	return (enum js_op)(OP_ADD + (t - T_PLUS_SET));
}

/* a = b, a += b, a ||= b. With keep, the value stays on the stack. */
static void
assignment(struct cg *c, struct node *n, bool keep)
{
	struct node *to = n->a;
	bool logic = n->op >= T_ANDAND_SET;
	struct lab skip = LAB, end = LAB;
	int parts = 0;

	if (n->op == 0) {
		switch ((enum node_type)to->type) {
		case N_ID:
			named(c, n->b, to->v);
			if (keep)
				OP(DUP);
			c->at = to->pos;
			id_set(c, to, false);
			return;
		case N_DOT:
			expr(c, to->a);
			expr(c, n->b);
			if (keep) {
				OP(DUP);
				OP(ROT3);
			}
			c->at = to->pos;
			cached(c, OP_SET, to->v);
			return;
		case N_INDEX:
			expr(c, to->a);
			expr(c, to->b);
			expr(c, n->b);
			if (keep) {
				OP(DUP);
				OP(ROT4);
			}
			c->at = to->pos;
			OP(SETX);
			return;
		default:
			if (to->type == N_CALL)
				OP(UNDEF);
			else
				expr(c, n->b);
			if (keep)
				OP(DUP);
			assign(c, to, false);
			return;
		}
	}
	/* First what's there now, together with where it is */
	switch ((enum node_type)to->type) {
	case N_ID:
		id_get(c, to, false);
		break;
	case N_DOT:
		expr(c, to->a);
		OP(DUP);
		c->at = to->pos;
		cached(c, OP_GET, to->v);
		parts = 1;
		break;
	case N_INDEX:
		expr(c, to->a);
		expr(c, to->b);
		OP(TOKEY);
		OP(DUP2);
		c->at = to->pos;
		OP(GETX);
		parts = 2;
		break;
	case N_PRIVATE:
		expr(c, to->a);
		id_get(c, to->b, false);
		OP(DUP2);
		OP(PGET);
		parts = 2;
		break;
	case N_SUPER_DOT: case N_SUPER_INDEX:
		expr(c, to->c);
		if (to->type == N_SUPER_DOT)
			value(c, to->v);
		else
			expr(c, to->b);
		OP(DUP2);
		OP(SGET);
		parts = 2;
		break;
	default:
		expr(c, to);
		OPA(CONSTERR, 0xffffff);
	}
	if (logic) {
		jump(c, n->op == T_ANDAND_SET ? OP_JFK : n->op == T_OROR_SET ?
		    OP_JTK : OP_JNNK, &skip);
		if (to->type == N_ID)
			named(c, n->b, to->v);
		else
			expr(c, n->b);
	} else {
		expr(c, n->b);
		c->at = n->pos;
		emit(c, set_op(n->op), 0);
	}
	if (keep) {
		OP(DUP);
		if (parts == 1)
			OP(ROT3);
		else if (parts == 2)
			OP(ROT4);
	}
	c->at = to->pos;
	switch ((enum node_type)to->type) {
	case N_ID:
		id_set(c, to, false);
		break;
	case N_DOT:
		cached(c, OP_SET, to->v);
		break;
	case N_INDEX:
		OP(SETX);
		break;
	case N_PRIVATE:
		OP(PSET);
		break;
	case N_SUPER_DOT: case N_SUPER_INDEX:
		OP(SSET);
		break;
	default:
		OP(POP);
	}
	if (!logic)
		return;
	jump(c, OP_JMP, &end);
	here(c, &skip);
	/* It stays as it is: only its value is wanted. */
	if (keep && parts > 0) {
		if (parts == 2) {
			OP(ROT3);
			OP(POP);
		} else
			OP(SWAP);
		OP(POP);
	} else if (!keep) {
		int i;

		for (i = 0; i <= parts; i++)
			OP(POP);
	}
	here(c, &end);
}

static void
update(struct cg *c, struct node *n, bool keep)
{
	struct node *to = n->a;
	bool old = keep && !(n->flags & F_PREFIX);
	int parts = 0;

	if (to->type == N_ID && to->var != NULL && !keep && to->a == NULL &&
	    !is_global(to->var) && !needs_check(c, to) && to->var->kind !=
	    V_CONST && to->var->kind != V_SELF && to->var->kind != V_IMPORT &&
	    to->var->kind != V_NAME) {
		int at;

		c->at = to->pos;
		if (where(c, to->var, &at) == 0) {
			emit(c, n->op == OP_INC ? OP_INCL : OP_DECL, at);
			return;
		}
	}
	switch ((enum node_type)to->type) {
	case N_ID:
		id_get(c, to, false);
		break;
	case N_DOT:
		expr(c, to->a);
		OP(DUP);
		c->at = to->pos;
		cached(c, OP_GET, to->v);
		parts = 1;
		break;
	case N_INDEX:
		expr(c, to->a);
		expr(c, to->b);
		OP(TOKEY);
		OP(DUP2);
		c->at = to->pos;
		OP(GETX);
		parts = 2;
		break;
	case N_PRIVATE:
		expr(c, to->a);
		id_get(c, to->b, false);
		OP(DUP2);
		OP(PGET);
		parts = 2;
		break;
	case N_SUPER_DOT: case N_SUPER_INDEX:
		expr(c, to->c);
		if (to->type == N_SUPER_DOT)
			value(c, to->v);
		else
			expr(c, to->b);
		OP(DUP2);
		OP(SGET);
		parts = 2;
		break;
	default:
		expr(c, to);
		OPA(CONSTERR, 0xffffff);
		return;
	}
	if (old) {
		OP(NUMERIC);
		OP(DUP);
		if (parts == 1)
			OP(ROT3);
		else if (parts == 2)
			OP(ROT4);
	}
	emit(c, (enum js_op)n->op, 0);
	if (keep && !old) {
		OP(DUP);
		if (parts == 1)
			OP(ROT3);
		else if (parts == 2)
			OP(ROT4);
	}
	c->at = to->pos;
	switch ((enum node_type)to->type) {
	case N_ID:
		id_set(c, to, false);
		break;
	case N_DOT:
		cached(c, OP_SET, to->v);
		break;
	case N_INDEX:
		OP(SETX);
		break;
	case N_PRIVATE:
		OP(PSET);
		break;
	default:
		OP(SSET);
	}
}

static void
delete(struct cg *c, struct node *n)
{
	struct node *of = n->a;
	struct lab none = LAB, end = LAB;
	bool in_chain = of->type == N_CHAIN;

	if (in_chain)
		of = of->a;
	switch ((enum node_type)of->type) {
	case N_DOT: case N_INDEX:
		chain(c, of->a, &none);
		if (of->flags & F_OPT)
			maybe(c, &none, 1);
		if (of->type == N_DOT)
			value(c, of->v);
		else
			expr(c, of->b);
		c->at = of->pos;
		OPA(DEL, c->f->strict);
		break;
	case N_SUPER_DOT: case N_SUPER_INDEX:
		OP(DELS);
		OP(TRUE);
		break;
	case N_ID:
		if (of->var != NULL && !is_global(of->var))
			OP(FALSE);
		else
			OPA(DELG, constant(c, of->v));
		break;
	default:
		effect(c, of);
		OP(TRUE);
	}
	if (none.last >= 0) {
		jump(c, OP_JMP, &end);
		here(c, &none);
		OP(TRUE);
		here(c, &end);
	}
}

static void
template(struct cg *c, struct node *n)
{
	struct node *k;
	int count = 0;

	for (k = n->a; k != NULL; k = k->next) {
		if (count % 2 == 0 || k->type == N_CONST) {
			if (k->type == N_CONST && js_is_str(k->v))
				value(c, k->v);
			else {
				expr(c, k);
				OP(TOSTR);
			}
		} else {
			expr(c, k);
			c->at = k->pos;
			OP(TOSTR);
		}
		if (++count == 1000) {
			OPA(CONCAT, count);
			count = 1;
		}
	}
	if (count > 1)
		OPA(CONCAT, count);
}

static void
tagged(struct cg *c, struct node *n)
{
	struct lab none = LAB;
	struct node *k;
	struct js_values *v;
	uint32_t count = 0, i = 0;

	callee(c, n->a, &none);
	for (k = n->b->a; k != NULL; k = k->next, count++)
		;
	count = (count + 1) / 2;
	v = js_cell(c->J, CELL_VALUES, sizeof(*v) + sizeof(jsv) * 2 * (count >
	    200 ? 0 : count));
	if (count > 200)
		js_fail(c->J, P_RANGE_ERROR, "Too many parts in a template");
	v->c.len = count * 2;
	for (k = n->b->a; k != NULL; k = k->next->next, i++) {
		v->v[i] = k->v;
		v->v[count + i] = k->a->v;
		if (k->next == NULL)
			break;
	}
	OPA(TEMPLATE, constant_new(c, js_of(JT_CELL, v)));
	for (i = 1, k = n->b->a->next; k != NULL; k = k->next->next, i++)
		expr(c, k);
	c->at = n->pos;
	OPA(CALL, (int)i);
}

static void
super_call(struct cg *c, struct node *n)
{
	bool spread = has_spread(n->a);
	int count = 0;

	expr(c, n->b);
	expr(c, n->d);
	if (spread)
		list(c, n->a);
	else
		count = args(c, n->a);
	c->at = n->pos;
	if (spread)
		OP(SUPERA);
	else
		OPA(SUPER, count);
	if (n->c->type == N_ID) {
		var_get(c, n->c->var, false);
		OP(THISCHECK);
		OP(DUP);
		var_set(c, n->c->var, false);
	}
	expr(c, n->b);
	OP(INITF);
}

static void
expr(struct cg *c, struct node *n)
{
	struct lab a = LAB, b = LAB;
	struct node *k;

	c->at = n->pos;
	switch ((enum node_type)n->type) {
	case N_CONST:
		value(c, n->v);
		break;
	case N_ID:
		id_get(c, n, false);
		break;
	case N_THIS:
		OP(THIS);
		break;
	case N_TARGET:
		OP(TARGET);
		break;
	case N_CALLEE:
		OP(CALLEE);
		break;
	case N_ARRAY:
		list(c, n->a);
		break;
	case N_OBJECT:
		object(c, n);
		break;
	case N_FN:
		closure(c, n->fn);
		break;
	case N_CLASS:
		class(c, n);
		break;
	case N_TEMPLATE:
		template(c, n);
		break;
	case N_TAGGED:
		tagged(c, n);
		break;
	case N_REGEXP: {
		int at = constant_new(c, n->v);

		constant_new(c, n->a->v);
		OPA(REGEXP, at);
		break;
	}
	case N_UNARY:
		if (n->op == OP_DEL)
			delete(c, n);
		else if (n->op == OP_POP) {
			effect(c, n->a);
			OP(UNDEF);
		} else {
			if (n->op == OP_TYPEOF && n->a->type == N_ID)
				id_get(c, n->a, true);
			else
				expr(c, n->a);
			c->at = n->pos;
			emit(c, (enum js_op)n->op, 0);
		}
		break;
	case N_UPDATE:
		update(c, n, true);
		break;
	case N_BINARY:
		expr(c, n->a);
		expr(c, n->b);
		c->at = n->pos;
		emit(c, (enum js_op)(OP_ADD + n->op), 0);
		break;
	case N_LOGIC:
		expr(c, n->a);
		jump(c, n->op == T_ANDAND ? OP_JFK : n->op == T_OROR ? OP_JTK :
		    OP_JNNK, &a);
		expr(c, n->b);
		here(c, &a);
		break;
	case N_ASSIGN:
		assignment(c, n, true);
		break;
	case N_COND:
		cond(c, n->a, false, &a);
		expr(c, n->b);
		jump(c, OP_JMP, &b);
		here(c, &a);
		expr(c, n->c);
		here(c, &b);
		break;
	case N_SEQ:
		for (k = n->a; k->next != NULL; k = k->next)
			effect(c, k);
		expr(c, k);
		break;
	case N_DOT: case N_INDEX: case N_PRIVATE: case N_CALL:
		chain(c, n, NULL);
		break;
	case N_CHAIN:
		chain(c, n->a, &a);
		if (a.last >= 0) {
			jump(c, OP_JMP, &b);
			here(c, &a);
			OP(UNDEF);
			here(c, &b);
		}
		break;
	case N_SUPER_DOT:
		expr(c, n->c);
		value(c, n->v);
		OP(SGET);
		break;
	case N_SUPER_INDEX:
		expr(c, n->c);
		expr(c, n->b);
		OP(SGET);
		break;
	case N_SUPER_CALL:
		super_call(c, n);
		break;
	case N_NEW:
		expr(c, n->a);
		if (has_spread(n->b)) {
			list(c, n->b);
			c->at = n->pos;
			OP(NEWA);
		} else {
			int count = args(c, n->b);

			c->at = n->pos;
			OPA(NEW, count);
		}
		break;
	case N_YIELD:
		if (n->a != NULL)
			expr(c, n->a);
		else
			OP(UNDEF);
		if (c->f->async)
			OP(AWAIT);
		OP(YIELD);
		yielded(c);
		break;
	case N_YIELD_ALL:
		yield_all(c, n);
		break;
	case N_AWAIT:
		expr(c, n->a);
		c->at = n->pos;
		OP(AWAIT);
		break;
	case N_IMPORT:
		expr(c, n->a);
		c->at = n->pos;
		OP(IMPORT);
		break;
	case N_META:
		OP(META);
		break;
	case N_HAS_PRIVATE:
		id_get(c, n->a, false);
		expr(c, n->b);
		OP(PHAS);
		break;
	default:
		OP(UNDEF);
	}
}

/* Only for what it does */
static void
effect(struct cg *c, struct node *n)
{
	struct lab a = LAB, b = LAB;
	struct node *k;

	switch ((enum node_type)n->type) {
	case N_CONST: case N_FN: case N_THIS:
		return;
	case N_ASSIGN:
		assignment(c, n, false);
		return;
	case N_UPDATE:
		update(c, n, false);
		return;
	case N_SEQ:
		for (k = n->a; k != NULL; k = k->next)
			effect(c, k);
		return;
	case N_LOGIC:
		if (n->op == T_NULLISH)
			break;
		cond(c, n->a, n->op == T_OROR, &a);
		effect(c, n->b);
		here(c, &a);
		return;
	case N_COND:
		cond(c, n->a, false, &a);
		effect(c, n->b);
		jump(c, OP_JMP, &b);
		here(c, &a);
		effect(c, n->c);
		here(c, &b);
		return;
	case N_UNARY:
		if (n->op == OP_NOT || n->op == OP_POP) {
			effect(c, n->a);
			return;
		}
		break;
	default:
		break;
	}
	expr(c, n);
	OP(POP);
}

/* ---- Statements ---- */

/* Leave for somewhere outside, through everything in between. For a return,
 * the value is on the stack. */
static void
go(struct cg *c, struct ctl *to, int what)
{
	struct ctl *was = c->ctl, *k;
	int depth = c->depth;

	for (k = c->ctl; k != NULL && k != to; k = k->outer) {
		if (k->kind == C_ITER) {
			c->ctl = k->outer;
			OPA(CLOSE, k->slot);
		} else if (k->kind == C_ASYNC_ITER) {
			c->ctl = k->outer;
			OPA(ACLOSE, k->slot);
			OP(AWAIT);
			OP(POP);
		} else if (k->kind == C_FINALLY) {
			int i;

			for (i = 0; i < k->nafter; i++)
				if (k->after[i].to == to && k->after[i].what
				    == what)
					break;
			if (i == k->nafter) {
				k->after = xrealloc(k->after, sizeof(
				    *k->after) * (size_t)(i + 1));
				k->after[k->nafter++] = (struct after){ to,
				    what };
			}
			if (what == GO_RETURN)
				OPA(SETL, k->slot + 1);
			OPA(INT, i + 2);
			OPA(SETL, k->slot);
			c->depth = 0;
			jump(c, OP_JMP, &k->stop);
			goto end;
		}
	}
	if (what == GO_RETURN) {
		if (c->f->derived && c->f->is_ctor) {
			if (c->f->imp[IMP_THIS] != NULL)
				var_get(c, c->f->imp[IMP_THIS], false);
			else
				OP(HOLE);
			OP(RETD);
		} else
			OP(RET);
	} else
		jump(c, OP_JMP, what == GO_STOP ? &to->stop : &to->again);
end:
	c->ctl = was;
	c->depth = depth;
}

static void
return_(struct cg *c)
{
	go(c, NULL, GO_RETURN);
	c->depth--;
}

static void
block(struct cg *c, struct node *n)
{
	int was = c->slots;
	struct node *k;

	scope_enter(c, n->scope);
	for (k = n->a; k != NULL; k = k->next)
		statement(c, k);
	scope_leave(c, n->scope, was);
}

static void
ctl_push(struct cg *c, struct ctl *k, enum ctl_kind kind)
{
	int i;

	memset(k, 0, sizeof(*k));
	k->outer = c->ctl;
	k->kind = kind;
	k->stop = k->again = LAB;
	for (i = 0; i < c->nnames; i++)
		k->names[k->nnames++] = c->names[i];
	c->nnames = 0;
	c->ctl = k;
}

static void
for_(struct cg *c, struct node *n)
{
	struct lab top = LAB, body = LAB;
	int was = c->slots;
	struct ctl k;
	struct var *v;
	bool fresh = false;

	ctl_push(c, &k, C_LOOP);
	scope_enter(c, n->scope);
	if (n->a != NULL) {
		if (n->a->type == N_VAR)
			statement(c, n->a);
		else
			effect(c, n->a);
	}
	for (v = n->scope->vars; v != NULL; v = v->next)
		if (v->kind == V_LET && v->captured)
			fresh = true;
	/* The test comes at the end, so there's one jump for each round. */
	if (n->b->a != NULL)
		cond(c, n->b->a, false, &k.stop);
	here(c, &top);
	statement(c, n->c);
	here(c, &k.again);
	if (fresh)
		for (v = n->scope->vars; v != NULL; v = v->next)
			if (v->kind == V_LET && v->captured) {
				/* Those from this round keep theirs. */
				OPA(GETB, v->slot);
				OPA(SETL, v->slot);
				OPA(BOX, v->slot);
			}
	if (n->b->b != NULL)
		effect(c, n->b->b);
	c->at = n->pos;
	OP(LOOP);
	if (n->b->a != NULL)
		cond(c, n->b->a, true, &top);
	else
		jump(c, OP_JMP, &top);
	(void)body;
	here(c, &k.stop);
	c->ctl = k.outer;
	scope_leave(c, n->scope, was);
}

/* for (a of b) and for (a in b) */
static void
for_each(struct cg *c, struct node *n)
{
	bool of = n->type == N_FOR_OF, await = (n->flags & F_AWAIT) != 0;
	struct node *to = n->a->type == N_VAR ? n->a->a->a : n->a;
	bool init = n->a->type == N_VAR && n->a->op != V_VAR;
	int was = c->slots, s = slots(c, 2), from;
	struct lab top = LAB, end = LAB, out = LAB;
	struct ctl k, inner;
	struct var *v;

	ctl_push(c, &k, C_LOOP);
	if (n->a->type == N_VAR && n->a->a->b != NULL) {
		expr(c, n->a->a->b);	/* for (var a = 1 in b) */
		assign(c, to, false);
	}
	/* The names are there already, but not what they stand for. */
	{
		int before = c->slots;

		scope_enter(c, n->scope);
		expr(c, n->b);
		scope_leave(c, n->scope, before);
		for (v = n->scope->vars; v != NULL; v = v->next)
			v->slot = -1;
	}
	c->at = n->b->pos;
	emit(c, !of ? OP_FORIN : await ? OP_AITER : OP_ITER, s);
	here(c, &top);
	k.again.depth = -1;
	c->at = n->b->pos;
	if (await) {
		OPA(ANEXT, s);
		OP(AWAIT);
		OPA(ACHECK, s);
	} else
		emit(c, of ? OP_NEXT : OP_FORNEXT, s);
	jump(c, OP_JMP, &end);
	end.depth = c->depth - 1;
	from = c->nins;
	if (of) {
		memset(&inner, 0, sizeof(inner));
		inner.outer = c->ctl;
		inner.kind = await ? C_ASYNC_ITER : C_ITER;
		inner.slot = s;
		/* A break closes it, but a continue doesn't. */
		inner.stop = inner.again = LAB;
		k.kind = C_LOOP;
	}
	{
		int before = c->slots, stop_at;
		struct ctl mid;

		scope_enter(c, n->scope);
		if (of) {
			/* k: outside; inner: closes; mid: the loop itself */
			c->ctl = &inner;
			mid = k;
			mid.outer = &inner;
			mid.stop = mid.again = LAB;
			c->ctl = &mid;
			c->at = to->pos;
			/* Going wrong here closes it, too. */
		}
		assign(c, to, init);
		statement(c, n->c);
		scope_leave(c, n->scope, before);
		if (of) {
			here(c, &mid.again);
			OP(LOOP);
			jump(c, OP_JMP, &top);
			if (mid.stop.last >= 0) {
				here(c, &mid.stop);
				c->ctl = k.outer;
				c->at = n->pos;
				if (await) {
					OPA(ACLOSE, s);
					OP(AWAIT);
					OP(POP);
				} else
					OPA(CLOSE, s);
				jump(c, OP_JMP, &out);
			}
			stop_at = c->nins;
			c->ctl = k.outer;
			catch(c, from, stop_at, 0);
			OPA(CLOSEQ, s);
			OP(RETHROW);
		} else {
			here(c, &k.again);
			OP(LOOP);
			jump(c, OP_JMP, &top);
		}
	}
	here(c, &end);
	if (out.last >= 0)
		here(c, &out);
	here(c, &k.stop);
	c->ctl = k.outer;
	c->depth = 0;
	c->slots = was;
}

static void
try(struct cg *c, struct node *n)
{
	struct lab end = LAB;
	int was = c->slots, from, to, slot = 0, all;
	struct ctl f;

	if (n->c != NULL) {
		slot = slots(c, 2);
		ctl_push(c, &f, C_FINALLY);
		f.nnames = 0;
		f.slot = slot;
		f.stop.depth = 0;
	}
	all = from = c->nins;
	block(c, n->a);
	if (n->b != NULL) {
		struct node *k = n->b;
		int before = c->slots;

		to = c->nins;
		jump(c, OP_JMP, &end);
		catch(c, from, to, 0);
		scope_enter(c, k->scope);
		if (k->a != NULL)
			assign(c, k->a, true);
		else
			OP(POP);
		block(c, k->b);
		scope_leave(c, k->scope, before);
		here(c, &end);
		c->depth = 0;
	}
	if (n->c != NULL) {
		int i;

		c->ctl = f.outer;
		OPA(INT, 0);
		OPA(SETL, slot);
		to = c->nins;
		jump(c, OP_JMP, &f.stop);
		catch(c, all, to, 0);
		OPA(SETL, slot + 1);
		OPA(INT, 1);
		OPA(SETL, slot);
		here(c, &f.stop);
		c->depth = 0;
		block(c, n->c);
		for (i = 0; i <= f.nafter; i++) {
			struct lab no = LAB;

			OPA(GETL, slot);
			OPA(INT, i + 1);
			jump(c, OP_JDIFFER, &no);
			if (i == 0) {
				OPA(GETL, slot + 1);
				OP(RETHROW);
			} else {
				if (f.after[i - 1].what == GO_RETURN)
					OPA(GETL, slot + 1);
				go(c, f.after[i - 1].to, f.after[i - 1].what);
			}
			c->depth = 0;
			here(c, &no);
		}
		free(f.after);
	}
	c->slots = was;
}

static void
switch_(struct cg *c, struct node *n)
{
	int was = c->slots, s = slots(c, 1), i = 0, count = 0;
	struct node *k, *b;
	struct lab *labs;
	struct ctl ctl;
	int other = -1;

	ctl_push(c, &ctl, C_SWITCH);
	expr(c, n->a);
	OPA(SETL, s);
	scope_enter(c, n->scope);
	for (k = n->b; k != NULL; k = k->next)
		count++;
	labs = arena_get(&c->t->arena, sizeof(*labs) * (size_t)(count + 1));
	for (k = n->b; k != NULL; k = k->next, i++) {
		labs[i] = LAB;
		if (k->a == NULL) {
			other = i;
			continue;
		}
		OPA(GETL, s);
		expr(c, k->a);
		jump(c, OP_JSAME, &labs[i]);
	}
	jump(c, OP_JMP, other >= 0 ? &labs[other] : &ctl.stop);
	for (i = 0, k = n->b; k != NULL; k = k->next, i++) {
		here(c, &labs[i]);
		for (b = k->b; b != NULL; b = b->next)
			statement(c, b);
	}
	here(c, &ctl.stop);
	c->ctl = ctl.outer;
	scope_leave(c, n->scope, was);
}

static void
leave(struct cg *c, struct node *n)
{
	struct ctl *k;
	int i;

	for (k = c->ctl; k != NULL; k = k->outer) {
		if (k->kind != C_LOOP && k->kind != C_SWITCH && k->kind !=
		    C_LABEL)
			continue;
		if (n->v == JS_UNDEF) {
			if (k->kind == C_LOOP || (k->kind == C_SWITCH &&
			    n->type == N_BREAK))
				break;
			continue;
		}
		for (i = 0; i < k->nnames && k->names[i] != n->v; i++)
			;
		if (i < k->nnames)
			break;
	}
	if (k != NULL)
		go(c, k, n->type == N_BREAK ? GO_STOP : GO_AGAIN);
}

static void
statement(struct cg *c, struct node *n)
{
	struct lab a = LAB, b = LAB;
	struct ctl ctl;
	struct node *k;

	c->at = n->pos;
	if (n->type != N_LABEL && n->type != N_FOR && n->type != N_FOR_IN &&
	    n->type != N_FOR_OF && n->type != N_WHILE && n->type != N_DO &&
	    c->nnames > 0) {
		/* A label on something else: only a break goes there. */
		ctl_push(c, &ctl, C_LABEL);
		statement(c, n);
		here(c, &ctl.stop);
		c->ctl = ctl.outer;
		return;
	}
	switch ((enum node_type)n->type) {
	case N_EMPTY:
		break;
	case N_EXPR:
		if (c->completion >= 0) {
			expr(c, n->a);
			OPA(SETL, c->completion);
		} else
			effect(c, n->a);
		break;
	case N_VAR:
		for (k = n->a; k != NULL; k = k->next) {
			c->at = k->pos;
			if (k->b != NULL) {
				if (k->a->type == N_ID)
					named(c, k->b, k->a->v);
				else
					expr(c, k->b);
			} else if (n->op == V_VAR)
				continue;
			else
				OP(UNDEF);
			c->at = k->a->pos;
			if (n->op == V_CONST && k->a->type == N_ID &&
			    k->a->var != NULL && is_global(k->a->var))
				OPA(INITCONST, constant(c, k->a->v));
			else
				assign(c, k->a, n->op != V_VAR);
		}
		break;
	case N_BLOCK:
		block(c, n);
		break;
	case N_IF:
		cond(c, n->a, false, &a);
		statement(c, n->b);
		if (n->c != NULL) {
			jump(c, OP_JMP, &b);
			here(c, &a);
			statement(c, n->c);
			here(c, &b);
		} else
			here(c, &a);
		break;
	case N_FOR:
		for_(c, n);
		break;
	case N_FOR_IN: case N_FOR_OF:
		for_each(c, n);
		break;
	case N_WHILE:
		ctl_push(c, &ctl, C_LOOP);
		cond(c, n->a, false, &ctl.stop);
		here(c, &a);
		statement(c, n->b);
		here(c, &ctl.again);
		OP(LOOP);
		cond(c, n->a, true, &a);
		here(c, &ctl.stop);
		c->ctl = ctl.outer;
		break;
	case N_DO:
		ctl_push(c, &ctl, C_LOOP);
		here(c, &a);
		statement(c, n->b);
		here(c, &ctl.again);
		OP(LOOP);
		cond(c, n->a, true, &a);
		here(c, &ctl.stop);
		c->ctl = ctl.outer;
		break;
	case N_RETURN:
		if (n->a != NULL) {
			expr(c, n->a);
			if (c->f->async && c->f->generator)
				OP(AWAIT);
		} else
			OP(UNDEF);
		return_(c);
		break;
	case N_BREAK: case N_CONTINUE:
		leave(c, n);
		break;
	case N_THROW:
		expr(c, n->a);
		c->at = n->pos;
		OP(THROW);
		break;
	case N_TRY:
		try(c, n);
		break;
	case N_SWITCH:
		switch_(c, n);
		break;
	case N_LABEL:
		if (c->nnames < COUNT(c->names))
			c->names[c->nnames++] = n->v;
		statement(c, n->a);
		c->nnames = 0;
		break;
	case N_FN_DECL:
		if (n->b != NULL && (n->b->var->kind == V_VAR ||
		    n->b->var->kind == V_FN)) {
			id_get(c, n->a, false);
			id_set(c, n->b, false);
		}
		break;
	case N_CLASS_DECL:
		class(c, n);
		id_set(c, n->a, true);
		break;
	case N_EXPORT_DEFAULT:
		named(c, n->b, c->J->names[N_default_]);
		id_set(c, n->a, true);
		break;
	case N_WITH: {
		int was = c->slots;

		expr(c, n->a);
		n->scope->with->slot = -1;
		scope_enter(c, n->scope);
		OPA(WITHOBJ, n->scope->with->slot);
		if (n->scope->with->captured)
			OPA(BOX, n->scope->with->slot);
		statement(c, n->b);
		scope_leave(c, n->scope, was);
		break;
	}
	case N_FIELD:
		OP(THIS);
		if (n->flags & F_PRIVATE) {
			id_get(c, n->a, false);
			if (n->b != NULL)
				named(c, n->b, n->v);
			else
				OP(UNDEF);
			OP(PDEF);
		} else {
			if (n->flags & F_COMPUTED)
				var_get(c, n->a->var, false);
			else
				value(c, n->v);
			if (n->b == NULL)
				OP(UNDEF);
			else if (!(n->flags & F_COMPUTED))
				named(c, n->b, n->v);
			else {
				expr(c, n->b);
				if (nameless(n->b))
					OP(FNAME);
			}
			OP(DEFX);
		}
		OP(POP);
		break;
	case N_PRIVATE_METHOD:
		OP(THIS);
		id_get(c, n->a, false);
		var_get(c, n->b->var, false);
		OPA(PMETHOD, n->flags & F_GET ? METHOD_GET : n->flags & F_SET
		    ? METHOD_SET : 0);
		OP(POP);
		break;
	default:
		break;
	}
}

/* ---- Functions ---- */

static void
seen(struct cg *c, struct var *v, int imp)
{
	c->consts = xrealloc(c->consts, sizeof(jsv) * (size_t)(c->nconsts +
	    2));
	c->consts[c->nconsts++] = v->name;
	c->consts[c->nconsts++] = js_num(v->kind | (imp == IMP_THIS &&
	    v->scope->fn->derived ? SEEN_DERIVED : 0) | SEEN_IMP * (imp + 1));
	up_of(c, v);
}

/* One that's compiled when it runs, which it may never do */
static void
for_later(struct cg *c, struct js_code *k)
{
	struct fnc *f = c->f, *g = f->outer;
	int i;

	while (g->arrow && g->outer != NULL)
		g = g->outer;
	for (i = 0; i < 4; i++)
		if (f->arrow && f->uses & 1 << i && g->imp[i] != NULL)
			seen(c, g->imp[i], i);
	for (i = 0; i < f->nfree; i++)
		if (f->free[i]->var != NULL && !is_global(f->free[i]->var))
			seen(c, f->free[i]->var, -1);
	k->open = f->open;
	k->own_name = f->own_name;
	k->args_slot = k->rest_slot = -1;
}

static void
begin(struct cg *c, struct js_code *k)
{
	struct fnc *f = c->f;
	struct scope *s = f->scope;
	struct node *p;
	struct var *v;
	int i;

	slots(c, f->nparams);
	k->args_slot = k->rest_slot = -1;
	if (f->seen != NULL)
		/* Their names and kinds are all that's needed. */
		for (i = 0; i < f->nseen; i++) {
			v = f->seen[i];
			seen(c, v, i == 0 ? IMP_THIS : -1);
		}
	if (f->direct) {
		/* Has the same boxes as the function around it */
		c->nup = f->outer->nseen;
		c->up = xcalloc((size_t)c->nup + 1, sizeof(*c->up));
		c->up_var = xcalloc((size_t)c->nup + 1, sizeof(*c->up_var));
		memcpy(c->up_var, f->outer->seen, sizeof(*c->up_var) *
		    (size_t)c->nup);
		for (v = f->outer->outer->scope->vars; v != NULL; v = v->next)
			OPA(DECLVAR, constant(c, v->name));
		c->completion = slots(c, 1);
	}
	if (f->module) {
		/* Its variables are in boxes that are there already. */
		s->live = true;
		if (f->imp[IMP_THIS] != NULL) {
			OP(UNDEF);
			var_set(c, f->imp[IMP_THIS], false);
		}
		fn_declare(c, s->fns);
		OP(INITIAL);
		return;
	}
	if (f->script) {
		s->live = true;
		for (v = s->vars; v != NULL; v = v->next) {
			if (is_global(v)) {
				if (is_lexical(v))
					OPA(DECLLET, constant(c, v->name));
				else if (v->kind == V_VAR)
					OPA(DECLVAR, constant(c, v->name));
				continue;
			}
			v->slot = slots(c, 1);
			if (v->captured)
				OPA(BOXUNDEF, v->slot);
		}
		if (f->imp[IMP_THIS] != NULL) {
			OP(THIS);
			var_set(c, f->imp[IMP_THIS], false);
		}
		c->completion = slots(c, 1);
		fn_declare(c, s->fns);
		return;
	}
	if (f->simple)
		for (i = 0, p = f->params; p != NULL; p = p->next, i++)
			if (p->var != NULL && p->var->scope == s)
				p->var->slot = i;	/* the last counts */
	for (i = 0; i < 4; i++)
		if (f->imp[i] != NULL)
			f->imp[i]->slot = slots(c, 1);
	if (f->imp[IMP_ARGS] != NULL)
		k->args_slot = f->imp[IMP_ARGS]->slot;
	for (i = 0; i < 4; i++) {
		static const enum js_op ops[] = { OP_THIS, OP_TARGET, OP_POP,
		    OP_CALLEE };

		if (f->imp[i] == NULL)
			continue;
		if (i == IMP_ARGS) {
			if (f->imp[i]->captured)
				OPA(BOX, f->imp[i]->slot);
			continue;
		}
		if (f->imp[i]->captured)
			OPA(BOXUNDEF, f->imp[i]->slot);
		if (i == IMP_THIS && f->derived && f->is_ctor)
			OP(HOLE);
		else
			emit(c, ops[i], 0);
		var_set(c, f->imp[i], false);
	}
	if (f->simple)
		for (v = s->vars; v != NULL; v = v->next)
			if (v->kind == V_PARAM && v->captured)
				OPA(BOX, v->slot);
	/* All others, and functions declared in here */
	{
		struct node *fns = s->fns;

		s->fns = NULL;
		for (v = s->vars; v != NULL; v = v->next)
			if (v->kind == V_VAR && v->slot < 0 && !v->captured)
				v->slot = slots(c, 1);	/* empty already */
		scope_enter(c, s);
		s->fns = fns;
	}
	for (v = s->vars; v != NULL; v = v->next)
		if (v->kind == V_SELF) {
			OP(CALLEE);
			var_set(c, v, false);
		}
	if (!f->simple) {
		/* It's there from the start, so nothing else may use it. */
		for (p = f->params; p != NULL; p = p->next)
			if (p->type == N_SPREAD)
				k->rest_slot = slots(c, 1);
		for (i = 0, p = f->params; p != NULL; p = p->next, i++) {
			if (p->type == N_SPREAD) {
				OPA(GETL, k->rest_slot);
				assign(c, p->a, true);
				break;
			}
			OPA(GETL, i);
			assign_default(c, p, true);
		}
	}
	fn_declare(c, s->fns);
	if (f->generator)
		OP(INITIAL);
}

/* The inside of a function */
static void
inside(struct cg *c, struct js_code *k)
{
	struct fnc *f = c->f;
	struct node *n;

	begin(c, k);
	if (f->value != NULL) {
		expr(c, f->value);
		OP(RET);
		return;
	}
	for (n = f->body; n != NULL; n = n->next)
		statement(c, n);
	if (c->completion >= 0)
		OPA(GETL, c->completion);
	else
		OP(UNDEF);
	c->at = f->to > 0 ? f->to - 1 : 0;
	if (f->derived && f->is_ctor) {
		if (f->imp[IMP_THIS] != NULL)
			var_get(c, f->imp[IMP_THIS], false);
		else
			OP(HOLE);
		OP(RETD);
	} else
		OP(RET);
}

/* fill: to be compiled now; or NULL, for a new one */
static struct js_code *
function(struct cg *outer, struct js_tree *t, struct fnc *f,
    struct js_code *fill)
{
	struct cg *c;
	struct js_code *k = fill;
	js *J = t->J;

	c = arena_get(&t->arena, sizeof(*c));
	c->J = J;
	c->t = t;
	c->outer = outer;
	c->f = f;
	c->completion = -1;
	c->at = f->from;
	if (k == NULL)
		k = js_cell(J, CELL_CODE, sizeof(*k));
	else {
		/* Whoever made a closure of it went by this. */
		c->up = k->up;
		c->nup = k->nup;
		c->up_var = xcalloc((size_t)c->nup + 1, sizeof(*c->up_var));
		memcpy(c->up_var, f->outer->seen, sizeof(*c->up_var) *
		    (size_t)c->nup);
	}
	if (f->later)
		for_later(c, k);
	else {
		inside(c, k);
		k->ins = xrealloc(c->ins, (size_t)c->nins * 4);
		k->nins = c->nins;
	}
	if (fill != NULL) {
		if (c->nup != k->nup)
			abort();	/* it can't use more than before */
		free(k->consts);
	}
	k->consts = c->consts;
	k->nconsts = c->nconsts;
	k->ncaches = c->ncaches;
	k->catches = c->catches;
	k->ncatches = c->ncatches;
	k->up = c->up;
	k->nup = c->nup;
	k->pos = c->pos;
	k->npos = c->npos;
	k->nparams = f->nparams;
	k->nlocals = c->nslots;
	k->nstack = c->most + 2;
	if (fill != NULL)
		goto done;
	k->length = f->length;
	k->name = f->name;
	k->source = t->source;
	k->from = f->from;
	k->to = f->to;
	k->strict = f->strict;
	k->arrow = f->arrow;
	k->generator = f->generator;
	k->async = f->async;
	k->is_class = f->is_ctor;
	k->derived = f->derived;
	k->method = f->method;
done:
	free(c->hash);
	free(c->up_var);
	J->used += js_code_size(k);
	return k;
}

struct js_code *
js_compile_tree(js *J, struct js_tree *t)
{
	bool was = J->collecting;
	struct js_code *k;

	J->collecting = true;
	k = function(NULL, t, t->fn, NULL);
	J->collecting = was;
	arena_free(&t->arena);
	arena_free(&t->stays);
	return k;
}

/* It runs, so now it's compiled. */
void
js_code_fill(js *J, struct js_code *k)
{
	bool was = J->collecting;
	struct js_tree t;

	js_parse_later(J, &t, k);
	J->used -= js_code_size(k);
	J->collecting = true;
	function(NULL, &t, t.fn, k);
	J->collecting = was;
	arena_free(&t.arena);
	arena_free(&t.stays);
}

struct js_source *
js_source_new(js *J, const char *text, size_t n, const char *name, int line)
{
	struct js_source *s = js_cell(J, CELL_SOURCE, sizeof(*s));

	s->text = xstrndup(text, n);
	s->n = n;
	s->name = xstrdup(name);
	s->line = line;
	J->used += n;
	return s;
}

/* Run a script. What it comes to is the value of its last expression. */
jsv
js_eval(js *J, const char *text, size_t n, const char *name, int line)
{
	struct js_source *s = js_source_new(J, text, n, name, line);
	struct js_tree t;
	struct js_code *k;

	js_parse(J, &t, s, false, 0, NULL);
	k = js_compile_tree(J, &t);
	return js_run(J, js_closure(J, k, NULL), js_from_obj(J->global), 0,
	    NULL, JS_UNDEF);
}

/* What's around the text of an eval() that isn't in anything: just this */
struct js_fn *
js_eval_out(js *J)
{
	struct js_box *b = js_cell(J, CELL_BOX, sizeof(*b));
	struct js_code *k;
	bool was = J->collecting;
	struct js_fn *f;

	J->collecting = true;
	b->v = js_from_obj(J->global);
	k = js_cell(J, CELL_CODE, sizeof(*k));
	k->consts = xcalloc(2, sizeof(jsv));
	k->consts[0] = JS_HOLE;
	k->consts[1] = js_num(V_HIDDEN | SEEN_IMP * (1 + IMP_THIS));
	k->nconsts = 2;
	k->nup = 1;
	k->args_slot = k->rest_slot = -1;
	J->used += js_code_size(k);
	f = js_closure(J, k, &b);
	J->collecting = was;
	return f;
}

/* The same where eval() is written: around has all variables there. */
jsv
js_eval_in(js *J, const char *text, size_t n, struct js_fn *around)
{
	struct js_source *s = js_source_new(J, text, n, "eval", 1);
	struct js_tree t;
	struct js_code *k;

	js_parse(J, &t, s, false, 0, around->code);
	k = js_compile_tree(J, &t);
	return js_run(J, js_closure(J, k, around->up), JS_UNDEF, 0, NULL,
	    JS_UNDEF);
}

/* The text of a module: what it wants and gives is noted. */
void
js_module_compile(js *J, struct js_module *m, struct js_source *s)
{
	struct js_tree t;
	struct var *v;
	int n = 0;

	js_parse(J, &t, s, true, 0, NULL);
	for (v = t.fn->scope->vars; v != NULL; v = v->next)
		n++;
	m->fresh = xcalloc((size_t)n + 1, 1);
	for (v = t.fn->scope->vars; v != NULL; v = v->next)
		m->fresh[v->slot] = is_lexical(v);
	m->imports = t.mod.imports;
	m->nimports = t.mod.nimports;
	m->exports = t.mod.exports;
	m->nexports = t.mod.nexports;
	m->asks = t.mod.asks;
	m->nasks = t.mod.nasks;
	m->asked = xcalloc((size_t)m->nasks + 1, sizeof(*m->asked));
	free(t.mod.later);
	m->source = s;
	m->code = js_compile_tree(J, &t);
	J->used -= js_code_size(m->code);
	m->code->nup = n;
	J->used += js_code_size(m->code);
}

/* new Function("a", "b", "return a + b"), and functions from attributes */
jsv
js_function(js *J, const char *kind, int n, jsv *a)
{
	struct buf b = { 0 };
	struct js_source *s;
	struct js_tree t;
	struct js_code *k;
	int i;

	for (i = 0; i < n; i++)
		a[i] = js_to_str(J, a[i]);
	buf_printf(&b, "%s anonymous(", kind);
	for (i = 0; i < n - 1; i++) {
		if (i > 0)
			buf_char(&b, ',');
		js_buf_str(J, &b, a[i]);
	}
	buf_str(&b, "\n) {\n");
	if (n > 0)
		js_buf_str(J, &b, a[n - 1]);
	buf_str(&b, "\n}");
	s = js_source_new(J, b.p, b.n, "anonymous", 1);
	buf_free(&b);
	js_parse(J, &t, s, false, 1, NULL);
	k = js_compile_tree(J, &t);
	return js_run(J, js_closure(J, k, NULL), js_from_obj(J->global), 0,
	    NULL, JS_UNDEF);
}

/* Where that instruction comes from */
void
js_code_pos(const struct js_code *c, uint32_t pc, int *line, int *column)
{
	int low = 0, high = c->npos;

	while (high - low > 1) {
		int mid = (low + high) / 2;

		if (c->pos[mid].ins <= pc)
			low = mid;
		else
			high = mid;
	}
	js_source_pos(c->source, c->npos > 0 ? c->pos[low].pos : 0, line,
	    column);
}
