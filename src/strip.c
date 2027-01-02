/* SPDX-License-Identifier: 0BSD */
#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kin.h"
#include "recall.h"
#include "speaker.h"

enum {
	WIDE = 230, NARROW = 44, START = 6, END = 40, WORD = 66,
	SEEN = 64, GHOSTS = 6, GHOST_MS = 140,
};
enum { TAB_HOT, TAB_ON, TAB_SHUT, TAB_PARTS = 4 };

static struct {
	int keep_w;		/* while the mouse closes one after the other */
	int from;		/* so much is off to the left */
	int id;			/* the tab that's held, or 0 */
	float grab;
	int pressed_x;
	bool pulled;		/* it's moved by now */
	int64_t then;
	int was_w;		/* the window's width */
	bool spins;
	float end;		/* where the button for a new one is */
	/* Where they were. One that's gone stays as a ghost for a moment. */
	struct seen { int id; float x, w; int64_t gone; } seen[SEEN],
	    ghost[GHOSTS];
	int nseen, nghosts;
} s;

static int
room(void)
{
	return ui.w - START - END - (settings.private ? WORD : 0);
}

static int
wide(void)
{
	int w = room() / (tabs.n > 0 ? tabs.n : 1);

	w = w > WIDE ? WIDE : w < NARROW ? NARROW : w;
	return s.keep_w > 0 && s.keep_w < w ? s.keep_w : w;
}

static float
place_of(int i)
{
	return (float)(START + i * wide() - s.from);
}

static bool
sounds(struct tab *top)
{
	struct tab *t;

	for (t = top; t != NULL; t = tab_next_in(top, t))
		if (t->voices != NULL && speaker_plays(t->voices))
			return true;
	return false;
}

static int
index_of(int id)
{
	int i;

	for (i = 0; i < tabs.n; i++)
		if (tabs.tab[i]->id == id)
			return i;
	return -1;
}

static bool
ghosts_work(int64_t now, bool none)
{
	int i, n = 0;

	for (i = 0; i < s.nghosts; i++)
		if (now - s.ghost[i].gone < GHOST_MS && !none)
			s.ghost[n++] = s.ghost[i];
	if (n != s.nghosts)
		ui.top = true;
	s.nghosts = n;
	for (i = 0; i < s.nseen; i++)
		if (index_of(s.seen[i].id) < 0 && s.nghosts < GHOSTS && !none) {
			s.ghost[s.nghosts] = s.seen[i];
			s.ghost[s.nghosts++].gone = now;
		}
	s.nseen = tabs.n < SEEN ? tabs.n : SEEN;
	for (i = 0; i < s.nseen; i++)
		s.seen[i] = (struct seen){ tabs.tab[i]->id, tabs.tab[i]->sx,
		    tabs.tab[i]->sw, 0 };
	return s.nghosts > 0;
}

int64_t
strip_work(int64_t now)
{
	float by = 1 - expf(-(float)(now - s.then) / 45);
	int w = wide(), i, all = tabs.n * w, left;
	bool snap = s.was_w != ui.w || s.then == 0 || settings.still, moves,
	    spins = false, ears = false;
	float end;

	moves = ghosts_work(now, snap);
	s.then = now;
	s.was_w = ui.w;
	/* The one that's shown has to be seen. */
	left = s.from;
	if (all <= room())
		s.from = 0;
	else {
		if (tabs.cur * w - s.from < 0)
			s.from = tabs.cur * w;
		if ((tabs.cur + 1) * w - s.from > room())
			s.from = (tabs.cur + 1) * w - room();
		if (s.from > all - room())
			s.from = all - room();
	}
	if (left != s.from)
		moves = true;
	for (i = 0; i < tabs.n; i++) {
		struct tab *t = tabs.tab[i];
		float x = place_of(i);
		bool was = t->loud;

		if (t->sw == 0) {		/* a new one grows */
			t->sx = x;
			t->sw = snap ? (float)w : (float)w * 0.4f;
		}
		if (s.pulled && t->id == s.id) {
			if (t->sw != (float)w)
				t->sw = (float)w;
		} else if (snap || (fabsf(t->sx - x) < 0.6f && fabsf(t->sw -
		    (float)w) < 0.6f)) {
			if (t->sx != x || t->sw != (float)w)
				ui.top = true;
			t->sx = x;
			t->sw = (float)w;
		} else {
			t->sx += (x - t->sx) * by;
			t->sw += ((float)w - t->sw) * by;
			moves = true;
		}
		spins = spins || tab_busy(t);
		t->loud = sounds(t);
		ears = ears || t->loud;
		if (was != t->loud)
			ui.top = true;
	}
	end = (float)(START + tabs.n * w - s.from);
	if (snap || fabsf(s.end - end) < 0.6f) {
		ui.top = ui.top || s.end != end;
		s.end = end;
	} else {
		s.end += (end - s.end) * by;
		moves = true;
	}
	if (spins || s.spins || moves)
		ui.top = true;
	s.spins = spins;
	return moves ? now + 12 : spins ? now + 40 : ears ? now + 500 : 0;
}

/* Something that turns while it loads */
static void
spin(struct image *im, int x, int y, bool waits, uint32_t color)
{
	struct shape a = { 0 }, b = { 0 };
	struct fill f = { .color = color };
	float turn = (float)(now_ms() % 900) / 900 * 2 * (float)M_PI * (waits ?
	    -1 : 1), c = cosf(turn) * 0.72f, d = sinf(turn) * 0.72f, m[6] = {
	    c, d, -d, c, (float)x + 8, (float)y + 8 };
	static const char part[] = "M0 -9A9 9 0 1 1 -9 0";

	shape_path(&a, part, strlen(part));
	shape_stroke(&a, &b, 2.6f, true, false, true);
	shape_turn(&b, m);
	shape_fill(im, &b, false, &f, 1);
	shape_free(&a);
	shape_free(&b);
}

bool
site_icon(struct image *im, const uint32_t *px, int x, int y)
{
	int i, k, c;

	if (px == NULL)
		return false;
	for (i = 0; i < 16; i++)
		for (k = 0; k < 16; k++) {
			const uint32_t *p = px + i * 2 * 32 + k * 2;
			uint32_t sum[4] = { 0 }, v = 0;

			if (x + k < 0 || x + k >= im->w || y + i < 0 || y + i >=
			    im->h)
				continue;
			for (c = 0; c < 4; c++) {
				sum[c] = (p[0] >> 8 * c & 255) + (p[1] >> 8 *
				    c & 255) + (p[32] >> 8 * c & 255) + (p[33]
				    >> 8 * c & 255) + 2;
				v |= sum[c] / 4 << 8 * c;
			}
			c = (y + i) * im->stride + x + k;
			im->px[c] = over(im->px[c], v, 255);
		}
	return true;
}

static void
draw_one(struct image *im, int i, const struct bde_look *l)
{
	struct tab *t = tabs.tab[i];
	int x = (int)lroundf(t->sx), w = (int)lroundf(t->sw), at = x + 11,
	    right, y = (TABS_H - 16) / 2 + 2;
	bool on = i == tabs.cur, hot = ui.hot == HOT_TAB + i || ui.hot ==
	    HOT_SHUT + i || ui.hot == HOT_SOUND + i, shut = (w > 90 && hot) ||
	    (on && w > 60), small = w < 60;
	const char *title = tab_title(t);
	struct image part = *im;
	int id = EASE_TAB + t->id * TAB_PARTS;
	float is = ease(id + TAB_ON, on, 110), over = ease(id + TAB_HOT, hot,
	    90);
	uint32_t back = fade(l->panel_top, is), ink = mix(l->soft, l->ink, is);

	if (x + w <= 0 || x >= im->w || w < 12)
		return;
	if (x + w < part.w)
		part.w = x + w;
	if (is < 1 && over > 0)
		bde_round(bde(&part), x + 1, 6, w - 4, TABS_H - 10, corner(7),
		    fade(l->hover, over * (1 - is)), fade(l->hover, over * (1 -
		    is)));
	if (is > 0) {
		bde_round(bde(&part), x, 5, w - 2, TABS_H + 6, corner(8), back,
		    back);
		/* Each tab of a lot of them still has a line at its side. */
		bde_outline(bde(&part), x, 5, w - 2, TABS_H + 6, corner(8), 1,
		    fade(l->line, is));
	}
	if (!on && !hot && i + 1 != tabs.cur && ui.hot != HOT_TAB + i + 1)
		bde_fill(bde(&part), x + w - 2, 12, 1, 14, l->line);
	if (small)
		at = x + (w - 2 - 16) / 2;
	if (shut && small)
		;
	else if (tab_busy(t))
		spin(&part, at, y, t->loading != NULL, t->loading != NULL ?
		    l->soft : l->accent);
	else if (!site_icon(&part, icon_for(t->url), at, y)) {
		const char *u = t->url;

		icon(&part, at, y, 16, starts(u, "about:start") || starts(u,
		    "about:blank") ? "M4 11L12 4 20 11M6 10V20H18V10" : starts(u,
		    "about:history") ? "M12 3A9 9 0 1 1 3 12M12 7V12L16 14M3 5V9H7"
		    : starts(u, "about:settings") ? "M4 7H13M19 7H20M4 17H5M11 "
		    "17H20M16 4A3 3 0 1 0 16 10A3 3 0 1 0 16 4M8 14A3 3 0 1 0 "
		    "8 20A3 3 0 1 0 8 14" : starts(u, "file:") || starts(u,
		    "about:") || starts(u, "view-source:") ?
		    "M6 3H14L19 8V21H6ZM14 3V8H19" : "M12 3A9 9 0 1 0 12 21"
		    "A9 9 0 1 0 12 3M3 12H21M12 3C7 8 7 16 12 21C17 16 17 8 12 "
		    "3", ink);
	}
	right = x + w - 12 - (shut ? 18 : 0);
	if ((t->loud || t->muted) && !small) {
		int sx = right - 18;

		if (ui.hot == HOT_SOUND + i)
			bde_round(bde(&part), sx - 2, y - 2, 20, 20, corner(5),
			    l->line, l->line);
		icon(&part, sx, y, 16, t->muted ? "M4 9V15H8L13 19V5L8 9ZM17 9"
		    "L21 15M21 9L17 15" : "M4 9V15H8L13 19V5L8 9ZM16 9C18 11 18 "
		    "13 16 15M18 6C22 10 22 14 18 18", l->soft);
		right -= 22;
	}
	if (t->loading != NULL && t->npast == 0)
		title = t->going != NULL && !starts(t->going, "about:") ?
		    strip_scheme(t->going) : "Loading...";
	else if (strcmp(title, "about:blank") == 0)
		title = "New tab";
	if (!small)
		label(&part, at + 23, 24, right - at - 23, title, &small_style,
		    ink);
	if (shut) {
		int sx = small ? x + (w - 2 - 18) / 2 : x + w - 27;

		over = ease(id + TAB_SHUT, ui.hot == HOT_SHUT + i, 80);
		back = fade(l->line, over);
		if (over > 0)
			bde_round(bde(&part), sx, y - 1, 18, 18, corner(5),
			    back, back);
		icon_turned(&part, sx + 3, y + 2, 12, "M5 5L19 19M19 5L5 19",
		    fade(l->ink, fmaxf(is, ease(id + TAB_HOT, hot, 90))), 1 +
		    0.12f * over, 0);
	}
}

void
strip_draw(struct image *im)
{
	struct bde_look mine = ui.look;
	const struct bde_look *l = &mine;
	int held = s.pulled ? index_of(s.id) : -1, i, end;
	float over;
	struct image part = *im;

	/* A private window can't be mistaken for another. */
	if (settings.private) {
		mine.soft = 0xffc3b5e8;
		mine.ink = 0xffffffff;
		mine.hover = 0x30ffffff;
		mine.line = 0x50ffffff;
		mine.panel_top = 0xff6a4fa8;
		mine.panel_bottom = 0xff3b2a66;
	}
	bde_shade(bde(im), 0, 0, ui.w, TABS_H, l->panel_bottom,
	    l->panel_bottom);
	if (START + room() < part.w)
		part.w = START + room();
	for (i = 0; i < s.nghosts; i++) {
		const struct seen *g = &s.ghost[i];
		float left = 1 - (float)(now_ms() - g->gone) / GHOST_MS;
		uint32_t c = fade(l->panel_top, fmaxf(left, 0) * 0.8f);
		int in = (int)((1 - fmaxf(left, 0)) * 5);

		if (left > 0 && g->w > 20)
			bde_round(bde(&part), (int)g->x + in, 5 + in, (int)g->w
			    - 2 - 2 * in, TABS_H + 6, corner(8), c, c);
	}
	for (i = 0; i < tabs.n; i++)
		if (i != tabs.cur && i != held)
			draw_one(&part, i, l);
	if (tabs.cur != held)
		draw_one(&part, tabs.cur, l);
	if (held >= 0)
		draw_one(&part, held, l);
	end = (int)lroundf(s.end);
	if (end > START + room())
		end = START + room();
	over = ease(HOT_PLUS, ui.hot == HOT_PLUS, 90);
	if (over > 0)
		bde_round(bde(im), end + 3, 6, 26, 26, corner(6), fade(l->hover,
		    over), fade(l->hover, over));
	icon_turned(im, end + 8, 11, 16, "M12 4V20M4 12H20", l->ink, 1 - 0.2f *
	    ease_wave(EASE_PRESS + HOT_PLUS), 0);
	if (settings.private)
		label(im, ui.w - 62, 24, 60, "Private", &small_style, l->soft);
}

int
strip_hot(int x, int y)
{
	int w = wide(), i, in, end = START + tabs.n * w - s.from;

	(void)y;
	if (end > START + room())
		end = START + room();
	if (x >= end)
		return x < end + 32 ? HOT_PLUS : HOT_STRIP;
	i = (x - START + s.from) / w;
	if (x < START || i >= tabs.n)
		return HOT_STRIP;
	in = x - START + s.from - i * w;
	if (w < 60)
		return HOT_TAB + i;
	if (in >= w - 28 && in < w - 5 && (w > 90 || i == tabs.cur))
		return HOT_SHUT + i;
	if ((tabs.tab[i]->loud || tabs.tab[i]->muted) && in >= w - 52 && in < w
	    - 28)
		return HOT_SOUND + i;
	return HOT_TAB + i;
}

static void
hush(struct tab *top)
{
	struct tab *t;

	top->muted = !top->muted;
	for (t = top; t != NULL; t = tab_next_in(top, t)) {
		t->muted = top->muted;
		if (t->voices != NULL)
			speaker_hush(t->voices, top->muted);
	}
	ui.top = true;
}

void
strip_shut(int i)
{
	/* The next one comes under the mouse, where it can be closed. */
	s.keep_w = i < tabs.n - 1 ? wide() : 0;
	tab_shut(i);
}

void
strip_press(const struct bde_event *e, int hot)
{
	int i = hot >= HOT_SOUND ? hot - HOT_SOUND : hot >= HOT_SHUT ? hot -
	    HOT_SHUT : hot - HOT_TAB;

	if (hot == HOT_STRIP) {
		if (e->button == 2 || (e->button == 1 && e->clicks == 2))
			command(CMD_NEW_TAB);
		return;
	}
	if (hot < HOT_TAB || i >= tabs.n)
		return;
	if (e->button == 3)
		strip_menu(i);
	else if (e->button == 2 || hot >= HOT_SOUND + 0) {
		if (e->button == 2)
			strip_shut(i);
		else
			hush(tabs.tab[i]);
	} else if (hot >= HOT_SHUT)
		strip_shut(i);
	else {
		s.id = tabs.tab[i]->id;
		s.pressed_x = e->x;
		s.grab = (float)e->x - tabs.tab[i]->sx;
		s.pulled = false;
		if (i != tabs.cur)
			tabs_show(i);
	}
}

void
strip_move(int x)
{
	int i = index_of(s.id), w = wide(), to;
	struct tab *t;
	float least = START, most = (float)(START + tabs.n * w - s.from - w);

	if (s.id == 0 || i < 0)
		return;
	if (!s.pulled && abs(x - s.pressed_x) < 7)
		return;
	s.pulled = true;
	ui.hot = HOT_NONE;
	t = tabs.tab[i];
	t->sx = fminf(fmaxf((float)x - s.grab, least), most);
	to = (int)((t->sx + (float)w / 2 - START + (float)s.from) / (float)w);
	to = to < 0 ? 0 : to >= tabs.n ? tabs.n - 1 : to;
	while (i != to) {
		int k = i < to ? i + 1 : i - 1;
		struct tab *other = tabs.tab[k];

		tabs.tab[k] = t;
		tabs.tab[i] = other;
		if (tabs.cur == i)
			tabs.cur = k;
		else if (tabs.cur == k)
			tabs.cur = i;
		i = k;
		tabs_changed();
	}
	ui.top = true;
}

void
strip_release(void)
{
	s.id = 0;
	s.pulled = false;
	ui.top = true;
}

/* The mouse has left the tabs. */
void
strip_leave(void)
{
	if (s.keep_w > 0)
		ui.top = true;
	s.keep_w = 0;
}

/* ---- What can be done with one ---- */

void
strip_menu(int i)
{
	struct tab *t = tabs.tab[i];
	struct bde_item m[] = {
		{ "New tab", "Ctrl+T", CMD_TAB_NEW, false, false },
		{ "Load again", NULL, CMD_TAB_RELOAD, false, false },
		{ "Open it twice", NULL, CMD_TAB_TWICE, false, false },
		{ t->muted ? "Sound on" : "Sound off", NULL, CMD_TAB_HUSH,
		    false, false },
		{ NULL, NULL, 0, false, false },
		{ "Close", "Ctrl+W", CMD_TAB_SHUT, false, false },
		{ "Close the others", NULL, CMD_TAB_OTHERS, tabs.n < 2, false },
		{ "Close those to the right", NULL, CMD_TAB_RIGHT, i == tabs.n -
		    1, false },
		{ "Reopen closed tab", "Ctrl+Shift+T", CMD_REOPEN, tabs.nclosed
		    == 0, false },
	};

	ui.menu_strip = t->id;
	bde_menu(ui.win, m, COUNT(m));
}

bool
strip_command(int c)
{
	int i = index_of(ui.menu_strip), k;
	char *url;

	if (c < CMD_TAB_NEW || c > CMD_TAB_RIGHT)
		return false;
	if (i < 0)
		return true;
	switch (c) {
	case CMD_TAB_NEW:
		command(CMD_NEW_TAB);
		break;
	case CMD_TAB_RELOAD:
		tab_wake(tabs.tab[i]);
		tab_reload(tabs.tab[i]);
		break;
	case CMD_TAB_TWICE:
		url = xstrdup(tabs.tab[i]->url);
		tabs_show(i);
		tab_new(url, true, NULL);
		free(url);
		break;
	case CMD_TAB_HUSH:
		hush(tabs.tab[i]);
		break;
	case CMD_TAB_SHUT:
		tab_shut(i);
		break;
	default:
		for (k = tabs.n - 1; k > i; k--)
			tab_shut(k);
		for (k = i - 1; c == CMD_TAB_OTHERS && k >= 0; k--)
			tab_shut(k);
	}
	ui.draw = true;
	return true;
}
