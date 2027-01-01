/* SPDX-License-Identifier: 0BSD */
#include "inner.h"
#include "jsdom.h"
#include "sock.h"
#include "vault.h"

#include <stdlib.h>
#include <string.h>

#define FN(name) static jsv name(js *J, jsv self, int n, jsv *a)
#define W struct world *w = world_of(J)

/* ---- Frames ---- */

struct inner *
inner_of(const struct page *p, const struct node *n)
{
	struct inner *in;

	for (in = p->inner; in != NULL && in->node != n; in = in->next)
		;
	return in;
}

static struct inner *
inner_by(const struct page *p, int id)
{
	struct inner *in;

	for (in = p->inner; in != NULL && in->id != id; in = in->next)
		;
	return in;
}

struct inner *
inner_named(const struct page *p, const char *name)
{
	struct inner *in;
	const char *v;

	for (in = p->inner; in != NULL; in = in->next)
		if (in->node != NULL && (v = node_attr(in->node, "name")) !=
		    NULL && strcmp(v, name) == 0)
			return in;
	return NULL;
}

/* Is there nothing to get for it? */
static bool
is_blank(const struct inner *in)
{
	const char *src = node_attr(in->node, "src");

	if (in->text != NULL || node_attr(in->node, "srcdoc") != NULL)
		return false;
	while (src != NULL && is_space(*src))
		src++;
	return src == NULL || *src == '\0' || starts(src, "about:") ||
	    starts(src, "javascript:");
}

void
inner_node(struct page *p, struct node *n)
{
	struct inner *in = inner_of(p, n), **at;
	const char *v = node_attr(n, "loading");

	if (about.to == NULL || n->tag != TAG_iframe)
		return;
	if (in == NULL) {
		in = xcalloc(1, sizeof(*in));
		in->id = ++p->last_inner;
		in->node = n;
		for (at = &p->inner; *at != NULL; at = &(*at)->next)
			;
		*at = in;
	}
	in->lazy = v != NULL && same(v, "lazy");
	in->fire = is_blank(in);
	in->loaded = in->fire;
	in->wanted = !in->fire || in->there;
}

static void
drop(struct page *p, struct inner *in)
{
	struct inner **at;

	for (at = &p->inner; *at != in; at = &(*at)->next)
		;
	*at = in->next;
	if (in->there && about.to != NULL) {
		put_int(wire_begin(about.to, FROM_DROP), in->id);
		wire_end(about.to);
	}
	free(in->text);
	free(in);
}

void
inner_gone(struct page *p, struct node *n)
{
	struct inner *in = inner_of(p, n);

	if (in != NULL)
		drop(p, in);
}

void
inner_free(struct page *p)
{
	while (p->inner != NULL)
		drop(p, p->inner);
}

static unsigned
box_of(const struct node *n)
{
	static const struct { const char *word; unsigned bit; } words[] = {
		{ "allow-same-origin", BOX_ORIGIN },
		{ "allow-scripts", BOX_SCRIPTS },
		{ "allow-forms", BOX_FORMS },
		{ "allow-popups", BOX_OPEN },
		{ "allow-top-navigation", BOX_TOP },
		{ "allow-top-navigation-by-user-activation", BOX_TOP },
		{ "allow-modals", BOX_SAY },
	};
	const char *v = node_attr(n, "sandbox");
	unsigned box = BOX_ALL;
	int i;

	if (v == NULL)
		return 0;
	while (*v != '\0') {
		size_t len;

		while (is_space(*v))
			v++;
		for (len = 0; v[len] != '\0' && !is_space(v[len]); len++)
			;
		for (i = 0; i < COUNT(words); i++)
			if (same_n(v, len, words[i].word))
				box &= ~words[i].bit;
		v += len;
	}
	return box;
}

/* Tell the window of a frame or a worker, for the first time or once more. */
static void
inner_say(int id, int kind, const char *url, const char *text, size_t n,
    const char *name, unsigned box, bool bare, const struct policy *rules)
{
	struct buf all = { 0 };
	struct buf *b = wire_begin(about.to, FROM_INNER);

	put_int(b, id);
	put_int(b, kind);
	put_text(b, url);
	put_int(b, text != NULL);
	put_bytes(b, text != NULL ? text : "", n);
	put_text(b, name);
	put_int(b, box);
	put_int(b, bare);
	/* What's written here may no more than this page. */
	policy_write(rules, &all);
	put_text(b, text != NULL ? all.p : NULL);
	buf_free(&all);
	wire_end(about.to);
}

static void
say_frame(struct page *p, struct inner *in)
{
	struct node *n = in->node;
	const char *src = node_attr(n, "src"), *doc = node_attr(n, "srcdoc"),
	    *v = node_attr(n, "scrolling"), *text = in->text != NULL ?
	    in->text : doc;
	bool bare = v != NULL && same(v, "no");
	size_t len = text != NULL ? strlen(text) : 0;
	struct request r = { 0 };
	char *url = NULL;

	if (text == NULL && !is_blank(in)) {
		while (is_space(*src))
			src++;
		if (starts(src, "blob:") && p->world != NULL && (v =
		    world_blob(p->world, src)) != NULL) {
			r.url = xstrdup(v);
			net_data(&r);
			buf_add(&r.data, "", 0);
			text = r.data.p;
			len = r.data.n;
		} else
			url = page_join(p, src);
		if (!page_lets(p, n, (struct deed){ .what = DUTY_FRAME,
		    .url = url != NULL ? url : src })) {
			free(url);
			url = NULL;
			text = NULL;
			len = 0;
		}
		if (url != NULL && !page_allowed(page_from(p), url)) {
			free(url);
			url = NULL;
		}
	}
	inner_say(in->id, KIN_FRAME, url != NULL ? url : text != NULL && text ==
	    r.data.p ? src : "about:blank", text, len, node_attr(n, "name"),
	    box_of(n), bare, p->policy);
	free(url);
	free(r.url);
	free(r.type);
	free(r.charset);
	free(r.final);
	free(r.error);
	buf_free(&r.data);
	in->there = true;
	in->wanted = false;
}

void
inner_need(struct page *p, struct inner *in)
{
	if (in->node != NULL && (in->wanted || !in->there))
		say_frame(p, in);
}

/* Those that can wait until the user is near them do. */
static bool
is_near(const struct page *p, const struct inner *in)
{
	float x, y;

	return !in->lazy || about.whole || (p->layout != NULL && in->node->box
	    != NULL && layout_where(in->node, &x, &y) && y < p->y + p->h * 3 &&
	    y > p->y - p->h * 3);
}

bool
inner_work(struct page *p, bool now)
{
	struct inner *in;
	bool any = false;

	for (in = p->inner; in != NULL; in = in->next)
		if (in->wanted && now && is_near(p, in)) {
			say_frame(p, in);
			any = true;
		}
	/* Scripts may take any of them out. */
	for (;;) {
		for (in = p->inner; in != NULL && !in->fire; in = in->next)
			;
		if (in == NULL)
			break;
		in->fire = false;
		if (p->world != NULL)
			world_picture(p->world, in->node, false);
	}
	return any;
}

bool
inner_busy(const struct page *p)
{
	const struct inner *in;

	for (in = p->inner; in != NULL; in = in->next)
		if (!in->loaded && !(in->lazy && !about.whole))
			return true;
	return false;
}

void
inner_stop(struct page *p)
{
	struct inner *in;

	for (in = p->inner; in != NULL; in = in->next)
		in->loaded = true;
}

/* ---- What the window says ---- */

struct told {
	const char *what;
	int who, id, code;
	bool clean, bytes, list;
	const char *name;
	struct reader *r;		/* the rest: ports, and what it is */
	const char *p;			/* or this */
	size_t n;
};

/* A message, as put_message() has written it */
static void
message(js *J, struct reader *r, bool ports, jsv *a)
{
	struct js_arr *names = js_arr_new(J, 0), *bufs;
	const char *p;
	size_t len;
	int i, k;

	a[0] = js_from_obj(names);
	k = ports ? get_num(r, 0, 1000) : 0;
	for (i = 0; i < k && !r->bad; i++)
		js_push(J, names, js_text(J, get_line(r)));
	p = get_bytes(r, &len);
	a[1] = js_text_n(J, p, len);
	bufs = js_arr_new(J, 0);
	a[2] = js_from_obj(bufs);
	k = get_num(r, 0, 1 << 20);
	for (i = 0; i < k && !r->bad; i++) {
		struct js_bytes *b;

		p = get_bytes(r, &len);
		if (r->bad)
			break;
		b = js_buffer(J, len);
		if (len > 0)
			memcpy(b->p, p, len);
		js_push(J, bufs, js_from_obj(b));
	}
}

/* What IndexedDB has kept */
static jsv
list(js *J, struct reader *r)
{
	int i, n = get_num(r, 0, 1 << 22);
	struct js_arr *all = js_arr_new(J, 0);
	jsv v = js_from_obj(all);

	for (i = 0; i < n && !r->bad; i++) {
		struct js_bytes *b;
		const char *p;
		size_t len;

		if (get_int(r) == 0) {
			js_push(J, all, JS_NULL);
			continue;
		}
		p = get_bytes(r, &len);
		b = js_buffer(J, len);
		if (len > 0)
			memcpy(b->p, p, len);
		js_push(J, all, js_from_obj(js_typed_new(J, TY_U8, b, 0,
		    len)));
	}
	return v;
}

static jsv
told(js *J, void *with)
{
	struct told *t = with;
	jsv a[8];
	int i;

	for (i = 0; i < 8; i++)
		a[i] = JS_UNDEF;
	a[0] = js_text(J, t->what);
	a[1] = js_num(t->who);
	a[2] = js_num(t->id);
	a[3] = t->name != NULL ? js_text(J, t->name) : JS_NULL;
	if (t->list) {
		a[4] = list(J, t->r);
		a[5] = js_num(t->code);
	} else if (t->r != NULL)
		message(J, t->r, strcmp(t->what, "cast") != 0, a + 4);
	else {
		if (t->bytes) {
			struct js_bytes *b = js_buffer(J, t->n);

			if (t->n > 0)
				memcpy(b->p, t->p, t->n);
			a[4] = js_from_obj(b);
		} else if (t->p != NULL)
			a[4] = js_text_n(J, t->p, t->n);
		a[5] = js_num(t->code);
		a[6] = js_bool(t->clean);
	}
	return world_hook(world_of(J), HOOK_told, 7, a);
}

static void
kin_is(struct reader *r)
{
	struct kin *k = &about.kin;
	char **texts[] = { &k->origin, &k->from, &k->base, &k->name,
	    &k->parent };
	int i;

	k->kind = get_num(r, KIN_TAB, KIN_MODULE);
	k->box = (unsigned)get_num(r, 0, BOX_ALL);
	k->up_is_top = get_int(r) != 0;
	k->bare = get_int(r) != 0;
	k->opener = get_int(r) != 0;
	for (i = 0; i < COUNT(texts); i++) {
		const char *s = get_text(r);

		free(*texts[i]);
		*texts[i] = s != NULL ? xstrdup(s) : NULL;
	}
}

bool
inner_hear(struct page *p, int what, struct reader *r)
{
	struct told t = { 0 };
	struct inner *in;

	switch (what) {
	case TO_KIN:
		kin_is(r);
		return true;
	case TO_LOADED:
		in = inner_by(p, (int)get_int(r));
		if (in != NULL && !in->wanted) {
			in->loaded = true;
			in->fire = true;
			/* No empty box where an ad would be: see ads_css. */
			if (get_int(r) != 0 && in->node != NULL) {
				node_set(p->doc, in->node, intern(
				    "bry-blocked", 11), "");
				p->need_style = p->need_all = true;
			}
		}
		return true;
	case TO_IN:
		in = inner_by(p, (int)get_int(r));
		if (in != NULL && in->node != NULL)
			page_focus(p, in->node);
		else if (p->focus != NULL && p->focus->tag == TAG_iframe)
			page_focus(p, NULL);
		return true;
	case TO_FAILED:
		t.what = "failed";
		t.id = (int)get_int(r);
		t.name = get_line(r);
		break;
	case TO_POSTED:
		t.what = "posted";
		t.who = (int)get_int(r);
		t.id = (int)get_int(r);
		t.name = get_line(r);
		t.r = r;
		break;
	case TO_PORT:
		t.what = "port";
		t.name = get_line(r);
		t.r = r;
		break;
	case TO_CAST:
		t.what = "cast";
		t.name = get_line(r);
		t.r = r;
		break;
	case TO_GONE:
		t.what = "gone";
		t.who = (int)get_int(r);
		t.id = (int)get_int(r);
		break;
	case TO_KEPT:
		t.what = "kept";
		t.id = (int)get_int(r);
		t.who = (int)get_int(r);
		t.code = (int)get_int(r);
		t.list = true;
		t.r = r;
		break;
	case TO_SOCK:
		t.what = "sock";
		t.id = (int)get_int(r);
		t.who = (int)get_int(r);
		t.p = get_bytes(r, &t.n);
		t.bytes = t.who == SOCK_BYTES;
		t.code = (int)get_int(r);
		t.clean = get_int(r) != 0;
		break;
	default:
		return false;
	}
	if (!r->bad && p->world != NULL)
		world_call(p->world, told, &t, NULL);
	return true;
}

/* ---- For scripts ---- */

/* The names of ports, a text and some buffers, for the wire */
static void
put_message(js *J, struct buf *b, const jsv *ports, jsv text, jsv bufs)
{
	struct js_arr *x;
	const char *s;
	size_t len;
	uint32_t i;

	if (ports != NULL) {
		x = js_list(J, *ports);
		put_int(b, x->n);
		for (i = 0; i < x->n; i++)
			put_text(b, js_utf8(J, js_to_str(J, x->v[i]), NULL));
	}
	s = js_utf8(J, js_to_str(J, text), &len);
	put_bytes(b, s, len);
	x = js_list(J, bufs);
	put_int(b, x->n);
	for (i = 0; i < x->n; i++) {
		const struct js_bytes *q = js_is(x->v[i], OBJ_BUFFER) ?
		    js_ptr(x->v[i]) : NULL;

		put_bytes(b, q != NULL ? (const char *)q->p : "", q != NULL ?
		    q->n : 0);
	}
}

static void
give(int what, struct buf *b)
{
	if (about.to != NULL) {
		buf_add(wire_begin(about.to, what), b->p, b->n);
		wire_end(about.to);
	}
	buf_free(b);
}

/* post(who, id, for which origin, ports, text, buffers) */
FN(fn_post)
{
	W;
	struct buf b = { 0 };
	jsv ports = ARG(3);
	int who = (int)js_to_num(J, ARG(0)), id = (int)js_to_num(J, ARG(1));
	const char *to = js_utf8(J, js_to_str(J, ARG(2)), NULL);
	struct inner *in;

	(void)self;
	if (who == WHO_INNER && (in = inner_by(w->p, id)) != NULL)
		inner_need(w->p, in);
	put_int(&b, who);
	put_int(&b, id);
	put_text(&b, to);
	put_message(J, &b, &ports, ARG(4), ARG(5));
	give(FROM_POST, &b);
	return JS_UNDEF;
}

/* port(name, ports, text, buffers), or only the name: it's here */
FN(fn_port)
{
	struct buf b = { 0 };
	jsv ports = ARG(1);

	(void)self;
	put_text(&b, js_utf8(J, js_to_str(J, ARG(0)), NULL));
	if (n > 1)
		put_message(J, &b, &ports, ARG(2), ARG(3));
	give(n > 1 ? FROM_PORT : FROM_PORT_AT, &b);
	return JS_UNDEF;
}

/* cast(name of the channel, text, buffers) */
FN(fn_cast)
{
	struct buf b = { 0 };

	(void)self;
	put_text(&b, js_utf8(J, js_to_str(J, ARG(0)), NULL));
	put_message(J, &b, NULL, ARG(1), ARG(2));
	give(FROM_CAST, &b);
	return JS_UNDEF;
}

/* sock(id, one of LIVE_..., and what it needs) */
FN(fn_sock)
{
	struct buf b = { 0 };
	int what = (int)js_to_num(J, ARG(1));
	const struct js_bytes *q;
	const char *s;
	size_t len, from;

	(void)self;
	put_int(&b, (int)js_to_num(J, ARG(0)));
	put_int(&b, what);
	switch (what) {
	case LIVE_OPEN:
		put_text(&b, js_utf8(J, js_to_str(J, ARG(2)), NULL));
		put_text(&b, js_utf8(J, js_to_str(J, ARG(3)), NULL));
		break;
	case LIVE_TEXT:
		s = js_utf8(J, js_to_str(J, ARG(2)), &len);
		put_bytes(&b, s, len);
		break;
	case LIVE_BYTES:
		q = js_is(ARG(2), OBJ_BUFFER) ? js_ptr(ARG(2)) : NULL;
		from = (size_t)js_to_num(J, ARG(3));
		len = (size_t)js_to_num(J, ARG(4));
		if (q == NULL || from > q->n || len > q->n - from)
			from = len = 0;
		put_bytes(&b, len > 0 ? (const char *)q->p + from : "", len);
		break;
	case LIVE_END:
		put_int(&b, (int)js_to_num(J, ARG(2)));
		s = js_utf8(J, js_to_str(J, ARG(3)), &len);
		put_bytes(&b, s, len);
		break;
	}
	give(FROM_SOCK, &b);
	return JS_UNDEF;
}

/* keep(what, id, lock, a, b, list of bytes or null) */
FN(fn_keep)
{
	struct js_arr *x = js_list(J, ARG(5));
	struct buf b = { 0 };
	int i, what = (int)js_to_num(J, ARG(0));

	(void)self;
	for (i = 0; i < 5; i++)
		put_int(&b, (int)js_to_num(J, ARG(i)));
	put_int(&b, what == KEEP_PUT ? x->n / 2 : x->n);
	for (i = 0; i < (int)x->n; i++) {
		const struct js_typed *q = js_is(x->v[i], OBJ_TYPED) ?
		    js_ptr(x->v[i]) : NULL;

		if (what == KEEP_PUT && i % 2 == 1)
			put_int(&b, q != NULL);
		if (q != NULL)
			put_bytes(&b, q->buf->p + q->at, q->n);
	}
	give(FROM_KEEP, &b);
	return JS_UNDEF;
}

/* What this page is, and in what */
FN(fn_kin)
{
	const struct kin *k = &about.kin;
	struct js_obj *o = js_obj_new(J, P_OBJECT);
	jsv v = js_from_obj(o);

	(void)self, (void)n, (void)a;
	js_put_text(J, v, "kind", js_num(k->kind));
	js_put_text(J, v, "upIsTop", js_bool(k->up_is_top));
	js_put_text(J, v, "opener", js_bool(k->opener));
	js_put_text(J, v, "origin", k->origin != NULL ? js_text(J, k->origin) :
	    JS_NULL);
	js_put_text(J, v, "own", js_bool(k->from == NULL));
	js_put_text(J, v, "name", js_text(J, k->name != NULL ? k->name : ""));
	js_put_text(J, v, "parent", k->parent != NULL ? js_text(J, k->parent) :
	    JS_NULL);
	return v;
}

/* A frame in another window: look(who, id, name). See kin_look(); or null */
FN(fn_look)
{
	char *s = about.look == NULL ? NULL : about.look((int)js_to_num(J,
	    ARG(0)), (int)js_to_num(J, ARG(1)), js_utf8(J, js_to_str(J,
	    ARG(2)), NULL));
	jsv v = s != NULL ? js_text(J, s) : JS_NULL;

	(void)self;
	free(s);
	return v;
}

/* The number of an <iframe>, or 0 if it's not in the page */
FN(fn_frame)
{
	struct node *e = dom_node(J, ARG(0));
	struct inner *in = e != NULL ? inner_of(world_of(J)->p, e) : NULL;

	(void)self;
	return js_num(in != NULL ? in->id : 0);
}

FN(fn_frames)
{
	W;
	struct js_arr *r = js_arr_new(J, 0);
	struct inner *in;

	(void)self, (void)n, (void)a;
	for (in = w->p->inner; in != NULL; in = in->next)
		if (in->node != NULL)
			js_push(J, r, dom_wrap(w, in->node));
	return js_from_obj(r);
}

/* frameText(id, HTML): that's its page now */
FN(fn_frame_text)
{
	W;
	struct inner *in = inner_by(w->p, (int)js_to_num(J, ARG(0)));
	const char *s = js_utf8(J, js_to_str(J, ARG(1)), NULL);

	(void)self;
	if (in == NULL || in->node == NULL)
		return JS_UNDEF;
	free(in->text);
	in->text = xstrdup(s);
	in->wanted = true;
	in->loaded = in->fire = false;
	return JS_UNDEF;
}

/* Send another window somewhere: goTo(GO_..., id, address, replace) */
FN(fn_go_to)
{
	W;
	int where = (int)js_to_num(J, ARG(0)), id = (int)js_to_num(J, ARG(1));
	const char *url = js_utf8(J, js_to_str(J, ARG(2)), NULL);
	bool replace = js_truth(J, ARG(3));
	struct inner *in;
	struct buf b = { 0 };

	(void)self;
	if (!page_allowed(page_from(w->p), url) || where <= GO_TAB || where >
	    GO_OPEN)
		return JS_UNDEF;
	if (where == GO_INNER) {
		in = inner_by(w->p, id);
		if (in == NULL)
			return JS_UNDEF;
		inner_need(w->p, in);
		in->loaded = in->fire = false;
	}
	put_text(&b, url);
	put_int(&b, 0);
	put_bytes(&b, "", 0);
	put_text(&b, NULL);
	put_int(&b, replace);
	put_int(&b, where);
	put_int(&b, id);
	put_int(&b, 1);
	put_int(&b, 0);
	give(FROM_GO, &b);
	return JS_UNDEF;
}

/* worker(address, a module?, name): its number, or 0 */
FN(fn_worker)
{
	W;
	const char *url = js_utf8(J, js_to_str(J, ARG(0)), NULL), *data = NULL,
	    *name = js_utf8(J, js_to_str(J, ARG(2)), NULL);
	int kind = js_truth(J, ARG(1)) ? KIN_MODULE : KIN_WORKER;
	struct request r = { 0 };
	struct inner *in, **at;

	(void)self;
	if (about.to == NULL)
		return js_num(0);
	if (starts(url, "blob:"))
		data = world_blob(w, url);
	else if (starts(url, "data:"))
		data = url;
	if ((starts(url, "blob:") && data == NULL) || !page_lets(w->p, NULL,
	    (struct deed){ .what = DUTY_WORKER, .url = url, .brought =
	    true }))
		return js_num(0);
	in = xcalloc(1, sizeof(*in));
	in->id = ++w->p->last_inner;
	in->there = in->loaded = true;
	for (at = &w->p->inner; *at != NULL; at = &(*at)->next)
		;
	*at = in;
	if (data != NULL) {
		char *text;
		size_t len;

		r.url = xstrdup(data);
		net_data(&r);
		buf_add(&r.data, "", 0);
		text = html_utf8(r.data.p, r.data.n, "utf-8", &len);
		inner_say(in->id, kind, url, text, len, name, 0, false,
		    w->p->policy);
		free(text);
		free(r.url);
		free(r.type);
		free(r.charset);
		free(r.final);
		free(r.error);
		buf_free(&r.data);
	} else
		inner_say(in->id, kind, url, NULL, 0, name, 0, false, NULL);
	return js_num(in->id);
}

FN(fn_drop)
{
	W;
	struct inner *in = inner_by(w->p, (int)js_to_num(J, ARG(0)));

	(void)self;
	if (in != NULL && in->node == NULL)
		drop(w->p, in);
	return JS_UNDEF;
}

/* A worker's script went wrong: failed(what happened) */
FN(fn_failed)
{
	struct buf b = { 0 };

	(void)self;
	put_text(&b, js_utf8(J, js_to_str(J, ARG(0)), NULL));
	give(FROM_FAILED, &b);
	return JS_UNDEF;
}

/* Shut a window that a script here has opened */
FN(fn_shut_other)
{
	struct buf b = { 0 };

	(void)self;
	put_int(&b, WHO_OPENED);
	put_int(&b, (int)js_to_num(J, ARG(0)));
	give(FROM_CLOSE, &b);
	return JS_UNDEF;
}

/* load(address): a script's text, right now, or null. For importScripts() */
FN(fn_load)
{
	W;
	const char *url = js_utf8(J, js_to_str(J, ARG(0)), NULL);
	int64_t since = now_ms();
	struct request *r;
	char *text;
	size_t len;
	jsv v = JS_NULL;

	(void)self;
	if (!page_lets(w->p, NULL, (struct deed){ .what = DUTY_SCRIPT, .url =
	    url, .brought = true }))
		return JS_NULL;
	if (starts(url, "blob:"))
		url = world_blob(w, url);
	if (url == NULL || about.load == NULL || !(starts(url, "data:") ||
	    page_may(w->p, url)))
		return JS_NULL;
	r = about.load(url);
	J->until += now_ms() - since;
	if (r != NULL && r->error == NULL && r->status < 400) {
		buf_add(&r->data, "", 0);
		text = html_utf8(r->data.p, r->data.n, r->charset != NULL ?
		    r->charset : "utf-8", &len);
		v = js_text_n(J, text, len);
		free(text);
	}
	net_free(r);
	return v;
}

/* run(text, its address): as a script of its own */
FN(fn_run)
{
	size_t len;
	const char *s = js_utf8(J, js_to_str(J, ARG(0)), &len);

	(void)self;
	return js_eval(J, arena_text(&world_of(J)->d->arena, s, len), len,
	    js_utf8(J, js_to_str(J, ARG(1)), NULL), 1);
}

void
inner_install(struct world *w, struct js_obj *to)
{
	static const struct js_def all[] = {
		{ "post", fn_post, 6, 0, 0 }, { "port", fn_port, 4, 0, 0 },
		{ "cast", fn_cast, 3, 0, 0 }, { "sock", fn_sock, 5, 0, 0 },
		{ "keep", fn_keep, 6, 0, 0 },
		{ "kin", fn_kin, 0, 0, 0 }, { "frame", fn_frame, 1, 0, 0 },
		{ "frames", fn_frames, 0, 0, 0 },
		{ "lookIn", fn_look, 3, 0, 0 },
		{ "frameText", fn_frame_text, 2, 0, 0 },
		{ "goTo", fn_go_to, 4, 0, 0 },
		{ "worker", fn_worker, 3, 0, 0 },
		{ "drop", fn_drop, 1, 0, 0 },
		{ "failed", fn_failed, 1, 0, 0 },
		{ "shutOther", fn_shut_other, 1, 0, 0 },
		{ "load", fn_load, 1, 0, 0 }, { "run", fn_run, 2, 0, 0 },
	};

	js_defs(w->J, to, all, COUNT(all));
}
