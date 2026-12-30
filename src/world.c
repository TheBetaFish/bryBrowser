/* SPDX-License-Identifier: 0BSD */
/* Running a page's scripts: when each one's turn is, timers, what the browser
 * does for them, and what stops them. */
#include "canvas.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "crypto.h"
#include "web.h"

enum {
	MEMORY_MOST = 768 * 1024 * 1024,
	TIME_MOST = 15000,		/* ms for one script */
	AT_ONCE = 80,			/* ms before the page is drawn again */
	STORE_MOST = 5 * 1024 * 1024,
};

#define FN(name) static jsv name(js *J, jsv self, int n, jsv *a)
#define W struct world *w = world_of(J)

bool world_talks;
static const void *stack_base;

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
		J->until = now_ms() + TIME_MOST;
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
	if (J->fatal)
		die(w);
	return ok;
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
	struct fired f = { h, true };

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
		if (s->url != NULL)
			world_picture(w, s->node, failed);
		return;
	}
	s->begun = s->done = true;
	if (s->url != NULL && (s->entry == NULL || s->entry->failed ||
	    s->entry->text == NULL)) {
		if (world_talks)
			fprintf(stderr, "not there: %s\n", s->url);
		world_picture(w, s->node, true);
		return;
	}
	if (s->entry != NULL) {
		t.s = s->entry->text;
		t.n = s->entry->len;
		t.name = s->url;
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
	s = xcalloc(1, sizeof(*s));
	s->node = n;
	s->is_module = module;
	if (src != NULL) {
		s->url = starts(src, "blob:") && world_blob(w, src) != NULL ?
		    xstrdup(world_blob(w, src)) : url_join(w->d->base, src);
		if (s->url == NULL)
			s->url = xstrdup(src);
		if (page_may(w->p, s->url) && !module)
			s->entry = page_text(w->p, s->url);
	}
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
		did = true;
	}
	if (!w->dead && (n = w->p->scrolled_in) != NULL) {
		w->p->scrolled_in = NULL;
		simple_event(w, "scroll", n);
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
	    w->p->laid) || w->p->resized || w->p->lit || w->p->scrolled || w->p->scrolled_in != NULL)
		return 1;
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
	return !w->dead && w->asks != NULL;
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

	if (!page_may(w->p, m->url)) {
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

static char *
origin_of(const char *url)
{
	struct url u;
	bool usual;

	if (!starts(url, "http") || !url_split(url, &u))
		return xstrdup("null");
	usual = u.port == (strcmp(u.scheme, "https") == 0 ? 443 : 80);
	return usual ? xprintf("%s://%s", u.scheme, u.host) :
	    xprintf("%s://%s:%d", u.scheme, u.host, u.port);
}

bool
world_same(const char *url, const char *other)
{
	char *a = origin_of(url), *b = origin_of(other);
	bool r = strcmp(a, b) == 0 && strcmp(a, "null") != 0;

	free(a);
	free(b);
	return r;
}

/* Is this in a header's list? */
static bool
listed(const char *heads, const char *header, const char *want, bool star)
{
	const char *p = heads;
	size_t n = strlen(header), len = strlen(want);

	while (p != NULL && *p != '\0') {
		const char *end = strchr(p, '\n');

		if (starts(p, header) && p[n] == ':') {
			const char *q = p + n + 1;

			while (q < end) {
				const char *z;

				while (q < end && (*q == ' ' || *q == ','))
					q++;
				for (z = q; z < end && *z != ',' && *z != ' ';
				    z++)
					;
				if (((size_t)(z - q) == len && same_n(q, len,
				    want)) || (star && z - q == 1 && *q ==
				    '*'))
					return true;
				q = z;
			}
		}
		p = end != NULL ? end + 1 : NULL;
	}
	return false;
}

/* Does the other site let this page read its answer? */
static bool
allowed(const struct ask *k, const char *heads)
{
	return listed(heads, "Access-Control-Allow-Origin", k->origin,
	    !k->with_cookies) && (!k->with_cookies || listed(heads,
	    "Access-Control-Allow-Credentials", "true", false));
}

struct answer { struct ask *k; struct request *r; const char *why; };

static jsv
answer(js *J, void *with)
{
	struct answer *q = with;
	struct request *r = q->r;
	jsv a[7];
	int i;

	for (i = 0; i < 7; i++)
		a[i] = JS_UNDEF;
	a[0] = js_num(q->k->id);
	if (q->why != NULL) {
		a[1] = js_num(-1);
		a[2] = js_text(J, q->why);
	} else {
		struct js_bytes *b;

		a[1] = js_num(q->k->blind ? 0 : r->status);
		a[2] = js_text(J, q->k->blind || r->heads == NULL ? "" :
		    r->heads);
		a[3] = js_text(J, r->final != NULL ? r->final : r->url);
		b = js_buffer(J, q->k->blind ? 0 : r->data.n);
		if (b->n > 0)
			memcpy(b->p, r->data.p, b->n);
		a[4] = js_from_obj(b);
		a[5] = js_text(J, r->type != NULL ? r->type : "");
		a[6] = js_bool(q->k->cors);
	}
	return world_hook(world_of(J), HOOK_fetched, 7, a);
}

static void
ask_free(struct ask *k)
{
	net_free(k->real);
	free(k->origin);
	free(k->names);
	free(k->method);
	free(k);
}

void
world_fetched(struct request *r)
{
	struct ask *k = r->who, **at;
	struct world *w = k->w;
	struct answer a = { k, r, NULL };

	k->r = NULL;
	if (r->error != NULL || r->status == 0)
		a.why = r->error != NULL ? r->error : "There was no answer.";
	else if (k->real != NULL) {
		/* The other site was asked if it's all right. */
		char *copy = xstrdup(k->names != NULL ? k->names : ""), *p =
		    copy, *z;
		bool ok = r->status >= 200 && r->status < 300 && allowed(k,
		    r->heads);

		ok = ok && (strcmp(k->method, "GET") == 0 || strcmp(k->method,
		    "HEAD") == 0 || strcmp(k->method, "POST") == 0 ||
		    listed(r->heads, "Access-Control-Allow-Methods", k->method,
		    !k->with_cookies));
		for (; *p != '\0'; p = z + (*z != '\0')) {
			z = p + strcspn(p, ",");
			if (*z != '\0')
				*z++ = '\0';
			else
				z = p + strlen(p);
			ok = ok && listed(r->heads,
			    "Access-Control-Allow-Headers", p, !k->with_cookies
			    && !same(p, "authorization"));
			if (*z == '\0')
				break;
			z--;
		}
		free(copy);
		if (ok) {
			k->r = k->real;
			k->real = NULL;
			net_ask(k->r);
			return;
		}
		a.why = "The other site doesn't allow this (CORS).";
	} else if (!k->blind) {
		char *o = origin_of(r->final != NULL ? r->final : r->url);

		if (strcmp(o, k->origin) != 0) {
			if (!starts(r->url, "data:") && !allowed(k, r->heads))
				a.why = "The other site doesn't allow this "
				    "(CORS).";
			k->cors = true;
		}
		free(o);
	}
	for (at = &w->asks; *at != k; at = &(*at)->next)
		;
	*at = k->next;
	if (world_talks && a.why != NULL)
		fprintf(stderr, "fetch: %s: %s\n", r->url, a.why);
	world_call(w, answer, &a, NULL);
	ask_free(k);
}

static bool
forbidden(const char *name, size_t n)
{
	static const char *const names[] = { "accept-charset",
	    "accept-encoding", "access-control-request-headers",
	    "access-control-request-method", "connection", "content-length",
	    "cookie", "cookie2", "date", "dnt", "expect", "host", "keep-alive",
	    "origin", "referer", "set-cookie", "te", "trailer",
	    "transfer-encoding", "upgrade", "user-agent", "via" };
	int i;

	for (i = 0; i < COUNT(names); i++)
		if (same_n(name, n, names[i]))
			return true;
	return starts(name, "proxy-") || starts(name, "sec-");
}

/* fetch(method, address, headers as [name, value, ...], body or null, mode,
 * credentials): gives a number that the answer comes with */
FN(fn_fetch)
{
	W;
	const char *method = js_utf8(J, js_to_str(J, ARG(0)), NULL), *p,
	    *url = js_utf8(J, js_to_str(J, ARG(1)), NULL), *mode =
	    js_utf8(J, js_to_str(J, ARG(4)), NULL), *cred = js_utf8(J,
	    js_to_str(J, ARG(5)), NULL), *type = NULL;
	struct js_arr *heads = js_list(J, ARG(2));
	const void *body = NULL;
	size_t len = 0;
	struct buf lines = { 0 }, names = { 0 };
	struct request *r;
	struct ask *k, *i;
	char *origin, *to, *mine;
	bool cross, simple;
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
	origin = origin_of(w->p->url);
	mine = origin_of(url);
	cross = strcmp(origin, mine) != 0 && !starts(url, "data:");
	free(mine);
	simple = strcmp(method, "GET") == 0 || strcmp(method, "HEAD") == 0 ||
	    strcmp(method, "POST") == 0;
	for (h = 0; h + 1 < heads->n; h += 2) {
		const char *name = said[h], *v = said[h + 1];
		size_t nn = strlen(name);

		if (nn == 0 || strpbrk(name, " \t\r\n:") != NULL ||
		    strpbrk(v, "\r\n") != NULL || forbidden(name, nn))
			continue;
		if (same(name, "content-type")) {
			type = v;
			if (find_in(v, "application/x-www-form-urlencoded") ==
			    v || find_in(v, "multipart/form-data") == v ||
			    find_in(v, "text/plain") == v)
				continue;
		} else {
			buf_printf(&lines, "%s: %s\r\n", name, v);
			if (same(name, "accept") || same(name,
			    "accept-language") || same(name,
			    "content-language"))
				continue;
		}
		simple = false;
		buf_printf(&names, "%s%s", names.n > 0 ? "," : "", name);
	}
	if (cross || (strcmp(method, "GET") != 0 && strcmp(method, "HEAD") !=
	    0))
		buf_printf(&lines, "Origin: %s\r\n", origin);
	to = xstrdup(url);
	k = xcalloc(1, sizeof(*k));
	k->w = w;
	k->id = ++w->asked;
	k->origin = origin;
	k->method = xstrdup(method);
	k->names = names.p;
	k->blind = cross && strcmp(mode, "no-cors") == 0;
	k->cors = cross;
	k->with_cookies = strcmp(cred, "include") == 0;
	r = xcalloc(1, sizeof(*r));
	r->url = to;
	r->referrer = xstrdup(w->p->url);
	r->what = WHAT_ASK;
	r->who = k;
	r->method = xstrdup(method);
	r->headers = lines.p;
	r->blind = strcmp(cred, "omit") == 0 || (cross && !k->with_cookies);
	if (body != NULL && strcmp(method, "GET") != 0 && strcmp(method,
	    "HEAD") != 0) {
		r->body = xmalloc(len + 1);
		memcpy(r->body, body, len);
		r->body[len] = '\0';
		r->body_len = len;
	}
	if (type != NULL && r->body != NULL)
		r->body_type = xstrdup(type);
	if (cross && !simple && !k->blind) {
		struct request *q = xcalloc(1, sizeof(*q));
		struct buf b = { 0 };

		buf_printf(&b, "Origin: %s\r\nAccess-Control-Request-Method: "
		    "%s\r\n", origin, method);
		if (k->names != NULL)
			buf_printf(&b, "Access-Control-Request-Headers: %s\r\n",
			    k->names);
		q->url = xstrdup(to);
		q->referrer = xstrdup(w->p->url);
		q->what = WHAT_ASK;
		q->who = k;
		q->method = xstrdup("OPTIONS");
		q->headers = b.p;
		q->blind = true;
		k->real = r;
		r = q;
	}
	k->r = r;
	k->next = w->asks;
	w->asks = k;
	net_ask(r);
	return js_num(k->id);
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
			if (k->r != NULL) {
				k->r->who = NULL;
				net_stop(k->r);
			}
			ask_free(k);
			break;
		}
	return JS_UNDEF;
}

/* ---- What's kept ---- */

static struct store *local;

/* store(session, what, key, value) */
FN(fn_store)
{
	W;
	struct store **all = js_truth(J, ARG(0)) ? &w->p->session : &local,
	    **at, *s;
	const char *what = js_utf8(J, js_to_str(J, ARG(1)), NULL), *key =
	    js_utf8(J, js_to_str(J, ARG(2)), NULL), *value = js_utf8(J,
	    js_to_str(J, ARG(3)), NULL);
	const char *mine;
	char *o = origin_of(w->p->url);
	struct js_arr *r;
	size_t used = 0;

	(void)self;
	mine = arena_text(&w->d->arena, o, strlen(o));
	free(o);
	if (*what == 'k') {			/* keys */
		r = js_arr_new(J, 0);
		for (s = *all; s != NULL; s = s->next)
			if (strcmp(s->origin, mine) == 0)
				js_push(J, r, js_text(J, s->key));
		return js_from_obj(r);
	}
	if (*what == 'c') {			/* clear */
		for (at = all; (s = *at) != NULL;) {
			if (strcmp(s->origin, mine) != 0) {
				at = &s->next;
				continue;
			}
			*at = s->next;
			free(s->origin);
			free(s->key);
			free(s->value);
			free(s);
		}
		return JS_UNDEF;
	}
	for (at = all; (s = *at) != NULL; at = &s->next) {
		if (strcmp(s->origin, mine) != 0)
			continue;
		if (strcmp(s->key, key) == 0)
			break;
		used += strlen(s->key) + strlen(s->value);
	}
	if (*what == 'g')
		return s != NULL ? js_text(J, s->value) : JS_NULL;
	if (*what == 'r') {
		if (s != NULL) {
			*at = s->next;
			free(s->origin);
			free(s->key);
			free(s->value);
			free(s);
		}
		return JS_UNDEF;
	}
	if (used + strlen(key) + strlen(value) > STORE_MOST)
		dom_fail(w, "QuotaExceededError", "There's no more room.");
	if (s == NULL) {
		s = xcalloc(1, sizeof(*s));
		s->origin = xstrdup(mine);
		s->key = xstrdup(key);
		*at = s;
	}
	free(s->value);
	s->value = xstrdup(value);
	return JS_UNDEF;
}

FN(fn_cookie)
{
	W;
	char *s;
	struct buf b = { 0 };

	(void)self;
	if (n > 0) {
		net_cookie_set(w->p->url, js_utf8(J, js_to_str(J, a[0]),
		    NULL));
		return JS_UNDEF;
	}
	s = net_cookies(w->p->url);
	buf_str(&b, s);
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

/* push(address, state as text, replace) */
FN(fn_push)
{
	W;
	const char *url = js_utf8(J, js_to_str(J, ARG(0)), NULL);
	char *x = origin_of(url), *y = origin_of(w->p->url);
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
	const char *s = p->npast > 0 ? p->past[p->at].state : NULL;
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
	W;
	int kind = (int)js_to_num(J, ARG(0));
	const char *text = js_utf8(J, js_to_str(J, ARG(1)), NULL), *with =
	    js_utf8(J, js_to_str(J, ARG(2)), NULL);
	int64_t since = now_ms();
	struct buf b = { 0 };
	char *r;

	(void)self;
	if (world_talks)
		fprintf(stderr, "says: %s\n", text);
	r = about.ask != NULL ? about.ask(w->p, kind, text, with) : NULL;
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
	w->p->around = (struct surround){ w->p->w, w->p->h, w->p->zoom,
	    about.dark };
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

	(void)self;
	page_flush(w->p, true);
	page_show(w->p, e);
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
		{ "shut", fn_shut, 0, 0, 0 }, { "push", fn_push, 3, 0, 0 },
		{ "past", fn_past, 0, 0, 0 }, { "url", fn_url, 1, 0, 0 },
		{ "join", fn_join, 2, 0, 0 }, { "fetch", fn_fetch, 6, 0, 0 },
		{ "unfetch", fn_unfetch, 1, 0, 0 },
		{ "store", fn_store, 4, 0, 0 },
		{ "cookie", fn_cookie, 1, 0, 0 },
		{ "blob", fn_blob, 3, 0, 0 }, { "ask", fn_ask, 3, 0, 0 },
		{ "copy", fn_copy, 1, 0, 0 },
		{ "random", fn_random, 1, 0, 0 },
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
	js_put_text(J, js_from_obj(lib), "agent", js_text(J, NET_AGENT));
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
	for (n = p->doc->root; n != NULL; n = node_next(n, NULL))
		if (n->tag == TAG_script && n->space == SPACE_HTML)
			world_script(w, n, true);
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
		if (k->r != NULL) {
			k->r->who = NULL;
			net_stop(k->r);
		}
		ask_free(k);
	}
	for (i = 0; i < COUNT(w->queries); i++)
		if (w->queries[i].q != NULL)
			css_query_free(w->queries[i].q);
	canvas_free(w);
	js_free(w->J);
	free(w);
}
