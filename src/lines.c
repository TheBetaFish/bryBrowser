/* SPDX-License-Identifier: 0BSD */
/* Text and what's in it, broken into lines */
#include "layoutint.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum bit_kind {
	BIT_WORD, BIT_SPACE, BIT_OPEN, BIT_CLOSE, BIT_BOX, BIT_BREAK,
	BIT_FLOAT, BIT_LATE
};

struct bit {
	enum bit_kind kind;
	struct box *box;
	int start, len;
	float w, x;
	float least;		/* when it's measured */
	bool can;		/* a new line can begin before it */
	bool keep;		/* a space that always counts */
	bool placed;		/* a float that has its place already */
};

struct bits {
	struct bit *v;
	int n, room;
	bool can, space;	/* what the next one comes after */
};

static struct bit *
bit_add(struct bits *t, enum bit_kind kind, struct box *b)
{
	struct bit *r;

	if (t->n == t->room) {
		t->room = t->room > 0 ? t->room * 2 : 64;
		t->v = xrealloc(t->v, sizeof(*t->v) * (size_t)t->room);
	}
	r = &t->v[t->n++];
	memset(r, 0, sizeof(*r));
	r->kind = kind;
	r->box = b;
	return r;
}

static uint32_t
to_upper(uint32_t c)
{
	if (c < 128)
		return c >= 'a' && c <= 'z' ? c - 32 : c;
	if ((c >= 0xe0 && c <= 0xfe && c != 0xf7) ||
	    (c >= 0x3b1 && c <= 0x3c9 && c != 0x3c2) ||
	    (c >= 0x430 && c <= 0x44f))
		return c - 32;
	if (c >= 0x450 && c <= 0x45f)
		return c - 80;
	if ((c >= 0x100 && c <= 0x137) || (c >= 0x14a && c <= 0x177))
		return c & ~1u;
	if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17e))
		return (c & 1) == 0 ? c - 1 : c;
	return c;
}

static uint32_t
to_lower(uint32_t c)
{
	if (c < 128)
		return (uint32_t)lower((int)c);
	if ((c >= 0xc0 && c <= 0xde && c != 0xd7) ||
	    (c >= 0x391 && c <= 0x3a9) || (c >= 0x410 && c <= 0x42f))
		return c + 32;
	if (c >= 0x400 && c <= 0x40f)
		return c + 80;
	if ((c >= 0x100 && c <= 0x137) || (c >= 0x14a && c <= 0x177))
		return c | 1;
	return c;
}

static bool
collapses(const struct style *st)
{
	return st->white_space == W_normal || st->white_space == W_nowrap;
}

/* The text as it's shown: spaces that don't count are gone, and letters are big
 * or small as the style wants. */
static void
text_show(const char *text, size_t len, const struct style *st,
    struct buf *out, int *map)
{
	const char *s = text, *end = s + len;
	bool word = false, one = collapses(st), line = st->white_space ==
	    W_pre_line;
	int column = 0;
	size_t mapped = 0;
	int from = 0;

	buf_add(out, "", 0);
	for (;;) {
		uint32_t c;

		while (map != NULL && mapped < out->n)
			map[mapped++] = from;
		from = (int)(s - text);
		if (s == end)
			break;
		c = utf8_get(&s, end);
		if (c == '\r')
			continue;
		if ((one && (c == '\n' || c == '\t' || c == '\f')) || (line &&
		    c == '\t'))
			c = ' ';
		if (c == ' ' && (one || line) && out->n > 0 &&
		    out->p[out->n - 1] == ' ')
			continue;
		if (c == '\n')
			column = 0;
		else if (c == '\t') {
			int stop = st->tab >= 0 ? (int)st->tab : (int)(-st->tab
			    / (st->font_size * 0.3f) + 0.5f);

			stop = stop > 8 * 4 ? 8 * 4 : stop;
			if (stop > 0)
				do
					buf_char(out, ' ');
				while (++column % stop != 0);
			continue;
		} else
			column++;
		if (st->text_transform == W_uppercase) {
			if (c == 0xdf) {
				buf_str(out, "SS");
				continue;
			}
			c = to_upper(c);
		} else if (st->text_transform == W_lowercase)
			c = to_lower(c);
		else if (st->text_transform == W_capitalize && !word)
			c = to_upper(c);
		word = c > 127 || is_alpha((int)c) || is_digit((int)c) ||
		    c == '\'';
		buf_utf8(out, c);
	}
	if (map != NULL)
		map[mapped] = from;
}

int *
text_map(const struct box *b)
{
	const struct node *n = b->node;
	struct buf out = { 0 };
	int *map;

	if (n == NULL || n->type != NODE_TEXT || n->text == NULL)
		return NULL;
	/* 32 for a tab are the most that one can become. */
	map = xmalloc(sizeof(*map) * (n->text_len * 32 + 1));
	text_show(n->text, n->text_len, b->style, &out, map);
	if (out.n != (size_t)b->text_len || memcmp(out.p, b->text, out.n) !=
	    0) {
		free(map);
		map = NULL;
	}
	buf_free(&out);
	return map;
}

static void
text_ready(struct place *p, struct box *b)
{
	struct buf out = { 0 };

	b->done = true;
	text_show(b->text, (size_t)b->text_len, b->style, &out, NULL);
	b->text = arena_text(p->a, out.p, out.n);
	b->text_len = (int)out.n;
	buf_free(&out);
}

static bool
is_wide(uint32_t c)
{
	return (c >= 0x2e80 && c < 0xa4d0) || (c >= 0xac00 && c < 0xd7a4) ||
	    (c >= 0xf900 && c < 0xfb00) || (c >= 0xff00 && c < 0xff61) ||
	    (c >= 0x20000 && c < 0x40000);
}

static void
bits_text(struct place *p, struct bits *t, struct box *b)
{
	const struct style *st = b->style;
	bool one = collapses(st) || st->white_space == W_pre_line;
	bool wraps = st->white_space != W_nowrap && st->white_space != W_pre;
	const char *s, *end, *from;
	struct bit *r;

	if (!b->done)
		text_ready(p, b);
	s = b->text;
	end = s + b->text_len;
	while (s < end) {
		from = s;
		if (*s == '\n') {
			bit_add(t, BIT_BREAK, b)->start = (int)(s - b->text);
			t->can = t->space = true;
			s++;
			continue;
		}
		if (*s == ' ' && (one || wraps)) {
			s++;
			if (one && t->space)
				continue;
			r = bit_add(t, BIT_SPACE, b);
			r->start = (int)(from - b->text);
			r->len = 1;
			r->keep = !one;
			r->w = font_width(" ", 1, st);
			t->space = one;
			t->can = wraps;
			continue;
		}
		/* A word: up to a space, or where a line may end */
		while (s < end && *s != '\n' && !(*s == ' ' && (one ||
		    wraps))) {
			const char *was = s;
			uint32_t c = utf8_get(&s, end);

			if (!wraps)
				continue;
			if (c == 0x200b || (c == '-' && was > from && s < end &&
			    (is_alpha(was[-1]) || (uint8_t)was[-1] > 127) &&
			    is_alpha(*s)) || c == 0x2014)
				break;
			if (is_wide(c)) {
				if (was > from)
					s = was;
				break;
			}
		}
		r = bit_add(t, BIT_WORD, b);
		r->start = (int)(from - b->text);
		r->len = (int)(s - from);
		r->w = font_width(from, r->len, st);
		r->can = t->can && wraps;
		t->space = false;
		t->can = wraps && s < end && *s != ' ' && *s != '\n';
		if (wraps && s == end && r->len >= 3) {
			const char *e = s - 3;

			if (memcmp(e, "\xe2\x80\x8b", 3) == 0)
				t->can = true;
		}
	}
}

/* Everything in b, one after the other */
static void
bits_make(struct place *p, struct bits *t, struct box *b, float w, float h,
    bool measure)
{
	struct box *k;
	struct bit *r;
	float least, most;

	for (k = b->first; k != NULL; k = k->next) {
		if (k->out) {
			r = bit_add(t, k->style->floating != W_none ?
			    BIT_FLOAT : BIT_LATE, k);
			if (measure && r->kind == BIT_FLOAT) {
				box_measure(p, k, &least, &most);
				r->least = least;
				r->w = most;
			}
			continue;
		}
		switch (k->kind) {
		case BOX_TEXT:
			bits_text(p, t, k);
			break;
		case BOX_BREAK:
			bit_add(t, BIT_BREAK, k);
			t->can = t->space = true;
			break;
		case BOX_INLINE:
			box_edges(k, w);
			r = bit_add(t, BIT_OPEN, k);
			r->w = k->margin[LEFT] + k->border[LEFT] +
			    k->padding[LEFT];
			r->can = t->can;
			t->can = false;
			if (r->w != 0)
				t->space = false;
			bits_make(p, t, k, w, h, measure);
			r = bit_add(t, BIT_CLOSE, k);
			r->w = k->margin[RIGHT] + k->border[RIGHT] +
			    k->padding[RIGHT];
			/* If nothing was in it, the next can still begin. */
			if (t->n >= 2 && t->v[t->n - 2].kind == BIT_OPEN &&
			    t->v[t->n - 2].can)
				t->can = true;
			break;
		default: {
			bool wraps = b->style->white_space != W_nowrap &&
			    b->style->white_space != W_pre;

			if (measure)
				box_measure(p, k, &least, &most);
			else
				box_layout(p, k, w, h, -1, -1, NULL, 0, 0);
			r = bit_add(t, BIT_BOX, k);
			r->w = measure ? most : k->w + k->margin[LEFT] +
			    k->margin[RIGHT];
			r->least = measure ? least : 0;
			r->can = wraps;
			t->can = wraps;
			t->space = false;
			break;
		}
		}
	}
}

/* ---- How high things are ---- */

static float
line_height(const struct style *st)
{
	if (st->line_height.word == W_normal) {
		float up, down, gap;

		font_high(st, &up, &down, &gap);
		return roundf(up + down + gap);
	}
	if (st->line_height.word == W_auto)
		return st->line_height.px * st->font_size;
	return st->line_height.px;
}

static void
text_height(const struct style *st, float *up, float *down)
{
	float h = line_height(st), a, d, gap;

	font_high(st, &a, &d, &gap);
	*up = a + (h - a - d) / 2;
	*down = h - *up;
}

/* How far down a box is moved from the line, with the ones around it */
static float
shift_of(const struct box *k, const struct box *line)
{
	float shift = 0;

	for (; k != line && k != NULL; k = k->parent) {
		const struct style *st = k->style;
		float size = k->parent->style->font_size;

		if (k->kind == BOX_TEXT)
			continue;
		if (st->valign == W_sub)
			shift += size * 0.2f;
		else if (st->valign == W_super)
			shift -= size * 0.36f;
		else if (st->valign == W_length)
			shift -= len_px(st->valign_by, line_height(st));
	}
	return shift;
}

static void
box_height(const struct box *b, const struct box *line, float *up, float *down)
{
	float h = b->h + b->margin[TOP] + b->margin[BOTTOM];
	float shift = shift_of(b, line);

	*up = b->base >= 0 && b->style->overflow_y == W_visible ?
	    b->margin[TOP] + b->base : h;
	if (b->base >= 0 && b->style->overflow_y != W_visible &&
	    b->kind == BOX_THING)
		*up = b->margin[TOP] + b->base;
	if (b->style->valign == W_middle)
		*up = h / 2 + b->parent->style->font_size * 0.28f;
	else if (b->style->valign == W_text_top)
		*up = b->parent->style->font_size * 0.94f;
	else if (b->style->valign == W_text_bottom)
		*up = h - b->parent->style->font_size * 0.3f;
	*up -= shift;
	*down = h - *up;
}

/* ---- Lines ---- */

struct pieces {
	struct piece *v;
	int n, room;
};

static struct piece *
piece_add(struct pieces *q, enum piece_kind kind, struct box *b)
{
	struct piece *r;

	if (q->n == q->room) {
		q->room = q->room > 0 ? q->room * 2 : 32;
		q->v = xrealloc(q->v, sizeof(*q->v) * (size_t)q->room);
	}
	r = &q->v[q->n++];
	memset(r, 0, sizeof(*r));
	r->kind = kind;
	r->box = b;
	return r;
}

static bool
has_area(const struct box *b)
{
	const struct style *s = b->style;

	return css_filled(s) ||
	    b->border[0] + b->border[1] + b->border[2] + b->border[3] > 0 ||
	    s->position != W_static_ || (b->node != NULL && b->node->id !=
	    NULL);
}

struct line {
	struct box *b;
	struct pieces *out;
	struct box *open[64];		/* inline boxes that go on */
	int nopen;
	float left, top;		/* where the lines are in the box */
	bool tight;
};

/* The bits from..to are a line at y. Returns how high it is. */
static float
line_done(struct line *l, struct bit *bits, int from, int to, float y, float x0,
    float x1, float indent, bool last)
{
	const struct style *st = l->b->style;
	struct { struct box *b; float x; bool first; } open[64];
	float up, down, a, d, x = x0 + indent, end = x, base, h, extra = 0,
	    tall = 0;
	int i, k, nopen = 0, spaces = 0, area = l->out->n;
	uint8_t align = last && st->last_align != W_auto ? st->last_align :
	    st->text_align;
	bool pictures = false;

	/* Spaces at the end don't count. */
	for (k = to; k > from && (bits[k - 1].kind == BIT_CLOSE ||
	    bits[k - 1].kind == BIT_SPACE || bits[k - 1].kind == BIT_LATE ||
	    bits[k - 1].kind == BIT_FLOAT); k--)
		if (bits[k - 1].kind == BIT_SPACE && !bits[k - 1].keep) {
			bits[k - 1].w = 0;
			bits[k - 1].len = 0;
		}
	text_height(st, &up, &down);
	for (i = from; i < to && l->tight; i++) {
		if (bits[i].kind == BIT_WORD || (bits[i].kind == BIT_SPACE &&
		    bits[i].len > 0))
			break;
		pictures = pictures || bits[i].kind == BIT_BOX;
	}
	if (l->tight && pictures && i == to)
		up = down = -1e6f;
	for (i = from; i < to; i++) {
		struct bit *r = &bits[i];

		if (r->kind == BIT_FLOAT || r->kind == BIT_LATE)
			continue;
		end += r->w;
		if (r->kind == BIT_SPACE && r->len > 0)
			spaces++;
		if (r->kind == BIT_WORD || r->kind == BIT_SPACE) {
			float shift = shift_of(r->box, l->b);

			text_height(r->box->style, &a, &d);
			up = fmaxf(up, a - shift);
			down = fmaxf(down, d + shift);
		} else if (r->kind == BIT_BOX) {
			if (r->box->style->valign == W_top ||
			    r->box->style->valign == W_bottom) {
				tall = fmaxf(tall, r->box->h +
				    r->box->margin[TOP] +
				    r->box->margin[BOTTOM]);
				continue;
			}
			box_height(r->box, l->b, &a, &d);
			up = fmaxf(up, a);
			down = fmaxf(down, d);
		}
	}
	if (up < -1e5f)
		up = down = 0;
	if (up + down < tall)
		down = tall - up;
	h = up + down;
	base = y + up;
	if (align == W_center)
		x += fmaxf((x1 - end) / 2, 0);
	else if (align == W_right || align == W_end)
		x += fmaxf(x1 - end, 0);
	else if (align == W_justify && (!last ||
	    st->last_align == W_justify) && spaces > 0 && x1 > end)
		extra = (x1 - end) / (float)spaces;
	/* A bit off, so that what's just about in the middle between two always
	 * goes the same way */
	x = roundf(x + 0.005f);

	for (i = 0; i < l->nopen; i++) {
		open[nopen].b = l->open[i];
		open[nopen].x = x;
		open[nopen++].first = false;
	}
	for (i = from; i <= to; i++) {
		struct bit *r = i < to ? &bits[i] : NULL;
		struct piece *q;

		if (r != NULL && r->kind == BIT_OPEN) {
			if (nopen < COUNT(open)) {
				open[nopen].b = r->box;
				open[nopen].x = x + r->box->margin[LEFT];
				open[nopen++].first = true;
			}
			x += r->w;
			continue;
		}
		if (r == NULL || r->kind == BIT_CLOSE) {
			/* The areas that end here, or go on in the next line */
			for (k = nopen - 1; k >= 0; k--) {
				struct box *b = open[k].b;
				float right = r != NULL ? x + r->w -
				    b->margin[RIGHT] : x, s, top, high;

				if (r != NULL && b != r->box)
					break;
				s = b->style->font_size;
				top = base + shift_of(b, l->b) - s * 0.94f -
				    b->padding[TOP] - b->border[TOP];
				high = s * 1.24f + box_extra_h(b);
				if (has_area(b) && (right > open[k].x)) {
					struct piece t;
					int at = l->out->n;

					q = piece_add(l->out, PIECE_AREA, b);
					q->x = l->left + open[k].x;
					q->y = l->top + top;
					q->w = right - open[k].x;
					q->h = high;
					q->first = open[k].first;
					q->last = r != NULL;
					/* Below the text of this line, and
					 * below the areas inside of it */
					t = *q;
					memmove(l->out->v + area + 1,
					    l->out->v + area, sizeof(t) *
					    (size_t)(at - area));
					l->out->v[area] = t;
				}
				if (b->from == NULL) {
					b->from = l->b;
					b->x = l->left + open[k].x;
					b->y = l->top + top;
					b->w = right - open[k].x;
					b->h = high;
				} else {
					float x2 = fmaxf(b->x + b->w, l->left +
					    right);

					b->x = fminf(b->x, l->left +
					    open[k].x);
					b->w = x2 - b->x;
					b->h = l->top + top + high - b->y;
				}
				if (r != NULL) {
					nopen = k;
					break;
				}
			}
			if (r == NULL)
				break;
			x += r->w;
			continue;
		}
		if (r->kind == BIT_FLOAT || r->kind == BIT_LATE) {
			piece_add(l->out, PIECE_BOX, r->box);
			if (r->kind == BIT_LATE)
				continue;
			continue;
		}
		if (r->kind == BIT_BOX) {
			struct box *b = r->box;

			if (b->style->valign == W_top)
				a = up;
			else if (b->style->valign == W_bottom)
				a = b->h + b->margin[TOP] + b->margin[BOTTOM] -
				    down;
			else
				box_height(b, l->b, &a, &d);
			b->from = l->b;
			b->x = l->left + x + b->margin[LEFT];
			b->y = l->top + base - a + b->margin[TOP];
			piece_add(l->out, PIECE_BOX, b);
			x += r->w;
			continue;
		}
		if (r->kind == BIT_BREAK) {
			q = piece_add(l->out, PIECE_BREAK, r->box);
			q->start = r->start;
			q->x = l->left + x;
			q->y = l->top + y;
			q->h = h;
			q->base = l->top + base + (r->box->kind == BOX_TEXT ?
			    shift_of(r->box, l->b) : 0);
			continue;
		}
		if (r->len == 0)
			continue;
		q = l->out->n > 0 ? &l->out->v[l->out->n - 1] : NULL;
		if (i > from && q != NULL && l->out->n > area && q->kind ==
		    PIECE_TEXT && q->box == r->box && q->start + q->len ==
		    r->start && extra == 0) {
			q->len += r->len;
			q->w += r->w;
		} else {
			q = piece_add(l->out, PIECE_TEXT, r->box);
			q->start = r->start;
			q->len = r->len;
			q->x = l->left + x;
			q->y = l->top + y;
			q->w = r->w + (r->kind == BIT_SPACE ? extra : 0);
			q->h = h;
			q->base = l->top + base + shift_of(r->box, l->b);
		}
		x += r->w + (r->kind == BIT_SPACE ? extra : 0);
	}
	if (l->b->base_first < 0)
		l->b->base_first = l->top + base;
	l->b->base = l->top + base;
	/* What's still open, for the next line */
	for (i = from; i < to; i++)
		if (bits[i].kind == BIT_OPEN && l->nopen < COUNT(l->open))
			l->open[l->nopen++] = bits[i].box;
		else if (bits[i].kind == BIT_CLOSE)
			for (k = l->nopen - 1; k >= 0; k--)
				if (l->open[k] == bits[i].box) {
					l->nopen = k;
					break;
				}
	return h;
}

/* A word that's too long for a line: as much of it as fits */
static int
split_at(const struct bit *r, float room)
{
	const char *s = r->box->text + r->start, *end = s + r->len, *p = s;
	float w = 0;

	while (p < end) {
		const char *was = p;

		utf8_get(&p, end);
		w += font_width(was, (int)(p - was), r->box->style);
		if (w > room && was > s)
			return (int)(was - s);
	}
	return r->len;
}

/* How many lines it takes if they're that wide, without floats and the like.
 * words: in the last one */
static int
lines_count(const struct bits *t, float wide, float indent, int *words)
{
	float at = indent;
	int i, j, n = 1, in = 0;
	bool has = false;

	for (i = 0; i < t->n; i = j) {
		const struct bit *r = &t->v[i];
		float w = 0;

		j = i + 1;
		if (r->kind == BIT_SPACE) {
			at += has ? r->w : 0;
			continue;
		}
		for (j = i; j < t->n && (j == i || !t->v[j].can) &&
		    t->v[j].kind != BIT_SPACE; j++)
			w += t->v[j].w;
		if (has && r->can && at + w > wide + 0.01f) {
			n++;
			at = 0;
			in = 0;
		}
		at += w;
		in++;
		has = true;
	}
	*words = in;
	return n;
}

/* text-wrap: balance, or pretty: how wide the lines should be so that they
 * look even, or so that there's no word alone in the last one */
static float
narrow(const struct bits *t, const struct style *st, float w)
{
	float lo = 0, hi = w, indent = len_px(st->indent, w);
	int i, n, words;

	if (st->wrap_style != W_balance && st->wrap_style != W_pretty)
		return w;
	for (i = 0; i < t->n; i++)
		if (t->v[i].kind == BIT_BREAK || t->v[i].kind == BIT_FLOAT)
			return w;
	n = lines_count(t, w, indent, &words);
	if (n < 2 || (st->wrap_style == W_balance && n > 10))
		return w;
	if (st->wrap_style == W_pretty) {
		for (i = 1; words < 2 && i < 12; i++) {
			float less = w * (1 - 0.02f * (float)i);

			if (lines_count(t, less, indent, &words) != n)
				break;
			if (words > 1)
				return less;
		}
		return w;
	}
	while (hi - lo > 1) {
		float mid = (lo + hi) / 2;

		if (lines_count(t, mid, indent, &words) <= n)
			hi = mid;
		else
			lo = mid;
	}
	return ceilf(hi);
}

/* text-overflow: ellipsis. Text past the end becomes three dots. */
static void
dots_add(struct pieces *out, float end)
{
	int i;

	for (i = out->n - 1; i >= 0; i--) {
		struct piece *q = &out->v[i];
		struct bit all;
		float dots;

		if (q->kind != PIECE_TEXT || q->len == 0)
			continue;
		dots = font_width("\xe2\x80\xa6", 3, q->box->style);
		if (q->x + q->w + dots > end) {
			all = (struct bit){ .box = q->box, .start = q->start,
			    .len = q->len };
			q->len = split_at(&all, fmaxf(end - dots - q->x, 1));
			q->w = font_width(q->box->text + q->start, q->len,
			    q->box->style);
		}
		q->w += dots;
		q->dots = true;
		return;
	}
}

static void
cut_off(struct pieces *out, float end)
{
	bool cut = false;
	float y = 0;
	int i;

	for (i = 0; i < out->n; i++) {
		struct piece *q = &out->v[i];
		const struct style *st = q->box->style;
		float dots;
		struct bit all;

		if (q->kind != PIECE_TEXT)
			continue;
		if (cut && q->y == y) {
			q->len = 0;
			q->w = 0;
			continue;
		}
		if (q->x + q->w <= end + 0.5f)
			continue;
		dots = font_width("\xe2\x80\xa6", 3, st);
		all = (struct bit){ .box = q->box, .start = q->start,
		    .len = q->len };
		q->len = q->x + dots >= end ? 0 : split_at(&all, end - dots -
		    q->x);
		q->w = font_width(q->box->text + q->start, q->len, st) + dots;
		q->dots = true;
		cut = true;
		y = q->y;
	}
}

float
lines_layout(struct place *p, struct box *b, float w, struct flow *flow,
    float x, float y)
{
	struct bits t = { .space = true };
	struct pieces out = { 0 };
	struct line l = { .b = b, .out = &out };
	struct box *waiting[32];
	const struct style *st = b->style;
	const struct box *from = b;
	float at = 0, usual, up, down, wide, h;
	int i = 0, k, nwaiting = 0, done = 0;
	bool first = true;

	l.tight = p->tight;
	l.left = b->border[LEFT] + b->padding[LEFT];
	l.top = b->border[TOP] + b->padding[TOP];
	/* Lines next to blocks are in a box that no element stands for. What's
	 * in them is as high as a part of the element's. */
	while (from->made_up && !from->styled && from->kind == BOX_BLOCK &&
	    from->want_h < 0 && from->parent != NULL && from->parent->kind ==
	    BOX_BLOCK)
		from = from->parent;
	h = from->want_h >= 0 ? from->want_h - box_extra_h(from) : -1;
	bits_make(p, &t, b, w, h, false);
	for (k = 0; k < t.n; k++)
		if (t.v[k].kind == BIT_OPEN) {
			t.v[k].box->from = NULL;
			t.v[k].box->w = t.v[k].box->h = 0;
		}
	text_height(st, &up, &down);
	usual = fmaxf(up + down, 1);
	wide = narrow(&t, st, w);
	while (i < t.n) {
		float x0, x1, here, indent, room;
		bool has = false, ended = false, any = false;
		int from = i;
		enum word clear = W_none;

again:
		x0 = x;
		x1 = x + w;
		flow_space(flow, y + at, usual, &x0, &x1);
		x0 -= x;
		x1 -= x;
		room = x1;
		if (wide < w)
			x1 = fminf(x1, x0 + wide);
		indent = first ? len_px(st->indent, w) : 0;
		here = x0 + indent;
		while (i < t.n && !ended) {
			struct bit *r = &t.v[i];
			float wide = 0;
			int j;

			if (r->kind == BIT_FLOAT) {
				float fx, fy, a = x, c = x + w, full;

				if (r->placed) {	/* before "again" */
					i++;
					continue;
				}
				r->placed = true;
				box_edges(r->box, w);
				full = r->box->margin[LEFT] +
				    r->box->margin[RIGHT];
				if (has) {
					float least, most;

					box_measure(p, r->box, &least, &most);
					full = fmaxf(full, fminf(most, w));
					if (len_is(r->box->style->width))
						full = box_size_w(r->box,
						    r->box->style->width, w);
				}
				i++;
				if (has && full > x1 - here &&
				    nwaiting < COUNT(waiting)) {
					waiting[nwaiting++] = r->box;
					continue;
				}
				flow_float(p, flow, r->box, w, h, x, x + w, y +
				    at, &fx, &fy);
				r->box->from = b;
				r->box->x = l.left + fx - x;
				r->box->y = l.top + fy - y;
				flow_space(flow, y + at, usual, &a, &c);
				here += a - x - x0;
				x0 = a - x;
				room = x1 = c - x;
				continue;
			}
			if (r->kind == BIT_LATE) {
				box_late(p, r->box, b, l.left +
				    (r->box->style->inline_level ? here : x0),
				    l.top + at + (r->box->style->inline_level ||
				    !has ? 0 : usual));
				i++;
				continue;
			}
			if (r->kind == BIT_BREAK) {
				if (r->box->kind == BOX_BREAK)
					clear = r->box->style->clear;
				i++;
				ended = any = true;
				break;
			}
			if (r->kind == BIT_SPACE) {
				if (has || r->keep)
					here += r->w;
				else {
					r->w = 0;
					r->len = 0;
				}
				has = has || r->keep;
				i++;
				continue;
			}
			/* All that can't be torn apart */
			for (j = i; j < t.n && (j == i || !t.v[j].can) &&
			    (t.v[j].kind == BIT_WORD || t.v[j].kind ==
			    BIT_OPEN || t.v[j].kind == BIT_CLOSE ||
			    t.v[j].kind == BIT_BOX); j++)
				wide += t.v[j].w;
			if (here + wide > x1 + 0.01f && has && r->can)
				break;
			if (here + wide > x1 + 0.01f && !has) {
				float next = flow_below(flow, y + at) - y;

				if (room - x0 < w - 0.01f && next > at) {
					at = next;
					i = from;
					goto again;
				}
			}
			if (here + wide > x1 + 0.01f)
				for (k = i; k < j; k++) {
					struct bit *s = &t.v[k];
					const struct style *o = s->box->style;
					float room = x1 - here;
					int m, n;

					for (m = i; m < k; m++)
						room -= t.v[m].w;
					if (s->kind != BIT_WORD || s->w <=
					    room || (o->overflow_wrap ==
					    W_normal && o->word_break !=
					    W_break_all && o->word_break !=
					    W_break_word) || o->white_space ==
					    W_nowrap || o->white_space == W_pre)
						continue;
					n = split_at(s, room);
					if (n >= s->len)
						continue;
					bit_add(&t, BIT_WORD, s->box);
					memmove(&t.v[k + 1], &t.v[k],
					    sizeof(*t.v) * (size_t)(t.n - 1 -
					    k));
					s = &t.v[k];
					s[1].start += n;
					s[1].len -= n;
					s[1].can = true;
					s->len = n;
					s->w = font_width(s->box->text +
					    s->start, n, o);
					s[1].w = font_width(s->box->text +
					    s[1].start, s[1].len, o);
					j = k + 1;
					break;
				}
			for (; i < j; i++) {
				here += t.v[i].w;
				if (t.v[i].kind == BIT_WORD || t.v[i].kind ==
				    BIT_BOX || t.v[i].w != 0)
					has = true;
			}
		}
		any = any || has;
		if (any)
			at += line_done(&l, t.v, from, i, at, x0, room, indent,
			    ended || i == t.n);
		if (any && st->clamp > 0 && ++done == st->clamp) {
			/* There's no more to see. */
			for (k = i; k < t.n && (t.v[k].kind != BIT_WORD &&
			    t.v[k].kind != BIT_BOX); k++)
				;
			if (k < t.n)
				dots_add(&out, l.left + room);
			break;
		}
		if (any)
			;
		else {
			/* Nothing to see, but there may be floats. */
			for (k = from; k < i; k++)
				if (t.v[k].kind == BIT_FLOAT || t.v[k].kind ==
				    BIT_LATE)
					piece_add(&out, PIECE_BOX, t.v[k].box);
				else if (t.v[k].kind == BIT_OPEN &&
				    t.v[k].box->from == NULL) {
					t.v[k].box->from = b;
					t.v[k].box->x = l.left + x0;
					t.v[k].box->y = l.top + at;
				}
		}
		if (any)
			first = false;
		for (k = 0; k < nwaiting; k++) {
			float fx, fy;

			flow_float(p, flow, waiting[k], w, h, x, x + w, y +
			    at, &fx, &fy);
			waiting[k]->from = b;
			waiting[k]->x = l.left + fx - x;
			waiting[k]->y = l.top + fy - y;
		}
		nwaiting = 0;
		if (clear != W_none)
			at = flow_clear(flow, clear, y + at) - y;
	}
	if (st->text_overflow == W_ellipsis && st->overflow_x != W_visible)
		cut_off(&out, l.left + w);
	b->pieces = arena_get(p->a, sizeof(*out.v) * (size_t)out.n);
	if (out.n > 0)
		memcpy(b->pieces, out.v, sizeof(*out.v) * (size_t)out.n);
	b->npieces = out.n;
	free(out.v);
	free(t.v);
	return at;
}

void
lines_measure(struct place *p, struct box *b, float *least, float *most)
{
	struct bits t = { .space = true };
	float word = 0, line = 0, space = 0, floats = 0;
	int i;

	bits_make(p, &t, b, 0, -1, true);
	*least = *most = 0;
	for (i = 0; i < t.n; i++) {
		struct bit *r = &t.v[i];
		bool splits = r->kind == BIT_WORD && (r->box->style->
		    overflow_wrap == W_anywhere || r->box->style->word_break ==
		    W_break_all || r->box->style->word_break == W_break_word);

		if (r->kind == BIT_LATE)
			continue;
		if (r->kind == BIT_FLOAT) {
			*least = fmaxf(*least, r->least);
			floats += r->w;
			*most = fmaxf(*most, line + floats);
			continue;
		}
		if (r->kind == BIT_BREAK) {
			word = line = space = 0;
			continue;
		}
		if (r->can || (r->kind == BIT_SPACE && r->box->style->
		    white_space != W_nowrap))
			word = 0;
		if (r->kind == BIT_SPACE) {
			space = r->w;
			if (r->keep)
				line += r->w;
			else if (word > 0)
				word += r->w;
			if (!r->keep && line > 0)
				line += r->w;
			continue;
		}
		(void)space;
		word += r->kind == BIT_BOX ? r->least : splits ?
		    fminf(r->w, r->box->style->font_size) : r->w;
		line += r->w;
		*least = fmaxf(*least, word);
		*most = fmaxf(*most, line + floats);
	}
	*least = fmaxf(*least, 0);
	*most = fmaxf(*most, *least);
	free(t.v);
}
