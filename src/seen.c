/* SPDX-License-Identifier: 0BSD */
#include "seen.h"
#include "jsmedia.h"
#include "edit.h"
#include "picture.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* Everything that's drawn gets a number made of all that matters for how it
 * looks, but not of where it is. If that's the same as in the last picture, and
 * the place is too, nothing has to be done. If a part of the page was scrolled,
 * its pixels are moved, and what isn't right then is drawn again. */

enum {
	RECTS = 8,		/* more places than that become one */
	KEPT = 12,		/* parts that were drawn for themselves */
	KEPT_MOST = 48 << 20,	/* bytes of them */
	STYLES = 256,
};

struct rect {
	int x0, y0, x1, y1;
};

struct mark {
	uint64_t key;		/* 0: it can't be seen */
	float x, y;
	struct rect at, clip;	/* in the picture */
	struct rect even;	/* all of this has one color, but for */
	float round;		/* its corners: how large they are */
	bool behind;		/* it shows what's behind it, but changed */
};

struct kept {
	uint64_t key;
	uint32_t *px;
	float x, y, gx, gy;	/* where it was, and its group */
	int w, h;
	unsigned used;
};

struct group {
	uint64_t key;		/* of what's in it, or 0 */
	float x, y;
};

struct seen {
	struct mark *mark, *next;
	int n, room, nnext, room_next;
	struct group *group;	/* this time's */
	int ngroups, groups_room;
	bool *round;			/* which corners have marks already */
	int rounds_room;
	uint64_t *before;	/* the keys of the ones from last time */
	int nbefore, before_room;
	uint64_t all;		/* what matters for the whole page */
	bool good;
	float here[4];		/* the part of the page that matters */
	/* For a reel: what's in the last picture and not in the other one */
	struct rect last[RECTS + 2];
	int nlast;
	unsigned stamp;
	struct kept kept[KEPT];
	unsigned now, began;	/* began: when this picture did */
	/* While it's made: styles that come more than once */
	struct { const struct style *st; uint64_t key; } style[STYLES];
};

static uint64_t odd;		/* for what's never the same */

/* ---- Numbers of things ---- */

static uint64_t
stir(uint64_t h, uint64_t v)
{
	h = (h ^ v) * 11400714819323198485u;
	return h ^ h >> 29;
}

static uint64_t
stir_bytes(uint64_t h, const void *p, size_t n)
{
	const uint8_t *b = p;
	uint64_t v, four[4] = { h, h + 1, h + 2, h + 3 };
	int i;

	/* Four at a time: none of them waits for the one before. */
	if (n >= 64) {
		for (; n >= 32; n -= 32, b += 32)
			for (i = 0; i < 4; i++) {
				memcpy(&v, b + i * 8, 8);
				four[i] = stir(four[i], v);
			}
		for (i = 0; i < 4; i++)
			h = stir(h, four[i]);
	}
	for (; n >= 8; n -= 8, b += 8) {
		memcpy(&v, b, 8);
		h = stir(h, v);
	}
	v = n;
	for (; n > 0; n--)
		v = v << 8 | b[n - 1];
	return stir(h, v);
}

static uint64_t
stir_text(uint64_t h, const char *s)
{
	return s == NULL ? stir(h, 77) : stir_bytes(h, s, strlen(s));
}

static uint64_t
stir_real(uint64_t h, float v)
{
	uint32_t u;

	v += 0;			/* -0 is 0 */
	memcpy(&u, &v, 4);
	return stir(h, u);
}

/* A distance, that may have been worked out in another order */
static uint64_t
stir_far(uint64_t h, float v)
{
	return stir(h, (uint64_t)(int64_t)floorf(fminf(fmaxf(v, -1e12f),
	    1e12f) * 64 + 0.5f));
}

static uint64_t
stir_shadows(uint64_t h, const struct shadows *s)
{
	int i;

	for (i = 0; s != NULL && i < s->n; i++) {
		const struct shadow *k = &s->s[i];

		h = stir_real(stir_real(h, k->x), k->y);
		h = stir_real(stir_real(h, k->blur), k->spread);
		h = stir(h, (uint64_t)k->color << 1 | k->inside);
	}
	return stir(h, s != NULL ? (uint64_t)s->n : 99);
}

static uint64_t
stir_picture(uint64_t h, struct picture *p)
{
	static uint64_t last;

	if (p == NULL)
		return stir(h, 5);
	if (p->frames > 1)
		return stir(h, ++odd);
	if (p->id == 0)
		p->id = ++last;
	return stir(h, p->id);
}

/* All that a style can do to pixels. Until "transform" there are only numbers.
 * How things are turned and so on is in the group. */
static uint64_t
style_key(struct seen *s, const struct sight *q, const struct style *st)
{
	size_t at = (size_t)((uintptr_t)st / 64 % STYLES);
	uint64_t h = 1;
	int i;

	if (s->style[at].st == st)
		return s->style[at].key;
	h = stir_bytes(h, st, offsetof(struct style, transform));
	for (i = 0; i < st->nback + st->nmask; i++) {
		const struct back *k = i < st->nback ? &st->back[i] :
		    &st->mask[i - st->nback];
		struct span v;
		char *url;

		if (k->image == NULL)
			continue;
		h = stir_text(h, k->image);
		h = stir_bytes(h, &k->x, sizeof(k->x) * 4);
		h = stir(h, (uint64_t)k->still << 32 | (uint64_t)k->origin <<
		    24 | (uint64_t)k->clip << 16 | (uint64_t)k->size << 8 |
		    k->repeat);
		v = (struct span){ k->image, strlen(k->image) };
		url = css_url(v);
		if (url != NULL)
			h = stir_picture(h, q->picture(url));
		free(url);
	}
	h = stir_shadows(stir_shadows(h, st->shadow), st->glow);
	h = stir_text(h, st->family);
	h = stir(h, (uintptr_t)st->faces);
	/* What's behind the letters is that of another box. */
	if (st->clip_from != NULL)
		h = stir(h, ++odd);
	s->style[at].st = st;
	s->style[at].key = h;
	return h;
}

/* A field that nobody is typing in, or 0 for one that isn't that simple */
static uint64_t
field_key(struct seen *s, const struct sight *q, struct node *n, uint64_t h)
{
	const struct style *hint = n->looks[LOOK_HINT], *chosen =
	    n->looks[LOOK_CHOSEN];
	enum field_kind kind = field_kind(n);
	const struct field *f;

	if (kind != FIELD_TEXT && kind != FIELD_AREA && kind != FIELD_CHECK &&
	    kind != FIELD_RADIO)
		return 0;
	f = field_get(n);
	h = stir(h, (uint64_t)kind << 4 | (uint64_t)f->checked << 3 |
	    (uint64_t)field_off(n) << 2 | (uint64_t)f->edit.lines << 1 |
	    f->edit.secret);
	h = stir_bytes(h, f->edit.text.p, f->edit.text.p != NULL ?
	    f->edit.text.n : 0);
	h = stir_real(stir(stir(h, f->edit.at), f->edit.from),
	    f->edit.scroll);
	h = stir_text(h, node_attr(n, "placeholder"));
	h = stir(h, hint != NULL ? style_key(s, q, hint) : 1);
	return stir(h, chosen != NULL ? style_key(s, q, chosen) : 1) | 1;
}

static uint64_t
item_key(struct seen *s, const struct sight *q, const struct item *t)
{
	const struct box *b = t->box;
	const struct piece *k = t->piece;
	struct node *n = b->node;
	uint64_t h;
	int i;

	h = style_key(s, q, b->style);
	h = stir(h, t->kind);
	h = stir_real(stir_real(stir_real(h, t->w), t->h), t->opacity);
	switch (t->kind) {
	case ITEM_AREA:
		h = stir(h, (uint64_t)k->first << 1 | k->last);
		/* fallthrough */
	case ITEM_BOX:
		/* One that stays in the window looks different elsewhere. */
		for (i = 0; i < b->style->nback; i++)
			if (b->style->back[i].still && !t->fixed) {
				h = stir_bytes(h, b->padding, sizeof(
				    b->padding));
				h = stir_real(stir_real(h, t->x - q->x), t->y -
				    q->y);
				break;
			}
		if (b->rules != NULL) {
			const struct rules *r;

			for (r = b->rules; r != NULL; r = r->next)
				h = stir_bytes(h, &r->x, sizeof(*r) -
				    offsetof(struct rules, x));
			h = stir_bytes(h, b->padding, sizeof(b->padding));
		}
		if (b->style->bg_clip == W_content_box || b->style->nback > 0)
			h = stir_bytes(h, b->padding, sizeof(b->padding));
		return stir_bytes(h, b->border, sizeof(b->border));
	case ITEM_BAR:
		for (i = 0; i < 2; i++) {
			float r[4] = { 0, 0, 0, 0 };

			layout_bar(b, i, r);
			h = stir_bytes(h, r, sizeof(r));
		}
		return stir(stir_text(h, b->style->bar_color), q->dark);
	case ITEM_MARK:
		if (n != NULL && n->looks[LOOK_MARKER] != NULL)
			h = stir_text(stir(h, style_key(s, q,
			    n->looks[LOOK_MARKER])),
			    n->looks[LOOK_MARKER]->content);
		if (n != NULL && n->tag == TAG_summary)
			h = stir(h, n->parent != NULL && n->parent->open);
		h = stir_bytes(h, b->border, sizeof(b->border));
		h = stir_bytes(h, b->padding, sizeof(b->padding));
		return stir(h, (uint64_t)b->number);
	case ITEM_TEXT:
		h = stir(style_key(s, q, k->box->style), h);
		h = stir_bytes(h, k->box->text + k->start, (size_t)k->len);
		h = stir(stir_real(h, k->base - k->y), k->dots);
		for (i = 0; i < q->nranges; i++) {
			const struct range *g = &q->range[i];

			if (t->text_order < g->a.text || t->text_order >
			    g->b.text)
				continue;
			h = stir(h, t->text_order == g->a.text ? (uint64_t)
			    g->a.at : 0);
			h = stir(h, t->text_order == g->b.text ? (uint64_t)
			    g->b.at : ~(uint64_t)0);
			h = stir(h, g->color);
			if (g->chosen) {
				const struct node *u = k->box->node;

				while (u != NULL && u->type != NODE_ELEMENT)
					u = flat_up(u);
				if (u != NULL && u->looks[LOOK_CHOSEN] != NULL)
					h = stir(stir(h, u->looks[
					    LOOK_CHOSEN]->bg), u->looks[
					    LOOK_CHOSEN]->color);
			}
		}
		return h;
	case ITEM_THING:
		if (n->tag == TAG_video || n->tag == TAG_audio)
			h = stir(h, media_key(n));
		/* What's in a form can change in many ways. */
		else if ((n->tag != TAG_img && n->tag != TAG_svg && (n->tag !=
		    TAG_canvas || n->pic == NULL)) || n->pic_failed || q->focus
		    == n) {
			uint64_t f = q->focus == n ? 0 : field_key(s, q, n, h);

			if (f == 0)
				return stir(h, ++odd);
			h = f;
		}
		h = stir_bytes(h, b->border, sizeof(b->border));
		h = stir_bytes(h, b->padding, sizeof(b->padding));
		return n->pic != NULL ? stir_picture(h, n->pic) : h;
	default:
		return h;
	}
}

/* ---- What's where ---- */

static struct rect
rect_of(float x0, float y0, float x1, float y1)
{
	const float most = 1e6f;

	return (struct rect){ (int)floorf(fminf(fmaxf(x0, -most), most)),
	    (int)floorf(fminf(fmaxf(y0, -most), most)), (int)ceilf(fminf(
	    fmaxf(x1, -most), most)), (int)ceilf(fminf(fmaxf(y1, -most),
	    most)) };
}

static bool
none(struct rect r)
{
	return r.x1 <= r.x0 || r.y1 <= r.y0;
}

static struct rect
both(struct rect a, struct rect b)
{
	a.x0 = a.x0 > b.x0 ? a.x0 : b.x0;
	a.y0 = a.y0 > b.y0 ? a.y0 : b.y0;
	a.x1 = a.x1 < b.x1 ? a.x1 : b.x1;
	a.y1 = a.y1 < b.y1 ? a.y1 : b.y1;
	return a;
}

static struct rect
either(struct rect a, struct rect b)
{
	if (none(a))
		return b;
	if (none(b))
		return a;
	a.x0 = a.x0 < b.x0 ? a.x0 : b.x0;
	a.y0 = a.y0 < b.y0 ? a.y0 : b.y0;
	a.x1 = a.x1 > b.x1 ? a.x1 : b.x1;
	a.y1 = a.y1 > b.y1 ? a.y1 : b.y1;
	return a;
}

static struct rect
moved(struct rect a, int x, int y)
{
	return (struct rect){ a.x0 + x, a.y0 + y, a.x1 + x, a.y1 + y };
}

static bool
within(struct rect a, struct rect b)
{
	return none(a) || (a.x0 >= b.x0 && a.y0 >= b.y0 && a.x1 <= b.x1 &&
	    a.y1 <= b.y1);
}

static int64_t
size_of(struct rect r)
{
	return none(r) ? 0 : (int64_t)(r.x1 - r.x0) * (r.y1 - r.y0);
}

static struct mark *
mark_add(struct seen *s)
{
	if (s->nnext == s->room_next) {
		s->room_next = s->room_next * 2 + 256;
		s->next = xrealloc(s->next, sizeof(*s->next) * (size_t)
		    s->room_next);
	}
	s->next[s->nnext] = (struct mark){ 0 };
	return &s->next[s->nnext++];
}

static uint64_t
round_key(uint64_t h, const struct rounded *o)
{
	const struct box *b = o->box;

	h = stir_bytes(h, b->style->radius, sizeof(b->style->radius));
	h = stir_bytes(h, b->style->radius_down, sizeof(
	    b->style->radius_down));
	h = stir_bytes(h, b->border, sizeof(b->border));
	return stir_real(stir_real(h, b->w), b->h);
}

/* Round corners don't look like what's drawn there, but have to be right when
 * something in them moves. */
static void
marks_round(struct seen *s, const struct sight *q, int id, float x, float y,
    struct rect cut, uint64_t with)
{
	const struct rounded *o;
	int at[4][4], n, i;
	float ox, oy;

	for (; id != 0 && !s->round[id - 1]; id = o->outer) {
		o = &q->l->rounds[id - 1];
		s->round[id - 1] = true;
		ox = with == 0 && o->fixed ? -q->fixed_x : x;
		oy = with == 0 && o->fixed ? -q->fixed_y : y;
		n = paint_corners(o, ox, oy, at);
		for (i = 0; i < n; i++) {
			struct mark *m = mark_add(s);

			m->at = both(cut, (struct rect){ at[i][0], at[i][1],
			    at[i][2], at[i][3] });
			m->clip = cut;
			m->x = o->x + ox;
			m->y = o->y + oy;
			m->key = none(m->at) ? 0 : round_key(stir(with, 40 +
			    (uint64_t)i), o) | 1;
		}
	}
}

/* How a group is turned, seen from (x, y) outside of it */
static uint64_t
turned_key(uint64_t h, const struct bundle *g, float x, float y)
{
	const double *m = g->m;
	double a = (double)g->x, b = (double)g->y, far = m[6] * a + m[7] * b +
	    m[8], u = (double)x, v = (double)y, k[9] = { m[0] - u * m[6], m[1] -
	    v * m[6], m[2] - u * m[7], m[3] - v * m[7], m[0] * a + m[2] * b +
	    m[4] - u * far, m[1] * a + m[3] * b + m[5] - v * far, m[6], m[7],
	    far };
	int i;

	for (i = 0; i < 9; i++)
		h = i == 4 || i == 5 ? stir_far(h, (float)k[i]) : stir(h,
		    (uint64_t)(int64_t)floor(fmin(fmax(k[i], -1e9), 1e9) * (i ==
		    6 || i == 7 ? 1e9 : 1e6) + 0.5));
	return h;
}

/* The number of everything in a group, and of where that is within it. Groups in
 * there get theirs, too. */
static uint64_t
group_key(struct seen *s, const struct sight *q, int item, float out_x,
    float out_y)
{
	const struct layout *l = q->l;
	int id = l->items[item].group - 1, end = paint_shut(l, item), i;
	const struct bundle *g = &l->groups[id];
	uint64_t h = 3, was = odd;

	for (i = item + 1; i < end; i++) {
		const struct item *t = &l->items[i];
		int k = t->round;

		for (; k != 0; k = l->rounds[k - 1].outer) {
			const struct rounded *o = &l->rounds[k - 1];

			h = stir_far(stir_far(round_key(h, o), o->x - g->x),
			    o->y - g->y);
		}
		if (t->kind == ITEM_OPEN) {
			h = stir(h, group_key(s, q, i, g->x, g->y));
			i = paint_shut(l, i);
			continue;
		}
		h = stir(h, item_key(s, q, t));
		h = stir_far(stir_far(h, t->x - g->x), t->y - g->y);
		h = stir_far(stir_far(h, t->clip[0] - g->x), t->clip[1] - g->y);
		h = stir_far(stir_far(h, t->clip[2] - g->x), t->clip[3] - g->y);
	}
	h = stir_text(stir_text(stir_text(h, g->box->style->behind),
	    g->box->style->filter),
	    g->box->style->clip_path);
	h = stir(h, g->box->style->color);
	if (g->box->style->filter != NULL && q->effects != 0)
		h = stir(h, q->effects);
	if (g->box->style->nmask > 0)
		h = stir_text(stir(h, style_key(s, q, g->box->style)),
		    g->box->style->mask_with);
	h = stir_far(stir_far(h, g->w), g->h);
	s->group[id].key = was == odd ? h : 0;
	s->group[id].x = g->x;
	s->group[id].y = g->y;
	/* How it's turned doesn't matter for its own pixels. */
	h = turned_key(h, g, out_x, out_y);
	/* What's in it goes on whole pixels before it's turned. */
	h = stir_far(stir_far(h, g->x - floorf(g->x)), g->y - floorf(g->y));
	for (i = 0; i < 4; i++)
		h = stir_far(h, g->clip[i] - (i & 1 ? g->y : g->x));
	return stir_real(stir(h, (uint64_t)g->mix << 1 | g->flat), g->opacity);
}

/* The items from "from" on. x and y are how far they are from the picture's
 * corner, and cut is what can be seen of the group that they're in. */
static void
marks_make(struct seen *s, const struct sight *q, int from, int to, float x,
    float y, struct rect cut, uint64_t with)
{
	struct layout *l = q->l;
	int i, k;

	for (i = from; i < to; i++) {
		const struct item *t = &l->items[i];
		struct mark *m;
		float r[4] = { 1e9f, 1e9f, -1e9f, -1e9f }, ox, oy, mx, my;
		struct rect c, in;

		if (i % FAR_ITEMS == 0 && from == 0 && paint_far(l, i,
		    s->here)) {
			/* They still have their places in the row. */
			for (k = i + FAR_ITEMS; i < k && i < to; i++) {
				if (l->far[i / FAR_ITEMS].round &&
				    l->items[i].round != 0)
					marks_round(s, q, l->items[i].round, x,
					    y, cut, with);
				mark_add(s);
			}
			i--;
			continue;
		}
		if (t->kind == ITEM_SHUT)
			continue;
		if (q->layer != LAYER_ALL && from == 0 && t->stays != (q->layer
		    == LAYER_TOP)) {
			mark_add(s);
			if (t->kind == ITEM_OPEN)
				i = paint_shut(l, i);
			continue;
		}
		marks_round(s, q, t->round, x, y, cut, with);
		if (t->kind == ITEM_OPEN) {
			const struct bundle *g = &l->groups[t->group - 1];
			const struct style *st = g->box->style;
			int end = paint_shut(l, i);

			ox = g->fixed ? -q->fixed_x : x;
			oy = g->fixed ? -q->fixed_y : y;
			if (with != 0) {
				ox = x;
				oy = y;
			}
			c = both(cut, rect_of(floorf(g->clip[0] + ox + HALF),
			    floorf(g->clip[1] + oy + HALF), floorf(g->clip[2] +
			    ox + HALF), floorf(g->clip[3] + oy + HALF)));
			if (g->flat || g->opacity <= 0.002f || none(c)) {
				i = end;
				/* Its place in the row is taken. */
				mark_add(s);
				continue;
			}
			if (st->filter == NULL && st->clip_path == NULL &&
			    st->nmask == 0 && st->behind == NULL && !g->apart && paint_moved(g, ox, oy, &mx, &my)) {
				/* What's in it is where it seems to be. */
				marks_make(s, q, i + 1, end, mx, my, c, stir(
				    stir_real(with + 1, g->opacity), 9));
				i = end;
				continue;
			}
			m = mark_add(s);
			m->key = stir(group_key(s, q, i, g->x, g->y), with) | 1;
			m->x = g->x + ox;
			m->y = g->y + oy;
			m->clip = c;
			paint_space(l, i, end, r);
			m->at = both(c, rect_of(r[0] + ox - 3, r[1] + oy - 3,
			    r[2] + ox + 3, r[3] + oy + 3));
			if (st->behind != NULL) {
				m->behind = true;
				m->key = stir(m->key, q->below_id) | 1;
				matrix_rect(g->m, g->x, g->y, g->x + g->w,
				    g->y + g->h, r);
				m->at = both(c, rect_of(r[0] + ox - 3, r[1] +
				    oy - 3, r[2] + ox + 3, r[3] + oy + 3));
			}
			if (none(m->at))
				m->key = 0;
			i = end;
			continue;
		}
		m = mark_add(s);
		ox = with == 0 && t->fixed ? -q->fixed_x : x;
		oy = with == 0 && t->fixed ? -q->fixed_y : y;
		m->x = t->x + ox;
		m->y = t->y + oy;
		m->clip = c = both(cut, rect_of(floorf(t->clip[0] + ox + HALF),
		    floorf(t->clip[1] + oy + HALF), floorf(t->clip[2] + ox +
		    HALF), floorf(t->clip[3] + oy + HALF)));
		if (none(c))
			continue;
		paint_space(l, i, i + 1, r);
		mx = 2;
		if (t->box->style->outline_said)
			mx += fmaxf(t->box->style->outline_width +
			    t->box->style->outline_off, 0);
		m->at = both(c, rect_of(r[0] + ox - mx, r[1] + oy - mx, r[2] +
		    ox + mx, r[3] + oy + mx));
		if (none(m->at))
			continue;
		m->key = stir(item_key(s, q, t), with) | 1;
		if (t->kind != ITEM_BOX || t->box->style->nback > 0)
			continue;
		for (k = 0; t->box->style->shadow != NULL && k <
		    t->box->style->shadow->n; k++)
			if (t->box->style->shadow->s[k].inside)
				break;
		if (t->box->style->shadow != NULL && k <
		    t->box->style->shadow->n)
			continue;
		in = rect_of(ceilf(m->x + t->box->border[LEFT] + 0.5f),
		    ceilf(m->y + t->box->border[TOP] + 0.5f), floorf(m->x + t->w
		    - t->box->border[RIGHT] - 0.5f), floorf(m->y + t->h -
		    t->box->border[BOTTOM] - 0.5f));
		m->even = both(c, in);
		for (k = 0; k < 4; k++)
			m->round = fmaxf(m->round, len_px(
			    t->box->style->radius[k], fmaxf(t->w, t->h)));
		if (t->box->style->ovals)
			for (k = 0; k < 4; k++)
				m->round = fmaxf(m->round, len_px(
				    t->box->style->radius_down[k], fmaxf(t->w,
				    t->h)));
	}
}

/* ---- What's different ---- */

struct change {
	struct rect r[RECTS + 1];
	int n;
};

/* This has to be drawn. No two of them have anything in common. */
static void
change_add(struct change *c, struct rect r, struct rect view)
{
	int i, k, a, b;

	r = both(r, view);
	if (none(r))
		return;
again:
	for (i = 0; i < c->n; i++) {
		struct rect all = either(r, c->r[i]);

		/* One that's only a little larger is less work than two. */
		if (!none(both(r, c->r[i])) || size_of(all) < (size_of(r) +
		    size_of(c->r[i])) * 5 / 4 + 2000) {
			r = all;
			c->r[i] = c->r[--c->n];
			goto again;
		}
	}
	c->r[c->n++] = r;
	if (c->n <= RECTS)
		return;
	/* Too many: the two that go together best */
	a = 0;
	b = 1;
	for (i = 0; i < c->n; i++)
		for (k = i + 1; k < c->n; k++)
			if (size_of(either(c->r[i], c->r[k])) - size_of(
			    c->r[i]) - size_of(c->r[k]) < size_of(either(
			    c->r[a], c->r[b])) - size_of(c->r[a]) - size_of(
			    c->r[b])) {
				a = i;
				b = k;
			}
	r = either(c->r[a], c->r[b]);
	c->r[b] = c->r[--c->n];
	c->r[a] = c->r[--c->n];
	goto again;
}

struct move {
	int x, y;
	struct rect in;
};

/* How far it went, if that's whole pixels */
static bool
went(const struct mark *a, const struct mark *b, int *x, int *y)
{
	float dx = b->x - a->x, dy = b->y - a->y;

	if (!(fabsf(dx) < 1e5f && fabsf(dy) < 1e5f))
		return false;
	*x = (int)floorf(dx + HALF);
	*y = (int)floorf(dy + HALF);
	return fabsf(dx - (float)*x) < 0.01f && fabsf(dy - (float)*y) < 0.01f;
}

/* What most of the picture did, if something was scrolled */
static bool
move_find(const struct mark *a, const struct mark *b, int n, struct move *mv,
    struct rect view)
{
	struct { int x, y; int64_t size; struct rect in; } t[8];
	int64_t all = 0;
	int i, k, x, y, many = 0, best = 0;

	for (i = 0; i < n; i++) {
		if (a[i].key != b[i].key || a[i].key == 0 || !went(&a[i], &b[i],
		    &x, &y) || (x == 0 && y == 0))
			continue;
		for (k = 0; k < many && (t[k].x != x || t[k].y != y); k++)
			;
		if (k == COUNT(t))
			continue;
		if (k == many) {
			t[many].x = x;
			t[many].y = y;
			t[many].size = 0;
			t[many++].in = (struct rect){ 0 };
		}
		t[k].size += size_of(both(b[i].at, view));
		t[k].in = either(t[k].in, either(a[i].clip, b[i].clip));
	}
	for (k = 0; k < many; k++) {
		all += t[k].size;
		if (t[k].size > t[best].size)
			best = k;
	}
	/* For something small it's not worth it. */
	if (many == 0 || t[best].size < 10000 || t[best].size < all / 2)
		return false;
	mv->x = t[best].x;
	mv->y = t[best].y;
	mv->in = t[best].in;
	return true;
}

/* The corners of something that's otherwise one color */
static void
corners(struct change *c, const struct mark *m, int x, int y, struct rect in,
    struct rect view)
{
	int r = (int)ceilf(m->round) + 1;
	struct rect e = moved(m->even, x, y);

	if (m->round <= 0)
		return;
	change_add(c, both(in, (struct rect){ e.x0, e.y0, e.x0 + r, e.y0 + r }),
	    view);
	change_add(c, both(in, (struct rect){ e.x1 - r, e.y0, e.x1, e.y0 + r }),
	    view);
	change_add(c, both(in, (struct rect){ e.x0, e.y1 - r, e.x0 + r, e.y1 }),
	    view);
	change_add(c, both(in, (struct rect){ e.x1 - r, e.y1 - r, e.x1, e.y1 }),
	    view);
}

/* One thing that's in both pictures. mv is what was moved, or NULL. */
static void
compare(struct change *c, const struct mark *a, const struct mark *b,
    const struct move *mv, struct rect view)
{
	bool same = a->key == b->key;
	struct rect to, seen_a, seen_b, at_a, at_b;
	int x = 0, y = 0;

	if (a->key == 0 && b->key == 0)
		return;
	at_a = both(a->at, view);
	at_b = both(b->at, view);
	if (same && a->x == b->x && a->y == b->y && memcmp(&a->clip, &b->clip,
	    sizeof(a->clip)) == 0) {
		if (mv == NULL || (none(both(at_a, mv->in))))
			return;
		/* It stayed, but the pixels there didn't. */
		if (within(mv->in, a->even)) {
			corners(c, a, 0, 0, mv->in, view);
			corners(c, a, mv->x, mv->y, mv->in, view);
			return;
		}
	} else if (same && mv != NULL && went(a, b, &x, &y) && x == mv->x && y
	    == mv->y && within(at_a, mv->in) && within(at_b, mv->in)) {
		/* It went along. Was it cut off somewhere else? */
		to = both(mv->in, moved(mv->in, x, y));
		seen_a = both(moved(both(a->clip, mv->in), x, y), to);
		seen_b = both(b->clip, to);
		if ((none(seen_a) && none(seen_b)) || memcmp(&seen_a, &seen_b,
		    sizeof(seen_a)) == 0)
			return;
	}
	change_add(c, at_a, view);
	change_add(c, at_b, view);
	if (mv != NULL && !none(both(at_a, mv->in)))
		change_add(c, both(moved(both(at_a, mv->in), mv->x, mv->y),
		    mv->in), view);
}

static void
extra(struct seen *s, struct rect at, struct rect view, uint64_t key)
{
	struct mark *m = mark_add(s);

	m->at = both(at, view);
	m->clip = view;
	m->key = none(m->at) ? 0 : key | 1;
	m->x = (float)at.x0;
	m->y = (float)at.y0;
}

/* What's drawn on top of the items and below them */
static void
extras(struct seen *s, const struct sight *q, struct rect view)
{
	const struct layout *l = q->l;
	struct rect r = { 0 };
	struct node *in;
	int i;

	if (l->canvas_box != NULL && q->layer != LAYER_TOP) {
		const struct style *st = l->canvas_box->style;
		struct mark *m = mark_add(s);
		bool still = paint_still(st);

		m->key = stir_real(stir_real(style_key(s, q, st), l->w), l->h) |
		    1;
		m->at = m->clip = view;
		if (st->nback == 0)
			m->even = view;
		else if (!still) {
			m->x = -q->x;
			m->y = -q->y;
		}
	}
	extra(s, rect_of(q->caret[0] - 1, q->caret[1] - 1, q->caret[2] > 0 ?
	    q->caret[0] + q->caret[2] + 1 : q->caret[0] - 2, q->caret[1] +
	    q->caret[3] + 1), view, stir(q->caret_color, 1));
	for (in = (struct node *)(uintptr_t)q->focus; in != NULL; in =
	    flat_next(in, q->focus))
		in->in_focus = true;
	for (i = 0; q->focus != NULL && i < l->nitems; i++) {
		const struct item *t = &l->items[i];
		const struct node *n = t->box->node;
		float x = t->x - (t->fixed ? q->fixed_x : q->x), y = t->y - (
		    t->fixed ? q->fixed_y : q->y);

		if (t->group != 0 || (t->kind != ITEM_BOX && t->kind !=
		    ITEM_TEXT) || (q->layer != LAYER_ALL && t->stays !=
		    (q->layer == LAYER_TOP)))
			continue;
		if (n != NULL && n->in_focus && (t->kind == ITEM_TEXT || n ==
		    q->focus))
			r = either(r, rect_of(x - 5, y - 5, x + t->w + 5, y +
			    t->h + 5));
	}
	for (in = (struct node *)(uintptr_t)q->focus; in != NULL; in =
	    flat_next(in, q->focus))
		in->in_focus = false;
	extra(s, r, view, stir((uintptr_t)q->focus, stir_text(r.x1 > 0,
	    q->focus != NULL ? q->focus->name : NULL)));
}

/* ---- Drawing ---- */

static void
rows_copy(struct image *im, const struct image *was, struct rect to, int x,
    int y)
{
	int i;

	for (i = to.y0; i < to.y1 && to.x1 > to.x0; i++)
		memcpy(im->px + (size_t)i * (size_t)im->stride + to.x0, was->px
		    + (size_t)(i - y) * (size_t)was->stride + (to.x0 - x),
		    (size_t)(to.x1 - to.x0) * 4);
}

static struct rect
rect_from(const int *at)
{
	return (struct rect){ at[0], at[1], at[2], at[3] };
}

/* Draw one part of it. The picture begins with the row "top". */
static void
rows_paint(struct image *im, struct sight *s, struct rect r, int top,
    int64_t *next)
{
	struct sight q = *s;
	struct image part = { im->px + (size_t)(r.y0 - top) * (size_t)im->stride
	    + r.x0, r.x1 - r.x0, r.y1 - r.y0, im->stride };
	float x = (float)r.x0, y = (float)r.y0;
	struct places *all = s->places, *here = NULL;
	int i, k;

	q.x += x;
	q.y += y;
	q.fixed_x += x;
	q.fixed_y += y;
	q.caret[0] -= x;
	q.caret[1] -= y;
	for (i = 0; i < 4; i++)
		q.caret_cut[i] -= i & 1 ? y : x;
	if (q.view_h <= 0) {
		q.view_w = (float)im->w;
		q.view_h = (float)im->h;
	}
	if (all != NULL) {
		here = xcalloc(1, sizeof(*here));
		here->there = all->there;
		q.places = here;
	}
	paint(&part, &q);
	if (q.next != 0 && (*next == 0 || q.next < *next))
		*next = q.next;
	for (i = 0; here != NULL && i < here->n && all->n < COUNT(all->p);
	    i++) {
		struct place *p = &here->p[i];

		p->x += r.x0;
		p->y += r.y0;
		for (k = 0; k < 4; k++)
			p->cut[k] += k & 1 ? r.y0 : r.x0;
		/* Part of it may have been drawn before. */
		for (k = 0; k < all->n && all->p[k].node != p->node; k++)
			;
		if (k == all->n)
			all->p[all->n++] = *p;
		else {
			struct rect one = either(rect_from(all->p[k].cut),
			    rect_from(p->cut));

			memcpy(all->p[k].cut, &one, sizeof(one));
		}
	}
	free(here);
}

static uint64_t
page_key(const struct image *im, const struct sight *s, int bar)
{
	uint64_t h = 7;

	h = stir(stir(h, (uint64_t)im->w), (uint64_t)im->h);
	h = stir(h, (uint64_t)s->dark << 2 | (uint64_t)s->clear << 1 | s->bare);
	h = stir(stir_real(h, s->zoom), s->accent);
	return stir(h, (uint64_t)bar);
}

static void
marks_swap(struct seen *k)
{
	struct mark *swap;
	int i;

	swap = k->mark;
	k->mark = k->next;
	k->next = swap;
	i = k->room;
	k->room = k->room_next;
	k->room_next = i;
	k->n = k->nnext;
}

/* For the next time */
static void
groups_keep(struct seen *k)
{
	int i;

	if (k->before_room < k->ngroups) {
		k->before_room = k->ngroups + 16;
		k->before = xrealloc(k->before, sizeof(*k->before) * (size_t)
		    k->before_room);
	}
	k->nbefore = k->ngroups;
	for (i = 0; i < k->ngroups; i++)
		k->before[i] = k->group[i].key;
}

/* What it's made of now. Only what's near "here" counts, as left, top, right
 * and bottom on the page. */
static void
marks_all(struct seen *k, const struct sight *s, struct rect view,
    const float *here)
{
	int i;

	if (k->groups_room < s->l->ngroups) {
		k->groups_room = s->l->ngroups + 16;
		k->group = xrealloc(k->group, sizeof(*k->group) * (size_t)
		    k->groups_room);
	}
	k->ngroups = s->l->ngroups;
	for (i = 0; i < k->ngroups; i++)
		k->group[i] = (struct group){ 0 };
	if (k->rounds_room < s->l->nrounds) {
		k->rounds_room = s->l->nrounds + 16;
		k->round = xrealloc(k->round, (size_t)k->rounds_room);
	}
	if (s->l->nrounds > 0)
		memset(k->round, 0, (size_t)s->l->nrounds);
	memset(k->style, 0, sizeof(k->style));
	k->nnext = 0;
	memcpy(k->here, here, sizeof(k->here));
	if (s->layer == LAYER_TOP)
		k->here[0] = k->here[1] = 3e9f;	/* only what stays */
	extras(k, s, view);
	marks_make(k, s, 0, s->l->nitems, -s->x, -s->y, view, 0);
}

/* What's different in the part that's in view. True if something was moved. */
static bool
differences(const struct seen *k, struct change *c, struct move *mv,
    struct rect view)
{
	bool moves;
	int i, n, m, head, tail;

	c->n = 0;
	n = k->n;
	m = k->nnext;
	/* If something came or went, what's before and after it is
	 * still the same. */
	head = tail = 0;
	if (n == m)
		head = n;
	else {
		while (head < n && head < m && k->mark[head].key ==
		    k->next[head].key)
			head++;
		while (tail < n - head && tail < m - head &&
		    k->mark[n - 1 - tail].key == k->next[m - 1 -
		    tail].key)
			tail++;
	}
	moves = move_find(k->mark, k->next, head, mv, view) || move_find(
	    k->mark + n - tail, k->next + m - tail, tail, mv, view);
	if (moves)
		mv->in = both(mv->in, view);
	for (i = 0; i < head; i++)
		compare(c, &k->mark[i], &k->next[i], moves ? mv :
		    NULL, view);
	for (i = 0; i < tail; i++)
		compare(c, &k->mark[n - 1 - i], &k->next[m - 1 - i],
		    moves ? mv : NULL, view);
	for (i = head; i < n - tail; i++)
		compare(c, &k->mark[i], &(struct mark){ 0 }, moves ?
		    mv : NULL, view);
	for (i = head; i < m - tail; i++)
		compare(c, &(struct mark){ 0 }, &k->next[i], moves ?
		    mv : NULL, view);
	if (moves) {
		struct rect in = mv->in, to = both(in, moved(in, mv->x,
		    mv->y));

		/* What came in at the edges */
		if (none(to))
			change_add(c, in, view);
		else {
			change_add(c, (struct rect){ in.x0, in.y0,
			    in.x1, to.y0 }, view);
			change_add(c, (struct rect){ in.x0, to.y1,
			    in.x1, in.y1 }, view);
			change_add(c, (struct rect){ in.x0, to.y0,
			    to.x0, to.y1 }, view);
			change_add(c, (struct rect){ to.x1, to.y0,
			    in.x1, to.y1 }, view);
		}
	}
	/* What changes what's behind it has to be drawn whole. */
	for (i = 0; i < m; i++) {
		const struct mark *q = &k->next[i];

		if (!q->behind || q->key == 0)
			continue;
		for (n = 0; n < c->n; n++)
			if (!none(both(c->r[n], q->at)) && !within(
			    both(q->at, view), c->r[n]))
				break;
		if (n < c->n) {
			change_add(c, q->at, view);
			i = -1;
		}
	}
	return moves;
}

/* ---- Pictures that are higher than the window ---- */

static uint32_t *
reel_row(const struct reel *r, int y)
{
	return r->px + (size_t)(y % r->rows) * (size_t)r->w;
}

/* These pixels from another reel, where they are y further up */
static void
reel_copy(struct reel *to, const struct reel *was, struct rect r, int x, int y)
{
	int i;

	for (i = r.y0; i < r.y1 && r.x1 > r.x0; i++)
		memcpy(reel_row(to, i) + r.x0, reel_row(was, i - y) + (r.x0 -
		    x), (size_t)(r.x1 - r.x0) * 4);
}

static void
reel_paint(struct reel *to, struct sight *s, struct rect r, int64_t *next)
{
	while (r.y0 < r.y1 && r.x0 < r.x1) {
		/* Up to where the picture begins again */
		int top = r.y0 - r.y0 % to->rows, end = top + to->rows < r.y1 ?
		    top + to->rows : r.y1;
		struct image im = { to->px, to->w, to->rows, to->w };

		rows_paint(&im, s, (struct rect){ r.x0, r.y0, r.x1, end }, top,
		    next);
		r.y0 = end;
	}
}

static int64_t
out_of(struct rect r, int y0, int y1)
{
	return size_of(r) - size_of(both(r, (struct rect){ r.x0, y0, r.x1, y1 }
	    ));
}

bool
seen_reel(struct reel *to, const struct reel *was, struct sight *s,
    struct seen **keep, int y0, int y1, int see0, int see1, int *at)
{
	const int far = 1 << 28;
	struct rect wide = { 0, -far, to->w, far }, view = { 0, y0, to->w, y1 },
	    part = { 0 }, all = { 0 }, r;
	struct seen *k = *keep;
	struct change c = { .n = 0 };
	struct move mv = { 0 };
	bool moves = false, same, mine;
	int64_t next = 0, more;
	uint64_t key;
	int i, a, b;

	y0 = y0 < see0 ? y0 : see0;
	y1 = y1 > see1 ? y1 : see1;
	view.y0 = y0;
	view.y1 = y1;
	if (k == NULL)
		k = *keep = xcalloc(1, sizeof(*k));
	marks_all(k, s, wide, (float[]){ s->x, (float)y0, s->x + (float)to->w,
	    (float)y1 });
	k->began = k->now;
	key = stir(stir_real(page_key(&(struct image){ .w = to->w, .h =
	    to->rows }, s, 0), s->x), (uint64_t)s->view_h);
	same = k->good && was != NULL && was->px != to->px && was->stamp ==
	    k->stamp && k->all == key;
	s->seen = k;
	if (same) {
		r = both(view, (struct rect){ 0, was->y0, to->w, was->y1 });
		if (r.y0 >= r.y1 || r.y0 > see1 || r.y1 < see0)
			same = false;
	}
	if (same) {
		part = r;
		moves = differences(k, &c, &mv, part);
		/* What can't be seen yet is only kept up to date if that's
		 * little work. */
		for (i = 0, more = 0; i < c.n; i++)
			more += out_of(c.r[i], see0, see1);
		if (more > (int64_t)to->w * (see1 - see0) / 8) {
			for (i = 0; i < c.n; i++) {
				if (c.r[i].y1 > see1 && part.y1 > see1)
					part.y1 = c.r[i].y0 > see1 && c.r[i].y0
					    < part.y1 ? c.r[i].y0 : c.r[i].y0 >
					    see1 ? part.y1 : see1;
				if (c.r[i].y0 < see0 && part.y0 < see0)
					part.y0 = c.r[i].y1 < see0 && c.r[i].y1
					    > part.y0 ? c.r[i].y1 : c.r[i].y1 <
					    see0 ? part.y0 : see0;
			}
			y0 = part.y0 < see0 ? part.y0 : see0;
			y1 = part.y1 > see1 ? part.y1 : see1;
			moves = differences(k, &c, &mv, part);
		}
	} else {
		part = (struct rect){ 0, see0, to->w, see0 };
		y0 = see0;
		y1 = see1;
	}
	marks_swap(k);
	k->all = key;
	k->good = true;
	at[0] = at[1] = at[2] = at[3] = 0;
	if (same && c.n == 0 && !moves && y0 == was->y0 && y1 == was->y1) {
		groups_keep(k);
		s->seen = NULL;
		return false;
	}
	if (s->places != NULL)
		s->places->n = 0;
	if (same) {
		/* It has what the one before that one had. */
		mine = to->stamp + 1 == was->stamp && to->y0 < to->y1;
		a = mine ? to->y0 > part.y0 ? to->y0 : part.y0 : part.y1;
		b = mine ? to->y1 < part.y1 ? to->y1 : part.y1 : part.y1;
		if (a >= b)
			a = b = part.y1;
		for (i = 0; i < k->nlast && a < b; i++)
			reel_copy(to, was, both(k->last[i], (struct rect){ 0, a,
			    to->w, b }), 0, 0);
		reel_copy(to, was, (struct rect){ 0, part.y0, to->w, a }, 0, 0);
		reel_copy(to, was, (struct rect){ 0, b, to->w, part.y1 }, 0, 0);
		k->nlast = 0;
		if (moves) {
			r = mv.in;
			reel_copy(to, was, both(r, moved(r, mv.x, mv.y)), mv.x,
			    mv.y);
			all = r;
			k->last[k->nlast++] = r;
		}
		for (i = 0; i < c.n; i++) {
			all = either(all, c.r[i]);
			k->last[k->nlast++] = c.r[i];
		}
	} else
		k->nlast = 0;
	to->y0 = y0;
	to->y1 = y1;
	/* Two further on: nothing of the one before that is in this one. */
	k->stamp += same ? 1 : 2;
	to->stamp = k->stamp;
	for (i = 0; i < c.n; i++)
		reel_paint(to, s, c.r[i], &next);
	reel_paint(to, s, (struct rect){ 0, y0, to->w, part.y0 }, &next);
	reel_paint(to, s, (struct rect){ 0, part.y1, to->w, y1 }, &next);
	if (!same)
		all = (struct rect){ 0, y0, to->w, y1 };
	all = either(all, both((struct rect){ 0, y0, to->w, part.y0 },
	    (struct rect){ 0, see0, to->w, see1 }));
	all = either(all, both((struct rect){ 0, part.y1, to->w, y1 },
	    (struct rect){ 0, see0, to->w, see1 }));
	at[0] = all.x0;
	at[1] = all.y0;
	at[2] = all.x1;
	at[3] = all.y1;
	s->next = next;
	groups_keep(k);
	s->seen = NULL;
	return true;
}

int
seen_where(const struct seen *k, int w, int h, int at[SEEN_RECTS][4])
{
	struct change c = { .n = 0 };
	int i;

	for (i = 0; k != NULL && i < k->n; i++)
		if (k->mark[i].key != 0)
			change_add(&c, k->mark[i].at, (struct rect){ 0, 0, w,
			    h });
	for (i = 0; i < c.n; i++) {
		at[i][0] = c.r[i].x0;
		at[i][1] = c.r[i].y0;
		at[i][2] = c.r[i].x1;
		at[i][3] = c.r[i].y1;
	}
	return c.n;
}

bool
seen_paint(struct image *im, const struct image *was, struct sight *s,
    struct seen **keep, int bar, int *at)
{
	struct rect view = { 0, 0, im->w, im->h }, all = { 0 };
	struct seen *k = *keep;
	struct change c = { .n = 0 };
	struct move mv;
	bool same, moves = false;
	uint64_t key;
	int64_t size = 0, next = 0;
	int i, m;

	at[0] = at[1] = 0;
	at[2] = im->w;
	at[3] = im->h;
	if (s->l == NULL) {
		seen_free(keep);
		paint(im, s);
		return true;
	}
	if (k == NULL)
		k = *keep = xcalloc(1, sizeof(*k));
	marks_all(k, s, view, (float[]){ s->x, s->y, s->x + (float)im->w, s->y +
	    (float)im->h });
	k->began = k->now;
	key = page_key(im, s, bar);
	same = k->good && was != NULL && was->px != im->px && was->w == im->w &&
	    was->h == im->h && k->all == key;
	s->seen = k;
	if (same) {
		moves = differences(k, &c, &mv, view);
		if (bar > 0 && (c.n > 0 || moves))
			change_add(&c, (struct rect){ im->w - bar, 0, im->w,
			    im->h }, view);
		for (i = 0; i < c.n; i++)
			size += size_of(c.r[i]);
		if (size > size_of(view) * 7 / 10)
			same = false;
	}
	marks_swap(k);
	k->all = key;
	k->good = true;
	if (!same)
		paint(im, s);
	else if (c.n > 0 || moves) {
		struct rect part = { 0 };

		/* The largest part is drawn anew anyway. */
		for (i = 1, m = 0; i < c.n; i++)
			if (size_of(c.r[i]) > size_of(c.r[m]))
				m = i;
		if (c.n == 0)
			rows_copy(im, was, view, 0, 0);
		else {
			struct rect r = c.r[m];

			rows_copy(im, was, (struct rect){ 0, 0, im->w, r.y0 },
			    0, 0);
			rows_copy(im, was, (struct rect){ 0, r.y0, r.x0, r.y1 },
			    0, 0);
			rows_copy(im, was, (struct rect){ r.x1, r.y0, im->w,
			    r.y1 }, 0, 0);
			rows_copy(im, was, (struct rect){ 0, r.y1, im->w,
			    im->h }, 0, 0);
		}
		if (moves) {
			part = mv.in;
			rows_copy(im, was, both(part, moved(part, mv.x, mv.y)),
			    mv.x, mv.y);
		}
		if (s->places != NULL)
			s->places->n = 0;
		for (i = 0; i < c.n; i++) {
			rows_paint(im, s, c.r[i], 0, &next);
			part = either(part, c.r[i]);
		}
		s->next = next;
		all = part;
		at[0] = all.x0;
		at[1] = all.y0;
		at[2] = all.x1;
		at[3] = all.y1;
	}
	groups_keep(k);
	s->seen = NULL;
	return !same || c.n > 0 || moves;
}

void
seen_free(struct seen **seen)
{
	struct seen *s = *seen;
	int i;

	if (s == NULL)
		return;
	for (i = 0; i < KEPT; i++)
		free(s->kept[i].px);
	free(s->mark);
	free(s->next);
	free(s->group);
	free(s->round);
	free(s->before);
	free(s);
	*seen = NULL;
}

/* ---- Parts that were drawn for themselves ---- */

bool
seen_whole(const struct seen *s, int group, const float *all)
{
	uint64_t key = s->group[group - 1].key;
	int i;

	if (key == 0 || (all[2] - all[0]) * (all[3] - all[1]) > KEPT_MOST / 16)
		return false;
	for (i = 0; i < s->nbefore; i++)
		if (s->before[i] == key)
			return true;
	return false;
}

uint32_t *
seen_find(struct seen *s, int group, float *x, float *y, int *w, int *h)
{
	const struct group *g = &s->group[group - 1];
	int i;

	for (i = 0; i < KEPT && g->key != 0; i++) {
		struct kept *k = &s->kept[i];
		float dx = g->x - k->gx, dy = g->y - k->gy;

		if (k->key != g->key || k->px == NULL || dx != floorf(dx) || dy
		    != floorf(dy) || k->x + dx > *x || k->y + dy > *y || k->x +
		    dx + (float)k->w < *x + (float)*w || k->y + dy + (float)
		    k->h < *y + (float)*h)
			continue;
		*x = k->x + dx;
		*y = k->y + dy;
		*w = k->w;
		*h = k->h;
		k->used = ++s->now;
		return k->px;
	}
	return NULL;
}

bool
seen_keep(struct seen *s, int group, uint32_t *px, float x, float y, int w,
    int h)
{
	const struct group *g = &s->group[group - 1];
	struct kept *to = NULL, *old;
	size_t size = (size_t)w * (size_t)h * 4, all;
	int i;

	if (g->key == 0 || size > KEPT_MOST / 2)
		return false;
	for (;;) {
		to = old = NULL;
		all = size;
		for (i = 0; i < KEPT; i++) {
			struct kept *k = &s->kept[i];

			if (k->px == NULL) {
				to = k;
				continue;
			}
			all += (size_t)k->w * (size_t)k->h * 4;
			if (old == NULL || k->used < old->used)
				old = k;
		}
		if (to != NULL && all <= KEPT_MOST)
			break;
		/* What this picture needs has to stay until it's done. */
		if (old->used > s->began)
			return false;
		free(old->px);
		old->px = NULL;
	}
	*to = (struct kept){ g->key, px, x, y, g->x, g->y, w, h, ++s->now };
	return true;
}
