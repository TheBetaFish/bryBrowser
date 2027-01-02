/* SPDX-License-Identifier: 0BSD */
/* What happens later: promises, functions that wait, generators, and modules,
 * which wait for each other */
#include <stdio.h>
#include <stdlib.h>

#include "jsint.h"

#define FN(name) static jsv name(js *J, jsv self, int n, jsv *a)

/* ---- Jobs ---- */

void
js_job(js *J, void (*run)(js *J, jsv *v), jsv a, jsv b, jsv c, jsv d)
{
	struct js_job *j;

	if (J->njobs == J->jobs_room) {
		J->jobs_room = J->jobs_room * 2 + 64;
		J->jobs = xrealloc(J->jobs, (size_t)J->jobs_room *
		    sizeof(*J->jobs));
	}
	j = &J->jobs[J->njobs++];
	j->run = run;
	j->v[0] = a;
	j->v[1] = b;
	j->v[2] = c;
	j->v[3] = d;
	j->v[4] = JS_UNDEF;
}

static jsv
run_job(js *J, void *with)
{
	struct js_job *j = with;

	j->run(J, j->v);
	return JS_UNDEF;
}

void
js_jobs(js *J)
{
	while (J->job_at < J->njobs && !J->fatal) {
		struct js_job j = J->jobs[J->job_at++];
		jsv error;

		if (!js_try(J, run_job, &j, NULL, &error) && !J->fatal &&
		    J->report != NULL)
			J->report(J, error);
		if (J->job_at == J->njobs)
			J->job_at = J->njobs = 0;
		else if (J->job_at > 1000) {
			memmove(J->jobs, J->jobs + J->job_at, (size_t)(J->njobs
			    - J->job_at) * sizeof(*J->jobs));
			J->njobs -= J->job_at;
			J->job_at = 0;
		}
	}
	if (J->fatal)
		J->job_at = J->njobs = 0;
}

/* ---- Promises ---- */

static struct js_promise *
promise_make(js *J, struct js_obj *proto)
{
	struct js_promise *p = js_obj_make(J, OBJ_PROMISE, sizeof(*p), proto);

	p->value = JS_UNDEF;
	return p;
}

jsv
js_promise(js *J)
{
	return js_from_obj(promise_make(J, J->protos[P_PROMISE]));
}

/* Who waits for a promise is told by a job: what to call, what with, and the
 * promise that's settled by it. Instead of a function, it can be a function
 * that waits: a generator inside. */
enum { CAP_PROMISE, CAP_RESOLVE, CAP_REJECT, CAP_COUNT };

static void
settle(js *J, jsv cap, bool well, jsv v)
{
	if (cap == JS_UNDEF)
		return;
	if (js_is(cap, OBJ_PROMISE)) {
		if (well)
			js_resolve(J, cap, v);
		else
			js_reject(J, cap, v);
		return;
	}
	js_call(J, ((struct js_values *)js_ptr(cap))->v[well ? CAP_RESOLVE :
	    CAP_REJECT], JS_UNDEF, 1, &v);
}

struct told { jsv f, v; };

static jsv
tell(js *J, void *with)
{
	struct told *t = with;

	return js_call(J, t->f, JS_UNDEF, 1, &t->v);
}

static void
reaction(js *J, jsv *v)
{
	struct told t = { v[0], v[1] };
	bool well = v[3] == JS_TRUE;
	jsv r, error;

	if (js_is(v[0], OBJ_GEN)) {
		js_async_step(J, js_ptr(v[0]), well ? GO_ON : GO_THROW, v[1]);
		return;
	}
	if (v[0] == JS_UNDEF)
		settle(J, v[2], well, v[1]);
	else if (js_try(J, tell, &t, &r, &error))
		settle(J, v[2], true, r);
	else if (J->fatal)
		js_throw(J, error);
	else
		settle(J, v[2], false, error);
}

static void
promise_end(js *J, struct js_promise *p, int state, jsv v)
{
	int i;

	if (p->state != 0)
		return;
	p->state = state;
	p->value = v;
	if (state == 2 && !p->handled) {
		if (J->nlost == J->lost_room) {
			J->lost_room = J->lost_room * 2 + 16;
			J->lost = xrealloc(J->lost, (size_t)J->lost_room *
			    sizeof(*J->lost));
		}
		J->lost[J->nlost++] = js_from_obj(p);
	}
	for (i = 0; i < p->nthen; i++)
		js_job(J, reaction, p->then[i * 3 + (state == 2)], v, p->then[i
		    * 3 + 2], js_bool(state == 1));
	js_memory(J, p->then, (size_t)p->then_room * 3 * sizeof(jsv), 0);
	p->then = NULL;
	p->nthen = p->then_room = 0;
}

void
js_reject(js *J, jsv promise, jsv v)
{
	promise_end(J, js_ptr(promise), 2, v);
}

static jsv resolvers(js *J, jsv promise);

/* Something else that has a then() */
static void
thenable(js *J, jsv *v)
{
	struct js_values *two = js_ptr(resolvers(J, v[0]));
	struct js_trap t;

	if (JS_CATCH(J, t)) {
		jsv e = J->error;

		js_caught(J, &t);
		if (J->fatal)
			js_throw(J, e);
		js_call(J, two->v[CAP_REJECT], JS_UNDEF, 1, &e);
		return;
	}
	js_call(J, v[2], v[1], 2, &two->v[CAP_RESOLVE]);
	js_caught(J, &t);
}

static jsv
get_then(js *J, void *with)
{
	return js_get(J, *(jsv *)with, NAME(then));
}

void
js_resolve(js *J, jsv promise, jsv v)
{
	jsv f, error;

	if (v == promise) {
		js_reject(J, promise, js_error_make(J, P_TYPE_ERROR,
		    "Chaining cycle detected for promise #<Promise>"));
		return;
	}
	if (!js_is_obj(v)) {
		promise_end(J, js_ptr(promise), 1, v);
		return;
	}
	if (!js_try(J, get_then, &v, &f, &error)) {
		js_reject(J, promise, error);
		return;
	}
	if (js_calls(f))
		js_job(J, thenable, promise, v, f, JS_UNDEF);
	else
		promise_end(J, js_ptr(promise), 1, v);
}

/* The two functions that settle a promise: only the first call counts. */
FN(resolver)
{
	struct js_values *d = js_ptr(J->callee->data);
	bool well = J->callee->magic == 0;

	(void)self;
	if (d->v[1] == JS_TRUE)
		return JS_UNDEF;
	d->v[1] = JS_TRUE;
	if (well)
		js_resolve(J, d->v[0], ARG(0));
	else
		js_reject(J, d->v[0], ARG(0));
	return JS_UNDEF;
}

static struct js_values *
values(js *J, uint32_t n)
{
	struct js_values *v = js_cell(J, CELL_VALUES, sizeof(*v) + sizeof(jsv)
	    * n);
	uint32_t i;

	v->c.len = n;
	for (i = 0; i < n; i++)
		v->v[i] = JS_UNDEF;
	return v;
}

static jsv
resolvers(js *J, jsv promise)
{
	struct js_values *d = values(J, 2), *cap = values(J, CAP_COUNT);
	struct js_fn *f;

	d->v[0] = promise;
	cap->v[CAP_PROMISE] = promise;
	f = js_fn_data(J, resolver, 1, js_of(JT_CELL, d));
	cap->v[CAP_RESOLVE] = js_from_obj(f);
	f = js_fn_data(J, resolver, 1, js_of(JT_CELL, d));
	f->magic = 1;
	cap->v[CAP_REJECT] = js_from_obj(f);
	return js_of(JT_CELL, cap);
}

void
js_then(js *J, jsv promise, jsv done, jsv failed, jsv next)
{
	struct js_promise *p = js_ptr(promise);
	int i;

	if (p->state != 0) {
		js_job(J, reaction, p->state == 1 ? done : failed, p->value,
		    next, js_bool(p->state == 1));
		if (p->state == 2 && !p->handled)
			for (i = 0; i < J->nlost; i++)
				if (J->lost[i] == promise) {
					J->lost[i] = J->lost[--J->nlost];
					break;
				}
	} else {
		if (p->nthen == p->then_room) {
			int room = p->then_room * 2 + 1;

			p->then = js_memory(J, p->then, (size_t)p->then_room *
			    3 * sizeof(jsv), (size_t)room * 3 * sizeof(jsv));
			p->then_room = room;
		}
		p->then[p->nthen * 3] = done;
		p->then[p->nthen * 3 + 1] = failed;
		p->then[p->nthen++ * 3 + 2] = next;
	}
	p->handled = true;
}

FN(cap_take)
{
	struct js_values *cap = js_ptr(J->callee->data);

	(void)self;
	if (cap->v[CAP_RESOLVE] != JS_UNDEF || cap->v[CAP_REJECT] != JS_UNDEF)
		js_type_error(J, "Promise executor has already been invoked "
		    "with non-undefined arguments");
	cap->v[CAP_RESOLVE] = ARG(0);
	cap->v[CAP_REJECT] = ARG(1);
	return JS_UNDEF;
}

/* A promise made by c, and how to settle it: one of ours, or a cell */
static jsv
capability(js *J, jsv c)
{
	struct js_values *cap;
	jsv f;

	if (c == J->promise_ctor)
		return js_promise(J);
	if (!js_is_obj(c) || !(js_obj(c)->c.flags & OBJ_BUILDS))
		js_type_error(J, "%s is not a constructor", js_say(J, c));
	cap = values(J, CAP_COUNT);
	f = js_from_obj(js_fn_data(J, cap_take, 2, js_of(JT_CELL, cap)));
	cap->v[CAP_PROMISE] = js_construct(J, c, 1, &f, c);
	if (!js_calls(cap->v[CAP_RESOLVE]) || !js_calls(cap->v[CAP_REJECT]))
		js_type_error(J, "Promise resolve or reject function is not "
		    "callable");
	return js_of(JT_CELL, cap);
}

static jsv
cap_promise(jsv cap)
{
	return js_is_obj(cap) ? cap : ((struct js_values *)js_ptr(cap))->v[
	    CAP_PROMISE];
}

static jsv
promise_resolve(js *J, jsv c, jsv v)
{
	jsv cap;

	if (js_is(v, OBJ_PROMISE) && js_get(J, v, NAME(constructor)) == c)
		return v;
	cap = capability(J, c);
	settle(J, cap, true, v);
	return cap_promise(cap);
}

jsv
js_promise_of(js *J, jsv v)
{
	return promise_resolve(J, J->promise_ctor, v);
}

struct builds { jsv f; struct js_values *two; };

static jsv
run_builder(js *J, void *with)
{
	struct builds *b = with;

	return js_call(J, b->f, JS_UNDEF, 2, &b->two->v[CAP_RESOLVE]);
}

FN(promise_new)
{
	struct builds b;
	jsv p, error;

	(void)self;
	if (J->target == JS_UNDEF)
		js_type_error(J, "Promise constructor cannot be invoked "
		    "without 'new'");
	if (!js_calls(ARG(0)))
		js_type_error(J, "Promise resolver %s is not a function",
		    js_say(J, ARG(0)));
	p = js_from_obj(promise_make(J, js_proto_for(J, J->target,
	    P_PROMISE)));
	b.f = a[0];
	b.two = js_ptr(resolvers(J, p));
	if (!js_try(J, run_builder, &b, NULL, &error)) {
		if (J->fatal)
			js_throw(J, error);
		js_call(J, b.two->v[CAP_REJECT], JS_UNDEF, 1, &error);
	}
	return p;
}

static jsv
species(js *J, jsv o)
{
	jsv c = js_get(J, o, NAME(constructor));

	if (c == JS_UNDEF || c == J->promise_ctor)
		return J->promise_ctor;
	if (!js_is_obj(c))
		js_type_error(J, "The .constructor property is not an "
		    "object");
	c = js_get(J, c, SYM(species));
	return js_is_none(c) ? J->promise_ctor : c;
}

FN(promise_then)
{
	jsv cap;

	if (!js_is(self, OBJ_PROMISE))
		js_type_error(J, "Method Promise.prototype.then called on "
		    "incompatible receiver %s", js_say(J, self));
	cap = capability(J, species(J, self));
	js_then(J, self, js_calls(ARG(0)) ? a[0] : JS_UNDEF, js_calls(ARG(1))
	    ? a[1] : JS_UNDEF, cap);
	return cap_promise(cap);
}

FN(promise_catch)
{
	jsv args[2] = { JS_UNDEF, ARG(0) };

	return js_invoke(J, self, NAME(then), 2, args);
}

FN(give_back)
{
	(void)self, (void)n, (void)a;
	if (J->callee->magic == 1)
		js_throw(J, J->callee->data);
	return J->callee->data;
}

/* finally: call it, wait for it, and go on with what was there before. */
FN(after_all)
{
	struct js_values *d = js_ptr(J->callee->data);
	int magic = J->callee->magic;
	jsv r = js_call(J, d->v[0], JS_UNDEF, 0, NULL), p;
	struct js_fn *f;

	(void)self;
	p = promise_resolve(J, d->v[1], r);
	f = js_fn_data(J, give_back, 0, ARG(0));
	f->magic = (uint8_t)magic;
	r = js_from_obj(f);
	return js_invoke(J, p, NAME(then), 1, &r);
}

FN(promise_finally)
{
	jsv args[2] = { ARG(0), ARG(0) }, c;
	int i;

	if (!js_is_obj(self))
		js_type_error(J, "Promise.prototype.finally called on a "
		    "non-object");
	c = species(J, self);
	if (js_calls(args[0]))
		for (i = 0; i < 2; i++) {
			struct js_values *d = values(J, 2);
			struct js_fn *f;

			d->v[0] = ARG(0);
			d->v[1] = c;
			f = js_fn_data(J, after_all, 1, js_of(JT_CELL, d));
			f->magic = (uint8_t)i;
			args[i] = js_from_obj(f);
		}
	return js_invoke(J, self, NAME(then), 2, args);
}

FN(promise_of)
{
	jsv cap;

	if (!js_is_obj(self))
		js_type_error(J, "PromiseResolve called on non-object");
	if (J->callee->magic == 0)
		return promise_resolve(J, self, ARG(0));
	cap = capability(J, self);
	settle(J, cap, false, ARG(0));
	return cap_promise(cap);
}

FN(promise_with)
{
	jsv cap = capability(J, self);
	struct js_obj *o = js_obj_new(J, P_OBJECT);
	struct js_values *v;

	(void)n, (void)a;
	if (js_is_obj(cap))
		cap = resolvers(J, cap);
	v = js_ptr(cap);
	js_add(J, o, NAME(promise), v->v[CAP_PROMISE], PW | PE | PC);
	js_add(J, o, NAME(resolve), v->v[CAP_RESOLVE], PW | PE | PC);
	js_add(J, o, NAME(reject), v->v[CAP_REJECT], PW | PE | PC);
	return js_from_obj(o);
}

struct calls { jsv f; int n; jsv *a; };

static jsv
run_call(js *J, void *with)
{
	struct calls *c = with;

	return js_call(J, c->f, JS_UNDEF, c->n, c->a);
}

FN(promise_try)
{
	jsv cap = capability(J, self), r, error;
	struct calls c = { ARG(0), n > 1 ? n - 1 : 0, a + 1 };

	if (js_try(J, run_call, &c, &r, &error))
		settle(J, cap, true, r);
	else if (J->fatal)
		js_throw(J, error);
	else
		settle(J, cap, false, error);
	return cap_promise(cap);
}

/* ---- Several promises ---- */

enum { ALL, SETTLED, ANY, RACE };
enum { M_CAP, M_LIST, M_LEFT, M_KIND, M_COUNT };	/* shared by all */
enum { E_MANY, E_INDEX, E_CALLED, E_COUNT };		/* one of them */

static void
many_done(js *J, struct js_values *m)
{
	double left = js_double(m->v[M_LEFT]) - 1;

	m->v[M_LEFT] = js_num(left);
	if (left > 0)
		return;
	if (js_double(m->v[M_KIND]) == ANY) {
		jsv e = js_error_make(J, P_AGGREGATE_ERROR,
		    "All promises were rejected");

		js_def(J, js_obj(e), NAME(errors), m->v[M_LIST], PW | PC);
		settle(J, m->v[M_CAP], false, e);
	} else
		settle(J, m->v[M_CAP], true, m->v[M_LIST]);
}

FN(many_one)
{
	struct js_values *e = js_ptr(J->callee->data), *m = js_ptr(e->v[
	    E_MANY]);
	bool well = J->callee->magic == 0;
	jsv v = ARG(0);

	(void)self;
	if (e->v[E_CALLED] == JS_TRUE)
		return JS_UNDEF;
	e->v[E_CALLED] = JS_TRUE;
	if (js_double(m->v[M_KIND]) == SETTLED) {
		struct js_obj *o = js_obj_new(J, P_OBJECT);

		js_add(J, o, NAME(status), js_text(J, well ? "fulfilled" :
		    "rejected"), PW | PE | PC);
		js_add(J, o, well ? NAME(value) : NAME(reason), v, PW | PE |
		    PC);
		v = js_from_obj(o);
	}
	js_def(J, js_obj(m->v[M_LIST]), e->v[E_INDEX], v, PW | PE | PC);
	many_done(J, m);
	return JS_UNDEF;
}

struct many { jsv self, from, cap; int kind; struct js_walk w; };

static jsv
run_many(js *J, void *with)
{
	struct many *x = with;
	struct js_values *m = values(J, M_COUNT);
	jsv resolve = js_get(J, x->self, NAME(resolve)), v, two[2];
	double i = 0;

	if (!js_calls(resolve))
		js_type_error(J, "Promise resolve or reject function is not "
		    "callable");
	if (js_is_obj(x->cap)) {
		struct js_values *c = js_ptr(resolvers(J, x->cap));

		two[0] = c->v[CAP_RESOLVE];
		two[1] = c->v[CAP_REJECT];
	} else {
		struct js_values *c = js_ptr(x->cap);

		two[0] = c->v[CAP_RESOLVE];
		two[1] = c->v[CAP_REJECT];
	}
	m->v[M_CAP] = x->cap;
	m->v[M_LIST] = js_from_obj(js_arr_new(J, 0));
	m->v[M_LEFT] = js_num(1);
	m->v[M_KIND] = js_num(x->kind);
	js_walk(J, &x->w, x->from);
	while (js_walk_next(J, &x->w, &v)) {
		jsv p = js_call(J, resolve, x->self, 1, &v), args[2];

		args[0] = two[0];
		args[1] = two[1];
		if (x->kind != RACE) {
			struct js_values *e = values(J, E_COUNT);
			struct js_fn *f;

			js_push(J, js_ptr(m->v[M_LIST]), JS_UNDEF);
			e->v[E_MANY] = js_of(JT_CELL, m);
			e->v[E_INDEX] = js_num(i++);
			f = js_fn_data(J, many_one, 1, js_of(JT_CELL, e));
			if (x->kind != ANY)
				args[0] = js_from_obj(f);
			if (x->kind != ALL) {
				if (x->kind == SETTLED)
					f = js_fn_data(J, many_one, 1, js_of(
					    JT_CELL, e));
				f->magic = 1;
				args[1] = js_from_obj(f);
			}
			m->v[M_LEFT] = js_num(js_double(m->v[M_LEFT]) + 1);
		}
		js_invoke(J, p, NAME(then), 2, args);
	}
	if (x->kind != RACE)
		many_done(J, m);
	return JS_UNDEF;
}

FN(promise_many)
{
	struct many x = { .self = self, .from = ARG(0), .kind =
	    J->callee->magic };
	jsv error;

	x.w.iter = JS_UNDEF;
	x.cap = capability(J, self);
	if (!js_try(J, run_many, &x, NULL, &error)) {
		if (J->fatal)
			js_throw(J, error);
		js_walk_end(J, &x.w);
		settle(J, x.cap, false, error);
	}
	return cap_promise(x.cap);
}

/* ---- Functions that wait ---- */

struct resumes { struct js_gen *g; int how; jsv v; };

static jsv
run_resume(js *J, void *with)
{
	struct resumes *r = with;

	return js_resume(J, r->g, r->how, r->v);
}

/* It hasn't got further than its parameters. */
static bool
fresh(const struct js_gen *g)
{
	return g->state == GEN_YIELD && (g->fn->code->ins[g->pc] & 255) ==
	    OP_INITIAL;
}

static void drain(js *J, struct js_gen *g);
static void answer(js *J, struct js_gen *g, int how, jsv v);

/* Go on with it, now that what it waited for is there. */
void
js_async_step(js *J, struct js_gen *g, int how, jsv v)
{
	struct resumes r = { g, how, v };
	jsv out, error, p;

	if (g->fn->code->generator) {
		answer(J, g, how, v);
		drain(J, g);
		return;
	}
	for (;;) {
		if (!js_try(J, run_resume, &r, &out, &error)) {
			g->state = GEN_DONE;
			if (J->fatal)
				js_throw(J, error);
			js_reject(J, g->promise, error);
			return;
		}
		if (g->state == GEN_DONE) {
			js_resolve(J, g->promise, out);
			return;
		}
		r.v = out;
		if (js_is(out, OBJ_PROMISE)) {
			struct js_trap t;

			if (JS_CATCH(J, t)) {
				js_caught(J, &t);
				r.how = GO_THROW;
				r.v = J->error;
				continue;
			}
			p = js_promise_of(J, out);
			js_caught(J, &t);
		} else
			p = js_promise_of(J, out);
		js_then(J, p, js_from_obj(g), js_from_obj(g), JS_UNDEF);
		return;
	}
}

jsv
js_async_start(js *J, struct js_gen *g)
{
	jsv p = js_promise(J);

	g->promise = p;
	js_async_step(J, g, GO_ON, JS_HOLE);
	return p;
}

/* ---- Generators ---- */

FN(gen_resume)
{
	struct js_gen *g;
	int how = J->callee->magic;
	jsv v, r;

	if (!js_is(self, OBJ_GEN) || ((struct js_gen *)js_ptr(self))->async)
		js_type_error(J, "%s method called on incompatible receiver "
		    "%s", how == GO_ON ? "next" : how == GO_THROW ? "throw" :
		    "return", js_say(J, self));
	g = js_ptr(self);
	if (g->state == GEN_RUNS)
		js_type_error(J, "Generator is already running");
	v = ARG(0);
	if (how != GO_ON && fresh(g))
		g->state = GEN_DONE;
	if (g->state == GEN_DONE) {
		if (how == GO_THROW)
			js_throw(J, v);
		return js_result(J, how == GO_BACK ? v : JS_UNDEF, true);
	}
	r = js_resume(J, g, how, fresh(g) ? JS_HOLE : v);
	return g->state == GEN_DONE ? js_result(J, r, true) : r;
}

/* The first one in the queue gets its answer. */
static void
tell_first(js *J, struct js_gen *g, bool well, jsv v)
{
	struct js_arr *q = g->queue;
	jsv p = q->v[2];

	memmove(q->v, q->v + 3, (q->n - 3) * sizeof(jsv));
	q->n -= 3;
	q->length = q->n;
	if (well)
		js_resolve(J, p, v);
	else
		js_reject(J, p, v);
}

/* Let it run until it waits or has something. */
static void
answer(js *J, struct js_gen *g, int how, jsv v)
{
	struct resumes r = { g, how, v };
	jsv out, error;

	for (;;) {
		struct js_trap t;
		jsv p;

		if (!js_try(J, run_resume, &r, &out, &error)) {
			g->state = GEN_DONE;
			if (J->fatal)
				js_throw(J, error);
			tell_first(J, g, false, error);
			return;
		}
		if (g->state != GEN_AWAIT) {
			tell_first(J, g, true, js_result(J, out, g->state ==
			    GEN_DONE));
			return;
		}
		if (JS_CATCH(J, t)) {
			js_caught(J, &t);
			r.how = GO_THROW;
			r.v = J->error;
			continue;
		}
		p = js_promise_of(J, out);
		js_caught(J, &t);
		js_then(J, p, js_from_obj(g), js_from_obj(g), JS_UNDEF);
		return;
	}
}

/* return(v) after its end: v is waited for. */
FN(gen_after)
{
	struct js_gen *g = js_ptr(J->callee->data);
	bool well = J->callee->magic == 0;

	(void)self;
	g->draining = false;
	tell_first(J, g, well, well ? js_result(J, ARG(0), true) : ARG(0));
	drain(J, g);
	return JS_UNDEF;
}

static void
drain(js *J, struct js_gen *g)
{
	while (g->queue != NULL && g->queue->n > 0 && !g->draining && (g->state
	    == GEN_YIELD || g->state == GEN_DONE)) {
		int how = (int)js_double(g->queue->v[0]);
		jsv v = g->queue->v[1];

		js_tick(J);
		if (how != GO_ON && fresh(g))
			g->state = GEN_DONE;
		if (g->state == GEN_DONE) {
			struct js_fn *f[2];
			struct js_trap t;
			jsv p;
			int i;

			if (how != GO_BACK) {
				tell_first(J, g, how == GO_ON, how == GO_ON ?
				    js_result(J, JS_UNDEF, true) : v);
				continue;
			}
			g->draining = true;
			if (JS_CATCH(J, t)) {
				js_caught(J, &t);
				g->draining = false;
				tell_first(J, g, false, J->error);
				continue;
			}
			p = js_promise_of(J, v);
			for (i = 0; i < 2; i++) {
				f[i] = js_fn_data(J, gen_after, 1,
				    js_from_obj(g));
				f[i]->magic = (uint8_t)i;
			}
			js_caught(J, &t);
			js_then(J, p, js_from_obj(f[0]), js_from_obj(f[1]),
			    JS_UNDEF);
			return;
		}
		answer(J, g, how, fresh(g) ? JS_HOLE : v);
	}
}

FN(async_gen_resume)
{
	jsv p = js_promise(J);
	struct js_gen *g;

	if (!js_is(self, OBJ_GEN) || !((struct js_gen *)js_ptr(self))->async ||
	    !((struct js_gen *)js_ptr(self))->fn->code->generator) {
		js_reject(J, p, js_error_make(J, P_TYPE_ERROR, "method called "
		    "on incompatible receiver"));
		return p;
	}
	g = js_ptr(self);
	if (g->queue == NULL)
		g->queue = js_arr_new(J, 3);
	js_push(J, g->queue, js_num(J->callee->magic));
	js_push(J, g->queue, ARG(0));
	js_push(J, g->queue, p);
	if (g->queue->n == 3)
		drain(J, g);
	return p;
}

/* ---- for await over something ordinary ---- */

FN(as_result)
{
	(void)self;
	return js_result(J, ARG(0), J->callee->magic != 0);
}

/* What it gives can be a promise: wait for it. */
static jsv
wait_result(js *J, jsv r, jsv p)
{
	jsv v;
	struct js_fn *f;

	if (!js_is_obj(r))
		js_type_error(J, "Iterator result %s is not an object",
		    js_say(J, r));
	f = js_fn_data(J, as_result, 1, JS_UNDEF);
	f->magic = js_truth(J, js_get(J, r, NAME(done)));
	v = js_promise_of(J, js_get(J, r, NAME(value)));
	js_then(J, v, js_from_obj(f), JS_UNDEF, p);
	return p;
}

struct wrapped { jsv iter, next, v; int how, n; jsv p; };

static jsv
run_wrapped(js *J, void *with)
{
	struct wrapped *w = with;
	jsv f = w->next;

	if (w->how != GO_ON) {
		f = js_get(J, w->iter, w->how == GO_THROW ? J->names[
		    N_throw_] : J->names[N_return_]);
		if (js_is_none(f)) {
			if (w->how == GO_BACK) {
				js_resolve(J, w->p, js_result(J, w->v, true));
				return w->p;
			}
			js_shut(J, &w->iter, w->next, false);
			js_type_error(J, "The iterator does not provide a "
			    "'throw' method");
		}
	}
	return wait_result(J, js_call(J, f, w->iter, w->n, &w->v), w->p);
}

FN(wrapped_do)
{
	struct js_values *d = js_ptr(J->callee->data);
	struct wrapped w = { d->v[0], d->v[1], ARG(0), J->callee->magic, n > 0,
	    js_promise(J) };
	jsv error;

	(void)self;
	if (!js_try(J, run_wrapped, &w, NULL, &error)) {
		if (J->fatal)
			js_throw(J, error);
		js_reject(J, w.p, error);
	}
	return w.p;
}

jsv
js_async_iter(js *J, jsv of, jsv *next)
{
	jsv f = js_is_none(of) ? JS_UNDEF : js_get(J, of, SYM(asyncIterator)),
	    it;
	struct js_values *d;
	struct js_obj *o;
	int i;

	if (!js_is_none(f)) {
		it = js_call(J, f, of, 0, NULL);
		if (!js_is_obj(it))
			js_type_error(J, "Result of the Symbol.asyncIterator "
			    "method is not an object");
		*next = js_get(J, it, NAME(next));
		return it;
	}
	f = js_is_none(of) ? JS_UNDEF : js_get(J, of, SYM(iterator));
	if (!js_calls(f))
		js_type_error(J, "%s is not async iterable", js_say(J, of));
	it = js_call(J, f, of, 0, NULL);
	if (!js_is_obj(it))
		js_type_error(J, "Result of the Symbol.iterator method is not "
		    "an object");
	d = values(J, 2);
	d->v[0] = it;
	d->v[1] = js_get(J, it, NAME(next));
	o = js_obj_new(J, P_ASYNC_ITERATOR);
	for (i = 0; i < 3; i++) {
		struct js_fn *w = js_fn_data(J, wrapped_do, 1, js_of(JT_CELL,
		    d));

		w->magic = (uint8_t)i;
		js_add(J, o, i == GO_ON ? NAME(next) : i == GO_THROW ?
		    J->names[N_throw_] : J->names[N_return_], js_from_obj(w),
		    PW | PC);
		if (i == GO_ON)
			*next = js_from_obj(w);
	}
	return js_from_obj(o);
}

/* ---- Modules ---- */

struct js_module *
js_module_new(js *J, const char *url)
{
	struct js_module *m = xcalloc(1, sizeof(*m));

	m->url = xstrdup(url);
	m->space = m->promise = m->ran = m->error = m->meta = JS_UNDEF;
	m->next = J->modules;
	J->modules = m;
	return m;
}

struct js_module *
js_module_get(js *J, const char *url)
{
	struct js_module *m;

	for (m = J->modules; m != NULL; m = m->next)
		if (!m->inside && strcmp(m->url, url) == 0)
			return m;
	m = js_module_new(J, url);
	if (J->module_want != NULL)
		J->module_want(J, m);
	else
		js_module_failed(J, m, "Modules can't be loaded here");
	return m;
}

void
js_modules_mark(js *J)
{
	struct js_module *m;
	int i;

	for (m = J->modules; m != NULL; m = m->next) {
		js_mark_cell(J, m->source);
		js_mark_cell(J, m->code);
		js_mark_cell(J, m->fn);
		js_mark_cell(J, m->gen);
		js_mark(J, m->space);
		js_mark(J, m->promise);
		js_mark(J, m->ran);
		js_mark(J, m->error);
		js_mark(J, m->meta);
		for (i = 0; i < m->nimports; i++) {
			js_mark(J, m->imports[i].from);
			js_mark(J, m->imports[i].name);
		}
		for (i = 0; i < m->nexports; i++) {
			js_mark(J, m->exports[i].as);
			js_mark(J, m->exports[i].name);
		}
		for (i = 0; i < m->nasks; i++)
			js_mark(J, m->asks[i]);
	}
}

void
js_modules_free(js *J)
{
	struct js_module *m;

	while ((m = J->modules) != NULL) {
		J->modules = m->next;
		free(m->url);
		free(m->fresh);
		free(m->imports);
		free(m->exports);
		free(m->asks);
		free(m->asked);
		free(m);
	}
}

/* The box with the variable that another module gives out under this name.
 * NULL if there's none; *twice if there's more than one. */
static struct js_box *
exported(js *J, struct js_module *m, jsv name, int deep, bool *twice)
{
	struct js_box *found = NULL, *b;
	int i, k;

	if (deep > 100)
		return NULL;
	for (i = 0; i < m->nexports; i++) {
		struct mod_export *e = &m->exports[i];

		if (e->as != name)
			continue;
		if (e->from >= 0) {
			if (e->name != JS_HOLE)
				return exported(J, m->asked[e->from], e->name,
				    deep + 1, twice);
			b = js_cell(J, CELL_BOX, sizeof(*b));
			b->v = js_module_space(J, m->asked[e->from]);
			return b;
		}
		/* It may have got it from somewhere else itself. */
		for (k = 0; k < m->nimports; k++)
			if (m->imports[k].up == e->up && m->imports[k].name !=
			    JS_HOLE)
				return exported(J, m->imports[k].m,
				    m->imports[k].name, deep + 1, twice);
		return m->fn->up[e->up];
	}
	if (name == J->names[N_default_])
		return NULL;
	for (i = 0; i < m->nexports; i++) {
		struct mod_export *e = &m->exports[i];

		if (e->as != JS_HOLE)
			continue;
		b = exported(J, m->asked[e->from], name, deep + 1, twice);
		if (b != NULL && found != NULL && b != found)
			*twice = true;
		if (b != NULL)
			found = b;
	}
	return found;
}

static void
all_names(js *J, struct js_module *m, struct js_map *names, bool star)
{
	int i;

	if (m->seen)
		return;
	m->seen = true;
	for (i = 0; i < m->nexports; i++)
		if (m->exports[i].as == JS_HOLE)
			all_names(J, m->asked[m->exports[i].from], names,
			    true);
		else if (!star || m->exports[i].as != J->names[N_default_])
			js_map_set(J, names, m->exports[i].as, JS_UNDEF);
	m->seen = false;
}

static jsv
space_get(js *J, struct js_obj *o, jsv key)
{
	struct js_host *h = (struct js_host *)o;
	struct js_entry *e;
	jsv v;

	if (js_is_sym(key))
		return JS_HOLE;
	e = js_map_find(J, js_ptr(h->v), js_key_str(J, key));
	if (e == NULL)
		return JS_HOLE;
	v = ((struct js_box *)js_ptr(e->value))->v;
	if (v == JS_HOLE)
		js_fail(J, P_REFERENCE_ERROR, "Cannot access '%s' before "
		    "initialization", js_utf8(J, js_key_str(J, key), NULL));
	return v;
}

static void
space_keys(js *J, struct js_obj *o, struct js_arr *to)
{
	struct js_map *names = js_ptr(((struct js_host *)o)->v);
	uint32_t i;

	for (i = 0; i < names->n; i++)
		js_push(J, to, js_key(J, names->e[i].key));
}

/* What import * as x gives */
jsv
js_module_space(js *J, struct js_module *m)
{
	static const struct js_host_class cls = { .name = "Module", .get =
	    space_get, .keys = space_keys };
	struct js_map *names, *map;
	struct js_arr *sorted;
	struct js_host *h;
	uint32_t i;

	if (m->space != JS_UNDEF)
		return m->space;
	map = js_map_new(J, OBJ_MAP, P_MAP);
	h = js_obj_make(J, OBJ_MODULE, sizeof(*h), NULL);
	h->c.flags |= OBJ_ODD;
	h->cls = &cls;
	h->v = js_from_obj(map);
	js_shape_alone(J, (struct js_obj *)h);
	js_add(J, (struct js_obj *)h, SYM(toStringTag), js_text(J, "Module"),
	    0);
	m->space = js_from_obj(h);
	names = js_map_new(J, OBJ_SET, P_SET);
	all_names(J, m, names, false);
	sorted = js_arr_new(J, 0);
	for (i = 0; i < names->n; i++)
		js_push(J, sorted, names->e[i].key);
	js_sort(J, sorted, JS_UNDEF);
	for (i = 0; i < sorted->n; i++) {
		bool twice = false;
		struct js_box *b = exported(J, m, sorted->v[i], 0, &twice);

		if (b != NULL && !twice)
			js_map_set(J, map, sorted->v[i], js_of(JT_CELL, b));
	}
	return m->space;
}

/* 0: something is missing yet; 1: all is there; 2: something has failed */
static int
is_here(struct js_module *m, struct js_module **bad)
{
	int i, r = 1;

	if (m->seen)
		return 1;
	if (m->state == MOD_WAITS)
		return 0;
	if (m->state == MOD_FAILED && m->code == NULL) {
		*bad = m;
		return 2;
	}
	m->seen = true;
	for (i = 0; i < m->nasks && r != 2; i++) {
		int k = m->asked[i] == NULL ? 0 : is_here(m->asked[i], bad);

		if (k == 2 || (k == 0 && r == 1))
			r = k;
	}
	return r;
}

static void
unsee(js *J)
{
	struct js_module *m;

	for (m = J->modules; m != NULL; m = m->next)
		m->seen = false;
}

/* The ones it needs come first. */
static void
in_order(struct js_module *m, struct js_module **list, int *n)
{
	int i;

	if (m->seen)
		return;
	m->seen = true;
	for (i = 0; i < m->nasks; i++)
		in_order(m->asked[i], list, n);
	list[(*n)++] = m;
}

static void
link_one(js *J, struct js_module *m)
{
	int i;

	for (i = 0; i < m->nimports; i++) {
		struct mod_import *im = &m->imports[i];
		bool twice = false;
		struct js_box *b;

		if (im->name == JS_HOLE) {
			m->fn->up[im->up]->v = js_module_space(J, im->m);
			continue;
		}
		b = exported(J, im->m, im->name, 0, &twice);
		if (b == NULL || twice)
			js_fail(J, P_SYNTAX_ERROR, "The requested module '%s' "
			    "%s '%s'", js_utf8(J, im->from, NULL), twice ?
			    "contains conflicting star exports for name" :
			    "does not provide an export named", js_utf8(J,
			    im->name, NULL));
		m->fn->up[im->up] = b;
	}
}

struct running { js *J; struct js_module *root, **list; int n; };

static jsv
link_all(js *J, void *with)
{
	struct running *r = with;
	int i, k;

	for (i = 0; i < r->n; i++) {
		struct js_module *m = r->list[i];

		if (m->state != MOD_HERE || m->fn != NULL)
			continue;
		m->fn = js_closure(J, m->code, NULL);
		m->fn->up = xcalloc((size_t)m->code->nup + 1,
		    sizeof(*m->fn->up));
		for (k = 0; k < m->code->nup; k++) {
			struct js_box *b = js_cell(J, CELL_BOX, sizeof(*b));

			b->v = m->fresh[k] ? JS_HOLE : JS_UNDEF;
			m->fn->up[k] = b;
		}
	}
	for (i = 0; i < r->n; i++)
		if (r->list[i]->state == MOD_HERE)
			link_one(J, r->list[i]);
	for (i = 0; i < r->n; i++) {
		struct js_module *m = r->list[i];

		if (m->state != MOD_HERE)
			continue;
		m->gen = js_gen_make(J, m->fn, JS_UNDEF, 0, NULL);
		js_resume(J, m->gen, GO_ON, JS_UNDEF);
		m->state = MOD_LINKED;
	}
	return JS_UNDEF;
}

static void run_from(js *J, struct js_module *root, int i);

FN(module_ran)
{
	struct js_module *m;
	struct js_values *d = js_ptr(J->callee->data);

	(void)self, (void)n, (void)a;
	for (m = J->modules; m != NULL; m = m->next)
		if (m->promise == d->v[0])
			run_from(J, m, (int)js_double(d->v[1]));
	return JS_UNDEF;
}

FN(module_broke)
{
	struct js_values *d = js_ptr(J->callee->data);

	(void)self;
	js_reject(J, d->v[0], ARG(0));
	return JS_UNDEF;
}

/* Run them one after the other, from the i-th on. */
static void
run_from(js *J, struct js_module *root, int i)
{
	struct js_module **list, *m;
	int n = 0;

	for (m = J->modules; m != NULL; m = m->next)
		n++;
	list = xcalloc((size_t)n + 1, sizeof(*list));
	n = 0;
	unsee(J);
	in_order(root, list, &n);
	unsee(J);
	for (; i < n; i++) {
		struct js_promise *p;
		struct js_values *d;

		m = list[i];
		if (m->state == MOD_LINKED) {
			m->state = MOD_RUNS;
			m->ran = js_async_start(J, m->gen);
		}
		if (!js_is(m->ran, OBJ_PROMISE))
			continue;
		p = js_ptr(m->ran);
		if (p->state == 1) {
			m->state = MOD_DONE;
			continue;
		}
		d = values(J, 2);
		d->v[0] = root->promise;
		d->v[1] = js_num(i);
		if (p->state == 2) {
			p->handled = true;
			js_then(J, m->ran, JS_UNDEF, js_from_obj(js_fn_data(J,
			    module_broke, 1, js_of(JT_CELL, d))), JS_UNDEF);
			m->error = p->value;
			m->state = MOD_FAILED;
		} else
			js_then(J, m->ran, js_from_obj(js_fn_data(J,
			    module_ran, 1, js_of(JT_CELL, d))), js_from_obj(
			    js_fn_data(J, module_broke, 1, js_of(JT_CELL,
			    d))), JS_UNDEF);
		free(list);
		return;
	}
	free(list);
	js_resolve(J, root->promise, JS_UNDEF);
}

/* Is there one that can run now? */
static void
look(js *J)
{
	struct js_module *m, *bad;
	bool again = true;

	while (again) {
		again = false;
		for (m = J->modules; m != NULL; m = m->next) {
			struct running r = { .J = J, .root = m };
			struct js_module *k;
			jsv error;
			int here, n = 0;

			if (m->promise == JS_UNDEF || m->started)
				continue;
			unsee(J);
			here = is_here(m, &bad);
			unsee(J);
			if (here == 0)
				continue;
			m->started = again = true;
			if (here == 2) {
				js_reject(J, m->promise, bad->error);
				break;
			}
			for (k = J->modules; k != NULL; k = k->next)
				n++;
			r.list = xcalloc((size_t)n + 1, sizeof(*r.list));
			in_order(m, r.list, &r.n);
			unsee(J);
			if (js_try(J, link_all, &r, NULL, &error)) {
				free(r.list);
				run_from(J, m, 0);
			} else {
				free(r.list);
				if (J->fatal)
					js_throw(J, error);
				js_reject(J, m->promise, error);
			}
			break;
		}
	}
}

struct texts { struct js_module *m; const char *text; size_t n; };

static jsv
compile_module(js *J, void *with)
{
	struct texts *t = with;
	struct js_module *m = t->m;
	int i, k;

	js_module_compile(J, m, js_source_new(J, t->text, t->n, m->url, 1));
	m->state = MOD_HERE;
	for (i = 0; i < m->nasks; i++) {
		const char *name = js_utf8(J, m->asks[i], NULL);
		char *url = J->module_url != NULL ? J->module_url(J, m->url,
		    name) : NULL;

		if (url == NULL)
			js_type_error(J, "Failed to resolve module specifier "
			    "\"%s\"", name);
		m->asked[i] = js_module_get(J, url);
		free(url);
		for (k = 0; k < m->nimports; k++)
			if (m->imports[k].from == m->asks[i])
				m->imports[k].m = m->asked[i];
	}
	return JS_UNDEF;
}

void
js_module_text(js *J, struct js_module *m, const char *text, size_t n)
{
	struct texts t = { m, text, n };
	jsv error;

	if (!js_try(J, compile_module, &t, NULL, &error)) {
		if (J->fatal)
			js_throw(J, error);
		m->state = MOD_FAILED;
		m->code = NULL;
		m->error = error;
	}
	look(J);
}

void
js_module_failed(js *J, struct js_module *m, const char *why)
{
	m->state = MOD_FAILED;
	m->error = js_error_make(J, P_TYPE_ERROR, why);
	look(J);
}

/* A promise that it and all that it needs have run */
jsv
js_module_run(js *J, struct js_module *m)
{
	if (m->promise == JS_UNDEF) {
		m->promise = js_promise(J);
		look(J);
	}
	return m->promise;
}

FN(module_space)
{
	(void)self, (void)n, (void)a;
	return js_module_space(J, ((struct js_host *)js_ptr(J->callee->
	    data))->p);
}

struct imports { const char *base; jsv name; };

static jsv
run_import(js *J, void *with)
{
	struct imports *i = with;
	const char *name = js_utf8(J, js_to_str(J, i->name), NULL);
	char *url = J->module_url != NULL ? J->module_url(J, i->base, name) :
	    NULL;
	struct js_module *m;
	struct js_host *h;
	jsv p = js_promise(J);

	if (url == NULL)
		js_type_error(J, "Failed to resolve module specifier '%s'",
		    name);
	m = js_module_get(J, url);
	free(url);
	h = js_obj_make(J, OBJ_HOST, sizeof(*h), NULL);
	h->p = m;
	h->v = JS_UNDEF;
	js_then(J, js_module_run(J, m), js_from_obj(js_fn_data(J, module_space,
	    0, js_from_obj(h))), JS_UNDEF, p);
	return p;
}

/* import("...") */
jsv
js_import(js *J, const char *base, jsv name)
{
	struct imports i = { base, name };
	jsv r, error;

	if (js_try(J, run_import, &i, &r, &error))
		return r;
	if (J->fatal)
		js_throw(J, error);
	r = js_promise(J);
	js_reject(J, r, error);
	return r;
}

jsv
js_module_import(js *J, struct js_frame *f, jsv name)
{
	return js_import(J, f->code->source->name, name);
}

/* import.meta */
jsv
js_module_about(js *J, struct js_frame *f)
{
	struct js_module *m;

	for (m = J->modules; m != NULL; m = m->next)
		if (m->source == f->code->source)
			break;
	if (m == NULL)
		return js_from_obj(js_obj_new(J, P_OBJECT));
	if (m->meta == JS_UNDEF) {
		m->meta = js_from_obj(js_obj_make(J, OBJ_PLAIN, sizeof(struct
		    js_obj), NULL));
		js_put(J, m->meta, NAME(url), js_text(J, m->url));
	}
	return m->meta;
}

void
js_lib_async(js *J)
{
	static const struct js_def on_ctor[] = {
		{ "resolve", promise_of, 1, 0, 0 },
		{ "reject", promise_of, 1, 0, 1 },
		{ "all", promise_many, 1, 0, ALL },
		{ "allSettled", promise_many, 1, 0, SETTLED },
		{ "any", promise_many, 1, 0, ANY },
		{ "race", promise_many, 1, 0, RACE },
		{ "withResolvers", promise_with, 0, 0, 0 },
		{ "try", promise_try, 1, 0, 0 },
	}, on_proto[] = {
		{ "then", promise_then, 2, 0, 0 },
		{ "catch", promise_catch, 1, 0, 0 },
		{ "finally", promise_finally, 1, 0, 0 },
	}, gen[] = {
		{ "next", gen_resume, 1, 0, GO_ON },
		{ "return", gen_resume, 1, 0, GO_BACK },
		{ "throw", gen_resume, 1, 0, GO_THROW },
	}, async_gen[] = {
		{ "next", async_gen_resume, 1, 0, GO_ON },
		{ "return", async_gen_resume, 1, 0, GO_BACK },
		{ "throw", async_gen_resume, 1, 0, GO_THROW },
	};
	struct js_fn *c = js_ctor(J, "Promise", promise_new, 1, P_PROMISE);

	J->promise_ctor = js_from_obj(c);
	js_species(J, c);
	js_defs(J, (struct js_obj *)c, on_ctor, COUNT(on_ctor));
	js_defs(J, J->protos[P_PROMISE], on_proto, COUNT(on_proto));
	js_def(J, J->protos[P_PROMISE], SYM(toStringTag), js_text(J,
	    "Promise"), PC);
	js_defs(J, J->protos[P_GENERATOR], gen, COUNT(gen));
	js_def(J, J->protos[P_GENERATOR], SYM(toStringTag), js_text(J,
	    "Generator"), PC);
	js_defs(J, J->protos[P_ASYNC_GEN], async_gen, COUNT(async_gen));
	js_def(J, J->protos[P_ASYNC_GEN], SYM(toStringTag), js_text(J,
	    "AsyncGenerator"), PC);
}
