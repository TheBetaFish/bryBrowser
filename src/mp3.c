/* SPDX-License-Identifier: 0BSD */
/* MP3: MPEG audio, layer III, with its halved and quartered rates. Which
 * numbers its codes and its filter have was measured, see mp3tab.h. */
#include "sound.h"

#include <math.h>
#include <stdlib.h>

#include "mp3tab.h"

#define PI 3.14159265358979323846
#define KEPT 2048		/* bytes of earlier frames; 511 are needed */

struct mp3 {
	/* The codes: where to go on for each bit, or ~what it is. 8 bits are
	 * looked up at once. */
	int16_t next[1400][2];
	int16_t quick[16][256];
	float pow[8207];		/* n to the power of 4/3 */
	float turn[2][8];		/* against what leaks into neighbours */
	float long_wave[4][36], short_wave[12];
	float circle[144];
	float turn_in[64][32];
	float sieve[512];
	/* What stays from one frame to the next */
	uint8_t old[KEPT + 2048];
	size_t nold;
	float over[2][576];
	float v[2][1024];
	int vat;
	uint8_t scale[2][39];
};

struct part {			/* one channel of half a frame */
	int bits, big, gain, squeeze, type;
	bool special, mixed, lift, coarse, ones;
	int table[3], quiet[3], edge[2];
};

/* ---- The head ---- */

struct top {
	int rate, channels, version;	/* 0: 1, 1: 2, 2: 2.5 */
	int size, way, more;
	bool sum;
};

static bool
top_read(const uint8_t *p, size_t n, struct top *t)
{
	static const uint16_t speeds[2][15] = { { 0, 32, 40, 48, 56, 64, 80,
	    96, 112, 128, 160, 192, 224, 256, 320 }, { 0, 8, 16, 24, 32, 40,
	    48, 56, 64, 80, 96, 112, 128, 144, 160 } };
	static const uint16_t rates[3] = { 44100, 48000, 32000 };
	int v, speed, rate;

	if (n < 4 || p[0] != 0xff || (p[1] & 0xe6) != 0xe2)
		return false;
	v = p[1] >> 3 & 3;
	speed = p[2] >> 4;
	rate = p[2] >> 2 & 3;
	if (v == 1 || speed == 0 || speed == 15 || rate == 3 || (p[3] & 3) ==
	    2)
		return false;
	t->version = v == 3 ? 0 : v == 2 ? 1 : 2;
	t->rate = rates[rate] >> t->version;
	t->channels = p[3] >> 6 == 3 ? 1 : 2;
	t->way = p[3] >> 6 == 1 ? p[3] >> 4 & 3 : 0;
	t->sum = !(p[1] & 1);
	t->size = (t->version == 0 ? 144000 : 72000) * speeds[t->version !=
	    0][speed] / t->rate + (p[2] >> 1 & 1);
	return true;
}

int
mp3_head(const uint8_t *p, size_t n, int *rate, int *channels, int *len)
{
	struct top t;

	if (!top_read(p, n, &t))
		return 0;
	*rate = t.rate;
	*channels = t.channels;
	*len = t.version == 0 ? 1152 : 576;
	return t.size;
}

/* ---- Getting ready ---- */

static void
codes_make(struct mp3 *m)
{
	int t, i, k, n = 16, b;

	for (t = 0; t < 16; t++) {
		uint32_t code = 0;

		m->next[t][0] = m->next[t][1] = 0;
		for (i = code_at[t]; i < code_at[t + 1]; i++) {
			int at = t, len = code_len[i];

			for (k = 0; k < len - 1; k++) {
				b = code >> (31 - k) & 1;
				if (m->next[at][b] == 0) {
					m->next[n][0] = m->next[n][1] = 0;
					m->next[at][b] = (int16_t)n++;
				}
				at = m->next[at][b];
			}
			m->next[at][code >> (31 - k) & 1] = (int16_t)
			    ~code_what[i];
			code += 1u << (32 - len);
		}
		for (i = 0; i < 256; i++) {
			int at = t;

			for (k = 0; k < 8 && at >= 0; k++)
				at = m->next[at][i >> (7 - k) & 1];
			/* What it is and how long; or where to go on */
			m->quick[t][i] = (int16_t)(at >= 0 ? at : -(k << 8 |
			    ~at));
		}
	}
}

void *
mp3_new(void)
{
	static const double leak[8] = { -0.6, -0.535, -0.33, -0.185, -0.095,
	    -0.041, -0.0142, -0.0037 };
	struct mp3 *m = xcalloc(1, sizeof(*m));
	int i, k;

	codes_make(m);
	for (i = 0; i < 144; i++)
		m->circle[i] = (float)cos(PI / 72 * i);
	for (i = 0; i < 8207; i++)
		m->pow[i] = (float)pow(i, 4.0 / 3);
	for (i = 0; i < 8; i++) {
		m->turn[0][i] = (float)(1 / sqrt(1 + leak[i] * leak[i]));
		m->turn[1][i] = (float)leak[i] * m->turn[0][i];
	}
	for (i = 0; i < 36; i++)
		m->long_wave[0][i] = (float)sin(PI / 36 * (i + 0.5));
	for (i = 0; i < 12; i++)
		m->short_wave[i] = (float)sin(PI / 12 * (i + 0.5));
	for (i = 0; i < 18; i++) {
		m->long_wave[1][i] = m->long_wave[0][i];
		m->long_wave[1][18 + i] = i < 6 ? 1 : i < 12 ?
		    m->short_wave[i] : 0;
	}
	for (i = 0; i < 36; i++)
		m->long_wave[3][i] = m->long_wave[1][35 - i];
	for (i = 0; i < 64; i++)
		for (k = 0; k < 32; k++)
			m->turn_in[i][k] = (float)cos((16 + i) * (2 * k + 1) *
			    PI / 64);
	for (i = 0; i < 512; i++)
		m->sieve[i] = (float)(i <= 256 ? sieve[i] : i % 64 == 0 ?
		    sieve[512 - i] : -sieve[512 - i]) / 65536;
	return m;
}

void
mp3_reset(void *own)
{
	struct mp3 *m = own;

	m->nold = 0;
	memset(m->over, 0, sizeof(m->over));
	memset(m->v, 0, sizeof(m->v));
}

/* ---- Bands ---- */

static const uint16_t long_bands[][23] = {
	{ 0, 4, 8, 12, 16, 20, 24, 30, 36, 44, 52, 62, 74, 90, 110, 134, 162,
	    196, 238, 288, 342, 418, 576 },
	{ 0, 4, 8, 12, 16, 20, 24, 30, 36, 42, 50, 60, 72, 88, 106, 128, 156,
	    190, 230, 276, 330, 384, 576 },
	{ 0, 4, 8, 12, 16, 20, 24, 30, 36, 44, 54, 66, 82, 102, 126, 156, 194,
	    240, 296, 364, 448, 550, 576 },
	{ 0, 6, 12, 18, 24, 30, 36, 44, 54, 66, 80, 96, 116, 140, 168, 200,
	    238, 284, 336, 396, 464, 522, 576 },
	{ 0, 6, 12, 18, 24, 30, 36, 44, 54, 66, 80, 96, 114, 136, 162, 194,
	    232, 278, 332, 394, 464, 540, 576 },
	{ 0, 12, 24, 36, 48, 60, 72, 88, 108, 132, 160, 192, 232, 280, 336,
	    400, 476, 566, 568, 570, 572, 574, 576 },
};
static const uint8_t short_bands[][14] = {
	{ 0, 4, 8, 12, 16, 22, 30, 40, 52, 66, 84, 106, 136, 192 },
	{ 0, 4, 8, 12, 16, 22, 28, 38, 50, 64, 80, 100, 126, 192 },
	{ 0, 4, 8, 12, 16, 22, 30, 42, 58, 78, 104, 138, 180, 192 },
	{ 0, 4, 8, 12, 18, 24, 32, 42, 56, 74, 100, 132, 174, 192 },
	{ 0, 4, 8, 12, 18, 26, 36, 48, 62, 80, 104, 136, 180, 192 },
	{ 0, 4, 8, 12, 18, 26, 36, 48, 62, 80, 104, 134, 174, 192 },
	{ 0, 8, 16, 24, 36, 52, 72, 96, 124, 160, 162, 164, 166, 192 },
};

static const uint16_t *
bands_long(int rate)
{
	return long_bands[rate == 44100 ? 0 : rate == 48000 ? 1 : rate ==
	    32000 ? 2 : rate == 24000 ? 4 : rate == 8000 ? 5 : 3];
}

static const uint8_t *
bands_short(int rate)
{
	return short_bands[rate == 44100 ? 0 : rate == 48000 ? 1 : rate ==
	    32000 ? 2 : rate == 22050 ? 3 : rate == 24000 ? 4 : rate == 8000 ?
	    6 : 5];
}

/* ---- How loud each band is ---- */

/* scale: up to 22 for long ones, or in threes for short ones, after 8 long ones
 * if it's mixed. most: which value means that there's no direction. */
static void
scale_read(struct bits *b, const struct part *g, int version, bool aside,
    int keep, uint8_t *scale, uint8_t *most, bool *lift)
{
	static const uint8_t lens[2][16] = { { 0, 0, 0, 0, 3, 1, 1, 1, 2, 2, 2,
	    3, 3, 3, 4, 4 }, { 0, 1, 2, 3, 0, 1, 2, 3, 1, 2, 3, 1, 2, 3, 2,
	    3 } };
	static const uint8_t many[6][3][4] = {
		{ { 6, 5, 5, 5 }, { 9, 9, 9, 9 }, { 6, 9, 9, 9 } },
		{ { 6, 5, 7, 3 }, { 9, 9, 12, 6 }, { 6, 9, 12, 6 } },
		{ { 11, 10, 0, 0 }, { 18, 18, 0, 0 }, { 15, 18, 0, 0 } },
		{ { 7, 7, 7, 0 }, { 12, 12, 12, 0 }, { 6, 15, 12, 0 } },
		{ { 6, 6, 6, 3 }, { 12, 9, 9, 6 }, { 6, 12, 9, 6 } },
		{ { 8, 8, 5, 0 }, { 15, 12, 9, 0 }, { 6, 18, 9, 0 } },
	};
	bool brief = g->special && g->type == 2;
	int c = g->squeeze, len[4], k, i, n = 0, which;
	const uint8_t *count;

	memset(most, 7, 39);
	if (version == 0) {
		int a = lens[0][c], z = lens[1][c], first = !brief ? 11 :
		    g->mixed ? 17 : 18, all = !brief ? 21 : g->mixed ? 35 : 36;

		for (i = 0; i < all; i++) {
			int group = i < 6 ? 8 : i < 11 ? 4 : i < 16 ? 2 : 1;

			if (keep & group)
				continue;	/* as in the first half */
			scale[i] = (uint8_t)bits_get(b, i < first ? a : z);
		}
		for (; i < 39; i++)
			scale[i] = 0;
		return;
	}
	if (aside) {
		c >>= 1;
		if (c < 180)
			which = 3, len[0] = c / 36, len[1] = c % 36 / 6,
			    len[2] = c % 6, len[3] = 0;
		else if (c < 244)
			which = 4, c -= 180, len[0] = c >> 4, len[1] = c >> 2 &
			    3, len[2] = c & 3, len[3] = 0;
		else
			which = 5, c -= 244, len[0] = c / 3, len[1] = c % 3,
			    len[2] = len[3] = 0;
	} else if (c < 400)
		which = 0, len[0] = (c >> 4) / 5, len[1] = (c >> 4) % 5,
		    len[2] = c >> 2 & 3, len[3] = c & 3;
	else if (c < 500)
		which = 1, c -= 400, len[0] = (c >> 2) / 5, len[1] = (c >> 2) %
		    5, len[2] = c & 3, len[3] = 0;
	else {
		which = 2, c -= 500, len[0] = c / 3, len[1] = c % 3, len[2] =
		    len[3] = 0;
		*lift = true;
	}
	count = many[which][!brief ? 0 : g->mixed ? 2 : 1];
	for (k = 0; k < 4; k++)
		for (i = 0; i < count[k] && n < 39; i++, n++) {
			scale[n] = (uint8_t)bits_get(b, len[k]);
			most[n] = (uint8_t)((1 << len[k]) - 1);
		}
	for (; n < 39; n++)
		scale[n] = 0;
}

/* ---- The numbers ---- */

static inline int
code_get(const struct mp3 *m, struct bits *b, int t)
{
	uint32_t v = bits_see(b);
	int at = m->quick[t][v >> 24], n = 8;

	if (at < 0) {
		bits_skip(b, (size_t)(-at >> 8));
		return -at & 255;
	}
	do
		at = m->next[at][v >> (31 - n++) & 1];
	while (at >= 0);
	bits_skip(b, (size_t)n);
	return ~at;
}

/* Returns how many there are, with zeros after them. */
static int
numbers_read(const struct mp3 *m, struct bits *b, const struct part *g,
    size_t end, const int edge[2], float *x)
{
	static const int8_t which[32] = { -1, 0, 1, 2, -1, 3, 4, 5, 6, 7, 8, 9,
	    10, 11, -1, 12, 13, 13, 13, 13, 13, 13, 13, 13, 14, 14, 14, 14, 14,
	    14, 14, 14 };
	static const uint8_t extra[16] = { 1, 2, 3, 4, 6, 8, 10, 13, 4, 5, 6,
	    7, 8, 9, 11, 13 };
	int i = 0, k, r, most = g->big * 2 > 576 ? 576 : g->big * 2, last = 0;

	memset(x, 0, 576 * sizeof(*x));
	for (r = 0; r < 3; r++) {
		int stop = r == 2 || edge[r] > most ? most : edge[r], t =
		    g->table[r], more = t < 16 ? 0 : extra[t - 16], c =
		    which[t];

		if (c < 0) {
			if (i < stop)
				i = stop;
			continue;
		}
		while (i < stop && b->at < end) {
			int v = code_get(m, b, c), two[2] = { v >> 4, v & 15 };

			for (k = 0; k < 2; k++, i++) {
				if (two[k] == 0)
					continue;
				if (two[k] == 15 && more > 0)
					two[k] += (int)bits_get(b, more);
				x[i] = bits_get(b, 1) ? -m->pow[two[k]] :
				    m->pow[two[k]];
				last = i + 1;
			}
		}
	}
	/* Then only -1, 0 and 1, four at a time */
	while (i + 4 <= 576 && b->at < end) {
		int v = g->ones ? 15 ^ (int)bits_get(b, 4) : code_get(m, b,
		    15);
		int from = i;

		for (k = 0; k < 4; k++, i++)
			if (v & 8 >> k) {
				x[i] = bits_get(b, 1) ? -1 : 1;
				last = i + 1;
			}
		if (b->at > end) {		/* that was no four */
			memset(x + from, 0, 4 * sizeof(*x));
			break;
		}
	}
	return last;
}

/* ---- Making it loud again ---- */

/* Where each band is, for long, short and mixed ones. Short ones are three
 * after another. */
static int
bands_make(const struct part *g, int rate, int version, uint16_t *at)
{
	const uint16_t *l = bands_long(rate);
	const uint8_t *s = bands_short(rate);
	int n = 0, i, k, from = 0;

	if (!g->special || g->type != 2) {
		memcpy(at, l, 23 * sizeof(*at));
		return 22;
	}
	if (g->mixed) {
		for (; n < (version == 0 ? 8 : 6); n++)
			at[n] = l[n];
		from = 3;
	}
	for (i = from; i < 13; i++)
		for (k = 0; k < 3; k++)
			at[n++] = (uint16_t)(s[i] * 3 + k * (s[i + 1] - s[i]));
	at[n] = 576;
	return n;
}

static void
loud(const struct part *g, const uint8_t *scale, bool lift,
    const uint16_t *at, int n, int longs, float *x, int last)
{
	static const uint8_t lifts[22] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1,
	    1, 1, 1, 2, 2, 3, 3, 3, 2, 0 };
	int k, i;

	for (k = 0; k < n && at[k] < last; k++) {
		int s = scale[k] + (lift && k < longs ? lifts[k] : 0), e =
		    g->gain - 210 - (g->coarse ? 4 : 2) * s;
		float by;

		if (k >= longs)
			e -= 8 * g->quiet[(k - longs) % 3];
		by = powf(2, (float)e / 4);
		for (i = at[k]; i < at[k + 1]; i++)
			x[i] *= by;
	}
}

/* ---- Two channels in one ---- */

static void
together(const struct top *t, float *l, float *r, const uint8_t *scale,
    const uint8_t *most, const uint16_t *at, int n, int longs, bool soft)
{
	int i, k, last[3] = { -1, -1, -1 };
	const float half = 0.70710678118654752f;

	/* Bands where the right one has nothing can say where the sound comes
	 * from instead. Short ones do that for each of the three. */
	if (t->way & 1)
		for (k = 0; k < n; k++)
			for (i = at[k]; i < at[k + 1]; i++)
				if (r[i] != 0) {
					if (k < longs)
						last[0] = last[1] = last[2] =
						    k;
					else
						last[(k - longs) % 3] = k;
					break;
				}
	for (k = 0; k < n; k++) {
		int w = k < longs ? 0 : (k - longs) % 3, from = k, pos;
		bool aside = (t->way & 1) != 0 && k > last[w];
		float a, b;

		if (k < longs && aside && (last[1] > k || last[2] > k))
			aside = false;
		if (aside) {
			/* The last band has none of its own. */
			if (longs == n && k == n - 1)
				from = k - 1;
			else if (longs < n && k >= n - 3)
				from = k - 3;
			pos = scale[from];
			aside = pos != most[from];
		}
		if (!aside) {
			if (t->way & 2)
				for (i = at[k]; i < at[k + 1]; i++) {
					float m = l[i], s = r[i];

					l[i] = (m + s) * half;
					r[i] = (m - s) * half;
				}
			continue;
		}
		if (t->version == 0) {
			float ratio = tanf((float)pos * (float)(PI / 12));

			a = pos == 6 ? 1 : ratio / (1 + ratio);
			b = pos == 6 ? 0 : 1 / (1 + ratio);
		} else {
			float by = powf(2, -(float)((pos + 1) >> 1) / (soft ?
			    2 : 4));

			a = pos & 1 ? by : 1;
			b = pos & 1 ? 1 : by;
		}
		for (i = at[k]; i < at[k + 1]; i++) {
			r[i] = l[i] * b;
			l[i] *= a;
		}
	}
}

/* ---- From waves to sound ---- */

/* 18 or 6 strengths, step apart, to twice as many numbers */
static void
wave(const float *circle, const float *x, int step, int n, float *out)
{
	int i, k;

	for (i = 0; i < 2 * n; i++) {
		float sum = 0;

		for (k = 0; k < n; k++)
			sum += x[k * step] * circle[(2 * i + 1 + n) * (2 * k +
			    1) * (18 / n) % 144];
		out[i] = sum;
	}
}

static void
hybrid(struct mp3 *m, const struct part *g, float *x, float *over, float
    out[18][32])
{
	int sb, i, w, type = g->special ? g->type : 0;
	float y[36], z[12];

	/* What leaked between neighbours */
	for (sb = 1; sb < (type != 2 ? 32 : g->mixed ? 2 : 1); sb++)
		for (i = 0; i < 8; i++) {
			float *a = &x[18 * sb - 1 - i], *b = &x[18 * sb + i],
			    u = *a, v = *b;

			*a = u * m->turn[0][i] - v * m->turn[1][i];
			*b = v * m->turn[0][i] + u * m->turn[1][i];
		}
	for (sb = 0; sb < 32; sb++, x += 18, over += 18) {
		int k = g->special && g->mixed && sb < 2 ? 0 : type;

		if (k != 2) {
			wave(m->circle, x, 1, 18, y);
			for (i = 0; i < 36; i++)
				y[i] *= m->long_wave[k][i];
		} else {
			memset(y, 0, sizeof(y));
			for (w = 0; w < 3; w++) {
				wave(m->circle, x + w, 3, 6, z);
				for (i = 0; i < 12; i++)
					y[6 + 6 * w + i] += z[i] *
					    m->short_wave[i];
			}
		}
		for (i = 0; i < 18; i++) {
			float v = y[i] + over[i];

			out[i][sb] = i & sb & 1 ? -v : v;
			over[i] = y[18 + i];
		}
	}
}

/* 32 bands to 32 moments */
static void
bands_join(struct mp3 *m, float *v, int at, const float *s, float *out,
    int step)
{
	float *to = v + at;
	int i, k;

	for (i = 0; i < 64; i++) {
		float sum = 0;

		for (k = 0; k < 32; k++)
			sum += m->turn_in[i][k] * s[k];
		to[i] = sum;
	}
	for (i = 0; i < 32; i++) {
		float sum = 0;

		for (k = 0; k < 8; k++)
			sum += v[(at + k * 128 + i) & 1023] * m->sieve[k * 64 +
			    i] + v[(at + k * 128 + 96 + i) & 1023] *
			    m->sieve[k * 64 + 32 + i];
		out[i * step] = sum;
	}
}

/* ---- A frame ---- */

static void
part_read(struct bits *b, struct part *g, int version, int rate)
{
	const uint16_t *l = bands_long(rate);
	int i, a, z;

	memset(g, 0, sizeof(*g));
	g->bits = (int)bits_get(b, 12);
	g->big = (int)bits_get(b, 9);
	g->gain = (int)bits_get(b, 8);
	g->squeeze = (int)bits_get(b, version == 0 ? 4 : 9);
	g->special = bits_get(b, 1);
	if (g->special) {
		g->type = (int)bits_get(b, 2);
		g->mixed = bits_get(b, 1);
		for (i = 0; i < 2; i++)
			g->table[i] = (int)bits_get(b, 5);
		for (i = 0; i < 3; i++)
			g->quiet[i] = (int)bits_get(b, 3);
		if (g->type != 2)
			g->mixed = false;
		g->edge[0] = g->type == 2 && !g->mixed ? bands_short(rate)[3] *
		    3 : l[8];
		if (g->type == 2 && version == 0)
			g->edge[0] = 36;
		g->edge[1] = 576;
	} else {
		for (i = 0; i < 3; i++)
			g->table[i] = (int)bits_get(b, 5);
		a = (int)bits_get(b, 4) + 1;
		z = a + (int)bits_get(b, 3) + 1;
		g->edge[0] = l[a > 22 ? 22 : a];
		g->edge[1] = l[z > 22 ? 22 : z];
	}
	g->lift = version == 0 && bits_get(b, 1);
	g->coarse = bits_get(b, 1);
	g->ones = bits_get(b, 1);
}

int
mp3_read(struct sound *s, const uint8_t *data, size_t n)
{
	struct mp3 *m = s->own;
	struct top t;
	struct bits b;
	struct part part[2][2];
	int halves, c, h, i, k, back, keep[2] = { 0 }, len, last;
	size_t side, start;
	float x[2][576], y[18][32], *out;

	if (!top_read(data, n, &t))
		return -1;
	if ((int)n > t.size)
		n = (size_t)t.size;
	side = 4 + (t.sum ? 2 : 0);
	b = bits_new(data + side, n > side ? n - side : 0);
	side += t.version == 0 ? (t.channels == 1 ? 17 : 32) : t.channels ==
	    1 ? 9 : 17;
	if (n < side)
		return -1;
	s->rate = t.rate;
	s->channels = t.channels;
	halves = t.version == 0 ? 2 : 1;
	len = halves * 576;
	back = (int)bits_get(&b, t.version == 0 ? 9 : 8);
	bits_get(&b, t.version == 0 ? (t.channels == 1 ? 5 : 3) :
	    t.channels);
	if (t.version == 0)
		for (c = 0; c < t.channels; c++)
			keep[c] = (int)bits_get(&b, 4);
	for (h = 0; h < halves; h++)
		for (c = 0; c < t.channels; c++)
			part_read(&b, &part[h][c], t.version, t.rate);
	/* A frame's numbers may have begun in what others had left over. */
	if (m->nold > KEPT) {
		memmove(m->old, m->old + m->nold - 511, 511);
		m->nold = 511;
	}
	start = m->nold;
	memcpy(m->old + m->nold, data + side, n - side);
	m->nold += n - side;
	out = sound_room(s, len);
	if ((size_t)back > start) {
		memset(out, 0, sizeof(*out) * (size_t)(len * t.channels));
		return len;
	}
	b = bits_new(m->old, m->nold);
	b.at = (start - (size_t)back) * 8;
	for (h = 0; h < halves; h++) {
		uint8_t most[2][39];
		uint16_t at[2][40];
		int bands[2], longs[2];

		for (c = 0; c < t.channels; c++) {
			struct part *g = &part[h][c];
			size_t end = b.at + (size_t)g->bits;
			bool brief = g->special && g->type == 2;

			if (end > b.n)
				end = b.n;
			scale_read(&b, g, t.version, c == 1 && (t.way & 1), h ==
			    1 && !brief ? keep[c] : 0, m->scale[c], most[c],
			    &g->lift);
			last = numbers_read(m, &b, g, end, g->edge, x[c]);
			b.at = end;
			bands[c] = bands_make(g, t.rate, t.version, at[c]);
			longs[c] = !brief ? 22 : !g->mixed ? 0 : t.version ==
			    0 ? 8 : 6;
			loud(g, m->scale[c], g->lift, at[c], bands[c],
			    longs[c], x[c], last);
		}
		if (t.channels == 2 && t.way != 0)
			together(&t, x[0], x[1], m->scale[1], most[1], at[1],
			    bands[1], longs[1], part[h][1].squeeze & 1);
		for (c = 0; c < t.channels; c++) {
			struct part *g = &part[h][c];

			/* Short ones: from three after another to all three
			 * by turns */
			if (longs[c] < 22) {
				float tidy[576];

				for (k = longs[c]; k < bands[c]; k += 3) {
					int from = at[c][k], wide =
					    at[c][k + 1] - from;

					for (i = 0; i < wide * 3; i++)
						tidy[from + i % wide * 3 + i /
						    wide] = x[c][from + i];
				}
				i = at[c][longs[c]];
				memcpy(x[c] + i, tidy + i, sizeof(float) *
				    (size_t)(576 - i));
			}
			hybrid(m, g, x[c], m->over[c], y);
			for (i = 0; i < 18; i++)
				bands_join(m, m->v[c], (m->vat - 64 * (i + 1)) &
				    1023, y[i], out + (h * 576 + i * 32) *
				    t.channels + c, t.channels);
		}
		m->vat = (m->vat - 64 * 18) & 1023;
	}
	return len;
}
