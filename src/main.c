/* SPDX-License-Identifier: 0BSD */
/* A web browser for bryairBSD's desktop: the window, and what's done in it */
#include "font.h"
#include "keeper.h"
#include "world.h"

#include <bde.h>
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum {
	TABS_H = 34, BAR_H = 40, FIND_H = 38, NOTE_H = 28, SCROLL_W = 12,
	TABS_MOST = 100, BLINK = 530, OPTIONS = 20,
};

/* What the mouse can be over, outside of the page */
enum hot {
	HOT_NONE, HOT_BACK, HOT_NEXT, HOT_RELOAD, HOT_HOME, HOT_FIELD, HOT_STAR,
	HOT_MENU, HOT_PLUS, HOT_FIND_FIELD, HOT_FIND_UP, HOT_FIND_DOWN,
	HOT_FIND_SHUT, HOT_SCROLL, HOT_PAGE, HOT_NOTE, HOT_TAB = 1000,
	HOT_SHUT = 2000,
};

enum command {
	CMD_NONE, CMD_BACK, CMD_NEXT, CMD_RELOAD, CMD_NEW_TAB, CMD_SHUT_TAB,
	CMD_REOPEN, CMD_FIND, CMD_BIGGER, CMD_SMALLER, CMD_NORMAL, CMD_SOURCE,
	CMD_SAVE, CMD_MARK, CMD_HOME, CMD_HISTORY, CMD_HELP, CMD_QUIT,
	CMD_LINK_TAB, CMD_LINK_COPY, CMD_LINK_SAVE, CMD_PIC_TAB, CMD_PIC_SAVE,
	CMD_COPY, CMD_PASTE, CMD_CUT, CMD_ALL, CMD_MORE, CMD_SEARCH,
	CMD_SCRIPTS,
	CMD_OPTION = 1000,
};

enum { WHAT_SAVE = 99 };

static struct {
	struct bde *b;
	struct bde_window *win;
	struct bde_look look;
	struct image im;
	int w, h;
	struct page *tab[TABS_MOST];
	int ntabs, cur;
	float zoom;
	char *shut[20];			/* tabs that were closed */
	int nshut;

	struct edit bar, find;
	bool in_bar, in_find, find_open;
	bool focused;			/* the window is in use */
	int hot, x, y;
	bool down, selecting, in_field, scrolling, moved;
	int down_x, down_y;
	float grab;
	char *over;			/* the link under the mouse */
	bool draw;			/* something outside of the page */
	int64_t blink;			/* when it was last typed */

	/* What a menu is about */
	struct doc *menu_doc;
	struct node *menu_node;
	int menu_from;
	struct node *under;		/* where the button went down */
	int64_t acted;			/* the last click or key */
	unsigned buttons;
	struct page *shutting;		/* its script wants it to go */
	char *menu_link, *menu_pic;

	struct { char *url, *title; } *mark;
	int nmarks;
	struct { char *url, *title; } been[500];
	int nbeen;
	bool quit, alone;		/* alone: without a window */
} ui;

static const struct style bar_style = { .font_size = 14, .letter = { .word =
    W_normal } }, small_style = { .font_size = 13, .letter = { .word =
    W_normal } };

static struct page *
page(void)
{
	return ui.tab[ui.cur];
}

static void
notice(const char *text)
{
	if (ui.b != NULL)
		bde_notice(ui.b, text);
	else
		fprintf(stderr, "bryBrowser: %s\n", text);
}

/* ---- Bookmarks and the browser's own pages ---- */

static int
mark_find(const char *url)
{
	int i;

	for (i = 0; i < ui.nmarks; i++)
		if (strcmp(ui.mark[i].url, url) == 0)
			return i;
	return -1;
}

static void
mark_add(const char *url, const char *title, size_t n)
{
	ui.mark = xrealloc(ui.mark, sizeof(*ui.mark) *
	    (size_t)(ui.nmarks + 1));
	ui.mark[ui.nmarks].url = xstrdup(url);
	ui.mark[ui.nmarks++].title = xstrndup(title, n);
}

static void
mark_remove(int i)
{
	free(ui.mark[i].url);
	free(ui.mark[i].title);
	memmove(&ui.mark[i], &ui.mark[i + 1], sizeof(*ui.mark) *
	    (size_t)(--ui.nmarks - i));
}

static void
marks_load(void)
{
	char *all = keeper_marks(), *p = all;

	while (*p != '\0') {
		size_t n = strcspn(p, "\n"), k = strcspn(p, "\t\n");
		char *url = xstrndup(p, k);

		if (*url != '\0' && mark_find(url) < 0 && ui.nmarks < 5000)
			mark_add(url, k < n ? p + k + 1 : url, k < n ? n - k -
			    1 : k);
		free(url);
		p += n + (p[n] == '\n');
	}
	free(all);
}

static void
marks_save(void)
{
	struct buf b = { 0 };
	const char *s;
	int i;

	buf_add(&b, "", 0);
	for (i = 0; i < ui.nmarks; i++) {
		buf_printf(&b, "%s\t", ui.mark[i].url);
		for (s = ui.mark[i].title; *s != '\0'; s++)
			buf_char(&b, *s == '\n' || *s == '\t' ? ' ' : *s);
		buf_char(&b, '\n');
	}
	if (!keeper_save_marks(b.p)) {
		char *why = xprintf("The bookmarks can't be saved: %s",
		    strerror(errno));

		notice(why);
		free(why);
	}
	buf_free(&b);
}

static void
mark_toggle(void)
{
	int i = mark_find(page()->url);

	if (i >= 0)
		mark_remove(i);
	else {
		const char *t = page_title(page());

		mark_add(page()->url, t, strlen(t));
	}
	marks_save();
	ui.draw = true;
}

static void
put_html(struct buf *b, const char *s)
{
	for (; *s != '\0'; s++)
		if (*s == '<')
			buf_str(b, "&lt;");
		else if (*s == '&')
			buf_str(b, "&amp;");
		else if (*s == '"')
			buf_str(b, "&quot;");
		else
			buf_char(b, *s);
}

static void
put_link(struct buf *b, const char *url, const char *title)
{
	struct url u;

	buf_str(b, "<a href=\"");
	put_html(b, url);
	buf_str(b, "\"><b>");
	put_html(b, title);
	buf_str(b, "</b><span>");
	put_html(b, url_split(url, &u) && u.host[0] != '\0' ? u.host : url);
	buf_str(b, "</span></a>");
}

static const char own_css[] = "<!doctype html><meta name=color-scheme "
    "content='light dark'><style>"
    ":root{--line:light-dark(#d8dbe0,#3c3c42);--soft:light-dark(#666,#aaa);"
    "--card:light-dark(#fff,#2a2a2e)}"
    "body{max-width:760px;margin:0 auto;padding:40px 24px;line-height:1.5;"
    "background:light-dark(#f3f5f8,#1c1c1e)}"
    "h1{font-size:28px;margin:0 0 20px}h2{font-size:16px;margin:28px 0 10px;"
    "color:var(--soft)}"
    "form{display:flex;gap:8px;margin:0 0 8px}"
    "input{flex:1;font-size:16px;padding:9px 12px;border-radius:8px}"
    "button{font-size:15px;padding:0 18px;border-radius:8px}"
    ".grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(210px,"
    "1fr));gap:10px}"
    ".grid div{position:relative}"
    ".grid a:first-child{display:block;background:var(--card);border:1px "
    "solid var(--line);border-radius:8px;padding:10px 30px 10px 14px;"
    "text-decoration:none}"
    ".grid b,.grid span{display:block;white-space:nowrap;overflow:hidden;"
    "color:canvastext}.grid span{font-size:13px;color:var(--soft)}"
    ".x{position:absolute;right:8px;top:6px;color:var(--soft);"
    "text-decoration:none}"
    "p{color:var(--soft)}"
    ".list a{display:flex;gap:16px;padding:6px 0;border-bottom:1px solid "
    "var(--line);text-decoration:none}.list b{flex:1;font-weight:normal;"
    "overflow:hidden;white-space:nowrap}.list span{color:var(--soft)}"
    "td{padding:4px 20px 4px 0}td:first-child{white-space:nowrap}"
    "kbd{border:1px solid var(--line);border-radius:4px;padding:1px 6px;"
    "background:var(--card)}</style>";

static char *
own_page(const char *url)
{
	struct buf b = { 0 };
	int i, n = 0;

	buf_str(&b, own_css);
	if (starts(url, "about:unmark?")) {
		i = mark_find(url + 13);
		if (i >= 0) {
			mark_remove(i);
			marks_save();
		}
		url = "about:start";
	}
	if (strcmp(url, "about:start") == 0) {
		buf_str(&b, "<title>New tab</title><h1>bryBrowser</h1>"
		    "<form action='https://html.duckduckgo.com/html/'>"
		    "<input name=q placeholder='Search the web with "
		    "DuckDuckGo'><button>Search</button></form>");
		if (ui.nmarks > 0)
			buf_str(&b, "<h2>Bookmarks</h2><div class=grid>");
		for (i = 0; i < ui.nmarks; i++) {
			buf_str(&b, "<div>");
			put_link(&b, ui.mark[i].url, ui.mark[i].title);
			buf_str(&b, "<a class=x title='Remove' href=\""
			    "about:unmark?");
			put_html(&b, ui.mark[i].url);
			buf_str(&b, "\">&#x2715;</a></div>");
		}
		buf_str(&b, ui.nmarks > 0 ? "</div>" : "<p>Bookmarks will be "
		    "here. Ctrl+D adds the page that's open.");
		if (ui.nbeen > 0)
			buf_str(&b, "<h2>Visited since the start</h2>"
			    "<div class=grid>");
		for (i = ui.nbeen - 1; i >= 0 && n < 6; i--, n++) {
			buf_str(&b, "<div>");
			put_link(&b, ui.been[i].url, ui.been[i].title);
			buf_str(&b, "</div>");
		}
		if (ui.nbeen > 0)
			buf_str(&b, "</div>");
		buf_str(&b, "<p><a href=about:history>History</a> &nbsp; "
		    "<a href=about:help>Help</a>");
	} else if (strcmp(url, "about:history") == 0) {
		buf_str(&b, "<title>History</title><h1>History</h1><p>Only "
		    "since the browser was started. It's gone when you close "
		    "it.</p><div class=list>");
		for (i = ui.nbeen - 1; i >= 0; i--)
			put_link(&b, ui.been[i].url, ui.been[i].title);
		buf_str(&b, "</div>");
	} else if (strcmp(url, "about:help") == 0) {
		static const char *const keys[][2] = {
			{ "Ctrl+L", "Type an address, or words to search for" },
			{ "Ctrl+T, Ctrl+W", "Open a tab, close it" },
			{ "Ctrl+Shift+T", "Open the closed one again" },
			{ "Ctrl+Tab, Ctrl+1 to 9", "Go to another tab" },
			{ "Alt+Left, Alt+Right", "Back and forward" },
			{ "F5, Esc", "Load it again, stop loading" },
			{ "Ctrl+F, F3", "Find words on the page, and the next "
			    "ones" },
			{ "Ctrl+Plus, Ctrl+Minus, Ctrl+0", "Bigger, smaller, "
			    "as it was" },
			{ "Ctrl+D", "Add a bookmark, or remove it" },
			{ "Ctrl+S, Ctrl+U", "Save the page, show its source" },
			{ "Tab, Enter", "Go to the next link or field, use "
			    "it" },
		};

		buf_str(&b, "<title>Help</title><h1>Help</h1><table>");
		for (i = 0; i < COUNT(keys); i++)
			buf_printf(&b, "<tr><td><kbd>%s</kbd><td>%s",
			    keys[i][0], keys[i][1]);
		buf_str(&b, "</table><h2>What it can't do yet</h2><p>There's "
		    "no JavaScript, so pages that are made by scripts stay "
		    "empty. There's no video or sound, and there are no AVIF "
		    "pictures. Cookies are forgotten when you close "
		    "it.<h2>About</h2><p>This is bryBrowser " VERSION ", a "
		    "browser for the bryairBSD desktop, written from scratch.");
	} else if (strcmp(url, "about:blank") == 0) {
		b.n = 0;
		buf_str(&b, "");
	} else {
		buf_free(&b);
		return NULL;
	}
	return b.p;
}

static void
been_add(const char *url, const char *title)
{
	int i;

	for (i = 0; i < ui.nbeen; i++)
		if (strcmp(ui.been[i].url, url) == 0)
			break;
	if (i == ui.nbeen && i == COUNT(ui.been))
		i = 0;
	if (i < ui.nbeen) {
		free(ui.been[i].url);
		free(ui.been[i].title);
		memmove(&ui.been[i], &ui.been[i + 1], sizeof(ui.been[0]) *
		    (size_t)(--ui.nbeen - i));
	}
	ui.been[ui.nbeen].url = xstrdup(url);
	ui.been[ui.nbeen++].title = xstrdup(title);
}

/* ---- Files ---- */

/* The last part of the address, as a file's name */
static char *
name_from(const char *url, const char *type)
{
	struct url u;
	size_t n;
	const char *end, *p;
	char *name;

	if (!url_split(url, &u) || starts(url, "data:"))
		return xstrdup("download");
	end = memchr(u.path, '?', u.path_len);
	end = end != NULL ? end : u.path + u.path_len;
	for (p = end; p > u.path && p[-1] != '/'; p--)
		;
	n = (size_t)(end - p);
	name = n > 0 ? url_unescape(p, n, NULL) : xstrdup(u.host);
	if (type != NULL && strstr(type, "html") != NULL && strstr(name,
	    ".htm") == NULL) {
		char *more = xprintf("%s.html", name);

		free(name);
		name = more;
	}
	return name;
}

static void
save(struct request *r)
{
	char *name, *got, *text;

	if (r->error != NULL && r->data.n == 0) {
		text = xprintf("It can't be saved: %s", r->error);
		notice(text);
		free(text);
		return;
	}
	name = r->name != NULL ? xstrdup(r->name) : name_from(r->final != NULL ?
	    r->final : r->url, r->type);
	buf_add(&r->data, "", 0);
	got = keeper_download(name, r->data.p, r->data.n);
	text = got != NULL ? xprintf("Saved in Downloads: %s", got) :
	    xprintf("%s can't be saved: %s", name, strerror(errno));
	notice(text);
	free(text);
	free(got);
	free(name);
}

static void
save_url(const char *url)
{
	struct request *r = xcalloc(1, sizeof(*r));

	r->url = xstrdup(url);
	r->referrer = xstrdup(page()->url);
	r->what = WHAT_SAVE;
	net_ask(r);
	notice("Saving it...");
}

/* ---- Tabs ---- */

struct area {
	int x, y, w, h;
};

static struct area
view(void)
{
	int top = TABS_H + BAR_H + (page()->scripts ? NOTE_H : 0);
	int bottom = ui.find_open ? FIND_H : 0;

	return (struct area){ 0, top, ui.w - SCROLL_W, ui.h - top - bottom };
}

static bool
on_view(int x, int y)
{
	struct area v = view();

	return x >= v.x && x < v.x + v.w && y >= v.y && y < v.y + v.h;
}

static void
resized(void)
{
	struct area v = view();

	page_size(page(), (float)(v.w > 50 ? v.w : 50), (float)(v.h > 50 ?
	    v.h : 50), ui.zoom);
	ui.draw = true;
}

/* Show the address of the page, unless the user is typing one. */
static void
bar_fill(void)
{
	const char *url = page()->loading != NULL && page()->going != NULL ?
	    page()->going : page()->url;

	if (!ui.in_bar)
		edit_set(&ui.bar, starts(url, "about:start") || starts(url,
		    "about:blank") ? "" : url);
	ui.draw = true;
}

static void
over_set(char *link)
{
	if ((link == NULL) == (ui.over == NULL) && (link == NULL ||
	    strcmp(link, ui.over) == 0)) {
		free(link);
		return;
	}
	free(ui.over);
	ui.over = link;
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

static void
tab_go(int i)
{
	ui.cur = i;
	ui.selecting = ui.in_field = ui.scrolling = false;
	over_set(NULL);
	resized();
	ui.in_bar = false;
	bar_fill();
	if (strcmp(page()->url, "about:start") == 0)
		bar_focus(true);
}

static void
tab_new(const char *url, bool show, const char *from)
{
	struct page *p;
	int at;

	if (ui.ntabs == TABS_MOST) {
		notice("There can't be more tabs.");
		return;
	}
	p = page_new();
	at = ui.ntabs > 0 ? ui.cur + 1 : 0;
	memmove(&ui.tab[at + 1], &ui.tab[at], sizeof(p) * (size_t)(ui.ntabs -
	    at));
	ui.tab[at] = p;
	ui.ntabs++;
	if (from != NULL) {		/* where the link was */
		free(p->url);
		p->url = xstrdup(from);
	}
	p->w = (float)(ui.w - SCROLL_W);
	p->h = (float)(ui.h - TABS_H - BAR_H);
	p->zoom = ui.zoom;
	page_go(p, url, NULL, 0, NULL, from != NULL);
	if (show || ui.ntabs == 1)
		tab_go(at);
	ui.draw = true;
}

static void
tab_shut(int i)
{
	struct page *p = ui.tab[i];

	if (strcmp(p->url, "about:start") != 0 && strcmp(p->url,
	    "about:blank") != 0) {
		if (ui.nshut == COUNT(ui.shut)) {
			free(ui.shut[0]);
			memmove(ui.shut, ui.shut + 1, sizeof(ui.shut[0]) *
			    (size_t)--ui.nshut);
		}
		ui.shut[ui.nshut++] = xstrdup(p->url);
	}
	page_free(p);
	memmove(&ui.tab[i], &ui.tab[i + 1], sizeof(p) * (size_t)(--ui.ntabs -
	    i));
	if (ui.ntabs == 0) {
		ui.quit = true;
		return;
	}
	if (i < ui.cur || ui.cur == ui.ntabs)
		ui.cur--;
	tab_go(ui.cur);
}

/* ---- Drawing what's around the page ---- */

static struct bde_image *
bde(struct image *im)
{
	static struct bde_image to;

	to = (struct bde_image){ im->px, im->w, im->h, im->stride };
	return &to;
}

/* Text that ends in dots if it's too long */
static void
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

static void
icon(struct image *im, int x, int y, int size, const char *path,
    uint32_t color)
{
	struct shape s = { 0 }, t = { 0 };
	struct fill f = { .color = color };
	float by = (float)size / 24, m[6] = { by, 0, 0, by, (float)x,
	    (float)y };

	shape_path(&s, path, strlen(path));
	shape_stroke(&s, &t, 2, true, false, true);
	shape_turn(&t, m);
	shape_fill(im, &t, false, &f, 1);
	shape_free(&s);
	shape_free(&t);
}

static void
tool(struct image *im, int x, enum hot id, const char *path, bool on)
{
	const struct bde_look *l = &ui.look;

	if (ui.hot == (int)id && on)
		bde_round(bde(im), x, TABS_H + 5, 30, 30, 6, l->hover,
		    l->hover);
	icon(im, x + 6, TABS_H + 11, 18, path, on ? l->ink : (l->soft &
	    0xffffff) | 0x60000000);
}

static int
tab_width(void)
{
	int w = (ui.w - 44) / (ui.ntabs > 0 ? ui.ntabs : 1);

	return w > 230 ? 230 : w;
}

/* Where the address field is */
static struct area
field(void)
{
	return (struct area){ 150, TABS_H + 5, ui.w - 150 - 46, 30 };
}

static void
draw_tabs(struct image *im)
{
	const struct bde_look *l = &ui.look;
	int w = tab_width(), i;

	bde_shade(bde(im), 0, 0, ui.w, TABS_H, l->panel_bottom,
	    l->panel_bottom);
	for (i = 0; i < ui.ntabs; i++) {
		int x = 4 + i * w;
		bool on = i == ui.cur, hot = ui.hot == HOT_TAB + i ||
		    ui.hot == HOT_SHUT + i, shut = w > 60 && (on || hot);
		const char *title = ui.tab[i]->loading != NULL &&
		    ui.tab[i]->npast == 0 ? "Loading..." :
		    page_title(ui.tab[i]);
		struct image part = *im;

		if (on)
			bde_round(bde(im), x, 4, w - 2, TABS_H + 6, 7,
			    l->panel_top, l->panel_top);
		else if (hot)
			bde_round(bde(im), x, 4, w - 2, TABS_H - 8, 7,
			    l->hover, l->hover);
		else if (i + 1 != ui.cur && i + 1 < ui.ntabs)
			bde_fill(bde(im), x + w - 2, 11, 1, 14, l->line);
		if (strcmp(title, "about:blank") == 0)
			title = "New tab";
		if (x + w < part.w)
			part.w = x + w;
		label(&part, x + 11, 23, w - 22 - (shut ? 18 : 0), title,
		    &small_style, on ? l->ink : l->soft);
		if (shut) {
			if (ui.hot == HOT_SHUT + i)
				bde_round(bde(im), x + w - 25, 10, 18, 18, 5,
				    l->line, l->line);
			icon(im, x + w - 23, 12, 14, "M6 6L18 18M18 6L6 18",
			    l->ink);
		}
	}
	i = 4 + ui.ntabs * w;
	if (ui.hot == HOT_PLUS)
		bde_round(bde(im), i + 3, 6, 24, 24, 6, l->hover, l->hover);
	icon(im, i + 7, 10, 16, "M12 4V20M4 12H20", l->ink);
}

static void
draw_bar(struct image *im)
{
	const struct bde_look *l = &ui.look;
	struct page *p = page();
	struct area f = field();
	bool marked = mark_find(p->url) >= 0, web = starts(p->url, "http");
	int left = f.x + 12, i, done = 0;

	bde_shade(bde(im), 0, TABS_H, ui.w, BAR_H, l->panel_top,
	    l->panel_bottom);
	bde_fill(bde(im), 0, TABS_H + BAR_H - 1, ui.w, 1, l->line);
	tool(im, 6, HOT_BACK, "M20 12H4M11 5L4 12 11 19", p->at > 0);
	tool(im, 40, HOT_NEXT, "M4 12H20M13 5L20 12 13 19", p->at + 1 <
	    p->npast);
	tool(im, 74, HOT_RELOAD, page_busy(p) ? "M6 6L18 18M18 6L6 18" :
	    "M20 5V10H15M19.5 10A8 8 0 1 0 20 13.5", true);
	tool(im, 108, HOT_HOME, "M4 11L12 4 20 11M6 10V20H18V10", true);
	bde_round(bde(im), f.x, f.y, f.w, f.h, 7, l->field, l->field);
	bde_outline(bde(im), f.x, f.y, f.w, f.h, 7, ui.in_bar ? 2 : 1,
	    ui.in_bar ? l->accent : l->line);
	/* The lock says how it came, not how good it is. */
	if (!ui.in_bar && web) {
		if (p->secure)
			icon(im, left - 3, f.y + 7, 16, "M6 11H18V20H6ZM8 11"
			    "V8A4 4 0 0 1 16 8V11", l->soft);
		else {
			label(im, left, f.y + 20, 90, "Not secure",
			    &small_style, 0xffd9534f);
			left += (int)font_width("Not secure", 10,
			    &small_style) - 10;
		}
		left += 20;
	}
	edit_draw(im, &ui.bar, (float)left, (float)f.y, (float)(f.x + f.w - 34 -
	    left), (float)f.h, &bar_style, l->ink, (l->accent & 0xffffff) |
	    0x60000000, ui.in_bar && ui.focused && (now_ms() - ui.blink) /
	    BLINK % 2 == 0, "Search the web, or type an address", l->soft);
	if (!starts(p->url, "about:")) {
		static const char star[] = "M12 3L14.6 9.2 21 9.7 16.1 14 "
		    "17.7 20.5 12 17 6.3 20.5 7.9 14 3 9.7 9.4 9.2Z";

		if (ui.hot == HOT_STAR)
			bde_round(bde(im), f.x + f.w - 28, f.y + 3, 24, 24, 5,
			    l->hover, l->hover);
		icon(im, f.x + f.w - 25, f.y + 6, 18, star, marked ?
		    0xffe8a917 : l->soft);
		if (marked) {
			struct shape s = { 0 };
			struct fill c = { .color = 0xffe8a917 };
			float m[6] = { 0.75f, 0, 0, 0.75f, (float)(f.x + f.w -
			    25), (float)(f.y + 6) };

			shape_path(&s, star, strlen(star));
			shape_turn(&s, m);
			shape_fill(im, &s, false, &c, 1);
			shape_free(&s);
		}
	}
	tool(im, ui.w - 38, HOT_MENU, "M4 7H20M4 12H20M4 17H20", true);
	if (page_busy(p)) {
		for (i = 0; i < p->nused; i++)
			done += !p->used[i]->loading;
		bde_fill(bde(im), 0, TABS_H + BAR_H - 2, p->loading != NULL ?
		    ui.w / 8 : ui.w / 4 + (int)((int64_t)ui.w * 3 / 4 * done /
		    (p->nused + 1)), 2, l->accent);
	}
}

static void
draw_find(struct image *im)
{
	const struct bde_look *l = &ui.look;
	int y = ui.h - FIND_H, i;
	char text[64];
	static const char *const path[] = { "M5 15L12 8 19 15",
	    "M5 9L12 16 19 9", "M6 6L18 18M18 6L6 18" };

	bde_shade(bde(im), 0, y, ui.w, FIND_H, l->panel_top, l->panel_bottom);
	bde_fill(bde(im), 0, y, ui.w, 1, l->line);
	bde_round(bde(im), 8, y + 5, 280, 28, 6, l->field, l->field);
	bde_outline(bde(im), 8, y + 5, 280, 28, 6, ui.in_find ? 2 : 1,
	    ui.in_find ? l->accent : l->line);
	edit_draw(im, &ui.find, 18, (float)(y + 5), 260, 28, &bar_style,
	    l->ink, (l->accent & 0xffffff) | 0x60000000, ui.in_find &&
	    ui.focused && (now_ms() - ui.blink) / BLINK % 2 == 0,
	    "Find on this page", l->soft);
	for (i = 0; i < 3; i++) {
		int x = i == 2 ? ui.w - 36 : 296 + i * 32;

		if (ui.hot == HOT_FIND_UP + i)
			bde_round(bde(im), x, y + 5, 28, 28, 6, l->hover,
			    l->hover);
		icon(im, x + 6, y + 11, 16, path[i], l->ink);
	}
	if (ui.find.text.n == 0)
		return;
	if (page()->nfound == 0)
		snprintf(text, sizeof(text), "Not found");
	else
		snprintf(text, sizeof(text), "%d of %d", page()->found_at + 1,
		    page()->nfound);
	label(im, 372, y + 24, 200, text, &bar_style, l->soft);
}

static void
scroll_place(int *at, int *high)
{
	struct area v = view();
	struct page *p = page();
	float all = p->layout != NULL ? fmaxf(p->layout->h, p->h) : p->h;
	int len = (int)((float)v.h * p->h / all);

	len = len < 30 ? 30 : len > v.h ? v.h : len;
	*high = len;
	*at = v.y + (all > p->h ? (int)((float)(v.h - len) * p->y / (all -
	    p->h)) : 0);
}

static void
draw_page(struct image *im)
{
	const struct bde_look *l = &ui.look;
	struct area v = view();
	struct page *p = page();
	struct image part;
	int at, high;
	bool blink = (now_ms() - ui.blink) / BLINK % 2 == 0;

	if (v.w <= 0 || v.h <= 0)
		return;
	part = (struct image){ im->px + (size_t)v.y * (size_t)im->stride +
	    v.x, v.w < im->w ? v.w : im->w, v.y + v.h <= im->h ? v.h : im->h -
	    v.y, im->stride };
	if (p->layout == NULL)
		bde_fill(bde(im), v.x, v.y, v.w, v.h, about.dark ?
		    0xff1c1c1e : 0xffffffff);
	else
		page_draw(p, &part, blink && ui.focused, !ui.in_bar &&
		    !ui.in_find);
	/* The bar at the side */
	bde_fill(bde(im), v.w, v.y, SCROLL_W, v.h, l->panel_bottom);
	if (p->layout != NULL && p->layout->h > p->h + 1) {
		scroll_place(&at, &high);
		bde_round(bde(im), v.w + 3, at + 2, SCROLL_W - 6, high - 4, 3,
		    ui.hot == HOT_SCROLL || ui.scrolling ? l->soft :
		    (l->soft & 0xffffff) | 0x90000000, ui.hot == HOT_SCROLL ||
		    ui.scrolling ? l->soft : (l->soft & 0xffffff) |
		    0x90000000);
	}
	if (p->scripts) {
		bde_fill(bde(im), 0, v.y - NOTE_H, ui.w, NOTE_H, l->dark ?
		    0xff4a3f1a : 0xfffff3c4);
		label(im, 12, v.y - 9, ui.w - 40, "This page needs "
		    "JavaScript, which is turned off in the menu. There may be "
		    "nothing to see.", &small_style, l->dark ? 0xffffe9a8 :
		    0xff5c4a00);
		icon(im, ui.w - 26, v.y - NOTE_H + 7, 14, "M6 6L18 18M18 6L6 "
		    "18", l->dark ? 0xffffe9a8 : 0xff5c4a00);
	}
	if (ui.over != NULL) {
		int w = (int)font_width(ui.over, (int)strlen(ui.over),
		    &small_style) + 18;

		if (w > v.w * 3 / 4)
			w = v.w * 3 / 4;
		at = v.y + v.h - 24;
		bde_round(bde(im), -6, at, w + 6, 30, 6, l->paper, l->paper);
		bde_outline(bde(im), -6, at, w + 6, 30, 6, 1, l->line);
		label(im, 8, at + 17, w - 16, ui.over, &small_style, l->ink);
	}
}

static void
draw(struct image *im)
{
	ui.w = im->w;
	ui.h = im->h;
	draw_page(im);
	draw_tabs(im);
	draw_bar(im);
	if (ui.find_open)
		draw_find(im);
}

/* ---- What's under the mouse ---- */

static int
hot_at(int x, int y)
{
	struct area f = field();
	int w = tab_width(), i;

	if (y < TABS_H) {
		i = (x - 4) / w;
		if (x >= 4 && i < ui.ntabs) {
			int in = x - 4 - i * w;

			return w > 60 && in >= w - 25 && in < w - 5 &&
			    (i == ui.cur || ui.hot == HOT_TAB + i || ui.hot ==
			    HOT_SHUT + i) ? HOT_SHUT + i : HOT_TAB + i;
		}
		return x >= 4 + ui.ntabs * w && x < 34 + ui.ntabs * w ?
		    HOT_PLUS : HOT_NONE;
	}
	if (y < TABS_H + BAR_H) {
		if (x >= f.x && x < f.x + f.w)
			return x >= f.x + f.w - 30 && !starts(page()->url,
			    "about:") ? HOT_STAR : HOT_FIELD;
		if (x >= ui.w - 38)
			return HOT_MENU;
		if (x >= 6 && x < 142)
			return HOT_BACK + (x - 6) / 34;
		return HOT_NONE;
	}
	if (ui.find_open && y >= ui.h - FIND_H)
		return x < 290 ? HOT_FIND_FIELD : x >= ui.w - 36 ?
		    HOT_FIND_SHUT : x >= 296 && x < 328 ? HOT_FIND_UP : x >=
		    328 && x < 360 ? HOT_FIND_DOWN : HOT_NONE;
	if (page()->scripts && y < TABS_H + BAR_H + NOTE_H)
		return HOT_NOTE;
	return x >= ui.w - SCROLL_W ? HOT_SCROLL : HOT_PAGE;
}

static struct item *
item_at(int x, int y)
{
	struct area v = view();
	struct sight s = page_sight(page());

	if (!on_view(x, y))
		return NULL;
	return paint_at(&s, (float)(x - v.x), (float)(y - v.y));
}

/* The element that something in the page is of */
static struct node *
node_of(const struct item *t)
{
	struct node *n = t != NULL ? t->box->node : NULL;

	while (n != NULL && n->type != NODE_ELEMENT)
		n = n->parent;
	return n;
}

static struct item *
item_of(const struct node *n)
{
	struct layout *l = page()->layout;
	int i;

	for (i = 0; l != NULL && i < l->nitems; i++)
		if (l->items[i].kind == ITEM_THING && l->items[i].box->node ==
		    n)
			return &l->items[i];
	return NULL;
}

static bool
is_text(const struct node *n)
{
	enum field_kind k = field_kind(n);

	return k == FIELD_TEXT || k == FIELD_AREA;
}

/* Tell the page's scripts. False if they don't want what usually follows. The
 * layout can be another one afterwards. */
static bool
tell(const char *type, struct node *n, const struct bde_event *e)
{
	struct page *p = page();
	struct area v = view();
	struct happening h = { .type = type, .at = n };
	int id = p->doc_id;

	if (p->world == NULL)
		return true;
	if (e != NULL) {
		h.x = (float)(e->x - v.x);
		h.y = (float)(e->y - v.y);
		h.by_x = (float)(e->x - ui.x);
		h.by_y = (float)(e->y - ui.y);
		h.button = e->button > 0 ? e->button == 1 ? 0 : e->button == 2 ?
		    1 : 2 : 0;
		h.buttons = (int)ui.buttons;
		h.clicks = e->clicks;
		h.mods = e->mods;
	}
	return world_event(p->world, &h) && p->doc_id == id;
}

static bool
tell_text(const char *type, struct node *n, const char *text)
{
	struct happening h = { .type = type, .at = n, .key = text };

	if (page()->world == NULL)
		return true;
	return world_event(page()->world, &h);
}

/* What was typed in a field is different. */
static void
tell_typed(struct node *n, const char *text)
{
	if (n == NULL)
		return;
	field_get(n)->changed = true;
	if (page()->world == NULL)
		return;
	field_get(n)->typed = true;
	tell_text("input", n, text);
}

/* Something else is under the mouse. */
static void
mouse_over(struct node *n, const struct bde_event *e)
{
	struct page *p = page();
	struct area v = view();
	struct happening h = { .type = "hover", .at = n, .other = p->hover };

	if (n == p->hover)
		return;
	page_over(p, n);
	if (p->world == NULL)
		return;
	if (e != NULL) {
		h.x = (float)(e->x - v.x);
		h.y = (float)(e->y - v.y);
		h.mods = e->mods;
	}
	world_event(p->world, &h);
}

static void
hover(int x, int y)
{
	int hot = hot_at(x, y);
	struct item *t;
	struct node *n;
	bool words = false;

	if (hot != ui.hot) {
		ui.hot = hot;
		ui.draw = true;
	}
	if (hot == HOT_PAGE) {
		t = item_at(x, y);
		n = node_of(t);
		if (n == NULL && page()->world != NULL)
			n = page()->doc->html;
		if (n != page()->hover) {
			struct bde_event e = { .x = x, .y = y };

			mouse_over(n, &e);
			t = item_at(x, y);
			n = node_of(t);
		}
		over_set(n != NULL ? page_link(page(), n) : NULL);
		words = ui.over == NULL && t != NULL && (t->kind ==
		    ITEM_TEXT || is_text(t->box->node));
		if (n != NULL && words && node_up(n, TAG_button) != NULL)
			words = false;
	} else {
		mouse_over(NULL, NULL);
		over_set(NULL);
		words = hot == HOT_FIELD || hot == HOT_FIND_FIELD;
	}
	bde_pointer(ui.win, words ? BDE_TEXT_POINTER : BDE_ARROW);
}

/* ---- Doing things ---- */

static void
go_typed(bool tab)
{
	char *url;

	buf_add(&ui.bar.text, "", 0);
	url = url_typed(ui.bar.text.p);
	ui.in_bar = false;
	if (url != NULL && *url != '\0') {
		if (tab)
			tab_new(url, true, NULL);
		else
			page_go(page(), url, NULL, 0, NULL, false);
	}
	free(url);
	bar_fill();
}

static void
go(const char *url, bool tab, bool show)
{
	if (starts(url, "http:") || starts(url, "https:") || starts(url,
	    "about:") || starts(url, "file:") || starts(url, "data:")) {
		if (tab)
			tab_new(url, show, page()->url);
		else
			page_go(page(), url, NULL, 0, NULL, true);
	} else if (starts(url, "javascript:") && page()->world != NULL) {
		size_t n;
		char *text = url_unescape(url + 11, strlen(url + 11), &n);

		world_say(page()->world, text);
		free(text);
	} else {
		char *text = xprintf("No program for this link: %.60s", url);

		notice(text);
		free(text);
	}
	bar_fill();
}

static void
send_form(struct node *form, struct node *button)
{
	char *url, *body, *type;
	size_t len;

	if (form == NULL || !page_send(page(), form, button, &url, &body, &len,
	    &type)) {
		if (form != NULL)
			notice("This form can't be sent.");
		return;
	}
	page_go(page(), url, body, len, type, true);
	free(url);
	free(type);
	bar_fill();
}

/* The button that Enter stands for */
static struct node *
first_button(struct node *form)
{
	struct node *n;

	for (n = form; n != NULL; n = node_next(n, form)) {
		enum field_kind k = field_kind(n);

		if ((k == FIELD_SUBMIT || k == FIELD_IMAGE) && !field_off(n))
			return n;
	}
	return NULL;
}

static void
options(struct node *n, int from)
{
	struct bde_item item[24];
	char *label[24];
	struct node *o;
	int i = 0, k = 0;

	for (o = option_next(n, NULL); o != NULL && k < OPTIONS; o =
	    option_next(n, o), i++) {
		if (i < from)
			continue;
		label[k] = option_text(o);
		if (strlen(label[k]) > 90) {
			int cut = 87;

			while (cut > 0 && ((uint8_t)label[k][cut] & 0xc0) ==
			    0x80)
				cut--;
			strcpy(label[k] + cut, "...");
		}
		item[k] = (struct bde_item){ .label = label[k], .command =
		    CMD_OPTION + i, .off = node_attr(o, "disabled") != NULL,
		    .checked = option_picked(n, o) };
		k++;
	}
	i = k;
	if (o != NULL) {
		item[i++] = (struct bde_item){ .label = NULL };
		item[i++] = (struct bde_item){ .label = "More", .command =
		    CMD_MORE };
	}
	ui.menu_doc = page()->doc;
	ui.menu_node = n;
	ui.menu_from = from + OPTIONS;
	if (i > 0)
		bde_menu(ui.win, item, i);
	while (k > 0)
		free(label[--k]);
}

/* A click on it, or Enter. False if there's nothing to do. */
static bool
use(struct node *at, bool tab)
{
	struct page *p = page();
	struct node *n, *k;
	const char *v;
	char *url;

	for (n = at; n != NULL; n = n->parent) {
		enum field_kind kind = field_kind(n);

		if (kind != FIELD_NONE && field_off(n))
			return true;
		switch (kind) {
		case FIELD_NONE:
			break;
		case FIELD_CHECK:
			field_get(n)->checked = !field_get(n)->checked;
			p->need_draw = true;
			return true;
		case FIELD_RADIO:
			field_radio(n, p->doc);
			p->need_draw = true;
			return true;
		case FIELD_SELECT:
			options(n, 0);
			return true;
		case FIELD_SUBMIT:
		case FIELD_IMAGE:
			send_form(field_form(n), n);
			return true;
		case FIELD_RESET:
			if (field_form(n) != NULL)
				field_reset(field_form(n), p->doc);
			p->need_draw = true;
			return true;
		case FIELD_FILE:
			notice("Sending files isn't possible yet.");
			return true;
		default:
			return true;
		}
		if (n->tag == TAG_label) {
			v = node_attr(n, "for");
			for (k = v != NULL ? p->doc->root : n; k != NULL; k =
			    node_next(k, v != NULL ? NULL : n))
				if (field_kind(k) != FIELD_NONE && (v == NULL ||
				    (k->id != NULL && strcmp(k->id, v) == 0)))
					break;
			if (k != NULL && k != at) {
				if (is_text(k)) {
					page_focus(p, k);
					ui.blink = now_ms();
				} else
					use(k, false);
				return true;
			}
		}
		if (n->tag == TAG_summary && n->parent != NULL &&
		    n->parent->tag == TAG_details) {
			n->parent->open = !n->parent->open;
			p->need_style = true;
			p->later = 0;
			return true;
		}
		if (n->tag == TAG_a || n->tag == TAG_area || n->tag ==
		    TAG_iframe || n->tag == TAG_embed) {
			url = page_link(p, n);
			if (url == NULL)
				return node_attr(n, "href") != NULL;
			v = node_attr(n, "target");
			go(url, tab || (v != NULL && same(v, "_blank")),
			    !tab);
			free(url);
			return true;
		}
	}
	return false;
}

/* The next link or field */
static void
focus_next(bool back)
{
	struct page *p = page();
	struct node *n, *first = NULL, *was = NULL, *to = NULL;
	bool passed = p->focus == NULL;

	if (p->doc == NULL)
		return;
	page_flush(p, true);
	for (n = p->doc->root; n != NULL; n = node_next(n, NULL)) {
		const char *order = node_attr(n, "tabindex");
		bool can = n->box != NULL && n->style != NULL &&
		    n->style->visibility == W_visible && (order == NULL ||
		    order[0] != '-') && ((n->tag == TAG_a &&
		    node_attr(n, "href") != NULL) || n->tag == TAG_summary ||
		    (order != NULL && p->world != NULL) ||
		    (field_kind(n) != FIELD_NONE && field_kind(n) !=
		    FIELD_HIDDEN && !field_off(n)));

		if (n == p->focus) {
			passed = true;
			if (back) {
				to = was;
				break;
			}
			continue;
		}
		if (!can)
			continue;
		if (first == NULL)
			first = n;
		if (passed && !back) {
			to = n;
			break;
		}
		was = n;
	}
	if (to == NULL)
		to = back ? was : first;
	if (to == NULL)
		return;
	page_focus(p, to);
	if (p->focus != to)
		return;
	p->selected = false;
	if (is_text(to)) {
		struct edit *e = &field_get(to)->edit;

		e->from = 0;
		e->at = e->text.n;
	}
	page_show(p, to);
	ui.blink = now_ms();
	p->need_draw = true;
}

static void
find_open(void)
{
	ui.find_open = ui.in_find = true;
	ui.in_bar = false;
	ui.find.from = 0;
	ui.find.at = ui.find.text.n;
	ui.blink = now_ms();
	resized();
	bar_fill();
}

static void
find_shut(void)
{
	ui.find_open = ui.in_find = false;
	page_find(page(), "");
	resized();
}

static void
zoom_to(float z)
{
	ui.zoom = fminf(fmaxf(z, 0.3f), 4);
	resized();
}

static char *
selected(void)
{
	struct page *p = page();
	struct buf b = { 0 };
	struct spot a = p->sel_a, z = p->sel_b, t;

	if (ui.in_bar)
		return edit_selected(&ui.bar);
	if (ui.in_find)
		return edit_selected(&ui.find);
	if (p->focus != NULL && is_text(p->focus)) {
		char *s = edit_selected(&field_get(p->focus)->edit);

		if (s != NULL)
			return s;
	}
	if (!p->selected || p->layout == NULL)
		return NULL;
	if (z.text < a.text || (z.text == a.text && z.at < a.at)) {
		t = a;
		a = z;
		z = t;
	}
	paint_text(p->layout, a, z, &b);
	if (b.n == 0) {
		buf_free(&b);
		return NULL;
	}
	return b.p;
}

/* The field that's typed in now, wherever it is. NULL if there's none */
static struct edit *
typing(float *w, float *h, const struct style **st)
{
	struct page *p = page();
	struct item *t;
	float x, y;

	*w = 100000;
	*h = 100;
	*st = &bar_style;
	if (ui.in_bar) {
		*w = (float)(field().w - 46);
		return &ui.bar;
	}
	if (ui.in_find) {
		*w = 260;
		return &ui.find;
	}
	if (p->focus == NULL || !is_text(p->focus) || (t = item_of(p->focus)) ==
	    NULL || field_off(p->focus))
		return NULL;
	paint_inner(t, &x, &y, w, h);
	*st = t->box->style;
	return &field_get(p->focus)->edit;
}

static void
typed(struct edit *e, float w, float h, const struct style *st, bool changed)
{
	edit_show(e, w, h, st);
	ui.blink = now_ms();
	if (e == &ui.find && changed)
		page_find(page(), e->text.p);
	if (e != &ui.bar && e != &ui.find)
		page()->need_draw = true;
	ui.draw = true;
}

static void
show_source(void)
{
	struct page *p = page();
	struct buf b = { 0 };
	const char *s;

	if (p->npast == 0 || p->past[p->at].text == NULL)
		return;
	buf_str(&b, "data:text/plain;charset=utf-8,");
	s = p->past[p->at].text;
	url_escape(&b, s, p->past[p->at].len, true);
	/* + isn't a space here. */
	{
		struct buf c = { 0 };
		size_t i;

		for (i = 0; i < b.n; i++)
			if (b.p[i] == '+')
				buf_str(&c, "%20");
			else
				buf_char(&c, b.p[i]);
		tab_new(c.p, true, NULL);
		buf_free(&c);
	}
	buf_free(&b);
}

static void
command(int c)
{
	struct page *p = page();
	char *s;
	struct node *n;
	struct edit *e;
	const struct style *st;
	float w, h;
	int i;

	if (c >= CMD_OPTION) {
		if (ui.menu_doc != p->doc || ui.menu_node == NULL)
			return;
		bool more = node_attr(ui.menu_node, "multiple") != NULL,
		    other = false;

		i = 0;
		for (n = option_next(ui.menu_node, NULL); n != NULL; n =
		    option_next(ui.menu_node, n), i++)
			if (i == c - CMD_OPTION) {
				bool was = option_picked(ui.menu_node, n);

				other = more || !was;
				option_pick(ui.menu_node, n, !(more && was));
			}
		p->need_draw = true;
		if (other) {
			ui.acted = now_ms();
			tell_text("input", ui.menu_node, NULL);
			tell("change", ui.menu_node, NULL);
		}
		return;
	}
	switch ((enum command)c) {
	case CMD_BACK:
		page_step(p, -1);
		break;
	case CMD_NEXT:
		page_step(p, 1);
		break;
	case CMD_RELOAD:
		page_reload(p);
		break;
	case CMD_NEW_TAB:
		tab_new("about:start", true, NULL);
		return;
	case CMD_SHUT_TAB:
		tab_shut(ui.cur);
		return;
	case CMD_REOPEN:
		if (ui.nshut > 0) {
			s = ui.shut[--ui.nshut];
			tab_new(s, true, NULL);
			free(s);
		}
		return;
	case CMD_FIND:
		find_open();
		return;
	case CMD_BIGGER:
		zoom_to(ui.zoom * 1.1f);
		return;
	case CMD_SMALLER:
		zoom_to(ui.zoom / 1.1f);
		return;
	case CMD_NORMAL:
		zoom_to(1);
		return;
	case CMD_SOURCE:
		show_source();
		return;
	case CMD_SAVE:
		if (!starts(p->url, "about:"))
			save_url(p->url);
		return;
	case CMD_MARK:
		if (!starts(p->url, "about:"))
			mark_toggle();
		return;
	case CMD_HOME:
		page_go(p, "about:start", NULL, 0, NULL, false);
		break;
	case CMD_HISTORY:
		tab_new("about:history", true, NULL);
		return;
	case CMD_HELP:
		tab_new("about:help", true, NULL);
		return;
	case CMD_QUIT:
		ui.quit = true;
		return;
	case CMD_LINK_TAB:
		if (ui.menu_link != NULL)
			go(ui.menu_link, true, false);
		return;
	case CMD_LINK_COPY:
		if (ui.menu_link != NULL)
			bde_copy(ui.win, ui.menu_link);
		return;
	case CMD_LINK_SAVE:
		if (ui.menu_link != NULL && starts(ui.menu_link, "http"))
			save_url(ui.menu_link);
		return;
	case CMD_PIC_TAB:
		if (ui.menu_pic != NULL)
			go(ui.menu_pic, true, true);
		return;
	case CMD_PIC_SAVE:
		if (ui.menu_pic != NULL)
			save_url(ui.menu_pic);
		return;
	case CMD_COPY:
	case CMD_CUT:
		if ((s = selected()) != NULL) {
			bde_copy(ui.win, s);
			free(s);
			if (c == CMD_CUT && (e = typing(&w, &h, &st)) !=
			    NULL) {
				edit_put(e, "", 0);
				typed(e, w, h, st, true);
				if (e != &ui.bar && e != &ui.find)
					tell_typed(p->focus, NULL);
			}
		}
		return;
	case CMD_PASTE:
		bde_paste(ui.win);
		return;
	case CMD_ALL:
		if ((e = typing(&w, &h, &st)) != NULL) {
			e->from = 0;
			e->at = e->text.n;
			ui.draw = true;
		} else if (p->layout != NULL && p->layout->texts > 0) {
			struct item *t = item_of_text(p->layout,
			    p->layout->texts - 1);

			p->sel_a = (struct spot){ 0, 0 };
			p->sel_b = (struct spot){ p->layout->texts - 1, t !=
			    NULL ? t->piece->len : 0 };
			p->selected = true;
		}
		p->need_draw = true;
		return;
	case CMD_MORE:
		if (ui.menu_doc == p->doc && ui.menu_node != NULL)
			options(ui.menu_node, ui.menu_from);
		return;
	case CMD_SCRIPTS:
		about.no_scripts = !about.no_scripts;
		page_reload(p);
		break;
	case CMD_SEARCH:
		if ((s = selected()) != NULL) {
			struct buf b = { 0 };

			buf_str(&b, "https://html.duckduckgo.com/html/?q=");
			url_escape(&b, s, strlen(s) < 500 ? strlen(s) : 500,
			    true);
			tab_new(b.p, true, NULL);
			buf_free(&b);
			free(s);
		}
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
	bool web = !starts(page()->url, "about:");
	struct bde_item m[] = {
		{ "New tab", "Ctrl+T", CMD_NEW_TAB, false, false },
		{ "Reopen closed tab", "Ctrl+Shift+T", CMD_REOPEN, ui.nshut ==
		    0, false },
		{ NULL, NULL, 0, false, false },
		{ mark_find(page()->url) >= 0 ? "Remove bookmark" :
		    "Add bookmark", "Ctrl+D", CMD_MARK, !web, false },
		{ "History", "Ctrl+H", CMD_HISTORY, false, false },
		{ NULL, NULL, 0, false, false },
		{ "Find on this page", "Ctrl+F", CMD_FIND, false, false },
		{ "Bigger", "Ctrl++", CMD_BIGGER, false, false },
		{ "Smaller", "Ctrl+-", CMD_SMALLER, false, false },
		{ "Normal size", "Ctrl+0", CMD_NORMAL, false, false },
		{ NULL, NULL, 0, false, false },
		{ "Save page", "Ctrl+S", CMD_SAVE, !web, false },
		{ "Show source", "Ctrl+U", CMD_SOURCE, false, false },
		{ "Run scripts", NULL, CMD_SCRIPTS, false, !about.no_scripts },
		{ NULL, NULL, 0, false, false },
		{ "Help", "F1", CMD_HELP, false, false },
		{ "Quit", "Ctrl+Q", CMD_QUIT, false, false },
	};

	bde_menu(ui.win, m, COUNT(m));
}

static void
page_menu(int x, int y)
{
	struct page *p = page();
	struct item *t = item_at(x, y);
	struct node *n = node_of(t);
	struct bde_item m[16];
	char *s = selected();
	int k = 0;
	bool text = n != NULL && is_text(n);

	free(ui.menu_link);
	free(ui.menu_pic);
	ui.menu_link = n != NULL ? page_link(p, n) : NULL;
	ui.menu_pic = n != NULL && n->tag == TAG_img && n->pic_url != NULL ?
	    xstrdup(n->pic_url) : NULL;
#define ADD(l, h, c, o) m[k++] = (struct bde_item){ l, h, c, o, false }
	if (ui.menu_link != NULL) {
		ADD("Open in new tab", NULL, CMD_LINK_TAB, false);
		ADD("Copy address", NULL, CMD_LINK_COPY, false);
		ADD("Save link", NULL, CMD_LINK_SAVE, !starts(ui.menu_link,
		    "http"));
		ADD(NULL, NULL, 0, false);
	}
	if (ui.menu_pic != NULL) {
		ADD("Open picture", NULL, CMD_PIC_TAB, false);
		ADD("Save picture", NULL, CMD_PIC_SAVE, false);
		ADD(NULL, NULL, 0, false);
	}
	if (text || s != NULL) {
		if (text)
			ADD("Cut", "Ctrl+X", CMD_CUT, s == NULL);
		ADD("Copy", "Ctrl+C", CMD_COPY, s == NULL);
		if (text)
			ADD("Paste", "Ctrl+V", CMD_PASTE, false);
		else
			ADD("Search the web for it", NULL, CMD_SEARCH, false);
		ADD(NULL, NULL, 0, false);
	}
	ADD("Back", "Alt+Left", CMD_BACK, p->at == 0);
	ADD("Forward", "Alt+Right", CMD_NEXT, p->at + 1 >= p->npast);
	ADD("Load again", "F5", CMD_RELOAD, false);
	if (!text && ui.menu_link == NULL) {
		ADD("Select all", "Ctrl+A", CMD_ALL, false);
		ADD("Show source", "Ctrl+U", CMD_SOURCE, false);
	}
#undef ADD
	free(s);
	bde_menu(ui.win, m, k);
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
			int i = k == '9' ? ui.ntabs - 1 : k - '1';

			if (i < ui.ntabs)
				tab_go(i);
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
			tab_go((ui.cur + (shift ? ui.ntabs - 1 : 1)) %
			    ui.ntabs);
			return true;
		case BDE_PAGE_DOWN:
			tab_go((ui.cur + 1) % ui.ntabs);
			return true;
		case BDE_PAGE_UP:
			tab_go((ui.cur + ui.ntabs - 1) % ui.ntabs);
			return true;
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
			page_found(page(), shift ? -1 : 1);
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
			page_found(page(), (m & BDE_SHIFT) != 0 ? -1 : 1);
		return true;
	}
	return false;
}

static const struct { uint32_t key; const char *name; int code; } key_names[] =
{
	{ '\r', "Enter", 13 }, { '\t', "Tab", 9 }, { 27, "Escape", 27 },
	{ 127, "Backspace", 8 }, { BDE_UP, "ArrowUp", 38 },
	{ BDE_DOWN, "ArrowDown", 40 }, { BDE_LEFT, "ArrowLeft", 37 },
	{ BDE_RIGHT, "ArrowRight", 39 }, { BDE_HOME, "Home", 36 },
	{ BDE_END, "End", 35 }, { BDE_PAGE_UP, "PageUp", 33 },
	{ BDE_PAGE_DOWN, "PageDown", 34 }, { BDE_INSERT, "Insert", 45 },
	{ BDE_DELETE, "Delete", 46 }, { BDE_MENU_KEY, "ContextMenu", 93 },
};

/* A key is pressed or let go: false if scripts don't want what follows. */
static bool
tell_key(const char *type, const struct bde_event *e)
{
	struct page *p = page();
	struct happening h = { .type = type, .at = p->focus, .mods = e->mods,
	    .clicks = e->repeats };
	char name[8] = "";
	struct buf b = { 0 };
	bool ok;
	int i, id = p->doc_id;

	if (p->world == NULL)
		return true;
	for (i = 0; i < COUNT(key_names); i++)
		if (e->key == key_names[i].key) {
			h.key = key_names[i].name;
			h.code = key_names[i].code;
		}
	if (h.key == NULL && e->key >= BDE_F1 && e->key < BDE_F1 + 12) {
		snprintf(name, sizeof(name), "F%d", (int)(e->key - BDE_F1) +
		    1);
		h.key = name;
		h.code = 112 + (int)(e->key - BDE_F1);
	}
	if (h.key == NULL && e->key >= 32 && e->key < 0x110000) {
		uint32_t c = e->plain;

		buf_utf8(&b, e->key);
		buf_add(&b, "", 0);
		h.key = b.p;
		h.code = c >= 'a' && c <= 'z' ? (int)c - 32 : (c >= '0' && c <=
		    '9') || c == ' ' ? (int)c : c == '-' ? 189 : c == '=' ?
		    187 : c == ',' ? 188 : c == '.' ? 190 : c == '/' ? 191 :
		    c == ';' ? 186 : c == '\'' ? 222 : c == '[' ? 219 : c ==
		    ']' ? 221 : c == '\\' ? 220 : c == '`' ? 192 : 0;
	}
	if (h.key == NULL)
		return true;
	ok = world_event(p->world, &h) && p->doc_id == id;
	if (ok && strcmp(type, "keydown") == 0 && (e->mods & (BDE_CTRL |
	    BDE_ALT | BDE_SUPER)) == 0 && (b.p != NULL || e->key == '\r')) {
		h.type = "keypress";
		h.at = p->focus;
		if (e->key == '\r')
			h.key = "\r";
		ok = world_event(p->world, &h) && p->doc_id == id;
	}
	buf_free(&b);
	return ok;
}

/* A click by the mouse or a key, and what comes of it */
static void
click(struct node *n, const struct bde_event *e, bool follow)
{
	struct page *p = page();

	if (p->world != NULL) {
		struct bde_event at = *e;
		float x, y;

		if (e->type == BDE_KEY) {	/* in the middle of it */
			struct area v = view();

			at.clicks = 0;
			at.x = v.x;
			at.y = v.y;
			if (page_where(p, n, &x, &y) && n->box != NULL) {
				at.x += (int)(x + n->box->w / 2);
				at.y += (int)(y + n->box->h / 2);
			}
		}
		if (!tell("click", n, &at) || !follow)
			return;
	}
	if (follow)
		use(n, (e->mods & BDE_CTRL) != 0);
}

static void
key(const struct bde_event *e)
{
	struct page *p = page();
	struct edit *t;
	const struct style *st;
	float w, h;
	bool changed, shift = (e->mods & BDE_SHIFT) != 0;

	if (keys_for_window(e))
		return;
	if (!ui.in_bar && !ui.in_find) {
		ui.acted = now_ms();
		if (!tell_key("keydown", e))
			return;
	}
	t = typing(&w, &h, &st);
	if (e->key == 27) {
		if (ui.in_bar)
			bar_focus(false);
		else if (ui.find_open)
			find_shut();
		else if (page_busy(p)) {
			page_stop(p);
			bar_fill();
		} else {
			page_focus(p, NULL);
			p->selected = false;
			p->need_draw = true;
		}
		return;
	}
	if (ui.in_bar && e->key == '\r') {
		go_typed((e->mods & BDE_ALT) != 0);
		return;
	}
	if (ui.in_find && e->key == '\r') {
		page_found(p, shift ? -1 : 1);
		ui.draw = true;
		return;
	}
	if (e->key == '\t' && (e->mods & (BDE_CTRL | BDE_ALT)) == 0) {
		ui.in_bar = ui.in_find = false;
		bar_fill();
		focus_next(shift);
		return;
	}
	if (t != NULL && edit_key(t, e->key, e->plain, e->mods, w, st,
	    &changed)) {
		typed(t, w, h, st, changed);
		if (changed && t != &ui.bar && t != &ui.find) {
			struct buf b = { 0 };

			if (e->key >= 32 && e->key != 127 && e->key < 0x110000)
				buf_utf8(&b, e->key);
			if (b.p != NULL)
				buf_add(&b, "", 0);
			tell_typed(p->focus, b.p);
			buf_free(&b);
		}
		return;
	}
	if (p->focus != NULL && !ui.in_bar) {
		if (t != NULL && e->key == '\r') {
			struct node *form = field_form(p->focus);

			if (field_get(p->focus)->typed) {
				field_get(p->focus)->typed = false;
				tell("change", p->focus, NULL);
			}
			if (form == NULL || p->focus == NULL)
				return;
			if (p->world == NULL)
				send_form(form, first_button(form));
			else if (first_button(form) != NULL)
				click(first_button(form), e, true);
			else
				tell("submit", form, NULL);
			return;
		}
		if (e->key == '\r' || (e->key == ' ' && field_kind(p->focus) !=
		    FIELD_NONE)) {
			click(p->focus, e, true);
			return;
		}
	}
	if ((e->mods & BDE_CTRL) != 0 && e->plain == 'a') {
		command(CMD_ALL);
		return;
	}
	if ((e->mods & (BDE_ALT | BDE_SUPER)) != 0)
		return;
	switch (e->key) {
	case BDE_UP:
		page_scroll(p, p->x, p->y - 60);
		break;
	case BDE_DOWN:
		page_scroll(p, p->x, p->y + 60);
		break;
	case BDE_LEFT:
		page_scroll(p, p->x - 60, p->y);
		break;
	case BDE_RIGHT:
		page_scroll(p, p->x + 60, p->y);
		break;
	case BDE_PAGE_UP:
		page_scroll(p, p->x, p->y - p->h * 0.9f);
		break;
	case BDE_PAGE_DOWN:
		page_scroll(p, p->x, p->y + p->h * 0.9f);
		break;
	case ' ':
		page_scroll(p, p->x, p->y + p->h * (shift ? -0.9f : 0.9f));
		break;
	case BDE_HOME:
		page_scroll(p, p->x, 0);
		break;
	case BDE_END:
		page_scroll(p, p->x, 1e9f);
		break;
	}
}

/* Click in a field of the page, or move there with the button held */
static void
field_click(struct node *n, int x, int y, bool more, int clicks)
{
	struct page *p = page();
	struct item *t = item_of(n);
	struct area v = view();
	float fx, fy, w, h;

	if (t == NULL)
		return;
	paint_inner(t, &fx, &fy, &w, &h);
	if (!t->fixed) {
		fx -= p->x;
		fy -= p->y;
	}
	edit_click(&field_get(n)->edit, (float)(x - v.x) - fx, (float)(y -
	    v.y) - fy, w, h, t->box->style, more, clicks);
	if (more)
		edit_show(&field_get(n)->edit, w, h, t->box->style);
	ui.blink = now_ms();
	p->need_draw = true;
}

static void
range_click(struct node *n, int x)
{
	struct item *t = item_of(n);
	float fx, fy, w, h, lo, hi, at;
	const char *v;
	char *text;

	if (t == NULL)
		return;
	paint_inner(t, &fx, &fy, &w, &h);
	lo = (v = node_attr(n, "min")) != NULL ? strtof(v, NULL) : 0;
	hi = (v = node_attr(n, "max")) != NULL ? strtof(v, NULL) : 100;
	at = ((float)x + (t->fixed ? 0 : page()->x) - fx - 7) / fmaxf(w - 14,
	    1);
	at = lo + fminf(fmaxf(at, 0), 1) * (hi - lo);
	text = xprintf("%g", roundf(at));
	if (field_get(n)->edit.text.p == NULL || strcmp(text,
	    field_get(n)->edit.text.p) != 0) {
		edit_set(&field_get(n)->edit, text);
		tell_typed(n, NULL);
	}
	free(text);
	page()->need_draw = true;
}

static void
press(const struct bde_event *e)
{
	struct page *p = page();
	struct area f = field(), v = view();
	struct sight s;
	struct item *t;
	struct node *n;
	int hot = hot_at(e->x, e->y), at, high, i;

	ui.hot = hot;
	ui.buttons |= e->button == 1 ? 1 : e->button == 3 ? 2 : 4;
	ui.under = NULL;
	if (e->button == 3) {
		if (hot == HOT_PAGE) {
			n = node_of(item_at(e->x, e->y));
			tell("mousedown", n, e);
			if (tell("contextmenu", n, e))
				page_menu(e->x, e->y);
		}
		else if (hot == HOT_FIELD) {
			struct bde_item m[] = {
				{ "Cut", "Ctrl+X", CMD_CUT, false, false },
				{ "Copy", "Ctrl+C", CMD_COPY, false, false },
				{ "Paste", "Ctrl+V", CMD_PASTE, false, false },
			};

			if (!ui.in_bar)
				bar_focus(true);
			bde_menu(ui.win, m, COUNT(m));
		}
		return;
	}
	if (hot >= HOT_SHUT || (hot >= HOT_TAB && e->button == 2)) {
		tab_shut(hot >= HOT_SHUT ? hot - HOT_SHUT : hot - HOT_TAB);
		return;
	}
	if (e->button == 2) {
		if (hot == HOT_PAGE && ui.over != NULL)
			go(ui.over, true, false);
		return;
	}
	if (e->button != 1)
		return;
	ui.down = true;
	ui.moved = false;
	ui.down_x = e->x;
	ui.down_y = e->y;
	if (hot >= HOT_TAB) {
		if (hot - HOT_TAB != ui.cur)
			tab_go(hot - HOT_TAB);
		return;
	}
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
		if (page_busy(p)) {
			page_stop(p);
			for (i = 0; i < p->nslots; i++)
				p->since = 0;	/* show what there is */
			bar_fill();
		} else
			command(CMD_RELOAD);
		break;
	case HOT_HOME:
		command(CMD_HOME);
		break;
	case HOT_STAR:
		mark_toggle();
		break;
	case HOT_MENU:
		main_menu();
		break;
	case HOT_PLUS:
		command(CMD_NEW_TAB);
		break;
	case HOT_NOTE:
		p->scripts = false;
		resized();
		break;
	case HOT_FIND_UP:
	case HOT_FIND_DOWN:
		page_found(p, hot == HOT_FIND_UP ? -1 : 1);
		ui.draw = true;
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
			page_scroll(p, p->x, p->y + (e->y < at ? -1 : 1) *
			    p->h * 0.9f);
		break;
	case HOT_PAGE:
		t = item_at(e->x, e->y);
		n = node_of(t);
		ui.acted = now_ms();
		ui.under = n;
		page_press(p, n);
		if (p->world != NULL) {
			struct node *to;

			if (!tell("mousedown", n, e))
				break;
			t = item_at(e->x, e->y);
			n = node_of(t);
			for (to = n; to != NULL; to = to->parent)
				if (node_attr(to, "tabindex") != NULL ||
				    (to->tag == TAG_a && node_attr(to, "href")
				    != NULL) || (field_kind(to) != FIELD_NONE &&
				    !field_off(to)))
					break;
			if (to != p->focus)
				page_focus(p, to);
			t = item_at(e->x, e->y);
			n = node_of(t);
		}
		p->selected = false;
		p->need_draw = true;
		if (p->focus != NULL && p->focus != n && p->world == NULL)
			page_focus(p, NULL);
		if (n != NULL && is_text(n) && !field_off(n)) {
			page_focus(p, n);
			ui.in_field = true;
			field_click(n, e->x, e->y, (e->mods & BDE_SHIFT) != 0,
			    e->clicks);
			break;
		}
		if (n != NULL && field_kind(n) == FIELD_RANGE &&
		    !field_off(n)) {
			page_focus(p, n);
			ui.in_field = true;
			range_click(n, e->x - v.x);
			break;
		}
		s = page_sight(p);
		if (paint_spot(&s, (float)(e->x - v.x), (float)(e->y - v.y),
		    &p->sel_a)) {
			p->sel_b = p->sel_a;
			ui.selecting = true;
			if (e->clicks >= 2 && ui.over == NULL && (t =
			    item_of_text(p->layout, p->sel_a.text)) != NULL) {
				const char *text = t->piece->box->text +
				    t->piece->start;
				int a = p->sel_a.at, z = a;

				while (e->clicks == 2 && a > 0 &&
				    !is_space(text[a - 1]))
					a--;
				while (e->clicks == 2 && z < t->piece->len &&
				    !is_space(text[z]))
					z++;
				if (e->clicks > 2) {
					a = 0;
					z = t->piece->len;
				}
				p->sel_a.at = a;
				p->sel_b.at = z;
				p->selected = z > a;
				ui.selecting = false;
			}
		}
		break;
	}
}

static void
drag(int x, int y)
{
	struct page *p = page();
	struct area v = view(), f = field();
	struct sight s;

	if (abs(x - ui.down_x) + abs(y - ui.down_y) > 5)
		ui.moved = true;
	if (ui.scrolling) {
		int at, high;

		scroll_place(&at, &high);
		if (v.h > high && p->layout != NULL)
			page_scroll(p, p->x, ((float)(y - v.y) - ui.grab) /
			    (float)(v.h - high) * (p->layout->h - p->h));
	} else if (ui.in_field && ui.in_bar) {
		edit_click(&ui.bar, (float)(x - f.x - 12), 0, (float)(f.w -
		    46), (float)f.h, &bar_style, true, 1);
		ui.draw = true;
	} else if (ui.in_field && ui.in_find) {
		edit_click(&ui.find, (float)(x - 18), 0, 260, 28, &bar_style,
		    true, 1);
		ui.draw = true;
	} else if (ui.in_field && p->focus != NULL) {
		if (field_kind(p->focus) == FIELD_RANGE)
			range_click(p->focus, x - v.x);
		else
			field_click(p->focus, x, y, true, 1);
	} else if (ui.selecting && ui.moved && p->layout != NULL) {
		if (y < v.y)
			page_scroll(p, p->x, p->y - 30);
		else if (y >= v.y + v.h)
			page_scroll(p, p->x, p->y + 30);
		s = page_sight(p);
		if (paint_spot(&s, (float)(x - v.x), (float)(y - v.y),
		    &p->sel_b))
			p->selected = p->sel_a.text != p->sel_b.text ||
			    p->sel_a.at != p->sel_b.at;
		p->need_draw = true;
	}
}

static void
release(const struct bde_event *e)
{
	bool still = ui.down && !ui.moved && !ui.in_field && !ui.scrolling;
	struct page *p = page();
	struct node *n, *k, *under = ui.under;

	ui.buttons &= ~(e->button == 1 ? 1u : e->button == 3 ? 2u : 4u);
	if (e->button != 1) {
		if (hot_at(e->x, e->y) == HOT_PAGE) {
			n = node_of(item_at(e->x, e->y));
			tell("mouseup", n, e);
		}
		return;
	}
	page_press(p, NULL);
	ui.under = NULL;
	ui.down = ui.selecting = ui.in_field = ui.scrolling = false;
	if (p->world != NULL) {
		int id = p->doc_id;

		if (p->focus != NULL && field_kind(p->focus) == FIELD_RANGE &&
		    field_get(p->focus)->typed) {
			field_get(p->focus)->typed = false;
			tell("change", p->focus, NULL);
		}
		n = on_view(e->x, e->y) ? node_of(item_at(e->x, e->y)) : NULL;
		if (n != NULL || under != NULL)
			tell("mouseup", n, e);
		/* It's a click on what both places are in. */
		if (p != page() || p->doc_id != id)
			return;
		n = on_view(e->x, e->y) ? node_of(item_at(e->x, e->y)) : NULL;
		for (; under != NULL; under = under->parent) {
			for (k = n; k != NULL && k != under; k = k->parent)
				;
			if (k != NULL)
				break;
		}
		if (under != NULL && under->type == NODE_ELEMENT) {
			click(under, e, still && !p->selected);
			if (e->clicks == 2 && p == page() && p->doc_id == id)
				tell("dblclick", under, e);
		}
	} else if (still && hot_at(ui.down_x, ui.down_y) == HOT_PAGE &&
	    on_view(e->x, e->y) && !page()->selected) {
		n = node_of(item_at(ui.down_x, ui.down_y));
		if (n != NULL)
			use(n, (e->mods & BDE_CTRL) != 0);
	}
	hover(e->x, e->y);
}

/* Scroll the part that the mouse is over, or else the page. */
static void
wheel(const struct bde_event *e)
{
	struct page *p = page();
	struct node *n;
	float by = -e->wheel * 90;
	bool aside = (e->mods & BDE_SHIFT) != 0;

	if ((e->mods & BDE_CTRL) != 0) {
		zoom_to(ui.zoom * (e->wheel > 0 ? 1.1f : 1 / 1.1f));
		return;
	}
	if (hot_at(e->x, e->y) >= HOT_TAB) {
		tab_go((ui.cur + (e->wheel > 0 ? ui.ntabs - 1 : 1)) %
		    ui.ntabs);
		return;
	}
	if (p->world != NULL && on_view(e->x, e->y)) {
		struct area v = view();
		struct happening ev = { .type = "wheel", .at = node_of(item_at(
		    e->x, e->y)), .x = (float)(e->x - v.x), .y = (float)(e->y -
		    v.y), .mods = e->mods, .by_x = aside ? by : 0, .by_y =
		    aside ? 0 : by };

		if (!world_event(p->world, &ev))
			return;
	}
	for (n = node_of(item_at(e->x, e->y)); n != NULL; n = n->parent) {
		const struct style *st = n->style;
		struct box *b = n->box;
		float *at, most;

		if (st == NULL || b == NULL || n->tag == TAG_html || n->tag ==
		    TAG_body)
			continue;
		if (n->tag == TAG_textarea) {
			struct edit *t = &field_get(n)->edit;
			struct edit all = *t;
			struct item *i = item_of(n);
			float x, y, w, h;

			if (i == NULL)
				continue;
			paint_inner(i, &x, &y, &w, &h);
			all.scroll = 0;
			all.at = all.text.n;
			edit_show(&all, w, h, st);
			x = fminf(fmaxf(t->scroll + by, 0), all.scroll);
			if (x == t->scroll)
				continue;
			t->scroll = x;
			p->need_draw = true;
			return;
		}
		if (aside ? st->overflow_x != W_auto && st->overflow_x !=
		    W_scroll : st->overflow_y != W_auto && st->overflow_y !=
		    W_scroll)
			continue;
		at = aside ? &n->scroll_x : &n->scroll_y;
		most = aside ? b->full_w - b->w : b->full_h - b->h;
		if (most < 1 || (by < 0 && *at <= 0) || (by > 0 && *at >= most -
		    0.5f))
			continue;
		*at = roundf(fminf(fmaxf(*at + by, 0), most));
		layout_items(p->layout, p->w, p->h);
		p->need_draw = p->laid = true;
		p->scrolled_in = n;
		return;
	}
	if (aside)
		page_scroll(p, p->x + by, p->y);
	else
		page_scroll(p, p->x, p->y + by);
}

static void
look(void)
{
	const struct bde_look *l = bde_look(ui.b);
	int i;

	ui.look = *l;
	about.dark = l->dark != 0;
	about.accent = l->accent;
	for (i = 0; i < ui.ntabs; i++)
		ui.tab[i]->need_style = ui.tab[i]->lit = true;
	ui.draw = true;
}

static void
event(const struct bde_event *e)
{
	struct edit *t;
	const struct style *st;
	float w, h;

	switch (e->type) {
	case BDE_DRAW:
		ui.im = (struct image){ e->image->px, e->image->w, e->image->h,
		    e->image->stride };
		if (ui.im.w != ui.w || ui.im.h != ui.h) {
			ui.w = ui.im.w;
			ui.h = ui.im.h;
			resized();
			page_ready(page(), now_ms());
		}
		draw(&ui.im);
		ui.draw = false;
		break;
	case BDE_CLOSE:
		ui.quit = true;
		break;
	case BDE_KEY:
		key(e);
		break;
	case BDE_KEY_UP:
		if (!ui.in_bar && !ui.in_find)
			tell_key("keyup", e);
		break;
	case BDE_MOUSE_DOWN:
		press(e);
		break;
	case BDE_MOUSE_UP:
		release(e);
		break;
	case BDE_MOUSE_MOVE:
		if (page()->world != NULL && (on_view(e->x, e->y) ||
		    ui.under != NULL) && hot_at(e->x, e->y) == HOT_PAGE)
			tell("mousemove", node_of(item_at(e->x, e->y)), e);
		ui.x = e->x;
		ui.y = e->y;
		if (ui.down)
			drag(e->x, e->y);
		else
			hover(e->x, e->y);
		break;
	case BDE_MOUSE_LEAVE:
		ui.hot = HOT_NONE;
		mouse_over(NULL, NULL);
		over_set(NULL);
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
		if (e->text != NULL && (t = typing(&w, &h, &st)) != NULL) {
			edit_put(t, e->text, strlen(e->text));
			typed(t, w, h, st, true);
			if (t != &ui.bar && t != &ui.find)
				tell_typed(page()->focus, e->text);
		}
		break;
	case BDE_LOOK:
		look();
		break;
	default:
		break;
	}
}

/* ---- Running ---- */

/* What a script asked for: open a page, send a form... */
static void
wish(struct page *p, struct wish *w)
{
	char *url, *body, *type;
	const char *v;
	size_t len;
	int i;

	switch (w->what) {
	case WISH_GO:
		if (starts(w->url, "http:") || starts(w->url, "https:") ||
		    starts(w->url, "about:blank") || starts(w->url, "file:") ||
		    starts(w->url, "data:")) {
			page_go(p, w->url, NULL, 0, NULL, true);
			p->replace = w->replace && p->loading != NULL;
		}
		break;
	case WISH_TAB:
		if (ui.alone)
			break;
		if (now_ms() - ui.acted > 3000)
			notice("The page wanted to open another one.");
		else
			go(w->url, true, true);
		break;
	case WISH_FORM:
		if (!page_send(p, w->node, w->button, &url, &body, &len,
		    &type))
			break;
		page_go(p, url, body, len, type, true);
		free(url);
		free(type);
		break;
	case WISH_STEP:
		page_step(p, w->by);
		break;
	case WISH_RELOAD:
		page_reload(p);
		break;
	case WISH_SHUT:
		for (i = 0; i < ui.ntabs && !ui.alone && p->npast == 1 &&
		    ui.ntabs > 1; i++)
			if (ui.tab[i] == p) {
				ui.shutting = p;
				break;
			}
		break;
	case WISH_USE:
		if (p == page() && !ui.alone)
			use(w->node, false);
		else if ((url = page_link(p, w->node)) != NULL) {
			v = node_attr(w->node, "target");
			if (v == NULL || !same(v, "_blank"))
				page_go(p, url, NULL, 0, NULL, true);
			free(url);
		}
		break;
	}
	if (!ui.alone)
		bar_fill();
}

/* alert(), confirm() and prompt(): a window of its own */
static char *
ask(struct page *p, int kind, const char *text, const char *with)
{
	enum { W = 420, LINE = 20 };
	struct bde_window *win;
	struct bde_event e;
	struct bde_ui *u;
	struct url from;
	char typed[1000], *lines[12], *r = NULL;
	int n = 0, i, h;
	bool done = false;
	const char *s = text;

	if (ui.alone)
		return NULL;
	/* Break the text into lines. */
	while (*s != '\0' && n < COUNT(lines)) {
		size_t len = strcspn(s, "\n"), k = 0, last = 0;

		while (k < len) {
			size_t to = k + 1;

			while (to < len && s[to] != ' ')
				to++;
			if (font_width(s, (int)to, &bar_style) > W - 40)
				break;
			k = last = to;
		}
		if (last == 0)		/* a word that's too long */
			for (last = len; last > 1 && (font_width(s, (int)last,
			    &bar_style) > W - 40 || ((uint8_t)s[last] & 0xc0) ==
			    0x80); last--)
				;
		lines[n++] = xstrndup(s, last);
		s += last;
		while (*s == ' ')
			s++;
		if (*s == '\n')
			s++;
	}
	snprintf(typed, sizeof(typed), "%s", with);
	h = 40 + n * LINE + (kind == 2 ? 44 : 0) + 60;
	win = bde_open(ui.b, url_split(p->url, &from) && from.host[0] != '\0' ?
	    from.host : "This page", W, h, BDE_FIXED);
	u = bde_ui_new(win);
	while (!done && bde_next(ui.b, &e, -1)) {
		if (e.window == ui.win) {
			/* The page has to wait, but can still be seen. */
			if (e.type == BDE_DRAW)
				event(&e);
			continue;
		}
		if (e.window != win)
			continue;
		if (e.type == BDE_CLOSE || (e.type == BDE_KEY && e.key == 27))
			break;
		if (e.type == BDE_KEY && e.key == '\r') {
			done = true;
			continue;
		}
		if (!bde_ui_begin(u, &e))
			continue;
		for (i = 0; i < n; i++)
			bde_ui_label(u, 20, 36 + i * LINE, W - 40, lines[i], 14,
			    0, ui.look.ink);
		if (kind == 2 && (bde_ui_field(u, 20, 34 + n * LINE, W - 40,
		    typed, sizeof(typed), "") & BDE_UI_ENTER) != 0)
			done = true;
		if (bde_ui_main(u, W - 110, h - 46, 90, "OK"))
			done = true;
		if (kind != 0 && bde_ui_button(u, W - 210, h - 46, 90,
		    "Cancel")) {
			bde_ui_end(u);
			break;
		}
		bde_ui_end(u);
	}
	bde_ui_free(u);
	bde_close(win);
	while (n > 0)
		free(lines[--n]);
	if (done)
		r = xstrdup(typed);
	ui.down = ui.selecting = ui.in_field = ui.scrolling = false;
	ui.buttons = 0;
	return r;
}

static void
copy(const char *text)
{
	if (!ui.alone && now_ms() - ui.acted < 5000)
		bde_copy(ui.win, text);
}

/* The scripts of all tabs. Those that aren't seen come once in a second.
 * Returns when to look again, or 0. */
static int64_t
scripts(int64_t now)
{
	int64_t when = 0, t;
	const char *why;
	int i, k;

	for (i = 0; i < ui.ntabs; i++) {
		struct page *p = ui.tab[i];

		if (p->world == NULL)
			continue;
		if (i != ui.cur && now >= p->turn && (t = world_when(
		    p->world)) > 0 && t <= now) {
			world_work(p->world, now);
			p->turn = now + 1000;
		}
		if (!p->told && (why = world_dead(p->world)) != NULL) {
			p->told = true;
			if (i == ui.cur)
				notice(why);
		}
		if (p->wish != NULL) {
			page_wishes(p);
			i = -1;		/* there may be other tabs now */
			continue;
		}
		if (i != ui.cur && (t = world_when(p->world)) > 0) {
			t = t > p->turn ? t : p->turn;
			when = when == 0 || t < when ? t : when;
		}
	}
	if (ui.shutting != NULL) {
		for (k = 0; k < ui.ntabs; k++)
			if (ui.tab[k] == ui.shutting) {
				tab_shut(k);
				break;
			}
		ui.shutting = NULL;
		return 1;
	}
	return when;
}

/* What came from the network */
static void
network(void)
{
	struct request *r;
	int i;

	while ((r = net_done()) != NULL) {
		struct page *p = r->what == 0 ? r->who : NULL;

		if (r->what == WHAT_SAVE)
			save(r);
		else
			page_got(r, ui.tab, ui.ntabs);
		net_free(r);
		if (ui.alone)
			continue;
		/* A tab that was only opened for a file */
		if (p != NULL && p->npast == 0 && p->loading == NULL &&
		    ui.ntabs > 1)
			for (i = 0; i < ui.ntabs; i++)
				if (ui.tab[i] == p) {
					tab_shut(i);
					break;
				}
		if (ui.quit)
			return;
		if (p == page())
			resized();	/* there may be a note now */
		bar_fill();
	}
}

static void
run(const char *url)
{
	char *title = NULL;
	struct bde_event e;
	int i;

	tab_new(url, true, NULL);
	while (!ui.quit) {
		struct pollfd f[2] = { { bde_fd(ui.b), POLLIN, 0 }, { net_fd(),
		    POLLIN, 0 } };
		int64_t now = now_ms(), when = 0, t;
		float w, h;
		const struct style *st;
		const char *name;
		int wait = -1;

		if (page_ready(page(), now)) {
			ui.draw = true;
			if (ui.find_open && ui.find.text.n > 0 &&
			    page()->found == NULL && page()->nfound == 0) {
				float y = page()->y;

				page_find(page(), ui.find.text.p);
				page_scroll(page(), page()->x, y);
			}
		}
		name = page_title(page());
		if (title == NULL || strcmp(title, name) != 0) {
			free(title);
			title = xstrdup(name);
			bde_title(ui.win, title);
		}
		if (typing(&w, &h, &st) != NULL && ui.focused) {
			when = ui.blink + ((now - ui.blink) / BLINK + 1) *
			    BLINK;
		}
		t = page_when(page());
		if (t > 0 && (when == 0 || t < when))
			when = t;
		t = scripts(now_ms());
		if (ui.quit)
			return;
		if (t > 0 && (when == 0 || t < when))
			when = t;
		if (page()->next > 0 && now >= page()->next) {
			page()->next = 0;
			ui.draw = true;
		}
		if (ui.draw)
			bde_redraw(ui.win);
		ui.draw = false;
		/* All that's there has to be read before waiting. */
		for (;;) {
			if (!bde_next(ui.b, &e, 0))
				return;
			if (e.type == BDE_NOTHING)
				break;
			event(&e);
			if (ui.quit)
				return;
		}
		network();
		if (ui.quit)
			return;
		if (ui.draw || page()->need_draw)
			continue;
		now = now_ms();
		if (when > 0)
			wait = when > now ? (int)(when - now) : 0;
		if (wait > 60000)
			wait = 60000;
		i = poll(f, 2, wait);
		if (i == 0 && typing(&w, &h, &st) != NULL)
			ui.draw = true;
	}
}

/* Where each element is, one on a line, to compare with something else */
static void
boxes_print(FILE *o, const struct page *p)
{
	struct node *n, *k;

	for (n = p->doc->root; n != NULL; n = node_next(n, NULL)) {
		float x, y;
		int i = 0;

		if (n->type != NODE_ELEMENT || n->box == NULL ||
		    !layout_where(n, &x, &y))
			continue;
		for (k = n; k != NULL && k->type == NODE_ELEMENT; k =
		    k->parent) {
			struct node *z;

			for (i = 0, z = k->parent != NULL ? k->parent->first :
			    NULL; z != NULL && z != k; z = z->next)
				i += z->type == NODE_ELEMENT;
			fprintf(o, "%s%d", k == n ? "" : "<", i);
		}
		fprintf(o, "\t%.1f\t%.1f\t%.1f\t%.1f\n", (double)x, (double)y,
		    (double)n->box->w, (double)n->box->h);
	}
}

static int after = 300;		/* ms that scripts get when all is there */

/* Without a window: load a page, and write it down as a picture or text. */
static int
alone(const char *url, const char *out, int w, int h, float zoom, bool whole,
    bool dark, bool boxes)
{
	struct page *p;
	struct pollfd f = { net_fd(), POLLIN, 0 };
	int64_t end = now_ms() + 30000, quiet = now_ms(), t;
	struct image im;
	struct buf b = { 0 };
	FILE *o;
	int i;

	ui.alone = true;
	about.dark = dark;
	about.accent = 0xff3b76d6;
	p = ui.tab[0] = page_new();
	ui.ntabs = 1;
	page_size(p, (float)w, (float)h, zoom);
	page_go(p, url, NULL, 0, NULL, false);
	while (now_ms() < end) {
		page_ready(p, now_ms());
		page_wishes(p);
		if (page_busy(p) || (p->world != NULL && world_asks(p->world)))
			quiet = now_ms();
		else if (p->world == NULL && (p->need_style || p->need_layout))
			quiet = now_ms();
		else if (now_ms() - quiet > (p->world != NULL ? after : 50))
			break;
		t = page_when(p) - now_ms();
		poll(&f, 1, t > 0 && t < 20 ? (int)t : page_when(p) > 0 && t <=
		    0 ? 0 : 20);
		network();
	}
	page_flush(p, true);
	if (p->layout == NULL) {
		fprintf(stderr, "bryBrowser: nothing came of %s\n", url);
		return 1;
	}
	o = strcmp(out, "-") == 0 ? stdout : fopen(out, "wb");
	if (o == NULL) {
		perror(out);
		return 1;
	}
	if (boxes)
		boxes_print(o, p);
	else if (strcmp(out, "-") == 0) {
		if (p->layout->texts > 0)
			paint_text(p->layout, (struct spot){ 0, 0 },
			    (struct spot){ p->layout->texts, 0 }, &b);
		else
			buf_add(&b, "", 0);
		fprintf(o, "%s\n", b.p);
		buf_free(&b);
	} else {
		if (whole)
			h = (int)fminf(p->layout->h, 20000);
		im = (struct image){ xcalloc((size_t)w * (size_t)h, 4), w, h,
		    w };
		if (whole)
			p->h = (float)h;
		page_draw(p, &im, false, false);
		fprintf(o, "P6\n%d %d\n255\n", w, h);
		for (i = 0; i < w * h; i++) {
			putc((int)(im.px[i] >> 16 & 255), o);
			putc((int)(im.px[i] >> 8 & 255), o);
			putc((int)(im.px[i] & 255), o);
		}
		free(im.px);
	}
	if (o != stdout && fclose(o) != 0) {
		perror(out);
		return 1;
	}
	page_free(p);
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
	    "       -j: without scripts, -c: print what they say, -w ms: wait "
	    "for them\n");
	exit(2);
}

int
main(int argc, char **argv)
{
	const char *out = NULL, *url;
	char *typed_url, path[4096];
	int c, w = 1000, h = 700;
	float zoom = 1;
	bool whole = false, dark = false, boxes = false;

	while ((c = getopt(argc, argv, "bts:g:z:adjcw:v")) != -1)
		switch (c) {
		case 'b':		/* for tests */
			boxes = true;
			out = "-";
			break;
		case 't':
			out = "-";
			break;
		case 's':
			out = optarg;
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
			whole = true;
			break;
		case 'd':
			dark = true;
			break;
		case 'j':
			about.no_scripts = true;
			break;
		case 'c':
			world_talks = true;
			break;
		case 'w':
			after = atoi(optarg);
			break;
		case 'v':
			printf("bryBrowser %s\n", VERSION);
			return 0;
		default:
			usage();
		}
	url = optind < argc ? argv[optind] : NULL;
	if (url == NULL && out != NULL)
		usage();
	if (url != NULL && strchr(url, ':') == NULL && access(url, R_OK) == 0 &&
	    realpath(url, path) != NULL) {
		struct buf b = { 0 };

		buf_str(&b, "file://");
		url_escape(&b, path, strlen(path), false);
		typed_url = b.p;
		about.given = page_given(typed_url, path);
	} else
		typed_url = url_typed(url != NULL ? url : "about:start");
	world_base(__builtin_frame_address(0));
	about.make = own_page;
	about.wish = wish;
	about.ask = ask;
	about.copy = copy;
	about.save = save;
	about.visited = been_add;
	ui.zoom = 1;
	if (out != NULL) {
		net_start();
		return alone(typed_url, out, w, h, zoom, whole, dark,
		    boxes);
	}
	ui.b = bde_connect("bryBrowser");
	if (ui.b == NULL) {
		fprintf(stderr, "bryBrowser: no desktop: %s\n", strerror(errno));
		return 1;
	}
	keeper_start();
	net_start();
	marks_load();
	look();
	ui.w = 1100;
	ui.h = 760;
	ui.win = bde_open(ui.b, "bryBrowser", ui.w, ui.h, 0);
	bde_least(ui.win, 420, 260);
	run(typed_url != NULL ? typed_url : "about:start");
	bde_disconnect(ui.b);
	return 0;
}
