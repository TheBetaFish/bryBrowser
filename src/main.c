/* SPDX-License-Identifier: 0BSD */
/* A web browser for bryairBSD's desktop: the window, and what's around pages */
#include "cell.h"
#include "fonts.h"
#include "cookies.h"
#include "crypto.h"
#include "downs.h"
#include "fence.h"
#include "hands.h"
#include "keeper.h"
#include "kin.h"
#include "logins.h"
#include "page.h"
#include "recall.h"
#include "trace.h"
#include "ui.h"
#include "view.h"

#include <errno.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct ui ui;

/* A small one over the page, that asks something about signing in. It takes
 * nothing away from what the user was about to do. */
static struct {
	enum { CARD_NONE, CARD_SAVE, CARD_FILL, CARD_SHUT,
	    CARD_PRINT, CARD_NET, CARD_LEAVE } kind;
	int tab, cell;
	int64_t since;
	char *origin, *name, *word;	/* name: also the address to open */
	int who[5], n;			/* logins to choose from */
	unsigned turn;			/* they're still the same */
} card;
static struct {
	bool sideways, busy, to_printer;
	int cell;
	char *title;
	struct buf file;
} paper;
enum { CARD_W = 330, CARD_ROW = 34, CARD_LONG = 120000 };

/* alert(), confirm() or prompt(), in a window of its own */
static struct {
	struct bde_window *win;
	struct bde_ui *u;
	int tab, cell, kind, n, h;
	char typed[1000], *lines[12];
	bool more;			/* it's not the first one */
} say;

const struct style bar_style = { .font_size = 14, .letter = { .word =
    W_normal } }, small_style = { .font_size = 13, .letter = { .word =
    W_normal } }, bold_style = { .font_size = 14, .bold = true, .letter = {
    .word = W_normal } };

struct tab *
tab(void)
{
	return tabs.tab[tabs.cur];
}

void
notice(const char *text)
{
	if (ui.win != NULL)
		toast(text);
	else if (ui.b != NULL)
		bde_notice(ui.b, text);
	else
		fprintf(stderr, "bryBrowser: %s\n", text);
}

/* What has to be said about the page, or NULL */
static const char *
note(void)
{
	if (tab_stuck(tab())) {
		static char text[1200];
		struct tab *t;

		for (t = tab(); t != NULL && !t->stuck; t = tab_next_in(tab(),
		    t))
			;
		snprintf(text, sizeof(text), "This page doesn't answer. Click "
		    "here to stop it.%s%.1000s", t != NULL && t->why != NULL ?
		    "  " : "", t != NULL && t->why != NULL ? t->why : "");
		return text;
	}
	if (tab()->scripts)
		return "This page needs JavaScript, which is turned off in the "
		    "settings. There may be nothing to see.";
	return NULL;
}

struct area
view(void)
{
	int top = TABS_H + BAR_H + (tabs.n > 0 && note() != NULL ? NOTE_H : 0);
	int bottom = ui.find_open ? FIND_H : 0, w = ui.w, h = ui.h -
	    top - bottom;

	return (struct area){ 0, top, w > 50 ? w : 50, h > 50 ? h : 50 };
}

/* Tell the pages how large they are, and which one can be seen. */
static void
place(void)
{
	struct area v = view();
	int i;

	tabs.w = v.w;
	tabs.h = v.h;
	for (i = 0; i < tabs.n; i++)
		tab_place(tabs.tab[i], v.w, v.h, i == tabs.cur ? SHOW_IT :
		    SHOW_NOT, i == tabs.cur &&
		    ui.focused, i == tabs.cur && !ui.in_bar && !ui.in_find);
}

/* Show the address of the page, unless the user is typing one. */
static void
bar_fill(void)
{
	const struct tab *t = tab();
	const char *url = t->loading != NULL && t->going != NULL ? t->going :
	    t->url;

	if (!ui.in_bar) {
		if (offer_open())
			offer_shut();
		url = starts(url, "about:start") || starts(url,
		    "about:blank") ? "" : url;
		if (ui.bar.text.p == NULL || strcmp(ui.bar.text.p, url) != 0)
			edit_set(&ui.bar, url);
	}
	ui.draw = true;
}

static void
bar_focus(bool on)
{
	ui.in_bar = on;
	ui.in_find = false;
	ui.blink = now_ms();
	if (on) {
		ui.bar.from = 0;
		ui.bar.at = ui.bar.text.n;
	} else
		bar_fill();
	ui.draw = true;
}

void
tabs_show(int i)
{
	struct tab *t;

	tabs.cur = i;
	if (ui.win == NULL)
		return;
	t = tab();
	ui.in_field = ui.scrolling = ui.in_page = ui.inside = false;
	ui.in_bar = false;
	tab_wake(t);
	place();
	if (ui.find_open)
		tab_find(t, ui.find.text.p != NULL ? ui.find.text.p : "",
		    false);
	bar_fill();
	if (starts(t->url, "about:start") && t->loading == NULL)
		bar_focus(true);
	tabs_changed();
}

/* ---- Drawing ---- */

struct bde_image *
bde(struct image *im)
{
	static struct bde_image to;

	to = (struct bde_image){ im->px, im->w, im->h, im->stride };
	return &to;
}

/* Text that ends in dots if it's too long */
void
label(struct image *im, int x, int y, int w, const char *s,
    const struct style *st, uint32_t color)
{
	int n = (int)strlen(s), k = n;
	float wide = font_width(s, n, st);

	if (wide > (float)w) {
		float dots = font_width("\xe2\x80\xa6", 3, st);

		k = font_at(s, n, st, (float)w - dots);
		while (k > 0 && font_width(s, k, st) + dots > (float)w)
			for (k--; k > 0 && ((uint8_t)s[k] & 0xc0) == 0x80;
			    k--)
				;
		font_draw(im, (float)x + font_width(s, k, st), (float)y,
		    "\xe2\x80\xa6", 3, st, color);
	}
	font_draw(im, (float)x, (float)y, s, k, st, color);
}

void
icon_turned(struct image *im, int x, int y, int size, const char *path,
    uint32_t color, float by, float turn)
{
	struct shape s = { 0 }, t = { 0 };
	struct fill f = { .color = color };
	float half = (float)size / 2, c = cosf(turn) * by * (float)size / 24,
	    d = sinf(turn) * by * (float)size / 24, m[6] = { c, d, -d, c,
	    (float)x + half - 12 * (c - d), (float)y + half - 12 * (c + d) };

	if (color >> 24 == 0 || by <= 0)
		return;
	shape_path(&s, path, strlen(path));
	shape_stroke(&s, &t, 2, true, false, true);
	shape_turn(&t, m);
	shape_fill(im, &t, false, &f, 1);
	shape_free(&s);
	shape_free(&t);
}

void
icon(struct image *im, int x, int y, int size, const char *path,
    uint32_t color)
{
	icon_turned(im, x, y, size, path, color, 1, 0);
}

/* A radius, but no rounder than what's on the desktop */
int
corner(int r)
{
	return r < (int)ui.look.round ? r : (int)ui.look.round;
}

static void
tool(struct image *im, int x, enum hot id, const char *path, bool on)
{
	const struct bde_look *l = &ui.look;
	uint32_t back = fade(l->hover, ease(id, ui.hot == (int)id && on, 90));

	if (back >> 24 != 0)
		bde_round(bde(im), x, TABS_H + 5, 30, 30, corner(6), back,
		    back);
	/* It gives way when it's pressed. */
	if (path != NULL)
		icon_turned(im, x + 6, TABS_H + 11, 18, path, on ? l->ink :
		    fade(l->soft, 0.38f), 1 - 0.2f * ease_wave(EASE_PRESS +
		    (int)id), 0);
}

/* The arrow that goes around turns into an X while the page comes. */
static void
tool_reload(struct image *im, bool busy)
{
	const struct bde_look *l = &ui.look;
	float x = ease(EASE_BUSY, busy, 150), press = 1 - 0.2f * ease_wave(
	    EASE_PRESS + HOT_RELOAD);

	tool(im, 74, HOT_RELOAD, NULL, true);
	icon_turned(im, 80, TABS_H + 11, 18, "M20 5V10H15M19.5 10A8 8 0 1 0 20 "
	    "13.5", fade(l->ink, 1 - x), press, x * 2);
	icon_turned(im, 80, TABS_H + 11, 18, "M6 6L18 18M18 6L6 18", fade(
	    l->ink, x), press * (0.6f + 0.4f * x), x - 1);
}

/* The button in the address field that tells about the site */
static int
lock_wide(void)
{
	return starts(tab()->url, "http:") && !tab()->secure ? (int)font_width(
	    "Not secure", 10, &small_style) + 18 : 28;
}

/* Where the address field is */
struct area
field(void)
{
	return (struct area){ 150, TABS_H + 5, ui.w - 150 - (ndowns > 0 ? 80 :
	    46), 30 };
}

const char *
strip_scheme(const char *url)
{
	return starts(url, "https://") ? url + 8 : starts(url, "http://") ?
	    url + 7 : url;
}

void
box(struct image *im, struct area a)
{
	const struct bde_look *l = &ui.look;
	int i;

	for (i = 3; i > 0; i--)
		bde_round(bde(im), a.x - i, a.y - i + 3, a.w + 2 * i, a.h + 2 *
		    i, corner(8 + i), 0x18000000, 0x18000000);
	bde_round(bde(im), a.x, a.y, a.w, a.h, corner(8), l->paper, l->paper);
	bde_outline(bde(im), a.x, a.y, a.w, a.h, corner(8), 1, l->line);
}

/* How much of the page is there, as the line under the address says it */
static struct {
	int id;				/* of the tab */
	float at, out;			/* out: it goes when it's full */
	int64_t then;
} ahead;

static int64_t
ahead_work(int64_t now)
{
	const struct tab *t = tab();
	bool busy = tab_busy(t);
	float to = !busy ? 1 : t->loading != NULL ? 0.25f : 0.3f + 0.65f *
	    (float)(t->done < t->all ? t->done : t->all) / (float)(t->all + 1);

	if (ahead.id != t->id || (t->loading != NULL && ahead.at > 0.3f) ||
	    (busy && ahead.out > 0))
		ahead.at = ahead.out = 0;
	ahead.id = t->id;
	if (!busy && ahead.at == 0) {
		ahead.then = now;
		return 0;
	}
	if (to > ahead.at)
		ahead.at += (to - ahead.at) * (1 - expf(-(float)(now -
		    ahead.then) / (busy ? 250 : 60)));
	if (!busy && ahead.at > 0.99f) {
		ahead.at = 1;
		ahead.out += (float)(now - ahead.then) / 180;
		if (ahead.out >= 1 || settings.still)
			ahead.at = ahead.out = 0;
	}
	ahead.then = now;
	ui.top = true;
	return now + 16;
}

/* An address that isn't being typed: what counts is who it belongs to. */
static void
draw_address(struct image *im, int x, int y, int w, const char *url)
{
	const struct bde_look *l = &ui.look;
	const char *s = strip_scheme(url), *host;
	struct url u;
	struct image part = *im;
	float at = (float)x;
	int n = (int)strlen(s), a = 0, b = n;

	if (starts(url, "http") && url_split(url, &u) && u.host[0] != '\0' &&
	    (host = find_in(s, site_of(u.host))) != NULL) {
		a = (int)(host - s);
		b = a + (int)strlen(site_of(u.host));
		if (strcmp(s + b, "/") == 0)
			n = b;
	}
	if (font_width(s, n, &bar_style) > (float)w) {
		char *most = xstrndup(s, (size_t)n);

		/* There's no room, so it says what it can. */
		label(im, x, y, w, most, &bar_style, l->ink);
		free(most);
		return;
	}
	font_draw(&part, at, (float)y, s, a, &bar_style, l->soft);
	at += font_width(s, a, &bar_style);
	font_draw(&part, at, (float)y, s + a, b - a, &bar_style, l->ink);
	at += font_width(s + a, b - a, &bar_style);
	font_draw(&part, at, (float)y, s + b, n - b, &bar_style, l->soft);
}

static bool
zoomed(void)
{
	return fabsf(tabs.zoom - 1) > 0.01f;
}

static void
draw_downs(struct image *im)
{
	const struct bde_look *l = &ui.look;
	int x = ui.w - 72, i;
	float part;

	if (ndowns == 0)
		return;
	tool(im, x, HOT_DOWNS, NULL, true);
	/* The arrow falls into it once more for each one that begins. */
	i = (int)lroundf(ease_wave(EASE_DOWNS) * 4);
	icon(im, x + 6, TABS_H + 11, 18, "M5 20H19", l->ink);
	icon(im, x + 6, TABS_H + 11 - i, 18, "M12 4V15M7 10L12 15 17 10",
	    l->ink);
	if (downs_coming(&part) > 0) {
		bde_round(bde(im), x + 5, TABS_H + 32, 20, 3, 1, l->line,
		    l->line);
		bde_round(bde(im), x + 5, TABS_H + 32, 2 + (int)(18 * part), 3,
		    1, l->accent, l->accent);
	}
}

static void
draw_bar(struct image *im)
{
	const struct bde_look *l = &ui.look;
	struct tab *p = tab();
	struct area f = field();
	bool marked = mark_find(p->url) >= 0, web = starts(p->url, "http"),
	    own = starts(p->url, "about:");
	int left = f.x + 12, right = f.x + f.w - (own ? 10 : 34);
	float in = ease(EASE_FIELD, ui.in_bar, 110), over = ease(HOT_FIELD,
	    ui.hot == HOT_FIELD, 90);

	bde_shade(bde(im), 0, TABS_H, ui.w, BAR_H, l->panel_top,
	    l->panel_bottom);
	bde_fill(bde(im), 0, TABS_H + BAR_H - 1, ui.w, 1, l->line);
	tool(im, 6, HOT_BACK, "M20 12H4M11 5L4 12 11 19", p->at > 0);
	tool(im, 40, HOT_NEXT, "M4 12H20M13 5L20 12 13 19", p->at + 1 <
	    p->npast);
	tool_reload(im, tab_busy(p));
	tool(im, 108, HOT_HOME, "M4 11L12 4 20 11M6 10V20H18V10", true);
	bde_round(bde(im), f.x, f.y, f.w, f.h, corner(8), l->field, l->field);
	bde_outline(bde(im), f.x, f.y, f.w, f.h, corner(8), 1, mix(l->line,
	    l->soft, over));
	if (in > 0)
		bde_outline(bde(im), f.x, f.y, f.w, f.h, corner(8), 2, fade(
		    l->accent, in));
	if (zoomed() && !ui.in_bar) {
		char text[20];
		int w = 46, x = right - w;

		snprintf(text, sizeof(text), "%d%%", (int)(tabs.zoom * 100 +
		    0.5f));
		bde_round(bde(im), x, f.y + 5, w - 4, 20, corner(5), ui.hot ==
		    HOT_ZOOM ? l->line : l->hover, ui.hot == HOT_ZOOM ? l->line
		    : l->hover);
		label(im, x + (w - 4 - (int)font_width(text, (int)strlen(text),
		    &small_style)) / 2, f.y + 20, w, text, &small_style,
		    l->soft);
		right -= w;
	}
	/* The lock says how it came, not how good it is. */
	if (!ui.in_bar && ui.bar.text.n > 0) {
		if (ui.hot == HOT_LOCK || panel_shown() == PANEL_SITE)
			bde_round(bde(im), f.x + 3, f.y + 3, lock_wide(), 24,
			    corner(6), l->hover, l->hover);
		if (starts(p->url, "http:") && !p->secure)
			label(im, left, f.y + 20, 90, "Not secure",
			    &small_style, 0xffd9534f);
		else if (web && !p->secure)	/* It didn't come. */
			icon(im, left - 3, f.y + 7, 16, "M12 3A9 9 0 1 0 12 21"
			    "A9 9 0 1 0 12 3M12 7V13M12 16V17", l->soft);
		else if (web)
			icon(im, left - 3, f.y + 7, 16, "M6 11H18V20H6ZM8 11"
			    "V8A4 4 0 0 1 16 8V11", l->soft);
		else
			icon(im, left - 3, f.y + 7, 16, "M6 3H14L19 8V21H6ZM14 "
			    "3V8H19", l->soft);
		left = f.x + lock_wide() + 8;
		draw_address(im, left, f.y + 20, right - left,
		    ui.bar.text.p);
	} else
		edit_draw(im, &ui.bar, (float)left, (float)f.y, (float)(f.x +
		    f.w - 34 - left), (float)f.h, &bar_style, l->ink,
		    (l->accent & 0xffffff) | 0x60000000, ui.in_bar &&
		    ui.focused && (now_ms() - ui.blink) / BLINK % 2 == 0,
		    "Search the web, or type an address", l->soft);
	if (!own) {
		static const char star[] = "M12 3L14.6 9.2 21 9.7 16.1 14 "
		    "17.7 20.5 12 17 6.3 20.5 7.9 14 3 9.7 9.4 9.2Z";
		uint32_t back = fade(l->hover, ease(HOT_STAR, ui.hot ==
		    HOT_STAR, 90));
		float by = 1 + 0.35f * ease_wave(EASE_STAR);

		if (back >> 24 != 0)
			bde_round(bde(im), f.x + f.w - 28, f.y + 3, 24, 24,
			    corner(6), back, back);
		icon_turned(im, f.x + f.w - 25, f.y + 6, 18, star, marked ?
		    0xffe8a917 : l->soft, by, 0);
		if (marked) {
			struct shape s = { 0 };
			struct fill c = { .color = 0xffe8a917 };
			float k = 0.75f * by, m[6] = { k, 0, 0, k, (float)(f.x +
			    f.w - 16) - 12 * k, (float)(f.y + 15) - 12 * k };

			shape_path(&s, star, strlen(star));
			shape_turn(&s, m);
			shape_fill(im, &s, false, &c, 1);
			shape_free(&s);
		}
	}
	draw_downs(im);
	tool(im, ui.w - 38, HOT_MENU, "M4 7H20M4 12H20M4 17H20", true);
	if (ahead.at > 0)
		bde_fill(bde(im), 0, TABS_H + BAR_H - 2, (int)((float)ui.w *
		    ahead.at), 2, fade(l->accent, 1 - ahead.out));
}

static void
draw_find(struct image *im)
{
	const struct bde_look *l = &ui.look;
	int y = ui.h - (int)lroundf(FIND_H * ease(EASE_FIND, ui.find_open,
	    140)), i;
	char text[64];
	static const char *const path[] = { "M5 15L12 8 19 15",
	    "M5 9L12 16 19 9", "M6 6L18 18M18 6L6 18" };

	if (y >= ui.h)
		return;
	bde_shade(bde(im), 0, y, ui.w, FIND_H, l->panel_top, l->panel_bottom);
	bde_fill(bde(im), 0, y, ui.w, 1, l->line);
	bde_round(bde(im), 8, y + 5, 280, 28, corner(6), l->field, l->field);
	bde_outline(bde(im), 8, y + 5, 280, 28, corner(6), ui.in_find ? 2 : 1,
	    ui.in_find ? l->accent : l->line);
	edit_draw(im, &ui.find, 18, (float)(y + 5), 260, 28, &bar_style,
	    l->ink, (l->accent & 0xffffff) | 0x60000000, ui.in_find &&
	    ui.focused && (now_ms() - ui.blink) / BLINK % 2 == 0,
	    "Find on this page", l->soft);
	for (i = 0; i < 3; i++) {
		int x = i == 2 ? ui.w - 36 : 296 + i * 32;

		uint32_t back = fade(l->hover, ease(HOT_FIND_UP + i, ui.hot ==
		    HOT_FIND_UP + i, 90));

		if (back >> 24 != 0)
			bde_round(bde(im), x, y + 5, 28, 28, corner(6), back,
			    back);
		icon(im, x + 6, y + 11, 16, path[i], l->ink);
	}
	if (ui.find.text.n == 0)
		return;
	if (tab()->nfound == 0)
		snprintf(text, sizeof(text), "Not found");
	else
		snprintf(text, sizeof(text), "%d of %d", tab()->found_at + 1,
		    tab()->nfound);
	label(im, 372, y + 24, 200, text, &bar_style, l->soft);
}

static void
scroll_place(int *at, int *high)
{
	struct area v = view();
	struct tab *p = tab();
	float seen = (float)v.h, all = fmaxf(p->high, seen), y = fminf(fmaxf(
	    reel_y(p), 0), all - seen);
	int len = (int)(seen * seen / all);

	len = len < 30 ? 30 : len > v.h ? v.h : len;
	*high = len;
	*at = v.y + (all > seen ? (int)((float)(v.h - len) * y / (all - seen)) :
	    0);
}

/* The page's picture is whatever it last sent. */
static void
draw_picture(struct image *im, struct area v)
{
	struct tab *t = tab();
	uint32_t paper = tabs.dark ? 0xff1c1c1e : 0xffffffff;
	bool any = tab_draw(t, im->px + (size_t)v.y * (size_t)im->stride + v.x,
	    v.w, v.h, im->stride);
	int w = any ? t->front_w : 0, h = any ? t->front_h : 0;

	w = w < v.w ? w : v.w;
	h = h < v.h ? h : v.h;
	if (w < v.w)
		bde_fill(bde(im), v.x + w, v.y, v.w - w, h, paper);
	if (h < v.h)
		bde_fill(bde(im), v.x, v.y + h, v.w, v.h - h, paper);
}

/* The bar at the side, if the page left room for it */
static void
draw_side(struct image *im, struct area v)
{
	const struct bde_look *l = &ui.look;
	uint32_t c = fade(l->soft, 0.56f + 0.44f * ease(HOT_SCROLL, ui.hot ==
	    HOT_SCROLL || ui.scrolling, 90));
	int at, high;

	if (tab()->high <= (float)v.h + 1)
		return;
	bde_fill(bde(im), v.w - SCROLL_W, v.y, SCROLL_W, v.h, l->panel_bottom);
	scroll_place(&at, &high);
	bde_round(bde(im), v.w - SCROLL_W + 3, at + 2, SCROLL_W - 6, high - 4,
	    corner(3), c, c);
}

/* Where the link leads that the mouse is over */
static const char *over_text;

static struct area
over_place(void)
{
	struct area v = view();
	int w = (int)font_width(over_text, (int)strlen(over_text),
	    &small_style) + 18;

	/* Its lower corners can't be seen. */
	return (struct area){ -6, v.y + v.h - 24 + ui.rise, (w > v.w * 3 / 4 ?
	    v.w * 3 / 4 : w) + 6, 30 };
}

static void
draw_over(struct image *im)
{
	const struct bde_look *l = &ui.look;
	struct area a = over_place();

	bde_round(bde(im), a.x, a.y, a.w, a.h, corner(6), l->paper, l->paper);
	bde_outline(bde(im), a.x, a.y, a.w, a.h, corner(6), 1, l->line);
	label(im, 8, a.y + 17, a.w - 22, over_text, &small_style, l->ink);
}

static void
draw_page(struct image *im)
{
	const struct bde_look *l = &ui.look;
	struct area v = view();
	struct tab *t = tab();
	const char *text = note();
	struct area all = v;

	v.w = v.w < im->w ? v.w : im->w;
	v.h = v.y + v.h < im->h ? v.h : im->h - v.y;
	/* It can still be seen behind what comes up from below. */
	all.w = v.w;
	all.h = ui.find_open && ease_goes(EASE_FIND) ? im->h - v.y : v.h;
	if (all.h > 0)
		draw_picture(im, all);
	draw_side(im, v);
	if (text != NULL) {
		uint32_t ink = l->dark ? 0xffffe9a8 : 0xff5c4a00;

		bde_fill(bde(im), 0, v.y - NOTE_H, ui.w, NOTE_H, l->dark ?
		    0xff4a3f1a : 0xfffff3c4);
		label(im, 12, v.y - 9, ui.w - 40, text, &small_style, ink);
		icon(im, ui.w - 26, v.y - NOTE_H + 7, 14, "M6 6L18 18M18 6L6 "
		    "18", ink);
	}
	over_text = ui.hot == HOT_PAGE ? tab_under(t)->over : NULL;
	lay(im, LAY_OVER, over_text != NULL, over_text != NULL ? over_place() :
	    v, 0, draw_over);
}

/* ---- The card about signing in ---- */

static void
card_drop(void)
{
	free(card.origin);
	free(card.name);
	if (card.word != NULL)
		wipe(card.word, strlen(card.word));
	free(card.word);
	memset(&card, 0, sizeof(card));
	ui.draw = true;
}

static struct area
card_place(void)
{
	struct area v = view();
	int w = CARD_W < v.w - 40 ? CARD_W : v.w - 40;

	return (struct area){ v.w - w - 22, v.y + 10 + ui.rise, w, card.kind ==
	    CARD_FILL ? 40 + card.n * CARD_ROW + 6 : card.kind == CARD_PRINT ?
	    40 + 4 * CARD_ROW + 10 : 100 };
}

/* Its buttons; the last one is the X in the corner. False: there's none */
static bool
card_button(int i, struct area *a, const char **text)
{
	static const char *const save[] = { "Save", "Never here", "Not now" },
	    *const shut[] = { "Unlock", "Not now" },
	    *const net[] = { "Allow", "Stay offline" },
	    *const leave[] = { "Open it", "Stay here" };
	struct area c = card_place();
	int n = card.kind == CARD_SAVE ? 3 : card.kind == CARD_FILL ? card.n :
	    2, w = (c.w - 24 - 8 * (n - 1)) / (n > 0 ? n : 1);

	if (card.kind == CARD_PRINT) {
		static char row[3][40];
		bool both = hands_prints();

		n = both ? 5 : 4;
		snprintf(row[0], sizeof(row[0]), "Paper: %s", settings.letter ?
		    "Letter" : "A4");
		snprintf(row[1], sizeof(row[1]), "Sideways: %s", paper.sideways
		    ? "yes" : "no");
		snprintf(row[2], sizeof(row[2]), "Backgrounds: %s",
		    settings.backs ? "yes" : "no");
		if (i < 3) {
			*a = (struct area){ c.x + 12, c.y + 38 + i * CARD_ROW,
			    c.w - 24, CARD_ROW - 6 };
			*text = row[i];
			return true;
		}
		w = both ? (c.w - 32) / 2 : c.w - 24;
		if (i < n) {
			*a = (struct area){ c.x + 12 + (i - 3) * (w + 8), c.y +
			    44 + 3 * CARD_ROW, w, 30 };
			*text = i == 3 ? "Save as PDF" : "Print";
			return true;
		}
	}
	if (i > n || card.kind == CARD_NONE)
		return false;
	*text = "";
	if (i == n)
		*a = (struct area){ c.x + c.w - 30, c.y + 8, 22, 22 };
	else if (card.kind == CARD_FILL) {
		*a = (struct area){ c.x + 12, c.y + 38 + i * CARD_ROW, c.w - 24,
		    CARD_ROW - 6 };
		*text = logins[card.who[i]].name;
	} else {
		*a = (struct area){ c.x + 12 + i * (w + 8), c.y + 60, w, 28 };
		*text = (card.kind == CARD_SAVE ? save : card.kind == CARD_NET ?
		    net : card.kind == CARD_LEAVE ? leave : shut)[i];
	}
	return true;
}

static bool
card_seen(void)
{
	return card.kind != CARD_NONE && card.tab == tab()->id;
}

static void
draw_card(struct image *im)
{
	const struct bde_look *l = &ui.look;
	struct area c = card_place(), a;
	const char *text, *host = card.origin != NULL ? strstr(card.origin,
	    "//") : NULL;
	struct style bold = bar_style;
	char *line;
	int i;

	host = host != NULL ? host + 2 : card.origin;
	bde_round(bde(im), c.x - 1, c.y + 2, c.w + 2, c.h, corner(9),
	    0x40000000, 0x40000000);
	bde_round(bde(im), c.x, c.y, c.w, c.h, corner(8), l->paper, l->paper);
	bde_outline(bde(im), c.x, c.y, c.w, c.h, corner(8), 1, l->line);
	bold.bold = true;
	line = card.kind == CARD_PRINT ? xstrdup("Print this page") : card.kind
	    == CARD_FILL ? xprintf("Sign in to %s as", host) :
	    xstrdup(card.kind == CARD_NET ? "This file wants to use the "
	    "internet" : card.kind == CARD_LEAVE ? "This file wants to open" :
	    card.kind == CARD_SHUT ? "Your passwords are locked" :
	    login_find(card.origin, card.name) >= 0 ? "Change the saved "
	    "password?" : "Save this password?");
	label(im, c.x + 14, c.y + 24, c.w - 50, line, &bold, l->ink);
	free(line);
	if (card.kind != CARD_FILL && card.kind != CARD_PRINT) {
		line = card.kind == CARD_NET ? xstrdup("It could send what it "
		    "knows to anyone.") : card.kind == CARD_LEAVE ?
		    xstrdup(card.name) : card.kind == CARD_SHUT ?
		    xprintf("for %s", host) :
		    *card.name != '\0' ? xprintf("%s at %s", card.name, host) :
		    xprintf("at %s", host);
		label(im, c.x + 14, c.y + 46, c.w - 28, line, &small_style,
		    l->soft);
		free(line);
	}
	for (i = 0; card_button(i, &a, &text); i++) {
		if (*text != '\0' || a.w > 22) {
			char *more = NULL;

			if (font_width(text, (int)strlen(text), &bar_style) >
			    (float)(a.w - 16)) {
				int n = font_at(text, (int)strlen(text),
				    &bar_style, (float)(a.w - 36));

				more = xprintf("%.*s\xe2\x80\xa6", n, text);
			}
			bde_button(bde(im), l, a.x, a.y, a.w, a.h, more != NULL
			    ? more : *text != '\0' ? text : "(no name)",
			    ui.hot == HOT_CARD + 1 + i, card.kind == CARD_PRINT ?
			    i == 3 : card.kind == CARD_NET ? i == 1 : i == 0 &&
			    card.kind != CARD_FILL);
			free(more);
			continue;
		}
		if (ui.hot == HOT_CARD + 1 + i)
			bde_round(bde(im), a.x, a.y, a.w, a.h, corner(5),
			    l->hover, l->hover);
		icon(im, a.x + 4, a.y + 4, 14, "M6 6L18 18M18 6L6 18", l->ink);
	}
}

static void
draw(struct image *im)
{
	ui.w = im->w;
	ui.h = im->h;
	draw_page(im);
	lay(im, LAY_CARD, card_seen(), card_place(), -8, draw_card);
	strip_draw(im);
	draw_bar(im);
	draw_find(im);
	offer_draw(im);
	panel_draw(im);
}

/* Only a part of the page is new, and nothing is over it. */
static bool
draw_some(struct image *im)
{
	struct area v = view();
	struct tab *t = tab();
	const uint32_t *front = tab_front(t);
	int x = tabs.part[0], y = tabs.part[1], x1 = tabs.part[2], y1 =
	    tabs.part[3], i;

	if (front == NULL || panel_over() || offer_open() || card_seen() ||
	    ease_goes(EASE_FIND) ||
	    note() != NULL || tab_under(t)->over != NULL || t->front_w > v.w
	    || t->front_h > v.h || v.x + v.w > im->w || v.y + v.h > im->h ||
	    ui.w != im->w || ui.h != im->h)
		return false;
	if (tab_frames(t)) {
		draw_picture(im, v);
		x = y = 0;
		x1 = v.w;
		y1 = v.h;
	} else if (t->reel.on)
		reel_draw(t, im->px + (size_t)v.y * (size_t)im->stride + v.x,
		    im->stride, x, y, x1, y1);
	for (i = y; i < y1 && x1 > x && !t->reel.on && !tab_frames(t); i++)
		memcpy(im->px + (size_t)(v.y + i) * (size_t)im->stride + v.x +
		    x, front + (size_t)i * (size_t)t->front_w + x, (size_t)(x1 -
		    x) * 4);
	if (x1 > v.w - SCROLL_W)
		draw_side(im, v);
	bde_only(ui.win, v.x + x, v.y + y, x1 - x, y1 - y);
	tab_drawn(t);
	return true;
}

/* What a page sent to sign in, or that there's a place for it */
static void
card_hear(struct tab *t, int what, struct reader *r)
{
	char *origin = login_origin(kin_rights(t));
	const char *name, *word;
	bool not[256] = { false };
	int i;

	/* Not for a part of the page that's from others */
	if (origin == NULL || settings.private || !url_same_origin(origin,
	    kin_rights(tab_top(t)))) {
		free(origin);
		return;
	}
	if (what == FROM_LOGIN) {
		name = get_line(r);
		word = get_text(r);
		if (r->bad || strlen(name) > 300 || login_never(origin)) {
			free(origin);
			return;
		}
		/* Some ask who it is on one page, and for the rest on another. */
		if (word == NULL) {
			free(ui.last_name);
			free(ui.last_origin);
			ui.last_name = xstrdup(name);
			ui.last_origin = origin;
			return;
		}
		if (*name == '\0' && ui.last_origin != NULL && strcmp(
		    ui.last_origin, origin) == 0)
			name = ui.last_name;
		if (*word == '\0' || strlen(word) > 1000) {
			free(origin);
			return;
		}
		i = logins_shut() ? -1 : login_find(origin, name);
		if (i >= 0 && strcmp(logins[i].word, word) == 0) {
			login_used(i);
			free(origin);
			return;
		}
		card_drop();
		card.kind = CARD_SAVE;
		card.name = xstrdup(name);
		card.word = xstrdup(word);
	} else {
		if (card.kind == CARD_SAVE && card.tab == tab_top(t)->id) {
			free(origin);
			return;
		}
		card_drop();
		if (logins_shut())
			card.kind = CARD_SHUT;
		while (!logins_shut() && card.n < COUNT(card.who) && nlogins <=
		    COUNT(not) && (i = login_next(origin, not)) >= 0) {
			not[i] = true;
			card.who[card.n++] = i;
			card.kind = CARD_FILL;
		}
		card.turn = logins_turn;
	}
	card.origin = origin;
	card.tab = tab_top(t)->id;
	card.cell = t->cell;
	card.since = now_ms();
	ui.draw = true;
	if (card.kind == CARD_NONE)
		card_drop();
}

/* A page that's a file wants something from the internet, or, if there's an
 * address, to open that. */
static void
card_ask(struct tab *t, const char *url)
{
	if (url == NULL && card.kind != CARD_NONE)
		return;
	card_drop();
	card.kind = url != NULL ? CARD_LEAVE : CARD_NET;
	card.name = xstrdup(url != NULL ? url : "");
	card.tab = t->id;
	card.cell = t->cell;
	card.since = now_ms();
}

/* The card for printing. The cell is the page's, or a frame's that asked. */
static void
card_print(int cell)
{
	if (paper.busy)
		return;
	card_drop();
	card.kind = CARD_PRINT;
	card.tab = tab()->id;
	card.cell = cell;
	card.since = now_ms();
}

static void
print_start(struct tab *t, bool to_printer)
{
	const char *title = tab_top(t)->title;
	int w = settings.letter ? 612 : 595, h = settings.letter ? 792 : 842;
	struct buf *b;

	if (!t->live || paper.busy)
		return;
	b = wire_begin(&t->to, TO_PRINT);
	put_int(b, paper.sideways ? h : w);
	put_int(b, paper.sideways ? w : h);
	put_int(b, settings.backs);
	wire_end(&t->to);
	paper.busy = true;
	paper.to_printer = to_printer;
	paper.cell = t->cell;
	free(paper.title);
	paper.title = xstrdup(title != NULL && *title != '\0' ? title : "page");
	notice("Making the pages...");
}

static void
print_stop(const char *why)
{
	paper.busy = false;
	buf_free(&paper.file);
	if (why != NULL)
		notice(why);
}

/* A part of the file */
static void
print_hear(struct tab *t, struct reader *r)
{
	const char *p;
	struct request file = { 0 };
	char *name, *say;
	size_t n;

	get_int(r);
	p = get_bytes(r, &n);
	if (!paper.busy || t->cell != paper.cell || r->bad)
		return;
	if (n > 0) {
		buf_add(&paper.file, p, n);
		if (paper.file.n > (size_t)500 << 20)
			print_stop("That's too much to print.");
		return;
	}
	if (paper.file.n == 0) {
		print_stop("The page changed meanwhile. Please try it again.");
		return;
	}
	if (paper.to_printer)
		say = hands_print(paper.title, paper.file.p, paper.file.n) ?
		    xstrdup("It's on its way to the printer.") :
		    xprintf("It can't be printed: %s", strerror(errno));
	else {
		name = xprintf("%s.pdf", paper.title);
		file.name = name;
		file.url = xstrdup("about:print");
		buf_add(&file.data, paper.file.p, paper.file.n);
		down_all(&file);
		free(name);
		free(file.url);
		buf_free(&file.data);
		say = NULL;
	}
	print_stop(say);
	free(say);
}

static void
card_use(int i)
{
	struct tab *t = tab_of_cell(card.cell);
	struct area a;
	const char *text;
	struct buf *b;
	char *origin;

	/* The X */
	if (!card_button(i, &a, &text) || a.w <= 22) {
		card_drop();
		return;
	}
	switch (card.kind) {
	case CARD_PRINT:
		if (i < 3) {
			if (i == 0)
				settings.letter = !settings.letter;
			else if (i == 1)
				paper.sideways = !paper.sideways;
			else
				settings.backs = !settings.backs;
			settings_changed();
			ui.draw = true;
			return;
		}
		if (t != NULL)
			print_start(t, i == 4);
		break;
	case CARD_SAVE:
		if (i == 0 && logins_shut()) {
			/* It's still here when they're unlocked. */
			tab_new("about:passwords", true, NULL);
			return;
		}
		if (i == 0 && !login_keep(card.origin, card.name, card.word)) {
			char *why = xprintf("The password can't be saved: %s",
			    strerror(errno));

			notice(why);
			free(why);
		} else if (i == 1)
			login_never_set(card.origin, true);
		break;
	case CARD_FILL:
		/* The page may have become another one meanwhile. */
		origin = t != NULL && t->live ? login_origin(kin_rights(t)) :
		    NULL;
		if (origin != NULL && strcmp(origin, card.origin) == 0) {
			b = wire_begin(&t->to, TO_LOGIN);
			put_text(b, logins[card.who[i]].name);
			put_text(b, logins[card.who[i]].word);
			wire_end(&t->to);
			login_used(card.who[i]);
		}
		free(origin);
		break;
	case CARD_SHUT:
		if (i == 0)
			tab_new("about:passwords", true, NULL);
		break;
	case CARD_NET:
		if (i == 0 && t != NULL) {
			free(t->online);
			t->online = xstrdup(t->url);
			tab_reload(t);
		}
		break;
	case CARD_LEAVE:
		if (i == 0 && t != NULL) {
			char *url = xstrdup(card.name);

			card_drop();
			tab_go(t, url, NULL, 0, NULL, NULL);
			free(url);
			return;
		}
		break;
	default:
		break;
	}
	card_drop();
}

/* It goes with what it's about. */
static void
card_check(void)
{
	int i;

	if (paper.busy && tab_of_cell(paper.cell) == NULL)
		print_stop("The page is gone, so it can't be printed.");
	if (card.kind == CARD_NONE)
		return;
	for (i = 0; i < tabs.n && tabs.tab[i]->id != card.tab; i++)
		;
	if (i == tabs.n || (now_ms() - card.since > CARD_LONG && card.kind !=
	    CARD_NET) ||
	    (card.kind != CARD_SAVE && tab_of_cell(card.cell) == NULL) ||
	    (card.kind == CARD_FILL && card.turn != logins_turn))
		card_drop();
}

static int
hot_at(int x, int y)
{
	struct area f = field();
	int i;

	if (offer_open() && (i = offer_hot(x, y)) != HOT_NONE)
		return i;
	if ((i = panel_hot(x, y)) != HOT_NONE)
		return i;
	if (y < TABS_H)
		return strip_hot(x, y);
	if (y < TABS_H + BAR_H) {
		bool own = starts(tab()->url, "about:");

		if (x >= f.x && x < f.x + f.w) {
			if (!own && x >= f.x + f.w - 30)
				return HOT_STAR;
			if (ui.in_bar)
				return HOT_FIELD;
			if (ui.bar.text.n > 0 && x < f.x + lock_wide() + 5)
				return HOT_LOCK;
			return zoomed() && x < f.x + f.w - (own ? 10 : 34) &&
			    x >= f.x + f.w - (own ? 56 : 80) ? HOT_ZOOM :
			    HOT_FIELD;
		}
		if (x >= ui.w - 38)
			return HOT_MENU;
		if (ndowns > 0 && x >= ui.w - 72)
			return HOT_DOWNS;
		if (x >= 6 && x < 142)
			return HOT_BACK + (x - 6) / 34;
		return HOT_NONE;
	}
	if (ui.find_open && y >= ui.h - FIND_H)
		return x < 290 ? HOT_FIND_FIELD : x >= ui.w - 36 ?
		    HOT_FIND_SHUT : x >= 296 && x < 328 ? HOT_FIND_UP : x >=
		    328 && x < 360 ? HOT_FIND_DOWN : HOT_NONE;
	if (note() != NULL && y < TABS_H + BAR_H + NOTE_H)
		return HOT_NOTE;
	if (card_seen()) {
		struct area c = card_place();
		const char *text;

		for (i = 0; card_button(i, &f, &text); i++)
			if (x >= f.x && x < f.x + f.w && y >= f.y && y < f.y +
			    f.h)
				return HOT_CARD + 1 + i;
		if (x >= c.x && x < c.x + c.w && y >= c.y && y < c.y + c.h)
			return HOT_CARD;
	}
	return x >= ui.w - SCROLL_W && tab()->high > (float)view().h + 1 ?
	    HOT_SCROLL : HOT_PAGE;
}

/* ---- Doing things ---- */

static void
go(const char *url)
{
	tab_go(tab(), url, NULL, 0, NULL, NULL);
	bar_fill();
}

void
tab_visit(const char *url)
{
	go(url);
}

static void
go_typed(bool other)
{
	char *url;

	if (offer_take(-1, other))
		return;
	buf_add(&ui.bar.text, "", 0);
	url = url_typed(ui.bar.text.p);
	ui.in_bar = false;
	if (url != NULL && *url != '\0') {
		if (other)
			tab_new(url, true, NULL);
		else
			go(url);
	}
	free(url);
	bar_fill();
}

static void
find_go(void)
{
	tabs.find = ui.find_open ? ui.find.text.p : NULL;
	tab_find(tab(), tabs.find != NULL ? tabs.find : "", true);
}

static void
find_open(void)
{
	ui.find_open = ui.in_find = true;
	ui.in_bar = false;
	ui.find.from = 0;
	ui.find.at = ui.find.text.n;
	ui.blink = now_ms();
	find_go();
	bar_fill();
}

static void
find_shut(void)
{
	ui.find_open = ui.in_find = false;
	find_go();
	ui.draw = true;
}

static void
zoom_to(float z)
{
	tabs.zoom = fminf(fmaxf(z, 0.3f), 4);
	if (!zoomed())
		tabs.zoom = 1;
	settings.zoom = tabs.zoom;
	settings_changed();
	ui.draw = true;
}

/* The field that's typed in now; NULL if it's none of the window's */
static struct edit *
typing(float *w)
{
	*w = ui.in_bar ? (float)(field().w - 46) : 260;
	return ui.in_bar ? &ui.bar : ui.in_find ? &ui.find : NULL;
}

static void
typed(struct edit *e, float w, bool changed)
{
	edit_show(e, w, 100, &bar_style);
	ui.blink = now_ms();
	if (e == &ui.find && changed)
		find_go();
	ui.draw = true;
}

static void
mark(void)
{
	if (!mark_toggle(tab()->url, tab_title(tab()))) {
		char *why = xprintf("The bookmarks can't be saved: %s",
		    strerror(errno));

		notice(why);
		free(why);
	}
	ease_start(EASE_STAR, 260);
	ui.draw = true;
}

enum { PAST_MOST = 15 };

/* A page of the browser: one of each is enough, and an empty tab is as good as
 * a new one. */
static void
own_open(const char *url)
{
	int i;

	for (i = 0; i < tabs.n; i++)
		if (strcmp(tabs.tab[i]->url, url) == 0) {
			tabs_show(i);
			if (tabs.tab[i]->loading == NULL)
				tab_reload(tabs.tab[i]);
			return;
		}
	if (starts(tab()->url, "about:start")) {
		ui.in_bar = false;
		go(url);
	} else
		tab_new(url, true, NULL);
}

/* What's still on its way would be lost. */
static void
quit(void)
{
	static int64_t said;
	float part;

	if (downs_coming(&part) > 0 && now_ms() - said > 6000) {
		said = now_ms();
		panel_show(PANEL_DOWNS);
		notice("A download isn't done. Close it again to stop that.");
	} else
		ui.quit = true;
}

static void
down_news(const struct down *d)
{
	char *text = d->is == DOWN_COMES ? xprintf("Downloading %s", d->name) :
	    d->is == DOWN_THERE ? xprintf("Saved in Downloads: %s", d->name) :
	    d->is == DOWN_FAILED ? xprintf("%s: %s", d->name, d->why) : NULL;

	if (d->is == DOWN_COMES)
		ease_start(EASE_DOWNS, 400);
	if (text != NULL && !ui.focused && d->is != DOWN_COMES)
		bde_notice(ui.b, text);
	if (text != NULL && panel_shown() != PANEL_DOWNS)
		notice(text);
	free(text);
	ui.draw = true;
}

void
command(int c)
{
	struct tab *t = tab(), *in = tab_keys(t);
	struct edit *e;
	float w;
	char *s;

	if (c > CMD_PAST && c < CMD_MORE) {
		tab_step(t, c - CMD_PAST - PAST_MOST);
		bar_fill();
		return;
	}
	if (strip_command(c))
		return;
	/* The page isn't the one that the menu was for? */
	if ((c >= CMD_LINK_TAB && c <= CMD_PIC_SAVE) || c >= CMD_MORE) {
		in = tab_of_cell(ui.menu_tab);
		if (in == NULL || tab_top(in) != t)
			return;
		tabs.acted = now_ms();
	}
	if (c >= CMD_OPTION) {
		tab_do(in, DO_OPTION + c - CMD_OPTION);
		return;
	}
	switch ((enum command)c) {
	case CMD_BACK:
		tab_step(t, -1);
		break;
	case CMD_NEXT:
		tab_step(t, 1);
		break;
	case CMD_RELOAD:
		tab_reload(t);
		break;
	case CMD_NEW_TAB:
		tab_new("about:start", true, NULL);
		return;
	case CMD_SHUT_TAB:
		tab_shut(tabs.cur);
		return;
	case CMD_REOPEN:
		if (tabs.nclosed > 0) {
			s = tabs.closed[--tabs.nclosed];
			tab_new(s, true, NULL);
			free(s);
		}
		return;
	case CMD_FIND:
		find_open();
		return;
	case CMD_BIGGER:
		zoom_to(tabs.zoom * 1.1f);
		return;
	case CMD_SMALLER:
		zoom_to(tabs.zoom / 1.1f);
		return;
	case CMD_NORMAL:
		zoom_to(1);
		return;
	case CMD_SOURCE:
		tab_source(t);
		return;
	case CMD_SAVE:
		if (!starts(t->url, "about:"))
			tab_save(t, starts(t->url, "view-source:") ? t->url +
			    12 : t->url);
		return;
	case CMD_PRIVATE:
		hands_private("");
		return;
	case CMD_LINK_PRIVATE:
		if (ui.menu_link != NULL)
			hands_private(ui.menu_link);
		return;
	case CMD_MARK:
		if (settings.private)
			notice("A private window can't change the bookmarks.");
		else if (!starts(t->url, "about:"))
			mark();
		return;
	case CMD_HOME:
		go("about:start");
		return;
	case CMD_HISTORY:
		own_open("about:history");
		return;
	case CMD_SETTINGS:
		own_open("about:settings");
		return;
	case CMD_DOWNS:
		panel_show(panel_shown() == PANEL_DOWNS ? PANEL_NONE :
		    PANEL_DOWNS);
		return;
	case CMD_PRINT:
		card_print(in->cell);
		return;
	case CMD_FILL:
		in = tab_of_cell(ui.menu_tab);
		if (in == NULL || tab_top(in) != t)
			return;
		tabs.acted = now_ms();
		tab_do(in, DO_LOGIN);
		return;
	case CMD_HELP:
		own_open("about:help");
		return;
	case CMD_QUIT:
		quit();
		return;
	case CMD_LINK_TAB:
	case CMD_PIC_TAB:
		s = c == CMD_LINK_TAB ? ui.menu_link : ui.menu_pic;
		if (s != NULL && page_allowed(t->url, s))
			tab_new(s, c == CMD_PIC_TAB, t);
		return;
	case CMD_LINK_COPY:
		if (ui.menu_link != NULL)
			bde_copy(ui.win, ui.menu_link);
		return;
	case CMD_LINK_SAVE:
		if (ui.menu_link != NULL && starts(ui.menu_link, "http"))
			tab_save(t, ui.menu_link);
		return;
	case CMD_PIC_SAVE:
		if (ui.menu_pic != NULL && page_allowed(t->url, ui.menu_pic))
			tab_save(t, ui.menu_pic);
		return;
	case CMD_COPY:
	case CMD_CUT:
		if ((e = typing(&w)) == NULL) {
			tabs.acted = now_ms();
			tab_do(in, c == CMD_COPY ? DO_COPY : DO_CUT);
		} else if ((s = edit_selected(e)) != NULL) {
			bde_copy(ui.win, s);
			free(s);
			if (c == CMD_CUT) {
				edit_put(e, "", 0);
				typed(e, w, true);
			}
		}
		return;
	case CMD_PASTE:
	case CMD_PASTE_GO:
		ui.paste_go = c == CMD_PASTE_GO;
		bde_paste(ui.win);
		return;
	case CMD_ALL:
		if ((e = typing(&w)) == NULL)
			tab_do(in, DO_ALL);
		else {
			e->from = 0;
			e->at = e->text.n;
			ui.draw = true;
		}
		return;
	case CMD_MORE:
		tab_do(in, DO_MORE);
		return;
	case CMD_COMPAT:
		compat_toggle(t->url);
		tab_reload(t);
		break;
	case CMD_ADS:
		ads_toggle(t->url);
		tab_reload(t);
		break;
	case CMD_SEARCH:
		tabs.acted = now_ms();
		tab_do(in, DO_SEARCH);
		return;
	default:
		return;
	}
	bar_fill();
}

/* ---- Menus ---- */

static void
main_menu(void)
{
	bool web = !starts(tab()->url, "about:");
	struct bde_item m[] = {
		{ "New tab", "Ctrl+T", CMD_NEW_TAB, false, false },
		{ "New private window", "Ctrl+Shift+P", CMD_PRIVATE, false,
		    false },
		{ "Reopen closed tab", "Ctrl+Shift+T", CMD_REOPEN, tabs.nclosed
		    == 0, false },
		{ NULL, NULL, 0, false, false },
		{ mark_find(tab()->url) >= 0 ? "Remove bookmark" :
		    "Add bookmark", "Ctrl+D", CMD_MARK, !web ||
		    settings.private, false },
		{ "History", "Ctrl+H", CMD_HISTORY, settings.private, false },
		{ "Downloads", "Ctrl+J", CMD_DOWNS, false, false },
		{ NULL, NULL, 0, false, false },
		{ "Find on this page", "Ctrl+F", CMD_FIND, false, false },
		{ "Print...", "Ctrl+P", CMD_PRINT, false, false },
		{ "Save page", "Ctrl+S", CMD_SAVE, !web, false },
		{ "Show source", "Ctrl+U", CMD_SOURCE, false, false },
		{ NULL, NULL, 0, false, false },
		{ "Bigger", "Ctrl++", CMD_BIGGER, false, false },
		{ "Smaller", "Ctrl+-", CMD_SMALLER, false, false },
		{ "Normal size", "Ctrl+0", CMD_NORMAL, !zoomed(), false },
		{ NULL, NULL, 0, false, false },
		{ "Settings", "Ctrl+,", CMD_SETTINGS, false, false },
		{ "Help", "F1", CMD_HELP, false, false },
		{ "Quit", "Ctrl+Q", CMD_QUIT, false, false },
	};

	/* The desktop takes no more than that. */
	_Static_assert(COUNT(m) <= 24, "too much for a menu");
	bde_menu(ui.win, m, COUNT(m));
}

/* Where the tab was before, or after: a right click on those buttons */
static void
past_menu(int by)
{
	struct tab *t = tab();
	struct bde_item m[PAST_MOST];
	int i, n = 0;

	for (i = t->at + by; i >= 0 && i < t->npast && n < PAST_MOST; i += by) {
		const char *s = t->past[i].title;
		size_t k;

		s = s != NULL && *s != '\0' ? s : t->past[i].url;
		if (starts(s, "about:start") || starts(s, "about:blank"))
			s = "Start page";
		k = strlen(s);
		if (k > 60)
			for (k = 60; k > 0 && ((uint8_t)s[k] & 0xc0) == 0x80;
			    k--)
				;
		m[n++] = (struct bde_item){ .label = xstrndup(s, k), .command =
		    CMD_PAST + PAST_MOST + i - t->at };
	}
	if (n > 0)
		bde_menu(ui.win, m, n);
	while (n > 0)
		free((char *)(uintptr_t)m[--n].label);
}

static void
page_menu(struct tab *t, struct reader *r)
{
	bool text = get_num(r, 0, 1) != 0, chosen = get_num(r, 0, 1) != 0;
	const char *link = get_text(r), *pic = get_text(r);
	struct bde_item m[20];
	int k = 0;

	if (r->bad)
		return;
	free(ui.menu_link);
	free(ui.menu_pic);
	ui.menu_link = link != NULL ? xstrdup(link) : NULL;
	ui.menu_pic = pic != NULL ? xstrdup(pic) : NULL;
	ui.menu_tab = t->cell;
#define ADD(l, h, c, o) m[k++] = (struct bde_item){ l, h, c, o, false }
	if (link != NULL) {
		ADD("Open in new tab", NULL, CMD_LINK_TAB, false);
		ADD("Open in private window", NULL, CMD_LINK_PRIVATE,
		    !starts(link, "http"));
		ADD("Copy address", NULL, CMD_LINK_COPY, false);
		ADD("Save link", NULL, CMD_LINK_SAVE, !starts(link, "http"));
		ADD(NULL, NULL, 0, false);
	}
	if (pic != NULL) {
		ADD("Open picture", NULL, CMD_PIC_TAB, false);
		ADD("Save picture", NULL, CMD_PIC_SAVE, false);
		ADD(NULL, NULL, 0, false);
	}
	if (text || chosen) {
		if (text)
			ADD("Cut", "Ctrl+X", CMD_CUT, !chosen);
		ADD("Copy", "Ctrl+C", CMD_COPY, !chosen);
		if (text)
			ADD("Paste", "Ctrl+V", CMD_PASTE, false);
		else
			ADD("Search the web for it", NULL, CMD_SEARCH, false);
		if (text && (nlogins > 0 || logins_shut()))
			ADD("Fill in the password", NULL, CMD_FILL, false);
		ADD(NULL, NULL, 0, false);
	}
	ADD("Back", "Alt+Left", CMD_BACK, tab()->at == 0);
	ADD("Forward", "Alt+Right", CMD_NEXT, tab()->at + 1 >=
	    tab()->npast);
	ADD("Load again", "F5", CMD_RELOAD, false);
	if (!text && link == NULL) {
		ADD("Select all", "Ctrl+A", CMD_ALL, false);
		ADD("Show source", "Ctrl+U", CMD_SOURCE, false);
	}
#undef ADD
	bde_menu(ui.win, m, k);
}

/* What a <select> has to offer, a part of it at a time */
static void
options_menu(struct tab *t, struct reader *r)
{
	struct bde_item m[24];
	int from = get_num(r, 0, 1 << 24), k = 0;
	const char *text;

	while ((text = get_text(r)) != NULL && k < COUNT(m) - 2) {
		bool off = get_num(r, 0, 1) != 0, on = get_num(r, 0, 1) != 0;

		m[k] = (struct bde_item){ .label = text, .command =
		    CMD_OPTION + from + k, .off = off, .checked = on };
		k++;
	}
	if (get_num(r, 0, 1) != 0) {
		m[k++] = (struct bde_item){ .label = NULL };
		m[k++] = (struct bde_item){ .label = "More", .command =
		    CMD_MORE };
	}
	ui.menu_tab = t->cell;
	if (!r->bad && k > 0)
		bde_menu(ui.win, m, k);
}

/* The page that's in use says something that's for the window. */
static void
hear(struct tab *t, int what, struct reader *r)
{
	struct buf b = { 0 };
	const char *s;

	switch (what) {
	case FROM_PAPER:
		if (tab_in_use(t))
			card_print(t->cell);
		break;
	case FROM_PRINT:
		print_hear(t, r);
		break;
	case FROM_LOGIN:
	case FROM_LOGINS:
		card_hear(t, what, r);
		break;
	case FROM_COPY:
		s = get_text(r);
		if (s != NULL)
			bde_copy(ui.win, s);
		break;
	case FROM_SEARCH:
		s = get_line(r);
		buf_str(&b, url_search);
		url_escape(&b, s, strlen(s) < 500 ? strlen(s) : 500, true);
		tab_new(b.p, true, NULL);
		buf_free(&b);
		break;
	case FROM_MENU:
		page_menu(t, r);
		break;
	case FROM_OPTIONS:
		options_menu(t, r);
		break;
	}
}

/* ---- What scripts say: alert(), confirm() and prompt() ---- */

enum { SAY_W = 420, SAY_LINE = 20 };

static void
say_end(const char *text)
{
	struct tab *t = tab_of_cell(say.cell);

	if (t != NULL && t->said != NULL)
		tab_answer(t, text);
	bde_ui_free(say.u);
	bde_close(say.win);
	while (say.n > 0)
		free(say.lines[--say.n]);
	memset(&say, 0, sizeof(say));
	ui.in_page = false;
}

static void
say_open(struct tab *t)
{
	struct reader r = t->said->r;
	const char *s, *with;
	struct url from;

	say.kind = get_num(&r, 0, 2);
	s = get_line(&r);
	with = get_line(&r);
	/* Break the text into lines. */
	while (*s != '\0' && say.n < COUNT(say.lines)) {
		size_t len = strcspn(s, "\n"), k = 0, last = 0;

		while (k < len) {
			size_t to = k + 1;

			while (to < len && s[to] != ' ')
				to++;
			if (to > 1000 || font_width(s, (int)to, &bar_style) >
			    SAY_W - 40)
				break;
			k = last = to;
		}
		if (last == 0)		/* a word that's too long */
			for (last = len < 1000 ? len : 1000; last > 1 &&
			    (font_width(s, (int)last, &bar_style) > SAY_W - 40
			    || ((uint8_t)s[last] & 0xc0) == 0x80); last--)
				;
		say.lines[say.n++] = xstrndup(s, last);
		s += last;
		while (*s == ' ')
			s++;
		if (*s == '\n')
			s++;
	}
	snprintf(say.typed, sizeof(say.typed), "%s", with);
	say.h = 40 + say.n * SAY_LINE + (say.kind == 2 ? 44 : 0) + 60;
	say.cell = t->cell;
	say.more = t->says > 1;
	say.win = bde_open(ui.b, url_split(t->url, &from) && from.host[0] !=
	    '\0' ? from.host : "This page", SAY_W, say.h, BDE_FIXED);
	say.u = bde_ui_new(say.win);
}

static void
say_event(const struct bde_event *e)
{
	bool done = false, no = false, never = false;
	struct tab *t;
	int i;

	if (e->type == BDE_CLOSE || (e->type == BDE_KEY && e->key == 27)) {
		say_end(NULL);
		return;
	}
	if (e->type == BDE_KEY && e->key == '\r')
		done = true;
	else if (bde_ui_begin(say.u, e)) {
		for (i = 0; i < say.n; i++)
			bde_ui_label(say.u, 20, 36 + i * SAY_LINE, SAY_W - 40,
			    say.lines[i], 14, 0, ui.look.ink);
		if (say.kind == 2 && (bde_ui_field(say.u, 20, 34 + say.n *
		    SAY_LINE, SAY_W - 40, say.typed, sizeof(say.typed), "") &
		    BDE_UI_ENTER) != 0)
			done = true;
		if (bde_ui_main(say.u, SAY_W - 110, say.h - 46, 90, "OK"))
			done = true;
		if (say.kind != 0 && bde_ui_button(say.u, SAY_W - 210, say.h -
		    46, 90, "Cancel"))
			no = true;
		if (say.more && bde_ui_button(say.u, 20, say.h - 46, 150,
		    "No more of these"))
			never = true;
		bde_ui_end(say.u);
	}
	if (never && (t = tab_of_cell(say.cell)) != NULL)
		tab_top(t)->hush = true;
	if (done)
		say_end(say.typed);
	else if (no || never)
		say_end(NULL);
}

/* Open one when the tab is looked at, and shut it when the page is gone. */
static void
say_check(void)
{
	struct tab *t = tab_of_cell(say.cell);

	if (say.win != NULL && t != NULL && t->said != NULL)
		return;
	if (say.win != NULL)
		say_end(NULL);
	t = tab_says(tab());
	if (t != NULL)
		say_open(t);
}

/* ---- Events ---- */

static bool
keys_for_window(const struct bde_event *e)
{
	unsigned m = e->mods & (BDE_CTRL | BDE_ALT | BDE_SHIFT);
	int k = e->plain;

	if (m == BDE_CTRL || m == (BDE_CTRL | BDE_SHIFT)) {
		bool shift = (m & BDE_SHIFT) != 0;

		if (k >= '1' && k <= '9' && !shift) {
			int i = k == '9' ? tabs.n - 1 : k - '1';

			if (i < tabs.n)
				tabs_show(i);
			return true;
		}
		switch (k) {
		case 't':
			command(shift ? CMD_REOPEN : CMD_NEW_TAB);
			return true;
		case 'w':
			command(CMD_SHUT_TAB);
			return true;
		case '\t':
			tabs_show((tabs.cur + (shift ? tabs.n - 1 : 1)) %
			    tabs.n);
			return true;
		case BDE_PAGE_DOWN:
			tabs_show((tabs.cur + 1) % tabs.n);
			return true;
		case BDE_PAGE_UP:
			tabs_show((tabs.cur + tabs.n - 1) % tabs.n);
			return true;
		case 'p':
			command(shift ? CMD_PRIVATE : CMD_PRINT);
			return true;
		case 'n':
			if (!shift)
				break;
			command(CMD_PRIVATE);
			return true;
		case 'j':
			command(CMD_DOWNS);
			return true;
		case ',':
			command(CMD_SETTINGS);
			return true;
		case 'k':
		case 'l':
			bar_focus(true);
			return true;
		case 'r':
			command(CMD_RELOAD);
			return true;
		case 'f':
			find_open();
			return true;
		case 'g':
			tab_next(tab(), shift ? -1 : 1);
			return true;
		case 'd':
			command(CMD_MARK);
			return true;
		case 'h':
			command(CMD_HISTORY);
			return true;
		case 's':
			command(CMD_SAVE);
			return true;
		case 'u':
			command(CMD_SOURCE);
			return true;
		case 'q':
			command(CMD_QUIT);
			return true;
		case '=':
		case '+':
			command(CMD_BIGGER);
			return true;
		case '-':
			command(CMD_SMALLER);
			return true;
		case '0':
			command(CMD_NORMAL);
			return true;
		case 'c':
			command(CMD_COPY);
			return true;
		case 'x':
			command(CMD_CUT);
			return true;
		case 'v':
			command(CMD_PASTE);
			return true;
		}
	}
	if (m == BDE_ALT && (k == BDE_LEFT || k == BDE_RIGHT)) {
		command(k == BDE_LEFT ? CMD_BACK : CMD_NEXT);
		return true;
	}
	if ((m == BDE_ALT && k == 'd') || (m == 0 && k == BDE_F1 + 5)) {
		bar_focus(true);
		return true;
	}
	if (m == BDE_ALT && k == BDE_HOME) {
		command(CMD_HOME);
		return true;
	}
	if (k == BDE_F1) {
		command(CMD_HELP);
		return true;
	}
	if (k == BDE_F1 + 4) {
		command(CMD_RELOAD);
		return true;
	}
	if (k == BDE_F1 + 2) {
		if (!ui.find_open)
			find_open();
		else
			tab_next(tab(), (m & BDE_SHIFT) != 0 ? -1 : 1);
		return true;
	}
	return false;
}

static void
key_tell(const struct bde_event *e, bool up)
{
	struct tab *t = tab_keys(tab());
	struct buf *b;

	if (!t->live || tab_says(tab()) != NULL)
		return;
	b = wire_begin(&t->to, TO_KEY);
	put_int(b, up);
	put_int(b, e->key);
	put_int(b, e->plain);
	put_int(b, e->mods);
	put_int(b, e->repeats);
	wire_end(&t->to);
	tab_ping(t);
}

static void
mouse_tell(const struct bde_event *e, int what)
{
	struct area v = view();

	tab_mouse(tab(), what, e->x - v.x, e->y - v.y, what == MOUSE_DOWN ||
	    what == MOUSE_UP ? e->button : 0, e->clicks, e->mods, e->wheel);
}

static void
leave_page(void)
{
	struct bde_event e = { 0 };

	if (ui.inside)
		mouse_tell(&e, MOUSE_LEAVE);
	ui.inside = false;
}

static void
key(const struct bde_event *e)
{
	struct tab *t = tab();
	struct edit *f;
	float w;
	bool changed;

	if (keys_for_window(e))
		return;
	f = typing(&w);
	if (card_seen() && f == NULL && card.kind == CARD_PRINT && e->key ==
	    '\r') {
		card_use(3);
		return;
	}
	if (card_seen() && f == NULL && (e->key == 27 || card.kind !=
	    CARD_SAVE)) {
		card_drop();
		if (e->key == 27)
			return;
	}
	if (e->key == 27) {
		if (panel_shown() != PANEL_NONE)
			panel_show(PANEL_NONE);
		else if (offer_open())
			offer_shut();
		else if (ui.in_bar)
			bar_focus(false);
		else if (ui.find_open)
			find_shut();
		else {
			tabs.acted = now_ms();
			key_tell(e, false);
			if (tab_busy(t) || tab_stuck(t))
				tab_stop(t);
			bar_fill();
		}
		return;
	}
	if (e->key == '\r' && f != NULL) {
		if (ui.in_bar)
			go_typed((e->mods & BDE_ALT) != 0);
		else
			tab_next(t, (e->mods & BDE_SHIFT) != 0 ? -1 : 1);
		return;
	}
	if (e->key == '\t' && f != NULL) {
		ui.in_bar = ui.in_find = false;
		bar_fill();
		place();
		f = NULL;
	}
	if (f != NULL) {
		if (ui.in_bar && offer_key(e))
			ui.blink = now_ms();
		else if (edit_key(f, e->key, e->plain, e->mods, w, &bar_style,
		    &changed)) {
			typed(f, w, changed);
			if (ui.in_bar && changed)
				offer_look(e->key >= ' ' && e->key != 127 &&
				    e->key < BDE_UP);
		}
		else if ((e->mods & BDE_CTRL) != 0 && e->plain == 'a')
			command(CMD_ALL);
		return;
	}
	tabs.acted = now_ms();
	key_tell(e, false);
}

/* The bar at the side was used: so much down */
static void
side_scroll(float by)
{
	struct tab *t = tab();

	if (t->reel.on)
		reel_by(t, (double)by);
	else
		tab_scroll(t, t->y + by);
}

static void
press(const struct bde_event *e)
{
	struct tab *t = tab();
	struct area f = field(), v = view();
	int hot = hot_at(e->x, e->y), at, high, i;

	ui.hot = hot;
	ui.hot_since = 0;		/* Its name isn't needed any more. */
	if (e->button == 3 && hot == HOT_FIELD) {
		struct bde_item m[] = {
			{ "Cut", "Ctrl+X", CMD_CUT, false, false },
			{ "Copy", "Ctrl+C", CMD_COPY, false, false },
			{ "Paste", "Ctrl+V", CMD_PASTE, false, false },
			{ "Paste and go", NULL, CMD_PASTE_GO, false, false },
		};

		if (!ui.in_bar)
			bar_focus(true);
		bde_menu(ui.win, m, COUNT(m));
		return;
	}
	if (hot < HOT_PANEL || hot >= HOT_PANEL + 100)
		if (panel_shown() != PANEL_NONE && !(hot == HOT_DOWNS &&
		    panel_shown() == PANEL_DOWNS) && !(hot == HOT_LOCK &&
		    panel_shown() == PANEL_SITE))
			panel_show(PANEL_NONE);
	if (hot >= HOT_TAB || hot == HOT_STRIP) {
		if (ui.in_bar)
			bar_focus(false);
		ui.in_strip = e->button == 1;
		strip_press(e, hot);
		return;
	}
	if (e->button == 3 && (hot == HOT_BACK || hot == HOT_NEXT)) {
		past_menu(hot == HOT_BACK ? -1 : 1);
		return;
	}
	if (hot >= HOT_OFFER && hot < HOT_PANEL) {
		offer_take(hot - HOT_OFFER, e->button == 2);
		return;
	}
	if (e->button == 2 && (hot == HOT_BACK || hot == HOT_NEXT)) {
		i = t->at + (hot == HOT_BACK ? -1 : 1);
		if (i >= 0 && i < t->npast)
			tab_new(t->past[i].url, false, NULL);
		return;
	}
	if (hot != HOT_PAGE && e->button != 1)
		return;
	if (hot >= HOT_PANEL) {
		panel_press(hot);
		return;
	}
	if (hot >= HOT_CARD) {
		if (hot > HOT_CARD)
			card_use(hot - HOT_CARD - 1);
		return;
	}
	if (hot > HOT_NONE && hot < HOT_FIELD)
		ease_start(EASE_PRESS + hot, 170);
	if (hot != HOT_FIELD && ui.in_bar)
		bar_focus(false);
	if (hot != HOT_FIND_FIELD && ui.in_find) {
		ui.in_find = false;
		ui.draw = true;
	}
	switch (hot) {
	case HOT_BACK:
		command(CMD_BACK);
		break;
	case HOT_NEXT:
		command(CMD_NEXT);
		break;
	case HOT_RELOAD:
		if (tab_busy(t)) {
			tab_stop(t);
			bar_fill();
		} else
			command(CMD_RELOAD);
		break;
	case HOT_HOME:
		command(CMD_HOME);
		break;
	case HOT_STAR:
		command(CMD_MARK);
		break;
	case HOT_ZOOM:
		command(CMD_NORMAL);
		break;
	case HOT_DOWNS:
		command(CMD_DOWNS);
		break;
	case HOT_LOCK:
		panel_show(panel_shown() == PANEL_SITE ? PANEL_NONE :
		    PANEL_SITE);
		break;
	case HOT_MENU:
		main_menu();
		break;
	case HOT_PLUS:
		ease_start(EASE_PRESS + hot, 170);
		command(CMD_NEW_TAB);
		break;
	case HOT_NOTE:
		if (t->stuck)
			tab_stop(t);
		else
			tab_do(t, DO_LEAVE);
		break;
	case HOT_FIND_UP:
	case HOT_FIND_DOWN:
		tab_next(t, hot == HOT_FIND_UP ? -1 : 1);
		break;
	case HOT_FIND_SHUT:
		find_shut();
		break;
	case HOT_FIELD:
		if (!ui.in_bar) {
			bar_focus(true);
			break;
		}
		edit_click(&ui.bar, (float)(e->x - f.x - 12), 0,
		    (float)(f.w - 46), (float)f.h, &bar_style, (e->mods &
		    BDE_SHIFT) != 0, e->clicks);
		ui.in_field = true;
		ui.blink = now_ms();
		ui.draw = true;
		break;
	case HOT_FIND_FIELD:
		ui.in_find = ui.in_field = true;
		edit_click(&ui.find, (float)(e->x - 18), 0, 260, 28,
		    &bar_style, false, e->clicks);
		ui.blink = now_ms();
		ui.draw = true;
		break;
	case HOT_SCROLL:
		scroll_place(&at, &high);
		if (e->y >= at && e->y < at + high) {
			ui.scrolling = true;
			ui.grab = (float)(e->y - at);
		} else
			side_scroll((float)(e->y < at ? -1 : 1) * (float)v.h *
			    0.9f);
		break;
	case HOT_PAGE:
		if (card_seen() && card.kind != CARD_SAVE)
			card_drop();
		tabs.acted = now_ms();
		/* The button goes up a tenth of a second later. */
		if (e->button != 3 && tab_under(t)->over != NULL &&
		    !t->offline && !ads_blocked(t->url, tab_under(t)->over))
			net_greet(tab_under(t)->over);
		ui.in_page = true;
		place();
		mouse_tell(e, MOUSE_DOWN);
		break;
	}
}

static void
move(const struct bde_event *e)
{
	struct tab *t = tab();
	struct area v = view(), f = field();
	int hot;

	if (ui.scrolling) {
		int at, high;

		scroll_place(&at, &high);
		if (v.h > high)
			tab_scroll(t, ((float)(e->y - v.y) - ui.grab) /
			    (float)(v.h - high) * (t->high - (float)v.h));
		return;
	}
	if (ui.in_strip) {
		strip_move(e->x);
		return;
	}
	if (e->y >= TABS_H)
		strip_leave();
	if (ui.in_field) {
		if (ui.in_bar)
			edit_click(&ui.bar, (float)(e->x - f.x - 12), 0,
			    (float)(f.w - 46), (float)f.h, &bar_style, true,
			    1);
		else
			edit_click(&ui.find, (float)(e->x - 18), 0, 260, 28,
			    &bar_style, true, 1);
		ui.draw = true;
		return;
	}
	hot = hot_at(e->x, e->y);
	if (hot != ui.hot) {
		ui.hot = hot;
		ui.hot_since = now_ms();
		ui.draw = true;
	}
	if (hot == HOT_PAGE || ui.in_page) {
		mouse_tell(e, MOUSE_MOVE);
		ui.inside = true;
	} else
		leave_page();
	tabs.moved = true;
}

static void
wheel(const struct bde_event *e)
{
	int hot = hot_at(e->x, e->y);

	if ((e->mods & BDE_CTRL) != 0)
		zoom_to(tabs.zoom * (e->wheel > 0 ? 1.1f : 1 / 1.1f));
	else if (hot >= HOT_TAB || hot == HOT_STRIP)
		tabs_show((tabs.cur + (e->wheel > 0 ? tabs.n - 1 : 1)) %
		    tabs.n);
	else if (hot == HOT_PAGE)
		mouse_tell(e, MOUSE_WHEEL);
	else if (hot == HOT_SCROLL)
		side_scroll(-e->wheel * 90);
}

static void
look(void)
{
	ui.look = *bde_look(ui.b);
	tabs.dark = ui.look.dark != 0;
	tabs.accent = ui.look.accent;
	tabs.bar = SCROLL_W;
	tabs_look();
	ui.draw = true;
}

static void
event(const struct bde_event *e)
{
	struct edit *f;
	struct image im;
	float w;

	if (say.win != NULL && e->window == say.win) {
		say_event(e);
		return;
	}
	switch (e->type) {
	case BDE_DRAW:
		im = (struct image){ e->image->px, e->image->w, e->image->h,
		    e->image->stride };
		if (im.w != ui.w || im.h != ui.h) {
			ui.w = im.w;
			ui.h = im.h;
			place();
		}
		tabs.beat = false;
		if (reel_step(tab())) {
			tabs.part[0] = tabs.part[1] = 0;
			tabs.part[2] = view().w;
			tabs.part[3] = view().h;
			tabs.some = true;
		}
		tabs.beat = tab()->reel.on && tab()->reel.goes;
		if (!e->fresh && !ui.draw && !ui.whole && !ui.top &&
		    !tabs.some) {
			bde_only(ui.win, 0, 0, 0, 0);
			break;
		}
		if (!e->fresh && !ui.draw && !ui.whole && ui.top && !tabs.some
		    && !panel_over() && !offer_open()) {
			strip_draw(&im);
			draw_bar(&im);
			bde_only(ui.win, 0, 0, im.w, TABS_H + BAR_H);
		} else if (e->fresh || ui.draw || ui.whole || ui.top ||
		    !tabs.some || !draw_some(&im))
			draw(&im);
		ui.draw = ui.whole = ui.top = tabs.some = false;
		break;
	case BDE_CLOSE:
		quit();
		break;
	case BDE_KEY:
		key(e);
		break;
	case BDE_KEY_UP:
		if (!ui.in_bar && !ui.in_find)
			key_tell(e, true);
		break;
	case BDE_MOUSE_DOWN:
		press(e);
		break;
	case BDE_MOUSE_UP:
		if (ui.in_page || (e->button != 1 && hot_at(e->x, e->y) ==
		    HOT_PAGE)) {
			tabs.acted = now_ms();
			mouse_tell(e, MOUSE_UP);
		}
		if (ui.in_strip && e->button == 1)
			strip_release();
		if (e->button == 1)
			ui.in_page = ui.in_field = ui.scrolling = ui.in_strip =
			    false;
		ui.draw = true;
		break;
	case BDE_MOUSE_MOVE:
		move(e);
		break;
	case BDE_MOUSE_LEAVE:
		ui.hot = HOT_NONE;
		ui.hot_since = 0;
		strip_leave();
		leave_page();
		ui.draw = true;
		break;
	case BDE_WHEEL:
		wheel(e);
		break;
	case BDE_FOCUS:
	case BDE_FOCUS_LOST:
		ui.focused = e->type == BDE_FOCUS;
		ui.blink = now_ms();
		ui.draw = true;
		break;
	case BDE_CHOSEN:
		command(e->command);
		break;
	case BDE_PASTED:
		if (e->text == NULL)
			break;
		if (ui.paste_go) {
			ui.paste_go = false;
			edit_set(&ui.bar, e->text);
			offer_shut();
			go_typed(false);
			break;
		}
		if ((f = typing(&w)) != NULL) {
			edit_put(f, e->text, strlen(e->text));
			typed(f, w, true);
			if (ui.in_bar)
				offer_look(false);
		} else
			tab_paste(tab_keys(tab()), e->text);
		break;
	case BDE_LOOK:
		look();
		break;
	default:
		break;
	}
}

/* ---- Running ---- */

static int64_t
sooner(int64_t a, int64_t b)
{
	return a == 0 || (b != 0 && b < a) ? b : a;
}

/* The browser was started once more. */
static void
visit(void)
{
	struct buf data;
	char *url;

	if (!keeper_visit(&url, &data))
		return;
	if (data.n > 0) {
		net_free(tabs.given);
		tabs.given = page_given_data(url, &data);
	}
	buf_free(&data);
	tab_new(*url != '\0' ? url : "about:start", true, NULL);
	free(url);
}

static void
run(const char *url)
{
	char *title = NULL;
	struct bde_event e;
	int pointer = -1;

	if (!tabs_read() || *url != '\0')
		tab_new(*url != '\0' ? url : "about:start", true, NULL);
	else
		tabs_show(tabs.cur);
	while (!ui.quit) {
		static struct pollfd f[4 + KIN_MOST];
		int64_t now, when = 0;
		int i, n, wait = -1, want;
		const char *name;
		float w;

		f[0] = (struct pollfd){ bde_fd(ui.b), POLLIN, 0 };
		f[1] = (struct pollfd){ net_fd(), POLLIN, 0 };
		f[2] = (struct pollfd){ keeper_fd(), POLLIN, 0 };
		f[3] = (struct pollfd){ fonts_fd(), POLLIN, 0 };
		/* All that's there has to be read before waiting. */
		for (;;) {
			if (!bde_next(ui.b, &e, 0))
				return;
			if (e.type == BDE_NOTHING)
				break;
			event(&e);
			if (ui.quit || tabs.n == 0)
				return;
		}
		tabs_network();
		tabs_fonts();
		when = tabs_work();
		if (tabs.n == 0)
			return;
		say_check();
		card_check();
		if (tabs.changed) {
			tabs.changed = false;
			bar_fill();
		}
		place();
		if (tabs.moved) {
			tabs.moved = false;
			want = ui.hot == HOT_FIELD || ui.hot == HOT_FIND_FIELD ||
			    (ui.hot == HOT_PAGE && tab_under(tab())->words) ?
			    BDE_TEXT_POINTER : BDE_ARROW;
			if (want != pointer)
				bde_pointer(ui.win, pointer = want);
		}
		name = settings.private ? "Private window" : tab_title(tab());
		if (title == NULL || strcmp(title, name) != 0) {
			free(title);
			title = xstrdup(name);
			bde_title(ui.win, title);
		}
		when = sooner(when, recall_save(false));
		now = now_ms();
		when = sooner(when, strip_work(now));
		when = sooner(when, ahead_work(now));
		when = sooner(when, panel_work(now));
		when = sooner(when, ease_work(now));
		if (typing(&w) != NULL && ui.focused)
			when = sooner(when, ui.blink + ((now - ui.blink) /
			    BLINK + 1) * BLINK);
		if (ui.draw)
			ui.whole = true;
		if (ui.draw || tabs.some || ui.top || tabs.beat)
			bde_redraw(ui.win);
		ui.draw = false;
		tabs_flush();
		/* Something may have come with all that. */
		if (!bde_next(ui.b, &e, 0))
			return;
		if (e.type != BDE_NOTHING) {
			event(&e);
			if (ui.quit || tabs.n == 0)
				return;
			continue;
		}
		n = 4 + tabs_wait(f + 4, KIN_MOST);
		if (when > 0)
			wait = when > now ? (int)(when - now) : 0;
		if (wait > 60000)
			wait = 60000;
		i = poll(f, (nfds_t)n, wait);
		if (i == 0 && typing(&w) != NULL)
			ui.in_bar ? (ui.top = true) : (ui.draw = true);
		if (f[2].revents != 0)
			visit();
	}
}

/* Without a window: load a page, and write it down as a picture or text. */
static int
alone(const char *url, FILE *o, const char *out, int w, int h, float zoom)
{
	int64_t end = now_ms() + 30000;
	struct tab *t;
	bool late = false;

	tabs.accent = 0xff3b76d6;
	tabs.w = w;
	tabs.h = h;
	tabs.zoom = zoom;
	/* Tests have to look the same everywhere, so this has to be said. */
	for (fonts_ask(0, "list"); fonts_fd() >= 0 && tabs_letters == NULL;
	    tabs_fonts())
		poll(&(struct pollfd){ fonts_fd(), POLLIN, 0 }, 1, -1);
	tab_new(url, true, NULL);
	t = tab();
	while (!tabs.out_done) {
		static struct pollfd f[2 + KIN_MOST];

		f[0] = (struct pollfd){ net_fd(), POLLIN, 0 };
		f[1] = (struct pollfd){ fonts_fd(), POLLIN, 0 };
		poll(f, 2 + (nfds_t)tabs_wait(f + 2, KIN_MOST), 100);
		tabs_fonts();
		tabs_network();
		tabs_work();
		if (now_ms() > end + 20000)
			break;
		if (now_ms() > end && !late) {
			tab_dump(t, true);
			late = true;
		}
		if (t->shut)		/* it's only a file */
			break;
	}
	if (!tabs.out_done || !tabs.out_there) {
		fprintf(stderr, "bryBrowser: nothing came of %s\n", url);
		return 1;
	}
	if (tabs.dump == DUMP_VIEW || tabs.dump == DUMP_ALL)
		fprintf(o, "P6\n%d %d\n255\n", tabs.out_w, tabs.out_h);
	fwrite(tabs.out.p, 1, tabs.out.n, o);
	if (fflush(o) != 0 || (o != stdout && fclose(o) != 0)) {
		perror(out);
		return 1;
	}
	return 0;
}

static void
usage(void)
{
	fprintf(stderr, "usage: bryBrowser [address or file]\n"
	    "       bryBrowser -t address       print its text\n"
	    "       bryBrowser -s file.ppm [-g WxH] [-z zoom] [-a] [-d] address\n"
	    "                                   draw it: -a all of it, "
	    "-d dark\n"
	    "       bryBrowser -s file.pdf address     the same on paper\n"
	    "       bryBrowser -p [address]     a private window\n"
	    "       -j: without scripts, -c: print what they say, -w ms: wait "
	    "for them\n");
	exit(2);
}

int
main(int argc, char **argv)
{
	const char *out = NULL, *url;
	FILE *file;
	char *typed_url, path[4096];
	int c, w = 1000, h = 700, dump = DUMP_TEXT;
	float zoom = 1;

	tabs.after = 300;
	while ((c = getopt(argc, argv, "bts:g:z:adjcw:vp")) != -1)
		switch (c) {
		case 'b':		/* for tests */
			dump = DUMP_BOXES;
			out = "-";
			break;
		case 't':
			out = "-";
			break;
		case 's':
			out = optarg;
			if (dump == DUMP_TEXT)
				dump = DUMP_VIEW;
			break;
		case 'g':
			if (sscanf(optarg, "%dx%d", &w, &h) != 2 || w < 50 ||
			    h < 50 || w > 10000 || h > 10000)
				usage();
			break;
		case 'z':
			zoom = strtof(optarg, NULL);
			if (!(zoom >= 0.2f && zoom <= 5))
				usage();
			break;
		case 'a':
			dump = DUMP_ALL;
			break;
		case 'd':
			tabs.dark = true;
			break;
		case 'p':
			settings.private = true;
			break;
		case 'j':
			settings.no_scripts = true;
			break;
		case 'c':
			tabs.talks = true;
			break;
		case 'w':
			tabs.after = atoi(optarg);
			break;
		case 'v':
			printf("bryBrowser %s\n", VERSION);
			return 0;
		default:
			usage();
		}
	if (dump == DUMP_VIEW && strlen(out) > 4 && strcmp(out + strlen(out) -
	    4, ".pdf") == 0)
		dump = DUMP_PDF;
	url = optind < argc ? argv[optind] : NULL;
	if (settings.private && url == NULL && (url = getenv(HANDS_URL)) !=
	    NULL && !starts(url, "http:") && !starts(url, "https:"))
		url = NULL;
	if (url == NULL && out != NULL)
		usage();
	if (dump == DUMP_ALL && (out == NULL || strcmp(out, "-") == 0))
		dump = DUMP_TEXT;
	tabs.notice = notice;
	tabs.show = tabs_show;
	tabs.ask = card_ask;
	tabs.hear = hear;
	downs_news = down_news;
	tabs_ready();
	/* Pages' processes know what this one does now: nothing yet. */
	cell_nursery(view_run, view_warm);
	if (url != NULL && (*url == '/' || strchr(url, ':') == NULL) && access(url, R_OK) == 0 &&
	    realpath(url, path) != NULL) {
		typed_url = url_of_path(path);
		tabs.given = page_given(typed_url, path);
	} else
		typed_url = url != NULL ? url_typed(url) : NULL;
	if (typed_url == NULL)
		typed_url = xstrdup("");
	if (out != NULL) {
		tabs.dump = dump;
		tabs.ask = NULL;
		file = strcmp(out, "-") == 0 ? stdout : fopen(out, "wb");
		if (file == NULL) {
			perror(out);
			return 1;
		}
		hands_start(false);
		if (getenv("BRYBROWSER_FONTS") != NULL)
			fonts_start(false);
		trace_ready();
		fence_window(NULL);
		net_start();
		return alone(typed_url, file, out, w, h, zoom);
	}
	ui.b = bde_connect("bryBrowser");
	if (ui.b == NULL) {
		fprintf(stderr, "bryBrowser: no desktop: %s\n", strerror(errno));
		return 1;
	}
	hands_start(true);
	fonts_start(true);
	if (!keeper_start(typed_url, tabs.given != NULL ? tabs.given->data.p :
	    "", tabs.given != NULL ? tabs.given->data.n : 0,
	    settings.private))
		return 0;		/* the one that runs has it */
	trace_ready();
	fence_window(NULL);
	recall_load();
	tabs.zoom = settings.zoom;
	net_saves = true;
	net_start();
	fonts_ask(0, "list");
	look();
	ui.w = 1100;
	ui.h = 760;
	ui.win = bde_open(ui.b, "bryBrowser", ui.w, ui.h, 0);
	bde_least(ui.win, 420, 260);
	run(typed_url);
	recall_save(true);
	bde_disconnect(ui.b);
	return 0;
}
