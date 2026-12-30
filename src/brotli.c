/* SPDX-License-Identifier: 0BSD */
/* Brotli, as RFC 7932 describes it, for fonts: WOFF2 is packed with it. The
 * format has a list of words in many languages that a file can refer to. That
 * list isn't in here, only the few that fonts use. What comes before another
 * is read. */
#include "typeface.h"

#include <stdlib.h>
#include <string.h>

struct bits {
	const uint8_t *in, *end;
	uint64_t have;
	int n;
	bool over;			/* read more than there is */
};

static uint32_t
bits(struct bits *b, int n)
{
	uint32_t v;

	while (b->n < n) {
		if (b->in < b->end)
			b->have |= (uint64_t)*b->in++ << b->n;
		else if (b->n + 8 > 60) {
			b->over = true;
			return 0;
		} else
			b->over = true;
		b->n += 8;
	}
	v = (uint32_t)(b->have & ((1ULL << n) - 1));
	b->have >>= n;
	b->n -= n;
	return v;
}

/* A prefix code: how many there are of each length, and the symbols in order */
struct code {
	uint16_t count[16];
	uint16_t *sym;
};

static void
code_make(struct code *c, const uint8_t *len, int n, uint16_t *room)
{
	int at[17] = { 0 }, i;

	memset(c->count, 0, sizeof(c->count));
	c->sym = room;
	for (i = 0; i < n; i++)
		c->count[len[i]]++;
	c->count[0] = 0;
	for (i = 1; i < 16; i++)
		at[i + 1 > 16 ? 16 : i + 1] = at[i] + c->count[i];
	for (i = 0; i < n; i++)
		if (len[i] != 0)
			room[at[len[i]]++] = (uint16_t)i;
}

static int
symbol(struct bits *b, const struct code *c)
{
	int code = 0, first = 0, at = 0, len;

	/* A code with a single symbol takes no bits. */
	if (c->count[1] == 0 && c->count[2] == 0 && c->count[15] == 0xffff)
		return c->sym[0];
	for (len = 1; len < 16; len++) {
		code |= (int)bits(b, 1);
		if (code - first < c->count[len])
			return c->sym[at + code - first];
		at += c->count[len];
		first = (first + c->count[len]) << 1;
		code <<= 1;
	}
	b->over = true;
	return c->sym[0];
}

static void
code_single(struct code *c, int sym, uint16_t *room)
{
	memset(c->count, 0, sizeof(c->count));
	c->count[15] = 0xffff;
	c->sym = room;
	room[0] = (uint16_t)sym;
}

static bool
code_read(struct bits *b, struct code *c, int alphabet, uint16_t *room)
{
	static const uint8_t order[18] = { 1, 2, 3, 4, 0, 5, 17, 6, 16, 7, 8, 9,
	    10, 11, 12, 13, 14, 15 };
	uint8_t len[1200] = { 0 }, small[18] = { 0 };
	uint16_t small_room[18];
	struct code k;
	int skip = (int)bits(b, 2), i, n, left, used = 0, last = 0, was = 8,
	    again = 0, what = 0;

	if (skip == 1) {
		int sym[4], width = 0;

		while (1 << width < alphabet)
			width++;
		n = (int)bits(b, 2) + 1;
		for (i = 0; i < n; i++) {
			sym[i] = (int)bits(b, width);
			if (sym[i] >= alphabet)
				return false;
			for (left = 0; left < i; left++)
				if (sym[left] == sym[i])
					return false;
		}
		if (n == 1) {
			code_single(c, sym[0], room);
			return !b->over;
		}
		if (n == 4 && bits(b, 1) == 0)
			n = 5;
		for (i = 0; i < (n == 5 ? 4 : n); i++)
			len[sym[i]] = n == 5 ? 2 : n == 2 ? 1 : i == 0 ? 1 : n
			    == 3 || i == 1 ? 2 : 3;
		code_make(c, len, alphabet, room);
		return !b->over;
	}
	/* The lengths have a code, too, and so have that one's lengths. */
	for (i = skip, left = 32; i < 18 && left > 0; i++) {
		int v = (int)bits(b, 2);

		if (v == 0)
			;
		else if (v == 1)
			v = 4;
		else if (v == 2)
			v = 3;
		else if (bits(b, 1) == 0)
			v = 2;
		else
			v = bits(b, 1) == 0 ? 1 : 5;
		small[order[i]] = (uint8_t)v;
		if (v != 0) {
			left -= 32 >> v;
			used++;
			last = order[i];
		}
	}
	if (used == 1)
		code_single(&k, last, small_room);
	else if (left != 0)
		return false;
	else
		code_make(&k, small, 18, small_room);
	for (i = 0, left = 32768, used = 0; i < alphabet && left > 0;) {
		int v = symbol(b, &k), more, l;

		if (b->over)
			return false;
		if (v < 16) {
			again = 0;
			len[i++] = (uint8_t)v;
			if (v != 0) {
				was = v;
				left -= 32768 >> v;
				used++;
				last = i - 1;
			}
			continue;
		}
		l = v == 16 ? was : 0;
		if (what != v)
			again = 0;
		what = v;
		more = again;
		if (again > 0)
			again = (again - 2) << (v == 16 ? 2 : 3);
		again += (int)bits(b, v == 16 ? 2 : 3) + 3;
		more = again - more;
		if (i + more > alphabet)
			return false;
		while (more-- > 0) {
			len[i++] = (uint8_t)l;
			if (l != 0) {
				left -= 32768 >> l;
				used++;
			}
		}
	}
	if (left != 0 || used < 2)
		return false;
	code_make(c, len, alphabet, room);
	return !b->over;
}

/* 1 to 256: how many kinds of blocks, or codes, there are */
static int
few(struct bits *b)
{
	int n;

	if (bits(b, 1) == 0)
		return 1;
	n = (int)bits(b, 3);
	return 1 + (1 << n) + (int)bits(b, n);
}

/* Which code goes with which kind of block and what's before */
static bool
map_read(struct bits *b, uint8_t *map, int size, int trees)
{
	int zeros = bits(b, 1) != 0 ? (int)bits(b, 4) + 1 : 0, i;
	uint16_t room[300];
	struct code c;

	if (!code_read(b, &c, trees + zeros, room))
		return false;
	for (i = 0; i < size;) {
		int v = symbol(b, &c), n;

		if (b->over)
			return false;
		if (v == 0 || v > zeros) {
			map[i++] = (uint8_t)(v == 0 ? 0 : v - zeros);
			continue;
		}
		n = (1 << v) + (int)bits(b, v);
		if (n > size - i)
			return false;
		memset(map + i, 0, (size_t)n);
		i += n;
	}
	if (bits(b, 1) != 0) {
		uint8_t front[256], v;

		for (i = 0; i < 256; i++)
			front[i] = (uint8_t)i;
		for (i = 0; i < size; i++) {
			int at = map[i];

			v = map[i] = front[at];
			memmove(front + 1, front, (size_t)at);
			front[0] = v;
		}
	}
	for (i = 0; i < size; i++)
		if (map[i] >= trees)
			return false;
	return !b->over;
}

/* What letters there were tells which are likely now: like text (UTF-8) */
static int
like_text(uint8_t a, uint8_t before)
{
	static const uint8_t first[128] = {
		0, 0, 0, 0, 0, 0, 0, 0, 0, 4, 4, 0, 0, 4, 0, 0,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		8, 12, 16, 12, 12, 20, 12, 16, 24, 28, 12, 12, 32, 12, 36, 12,
		44, 44, 44, 44, 44, 44, 44, 44, 44, 44, 32, 32, 24, 40, 28, 12,
		12, 48, 52, 52, 52, 48, 52, 52, 52, 48, 52, 52, 52, 52, 52, 48,
		52, 52, 52, 52, 52, 48, 52, 52, 52, 52, 52, 24, 12, 28, 12, 12,
		12, 56, 60, 60, 60, 56, 60, 60, 60, 56, 60, 60, 60, 60, 60, 56,
		60, 60, 60, 60, 60, 56, 60, 60, 60, 60, 60, 24, 12, 28, 12, 0,
	};
	int r = a < 128 ? first[a] : a < 192 ? a & 1 : 2 + (a & 1);

	if (before >= 224)
		return r | 2;
	if (before <= ' ' || before >= 127)
		return r;
	return r | (is_digit(before) || (before >= 'A' && before <= 'Z') ? 2 :
	    before >= 'a' && before <= 'z' ? 3 : 1);
}

static int
size_class(uint8_t v)
{
	return v == 0 ? 0 : v < 16 ? 1 : v < 64 ? 2 : v < 128 ? 3 : v < 192 ? 4 :
	    v < 240 ? 5 : v < 255 ? 6 : 7;
}

enum { LETTERS, ORDERS, FAR };	/* literals, insert and copy, distances */

struct kind {
	int n, now, was;		/* kinds of blocks */
	uint32_t left;			/* of this block */
	struct code type, count;
	uint16_t type_room[258], count_room[26];
	struct code *code;
	uint16_t *room;
	int trees;
};

static uint32_t
block_length(struct bits *b, struct kind *k)
{
	static const uint16_t base[26] = { 1, 5, 9, 13, 17, 25, 33, 41, 49, 65,
	    81, 97, 113, 145, 177, 209, 241, 305, 369, 497, 753, 1265, 2289,
	    4337, 8433, 16625 };
	static const uint8_t more[26] = { 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5,
	    5, 5, 5, 6, 6, 7, 8, 9, 10, 11, 12, 13, 24 };
	int v = symbol(b, &k->count);

	return base[v] + bits(b, more[v]);
}

/* One more thing of this sort: maybe a new block begins with it. */
static void
block_next(struct bits *b, struct kind *k)
{
	int v, to;

	if (k->left > 0 || k->n < 2) {
		k->left--;
		return;
	}
	v = symbol(b, &k->type);
	to = v == 0 ? k->was : v == 1 ? (k->now + 1) % k->n : v - 2;
	k->was = k->now;
	k->now = to;
	k->left = block_length(b, k) - 1;
}

static bool
codes_read(struct bits *b, struct kind *k, int trees, int alphabet)
{
	int i;

	k->trees = trees;
	k->code = xcalloc((size_t)trees, sizeof(*k->code));
	k->room = xcalloc((size_t)trees * (size_t)alphabet, sizeof(*k->room));
	for (i = 0; i < trees; i++)
		if (!code_read(b, &k->code[i], alphabet, k->room + (size_t)i *
		    (size_t)alphabet))
			return false;
	return true;
}

struct work {
	struct bits b;
	struct buf *out;
	size_t window, most;
	size_t ago[4];			/* the last distances */
	int at;
	bool holes;			/* a word wasn't known */
	struct kind k[3];
	uint8_t modes[256], letters[256 * 64], far[256 * 4];
};

/*
 * The few that turn up in fonts: names of font tables' parts, which every font
 * repeats, and runs of counting numbers. They're here from watching fonts.
 */
static const struct word {
	uint8_t copy;	/* the length the stream gives */
	uint32_t id;	/* how far beyond the start it reaches */
	uint8_t n;
	const char *text;
} words[] = {
	{4, 44, 4, "mark"},
	{4, 53, 4, "case"},
	{4, 85, 4, "plus"},
	{4, 139, 4, "half"},
	{4, 161, 4, "room"},
	{4, 329, 4, "zero"},
	{4, 346, 4, "init"},
	{4, 492, 4, "null"},
	{4, 678, 4, "999;"},
	{4, 768, 4, "\015\012\011\011"},
	{4, 794, 4, "2014"},
	{4, 819, 4, "2012"},
	{4, 822, 4, "2009"},
	{4, 826, 4, "2005"},
	{4, 6188, 5, " mark"},
	{4, 9626, 4, "Loss"},
	{4, 20629, 5, "four."},
	{4, 20809, 5, "zero."},
	{4, 21310, 5, "2001."},
	{4, 21311, 5, "2000."},
	{4, 23296, 5, "\015\012\011\011\012"},
	{4, 32821, 5, ".case"},
	{4, 32867, 5, ".logo"},
	{4, 45068, 4, "JUST"},
	{4, 45093, 4, "FULL"},
	{4, 45179, 4, "FEED"},
	{4, 45217, 4, "ROOM"},
	{4, 45383, 4, "NONE"},
	{4, 45400, 4, "FILL"},
	{4, 45408, 4, "ROLL"},
	{4, 45466, 4, "LOSS"},
	{4, 45619, 4, "GENE"},
	{4, 45682, 4, "PARA"},
	{4, 78664, 5, "1991,"},
	{5, 46, 5, "space"},
	{5, 75, 5, "below"},
	{5, 135, 5, "three"},
	{5, 291, 5, "equal"},
	{5, 298, 5, "eight"},
	{5, 358, 5, "seven"},
	{5, 12292, 4, "medi"},
	{5, 12334, 4, "spac"},
	{5, 12369, 4, "pres"},
	{5, 12423, 4, "thre"},
	{5, 12549, 4, "fina"},
	{5, 12828, 4, "ital"},
	{5, 12876, 4, "beac"},
	{5, 32934, 6, ".super"},
	{6, 13, 6, "medium"},
	{6, 107, 6, "period"},
	{6, 237, 6, "divide"},
	{6, 484, 6, "dollar"},
	{6, 55550, 4, "pref"},
	{6, 56907, 4, "\344\274\274\344"},
	{6, 162220, 7, "Google."},
	{7, 70, 7, "numbers"},
	{7, 443, 7, "greater"},
	{7, 976, 7, "percent"},
	{7, 1096, 7, "logical"},
	{7, 41563, 8, "entered."},
	{7, 48599, 4, "ethi"},
	{8, 167, 8, "currency"},
	{8, 1003, 8, "\001\000\001\000\001\000\001\000"},
	{8, 1004, 8, "\002\000\002\000\002\000\002\000"},
	{8, 1005, 8, "\004\000\004\000\004\000\004\000"},
	{8, 1006, 8, "\000\001\002\003\004\005\006\007"},
	{8, 1007, 8, "\007\006\005\004\003\002\001\000"},
	{8, 1008, 8, "\010\011\012\013\014\015\016\017"},
	{8, 1009, 8, "\017\016\015\014\013\012\011\010"},
	{8, 1011, 8, "\027\026\025\024\023\022\021\020"},
	{8, 1013, 8, "\037\036\035\034\033\032\031\030"},
	{8, 1014, 8, "\377\377\377\377\000\000\000\000"},
	{8, 1016, 8, "\001\000\000\000\002\000\000\000"},
	{8, 1017, 8, "\002\000\000\000\001\000\000\000"},
	{8, 1018, 8, "\001\000\000\000\003\000\000\000"},
	{8, 1019, 8, "\377\377\000\001\000\000\000\001"},
	{8, 1020, 8, "\000\000\377\377\000\001\000\000"},
	{8, 1022, 8, "\000\000\000\001\000\002\000\003"},
	{8, 1023, 8, "\000\004\000\005\000\006\000\007"},
	{8, 2036, 9, "\030\031\032\033\034\035\036\037 "},
	{8, 7157, 9, "\040\037\036\035\034\033\032\031\030"},
	{8, 12474, 7, "multipl"},
	{8, 13295, 7, "\007\006\005\004\003\002\001"},
	{8, 13296, 7, "\010\011\012\013\014\015\016"},
	{8, 13297, 7, "\017\016\015\014\013\012\011"},
	{8, 13298, 7, "\020\021\022\023\024\025\026"},
	{8, 13299, 7, "\027\026\025\024\023\022\021"},
	{8, 13308, 7, "\000\000\377\377\000\001\000"},
	{8, 13310, 7, "\000\000\000\001\000\002\000"},
	{8, 13311, 7, "\000\004\000\005\000\006\000"},
	{8, 23537, 9, "\017\016\015\014\013\012\011\010\012"},
	{8, 23904, 5, "numer"},
	{8, 24164, 5, "comma"},
	{8, 24559, 5, "\007\006\005\004\003"},
	{8, 24560, 5, "\010\011\012\013\014"},
	{8, 24561, 5, "\017\016\015\014\013"},
	{8, 24563, 5, "\027\026\025\024\023"},
	{8, 24565, 5, "\037\036\035\034\033"},
	{8, 24572, 5, "\000\000\377\377\000"},
	{8, 28657, 6, "\017\016\015\014\013\012"},
	{8, 28659, 6, "\027\026\025\024\023\022"},
	{8, 28661, 6, "\037\036\035\034\033\032"},
	{8, 28663, 6, "\000\000\000\000\377\377"},
	{8, 28671, 6, "\000\004\000\005\000\006"},
	{8, 43351, 4, "stro"},
	{8, 43372, 4, "flex"},
	{8, 43410, 4, "illi"},
	{8, 43503, 4, "thai"},
	{8, 44015, 4, "\007\006\005\004"},
	{8, 44017, 4, "\017\016\015\014"},
	{8, 44019, 4, "\027\026\025\024"},
	{8, 44021, 4, "\037\036\035\034"},
	{8, 78831, 9, "\007\006\005\004\003\002\001\000\054"},
	{9, 24066, 6, "sectio"},
	{10, 17, 10, "horizontal"},
	{10, 57440, 4, "ling"},
	{11, 49466, 4, "frac"},
	{13, 21662, 9, "denominat"},
	{13, 24586, 6, "circum"},
	{13, 30629, 5, "resis"},
	{13, 32783, 4, "dist"},
	{13, 32811, 4, "oppo"},
	{13, 32816, 4, "comb"},
	{13, 32825, 4, "subs"},
	{13, 33192, 4, "grav"},
};

static const char *
word_get(size_t len, size_t id, size_t *n)
{
	for (size_t i = 0; i < sizeof words / sizeof *words; i++)
		if (words[i].copy == len && words[i].id == id) {
			*n = words[i].n;
			return words[i].text;
		}
	return NULL;
}

/* How long a word of that list is that isn't here, or 0. The upper part of its
 * number says how it's changed; these ways turn up in fonts, too. */
static size_t
word_long(size_t len, size_t id)
{
	static const uint8_t bits_of[25] = { 0, 0, 0, 0, 10, 10, 11, 11, 10, 10,
	    10, 10, 10, 9, 9, 8, 7, 7, 8, 7, 7, 6, 6, 5, 5 };
	static const struct {
		uint8_t way;
		int8_t more;
	} ways[] = { { 0, 0 }, { 1, 1 }, { 6, 1 }, { 9, 0 }, { 12, -1 },
	    { 20, 1 }, { 22, 1 }, { 23, -3 }, { 27, -2 }, { 32, 1 }, { 42, -4 },
	    { 44, 0 }, { 48, -7 }, { 56, -6 }, { 59, -8 },
	    { 64, -9 }, { 76, 1 }, { 79, 1 } };
	size_t i;

	if (len < 4 || len > 24)
		return 0;
	for (i = 0; i < sizeof ways / sizeof *ways; i++)
		if (ways[i].way == id >> bits_of[len] && (int)len +
		    ways[i].more > 0)
			return (size_t)((int)len + ways[i].more);
	return 0;
}

/* False: it's broken, or there's a word of that list. */
static bool
block_read(struct work *w, size_t len)
{
	static const uint16_t in_base[24] = { 0, 1, 2, 3, 4, 5, 6, 8, 10, 14,
	    18, 26, 34, 50, 66, 98, 130, 194, 322, 578, 1090, 2114, 6210,
	    22594 };
	static const uint8_t in_more[24] = { 0, 0, 0, 0, 0, 0, 1, 1, 2, 2, 3, 3,
	    4, 4, 5, 5, 6, 7, 8, 9, 10, 12, 14, 24 };
	static const uint16_t copy_base[24] = { 2, 3, 4, 5, 6, 7, 8, 9, 10, 12,
	    14, 18, 22, 30, 38, 54, 70, 102, 134, 198, 326, 582, 1094, 2118 };
	static const uint8_t copy_more[24] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 2,
	    2, 3, 3, 4, 4, 5, 5, 6, 7, 8, 9, 10, 24 };
	static const uint8_t cell[11][2] = { { 0, 0 }, { 0, 8 }, { 0, 0 },
	    { 0, 8 }, { 8, 0 }, { 8, 8 }, { 0, 16 }, { 16, 0 }, { 8, 16 },
	    { 16, 8 }, { 16, 16 } };
	struct bits *b = &w->b;
	struct buf *out = w->out;
	size_t end = out->n + len;
	int i, post, direct, trees[3];

	for (i = 0; i < 3; i++) {
		struct kind *k = &w->k[i];

		k->now = 0;
		k->was = 1;
		k->left = 1 << 24;
		k->n = few(b);
		if (k->n < 2)
			continue;
		if (k->n > 256 || !code_read(b, &k->type, k->n + 2,
		    k->type_room) || !code_read(b, &k->count, 26,
		    k->count_room))
			return false;
		k->left = block_length(b, k);
	}
	post = (int)bits(b, 2);
	direct = (int)bits(b, 4) << post;
	for (i = 0; i < w->k[LETTERS].n; i++)
		w->modes[i] = (uint8_t)bits(b, 2);
	memset(w->letters, 0, sizeof(w->letters));
	memset(w->far, 0, sizeof(w->far));
	trees[LETTERS] = few(b);
	if (trees[LETTERS] > 256 || (trees[LETTERS] > 1 && !map_read(b,
	    w->letters, w->k[LETTERS].n * 64, trees[LETTERS])))
		return false;
	trees[FAR] = few(b);
	if (trees[FAR] > 256 || (trees[FAR] > 1 && !map_read(b, w->far,
	    w->k[FAR].n * 4, trees[FAR])))
		return false;
	if (!codes_read(b, &w->k[LETTERS], trees[LETTERS], 256) || !codes_read(
	    b, &w->k[ORDERS], w->k[ORDERS].n, 704) || !codes_read(b,
	    &w->k[FAR], trees[FAR], 16 + direct + (48 << post)))
		return false;
	while (out->n < end) {
		size_t insert, copy, far, most;
		int v, in, c, code = 0;

		block_next(b, &w->k[ORDERS]);
		v = symbol(b, &w->k[ORDERS].code[w->k[ORDERS].now]);
		in = cell[v >> 6][0] + (v >> 3 & 7);
		c = cell[v >> 6][1] + (v & 7);
		insert = in_base[in] + bits(b, in_more[in]);
		copy = copy_base[c] + bits(b, copy_more[c]);
		if (b->over || insert > end - out->n)
			return false;
		while (insert-- > 0) {
			struct kind *k = &w->k[LETTERS];
			uint8_t p1 = out->n > 0 ? (uint8_t)out->p[out->n - 1] :
			    0, p2 = out->n > 1 ? (uint8_t)out->p[out->n - 2] :
			    0;
			int near;

			block_next(b, k);
			near = w->modes[k->now] == 0 ? p1 & 63 :
			    w->modes[k->now] == 1 ? p1 >> 2 : w->modes[k->now]
			    == 2 ? like_text(p1, p2) : size_class(p1) << 3 |
			    size_class(p2);
			buf_char(out, (char)symbol(b, &k->code[w->letters[
			    k->now * 64 + near]]));
			if (b->over)
				return false;
		}
		if (out->n >= end)
			break;
		if (v >= 128) {		/* the others mean the last distance */
			struct kind *k = &w->k[FAR];

			block_next(b, k);
			code = symbol(b, &k->code[w->far[k->now * 4 + (copy > 4
			    ? 3 : (int)copy - 2)]]);
		}
		if (code < 4)
			far = w->ago[(w->at - 1 - code) & 3];
		else if (code < 16) {
			static const int8_t by[6] = { -1, 1, -2, 2, -3, 3 };
			int64_t d = (int64_t)w->ago[(w->at - (code < 10 ? 1 :
			    2)) & 3] + by[(code - 4) % 6];

			if (d <= 0)
				return false;
			far = (size_t)d;
		} else if (code < 16 + direct)
			far = (size_t)code - 15;
		else {
			int d = code - direct - 16, n = 1 + (d >> (post + 1));
			size_t from = ((size_t)(2 + (d >> post & 1)) << n) - 4;

			far = ((from + bits(b, n)) << post) + (size_t)(d & ((1
			    << post) - 1)) + (size_t)direct + 1;
		}
		most = out->n < w->window ? out->n : w->window;
		if (b->over || copy > end - out->n)
			return false;
		if (far > most) {	/* farther back is that list */
			static const char none[40];
			size_t n;
			const char *word = word_get(copy, far - most - 1, &n);

			if (word == NULL) {
				/* The rest can be of use without it. */
				word = none;
				n = word_long(copy, far - most - 1);
				w->holes = true;
			}
			if (n == 0 || n > end - out->n)
				return false;
			buf_add(out, word, n);
			continue;
		}
		if (code != 0)
			w->ago[w->at++ & 3] = far;
		while (copy-- > 0)
			buf_char(out, out->p[out->n - far]);
	}
	return !b->over;
}

bool
brotli(const uint8_t *in, size_t n, struct buf *out, size_t most)
{
	struct work *w = xcalloc(1, sizeof(*w));
	struct bits *b = &w->b;
	bool last = false, ok = true, skip;
	int v, i;

	buf_add(out, "", 0);
	b->in = in;
	b->end = in + n;
	w->out = out;
	w->ago[0] = 16;
	w->ago[1] = 15;
	w->ago[2] = 11;
	w->ago[3] = 4;
	if (bits(b, 1) == 0)
		v = 16;
	else if ((v = (int)bits(b, 3)) != 0)
		v += 17;
	else {
		v = (int)bits(b, 3);
		ok = v != 1;
		v = v == 0 ? 17 : v + 8;
	}
	w->window = ((size_t)1 << v) - 16;
	while (ok && !last) {
		size_t len = 1;

		last = bits(b, 1) != 0;
		if (last && bits(b, 1) != 0)
			break;
		v = (int)bits(b, 2);
		skip = v == 3;
		if (skip) {			/* not for us */
			ok = bits(b, 1) == 0 && !last;
			v = (int)bits(b, 2);
			len = v > 0 ? 1 + (size_t)bits(b, v * 8) : 0;
		} else {
			for (i = 0; i < v + 4; i++)
				len += (size_t)bits(b, 4) << (i * 4);
			if (last || bits(b, 1) == 0) {
				ok = ok && !b->over && len <= most - out->n &&
				    block_read(w, len);
				for (i = 0; i < 3; i++) {
					free(w->k[i].code);
					free(w->k[i].room);
					w->k[i].code = NULL;
					w->k[i].room = NULL;
				}
				continue;
			}
		}
		/* These are as they are, from the next whole byte on. */
		bits(b, b->n & 7);
		while (b->n > 0 && !b->over) {
			b->in--;
			b->n -= 8;
		}
		b->have = 0;
		if (!ok || b->over || len > (size_t)(b->end - b->in) ||
		    (!skip && len > most - out->n)) {
			ok = false;
			break;
		}
		if (!skip)
			buf_add(out, (const char *)b->in, len);
		b->in += len;
	}
	ok = ok && !b->over && !w->holes;
	free(w);
	return ok;
}
