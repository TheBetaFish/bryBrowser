/* SPDX-License-Identifier: 0BSD */
/* Text in BDE's letters. Some shapes that pages like aren't among them, so
 * they're here. And there are the fonts that pages bring along. */
#include "font.h"
#include "letters.h"
#include "picture.h"

#include <bde.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Shapes in a square of 100, where the letters stand on 100 */
static const struct {
	uint32_t ch;
	const char *path;
} shapes[] = {
	{ 0x25b6, "M20 25L85 60 20 95z" }, { 0x25b8, "M25 40L70 65 25 90z" },
	{ 0x25ba, "M20 35L85 62 20 90z" }, { 0x25bc, "M15 35L85 35 50 95z" },
	{ 0x25be, "M20 45L80 45 50 85z" }, { 0x25b2, "M15 95L85 95 50 35z" },
	{ 0x25b4, "M20 85L80 85 50 45z" }, { 0x25c0, "M80 25L15 60 80 95z" },
	{ 0x25c2, "M75 40L30 65 75 90z" }, { 0x25a0, "M15 30H85V100H15z" },
	{ 0x25aa, "M28 48H72V92H28z" },
	{ 0x25a1, "M15 30H85V100H15zM23 38V92H77V38z" },
	{ 0x25cf, "M15 65A35 35 0 0 1 85 65A35 35 0 0 1 15 65z" },
	{ 0x25cb, "M12 65A38 38 0 0 1 88 65A38 38 0 0 1 12 65zM20 65"
	    "A30 30 0 0 0 80 65A30 30 0 0 0 20 65z" },
	{ 0x2605, "M50 20L61 53 96 53 68 73 79 100 50 82 21 100 32 73 4 53 39 "
	    "53z" },
	{ 0x2606, "M50 20L61 53 96 53 68 73 79 100 50 82 21 100 32 73 4 53 39 "
	    "53zM50 38L44 59 22 59 41 72 35 89 50 75 65 89 59 72 78 59 56 59z" },
	{ 0x2715, "M22 40L30 32 50 57 70 32 78 40 56 65 78 90 70 98 50 73 30 "
	    "98 22 90 44 65z" },
	{ 0x2716, "M20 42L32 30 50 54 68 30 80 42 60 65 80 88 68 100 50 76 32 "
	    "100 20 88 40 65z" },
	{ 0x2714, "M12 66L24 56 40 74 78 26 92 36 42 98z" },
	{ 0x2630, "M15 35H85V44H15zM15 61H85V70H15zM15 87H85V96H15z" },
	{ 0x2665, "M50 98C10 70 8 50 14 40C24 26 44 30 50 46C56 30 76 26 86 "
	    "40C92 50 90 70 50 98z" },
	{ 0x2764, "M50 98C10 70 8 50 14 40C24 26 44 30 50 46C56 30 76 26 86 "
	    "40C92 50 90 70 50 98z" },
	{ 0x2197, "M35 35H85V85H76V51L32 95 25 88 69 44H35z" },
	{ 0x21a9, "M42 30L48 36 32 52H62A22 22 0 0 1 62 96H40V88H62A14 14 0 0 "
	    "0 62 60H32L48 76 42 82 16 56z" },
	/* An arrow that goes round: once to the left, once to the right */
	{ 0x27f2, "M20.6 47A34 34 0 1 1 24 85.9L30.1 80.7A26 26 0 1 0 27.5 "
	    "51zM10.2 41L37.9 57 13 68z" },
	{ 0x27f3, "M79.4 47A34 34 0 1 0 76 85.9L69.9 80.7A26 26 0 1 1 72.5 "
	    "51zM89.8 41L62.1 57 87 68z" },
	{ 0x2304, "M20 50L27 43 50 66 73 43 80 50 50 80z" },
	{ 0x203a, "M35 50L42 43 65 68 42 93 35 86 52 68z" },
	{ 0x2039, "M65 50L58 43 35 68 58 93 65 86 48 68z" },
};

/* Those that look nearly alike, or should not be seen at all: 0 */
static const uint16_t alike[][2] = {
	{ 0x00a0, ' ' }, { 0x2000, ' ' }, { 0x2001, ' ' }, { 0x2002, ' ' },
	{ 0x2003, ' ' }, { 0x2004, ' ' }, { 0x2005, ' ' }, { 0x2006, ' ' },
	{ 0x2007, ' ' }, { 0x2008, ' ' }, { 0x2009, ' ' }, { 0x200a, ' ' },
	{ 0x202f, ' ' }, { 0x205f, ' ' }, { 0x3000, ' ' }, { 0x2028, ' ' },
	{ 0x2029, ' ' },
	{ 0x00ad, 0 }, { 0x200b, 0 }, { 0x200c, 0 }, { 0x200d, 0 },
	{ 0x200e, 0 }, { 0x200f, 0 }, { 0x202a, 0 }, { 0x202b, 0 },
	{ 0x202c, 0 }, { 0x202d, 0 }, { 0x202e, 0 }, { 0x2060, 0 },
	{ 0x2066, 0 }, { 0x2067, 0 }, { 0x2068, 0 }, { 0x2069, 0 },
	{ 0xfeff, 0 }, { 0xfe0e, 0 }, { 0xfe0f, 0 },
	{ 0x2010, '-' }, { 0x2011, '-' }, { 0x2212, 0x2013 }, { 0x2015,
	0x2014 }, { 0x2500, 0x2014 }, { 0x2044, '/' }, { 0x2215, '/' },
	{ 0x2223, '|' }, { 0x2502, '|' }, { 0x2032, '\'' }, { 0x2033, '"' },
	{ 0x02bc, '\'' }, { 0x2027, 0xb7 }, { 0x22c5, 0xb7 }, { 0x2219, 0xb7 },
	{ 0x2043, 0x2022 }, { 0x25b9, 0x25b8 }, { 0x25bb, 0x25b6 },
	{ 0x25bf, 0x25be }, { 0x25bd, 0x25bc }, { 0x25fc, 0x25a0 },
	{ 0x25fe, 0x25aa }, { 0x2b1b, 0x25a0 }, { 0x25fb, 0x25a1 },
	{ 0x2b1c, 0x25a1 }, { 0x26ab, 0x25cf }, { 0x26aa, 0x25cb },
	{ 0x2b50, 0x2605 }, { 0x2717, 0x2715 }, { 0x2718, 0x2716 },
	{ 0x274c, 0x2716 }, { 0x00d7, 'x' }, { 0x2705, 0x2714 },
	{ 0x276f, 0x203a }, { 0x276e, 0x2039 }, { 0x2261, 0x2630 },
	{ 0x2794, 0x2192 }, { 0x279c, 0x2192 }, { 0x27a1, 0x2192 },
	{ 0x2b05, 0x2190 }, { 0x27f6, 0x2192 }, { 0x21d2, 0x2192 },
	{ 0x1d00, 'A' }, { 0x2236, ':' }, { 0x21ba, 0x27f2 }, { 0x21bb, 0x27f3 },
	{ 0x201a, ',' }, { 0x201b, '\'' },
};

/* Which letters does BDE have? One that's drawn like a letter that nobody has
 * isn't there. */
static bool
has(uint32_t ch)
{
	static uint8_t known[0x3000];
	static uint32_t missing[24 * 24];
	static bool begun;
	uint32_t px[24 * 24];
	struct bde_image im = { px, 24, 24, 24 };
	struct buf b = { 0 };

	if (ch < 127)
		return true;
	if (ch >= COUNT(known))
		return false;
	if (known[ch] != 0)
		return known[ch] == 1;
	if (!begun) {
		memset(px, 0, sizeof(px));
		bde_text(&im, 2, 20, "\xee\x80\x80", 16, 0, 0xffffffff);
		memcpy(missing, px, sizeof(px));
		begun = true;
	}
	memset(px, 0, sizeof(px));
	buf_utf8(&b, ch);
	bde_text(&im, 2, 20, b.p, 16, 0, 0xffffffff);
	buf_free(&b);
	known[ch] = memcmp(missing, px, sizeof(px)) == 0 ? 2 : 1;
	return known[ch] == 1;
}

/* What to draw: a letter, or a shape with its number in *shape. 0 is nothing. */
static uint32_t
find(uint32_t ch, int *shape)
{
	int i;

	*shape = -1;
	if (ch < 127)
		return ch < 32 ? 0 : ch;
	if (ch < 0xa0 || (ch >= 0xe000 && ch < 0xf900) || (ch >= 0x300 && ch <
	    0x370) || (ch >= 0x1f3fb && ch <= 0x1f3ff) || ch >= 0xe0000)
		return 0;
	for (i = 0; i < COUNT(alike); i++)
		if (alike[i][0] == ch) {
			if (alike[i][1] != 0 && alike[i][1] != ' ' && has(ch))
				return ch;
			ch = alike[i][1];
			break;
		}
	if (ch < 127 || has(ch))
		return ch;
	for (i = 0; i < COUNT(shapes); i++)
		if (shapes[i].ch == ch) {
			*shape = i;
			return ch;
		}
	return ch;
}

static int
size_of(const struct style *st)
{
	int size = (int)roundf(st->font_size);

	return size < 1 ? 0 : size < 7 ? 7 : size > 400 ? 400 : size;
}

struct wide {
	uint32_t ch;
	int16_t size, style;
	float w;
};

static float
char_width(uint32_t ch, int size, int style)
{
	static struct wide cache[8192];
	struct wide *c = &cache[(ch * 31 + (unsigned)size * 733 + (unsigned)
	    style * 7919) % COUNT(cache)];
	struct buf b = { 0 };
	uint32_t d;
	int shape;

	if (c->size == size && c->ch == ch && c->style == style)
		return c->w;
	d = find(ch, &shape);
	c->ch = ch;
	c->size = (int16_t)size;
	c->style = (int16_t)style;
	if (d == 0)
		c->w = 0;
	else if (shape >= 0)
		c->w = roundf((float)size * 0.8f);
	else {
		buf_utf8(&b, d);
		c->w = (float)bde_text_width(b.p, size, style);
		buf_free(&b);
	}
	return c->w;
}

static int
style_of(const struct style *st)
{
	return (st->bold ? BDE_BOLD : 0) | (st->mono ? BDE_MONO : 0);
}

/* ---- Fonts of the page ---- */

/* One letter's pixels: how much of each it covers */
struct cut {
	unsigned font;			/* its id */
	int glyph;
	float size;
	uint8_t shift, how;
	int16_t x, y, w, h;
	uint8_t *px;
};

static bool
page_has(const struct style *st, uint32_t ch, struct glyph_of *g)
{
	return st->faces != NULL && ch >= ' ' && ch != 0xad && (ch < 0x200b ||
	    ch > 0x200f) && faces_find(st->faces, ch, g);
}

/* From Unicode's emoji-data.txt: those below 0x1f000 that are pictures, unless
 * something says that they aren't */
static bool
is_picture(uint32_t ch)
{
	static const uint16_t all[][2] = {
		{ 0x231a, 0x231b }, { 0x23e9, 0x23ec }, { 0x23f0, 0x23f0 },
		{ 0x23f3, 0x23f3 }, { 0x25fd, 0x25fe }, { 0x2614, 0x2615 },
		{ 0x2648, 0x2653 }, { 0x267f, 0x267f }, { 0x2693, 0x2693 },
		{ 0x26a1, 0x26a1 }, { 0x26aa, 0x26ab }, { 0x26bd, 0x26be },
		{ 0x26c4, 0x26c5 }, { 0x26ce, 0x26ce }, { 0x26d4, 0x26d4 },
		{ 0x26ea, 0x26ea }, { 0x26f2, 0x26f3 }, { 0x26f5, 0x26f5 },
		{ 0x26fa, 0x26fa }, { 0x26fd, 0x26fd }, { 0x2705, 0x2705 },
		{ 0x270a, 0x270b }, { 0x2728, 0x2728 }, { 0x274c, 0x274c },
		{ 0x274e, 0x274e }, { 0x2753, 0x2755 }, { 0x2757, 0x2757 },
		{ 0x2795, 0x2797 }, { 0x27b0, 0x27b0 }, { 0x27bf, 0x27bf },
		{ 0x2b1b, 0x2b1c }, { 0x2b50, 0x2b50 }, { 0x2b55, 0x2b55 },
	};
	int i;

	for (i = 0; i < COUNT(all) && ch >= all[i][0]; i++)
		if (ch <= all[i][1])
			return true;
	return false;
}

/* What follows a letter can say that it's a picture (U+FE0F) or not. */
static int
says(const char *s, const char *end)
{
	return end - s < 3 || (uint8_t)s[0] != 0xef || (uint8_t)s[1] != 0xb8 ?
	    0 : (uint8_t)s[2] == 0x8f ? 1 : (uint8_t)s[2] == 0x8e ? -1 : 0;
}

/* Another font has to help if there's nobody else who knows it. */
static bool
spare_has(const struct style *st, uint32_t ch, struct glyph_of *g)
{
	int shape;
	uint32_t is = find(ch, &shape);

	/* The colors of people and the letters of flags, on their own */
	if (ch >= 0x1f3fb && ch <= 0x1f3ff)
		is = ch;
	return is != 0 && shape < 0 && !has(is) && letters_spare(ch, st->weight
	    != 0 ? st->weight : st->bold ? 700 : 400, st->italic, false, g);
}

/* The next letter, or what several become. False if the page has none for it:
 * then it's one letter. */
static bool
page_next(const struct style *st, const char **s, const char *end,
    struct glyph_of *g, uint32_t *ch)
{
	const char *p, *after[63];
	int more[63], n;

	*ch = utf8_get(s, end);
	n = says(*s, end);
	if (((n > 0 && *ch > ' ') || (n == 0 && *ch > 0x2300 && *ch < 0x2c00 &&
	    is_picture(*ch))) && letters_spare(*ch, 400, false, true, g))
		n = 2;
	if (n == 2 || !page_has(st, *ch, g)) {
		if (n < 2 && (*ch < 0xa0 || !spare_has(st, *ch, g)))
			return false;
		if (typeface_pictures(g->font)) {
			/* A family is made of people, and a flag of letters. */
			for (n = 0, p = *s; n < COUNT(more) && p < end;) {
				uint32_t c = utf8_get(&p, end);
				int k = typeface_find(g->font, c);

				if (c == 0xfe0f)
					continue;
				if (k == 0)
					break;
				more[n] = k;
				after[n++] = p;
			}
			n = typeface_join(g->font, &g->glyph, more, n);
			if (n > 0)
				*s = after[n - 1];
		}
		return true;
	}
	if (st->letter.word == W_length && st->letter.px != 0)
		return true;
	if (!typeface_joins(g->font, g->glyph))
		return true;
	for (n = 0, p = *s; n < COUNT(more) && p < end; n++) {
		struct glyph_of k;

		if (!page_has(st, utf8_get(&p, end), &k) || k.font != g->font)
			break;
		more[n] = k.glyph;
		after[n] = p;
	}
	n = typeface_join(g->font, &g->glyph, more, n);
	if (n > 0)
		*s = after[n - 1];
	return true;
}

/* How large its letters are drawn: there has to be an end to it. */
static float
page_size(const struct style *st)
{
	return st->font_size < 1000 ? st->font_size : 1000;
}

static void
cut_make(struct cut *c, const struct glyph_of *g, float size, int shift)
{
	struct shape s = { 0 };
	struct fill f = { .color = 0xffffffff };
	struct image im;
	float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
	int i, k, thick;

	free(c->px);
	*c = (struct cut){ typeface_id(g->font), g->glyph, size, (uint8_t)shift, (uint8_t)(
	    g->bold | g->slant << 1), 0, 0, 0, 0, NULL };
	typeface_shape(g->font, g->glyph, size, 0, 0, &s);
	if (g->slant)
		shape_turn(&s, (float[]){ 1, 0, -0.25f, 1, 0, 0 });
	for (i = 0; i < s.n; i++) {
		x0 = fminf(x0, s.p[i].x);
		x1 = fmaxf(x1, s.p[i].x);
		y0 = fminf(y0, s.p[i].y);
		y1 = fmaxf(y1, s.p[i].y);
	}
	/* Fonts can say anything about where their letters are. */
	x0 = floorf(fmaxf(x0, -size * 3));
	y0 = floorf(fmaxf(y0, -size * 3));
	x1 = ceilf(fminf(x1, size * 6)) + 1;
	y1 = ceilf(fminf(y1, size * 3));
	if (s.n == 0 || x1 <= x0 || y1 <= y0) {
		shape_free(&s);
		return;
	}
	thick = g->bold ? (int)ceilf(size / 20) : 0;
	im.w = im.stride = (int)(x1 - x0) + thick;
	im.h = (int)(y1 - y0);
	im.px = xcalloc((size_t)im.w * (size_t)im.h, 4);
	shape_turn(&s, (float[]){ 1, 0, 0, 1, (float)shift / 4 - x0, -y0 });
	shape_fill(&im, &s, false, &f, 1);
	shape_free(&s);
	c->x = (int16_t)x0;
	c->y = (int16_t)y0;
	c->w = (int16_t)im.w;
	c->h = (int16_t)im.h;
	c->px = xmalloc((size_t)im.w * (size_t)im.h);
	for (i = 0; i < im.w * im.h; i++)
		c->px[i] = (uint8_t)(im.px[i] >> 24);
	/* Bold is the same letter again, a bit to the right. */
	for (k = 1; k <= thick; k++) {
		float part = fminf(size / 20 - (float)(k - 1), 1);

		for (i = 0; i < im.w * im.h; i++)
			if (i % im.w >= k) {
				float v = (float)(im.px[i - k] >> 24) * part;

				if (v > (float)c->px[i])
					c->px[i] = (uint8_t)v;
			}
	}
	free(im.px);
}

/* One that's a picture, of several sizes */
static void
picture_one(struct image *im, const struct glyph_of *g, float size, float x,
    float y)
{
	static struct kept {
		unsigned font;
		int glyph, size;
		struct pictured is;
		struct picture *pic;	/* scaled */
	} cache[256];
	unsigned id = typeface_id(g->font);
	int want = (int)roundf(size), w, h, i, k, px, py;
	struct kept *c = &cache[(id * 31 + (unsigned)g->glyph * 7 + (unsigned)
	    want * 101) % COUNT(cache)];
	const uint32_t *from;
	float by;

	if (c->font != id || c->glyph != g->glyph || c->size != want) {
		picture_free(c->pic);
		*c = (struct kept){ .font = id, .glyph = g->glyph, .size =
		    want };
		if (typeface_picture(g->font, g->glyph, &c->is))
			c->pic = picture_decode(c->is.data, c->is.n);
	}
	if (c->pic == NULL || c->pic->w <= 0 || c->pic->h <= 0)
		return;
	by = size / (float)c->is.size;
	w = (int)roundf((float)c->pic->w * by);
	h = (int)roundf((float)c->pic->h * by);
	from = w > 0 && h > 0 && w < 2000 && h < 2000 ? picture_at(c->pic, 0, w,
	    h, 0) : NULL;
	if (from == NULL)
		return;
	px = (int)roundf(x + (float)c->is.x * by);
	py = (int)roundf(y - (float)c->is.y * by);
	for (k = py < 0 ? -py : 0; k < h && py + k < im->h; k++)
		for (i = px < 0 ? -px : 0; i < w && px + i < im->w; i++) {
			uint32_t *to = im->px + (size_t)(py + k) * (size_t)
			    im->stride + px + i;

			*to = over(*to, from[(size_t)k * (size_t)w + (size_t)
			    i], 255);
		}
}

static void
page_draw_one(struct image *im, const struct glyph_of *g, float size, float x,
    float y, uint32_t color)
{
	static struct cut cache[4096];
	struct cut one = { 0 }, *c;
	float left = floorf(x + 0.129f);
	int shift = (int)((x + 0.129f - left) * 4), i, k, px, py;
	uint32_t p = premultiply(color);
	unsigned id = typeface_id(g->font);

	if (x > (float)im->w + size * 3 || x < -size * 6)
		return;
	if (typeface_pictures(g->font)) {
		picture_one(im, g, size, x, y);
		return;
	}
	c = &cache[(id * 31 + (unsigned)g->glyph * 61 +
	    (unsigned)(size * 16) * 733 + (unsigned)shift * 7 + g->bold * 3 +
	    g->slant * 5) % COUNT(cache)];
	if (size > 80)
		c = &one;		/* too large to keep */
	if (c->font != id || c->glyph != g->glyph || c->size != size ||
	    c->shift != shift || c->how != (g->bold | g->slant << 1))
		cut_make(c, g, size, shift);
	px = (int)left + c->x;
	py = (int)whole(y) + c->y;
	for (k = py < 0 ? -py : 0; k < c->h && py + k < im->h; k++) {
		uint32_t *row = im->px + (size_t)(py + k) * (size_t)im->stride +
		    px;
		const uint8_t *from = c->px + (size_t)k * (size_t)c->w;

		for (i = px < 0 ? -px : 0; i < c->w && px + i < im->w; i++)
			if (from[i] != 0)
				row[i] = over(row[i], p, from[i]);
	}
	free(one.px);
}

void
font_high(const struct style *st, float *up, float *down, float *gap)
{
	const struct typeface *f = st->faces != NULL ? faces_first(st->faces) :
	    NULL;

	if (f == NULL) {
		*up = st->font_size * 0.94f;
		*down = st->font_size * 0.3f;
		*gap = 0;
		return;
	}
	typeface_high(f, up, down, gap);
	*up = roundf(*up * st->font_size);
	*down = roundf(*down * st->font_size);
	*gap *= st->font_size;
}

/* ---- Both ---- */

/* word-spacing */
static float
word_gap(const struct style *st, uint32_t ch)
{
	return (ch == ' ' || ch == 0xa0) && st->word_gap.word == W_length ?
	    st->word_gap.px + st->word_gap.pct / 100 * st->font_size : 0;
}

float
font_width(const char *s, int n, const struct style *st)
{
	const char *end = s + n;
	int size = size_of(st), style = style_of(st);
	float w = 0, more = st->letter.word == W_length ? st->letter.px : 0;

	if (size == 0)
		return 0;
	while (s < end) {
		uint32_t ch;
		struct glyph_of g;
		float one = page_next(st, &s, end, &g, &ch) ? typeface_wide(
		    g.font, g.glyph) * page_size(st) : st->icons &&
		    st->faces != NULL ? 0 : char_width(ch, size, style);

		if (one > 0)
			w += one + more + word_gap(st, ch);
	}
	return w;
}

int
font_at(const char *s, int n, const struct style *st, float x)
{
	const char *p = s, *end = s + n;

	while (p < end) {
		const char *was = p;
		struct glyph_of g;
		uint32_t ch;
		float w;

		page_next(st, &p, end, &g, &ch);
		w = font_width(was, (int)(p - was), st);
		if (x < w / 2)
			return (int)(was - s);
		x -= w;
	}
	return n;
}

static void
shape_draw(struct image *im, int i, float x, float y, int size,
    uint32_t color)
{
	struct shape s = { 0 };
	struct fill f = { .color = color };
	float by = (float)size * 0.8f / 100;
	float m[6] = { by, 0, 0, by, x, y - (float)size * 0.78f };

	shape_path(&s, shapes[i].path, strlen(shapes[i].path));
	shape_turn(&s, m);
	shape_fill(im, &s, true, &f, 1);
	shape_free(&s);
}

static void
upright(struct image *im, float x, float y, const char *s, int n,
    const struct style *st, uint32_t color)
{
	struct bde_image to = { im->px, im->w, im->h, im->stride };
	const char *end = s + n;
	int size = size_of(st), style = style_of(st), shape;
	float more = st->letter.word == W_length ? st->letter.px : 0;
	struct buf b = { 0 };
	int py = (int)whole(y);

	while (s < end) {
		float w = 0, one;

		/* As many letters at once as there are */
		b.n = 0;
		while (s < end) {
			const char *was = s;
			uint32_t ch = utf8_get(&s, end), d = find(ch, &shape);

			if (d == 0)
				continue;
			one = char_width(ch, size, style);
			if (shape >= 0) {
				if (b.n > 0) {
					s = was;
					break;
				}
				shape_draw(im, shape, x, y, size, color);
				w = one + more;
				break;
			}
			buf_utf8(&b, d);
			w += one + more + word_gap(st, ch);
			if (more != 0 || word_gap(st, ch) != 0)
				break;
		}
		if (b.n > 0 && x < (float)im->w)
			bde_text(&to, (int)whole(x), py, b.p, size, style,
			    color);
		x += w;
	}
	buf_free(&b);
}

/* A run of the desktop's letters */
static void
own_draw(struct image *im, float x, float y, const char *s, int n,
    const struct style *st, uint32_t color)
{
	int size = size_of(st), w, h, up, i, k;
	struct image t;
	uint32_t p;

	if (size == 0 || (color >> 24) == 0 || y < -(float)size || y - 1.5f *
	    (float)size > (float)im->h)
		return;
	if (!st->italic) {
		upright(im, x, y, s, n, st, color);
		return;
	}
	/* There are no slanted letters: draw them, and push each row aside. */
	w = (int)ceilf(font_width(s, n, st)) + size;
	up = size + size / 4;
	h = up + size / 2;
	if (w > 20000)
		w = 20000;
	t = (struct image){ xcalloc((size_t)w * (size_t)h, 4), w, h, w };
	upright(&t, (float)(size / 4), (float)up, s, n, st, color);
	for (i = 0; i < h; i++) {
		int ty = (int)whole(y) - up + i;
		float push = (float)(up - i) * 0.2f - (float)size * 0.06f;
		int full = (int)floorf(push);
		unsigned part = (unsigned)((push - (float)full) * 256);
		int tx = (int)whole(x) - size / 4 + full;
		uint32_t before = 0;

		if (ty < 0 || ty >= im->h)
			continue;
		for (k = 0; k < w; k++, tx++) {
			uint32_t q = t.px[(size_t)i * (size_t)w + (size_t)k],
			    rb, ag;

			if ((q | before) == 0)
				continue;
			rb = ((q & 0xff00ff) * (256 - part) + (before &
			    0xff00ff) * part) >> 8 & 0xff00ff;
			ag = ((q >> 8 & 0xff00ff) * (256 - part) + (before >>
			    8 & 0xff00ff) * part) & 0xff00ff00;
			p = rb | ag;
			before = q;
			if (tx >= 0 && tx < im->w) {
				uint32_t *to = &im->px[(size_t)ty *
				    (size_t)im->stride + (size_t)tx];

				*to = over(*to, p, 255);
			}
		}
	}
	free(t.px);
}

void
font_draw(struct image *im, float x, float y, const char *s, int n,
    const struct style *st, uint32_t color)
{
	const char *p = s, *end = s + n, *run = s;
	float more = st->letter.word == W_length ? st->letter.px : 0;
	float size = page_size(st);

	if (st->faces == NULL) {
		while (p < end && (uint8_t)*p < 0x80)
			p++;
		if (p == end) {
			own_draw(im, x, y, s, n, st, color);
			return;
		}
		p = s;
	}
	if (size_of(st) == 0 || (color >> 24) == 0 || y < -size * 3 || y - 3 *
	    size > (float)im->h)
		return;
	while (p < end) {
		const char *was = p;
		uint32_t ch;
		struct glyph_of g;

		if (!page_next(st, &p, end, &g, &ch)) {
			/* The names of pictures aren't for reading. */
			if (st->icons)
				run = p;
			continue;
		}
		if (was > run) {
			own_draw(im, x, y, run, (int)(was - run), st, color);
			x += font_width(run, (int)(was - run), st);
		}
		page_draw_one(im, &g, size, x, y, color);
		x += typeface_wide(g.font, g.glyph) * size + more +
		    word_gap(st, ch);
		run = p;
	}
	if (end > run)
		own_draw(im, x, y, run, (int)(end - run), st, color);
}
