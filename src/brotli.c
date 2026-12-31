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

static int
context(uint8_t mode, uint8_t p1, uint8_t p2)
{
	return mode == 0 ? p1 & 63 : mode == 1 ? p1 >> 2 : mode == 2 ?
	    like_text(p1, p2) : size_class(p1) << 3 | size_class(p2);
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
	size_t hole;			/* where the last of them ends */
	bool plain;			/* it ends with small letters */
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
	{4, 3, 4, "left"},
	{4, 4, 4, "back"},
	{4, 8, 4, "only"},
	{4, 12, 4, "just"},
	{4, 31, 4, "long"},
	{4, 44, 4, "mark"},
	{4, 53, 4, "case"},
	{4, 85, 4, "plus"},
	{4, 135, 4, "info"},
	{4, 138, 4, "less"},
	{4, 139, 4, "half"},
	{4, 140, 4, "some"},
	{4, 149, 4, "four"},
	{4, 151, 4, "face"},
	{4, 161, 4, "room"},
	{4, 184, 4, "fall"},
	{4, 187, 4, ".com"},
	{4, 233, 4, "road"},
	{4, 245, 4, "type"},
	{4, 272, 4, "walk"},
	{4, 281, 4, "tool"},
	{4, 282, 4, "font"},
	{4, 318, 4, "edge"},
	{4, 329, 4, "zero"},
	{4, 339, 4, "bold"},
	{4, 346, 4, "init"},
	{4, 354, 4, "knew"},
	{4, 358, 4, "JSON"},
	{4, 415, 4, "RSS\042"},
	{4, 449, 4, "flat"},
	{4, 451, 4, " && "},
	{4, 478, 4, "&#82"},
	{4, 481, 4, "000;"},
	{4, 492, 4, "null"},
	{4, 558, 4, "fail"},
	{4, 573, 4, "<tr>"},
	{4, 660, 4, "rent"},
	{4, 678, 4, "999;"},
	{4, 755, 4, "twin"},
	{4, 767, 4, "salt"},
	{4, 768, 4, "\015\012\011\011"},
	{4, 794, 4, "2014"},
	{4, 800, 4, "2020"},
	{4, 801, 4, "2021"},
	{4, 811, 4, "2031"},
	{4, 819, 4, "2012"},
	{4, 820, 4, "2011"},
	{4, 822, 4, "2009"},
	{4, 826, 4, "2005"},
	{4, 830, 4, "2001"},
	{4, 836, 4, "1995"},
	{4, 844, 4, "1987"},
	{4, 845, 4, "1986"},
	{4, 856, 4, "1975"},
	{4, 860, 4, "1971"},
	{4, 862, 4, "1969"},
	{4, 865, 4, "1966"},
	{4, 867, 4, "1964"},
	{4, 877, 4, "1954"},
	{4, 1150, 5, "icon "},
	{4, 1164, 5, "some "},
	{4, 1723, 5, "000) "},
	{4, 4378, 5, "Font "},
	{4, 6188, 5, " mark"},
	{4, 6425, 5, " tool"},
	{4, 7030, 5, " 9999"},
	{4, 9230, 4, "Free"},
	{4, 9246, 4, "Word"},
	{4, 9317, 4, "Uses"},
	{4, 9551, 4, "Harm"},
	{4, 9626, 4, "Loss"},
	{4, 9950, 4, "I++)"},
	{4, 10145, 4, "Mayo"},
	{4, 15374, 6, " Free "},
	{4, 15642, 6, " Font "},
	{4, 20312, 5, "1975\042"},
	{4, 20629, 5, "four."},
	{4, 20809, 5, "zero."},
	{4, 21310, 5, "2001."},
	{4, 21311, 5, "2000."},
	{4, 21312, 5, "1999."},
	{4, 23296, 5, "\015\012\011\011\012"},
	{4, 32812, 5, ".mark"},
	{4, 32821, 5, ".case"},
	{4, 32867, 5, ".logo"},
	{4, 45058, 4, "LIFE"},
	{4, 45068, 4, "JUST"},
	{4, 45073, 4, "YEAR"},
	{4, 45093, 4, "FULL"},
	{4, 45102, 4, "UPON"},
	{4, 45103, 4, "HIGH"},
	{4, 45161, 4, "FOOD"},
	{4, 45179, 4, "FEED"},
	{4, 45186, 4, "DIED"},
	{4, 45196, 4, "SOME"},
	{4, 45217, 4, "ROOM"},
	{4, 45257, 4, "ROLE"},
	{4, 45291, 4, "FEEL"},
	{4, 45304, 4, "MUST"},
	{4, 45383, 4, "NONE"},
	{4, 45393, 4, "CAME"},
	{4, 45400, 4, "FILL"},
	{4, 45408, 4, "ROLL"},
	{4, 45422, 4, "COLD"},
	{4, 45458, 4, "SPOT"},
	{4, 45466, 4, "LOSS"},
	{4, 45588, 4, "BEAR"},
	{4, 45616, 4, "POLL"},
	{4, 45619, 4, "GENE"},
	{4, 45682, 4, "PARA"},
	{4, 45775, 4, "DESK"},
	{4, 45784, 4, "70PX"},
	{4, 45945, 4, "ESTE"},
	{4, 45967, 4, "DEBE"},
	{4, 52777, 5, "T16::"},
	{4, 78287, 5, "400,,"},
	{4, 78664, 5, "1991,"},
	{5, 12, 5, "music"},
	{5, 20, 5, "house"},
	{5, 46, 5, "space"},
	{5, 75, 5, "below"},
	{5, 92, 5, "range"},
	{5, 135, 5, "three"},
	{5, 168, 5, "north"},
	{5, 273, 5, "quote"},
	{5, 291, 5, "equal"},
	{5, 298, 5, "eight"},
	{5, 299, 5, "shift"},
	{5, 358, 5, "seven"},
	{5, 9543, 5, "Solid"},
	{5, 12292, 4, "medi"},
	{5, 12334, 4, "spac"},
	{5, 12338, 4, "bloc"},
	{5, 12369, 4, "pres"},
	{5, 12423, 4, "thre"},
	{5, 12519, 4, "migh"},
	{5, 12549, 4, "fina"},
	{5, 12626, 4, "//--"},
	{5, 12747, 4, "spea"},
	{5, 12762, 4, "...<"},
	{5, 12828, 4, "ital"},
	{5, 12876, 4, "beac"},
	{5, 12880, 4, "--><"},
	{5, 13017, 4, "MTop"},
	{5, 13290, 4, "aque"},
	{5, 32934, 6, ".super"},
	{5, 45940, 5, "TRATA"},
	{6, 13, 6, "medium"},
	{6, 107, 6, "period"},
	{6, 108, 6, "strong"},
	{6, 215, 6, "single"},
	{6, 237, 6, "divide"},
	{6, 366, 6, "female"},
	{6, 484, 6, "dollar"},
	{6, 498, 6, "filled"},
	{6, 31284, 8, " Brands "},
	{6, 55550, 4, "pref"},
	{6, 55970, 4, "\345\270\202\345"},
	{6, 56000, 4, "\347\211\210\346"},
	{6, 56082, 4, "\344\273\273\344"},
	{6, 56907, 4, "\344\274\274\344"},
	{6, 57150, 4, "\320\236\320\236"},
	{6, 162220, 7, "Google."},
	{7, 2, 7, "default"},
	{7, 41, 7, "version"},
	{7, 55, 7, "control"},
	{7, 70, 7, "numbers"},
	{7, 407, 7, "windows"},
	{7, 443, 7, "greater"},
	{7, 705, 7, "diamond"},
	{7, 976, 7, "percent"},
	{7, 1096, 7, "logical"},
	{7, 2187, 8, "Version "},
	{7, 12329, 8, " version"},
	{7, 18599, 7, "Regular"},
	{7, 25130, 6, "circle"},
	{7, 41563, 8, "entered."},
	{7, 47379, 4, "affa"},
	{7, 47637, 4, "100,"},
	{7, 47676, 4, "howe"},
	{7, 47821, 4, "Prod"},
	{7, 48069, 4, "set "},
	{7, 48115, 4, "Betw"},
	{7, 48599, 4, "ethi"},
	{7, 48880, 4, "sole"},
	{7, 55359, 5, "summa"},
	{7, 56883, 5, "he we"},
	{7, 61607, 8, " Regular"},
	{7, 104489, 8, "version:"},
	{7, 157835, 9, ".Version "},
	{8, 30, 8, "question"},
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
	{8, 1015, 8, "\000\000\000\000\377\377\377\377"},
	{8, 1016, 8, "\001\000\000\000\002\000\000\000"},
	{8, 1017, 8, "\002\000\000\000\001\000\000\000"},
	{8, 1018, 8, "\001\000\000\000\003\000\000\000"},
	{8, 1019, 8, "\377\377\000\001\000\000\000\001"},
	{8, 1020, 8, "\000\000\377\377\000\001\000\000"},
	{8, 1021, 8, "\000\010\000\010\000\010\000\010"},
	{8, 1022, 8, "\000\000\000\001\000\002\000\003"},
	{8, 1023, 8, "\000\004\000\005\000\006\000\007"},
	{8, 2026, 9, "\000\000\000\000\000\000\000\000 "},
	{8, 2036, 9, "\030\031\032\033\034\035\036\037 "},
	{8, 7157, 9, "\040\037\036\035\034\033\032\031\030"},
	{8, 12474, 7, "multipl"},
	{8, 13295, 7, "\007\006\005\004\003\002\001"},
	{8, 13296, 7, "\010\011\012\013\014\015\016"},
	{8, 13297, 7, "\017\016\015\014\013\012\011"},
	{8, 13298, 7, "\020\021\022\023\024\025\026"},
	{8, 13299, 7, "\027\026\025\024\023\022\021"},
	{8, 13301, 7, "\037\036\035\034\033\032\031"},
	{8, 13308, 7, "\000\000\377\377\000\001\000"},
	{8, 13310, 7, "\000\000\000\001\000\002\000"},
	{8, 13311, 7, "\000\004\000\005\000\006\000"},
	{8, 23537, 9, "\017\016\015\014\013\012\011\010\012"},
	{8, 23904, 5, "numer"},
	{8, 24045, 5, "widge"},
	{8, 24164, 5, "comma"},
	{8, 24559, 5, "\007\006\005\004\003"},
	{8, 24560, 5, "\010\011\012\013\014"},
	{8, 24561, 5, "\017\016\015\014\013"},
	{8, 24563, 5, "\027\026\025\024\023"},
	{8, 24565, 5, "\037\036\035\034\033"},
	{8, 24566, 5, "\377\377\377\377\000"},
	{8, 24572, 5, "\000\000\377\377\000"},
	{8, 27835, 6, "bullet"},
	{8, 28655, 6, "\007\006\005\004\003\002"},
	{8, 28657, 6, "\017\016\015\014\013\012"},
	{8, 28659, 6, "\027\026\025\024\023\022"},
	{8, 28661, 6, "\037\036\035\034\033\032"},
	{8, 28663, 6, "\000\000\000\000\377\377"},
	{8, 28671, 6, "\000\004\000\005\000\006"},
	{8, 43068, 4, "beha"},
	{8, 43332, 4, "/></"},
	{8, 43351, 4, "stro"},
	{8, 43372, 4, "flex"},
	{8, 43410, 4, "illi"},
	{8, 43503, 4, "thai"},
	{8, 43622, 4, " num"},
	{8, 43759, 4, "clie"},
	{8, 44015, 4, "\007\006\005\004"},
	{8, 44017, 4, "\017\016\015\014"},
	{8, 44019, 4, "\027\026\025\024"},
	{8, 44020, 4, "\030\031\032\033"},
	{8, 44021, 4, "\037\036\035\034"},
	{8, 78831, 9, "\007\006\005\004\003\002\001\000\054"},
	{9, 24066, 6, "sectio"},
	{9, 43426, 5, "franc"},
	{9, 64764, 4, "frag"},
	{10, 17, 10, "horizontal"},
	{10, 57440, 4, "ling"},
	{10, 57565, 4, "effi"},
	{10, 57604, 4, "aggr"},
	{10, 58371, 11, "Copyright ("},
	{10, 68611, 12, ".Copyright ("},
	{11, 49466, 4, "frac"},
	{11, 49647, 4, "ideo"},
	{11, 57621, 5, " and "},
	{12, 43390, 8, "https://"},
	{12, 49349, 5, "delib"},
	{12, 60901, 4, "insu"},
	{13, 3175, 14, " most popular "},
	{13, 15629, 14, " Compatibility"},
	{13, 21662, 9, "denominat"},
	{13, 24586, 6, "circum"},
	{13, 30629, 5, "resis"},
	{13, 32783, 4, "dist"},
	{13, 32811, 4, "oppo"},
	{13, 32816, 4, "comb"},
	{13, 32825, 4, "subs"},
	{13, 32957, 4, "and "},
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

/* How many bits say which word of a length it is */
static const uint8_t bits_of[25] = { 0, 0, 0, 0, 10, 10, 11, 11, 10, 10, 10, 10,
    10, 9, 9, 8, 7, 7, 8, 7, 7, 6, 6, 5, 5 };

/* How long a word of that list is that isn't here. The upper part of its number
 * says how it's changed. */
static size_t
word_long(size_t len, size_t id)
{
	/* What is put before and after a word, less what's left out of it, for
	 * each of the 121 ways to change one */
	static const int8_t more[121] = {
		0, 1, 2, -1, 1, 5, 1, 3, 4, 0, 5, -2, -1, 3, 2, 2, 4, 4, 3, 1,
		1, 2, 1, -3, 1, 5, -3, -2, 3, 6, 1, 2, 1, 3, -4, 6, 1, 6, 4,
		-5, -6, 5, -4, 6, 0, 4, 4, 4, -7, 3, 2, 1, 3, 3, -9, -7, -6,
		1, 2, -8, 4, 3, 9, -5, -9, 3, 1, 2, 1, 2, 2, 2, 5, 13, 1, 7,
		1, 2, 1, 1, 5, 3, 3, 2, 3, 1, 2, 1, 2, 2, 4, 3, 4, 5, 1, 4, 2,
		2, 3, 1, 4, 1, 2, 2, 2, 2, 4, 2, 2, 2, 3, 3, 1, 1, 2, 2, 2, 3,
		3, 3, 3
	};
	uint32_t way;
	int n;

	if (len < 4 || len > 24)
		return SIZE_MAX;
	way = id >> bits_of[len];
	if (way >= sizeof(more))
		return SIZE_MAX;
	n = (int)len + more[way];
	return n > 0 ? (size_t)n : 0;
}

/* With these ways nothing is put after a word. */
static bool
ends_plain(size_t len, size_t id)
{
	switch (id >> bits_of[len]) {
	case 0: case 3: case 6: case 9: case 11: case 12: case 23: case 26:
	case 27: case 30: case 32: case 34: case 39: case 40: case 41: case 42:
	case 48: case 56: case 63:
		return true;
	default:
		return false;
	}
}

/* Which code comes next depends on the last two letters. True if it's the same
 * one whatever they were: it's not known after a hole. */
static bool
no_matter(const struct work *w, const struct kind *k, int from)
{
	const uint8_t *map = w->letters + k->now * 64;
	int a, b, to = from, had = -1;

	if (!w->plain) {
		for (a = 1; a < 64; a++)
			if (map[a] != map[0])
				return false;
		return true;
	}
	for (a = 'a'; a <= 'z'; a++)
		for (b = 'a'; b <= (from < 0 ? 'z' : 'a'); b++) {
			uint8_t p1 = (uint8_t)(from < 0 ? a : from), p2 =
			    (uint8_t)(from < 0 ? b : a);

			to = map[context(w->modes[k->now], p1, p2)];
			if (had >= 0 && had != to)
				return false;
			had = to;
		}
	return true;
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
			near = context(w->modes[k->now], p1, p2);
			if (w->holes && out->n - w->hole < 2 && !no_matter(w,
			    k, out->n == w->hole ? -1 : p1))
				return false;	/* what follows is lost */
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
		if (b->over)
			return false;
		if (far > most) {	/* farther back is that list */
			static const char none[48];
			bool hole = false;
			size_t n;
			const char *word = word_get(copy, far - most - 1, &n);

			if (word == NULL) {
				/* The rest can be of use without it. */
				word = none;
				n = word_long(copy, far - most - 1);
				w->holes = true;
				hole = true;
			}
			if (n > end - out->n)
				return false;
			buf_add(out, word, n);
			if (hole) {
				w->hole = out->n;
				w->plain = ends_plain(copy, far - most - 1);
			}
			continue;
		}
		if (copy > end - out->n)
			return false;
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
