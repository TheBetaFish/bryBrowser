/* SPDX-License-Identifier: 0BSD */
#include "own.h"
#include "crypto.h"
#include "logins.h"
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
    "body{font-family:system-ui,sans-serif;max-width:760px;margin:0 auto;"
    "padding:40px 24px;line-height:1.5;"
    "background:light-dark(#f3f5f8,#1c1c1e)}"
    "h1{font-size:28px;margin:0 0 20px}h2{font-size:16px;margin:28px 0 10px;"
    "color:var(--soft)}"
    "form{display:flex;gap:8px;margin:0 0 8px}"
    "input[name=q],.q,input[name=block],input[type=password]{flex:1;font-size:16px;padding:9px 12px;"
    "border-radius:8px}"
    "button{font-size:15px;padding:0 18px;border-radius:8px;min-height:38px}"
    ".grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(210px,"
    "1fr));gap:10px}"
    ".grid div{position:relative}"
    ".grid a:first-child{display:block;background:var(--card);border:1px "
    "solid var(--line);border-radius:8px;padding:10px 30px 10px 14px;"
    "text-decoration:none}"
    ".grid b,.grid span{display:block;white-space:nowrap;overflow:hidden;"
    "text-overflow:ellipsis;"
    "color:canvastext}.grid span{font-size:13px;color:var(--soft)}"
    ".x{position:absolute;right:8px;top:6px;color:var(--soft);"
    "text-decoration:none}"
    "p{color:var(--soft)}"
    ".list a{display:flex;gap:16px;padding:6px 0;border-bottom:1px solid "
    "var(--line);text-decoration:none}.list b{flex:1;font-weight:normal;"
    "overflow:hidden;white-space:nowrap}.list span{color:var(--soft)}"
    ".logins{width:100%;margin:0 0 20px}td{padding:4px 20px 4px 0}td:first-child{white-space:nowrap}"
    ".list time{color:var(--soft);min-width:44px}"
    ".tools{display:flex;gap:18px;align-items:center;margin:0 0 20px}"
    "label{display:block;margin:10px 0}label input{margin-right:8px}"
    ".plain{display:block}time{font-variant-numeric:tabular-nums}"
    ".grid a:first-child{transition:transform .15s,border-color .15s}"
    ".grid a:first-child:hover{transform:translateY(-2px);border-color:"
    "light-dark(#a9b4c6,#64646c)}button{transition:filter .15s}button:hover{"
    "filter:brightness(1.06)}"
    "@media(prefers-reduced-motion:reduce){*{transition:none!important}}"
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

static bool
checked(const char *url, const char *name)
{
	char *v = value_of(url, name);
	bool on = v != NULL && *v != '\0';

	free(v);
	return on;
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

	if (settings.private)
		buf_str(b, "<style>:root{background:light-dark(#efeaf9,"
		    "#1d1826)}body{background:none}</style>");
	buf_printf(b, "<title>New tab</title><h1>%s</h1>", settings.private ?
	    "Private window" : "bryBrowser");
	i = (int)strcspn(url_search, "?");
	n = (int)strcspn(url_search + i + 1, "=");
	buf_printf(b, "<form action='%.*s'><input name='%.*s' class=q "
	    "placeholder='Search the web with %s'><button>Search</button>"
	    "</form>", i, url_search, n, url_search + i + 1, searches[
	    settings.search].name);
	n = 0;
	if (settings.private)
		buf_str(b, "<p>What you do in here isn't kept: not where you "
		    "were, not who you are to sites, and no copies of what's "
		    "on them. You aren't signed in anywhere, and when the "
		    "window is closed, all of it is forgotten. Downloads "
		    "stay.</p><p>Sites, whoever runs the network and your "
		    "internet provider still see that you're there.</p>");
	if (nmarks > 0)
		buf_str(b, "<h2>Bookmarks</h2><div class=grid>");
	for (i = 0; i < nmarks; i++) {
		buf_str(b, "<div>");
		put_link(b, marks[i].url, marks[i].title);
		if (!settings.private) {
			buf_str(b, "<a class=x title='Remove' "
			    "href=\"about:unmark?");
			put_html(b, marks[i].url);
			buf_str(b, "\">&#x2715;</a>");
		}
		buf_str(b, "</div>");
	}
	buf_str(b, nmarks > 0 ? "</div>" : settings.private ? "" : "<p>Bookmarks will be here. Ctrl+D "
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
	buf_printf(b, "<p>%s<a href=about:sites>Sites</a> &nbsp; "
	    "<a href=about:passwords>Passwords</a> &nbsp; "
	    "<a href=about:settings>Settings</a> &nbsp; "
	    "<a href=about:help>Help</a>", settings.private ? "" :
	    "<a href=about:history>History</a> &nbsp; ");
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
		{ "Ctrl+Shift+P", "A private window: nothing in it is kept" },
		{ "Ctrl+Tab, Ctrl+1 to 9", "Go to another tab" },
		{ "Alt+Left, Alt+Right", "Back and forward" },
		{ "F5, Esc", "Load it again, stop loading" },
		{ "Ctrl+F, F3", "Find words on the page, and the next "
		    "ones" },
		{ "Ctrl+Plus, Ctrl+Minus, Ctrl+0", "Bigger, smaller, "
		    "as it was" },
		{ "Ctrl+J", "Downloads" },
		{ "Ctrl+,", "Settings" },
		{ "Ctrl+D", "Add a bookmark, or remove it" },
		{ "Ctrl+S, Ctrl+U", "Save the page, show its source" },
		{ "Ctrl+P", "Print it, or make a PDF file" },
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
	    "again if that's on in the <a href=about:settings>settings</a>.<h2>What it can't do yet</h2>"
	    "<p>It can't show H.264 films, which most MP4 files have: "
	    "of those it only plays the sound. There are no 3D graphics or AVIF pictures. Pages "
	    "that need a lot of JavaScript are slow.<h2>About</h2><p>This is bryBrowser " VERSION ", a "
	    "browser for the bryairBSD desktop, written from scratch.");
}

static void
password_field(struct buf *b, const char *name, const char *hint)
{
	buf_printf(b, "<input type=password name=%s %splaceholder=\"%s\">", name,
	    strcmp(name, "open") == 0 ? "autofocus " : "", hint);
}

/* True if something was done, so that the address shouldn't stay. */
static bool
passwords_page(struct buf *b, const char *url)
{
	char *open = value_of(url, "open"), *guard = value_of(url, "guard"),
	    *again = value_of(url, "again"), *arg;
	const char *say = NULL, *at;
	int i, show = -1, n;
	bool done = strchr(url, '?') != NULL, ok = true;

	if (settings.private) {
		buf_str(b, "<title>Passwords</title><h1>Passwords</h1><p>"
		    "They aren't used in private windows.");
		return done;
	}
	if (open != NULL && logins_shut() && !logins_open(open))
		say = "That's not the password.";
	if (guard != NULL && again != NULL && !logins_shut()) {
		if (*guard == '\0')
			say = "There has to be something in it.";
		else if (strcmp(guard, again) != 0)
			say = "Those two aren't the same.";
		else {
			ok = logins_guard(guard);
			say = "They're encrypted now. Don't forget that "
			    "password: nobody can open them without it.";
		}
	}
	if (checked(url, "unguard") && !logins_shut()) {
		ok = logins_guard(NULL);
		say = "They're no longer encrypted.";
	}
	if (checked(url, "close"))
		logins_close();
	/* A page that's older than the list could mean another one. */
	arg = value_of(url, "turn");
	if (arg != NULL && strtoul(arg, NULL, 10) == logins_turn) {
		char *which = value_of(url, "drop");

		if (which != NULL && atoi(which) >= 0 && atoi(which) < nlogins)
			ok = login_drop(atoi(which));
		free(which);
		which = value_of(url, "show");
		if (which != NULL)
			show = atoi(which);
		free(which);
	}
	free(arg);
	arg = value_of(url, "ask");
	if (arg != NULL)
		login_never_set(arg, false);
	free(arg);
	if (!ok)
		say = "It couldn't be written down.";

	buf_str(b, "<title>Passwords</title><h1>Passwords</h1>");
	if (say != NULL)
		buf_printf(b, "<p><b>%s</b>", say);
	if (logins_shut()) {
		buf_str(b, "<p>They're encrypted. Say the password that you "
		    "gave them, and they can be used until the browser is "
		    "closed.<form action='about:passwords'>");
		password_field(b, "open", "Password");
		buf_str(b, "<button>Unlock</button></form>");
		goto end;
	}
	if (nlogins == 0)
		buf_str(b, "<p>There are none yet. When you sign in somewhere, "
		    "you're asked if the password should be saved. Later, "
		    "click in the field for your name there, and pick it.");
	else
		buf_str(b, "<table class=logins>");
	for (i = 0; i < nlogins; i++) {
		const struct login *l = &logins[i];
		const char *host = strstr(l->origin, "//");

		buf_str(b, "<tr><td><a href=\"");
		put_html(b, l->origin);
		buf_str(b, "\">");
		put_html(b, host != NULL ? host + 2 : l->origin);
		buf_str(b, "</a><td>");
		put_html(b, *l->name != '\0' ? l->name : "(no name)");
		buf_str(b, "<td>");
		if (i == show) {
			buf_str(b, "<code>");
			put_html(b, l->word);
			buf_str(b, "</code>");
		} else
			buf_printf(b, "<a href='about:passwords?turn=%u&amp;"
			    "show=%d'>Show</a>", logins_turn, i);
		buf_printf(b, "<td><a href='about:passwords?turn=%u&amp;"
		    "drop=%d'>Remove</a>", logins_turn, i);
	}
	if (nlogins > 0)
		buf_str(b, "</table>");
	for (n = 0, at = NULL; (arg = login_never_next(&at)) != NULL; free(
	    arg)) {
		buf_str(b, n++ == 0 ? "<h2>Not asked for here</h2><div "
		    "class=grid>" : "");
		buf_str(b, "<div><a><b>");
		put_html(b, arg);
		buf_str(b, "</b></a><a class=x title='Ask again' href=\""
		    "about:passwords?ask=");
		put_value(b, arg);
		buf_str(b, "\">&#x2715;</a></div>");
	}
	buf_str(b, n > 0 ? "</div>" : "");
	buf_str(b, "<h2>Who can read them</h2>");
	if (logins_guarded())
		buf_str(b, "<p>They're encrypted on the disk. <p class=tools>"
		    "<a href='about:passwords?close=1'>Lock them now</a> "
		    "<a href='about:passwords?unguard=1'>Don't encrypt them "
		    "any more</a>");
	else {
		buf_str(b, "<p>Pages only get the one that you pick, and only "
		    "their own. But whoever can read your files can read these, "
		    "too, unless you give them a password of their own:<form "
		    "action='about:passwords'>");
		password_field(b, "guard", "A password for all of them");
		password_field(b, "again", "The same again");
		buf_str(b, "<button>Encrypt</button></form>");
	}
end:
	if (open != NULL)
		wipe(open, strlen(open));
	if (guard != NULL)
		wipe(guard, strlen(guard));
	if (again != NULL)
		wipe(again, strlen(again));
	free(open);
	free(guard);
	free(again);
	return done;
}

/* What's typed or checked on this page is changed right away. */
static bool
ads_page(struct buf *b, const char *url)
{
	static const struct { const char *arg; bool more, on; } ways[] = {
		{ "let", false, true }, { "unlet", false, false },
		{ "block", true, true }, { "unblock", true, false },
	};
	const char *at;
	char *v;
	bool done = false, fine = true;
	int i;

	for (i = 0; i < COUNT(ways); i++) {
		v = value_of(url, ways[i].arg);
		if (v != NULL && *v != '\0') {
			if (ways[i].more)
				fine = ads_more_set(v, ways[i].on);
			else
				ads_let_set(v, ways[i].on);
			done = true;
		}
		free(v);
	}
	buf_str(b, "<title>Ads</title><h1>Ads</h1><p>What's only there to "
	    "show ads or to follow you around isn't loaded. If a site doesn't "
	    "work because of that, or you want it to earn something, click on "
	    "the lock in front of its address, and turn <b>Block ads</b> off."
	    "</p><h2>Sites "
	    "that may show them</h2>");
	for (i = 0, at = NULL; (v = ads_let_next(&at)) != NULL; free(v)) {
		buf_str(b, i++ == 0 ? "<div class=grid>" : "");
		buf_str(b, "<div><a href=\"https://");
		put_html(b, v);
		buf_str(b, "/\"><b>");
		put_html(b, v);
		buf_str(b, "</b></a><a class=x title='Block them again' "
		    "href=\"about:ads?unlet=");
		put_value(b, v);
		buf_str(b, "\">&#x2715;</a></div>");
	}
	buf_str(b, i > 0 ? "</div>" : "<p>There are none.");
	buf_str(b, "<h2>Others that you don't want</h2><form "
	    "action='about:ads'><input name=block placeholder='A host, like "
	    "ads.example.com'><button>Block</button></form>");
	if (!fine)
		buf_str(b, "<p>That's not the name of a host.");
	for (i = 0, at = NULL; (v = ads_more_next(&at)) != NULL; free(v)) {
		buf_str(b, i++ == 0 ? "<div class=grid>" : "");
		buf_str(b, "<div><a><b>");
		put_html(b, v);
		buf_str(b, "</b></a><a class=x title='Allow it' "
		    "href=\"about:ads?unblock=");
		put_value(b, v);
		buf_str(b, "\">&#x2715;</a></div>");
	}
	buf_str(b, i > 0 ? "</div>" : "<p>Sites can't load anything from "
	    "these, but you can still go there.");
	return done;
}

/* One thing that can be on or off: a click changes it. */
static void
put_switch(struct buf *b, const char *name, bool on, const char *title,
    const char *more)
{
	buf_printf(b, "<a class='set%s' href='about:settings?%s=%d'><span><b>%s"
	    "</b><small>%s</small></span><i></i></a>", on ? " on" : "", name,
	    !on, title, more);
}

static bool
settings_page(struct buf *b, const char *url)
{
	static const struct { const char *name; bool *is, not; } which[] = {
		{ "scripts", &settings.no_scripts, true },
		{ "tabs", &settings.fresh, true },
		{ "glide", &settings.jumps, true },
		{ "letters", &settings.own_letters, true },
		{ "motion", &settings.still, true },
	};
	bool done = false;
	char *v;
	int i, k;

	for (i = 0; i < COUNT(which); i++) {
		if ((v = value_of(url, which[i].name)) != NULL) {
			*which[i].is = (strcmp(v, "1") == 0) != which[i].not;
			done = true;
		}
		free(v);
	}
	if ((v = value_of(url, "search")) != NULL) {
		k = atoi(v);
		if (k >= 0 && k < nsearches)
			settings.search = k;
		done = true;
	}
	free(v);
	if (done) {
		settings_changed();
		tabs_changed();
	}
	buf_str(b, "<title>Settings</title><style>.set{display:flex;"
	    "align-items:center;gap:16px;padding:12px 16px;margin:0 0 8px;"
	    "background:var(--card);border:1px solid var(--line);border-radius:"
	    "8px;color:canvastext;text-decoration:none}.set span{flex:1}"
	    ".set b{display:block;font-weight:normal}.set small{color:"
	    "var(--soft)}.set i{width:38px;height:20px;border-radius:10px;"
	    "background:light-dark(#bbb,#666);position:relative}.set i:after{"
	    "content:'';position:absolute;left:2px;top:2px;width:16px;height:"
	    "16px;border-radius:8px;background:#fff}.on i{background:#3b76d6}"
	    ".on i:after{left:20px}.pick{display:flex;flex-wrap:wrap;gap:8px}"
	    ".pick a{padding:7px 16px;border:1px solid var(--line);"
	    "border-radius:8px;background:var(--card);color:canvastext;"
	    "text-decoration:none}.pick .now{background:#3b76d6;color:#fff;"
	    "border-color:#3b76d6}</style><h1>Settings</h1>");
	if (settings.private)
		buf_str(b, "<p>This is a private window: what you change here "
		    "only counts until it's closed.");
	buf_str(b, "<h2>Search the web with</h2><div class=pick>");
	for (i = 0; i < nsearches; i++)
		buf_printf(b, "<a%s href='about:settings?search=%d'>%s</a>",
		    i == settings.search ? " class=now" : "", i,
		    searches[i].name);
	buf_str(b, "</div><h2>The browser</h2>");
	put_switch(b, "tabs", !settings.fresh, "Open the last tabs at start",
	    "You also stay signed in where a site only remembers you until "
	    "the browser is closed.");
	put_switch(b, "glide", !settings.jumps, "Scroll smoothly",
	    "Pages glide instead of jumping.");
	put_switch(b, "motion", !settings.still, "Small animations",
	    "Menus, tabs and buttons come and go softly. Pages are told when "
	    "you don't want that.");
	put_switch(b, "letters", !settings.own_letters, "Use installed fonts",
	    "Else all text is in the desktop's letters, unless a page brings "
	    "its own.");
	put_switch(b, "scripts", !settings.no_scripts, "Run scripts",
	    "Without them, pages are faster and safer, but many don't work.");
	buf_str(b, "<h2>More</h2><div class=pick>"
	    "<a href=about:ads>Ads</a><a href=about:passwords>Passwords</a>"
	    "<a href=about:sites>Sites and sign-ins</a>"
	    "<a href=about:history>History</a>"
	    "<a href=about:forget>Forget things</a>"
	    "<a href=about:help>Help</a></div><p>What's about one site only, "
	    "like <b>compatibility mode</b>, is behind the lock in front of its "
	    "address.");
	return done;
}

static void
forget_page(struct buf *b, const char *url)
{
	bool past = checked(url, "history"), kept = checked(url, "sites"),
	    words = checked(url, "passwords");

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
	if (words)
		logins_forget();
	if (past || kept || words)
		buf_str(b, "<p>That's forgotten.</p><p><a href=about:start>Go "
		    "on</a>");
	else
		buf_str(b, "<form class=plain action='about:forget'>"
		    "<label><input type=checkbox name=history value=1 checked>"
		    "Where you were</label><label><input type=checkbox "
		    "name=sites value=1 checked>What sites keep here. You'll be "
		    "signed out everywhere.</label><label><input "
		    "type=checkbox name=passwords value=1>Passwords that were "
		    "saved</label><p><button>Forget</button>"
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
	if (strcmp(name, "about:unmark") == 0 && url[n] == '?' &&
	    !settings.private) {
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
	} else if (strcmp(name, "about:ads") == 0) {
		if (ads_page(&b, url))
			*shown = xstrdup(name);
	} else if (strcmp(name, "about:settings") == 0) {
		if (settings_page(&b, url))
			*shown = xstrdup(name);
	} else if (strcmp(name, "about:passwords") == 0) {
		if (passwords_page(&b, url))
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
