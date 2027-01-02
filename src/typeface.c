/* SPDX-License-Identifier: 0BSD */
/* Fonts: the tables of OpenType that say how letters look, and WOFF and WOFF2,
 * which pack them. Hints for small sizes aren't read. */
#include "typeface.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum {
	FONT_MOST = 40 * 1024 * 1024,
	POINTS_MOST = 6 * 1000 * 1000,
	DEEP_MOST = 6,			/* letters made of letters */
	PIECES_MOST = 200,		/* for one letter */
	JOINS_MOST = 100 * 1000,
	PARTS_MOST = 2 * 1000 * 1000,	/* of all that join */
	JOIN_LONGEST = 64,
};

struct point {
	int16_t x, y;
	bool on, end;		/* on the curve; the last one of a contour */
};

struct piece {
	int glyph;
	float m[4], x, y;
};

struct glyph {
	uint32_t from, n;
	bool made;		/* of other letters: these are pieces */
};

/* Letters next to each other that become one: ligatures */
struct join {
	uint16_t glyph, n;	/* what they become; how many follow the first */
	uint32_t from;		/* where those are in parts */
	uint32_t next;		/* of those with the same first one, or 0 */
};

struct typeface {
	int count, em;
	uint32_t *join_first;		/* for each glyph, or NULL */
	struct join *join;		/* from 1 */
	size_t njoins, joins_room;
	uint16_t *parts;
	size_t nparts, parts_room;
	struct cff *cff;		/* instead of what follows, or NULL */
	struct glyph *glyph;
	uint16_t *wide;
	struct point *point;
	size_t npoints, points_room;
	struct piece *piece;
	size_t npieces, pieces_room;
	uint8_t *map;			/* the part of cmap that's used */
	size_t map_n;
	int map_kind;
	unsigned id;
	bool bold, italic;
	bool signs;			/* its letters are at 0xf000 */
	float up, down, gap;
	size_t size;
	/* Of a file that stays: */
	const uint8_t *glyf, *loca;	/* glyphs are read when needed */
	size_t glyf_n, loca_n;
	bool wide_loca;
	uint8_t *read;			/* which ones were */
	const uint8_t *places, *pictures;	/* CBLC and CBDT, or NULL */
	size_t places_n, pictures_n;
};

/* ---- Reading ---- */

struct from {
	const uint8_t *p, *end;
	bool bad;
};

static uint32_t
num(struct from *f, int bytes)
{
	uint32_t v = 0;

	if (f->end - f->p < bytes) {
		f->bad = true;
		f->p = f->end;
		return 0;
	}
	while (bytes-- > 0)
		v = v << 8 | *f->p++;
	return v;
}

static int
sign(struct from *f)
{
	return (int16_t)num(f, 2);
}

static struct from
part(struct from f, size_t at, size_t n)
{
	size_t all = (size_t)(f.end - f.p);

	if (at > all || n > all - at)
		return (struct from){ f.p, f.p, true };
	return (struct from){ f.p + at, f.p + at + n, false };
}

static struct from
rest(struct from f, size_t at)
{
	size_t all = (size_t)(f.end - f.p);

	return part(f, at, at > all ? 0 : all - at);
}

struct table {
	uint32_t tag;
	struct from is;
	bool changed;		/* by WOFF2 */
};

struct tables {
	struct table t[128];
	int n;
};

#define TAG(a, b, c, d) ((uint32_t)(a) << 24 | (b) << 16 | (c) << 8 | (d))

static struct from
table(const struct tables *all, uint32_t tag, bool *changed)
{
	int i;

	for (i = 0; i < all->n; i++)
		if (all->t[i].tag == tag) {
			if (changed != NULL)
				*changed = all->t[i].changed;
			return all->t[i].is;
		}
	return (struct from){ NULL, NULL, true };
}

static bool
point_add(struct typeface *f, int x, int y, bool on, bool end)
{
	if (f->npoints >= POINTS_MOST)
		return false;
	if (f->npoints == f->points_room) {
		f->points_room = f->points_room * 2 + 1024;
		f->point = xrealloc(f->point, f->points_room *
		    sizeof(*f->point));
	}
	f->point[f->npoints++] = (struct point){ (int16_t)x, (int16_t)y, on,
	    end };
	return true;
}

/* A letter that's made of others. False if it's broken. */
static bool
pieces_read(struct typeface *f, struct glyph *g, struct from *s, bool *hints)
{
	uint32_t how;

	*hints = false;
	g->made = true;
	g->from = (uint32_t)f->npieces;
	do {
		struct piece p = { .m = { 1, 0, 0, 1 } };
		int a, b, i;

		how = num(s, 2);
		p.glyph = (int)num(s, 2);
		a = how & 1 ? sign(s) : (int8_t)num(s, 1);
		b = how & 1 ? sign(s) : (int8_t)num(s, 1);
		if (how & 2) {		/* else they're numbers of points */
			p.x = (float)a;
			p.y = (float)b;
		}
		if (how & 8)
			p.m[0] = p.m[3] = (float)sign(s) / 16384;
		else if (how & 0x40) {
			p.m[0] = (float)sign(s) / 16384;
			p.m[3] = (float)sign(s) / 16384;
		} else if (how & 0x80)
			for (i = 0; i < 4; i++)
				p.m[i] = (float)sign(s) / 16384;
		*hints = *hints || (how & 0x100) != 0;
		if (s->bad || g->n >= PIECES_MOST)
			return false;
		if (f->npieces == f->pieces_room) {
			f->pieces_room = f->pieces_room * 2 + 64;
			f->piece = xrealloc(f->piece, f->pieces_room *
			    sizeof(*f->piece));
		}
		f->piece[f->npieces++] = p;
		g->n++;
	} while (how & 0x20);
	return true;
}

static bool
glyph_read(struct typeface *f, struct glyph *g, struct from s)
{
	int contours = sign(&s), n = 0, i, k, v;
	uint8_t *flag;
	uint16_t *end;
	size_t from = f->npoints;
	bool hints, ok;

	num(&s, 4);
	num(&s, 4);
	if (contours < 0)
		return pieces_read(f, g, &s, &hints);
	g->from = (uint32_t)from;
	if (contours == 0)
		return true;
	end = xmalloc((size_t)contours * sizeof(*end));
	for (i = 0; i < contours; i++) {
		end[i] = (uint16_t)num(&s, 2);
		if (end[i] + 1 < n)
			s.bad = true;
		n = end[i] + 1;
	}
	k = (int)num(&s, 2);
	s = rest(s, (size_t)k);
	if (s.bad) {
		free(end);
		return false;
	}
	flag = xmalloc((size_t)n);
	for (i = 0; i < n;) {
		uint8_t is = (uint8_t)num(&s, 1);
		int more = is & 8 ? (int)num(&s, 1) : 0;

		for (; more >= 0 && i < n; more--)
			flag[i++] = is;
	}
	for (i = 0, k = 0, v = 0, ok = true; i < n && ok; i++) {
		while (k < contours && end[k] < i)
			k++;
		if (flag[i] & 2)
			v += flag[i] & 16 ? (int)num(&s, 1) : -(int)num(&s, 1);
		else if (!(flag[i] & 16))
			v += sign(&s);
		ok = point_add(f, v, 0, flag[i] & 1, k < contours && end[k] ==
		    i);
	}
	for (i = 0, v = 0; i < n && ok; i++) {
		if (flag[i] & 4)
			v += flag[i] & 32 ? (int)num(&s, 1) : -(int)num(&s, 1);
		else if (!(flag[i] & 32))
			v += sign(&s);
		f->point[from + (size_t)i].y = (int16_t)v;
	}
	free(flag);
	free(end);
	if (!ok || s.bad) {
		f->npoints = from;
		return false;
	}
	g->n = (uint32_t)n;
	return true;
}

static bool
glyphs_read(struct typeface *f, const struct tables *all, bool wide)
{
	struct from glyf = table(all, TAG('g', 'l', 'y', 'f'), NULL), loca =
	    table(all, TAG('l', 'o', 'c', 'a'), NULL);
	size_t at, next;
	int i;

	if (glyf.bad || loca.bad)
		return false;
	at = num(&loca, wide ? 4 : 2) * (wide ? 1u : 2u);
	for (i = 0; i < f->count; i++, at = next) {
		struct from s;

		next = num(&loca, wide ? 4 : 2) * (wide ? 1u : 2u);
		if (loca.bad)
			break;
		if (next <= at)
			continue;
		s = part(glyf, at, next - at);
		if (s.bad || !glyph_read(f, &f->glyph[i], s))
			f->glyph[i] = (struct glyph){ 0 };
	}
	return i > 0;
}

/* ---- WOFF2 ----
 * What belongs together stands together there: first how many contours each
 * letter has, then how many points, and so on. */

static uint32_t
short_num(struct from *f)		/* 255UInt16 */
{
	uint32_t v = num(f, 1);

	return v == 253 ? num(f, 2) : v == 255 ? num(f, 1) + 253 : v == 254 ?
	    num(f, 1) + 506 : v;
}

static uint32_t
long_num(struct from *f)		/* UIntBase128 */
{
	uint32_t v = 0, b;
	int i;

	for (i = 0; i < 5; i++) {
		b = num(f, 1);
		if (v >> 25 != 0)
			break;
		v = v << 7 | (b & 127);
		if (!(b & 128))
			return v;
	}
	f->bad = true;
	return 0;
}

static void
step(struct from *s, int how, int *dx, int *dy)
{
	int x = 0, y = 0, a, k;

	if (how < 20) {
		a = ((how % 10 & 14) << 7) + (int)num(s, 1);
		*(how < 10 ? dy : dx) += how & 1 ? a : -a;
		return;
	}
	if (how < 84) {
		k = how - 20;
		a = (int)num(s, 1);
		x = 1 + (k & 0x30) + (a >> 4);
		y = 1 + ((k & 0x0c) << 2) + (a & 15);
	} else if (how < 120) {
		k = how - 84;
		x = 1 + (k / 12 << 8) + (int)num(s, 1);
		y = 1 + (k % 12 >> 2 << 8) + (int)num(s, 1);
	} else if (how < 124) {
		a = (int)num(s, 3);
		x = a >> 12;
		y = a & 0xfff;
	} else {
		x = (int)num(s, 2);
		y = (int)num(s, 2);
	}
	*dx += how & 1 ? x : -x;
	*dy += how & 2 ? y : -y;
}

static bool
glyphs_unpack(struct typeface *f, struct from s)
{
	struct from in[7];	/* contours, points, flags, places, pieces... */
	uint32_t size[7];
	int i, k, count;
	size_t at = 0;

	num(&s, 4);
	count = (int)num(&s, 2);
	num(&s, 2);
	for (i = 0; i < 7; i++)
		size[i] = num(&s, 4);
	for (i = 0; i < 7; i++) {
		in[i] = part(s, at, size[i]);
		if (in[i].bad || s.bad)
			return false;
		at += size[i];
	}
	if (count > f->count)
		count = f->count;
	for (i = 0; i < count; i++) {
		struct glyph *g = &f->glyph[i];
		int contours = sign(&in[0]), x = 0, y = 0;
		bool hints = true;

		if (contours == 0)
			continue;
		if (contours < 0) {
			if (!pieces_read(f, g, &in[4], &hints))
				return false;
			if (hints)
				short_num(&in[3]);
			continue;
		}
		g->from = (uint32_t)f->npoints;
		for (k = 0; k < contours; k++) {
			uint32_t n = short_num(&in[1]);

			g->n += n;
			while (n-- > 0) {
				uint32_t how = num(&in[2], 1);

				step(&in[3], how & 127, &x, &y);
				if (in[2].bad || in[3].bad || !point_add(f, x,
				    y, !(how & 128), n == 0))
					return false;
			}
		}
		short_num(&in[3]);
		if (in[0].bad || in[1].bad)
			return false;
	}
	return true;
}

/* ---- The other tables ---- */

/* Which letter is where. There can be several of these lists. */
static bool
map_find(struct typeface *f, struct from s)
{
	struct from all = s, best = { NULL, NULL, true };
	int n, value = 0;

	num(&s, 2);
	for (n = (int)num(&s, 2); n > 0 && !s.bad; n--) {
		int who = (int)num(&s, 2), how = (int)num(&s, 2), kind, v;
		struct from t = rest(all, num(&s, 4)), head = t;

		kind = (int)num(&head, 2);
		v = who == 3 && how == 10 ? 6 : who == 0 && how >= 3 && how != 5
		    ? 5 : who == 3 && how == 1 ? 4 : who == 0 && how != 5 ? 3 :
		    who == 3 && how == 0 ? 2 : who == 1 ? 1 : 0;
		if (head.bad || v <= value || (kind != 0 && kind != 4 && kind !=
		    6 && kind != 12))
			continue;
		value = v;
		best = t;
		f->map_kind = kind;
		f->signs = v == 2;
	}
	if (value == 0)
		return false;
	f->map_n = (size_t)(best.end - best.p);
	f->map = xmalloc(f->map_n);
	memcpy(f->map, best.p, f->map_n);
	return true;
}

static int
map_get(const struct typeface *f, uint32_t ch)
{
	struct from all = { f->map, f->map + f->map_n, false }, s = all;
	uint32_t n, a, b;

	switch (f->map_kind) {
	case 0:
		s = rest(all, 6 + (size_t)ch);
		return ch < 256 ? (int)num(&s, 1) : 0;
	case 6:
		s = rest(all, 6);
		a = num(&s, 2);
		n = num(&s, 2);
		if (ch < a || ch - a >= n)
			return 0;
		s = rest(s, (size_t)(ch - a) * 2);
		return (int)num(&s, 2);
	case 4:
		if (ch > 0xffff)
			return 0;
		s = rest(all, 6);
		n = num(&s, 2) / 2;
		for (a = 0, b = n; a < b;) {	/* the first that ends at it */
			uint32_t m = (a + b) / 2;

			s = rest(all, 14 + (size_t)m * 2);
			if (num(&s, 2) < ch)
				a = m + 1;
			else
				b = m;
		}
		if (a < n) {
			uint32_t start, by, far;
			size_t at = 16 + (size_t)n * 2 + (size_t)a * 2;

			s = rest(all, at);
			start = num(&s, 2);
			s = rest(all, at + (size_t)n * 2);
			by = num(&s, 2);
			s = rest(all, at + (size_t)n * 4);
			far = num(&s, 2);
			if (s.bad || ch < start)
				return 0;
			if (far == 0)
				return (int)((ch + by) & 0xffff);
			s = rest(all, at + (size_t)n * 4 + far + (size_t)(ch -
			    start) * 2);
			a = num(&s, 2);
			return a == 0 ? 0 : (int)((a + by) & 0xffff);
		}
		return 0;
	default:
		s = rest(all, 12);
		n = num(&s, 4);
		if (n > f->map_n / 12)
			return 0;
		for (a = 0, b = n; a < b;) {
			uint32_t m = (a + b) / 2;

			s = rest(all, 20 + (size_t)m * 12);
			if (num(&s, 4) < ch)
				a = m + 1;
			else
				b = m;
		}
		if (a < n) {
			s = rest(all, 16 + (size_t)a * 12);
			a = num(&s, 4);
			num(&s, 4);
			b = num(&s, 4);
			if (!s.bad && ch >= a)
				return (int)((b + ch - a) & 0xffffff);
		}
		return 0;
	}
}

static void
join_add(struct typeface *f, uint32_t *last, int first, struct from s)
{
	int glyph = (int)num(&s, 2), n = (int)num(&s, 2) - 1, i;
	struct join *j;

	if (s.bad || n < 1 || n >= JOIN_LONGEST || glyph >= f->count || first >=
	    f->count || f->njoins >= JOINS_MOST || f->nparts + (size_t)n >
	    PARTS_MOST)
		return;
	if (f->njoins + 1 >= f->joins_room) {
		f->joins_room = f->joins_room * 2 + 64;
		f->join = xrealloc(f->join, f->joins_room * sizeof(*f->join));
	}
	if (f->nparts + (size_t)n > f->parts_room) {
		f->parts_room = f->parts_room * 2 + 256;
		f->parts = xrealloc(f->parts, f->parts_room *
		    sizeof(*f->parts));
	}
	j = &f->join[f->njoins + 1];
	*j = (struct join){ (uint16_t)glyph, (uint16_t)n, (uint32_t)f->nparts,
	    0 };
	for (i = 0; i < n; i++)
		f->parts[f->nparts + (size_t)i] = (uint16_t)num(&s, 2);
	if (s.bad)
		return;
	f->nparts += (size_t)n;
	f->njoins++;
	if (f->join_first == NULL)
		f->join_first = xcalloc((size_t)f->count,
		    sizeof(*f->join_first));
	if (last[first] == 0)
		f->join_first[first] = (uint32_t)f->njoins;
	else
		f->join[last[first]].next = (uint32_t)f->njoins;
	last[first] = (uint32_t)f->njoins;
}

/* A list of what joins, for each first letter in "coverage" */
static void
joins_part(struct typeface *f, uint32_t *last, struct from s, int *work)
{
	struct from all = s, cover;
	int kind, n, i, count, at = 0;

	if (num(&s, 2) != 1)
		return;
	cover = rest(all, num(&s, 2));
	count = (int)num(&s, 2);
	kind = (int)num(&cover, 2);
	for (n = (int)num(&cover, 2); n > 0 && !cover.bad; n--) {
		int first = (int)num(&cover, 2), end = first;

		if (kind == 2) {
			end = (int)num(&cover, 2);
			at = (int)num(&cover, 2);
		}
		for (; first <= end && at < count; first++, at++) {
			struct from set = rest(all, 6 + (size_t)at * 2), list;

			set = list = rest(all, num(&set, 2));
			for (i = (int)num(&list, 2); i > 0 && !list.bad; i--) {
				if (--*work < 0)
					return;
				join_add(f, last, first, rest(set, num(&list,
				    2)));
			}
			if (--*work < 0)
				return;
		}
	}
}

/* A file that stays: only remember where things are. */
static bool
glyphs_later(struct typeface *f, const struct tables *all, bool wide)
{
	struct from glyf = table(all, TAG('g', 'l', 'y', 'f'), NULL), loca =
	    table(all, TAG('l', 'o', 'c', 'a'), NULL);

	if (glyf.bad || loca.bad)
		return false;
	f->glyf = glyf.p;
	f->glyf_n = (size_t)(glyf.end - glyf.p);
	f->loca = loca.p;
	f->loca_n = (size_t)(loca.end - loca.p);
	f->wide_loca = wide;
	f->read = xcalloc((size_t)f->count, 1);
	return true;
}

static void
glyph_need(const struct typeface *is, int glyph)
{
	/* It's only what's known about it that changes. */
	struct typeface *f = (struct typeface *)(uintptr_t)is;
	struct from loca = { f->loca, f->loca + f->loca_n, false }, s;
	int bytes = f->wide_loca ? 4 : 2;
	size_t at, next;

	if (f->read == NULL || f->read[glyph])
		return;
	f->read[glyph] = 1;
	loca = rest(loca, (size_t)glyph * (size_t)bytes);
	at = num(&loca, bytes) * (bytes == 4 ? 1u : 2u);
	next = num(&loca, bytes) * (bytes == 4 ? 1u : 2u);
	if (loca.bad || next <= at)
		return;
	s = part((struct from){ f->glyf, f->glyf + f->glyf_n, false }, at, next -
	    at);
	if (s.bad || !glyph_read(f, &f->glyph[glyph], s))
		f->glyph[glyph] = (struct glyph){ 0 };
}

/* From GSUB: only what's always on, and only what joins letters. */
static void
joins_read(struct typeface *f, struct from s)
{
	struct from all = s, features, lookups;
	uint32_t *last;
	uint8_t *on;
	int i, k, n, count, work = 4 * JOINS_MOST;

	s = rest(all, 6);
	features = rest(all, num(&s, 2));
	lookups = rest(all, num(&s, 2));
	if (s.bad || features.bad || lookups.bad)
		return;
	s = lookups;
	count = (int)num(&s, 2);
	on = xcalloc((size_t)count + 1, 1);
	s = features;
	for (n = (int)num(&s, 2); n > 0 && !s.bad; n--) {
		uint32_t tag = num(&s, 4);
		struct from one = rest(features, num(&s, 2));

		if (tag != TAG('l', 'i', 'g', 'a') && tag != TAG('r', 'l', 'i',
		    'g') && tag != TAG('c', 'l', 'i', 'g') && !(tag == TAG('c',
		    'c', 'm', 'p') && f->pictures != NULL))
			continue;
		num(&one, 2);
		for (i = (int)num(&one, 2); i > 0 && !one.bad && --work > 0;
		    i--) {
			k = (int)num(&one, 2);
			if (k < count)
				on[k] = 1;
		}
	}
	last = xcalloc((size_t)f->count, sizeof(*last));
	for (k = 0; k < count && work > 0; k++) {
		struct from one = rest(lookups, 2 + (size_t)k * 2), all_one;
		int kind;

		if (!on[k])
			continue;
		one = all_one = rest(lookups, num(&one, 2));
		kind = (int)num(&one, 2);
		num(&one, 2);
		for (i = (int)num(&one, 2); i > 0 && !one.bad && --work > 0;
		    i--) {
			struct from t = rest(all_one, num(&one, 2)), was = t;
			int what = kind;

			if (kind == 7 && num(&t, 2) == 1) {	/* farther */
				what = (int)num(&t, 2);
				was = rest(was, num(&t, 4));
			}
			if (what == 4 && !was.bad)
				joins_part(f, last, was, &work);
		}
	}
	free(last);
	free(on);
}

/* Many letters in one file, from thin to bold: what's there without choosing
 * should be a usual one. */
static bool
too_thin(struct from s)
{
	struct from all = s;
	size_t at, size;
	int n;

	num(&s, 4);
	at = num(&s, 2);
	num(&s, 2);
	n = (int)num(&s, 2);
	size = num(&s, 2);
	for (; n > 0 && !s.bad; n--, at += size) {
		struct from axis = rest(all, at);

		if (num(&axis, 4) == TAG('w', 'g', 'h', 't')) {
			num(&axis, 4);
			return num(&axis, 4) >> 16 < 300;
		}
	}
	return false;
}

static struct typeface *
read_tables(const struct tables *all, bool stays)
{
	static unsigned last;
	struct from head = table(all, TAG('h', 'e', 'a', 'd'), NULL), hhea =
	    table(all, TAG('h', 'h', 'e', 'a'), NULL), maxp = table(all,
	    TAG('m', 'a', 'x', 'p'), NULL), hmtx, os2 = table(all, TAG('O', 'S',
	    '/', '2'), NULL), fvar = table(all, TAG('f', 'v', 'a', 'r'), NULL),
	    s;
	struct typeface *f;
	bool changed = false, wide, ok;
	int i, n, was = 0;

	if (head.bad || hhea.bad || maxp.bad || (!fvar.bad && too_thin(fvar)))
		return NULL;
	f = xcalloc(1, sizeof(*f));
	f->id = ++last;
	s = rest(head, 18);
	f->em = (int)num(&s, 2);
	s = rest(head, 50);
	wide = num(&s, 2) != 0;
	s = rest(maxp, 4);
	f->count = (int)num(&s, 2);
	if (f->em < 16 || f->count == 0) {
		free(f);
		return NULL;
	}
	s = rest(hhea, 4);
	f->up = (float)sign(&s);
	f->down = (float)-sign(&s);
	f->gap = (float)sign(&s);
	s = rest(os2, 4);
	f->bold = !os2.bad && num(&s, 2) >= 600;
	s = rest(os2, 62);
	i = os2.bad ? 0 : (int)num(&s, 2);
	f->italic = (i & 0x201) != 0;
	if ((i & 128) != 0) {
		s = rest(os2, 68);
		f->up = (float)sign(&s);
		f->down = (float)-sign(&s);
		f->gap = (float)sign(&s);
	} else if (f->up == 0 && f->down == 0) {
		s = rest(os2, 74);
		f->up = (float)num(&s, 2);
		f->down = (float)num(&s, 2);
	}
	f->up /= (float)f->em;
	f->down /= (float)f->em;
	f->gap = fmaxf(f->gap / (float)f->em, 0);
	s = rest(hhea, 34);
	n = (int)num(&s, 2);
	hmtx = table(all, TAG('h', 'm', 't', 'x'), &changed);
	f->wide = xcalloc((size_t)f->count, sizeof(*f->wide));
	if (changed)
		num(&hmtx, 1);
	for (i = 0; i < f->count; i++) {
		if (i < n) {
			was = (int)num(&hmtx, 2);
			if (!changed && i < n)
				num(&hmtx, 2);
		}
		f->wide[i] = (uint16_t)was;
	}
	f->glyph = xcalloc((size_t)f->count, sizeof(*f->glyph));
	changed = false;
	s = table(all, TAG('g', 'l', 'y', 'f'), &changed);
	if (s.bad) {
		s = table(all, TAG('C', 'F', 'F', ' '), NULL);
		if (!s.bad)
			f->cff = cff_read(s.p, (size_t)(s.end - s.p), f->count,
			    stays);
		changed = false;
	}
	s = table(all, TAG('C', 'B', 'D', 'T'), NULL);
	if (stays && !s.bad) {
		struct from p = table(all, TAG('C', 'B', 'L', 'C'), NULL);

		if (!p.bad) {
			f->pictures = s.p;
			f->pictures_n = (size_t)(s.end - s.p);
			f->places = p.p;
			f->places_n = (size_t)(p.end - p.p);
		}
	}
	s = table(all, TAG('g', 'l', 'y', 'f'), NULL);
	ok = map_find(f, table(all, TAG('c', 'm', 'a', 'p'), NULL)) &&
	    (f->cff != NULL || (changed ? glyphs_unpack(f, s) : stays ?
	    glyphs_later(f, all, wide) : glyphs_read(f, all, wide)) ||
	    f->pictures != NULL) &&
	    f->up + f->down > 0 && f->up < 8 && f->down < 8 && f->down > -4;
	if (ok)
		joins_read(f, table(all, TAG('G', 'S', 'U', 'B'), NULL));
	f->size = sizeof(*f) + cff_size(f->cff) + f->joins_room * sizeof(*f->join) +
	    f->parts_room * sizeof(*f->parts) + (f->join_first != NULL ?
	    (size_t)f->count * sizeof(*f->join_first) : 0) + f->map_n + (size_t)f->count * (sizeof(*f->wide) +
	    sizeof(*f->glyph)) + f->points_room * sizeof(*f->point) +
	    f->pieces_room * sizeof(*f->piece);
	if (ok)
		return f;
	typeface_free(f);
	return NULL;
}

static struct typeface *
read_woff2(struct from s)
{
	static const char known[] = "cmapheadhheahmtxmaxpnameOS/2postcvt fpgm"
	    "glyflocaprepCFF VORGEBDTEBLCgasphdmxkernLTSHPCLTVDMXvheavmtxBASE"
	    "GDEFGPOSGSUBEBSCJSTFMATHCBDTCBLCCOLRCPALSVG sbixacntavarbdatbloc"
	    "bslncvarfdscfeatfmtxfvargvarhstyjustlcarmortmorxopbdproptrakZapf"
	    "SilfGlatGlocFeatSill";
	struct from all = s;
	struct tables t = { .n = 0 };
	struct typeface *f = NULL;
	struct buf out = { 0 };
	uint32_t size[COUNT(t.t)], packed;
	size_t at, most = 0;
	int i, n;

	num(&s, 4);
	if (num(&s, 4) == TAG('t', 't', 'c', 'f'))
		return NULL;		/* several fonts */
	num(&s, 4);
	n = (int)num(&s, 2);
	num(&s, 2);
	num(&s, 4);
	packed = num(&s, 4);
	s = rest(all, 48);
	if (n > COUNT(t.t))
		return NULL;
	for (i = 0; i < n; i++) {
		uint32_t flags = num(&s, 1), how = flags >> 6, tag;
		bool glyf;

		if ((flags & 63) == 63)
			tag = num(&s, 4);
		else {
			const char *k = known + (flags & 63) * 4;

			tag = TAG(k[0], k[1], k[2], k[3]);
		}
		glyf = tag == TAG('g', 'l', 'y', 'f') || tag == TAG('l', 'o',
		    'c', 'a');
		t.t[i].tag = tag;
		t.t[i].changed = glyf ? how != 3 : how != 0;
		size[i] = long_num(&s);
		if (t.t[i].changed)
			size[i] = long_num(&s);
		most += size[i];
	}
	s = part(s, 0, packed);
	if (s.bad || most > FONT_MOST)
		return NULL;
	brotli(s.p, (size_t)(s.end - s.p), &out, most);
	s = (struct from){ (const uint8_t *)out.p, (const uint8_t *)out.p +
	    out.n, false };
	/* What isn't there stays bad. */
	for (i = 0, at = 0; i < n; at += size[i++])
		t.t[i].is = part(s, at, size[i]);
	t.n = n;
	f = read_tables(&t, false);
	buf_free(&out);
	return f;
}

static struct typeface *
read_woff(struct from s)
{
	struct from all = s;
	struct tables t = { .n = 0 };
	struct buf out[COUNT(t.t)] = { { 0 } };
	struct typeface *f = NULL;
	size_t most = 0;
	int i, n;

	s = rest(all, 12);
	n = (int)num(&s, 2);
	s = rest(all, 44);
	if (n > COUNT(t.t))
		return NULL;
	for (i = 0; i < n; i++) {
		uint32_t at, packed, size;

		t.t[i].tag = num(&s, 4);
		at = num(&s, 4);
		packed = num(&s, 4);
		size = num(&s, 4);
		num(&s, 4);
		t.t[i].is = part(all, at, packed);
		most += size;
		if (s.bad || most > FONT_MOST)
			break;
		if (packed >= size || t.t[i].is.bad)
			continue;
		if (!inflate(t.t[i].is.p, packed, INFLATE_ZLIB, &out[i], size))
			t.t[i].is.bad = true;
		else
			t.t[i].is = (struct from){ (const uint8_t *)out[i].p,
			    (const uint8_t *)out[i].p + out[i].n, false };
	}
	if (i == n) {
		t.n = n;
		f = read_tables(&t, false);
	}
	for (i = 0; i < n; i++)
		buf_free(&out[i]);
	return f;
}

struct typeface *
typeface_read(const uint8_t *data, size_t n)
{
	struct from all = { data, data + n, false }, s = all;
	struct tables t = { .n = 0 };
	int i, count;

	switch (num(&s, 4)) {
	case TAG('w', 'O', 'F', '2'):
		return read_woff2(all);
	case TAG('w', 'O', 'F', 'F'):
		return read_woff(all);
	case 0x00010000:
	case TAG('t', 'r', 'u', 'e'):
	case TAG('O', 'T', 'T', 'O'):
		break;
	default:
		return NULL;
	}
	count = (int)num(&s, 2);
	s = rest(all, 12);
	for (i = 0; i < count && i < COUNT(t.t) && !s.bad; i++) {
		uint32_t at;

		t.t[i].tag = num(&s, 4);
		num(&s, 4);
		at = num(&s, 4);
		t.t[i].is = part(all, at, num(&s, 4));
	}
	t.n = i;
	return read_tables(&t, false);
}

/* The one in a file that's called that, if it's a collection */
static bool
tables_of(const uint8_t *data, size_t n, int at, struct tables *t)
{
	struct from all = { data, data + n, false }, s = all;
	uint32_t kind = num(&s, 4);
	int i, count;

	t->n = 0;
	if (kind == TAG('t', 't', 'c', 'f')) {
		num(&s, 4);
		count = (int)num(&s, 4);
		if (at < 0 || at >= count || at > 1000)
			return false;
		s = rest(s, (size_t)at * 4);
		s = rest(all, num(&s, 4));
		kind = num(&s, 4);
	}
	if (kind != 0x00010000 && kind != TAG('t', 'r', 'u', 'e') && kind !=
	    TAG('O', 'T', 'T', 'O'))
		return false;
	count = (int)num(&s, 2);
	s = rest(s, 6);
	for (i = 0; i < count && i < COUNT(t->t) && !s.bad; i++) {
		uint32_t from;

		t->t[i].tag = num(&s, 4);
		t->t[i].changed = false;
		num(&s, 4);
		from = num(&s, 4);
		t->t[i].is = part(all, from, num(&s, 4));
	}
	t->n = i;
	return !s.bad;
}

struct typeface *
typeface_open(const uint8_t *data, size_t n, int at)
{
	struct tables t;

	return tables_of(data, n, at, &t) ? read_tables(&t, true) : NULL;
}

bool
typeface_covers(const uint8_t *data, size_t n, int at, uint32_t ch)
{
	struct typeface f = { .count = 65536 };
	struct tables t;
	bool is = tables_of(data, n, at, &t) && map_find(&f, table(&t, TAG('c',
	    'm', 'a', 'p'), NULL)) && typeface_find(&f, ch) != 0;

	free(f.map);
	return is;
}

void
typeface_free(struct typeface *f)
{
	if (f == NULL)
		return;
	cff_free(f->cff);
	free(f->glyph);
	free(f->read);
	free(f->wide);
	free(f->point);
	free(f->piece);
	free(f->map);
	free(f->join_first);
	free(f->join);
	free(f->parts);
	free(f);
}

size_t
typeface_size(const struct typeface *f)
{
	return f->size;
}

unsigned
typeface_id(const struct typeface *f)
{
	return f->id;
}

bool
typeface_bold(const struct typeface *f)
{
	return f->bold;
}

bool
typeface_italic(const struct typeface *f)
{
	return f->italic;
}

int
typeface_find(const struct typeface *f, uint32_t ch)
{
	int g = map_get(f, ch);

	if (g == 0 && f->signs && ch < 256)
		g = map_get(f, 0xf000 + ch);
	return g > 0 && g < f->count ? g : 0;
}

bool
typeface_joins(const struct typeface *f, int glyph)
{
	return f->join_first != NULL && glyph >= 0 && glyph < f->count &&
	    f->join_first[glyph] != 0;
}

int
typeface_join(const struct typeface *f, int *glyph, const int *more, int n)
{
	uint32_t at;
	int i;

	if (!typeface_joins(f, *glyph))
		return 0;
	for (at = f->join_first[*glyph]; at != 0; at = f->join[at].next) {
		const struct join *j = &f->join[at];

		for (i = 0; i < j->n && i < n && more[i] ==
		    f->parts[j->from + (size_t)i]; i++)
			;
		if (i == j->n) {
			*glyph = j->glyph;
			return i;
		}
	}
	return 0;
}

float
typeface_wide(const struct typeface *f, int glyph)
{
	return glyph >= 0 && glyph < f->count ? (float)f->wide[glyph] / (float)
	    f->em : 0;
}

void
typeface_high(const struct typeface *f, float *up, float *down, float *gap)
{
	*up = f->up;
	*down = f->down;
	*gap = f->gap;
}

/* ---- Outlines ---- */

/* A contour. Between two points that aren't on the curve is one that is. */
static void
contour(const struct point *p, int n, const float *m, struct shape *s)
{
	float at[2] = { 0 }, off[2] = { 0 }, start[2];
	bool has = false;
	int i, first;

	for (first = 0; first < n && !p[first].on; first++)
		;
#define PLACE(to, q) do { \
	float px = (q).x, py = (q).y; \
	(to)[0] = m[0] * px + m[2] * py + m[4]; \
	(to)[1] = m[1] * px + m[3] * py + m[5]; \
} while (0)
	if (first == n) {			/* none is */
		float a[2], b[2];

		PLACE(a, p[0]);
		PLACE(b, p[n - 1]);
		start[0] = (a[0] + b[0]) / 2;
		start[1] = (a[1] + b[1]) / 2;
		first = n - 1;
	} else
		PLACE(start, p[first]);
	shape_move(s, start[0], start[1]);
	for (i = 1; i <= n; i++) {
		const struct point *q = &p[(first + i) % n];

		if (i == n && q->on)
			break;
		PLACE(at, *q);
		if (q->on) {
			if (has)
				shape_quad(s, off[0], off[1], at[0], at[1]);
			else
				shape_line(s, at[0], at[1]);
			has = false;
			continue;
		}
		if (has)
			shape_quad(s, off[0], off[1], (off[0] + at[0]) / 2,
			    (off[1] + at[1]) / 2);
		off[0] = at[0];
		off[1] = at[1];
		has = true;
	}
	if (has)
		shape_quad(s, off[0], off[1], start[0], start[1]);
	shape_close(s);
#undef PLACE
}

static void
outline(const struct typeface *f, int glyph, const float *m, struct shape *s,
    int deep, int *left)
{
	const struct glyph *g;
	uint32_t i, from;

	if (glyph < 0 || glyph >= f->count || deep > DEEP_MOST || --*left < 0)
		return;
	if (f->cff != NULL) {
		cff_shape(f->cff, glyph, m, s);
		return;
	}
	glyph_need(f, glyph);
	g = &f->glyph[glyph];
	if (g->made) {
		for (i = 0; i < g->n; i++) {
			const struct piece *p = &f->piece[g->from + i];
			float k[6];

			k[0] = m[0] * p->m[0] + m[2] * p->m[1];
			k[1] = m[1] * p->m[0] + m[3] * p->m[1];
			k[2] = m[0] * p->m[2] + m[2] * p->m[3];
			k[3] = m[1] * p->m[2] + m[3] * p->m[3];
			k[4] = m[0] * p->x + m[2] * p->y + m[4];
			k[5] = m[1] * p->x + m[3] * p->y + m[5];
			outline(f, p->glyph, k, s, deep + 1, left);
		}
		return;
	}
	for (i = 0, from = 0; i < g->n; i++)
		if (f->point[g->from + i].end) {
			contour(&f->point[g->from + from], (int)(i - from + 1),
			    m, s);
			from = i + 1;
		}
}

void
typeface_shape(const struct typeface *f, int glyph, float size, float x,
    float y, struct shape *s)
{
	float by = size / (float)f->em;
	int left = PIECES_MOST;

	outline(f, glyph, (const float[]){ by, 0, 0, -by, x, y }, s, 0, &left);
}

/* ---- Letters that are pictures ---- */

bool
typeface_pictures(const struct typeface *f)
{
	return f->pictures != NULL;
}

/* Where a glyph's picture is, among those of one size. It can say there how
 * large it is, too. */
static bool
picture_place(struct from all, uint32_t lists, int count, int glyph, int *how,
    uint32_t *at, uint32_t *n, struct from *sizes)
{
	struct from s = rest(all, lists), t, head;
	int first, last, kind, i, k;
	uint32_t from, size;

	for (; count > 0 && !s.bad; count--) {
		first = (int)num(&s, 2);
		last = (int)num(&s, 2);
		from = num(&s, 4);
		if (glyph < first || glyph > last)
			continue;
		head = t = rest(all, (size_t)lists + from);
		kind = (int)num(&t, 2);
		*how = (int)num(&t, 2);
		from = num(&t, 4);
		*sizes = (struct from){ NULL, NULL, true };
		i = glyph - first;
		switch (kind) {
		case 1:
		case 3:
			k = kind == 1 ? 4 : 2;
			t = rest(t, (size_t)i * (size_t)k);
			*at = num(&t, k);
			*n = num(&t, k) - *at;
			break;
		case 2:
		case 5:
			size = num(&t, 4);
			*sizes = t;
			t = rest(t, 8);
			if (kind == 5) {
				k = (int)num(&t, 4);
				for (i = 0; i < k && !t.bad && (int)num(&t, 2)
				    != glyph; i++)
					;
				if (i >= k)
					return false;
			}
			*at = (uint32_t)i * size;
			*n = size;
			break;
		case 4:
			k = (int)num(&t, 4);
			for (i = 0; i < k && !t.bad; i++) {
				bool is = (int)num(&t, 2) == glyph;

				*at = num(&t, 2);
				if (is)
					break;
			}
			if (i >= k)
				return false;
			num(&t, 2);
			*n = num(&t, 2) - *at;
			break;
		default:
			return false;
		}
		*at += from;
		return !t.bad && !head.bad;
	}
	return false;
}

bool
typeface_picture(const struct typeface *f, int glyph, struct pictured *p)
{
	struct from all = { f->places, f->places + f->places_n, false }, s, t,
	    sizes;
	uint32_t at, n, most, lists;
	int i, count, how, first, last, size, parts;
	bool found = false;

	if (f->pictures == NULL)
		return false;
	s = rest(all, 4);
	count = (int)num(&s, 4);
	*p = (struct pictured){ .size = 0 };
	for (i = 0; i < count && i < 100 && !s.bad; i++) {
		t = rest(all, 8 + (size_t)i * 48);
		lists = num(&t, 4);
		num(&t, 4);
		parts = (int)num(&t, 4);
		t = rest(t, 28);
		first = (int)num(&t, 2);
		last = (int)num(&t, 2);
		num(&t, 1);
		size = (int)num(&t, 1);
		/* The largest one: they're made smaller. */
		if (t.bad || glyph < first || glyph > last || size <= p->size ||
		    !picture_place(all, lists, parts, glyph, &how, &at, &n,
		    &sizes))
			continue;
		t = part((struct from){ f->pictures, f->pictures +
		    f->pictures_n, false }, at, n);
		if (how == 17 || how == 18)
			sizes = t;
		else if (how != 19)
			continue;
		num(&sizes, 2);
		p->x = (int8_t)num(&sizes, 1);
		p->y = (int8_t)num(&sizes, 1);
		p->wide = (int)num(&sizes, 1);
		t = rest(t, how == 17 ? 5 : how == 18 ? 8 : 0);
		most = num(&t, 4);
		t = part(t, 0, most);
		if (t.bad || sizes.bad)
			continue;
		p->size = size;
		p->data = t.p;
		p->n = most;
		found = true;
	}
	return found;
}
