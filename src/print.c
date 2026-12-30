/* SPDX-License-Identifier: 0BSD */
#include "print.h"
#include "font.h"
#include "paint.h"
#include "pdf.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { DENSE = 300, PAGES_MOST = 1000 };	/* dots per inch */
static const float edge = 28.8f;		/* that stays white, in points */
static const float dense = DENSE / 72.0f;	/* dots in a point */

/* What was before */
static struct {
	float wide, w, h, zoom, bar, x, y;
	bool barred, dark;
} was;

void
print_begin(struct page *p, const struct paper *paper)
{
	was.wide = p->wide;
	was.w = p->w;
	was.h = p->h;
	was.zoom = p->zoom;
	was.bar = p->bar;
	was.barred = p->barred;
	was.x = p->x;
	was.y = p->y;
	was.dark = about.dark;
	about.dark = false;
	about.print = true;
	p->bar = 0;
	p->barred = false;
	p->x = p->y = 0;
	p->wide = p->w = floorf((paper->w - 2 * edge) * dense);
	p->h = floorf((paper->h - 2 * edge) * dense);
	p->zoom = DENSE / 96.0f;
	p->need_style = true;
	page_flush(p, true);
	/* Something doesn't fit: all of it gets smaller. */
	if (p->layout != NULL && p->layout->w > p->w * 1.01f) {
		p->zoom *= fmaxf(p->w / p->layout->w, 0.4f);
		p->need_style = true;
		page_flush(p, true);
	}
}

void
print_end(struct page *p)
{
	p->wide = was.wide;
	p->w = was.w;
	p->h = was.h;
	p->zoom = was.zoom;
	p->bar = was.bar;
	p->barred = was.barred;
	about.dark = was.dark;
	about.print = false;
	p->need_style = true;
	page_flush(p, true);
	page_scroll(p, was.x, was.y);
	p->need_draw = true;
}

/* ---- Where one page ends ---- */

struct atom {			/* that stays in one piece */
	float y0, y1;
	bool line;		/* of text: the others count less */
};

struct atoms {
	struct atom *a;
	int n, room;
	float *cut;		/* where a new page has to begin */
	int ncut, cut_room;
};

static void
atom(struct atoms *s, float y0, float y1, bool line)
{
	if (s->n == s->room) {
		s->room = s->room * 2 + 256;
		s->a = xrealloc(s->a, sizeof(*s->a) * (size_t)s->room);
	}
	s->a[s->n++] = (struct atom){ y0, y1, line };
}

static void
must(struct atoms *s, float y)
{
	if (s->ncut == s->cut_room) {
		s->cut_room = s->cut_room * 2 + 64;
		s->cut = xrealloc(s->cut, sizeof(*s->cut) *
		    (size_t)s->cut_room);
	}
	s->cut[s->ncut++] = y;
}

static bool
new_page(enum word w)
{
	return w == W_always || w == W_all || w == W_page || w == W_left || w == W_right ||
	    w == W_recto || w == W_verso;
}

static void
atoms_of(const struct page *p, struct atoms *s)
{
	const struct layout *l = p->layout;
	const struct node *n;
	float x, y;
	int i;

	for (i = 0; i < l->nitems; i++) {
		const struct item *t = &l->items[i];

		if (!t->fixed && t->group == 0 && (t->kind == ITEM_TEXT ||
		    t->kind == ITEM_THING))
			atom(s, t->y, t->y + t->h, t->kind == ITEM_TEXT);
	}
	for (i = 0; i < l->ngroups; i++)
		if (!l->groups[i].fixed)
			atom(s, l->groups[i].clip[1], l->groups[i].clip[3],
			    false);
	for (n = p->doc->root; n != NULL; n = node_next(n, NULL)) {
		const struct style *st = n->style;

		if (n->type != NODE_ELEMENT || n->box == NULL || st == NULL ||
		    !layout_where(n, &x, &y))
			continue;
		if (new_page(st->break_before))
			must(s, y);
		if (new_page(st->break_after))
			must(s, y + n->box->h);
		if (st->break_inside == W_avoid || st->break_inside ==
		    W_avoid_page || st->display == W_table_row || n->tag ==
		    TAG_figure)
			atom(s, y, y + n->box->h, false);
		/* Not a heading alone at the end */
		if ((n->tag >= TAG_h1 && n->tag <= TAG_h6) || st->break_after ==
		    W_avoid)
			atom(s, y, y + n->box->h + st->font_size * 3, false);
	}
}

static float
cut_at(const struct atoms *s, float top, float high, float all)
{
	float cut = top + high, y, best = top + high;
	int i, round;
	bool again;

	for (i = 0; i < s->ncut; i++)
		if (s->cut[i] > top + 1 && s->cut[i] < best)
			best = s->cut[i];
	if (best < top + high || all <= top + high)
		return fminf(ceilf(fminf(best, all)), top + high);
	/* With everything first, and then only between lines */
	for (round = 0; round < 2; round++) {
		cut = top + high;
		do {
			again = false;
			for (y = cut, i = 0; i < s->n; i++)
				if (s->a[i].y0 < cut - 0.5f && s->a[i].y1 >
				    cut + 0.5f && s->a[i].y1 - s->a[i].y0 <
				    high * 0.9f && (round == 0 || s->a[i].line)
				    && s->a[i].y0 < y) {
					y = s->a[i].y0;
					again = true;
				}
			cut = y;
		} while (again && cut > top + high * 0.3f);
		if (cut > top + high * 0.3f)
			return floorf(cut);
	}
	return top + high;
}

/* ---- The text ---- */

/* From inside of what's turned or moved to the page */
static void
out_of(const struct layout *l, int group, float *x, float *y)
{
	int i;

	for (i = 0; group != 0 && i < 100; group = l->groups[group - 1].outer,
	    i++) {
		const float *m = l->groups[group - 1].m;
		float a = *x, b = *y;

		*x = m[0] * a + m[2] * b + m[4];
		*y = m[1] * a + m[3] * b + m[5];
	}
}

/* A link, but not to a place on this page */
static char *
link_of(const struct page *p, const struct node *n)
{
	char *url = NULL;

	for (; n != NULL && url == NULL; n = n->parent)
		if (n->tag == TAG_a)
			url = page_link(p, n);
	if (url != NULL && !starts(url, "http:") && !starts(url, "https:") &&
	    !starts(url, "mailto:")) {
		free(url);
		url = NULL;
	}
	return url;
}

static void
words(struct pdf *f, const struct page *p, float top, float end)
{
	const struct layout *l = p->layout;
	int i;

	for (i = 0; i < l->nitems; i++) {
		const struct item *t = &l->items[i];
		const struct piece *q = t->piece;
		const struct style *st;
		const char *s, *stop, *a, *z;
		float x, y, w, at, k = 1 / dense;
		char *url;

		if ((t->kind != ITEM_TEXT && t->kind != ITEM_THING) ||
		    (t->fixed && top > 0) || t->opacity < 0.02f)
			continue;
		x = t->x;
		y = t->kind == ITEM_TEXT ? q->base + t->y - q->y : t->y + t->h;
		if (t->group == 0 && (y < t->clip[1] || t->y > t->clip[3] || x >
		    t->clip[2] || x + t->w < t->clip[0]))
			continue;
		out_of(l, t->group, &x, &y);
		if (y <= top || y > end || x > p->w || x < -p->w)
			continue;
		if ((url = link_of(p, t->box->node)) != NULL) {
			pdf_link(f, edge + x * k, edge + (y - (t->kind ==
			    ITEM_TEXT ? t->piece->base - t->piece->y : t->h) -
			    top) * k, t->w * k, t->h * k, url);
			free(url);
		}
		if (t->kind != ITEM_TEXT)
			continue;
		/* Word by word, so that each is where it's seen */
		st = q->box->style;
		s = q->box->text + q->start;
		stop = s + q->len;
		for (a = s; a < stop; a = z) {
			for (z = a; z < stop && *z != ' '; z++)
				;
			while (z < stop && *z == ' ')
				z++;
			at = font_width(s, (int)(a - s), st);
			w = font_width(a, (int)(z - a), st);
			pdf_text(f, edge + (x + at) * k, edge + (y - top) * k,
			    w * k, st->font_size * k, a, (size_t)(z - a));
		}
		/* A line's last word and the next one's first are two. */
		if (t->w > 0 && q->len > 0 && stop[-1] != ' ')
			pdf_text(f, edge + (x + t->w) * k, edge + (y - top) *
			    k, 0.01f, st->font_size * k, " ", 1);
	}
}

int
print_do(struct page *p, const struct paper *paper, void (*say)(const void *,
    size_t))
{
	struct atoms s = { 0 };
	struct buf out = { 0 };
	struct pdf *f = pdf_new(&out, paper->w, paper->h);
	int w = (int)p->w, h = (int)p->h, n = 0;
	uint32_t *px = xmalloc(sizeof(*px) * (size_t)w * (size_t)h);
	float top = 0, end, all;

	page_flush(p, true);
	if (p->layout != NULL) {
		atoms_of(p, &s);
		all = p->layout->h;
		do {
			struct sight sight = page_sight(p);
			struct image im = { px, w, h, w };

			end = cut_at(&s, top, (float)h, all);
			if (end <= top)
				end = top + (float)h;
			im.h = (int)fminf(end - top, (float)h);
			im.h = im.h < 1 ? 1 : im.h;
			/* What's fixed is only on the first one. */
			sight.x = sight.fixed_x = 0;
			sight.y = sight.fixed_y = top;
			sight.focus = NULL;
			sight.dark = false;
			sight.bare = !paper->backs;
			paint(&im, &sight);
			pdf_page(f);
			pdf_picture(f, &im, edge, edge, dense);
			words(f, p, top, end);
			say(out.p, out.n);
			out.n = 0;
			top = end;
		} while (++n < PAGES_MOST && top < all - 1);
	} else
		pdf_page(f);
	pdf_end(f, p->title != NULL && *p->title != '\0' ? p->title : p->url !=
	    NULL ? p->url : "");
	say(out.p, out.n);
	buf_free(&out);
	free(s.a);
	free(s.cut);
	free(px);
	return n;
}
