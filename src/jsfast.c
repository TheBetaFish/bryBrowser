/* SPDX-License-Identifier: 0BSD */
/* Scripts that run often, turned into what the processor itself understands.
 *
 * A function begins in the interpreter (jsrun.c). When it has been called, or
 * its loops have gone round, often enough, its instructions are translated,
 * one after the other. What comes out works with the same frames, the same
 * stack and the same variables as the interpreter. So the two can take over
 * from each other between any two instructions, and only what's common needs
 * to be here: for the rest there are functions in C that do what the
 * interpreter does.
 *
 * It's quick because of what it takes for granted. The interpreter notes where
 * something unusual went on: adding things that aren't numbers, or getting
 * things that aren't in arrays (seen, in struct js_code). Where nothing was
 * noted, it only looks whether things are as usual, and if they aren't, the
 * interpreter goes on from there, and the function is translated again later,
 * with that in mind. In between, what kind of value is where is known.
 *
 * Variables are always up to date in memory. Copies are kept in registers up
 * to the next place that others jump to, and in the innermost loops all the
 * way round. What's on the stack is only put there when somebody has to see it.
 */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>

#include "jsint.h"

uint32_t js_fast_when = UINT32_MAX;	/* rounds and calls before it's done */

#if defined(__x86_64__) && (defined(__linux__) || defined(__FreeBSD__))
#include <cpuid.h>

enum {
	ROOM = 32 << 20,		/* for all that's translated */
	LONGEST = 30000,		/* words that a function can have */
	WIDEST = 600,			/* variables and stack */
	MOST_TRIES = 25,
};

/* The same memory twice: here it can be written, and there it can be run. */
static uint8_t *here, *there;
static size_t used, common;
static bool full, rounds;		/* rounds: the processor has roundsd */
static struct js_fast *everything;

struct js_fast {
	struct js_code *k;		/* or NULL: it's gone */
	struct js_fast *before;		/* of the same function: may still run */
	struct js_fast *next, **prev;	/* in everything */
	const void *start;
	double *pool;
	int nloops;
	struct loop_in {		/* where it can be entered */
		int at, depth;
		const void *go;
		uint8_t *kinds;		/* what has to be where */
	} *loops;
};

/* Kinds of values. Sets of them say what something can be. */
enum {
	NUM = 1, STR = 2, ARR = 4, OBJ = 8, BOOL = 16, NONE = 32, HOLE = 64,
	ELSE = 128, ANY = 255, VALUE = ANY & ~HOLE, THING = ARR | OBJ,
};

/* ---- Instructions of the processor ---- */

enum { AX, CX, DX, BX, SP, BP, SI, DI };	/* and 8 to 15 */
/* What they're for, everywhere:
 *	AX, CX, DX, X0, X1	for a moment
 *	SI, DI, 8 to 11		values
 *	BX			the variables
 *	BP			turns an object into its address
 *	12			js, 13 the frame, 14 the caches
 *	15			undefined; numbers are less than this */
enum { JS = 12, FRAME, CACHE, LIMIT };
enum { X0, X1 };

enum {
	P66 = 1 << 24, PF3 = 2 << 24, PF2 = 3 << 24, W = 1 << 26,
	B8 = 1 << 27,		/* the register is a byte */
	LOAD = 0x8b | W, STORE = 0x89 | W, LOAD32 = 0x8b, STORE32 = 0x89,
	STORE16 = 0x89 | P66, STORE8 = 0x88 | B8,
	LEA = 0x8d | W, CMP = 0x3b | W, CMP32 = 0x3b, TEST = 0x85 | W,
	TEST32 = 0x85, TEST8 = 0x84 | B8, ADD = 0x03 | W, SUB = 0x2b | W,
	ADD32 = 0x03, AND32 = 0x23, OR32 = 0x0b, XOR32 = 0x33, SUB32 = 0x2b,
	IMUL32 = 0x0faf, MOVE_IF_0 = 0x0f44,
	ZERO8 = 0x0fb6, ZERO16 = 0x0fb7, SIGN8 = 0x0fbe, SIGN16 = 0x0fbf,
	LOADSD = PF2 | 0x0f10, STORESD = PF2 | 0x0f11, LOADSS = PF3 | 0x0f10,
	STORESS = PF3 | 0x0f11, MOVEX = 0x0f28,
	ADDSD = PF2 | 0x0f58, MULSD = PF2 | 0x0f59, SUBSD = PF2 | 0x0f5c,
	MINSD = PF2 | 0x0f5d, DIVSD = PF2 | 0x0f5e, MAXSD = PF2 | 0x0f5f,
	SQRTSD = PF2 | 0x0f51, COMPARE = P66 | 0x0f2e, XORPS = 0x0f57,
	ANDPS = 0x0f54, ORPS = 0x0f56,
	INT2D = PF2 | 0x0f2a, D2INT = PF2 | 0x0f2c, D2F = PF2 | 0x0f5a,
	F2D = PF3 | 0x0f5a, G2X = P66 | W | 0x0f6e, X2G = P66 | W | 0x0f7e,
	ROUNDSD = P66 | 0x0f3a0b,
};
/* With a number behind them */
enum { I_ADD, I_OR, I_AND = 4, I_SUB, I_XOR, I_CMP };
enum { I_SHL = 4, I_SHR, I_SAR = 7 };
/* Conditions */
enum { IF_O, IF_B = 2, IF_AE, IF_E, IF_NE, IF_BE, IF_A, IF_P = 10, IF_NP,
	IF_L, IF_GE, IF_LE, IF_G,
	IF_SAME, IF_DIFFER };	/* two doubles: also not NaN; or NaN */

struct mem { int base, index, scale; int32_t off; };
#define M(base, off) ((struct mem){ base, -1, 0, (int32_t)(off) })
#define MX(base, index, scale, off) ((struct mem){ base, index, scale, \
	(int32_t)(off) })
#define F(x) M(FRAME, offsetof(struct js_frame, x))
#define J_(x) M(JS, offsetof(struct js, x))
/* An object in register g, still with what says that it is one */
#define O_(g, type, x) MX(g, BP, 0, offsetof(type, x))

/* ---- What's known while a function is translated ---- */

enum in { IN_MEM, IN_X, IN_G, IN_INT, IN_K, IN_L, IN_FLAGS };
/* Something on the stack. IN_MEM: in its place; X, G: in a register, as it is;
 * INT: 32 bits that stand for a number; K: known; L: it's what the variable l
 * is; FLAGS: a condition, only up to the next instruction */
struct val {
	uint8_t in;
	bool home;			/* it's also in its place */
	bool plus;			/* INT without a sign */
	int8_t r;
	int l;
	jsv k;
};

typedef jsv (*helper)(js *J, struct js_frame *f, jsv *sp, const uint32_t *pc);

/* What comes behind everything else, since it's rare */
struct late {
	struct late *next;
	enum { L_EXIT, L_CALL, L_EDGE, L_NAN } what;
	uint8_t *from[10];
	int nfrom, at, depth;
	unsigned moves;
	struct val *st;			/* as it was there */
	helper fn;
	int res;			/* where its answer goes */
	enum { R_NONE, R_G, R_X, R_AX } how;
	uint8_t *back;
	struct again { bool x, whole; int8_t r; int32_t off; } *again;
	int nagain;
	int to;				/* L_EDGE */
};

struct loop {
	int from, to;
	int npins, pin[8];		/* variables that stay in registers */
};

struct mk {
	js *J;
	struct js_code *k;
	const uint32_t *ins;
	int n, nl, width;
	struct arena arena;
	struct js_fast *f;

	/* What comes out */
	uint8_t *p, *start, *end;
	bool full, wrong;
	uint32_t *where;		/* of those that are jumped to */
	struct fix { uint8_t *from; int to; } *fixes;
	int nfixes, fixes_room;
	struct late *lates, **last, *recent;
	int npool;

	/* Blocks: what's at which place when they begin */
	int *block;			/* by instruction; -1: none */
	int nblocks;
	int *at, *deep;			/* by block; deep -1: not reached */
	uint8_t *kinds;
	bool *todo;
	int *loop_of;
	struct loop *loops;
	int nloops;
	int seed, seed_depth;		/* where it's entered now, or -1 */
	uint8_t *seeds;

	/* The place that's looked at */
	bool making;
	uint8_t *t;			/* kinds: variables, then stack */
	int *from;			/* which variable's value it is */
	int depth;

	struct val *st;
	int d;
	int8_t *lx, *lg, *li;		/* a copy of a variable: as it is; as
					 * 32 bits */
	uint8_t xn[16], gn[16];		/* used how often on the stack */
	int xl[16], gl[16];		/* of which variable, or -1 */
	bool exact[16];			/* li: the number is just that */
	uint32_t xhold, ghold, xpin;
	int turn;
	int loop;
	int sure;			/* found to be a number just now */
	unsigned moves;			/* goes up when registers change */
	int now;
};

#define ARENA(m, type, n) ((type *)arena_get(&(m)->arena, sizeof(type) * \
	(size_t)((n) > 0 ? (n) : 1)))

static void
byte(struct mk *m, int b)
{
	if (m->p < m->end)
		*m->p++ = (uint8_t)b;
	else
		m->full = true;
}

static void
four(struct mk *m, int32_t v)
{
	int i;

	for (i = 0; i < 4; i++)
		byte(m, (uint32_t)v >> (8 * i) & 255);
}

static void
opcode(struct mk *m, int op, int reg, int index, int base)
{
	static const uint8_t before[] = { 0, 0x66, 0xf3, 0xf2 };
	int rex = (op & W ? 8 : 0) | (reg & 8 ? 4 : 0) | (index & 8 ? 2 : 0) |
	    (base & 8 ? 1 : 0);

	if (op >> 24 & 3)
		byte(m, before[op >> 24 & 3]);
	if (rex != 0 || (op & B8 && reg >= 4))
		byte(m, 0x40 | rex);
	if (op & 0xff0000)
		byte(m, op >> 16 & 255);
	if (op & 0xffff00)
		byte(m, op >> 8 & 255);
	byte(m, op & 255);
}

/* With two registers */
static void
rr(struct mk *m, int op, int reg, int other)
{
	opcode(m, op, reg, 0, other);
	byte(m, 0xc0 | (reg & 7) << 3 | (other & 7));
}

/* With a register and memory */
static void
rm(struct mk *m, int op, int reg, struct mem a)
{
	int mod = a.off == 0 && (a.base & 7) != BP ? 0 : a.off >= -128 &&
	    a.off < 128 ? 1 : 2;

	opcode(m, op, reg, a.index > 0 ? a.index : 0, a.base);
	if (a.index >= 0 || (a.base & 7) == SP) {
		byte(m, mod << 6 | (reg & 7) << 3 | 4);
		byte(m, a.scale << 6 | (a.index >= 0 ? a.index & 7 : 4) << 3 |
		    (a.base & 7));
	} else
		byte(m, mod << 6 | (reg & 7) << 3 | (a.base & 7));
	if (mod == 1)
		byte(m, a.off & 255);
	else if (mod == 2)
		four(m, a.off);
}

/* With a register and a number. w: W or 0 */
static void
ri(struct mk *m, int w, int what, int r, int32_t v)
{
	bool few = v >= -128 && v < 128;

	rr(m, (few ? 0x83 : 0x81) | w, what, r);
	if (few)
		byte(m, v & 255);
	else
		four(m, v);
}

static void
mi(struct mk *m, int w, int what, struct mem a, int32_t v)
{
	bool few = v >= -128 && v < 128;

	rm(m, (few ? 0x83 : 0x81) | w, what, a);
	if (few)
		byte(m, v & 255);
	else
		four(m, v);
}

/* A byte in memory with a number: compare, or test its bits */
static void
cmp8(struct mk *m, struct mem a, int v)
{
	rm(m, 0x80, I_CMP, a);
	byte(m, v);
}

static void
test8(struct mk *m, struct mem a, int v)
{
	rm(m, 0xf6, 0, a);
	byte(m, v);
}

static void
shift(struct mk *m, int w, int what, int r, int by)
{
	rr(m, 0xc1 | w, what, r);
	byte(m, by);
}

/* A number into a register */
static void
put(struct mk *m, int r, uint64_t v)
{
	bool wide = v > UINT32_MAX;

	if (wide || r & 8)
		byte(m, 0x40 | (wide ? 8 : 0) | r >> 3);
	byte(m, 0xb8 | (r & 7));
	four(m, (int32_t)(uint32_t)v);
	if (wide)
		four(m, (int32_t)(uint32_t)(v >> 32));
}

static void
put_ptr(struct mk *m, int r, const void *p)
{
	put(m, r, (uintptr_t)p);
}

/* Jumps give where their distance is, for later. */
static uint8_t *
jump(struct mk *m)
{
	byte(m, 0xe9);
	four(m, 0);
	return m->p - 4;
}

static uint8_t *
jump_if(struct mk *m, int cond)
{
	byte(m, 0x0f);
	byte(m, 0x80 | cond);
	four(m, 0);
	return m->p - 4;
}

static void
aim(struct mk *m, uint8_t *from, const uint8_t *to)
{
	int32_t by = (int32_t)(to - (from + 4));

	if (!m->full)
		memcpy(from, &by, 4);
}

static void
land(struct mk *m, uint8_t *from)
{
	aim(m, from, m->p);
}

static void
call_c(struct mk *m, const void *f)
{
	put_ptr(m, AX, f);
	rr(m, 0xff, 2, AX);
}

/* ---- Registers ---- */

#define HOME(i) M(BX, ((m)->nl + (i)) * 8)	/* on the stack */
#define VAR(l) M(BX, (l) * 8)

static const uint8_t values_g[] = { SI, DI, 8, 9, 10, 11 };

static void spill(struct mk *m, struct val *v, int i);

static void
forget_x(struct mk *m, int r)
{
	if (m->xl[r] >= 0) {
		m->lx[m->xl[r]] = -1;
		m->xl[r] = -1;
	}
}

static void
forget_g(struct mk *m, int r)
{
	int l = m->gl[r];

	if (l >= 0) {
		if (m->lg[l] == r)
			m->lg[l] = -1;
		if (m->li[l] == r)
			m->li[l] = -1;
		m->gl[r] = -1;
	}
}

/* A register that nobody needs, or not any more */
static int
new_x(struct mk *m)
{
	int i, r, best = -1;

	m->moves++;
	for (i = 0; i < 14; i++) {
		r = 2 + (m->turn + i) % 14;
		if ((m->xhold | m->xpin) >> r & 1 || m->xn[r] > 0)
			continue;
		if (m->xl[r] < 0) {
			best = r;
			break;
		}
		if (best < 0)
			best = r;
	}
	if (best < 0) {
		for (i = 0; i < m->d; i++)
			if (m->st[i].in == IN_X && !((m->xhold | m->xpin) >>
			    m->st[i].r & 1))
				break;
		if (i == m->d) {
			m->wrong = true;
			return 2;
		}
		best = m->st[i].r;
		for (; i < m->d; i++)
			if (m->st[i].in == IN_X && m->st[i].r == best)
				spill(m, &m->st[i], i);
	}
	m->turn = (best - 2 + 1) % 14;
	forget_x(m, best);
	m->xhold |= 1u << best;
	return best;
}

static int
new_g(struct mk *m)
{
	int i, r, best = -1;

	m->moves++;
	for (i = 0; i < COUNT(values_g); i++) {
		r = values_g[(m->turn + i) % COUNT(values_g)];
		if (m->ghold >> r & 1 || m->gn[r] > 0)
			continue;
		if (m->gl[r] < 0) {
			best = r;
			break;
		}
		if (best < 0)
			best = r;
	}
	if (best < 0) {
#define USES(v) (((v).in == IN_G || (v).in == IN_INT))
		for (i = 0; i < m->d; i++)
			if (USES(m->st[i]) && !(m->ghold >> m->st[i].r & 1))
				break;
		if (i == m->d) {
			m->wrong = true;
			return SI;
		}
		best = m->st[i].r;
		for (; i < m->d; i++)
			if (USES(m->st[i]) && m->st[i].r == best)
				spill(m, &m->st[i], i);
	}
	m->turn++;
	forget_g(m, best);
	m->ghold |= 1u << best;
	return best;
}

/* v isn't there any more. */
static void
let_go(struct mk *m, struct val *v)
{
	if (v->in == IN_X)
		m->xn[v->r]--;
	else if (USES(*v))
		m->gn[v->r]--;
}

static void
in_x(struct mk *m, struct val *v, int r)
{
	let_go(m, v);
	v->in = IN_X;
	v->r = (int8_t)r;
	m->xn[r]++;
}

static void
in_g(struct mk *m, struct val *v, int r)
{
	let_go(m, v);
	v->in = IN_G;
	v->r = (int8_t)r;
	m->gn[r]++;
}

static struct val *
push(struct mk *m)
{
	struct val *v = &m->st[m->d++];

	if (m->d > m->width) {
		m->wrong = true;
		m->d--;
	}
	memset(v, 0, sizeof(*v));
	return v;
}

static void push_x(struct mk *m, int r) { in_x(m, push(m), r); }
static void push_g(struct mk *m, int r) { in_g(m, push(m), r); }

static void
push_int(struct mk *m, int r, bool plus)
{
	struct val *v = push(m);

	v->in = IN_INT;
	v->r = (int8_t)r;
	v->plus = plus;
	m->gn[r]++;
}

static void
push_k(struct mk *m, jsv k)
{
	struct val *v = push(m);

	v->in = IN_K;
	v->k = k;
}

static void
pop(struct mk *m, int n)
{
	while (n-- > 0 && m->d > 0)
		let_go(m, &m->st[--m->d]);
}

/* The 32 bits in g as a double */
static void
to_double(struct mk *m, int x, int g, bool plus)
{
	rr(m, XORPS, x, x);
	rr(m, INT2D | (plus ? W : 0), x, g);
}

/* Something with only its first bits set is near what's in LIMIT. */
static bool
is_word(jsv k)
{
	return JS_TAG(k) == JT_WORD;
}

static void
put_k(struct mk *m, int r, jsv k)
{
	if (is_word(k))
		rm(m, LEA, r, M(LIMIT, k & 0xff));
	else
		put(m, r, k);
}

/* Write it there, as it is. This only uses AX and X0. */
static void
keep(struct mk *m, const struct val *v, int i, struct mem to)
{
	int r;

	switch (v->in) {
	case IN_MEM:
		rm(m, LOAD, AX, HOME(i));
		rm(m, STORE, AX, to);
		break;
	case IN_X:
		rm(m, STORESD, v->r, to);
		break;
	case IN_G:
		rm(m, STORE, v->r, to);
		break;
	case IN_INT:
		to_double(m, X0, v->r, v->plus);
		rm(m, STORESD, X0, to);
		break;
	case IN_K:
		if (v->k == JS_UNDEF) {
			rm(m, STORE, LIMIT, to);
			break;
		}
		put_k(m, AX, v->k);
		rm(m, STORE, AX, to);
		break;
	case IN_L:
		/* What's in registers now may not be what it was there. */
		r = -1;
		if (m->making && m->lx[v->l] >= 0) {
			rm(m, STORESD, m->lx[v->l], to);
			break;
		}
		if (m->making)
			r = m->lg[v->l];
		if (r < 0) {
			rm(m, LOAD, AX, VAR(v->l));
			r = AX;
		}
		rm(m, STORE, r, to);
		break;
	default:
		m->wrong = true;
	}
}

static void
spill(struct mk *m, struct val *v, int i)
{
	if (!v->home)
		keep(m, v, i, HOME(i));
	let_go(m, v);
	v->in = IN_MEM;
	v->home = true;
}

/* Everything on the stack into its place. It may also stay where it is. */
static void
settle(struct mk *m)
{
	int i;

	for (i = 0; i < m->d; i++)
		if (!m->st[i].home) {
			keep(m, &m->st[i], i, HOME(i));
			m->st[i].home = true;
		}
}

/* Nothing is in registers any more: somebody else was here. */
static void
forget(struct mk *m)
{
	int i;

	for (i = 0; i < m->d; i++) {
		if (!m->st[i].home)
			m->wrong = true;
		let_go(m, &m->st[i]);
		m->st[i].in = IN_MEM;
	}
	for (i = 0; i < 16; i++) {
		forget_x(m, i);
		forget_g(m, i);
	}
	m->moves++;
}

/* The variables that stay in registers have to be there now. */
static void
ready(struct mk *m)
{
	const struct loop *l = m->loop >= 0 ? &m->loops[m->loop] : NULL;
	int i;

	for (i = 0; l != NULL && i < l->npins; i++)
		if (m->lx[l->pin[i]] < 0) {
			rm(m, LOADSD, 15 - i, VAR(l->pin[i]));
			m->lx[l->pin[i]] = (int8_t)(15 - i);
			m->xl[15 - i] = l->pin[i];
			m->moves++;
		}
}

/* ---- The way out ---- */

static struct late *
late_new(struct mk *m, int what)
{
	struct late *l = ARENA(m, struct late, 1);

	memset(l, 0, sizeof(*l));
	l->what = what;
	l->at = m->now;
	l->depth = m->d;
	l->moves = m->moves;
	l->st = ARENA(m, struct val, m->d);
	memcpy(l->st, m->st, sizeof(struct val) * (size_t)m->d);
	*m->last = m->recent = l;
	m->last = &l->next;
	return l;
}

static void
late_if(struct mk *m, struct late *l, int cond)
{
	if (l->nfrom == COUNT(l->from) || l->moves != m->moves) {
		m->wrong = true;
		return;
	}
	l->from[l->nfrom++] = jump_if(m, cond);
}

/* If so, it isn't as usual: the interpreter goes on, from the beginning of
 * this instruction. */
static void
exit_if(struct mk *m, int cond)
{
	struct late *l = m->recent;

	/* The last few are often the same. */
	if (l == NULL || l->what != L_EXIT || l->at != m->now || l->moves !=
	    m->moves || l->depth != m->d || l->nfrom == COUNT(l->from))
		l = late_new(m, L_EXIT);
	late_if(m, l, cond);
}

/* If so, the function has to do it, and then it goes on at late_back(). */
static struct late *
slow(struct mk *m, helper fn, int how, int res)
{
	struct late *l = late_new(m, L_CALL);

	l->fn = fn;
	l->how = how;
	l->res = res;
	return l;
}

static void
again(struct late *l, bool x, bool whole, int r, struct mem at)
{
	l->again[l->nagain++] = (struct again){ x, whole, (int8_t)r, at.off };
}

/* What's in registers now has to be there again after it. */
static void
late_back(struct mk *m, struct late *l)
{
	int i, r;

	l->back = m->p;
	l->again = ARENA(m, struct again, m->d + 32);
	for (i = 0; i < m->d; i++) {
		const struct val *v = &m->st[i];

		if (v->in == IN_X && v->r != (l->how == R_X ? l->res : -1))
			again(l, true, false, v->r, HOME(i));
		else if (USES(*v))
			again(l, false, v->in == IN_INT, v->r, HOME(i));
	}
	for (r = 2; r < 16; r++) {
		if (m->xl[r] >= 0)
			again(l, true, false, r, VAR(m->xl[r]));
		if (m->gl[r] >= 0)
			again(l, false, m->li[m->gl[r]] == r, r,
			    VAR(m->gl[r]));
	}
}

static void
common_go(struct mk *m, size_t to)
{
	aim(m, jump(m), here + to);
}

static size_t leave_at, call_at, start_at;

static void
late_make(struct mk *m, struct late *l)
{
	int i, j;
	uint8_t *over;

	m->making = false;		/* for keep(): not as it is now */
	for (i = 0; i < l->nfrom; i++)
		land(m, l->from[i]);
	switch (l->what) {
	case L_EDGE:
		for (i = 0; i < m->loops[m->loop_of[l->to]].npins; i++)
			rm(m, LOADSD, 15 - i, VAR(m->loops[m->loop_of[l->to]].
			    pin[i]));
		aim(m, jump(m), m->start + m->where[l->to]);
		return;
	case L_NAN:
		put(m, AX, JS_NAN);
		rr(m, G2X, l->res, AX);
		aim(m, jump(m), l->back);
		return;
	default:
		break;
	}
	for (i = 0; i < l->depth; i++)
		if (!l->st[i].home)
			keep(m, &l->st[i], i, HOME(i));
	put_ptr(m, CX, m->ins + l->at);
	rm(m, LEA, DX, HOME(l->depth));
	if (l->what == L_EXIT) {
		common_go(m, leave_at);
		return;
	}
	rr(m, LOAD, DI, JS);
	rr(m, LOAD, SI, FRAME);
	call_c(m, (const void *)(uintptr_t)l->fn);
	if (l->how == R_G)
		rr(m, LOAD, l->res, AX);
	else if (l->how == R_X)
		rr(m, G2X, l->res, AX);
	for (i = 0; i < l->nagain; i++) {
		struct again *a = &l->again[i];

		for (j = 0; j < i; j++)
			if (l->again[j].x == a->x && l->again[j].r == a->r)
				break;
		if (j < i || ((l->how == R_G && !a->x) || (l->how == R_X &&
		    a->x) ? a->r == l->res : false))
			continue;
		if (a->x)
			rm(m, LOADSD, a->r, M(BX, a->off));
		else if (!a->whole)
			rm(m, LOAD, a->r, M(BX, a->off));
		else {
			rm(m, D2INT | W, a->r, M(BX, a->off));
			rr(m, LOAD32, a->r, a->r);
		}
	}
	over = jump(m);
	aim(m, over, l->back);
}

/* Jump to an instruction, if so (or -1: always). */
static void
go(struct mk *m, int cond, int to)
{
	int loop = m->loop_of[to];
	uint8_t *from;

	settle(m);
	if (loop == m->loop)
		ready(m);
	from = cond >= 0 ? jump_if(m, cond) : jump(m);
	if (loop >= 0 && loop != m->loop && m->loops[loop].npins > 0) {
		struct late *l = late_new(m, L_EDGE);

		l->from[l->nfrom++] = from;
		l->to = to;
		return;
	}
	if (m->nfixes == m->fixes_room) {
		m->fixes_room = m->fixes_room > 0 ? m->fixes_room * 2 : 64;
		m->fixes = xrealloc(m->fixes, sizeof(*m->fixes) *
		    (size_t)m->fixes_room);
	}
	m->fixes[m->nfixes++] = (struct fix){ from, to };
}

/* ---- What kinds of values there are ---- */

static uint8_t
kind_of(jsv v)
{
	if (js_is_num(v))
		return NUM;
	switch (JS_TAG(v)) {
	case JT_STR: return STR;
	case JT_OBJ: return js_class(js_ptr(v)) == OBJ_ARRAY ? ARR : OBJ;
	case JT_WORD:
		return v == JS_TRUE || v == JS_FALSE ? BOOL : v == JS_HOLE ?
		    HOLE : NONE;
	default: return ELSE;
	}
}

#define T(i) (m->t[m->nl + m->depth - 1 - (i)])
#define FROM(i) (m->from[m->nl + m->depth - 1 - (i)])

static void
know_push(struct mk *m, uint8_t t)
{
	if (m->nl + ++m->depth > m->width) {
		m->wrong = true;
		m->depth--;
		return;
	}
	T(0) = t;
	FROM(0) = -1;
}

static void
know_pop(struct mk *m, int n)
{
	m->depth -= n;
	if (m->depth < 0) {
		m->wrong = true;
		m->depth = 0;
	}
}

/* It's been looked at, and it's one of these. */
static void
know(struct mk *m, int i, uint8_t t)
{
	T(i) &= t;
	if (FROM(i) >= 0)
		m->t[FROM(i)] &= t;
}

static void
know_var(struct mk *m, int l, uint8_t t)
{
	int i;

	for (i = m->nl; i < m->nl + m->depth; i++)
		if (m->from[i] == l)
			m->from[i] = -1;
	m->t[l] = t;
}

/* What the interpreter noted. 1: anything goes; more: see NOTE_ in jsint.h */
static int
seen(const struct mk *m, int at)
{
	return m->k->dull ? 1 : m->k->seen[at] & 127;
}

/* Arrive at an instruction with what's known now. The first time around, it's
 * remembered there; then, it has to be so. */
static void
reach(struct mk *m, int to)
{
	int b, i;
	uint8_t *t;
	bool more = false;

	if (to < 0 || to >= m->n || (b = m->block[to]) < 0) {
		m->wrong = true;
		return;
	}
	t = m->kinds + (size_t)b * (size_t)m->width;
	if (m->making) {
		if (m->deep[b] != m->depth)
			m->wrong = true;
		for (i = 0; i < m->nl + m->depth; i++)
			if (m->t[i] & ~t[i])
				m->wrong = true;
		return;
	}
	if (m->deep[b] < 0) {
		m->deep[b] = m->depth;
		more = true;
		memset(t, 0, (size_t)m->width);
	} else if (m->deep[b] != m->depth) {
		m->wrong = true;
		return;
	}
	for (i = 0; i < m->nl + m->depth; i++) {
		uint8_t want = i < m->nl && (m->ins[to] & 255) == OP_LOOP &&
		    seen(m, to) == 1 ? ANY : m->t[i];

		if (want & ~t[i]) {
			t[i] |= want;
			more = true;
		}
	}
	if (more)
		m->todo[b] = true;
}

/* How things are done. The same answers have to come out when it's looked at
 * and when it's made. */
static bool
two_numbers(const struct mk *m, int at)
{
	return seen(m, at) != 1 && T(0) & NUM && T(1) & NUM;
}

static bool
one_number(const struct mk *m, int at)
{
	return seen(m, at) != 1 && T(0) & NUM;
}

/* An object that things are got from or set in */
static bool
sure_thing(const struct mk *m, int at, int i)
{
	return seen(m, at) != 1 && seen(m, at) != NOTE_TEXT && T(i) & THING;
}

static bool
is_length(const struct mk *m, uint32_t w)
{
	js *J = m->J;

	return m->k->consts[w >> 8] == NAME(length);
}

/* Typed arrays, by what's noted: -1 for others */
static int
typed_kind(int note)
{
	return note >= NOTE_TYPED && note < NOTE_TYPED + 9 ? note -
	    NOTE_TYPED : -1;
}

/* A function that can be done right here, if it's called with n of them */
static int
quick(const struct mk *m, int at, int n)
{
	int q = seen(m, at) - NOTE_QUICK, i;

	if (q <= 0 || q >= Q_COUNT)
		return 0;
	if (n != (q == Q_MIN || q == Q_MAX || q == Q_IMUL ? 2 : 1))
		return 0;
	if (q <= Q_ROUND && !rounds)
		return 0;
	for (i = 0; i < n; i++)
		if (!(T(i) & NUM))
			return 0;
	if (q == Q_CODE_AT && !(T(1) & STR))
		return 0;
	return T(n + 1) & OBJ ? q : 0;
}

/* What an instruction does to what's known. False: nothing comes after it. */
static bool
flow(struct mk *m, int at)
{
	uint32_t w = m->ins[at];
	enum js_op op = w & 255;
	int a = (int)(w >> 8), i, n, s = seen(m, at);
	uint8_t t, u;

	switch (op) {
	case OP_CONST: know_push(m, kind_of(m->k->consts[a])); break;
	case OP_INT: know_push(m, NUM); break;
	case OP_UNDEF: case OP_NULL: know_push(m, NONE); break;
	case OP_TRUE: case OP_FALSE: know_push(m, BOOL); break;
	case OP_HOLE: know_push(m, HOLE); break;
	case OP_POP: know_pop(m, 1); break;
	case OP_DUP:
		t = T(0);
		i = FROM(0);
		know_push(m, t);
		FROM(0) = i;
		break;
	case OP_DUP2:
		for (n = 0; n < 2; n++) {
			t = T(1);
			i = FROM(1);
			know_push(m, t);
			FROM(0) = i;
		}
		break;
	case OP_SWAP: case OP_ROT3: case OP_ROT4:
		n = op == OP_SWAP ? 1 : op == OP_ROT3 ? 2 : 3;
		t = T(0);
		a = FROM(0);
		for (i = 0; i < n; i++) {
			T(i) = T(i + 1);
			FROM(i) = FROM(i + 1);
		}
		T(n) = t;
		FROM(n) = a;
		break;
	case OP_DEPTH:
		if (m->nl + a > m->width || a > m->depth)
			m->wrong = true;
		else
			m->depth = a;
		break;
	case OP_GETL: case OP_GETLC:
		if (op == OP_GETLC)
			m->t[a] &= VALUE;
		know_push(m, m->t[a]);
		FROM(0) = a;
		break;
	case OP_SETL: case OP_SETLC:
		t = T(0);
		if (FROM(0) != a)
			know_var(m, a, t);
		know_pop(m, 1);
		break;
	case OP_GETB: case OP_GETU: case OP_GETG: case OP_GETGT:
		know_push(m, ANY);
		if (op == OP_GETG || op == OP_GETGT)
			T(0) = VALUE;
		break;
	case OP_GETBC: case OP_GETUC: know_push(m, VALUE); break;
	case OP_SETB: case OP_SETBC: case OP_SETU: case OP_SETUC: case
	    OP_SETG: case OP_SETGS:
		know_pop(m, 1);
		break;
	case OP_BOX: case OP_BOXHOLE: case OP_BOXUNDEF:
		know_var(m, a, ELSE);
		break;
	case OP_HOLEL: know_var(m, a, HOLE); break;
	case OP_UNDEFL: know_var(m, a, NONE); break;
	case OP_GET:
		if (is_length(m, w) && ((s == 0 && T(0) & ARR) || (s ==
		    NOTE_TEXT && T(0) & STR))) {
			know(m, 0, s == 0 ? ARR : STR);
			know_pop(m, 1);
			know_push(m, NUM);
			break;
		}
		if (sure_thing(m, at, 0))
			know(m, 0, THING);
		know_pop(m, 1);
		know_push(m, ANY);
		break;
	case OP_GETM:
		if (sure_thing(m, at, 0))
			know(m, 0, THING);
		else if (s == NOTE_TEXT && T(0) & STR)
			know(m, 0, STR);
		t = T(0);
		i = FROM(0);
		T(0) = ANY;
		FROM(0) = -1;
		know_push(m, t);
		FROM(0) = i;
		break;
	case OP_SET:
		if (sure_thing(m, at, 1))
			know(m, 1, THING);
		know_pop(m, 2);
		break;
	case OP_DEF: know_pop(m, 1); break;
	case OP_GETX:
		t = VALUE;
		if (s != 1 && T(0) & NUM && T(1) & (typed_kind(s) >= 0 ? OBJ :
		    ARR)) {
			know(m, 0, NUM);
			know(m, 1, typed_kind(s) >= 0 ? OBJ : ARR);
			if (typed_kind(s) >= 0)
				t = NUM;
		}
		know_pop(m, 2);
		know_push(m, t);
		break;
	case OP_SETX:
		if (s != 1 && T(1) & NUM && T(2) & (typed_kind(s) >= 0 ? OBJ :
		    ARR) && (typed_kind(s) < 0 || T(0) & NUM)) {
			if (typed_kind(s) >= 0)
				know(m, 0, NUM);
			know(m, 1, NUM);
			know(m, 2, typed_kind(s) >= 0 ? OBJ : ARR);
		}
		know_pop(m, 3);
		break;
	case OP_OBJECT: know_push(m, OBJ); break;
	case OP_CALL:
		n = quick(m, at, a);
		if (n != 0) {
			for (i = 0; i < a; i++)
				know(m, i, NUM);
			if (n == Q_CODE_AT)
				know(m, 1, STR);
		}
		know_pop(m, a + 2);
		know_push(m, n != 0 ? NUM : VALUE);
		break;
	case OP_NEW:
		know_pop(m, a + 1);
		know_push(m, THING);
		break;
	case OP_CALLA:
		know_pop(m, 3);
		know_push(m, VALUE);
		break;
	case OP_JMP: reach(m, a); return false;
	case OP_JT: case OP_JF: know_pop(m, 1); reach(m, a); break;
	case OP_JTK: case OP_JFK: case OP_JNNK: case OP_JNU:
		reach(m, a);
		know_pop(m, 1);
		break;
	case OP_JNN: reach(m, a); break;
	case OP_LOOP: break;
	case OP_JLT: case OP_JNLT: case OP_JGT: case OP_JNGT: case OP_JSAME:
	case OP_JDIFFER:
		if (two_numbers(m, at)) {
			know(m, 0, NUM);
			know(m, 1, NUM);
		}
		know_pop(m, 2);
		reach(m, a);
		break;
	case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD:
	case OP_POW: case OP_AND: case OP_OR: case OP_XOR: case OP_SHL:
	case OP_SHR: case OP_USHR:
		t = NUM | ELSE;
		/* A bigint can't be mixed with anything else. */
		if (T(0) == NUM || T(1) == NUM || op == OP_USHR)
			t = NUM;
		if (op == OP_ADD)
			t = T(0) == NUM && T(1) == NUM ? NUM : T(0) == STR ||
			    T(1) == STR ? STR : NUM | STR | ELSE;
		if (two_numbers(m, at)) {
			know(m, 0, NUM);
			know(m, 1, NUM);
			t = NUM;
		}
		know_pop(m, 2);
		know_push(m, t);
		break;
	case OP_LT: case OP_GT: case OP_LE: case OP_GE: case OP_EQ: case OP_NE:
	case OP_SAME: case OP_DIFFER:
		if (two_numbers(m, at)) {
			know(m, 0, NUM);
			know(m, 1, NUM);
		}
		/* FALLTHROUGH */
	case OP_IN: case OP_INSTANCE:
		know_pop(m, 2);
		know_push(m, BOOL);
		break;
	case OP_NOT:
		know_pop(m, 1);
		know_push(m, BOOL);
		break;
	case OP_NEG: case OP_TILDE: case OP_INC: case OP_DEC: case OP_NUMERIC:
	case OP_PLUS:
		if (one_number(m, at)) {
			know(m, 0, NUM);
			if (op == OP_NUMERIC)
				break;
			t = NUM;
		} else
			t = op == OP_PLUS ? NUM : NUM | ELSE;
		know_pop(m, 1);
		know_push(m, t);
		break;
	case OP_INCL: case OP_DECL:
		know_var(m, a, s != 1 && m->t[a] & NUM ? NUM : NUM | ELSE);
		break;
	case OP_TYPEOF:
	case OP_TOSTR:
		know_pop(m, 1);
		know_push(m, STR);
		break;
	case OP_THIS: know_push(m, m->k->strict ? ANY : THING); break;
	case OP_CALLEE: know_push(m, OBJ); break;
	case OP_RET: case OP_RETD: case OP_THROW: case OP_RETHROW: case
	    OP_CONSTERR: case OP_DELS:
		return false;
	case OP_NEXT: case OP_FORNEXT:
		know_var(m, a, ANY);
		if (op == OP_NEXT)
			know_var(m, a + 1, ANY);
		reach(m, (int)(m->ins[at + 1] >> 8));
		know_push(m, VALUE);
		break;
	case OP_YIELD: case OP_YIELDRAW: case OP_AWAIT: case OP_INITIAL: case
	    OP_YSTAR: case OP_YSTARGO: case OP_ACHECK: case OP_ANEXT: case
	    OP_ACLOSE: case OP_AITER: case OP_JRET:
		m->wrong = true;
		return false;
	default:
		/* Those that C does. What's near the top may have changed. */
		n = js_effect(op, a, m->depth);
		m->depth += n;
		if (m->depth < 0 || m->nl + m->depth > m->width) {
			m->wrong = true;
			return false;
		}
		for (i = 0; i < 4 && i < m->depth; i++) {
			T(i) = ANY;
			FROM(i) = -1;
		}
		u = op == OP_CONCAT ? STR : op == OP_ARRAY ? ARR : 0;
		if (u != 0)
			T(0) = u;
		if (op == OP_ITER || op == OP_CLOSE || op == OP_CLOSEQ || op ==
		    OP_FORIN || op == OP_DNEXT || op == OP_DREST || op ==
		    OP_WITHOBJ)
			for (i = a; i < a + 2 && i < m->nl; i++)
				know_var(m, i, ANY);
		break;
	}
	return true;
}

static int
length_of(uint32_t w)
{
	switch (w & 255) {
	case OP_GET: case OP_GETM: case OP_SET: case OP_DEF: case OP_GETG:
	case OP_GETGT: case OP_SETG: case OP_SETGS: case OP_NEXT: case
	    OP_FORNEXT:
		return 2;
	default:
		return 1;
	}
}

static bool
is_jump(int op)
{
	return (op >= OP_JMP && op <= OP_JNU) || (op >= OP_JLT && op <=
	    OP_JDIFFER);
}

static void
arrive(struct mk *m, int b)
{
	int i;

	memcpy(m->t, m->kinds + (size_t)b * (size_t)m->width,
	    (size_t)m->width);
	m->depth = m->deep[b];
	for (i = 0; i < m->width; i++)
		m->from[i] = -1;
}

/* Would C have to be called there every time? */
static bool
calls(const struct mk *m, int at)
{
	enum js_op op = m->ins[at] & 255;

	switch (op) {
	case OP_CALL: return seen(m, at) <= NOTE_QUICK;
	case OP_GETX: case OP_SETX: case OP_ADD: case OP_SUB: case OP_MUL: case
	    OP_DIV: case OP_MOD: case OP_AND: case OP_OR: case OP_XOR: case
	    OP_SHL: case OP_SHR: case OP_USHR: case OP_LT: case OP_GT: case
	    OP_LE: case OP_GE: case OP_JLT: case OP_JNLT: case OP_JGT: case
	    OP_JNGT: case OP_INC: case OP_DEC: case OP_INCL: case OP_DECL:
	case OP_NEG: case OP_TILDE: case OP_PLUS: case OP_NUMERIC:
		return seen(m, at) == 1;
	case OP_JMP: case OP_JT: case OP_JF: case OP_JTK: case OP_JFK: case
	    OP_JNN: case OP_JNNK: case OP_JNU: case OP_LOOP: case OP_SAME:
	case OP_DIFFER: case OP_EQ: case OP_NE: case OP_JSAME: case
	    OP_JDIFFER: case OP_NOT: case OP_THIS: case OP_CALLEE: case OP_RET:
	case OP_HOLEL: case OP_UNDEFL: case OP_GETG: case OP_GETGT: case
	    OP_SETG: case OP_SETGS: case OP_GET: case OP_GETM: case OP_SET:
		return false;
	default:
		return op >= OP_BOX;
	}
}

/* Where jumps go to, and what's there. */
static void
blocks(struct mk *m)
{
	int at, i, b, again = 1;
	bool *lead = ARENA(m, bool, m->n + 1);

	memset(lead, 0, (size_t)m->n + 1);
	lead[0] = true;
	for (at = 0; at < m->n; at += length_of(m->ins[at])) {
		int op = m->ins[at] & 255, to = (int)(m->ins[at] >> 8);

		if (is_jump(op) || op == OP_NEXT || op == OP_FORNEXT) {
			if (!is_jump(op))
				to = (int)(m->ins[at + 1] >> 8);
			if (to >= m->n) {
				m->wrong = true;
				return;
			}
			lead[to] = true;
			m->nloops += to <= at;
		} else if (op == OP_LOOP)
			lead[at] = true;
	}
	m->block = ARENA(m, int, m->n + 1);
	for (i = 0; i <= m->n; i++)
		m->block[i] = lead[i] ? m->nblocks++ : -1;
	if ((size_t)m->nblocks * (size_t)m->width > 4 << 20) {
		m->wrong = true;
		return;
	}
	m->at = ARENA(m, int, m->nblocks);
	m->deep = ARENA(m, int, m->nblocks);
	m->todo = ARENA(m, bool, m->nblocks);
	m->kinds = ARENA(m, uint8_t, m->nblocks * m->width);
	for (i = b = 0; i < m->n; i++)
		if (lead[i])
			m->at[b++] = i;
	for (i = 0; i < m->nblocks; i++) {
		m->deep[i] = -1;
		m->todo[i] = false;
	}
	/* As a call begins */
	for (i = 0; i < m->nl; i++) {
		m->t[i] = i < m->k->nparams || i == m->k->args_slot || i ==
		    m->k->rest_slot ? VALUE : NONE;
		m->from[i] = -1;
	}
	m->depth = 0;
	reach(m, 0);
	if (m->seed >= 0) {
		memcpy(m->t, m->seeds, (size_t)m->width);
		m->depth = m->seed_depth;
		reach(m, m->seed);
	}
	while (again > 0 && !m->wrong)
		for (again = b = 0; b < m->nblocks; b++) {
			if (!m->todo[b])
				continue;
			m->todo[b] = false;
			again++;
			arrive(m, b);
			for (at = m->at[b]; !m->wrong;) {
				int n = length_of(m->ins[at]);

				if (!flow(m, at))
					break;
				at += n;
				if (at >= m->n) {
					m->wrong = true;
					break;
				}
				if (lead[at]) {
					reach(m, at);
					break;
				}
			}
		}
}

/* The innermost loops, and which variables stay in registers there */
static void
loops(struct mk *m)
{
	struct loop *all = ARENA(m, struct loop, m->nloops);
	int n = 0, at, i, j, *count = ARENA(m, int, m->nl);

	m->loop_of = ARENA(m, int, m->n + 1);
	for (i = 0; i <= m->n; i++)
		m->loop_of[i] = -1;
	for (at = 0; at < m->n; at += length_of(m->ins[at])) {
		int to = (int)(m->ins[at] >> 8);

		if (!is_jump(m->ins[at] & 255) || to > at)
			continue;
		for (i = 0; i < n && all[i].from != to; i++)
			;
		if (i == n)
			all[n++] = (struct loop){ to, at, 0, { 0 } };
		all[i].to = at;
	}
	m->loops = all;
	m->nloops = n;
	for (i = 0; i < n; i++) {
		struct loop *l = &all[i];
		const uint8_t *t = m->kinds + (size_t)m->block[l->from] *
		    (size_t)m->width;
		bool good = m->deep[m->block[l->from]] >= 0;

		for (j = 0; j < n; j++)
			if (j != i && all[j].from <= l->to && all[j].to >=
			    l->from && !(all[j].from <= l->from && all[j].to >=
			    l->to))
				good = false;
		memset(count, 0, sizeof(*count) * (size_t)m->nl);
		for (at = l->from; good && at <= l->to; at += length_of(m->
		    ins[at])) {
			int op = m->ins[at] & 255, a = (int)(m->ins[at] >> 8);

			if (calls(m, at))
				good = false;
			if (op == OP_GETL || op == OP_GETLC || op == OP_SETL ||
			    op == OP_SETLC || op == OP_INCL || op == OP_DECL)
				count[a]++;
		}
		if (!good)
			continue;
		for (at = l->from; at <= l->to; at++)
			m->loop_of[at] = i;
		while (l->npins < COUNT(l->pin)) {
			int best = -1;

			for (j = 0; j < m->nl; j++)
				if (count[j] > 0 && t[j] == NUM && (best < 0 ||
				    count[j] > count[best]))
					best = j;
			if (best < 0)
				break;
			count[best] = 0;
			l->pin[l->npins++] = best;
		}
	}
}

/* ---- Getting at operands. They're counted from the top. ---- */

#define V(i) (&m->st[m->d - 1 - (i)])

static int
pin_of(const struct mk *m, int l)
{
	const struct loop *p = m->loop >= 0 ? &m->loops[m->loop] : NULL;
	int i;

	for (i = 0; p != NULL && i < p->npins; i++)
		if (p->pin[i] == l)
			return 15 - i;
	return -1;
}

static void
numbers_only(struct mk *m, int i, struct mem at)
{
	if (T(i) == NUM)
		return;
	rm(m, CMP, LIMIT, at);
	exit_if(m, IF_BE);
}

static void
load_k(struct mk *m, int x, jsv k)
{
	int i;

	if (k == 0) {
		rr(m, XORPS, x, x);
		return;
	}
	for (i = 1; i < m->npool; i++)
		if (memcmp(&m->f->pool[i], &k, 8) == 0)
			break;
	if (i == m->npool)
		memcpy(&m->f->pool[m->npool++], &k, 8);
	put_ptr(m, AX, &m->f->pool[i]);
	rm(m, LOADSD, x, M(AX, 0));
}

/* A double, not to be changed */
static int
x_of(struct mk *m, int i)
{
	struct val *v = V(i);
	int x, l;

	switch (v->in) {
	case IN_X:
		if (T(i) != NUM) {
			rr(m, X2G, v->r, AX);
			rr(m, CMP, AX, LIMIT);
			exit_if(m, IF_AE);
		}
		m->xhold |= 1u << v->r;
		return v->r;
	case IN_INT:
		m->ghold |= 1u << v->r;
		x = new_x(m);
		to_double(m, x, v->r, v->plus);
		in_x(m, v, x);
		return x;
	case IN_G:
		m->ghold |= 1u << v->r;
		x = new_x(m);
		if (T(i) != NUM) {
			rr(m, CMP, v->r, LIMIT);
			exit_if(m, IF_AE);
		}
		rr(m, G2X, x, v->r);
		in_x(m, v, x);
		return x;
	case IN_K:
		x = new_x(m);
		load_k(m, x, v->k);
		return x;
	case IN_MEM:
		x = new_x(m);
		numbers_only(m, i, HOME(m->d - 1 - i));
		rm(m, LOADSD, x, HOME(m->d - 1 - i));
		in_x(m, v, x);
		return x;
	case IN_L:
		l = v->l;
		if ((x = m->lx[l]) >= 0)
			m->xhold |= 1u << x;
		else if ((x = pin_of(m, l)) < 0)
			x = new_x(m);
		if (m->sure != l)
			numbers_only(m, i, VAR(l));
		m->sure = l;
		if (m->lx[l] < 0) {
			rm(m, LOADSD, x, VAR(l));
			m->lx[l] = (int8_t)x;
			m->xl[x] = l;
			m->moves++;
		}
		return m->lx[l];
	default:
		m->wrong = true;
		return 2;
	}
}

/* May what's in r be changed, once this operand is gone? */
static bool
own_x(const struct mk *m, int i, int r)
{
	const struct val *v = V(i);

	return m->xn[r] - (v->in == IN_X && v->r == r) == 0 && m->xl[r] < 0;
}

static bool
own_g(const struct mk *m, int i, int r)
{
	const struct val *v = V(i);

	return m->gn[r] - (USES(*v) && v->r == r) == 0 && m->gl[r] < 0;
}

/* The same in a register that can be changed */
static int
x_new(struct mk *m, int i, int x)
{
	int to;

	if (own_x(m, i, x))
		return x;
	to = new_x(m);
	rr(m, MOVEX, to, x);
	return to;
}

/* As it is, in a register, not to be changed */
static int
g_of(struct mk *m, int i)
{
	struct val *v = V(i);
	int g, l;

	switch (v->in) {
	case IN_G:
		m->ghold |= 1u << v->r;
		return v->r;
	case IN_X:
		g = new_g(m);
		rr(m, X2G, v->r, g);
		in_g(m, v, g);
		return g;
	case IN_INT:
		m->ghold |= 1u << v->r;
		g = new_g(m);
		to_double(m, X0, v->r, v->plus);
		rr(m, X2G, X0, g);
		in_g(m, v, g);
		return g;
	case IN_K:
		g = new_g(m);
		put_k(m, g, v->k);
		return g;
	case IN_MEM:
		g = new_g(m);
		rm(m, LOAD, g, HOME(m->d - 1 - i));
		in_g(m, v, g);
		return g;
	case IN_L:
		l = v->l;
		if (m->lg[l] < 0) {
			g = new_g(m);
			rm(m, LOAD, g, VAR(l));
			m->lg[l] = (int8_t)g;
			m->gl[g] = l;
		}
		m->ghold |= 1u << m->lg[l];
		return m->lg[l];
	default:
		m->wrong = true;
		return SI;
	}
}

static int32_t
bits_of(double d)
{
	if (!(d >= -9e18 && d <= 9e18))
		return isfinite(d) ? (int32_t)(uint32_t)(int64_t)fmod(d,
		    4294967296.0) : 0;
	return (int32_t)(uint32_t)(uint64_t)(int64_t)d;
}

/* A number's 32 bits */
static int
int_of(struct mk *m, int i)
{
	struct val *v = V(i);
	int x, g;

	if (v->in == IN_INT) {
		m->ghold |= 1u << v->r;
		return v->r;
	}
	if (v->in == IN_K) {
		g = new_g(m);
		put(m, g, (uint32_t)bits_of(js_double(v->k)));
		return g;
	}
	if (v->in == IN_L && m->li[v->l] >= 0) {
		m->ghold |= 1u << m->li[v->l];
		return m->li[v->l];
	}
	x = x_of(m, i);
	g = new_g(m);
	/* What's too large comes out as the smallest one. */
	rr(m, D2INT | W, g, x);
	ri(m, W, I_CMP, g, 1);
	exit_if(m, IF_O);
	rr(m, LOAD32, g, g);
	return g;
}

static int
int_new(struct mk *m, int i, int g)
{
	int to;

	if (own_g(m, i, g))
		return g;
	to = new_g(m);
	rr(m, LOAD32, to, g);
	return to;
}

/* A number that's a place in an array. What can't be one is too large. */
static int
index_of(struct mk *m, int i)
{
	struct val *v = V(i);
	int x, g, l = v->in == IN_L ? v->l : -1;

	if (v->in == IN_INT) {
		m->ghold |= 1u << v->r;
		return v->r;
	}
	if (v->in == IN_K) {
		double d = js_double(v->k);

		g = new_g(m);
		put(m, g, d >= 0 && d < 2147483647 && d == (int)d ? (uint32_t)
		    d : UINT32_MAX);
		return g;
	}
	if (l >= 0 && m->li[l] >= 0 && m->exact[m->li[l]]) {
		m->ghold |= 1u << m->li[l];
		return m->li[l];
	}
	x = x_of(m, i);
	g = new_g(m);
	rr(m, D2INT, g, x);
	to_double(m, X0, g, false);
	rr(m, COMPARE, X0, x);
	exit_if(m, IF_NE);
	exit_if(m, IF_P);
	if (l >= 0) {
		if (m->li[l] >= 0)
			forget_g(m, m->li[l]);
		m->li[l] = (int8_t)g;
		m->gl[g] = l;
		m->exact[g] = true;
	}
	return g;
}

/* An object of one of these kinds; g: where it is */
static void
want_thing(struct mk *m, int i, int g, struct late *l)
{
	if ((T(i) & ~THING) == 0)
		return;
	rr(m, LOAD, AX, g);
	shift(m, W, I_SHR, AX, 48);
	ri(m, 0, I_CMP, AX, JT_OBJ);
	if (l != NULL)
		late_if(m, l, IF_NE);
	else
		exit_if(m, IF_NE);
}

static void
want_class(struct mk *m, int i, int g, int class)
{
	want_thing(m, i, g, NULL);
	if (class == OBJ_ARRAY && T(i) == ARR)
		return;
	cmp8(m, O_(g, struct js_obj, c.more), class);
	exit_if(m, IF_NE);
}

static void
want_text(struct mk *m, int i, int g)
{
	if (T(i) == STR)
		return;
	rr(m, LOAD, AX, g);
	shift(m, W, I_SHR, AX, 48);
	ri(m, 0, I_CMP, AX, JT_STR);
	exit_if(m, IF_NE);
}

/* The address of what's in a string or a box */
static void
address(struct mk *m, int to, int from)
{
	if (to != from)
		rr(m, LOAD, to, from);
	shift(m, W, I_SHL, to, 16);
	shift(m, W, I_SHR, to, 16);
}

/* ---- One instruction after the other ---- */

/* C does it, and nothing stays in registers. */
static void
call_helper(struct mk *m, helper fn)
{
	settle(m);
	rr(m, LOAD, DI, JS);
	rr(m, LOAD, SI, FRAME);
	rm(m, LEA, DX, HOME(m->d));
	put_ptr(m, CX, m->ins + m->now);
	call_c(m, (const void *)(uintptr_t)fn);
	forget(m);
}

/* The variable gets a new value: those on the stack are what it was. */
static void
keep_old(struct mk *m, int l, int but)
{
	int i, g;

	for (i = 0; i < m->d; i++) {
		struct val *v = &m->st[i];

		if (v->in != IN_L || v->l != l || i == but)
			continue;
		if (m->lx[l] >= 0 && !(m->xpin >> m->lx[l] & 1)) {
			in_x(m, v, m->lx[l]);
			continue;
		}
		if (m->lg[l] >= 0) {
			in_g(m, v, m->lg[l]);
			continue;
		}
		g = new_g(m);
		if (m->lx[l] >= 0)
			rr(m, X2G, m->lx[l], g);
		else
			rm(m, LOAD, g, VAR(l));
		in_g(m, v, g);
	}
}

static void
forget_var(struct mk *m, int l)
{
	if (m->lx[l] >= 0)
		forget_x(m, m->lx[l]);
	if (m->lg[l] >= 0)
		forget_g(m, m->lg[l]);
	if (m->li[l] >= 0)
		forget_g(m, m->li[l]);
	m->moves++;
}

static void
set_var(struct mk *m, int l)
{
	struct val *v = V(0);
	int pin = pin_of(m, l), x, i = m->d - 1;

	if (v->in == IN_L && v->l == l) {
		pop(m, 1);
		return;
	}
	keep_old(m, l, i);
	if (v->in == IN_K && pin < 0) {
		keep(m, v, i, VAR(l));
		forget_var(m, l);
		pop(m, 1);
		return;
	}
	if (v->in == IN_INT) {
		int g = v->r;
		bool plus = v->plus;

		x = pin >= 0 ? pin : new_x(m);
		forget_var(m, l);
		to_double(m, x, g, plus);
		pop(m, 1);
		if (m->gn[g] == 0 && m->gl[g] < 0) {
			m->li[l] = (int8_t)g;
			m->gl[g] = l;
			m->exact[g] = !plus;
		}
	} else if (pin >= 0) {
		forget_var(m, l);
		if (v->in == IN_X)
			rr(m, MOVEX, pin, v->r);
		else if (v->in == IN_G)
			rr(m, G2X, pin, v->r);
		else if (v->in == IN_K)
			load_k(m, pin, v->k);
		else if (v->in == IN_L && m->lx[v->l] >= 0)
			rr(m, MOVEX, pin, m->lx[v->l]);
		else
			rm(m, LOADSD, pin, v->in == IN_L ? VAR(v->l) :
			    HOME(i));
		x = pin;
		pop(m, 1);
	} else {
		int g = v->in == IN_G ? v->r : -1;

		x = v->in == IN_X ? v->r : -1;
		keep(m, v, i, VAR(l));
		forget_var(m, l);
		pop(m, 1);
		if (g >= 0 && m->gl[g] < 0) {
			m->lg[l] = (int8_t)g;
			m->gl[g] = l;
		}
		if (x >= 0 && m->xl[x] < 0 && !(m->xpin >> x & 1)) {
			m->lx[l] = (int8_t)x;
			m->xl[x] = l;
		}
		return;
	}
	rm(m, STORESD, x, VAR(l));
	m->lx[l] = (int8_t)x;
	m->xl[x] = l;
}

static void
get_var(struct mk *m, int l)
{
	struct val *v = push(m);

	v->in = IN_L;
	v->l = l;
}

static void
no_hole(struct mk *m, int l)
{
	if (!(m->t[l] & HOLE))
		return;
	rm(m, LEA, AX, M(LIMIT, JS_HOLE & 0xff));
	rm(m, CMP, AX, VAR(l));
	exit_if(m, IF_E);
}

/* A condition's opposite */
static int
opposite(int cond)
{
	return cond ^ 1;	/* also IF_SAME and IF_DIFFER */
}

static int
next_op(const struct mk *m)
{
	int at = m->now + 1;

	return at < m->n && m->block[at] < 0 ? (int)(m->ins[at] & 255) : -1;
}

/* What was compared, as what comes next wants it */
static void
push_flags(struct mk *m, int cond)
{
	struct val *v;
	int g, next = next_op(m);

	if (next == OP_JT || next == OP_JF || next == OP_NOT) {
		v = push(m);
		v->in = IN_FLAGS;
		v->k = (jsv)cond;
		return;
	}
	g = new_g(m);
	if (cond >= IF_SAME) {
		rr(m, 0x0f90 | (cond == IF_SAME ? IF_E : IF_NE) | B8, 0, AX);
		rr(m, 0x0f90 | (cond == IF_SAME ? IF_NP : IF_P) | B8, 0, CX);
		rr(m, cond == IF_SAME ? AND32 : OR32, AX, CX);
	} else
		rr(m, 0x0f90 | cond | B8, 0, AX);
	rr(m, ZERO8, AX, AX);
	rm(m, LEA, g, MX(LIMIT, AX, 0, JS_FALSE & 0xff));
	push_g(m, g);
}

static void
go_if(struct mk *m, int cond, int to)
{
	uint8_t *over;

	if (cond == IF_SAME) {
		settle(m);
		if (m->loop_of[to] == m->loop)
			ready(m);
		over = jump_if(m, IF_P);
		go(m, IF_E, to);
		land(m, over);
	} else if (cond == IF_DIFFER) {
		go(m, IF_NE, to);
		go(m, IF_P, to);
	} else
		go(m, cond, to);
}

/* Compare two numbers. Gives the condition for what op wants to know. */
static int
compare(struct mk *m, int op)
{
	int x, y;

	if (V(0)->in == IN_INT || V(1)->in == IN_INT) {
		int i, fits = 0;
		int32_t k[2];

		for (i = 0; i < 2; i++) {
			struct val *v = V(i);

			if (v->in == IN_INT && !v->plus)
				fits++;
			else if (v->in == IN_K && js_double(v->k) ==
			    (double)(k[i] = bits_of(js_double(v->k))))
				fits++;
		}
		if (fits == 2) {
			if (V(0)->in == IN_K)
				ri(m, 0, I_CMP, int_of(m, 1), k[0]);
			else {
				x = int_of(m, 1);
				y = int_of(m, 0);
				rr(m, CMP32, x, y);
			}
			switch (op) {
			case OP_LT: case OP_JLT: return IF_L;
			case OP_JNLT: return IF_GE;
			case OP_GT: case OP_JGT: return IF_G;
			case OP_JNGT: return IF_LE;
			case OP_LE: return IF_LE;
			case OP_GE: return IF_GE;
			case OP_NE: case OP_DIFFER: case OP_JDIFFER:
				return IF_NE;
			default: return IF_E;
			}
		}
	}
	x = x_of(m, 1);
	y = x_of(m, 0);
	/* "Above" is never true with NaN. */
	switch (op) {
	case OP_LT: case OP_JLT: rr(m, COMPARE, y, x); return IF_A;
	case OP_JNLT: rr(m, COMPARE, y, x); return IF_BE;
	case OP_GT: case OP_JGT: rr(m, COMPARE, x, y); return IF_A;
	case OP_JNGT: rr(m, COMPARE, x, y); return IF_BE;
	case OP_LE: rr(m, COMPARE, y, x); return IF_AE;
	case OP_GE: rr(m, COMPARE, x, y); return IF_AE;
	case OP_NE: case OP_DIFFER: case OP_JDIFFER:
		rr(m, COMPARE, x, y);
		return IF_DIFFER;
	default: rr(m, COMPARE, x, y); return IF_SAME;
	}
}

/* Are two things the same that aren't both numbers? */
static int
alike(struct mk *m, int op)
{
	bool yes = op == OP_SAME || op == OP_JSAME || op == OP_EQ;
	int a, b, i;
	struct late *l;
	const uint8_t many = NUM | STR | ELSE;

	if (op == OP_EQ || op == OP_NE) {
		/* Is it null or undefined? */
		for (i = 0; i < 2; i++)
			if (V(i)->in == IN_K && js_is_none(V(i)->k)) {
				a = g_of(m, 1 - i);
				rr(m, LOAD, AX, a);
				rr(m, SUB, AX, LIMIT);
				ri(m, W, I_CMP, AX, 1);
				return yes ? IF_BE : IF_A;
			}
		if (T(0) != T(1) || T(0) & NUM) {
			call_helper(m, js_do_binary);
			rm(m, LEA, CX, M(LIMIT, JS_TRUE & 0xff));
			rr(m, CMP, AX, CX);
			return IF_E;
		}
	}
	for (i = 0; i < 2; i++)
		if (V(i)->in == IN_K && is_word(V(i)->k)) {
			a = g_of(m, 1 - i);
			put_k(m, AX, V(i)->k);
			rr(m, CMP, a, AX);
			return yes ? IF_E : IF_NE;
		}
	a = g_of(m, 1);
	b = g_of(m, 0);
	if (!(T(0) & T(1) & many)) {
		rr(m, CMP, a, b);
		return yes ? IF_E : IF_NE;
	}
	l = slow(m, js_do_same, R_AX, 0);
	rr(m, CMP, a, b);
	late_if(m, l, IF_NE);
	if (T(0) & T(1) & NUM) {
		/* NaN isn't even the same as itself. */
		rr(m, CMP, a, LIMIT);
		late_if(m, l, IF_B);
	}
	put(m, AX, 1);
	late_back(m, l);
	rr(m, TEST32, AX, AX);
	return yes ? IF_NE : IF_E;
}

/* Is it true, or as good as? */
static int
truth(struct mk *m)
{
	struct val *v = V(0);
	int g;
	uint8_t *word, *done;
	struct late *l;

	if (v->in == IN_FLAGS)
		return (int)v->k;
	if (v->in == IN_INT) {
		rr(m, TEST32, v->r, v->r);
		return IF_NE;
	}
	if (T(0) == NUM) {
		int x = x_of(m, 0);
		int y = new_x(m);

		/* Not 0, and not NaN: its size is above 0. */
		put(m, AX, INT64_MAX);
		rr(m, G2X, y, AX);
		rr(m, ANDPS, y, x);
		rr(m, XORPS, X0, X0);
		rr(m, COMPARE, y, X0);
		return IF_A;
	}
	g = g_of(m, 0);
	if (T(0) == BOOL) {
		rm(m, LEA, AX, M(LIMIT, JS_TRUE & 0xff));
		rr(m, CMP, g, AX);
		return IF_E;
	}
	if (!(T(0) & (NUM | STR | ELSE | THING))) {
		rm(m, LEA, AX, M(LIMIT, JS_TRUE & 0xff));
		rr(m, CMP, g, AX);
		return IF_E;
	}
	/* 1 in AX if it is */
	l = slow(m, js_do_truth, R_AX, 0);
	rr(m, LOAD, CX, g);
	rr(m, SUB, CX, LIMIT);
	ri(m, W, I_CMP, CX, 4);
	word = jump_if(m, IF_BE);
	shift(m, W, I_SHR, CX, 48);
	put(m, AX, 1);
	ri(m, 0, I_CMP, CX, JT_OBJ - JT_WORD);
	done = jump_if(m, IF_E);
	late_if(m, l, IF_NE);
	land(m, word);
	rr(m, XOR32, AX, AX);
	ri(m, 0, I_CMP, CX, JS_TRUE & 0xff);
	rr(m, 0x0f90 | IF_E | B8, 0, AX);
	land(m, done);
	late_back(m, l);
	rr(m, TEST32, AX, AX);
	return IF_NE;
}

static void
math(struct mk *m, int op)
{
	int x, y, to;
	struct late *l;

	if (op == OP_POW) {
		/* Looks at both first, so that it's sure what comes out */
		x_of(m, 0);
		m->sure = -1;
		x_of(m, 1);
		call_helper(m, js_do_binary);
		pop(m, 2);
		to = new_g(m);
		rr(m, LOAD, to, AX);
		push_g(m, to);
		return;
	}
	if (op == OP_MOD) {
		int a, b;

		x = x_of(m, 1);
		y = x_of(m, 0);
		a = new_g(m);
		b = new_g(m);
		to = new_x(m);
		l = slow(m, js_do_binary, R_X, to);
		rr(m, D2INT, a, x);
		to_double(m, X0, a, false);
		rr(m, COMPARE, X0, x);
		late_if(m, l, IF_NE);
		late_if(m, l, IF_P);
		rr(m, D2INT, b, y);
		to_double(m, X0, b, false);
		rr(m, COMPARE, X0, y);
		late_if(m, l, IF_NE);
		late_if(m, l, IF_P);
		/* Both above 0, or the first one 0 (which can be -0, but then
		 * its bits aren't all 0) */
		ri(m, 0, I_CMP, b, 0);
		late_if(m, l, IF_LE);
		rr(m, X2G, x, AX);
		rr(m, TEST, AX, AX);
		late_if(m, l, 8);		/* a sign */
		rr(m, LOAD32, AX, a);
		rr(m, XOR32, DX, DX);
		rr(m, 0xf7, 6, b);
		to_double(m, to, DX, false);
		late_back(m, l);
		pop(m, 2);
		push_x(m, to);
		return;
	}
	y = x_of(m, 0);
	x = x_of(m, 1);
	if ((op == OP_ADD || op == OP_MUL) && !own_x(m, 1, x) && own_x(m, 0,
	    y)) {
		to = y;
		y = x;
	} else
		to = x_new(m, 1, x);
	rr(m, op == OP_ADD ? ADDSD : op == OP_SUB ? SUBSD : op == OP_MUL ?
	    MULSD : DIVSD, to, y);
	pop(m, 2);
	push_x(m, to);
}

static void
bits(struct mk *m, int op)
{
	struct val *v = V(0);
	int a, b = -1, to;
	int32_t k = 0;

	if (v->in == IN_K)
		k = bits_of(js_double(v->k));
	else
		b = int_of(m, 0);
	a = int_of(m, 1);
	if (b >= 0 && op >= OP_SHL) {
		to = int_new(m, 1, a);
		rr(m, LOAD32, CX, b);
		rr(m, 0xd3, op == OP_SHL ? I_SHL : op == OP_SHR ? I_SAR :
		    I_SHR, to);
	} else {
		to = int_new(m, 1, a);
		if (op >= OP_SHL) {
			if ((k & 31) != 0)
				shift(m, 0, op == OP_SHL ? I_SHL : op ==
				    OP_SHR ? I_SAR : I_SHR, to, k & 31);
		} else if (b < 0) {
			if (op == OP_AND || k != 0)
				ri(m, 0, op == OP_AND ? I_AND : op == OP_OR ?
				    I_OR : I_XOR, to, k);
		} else
			rr(m, op == OP_AND ? AND32 : op == OP_OR ? OR32 :
			    XOR32, to, b);
	}
	pop(m, 2);
	push_int(m, to, op == OP_USHR);
}

/* What C comes to, in place of n things */
static void
answer(struct mk *m, int n)
{
	int g;

	pop(m, n);
	g = new_g(m);
	rr(m, LOAD, g, AX);
	push_g(m, g);
}

/* Is the shape the one in the cache? */
static void
want_shape(struct mk *m, int g, struct late *l, size_t which)
{
	rm(m, LOAD, AX, O_(g, struct js_obj, shape));
	rm(m, CMP, AX, M(CACHE, which));
	late_if(m, l, IF_NE);
}

#define CACHED(x) ((size_t)c * sizeof(struct js_cache) + \
	offsetof(struct js_cache, x))

static void
get(struct mk *m, bool method)
{
	uint32_t w = m->ins[m->now], c = m->ins[m->now + 1];
	const struct js_cache *now = &m->k->cache[c];
	bool text = seen(m, m->now) == NOTE_TEXT && T(0) & STR;
	int g, r, x;
	struct late *l;
	js *J = m->J;

	(void)J;
	if (!method && is_length(m, w) && (text || (seen(m, m->now) == 0 &&
	    T(0) & ARR))) {
		g = g_of(m, 0);
		x = new_x(m);
		if (text) {
			want_text(m, 0, g);
			address(m, AX, g);
			rm(m, LOAD32, AX, M(AX, offsetof(struct cell, len)));
		} else {
			want_class(m, 0, g, OBJ_ARRAY);
			rm(m, LOAD32, AX, O_(g, struct js_arr, length));
		}
		to_double(m, x, AX, true);
		pop(m, 1);
		push_x(m, x);
		return;
	}
	g = g_of(m, 0);
	r = new_g(m);
	if (method && text) {
		want_text(m, 0, g);
		l = slow(m, js_do_get, R_G, r);
		rm(m, LOAD, CX, M(JS, offsetof(struct js, protos) + P_STRING *
		    sizeof(struct js_obj *)));
		rm(m, LOAD, AX, M(CX, offsetof(struct js_obj, shape)));
		rm(m, CMP, AX, M(CACHE, now->from == NULL ? CACHED(own) :
		    CACHED(from)));
		late_if(m, l, IF_NE);
	} else {
		if (sure_thing(m, m->now, 0)) {
			want_thing(m, 0, g, NULL);
			l = slow(m, js_do_get, R_G, r);
		} else {
			l = slow(m, js_do_get, R_G, r);
			want_thing(m, 0, g, l);
		}
		want_shape(m, g, l, now->from != NULL ? CACHED(from) :
		    CACHED(own));
	}
	if (now->from != NULL) {
		rm(m, LOAD32, AX, J_(age));
		rm(m, CMP32, AX, M(CACHE, CACHED(age)));
		late_if(m, l, IF_NE);
		rm(m, LOAD, DX, M(CACHE, CACHED(holder)));
		rm(m, LOAD, DX, M(DX, offsetof(struct js_obj, slot)));
	} else if (method && text)
		rm(m, LOAD, DX, M(CX, offsetof(struct js_obj, slot)));
	else
		rm(m, LOAD, DX, O_(g, struct js_obj, slot));
	rm(m, LOAD32, CX, M(CACHE, CACHED(slot)));
	rm(m, LOAD, r, MX(DX, CX, 3, 0));
	late_back(m, l);
	if (method) {
		struct val v = *V(0);

		if (v.in == IN_MEM || v.in == IN_FLAGS)
			m->wrong = true;
		m->d--;
		push_g(m, r);
		v.home = false;
		*push(m) = v;
	} else {
		pop(m, 1);
		push_g(m, r);
	}
}

static void
set(struct mk *m)
{
	uint32_t c = m->ins[m->now + 1];
	const struct js_cache *now = &m->k->cache[c];
	int g = g_of(m, 1);
	uint8_t *over;
	struct late *l;

	if (sure_thing(m, m->now, 1)) {
		want_thing(m, 1, g, NULL);
		l = slow(m, js_do_set, R_NONE, 0);
	} else {
		l = slow(m, js_do_set, R_NONE, 0);
		want_thing(m, 1, g, l);
	}
	if (now->from == NULL) {
		want_shape(m, g, l, CACHED(own));
		rm(m, LOAD32, CX, M(CACHE, CACHED(slot)));
		rm(m, LOAD, DX, O_(g, struct js_obj, slot));
		keep(m, V(0), m->d - 1, MX(DX, CX, 3, 0));
	} else {
		/* It gets one more. */
		want_shape(m, g, l, CACHED(from));
		rm(m, LOAD32, DX, J_(age));
		rm(m, CMP32, DX, M(CACHE, CACHED(age)));
		late_if(m, l, IF_NE);
		test8(m, O_(g, struct js_obj, c.flags), OBJ_FIXED |
		    OBJ_IS_PROTO);
		late_if(m, l, IF_NE);
		rm(m, LOAD32, CX, M(AX, offsetof(struct js_shape, n)));
		rm(m, LOAD32, DX, O_(g, struct js_obj, c.len));
		rr(m, TEST32, DX, DX);
		over = jump_if(m, IF_NE);
		cmp8(m, O_(g, struct js_obj, c.more), OBJ_PLAIN);
		late_if(m, l, IF_NE);
		put(m, DX, 4);
		land(m, over);
		rr(m, CMP32, CX, DX);
		late_if(m, l, IF_AE);
		rm(m, LOAD, DX, O_(g, struct js_obj, slot));
		keep(m, V(0), m->d - 1, MX(DX, CX, 3, 0));
		rm(m, LOAD, AX, M(CACHE, CACHED(next)));
		rm(m, STORE, AX, O_(g, struct js_obj, shape));
	}
	late_back(m, l);
	pop(m, 2);
}

/* {a: 1}: it gets one that it surely doesn't have yet, mostly. */
static void
def(struct mk *m)
{
	uint32_t c = m->ins[m->now + 1];
	int g = g_of(m, 1);
	struct late *l;

	l = slow(m, js_do_def, R_NONE, 0);
	want_shape(m, g, l, CACHED(shape));
	rm(m, LOAD32, CX, M(AX, offsetof(struct js_shape, n)));
	rm(m, LOAD32, DX, O_(g, struct js_obj, c.len));
	put(m, AX, 4);
	rr(m, TEST32, DX, DX);
	rr(m, MOVE_IF_0, DX, AX);
	rr(m, CMP32, CX, DX);
	late_if(m, l, IF_AE);
	rm(m, LOAD, DX, O_(g, struct js_obj, slot));
	keep(m, V(0), m->d - 1, MX(DX, CX, 3, 0));
	rm(m, LOAD, AX, M(CACHE, CACHED(next)));
	rm(m, STORE, AX, O_(g, struct js_obj, shape));
	late_back(m, l);
	pop(m, 1);
}

static void
global(struct mk *m, bool write_it)
{
	uint32_t c = m->ins[m->now + 1];
	int r = -1;
	struct late *l;

	if (!write_it)
		r = new_g(m);
	l = slow(m, write_it ? js_do_setg : js_do_getg, write_it ? R_NONE :
	    R_G, r);
	rm(m, LOAD, CX, M(CACHE, CACHED(holder)));
	rr(m, TEST, CX, CX);
	late_if(m, l, IF_E);
	rm(m, LOAD, AX, M(CX, offsetof(struct js_obj, shape)));
	rm(m, CMP, AX, M(CACHE, CACHED(shape)));
	late_if(m, l, IF_NE);
	rm(m, LOAD32, AX, J_(age));
	rm(m, CMP32, AX, M(CACHE, CACHED(age)));
	late_if(m, l, IF_NE);
	rm(m, LOAD32, DX, M(CACHE, CACHED(slot)));
	rm(m, LOAD, CX, M(CX, offsetof(struct js_obj, slot)));
	rm(m, LEA, AX, M(LIMIT, JS_HOLE & 0xff));
	if (write_it) {
		rm(m, CMP, AX, MX(CX, DX, 3, 0));
		late_if(m, l, IF_E);
		keep(m, V(0), m->d - 1, MX(CX, DX, 3, 0));
		late_back(m, l);
		pop(m, 1);
	} else {
		rm(m, LOAD, r, MX(CX, DX, 3, 0));
		rr(m, CMP, r, AX);
		late_if(m, l, IF_E);
		late_back(m, l);
		push_g(m, r);
	}
}

/* Where a typed array's item is, into CX (and DX times its size) */
static void
typed_item(struct mk *m, int i, int type)
{
	static const uint8_t bits[] = { 0, 0, 0, 1, 1, 2, 2, 2, 3 };
	int g = g_of(m, i + 1), at = index_of(m, i);

	want_class(m, i + 1, g, OBJ_TYPED);
	rm(m, 0x81, I_CMP, O_(g, struct js_typed, type));
	four(m, type);
	exit_if(m, IF_NE);
	rm(m, LOAD, CX, O_(g, struct js_typed, n));
	rr(m, CMP, at, CX);
	exit_if(m, IF_AE);
	/* The buffer may have become shorter. */
	if (bits[type] > 0)
		shift(m, W, I_SHL, CX, bits[type]);
	rm(m, ADD, CX, O_(g, struct js_typed, at));
	rm(m, LOAD, DX, O_(g, struct js_typed, buf));
	rm(m, CMP, CX, M(DX, offsetof(struct js_bytes, n)));
	exit_if(m, IF_A);
	rm(m, LOAD, CX, O_(g, struct js_typed, at));
	rm(m, ADD, CX, M(DX, offsetof(struct js_bytes, p)));
	rr(m, LOAD32, DX, at);
}

/* There are many NaN, and only one that's ours. */
static void
one_nan(struct mk *m, int x)
{
	struct late *l;

	rr(m, COMPARE, x, x);
	l = late_new(m, L_NAN);
	l->res = x;
	late_if(m, l, IF_P);
	l->back = m->p;
}

static void
get_index(struct mk *m)
{
	int note = seen(m, m->now), type = typed_kind(note), g, i, r, x;

	if (note == 1 || !(T(0) & NUM) || !(T(1) & (type >= 0 ? OBJ : ARR))) {
		call_helper(m, js_do_getx);
		answer(m, 2);
		return;
	}
	if (type < 0) {
		g = g_of(m, 1);
		i = index_of(m, 0);
		r = new_g(m);
		want_class(m, 1, g, OBJ_ARRAY);
		rm(m, CMP32, i, O_(g, struct js_arr, n));
		exit_if(m, IF_AE);
		rm(m, LOAD, CX, O_(g, struct js_arr, v));
		rm(m, LOAD, r, MX(CX, i, 3, 0));
		rm(m, LEA, AX, M(LIMIT, JS_HOLE & 0xff));
		rr(m, CMP, r, AX);
		exit_if(m, IF_E);
		pop(m, 2);
		push_g(m, r);
		return;
	}
	if (type < TY_F32)
		r = new_g(m), x = -1;
	else
		x = new_x(m), r = -1;
	typed_item(m, 0, type);
	switch (type) {
	case TY_I8: rm(m, SIGN8, r, MX(CX, DX, 0, 0)); break;
	case TY_U8: case TY_U8C: rm(m, ZERO8, r, MX(CX, DX, 0, 0)); break;
	case TY_I16: rm(m, SIGN16, r, MX(CX, DX, 1, 0)); break;
	case TY_U16: rm(m, ZERO16, r, MX(CX, DX, 1, 0)); break;
	case TY_I32: case TY_U32: rm(m, LOAD32, r, MX(CX, DX, 2, 0)); break;
	case TY_F32:
		rm(m, LOADSS, x, MX(CX, DX, 2, 0));
		rr(m, F2D, x, x);
		break;
	default: rm(m, LOADSD, x, MX(CX, DX, 3, 0)); break;
	}
	if (x >= 0) {
		one_nan(m, x);
		pop(m, 2);
		push_x(m, x);
	} else {
		pop(m, 2);
		push_int(m, r, type == TY_U32);
	}
}

static void
set_index(struct mk *m)
{
	int note = seen(m, m->now), type = typed_kind(note), g, i, v = -1,
	    x = -1;

	if (note == 1 || !(T(1) & NUM) || !(T(2) & (type >= 0 ? OBJ : ARR)) ||
	    (type >= 0 && !(T(0) & NUM))) {
		call_helper(m, js_do_setx);
		pop(m, 3);
		return;
	}
	if (type < 0) {
		g = g_of(m, 2);
		i = index_of(m, 1);
		want_class(m, 2, g, OBJ_ARRAY);
		rm(m, CMP32, i, O_(g, struct js_arr, n));
		exit_if(m, IF_AE);
		rm(m, LOAD, CX, O_(g, struct js_arr, v));
		rm(m, LEA, AX, M(LIMIT, JS_HOLE & 0xff));
		rm(m, CMP, AX, MX(CX, i, 3, 0));
		exit_if(m, IF_E);
		keep(m, V(0), m->d - 1, MX(CX, i, 3, 0));
		pop(m, 3);
		return;
	}
	if (type >= TY_F32) {
		i = x_of(m, 0);
		x = new_x(m);
	} else
		v = int_of(m, 0);
	typed_item(m, 1, type);
	if (x >= 0) {
		rr(m, MOVEX, x, i);
		one_nan(m, x);
	}
	switch (type) {
	case TY_I8: case TY_U8: rm(m, STORE8, v, MX(CX, DX, 0, 0)); break;
	case TY_I16: case TY_U16: rm(m, STORE16, v, MX(CX, DX, 1, 0)); break;
	case TY_I32: case TY_U32: rm(m, STORE32, v, MX(CX, DX, 2, 0)); break;
	case TY_F32:
		rr(m, D2F, X0, x);
		rm(m, STORESS, X0, MX(CX, DX, 2, 0));
		break;
	default: rm(m, STORESD, x, MX(CX, DX, 3, 0)); break;
	}
	pop(m, 3);
}

/* Math.sqrt() and such: it's looked whether it's the usual one, and then it's
 * done here. */
static void
quick_call(struct mk *m, int n, int q)
{
	int f = g_of(m, n + 1), x, y, to, a;
	struct late *l;
	uint8_t *over, *over2;

	want_class(m, n + 1, f, OBJ_FN);
	cmp8(m, O_(f, struct js_fn, quick), q);
	exit_if(m, IF_NE);
	switch (q) {
	case Q_FLOOR: case Q_CEIL: case Q_TRUNC:
		x = x_of(m, 0);
		to = new_x(m);
		rr(m, ROUNDSD, to, x);
		byte(m, q == Q_FLOOR ? 9 : q == Q_CEIL ? 10 : 11);
		break;
	case Q_ROUND:
		/* The next one up from half way. The sign stays: -0.2 is
		 * -0. */
		x = x_of(m, 0);
		to = new_x(m);
		rr(m, ROUNDSD, to, x);
		byte(m, 9);
		rr(m, MOVEX, X0, x);
		rr(m, SUBSD, X0, to);
		load_k(m, X1, js_num(0.5));
		rr(m, COMPARE, X1, X0);
		over = jump_if(m, IF_A);
		load_k(m, X1, js_num(1));
		rr(m, ADDSD, to, X1);
		land(m, over);
		put(m, AX, (uint64_t)1 << 63);
		rr(m, G2X, X0, AX);
		rr(m, ANDPS, X0, x);
		rr(m, ORPS, to, X0);
		break;
	case Q_SQRT:
		x = x_of(m, 0);
		to = new_x(m);
		rr(m, SQRTSD, to, x);
		break;
	case Q_ABS:
		x = x_of(m, 0);
		to = new_x(m);
		put(m, AX, INT64_MAX);
		rr(m, G2X, to, AX);
		rr(m, ANDPS, to, x);
		break;
	case Q_FROUND:
		x = x_of(m, 0);
		to = new_x(m);
		rr(m, D2F, to, x);
		rr(m, F2D, to, to);
		break;
	case Q_MIN: case Q_MAX:
		y = x_of(m, 0);
		x = x_of(m, 1);
		to = new_x(m);
		l = slow(m, js_do_call, R_X, to);
		rr(m, COMPARE, x, y);
		late_if(m, l, IF_P);
		rr(m, MOVEX, to, x);
		over = jump_if(m, IF_NE);
		/* The same, or 0 and -0 */
		rr(m, q == Q_MIN ? ORPS : ANDPS, to, y);
		over2 = jump(m);
		land(m, over);
		rr(m, q == Q_MIN ? MINSD : MAXSD, to, y);
		land(m, over2);
		late_back(m, l);
		break;
	case Q_IMUL:
		y = int_of(m, 0);
		x = int_of(m, 1);
		to = int_new(m, 1, x);
		rr(m, IMUL32, to, y);
		pop(m, n + 2);
		push_int(m, to, false);
		return;
	default:	/* Q_CODE_AT */
		a = index_of(m, 0);
		y = g_of(m, 1);
		to = new_x(m);
		want_text(m, 1, y);
		l = slow(m, js_do_call, R_X, to);
		address(m, CX, y);
		rm(m, CMP32, a, M(CX, offsetof(struct cell, len)));
		late_if(m, l, IF_AE);
		test8(m, M(CX, offsetof(struct cell, flags)), STR_ROPE);
		late_if(m, l, IF_NE);
		rm(m, LOAD, DX, M(CX, offsetof(struct js_str, p8)));
		cmp8(m, M(CX, offsetof(struct cell, more)), 0);
		over = jump_if(m, IF_NE);
		rm(m, ZERO8, AX, MX(DX, a, 0, 0));
		over2 = jump(m);
		land(m, over);
		rm(m, ZERO16, AX, MX(DX, a, 1, 0));
		land(m, over2);
		to_double(m, to, AX, false);
		late_back(m, l);
		break;
	}
	pop(m, n + 2);
	push_x(m, to);
}

static void
call(struct mk *m, int n)
{
	int q = quick(m, m->now, n);

	if (q != 0) {
		quick_call(m, n, q);
		return;
	}
	settle(m);
	put_ptr(m, AX, m->ins + m->now);
	rm(m, STORE, AX, F(pc));
	rm(m, LEA, SI, HOME(m->d - n));
	rm(m, LEA, AX, HOME(m->d - n - 2));
	rm(m, STORE, AX, F(sp));
	put(m, DX, (uint32_t)n);
	byte(m, 0xe8);
	four(m, 0);
	aim(m, m->p - 4, here + call_at);
	forget(m);
	answer(m, n + 2);
}

static void
leave(struct mk *m)
{
	uint8_t *usual, *is;

	/* What new gives is what was made, unless it's another object. */
	cmp8(m, F(makes), 0);
	usual = jump_if(m, IF_E);
	rr(m, LOAD, CX, AX);
	shift(m, W, I_SHR, CX, 48);
	ri(m, 0, I_CMP, CX, JT_OBJ);
	is = jump_if(m, IF_E);
	rm(m, LOAD, AX, F(self));
	land(m, is);
	land(m, usual);
	rm(m, LOAD, CX, F(was));
	rm(m, STORE, CX, J_(sp));
	rm(m, LOAD, CX, F(outer));
	rm(m, STORE, CX, J_(frame));
	mi(m, 0, I_SUB, J_(depth), 1);
	byte(m, 0xc3);
}

/* With one number. INC, DEC, NEG */
static void
one(struct mk *m, int op)
{
	int x, to;

	x = x_of(m, 0);
	if (op == OP_NEG) {
		to = new_x(m);
		put(m, AX, (uint64_t)1 << 63);
		rr(m, G2X, to, AX);
		rr(m, XORPS, to, x);
	} else {
		to = x_new(m, 0, x);
		load_k(m, X0, js_num(op == OP_INC ? 1 : -1));
		rr(m, ADDSD, to, X0);
	}
	pop(m, 1);
	push_x(m, to);
}

/* Those that change where things are on the stack */
static void
turn(struct mk *m, int n)
{
	struct val v;
	int i;

	for (i = 0; i <= n; i++)
		if (V(i)->in == IN_MEM)
			g_of(m, i);
	v = *V(0);
	for (i = 0; i < n; i++)
		*V(i) = *V(i + 1);
	*V(n) = v;
	for (i = 0; i <= n; i++) {
		if (V(i)->in == IN_FLAGS || V(i)->in == IN_MEM)
			m->wrong = true;
		V(i)->home = false;
	}
}

static void
copy(struct mk *m, int i)
{
	struct val v;

	if (V(i)->in == IN_MEM)
		g_of(m, i);
	v = *V(i);
	if (v.in == IN_X)
		m->xn[v.r]++;
	else if (USES(v))
		m->gn[v.r]++;
	v.home = false;
	*push(m) = v;
}

/* Is it nothing? And jump, or not. */
static void
none_jump(struct mk *m, int op, int to)
{
	int g = g_of(m, 0);

	if (op == OP_JNU) {
		rr(m, CMP, g, LIMIT);
		go(m, IF_NE, to);
	} else {
		rr(m, LOAD, AX, g);
		rr(m, SUB, AX, LIMIT);
		ri(m, W, I_CMP, AX, 1);
		go(m, IF_A, to);
	}
	if (op != OP_JNN)
		pop(m, 1);
}

static void
make(struct mk *m, int at)
{
	uint32_t w = m->ins[at];
	enum js_op op = w & 255;
	int a = (int)(w >> 8), g, i, n, cond;
	struct late *l;
	const jsv *k = m->k->consts;

	switch (op) {
	case OP_CONST: push_k(m, k[a]); break;
	case OP_INT: push_k(m, js_num((int32_t)w >> 8)); break;
	case OP_UNDEF: push_k(m, JS_UNDEF); break;
	case OP_NULL: push_k(m, JS_NULL); break;
	case OP_TRUE: push_k(m, JS_TRUE); break;
	case OP_FALSE: push_k(m, JS_FALSE); break;
	case OP_HOLE: push_k(m, JS_HOLE); break;
	case OP_POP: pop(m, 1); break;
	case OP_DUP: copy(m, 0); break;
	case OP_DUP2: copy(m, 1); copy(m, 1); break;
	case OP_SWAP: turn(m, 1); break;
	case OP_ROT3: turn(m, 2); break;
	case OP_ROT4: turn(m, 3); break;
	case OP_DEPTH: pop(m, m->d - a); break;
	case OP_GETLC: no_hole(m, a); get_var(m, a); break;
	case OP_GETL: get_var(m, a); break;
	case OP_SETLC: no_hole(m, a); set_var(m, a); break;
	case OP_SETL: set_var(m, a); break;
	case OP_HOLEL: case OP_UNDEFL:
		push_k(m, op == OP_HOLEL ? JS_HOLE : JS_UNDEF);
		set_var(m, a);
		break;
	case OP_GETB: case OP_GETBC: case OP_GETU: case OP_GETUC:
		if (seen(m, at) == 1)
			goto step;
		g = new_g(m);
		if (op == OP_GETB || op == OP_GETBC) {
			rm(m, LOAD, CX, VAR(a));
			address(m, CX, CX);
		} else {
			rm(m, LOAD, CX, F(fn));
			rm(m, LOAD, CX, M(CX, offsetof(struct js_fn, up)));
			rm(m, LOAD, CX, M(CX, a * 8));
		}
		rm(m, LOAD, g, M(CX, offsetof(struct js_box, v)));
		if (op == OP_GETBC || op == OP_GETUC) {
			rm(m, LEA, AX, M(LIMIT, JS_HOLE & 0xff));
			rr(m, CMP, g, AX);
			exit_if(m, IF_E);
		}
		push_g(m, g);
		break;
	case OP_SETB: case OP_SETBC: case OP_SETU: case OP_SETUC:
		if (seen(m, at) == 1)
			goto step;
		if (op == OP_SETB || op == OP_SETBC) {
			rm(m, LOAD, CX, VAR(a));
			address(m, CX, CX);
		} else {
			rm(m, LOAD, CX, F(fn));
			rm(m, LOAD, CX, M(CX, offsetof(struct js_fn, up)));
			rm(m, LOAD, CX, M(CX, a * 8));
		}
		if (op == OP_SETBC || op == OP_SETUC) {
			rm(m, LEA, AX, M(LIMIT, JS_HOLE & 0xff));
			rm(m, CMP, AX, M(CX, offsetof(struct js_box, v)));
			exit_if(m, IF_E);
		}
		keep(m, V(0), m->d - 1, M(CX, offsetof(struct js_box, v)));
		pop(m, 1);
		break;
	case OP_GETG: case OP_GETGT: global(m, false); break;
	case OP_SETG: case OP_SETGS: global(m, true); break;
	case OP_GET: get(m, false); break;
	case OP_GETM: get(m, true); break;
	case OP_SET: set(m); break;
	case OP_DEF: def(m); break;
	case OP_GETX: get_index(m); break;
	case OP_SETX: set_index(m); break;
	case OP_OBJECT:
		call_helper(m, js_do_object);
		answer(m, 0);
		break;
	case OP_CALL: call(m, a); break;
	case OP_NEW: call_helper(m, js_do_new); answer(m, a + 1); break;
	case OP_CALLA: call_helper(m, js_do_calla); answer(m, 3); break;
	case OP_JMP: go(m, -1, a); break;
	case OP_JT: case OP_JF:
		cond = truth(m);
		pop(m, 1);
		go_if(m, op == OP_JT ? cond : opposite(cond), a);
		break;
	case OP_JTK: case OP_JFK:
		cond = truth(m);
		go_if(m, op == OP_JTK ? cond : opposite(cond), a);
		pop(m, 1);
		break;
	case OP_JNN: case OP_JNNK: case OP_JNU: none_jump(m, op, a); break;
	case OP_LOOP:
		rm(m, LOAD32, AX, J_(ticks));
		ri(m, 0, I_ADD, AX, 1);
		rm(m, STORE32, AX, J_(ticks));
		l = slow(m, js_do_tick, R_NONE, 0);
		rr(m, 0xf7, 0, AX);
		four(m, 1023);
		late_if(m, l, IF_E);
		late_back(m, l);
		break;
	case OP_JLT: case OP_JNLT: case OP_JGT: case OP_JNGT:
		if (two_numbers(m, at))
			cond = compare(m, op);
		else {
			call_helper(m, js_do_binary);
			rm(m, LEA, CX, M(LIMIT, JS_TRUE & 0xff));
			rr(m, CMP, AX, CX);
			cond = op == OP_JLT || op == OP_JGT ? IF_E : IF_NE;
		}
		pop(m, 2);
		go_if(m, cond, a);
		break;
	case OP_JSAME: case OP_JDIFFER:
		cond = two_numbers(m, at) ? compare(m, op) : alike(m, op);
		pop(m, 2);
		go_if(m, cond, a);
		break;
	case OP_LT: case OP_GT: case OP_LE: case OP_GE:
		if (!two_numbers(m, at)) {
			call_helper(m, js_do_binary);
			answer(m, 2);
			break;
		}
		/* FALLTHROUGH */
	case OP_EQ: case OP_NE: case OP_SAME: case OP_DIFFER:
		cond = two_numbers(m, at) ? compare(m, op) : alike(m, op);
		pop(m, 2);
		push_flags(m, cond);
		break;
	case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD:
	case OP_POW:
		if (two_numbers(m, at)) {
			math(m, op);
			break;
		}
		call_helper(m, js_do_binary);
		answer(m, 2);
		break;
	case OP_AND: case OP_OR: case OP_XOR: case OP_SHL: case OP_SHR: case
	    OP_USHR:
		if (two_numbers(m, at)) {
			bits(m, op);
			break;
		}
		call_helper(m, js_do_binary);
		answer(m, 2);
		break;
	case OP_NOT:
		cond = opposite(truth(m));
		pop(m, 1);
		push_flags(m, cond);
		break;
	case OP_NEG: case OP_INC: case OP_DEC:
		if (!one_number(m, at))
			goto step;
		one(m, op);
		break;
	case OP_NUMERIC: case OP_PLUS:
		if (!one_number(m, at))
			goto step;
		if (T(0) != NUM)
			x_of(m, 0);
		break;
	case OP_TILDE:
		if (!one_number(m, at))
			goto step;
		g = int_of(m, 0);
		n = int_new(m, 0, g);
		rr(m, 0xf7, 2, n);
		pop(m, 1);
		push_int(m, n, false);
		break;
	case OP_INCL: case OP_DECL:
		if (seen(m, at) == 1 || !(m->t[a] & NUM))
			goto step;
		if (m->t[a] != NUM) {
			rm(m, CMP, LIMIT, VAR(a));
			exit_if(m, IF_BE);
		}
		keep_old(m, a, -1);
		i = pin_of(m, a);
		n = m->lx[a] >= 0 ? m->lx[a] : -1;
		if (n < 0 || m->xn[n] > 0) {
			n = i >= 0 ? i : new_x(m);
			if (m->lx[a] >= 0)
				rr(m, MOVEX, n, m->lx[a]);
			else
				rm(m, LOADSD, n, VAR(a));
		}
		load_k(m, X0, js_num(op == OP_INCL ? 1 : -1));
		rr(m, ADDSD, n, X0);
		rm(m, STORESD, n, VAR(a));
		forget_var(m, a);
		m->lx[a] = (int8_t)n;
		m->xl[n] = a;
		break;
	case OP_THIS:
		g = new_g(m);
		if (m->k->strict) {
			rm(m, LOAD, g, F(self));
			push_g(m, g);
			break;
		}
		l = slow(m, js_do_this, R_G, g);
		rm(m, LOAD, g, F(self));
		rr(m, LOAD, AX, g);
		shift(m, W, I_SHR, AX, 48);
		ri(m, 0, I_CMP, AX, JT_OBJ);
		late_if(m, l, IF_NE);
		late_back(m, l);
		push_g(m, g);
		break;
	case OP_CALLEE:
		g = new_g(m);
		rm(m, LOAD, g, F(fn));
		rr(m, SUB, g, BP);
		push_g(m, g);
		break;
	case OP_TYPEOF: call_helper(m, js_do_typeof); answer(m, 1); break;
	case OP_RETD:
		call_helper(m, js_do_retd);
		leave(m);
		break;
	case OP_RET:
		if (V(0)->in != IN_G)
			i = -1;
		else
			i = V(0)->r;
		if (i >= 0)
			rr(m, LOAD, AX, i);
		else if (V(0)->in == IN_X)
			rr(m, X2G, V(0)->r, AX);
		else {
			g = g_of(m, 0);
			rr(m, LOAD, AX, g);
		}
		leave(m);
		break;
	case OP_NEXT: case OP_FORNEXT:
		call_helper(m, op == OP_NEXT ? js_do_next : js_do_fornext);
		g = new_g(m);
		rr(m, LOAD, g, AX);
		ri(m, W, I_CMP, AX, -1);
		go(m, IF_E, (int)(m->ins[at + 1] >> 8));
		push_g(m, g);
		break;
	default:
	step:
		call_helper(m, js_do_step);
		n = js_effect(op, a, m->d);
		if (n < 0)
			pop(m, -n);
		while (n-- > 0)
			push(m)->home = true;
		for (i = 0; i < m->d; i++)
			m->st[i].home = true;
		break;
	}
}

/* A new block begins: what's where is as all agreed on. */
static void
begin(struct mk *m, int at, bool from_above)
{
	int b = m->block[at], loop = m->loop_of[at], i;

	if (from_above) {
		settle(m);
		if (loop == m->loop)
			ready(m);
	} else {
		m->d = 0;
		memset(m->xn, 0, sizeof(m->xn));
		memset(m->gn, 0, sizeof(m->gn));
	}
	forget(m);
	if (from_above && loop != m->loop) {
		m->loop = loop;
		ready(m);
		forget(m);
	}
	m->loop = loop;
	m->xpin = 0;
	for (i = 0; loop >= 0 && i < m->loops[loop].npins; i++) {
		int l = m->loops[loop].pin[i];

		m->xpin |= 1u << (15 - i);
		m->lx[l] = (int8_t)(15 - i);
		m->xl[15 - i] = l;
	}
	arrive(m, b);
	while (m->d < m->depth)
		push(m)->home = true;
	if (m->d != m->depth)
		m->wrong = true;
	m->where[at] = (uint32_t)(m->p - m->start);
}

static void
make_all(struct mk *m)
{
	int at, i;
	bool on = false;
	struct late *l;

	m->making = true;
	m->loop = -1;
	for (at = 0; at < m->n && !m->full && !m->wrong;) {
		if (m->block[at] >= 0 && m->deep[m->block[at]] >= 0) {
			begin(m, at, on);
			on = true;
		}
		if (!on) {
			at += length_of(m->ins[at]);
			continue;
		}
		if (m->loop_of[at] != m->loop) {
			m->loop = m->loop_of[at];
			m->xpin = 0;
			if (m->loop >= 0)
				m->wrong = true;	/* it has a beginning */
		}
		m->now = at;
		m->sure = -1;
		m->xhold = m->ghold = 0;
		make(m, at);
		on = flow(m, at);
		if (on && m->d != m->depth)
			m->wrong = true;
		at += length_of(m->ins[at]);
		if (on && at < m->n && m->block[at] >= 0)
			reach(m, at);
	}
	for (l = m->lates; l != NULL && !m->full && !m->wrong; l = l->next)
		late_make(m, l);
	for (i = 0; i < m->nfixes; i++)
		aim(m, m->fixes[i].from, m->start + m->where[m->fixes[i].to]);
}

/* From here to there */
static const void *
run_at(const uint8_t *p)
{
	return there + (p - here);
}

static void
entries(struct mk *m)
{
	struct js_fast *f = m->f;
	int at, i, n = 0;

	for (at = 0; at < m->n; at += length_of(m->ins[at]))
		n += (m->ins[at] & 255) == OP_LOOP && m->deep[m->block[at]] >=
		    0;
	f->loops = xcalloc((size_t)n + 1, sizeof(*f->loops));
	for (at = 0; at < m->n; at += length_of(m->ins[at])) {
		struct loop_in *in = &f->loops[f->nloops];
		int b = m->block[at], loop = m->loop_of[at];

		if ((m->ins[at] & 255) != OP_LOOP || m->deep[b] < 0)
			continue;
		in->at = at;
		in->depth = m->deep[b];
		in->kinds = xmalloc((size_t)m->width);
		memcpy(in->kinds, m->kinds + (size_t)b * (size_t)m->width,
		    (size_t)m->width);
		in->go = run_at(m->p);
		for (i = 0; loop >= 0 && i < m->loops[loop].npins; i++)
			rm(m, LOADSD, 15 - i, VAR(m->loops[loop].pin[i]));
		aim(m, jump(m), m->start + m->where[at]);
		f->nloops++;
	}
}

static void
fast_free(struct js_fast *f)
{
	int i;

	while (f != NULL) {
		struct js_fast *before = f->before;

		if ((*f->prev = f->next) != NULL)
			f->next->prev = f->prev;
		for (i = 0; i < f->nloops; i++)
			free(f->loops[i].kinds);
		free(f->loops);
		free(f->pool);
		free(f);
		f = before;
	}
}

static struct mk *
mk_new(js *J, struct js_code *k)
{
	struct mk *m = xcalloc(1, sizeof(*m));
	int i;

	m->J = J;
	m->k = k;
	m->ins = k->ins;
	m->n = k->nins;
	m->nl = k->nlocals;
	m->width = k->nlocals + k->nstack + 4;
	m->last = &m->lates;
	m->seed = -1;
	m->t = ARENA(m, uint8_t, m->width + 8);
	m->from = ARENA(m, int, m->width + 8);
	m->st = ARENA(m, struct val, m->width + 8);
	m->lx = ARENA(m, int8_t, m->nl);
	m->lg = ARENA(m, int8_t, m->nl);
	m->li = ARENA(m, int8_t, m->nl);
	memset(m->t, 0, (size_t)m->width + 8);
	memset(m->st, 0, sizeof(*m->st) * ((size_t)m->width + 8));
	memset(m->lx, -1, (size_t)m->nl);
	memset(m->lg, -1, (size_t)m->nl);
	memset(m->li, -1, (size_t)m->nl);
	for (i = 0; i < 16; i++)
		m->xl[i] = m->gl[i] = -1;
	return m;
}

static void
mk_free(struct mk *m)
{
	arena_free(&m->arena);
	free(m->fixes);
	free(m);
}

/* f: also so that this frame can go on in it, at one of its loops */
static void
make_fast(js *J, struct js_code *k, struct js_frame *f, const jsv *sp)
{
	struct mk *m;
	int i, consts = 0;

	k->heat = 0;
	if (here == NULL || full || k->generator || k->async || k->nins >
	    LONGEST || k->nlocals + k->nstack > WIDEST || k->hopeless)
		return;
	m = mk_new(J, k);
	if (f != NULL) {
		m->seed = (int)(f->pc - k->ins);
		m->seed_depth = (int)(sp - f->reg) - m->nl;
		m->seeds = ARENA(m, uint8_t, m->width);
		memset(m->seeds, 0, (size_t)m->width);
		for (i = 0; i < m->nl + m->seed_depth; i++)
			m->seeds[i] = kind_of(f->reg[i]);
	}
	blocks(m);
	if (m->wrong) {
		k->hopeless = true;
		mk_free(m);
		return;
	}
	loops(m);
	for (i = 0; i < m->n; i++)
		consts += (m->ins[i] & 255) == OP_INT || (m->ins[i] & 255) ==
		    OP_CONST;
	m->f = xcalloc(1, sizeof(*m->f));
	m->f->pool = xcalloc((size_t)consts + 8, sizeof(double));
	m->npool = 1;
	m->where = ARENA(m, uint32_t, m->n + 1);
	m->start = m->p = here + used;
	m->end = here + ROOM - 64;
	make_all(m);
	if (!m->full && !m->wrong)
		entries(m);
	m->f->prev = &everything;
	if ((m->f->next = everything) != NULL)
		everything->prev = &m->f->next;
	everything = m->f;
	if (m->full || m->wrong) {
		fast_free(m->f);
		full |= m->full;
		k->hopeless = m->wrong;
		mk_free(m);
		return;
	}
	m->f->k = k;
	m->f->start = run_at(m->start + m->where[0]);
	m->f->before = k->fast_all;
	k->fast = k->fast_all = m->f;
	k->start = m->f->start;
	/* Those that are more than their arguments go the long way. */
	k->call = k->is_class || k->args_slot >= 0 || k->rest_slot >= 0 ? NULL :
	    k->start;
	used = ((size_t)(m->p - here) + 15) & ~(size_t)15;
	mk_free(m);
}

/* Something wasn't as usual: next time, that's known. */
void
js_fast_lost(struct js_code *k, const uint32_t *pc)
{
	uint8_t *s = &k->seen[pc - k->ins];

	*s = (*s & 128) || (*s & 127) != 0 ? 1 : 128;
	k->fast = NULL;
	k->start = k->call = NULL;
	k->heat = js_fast_when > 30 ? js_fast_when - 30 : 0;
	if (++k->tries > MOST_TRIES)
		k->dull = true;
}

/* It's called often. */
bool
js_fast_call(js *J, struct js_code *k)
{
	if (k->start == NULL)
		make_fast(J, k, NULL, NULL);
	return k->start != NULL;
}

/* A loop goes round often: where can it go on? Or NULL */
const void *
js_fast_loop(js *J, struct js_frame *f, const jsv *sp)
{
	struct js_code *k = f->code;
	int at = (int)(f->pc - k->ins), i, n;
	const struct loop_in *in;
	bool again = false;

	if (f->gen != NULL)
		return NULL;
	for (;;) {
		if (k->fast == NULL) {
			make_fast(J, k, f, sp);
			if (k->fast == NULL)
				return NULL;
		}
		for (i = 0; i < k->fast->nloops; i++)
			if (k->fast->loops[i].at == at)
				break;
		if (i < k->fast->nloops) {
			in = &k->fast->loops[i];
			n = k->nlocals + in->depth;
			if (sp - f->reg != n) {
				k->heat = 0;
				return NULL;
			}
			for (i = 0; i < n; i++)
				if (kind_of(f->reg[i]) & ~in->kinds[i])
					break;
			if (i == n)
				return in->go;
		}
		if (again || k->tries > MOST_TRIES) {
			k->heat = 0;
			return NULL;
		}
		/* Not with what's there now */
		js_fast_lost(k, f->pc);
		k->seen[at] = 1;
		again = true;
	}
}

jsv
js_fast_run(js *J, struct js_frame *f, const void *start)
{
	union {
		const void *p;
		jsv (*f)(js *J, struct js_frame *f, const void *start);
	} go = { there + start_at };

	return go.f(J, f, start);
}

void
js_fast_drop(struct js_code *k)
{
	fast_free(k->fast_all);
}

/* Nothing runs right now: if there's no room any more, begin again. */
void
js_fast_rest(void)
{
	struct js_fast *f;

	if (!full)
		return;
	while ((f = everything) != NULL) {
		struct js_code *k = f->k;

		fast_free(k->fast_all);
		k->fast = k->fast_all = NULL;
		k->start = k->call = NULL;
	}
	used = common;
	full = false;
}

/* What all of them share */
static void
make_common(void)
{
	struct mk all, *m = &all;
	uint8_t *no[8], *round, *enough;
	int n = 0, i;
	static const uint8_t keep[] = { BX, BP, 12, 13, 14, 15 };

	memset(m, 0, sizeof(*m));
	m->p = here;
	m->end = here + 4096;
	/* From C: js, frame, where to */
	start_at = 0;
	for (i = 0; i < COUNT(keep); i++) {
		if (keep[i] & 8)
			byte(m, 0x41);
		byte(m, 0x50 | (keep[i] & 7));
	}
	rr(m, LOAD, JS, DI);
	rr(m, LOAD, FRAME, SI);
	rm(m, LOAD, BX, F(reg));
	rm(m, LOAD, AX, F(code));
	rm(m, LOAD, CACHE, M(AX, offsetof(struct js_code, cache)));
	put(m, LIMIT, JS_UNDEF);
	put(m, BP, -((uint64_t)JT_OBJ << 48));
	rr(m, 0xff, 2, DX);
	for (i = COUNT(keep); i-- > 0;) {
		if (keep[i] & 8)
			byte(m, 0x41);
		byte(m, 0x58 | (keep[i] & 7));
	}
	byte(m, 0xc3);

	/* To the interpreter: DX the stack's top, CX the instruction */
	leave_at = (size_t)(m->p - here);
	rr(m, LOAD, DI, JS);
	rr(m, LOAD, SI, FRAME);
	call_c(m, (const void *)(uintptr_t)js_do_leave);
	byte(m, 0xc3);

	/* Call a function: SI its arguments, DX how many. In front of them are
	 * the function and this. */
	call_at = (size_t)(m->p - here);
	rm(m, LOAD, DI, M(SI, -16));
	rr(m, LOAD, AX, DI);
	shift(m, W, I_SHR, AX, 48);
	ri(m, 0, I_CMP, AX, JT_OBJ);
	no[n++] = jump_if(m, IF_NE);
	rr(m, ADD, DI, BP);
	cmp8(m, M(DI, offsetof(struct js_fn, c.more)), OBJ_FN);
	no[n++] = jump_if(m, IF_NE);
	rm(m, LOAD, AX, M(DI, offsetof(struct js_fn, code)));
	rr(m, TEST, AX, AX);
	no[n++] = jump_if(m, IF_E);
	rm(m, LOAD, 10, M(AX, offsetof(struct js_code, call)));
	rr(m, TEST, 10, 10);
	no[n++] = jump_if(m, IF_E);
	mi(m, 0, I_CMP, J_(depth), JS_DEEPEST);
	no[n++] = jump_if(m, IF_GE);
	rm(m, LOAD32, CX, M(AX, offsetof(struct js_code, nlocals)));
	rm(m, LOAD32, 8, M(AX, offsetof(struct js_code, nstack)));
	rr(m, ADD, 8, CX);
	rm(m, LEA, 8, MX(SI, 8, 3, 0));
	rm(m, CMP, 8, J_(stack_most));
	no[n++] = jump_if(m, IF_A);
	rm(m, LOAD32, 9, J_(ticks));
	ri(m, 0, I_ADD, 9, 1);
	rr(m, 0xf7, 0, 9);
	four(m, 1023);
	no[n++] = jump_if(m, IF_E);
	rm(m, STORE32, 9, J_(ticks));
	/* Those that weren't given are undefined, like other variables. */
	rm(m, LOAD32, 9, M(AX, offsetof(struct js_code, nparams)));
	rr(m, CMP32, DX, 9);
	rr(m, 0x0f4f, DX, 9);			/* not more than that */
	round = m->p;
	rr(m, CMP32, DX, CX);
	enough = jump_if(m, IF_GE);
	rm(m, STORE, LIMIT, MX(SI, DX, 3, 0));
	ri(m, 0, I_ADD, DX, 1);
	aim(m, jump(m), round);
	land(m, enough);
	byte(m, 0x41);
	byte(m, 0x56);				/* push CACHE */
	byte(m, 0x53);				/* push BX */
#define N(x) M(9, offsetof(struct js_frame, x))
	rm(m, LEA, 9, M(FRAME, sizeof(struct js_frame)));
	rm(m, STORE, FRAME, N(outer));
	rm(m, STORE, DI, N(fn));
	rm(m, STORE, AX, N(code));
	rm(m, LOAD, CX, M(AX, offsetof(struct js_code, ins)));
	rm(m, STORE, CX, N(pc));
	rm(m, STORE, SI, N(reg));
	rm(m, STORE, 8, N(sp));
	rm(m, STORE, 8, N(top));
	rm(m, LOAD, CX, J_(sp));
	rm(m, STORE, CX, N(was));
	rr(m, CMP, 8, CX);
	rr(m, 0x0f42 | W, 8, CX);		/* the larger one */
	rm(m, STORE, 8, J_(sp));
	rm(m, LOAD, CX, M(SI, -8));
	rm(m, STORE, CX, N(self));
	rm(m, STORE, LIMIT, N(target));
	rr(m, XOR32, CX, CX);
	rm(m, STORE, CX, N(gen));
	rm(m, STORE8, CX, N(entry));
	rm(m, STORE8, CX, N(makes));
#undef N
	rm(m, STORE, 9, J_(frame));
	mi(m, 0, I_ADD, J_(depth), 1);
	rr(m, LOAD, FRAME, 9);
	rr(m, LOAD, BX, SI);
	rm(m, LOAD, CACHE, M(AX, offsetof(struct js_code, cache)));
	rr(m, 0xff, 2, 10);
	byte(m, 0x5b);
	byte(m, 0x41);
	byte(m, 0x5e);
	ri(m, W, I_SUB, FRAME, sizeof(struct js_frame));
	byte(m, 0xc3);
	while (n > 0)
		land(m, no[--n]);
	ri(m, W, I_SUB, SP, 8);
	rr(m, LOAD, DI, JS);
	call_c(m, (const void *)(uintptr_t)js_do_any_call);
	ri(m, W, I_ADD, SP, 8);
	byte(m, 0xc3);
	common = used = ((size_t)(m->p - here) + 15) & ~(size_t)15;
}

/* Get memory for it. This has to be before the process is locked, since after
 * that there's no way to memory that can be run. It has to be asked for in
 * each process, since it isn't copied when one splits. */
void
js_fast_room(uint32_t when)
{
	int fd;
	void *a, *b;
	unsigned ax, bx, cx, dx;

	js_fast_when = UINT32_MAX;
#ifdef __FreeBSD__
	fd = shm_open(SHM_ANON, O_RDWR, 0600);
#else
	fd = memfd_create("scripts", MFD_CLOEXEC);
#endif
	if (fd < 0)
		return;
	a = b = MAP_FAILED;
	if (ftruncate(fd, ROOM) == 0) {
		a = mmap(NULL, ROOM, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
		    0);
		b = mmap(NULL, ROOM, PROT_READ | PROT_EXEC, MAP_SHARED, fd,
		    0);
	}
	close(fd);
	if (a == MAP_FAILED || b == MAP_FAILED) {
		if (a != MAP_FAILED)
			munmap(a, ROOM);
		if (b != MAP_FAILED)
			munmap(b, ROOM);
		return;
	}
	here = a;
	there = b;
	rounds = __get_cpuid(1, &ax, &bx, &cx, &dx) && (cx & 1u << 19) != 0;
	make_common();
	js_fast_when = when;
}

#else

/* No other processors yet: there's only the interpreter. */
void js_fast_room(uint32_t when) { (void)when; }
void js_fast_rest(void) { }
void js_fast_drop(struct js_code *k) { (void)k; }

void
js_fast_lost(struct js_code *k, const uint32_t *pc)
{
	(void)k, (void)pc;
}

bool
js_fast_call(js *J, struct js_code *k)
{
	(void)J;
	k->heat = 0;
	return false;
}

const void *
js_fast_loop(js *J, struct js_frame *f, const jsv *sp)
{
	(void)J, (void)sp;
	f->code->heat = 0;
	return NULL;
}

jsv
js_fast_run(js *J, struct js_frame *f, const void *start)
{
	(void)J, (void)f, (void)start;
	return JS_UNDEF;
}

#endif
