/* SPDX-License-Identifier: 0BSD */
/* What scripts have of WebAssembly: modules, what's running of them, and their
 * memory. The classes are in web.js; these are the functions under them. */
#include "wasm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif

#define FN(name) static jsv name(js *J, jsv self, int n, jsv *a)

enum { ERR_COMPILE, ERR_LINK, ERR_RUN };

static const struct js_host_class module_class, inst_class, mem_class,
    table_class, global_class, func_class;

_Noreturn static void
wrong(js *J, int kind, const char *text)
{
	jsv e = js_error_make(J, P_ERROR, text);

	if (J->wasm->protos[kind] != NULL)
		js_set_proto(J, js_obj(e), J->wasm->protos[kind]);
	js_throw(J, e);
}

_Noreturn void
wasm_trap(js *J, const char *why)
{
	wrong(J, ERR_RUN, why);
}

static struct js_host *
host_new(js *J, const struct js_host_class *cls, void *p)
{
	struct js_host *h = js_obj_make(J, OBJ_HOST, sizeof(*h),
	    J->protos[P_OBJECT]);

	h->cls = cls;
	h->p = p;
	h->v = JS_UNDEF;
	return h;
}

static void *
host_of(js *J, jsv v, const struct js_host_class *cls)
{
	if (!js_is(v, OBJ_HOST) || ((struct js_host *)js_obj(v))->cls != cls)
		js_type_error(J, "that's something else of WebAssembly");
	return ((struct js_host *)js_obj(v))->p;
}

/* ---- Values ---- */

static jsv fn_run(js *J, jsv self, int n, jsv *a);

static struct wfunc *
func_of(jsv v)
{
	struct js_fn *f = js_is(v, OBJ_FN) ? js_ptr(v) : NULL;

	return f != NULL && f->native == fn_run ? ((struct js_host *)js_obj(
	    f->data))->p : NULL;
}

static jsv
func_js(js *J, struct wfunc *f)
{
	struct js_fn *r;
	char s[20];

	if (f->js != 0)
		return f->js;
	r = js_fn_data(J, fn_run, f->type->np, js_from_obj(host_new(J,
	    &func_class, f)));
	snprintf(s, sizeof(s), "%u", f->at);
	r->name = js_text(J, s);
	return f->js = js_from_obj(r);
}

/* It's only in a slot now, where nobody would find it. Those are kept until
 * nothing runs anymore. */
void
wasm_keep(js *J, uint8_t type, uint64_t v)
{
	struct js_arr *k = J->wasm->keep;
	jsv o = v;
	uint32_t i;

	if (type == T_FUNC) {
		const struct wfunc *f = (struct wfunc *)(uintptr_t)v;

		if (f == NULL)
			return;
		o = js_from_obj(f->owner);
	}
	if (JS_TAG(o) <= JT_WORD)
		return;
	if (k == NULL)
		k = J->wasm->keep = js_arr_new(J, 8);
	for (i = 1; i <= 8 && i <= k->n; i++)
		if (k->v[k->n - i] == o)
			return;
	js_push(J, k, o);
}

static uint64_t
to_slot(js *J, uint8_t type, jsv v)
{
	union { float f; uint32_t u; } f;
	double d;
	uint64_t u;

	switch (type) {
	case T_I32:
		return (uint32_t)js_to_i32(J, v);
	case T_I64:
		return js_big_bits(J, v);
	case T_F32:
		f.f = (float)js_to_num(J, v);
		return f.u;
	case T_F64:
		d = js_to_num(J, v);
		memcpy(&u, &d, 8);
		return u;
	case T_FUNC:
		if (v == JS_NULL)
			return 0;
		if (func_of(v) == NULL)
			js_type_error(J, "type incompatibility when transforming "
			    "from/to JS");
		wasm_keep(J, T_EXTERN, v);
		return (uint64_t)(uintptr_t)func_of(v);
	default:
		wasm_keep(J, type, v);
		return v;
	}
}

static jsv
from_slot(js *J, uint8_t type, uint64_t v)
{
	union { float f; uint32_t u; } f;
	double d;

	switch (type) {
	case T_I32:
		return js_num((int32_t)v);
	case T_I64:
		return js_big_of_bits(J, v, true);
	case T_F32:
		f.u = (uint32_t)v;
		return js_num((double)f.f);
	case T_F64:
		memcpy(&d, &v, 8);
		return js_num(d);
	case T_FUNC:
		return v == 0 ? JS_NULL : func_js(J, (struct wfunc *)
		    (uintptr_t)v);
	default:
		return v;
	}
}

/* A script calls a function. */
FN(fn_run)
{
	struct wfunc *f = ((struct js_host *)js_obj(J->callee->data))->p;
	const struct wsig *t = f->type;
	/* It's NULL again after what began before there was a stack. */
	uint64_t *was = J->wasm_sp != NULL ? J->wasm_sp : J->wasm->stack,
	    *fp = was;
	struct js_arr *all;
	jsv r = JS_UNDEF;
	int i, depth = J->wasm_depth;

	(void)self;
	if (fp + t->np + t->nr + 16 > J->wasm->end)
		js_fail(J, P_RANGE_ERROR, "Maximum call stack size exceeded");
	/* Working them out can call others. */
	for (i = 0; i < t->np; i++) {
		fp[i] = to_slot(J, t->t[i], ARG(i));
		J->wasm_sp = fp + i + 1;
	}
	wasm_run(J, f, fp);
	J->wasm_sp = fp + t->nr;
	if (t->nr == 1)
		r = from_slot(J, t->t[t->np], fp[0]);
	else if (t->nr > 1) {
		all = js_arr_new(J, (uint32_t)t->nr);
		for (i = 0; i < t->nr; i++)
			js_push(J, all, from_slot(J, t->t[t->np + i], fp[i]));
		r = js_from_obj(all);
	}
	J->wasm_sp = was;
	if (depth == 0 && J->wasm->keep != NULL)
		J->wasm->keep->n = J->wasm->keep->length = 0;
	return r;
}

void
wasm_host(js *J, struct wfunc *f, uint64_t *fp)
{
	const struct wsig *t = f->type;
	const uint8_t *to = t->t + t->np;
	struct js_arr *all = NULL;
	struct js_walk w;
	/* It can be taken out of its table meanwhile: found on the stack */
	struct js_obj *volatile owner = f->owner;
	jsv few[12], *v = few, r;
	int i;

	(void)owner;
	if (t->np > COUNT(few)) {
		all = js_arr_new(J, (uint32_t)t->np);
		for (i = 0; i < t->np; i++)
			js_push(J, all, JS_UNDEF);
		v = all->v;
	} else
		for (i = 0; i < t->np; i++)
			few[i] = JS_UNDEF;
	for (i = 0; i < t->np; i++)
		v[i] = from_slot(J, t->t[i], fp[i]);
	r = js_call(J, f->call, JS_UNDEF, t->np, v);
	if (t->nr == 0)
		return;
	if (t->nr == 1) {
		fp[0] = to_slot(J, to[0], r);
		return;
	}
	all = js_arr_new(J, (uint32_t)t->nr);
	js_walk(J, &w, r);
	while (js_walk_next(J, &w, &r))
		js_push(J, all, r);
	if (all->n != (uint32_t)t->nr)
		js_type_error(J, "%d values are needed, but there are %u",
		    t->nr, all->n);
	for (i = 0; i < t->nr; i++)
		fp[i] = to_slot(J, to[i], all->v[i]);
}

/* ---- Memory ----
 * As much as it can ever have is put aside at once, but none of it is there
 * until it's needed. So it never moves. */

static size_t
most_of(const struct wmem *m)
{
	return (size_t)(m->size.ends ? m->size.max : MOST_PAGES) * PAGE;
}

static struct wmem *
mem_new(js *J, struct wlimits size)
{
	struct wmem *m = xcalloc(1, sizeof(*m));
	size_t now = (size_t)size.min * PAGE, most;
	struct js_host *h = host_new(J, &mem_class, m);

	m->size = size;
	m->o = (struct js_obj *)h;
	most = most_of(m);
	if (J->used + now > J->most)
		js_collect(J);
	if (J->used + now > J->most)
		js_fail(J, P_RANGE_ERROR, "WebAssembly.Memory(): could not "
		    "allocate memory");
	if (most == 0)
		return m;
	m->p = mmap(NULL, most, PROT_NONE, MAP_PRIVATE | MAP_ANON |
	    MAP_NORESERVE, -1, 0);
	if (m->p == MAP_FAILED) {
		m->p = NULL;
		js_fail(J, P_RANGE_ERROR, "WebAssembly.Memory(): could not "
		    "allocate memory");
	}
	if (now > 0 && mprotect(m->p, now, PROT_READ | PROT_WRITE) != 0)
		js_fail(J, P_RANGE_ERROR, "WebAssembly.Memory(): could not "
		    "allocate memory");
	m->n = now;
	J->used += now;
	return m;
}

int64_t
wasm_grow(js *J, struct wmem *m, uint32_t by)
{
	uint32_t was = m->size.min, max = m->size.ends ? m->size.max :
	    MOST_PAGES;
	size_t more = (size_t)by * PAGE;

	if (by > max - was)
		return -1;
	if (J->used + more > J->most)
		js_collect(J);
	if (J->used + more > J->most || (by > 0 && mprotect(m->p + m->n, more,
	    PROT_READ | PROT_WRITE) != 0))
		return -1;
	J->used += more;
	m->n += more;
	m->size.min += by;
	if (m->buffer != NULL) {
		/* The one that scripts had is empty from now on. */
		m->buffer->p = NULL;
		m->buffer->n = 0;
		m->buffer->lent = NULL;
		m->buffer->c.flags |= OBJ_FIXED;
		m->buffer = NULL;
	}
	return was;
}

static void
mem_mark(js *J, struct js_obj *o)
{
	js_mark_cell(J, ((struct wmem *)((struct js_host *)o)->p)->buffer);
}

static void
mem_gone(js *J, struct js_obj *o)
{
	struct wmem *m = ((struct js_host *)o)->p;

	if (m->p != NULL)
		munmap(m->p, most_of(m));
	J->used -= m->n;
	free(m);
}

static const struct js_host_class mem_class = { .name = "Memory", .mark =
	mem_mark, .gone = mem_gone };

/* ---- Tables and globals ---- */

static struct wtable *
table_new(js *J, uint8_t type, struct wlimits size, uint64_t v)
{
	struct wtable *t = xcalloc(1, sizeof(*t));

	t->type = type;
	t->size = size;
	t->size.min = 0;
	t->o = (struct js_obj *)host_new(J, &table_class, t);
	if (wasm_table_grow(J, t, size.min, v) < 0)
		js_fail(J, P_RANGE_ERROR, "WebAssembly.Table(): could not "
		    "allocate table");
	return t;
}

int64_t
wasm_table_grow(js *J, struct wtable *t, uint32_t by, uint64_t v)
{
	uint32_t was = t->size.min, i;
	size_t n = (size_t)was + by;

	if (n > 10000000 || (t->size.ends && n > t->size.max))
		return -1;
	if (n > t->room) {
		uint32_t room = n > (size_t)t->room * 3 / 2 ? (uint32_t)n :
		    t->room * 3 / 2;

		t->v = js_memory(J, t->v, (size_t)t->room * 8, (size_t)room *
		    8);
		t->room = room;
	}
	for (i = was; i < n; i++)
		t->v[i] = v;
	t->size.min = (uint32_t)n;
	return was;
}

static void
mark_ref(js *J, uint8_t type, uint64_t v)
{
	const struct wfunc *f = (struct wfunc *)(uintptr_t)v;

	if (type == T_EXTERN)
		js_mark(J, v);
	else if (type == T_FUNC && f != NULL)
		js_mark_cell(J, f->owner);
}

static void
table_mark(js *J, struct js_obj *o)
{
	const struct wtable *t = ((struct js_host *)o)->p;
	uint32_t i;

	for (i = 0; i < t->size.min; i++)
		mark_ref(J, t->type, t->v[i]);
}

static void
table_gone(js *J, struct js_obj *o)
{
	struct wtable *t = ((struct js_host *)o)->p;

	js_memory(J, t->v, (size_t)t->room * 8, 0);
	free(t);
}

static const struct js_host_class table_class = { .name = "Table", .mark =
	table_mark, .gone = table_gone };

static struct wglobal *
global_new(js *J, uint8_t type, bool mut, uint64_t v)
{
	struct wglobal *g = xcalloc(1, sizeof(*g));

	g->type = type;
	g->mut = mut;
	g->v = v;
	g->o = (struct js_obj *)host_new(J, &global_class, g);
	return g;
}

static void
global_mark(js *J, struct js_obj *o)
{
	const struct wglobal *g = ((struct js_host *)o)->p;

	mark_ref(J, g->type, g->v);
}

static void
global_gone(js *J, struct js_obj *o)
{
	(void)J;
	free(((struct js_host *)o)->p);
}

static const struct js_host_class global_class = { .name = "Global", .mark =
	global_mark, .gone = global_gone };

/* ---- Modules, and what runs of them ---- */

static void
module_gone(js *J, struct js_obj *o)
{
	struct wmodule *m = ((struct js_host *)o)->p;

	J->used -= m->n * 2;
	wasm_free(m);
}

static const struct js_host_class module_class = { .name = "Module", .gone =
	module_gone };

static void
func_mark(js *J, struct js_obj *o)
{
	js_mark_cell(J, ((struct wfunc *)((struct js_host *)o)->p)->owner);
}

static const struct js_host_class func_class = { .name = "Function", .mark =
	func_mark };

static void
inst_mark(js *J, struct js_obj *o)
{
	const struct winst *in = ((struct js_host *)o)->p;
	const struct wmodule *m = in->m;
	uint32_t i;

	js_mark(J, ((struct js_host *)o)->v);
	for (i = 0; i < m->nfuncs; i++) {
		js_mark(J, in->own[i].js);
		js_mark(J, in->own[i].call);
		if (i < m->outer_funcs && in->funcs[i] != NULL)
			js_mark_cell(J, in->funcs[i]->owner);
	}
	for (i = 0; i < m->ntables; i++)
		if (in->tables[i] != NULL)
			js_mark_cell(J, in->tables[i]->o);
	for (i = 0; i < m->nglobals; i++)
		if (in->globals[i] != NULL)
			js_mark_cell(J, in->globals[i]->o);
	js_mark_cell(J, in->memory->o);
}

static void
inst_gone(js *J, struct js_obj *o)
{
	struct winst *in = ((struct js_host *)o)->p;

	(void)J;
	free(in->funcs);
	free(in->own);
	free(in->tables);
	free(in->globals);
	free(in->dropped);
	free(in);
}

static const struct js_host_class inst_class = { .name = "Instance", .mark =
	inst_mark, .gone = inst_gone };

uint64_t
wasm_expr(struct winst *in, const struct wexpr *e)
{
	const uint8_t *p = e->from;
	uint64_t v[66] = { 0 };
	int n = 0;

	for (;;) {
		uint8_t op = *p++;

		switch (op) {
		case 0x41:
			v[n++] = (uint32_t)wasm_leb(&p, true);
			break;
		case 0x42:
			v[n++] = wasm_leb(&p, true);
			break;
		case 0x43: case 0x44:
			v[n] = 0;
			memcpy(&v[n++], p, op == 0x43 ? 4 : 8);
			p += op == 0x43 ? 4 : 8;
			break;
		case 0x23:
			v[n++] = in->globals[wasm_leb(&p, false)]->v;
			break;
		case 0xd0:
			v[n++] = *p++ == T_FUNC ? 0 : JS_NULL;
			break;
		case 0xd2:
			v[n++] = (uint64_t)(uintptr_t)in->funcs[wasm_leb(&p,
			    false)];
			break;
		case 0x6a: case 0x7c:
			n--;
			v[n - 1] += v[n];
			break;
		case 0x6b: case 0x7d:
			n--;
			v[n - 1] -= v[n];
			break;
		case 0x6c: case 0x7e:
			n--;
			v[n - 1] *= v[n];
			break;
		default:
			return v[0];
		}
		if (op >= 0x6a && op <= 0x6c)
			v[n - 1] = (uint32_t)v[n - 1];
	}
}

/* module(buffer, from, length): or it throws */
FN(fn_module)
{
	const struct js_bytes *b = js_is(ARG(0), OBJ_BUFFER) ? js_ptr(a[0]) :
	    NULL;
	size_t from = (size_t)js_to_num(J, ARG(1)), len = (size_t)js_to_num(J,
	    ARG(2));
	struct wmodule *m;
	char *why = NULL, text[400];

	(void)self;
	if (b == NULL || from > b->n || len > b->n - from)
		js_type_error(J, "bytes are needed");
	if (J->may_eval != NULL && !J->may_eval(J, true))
		wrong(J, ERR_COMPILE, "The site's policy doesn't allow "
		    "WebAssembly.");
	m = wasm_read(b->p + from, len, &why);
	if (m == NULL) {
		snprintf(text, sizeof(text), "%s%s", js_utf8(J, js_to_str(J,
		    ARG(3)), &len), why);
		free(why);
		wrong(J, ERR_COMPILE, text);
	}
	J->used += m->n * 2;
	return js_from_obj(host_new(J, &module_class, m));
}

static uint8_t
global_type(const struct wmodule *m, uint32_t i)
{
	return m->globals[i].type;
}

/* about(module): what it needs, and what it has, each as a flat list */
FN(fn_about)
{
	const struct wmodule *m = host_of(J, ARG(0), &module_class);
	struct js_arr *in = js_arr_new(J, m->nimports * 4), *out = js_arr_new(J,
	    m->nexports * 2);
	jsv both[2] = { js_from_obj(in), js_from_obj(out) };
	uint32_t i;

	(void)self;
	for (i = 0; i < m->nimports; i++) {
		const struct wimport *p = &m->imports[i];

		js_push(J, in, js_text_n(J, p->module, p->nmodule));
		js_push(J, in, js_text_n(J, p->name, p->nname));
		js_push(J, in, js_num(p->kind));
		js_push(J, in, js_num(p->kind == K_GLOBAL ? global_type(m,
		    p->at) : 0));
	}
	for (i = 0; i < m->nexports; i++) {
		const struct wexport *e = &m->exports[i];

		js_push(J, out, js_text_n(J, e->name, e->nname));
		js_push(J, out, js_num(e->kind));
	}
	return js_from_obj(js_arr_of(J, both, 2));
}

static jsv
bytes_js(js *J, const uint8_t *p, size_t n)
{
	struct js_bytes *b = js_buffer(J, n);

	if (n > 0)
		memcpy(b->p, p, n);
	return js_from_obj(b);
}

/* custom(module, name): those parts of it; without a name, all of it */
FN(fn_custom)
{
	const struct wmodule *m = host_of(J, ARG(0), &module_class);
	struct js_arr *r;
	const char *name;
	size_t len;
	uint32_t i;

	(void)self;
	if (n < 2)
		return bytes_js(J, m->bytes, m->n);
	name = js_utf8(J, js_to_str(J, a[1]), &len);
	r = js_arr_new(J, 2);
	for (i = 0; i < m->ncustoms; i++)
		if (m->customs[i].nname == len && memcmp(m->customs[i].name,
		    name, len) == 0)
			js_push(J, r, bytes_js(J, m->customs[i].p,
			    m->customs[i].n));
	return js_from_obj(r);
}

_Noreturn static void
bad_link(js *J, const struct wmodule *m, uint32_t i, const char *why)
{
	char text[400];

	snprintf(text, sizeof(text), "WebAssembly.Instance(): Import #%u "
	    "\"%.100s\" \"%.100s\": %s", i, m->imports[i].module,
	    m->imports[i].name, why);
	wrong(J, ERR_LINK, text);
}

static bool
fits(const struct wlimits *have, const struct wlimits *want)
{
	return have->min >= want->min && (!want->ends || (have->ends &&
	    have->max <= want->max));
}

/* What the script has given for number i */
static void
link(js *J, struct winst *in, uint32_t i, jsv v)
{
	const struct wmodule *m = in->m;
	const struct wimport *p = &m->imports[i];
	const struct js_host_class *cls = js_is(v, OBJ_HOST) ? ((struct
	    js_host *)js_obj(v))->cls : NULL;
	void *q = cls != NULL ? ((struct js_host *)js_obj(v))->p : NULL;

	switch (p->kind) {
	case K_FUNC: {
		struct wfunc *f = func_of(v);

		if (!js_calls(v))
			bad_link(J, m, i, "function import requires a "
			    "callable");
		if (f != NULL && f->type != m->funcs[p->at])
			bad_link(J, m, i, "imported function does not match "
			    "the expected type");
		if (f == NULL) {
			f = &in->own[p->at];
			f->call = v;
		}
		in->funcs[p->at] = f;
		break;
	}
	case K_TABLE: {
		struct wtable *t = q;

		if (cls != &table_class)
			bad_link(J, m, i, "table import requires a "
			    "WebAssembly.Table");
		if (t->type != m->tables[p->at].type || !fits(&t->size,
		    &m->tables[p->at].size))
			bad_link(J, m, i, "imported table does not match the "
			    "expected type");
		in->tables[p->at] = t;
		break;
	}
	case K_MEMORY:
		if (cls != &mem_class)
			bad_link(J, m, i, "memory import must be a "
			    "WebAssembly.Memory object");
		if (!fits(&((struct wmem *)q)->size, &m->memory))
			bad_link(J, m, i, "memory import has the wrong size");
		in->memory = q;
		break;
	case K_GLOBAL: {
		const struct wglobal_type *want = &m->globals[p->at];
		struct wglobal *g = q;

		if (cls == &global_class) {
			if (g->type != want->type || g->mut != want->mut)
				bad_link(J, m, i, "imported global does not "
				    "match the expected type");
			in->globals[p->at] = g;
			break;
		}
		if (want->mut)
			bad_link(J, m, i, "imported mutable global must be a "
			    "WebAssembly.Global object");
		if (want->type == T_I64 ? !js_is_big(v) : want->type >= T_F64 &&
		    !js_is_num(v))
			bad_link(J, m, i, want->type == T_I64 ? "global import "
			    "must be a BigInt" : "global import must be a "
			    "number, valid Wasm reference, or "
			    "WebAssembly.Global object");
		if (want->type == T_FUNC && v != JS_NULL && func_of(v) == NULL)
			bad_link(J, m, i, "imported funcref global must be null"
			    " or WebAssembly function");
		in->globals[p->at] = global_new(J, want->type, false, to_slot(
		    J, want->type, v));
		break;
	}
	}
}

/* instance(module, [what it needs, in its order]). It isn't started yet. */
FN(fn_instance)
{
	struct wmodule *m = host_of(J, ARG(0), &module_class);
	const struct js_arr *given = js_is(ARG(1), OBJ_ARRAY) ? js_ptr(a[1]) :
	    NULL;
	struct winst *in;
	struct js_host *h;
	uint32_t i;

	(void)self;
	if (given == NULL || given->n < m->nimports)
		js_type_error(J, "something is missing");
	in = xcalloc(1, sizeof(*in));
	in->m = m;
	in->memory = &in->none;
	in->funcs = xcalloc((size_t)m->nfuncs + 1, sizeof(*in->funcs));
	in->own = xcalloc((size_t)m->nfuncs + 1, sizeof(*in->own));
	in->tables = xcalloc((size_t)m->ntables + 1, sizeof(*in->tables));
	in->globals = xcalloc((size_t)m->nglobals + 1, sizeof(*in->globals));
	in->dropped = xcalloc((size_t)m->ndatas + m->nelems + 1, 1);
	for (i = 0; i < m->nfuncs; i++) {
		in->own[i].type = m->funcs[i];
		in->own[i].at = i;
		in->own[i].native = wasm_fast_none();
		if (i >= m->outer_funcs) {
			in->own[i].inst = in;
			in->funcs[i] = &in->own[i];
		}
	}
	h = host_new(J, &inst_class, in);
	h->v = a[0];
	in->o = (struct js_obj *)h;
	for (i = 0; i < m->nfuncs; i++)
		in->own[i].owner = in->o;
	for (i = 0; i < m->nimports; i++)
		link(J, in, i, given->v[i]);
	if (m->has_memory && !m->outer_memory)
		in->memory = mem_new(J, m->memory);
	for (i = m->outer_globals; i < m->nglobals; i++)
		in->globals[i] = global_new(J, m->globals[i].type,
		    m->globals[i].mut, wasm_expr(in, &m->globals[i].first));
	for (i = m->outer_tables; i < m->ntables; i++) {
		const struct wtable_type *t = &m->tables[i];

		in->tables[i] = table_new(J, t->type, t->size, t->first.from !=
		    NULL ? wasm_expr(in, &t->first) : t->type == T_FUNC ? 0 :
		    JS_NULL);
	}
	return js_from_obj(h);
}

/* start(instance): what's in it goes into its place, and it begins. */
FN(fn_start)
{
	struct winst *in = host_of(J, ARG(0), &inst_class);
	const struct wmodule *m = in->m;
	uint32_t i;

	(void)self;
	for (i = 0; i < m->nelems; i++) {
		const struct welem *e = &m->elems[i];

		if (e->mode == PART_ACTIVE)
			wasm_table_init(J, in, in->tables[e->table], e,
			    (uint32_t)wasm_expr(in, &e->at), 0, e->n);
		in->dropped[m->ndatas + i] = e->mode != PART_PASSIVE;
	}
	for (i = 0; i < m->ndatas; i++) {
		const struct wdata *d = &m->datas[i];

		if (d->mode != PART_ACTIVE)
			continue;
		wasm_mem_init(J, in->memory, d, (uint32_t)wasm_expr(in, &d->at),
		    0, d->n);
		in->dropped[i] = 1;
	}
	if (m->has_start)
		js_call(J, func_js(J, in->funcs[m->start]), JS_UNDEF, 0, NULL);
	return JS_UNDEF;
}

/* exports(instance): in the module's order */
FN(fn_exports)
{
	struct winst *in = host_of(J, ARG(0), &inst_class);
	const struct wmodule *m = in->m;
	struct js_arr *r = js_arr_new(J, m->nexports);
	uint32_t i;

	(void)self;
	for (i = 0; i < m->nexports; i++) {
		const struct wexport *e = &m->exports[i];

		js_push(J, r, e->kind == K_FUNC ? func_js(J, in->funcs[e->at]) :
		    js_from_obj(e->kind == K_TABLE ? in->tables[e->at]->o :
		    e->kind == K_MEMORY ? in->memory->o : in->globals[
		    e->at]->o));
	}
	return js_from_obj(r);
}

static struct wlimits
limits_of(js *J, jsv min, jsv max)
{
	struct wlimits l = { .min = (uint32_t)js_to_num(J, min) };

	if (max != JS_UNDEF) {
		l.ends = true;
		l.max = (uint32_t)js_to_num(J, max);
	}
	return l;
}

/* memory(least, most) */
FN(fn_memory)
{
	(void)self;
	return js_from_obj(mem_new(J, limits_of(J, ARG(0), ARG(1)))->o);
}

FN(fn_buffer)
{
	struct wmem *m = host_of(J, ARG(0), &mem_class);

	(void)self;
	if (m->buffer == NULL) {
		m->buffer = js_buffer(J, 0);
		m->buffer->p = m->p;
		m->buffer->n = m->n;
		m->buffer->lent = m->o;
	}
	return js_from_obj(m->buffer);
}

FN(fn_grow)
{
	struct wmem *m = host_of(J, ARG(0), &mem_class);

	(void)self;
	return js_num((double)wasm_grow(J, m, (uint32_t)js_to_num(J, ARG(1))));
}

/* table(type, least, most, first) */
FN(fn_table)
{
	uint8_t type = (uint8_t)js_to_num(J, ARG(0));
	uint64_t v = to_slot(J, type, ARG(3));

	(void)self;
	return js_from_obj(table_new(J, type, limits_of(J, ARG(1), ARG(2)),
	    v)->o);
}

/* item(table, place[, new value]): undefined if there's no such place */
FN(fn_item)
{
	struct wtable *t = host_of(J, ARG(0), &table_class);
	double at = js_to_num(J, ARG(1));

	(void)self;
	if (!(at >= 0 && at < (double)t->size.min))
		js_fail(J, P_RANGE_ERROR, "WebAssembly.Table: invalid address "
		    "%.0f in a table of size %u", at, t->size.min);
	if (n < 3)
		return from_slot(J, t->type, t->v[(uint32_t)at]);
	t->v[(uint32_t)at] = to_slot(J, t->type, a[2]);
	return JS_UNDEF;
}

/* isFuncs(table): are functions in it? */
FN(fn_is_funcs)
{
	const struct wtable *t = host_of(J, ARG(0), &table_class);

	(void)self;
	return js_bool(t->type == T_FUNC);
}

/* growTable(table, by, with): how large it was, or -1. By 0: how large it is */
FN(fn_grow_table)
{
	struct wtable *t = host_of(J, ARG(0), &table_class);
	uint32_t by = (uint32_t)js_to_num(J, ARG(1));

	(void)self;
	return js_num((double)wasm_table_grow(J, t, by, by == 0 ? 0 :
	    to_slot(J, t->type, ARG(2))));
}

/* global(type, can it change, value) */
FN(fn_global)
{
	uint8_t type = (uint8_t)js_to_num(J, ARG(0));

	(void)self;
	return js_from_obj(global_new(J, type, js_truth(J, ARG(1)), to_slot(J,
	    type, ARG(2)))->o);
}

/* value(global[, new one]) */
FN(fn_value)
{
	struct wglobal *g = host_of(J, ARG(0), &global_class);

	(void)self;
	if (n < 2)
		return from_slot(J, g->type, g->v);
	if (!g->mut)
		js_type_error(J, "set WebAssembly.Global.value: Can't set the "
		    "value of an immutable global.");
	g->v = to_slot(J, g->type, a[1]);
	return JS_UNDEF;
}

/* errors(CompileError, LinkError, RuntimeError): what they inherit from */
FN(fn_errors)
{
	int i;

	(void)self;
	for (i = 0; i < 3; i++)
		if (js_is_obj(ARG(i)))
			J->wasm->protos[i] = js_obj(a[i]);
	return JS_UNDEF;
}

static void
mark(js *J)
{
	struct wasm *w = J->wasm;
	const uint64_t *p;
	int i;

	for (i = 0; i < 3; i++)
		js_mark_cell(J, w->protos[i]);
	js_mark_cell(J, w->keep);
	for (i = 0; i < J->wasm_depth; i++)
		js_mark_cell(J, w->frames[i].f->inst->o);
	for (p = w->stack; p < J->wasm_sp; p++)
		js_mark_maybe(J, *p);
}

static void
gone(js *J)
{
	free(J->wasm->stack);
	free(J->wasm->frames);
	free(J->wasm);
}

void
wasm_install(js *J, struct js_obj *to)
{
	static const struct js_def all[] = {
		{ "module", fn_module, 4, 0, 0 }, { "about", fn_about, 1, 0, 0 },
		{ "custom", fn_custom, 2, 0, 0 },
		{ "instance", fn_instance, 2, 0, 0 },
		{ "start", fn_start, 1, 0, 0 },
		{ "exports", fn_exports, 1, 0, 0 },
		{ "memory", fn_memory, 2, 0, 0 },
		{ "buffer", fn_buffer, 1, 0, 0 }, { "grow", fn_grow, 2, 0, 0 },
		{ "table", fn_table, 4, 0, 0 }, { "item", fn_item, 3, 0, 0 },
		{ "growTable", fn_grow_table, 3, 0, 0 },
		{ "isFuncs", fn_is_funcs, 1, 0, 0 },
		{ "global", fn_global, 3, 0, 0 },
		{ "value", fn_value, 2, 0, 0 },
		{ "errors", fn_errors, 3, 0, 0 },
	};
	struct js_obj *o = js_obj_new(J, P_OBJECT);
	struct wasm *w = xcalloc(1, sizeof(*w));

	if (js_fast_more[0] != NULL && wasm_fast_none() == NULL)
		wasm_fast_room(js_fast_more[0], js_fast_more[1], JS_FAST_MORE);
	js_defs(J, o, all, COUNT(all));
	js_put_text(J, js_from_obj(to), "wasm", js_from_obj(o));
	/* None of this takes real memory until it's used. */
	w->stack = xcalloc(WASM_STACK, 8);
	w->end = w->stack + WASM_STACK;
	w->frames = xcalloc(WASM_FRAMES, sizeof(*w->frames));
	J->wasm = w;
	J->wasm_mark = mark;
	J->wasm_high = w->end - 1100;
	J->wasm_low = J->c_stack - J->c_most;
	J->wasm_gone = gone;
}
