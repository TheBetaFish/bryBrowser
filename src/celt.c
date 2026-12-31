/* SPDX-License-Identifier: 0BSD */
/* The part of Opus for all that isn't a voice, CELT, written from the text of
 * RFC 6716 (section 4.3) and RFC 8251. A frame is cut in bands. How loud each
 * is and what shape it has come apart: the shape is a point on a sphere, given
 * as so many pulses in so many places. How many follows from the bits there
 * are, so it has to be worked out exactly as the one who wrote it did. */
#include "opus.h"

#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "opustab.h"
#include "sound.h"

#define BANDS 21
#define OVERLAP 120
#define PLACES 176		/* in the widest band */
#define PULSES 128
#define KINDS 41		/* of how many pulses there may be */
#define PAST 1024		/* the longest pitch is 1022, and 2 more */
#define WHOLE 16384
#define MOST(a, b) ((a) > (b) ? (a) : (b))
#define LEAST(a, b) ((a) < (b) ? (a) : (b))

static const uint8_t edges[BANDS + 1] = {
	0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 14, 16, 20, 24, 28, 34, 40, 48, 60,
	78, 100,
};
/* How loud a band is as a rule, for the same reason that voices are low */
static const float usual[BANDS] = {
	6.4375f, 6.25f, 5.75f, 5.3125f, 5.0625f, 4.8125f, 4.5f, 4.375f, 4.875f,
	4.6875f, 4.5625f, 4.4375f, 4.875f, 4.625f, 4.3125f, 4.5f, 4.375f,
	4.625f, 4.75f, 4.4375f, 3.75f,
};

struct tune {
	float loud[2][BANDS];		/* as powers of 2 */
	float loud1[2][BANDS], loud2[2][BANDS];	/* before, and before that */
	uint32_t seed;
	float out[2][PAST + 960];
	float tail[2][OVERLAP];		/* what goes on into the next */
	float last[2];
	/* The echo that brings out a pitch: before the last frame and in it */
	struct echo {
		int period, taps;
		float gain;
	} echo[2];
	struct waves *waves[4];
};

/* ---- What's worked out once ---- */
float tune_window[OVERLAP];
/* In how many ways so many pulses can be put in so many places, or the most
 * there is if it's more than that */
static uint32_t ways[PLACES + 1][PULSES + 2];
/* What it costs in eighths of a bit less one, by places and kind; first is how
 * many kinds fit in 32 bits */
static uint8_t cost[PLACES + 1][KINDS];
static uint8_t wide8[BANDS];		/* how wide, as a power of 2 */
static uint8_t caps[4][2][BANDS];
static uint8_t log8[BANDS + 3];		/* of the number and 1 */

static int
pulses_of(int kind)
{
	return kind < 8 ? kind : (8 + (kind & 7)) << ((kind >> 3) - 1);
}

/* The power of 2 that gives this, in eighths and never too small */
static int
power8(uint32_t v)
{
	int n = length(v), i, up;

	if ((v & (v - 1)) == 0)
		return (n - 1) * 8;
	v = n > 16 ? ((v - 1) >> (n - 16)) + 1 : v << (16 - n);
	n = (n - 1) * 8;
	/* v is 1 to 2 with 15 bits after the point */
	for (i = 8; i > 0; i >>= 1) {
		up = v >> 16 ? 1 : 0;
		n += up * i;
		v = (v + (uint32_t)up) >> up;
		v = (v * v + 32767) >> 15;
	}
	return n + (v > 32768);
}

static void
caps_make(void)
{
	int len, two, b, i, n, bits, step, off, part, more, all, down;

	for (len = 0; len < 4; len++)
		for (two = 0; two < 2; two++)
			for (b = 0; b < BANDS; b++) {
		n = edges[b + 1] - edges[b];
		all = n << len;
		if (all == 1) {
			caps[len][two][b] = 4 * 72 - 64;
			continue;
		}
		down = n > 2 ? -1 : n == 1 ? 1 : 0;
		n = down < 0 ? n / 2 : n << down;
		bits = cost[n][cost[n][0]] + 1;
		for (i = down; i < len; i++) {
			off = ((wide8[b] + i * 8) >> 1) - 4;
			step = 2 * n - 1;
			more = step * 512 - 459;
			bits = 2 * bits;
			bits += LEAST((459 * (step * off + bits) + more / 2) /
			    more, 57);
			n *= 2;
		}
		off = (wide8[b] + len * 8) >> 1;
		if (two) {
			step = 2 * n - 1 - (n == 2);
			part = n == 2 ? 512 : 487;
			more = step * 512 - part;
			bits = 2 * bits;
			bits += LEAST((part * (bits + step * (off -
			    (n == 2 ? 16 : 4))) + more / 2) / more,
			    n == 2 ? 64 : 61);
		}
		step = (1 + two) * n + (two && n > 2);
		off += n == 2 ? 2 - 21 : -21;
		more = (step - 1) * 8;
		bits += (1 + two) * 8 * LEAST((bits + step * off + more / 2) /
		    more, 8);
		caps[len][two][b] = (uint8_t)(4 * bits / ((1 + two) * all) -
		    64);
	}
}

static void
once(void)
{
	uint64_t v;
	double x;
	int i, k;

	for (i = 0; i < OVERLAP; i++) {
		x = sin(M_PI / 2 * (i + 0.5) / OVERLAP);
		tune_window[i] = (float)sin(M_PI / 2 * x * x);
	}
	for (i = 0; i <= PLACES; i++)
		ways[i][0] = 1;
	for (i = 1; i <= PLACES; i++)
		for (k = 1; k <= PULSES + 1; k++) {
			v = (uint64_t)ways[i - 1][k] + ways[i][k - 1] +
			    ways[i - 1][k - 1];
			ways[i][k] = v > UINT32_MAX ? UINT32_MAX : (uint32_t)v;
		}
	for (i = 1; i <= PLACES; i++)
		for (k = 1; k < KINDS && ways[i][pulses_of(k)] <
		    UINT32_MAX; k++) {
			cost[i][k] = (uint8_t)(power8(ways[i][pulses_of(k)]) -
			    1);
			cost[i][0] = (uint8_t)k;
		}
	for (i = 0; i < BANDS; i++)
		wide8[i] = (uint8_t)power8((uint32_t)(edges[i + 1] -
		    edges[i]));
	for (i = 0; i < BANDS + 3; i++)
		log8[i] = (uint8_t)power8((uint32_t)i + 1);
	caps_make();
}

struct tune *
tune_new(void)
{
	static pthread_once_t did = PTHREAD_ONCE_INIT;
	struct tune *t = xcalloc(1, sizeof *t);
	int i;

	pthread_once(&did, once);
	for (i = 0; i < 4; i++)
		t->waves[i] = waves_new(120 << i);
	tune_reset(t);
	return t;
}

void
tune_free(struct tune *t)
{
	int i;

	if (t == NULL)
		return;
	for (i = 0; i < 4; i++)
		waves_free(t->waves[i]);
	free(t);
}

void
tune_reset(struct tune *t)
{
	int c, b;

	memset(t->loud, 0, sizeof t->loud);
	for (c = 0; c < 2; c++)
		for (b = 0; b < BANDS; b++)
			t->loud1[c][b] = t->loud2[c][b] = -28;
	t->seed = 0;
	memset(t->out, 0, sizeof t->out);
	memset(t->tail, 0, sizeof t->tail);
	memset(t->last, 0, sizeof t->last);
	memset(t->echo, 0, sizeof t->echo);
}

/* ---- How loud ---- */
/* A change, most likely none: 32768 stand for all there may be, zero of them
 * for none, and each further step is fast times as unlikely, in 16384ths. */
static int
change_read(struct range *r, uint32_t zero, uint32_t fast)
{
	uint32_t at = range_see(r, 32768), low = 0, size = zero;
	int v = 0, more;

	if (at >= zero) {
		low = zero;
		size = ((32768 - 32 - zero) * (WHOLE - fast) >> 15) + 1;
		for (v = 1; size > 1 && at >= low + 2 * size; v++) {
			low += 2 * size;
			size = ((2 * size - 2) * fast >> 15) + 1;
		}
		if (size == 1) {
			more = (int)(at - low) >> 1;
			v += more;
			low += 2 * (uint32_t)more;
		}
		if (at < low + size)
			v = -v;
		else
			low += size;
	}
	range_took(r, low, LEAST(low + size, 32768), 32768);
	return v;
}

static void
loud_read(struct tune *t, struct range *r, int channels, int len, int first,
    int end, bool alone)
{
	static const uint16_t past[4] = { 29440, 26112, 21248, 16384 };
	static const uint16_t below[4] = { 30147, 22282, 12124, 6554 };
	static const uint8_t small[3] = { 2, 1, 0 };
	const uint8_t *likely = loud_likely[len][alone];
	float keep = alone ? 0 : (float)past[len] / 32768;
	float lose = (float)(alone ? 4915 : below[len]) / 32768;
	float under[2] = { 0, 0 }, *l;
	int all = (int)r->n * 8, b, c, v, k, room;

	for (b = first; b < end; b++)
		for (c = 0; c < channels; c++) {
			room = all - range_used(r);
			k = 2 * LEAST(b, 20);
			if (room >= 15)
				v = change_read(r, likely[k] * 128u,
				    likely[k + 1] * 64u);
			else if (room >= 2) {
				v = range_pick(r, small, 2);
				v = v & 1 ? -(v + 1) / 2 : v / 2;
			} else
				v = room >= 1 && !range_rare(r, 1) ? 0 : -1;
			l = &t->loud[c][b];
			*l = keep * MOST(*l, -9.f) + under[c] + (float)v;
			under[c] += (float)v * (1 - lose);
		}
}

/* ---- Who gets how many bits ---- */
struct shares {
	int bits[BANDS];	/* for the shape, in eighths */
	int fine[BANDS];	/* for how loud, for each ear */
	bool late[BANDS];	/* isn't the first to get what's left over */
	int coded;		/* no shapes from this one on */
	int spare;
	int same;		/* both ears share it from this band on */
	bool apart;		/* the ears have nothing to do with another */
};

/* The bits of quality at of 64 between that of a and a + 1 */
static int
shares_try(const int *a, const int *more, int at, const int *least,
    const int *cap, int first, int end, int channels, int *out)
{
	int b, sum = 0, v;
	bool any = false;

	for (b = end - 1; b >= first; b--) {
		v = a[b] + ((at * more[b]) >> 6);
		if (v >= least[b] || any) {
			any = true;
			v = LEAST(v, cap[b]);
		} else
			v = v >= channels * 8 ? channels * 8 : 0;
		sum += v;
		if (out)
			out[b] = v;
	}
	return sum;
}

static void
shares_read(struct range *r, struct shares *s, const int *extra,
    const int *cap, int tilt, int total, int channels, int len, int first,
    int end)
{
	int least[BANDS], lean[BANDS], a[BANDS], more[BANDS], none[BANDS] = {0};
	int b, i, n, low, high, mid, sum, skip, same = 0, apart = 0, from;
	int each, left, v, bits, off, off2, parts, over, two = channels == 2;
	int *out = s->bits;

	total = MOST(total, 0);
	skip = total >= 8 ? 8 : 0;
	total -= skip;
	if (two) {
		same = log8[end - first];
		if (same > total)
			same = 0;
		total -= same;
		apart = same && total >= 8 ? 8 : 0;
		total -= apart;
	}
	for (b = first; b < end; b++) {
		n = edges[b + 1] - edges[b];
		least[b] = MOST(channels * 8, (3 * (n << len) * 8) >> 4);
		lean[b] = (channels * n * (tilt - 5 - len) * (end - b - 1) *
		    (1 << (len + 3))) >> 6;
		if (n << len == 1)
			lean[b] -= channels * 8;
	}
#define SHARE(q) \
	for (b = first; b < end; b++) { \
		v = (channels * (edges[b + 1] - edges[b]) * share[q][b] << \
		    len) >> 2; \
		a[b] = v > 0 ? MOST(0, v + lean[b]) : v; \
	}
	low = 1;
	high = 10;
	while (low <= high) {
		mid = (low + high) >> 1;
		SHARE(mid)
		for (b = first; b < end; b++)
			a[b] += extra[b];
		if (shares_try(a, none, 0, least, cap, first, end, channels,
		    NULL) > total)
			high = mid - 1;
		else
			low = mid + 1;
	}
	if (low > 10)
		for (b = first; b < end; b++)
			a[b] = cap[b] > 0 ? MOST(0, cap[b] + lean[b]) : 0;
	else
		SHARE(low)
	memcpy(more, a, sizeof more);
	SHARE(low - 1)
#undef SHARE
	from = first;
	for (b = first; b < end; b++) {
		more[b] += extra[b];
		if (low > 1)
			a[b] += extra[b];
		if (extra[b] > 0)
			from = b;
		more[b] = MOST(0, more[b] - a[b]);
	}
	low = 0;
	high = 64;
	for (i = 0; i < 6; i++) {
		mid = (low + high) >> 1;
		if (shares_try(a, more, mid, least, cap, first, end, channels,
		    NULL) > total)
			high = mid;
		else
			low = mid;
	}
	sum = shares_try(a, more, low, least, cap, first, end, channels, out);

	/* Which of the high bands go without */
	for (s->coded = end; ; s->coded--) {
		b = s->coded - 1;
		if (b <= from) {
			total += skip;
			break;
		}
		left = total - sum;
		each = left / (edges[s->coded] - edges[first]);
		left -= each * (edges[s->coded] - edges[first]);
		n = edges[s->coded] - edges[b];
		v = out[b] + each * n + MOST(left - (edges[b] - edges[first]),
		    0);
		if (v >= MOST(least[b], (channels + 1) * 8)) {
			if (range_rare(r, 1))
				break;
			sum += 8;
			v -= 8;
		}
		sum -= out[b] + same;
		if (same > 0)
			same = log8[b - first];
		sum += same;
		out[b] = v >= channels * 8 ? channels * 8 : 0;
		sum += out[b];
	}
	s->same = 0;
	s->apart = false;
	if (same > 0)
		s->same = first + (int)range_even(r, (uint32_t)(s->coded + 1 -
		    first));
	if (s->same <= first)
		total += apart;
	else if (apart > 0)
		s->apart = range_rare(r, 1);

	/* What's left goes to all, and then some of it to how loud it is. */
	left = total - sum;
	each = left / (edges[s->coded] - edges[first]);
	left -= each * (edges[s->coded] - edges[first]);
	for (b = first; b < s->coded; b++)
		out[b] += each * (edges[b + 1] - edges[b]);
	for (b = first; b < s->coded; b++) {
		v = LEAST(left, edges[b + 1] - edges[b]);
		out[b] += v;
		left -= v;
	}
	s->spare = 0;
	for (b = first; b < s->coded; b++) {
		n = (edges[b + 1] - edges[b]) << len;
		bits = out[b] + s->spare;
		if (n > 1) {
			over = MOST(bits - cap[b], 0);
			bits -= over;
			parts = channels * n + (two && n > 2 && !s->apart &&
			    b < s->same);
			off2 = parts * (wide8[b] + len * 8);
			off = (off2 >> 1) - parts * 21;
			if (n == 2)
				off += parts * 2;
			if (bits + off < parts * 16)
				off += off2 >> 2;
			else if (bits + off < parts * 24)
				off += off2 >> 3;
			v = MOST(0, bits + off + parts * 4) / parts >> 3;
			if (channels * v > bits >> 3)
				v = bits >> two >> 3;
			v = LEAST(v, 8);
			s->late[b] = v * parts * 8 >= bits + off;
			bits -= channels * v * 8;
		} else {
			over = MOST(0, bits - channels * 8);
			bits -= over;
			v = 0;
			s->late[b] = true;
		}
		if (over > 0) {
			i = LEAST(over >> (two + 3), 8 - v);
			v += i;
			i *= channels * 8;
			s->late[b] = i >= over - s->spare;
			over -= i;
		}
		s->spare = over;
		s->fine[b] = v;
		out[b] = bits;
	}
	for (; b < end; b++) {
		s->fine[b] = out[b] >> two >> 3;
		out[b] = 0;
		s->late[b] = s->fine[b] < 1;
	}
}

/* ---- Shapes ---- */
struct shape {
	struct range *r;
	int band, spread, same, change;
	int left;		/* eighths of a bit */
	uint32_t seed;
};

static uint32_t
rough(uint32_t seed)
{
	return 1664525 * seed + 1013904223;
}

static void
to_length(float *x, int n, float gain)
{
	float sum = 1e-15f;
	int i;

	for (i = 0; i < n; i++)
		sum += x[i] * x[i];
	gain /= sqrtf(sum);
	for (i = 0; i < n; i++)
		x[i] *= gain;
}

/* The pulses are smeared so that few of them don't ring. */
static void
turn(float *x, int n, int step, float c, float s)
{
	float a, b;
	int i;

	for (i = 0; i < n - step; i++) {
		a = x[i];
		b = x[i + step];
		x[i + step] = c * b + s * a;
		x[i] = c * a - s * b;
	}
	for (i = n - 2 * step - 1; i >= 0; i--) {
		a = x[i];
		b = x[i + step];
		x[i + step] = c * b + s * a;
		x[i] = c * a - s * b;
	}
}

static void
smear(float *x, int n, int blocks, int k, int spread)
{
	static const int much[4] = { 0, 15, 10, 5 };
	float g, c, s;
	int i, step = 0;

	if (2 * k >= n || spread == 0)
		return;
	g = (float)n / (float)(n + much[spread] * k);
	g = g * g / 2;
	c = cosf((float)M_PI / 2 * g);
	s = sinf((float)M_PI / 2 * g);
	if (n >= 8 * blocks)
		for (step = 1; (step * step + step) * blocks + (blocks >> 2) <
		    n; )
			step++;
	n /= blocks;
	for (i = 0; i < blocks; i++, x += n) {
		if (step)
			turn(x, n, step, s, c);
		turn(x, n, 1, c, s);
	}
}

/* k pulses in n places. Which of the blocks got any? */
static unsigned
pulses(struct shape *s, float *x, int n, int k, int blocks, float gain)
{
	uint32_t at = range_even(s->r, ways[n][k]), p;
	const uint32_t *here, *next;
	float sum = 0;
	int i, k0, v, all = k, each = n / blocks;
	unsigned got = 0;

	for (i = 0; i < n; i++) {
		here = ways[n - i];
		next = ways[n - i - 1];
		if (k == 0) {
			x[i] = 0;
			continue;
		}
		p = (uint32_t)(((uint64_t)next[k] + here[k]) / 2);
		v = at < p ? 1 : -1;
		if (v < 0)
			at -= p;
		k0 = k;
		p -= next[k];
		while (p > at) {
			k--;
			p -= next[k];
		}
		at -= p;
		v *= k0 - k;
		x[i] = (float)v;
		sum += (float)(v * v);
		if (v)
			got |= 1u << i / each;
	}
	gain /= sqrtf(sum);
	for (i = 0; i < n; i++)
		x[i] *= gain;
	smear(x, n, blocks, all, s->spread);
	return blocks > 1 ? got : 1;
}

/* Sums and differences of neighbours: from two moments two tones */
static void
pairs(float *x, int n, int step)
{
	float a, b;
	int i, j;

	for (i = 0; i < step; i++)
		for (j = 0; j < n / 2; j++) {
			a = x[step * 2 * j + i] * (float)M_SQRT1_2;
			b = x[step * (2 * j + 1) + i] * (float)M_SQRT1_2;
			x[step * 2 * j + i] = a + b;
			x[step * (2 * j + 1) + i] = a - b;
		}
}

/* Where the i-th block goes: the one with the fastest tone is first. */
static int
tone_place(int i, int blocks)
{
	int k, v = 0, sum = 0;

	for (k = 1; k < blocks; k *= 2) {
		sum ^= i & 1;
		v = v * 2 + sum;
		i >>= 1;
	}
	/* So far the bits are the wrong way round and each stands for the
	 * change. */
	return blocks - 1 - v;
}

/* Blocks that are mixed one after the other, or back */
static void
blocks_sort(float *x, int n, int blocks, bool tones, bool back)
{
	float t[PLACES];
	int i, j, to;

	for (i = 0; i < blocks; i++) {
		to = tones ? tone_place(i, blocks) : i;
		for (j = 0; j < n; j++)
			if (back)
				t[j * blocks + i] = x[to * n + j];
			else
				t[to * n + j] = x[j * blocks + i];
	}
	memcpy(x, t, (size_t)(n * blocks) * sizeof *x);
}

static int
times15(int a, int b)
{
	return (a * b + 16384) >> 15;
}

/* The cosine of a quarter circle that is cut in WHOLE parts */
static int
cos15(int x)
{
	int v = (4096 + x * x) >> 13;

	return 32768 - v + times15(v, -7651 + times15(v, 8277 +
	    times15(-626, v)));
}

/* The power of 2 that's between them, in 2048ths */
static int
apart11(int a, int b)
{
	int na = length((uint32_t)a), nb = length((uint32_t)b);

	a <<= 15 - na;
	b <<= 15 - nb;
	return (na - nb) * 2048 + times15(a, times15(a, -2597) + 7932) -
	    times15(b, times15(b, -2597) + 7932);
}

static uint32_t
root(uint32_t v)
{
	uint32_t r = (uint32_t)sqrt((double)v);

	while ((uint64_t)r * r > v)
		r--;
	while ((uint64_t)(r + 1) * (r + 1) <= v)
		r++;
	return r;
}

/* How much of it is in the first half and how much in the other: an angle, of
 * which 0 is all in the first and WHOLE all in the other. */
struct angle {
	int at, delta, bits;
	float mid, side;
	bool turned;
};

static void
angle_read(struct shape *s, struct angle *a, int n, int *bits, int blocks,
    int blocks0, int len, bool ears, unsigned *fill)
{
	static const uint16_t eighth[8] = { 16384, 17866, 19483, 21247, 23170,
	    25267, 27554, 30048 };
	int cap = wide8[s->band] + len * 8, used = range_used8(s->r), v, steps;
	int off = (cap >> 1) - (ears && n == 2 ? 16 : 4), mid, side;
	int parts = 2 * n - 1 - (ears && n == 2), half, x;
	uint32_t all, at;

	v = (*bits + parts * off) / parts;
	v = LEAST(v, *bits - cap - 32);
	v = LEAST(v, 64);
	steps = v < 4 ? 1 : ((eighth[v & 7] >> (14 - (v >> 3))) + 1) / 2 * 2;
	if (ears && s->band >= s->same)
		steps = 1;
	a->at = 0;
	a->turned = false;
	half = steps / 2;
	if (steps == 1) {
		if (ears && *bits > 16 && s->left > 16)
			a->turned = range_rare(s->r, 2);
	} else if (ears && n > 2) {
		all = (uint32_t)(3 * (half + 1) + half);
		at = range_see(s->r, all);
		x = (int)at;
		if (x < 3 * (half + 1)) {
			x /= 3;
			at = (uint32_t)(3 * x);
			range_took(s->r, at, at + 3, all);
		} else {
			range_took(s->r, at, at + 1, all);
			x -= 2 * (half + 1);
		}
		a->at = x;
	} else if (ears || blocks0 > 1)
		a->at = (int)range_even(s->r, (uint32_t)steps + 1);
	else {
		/* Most likely it's the same on both sides. */
		all = (uint32_t)((half + 1) * (half + 1));
		at = range_see(s->r, all);
		if (at < (uint32_t)(half * (half + 1) / 2)) {
			x = (int)(root(8 * at + 1) - 1) / 2;
			at = (uint32_t)(x * (x + 1) / 2);
			range_took(s->r, at, at + (uint32_t)x + 1, all);
		} else {
			x = (2 * (steps + 1) - (int)root(8 * (all - at - 1) +
			    1)) / 2;
			at = all - (uint32_t)((steps + 1 - x) * (steps + 2 -
			    x) / 2);
			range_took(s->r, at, at + (uint32_t)(steps + 1 - x),
			    all);
		}
		a->at = x;
	}
	a->at = a->at * WHOLE / steps;
	a->bits = range_used8(s->r) - used;
	*bits -= a->bits;
	if (a->at == 0) {
		mid = 32767;
		side = 0;
		*fill &= (1u << blocks) - 1;
		a->delta = -WHOLE;
	} else if (a->at == WHOLE) {
		mid = 0;
		side = 32767;
		*fill &= ((1u << blocks) - 1) << blocks;
		a->delta = WHOLE;
	} else {
		mid = cos15(a->at);
		side = cos15(WHOLE - a->at);
		a->delta = times15((n - 1) * 128, apart11(side, mid));
	}
	a->mid = (float)mid / 32768;
	a->side = (float)side / 32768;
}

/* One band of one ear or a part of it. from is a part that's already there and
 * that it can be like if there aren't bits, fill which of its blocks have
 * something. */
static unsigned
part_read(struct shape *s, float *x, int n, int bits, int blocks,
    const float *from, int len, float gain, unsigned fill)
{
	const uint8_t *c = cost[n];
	int kind, low, high, mid, spent, i, first, second, before = blocks;
	struct angle a;
	unsigned got;
	float *y;

	if (len >= 0 && n > 2 && bits > c[c[0]] + 12) {
		n /= 2;
		y = x + n;
		len--;
		if (blocks == 1)
			fill = (fill & 1) | fill << 1;
		blocks = (blocks + 1) / 2;
		angle_read(s, &a, n, &bits, blocks, before, len, false, &fill);
		if (before > 1 && (a.at & (WHOLE - 1))) {
			if (a.at > WHOLE / 2)
				a.delta -= a.delta >> (4 - len);
			else
				a.delta = LEAST(0, a.delta + (n * 8 >>
				    (5 - len)));
		}
		first = MOST(0, LEAST(bits, (bits - a.delta) / 2));
		second = bits - first;
		s->left -= a.bits;
		spent = s->left;
		if (first >= second) {
			got = part_read(s, x, n, first, blocks, from, len,
			    gain * a.mid, fill);
			spent = first - (spent - s->left);
			if (spent > 24 && a.at != 0)
				second += spent - 24;
			got |= part_read(s, y, n, second, blocks,
			    from ? from + n : NULL, len, gain * a.side,
			    fill >> blocks) << (before >> 1);
		} else {
			got = part_read(s, y, n, second, blocks,
			    from ? from + n : NULL, len, gain * a.side,
			    fill >> blocks) << (before >> 1);
			spent = second - (spent - s->left);
			if (spent > 24 && a.at != WHOLE)
				first += spent - 24;
			got |= part_read(s, x, n, first, blocks, from, len,
			    gain * a.mid, fill);
		}
		return got;
	}

	low = 0;
	high = c[0];
	bits--;
	for (i = 0; i < 6; i++) {
		mid = (low + high + 1) >> 1;
		if (c[mid] >= bits)
			high = mid;
		else
			low = mid;
	}
	kind = bits - (low ? c[low] : -1) <= c[high] - bits ? low : high;
	spent = kind ? c[kind] + 1 : 0;
	s->left -= spent;
	while (s->left < 0 && kind > 0) {
		s->left += spent;
		kind--;
		spent = kind ? c[kind] + 1 : 0;
		s->left -= spent;
	}
	if (kind > 0)
		return pulses(s, x, n, pulses_of(kind), blocks, gain);
	got = (1u << blocks) - 1;
	fill &= got;
	if (fill == 0) {
		memset(x, 0, (size_t)n * sizeof *x);
		return 0;
	}
	for (i = 0; i < n; i++) {
		s->seed = rough(s->seed);
		if (from)
			x[i] = from[i] + (s->seed & 0x8000 ? 1 : -1) / 256.f;
		else
			x[i] = (float)((int32_t)s->seed >> 20);
	}
	to_length(x, n, gain);
	return from ? fill : got;
}

/* A place alone has only a sign. */
static void
sign_read(struct shape *s, float *x)
{
	bool minus = false;

	if (s->left >= 8) {
		minus = range_bits(s->r, 1);
		s->left -= 8;
	}
	*x = minus ? -1 : 1;
}

/* A band of one ear, with its moments and tones the way they're wanted. What
 * it's like goes into like, for bands after it. */
static unsigned
band_read(struct shape *s, float *x, int n, int bits, int blocks,
    const float *from, int len, float *like, float gain, unsigned fill)
{
	float mine[PLACES], up;
	int each = n / blocks, join = MOST(s->change, 0), i, cut = 0, all = n;
	int change = s->change, blocks0;
	bool one = blocks == 1;
	unsigned got, v;

	if (n == 1) {
		sign_read(s, x);
		if (like)
			like[0] = x[0];
		return 1;
	}
	if (from) {
		memcpy(mine, from, (size_t)n * sizeof *mine);
		from = mine;
	}
	for (i = 0; i < join; i++) {
		if (from)
			pairs(mine, n >> i, 1 << i);
		v = fill | fill >> 1;
		fill = (v & 1) | (v >> 1 & 2) | (v >> 2 & 4) | (v >> 3 & 8);
	}
	blocks >>= join;
	each <<= join;
	while (change < 0 && (each & 1) == 0) {
		if (from)
			pairs(mine, each, blocks);
		fill |= fill << blocks;
		blocks *= 2;
		each /= 2;
		cut++;
		change++;
	}
	blocks0 = blocks;
	if (blocks > 1 && from)
		blocks_sort(mine, each >> join, blocks << join, one, false);
	got = part_read(s, x, n, bits, blocks, from, len, gain, fill);
	if (blocks > 1)
		blocks_sort(x, each >> join, blocks << join, one, true);
	blocks = blocks0;
	for (i = 0; i < cut; i++) {
		blocks /= 2;
		each *= 2;
		got |= got >> blocks;
		pairs(x, each, blocks);
	}
	for (i = 0; i < join; i++) {
		for (v = 0; got; got &= got - 1)
			v |= 3u << 2 * __builtin_ctz(got);
		got = v;
		pairs(x, all >> i, 1 << i);
	}
	blocks <<= join;
	if (like) {
		up = sqrtf((float)all);
		for (i = 0; i < all; i++)
			like[i] = up * x[i];
	}
	return got & ((1u << blocks) - 1);
}

/* The same for both ears at once: what they share and what's between them */
static unsigned
ears_read(struct shape *s, float *x, float *y, int n, int bits, int blocks,
    const float *from, int len, float *like, unsigned fill)
{
	struct angle a;
	unsigned got, fill0 = fill;
	int first, second, spent, i;
	float *p, *q, sum, same, l, r, minus;

	if (n == 1) {
		sign_read(s, x);
		sign_read(s, y);
		if (like)
			like[0] = x[0];
		return 1;
	}
	angle_read(s, &a, n, &bits, blocks, blocks, len, true, &fill);
	if (n == 2) {
		second = a.at != 0 && a.at != WHOLE ? 8 : 0;
		p = a.at > WHOLE / 2 ? y : x;
		q = a.at > WHOLE / 2 ? x : y;
		s->left -= a.bits + second;
		minus = second && range_bits(s->r, 1) ? -1 : 1;
		got = band_read(s, p, n, bits - second, blocks, from, len,
		    like, 1, fill0);
		q[0] = -minus * p[1];
		q[1] = minus * p[0];
		for (i = 0; i < 2; i++) {
			l = a.mid * x[i];
			r = a.side * y[i];
			x[i] = l - r;
			y[i] = l + r;
		}
	} else {
		first = MOST(0, LEAST(bits, (bits - a.delta) / 2));
		second = bits - first;
		s->left -= a.bits;
		spent = s->left;
		if (first >= second) {
			got = band_read(s, x, n, first, blocks, from, len,
			    like, 1, fill);
			spent = first - (spent - s->left);
			if (spent > 24 && a.at != 0)
				second += spent - 24;
			got |= band_read(s, y, n, second, blocks, NULL, len,
			    NULL, a.side, fill >> blocks);
		} else {
			got = band_read(s, y, n, second, blocks, NULL, len,
			    NULL, a.side, fill >> blocks);
			spent = second - (spent - s->left);
			if (spent > 24 && a.at != WHOLE)
				first += spent - 24;
			got |= band_read(s, x, n, first, blocks, from, len,
			    like, 1, fill);
		}
		same = sum = 0;
		for (i = 0; i < n; i++) {
			same += x[i] * y[i];
			sum += y[i] * y[i];
		}
		same *= a.mid;
		sum += a.mid * a.mid;
		l = sum - 2 * same;
		r = sum + 2 * same;
		if (l < 6e-4f || r < 6e-4f)
			memcpy(y, x, (size_t)n * sizeof *y);
		else {
			l = 1 / sqrtf(l);
			r = 1 / sqrtf(r);
			for (i = 0; i < n; i++) {
				float m = a.mid * x[i], d = y[i];

				x[i] = l * (m - d);
				y[i] = r * (m + d);
			}
		}
	}
	if (a.turned)
		for (i = 0; i < n; i++)
			y[i] = -y[i];
	return got;
}

/* All bands. got says which blocks of each have something. */
static void
shapes_read(struct tune *t, struct range *r, struct shares *sh, float (*x)[960],
    uint8_t (*got)[BANDS], const int8_t *change, int spread, int channels,
    int len, int blocks, int first, int end, int total)
{
	float like[2][960];
	int b, i, n, at, used, spare = sh->spare, bits, home = 0, from, low;
	int high, n1, start = edges[first] << len, c, two = channels - 1;
	bool apart = sh->apart, again = true;
	unsigned fill[2], all = (1u << blocks) - 1;
	struct shape s = { .r = r, .spread = spread, .same = sh->same,
	    .seed = t->seed };
	float *to[2], *f[2];

	for (b = first; b < end; b++) {
		at = edges[b] << len;
		n = (edges[b + 1] << len) - at;
		used = range_used8(r);
		if (b != first)
			spare -= used;
		s.left = total - used - 1;
		s.band = b;
		s.change = change[b];
		bits = 0;
		if (b < sh->coded) {
			bits = sh->bits[b] + spare / LEAST(3, sh->coded - b);
			bits = LEAST(bits, s.left + 1);
			bits = MOST(0, LEAST(bits, 16383));
		}
		/* What it may be like: the last bands that had enough bits */
		if ((at - n >= start || b == first + 1) && (again || !home))
			home = b;
		if (b == first + 1) {
			n1 = at - start;
			for (c = 0; c < channels && n > n1; c++)
				memmove(like[c] + at, like[c] + at + n1 - n,
				    (size_t)(n - n1) * sizeof **like);
		}
		from = -1;
		fill[0] = fill[1] = all;
		if (home && (spread != 3 || blocks > 1 || change[b] < 0)) {
			from = MOST(start, (edges[home] << len) - n);
			for (low = home - 1; edges[low] << len > from; )
				low--;
			for (high = home; high < b && edges[high] << len <
			    from + n; )
				high++;
			fill[0] = fill[1] = 0;
			do {
				fill[0] |= got[0][low];
				fill[1] |= got[two][low];
			} while (++low < high);
		}
		if (apart && b == sh->same) {
			apart = false;
			for (i = start; i < at; i++)
				like[0][i] = (like[0][i] + like[1][i]) / 2;
		}
		for (c = 0; c < 2; c++) {
			to[c] = b == end - 1 ? NULL : like[c] + at;
			f[c] = from < 0 ? NULL : like[c] + from;
		}
		if (apart)
			for (c = 0; c < 2; c++)
				got[c][b] = (uint8_t)band_read(&s, x[c] + at,
				    n, bits / 2, blocks, f[c], len, to[c], 1,
				    fill[c]);
		else {
			fill[0] |= fill[1];
			got[0][b] = (uint8_t)(two ? ears_read(&s, x[0] + at,
			    x[1] + at, n, bits, blocks, f[0], len, to[0],
			    fill[0]) : band_read(&s, x[0] + at, n, bits,
			    blocks, f[0], len, to[0], 1, fill[0]));
			got[two][b] = got[0][b];
		}
		spare += sh->bits[b] + used;
		again = bits > n * 8;
	}
	t->seed = s.seed;
}

/* In short blocks a gap would be heard: it's filled with a little noise. */
static void
gaps_fill(struct tune *t, float (*x)[960], uint8_t (*got)[BANDS],
    const int *bits, int channels, int len, int first, int end)
{
	int b, c, k, i, n;
	float least, diff, r, one, two, *p;
	bool any;

	for (b = first; b < end; b++) {
		n = edges[b + 1] - edges[b];
		least = exp2f(-0.125f * (float)((1 + bits[b]) / n >> len)) / 2;
		for (c = 0; c < channels; c++) {
			one = t->loud1[c][b];
			two = t->loud2[c][b];
			if (channels == 1) {
				one = MOST(one, t->loud1[1][b]);
				two = MOST(two, t->loud2[1][b]);
			}
			diff = MOST(0, t->loud[c][b] - LEAST(one, two));
			r = 2 * exp2f(-diff);
			if (len == 3)
				r *= 1.41421356f;
			r = LEAST(least, r) / sqrtf((float)(n << len));
			p = x[c] + (edges[b] << len);
			any = false;
			for (k = 0; k < 1 << len; k++) {
				if (got[c][b] >> k & 1)
					continue;
				for (i = 0; i < n; i++) {
					t->seed = rough(t->seed);
					p[(i << len) + k] = t->seed & 0x8000 ?
					    r : -r;
				}
				any = true;
			}
			if (any)
				to_length(p, n << len, 1);
		}
	}
}

/* ---- Sound ---- */
/* The same once more a pitch later, from one kind of echo to another */
static void
echo_do(float *x, int n, const struct echo *a, const struct echo *b)
{
	static const float taps[3][3] = {
		{ 0.3066406250f, 0.2170410156f, 0.1296386719f },
		{ 0.4638671875f, 0.2680664062f, 0 },
		{ 0.7998046875f, 0.1000976562f, 0 },
	};
	const float *ta = taps[a->taps], *tb = taps[b->taps];
	const float *p = x - MOST(a->period, 15), *q = x - MOST(b->period, 15);
	int i = 0;
	float w, u;

	if (a->gain == 0 && b->gain == 0)
		return;
	if (a->gain != b->gain || a->period != b->period || a->taps != b->taps)
		for (; i < OVERLAP; i++) {
			w = tune_window[i] * tune_window[i];
			u = (1 - w) * a->gain;
			w *= b->gain;
			x[i] += u * (ta[0] * p[i] + ta[1] * (p[i - 1] +
			    p[i + 1]) + ta[2] * (p[i - 2] + p[i + 2])) +
			    w * (tb[0] * q[i] + tb[1] * (q[i - 1] +
			    q[i + 1]) + tb[2] * (q[i - 2] + q[i + 2]));
		}
	if (b->gain == 0)
		return;
	for (; i < n; i++)
		x[i] += b->gain * (tb[0] * q[i] + tb[1] * (q[i - 1] +
		    q[i + 1]) + tb[2] * (q[i - 2] + q[i + 2]));
}

/* From the strengths of its tones, which overlap the last ones */
static void
sound(struct tune *t, const float *x, int c, int len, int blocks,
    const struct echo *echo, float *to)
{
	int n = 120 << len, each = n / blocks, i, k, half = each / 2;
	int part = OVERLAP / 2;
	float y[960], *out = t->out[c] + PAST, a, *tail = t->tail[c];
	const float *w = tune_window;

	memmove(t->out[c], t->out[c] + n, PAST * sizeof *out);
	for (k = 0; k < blocks; k++, out += each) {
		waves_do(t->waves[blocks > 1 ? 0 : len], x + k, blocks, y);
		/* It goes back and forth: up from the middle, then all the way
		 * down, then up again. */
		for (i = 0; i < part; i++) {
			a = y[each - part + i];
			out[i] = tail[i] + a * w[i];
			out[OVERLAP - 1 - i] = tail[OVERLAP - 1 - i] -
			    a * w[OVERLAP - 1 - i];
		}
		for (i = OVERLAP; i < each; i++)
			out[i] = -y[each + half - 1 - (i + half - part)];
		for (i = 0; i < part; i++) {
			tail[i] = -y[part - 1 - i] * w[OVERLAP - 1 - i];
			tail[OVERLAP - 1 - i] = -y[part - 1 - i] * w[i];
		}
	}
	out = t->out[c] + PAST;
	echo_do(out, OVERLAP, &t->echo[0], &t->echo[1]);
	if (len)
		echo_do(out + OVERLAP, n - OVERLAP, &t->echo[1], echo);
	a = t->last[c];
	for (i = 0; i < n; i++) {
		a = out[i] + 0.8500061035f * a;
		to[2 * i] += a / 32768;
	}
	t->last[c] = a;
}

void
tune_read(struct tune *t, struct range *r, int channels, int first, int end,
    int n, float *to)
{
	static const uint8_t two[3] = { 2, 1, 0 };
	static const uint8_t spreads[4] = { 25, 23, 2, 0 };
	static const uint8_t tilts[11] = { 126, 124, 119, 109, 87, 41, 19, 9,
	    4, 2, 0 };
	/* How moments and tones are traded: by length, whether it's short
	 * blocks, which of two rules, and what the band says */
	static const int8_t trade[4][2][2][2] = {
		{ { { 0, -1 }, { 0, -1 } }, { { 0, -1 }, { 0, -1 } } },
		{ { { 0, -1 }, { 0, -2 } }, { { 1, 0 }, { 1, -1 } } },
		{ { { 0, -2 }, { 0, -3 } }, { { 2, 0 }, { 1, -1 } } },
		{ { { 0, -2 }, { 0, -3 } }, { { 3, 0 }, { 1, -1 } } },
	};
	int len = n == 120 ? 0 : n == 240 ? 1 : n == 480 ? 2 : 3;
	int all = r ? (int)r->n * 8 : 0, used, b, c, i, v, left, wide, quanta;
	int extra[BANDS], cap[BANDS], spread, tilt, keep, total, chance, loop;
	int8_t change[BANDS] = { 0 };
	bool quiet, brief = false, alone, any, rule;
	struct echo echo = { 0, 0, 0 };
	struct shares sh;
	uint8_t got[2][BANDS] = { { 0 } };
	float x[2][960], g;

	if (channels == 1)
		for (b = 0; b < BANDS; b++)
			t->loud[0][b] = MOST(t->loud[0][b], t->loud[1][b]);
	memset(x, 0, sizeof x);
	used = r ? range_used(r) : 0;
	quiet = used >= all || (used == 1 && range_rare(r, 15));
	if (quiet) {
		for (c = 0; c < channels; c++)
			for (b = 0; b < BANDS; b++)
				t->loud[c][b] = -28;
		goto play;
	}
	if (first == 0 && used + 16 <= all && range_rare(r, 1)) {
		v = (int)range_even(r, 6);
		echo.period = (16 << v) + (int)range_bits(r, 4 + v) - 1;
		v = (int)range_bits(r, 3);
		echo.gain = 3 * (float)(v + 1) / 32;
		if (range_used(r) + 2 <= all)
			echo.taps = range_pick(r, two, 2);
	}
	if (len > 0 && range_used(r) + 3 <= all)
		brief = range_rare(r, 3);
	alone = range_used(r) + 3 <= all && range_rare(r, 3);
	loud_read(t, r, channels, len, first, end, alone);

	/* More tones or more moments? */
	chance = brief ? 2 : 4;
	keep = len > 0 && range_used(r) + chance + 1 <= all;
	any = false;
	v = 0;
	for (b = first; b < end; b++) {
		if (range_used(r) + chance <= all - keep) {
			v ^= range_rare(r, chance);
			any |= v;
		}
		change[b] = (int8_t)v;
		chance = brief ? 4 : 5;
	}
	rule = keep && trade[len][brief][0][any] != trade[len][brief][1][any] &&
	    range_rare(r, 1);
	for (b = first; b < end; b++)
		change[b] = trade[len][brief][rule][change[b]];

	spread = range_used(r) + 4 <= all ? range_pick(r, spreads, 5) : 2;
	used = range_used8(r);
	total = all * 8;
	chance = 6;
	for (b = first; b < end; b++) {
		wide = (edges[b + 1] - edges[b]) << len;
		cap[b] = ((caps[len][channels - 1][b] + 64) * channels *
		    wide) >> 2;
		quanta = LEAST(channels * wide * 8, MOST(48, channels * wide));
		extra[b] = 0;
		for (loop = chance; used + loop * 8 < total && extra[b] <
		    cap[b]; loop = 1) {
			v = range_rare(r, loop);
			used = range_used8(r);
			if (!v)
				break;
			extra[b] += quanta;
			total -= quanta;
		}
		if (extra[b])
			chance = MOST(2, chance - 1);
	}
	tilt = used + 48 <= total ? range_pick(r, tilts, 7) : 5;
	total = all * 8 - range_used8(r) - 1;
	keep = brief && len >= 2 && total >= (len + 2) * 8 ? 8 : 0;
	total -= keep;
	shares_read(r, &sh, extra, cap, tilt, total, channels, len, first,
	    end);

	for (b = first; b < end; b++)
		for (c = 0; c < channels && sh.fine[b]; c++) {
			v = (int)range_bits(r, sh.fine[b]);
			t->loud[c][b] += ((float)v + 0.5f) /
			    (float)(1 << sh.fine[b]) - 0.5f;
		}
	shapes_read(t, r, &sh, x, got, change, spread, channels, len,
	    brief ? 1 << len : 1, first, end, all * 8 - keep);
	any = keep && range_bits(r, 1);
	left = all - range_used(r);
	for (i = 0; i < 2; i++)
		for (b = first; b < end && left >= channels; b++) {
			if (sh.late[b] != i || sh.fine[b] >= 8)
				continue;
			for (c = 0; c < channels; c++, left--) {
				v = (int)range_bits(r, 1);
				t->loud[c][b] += ((float)v - 0.5f) /
				    (float)(1 << (sh.fine[b] + 1));
			}
		}
	if (any)
		gaps_fill(t, x, got, sh.bits, channels, len, first, end);
	for (c = 0; c < channels; c++)
		for (b = first; b < end; b++) {
			g = exp2f(LEAST(t->loud[c][b] + usual[b], 32));
			for (i = edges[b] << len; i < edges[b + 1] << len; i++)
				x[c][i] *= g;
		}
play:
	if (channels == 1) {
		memcpy(x[1], x[0], sizeof x[1]);
		memcpy(t->loud[1], t->loud[0], sizeof t->loud[1]);
	}
	for (c = 0; c < 2; c++)
		sound(t, x[c], c, len, brief ? 1 << len : 1, &echo, to + c);
	t->echo[0] = len ? echo : t->echo[1];
	t->echo[1] = echo;
	for (c = 0; c < 2; c++)
		for (b = 0; b < BANDS; b++) {
			if (!brief) {
				t->loud2[c][b] = t->loud1[c][b];
				t->loud1[c][b] = t->loud[c][b];
			} else
				t->loud1[c][b] = LEAST(t->loud1[c][b],
				    t->loud[c][b]);
			if (b < first || b >= end) {
				t->loud[c][b] = 0;
				t->loud1[c][b] = t->loud2[c][b] = -28;
			}
		}
	t->seed = r ? r->range : 0;
}
