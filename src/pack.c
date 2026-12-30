/* SPDX-License-Identifier: 0BSD */
#include "pack.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- Deflate ---- */

enum {
	NEAR = 32768, HASHES = 32768,
	LONGEST = 258, SHORTEST = 4,
	TRIES = 12,			/* how many places are compared */
	SYMBOLS = 40000,		/* in a block */
	LITERALS = 286, DISTANCES = 30, LENGTHS = 19,
};

struct bits {
	struct buf *out;
	uint64_t v;
	int n;
};

static void
bits(struct bits *b, uint32_t v, int n)
{
	b->v |= (uint64_t)v << b->n;
	for (b->n += n; b->n >= 8; b->n -= 8, b->v >>= 8)
		buf_char(b->out, (char)(b->v & 255));
}

static const uint16_t length_from[] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15,
	17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227,
	258 };
static const uint8_t length_more[] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2,
	2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const uint16_t distance_from[] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33,
	49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097,
	6145, 8193, 12289, 16385, 24577 };
static const uint8_t distance_more[] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5,
	5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

static int
place_in(const uint16_t *from, int n, int v)
{
	int a = 0, z = n - 1;

	while (a < z) {
		int m = (a + z + 1) / 2;

		if (from[m] <= v)
			a = m;
		else
			z = m - 1;
	}
	return a;
}

/* How long each code is, at most this: rare ones are counted as less rare until
 * it fits. */
static void
code_lengths(const uint32_t *often, int n, int most, uint8_t *len)
{
	uint64_t count[2 * LITERALS];
	int up[2 * LITERALS], round, i, k, used = 0;

	memset(len, 0, (size_t)n);
	for (i = 0; i < n; i++)
		if (often[i] > 0) {
			used++;
			k = i;
		}
	/* Even one alone needs a bit, and some want to see two of them. */
	if (used < 2) {
		len[used > 0 ? k : 0] = 1;
		len[used > 0 && k == 0 ? 1 : used > 0 ? 0 : 1] = 1;
		return;
	}
	for (round = 0;; round++) {
		int all = n, longest = 0;

		for (i = 0; i < n; i++)
			count[i] = often[i] > 0 ? ((uint64_t)often[i] >> round)
			    + 1 : 0;
		for (;;) {
			int a = -1, b = -1;

			for (i = 0; i < all; i++) {
				if (count[i] == 0)
					continue;
				if (a < 0 || count[i] < count[a]) {
					b = a;
					a = i;
				} else if (b < 0 || count[i] < count[b])
					b = i;
			}
			if (b < 0) {
				up[a] = -1;
				break;
			}
			count[all] = count[a] + count[b];
			count[a] = count[b] = 0;
			up[a] = up[b] = all++;
		}
		for (i = 0; i < n; i++) {
			if (often[i] == 0)
				continue;
			for (len[i] = 0, k = i; up[k] >= 0; k = up[k])
				len[i]++;
			if (len[i] > longest)
				longest = len[i];
		}
		if (longest <= most)
			return;
	}
}

/* The codes for these lengths, turned around as they're written */
static void
codes(const uint8_t *len, int n, uint16_t *code)
{
	int count[16] = { 0 }, next[16] = { 0 }, i, k;

	for (i = 0; i < n; i++)
		count[len[i]]++;
	count[0] = 0;
	for (i = 1; i < 16; i++)
		next[i] = (next[i - 1] + count[i - 1]) << 1;
	for (i = 0; i < n; i++) {
		int c = len[i] > 0 ? next[len[i]]++ : 0, v = 0;

		for (k = 0; k < len[i]; k++, c >>= 1)
			v = v << 1 | (c & 1);
		code[i] = (uint16_t)v;
	}
}

struct symbol {
	uint16_t len, dist;		/* or a byte, and 0 */
};

static void
block(struct bits *b, const struct symbol *s, int n, bool last)
{
	static const uint8_t order[] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11,
	    4, 12, 3, 13, 2, 14, 1, 15 };
	uint32_t lit[LITERALS] = { 0 }, dist[DISTANCES] = { 0 },
	    often[LENGTHS] = { 0 };
	uint8_t len[LITERALS + DISTANCES], small[LENGTHS], run[LITERALS +
	    DISTANCES], more[LITERALS + DISTANCES];
	uint16_t lit_code[LITERALS], dist_code[DISTANCES], code[LENGTHS];
	int nlit = LITERALS, ndist = DISTANCES, i, k, nrun = 0, nsmall;

	for (i = 0; i < n; i++)
		if (s[i].dist == 0)
			lit[s[i].len]++;
		else {
			lit[257 + place_in(length_from, 29, s[i].len)]++;
			dist[place_in(distance_from, 30, s[i].dist)]++;
		}
	lit[256] = 1;
	code_lengths(lit, LITERALS, 15, len);
	while (nlit > 257 && len[nlit - 1] == 0)
		nlit--;
	code_lengths(dist, DISTANCES, 15, len + nlit);
	while (ndist > 1 && len[nlit + ndist - 1] == 0)
		ndist--;
	codes(len, nlit, lit_code);
	codes(len + nlit, ndist, dist_code);
	/* The lengths themselves, with what repeats */
	for (i = 0; i < nlit + ndist; i += k) {
		for (k = 1; i + k < nlit + ndist && len[i + k] == len[i] && k <
		    138; k++)
			;
		if (len[i] == 0 && k >= 3) {
			run[nrun] = k > 10 ? 18 : 17;
			more[nrun++] = (uint8_t)(k > 10 ? k - 11 : k - 3);
			continue;
		}
		run[nrun] = len[i];
		more[nrun++] = 0;
		if (k < 4 || len[i] == 0) {
			k = 1;
			continue;
		}
		k = k > 7 ? 7 : k;
		run[nrun] = 16;
		more[nrun++] = (uint8_t)(k - 4);
	}
	for (i = 0; i < nrun; i++)
		often[run[i]]++;
	code_lengths(often, LENGTHS, 7, small);
	codes(small, LENGTHS, code);
	for (nsmall = LENGTHS; nsmall > 4 && small[order[nsmall - 1]] == 0;
	    nsmall--)
		;
	bits(b, last, 1);
	bits(b, 2, 2);
	bits(b, (uint32_t)(nlit - 257), 5);
	bits(b, (uint32_t)(ndist - 1), 5);
	bits(b, (uint32_t)(nsmall - 4), 4);
	for (i = 0; i < nsmall; i++)
		bits(b, small[order[i]], 3);
	for (i = 0; i < nrun; i++) {
		bits(b, code[run[i]], small[run[i]]);
		if (run[i] >= 16)
			bits(b, more[i], run[i] == 16 ? 2 : run[i] == 17 ? 3 :
			    7);
	}
	for (i = 0; i < n; i++) {
		if (s[i].dist == 0) {
			bits(b, lit_code[s[i].len], len[s[i].len]);
			continue;
		}
		k = place_in(length_from, 29, s[i].len);
		bits(b, lit_code[257 + k], len[257 + k]);
		bits(b, (uint32_t)(s[i].len - length_from[k]), length_more[k]);
		k = place_in(distance_from, 30, s[i].dist);
		bits(b, dist_code[k], len[nlit + k]);
		bits(b, (uint32_t)(s[i].dist - distance_from[k]),
		    distance_more[k]);
	}
	bits(b, lit_code[256], len[256]);
}

static uint32_t
hash_at(const uint8_t *p)
{
	uint32_t v;

	memcpy(&v, p, 4);
	return v * 2654435761u >> 17;
}

void
pack(const uint8_t *data, size_t n, struct buf *out)
{
	/* Where these four bytes were last, + 1, and from there on back */
	size_t *head = xcalloc(HASHES, sizeof(*head)), *was = xcalloc(NEAR,
	    sizeof(*was)), i = 0, k;
	struct symbol *s = xmalloc(sizeof(*s) * SYMBOLS);
	struct bits b = { .out = out };
	uint32_t s1 = 1, s2 = 0;
	int ns = 0;

	buf_add(out, "\x78\x9c", 2);
	while (i < n) {
		size_t best = 0, from = 0, most = n - i < LONGEST ? n - i :
		    LONGEST, at, len;
		int tries = TRIES;

		if (most >= SHORTEST) {
			for (at = head[hash_at(data + i)]; at != 0 && tries-- >
			    0 && i - (at - 1) <= NEAR; at = was[(at - 1) %
			    NEAR]) {
				const uint8_t *p = data + at - 1, *q = data + i;

				if (best > 0 && p[best] != q[best])
					continue;
				for (len = 0; len < most && p[len] == q[len];
				    len++)
					;
				if (len > best) {
					best = len;
					from = i - (at - 1);
				}
				if (best == most)
					break;
			}
		}
		if (best >= SHORTEST)
			s[ns++] = (struct symbol){ (uint16_t)best,
			    (uint16_t)from };
		else {
			best = 1;
			s[ns++] = (struct symbol){ data[i], 0 };
		}
		/* In long ones, not every place has to be known. */
		for (k = 0; k < best; k++)
			if (i + k + 4 <= n && (k < 16 || k + 4 >= best)) {
				uint32_t h = hash_at(data + i + k);

				was[(i + k) % NEAR] = head[h];
				head[h] = i + k + 1;
			} else
				was[(i + k) % NEAR] = 0;
		i += best;
		if (ns == SYMBOLS) {
			block(&b, s, ns, false);
			ns = 0;
		}
	}
	block(&b, s, ns, true);
	if (b.n > 0)
		bits(&b, 0, 8 - b.n);
	for (i = 0; i < n;) {
		size_t end = n - i > 5000 ? i + 5000 : n;

		for (; i < end; i++) {
			s1 += data[i];
			s2 += s1;
		}
		s1 %= 65521;
		s2 %= 65521;
	}
	for (k = 0; k < 4; k++)
		buf_char(out, (char)((s2 << 16 | s1) >> (24 - k * 8) & 255));
	free(s);
	free(head);
	free(was);
}

/* ---- JPEG ---- */

/* The usual tables of the standard, in its annex K */
static const uint8_t zigzag[] = { 0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18,
	11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
	35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59,
	52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63 };
static const uint8_t coarse[2][64] = { { 16, 11, 10, 16, 24, 40, 51, 61, 12, 12,
	14, 19, 26, 58, 60, 55, 14, 13, 16, 24, 40, 57, 69, 56, 14, 17, 22, 29,
	51, 87, 80, 62, 18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81,
	104, 113, 92, 49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112,
	100, 103, 99 }, { 17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99,
	99, 99, 99, 24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99,
	99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
	99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99 } };
static const uint8_t dc_count[2][16] = { { 0, 1, 5, 1, 1, 1, 1, 1, 1 },
	{ 0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1 } };
static const uint8_t dc_value[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };

struct huffman {
	uint16_t code[256];
	uint8_t len[256];
	uint8_t count[16], value[256];
	int n;
};

static void
huffman_ready(struct huffman *h)
{
	int code = 0, i, k = 0, j;

	for (i = 0; i < 16; i++) {
		for (j = 0; j < h->count[i]; j++, k++) {
			h->code[h->value[k]] = (uint16_t)code++;
			h->len[h->value[k]] = (uint8_t)(i + 1);
		}
		code <<= 1;
	}
	h->n = k;
}

/* The best code for what there is. The one of only ones mustn't be used, so
 * there's one more that's never needed. */
static void
huffman_for(struct huffman *h, const uint32_t *often)
{
	uint32_t all[257];
	uint8_t len[257];
	int i, k, longest = 0;

	memcpy(all, often, 256 * sizeof(*all));
	all[256] = 1;
	code_lengths(all, 257, 16, len);
	memset(h, 0, sizeof(*h));
	/* The extra one has to be the last of the longest. */
	for (i = 0; i < 257; i++)
		if (len[i] > longest)
			longest = len[i];
	if (len[256] != longest)
		for (i = 0; i < 256; i++)
			if (len[i] == longest) {
				len[i] = len[256];
				break;
			}
	for (k = 1; k <= 16; k++)
		for (i = 0; i < 256; i++)
			if (len[i] == k) {
				h->count[k - 1]++;
				h->value[h->n++] = (uint8_t)i;
			}
	huffman_ready(h);
}

struct jpeg_out {
	struct buf *out;
	uint32_t v;
	int n;
};

static void
jpeg_bits(struct jpeg_out *b, uint32_t v, int n)
{
	b->v = b->v << n | (v & ((1u << n) - 1));
	b->n += n;
	while (b->n >= 8) {
		uint8_t c = (uint8_t)(b->v >> (b->n - 8));

		buf_char(b->out, (char)c);
		if (c == 0xff)
			buf_char(b->out, 0);
		b->n -= 8;
	}
}

static void
marker(struct buf *b, int what, size_t n)
{
	buf_char(b, (char)0xff);
	buf_char(b, (char)what);
	buf_char(b, (char)((n + 2) >> 8));
	buf_char(b, (char)((n + 2) & 255));
}

static int
size_of(int v)
{
	int n = 0;

	for (v = abs(v); v > 0; v >>= 1)
		n++;
	return n;
}

/* One block of 8 by 8: how often what is needed (b is NULL), or its bits */
static void
jpeg_block(struct jpeg_out *b, const int16_t *v, int before,
    struct huffman *ac, const struct huffman *dc, uint32_t *often)
{
	int d = v[0] - before, n = size_of(d), i, zeros = 0;

	if (b != NULL) {
		jpeg_bits(b, dc->code[n], dc->len[n]);
		if (n > 0)
			jpeg_bits(b, (uint32_t)(d < 0 ? d - 1 : d), n);
	}
	for (i = 1; i < 64; i++) {
		if (v[i] == 0) {
			zeros++;
			continue;
		}
		for (; zeros > 15; zeros -= 16)
			if (b != NULL)
				jpeg_bits(b, ac->code[0xf0], ac->len[0xf0]);
			else
				often[0xf0]++;
		n = size_of(v[i]);
		if (b != NULL) {
			jpeg_bits(b, ac->code[zeros << 4 | n], ac->len[zeros <<
			    4 | n]);
			jpeg_bits(b, (uint32_t)(v[i] < 0 ? v[i] - 1 : v[i]), n);
		} else
			often[zeros << 4 | n]++;
		zeros = 0;
	}
	if (zeros > 0) {
		if (b != NULL)
			jpeg_bits(b, ac->code[0], ac->len[0]);
		else
			often[0]++;
	}
}

void
jpeg_write(const uint32_t *px, int w, int h, int stride, int quality,
    struct buf *out)
{
	int across = (w + 7) / 8, down = (h + 7) / 8, x, y, i, k, u, c, scale =
	    quality < 50 ? 5000 / quality : 200 - quality * 2;
	int16_t *all = xmalloc(sizeof(*all) * 64 * 3 * (size_t)across *
	    (size_t)down), *v = all;
	uint32_t often[2][256] = { { 0 } };
	struct huffman dc[2] = { 0 }, ac[2];
	float wave[8][8], step[2][64];
	uint8_t table[2][64];
	struct jpeg_out b = { .out = out };
	int before[3] = { 0 };

	for (k = 0; k < 8; k++)
		for (x = 0; x < 8; x++)
			wave[k][x] = cosf((float)((2 * x + 1) * k) *
			    3.14159265f / 16) * (k == 0 ? 0.35355339f : 0.5f);
	for (c = 0; c < 2; c++)
		for (i = 0; i < 64; i++) {
			k = (coarse[c][i] * scale + 50) / 100;
			table[c][i] = (uint8_t)(k < 1 ? 1 : k > 255 ? 255 : k);
			step[c][i] = 1 / (float)table[c][i];
		}
	for (y = 0; y < down; y++)
		for (x = 0; x < across; x++) {
			float in[3][64];

			for (i = 0; i < 64; i++) {
				int px_x = x * 8 + i % 8, px_y = y * 8 + i / 8;
				uint32_t p = px[(size_t)(px_y < h ? px_y : h -
				    1) * (size_t)stride + (size_t)(px_x < w ?
				    px_x : w - 1)];
				float r = (float)(p >> 16 & 255), g = (float)(p
				    >> 8 & 255), l = (float)(p & 255);

				in[0][i] = 0.299f * r + 0.587f * g + 0.114f * l
				    - 128;
				in[1][i] = -0.168736f * r - 0.331264f * g +
				    0.5f * l;
				in[2][i] = 0.5f * r - 0.418688f * g -
				    0.081312f * l;
			}
			for (c = 0; c < 3; c++, v += 64) {
				float half[64], sum;

				for (k = 0; k < 8; k++)
					for (u = 0; u < 8; u++) {
						for (sum = 0, i = 0; i < 8; i++)
							sum += in[c][k * 8 + i]
							    * wave[u][i];
						half[k * 8 + u] = sum;
					}
				for (i = 0; i < 64; i++) {
					int at = zigzag[i];

					for (sum = 0, k = 0; k < 8; k++)
						sum += half[k * 8 + at % 8] *
						    wave[at / 8][k];
					v[i] = (int16_t)lrintf(sum * step[c >
					    0][at]);
				}
			}
		}
	for (c = 0; c < 2; c++) {
		memcpy(dc[c].count, dc_count[c], 16);
		memcpy(dc[c].value, dc_value, 12);
		huffman_ready(&dc[c]);
	}
	for (v = all, i = 0; i < across * down * 3; i++, v += 64)
		jpeg_block(NULL, v, 0, NULL, NULL, often[i % 3 > 0]);
	huffman_for(&ac[0], often[0]);
	huffman_for(&ac[1], often[1]);

	buf_add(out, "\xff\xd8", 2);
	marker(out, 0xe0, 14);
	buf_add(out, "JFIF\0\1\1\0\0\1\0\1\0\0", 14);
	for (c = 0; c < 2; c++) {
		marker(out, 0xdb, 65);
		buf_char(out, (char)c);
		for (i = 0; i < 64; i++)
			buf_char(out, (char)table[c][zigzag[i]]);
	}
	marker(out, 0xc0, 15);
	buf_char(out, 8);
	buf_char(out, (char)(h >> 8));
	buf_char(out, (char)(h & 255));
	buf_char(out, (char)(w >> 8));
	buf_char(out, (char)(w & 255));
	buf_add(out, "\3\1\x11\0\2\x11\1\3\x11\1", 10);
	for (c = 0; c < 4; c++) {
		const struct huffman *t = c < 2 ? &dc[c] : &ac[c - 2];

		marker(out, 0xc4, 17 + (size_t)t->n);
		buf_char(out, (char)(c < 2 ? c : 0x10 + c - 2));
		buf_add(out, (const char *)t->count, 16);
		buf_add(out, (const char *)t->value, (size_t)t->n);
	}
	marker(out, 0xda, 10);
	buf_add(out, "\3\1\0\2\x11\3\x11\0\x3f\0", 10);
	for (v = all, i = 0; i < across * down * 3; i++, v += 64) {
		c = i % 3;
		jpeg_block(&b, v, before[c], &ac[c > 0], &dc[c > 0], NULL);
		before[c] = v[0];
	}
	if (b.n > 0)
		jpeg_bits(&b, 0x7f, 8 - b.n);
	buf_add(out, "\xff\xd9", 2);
	free(all);
}
