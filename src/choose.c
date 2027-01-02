/* SPDX-License-Identifier: 0BSD */
#include "choose.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "cssint.h"
#include "font.h"
#include "layout.h"

struct node *
edit_host(struct node *n)
{
	struct node *host = NULL;

	for (; n != NULL; n = flat_up(n)) {
		const char *v = n->type == NODE_ELEMENT ? node_attr(n,
		    "contenteditable") : NULL;

		if (v == NULL)
			continue;
		if (same(v, "false"))
			break;
		if (*v == '\0' || same(v, "true") || same(v,
		    "plaintext-only"))
			host = n;
	}
	return host;
}

static bool
within(const struct node *n, const struct node *top)
{
	while (n != NULL && n != top)
		n = n->parent;
	return n != NULL;
}

static bool
is_line(const struct item *t)
{
	return t->kind == ITEM_TEXT || t->kind == ITEM_BREAK;
}

static struct node *
child_at(const struct node *n, size_t i)
{
	struct node *k = n->first;

	while (k != NULL && i-- > 0)
		k = k->next;
	return k;
}

static size_t
place_of(const struct node *n)
{
	size_t i = 0;

	while ((n = n->prev) != NULL)
		i++;
	return i;
}

/* ---- Where it is ---- */

/* A place in what's drawn */
struct hit {
	int item;
	int at;				/* in the piece's text; -1: at its left
					 * side, and -2: its right one */
	bool below;			/* the line after it, that's empty */
};

/* From a byte of the document's text to one of what's shown of it */
static bool
hit_text(const struct layout *l, const struct where *m, struct hit *h)
{
	const struct node *up;
	int i, k = -1, last = -1, *map = NULL;

	h->below = false;
	h->item = -1;
	for (i = 0; i < l->nitems; i++) {
		const struct item *t = &l->items[i];
		const struct piece *q = t->piece;

		if (!is_line(t) || q->box->node != m->node)
			continue;
		if (map == NULL) {
			map = text_map(q->box);
			if (map == NULL)
				return false;
			for (k = 0; k < q->box->text_len && (size_t)map[k] <
			    m->at; k++)
				;
			free(map);
		}
		if (t->kind == ITEM_BREAK ? q->start == k : q->start <= k &&
		    k < q->start + q->len) {
			h->item = i;
			h->at = k - q->start;
			return true;
		}
		if (q->start + q->len <= k)
			last = i;
		else if (h->item < 0)
			h->item = i;	/* the first one after it */
	}
	if (last < 0) {
		h->at = 0;
		return h->item >= 0;
	}
	h->item = last;
	h->at = l->items[last].piece->len;
	if (l->items[last].kind == ITEM_TEXT)
		return true;
	/* After the end of a line, with nothing of this text behind it */
	for (up = flat_up(m->node); up != NULL && up->style != NULL &&
	    up->style->display == W_inline; up = flat_up(up))
		;
	for (i = last + 1; i < l->nitems; i++)
		if (is_line(&l->items[i]))
			break;
	if (i < l->nitems && up != NULL && within(l->items[i].piece->box->node,
	    up) && l->items[i].y > l->items[last].y) {
		h->item = i;
		h->at = 0;
	} else
		h->below = true;
	return true;
}

/* The first or last thing that's drawn inside of it */
static int
item_in(const struct layout *l, const struct node *n, bool last)
{
	int i, found = -1;

	for (i = 0; i < l->nitems; i++) {
		const struct item *t = &l->items[i];
		const struct box *b = is_line(t) ? t->piece->box : t->box;

		if ((!is_line(t) && t->kind != ITEM_THING) || !within(b->node,
		    n))
			continue;
		found = i;
		if (!last)
			break;
	}
	return found;
}

static bool
hit(const struct layout *l, const struct where *m, struct hit *h)
{
	struct node *k;

	if (m->node->type == NODE_TEXT)
		return hit_text(l, m, h);
	h->below = false;
	k = child_at(m->node, m->at);
	h->item = k != NULL ? item_in(l, k, false) : -1;
	h->at = -1;
	if (h->item < 0 && k == NULL && m->node->last != NULL) {
		h->item = item_in(l, m->node->last, true);
		h->at = -2;
	}
	return h->item >= 0;
}

static float
hit_x(const struct item *t, int at)
{
	const struct piece *q = t->piece;

	if (at == -1 || t->kind == ITEM_BREAK)
		return t->x;
	if (at == -2 || t->kind != ITEM_TEXT)
		return t->x + t->w;
	return t->x + font_width(q->box->text + q->start, at < q->len ? at :
	    q->len, q->box->style);
}

bool
choose_where(struct page *p, struct where m, float *r, bool *fixed,
    const struct item **in)
{
	const struct layout *l = p->layout;
	const struct item *t = NULL;
	const struct style *st;
	const struct node *n = m.node, *k;
	const struct box *b;
	float up, down, gap;
	struct hit h;
	int i, g;

	page_items(p);
	*in = NULL;
	*fixed = false;
	if (l == NULL || n == NULL)
		return false;
	if (hit(l, &m, &h)) {
		t = &l->items[h.item];
		st = is_line(t) ? t->piece->box->style : t->box->style;
		font_high(st, &up, &down, &gap);
		r[0] = hit_x(t, h.at);
		if (is_line(t))
			r[1] = t->y - t->piece->y + t->piece->base - up;
		else
			r[1] = t->y + t->h - up;
		if (h.below) {
			r[1] += t->h;
			for (k = n; k != NULL && (k->box == NULL || k->style ==
			    NULL || k->style->display == W_inline); k =
			    flat_up(k))
				;
			if (k != NULL && t->group == 0) {
				float v[4];

				layout_rect(k, v, fixed);
				r[0] = v[0] + k->box->border[LEFT] +
				    k->box->padding[LEFT];
			}
		}
		r[2] = 0;
		r[3] = up + down;
		*fixed = t->fixed;
		*in = t;
		for (g = t->group; g > 0; g = l->groups[g - 1].outer) {
			const struct bundle *u = &l->groups[g - 1];
			float x2, y2, x = r[0], y = r[1];

			matrix_at(u->m, x, y, &r[0], &r[1]);
			matrix_at(u->m, x, y + r[3], &x2, &y2);
			r[3] = y2 - r[1];
		}
		return true;
	}
	/* There's nothing in it, or nothing that's seen. */
	k = n->type == NODE_TEXT ? NULL : child_at(n, m.at);
	if (k != NULL && k->box != NULL)
		n = k;
	while (n != NULL && n->box == NULL)
		n = flat_up(n);
	if (n == NULL || n->style == NULL || !layout_rect(n, r, fixed))
		return false;
	b = n->box;
	for (i = 0; i < l->nitems; i++)
		if (l->items[i].box == b)
			*in = &l->items[i];
	if (n != k) {
		r[0] += b->border[LEFT] + b->padding[LEFT];
		r[1] += b->border[TOP] + b->padding[TOP];
	}
	font_high(n->style, &up, &down, &gap);
	r[2] = 0;
	r[3] = up + down;
	return true;
}

bool
choose_at(struct page *p, float x, float y, struct node *in, struct where *m)
{
	const struct layout *l = p->layout;
	const struct item *best = NULL;
	const struct piece *q;
	float least = 1e30f, px = 0;
	int i, at, *map;

	page_items(p);
	for (i = 0; l != NULL && i < l->nitems; i++) {
		const struct item *t = &l->items[i];
		float qx = t->fixed ? x : x + p->x, qy = t->fixed ? y : y +
		    p->y, dx, dy, d;

		if (!is_line(t) || t->piece->box->node == NULL || (in != NULL &&
		    !within(t->piece->box->node, in)))
			continue;
		if (t->group != 0 && !layout_into(l, t->group, x, y, p->x, p->y,
		    &qx, &qy))
			continue;
		dx = qx < t->x ? t->x - qx : qx > t->x + t->w ? qx - t->x -
		    t->w : 0;
		dy = qy < t->y ? t->y - qy : qy >= t->y + t->h ? qy - t->y -
		    t->h + 0.01f : 0;
		/* The line counts, and only then how far it is in there. */
		d = dy * 1000 + fminf(dx, 900);
		if (d < least) {
			least = d;
			best = t;
			px = qx;
		}
	}
	if (best == NULL) {
		if (in == NULL)
			return false;
		*m = (struct where){ in, 0 };
		return true;
	}
	q = best->piece;
	if (q->box->node->type != NODE_TEXT) {
		struct node *n = q->box->node;

		if (n->parent == NULL)
			return false;
		*m = (struct where){ n->parent, place_of(n) };
		return true;
	}
	map = text_map(q->box);
	if (map == NULL)
		return false;
	at = q->start + (best->kind == ITEM_TEXT ? font_at(q->box->text +
	    q->start, q->len, q->box->style, px - best->x) : 0);
	*m = (struct where){ q->box->node, (size_t)map[at] };
	free(map);
	return true;
}

/* ---- What's selected ---- */

void
choose(struct page *p, struct where a, struct where b)
{
	if (p->chosen && p->sel[0].node == a.node && p->sel[0].at == a.at &&
	    p->sel[1].node == b.node && p->sel[1].at == b.at)
		return;
	p->sel[0] = a;
	p->sel[1] = b;
	p->chosen = p->chose = p->cursor_moved = p->need_draw = true;
}

void
choose_none(struct page *p)
{
	if (p->chosen || p->selected)
		p->chose = p->need_draw = true;
	p->chosen = p->selected = false;
}

/* The place in the text that's drawn: at the next text, or with last at the
 * end of the one before */
static bool
spot_of(const struct layout *l, const struct where *m, bool last,
    struct spot *s)
{
	struct hit h;
	int i;

	if (!hit(l, m, &h))
		return false;
	i = h.item;
	if (l->items[i].kind == ITEM_TEXT) {
		s->text = l->items[i].text_order;
		s->at = h.at == -1 ? 0 : h.at == -2 ? l->items[i].piece->len :
		    h.at;
		return true;
	}
	while (i >= 0 && i < l->nitems && l->items[i].kind != ITEM_TEXT)
		i += last ? -1 : 1;
	if (i < 0 || i >= l->nitems)
		return false;
	s->text = l->items[i].text_order;
	s->at = last ? l->items[i].piece->len : 0;
	return true;
}

void
choose_spots(struct page *p)
{
	struct spot a, b;
	bool same_one = p->sel[0].node == p->sel[1].node && p->sel[0].at ==
	    p->sel[1].at;

	if (!p->chosen)
		return;
	p->selected = false;
	page_items(p);
	if (p->layout == NULL || same_one || !spot_of(p->layout, &p->sel[0],
	    false, &a) || !spot_of(p->layout, &p->sel[1], true, &b))
		return;
	/* That was meant for a selection that goes forward. */
	if (b.text < a.text || (b.text == a.text && b.at < a.at)) {
		if (!spot_of(p->layout, &p->sel[0], true, &a) ||
		    !spot_of(p->layout, &p->sel[1], false, &b) || b.text >
		    a.text || (b.text == a.text && b.at >= a.at))
			return;
	}
	p->sel_a = a;
	p->sel_b = b;
	p->selected = true;
}

void
choose_nodes(struct page *p)
{
	const struct spot *s[2] = { &p->sel_a, &p->sel_b };
	struct where m[2];
	int i;

	page_items(p);
	for (i = 0; i < 2 && p->selected && p->layout != NULL; i++) {
		const struct item *t = item_of_text(p->layout, s[i]->text);
		const struct piece *q = t != NULL ? t->piece : NULL;
		int *map;

		if (q == NULL || q->box->node == NULL || q->box->node->type !=
		    NODE_TEXT || (map = text_map(q->box)) == NULL)
			return;
		m[i].node = q->box->node;
		m[i].at = (size_t)map[q->start + (s[i]->at < q->len ?
		    s[i]->at : q->len)];
		free(map);
	}
	if (i == 2)
		choose(p, m[0], m[1]);
}

/* ---- Changes ---- */

void
choose_out(struct page *p, const struct node *n)
{
	int i;

	for (i = 0; i < 2 && p->chosen; i++) {
		struct where *m = &p->sel[i];

		if (within(m->node, n)) {
			*m = (struct where){ n->parent, place_of(n) };
			p->chose = true;
		} else if (m->node == n->parent && m->at > place_of(n))
			m->at--;
	}
}

void
choose_in(struct page *p, const struct node *n)
{
	int i;

	for (i = 0; i < 2 && p->chosen; i++)
		if (p->sel[i].node == n->parent && p->sel[i].at > place_of(n))
			p->sel[i].at++;
}

void
choose_text(struct page *p, const struct node *n, const char *text, size_t len)
{
	size_t same_a = 0, same_z = 0, least = len < n->text_len ? len :
	    n->text_len;
	int i;

	if (!p->chosen || (p->sel[0].node != n && p->sel[1].node != n))
		return;
	while (same_a < least && text[same_a] == n->text[same_a])
		same_a++;
	while (same_z < least - same_a && text[len - 1 - same_z] ==
	    n->text[n->text_len - 1 - same_z])
		same_z++;
	/* Not in the middle of a letter */
	while (same_a > 0 && same_a < len && ((uint8_t)text[same_a] & 0xc0) ==
	    0x80)
		same_a--;
	while (same_z > 0 && ((uint8_t)text[len - same_z] & 0xc0) == 0x80)
		same_z--;
	for (i = 0; i < 2; i++) {
		struct where *m = &p->sel[i];

		if (m->node != n || m->at <= same_a)
			continue;
		p->chose = true;
		if (m->at >= n->text_len - same_z)
			m->at = len - (n->text_len - m->at);
		else
			m->at = same_a;
	}
}

/* ---- For scripts ---- */

#define FN(name) static jsv name(js *J, jsv self, int n, jsv *a)
#define UNUSED (void)self, (void)n, (void)a
#define W struct world *w = world_of(J)

static struct where
mark_arg(js *J, jsv v, jsv at)
{
	struct node *n = dom_node(J, v);
	double i = js_to_num(J, at);
	struct where m = { n, 0 };

	if (n == NULL)
		js_type_error(J, "parameter is not of type 'Node'.");
	if (!(i > 0))
		return m;
	if (n->type == NODE_TEXT)
		m.at = n->text != NULL ? text_bytes(n->text, n->text_len, i) :
		    0;
	else {
		const struct node *k;

		for (k = n->first; k != NULL && (double)m.at < i; k = k->next)
			m.at++;
	}
	return m;
}

static double
mark_at(const struct where *m)
{
	return m->node->type == NODE_TEXT && m->node->text != NULL ?
	    text_units(m->node->text, m->at < m->node->text_len ? m->at :
	    m->node->text_len) : (double)m->at;
}

/* choose(node, at, node, at), from there to there; or nothing */
FN(fn_choose)
{
	W;

	(void)self;
	if (n < 4)
		choose_none(w->p);
	else
		choose(w->p, mark_arg(J, a[0], a[1]), mark_arg(J, a[2], a[3]));
	return JS_UNDEF;
}

/* The same, back: four of them, or none */
FN(fn_chosen)
{
	W;
	struct js_arr *r;
	int i;

	UNUSED;
	r = js_arr_new(J, 4);
	for (i = 0; i < 2 && w->p->chosen; i++) {
		js_push(J, r, dom_wrap(w, w->p->sel[i].node));
		js_push(J, r, js_num(mark_at(&w->p->sel[i])));
	}
	return js_from_obj(r);
}

static void
push_rect(js *J, struct js_arr *to, const struct page *p, const float *r,
    bool fixed)
{
	js_push(J, to, js_num((double)((r[0] - (fixed ? 0 : p->x)) / p->zoom)));
	js_push(J, to, js_num((double)((r[1] - (fixed ? 0 : p->y)) / p->zoom)));
	js_push(J, to, js_num((double)(r[2] / p->zoom)));
	js_push(J, to, js_num((double)(r[3] / p->zoom)));
}

/* caret(node, at): where a cursor there is, or null */
FN(fn_caret)
{
	W;
	const struct item *in;
	struct js_arr *all;
	struct where m = mark_arg(J, ARG(0), ARG(1));
	float r[4];
	bool fixed;

	(void)self;
	page_flush(w->p, true);
	if (!dom_connected(w, m.node) || !choose_where(w->p, m, r, &fixed, &in))
		return JS_NULL;
	all = js_arr_new(J, 4);
	push_rect(J, all, w->p, r, fixed);
	return js_from_obj(all);
}

/* spot(x, y, in): the nearest place, as a node and which one in there */
FN(fn_spot)
{
	W;
	struct node *in = dom_node(J, ARG(2));
	double x = js_to_num(J, ARG(0)), y = js_to_num(J, ARG(1));
	struct js_arr *r;
	struct where m;

	(void)self;
	page_flush(w->p, true);
	if (!isfinite(x) || !isfinite(y) || !choose_at(w->p, (float)x *
	    w->p->zoom, (float)y * w->p->zoom, in, &m))
		return JS_NULL;
	r = js_arr_new(J, 2);
	js_push(J, r, dom_wrap(w, m.node));
	js_push(J, r, js_num(mark_at(&m)));
	return js_from_obj(r);
}

/* rects(text, from, to): x, y, w, h of each piece of it that's seen */
FN(fn_rects)
{
	W;
	struct page *p = w->p;
	struct where m = mark_arg(J, ARG(0), ARG(1)), z = mark_arg(J, ARG(0),
	    ARG(2));
	struct js_arr *all;
	int i, k, from = 0, to = 0, *map = NULL;

	(void)self;
	page_flush(p, true);
	all = js_arr_new(J, 4);
	if (m.node->type != NODE_TEXT || p->layout == NULL || !dom_connected(w,
	    m.node))
		return js_from_obj(all);
	page_items(p);
	for (i = 0; i < p->layout->nitems; i++) {
		const struct item *t = &p->layout->items[i];
		const struct piece *q = t->piece;
		float r[4], up, down, gap;
		int s, e, g;

		if (!is_line(t) || q->box->node != m.node)
			continue;
		if (map == NULL) {
			if ((map = text_map(q->box)) == NULL)
				break;
			for (k = 0; k < q->box->text_len && (size_t)map[k] <
			    m.at; k++)
				;
			from = k;
			for (; k < q->box->text_len && (size_t)map[k] < z.at;
			    k++)
				;
			to = k;
			free(map);
		}
		s = from > q->start ? from - q->start : 0;
		e = to - q->start < q->len ? to - q->start : q->len;
		if (t->kind == ITEM_BREAK ? from > q->start || to <= q->start :
		    s >= e)
			continue;
		font_high(q->box->style, &up, &down, &gap);
		r[0] = hit_x(t, s);
		r[1] = t->y - q->y + q->base - up;
		r[2] = t->kind == ITEM_BREAK ? 0 : hit_x(t, e) - r[0];
		r[3] = up + down;
		for (g = t->group; g > 0; g = p->layout->groups[g - 1].outer) {
			const double *u = p->layout->groups[g - 1].m;
			float x2, y2, x = r[0], y = r[1];

			matrix_at(u, x, y, &r[0], &r[1]);
			matrix_at(u, x + r[2], y + r[3], &x2, &y2);
			r[2] = x2 - r[0];
			r[3] = y2 - r[1];
		}
		push_rect(J, all, p, r, t->fixed);
	}
	return js_from_obj(all);
}

/* wheels(element or null): it wants to know before the wheel does anything */
FN(fn_wheels)
{
	struct node *at;
	W;

	(void)self;
	at = n > 0 ? dom_node(J, a[0]) : NULL;
	if (at != NULL && !at->wheels) {
		if ((w->p->nwheel & (w->p->nwheel - 1)) == 0)
			w->p->wheel = xrealloc(w->p->wheel, sizeof(at) *
			    (size_t)(w->p->nwheel * 2 + 1));
		w->p->wheel[w->p->nwheel++] = at;
	}
	if (at != NULL)
		at->wheels = w->p->wheels = true;
	else if (n > 0 && a[0] == JS_NULL)
		w->p->wheels_all = true;
	if (w->p->layout != NULL)
		w->p->layout->nkept = -1;
	return JS_UNDEF;
}

void
choose_install(struct world *w, struct js_obj *to)
{
	static const struct js_def all[] = {
		{ "choose", fn_choose, 4, 0, 0 },
		{ "wheels", fn_wheels, 1, 0, 0 },
		{ "chosen", fn_chosen, 0, 0, 0 },
		{ "caret", fn_caret, 2, 0, 0 },
		{ "spot", fn_spot, 3, 0, 0 },
		{ "rects", fn_rects, 3, 0, 0 },
	};

	js_defs(w->J, to, all, COUNT(all));
}
