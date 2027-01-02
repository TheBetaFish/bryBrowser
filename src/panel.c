/* SPDX-License-Identifier: 0BSD */
#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cookies.h"
#include "downs.h"
#include "recall.h"

enum {
	TOAST_MS = 3500, TIP_MS = 550, FADE = 140,
	DOWN_H = 52, DOWNS_SHOWN = 7, LINE_H = 34,
};

static enum panel shown;
static char *news;
static int64_t news_since;
static bool tip_there;

void
toast(const char *text)
{
	char *copy = xstrdup(text);

	free(news);
	news = copy;
	news_since = now_ms();
	ui.draw = true;
}

enum panel
panel_shown(void)
{
	return shown;
}

bool
panel_over(void)
{
	return shown != PANEL_NONE || news != NULL || tip_there || lay_any();
}

/* ---- Downloads ---- */

static int
downs_seen(void)
{
	return ndowns < DOWNS_SHOWN ? ndowns : DOWNS_SHOWN;
}

/* ---- About the site ---- */

/* The switches that are about one site */
static struct line {
	const char *text;
	bool on, turns;		/* turns: it's a switch, and no link */
} site_line[4];

static int
site_lines(void)
{
	const char *url = tab()->url;
	static char ads[60];

	if (!starts(url, "http"))
		return 0;
	if (tab()->ads > 0)
		snprintf(ads, sizeof(ads), "Block ads (%d here)", tab()->ads);
	else
		strcpy(ads, "Block ads");
	site_line[0] = (struct line){ ads, ads_off(url), true };
	site_line[1] = (struct line){ "Compatibility mode", compat_for(url),
	    true };
	site_line[2] = (struct line){ "Forget what it keeps here", false,
	    false };
	return 3;
}

void
panel_show(enum panel which)
{
	int i;

	shown = which;
	for (i = 0; i < COUNT(site_line) && which == PANEL_SITE; i++)
		ease_set(EASE_SWITCH + i, i < site_lines() && site_line[i].on);
	ui.draw = true;
}

static struct area
place(void)
{
	struct area v = view(), f = field();
	int w = shown == PANEL_SITE ? 350 : 360;

	w = w < v.w - 16 ? w : v.w - 16;
	if (shown == PANEL_SITE)
		return (struct area){ f.x, f.y + f.h + 4 + ui.rise, w, 86 +
		    (site_lines() > 0 ? site_lines() * LINE_H + 10 : 0) };
	return (struct area){ v.w - w - 8, f.y + f.h + 4 + ui.rise, w, 44 +
	    (ndowns > 0 ? downs_seen() * DOWN_H + 6 : 40) };
}

/* The row that the mouse is over */
static void
row_glow(struct image *im, struct area a, int y, int h, int i)
{
	uint32_t back = fade(ui.look.hover, ease(HOT_PANEL + 1 + i, ui.hot ==
	    HOT_PANEL + 1 + i, 80));

	if (back >> 24 != 0)
		bde_round(bde(im), a.x + 5, y, a.w - 10, h, corner(6), back,
		    back);
}

static void
site_draw(struct image *im, struct area a)
{
	const struct bde_look *l = &ui.look;
	const struct tab *t = tab();
	struct url u;
	bool web = starts(t->url, "http"), host = url_split(t->url, &u) &&
	    u.host[0] != '\0';
	int i;

	label(im, a.x + 16, a.y + 28, a.w - 32, host ? u.host : starts(t->url,
	    "file:") ? "A file on this computer" : "A page of the browser",
	    &bold_style, l->ink);
	icon(im, a.x + 15, a.y + 42, 16, t->secure || !web ?
	    "M6 11H18V20H6ZM8 11V8A4 4 0 0 1 16 8V11" :
	    "M6 11H18V20H6ZM8 11V8A4 4 0 0 1 15 6", web && !t->secure ?
	    0xffd9534f : l->soft);
	if (web && !t->secure && starts(t->url, "https:")) {
		label(im, a.x + 38, a.y + 55, a.w - 52, "Nothing came from "
		    "there.", &small_style, l->soft);
		web = false;
	} else
		label(im, a.x + 38, a.y + 55, a.w - 52, !web ? t->offline ?
	    "It can't use the internet or other files" :
	    "Nothing of it comes from the internet" : t->secure ?
	    "Nobody on the way can read or change it" :
	    "Others on the way can read and change it", &small_style, l->soft);
	label(im, a.x + 38, a.y + 73, a.w - 52, !web ? "" : t->secure ?
	    "That says nothing about who runs it." : "Don't type passwords "
	    "here.", &small_style, l->soft);
	for (i = 0; i < site_lines(); i++) {
		int y = a.y + 86 + i * LINE_H, x = a.x + a.w - 52;
		float on;

		row_glow(im, a, y, LINE_H, i);
		label(im, a.x + 16, y + 22, a.w - 80, site_line[i].text,
		    &bar_style, l->ink);
		if (!site_line[i].turns)
			continue;
		on = ease(EASE_SWITCH + i, site_line[i].on, 140);
		bde_round(bde(im), x, y + 8, 34, 18, 9, mix(l->line, l->accent,
		    on), mix(l->line, l->accent, on));
		bde_round(bde(im), x + 2 + (int)lroundf(16 * on), y + 10, 14,
		    14, 7, 0xffffffff, 0xffffffff);
	}
}

static void
downs_draw(struct image *im, struct area a)
{
	const struct bde_look *l = &ui.look;
	int i, n = downs_seen();

	label(im, a.x + 16, a.y + 27, 200, "Downloads", &bold_style, l->ink);
	if (ndowns == 0)
		label(im, a.x + 16, a.y + 58, a.w - 32, "There are none yet.", &small_style, l->soft);
	else {
		if (ui.hot == HOT_PANEL + 90)
			bde_round(bde(im), a.x + a.w - 64, a.y + 9, 54, 26,
			    corner(6), l->hover, l->hover);
		label(im, a.x + a.w - 54, a.y + 27, 50, "Clear", &small_style,
		    l->soft);
	}
	for (i = 0; i < n; i++) {
		const struct down *d = &downs[ndowns - 1 - i];
		int y = a.y + 40 + i * DOWN_H, x = a.x + a.w - 38;
		char say[200];

		row_glow(im, a, y, DOWN_H, i);
		icon(im, a.x + 15, y + 15, 20, d->is == DOWN_FAILED || d->is ==
		    DOWN_STOPPED ? "M12 3A9 9 0 1 0 12 21A9 9 0 1 0 12 3M12 "
		    "7V13M12 16V17" : "M6 3H14L19 8V21H6ZM14 3V8H19", d->is ==
		    DOWN_FAILED ? 0xffd9534f : l->soft);
		label(im, a.x + 46, y + 21, a.w - 92, d->name, &bar_style,
		    l->ink);
		down_say(d, say, sizeof(say));
		label(im, a.x + 46, y + 39, a.w - 92, say, &small_style,
		    l->soft);
		if (d->is != DOWN_COMES)
			continue;
		if (d->size > 0) {
			int w = a.w - 92, part = (int)((double)w *
			    (double)(d->got < d->size ? d->got : d->size) /
			    (double)d->size);

			bde_fill(bde(im), a.x + 46, y + DOWN_H - 7, w, 3,
			    l->line);
			bde_fill(bde(im), a.x + 46, y + DOWN_H - 7, part, 3,
			    l->accent);
		}
		if (ui.hot == HOT_PANEL + 50 + i)
			bde_round(bde(im), x, y + 13, 26, 26, corner(6),
			    l->line, l->line);
		icon(im, x + 6, y + 19, 14, "M5 5L19 19M19 5L5 19", l->ink);
	}
}

int
panel_hot(int x, int y)
{
	struct area a = place();
	int i;

	if (shown == PANEL_NONE || x < a.x || x >= a.x + a.w || y < a.y || y >=
	    a.y + a.h)
		return HOT_NONE;
	if (shown == PANEL_SITE) {
		i = (y - a.y - 86) / LINE_H;
		return y >= a.y + 86 && i < site_lines() ? HOT_PANEL + 1 + i :
		    HOT_PANEL;
	}
	if (y < a.y + 40)
		return ndowns > 0 && x >= a.x + a.w - 64 && x < a.x + a.w - 10
		    ? HOT_PANEL + 90 : HOT_PANEL;
	i = (y - a.y - 40) / DOWN_H;
	if (i >= downs_seen())
		return HOT_PANEL;
	return x >= a.x + a.w - 42 && downs[ndowns - 1 - i].is == DOWN_COMES ?
	    HOT_PANEL + 50 + i : HOT_PANEL + 1 + i;
}

/* What the browser can show itself, it shows. The rest stays where it is:
 * nothing that came from the internet is started from here. */
static void
down_open(const struct down *d)
{
	static const char *const ours[] = { ".html", ".htm", ".txt", ".png",
	    ".jpg", ".jpeg", ".gif", ".webp", ".avif", ".svg", ".bmp", ".ico", ".webm",
	    ".mp3", ".m4a", ".ogg", ".opus", ".flac", ".wav", ".mp4", ".xml",
	    ".json", ".css", ".js" };
	const char *end = strrchr(d->name, '.'), *home = getenv("HOME");
	char *path, *url;
	int i;

	for (i = 0; end != NULL && i < COUNT(ours) && !same(end, ours[i]); i++)
		;
	if (d->is != DOWN_THERE)
		return;
	if (end == NULL || i == COUNT(ours) || home == NULL) {
		toast("It's in the folder Downloads.");
		return;
	}
	path = xprintf("%s/Downloads/%s", home, d->name);
	url = url_of_path(path);
	panel_show(PANEL_NONE);
	tab_new(url, true, NULL);
	free(url);
	free(path);
}

void
panel_press(int hot)
{
	int i = hot - HOT_PANEL;
	struct url u;

	if (i <= 0)
		return;
	ui.draw = true;
	if (shown == PANEL_SITE) {
		if (i == 1)
			command(CMD_ADS);
		else if (i == 2)
			command(CMD_COMPAT);
		else if (url_split(tab()->url, &u) && u.host[0] != '\0') {
			char *host = xstrdup(site_of(u.host));
			struct buf b = { 0 };

			buf_str(&b, "about:sites?forget=");
			url_escape(&b, host, strlen(host), true);
			panel_show(PANEL_NONE);
			tab_new(b.p, true, NULL);
			buf_free(&b);
			free(host);
		}
		return;
	}
	if (i == 90) {
		downs_clear();
		if (ndowns == 0)
			panel_show(PANEL_NONE);
	} else if (i >= 50 && i - 50 < ndowns)
		down_stop(&downs[ndowns - 1 - (i - 50)]);
	else if (i - 1 < ndowns)
		down_open(&downs[ndowns - 1 - (i - 1)]);
}

/* ---- The names of buttons ---- */

static const char *
tip(int *x, int *y)
{
	static const struct { int hot; const char *text; } tips[] = {
		{ HOT_BACK, "Back (right click: further)" },
		{ HOT_NEXT, "Forward (right click: further)" },
		{ HOT_RELOAD, "Load again (F5)" },
		{ HOT_HOME, "Start page (Alt+Home)" },
		{ HOT_STAR, "Bookmark (Ctrl+D)" },
		{ HOT_ZOOM, "Back to the normal size (Ctrl+0)" },
		{ HOT_LOCK, "About this site" },
		{ HOT_DOWNS, "Downloads (Ctrl+J)" },
		{ HOT_MENU, "Menu" }, { HOT_PLUS, "New tab (Ctrl+T)" },
	};
	struct area f = field();
	int i;

	*y = TABS_H + BAR_H + 3;
	if (ui.hot >= HOT_TAB && ui.hot < HOT_SHUT && ui.hot - HOT_TAB <
	    tabs.n) {
		struct tab *t = tabs.tab[ui.hot - HOT_TAB];

		*x = (int)t->sx;
		return tab_title(t);
	}
	for (i = 0; i < COUNT(tips) && tips[i].hot != ui.hot; i++)
		;
	if (i == COUNT(tips))
		return NULL;
	*x = ui.hot <= HOT_HOME ? 6 + (ui.hot - HOT_BACK) * 34 : ui.hot ==
	    HOT_LOCK ? f.x : ui.hot == HOT_PLUS ? (int)(tabs.tab[tabs.n - 1]->sx
	    + tabs.tab[tabs.n - 1]->sw) : ui.w;
	return tips[i].text;
}

static const char *
tip_place(struct area *a)
{
	int x, y, w;
	const char *text = tip(&x, &y);

	if (text == NULL)
		return NULL;
	w = (int)font_width(text, (int)strlen(text), &small_style) + 20;
	w = w > 420 ? 420 : w;
	x = x + w > ui.w - 6 ? ui.w - 6 - w : x;
	x = x < 6 ? 6 : x;
	*a = (struct area){ x, y + ui.rise, w, 27 };
	return text;
}

static void
tip_draw(struct image *im)
{
	struct area a;
	const char *text = tip_place(&a);

	box(im, a);
	label(im, a.x + 10, a.y + 18, a.w - 18, text, &small_style,
	    ui.look.ink);
}

/* ---- All of it ---- */

static void
shown_draw(struct image *im)
{
	struct area a = place();

	box(im, a);
	if (shown == PANEL_SITE)
		site_draw(im, a);
	else
		downs_draw(im, a);
}

void
panel_draw(struct image *im)
{
	struct area a = { 0 }, v = view();
	int w, y;

	lay(im, LAY_PANEL, shown != PANEL_NONE, place(), -8, shown_draw);
	if (news != NULL) {
		int64_t age = now_ms() - news_since, left = TOAST_MS - age;
		float up = fminf((float)(age < left ? age : left) / FADE, 1);

		w = (int)font_width(news, (int)strlen(news), &bar_style) + 33;
		w = w > v.w - 40 ? v.w - 40 : w;
		y = v.y + v.h - (int)(54 * fmaxf(up, 0) * (2 - fmaxf(up, 0)));
		bde_round(bde(im), (v.w - w) / 2, y, w, 38, corner(8),
		    0xf0303236, 0xf0303236);
		label(im, (v.w - w) / 2 + 16, y + 24, w - 32, news, &bar_style,
		    0xffffffff);
	}
	lay(im, LAY_TIP, tip_there && tip_place(&a) != NULL, a, -3, tip_draw);
}

int64_t
panel_work(int64_t now)
{
	int64_t when = 0;
	float part;
	int x, y;
	bool tips = ui.hot_since != 0 && now - ui.hot_since >= TIP_MS &&
	    shown == PANEL_NONE && !ui.in_bar && tip(&x, &y) != NULL;

	if (tips != tip_there) {
		tip_there = tips;
		ui.draw = true;
	}
	if (ui.hot_since != 0 && !tips && now - ui.hot_since < TIP_MS)
		when = ui.hot_since + TIP_MS;
	if (news != NULL) {
		int64_t age = now - news_since, next;

		if (age >= TOAST_MS) {
			free(news);
			news = NULL;
			ui.draw = true;
		} else {
			if (age < FADE + 20 || age > TOAST_MS - FADE)
				ui.draw = true;
			next = age < FADE + 20 || age >= TOAST_MS - FADE ? now +
			    12 : news_since + TOAST_MS - FADE + 1;
			when = when == 0 || next < when ? next : when;
		}
	}
	if (downs_coming(&part) > 0) {
		static int64_t last;

		if (now - last >= 200) {
			last = now;
			if (shown == PANEL_DOWNS)
				ui.draw = true;
			else
				ui.top = true;
		}
		when = when == 0 || last + 200 < when ? last + 200 : when;
	}
	return when;
}
