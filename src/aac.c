/* SPDX-License-Identifier: 0BSD */
/* AAC, the usual kind (LC), in up to eight channels. Which numbers its codes
 * stand for and where its bands are was measured, see aactab.h. Of the kinds
 * that make up the high waves, or a second channel, from a few hints, it plays
 * what's really there: all but that. */
#include "sound.h"

#include <math.h>
#include <stdlib.h>

#include "aactab.h"

#define PI 3.14159265358979323846

enum { LONG = 1024, SHORT = 128 };
enum { ONLY_LONG, GETS_SHORT, ONLY_SHORT, GETS_LONG };
enum { NOTHING, QUADS = 4, SIGNED = 6, ESCAPES = 11, UNUSED, NOISE, TURNED,
    SAME };				/* ways to keep a band's numbers */
enum { ONE, TWO, COUPLED, DEEP, DATA, PLAN, FILL, END };
enum { NOISE_ORDER = 12 };

struct shape {				/* of a frame's windows */
	int seq, curve, bands, groups, windows;
	uint8_t many[8];		/* windows in each group */
	const uint16_t *longs;
	const uint8_t *shorts;
};

struct channel {
	struct shape shape;
	uint8_t way[8][52];
	int16_t loud[8][52];
	float x[LONG];
	float over[LONG];		/* goes on in the next frame */
	int last;			/* that one's curve */
	struct filter {
		int from, to, order;
		bool down;
		float a[NOISE_ORDER + 1];
	} filter[8][3];
	int filters[8];
};

struct aac {
	int16_t next[1400][2];
	int16_t quick[12][256];
	float pow[8192 + 64];
	float step[4];
	float rise[2][LONG], brief[2][SHORT];
	struct waves *waves[2];
	int rate;			/* which of the 13 */
	bool told;			/* which channels there are */
	int channels;			/* that it makes; or 0: not known */
	uint8_t places[SOUND_CHANNELS];
	uint32_t dice;
	struct channel c[SOUND_CHANNELS];
};

/* ---- Getting ready ---- */

static void
codes_make(struct aac *a)
{
	int t, i, k, n = 12, b;

	for (t = 0; t < 12; t++) {
		uint32_t code = 0;

		for (i = code_at[t]; i < code_at[t + 1]; i++) {
			int at = t, len = code_len[i];

			for (k = 0; k < len - 1; k++) {
				b = code >> (31 - k) & 1;
				if (a->next[at][b] == 0)
					a->next[at][b] = (int16_t)n++;
				at = a->next[at][b];
			}
			a->next[at][code >> (31 - k) & 1] = (int16_t)
			    ~code_what[i];
			code += 1u << (32 - len);
		}
		for (i = 0; i < 256; i++) {
			int at = t;

			for (k = 0; k < 8 && at >= 0; k++)
				at = a->next[at][i >> (7 - k) & 1];
			/* What it is and how long; or where to go on */
			a->quick[t][i] = (int16_t)(at >= 0 ? at : -(k << 10 |
			    ~at));
		}
	}
}

/* A curve whose square adds up to 1 with itself the other way around: the sum
 * of a Kaiser window */
static void
curve_make(float *out, int n, double alpha)
{
	double *v = xmalloc(sizeof(*v) * (size_t)(n + 1)), sum = 0;
	int i, k;

	for (i = 0; i <= n; i++) {
		double x = 2.0 * i / n - 1, y = PI * alpha * sqrt(1 - x * x) /
		    2, part = 1, all = 1;

		for (k = 1; k < 60; k++) {
			part *= y / k;
			all += part * part;
		}
		sum += all;
		v[i] = sum;
	}
	for (i = 0; i < n; i++)
		out[i] = (float)sqrt(v[i] / sum);
	free(v);
}

static int
rate_kind(int rate)
{
	static const int least[12] = { 92017, 75132, 55426, 46009, 37566,
	    27713, 23004, 18783, 13856, 11502, 9391, 0 };
	int i = 0;

	while (rate < least[i])
		i++;
	return i;
}

/* Which channel goes where, in the order they come: left, right, the middle,
 * the deep one, and then the others */
static int
plan_usual(struct aac *a, int plan)
{
	static const uint8_t all[13][1 + SOUND_CHANNELS] = { { 0 }, { 1, 0 },
	    { 2, 0, 1 }, { 3, 2, 0, 1 }, { 8, 2, 0, 1, 4 },
	    { 5, 2, 0, 1, 3, 4 }, { 6, 2, 0, 1, 4, 5, 3 },
	    { 8, 2, 0, 1, 6, 7, 4, 5, 3 }, { 0 }, { 0 }, { 0 },
	    { 7, 2, 0, 1, 5, 6, 4, 3 }, { 8, 2, 0, 1, 4, 5, 6, 7, 3 } };

	if (plan > 12 || all[plan][0] == 0)
		return 0;
	memcpy(a->places, all[plan] + 1, SOUND_CHANNELS);
	return all[plan][0];
}

/* A file can also say it itself. How many channels to make of it, or 0 */
static int
plan_read(struct bits *b, uint8_t places[SOUND_CHANNELS])
{
	int n[4], i, k, others, mixes, at = 0, alone = 0, pairs = 0, back = 4,
	    total = 0;
	bool pair[4][16] = { { false } };

	bits_get(b, 4 + 2 + 4);
	for (i = 0; i < 3; i++)
		n[i] = (int)bits_get(b, 4);	/* in front, aside, behind */
	n[3] = (int)bits_get(b, 2);
	others = (int)bits_get(b, 3);
	mixes = (int)bits_get(b, 4);
	for (i = 0; i < 2; i++)
		if (bits_get(b, 1))
			bits_get(b, 4);
	if (bits_get(b, 1))
		bits_get(b, 3);
	for (i = 0; i < 3; i++)
		for (k = 0; k < n[i]; k++) {
			pair[i][k] = bits_get(b, 1);
			bits_get(b, 4);
			total += 1 + pair[i][k];
		}
	bits_skip(b, (size_t)(4 * n[3] + 4 * others + 5 * mixes));
	total += n[3];
	if (b->over || total == 0 || total > SOUND_CHANNELS)
		return 0;
	for (i = 0; i < 4; i++)
		for (k = 0; k < n[i]; k++) {
			if (total <= 2) {
				places[at] = (uint8_t)at;
				at++;
				if (pair[i][k]) {
					places[at] = (uint8_t)at;
					at++;
				}
			} else if (i == 3)
				places[at++] = 3;
			else if (pair[i][k]) {
				int to = pairs++ == 0 ? 0 : back;

				back += to != 0 ? 2 : 0;
				places[at++] = (uint8_t)(to & 7);
				places[at++] = (uint8_t)((to + 1) & 7);
			} else if (alone++ == 0)
				places[at++] = 2;
			else
				places[at++] = (uint8_t)(back++ & 7);
		}
	return total <= 2 ? total : SOUND_CHANNELS;
}

void *
aac_new(struct sound *s, const uint8_t *head, size_t n)
{
	static const int rates[13] = { 96000, 88200, 64000, 48000, 44100,
	    32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350 };
	struct bits b = bits_new(head, n);
	struct aac *a;
	int kind, rate, plan, i, k;

	kind = (int)bits_get(&b, 5);
	i = (int)bits_get(&b, 4);
	rate = i == 15 ? (int)bits_get(&b, 24) : i < 13 ? rates[i] : 0;
	plan = (int)bits_get(&b, 4);
	if (kind == 5 || kind == 29) {
		/* With hints for more: that rate is for what they'd make. */
		if (bits_get(&b, 4) == 15)
			bits_get(&b, 24);
		kind = (int)bits_get(&b, 5);
	}
	/* Frames can also be a bit shorter, but that's for the radio. */
	if (kind != 2 || rate < 2000 || rate > 192000 || bits_get(&b, 1) != 0)
		return NULL;
	if (bits_get(&b, 1))
		bits_get(&b, 14);
	bits_get(&b, 1);
	if (b.over)
		return NULL;
	a = xcalloc(1, sizeof(*a));
	a->rate = rate_kind(rate);
	/* Without a plan, one comes later. */
	a->told = plan != 0 || n * 8 - b.at >= 32;
	if (a->told) {
		a->channels = plan != 0 ? plan_usual(a, plan) : plan_read(&b,
		    a->places);
		if (a->channels == 0) {
			free(a);
			return NULL;
		}
	}
	s->channels = a->told ? a->channels : 2;
	s->rate = rate;
	a->dice = 1;
	codes_make(a);
	for (i = 0; i < COUNT(a->pow); i++)
		a->pow[i] = (float)pow(i, 4.0 / 3);
	for (i = 0; i < 4; i++)
		a->step[i] = (float)pow(2, i / 4.0);
	for (i = 0; i < LONG; i++)
		a->rise[0][i] = (float)sin(PI / (4 * LONG) * (2 * i + 1));
	for (i = 0; i < SHORT; i++)
		a->brief[0][i] = (float)sin(PI / (4 * SHORT) * (2 * i + 1));
	curve_make(a->rise[1], LONG, 4);
	curve_make(a->brief[1], SHORT, 6);
	for (k = 0; k < 2; k++)
		a->waves[k] = waves_new(k == 0 ? LONG : SHORT);
	return a;
}

void
aac_free(void *own)
{
	struct aac *a = own;

	waves_free(a->waves[0]);
	waves_free(a->waves[1]);
	free(a);
}

void
aac_reset(void *own)
{
	struct aac *a = own;
	int i;

	for (i = 0; i < SOUND_CHANNELS; i++) {
		memset(a->c[i].over, 0, sizeof(a->c[i].over));
		a->c[i].last = 0;
	}
}

/* ---- Reading ---- */

static inline int
code_read(const struct aac *a, struct bits *b, int t)
{
	uint32_t v = bits_see(b);
	int at = a->quick[t][v >> 24], k;

	if (at < 0) {
		bits_skip(b, (size_t)(-at >> 10));
		return -at & 1023;
	}
	for (k = 8; at >= 0; k++)
		at = a->next[at][v >> (31 - k) & 1];
	bits_skip(b, (size_t)k);
	return ~at;
}

static bool
shape_read(const struct aac *a, struct bits *b, struct shape *s)
{
	const uint8_t *r = rate_bands[a->rate];
	int i, same;

	memset(s, 0, sizeof(*s));
	s->longs = long_bands[r[0]];
	s->shorts = short_bands[r[1]];
	bits_get(b, 1);
	s->seq = (int)bits_get(b, 2);
	s->curve = (int)bits_get(b, 1);
	s->groups = s->windows = 1;
	s->many[0] = 1;
	if (s->seq == ONLY_SHORT) {
		s->bands = (int)bits_get(b, 4);
		same = (int)bits_get(b, 7);
		s->windows = 8;
		for (i = 6; i >= 0; i--)
			if (same >> i & 1)
				s->many[s->groups - 1]++;
			else
				s->many[s->groups++] = 1;
		return s->bands <= r[3];
	}
	s->bands = (int)bits_get(b, 6);
	/* Guessing from what was before isn't for this kind. */
	return bits_get(b, 1) == 0 && s->bands <= r[2];
}

static int
edge(const struct shape *s, int band)
{
	return s->seq == ONLY_SHORT ? s->shorts[band] : s->longs[band];
}

static bool
filters_read(const struct aac *a, struct bits *b, struct channel *c)
{
	const struct shape *s = &c->shape;
	bool brief = s->seq == ONLY_SHORT;
	int w, i, k, j, fine, top, most = brief ? a->rate < 2 ? 9 : a->rate ==
	    2 ? 10 : 14 : rate_bands[a->rate][4];

	most = most < s->bands ? most : s->bands;
	for (w = 0; w < s->windows; w++) {
		c->filters[w] = (int)bits_get(b, brief ? 1 : 2);
		fine = c->filters[w] > 0 ? (int)bits_get(b, 1) : 0;
		top = rate_bands[a->rate][brief ? 3 : 2];
		for (i = 0; i < c->filters[w]; i++) {
			struct filter *f = &c->filter[w][i];
			int low = top - (int)bits_get(b, brief ? 4 : 6), size;
			double v[NOISE_ORDER + 1] = { 1 }, was[NOISE_ORDER + 1];

			low = low < 0 ? 0 : low;
			f->order = (int)bits_get(b, brief ? 3 : 5);
			f->from = edge(s, low < most ? low : most);
			f->to = edge(s, top < most ? top : most);
			top = low;
			if (f->order > NOISE_ORDER)
				return false;
			if (f->order == 0)
				continue;
			f->down = bits_get(b, 1);
			size = 3 + fine - (int)bits_get(b, 1);
			for (k = 1; k <= f->order; k++) {
				int q = bits_signed(b, size);
				double to = sin(q * PI / ((8 << fine) + (q < 0 ?
				    1 : -1)));

				memcpy(was, v, sizeof(v));
				for (j = 1; j < k; j++)
					v[j] += to * was[k - j];
				v[k] = to;
			}
			for (k = 0; k <= f->order; k++)
				f->a[k] = (float)v[k];
		}
	}
	return true;
}

/* Which way each band is kept, and how loud it is */
static bool
bands_read(const struct aac *a, struct bits *b, struct channel *c, int loud)
{
	const struct shape *s = &c->shape;
	int size = s->seq == ONLY_SHORT ? 3 : 5, g, i, n, way, by;
	int noise = loud - 90, turn = 0;
	bool first = true;

	for (g = 0; g < s->groups; g++)
		for (i = 0; i < s->bands; ) {
			way = (int)bits_get(b, 4);
			n = 0;
			do {
				by = (int)bits_get(b, size);
				n += by;
			} while (by == (1 << size) - 1 && !b->over);
			if (way == UNUSED || n > s->bands - i || b->over)
				return false;
			while (n-- > 0)
				c->way[g][i++] = (uint8_t)way;
		}
	for (g = 0; g < s->groups; g++)
		for (i = 0; i < s->bands; i++) {
			way = c->way[g][i];
			if (way == NOTHING) {
				c->loud[g][i] = 0;
				continue;
			}
			if (way == NOISE && first) {
				by = (int)bits_get(b, 9) - 256;
				first = false;
			} else
				by = code_read(a, b, 0) - 60;
			if (way == NOISE)
				c->loud[g][i] = (int16_t)(noise += by);
			else if (way >= TURNED)
				c->loud[g][i] = (int16_t)(turn += by);
			else {
				loud += by;
				if (loud < 0 || loud > 255)
					return false;
				c->loud[g][i] = (int16_t)loud;
			}
		}
	return !b->over;
}

/* 2 to the power of v / 4 */
static inline float
louder(const struct aac *a, int v)
{
	v = v < -240 ? -240 : v > 240 ? 240 : v;
	return ldexpf(a->step[v & 3], v >> 2);
}

/* The numbers of a band in one window */
static bool
numbers_read(const struct aac *a, struct bits *b, int way, int n, int *q)
{
	int i, k, v, x;

	if (way <= QUADS) {
		for (i = 0; i < n; i += 4) {
			v = code_read(a, b, way);
			for (k = 0; k < 4; k++) {
				x = v >> (6 - 2 * k) & 3;
				if (way < 3)
					x--;
				else if (x > 0 && bits_get(b, 1))
					x = -x;
				q[i + k] = x;
			}
		}
		return true;
	}
	for (i = 0; i < n; i += 2) {
		v = code_read(a, b, way);
		q[i] = v >> 5;
		q[i + 1] = v & 31;
		if (way <= SIGNED) {
			q[i] -= 4;
			q[i + 1] -= 4;
			continue;
		}
		x = q[i] > 0 ? (int)bits_get(b, 1) : 0;
		if (q[i + 1] > 0 && bits_get(b, 1))
			x |= 2;
		for (k = 0; k < 2; k++) {
			if (q[i + k] == 16) {
				for (v = 4; bits_get(b, 1); v++)
					if (v == 12)
						return false;
				q[i + k] = (1 << v) + (int)bits_get(b, v);
			}
			if (x >> k & 1)
				q[i + k] = -q[i + k];
		}
	}
	return true;
}

static uint32_t
roll(struct aac *a)
{
	return a->dice = a->dice * 1664525 + 1013904223;
}

static bool
channel_read(struct aac *a, struct bits *b, struct channel *c, bool shaped)
{
	struct shape *s = &c->shape;
	int q[96], g, i, k, w, at, n, loud = (int)bits_get(b, 8);
	int tips = 0, tip[4], tip_by[4];

	memset(c->x, 0, sizeof(c->x));
	memset(c->filters, 0, sizeof(c->filters));
	if (!shaped && !shape_read(a, b, s))
		return false;
	if (!bands_read(a, b, c, loud))
		return false;
	if (bits_get(b, 1)) {		/* A few numbers are larger. */
		tips = (int)bits_get(b, 2) + 1;
		i = (int)bits_get(b, 6);
		if (s->seq == ONLY_SHORT || i >= rate_bands[a->rate][2])
			return false;
		at = s->longs[i];
		for (i = 0; i < tips; i++) {
			tip[i] = at += (int)bits_get(b, 5);
			tip_by[i] = (int)bits_get(b, 4);
			if (at >= LONG)
				return false;
		}
	}
	if (bits_get(b, 1) && !filters_read(a, b, c))
		return false;
	if (bits_get(b, 1))		/* only in another kind */
		return false;
	for (g = at = 0; g < s->groups; at += s->many[g++])
		for (i = 0; i < s->bands; i++) {
			int way = c->way[g][i], from = edge(s, i);

			n = edge(s, i + 1) - from;
			if (way == NOTHING || way >= TURNED)
				continue;
			for (w = at; w < at + s->many[g]; w++) {
				float *x = c->x + w * SHORT + from, by, sum =
				    0;

				if (way == NOISE) {
					for (k = 0; k < n; k++) {
						x[k] = (float)(int32_t)roll(a)
						    / 2147483648.0f;
						sum += x[k] * x[k];
					}
					by = louder(a, c->loud[g][i]) / sqrtf(
					    sum + 1e-9f);
					for (k = 0; k < n; k++)
						x[k] *= by;
					continue;
				}
				if (!numbers_read(a, b, way, n, q))
					return false;
				by = louder(a, c->loud[g][i] - 100);
				for (k = 0; k < tips; k++) {
					int t = tip[k] - from;

					if (t >= 0 && t < n)
						q[t] += q[t] > 0 ? tip_by[k] :
						    -tip_by[k];
				}
				for (k = 0; k < n; k++)
					x[k] = (q[k] < 0 ? -a->pow[-q[k]] :
					    a->pow[q[k]]) * by;
			}
		}
	return !b->over;
}

/* Two channels can be kept as what's the same and what's different; or as one
 * and how loud it is in the other. */
static void
pair_undo(const struct aac *a, struct channel *l, struct channel *r, int how,
    uint8_t mixed[8][52])
{
	const struct shape *s = &r->shape;
	int g, i, k, w, at;

	for (g = at = 0; g < s->groups; at += s->many[g++])
		for (i = 0; i < s->bands; i++) {
			int way = r->way[g][i], from = edge(s, i), n = edge(s,
			    i + 1) - from;
			bool mix = how == 2 || (how == 1 && mixed[g][i]);
			float by = 0;

			if (way >= TURNED) {
				by = louder(a, -r->loud[g][i]);
				if ((way == TURNED) != mix)
					by = -by;
			} else if (!mix)
				continue;
			else if (way == NOISE || l->way[g][i] == NOISE) {
				/* The same noise in both */
				if (way != NOISE || l->way[g][i] != NOISE)
					continue;
				by = louder(a, r->loud[g][i] - l->loud[g][i]);
			}
			for (w = at; w < at + s->many[g]; w++) {
				float *x = l->x + w * SHORT + from, *y = r->x +
				    w * SHORT + from;

				for (k = 0; k < n; k++)
					if (by != 0)
						y[k] = x[k] * by;
					else {
						float one = x[k], two = y[k];

						x[k] = one + two;
						y[k] = one - two;
					}
			}
		}
}

/* ---- Making sound of it ---- */

static void
filters_do(struct channel *c)
{
	int w, i, k, j;

	for (w = 0; w < c->shape.windows; w++)
		for (i = 0; i < c->filters[w]; i++) {
			const struct filter *f = &c->filter[w][i];
			float *x = c->x + w * SHORT;
			int n = f->to - f->from, step = f->down ? -1 : 1;

			x += f->down ? f->to - 1 : f->from;
			for (k = 0; k < n; k++, x += step)
				for (j = 1; j <= f->order && j <= k; j++)
					*x -= f->a[j] * x[-j * step];
		}
}

/* The waves make twice as many samples: what's in u, turned around in the
 * middle of each half. Those of the first half fade in, and it's added. */
static void
half_add(const float *u, int n, const float *rise, float *out)
{
	int i, h = n / 2;

	for (i = 0; i < h; i++) {
		out[i] += u[h + i] * rise[i];
		out[h + i] -= u[n - 1 - i] * rise[h + i];
	}
}

static void
half_rest(const float *u, int n, const float *rise, float *out)
{
	int i, h = n / 2;

	for (i = 0; i < h; i++) {
		out[i] -= u[h - 1 - i] * rise[n - 1 - i];
		out[h + i] -= u[i] * rise[h - 1 - i];
	}
}

static void
channel_play(const struct aac *a, struct channel *c, float *out, int step)
{
	int seq = c->shape.seq, i, w, flat = (LONG - SHORT) / 2;
	const float *was = a->brief[c->last], *is = a->brief[c->shape.curve];
	float u[LONG], all[2 * LONG], curve[LONG];

	filters_do(c);
	memcpy(all, c->over, sizeof(c->over));
	memset(all + LONG, 0, sizeof(c->over));
	if (seq == ONLY_SHORT)
		for (w = 0; w < 8; w++) {
			float *to = all + flat + w * SHORT;

			waves_do(a->waves[1], c->x + w * SHORT, 1, u);
			for (i = 0; i < SHORT; i++)
				u[i] *= 8;
			half_add(u, SHORT, w == 0 ? was : is, to);
			half_rest(u, SHORT, is, to + SHORT);
		}
	else {
		waves_do(a->waves[0], c->x, 1, u);
		for (i = 0; i < LONG; i++)
			curve[i] = i < flat ? 0 : i < flat + SHORT ? was[i -
			    flat] : 1;
		half_add(u, LONG, seq == GETS_LONG ? curve : a->rise[c->last],
		    all);
		for (i = 0; i < SHORT; i++)
			curve[flat + i] = is[i];
		half_rest(u, LONG, seq == GETS_SHORT ? curve :
		    a->rise[c->shape.curve], all + LONG);
	}
	for (i = 0; i < LONG; i++)
		out[i * step] += all[i] * (1.0f / 32768 / LONG);
	memcpy(c->over, all + LONG, sizeof(c->over));
	c->last = c->shape.curve;
}

/* ---- A frame ---- */

int
aac_read(struct sound *s, const uint8_t *data, size_t n)
{
	struct aac *a = s->own;
	struct bits b = bits_new(data, n);
	uint8_t mixed[8][52], places[SOUND_CHANNELS];
	int had = 0, what, i, k, g, how;
	float *out;
	struct channel *c;

	while (!b.over && (what = (int)bits_get(&b, 3)) != END) {
		k = what == FILL ? 0 : (int)bits_get(&b, 4);
		c = &a->c[had];
		switch (what) {
		case ONE:
		case DEEP:
			if (had >= SOUND_CHANNELS || !channel_read(a, &b, c,
			    false))
				return -1;
			had++;
			break;
		case TWO:
			if (had + 2 > SOUND_CHANNELS)
				return -1;
			how = 0;
			k = (int)bits_get(&b, 1);
			if (k) {
				if (!shape_read(a, &b, &c->shape))
					return -1;
				c[1].shape = c->shape;
				how = (int)bits_get(&b, 2);
				if (how == 3)
					return -1;
				for (g = 0; how == 1 && g < c->shape.groups;
				    g++)
					for (i = 0; i < c->shape.bands; i++)
						mixed[g][i] = (uint8_t)
						    bits_get(&b, 1);
			}
			if (!channel_read(a, &b, c, k) || !channel_read(a, &b,
			    c + 1, k))
				return -1;
			if (k)
				pair_undo(a, c, c + 1, how, mixed);
			had += 2;
			break;
		case DATA:
			g = (int)bits_get(&b, 1);
			k = (int)bits_get(&b, 8);
			if (k == 255)
				k += (int)bits_get(&b, 8);
			if (g)
				bits_skip(&b, -b.at & 7);
			bits_skip(&b, (size_t)k * 8);
			break;
		case PLAN:
			b.at -= 4;	/* It's read there. */
			k = plan_read(&b, places);
			if (k == 0)
				return -1;
			/* It only counts if nothing else was said. */
			if (!a->told) {
				memcpy(a->places, places, sizeof(places));
				a->channels = k;
			}
			bits_skip(&b, -b.at & 7);
			bits_skip(&b, bits_get(&b, 8) * 8);
			break;
		case FILL:
			k = (int)bits_get(&b, 4);
			if (k == 15)
				k += (int)bits_get(&b, 8) - 1;
			bits_skip(&b, (size_t)k * 8);
			break;
		default:
			return -1;
		}
	}
	if (had == 0)
		return -1;
	s->channels = a->channels > 1 ? a->channels : had > 1 ? 2 : 1;
	out = sound_room(s, LONG);
	memset(out, 0, sizeof(*out) * LONG * (size_t)s->channels);
	for (i = 0; i < had; i++) {
		k = s->channels <= 2 ? i : a->places[i];
		if (k < s->channels)
			channel_play(a, &a->c[i], out + k, s->channels);
	}
	/* Said to be two, but it's one */
	if (had == 1 && s->channels == 2)
		for (i = 0; i < LONG; i++)
			out[2 * i + 1] = out[2 * i];
	return LONG;
}

/* ---- Files with nothing else in them: each frame has a head. ---- */

/* How long the frame is that begins here, or 0. How long its head is, and what
 * an MP4 file would say of it */
int
aac_head(const uint8_t *p, size_t n, int *head, uint8_t about[2])
{
	int size, rate, plan;

	if (n < 7 || p[0] != 0xff || (p[1] & 0xf6) != 0xf0)
		return 0;
	rate = p[2] >> 2 & 15;
	plan = (p[2] & 1) << 2 | p[3] >> 6;
	size = (p[3] & 3) << 11 | p[4] << 3 | p[5] >> 5;
	*head = p[1] & 1 ? 7 : 9;
	/* Only the usual kind, and only one in each frame */
	if (rate > 12 || p[2] >> 6 != 1 || size <= *head || (p[6] & 3) != 0)
		return 0;
	about[0] = (uint8_t)(2 << 3 | rate >> 1);
	about[1] = (uint8_t)((rate & 1) << 7 | plan << 3);
	return size;
}
