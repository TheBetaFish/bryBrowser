/* SPDX-License-Identifier: 0BSD */
/* VP9, written from its "Bitstream & Decoding Process Specification". A
 * picture is cut into squares of 64 pixels, and those into blocks down to 4,
 * which are guessed from their neighbours or from up to two of eight older
 * pictures. How likely everything is changes with what has come. */
#include "filmint.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "bools.h"
#include "vp9tab.h"
#include "crew.h"

enum { THIS, LAST, GOLDEN, OTHER };
enum { NEAREST = 10, NEAR, ZERO, NEW };		/* after the 10 of film_guess */
enum { SMOOTH_ANY = 4 };
enum { SIZE_ANY = 4 };
enum { S4, S8 = 3, S16 = 6, S64 = 12 };
enum { PART_STEP, PART_LEVEL, PART_FROM, PART_SKIP };

struct move {			/* in eighths of a pixel */
	int16_t y, x;
};

struct cell {			/* what's known of a block */
	uint8_t kind;		/* 0: 4x4, 4x8, 8x4, 8x8 ... 12: 64x64 */
	uint8_t size;		/* its transforms: 4 << size */
	uint8_t skip, part, way, way_uv, smooth;
	uint8_t from[2];
	uint8_t small[4];
	struct move move[2][4];
};

/* How often each came */
struct counts {
	uint32_t cut[16][4], way[4][10], way_uv[10][10], skip[3][2], old[4][2];
	uint32_t two[5][2], which_two[5][2], which[5][2][2], sign[2][2];
	uint32_t bits[2][10][2], bit0[2][2], size[4][2][4], old_way[7][4];
	uint32_t smooth[4][3], joint[4], class[2][11], part0[2][2][4];
	uint32_t fine0[2][2], part[2][4], fine[2][2];
	uint32_t token[4][2][2][6][6][3], more[4][2][2][6][6][2];
};

/* The blocks of a picture, for each 8x8 pixels */
struct map {
	struct cell *all, **at;
	bool good;
};

struct vp9 {
	struct images images;
	struct image *now, *old[8];
	int w, h;
	int cols, rows;			/* of 8x8 pixels */
	struct map map, before;
	uint8_t *parts, *parts_new;	/* the segment of each */
	uint8_t *up_cut, *up_part, *up_any[3];

	/* What the header says */
	int profile, space, sx, sy;
	bool full, key, still, shown, tough, fine, was_key, was_shown;
	bool use_before;
	uint8_t fresh;
	int ref[4];
	bool turned[4];
	int smooth, level, sharp;
	bool adjust;
	int ref_by[4], way_by[2];
	int step, step_by[3];
	bool exact, parts_on, parts_map, parts_near, parts_whole;
	uint8_t part_odds[7], near_odds[3];
	bool feature[8][4];
	int value[8][4];
	int cols_bits, rows_bits;
	bool keep, still_odds;
	int slot, sizes, twos;		/* twos 0: one picture, 1: two, 2: it
					 * depends */
	int fixed, choice[2];

	struct bools b;
	struct odds odds, saved[4];
	struct counts count;
	int steps[8][2][2];		/* by part, color, first or not */
	uint8_t levels[8][4][2];
	bool learn;

	struct crew *crew;
	bool has_crew;
	struct work *work;		/* for each column of tiles */
	int work_n;
	_Atomic int smoothed[FILM_SIDE * 2 / 64 + 1];	/* squares, by row */
};

/* In 4 and in 8 pixels */
static const uint8_t wide4[13] = { 1, 1, 2, 2, 2, 4, 4, 4, 8, 8, 8, 16, 16 };
static const uint8_t high4[13] = { 1, 2, 1, 2, 4, 2, 4, 8, 4, 8, 16, 8, 16 };
static const uint8_t wide8[13] = { 1, 1, 1, 1, 1, 2, 2, 2, 4, 4, 4, 8, 8 };
static const uint8_t high8[13] = { 1, 1, 1, 1, 2, 1, 2, 4, 2, 4, 8, 4, 8 };
static const uint8_t largest[13] = { 0, 0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 3, 3 };

/* ---- Trees ---- */
/* 0 or less is a leaf */
static const int8_t cut_tree[6] = { 0, 2, -1, 4, -2, -3 };
static const int8_t way_tree[18] = { 0, 2, -9, 4, -1, 6, 8, 12, -2, 10, -4, -5,
    -3, 14, -8, 16, -6, -7 };
static const int8_t part_tree[14] = { 2, 4, 6, 8, 10, 12, 0, -1, -2, -3, -4, -5,
    -6, -7 };
static const int8_t size_tree[3][6] = { { 0, -1 }, { 0, 2, -1, -2 }, { 0, 2, -1,
    4, -2, -3 } };
static const int8_t old_tree[6] = { -2, 2, 0, 4, -1, -3 };
static const int8_t smooth_tree[4] = { 0, 2, -1, -2 };
static const int8_t joint_tree[6] = { 0, 2, -1, 4, -2, -3 };
static const int8_t class_tree[20] = { 0, 2, -1, 4, 6, 8, -2, -3, 10, 12, -4,
    -5, -6, 14, 16, 18, -7, -8, -9, -10 };
static const int8_t token_tree[6] = { 0, 0, 0, 4, -1, -2 };

static int
walk(struct bools *b, const int8_t *tree, const uint8_t *odds)
{
	int n = 0;

	do
		n = tree[n + flip(b, odds[n >> 1])];
	while (n > 0);
	return -n;
}

/* ---- What's worked out once ---- */
struct order {
	uint16_t place[1024];	/* where it goes, with columns and rows
				 * exchanged */
	uint16_t at[1024];
	uint16_t near[1024][2];
	uint8_t rows[1025];	/* that so many coefficients reach */
};

static struct order orders[4][3];
static uint8_t tails[256][8];
static uint8_t band_of[1024];
static pthread_once_t once = PTHREAD_ONCE_INIT;

/* kind 0: near ones are above and to the left; 1: above, 2: to the left */
static void
order_make(struct order *o, int size, int kind, const uint8_t *few,
    const uint16_t *many)
{
	int n = 4 << size, c, at, x, y, a, l, rows = 0;

	for (c = 0; c < n * n; c++) {
		at = few ? few[c] : many[c];
		x = at % n;
		y = at / n;
		a = y > 0 ? at - n : at - 1;
		l = x > 0 ? at - 1 : at - n;
		if (kind == 1)
			l = a;
		else if (kind == 2)
			a = l;
		if (at == 0)
			a = l = 0;
		o->at[c] = (uint16_t)at;
		o->place[c] = (uint16_t)(x * n + y);
		o->near[c][0] = (uint16_t)a;
		o->near[c][1] = (uint16_t)l;
		if (y + 1 > rows)
			rows = y + 1;
		o->rows[c + 1] = (uint8_t)rows;
	}
}

static void
tables_make(void)
{
	static const uint8_t ends[5] = { 1, 3, 6, 10, 21 };
	int i, k, x;

	order_make(&orders[0][0], 0, 0, order_4, NULL);
	order_make(&orders[0][1], 0, 1, down_4, NULL);
	order_make(&orders[0][2], 0, 2, across_4, NULL);
	order_make(&orders[1][0], 1, 0, order_8, NULL);
	order_make(&orders[1][1], 1, 1, down_8, NULL);
	order_make(&orders[1][2], 1, 2, across_8, NULL);
	order_make(&orders[2][0], 2, 0, NULL, order_16);
	order_make(&orders[2][1], 2, 1, NULL, down_16);
	order_make(&orders[2][2], 2, 2, NULL, across_16);
	order_make(&orders[3][0], 3, 0, NULL, order_32);
	for (i = 1; i < 256; i++) {
		x = (i - 1) / 2;
		for (k = 0; k < 8; k++)
			tails[i][k] = i & 1 ? tail_odds[x][k] :
			    (uint8_t)((tail_odds[x][k] + tail_odds[x +
			    1][k]) >> 1);
	}
	for (i = k = 0; i < 1024; i++) {
		if (k < 5 && i >= ends[k])
			k++;
		band_of[i] = (uint8_t)k;
	}
}

/* ---- The header that's plain bits ---- */
struct plain {
	const uint8_t *p;
	size_t n, at;		/* in bits */
};

static int
bits(struct plain *b, int n)
{
	int v = 0;

	for (; n > 0; n--, b->at++)
		v = v << 1 | (b->at < b->n * 8 ? b->p[b->at >> 3] >> (7 -
		    (b->at & 7)) & 1 : 0);
	return v;
}

static int
bits_sign(struct plain *b, int n)
{
	int v = bits(b, n);

	return bits(b, 1) ? -v : v;
}

static bool
colors_read(struct vp9 *v, struct plain *b)
{
	static const uint8_t spaces[8] = { 0, 0, 1, 0, 0, 2, 0, 3 };
	int space = bits(b, 3);

	v->space = spaces[space];
	v->sx = v->sy = 1;
	if (space != 7) {
		v->full = bits(b, 1) != 0;
		if (v->profile == 1) {
			v->sx = bits(b, 1);
			v->sy = bits(b, 1);
			bits(b, 1);
		}
		return true;
	}
	v->full = true;
	v->sx = v->sy = 0;
	return v->profile == 1 && bits(b, 1) == 0;
}

static void
map_free(struct map *m)
{
	free(m->all);
	free(m->at);
	memset(m, 0, sizeof *m);
}

static bool
map_new(struct map *m, size_t n)
{
	map_free(m);
	m->all = calloc(n + 1, sizeof *m->all);
	m->at = calloc(n, sizeof *m->at);
	return m->all != NULL && m->at != NULL;
}

/* After the size is known, for all but those that are only shown again */
static bool
size_set(struct vp9 *v, int w, int h)
{
	size_t n, line;
	int i;

	v->use_before = v->was_shown && !v->tough && !v->still &&
	    v->before.good;
	if (w == v->w && h == v->h && v->parts != NULL)
		return true;
	v->use_before = false;
	v->before.good = false;
	if (w > FILM_SIDE * 2 || h > FILM_SIDE * 2)
		return false;
	v->w = w;
	v->h = h;
	v->cols = (w + 7) >> 3;
	v->rows = (h + 7) >> 3;
	n = (size_t)v->cols * (size_t)v->rows;
	line = ((size_t)v->cols + 7) & ~(size_t)7;
	free(v->parts);
	free(v->parts_new);
	free(v->up_cut);
	v->parts = calloc(n, 1);
	v->parts_new = calloc(n, 1);
	/* 16 more: blocks go on after the right side. */
	v->up_cut = calloc(line + 16, 8);
	if (v->parts == NULL || v->parts_new == NULL || v->up_cut == NULL ||
	    !map_new(&v->map, n) || !map_new(&v->before, n)) {
		v->w = v->h = 0;
		return false;
	}
	v->up_part = v->up_cut + line + 16;
	for (i = 0; i < 3; i++)
		v->up_any[i] = v->up_part + (line + 16) * (size_t)(1 + 2 * i);
	return true;
}

static bool
size_read(struct vp9 *v, struct plain *b)
{
	int w = bits(b, 16) + 1, h = bits(b, 16) + 1;

	return size_set(v, w, h);
}

/* How large it should be shown, which only the page decides */
static void
shown_size_read(struct plain *b)
{
	if (bits(b, 1))
		b->at += 32;
}

static bool
refs_read(struct vp9 *v, struct plain *b)
{
	const struct image *i;
	bool ok = false;
	int k;

	v->fresh = (uint8_t)bits(b, 8);
	for (k = LAST; k <= OTHER; k++) {
		v->ref[k] = bits(b, 3);
		v->turned[k] = bits(b, 1) != 0;
	}
	for (k = LAST; k <= OTHER; k++)
		if ((i = v->old[v->ref[k]]) == NULL)
			return false;
	for (k = LAST; k <= OTHER; k++)
		if (bits(b, 1)) {
			i = v->old[v->ref[k]];
			ok = size_set(v, i->w, i->h);
			break;
		}
	if (k > OTHER)
		ok = size_read(v, b);
	if (!ok)
		return false;
	shown_size_read(b);
	for (k = LAST; k <= OTHER; k++) {
		i = v->old[v->ref[k]];
		if (i->sx != v->sx || i->sy != v->sy)
			return false;
	}
	v->fine = bits(b, 1) != 0;
	if (bits(b, 1))
		v->smooth = SMOOTH_ANY;
	else {
		static const uint8_t which[4] = { 1, 0, 2, 3 };

		v->smooth = which[bits(b, 2)];
	}
	return true;
}

/* So that it depends on nothing before it */
static void
forget(struct vp9 *v)
{
	memset(v->feature, 0, sizeof v->feature);
	memset(v->value, 0, sizeof v->value);
	v->parts_whole = false;
	memset(v->parts, 0, (size_t)v->cols * (size_t)v->rows);
	v->adjust = true;
	v->ref_by[THIS] = 1;
	v->ref_by[LAST] = 0;
	v->ref_by[GOLDEN] = v->ref_by[OTHER] = -1;
	v->way_by[0] = v->way_by[1] = 0;
	v->odds = first_odds_9;
}

static void
parts_read(struct vp9 *v, struct plain *b)
{
	static const uint8_t many[4] = { 8, 6, 2, 0 };
	int i, k;

	v->parts_on = bits(b, 1) != 0;
	v->parts_map = v->parts_near = false;
	if (!v->parts_on)
		return;
	v->parts_map = bits(b, 1) != 0;
	if (v->parts_map) {
		for (i = 0; i < 7; i++)
			v->part_odds[i] = (uint8_t)(bits(b, 1) ? bits(b, 8) :
			    255);
		v->parts_near = bits(b, 1) != 0;
		for (i = 0; i < 3; i++)
			v->near_odds[i] = (uint8_t)(v->parts_near && bits(b,
			    1) ? bits(b, 8) : 255);
	}
	if (!bits(b, 1))
		return;
	v->parts_whole = bits(b, 1) != 0;
	for (i = 0; i < 8; i++)
		for (k = 0; k < 4; k++) {
			v->feature[i][k] = bits(b, 1) != 0;
			v->value[i][k] = 0;
			if (!v->feature[i][k])
				continue;
			v->value[i][k] = k < 2 ? bits_sign(b, many[k]) :
			    bits(b, many[k]);
		}
}

static void
smoothing_read(struct vp9 *v, struct plain *b)
{
	int i;

	v->level = bits(b, 6);
	v->sharp = bits(b, 3);
	v->adjust = bits(b, 1) != 0;
	if (!v->adjust || !bits(b, 1))
		return;
	for (i = 0; i < 4; i++)
		if (bits(b, 1))
			v->ref_by[i] = bits_sign(b, 6);
	for (i = 0; i < 2; i++)
		if (bits(b, 1))
			v->way_by[i] = bits_sign(b, 6);
}

static int
within(int v, int least, int most)
{
	return v < least ? least : v > most ? most : v;
}

/* What the levels and steps are for each part */
static void
parts_work_out(struct vp9 *v)
{
	int i, k, m, q, l, up = v->level >> 5;

	for (i = 0; i < 8; i++) {
		q = v->step;
		if (v->parts_on && v->feature[i][PART_STEP])
			q = within(v->value[i][PART_STEP] + (v->parts_whole ?
			    0 : q), 0, 255);
		v->steps[i][0][0] = dc_steps[within(q + v->step_by[0], 0, 255)];
		v->steps[i][0][1] = ac_steps[q];
		v->steps[i][1][0] = dc_steps[within(q + v->step_by[1], 0, 255)];
		v->steps[i][1][1] = ac_steps[within(q + v->step_by[2], 0, 255)];
		l = v->level;
		if (v->parts_on && v->feature[i][PART_LEVEL])
			l = within(v->value[i][PART_LEVEL] + (v->parts_whole ?
			    0 : l), 0, 63);
		for (k = 0; k < 4; k++)
			for (m = 0; m < 2; m++)
				v->levels[i][k][m] = (uint8_t)(!v->adjust ? l :
				    within(l + v->ref_by[k] * (1 << up) + (k ?
				    v->way_by[m] * (1 << up) : 0), 0, 63));
	}
}

static void
tiles_read(struct vp9 *v, struct plain *b)
{
	int wide = (v->cols + 7) >> 3, least = 0, most = 1;

	while (64 << least < wide)
		least++;
	while (wide >> most >= 4)
		most++;
	most--;
	while (least < most && bits(b, 1))
		least++;
	v->cols_bits = least;
	v->rows_bits = bits(b, 1);
	if (v->rows_bits)
		v->rows_bits += bits(b, 1);
}

static bool
sync_read(struct plain *b)
{
	return bits(b, 24) == 0x498342;
}

/* Gives how long the packed header is, 0 if something's wrong. */
static size_t
header_read(struct vp9 *v, struct plain *b)
{
	int i, reset = 0;

	v->was_key = v->key;
	v->key = bits(b, 1) == 0;
	v->was_shown = v->shown;
	v->shown = bits(b, 1) != 0;
	v->tough = bits(b, 1) != 0;
	v->still = v->key;
	if (v->key) {
		if (!sync_read(b) || !colors_read(v, b) || !size_read(v, b))
			return 0;
		shown_size_read(b);
		v->fresh = 255;
	} else {
		v->still = !v->shown && bits(b, 1);
		if (!v->tough)
			reset = bits(b, 2);
		if (v->still) {
			if (!sync_read(b))
				return 0;
			if (v->profile > 0) {
				if (!colors_read(v, b))
					return 0;
			} else
				v->sx = v->sy = 1;
			v->fresh = (uint8_t)bits(b, 8);
			if (!size_read(v, b))
				return 0;
			shown_size_read(b);
		} else if (!refs_read(v, b))
			return 0;
	}
	v->keep = v->tough ? false : bits(b, 1);
	v->still_odds = v->tough ? true : bits(b, 1);
	v->slot = bits(b, 2);
	if (v->still || v->tough) {
		forget(v);
		if (v->key || v->tough || reset == 3)
			for (i = 0; i < 4; i++)
				v->saved[i] = v->odds;
		else if (reset == 2)
			v->saved[v->slot] = v->odds;
		v->slot = 0;
	}
	smoothing_read(v, b);
	v->step = bits(b, 8);
	for (i = 0; i < 3; i++)
		v->step_by[i] = bits(b, 1) ? bits_sign(b, 4) : 0;
	v->exact = v->step == 0 && v->step_by[0] == 0 && v->step_by[1] == 0 &&
	    v->step_by[2] == 0;
	parts_read(v, b);
	parts_work_out(v);
	tiles_read(v, b);
	return (size_t)bits(b, 16);
}

/* ---- The packed header: what's more likely now ---- */
static int
change(struct bools *b)
{
	int v;

	if (!flip(b, 128))
		return number(b, 4);
	if (!flip(b, 128))
		return number(b, 4) + 16;
	if (!flip(b, 128))
		return number(b, 5) + 32;
	v = number(b, 7);
	return v < 65 ? v + 64 : v * 2 - 1 + flip(b, 128);
}

static int
around(int v, int m)
{
	return v > 2 * m ? v : v & 1 ? m - ((v + 1) >> 1) : m + (v >> 1);
}

static void
odds_change(struct bools *b, uint8_t *p, int n)
{
	int v, m;

	for (; n > 0; n--, p++) {
		if (!flip(b, 252))
			continue;
		v = change(b);
		v = change_by[v > 254 ? 254 : v];
		m = *p - 1;
		*p = (uint8_t)(m * 2 <= 255 ? 1 + around(v, m) : 255 -
		    around(v, 254 - m));
	}
}

static void
move_odds_change(struct bools *b, uint8_t *p, int n)
{
	for (; n > 0; n--, p++)
		if (flip(b, 252))
			*p = (uint8_t)(number(b, 7) << 1 | 1);
}

static void
twos_read(struct vp9 *v)
{
	struct bools *b = &v->b;
	int i;

	v->twos = 0;
	if (v->turned[GOLDEN] == v->turned[LAST] && v->turned[OTHER] ==
	    v->turned[LAST])
		return;
	if (v->turned[LAST] == v->turned[GOLDEN]) {
		v->fixed = OTHER;
		v->choice[0] = LAST;
		v->choice[1] = GOLDEN;
	} else if (v->turned[LAST] == v->turned[OTHER]) {
		v->fixed = GOLDEN;
		v->choice[0] = LAST;
		v->choice[1] = OTHER;
	} else {
		v->fixed = LAST;
		v->choice[0] = GOLDEN;
		v->choice[1] = OTHER;
	}
	if (flip(b, 128))
		v->twos = 1 + flip(b, 128);
	if (v->twos == 2)
		for (i = 0; i < 5; i++)
			odds_change(b, &v->odds.two[i], 1);
}

static void
packed_read(struct vp9 *v)
{
	struct bools *b = &v->b;
	struct odds *o = &v->odds;
	int i, j, k, l, m;

	v->sizes = 0;
	if (!v->exact) {
		v->sizes = number(b, 2);
		if (v->sizes == 3)
			v->sizes += flip(b, 128);
	}
	if (v->sizes == SIZE_ANY)
		for (i = 1; i < 4; i++)
			for (j = 0; j < 2; j++)
				odds_change(b, o->size[i][j], i);
	for (i = 0; i <= (v->sizes > 3 ? 3 : v->sizes); i++) {
		if (!flip(b, 128))
			continue;
		for (j = 0; j < 2; j++)
			for (k = 0; k < 2; k++)
				for (l = 0; l < 6; l++)
					for (m = 0; m < (l ? 6 : 3); m++)
						odds_change(b,
						    o->token[i][j][k][l][m],
						    3);
	}
	odds_change(b, o->skip, 3);
	if (v->still)
		return;
	odds_change(b, o->old_way[0], 7 * 3);
	if (v->smooth == SMOOTH_ANY)
		odds_change(b, o->smooth[0], 4 * 2);
	odds_change(b, o->old, 4);
	twos_read(v);
	if (v->twos != 1)
		odds_change(b, o->which[0], 5 * 2);
	if (v->twos != 0)
		odds_change(b, o->which_two, 5);
	odds_change(b, o->way[0], 4 * 9);
	odds_change(b, o->cut[0], 16 * 3);
	move_odds_change(b, o->joint, 3);
	for (i = 0; i < 2; i++) {
		move_odds_change(b, &o->sign[i], 1);
		move_odds_change(b, o->class[i], 10);
		move_odds_change(b, &o->bit0[i], 1);
		move_odds_change(b, o->bits[i], 10);
	}
	for (i = 0; i < 2; i++) {
		move_odds_change(b, o->part0[i][0], 2 * 3);
		move_odds_change(b, o->part[i], 3);
	}
	if (v->fine)
		for (i = 0; i < 2; i++) {
			move_odds_change(b, &o->fine0[i], 1);
			move_odds_change(b, &o->fine[i], 1);
		}
}

/* ---- Learning from what came ---- */
static uint8_t
learned(int was, uint32_t no, uint32_t yes, uint32_t enough, uint32_t by)
{
	uint32_t n = no + yes, p;

	if (n == 0)
		return (uint8_t)was;
	p = (uint32_t)(((uint64_t)no * 256 + (n >> 1)) / n);
	p = p < 1 ? 1 : p > 255 ? 255 : p;
	by = by * (n < enough ? n : enough) / enough;
	return (uint8_t)(((uint32_t)was * (256 - by) + p * by + 128) >> 8);
}

static uint32_t
tree_learn(const int8_t *tree, int i, uint8_t *odds, const uint32_t *count,
    uint32_t enough, uint32_t by)
{
	uint32_t a = tree[i] <= 0 ? count[-tree[i]] : tree_learn(tree, tree[i],
	    odds, count, enough, by);
	uint32_t b = tree[i + 1] <= 0 ? count[-tree[i + 1]] : tree_learn(tree,
	    tree[i + 1], odds, count, enough, by);

	odds[i >> 1] = learned(odds[i >> 1], a, b, enough, by);
	return a + b;
}

static void
trees_learn(const int8_t *tree, uint8_t *odds, size_t step,
    const uint32_t *count, size_t many, int n)
{
	for (; n > 0; n--, odds += step, count += many)
		tree_learn(tree, 0, odds, count, 20, 128);
}

static void
pairs_learn(uint8_t *odds, const uint32_t (*count)[2], int n)
{
	for (; n > 0; n--, odds++, count++)
		*odds = learned(*odds, (*count)[0], (*count)[1], 20, 128);
}

static void
tokens_learn(struct vp9 *v)
{
	struct odds *o = &v->odds;
	const struct counts *c = &v->count;
	uint32_t by = !v->still && v->was_key ? 128 : 112;
	int i, j, k, l, m;

	for (i = 0; i < 4; i++)
		for (j = 0; j < 2; j++)
			for (k = 0; k < 2; k++)
				for (l = 0; l < 6; l++)
					for (m = 0; m < (l ? 6 : 3); m++) {
						uint8_t *p =
						    o->token[i][j][k][l][m];
						const uint32_t *n =
						    c->more[i][j][k][l][m];

						tree_learn(token_tree, 2, p,
						    c->token[i][j][k][l][m],
						    24, by);
						p[0] = learned(p[0], n[0],
						    n[1], 24, by);
					}
}

static void
others_learn(struct vp9 *v)
{
	struct odds *o = &v->odds;
	const struct counts *c = &v->count;
	int i;

	pairs_learn(o->old, c->old, 4);
	pairs_learn(o->two, c->two, 5);
	pairs_learn(o->which_two, c->which_two, 5);
	pairs_learn(o->which[0], c->which[0], 10);
	trees_learn(old_tree, o->old_way[0], 3, c->old_way[0], 4, 7);
	trees_learn(way_tree, o->way[0], 9, c->way[0], 10, 4);
	trees_learn(way_tree, o->way_uv[0], 9, c->way_uv[0], 10, 10);
	trees_learn(cut_tree, o->cut[0], 3, c->cut[0], 4, 16);
	pairs_learn(o->skip, c->skip, 3);
	if (v->smooth == SMOOTH_ANY)
		trees_learn(smooth_tree, o->smooth[0], 2, c->smooth[0], 3, 4);
	if (v->sizes == SIZE_ANY)
		for (i = 1; i < 4; i++)
			trees_learn(size_tree[i - 1], o->size[i][0], 3,
			    c->size[i][0], 4, 2);
	trees_learn(joint_tree, o->joint, 3, c->joint, 4, 1);
	pairs_learn(o->sign, c->sign, 2);
	trees_learn(class_tree, o->class[0], 10, c->class[0], 11, 2);
	pairs_learn(o->bit0, c->bit0, 2);
	pairs_learn(o->bits[0], c->bits[0], 20);
	trees_learn(joint_tree, o->part0[0][0], 3, c->part0[0][0], 4, 4);
	trees_learn(joint_tree, o->part[0], 3, c->part[0], 4, 2);
	if (v->fine) {
		pairs_learn(o->fine0, c->fine0, 2);
		pairs_learn(o->fine, c->fine, 2);
	}
}

/* The odds are first those that the slot had, not what the header made. */
static void
learn(struct vp9 *v)
{
	struct odds o = v->saved[v->slot];

	if (v->learn) {
		if (v->still) {
			memcpy(o.size, v->odds.size, sizeof o.size);
			memcpy(o.skip, v->odds.skip, sizeof o.skip);
		}
		v->odds = o;
		tokens_learn(v);
		if (!v->still)
			others_learn(v);
	}
	if (v->keep)
		v->saved[v->slot] = v->odds;
}

/* ---- Blocks ---- */
/* The block that's being read */
struct here {
	struct vp9 *v;
	struct bools b;
	struct cell *k;
	const struct cell *up, *left;	/* NULL if there's none */
	int x, y;			/* in 8 pixels */
	int inside;			/* of the odds of how it moves */
	struct move best[2], nearest[2], near[2];
	struct counts *count;
	int from_col, to_col;		/* of the tile */
	uint8_t left_cut[8], left_part[8], left_any[3][16];
	int16_t *c;
};

/* What a column of tiles needs for itself, so that several can be read at
 * once */
struct work {
	_Alignas(16) int16_t c[1024];
	struct here h;
	struct counts count;
	const uint8_t *data[4];		/* for each row */
	size_t n[4];
};

static bool
alike(struct move a, struct move b)
{
	return a.x == b.x && a.y == b.y;
}

static int
part_near(struct vp9 *v, int x, int y, int kind)
{
	int w = within(wide8[kind], 0, v->cols - x);
	int h = within(high8[kind], 0, v->rows - y), i, k, part = 7;

	for (i = 0; i < h; i++)
		for (k = 0; k < w; k++) {
			int p = v->parts[(size_t)(y + i) * (size_t)v->cols +
			    (size_t)(x + k)];

			part = p < part ? p : part;
		}
	return part;
}

static void
part_read(struct here *h)
{
	struct vp9 *v = h->v;
	struct cell *k = h->k;
	int i, near, w = wide8[k->kind], n = high8[k->kind];

	k->part = 0;
	if (!v->parts_on || (v->still && !v->parts_map))
		return;
	if (v->still) {
		k->part = (uint8_t)walk(&h->b, part_tree, v->part_odds);
	} else {
		k->part = (uint8_t)part_near(v, h->x, h->y, k->kind);
		if (v->parts_map && v->parts_near) {
			near = flip(&h->b, v->near_odds[h->left_part[h->y &
			    7] + v->up_part[h->x]]);
			if (!near)
				k->part = (uint8_t)walk(&h->b, part_tree,
				    v->part_odds);
			memset(v->up_part + h->x, near, (size_t)w);
			for (i = 0; i < n; i++)
				h->left_part[(h->y + i) & 7] = (uint8_t)near;
		} else if (v->parts_map)
			k->part = (uint8_t)walk(&h->b, part_tree,
			    v->part_odds);
	}
	if (v->parts_map)
		for (i = 0; i < within(n, 0, v->rows - h->y); i++)
			memset(v->parts_new + (size_t)(h->y + i) *
			    (size_t)v->cols + h->x, k->part, (size_t)within(w,
			    0, v->cols - h->x));
}

static bool
feature(const struct vp9 *v, const struct cell *k, int what)
{
	return v->parts_on && v->feature[k->part][what];
}

static void
skip_read(struct here *h)
{
	struct vp9 *v = h->v;
	int c = (h->up ? h->up->skip : 0) + (h->left ? h->left->skip : 0);

	h->k->skip = 1;
	if (feature(v, h->k, PART_SKIP))
		return;
	h->k->skip = (uint8_t)flip(&h->b, v->odds.skip[c]);
	h->count->skip[c][h->k->skip]++;
}

static void
size_choose(struct here *h, bool any)
{
	struct vp9 *v = h->v;
	struct cell *k = h->k;
	int most = largest[k->kind], a = most, l = most, c;

	if (!any || v->sizes != SIZE_ANY || k->kind < S8) {
		c = v->sizes > 3 ? 3 : v->sizes;
		k->size = (uint8_t)(most < c ? most : c);
		return;
	}
	if (h->up && !h->up->skip)
		a = h->up->size;
	if (h->left && !h->left->skip)
		l = h->left->size;
	if (!h->left)
		l = a;
	if (!h->up)
		a = l;
	c = a + l > most;
	k->size = (uint8_t)walk(&h->b, size_tree[most - 1], v->odds.size[most][
	    c]);
	h->count->size[most][c][k->size]++;
}

/* All of a still picture. What the four parts of a block had counts for those
 * around it. */
static void
still_way(struct here *h)
{
	struct cell *k = h->k;
	int w = wide4[k->kind], n = high4[k->kind], x, y, u, l, i;

	if (k->kind >= S8)
		w = n = 2;
	for (y = 0; y < 2; y += n)
		for (x = 0; x < 2; x += w) {
			u = y ? k->small[x] : h->up ? h->up->small[2 + x] : 0;
			l = x ? k->small[y * 2] : h->left ? h->left->small[y *
			    2 + 1] : 0;
			u = walk(&h->b, way_tree, key_way_odds[u][l]);
			for (i = 0; i < n * w; i++)
				k->small[(y + i / w) * 2 + x + i % w] =
				    (uint8_t)u;
		}
	k->way = k->small[3];
	k->way_uv = (uint8_t)walk(&h->b, way_tree, key_way_uv_odds[k->way]);
}

static void
here_way(struct here *h)
{
	static const uint8_t group[13] = { 0, 0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 3,
	    3 };
	struct vp9 *v = h->v;
	struct cell *k = h->k;
	int w = wide4[k->kind], n = high4[k->kind], x, y, m, i;
	int c = group[k->kind];

	if (k->kind >= S8)
		w = n = 2;
	for (y = 0; y < 2; y += n)
		for (x = 0; x < 2; x += w) {
			m = walk(&h->b, way_tree, v->odds.way[c]);
			h->count->way[c][m]++;
			for (i = 0; i < n * w; i++)
				k->small[(y + i / w) * 2 + x + i % w] =
				    (uint8_t)m;
		}
	k->way = k->small[3];
	k->way_uv = (uint8_t)walk(&h->b, way_tree, v->odds.way_uv[k->way]);
	h->count->way_uv[k->way][k->way_uv]++;
}

/* ---- Which old pictures ---- */
static bool
has(const struct cell *k, int from)
{
	return k->from[0] == from || k->from[1] == from;
}

/* How the two around it hint at these: the sections on comp_mode, comp_ref,
 * single_ref_p1 and single_ref_p2 in 9.3.2 */
static int
two_hint(const struct here *h)
{
	const struct cell *u = h->up, *l = h->left;
	int f = h->v->fixed;

	if (u && l) {
		if (!u->from[1] && !l->from[1])
			return (u->from[0] == f) ^ (l->from[0] == f);
		if (!u->from[1])
			return 2 + (u->from[0] == f || !u->from[0]);
		if (!l->from[1])
			return 2 + (l->from[0] == f || !l->from[0]);
		return 4;
	}
	if (!u)
		u = l;
	return u ? u->from[1] ? 3 : u->from[0] == f : 1;
}

static int
which_two_hint(const struct here *h)
{
	const struct vp9 *v = h->v;
	const struct cell *u = h->up, *l = h->left;
	int f = v->fixed, a = v->choice[0], b = v->choice[1];
	int at = !v->turned[f], fu, fl, one, two;

	if (u && l) {
		if (!u->from[0] && !l->from[0])
			return 2;
		if (!u->from[0] || !l->from[0]) {
			if (!u->from[0])
				u = l;
			return 1 + 2 * (u->from[u->from[1] ? at : 0] != b);
		}
		fu = u->from[u->from[1] ? at : 0];
		fl = l->from[l->from[1] ? at : 0];
		if (fu == fl && b == fu)
			return 0;
		if (!u->from[1] && !l->from[1]) {
			if ((fu == f && fl == a) || (fl == f && fu == a))
				return 4;
			return fu == fl ? 3 : 1;
		}
		if (!u->from[1] || !l->from[1]) {
			two = l->from[1] ? fl : fu;
			one = u->from[1] ? fl : fu;
			if (two == b && one != b)
				return 1;
			if (one == b && two != b)
				return 2;
			return 4;
		}
		return fu == fl ? 4 : 2;
	}
	if (!u)
		u = l;
	if (!u || !u->from[0])
		return 2;
	return u->from[1] ? 4 * (u->from[at] != b) : 3 * (u->from[0] != b);
}

static int
last_hint(const struct here *h)
{
	const struct cell *u = h->up, *l = h->left, *t;

	if (u && l && u->from[0] && l->from[0]) {
		if (!u->from[1] && !l->from[1])
			return 2 * (u->from[0] == LAST) + 2 * (l->from[0] ==
			    LAST);
		if (u->from[1] && l->from[1])
			return 1 + (has(u, LAST) || has(l, LAST));
		if (u->from[1]) {
			t = u;
			u = l;
			l = t;
		}
		return (u->from[0] == LAST ? 3 : 0) + has(l, LAST);
	}
	if (u && l && !u->from[0])
		u = l;
	if (!u)
		u = l;
	if (!u || !u->from[0])
		return 2;
	return u->from[1] ? 1 + has(u, LAST) : 4 * (u->from[0] == LAST);
}

static int
golden_hint(const struct here *h)
{
	const struct cell *u = h->up, *l = h->left, *t;

	if (u && l) {
		if (!u->from[0] && !l->from[0])
			return 2;
		if (!u->from[0] || !l->from[0]) {
			if (!u->from[0])
				u = l;
			if (u->from[1])
				return 1 + 2 * has(u, GOLDEN);
			return u->from[0] == LAST ? 3 : 4 * (u->from[0] ==
			    GOLDEN);
		}
		if (!u->from[1] && !l->from[1]) {
			if (u->from[0] == LAST && l->from[0] == LAST)
				return 3;
			if (u->from[0] == LAST)
				return 4 * (l->from[0] == GOLDEN);
			if (l->from[0] == LAST)
				return 4 * (u->from[0] == GOLDEN);
			return 2 * (u->from[0] == GOLDEN) + 2 * (l->from[0] ==
			    GOLDEN);
		}
		if (u->from[1] && l->from[1])
			return u->from[0] == l->from[0] && u->from[1] ==
			    l->from[1] ? 3 * has(u, GOLDEN) : 2;
		if (u->from[1]) {
			t = u;
			u = l;
			l = t;
		}
		if (u->from[0] == GOLDEN)
			return 3 + has(l, GOLDEN);
		if (u->from[0] == OTHER)
			return has(l, GOLDEN);
		return 1 + 2 * has(l, GOLDEN);
	}
	if (!u)
		u = l;
	if (!u || !u->from[0] || (u->from[0] == LAST && !u->from[1]))
		return 2;
	return u->from[1] ? 3 * has(u, GOLDEN) : 4 * (u->from[0] == GOLDEN);
}

static void
from_read(struct here *h)
{
	struct vp9 *v = h->v;
	struct cell *k = h->k;
	struct bools *b = &h->b;
	int c, two = v->twos == 1, w;

	k->from[1] = 0;
	if (feature(v, k, PART_FROM)) {
		k->from[0] = (uint8_t)v->value[k->part][PART_FROM];
		return;
	}
	if (v->twos == 2) {
		c = two_hint(h);
		two = flip(b, v->odds.two[c]);
		h->count->two[c][two]++;
	}
	if (two) {
		c = which_two_hint(h);
		w = flip(b, v->odds.which_two[c]);
		h->count->which_two[c][w]++;
		c = v->turned[v->fixed];
		k->from[c] = (uint8_t)v->fixed;
		k->from[!c] = (uint8_t)v->choice[w];
		return;
	}
	c = last_hint(h);
	w = flip(b, v->odds.which[c][0]);
	h->count->which[c][0][w]++;
	k->from[0] = LAST;
	if (w) {
		c = golden_hint(h);
		w = flip(b, v->odds.which[c][1]);
		h->count->which[c][1][w]++;
		k->from[0] = w ? OTHER : GOLDEN;
	}
}

/* ---- Moves ---- */
struct list {
	struct move m[2];
	int n;
};

static void
list_add(struct list *l, struct move m)
{
	if (l->n == 0 || (l->n == 1 && !alike(m, l->m[0])))
		l->m[l->n++] = m;
}

static struct move
move_within(const struct here *h, struct move m, int border)
{
	const struct vp9 *v = h->v;
	int kind = h->k->kind;

	m.y = (int16_t)within(m.y, -h->y * 64 - border, (v->rows - high8[kind] -
	    h->y) * 64 + border);
	m.x = (int16_t)within(m.x, -h->x * 64 - border, (v->cols - wide8[kind] -
	    h->x) * 64 + border);
	return m;
}

static void
list_same(struct list *l, const struct cell *k, int from)
{
	if (k->from[0] == from)
		list_add(l, k->move[0][3]);
	else if (k->from[1] == from)
		list_add(l, k->move[1][3]);
}

static void
list_other(struct list *l, const struct vp9 *v, const struct cell *k, int from)
{
	struct move m;
	int i;

	for (i = 0; i < 2; i++) {
		if (k->from[i] == THIS || k->from[i] == from || (i == 1 &&
		    alike(k->move[0][3], k->move[1][3])))
			continue;
		m = k->move[i][3];
		if (v->turned[k->from[i]] != v->turned[from]) {
			m.x = (int16_t)-m.x;
			m.y = (int16_t)-m.y;
		}
		list_add(l, m);
	}
}

/* The two moves that are most like what's around it, for all of it or, from
 * 0 on, one of its four parts */
static struct list
moves_near(struct here *h, int from, int part)
{
	/* Where it looks: up, then to the right */
	static const int8_t places[13][8][2] = {
#define FEW { { -1, 0 }, { 0, -1 }, { -1, -1 }, { -2, 0 }, { 0, -2 }, \
	{ -2, -1 }, { -1, -2 }, { -2, -2 } }
		FEW, FEW, FEW, FEW,
#undef FEW
		{ { 0, -1 }, { -1, 0 }, { 1, -1 }, { -1, -1 }, { 0, -2 },
		    { -2, 0 }, { -2, -1 }, { -1, -2 } },
		{ { -1, 0 }, { 0, -1 }, { -1, 1 }, { -1, -1 }, { -2, 0 },
		    { 0, -2 }, { -1, -2 }, { -2, -1 } },
		{ { -1, 0 }, { 0, -1 }, { -1, 1 }, { 1, -1 }, { -1, -1 },
		    { -3, 0 }, { 0, -3 }, { -3, -3 } },
		{ { 0, -1 }, { -1, 0 }, { 2, -1 }, { -1, -1 }, { -1, 1 },
		    { 0, -3 }, { -3, 0 }, { -3, -3 } },
		{ { -1, 0 }, { 0, -1 }, { -1, 2 }, { -1, -1 }, { 1, -1 },
		    { -3, 0 }, { 0, -3 }, { -3, -3 } },
		{ { -1, 1 }, { 1, -1 }, { -1, 2 }, { 2, -1 }, { -1, -1 },
		    { -3, 0 }, { 0, -3 }, { -3, -3 } },
		{ { 0, -1 }, { -1, 0 }, { 4, -1 }, { -1, 2 }, { -1, -1 },
		    { 0, -3 }, { -3, 0 }, { 2, -1 } },
		{ { -1, 0 }, { 0, -1 }, { -1, 4 }, { 2, -1 }, { -1, -1 },
		    { -3, 0 }, { 0, -3 }, { -1, 2 } },
		{ { -1, 3 }, { 3, -1 }, { -1, 4 }, { 4, -1 }, { -1, -1 },
		    { -1, 0 }, { 0, -1 }, { -1, 6 } },
	};
	static const uint8_t counts[14] = { 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 0, 0,
	    3, 1 };
	static const uint8_t hints[19] = { 2, 3, 4, 1, 3, 0, 0, 0, 0, 5, 5, 0,
	    5, 0, 0, 0, 0, 0, 6 };
	static const uint8_t parts[4][2] = { { 1, 2 }, { 1, 3 }, { 3, 2 },
	    { 3, 3 } };
	struct vp9 *v = h->v;
	const int8_t (*p)[2] = places[h->k->kind];
	const struct cell *near[8], *was;
	struct list l = { { { 0, 0 }, { 0, 0 } }, 0 };
	int i, j, x, y, count = 0;

	for (i = 0; i < 8; i++) {
		y = h->y + p[i][0];
		x = h->x + p[i][1];
		near[i] = y >= 0 && y < v->rows && x >= h->from_col && x <
		    h->to_col ? v->map.at[(size_t)y * (size_t)v->cols +
		    (size_t)x] : NULL;
	}
	was = v->use_before ? v->before.at[(size_t)h->y * (size_t)v->cols +
	    (size_t)h->x] : NULL;
	for (i = 0; i < 2; i++) {
		if (near[i] == NULL)
			continue;
		count += counts[near[i]->way];
		for (j = 0; j < 2; j++)
			if (near[i]->from[j] == from) {
				list_add(&l, near[i]->move[j][part < 0 ? 3 :
				    parts[part][p[i][1] == 0]]);
				break;
			}
	}
	h->inside = hints[count];
	for (i = 2; i < 8 && l.n < 2; i++)
		if (near[i] != NULL)
			list_same(&l, near[i], from);
	if (was && l.n < 2)
		list_same(&l, was, from);
	for (i = 0; i < 8 && l.n < 2; i++)
		if (near[i] != NULL)
			list_other(&l, v, near[i], from);
	if (was && l.n < 2)
		list_other(&l, v, was, from);
	for (i = 0; i < 2; i++)
		l.m[i] = move_within(h, l.m[i], 128);
	return l;
}

static bool
is_small(struct move m)
{
	return abs(m.y) >> 3 < 8 && abs(m.x) >> 3 < 8;
}

static void
moves_best(struct here *h, int i)
{
	struct list l = moves_near(h, h->k->from[i], -1);
	int j;

	for (j = 0; j < 2; j++) {
		struct move m = l.m[j];

		if (!h->v->fine || !is_small(m)) {
			m.y = (int16_t)(m.y & 1 ? m.y - (m.y > 0 ? 1 : -1) :
			    m.y);
			m.x = (int16_t)(m.x & 1 ? m.x - (m.x > 0 ? 1 : -1) :
			    m.x);
		}
		l.m[j] = move_within(h, m, (160 - 4) << 3);
	}
	h->best[i] = h->nearest[i] = l.m[0];
	h->near[i] = l.m[1];
}

/* The same for one of the four parts of 8x8 */
static void
moves_small(struct here *h, int part, int i)
{
	struct list l = moves_near(h, h->k->from[i], part), s = { { { 0, 0 },
	    { 0, 0 } }, 0 };
	const struct move *m = h->k->move[i];

	if (part == 0) {
		h->nearest[i] = l.m[0];
		h->near[i] = l.m[1];
		return;
	}
	if (part == 3) {
		list_add(&s, m[2]);
		list_add(&s, m[1]);
	}
	list_add(&s, m[0]);
	list_add(&s, l.m[0]);
	list_add(&s, l.m[1]);
	h->nearest[i] = s.m[0];
	h->near[i] = s.m[1];
}

static int
move_part(struct here *h, int i, bool fine)
{
	struct bools *b = &h->b;
	const struct odds *o = &h->v->odds;
	struct counts *c = h->count;
	int sign, class, d = 0, k, part, f = 1, bit;

	sign = flip(b, o->sign[i]);
	c->sign[i][sign]++;
	class = walk(b, class_tree, o->class[i]);
	c->class[i][class]++;
	if (class == 0) {
		d = flip(b, o->bit0[i]);
		c->bit0[i][d]++;
		part = walk(b, joint_tree, o->part0[i][d]);
		c->part0[i][d][part]++;
		if (fine)
			f = flip(b, o->fine0[i]);
		c->fine0[i][f]++;
		k = 1;
	} else {
		for (k = 0; k < class; k++) {
			bit = flip(b, o->bits[i][k]);
			c->bits[i][k][bit]++;
			d |= bit << k;
		}
		part = walk(b, joint_tree, o->part[i]);
		c->part[i][part]++;
		if (fine)
			f = flip(b, o->fine[i]);
		c->fine[i][f]++;
		k = (2 << (class + 2)) + 1;
	}
	k += d << 3 | part << 1 | f;
	return sign ? -k : k;
}

static struct move
move_read(struct here *h, struct move from)
{
	bool fine = h->v->fine && is_small(from);
	int joint = walk(&h->b, joint_tree, h->v->odds.joint);

	h->count->joint[joint]++;
	if (joint & 2)
		from.y = (int16_t)(from.y + move_part(h, 0, fine));
	if (joint & 1)
		from.x = (int16_t)(from.x + move_part(h, 1, fine));
	return from;
}

static int
old_way(struct here *h)
{
	int i = walk(&h->b, old_tree, h->v->odds.old_way[h->inside]);

	h->count->old_way[h->inside][i]++;
	return NEAREST + i;
}

static struct move
move_get(struct here *h, int way, int i)
{
	return way == NEAREST ? h->nearest[i] : way == NEAR ? h->near[i] :
	    way == NEW ? move_read(h, h->best[i]) : (struct move){ 0, 0 };
}

static void
smooth_choose(struct here *h)
{
	struct vp9 *v = h->v;
	int l = h->left && h->left->from[0] ? h->left->smooth : 3;
	int u = h->up && h->up->from[0] ? h->up->smooth : 3, c;

	h->k->smooth = (uint8_t)v->smooth;
	if (v->smooth != SMOOTH_ANY)
		return;
	c = l == u ? l : l == 3 ? u : u == 3 ? l : 3;
	h->k->smooth = (uint8_t)walk(&h->b, smooth_tree, v->odds.smooth[c]);
	h->count->smooth[c][h->k->smooth]++;
}

static void
moves_read(struct here *h)
{
	struct cell *k = h->k;
	int i, j, x, y, w, n, two, hint;
	struct move m[2];

	from_read(h);
	two = k->from[1] != 0;
	for (i = two; i >= 0; i--)
		moves_best(h, i);
	/* What counts for its odds is where the first picture was. */
	hint = h->inside;
	k->way = ZERO;
	if (!feature(h->v, k, PART_SKIP) && k->kind >= S8)
		k->way = (uint8_t)old_way(h);
	smooth_choose(h);
	if (k->kind >= S8) {
		for (i = 0; i <= two; i++) {
			m[i] = move_get(h, k->way, i);
			for (j = 0; j < 4; j++)
				k->move[i][j] = m[i];
		}
		return;
	}
	w = wide4[k->kind];
	n = high4[k->kind];
	for (y = 0; y < 2; y += n)
		for (x = 0; x < 2; x += w) {
			h->inside = hint;
			k->way = (uint8_t)old_way(h);
			for (i = 0; i <= two; i++)
				if (k->way == NEAREST || k->way == NEAR)
					moves_small(h, y * 2 + x, i);
			for (i = 0; i <= two; i++) {
				m[i] = move_get(h, k->way, i);
				for (j = 0; j < n * w; j++)
					k->move[i][(y + j / w) * 2 + x + j %
					    w] = m[i];
			}
		}
}

/* ---- Coefficients ---- */
/* Gives how many there are. o: what's likely in each band, by how large those
 * near it are */
static int
tokens_read(struct here *h, int size, int color, int old, const struct order *w,
    int hint, const int *step, int16_t *out)
{
	static const uint8_t bands4[16] = { 0, 1, 1, 2, 2, 2, 3, 3, 3, 3, 4, 4,
	    4, 5, 5, 5 };
	static const uint8_t more6[14] = { 254, 254, 254, 252, 249, 243, 230,
	    196, 177, 153, 140, 133, 130, 129 };
	struct bools b = h->b;
	const uint8_t (*odds)[6][3] = h->v->odds.token[size][color][old];
	uint32_t (*count)[6][3] = h->count->token[size][color][old];
	uint32_t (*more)[6][2] = h->count->more[size][color][old];
	const uint8_t *band = size == 0 ? bands4 : band_of, *o, *t;
	uint8_t seen[1024];
	int most = 16 << (size * 2), c, x, v, e, by = step[0], i;

	for (c = 0; c < most; ) {
		x = band[c];
		o = odds[x][hint];
		v = flip(&b, o[0]);
		more[x][hint][v]++;
		if (!v)
			break;
		while (!flip(&b, o[1])) {
			count[x][hint][0]++;
			seen[w->at[c]] = 0;
			by = step[1];
			if (++c == most)
				goto out;	/* it's broken */
			hint = (1 + seen[w->near[c][0]] + seen[w->near[c][
			    1]]) >> 1;
			x = band[c];
			o = odds[x][hint];
		}
		if (!flip(&b, o[2])) {
			count[x][hint][1]++;
			v = 1;
			e = 1;
		} else {
			count[x][hint][2]++;
			t = tails[o[2]];
			if (!flip(&b, t[0])) {
				if (!flip(&b, t[1])) {
					v = 2;
					e = 2;
				} else {
					v = 3 + flip(&b, t[2]);
					e = 3;
				}
			} else if (!flip(&b, t[3])) {
				e = 4;
				if (!flip(&b, t[4]))
					v = 5 + flip(&b, 159);
				else {
					v = 7 + 2 * flip(&b, 165);
					v += flip(&b, 145);
				}
			} else {
				e = 5;
				if (!flip(&b, t[5])) {
					if (!flip(&b, t[6])) {
						v = flip(&b, 173);
						v = v * 2 + flip(&b, 148);
						v = v * 2 + flip(&b, 140) + 11;
					} else {
						v = flip(&b, 176);
						v = v * 2 + flip(&b, 155);
						v = v * 2 + flip(&b, 140);
						v = v * 2 + flip(&b, 135) + 19;
					}
				} else if (!flip(&b, t[7])) {
					v = flip(&b, 180);
					v = v * 2 + flip(&b, 157);
					v = v * 2 + flip(&b, 141);
					v = v * 2 + flip(&b, 134);
					v = v * 2 + flip(&b, 130) + 35;
				} else {
					for (v = i = 0; i < 14; i++)
						v = v * 2 + flip(&b, more6[i]);
					v += 67;
				}
			}
		}
		seen[w->at[c]] = (uint8_t)e;
		v = v * by >> (size == 3);
		out[w->place[c]] = (int16_t)(flip(&b, 128) ? -v : v);
		by = step[1];
		if (++c < most)
			hint = (1 + seen[w->near[c][0]] + seen[w->near[c][
			    1]]) >> 1;
	}
out:
	h->b = b;
	return c;
}

/* ---- What's guessed ---- */
/* From another picture that has another size: 8.5.2.3 and 8.5.2.4 */
static void
move_scaled(struct vp9 *v, const struct image *old, int plane, int x, int y,
    int w, int h, int my, int mx, const int16_t (*tap)[8], bool mean)
{
	uint8_t half[64 * (64 * 5 + 16)], *to;
	int sx = plane ? v->sx : 0, sy = plane ? v->sy : 0;
	int64_t byx = ((int64_t)old->w << 14) / v->w;
	int64_t byy = ((int64_t)old->h << 14) / v->h;
	int lastx = ((old->w + sx) >> sx) - 1, lasty = ((old->h + sy) >> sy) -
	    1;
	int stepx = (int)(16 * byx >> 14), stepy = (int)(16 * byy >> 14);
	int fromx = (int)((x * byx >> 14) << 4) + (int)(mx * byx >> 14) +
	    (int)((16 * (int64_t)(x << sx) * byx >> 14) & 15);
	int fromy = (int)((y * byy >> 14) << 4) + (int)(my * byy >> 14) +
	    (int)((16 * (int64_t)(y << sy) * byy >> 14) & 15);
	int high = (((h - 1) * stepy + 15) >> 4) + 8, r, c, t, p, s;
	const uint8_t *row;

	for (r = 0; r < high; r++) {
		row = old->p[plane] + (ptrdiff_t)old->s[plane] * within((fromy
		    >> 4) + r - 3, 0, lasty);
		for (c = 0; c < w; c++) {
			p = fromx + stepx * c;
			for (s = t = 0; t < 8; t++)
				s += tap[p & 15][t] * row[within((p >> 4) + t -
				    3, 0, lastx)];
			half[r * 64 + c] = to_byte((s + 64) >> 7);
		}
	}
	to = v->now->p[plane] + y * (ptrdiff_t)v->now->s[plane] + x;
	for (r = 0; r < h; r++, to += v->now->s[plane])
		for (c = 0; c < w; c++) {
			p = (fromy & 15) + stepy * r;
			for (s = t = 0; t < 8; t++)
				s += tap[p & 15][t] * half[((p >> 4) + t) *
				    64 + c];
			s = to_byte((s + 64) >> 7);
			to[c] = (uint8_t)(mean ? (to[c] + s + 1) >> 1 : s);
		}
}

/* w by h pixels of a plane at x, y, for the part of the block */
static void
old_make(struct here *h, int plane, int x, int y, int w, int n, int part)
{
	struct vp9 *v = h->v;
	const struct cell *k = h->k;
	const int16_t (*tap)[8] = taps[k->smooth];
	int sx = plane ? v->sx : 0, sy = plane ? v->sy : 0, i, my, mx;
	int bw = wide8[k->kind] * 8, bh = high8[k->kind] * 8, by;

	for (i = 0; i < 2 && k->from[i]; i++) {
		const struct image *old = v->old[v->ref[k->from[i]]];
		const struct move *m = &k->move[i][part];

		my = m->y;
		mx = m->x;
		if (k->kind < S8 && (sx || sy)) {
			/* The mean of those that share the colors */
			by = sx && sy ? 4 : 2;
			if (by == 4) {
				m = k->move[i];
				my = m[0].y + m[1].y + m[2].y + m[3].y;
				mx = m[0].x + m[1].x + m[2].x + m[3].x;
			} else {
				my += m[sx ? 1 : 2].y;
				mx += m[sx ? 1 : 2].x;
			}
			my = (my + (my < 0 ? -by : by) / 2) / by;
			mx = (mx + (mx < 0 ? -by : by) / 2) / by;
		}
		/* Now in 16ths of what the plane has */
		by = (4 + (bh >> sy)) * 16;
		my = within((2 * my) >> sy, (-(h->y * 128) >> sy) - by,
		    ((v->rows * 8 - bh - h->y * 8) * 16 >> sy) + by - 16);
		by = (4 + (bw >> sx)) * 16;
		mx = within((2 * mx) >> sx, (-(h->x * 128) >> sx) - by,
		    ((v->cols * 8 - bw - h->x * 8) * 16 >> sx) + by - 16);
		if (old->w != v->w || old->h != v->h) {
			move_scaled(v, old, plane, x, y, w, n, my, mx, tap,
			    i > 0);
			continue;
		}
		film_move(v->now->p[plane] + y * (ptrdiff_t)v->now->s[plane] +
		    x, v->now->s[plane], old->p[plane], old->s[plane],
		    (old->w + sx) >> sx, (old->h + sy) >> sy, x + (mx >> 4),
		    y + (my >> 4), w, n, mx & 15 ? tap[mx & 15] : NULL,
		    my & 15 ? tap[my & 15] : NULL, i > 0);
	}
}

/* 4 << size pixels at x, y out of what's next to them */
static void
here_make(struct here *h, int plane, int x, int y, int size, int way,
    bool more_right, bool has_left, bool has_up)
{
	struct vp9 *v = h->v;
	int n = 4 << size, stride = v->now->s[plane], i, have;
	int wide = (v->cols * 8) >> (plane ? v->sx : 0);
	int high = (v->rows * 8) >> (plane ? v->sy : 0);
	uint8_t *at = v->now->p[plane] + y * (ptrdiff_t)stride + x;
	uint8_t row[16 + 64 + 8], left[32], *up = row + 16;

	if (has_up) {
		have = wide - x;
		if (have > n && size == 0 && more_right)
			i = 2 * n < have ? 2 * n : have;
		else
			i = n < have ? n : have;
		memcpy(up, at - stride, (size_t)i);
		memset(up + i, up[i - 1], (size_t)(2 * n - i));
		up[-1] = has_left ? at[-stride - 1] : 129;
	} else
		memset(up - 1, 127, (size_t)(2 * n + 1));
	if (has_left) {
		have = high - y;
		for (i = 0; i < n && i < have; i++)
			left[i] = at[i * stride - 1];
		for (; i < n; i++)
			left[i] = left[i - 1];
	} else
		memset(left, 129, (size_t)n);
	film_guess(at, stride, size + 2, way, up, left, has_up, has_left);
}

/* ---- A block with all of its pixels ---- */
static bool
block_plane(struct here *h, int plane)
{
	/* How the rows and columns are done, by the way it's guessed */
	static const uint8_t sines[14] = { 0, 1, 2, 0, 3, 1, 2, 2, 1, 3 };
	struct vp9 *v = h->v;
	struct cell *k = h->k;
	int sx = plane ? v->sx : 0, sy = plane ? v->sy : 0, size = k->size;
	int kind = k->kind < S8 ? S8 : k->kind, old = k->from[0] != THIS;
	int w = wide4[kind] >> sx, n = high4[kind] >> sy, most, step;
	int x0 = h->x * 8 >> sx, y0 = h->y * 8 >> sy, x, y, i, way, part = 0;
	int wide = (v->cols * 2) >> sx, high = (v->rows * 2) >> sy, how, got;
	uint8_t *up = v->up_any[plane] + (x0 >> 2);
	uint8_t *left = h->left_any[plane] + ((y0 >> 2) & 15);
	bool any = false;

	if (sy)
		left = h->left_any[plane] + ((y0 >> 2) & 7);
	if (plane) {
		if (k->kind < S8)
			size = 0;
		for (most = 0; most < 3 && 2 << most <= w && 2 << most <= n; )
			most++;
		size = size < most ? size : most;
	}
	step = 1 << size;
	/* In fours, that are in the picture */
	wide -= x0 >> 2;
	high -= y0 >> 2;
	if (old) {
		if (k->kind >= S8)
			old_make(h, plane, x0, y0, w * 4, n * 4, 0);
		else
			for (y = 0; y < n; y++)
				for (x = 0; x < w; x++)
					old_make(h, plane, x0 + 4 * x, y0 + 4 *
					    y, 4, 4, y * w + x);
		if (k->skip) {
			memset(up, 0, (size_t)w);
			memset(left, 0, (size_t)n);
			return false;
		}
	}
	for (y = 0; y < n; y += step)
		for (x = 0; x < w; x += step, part++) {
			uint8_t *to = v->now->p[plane] + (y0 + 4 * y) *
			    (ptrdiff_t)v->now->s[plane] + x0 + 4 * x;
			int a = 0, l = 0;

			if (x >= wide || y >= high) {
				memset(up + x, 0, (size_t)step);
				memset(left + y, 0, (size_t)step);
				continue;
			}
			way = plane ? k->way_uv : k->kind < S8 ?
			    k->small[part] : k->way;
			if (!old)
				here_make(h, plane, x0 + 4 * x, y0 + 4 * y,
				    size, way, x + step < w, h->left || x > 0,
				    h->up || y > 0);
			if (k->skip) {
				memset(up + x, 0, (size_t)step);
				memset(left + y, 0, (size_t)step);
				continue;
			}
			how = plane || size == 3 || old || v->exact ? 0 :
			    sines[way];
			for (i = 0; i < step; i++) {
				a |= x + i < wide && up[x + i];
				l |= y + i < high && left[y + i];
			}
			got = tokens_read(h, size, plane > 0, old,
			    &orders[size][how == 1 ? 2 : how == 2 ? 1 : 0], a +
			    l, v->steps[k->part][plane > 0], h->c);
			memset(up + x, got > 0, (size_t)step);
			memset(left + y, got > 0, (size_t)step);
			if (got == 0)
				continue;
			any = true;
			film_undo(h->c, v->exact ? -1 : size, how & 2, how & 1,
			    orders[size][how == 1 ? 2 : how == 2 ? 1 :
			    0].rows[got], to, v->now->s[plane]);
		}
	return any;
}

static void
block_read(struct here *h, int x, int y, int kind)
{
	struct vp9 *v = h->v;
	struct cell *k = &v->map.all[(size_t)y * (size_t)v->cols + (size_t)x];
	struct cell **at;
	int w = within(wide8[kind], 0, v->cols - x), i, j, old = 0, u, l;
	int n = within(high8[kind], 0, v->rows - y);
	bool any = false;

	at = &v->map.at[(size_t)y * (size_t)v->cols + (size_t)x];
	h->x = x;
	h->y = y;
	h->k = k;
	h->up = y > 0 ? at[-(ptrdiff_t)v->cols] : NULL;
	h->left = x > h->from_col ? at[-1] : NULL;
	k->kind = (uint8_t)kind;
	k->from[0] = k->from[1] = 0;
	part_read(h);
	skip_read(h);
	if (!v->still) {
		if (feature(v, k, PART_FROM))
			old = v->value[k->part][PART_FROM] != THIS;
		else {
			u = h->up && !h->up->from[0];
			l = h->left && !h->left->from[0];
			i = h->up && h->left ? u && l ? 3 : u || l : 2 * (u ||
			    l);
			old = flip(&h->b, v->odds.old[i]);
			h->count->old[i][old]++;
		}
	}
	size_choose(h, !k->skip || !old);
	if (v->still)
		still_way(h);
	else if (old)
		moves_read(h);
	else
		here_way(h);
	for (i = 0; i < 3; i++)
		any |= block_plane(h, i);
	if (old && kind >= S8 && !any)
		k->skip = 1;
	for (j = 0; j < n; j++, at += v->cols)
		for (i = 0; i < w; i++)
			at[i] = k;
}

/* A square of 8 << level pixels, which may be cut up */
static void
square_read(struct here *h, int x, int y, int level)
{
	/* The kinds, by level: whole, two low ones, two narrow ones */
	static const uint8_t kinds[4][4] = { { 3, 2, 1, 0 }, { 6, 5, 4, 3 },
	    { 9, 8, 7, 6 }, { 12, 11, 10, 9 } };
	struct vp9 *v = h->v;
	int n = 1 << level, half = n >> 1, i, cut, kind, c, bit = 8 >> level;
	bool low = y + half < v->rows, right = x + half < v->cols;
	const uint8_t *o;
	int u = 0, l = 0;

	if (x >= v->cols || y >= v->rows)
		return;
	for (i = 0; i < n; i++) {
		u |= v->up_cut[x + i];
		l |= h->left_cut[(y + i) & 7];
	}
	c = (level * 4) + ((l & bit) != 0) * 2 + ((u & bit) != 0);
	o = v->still ? key_cut_odds[c] : v->odds.cut[c];
	cut = low && right ? walk(&h->b, cut_tree, o) : right ? flip(&h->b,
	    o[1]) ? 3 : 1 : low ? flip(&h->b, o[2]) ? 3 : 2 : 3;
	h->count->cut[c][cut]++;
	kind = kinds[level][cut];
	if (level == 0 || cut == 0)
		block_read(h, x, y, kind);
	else if (cut == 1) {
		block_read(h, x, y, kind);
		if (low)
			block_read(h, x, y + half, kind);
	} else if (cut == 2) {
		block_read(h, x, y, kind);
		if (right)
			block_read(h, x + half, y, kind);
	} else {
		square_read(h, x, y, level - 1);
		square_read(h, x + half, y, level - 1);
		square_read(h, x, y + half, level - 1);
		square_read(h, x + half, y + half, level - 1);
	}
	if (level == 0 || cut != 3) {
		static const uint8_t bits_of[17] = { 0, 15, 7, 0, 3, 0, 0, 0,
		    1 };

		memset(v->up_cut + x, bits_of[wide4[kind]], (size_t)n);
		memset(h->left_cut + (y & 7), bits_of[high4[kind]], (size_t)n);
	}
}

static int
tile_at(int i, int n, int by)
{
	int at = (i * ((n + 7) >> 3) >> by) << 3;

	return at < n ? at : n;
}

static void
column_make(void *with, int col, int who)
{
	struct vp9 *v = with;
	struct work *w = &v->work[col];
	struct here *h = &w->h;
	int row, x, y;

	(void)who;
	memset(h, 0, sizeof *h);
	h->v = v;
	h->c = w->c;
	h->count = &w->count;
	h->from_col = tile_at(col, v->cols, v->cols_bits);
	h->to_col = tile_at(col + 1, v->cols, v->cols_bits);
	memset(&w->count, 0, sizeof w->count);
	for (row = 0; row < 1 << v->rows_bits; row++) {
		bools_new(&h->b, w->data[row], w->n[row]);
		flip(&h->b, 128);
		for (y = tile_at(row, v->rows, v->rows_bits); y < tile_at(row +
		    1, v->rows, v->rows_bits); y += 8) {
			memset(h->left_cut, 0, sizeof h->left_cut);
			memset(h->left_part, 0, sizeof h->left_part);
			memset(h->left_any, 0, sizeof h->left_any);
			for (x = h->from_col; x < h->to_col; x += 8)
				square_read(h, x, y, 3);
		}
	}
}

static bool
tiles_make(struct vp9 *v, const uint8_t *p, size_t n)
{
	int row, col, rows = 1 << v->rows_bits, cols = 1 << v->cols_bits;
	size_t len, line = (size_t)(v->up_part - v->up_cut), i;
	uint32_t *sum = (uint32_t *)&v->count;

	if (v->work_n < cols) {
		free(v->work);
		v->work = xcalloc((size_t)cols, sizeof *v->work);
		v->work_n = cols;
	}
	memset(v->up_cut, 0, line * 8);
	for (row = 0; row < rows; row++)
		for (col = 0; col < cols; col++) {
			len = n;
			if (row + 1 < rows || col + 1 < cols) {
				if (n < 4)
					return false;
				len = (size_t)p[0] << 24 | (size_t)p[1] << 16 |
				    (size_t)p[2] << 8 | p[3];
				p += 4;
				n -= 4;
				if (len > n)
					return false;
			}
			v->work[col].data[row] = p;
			v->work[col].n[row] = len;
			p += len;
			n -= len;
		}
	crew_do(v->crew, column_make, v, cols);
	if (v->learn)
		for (col = 0; col < cols; col++) {
			const uint32_t *one = (const uint32_t *)
			    &v->work[col].count;

			for (i = 0; i < sizeof v->count / sizeof *sum; i++)
				sum[i] += one[i];
		}
	return true;
}

/* ---- Smoothing ---- */
/* The edges in one direction of 64 pixels of a plane: flat ones, from the left
 * to the right, or upright ones. 8.8.2 */
static void
smooth_square(struct vp9 *v, int plane, bool flat, int col, int row)
{
	int sx = plane ? v->sx : 0, sy = plane ? v->sy : 0, stride, e, i, size;
	int over = flat ? sy : sx, along = flat ? sx : sy, x, y, level, in;
	int edge, wide, kind;
	const struct cell *k, **line;
	uint8_t *p;

	stride = v->now->s[plane];
	p = v->now->p[plane];
	for (e = 0; e < 16 >> over; e++)
		for (i = 0; i < 8; i += 1 << along) {
			/* In 8 pixels of what's bright */
			x = col + (flat ? i : e << over >> 1);
			y = row + (flat ? e << over >> 1 : i);
			if (x >= v->cols || y >= v->rows)
				break;
			edge = flat ? y * 2 + (over ? 0 : e & 1) : x * 2 +
			    (over ? 0 : e & 1);
			if (edge == 0)
				continue;
			line = (const struct cell **)v->map.at + (size_t)(y >>
			    sy << sy) * (size_t)v->cols;
			k = line[x >> sx << sx];
			level = v->levels[k->part][k->from[0]][k->way >=
			    NEAREST && k->way != ZERO];
			if (level == 0)
				continue;
			size = k->size;
			if (plane) {
				int w = wide4[k->kind] >> sx, n =
				    high4[k->kind] >> sy, most;

				for (most = 0; most < 3 && 2 << most <= w && 2
				    << most <= n; )
					most++;
				size = k->kind < S8 ? 0 : size < most ? size :
				    most;
			}
			kind = over && k->kind < S16 ? S16 : k->kind;
			/* Is it the edge of a block? */
			if (edge % (2 * (flat ? high8 : wide8)[kind]) != 0) {
				if (e & ((1 << size) - 1))
					continue;
				if (k->skip && k->from[0] != THIS)
					continue;
				if (flat && sx && (v->cols & 1) && (e & 1) &&
				    x + 1 >= v->cols)
					continue;
			}
			wide = size == 0 && (e & 7) == 0 ? 1 : size > 2 ? 2 :
			    size;
			if (wide == 2 && over && (flat ? y == v->rows - 1 : x ==
			    v->cols - 1))
				wide = 1;
			in = level >> (v->sharp > 4 ? 2 : v->sharp > 0);
			if (v->sharp > 0 && in > 9 - v->sharp)
				in = 9 - v->sharp;
			if (in < 1)
				in = 1;
			film_smooth(p + (flat ? (row * 8 >> sy) + e * 4 : y *
			    8 >> sy) * (ptrdiff_t)stride + (flat ? x * 8 >>
			    sx : (col * 8 >> sx) + e * 4), stride, flat, wide,
			    level, in);
		}
}

/* Each square changes a bit of those to the left of it and above it, so the row
 * above has to be ahead by two. */
static void
smooth_row(void *with, int row, int who)
{
	struct vp9 *v = with;
	int cols = (v->cols + 7) >> 3, x, plane;

	(void)who;
	for (x = 0; x < cols; x++) {
		if (row > 0)
			crew_wait(v->crew, &v->smoothed[row - 1], x + 2 < cols ?
			    x + 2 : cols);
		for (plane = 0; plane < 3; plane++) {
			smooth_square(v, plane, false, x * 8, row * 8);
			smooth_square(v, plane, true, x * 8, row * 8);
		}
		crew_tell(v->crew, &v->smoothed[row], x + 1);
	}
}

static void
smooth(struct vp9 *v)
{
	int rows = (v->rows + 7) >> 3, i;

	for (i = 0; i < rows; i++)
		atomic_store(&v->smoothed[i], 0);
	crew_do(v->crew, smooth_row, v, rows);
}

/* ---- All of it ---- */
struct vp9 *
vp9_new(void)
{
	struct vp9 *v = xcalloc(1, sizeof *v);

	pthread_once(&once, tables_make);
	return v;
}

void
vp9_free(struct vp9 *v)
{
	int i;

	if (v == NULL)
		return;
	image_keep(&v->images, &v->now, NULL);
	for (i = 0; i < 8; i++)
		image_keep(&v->images, &v->old[i], NULL);
	images_free(&v->images);
	map_free(&v->map);
	map_free(&v->before);
	free(v->parts);
	free(v->parts_new);
	free(v->up_cut);
	free(v->work);
	crew_free(v->crew);
	free(v);
}

struct crew *
vp9_crew(const struct vp9 *v)
{
	return v->crew;
}

/* One picture. 1: there's something to show, -1: it's broken */
static int
picture_read(struct vp9 *v, const uint8_t *data, size_t n)
{
	struct plain b = { data, n, 0 };
	struct image *i;
	struct map m;
	uint8_t *p;
	size_t len;
	int k;

	if (bits(&b, 2) != 2)
		return -1;
	v->profile = bits(&b, 1);
	v->profile += bits(&b, 1) * 2;
	if (v->profile > 1)
		return -1;
	if (bits(&b, 1)) {
		i = v->old[bits(&b, 3)];
		if (i == NULL)
			return -1;
		image_keep(&v->images, &v->now, i);
		return 1;
	}
	len = header_read(v, &b);
	b.at = (b.at + 7) >> 3;
	if (len == 0 || b.at + len > n)
		return -1;
	i = image_new(&v->images, (v->w + 63) & ~63, (v->h + 63) & ~63, v->sx,
	    v->sy);
	if (i == NULL)
		return -1;
	i->w = v->w;
	i->h = v->h;
	i->space = v->space;
	i->full = v->full;
	image_keep(&v->images, &v->now, i);
	/* For a small one they'd be slower. */
	if (!v->has_crew && v->cols * v->rows > 5000) {
		v->crew = crew_new();
		v->has_crew = true;
	}
	v->odds = v->saved[v->slot];
	memset(&v->count, 0, sizeof v->count);
	v->learn = !v->tough && !v->still_odds;
	bools_new(&v->b, data + b.at, len);
	flip(&v->b, 128);
	packed_read(v);
	if (!tiles_make(v, data + b.at + len, n - b.at - len)) {
		v->before.good = false;
		return -1;
	}
	if (v->level)
		smooth(v);
	learn(v);
	if (v->parts_map) {
		p = v->parts;
		v->parts = v->parts_new;
		v->parts_new = p;
	}
	m = v->map;
	v->map = v->before;
	v->before = m;
	v->before.good = true;
	for (k = 0; k < 8; k++)
		if (v->fresh >> k & 1)
			image_keep(&v->images, &v->old[k], i);
	return v->shown;
}

bool
vp9_read(struct vp9 *v, const uint8_t *data, size_t n, struct frame *out)
{
	size_t sizes[8], at, len;
	int many = 1, bytes, i, k, got;
	bool show = false;

	sizes[0] = n;
	/* Several in one, with their sizes at the end */
	if (n > 0 && data[n - 1] >> 5 == 6) {
		many = (data[n - 1] & 7) + 1;
		bytes = (data[n - 1] >> 3 & 3) + 1;
		len = (size_t)(2 + many * bytes);
		if (n >= len && data[n - len] == data[n - 1]) {
			at = n - len + 1;
			for (i = 0; i < many; i++)
				for (sizes[i] = 0, k = 0; k < bytes; k++)
					sizes[i] |= (size_t)data[at++] << (8 *
					    k);
			n -= len;
		} else
			many = 1;
	}
	for (at = 0, i = 0; i < many && at < n; i++) {
		len = sizes[i] < n - at ? sizes[i] : n - at;
		if (len > 0) {
			got = picture_read(v, data + at, len);
			show = got > 0 || (got == 0 && show);
		}
		at += len;
	}
	if (!show || v->now == NULL)
		return false;
	*out = (struct frame){ .w = v->now->w, .h = v->now->h, .sx = v->now->sx,
	    .sy = v->now->sy, .bits = 8, .space = v->now->space,
	    .full = v->now->full, .y = v->now->p[0], .u = v->now->p[1],
	    .v = v->now->p[2], .ys = v->now->s[0], .uvs = v->now->s[1] };
	return true;
}
