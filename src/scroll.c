/* SPDX-License-Identifier: 0BSD */
/* Where things are scrolled to: gently if the page wants that, and to the
 * points that it has for it, from the CSSOM View and CSS Scroll Snap
 * specifications. */
#include "page.h"
#include "layout.h"
#include "cssint.h"

#include <math.h>
#include <string.h>

/* What's scrolled: n, or the page if that's NULL. For one direction: where it's
 * at, how far it can go, and how large the part is that can be seen */
struct way {
	float at, most, size, pad0, pad1;
};

static bool
scrolls(const struct node *n)
{
	return n->box != NULL && n->style != NULL && n->tag != TAG_html &&
	    (n->tag != TAG_body || n->box->full_h > n->box->h + 1) &&
	    (n->style->overflow_x != W_visible || n->style->overflow_y !=
	    W_visible);
}

/* The style with what the page says about scrolling */
static const struct style *
style_for(const struct page *p, const struct node *n)
{
	struct node *k;

	if (n != NULL)
		return n->style;
	for (k = p->doc->root->first; k != NULL; k = k->next)
		if (k->tag == TAG_html)
			return k->style;
	return NULL;
}

static struct way
way_of(const struct page *p, const struct node *n, bool aside)
{
	const struct style *st = style_for(p, n);
	struct way w = { 0 };
	int a = aside ? LEFT : TOP, z = aside ? RIGHT : BOTTOM;

	if (n == NULL) {
		w.at = aside ? p->x : p->y;
		w.size = aside ? p->w : p->h;
		w.most = (aside ? p->layout->w : p->layout->h) - w.size;
	} else {
		const struct box *b = n->box;

		w.at = aside ? n->scroll_x : n->scroll_y;
		w.size = (aside ? b->w : b->h) - b->border[a] - b->border[z];
		w.most = aside ? b->full_w - b->w : b->full_h - b->h;
	}
	w.most = fmaxf(w.most, 0);
	if (st != NULL) {
		w.pad0 = len_is(st->scroll_pad[a]) ? len_px(st->scroll_pad[a],
		    w.size) : 0;
		w.pad1 = len_is(st->scroll_pad[z]) ? len_px(st->scroll_pad[z],
		    w.size) : 0;
	}
	return w;
}

/* From where to where something is in what's scrolled. False if it isn't there,
 * or always in the same place */
static bool
part_of(const struct page *p, const struct node *in, const struct node *n,
    bool aside, float *from, float *to)
{
	float r[4], k[4];
	bool fixed, same;
	int a = aside ? LEFT : TOP, z = aside ? RIGHT : BOTTOM, i = !aside;

	if (n->box == NULL || !layout_rect(n, r, &fixed))
		return false;
	if (in == NULL) {
		if (fixed)
			return false;
	} else {
		if (!layout_rect(in, k, &same) || same != fixed)
			return false;
		r[i] += way_of(p, in, aside).at - k[i] - in->box->border[a];
	}
	*from = r[i];
	*to = r[i] + r[i + 2];
	if (n->style != NULL) {
		*from -= len_px(n->style->scroll_margin[a], 0);
		*to += len_px(n->style->scroll_margin[z], 0);
	}
	return true;
}

/* ---- Snap points ---- */

/* How strongly it wants them in that direction: 0, 1 or 2 */
static int
snaps(const struct style *st, bool aside)
{
	struct span all, one;
	bool this_way = false, must = false;

	if (st == NULL || st->snap_type == NULL)
		return 0;
	all = (struct span){ st->snap_type, strlen(st->snap_type) };
	while (span_next(&all, &one, ' ')) {
		this_way = this_way || span_is(one, "both") || span_is(one,
		    aside ? "x" : "y") || span_is(one, aside ? "inline" :
		    "block");
		must = must || span_is(one, "mandatory");
	}
	return this_way ? must ? 2 : 1 : 0;
}

/* The next one of what's in "in", without what's scrolled by something else */
static struct node *
next_in(struct node *n, struct node *in, bool inside)
{
	if (inside && n->first != NULL)
		return n->first;
	for (; n != NULL && n != in; n = n->parent)
		if (n->next != NULL)
			return n->next;
	return NULL;
}

/* Where it should stop on the way from "from" to "to" */
bool
page_locked(const struct page *p)
{
	const struct style *st = p->doc != NULL ? style_for(p, NULL) : NULL;
	const struct node *body = p->doc != NULL ? p->doc->body : NULL;

	if (st != NULL && st->overflow_y == W_visible && st->overflow_x ==
	    W_visible && body != NULL)
		st = body->style;	/* That's for the window, too. */
	return st != NULL && (st->overflow_y == W_hidden || st->overflow_y ==
	    W_clip);
}

bool
page_keeps_none(const struct page *p)
{
	return !page_locked(p) && snaps(style_for(p, NULL), false) == 0;
}

int
page_keeps(struct page *p, struct wheeled *to)
{
	struct layout *l = p->layout;
	struct node *n, *top;
	float r[4];
	bool fixed;
	int i, g;

	if (p->wheels_all || page_locked(p) || snaps(style_for(p, NULL), false)
	    != 0)
		return -1;
	for (g = 0, i = l->nkeep; l->nkept < 0 && g < p->nwheel; g++) {
		n = p->wheel[g];
		for (top = n; top->parent != NULL || top->host != NULL; top =
		    top->parent != NULL ? top->parent : top->host)
			;
		if (n->box == NULL || top != p->doc->root || !layout_rect(n,
		    r, &fixed))
			continue;
		if (i < KEEPS)
			l->keep[i] = (struct wheeled){ { r[0], r[1], r[0] +
			    r[2], r[1] + r[3] }, 0, fixed };
		i++;
	}
	if (l->nkept < 0)
		l->nkept = i;
	if (l->nkept > KEEPS)
		return -1;
	for (i = 0; i < l->nkept; i++) {
		struct wheeled k = l->keep[i];

		for (g = k.group; g > 0; g = l->groups[g - 1].outer) {
			r[0] = r[1] = 1e9f;
			r[2] = r[3] = -1e9f;
			matrix_rect(l->groups[g - 1].m, k.r[0], k.r[1], k.r[2],
			    k.r[3], r);
			memcpy(k.r, r, sizeof(r));
		}
		to[i] = k;
	}
	return l->nkept;
}

float
page_snap(const struct page *p, const struct node *in, bool aside, float from,
    float to)
{
	int how = p->layout == NULL || p->doc == NULL ? 0 : snaps(style_for(p,
	    in), aside), sign;
	struct node *top = in != NULL ? (struct node *)(uintptr_t)in :
	    p->doc != NULL ? p->doc->root : NULL, *n;
	struct way w;
	float best = -1, after = -1;

	if (how == 0)
		return to;
	page_items(p);
	w = way_of(p, in, aside);
	to = fminf(fmaxf(to, 0), w.most);
	sign = to > from + 0.5f ? 1 : to < from - 0.5f ? -1 : 0;
	for (n = next_in(top, top, true); n != NULL; n = next_in(n, top,
	    n->type == NODE_ELEMENT && !scrolls(n))) {
		struct span all, a, b;
		float y0, y1, at;

		if (n->type != NODE_ELEMENT || n->style == NULL ||
		    n->style->snap_align == NULL)
			continue;
		all = (struct span){ n->style->snap_align, strlen(
		    n->style->snap_align) };
		if (!span_next(&all, &a, ' '))
			continue;
		if (!span_next(&all, &b, ' '))
			b = a;
		if (aside)
			a = b;
		if (span_is(a, "none") || !part_of(p, in, n, aside, &y0, &y1))
			continue;
		/* One that's larger than the window can be looked at. */
		if (y1 - y0 > w.size - w.pad0 - w.pad1 + 1 && y0 - w.pad0 <= to
		    && y1 >= to + w.size - w.pad1)
			return to;
		at = span_is(a, "center") ? (y0 + y1) / 2 - (w.pad0 + w.size -
		    w.pad1) / 2 : span_is(a, "end") ? y1 - w.size + w.pad1 :
		    y0 - w.pad0;
		at = roundf(fminf(fmaxf(at, 0), w.most));
		if (best < 0 || fabsf(at - to) < fabsf(best - to))
			best = at;
		if ((at - from) * (float)sign > 1 && (after < 0 || fabsf(at -
		    from) < fabsf(after - from)))
			after = at;
	}
	if (best < 0)
		return to;
	if (how == 1 && fabsf(best - to) > w.size * 0.3f)
		return to;
	/* It was meant to go on, so it does. */
	if (sign != 0 && (best - from) * (float)sign <= 1)
		return after >= 0 && how == 2 ? after : how == 2 ? best : to;
	return best;
}

/* ---- Going there ---- */

static void
put(struct page *p, struct node *n, float x, float y)
{
	if (n != NULL)
		page_scroll_in(p, n, x, y);
	else
		page_scroll(p, x, y);
}

/* how: 's' for smoothly, 'i' for at once, or as the page's style says */
void
page_go(struct page *p, struct node *n, float x, float y, char how)
{
	const struct style *st;
	struct way a, b;

	page_items(p);
	if (p->layout == NULL || (n != NULL && !scrolls(n)))
		return;
	st = style_for(p, n);
	a = way_of(p, n, true);
	b = way_of(p, n, false);
	x = roundf(fminf(fmaxf(x, 0), a.most));
	y = roundf(fminf(fmaxf(y, 0), b.most));
	x = page_snap(p, n, true, x, x);
	y = page_snap(p, n, false, y, y);
	if (how == 0 && st != NULL && st->glides == W_smooth)
		how = 's';
	if (how != 's' || about.jumps || !p->shown || (x == a.at && y ==
	    b.at)) {
		if (p->going.n == n)
			p->going.on = false;
		put(p, n, x, y);
		return;
	}
	p->going.on = true;
	p->going.n = n;
	p->going.to_x = x;
	p->going.to_y = y;
	p->going.at_x = a.at;
	p->going.at_y = b.at;
	p->going.then = now_ms() - 16;
}

static float
closer(float at, float to, float part)
{
	float by = (to - at) * part;

	if (fabsf(by) < 1)
		by = to < at ? fmaxf(to - at, -1) : fminf(to - at, 1);
	return at + by;
}

/* One step further. Returns when there's another one, or 0 */
int64_t
page_goes(struct page *p, int64_t now)
{
	struct going *g = &p->going;
	struct way a, b;
	float part;

	if (!g->on)
		return 0;
	if (now < g->then + 10)
		return g->then + 10;
	page_items(p);
	if (p->layout == NULL || (g->n != NULL && !scrolls(g->n))) {
		g->on = false;
		return 0;
	}
	a = way_of(p, g->n, true);
	b = way_of(p, g->n, false);
	if (fabsf(a.at - g->at_x) > 1 || fabsf(b.at - g->at_y) > 1) {
		g->on = false;		/* Somebody else scrolled it. */
		return 0;
	}
	part = 1 - expf(-(float)(now - g->then) / 90);
	put(p, g->n, closer(a.at, g->to_x, part), closer(b.at, g->to_y, part));
	g->at_x = way_of(p, g->n, true).at;
	g->at_y = way_of(p, g->n, false).at;
	g->then = now;
	if ((fabsf(g->to_x - g->at_x) < 1 && fabsf(g->to_y - g->at_y) < 1) ||
	    (g->at_x == a.at && g->at_y == b.at))
		g->on = false;
	return g->on ? now + 10 : 0;
}

/* ---- Making sure that something can be seen ---- */

/* Where to scroll, so that y0 to y1 is there. how: 's'tart, 'c'enter, 'e'nd,
 * 'n'earest, or 'i': in the middle if it can't be seen now */
static float
aligned(const struct way *w, float y0, float y1, char how)
{
	float a = y0 - w->pad0, c = y1 - w->size + w->pad1, mid = (a + c) / 2;

	switch (how) {
	case 's':
		return a;
	case 'e':
		return c;
	case 'c':
		return mid;
	case 'i':
		if (y0 >= w->at + w->pad0 && y1 <= w->at + w->size - w->pad1)
			return w->at;
		return a < c ? a : mid;
	default:
		if ((w->at <= a && w->at >= c) || (w->at >= a && w->at <= c))
			return w->at;
		return fabsf(w->at - a) < fabsf(w->at - c) ? a : c;
	}
}

void
page_bring(struct page *p, struct node *n, char down, char across, char how)
{
	struct node *up;
	float dx = 0, dy = 0;		/* how far it will have gone by then */

	page_items(p);
	if (p->layout == NULL || p->doc == NULL)
		return;
	for (up = flat_up(n);; up = up != NULL ? flat_up(up) : NULL) {
		struct way a, b;
		float x0, x1, y0, y1, x, y;
		struct node *in = up;

		if (up != NULL && (up->type != NODE_ELEMENT || !scrolls(up)))
			continue;
		if (!part_of(p, in, n, true, &x0, &x1) || !part_of(p, in, n,
		    false, &y0, &y1)) {
			if (up == NULL)
				return;
			continue;
		}
		a = way_of(p, in, true);
		b = way_of(p, in, false);
		x = aligned(&a, x0 - dx, x1 - dx, across);
		y = aligned(&b, y0 - dy, y1 - dy, down);
		x = fminf(fmaxf(x, 0), a.most);
		y = fminf(fmaxf(y, 0), b.most);
		if (fabsf(x - a.at) >= 1 || fabsf(y - b.at) >= 1) {
			char so = how;

			/* Only one thing at a time goes smoothly. */
			if (up != NULL && so != 's')
				so = 'i';
			page_go(p, in, x, y, so);
			if (!p->going.on || p->going.n != in) {
				/* It's there, so it's measured there. */
			} else {
				dx += p->going.to_x - a.at;
				dy += p->going.to_y - b.at;
			}
		}
		if (up == NULL)
			return;
	}
}

/* ---- Animations that go along with scrolling ---- */

static bool
named(const char *list, struct span name)
{
	struct span all, one;

	if (list == NULL)
		return false;
	all = (struct span){ list, strlen(list) };
	while (span_next(&all, &one, ','))
		if (one.n == name.n && memcmp(one.s, name.s, one.n) == 0)
			return true;
	return false;
}

static bool
is_aside(struct span s)
{
	return span_is(s, "x") || span_is(s, "inline");
}

/* What scrolls n, or NULL for the page */
static const struct node *
scroller(const struct node *n)
{
	for (n = flat_up(n); n != NULL; n = flat_up(n))
		if (n->type == NODE_ELEMENT && scrolls(n))
			return n;
	return NULL;
}

/* "entry 25%", "cover 0%" or "40%": where that is. v: where the whole begins
 * and ends, and where what's in view completely does */
static float
range_end(const struct style *st, struct span s, const float *v, bool end,
    bool seen)
{
	struct span one;
	float a = v[0], c = v[1];
	struct len l = { .pct = end ? 100 : 0, .word = W_length };

	while (span_next(&s, &one, ' ')) {
		if (span_is(one, "normal") || span_is(one, "cover"))
			continue;
		if (seen && span_is(one, "contain")) {
			a = v[2];
			c = v[3];
		} else if (seen && span_is(one, "entry"))
			c = v[2];
		else if (seen && span_is(one, "exit"))
			a = v[3];
		else if (seen && span_is(one, "entry-crossing"))
			c = v[4];
		else if (seen && span_is(one, "exit-crossing"))
			a = v[5];
		else
			css_length(st, one, &l);
	}
	return a + len_px(l, c - a);
}

float
page_share(struct page *p, const struct node *n, struct span line,
    struct span from, struct span to)
{
	const struct node *in = NULL, *of = n, *k;
	struct span args, one;
	struct way w;
	struct len pad[2] = { { .word = W_length }, { .word = W_length } };
	bool aside = false, seen = false, fixed, same;
	float v[6], a, c, x, y, r[2];
	int i = 0;

	page_items(p);
	if (p->layout == NULL || n->style == NULL || n->box == NULL)
		return NAN;
	if (span_call(line, "scroll", &args)) {
		in = scroller(n);
		while (span_next(&args, &one, ' ')) {
			if (span_is(one, "root"))
				in = NULL;
			else if (span_is(one, "self"))
				in = n;
			else
				aside = aside || is_aside(one);
		}
	} else if (span_call(line, "view", &args)) {
		seen = true;
		while (span_next(&args, &one, ' '))
			if (is_aside(one))
				aside = true;
			else if (i < 2 && css_length(n->style, one, &pad[i]))
				i++;
		if (i == 1)
			pad[1] = pad[0];
	} else {
		/* The one with that name that's around it, or else any */
		for (k = n; k != NULL; k = flat_up(k))
			if (k->style != NULL && (named(k->style->line_name,
			    line) || named(k->style->seen_name, line)))
				break;
		if (k == NULL)
			for (k = p->doc->root; k != NULL; k = node_next(k,
			    NULL))
				if (k->type == NODE_ELEMENT && k->style !=
				    NULL && (named(k->style->line_name, line)
				    || named(k->style->seen_name, line)))
					break;
		if (k == NULL || k->box == NULL)
			return NAN;
		seen = named(k->style->seen_name, line);
		of = k;
		in = seen || !scrolls(k) ? NULL : k;
		if ((seen ? k->style->seen_axis : k->style->line_axis) != NULL)
			aside = is_aside((struct span){ seen ?
			    k->style->seen_axis : k->style->line_axis, strlen(
			    seen ? k->style->seen_axis :
			    k->style->line_axis) });
	}
	if (seen)
		in = scroller(of);
	if (in != NULL && !scrolls(in))
		return NAN;
	w = way_of(p, in, aside);
	if (!seen) {
		if (w.most < 1)
			return NAN;
		v[0] = 0;
		v[1] = w.most;
	} else {
		const struct box *b = of->box;
		const struct style *st = of->style;

		/* Where it would be without moving itself */
		if (!layout_seen(of, &x, &y, &fixed) || (in == NULL && fixed))
			return NAN;
		x -= len_px(st->move_x, b->w);
		y -= len_px(st->move_y, b->h);
		if (!st->slides || !st->turns) {
			x -= len_px(st->also_x, b->w);
			y -= len_px(st->also_y, b->h);
		}
		a = aside ? x : y;
		if (in != NULL) {
			if (!layout_seen(in, &r[0], &r[1], &same))
				return NAN;
			a += w.at - r[!aside] - in->box->border[aside ? LEFT :
			    TOP];
		}
		c = a + (aside ? b->w : b->h);
		a += len_px(pad[1], w.size);
		c -= len_px(pad[0], w.size);
		v[0] = a - w.size;
		v[1] = c;
		v[2] = fminf(c - w.size, a);
		v[3] = fmaxf(c - w.size, a);
		v[4] = c - w.size;
		v[5] = a;
	}
	a = range_end(n->style, from, v, false, seen);
	c = range_end(n->style, to, v, true, seen);
	if (c <= a)
		return w.at < a ? -1 : 1;
	return (w.at - a) / (c - a);
}
