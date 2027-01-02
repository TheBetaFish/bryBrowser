/* SPDX-License-Identifier: 0BSD */
/* Style sheets, and what they mean for each element. */
#ifndef CSS_H
#define CSS_H

#include "dom.h"

/* Words that properties can have. A word is stored as its number. */
#define WORDS(W) \
	W(none, "none") W(auto, "auto") W(normal, "normal") W(block, "block") \
	W(inline, "inline") W(inline_block, "inline-block") W(flex, "flex") \
	W(inline_flex, "inline-flex") W(grid, "grid") \
	W(inline_grid, "inline-grid") W(table, "table") \
	W(inline_table, "inline-table") W(table_row, "table-row") \
	W(table_row_group, "table-row-group") \
	W(table_header_group, "table-header-group") \
	W(table_footer_group, "table-footer-group") \
	W(table_cell, "table-cell") W(table_column, "table-column") \
	W(table_column_group, "table-column-group") \
	W(table_caption, "table-caption") W(list_item, "list-item") \
	W(flow_root, "flow-root") W(contents, "contents") \
	W(static_, "static") W(relative, "relative") W(absolute, "absolute") \
	W(fixed, "fixed") W(sticky, "sticky") W(left, "left") \
	W(right, "right") W(center, "center") W(justify, "justify") \
	W(start, "start") W(end, "end") W(both, "both") W(top, "top") \
	W(bottom, "bottom") W(middle, "middle") W(baseline, "baseline") \
	W(sub, "sub") W(super, "super") W(text_top, "text-top") \
	W(text_bottom, "text-bottom") W(visible, "visible") \
	W(hidden, "hidden") W(collapse, "collapse") W(scroll, "scroll") W(text, "text") W(padding_box, "padding-box") \
	W(clip, "clip") W(nowrap, "nowrap") W(pre, "pre") \
	W(pre_wrap, "pre-wrap") W(pre_line, "pre-line") \
	W(break_spaces, "break-spaces") W(uppercase, "uppercase") \
	W(lowercase, "lowercase") W(capitalize, "capitalize") \
	W(disc, "disc") W(circle, "circle") W(square, "square") \
	W(decimal, "decimal") W(decimal_leading_zero, "decimal-leading-zero") \
	W(lower_alpha, "lower-alpha") W(upper_alpha, "upper-alpha") \
	W(lower_latin, "lower-latin") W(upper_latin, "upper-latin") \
	W(lower_roman, "lower-roman") W(upper_roman, "upper-roman") \
	W(inside, "inside") W(outside, "outside") \
	W(content_box, "content-box") W(border_box, "border-box") \
	W(row, "row") W(row_reverse, "row-reverse") W(column, "column") \
	W(column_reverse, "column-reverse") W(wrap, "wrap") \
	W(wrap_reverse, "wrap-reverse") W(flex_start, "flex-start") \
	W(flex_end, "flex-end") W(space_between, "space-between") \
	W(space_around, "space-around") W(space_evenly, "space-evenly") \
	W(stretch, "stretch") W(separate, "separate") W(fill, "fill") \
	W(contain, "contain") W(cover, "cover") W(scale_down, "scale-down") \
	W(break_all, "break-all") W(keep_all, "keep-all") \
	W(break_word, "break-word") W(anywhere, "anywhere") \
	W(ellipsis, "ellipsis") W(repeat, "repeat") \
	W(repeat_x, "repeat-x") W(repeat_y, "repeat-y") \
	W(no_repeat, "no-repeat") W(solid, "solid") W(dashed, "dashed") \
	W(dotted, "dotted") W(double_, "double") W(groove, "groove") \
	W(ridge, "ridge") W(inset, "inset") W(outset, "outset") \
	W(self_start, "self-start") W(self_end, "self-end") \
	W(dense, "dense") W(min_content, "min-content") \
	W(max_content, "max-content") W(fit_content, "fit-content") \
	W(all, "all") W(stroke, "stroke") W(painted, "painted") \
	W(avoid, "avoid") W(avoid_page, "avoid-page") W(always, "always") \
	W(page, "page") W(recto, "recto") W(verso, "verso") \
	W(visiblepainted, "visiblepainted") W(size, "size") \
	W(inline_size, "inline-size") W(balance, "balance") \
	W(pretty, "pretty") W(stable, "stable") W(smooth, "smooth") \
	W(content, "content") W(thin, "thin") W(pixelated, "pixelated") \
	W(crisp_edges, "crisp-edges") W(wavy, "wavy") \
	W(high_quality, "high-quality") W(balance_all, "balance-all") \
	W(avoid_column, "avoid-column") W(length, "\1")

enum word {
#define W(name, text) W_##name,
	WORDS(W)
#undef W
	W_COUNT
};

/* A length: px plus a share of something. With an op it's the smaller ('<') or
 * the larger ('>') one of two. Or it's a word, like auto. */
struct len {
	float px, pct;
	float px2, pct2;
	char op;
	uint8_t word;		/* W_length, or a word */
};

enum { TOP, RIGHT, BOTTOM, LEFT };
enum { DECO_UNDER = 1, DECO_OVER = 2, DECO_THROUGH = 4 };

struct pivot {
	struct len x, y, z;
};

struct vars;

enum { COLOR_CURRENT = 0x00c0c0c1 };

struct back {			/* a picture in the background */
	const char *image;	/* url(...) or some gradient */
	struct len x, y, w, h;
	uint8_t size, repeat;	/* W_cover and so on */
	uint8_t clip, origin;	/* W_content_box and so on */
	bool still;		/* it stays where it is in the window */
};

/* What there is for pictures inside, besides fill and stroke */
enum { SVG_WIDTH, SVG_FILL_OPACITY, SVG_STROKE_OPACITY, SVG_FILL_RULE, SVG_CAP,
    SVG_JOIN, SVG_DASH, SVG_DASH_AT, SVG_ANCHOR, SVG_MORE };

struct shadows {		/* the first one is on top */
	int n;
	struct shadow {
		float x, y, blur, spread;
		uint32_t color;		/* or COLOR_CURRENT */
		bool inside;
	} s[];
};

struct style {
	uint8_t display, position, floating, clear, visibility;
	uint8_t overflow_x, overflow_y, white_space, text_align;
	uint8_t text_transform, list_type, list_place, box_sizing;
	uint8_t flex_direction, flex_wrap, justify_content, align_content;
	uint8_t align_items, align_self, justify_items, justify_self;
	uint8_t collapse, object_fit, table_layout, caption_side;
	uint8_t word_break, overflow_wrap, text_overflow;
	uint8_t valign, border_style[4], grid_flow;
	uint8_t break_before, break_after, break_inside;	/* on paper */
	uint8_t deco, deco_all;
	bool bold, italic, mono, icons, z_auto, ruby;
	bool inline_level;	/* before float and position had their say */
	bool set_margin_auto;
	float font_size, opacity, grow, shrink, ratio, border_width[4];
	int order, z, weight;
	uint32_t color, bg, border_color[4], deco_color;
	uint32_t fill;		/* of the letters, or COLOR_CURRENT */
	uint8_t bg_clip, content_seen, pointer;	/* pointer-events */
	uint8_t outline_style;
	bool outline_said;	/* there's a rule for it */
	uint32_t outline_color;
	float outline_width, outline_off;
	bool turns;		/* the transform does more than moving */
	bool stacks;		/* what's in it is one thing for the others */
	bool slides;		/* it's on its way with opacity or transform:
				 * so it's a group, and only that is new */
	uint8_t mix;		/* mix-blend-mode, from blend.h */
	bool one_sided, deep;	/* backface-visibility, transform-style */
	bool space;		/* it's deep, and nothing makes it flat */
	struct len line_height, valign_by;
	struct len margin[4], padding[4], inset[4], radius[4];
	struct len radius_down[4];	/* if the corners aren't circles */
	bool ovals;		/* ...which this says */
	struct len width, height, min_width, max_width, min_height, max_height;
	struct len basis, gap_row, gap_column, indent, letter;
	struct len move_x, move_y;	/* transform, if it only moves things */
	struct len also_x, also_y;	/* translate */
	struct pivot origin;	/* what it turns around */
	struct len eye;		/* perspective: how far away one looks from */
	struct pivot eye_at;
	struct len spacing_x, spacing_y;
	/* Containers: what sort of one it is, and the room in the one around */
	uint8_t holder;
	float in_w, in_h;		/* or 0 */
	uint8_t wrap_style, deco_style, last_align, choose, crisp, appearance;
	uint8_t glides, bar_width, snap_stop, over_x, over_y;	/* scrolling */
	uint8_t rule_style, span_all, column_fill, field_size;
	bool old_box;			/* display: -webkit-box */
	float tab;			/* so many spaces, or -px */
	float zoom;
	int clamp;			/* so many lines at most, or 0 */
	int columns;			/* or 0 */
	uint32_t accent, caret, rule_color;	/* the first two: 0 is auto */
	struct len deco_off, deco_thick, word_gap, column_w, rule_w;
	struct len scroll_pad[4], scroll_margin[4], shape_margin;
	struct pivot spot;		/* object-position */
	/* From here on there are addresses. */
	const char *transform, *rotate, *scale, *filter, *clip_path;
	const struct style *clip_from;	/* its background is in the letters */
	bool items;			/* a flex box or grid holds what's in
					 * it */
	const char *bg_image, *bg_place, *bg_sizes, *bg_repeats;	/* lists */
	const char *bg_clips, *bg_origins, *bg_stills;
	const struct back *back;	/* the same, ready to use; top first */
	int nback;
	/* mask: what of it can be seen */
	const char *mask_image, *mask_place, *mask_sizes, *mask_repeats;
	const char *mask_clips, *mask_with;
	const struct back *mask;
	int nmask;
	const struct shadows *shadow, *glow;	/* the box's, the letters' */
	const char *family;		/* or NULL */
	const struct faces *faces;	/* from letters.h, or NULL */
	const char *content;
	const char *count_reset, *count_set, *count_add;
	const char *svg_fill, *svg_stroke;	/* for pictures inside */
	const char *svg_more[SVG_MORE];
	const char *grid_columns, *grid_rows, *grid_areas;
	const char *auto_columns, *auto_rows;
	const char *column_start, *column_end, *row_start, *row_end, *area;
	const char *isolation, *will_change, *contain, *mixed, *cut;
	const char *bg_mixed;	/* background-blend-mode */
	const char *holder_name, *behind;	/* behind: backdrop-filter */
	const char *bar_color, *snap_type, *snap_align;
	const char *shape_outside;
	/* What's placed by something else: the names, and the lengths that have
	 * anchor() in them, as they were said */
	const char *anchor_name, *anchor, *anchor_area, *anchor_tries;
	const char *by_anchor[4], *size_anchor[2];
	/* Animations that go along with scrolling */
	const char *anim_lines, *anim_from, *anim_to;
	const char *line_name, *line_axis, *seen_name, *seen_axis;
	const char *trans_ways;
	/* What moves, and how */
	const char *trans_props, *trans_times, *trans_waits, *trans_eases;
	const char *anim_names, *anim_times, *anim_waits, *anim_eases;
	const char *anim_counts, *anim_ways, *anim_fills, *anim_stops;
	const struct vars *vars;
	const struct style *base;	/* this one is moving: what it would
					 * be otherwise */
};

/* A turned, scaled... box: where a point (x, y, z) of it goes, as 16 numbers by
 * columns like in matrix3d(), around its top left corner */
void css_matrix(const struct style *st, float w, float h, double *m);
/* For a transform by itself. False if it isn't one */
bool css_turned(const char *s, double *m);
void css_matrix_say(const double *m, float zoom, struct buf *b);
/* m times k */
void css_times(double *m, const double *k);

struct sheet;

/* What style sheets can ask about */
struct surround {
	float width, height;	/* of the page's part of the window, in pixels */
	float zoom;		/* a CSS pixel is this many real ones */
	bool dark;
	bool print;		/* it's for paper */
};

/* The text is copied. Imports are added to the list, as addresses. */
struct sheet *css_parse(const char *text, size_t n, const char *base,
    const char *media, const char *layer);
void css_free(struct sheet *s);
int css_imports(const struct sheet *s);
const char *css_import(const struct sheet *s, int i, const char **media,
    const char **layer);
const char *css_base(const struct sheet *s);

/* @font-face */
struct face_rule {
	const char *family, *src;
	const char *range;		/* or NULL */
	int light, heavy;		/* the weights it's for */
	bool italic;
};
int css_faces(const struct sheet *s);
/* NULL if it isn't for this window */
const struct face_rule *css_face(const struct sheet *s, int i,
    const struct surround *around);

/* Give every element its style. What didn't change since the last time stays:
 * that's what's kept, which begins as NULL. */
struct motions;
struct kept;
void css_kept_free(struct kept *k);
void css_forget(struct kept *k);	/* before a sheet is freed */
/* What came of it: nothing, only other colors and the like, what looks
 * different, or what can have other sizes and places */
enum { NEWS_NONE, NEWS_LIGHT, NEWS_LOOK, NEWS_PLACE };
/* Each sheet is for the page (its root is NULL) or for one shadow tree. With
 * sheets NULL only what was marked gets new ones; false if that can't be. */
bool css_style(struct doc *d, struct sheet *const *sheets,
    const struct node *const *roots, int n,
    const struct surround *around, struct kept **keep, struct motions *moving,
    bool (*visited)(const char *url));
/* What the styles are made in */
struct arena *css_arena(struct kept *k);
int css_news(const struct kept *k, struct node *const **nodes, int *n);
/* For NEWS_LIGHT: whose group is another one now */
struct light {
	const struct style *st;
	const struct node *n;	/* or NULL, for what's before it and the like */
};
int css_light(const struct kept *k, const struct light **all);
/* Is the same drawn for both, but in other colors? 2: and its group is
 * different, 0: no */
int css_alike(const struct style *was, const struct style *is);
/* Those of them that made it NEWS_PLACE. Same: if it was placed by itself, it
 * still is, and in the same way. */
struct placed {
	struct node *n;
	bool same;
};
int css_placed(const struct kept *k, const struct placed **all);
/* Marking: what can be different after something changed. The attribute has its
 * new value; what it was can be NULL. What: see css_cares(), and 'v' for what
 * fields are like. True if it did. What came into or out of an element, or NULL
 * for some text */
enum { REACH_NOTHING, REACH_ITSELF, REACH_INSIDE, REACH_BESIDE, REACH_ALL };
bool css_mark(struct node *n, int reach);	/* false: all can be */
bool css_mark_attr(const struct kept *k, struct node *n, const char *name,
    const char *was);
bool css_mark_kind(const struct kept *k, struct node *n, char what);
bool css_mark_inside(const struct kept *k, struct node *n,
    const struct node *came);
bool css_holders(struct doc *d);
/* The style of a box that no element stands for */
struct style *css_plain(const struct style *parent, struct arena *a,
    enum word display);
extern bool css_scripts;		/* they run: for style sheets that ask */
extern bool css_still;		/* the user doesn't want things to move */
bool css_media(const char *query, const struct surround *around);
/* The page wants light text on dark, and the user, too */
bool css_dark(const struct doc *d);

static inline float
len_px(struct len l, float of)
{
	float a = l.px + l.pct * of / 100, b;

	if (l.op == 0)
		return a;
	b = l.px2 + l.pct2 * of / 100;
	return l.op == '<' ? (a < b ? a : b) : (a > b ? a : b);
}

/* Inside a line, one has an area only if there's something to be seen of it. */
static inline bool
css_filled(const struct style *s)
{
	return (s->bg >> 24) != 0 || s->bg_image != NULL;
}

static inline bool
len_is(struct len l)
{
	return l.word == W_length;
}

static inline bool
len_has_pct(struct len l)
{
	return l.word == W_length && (l.pct != 0 || (l.op != 0 &&
	    l.pct2 != 0));
}

/* A piece of a value: text that needn't end with a zero */
struct span {
	const char *s;
	size_t n;
};
/* The next piece, up to a space or up to sep. False when there's none. */
bool span_next(struct span *all, struct span *piece, char sep);
bool span_is(struct span s, const char *word);

/* For what's only looked at when it's drawn or laid out. Lengths in ems are of
 * this style. */
/* The font property for something without a node. False: it's wrong */
bool css_font(const char *text, struct style *to);
bool css_color(const struct style *st, struct span s, uint32_t *color);
/* The same without a style, for any thread */
bool css_color_plain(struct span s, uint32_t *color);
bool css_length(const struct style *st, struct span s, struct len *l);
char *css_string(struct span s);	/* "text", without the quotes */
char *css_url(struct span s);		/* url(...), or NULL */

/* A selector to look for elements with, or NULL if it makes no sense */
struct query;
struct query *css_query(const char *text, size_t n);
void css_query_free(struct query *q);
/* Scope: what :scope is, or NULL */
bool css_query_fits(const struct query *q, const struct doc *d,
    const struct node *n, const struct node *scope);
/* What could be in @supports */
bool css_supports(const char *p, size_t n);
/* Does text run from right to left there? */
bool css_backwards(const struct node *n);
/* Is there such a property? */
bool css_known(const char *name);
/* Could a style be different if the mouse is over that element (h), it's pressed
 * (a), or it or something in it has the focus (f, w)? */
bool css_cares(const struct sheet *s, const struct node *n, char what);
/* The style's value for a property, as text. False if there's nothing. */
/* A value as scripts expect it: colors as rgb(), one space at most */
void css_tidy(const char *name, struct span value, struct buf *b);
void number_say(struct buf *b, float v);
void color_say(struct buf *b, const struct style *st, uint32_t color);
bool css_value(const struct style *st, const char *name, float zoom,
    struct buf *out);
/* From edit.c: what fields are like now */
bool css_checked(const struct node *n);
bool css_empty(const struct node *n);
const char *css_entered(const struct node *n);	/* or NULL */
bool css_picked(const struct node *select, const struct node *option);

/* How two colors are mixed: as they are, or as they look, or by their hue */
enum { MIX_IN_RGB, MIX_IN_OKLAB, MIX_IN_OKLCH, MIX_IN_HSL,
    MIX_LONGER = 4 };			/* the long way around */
uint32_t css_blend(int space, uint32_t a, uint32_t b, float share_a,
    float share_b);

struct gradient {
	bool radial, conic, again;	/* repeating- */
	float angle;			/* in degrees, 0 is up */
	int to_x, to_y;			/* a corner, instead of the angle */
	int space;			/* MIX_IN_... */
	struct len x, y;		/* the middle of the others */
	bool circle;
	/* How large a radial one is: up to what, or its own size */
	enum { UP_TO_FAR_CORNER, UP_TO_NEAR_CORNER, UP_TO_FAR_SIDE,
	    UP_TO_NEAR_SIDE, UP_TO_THIS } up_to;
	struct len w, h;		/* from the middle */
	int n;
	struct {
		uint32_t color;
		struct len at;		/* or auto */
		bool hint;		/* no color, but where the middle
					 * between the two around it is */
	} stop[32];
};
/* name(what's in the brackets) */
bool span_call(struct span s, const char *name, struct span *in);
/* Its place in a list of words, or -1 */
int word_find(struct span s, const char *words);
bool css_gradient(const struct style *st, struct span s, struct gradient *g);

#endif
