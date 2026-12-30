/* SPDX-License-Identifier: 0BSD */
/* Regular expressions: from their text to a tree, from that to instructions,
 * and a machine that tries all the ways in which those can match. */
#include <stdio.h>
#include <stdlib.h>

#include "jsint.h"

#define FN(name) static jsv name(js *J, jsv self, int n, jsv *a)

enum { RE_D = 1, RE_G = 2, RE_I = 4, RE_M = 8, RE_S = 16, RE_U = 32, RE_V = 64,
	RE_Y = 128 };
static const char re_letters[] = "dgimsuvy";

enum re_op {
	R_CHAR, R_CHARI, R_ANY, R_ALL, R_SET, R_TRY, R_JMP, R_SAVE, R_CLEAR,
	R_BOL, R_EOL, R_BOLM, R_EOLM, R_WORD, R_NWORD, R_BACK, R_LOOK, R_SETC,
	R_LOOP, R_ENTER, R_EMPTY, R_RUN, R_MATCH,
};
enum { BACKWARDS = 256, FOLD = 512, NEGATED = 1024, UNIT = 2048 };

/* What comes out: words. First these, then the code, and the sets. */
enum { PR_FLAGS, PR_CAPS, PR_REGS, PR_STICKY, PR_FIRST, PR_FIRST_SET = 8,
	PR_CODE = 17 };

struct re_set { uint32_t *r; uint32_t n, room; };	/* from, to, ... */

enum re_kind { RN_EMPTY, RN_CHAR, RN_ANY, RN_SET, RN_SEQ, RN_ALT, RN_GROUP,
	RN_LOOP, RN_BOL, RN_EOL, RN_WORD, RN_LOOK, RN_BACK };
struct re_node {
	enum re_kind kind;
	uint32_t c;			/* also the group's number */
	int flags;			/* as they are here */
	bool not, back, lazy;
	uint32_t min, max;
	uint32_t cap, cap_end;		/* groups inside: from, up to */
	struct re_set set;
	jsv name;
	struct re_node *a, *next;
};

struct re {
	js *J;
	const struct js_str *s;
	uint32_t i, n;
	int flags;
	bool u, v, named;
	uint32_t ncaps, nregs;
	uint32_t min_caps;		/* as many as there will be */
	struct arena mem;
	struct js_arr *names;		/* name, group, ... */
	uint32_t *out, nout, room;
	int deep;
};

/* ---- Sets of characters ---- */

static void
set_add(struct re *r, struct re_set *s, uint32_t from, uint32_t to)
{
	if (from > to)
		return;
	if (s->n > 0 && from <= s->r[s->n * 2 - 1] + 1 && from >= s->r[s->n * 2
	    - 2]) {
		if (to > s->r[s->n * 2 - 1])
			s->r[s->n * 2 - 1] = to;
		return;
	}
	if (s->n == s->room) {
		uint32_t *was = s->r;

		s->room = s->room * 2 + 8;
		s->r = arena_get(&r->mem, s->room * 2 * sizeof(uint32_t));
		if (s->n > 0)
			memcpy(s->r, was, s->n * 2 * sizeof(uint32_t));
	}
	s->r[s->n * 2] = from;
	s->r[s->n * 2 + 1] = to;
	s->n++;
}

static int
by_from(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;

	return x < y ? -1 : x > y;
}

static void
set_sort(struct re_set *s)
{
	uint32_t i, n = 0;

	if (s->n < 2)
		return;
	qsort(s->r, s->n, 2 * sizeof(uint32_t), by_from);
	for (i = 1; i < s->n; i++) {
		if (s->r[i * 2] <= s->r[n * 2 + 1] || s->r[i * 2] == s->r[n * 2
		    + 1] + 1) {
			if (s->r[i * 2 + 1] > s->r[n * 2 + 1])
				s->r[n * 2 + 1] = s->r[i * 2 + 1];
			continue;
		}
		n++;
		s->r[n * 2] = s->r[i * 2];
		s->r[n * 2 + 1] = s->r[i * 2 + 1];
	}
	s->n = n + 1;
}

static bool
set_has(const uint32_t *r, uint32_t n, uint32_t c)
{
	uint32_t low = 0, high = n;

	while (low < high) {
		uint32_t mid = (low + high) / 2;

		if (r[mid * 2 + 1] < c)
			low = mid + 1;
		else
			high = mid;
	}
	return low < n && r[low * 2] <= c;
}

static void
set_not(struct re *r, struct re_set *s)
{
	struct re_set t = { 0 };
	uint32_t i, from = 0;

	set_sort(s);
	for (i = 0; i < s->n; i++) {
		if (s->r[i * 2] > from)
			set_add(r, &t, from, s->r[i * 2] - 1);
		from = s->r[i * 2 + 1] + 1;
	}
	if (from <= 0x10ffff)
		set_add(r, &t, from, 0x10ffff);
	*s = t;
}

static void
set_join(struct re *r, struct re_set *s, const struct re_set *with)
{
	uint32_t i;

	for (i = 0; i < with->n; i++)
		set_add(r, s, with->r[i * 2], with->r[i * 2 + 1]);
	set_sort(s);
}

/* Only what's in both; or, not in the other */
static void
set_both(struct re *r, struct re_set *s, struct re_set *with, bool without)
{
	struct re_set t = { 0 };
	uint32_t i, k = 0;

	if (without)
		set_not(r, with);
	else
		set_sort(with);
	set_sort(s);
	for (i = 0; i < s->n; i++) {
		uint32_t from = s->r[i * 2], to = s->r[i * 2 + 1], m;

		while (k < with->n && with->r[k * 2 + 1] < from)
			k++;
		for (m = k; m < with->n && with->r[m * 2] <= to; m++)
			set_add(r, &t, from > with->r[m * 2] ? from : with->r[m
			    * 2], to < with->r[m * 2 + 1] ? to : with->r[m * 2
			    + 1]);
	}
	*s = t;
}

/* When capitals don't matter, this is what's compared. */
static uint32_t
fold(uint32_t c, bool u)
{
	uint32_t r;

	if (c < 128)
		return c >= 'a' && c <= 'z' ? c - 32 : c;
	r = js_upper(c);
	if (u)
		return js_upper(js_lower(r));
	return r < 128 ? c : r;
}

/* All that would be the same but for their case */
static void
set_fold(struct re *r, struct re_set *s)
{
	struct re_set t = { 0 };
	uint32_t c;
	int i;

	set_sort(s);
	for (i = 0; (i = js_case_runs(&c, i)) != 0;)
		if (set_has(s->r, s->n, c)) {
			uint32_t k = fold(c, r->u);

			set_add(r, &t, k, k);
		}
	set_join(r, s, &t);
	t = (struct re_set){ 0 };
	for (i = 0; (i = js_case_runs(&c, i)) != 0;)
		if (!set_has(s->r, s->n, c) && set_has(s->r, s->n, fold(c,
		    r->u)))
			set_add(r, &t, c, c);
	set_join(r, s, &t);
}

static void
set_digits(struct re *r, struct re_set *s)
{
	set_add(r, s, '0', '9');
}

static void
set_words(struct re *r, struct re_set *s)
{
	set_add(r, s, '0', '9');
	set_add(r, s, 'A', 'Z');
	set_add(r, s, '_', '_');
	set_add(r, s, 'a', 'z');
	if (r->u && (r->flags & RE_I)) {
		set_add(r, s, 0x17f, 0x17f);
		set_add(r, s, 0x212a, 0x212a);
	}
}

static void
set_spaces(struct re *r, struct re_set *s)
{
	static const uint16_t all[] = { 9, 13, 32, 32, 0xa0, 0xa0, 0x1680,
	    0x1680, 0x2000, 0x200a, 0x2028, 0x2029, 0x202f, 0x202f, 0x205f,
	    0x205f, 0x3000, 0x3000, 0xfeff, 0xfeff };
	int i;

	for (i = 0; i < COUNT(all); i += 2)
		set_add(r, s, all[i], all[i + 1]);
}

/* ---- What Unicode knows about characters: \p{...} ---- */

static void
set_category(struct re *r, struct re_set *s, const char *which)
{
	const uint32_t *runs;
	size_t n = js_category_runs(&runs), i;

	/* which: "Lu,Nd" or "L" for all that begin with it */
	for (i = 0; i < n; i++) {
		const char *name = js_category_name(runs[i]), *p;
		uint32_t to = i + 1 < n ? (runs[i + 1] >> 5) - 1 : 0x10ffff;

		for (p = which; *p != '\0'; p += strcspn(p, ","), p += *p ==
		    ',')
			if (p[0] == name[0] && (p[1] == ',' || p[1] == '\0' ||
			    p[1] == name[1])) {
				set_add(r, s, runs[i] >> 5, to);
				break;
			}
	}
}

static const uint32_t pictures[] = { 0xa9, 0xa9, 0xae, 0xae, 0x203c, 0x203c,
	0x2049, 0x2049, 0x2122, 0x2122, 0x2139, 0x2139, 0x2194, 0x2199, 0x21a9,
	0x21aa, 0x231a, 0x231b, 0x2328, 0x2328, 0x2388, 0x2388, 0x23cf, 0x23cf,
	0x23e9, 0x23f3, 0x23f8, 0x23fa, 0x24c2, 0x24c2, 0x25aa, 0x25ab, 0x25b6,
	0x25b6, 0x25c0, 0x25c0, 0x25fb, 0x25fe, 0x2600, 0x2605, 0x2607, 0x2612,
	0x2614, 0x2685, 0x2690, 0x2705, 0x2708, 0x2712, 0x2714, 0x2714, 0x2716,
	0x2716, 0x271d, 0x271d, 0x2721, 0x2721, 0x2728, 0x2728, 0x2733, 0x2734,
	0x2744, 0x2744, 0x2747, 0x2747, 0x274c, 0x274c, 0x274e, 0x274e, 0x2753,
	0x2755, 0x2757, 0x2757, 0x2763, 0x2767, 0x2795, 0x2797, 0x27a1, 0x27a1,
	0x27b0, 0x27b0, 0x27bf, 0x27bf, 0x2934, 0x2935, 0x2b05, 0x2b07, 0x2b1b,
	0x2b1c, 0x2b50, 0x2b50, 0x2b55, 0x2b55, 0x3030, 0x3030, 0x303d, 0x303d,
	0x3297, 0x3297, 0x3299, 0x3299, 0x1f000, 0x1f0ff, 0x1f10d, 0x1f10f,
	0x1f12f, 0x1f12f, 0x1f16c, 0x1f171, 0x1f17e, 0x1f17f, 0x1f18e, 0x1f18e,
	0x1f191, 0x1f19a, 0x1f1ad, 0x1f1e5, 0x1f201, 0x1f20f, 0x1f21a, 0x1f21a,
	0x1f22f, 0x1f22f, 0x1f232, 0x1f23a, 0x1f23c, 0x1f23f, 0x1f249, 0x1f3fa,
	0x1f400, 0x1f53d, 0x1f546, 0x1f64f, 0x1f680, 0x1f6ff, 0x1f774, 0x1f77f,
	0x1f7d5, 0x1f7ff, 0x1f80c, 0x1f80f, 0x1f848, 0x1f84f, 0x1f85a, 0x1f85f,
	0x1f888, 0x1f88f, 0x1f8ae, 0x1f8ff, 0x1f90c, 0x1f93a, 0x1f93c, 0x1f945,
	0x1f947, 0x1faff, 0x1fc00, 0x1fffd };
static const uint32_t shown_pictures[] = { 0x231a, 0x231b, 0x23e9, 0x23ec,
	0x23f0, 0x23f0, 0x23f3, 0x23f3, 0x25fd, 0x25fe, 0x2614, 0x2615, 0x2648,
	0x2653, 0x267f, 0x267f, 0x2693, 0x2693, 0x26a1, 0x26a1, 0x26aa, 0x26ab,
	0x26bd, 0x26be, 0x26c4, 0x26c5, 0x26ce, 0x26ce, 0x26d4, 0x26d4, 0x26ea,
	0x26ea, 0x26f2, 0x26f3, 0x26f5, 0x26f5, 0x26fa, 0x26fa, 0x26fd, 0x26fd,
	0x2705, 0x2705, 0x270a, 0x270b, 0x2728, 0x2728, 0x274c, 0x274c, 0x274e,
	0x274e, 0x2753, 0x2755, 0x2757, 0x2757, 0x2795, 0x2797, 0x27b0, 0x27b0,
	0x27bf, 0x27bf, 0x2b1b, 0x2b1c, 0x2b50, 0x2b50, 0x2b55, 0x2b55,
	0x1f004, 0x1f004, 0x1f0cf, 0x1f0cf, 0x1f18e, 0x1f18e, 0x1f191, 0x1f19a,
	0x1f1e6, 0x1f1ff, 0x1f201, 0x1f201, 0x1f21a, 0x1f21a, 0x1f22f, 0x1f22f,
	0x1f232, 0x1f236, 0x1f238, 0x1f23a, 0x1f250, 0x1f251, 0x1f300, 0x1f320,
	0x1f32d, 0x1f335, 0x1f337, 0x1f37c, 0x1f37e, 0x1f393, 0x1f3a0, 0x1f3ca,
	0x1f3cf, 0x1f3d3, 0x1f3e0, 0x1f3f0, 0x1f3f4, 0x1f3f4, 0x1f3f8, 0x1f43e,
	0x1f440, 0x1f440, 0x1f442, 0x1f4fc, 0x1f4ff, 0x1f53d, 0x1f54b, 0x1f54e,
	0x1f550, 0x1f567, 0x1f57a, 0x1f57a, 0x1f595, 0x1f596, 0x1f5a4, 0x1f5a4,
	0x1f5fb, 0x1f64f, 0x1f680, 0x1f6c5, 0x1f6cc, 0x1f6cc, 0x1f6d0, 0x1f6d2,
	0x1f6d5, 0x1f6d7, 0x1f6dc, 0x1f6df, 0x1f6eb, 0x1f6ec, 0x1f6f4, 0x1f6fc,
	0x1f7e0, 0x1f7eb, 0x1f7f0, 0x1f7f0, 0x1f90c, 0x1f93a, 0x1f93c, 0x1f945,
	0x1f947, 0x1f9ff, 0x1fa70, 0x1faff };

static void
set_runs(struct re *r, struct re_set *s, const uint32_t *p, int n)
{
	int i;

	for (i = 0; i < n; i++)
		set_add(r, s, p[i * 2], p[i * 2 + 1]);
}

/* Small ones, from and to */
static const uint32_t accents[] = { 0x5e, 0x5e, 0x60, 0x60, 0xa8, 0xa8, 0xaf,
	0xaf, 0xb4, 0xb4, 0xb7, 0xb8, 0x2b0, 0x34e, 0x350, 0x357, 0x35d, 0x362,
	0x374, 0x375, 0x37a, 0x37a, 0x384, 0x385, 0x483, 0x487, 0x559, 0x559,
	0x591, 0x5a1, 0x5a3, 0x5bd, 0x5bf, 0x5bf, 0x5c1, 0x5c2, 0x5c4, 0x5c4,
	0x64b, 0x652, 0x657, 0x658, 0x6df, 0x6e0, 0x6e5, 0x6e6, 0x6ea, 0x6ec,
	0x730, 0x74a, 0x7a6, 0x7b0, 0x7eb, 0x7f5, 0x818, 0x819, 0x8e3, 0x8fe,
	0x93c, 0x93c, 0x94d, 0x94d, 0x951, 0x954, 0x971, 0x971, 0x9bc, 0x9bc,
	0x9cd, 0x9cd, 0xa3c, 0xa3c, 0xa4d, 0xa4d, 0xabc, 0xabc, 0xacd, 0xacd,
	0xb3c, 0xb3c, 0xb4d, 0xb4d, 0xbcd, 0xbcd, 0xc4d, 0xc4d, 0xcbc, 0xcbc,
	0xccd, 0xccd, 0xd4d, 0xd4d, 0xdca, 0xdca, 0xe3a, 0xe3a, 0xe47, 0xe4c,
	0xe4e, 0xe4e, 0xeba, 0xeba, 0xec8, 0xecc, 0xf18, 0xf19, 0xf35, 0xf35,
	0xf37, 0xf37, 0xf39, 0xf39, 0xf3e, 0xf3f, 0xf82, 0xf84, 0xf86, 0xf87,
	0x1037, 0x1037, 0x1039, 0x103a, 0x17c9, 0x17d3, 0x1ab0, 0x1abe, 0x1cd0,
	0x1ce8, 0x1d2c, 0x1d6a, 0x1dc4, 0x1dcf, 0x1df5, 0x1dff, 0x1fbd, 0x1fbd,
	0x1fbf, 0x1fc1, 0x1fcd, 0x1fcf, 0x1fdd, 0x1fdf, 0x1fed, 0x1fef, 0x1ffd,
	0x1ffe, 0x2cef, 0x2cf1, 0x2e2f, 0x2e2f, 0x302a, 0x302f, 0x3099, 0x309c,
	0x30fc, 0x30fc, 0xa66f, 0xa66f, 0xa67c, 0xa67d, 0xa67f, 0xa67f, 0xa69c,
	0xa69d, 0xa6f0, 0xa6f1, 0xa700, 0xa721, 0xa788, 0xa78a, 0xa7f8, 0xa7f9,
	0xfb1e, 0xfb1e, 0xfe20, 0xfe2f, 0xff3e, 0xff3e, 0xff40, 0xff40, 0xff70,
	0xff70, 0xff9e, 0xff9f, 0xffe3, 0xffe3 },
    unseen[] = { 0xad, 0xad, 0x34f, 0x34f, 0x61c, 0x61c, 0x115f, 0x1160,
	0x17b4, 0x17b5, 0x180b, 0x180f, 0x200b, 0x200f, 0x202a, 0x202e, 0x2060,
	0x206f, 0x3164, 0x3164, 0xfe00, 0xfe0f, 0xfeff, 0xfeff, 0xffa0, 0xffa0,
	0xfff0, 0xfff8, 0x1d173, 0x1d17a, 0xe0000, 0xe0fff },
    chosen[] = { 0x180b, 0x180d, 0x180f, 0x180f, 0xfe00, 0xfe0f, 0xe0100,
	0xe01ef },
    joins[] = { 0x200c, 0x200d },
    ways[] = { 0x61c, 0x61c, 0x200e, 0x200f, 0x202a, 0x202e, 0x2066, 0x2069 },
    blanks[] = { 9, 13, 32, 32, 0x85, 0x85, 0x200e, 0x200f, 0x2028, 0x2029 },
    quotes[] = { 0x22, 0x22, 0x27, 0x27, 0xab, 0xab, 0xbb, 0xbb, 0x2018,
	0x201f, 0x2039, 0x203a, 0x2e42, 0x2e42, 0x300c, 0x300f, 0x301d, 0x301f,
	0xfe41, 0xfe44, 0xff02, 0xff02, 0xff07, 0xff07, 0xff62, 0xff63 },
    ends[] = { '!', '!', '.', '.', '?', '?', 0x589, 0x589, 0x61d, 0x61f, 0x6d4,
	0x6d4, 0x700, 0x702, 0x964, 0x965, 0x104a, 0x104b, 0x1362, 0x1362,
	0x1367, 0x1368, 0x203c, 0x203d, 0x2047, 0x2049, 0x2e2e, 0x2e2e, 0x3002,
	0x3002, 0xfe52, 0xfe52, 0xfe56, 0xfe57, 0xff01, 0xff01, 0xff0e, 0xff0e,
	0xff1f, 0xff1f, 0xff61, 0xff61 },
    pauses[] = { ',', ',', ':', ';', 0x37e, 0x37e, 0x387, 0x387, 0x5c3, 0x5c3,
	0x60c, 0x60c, 0x61b, 0x61b, 0x2024, 0x2024, 0x3001, 0x3001, 0xfe50,
	0xfe51, 0xfe54, 0xfe55, 0xff0c, 0xff0c, 0xff1a, 0xff1b, 0xff64, 0xff64 },
    longer[] = { 0xb7, 0xb7, 0x2d0, 0x2d1, 0x640, 0x640, 0x7fa, 0x7fa, 0xe46,
	0xe46, 0xec6, 0xec6, 0x1843, 0x1843, 0x3005, 0x3005, 0x3031, 0x3035,
	0x309d, 0x309e, 0x30fc, 0x30fe, 0xff70, 0xff70 },
    dotted[] = { 'i', 'j', 0x12f, 0x12f, 0x249, 0x249, 0x268, 0x268, 0x29d,
	0x29d, 0x2b2, 0x2b2, 0x3f3, 0x3f3, 0x456, 0x456, 0x458, 0x458, 0x1ecb,
	0x1ecb },
    before[] = { 0xe40, 0xe44, 0xec0, 0xec4, 0xaab5, 0xaab6, 0xaab9, 0xaab9 },
    roots[] = { 0x2e80, 0x2e99, 0x2e9b, 0x2ef3, 0x2f00, 0x2fd5 },
    ideas[] = { 0x3400, 0x4dbf, 0x4e00, 0x9fff, 0xfa0e, 0xfa0f, 0x20000,
	0x2a6df, 0x2a700, 0x2ebe0, 0x30000, 0x323af },
    pairs[] = { 0x2ff0, 0x2ff1, 0x2ff4, 0x2ffd }, threes[] = { 0x2ff2, 0x2ff3 },
    olds[] = { 0x149, 0x149, 0x673, 0x673, 0xf77, 0xf77, 0xf79, 0xf79, 0x17a3,
	0x17a4, 0x206a, 0x206f, 0x2329, 0x232a },
    nobodys[] = { 0xfdd0, 0xfdef, 0xfffe, 0xffff, 0x1fffe, 0x1ffff, 0x2fffe,
	0x2ffff, 0x3fffe, 0x3ffff, 0x4fffe, 0x4ffff, 0x5fffe, 0x5ffff, 0x6fffe,
	0x6ffff, 0x7fffe, 0x7ffff, 0x8fffe, 0x8ffff, 0x9fffe, 0x9ffff, 0xafffe,
	0xaffff, 0xbfffe, 0xbffff, 0xcfffe, 0xcffff, 0xdfffe, 0xdffff, 0xefffe,
	0xeffff, 0xffffe, 0xfffff, 0x10fffe, 0x10ffff };
#define SMALL(short_name, name, v) { short_name, name, v, COUNT(v) / 2 }
static const struct {
	const char *name, *long_name;
	const uint32_t *v;
	int n;
} small_props[] = {
	SMALL("Dia", "Diacritic", accents),
	SMALL("DI", "Default_Ignorable_Code_Point", unseen),
	SMALL("VS", "Variation_Selector", chosen),
	SMALL("Join_C", "Join_Control", joins),
	SMALL("Bidi_C", "Bidi_Control", ways),
	SMALL("Pat_WS", "Pattern_White_Space", blanks),
	SMALL("QMark", "Quotation_Mark", quotes),
	SMALL("STerm", "Sentence_Terminal", ends),
	SMALL("Ext", "Extender", longer),
	SMALL("SD", "Soft_Dotted", dotted),
	SMALL("LOE", "Logical_Order_Exception", before),
	SMALL("Radical", "Radical", roots),
	SMALL("UIdeo", "Unified_Ideograph", ideas),
	SMALL("IDSB", "IDS_Binary_Operator", pairs),
	SMALL("IDST", "IDS_Trinary_Operator", threes),
	SMALL("Dep", "Deprecated", olds),
	SMALL("NChar", "Noncharacter_Code_Point", nobodys),
};

static bool
set_property(struct re *r, struct re_set *s, const char *name)
{
	static const struct { const char *name, *long_name, *which; } cats[] =
	    {
		{ "L", "Letter", "L" }, { "Lu", "Uppercase_Letter", "Lu" },
		{ "Ll", "Lowercase_Letter", "Ll" }, { "Lt",
		"Titlecase_Letter", "Lt" }, { "LC", "Cased_Letter", "Lu,Ll,Lt"
		}, { "Lm", "Modifier_Letter", "Lm" }, { "Lo", "Other_Letter",
		"Lo" }, { "M", "Mark", "M" }, { "M", "Combining_Mark", "M" }, {
		"Mn", "Nonspacing_Mark", "Mn" }, { "Mc", "Spacing_Mark", "Mc"
		}, { "Me", "Enclosing_Mark", "Me" }, { "N", "Number", "N" }, {
		"Nd", "Decimal_Number", "Nd" }, { "Nd", "digit", "Nd" }, {
		"Nl", "Letter_Number", "Nl" }, { "No", "Other_Number", "No" },
		{ "P", "Punctuation", "P" }, { "P", "punct", "P" }, { "Pc",
		"Connector_Punctuation", "Pc" }, { "Pd", "Dash_Punctuation",
		"Pd" }, { "Ps", "Open_Punctuation", "Ps" }, { "Pe",
		"Close_Punctuation", "Pe" }, { "Pi", "Initial_Punctuation",
		"Pi" }, { "Pf", "Final_Punctuation", "Pf" }, { "Po",
		"Other_Punctuation", "Po" }, { "S", "Symbol", "S" }, { "Sm",
		"Math_Symbol", "Sm" }, { "Sc", "Currency_Symbol", "Sc" }, {
		"Sk", "Modifier_Symbol", "Sk" }, { "So", "Other_Symbol", "So"
		}, { "Z", "Separator", "Z" }, { "Zs", "Space_Separator", "Zs"
		}, { "Zl", "Line_Separator", "Zl" }, { "Zp",
		"Paragraph_Separator", "Zp" }, { "C", "Other", "C" }, { "Cc",
		"Control", "Cc" }, { "Cc", "cntrl", "Cc" }, { "Cf", "Format",
		"Cf" }, { "Cs", "Surrogate", "Cs" }, { "Co", "Private_Use",
		"Co" }, { "Cn", "Unassigned", "Cn" } }, props[] = {
		{ "Alpha", "Alphabetic", "L,Nl" }, { "Lower", "Lowercase",
		"Ll" }, { "Upper", "Uppercase", "Lu" }, { "IDS", "ID_Start",
		"L,Nl" }, { "XIDS", "XID_Start", "L,Nl" }, { "IDC",
		"ID_Continue", "L,Nl,Mn,Mc,Nd,Pc" }, { "XIDC", "XID_Continue",
		"L,Nl,Mn,Mc,Nd,Pc" }, { "Cased", "Cased", "Lu,Ll,Lt" }, {
		"Math", "Math", "Sm" }, { "Dash", "Dash", "Pd" }, { "CI",
		"Case_Ignorable", "Mn,Me,Cf,Lm,Sk" }, { "Gr_Ext",
		"Grapheme_Extend", "Mn,Me" }, { "Gr_Base", "Grapheme_Base",
		"L,Mc,N,P,S,Zs" }, { "CWL", "Changes_When_Lowercased", "Lu,Lt"
		}, { "CWU", "Changes_When_Uppercased", "Ll" }, { "CWT",
		"Changes_When_Titlecased", "Ll" }, { "CWCF",
		"Changes_When_Casefolded", "Lu,Lt" }, { "CWCM",
		"Changes_When_Casemapped", "Lu,Ll,Lt" }, { "CWKCF",
		"Changes_When_NFKC_Casefolded", "Lu,Lt" }, { "Pat_Syn",
		"Pattern_Syntax", "P,S" }, { "Bidi_M", "Bidi_Mirrored",
		"Ps,Pe,Pi,Pf" } };
	static const struct { const char *code, *name; } short_names[] = {
		{ "Latn", "Latin" }, { "Grek", "Greek" }, { "Cyrl", "Cyrillic"
		}, { "Hani", "Han" }, { "Hira", "Hiragana" }, { "Kana",
		"Katakana" }, { "Hang", "Hangul" }, { "Arab", "Arabic" }, {
		"Hebr", "Hebrew" }, { "Deva", "Devanagari" }, { "Armn",
		"Armenian" }, { "Geor", "Georgian" }, { "Beng", "Bengali" }, {
		"Syrc", "Syriac" }, { "Thaa", "Thaana" }, { "Guru", "Gurmukhi"
		}, { "Gujr", "Gujarati" }, { "Orya", "Oriya" }, { "Taml",
		"Tamil" }, { "Telu", "Telugu" }, { "Knda", "Kannada" }, {
		"Mlym", "Malayalam" }, { "Sinh", "Sinhala" }, { "Laoo", "Lao"
		}, { "Tibt", "Tibetan" }, { "Mymr", "Myanmar" }, { "Ethi",
		"Ethiopic" }, { "Cher", "Cherokee" }, { "Ogam", "Ogham" }, {
		"Runr", "Runic" }, { "Khmr", "Khmer" }, { "Mong", "Mongolian"
		}, { "Bopo", "Bopomofo" }, { "Yiii", "Yi" }, { "Goth",
		"Gothic" }, { "Copt", "Coptic" }, { "Qaac", "Coptic" }, {
		"Tfng", "Tifinagh" }, { "Glag", "Glagolitic" }, { "Java",
		"Javanese" }, { "Bali", "Balinese" }, { "Vaii", "Vai" }, {
		"Nkoo", "Nko" }, { "Samr", "Samaritan" }, { "Mand", "Mandaic"
		}, { "Brai", "Braille" }, { "Zyyy", "Common" }, { "Zinh",
		"Inherited" }, { "Qaai", "Inherited" } };
	/* Marks for letters of all kinds */
	static const uint32_t shared[] = { 0x300, 0x36f, 0x485, 0x486, 0x64b,
		0x655, 0x670, 0x670, 0x951, 0x954, 0x1ab0, 0x1ace, 0x1cd0,
		0x1cd2, 0x1cd4, 0x1ce0, 0x1ce2, 0x1ce8, 0x1dc0, 0x1dff, 0x200c,
		0x200d, 0x20d0, 0x20f0, 0x302a, 0x302d, 0x3099, 0x309a, 0xfe00,
		0xfe0f, 0xfe20, 0xfe2d, 0xe0100, 0xe01ef };
	const char *eq = strchr(name, '='), *v = eq != NULL ? eq + 1 : name;
	const uint32_t *runs;
	int i, n;

	if (eq != NULL && (starts(name, "Script=") || starts(name, "sc=") ||
	    starts(name, "Script_Extensions=") || starts(name, "scx="))) {
		for (i = 0; i < COUNT(short_names); i++)
			if (strcmp(v, short_names[i].code) == 0)
				v = short_names[i].name;
		if (strcmp(v, "Inherited") == 0) {
			set_runs(r, s, shared, COUNT(shared) / 2);
			return true;
		}
		if (strcmp(v, "Common") == 0) {	/* what's in no other */
			set_category(r, s, "Cn,Co");
			set_runs(r, s, shared, COUNT(shared) / 2);
			for (i = 0; (runs = js_script_nth(i, &n)) != NULL; i++)
				set_runs(r, s, runs, n);
			set_not(r, s);
			return true;
		}
		runs = js_script(v, &n);
		if (runs == NULL)
			return false;
		set_runs(r, s, runs, n);
		return true;
	}
	if (eq != NULL && strncmp(name, "gc=", 3) != 0 && strncmp(name,
	    "General_Category=", 17) != 0)
		return false;
	for (i = 0; i < COUNT(cats); i++)
		if (strcmp(v, cats[i].name) == 0 || strcmp(v,
		    cats[i].long_name) == 0) {
			set_category(r, s, cats[i].which);
			return true;
		}
	if (eq != NULL)
		return false;
	for (i = 0; i < COUNT(props); i++)
		if (strcmp(v, props[i].name) == 0 || strcmp(v,
		    props[i].long_name) == 0) {
			set_category(r, s, props[i].which);
			return true;
		}
	for (i = 0; i < COUNT(small_props); i++)
		if (strcmp(v, small_props[i].name) == 0 || strcmp(v,
		    small_props[i].long_name) == 0) {
			set_runs(r, s, small_props[i].v, small_props[i].n);
			return true;
		}
	if (strcmp(v, "Any") == 0)
		set_add(r, s, 0, 0x10ffff);
	else if (strcmp(v, "Term") == 0 || strcmp(v, "Terminal_Punctuation") ==
	    0) {
		set_runs(r, s, ends, COUNT(ends) / 2);
		set_runs(r, s, pauses, COUNT(pauses) / 2);
	} else if (strcmp(v, "ASCII") == 0)
		set_add(r, s, 0, 127);
	else if (strcmp(v, "Assigned") == 0) {
		set_category(r, s, "Cn");
		set_not(r, s);
	} else if (strcmp(v, "ASCII_Hex_Digit") == 0 || strcmp(v, "AHex") == 0
	    || strcmp(v, "Hex_Digit") == 0 || strcmp(v, "Hex") == 0) {
		set_add(r, s, '0', '9');
		set_add(r, s, 'A', 'F');
		set_add(r, s, 'a', 'f');
	} else if (strcmp(v, "White_Space") == 0 || strcmp(v, "space") == 0)
		set_spaces(r, s);
	else if (strcmp(v, "Ideographic") == 0 || strcmp(v, "Ideo") == 0)
		set_runs(r, s, runs = js_script("Han", &n), n);
	else if (strcmp(v, "Extended_Pictographic") == 0 || strcmp(v, "ExtPict")
	    == 0)
		set_runs(r, s, pictures, COUNT(pictures) / 2);
	else if (strcmp(v, "Emoji") == 0 || (r->v && (strcmp(v, "RGI_Emoji") ==
	    0 || strcmp(v, "Basic_Emoji") == 0))) {
		set_runs(r, s, pictures, COUNT(pictures) / 2);
		set_add(r, s, '#', '#');
		set_add(r, s, '*', '*');
		set_add(r, s, '0', '9');
		set_add(r, s, 0x1f1e6, 0x1f1ff);
		set_add(r, s, 0x1f3fb, 0x1f3ff);
	} else if (strcmp(v, "Emoji_Presentation") == 0 || strcmp(v, "EPres")
	    == 0) {
		set_runs(r, s, shown_pictures, COUNT(shown_pictures) / 2);
		set_add(r, s, 0x1f3fb, 0x1f3ff);
	} else if (strcmp(v, "Emoji_Modifier") == 0 || strcmp(v, "EMod") == 0)
		set_add(r, s, 0x1f3fb, 0x1f3ff);
	else if (strcmp(v, "Regional_Indicator") == 0 || strcmp(v, "RI") == 0)
		set_add(r, s, 0x1f1e6, 0x1f1ff);
	else if (strcmp(v, "Emoji_Component") == 0 || strcmp(v, "EComp") ==
	    0) {
		set_add(r, s, '#', '#');
		set_add(r, s, '*', '*');
		set_add(r, s, '0', '9');
		set_add(r, s, 0x200d, 0x200d);
		set_add(r, s, 0x20e3, 0x20e3);
		set_add(r, s, 0xfe0f, 0xfe0f);
		set_add(r, s, 0x1f1e6, 0x1f1ff);
		set_add(r, s, 0x1f3fb, 0x1f3ff);
		set_add(r, s, 0xe0020, 0xe007f);
	} else
		return false;
	return true;
}

/* ---- From text to a tree ---- */

_Noreturn static void
bad(struct re *r, const char *why)
{
	js_fail(r->J, P_SYNTAX_ERROR, "Invalid regular expression: /%s/: %s",
	    js_utf8(r->J, js_part(r->J, js_from_str(r->s), 0, r->n < 100 ? r->n
	    : 100), NULL), why);
}

static int
look(const struct re *r, uint32_t ahead)
{
	return r->i + ahead < r->n ? (int)js_unit_at(r->s, r->i + ahead) : -1;
}

static bool
eat(struct re *r, int c)
{
	if (look(r, 0) != c)
		return false;
	r->i++;
	return true;
}

/* The next character: with /u, two halves are one */
static uint32_t
take(struct re *r, bool whole)
{
	uint32_t c = (uint32_t)look(r, 0), d;

	r->i++;
	if (whole && (c & 0xfc00) == 0xd800 && look(r, 0) >= 0 && ((d =
	    (uint32_t)look(r, 0)) & 0xfc00) == 0xdc00) {
		r->i++;
		c = 0x10000 + ((c & 0x3ff) << 10) + (d & 0x3ff);
	}
	return c;
}

static struct re_node *
node(struct re *r, enum re_kind kind)
{
	struct re_node *k = arena_get(&r->mem, sizeof(*k));

	k->kind = kind;
	k->flags = r->flags;
	k->name = JS_UNDEF;
	return k;
}

static int
hex_at(const struct re *r, uint32_t at)
{
	int c = look(r, at);

	return c >= 0 && c < 128 ? hex_digit(c) : -1;
}

/* After \u. False if it isn't one. */
static bool
unicode_escape(struct re *r, bool u, uint32_t *c)
{
	uint32_t i, v = 0;

	if (u && look(r, 0) == '{') {
		for (i = 1; hex_at(r, i) >= 0 && v <= 0x10ffff; i++)
			v = v * 16 + (uint32_t)hex_at(r, i);
		if (i == 1 || look(r, i) != '}' || v > 0x10ffff)
			return false;
		r->i += i + 1;
		*c = v;
		return true;
	}
	for (i = 0; i < 4; i++) {
		if (hex_at(r, i) < 0)
			return false;
		v = v * 16 + (uint32_t)hex_at(r, i);
	}
	r->i += 4;
	if (u && (v & 0xfc00) == 0xd800 && look(r, 0) == '\\' && look(r, 1) ==
	    'u') {
		uint32_t was = r->i, d;

		r->i += 2;
		if (look(r, 0) != '{' && unicode_escape(r, false, &d) && (d &
		    0xfc00) == 0xdc00)
			v = 0x10000 + ((v & 0x3ff) << 10) + (d & 0x3ff);
		else
			r->i = was;
	}
	*c = v;
	return true;
}

/* \d and others that stand for many. False if it isn't one. */
static bool
class_escape(struct re *r, struct re_set *s)
{
	int c = look(r, 0);
	struct re_set t = { 0 };

	switch (c) {
	case 'd': case 'D':
		set_digits(r, &t);
		break;
	case 's': case 'S':
		set_spaces(r, &t);
		break;
	case 'w': case 'W':
		set_words(r, &t);
		break;
	case 'p': case 'P': {
		char name[80];
		uint32_t i;

		if (!r->u)
			return false;
		if (look(r, 1) != '{')
			bad(r, "Invalid property name");
		for (i = 2; look(r, i) > 0 && look(r, i) != '}' && look(r, i) <
		    128 && i < 70; i++)
			name[i - 2] = (char)look(r, i);
		name[i - 2] = '\0';
		if (look(r, i) != '}' || !set_property(r, &t, name))
			bad(r, "Invalid property name");
		r->i += i;
		break;
	}
	default:
		return false;
	}
	r->i++;
	if (is_alpha(c) && c < 'a')
		set_not(r, &t);
	set_join(r, s, &t);
	return true;
}

/* A character after \ */
static uint32_t
char_escape(struct re *r, bool in_class)
{
	uint32_t c;
	int k = look(r, 0);

	if (k < 0)
		bad(r, "\\ at end of pattern");
	switch (k) {
	case 't': r->i++; return '\t';
	case 'n': r->i++; return '\n';
	case 'v': r->i++; return '\v';
	case 'f': r->i++; return '\f';
	case 'r': r->i++; return '\r';
	case 'b':
		if (in_class) {
			r->i++;
			return '\b';
		}
		break;
	case '-':
		if (in_class && r->u) {
			r->i++;
			return '-';
		}
		break;
	case 'c':
		k = look(r, 1);
		if (k >= 0 && k < 128 && (is_alpha(k) || (in_class && !r->u &&
		    (is_digit(k) || k == '_')))) {
			r->i += 2;
			return (uint32_t)k & 31;
		}
		if (r->u)
			bad(r, "Invalid unicode escape");
		return '\\';			/* and the c comes next */
	case 'x':
		if (hex_at(r, 1) >= 0 && hex_at(r, 2) >= 0) {
			c = (uint32_t)(hex_at(r, 1) * 16 + hex_at(r, 2));
			r->i += 3;
			return c;
		}
		if (r->u)
			bad(r, "Invalid escape");
		r->i++;
		return 'x';
	case 'u':
		r->i++;
		if (unicode_escape(r, r->u, &c))
			return c;
		if (r->u)
			bad(r, "Invalid Unicode escape");
		return 'u';
	case '0': case '1': case '2': case '3': case '4': case '5': case '6':
	case '7':
		if (r->u) {
			if (k != '0' || (look(r, 1) >= '0' && look(r, 1) <=
			    '9'))
				bad(r, in_class ? "Invalid class escape" :
				    "Invalid decimal escape");
			r->i++;
			return 0;
		}
		for (c = 0; look(r, 0) >= '0' && look(r, 0) <= '7' && c * 8 +
		    (uint32_t)look(r, 0) - '0' < 256; r->i++)
			c = c * 8 + (uint32_t)look(r, 0) - '0';
		return c;
	}
	if (r->u && (k >= 128 || strchr("^$\\.*+?()[]{}|/", k) == NULL ||
	    k == 0))
		bad(r, "Invalid escape");
	if (!r->u && r->named && k == 'k')
		bad(r, "Invalid named reference");
	return take(r, r->u);
}

static void class_v(struct re *r, struct re_set *s, bool *more);

/* One thing in [ ]: true if it was a set */
static bool
class_part(struct re *r, struct re_set *s, uint32_t *c)
{
	if (look(r, 0) < 0)
		bad(r, "Unterminated character class");
	if (r->v && look(r, 0) == '[') {
		struct re_set t = { 0 };
		bool more = false;

		class_v(r, &t, &more);
		set_join(r, s, &t);
		return true;
	}
	if (eat(r, '\\')) {
		if (r->v && look(r, 0) == 'q' && look(r, 1) == '{') {
			r->i += 2;
			while (!eat(r, '}')) {
				uint32_t k;

				if (look(r, 0) < 0)
					bad(r, "Invalid escape");
				k = eat(r, '\\') ? char_escape(r, true) :
				    take(r, true);
				if (look(r, 0) != '|' && look(r, 0) != '}')
					bad(r, "Strings in classes aren't "
					    "supported");
				eat(r, '|');
				set_add(r, s, k, k);
			}
			set_sort(s);
			return true;
		}
		if (class_escape(r, s))
			return true;
		if (r->v && look(r, 0) > 0 && look(r, 0) < 128 && strchr(
		    "&-!#%,:;<=>@`~", look(r, 0)) != NULL) {
			*c = take(r, true);
			return false;
		}
		*c = char_escape(r, true);
		return false;
	}
	if (r->v && look(r, 0) < 128 && strchr("()[]{}/-|", look(r, 0)) !=
	    NULL)
		bad(r, "Invalid character in character class");
	*c = take(r, r->u);
	return false;
}

/* The [ is next. With the flag v, sets can be combined. */
static void
class_v(struct re *r, struct re_set *s, bool *more)
{
	bool not, first = true;

	(void)more;
	if (++r->deep > 200)
		bad(r, "Regular expression too large");
	r->i++;
	not = eat(r, '^');
	while (!eat(r, ']')) {
		uint32_t a = 0, b = 0;
		struct re_set t = { 0 };

		if (look(r, 0) < 0)
			bad(r, "Unterminated character class");
		if (r->v && !first && ((look(r, 0) == '&' && look(r, 1) == '&')
		    || (look(r, 0) == '-' && look(r, 1) == '-'))) {
			bool without = look(r, 0) == '-';

			r->i += 2;
			if (!class_part(r, &t, &a))
				set_add(r, &t, a, a);
			if (r->flags & RE_I) {
				set_fold(r, s);
				set_fold(r, &t);
			}
			set_both(r, s, &t, without);
			continue;
		}
		first = false;
		if (class_part(r, &t, &a)) {
			set_join(r, s, &t);
			if (!r->v && look(r, 0) == '-' && look(r, 1) != ']') {
				if (r->u)
					bad(r, "Invalid character class");
				r->i++;
				set_add(r, s, '-', '-');
			}
			continue;
		}
		if (look(r, 0) == '-' && look(r, 1) != ']' && !(r->v &&
		    look(r, 1) == '-')) {
			r->i++;
			if (class_part(r, &t, &b)) {
				if (r->u)
					bad(r, "Invalid character class");
				set_add(r, s, a, a);
				set_add(r, s, '-', '-');
				set_join(r, s, &t);
				continue;
			}
			if (a > b)
				bad(r, "Range out of order in character "
				    "class");
			set_add(r, s, a, b);
		} else
			set_add(r, s, a, a);
	}
	set_sort(s);
	if (r->flags & RE_I)
		set_fold(r, s);
	if (not)
		set_not(r, s);
	r->deep--;
}

static jsv
group_name(struct re *r)
{
	js *J = r->J;
	uint16_t *p = js_bytes(J, (r->n - r->i + 2) * 2);
	uint32_t n = 0;

	while (!eat(r, '>')) {
		uint32_t c;
		const char *k;

		if (look(r, 0) < 0)
			bad(r, "Invalid capture group name");
		if (eat(r, '\\')) {
			if (!eat(r, 'u') || !unicode_escape(r, true, &c))
				bad(r, "Invalid Unicode escape");
		} else
			c = take(r, true);
		k = js_category(c);
		if (!(c == '$' || c == '_' || k[0] == 'L' || strcmp(k, "Nl") ==
		    0 || (n > 0 && (k[0] == 'M' || strcmp(k, "Nd") == 0 ||
		    strcmp(k, "Pc") == 0 || c == 0x200c || c == 0x200d))))
			bad(r, "Invalid capture group name");
		if (c > 0xffff) {
			p[n++] = (uint16_t)(0xd7c0 + (c >> 10));
			c = 0xdc00 | (c & 0x3ff);
		}
		p[n++] = (uint16_t)c;
	}
	if (n == 0)
		bad(r, "Invalid capture group name");
	return js_atom(J, js_units(J, p, n));
}

/* A number, or false */
static bool
number(struct re *r, uint32_t *out)
{
	uint64_t v = 0;

	if (look(r, 0) < '0' || look(r, 0) > '9')
		return false;
	while (look(r, 0) >= '0' && look(r, 0) <= '9')
		if ((v = v * 10 + (uint64_t)look(r, 0) - '0') > UINT32_MAX - 1)
			v = UINT32_MAX - 1, r->i++;
		else
			r->i++;
	*out = (uint32_t)v;
	return true;
}

static struct re_node *alternatives(struct re *r, bool back);

static int
modifiers(struct re *r)
{
	int f = 0, k;

	while ((k = look(r, 0)) == 'i' || k == 'm' || k == 's') {
		int bit = k == 'i' ? RE_I : k == 'm' ? RE_M : RE_S;

		if (f & bit)
			bad(r, "Invalid group");
		f |= bit;
		r->i++;
	}
	return f;
}

static struct re_node *
group(struct re *r, bool back)
{
	struct re_node *k;
	int was = r->flags;

	if (!eat(r, '?')) {
		k = node(r, RN_GROUP);
		k->c = ++r->ncaps;
		k->a = alternatives(r, back);
		goto end;
	}
	if (eat(r, ':'))
		k = alternatives(r, back);
	else if (look(r, 0) == '=' || look(r, 0) == '!') {
		k = node(r, RN_LOOK);
		k->not = look(r, 0) == '!';
		r->i++;
		k->a = alternatives(r, false);
	} else if (look(r, 0) == '<' && (look(r, 1) == '=' || look(r, 1) ==
	    '!')) {
		k = node(r, RN_LOOK);
		k->not = look(r, 1) == '!';
		k->back = true;
		r->i += 2;
		k->a = alternatives(r, true);
	} else if (eat(r, '<')) {
		k = node(r, RN_GROUP);
		k->name = group_name(r);
		k->c = ++r->ncaps;
		js_push(r->J, r->names, k->name);
		js_push(r->J, r->names, js_num(k->c));
		k->a = alternatives(r, back);
	} else {
		int on = modifiers(r), off = 0;
		bool minus = eat(r, '-');

		if (minus)
			off = modifiers(r);
		if ((on & off) != 0 || (on | off) == 0 || !eat(r, ':'))
			bad(r, "Invalid group");
		r->flags = (r->flags | on) & ~off;
		k = alternatives(r, back);
		r->flags = was;
	}
end:
	if (!eat(r, ')'))
		bad(r, "Unterminated group");
	return k;
}

static struct re_node *
atom(struct re *r, bool back)
{
	struct re_node *k;
	int c = look(r, 0);
	uint32_t was, v;

	switch (c) {
	case '^': case '$':
		r->i++;
		return node(r, c == '^' ? RN_BOL : RN_EOL);
	case '(':
		r->i++;
		if (++r->deep > 200)
			bad(r, "Regular expression too large");
		k = group(r, back);
		r->deep--;
		return k;
	case '.':
		r->i++;
		return node(r, RN_ANY);
	case '[': {
		bool more = false;

		k = node(r, RN_SET);
		class_v(r, &k->set, &more);
		return k;
	}
	case '*': case '+': case '?':
		bad(r, "Nothing to repeat");
	case '{':
		if (r->u)
			bad(r, "Nothing to repeat");
		was = r->i++;
		if (number(r, &v)) {
			eat(r, ',');
			number(r, &v);
			if (eat(r, '}'))
				bad(r, "Nothing to repeat");
		}
		r->i = was;
		break;
	case ']': case '}':
		if (r->u)
			bad(r, "Lone quantifier brackets");
		break;
	case '\\':
		r->i++;
		c = look(r, 0);
		if (c == 'b' || c == 'B') {
			r->i++;
			k = node(r, RN_WORD);
			k->not = c == 'B';
			return k;
		}
		if (c == 'k' && (r->u || r->named)) {
			r->i++;
			if (!eat(r, '<'))
				bad(r, "Invalid named reference");
			k = node(r, RN_BACK);
			k->name = group_name(r);
			return k;
		}
		if (c >= '1' && c <= '9') {
			was = r->i;
			number(r, &v);
			if (r->u || v <= r->min_caps) {
				k = node(r, RN_BACK);
				k->c = v;
				return k;
			}
			r->i = was;
			if (c >= '8') {
				r->i++;
				k = node(r, RN_CHAR);
				k->c = (uint32_t)c;
				return k;
			}
		}
		k = node(r, RN_SET);
		if (class_escape(r, &k->set)) {
			if (r->flags & RE_I)
				set_fold(r, &k->set);
			return k;
		}
		k->kind = RN_CHAR;
		k->c = char_escape(r, false);
		return k;
	}
	k = node(r, RN_CHAR);
	k->c = take(r, r->u);
	return k;
}

static struct re_node *
sequence(struct re *r, bool back)
{
	struct re_node *first = NULL, **last = &first, *seq;

	while (look(r, 0) >= 0 && look(r, 0) != '|' && look(r, 0) != ')') {
		uint32_t cap = r->ncaps, min = 1, max = 1, was;
		struct re_node *k = atom(r, back);
		int c = look(r, 0);
		bool repeat = true;

		if (c == '*' || c == '+' || c == '?') {
			r->i++;
			min = c == '+';
			max = c == '?' ? 1 : UINT32_MAX;
		} else if (c == '{') {
			was = r->i++;
			if (number(r, &min)) {
				max = min;
				if (eat(r, ',') && !number(r, &max))
					max = UINT32_MAX;
				if (!eat(r, '}'))
					repeat = false;
				else if (min > max)
					bad(r, "numbers out of order in {} "
					    "quantifier");
			} else
				repeat = false;
			if (!repeat) {
				if (r->u)
					bad(r, "Incomplete quantifier");
				r->i = was;
			}
		} else
			repeat = false;
		if (repeat) {
			struct re_node *l = node(r, RN_LOOP);

			if (k->kind == RN_BOL || k->kind == RN_EOL || k->kind
			    == RN_WORD || (k->kind == RN_LOOK && (k->back ||
			    r->u)))
				bad(r, "Nothing to repeat");
			l->min = min;
			l->max = max;
			l->lazy = eat(r, '?');
			l->cap = cap + 1;
			l->cap_end = r->ncaps + 1;
			l->a = k;
			k = l;
		}
		if (back) {			/* the last one first */
			k->next = first;
			first = k;
		} else {
			*last = k;
			last = &k->next;
		}
	}
	if (first != NULL && first->next == NULL)
		return first;
	seq = node(r, first == NULL ? RN_EMPTY : RN_SEQ);
	seq->a = first;
	return seq;
}

static struct re_node *
alternatives(struct re *r, bool back)
{
	struct re_node *alt, **last, *k = sequence(r, back);

	if (look(r, 0) != '|')
		return k;
	alt = node(r, RN_ALT);
	last = &alt->a;
	for (;;) {
		/* One may be in the list of a sequence already: wrap it. */
		struct re_node *w = node(r, RN_SEQ);

		w->a = k;
		*last = w;
		last = &w->next;
		if (!eat(r, '|'))
			return alt;
		k = sequence(r, back);
	}
}

/* ---- From the tree to instructions ---- */

static uint32_t
out(struct re *r, uint32_t w)
{
	if (r->nout == r->room) {
		r->room = r->room * 2 + 256;
		r->out = xrealloc(r->out, r->room * sizeof(*r->out));
	}
	if (r->nout > 4000000)
		bad(r, "Regular expression too large");
	r->out[r->nout] = w;
	return r->nout++;
}

/* A set in the middle of the code: how many words come, which of the first 256
 * are in it, and runs. */
static void
out_set(struct re *r, struct re_set *s)
{
	uint32_t i, c, bits[8] = { 0 };

	set_sort(s);
	out(r, 9 + s->n * 2);
	for (i = 0; i < s->n; i++)
		for (c = s->r[i * 2]; c <= s->r[i * 2 + 1] && c < 256; c++)
			bits[c / 32] |= 1u << (c % 32);
	for (i = 0; i < 8; i++)
		out(r, bits[i]);
	for (i = 0; i < s->n * 2; i++)
		out(r, s->r[i]);
}

static bool
one_char(const struct re_node *k)
{
	return k->kind == RN_CHAR || k->kind == RN_ANY || k->kind == RN_SET;
}

static void
out_char(struct re *r, struct re_node *k, uint32_t mode)
{
	if (k->kind == RN_CHAR) {
		if ((k->flags & RE_I) && (js_lower(k->c) != k->c ||
		    js_upper(k->c) != k->c || fold(k->c, r->u) != k->c)) {
			out(r, R_CHARI | mode);
			out(r, fold(k->c, r->u));
		} else {
			out(r, R_CHAR | mode);
			out(r, k->c);
		}
	} else if (k->kind == RN_ANY)
		out(r, (k->flags & RE_S ? R_ALL : R_ANY) | mode);
	else {
		out(r, R_SET | mode);
		out_set(r, &k->set);
	}
}

static void
code(struct re *r, struct re_node *k, uint32_t mode)
{
	struct re_node *p;
	uint32_t at, at2;

	if (++r->deep > 2000)
		bad(r, "Regular expression too large");
	switch (k->kind) {
	case RN_EMPTY:
		break;
	case RN_CHAR: case RN_ANY: case RN_SET:
		out_char(r, k, mode);
		break;
	case RN_SEQ:
		for (p = k->a; p != NULL; p = p->next)
			code(r, p, mode);
		break;
	case RN_ALT: {
		uint32_t ends = 0;

		for (p = k->a; p != NULL; p = p->next) {
			if (p->next == NULL) {
				code(r, p, mode);
				break;
			}
			out(r, R_TRY);
			at = out(r, 0);
			code(r, p, mode);
			out(r, R_JMP);
			ends = out(r, ends);	/* a chain of them */
			r->out[at] = r->nout;
		}
		while (ends != 0) {
			at = r->out[ends];
			r->out[ends] = r->nout;
			ends = at;
		}
		break;
	}
	case RN_GROUP:
		out(r, R_SAVE);
		out(r, k->c * 2 + ((mode & BACKWARDS) != 0));
		code(r, k->a, mode);
		out(r, R_SAVE);
		out(r, k->c * 2 + ((mode & BACKWARDS) == 0));
		break;
	case RN_LOOP: {
		uint32_t reg;

		if (k->max == 0)
			break;
		if (one_char(k->a)) {
			out(r, R_RUN | mode);
			out(r, k->min);
			out(r, k->max);
			out(r, k->lazy);
			at = out(r, 0);
			out_char(r, k->a, mode);
			r->out[at] = r->nout;
			break;
		}
		if (k->min == 0 && k->max == 1 && k->cap == k->cap_end &&
		    !k->lazy && k->a->kind == RN_SEQ) {
			/* Without a counter: but it may not be empty. */
			reg = r->nregs++;
			out(r, R_TRY);
			at = out(r, 0);
			out(r, R_ENTER);
			out(r, reg);
			out(r, UINT32_MAX);
			code(r, k->a, mode);
			out(r, R_EMPTY);
			out(r, reg);
			out(r, UINT32_MAX);
			out(r, 0);
			r->out[at] = r->nout;
			break;
		}
		reg = r->nregs;
		r->nregs += 2;			/* how often, and from where */
		out(r, R_SETC);
		out(r, reg);
		at = r->nout;
		out(r, R_LOOP);
		out(r, reg);
		out(r, k->min);
		out(r, k->max);
		out(r, k->lazy);
		at2 = out(r, 0);
		out(r, R_ENTER);
		out(r, reg + 1);
		out(r, reg);
		if (k->cap < k->cap_end) {
			out(r, R_CLEAR);
			out(r, k->cap * 2);
			out(r, k->cap_end * 2);
		}
		code(r, k->a, mode);
		out(r, R_EMPTY);
		out(r, reg + 1);
		out(r, reg);
		out(r, k->min);
		out(r, R_JMP);
		out(r, at);
		r->out[at2] = r->nout;
		break;
	}
	case RN_BOL:
		out(r, k->flags & RE_M ? R_BOLM : R_BOL);
		break;
	case RN_EOL:
		out(r, k->flags & RE_M ? R_EOLM : R_EOL);
		break;
	case RN_WORD:
		out(r, (k->not ? R_NWORD : R_WORD) | (r->u && (k->flags & RE_I)
		    ? FOLD : 0));
		break;
	case RN_LOOK:
		out(r, R_LOOK | (k->not ? NEGATED : 0));
		at = out(r, 0);
		code(r, k->a, (mode & UNIT) | (k->back ? BACKWARDS : 0));
		out(r, R_MATCH);
		r->out[at] = r->nout;
		break;
	case RN_BACK: {
		uint32_t i, count = 0;

		out(r, R_BACK | mode | (k->flags & RE_I ? FOLD : 0));
		at = out(r, 0);
		if (k->name == JS_UNDEF) {
			if (k->c > r->ncaps)
				bad(r, "Invalid escape");
			out(r, k->c);
			count = 1;
		} else
			for (i = 0; i < r->names->n; i += 2)
				if (r->names->v[i] == k->name) {
					out(r, (uint32_t)js_double(
					    r->names->v[i + 1]));
					count++;
				}
		if (count == 0)
			bad(r, "Invalid named capture referenced");
		r->out[at] = count;
		break;
	}
	}
	r->deep--;
}

/* What it can begin with: false if it may also be nothing. Bit 8 of the set:
 * anything from U+0100 on */
static bool
first(struct re *r, struct re_node *k, uint32_t *set)
{
	struct re_node *p;
	uint32_t c, i;
	bool some;

	switch (k->kind) {
	case RN_CHAR:
		for (c = 0; c < 256; c++)
			if (c == k->c || ((k->flags & RE_I) && fold(c, r->u) ==
			    fold(k->c, r->u)))
				set[c / 32] |= 1u << (c % 32);
		if (k->c > 255 || (k->flags & RE_I))
			set[8] = 1;
		return true;
	case RN_ANY:
		memset(set, 0xff, 9 * sizeof(*set));
		return true;
	case RN_SET:
		for (i = 0; i < k->set.n; i++) {
			for (c = k->set.r[i * 2]; c <= k->set.r[i * 2 + 1] && c
			    < 256; c++)
				set[c / 32] |= 1u << (c % 32);
			if (k->set.r[i * 2 + 1] > 255)
				set[8] = 1;
		}
		return true;
	case RN_SEQ:
		for (p = k->a; p != NULL; p = p->next)
			if (first(r, p, set))
				return true;
		return false;
	case RN_ALT:
		for (some = true, p = k->a; p != NULL; p = p->next)
			some = first(r, p, set) && some;
		return some;
	case RN_GROUP:
		return first(r, k->a, set);
	case RN_LOOP:
		return k->max > 0 && first(r, k->a, set) && k->min > 0;
	case RN_BACK:
		memset(set, 0xff, 9 * sizeof(*set));
		return false;
	default:
		return false;
	}
}

/* How many groups there are, and whether they have names */
static void
count_groups(struct re *r)
{
	uint32_t i;
	bool in_class = false;

	for (i = 0; i < r->n; i++) {
		unsigned c = js_unit_at(r->s, i);

		if (c == '\\')
			i++;
		else if (c == '[')
			in_class = true;
		else if (c == ']')
			in_class = false;
		else if (c == '(' && !in_class) {
			if (i + 1 >= r->n || js_unit_at(r->s, i + 1) != '?')
				r->min_caps++;
			else if (i + 3 < r->n && js_unit_at(r->s, i + 2) == '<'
			    && js_unit_at(r->s, i + 3) != '=' && js_unit_at(
			    r->s, i + 3) != '!') {
				r->min_caps++;
				r->named = true;
			}
		}
	}
}

/* The same name twice is only fine if just one of them can be used. */
static void
check_names(struct re *r, struct re_node *k, struct js_arr *seen)
{
	struct re_node *p;
	uint32_t i, was;

	for (; k != NULL; k = k->next) {
		if (k->kind == RN_GROUP && k->name != JS_UNDEF) {
			for (i = 0; i < seen->n; i++)
				if (seen->v[i] == k->name)
					bad(r, "Duplicate capture group name");
			js_push(r->J, seen, k->name);
		}
		if (k->kind == RN_ALT) {
			struct js_arr *all = js_arr_new(r->J, 0);

			was = seen->n;
			for (p = k->a; p != NULL; p = p->next) {
				check_names(r, p->a, seen);
				for (i = was; i < seen->n; i++)
					js_push(r->J, all, seen->v[i]);
				seen->n = seen->length = was;
			}
			for (i = 0; i < all->n; i++)
				js_push(r->J, seen, all->v[i]);
		} else
			check_names(r, k->a, seen);
	}
}

static jsv
compile(js *J, jsv source, int flags)
{
	struct re *r = js_bytes(J, sizeof(*r));
	struct js_arr *names = js_arr_new(J, 0);
	struct js_trap t;
	struct re_node *root;
	struct js_str *s;
	uint32_t i, set[9] = { 0 };

	memset(r, 0, sizeof(*r));
	r->J = J;
	r->s = js_flat(J, source);
	r->n = r->s->c.len;
	r->flags = flags;
	r->u = (flags & (RE_U | RE_V)) != 0;
	r->v = (flags & RE_V) != 0;
	r->names = names;
	if (JS_CATCH(J, t)) {
		js_caught(J, &t);
		arena_free(&r->mem);
		free(r->out);
		js_throw(J, J->error);
	}
	count_groups(r);
	root = alternatives(r, false);
	if (r->i < r->n)
		bad(r, "Unmatched ')'");
	if (names->n > 2)
		check_names(r, root, js_arr_new(J, 0));
	r->nregs = (r->ncaps + 1) * 2;
	for (i = 0; i < PR_CODE; i++)
		out(r, 0);
	code(r, root, r->u ? 0 : UNIT);
	out(r, R_MATCH);
	r->out[PR_FLAGS] = (uint32_t)flags;
	r->out[PR_CAPS] = r->ncaps + 1;
	r->out[PR_REGS] = r->nregs;
	r->out[PR_FIRST] = first(r, root, set) && !(r->u && (flags & RE_I));
	memcpy(r->out + PR_FIRST_SET, set, sizeof(set));
	s = js_str_make(J, r->nout * sizeof(uint32_t), false);
	memcpy(s->p8, r->out, r->nout * sizeof(uint32_t));
	js_caught(J, &t);
	J->re_names = names;
	arena_free(&r->mem);
	free(r->out);
	(void)*(js *volatile *)&r->J;
	return js_from_str(s);
}

/* ---- Matching ---- */

struct re_try { int32_t kind; uint32_t a, b, c; };	/* kind: a register, or */
enum { TRY_AT = -1, TRY_RUN = -2, TRY_MORE = -3 };

struct re_match {
	js *J;
	const uint32_t *code;
	const uint8_t *p8;
	const uint16_t *p16;		/* one of them is NULL */
	uint32_t n;
	uint32_t *reg;
	uint32_t top;
	uint32_t steps;
};
#define AT(i) (m->p16 != NULL ? m->p16[i] : m->p8[i])
#define NOWHERE UINT32_MAX

static void
push(struct re_match *m, int32_t kind, uint32_t a, uint32_t b, uint32_t c)
{
	js *J = m->J;
	struct re_try *t;

	if (m->top * sizeof(*t) >= J->re_room) {
		size_t room = J->re_room > 0 ? J->re_room * 2 : 1 << 14;

		if (room > (size_t)256 << 20)
			js_fail(J, P_RANGE_ERROR, "Regular expression is too "
			    "complicated for this text");
		J->re_stack = xrealloc(J->re_stack, room);
		J->re_room = room;
	}
	t = (struct re_try *)J->re_stack + m->top++;
	t->kind = kind;
	t->a = a;
	t->b = b;
	t->c = c;
}

static void
set_reg(struct re_match *m, uint32_t i, uint32_t v)
{
	push(m, (int32_t)i, m->reg[i], 0, 0);
	m->reg[i] = v;
}

/* Does one character match the instruction at pc? Moves *pos. */
static inline bool
one(const struct re_match *m, uint32_t pc, uint32_t *pos)
{
	uint32_t w = m->code[pc], c, i = *pos;

	if (w & BACKWARDS) {
		if (i == 0)
			return false;
		c = AT(i - 1);
		i--;
		if (!(w & UNIT) && (c & 0xfc00) == 0xdc00 && i > 0 && (AT(i -
		    1) & 0xfc00) == 0xd800) {
			c = 0x10000 + (((uint32_t)AT(i - 1) & 0x3ff) << 10) +
			    (c & 0x3ff);
			i--;
		}
	} else {
		if (i >= m->n)
			return false;
		c = AT(i);
		i++;
		if (!(w & UNIT) && (c & 0xfc00) == 0xd800 && i < m->n && (AT(i)
		    & 0xfc00) == 0xdc00) {
			c = 0x10000 + ((c & 0x3ff) << 10) + ((uint32_t)AT(i) &
			    0x3ff);
			i++;
		}
	}
	switch (w & 255) {
	case R_CHAR:
		if (c != m->code[pc + 1])
			return false;
		break;
	case R_CHARI:
		if (c != m->code[pc + 1] && fold(c, !(w & UNIT)) !=
		    m->code[pc + 1])
			return false;
		break;
	case R_ANY:
		if (c == '\n' || c == '\r' || c == 0x2028 || c == 0x2029)
			return false;
		break;
	case R_SET:
		if (c < 256 ? !(m->code[pc + 2 + c / 32] >> (c % 32) & 1) :
		    !set_has(m->code + pc + 10, (m->code[pc + 1] - 9) / 2, c))
			return false;
		break;
	default:
		break;
	}
	*pos = i;
	return true;
}

static bool
word_at(const struct re_match *m, uint32_t i, bool folded)
{
	uint32_t c;

	if (i >= m->n)
		return false;
	c = AT(i);
	return (c < 128 && (is_alpha((int)c) || is_digit((int)c) || c == '_'))
	    || (folded && (c == 0x17f || c == 0x212a));
}

static bool
line_end(uint32_t c)
{
	return c == '\n' || c == '\r' || c == 0x2028 || c == 0x2029;
}

/* One step back, over whole characters */
static uint32_t
step_back(const struct re_match *m, uint32_t w, uint32_t pos, uint32_t least)
{
	if (w & BACKWARDS) {
		pos++;
		if (!(w & UNIT) && pos < least && (AT(pos) & 0xfc00) == 0xdc00
		    && (AT(pos - 1) & 0xfc00) == 0xd800)
			pos++;
		return pos;
	}
	pos--;
	if (!(w & UNIT) && pos > least && (AT(pos) & 0xfc00) == 0xdc00 &&
	    (AT(pos - 1) & 0xfc00) == 0xd800)
		pos--;
	return pos;
}

static uint32_t
try(struct re_match *m, uint32_t pc, uint32_t pos)
{
	const uint32_t *code = m->code;
	uint32_t base = m->top, i, count;

	for (;;) {
		uint32_t w = code[pc];

		if ((++m->steps & 255) == 0)
			js_tick(m->J);
		switch ((enum re_op)(w & 255)) {
		case R_CHAR: case R_CHARI:
			if (!one(m, pc, &pos))
				goto fail;
			pc += 2;
			break;
		case R_ANY: case R_ALL:
			if (!one(m, pc, &pos))
				goto fail;
			pc++;
			break;
		case R_SET:
			if (!one(m, pc, &pos))
				goto fail;
			pc += 1 + code[pc + 1];
			break;
		case R_TRY:
			push(m, TRY_AT, code[pc + 1], pos, 0);
			pc += 2;
			break;
		case R_JMP:
			pc = code[pc + 1];
			break;
		case R_SAVE:
			set_reg(m, code[pc + 1], pos);
			pc += 2;
			break;
		case R_CLEAR:
			for (i = code[pc + 1]; i < code[pc + 2]; i++)
				if (m->reg[i] != NOWHERE)
					set_reg(m, i, NOWHERE);
			pc += 3;
			break;
		case R_BOL:
			if (pos != 0)
				goto fail;
			pc++;
			break;
		case R_EOL:
			if (pos != m->n)
				goto fail;
			pc++;
			break;
		case R_BOLM:
			if (pos != 0 && !line_end(AT(pos - 1)))
				goto fail;
			pc++;
			break;
		case R_EOLM:
			if (pos != m->n && !line_end(AT(pos)))
				goto fail;
			pc++;
			break;
		case R_WORD: case R_NWORD: {
			bool f = (w & FOLD) != 0, x = pos > 0 && word_at(m, pos
			    - 1, f), y = word_at(m, pos, f);

			if ((x != y) != ((w & 255) == R_WORD))
				goto fail;
			pc++;
			break;
		}
		case R_BACK: {
			uint32_t from = NOWHERE, to = NOWHERE, len, k;

			count = code[pc + 1];
			for (i = 0; i < count; i++) {
				uint32_t g = code[pc + 2 + i] * 2;

				if (m->reg[g] != NOWHERE && m->reg[g + 1] !=
				    NOWHERE) {
					from = m->reg[g];
					to = m->reg[g + 1];
				}
			}
			pc += 2 + count;
			if (from == NOWHERE)
				break;
			len = to - from;
			if (w & BACKWARDS ? pos < len : pos + len > m->n)
				goto fail;
			if (w & BACKWARDS)
				pos -= len;
			for (k = 0; k < len; k++) {
				uint32_t c = AT(from + k), d = AT(pos + k);

				if (c != d && !((w & FOLD) && fold(c, !(w &
				    UNIT)) == fold(d, !(w & UNIT))))
					goto fail;
			}
			if (!(w & BACKWARDS))
				pos += len;
			break;
		}
		case R_LOOK: {
			uint32_t was = m->top, end;
			struct re_try *t;

			end = try(m, pc + 2, pos);
			t = m->J->re_stack;
			if (w & NEGATED) {
				/* It leaves nothing behind. */
				while (m->top > was) {
					m->top--;
					if (t[m->top].kind >= 0)
						m->reg[t[m->top].kind] =
						    t[m->top].a;
				}
				if (end != NOWHERE)
					goto fail;
			} else {
				if (end == NOWHERE)
					goto fail;
				/* It isn't tried in another way later. */
				for (i = count = was; i < m->top; i++)
					if (t[i].kind >= 0)
						t[count++] = t[i];
				m->top = count;
			}
			pc = code[pc + 1];
			break;
		}
		case R_SETC:
			set_reg(m, code[pc + 1], 0);
			pc += 2;
			break;
		case R_LOOP:
			count = m->reg[code[pc + 1]];
			if (count < code[pc + 2])
				pc += 6;
			else if (count >= code[pc + 3])
				pc = code[pc + 5];
			else if (code[pc + 4]) {
				push(m, TRY_AT, pc + 6, pos, 0);
				pc = code[pc + 5];
			} else {
				push(m, TRY_AT, code[pc + 5], pos, 0);
				pc += 6;
			}
			break;
		case R_ENTER:
			set_reg(m, code[pc + 1], pos);
			if (code[pc + 2] != UINT32_MAX)
				set_reg(m, code[pc + 2], m->reg[code[pc + 2]] +
				    1);
			pc += 3;
			break;
		case R_EMPTY:
			if (pos == m->reg[code[pc + 1]] && (code[pc + 2] ==
			    UINT32_MAX || m->reg[code[pc + 2]] > code[pc + 3]))
				goto fail;
			pc += 4;
			break;
		case R_RUN: {
			uint32_t min = code[pc + 1], max = code[pc + 2], least;

			for (count = 0; count < min; count++)
				if (!one(m, pc + 5, &pos))
					goto fail;
			if (code[pc + 3]) {
				if (max > min)
					push(m, TRY_MORE, pc, pos, max - min);
				pc = code[pc + 4];
				break;
			}
			least = pos;
			for (; count < max && one(m, pc + 5, &pos); count++)
				if ((count & 4095) == 4095)
					js_tick(m->J);
			if (pos != least)
				push(m, TRY_RUN, pc, pos, least);
			pc = code[pc + 4];
			break;
		}
		case R_MATCH:
			return pos;
		}
		continue;
fail:
		for (;;) {
			struct re_try *t;

			if (m->top == base)
				return NOWHERE;
			t = (struct re_try *)m->J->re_stack + m->top - 1;
			if (t->kind >= 0) {
				m->reg[t->kind] = t->a;
				m->top--;
				continue;
			}
			if (t->kind == TRY_AT) {
				pc = t->a;
				pos = t->b;
				m->top--;
			} else if (t->kind == TRY_RUN) {
				pos = step_back(m, code[t->a], t->b, t->c);
				pc = code[t->a + 4];
				if (pos == t->c)
					m->top--;
				else {
					t->b = pos;
					/* What comes next is often one
					 * character: look for it right here. */
					if ((code[pc] & (255 | BACKWARDS)) ==
					    R_CHAR) {
						uint32_t c = code[pc + 1];

						if (c < 0xd800)
							while (pos > t->c &&
							    (pos >= m->n ||
							    AT(pos) != c))
								pos--;
						if (pos == t->c)
							m->top--;
						else
							t->b = pos;
					}
				}
			} else {
				pos = t->b;
				pc = t->a;
				if (!one(m, pc + 5, &pos)) {
					m->top--;
					continue;
				}
				t->b = pos;
				if (--t->c == 0)
					m->top--;
				pc = code[pc + 4];
			}
			break;
		}
	}
}

static struct js_values *
values_of(js *J, jsv rx, const char *what)
{
	if (!js_is(rx, OBJ_REGEXP) || ((struct js_wrap *)js_ptr(rx))->v ==
	    JS_UNDEF)
		js_type_error(J, "RegExp.prototype.%s called on incompatible "
		    "receiver %s", what, js_say(J, rx));
	return js_ptr(((struct js_wrap *)js_ptr(rx))->v);
}
enum { V_SOURCE, V_FLAGS, V_CODE, V_NAMES, V_COUNT };

/* Look for it from there on. The registers, or NULL */
static uint32_t *
find(js *J, struct js_values *v, jsv text, uint32_t at, bool sticky)
{
	const uint32_t *code = (const uint32_t *)(const void *)js_str(v->v[
	    V_CODE])->p8;
	const struct js_str *s = js_flat(J, text);
	struct re_match m = { .J = J, .code = code, .n = s->c.len };
	uint32_t i;
	bool u = (code[PR_FLAGS] & (RE_U | RE_V)) != 0;

	if (s->c.more)
		m.p16 = s->p16;
	else
		m.p8 = s->p8;
	m.reg = js_bytes(J, code[PR_REGS] * sizeof(uint32_t));
	for (i = 0; i < code[PR_REGS]; i++)
		m.reg[i] = NOWHERE;
	for (; at <= m.n; at++) {
		uint32_t end;

		if (code[PR_FIRST] && !sticky) {
			const uint32_t *set = code + PR_FIRST_SET;

			if (m.p8 != NULL)
				while (at < m.n && !(set[m.p8[at] / 32] >>
				    (m.p8[at] % 32) & 1))
					at++;
			else
				while (at < m.n && !(m.p16[at] > 255 ? set[8] :
				    set[m.p16[at] / 32] >> (m.p16[at] % 32) &
				    1))
					at++;
			if (at >= m.n)
				return NULL;
		}
		if (u && at > 0 && at < m.n && !sticky && m.p16 != NULL &&
		    (m.p16[at] & 0xfc00) == 0xdc00 && (m.p16[at - 1] & 0xfc00)
		    == 0xd800)
			continue;
		m.top = 0;
		end = try(&m, PR_CODE, at);
		if (end != NOWHERE) {
			m.reg[0] = at;
			m.reg[1] = end;
			/* Going backwards, or in a loop, a group may have only
			 * begun. */
			for (i = 1; i < code[PR_CAPS]; i++)
				if (m.reg[i * 2] == NOWHERE || m.reg[i * 2 + 1]
				    == NOWHERE)
					m.reg[i * 2] = m.reg[i * 2 + 1] =
					    NOWHERE;
			if (J->re_room > 1 << 20) {
				free(J->re_stack);
				J->re_stack = NULL;
				J->re_room = 0;
			}
			return m.reg;
		}
		for (i = 0; i < code[PR_REGS]; i++)
			m.reg[i] = NOWHERE;
		if (sticky)
			break;
	}
	return NULL;
}

/* ---- RegExp ---- */

static int
flags_of(js *J, jsv flags)
{
	const struct js_str *s = js_flat(J, flags);
	int f = 0;
	uint32_t i;

	for (i = 0; i < s->c.len; i++) {
		unsigned c = js_unit_at(s, i);
		const char *p = c < 128 && c > 0 ? strchr(re_letters, (int)c) :
		    NULL;

		if (p == NULL || (f & 1 << (p - re_letters)))
			goto wrong;
		f |= 1 << (p - re_letters);
	}
	if ((f & RE_U) && (f & RE_V))
		goto wrong;
	return f;
wrong:
	js_fail(J, P_SYNTAX_ERROR, "Invalid flags supplied to RegExp "
	    "constructor '%s'", js_utf8(J, flags, NULL));
}

static jsv
prepare(js *J, jsv source, jsv flags)
{
	jsv key = js_key(J, js_join(J, js_join(J, js_unit(J, '/'), source),
	    js_join(J, js_unit(J, '/'), flags)));
	struct js_map *known;
	struct js_entry *e;
	struct js_values *v;
	struct js_arr *names;
	jsv code;
	int f;

	if (J->regexps == JS_UNDEF)
		J->regexps = js_from_obj(js_map_new(J, OBJ_MAP, P_MAP));
	known = js_ptr(J->regexps);
	if ((e = js_map_find(J, known, key)) != NULL)
		return e->value;
	f = flags_of(J, flags);
	code = compile(J, source, f);
	names = J->re_names;
	v = js_cell(J, CELL_VALUES, sizeof(*v) + sizeof(jsv) * V_COUNT);
	v->c.len = V_COUNT;
	v->v[V_SOURCE] = source;
	v->v[V_FLAGS] = flags;
	v->v[V_CODE] = code;
	v->v[V_NAMES] = names->n > 0 ? js_from_obj(names) : JS_UNDEF;
	if (known->live >= 1000) {
		J->regexps = js_from_obj(js_map_new(J, OBJ_MAP, P_MAP));
		known = js_ptr(J->regexps);
	}
	js_map_set(J, known, key, js_of(JT_CELL, v));
	return js_of(JT_CELL, v);
}

jsv
js_regexp_new(js *J, jsv source, jsv flags, jsv proto)
{
	struct js_wrap *w;
	jsv v = prepare(J, source, flags);

	w = js_obj_make(J, OBJ_REGEXP, sizeof(*w), js_is_obj(proto) ?
	    js_obj(proto) : J->protos[P_REGEXP]);
	w->v = v;
	js_add(J, (struct js_obj *)w, NAME(lastIndex), js_num(0), PW);
	return js_from_obj(w);
}

static double
last_index(js *J, jsv rx)
{
	double d = js_to_int(J, js_get(J, rx, NAME(lastIndex)));

	return d < 0 ? 0 : d;
}

/* What exec gives back */
static jsv
result(js *J, struct js_values *v, jsv text, const uint32_t *reg)
{
	const uint32_t *code = (const uint32_t *)(const void *)js_str(v->v[
	    V_CODE])->p8;
	uint32_t n = code[PR_CAPS], i;
	struct js_arr *r = js_arr_new(J, n), *names, *spots = NULL;
	struct js_obj *groups = NULL, *places = NULL;

	for (i = 0; i < n; i++)
		js_push(J, r, reg[i * 2] == NOWHERE ? JS_UNDEF : js_part(J,
		    text, reg[i * 2], reg[i * 2 + 1]));
	js_add(J, (struct js_obj *)r, NAME(index), js_num(reg[0]), PW | PE |
	    PC);
	js_add(J, (struct js_obj *)r, NAME(input), text, PW | PE | PC);
	if (code[PR_FLAGS] & RE_D) {
		spots = js_arr_new(J, n);
		for (i = 0; i < n; i++) {
			struct js_arr *p = js_arr_new(J, 2);

			js_push(J, p, js_num(reg[i * 2]));
			js_push(J, p, js_num(reg[i * 2 + 1]));
			js_push(J, spots, reg[i * 2] == NOWHERE ? JS_UNDEF :
			    js_from_obj(p));
		}
	}
	if (v->v[V_NAMES] != JS_UNDEF) {
		names = js_ptr(v->v[V_NAMES]);
		groups = js_obj_make(J, OBJ_PLAIN, sizeof(*groups), NULL);
		if (spots != NULL)
			places = js_obj_make(J, OBJ_PLAIN, sizeof(*places),
			    NULL);
		for (i = 0; i < names->n; i += 2) {
			uint32_t g = (uint32_t)js_double(names->v[i + 1]);
			int slot = js_find(J, groups, js_key(J,
			    names->v[i]));

			if (slot >= 0 && r->v[g] == JS_UNDEF)
				continue;
			js_def(J, groups, js_key(J, names->v[i]), r->v[g], PW |
			    PE | PC);
			if (places != NULL)
				js_def(J, places, js_key(J, names->v[i]),
				    spots->v[g], PW | PE | PC);
		}
	}
	js_add(J, (struct js_obj *)r, NAME(groups), groups != NULL ?
	    js_from_obj(groups) : JS_UNDEF, PW | PE | PC);
	if (spots != NULL) {
		js_add(J, (struct js_obj *)spots, NAME(groups), places != NULL
		    ? js_from_obj(places) : JS_UNDEF, PW | PE | PC);
		js_add(J, (struct js_obj *)r, NAME(indices), js_from_obj(
		    spots), PW | PE | PC);
	}
	return js_from_obj(r);
}

/* RegExpBuiltinExec, up to where it's found */
static uint32_t *
search(js *J, jsv rx, struct js_values *v, jsv text)
{
	const uint32_t *code = (const uint32_t *)(const void *)js_str(v->v[
	    V_CODE])->p8;
	bool moves = (code[PR_FLAGS] & (RE_G | RE_Y)) != 0;
	double at = last_index(J, rx);
	uint32_t *reg;

	if (!moves)
		at = 0;
	reg = at > js_len(text) ? NULL : find(J, v, text, (uint32_t)at,
	    (code[PR_FLAGS] & RE_Y) != 0);
	if (moves)
		js_put(J, rx, NAME(lastIndex), js_num(reg != NULL ? reg[1] :
		    0));
	return reg;
}

FN(regexp_exec)
{
	struct js_values *v = values_of(J, self, "exec");
	jsv text = js_to_str(J, ARG(0));
	uint32_t *reg = search(J, self, v, text);

	return reg != NULL ? result(J, v, text, reg) : JS_NULL;
}

/* Whether nobody has replaced exec: then there's a shorter way. */
static struct js_values *
usual(js *J, jsv rx)
{
	if (!js_is(rx, OBJ_REGEXP) || js_get(J, rx, NAME(exec)) !=
	    J->regexp_exec)
		return NULL;
	return js_ptr(((struct js_wrap *)js_ptr(rx))->v);
}

static jsv
exec(js *J, jsv rx, jsv text)
{
	jsv f = js_get(J, rx, NAME(exec)), r;

	if (js_calls(f) && f != J->regexp_exec) {
		r = js_call(J, f, rx, 1, &text);
		if (!js_is_obj(r) && r != JS_NULL)
			js_type_error(J, "object null is not a function");
		return r;
	}
	return regexp_exec(J, rx, 1, &text);
}

static void
need_obj(js *J, jsv rx, const char *what)
{
	if (!js_is_obj(rx))
		js_type_error(J, "RegExp.prototype.%s called on incompatible "
		    "receiver %s", what, js_say(J, rx));
}

FN(regexp_test)
{
	jsv text;
	struct js_values *v;

	need_obj(J, self, "test");
	text = js_to_str(J, ARG(0));
	if ((v = usual(J, self)) != NULL)
		return js_bool(search(J, self, v, text) != NULL);
	return js_bool(exec(J, self, text) != JS_NULL);
}

static uint32_t
advance(js *J, jsv text, double at, bool u)
{
	const struct js_str *s = js_flat(J, text);

	if (u && at + 1 < s->c.len && (js_unit_at(s, (uint32_t)at) & 0xfc00) ==
	    0xd800 && (js_unit_at(s, (uint32_t)at + 1) & 0xfc00) == 0xdc00)
		return (uint32_t)at + 2;
	return (uint32_t)at + 1;
}

static bool
has_flag(js *J, jsv flags, char c)
{
	return js_text_find(J, flags, js_unit(J, (unsigned)c), 0) >= 0;
}

/* After nothing has matched: don't look in the same place forever. */
static void
go_on(js *J, jsv rx, jsv text, bool u)
{
	double at = last_index(J, rx);

	js_put(J, rx, NAME(lastIndex), js_num(at < js_len(text) ? advance(J,
	    text, at, u) : at + 1));
}

FN(regexp_match)
{
	jsv text, flags, r;
	struct js_arr *all;
	struct js_values *v;
	bool u;

	need_obj(J, self, "@@match");
	text = js_to_str(J, ARG(0));
	flags = js_to_str(J, js_get(J, self, NAME(flags)));
	if (!has_flag(J, flags, 'g'))
		return exec(J, self, text);
	u = has_flag(J, flags, 'u') || has_flag(J, flags, 'v');
	js_put(J, self, NAME(lastIndex), js_num(0));
	all = js_arr_new(J, 0);
	for (;;) {
		jsv s;

		js_tick(J);
		if ((v = usual(J, self)) != NULL) {
			uint32_t *reg = search(J, self, v, text);

			if (reg == NULL)
				break;
			s = js_part(J, text, reg[0], reg[1]);
		} else {
			r = exec(J, self, text);
			if (r == JS_NULL)
				break;
			s = js_to_str(J, js_get(J, r, js_num(0)));
		}
		js_push(J, all, s);
		if (js_len(s) == 0)
			go_on(J, self, text, u);
	}
	return all->n > 0 ? js_from_obj(all) : JS_NULL;
}

/* The constructor that a regular expression's copy is made with */
static jsv
species(js *J, jsv rx, jsv flags)
{
	jsv c = js_get(J, rx, NAME(constructor)), args[2];

	if (c != JS_UNDEF && !js_is_obj(c))
		js_type_error(J, "The .constructor property is not an object");
	if (js_is_obj(c) && c != J->regexp_ctor)
		c = js_get(J, c, SYM(species));
	else
		c = J->regexp_ctor;
	if (js_is_none(c))
		c = J->regexp_ctor;
	args[0] = rx;
	args[1] = flags;
	return js_construct(J, c, 2, args, c);
}

FN(regexp_match_all)
{
	jsv text, flags, rx;
	struct js_iter *it;

	need_obj(J, self, "@@matchAll");
	text = js_to_str(J, ARG(0));
	flags = js_to_str(J, js_get(J, self, NAME(flags)));
	rx = species(J, self, flags);
	js_put(J, rx, NAME(lastIndex), js_num(last_index(J, self)));
	it = js_iter_make(J, P_REGEXP_ITER, rx, 0);
	it->extra = text;
	it->kind = has_flag(J, flags, 'g') | (has_flag(J, flags, 'u') ||
	    has_flag(J, flags, 'v')) << 1;
	return js_from_obj(it);
}

FN(regexp_next)
{
	struct js_iter *it;
	jsv r;

	(void)n, (void)a;
	if (!js_is(self, OBJ_ITER) || ((struct js_iter *)js_ptr(self))->what !=
	    P_REGEXP_ITER)
		js_type_error(J, "next method called on incompatible "
		    "receiver %s", js_say(J, self));
	it = js_ptr(self);
	if (it->of == JS_UNDEF)
		return js_result(J, JS_UNDEF, true);
	r = exec(J, it->of, it->extra);
	if (r == JS_NULL) {
		it->of = JS_UNDEF;
		return js_result(J, JS_UNDEF, true);
	}
	if (!(it->kind & 1))
		it->of = JS_UNDEF;
	else if (js_len(js_to_str(J, js_get(J, r, js_num(0)))) == 0)
		go_on(J, it->of, it->extra, (it->kind & 2) != 0);
	return js_result(J, r, false);
}

FN(regexp_search)
{
	jsv text, was, r, now;

	need_obj(J, self, "@@search");
	text = js_to_str(J, ARG(0));
	was = js_get(J, self, NAME(lastIndex));
	if (!js_same_value(J, was, js_num(0), false))
		js_put(J, self, NAME(lastIndex), js_num(0));
	r = exec(J, self, text);
	now = js_get(J, self, NAME(lastIndex));
	if (!js_same_value(J, now, was, false))
		js_put(J, self, NAME(lastIndex), was);
	return r == JS_NULL ? js_num(-1) : js_get(J, r, NAME(index));
}

FN(regexp_replace)
{
	jsv text, with, flags, r;
	struct js_arr *parts, *found;
	bool all, u, calls;
	uint32_t from = 0, i;
	struct js_values *v;

	need_obj(J, self, "@@replace");
	text = js_to_str(J, ARG(0));
	with = ARG(1);
	calls = js_calls(with);
	if (!calls)
		with = js_to_str(J, with);
	flags = js_to_str(J, js_get(J, self, NAME(flags)));
	all = has_flag(J, flags, 'g');
	u = has_flag(J, flags, 'u') || has_flag(J, flags, 'v');
	if (all)
		js_put(J, self, NAME(lastIndex), js_num(0));
	/* First find them all, since what's called may change something. */
	found = js_arr_new(J, 0);
	parts = js_arr_new(J, 0);
	for (;;) {
		js_tick(J);
		if ((v = usual(J, self)) != NULL && v->v[V_NAMES] ==
		    JS_UNDEF && !has_flag(J, flags, 'd')) {
			uint32_t *reg = search(J, self, v, text), count, k;
			struct js_arr *one;

			if (reg == NULL)
				break;
			/* Without all that exec would give back */
			count = *((const uint32_t *)(const void *)js_str(v->v[
			    V_CODE])->p8 + PR_CAPS);
			one = js_arr_new(J, count);
			for (k = 0; k < count; k++)
				js_push(J, one, reg[k * 2] == NOWHERE ?
				    JS_UNDEF : js_part(J, text, reg[k * 2],
				    reg[k * 2 + 1]));
			js_push(J, found, js_from_obj(one));
			js_push(J, found, js_num(reg[0]));
			if (reg[0] == reg[1] && all)
				go_on(J, self, text, u);
		} else {
			r = exec(J, self, text);
			if (r == JS_NULL)
				break;
			js_push(J, found, r);
			js_push(J, found, JS_UNDEF);
			if (all && js_len(js_to_str(J, js_get(J, r, js_num(
			    0)))) == 0)
				go_on(J, self, text, u);
		}
		if (!all)
			break;
	}
	for (i = 0; i < found->n; i += 2) {
		struct js_arr *caps = js_arr_new(J, 0);
		jsv match, named = JS_UNDEF, s;
		double at, count, k;

		r = found->v[i];
		if (found->v[i + 1] != JS_UNDEF) {
			struct js_arr *one = js_ptr(r);

			match = one->v[0];
			at = js_double(found->v[i + 1]);
			for (k = 1; k < one->n; k++)
				js_push(J, caps, one->v[(uint32_t)k]);
		} else {
			count = js_length(J, r);
			match = js_to_str(J, js_get(J, r, js_num(0)));
			at = js_to_int(J, js_get(J, r, NAME(index)));
			at = fmax(0, fmin(at, js_len(text)));
			for (k = 1; k < count; k++) {
				s = js_get(J, r, js_num(k));
				js_push(J, caps, s == JS_UNDEF ? s :
				    js_to_str(J, s));
			}
			named = js_get(J, r, NAME(groups));
		}
		if (calls) {
			struct js_arr *args = js_arr_new(J, caps->n + 4);
			uint32_t q;

			js_push(J, args, match);
			for (q = 0; q < caps->n; q++)
				js_push(J, args, caps->v[q]);
			js_push(J, args, js_num(at));
			js_push(J, args, text);
			if (named != JS_UNDEF)
				js_push(J, args, named);
			s = js_to_str(J, js_call(J, with, JS_UNDEF,
			    (int)args->n, args->v));
		} else {
			if (named != JS_UNDEF)
				named = js_from_obj(js_to_obj(J, named));
			s = js_subst(J, text, match, at, caps, named, with);
		}
		if (at >= from) {
			js_push(J, parts, js_part(J, text, from,
			    (uint32_t)at));
			js_push(J, parts, s);
			from = (uint32_t)at + js_len(match);
		}
	}
	if (found->n == 0)
		return text;
	if (from < js_len(text))
		js_push(J, parts, js_part(J, text, from, js_len(text)));
	return js_glue(J, parts);
}

FN(regexp_split)
{
	jsv text, flags, rx, r;
	struct js_arr *all = js_arr_new(J, 0);
	double most;
	uint32_t from = 0, at = 0, len, i;
	bool u;
	struct js_values *v;

	need_obj(J, self, "@@split");
	text = js_to_str(J, ARG(0));
	flags = js_to_str(J, js_get(J, self, NAME(flags)));
	u = has_flag(J, flags, 'u') || has_flag(J, flags, 'v');
	rx = species(J, self, has_flag(J, flags, 'y') ? flags : js_join(J,
	    flags, js_unit(J, 'y')));
	most = ARG(1) == JS_UNDEF ? 4294967295.0 : (uint32_t)js_to_i32(J,
	    a[1]);
	if (most == 0)
		return js_from_obj(all);
	len = js_len(text);
	if (len == 0) {
		if (exec(J, rx, text) == JS_NULL)
			js_push(J, all, text);
		return js_from_obj(all);
	}
	v = usual(J, rx);
	while (at < len) {
		uint32_t end;

		js_tick(J);
		if (v != NULL) {
			/* Not one place after the other */
			uint32_t *reg = find(J, v, text, at, false), count;

			if (reg == NULL || reg[0] >= len)
				break;
			if (reg[1] == from) {
				at = advance(J, text, reg[0], u);
				if (reg[0] == from && at <= reg[0])
					break;
				continue;
			}
			js_push(J, all, js_part(J, text, from, reg[0]));
			if (all->n >= most)
				return js_from_obj(all);
			count = *((const uint32_t *)(const void *)js_str(v->v[
			    V_CODE])->p8 + PR_CAPS);
			for (i = 1; i < count; i++) {
				js_push(J, all, reg[i * 2] == NOWHERE ?
				    JS_UNDEF : js_part(J, text, reg[i * 2],
				    reg[i * 2 + 1]));
				if (all->n >= most)
					return js_from_obj(all);
			}
			from = reg[1];
			at = reg[1] > reg[0] ? from : advance(J, text, from,
			    u);
			continue;
		}
		js_put(J, rx, NAME(lastIndex), js_num(at));
		r = exec(J, rx, text);
		if (r == JS_NULL) {
			at = advance(J, text, at, u);
			continue;
		}
		end = (uint32_t)fmin(last_index(J, rx), len);
		if (end == from) {
			at = advance(J, text, at, u);
			continue;
		}
		js_push(J, all, js_part(J, text, from, at));
		if (all->n >= most)
			return js_from_obj(all);
		from = end;
		{
			double count = js_length(J, r), k;

			for (k = 1; k < count; k++) {
				js_push(J, all, js_get(J, r, js_num(k)));
				if (all->n >= most)
					return js_from_obj(all);
			}
		}
		at = from;
	}
	js_push(J, all, js_part(J, text, from, len));
	return js_from_obj(all);
}

FN(regexp_new)
{
	jsv p = ARG(0), f = ARG(1), target = J->target, m, proto;
	bool rx = false;

	(void)self;
	if (js_is_obj(p)) {
		m = js_get(J, p, SYM(match));
		rx = m != JS_UNDEF ? js_truth(J, m) : js_is(p, OBJ_REGEXP);
	}
	if (target == JS_UNDEF) {
		target = js_from_obj(J->callee);
		if (rx && f == JS_UNDEF && js_get(J, p, NAME(constructor)) ==
		    target)
			return p;
	}
	if (js_is(p, OBJ_REGEXP)) {
		struct js_values *v = values_of(J, p, "source");

		p = v->v[V_SOURCE];
		if (f == JS_UNDEF)
			f = v->v[V_FLAGS];
	} else if (rx) {
		jsv q = js_get(J, p, NAME(source));

		if (f == JS_UNDEF)
			f = js_get(J, p, NAME(flags));
		p = q;
	}
	proto = js_from_obj(js_proto_for(J, target, P_REGEXP));
	p = p == JS_UNDEF ? NAME(empty) : js_to_str(J, p);
	f = f == JS_UNDEF ? NAME(empty) : js_to_str(J, f);
	return js_regexp_new(J, p, f, proto);
}

FN(regexp_flag)
{
	int bit = J->callee->magic;

	(void)n, (void)a;
	if (self == js_from_obj(J->protos[P_REGEXP]))
		return JS_UNDEF;
	return js_bool(flags_of(J, values_of(J, self, "flags")->v[V_FLAGS]) & 1
	    << bit);
}

FN(regexp_flags)
{
	static const uint8_t names[] = { N_hasIndices, N_global, N_ignoreCase,
	    N_multiline, N_dotAll, N_unicode, 0, N_sticky };
	char out[10];
	int i, k = 0;

	(void)n, (void)a;
	need_obj(J, self, "flags");
	for (i = 0; i < 8; i++)
		if (js_truth(J, i == 6 ? js_get_text(J, self, "unicodeSets") :
		    js_get(J, self, J->names[names[i]])))
			out[k++] = re_letters[i];
	return js_text_n(J, out, (size_t)k);
}

/* As it would be written between / and / */
FN(regexp_source)
{
	const struct js_str *s;
	struct js_arr *parts;
	uint32_t i, from = 0;
	bool in_class = false;
	jsv v;

	(void)n, (void)a;
	if (self == js_from_obj(J->protos[P_REGEXP]))
		return js_text(J, "(?:)");
	v = values_of(J, self, "source")->v[V_SOURCE];
	s = js_flat(J, v);
	if (s->c.len == 0)
		return js_text(J, "(?:)");
	parts = js_arr_new(J, 0);
	for (i = 0; i < s->c.len; i++) {
		unsigned c = js_unit_at(s, i);
		const char *w = NULL;

		if (c == '\\' && i + 1 < s->c.len && !line_end(js_unit_at(s, i
		    + 1))) {
			i++;
			continue;
		}
		if (c == '[')
			in_class = true;
		else if (c == ']')
			in_class = false;
		else if (c == '/' && !in_class)
			w = "\\/";
		else if (line_end(c))
			w = c == '\n' ? "\\n" : c == '\r' ? "\\r" : c ==
			    0x2028 ? "\\u2028" : "\\u2029";
		if (w != NULL) {
			js_push(J, parts, js_part(J, v, from, i));
			js_push(J, parts, js_text(J, w));
			from = i + 1;
		}
	}
	if (parts->n == 0)
		return v;
	js_push(J, parts, js_part(J, v, from, s->c.len));
	return js_glue(J, parts);
}

FN(regexp_text)
{
	jsv slash = js_unit(J, '/'), s;

	(void)n, (void)a;
	need_obj(J, self, "toString");
	s = js_join(J, slash, js_to_str(J, js_get(J, self, NAME(source))));
	return js_join(J, js_join(J, s, slash), js_to_str(J, js_get(J, self,
	    NAME(flags))));
}

FN(regexp_compile)
{
	struct js_wrap *w = js_ptr(self);
	jsv r;

	values_of(J, self, "compile");
	J->target = J->regexp_ctor;
	r = regexp_new(J, JS_UNDEF, n, a);
	w->v = ((struct js_wrap *)js_ptr(r))->v;
	js_put(J, self, NAME(lastIndex), js_num(0));
	return self;
}

FN(regexp_escape)
{
	const struct js_str *s;
	struct buf b = { 0 };
	uint32_t i;
	jsv v = ARG(0);

	(void)self;
	if (!js_is_str(v))
		js_type_error(J, "%s is not a string", js_say(J, v));
	s = js_flat(J, v);
	for (i = 0; i < s->c.len; i++) {
		unsigned c = js_unit_at(s, i);

		if (i == 0 && c < 128 && (is_alpha((int)c) || is_digit(
		    (int)c)))
			buf_printf(&b, "\\x%02x", c);
		else if (c < 128 && c > 0 && strchr("^$\\.*+?()[]{}|/",
		    (int)c) != NULL)
			buf_printf(&b, "\\%c", (int)c);
		else if (c >= 9 && c <= 13)
			buf_printf(&b, "\\%c", "tnvfr"[c - 9]);
		else if (c > 0 && c < 128 && strchr(",-=<>#&!%:;@~'`\" ",
		    (int)c) != NULL)
			buf_printf(&b, "\\x%02x", c);
		else if (js_blank(c) || (c & 0xf800) == 0xd800)
			buf_printf(&b, c < 256 ? "\\x%02x" : "\\u%04x", c);
		else
			buf_utf8(&b, c);
	}
	return js_text_buf(J, &b);
}

FN(return_self)
{
	(void)J, (void)n, (void)a;
	return self;
}

void
js_lib_regexp(js *J)
{
	static const struct js_def on_proto[] = {
		{ "exec", regexp_exec, 1, 0, 0 },
		{ "dotAll", regexp_flag, 0, DEF_GET, 4 },
		{ "flags", regexp_flags, 0, DEF_GET, 0 },
		{ "global", regexp_flag, 0, DEF_GET, 1 },
		{ "hasIndices", regexp_flag, 0, DEF_GET, 0 },
		{ "ignoreCase", regexp_flag, 0, DEF_GET, 2 },
		{ "multiline", regexp_flag, 0, DEF_GET, 3 },
		{ "source", regexp_source, 0, DEF_GET, 0 },
		{ "sticky", regexp_flag, 0, DEF_GET, 7 },
		{ "unicode", regexp_flag, 0, DEF_GET, 5 },
		{ "unicodeSets", regexp_flag, 0, DEF_GET, 6 },
		{ "compile", regexp_compile, 2, 0, 0 },
		{ "test", regexp_test, 1, 0, 0 },
		{ "toString", regexp_text, 0, 0, 0 },
		{ "@@match", regexp_match, 1, 0, 0 },
		{ "@@matchAll", regexp_match_all, 1, 0, 0 },
		{ "@@replace", regexp_replace, 2, 0, 0 },
		{ "@@search", regexp_search, 1, 0, 0 },
		{ "@@split", regexp_split, 2, 0, 0 },
	}, on_ctor[] = {
		{ "escape", regexp_escape, 1, 0, 0 },
		{ "@@species", return_self, 0, DEF_GET, 0 },
	}, on_iter[] = {
		{ "next", regexp_next, 0, 0, 0 },
	};
	struct js_obj *p = J->protos[P_REGEXP];
	struct js_fn *c = js_ctor(J, "RegExp", regexp_new, 2, P_REGEXP);

	J->regexp_ctor = js_from_obj(c);
	js_defs(J, (struct js_obj *)c, on_ctor, COUNT(on_ctor));
	js_defs(J, p, on_proto, COUNT(on_proto));
	J->regexp_exec = js_get(J, js_from_obj(p), NAME(exec));
	js_defs(J, J->protos[P_REGEXP_ITER], on_iter, 1);
	js_def(J, J->protos[P_REGEXP_ITER], SYM(toStringTag), js_text(J,
	    "RegExp String Iterator"), PC);
}

/* Whether it's one that can be compiled: for the parser */
void
js_regexp_check(js *J, jsv source, jsv flags)
{
	prepare(J, source, flags);
}
