/* SPDX-License-Identifier: 0BSD */
/* AVIF pictures: one or more of AV1, and what belongs to them, in a file made
 * of boxes. From the specifications of AVIF and of what HEIF is about. Those
 * that move are films. */
#include "box.h"
#include "film.h"
#include "picture.h"

#include <stdlib.h>

#define NAME(a, b, c, d) ((uint32_t)(a) << 24 | (b) << 16 | (c) << 8 | (d))

enum { THINGS_MOST = 4096, TILES_MOST = 1024, PROPS_MOST = 64 };
enum { PIXELS_MOST = 64 * 1024 * 1024 };

/* ---- What's in it ---- */

struct bytes {
	const uint8_t *p, *end;
	bool bad;
};

static uint64_t
take(struct bytes *b, int n)
{
	uint64_t v = 0;

	if (b->end - b->p < n) {
		b->bad = true;
		b->p = b->end;
		return 0;
	}
	while (n-- > 0)
		v = v << 8 | *b->p++;
	return v;
}

struct atom {
	uint32_t name;
	struct bytes b;
};

static bool
next(struct bytes *all, struct atom *a)
{
	const uint8_t *start = all->p;
	size_t left = (size_t)(all->end - start);
	uint64_t n;

	if (left < 8)
		return false;
	n = take(all, 4);
	a->name = (uint32_t)take(all, 4);
	if (n == 1)
		n = take(all, 8);
	else if (n == 0)
		n = left;
	if (all->bad || n < (size_t)(all->p - start) || n > left)
		return false;
	a->b = (struct bytes){ all->p, start + n, false };
	all->p = start + n;
	return true;
}

/* A thing: a picture, a part of one, or how opaque it is */
struct thing {
	uint32_t id, kind;
	struct atom props[PROPS_MOST];
	int nprops;
	int from;		/* 1: what it's made of is in "idat" */
	struct bytes where;	/* its places, for when they're needed */
	int nwhere, wide[4];
	uint64_t base;
};

struct link {
	uint32_t kind, from, to;
};

struct file {
	const uint8_t *data;
	size_t n;
	struct thing *things;
	int nthings;
	struct link *links;
	int nlinks, links_room;
	uint32_t first;
	struct bytes idat;
};

static struct thing *
find(struct file *f, uint32_t id, bool make)
{
	int i;

	for (i = 0; i < f->nthings; i++)
		if (f->things[i].id == id)
			return &f->things[i];
	if (!make || f->nthings == THINGS_MOST)
		return NULL;
	if (f->nthings % 32 == 0)
		f->things = xrealloc(f->things, (size_t)(f->nthings + 32) *
		    sizeof(*f->things));
	memset(&f->things[f->nthings], 0, sizeof(*f->things));
	f->things[f->nthings].id = id;
	return &f->things[f->nthings++];
}

/* Which kind each one is */
static void
kinds_read(struct file *f, struct bytes b)
{
	int version = (int)take(&b, 4) >> 24;
	struct atom a;

	take(&b, version == 0 ? 2 : 4);
	while (next(&b, &a)) {
		struct thing *t;
		uint32_t id;

		version = (int)take(&a.b, 4) >> 24;
		if (a.name != NAME('i', 'n', 'f', 'e') || version < 2)
			continue;
		id = (uint32_t)take(&a.b, version == 2 ? 2 : 4);
		take(&a.b, 2);
		if ((t = find(f, id, true)) != NULL)
			t->kind = (uint32_t)take(&a.b, 4);
	}
}

/* Where they are. Their places are only read when they're needed. */
static void
places_read(struct file *f, struct bytes b)
{
	int version = (int)take(&b, 4) >> 24, sizes = (int)take(&b, 2), i;
	int wide[4] = { sizes >> 12, sizes >> 8 & 15, sizes >> 4 & 15, version
	    > 0 ? sizes & 15 : 0 };
	uint64_t n = take(&b, version < 2 ? 2 : 4);

	for (i = 0; i < 4; i++)
		if (wide[i] != 0 && wide[i] != 4 && wide[i] != 8)
			return;
	for (; n > 0 && !b.bad; n--) {
		struct thing *t = find(f, (uint32_t)take(&b, version < 2 ? 2 :
		    4), true);
		int from = version > 0 ? (int)take(&b, 2) & 15 : 0, count;
		uint64_t base, size;

		take(&b, 2);
		base = take(&b, wide[2]);
		count = (int)take(&b, 2);
		size = (uint64_t)count * (uint64_t)(wide[0] + wide[1] +
		    wide[3]);
		if (b.bad || size > (uint64_t)(b.end - b.p))
			return;
		if (t != NULL) {
			t->from = from;
			t->base = base;
			t->nwhere = count;
			memcpy(t->wide, wide, sizeof(wide));
			t->where = (struct bytes){ b.p, b.p + size, false };
		}
		b.p += size;
	}
}

static void
links_read(struct file *f, struct bytes b)
{
	int wide = (int)take(&b, 4) >> 24 == 0 ? 2 : 4, n;
	struct atom a;
	uint32_t from;

	while (next(&b, &a)) {
		from = (uint32_t)take(&a.b, wide);
		for (n = (int)take(&a.b, 2); n > 0 && !a.b.bad; n--) {
			if (f->nlinks == f->links_room) {
				if (f->links_room > 65536)
					return;
				f->links_room = f->links_room * 2 + 64;
				f->links = xrealloc(f->links,
				    (size_t)f->links_room * sizeof(*f->links));
			}
			f->links[f->nlinks++] = (struct link){ a.name, from,
			    (uint32_t)take(&a.b, wide) };
		}
	}
}

/* What's known of them: first all of that, then which belongs to whom */
static void
props_read(struct file *f, struct bytes b)
{
	struct atom a, *all = NULL;
	int n = 0;

	while (next(&b, &a)) {
		if (a.name == NAME('i', 'p', 'c', 'o')) {
			struct atom p;

			while (n < 32767 && next(&a.b, &p)) {
				if (n % 64 == 0)
					all = xrealloc(all, (size_t)(n + 64) *
					    sizeof(*all));
				all[n++] = p;
			}
		} else if (a.name == NAME('i', 'p', 'm', 'a')) {
			uint32_t head = (uint32_t)take(&a.b, 4), m;

			for (m = (uint32_t)take(&a.b, 4); m > 0 && !a.b.bad;
			    m--) {
				struct thing *t = find(f, (uint32_t)take(&a.b,
				    head >> 24 == 0 ? 2 : 4), false);
				int k = (int)take(&a.b, 1), i;

				for (; k > 0; k--) {
					i = (int)take(&a.b, head & 1 ? 2 : 1) &
					    (head & 1 ? 0x7fff : 0x7f);
					if (t != NULL && i > 0 && i <= n &&
					    t->nprops < PROPS_MOST)
						t->props[t->nprops++] = all[i -
						    1];
				}
			}
		}
	}
	free(all);
}

static const struct atom *
prop(const struct thing *t, uint32_t name)
{
	int i;

	for (i = 0; i < t->nprops; i++)
		if (t->props[i].name == name)
			return &t->props[i];
	return NULL;
}

/* All of its bytes */
static bool
thing_bytes(const struct file *f, const struct thing *t, struct buf *to)
{
	struct bytes w = t->where;
	const uint8_t *data = t->from == 1 ? f->idat.p : f->data;
	size_t all = t->from == 1 ? (size_t)(f->idat.end - f->idat.p) : f->n;
	int i;

	if (t->from > 1 || data == NULL)
		return false;
	for (i = 0; i < t->nwhere; i++) {
		uint64_t at, n;

		take(&w, t->wide[3]);
		at = t->base + take(&w, t->wide[0]);
		n = take(&w, t->wide[1]);
		if (w.bad || at > all)
			return false;
		if (n == 0)
			n = all - at;
		if (n > all - at || to->n + n > PACKET_MOST)
			return false;
		buf_add(to, data + at, (size_t)n);
	}
	return to->n > 0;
}

/* ---- To pixels ---- */

/* Opaque, or see-through by how bright `alpha` is */
struct canvas {
	int w, h;
	uint32_t *px;
};

static void
colors_from(struct frame *f, const struct atom *a)
{
	struct bytes b;
	int matrix;

	if (a == NULL)
		return;
	b = a->b;
	if (take(&b, 4) != NAME('n', 'c', 'l', 'x'))
		return;
	take(&b, 4);
	matrix = (int)take(&b, 2);
	f->full = take(&b, 1) >> 7;
	f->space = matrix == 0 && !f->sx && !f->sy ? 3 : matrix == 1 ? 1 :
	    matrix == 9 || matrix == 10 ? 2 : 0;
}

/* How opaque: from what's bright */
static uint32_t
opaque(const struct frame *f, int x, int y)
{
	int v = f->deep[0][y * (ptrdiff_t)f->ys + x], up = f->bits - 8;
	int most = (1 << f->bits) - 1;

	if (!f->full)
		v = (v - (16 << up)) * most / (219 << up);
	v = v < 0 ? 0 : v > most ? most : v;
	return (uint32_t)((v * 255 + most / 2) / most);
}

/* Onto the canvas at x, y. For alpha there must be a picture already. */
static bool
frame_put(struct canvas *c, struct frame *f, int x, int y, bool alpha)
{
	uint32_t *px;
	int i, j, w = f->w < c->w - x ? f->w : c->w - x;
	int h = f->h < c->h - y ? f->h : c->h - y;

	if (w <= 0 || h <= 0)
		return true;
	if (alpha) {
		for (i = 0; i < h; i++) {
			px = c->px + (size_t)(y + i) * (size_t)c->w + x;
			for (j = 0; j < w; j++)
				px[j] = (px[j] & 0xffffff) | opaque(f, j, i) <<
				    24;
		}
		return true;
	}
	f->middle = true;
	px = malloc((size_t)f->w * (size_t)f->h * sizeof(*px));
	if (px == NULL)
		return false;
	frame_paint(f, px, NULL);
	for (i = 0; i < h; i++)
		memcpy(c->px + (size_t)(y + i) * (size_t)c->w + x, px +
		    (size_t)i * (size_t)f->w, (size_t)w * sizeof(*px));
	free(px);
	return true;
}

/* One that's coded */
static bool
coded_put(struct file *f, const struct thing *t, struct canvas *c, int x,
    int y, bool alpha, const struct atom *colors)
{
	const struct atom *head = prop(t, NAME('a', 'v', '1', 'C'));
	struct buf all = { 0 };
	struct film *film;
	struct frame out;
	bool good = false;

	if (t->kind != NAME('a', 'v', '0', '1') || !thing_bytes(f, t, &all)) {
		buf_free(&all);
		return false;
	}
	film = film_new(FILM_AV1, head != NULL ? head->b.p : NULL, head != NULL
	    ? (size_t)(head->b.end - head->b.p) : 0);
	if (film_read(film, (const uint8_t *)all.p, all.n, &out)) {
		if (!alpha)
			colors_from(&out, colors != NULL ? colors : prop(t,
			    NAME('c', 'o', 'l', 'r')));
		if (c->px == NULL && (int64_t)out.w * out.h <= PIXELS_MOST) {
			c->w = out.w;
			c->h = out.h;
			c->px = malloc((size_t)c->w * (size_t)c->h *
			    sizeof(*c->px));
		}
		good = c->px != NULL && (!alpha || (out.w <= c->w && out.h <=
		    c->h)) && frame_put(c, &out, x, y, alpha);
	}
	film_free(film);
	buf_free(&all);
	return good;
}

/* One of them, or a grid that's made of several */
static bool
thing_put(struct file *f, const struct thing *t, struct canvas *c, bool alpha)
{
	struct buf all = { 0 };
	struct bytes b;
	int i, k, wide, rows, cols, w, h, tw = 0, th = 0;
	const struct thing *one;
	const struct atom *a;

	if (t->kind != NAME('g', 'r', 'i', 'd'))
		return coded_put(f, t, c, 0, 0, alpha, NULL);
	if (!thing_bytes(f, t, &all)) {
		buf_free(&all);
		return false;
	}
	b = (struct bytes){ (const uint8_t *)all.p, (const uint8_t *)all.p +
	    all.n, false };
	take(&b, 1);
	wide = take(&b, 1) & 1 ? 4 : 2;
	rows = (int)take(&b, 1) + 1;
	cols = (int)take(&b, 1) + 1;
	w = (int)take(&b, wide);
	h = (int)take(&b, wide);
	buf_free(&all);
	if (b.bad || w <= 0 || h <= 0 || w > 32767 || h > 32767 || (int64_t)w *
	    h > PIXELS_MOST || rows * cols > TILES_MOST)
		return false;
	if (alpha) {
		if (w != c->w || h != c->h)
			return false;
	} else {
		c->w = w;
		c->h = h;
		if ((c->px = calloc((size_t)w * (size_t)h, sizeof(*c->px))) ==
		    NULL)
			return false;
	}
	for (i = 0, k = 0; i < f->nlinks && k < rows * cols; i++) {
		if (f->links[i].kind != NAME('d', 'i', 'm', 'g') ||
		    f->links[i].from != t->id)
			continue;
		if ((one = find(f, f->links[i].to, false)) == NULL)
			return false;
		if (k == 0) {
			if ((a = prop(one, NAME('i', 's', 'p', 'e'))) == NULL)
				return false;
			b = a->b;
			take(&b, 4);
			tw = (int)take(&b, 4);
			th = (int)take(&b, 4);
			if (b.bad || tw <= 0 || th <= 0 || tw > FILM_SIDE || th
			    > FILM_SIDE)
				return false;
		}
		if (!coded_put(f, one, c, k % cols * tw, k / cols * th, alpha,
		    prop(t, NAME('c', 'o', 'l', 'r'))))
			return false;
		k++;
	}
	return k == rows * cols;
}

/* ---- Turned, cut, mirrored ---- */

static void
turned(struct canvas *c, int by)
{
	int w = by & 1 ? c->h : c->w, h = by & 1 ? c->w : c->h, x, y;
	uint32_t *px;

	if (by == 0 || (px = malloc((size_t)w * (size_t)h * sizeof(*px))) ==
	    NULL)
		return;
	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++) {
			int fx = by == 1 ? c->w - 1 - y : by == 2 ? c->w - 1 -
			    x : y;
			int fy = by == 1 ? x : by == 2 ? c->h - 1 - y : c->h -
			    1 - x;

			px[(size_t)y * (size_t)w + x] = c->px[(size_t)fy *
			    (size_t)c->w + fx];
		}
	free(c->px);
	*c = (struct canvas){ w, h, px };
}

static void
mirrored(struct canvas *c, bool sides)
{
	int x, y;

	for (y = 0; y < (sides ? c->h : c->h / 2); y++)
		for (x = 0; x < (sides ? c->w / 2 : c->w); x++) {
			uint32_t *a = c->px + (size_t)y * (size_t)c->w + x;
			uint32_t *b = c->px + (size_t)(sides ? y : c->h - 1 -
			    y) * (size_t)c->w + (sides ? c->w - 1 - x : x), v =
			    *a;

			*a = *b;
			*b = v;
		}
}

static void
cut(struct canvas *c, struct bytes b)
{
	double v[4];
	int i, x, y, w, h;

	for (i = 0; i < 4; i++) {
		double n = (int32_t)take(&b, 4), by = (uint32_t)take(&b, 4);

		if (by == 0)
			return;
		v[i] = n / by;
	}
	if (b.bad || !(v[0] >= 1 && v[0] <= c->w && v[1] >= 1 && v[1] <= c->h))
		return;
	w = (int)v[0];
	h = (int)v[1];
	v[2] += (c->w - v[0]) / 2;
	v[3] += (c->h - v[1]) / 2;
	if (!(v[2] >= 0 && v[2] <= c->w - w && v[3] >= 0 && v[3] <= c->h - h))
		return;
	x = (int)v[2];
	y = (int)v[3];
	for (i = 0; i < h; i++)
		memmove(c->px + (size_t)i * (size_t)w, c->px + (size_t)(y + i) *
		    (size_t)c->w + x, (size_t)w * sizeof(*c->px));
	c->w = w;
	c->h = h;
}

static bool
how_opaque(const struct thing *t)
{
	static const char *const names[] = {
	    "urn:mpeg:mpegB:cicp:systems:auxiliary:alpha",
	    "urn:mpeg:hevc:2015:auxid:1" };
	const struct atom *a = prop(t, NAME('a', 'u', 'x', 'C'));
	size_t i, n;

	for (i = 0; a != NULL && i < 2; i++) {
		n = strlen(names[i]) + 1;
		if ((size_t)(a->b.end - a->b.p) >= 4 + n && memcmp(a->b.p + 4,
		    names[i], n) == 0)
			return true;
	}
	return false;
}

static void
premultiply_all(uint32_t *px, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
		px[i] = premultiply(px[i]);
}

static struct picture *
still(struct file *f, struct bytes meta)
{
	struct canvas c = { 0, 0, NULL };
	struct thing *t;
	struct bytes kinds = { NULL, NULL, true }, places = kinds, props =
	    kinds;
	struct picture *p = NULL;
	struct atom a;
	int i;
	bool good, ready = false;

	take(&meta, 4);
	while (next(&meta, &a)) {
		if (a.name == NAME('p', 'i', 't', 'm')) {
			bool wide = take(&a.b, 4) >> 24 != 0;

			f->first = (uint32_t)take(&a.b, wide ? 4 : 2);
		} else if (a.name == NAME('i', 'i', 'n', 'f'))
			kinds = a.b;
		else if (a.name == NAME('i', 'l', 'o', 'c'))
			places = a.b;
		else if (a.name == NAME('i', 'r', 'e', 'f'))
			links_read(f, a.b);
		else if (a.name == NAME('i', 'p', 'r', 'p'))
			props = a.b;
		else if (a.name == NAME('i', 'd', 'a', 't'))
			f->idat = a.b;
	}
	kinds_read(f, kinds);
	places_read(f, places);
	props_read(f, props);
	t = find(f, f->first, false);
	good = t != NULL && thing_put(f, t, &c, false);
	for (i = 0; good && i < f->nlinks; i++) {
		struct link *l = &f->links[i];
		struct thing *other = l->kind == NAME('a', 'u', 'x', 'l') &&
		    l->to == t->id ? find(f, l->from, false) : NULL;

		if (l->kind == NAME('p', 'r', 'e', 'm') && l->from == t->id)
			ready = true;
		if (other != NULL && how_opaque(other)) {
			thing_put(f, other, &c, true);
			break;
		}
	}
	for (; good && i < f->nlinks; i++)
		ready |= f->links[i].kind == NAME('p', 'r', 'e', 'm') &&
		    f->links[i].from == t->id;
	for (i = 0; good && i < t->nprops; i++) {
		a = t->props[i];
		if (a.name == NAME('i', 'r', 'o', 't'))
			turned(&c, (int)take(&a.b, 1) & 3);
		else if (a.name == NAME('i', 'm', 'i', 'r'))
			mirrored(&c, take(&a.b, 1) & 1);
		else if (a.name == NAME('c', 'l', 'a', 'p'))
			cut(&c, a.b);
	}
	if (good && c.w <= 32767 && c.h <= 32767) {
		if (!ready)
			premultiply_all(c.px, (size_t)c.w * (size_t)c.h);
		p = xcalloc(1, sizeof(*p));
		p->w = c.w;
		p->h = c.h;
		p->frames = 1;
		p->px = c.px;
		c.px = NULL;
	}
	free(c.px);
	return p;
}

/* ---- Those that move ---- */

struct moving {
	struct box *box;
	struct film *film;
	struct picture *p;
	int room, done[2];	/* of the picture, and of how opaque it is */
	int track[2];
	struct packet *all[2], **end[2];	/* in their order */
	bool over;
};

static void
packet_got(void *who, int track, struct packet *k)
{
	struct moving *m = who;
	const struct track *t = &m->box->tracks[track];
	int which = t->aside;

	if (m->track[which] < 0 && t->kind == FILM_AV1) {
		m->track[which] = track;
		m->end[which] = &m->all[which];
	}
	if (m->track[which] != track) {
		free(k);
		return;
	}
	k->next = NULL;
	*m->end[which] = k;
	m->end[which] = &k->next;
}

static void
frame_read(struct moving *m, int which, const struct packet *k)
{
	int at = m->done[which];
	struct picture *p = m->p;
	struct canvas c;
	struct frame f;
	size_t size;

	if (m->over || !film_read(m->film, k->data, k->n, &f))
		return;
	if (p == NULL) {
		if (which == 1 || f.w > 32767 || f.h > 32767)
			return;
		p = m->p = xcalloc(1, sizeof(*p));
		p->w = f.w;
		p->h = f.h;
	}
	size = (size_t)p->w * (size_t)p->h;
	if (f.w != p->w || f.h != p->h || (which == 1 && at >= m->done[0]))
		return;
	if (which == 0) {
		if (at == m->room) {
			int room = m->room * 2 + 4, most = (int)(PIXELS_MOST /
			    size);

			room = room > most ? most : room;
			if (room <= m->room) {
				m->over = true;
				return;
			}
			p->px = xrealloc(p->px, (size_t)room * size *
			    sizeof(*p->px));
			p->ms = xrealloc(p->ms, (size_t)room * sizeof(*p->ms));
			m->room = room;
		}
		p->ms[at] = k->lasts > 0 && k->lasts < 1000 ? (int)(k->lasts *
		    1000 + 0.5) : 100;
	}
	c = (struct canvas){ p->w, p->h, p->px + (size_t)at * size };
	if (frame_put(&c, &f, 0, 0, which))
		m->done[which]++;
}

static struct picture *
moving(const uint8_t *data, size_t n)
{
	struct moving m = { .track = { -1, -1 } };
	struct picture *p;
	struct packet *k;
	const struct track *t;
	int i;

	m.box = box_new(BOX_MP4);
	m.box->got = packet_got;
	m.box->who = &m;
	m.box->total = n;
	if (box_feed(m.box, 0, 0, data, n))
		box_end(m.box);
	/* All the pictures, and then how opaque they are */
	for (i = 0; i < 2; i++) {
		if (m.track[i] < 0)
			continue;
		t = &m.box->tracks[m.track[i]];
		m.film = film_new(FILM_AV1, (const uint8_t *)t->head.p,
		    t->head.n);
		while ((k = m.all[i]) != NULL) {
			frame_read(&m, i, k);
			m.all[i] = k->next;
			free(k);
		}
		film_free(m.film);
	}
	box_free(m.box);
	p = m.p;
	if (p != NULL && m.done[0] == 0) {
		picture_free(p);
		return NULL;
	}
	if (p != NULL) {
		p->frames = m.done[0];
		premultiply_all(p->px, (size_t)p->w * (size_t)p->h *
		    (size_t)p->frames);
	}
	return p;
}

bool
avif_is(const uint8_t *data, size_t n)
{
	size_t i, end;

	if (n < 16 || memcmp(data + 4, "ftyp", 4) != 0)
		return false;
	end = big32(data);
	for (i = 8; i + 4 <= n && i + 4 <= end; i += 4)
		if (i != 12 && (memcmp(data + i, "avif", 4) == 0 ||
		    memcmp(data + i, "avis", 4) == 0))
			return true;
	return false;
}

struct picture *
avif_read(const uint8_t *data, size_t n)
{
	struct file f = { .data = data, .n = n };
	struct bytes all = { data, data + n, false };
	struct picture *p = NULL;
	struct atom a;
	bool moves = memcmp(data + 8, "avis", 4) == 0;

	if (moves && (p = moving(data, n)) != NULL)
		return p;
	while (next(&all, &a))
		if (a.name == NAME('m', 'e', 't', 'a')) {
			p = still(&f, a.b);
			break;
		}
	free(f.things);
	free(f.links);
	return p;
}
