/* SPDX-License-Identifier: 0BSD */
/* The part of Opus for voices, SILK, written from the text of RFC 6716
 * (section 4.2). */
#include "opus.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "opustab.h"

#define PAST 306	/* 18 ms at 16 kHz, 16 for the filter and 2 */
#define FRAME 320	/* 20 ms at 16 kHz */
#define ORDER 16
#define TAPS 24

enum { QUIET, UNVOICED, VOICED };

/* What one frame says */
struct said {
	int what, high;
	int gain[4];
	int mix;		/* of 4, for the first half */
	int lag[4], filter[4], filters;
	int scale;
	int32_t pulses[FRAME + 16];
	uint32_t seed;
	uint8_t first;
	int8_t second[ORDER];
};

struct ear {
	float past[PAST];	/* what was heard last */
	float loose[ORDER];	/* the same before it was cut to size */
	int16_t line[ORDER];	/* the last line frequencies */
	int gain;
	bool fresh;		/* nothing was before */
	bool skipped;		/* there was nothing for it the last time */
	/* For the frames of one packet */
	int lag;
	bool voiced;
};

struct voice {
	struct ear ear[2];
	int khz, channels;
	int weight[2];
	float before[2][2];	/* the last two, of the middle and the side */
	float tail[2][TAPS];	/* for making 48 kHz */
	bool ready;
	float taps[3][6][TAPS];
};

/* 48 for each 8, 12 or 16 of what's there. What's missing between them comes
 * out of the TAPS around it. The format says how late this may be, so that the
 * high part from celt.c fits. */
static void
taps_make(struct voice *v)
{
	static const double late[3] = { 0.538, 0.692, 0.706 };
	static const int khz[3] = { 8, 12, 16 };
	double x, w, sum, half;
	int i, j, k, up;

	for (i = 0; i < 3; i++) {
		up = 48 / khz[i];
		half = late[i] * khz[i];
		for (j = 0; j < up; j++) {
			sum = 0;
			for (k = 0; k < TAPS; k++) {
				/* k is how long ago it was */
				x = k + (double)j / up - half;
				w = x / (half + 1);
				w = fabs(w) >= 1 ? 0 : cos(w * M_PI / 2);
				w *= fabs(x) < 1e-9 ? 1 : sin(M_PI * x) /
				    (M_PI * x);
				v->taps[i][j][k] = (float)w;
				sum += w;
			}
			for (k = 0; k < TAPS; k++)
				v->taps[i][j][k] /= (float)sum;
		}
	}
}

/* n in at khz; out is every second one */
static void
to_48(struct voice *v, int e, const float *in, int n, float *out)
{
	float all[TAPS + FRAME], s;
	int i, j, k, up = 48 / v->khz;
	const float (*taps)[TAPS] = (const float (*)[TAPS])v->taps[
	    v->khz == 8 ? 0 : v->khz == 12 ? 1 : 2];

	memcpy(all, v->tail[e], sizeof v->tail[e]);
	memcpy(all + TAPS, in, (size_t)n * sizeof *in);
	for (i = 0; i < n; i++)
		for (j = 0; j < up; j++, out += 2) {
			s = 0;
			for (k = 0; k < TAPS; k++)
				s += taps[j][k] * all[TAPS + i - k];
			*out = s;
		}
	memcpy(v->tail[e], all + n, sizeof v->tail[e]);
}

static void
ear_reset(struct ear *e)
{
	memset(e, 0, sizeof *e);
	e->fresh = true;
	e->gain = 10;
}

struct voice *
voice_new(void)
{
	struct voice *v = xcalloc(1, sizeof *v);

	taps_make(v);
	voice_reset(v);
	return v;
}

void
voice_free(struct voice *v)
{
	free(v);
}

void
voice_reset(struct voice *v)
{
	ear_reset(&v->ear[0]);
	ear_reset(&v->ear[1]);
	v->khz = 0;
	v->channels = 0;
	v->weight[0] = v->weight[1] = 0;
	memset(v->before, 0, sizeof v->before);
	memset(v->tail, 0, sizeof v->tail);
}

/* ---- What a frame says ---- */
static int
pick(struct range *r, const uint8_t *left)
{
	return range_pick(r, left, 8);
}

/* k pulses in 2 << size places: how many are in the first half, and so on */
static void
split(struct range *r, int size, int k, int32_t *out)
{
	int first;

	if (k == 0)
		return;
	first = pick(r, split_left[size][k - 1]);
	if (size == 0) {
		out[0] = first;
		out[1] = k - first;
		return;
	}
	split(r, size - 1, first, out);
	split(r, size - 1, k - first, out + (1 << size));
}

static void
pulses_read(struct range *r, struct said *s, int blocks)
{
	int level = pick(r, level_left[s->what == VOICED]);
	int i, j, k, m, many[20], low[20];
	const uint8_t *sign;
	uint8_t t[2] = { 0, 0 };
	int32_t *p;

	memset(s->pulses, 0, sizeof s->pulses);
	for (i = 0; i < blocks; i++) {
		low[i] = 0;
		many[i] = pick(r, pulses_left[level]);
		while (many[i] == 17) {
			low[i]++;
			many[i] = pick(r, pulses_left[low[i] < 10 ? 9 : 10]);
		}
	}
	for (i = 0; i < blocks; i++)
		split(r, 3, many[i], s->pulses + 16 * i);
	for (i = 0; i < blocks; i++)
		for (j = 0; low[i] && j < 16; j++) {
			t[0] = 120;
			p = &s->pulses[16 * i + j];
			for (k = 0; k < low[i]; k++)
				*p = *p * 2 + pick(r, t);
		}
	sign = sign_left[s->what * 2 + s->high];
	for (i = 0; i < blocks; i++) {
		m = many[i] < 6 ? many[i] : 6;
		t[0] = sign[m];
		for (j = 0; j < 16; j++)
			if (s->pulses[16 * i + j] && pick(r, t) == 0)
				s->pulses[16 * i + j] *= -1;
	}
}

/* first: the first of a packet, or none came just before it; alone: that its
 * lag can't follow from the last one's */
static void
said_read(struct range *r, struct ear *e, struct said *s, int khz, int subs,
    bool active, bool first, bool scaled)
{
	static const int scales[3] = { 15565, 12288, 8192 };
	static const uint8_t type[2][4] = { { 230, 0 }, { 232, 158, 10, 0 } };
	static const uint8_t eight[8] = { 224, 192, 160, 128, 96, 64, 32, 0 };
	static const uint8_t mix[5] = { 243, 221, 192, 181, 0 };
	static const uint8_t which[3] = { 179, 99, 0 };
	static const uint8_t scale[3] = { 128, 64, 0 };
	static const uint8_t four[4] = { 192, 128, 64, 0 };
	int wide = khz == 16, n = wide ? 16 : 10, i, k, v;
	int least = 2 * khz, most = 18 * khz, book;

	k = pick(r, type[active]) + (active ? 2 : 0);
	s->what = k >> 1;
	s->high = k & 1;
	for (i = 0; i < subs; i++)
		if (i == 0 && first) {
			k = pick(r, gain_left[s->what]) * 8;
			k += pick(r, eight);
			s->gain[0] = -1 - k;	/* not a change */
		} else
			s->gain[i] = pick(r, change_left);

	s->first = (uint8_t)pick(r, lsf1_left[wide * 2 + (s->what == VOICED)]);
	for (i = 0; i < n; i++) {
		v = pick(r, lsf2_left[wide][lsf2_which[wide][s->first][i]]) -
		    4;
		if (v == -4)
			v -= pick(r, lsfmore_left);
		else if (v == 4)
			v += pick(r, lsfmore_left);
		s->second[i] = (int8_t)v;
	}
	s->mix = subs == 4 ? pick(r, mix) : 4;

	s->scale = scales[0];
	if (s->what == VOICED) {
		k = 0;
		if (!first && e->voiced)
			k = pick(r, lagchange_left);
		if (k > 0)
			e->lag += k - 9;
		else {
			e->lag = pick(r, lag_left) * (khz / 2) + least;
			e->lag += pick(r, lagmore_left[khz == 8 ? 0 :
			    khz == 12 ? 1 : 2]);
		}
		book = (khz == 8 ? 0 : 2) + (subs == 4);
		k = pick(r, contour_left[book]);
		for (i = 0; i < subs; i++) {
			v = e->lag + contours[book][k][i];
			s->lag[i] = v < least ? least : v > most ? most : v;
		}
		s->filters = pick(r, which);
		for (i = 0; i < subs; i++)
			s->filter[i] = pick(r, filter_left[s->filters]);
		if (scaled)
			s->scale = scales[pick(r, scale)];
	}
	e->voiced = s->what == VOICED;
	s->seed = (uint32_t)pick(r, four);
	pulses_read(r, s, (khz * 5 * subs + 15) / 16);
}

/* ---- The filter, in whole numbers just like the one who wrote it had ---- */
static void
line_settle(int32_t *f, int n, const int16_t *gap)
{
	int32_t least, d, low, high, mid;
	int i, k, at, turn;

	for (turn = 0; turn < 20; turn++) {
		least = f[0] - gap[0];
		at = 0;
		for (i = 1; i <= n; i++) {
			d = (i < n ? f[i] : 32768) - f[i - 1] - gap[i];
			if (d < least) {
				least = d;
				at = i;
			}
		}
		if (least >= 0)
			return;
		if (at == 0)
			f[0] = gap[0];
		else if (at == n)
			f[n - 1] = 32768 - gap[n];
		else {
			low = high = gap[at] >> 1;
			for (k = 0; k < at; k++)
				low += gap[k];
			for (k = at + 1; k <= n; k++)
				high += gap[k];
			high = 32768 - high;
			mid = (f[at - 1] + f[at] + 1) >> 1;
			mid = mid > high ? high : mid;
			mid = mid < low ? low : mid;
			f[at - 1] = mid - (gap[at] >> 1);
			f[at] = f[at - 1] + gap[at];
		}
	}
	for (i = 1; i < n; i++) {
		d = f[i];
		for (k = i; k > 0 && f[k - 1] > d; k--)
			f[k] = f[k - 1];
		f[k] = d;
	}
	for (i = 0; i < n; i++) {
		low = (i ? f[i - 1] : 0) + gap[i];
		low = low > 32767 ? 32767 : low;
		if (f[i] < low)
			f[i] = low;
	}
	for (i = n - 1; i >= 0; i--) {
		high = (i < n - 1 ? f[i + 1] : 32768) - gap[i + 1];
		if (f[i] > high)
			f[i] = high;
	}
}

static void
line_make(const struct said *s, int wide, int16_t *line)
{
	const uint8_t *book = lsf_book[wide][s->first];
	int n = wide ? 16 : 10, step = wide ? 9830 : 11796, i, k, v, w, near;
	int32_t rest[ORDER], f[ORDER], square, y;

	for (i = n - 1; i >= 0; i--) {
		v = s->second[i];
		v = v * 1024 - (v > 0 ? 102 : v < 0 ? -102 : 0);
		rest[i] = (int32_t)(((int64_t)v * step) >> 16);
		if (i < n - 1) {
			w = lsf_weight[wide][lsf_pick[wide][s->first] >> i &
			    1][i];
			rest[i] += (rest[i + 1] * w) >> 8;
		}
	}
	for (i = 0; i < n; i++) {
		near = book[i] - (i ? book[i - 1] : 0);
		square = 1024 / near;
		near = (i < n - 1 ? book[i + 1] : 256) - book[i];
		square = (square + 1024 / near) * 65536;
		k = length((uint32_t)square);
		y = (k & 1 ? 32768 : 46214) >> ((32 - k) >> 1);
		y += (213 * (square >> (k - 8) & 127) * y) >> 16;
		v = book[i] * 128 + rest[i] * 16384 / y;
		f[i] = v < 0 ? 0 : v > 32767 ? 32767 : v;
	}
	line_settle(f, n, lsf_gap[wide]);
	for (i = 0; i < n; i++)
		line[i] = (int16_t)f[i];
}

/* Every number in it gets smaller, the later the more. */
static void
filter_calm(int32_t *a, int n, int32_t by)
{
	int64_t now = by;
	int i;

	for (i = 0; i < n; i++) {
		a[i] = (int32_t)((a[i] * now) >> 16);
		now = (by * now + 32768) >> 16;
	}
}

/* Will it stay in bounds whatever goes through? */
static bool
filter_holds(const int32_t *a, int n)
{
	int32_t now[ORDER], next[ORDER], inverse, error;
	int64_t gain = 1 << 30, part, whole, t, much;
	int i, k, b;

	for (i = 0, k = 0; i < n; i++) {
		k += a[i];
		now[i] = a[i] * 4096;
	}
	if (k > 4096)
		return false;
	for (k = n - 1; ; k--) {
		if (now[k] > 16773022 || now[k] < -16773022)
			return false;
		part = -(int64_t)now[k] * 128;
		whole = (1 << 30) - ((part * part) >> 32);
		gain = ((gain * whole) >> 32) * 4;
		if (gain < 107374)
			return false;
		if (k == 0)
			return true;
		b = length((uint32_t)whole);
		inverse = (int32_t)(((1 << 29) - 1) / (whole >> (b - 15)));
		error = (int32_t)((1 << 29) - (((whole << (31 - b)) *
		    inverse) >> 16));
		much = ((int64_t)inverse << 16) +
		    (((int64_t)error * inverse) >> 13);
		for (i = 0; i < k; i++) {
			t = now[i] - ((now[k - i - 1] * part + (1 << 30)) >>
			    31);
			t = t > INT32_MAX ? INT32_MAX : t < INT32_MIN ?
			    INT32_MIN : t;
			t = (t * much + ((int64_t)1 << (b - 1))) >> b;
			if (t > INT32_MAX || t < INT32_MIN)
				return false;
			next[i] = (int32_t)t;
		}
		memcpy(now, next, sizeof now);
	}
}

static void
filter_make(const int16_t *line, int wide, float *out)
{
	int n = wide ? 16 : 10, half = n / 2, i, j, k, at, turn;
	int32_t c[ORDER], a[ORDER], small[ORDER], most;
	int64_t p[2][ORDER / 2 + 2], up, down;

	for (i = 0; i < n; i++) {
		k = line[i] >> 8;
		c[lsf_order[wide][i]] = (cosines[k] * 256 +
		    (cosines[k + 1] - cosines[k]) * (line[i] & 255) + 4) >> 3;
	}
	for (i = 0; i < 2; i++) {
		p[i][0] = 65536;
		p[i][1] = -c[i];
		for (k = 1; k < half; k++) {
			/* It's the same from both ends. */
			p[i][k + 1] = p[i][k - 1] * 2 -
			    ((c[2 * k + i] * p[i][k] + 32768) >> 16);
			for (j = k; j > 1; j--)
				p[i][j] += p[i][j - 2] - ((c[2 * k + i] *
				    p[i][j - 1] + 32768) >> 16);
			p[i][1] -= c[2 * k + i];
		}
	}
	for (k = 0; k < half; k++) {
		up = p[0][k + 1] + p[0][k];
		down = p[1][k + 1] - p[1][k];
		a[k] = (int32_t)(-down - up);
		a[n - k - 1] = (int32_t)(down - up);
	}
	for (turn = 0; turn < 10; turn++) {
		most = -1;
		at = 0;
		for (k = 0; k < n; k++)
			if (abs(a[k]) > most) {
				most = abs(a[k]);
				at = k;
			}
		most = (int32_t)(((int64_t)most + 16) >> 5);
		most = most > 163838 ? 163838 : most;
		if (most <= 32767)
			break;
		filter_calm(a, n, 65470 - ((most - 32767) << 14) /
		    ((most * (at + 1)) >> 2));
	}
	if (turn == 10)
		for (k = 0; k < n; k++) {
			most = (a[k] + 16) >> 5;
			most = most > 32767 ? 32767 : most < -32768 ? -32768 :
			    most;
			a[k] = most * 32;
		}
	for (turn = 0; turn < 16; turn++) {
		for (k = 0; k < n; k++)
			small[k] = (a[k] + 16) >> 5;
		if (filter_holds(small, n))
			break;
		filter_calm(a, n, 65536 - (2 << turn));
	}
	for (k = 0; k < n; k++)
		out[k] = (float)(turn < 16 ? small[k] : 0) / 4096;
}

/* ---- The sound of it ---- */
static float
gain_of(int gain)
{
	int v = ((0x1D1C71 * gain) >> 16) + 2090, i = v >> 7, f = v & 127;

	return (float)((1 << i) + (((-174 * f * (128 - f)) >> 16) + f) *
	    ((1 << i) >> 7)) / 65536;
}

static float
within_one(float x)
{
	return x < -1 ? -1 : x > 1 ? 1 : x;
}

static void
ear_sound(struct ear *e, const struct said *s, int khz, int subs, float *out)
{
	static const int offsets[3][2] = { { 25, 60 }, { 25, 60 }, { 8, 25 } };
	int wide = khz == 16, n = wide ? 16 : 10, len = 5 * khz;
	int i, j, k, sub, end, lag, all = len * subs;
	int16_t line[ORDER], half[ORDER];
	float filter[2][ORDER], heard[PAST + FRAME], loose[ORDER + FRAME];
	float rest[PAST + FRAME], noise[FRAME], gain, by, x;
	const float *a;
	const int8_t *f;
	uint32_t seed = s->seed;
	int32_t v;

	line_make(s, wide, line);
	filter_make(line, wide, filter[1]);
	k = e->fresh ? 4 : s->mix;
	if (k < 4) {
		for (i = 0; i < n; i++)
			half[i] = (int16_t)(e->line[i] +
			    ((k * (line[i] - e->line[i])) >> 2));
		filter_make(half, wide, filter[0]);
	}
	memcpy(e->line, line, sizeof line);

	for (i = 0; i < all; i++) {
		v = s->pulses[i];
		j = v * 256 - (v > 0 ? 20 : v < 0 ? -20 : 0) +
		    offsets[s->what][s->high];
		seed = 196314165u * seed + 907633515u;
		noise[i] = (float)(seed >> 31 ? -j : j) / 8388608;
		seed += (uint32_t)v;
	}

	memcpy(heard, e->past, sizeof e->past);
	memcpy(loose, e->loose, sizeof e->loose);
	for (sub = 0; sub < subs; sub++) {
		if (s->gain[sub] < 0) {
			v = -1 - s->gain[sub];
			if (!e->fresh && v < e->gain - 16)
				v = e->gain - 16;
			e->gain = v;
		} else {
			v = s->gain[sub];
			j = 2 * v - 16;
			v += e->gain - 4;
			v = v > j ? v : j;
			e->gain = v < 0 ? 0 : v > 63 ? 63 : v;
		}
		gain = gain_of(e->gain);
		a = filter[k == 4 || sub >= 2];
		j = sub * len;
		if (s->what == VOICED) {
			lag = s->lag[sub];
			end = j;
			by = 1 / gain;
			if (sub >= 2 && k < 4)
				end -= (sub - 2) * len;
			else {
				end -= sub * len;
				by *= (float)s->scale / 16384;
			}
			for (i = j - lag - 2; i < end; i++) {
				const float *p = heard + PAST + i;

				x = p[0];
				for (v = 0; v < n; v++)
					x -= p[-v - 1] * a[v];
				rest[PAST + i] = within_one(x) * by;
			}
			for (; i < j; i++) {
				const float *p = loose + ORDER + i;

				x = p[0];
				for (v = 0; v < n; v++)
					x -= p[-v - 1] * a[v];
				rest[PAST + i] = x / gain;
			}
			f = filters[s->filters][s->filter[sub]];
			for (i = j; i < j + len; i++) {
				const float *p = rest + PAST + i - lag;

				rest[PAST + i] = noise[i] + (p[2] * f[0] +
				    p[1] * f[1] + p[0] * f[2] + p[-1] * f[3] +
				    p[-2] * f[4]) / 128;
			}
		}
		for (i = j; i < j + len; i++) {
			float *p = loose + ORDER + i;

			x = gain * (s->what == VOICED ? rest[PAST + i] :
			    noise[i]);
			for (v = 0; v < n; v++)
				x += p[-v - 1] * a[v];
			p[0] = x;
			heard[PAST + i] = within_one(x);
		}
	}
	memcpy(out, heard + PAST, (size_t)all * sizeof *out);
	memcpy(e->past, heard + all, sizeof e->past);
	memcpy(e->loose, loose + all, sizeof e->loose);
	e->fresh = false;
}

/* ---- Both ears ---- */
static void
weights_read(struct range *r, int *w)
{
	int n = range_pick(r, weight_left[0], 8), i, part[2][2], at[2], v[2];

	for (i = 0; i < 2; i++) {
		part[i][0] = pick(r, weight_left[1]);
		part[i][1] = pick(r, weight_left[2]);
	}
	at[0] = part[0][0] + 3 * (n / 5);
	at[1] = part[1][0] + 3 * (n % 5);
	for (i = 0; i < 2; i++)
		v[i] = weights[at[i]] + (((weights[at[i] + 1] -
		    weights[at[i]]) * 6554) >> 16) * (2 * part[i][1] + 1);
	w[0] = v[0] - v[1];
	w[1] = v[1];
}

static void
both_ears(struct voice *v, float (*in)[2 + FRAME], int n, const int *w,
    float (*out)[FRAME])
{
	int i, k, turn = 8 * v->khz;
	float w0, w1, p, mid, side;

	for (i = 0; i < n; i++) {
		const float *m = in[0] + i;

		k = i < turn ? i : turn;
		w0 = ((float)v->weight[0] + (float)(k * (w[0] -
		    v->weight[0])) / (float)turn) / 8192;
		w1 = ((float)v->weight[1] + (float)(k * (w[1] -
		    v->weight[1])) / (float)turn) / 8192;
		p = (m[0] + 2 * m[1] + m[2]) / 4;
		mid = m[1];
		side = in[1][i + 1];
		out[0][i] = within_one((1 + w1) * mid + side + w0 * p);
		out[1][i] = within_one((1 - w1) * mid - side - w0 * p);
	}
	v->weight[0] = w[0];
	v->weight[1] = w[1];
}

/* Another speed, or a second ear all of a sudden */
static void
voice_fit(struct voice *v, int khz, int channels)
{
	if (khz != v->khz) {
		ear_reset(&v->ear[0]);
		ear_reset(&v->ear[1]);
		memset(v->before, 0, sizeof v->before);
		memset(v->tail, 0, sizeof v->tail);
		v->khz = khz;
	}
	if (channels == 2 && v->channels != 2) {
		ear_reset(&v->ear[1]);
		v->weight[0] = v->weight[1] = 0;
		v->before[1][0] = v->before[1][1] = 0;
	}
	v->channels = channels;
}

static void
voice_out(struct voice *v, float (*in)[2 + FRAME], int n, const int *w,
    float *out)
{
	float ears[2][FRAME];
	int c;

	for (c = 0; c < 2; c++)
		memcpy(in[c], v->before[c], sizeof v->before[c]);
	if (v->channels == 2)
		both_ears(v, in, n, w, ears);
	else {
		memcpy(ears[0], in[0] + 1, (size_t)n * sizeof(float));
		memcpy(ears[1], in[0] + 1, (size_t)n * sizeof(float));
	}
	for (c = 0; c < 2; c++) {
		memcpy(v->before[c], in[c] + n, sizeof v->before[c]);
		to_48(v, c, ears[c], n, out + c);
	}
}

void
voice_quiet(struct voice *v, int ms, float *out)
{
	float in[2][2 + FRAME];
	int step;

	if (v->khz == 0) {
		memset(out, 0, (size_t)ms * 96 * sizeof *out);
		return;
	}
	for (; ms > 0; ms -= step, out += 96 * step) {
		step = ms > 20 ? 20 : ms;
		memset(in, 0, sizeof in);
		voice_out(v, in, step * v->khz, v->weight, out);
	}
}

void
voice_read(struct voice *v, struct range *r, int khz, int channels, int ms,
    float *out)
{
	int frames = ms <= 20 ? 1 : ms / 20, subs = ms == 10 ? 2 : 4;
	int i, c, n = subs * 5 * khz, w[2];
	bool active[2][3], spare[2], again[2][3], only, came[2];
	float in[2][2 + FRAME];
	struct said s;

	voice_fit(v, khz, channels);
	memset(active, 0, sizeof active);
	memset(again, 0, sizeof again);
	memset(spare, 0, sizeof spare);
	for (c = 0; c < channels; c++) {
		for (i = 0; i < frames; i++)
			active[c][i] = range_rare(r, 1);
		spare[c] = range_rare(r, 1);
	}
	for (c = 0; c < channels; c++)
		if (spare[c] && frames > 1) {
			int bits = pick(r, lbrr_left[frames - 2]) + 1;

			for (i = 0; i < frames; i++)
				again[c][i] = bits >> i & 1;
		} else
			again[c][0] = spare[c];

	/* The frames before these once more, in case they were lost: they
	 * weren't. */
	for (i = 0; i < frames; i++)
		for (c = 0; c < channels; c++) {
			if (!again[c][i])
				continue;
			if (c == 0 && channels == 2) {
				static const uint8_t t[2] = { 64, 0 };

				weights_read(r, w);
				if (!again[1][i])
					pick(r, t);
			}
			said_read(r, &v->ear[c], &s, khz, subs, true,
			    i == 0 || !again[c][i - 1],
			    i == 0 || !again[c][i - 1]);
		}

	came[0] = came[1] = true;
	for (i = 0; i < frames; i++, out += 96 * (ms / frames)) {
		only = false;
		w[0] = w[1] = 0;
		if (channels == 2) {
			static const uint8_t t[2] = { 64, 0 };

			weights_read(r, w);
			if (!active[1][i])
				only = pick(r, t);
		}
		for (c = 0; c < 2; c++) {
			if (c >= channels || (c == 1 && only)) {
				memset(in[c], 0, sizeof in[c]);
				came[c] = false;
				v->ear[c].skipped = true;
				continue;
			}
			if (v->ear[c].skipped)
				ear_reset(&v->ear[c]);
			said_read(r, &v->ear[c], &s, khz, subs, active[c][i],
			    i == 0 || !came[c], i == 0);
			ear_sound(&v->ear[c], &s, khz, subs, in[c] + 2);
			came[c] = true;
		}
		voice_out(v, in, n, w, out);
	}
}
