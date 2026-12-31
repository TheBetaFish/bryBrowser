/* SPDX-License-Identifier: 0BSD */
/* Running the functions of WebAssembly, once wasm.c has translated them */
#include "wasm.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- Numbers ---- */

static float
f32_of(uint64_t v)
{
	uint32_t u = (uint32_t)v;
	float f;

	memcpy(&f, &u, 4);
	return f;
}

static uint64_t
of_f32(float f)
{
	uint32_t u;

	memcpy(&u, &f, 4);
	return u;
}

static double
f64_of(uint64_t v)
{
	double d;

	memcpy(&d, &v, 8);
	return d;
}

static uint64_t
of_f64(double d)
{
	uint64_t v;

	memcpy(&v, &d, 8);
	return v;
}

static float
least_f(float a, float b)
{
	return a != a || b != b ? a + b : a < b ? a : b < a ? b : signbit(a) ?
	    a : b;
}

static float
most_f(float a, float b)
{
	return a != a || b != b ? a + b : a > b ? a : b > a ? b : signbit(a) ?
	    b : a;
}

static double
least_d(double a, double b)
{
	return a != a || b != b ? a + b : a < b ? a : b < a ? b : signbit(a) ?
	    a : b;
}

static double
most_d(double a, double b)
{
	return a != a || b != b ? a + b : a > b ? a : b > a ? b : signbit(a) ?
	    b : a;
}

static int32_t
sat_s32(double a)
{
	return a != a ? 0 : a <= -2147483648.0 ? INT32_MIN : a >= 2147483647.0 ?
	    INT32_MAX : (int32_t)a;
}

static uint32_t
sat_u32(double a)
{
	return !(a > 0) ? 0 : a >= 4294967295.0 ? UINT32_MAX : (uint32_t)a;
}

static int64_t
sat_s64(double a)
{
	return a != a ? 0 : a <= -9223372036854775808.0 ? INT64_MIN : a >=
	    9223372036854775808.0 ? INT64_MAX : (int64_t)a;
}

static uint64_t
sat_u64(double a)
{
	return !(a > 0) ? 0 : a >= 18446744073709551616.0 ? UINT64_MAX :
	    (uint64_t)a;
}

/* ---- What's less common ---- */

static const char OUTSIDE[] = "memory access out of bounds";
static const char TABLE_OUTSIDE[] = "table index is out of bounds";

void
wasm_mem_init(js *J, struct wmem *m, const struct wdata *d, uint32_t to,
    uint32_t from, uint32_t n)
{
	uint32_t have = d != NULL ? d->n : 0;

	if ((uint64_t)to + n > m->n || (uint64_t)from + n > have)
		wasm_trap(J, OUTSIDE);
	if (n > 0)
		memcpy(m->p + to, d->p + from, n);
}

void
wasm_table_init(js *J, struct winst *in, struct wtable *t,
    const struct welem *e, uint32_t to, uint32_t from, uint32_t n)
{
	uint32_t have = e != NULL ? e->n : 0, i;

	if ((uint64_t)to + n > t->size.min)
		wasm_trap(J, TABLE_OUTSIDE);
	if ((uint64_t)from + n > have)
		wasm_trap(J, "element segment out of bounds");
	for (i = 0; i < n; i++)
		t->v[to + i] = e->funcs != NULL ? (uint64_t)(uintptr_t)
		    in->funcs[e->funcs[from + i]] : wasm_expr(in, &e->items[from
		    + i]);
}

static struct wtable *
table_part(js *J, struct winst *in, uint32_t i, uint32_t at, uint32_t n)
{
	struct wtable *t = in->tables[i];

	if ((uint64_t)at + n > t->size.min)
		wasm_trap(J, TABLE_OUTSIDE);
	return t;
}

static void
rare(js *J, struct winst *in, const uint32_t *pc, uint64_t *fp)
{
	uint64_t *v = fp + (*pc >> 16);
	uint32_t x = pc[1], y = pc[2], a = (uint32_t)v[0], b = (uint32_t)v[1],
	    n = (uint32_t)v[2];
	const struct wtable *from;
	struct wtable *t;

	switch (*pc & 0xffff) {
	case W_MEM_INIT:
		wasm_mem_init(J, in->memory, in->dropped[x] ? NULL :
		    &in->m->datas[x], a, b, n);
		break;
	case W_MEM_COPY:
		if ((uint64_t)a + n > in->memory->n || (uint64_t)b + n >
		    in->memory->n)
			wasm_trap(J, OUTSIDE);
		if (n > 0)
			memmove(in->memory->p + a, in->memory->p + b, n);
		break;
	case W_MEM_FILL:
		if ((uint64_t)a + n > in->memory->n)
			wasm_trap(J, OUTSIDE);
		if (n > 0)
			memset(in->memory->p + a, (int)(b & 255), n);
		break;
	case W_DATA_DROP:
		in->dropped[x] = 1;
		break;
	case W_ELEM_DROP:
		in->dropped[in->m->ndatas + x] = 1;
		break;
	case W_TABLE_INIT:
		wasm_table_init(J, in, in->tables[y], in->dropped[
		    in->m->ndatas + x] ? NULL : &in->m->elems[x], a, b, n);
		break;
	case W_TABLE_COPY:
		t = table_part(J, in, x, a, n);
		from = table_part(J, in, y, b, n);
		if (n > 0)
			memmove(t->v + a, from->v + b, (size_t)n * 8);
		break;
	case W_TABLE_FILL:
		t = table_part(J, in, x, a, n);
		while (n > 0)
			t->v[a + --n] = v[1];
		break;
	case W_TABLE_GROW:
		v[0] = (uint32_t)wasm_table_grow(J, in->tables[x], b, v[0]);
		break;
	case W_TABLE_SIZE:
		v[0] = in->tables[x]->size.min;
		break;
	}
}

/* ---- Running ---- */

#define A (pc[1] & 0xffff)
#define B (pc[1] >> 16)
#define D (*pc >> 16)
#define GET_U32(s) ((uint32_t)fp[s])
#define GET_U64(s) (fp[s])
#define GET_F32(s) f32_of(fp[s])
#define GET_F64(s) f64_of(fp[s])
#define GET_B32 GET_U32
#define GET_B64 GET_U64
#define PUT_U32(v) (uint32_t)(v)
#define PUT_U64(v) (uint64_t)(v)
#define PUT_F32(v) of_f32(v)
#define PUT_F64(v) of_f64(v)
#define PUT_B32 PUT_U32
#define PUT_B64 PUT_U64
#define C_U32 uint32_t
#define C_U64 uint64_t
#define C_F32 float
#define C_F64 double
#define C_B32 uint32_t
#define C_B64 uint64_t

/* Going back is where it could go on forever. */
#define GO(at) do { \
	int32_t far_ = (int32_t)pc[at]; \
	pc += (at) + far_; \
	if (far_ < 0 && --patience <= 0) { \
		patience = 4096; \
		J->wasm_sp = fp + f->code->nslots; \
		js_tick(J); \
	} \
} while (0)

/* Its code, and whether that's native */
static bool
has_fast(js *J, struct wfunc *f)
{
	(void)J;
	if (f->code == NULL)
		f->code = wasm_code(f->inst->m, f->at);
	return wasm_fast(f);
}

/* It begins: its other locals are nothing yet. */
static uint64_t *
enter(js *J, struct wfunc *f, uint64_t *fp)
{
	const struct wcode *c = f->code;
	uint32_t i;

	if (fp + c->nslots + 1100 > J->wasm->end || J->wasm_depth + 1 >=
	    WASM_FRAMES)
		js_fail(J, P_RANGE_ERROR, "Maximum call stack size exceeded");
	for (i = (uint32_t)f->type->np; i < c->nlocals; i++)
		fp[i] = 0;
	return fp + c->nslots;
}

/* Whoever asks for one instruction has said so already. */
#define SP() do { \
	if (!once) \
		J->wasm_sp = fp + f->code->nslots; \
} while (0)

/* once: do what's at pc, and that's all. It's never a jump or a call. */
static inline __attribute__((always_inline)) void
run(js *J, struct wfunc *f, uint64_t *fp, const uint32_t *pc, bool once)
{
	struct wframe *frame = NULL;
	struct winst *in;
	struct wfunc *g;
	const uint32_t *start = pc;
	uint8_t *mem;
	uint64_t size, at;
	int first = J->wasm_depth, patience = 4096;

	if (!once) {
		enter(J, f, fp);
		frame = &J->wasm->frames[J->wasm_depth++];
		frame->f = f;
		pc = f->code->ins;
	}
	/* Here also when it has come back from somewhere */
again:
	in = once ? J->wasm_inst : f->inst;
	mem = in->memory->p;
	size = in->memory->n;
	for (;;) {
		if (once && pc != start)
			return;
		switch ((enum wop)(*pc & 0xffff)) {
		case W_STOP:
			wasm_trap(J, "unreachable");
		case W_MOVE:
			fp[D] = fp[pc[1]];
			pc += 2;
			break;
		case W_K32:
			fp[D] = pc[1];
			pc += 2;
			break;
		case W_K64:
			fp[D] = pc[1] | (uint64_t)pc[2] << 32;
			pc += 3;
			break;
		case W_JUMP:
			GO(1);
			break;
		case W_JUMP_IF:
			if (GET_U32(D) != 0)
				GO(1);
			else
				pc += 2;
			break;
		case W_JUMP_NOT:
			if (GET_U32(D) == 0)
				GO(1);
			else
				pc += 2;
			break;
		case W_JUMP_TABLE: {
			uint32_t i = GET_U32(D);

			i = 2 + (i < pc[1] ? i : pc[1]);
			GO(i);
			break;
		}
		case W_BACK: {
			uint32_t from = D;
			int i;

			for (i = 0; i < f->type->nr; i++)
				fp[i] = fp[from + (uint32_t)i];
			if (--J->wasm_depth == first)
				return;
			frame = &J->wasm->frames[J->wasm_depth - 1];
			pc = frame->pc;
			fp = frame->fp;
			f = frame->f;
			goto again;
		}
		case W_CALL:
			g = in->funcs[pc[1]];
			at = D;
			frame->pc = pc + 2;
		call:
			frame->fp = fp;
			if (g->inst == NULL || has_fast(J, g)) {
				J->wasm_sp = fp + f->code->nslots;
				wasm_run(J, g, fp + at);
				pc = frame->pc;
				goto again;
			}
			fp += at;
			enter(J, g, fp);
			f = g;
			frame = &J->wasm->frames[J->wasm_depth++];
			frame->f = f;
			pc = f->code->ins;
			if (f->inst != in)
				goto again;
			/* Memory can only have changed by what was called. */
			break;
		case W_CALL_TABLE: {
			const struct wtable *t = in->tables[pc[2] & 0xffff];
			uint32_t i = GET_U32(pc[2] >> 16);

			if (i >= t->size.min)
				wasm_trap(J, TABLE_OUTSIDE);
			g = (struct wfunc *)(uintptr_t)t->v[i];
			if (g == NULL || g->type != in->m->types[pc[1]])
				wasm_trap(J, "null function or function "
				    "signature mismatch");
			at = D;
			frame->pc = pc + 3;
			goto call;
		}
		case W_SELECT:
			fp[D] = GET_U32(pc[2]) != 0 ? fp[A] : fp[B];
			pc += 3;
			break;
		case W_GLOBAL:
			fp[D] = in->globals[pc[1]]->v;
			if (in->globals[pc[1]]->type <= T_FUNC)
				wasm_keep(J, in->globals[pc[1]]->type, fp[D]);
			pc += 2;
			break;
		case W_SET_GLOBAL:
			in->globals[pc[1]]->v = fp[D];
			pc += 2;
			break;
		case W_SIZE:
			fp[D] = size / PAGE;
			pc++;
			break;
		case W_GROW:
			SP();
			fp[D] = (uint32_t)wasm_grow(J, in->memory, GET_U32(A));
			mem = in->memory->p;
			size = in->memory->n;
			pc += 2;
			break;
		case W_TABLE_GET: {
			const struct wtable *t = in->tables[pc[2]];
			uint32_t i = GET_U32(pc[1]);

			if (i >= t->size.min)
				wasm_trap(J, TABLE_OUTSIDE);
			SP();
			wasm_keep(J, t->type, t->v[i]);
			fp[D] = t->v[i];
			pc += 3;
			break;
		}
		case W_TABLE_SET: {
			struct wtable *t = in->tables[pc[2]];
			uint32_t i = GET_U32(pc[1]);

			if (i >= t->size.min)
				wasm_trap(J, TABLE_OUTSIDE);
			t->v[i] = fp[D];
			pc += 3;
			break;
		}
		case W_REF_FUNC:
			fp[D] = (uint64_t)(uintptr_t)in->funcs[pc[1]];
			pc += 2;
			break;
		case W_MEM_INIT: case W_MEM_COPY: case W_MEM_FILL:
		case W_DATA_DROP: case W_TABLE_INIT: case W_TABLE_COPY:
		case W_TABLE_FILL: case W_TABLE_GROW: case W_TABLE_SIZE:
		case W_ELEM_DROP:
			SP();
			rare(J, in, pc, fp);
			pc += 3;
			break;
#define X(n, i, from, to, e) case W_##n: { \
		C_##from a = GET_##from(pc[1]); \
		fp[D] = PUT_##to(e); \
		pc += 2; \
		break; \
	}
		W_ONE(X)
#undef X
#define X(n, i, from, to, type, fits) case W_##n: { \
		C_##from a = GET_##from(pc[1]); \
		if (!(fits)) \
			wasm_trap(J, "float unrepresentable in integer range"); \
		fp[D] = PUT_##to((type)a); \
		pc += 2; \
		break; \
	}
		W_CUT(X)
#undef X
#define X(n, i, in_, out_) case W_##n: { \
		in_ x; \
		at = (uint64_t)GET_U32(pc[1]) + pc[2]; \
		if (at + sizeof(x) > size) \
			wasm_trap(J, OUTSIDE); \
		memcpy(&x, mem + at, sizeof(x)); \
		fp[D] = (out_)x; \
		pc += 3; \
		break; \
	}
		W_LOAD(X)
#undef X
#define X(n, i, in_) case W_##n: { \
		in_ x = (in_)fp[D]; \
		at = (uint64_t)GET_U32(pc[1]) + pc[2]; \
		if (at + sizeof(x) > size) \
			wasm_trap(J, OUTSIDE); \
		memcpy(mem + at, &x, sizeof(x)); \
		pc += 3; \
		break; \
	}
		W_STORE(X)
#undef X
#define TWO(n, type, get, put, e) case W_##n: { \
		type a = get(A), b = get(B); \
		fp[D] = put(e); \
		pc += 2; \
		break; \
	}
#define X(n, i, e) TWO(n, float, GET_F32, PUT_F32, e)
		W_FBIN(X)
#undef X
#define X(n, i, e) TWO(n, double, GET_F64, PUT_F64, e)
		W_DBIN(X)
#undef X
#define X(n, i, e) TWO(n, float, GET_F32, PUT_U32, e)
		W_FCMP(X)
#undef X
#define X(n, i, e) TWO(n, double, GET_F64, PUT_U32, e)
		W_DCMP(X)
#undef X
#define WITH_K(n, type, get, put, k, e) TWO(n, type, get, put, e) \
	case W_K_##n: { \
		type a = get(pc[1]), b = (type)(k)pc[2]; \
		fp[D] = put(e); \
		pc += 3; \
		break; \
	}
#define X(n, i, e) WITH_K(n, uint32_t, GET_U32, PUT_U32, uint32_t, e)
		W_BIN32(X) W_CMP32(X)
#undef X
#define X(n, i, e) WITH_K(n, uint64_t, GET_U64, PUT_U64, int32_t, e)
		W_BIN64(X)
#undef X
#define X(n, i, e) WITH_K(n, uint64_t, GET_U64, PUT_U32, int32_t, e)
		W_CMP64(X)
#undef X
#define IFS(n, type, get, k, e) case W_IF_##n: { \
		type a = get(D), b = get(pc[1]); \
		if (e) \
			GO(2); \
		else \
			pc += 3; \
		break; \
	} \
	case W_IFK_##n: { \
		type a = get(D), b = (type)(k)pc[1]; \
		if (e) \
			GO(2); \
		else \
			pc += 3; \
		break; \
	}
#define X(n, i, e) IFS(n, uint32_t, GET_U32, uint32_t, e)
		W_CMP32(X)
#undef X
#define X(n, i, e) IFS(n, uint64_t, GET_U64, int32_t, e)
		W_CMP64(X)
#undef X
#define DIVIDE(n, type, get, k, signed_, least, op) \
	case W_##n: case W_K_##n: { \
		bool isk = (*pc & 0xffff) != W_##n; \
		type a = (type)get(isk ? pc[1] : A), b = isk ? (type)(k)pc[2] : \
		    (type)get(B); \
		if (b == 0) \
			wasm_trap(J, #op[0] == '/' ? "divide by zero" : \
			    "remainder by zero"); \
		if (signed_ && a == least && b == (type)-1) { \
			if (#op[0] == '/') \
				wasm_trap(J, "divide result unrepresentable"); \
			a = 0; \
		} \
		a = a op b; \
		fp[D] = sizeof(type) == 4 ? (uint32_t)a : (uint64_t)a; \
		pc += isk ? 3 : 2; \
		break; \
	}
		DIVIDE(DIVS32, int32_t, GET_U32, int32_t, true, INT32_MIN, /)
		DIVIDE(DIVU32, uint32_t, GET_U32, uint32_t, false, 0, /)
		DIVIDE(REMS32, int32_t, GET_U32, int32_t, true, INT32_MIN, %)
		DIVIDE(REMU32, uint32_t, GET_U32, uint32_t, false, 0, %)
		DIVIDE(DIVS64, int64_t, GET_U64, int32_t, true, INT64_MIN, /)
		DIVIDE(DIVU64, uint64_t, GET_U64, int32_t, false, 0, /)
		DIVIDE(REMS64, int64_t, GET_U64, int32_t, true, INT64_MIN, %)
		DIVIDE(REMU64, uint64_t, GET_U64, int32_t, false, 0, %)
		case W_LAST:
			break;
		}
	}
}

void
wasm_run(js *J, struct wfunc *f, uint64_t *fp)
{
	js_deep(J);
	if (f->inst == NULL) {
		wasm_host(J, f, fp);
		return;
	}
	if (!has_fast(J, f)) {
		run(J, f, fp, NULL, false);
		return;
	}
	if (J->wasm_depth + 1 >= WASM_FRAMES)
		js_fail(J, P_RANGE_ERROR, "Maximum call stack size exceeded");
	J->wasm->frames[J->wasm_depth++].f = f;
	wasm_fast_run(J, f, fp);
	J->wasm_depth--;
}

/* ---- For native code ---- */

void
wasm_step(js *J, const uint32_t *pc, uint64_t *fp, uint64_t *sp)
{
	J->wasm_sp = sp;
	run(J, NULL, fp, pc, true);
}

void
wasm_other(js *J, struct wfunc *f, uint64_t *fp)
{
	struct winst *in = J->wasm_inst;

	J->wasm_sp = fp + f->type->np;
	wasm_run(J, f, fp);
	J->wasm_inst = in;
}

void
wasm_fast_tick(js *J, uint64_t *sp)
{
	J->wasm_sp = sp;
	js_tick(J);
}

_Noreturn void
wasm_fast_trap(js *J, const char *why, uint64_t *sp)
{
	J->wasm_sp = sp;
	if (why == NULL)
		js_fail(J, P_RANGE_ERROR, "Maximum call stack size exceeded");
	wasm_trap(J, why);
}
