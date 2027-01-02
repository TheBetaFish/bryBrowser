/* SPDX-License-Identifier: 0BSD */
/* The document as scripts see it: elements, lists of them, their style and
 * where they are. What's easier to say in JavaScript is in web.js. */
#include "canvas.h"
#include "jsmedia.h"

#include <stdio.h>
#include <stdlib.h>

#include "choose.h"
#include "cssint.h"
#include "inner.h"
#include "layout.h"
#include "letters.h"

#define FN(name) static jsv name(js *J, jsv self, int n, jsv *a)

/* A <video>, an <audio> or a <source> in one is new (without a name), or one of
 * its attributes is; or it's gone (without an element's value). */
static void
filmed(struct world *w, struct node *n, const char *name, const char *value)
{
	jsv a[3];

	a[0] = dom_wrap(w, n);
	a[1] = name != NULL ? js_text(w->J, name) : JS_UNDEF;
	a[2] = value != NULL ? js_text(w->J, value) : JS_NULL;
	world_hook(w, HOOK_filmed, 3, a);
}

static jsv
film_in(js *J, void *with)
{
	filmed(world_of(J), with, NULL, NULL);
	return JS_UNDEF;
}

void
dom_film(struct world *w, struct node *n)
{
	world_call(w, film_in, n, NULL);
}
#define UNUSED (void)self, (void)n, (void)a
#define W struct world *w = world_of(J)
#define SELF struct node *e = dom_self(J, self)

static jsv form_get(js *J, struct js_obj *o, jsv key);

const struct js_host_class node_class = { .name = "Node" };
/* form.city is the field with that name. */
static const struct js_host_class form_class = { .name = "Node", .get =
    form_get };

struct node *
dom_node(js *J, jsv v)
{
	const struct js_host_class *c = js_is(v, OBJ_HOST) ?
	    ((struct js_host *)js_ptr(v))->cls : NULL;

	(void)J;
	if (c != &node_class && c != &form_class)
		return NULL;
	return ((struct js_host *)js_ptr(v))->p;
}

struct node *
dom_self(js *J, jsv v)
{
	struct node *n = dom_node(J, v);

	if (n == NULL)
		js_type_error(J, "Illegal invocation");
	return n;
}

static struct node *
want_node(js *J, jsv v)
{
	struct node *n = dom_node(J, v);

	if (n == NULL)
		js_type_error(J, "parameter is not of type 'Node'.");
	return n;
}

static jsv
proto_of(const struct world *w, const struct node *n)
{
	jsv v;

	switch (n->type) {
	case NODE_ROOT:
		return w->protos[PROTO_DOCUMENT];
	case NODE_TEXT:
		return w->protos[PROTO_TEXT];
	case NODE_COMMENT:
		return w->protos[PROTO_COMMENT];
	case NODE_FRAGMENT:
		return w->protos[n->host != NULL ? PROTO_SHADOW :
		    PROTO_FRAGMENT];
	default:
		break;
	}
	if (n->space == SPACE_SVG && n->tag != TAG_svg) {
		v = js_is_obj(w->protos[PROTO_SVG_KINDS]) ? js_get_text(
		    w->J, w->protos[PROTO_SVG_KINDS], n->name) : JS_UNDEF;
		return js_is_obj(v) ? v : w->protos[PROTO_SVG];
	}
	if (n->space == SPACE_SVG)
		return w->protos[PROTO_SVG_TOP];
	if (n->space != SPACE_HTML)
		return w->protos[PROTO_ELEMENT];
	if (n->tag == TAG_OTHER)
		return w->protos[strchr(n->name, '-') != NULL ? PROTO_CUSTOM :
		    PROTO_UNKNOWN];
	v = w->protos[n->tag];
	return js_is_obj(v) ? v : w->protos[PROTO_CUSTOM];
}

jsv
dom_wrap(struct world *w, struct node *n)
{
	js *J = w->J;
	struct js_host *h;

	if (n == NULL)
		return JS_NULL;
	if (n->js != NULL)
		return js_from_obj(n->js);
	h = js_obj_make(J, OBJ_HOST, sizeof(*h), js_obj(proto_of(w, n)));
	h->cls = &node_class;
	if (n->tag == TAG_form && n->space == SPACE_HTML && n->type ==
	    NODE_ELEMENT) {
		h->cls = &form_class;
		h->c.flags |= OBJ_ODD;
	}
	h->v = JS_UNDEF;
	h->p = n;
	js_push(J, w->wraps, js_from_obj(h));
	n->js = h;
	return js_from_obj(h);
}

void
dom_fail(struct world *w, const char *name, const char *why)
{
	jsv a[2] = { js_text(w->J, why), js_text(w->J, name) };

	js_throw(w->J, world_hook(w, HOOK_dom_error, 2, a));
}

bool
dom_connected(const struct world *w, const struct node *n)
{
	while (n != NULL && n != w->d->root)
		n = n->parent != NULL ? n->parent : n->host;
	return n != NULL;
}

void
dom_changed(struct world *w)
{
	w->p->need_style = w->p->need_all = true;
	w->p->soon = true;
}

/* Is it somewhere where it can be seen? */
static bool
is_shown(const struct node *n)
{
	for (; n != NULL; n = flat_up(n))
		if (n->type == NODE_ELEMENT && n->style != NULL &&
		    n->style->display == W_none)
			return false;
	return true;
}

/* The same if it was marked what can be different. Moved: things can have other
 * sizes, whatever their styles are. */
static void
marked(struct world *w, struct node *n, bool some, bool moved)
{
	struct page *p = w->p;

	p->need_style = p->soon = true;
	p->need_all = p->need_all || !some;
	/* If it waits already, n has to be there until then. */
	if (moved && (p->need_layout || is_shown(n)))
		page_layout(p, n);
}

/* What an element looks like can't depend on these, unless a rule says so. */
static bool
only_styles(const struct node *n, const char *name)
{
	return strcmp(name, "class") == 0 || strcmp(name, "style") == 0 ||
	    strcmp(name, "hidden") == 0 ||
	    strcmp(name, "role") == 0 || strcmp(name, "tabindex") == 0 ||
	    strcmp(name, "title") == 0 || starts(name, "aria-") || starts(name,
	    "data-") || (n->space == SPACE_HTML && strchr(n->name, '-') !=
	    NULL && strcmp(name, "id") != 0) || (n->space == SPACE_SVG &&
	    n->tag != TAG_svg);
}

/* Text that stays as long as the document */
const char *
dom_keep(struct world *w, jsv v, size_t *n)
{
	size_t len;
	const char *s = js_utf8(w->J, js_to_str(w->J, v), &len);

	if (w->d->arena.total > (size_t)1 << 30)
		js_out_of_memory(w->J);
	if (n != NULL)
		*n = len;
	return arena_text(&w->d->arena, s, len);
}

static const char *
name_arg(js *J, jsv v)
{
	size_t n;
	const char *s = js_utf8(J, js_to_str(J, v), &n);

	return intern(s, n);
}

/* Names in HTML are in lower case. */
static const char *
attr_name(js *J, const struct node *e, jsv v)
{
	size_t n;
	const char *s = js_utf8(J, js_to_str(J, v), &n);

	return e->space == SPACE_HTML ? intern_lower(s, n) : intern(s, n);
}

/* ---- Changing the tree ---- */

/* The picture of an <svg> has to be drawn anew. */
static void
svg_touch(struct world *w, struct node *n)
{
	while (n != NULL && !(n->type == NODE_ELEMENT && n->tag == TAG_svg))
		n = n->parent;
	for (; n != NULL; n = n->parent)
		if (n->type == NODE_ELEMENT && n->tag == TAG_svg &&
		    (n->parent == NULL || n->parent->space != SPACE_SVG)) {
			page_svg(w->p, n);
			return;
		}
}

struct changes {			/* what a hook has to hear of */
	struct js_arr *in, *out;
};

/* What's new in the page, and who has to hear of it */
struct news {
	struct js_arr *all, *scripts, *films;
};

static void
came_note(js *J, struct js_arr **to, struct world *w, struct node *n)
{
	if (*to == NULL)
		*to = js_arr_new(J, 0);
	js_push(J, *to, dom_wrap(w, n));
}

static void
came_in(struct world *w, struct node *top, struct news *s)
{
	struct node *n;
	js *J = w->J;

	if (top->type == NODE_FRAGMENT && top->added != NULL)
		came_in(w, top->added, s);
	for (n = top; n != NULL; n = node_next(n, top)) {
		if (n->type != NODE_ELEMENT)
			continue;
		switch (n->tag) {
		case TAG_script:
			if (!n->ran && n->space == SPACE_HTML)
				came_note(J, &s->scripts, w, n);
			break;
		case TAG_link: case TAG_style:
			page_sheet(w->p, n);
			break;
		case TAG_svg:
			svg_touch(w, n);
			break;
		case TAG_iframe:
			inner_node(w->p, n);
			break;
		case TAG_img:
			page_source(w->p, n);
			break;
		case TAG_source:
			page_source(w->p, n);
			/* FALLTHROUGH */
		case TAG_video: case TAG_audio:
			if (n->space == SPACE_HTML)
				came_note(J, &s->films, w, n);
			break;
		case TAG_OTHER:
			if (w->customs && strchr(n->name, '-') != NULL)
				n->custom = true;
			break;
		default:
			break;
		}
		if (n->custom || n->shadow != NULL)
			came_note(J, &s->all, w, n);
		if (n->shadow != NULL)
			came_in(w, n->shadow, s);
	}
}

static void
came(struct world *w, struct node *top)
{
	struct node *n;
	struct news s = { 0 };
	uint32_t i;

	if (!dom_connected(w, top))
		return;
	if (top->space == SPACE_SVG && top->tag != TAG_svg)
		svg_touch(w, top);
	came_in(w, top, &s);
	if (s.all != NULL) {
		jsv v = js_from_obj(s.all);

		world_hook(w, HOOK_connected, 1, &v);
	}
	for (i = 0; s.films != NULL && i < s.films->n; i++)
		filmed(w, dom_node(w->J, s.films->v[i]), NULL, NULL);
	for (i = 0; s.scripts != NULL && i < s.scripts->n; i++) {
		n = dom_node(w->J, s.scripts->v[i]);
		if (dom_connected(w, n))
			world_script(w, n, false);
	}
}

/* It isn't shown any more. */
static void
gone(struct world *w, struct node *top, bool was_there)
{
	struct node *n;
	struct js_arr *all = NULL;

	if (!was_there)
		return;
	if (top->type == NODE_FRAGMENT && top->added != NULL)
		gone(w, top->added, true);
	for (n = top; n != NULL; n = node_next_all(n, top)) {
		n->box = NULL;
		n->laid = 0;
	}
	for (n = top; n != NULL; n = node_next(n, top)) {
		n->style = n->before = n->after = n->backdrop = NULL;
		if (n->type != NODE_ELEMENT)
			continue;
		n->over = n->over_kind = 0;
		n->hovered = n->pressed = false;
		page_gone(w->p, n);
		if ((n->tag == TAG_video || n->tag == TAG_audio) && n->space ==
		    SPACE_HTML && n->js != NULL)
			filmed(w, n, "", NULL);
		if (n->custom || n->shadow != NULL) {
			if (all == NULL)
				all = js_arr_new(w->J, 0);
			js_push(w->J, all, dom_wrap(w, n));
		}
		if (n->shadow != NULL)
			gone(w, n->shadow, true);
	}
	if (all != NULL) {
		jsv v = js_from_obj(all);

		world_hook(w, HOOK_disconnected, 1, &v);
	}
}

static void
tell_children(struct world *w, struct node *to, struct js_arr *in,
    struct js_arr *out, struct node *prev, struct node *next)
{
	js *J = w->J;
	jsv a[6];

	a[0] = js_text(J, "childList");
	a[1] = dom_wrap(w, to);
	a[2] = in != NULL ? js_from_obj(in) : JS_UNDEF;
	a[3] = out != NULL ? js_from_obj(out) : JS_UNDEF;
	a[4] = dom_wrap(w, prev);
	a[5] = dom_wrap(w, next);
	world_hook(w, HOOK_mutated, 6, a);
}

/* What stands in the slots around n can go to others now. */
static void
slots_moved(struct node *n)
{
	while (n->parent != NULL)
		n = n->parent;
	if (n->host != NULL) {
		css_mark(n->host, REACH_INSIDE);
		layout_forget(n->host);
	}
}

static bool
has_slot(const struct node *top)
{
	const struct node *n;

	for (n = top; n != NULL; n = node_next(n, top))
		if (n->tag == TAG_slot)
			return true;
	return false;
}

/* One came into n, or went. */
static void
marked_inside(struct world *w, struct node *n, const struct node *came)
{
	marked(w, n, css_mark_inside(w->p->styles, n, came), true);
	if (came != NULL && has_slot(came))
		slots_moved(n);
}

/* Something is different inside of it. */
static void
inside_changed(struct world *w, struct node *n, const struct node *came)
{
	w->version++;
	if (n->host != NULL || (n->type == NODE_ELEMENT && n->shadow != NULL)) {
		jsv v = dom_wrap(w, n);

		world_hook(w, HOOK_slots, 1, &v);
	}
	if (!dom_connected(w, n))
		return;
	if (n->shadow != NULL)
		layout_forget(n);
	marked_inside(w, n, came);
	if (n->type != NODE_ELEMENT)
		return;
	if (n->tag == TAG_style)
		page_sheet(w->p, n);
	else if (n->tag == TAG_title && n->space == SPACE_HTML)
		page_retitle(w->p);
	else if (n->space == SPACE_SVG)
		svg_touch(w, n);
	else if (n->tag == TAG_textarea || n->tag == TAG_select || n->tag ==
	    TAG_option || n->tag == TAG_optgroup)
		page_field(w->p, n);
	else if (n->tag == TAG_script && !n->ran && n->first != NULL)
		world_script(w, n, false);
}

/* n comes into to, or goes: are things in other <slot>s then? */
static void
slots_in(struct world *w, const struct node *to, const struct node *n)
{
	const struct node *k;
	bool other = to != NULL && to->shadow != NULL;

	if (w->d->shadows == 0 || !w->d->slots_full)
		return;
	for (k = n; k != NULL && !other; k = node_next_all(k, n))
		other = k->shadow != NULL || k->tag == TAG_slot;
	if (other)
		slots_clear(w->d);
}

static void
take_out(struct world *w, struct node *n)
{
	struct node *from = n->parent, *prev = n->prev, *next = n->next;
	bool there;

	if (from == NULL)
		return;
	there = dom_connected(w, n);
	choose_out(w->p, n);
	slots_in(w, from, n);
	node_take(n);
	gone(w, n, there);
	inside_changed(w, from, n);
	if (w->watching) {
		struct js_arr *out = js_arr_new(w->J, 1);

		js_push(w->J, out, dom_wrap(w, n));
		tell_children(w, from, NULL, out, prev, next);
	}
}

static void
put_in(struct world *w, struct node *to, struct node *n, struct node *before)
{
	js *J = w->J;
	const struct node *k;
	struct node *prev;
	struct js_arr *in = NULL;

	for (k = to; k != NULL; k = k->parent != NULL ? k->parent : k->host)
		if (k == n)
			dom_fail(w, "HierarchyRequestError", "The new child "
			    "element contains the parent.");
	if (before != NULL && before->parent != to)
		dom_fail(w, "NotFoundError", "The node before which the new "
		    "node is to be inserted is not a child of this node.");
	if (to->type == NODE_TEXT || to->type == NODE_COMMENT || n->type ==
	    NODE_ROOT)
		dom_fail(w, "HierarchyRequestError", "This node type does not "
		    "support this method.");
	if (w->d->nodes > 3000000)
		js_out_of_memory(J);
	if (before == n)
		before = n->next;
	if (n->type == NODE_FRAGMENT) {
		struct js_arr *all;
		uint32_t i;
		bool there = dom_connected(w, to);

		if (n->first == NULL)
			return;
		all = js_arr_new(J, 0);
		slots_in(w, to, n);
		prev = before != NULL ? before->prev : to->last;
		while (n->first != NULL) {
			struct node *m = n->first;

			js_push(J, all, dom_wrap(w, m));
			choose_out(w->p, m);
			node_take(m);
			node_put(to, m, before);
			choose_in(w->p, m);
			if (there)
				marked_inside(w, to, m);
		}
		inside_changed(w, to, NULL);
		if (w->watching)
			tell_children(w, to, all, NULL, prev, before);
		for (i = 0; i < all->n; i++) {
			struct node *m = dom_node(J, all->v[i]);

			if (m->parent == to)
				came(w, m);
		}
		return;
	}
	if (n->parent != NULL)
		take_out(w, n);
	if (before != NULL && before->parent != to)
		before = NULL;		/* a script has moved it just now */
	prev = before != NULL ? before->prev : to->last;
	slots_in(w, to, n);
	node_put(to, n, before);
	choose_in(w->p, n);
	inside_changed(w, to, n);
	if (w->watching) {
		in = js_arr_new(J, 1);
		js_push(J, in, dom_wrap(w, n));
		tell_children(w, to, in, NULL, prev, before);
	}
	came(w, n);
}

/* All that's in it goes. */
static void
empty(struct world *w, struct node *n)
{
	js *J = w->J;
	struct js_arr *out = NULL;
	bool there = dom_connected(w, n), any = n->first != NULL;
	struct node *k;

	if (w->watching && any)
		out = js_arr_new(J, 0);
	while ((k = n->first) != NULL) {
		if (out != NULL)
			js_push(J, out, dom_wrap(w, k));
		choose_out(w->p, k);
		slots_in(w, n, k);
		node_take(k);
		gone(w, k, there);
		if (there)
			marked_inside(w, n, k);
	}
	if (!any)
		return;
	inside_changed(w, n, NULL);
	if (out != NULL)
		tell_children(w, n, NULL, out, NULL, NULL);
}

static void
text_set(struct world *w, struct node *n, jsv v)
{
	jsv was = JS_UNDEF, a[7];
	const char *text;
	js *J = w->J;
	size_t len;

	if (w->watching)
		was = js_text_n(J, n->text != NULL ? n->text : "",
		    n->text_len);
	text = dom_keep(w, v, &len);
	choose_text(w->p, n, text, len);
	n->text = text;
	n->text_len = len;
	w->version++;
	if (n->parent != NULL && n->type == NODE_TEXT)
		inside_changed(w, n->parent, NULL);
	if (w->watching) {
		a[0] = js_text(J, "characterData");
		a[1] = dom_wrap(w, n);
		a[2] = a[3] = JS_UNDEF;
		a[4] = a[5] = JS_NULL;
		a[6] = was;
		world_hook(w, HOOK_mutated, 7, a);
	}
}

/* ---- Node ---- */

FN(node_type)
{
	static const int types[] = { 9, 1, 3, 8, 11 };

	SELF;
	UNUSED;
	return js_num(types[e->type]);
}

static jsv
tag_name(js *J, const struct node *e)
{
	struct buf b = { 0 };
	const char *s;

	if (e->space != SPACE_HTML)
		return js_atom_text(J, e->name, strlen(e->name));
	for (s = e->name; *s != '\0'; s++)
		buf_char(&b, *s >= 'a' && *s <= 'z' ? (char)(*s - 32) : *s);
	buf_add(&b, "", 0);
	return js_atom(J, js_text_buf(J, &b));
}

FN(node_name)
{
	SELF;
	UNUSED;
	switch (e->type) {
	case NODE_ELEMENT:
		return tag_name(J, e);
	case NODE_TEXT:
		return js_text(J, "#text");
	case NODE_COMMENT:
		return js_text(J, "#comment");
	case NODE_ROOT:
		return js_text(J, "#document");
	default:
		return js_text(J, "#document-fragment");
	}
}

enum { STEP_PARENT, STEP_PARENT_ELEMENT, STEP_FIRST, STEP_LAST, STEP_NEXT,
	STEP_PREV, STEP_FIRST_ELEMENT, STEP_LAST_ELEMENT, STEP_NEXT_ELEMENT,
	STEP_PREV_ELEMENT };

/* All the ways to go from one node to another */
FN(node_step)
{
	W;
	SELF;
	UNUSED;
	switch (J->callee->magic) {
	case STEP_PARENT:
		return dom_wrap(w, e->parent);
	case STEP_PARENT_ELEMENT:
		return dom_wrap(w, e->parent != NULL && e->parent->type ==
		    NODE_ELEMENT ? e->parent : NULL);
	case STEP_FIRST:
		return dom_wrap(w, e->first);
	case STEP_LAST:
		return dom_wrap(w, e->last);
	case STEP_NEXT:
		return dom_wrap(w, e->next);
	case STEP_PREV:
		return dom_wrap(w, e->prev);
	case STEP_FIRST_ELEMENT:
		for (e = e->first; e != NULL && e->type != NODE_ELEMENT; e =
		    e->next)
			;
		return dom_wrap(w, e);
	case STEP_LAST_ELEMENT:
		for (e = e->last; e != NULL && e->type != NODE_ELEMENT; e =
		    e->prev)
			;
		return dom_wrap(w, e);
	case STEP_NEXT_ELEMENT:
		while ((e = e->next) != NULL && e->type != NODE_ELEMENT)
			;
		return dom_wrap(w, e);
	default:
		while ((e = e->prev) != NULL && e->type != NODE_ELEMENT)
			;
		return dom_wrap(w, e);
	}
}

FN(node_connected)
{
	W;
	SELF;
	UNUSED;
	return js_bool(dom_connected(w, e));
}

FN(node_value)
{
	SELF;
	UNUSED;
	if (e->type != NODE_TEXT && e->type != NODE_COMMENT)
		return JS_NULL;
	return js_text_n(J, e->text != NULL ? e->text : "", e->text_len);
}

FN(node_set_value)
{
	W;
	SELF;
	if (e->type == NODE_TEXT || e->type == NODE_COMMENT)
		text_set(w, e, js_is_none(ARG(0)) ? js_text(J, "") : ARG(0));
	return JS_UNDEF;
}

FN(node_content)
{
	SELF;
	struct buf b = { 0 };

	UNUSED;
	if (e->type == NODE_TEXT || e->type == NODE_COMMENT)
		return node_value(J, self, n, a);
	if (e->type == NODE_ROOT)
		return JS_NULL;
	buf_add(&b, "", 0);
	node_text(e, &b);
	return js_text_buf(J, &b);
}

FN(node_set_content)
{
	W;
	SELF;
	jsv v = js_is_none(ARG(0)) ? js_text(J, "") : js_to_str(J, ARG(0));

	if (e->type == NODE_TEXT || e->type == NODE_COMMENT) {
		text_set(w, e, v);
		return JS_UNDEF;
	}
	if (e->type == NODE_ROOT)
		return JS_UNDEF;
	/* A single text can be used again. */
	if (e->first != NULL && e->first == e->last && e->first->type ==
	    NODE_TEXT && js_len(v) > 0 && !w->watching) {
		if (e->first->js == NULL) {
			text_set(w, e->first, v);
			return JS_UNDEF;
		}
	}
	empty(w, e);
	if (js_len(v) > 0) {
		struct node *t = node_new(w->d, NODE_TEXT);

		t->text = dom_keep(w, v, &t->text_len);
		put_in(w, e, t, NULL);
	}
	return JS_UNDEF;
}

FN(node_append)
{
	W;
	SELF;

	put_in(w, e, want_node(J, ARG(0)), NULL);
	return ARG(0);
}

FN(node_insert)
{
	W;
	SELF;

	put_in(w, e, want_node(J, ARG(0)), js_is_none(ARG(1)) ? NULL :
	    want_node(J, ARG(1)));
	return ARG(0);
}

FN(node_remove)
{
	W;
	SELF;
	struct node *k = want_node(J, ARG(0));

	if (k->parent != e)
		dom_fail(w, "NotFoundError", "The node to be removed is not a "
		    "child of this node.");
	take_out(w, k);
	return ARG(0);
}

FN(node_replace)
{
	W;
	SELF;
	struct node *new = want_node(J, ARG(0)), *old = want_node(J, ARG(1)),
	    *next;

	if (old->parent != e)
		dom_fail(w, "NotFoundError", "The node to be replaced is not a "
		    "child of this node.");
	if (new == old)
		return ARG(1);
	next = old->next == new ? new->next : old->next;
	take_out(w, old);
	put_in(w, e, new, next != NULL && next->parent == e ? next : NULL);
	return ARG(1);
}

/* element.remove() */
FN(node_leave)
{
	W;
	SELF;
	UNUSED;
	take_out(w, e);
	return JS_UNDEF;
}

FN(node_clone)
{
	W;
	SELF;
	struct node *c, *k;

	if (e->type == NODE_ROOT)
		dom_fail(w, "NotSupportedError", "Documents can't be cloned.");
	c = node_copy(w->d, e, js_truth(J, ARG(0)));
	if (w->customs)
		for (k = c; k != NULL; k = node_next(k, c))
			if (k->type == NODE_ELEMENT && k->tag == TAG_OTHER &&
			    strchr(k->name, '-') != NULL) {
				jsv v = dom_wrap(w, k);

				world_hook(w, HOOK_create, 1, &v);
			}
	/* What was typed goes along. */
	if (e->field != NULL && field_kind(e) != FIELD_NONE && field_kind(e) !=
	    FIELD_SELECT) {
		struct field *f = field_get(c);

		if (e->field->edit.text.p != NULL)
			edit_set(&f->edit, e->field->edit.text.p);
		f->checked = e->field->checked;
	}
	return dom_wrap(w, c);
}

FN(node_contains)
{
	SELF;
	const struct node *k = dom_node(J, ARG(0));

	for (; k != NULL; k = k->parent)
		if (k == e)
			return JS_TRUE;
	return JS_FALSE;
}

FN(node_has_children)
{
	SELF;
	UNUSED;
	return js_bool(e->first != NULL);
}

FN(node_compare)
{
	SELF;
	const struct node *o = want_node(J, ARG(0)), *k, *m;
	int de = 0, dk = 0;

	if (e == o)
		return js_num(0);
	for (k = e; k->parent != NULL; k = k->parent)
		de++;
	for (m = o; m->parent != NULL; m = m->parent)
		dk++;
	if (k != m)
		return js_num(1 | 32 | (e < o ? 4 : 2));
	k = e;
	m = o;
	for (; de > dk; de--)
		k = k->parent;
	for (; dk > de; dk--)
		m = m->parent;
	if (k == m)
		return js_num(k == e ? 16 | 4 : 8 | 2);
	while (k->parent != m->parent) {
		k = k->parent;
		m = m->parent;
	}
	for (; k != NULL; k = k->next)
		if (k == m)
			return js_num(4);
	return js_num(2);
}

FN(node_normalize)
{
	W;
	SELF;
	struct node *k, *next;

	UNUSED;
	for (k = e->first; k != NULL; k = next) {
		next = node_next(k, e);
		if (k->type != NODE_TEXT)
			continue;
		if (k->text_len == 0) {
			take_out(w, k);
			continue;
		}
		if (k->next != NULL && k->next->type == NODE_TEXT) {
			struct node *m = k->next;
			char *both = arena_get(&w->d->arena, k->text_len +
			    m->text_len + 1);

			memcpy(both, k->text, k->text_len);
			memcpy(both + k->text_len, m->text, m->text_len);
			k->text = both;
			k->text_len += m->text_len;
			take_out(w, m);
			next = k;
		}
	}
	return JS_UNDEF;
}

/* ---- Lists of elements ---- */

enum list_kind { LIST_FIXED, LIST_CHILDREN, LIST_NODES, LIST_TAG, LIST_CLASS,
	LIST_NAME, LIST_FORMS, LIST_LINKS, LIST_FIELDS, LIST_OPTIONS,
	LIST_ROWS, LIST_CELLS, LIST_SCRIPTS, LIST_IMAGES, LIST_PICKED,
	LIST_BODIES, LIST_ANCHORS, LIST_EMBEDS, LIST_GROUP };
struct list {
	enum list_kind kind;
	struct node *root;
	const char *names[8];
	int nnames;
	unsigned version;
	bool fresh;
	struct node **v;
	int n, room;
};

static void
list_add(struct list *l, struct node *n)
{
	if (l->n == l->room) {
		l->room = l->room > 0 ? l->room * 2 : 8;
		l->v = xrealloc(l->v, sizeof(*l->v) * (size_t)l->room);
	}
	l->v[l->n++] = n;
}

static bool
called(const struct node *n, const char *name)
{
	const char *v;

	return *name != '\0' && ((n->id != NULL && strcmp(n->id, name) == 0) ||
	    ((v = node_attr(n, "name")) != NULL && strcmp(v, name) == 0));
}

static bool
list_wants(const struct list *l, const struct node *n)
{
	const char *v;
	int i, k;

	switch (l->kind) {
	case LIST_TAG:
		return l->nnames == 0 || n->name == l->names[n->space ==
		    SPACE_HTML ? 0 : 1];
	case LIST_CLASS:
		for (i = 0; i < l->nnames; i++) {
			for (k = 0; k < n->nclasses; k++)
				if (n->classes[k] == l->names[i])
					break;
			if (k == n->nclasses)
				return false;
		}
		return l->nnames > 0;
	case LIST_NAME:
		v = node_attr(n, "name");
		return v != NULL && strcmp(v, l->names[0]) == 0;
	case LIST_FORMS:
		return n->tag == TAG_form;
	case LIST_LINKS:
		return (n->tag == TAG_a || n->tag == TAG_area) &&
		    node_attr(n, "href") != NULL;
	case LIST_ANCHORS:
		return n->tag == TAG_a && node_attr(n, "name") != NULL;
	case LIST_EMBEDS:
		return n->tag == TAG_embed;
	case LIST_GROUP:
		if (!called(n, l->names[0]))
			return false;
		/* fall through */
	case LIST_FIELDS:
		return (field_kind(n) != FIELD_NONE && field_kind(n) !=
		    FIELD_IMAGE) || n->tag == TAG_fieldset || n->tag ==
		    TAG_output || n->tag == TAG_object;
	case LIST_OPTIONS:
		return n->tag == TAG_option;
	case LIST_PICKED:
		return n->tag == TAG_option && option_picked(l->root, n);
	case LIST_ROWS:
		return n->tag == TAG_tr;
	case LIST_CELLS:
		return n->tag == TAG_td || n->tag == TAG_th;
	case LIST_BODIES:
		return n->tag == TAG_tbody;
	case LIST_SCRIPTS:
		return n->tag == TAG_script;
	case LIST_IMAGES:
		return n->tag == TAG_img;
	default:
		return false;
	}
}

static void
list_fill(struct world *w, struct list *l)
{
	struct node *n;
	const char *form;

	if (l->fresh && (l->kind == LIST_FIXED || l->version == w->version))
		return;
	l->fresh = true;
	l->version = w->version;
	if (l->kind == LIST_FIXED)
		return;
	l->n = 0;
	if (l->kind == LIST_CHILDREN || l->kind == LIST_NODES) {
		for (n = l->root->first; n != NULL; n = n->next)
			if (l->kind == LIST_NODES || n->type == NODE_ELEMENT)
				list_add(l, n);
		return;
	}
	if ((l->kind == LIST_FIELDS || l->kind == LIST_GROUP) && l->root->tag ==
	    TAG_form) {
		/* Some may be elsewhere. */
		for (n = l->root; n->parent != NULL; n = n->parent)
			;
		for (; n != NULL; n = node_next(n, NULL)) {
			if (n->type != NODE_ELEMENT || !list_wants(l, n))
				continue;
			form = node_attr(n, "form");
			if (form != NULL ? l->root->id != NULL && strcmp(form,
			    l->root->id) == 0 : field_form(n) == l->root)
				list_add(l, n);
		}
		return;
	}
	for (n = node_next(l->root, l->root); n != NULL; n = node_next(n,
	    l->root))
		if (n->type == NODE_ELEMENT && list_wants(l, n))
			list_add(l, n);
}

static jsv list_make(struct world *w, enum list_kind kind, struct node *root,
    const char *names);

static jsv
list_get(js *J, struct js_obj *o, jsv key)
{
	struct world *w = world_of(J);
	struct list *l = ((struct js_host *)o)->p;
	const char *name;
	int i, k;

	if (js_is_num(key)) {
		double d = js_double(key);

		list_fill(w, l);
		return d < l->n ? dom_wrap(w, l->v[(int)d]) : JS_HOLE;
	}
	if (key == NAME(length)) {
		list_fill(w, l);
		return js_num(l->n);
	}
	if (!js_is_str(key) || l->kind == LIST_NODES || l->kind == LIST_FIXED)
		return JS_HOLE;
	/* Elements by their names, like form.elements.city */
	name = js_utf8(J, key, NULL);
	list_fill(w, l);
	for (i = 0; i < l->n; i++)
		if (called(l->v[i], name))
			break;
	if (i == l->n)
		return JS_HOLE;
	if (l->kind == LIST_FIELDS)	/* there can be some of them */
		for (k = i + 1; k < l->n; k++)
			if (called(l->v[k], name))
				return list_make(w, LIST_GROUP, l->root, name);
	return dom_wrap(w, l->v[i]);
}

static jsv
form_get(js *J, struct js_obj *o, jsv key)
{
	struct world *w = world_of(J);
	struct node *form = ((struct js_host *)o)->p, *n, *top, *one = NULL;
	const char *name;
	double at = js_is_num(key) ? js_double(key) : -1;
	struct list l = { .kind = LIST_FIELDS, .root = form };

	if (!js_is_str(key) && at < 0)
		return JS_HOLE;
	name = at < 0 ? js_utf8(J, key, NULL) : "";
	for (top = form; form->id != NULL && top->parent != NULL; top =
	    top->parent)
		;
	for (n = node_next(top, top); n != NULL; n = node_next(n, top)) {
		if (n->type != NODE_ELEMENT || (at < 0 && !called(n, name)) ||
		    !list_wants(&l, n) || field_form(n) != form || at-- > 0)
			continue;
		if (one != NULL)
			return list_make(w, LIST_GROUP, form, name);
		one = n;
		if (*name == '\0')
			break;
	}
	return one != NULL ? dom_wrap(w, one) : JS_HOLE;
}

/* Elements can be found by their id among the global variables. This is what
 * the window's prototype comes from. */
static jsv
names_get(js *J, struct js_obj *o, jsv key)
{
	struct world *w = world_of(J);
	const struct node *k;
	const char *s, *v;

	if (!js_is_str(key) || js_len(key) == 0 || js_len(key) > 100 ||
	    js_has(J, o->shape->proto, key))
		return JS_HOLE;
	s = js_utf8(J, key, NULL);
	if (!w->d->named) {
		k = node_called(w->d, intern(s, strlen(s)));
		return k != NULL ? dom_wrap(w, (struct node *)k) : JS_HOLE;
	}
	for (k = w->d->root; k != NULL; k = node_next(k, NULL)) {
		if (k->type != NODE_ELEMENT)
			continue;
		if (k->id != NULL && strcmp(k->id, s) == 0)
			return dom_wrap(w, (struct node *)k);
		if ((k->tag == TAG_form || k->tag == TAG_img || k->tag ==
		    TAG_embed || k->tag == TAG_object) && (v = node_attr(k,
		    "name")) != NULL && strcmp(v, s) == 0)
			return dom_wrap(w, (struct node *)k);
	}
	return JS_HOLE;
}

static const struct js_host_class names_class = { .name = "WindowProperties",
	.get = names_get };

FN(fn_names)
{
	struct js_host *h = js_obj_make(J, OBJ_HOST, sizeof(*h), js_obj(
	    ARG(0)));

	(void)self;
	h->cls = &names_class;
	h->v = JS_UNDEF;
	h->c.flags |= OBJ_ODD;
	return js_from_obj(h);
}

static void
list_keys(js *J, struct js_obj *o, struct js_arr *to)
{
	struct list *l = ((struct js_host *)o)->p;
	int i;

	list_fill(world_of(J), l);
	for (i = 0; i < l->n; i++)
		js_push(J, to, js_num(i));
}

static void
list_gone(js *J, struct js_obj *o)
{
	struct list *l = ((struct js_host *)o)->p;

	(void)J;
	if (l != NULL) {
		free(l->v);
		free(l);
	}
}

const struct js_host_class list_class = { "NodeList", list_get, NULL, NULL,
	list_keys, NULL, list_gone };

static jsv
list_make(struct world *w, enum list_kind kind, struct node *root,
    const char *names)
{
	js *J = w->J;
	struct js_host *h = js_obj_make(J, OBJ_HOST, sizeof(*h), js_obj(
	    w->protos[kind == LIST_GROUP ? PROTO_GROUP : kind == LIST_NODES || kind == LIST_FIXED || kind ==
	    LIST_NAME ? PROTO_NODES : PROTO_ELEMENTS]));
	struct list *l;

	h->cls = &list_class;
	h->v = JS_UNDEF;
	h->c.flags |= OBJ_ODD;
	l = h->p = xcalloc(1, sizeof(*l));
	l->kind = kind;
	l->root = root;
	while (names != NULL && *names != '\0' && l->nnames < 8) {
		size_t len;

		if (kind == LIST_CLASS)
			while (is_space(*names))
				names++;
		len = kind == LIST_CLASS ? strcspn(names, " \t\n\r\f") :
		    strlen(names);
		if (len > 0)
			l->names[l->nnames++] = intern(names, len);
		names += len;
	}
	return js_from_obj(h);
}

FN(list_by_kind)
{
	W;
	SELF;
	UNUSED;
	return list_make(w, J->callee->magic, e, NULL);
}

FN(by_tag)
{
	W;
	SELF;
	size_t len;
	const char *s = js_utf8(J, js_to_str(J, ARG(0)), &len);
	struct list *l;
	jsv r = list_make(w, LIST_TAG, e, NULL);

	if (strcmp(s, "*") != 0) {
		l = ((struct js_host *)js_obj(r))->p;
		l->names[0] = intern_lower(s, len);
		l->names[1] = intern(s, len);
		l->nnames = 2;
	}
	return r;
}

FN(by_class)
{
	W;
	SELF;

	return list_make(w, LIST_CLASS, e, js_utf8(J, js_to_str(J, ARG(0)),
	    NULL));
}

FN(by_name)
{
	W;
	SELF;

	return list_make(w, LIST_NAME, e, js_utf8(J, js_to_str(J, ARG(0)),
	    NULL));
}

/* ---- Selectors ---- */

static struct query *
query_get(js *J, jsv v)
{
	W;
	size_t n;
	const char *s = js_utf8(J, js_to_str(J, v), &n), *name;
	struct query *q;
	int i;

	name = intern(s, n);
	for (i = 0; i < COUNT(w->queries); i++)
		if (w->queries[i].text == name)
			return w->queries[i].q;
	q = css_query(s, n);
	if (q == NULL) {
		char why[300];

		snprintf(why, sizeof(why), "'%.200s' is not a valid selector.",
		    s);
		dom_fail(w, "SyntaxError", why);
	}
	i = w->query_at++ % COUNT(w->queries);
	if (w->queries[i].q != NULL)
		css_query_free(w->queries[i].q);
	w->queries[i].text = name;
	w->queries[i].q = q;
	return q;
}

FN(node_query)
{
	W;
	SELF;
	struct query *q = query_get(J, ARG(0));
	struct node *k;

	for (k = node_next(e, e); k != NULL; k = node_next(k, e))
		if (k->type == NODE_ELEMENT && css_query_fits(q, w->d, k, e))
			return dom_wrap(w, k);
	return JS_NULL;
}

FN(node_query_all)
{
	W;
	SELF;
	struct query *q = query_get(J, ARG(0));
	jsv v = list_make(w, LIST_FIXED, e, NULL);
	struct list *l = ((struct js_host *)js_ptr(v))->p;
	struct node *k;

	l->fresh = true;
	for (k = node_next(e, e); k != NULL; k = node_next(k, e))
		if (k->type == NODE_ELEMENT && css_query_fits(q, w->d, k, e))
			list_add(l, k);
	return v;
}

FN(node_matches)
{
	W;
	SELF;

	return js_bool(css_query_fits(query_get(J, ARG(0)), w->d, e, e));
}

FN(node_closest)
{
	W;
	SELF;
	struct query *q = query_get(J, ARG(0));
	struct node *k;

	for (k = e; k != NULL && k->type == NODE_ELEMENT; k = k->parent)
		if (css_query_fits(q, w->d, k, e))
			return dom_wrap(w, k);
	return JS_NULL;
}

FN(by_id)
{
	W;
	SELF;
	size_t len;
	const char *s = js_utf8(J, js_to_str(J, ARG(0)), &len), *id;
	struct node *k;

	if (len == 0)
		return JS_NULL;
	id = intern(s, len);
	if (e == w->d->root)
		return dom_wrap(w, node_called(w->d, id));
	for (k = node_next(e, e); k != NULL; k = node_next(k, e))
		if (k->id == id)
			break;
	return dom_wrap(w, k);
}

/* ---- Element ---- */

void
dom_attr(struct world *w, struct node *n, const char *name, const char *value)
{
	const char *was = node_attr(n, name);
	js *J = w->J;

	if (was == NULL && value == NULL)
		return;
	node_set(w->d, n, name, value);
	w->version++;
	if (strcmp(name, "style") == 0)
		n->styled_by_script = false;
	else if (strcmp(name, "nonce") == 0)
		n->nonce = value;
	if (name[0] == 'o' && name[1] == 'n') {
		jsv a[2] = { dom_wrap(w, n), js_text(J, name) };

		world_hook(w, HOOK_handler, 2, a);
	}
	if (n->custom || w->watching) {
		jsv a[7];

		a[1] = dom_wrap(w, n);
		if (n->custom) {
			a[0] = a[1];
			a[1] = js_text(J, name);
			a[2] = was != NULL ? js_text(J, was) : JS_NULL;
			a[3] = value != NULL ? js_text(J, value) : JS_NULL;
			world_hook(w, HOOK_attribute, 4, a);
			a[1] = a[0];
		}
		if (w->watching) {
			a[0] = js_text(J, "attributes");
			a[2] = a[3] = JS_UNDEF;
			a[4] = js_text(J, name);
			a[5] = JS_NULL;
			a[6] = was != NULL ? js_text(J, was) : JS_NULL;
			world_hook(w, HOOK_mutated, 7, a);
		}
	}
	if (n->space == SPACE_SVG)
		svg_touch(w, n);
	/* The same again is no change. */
	if (was != NULL && value != NULL && strcmp(was, value) == 0 &&
	    strcmp(name, "src") != 0 && strcmp(name, "value") != 0)
		return;
	page_attr(w->p, n, name, was);
	if ((n->tag == TAG_video || n->tag == TAG_audio || n->tag ==
	    TAG_source) && n->space == SPACE_HTML && (strcmp(name, "src") ==
	    0 || strcmp(name, "controls") == 0 || strcmp(name, "autoplay") ==
	    0))
		filmed(w, n, name, value);
	if (n->tag == TAG_canvas && (strcmp(name, "width") == 0 ||
	    strcmp(name, "height") == 0)) {
		canvas_attr(w, n);
		page_layout(w->p, n);
		w->p->soon = true;
	}
	if (n->tag == TAG_script && strcmp(name, "src") == 0 && !n->ran &&
	    value != NULL && dom_connected(w, n))
		world_script(w, n, false);
	if (strcmp(name, "slot") == 0 || (n->tag == TAG_slot && strcmp(name,
	    "name") == 0)) {
		slots_clear(w->d);
		if (n->tag == TAG_slot)
			slots_moved(n);
	}
	if ((name == n->name || strcmp(name, "slot") == 0) && n->parent !=
	    NULL && n->parent->type == NODE_ELEMENT && n->parent->shadow !=
	    NULL)
		inside_changed(w, n->parent, n);
	if (strcmp(name, "align") == 0)		/* see old_center() */
		layout_forget(n);
	if (dom_connected(w, n))
		marked(w, n, css_mark_attr(w->p->styles, n, name, was),
		    !only_styles(n, name));
}

FN(el_tag)
{
	SELF;
	UNUSED;
	return tag_name(J, e);
}

FN(el_local)
{
	SELF;
	UNUSED;
	const char *s = e->space == SPACE_OTHER ? strchr(e->name, ':') : NULL;

	s = s != NULL ? s + 1 : e->name;
	return js_atom_text(J, s, strlen(s));
}

FN(el_get)
{
	SELF;
	const char *v = node_attr(e, attr_name(J, e, ARG(0)));

	return v != NULL ? js_text(J, v) : JS_NULL;
}

FN(el_has)
{
	SELF;

	return js_bool(node_attr(e, attr_name(J, e, ARG(0))) != NULL);
}

FN(el_set)
{
	W;
	SELF;
	const char *name = attr_name(J, e, ARG(0));

	if (*name == '\0' || strpbrk(name, " \t\n\f\r/>=") != NULL)
		dom_fail(w, "InvalidCharacterError", "That's not a valid "
		    "attribute name.");
	dom_attr(w, e, name, dom_keep(w, ARG(1), NULL));
	return JS_UNDEF;
}

FN(el_unset)
{
	W;
	SELF;

	dom_attr(w, e, attr_name(J, e, ARG(0)), NULL);
	return JS_UNDEF;
}

FN(el_names)
{
	SELF;
	struct js_arr *r = js_arr_new(J, 0);
	int i;

	UNUSED;
	for (i = 0; i < e->nattrs; i++)
		js_push(J, r, js_text(J, e->attrs[i].name));
	return js_from_obj(r);
}

/* id and class, which are asked for a lot */
FN(el_quick)
{
	SELF;
	const char *v = node_attr(e, J->callee->magic ? "class" : "id");

	UNUSED;
	return js_text(J, v != NULL ? v : "");
}

FN(el_set_quick)
{
	W;
	SELF;

	dom_attr(w, e, J->callee->magic ? intern("class", 5) : intern("id",
	    2), dom_keep(w, ARG(0), NULL));
	return JS_UNDEF;
}

FN(el_html)
{
	SELF;
	struct buf b = { 0 };

	UNUSED;
	html_write(e, &b, J->callee->magic == 0);
	return js_text_buf(J, &b);
}

/* Text that's HTML, as nodes. Scripts in it don't run, unless it's said. */
static struct node *
part_make(struct world *w, struct node *in, jsv v, bool run)
{
	size_t len;
	const char *s = js_utf8(w->J, js_to_str(w->J, v), &len);
	struct node *f, *k;

	if (w->d->arena.total > (size_t)1 << 30 || w->d->nodes > 3000000)
		js_out_of_memory(w->J);
	f = html_part(w->d, in, s, len);
	for (k = f->first; k != NULL && !run; k = node_next(k, f))
		if (k->tag == TAG_script)
			k->ran = true;
	page_nodes(w->p, f);
	return f;
}

FN(el_set_html)
{
	W;
	SELF;
	jsv v = js_is_none(ARG(0)) ? js_text(J, "") : js_to_str(J, ARG(0));
	struct node *to = e->inside != NULL ? e->inside : e, *f;

	if (J->callee->magic) {			/* outerHTML */
		struct node *next;

		if (e->parent == NULL)
			return JS_UNDEF;
		f = part_make(w, e->parent, v, false);
		next = e->next;
		to = e->parent;
		take_out(w, e);
		put_in(w, to, f, next != NULL && next->parent == to ? next :
		    NULL);
		return JS_UNDEF;
	}
	if (js_len(v) == 0 && e->tag != TAG_html) {
		empty(w, to);
		return JS_UNDEF;
	}
	f = part_make(w, e, v, false);
	empty(w, to);
	put_in(w, to, f, NULL);
	return JS_UNDEF;
}

FN(el_space)
{
	static const char *const names[] = { "http://www.w3.org/1999/xhtml",
	    "http://www.w3.org/2000/svg",
	    "http://www.w3.org/1998/Math/MathML" };

	SELF;
	UNUSED;
	if (e->space == SPACE_OTHER)
		return e->space_name != NULL ? js_text(J, e->space_name) :
		    JS_NULL;
	return js_text(J, names[e->space]);
}

/* ---- Document ---- */

static jsv
created(struct world *w, struct node *n)
{
	jsv v = dom_wrap(w, n);

	if (w->customs && n->tag == TAG_OTHER && strchr(n->name, '-') != NULL)
		return world_hook(w, HOOK_create, 1, &v);
	return v;
}

FN(doc_element)
{
	W;
	size_t len;
	const char *s = js_utf8(J, js_to_str(J, ARG(0)), &len);

	UNUSED;
	if (len == 0 || (!is_alpha(*s) && *s != '_' && (uint8_t)*s < 128) ||
	    strpbrk(s, " \t\n\f\r/><=\"'") != NULL) {
		char why[200];

		snprintf(why, sizeof(why), "The tag name provided ('%.100s') "
		    "is not a valid name.", s);
		dom_fail(w, "InvalidCharacterError", why);
	}
	if (J->callee->magic)		/* its class makes the rest of it */
		return dom_wrap(w, node_element(w->d, intern_lower(s, len),
		    SPACE_HTML));
	return created(w, node_element(w->d, intern_lower(s, len),
	    SPACE_HTML));
}

FN(doc_element_ns)
{
	W;
	const char *ns = js_is_none(ARG(0)) ? "" : js_utf8(J, js_to_str(J,
	    ARG(0)), NULL);
	int space = strstr(ns, "svg") != NULL ? SPACE_SVG : strstr(ns,
	    "MathML") != NULL ? SPACE_MATH : strstr(ns, "xhtml") != NULL ?
	    SPACE_HTML : SPACE_OTHER;
	const char *name = name_arg(J, ARG(1)), *colon = strchr(name, ':');
	struct node *el;

	(void)self;
	if (*name == '\0' || strpbrk(name, " \t\n\f\r/><=\"'") != NULL)
		dom_fail(w, "InvalidCharacterError", "That's not a valid "
		    "name.");
	if (colon != NULL && space != SPACE_OTHER)
		name = intern(colon + 1, strlen(colon + 1));
	el = node_element(w->d, name, space);
	if (space == SPACE_OTHER && *ns != '\0')
		el->space_name = intern(ns, strlen(ns));
	return created(w, el);
}

FN(doc_text)
{
	W;
	struct node *t = node_new(w->d, J->callee->magic);

	(void)self;
	t->text = dom_keep(w, ARG(0), &t->text_len);
	return dom_wrap(w, t);
}

FN(doc_fragment)
{
	W;
	UNUSED;
	return dom_wrap(w, node_new(w->d, NODE_FRAGMENT));
}

FN(doc_part)
{
	W;
	SELF;
	struct node *k;

	/* Scripts may have put others in the place of those that it had. */
	UNUSED;
	for (k = e->first; k != NULL; k = k->next)
		if (k->tag == TAG_html)
			break;
	if (k == NULL && J->callee->magic == TAG_html)
		for (k = e->first; k != NULL && k->type != NODE_ELEMENT; k =
		    k->next)
			;
	if (J->callee->magic != TAG_html && k != NULL)
		for (k = k->first; k != NULL; k = k->next)
			if ((int)k->tag == J->callee->magic)
				break;
	return dom_wrap(w, k);
}

FN(doc_set_body)
{
	W;
	SELF;
	struct node *b = want_node(J, ARG(0)), *k, *was;

	if (b->type != NODE_ELEMENT || (b->tag != TAG_body && b->tag !=
	    TAG_frameset))
		dom_fail(w, "HierarchyRequestError", "The new body element "
		    "must be a <body> or a <frameset>.");
	for (k = e->first; k != NULL; k = k->next)
		if (k->tag == TAG_html)
			break;
	if (k == NULL)
		dom_fail(w, "HierarchyRequestError", "No document element "
		    "exists.");
	for (was = k->first; was != NULL; was = was->next)
		if (was->tag == TAG_body)
			break;
	if (was == b)
		return JS_UNDEF;
	if (was != NULL)
		take_out(w, was);
	put_in(w, k, b, NULL);
	return JS_UNDEF;
}

FN(doc_current)
{
	W;
	UNUSED;
	return dom_wrap(w, w->current);
}

/* ---- Styles: element.style ---- */

struct said { struct span name, value; bool important; };

/* The declarations in a style="" */
static struct said *
said_read(const char *text, int *count)
{
	static struct said *out;	/* until the next time */
	static int room;
	const char *p = text, *end = text != NULL ? text + strlen(text) : text;
	int n = 0;

	while (p < end) {
		const char *stop = css_scan(p, end, ";"), *colon = css_scan(p,
		    stop, ":");
		struct said *s;

		if (n == room) {
			room = room > 0 ? room * 2 : 32;
			out = xrealloc(out, sizeof(*out) * (size_t)room);
		}
		s = &out[n];
		if (colon < stop) {
			const char *v = colon + 1, *z = stop, *b;

			while (p < colon && is_space(*p))
				p++;
			s->name.s = p;
			while (colon > p && is_space(colon[-1]))
				colon--;
			s->name.n = (size_t)(colon - p);
			while (v < z && is_space(*v))
				v++;
			while (z > v && is_space(z[-1]))
				z--;
			s->important = false;
			for (b = z; b > v && b[-1] != '!'; b--)
				;
			if (b > v && (size_t)(z - b) >= 9 && starts(b +
			    strspn(b, " "), "important")) {
				s->important = true;
				z = b - 1;
				while (z > v && is_space(z[-1]))
					z--;
			}
			s->value = (struct span){ v, (size_t)(z - v) };
			if (s->name.n > 0 && s->value.n > 0)
				n++;
		}
		p = stop + 1;
	}
	*count = n;
	return out;
}

/* backgroundColor and background-color as the latter, or NULL if there's no
 * such property */
static const char *
css_name_read(const char *s)
{
	static const char others[] = " animation animation-delay "
	    "animation-direction animation-duration animation-fill-mode "
	    "animation-iteration-count animation-name animation-play-state "
	    "animation-timing-function appearance backdrop-filter "
	    "backface-visibility "
	    "background-blend-mode "
	    "border-image break-inside caret-color clip clip-path column-count "
	    "column-width content-visibility cursor direction filter "
	    "font-variant font-feature-settings font-stretch "
	    "font-variation-settings hyphens image-rendering "
	    "justify-items line-clamp mask mask-image "
	    "object-position orphans overflow-anchor overscroll-behavior "
	    "page-break-after page-break-before page-break-inside perspective "
	    "perspective-origin quotes resize rotate "
	    "scroll-behavior scroll-margin scroll-padding scroll-snap-align "
	    "scroll-snap-type scrollbar-width scrollbar-color shape-outside "
	    "stroke-width stroke-dasharray stroke-dashoffset stroke-linecap "
	    "tab-size text-align-last text-size-adjust "
	    "text-rendering text-underline-offset touch-action "
	    "transform-origin transform-style transition transition-delay "
	    "transition-duration transition-property "
	    "transition-timing-function unicode-bidi user-select widows "
	    "word-spacing writing-mode zoom ";
	char name[80], look[84];
	const char *bare;
	size_t n = 0;

	if (s[0] == '-' && s[1] == '-')
		return intern(s, strlen(s));
	if (strcmp(s, "cssFloat") == 0)
		return "float";
	if (starts(s, "webkit") || strncmp(s, "ms", 2) == 0 ||
	    strncmp(s, "Moz", 3) == 0) {
		if (s[0] != 'M' && (s[0] == 'm' ? s[2] < 'A' || s[2] > 'Z' :
		    s[6] < 'A' || s[6] > 'Z'))
			return NULL;
		if (s[0] != 'M')
			name[n++] = '-';
	}
	for (; *s != '\0'; s++) {
		if (n >= sizeof(name) - 3 || !(is_alpha(*s) || *s == '-'))
			return NULL;
		if (*s >= 'A' && *s <= 'Z') {
			name[n++] = '-';
			name[n++] = (char)(*s + 32);
		} else
			name[n++] = *s;
	}
	name[n] = '\0';
	bare = starts(name, "-webkit-") ? name + 8 : name;
	if (n == 0 || *bare == '\0')
		return NULL;
	snprintf(look, sizeof(look), " %s ", bare);
	if (!css_known(name) && !css_known(bare) && strstr(others, look) ==
	    NULL)
		return NULL;
	return intern(name, n);
}

/* The same few are asked for all the time. */
static const char *
css_name(js *J, jsv key)
{
	static struct { char key[36]; const char *name; } had[256];
	const char *s;
	uint32_t h = 0;
	size_t i;

	if (!js_is_str(key))
		return NULL;
	s = js_utf8(J, key, NULL);
	for (i = 0; s[i] != '\0'; i++)
		h = h * 31 + (uint8_t)s[i];
	h = (h ^ h >> 8) % COUNT(had);
	if (i == 0 || i >= sizeof(had[0].key))
		return css_name_read(s);
	if (strcmp(had[h].key, s) != 0) {
		const char *name = css_name_read(s);

		memcpy(had[h].key, s, i + 1);
		had[h].name = name;
	}
	return had[h].name;
}

/* margin-top is also in margin. The value for one side, or an empty one */
static struct span
from_short(const char *name, const struct said *s)
{
	static const struct { const char *all; const char *parts[4]; } of[] = {
		{ "margin", { "margin-top", "margin-right", "margin-bottom",
		    "margin-left" } },
		{ "padding", { "padding-top", "padding-right",
		    "padding-bottom", "padding-left" } },
		{ "inset", { "top", "right", "bottom", "left" } },
		{ "overflow", { "overflow-x", "overflow-y", NULL, NULL } },
		{ "gap", { "row-gap", "column-gap", NULL, NULL } },
		{ "background", { "background-color", NULL, NULL, NULL } },
	};
	struct span none = { "", 0 }, part[4], all = s->value;
	int i, k, n = 0;

	for (i = 0; i < COUNT(of); i++) {
		if (!span_is(s->name, of[i].all))
			continue;
		for (k = 0; k < 4 && of[i].parts[k] != NULL; k++)
			if (strcmp(of[i].parts[k], name) == 0)
				break;
		if (k == 4 || of[i].parts[k] == NULL)
			continue;
		while (n < 4 && span_next(&all, &part[n], ' '))
			n++;
		if (n == 0 || (i == 5 && n != 1))
			return none;
		return k < n ? part[k] : k == 3 && n > 1 ? part[1] : k == 2 ?
		    part[0] : part[0];
	}
	return none;
}

/* style="..." may be forbidden. Then only what scripts say here counts. */
static const char *
said_by(const struct doc *d, const struct node *e)
{
	return d->no_style_attrs && !e->styled_by_script ? NULL :
	    node_attr(e, "style");
}

static void
styled(struct world *w, struct node *e, const char *text)
{
	dom_attr(w, e, intern("style", 5), text);
	e->styled_by_script = true;
}

static jsv
said_get(js *J, const struct node *e, const char *name, bool priority)
{
	const char *text = said_by(world_of(J)->d, e);
	struct said *s;
	struct span v;
	int n, i;

	s = said_read(text, &n);
	for (i = n - 1; i >= 0; i--) {
		v = span_is(s[i].name, name) ? s[i].value : from_short(name,
		    &s[i]);
		if (v.n > 0 && priority)
			return js_text(J, s[i].important ? "important" : "");
		if (v.n > 0) {
			struct buf b = { 0 };

			css_tidy(name, v, &b);
			return js_text_buf(J, &b);
		}
	}
	return js_text(J, "");
}

/* An empty value takes it away. */
static void
said_set(struct world *w, struct node *e, const char *name, const char *value,
    bool important)
{
	const char *text = said_by(w->d, e), *after;
	struct said *s;
	struct buf b = { 0 }, tidy = { 0 };
	bool done = *value == '\0', changed = false;
	int n, i;

	while (is_space(*value))
		value++;
	done = *value == '\0';
	if (!done && name[0] != '-' && strstr(value, "var(") == NULL &&
	    css_known(name) && !css_knows(name, (struct span){ value,
	    strlen(value) }))
		return;
	if (css_scan(value, value + strlen(value), ";") < value +
	    strlen(value))
		return;
	css_tidy(name, (struct span){ value, strlen(value) }, &tidy);
	value = tidy.p;
	s = said_read(text, &n);
	buf_add(&b, "", 0);
	for (i = 0; i < n; i++) {
		const char *v = s[i].value.s;
		size_t len = s[i].value.n;
		bool imp = s[i].important;

		if (span_is(s[i].name, name)) {
			changed = true;
			if (done)
				continue;
			v = value;
			len = strlen(value);
			imp = important;
			done = true;
		} else if (*value == '\0' && s[i].name.n > strlen(name) &&
		    strncmp(s[i].name.s, name, strlen(name)) == 0 &&
		    s[i].name.s[strlen(name)] == '-' && strcmp(name, "font") !=
		    0) {
			changed = true;		/* margin: all four */
			continue;
		}
		buf_printf(&b, "%s%.*s: %.*s%s;", b.n > 0 ? " " : "",
		    (int)s[i].name.n, s[i].name.s, (int)len, v, imp ?
		    " !important" : "");
	}
	if (!done) {
		changed = true;
		buf_printf(&b, "%s%s: %s%s;", b.n > 0 ? " " : "", name, value,
		    important ? " !important" : "");
	}
	/* The same again needs no room. */
	changed = changed && (text == NULL || strcmp(text, b.p) != 0);
	after = changed ? arena_text(&w->d->arena, b.p, b.n) : NULL;
	buf_free(&b);
	buf_free(&tidy);
	if (changed)
		styled(w, e, after);
}

static struct node *
style_node(js *J, jsv v)
{
	struct js_host *h = js_is(v, OBJ_HOST) ? js_ptr(v) : NULL;

	if (h == NULL || (h->cls != &style_class && h->cls != &looks_class))
		js_type_error(J, "Illegal invocation");
	return h->p;
}

static jsv
style_get(js *J, struct js_obj *o, jsv key)
{
	struct node *e = ((struct js_host *)o)->p;
	const char *name;

	if (js_is_num(key)) {
		int n;
		struct said *s = said_read(node_attr(e, "style"), &n);

		return js_double(key) >= 0 && js_double(key) < n ? js_text_n(J, s[(int)js_double(key)].
		    name.s, s[(int)js_double(key)].name.n) : JS_HOLE;
	}
	name = css_name(J, key);
	return name != NULL && !starts(name, "--") ?
	    said_get(J, e, name, false) : JS_HOLE;
}

static bool
style_set(js *J, struct js_obj *o, jsv key, jsv v)
{
	const char *name = css_name(J, key), *text;

	if (name == NULL || starts(name, "--"))
		return false;
	text = v == JS_NULL ? "" : js_utf8(J, js_to_str(J, v), NULL);
	if (strstr(text, "!important") == NULL)
		said_set(world_of(J), ((struct js_host *)o)->p, name, text,
		    false);
	return true;
}

const struct js_host_class style_class = { "CSSStyleDeclaration", style_get,
	style_set, NULL, NULL, NULL, NULL };

/* What moves is where it should be at this moment. But as long as a script
 * runs, time stands still for it. And a page that takes long to be made isn't
 * made again for each one that asks. */
static void
in_time(struct page *p)
{
	int64_t t, now = now_ms();

	if (p->moves == NULL || p->need_style || p->in_time || now < p->moved +
	    p->cost * 2)
		return;
	p->in_time = p->in_script;
	if ((t = motions_when(p->moves, now)) > 0 && t <= now)
		page_moves(p, now);
}

static jsv
looks_value(js *J, struct js_host *h, const char *name)
{
	W;
	struct node *e = h->p;
	const struct style *st;
	struct buf b = { 0 };
	float zoom;

	if (!dom_connected(w, e))
		return js_text(J, "");
	in_time(w->p);
	page_flush(w->p, false);
	st = h->v == JS_UNDEF ? page_style(w->p, e) : js_same_text(J, h->v,
	    js_text(J, "before")) ? e->before : js_same_text(J, h->v,
	    js_text(J, "backdrop")) ? e->backdrop : e->after;
	zoom = w->p->zoom;
	if (st == NULL)
		return js_text(J, "");
	/* Sizes are what they came to in the end. */
	if ((strcmp(name, "width") == 0 || strcmp(name, "height") == 0 ||
	    strcmp(name, "top") == 0 || strcmp(name, "left") == 0 ||
	    starts(name, "margin-") || starts(name, "padding-")) && h->v ==
	    JS_UNDEF) {
		static const char *const sides[] = { "top", "right", "bottom",
		    "left" };
		float v = 0;
		bool got = false;
		int i;

		page_flush(w->p, true);
		st = e->style;
		if (e->box != NULL && st->display != W_inline) {
			const struct box *x = e->box;

			if (name[0] == 'w' || name[0] == 'h') {
				bool wide = name[0] == 'w';

				v = wide ? x->w : x->h;
				if (st->box_sizing != W_border_box)
					v -= wide ? x->border[1] + x->border[3]
					    + x->padding[1] + x->padding[3] :
					    x->border[0] + x->border[2] +
					    x->padding[0] + x->padding[2];
				got = true;
			} else
				for (i = 0; i < 4 && strchr(name, '-') != NULL;
				    i++)
					if (strcmp(strchr(name, '-') + 1,
					    sides[i]) == 0) {
						v = name[0] == 'm' ?
						    x->margin[i] :
						    x->padding[i];
						got = true;
					}
		}
		if (got) {
			char s[40];

			return js_join(J, js_text(J, js_num_text(roundf(v /
			    zoom * 1000) / 1000.0, s)), js_text(J, "px"));
		}
	}
	if ((strcmp(name, "left") == 0 || strcmp(name, "top") == 0 ||
	    strcmp(name, "right") == 0 || strcmp(name, "bottom") == 0) &&
	    h->v == JS_UNDEF && st->position != W_static_ && st->position !=
	    W_sticky && e->box != NULL && e->box->from != NULL) {
		const struct box *x = e->box, *in = x->from;
		bool wide = *name == 'l' || *name == 'r', second = *name == 'r'
		    || *name == 'b', rel = st->position == W_relative;
		int side = wide ? second ? 1 : 3 : second ? 2 : 0;
		float all = wide ? in->w - in->border[1] - in->border[3] :
		    in->h - in->border[0] - in->border[2], v;
		struct len l = st->inset[side], o = st->inset[(side + 2) % 4];

		if (rel)
			all -= wide ? in->padding[1] + in->padding[3] :
			    in->padding[0] + in->padding[2];
		if (l.word == W_length)
			v = len_px(l, all);
		else if (rel)
			v = o.word == W_length ? -len_px(o, all) : 0;
		else {
			v = (wide ? x->x - in->border[3] - x->margin[3] : x->y -
			    in->border[0] - x->margin[0]);
			if (second)
				v = all - v - (wide ? x->w + x->margin[1] +
				    x->margin[3] : x->h + x->margin[0] +
				    x->margin[2]);
		}
		number_say(&b, roundf(v / zoom * 1000) / 1000);
		buf_str(&b, "px");
		return js_text_buf(J, &b);
	}
	if (starts(name, "grid-template-") && (strcmp(name + 14, "rows") == 0 ||
	    strcmp(name + 14, "columns") == 0) && h->v == JS_UNDEF) {
		bool rows = name[14] == 'r';
		int i;

		page_flush(w->p, true);
		for (i = 0; e->box != NULL && e->box->kind == BOX_GRID && i <
		    e->box->ntracks[rows]; i++) {
			buf_str(&b, i > 0 ? " " : "");
			number_say(&b, roundf(e->box->tracks[rows][i] / zoom *
			    1000) / 1000);
			buf_str(&b, "px");
		}
		if (b.n > 0)
			return js_text_buf(J, &b);
		if ((st = page_style(w->p, e)) == NULL)
			return js_text(J, "");
	}
	if (strcmp(name, "transform") == 0 && st->transform != NULL) {
		struct style only;
		float bw = 0, bh = 0;
		double m[16];

		page_flush(w->p, true);
		if (h->v == JS_UNDEF)
			st = page_style(w->p, e);
		if (st == NULL || st->transform == NULL)
			return js_text(J, "none");
		only = *st;
		if (e->box != NULL) {
			bw = e->box->w;
			bh = e->box->h;
		}
		only.rotate = only.scale = NULL;
		only.origin.x = only.origin.y = only.origin.z = (struct len){
		    .word = W_length };
		css_matrix(&only, bw, bh, m);
		css_matrix_say(m, zoom, &b);
		return js_text_buf(J, &b);
	}
	if (e->box != NULL && (strcmp(name, "transform-origin") == 0 || strcmp(
	    name, "perspective-origin") == 0)) {
		const struct pivot *o;
		struct style only;

		page_flush(w->p, true);
		if (h->v == JS_UNDEF)
			st = page_style(w->p, e);
		if (st == NULL || e->box == NULL)
			return js_text(J, "");
		only = *st;
		o = *name == 't' ? &st->origin : &st->eye_at;
		only.origin.x = (struct len){ .px = len_px(o->x, e->box->w),
		    .word = W_length };
		only.origin.y = (struct len){ .px = len_px(o->y, e->box->h),
		    .word = W_length };
		only.origin.z = o->z;
		css_value(&only, "transform-origin", zoom, &b);
		return js_text_buf(J, &b);
	}
	css_value(st, name, zoom, &b);
	return js_text_buf(J, &b);
}

static jsv
looks_get(js *J, struct js_obj *o, jsv key)
{
	const char *name = js_is_num(key) ? NULL : css_name(J, key);

	return name != NULL && !starts(name, "--") ? looks_value(J, (struct
	    js_host *)o, name) : JS_HOLE;
}

static bool
looks_set(js *J, struct js_obj *o, jsv key, jsv v)
{
	(void)o, (void)v;
	return css_name(J, key) != NULL;
}

const struct js_host_class looks_class = { "CSSStyleDeclaration", looks_get,
	looks_set, NULL, NULL, NULL, NULL };

/* turned("rotate(5deg) ..."): the 16 numbers of that, or undefined */
FN(fn_turned)
{
	const char *s = js_utf8(J, ARG(0), NULL);
	struct buf b = { 0 };
	double m[16];
	jsv r = JS_UNDEF;
	int i;

	(void)self;
	if (s != NULL && css_turned(s, m)) {
		for (i = 0; i < 16; i++)
			buf_printf(&b, "%s%.17g", i > 0 ? "," : "", m[i]);
		r = js_text_buf(J, &b);
	}
	return r;
}

/* style(element), style(element, true, pseudo): the same as it's shown */
FN(fn_style)
{
	W;
	struct node *e = want_node(J, ARG(0));
	struct js_host *h = js_obj_make(J, OBJ_HOST, sizeof(*h), js_obj(
	    w->protos[PROTO_STYLE]));

	(void)self;
	h->cls = js_truth(J, ARG(1)) ? &looks_class : &style_class;
	h->v = js_is_str(ARG(2)) ? ARG(2) : JS_UNDEF;
	h->c.flags |= OBJ_ODD;
	h->p = e;
	return js_from_obj(h);
}

FN(style_value)
{
	struct node *e = style_node(J, self);
	struct js_host *h = js_ptr(self);
	const char *name = js_utf8(J, js_to_str(J, ARG(0)), NULL);

	name = name[0] == '-' && name[1] == '-' ? intern(name, strlen(name)) :
	    intern_lower(name, strlen(name));
	if (h->cls == &looks_class)
		return J->callee->magic ? js_text(J, "") : looks_value(J, h,
		    name);
	return said_get(J, e, name, J->callee->magic != 0);
}

FN(style_say)
{
	W;
	struct node *e = style_node(J, self);
	const char *name = js_utf8(J, js_to_str(J, ARG(0)), NULL), *v, *how;

	if (((struct js_host *)js_ptr(self))->cls == &looks_class)
		dom_fail(w, "NoModificationAllowedError", "These styles are "
		    "computed, and therefore read-only.");
	if (strchr(name, ':') != NULL || strchr(name, ';') != NULL)
		return JS_UNDEF;
	name = name[0] == '-' && name[1] == '-' ? intern(name, strlen(name)) :
	    intern_lower(name, strlen(name));
	v = js_is_none(ARG(1)) ? "" : js_utf8(J, js_to_str(J, ARG(1)), NULL);
	how = js_is_none(ARG(2)) ? "" : js_utf8(J, js_to_str(J, ARG(2)), NULL);
	said_set(w, e, name, v, same(how, "important"));
	return JS_UNDEF;
}

FN(style_unsay)
{
	W;
	struct node *e = style_node(J, self);
	const char *name = js_utf8(J, js_to_str(J, ARG(0)), NULL);
	jsv was;

	name = intern(name, strlen(name));
	was = said_get(J, e, name, false);
	said_set(w, e, name, "", false);
	return was;
}

FN(style_text)
{
	struct node *e = style_node(J, self);
	const char *v = said_by(world_of(J)->d, e);

	UNUSED;
	return js_text(J, v != NULL && ((struct js_host *)js_ptr(self))->cls ==
	    &style_class ? v : "");
}

FN(style_set_text)
{
	W;
	struct node *e = style_node(J, self);

	if (((struct js_host *)js_ptr(self))->cls == &style_class)
		styled(w, e, dom_keep(w, ARG(0), NULL));
	return JS_UNDEF;
}

FN(style_length)
{
	struct node *e = style_node(J, self);
	int many;

	UNUSED;
	said_read(said_by(world_of(J)->d, e), &many);
	return js_num(many);
}

/* ---- Where things are ---- */

/* [x, y, width, height] in the window, or null if it isn't shown */
/* animate(element, frames, "time wait count way fill") */
FN(fn_animate)
{
	W;
	struct node *e = want_node(J, ARG(0));
	const char *frames = js_utf8(J, js_to_str(J, ARG(1)), NULL), *way =
	    js_utf8(J, js_to_str(J, ARG(2)), NULL);

	(void)self;
	if (w->p->moves == NULL)
		w->p->moves = motions_new(page_share);
	motions_time(w->p->moves, now_ms());
	w->p->need_style = w->p->soon = true;
	css_mark(e, REACH_ITSELF);
	return js_num(motion_add(w->p->moves, e, frames, way));
}

/* moving(id, what, value) */
FN(fn_moving)
{
	W;
	const char *what = js_utf8(J, js_to_str(J, ARG(1)), NULL);
	float r;

	(void)self;
	if (w->p->moves == NULL)
		return js_num(-1);
	motions_time(w->p->moves, now_ms());
	r = motion_do(w->p->moves, (int)js_to_num(J, ARG(0)), *what, (float)
	    js_to_num(J, ARG(2)));
	if (*what != 'g')
		w->p->need_style = w->p->soon = true;
	return js_num((double)r);
}

/* Where it is and how large, on the screen; and then without the turning */
FN(fn_box)
{
	W;
	struct node *e = want_node(J, ARG(0));
	struct js_arr *r;
	float v[8], zoom = w->p->zoom;
	bool fixed;
	int i;

	(void)self;
	if (!dom_connected(w, e))
		return JS_NULL;
	in_time(w->p);
	page_flush(w->p, true);
	page_sticks(w->p, e);
	if (w->p->layout == NULL || !layout_rect(e, v, &fixed))
		return JS_NULL;
	layout_seen(e, &v[4], &v[5], &fixed);
	v[6] = e->box->w;
	v[7] = e->box->h;
	for (i = 0; i < 6 && !fixed; i += 4) {
		v[i] -= w->p->x;
		v[i + 1] -= w->p->y;
	}
	r = js_arr_new(J, 8);
	for (i = 0; i < 8; i++)
		js_push(J, r, js_num((double)(v[i] / zoom)));
	return js_from_obj(r);
}

enum { SIZE_BORDER_LEFT, SIZE_BORDER_TOP, SIZE_CLIENT_W, SIZE_CLIENT_H,
	SIZE_SCROLL_W, SIZE_SCROLL_H, SIZE_SCROLL_X, SIZE_SCROLL_Y };

/* One of the numbers above */
FN(fn_size)
{
	W;
	struct node *e = want_node(J, ARG(0));
	int what = (int)js_to_num(J, ARG(1));
	struct page *p = w->p;
	const struct box *b;
	double v = 0;
	bool all = e->tag == TAG_html || (p->doc->quirks && e->tag ==
	    TAG_body);

	(void)self;
	if (!dom_connected(w, e))
		return js_num(0);
	page_flush(p, true);
	b = e->box;
	if (p->layout == NULL || (b == NULL && !all))
		return js_num(0);
	switch (what) {
	case SIZE_BORDER_LEFT:
		v = b != NULL ? (double)b->border[LEFT] : 0;
		break;
	case SIZE_BORDER_TOP:
		v = b != NULL ? (double)b->border[TOP] : 0;
		break;
	case SIZE_CLIENT_W:
		v = all ? (double)p->w : b->kind == BOX_INLINE ? 0 :
		    (double)(b->w - b->border[LEFT] - b->border[RIGHT]);
		break;
	case SIZE_CLIENT_H:
		v = all ? (double)p->h : b->kind == BOX_INLINE ? 0 :
		    (double)(b->h - b->border[TOP] - b->border[BOTTOM]);
		break;
	case SIZE_SCROLL_W:
		page_items(p);
		v = all ? fmax((double)p->layout->w, (double)p->w) :
		    fmax((double)b->full_w, (double)b->w) -
		    (double)(b->border[LEFT] + b->border[RIGHT]);
		break;
	case SIZE_SCROLL_H:
		page_items(p);
		v = all ? fmax((double)p->layout->h, (double)p->h) :
		    fmax((double)b->full_h, (double)b->h) -
		    (double)(b->border[TOP] + b->border[BOTTOM]);
		break;
	case SIZE_SCROLL_X:
		v = (double)(all ? p->x : e->scroll_x);
		break;
	case SIZE_SCROLL_Y:
		v = (double)(all ? p->y : e->scroll_y);
		break;
	}
	v /= (double)p->zoom;
	return js_num(what < SIZE_SCROLL_X && what > SIZE_BORDER_TOP ?
	    round(v) : v);
}

/* scroll(element or null for the page, x, y, "smooth" or "instant") */
FN(fn_scroll)
{
	W;
	struct node *e = dom_node(J, ARG(0));
	struct page *p = w->p;
	double x = js_to_num(J, ARG(1)), y = js_to_num(J, ARG(2));
	float fx, fy;
	size_t len;
	const char *how = js_utf8(J, js_to_str(J, ARG(3)), &len);
	char c = *how == 's' ? 's' : *how == 'i' ? 'i' : 0;

	(void)self;
	if (x != x)
		x = 0;
	if (y != y)
		y = 0;
	fx = (float)(fmin(fmax(x, 0), 1e7) * (double)p->zoom);
	fy = (float)(fmin(fmax(y, 0), 1e7) * (double)p->zoom);
	page_flush(p, true);
	if (e == NULL || e->tag == TAG_html || (e->tag == TAG_body &&
	    p->doc->quirks))
		page_go(p, NULL, fx, fy, c);
	else
		page_go(p, e, fx, fy, c);
	return JS_UNDEF;
}

/* The page's part of the window, how far it's scrolled, and how large it is */
FN(fn_window)
{
	W;
	struct page *p = w->p;
	struct js_arr *r = js_arr_new(J, 8);
	double z = (double)p->zoom;

	(void)self;
	if (js_truth(J, ARG(0)))
		page_flush(p, true);
	js_push(J, r, js_num(round((double)p->wide / z)));
	js_push(J, r, js_num(round((double)p->h / z)));
	js_push(J, r, js_num(round((double)p->x / z)));
	js_push(J, r, js_num(round((double)p->y / z)));
	js_push(J, r, js_num(z));
	return js_from_obj(r);
}

FN(fn_at)
{
	W;
	struct sight s;
	struct item *t;
	struct node *e;

	(void)self;
	page_flush(w->p, true);
	if (!(js_to_num(J, ARG(0)) >= 0 && js_to_num(J, ARG(1)) >= 0 &&
	    js_to_num(J, ARG(0)) * w->p->zoom < w->p->w && js_to_num(J, ARG(1))
	    * w->p->zoom < w->p->h))
		return JS_NULL;
	s = page_sight(w->p);
	t = paint_at(&s, (float)js_to_num(J, ARG(0)) * w->p->zoom,
	    (float)js_to_num(J, ARG(1)) * w->p->zoom);
	e = t != NULL ? t->box->node : w->d->html;
	while (e != NULL && e->type != NODE_ELEMENT)
		e = flat_up(e);
	if (e != NULL && e->tag == TAG_html) {
		/* There may be nothing to see of the body. */
		struct node *k = e->first;
		float r[4], x = (float)js_to_num(J, ARG(0)) * w->p->zoom +
		    w->p->x, y = (float)js_to_num(J, ARG(1)) * w->p->zoom +
		    w->p->y;
		bool fixed;

		while (k != NULL && k->tag != TAG_body)
			k = k->next;
		if (k != NULL && layout_rect(k, r, &fixed) && x >= r[0] && y >=
		    r[1] && x < r[0] + r[2] && y < r[1] + r[3])
			e = k;
	}
	return dom_wrap(w, e != NULL && dom_connected(w, e) ? e : NULL);
}

/* ---- Fields ---- */

enum { FIELD_IS_VALUE, FIELD_IS_CHECKED, FIELD_IS_PICKED, FIELD_IS_FROM,
	FIELD_IS_TO, FIELD_IS_LABEL };

/* A place in the text, from bytes to what scripts count */
double
text_units(const char *s, size_t n)
{
	const char *p = s, *end = s + n;
	double k = 0;

	while (p < end)
		k += utf8_get(&p, end) > 0xffff ? 2 : 1;
	return k;
}

size_t
text_bytes(const char *s, size_t n, double units)
{
	const char *p = s, *end = s + n;

	while (p < end && units > 0)
		units -= utf8_get(&p, end) > 0xffff ? 2 : 1;
	return (size_t)(p - s);
}

FN(fn_field)
{
	struct node *e = want_node(J, ARG(0)), *o;
	struct field *f;
	double i;

	(void)self;
	switch ((int)js_to_num(J, ARG(1))) {
	case FIELD_IS_VALUE:
		if (field_kind(e) == FIELD_NONE)
			return js_text(J, "");
		f = field_get(e);
		if (field_kind(e) == FIELD_SELECT)
			return dom_wrap(world_of(J), f->option);
		if (field_kind(e) == FIELD_CHECK || field_kind(e) ==
		    FIELD_RADIO)
			return js_text(J, node_attr(e, "value") != NULL ?
			    node_attr(e, "value") : "on");
		return js_text_n(J, f->edit.text.p != NULL ? f->edit.text.p :
		    "", f->edit.text.n);
	case FIELD_IS_CHECKED:
		if (e->tag == TAG_option)
			return js_bool((o = node_up(e, TAG_select)) != NULL ?
			    option_picked(o, e) : e->listed ? e->picked :
			    node_attr(e, "selected") != NULL);
		return js_bool(field_kind(e) != FIELD_NONE &&
		    field_get(e)->checked);
	case FIELD_IS_PICKED:
		f = field_get(e);
		for (i = 0, o = option_next(e, NULL); o != NULL; o =
		    option_next(e, o), i++)
			if (o == f->option)
				return js_num(i);
		return js_num(-1);
	case FIELD_IS_FROM:
	case FIELD_IS_TO:
		f = field_get(e);
		return js_num(text_units(f->edit.text.p != NULL ?
		    f->edit.text.p : "", (js_to_num(J, ARG(1)) ==
		    FIELD_IS_FROM) == (f->edit.at < f->edit.from) ?
		    f->edit.at : f->edit.from));
	case FIELD_IS_LABEL: {
		char *t = option_text(e);
		struct buf b = { 0 };

		buf_str(&b, t);
		free(t);
		return js_text_buf(J, &b);
	}
	}
	return JS_UNDEF;
}

FN(fn_set_field)
{
	W;
	struct node *e = want_node(J, ARG(0)), *o;
	struct field *f;
	double i;
	const char *s;
	size_t len;
	int what = (int)js_to_num(J, ARG(1));

	(void)self;
	if (what == FIELD_IS_VALUE)
		s = js_utf8(J, js_to_str(J, ARG(2)), &len);
	else
		s = NULL;
	i = what != FIELD_IS_VALUE && what != FIELD_IS_CHECKED ? js_to_num(J,
	    ARG(2)) : 0;
	if (e->tag == TAG_option) {
		if ((o = node_up(e, TAG_select)) != NULL)
			option_pick(o, e, js_truth(J, ARG(2)));
		else {
			e->listed = true;
			e->picked = js_truth(J, ARG(2));
		}
		dom_changed(w);
		return JS_UNDEF;
	}
	f = field_get(e);
	switch (what) {
	case FIELD_IS_VALUE:
		if (f->edit.text.p == NULL || strcmp(f->edit.text.p, s) != 0)
			edit_set(&f->edit, s);
		f->changed = true;
		break;
	case FIELD_IS_CHECKED:
		if (js_truth(J, ARG(2)) && field_kind(e) == FIELD_RADIO)
			field_radio(e, w->d);
		f->checked = js_truth(J, ARG(2));
		dom_changed(w);
		break;
	case FIELD_IS_PICKED:
		for (o = option_next(e, NULL); o != NULL && i > 0; o =
		    option_next(e, o))
			i--;
		if (node_attr(e, "multiple") != NULL)
			option_pick(e, NULL, false);
		else
			f->option = NULL;
		if (i >= 0 && o != NULL)
			option_pick(e, o, true);
		dom_changed(w);
		break;
	case FIELD_IS_FROM:
		f->edit.from = text_bytes(f->edit.text.p != NULL ?
		    f->edit.text.p : "", f->edit.text.n, i);
		if (n > 3)
			f->edit.at = text_bytes(f->edit.text.p != NULL ?
			    f->edit.text.p : "", f->edit.text.n, js_to_num(J,
			    ARG(3)));
		break;
	}
	w->p->need_draw = true;
	return JS_UNDEF;
}

FN(fn_form)
{
	W;

	(void)self;
	return dom_wrap(w, field_form(want_node(J, ARG(0))));
}

/* What a form would send, as [name, value, name, value...] */
FN(fn_form_data)
{
	struct node *f = want_node(J, ARG(0)), *k, *top;
	struct js_arr *r = js_arr_new(J, 0);

	(void)self;
	for (top = f; top->parent != NULL; top = top->parent)
		;
	for (k = top; k != NULL; k = node_next(k, top)) {
		enum field_kind kind = field_kind(k);
		const char *name, *v;
		jsv x;

		if (kind == FIELD_NONE || field_off(k) || field_form(k) != f ||
		    (name = node_attr(k, "name")) == NULL || *name == '\0')
			continue;
		if ((kind == FIELD_CHECK || kind == FIELD_RADIO) &&
		    !field_get(k)->checked)
			continue;
		if ((kind == FIELD_SUBMIT && k != dom_node(J, ARG(1))) ||
		    kind == FIELD_BUTTON || kind == FIELD_RESET || kind ==
		    FIELD_IMAGE || kind == FIELD_FILE)
			continue;
		if (kind == FIELD_SELECT) {
			struct node *o;

			for (o = option_next(k, NULL); o != NULL; o =
			    option_next(k, o)) {
				struct buf b = { 0 };
				char *t;

				if (!option_picked(k, o) || node_attr(o,
				    "disabled") != NULL)
					continue;
				v = node_attr(o, "value");
				t = v != NULL ? xstrdup(v) : option_text(o);
				buf_str(&b, t);
				free(t);
				js_push(J, r, js_text(J, name));
				js_push(J, r, js_text_buf(J, &b));
			}
			continue;
		} else if (kind == FIELD_CHECK || kind == FIELD_RADIO)
			x = js_text(J, (v = node_attr(k, "value")) != NULL ?
			    v : "on");
		else if (kind == FIELD_SUBMIT)
			x = js_text(J, (v = node_attr(k, "value")) != NULL ?
			    v : "");
		else {
			struct field *d = field_get(k);

			x = js_text_n(J, d->edit.text.p != NULL ?
			    d->edit.text.p : "", d->edit.text.n);
		}
		js_push(J, r, js_text(J, name));
		js_push(J, r, x);
	}
	return js_from_obj(r);
}

/* ---- Others ---- */

FN(fn_part)
{
	W;

	(void)self;
	return dom_wrap(w, part_make(w, dom_node(J, ARG(0)), ARG(1), js_truth(J,
	    ARG(2))));
}

FN(fn_page)
{
	W;
	size_t len;
	const char *s = js_utf8(J, js_to_str(J, ARG(0)), &len);
	struct node *r, *k;

	(void)self;
	if (w->d->arena.total > (size_t)1 << 30)
		js_out_of_memory(J);
	r = html_other(w->d, s, len);
	for (k = r; k != NULL; k = node_next(k, r))
		if (k->tag == TAG_script)
			k->ran = true;
	page_nodes(w->p, r);
	return dom_wrap(w, r);
}

/* spent(script): it doesn't run, wherever it's put */
FN(fn_spent)
{
	(void)self;
	want_node(J, ARG(0))->ran = true;
	return JS_UNDEF;
}

FN(fn_inside)
{
	W;
	struct node *e = want_node(J, ARG(0));

	(void)self;
	if (e->inside == NULL)
		e->inside = node_new(w->d, NODE_FRAGMENT);
	return dom_wrap(w, e->inside);
}

/* shadow(element, make) */
FN(fn_shadow)
{
	W;
	struct node *e = want_node(J, ARG(0));

	(void)self;
	if (e->shadow == NULL && js_truth(J, ARG(1))) {
		e->shadow = node_new(w->d, NODE_FRAGMENT);
		e->shadow->host = e;
		w->d->shadows++;
		slots_clear(w->d);
		if (dom_connected(w, e))
			marked_inside(w, e, NULL);
	}
	return dom_wrap(w, e->shadow);
}

/* shadows(): the trees that the page itself came with */
FN(fn_shadows)
{
	W;
	struct js_arr *r = js_arr_new(J, 0);
	struct node *k;

	UNUSED;
	(void)self;
	for (k = w->d->root; k != NULL; k = node_next_all(k, NULL))
		if (k->type == NODE_FRAGMENT && k->name != NULL) {
			js_push(J, r, dom_wrap(w, k));
			js_push(J, r, js_text(J, k->name));
		}
	return js_from_obj(r);
}

/* over(element, kind): it's shown over all of the page, or isn't (0) */
FN(fn_over)
{
	W;
	struct node *e = want_node(J, ARG(0));

	(void)self;
	e->over_kind = (uint8_t)js_to_num(J, ARG(1));
	e->over = e->over_kind != 0 ? ++w->d->overs : 0;
	dom_changed(w);
	return JS_UNDEF;
}

/* holder(document or shadow root): where sheets go that scripts add to it */
FN(fn_holder)
{
	W;
	struct node *e = want_node(J, ARG(0));

	(void)self;
	if (e->type == NODE_ELEMENT)
		return JS_NULL;
	if (e->added == NULL) {
		e->added = node_new(w->d, NODE_FRAGMENT);
		e->added->host = e;
	}
	return dom_wrap(w, e->added);
}

/* The CSS of the fonts that scripts brought */
FN(fn_faces)
{
	(void)self;
	page_faces(world_of(J)->p, js_utf8(J, js_to_str(J, ARG(0)), NULL));
	return JS_UNDEF;
}

/* Are some that the page needs still to come? */
FN(fn_letters)
{
	W;

	(void)self;
	(void)n;
	(void)a;
	page_flush(w->p, true);
	return js_bool(typecase_busy(w->p->letters));
}

FN(fn_host)
{
	(void)self;
	return dom_wrap(world_of(J), want_node(J, ARG(0))->host);
}

FN(fn_write)
{
	struct buf b = { 0 };

	(void)self;
	html_write(want_node(J, ARG(0)), &b, false);
	return js_text_buf(J, &b);
}

FN(fn_proto)
{
	static const struct { const char *name; int i; } others[] = {
		{ "#text", PROTO_TEXT }, { "#comment", PROTO_COMMENT },
		{ "#document", PROTO_DOCUMENT },
		{ "#fragment", PROTO_FRAGMENT }, { "#shadow", PROTO_SHADOW },
		{ "#element", PROTO_ELEMENT }, { "#unknown", PROTO_UNKNOWN },
		{ "#svg", PROTO_SVG }, { "#svgtop", PROTO_SVG_TOP },
		{ "#svgkinds", PROTO_SVG_KINDS },
		{ "#custom", PROTO_CUSTOM }, { "#nodes", PROTO_NODES },
		{ "#elements", PROTO_ELEMENTS }, { "#group", PROTO_GROUP }, { "#style", PROTO_STYLE },
	};
	W;
	const char *name = js_utf8(J, js_to_str(J, ARG(0)), NULL);
	struct node *e;
	int i;

	(void)self;
	if (!js_is_obj(ARG(1)))
		js_type_error(J, "a prototype is needed");
	for (i = 0; i < COUNT(others); i++)
		if (strcmp(others[i].name, name) == 0) {
			w->protos[others[i].i] = ARG(1);
			return JS_UNDEF;
		}
	e = node_element(w->d, intern(name, strlen(name)), SPACE_HTML);
	if (e->tag != TAG_OTHER)
		w->protos[e->tag] = ARG(1);
	return JS_UNDEF;
}

FN(fn_svg_measure)
{
	const char *s = js_utf8(J, js_to_str(J, ARG(0)), NULL);
	float v[7];
	struct js_arr *r;
	int i;

	(void)self;
	if (!svg_measure(s, strlen(s), (float)js_to_num(J, ARG(1)), v))
		return JS_NULL;
	r = js_arr_new(J, 7);
	for (i = 0; i < 7; i++)
		js_push(J, r, js_num((double)v[i]));
	return js_from_obj(r);
}

FN(fn_picture)
{
	W;
	struct node *e = want_node(J, ARG(0));
	struct js_arr *r = js_arr_new(J, 4);
	const struct entry *x = page_picture(w->p, e);

	(void)self;
	js_push(J, r, js_num(e->pic != NULL ? e->pic->w : 0));
	js_push(J, r, js_num(e->pic != NULL ? e->pic->h : 0));
	js_push(J, r, js_bool(x == NULL || !x->loading));
	js_push(J, r, e->pic_url != NULL && !starts(e->pic_url, "data:") ?
	    js_text(J, e->pic_url) : JS_NULL);
	return js_from_obj(r);
}

FN(fn_custom)
{
	W;

	(void)self;
	w->customs = true;
	if (n > 0)
		want_node(J, ARG(0))->custom = true;
	return JS_UNDEF;
}

FN(fn_watch)
{
	(void)self;
	world_of(J)->watching = js_truth(J, ARG(0));
	return JS_UNDEF;
}

/* sheet(element, text): other rules than what's written there */
FN(fn_sheet)
{
	W;
	struct node *e = want_node(J, ARG(0));

	(void)self;
	page_sheet_text(w->p, e, js_utf8(J, js_to_str(J, ARG(1)), NULL));
	dom_changed(w);
	return JS_UNDEF;
}

FN(fn_sheet_text)
{
	W;
	const char *s = page_sheet_said(w->p, want_node(J, ARG(0)));

	(void)self;
	return s != NULL ? js_text(J, s) : JS_NULL;
}

FN(fn_open)
{
	struct node *e = want_node(J, ARG(0));

	(void)self;
	return js_bool(e->open);
}

FN(fn_supports)
{
	size_t len;
	const char *name = js_utf8(J, js_to_str(J, ARG(0)), NULL), *v =
	    js_utf8(J, js_to_str(J, ARG(1)), &len);

	(void)self;
	if (n < 2)		/* as it's in @supports */
		return js_bool(css_supports(name, strlen(name)));
	return js_bool(starts(name, "--") || css_knows(intern_lower(name,
	    strlen(name)), (struct span){ v, len }));
}

/* ---- Handing it out ---- */

#define G(name, f, magic) { name, f, 0, DEF_GET, magic }
#define S(name, f, magic) { name, f, 1, DEF_SET, magic }

/* $.lib(Node, CharacterData, Element, Document, DocumentFragment,
 * CSSStyleDeclaration): fills in their prototypes */
void
dom_lib(struct world *w, int n, jsv *a)
{
	static const struct js_def nodes[] = {
		G("nodeType", node_type, 0), G("nodeName", node_name, 0),
		G("parentNode", node_step, STEP_PARENT),
		G("parentElement", node_step, STEP_PARENT_ELEMENT),
		G("firstChild", node_step, STEP_FIRST),
		G("lastChild", node_step, STEP_LAST),
		G("nextSibling", node_step, STEP_NEXT),
		G("previousSibling", node_step, STEP_PREV),
		G("childNodes", list_by_kind, LIST_NODES),
		G("isConnected", node_connected, 0),
		G("nodeValue", node_value, 0),
		S("nodeValue", node_set_value, 0),
		G("textContent", node_content, 0),
		S("textContent", node_set_content, 0),
		{ "appendChild", node_append, 1, 0, 0 },
		{ "insertBefore", node_insert, 2, 0, 0 },
		{ "removeChild", node_remove, 1, 0, 0 },
		{ "replaceChild", node_replace, 2, 0, 0 },
		{ "cloneNode", node_clone, 0, 0, 0 },
		{ "contains", node_contains, 1, 0, 0 },
		{ "hasChildNodes", node_has_children, 0, 0, 0 },
		{ "compareDocumentPosition", node_compare, 1, 0, 0 },
		{ "normalize", node_normalize, 0, 0, 0 },
	};
	static const struct js_def texts[] = {
		G("data", node_value, 0), S("data", node_set_value, 0),
		G("nextElementSibling", node_step, STEP_NEXT_ELEMENT),
		G("previousElementSibling", node_step, STEP_PREV_ELEMENT),
		{ "remove", node_leave, 0, 0, 0 },
	};
	static const struct js_def parents[] = {
		G("children", list_by_kind, LIST_CHILDREN),
		G("firstElementChild", node_step, STEP_FIRST_ELEMENT),
		G("lastElementChild", node_step, STEP_LAST_ELEMENT),
		{ "querySelector", node_query, 1, 0, 0 },
		{ "querySelectorAll", node_query_all, 1, 0, 0 },
	};
	static const struct js_def elements[] = {
		G("tagName", el_tag, 0), G("localName", el_local, 0),
		G("namespaceURI", el_space, 0),
		G("id", el_quick, 0), S("id", el_set_quick, 0),
		G("className", el_quick, 1), S("className", el_set_quick, 1),
		G("nextElementSibling", node_step, STEP_NEXT_ELEMENT),
		G("previousElementSibling", node_step, STEP_PREV_ELEMENT),
		G("innerHTML", el_html, 0), S("innerHTML", el_set_html, 0),
		G("outerHTML", el_html, 1), S("outerHTML", el_set_html, 1),
		{ "getAttribute", el_get, 1, 0, 0 },
		{ "setAttribute", el_set, 2, 0, 0 },
		{ "removeAttribute", el_unset, 1, 0, 0 },
		{ "hasAttribute", el_has, 1, 0, 0 },
		{ "getAttributeNames", el_names, 0, 0, 0 },
		{ "matches", node_matches, 1, 0, 0 },
		{ "webkitMatchesSelector", node_matches, 1, 0, 0 },
		{ "closest", node_closest, 1, 0, 0 },
		{ "getElementsByTagName", by_tag, 1, 0, 0 },
		{ "getElementsByClassName", by_class, 1, 0, 0 },
		{ "remove", node_leave, 0, 0, 0 },
	};
	static const struct js_def docs[] = {
		G("documentElement", doc_part, TAG_html),
		G("head", doc_part, TAG_head), G("body", doc_part, TAG_body),
		S("body", doc_set_body, 0),
		G("currentScript", doc_current, 0),
		G("forms", list_by_kind, LIST_FORMS),
		G("links", list_by_kind, LIST_LINKS),
		G("scripts", list_by_kind, LIST_SCRIPTS),
		G("images", list_by_kind, LIST_IMAGES),
		G("anchors", list_by_kind, LIST_ANCHORS),
		G("embeds", list_by_kind, LIST_EMBEDS),
		G("plugins", list_by_kind, LIST_EMBEDS),
		{ "createElement", doc_element, 1, 0, 0 },
		{ "createElementNS", doc_element_ns, 2, 0, 0 },
		{ "createTextNode", doc_text, 1, 0, NODE_TEXT },
		{ "createComment", doc_text, 1, 0, NODE_COMMENT },
		{ "createDocumentFragment", doc_fragment, 0, 0, 0 },
		{ "getElementById", by_id, 1, 0, 0 },
		{ "getElementsByTagName", by_tag, 1, 0, 0 },
		{ "getElementsByClassName", by_class, 1, 0, 0 },
		{ "getElementsByName", by_name, 1, 0, 0 },
	};
	static const struct js_def parts[] = {
		{ "getElementById", by_id, 1, 0, 0 },
		G("innerHTML", el_html, 0), S("innerHTML", el_set_html, 0),
	};
	static const struct js_def styles[] = {
		{ "getPropertyValue", style_value, 1, 0, 0 },
		{ "getPropertyPriority", style_value, 1, 0, 1 },
		{ "setProperty", style_say, 2, 0, 0 },
		{ "removeProperty", style_unsay, 1, 0, 0 },
		G("cssText", style_text, 0), S("cssText", style_set_text, 0),
		G("length", style_length, 0),
	};
	js *J = w->J;
	int i;

	for (i = 0; i < 6; i++)
		if (i >= n || !js_is_obj(a[i]))
			js_type_error(J, "a prototype is missing");
	js_defs(J, js_obj(a[0]), nodes, COUNT(nodes));
	js_defs(J, js_obj(a[1]), texts, COUNT(texts));
	js_defs(J, js_obj(a[2]), parents, COUNT(parents));
	js_defs(J, js_obj(a[2]), elements, COUNT(elements));
	js_defs(J, js_obj(a[3]), parents, COUNT(parents));
	js_defs(J, js_obj(a[3]), docs, COUNT(docs));
	js_defs(J, js_obj(a[4]), parents, COUNT(parents));
	js_defs(J, js_obj(a[4]), parts, COUNT(parts));
	js_defs(J, js_obj(a[5]), styles, COUNT(styles));
}

FN(fn_list)
{
	static const struct { const char *name; enum list_kind kind; } kinds[] =
	{
		{ "fields", LIST_FIELDS }, { "options", LIST_OPTIONS },
		{ "picked", LIST_PICKED }, { "rows", LIST_ROWS },
		{ "cells", LIST_CELLS }, { "bodies", LIST_BODIES },
	};
	W;
	struct node *e = want_node(J, ARG(0));
	const char *name = js_utf8(J, js_to_str(J, ARG(1)), NULL);
	int i;

	(void)self;
	for (i = 0; i < COUNT(kinds); i++)
		if (strcmp(kinds[i].name, name) == 0)
			return list_make(w, kinds[i].kind, e, NULL);
	return JS_UNDEF;
}

void
dom_install(struct world *w, struct js_obj *to)
{
	static const struct js_def all[] = {
		{ "style", fn_style, 3, 0, 0 }, { "box", fn_box, 1, 0, 0 },
		{ "svgMeasure", fn_svg_measure, 2, 0, 0 },
		{ "turned", fn_turned, 1, 0, 0 },
		{ "size", fn_size, 2, 0, 0 }, { "scroll", fn_scroll, 3, 0, 0 },
		{ "window", fn_window, 1, 0, 0 }, { "at", fn_at, 2, 0, 0 },
		{ "animate", fn_animate, 3, 0, 0 },
		{ "moving", fn_moving, 3, 0, 0 },
		{ "field", fn_field, 2, 0, 0 },
		{ "setField", fn_set_field, 4, 0, 0 },
		{ "form", fn_form, 1, 0, 0 },
		{ "formData", fn_form_data, 2, 0, 0 },
		{ "names", fn_names, 1, 0, 0 },
		{ "part", fn_part, 3, 0, 0 }, { "page", fn_page, 1, 0, 0 },
		{ "spent", fn_spent, 1, 0, 0 },
		{ "inside", fn_inside, 1, 0, 0 },
		{ "shadow", fn_shadow, 2, 0, 0 }, { "faces", fn_faces, 1, 0, 0 },
		{ "holder", fn_holder, 1, 0, 0 }, { "over", fn_over, 2, 0, 0 },
		{ "shadows", fn_shadows, 0, 0, 0 },
		{ "letters", fn_letters, 0, 0, 0 },
		{ "host", fn_host, 1, 0, 0 }, { "write", fn_write, 1, 0, 0 },
		{ "proto", fn_proto, 2, 0, 0 },
		{ "picture", fn_picture, 1, 0, 0 },
		{ "custom", fn_custom, 1, 0, 0 },
		{ "watch", fn_watch, 1, 0, 0 },
		{ "sheet", fn_sheet, 2, 0, 0 },
		{ "sheetText", fn_sheet_text, 1, 0, 0 },
		{ "isOpen", fn_open, 1, 0, 0 },
		{ "supports", fn_supports, 2, 0, 0 },
		{ "list", fn_list, 2, 0, 0 },
		{ "element", doc_element, 1, 0, 1 },
	};

	js_defs(w->J, to, all, COUNT(all));
	canvas_install(w, to);
	media_install(w, to);
	choose_install(w, to);
}
