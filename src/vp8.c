/* SPDX-License-Identifier: 0BSD */
/* VP8, written from RFC 6386. A picture is made of squares with 16 pixels on
 * each side. Each is guessed from what's next to it or from another picture,
 * and then come the differences. WebP has pictures like this too. */
#include "filmint.h"

#include <stdlib.h>
#include <string.h>

#include "bools.h"
#include "webptab.h"

/* As it's numbered in the levels of smoothing too: what's before OLD_ZERO is
 * guessed from this picture. */
enum way { WAY_DC, WAY_V, WAY_H, WAY_TM, WAY_B, OLD_ZERO, OLD_NEAREST, OLD_NEAR,
    OLD_NEW, OLD_SPLIT };
enum small_way { B_DC, B_TM, B_VE, B_HE, B_LD, B_RD, B_VR, B_VL, B_HD, B_HU };
enum { THIS, LAST, GOLDEN, OTHER };

struct move {			/* in quarters of a pixel */
	int16_t y, x;
};

struct block {			/* 16x16 pixels */
	uint8_t way, way_uv, part, from;
	bool skip, inner;	/* inner: smooth its inside too */
	union {
		uint8_t small[16];
		struct move move[16];	/* the last is the one for all */
	};
};

struct factors {
	int y[2], y2[2], uv[2];	/* the first coefficient, the others */
};

/* What goes on from one picture to the next, but may be put back */
struct odds {
	uint8_t values[4 * 8 * 3 * 11];
	uint8_t y[4], uv[3], move[2][19];
};

struct vp8 {
	int w, h, mw, mh;
	struct images images;
	struct image *now, *old[4];
	struct bools b, token[8];
	int tokens, version;
	struct odds odds, kept;
	bool keep_odds;
	struct factors f[4];
	bool key, parts, parts_map, simple, whole;
	uint8_t part_odds[3];
	int part_q[4], part_level[4];
	int level[4], sharp;
	bool smooth;
	bool adjust;
	int ref_by[4], mode_by[4];
	bool fresh[4], turned[4];
	int copy[4];
	int here, last, golden;	/* the odds of where a block is from */
	int skip;
	struct block *block;	/* with one more on the left and above */
	uint8_t *up;
	bool again;		/* there's a picture to go on from */
};

static const int dc_factor[128] = {
	4, 5, 6, 7, 8, 9, 10, 10, 11, 12, 13, 14, 15, 16, 17, 17, 18, 19, 20,
	20, 21, 21, 22, 22, 23, 23, 24, 25, 25, 26, 27, 28, 29, 30, 31, 32, 33,
	34, 35, 36, 37, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 46, 47, 48, 49,
	50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 67,
	68, 69, 70, 71, 72, 73, 74, 75, 76, 76, 77, 78, 79, 80, 81, 82, 83, 84,
	85, 86, 87, 88, 89, 91, 93, 95, 96, 98, 100, 101, 102, 104, 106, 108,
	110, 112, 114, 116, 118, 122, 124, 126, 128, 130, 132, 134, 136, 138,
	140, 143, 145, 148, 151, 154, 157
};
static const int ac_factor[128] = {
	4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22,
	23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40,
	41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58,
	60, 62, 64, 66, 68, 70, 72, 74, 76, 78, 80, 82, 84, 86, 88, 90, 92, 94,
	96, 98, 100, 102, 104, 106, 108, 110, 112, 114, 116, 119, 122, 125, 128,
	131, 134, 137, 140, 143, 146, 149, 152, 155, 158, 161, 164, 167, 170,
	173, 177, 181, 185, 189, 193, 197, 201, 205, 209, 213, 217, 221, 225,
	229, 234, 239, 245, 249, 254, 259, 264, 269, 274, 279, 284
};
static const uint8_t move_odds[2][19] = {
	{ 162, 128, 225, 146, 172, 147, 214, 39, 156, 128, 129, 132, 75, 145,
	    178, 206, 239, 254, 254 },
	{ 164, 128, 204, 170, 119, 235, 140, 230, 228, 128, 130, 130, 74, 148,
	    180, 203, 236, 254, 254 },
};
static const uint8_t move_odds_odds[2][19] = {
	{ 237, 246, 253, 253, 254, 254, 254, 254, 254, 254, 254, 254, 254, 254,
	    250, 250, 252, 254, 254 },
	{ 231, 243, 245, 253, 254, 254, 254, 254, 254, 254, 254, 254, 254, 254,
	    251, 251, 254, 254, 254 },
};

/* ---- What a picture says at its start ---- */
static int
with_sign(struct bools *b, int n)
{
	int v = number(b, n);

	return flip(b, 128) ? -v : v;
}

static int
maybe(struct bools *b, int n)
{
	return flip(b, 128) ? with_sign(b, n) : 0;
}

static int
factor(const int *table, int i)
{
	return table[i < 0 ? 0 : i > 127 ? 127 : i];
}

static int
within(int v, int most)
{
	return v < 0 ? 0 : v > most ? most : v;
}

static void
odds_start(struct odds *o)
{
	static const uint8_t y[4] = { 112, 86, 140, 37 };
	static const uint8_t uv[3] = { 162, 101, 204 };

	memcpy(o->values, first_odds, sizeof o->values);
	memcpy(o->y, y, sizeof y);
	memcpy(o->uv, uv, sizeof uv);
	memcpy(o->move, move_odds, sizeof move_odds);
}

static void
parts_read(struct vp8 *v)
{
	struct bools *b = &v->b;
	int i;

	v->parts = number(b, 1) != 0;
	v->parts_map = false;
	if (!v->parts)
		return;
	v->parts_map = number(b, 1) != 0;
	if (number(b, 1)) {
		v->whole = number(b, 1) != 0;
		for (i = 0; i < 4; i++)
			v->part_q[i] = maybe(b, 7);
		for (i = 0; i < 4; i++)
			v->part_level[i] = maybe(b, 6);
	}
	memset(v->part_odds, 255, sizeof v->part_odds);
	if (v->parts_map)
		for (i = 0; i < 3; i++)
			if (number(b, 1))
				v->part_odds[i] = (uint8_t)number(b, 8);
}

static void
factors_read(struct vp8 *v)
{
	struct bools *b = &v->b;
	int i, by[5], base = number(b, 7), at;

	for (i = 0; i < 5; i++)
		by[i] = maybe(b, 4);
	for (i = 0; i < 4; i++) {
		struct factors *f = &v->f[i];

		at = within(!v->parts ? base : v->whole ? v->part_q[i] :
		    base + v->part_q[i], 127);
		f->y[0] = factor(dc_factor, at + by[0]);
		f->y[1] = factor(ac_factor, at);
		f->y2[0] = factor(dc_factor, at + by[1]) * 2;
		f->y2[1] = factor(ac_factor, at + by[2]) * 155 / 100;
		if (f->y2[1] < 8)
			f->y2[1] = 8;
		f->uv[0] = factor(dc_factor, at + by[3]);
		if (f->uv[0] > 132)
			f->uv[0] = 132;
		f->uv[1] = factor(ac_factor, at + by[4]);
	}
}

/* The other pieces of the file: the differences, with lines in turn */
static bool
tokens_find(struct vp8 *v, const uint8_t *p, const uint8_t *end)
{
	const uint8_t *sizes = p;
	size_t len, said;
	int i;

	if ((size_t)(end - p) < (size_t)(v->tokens - 1) * 3)
		return false;
	p += (v->tokens - 1) * 3;
	for (i = 0; i < v->tokens; i++, sizes += 3) {
		len = (size_t)(end - p);
		if (i + 1 < v->tokens) {
			said = (size_t)(sizes[0] | sizes[1] << 8 | sizes[2] <<
			    16);
			len = said < len ? said : len;
		}
		bools_new(&v->token[i], p, len);
		p += len;
	}
	return true;
}

/* Which of the old pictures get to be this one or another */
static void
olds_read(struct vp8 *v)
{
	struct bools *b = &v->b;

	v->copy[GOLDEN] = v->copy[OTHER] = 0;
	v->fresh[GOLDEN] = v->fresh[OTHER] = v->fresh[LAST] = true;
	if (v->key) {
		v->turned[GOLDEN] = v->turned[OTHER] = false;
		v->keep_odds = number(b, 1) != 0;
		return;
	}
	v->fresh[GOLDEN] = number(b, 1) != 0;
	v->fresh[OTHER] = number(b, 1) != 0;
	if (!v->fresh[GOLDEN])
		v->copy[GOLDEN] = number(b, 2);
	if (!v->fresh[OTHER])
		v->copy[OTHER] = number(b, 2);
	v->turned[GOLDEN] = number(b, 1) != 0;
	v->turned[OTHER] = number(b, 1) != 0;
	v->keep_odds = number(b, 1) != 0;
	v->fresh[LAST] = number(b, 1) != 0;
}

static bool
size_set(struct vp8 *v, int w, int h)
{
	size_t n;

	if (w == 0 || h == 0 || w > FILM_SIDE * 2 || h > FILM_SIDE * 2)
		return false;
	if (w == v->w && h == v->h && v->block != NULL)
		return true;
	v->w = w;
	v->h = h;
	v->mw = (w + 15) / 16;
	v->mh = (h + 15) / 16;
	free(v->block);
	free(v->up);
	n = (size_t)(v->mw + 1) * (size_t)(v->mh + 1);
	v->block = calloc(n, sizeof *v->block);
	v->up = calloc((size_t)v->mw, 9);
	return v->block != NULL && v->up != NULL;
}

static bool
header_read(struct vp8 *v, const uint8_t *data, size_t n, bool *shown)
{
	struct bools *b = &v->b;
	size_t first;
	const uint8_t *end = data + n;
	int i, k, base;

	if (n < 3)
		return false;
	v->key = !(data[0] & 1);
	v->version = data[0] >> 1 & 7;
	*shown = data[0] >> 4 & 1;
	first = (size_t)(data[0] | data[1] << 8 | data[2] << 16) >> 5;
	data += 3;
	if (v->key) {
		if (n < 10 || data[0] != 0x9d || data[1] != 1 || data[2] !=
		    0x2a || !size_set(v, (data[3] | data[4] << 8) & 0x3fff,
		    (data[5] | data[6] << 8) & 0x3fff))
			return false;
		data += 7;
	} else if (!v->again)
		return false;
	if (first > (size_t)(end - data))
		return false;
	bools_new(b, data, first);
	if (v->key) {
		number(b, 2);		/* kind of color, and of clamping */
		odds_start(&v->odds);
		memset(v->part_q, 0, sizeof v->part_q);
		memset(v->part_level, 0, sizeof v->part_level);
		memset(v->ref_by, 0, sizeof v->ref_by);
		memset(v->mode_by, 0, sizeof v->mode_by);
		v->whole = false;
	}
	parts_read(v);
	v->simple = number(b, 1) != 0;
	base = number(b, 6);
	v->smooth = base > 0;
	v->sharp = number(b, 3);
	for (i = 0; i < 4; i++)
		v->level[i] = within(!v->parts ? base : v->whole ?
		    v->part_level[i] : base + v->part_level[i], 63);
	v->adjust = number(b, 1) != 0;
	if (v->adjust && number(b, 1)) {
		for (i = 0; i < 4; i++)
			if (number(b, 1))
				v->ref_by[i] = with_sign(b, 6);
		for (i = 0; i < 4; i++)
			if (number(b, 1))
				v->mode_by[i] = with_sign(b, 6);
	}
	v->tokens = 1 << number(b, 2);
	factors_read(v);
	olds_read(v);
	if (!v->keep_odds)
		v->kept = v->odds;
	for (i = 0; i < (int)sizeof v->odds.values; i++)
		if (flip(b, odds_odds[i]))
			v->odds.values[i] = (uint8_t)number(b, 8);
	v->skip = number(b, 1) ? number(b, 8) : -1;
	if (!v->key) {
		v->here = number(b, 8);
		v->last = number(b, 8);
		v->golden = number(b, 8);
		if (number(b, 1))
			for (i = 0; i < 4; i++)
				v->odds.y[i] = (uint8_t)number(b, 8);
		if (number(b, 1))
			for (i = 0; i < 3; i++)
				v->odds.uv[i] = (uint8_t)number(b, 8);
		for (i = 0; i < 2; i++)
			for (k = 0; k < 19; k++)
				if (flip(b, move_odds_odds[i][k])) {
					base = number(b, 7);
					v->odds.move[i][k] = (uint8_t)(base ?
					    base * 2 : 1);
				}
	}
	return tokens_find(v, data + first, end) && b->past < 10;
}

/* ---- How each block is guessed ---- */
static int
small_way(struct bools *b, const uint8_t *o)
{
	if (!flip(b, o[0]))
		return B_DC;
	if (!flip(b, o[1]))
		return B_TM;
	if (!flip(b, o[2]))
		return B_VE;
	if (!flip(b, o[3])) {
		if (!flip(b, o[4]))
			return B_HE;
		return flip(b, o[5]) ? B_VR : B_RD;
	}
	if (!flip(b, o[6]))
		return B_LD;
	if (!flip(b, o[7]))
		return B_VL;
	return flip(b, o[8]) ? B_HU : B_HD;
}

static int
way_uv(struct bools *b, const uint8_t *o)
{
	return !flip(b, o[0]) ? WAY_DC : !flip(b, o[1]) ? WAY_V :
	    flip(b, o[2]) ? WAY_TM : WAY_H;
}

/* In a key picture; the small ones depend on those above and to the left. */
static void
key_way(struct bools *b, struct block *k, uint8_t *over, uint8_t *left)
{
	static const uint8_t same[4] = { B_DC, B_VE, B_HE, B_TM };
	static const uint8_t uv[3] = { 142, 114, 183 };
	int i, m;

	if (!flip(b, 145))
		k->way = WAY_B;
	else if (!flip(b, 156))
		k->way = flip(b, 163) ? WAY_V : WAY_DC;
	else
		k->way = flip(b, 128) ? WAY_TM : WAY_H;
	for (i = 0; i < 16; i++) {
		m = k->way == WAY_B ? small_way(b, mode_odds + (over[i & 3] *
		    10 + left[i >> 2]) * 9) : same[k->way];
		k->small[i] = over[i & 3] = left[i >> 2] = (uint8_t)m;
	}
	k->way_uv = (uint8_t)way_uv(b, uv);
}

static void
here_way(struct vp8 *v, struct block *k)
{
	static const uint8_t odds[9] = { 120, 90, 79, 133, 87, 85, 80, 111,
	    151 };
	struct bools *b = &v->b;
	const uint8_t *o = v->odds.y;
	int i;

	if (!flip(b, o[0]))
		k->way = WAY_DC;
	else if (!flip(b, o[1]))
		k->way = flip(b, o[2]) ? WAY_H : WAY_V;
	else
		k->way = flip(b, o[3]) ? WAY_B : WAY_TM;
	for (i = 0; k->way == WAY_B && i < 16; i++)
		k->small[i] = (uint8_t)small_way(b, odds);
	k->way_uv = (uint8_t)way_uv(b, v->odds.uv);
}

static int
move_part(struct bools *b, const uint8_t *o)
{
	int v = 0, i;

	if (flip(b, o[0])) {
		for (i = 0; i < 3; i++)
			v += flip(b, o[9 + i]) << i;
		for (i = 9; i > 3; i--)
			v += flip(b, o[9 + i]) << i;
		if (v < 16 || flip(b, o[12]))
			v += 8;
	} else {
		v = flip(b, o[2]);
		v = v * 2 + flip(b, o[3 + 3 * v]);
		/* The odds stand in the order of a tree that's walked down on
		 * the left first. */
		v = v * 2 + flip(b, o[4 + (v & 1) + 3 * (v >> 1)]);
	}
	return v && flip(b, o[1]) ? -v : v;
}

static struct move
move_read(struct vp8 *v, struct move from)
{
	from.y = (int16_t)(from.y + move_part(&v->b, v->odds.move[0]));
	from.x = (int16_t)(from.x + move_part(&v->b, v->odds.move[1]));
	return from;
}

static bool
alike(struct move a, struct move b)
{
	return a.x == b.x && a.y == b.y;
}

static struct move
move_within(struct vp8 *v, struct move m, int x, int y)
{
	int left = -x * 64 - 64, right = (v->mw - x) * 64;
	int top = -y * 64 - 64, low = (v->mh - y) * 64;

	m.x = (int16_t)(m.x < left ? left : m.x > right ? right : m.x);
	m.y = (int16_t)(m.y < top ? top : m.y > low ? low : m.y);
	return m;
}

/* Where a neighbour's part came from */
static struct move
move_of(const struct block *k, int i)
{
	return k->from == THIS ? (struct move){ 0, 0 } : k->move[i];
}

static void
split_read(struct vp8 *v, struct block *k, struct move best)
{
	/* Which part each of the 16 belongs to */
	static const uint8_t which[4][16] = {
		{ 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1 },
		{ 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1 },
		{ 0, 0, 1, 1, 0, 0, 1, 1, 2, 2, 3, 3, 2, 2, 3, 3 },
		{ 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
	};
	static const uint8_t odds[5][3] = { { 147, 136, 18 }, { 106, 145, 1 },
	    { 179, 121, 1 }, { 223, 1, 34 }, { 208, 1, 1 } };
	const struct move none = { 0, 0 };
	struct bools *b = &v->b;
	struct move left, up, m;
	int how, part, i, j, c;
	const uint8_t *o;

	how = !flip(b, 110) ? 3 : !flip(b, 111) ? 2 : flip(b, 150);
	for (part = 0, i = 0; i < 16; i++) {
		if (which[how][i] != part)
			continue;
		left = i & 3 ? k->move[i - 1] : move_of(k - 1, i + 3);
		up = i > 3 ? k->move[i - 4] : move_of(k - v->mw - 1, i + 12);
		c = alike(left, up) ? alike(left, none) ? 4 : 3 :
		    alike(up, none) ? 2 : alike(left, none);
		o = odds[c];
		m = !flip(b, o[0]) ? left : !flip(b, o[1]) ? up :
		    !flip(b, o[2]) ? none : move_read(v, best);
		for (j = i; j < 16; j++)
			if (which[how][j] == part)
				k->move[j] = m;
		part++;
	}
}

/* What the three around it did says what's likely here. */
static void
old_way(struct vp8 *v, struct block *k, int x, int y)
{
	static const uint8_t likely[6][4] = { { 7, 1, 1, 143 },
	    { 14, 18, 14, 107 }, { 135, 64, 57, 68 }, { 60, 56, 128, 65 },
	    { 159, 134, 128, 34 }, { 234, 188, 128, 28 } };
	const struct block *near[3] = { k - v->mw - 1, k - 1, k - v->mw - 2 };
	static const int weight[3] = { 2, 2, 1 };
	struct bools *b = &v->b;
	struct move m[4] = { { 0, 0 } }, t;
	int count[4] = { 0 }, i, at = 0, c;

	k->from = !flip(b, v->last) ? LAST : flip(b, v->golden) ? OTHER :
	    GOLDEN;
	for (i = 0; i < 3; i++) {
		if (near[i]->from == THIS)
			continue;
		t = near[i]->move[15];
		if (t.x == 0 && t.y == 0) {
			count[0] += weight[i];
			continue;
		}
		if (v->turned[near[i]->from] != v->turned[k->from]) {
			t.x = (int16_t)-t.x;
			t.y = (int16_t)-t.y;
		}
		if (at == 0 || !alike(t, m[at]))
			m[++at] = t;
		count[at] += weight[i];
	}
	if (count[3] && alike(m[3], m[1]))
		count[1]++;
	count[3] = 0;
	for (i = 0; i < 3; i++)
		if (near[i]->way == OLD_SPLIT)
			count[3] += weight[i];
	if (count[2] > count[1]) {
		c = count[1];
		count[1] = count[2];
		count[2] = c;
		t = m[1];
		m[1] = m[2];
		m[2] = t;
	}
	if (count[1] >= count[0])
		m[0] = m[1];
	for (i = 0; i < 3; i++)
		m[i] = move_within(v, m[i], x, y);
	if (!flip(b, likely[count[0]][0])) {
		k->way = OLD_ZERO;
		t = (struct move){ 0, 0 };
	} else if (!flip(b, likely[count[1]][1])) {
		k->way = OLD_NEAREST;
		t = m[1];
	} else if (!flip(b, likely[count[2]][2])) {
		k->way = OLD_NEAR;
		t = m[2];
	} else if (!flip(b, likely[count[3]][3])) {
		k->way = OLD_NEW;
		t = move_read(v, m[0]);
	} else {
		k->way = OLD_SPLIT;
		split_read(v, k, m[0]);
		return;
	}
	for (i = 0; i < 16; i++)
		k->move[i] = t;
}

static struct block *
block_at(struct vp8 *v, int x, int y)
{
	return &v->block[(y + 1) * (v->mw + 1) + x + 1];
}

static void
ways_read(struct vp8 *v)
{
	struct bools *b = &v->b;
	uint8_t left[4];
	struct block *k;
	int x, y;

	memset(v->up, 0, (size_t)v->mw * 4);
	for (y = 0; y < v->mh; y++) {
		memset(left, 0, sizeof left);
		k = block_at(v, 0, y);
		for (x = 0; x < v->mw; x++, k++) {
			if (v->parts_map)
				k->part = (uint8_t)(flip(b, v->part_odds[0]) ?
				    2 + flip(b, v->part_odds[2]) : flip(b,
				    v->part_odds[1]));
			k->skip = v->skip >= 0 && flip(b, v->skip);
			k->from = THIS;
			if (v->key)
				key_way(b, k, v->up + x * 4, left);
			else if (flip(b, v->here))
				old_way(v, k, x, y);
			else
				here_way(v, k);
		}
	}
}

/* ---- Differences ---- */
/* The coefficients of 4x4 pixels. Gives how far they go. */
static int
residue(struct bools *b, const uint8_t *odds, int near_ones, int i,
    const int *by, int16_t *out)
{
	static const uint8_t band[16] = { 0, 1, 2, 3, 6, 4, 5, 6, 6, 6, 6, 6, 6,
	    6, 6, 7 };
	static const uint8_t place[16] = { 0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13,
	    10, 7, 11, 14, 15 };
	static const uint8_t more[6][12] = { { 159 }, { 165, 145 }, { 173, 148,
	    140 }, { 176, 155, 140, 135 }, { 180, 157, 141, 134, 130 }, { 254,
	    254, 243, 230, 196, 177, 153, 140, 133, 130, 129 } };
	static const int from[6] = { 5, 7, 11, 19, 35, 67 };
	bool zero = false;

	for (; i < 16; i++) {
		const uint8_t *o = odds + (band[i] * 3 + near_ones) * 11;
		int v;

		if (!zero && !flip(b, o[0]))
			return i;
		zero = !flip(b, o[1]);
		if (zero) {
			near_ones = 0;
			continue;
		}
		if (!flip(b, o[2]))
			v = 1;
		else if (!flip(b, o[3]))
			v = !flip(b, o[4]) ? 2 : 3 + flip(b, o[5]);
		else {
			const uint8_t *m;
			int kind, extra = 0;

			if (!flip(b, o[6]))
				kind = flip(b, o[7]);
			else if (!flip(b, o[8]))
				kind = 2 + flip(b, o[9]);
			else
				kind = 4 + flip(b, o[10]);
			for (m = more[kind]; *m != 0; m++)
				extra = extra * 2 + flip(b, *m);
			v = from[kind] + extra;
		}
		near_ones = v == 1 ? 1 : 2;
		if (flip(b, 128))
			v = -v;
		out[place[i]] = (int16_t)(v * by[i > 0]);
	}
	return 16;
}

/* From coefficients to differences, first of the averages of 16 parts */
static void
unwalsh(const int16_t *in, int16_t *out)
{
	int t[16], i;

	for (i = 0; i < 4; i++) {
		int a = in[i] + in[12 + i], b = in[4 + i] + in[8 + i];
		int c = in[4 + i] - in[8 + i], d = in[i] - in[12 + i];

		t[i] = a + b;
		t[4 + i] = c + d;
		t[8 + i] = a - b;
		t[12 + i] = d - c;
	}
	for (i = 0; i < 16; i += 4) {
		int a = t[i] + t[i + 3], b = t[i + 1] + t[i + 2];
		int c = t[i + 1] - t[i + 2], d = t[i] - t[i + 3];

		out[(i + 0) * 16] = (int16_t)((a + b + 3) >> 3);
		out[(i + 1) * 16] = (int16_t)((c + d + 3) >> 3);
		out[(i + 2) * 16] = (int16_t)((a - b + 3) >> 3);
		out[(i + 3) * 16] = (int16_t)((d - c + 3) >> 3);
	}
}

static int
big(int v)
{
	return v + (int)((int64_t)v * 20091 >> 16);
}

static int
little(int v)
{
	return (int)((int64_t)v * 35468 >> 16);
}

static void
undct(const int16_t *in, uint8_t *to, int stride)
{
	int t[16], i, k;

	for (i = 0; i < 4; i++) {
		int a = in[i] + in[8 + i], b = in[i] - in[8 + i];
		int c = little(in[4 + i]) - big(in[12 + i]);
		int d = big(in[4 + i]) + little(in[12 + i]);

		t[i] = a + d;
		t[12 + i] = a - d;
		t[4 + i] = b + c;
		t[8 + i] = b - c;
	}
	for (i = 0; i < 4; i++, to += stride) {
		const int *p = t + i * 4;
		int a = p[0] + p[2], b = p[0] - p[2];
		int c = little(p[1]) - big(p[3]), d = big(p[1]) + little(p[3]);
		int r[4] = { a + d, b + c, b - c, a - d };

		for (k = 0; k < 4; k++)
			to[k] = to_byte(to[k] + ((r[k] + 4) >> 3));
	}
}

/* The same for one that's only a change of all by as much */
static void
all_by(int by, uint8_t *to, int stride)
{
	int i, k;

	by = (by + 4) >> 3;
	for (i = 0; i < 4; i++, to += stride)
		for (k = 0; k < 4; k++)
			to[k] = to_byte(to[k] + by);
}

/* ---- Guesses ---- */
/* Guess a whole square from what's above and to the left. */
static void
square(uint8_t *p, int stride, int n, int way, bool top, bool side)
{
	const uint8_t *up = p - stride;
	int i, k, sum = 0, v = 128, many = (top ? 0 : n) + (side ? 0 : n);

	switch (way) {
	case WAY_DC:
		for (i = 0; i < n; i++)
			sum += (top ? 0 : up[i]) + (side ? 0 : p[i * stride -
			    1]);
		if (many > 0)
			v = (sum + many / 2) / many;
		for (i = 0; i < n; i++)
			memset(p + i * stride, v, (size_t)n);
		break;
	case WAY_V:
		for (i = 0; i < n; i++)
			memcpy(p + i * stride, up, (size_t)n);
		break;
	case WAY_H:
		for (i = 0; i < n; i++)
			memset(p + i * stride, p[i * stride - 1], (size_t)n);
		break;
	default:
		for (i = 0; i < n; i++)
			for (k = 0; k < n; k++)
				p[i * stride + k] = to_byte(p[i * stride - 1] +
				    up[k] - up[-1]);
		break;
	}
}

static uint8_t
of3(int a, int b, int c)
{
	return (uint8_t)((a + 2 * b + c + 2) >> 2);
}

/* Guess 4x4 pixels. The right ones are the 4 above and to the right. */
static void
small_square(uint8_t *p, int stride, int way, const uint8_t *right)
{
	/* What's around, from the bottom left up and then to the right */
	uint8_t e[13], s[13], h[13], row[4][4];
	int i, k, v = 4;

	for (i = 0; i < 4; i++) {
		e[i] = p[(3 - i) * stride - 1];
		e[5 + i] = p[i - stride];
		e[9 + i] = right[i];
	}
	e[4] = p[-stride - 1];
	for (i = 0; i < 12; i++) {
		s[i] = of3(i > 0 ? e[i - 1] : e[0], e[i], e[i + 1]);
		h[i] = (uint8_t)((e[i] + e[i + 1] + 1) >> 1);
	}
	s[12] = of3(e[11], e[12], e[12]);
	h[12] = e[12];
	for (i = 0; i < 4; i++)
		for (k = 0; k < 4; k++) {
			int r = 0;

			switch (way) {
			case B_DC:
				break;
			case B_TM:
				r = to_byte(e[3 - i] + e[5 + k] - e[4]);
				break;
			case B_VE:
				r = s[5 + k];
				break;
			case B_HE:
				r = s[3 - i];
				break;
			case B_LD:
				r = s[6 + i + k];
				break;
			case B_RD:
				r = s[4 - i + k];
				break;
			case B_VR:
				r = 2 * k - i;
				r = r >= 0 ? (r % 2 == 0 ? h[4 + r / 2] : s[4 +
				    (r + 1) / 2]) : r == -1 ? s[4] : s[5 - i];
				break;
			case B_VL:
				r = i / 2 + k;
				r = i % 2 == 0 ? h[5 + r] : s[6 + r];
				if (k == 3 && i >= 2)
					r = s[8 + i];
				break;
			case B_HD:
				r = 2 * i - k;
				r = r >= 0 ? (r % 2 == 0 ? h[3 - r / 2] : s[4 -
				    (r + 1) / 2]) : r == -1 ? s[4] : s[3 + k];
				break;
			case B_HU:
				r = 2 * i + k;
				r = r > 5 ? e[0] : r == 5 ? s[0] : r % 2 == 0 ?
				    h[2 - r / 2] : s[2 - r / 2];
				break;
			}
			row[i][k] = (uint8_t)r;
		}
	if (way == B_DC) {
		for (i = 0; i < 4; i++)
			v += e[i] + e[5 + i];
		memset(row, v >> 3, sizeof(row));
	}
	for (i = 0; i < 4; i++)
		memcpy(p + i * stride, row[i], 4);
}

/* ---- Out of an old picture ---- */
/* Eighths of a pixel: these for the usual kind, else it's a straight line. */
static const int16_t sixth[8][8] = {
	{ 0 }, { 0, 0, -6, 123, 12, -1, 0, 0 },
	{ 0, 2, -11, 108, 36, -8, 1, 0 },
	{ 0, 0, -9, 93, 50, -6, 0, 0 }, { 0, 3, -16, 77, 77, -16, 3, 0 },
	{ 0, 0, -6, 50, 93, -9, 0, 0 }, { 0, 1, -8, 36, 108, -11, 2, 0 },
	{ 0, 0, -1, 12, 123, -6, 0, 0 },
};
static const int16_t straight[8][8] = {
	{ 0 }, { 0, 0, 0, 112, 16 }, { 0, 0, 0, 96, 32 }, { 0, 0, 0, 80, 48 },
	{ 0, 0, 0, 64, 64 }, { 0, 0, 0, 48, 80 }, { 0, 0, 0, 32, 96 },
	{ 0, 0, 0, 16, 112 },
};

/* n by n pixels at x, y; how far is in eighths. */
static void
fetch(struct vp8 *v, const struct image *old, int plane, int x, int y, int n,
    int dx, int dy)
{
	const int16_t (*t)[8] = v->version == 0 ? sixth : straight;
	int s = v->now->s[plane], half = plane ? 1 : 0;

	film_move(v->now->p[plane] + y * (ptrdiff_t)s + x, s, old->p[plane],
	    old->s[plane], old->w >> half, old->h >> half, x + (dx >> 3),
	    y + (dy >> 3), n, n, dx & 7 ? t[dx & 7] : NULL,
	    dy & 7 ? t[dy & 7] : NULL, false);
}

static void
old_make(struct vp8 *v, const struct block *k, int x, int y)
{
	const struct image *old = v->old[k->from];
	const struct move *m = k->move;
	int i, j, dx, dy, plane, mask = v->version == 3 ? ~7 : ~0;

	x *= 16;
	y *= 16;
	if (k->way != OLD_SPLIT) {
		fetch(v, old, 0, x, y, 16, m->x * 2, m->y * 2);
		for (plane = 1; plane < 3; plane++)
			fetch(v, old, plane, x / 2, y / 2, 8, m->x & mask,
			    m->y & mask);
		return;
	}
	for (i = 0; i < 4; i++) {
		j = (i & 1) * 2 + (i >> 1) * 8;
		if (alike(m[j], m[j + 1]) && alike(m[j], m[j + 4]) &&
		    alike(m[j], m[j + 5]))
			fetch(v, old, 0, x + (i & 1) * 8, y + (i >> 1) * 8, 8,
			    m[j].x * 2, m[j].y * 2);
		else {
			fetch(v, old, 0, x + (i & 1) * 8, y + (i >> 1) * 8, 4,
			    m[j].x * 2, m[j].y * 2);
			fetch(v, old, 0, x + (i & 1) * 8 + 4, y + (i >> 1) *
			    8, 4, m[j + 1].x * 2, m[j + 1].y * 2);
			fetch(v, old, 0, x + (i & 1) * 8, y + (i >> 1) * 8 +
			    4, 4, m[j + 4].x * 2, m[j + 4].y * 2);
			fetch(v, old, 0, x + (i & 1) * 8 + 4, y + (i >> 1) *
			    8 + 4, 4, m[j + 5].x * 2, m[j + 5].y * 2);
		}
		/* The colors move as the four do together. */
		dx = m[j].x + m[j + 1].x + m[j + 4].x + m[j + 5].x;
		dy = m[j].y + m[j + 1].y + m[j + 4].y + m[j + 5].y;
		dx = (dx < 0 ? -((2 - dx) >> 2) : (dx + 2) >> 2) & mask;
		dy = (dy < 0 ? -((2 - dy) >> 2) : (dy + 2) >> 2) & mask;
		for (plane = 1; plane < 3; plane++)
			fetch(v, old, plane, x / 2 + (i & 1) * 4, y / 2 +
			    (i >> 1) * 4, 4, dx, dy);
	}
}

/* ---- Blocks ---- */
/* The coefficients of one block, and which of its 24 parts have any. up and
 * left say if the ones there had some: 4 for Y, 2 for U, 2 for V, 1 for the
 * averages. */
static bool
block_read(struct bools *b, const uint8_t *odds, const struct factors *f,
    bool small, uint8_t *up, uint8_t *left, int16_t (*c)[16], uint8_t *far)
{
	int first = 0, kind = 3, i, k, n;
	int16_t sum[16] = { 0 };
	uint8_t *o, *l;
	bool any = false;

	if (!small) {
		n = residue(b, odds + 264, up[8] + left[8], 0, f->y2, sum);
		up[8] = left[8] = n > 0;
		any = n > 0;
		if (any)
			unwalsh(sum, c[0]);
		first = 1;
		kind = 0;
	}
	for (i = 0; i < 24; i++) {
		if (i < 16) {
			o = &up[i & 3];
			l = &left[i >> 2];
		} else {
			k = 4 + (i - 16) / 4 * 2;
			o = &up[k + (i & 1)];
			l = &left[k + (i >> 1 & 1)];
			first = 0;
			kind = 2;
		}
		n = residue(b, odds + kind * 264, *o + *l, first, i < 16 ?
		    f->y : f->uv, c[i]);
		*o = *l = n > first;
		any |= *o;
		far[i] = (uint8_t)(n > 1 ? 2 : c[i][0] != 0);
	}
	return any;
}

static void
part_add(const int16_t *c, int far, uint8_t *to, int stride)
{
	if (far > 1)
		undct(c, to, stride);
	else if (far)
		all_by(c[0], to, stride);
}

static void
block_make(struct vp8 *v, struct block *m, int x, int y, int16_t (*c)[16],
    const uint8_t *far)
{
	int ys = v->now->s[0], us = v->now->s[1], i, k;
	uint8_t *at = v->now->p[0] + y * 16 * (ptrdiff_t)ys + x * 16, *p;
	uint8_t corner[4];

	if (m->from != THIS)
		old_make(v, m, x, y);
	else if (m->way != WAY_B)
		square(at, ys, 16, m->way, y == 0, x == 0);
	/* The pixels above and to the right */
	if (y == 0)
		memset(corner, 127, 4);
	else if (x + 1 < v->mw)
		memcpy(corner, at - ys + 16, 4);
	else
		memset(corner, at[15 - ys], 4);
	for (i = 0; i < 16; i++) {
		p = at + (i >> 2) * 4 * ys + (i & 3) * 4;
		if (m->way == WAY_B)
			small_square(p, ys, m->small[i], (i & 3) == 3 ?
			    corner : p - ys + 4);
		part_add(c[i], far[i], p, ys);
	}
	for (k = 0; k < 2; k++) {
		at = v->now->p[1 + k] + y * 8 * (ptrdiff_t)us + x * 8;
		if (m->from == THIS)
			square(at, us, 8, m->way_uv, y == 0, x == 0);
		for (i = 16 + k * 4; i < 20 + k * 4; i++)
			part_add(c[i], far[i], at + (i >> 1 & 1) * 4 * us +
			    (i & 1) * 4, us);
	}
}

static bool
blocks_make(struct vp8 *v)
{
	uint8_t left[9], far[24];
	int16_t c[24][16];
	int x, y;

	memset(v->up, 0, (size_t)v->mw * 9);
	for (y = 0; y < v->mh; y++) {
		struct bools *b = &v->token[y % v->tokens];
		struct block *m = block_at(v, 0, y);

		memset(left, 0, sizeof left);
		for (x = 0; x < v->mw; x++, m++) {
			uint8_t *up = v->up + x * 9;
			bool small = m->way == WAY_B || m->way == OLD_SPLIT;

			memset(far, 0, sizeof far);
			if (m->skip) {
				memset(up, 0, small ? 8 : 9);
				memset(left, 0, small ? 8 : 9);
				m->inner = small;
			} else {
				memset(c, 0, sizeof c);
				m->inner = block_read(b, v->odds.values,
				    &v->f[v->parts ? m->part : 0], small, up,
				    left, c, far) || small;
			}
			block_make(v, m, x, y, c, far);
		}
		if (b->past > 64)	/* the file was cut off */
			return y > 0;
	}
	return true;
}

/* ---- Smoothing the edges ---- */

static int
s8(int v)
{
	return v < -128 ? -128 : v > 127 ? 127 : v;
}

static uint8_t
u8(int v)
{
	return (uint8_t)(s8(v) + 128);
}

/* p is the first pixel after the edge, and by goes across it. */
static int
nudge(uint8_t *p, int by, bool outer)
{
	int p1 = p[-2 * by] - 128, p0 = p[-by] - 128, q0 = p[0] - 128;
	int q1 = p[by] - 128, a = s8((outer ? s8(p1 - q1) : 0) + 3 * (q0 -
	    p0));
	int b = s8(a + 3) >> 3;

	a = s8(a + 4) >> 3;
	p[0] = u8(q0 - a);
	p[-by] = u8(p0 + b);
	return a;
}

static bool
flat(const uint8_t *p, int by, int most)
{
	return abs(p[-by] - p[0]) * 2 + abs(p[-2 * by] - p[by]) / 2 <= most;
}

static void
edge_simple(uint8_t *p, int by, int along, int n, int most)
{
	for (; n > 0; n--, p += along)
		if (flat(p, by, most))
			nudge(p, by, true);
}

static void
edge(uint8_t *p, int by, int along, int n, int most, int in, int steep,
    bool inner)
{
	for (; n > 0; n--, p += along) {
		int p2, p1, p0, q0, q1, q2, a, w;
		bool high;

		if (!flat(p, by, most) || abs(p[-4 * by] - p[-3 * by]) > in ||
		    abs(p[-3 * by] - p[-2 * by]) > in || abs(p[-2 * by] -
		    p[-by]) > in || abs(p[3 * by] - p[2 * by]) > in ||
		    abs(p[2 * by] - p[by]) > in || abs(p[by] - p[0]) > in)
			continue;
		high = abs(p[-2 * by] - p[-by]) > steep || abs(p[by] - p[0]) >
		    steep;
		p2 = p[-3 * by] - 128;
		p1 = p[-2 * by] - 128;
		p0 = p[-by] - 128;
		q0 = p[0] - 128;
		q1 = p[by] - 128;
		q2 = p[2 * by] - 128;
		if (inner) {
			a = (nudge(p, by, high) + 1) >> 1;
			if (!high) {
				p[by] = u8(q1 - a);
				p[-2 * by] = u8(p1 + a);
			}
			continue;
		}
		if (high) {
			nudge(p, by, true);
			continue;
		}
		w = s8(s8(p1 - q1) + 3 * (q0 - p0));
		a = s8((27 * w + 63) >> 7);
		p[0] = u8(q0 - a);
		p[-by] = u8(p0 + a);
		a = s8((18 * w + 63) >> 7);
		p[by] = u8(q1 - a);
		p[-2 * by] = u8(p1 + a);
		a = s8((9 * w + 63) >> 7);
		p[2 * by] = u8(q2 - a);
		p[-3 * by] = u8(p2 + a);
	}
}

/* How much is smoothed: at the rim of a block, inside of it, how rough it may
 * be, and from where on it's meant to be an edge */
struct smooth {
	int outer, inner, in, steep;
};

static struct smooth
smooth_for(const struct vp8 *v, const struct block *m)
{
	static const uint8_t kind[OLD_SPLIT + 1] = { 0, 0, 0, 0, 0, 1, 2, 2, 2,
	    3 };
	int level = v->level[v->parts ? m->part : 0], in;

	if (v->adjust) {
		level += v->ref_by[m->from];
		if (m->from != THIS || m->way == WAY_B)
			level += v->mode_by[kind[m->way]];
	}
	level = within(level, 63);
	if (level == 0)
		return (struct smooth){ 0, 0, 0, 0 };
	in = level;
	if (v->sharp > 0) {
		in >>= v->sharp > 4 ? 2 : 1;
		if (in > 9 - v->sharp)
			in = 9 - v->sharp;
	}
	if (in == 0)
		in = 1;
	return (struct smooth){ (level + 2) * 2 + in, level * 2 + in, in,
	    v->key ? (level >= 40) + (level >= 15) : (level >= 40) +
	    (level >= 20) + (level >= 15) };
}

/* One of the planes: n pixels on each side, with inner edges each step */
static void
smooth_plane(uint8_t *p, int stride, int n, int step, const struct smooth *s,
    bool left, bool top, bool inside)
{
	int i;

	if (left)
		edge(p, 1, stride, n, s->outer, s->in, s->steep, false);
	for (i = step; inside && i < n; i += step)
		edge(p + i, 1, stride, n, s->inner, s->in, s->steep, true);
	if (top)
		edge(p, stride, 1, n, s->outer, s->in, s->steep, false);
	for (i = step; inside && i < n; i += step)
		edge(p + i * stride, stride, 1, n, s->inner, s->in, s->steep,
		    true);
}

static void
smooth(struct vp8 *v)
{
	int x, y, i, ys = v->now->s[0], us = v->now->s[1];

	for (y = 0; y < v->mh; y++) {
		const struct block *m = block_at(v, 0, y);

		for (x = 0; x < v->mw; x++, m++) {
			struct smooth s = smooth_for(v, m);
			uint8_t *p = v->now->p[0] + y * 16 * (ptrdiff_t)ys +
			    x * 16;

			if (s.in == 0)
				continue;
			if (!v->simple) {
				smooth_plane(p, ys, 16, 4, &s, x > 0, y > 0,
				    m->inner);
				for (i = 1; i < 3; i++)
					smooth_plane(v->now->p[i] + y * 8 *
					    (ptrdiff_t)us + x * 8, us, 8, 4,
					    &s, x > 0, y > 0, m->inner);
				continue;
			}
			if (x > 0)
				edge_simple(p, 1, ys, 16, s.outer);
			for (i = 4; m->inner && i < 16; i += 4)
				edge_simple(p + i, 1, ys, 16, s.inner);
			if (y > 0)
				edge_simple(p, ys, 1, 16, s.outer);
			for (i = 4; m->inner && i < 16; i += 4)
				edge_simple(p + i * ys, ys, 1, 16, s.inner);
		}
	}
}

/* ---- All of it ---- */
struct vp8 *
vp8_new(void)
{
	return xcalloc(1, sizeof(struct vp8));
}

void
vp8_free(struct vp8 *v)
{
	int i;

	if (v == NULL)
		return;
	image_keep(&v->images, &v->now, NULL);
	for (i = LAST; i <= OTHER; i++)
		image_keep(&v->images, &v->old[i], NULL);
	images_free(&v->images);
	free(v->block);
	free(v->up);
	free(v);
}

static void
frame_of(const struct vp8 *v, const struct image *i, struct frame *out)
{
	*out = (struct frame){ .w = v->w, .h = v->h, .sx = 1, .sy = 1,
	    .bits = 8, .y = i->p[0], .u = i->p[1], .v = i->p[2],
	    .ys = i->s[0], .uvs = i->s[1] };
}

bool
vp8_read(struct vp8 *v, const uint8_t *data, size_t n, struct frame *out)
{
	struct image *i, *next[4];
	uint8_t *p;
	bool shown;
	int k, y;

	if (n == 0 && v->again) {	/* the last one once more */
		frame_of(v, v->old[LAST], out);
		return true;
	}
	if (!header_read(v, data, n, &shown))
		return false;
	i = image_new(&v->images, v->mw * 16, v->mh * 16, 1, 1);
	if (i == NULL)
		return false;
	image_keep(&v->images, &v->now, i);
	/* Outside of it, everything is 127 above and 129 to the left. */
	for (k = 0; k < 3; k++) {
		p = i->p[k] - i->s[k] - 1;
		memset(p, 127, (size_t)(k ? v->mw * 8 : v->mw * 16) + 8);
		for (y = k ? v->mh * 8 : v->mh * 16; y > 0; y--)
			*(p += i->s[k]) = 129;
	}
	ways_read(v);
	if (!blocks_make(v) && v->key)
		return false;
	if (v->smooth)
		smooth(v);
	if (!v->keep_odds)
		v->odds = v->kept;
	/* Both are chosen among the old ones, before any changes. */
	for (k = GOLDEN; k <= OTHER; k++)
		next[k] = v->fresh[k] ? i : v->copy[k] == 1 ? v->old[LAST] :
		    v->copy[k] == 2 ? v->old[GOLDEN + OTHER - k] : v->old[k];
	next[GOLDEN]->uses++;
	next[OTHER]->uses++;
	for (k = GOLDEN; k <= OTHER; k++) {
		image_keep(&v->images, &v->old[k], next[k]);
		next[k]->uses--;
	}
	if (v->fresh[LAST])
		image_keep(&v->images, &v->old[LAST], i);
	v->again = true;
	frame_of(v, i, out);
	return shown;
}
