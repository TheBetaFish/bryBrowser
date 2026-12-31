/* SPDX-License-Identifier: 0BSD */
/* FLAC, sound that lost nothing. Written from the text of RFC 9639. */
#include "sound.h"

#include <stdlib.h>

#define LONGEST 65535

struct flac {
	int bits;
	int64_t *side[SOUND_CHANNELS];
};

/* ---- The head of a frame ---- */

static uint8_t
sum8(const uint8_t *p, int n)
{
	uint8_t c = 0;
	int k;

	while (n-- > 0)
		for (c ^= *p++, k = 0; k < 8; k++)
			c = (uint8_t)(c << 1 ^ (c & 128 ? 7 : 0));
	return c;
}

uint16_t
flac_sum(uint16_t c, const uint8_t *p, size_t n)
{
	static uint16_t table[256];
	int i, k;

	if (table[1] == 0)
		for (i = 255; i >= 0; i--) {
			unsigned v = (unsigned)i << 8;

			for (k = 0; k < 8; k++)
				v = v << 1 ^ (v & 0x8000 ? 0x8005 : 0);
			table[i] = (uint16_t)v;
		}
	while (n-- > 0)
		c = (uint16_t)(c << 8 ^ table[c >> 8 ^ *p++]);
	return c;
}

struct top {
	int len, rate, channels, bits, way;	/* 0 for rate and bits: as the
						 * file says */
	uint64_t first;
	bool counts;		/* first is of samples */
	int size;		/* of this head, in bytes */
};

static bool
top_read(const uint8_t *p, size_t n, struct top *t)
{
	static const int rates[12] = { 0, 88200, 176400, 192000, 8000, 16000,
	    22050, 24000, 32000, 44100, 48000, 96000 };
	static const int bits[8] = { 0, 8, 12, -1, 16, 20, 24, 32 };
	struct bits b = bits_new(p, n);
	int len, rate, way, more;
	uint32_t v;

	if (n < 6 || p[0] != 0xff || (p[1] & 0xfe) != 0xf8)
		return false;
	t->counts = p[1] & 1;
	bits_skip(&b, 16);
	len = (int)bits_get(&b, 4);
	rate = (int)bits_get(&b, 4);
	way = (int)bits_get(&b, 4);
	t->bits = bits[bits_get(&b, 3)];
	if (bits_get(&b, 1) != 0 || len == 0 || rate == 15 || way > 10 ||
	    t->bits < 0)
		return false;
	t->channels = way < 8 ? way + 1 : 2;
	t->way = way < 8 ? 0 : way;
	/* The number is written like a letter in UTF-8, but up to 36 bits. */
	v = bits_get(&b, 8);
	for (more = 0; v & 128 >> more; more++)
		;
	if (more == 1 || more > 7)
		return false;
	t->first = more == 0 ? v : v & (127u >> more);
	while (--more > 0) {
		v = bits_get(&b, 8);
		if (v >> 6 != 2)
			return false;
		t->first = t->first << 6 | (v & 63);
	}
	t->len = len == 1 ? 192 : len < 6 ? 144 << len : len == 6 ?
	    (int)bits_get(&b, 8) + 1 : len == 7 ? (int)bits_get(&b, 16) + 1 :
	    1 << len;
	t->rate = rate < 12 ? rates[rate] : rate == 12 ?
	    (int)bits_get(&b, 8) * 1000 : rate == 13 ? (int)bits_get(&b, 16) :
	    (int)bits_get(&b, 16) * 10;
	t->size = (int)(b.at / 8);
	return t->len <= LONGEST && bits_get(&b, 8) == sum8(p, t->size++) &&
	    !b.over;
}

int
flac_head(const uint8_t *p, size_t n, int *len, uint64_t *first, bool *counts)
{
	struct top t;

	if (!top_read(p, n, &t))
		return 0;
	*len = t.len;
	*first = t.first;
	*counts = t.counts;
	return t.size;
}

/* ---- What's in it ---- */

/* How much each sample differs from what was expected */
static bool
rest_read(struct bits *b, int64_t *to, int len, int order)
{
	int way = (int)bits_get(b, 2), wide = way == 0 ? 4 : 5, parts, i, at,
	    end;

	if (way > 1)
		return false;
	parts = (int)bits_get(b, 4);
	if ((len & ((1 << parts) - 1)) != 0 || len >> parts < order)
		return false;
	for (i = 0, at = order; i < 1 << parts; i++) {
		int k = (int)bits_get(b, wide);

		end = (i + 1) * (len >> parts);
		if (k == (1 << wide) - 1) {
			k = (int)bits_get(b, 5);
			for (; at < end; at++)
				to[at] = bits_signed(b, k);
			continue;
		}
		for (; at < end; at++) {
			uint32_t v = bits_see(b), high = 0;

			while (v == 0 && !b->over) {
				bits_skip(b, 32);
				high += 32;
				v = bits_see(b);
			}
			if (b->over)
				return false;
			high += (uint32_t)__builtin_clz(v);
			bits_skip(b, (size_t)__builtin_clz(v) + 1);
			v = high << k | bits_get(b, k);
			to[at] = (int64_t)(v >> 1) ^ -(int64_t)(v & 1);
		}
	}
	return !b->over;
}

static bool
channel_read(struct bits *b, int64_t *to, int len, int bits)
{
	static const int8_t fixed[5][4] = { { 0 }, { 1 }, { 2, -1 }, { 3, -3,
	    1 }, { 4, -6, 4, -1 } };
	int32_t by[32];
	int kind, order, lost = 0, i, k, wide, down = 0;
	int64_t v;

	if (bits_get(b, 1) != 0)
		return false;
	kind = (int)bits_get(b, 6);
	if (bits_get(b, 1)) {
		for (lost = 1; bits_get(b, 1) == 0 && !b->over; lost++)
			;
		if (lost >= bits)
			return false;
		bits -= lost;
	}
	/* The difference of two channels with 32 bits has 33. */
#define SAMPLE (bits <= 32 ? bits_signed(b, bits) : (v = -(int64_t) \
    bits_get(b, 1), (int64_t)((uint64_t)v << 32 | bits_get(b, 32))))
	if (kind == 0) {
		v = SAMPLE;
		for (i = 0; i < len; i++)
			to[i] = v;
	} else if (kind == 1) {
		for (i = 0; i < len; i++)
			to[i] = SAMPLE;
	} else if ((kind >= 8 && kind <= 12) || kind >= 32) {
		order = kind >= 32 ? kind - 31 : kind - 8;
		if (order > len)
			return false;
		for (i = 0; i < order; i++)
			to[i] = SAMPLE;
		if (kind >= 32) {
			wide = (int)bits_get(b, 4) + 1;
			down = bits_signed(b, 5);
			if (wide == 16 || down < 0)
				return false;
			for (i = 0; i < order; i++)
				by[i] = bits_signed(b, wide);
		} else
			for (i = 0; i < order; i++)
				by[i] = fixed[order][i];
		if (!rest_read(b, to, len, order))
			return false;
		for (i = order; i < len; i++) {
			uint64_t sum = 0;

			for (k = 0; k < order; k++)
				sum += (uint64_t)by[k] * (uint64_t)to[i - 1 -
				    k];
			to[i] = (int64_t)((uint64_t)to[i] + (uint64_t)(
			    (int64_t)sum >> down));
		}
	} else
		return false;
#undef SAMPLE
	if (lost > 0)
		for (i = 0; i < len; i++)
			to[i] = (int64_t)((uint64_t)to[i] << lost);
	return !b->over;
}

/* ---- From outside ---- */

void *
flac_new(struct sound *s, const uint8_t *head, size_t n)
{
	struct bits b;
	struct flac *f;
	int rate, channels, bits, i;

	/* As a file starts, or only what it says of itself */
	if (n >= 42 && memcmp(head, "fLaC", 4) == 0) {
		head += 8;
		n -= 8;
	}
	if (n < 18)
		return NULL;
	b = bits_new(head + 10, 8);
	rate = (int)bits_get(&b, 20);
	channels = (int)bits_get(&b, 3) + 1;
	bits = (int)bits_get(&b, 5) + 1;
	if (rate == 0 || bits < 4)
		return NULL;
	s->rate = rate;
	s->channels = channels;
	f = xcalloc(1, sizeof(*f));
	f->bits = bits;
	f->side[0] = xmalloc(sizeof(int64_t) * (LONGEST + 1) *
	    (size_t)channels);
	for (i = 1; i < channels; i++)
		f->side[i] = f->side[0] + i * (LONGEST + 1);
	return f;
}

void
flac_free(void *own)
{
	struct flac *f = own;

	free(f->side[0]);
	free(f);
}

int
flac_read(struct sound *s, const uint8_t *data, size_t n)
{
	struct flac *f = s->own;
	struct top t;
	struct bits b;
	float *out, by;
	int i, k, bits;

	if (!top_read(data, n, &t) || t.channels != s->channels)
		return -1;
	bits = t.bits != 0 ? t.bits : f->bits;
	b = bits_new(data, n);
	b.at = (size_t)t.size * 8;
	for (i = 0; i < t.channels; i++)
		if (!channel_read(&b, f->side[i], t.len, bits + (t.way == 8 +
		    (i == 0) || (t.way == 10 && i == 1))))
			return -1;
	/* Two channels can be one of them and the difference; or both together
	 * and the difference. */
	if (t.way != 0)
		for (i = 0; i < t.len; i++) {
			uint64_t x = (uint64_t)f->side[0][i], y =
			    (uint64_t)f->side[1][i];

			if (t.way == 8)
				y = x - y;
			else if (t.way == 9)
				x += y;
			else {
				x = x << 1 | (y & 1);
				x = (uint64_t)((int64_t)(x + y) >> 1);
				y = x - y;
			}
			f->side[0][i] = (int64_t)x;
			f->side[1][i] = (int64_t)y;
		}
	out = sound_room(s, t.len);
	by = 1.0f / (float)((int64_t)1 << (bits - 1));
	for (k = 0; k < t.channels; k++)
		for (i = 0; i < t.len; i++)
			out[i * t.channels + k] = (float)f->side[k][i] * by;
	return t.len;
}
