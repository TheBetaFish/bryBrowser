/* SPDX-License-Identifier: 0BSD */
/* Vorbis, written from Xiph's specification of it (Vorbis I). */
#include "sound.h"

#include <math.h>
#include <stdlib.h>

#define PI 3.14159265358979323846
#define QUICK 10
#define VALUES_MOST (1 << 21)

/* Here, the lowest bit of each byte is the first. */
struct low {
	const uint8_t *p;
	size_t n;
	uint64_t hold;
	int have;
	bool over;
};

static void
low_fill(struct low *b)
{
	while (b->have <= 56 && b->n > 0) {
		b->hold |= (uint64_t)*b->p++ << b->have;
		b->have += 8;
		b->n--;
	}
}

static uint32_t
low_get(struct low *b, int n)
{
	uint32_t v;

	if (n == 0)
		return 0;
	if (b->have < n)
		low_fill(b);
	v = (uint32_t)(b->hold & ((1ull << n) - 1));
	if (b->have < n) {
		b->over = true;
		b->have = 0;
		b->hold = 0;
		return 0;
	}
	b->hold >>= n;
	b->have -= n;
	return v;
}

struct book {
	int dims, entries;
	int32_t (*next)[2];	/* a tree: where to go on, or ~entry; 0: that
				 * isn't used */
	int32_t quick[1 << QUICK];	/* the same after so many bits; or
					 * -(entry << 5 | bits) - 1 */
	float *values;		/* dims for each entry, or NULL */
};

struct floor0 {
	int order, rate, map, bits, off, nbooks;
	uint8_t books[16];
};

struct floor1 {
	int parts, mult, n;
	uint8_t of[32], dims[16], subs[16], master[16];
	int16_t books[16][8];
	uint16_t x[256];
	uint8_t order[256];		/* from left to right */
	uint8_t below[256], above[256];	/* the neighbours before it */
};

struct floors {
	int type;
	union { struct floor0 zero; struct floor1 one; };
};

struct residue {
	int type, kinds, master;
	uint32_t begin, end, size;
	int16_t books[64][8];
};

struct mapping {
	int maps, steps;
	uint8_t strong[256], angle[256], mux[SOUND_CHANNELS];
	uint8_t floor[16], residue[16];
};

struct vorbis {
	int channels, size[2];
	struct book *books;
	struct floors *floors;
	struct residue *residues;
	struct mapping *mappings;
	int nbooks, nfloors, nresidues, nmappings, nmodes;
	struct { bool big; uint8_t mapping; } modes[64];
	struct waves *waves[2];
	float *slope[2];
	float *was[SOUND_CHANNELS];	/* the right half of the last one */
	int before;			/* how long that was, or 0 */
	float *x[SOUND_CHANNELS], *room;
	uint8_t *kinds;
};

static int
ilog(uint32_t v)
{
	return v == 0 ? 0 : 32 - __builtin_clz(v);
}

/* ---- Codes ---- */

static bool
tree_make(struct book *k, const uint8_t *len)
{
	uint32_t free_at[33] = { 0 };	/* the next code of that length that's
					 * not used, from the left; 0: none */
	int i, j, n = 1, used = 0, last = 0;

	for (i = 0; i < k->entries; i++)
		if (len[i] != 0) {
			used++;
			last = i;
			n += len[i];
		}
	if (used == 0)
		return true;
	if (n > used * 2 + 64)
		n = used * 2 + 64;
	k->next = xcalloc((size_t)n + 40, sizeof(*k->next));
	if (used == 1) {
		/* It should have one bit, which doesn't matter. */
		k->next[0][0] = k->next[0][1] = ~last;
	} else {
		int nodes = 1, room = n + 40;

		for (i = 0; i < k->entries; i++) {
			uint32_t code;
			int l = len[i], at = 0;

			if (l == 0)
				continue;
			if (i >= 0 && nodes == 1 && k->next[0][0] == 0 &&
			    k->next[0][1] == 0) {
				code = 0;
				for (j = 1; j <= l; j++)
					free_at[j] = 1u << (32 - j);
			} else {
				for (j = l; j > 0 && free_at[j] == 0; j--)
					;
				if (j == 0)
					return false;	/* there are too many */
				code = free_at[j];
				free_at[j] = 0;
				for (; j < l; l--)
					free_at[l] = code + (1u << (32 - l));
				l = len[i];
			}
			for (j = 0; j < l - 1; j++) {
				int b = code >> (31 - j) & 1;

				if (k->next[at][b] == 0) {
					if (nodes >= room) {
						room *= 2;
						k->next = xrealloc(k->next,
						    (size_t)room *
						    sizeof(*k->next));
					}
					k->next[nodes][0] = k->next[nodes][1] =
					    0;
					k->next[at][b] = nodes++;
				}
				at = k->next[at][b];
			}
			k->next[at][code >> (31 - j) & 1] = ~i;
		}
		for (i = 1; i <= 32; i++)
			if (free_at[i] != 0)
				return false;		/* or too few */
	}
	for (i = 0; i < 1 << QUICK; i++) {
		int at = 0;

		for (j = 0; j < QUICK && at >= 0; j++)
			at = k->next[at][i >> j & 1];
		k->quick[i] = at >= 0 ? at : ~(~at << 5 | j);
	}
	return true;
}

static float
float_get(struct low *b)
{
	uint32_t v = low_get(b, 32);
	float f = (float)(v & 0x1fffff);

	return ldexpf(v >> 31 ? -f : f, (int)(v >> 21 & 0x3ff) - 788);
}

static bool
book_read(struct low *b, struct book *k)
{
	uint8_t *len;
	bool ok, seq;
	int i, j, type, bits, n;
	float least, step, *mult;
	double root;

	if (low_get(b, 24) != 0x564342)
		return false;
	k->dims = (int)low_get(b, 16);
	k->entries = (int)low_get(b, 24);
	if (k->entries > 1 << 18 || b->over)
		return false;
	len = xcalloc((size_t)k->entries + 1, 1);
	if (low_get(b, 1)) {
		int l = (int)low_get(b, 5) + 1;

		for (i = 0; i < k->entries && l <= 32 && !b->over; l++) {
			int many = (int)low_get(b, ilog((uint32_t)(k->entries -
			    i)));

			if (many > k->entries - i) {
				free(len);
				return false;
			}
			memset(len + i, l, (size_t)many);
			i += many;
		}
	} else {
		bool some = low_get(b, 1);

		for (i = 0; i < k->entries; i++)
			if (!some || low_get(b, 1))
				len[i] = (uint8_t)(low_get(b, 5) + 1);
	}
	ok = !b->over && tree_make(k, len);
	free(len);
	if (!ok)
		return false;
	type = (int)low_get(b, 4);
	if (type == 0)
		return !b->over;
	least = float_get(b);
	step = float_get(b);
	bits = (int)low_get(b, 4) + 1;
	seq = low_get(b, 1);
	if (type > 2 || k->dims == 0 || (int64_t)k->entries * k->dims >
	    VALUES_MOST)
		return false;
	n = k->entries * k->dims;
	if (type == 1) {
		/* The most whose power by dims isn't more than there are */
		n = (int)floor(pow(k->entries, 1.0 / k->dims)) + 1;
		for (;; n--) {
			for (root = 1, i = 0; i < k->dims && root <=
			    k->entries; i++)
				root *= n;
			if (root <= k->entries || n == 0)
				break;
		}
	}
	mult = xmalloc(((size_t)n + 1) * sizeof(*mult));
	for (i = 0; i < n; i++)
		mult[i] = (float)low_get(b, bits) * step + least;
	k->values = xmalloc(((size_t)k->entries * (size_t)k->dims + 1) *
	    sizeof(float));
	for (i = 0; i < k->entries; i++) {
		float last = 0;
		int rest = i;

		for (j = 0; j < k->dims; j++) {
			float v = mult[type == 1 ? rest % (n > 0 ? n : 1) : i *
			    k->dims + j] + last;

			if (type == 1 && n > 0)
				rest /= n;
			if (seq)
				last = v;
			k->values[i * k->dims + j] = v;
		}
	}
	free(mult);
	return !b->over && n > 0;
}

/* Which entry comes, or -1 */
static inline int
book_get(const struct book *k, struct low *b)
{
	int32_t at;

	if (b->have < 32)
		low_fill(b);
	if (k->next == NULL || b->have == 0) {
		b->over = true;
		return -1;
	}
	at = k->quick[b->hold & ((1 << QUICK) - 1)];
	if (at < 0) {
		int n = ~at & 31;

		if (n > b->have) {
			b->over = true;
			return -1;
		}
		b->hold >>= n;
		b->have -= n;
		return ~at >> 5;
	}
	b->hold >>= QUICK;
	b->have -= QUICK;
	while (at >= 0 && b->have > 0) {
		at = k->next[at][b->hold & 1];
		b->hold >>= 1;
		b->have--;
	}
	if (at >= 0 || b->have < 0) {
		b->have = 0;
		b->over = true;
		return -1;
	}
	return ~at;
}

/* ---- The setup ---- */

static bool
floor_read(struct vorbis *v, struct low *b, struct floors *f)
{
	int i, j, most = -1;

	f->type = (int)low_get(b, 16);
	if (f->type == 0) {
		struct floor0 *z = &f->zero;

		z->order = (int)low_get(b, 8);
		z->rate = (int)low_get(b, 16);
		z->map = (int)low_get(b, 16);
		z->bits = (int)low_get(b, 6);
		z->off = (int)low_get(b, 8);
		z->nbooks = (int)low_get(b, 4) + 1;
		for (i = 0; i < z->nbooks; i++) {
			z->books[i] = (uint8_t)low_get(b, 8);
			if (z->books[i] >= v->nbooks || v->books[
			    z->books[i]].values == NULL)
				return false;
		}
		return z->rate > 0 && z->map > 0 && z->bits <= 32 && z->order >
		    0;
	}
	if (f->type != 1)
		return false;
	{
		struct floor1 *o = &f->one;
		int bits;

		o->parts = (int)low_get(b, 5);
		for (i = 0; i < o->parts; i++) {
			o->of[i] = (uint8_t)low_get(b, 4);
			if (o->of[i] > most)
				most = o->of[i];
		}
		for (i = 0; i <= most; i++) {
			o->dims[i] = (uint8_t)(low_get(b, 3) + 1);
			o->subs[i] = (uint8_t)low_get(b, 2);
			if (o->subs[i] != 0) {
				o->master[i] = (uint8_t)low_get(b, 8);
				if (o->master[i] >= v->nbooks)
					return false;
			}
			for (j = 0; j < 1 << o->subs[i]; j++) {
				o->books[i][j] = (int16_t)((int)low_get(b, 8) -
				    1);
				if (o->books[i][j] >= v->nbooks)
					return false;
			}
		}
		o->mult = (int)low_get(b, 2) + 1;
		bits = (int)low_get(b, 4);
		o->x[0] = 0;
		o->x[1] = (uint16_t)(1u << bits);
		o->n = 2;
		for (i = 0; i < o->parts; i++)
			for (j = 0; j < o->dims[o->of[i]]; j++) {
				if (o->n >= 65)
					return false;
				o->x[o->n++] = (uint16_t)low_get(b, bits);
			}
		for (i = 0; i < o->n; i++) {
			int k = i;

			for (; k > 0 && o->x[o->order[k - 1]] > o->x[i]; k--)
				o->order[k] = o->order[k - 1];
			o->order[k] = (uint8_t)i;
			if (k > 0 && o->x[o->order[k - 1]] == o->x[i])
				return false;
		}
		for (i = 2; i < o->n; i++) {
			int lo = 0, hi = 1;

			for (j = 0; j < i; j++) {
				if (o->x[j] < o->x[i] && o->x[j] > o->x[lo])
					lo = j;
				if (o->x[j] > o->x[i] && o->x[j] < o->x[hi])
					hi = j;
			}
			o->below[i] = (uint8_t)lo;
			o->above[i] = (uint8_t)hi;
		}
	}
	return !b->over;
}

static bool
residue_read(struct vorbis *v, struct low *b, struct residue *r)
{
	uint8_t many[64];
	int i, j;

	r->type = (int)low_get(b, 16);
	r->begin = low_get(b, 24);
	r->end = low_get(b, 24);
	r->size = low_get(b, 24) + 1;
	r->kinds = (int)low_get(b, 6) + 1;
	r->master = (int)low_get(b, 8);
	if (r->type > 2 || r->begin > r->end || r->master >= v->nbooks ||
	    v->books[r->master].dims == 0)
		return false;
	for (i = 0; i < r->kinds; i++) {
		many[i] = (uint8_t)low_get(b, 3);
		if (low_get(b, 1))
			many[i] |= (uint8_t)(low_get(b, 5) << 3);
	}
	for (i = 0; i < r->kinds; i++)
		for (j = 0; j < 8; j++) {
			r->books[i][j] = -1;
			if (!(many[i] >> j & 1))
				continue;
			r->books[i][j] = (int16_t)low_get(b, 8);
			if (r->books[i][j] >= v->nbooks || v->books[
			    r->books[i][j]].values == NULL)
				return false;
		}
	return !b->over;
}

static bool
mapping_read(struct vorbis *v, struct low *b, struct mapping *m)
{
	int i, bits = ilog((uint32_t)v->channels - 1);

	if (low_get(b, 16) != 0)
		return false;
	m->maps = low_get(b, 1) ? (int)low_get(b, 4) + 1 : 1;
	m->steps = low_get(b, 1) ? (int)low_get(b, 8) + 1 : 0;
	for (i = 0; i < m->steps; i++) {
		m->strong[i] = (uint8_t)low_get(b, bits);
		m->angle[i] = (uint8_t)low_get(b, bits);
		if (m->strong[i] == m->angle[i] || m->strong[i] >=
		    v->channels || m->angle[i] >= v->channels)
			return false;
	}
	if (low_get(b, 2) != 0)
		return false;
	if (m->maps > 1)
		for (i = 0; i < v->channels; i++) {
			m->mux[i] = (uint8_t)low_get(b, 4);
			if (m->mux[i] >= m->maps)
				return false;
		}
	for (i = 0; i < m->maps; i++) {
		low_get(b, 8);
		m->floor[i] = (uint8_t)low_get(b, 8);
		m->residue[i] = (uint8_t)low_get(b, 8);
		if (m->floor[i] >= v->nfloors || m->residue[i] >=
		    v->nresidues)
			return false;
	}
	return !b->over;
}

static bool
setup_read(struct vorbis *v, struct low *b)
{
	int i, n;

	v->nbooks = (int)low_get(b, 8) + 1;
	v->books = xcalloc((size_t)v->nbooks, sizeof(*v->books));
	for (i = 0; i < v->nbooks; i++)
		if (!book_read(b, &v->books[i]))
			return false;
	for (n = (int)low_get(b, 6) + 1; n > 0; n--)
		if (low_get(b, 16) != 0)
			return false;
	v->nfloors = (int)low_get(b, 6) + 1;
	v->floors = xcalloc((size_t)v->nfloors, sizeof(*v->floors));
	for (i = 0; i < v->nfloors; i++)
		if (!floor_read(v, b, &v->floors[i]))
			return false;
	v->nresidues = (int)low_get(b, 6) + 1;
	v->residues = xcalloc((size_t)v->nresidues, sizeof(*v->residues));
	for (i = 0; i < v->nresidues; i++)
		if (!residue_read(v, b, &v->residues[i]))
			return false;
	v->nmappings = (int)low_get(b, 6) + 1;
	v->mappings = xcalloc((size_t)v->nmappings, sizeof(*v->mappings));
	for (i = 0; i < v->nmappings; i++)
		if (!mapping_read(v, b, &v->mappings[i]))
			return false;
	v->nmodes = (int)low_get(b, 6) + 1;
	for (i = 0; i < v->nmodes; i++) {
		v->modes[i].big = low_get(b, 1);
		if (low_get(b, 32) != 0)
			return false;
		v->modes[i].mapping = (uint8_t)low_get(b, 8);
		if (v->modes[i].mapping >= v->nmappings)
			return false;
	}
	return low_get(b, 1) && !b->over;
}

void *
vorbis_new(struct sound *s, const uint8_t *head, size_t n)
{
	const uint8_t *part[3];
	size_t len[3];
	struct vorbis *v;
	struct low b;
	int i, k;

	if (!sound_heads(head, n, part, len) || len[0] < 30 || len[2] < 8 ||
	    memcmp(part[0], "\1vorbis", 7) != 0 || memcmp(part[2],
	    "\5vorbis", 7) != 0)
		return NULL;
	v = xcalloc(1, sizeof(*v));
	b = (struct low){ .p = part[0] + 7, .n = len[0] - 7 };
	low_get(&b, 32);
	s->channels = v->channels = (int)low_get(&b, 8);
	s->rate = (int)low_get(&b, 32);
	low_get(&b, 32);
	low_get(&b, 32);
	low_get(&b, 32);
	v->size[0] = 1 << low_get(&b, 4);
	v->size[1] = 1 << low_get(&b, 4);
	if (v->channels == 0 || v->channels > SOUND_CHANNELS || s->rate <= 0 ||
	    s->rate > 768000 || v->size[0] < 64 || v->size[1] > 8192 ||
	    v->size[0] > v->size[1]) {
		free(v);
		return NULL;
	}
	b = (struct low){ .p = part[2] + 7, .n = len[2] - 7 };
	if (!setup_read(v, &b)) {
		vorbis_free(v);
		return NULL;
	}
	for (i = 0; i < 2; i++) {
		int half = v->size[i] / 2;

		v->waves[i] = waves_new(half);
		v->slope[i] = xmalloc((size_t)half * sizeof(float));
		for (k = 0; k < half; k++) {
			double a = sin((k + 0.5) / half * PI / 2);

			v->slope[i][k] = (float)sin(PI / 2 * a * a);
		}
	}
	for (i = 0; i < v->channels; i++) {
		v->was[i] = xcalloc((size_t)v->size[1], sizeof(float));
		v->x[i] = v->was[i] + v->size[1] / 2;
	}
	v->room = xmalloc((size_t)v->size[1] / 2 * (size_t)(v->channels + 1) *
	    sizeof(float));
	v->kinds = xmalloc((size_t)v->size[1] * (size_t)v->channels);
	return v;
}

void
vorbis_free(void *own)
{
	struct vorbis *v = own;
	int i;

	if (v == NULL)
		return;
	for (i = 0; i < v->nbooks && v->books != NULL; i++) {
		free(v->books[i].next);
		free(v->books[i].values);
	}
	free(v->books);
	free(v->floors);
	free(v->residues);
	free(v->mappings);
	for (i = 0; i < 2; i++) {
		waves_free(v->waves[i]);
		free(v->slope[i]);
	}
	for (i = 0; i < SOUND_CHANNELS; i++)
		free(v->was[i]);
	free(v->room);
	free(v->kinds);
	free(v);
}

void
vorbis_reset(void *own)
{
	((struct vorbis *)own)->before = 0;
}

/* ---- The rough shape ---- */

static int
line_at(int x0, int y0, int x1, int y1, int x)
{
	int dy = y1 - y0, off = abs(dy) * (x - x0) / (x1 - x0);

	return dy < 0 ? y0 - off : y0 + off;
}

/* For how loud: 140 dB in 256 steps */
static float
by_dB(int i)
{
	static const float step = -0.546875f / 20;

	return powf(10, step * (float)(255 - i));
}

/* False if there's nothing in this channel. y gets heights, or -1 for those
 * that aren't needed. */
static bool
floor1_get(const struct vorbis *v, const struct floor1 *f, struct low *b,
    int *y)
{
	static const int ranges[4] = { 256, 128, 86, 64 };
	int range = ranges[f->mult - 1], i, k, n = 2, bits = ilog((uint32_t)
	    range - 1);
	bool used[256];

	if (!low_get(b, 1))
		return false;
	y[0] = (int)low_get(b, bits);
	y[1] = (int)low_get(b, bits);
	for (i = 0; i < f->parts; i++) {
		int c = f->of[i], val = 0;

		if (f->subs[c] != 0)
			val = book_get(&v->books[f->master[c]], b);
		if (val < 0)
			return false;
		for (k = 0; k < f->dims[c]; k++) {
			int book = f->books[c][val & ((1 << f->subs[c]) - 1)];

			val >>= f->subs[c];
			y[n] = book >= 0 ? book_get(&v->books[book], b) : 0;
			if (y[n++] < 0)
				return false;
		}
	}
	if (b->over)
		return false;
	used[0] = used[1] = true;
	for (i = 2; i < f->n; i++) {
		int lo = f->below[i], hi = f->above[i], want = line_at(f->x[lo],
		    y[lo], f->x[hi], y[hi], f->x[i]), high = range - want, low =
		    want, room = 2 * (high < low ? high : low), val = y[i];

		used[i] = val != 0;
		if (val == 0) {
			y[i] = want;
			continue;
		}
		used[lo] = used[hi] = true;
		if (val >= room)
			y[i] = high > low ? val - low + want : want - val +
			    high - 1;
		else
			y[i] = val & 1 ? want - (val + 1) / 2 : want + val / 2;
		if (y[i] < 0 || y[i] >= range)
			y[i] = y[i] < 0 ? 0 : range - 1;
	}
	for (i = 2; i < f->n; i++)
		if (!used[i])
			y[i] = -1 - y[i];
	return true;
}

static void
floor1_draw(const struct floor1 *f, const int *y, const float *dB, float *x,
    int n)
{
	int i, x0 = 0, y0 = y[0] * f->mult, at = 0;

	for (i = 1; i < f->n && x0 < n; i++) {
		int k = f->order[i], x1 = f->x[k], y1, dy, base, step, err = 0,
		    wide, h;

		if (y[k] < 0)
			continue;
		y1 = y[k] * f->mult;
		wide = x1 - x0;
		dy = y1 - y0;
		base = dy / wide;
		step = dy < 0 ? -1 : 1;
		dy = abs(dy) - abs(base) * wide;
		for (h = y0, at = x0; at < x1 && at < n; at++) {
			x[at] *= dB[h & 255];
			err += dy;
			h += base;
			if (err >= wide) {
				err -= wide;
				h += step;
			}
		}
		x0 = x1;
		y0 = y1;
	}
	for (; at < n; at++)
		x[at] *= dB[y0 & 255];
}

static bool
floor0_get(const struct vorbis *v, const struct floor0 *f, struct low *b,
    float *way, float *amp)
{
	uint32_t loud = low_get(b, f->bits);
	int which, n = 0, k;
	const struct book *book;
	float last = 0;

	if (loud == 0 || b->over)
		return false;
	which = (int)low_get(b, ilog((uint32_t)f->nbooks));
	if (which >= f->nbooks)
		return false;
	book = &v->books[f->books[which]];
	while (n < f->order) {
		int e = book_get(book, b);

		if (e < 0)
			return false;
		for (k = 0; k < book->dims && n < f->order; k++)
			way[n++] = book->values[e * book->dims + k] + last;
		last = way[n - 1];
	}
	*amp = (float)((double)loud * f->off / (double)((1ull << f->bits) -
	    1));
	return true;
}

static double
bark(double x)
{
	return 13.1 * atan(0.00074 * x) + 2.24 * atan(0.0000000185 * x * x) +
	    0.0001 * x;
}

static void
floor0_draw(const struct floor0 *f, const float *way, float amp, float *x,
    int n)
{
	int i, k, last = -1;
	float by = 0;

	for (i = 0; i < n; i++) {
		int at = (int)floor(bark((double)f->rate * i / (2.0 * n)) *
		    (f->map / bark(0.5 * f->rate)));

		if (at > f->map - 1)
			at = f->map - 1;
		if (at != last) {
			double w = cos(PI * at / f->map), p = 1, q = 1;

			last = at;
			for (k = 1; k < f->order; k += 2)
				p *= 4 * (cos(way[k]) - w) * (cos(way[k]) - w);
			for (k = 0; k < f->order; k += 2)
				q *= 4 * (cos(way[k]) - w) * (cos(way[k]) - w);
			if (f->order & 1) {
				p *= 1 - w * w;
				q *= 0.25;
			} else {
				p *= (1 - w) / 2;
				q *= (1 + w) / 2;
			}
			by = (float)exp(0.11512925 * (amp / sqrt(p + q) -
			    f->off));
			if (!(by < 1e6f))
				by = 0;
		}
		x[i] *= by;
	}
}

/* ---- The rest ---- */

static void
residue_get(const struct vorbis *v, const struct residue *r, struct low *b,
    float **x, int channels, int n, uint8_t *kinds)
{
	const struct book *master = &v->books[r->master];
	uint32_t end = r->end < (uint32_t)n ? r->end : (uint32_t)n, begin =
	    r->begin < end ? r->begin : end;
	int parts = (int)((end - begin) / r->size), pass, i, k, c, size =
	    (int)r->size;

	for (pass = 0; pass < 8; pass++)
		for (i = 0; i < parts; i += master->dims) {
			if (pass == 0)
				for (c = 0; c < channels; c++) {
					int e;

					if (x[c] == NULL)
						continue;
					e = book_get(master, b);
					if (e < 0)
						return;
					for (k = master->dims - 1; k >= 0;
					    k--) {
						if (i + k < parts)
							kinds[c * parts + i +
							    k] = (uint8_t)(e %
							    r->kinds);
						e /= r->kinds;
					}
				}
			for (k = i; k < i + master->dims && k < parts; k++)
				for (c = 0; c < channels; c++) {
					int which, j, h, e, dims;
					const struct book *book;
					const float *val;
					float *to;

					if (x[c] == NULL)
						continue;
					which = r->books[kinds[c * parts +
					    k]][pass];
					if (which < 0)
						continue;
					book = &v->books[which];
					dims = book->dims;
					to = x[c] + begin + (uint32_t)k *
					    r->size;
					if (r->type == 0) {
						int step = size / dims;

						for (j = 0; j < step; j++) {
							e = book_get(book, b);
							if (e < 0)
								return;
							val = book->values + e
							    * dims;
							for (h = 0; h < dims;
							    h++)
								to[j + h *
								    step] +=
								    val[h];
						}
						continue;
					}
					for (j = 0; j < size;) {
						e = book_get(book, b);
						if (e < 0)
							return;
						val = book->values + e * dims;
						for (h = 0; h < dims && j <
						    size; h++)
							to[j++] += val[h];
					}
				}
		}
}

static void
uncouple(float *m, float *a, int n)
{
	int i;

	for (i = 0; i < n; i++) {
		float x = m[i], y = a[i];

		if (x > 0) {
			if (y > 0)
				a[i] = x - y;
			else
				a[i] = x, m[i] = x + y;
		} else if (y > 0)
			a[i] = x + y;
		else
			a[i] = x, m[i] = x - y;
	}
}

/* ---- A packet ---- */

int
vorbis_long(void *own, const uint8_t *data, size_t n, int *before)
{
	struct vorbis *v = own;
	struct low b = { .p = data, .n = n };
	int mode, size, was = *before;

	if (low_get(&b, 1) != 0)
		return 0;
	mode = (int)low_get(&b, ilog((uint32_t)v->nmodes - 1));
	if (b.over || mode >= v->nmodes)
		return 0;
	size = v->size[v->modes[mode].big];
	*before = size;
	return was == 0 ? 0 : was / 4 + size / 4;
}

int
vorbis_read(struct sound *s, const uint8_t *data, size_t n)
{
	struct vorbis *v = s->own;
	struct low b = { .p = data, .n = n };
	const struct mapping *m;
	int mode, size, half, i, k, c, len, from, y[SOUND_CHANNELS][256];
	float ways[SOUND_CHANNELS][256], amps[SOUND_CHANNELS], dB[256], *out;
	bool big, some[SOUND_CHANNELS], need[SOUND_CHANNELS];

	if (low_get(&b, 1) != 0)
		return -1;
	mode = (int)low_get(&b, ilog((uint32_t)v->nmodes - 1));
	if (mode >= v->nmodes)
		return -1;
	big = v->modes[mode].big;
	if (big) {
		/* What's next to it: that's known from there */
		low_get(&b, 2);
	}
	if (b.over)
		return -1;
	size = v->size[big];
	half = size / 2;
	m = &v->mappings[v->modes[mode].mapping];
	for (c = 0; c < v->channels; c++) {
		const struct floors *f = &v->floors[m->floor[m->mux[c]]];

		need[c] = some[c] = f->type == 1 ? floor1_get(v, &f->one, &b,
		    y[c]) : floor0_get(v, &f->zero, &b, ways[c], &amps[c]);
		memset(v->x[c], 0, sizeof(float) * (size_t)half);
	}
	for (i = 0; i < m->steps; i++)
		if (need[m->strong[i]] || need[m->angle[i]])
			need[m->strong[i]] = need[m->angle[i]] = true;
	for (i = 0; i < m->maps; i++) {
		const struct residue *r = &v->residues[m->residue[i]];
		float *x[SOUND_CHANNELS], *all;
		int many = 0, of[SOUND_CHANNELS];
		bool any = false;

		for (c = 0; c < v->channels; c++)
			if (m->mux[c] == i) {
				any |= need[c];
				of[many] = c;
				x[many++] = need[c] ? v->x[c] : NULL;
			}
		if (!any)
			continue;
		if (r->type != 2) {
			residue_get(v, r, &b, x, many, half, v->kinds);
			continue;
		}
		/* All of them in one, by turns */
		all = v->room;
		memset(all, 0, sizeof(float) * (size_t)(half * many));
		residue_get(v, r, &b, &all, 1, half * many, v->kinds);
		for (c = 0; c < many; c++)
			for (k = 0; k < half; k++)
				v->x[of[c]][k] = all[k * many + c];
	}
	for (i = m->steps - 1; i >= 0; i--)
		uncouple(v->x[m->strong[i]], v->x[m->angle[i]], half);

	len = v->before == 0 ? 0 : v->before / 4 + size / 4;
	from = v->before < size ? v->before : size;	/* where they overlap,
							 * twice that */
	out = sound_room(s, len);
	for (i = 0; i < 256; i++)
		dB[i] = by_dB(i);
	for (c = 0; c < v->channels; c++) {
		const struct floors *f = &v->floors[m->floor[m->mux[c]]];
		float *w = v->room, *was = v->was[c], *to = out +
		    sound_places[v->channels][c];
		const float *slope;
		int mine = size / 4, theirs = v->before / 4, both = from / 2;

		if (!some[c])
			memset(v->x[c], 0, sizeof(float) * (size_t)half);
		else if (f->type == 1)
			floor1_draw(&f->one, y[c], dB, v->x[c], half);
		else
			floor0_draw(&f->zero, ways[c], amps[c], v->x[c],
			    half);
		waves_do(v->waves[big], v->x[c], 1, w);
		/* The left half of what comes is w[half / 2 + i], and then the
		 * same backwards with the other sign. The right half is kept as
		 * w is: first -w[half / 2 - 1 - i] and then -w[i]. */
		if (v->before != 0) {
			slope = v->slope[from == v->size[1]];
			for (i = 0; i < len; i++) {
				/* From the middle of the last one, which is
				 * theirs before where they meet */
				int l = i - theirs + mine, z = i - theirs +
				    both / 2;
				float a = 0, now = 0;

				if (i < 2 * theirs)
					a = i < theirs ? -was[theirs - 1 - i] :
					    -was[i - theirs];
				if (l >= 0)
					now = l < mine ? w[mine + l] :
					    -w[3 * mine - 1 - l];
				if (z < 0)
					now = 0;
				else if (z >= both)
					a = 0;
				else {
					now *= slope[z];
					a *= slope[both - 1 - z];
				}
				to[i * v->channels] = a + now;
			}
		}
		memcpy(was, w, sizeof(float) * (size_t)half);
	}
	v->before = size;
	return len;
}
