/* SPDX-License-Identifier: 0BSD */
/* AV1: what its parts share. Written from the specification of its bitstream
 * and decoding process. */
#ifndef AV1INT_H
#define AV1INT_H

#include <string.h>

#include "crew.h"
#include "film.h"

/* All samples have two bytes, so that there's only one of everything. */
typedef uint16_t pix;

/* Sizes of blocks: 4 times 4, 4 times 8 and so on, then the long ones */
enum { B4, B4X8, B8X4, B8, B8X16, B16X8, B16, B16X32, B32X16, B32, B32X64,
	B64X32, B64, B64X128, B128X64, B128, B4X16, B16X4, B8X32, B32X8,
	B16X64, B64X16, B_SIZES, B_NONE = B_SIZES };

/* Sizes of transforms */
enum { T4, T8, T16, T32, T64, T4X8, T8X4, T8X16, T16X8, T16X32, T32X16,
	T32X64, T64X32, T4X16, T16X4, T8X32, T32X8, T16X64, T64X16, T_SIZES };

/* Kinds of transforms: first what's done down, then across. SIN: the other
 * way round. */
enum { DCT_DCT, ADST_DCT, DCT_ADST, ADST_ADST, FLIP_DCT, DCT_FLIP, FLIP_FLIP,
	ADST_FLIP, FLIP_ADST, PLAIN, DCT_PLAIN, PLAIN_DCT, ADST_PLAIN,
	PLAIN_ADST, FLIP_PLAIN, PLAIN_FLIP, WHT };

/* How a block is made from what's around it, */
enum { W_DC, W_V, W_H, W_45, W_135, W_113, W_157, W_203, W_67, W_SMOOTH,
	W_SMOOTH_V, W_SMOOTH_H, W_PAETH, W_LUMA,
/* or from earlier pictures */
	W_NEAREST, W_NEAR, W_GLOBAL, W_NEW, W_NEAREST2, W_NEAR2,
	W_NEAREST_NEW, W_NEW_NEAREST, W_NEAR_NEW, W_NEW_NEAR, W_GLOBAL2,
	W_NEW2 };

enum { FROM_NONE = -1, FROM_HERE, LAST, LAST2, LAST3, GOLDEN, BACK, ALT2, ALT,
	FROM_ALL };
enum { F_KEY, F_MOVES, F_STILL, F_SWITCH };
enum { BY_WEDGE, BY_DIFFERENCE, BY_HALF, BY_STILL, BY_DISTANCE };
enum { SIMPLE, OVERLAP, WARP };
enum { G_NONE, G_MOVE, G_TURN, G_ALL };
enum { R_NONE, R_WIENER, R_GUIDED, R_EITHER };
enum { SMOOTH_ANY = 4 };

extern const uint8_t b_w4[B_SIZES], b_h4[B_SIZES];	/* in 4 pixels */
extern const uint8_t t_w[T_SIZES], t_h[T_SIZES];	/* their logarithm */
extern const uint8_t t_least[T_SIZES], t_most[T_SIZES];	/* as squares */

struct move {
	int16_t y, x;		/* in eighths */
};

struct odds;
struct coef_odds;

/* A motion that's the same for the whole picture, or a block that's turned */
struct warp {
	int32_t by[6];
	int16_t a, b, c, d;
	uint8_t kind;
	bool ok;
};

/* A block. Each 4 times 4 pixels have a pointer to theirs. */
struct part {
	struct move move[2];
	int8_t from[2];
	uint8_t size, way, color_way;
	uint8_t tx;
	uint8_t row, col;		/* where in 128 times 128 */
	uint8_t segment;
	uint8_t filter[2];
	uint8_t palette[2];		/* how many colors */
	int8_t smoothing[4];
	bool skip, skip_way, moves, masked, even;
};

struct grain {
	bool on, overlap, limit, from_luma;
	uint16_t seed;
	uint8_t n[3];
	uint8_t at[3][14], much[3][14];
	uint8_t shift, lag, coef_shift, scale_shift;
	int8_t coefs[3][25];
	int mult[3], luma_mult[3], offset[3];
};

/* A picture and what later ones need of it */
struct shot {
	int uses;
	struct shot *next;		/* of those that aren't used */
	int w, h, wide;			/* wide: after it was stretched */
	int cols, rows;			/* in 4 pixels */
	int sx, sy, depth, planes;
	pix *p[3];
	ptrdiff_t s[3];			/* in samples */
	pix *mem;
	size_t room;
	uint8_t kind, space;
	bool shown_later, full;
	int hint, hints[FROM_ALL];
	struct past {
		struct move move;
		int8_t from;
	} *past;			/* for each 8 times 8 pixels */
	uint8_t *segments;
	size_t cells;
	struct warp global[FROM_ALL];
	struct odds *odds;
	struct coef_odds *coef_odds;
	int8_t from_change[FROM_ALL], way_change[2];
	uint8_t has[8];			/* bits */
	int16_t what[8][8];
	struct grain grain;
};

enum { S_QUANT, S_SMOOTH, S_FROM = 5, S_SKIP, S_GLOBAL };

/* The header of the sequence */
struct sequence {
	uint8_t profile;
	bool still, short_header, equal_times, model;
	int delay_bits, removal_bits, time_bits, points_n;
	struct {
		int layers;
		bool model;
	} points[32];
	int w_bits, h_bits, w, h;
	bool ids;
	int id_bits, id_more;
	bool big, filters, edges, mixed, masked, warped, two_filters, order;
	bool distance, past;
	uint8_t screen, whole;		/* 2: pictures say it */
	int order_bits;
	bool stretched, cdef, restored;
	uint8_t depth, planes, sx, sy, colors, curve, matrix;
	bool full, separate_uv, grain;
};

/* The header of a picture */
struct picture {
	uint8_t kind;
	bool shown, shown_later, still, resilient, fixed_odds, screen, whole;
	bool copies, fine, switchable, use_past, keep_odds;
	uint8_t primary, renew, smooth;
	bool again;			/* it's an old one */
	int order;
	uint8_t from[7];		/* which of the eight */
	bool backward[FROM_ALL];
	int denom;			/* 8: not stretched */
	int cols_n, rows_n, cols_bits, rows_bits, size_bytes, odds_tile;
	int col_at[65], row_at[65];
	int quant;
	int quants[3][2];		/* changes for the first and others */
	bool weighted, lossless, all_lossless;
	uint8_t weights[3];
	bool segmented, seg_renew, seg_past, seg_first;
	uint8_t seg_last;
	bool seg_lossless[8];
	bool quant_change, level_change, level_many;
	uint8_t quant_shift, level_shift;
	uint8_t level[4], sharp;
	bool level_by;
	uint8_t cdef_damp, cdef_bits, cdef[2][8][2];
	uint8_t restore[3];
	int unit[3];
	bool restored;
	bool tx_any, tx_few, two, skip_ok, warped;
	int8_t skip_from[2];
};

struct restored {
	uint8_t kind, set;
	int8_t taps[2][3], share[2];
};

struct av1 {
	struct sequence q;
	bool has_q;
	int layer[2];
	struct picture f;
	bool has_f;
	struct shot *old[8];
	struct shot *now, *spare;
	int spare_n;
	struct shot *shown;		/* what the last frame is in */
	int hints[FROM_ALL], cols;
	int tile;			/* the next one */

	/* For this picture */
	size_t cells;
	struct part *parts, **at;	/* one for each 4 times 4 pixels */
	uint8_t *tx[2];			/* in the smoothing's grid */
	struct past *field;		/* moves, and over how many pictures */
	const uint8_t *segments;	/* of an earlier one */
	int8_t *cdef;			/* for 64 times 64 */
	struct restored *units[3];
	int units_w[3], units_h[3];
	size_t units_room[3];
	struct here *here[CREW_MOST];
	struct crew *crew;
	uint16_t evens[256];	/* for the guided filter */
	bool has_crew;
	struct odds *odds;		/* those to begin a tile with */
	struct coef_odds *coef_odds;

	pix *second;			/* for what's done afterwards */
	size_t second_room;
	struct shot out;		/* with grain on it */
	size_t out_room;
};

/* ---- Where it's reading ---- */
struct bools {
	const uint8_t *at, *end;
	uint64_t value;
	uint32_t range;
	int left;			/* bits beyond those that count */
	bool fixed;
};

#define MOVES_MOST 8
#define EDGE (128 * 2 + 32)

struct here {
	struct av1 *v;
	struct bools b;
	struct odds *o;
	struct coef_odds *co;
	int top, bottom, first, end;	/* of the tile, in 4 pixels */
	bool bad;
	int quant;
	bool read_changes;
	int8_t smoothing[4];
	int8_t taps[3][2][3], share[3][2];

	/* To the left, and above: that belongs to the whole picture */
	uint8_t left_level[3][32], left_dc[3][32], left_same[32];
	uint8_t left_tx[32];
	uint8_t *above_level[3], *above_dc[3], *above_same, *above_tx;
	pix left_colors[32][2][8], (*above_colors)[2][8];
	uint64_t done[3][34];		/* in this big block */

	/* This block */
	struct part *k;
	const struct part *above, *left;	/* NULL: none */
	int row, col;
	bool colors, above_uv, left_uv;
	bool lossless, copies;
	int8_t angle[2];
	int8_t shares[2];		/* of brightness in the colors */
	uint8_t few_way;		/* 5: none */
	uint8_t motion, mix, mixed_way, wedge;
	bool mixed, mixed_wedge, wedge_sign, mask_sign;
	int luma_w, luma_h;
	pix palette[3][8];
	uint8_t picks[2][64 * 64];
	uint8_t tx_kind[32 * 32];
	int steps[3][2];
	const uint8_t *weights[3];	/* NULL: all the same */

	/* Candidates for moves */
	struct move moves[MOVES_MOST + 2][2], global[2];
	int moves_weight[MOVES_MOST + 2], moves_n, moves_new, close;
	bool match;
	uint8_t next_kind[MOVES_MOST + 2];
	uint8_t new_kind, zero_kind, ref_kind;
	int samples_n, samples_seen;
	int samples[8][4];
	struct warp warp;

	uint8_t levels[36 * 37 + 16];
	int32_t coefs[32 * 32] __attribute__((aligned(32)));
	pix luma[32 * 32];
	int16_t two[2][128 * 128] __attribute__((aligned(32)));
	uint8_t masks[128 * 128];
	pix edge[EDGE * EDGE];
	pix lap[128 * 128];
	int16_t mid[(128 * 2 + 16) * 136] __attribute__((aligned(32)));
};

static inline bool
inside(const struct here *h, int row, int col)
{
	return row >= h->top && row < h->bottom && col >= h->first &&
	    col < h->end;
}

static inline const struct part *
part_at(const struct av1 *v, int row, int col)
{
	return v->at[(size_t)row * (size_t)v->now->cols + (size_t)col];
}

static inline int
clip(int v, int least, int most)
{
	return v < least ? least : v > most ? most : v;
}

static inline int min(int a, int b) { return a < b ? a : b; }
static inline int max(int a, int b) { return a > b ? a : b; }
static inline int high_bit(uint32_t v) { return 31 - __builtin_clz(v); }

/* In halves away from zero */
static inline int64_t
rounded(int64_t v, int bits)
{
	int64_t half = bits > 0 ? (int64_t)1 << (bits - 1) : 0;

	return v < 0 ? -((-v + half) >> bits) : (v + half) >> bits;
}

/* From one picture to another, in time */
static inline int
time_from(const struct av1 *v, int a, int b)
{
	int half;

	if (!v->q.order)
		return 0;
	half = 1 << (v->q.order_bits - 1);
	a -= b;
	return (a & (half - 1)) - (a & half);
}

/* av1read.c */
struct here *here_new(struct av1 *v, size_t cols);
void here_free(struct here *h);
void av1_odds_usual(struct shot *s);
void av1_coef_odds_usual(struct shot *s, int quant);
size_t av1_odds_size(size_t *coefs);
void av1_odds_again(struct shot *s);
bool tile_read(struct here *h, int row, int col, const uint8_t *data,
    size_t n);
void tile_odds(struct here *h, struct shot *to);
int quant_for(const struct av1 *v, int segment, int now);

/* av1move.c */
void past_moves(struct av1 *v);
void moves_keep(struct av1 *v);
void moves_find(struct here *h, bool two);
bool may_overlap(const struct here *h);
void samples_find(struct here *h);
bool warp_slopes(struct warp *w);
void warp_from(struct here *h);

/* av1make.c: blocks out of others */
void make_still(struct here *h, int plane, int x, int y, bool left, bool above,
    bool above_right, bool below_left, int way, int w, int h2);
void make_palette(struct here *h, int plane, int x, int y, int x4, int y4,
    int tx);
void make_from_luma(struct here *h, int plane, int x, int y, int tx);
void make_moved(struct here *h, int plane, int x, int y, int w, int h2,
    int row, int col);
void make_start(void);
bool scaled(const struct av1 *v, int from);

/* av1tx.c: c has the coefficients, and is all 0 afterwards. last: of them, in
 * their order */
void av1_undo(int32_t *c, int tx, int kind, int rows, int cols, pix *to,
    ptrdiff_t stride, int depth);

/* av1after.c: what's done with the whole picture */
void av1_after(struct av1 *v);

/* av1grain.c */
void grain_add(struct av1 *v, const struct shot *s, struct shot *to);

#endif
