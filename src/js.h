/* SPDX-License-Identifier: 0BSD */
/* JavaScript: an engine of its own, along the lines of ECMA-262.
 *
 * Errors in scripts jump (longjmp) to whoever wanted to know, so what's called
 * here doesn't have to be checked. That means that memory from xmalloc must not
 * be held while calling something that can fail; what the engine gives out is
 * collected by itself. What's on C's stack counts as used. */
#ifndef JS_H
#define JS_H

#include <math.h>
#include <setjmp.h>
#include <string.h>

#include "base.h"

/* ---- Values ---- */

/* A number is itself; everything else hides in the numbers that aren't one. */
typedef uint64_t jsv;

#define JS_TAG(v) ((unsigned)((v) >> 48))
enum {
	JT_WORD = 0xfff9, JT_STR, JT_SYM, JT_BIG, JT_OBJ, JT_CELL,
};
#define JS_MAKE(tag, low) ((jsv)(tag) << 48 | (jsv)(low))
#define JS_UNDEF JS_MAKE(JT_WORD, 0)
#define JS_NULL JS_MAKE(JT_WORD, 1)
#define JS_FALSE JS_MAKE(JT_WORD, 2)
#define JS_TRUE JS_MAKE(JT_WORD, 3)
#define JS_HOLE JS_MAKE(JT_WORD, 4)	/* nothing there: never seen by scripts */
#define JS_NAN ((jsv)0x7ff8000000000000)

typedef struct js js;

/* All that's collected starts with this. */
enum cell_kind {
	CELL_FREE, CELL_STR, CELL_SYM, CELL_BIG, CELL_OBJ, CELL_SHAPE,
	CELL_TABLE, CELL_BOX, CELL_PAIR, CELL_CODE, CELL_SOURCE, CELL_BYTES,
	CELL_VALUES,
};
struct cell {
	uint8_t kind, mark, flags, more;
	uint32_t len;
};

enum { STR_ROPE = 1, STR_OUTSIDE = 2, STR_ATOM = 4 };

/* Text in units of 8 bits (up to U+00FF) or 16 */
struct js_str {
	struct cell c;			/* more: it's wide; len: units */
	uint32_t hash;
	uint32_t word;			/* of an atom: see jsint.h */
	union {
		uint8_t *p8;
		uint16_t *p16;
		struct js_str *left;
	};
	union {
		struct js_str *right;
		uint8_t room[8];
	};
};

struct js_sym {
	struct cell c;			/* more: private, #name */
	jsv text;			/* or undefined */
	jsv registered;			/* Symbol.for's key, or undefined */
};

struct js_box { struct cell c; jsv v; };
struct js_pair { struct cell c; jsv get, set; };
struct js_values { struct cell c; jsv v[]; };	/* len of them */

/* ---- Objects ---- */

enum { PW = 1, PE = 2, PC = 4, PG = 8 };	/* writable, enumerable,
						 * configurable, a getter */
struct js_prop { jsv key; uint32_t flags; };

struct js_table {			/* shared by shapes that follow */
	struct cell c;
	struct js_prop *p;
	uint32_t n, room;
	uint32_t *hash, hash_size;	/* positions + 1, or NULL if short */
	uint32_t dead;
};

struct js_obj;
struct js_shape {
	struct cell c;			/* more: only one object has it */
	struct js_obj *proto;
	struct js_table *t;
	uint32_t n;			/* as many of the table are its own */
	uint32_t nkids, kids_room;
	struct js_shape **kids;		/* with one more property: a list of
					 * up to KIDS_LIST, or a hash table */
	jsv kid_key;			/* what it has more than its parent */
	uint32_t kid_flags;
};

enum obj_class {
	OBJ_PLAIN, OBJ_ARRAY, OBJ_FN, OBJ_ERROR, OBJ_BOOL, OBJ_NUM, OBJ_STR,
	OBJ_SYM, OBJ_BIG, OBJ_DATE, OBJ_REGEXP, OBJ_ARGS, OBJ_MAP, OBJ_SET,
	OBJ_WEAKMAP, OBJ_WEAKSET, OBJ_WEAKREF, OBJ_ITER, OBJ_GEN, OBJ_PROMISE,
	OBJ_PROXY, OBJ_BUFFER, OBJ_TYPED, OBJ_VIEW, OBJ_MODULE, OBJ_HOST,
};
enum {
	OBJ_FIXED = 1,		/* nothing can be added */
	OBJ_IS_PROTO = 2, OBJ_LAZY = 4, OBJ_CALLS = 8, OBJ_BUILDS = 16,
	OBJ_NUMBERED = 32,	/* it has numbers among its properties */
	OBJ_ODD = 64,		/* getting and setting is special */
	OBJ_LENGTH_FIXED = 128,	/* of an array */
};

struct js_obj {
	struct cell c;			/* more: obj_class; len: slots' room */
	struct js_shape *shape;
	jsv *slot;
	struct js_shape *child;		/* of new objects with it as their
					 * prototype, or NULL */
	jsv room[4];			/* the first slots of a plain one */
};
#define OBJ_HEAD struct cell c; struct js_shape *shape; jsv *slot; \
	struct js_shape *child

struct js_arr {				/* also arguments */
	OBJ_HEAD;
	jsv *v;
	uint32_t n, room;		/* what's there; holes are JS_HOLE */
	uint32_t length;
};

typedef jsv (*js_native)(js *J, jsv self, int n, jsv *a);

struct js_fn {
	OBJ_HEAD;
	struct js_code *code;		/* or NULL */
	js_native native;
	struct js_box **up;		/* what it sees of the outside */
	struct js_obj *home;		/* whose method it is, for super */
	struct js_fn *fields;		/* sets up what a class has */
	jsv name;
	jsv data;			/* for natives; bound: js_values */
	uint16_t args;
	uint8_t bound, derived, is_class, magic;
	uint8_t quick;			/* see enum in jsint.h */
};

/* Most keep what they see of the outside right behind them. */
static inline struct js_box **
js_fn_own(struct js_fn *f)
{
	return (struct js_box **)(void *)(f + 1);
}

struct js_wrap { OBJ_HEAD; jsv v; double t; };	/* of a primitive, a Date */

struct js_entry { jsv key, value; uint32_t next, seq; };	/* seq: goes up */
struct js_map {				/* and Set, and the weak ones */
	OBJ_HEAD;
	struct js_entry *e;		/* in order; key JS_HOLE: deleted */
	uint32_t n, room, live, seq;
	uint32_t *hash, hash_size;
	struct js_map *next_weak;
};

struct js_iter {			/* also a namespace */
	OBJ_HEAD;
	jsv of, extra;
	uint32_t at, seq;
	int kind, what;
	bool busy;
};

struct js_gen {
	OBJ_HEAD;
	struct js_fn *fn;
	jsv *reg;
	int nreg;
	uint32_t pc;
	jsv self;
	enum { GEN_NEW, GEN_YIELD, GEN_AWAIT, GEN_RUNS, GEN_DONE } state;
	bool async;
	int how;			/* what it's resumed with */
	jsv promise;			/* an async function's */
	struct js_arr *queue;		/* of an async generator: how, value,
					 * promise */
	bool draining;
};

struct js_promise {
	OBJ_HEAD;
	int state;			/* 0 waits, 1 done, 2 failed */
	bool handled;
	jsv value;
	jsv *then;			/* threes: done, failed, and what's
					 * settled by them */
	int nthen, then_room;
};

struct js_proxy { OBJ_HEAD; jsv target, handler; };

struct js_bytes {			/* an ArrayBuffer */
	OBJ_HEAD;
	uint8_t *p;
	size_t n;
	struct js_obj *lent;		/* or NULL: whose memory it really is */
};
enum typed { TY_I8, TY_U8, TY_U8C, TY_I16, TY_U16, TY_I32, TY_U32, TY_F32,
	TY_F64, TY_I64, TY_U64 };
struct js_typed {
	OBJ_HEAD;
	struct js_bytes *buf;
	enum typed type;
	size_t at, n;			/* n: how many; bytes for a view */
};

/* What a page is made of, for scripts: the engine only passes it on. */
struct js_host_class {
	const char *name;
	/* JS_HOLE: there's nothing special with that key */
	jsv (*get)(js *J, struct js_obj *o, jsv key);
	/* False: treat it like any other */
	bool (*set)(js *J, struct js_obj *o, jsv key, jsv v);
	bool (*del)(js *J, struct js_obj *o, jsv key);
	void (*keys)(js *J, struct js_obj *o, struct js_arr *to);
	void (*mark)(js *J, struct js_obj *o);
	void (*gone)(js *J, struct js_obj *o);
};
struct js_host {
	OBJ_HEAD;
	const struct js_host_class *cls;
	void *p;
	jsv v;				/* kept for it */
};

/* ---- Compiled functions ---- */

struct js_source {
	struct cell c;
	char *text;			/* UTF-8 */
	size_t n;
	char *name;			/* an address */
	int line;			/* that it begins at */
	bool module;
	uint32_t *lines;		/* where they begin, or NULL */
	int nlines;
};

struct js_cache {
	struct js_shape *shape, *next;	/* next: after adding it */
	struct js_obj *holder;		/* or NULL: the object itself */
	/* The shape once more, for a single look: it's simply there in the
	 * object itself (own), or in what it inherits from. Or NULL.
	 * When setting, from: it gets one more. */
	struct js_shape *own, *from;
	uint32_t slot, age;
	uint32_t flags;
};

struct js_catch { uint32_t from, to, at; int depth; };
struct js_up { bool local; uint16_t pad; int index; };
struct js_pos { uint32_t ins, pos; };

struct js_code {
	struct cell c;
	uint32_t *ins;
	int nins;
	jsv *consts;
	int nconsts;
	struct js_cache *cache;
	int ncaches;
	struct js_catch *catches;
	int ncatches;
	struct js_up *up;
	int nup;
	struct js_pos *pos;
	int npos;
	int nparams, nlocals, nstack, length;
	int args_slot, rest_slot;	/* or -1 */
	jsv name;
	struct js_source *source;
	uint32_t from, to;		/* in the source */
	bool strict, arrow, generator, async, is_class, derived, method;
	/* While ins is NULL: it hasn't run yet, and is only compiled when it
	 * does. consts has the names of what's in up, and open is where its
	 * parameters begin. */
	bool own_name;
	uint32_t open;

	/* For jsfast.c */
	uint8_t *seen;			/* by instruction: what was unusual */
	uint32_t heat;			/* calls and rounds of loops */
	int tries;			/* it was wrong about it */
	bool dull, hopeless;		/* takes nothing for granted; can't be
					 * done */
	struct js_fast *fast, *fast_all;
	const void *start, *call;	/* where it begins, or NULL; for simple
					 * calls */
};

struct js_module {
	char *url;
	struct js_source *source;
	struct js_code *code;
	struct js_fn *fn;		/* has all its variables, as boxes */
	struct js_gen *gen;
	jsv space;			/* what import * gives */
	jsv promise;			/* that all of it has run, or undefined */
	jsv ran;			/* that only this has run */
	jsv error, meta;
	enum { MOD_WAITS, MOD_HERE, MOD_LINKED, MOD_RUNS, MOD_DONE,
	    MOD_FAILED } state;
	uint8_t *fresh;			/* which ones begin without a value */
	struct mod_import { jsv from, name; int up; struct js_module *m; }
	    *imports;
	int nimports;
	/* from -1: its own; name JS_HOLE: all of them */
	struct mod_export { jsv as, name; int up; int from; } *exports;
	int nexports;
	jsv *asks;
	struct js_module **asked;
	int nasks;
	struct js_module *next;
	void *host;
	bool seen, inside, started;	/* inside: of a page, without a name */
};

/* ---- The engine ---- */

enum { JS_DEEPEST = 10000 };	/* calls within calls */

struct js_trap {
	jmp_buf jump;
	struct js_trap *outer;
	struct js_frame *frame;
	jsv *sp;
	int depth;
	uint64_t *wasm_sp;
	int wasm_depth;
};

struct js_frame {
	struct js_frame *outer;
	struct js_fn *fn;
	struct js_code *code;
	const uint32_t *pc;		/* what runs now */
	jsv *reg, *sp, *top, *was;	/* top: the end of its stack; was: what
					 * J->sp was before */
	jsv self, target;		/* target: new.target */
	struct js_gen *gen;
	bool entry, makes;		/* called from C; by new */
};

/* Names that the engine itself needs */
#define JS_NAMES(N) \
	N(length) N(prototype) N(constructor) N(name) N(message) N(stack) \
	N(toString) N(valueOf) N(value) N(done) N(next) N(get) N(set) \
	N(writable) N(enumerable) N(configurable) N(arguments) N(index) \
	N(input) N(groups) N(lastIndex) N(raw) N(then) N(cause) N(errors) \
	N(toJSON) N(join) N(callee) N(proxy) N(revoke) N(has) N(add) \
	N(apply) N(construct) N(deleteProperty) N(ownKeys) N(exec) N(flags) \
	N(defineProperty) N(getOwnPropertyDescriptor) N(getPrototypeOf) \
	N(setPrototypeOf) N(isExtensible) N(preventExtensions) N(size) \
	N(keys) N(source) N(global) N(ignoreCase) N(multiline) N(sticky) \
	N(unicode) N(dotAll) N(hasIndices) N(status) N(reason) N(resolve) \
	N(promise) N(reject) N(indices) N(description) N(url) N(meta) \
	N(async) N(of) N(let) N(from) N(as) N(target) N(eval) N(call) \
	N(bind) N(at) N(join_) N(number) N(string) N(object) N(boolean) \
	N(undefined) N(symbol) N(bigint)
#define JS_SYMBOLS(N) \
	N(iterator) N(asyncIterator) N(hasInstance) N(toPrimitive) \
	N(toStringTag) N(species) N(isConcatSpreadable) N(unscopables) \
	N(match) N(matchAll) N(replace) N(search) N(split)

enum { N_return_, N_throw_, N_default_, N_empty,
#define N(x) N_##x,
	JS_NAMES(N)
#undef N
	N_COUNT };
enum {
#define N(x) S_##x,
	JS_SYMBOLS(N)
#undef N
	S_COUNT };

enum proto {
	P_OBJECT, P_FUNCTION, P_ARRAY, P_STRING, P_NUMBER, P_BOOLEAN,
	P_SYMBOL, P_BIGINT, P_ERROR, P_TYPE_ERROR, P_RANGE_ERROR,
	P_SYNTAX_ERROR, P_REFERENCE_ERROR, P_EVAL_ERROR, P_URI_ERROR,
	P_AGGREGATE_ERROR, P_DATE, P_REGEXP, P_MAP, P_SET, P_WEAKMAP,
	P_WEAKSET, P_WEAKREF, P_ITERATOR, P_ARRAY_ITER, P_MAP_ITER,
	P_SET_ITER, P_STRING_ITER, P_REGEXP_ITER, P_GENERATOR, P_GEN_FN,
	P_ASYNC_ITERATOR, P_ASYNC_GEN, P_ASYNC_GEN_FN, P_ASYNC_FN, P_PROMISE,
	P_BUFFER, P_TYPED, P_TYPED_FIRST, P_VIEW = P_TYPED_FIRST + 11,
	P_ITER_HELPER, P_WRAP_ITER, P_PROXY, P_COUNT
};

struct js {
	/* Memory */
	struct heap_block *blocks[17];
	struct heap_block *unswept[17];	/* see js_collect() */
	size_t nunswept, nfull;		/* so many: nfull are in both */
	struct js_shape **parents;	/* of others, while it collects */
	size_t nparents, parents_room;
	struct cell *fresh[17], *fresh_end[17];	/* never used yet */
	struct heap_block *empty;	/* for any size */
	char *region, *region_end;	/* of what becomes blocks */
	char **regions;
	int nregions, regions_room;
	size_t step;			/* collect after so much more */
	size_t left;			/* so much was left the last time */
	struct cell *free[17];
	struct heap_block **block_set;
	uint32_t block_set_size, nblocks;
	size_t used, limit, most;	/* bytes; when to collect; the end */
	struct cell **gray;
	size_t ngray, gray_room;
	struct markers *markers;	/* threads that help with that */
	const char *c_stack;		/* where C's stack begins */
	size_t c_most;
	struct js_map *weak;
	bool collecting;
	void (*mark)(js *J);		/* what the page keeps */

	uint64_t *atoms;		/* see ATOM_IS(); 0: none, 1: gone */
	uint32_t natoms, atoms_size;
	jsv names[N_COUNT], syms[S_COUNT];
	jsv letters[256];		/* strings of one unit */
	jsv pairs[128][128];		/* names of two, or 0 */
	struct js_shape *args_shape[2];	/* of arguments */
	struct js_shape *result_shape;	/* of { value, done } */
	jsv words[80];
	jsv keep[32];			/* the last large js_bytes */
	int keep_at;
	struct js_obj *protos[P_COUNT];
	struct js_shape *no_proto;
	uint32_t age;			/* goes up when a prototype changes */
	/* Ways that were found for any place in the scripts: some see objects
	 * of many shapes. Holder: see struct js_cache. None: it isn't there */
#define JS_WAYS 14
	struct js_way {
		struct js_shape *shape;
		jsv key;
		struct js_obj *holder;
		uint32_t slot, age;
		bool none, getter;
	} ways[1 << JS_WAYS];

	struct js_obj *global;
	struct js_obj *lexical;		/* let and const outside functions */
	jsv eval_fn, direct_fn;		/* the latter is for eval() */
	jsv eval_out;			/* what an eval outside sees */
	jsv throw_type_error, array_values, promise_ctor, array_ctor;
	jsv iter_next[4];
	jsv regexp_exec;
	jsv registry;			/* Symbol.for */
	jsv regexps;			/* those that are compiled */
	struct js_arr *re_names;
	jsv regexp_ctor;
	void *re_stack;
	size_t re_room;

	/* Running */
	jsv *stack, *stack_end, *sp;
	jsv *stack_most;		/* where calls end */
	struct js_frame *frame, *pool;	/* pool: room for all of them */
	int depth;
	struct js_trap *trap;
	jsv error;
	bool fatal;			/* can't be caught by the script */
	uint32_t ticks;
	int64_t until;			/* when it has taken too long */
	jsv target;			/* new.target for natives */
	struct js_fn *callee;		/* the native that runs */

	/* What comes after a script */
	struct js_job { void (*run)(js *J, jsv *v); jsv v[5]; } *jobs;
	int njobs, job_at, jobs_room;
	jsv *lost;			/* promises that failed unheard */
	int nlost, lost_room;
	struct js_module *modules;

	/* WebAssembly (wasm.h): its values end at wasm_sp, and so many of its
	 * functions are running */
	struct wasm *wasm;
	uint64_t *wasm_sp;
	int wasm_depth;
	/* For its native code: what it belongs to, and how far down the stack
	 * of C, and up the one of values, it can go */
	struct winst *wasm_inst;
	const char *wasm_low;
	uint64_t *wasm_high;
	void (*wasm_mark)(js *J), (*wasm_gone)(js *J);

	void *host;
	/* What the page does for it. All of them can be NULL. */
	void (*log)(js *J, int level, const char *text);
	void (*report)(js *J, jsv error);	/* nobody has caught it */
	/* Get the module's text. Calls js_module_text() at some time. */
	void (*module_want)(js *J, struct js_module *m);
	char *(*module_url)(js *J, const char *base, const char *name);
	jsv (*module_meta)(js *J, struct js_module *m);
	/* May a text become a program now? */
	bool (*may_eval)(js *J, bool wasm);
	uint64_t rnd[2];
};

static inline bool js_is_num(jsv v) { return v < (jsv)JT_WORD << 48; }
static inline bool js_is_str(jsv v) { return JS_TAG(v) == JT_STR; }
static inline bool js_is_sym(jsv v) { return JS_TAG(v) == JT_SYM; }
static inline bool js_is_big(jsv v) { return JS_TAG(v) == JT_BIG; }
static inline bool js_is_obj(jsv v) { return JS_TAG(v) == JT_OBJ; }
static inline bool js_is_none(jsv v) { return v == JS_UNDEF || v == JS_NULL; }
static inline bool js_is_bool(jsv v) { return (v | 1) == JS_TRUE; }
static inline double
js_double(jsv v)
{
	double d;

	memcpy(&d, &v, sizeof(d));
	return d;
}
static inline jsv
js_num(double d)
{
	jsv v;

	if (d != d)
		return JS_NAN;
	memcpy(&v, &d, sizeof(v));
	return v;
}
static inline jsv js_bool(bool b) { return b ? JS_TRUE : JS_FALSE; }
static inline void *
js_ptr(jsv v)
{
	return (void *)(uintptr_t)(v & 0xffffffffffff);
}
static inline struct js_str *js_str(jsv v) { return js_ptr(v); }
static inline struct js_obj *js_obj(jsv v) { return js_ptr(v); }
static inline jsv
js_of(unsigned tag, const void *p)
{
	return JS_MAKE(tag, (uintptr_t)p);
}
static inline jsv js_from_str(const struct js_str *s) { return js_of(JT_STR, s); }
static inline jsv js_from_obj(const void *o) { return js_of(JT_OBJ, o); }
static inline enum obj_class
js_class(const void *o)
{
	return ((const struct cell *)o)->more;
}
static inline bool
js_is(jsv v, enum obj_class c)
{
	return js_is_obj(v) && js_class(js_ptr(v)) == c;
}
static inline bool
js_calls(jsv v)
{
	return js_is_obj(v) && (js_obj(v)->c.flags & OBJ_CALLS) != 0;
}
static inline jsv js_arg(int n, jsv *a, int i) { return i < n ? a[i] : JS_UNDEF; }
#define ARG(i) js_arg(n, a, i)
#define NAME(x) (J->names[N_##x])
#define SYM(x) (J->syms[S_##x])

/* jsheap.c */
/* All scripts have to be run from the function that says this, or from what it
 * calls. most: bytes */
#define js_new(most) js_new_at(__builtin_frame_address(0), (most))
js *js_new_at(const void *base, size_t most);
void js_free(js *J);
void *js_cell(js *J, enum cell_kind kind, size_t size);
void *js_memory(js *J, void *p, size_t was, size_t size);	/* counted */
void js_collect(js *J);
/* Collect if it's worth it, as nothing else has to be done. True: it will be,
 * but that's only a question. */
bool js_rest(js *J, bool ask);
void js_measure(void);		/* the machine, before a page is locked in */
void js_mark(js *J, jsv v);
void js_mark_cell(js *J, void *p);
void js_mark_maybe(js *J, uint64_t word);	/* it may be anything */

struct js_str *js_str_make(js *J, size_t n, bool wide);
jsv js_text(js *J, const char *utf8);
jsv js_text_n(js *J, const char *utf8, size_t n);
jsv js_text_buf(js *J, struct buf *b);		/* and frees it */
jsv js_units(js *J, const uint16_t *p, size_t n);	/* narrow if it can */
jsv js_unit(js *J, unsigned c);
jsv js_join(js *J, jsv a, jsv b);
jsv js_part(js *J, jsv s, uint32_t from, uint32_t to);
struct js_str *js_flat(js *J, jsv s);
jsv js_atom(js *J, jsv s);
jsv js_atom_text(js *J, const char *utf8, size_t n);
/* For one without other letters than ASCII, and more than two of them. Hash:
 * JS_HASH_START, and then JS_HASH_NEXT() for each */
jsv js_atom_hashed(js *J, const char *s, size_t n, uint32_t hash);
#define JS_HASH_START 2166136261u
#define JS_HASH_NEXT(h, c) (((h) ^ (uint8_t)(c)) * 16777619u)
bool js_same_text(js *J, jsv a, jsv b);
int js_compare_text(js *J, jsv a, jsv b);
static inline unsigned
js_unit_at(const struct js_str *s, size_t i)
{
	return s->c.more ? s->p16[i] : s->p8[i];
}
static inline uint32_t js_len(jsv s) { return js_str(s)->c.len; }
/* As UTF-8 that's collected, with a zero at the end; n can be NULL. */
const char *js_utf8(js *J, jsv v, size_t *n);
void js_buf_str(js *J, struct buf *b, jsv s);	/* s has to be text */
void *js_bytes(js *J, size_t n);		/* collected memory */
jsv js_symbol(js *J, jsv text, bool private);

struct js_obj *js_obj_new(js *J, enum proto p);
void *js_obj_make(js *J, enum obj_class c, size_t size, struct js_obj *proto);
struct js_shape *js_shape_of(js *J, struct js_obj *proto);
struct js_arr *js_arr_new(js *J, uint32_t room);
void js_push(js *J, struct js_arr *a, jsv v);
int js_find(js *J, struct js_obj *o, jsv key);		/* its slot, or -1 */
uint32_t js_flags(const struct js_obj *o, int slot);
void js_shape_alone(js *J, struct js_obj *o);
void js_add(js *J, struct js_obj *o, jsv key, jsv v, uint32_t flags);
void js_remove(js *J, struct js_obj *o, int slot);
void js_reflag(js *J, struct js_obj *o, int slot, uint32_t flags);
void js_set_proto(js *J, struct js_obj *o, struct js_obj *proto);
void js_fn_ready(js *J, struct js_fn *f);
void js_epoch(js *J, struct js_obj *o);

/* jsfast.c: what runs often is turned into the processor's own instructions.
 * js_fast_room() gets memory for them, once for each process, before it's
 * locked. js_fast_rest() is for when no script is running. */
enum { JS_FAST_WHEN = 400 };	/* rounds of a loop and calls until then */
extern uint32_t js_fast_when;
void js_fast_room(uint32_t when);
void js_fast_rest(void);
/* So much of it is for WebAssembly: where to write it, where to run it */
enum { JS_FAST_MORE = 32 << 20 };
extern uint8_t *js_fast_more[2];

/* jsrun.c: what the language does with values */
_Noreturn void js_throw(js *J, jsv v);
_Noreturn void js_fail(js *J, enum proto kind, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
#define js_type_error(J, ...) js_fail(J, P_TYPE_ERROR, __VA_ARGS__)
_Noreturn void js_out_of_memory(js *J);
jsv js_error_make(js *J, enum proto kind, const char *text);
void js_stack_text(js *J, struct buf *b);
void js_tick(js *J);
bool js_truth(js *J, jsv v);
double js_to_num(js *J, jsv v);
jsv js_to_numeric(js *J, jsv v);
double js_to_int(js *J, jsv v);
int32_t js_to_i32(js *J, jsv v);
double js_index_arg(js *J, jsv v, double len, double none);
jsv js_to_str(js *J, jsv v);
jsv js_to_prim(js *J, jsv v, const char *hint);
struct js_obj *js_to_obj(js *J, jsv v);
jsv js_key(js *J, jsv v);
jsv js_key_str(js *J, jsv key);			/* a number key as text */
const char *js_say(js *J, jsv v);		/* for messages */
bool js_same(js *J, jsv a, jsv b);		/* === */
bool js_equal(js *J, jsv a, jsv b);		/* == */
bool js_same_value(js *J, jsv a, jsv b, bool zero);
jsv js_typeof(js *J, jsv v);

jsv js_get(js *J, jsv of, jsv key);
jsv js_get_from(js *J, struct js_obj *o, jsv key, jsv self);
jsv js_get_text(js *J, jsv of, const char *name);
bool js_set(js *J, struct js_obj *o, jsv key, jsv v, jsv self);
void js_put(js *J, jsv of, jsv key, jsv v);	/* throws if it can't */
void js_put_text(js *J, jsv of, const char *name, jsv v);
struct js_desc { jsv value, get, set; uint32_t flags, has; };
enum { HAS_VALUE = 64, HAS_GET = 128, HAS_SET = 256 };	/* and PW... */
bool js_own(js *J, struct js_obj *o, jsv key, struct js_desc *d);
bool js_define(js *J, struct js_obj *o, jsv key, struct js_desc *d,
    bool throws);
void js_def(js *J, struct js_obj *o, jsv key, jsv v, uint32_t flags);
bool js_has(js *J, struct js_obj *o, jsv key);
bool js_delete(js *J, struct js_obj *o, jsv key);
struct js_obj *js_proto(js *J, struct js_obj *o);
bool js_set_proto_of(js *J, struct js_obj *o, struct js_obj *proto);
struct js_arr *js_keys(js *J, struct js_obj *o);	/* all, as keys */
void js_copy(js *J, struct js_obj *to, jsv from, const jsv *not, int nnot);
void js_freeze(js *J, struct js_obj *o, bool all);	/* or only seal it */
bool js_prevent(js *J, struct js_obj *o);
bool js_extensible(js *J, struct js_obj *o);
void js_desc_read(js *J, jsv v, struct js_desc *d);
jsv js_desc_obj(js *J, const struct js_desc *d);
bool js_instance(js *J, jsv v, jsv of);
double js_length(js *J, jsv o);
bool js_is_array(js *J, jsv v);
struct js_obj *js_proto_for(js *J, jsv target, enum proto usual);

jsv js_call(js *J, jsv f, jsv self, int n, jsv *a);
jsv js_construct(js *J, jsv f, int n, jsv *a, jsv target);
jsv js_invoke(js *J, jsv of, jsv name, int n, jsv *a);
jsv js_run(js *J, struct js_fn *f, jsv self, int n, jsv *a, jsv target);
enum { GO_ON, GO_THROW, GO_BACK };	/* next(), throw() and return() */
jsv js_resume(js *J, struct js_gen *g, int how, jsv v);
struct js_fn *js_fn_new(js *J, js_native f, const char *name, int args);
struct js_fn *js_fn_data(js *J, js_native f, int args, jsv data);
struct js_fn *js_closure(js *J, struct js_code *code, struct js_box **up);

/* Going through something: for (v of x) */
struct js_walk { jsv iter, next; };	/* next: a number for simple arrays */
void js_walk(js *J, struct js_walk *w, jsv of);
bool js_walk_next(js *J, struct js_walk *w, jsv *v);
void js_walk_end(js *J, struct js_walk *w);
bool js_step(js *J, jsv *iter, jsv *next, jsv *v);
void js_shut(js *J, jsv *iter, jsv next, bool quiet);
jsv js_result(js *J, jsv v, bool done);
jsv js_async_iter(js *J, jsv of, jsv *next);
bool js_iter_step(js *J, struct js_iter *it, jsv *v);
jsv js_iter_next(js *J, jsv self, int n, jsv *a);

jsv js_binary(js *J, int op, jsv a, jsv b);
char *js_num_text(double d, char out[40]);
double js_strtod(const char *s, char **end);	/* quick for short ones */
/* o[key] = v, as in {key: v}: quick if others have gone that way */
void js_have(js *J, struct js_obj *o, jsv key, jsv v);
struct js_arr *js_arr_of(js *J, const jsv *v, int n);
jsv js_num_str(js *J, double d);
double js_text_num(js *J, jsv s);

/* jscode.c and jsparse.c */
struct js_source *js_source_new(js *J, const char *text, size_t n,
    const char *name, int line);
jsv js_eval(js *J, const char *text, size_t n, const char *name, int line);
struct js_fn *js_eval_out(js *J);
jsv js_eval_in(js *J, const char *text, size_t n, struct js_fn *around);
jsv js_function(js *J, const char *kind, int n, jsv *a);
struct js_gen *js_gen_make(js *J, struct js_fn *fn, jsv self, int n, jsv *a);
void js_module_compile(js *J, struct js_module *m, struct js_source *s);
jsv js_module_import(js *J, struct js_frame *f, jsv name);
jsv js_module_about(js *J, struct js_frame *f);
void js_code_pos(const struct js_code *c, uint32_t pc, int *line,
    int *column);
struct js_module *js_module_get(js *J, const char *url);
struct js_module *js_module_new(js *J, const char *url);
void js_module_text(js *J, struct js_module *m, const char *text, size_t n);
void js_module_failed(js *J, struct js_module *m, const char *why);
/* A promise for what's in it */
jsv js_import(js *J, const char *base, jsv name);
jsv js_module_run(js *J, struct js_module *m);
jsv js_module_space(js *J, struct js_module *m);
void js_modules_mark(js *J);
void js_modules_free(js *J);

/* jslib.c and others: what scripts find there */
/* A name that starts with @@ is a symbol. */
struct js_def { const char *name; js_native f; int args; uint8_t flags, magic; };
enum { DEF_GET = 1, DEF_SET = 2 };
void js_defs(js *J, struct js_obj *o, const struct js_def *d, int n);
struct js_fn *js_ctor(js *J, const char *name, js_native f, int args,
    enum proto p);
void js_lib(js *J);
void js_lib_text(js *J);
void js_lib_regexp(js *J);
void js_lib_more(js *J);
void js_lib_async(js *J);
void js_lib_date(js *J);
void js_date_ready(void);	/* while files can still be read */
jsv js_json(js *J, jsv v, jsv replacer, jsv space);
jsv js_json_parse(js *J, jsv text);
jsv js_regexp_new(js *J, jsv source, jsv flags, jsv proto);
jsv js_iter_new(js *J, enum proto p, jsv of, int kind);
jsv js_big(js *J, double d);
jsv js_big_read(js *J, const char *digits, size_t n, int base);
jsv js_big_op(js *J, int op, jsv a, jsv b);
jsv js_big_neg(js *J, jsv a);
jsv js_big_of_text(js *J, jsv s);		/* or undefined */
int js_big_compare_num(jsv a, double d);	/* 2: d isn't a number */
jsv js_typed_get(js *J, struct js_typed *t, size_t i);
void js_typed_set(js *J, struct js_typed *t, size_t i, jsv v);
size_t js_typed_n(const struct js_typed *t);
int js_big_compare(jsv a, jsv b);
jsv js_big_text(js *J, jsv v, int base);
double js_big_num(jsv v);
uint64_t js_big_bits(js *J, jsv v);
jsv js_big_of_bits(js *J, uint64_t v, bool sign);
bool js_big_zero(jsv v);
uint32_t js_lower(uint32_t c);
uint32_t js_upper(uint32_t c);
const char *js_category(uint32_t c);	/* two letters, like "Lu" */
void js_lib_num(js *J);
void js_lib_make(js *J);
bool js_blank(unsigned c);
jsv js_glue(js *J, struct js_arr *parts);	/* text, as one */
double js_text_find(js *J, jsv s, jsv what, double from);	/* or -1 */
jsv js_subst(js *J, jsv s, jsv match, double at, struct js_arr *caps,
    jsv named, jsv with);
size_t js_category_runs(const uint32_t **runs);
const char *js_category_name(uint32_t run);
const uint32_t *js_script(const char *name, int *n);
const uint32_t *js_script_nth(int i, int *n);
int js_case_runs(uint32_t *c, int i);
void js_regexp_check(js *J, jsv source, jsv flags);
struct js_iter *js_iter_make(js *J, enum proto p, jsv of, int kind);
struct js_arr *js_list(js *J, jsv v);		/* of something like an array */

struct js_map *js_map_new(js *J, enum obj_class c, enum proto p);
struct js_entry *js_map_find(js *J, struct js_map *m, jsv key);
void js_map_set(js *J, struct js_map *m, jsv key, jsv v);
bool js_map_drop(js *J, struct js_map *m, jsv key);
struct js_entry *js_map_after(struct js_map *m, uint32_t *at, uint32_t seq);
struct js_bytes *js_buffer(js *J, size_t n);
struct js_typed *js_typed_new(js *J, enum typed type, struct js_bytes *b,
    size_t at, size_t n);
void js_species(js *J, struct js_fn *c);
void js_sort(js *J, struct js_arr *x, jsv f);	/* f HOLE: as numbers */
void js_code_fill(js *J, struct js_code *k);	/* while ins is NULL */
void js_deep(js *J);			/* is there room to go deeper? */
static inline jsv
js_text_key(js *J, const char *s)
{
	return js_atom_text(J, s, strlen(s));
}

jsv js_promise(js *J);
void js_resolve(js *J, jsv promise, jsv v);
void js_reject(js *J, jsv promise, jsv v);
jsv js_promise_of(js *J, jsv v);
void js_then(js *J, jsv promise, jsv done, jsv failed, jsv next);
void js_job(js *J, void (*run)(js *J, jsv *v), jsv a, jsv b, jsv c, jsv d);
void js_jobs(js *J);		/* do all that's left to do */
jsv js_async_start(js *J, struct js_gen *g);
void js_async_step(js *J, struct js_gen *g, int how, jsv v);

/* Do it, and tell if it went wrong. What was thrown is in *error. */
bool js_try(js *J, jsv (*f)(js *J, void *with), void *with, jsv *result,
    jsv *error);
#define JS_CATCH(J, t) \
	((t).outer = (J)->trap, (t).frame = (J)->frame, (t).sp = (J)->sp, \
	(t).depth = (J)->depth, (t).wasm_sp = (J)->wasm_sp, \
	(t).wasm_depth = (J)->wasm_depth, (J)->trap = &(t), _setjmp((t).jump) != 0)
static inline void
js_caught(js *J, struct js_trap *t)
{
	J->trap = t->outer;
	J->frame = t->frame;
	J->sp = t->sp;
	J->depth = t->depth;
	J->wasm_sp = t->wasm_sp;
	J->wasm_depth = t->wasm_depth;
}

enum js_binary {
	B_ADD, B_SUB, B_MUL, B_DIV, B_MOD, B_POW, B_AND, B_OR, B_XOR, B_SHL,
	B_SHR, B_USHR, B_LT, B_GT, B_LE, B_GE, B_EQ, B_NE, B_SAME, B_DIFFER,
	B_IN, B_INSTANCE,
};

#endif
