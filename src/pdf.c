/* SPDX-License-Identifier: 0BSD */
#include "pdf.h"
#include "pack.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The first objects have a number that's known before; then come the others. */
enum { CATALOG = 1, PAGES, INFO, FONTS, FIRST };
enum { HEAVY = 700000 };	/* bytes, from which on a JPEG may be better */

struct pdf {
	struct buf *out;
	float w, h;
	size_t gone;			/* bytes that aren't in out any more */
	size_t seen;			/* how much of it there was */
	size_t *at;			/* of each object */
	int n, room;
	struct buf pages;		/* their numbers, as text */
	int npages;
	bool open;
	struct buf draw, links, pictures;	/* of this page */
	/* Letters, in the order they came: a font has room for 256. */
	uint32_t *ch;
	int nch, ch_room;
	int *find, find_size;		/* + 1 */
};

static int
number(struct pdf *f)
{
	if (f->n == f->room) {
		f->room = f->room * 2 + 64;
		f->at = xrealloc(f->at, sizeof(*f->at) * (size_t)f->room);
	}
	f->at[f->n] = 0;
	return f->n++;
}

/* How many bytes there were up to here, even if some are gone */
static size_t
place(struct pdf *f)
{
	if (f->out->n < f->seen)
		f->gone += f->seen;
	f->seen = f->out->n;
	return f->gone + f->out->n;
}

static void
begin(struct pdf *f, int which)
{
	f->at[which] = place(f);
	buf_printf(f->out, "%d 0 obj\n", which);
}

static void
end(struct pdf *f)
{
	buf_str(f->out, "endobj\n");
	place(f);
}

static void
stream(struct pdf *f, int which, const char *what, const struct buf *data)
{
	begin(f, which);
	buf_printf(f->out, "<<%s/Length %zu>>stream\n", what, data->n);
	buf_add(f->out, data->p, data->n);
	buf_str(f->out, "\nendstream\n");
	end(f);
}

static void
packed(struct pdf *f, int which, const char *what, const struct buf *data)
{
	struct buf z = { 0 };
	char *all = xprintf("%s/Filter/FlateDecode", what);

	pack((const uint8_t *)data->p, data->n, &z);
	stream(f, which, all, &z);
	buf_free(&z);
	free(all);
}

struct pdf *
pdf_new(struct buf *out, float w, float h)
{
	struct pdf *f = xcalloc(1, sizeof(*f));

	f->out = out;
	f->w = w;
	f->h = h;
	f->find_size = 1024;
	f->find = xcalloc((size_t)f->find_size, sizeof(*f->find));
	while (f->n < FIRST)
		number(f);
	buf_str(out, "%PDF-1.5\n%\xe2\xe3\xcf\xd3\n");
	place(f);
	return f;
}

static void
page_end(struct pdf *f)
{
	int page, draw;

	if (!f->open)
		return;
	f->open = false;
	draw = number(f);
	page = number(f);
	buf_add(&f->draw, "", 0);
	packed(f, draw, "", &f->draw);
	begin(f, page);
	buf_printf(f->out, "<</Type/Page/Parent %d 0 R/MediaBox[0 0 %.2f %.2f]"
	    "/Contents %d 0 R/Resources<</Font %d 0 R/XObject<<", PAGES,
	    (double)f->w, (double)f->h, draw, FONTS);
	buf_add(f->out, f->pictures.p, f->pictures.n);
	buf_str(f->out, ">>>>/Annots[");
	buf_add(f->out, f->links.p, f->links.n);
	buf_str(f->out, "]>>\n");
	end(f);
	buf_printf(&f->pages, "%d 0 R ", page);
	f->npages++;
	f->draw.n = f->links.n = f->pictures.n = 0;
}

void
pdf_page(struct pdf *f)
{
	page_end(f);
	f->open = true;
}

/* ---- Pictures ---- */

static bool
row_empty(const uint32_t *p, int n)
{
	int i;

	for (i = 0; i < n; i++)
		if ((p[i] & 0xffffff) != 0xffffff)
			return false;
	return true;
}

/* Each row as the difference to what's above it or beside it, whichever is less:
 * that's packed better. */
static void
rows(const uint32_t *px, int w, int h, int stride, int deep, struct buf *out)
{
	size_t n = (size_t)w * (size_t)deep, i;
	uint8_t *was = xcalloc(n, 1), *now = xmalloc(n), *t;
	int x, y, k;

	for (y = 0; y < h; y++, px += stride) {
		uint32_t side = 0, above = 0, plain = 0;
		char how;

		for (x = 0, i = 0; x < w; x++)
			for (k = 0; k < deep; k++)
				now[i++] = (uint8_t)(px[x] >> (deep == 1 ? 8 :
				    16 - k * 8));
		for (i = 0; i < n; i++) {
			uint8_t left = i >= (size_t)deep ? now[i - (size_t)deep]
			    : 0;

			side += (uint32_t)abs((int8_t)(now[i] - left));
			above += (uint32_t)abs((int8_t)(now[i] - was[i]));
			plain += (uint32_t)abs((int8_t)now[i]);
		}
		how = above <= side && above <= plain ? 2 : side < plain ? 1 :
		    0;
		buf_char(out, how);
		for (i = 0; i < n; i++)
			buf_char(out, (char)(now[i] - (how == 2 ? was[i] : how
			    == 1 && i >= (size_t)deep ? now[i - (size_t)deep] :
			    0)));
		t = was;
		was = now;
		now = t;
	}
	free(was);
	free(now);
}

void
pdf_picture(struct pdf *f, const struct image *im, float x, float y,
    float dense)
{
	int x0 = im->w, x1 = 0, y0 = 0, y1 = im->h, i, k, w, h, which, deep = 1;
	const uint32_t *px;
	struct buf raw = { 0 }, z = { 0 };
	char *what;

#define ROW(i) (im->px + (size_t)(i) * (size_t)im->stride)
	while (y0 < y1 && row_empty(ROW(y0), im->w))
		y0++;
	while (y1 > y0 && row_empty(ROW(y1 - 1), im->w))
		y1--;
	if (y0 == y1)
		return;
	for (i = y0; i < y1; i++) {
		px = ROW(i);
		for (k = 0; k < x0 && (px[k] & 0xffffff) == 0xffffff; k++)
			;
		x0 = k;
		for (k = im->w; k > x1 && (px[k - 1] & 0xffffff) == 0xffffff;
		    k--)
			;
		x1 = k;
	}
	w = x1 - x0;
	h = y1 - y0;
	for (i = y0; i < y1 && deep == 1; i++) {
		px = ROW(i);
		for (k = x0; k < x1; k++)
			if ((px[k] >> 16 & 255) != (px[k] >> 8 & 255) ||
			    (px[k] >> 8 & 255) != (px[k] & 255)) {
				deep = 3;
				break;
			}
	}
	px = ROW(y0) + x0;
	rows(px, w, h, im->stride, deep, &raw);
	pack((const uint8_t *)raw.p, raw.n, &z);
	buf_free(&raw);
	what = xprintf("/Filter/FlateDecode/DecodeParms<</Predictor 15"
	    "/Colors %d/Columns %d>>", deep, w);
	/* Photos are far smaller as a JPEG, but letters look better without. */
	if (z.n > HEAVY) {
		struct buf j = { 0 };

		jpeg_write(px, w, h, im->stride, 88, &j);
		if (j.n < z.n / 2) {
			buf_free(&z);
			z = j;
			deep = 3;
			free(what);
			what = xstrdup("/Filter/DCTDecode");
		} else
			buf_free(&j);
	}
	{
		char *all = xprintf("/Type/XObject/Subtype/Image/Width %d"
		    "/Height %d/BitsPerComponent 8/ColorSpace/%s%s", w, h, deep
		    == 1 ? "DeviceGray" : "DeviceRGB", what);

		which = number(f);
		stream(f, which, all, &z);
		free(all);
	}
	free(what);
	buf_free(&z);
	buf_printf(&f->pictures, "/P%d %d 0 R", which, which);
	buf_printf(&f->draw, "q %.4f 0 0 %.4f %.4f %.4f cm /P%d Do Q\n",
	    (double)((float)w / dense), (double)((float)h / dense), (double)(x +
	    (float)x0 / dense), (double)(f->h - y - (float)y1 / dense), which);
#undef ROW
}

/* ---- Text ---- */

/* Its number among all letters that there are in this file */
static int
letter(struct pdf *f, uint32_t ch)
{
	uint32_t i, k;

	if (f->nch * 2 >= f->find_size) {
		free(f->find);
		f->find_size *= 2;
		f->find = xcalloc((size_t)f->find_size, sizeof(*f->find));
		for (k = 0; k < (uint32_t)f->nch; k++) {
			for (i = f->ch[k] * 2654435761u; f->find[i % (uint32_t)
			    f->find_size] != 0; i++)
				;
			f->find[i % (uint32_t)f->find_size] = (int)k + 1;
		}
	}
	for (i = ch * 2654435761u; (k = (uint32_t)f->find[i % (uint32_t)
	    f->find_size]) != 0; i++)
		if (f->ch[k - 1] == ch)
			return (int)k - 1;
	if (f->nch == f->ch_room) {
		f->ch_room = f->ch_room * 2 + 256;
		f->ch = xrealloc(f->ch, sizeof(*f->ch) * (size_t)f->ch_room);
	}
	f->ch[f->nch] = ch;
	f->find[i % (uint32_t)f->find_size] = ++f->nch;
	return f->nch - 1;
}

void
pdf_text(struct pdf *f, float x, float y, float w, float size, const char *s,
    size_t n)
{
	const char *p, *end = s + n;
	int all = 0, font = -1, i;

	for (p = s; p < end; all++)
		utf8_get(&p, end);
	if (all == 0 || !(w > 0) || !(size > 0))
		return;
	/* Each letter is half as wide as the font is high, before it's made to
	 * fit. */
	buf_printf(&f->draw, "BT 3 Tr %.2f Tz 1 0 0 1 %.3f %.3f Tm ",
	    (double)(w / ((float)all * size * 0.5f) * 100), (double)x,
	    (double)(f->h - y));
	for (p = s; p < end;) {
		i = letter(f, utf8_get(&p, end));
		if (i / 256 != font) {
			if (font >= 0)
				buf_str(&f->draw, ">Tj ");
			font = i / 256;
			buf_printf(&f->draw, "/F%d %.2f Tf <", font,
			    (double)size);
		}
		buf_printf(&f->draw, "%02x", (unsigned)(i % 256));
	}
	buf_str(&f->draw, ">Tj ET\n");
}

void
pdf_link(struct pdf *f, float x, float y, float w, float h, const char *url)
{
	const char *p;

	buf_printf(&f->links, "<</Type/Annot/Subtype/Link/Border[0 0 0]/Rect["
	    "%.2f %.2f %.2f %.2f]/A<</S/URI/URI(", (double)x, (double)(f->h - y
	    - h), (double)(x + w), (double)(f->h - y));
	for (p = url; *p != '\0'; p++) {
		if (*p == '(' || *p == ')' || *p == '\\')
			buf_char(&f->links, '\\');
		if ((unsigned char)*p >= 32 && (unsigned char)*p < 127)
			buf_char(&f->links, *p);
	}
	buf_str(&f->links, ")>>>>");
}

/* UTF-16 as digits */
static void
put_wide(struct buf *b, uint32_t ch)
{
	if (ch >= 0x10000)
		buf_printf(b, "%04X%04X", 0xd800 + ((ch - 0x10000) >> 10 &
		    0x3ff), 0xdc00 + ((ch - 0x10000) & 0x3ff));
	else
		buf_printf(b, "%04X", ch >= 0xd800 && ch < 0xe000 ? 0xfffd :
		    ch);
}

static void
fonts(struct pdf *f)
{
	int i, k, nothing = number(f), nfonts = (f->nch + 255) / 256, *which =
	    xmalloc(sizeof(*which) * (size_t)(nfonts + 1));
	struct buf b = { 0 };

	/* All letters are the same: nothing, half as wide as they're high */
	buf_str(&b, "500 0 d0");
	stream(f, nothing, "", &b);
	for (i = 0; i < nfonts; i++) {
		int first = i * 256, n = f->nch - first < 256 ? f->nch - first :
		    256, map = number(f);

		b.n = 0;
		buf_str(&b, "/CIDInit /ProcSet findresource begin\n12 dict "
		    "begin\nbegincmap\n/CIDSystemInfo<</Registry(Adobe)"
		    "/Ordering(UCS)/Supplement 0>>def\n/CMapName/Adobe-"
		    "Identity-UCS def\n/CMapType 2 def\n1 begincodespacerange\n"
		    "<00><FF>\nendcodespacerange\n");
		for (k = 0; k < n; k++) {
			if (k % 100 == 0)
				buf_printf(&b, "%d beginbfchar\n", n - k < 100 ?
				    n - k : 100);
			buf_printf(&b, "<%02X><", (unsigned)k);
			put_wide(&b, f->ch[first + k]);
			buf_str(&b, ">\n");
			if (k % 100 == 99 || k == n - 1)
				buf_str(&b, "endbfchar\n");
		}
		buf_str(&b, "endcmap\nCMapName currentdict /CMap "
		    "defineresource pop\nend\nend\n");
		packed(f, map, "", &b);
		which[i] = number(f);
		begin(f, which[i]);
		buf_printf(f->out, "<</Type/Font/Subtype/Type3/FontBBox[0 -250 "
		    "500 800]/FontMatrix[.001 0 0 .001 0 0]/Resources<<>>"
		    "/CharProcs<</g %d 0 R>>/FirstChar 0/LastChar %d/ToUnicode "
		    "%d 0 R/Encoding<</Type/Encoding/Differences[0", nothing, n
		    - 1, map);
		for (k = 0; k < n; k++)
			buf_str(f->out, "/g");
		buf_str(f->out, "]>>/Widths[");
		for (k = 0; k < n; k++)
			buf_str(f->out, "500 ");
		buf_str(f->out, "]>>\n");
		end(f);
	}
	begin(f, FONTS);
	buf_str(f->out, "<<");
	for (i = 0; i < nfonts; i++)
		buf_printf(f->out, "/F%d %d 0 R", i, which[i]);
	buf_str(f->out, ">>\n");
	end(f);
	free(which);
	buf_free(&b);
}

void
pdf_end(struct pdf *f, const char *title)
{
	const char *p = title, *stop = title + strlen(title);
	size_t table;
	int i;

	page_end(f);
	fonts(f);
	begin(f, PAGES);
	buf_printf(f->out, "<</Type/Pages/Count %d/Kids[", f->npages);
	buf_add(f->out, f->pages.p, f->pages.n);
	buf_str(f->out, "]>>\n");
	end(f);
	begin(f, INFO);
	buf_str(f->out, "<</Producer(bryBrowser)/Title<FEFF");
	while (p < stop)
		put_wide(f->out, utf8_get(&p, stop));
	buf_str(f->out, ">>>\n");
	end(f);
	begin(f, CATALOG);
	buf_printf(f->out, "<</Type/Catalog/Pages %d 0 R>>\n", PAGES);
	end(f);
	table = place(f);
	buf_printf(f->out, "xref\n0 %d\n0000000000 65535 f \n", f->n);
	for (i = 1; i < f->n; i++)
		buf_printf(f->out, "%010zu 00000 n \n", f->at[i]);
	buf_printf(f->out, "trailer\n<</Size %d/Root %d 0 R/Info %d 0 R>>\n"
	    "startxref\n%zu\n%%%%EOF\n", f->n, CATALOG, INFO, table);
	buf_free(&f->pages);
	buf_free(&f->draw);
	buf_free(&f->links);
	buf_free(&f->pictures);
	free(f->at);
	free(f->ch);
	free(f->find);
	free(f);
}
