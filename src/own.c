/* SPDX-License-Identifier: 0BSD */
#include "own.h"
#include "net.h"
#include "recall.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { SHOWN_MOST = 300 };

void (*own_forgot)(const char *host);
void (*own_forgot_past)(void);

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
    "input[name=q]{flex:1;font-size:16px;padding:9px 12px;"
    "border-radius:8px}"
    "button{font-size:15px;padding:0 18px;border-radius:8px;min-height:38px}"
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
    ".list time{color:var(--soft);min-width:44px}"
    ".tools{display:flex;gap:18px;align-items:center;margin:0 0 20px}"
    "label{display:block;margin:10px 0}label input{margin-right:8px}"
    ".plain{display:block}time{font-variant-numeric:tabular-nums}"
    "kbd{border:1px solid var(--line);border-radius:4px;padding:1px 6px;"
    "background:var(--card)}</style>";

/* The value of name= after the ?, or NULL. The caller frees it. */
static char *
value_of(const char *url, const char *name)
{
	const char *p = strchr(url, '?');
	size_t n = strlen(name), len;

	while (p != NULL) {
		p++;
		len = strcspn(p, "&#");
		if (strncmp(p, name, n) == 0 && p[n] == '=') {
			char *s = xstrndup(p + n + 1, len - n - 1), *r, *q;

			for (q = s; *q != '\0'; q++)
				if (*q == '+')
					*q = ' ';
			r = url_unescape(s, strlen(s), NULL);
			free(s);
			return r;
		}
		p = p[len] == '&' ? p + len : NULL;
	}
	return NULL;
}

/* Something that's typed again as a part of an address */
static void
put_value(struct buf *b, const char *s)
{
	url_escape(b, s, strlen(s), true);
}

static void
start_page(struct buf *b)
{
	int i, n = 0;

	buf_str(b, "<title>New tab</title><h1>bryBrowser</h1>"
	    "<form action='https://html.duckduckgo.com/html/'>"
	    "<input name=q placeholder='Search the web with "
	    "DuckDuckGo'><button>Search</button></form>");
	if (nmarks > 0)
		buf_str(b, "<h2>Bookmarks</h2><div class=grid>");
	for (i = 0; i < nmarks; i++) {
		buf_str(b, "<div>");
		put_link(b, marks[i].url, marks[i].title);
		buf_str(b, "<a class=x title='Remove' href=\"about:unmark?");
		put_html(b, marks[i].url);
		buf_str(b, "\">&#x2715;</a></div>");
	}
	buf_str(b, nmarks > 0 ? "</div>" : "<p>Bookmarks will be here. Ctrl+D "
	    "adds the page that's open.");
	if (nbeen > 0)
		buf_str(b, "<h2>Visited lately</h2><div class=grid>");
	for (i = nbeen - 1; i >= 0 && n < 6; i--, n++) {
		buf_str(b, "<div>");
		put_link(b, been[i].url, been[i].title);
		buf_str(b, "</div>");
	}
	if (nbeen > 0)
		buf_str(b, "</div>");
	buf_str(b, "<p><a href=about:history>History</a> &nbsp; "
	    "<a href=about:sites>Sites</a> &nbsp; "
	    "<a href=about:help>Help</a>");
}

static void
history_page(struct buf *b, const char *url)
{
	char *q = value_of(url, "q"), *from = value_of(url, "from"), day[80],
	    was[80] = "", hour[20];
	int i, n = 0, skip = from != NULL ? atoi(from) : 0;
	time_t now = time(NULL), t;
	struct tm tm;

	buf_str(b, "<title>History</title><h1>History</h1>"
	    "<form action='about:history'><input name=q value=\"");
	put_html(b, q != NULL ? q : "");
	buf_str(b, "\" placeholder='Look for words'><button>Search</button>"
	    "</form><p class=tools><a href=about:forget>Forget things...</a>"
	    "</p><div class=list>");
	for (i = nbeen - 1; i >= 0; i--) {
		if (q != NULL && *q != '\0' && find_in(been[i].url, q) ==
		    NULL && find_in(been[i].title, q) == NULL)
			continue;
		if (n++ < skip)
			continue;
		if (n > skip + SHOWN_MOST)
			break;
		t = (time_t)been[i].when;
		localtime_r(&t, &tm);
		strftime(day, sizeof(day), "%A, %e %B %Y", &tm);
		strftime(hour, sizeof(hour), "%H:%M", &tm);
		if (strcmp(day, was) != 0) {
			char today[80], before[80];

			strcpy(was, day);
			localtime_r(&now, &tm);
			strftime(today, sizeof(today), "%A, %e %B %Y", &tm);
			t = now - 86400;
			localtime_r(&t, &tm);
			strftime(before, sizeof(before), "%A, %e %B %Y", &tm);
			buf_printf(b, "</div><h2>%s</h2><div class=list>",
			    strcmp(day, today) == 0 ? "Today" : strcmp(day,
			    before) == 0 ? "Yesterday" : day);
		}
		buf_printf(b, "<a href=\"");
		put_html(b, been[i].url);
		buf_printf(b, "\"><time>%s</time><b>", hour);
		put_html(b, been[i].title);
		buf_str(b, "</b><span>");
		{
			struct url u;

			put_html(b, url_split(been[i].url, &u) && u.host[0] !=
			    '\0' ? u.host : been[i].url);
		}
		buf_str(b, "</span></a>");
	}
	buf_str(b, "</div>");
	if (n == 0)
		buf_str(b, q != NULL && *q != '\0' ? "<p>Nothing was found." :
		    "<p>There's nothing here yet.");
	if (n > skip + SHOWN_MOST) {
		buf_str(b, "<p><a href=\"about:history?q=");
		put_value(b, q != NULL ? q : "");
		buf_printf(b, "&amp;from=%d\">Older ones</a>", skip +
		    SHOWN_MOST);
	}
	free(q);
	free(from);
}

static void
sites_page(struct buf *b)
{
	char **host;
	int i, n = sites_all(&host);

	buf_str(b, "<title>Sites</title><h1>Sites</h1><p>These keep something "
	    "here, like who you are when you've signed in. Forget it, and "
	    "you're signed out there.</p>");
	if (n == 0)
		buf_str(b, "<p>There are none.");
	buf_str(b, "<div class=grid>");
	for (i = 0; i < n; i++) {
		buf_str(b, "<div><a href=\"https://");
		put_html(b, host[i]);
		buf_str(b, "/\"><b>");
		put_html(b, host[i]);
		buf_str(b, "</b></a><a class=x title='Forget' href=\""
		    "about:sites?forget=");
		put_value(b, host[i]);
		buf_str(b, "\">&#x2715;</a></div>");
		free(host[i]);
	}
	buf_str(b, "</div><p><a href=about:forget>Forget all of them...</a>");
	free(host);
}

static void
help_page(struct buf *b)
{
	int i;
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

	buf_str(b, "<title>Help</title><h1>Help</h1><table>");
	for (i = 0; i < COUNT(keys); i++)
		buf_printf(b, "<tr><td><kbd>%s</kbd><td>%s", keys[i][0],
		    keys[i][1]);
	buf_str(b, "</table><h2>What it remembers</h2><p>Bookmarks, <a "
	    "href=about:history>where you were</a>, the tabs that were open, "
	    "and <a href=about:sites>what sites keep here</a>, so that you "
	    "stay signed in. It's all on this computer, and <a "
	    "href=about:forget>you can make it forget</a>. The tabs only open "
	    "again if that's checked in the menu.<h2>What it can't do yet</h2>"
	    "<p>There's no video or sound, and there are no frames, 3D "
	    "graphics or AVIF pictures. Pages that need a lot of JavaScript "
	    "are slow.<h2>About</h2><p>This is bryBrowser " VERSION ", a "
	    "browser for the bryairBSD desktop, written from scratch.");
}

static bool
checked(const char *url, const char *name)
{
	char *v = value_of(url, name);
	bool on = v != NULL && *v != '\0';

	free(v);
	return on;
}

static void
forget_page(struct buf *b, const char *url)
{
	bool past = checked(url, "history"), kept = checked(url, "sites");

	if (past) {
		been_forget();
		net_forget(NULL);	/* It tells, too. */
		if (own_forgot_past != NULL)
			own_forgot_past();
	}
	if (kept) {
		sites_forget(NULL);
		if (own_forgot != NULL)
			own_forgot(NULL);
	}
	buf_str(b, "<title>Forget things</title><h1>Forget things</h1>");
	if (past || kept)
		buf_printf(b, "<p>%s forgotten.</p><p><a href=about:start>Go "
		    "on</a>", past && kept ? "Your history and what sites "
		    "kept are" : past ? "Your history is" : "What sites kept "
		    "is");
	else
		buf_str(b, "<form class=plain action='about:forget'>"
		    "<label><input type=checkbox name=history value=1 checked>"
		    "Where you were</label><label><input type=checkbox "
		    "name=sites value=1 checked>What sites keep here. You'll be "
		    "signed out everywhere.</label><p><button>Forget</button>"
		    "</form><p>Bookmarks and downloads stay.");
}

char *
own_page(const char *url, char **shown)
{
	struct buf b = { 0 };
	size_t n = strcspn(url, "?#");
	char *name = xstrndup(url, n), *host;
	int i;

	*shown = NULL;
	buf_str(&b, own_css);
	if (strcmp(name, "about:unmark") == 0 && url[n] == '?') {
		i = mark_find(url + n + 1);
		if (i >= 0)
			mark_toggle(url + n + 1, "");
		*shown = xstrdup("about:start");
		start_page(&b);
	} else if (strcmp(name, "about:start") == 0)
		start_page(&b);
	else if (strcmp(name, "about:history") == 0)
		history_page(&b, url);
	else if (strcmp(name, "about:sites") == 0) {
		host = value_of(url, "forget");
		if (host != NULL && *host != '\0') {
			sites_forget(host);
			if (own_forgot != NULL)
				own_forgot(host);
			*shown = xstrdup(name);
		}
		free(host);
		sites_page(&b);
	} else if (strcmp(name, "about:forget") == 0) {
		forget_page(&b, url);
		*shown = xstrdup(name);
	} else if (strcmp(name, "about:help") == 0)
		help_page(&b);
	else if (strcmp(name, "about:blank") == 0)
		b.p[b.n = 0] = '\0';
	else
		buf_free(&b);
	free(name);
	if (*shown == NULL)
		*shown = xstrdup(url);
	return b.p;
}
