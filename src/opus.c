/* SPDX-License-Identifier: 0BSD */
/* Opus, written from the text of RFC 6716, RFC 8251 and RFC 7845: what's in a
 * packet, and how the part for voices (silk.c) and the rest (celt.c) go
 * together. */
#include "opus.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sound.h"

#define FRAMES 48
#define LONGEST 5760		/* 120 ms at 48 kHz */

/* ---- Numbers as shares of a range ---- */
static void
range_fill(struct range *r)
{
	unsigned v;

	while (r->range <= 1u << 23) {
		r->bits += 8;
		r->range <<= 8;
		v = r->rest;
		r->rest = r->at < r->n ? r->p[r->at] : 0;
		r->at++;
		v = (v << 7 | r->rest >> 1) & 255;
		r->value = ((r->value << 8) + (255 - v)) & 0x7fffffff;
	}
}

void
range_new(struct range *r, const uint8_t *p, size_t n)
{
	memset(r, 0, sizeof *r);
	r->p = p;
	r->n = n;
	r->rest = n ? p[0] : 0;
	r->at = 1;
	r->range = 128;
	r->value = 127 - (r->rest >> 1);
	r->bits = 9;
	range_fill(r);
}

uint32_t
range_see(struct range *r, uint32_t all)
{
	uint32_t v;

	r->step = r->range / all;
	v = r->value / r->step + 1;
	return all - (v < all ? v : all);
}

void
range_took(struct range *r, uint32_t low, uint32_t high, uint32_t all)
{
	uint32_t above = r->step * (all - high);

	r->value -= above;
	r->range = low > 0 ? r->step * (high - low) : r->range - above;
	range_fill(r);
}

int
range_pick(struct range *r, const uint8_t *left, int of)
{
	uint32_t step = r->range >> of, above, below = r->range;
	int k = 0;

	while ((above = step * left[k]) > r->value) {
		below = above;
		k++;
	}
	r->value -= above;
	r->range = below - above;
	range_fill(r);
	return k;
}

bool
range_rare(struct range *r, int of)
{
	uint32_t part = r->range >> of;
	bool yes = r->value < part;

	if (yes)
		r->range = part;
	else {
		r->value -= part;
		r->range -= part;
	}
	range_fill(r);
	return yes;
}

uint32_t
range_bits(struct range *r, int n)
{
	uint32_t v = 0;
	size_t byte;
	int i;

	for (i = 0; i < n; i++, r->back++) {
		byte = r->back >> 3;
		if (byte < r->n)
			v |= (uint32_t)(r->p[r->n - 1 - byte] >>
			    (r->back & 7) & 1) << i;
	}
	r->bits += n;
	return v;
}

uint32_t
range_even(struct range *r, uint32_t many)
{
	uint32_t v, all;
	int more = length(many - 1) - 8;

	if (many < 2)
		return 0;
	if (more <= 0) {
		v = range_see(r, many);
		range_took(r, v, v + 1, many);
		return v;
	}
	all = ((many - 1) >> more) + 1;
	v = range_see(r, all);
	range_took(r, v, v + 1, all);
	v = v << more | range_bits(r, more);
	if (v >= many) {
		r->broken = true;
		v = many - 1;
	}
	return v;
}

int
range_used(const struct range *r)
{
	return r->bits - length(r->range);
}

int
range_used8(const struct range *r)
{
	int n = length(r->range), i;
	uint32_t v = r->range >> (n - 16);

	for (i = 0; i < 3; i++) {
		v = (v * v) >> 15;
		n = 2 * n + (int)(v >> 16);
		v >>= v >> 16;
	}
	return r->bits * 8 - n;
}

/* ---- One stream, for one ear or two ---- */
enum { NOTHING, VOICE, BOTH, TUNE };

struct stream {
	struct voice *voice;
	struct tune *tune;
	int mode;		/* of the last one */
	bool bridged;		/* it ended with the start of the next */
};

struct opus {
	int streams, pairs, channels;
	uint8_t from[SOUND_CHANNELS], place[SOUND_CHANNELS];
	float gain;
	struct stream *s;
	float *heard;		/* of one stream, for two ears */
};

/* From one to the other in 2.5 ms */
static void
blend(const float *from, const float *to, float *out)
{
	int i;
	float w;

	for (i = 0; i < 240; i++) {
		w = tune_window[i / 2] * tune_window[i / 2];
		out[i] = from[i] * (1 - w) + to[i] * w;
	}
}

/* When it goes from a voice to a tune or back, there's a bit of tune in the
 * voice's last or first frame, so that there's no gap. */
static void
frame_read(struct stream *s, const uint8_t *p, size_t n, int kind,
    int channels, float *out)
{
	static const uint8_t ends[5] = { 13, 17, 17, 19, 21 };
	static const float none[240];
	int mode = kind < 12 ? VOICE : kind < 16 ? BOTH : TUNE;
	int band = kind < 12 ? kind / 4 : kind < 16 ? 3 + (kind - 12) / 2 :
	    kind < 20 ? 0 : 2 + (kind - 20) / 4;
	int ms, len = opus_long((const uint8_t[]){ (uint8_t)(kind << 3) }, 1);
	bool bridge = false, front = false;
	size_t more = 0;
	struct range r, r2;
	float part[480];

	memset(out, 0, (size_t)len * 2 * sizeof *out);
	ms = len / 48;
	if (n <= 1) {
		/* Nothing came, or there's nothing to hear. */
		if (s->mode == VOICE || s->mode == BOTH)
			voice_quiet(s->voice, ms, out);
		if (s->mode == TUNE || s->mode == BOTH)
			tune_read(s->tune, NULL, channels, 0, 21,
			    len > 960 ? 960 : len, out);
		return;
	}
	range_new(&r, p, n);
	if (mode != TUNE) {
		if (s->mode == TUNE)
			voice_reset(s->voice);
		voice_read(s->voice, &r, kind < 4 ? 8 : kind < 8 ? 12 : 16,
		    channels, ms, out);
		if ((size_t)range_used(&r) + (mode == BOTH ? 37 : 17) <=
		    n * 8) {
			bridge = mode == VOICE || range_rare(&r, 12);
			if (bridge) {
				front = range_rare(&r, 1);
				more = mode == BOTH ? range_even(&r, 256) + 2 :
				    n - (size_t)(range_used(&r) + 7) / 8;
				if (more > n || (n - more) * 8 <
				    (size_t)range_used(&r))
					bridge = false;
				else {
					n -= more;
					r.n = n;
				}
			}
		}
	}
	memset(part, 0, sizeof part);
	if (bridge)
		range_new(&r2, p + n, more);
	if (bridge && front)
		tune_read(s->tune, &r2, channels, 0, ends[band], 240, part);
	if (mode != VOICE) {
		if (mode != s->mode && s->mode != NOTHING && !s->bridged)
			tune_reset(s->tune);
		tune_read(s->tune, &r, channels, mode == BOTH ? 17 : 0,
		    ends[band], len, out);
	} else if (s->mode == BOTH && !(bridge && front && s->bridged))
		/* What's still in it */
		tune_read(s->tune, NULL, channels, 0, 21, 120, out);
	if (bridge && !front) {
		tune_reset(s->tune);
		tune_read(s->tune, &r2, channels, 0, ends[band], 240, part);
		blend(out + 2 * len - 240, part + 240, out + 2 * len - 240);
	} else if (bridge) {
		memcpy(out, part, 240 * sizeof *out);
		blend(part + 240, out + 240, out + 240);
	} else if (s->mode != NOTHING && !s->bridged &&
	    (s->mode == TUNE) != (mode == TUNE))
		blend(none, out, out);
	s->mode = mode;
	s->bridged = bridge && !front;
}

int
opus_long(const uint8_t *p, size_t n)
{
	static const uint16_t voice[4] = { 480, 960, 1920, 2880 };
	int kind, one, many;

	if (n == 0)
		return 0;
	kind = p[0] >> 3;
	one = kind < 12 ? voice[kind & 3] : kind < 16 ? 480 << (kind & 1) :
	    120 << (kind & 3);
	many = (p[0] & 3) == 0 ? 1 : (p[0] & 3) < 3 ? 2 :
	    n < 2 ? 0 : p[1] & 63;
	return one * many > LONGEST ? 0 : one * many;
}

/* The length of a frame. How long that was, or 0. */
static size_t
size_read(const uint8_t *p, size_t n, size_t *v)
{
	if (n < 1 || (p[0] >= 252 && n < 2))
		return 0;
	*v = p[0];
	if (p[0] < 252)
		return 1;
	*v += p[1] * 4u;
	return 2;
}

/* A packet of one stream; if it's not the last it says how long it is. How
 * long that was, or 0 if it's broken. */
static size_t
packet_read(struct stream *s, const uint8_t *p, size_t n, bool last,
    float *out, int *len)
{
	size_t sizes[FRAMES], at = 1, fill = 0, sum = 0, k, one;
	int many, i, each;
	bool same = true;

	*len = opus_long(p, n);
	if (*len == 0)
		return 0;
	switch (p[0] & 3) {
	case 0:
		many = 1;
		break;
	case 1:
		many = 2;
		break;
	case 2:
		many = 2;
		same = false;
		break;
	default:
		many = p[1] & 63;
		same = !(p[1] & 128);
		at = 2;
		if (p[1] & 64)
			do {
				if (at >= n)
					return 0;
				fill += p[at] == 255 ? 254 : p[at];
			} while (p[at++] == 255);
	}
	if (fill > n - at)
		return 0;
	n -= fill;
	for (i = 0; !same && i < many - 1; i++) {
		if ((k = size_read(p + at, n - at, &sizes[i])) == 0)
			return 0;
		at += k;
		sum += sizes[i];
	}
	if (!last) {
		if ((k = size_read(p + at, n - at, &one)) == 0)
			return 0;
		at += k;
	} else if (same) {
		if ((n - at) % (size_t)many)
			return 0;
		one = (n - at) / (size_t)many;
	} else {
		if (sum > n - at)
			return 0;
		one = n - at - sum;
	}
	if (same)
		for (i = 0; i < many - 1; i++) {
			sizes[i] = one;
			sum += one;
		}
	sizes[many - 1] = one;
	if (one > 1275 || sum + one > n - at)
		return 0;
	each = *len / many;
	for (i = 0; i < many; i++, out += 2 * each) {
		frame_read(s, p + at, sizes[i], p[0] >> 3, p[0] & 4 ? 2 : 1,
		    out);
		at += sizes[i];
	}
	return at + fill;
}

int
opus_read(struct sound *s, const uint8_t *p, size_t n)
{
	struct opus *o = s->own;
	float *out = NULL;
	int i, c, k, len, all = 0;
	size_t used;

	for (i = 0; i < o->streams; i++) {
		used = packet_read(&o->s[i], p, n, i == o->streams - 1,
		    o->heard, &len);
		if (used == 0 || (i > 0 && len != all))
			return -1;
		if (i == 0) {
			all = len;
			out = sound_room(s, all);
			memset(out, 0, (size_t)(all * o->channels) *
			    sizeof *out);
		}
		p += used;
		n -= used;
		for (c = 0; c < o->channels; c++) {
			k = o->from[c] - (i < o->pairs ? 2 * i :
			    o->pairs + i);
			if (k < 0 || k > (i < o->pairs))
				continue;
			for (len = 0; len < all; len++)
				out[len * o->channels + o->place[c]] =
				    o->gain * o->heard[2 * len + k];
		}
	}
	return all;
}

void
opus_reset(void *own)
{
	struct opus *o = own;
	int i;

	for (i = 0; i < o->streams; i++) {
		voice_reset(o->s[i].voice);
		tune_reset(o->s[i].tune);
		o->s[i].mode = NOTHING;
		o->s[i].bridged = false;
	}
}

void
opus_free(void *own)
{
	struct opus *o = own;
	int i;

	if (o == NULL)
		return;
	for (i = 0; i < o->streams; i++) {
		voice_free(o->s[i].voice);
		tune_free(o->s[i].tune);
	}
	free(o->s);
	free(o->heard);
	free(o);
}

/* The head of RFC 7845; without one it's plain. */
void *
opus_new(struct sound *s, const uint8_t *h, size_t n)
{
	struct opus *o;
	int i, channels = s->channels, streams = 1, pairs = channels == 2;
	int gain = 0, order = 0;
	uint8_t from[SOUND_CHANNELS] = { 0, 1 };

	if (n >= 19 && memcmp(h, "OpusHead", 8) == 0) {
		channels = h[9];
		s->skip = h[10] | h[11] << 8;
		gain = (int16_t)(h[16] | h[17] << 8);
		pairs = channels == 2;
		order = h[18];
		if (order != 0) {
			if (n < 21 + (size_t)channels ||
			    channels > SOUND_CHANNELS)
				return NULL;
			streams = h[19];
			pairs = h[20];
			memcpy(from, h + 21, (size_t)channels);
		} else if (channels > 2)
			return NULL;
	}
	if (channels < 1 || channels > (n ? SOUND_CHANNELS : 2) ||
	    streams < 1 || streams > SOUND_CHANNELS || pairs > streams)
		return NULL;
	s->channels = channels;
	s->rate = 48000;
	o = xcalloc(1, sizeof *o);
	o->channels = channels;
	o->streams = streams;
	o->pairs = pairs;
	o->gain = powf(10, (float)gain / 5120);
	memcpy(o->from, from, sizeof from);
	for (i = 0; i < channels; i++)
		o->place[i] = order == 1 ? sound_places[channels][i] :
		    (uint8_t)i;
	o->s = xcalloc((size_t)streams, sizeof *o->s);
	o->heard = xcalloc(LONGEST * 2, sizeof *o->heard);
	for (i = 0; i < streams; i++) {
		o->s[i].voice = voice_new();
		o->s[i].tune = tune_new();
	}
	return o;
}
