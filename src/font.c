/* SPDX-License-Identifier: 0BSD */
/* Text in BDE's letters. Some shapes that pages like aren't among them, so
 * they're here. */
#include "font.h"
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
	{ 0x1d00, 'A' }, { 0x2236, ':' }, { 0x201a, ',' }, { 0x201b, '\'' },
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

float
font_width(const char *s, int n, const struct style *st)
{
	const char *end = s + n;
	int size = size_of(st), style = style_of(st);
	float w = 0, more = st->letter.word == W_length ? st->letter.px : 0;

	if (size == 0)
		return 0;
	while (s < end) {
		float one = char_width(utf8_get(&s, end), size, style);

		if (one > 0)
			w += one + more;
	}
	return w;
}

int
font_at(const char *s, int n, const struct style *st, float x)
{
	const char *p = s, *end = s + n;

	while (p < end) {
		const char *was = p;
		float w;

		utf8_get(&p, end);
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
	int py = (int)roundf(y);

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
			w += one + more;
			if (more != 0)
				break;
		}
		if (b.n > 0 && x < (float)im->w)
			bde_text(&to, (int)roundf(x), py, b.p, size, style,
			    color);
		x += w;
	}
	buf_free(&b);
}

void
font_draw(struct image *im, float x, float y, const char *s, int n,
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
		int ty = (int)roundf(y) - up + i;
		float push = (float)(up - i) * 0.2f - (float)size * 0.06f;
		int whole = (int)floorf(push);
		unsigned part = (unsigned)((push - (float)whole) * 256);
		int tx = (int)roundf(x) - size / 4 + whole;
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
