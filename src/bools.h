/* SPDX-License-Identifier: 0BSD */
/* Yes or no, each with its own odds out of 256, as VP8 and VP9 write them
 * (RFC 6386, section 7) */
#ifndef BOOLS_H
#define BOOLS_H

#include <string.h>

#include "base.h"

struct bools {
	uint64_t value;		/* what's next, from the highest bit on */
	uint32_t range;
	int have;		/* bits in value, less the 8 that are looked
				 * at */
	const uint8_t *p, *end;
	int past;		/* bytes that were needed after the end */
};

static inline void
bools_fill(struct bools *b)
{
	uint64_t v;
	int n;

	if (b->end - b->p >= 8) {
		memcpy(&v, b->p, 8);
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
		v = __builtin_bswap64(v);
#endif
		n = (55 - 8 - b->have) >> 3;
		/* As many whole bytes as fit after what's there */
		v = v >> (64 - 8 * n) << (64 - 8 * n);
		b->value |= v >> (b->have + 8);
		b->have += 8 * n;
		b->p += n;
		return;
	}
	while (b->have <= 40) {
		if (b->p < b->end)
			b->value |= (uint64_t)*b->p++ << (48 - b->have);
		else
			b->past++;
		b->have += 8;
	}
}

static inline void
bools_new(struct bools *b, const uint8_t *p, size_t n)
{
	b->value = 0;
	b->range = 255;
	b->have = -8;
	b->p = p;
	b->end = p + n;
	b->past = 0;
	bools_fill(b);
}

static inline int
flip(struct bools *b, int odds)
{
	uint32_t split = 1 + ((b->range - 1) * (uint32_t)odds >> 8), range;
	uint64_t high = (uint64_t)split << 56;
	int v, n;

	if (b->have < 0)
		bools_fill(b);
	v = b->value >= high;
	range = v ? b->range - split : split;
	b->value -= v ? high : 0;
	n = __builtin_clz(range) - 24;
	b->range = range << n;
	b->value <<= n;
	b->have -= n;
	return v;
}

/* n as likely as not */
static inline int
number(struct bools *b, int n)
{
	int v = 0;

	while (n-- > 0)
		v = v << 1 | flip(b, 128);
	return v;
}

#endif
