/* SPDX-License-Identifier: 0BSD */
/* What a script looks like in between its text and its instructions */
#ifndef JSINT_H
#define JSINT_H

#include "js.h"

/* ---- Words ---- */
#define JS_WORDS(K) \
	K(await) K(break) K(case) K(catch) K(class) K(const) K(continue) \
	K(debugger) K(default) K(delete) K(do) K(else) K(enum) K(export) \
	K(extends) K(false) K(finally) K(for) K(function) K(if) K(import) \
	K(in) K(instanceof) K(new) K(null) K(return) K(super) K(switch) \
	K(this) K(throw) K(true) K(try) K(typeof) K(var) K(void) K(while) \
	K(with) K(yield) \
	/* names in sloppy code */ \
	K(let) K(static) K(implements) K(interface) K(package) K(private) \
	K(protected) K(public) \
	/* only special in places */ \
	K(async) K(of) K(get) K(set) K(as) K(from) K(target) K(meta) \
	K(eval) K(arguments) K(constructor) K(prototype) K(accessor)
enum { K_none,
#define K(x) K_##x,
	JS_WORDS(K)
#undef K
	K_COUNT };

/* ---- Signs ---- */
enum tok {
	T_EOF, T_WORD, T_NUM, T_BIG, T_STR, T_PRIVATE, T_TEMPL,
	T_LBRACE, T_RBRACE, T_LPAREN, T_RPAREN, T_LBRACK, T_RBRACK, T_DOT,
	T_DOTS, T_SEMI, T_COMMA, T_QUEST, T_COLON, T_ARROW, T_OPT, T_NOT,
	T_TILDE, T_INC, T_DEC,
	/* in the order of enum js_binary */
	T_PLUS, T_MINUS, T_MUL, T_DIV, T_MOD, T_POW, T_AND, T_OR, T_XOR,
	T_SHL, T_SHR, T_USHR, T_LT, T_GT, T_LE, T_GE, T_EQ, T_NE, T_SAME,
	T_DIFFER,
	T_ANDAND, T_OROR, T_NULLISH,
	T_ASSIGN,
	T_PLUS_SET, T_MINUS_SET, T_MUL_SET, T_DIV_SET, T_MOD_SET, T_POW_SET,
	T_AND_SET, T_OR_SET, T_XOR_SET, T_SHL_SET, T_SHR_SET, T_USHR_SET,
	T_ANDAND_SET, T_OROR_SET, T_NULLISH_SET,
};

/* ---- The tree ---- */
enum node_type {
	/* Expressions */
	N_CONST, N_ID, N_THIS, N_TARGET, N_CALLEE, N_HOLE, N_ARRAY, N_OBJECT,
	N_PROP, N_SPREAD, N_FN, N_CLASS, N_TEMPLATE, N_TAGGED, N_REGEXP,
	N_UNARY, N_UPDATE, N_BINARY, N_LOGIC, N_ASSIGN, N_COND, N_SEQ,
	N_DOT, N_INDEX, N_PRIVATE, N_SUPER_DOT, N_SUPER_INDEX, N_SUPER_CALL,
	N_CALL, N_NEW, N_CHAIN, N_YIELD, N_YIELD_ALL, N_AWAIT, N_IMPORT,
	N_META, N_HAS_PRIVATE,
	/* Statements */
	N_EMPTY, N_EXPR, N_VAR, N_DECL, N_BLOCK, N_IF, N_FOR, N_FOR_IN,
	N_FOR_OF, N_WHILE, N_DO, N_RETURN, N_BREAK, N_CONTINUE, N_THROW,
	N_TRY, N_SWITCH, N_CASE, N_LABEL, N_FN_DECL, N_CLASS_DECL, N_WITH,
	N_MEMBER, N_FIELD, N_PRIVATE_METHOD, N_EXPORT_DEFAULT,
};

enum {
	F_PAREN = 1,		/* there were ( ) around it */
	F_OPT = 2,		/* ?. */
	F_COMPUTED = 4, F_GET = 8, F_SET = 16, F_METHOD = 32, F_STATIC = 64,
	F_SHORT = 128,		/* { a } */
	F_PREFIX = 256, F_PRIVATE = 512, F_BLOCK = 1024, F_AWAIT = 2048,
	F_COVER = 4096,		/* { a = 1 }, fine only as a pattern */
	F_PROTO = 8192, F_INIT = 16384,
};

struct node {
	uint8_t type, op;
	uint16_t flags;
	uint32_t pos;
	struct node *next;	/* in a list */
	jsv v;
	struct node *a, *b, *c;
	union {
		struct scope *scope;
		struct var *var;
		struct fnc *fn;
		struct cls *cls;
		struct node *d;
	};
};

enum var_kind {
	V_VAR, V_PARAM, V_FN, V_LET, V_CONST, V_CLASS, V_CATCH, V_SELF,
	V_HIDDEN, V_IMPORT, V_NAME,	/* the class's own name inside it */
};

struct var {
	jsv name;
	struct scope *scope;
	struct var *next, *same;	/* all in the scope; same hash */
	uint32_t pos;			/* where it has a value from */
	int slot;
	uint8_t kind;
	bool captured, soft, param_dup, checked;
	struct node *fn;		/* a function declared here */
};

enum scope_kind { SC_FN, SC_BLOCK, SC_SWITCH, SC_CATCH, SC_CLASS, SC_WITH,
	SC_LOOP };

struct scope {
	struct scope *outer;
	struct fnc *fn;
	enum scope_kind kind;
	struct var *vars, **last;
	int nvars;
	struct var **hash;
	int hash_size;
	struct var *with;		/* where its object is */
	struct node *fns, **fns_last;	/* declared here */
	bool live;
};

/* A function */
struct fnc {
	struct fnc *outer;
	struct scope *scope;
	jsv name;
	struct node *params, *body;	/* patterns; statements */
	struct node *value;		/* of an arrow without { } */
	uint32_t from, to;
	int length, nparams;
	bool strict, arrow, async, generator, method, getter, setter, derived,
	    is_ctor, is_expr, simple, script, module, fields, is_async_arrow,
	    has_with, own_name,
	    direct,			/* text for an eval() in a function */
	    hard,			/* has to be compiled at once */
	    later;			/* only when it runs: free has what it
					 * uses of what's around it */
	uint32_t open;			/* where its parameters begin */
	int uses;			/* bits: imp of a function around it */
	int nfree;
	struct node **free;
	struct var *imp[4];		/* this, new.target, arguments, itself */
	/* Stands for all that an eval() inside of it can see: its variables,
	 * in the order of the boxes it's made with */
	struct fnc *next_eval;
	struct var **seen;
	int nseen;
	/* While it's compiled */
	struct cg *cg;
};
enum { IMP_THIS, IMP_TARGET, IMP_ARGS, IMP_CALLEE };
/* What's known of those around a function when it's compiled alone: in consts,
 * after each name, are its kind and these */
enum { SEEN_DERIVED = 256, SEEN_IMP = 512 };	/* 512 * (1 + IMP_...) */

struct cls {
	struct scope *scope;
	jsv name;
	struct node *super, *members;
	struct var *self;		/* its name inside, or NULL */
	struct fnc *ctor, *fields, *statics;
	uint32_t from, to;
};

struct mod_info {
	struct mod_import *imports;
	int nimports;
	struct mod_export *exports;
	int nexports;
	jsv *asks;
	int nasks;
	struct { jsv local; int at; } *later;
	int nlater;
};

struct js_tree {
	js *J;
	struct arena arena;
	struct arena stays;		/* not given back with a function */
	struct js_source *source;
	struct fnc *fn;
	struct mod_info mod;
};

/* Fails with a SyntaxError; then the tree is gone already. */
void js_parse(js *J, struct js_tree *t, struct js_source *s, bool module,
    int as_function, const struct js_code *around);
/* The same for a function that's compiled as it runs for the first time */
void js_parse_later(js *J, struct js_tree *t, const struct js_code *k);
size_t js_code_size(const struct js_code *k);
struct js_code *js_compile_tree(js *J, struct js_tree *t);
struct var *js_var_find(struct scope *s, jsv name);
void js_source_pos(struct js_source *s, uint32_t pos, int *line,
    int *column);

/* ---- Instructions ---- */
enum { METHOD_GET = 1, METHOD_SET = 2, METHOD_SHOWN = 4 };
/* The operand is above the first 8 bits. +: one more word, a cache. */
#define JS_OPS(O) \
	O(CONST) O(INT) O(UNDEF) O(NULL) O(TRUE) O(FALSE) O(HOLE) \
	O(POP) O(DUP) O(DUP2) O(SWAP) O(ROT3) O(ROT4) O(DEPTH) \
	O(GETL) O(GETLC) O(SETL) O(SETLC) O(GETB) O(GETBC) O(SETB) O(SETBC) \
	O(GETU) O(GETUC) O(SETU) O(SETUC) \
	O(BOX) O(BOXHOLE) O(BOXUNDEF) O(HOLEL) O(UNDEFL) \
	O(GETG) O(GETGT) O(SETG) O(SETGS) O(DECLVAR) O(DECLFN) O(DECLLET) \
	O(INITLET) O(INITCONST) O(CONSTERR) \
	O(GET) O(GETM) O(GETX) O(GETXM) O(SET) O(SETX) O(TOKEY) \
	O(DEF) O(DEFX) O(DEFPROTO) O(SPREADO) O(FNAME) \
	O(SGET) O(SSET) \
	O(PGET) O(PGETM) O(PSET) O(PDEF) O(PHAS) O(PMETHOD) O(NEWPRIV) \
	O(DEL) O(DELG) O(DELS) \
	O(ARRAY) O(APUSH) O(AHOLE) O(ASPREAD) O(OBJECT) O(REGEXP) O(TEMPLATE) \
	O(TOSTR) O(CONCAT) \
	O(CLOSURE) O(CLASS) O(METHOD) O(SETHOME) O(FIELDS) O(STATICS) \
	O(INITF) \
	O(CALL) O(CALLA) O(NEW) O(NEWA) O(SUPER) O(SUPERA) O(THISCHECK) \
	O(JMP) O(JT) O(JF) O(JTK) O(JFK) O(JNN) O(JNNK) O(JNU) O(LOOP) \
	O(ADD) O(SUB) O(MUL) O(DIV) O(MOD) O(POW) O(AND) O(OR) O(XOR) \
	O(SHL) O(SHR) O(USHR) O(LT) O(GT) O(LE) O(GE) O(EQ) O(NE) O(SAME) \
	O(DIFFER) O(IN) O(INSTANCE) \
	O(JLT) O(JNLT) O(JGT) O(JNGT) O(JSAME) O(JDIFFER) \
	O(NOT) O(NEG) O(PLUS) O(TILDE) O(TYPEOF) O(INC) O(DEC) O(NUMERIC) \
	O(INCL) O(DECL) \
	O(THIS) O(TARGET) O(CALLEE) \
	O(RET) O(RETD) O(THROW) O(RETHROW) O(ITER) O(AITER) O(NEXT) O(ANEXT) \
	O(ACHECK) O(CLOSE) O(ACLOSE) O(CLOSEQ) O(FORIN) O(FORNEXT) O(DNEXT) \
	O(DREST) O(OREST) O(NEEDOBJ) \
	O(YIELD) O(YIELDRAW) O(AWAIT) O(JRET) O(INITIAL) O(YSTAR) O(YSTARGO) \
	O(IMPORT) O(META) O(WITHOBJ) O(WITHHAS)
enum js_op {
#define O(x) OP_##x,
	JS_OPS(O)
#undef O
	OP_COUNT
};
/* How much more is on the stack after one */
int js_effect(enum js_op op, int arg, int depth);

/* ---- Turned into the processor's own: jsfast.c ---- */

/* What the interpreter notes in seen when something isn't as usual. It's
 * usual to have numbers for sums, and arrays, and places that they have.
 * NOTE_ANY: anything goes */
enum { NOTE_ANY = 1, NOTE_TEXT, NOTE_TYPED, NOTE_QUICK = 20 };
/* Functions that it can do itself. The first ones need roundsd. */
enum { Q_NONE, Q_FLOOR, Q_CEIL, Q_TRUNC, Q_ROUND, Q_SQRT, Q_ABS, Q_FROUND,
	Q_MIN, Q_MAX, Q_IMUL, Q_CODE_AT, Q_COUNT };

bool js_fast_call(js *J, struct js_code *k);
const void *js_fast_loop(js *J, struct js_frame *f, const jsv *sp);
jsv js_fast_run(js *J, struct js_frame *f, const void *start);
void js_fast_lost(struct js_code *k, const uint32_t *pc);
void js_fast_drop(struct js_code *k);

/* What it calls, in jsrun.c. sp: the top of the stack before the instruction
 * at pc */
#define JS_DO(D) \
	D(getg) D(setg) D(get) D(set) D(def) D(getx) D(setx) D(object) \
	D(call) D(calla) D(new) D(truth) D(same) D(binary) D(typeof) D(this) \
	D(tick) D(next) D(fornext) D(retd) D(step) D(leave)
#define D(x) jsv js_do_##x(js *J, struct js_frame *f, jsv *sp, \
	const uint32_t *pc);
JS_DO(D)
#undef D
jsv js_do_any_call(js *J, jsv *a, int n);

#endif
