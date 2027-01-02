/* SPDX-License-Identifier: 0BSD */
/* Running a page's scripts: when each one's turn is, timers, what the browser
 * does for them, and what stops them. */
#include "canvas.h"
#include "jsmedia.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "crypto.h"
#include "inner.h"
#include "trace.h"
#include "wasm.h"
#include "web.h"

enum {
	MEMORY_MOST = 1536 * 1024 * 1024,
	TIME_MOST = 15000,		/* ms for one script */
	TIME_SEEN = 60000,		/* where the user can stop it */
	TIME_WORKER = 1 << 30,		/* nobody waits for those */
	AT_ONCE = 80,			/* ms before the page is drawn again */
};

#define FN(name) static jsv name(js *J, jsv self, int n, jsv *a)
#define W struct world *w = world_of(J)

bool world_talks;
static const void *stack_base;

void
world_warm(void)
{
	js_date_ready();
	js_measure();
}

void
world_base(const void *base)
{
	stack_base = base;
}

/* ---- Running something ---- */

jsv
world_hook(struct world *w, enum hook h, int n, jsv *a)
{
	if (!js_is_obj(w->hooks[h]))
		return JS_UNDEF;
	return js_call(w->J, w->hooks[h], JS_UNDEF, n, a);
}

static void
die(struct world *w)
{
	w->dead = true;
	w->why = w->J->used > w->J->most / 10 * 9 ? "This page's scripts were "
	    "stopped: they wanted too much memory." : "This page's scripts "
	    "were stopped: one took too long.";
	if (world_talks)
		fprintf(stderr, "%s\n", w->why);
}

static jsv
tell(js *J, void *with)
{
	jsv v = *(jsv *)with;

	return world_hook(world_of(J), HOOK_error, 1, &v);
}

static void
report(js *J, jsv error)
{
	jsv e = error;

	if (!js_try(J, tell, &e, NULL, NULL) && J->fatal && world_of(J)->deep >
	    1)
		js_throw(J, J->error);
}

static jsv
tell_lost(js *J, void *with)
{
	(void)with;
	return world_hook(world_of(J), HOOK_rejected, 1, &(jsv){ js_from_obj(
	    with) });
}

bool
world_call(struct world *w, jsv (*f)(js *J, void *with), void *with,
    jsv *result)
{
	js *J = w->J;
	bool ok;
	int i;

	if (w->dead)
		return false;
	if (w->deep++ == 0)
		J->until = now_ms() + (w->p->script != NULL ? TIME_WORKER :
		    about.to != NULL ? TIME_SEEN : TIME_MOST);
	if (w->deep == 1) {
		w->p->in_script = true;
		w->p->in_time = false;
	}
	ok = js_try(J, f, with, result, NULL);
	if (!ok && !J->fatal)
		report(J, J->error);
	if (w->deep > 1) {
		w->deep--;
		if (J->fatal)
			js_throw(J, J->error);
		return ok;
	}
	js_jobs(J);
	if (J->nlost > 0 && !J->fatal) {
		struct js_arr *lost = NULL;
		int k = J->nlost;

		J->nlost = 0;
		if (k > 100)
			k = 100;
		(void)lost;
		for (i = 0; i < k && !J->fatal; i++)
			js_try(J, tell_lost, js_ptr(J->lost[i]), NULL, NULL);
		J->nlost = 0;
		js_jobs(J);
	}
	w->deep--;
	w->p->in_script = false;
	page_items(w->p);
	if (J->fatal)
		die(w);
	return ok;
}

/* ---- When it doesn't answer, or has to end ---- */

static js *traced;

/* This can be in the middle of anything, so it only looks. */
static void
script_where(char *to, size_t room)
{
	const js *J = traced;
	const struct js_frame *f;
	char *end = to + room;
	int n, i;

	*to = '\0';
	if (J == NULL)
		return;
	n = snprintf(to, room, "%zu MB", J->used >> 20);
	for (f = J->frame, i = 0; f != NULL && i < 8; f = f->outer, i++) {
		const struct js_code *c = f->code;
		const struct js_source *s = c->source;
		const char *name = s->name, *slash;
		uint32_t k, line = (uint32_t)s->line, from = 0, at = 0;
		uint32_t pc = (uint32_t)(f->pc - c->ins);

		to += n;
		if (n < 0 || end - to < 120)
			break;
		for (k = 0; (int)k < c->npos && c->pos[k].ins <= pc; k++)
			at = c->pos[k].pos;
		for (k = 0; k < at && k < s->n; k++)
			if (s->text[k] == '\n') {
				line++;
				from = k + 1;
			}
		slash = strrchr(name, '/');
		n = snprintf(to, (size_t)(end - to), " < %.60s:%u:%u", slash !=
		    NULL ? slash + 1 : name, line, at - from + 1);
	}
}

struct fired { const struct happening *h; bool ok; };

static jsv
fire(js *J, void *with)
{
	W;
	struct fired *f = with;
	const struct happening *h = f->h;
	jsv a[13];
	double z = (double)w->p->zoom;

	a[0] = js_text(J, h->type);
	a[1] = dom_wrap(w, h->at);
	a[2] = dom_wrap(w, h->other);
	a[3] = js_num((double)h->x / z);
	a[4] = js_num((double)h->y / z);
	a[5] = js_num(h->button);
	a[6] = js_num(h->buttons);
	a[7] = js_num(h->clicks);
	a[8] = js_num(h->mods);
	a[9] = h->key != NULL ? js_text(J, h->key) : JS_UNDEF;
	a[10] = js_num(h->code);
	a[11] = js_num((double)h->by_x / z);
	a[12] = js_num((double)h->by_y / z);
	f->ok = js_truth(J, world_hook(w, HOOK_fire, 13, a));
	return JS_UNDEF;
}

bool
world_event(struct world *w, const struct happening *h)
{
	static const struct happening moved = { .type = "selectionchange" };
	struct fired f = { h, true };

	/* Nobody should do anything before they know what's selected. */
	if (w->p->chose && !w->dead) {
		w->p->chose = false;
		world_event(w, &moved);
	}
	world_call(w, fire, &f, NULL);
	return f.ok;
}

static bool
simple_event(struct world *w, const char *type, struct node *at)
{
	struct happening h = { .type = type, .at = at };

	return world_event(w, &h);
}

void
world_picture(struct world *w, struct node *n, bool failed)
{
	if (n != NULL)
		simple_event(w, failed ? "error" : "load", n);
}

struct said_there { const char *state, *was; };

static jsv
popped(js *J, void *with)
{
	const struct said_there *s = with;
	jsv a[2];

	a[0] = s->state != NULL ? js_text(J, s->state) : JS_NULL;
	a[1] = s->was != NULL ? js_text(J, s->was) : JS_NULL;
	return world_hook(world_of(J), HOOK_popped, 2, a);
}

void
world_popped(struct world *w, const char *state, const char *was)
{
	struct said_there s = { state, was };

	world_call(w, popped, &s, NULL);
}

static jsv
colors(js *J, void *with)
{
	(void)with;
	return world_hook(world_of(J), HOOK_media, 0, NULL);
}

void
world_colors(struct world *w)
{
	world_call(w, colors, NULL, NULL);
}

/* ---- What the site's policy didn't allow ---- */

static jsv
refused(js *J, void *with)
{
	W;
	const struct broken *b = with;
	jsv a[6];

	a[0] = b->node != NULL ? dom_wrap(w, b->node) : JS_NULL;
	a[1] = js_text(J, b->rule);
	a[2] = js_text(J, b->blocked);
	a[3] = js_text(J, b->policy);
	a[4] = js_bool(b->only_told);
	a[5] = js_text(J, b->sample);
	return world_hook(w, HOOK_refused, 6, a);
}

static bool
may_eval(js *J, bool wasm)
{
	return page_lets(world_of(J)->p, NULL, (struct deed){ .what = wasm ?
	    DUTY_WASM : DUTY_EVAL });
}

/* mayRun(element, text): what's in its onclick="" and so on */
FN(fn_may_run)
{
	W;
	size_t len;
	const char *s = js_utf8(J, js_to_str(J, ARG(1)), &len);

	(void)self;
	return js_bool(page_lets(w->p, dom_node(J, ARG(0)), (struct deed){
	    .what = DUTY_HANDLER, .text = s, .n = len }));
}

/* mayAsk(address): for a WebSocket */
FN(fn_may_ask)
{
	(void)self;
	return js_bool(page_lets(world_of(J)->p, NULL, (struct deed){ .what =
	    DUTY_ASK, .url = js_utf8(J, js_to_str(J, ARG(0)), NULL) }));
}

/* make(names..., text): a function from an attribute. That's new Function(),
 * but for another rule. */
FN(fn_make)
{
	(void)self;
	return js_function(J, "function", n, a);
}

/* nonce(element), or what it is now */
FN(fn_nonce)
{
	W;
	struct node *e = dom_self(J, ARG(0));
	const char *v;

	(void)self;
	if (n > 1) {
		e->nonce = dom_keep(w, ARG(1), NULL);
		return JS_UNDEF;
	}
	v = e->nonce != NULL ? e->nonce : node_attr(e, "nonce");
	return js_text(J, v != NULL ? v : "");
}

/* What the server said of how it made the page */
FN(fn_timing)
{
	const char *s = world_of(J)->p->rules;
	struct js_arr *r = js_arr_new(J, 0);

	(void)self, (void)n, (void)a;
	while (s != NULL && *s != '\0') {
		size_t len = strcspn(s, "\n");

		if (starts(s, "server-timing:"))
			js_push(J, r, js_text_n(J, s + 14, len - 14));
		s += len + (s[len] == '\n');
	}
	return js_from_obj(r);
}

/* ---- Scripts ---- */

struct text { const char *s; size_t n; const char *name; };

static jsv
run_text(js *J, void *with)
{
	const struct text *t = with;

	return js_eval(J, t->s, t->n, t->name, 1);
}

void
world_say(struct world *w, const char *text)
{
	struct text t = { text, strlen(text), "javascript:" };

	if (!page_lets(w->p, NULL, (struct deed){ .what = DUTY_SCRIPT, .text =
	    text, .n = t.n }))
		return;

	world_call(w, run_text, &t, NULL);
}

static jsv
run_module(js *J, void *with)
{
	W;
	struct script *s = with;
	struct js_promise *p;

	if (s->module == NULL) {
		if (s->url != NULL)
			s->module = js_module_get(J, s->url);
		else {
			struct buf b = { 0 };

			s->module = js_module_new(J, w->d->base);
			s->module->inside = true;
			if (s->text != NULL)
				buf_add(&b, s->text, s->len);
			else
				node_text(s->node, &b);
			buf_add(&b, "", 0);
			js_module_text(J, s->module, arena_text(&w->d->arena,
			    b.p, b.n), b.n);
			buf_free(&b);
		}
	}
	p = js_ptr(js_module_run(J, s->module));
	(void)p;
	return JS_UNDEF;
}

static void
script_run(struct world *w, struct script *s)
{
	struct node *was = w->current;
	struct buf b = { 0 };
	struct text t;
	bool failed = false;

	if (s->is_module) {
		if (!s->begun) {
			s->begun = true;
			world_call(w, run_module, s, NULL);
			if (s->module == NULL)
				s->done = true;
			return;
		}
		s->done = true;
		failed = s->module->state == MOD_FAILED;
		if (s->node == NULL)
			w->p->script_there = !failed;
		if (s->url != NULL)
			world_picture(w, s->node, failed);
		return;
	}
	s->begun = s->done = true;
	if (s->url != NULL && (s->entry == NULL || s->entry->failed ||
	    s->entry->text == NULL)) {
		if (world_talks)
			fprintf(stderr, "not there: %s\n", s->url);
		if (s->node == NULL && about.to != NULL) {
			put_text(wire_begin(about.to, FROM_FAILED), "The "
			    "worker's script can't be loaded.");
			wire_end(about.to);
		}
		world_picture(w, s->node, true);
		return;
	}
	if (s->entry != NULL) {
		t.s = s->entry->text;
		t.n = s->entry->len;
		t.name = s->url;
	} else if (s->text != NULL) {
		t.s = s->text;
		t.n = s->len;
		t.name = w->d->url;
	} else {
		buf_add(&b, "", 0);
		node_text(s->node, &b);
		t.s = arena_text(&w->d->arena, b.p, b.n);
		t.n = b.n;
		t.name = w->d->url;
		buf_free(&b);
	}
	w->current = s->node;
	world_call(w, run_text, &t, NULL);
	w->current = was;
	if (s->entry != NULL)
		world_picture(w, s->node, false);
}

static jsv
read_map(js *J, void *with)
{
	W;
	jsv v = js_json_parse(J, js_text(J, with));

	js_put_text(J, js_from_obj(w->wraps), "map", v);
	return JS_UNDEF;
}

void
world_script(struct world *w, struct node *n, bool parsed)
{
	const char *type = node_attr(n, "type"), *src = node_attr(n, "src");
	bool module = false, defer = node_attr(n, "defer") != NULL, any =
	    node_attr(n, "async") != NULL;
	struct script *s, **at;
	struct buf b = { 0 };

	if (n->ran || w->dead)
		return;
	if (type != NULL) {
		while (is_space(*type))
			type++;
		if (starts(type, "module"))
			module = true;
		else if (starts(type, "importmap") && n->first != NULL) {
			char *copy;

			n->ran = true;
			node_text(n, &b);
			buf_add(&b, "", 0);
			copy = arena_text(&w->d->arena, b.p, b.n);
			buf_free(&b);
			world_call(w, read_map, copy, NULL);
			return;
		} else if (*type != '\0' && find_in(type, "javascript") ==
		    NULL && find_in(type, "ecmascript") == NULL)
			return;
	}
	if (src == NULL && n->first == NULL)
		return;
	n->ran = true;
	if (!module && node_attr(n, "nomodule") != NULL)
		return;
	if (src == NULL) {
		bool fine;

		node_text(n, &b);
		buf_add(&b, "", 0);
		fine = page_lets(w->p, n, (struct deed){ .what = DUTY_SCRIPT,
		    .text = b.p, .n = b.n, .brought = !parsed });
		buf_free(&b);
		if (!fine)
			return;
	}
	s = xcalloc(1, sizeof(*s));
	s->node = n;
	s->is_module = module;
	if (src != NULL) {
		s->url = starts(src, "blob:") && world_blob(w, src) != NULL ?
		    xstrdup(world_blob(w, src)) : page_join(w->p, src);
		if (s->url == NULL)
			s->url = xstrdup(src);
		if (!page_lets(w->p, n, (struct deed){ .what = DUTY_SCRIPT,
		    .url = starts(src, "blob:") ? src : s->url, .brought =
		    !parsed }))
			s->is_module = module = false;	/* It can't come. */
		else if (page_may(w->p, s->url) && !module)
			s->entry = page_text(w->p, s->url);
	}
	if (page_nonce(w->p, n) != NULL && w->p->policy != NULL && (src == NULL
	    || s->entry != NULL || module))
		w->nonce = page_nonce(w->p, n);
	if (parsed)
		s->how = module ? any ? RUN_ANY : RUN_LATER : src == NULL ?
		    RUN_NOW : any ? RUN_ANY : defer ? RUN_LATER : RUN_NOW;
	else if (src == NULL && !module) {
		/* It runs right here. */
		for (at = &w->scripts; *at != NULL; at = &(*at)->next)
			;
		*at = s;
		script_run(w, s);
		return;
	} else
		s->how = n->in_order ? RUN_NOW : RUN_ANY;
	for (at = &w->scripts; *at != NULL; at = &(*at)->next)
		;
	*at = s;
}

/* The one whose turn it is, or NULL. *now: there's still one of those that
 * the page is made with. */
static struct script *
script_next(struct world *w, bool *now)
{
	struct script *s, *later = NULL;
	bool blocked = false, waits = false;

	*now = false;
	for (s = w->scripts; s != NULL; s = s->next) {
		bool ready;

		if (s->done)
			continue;
		if (s->is_module && s->begun)
			ready = s->module->promise != JS_UNDEF && (s->module->
			    state == MOD_FAILED || ((struct js_promise *)
			    js_ptr(s->module->promise))->state != 0);
		else
			ready = s->entry == NULL || !s->entry->loading;
		if (s->how == RUN_ANY) {
			if (ready)
				return s;
			continue;
		}
		*now = true;
		if (s->how == RUN_NOW) {
			if (!blocked && ready && !page_rushed(w->p))
				return s;
			blocked = true;
		} else if (!waits) {
			if (ready)
				later = s;
			/* A module begins to load before its turn. */
			waits = true;
		}
	}
	return blocked ? NULL : later;
}

static bool
script_left(const struct world *w)
{
	const struct script *s;

	for (s = w->scripts; s != NULL; s = s->next)
		if (!s->done)
			return true;
	return false;
}

static jsv
tick(js *J, void *with)
{
	jsv v = js_num((double)*(int64_t *)with);

	return world_hook(world_of(J), HOOK_tick, 1, &v);
}

static jsv
laid(js *J, void *with)
{
	(void)with;
	return world_hook(world_of(J), HOOK_laid, 0, NULL);
}

bool
world_work(struct world *w, int64_t now)
{
	struct moved e;
	struct broken *b;
	int64_t limit = now_ms() + AT_ONCE;
	bool did = false, failed;
	struct node *n;

	if (w->dead || w->deep > 0)
		return false;
	for (;;) {
		bool order;
		struct script *s = script_next(w, &order);

		if (s != NULL)
			script_run(w, s);
		else if ((n = page_came(w->p, &failed)) != NULL)
			world_picture(w, n, failed);
		else if (w->ready == READ_LOADING && !order) {
			w->ready = READ_THERE;
			simple_event(w, "DOMContentLoaded", NULL);
		} else if (w->ready == READ_THERE && !page_files(w->p) &&
		    !script_left(w)) {
			w->ready = READ_DONE;
			simple_event(w, "load", NULL);
		} else
			break;
		did = true;
		if (w->dead || now_ms() > limit)
			break;
	}
	while (!w->dead && (b = page_broken(w->p)) != NULL) {
		world_call(w, refused, b, NULL);
		broken_free(b);
		did = true;
	}
	now = now_ms();
	while (!w->dead && w->p->moves != NULL && motions_next(w->p->moves,
	    &e)) {
		struct happening h = { .type = e.type, .at = e.node, .key =
		    e.name, .clicks = (int)e.after, .code = e.id };

		world_event(w, &h);
		did = true;
	}
	if (!w->dead && w->p->resized) {
		w->p->resized = false;
		world_colors(w);
		simple_event(w, "resize", NULL);
		did = true;
	}
	if (!w->dead && w->p->lit) {
		w->p->lit = false;
		world_colors(w);
		did = true;
	}
	if (!w->dead && w->p->scrolled) {
		w->p->scrolled = false;
		simple_event(w, "scroll", NULL);
		w->p->rests = now + 120;
		w->p->rests_at = NULL;
		did = true;
	}
	if (!w->dead && (n = w->p->scrolled_in) != NULL) {
		w->p->scrolled_in = NULL;
		simple_event(w, "scroll", n);
		w->p->rests = now + 120;
		w->p->rests_at = n;
		did = true;
	}
	if (!w->dead && w->p->rests != 0 && now >= w->p->rests) {
		w->p->rests = w->p->going.on ? now + 50 : 0;
		if (w->p->rests == 0) {
			simple_event(w, "scrollend", w->p->rests_at);
			did = true;
		}
	}
	if (!w->dead && w->p->chose) {
		w->p->chose = false;
		simple_event(w, "selectionchange", NULL);
		did = true;
	}
	if (!w->dead && w->looking && w->p->laid) {
		w->p->laid = false;
		world_call(w, laid, NULL, NULL);
		did = true;
	}
	if (!w->dead && w->wake != 0 && now >= w->wake) {
		w->wake = 0;
		world_call(w, tick, &now, NULL);
		did = true;
	}
	return did;
}

int64_t
world_when(const struct world *w)
{
	bool order;
	const struct script *s;

	if (w->dead)
		return 0;
	s = script_next((struct world *)w, &order);
	if (s != NULL || (w->ready == READ_LOADING && !order) || (w->ready ==
	    READ_THERE && !page_files(w->p) && !script_left(w)) || (w->looking &&
	    w->p->laid) || w->p->resized || w->p->lit || w->p->scrolled ||
	    w->p->scrolled_in != NULL || w->p->chose)
		return 1;
	if (w->p->rests != 0 && (w->wake == 0 || w->p->rests < w->wake))
		return w->p->rests;
	return w->wake;
}

bool
world_loading(const struct world *w)
{
	return !w->dead && w->ready != READ_DONE;
}

bool
world_asks(const struct world *w)
{
	const struct ask *k = w->asks;

	while (k != NULL && k->flows)	/* That one may never end. */
		k = k->next;
	return !w->dead && k != NULL;
}

bool
world_rest(struct world *w, bool ask)
{
	return !w->dead && js_rest(w->J, ask);
}

const char *
world_dead(const struct world *w)
{
	return w->dead ? w->why : NULL;
}

/* ---- Modules ---- */

static char *
module_url(js *J, const char *base, const char *name)
{
	W;
	jsv map, v;
	const char *best = NULL;

	if (starts(name, "./") || starts(name, "../") || name[0] == '/')
		return url_join(starts(base, "blob:") || starts(base, "data:")
		    ? w->d->base : base, name);
	/* What the page's import map says about it */
	map = js_get_text(J, js_from_obj(w->wraps), "map");
	if (js_is_obj(map))
		map = js_get_text(J, map, "imports");
	if (js_is_obj(map)) {
		struct js_arr *keys;
		uint32_t i;
		size_t most = 0;

		v = js_get_text(J, map, name);
		if (js_is_str(v))
			return url_join(w->d->base, js_utf8(J, v, NULL));
		keys = js_keys(J, js_obj(map));
		for (i = 0; i < keys->n; i++) {
			const char *k = js_utf8(J, js_key_str(J, keys->v[i]),
			    NULL);
			size_t len = strlen(k);

			if (len <= most || k[len - 1] != '/' || strncmp(name,
			    k, len) != 0)
				continue;
			v = js_get(J, map, keys->v[i]);
			if (!js_is_str(v))
				continue;
			most = len;
			best = js_utf8(J, js_join(J, v, js_text(J, name +
			    len)), NULL);
		}
		if (best != NULL)
			return url_join(w->d->base, best);
	}
	if (starts(name, "blob:")) {
		const char *data = world_blob(w, name);

		return data != NULL ? xstrdup(data) : NULL;
	}
	return strchr(name, ':') != NULL ? url_join(base, name) : NULL;
}

static void
module_want(js *J, struct js_module *m)
{
	W;
	struct entry *e;
	struct wait *q;

	if (!page_may(w->p, m->url) || !page_lets(w->p, NULL, (struct deed){
	    .what = DUTY_SCRIPT, .url = m->url, .nonce = w->nonce, .brought =
	    true })) {
		js_module_failed(J, m, "This address isn't allowed here");
		return;
	}
	e = page_text(w->p, m->url);
	if (!e->loading) {
		if (e->failed)
			js_module_failed(J, m, "Failed to fetch a module");
		else
			js_module_text(J, m, e->text, e->len);
		return;
	}
	q = xcalloc(1, sizeof(*q));
	q->module = m;
	q->entry = e;
	q->next = w->waits;
	w->waits = q;
}

static jsv
module_here(js *J, void *with)
{
	struct wait *q = with;

	if (q->entry->failed) {
		char why[400];

		snprintf(why, sizeof(why), "Failed to fetch the module %.300s",
		    q->module->url);
		js_module_failed(J, q->module, why);
	} else
		js_module_text(J, q->module, q->entry->text, q->entry->len);
	return JS_UNDEF;
}

void
world_entry(struct world *w, struct entry *e)
{
	struct wait **at = &w->waits, *q;

	while ((q = *at) != NULL) {
		if (q->entry != e) {
			at = &q->next;
			continue;
		}
		*at = q->next;
		world_call(w, module_here, q, NULL);
		free(q);
		at = &w->waits;		/* it may have asked for others */
	}
}

/* ---- fetch() ---- */


static jsv
answer(js *J, void *with)
{
	const struct request *r = with;
	const struct ask *k = r->who;
	jsv a[8];
	int i;

	for (i = 0; i < 8; i++)
		a[i] = JS_UNDEF;
	a[0] = js_num(k->id);
	a[7] = js_bool(k->flows);
	if (r->error != NULL || r->status == 0) {
		a[1] = js_num(-1);
		a[2] = js_text(J, r->error != NULL ? r->error :
		    "There was no answer.");
	} else {
		struct js_bytes *b;

		/* What the page may not see isn't in there. */
		a[1] = js_num(k->blind ? 0 : r->status);
		a[2] = js_text(J, r->heads == NULL ? "" : r->heads);
		a[3] = js_text(J, r->final != NULL ? r->final : r->url);
		b = js_buffer(J, r->data.n);
		if (b->n > 0)
			memcpy(b->p, r->data.p, b->n);
		a[4] = js_from_obj(b);
		a[5] = js_text(J, r->type != NULL ? r->type : "");
		a[6] = js_bool(r->cors);
	}
	return world_hook(world_of(J), HOOK_fetched, 8, a);
}

/* The next part */
static jsv
flowed(js *J, void *with)
{
	const struct request *r = with;
	const struct ask *k = r->who;
	struct js_bytes *b;
	jsv a[4] = { js_num(k->id), js_bool(!k->flows), JS_UNDEF, JS_UNDEF };

	if (r->error != NULL)
		a[2] = js_text(J, r->error);
	b = js_buffer(J, r->data.n);
	if (b->n > 0)
		memcpy(b->p, r->data.p, b->n);
	a[3] = js_from_obj(b);
	return world_hook(world_of(J), HOOK_flowed, 4, a);
}

void
world_fetched(struct request *r, bool more)
{
	struct ask *k = r->who, **at;
	struct world *w = k->w;
	bool begun = k->flows;

	k->flows = more;
	if (more) {
		world_call(w, begun ? flowed : answer, r, NULL);
		return;
	}
	k->r = NULL;
	for (at = &w->asks; *at != k; at = &(*at)->next)
		;
	*at = k->next;
	if (world_talks && r->error != NULL)
		fprintf(stderr, "fetch: %s: %s\n", r->url, r->error);
	world_call(w, begun ? flowed : answer, r, NULL);
	free(k);
}

/* fetch(method, address, headers as [name, value, ...], body or null, mode,
 * credentials): gives a number that the answer comes with */
FN(fn_fetch)
{
	W;
	const char *method = js_utf8(J, js_to_str(J, ARG(0)), NULL), *p,
	    *url = js_utf8(J, js_to_str(J, ARG(1)), NULL), *mode =
	    js_utf8(J, js_to_str(J, ARG(4)), NULL), *cred = js_utf8(J,
	    js_to_str(J, ARG(5)), NULL);
	struct js_arr *heads = js_list(J, ARG(2));
	const void *body = NULL;
	size_t len = 0;
	struct buf lines = { 0 };
	struct request *r;
	struct ask *k, *i;
	char *safe;
	const char **said;
	uint32_t h;
	int busy = 0;

	(void)self;
	for (p = method; *p != '\0'; p++)
		if (!is_alpha(*p) && *p != '-')
			js_type_error(J, "That's not a valid HTTP method.");
	if (*method == '\0' || same(method, "CONNECT") || same(method, "TRACE")
	    || same(method, "TRACK"))
		js_type_error(J, "That HTTP method is unsupported.");
	for (i = w->asks; i != NULL; i = i->next)
		busy++;
	if (busy > 500)
		js_type_error(J, "Too many requests at once.");
	if (starts(url, "http:") && policy_lifts(w->p->policy)) {
		safe = page_join(w->p, url);
		url = js_utf8(J, js_text(J, safe), NULL);
		free(safe);
	}
	if (!page_lets(w->p, NULL, (struct deed){ .what = js_truth(J,
	    ARG(6)) ? DUTY_MEDIA : DUTY_ASK, .url = url }))
		js_type_error(J, "Failed to fetch: the site's policy doesn't "
		    "allow this address.");
	if (starts(url, "blob:")) {
		url = world_blob(w, url);
		if (url == NULL)
			js_type_error(J, "Failed to fetch: that blob is gone.");
	}
	if (!page_may(w->p, url) || starts(url, "about:"))
		js_type_error(J, "Failed to fetch: this address isn't allowed "
		    "here.");
	if (js_is(ARG(3), OBJ_BUFFER)) {
		struct js_bytes *b = js_ptr(ARG(3));

		body = b->p;
		len = b->n;
		if (body == NULL)
			body = "";
	} else if (!js_is_none(ARG(3)))
		body = js_utf8(J, js_to_str(J, ARG(3)), &len);
	/* All text first: nothing can fail after this. */
	said = js_bytes(J, sizeof(*said) * (heads->n + 1));
	for (h = 0; h < heads->n; h++) {
		size_t sn;
		const char *s = js_utf8(J, js_to_str(J, heads->v[h]), &sn);

		said[h] = arena_text(&w->d->arena, s, sn);
	}
	for (h = 0; h + 1 < heads->n; h += 2)
		if (strpbrk(said[h], "\r\n") == NULL && strpbrk(said[h + 1],
		    "\r\n") == NULL)
			buf_printf(&lines, "%s\n%s\n", said[h], said[h + 1]);
	k = xcalloc(1, sizeof(*k));
	k->w = w;
	k->id = ++w->asked;
	k->blind = strcmp(mode, "no-cors") == 0 && !url_same_origin(url,
	    page_from(w->p)) && !starts(url, "data:");
	r = xcalloc(1, sizeof(*r));
	r->url = xstrdup(url);
	r->what = WHAT_ASK;
	r->who = k;
	r->method = xstrdup(method);
	r->headers = lines.p;
	r->blind = strcmp(mode, "no-cors") == 0;
	r->media = strcmp(mode, "media") == 0;
	r->cred = strcmp(cred, "omit") == 0 ? CRED_NONE : strcmp(cred,
	    "include") == 0 ? CRED_ALL : CRED_SAME;
	if (body != NULL && strcmp(method, "GET") != 0 && strcmp(method,
	    "HEAD") != 0) {
		r->body = xmalloc(len + 1);
		memcpy(r->body, body, len);
		r->body[len] = '\0';
		r->body_len = len;
	}
	k->r = r;
	k->next = w->asks;
	w->asks = k;
	h = (uint32_t)k->id;
	if (about.want != NULL)
		about.want(r);
	else {
		w->asks = k->next;
		net_free(r);
		free(k);
	}
	return js_num(h);
}

static void
ask_drop(struct ask *k)
{
	k->r->who = NULL;
	if (about.unwant != NULL)
		about.unwant(k->r);
	free(k);
}

/* taken(id, bytes): there may be more of it now */
FN(fn_taken)
{
	W;
	int id = (int)js_to_num(J, ARG(0));
	double size = js_to_num(J, ARG(1));
	struct ask *k;

	(void)self;
	for (k = w->asks; k != NULL; k = k->next)
		if (k->id == id && k->flows && size > 0 &&
		    about.taken != NULL)
			about.taken(k->r, (size_t)size);
	return JS_UNDEF;
}

FN(fn_unfetch)
{
	W;
	int id = (int)js_to_num(J, ARG(0));
	struct ask **at, *k;

	(void)self;
	for (at = &w->asks; (k = *at) != NULL; at = &k->next)
		if (k->id == id) {
			*at = k->next;
			ask_drop(k);
			break;
		}
	return JS_UNDEF;
}

/* ---- What's kept ---- */

static void
store_drop(struct store **at)
{
	struct store *s = *at;

	*at = s->next;
	free(s->key);
	free(s->value);
	free(s);
}

static void
store_put(struct store **at, const char *key, const char *value)
{
	struct store *s = *at;

	if (s == NULL) {
		s = xcalloc(1, sizeof(*s));
		s->key = xstrdup(key);
		*at = s;
	}
	free(s->value);
	s->value = xstrdup(value);
}

struct kept { const char *key, *was, *is; };

static jsv
stored(js *J, void *with)
{
	const struct kept *k = with;
	jsv a[3];

	a[0] = k->key != NULL ? js_text(J, k->key) : JS_NULL;
	a[1] = k->was != NULL ? js_text(J, k->was) : JS_NULL;
	a[2] = k->is != NULL ? js_text(J, k->is) : JS_NULL;
	return world_hook(world_of(J), HOOK_stored, 3, a);
}

void
world_kept(struct page *p, bool session, const char *key, const char *value,
    bool news)
{
	struct store **at = session ? &p->session : &p->local;
	struct kept k = { key, NULL, value };
	char *was = NULL;

	if (key == NULL)
		while (*at != NULL)
			store_drop(at);
	else {
		while (*at != NULL && strcmp((*at)->key, key) != 0)
			at = &(*at)->next;
		if (*at != NULL)
			was = xstrdup((*at)->value);
		if (value != NULL)
			store_put(at, key, value);
		else if (*at != NULL)
			store_drop(at);
	}
	k.was = was;
	if (news && p->world != NULL)
		world_call(p->world, stored, &k, NULL);
	free(was);
}

/* store(session, what, key, value) */
FN(fn_store)
{
	W;
	bool session = js_truth(J, ARG(0));
	struct store **all = session ? &w->p->session : &w->p->local, **at, *s;
	const char *what = js_utf8(J, js_to_str(J, ARG(1)), NULL), *key =
	    js_utf8(J, js_to_str(J, ARG(2)), NULL), *value = js_utf8(J,
	    js_to_str(J, ARG(3)), NULL);
	struct js_arr *r;
	size_t used = 0;

	(void)self;
	if (*what == 'k') {			/* keys */
		r = js_arr_new(J, 0);
		for (s = *all; s != NULL; s = s->next)
			js_push(J, r, js_text(J, s->key));
		return js_from_obj(r);
	}
	if (*what == 'c') {			/* clear */
		if (*all != NULL && about.keep != NULL)
			about.keep(session, NULL, NULL);
		while (*all != NULL)
			store_drop(all);
		return JS_UNDEF;
	}
	for (at = all; (s = *at) != NULL; at = &s->next) {
		if (strcmp(s->key, key) == 0)
			break;
		used += strlen(s->key) + strlen(s->value);
	}
	if (*what == 'g')
		return s != NULL ? js_text(J, s->value) : JS_NULL;
	if (*what == 'r') {
		if (s != NULL) {
			store_drop(at);
			if (about.keep != NULL)
				about.keep(session, key, NULL);
		}
		return JS_UNDEF;
	}
	if (used + strlen(key) + strlen(value) > STORE_MOST)
		dom_fail(w, "QuotaExceededError", "There's no more room.");
	if (s != NULL && strcmp(s->value, value) == 0)
		return JS_UNDEF;
	store_put(at, key, value);
	if (about.keep != NULL)
		about.keep(session, key, value);
	return JS_UNDEF;
}

FN(fn_cookie)
{
	char *s;
	struct buf b = { 0 };

	(void)self;
	if (n > 0) {
		if (about.cookie != NULL)
			about.cookie(js_utf8(J, js_to_str(J, a[0]), NULL));
		return JS_UNDEF;
	}
	s = about.cookies != NULL ? about.cookies() : NULL;
	buf_str(&b, s != NULL ? s : "");
	free(s);
	buf_add(&b, "", 0);
	return js_text_buf(J, &b);
}

const char *
world_blob(const struct world *w, const char *url)
{
	const struct blob *b;
	size_t n = strcspn(url, "#");

	for (b = w->blobs; b != NULL; b = b->next)
		if (strlen(b->url) == n && strncmp(b->url, url, n) == 0)
			return b->data;
	return NULL;
}

/* blob(address, type, bytes), or without bytes to forget it */
FN(fn_blob)
{
	static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmn"
	    "opqrstuvwxyz0123456789+/";
	W;
	const char *url = js_utf8(J, js_to_str(J, ARG(0)), NULL), *type =
	    js_utf8(J, js_to_str(J, ARG(1)), NULL);
	struct blob *b, **at;
	struct buf d = { 0 };
	const struct js_bytes *x;
	size_t i;

	(void)self;
	if (!js_is(ARG(2), OBJ_BUFFER)) {
		for (at = &w->blobs; (b = *at) != NULL; at = &b->next)
			if (strcmp(b->url, url) == 0) {
				*at = b->next;
				free(b->url);
				free(b->data);
				free(b);
				break;
			}
		return JS_UNDEF;
	}
	x = js_ptr(ARG(2));
	buf_printf(&d, "data:%s;base64,", type);
	for (i = 0; i < x->n; i += 3) {
		uint32_t v = (uint32_t)x->p[i] << 16 | (i + 1 < x->n ?
		    (uint32_t)x->p[i + 1] << 8 : 0) | (i + 2 < x->n ? x->p[i +
		    2] : 0);
		char q[4] = { digits[v >> 18], digits[v >> 12 & 63], i + 1 <
		    x->n ? digits[v >> 6 & 63] : '=', i + 2 < x->n ? digits[v &
		    63] : '=' };

		buf_add(&d, q, 4);
	}
	b = xcalloc(1, sizeof(*b));
	b->url = xstrdup(url);
	b->data = d.p;
	b->next = w->blobs;
	w->blobs = b;
	return JS_UNDEF;
}

/* ---- What the browser does for them ---- */

FN(fn_now)
{
	struct timespec t;

	(void)J, (void)self, (void)n, (void)a;
	clock_gettime(CLOCK_MONOTONIC, &t);
	/* Not too exact: that would help to spy on others. */
	return js_num((double)t.tv_sec * 1000 + (double)(t.tv_nsec / 100000) /
	    10);
}

FN(fn_wake)
{
	W;
	double in = js_to_num(J, ARG(0));

	(void)self;
	if (in < 0)
		w->wake = 0;
	else {
		w->wake = now_ms() + (int64_t)fmin(ceil(in), 1e9);
		if (w->wake == 0)
			w->wake = 1;
	}
	return JS_UNDEF;
}

FN(fn_log)
{
	size_t len;
	const char *s = js_utf8(J, js_to_str(J, ARG(1)), &len);

	(void)self;
	if (world_talks) {
		fprintf(stderr, "%s%.*s\n", js_to_num(J, ARG(0)) > 1 ?
		    "error: " : "", (int)(len > 5000 ? 5000 : len), s);
		fflush(stderr);
	}
	return JS_UNDEF;
}

/* go(address, replace, tab) */
FN(fn_go)
{
	W;
	const char *url = js_utf8(J, js_to_str(J, ARG(0)), NULL);
	struct wish *x;

	(void)self;
	if (starts(url, "blob:")) {
		url = world_blob(w, url);
		if (url == NULL)
			return JS_UNDEF;
	}
	x = page_wish(w->p, js_truth(J, ARG(2)) ? WISH_TAB : WISH_GO, url);
	x->replace = js_truth(J, ARG(1));
	return JS_UNDEF;
}

FN(fn_step)
{
	W;
	double by = js_to_num(J, ARG(0));

	(void)self;
	if (by == 0 || by != by)
		page_wish(w->p, WISH_RELOAD, NULL);
	else
		page_wish(w->p, WISH_STEP, NULL)->by = (int)fmax(-1000,
		    fmin(1000, by));
	return JS_UNDEF;
}

FN(fn_shut)
{
	(void)self, (void)n, (void)a;
	page_wish(world_of(J)->p, WISH_SHUT, NULL);
	return JS_UNDEF;
}

FN(fn_paper)
{
	(void)self, (void)n, (void)a;
	page_wish(world_of(J)->p, WISH_PRINT, NULL);
	return JS_UNDEF;
}

/* push(address, state as text, replace) */
FN(fn_push)
{
	W;
	const char *url = js_utf8(J, js_to_str(J, ARG(0)), NULL);
	char *x = url_origin(url), *y = url_origin(w->p->url);
	bool ok = strcmp(x, y) == 0 && (strcmp(x, "null") != 0 || url_same_page(
	    url, w->p->url));

	(void)self;
	free(x);
	free(y);
	if (!ok)
		dom_fail(w, "SecurityError", "A history state object with that "
		    "URL cannot be created in a document of this origin.");
	page_push(w->p, url, js_utf8(J, js_to_str(J, ARG(1)), NULL),
	    js_truth(J, ARG(2)));
	return JS_UNDEF;
}

FN(fn_past)
{
	W;
	const struct page *p = w->p;
	const char *s = p->state;
	struct js_arr *r = js_arr_new(J, 2);

	(void)self, (void)n, (void)a;
	js_push(J, r, js_num(p->npast));
	js_push(J, r, s != NULL ? js_text(J, s) : JS_NULL);
	return js_from_obj(r);
}

/* The page's address, or its base with true */
FN(fn_url)
{
	W;

	(void)self;
	return js_text(J, js_truth(J, ARG(0)) ? w->d->base : w->p->url);
}

FN(fn_join)
{
	char *u = url_join(js_utf8(J, js_to_str(J, ARG(0)), NULL), js_utf8(J,
	    js_to_str(J, ARG(1)), NULL));
	struct buf b = { 0 };

	(void)self;
	if (u == NULL)
		return JS_NULL;
	buf_str(&b, u);
	free(u);
	buf_add(&b, "", 0);
	return js_text_buf(J, &b);
}

/* ask(0 alert, 1 confirm, 2 prompt; text, what's in the field) */
FN(fn_ask)
{
	int kind = (int)js_to_num(J, ARG(0));
	const char *text = js_utf8(J, js_to_str(J, ARG(1)), NULL), *with =
	    js_utf8(J, js_to_str(J, ARG(2)), NULL);
	int64_t since = now_ms();
	struct buf b = { 0 };
	char *r;

	(void)self;
	if (world_talks)
		fprintf(stderr, "says: %s\n", text);
	r = about.ask != NULL ? about.ask(kind, text, with) : NULL;
	J->until += now_ms() - since;
	if (r == NULL)
		return JS_NULL;
	buf_str(&b, r);
	free(r);
	buf_add(&b, "", 0);
	return js_text_buf(J, &b);
}

FN(fn_copy)
{
	(void)self;
	if (about.copy != NULL)
		about.copy(js_utf8(J, js_to_str(J, ARG(0)), NULL));
	return JS_UNDEF;
}

/* inflate(bytes, one of INFLATE_...): a buffer, or null */
FN(fn_inflate)
{
	const struct js_typed *x = js_is(ARG(0), OBJ_TYPED) ? js_ptr(ARG(0)) :
	    NULL;
	struct buf out = { 0 };
	struct js_bytes *b;

	(void)self;
	if (x == NULL || !inflate(x->buf->p + x->at, x->n, (int)js_to_num(J,
	    ARG(1)), &out, (size_t)256 << 20)) {
		buf_free(&out);
		return JS_NULL;
	}
	b = js_buffer(J, out.n);
	if (out.n > 0)
		memcpy(b->p, out.p, out.n);
	buf_free(&out);
	return js_from_obj(b);
}

/* Which of two pieces of bytes comes first: -1, 0, 1 */
FN(fn_order)
{
	const struct js_typed *x = js_is(ARG(0), OBJ_TYPED) ? js_ptr(ARG(0)) :
	    NULL, *y = js_is(ARG(1), OBJ_TYPED) ? js_ptr(ARG(1)) : NULL;
	int c;

	(void)self;
	(void)J;
	if (x == NULL || y == NULL || x->type != TY_U8 || y->type != TY_U8)
		return js_num(0);
	c = memcmp(x->buf->p + x->at, y->buf->p + y->at, x->n < y->n ? x->n :
	    y->n);
	return js_num(c != 0 ? (c < 0 ? -1 : 1) : x->n < y->n ? -1 : x->n >
	    y->n);
}

FN(fn_random)
{
	struct js_bytes *b = js_buffer(J, (size_t)fmin(js_to_num(J, ARG(0)),
	    65536));

	(void)self;
	if (b->n > 0)
		random_bytes(b->p, b->n);
	return js_from_obj(b);
}

FN(fn_encode)
{
	size_t len;
	const char *s = js_utf8(J, js_to_str(J, ARG(0)), &len);
	struct js_bytes *b = js_buffer(J, len);

	(void)self;
	if (len > 0)
		memcpy(b->p, s, len);
	return js_from_obj(b);
}

/* decode(buffer, from, length, how it's written) */
FN(fn_decode)
{
	const struct js_bytes *b = js_is(ARG(0), OBJ_BUFFER) ? js_ptr(ARG(0)) :
	    NULL;
	size_t from = (size_t)js_to_num(J, ARG(1)), len = (size_t)js_to_num(J,
	    ARG(2)), k;
	const char *how = js_utf8(J, js_to_str(J, ARG(3)), NULL);
	struct buf x = { 0 };

	(void)self;
	if (b == NULL || from > b->n || len > b->n - from)
		js_type_error(J, "a buffer is needed");
	if (len == 0)
		return js_text(J, "");
	x.p = html_utf8((const char *)b->p + from, len, how, &k);
	x.n = x.room = k;
	return js_text_buf(J, &x);
}

FN(fn_media)
{
	W;

	(void)self;
	w->p->around = (struct surround){ w->p->wide, w->p->h, w->p->zoom,
	    about.dark, about.print };
	return js_bool(css_media(js_utf8(J, js_to_str(J, ARG(0)), NULL),
	    &w->p->around));
}

FN(fn_focus)
{
	W;

	(void)self;
	if (n > 0)
		page_focus(w->p, dom_node(J, a[0]));
	return dom_wrap(w, w->p->focus);
}

FN(fn_show)
{
	W;
	struct node *e = dom_self(J, ARG(0));
	const char *s;
	size_t len;
	char how[3] = { 0 };
	int i;

	(void)self;
	page_flush(w->p, true);
	/* (element, block, inline, behavior): all by their first letters */
	for (i = 0; i < 3; i++) {
		s = js_utf8(J, js_to_str(J, ARG(i + 1)), &len);
		how[i] = *s;
	}
	if (ARG(1) == JS_UNDEF)
		page_show(w->p, e);
	else
		page_bring(w->p, e, how[0], how[1], how[2] == 'a' ? 0 :
		    how[2]);
	return JS_UNDEF;
}

/* What usually follows a click on it */
FN(fn_use)
{
	W;

	(void)self;
	page_wish(w->p, WISH_USE, NULL)->node = dom_self(J, ARG(0));
	return JS_UNDEF;
}

/* submit(form, button or null) */
FN(fn_submit)
{
	W;
	struct wish *x;
	struct node *f = dom_self(J, ARG(0)), *button = dom_node(J, ARG(1));

	(void)self;
	x = page_wish(w->p, WISH_FORM, NULL);
	x->node = f;
	x->button = button;
	return JS_UNDEF;
}

FN(fn_reset)
{
	W;

	(void)self;
	field_reset(dom_self(J, ARG(0)), w->d);
	dom_changed(w);
	return JS_UNDEF;
}

FN(fn_in_order)
{
	(void)self;
	dom_self(J, ARG(0))->in_order = js_truth(J, ARG(1));
	return JS_UNDEF;
}

FN(fn_ready)
{
	(void)self, (void)n, (void)a;
	return js_num(world_of(J)->ready);
}

FN(fn_jobs)
{
	(void)self, (void)n, (void)a;
	js_jobs(J);
	if (J->fatal)
		js_throw(J, J->error);
	return JS_UNDEF;
}

FN(fn_look)
{
	(void)self;
	world_of(J)->looking = js_truth(J, ARG(0));
	return JS_UNDEF;
}

FN(fn_document)
{
	W;

	(void)self, (void)n, (void)a;
	return dom_wrap(w, w->d->root);
}

FN(fn_dark)
{
	(void)J, (void)self, (void)n, (void)a;
	return js_bool(about.dark);
}

/* digest(bits, buffer) */
FN(fn_digest)
{
	int bits = (int)js_to_num(J, ARG(0));
	const struct js_bytes *b;
	struct js_bytes *r;
	struct hash h;

	(void)self;
	if (!js_is(ARG(1), OBJ_BUFFER))
		js_type_error(J, "a buffer is needed");
	b = js_ptr(ARG(1));
	if (bits != 256 && bits != 384 && bits != 512)
		js_type_error(J, "Unrecognized name.");
	r = js_buffer(J, (size_t)bits / 8);
	hash_start(&h, bits == 256 ? SHA256 : bits == 384 ? SHA384 : SHA512);
	hash_add(&h, b->p, b->n);
	hash_end(&h, r->p);
	return js_from_obj(r);
}

/* ---- Beginning and end ---- */

static void
mark(js *J)
{
	W;
	int i;

	if (w == NULL)
		return;
	js_mark_cell(J, w->wraps);
	for (i = 0; i < PROTO_COUNT; i++)
		js_mark(J, w->protos[i]);
	for (i = 0; i < HOOK_COUNT; i++)
		js_mark(J, w->hooks[i]);
}

FN(fn_lib)
{
	(void)self;
	dom_lib(world_of(J), n, a);
	return JS_UNDEF;
}

static jsv
begin(js *J, void *with)
{
	static const struct js_def all[] = {
		{ "lib", fn_lib, 6, 0, 0 }, { "now", fn_now, 0, 0, 0 },
		{ "wake", fn_wake, 1, 0, 0 }, { "log", fn_log, 2, 0, 0 },
		{ "go", fn_go, 3, 0, 0 }, { "step", fn_step, 1, 0, 0 },
		{ "shut", fn_shut, 0, 0, 0 }, { "paper", fn_paper, 0, 0, 0 }, { "push", fn_push, 3, 0, 0 },
		{ "past", fn_past, 0, 0, 0 }, { "url", fn_url, 1, 0, 0 },
		{ "join", fn_join, 2, 0, 0 }, { "fetch", fn_fetch, 6, 0, 0 },
		{ "unfetch", fn_unfetch, 1, 0, 0 },
		{ "taken", fn_taken, 2, 0, 0 },
		{ "store", fn_store, 4, 0, 0 },
		{ "cookie", fn_cookie, 1, 0, 0 },
		{ "blob", fn_blob, 3, 0, 0 }, { "ask", fn_ask, 3, 0, 0 },
		{ "copy", fn_copy, 1, 0, 0 },
		{ "random", fn_random, 1, 0, 0 }, { "order", fn_order, 2, 0, 0 },
		{ "inflate", fn_inflate, 2, 0, 0 },
		{ "encode", fn_encode, 1, 0, 0 },
		{ "decode", fn_decode, 4, 0, 0 },
		{ "media", fn_media, 1, 0, 0 },
		{ "focus", fn_focus, 1, 0, 0 }, { "show", fn_show, 1, 0, 0 },
		{ "use", fn_use, 1, 0, 0 }, { "submit", fn_submit, 2, 0, 0 },
		{ "reset", fn_reset, 1, 0, 0 },
		{ "inOrder", fn_in_order, 2, 0, 0 },
		{ "ready", fn_ready, 0, 0, 0 }, { "jobs", fn_jobs, 0, 0, 0 },
		{ "look", fn_look, 1, 0, 0 },
		{ "document", fn_document, 0, 0, 0 },
		{ "dark", fn_dark, 0, 0, 0 },
		{ "digest", fn_digest, 2, 0, 0 },
		{ "mayRun", fn_may_run, 2, 0, 0 },
		{ "mayAsk", fn_may_ask, 1, 0, 0 }, { "make", fn_make, 2, 0, 0 },
		{ "nonce", fn_nonce, 1, 0, 0 },
		{ "serverTiming", fn_timing, 0, 0, 0 },
	};
	static const char *const names[] = {
#define H(x) #x,
		HOOKS(H)
#undef H
	};
	W;
	struct js_obj *lib = js_obj_new(J, P_OBJECT);
	jsv f, v[2];
	int i;

	(void)with;
	js_defs(J, lib, all, COUNT(all));
	dom_install(w, lib);
	inner_install(w, lib);
	wasm_install(J, lib);
	js_put_text(J, js_from_obj(lib), "agent", js_text(J, about.compat ?
	    NET_COMPAT : NET_AGENT));
	js_put_text(J, js_from_obj(lib), "compat", js_bool(about.compat));
	js_put_text(J, js_from_obj(lib), "quirks", js_bool(w->d->quirks));
	/* Without a name, functions don't show what they're made of. */
	f = js_eval(J, web_js, sizeof(web_js) - 1, "", 1);
	v[0] = js_from_obj(lib);
	v[1] = js_from_obj(J->global);
	f = js_call(J, f, JS_UNDEF, 2, v);
	for (i = 0; i < HOOK_COUNT; i++)
		w->hooks[i] = js_get_text(J, f, names[i]);
	return JS_UNDEF;
}

struct world *
world_new(struct page *p)
{
	struct world *w = xcalloc(1, sizeof(*w));
	struct node *n;
	js *J;
	int i;

	w->p = p;
	w->d = p->doc;
	p->resized = p->lit = p->told = false;
	for (i = 0; i < PROTO_COUNT; i++)
		w->protos[i] = JS_UNDEF;
	for (i = 0; i < HOOK_COUNT; i++)
		w->hooks[i] = JS_UNDEF;
	J = w->J = js_new_at(stack_base, MEMORY_MOST);
	w->wraps = js_arr_new(J, 0);
	J->host = w;
	J->mark = mark;
	J->report = report;
	J->module_want = module_want;
	J->module_url = module_url;
	traced = J;
	trace_script = script_where;
	p->world = w;
	if (!world_call(w, begin, NULL, NULL)) {
		/* Only if web.js is broken */
		if (js_is_obj(J->error))
			fprintf(stderr, "bryBrowser: web.js: %s\n", js_utf8(J,
			    js_to_str(J, js_get_text(J, J->error, "stack")),
			    NULL));
		w->dead = true;
		return w;
	}
	J->may_eval = may_eval;
	if (p->script != NULL) {
		struct script *s = w->scripts = xcalloc(1, sizeof(*s));

		s->is_module = about.kin.kind == KIN_MODULE;
		s->how = RUN_NOW;
		if (p->script_there) {
			s->text = p->script;
			s->len = p->script_len;
		} else {
			s->url = xstrdup(p->script);
			if (page_may(p, s->url) && !s->is_module)
				s->entry = page_text(p, s->url);
		}
	}
	for (n = p->doc->root; n != NULL; n = node_next_all(n, NULL))
		if (n->tag == TAG_script && n->space == SPACE_HTML)
			world_script(w, n, true);
		else if ((n->tag == TAG_video || n->tag == TAG_audio) &&
		    n->space == SPACE_HTML)
			dom_film(w, n);
	return w;
}

void
world_free(struct world *w)
{
	struct script *s;
	struct wait *q;
	struct blob *b;
	struct ask *k;
	int i;

	if (w == NULL)
		return;
	while ((s = w->scripts) != NULL) {
		w->scripts = s->next;
		free(s->url);
		free(s);
	}
	while ((q = w->waits) != NULL) {
		w->waits = q->next;
		free(q);
	}
	while ((b = w->blobs) != NULL) {
		w->blobs = b->next;
		free(b->url);
		free(b->data);
		free(b);
	}
	while ((k = w->asks) != NULL) {
		w->asks = k->next;
		ask_drop(k);
	}
	for (i = 0; i < COUNT(w->queries); i++)
		if (w->queries[i].q != NULL)
			css_query_free(w->queries[i].q);
	media_free(w);
	canvas_free(w);
	traced = traced == w->J ? NULL : traced;
	js_free(w->J);
	free(w);
}
