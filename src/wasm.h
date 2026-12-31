/* SPDX-License-Identifier: 0BSD */
#ifndef WASM_H
#define WASM_H

#include "js.h"

/* WebAssembly: programs for pages, in a compact form. wasm.c reads and checks
 * them, and translates their functions into something that's quicker to run;
 * wasmrun.c does that, and jswasm.c is what scripts see of it. */

enum { T_NONE, T_BLOCK = 0x40, T_EXTERN = 0x6f, T_FUNC = 0x70, T_F64 = 0x7c,
	T_F32, T_I64, T_I32 };
enum { K_FUNC, K_TABLE, K_MEMORY, K_GLOBAL };
enum { PAGE = 65536, MOST_PAGES = 65536 };

struct wsig {				/* two that are alike are the same */
	int np, nr;
	uint8_t *t;			/* what goes in, and what comes out */
	struct wsig *next;
};

struct wlimits { uint32_t min, max; bool ends; };

/* Something that's worked out when the module gets going */
struct wexpr { const uint8_t *from, *end; };

struct wimport {
	char *module, *name;
	size_t nmodule, nname;
	uint8_t kind;
	uint32_t at;			/* among those of its kind */
};
struct wexport { char *name; size_t nname; uint8_t kind; uint32_t at; };
struct wtable_type { uint8_t type; struct wlimits size; struct wexpr first; };
struct wglobal_type { uint8_t type; bool mut; struct wexpr first; };
enum { PART_ACTIVE, PART_PASSIVE, PART_DECLARED };
struct welem {
	uint8_t mode, type;
	uint32_t table, n;
	struct wexpr at;
	uint32_t *funcs;		/* or: */
	struct wexpr *items;
};
struct wdata {
	uint8_t mode;
	struct wexpr at;
	const uint8_t *p;
	uint32_t n;
};
struct wcustom { char *name; size_t nname; const uint8_t *p; size_t n; };

struct wcode {				/* a function, translated */
	uint32_t *ins;
	uint32_t n, nslots, nlocals;	/* slots of the locals */
	const void *native;		/* or NULL: see wasmfast.c */
	uint32_t calls;
	bool loops, dull;		/* dull: it stays interpreted */
};

struct wbody {
	const uint8_t *from, *end;
	struct wcode *code;		/* or NULL: not used yet */
};

struct wmodule {
	uint8_t *bytes;
	size_t n;
	struct wsig **types;
	struct wsig **funcs;		/* those from outside come first */
	struct wtable_type *tables;
	struct wglobal_type *globals;
	struct wlimits memory;
	struct wimport *imports;
	struct wexport *exports;
	struct welem *elems;
	struct wdata *datas;
	struct wbody *bodies;
	struct wcustom *customs;
	uint8_t *named;			/* functions that ref.func can have */
	uint32_t ntypes, nfuncs, ntables, nglobals, nimports, nexports, nelems,
	    ndatas, nbodies, ncustoms;
	uint32_t outer_funcs, outer_tables, outer_globals;
	bool has_memory, outer_memory, has_start, counted, fast;
	uint32_t start;
};

/* NULL if it's no good; *why says so then, to be freed. The bytes are copied. */
struct wmodule *wasm_read(const uint8_t *p, size_t n, char **why);
void wasm_free(struct wmodule *m);
struct wcode *wasm_code(struct wmodule *m, uint32_t func);
/* Numbers of up to 32 or 64 bits, for those that go through it again */
uint64_t wasm_leb(const uint8_t **p, bool sign);

/* ---- The translated instructions ----
 * Each function has slots with 64 bits: first its locals, then what's on the
 * stack. The first word of an instruction is its number, with a slot in the
 * upper half (d, mostly where the result goes). Then come two slots (a, b), or a
 * slot and a number (k). */

/* name, number in the module, what it does with a and b */
#define W_BIN32(X) \
	X(ADD32, 0x6a, a + b) X(SUB32, 0x6b, a - b) X(MUL32, 0x6c, a * b) \
	X(AND32, 0x71, a & b) X(OR32, 0x72, a | b) X(XOR32, 0x73, a ^ b) \
	X(SHL32, 0x74, a << (b & 31)) \
	X(SAR32, 0x75, (uint32_t)((int32_t)a >> (b & 31))) \
	X(SHR32, 0x76, a >> (b & 31)) \
	X(ROL32, 0x77, a << (b & 31) | a >> (-b & 31)) \
	X(ROR32, 0x78, a >> (b & 31) | a << (-b & 31))
#define W_BIN64(X) \
	X(ADD64, 0x7c, a + b) X(SUB64, 0x7d, a - b) X(MUL64, 0x7e, a * b) \
	X(AND64, 0x83, a & b) X(OR64, 0x84, a | b) X(XOR64, 0x85, a ^ b) \
	X(SHL64, 0x86, a << (b & 63)) \
	X(SAR64, 0x87, (uint64_t)((int64_t)a >> (b & 63))) \
	X(SHR64, 0x88, a >> (b & 63)) \
	X(ROL64, 0x89, a << (b & 63) | a >> (-b & 63)) \
	X(ROR64, 0x8a, a >> (b & 63) | a << (-b & 63))
/* These can be zero, or too large. */
#define W_DIV(X) \
	X(DIVS32, 0x6d) X(DIVU32, 0x6e) X(REMS32, 0x6f) X(REMU32, 0x70) \
	X(DIVS64, 0x7f) X(DIVU64, 0x80) X(REMS64, 0x81) X(REMU64, 0x82)
/* In pairs: the one after it is the opposite. */
#define W_CMP32(X) \
	X(EQ32, 0x46, a == b) X(NE32, 0x47, a != b) \
	X(LTS32, 0x48, (int32_t)a < (int32_t)b) \
	X(GES32, 0x4e, (int32_t)a >= (int32_t)b) \
	X(LTU32, 0x49, a < b) X(GEU32, 0x4f, a >= b) \
	X(GTS32, 0x4a, (int32_t)a > (int32_t)b) \
	X(LES32, 0x4c, (int32_t)a <= (int32_t)b) \
	X(GTU32, 0x4b, a > b) X(LEU32, 0x4d, a <= b)
#define W_CMP64(X) \
	X(EQ64, 0x51, a == b) X(NE64, 0x52, a != b) \
	X(LTS64, 0x53, (int64_t)a < (int64_t)b) \
	X(GES64, 0x59, (int64_t)a >= (int64_t)b) \
	X(LTU64, 0x54, a < b) X(GEU64, 0x5a, a >= b) \
	X(GTS64, 0x55, (int64_t)a > (int64_t)b) \
	X(LES64, 0x57, (int64_t)a <= (int64_t)b) \
	X(GTU64, 0x56, a > b) X(LEU64, 0x58, a <= b)
#define W_FCMP(X) \
	X(EQF, 0x5b, a == b) X(NEF, 0x5c, a != b) X(LTF, 0x5d, a < b) \
	X(GTF, 0x5e, a > b) X(LEF, 0x5f, a <= b) X(GEF, 0x60, a >= b)
#define W_DCMP(X) \
	X(EQD, 0x61, a == b) X(NED, 0x62, a != b) X(LTD, 0x63, a < b) \
	X(GTD, 0x64, a > b) X(LED, 0x65, a <= b) X(GED, 0x66, a >= b)
#define W_FBIN(X) \
	X(ADDF, 0x92, a + b) X(SUBF, 0x93, a - b) X(MULF, 0x94, a * b) \
	X(DIVF, 0x95, a / b) X(MINF, 0x96, least_f(a, b)) \
	X(MAXF, 0x97, most_f(a, b)) X(SIGNF, 0x98, copysignf(a, b))
#define W_DBIN(X) \
	X(ADDD, 0xa0, a + b) X(SUBD, 0xa1, a - b) X(MULD, 0xa2, a * b) \
	X(DIVD, 0xa3, a / b) X(MIND, 0xa4, least_d(a, b)) \
	X(MAXD, 0xa5, most_d(a, b)) X(SIGND, 0xa6, copysign(a, b))
/* name, number, from, to, what it does with a */
#define W_ONE(X) \
	X(EQZ64, 0x50, U64, U32, a == 0) \
	X(CLZ32, 0x67, U32, U32, a == 0 ? 32 : __builtin_clz(a)) \
	X(CTZ32, 0x68, U32, U32, a == 0 ? 32 : __builtin_ctz(a)) \
	X(POP32, 0x69, U32, U32, __builtin_popcount(a)) \
	X(CLZ64, 0x79, U64, U64, a == 0 ? 64 : __builtin_clzll(a)) \
	X(CTZ64, 0x7a, U64, U64, a == 0 ? 64 : __builtin_ctzll(a)) \
	X(POP64, 0x7b, U64, U64, __builtin_popcountll(a)) \
	X(ABSF, 0x8b, B32, B32, a & 0x7fffffff) \
	X(NEGF, 0x8c, B32, B32, a ^ 0x80000000) \
	X(CEILF, 0x8d, F32, F32, ceilf(a)) \
	X(FLOORF, 0x8e, F32, F32, floorf(a)) \
	X(TRUNCF, 0x8f, F32, F32, truncf(a)) \
	X(NEARF, 0x90, F32, F32, nearbyintf(a)) \
	X(SQRTF, 0x91, F32, F32, sqrtf(a)) \
	X(ABSD, 0x99, B64, B64, a & ~(1ULL << 63)) \
	X(NEGD, 0x9a, B64, B64, a ^ 1ULL << 63) \
	X(CEILD, 0x9b, F64, F64, ceil(a)) \
	X(FLOORD, 0x9c, F64, F64, floor(a)) \
	X(TRUNCD, 0x9d, F64, F64, trunc(a)) \
	X(NEARD, 0x9e, F64, F64, nearbyint(a)) \
	X(SQRTD, 0x9f, F64, F64, sqrt(a)) \
	X(WRAP, 0xa7, U64, U32, a) \
	X(LONGS, 0xac, U32, U64, (uint64_t)(int32_t)a) \
	X(LONGU, 0xad, U32, U64, a) \
	X(F_S32, 0xb2, U32, F32, (float)(int32_t)a) \
	X(F_U32, 0xb3, U32, F32, (float)a) \
	X(F_S64, 0xb4, U64, F32, (float)(int64_t)a) \
	X(F_U64, 0xb5, U64, F32, (float)a) \
	X(F_D, 0xb6, F64, F32, (float)a) \
	X(D_S32, 0xb7, U32, F64, (double)(int32_t)a) \
	X(D_U32, 0xb8, U32, F64, (double)a) \
	X(D_S64, 0xb9, U64, F64, (double)(int64_t)a) \
	X(D_U64, 0xba, U64, F64, (double)a) \
	X(D_F, 0xbb, F32, F64, (double)a) \
	X(S8_32, 0xc0, U32, U32, (uint32_t)(int8_t)a) \
	X(S16_32, 0xc1, U32, U32, (uint32_t)(int16_t)a) \
	X(S8_64, 0xc2, U64, U64, (uint64_t)(int8_t)a) \
	X(S16_64, 0xc3, U64, U64, (uint64_t)(int16_t)a) \
	X(S32_64, 0xc4, U64, U64, (uint64_t)(int32_t)a) \
	X(SAT_F_S32, 0x100, F32, U32, (uint32_t)sat_s32((double)a)) \
	X(SAT_F_U32, 0x101, F32, U32, sat_u32((double)a)) \
	X(SAT_D_S32, 0x102, F64, U32, (uint32_t)sat_s32(a)) \
	X(SAT_D_U32, 0x103, F64, U32, sat_u32(a)) \
	X(SAT_F_S64, 0x104, F32, U64, (uint64_t)sat_s64((double)a)) \
	X(SAT_F_U64, 0x105, F32, U64, sat_u64((double)a)) \
	X(SAT_D_S64, 0x106, F64, U64, (uint64_t)sat_s64(a)) \
	X(SAT_D_U64, 0x107, F64, U64, sat_u64(a))
/* name, number, from, to, the least and the most, which don't fit anymore */
#define W_CUT(X) \
	X(S32_F, 0xa8, F32, U32, int32_t, a >= -2147483648.0f && a < \
	    2147483648.0f) \
	X(U32_F, 0xa9, F32, U32, uint32_t, a > -1.0f && a < 4294967296.0f) \
	X(S32_D, 0xaa, F64, U32, int32_t, a > -2147483649.0 && a < \
	    2147483648.0) \
	X(U32_D, 0xab, F64, U32, uint32_t, a > -1.0 && a < 4294967296.0) \
	X(S64_F, 0xae, F32, U64, int64_t, a >= -9223372036854775808.0f && a < \
	    9223372036854775808.0f) \
	X(U64_F, 0xaf, F32, U64, uint64_t, a > -1.0f && a < \
	    18446744073709551616.0f) \
	X(S64_D, 0xb0, F64, U64, int64_t, a >= -9223372036854775808.0 && a < \
	    9223372036854775808.0) \
	X(U64_D, 0xb1, F64, U64, uint64_t, a > -1.0 && a < \
	    18446744073709551616.0)
/* name, number, what's in memory, what it becomes */
#define W_LOAD(X) \
	X(LOAD32, 0x28, uint32_t, uint32_t) X(LOAD64, 0x29, uint64_t, uint64_t) \
	X(LOAD8S32, 0x2c, int8_t, uint32_t) \
	X(LOAD8U32, 0x2d, uint8_t, uint32_t) \
	X(LOAD16S32, 0x2e, int16_t, uint32_t) \
	X(LOAD16U32, 0x2f, uint16_t, uint32_t) \
	X(LOAD8S64, 0x30, int8_t, uint64_t) \
	X(LOAD16S64, 0x32, int16_t, uint64_t) \
	X(LOAD32S64, 0x34, int32_t, uint64_t)
#define W_STORE(X) \
	X(STORE32, 0x36, uint32_t) X(STORE64, 0x37, uint64_t) \
	X(STORE8, 0x3a, uint8_t) X(STORE16, 0x3b, uint16_t)

enum wop {
	W_STOP,				/* unreachable */
	W_MOVE,				/* d = a */
	W_K32,				/* d = k */
	W_K64,				/* d = two words */
	W_JUMP,				/* how far, from here on */
	W_JUMP_IF, W_JUMP_NOT,		/* d, how far */
	W_JUMP_TABLE,			/* d, how many, how far for each */
	W_BACK,				/* d: the first slot of the result */
	W_CALL,				/* d: where the values are; which one */
	W_CALL_TABLE,			/* d, type, table and slot */
	W_SELECT,			/* d, a and b, c */
	W_GLOBAL, W_SET_GLOBAL,		/* d, which one */
	W_SIZE,				/* d */
	W_GROW,				/* d, a */
	W_TABLE_GET, W_TABLE_SET,	/* d, a, table */
	W_REF_FUNC,			/* d, which one */
	/* These have their values from slot d on. */
	W_MEM_INIT, W_MEM_COPY, W_MEM_FILL, W_DATA_DROP, W_TABLE_INIT,
	W_TABLE_COPY, W_TABLE_FILL, W_TABLE_GROW, W_TABLE_SIZE, W_ELEM_DROP,
#define X(n, ...) W_##n,
	W_ONE(X) W_CUT(X) W_LOAD(X) W_STORE(X) W_FBIN(X) W_DBIN(X) W_FCMP(X)
	W_DCMP(X)
	W_FIRST_PAIR,
	W_BEFORE_PAIR = W_FIRST_PAIR - 1,
	W_BIN32(X) W_BIN64(X) W_DIV(X) W_CMP32(X) W_CMP64(X)
#undef X
	/* The same with a number for b, which gets its sign */
#define X(n, ...) W_K_##n,
	W_FIRST_K,
	W_BEFORE_K = W_FIRST_K - 1,
	W_BIN32(X) W_BIN64(X) W_DIV(X) W_CMP32(X) W_CMP64(X)
#undef X
	/* Jumps if it's so: d is a; b or a number; how far */
#define X(n, ...) W_IF_##n,
	W_FIRST_IF,
	W_BEFORE_IF = W_FIRST_IF - 1,
	W_CMP32(X) W_CMP64(X)
#undef X
#define X(n, ...) W_IFK_##n,
	W_FIRST_IFK,
	W_BEFORE_IFK = W_FIRST_IFK - 1,
	W_CMP32(X) W_CMP64(X)
#undef X
	W_LAST,
	W_TO_K = W_FIRST_K - W_FIRST_PAIR,
	W_TO_IFK = W_FIRST_IFK - W_FIRST_IF,
};

/* ---- What's running ---- */

struct winst;

struct wfunc {
	const struct wsig *type;
	struct winst *inst;		/* or NULL: it's a script's */
	struct js_obj *owner;		/* the instance it came with */
	uint32_t at;
	struct wcode *code;
	const void *native;		/* what native code calls for it */
	jsv call, js;			/* the script's; what scripts see of
					 * this one, or 0 */
};

struct wmem {
	uint8_t *p;
	size_t n;
	struct wlimits size;		/* min: now */
	struct js_bytes *buffer;	/* or NULL */
	struct js_obj *o;
};
struct wtable {
	uint8_t type;
	uint64_t *v;			/* a struct wfunc *, or a value */
	uint32_t room;
	struct wlimits size;
	struct js_obj *o;
};
struct wglobal { uint8_t type; bool mut; uint64_t v; struct js_obj *o; };

struct winst {
	struct wmodule *m;
	struct wfunc **funcs, *own;
	struct wtable **tables;
	struct wglobal **globals;
	struct wmem *memory, none;	/* none: if it has none */
	uint8_t *dropped;		/* datas, then elems */
	struct js_obj *o;
};

struct wframe { const uint32_t *pc; uint64_t *fp; struct wfunc *f; };

struct wasm {				/* for all of a page */
	uint64_t *stack, *end;
	struct wframe *frames;
	struct js_arr *keep;		/* what's only in slots; see wasm_keep */
	struct js_obj *protos[3];	/* of errors: CompileError, LinkError and
					 * RuntimeError */
};
enum { WASM_FRAMES = 30000, WASM_STACK = 1 << 20 };

/* Its values are at fp, and that's where its results go. */
void wasm_run(js *J, struct wfunc *f, uint64_t *fp);
_Noreturn void wasm_trap(js *J, const char *why);
int64_t wasm_grow(js *J, struct wmem *m, uint32_t by);	/* or -1 */
int64_t wasm_table_grow(js *J, struct wtable *t, uint32_t by, uint64_t v);
void wasm_table_init(js *J, struct winst *in, struct wtable *t,
    const struct welem *e, uint32_t to, uint32_t from, uint32_t n);
void wasm_mem_init(js *J, struct wmem *m, const struct wdata *d, uint32_t to,
    uint32_t from, uint32_t n);
uint64_t wasm_expr(struct winst *in, const struct wexpr *e);
/* A script's function, with values from slots, and its results back there */
void wasm_host(js *J, struct wfunc *f, uint64_t *fp);
void wasm_keep(js *J, uint8_t type, uint64_t v);
void wasm_install(js *J, struct js_obj *to);

/* ---- As native code (wasmfast.c) ----
 * wasm_fast() says whether there's some for this function now, and makes it if
 * it's worth it. _none: what stands for a function that has none. */
bool wasm_fast(struct wfunc *f);
void wasm_fast_run(js *J, struct wfunc *f, uint64_t *fp);
const void *wasm_fast_none(void);
void wasm_fast_drop(struct wmodule *m);
void wasm_fast_room(uint8_t *here, uint8_t *there, size_t n);
/* What that code calls. sp: where its slots end */
void wasm_step(js *J, const uint32_t *pc, uint64_t *fp, uint64_t *sp);
void wasm_other(js *J, struct wfunc *f, uint64_t *fp);
void wasm_fast_tick(js *J, uint64_t *sp);
_Noreturn void wasm_fast_trap(js *J, const char *why, uint64_t *sp);

#endif
