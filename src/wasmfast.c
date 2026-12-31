/* SPDX-License-Identifier: 0BSD */
/* Functions of WebAssembly, turned into what the processor itself understands.
 *
 * It begins with what wasm.c made: instructions with slots. Slots that are used
 * a lot, in the innermost loops most of all, are in registers instead, and
 * several share one if they're never needed at the same time. Each still has
 * its place in memory, and that's where its value goes before something else
 * is called. So this and the interpreter (wasmrun.c) can call each other, and
 * what's rare is left to the interpreter, one instruction at a time.
 *
 * AX, CX, DX, X0, X1	for a moment
 * SI, DI, 8 to 11, 15	values, and X2 to X15 for those with a point
 * BX			the slots
 * BP			counts down as loops go round, for js_tick()
 * 12, 13		the memory: where, and how large
 * 14			js */
#include "wasm.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#ifndef WASM_WHEN
#define WASM_WHEN 3			/* calls before it's done */
#endif

#if defined(__x86_64__) && (defined(__linux__) || defined(__FreeBSD__))
#include <cpuid.h>

struct make;
#define OUT struct make

enum {
	LONGEST = 200000,		/* words */
	PICKED = 64,			/* slots that can get registers */
	NO_REG = -1, X = 16,		/* X + 3: X3 */
};

struct mem;

/* What an instruction does with slots. Kinds: I a number without a point, X
 * with one, 0 whatever. */
struct what {
	uint32_t at;			/* in ins */
	uint8_t len, nuse;
	bool ends;			/* it never goes on to the next */
	bool step;			/* left to the interpreter */
	bool calls, jumps;
	int def, use[3];		/* -1: none */
	uint8_t def_kind, use_kind[3];
	int from, nfrom;		/* these have to be in memory; results
					 * are there too, nto of them */
	int nto;
};

struct late {
	struct late *next;
	enum { L_TRAP, L_STEP, L_TICK, L_OTHER, L_DEEP } what;
	uint8_t *from, *back;
	int i;
	uint64_t save, get;
	const char *why;
};

struct fix { uint8_t *from, *base; uint32_t to; };

struct make {
	uint8_t *p, *end, *start;
	bool full;
	struct wmodule *m;
	struct wcode *c;
	const struct wsig *type;
	uint32_t func;

	struct what *w;
	int n;
	uint8_t *aimed;			/* by word: others jump here */
	uint32_t *where;		/* by word: where that is now */

	int8_t *bit;			/* by slot: which of the picked, or -1 */
	int slot[PICKED], npicked;
	uint8_t kind[PICKED];
	int8_t reg[PICKED];
	uint64_t *live;			/* before each instruction */
	uint64_t fixed;			/* never change */
	uint64_t clean;			/* are the same in memory */

	struct fix *fixes;
	int nfixes, fixes_room;
	struct late *lates;
	struct { const char *why; uint8_t *at; } traps[12];
	int now;
};

#include "x86.h"

enum { X0, X1 };
enum { WHERE = 12, SIZE, JS };
static const uint8_t ints[] = { SI, DI, 8, 9, 10, 11, 15 };
enum { NX = 14 };

#define SLOT(s) M(BX, (s) * 8)
#define J_(x) M(JS, offsetof(struct js, x))

static uint8_t *room, *room_end;
static ptrdiff_t shift_by;		/* from where it's written to where it
					 * runs */
static uint8_t *begin, *used;
static size_t enter_at, other_at;
static int users;
static bool rounds, counts;

/* ---- What the instructions do ---- */

#define KIND_U32 'I'
#define KIND_U64 'I'
#define KIND_F32 'X'
#define KIND_F64 'X'
#define KIND_B32 'X'
#define KIND_B64 'X'

static void
use(struct what *w, uint32_t slot, uint8_t kind)
{
	w->use[w->nuse] = (int)slot;
	w->use_kind[w->nuse++] = kind;
}

static void
def(struct what *w, uint32_t slot, uint8_t kind)
{
	w->def = (int)slot;
	w->def_kind = kind;
}

static bool
ref_global(const struct make *m, uint32_t i)
{
	uint8_t t = m->m->globals[i].type;

	return t == T_FUNC || t == T_EXTERN;
}

static struct what
look(const struct make *m, uint32_t at)
{
	const uint32_t *pc = m->c->ins + at;
	uint32_t op = *pc & 0xffff, d = *pc >> 16;
	struct what w = { .at = at, .len = 2, .def = -1 };

	switch ((enum wop)op) {
	case W_STOP:
		w.len = 1;
		w.ends = true;
		break;
	case W_MOVE:
		def(&w, d, 0);
		use(&w, pc[1], 0);
		break;
	case W_K64:
		w.len = 3;
		/* FALLTHROUGH */
	case W_K32:
		def(&w, d, 0);
		break;
	case W_JUMP:
		w.jumps = w.ends = true;
		break;
	case W_JUMP_IF: case W_JUMP_NOT:
		w.jumps = true;
		use(&w, d, 'I');
		break;
	case W_JUMP_TABLE:
		use(&w, d, 'I');
		w.jumps = w.ends = true;
		break;
	case W_BACK:
		w.len = 1;
		w.ends = true;
		w.from = (int)d;
		w.nfrom = m->type->nr;
		break;
	case W_CALL:
		w.calls = true;
		w.from = (int)d;
		w.nfrom = m->m->funcs[pc[1]]->np;
		w.nto = m->m->funcs[pc[1]]->nr;
		break;
	case W_CALL_TABLE:
		w.len = 3;
		w.calls = true;
		use(&w, pc[2] >> 16, 'I');
		w.from = (int)d;
		w.nfrom = m->m->types[pc[1]]->np;
		w.nto = m->m->types[pc[1]]->nr;
		break;
	case W_SELECT:
		w.len = 3;
		def(&w, d, 0);
		use(&w, pc[1] & 0xffff, 0);
		use(&w, pc[1] >> 16, 0);
		use(&w, pc[2], 'I');
		break;
	case W_GLOBAL:
		def(&w, d, 0);
		w.step = ref_global(m, pc[1]);
		break;
	case W_SET_GLOBAL:
		use(&w, d, 0);
		break;
	case W_SIZE:
		w.len = 1;
		def(&w, d, 'I');
		break;
	case W_GROW:
		w.step = true;
		def(&w, d, 'I');
		use(&w, pc[1], 'I');
		break;
	case W_TABLE_GET:
		w.len = 3;
		w.step = true;
		def(&w, d, 'I');
		use(&w, pc[1], 'I');
		break;
	case W_TABLE_SET:
		w.len = 3;
		w.step = true;
		use(&w, d, 'I');
		use(&w, pc[1], 'I');
		break;
	case W_REF_FUNC:
		w.step = true;
		def(&w, d, 'I');
		break;
	case W_MEM_INIT: case W_MEM_COPY: case W_MEM_FILL: case W_TABLE_INIT:
	case W_TABLE_COPY: case W_TABLE_FILL:
		w.len = 3;
		w.step = true;
		w.from = (int)d;
		w.nfrom = 3;
		break;
	case W_TABLE_GROW:
		w.len = 3;
		w.step = true;
		w.from = (int)d;
		w.nfrom = 2;
		def(&w, d, 'I');
		break;
	case W_TABLE_SIZE: case W_DATA_DROP: case W_ELEM_DROP:
		if (op == W_TABLE_SIZE)
			def(&w, d, 'I');
		w.len = 3;
		w.step = true;
		break;
#define ONE(n, i, from, to, ...) case W_##n: \
		def(&w, d, KIND_##to); \
		use(&w, pc[1], KIND_##from); \
		break;
	W_ONE(ONE) W_CUT(ONE)
#undef ONE
#define ONE(n, ...) case W_##n:
	W_LOAD(ONE)
		w.len = 3;
		def(&w, d, op == W_LOAD32 || op == W_LOAD64 ? 0 : 'I');
		use(&w, pc[1], 'I');
		w.step = pc[2] > INT32_MAX - 16;
		break;
	W_STORE(ONE)
		w.len = 3;
		use(&w, d, op == W_STORE32 || op == W_STORE64 ? 0 : 'I');
		use(&w, pc[1], 'I');
		w.step = pc[2] > INT32_MAX - 16;
		break;
	W_FBIN(ONE) W_DBIN(ONE)
		def(&w, d, 'X');
		use(&w, pc[1] & 0xffff, 'X');
		use(&w, pc[1] >> 16, 'X');
		break;
	W_FCMP(ONE) W_DCMP(ONE)
		def(&w, d, 'I');
		use(&w, pc[1] & 0xffff, 'X');
		use(&w, pc[1] >> 16, 'X');
		break;
	W_BIN32(ONE) W_BIN64(ONE) W_DIV(ONE) W_CMP32(ONE) W_CMP64(ONE)
		def(&w, d, 'I');
		use(&w, pc[1] & 0xffff, 'I');
		use(&w, pc[1] >> 16, 'I');
		break;
#undef ONE
#define ONE(n, ...) case W_K_##n:
	W_BIN32(ONE) W_BIN64(ONE) W_DIV(ONE) W_CMP32(ONE) W_CMP64(ONE)
		w.len = 3;
		def(&w, d, 'I');
		use(&w, pc[1], 'I');
		break;
#undef ONE
#define ONE(n, ...) case W_IF_##n:
	W_CMP32(ONE) W_CMP64(ONE)
#undef ONE
#define ONE(n, ...) case W_IFK_##n:
	W_CMP32(ONE) W_CMP64(ONE)
#undef ONE
		if (op < W_FIRST_IFK)
			use(&w, pc[1], 'I');
		w.len = 3;
		w.jumps = true;
		use(&w, d, 'I');
		break;
	case W_LAST:
		break;
	}
	return w;
}

/* How many words, also where that doesn't fit into len */
static uint32_t
words(const uint32_t *pc, const struct what *w)
{
	return (*pc & 0xffff) == W_JUMP_TABLE ? pc[1] + 3 : w->len;
}

/* Where it jumps: number i of them, as a word; false if there aren't more */
static bool
aim_of(const uint32_t *ins, const struct what *w, uint32_t i, uint32_t *to)
{
	uint32_t at = w->at, op = ins[at] & 0xffff;

	if (!w->jumps)
		return false;
	if (op == W_JUMP_TABLE) {
		if (i > ins[at + 1])
			return false;
		at += 2 + i;
	} else {
		if (i > 0)
			return false;
		at += op >= W_FIRST_IF ? 2 : 1;
	}
	*to = at + ins[at];
	return true;
}

/* ---- Who gets a register ---- */

static uint64_t
bit_of(const struct make *m, int slot)
{
	return slot >= 0 && m->bit[slot] >= 0 ? 1ULL << m->bit[slot] : 0;
}

/* The picked slots from this one on, but none that got no register */
static uint64_t
bits_from(const struct make *m, int slot, int n)
{
	uint64_t r = 0;
	int i;

	for (i = 0; i < m->npicked; i++)
		if (m->slot[i] >= slot && m->slot[i] - slot < n &&
		    m->bit[m->slot[i]] >= 0)
			r |= 1ULL << i;
	return r;
}

enum { ALL = 1 << 20 };			/* more than there are slots */

static uint64_t
defs(const struct make *m, const struct what *w)
{
	/* What's called has everything from there on. */
	return bit_of(m, w->def) | (w->calls ? bits_from(m, w->from, ALL) : 0);
}

static uint64_t
uses(const struct make *m, const struct what *w)
{
	uint64_t r = w->nfrom > 0 ? bits_from(m, w->from, w->nfrom) : 0;
	int i;

	for (i = 0; i < w->nuse; i++)
		r |= bit_of(m, w->use[i]);
	return r;
}

static uint64_t
live_after(const struct make *m, int i)
{
	const struct what *w = &m->w[i];
	uint64_t r = w->ends ? 0 : m->live[i + 1];
	uint32_t k, to;

	for (k = 0; aim_of(m->c->ins, w, k, &to); k++)
		r |= m->live[m->where[to]];
	return r;
}

/* Which slots matter, and as what. where is by word: which instruction it is. */
static void
pick(struct make *m)
{
	uint32_t n = m->c->nslots, s;
	float *much = xcalloc((size_t)n * 3, sizeof(float));
	int *deep = xcalloc((size_t)m->n + 1, sizeof(int)), d, i, k, round;
	uint32_t to, j;

	/* Going back from i to an earlier one: all between are in a loop. */
	for (i = 0; i < m->n; i++)
		for (j = 0; aim_of(m->c->ins, &m->w[i], j, &to); j++)
			if (to <= m->w[i].at) {
				deep[m->where[to]]++;
				deep[i + 1]--;
			}
	for (i = d = 0; i < m->n; i++) {
		const struct what *w = &m->w[i];
		static const float by[] = { 1, 8, 64, 512, 4096, 32768 };

		d += deep[i];
		deep[i] = d < 5 ? d : 5;
		if (w->def >= 0) {
			much[w->def * 3] += by[deep[i]];
			much[w->def * 3 + 1] += w->def_kind == 'I' ? by[
			    deep[i]] : w->def_kind == 'X' ? -by[deep[i]] : 0;
		}
		for (k = 0; k < w->nuse; k++) {
			much[w->use[k] * 3] += by[deep[i]];
			much[w->use[k] * 3 + 1] += w->use_kind[k] == 'I' ? by[
			    deep[i]] : w->use_kind[k] == 'X' ? -by[deep[i]] : 0;
		}
	}
	/* What's only moved is of the kind that it came from or goes to. */
	for (round = 0; round < 2; round++)
		for (i = 0; i < m->n; i++) {
			const struct what *w = &m->w[i];
			float *a, *b;

			if ((m->c->ins[w->at] & 0xffff) != W_MOVE)
				continue;
			a = &much[w->def * 3 + 1];
			b = &much[w->use[0] * 3 + 1];
			if (*a == 0)
				*a = *b / 2;
			else if (*b == 0)
				*b = *a / 2;
		}
	memset(m->bit, -1, n);
	for (m->npicked = 0; m->npicked < PICKED; m->npicked++) {
		int best = -1;

		for (s = 0; s < n; s++)
			if (m->bit[s] < 0 && much[s * 3] > 1 && (best < 0 ||
			    much[s * 3] > much[best * 3]))
				best = (int)s;
		if (best < 0)
			break;
		m->bit[best] = (int8_t)m->npicked;
		m->slot[m->npicked] = best;
		m->kind[m->npicked] = much[best * 3 + 1] < 0 ? 'X' : 'I';
	}
	free(much);
	free(deep);
}

static bool
find_live(struct make *m)
{
	bool more = true;
	int i, rounds_ = 0;

	while (more) {
		if (++rounds_ > 40)
			return false;
		more = false;
		for (i = m->n - 1; i >= 0; i--) {
			const struct what *w = &m->w[i];
			uint64_t v = (live_after(m, i) & ~defs(m, w)) | uses(m,
			    w);

			if (v != m->live[i]) {
				m->live[i] = v;
				more = true;
			}
		}
	}
	return true;
}

static void
apart(uint64_t *with, int a, uint64_t others)
{
	int b;

	others &= ~(1ULL << a);
	with[a] |= others;
	while (others != 0) {
		b = __builtin_ctzll(others);
		others &= others - 1;
		with[b] |= 1ULL << a;
	}
}

/* Two that are needed at the same time can't share a register. */
static void
share(struct make *m)
{
	uint64_t with[PICKED] = { 0 }, v, w, changed = 0;
	int like[PICKED], i, k, r, turn;

	memset(like, -1, sizeof(like));
	for (v = m->live[0]; v != 0; v &= v - 1)
		apart(with, __builtin_ctzll(v), m->live[0]);
	for (i = 0; i < m->n; i++) {
		const struct what *q = &m->w[i];

		w = live_after(m, i);
		for (v = defs(m, q) & (q->calls ? w : ~0ULL); v != 0; v &= v -
		    1)
			apart(with, __builtin_ctzll(v), w);
		changed |= defs(m, q);
		if ((m->c->ins[q->at] & 0xffff) == W_MOVE && bit_of(m, q->def)
		    != 0 && bit_of(m, q->use[0]) != 0) {
			like[m->bit[q->def]] = m->bit[q->use[0]];
			like[m->bit[q->use[0]]] = m->bit[q->def];
		}
	}
	m->fixed = ~changed;
	for (i = 0; i < m->npicked; i++) {
		bool x = m->kind[i] == 'X';
		uint32_t taken = 0;

		m->reg[i] = NO_REG;
		for (k = 0; k < i; k++)
			if (with[i] >> k & 1 && m->reg[k] >= 0)
				taken |= 1u << m->reg[k];
		if (like[i] >= 0 && like[i] < i && m->kind[like[i]] ==
		    m->kind[i] && m->reg[like[i]] >= 0 && !(taken >> m->reg[
		    like[i]] & 1)) {
			m->reg[i] = m->reg[like[i]];
			continue;
		}
		for (turn = 0; turn < (x ? NX : COUNT(ints)); turn++) {
			r = x ? X + 2 + turn : ints[turn];
			if (!(taken >> r & 1)) {
				m->reg[i] = (int8_t)r;
				break;
			}
		}
	}
	/* From here on it's only about those that have one. */
	for (i = 0, v = 0; i < m->npicked; i++)
		if (m->reg[i] >= 0)
			v |= 1ULL << i;
		else
			m->bit[m->slot[i]] = -1;
	for (i = 0; i <= m->n; i++)
		m->live[i] &= v;
}

/* ---- Getting at values ---- */

static int
at(const struct make *m, uint32_t slot)
{
	return m->bit[slot] >= 0 ? m->reg[m->bit[slot]] : NO_REG;
}

static bool
is_int(int r)
{
	return r >= 0 && r < X;
}

/* Into this register */
static void
get(struct make *m, int r, uint32_t slot, bool wide)
{
	int a = at(m, slot);

	if (a == NO_REG)
		rm(m, wide ? LOAD : LOAD32, r, SLOT(slot));
	else if (a >= X)
		rr(m, X2G, a - X, r);
	else if (a != r)
		rr(m, wide ? LOAD : LOAD32, r, a);
}

/* Into any register: this one, if it isn't in one yet */
static int
have(struct make *m, int r, uint32_t slot, bool wide)
{
	int a = at(m, slot);

	if (is_int(a))
		return a;
	get(m, r, slot, wide);
	return r;
}

static void
getx(struct make *m, int r, uint32_t slot)
{
	int a = at(m, slot);

	if (a == NO_REG)
		rm(m, LOADSD, r, SLOT(slot));
	else if (a < X)
		rr(m, G2X, r, a);
	else if (a - X != r)
		rr(m, MOVEX, r, a - X);
}

static int
havex(struct make *m, int r, uint32_t slot)
{
	int a = at(m, slot);

	if (a >= X)
		return a - X;
	getx(m, r, slot);
	return r;
}

/* A register for what comes out */
static int
into(const struct make *m, uint32_t slot, int other)
{
	return is_int(at(m, slot)) ? at(m, slot) : other;
}

static int
intox(const struct make *m, uint32_t slot, int other)
{
	return at(m, slot) >= X ? at(m, slot) - X : other;
}

/* It's in r now, and belongs to the slot. */
static void
set(struct make *m, uint32_t slot, int r)
{
	int a = at(m, slot);

	if (a == NO_REG)
		rm(m, STORE, r, SLOT(slot));
	else if (a >= X)
		rr(m, G2X, a - X, r);
	else if (a != r)
		rr(m, LOAD, a, r);
	m->clean &= ~bit_of(m, (int)slot);
}

static void
setx(struct make *m, uint32_t slot, int r)
{
	int a = at(m, slot);

	if (a == NO_REG)
		rm(m, STORESD, r, SLOT(slot));
	else if (a < X)
		rr(m, X2G, r, a);
	else if (a - X != r)
		rr(m, MOVEX, a - X, r);
	m->clean &= ~bit_of(m, (int)slot);
}

/* All of these into memory, or back from there */
static void
save(struct make *m, uint64_t v)
{
	for (; v != 0; v &= v - 1) {
		int i = __builtin_ctzll(v), r = m->reg[i];

		if (r >= X)
			rm(m, STORESD, r - X, SLOT(m->slot[i]));
		else
			rm(m, STORE, r, SLOT(m->slot[i]));
	}
}

static void
get_back(struct make *m, uint64_t v)
{
	for (; v != 0; v &= v - 1) {
		int i = __builtin_ctzll(v), r = m->reg[i];

		if (r >= X)
			rm(m, LOADSD, r - X, SLOT(m->slot[i]));
		else
			rm(m, LOAD, r, SLOT(m->slot[i]));
	}
}

/* ---- What comes at the end ---- */

static struct late *
later(struct make *m, int what, uint8_t *from)
{
	struct late *l = xcalloc(1, sizeof(*l));

	l->what = what;
	l->from = from;
	l->i = m->now;
	l->next = m->lates;
	return m->lates = l;
}

static void
trap(struct make *m, uint8_t *from, const char *why)
{
	later(m, L_TRAP, from)->why = why;
}

/* If it comes to that, the interpreter does the whole instruction. The
 * registers have to be as they were before it. back is set when it's done. */
static struct late *
rarely(struct make *m, uint8_t *from)
{
	struct late *l = later(m, L_STEP, from);

	l->save = m->live[m->now] & ~m->clean;
	l->get = live_after(m, m->now);
	return l;
}

static void
go_to(struct make *m, uint8_t *from, uint8_t *base, uint32_t to)
{
	if (m->nfixes == m->fixes_room) {
		m->fixes_room = m->fixes_room * 2 + 64;
		m->fixes = xrealloc(m->fixes, sizeof(*m->fixes) *
		    (size_t)m->fixes_room);
	}
	m->fixes[m->nfixes++] = (struct fix){ from, base, to };
}

static void
step(struct make *m, int i)
{
	const struct what *w = &m->w[i];
	const uint32_t *pc = m->c->ins + w->at;

	rr(m, LOAD, DI, JS);
	put_ptr(m, SI, pc);
	rr(m, LOAD, DX, BX);
	rm(m, LEA, CX, SLOT(m->c->nslots));
	call_c(m, (const void *)(uintptr_t)wasm_step);
}

/* The memory can have grown. */
static void
get_size(struct make *m)
{
	rm(m, LOAD, AX, J_(wasm_inst));
	rm(m, LOAD, AX, M(AX, offsetof(struct winst, memory)));
	rm(m, LOAD, SIZE, M(AX, offsetof(struct wmem, n)));
}

static void
make_late(struct make *m, struct late *l)
{
	int i;

	switch (l->what) {
	case L_TRAP:
		/* Once for each reason */
		for (i = 0; i < COUNT(m->traps) - 1 && m->traps[i].why != NULL;
		    i++)
			if (m->traps[i].why == l->why) {
				aim(m, l->from, m->traps[i].at);
				return;
			}
		m->traps[i].why = l->why;
		m->traps[i].at = m->p;
		rr(m, LOAD, DI, JS);
		put_ptr(m, SI, l->why);
		rm(m, LEA, DX, SLOT(m->c->nslots));
		call_c(m, (const void *)(uintptr_t)wasm_fast_trap);
		return;
	case L_DEEP:
		rr(m, LOAD, DI, JS);
		put(m, SI, 0);
		rm(m, LEA, DX, SLOT(m->type->np));
		call_c(m, (const void *)(uintptr_t)wasm_fast_trap);
		return;
	case L_STEP:
		save(m, l->save);
		step(m, l->i);
		break;
	case L_TICK:
		save(m, l->save);
		rr(m, LOAD, DI, JS);
		rm(m, LEA, SI, SLOT(m->c->nslots));
		call_c(m, (const void *)(uintptr_t)wasm_fast_tick);
		put(m, BP, 4096);
		break;
	case L_OTHER:
		byte(m, 0xe8);
		four(m, 0);
		aim(m, m->p - 4, begin + other_at);
		break;
	}
	get_back(m, l->get);
	aim(m, jump(m), l->back);
}

/* ---- Instructions ---- */

/* Loops have to be left alone now and then. */
static void
tick(struct make *m)
{
	struct late *l;

	rr(m, 0xff, 1, BP);
	l = later(m, L_TICK, jump_if(m, IF_E));
	l->get = m->live[m->now];
	l->save = l->get & ~m->clean;
	l->back = m->p;
}

static void
call_at(struct make *m, const uint8_t *to)
{
	byte(m, 0xe8);
	four(m, 0);
	aim(m, m->p - 4, to);
}

static void
make_call(struct make *m, const struct what *w, const uint32_t *pc)
{
	uint64_t after = live_after(m, m->now), keep = after & ~bits_from(m,
	    w->from, ALL);
	const struct wmodule *q = m->m;
	const struct wcode *c = NULL;

	save(m, (keep | bits_from(m, w->from, w->nfrom)) & ~m->clean);
	if ((*pc & 0xffff) == W_CALL) {
		if (pc[1] >= q->outer_funcs)
			c = q->bodies[pc[1] - q->outer_funcs].code;
		if (w->from > 0)
			ri(m, W, I_ADD, BX, w->from * 8);
		if (pc[1] == m->func)
			call_at(m, m->start);
		else if (c != NULL && c->native != NULL)
			call_at(m, (const uint8_t *)c->native - shift_by);
		else {
			rm(m, LOAD, AX, J_(wasm_inst));
			rm(m, LOAD, AX, M(AX, offsetof(struct winst, funcs)));
			rm(m, LOAD, AX, M(AX, pc[1] * 8));
			/* One from outside can have another memory. */
			if (pc[1] < q->outer_funcs)
				call_at(m, begin + other_at);
			else
				rm(m, 0xff, 2, M(AX, offsetof(struct wfunc,
				    native)));
		}
	} else {
		struct late *l;

		get(m, AX, pc[2] >> 16, false);
		rm(m, LOAD, DX, J_(wasm_inst));
		rm(m, LOAD, CX, M(DX, offsetof(struct winst, tables)));
		rm(m, LOAD, CX, M(CX, (pc[2] & 0xffff) * 8));
		rm(m, CMP32, AX, M(CX, offsetof(struct wtable, size.min)));
		trap(m, jump_if(m, IF_AE), "table index is out of bounds");
		rm(m, LOAD, CX, M(CX, offsetof(struct wtable, v)));
		rm(m, LOAD, AX, MX(CX, AX, 3, 0));
		rr(m, TEST, AX, AX);
		trap(m, jump_if(m, IF_E),
		    "null function or function signature mismatch");
		put_ptr(m, CX, q->types[pc[1]]);
		rm(m, CMP, CX, M(AX, offsetof(struct wfunc, type)));
		trap(m, jump_if(m, IF_NE),
		    "null function or function signature mismatch");
		if (w->from > 0)
			ri(m, W, I_ADD, BX, w->from * 8);
		/* One of another module has another memory. */
		rm(m, CMP, DX, M(AX, offsetof(struct wfunc, inst)));
		l = later(m, L_OTHER, jump_if(m, IF_NE));
		rm(m, 0xff, 2, M(AX, offsetof(struct wfunc, native)));
		l->back = m->p;
	}
	if (w->from > 0)
		ri(m, W, I_SUB, BX, w->from * 8);
	get_back(m, after);
	m->clean = after;
}

/* a and b are slots, or b is a number. */
static void
int_two(struct make *m, int op, uint32_t d, uint32_t a, uint32_t b, bool isk)
{
	static const int plain[] = { 0x03, 0x2b, 0x0faf, 0x23, 0x0b, 0x33 };
	static const int with_k[] = { I_ADD, I_SUB, 0, I_AND, I_OR, I_XOR };
	static const int turns[] = { I_SHL, I_SAR, I_SHR, 0, 1 };
	bool wide = op >= W_ADD64;
	int w = wide ? W : 0, what = op - (wide ? W_ADD64 : W_ADD32), r = into(
	    m, d, AX);
	int32_t k = (int32_t)b;

	if (what >= 6) {				/* a shift */
		what = turns[what - 6];
		if (!isk)
			get(m, CX, b, false);
		get(m, r, a, wide);
		if (isk)
			shift(m, w, what, r, k & (wide ? 63 : 31));
		else
			rr(m, 0xd3 | w, what, r);
	} else if (isk) {
		int from = at(m, a);

		if (what == 2 && k > 0 && (k & (k - 1)) == 0) {
			get(m, r, a, wide);
			shift(m, w, I_SHL, r, __builtin_ctz((unsigned)k));
		} else if (what == 2) {
			from = have(m, AX, a, wide);
			rr(m, 0x69 | w, r, from);
			four(m, k);
		} else if (is_int(from) && from != r && (what == 0 || (what ==
		    1 && k != INT32_MIN)))
			rm(m, 0x8d | w, r, M(from, what == 0 ? k : -k));
		else {
			get(m, r, a, wide);
			ri(m, w, with_k[what], r, k);
		}
	} else {
		if (at(m, b) == r && a != b) {
			if (what == 1)
				r = AX;
			else {
				uint32_t t = a;

				a = b;
				b = t;
			}
		}
		get(m, r, a, wide);
		if (at(m, b) == NO_REG)
			rm(m, plain[what] | w, r, SLOT(b));
		else
			rr(m, plain[what] | w, r, have(m, CX, b, wide));
	}
	set(m, d, r);
}

static void
divide(struct make *m, int op, uint32_t d, uint32_t a, uint32_t b, bool isk)
{
	int what = (op - W_DIVS32) & 3, w = op >= W_DIVS64 ? W : 0;
	bool rest = what >= 2, sign = (what & 1) == 0;
	uint8_t *minus = NULL, *over = NULL;
	int32_t k = (int32_t)b;

	if (isk && !sign && k > 0 && (k & (k - 1)) == 0) {
		get(m, AX, a, w != 0);
		if (rest)
			ri(m, w, I_AND, AX, k - 1);
		else if (k > 1)
			shift(m, w, I_SHR, AX, __builtin_ctz((unsigned)k));
		set(m, d, AX);
		return;
	}
	if (isk) {
		put(m, CX, w ? (uint64_t)(int64_t)k : (uint32_t)k);
	} else
		get(m, CX, b, w != 0);
	if (!isk || k == 0) {
		rr(m, TEST32 | w, CX, CX);
		trap(m, jump_if(m, IF_E), rest ? "remainder by zero" :
		    "divide by zero");
	}
	get(m, AX, a, w != 0);
	if (sign && (!isk || k == -1)) {
		ri(m, w, I_CMP, CX, -1);
		over = jump_if(m, IF_NE);
		if (rest)
			rr(m, XOR32, DX, DX);
		else {
			/* Only the least one gets out of range: as far below 0
			 * as there's nothing above it */
			rr(m, 0xf7 | w, 3, AX);
			trap(m, jump_if(m, IF_O),
			    "divide result unrepresentable");
		}
		minus = jump(m);
		land(m, over);
	}
	if (sign)
		opcode(m, 0x99 | w, 0, 0, 0);
	else
		rr(m, XOR32, DX, DX);
	rr(m, 0xf7 | w, sign ? 7 : 6, CX);
	if (minus != NULL)
		land(m, minus);
	set(m, d, rest ? DX : AX);
}

/* Compares, and says which condition it is if it's so. op: as for two slots */
static int
compare(struct make *m, int op, uint32_t a, uint32_t b, bool isk)
{
	static const uint8_t ifs[] = { IF_E, IF_NE, IF_L, IF_GE, IF_B, IF_AE,
		IF_G, IF_LE, IF_A, IF_BE };
	bool wide = op >= W_EQ64;
	int w = wide ? W : 0;

	if (isk && at(m, a) == NO_REG)
		mi(m, w, I_CMP, SLOT(a), (int32_t)b);
	else if (isk && b == 0) {
		int r = have(m, AX, a, wide);

		rr(m, TEST32 | w, r, r);
	} else if (isk)
		ri(m, w, I_CMP, have(m, AX, a, wide), (int32_t)b);
	else if (at(m, b) == NO_REG)
		rm(m, CMP32 | w, have(m, AX, a, wide), SLOT(b));
	else {
		int r = have(m, AX, a, wide);

		rr(m, CMP32 | w, r, have(m, CX, b, wide));
	}
	return ifs[op - (wide ? W_EQ64 : W_EQ32)];
}

/* The same with points. It's never so for what isn't a number, other than
 * IF_DIFFER. */
static int
comparex(struct make *m, int op, uint32_t a, uint32_t b)
{
	bool two = op >= W_EQD;
	int what = op - (two ? W_EQD : W_EQF), x, y;

	if (what == 2 || what == 4) {		/* a < b is b > a */
		uint32_t t = a;

		a = b;
		b = t;
	}
	x = havex(m, X0, a);
	y = havex(m, X1, b);
	rr(m, two ? COMPARE : 0x0f2e, x, y);
	return what == 0 ? IF_SAME : what == 1 ? IF_DIFFER : what < 4 ? IF_A :
	    IF_AE;
}

/* To the word there, if the condition is so, or if it isn't */
static void
jump_when(struct make *m, int cond, bool so, uint32_t to)
{
	uint8_t *over;

	if (cond < IF_SAME) {
		go_to(m, jump_if(m, so ? cond : cond ^ 1), NULL, to);
		return;
	}
	if ((cond == IF_SAME) == so) {
		over = jump_if(m, IF_P);
		go_to(m, jump_if(m, IF_E), NULL, to);
		land(m, over);
	} else {
		go_to(m, jump_if(m, IF_P), NULL, to);
		go_to(m, jump_if(m, IF_NE), NULL, to);
	}
}

/* 1 if it's so, else 0 */
static void
set_when(struct make *m, int cond, uint32_t d)
{
	int r = into(m, d, AX);

	if (cond >= IF_SAME) {
		bool same = cond == IF_SAME;

		rr(m, 0x0f90 | (same ? IF_NP : IF_P), 0, AX);
		rr(m, 0x0f90 | (same ? IF_E : IF_NE), 0, CX);
		rr(m, same ? 0x22 : 0x0a, AX, CX);
	} else
		rr(m, 0x0f90 | cond, 0, AX);
	rr(m, ZERO8, r, AX);
	set(m, d, r);
}

/* The next one jumps if this is so, and nobody else wants to know. */
static bool
joined(struct make *m, int cond, uint32_t d)
{
	const uint32_t *ins = m->c->ins;
	const struct what *w = &m->w[m->now + 1];
	uint32_t op = ins[w->at] & 0xffff, to;

	if (m->now + 1 >= m->n || (op != W_JUMP_IF && op != W_JUMP_NOT) || ins[
	    w->at] >> 16 != d || m->aimed[w->at] || d < m->c->nlocals ||
	    live_after(m, m->now + 1) & bit_of(m, (int)d))
		return false;
	aim_of(ins, w, 0, &to);
	jump_when(m, cond, op == W_JUMP_IF, to);
	m->now++;
	return true;
}

/* Would the next one, too, go back? Then it's got to be counted first. */
static void
tick_next(struct make *m)
{
	const struct what *w = &m->w[m->now + 1];
	uint32_t op, to;

	if (m->now + 1 >= m->n || m->aimed[w->at])
		return;
	op = m->c->ins[w->at] & 0xffff;
	if ((op == W_JUMP_IF || op == W_JUMP_NOT) && aim_of(m->c->ins, w, 0,
	    &to) && to <= w->at)
		tick(m);
}

static void
float_two(struct make *m, int op, uint32_t d, uint32_t a, uint32_t b)
{
	static const int plain[] = { ADDSD, SUBSD, MULSD, DIVSD, MINSD, MAXSD };
	bool two = op >= W_ADDD;
	int what = op - (two ? W_ADDD : W_ADDF), r = intox(m, d, X0), code;
	uint8_t *differ, *none, *done;

#define SIZED(x) (two ? (x) : ((x) & ~(3 << 24)) | PF3)
	if (what == 6) {				/* the sign of b */
		int w = two ? W : 0;

		get(m, AX, a, two);
		get(m, CX, b, two);
		rr(m, 0x0fba | w, 6, AX);
		byte(m, two ? 63 : 31);
		shift(m, w, I_SHR, CX, two ? 63 : 31);
		shift(m, w, I_SHL, CX, two ? 63 : 31);
		rr(m, OR32 | w, AX, CX);
		set(m, d, AX);
		return;
	}
	code = SIZED(plain[what]);
	if (what >= 4) {
		/* The processor's own does not care about -0 and what isn't a
		 * number. */
		getx(m, X0, a);
		getx(m, X1, b);
		rr(m, two ? COMPARE : 0x0f2e, X0, X1);
		differ = jump_if(m, IF_NE);
		none = jump_if(m, IF_P);
		rr(m, what == 4 ? ORPS : ANDPS, X0, X1);
		done = jump(m);
		land(m, none);
		rr(m, SIZED(ADDSD), X0, X1);
		none = jump(m);
		land(m, differ);
		rr(m, code, X0, X1);
		land(m, none);
		land(m, done);
		setx(m, d, X0);
		return;
	}
	if (at(m, b) == X + r && a != b) {
		if (what == 0 || what == 2) {
			uint32_t t = a;

			a = b;
			b = t;
		} else
			r = X0;
	}
	getx(m, r, a);
	if (at(m, b) == NO_REG)
		rm(m, code, r, SLOT(b));
	else
		rr(m, code, r, havex(m, X1, b));
	setx(m, d, r);
}

/* Of one value, if there's something for it; else the interpreter does it. */
static bool
one(struct make *m, int op, uint32_t d, uint32_t a)
{
	int r = into(m, d, AX), x = intox(m, d, X0), w = 0, s;
	struct late *l;

	switch (op) {
	case W_EQZ64:
		s = compare(m, W_EQ64, a, 0, true);
		if (!joined(m, s, d))
			set_when(m, s, d);
		return true;
	case W_CLZ64:
		w = W;
		/* FALLTHROUGH */
	case W_CLZ32:
		get(m, AX, a, w != 0);
		put(m, CX, w ? 127 : 63);
		rr(m, 0x0fbd | w, AX, AX);
		rr(m, MOVE_IF_0, AX, CX);
		ri(m, 0, I_XOR, AX, w ? 63 : 31);
		set(m, d, AX);
		return true;
	case W_CTZ64:
		w = W;
		/* FALLTHROUGH */
	case W_CTZ32:
		get(m, AX, a, w != 0);
		put(m, CX, w ? 64 : 32);
		rr(m, 0x0fbc | w, AX, AX);
		rr(m, MOVE_IF_0, AX, CX);
		set(m, d, AX);
		return true;
	case W_POP64:
		w = W;
		/* FALLTHROUGH */
	case W_POP32:
		if (!counts)
			return false;
		get(m, AX, a, w != 0);
		rr(m, PF3 | 0x0fb8 | w, AX, AX);
		set(m, d, AX);
		return true;
	case W_ABSF: case W_NEGF:
		get(m, AX, a, false);
		if (op == W_ABSF)
			ri(m, 0, I_AND, AX, INT32_MAX);
		else
			ri(m, 0, I_XOR, AX, INT32_MIN);
		set(m, d, AX);
		return true;
	case W_ABSD: case W_NEGD:
		get(m, AX, a, true);
		rr(m, 0x0fba | W, op == W_ABSD ? 6 : 7, AX);
		byte(m, 63);
		set(m, d, AX);
		return true;
#define ROUND(n, how) \
	case W_##n##F: case W_##n##D: \
		if (!rounds) \
			return false; \
		rr(m, op == W_##n##D ? ROUNDSD : ROUNDSD - 1, x, havex(m, X1, \
		    a)); \
		byte(m, 8 | (how)); \
		setx(m, d, x); \
		return true;
	ROUND(NEAR, 0) ROUND(FLOOR, 1) ROUND(CEIL, 2) ROUND(TRUNC, 3)
#undef ROUND
	case W_SQRTF: case W_SQRTD:
		rr(m, op == W_SQRTD ? SQRTSD : (SQRTSD & ~(3 << 24)) | PF3, x,
		    havex(m, X1, a));
		setx(m, d, x);
		return true;
	case W_WRAP: case W_LONGU:
		rr(m, LOAD32, r, have(m, AX, a, false));
		set(m, d, r);
		return true;
	case W_LONGS: case W_S32_64:
		rr(m, 0x63 | W, r, have(m, AX, a, false));
		set(m, d, r);
		return true;
	case W_S8_64:
		w = W;
		/* FALLTHROUGH */
	case W_S8_32:
		get(m, AX, a, false);
		rr(m, SIGN8 | w, r, AX);
		set(m, d, r);
		return true;
	case W_S16_64:
		w = W;
		/* FALLTHROUGH */
	case W_S16_32:
		get(m, AX, a, false);
		rr(m, SIGN16 | w, r, AX);
		set(m, d, r);
		return true;
	case W_F_S64: case W_D_S64:
		w = W;
		/* FALLTHROUGH */
	case W_F_S32: case W_D_S32:
		s = have(m, AX, a, w != 0);
		rr(m, XORPS, x, x);
		rr(m, (op == W_D_S32 || op == W_D_S64 ? INT2D : (INT2D & ~(3 <<
		    24)) | PF3) | w, x, s);
		setx(m, d, x);
		return true;
	case W_F_U32: case W_D_U32: case W_F_U64: case W_D_U64:
		w = op == W_F_U64 || op == W_D_U64;
		get(m, AX, a, w != 0);
		l = NULL;
		if (w) {
			rr(m, TEST, AX, AX);
			l = rarely(m, jump_if(m, IF_S));
		}
		rr(m, XORPS, X0, X0);
		rr(m, (op == W_D_U32 || op == W_D_U64 ? INT2D : (INT2D & ~(3 <<
		    24)) | PF3) | W, X0, AX);
		setx(m, d, X0);
		if (l != NULL)
			l->back = m->p;
		return true;
	case W_D_F: case W_F_D:
		s = havex(m, X1, a);
		if (s != x)
			rr(m, XORPS, x, x);
		rr(m, op == W_D_F ? F2D : D2F, x, s);
		setx(m, d, x);
		return true;
	}
	return false;
}

/* From a number with a point to one without. What doesn't fit is rare. */
static bool
cut(struct make *m, int op, uint32_t d, uint32_t a)
{
	bool two, sign, wide;
	struct late *l;
	int x;

	switch (op) {
#define KIND(n, two_, sign_, wide_) case W_##n: \
		two = two_; \
		sign = sign_; \
		wide = wide_; \
		break;
	KIND(S32_F, 0, 1, 0) KIND(U32_F, 0, 0, 0) KIND(S32_D, 1, 1, 0)
	KIND(U32_D, 1, 0, 0) KIND(S64_F, 0, 1, 1) KIND(U64_F, 0, 0, 1)
	KIND(S64_D, 1, 1, 1) KIND(U64_D, 1, 0, 1)
	KIND(SAT_F_S32, 0, 1, 0) KIND(SAT_F_U32, 0, 0, 0)
	KIND(SAT_D_S32, 1, 1, 0) KIND(SAT_D_U32, 1, 0, 0)
	KIND(SAT_F_S64, 0, 1, 1) KIND(SAT_F_U64, 0, 0, 1)
	KIND(SAT_D_S64, 1, 1, 1) KIND(SAT_D_U64, 1, 0, 1)
#undef KIND
	default:
		return false;
	}
	x = havex(m, X0, a);
	rr(m, (two ? D2INT : (D2INT & ~(3 << 24)) | PF3) | (sign && !wide ? 0 :
	    W), AX, x);
	/* If it doesn't fit, this is the least number there is, and that less
	 * one is too much. */
	if (sign) {
		ri(m, wide ? W : 0, I_CMP, AX, 1);
		l = rarely(m, jump_if(m, IF_O));
	} else if (wide) {
		rr(m, TEST, AX, AX);
		l = rarely(m, jump_if(m, IF_S));
	} else {
		rr(m, LOAD32, CX, AX);
		rr(m, CMP, CX, AX);
		l = rarely(m, jump_if(m, IF_NE));
	}
	set(m, d, AX);
	l->back = m->p;
	return true;
}

/* AX: where it is in the memory; it's looked whether all of it is there. */
static struct mem
place(struct make *m, uint32_t slot, uint32_t off, int size)
{
	get(m, AX, slot, false);
	rm(m, LEA, CX, M(AX, off + (uint32_t)size));
	rr(m, CMP, CX, SIZE);
	trap(m, jump_if(m, IF_A), "memory access out of bounds");
	return MX(WHERE, AX, 0, off);
}

static void
load(struct make *m, int op, uint32_t d, uint32_t a, uint32_t off)
{
	static const struct { uint8_t size; int code; } how[] = {
#define KIND(n, size, code) [W_##n - W_LOAD32] = { size, code }
		KIND(LOAD32, 4, LOAD32), KIND(LOAD64, 8, LOAD),
		KIND(LOAD8S32, 1, SIGN8), KIND(LOAD8U32, 1, ZERO8),
		KIND(LOAD16S32, 2, SIGN16), KIND(LOAD16U32, 2, ZERO16),
		KIND(LOAD8S64, 1, SIGN8 | W), KIND(LOAD16S64, 2, SIGN16 | W),
		KIND(LOAD32S64, 4, 0x63 | W),
#undef KIND
	};
	int k = op - W_LOAD32, r = into(m, d, AX), x = intox(m, d, -1);
	struct mem from = place(m, a, off, how[k].size);

	if (x >= 0 && (op == W_LOAD32 || op == W_LOAD64)) {
		rm(m, op == W_LOAD32 ? LOADSS : LOADSD, x, from);
		setx(m, d, x);
	} else {
		rm(m, how[k].code, r, from);
		set(m, d, r);
	}
}

static void
store(struct make *m, int op, uint32_t v, uint32_t a, uint32_t off)
{
	int size = op == W_STORE32 ? 4 : op == W_STORE64 ? 8 : op == W_STORE8 ?
	    1 : 2;
	struct mem to = place(m, a, off, size);

	if (at(m, v) >= X && size >= 4)
		rm(m, size == 4 ? STORESS : STORESD, at(m, v) - X, to);
	else
		rm(m, size == 4 ? STORE32 : size == 8 ? STORE : size == 1 ?
		    STORE8 : STORE16, have(m, DX, v, size == 8), to);
}

static void
put_k(struct make *m, uint32_t d, uint64_t v)
{
	int r = into(m, d, AX);

	if (at(m, d) >= X && v == 0) {
		rr(m, XORPS, at(m, d) - X, at(m, d) - X);
		m->clean &= ~bit_of(m, (int)d);
		return;
	}
	if (v == 0)
		rr(m, XOR32, r, r);
	else
		put(m, r, v);
	set(m, d, r);
}

static void
pick_one(struct make *m, uint32_t d, uint32_t a, uint32_t b, uint32_t c)
{
	uint8_t *over;
	int r;

	if (at(m, d) >= X) {
		getx(m, X0, a);
		r = have(m, AX, c, false);
		rr(m, TEST32, r, r);
		over = jump_if(m, IF_NE);
		getx(m, X0, b);
		land(m, over);
		setx(m, d, X0);
		return;
	}
	get(m, AX, a, true);
	get(m, CX, b, true);
	r = have(m, DX, c, false);
	rr(m, TEST32, r, r);
	rr(m, MOVE_IF_0 | W, AX, CX);
	set(m, d, AX);
}

static void
leave(struct make *m, const struct what *w)
{
	int i, r;

	for (i = 0; i < w->nfrom; i++) {
		r = at(m, (uint32_t)(w->from + i));
		if (r == NO_REG && w->from == 0)
			continue;
		if (r >= X)
			rm(m, STORESD, r - X, SLOT(i));
		else
			rm(m, STORE, have(m, AX, (uint32_t)(w->from + i), true),
			    SLOT(i));
	}
	ri(m, W, I_ADD, SP, 8);
	byte(m, 0xc3);
}

static void
jump_table(struct make *m, const struct what *w, const uint32_t *pc)
{
	uint32_t i, to;
	uint8_t *base, *there;

	get(m, AX, *pc >> 16, false);
	put(m, CX, pc[1]);
	rr(m, CMP32, AX, CX);
	rr(m, 0x0f43, AX, CX);
	byte(m, 0x48);				/* lea there(%rip), %rcx */
	byte(m, 0x8d);
	byte(m, 0x0d);
	four(m, 0);
	there = m->p - 4;
	rm(m, 0x63 | W, AX, MX(CX, AX, 2, 0));
	rr(m, ADD, AX, CX);
	rr(m, 0xff, 4, AX);
	land(m, there);
	base = m->p;
	for (i = 0; aim_of(m->c->ins, w, i, &to); i++) {
		four(m, 0);
		go_to(m, m->p - 4, base, to);
	}
}

static void
instruction(struct make *m)
{
	const struct what *w = &m->w[m->now];
	const uint32_t *pc = m->c->ins + w->at;
	int op = (int)(*pc & 0xffff), cond;
	uint32_t d = *pc >> 16, to, i, a = pc[1] & 0xffff, b = pc[1] >> 16;
	bool wide;

	if (w->step)
		goto step;
	for (i = 0; aim_of(m->c->ins, w, i, &to); i++)
		if (to <= w->at) {
			tick(m);
			break;
		}
	switch (op) {
	case W_STOP:
		trap(m, jump(m), "unreachable");
		return;
	case W_MOVE:
		if (at(m, d) >= X || (at(m, d) < 0 && at(m, pc[1]) >= X)) {
			i = (uint32_t)intox(m, d, X0);
			i = (uint32_t)havex(m, (int)i, pc[1]);
			setx(m, d, (int)i);
		} else
			set(m, d, have(m, into(m, d, AX), pc[1], true));
		return;
	case W_K32:
		put_k(m, d, pc[1]);
		return;
	case W_K64:
		put_k(m, d, pc[1] | (uint64_t)pc[2] << 32);
		return;
	case W_JUMP:
		aim_of(m->c->ins, w, 0, &to);
		go_to(m, jump(m), NULL, to);
		return;
	case W_JUMP_IF: case W_JUMP_NOT:
		aim_of(m->c->ins, w, 0, &to);
		jump_when(m, compare(m, W_NE32, d, 0, true), op == W_JUMP_IF,
		    to);
		return;
	case W_JUMP_TABLE:
		jump_table(m, w, pc);
		return;
	case W_BACK:
		leave(m, w);
		return;
	case W_CALL: case W_CALL_TABLE:
		make_call(m, w, pc);
		return;
	case W_SELECT:
		pick_one(m, d, a, b, pc[2]);
		return;
	case W_GLOBAL: case W_SET_GLOBAL:
		rm(m, LOAD, AX, J_(wasm_inst));
		rm(m, LOAD, AX, M(AX, offsetof(struct winst, globals)));
		rm(m, LOAD, AX, M(AX, pc[1] * 8));
		if (op == W_SET_GLOBAL && at(m, d) >= X)
			rm(m, STORESD, at(m, d) - X, M(AX, offsetof(struct
			    wglobal, v)));
		else if (op == W_SET_GLOBAL)
			rm(m, STORE, have(m, DX, d, true), M(AX, offsetof(
			    struct wglobal, v)));
		else if (at(m, d) >= X) {
			rm(m, LOADSD, at(m, d) - X, M(AX, offsetof(struct
			    wglobal, v)));
			setx(m, d, at(m, d) - X);
		} else {
			int r = into(m, d, AX);

			rm(m, LOAD, r, M(AX, offsetof(struct wglobal, v)));
			set(m, d, r);
		}
		return;
	case W_SIZE:
		rr(m, LOAD, AX, SIZE);
		shift(m, W, I_SHR, AX, 16);
		set(m, d, AX);
		return;
	}
	if (op >= W_EQZ64 && op < W_LOAD32) {
		if (op == W_EQZ64)
			tick_next(m);
		if (!one(m, op, d, pc[1]) && !cut(m, op, d, pc[1]))
			goto step;
	} else if (op >= W_LOAD32 && op < W_STORE32)
		load(m, op, d, pc[1], pc[2]);
	else if (op >= W_STORE32 && op < W_ADDF)
		store(m, op, d, pc[1], pc[2]);
	else if (op >= W_ADDF && op < W_EQF)
		float_two(m, op, d, a, b);
	else if (op >= W_EQF && op < W_FIRST_PAIR) {
		tick_next(m);
		cond = comparex(m, op, a, b);
		if (!joined(m, cond, d))
			set_when(m, cond, d);
	} else if (op >= W_FIRST_IFK) {
		aim_of(m->c->ins, w, 0, &to);
		cond = compare(m, op - W_FIRST_IFK + W_EQ32, d, pc[1], true);
		jump_when(m, cond, true, to);
	} else if (op >= W_FIRST_IF) {
		aim_of(m->c->ins, w, 0, &to);
		cond = compare(m, op - W_FIRST_IF + W_EQ32, d, pc[1], false);
		jump_when(m, cond, true, to);
	} else {
		wide = op >= W_FIRST_K;		/* with a number, that is */
		if (wide) {
			op -= W_TO_K;
			a = pc[1];
			b = pc[2];
		}
		if (op >= W_EQ32) {
			tick_next(m);
			cond = compare(m, op, a, b, wide);
			if (!joined(m, cond, d))
				set_when(m, cond, d);
		} else if (op >= W_DIVS32)
			divide(m, op, d, a, b, wide);
		else
			int_two(m, op, d, a, b, wide);
	}
	return;
step:
	save(m, m->live[m->now] & ~m->clean);
	step(m, m->now);
	if (op == W_GROW)
		get_size(m);
	m->clean = live_after(m, m->now);
	get_back(m, m->clean);
}

/* ---- A whole function ---- */

static void
begin_it(struct make *m)
{
	uint32_t np = (uint32_t)m->type->np, n = m->c->nlocals, i;
	uint64_t v;

	ri(m, W, I_SUB, SP, 8);
	rm(m, CMP, SP, J_(wasm_low));
	later(m, L_DEEP, jump_if(m, IF_B));
	rm(m, LEA, AX, SLOT(m->c->nslots));
	rm(m, CMP, AX, J_(wasm_high));
	later(m, L_DEEP, jump_if(m, IF_A));
	if (n - np > 6) {
		rm(m, LEA, DI, SLOT(np));
		put(m, CX, n - np);
		rr(m, XOR32, AX, AX);
		byte(m, 0xf3);				/* rep stosq */
		byte(m, 0x48);
		byte(m, 0xab);
	} else if (n > np) {
		rr(m, XOR32, AX, AX);
		for (i = np; i < n; i++)
			rm(m, STORE, AX, SLOT(i));
	}
	v = m->live[0];
	get_back(m, v & bits_from(m, 0, (int)np));
	for (v &= ~bits_from(m, 0, (int)np); v != 0; v &= v - 1) {
		int r = m->reg[__builtin_ctzll(v)];

		if (r >= X)
			rr(m, XORPS, r - X, r - X);
		else
			rr(m, XOR32, r, r);
	}
	m->clean = m->live[0];
}

static bool
prepare(struct make *m)
{
	uint32_t at_ = 0, k, to;
	int i;

	for (i = 0; at_ < m->c->n; i++) {
		m->w[i] = look(m, at_);
		m->where[at_] = (uint32_t)i;
		at_ += words(m->c->ins + at_, &m->w[i]);
	}
	m->n = i;
	for (i = 0; i < m->n; i++)
		for (k = 0; aim_of(m->c->ins, &m->w[i], k, &to); k++) {
			if (to >= m->c->n)
				return false;
			m->aimed[to] = 1;
		}
	pick(m);
	if (!find_live(m))
		return false;
	share(m);
	return true;
}

static void
make_all(struct make *m)
{
	struct late *l;
	uint32_t *there = xcalloc((size_t)m->c->n + 1, 4);
	int i;

	m->start = m->p;
	begin_it(m);
	for (m->now = 0; m->now < m->n && !m->full; m->now++) {
		uint32_t at_ = m->w[m->now].at;

		if (m->aimed[at_])
			m->clean = m->fixed & m->live[m->now];
		there[at_] = (uint32_t)(m->p - m->start);
		instruction(m);
	}
	/* These can't be from the list's end on, since it's still used. */
	for (l = m->lates; l != NULL && !m->full; l = l->next) {
		land(m, l->from);
		make_late(m, l);
	}
	for (i = 0; i < m->nfixes && !m->full; i++) {
		const struct fix *f = &m->fixes[i];
		uint8_t *to = m->start + there[f->to];

		if (f->base != NULL) {
			int32_t by = (int32_t)(to - f->base);

			memcpy(f->from, &by, 4);
		} else
			aim(m, f->from, to);
	}
	free(there);
}

bool
wasm_fast(struct wfunc *f)
{
	struct wcode *c = f->code;
	struct wmodule *q = f->inst->m;
	struct make all = { .m = q, .c = c, .type = f->type, .func = f->at },
	    *m = &all;
	struct late *l;

	if (c->native == NULL) {
		if (room == NULL || c->dull)
			return false;
		if (++c->calls < WASM_WHEN && !c->loops)
			return false;
		c->dull = true;
		if (c->n > LONGEST || c->nslots >= ALL)
			return false;
		m->w = xcalloc((size_t)c->n + 1, sizeof(*m->w));
		m->aimed = xcalloc((size_t)c->n + 1, 1);
		m->where = xcalloc((size_t)c->n + 1, 4);
		m->live = xcalloc((size_t)c->n + 1, 8);
		m->bit = xmalloc(c->nslots);
		m->p = used;
		m->end = room_end;
		if (prepare(m)) {
			make_all(m);
			if (!m->full) {
				c->native = m->start + shift_by;
				used += ((size_t)(m->p - m->start) + 15) &
				    ~(size_t)15;
				if (!q->fast)
					users++;
				q->fast = true;
			}
		}
		while ((l = m->lates) != NULL) {
			m->lates = l->next;
			free(l);
		}
		free(m->fixes);
		free(m->w);
		free(m->aimed);
		free(m->where);
		free(m->live);
		free(m->bit);
		if (c->native == NULL)
			return false;
	}
	f->native = c->native;
	return true;
}

void
wasm_fast_drop(struct wmodule *m)
{
	if (m->fast && --users == 0)
		used = begin + other_at + 256;
}

const void *
wasm_fast_none(void)
{
	return begin != NULL ? begin + other_at + shift_by : NULL;
}

/* C calls it: it has to be done already. */
void
wasm_fast_run(js *J, struct wfunc *f, uint64_t *fp)
{
	union {
		const void *p;
		void (*f)(const void *code, uint64_t *fp, js *J, struct winst
		    *in);
	} go = { begin + enter_at + shift_by };
	struct winst *was = J->wasm_inst;

	J->wasm_inst = f->inst;
	go.f(f->native, fp, J, f->inst);
	J->wasm_inst = was;
}

/* What all of them share */
void
wasm_fast_room(uint8_t *here, uint8_t *there, size_t n)
{
	static const uint8_t keep[] = { BX, BP, 12, 13, 14, 15 };
	struct make all = { .p = here, .end = here + n }, *m = &all;
	unsigned ax, bx, cx, dx;
	int i;

	shift_by = there - here;
	begin = here;
	/* From C: what, slots, js, instance */
	for (i = 0; i < COUNT(keep); i++) {
		if (keep[i] & 8)
			byte(m, 0x41);
		byte(m, 0x50 | (keep[i] & 7));
	}
	ri(m, W, I_SUB, SP, 8);
	rr(m, LOAD, BX, SI);
	rr(m, LOAD, JS, DX);
	rm(m, LOAD, AX, M(CX, offsetof(struct winst, memory)));
	rm(m, LOAD, WHERE, M(AX, offsetof(struct wmem, p)));
	rm(m, LOAD, SIZE, M(AX, offsetof(struct wmem, n)));
	put(m, BP, 4096);
	rr(m, 0xff, 2, DI);
	ri(m, W, I_ADD, SP, 8);
	for (i = COUNT(keep); i-- > 0;) {
		if (keep[i] & 8)
			byte(m, 0x41);
		byte(m, 0x58 | (keep[i] & 7));
	}
	byte(m, 0xc3);

	/* For all functions that aren't done, or a script's: AX which one */
	while ((m->p - here) % 16 != 0)
		byte(m, 0xcc);
	other_at = (size_t)(m->p - here);
	ri(m, W, I_SUB, SP, 8);
	rr(m, LOAD, DI, JS);
	rr(m, LOAD, SI, AX);
	rr(m, LOAD, DX, BX);
	call_c(m, (const void *)(uintptr_t)wasm_other);
	get_size(m);
	ri(m, W, I_ADD, SP, 8);
	byte(m, 0xc3);
	used = here + other_at + 256;
	room_end = here + n - 64;
	room = here;
	if (__get_cpuid(1, &ax, &bx, &cx, &dx)) {
		rounds = (cx & 1u << 19) != 0;
		counts = (cx & 1u << 23) != 0;
	}
}

#else

bool wasm_fast(struct wfunc *f) { (void)f; return false; }
void wasm_fast_drop(struct wmodule *m) { (void)m; }

void
wasm_fast_room(uint8_t *here, uint8_t *there, size_t n)
{
	(void)here, (void)there, (void)n;
}

const void *wasm_fast_none(void) { return NULL; }

void
wasm_fast_run(js *J, struct wfunc *f, uint64_t *fp)
{
	(void)J, (void)f, (void)fp;
}

#endif
