/* SPDX-License-Identifier: 0BSD */
/* Letters made of cubic curves: the "Compact Font Format" in OpenType, from
 * Adobe's Technical Notes 5176 and 5177. Hints are only skipped. */
#include "typeface.h"

#include <stdlib.h>
#include <string.h>

enum {
	STACK = 64,
	SUBS_DEEP = 10,
	STEPS_MOST = 100 * 1000,	/* for one letter */
	DICTS_MOST = 256,
};

struct bytes {
	const uint8_t *p, *end;
	bool bad;
};

struct list {				/* an INDEX */
	const uint8_t *at, *data;	/* where they begin; one before them */
	uint32_t n;
	int size;			/* of a number in "at" */
};

struct cff {
	const uint8_t *all;
	uint8_t *copy;			/* to be freed, or NULL */
	size_t size;
	struct list letters, shared;
	struct list own[DICTS_MOST];	/* subroutines, for each FD */
	int nown;
	const uint8_t *chosen;		/* FDSelect, or NULL */
};

static uint32_t
num(struct bytes *b, int n)
{
	uint32_t v = 0;

	if (b->end - b->p < n) {
		b->bad = true;
		b->p = b->end;
		return 0;
	}
	while (n-- > 0)
		v = v << 8 | *b->p++;
	return v;
}

static struct bytes
from(const struct cff *c, uint32_t at)
{
	if (at >= c->size)
		return (struct bytes){ c->all, c->all, true };
	return (struct bytes){ c->all + at, c->all + c->size, false };
}

/* Read one, and go on to what's after it. */
static struct list
list_read(struct bytes *b)
{
	struct list l = { 0 };
	size_t room;
	uint32_t last;

	l.n = num(b, 2);
	if (l.n == 0)
		return l;
	l.size = (int)num(b, 1);
	room = (size_t)(l.n + 1) * (size_t)l.size;
	if (b->bad || l.size < 1 || l.size > 4 || (size_t)(b->end - b->p) <
	    room) {
		b->bad = true;
		return (struct list){ 0 };
	}
	l.at = b->p;
	l.data = b->p + room - 1;
	b->p += room - (size_t)l.size;
	last = num(b, l.size);
	if (last < 1 || (size_t)(b->end - b->p) < last - 1) {
		b->bad = true;
		return (struct list){ 0 };
	}
	b->p += last - 1;
	return l;
}

static struct bytes
list_get(const struct cff *c, const struct list *l, uint32_t i)
{
	struct bytes b = { c->all, c->all, true }, s;
	uint32_t a, z;

	if (i >= l->n)
		return b;
	s = (struct bytes){ l->at + (size_t)i * (size_t)l->size, c->all +
	    c->size, false };
	a = num(&s, l->size);
	z = num(&s, l->size);
	if (a < 1 || z < a || z > (size_t)(c->all + c->size - l->data))
		return b;
	return (struct bytes){ l->data + a, l->data + z, false };
}

/* What a DICT says for something: n numbers. The parts after a point don't
 * matter for what's needed here. */
static bool
dict_get(struct bytes d, int want, int32_t *v, int n)
{
	int32_t stack[STACK];
	int k = 0;

	while (d.p < d.end) {
		int b = *d.p++;

		if (b <= 21) {
			if (b == 12)
				b = 1200 + (int)num(&d, 1);
			if (b == want && k >= n) {
				memcpy(v, stack + k - n, sizeof(*v) *
				    (size_t)n);
				return true;
			}
			k = 0;
			continue;
		}
		if (k == STACK)
			k--;
		if (b == 28)
			stack[k++] = (int16_t)num(&d, 2);
		else if (b == 29)
			stack[k++] = (int32_t)num(&d, 4);
		else if (b == 30) {
			while (d.p < d.end && (*d.p >> 4) != 15 && (*d.p & 15)
			    != 15)
				d.p++;
			d.p += d.p < d.end;
			stack[k++] = 0;
		} else if (b >= 32 && b <= 246)
			stack[k++] = b - 139;
		else if (b >= 247 && b <= 250)
			stack[k++] = (b - 247) * 256 + (int)num(&d, 1) + 108;
		else if (b >= 251 && b <= 254)
			stack[k++] = -(b - 251) * 256 - (int)num(&d, 1) - 108;
	}
	return false;
}

/* The subroutines that belong to a DICT's letters */
static struct list
own_read(const struct cff *c, struct bytes dict)
{
	int32_t v[2], at;
	struct bytes b;

	if (!dict_get(dict, 18, v, 2) || v[0] < 0 || v[1] < 0)
		return (struct list){ 0 };
	b = from(c, (uint32_t)v[1]);
	if (b.bad || b.end - b.p < v[0])
		return (struct list){ 0 };
	b.end = b.p + v[0];
	if (!dict_get(b, 19, &at, 1) || at <= 0)
		return (struct list){ 0 };
	b = from(c, (uint32_t)v[1] + (uint32_t)at);
	return list_read(&b);
}

struct cff *
cff_read(const uint8_t *data, size_t n, int count, bool stays)
{
	struct cff *c = xcalloc(1, sizeof(*c));
	struct bytes b, top;
	struct list l;
	int32_t v, kind = 2;
	uint32_t i;

	if (stays)
		c->all = data;
	else {
		c->copy = xmalloc(n + 1);
		memcpy(c->copy, data, n);
		c->all = c->copy;
	}
	c->size = n;
	b = from(c, 0);
	if (num(&b, 1) != 1)
		goto bad;
	num(&b, 1);
	b = from(c, num(&b, 1));
	list_read(&b);			/* names */
	l = list_read(&b);
	top = list_get(c, &l, 0);
	list_read(&b);			/* strings */
	c->shared = list_read(&b);
	if (b.bad || top.bad || !dict_get(top, 17, &v, 1) || v <= 0)
		goto bad;
	dict_get(top, 1206, &kind, 1);
	if (kind != 2)
		goto bad;
	b = from(c, (uint32_t)v);
	c->letters = list_read(&b);
	if (c->letters.n == 0 || (int)c->letters.n < count)
		goto bad;
	if (dict_get(top, 1236, &v, 1) && v > 0) {
		/* Several fonts in one, and which one each letter is of */
		b = from(c, (uint32_t)v);
		l = list_read(&b);
		for (i = 0; i < l.n && i < DICTS_MOST; i++)
			c->own[i] = own_read(c, list_get(c, &l, i));
		c->nown = (int)i;
		if (dict_get(top, 1237, &v, 1) && v > 0 && !from(c,
		    (uint32_t)v).bad)
			c->chosen = c->all + v;
	} else {
		c->own[0] = own_read(c, top);
		c->nown = 1;
	}
	return c;
bad:
	cff_free(c);
	return NULL;
}

void
cff_free(struct cff *c)
{
	if (c == NULL)
		return;
	free(c->copy);
	free(c);
}

size_t
cff_size(const struct cff *c)
{
	return c == NULL ? 0 : (c->copy != NULL ? c->size : 0) + sizeof(*c);
}

static int
choose(const struct cff *c, int glyph)
{
	struct bytes b;
	int n, fd = 0;

	if (c->chosen == NULL)
		return 0;
	b = (struct bytes){ c->chosen, c->all + c->size, false };
	if (num(&b, 1) == 0) {
		if (b.end - b.p <= glyph)
			return 0;
		return b.p[glyph];
	}
	for (n = (int)num(&b, 2); n > 0 && !b.bad; n--) {
		if ((int)num(&b, 2) > glyph)
			break;
		fd = (int)num(&b, 1);
	}
	return fd;
}

struct pen {
	const struct cff *c;
	const struct list *own;
	const float *m;
	struct shape *s;
	float v[STACK], x, y;
	int n, hints, left;
	bool open, done;
};

static void
go(struct pen *k, float dx, float dy, float *at)
{
	const float *m = k->m;

	k->x += dx;
	k->y += dy;
	at[0] = m[0] * k->x + m[2] * k->y + m[4];
	at[1] = m[1] * k->x + m[3] * k->y + m[5];
}

static void
move(struct pen *k, float dx, float dy)
{
	float at[2];

	if (k->open)
		shape_close(k->s);
	k->open = true;
	go(k, dx, dy, at);
	shape_move(k->s, at[0], at[1]);
}

static void
line(struct pen *k, float dx, float dy)
{
	float at[2];

	if (!k->open)
		move(k, 0, 0);
	go(k, dx, dy, at);
	shape_line(k->s, at[0], at[1]);
}

static void
curve(struct pen *k, float dx1, float dy1, float dx2, float dy2, float dx3,
    float dy3)
{
	float a[2], b[2], c[2];

	if (!k->open)
		move(k, 0, 0);
	go(k, dx1, dy1, a);
	go(k, dx2, dy2, b);
	go(k, dx3, dy3, c);
	shape_cubic(k->s, a[0], a[1], b[0], b[1], c[0], c[1]);
}

/* vhcurveto and hvcurveto: they begin and end straight, by turns. */
static void
turns(struct pen *k, bool across)
{
	const float *v = k->v;
	int i;

	for (i = 0; i + 4 <= k->n; i += 4, across = !across) {
		float last = k->n - i == 5 ? v[i + 4] : 0;

		if (across)
			curve(k, v[i], 0, v[i + 1], v[i + 2], last, v[i + 3]);
		else
			curve(k, 0, v[i], v[i + 1], v[i + 2], v[i + 3], last);
	}
}

/* Those with a 12 before them */
static void
more(struct pen *k, int op)
{
	float *v = k->v, dx, dy;
	int i;

	switch (op) {
	case 34:				/* hflex */
		if (k->n >= 7) {
			curve(k, v[0], 0, v[1], v[2], v[3], 0);
			curve(k, v[4], 0, v[5], -v[2], v[6], 0);
		}
		break;
	case 35:				/* flex */
		if (k->n >= 12) {
			curve(k, v[0], v[1], v[2], v[3], v[4], v[5]);
			curve(k, v[6], v[7], v[8], v[9], v[10], v[11]);
		}
		break;
	case 36:				/* hflex1 */
		if (k->n >= 9) {
			curve(k, v[0], v[1], v[2], v[3], v[4], 0);
			curve(k, v[5], 0, v[6], v[7], v[8], -(v[1] + v[3] +
			    v[7]));
		}
		break;
	case 37:				/* flex1 */
		if (k->n < 11)
			break;
		for (dx = dy = 0, i = 0; i < 10; i += 2) {
			dx += v[i];
			dy += v[i + 1];
		}
		curve(k, v[0], v[1], v[2], v[3], v[4], v[5]);
		if (dx * dx > dy * dy)
			curve(k, v[6], v[7], v[8], v[9], v[10], -dy);
		else
			curve(k, v[6], v[7], v[8], v[9], -dx, v[10]);
		break;
	case 9:
		if (k->n > 0 && v[k->n - 1] < 0)
			v[k->n - 1] = -v[k->n - 1];
		return;
	case 14:
		if (k->n > 0)
			v[k->n - 1] = -v[k->n - 1];
		return;
	case 18:
		k->n -= k->n > 0;
		return;
	case 10: case 11: case 12: case 24:
		if (k->n < 2)
			return;
		k->n--;
		if (op == 10)
			v[k->n - 1] += v[k->n];
		else if (op == 11)
			v[k->n - 1] -= v[k->n];
		else if (op == 24)
			v[k->n - 1] *= v[k->n];
		else if (v[k->n] != 0)
			v[k->n - 1] /= v[k->n];
		return;
	default:
		break;
	}
	k->n = 0;
}

static void
run(struct pen *k, struct bytes b, int deep)
{
	float *v = k->v;
	int i;

	while (b.p < b.end && !k->done && --k->left > 0) {
		int op = *b.p++;

		if (op == 28 || op >= 32) {
			float x;

			if (op == 28)
				x = (int16_t)num(&b, 2);
			else if (op <= 246)
				x = (float)(op - 139);
			else if (op <= 250)
				x = (float)((op - 247) * 256 + (int)num(&b, 1) +
				    108);
			else if (op <= 254)
				x = (float)(-(op - 251) * 256 - (int)num(&b, 1)
				    - 108);
			else
				x = (float)(int32_t)num(&b, 4) / 65536;
			if (k->n < STACK)
				v[k->n++] = x;
			continue;
		}
		switch (op) {
		case 1: case 3: case 18: case 23:	/* hints */
			k->hints += k->n / 2;
			break;
		case 19: case 20:
			k->hints += k->n / 2;
			num(&b, (k->hints + 7) / 8);
			break;
		case 21:
			if (k->n >= 2)
				move(k, v[k->n - 2], v[k->n - 1]);
			break;
		case 22:
			if (k->n >= 1)
				move(k, v[k->n - 1], 0);
			break;
		case 4:
			if (k->n >= 1)
				move(k, 0, v[k->n - 1]);
			break;
		case 5:
			for (i = 0; i + 2 <= k->n; i += 2)
				line(k, v[i], v[i + 1]);
			break;
		case 6: case 7:
			for (i = 0; i < k->n; i++)
				if ((op == 6) == (i % 2 == 0))
					line(k, v[i], 0);
				else
					line(k, 0, v[i]);
			break;
		case 8: case 24:
			for (i = 0; i + 6 <= k->n; i += 6)
				curve(k, v[i], v[i + 1], v[i + 2], v[i + 3],
				    v[i + 4], v[i + 5]);
			if (op == 24 && i + 2 <= k->n)
				line(k, v[i], v[i + 1]);
			break;
		case 25:
			for (i = 0; i + 8 <= k->n; i += 2)
				line(k, v[i], v[i + 1]);
			if (i + 6 <= k->n)
				curve(k, v[i], v[i + 1], v[i + 2], v[i + 3],
				    v[i + 4], v[i + 5]);
			break;
		case 26: case 27: {
			float side = k->n % 4 != 0 ? v[0] : 0;

			for (i = k->n % 4 != 0; i + 4 <= k->n; i += 4) {
				if (op == 26)
					curve(k, side, v[i], v[i + 1], v[i + 2],
					    0, v[i + 3]);
				else
					curve(k, v[i], side, v[i + 1], v[i + 2],
					    v[i + 3], 0);
				side = 0;
			}
			break;
		}
		case 30: case 31:
			turns(k, op == 31);
			break;
		case 10: case 29: {
			const struct list *l = op == 10 ? k->own :
			    &k->c->shared;
			struct bytes sub;

			if (k->n == 0 || deep >= SUBS_DEEP)
				return;
			i = (int)v[--k->n] + (l->n < 1240 ? 107 : l->n < 33900 ?
			    1131 : 32768);
			sub = list_get(k->c, l, i < 0 ? UINT32_MAX :
			    (uint32_t)i);
			if (sub.bad)
				return;
			run(k, sub, deep + 1);
			continue;
		}
		case 11:
			return;
		case 14:
			k->done = true;
			break;
		case 12:
			more(k, (int)num(&b, 1));
			continue;
		default:
			break;
		}
		k->n = 0;
	}
}

void
cff_shape(const struct cff *c, int glyph, const float *m, struct shape *s)
{
	struct pen *k;
	struct bytes b = list_get(c, &c->letters, (uint32_t)glyph);
	int fd = choose(c, glyph);

	if (b.bad || fd >= c->nown)
		return;
	k = xcalloc(1, sizeof(*k));
	k->c = c;
	k->own = &c->own[fd];
	k->m = m;
	k->s = s;
	k->left = STEPS_MOST;
	run(k, b, 0);
	if (k->open)
		shape_close(s);
	free(k);
}
