/* SPDX-License-Identifier: 0BSD */
/* Tabs: each shows a page that has a process of its own. This side of them is
 * trusted, the other isn't. */
#include "tab.h"
#include "speaker.h"
#include "cell.h"
#include "fonts.h"
#include "letters.h"
#include "cookies.h"
#include "downs.h"
#include "fetch.h"
#include "kin.h"
#include "own.h"
#include "page.h"
#include "recall.h"
#include "view.h"
#include "zone.h"

#include <sys/mman.h>
#include <sys/stat.h>

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum {
	PAST_MOST = 32 * 1024 * 1024,	/* of pages, for each tab */
	PAST_LONG = 200, PAST_KEPT = 30,	/* and in the file */
	STUCK = 5000,			/* ms without an answer */
	SESSION_MOST = 5 * 1024 * 1024,
	TITLE_MOST = 1000, URL_MOST = 2 << 20,
};

struct tabs tabs = { .zoom = 1, .dump = -1 };

/* What a page waits for */
struct wanted {
	struct wanted *next;
	struct tab *t;			/* NULL: it's gone */
	int id;
	struct request *r;
	struct fetch *f;		/* of a script, or NULL */
	bool begun;			/* a part of it is there */
};

static struct wanted *wanted;
static int last_doc, last_tab, last_room;
static struct tab *graves;		/* they may still be in use */

static char *
copy_of(const char *s)
{
	return s != NULL ? xstrdup(s) : NULL;
}

const char *
tab_title(const struct tab *t)
{
	return t->title != NULL && t->title[0] != '\0' ? t->title : t->url;
}

bool
tab_in_use(const struct tab *t)
{
	return tabs.n > 0 && tab_top((struct tab *)(uintptr_t)t) == tabs.tab[
	    tabs.cur];
}

bool
tab_busy(const struct tab *t)
{
	return t->loading != NULL || (t->live && t->busy);
}

/* ---- Where it's been ---- */

static void
past_free(struct past *q)
{
	free(q->url);
	free(q->title);
	free(q->state);
	free(q->type);
	free(q->charset);
	free(q->refresh);
	free(q->rules);
	free(q->from);
	free(q->base);
	buf_free(&q->data);
	memset(q, 0, sizeof(*q));
}

/* Remember the page as it is, before it's left. */
static void
past_leave(struct tab *t)
{
	struct past *q;

	if (t->npast == 0)
		return;
	q = &t->past[t->at];
	q->x = t->x;
	q->y = t->y;
	free(q->title);
	q->title = xstrdup(tab_title(t));
}

static struct past *
past_add(struct tab *t, const char *url)
{
	struct past *q;
	int i;

	for (i = t->at + 1; i < t->npast; i++)
		past_free(&t->past[i]);
	t->npast = t->npast > 0 ? t->at + 1 : 0;
	if (t->npast >= PAST_LONG) {
		past_free(&t->past[0]);
		memmove(t->past, t->past + 1, sizeof(*t->past) *
		    (size_t)--t->npast);
	}
	t->past = xrealloc(t->past, sizeof(*t->past) * (size_t)(t->npast +
	    1));
	t->at = t->npast++;
	q = &t->past[t->at];
	memset(q, 0, sizeof(*q));
	q->url = xstrdup(url);
	return q;
}

/* Not too much of it: the oldest ones can be asked for again. */
static void
past_trim(struct tab *t)
{
	size_t all = 0;
	int i;

	for (i = t->npast - 1; i >= 0; i--) {
		struct past *q = &t->past[i];

		if (q->data.n > PAST_MOST / 4 && i != t->at)
			q->there = false;
		if (q->there)
			all += q->data.n;
		if (all > PAST_MOST && i != t->at)
			q->there = false;
		if (!q->there)
			buf_free(&q->data);
	}
}

/* ---- Its process ---- */

void
room_free(struct room *r)
{
	if (r->px != NULL)
		munmap(r->px, r->size * 2);
	memset(r, 0, sizeof(*r));
}

/* A page has something to play. */
static void
hear_sound(struct tab *t)
{
	void *p;
	int fd;

	if (t->voices == NULL) {
		fd = cell_share(sizeof(struct voices));
		p = fd >= 0 ? mmap(NULL, sizeof(struct voices), PROT_READ |
		    PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
		if (p == MAP_FAILED) {
			if (fd >= 0)
				close(fd);
			return;
		}
		t->voices = p;
		speaker_add(t->voices);
		t->muted = tab_top(t)->muted;
		speaker_hush(t->voices, t->muted);
		wire_begin(&t->to, TO_SOUND);
		wire_give(&t->to, fd);
		wire_end(&t->to);
	}
	speaker_wake();
}

/* The page's process ends. The last picture of it stays for a while. */
static void
cell_leave(struct tab *t)
{
	struct wanted *w;

	kin_leave(t);
	if (t->live) {
		cell_end(t->cell);
		wire_close(&t->to);
	}
	t->live = false;
	t->cell = 0;
	t->to.fd = -1;
	free(t->why);
	t->why = NULL;
	for (w = wanted; w != NULL; w = w->next)
		if (w->t == t) {
			w->t = NULL;
			net_stop(w->r);
		}
	if (t->voices != NULL)
		speaker_drop(t->voices);
	t->voices = NULL;
	free(t->said);
	t->said = NULL;
	t->says = 0;
	t->much = t->hush = t->stuck = t->busy = t->scripts = t->words = false;
	t->pinged = 0;
	t->nfound = t->found_at = 0;
	free(t->over);
	t->over = NULL;
	/* What's shown is from the room that's old now. */
	if (t->room.px != NULL) {
		if (t->front >= 0 && !t->front_old) {
			room_free(&t->old);
			t->old = t->room;
			t->front_old = true;
			memset(&t->room, 0, sizeof(t->room));
		} else
			room_free(&t->room);
	}
	t->before = 0;
	t->w = t->h = 0;
	t->shown = SHOW_NOT;
	t->in_use = t->focused = false;
}

static void
said_int(struct tab *t, int what, int64_t v)
{
	if (!t->live)
		return;
	put_int(wire_begin(&t->to, what), v);
	wire_end(&t->to);
}

static void
said_text(struct tab *t, int what, const char *s)
{
	if (!t->live)
		return;
	put_text(wire_begin(&t->to, what), s);
	wire_end(&t->to);
}

void
tab_do(struct tab *t, int what)
{
	said_int(t, TO_DO, what);
}

/* ---- Installed fonts ---- */

enum { ASKS_MOST = 64 };
char *tabs_letters;
/* Who waits for an answer. Tickets go up; 0 is the list, and those below it are
 * the window's own. */
static struct { int ticket, tab, id; } font_asks[ASKS_MOST];
static int nfont_asks, last_ticket;

static void
font_answer(struct tab *t, int id, int fd, int at)
{
	struct stat st;
	struct buf *b;

	if (fd >= 0 && fstat(fd, &st) != 0) {
		close(fd);
		fd = -1;
	}
	if (t == NULL || !t->live) {
		if (fd >= 0)
			close(fd);
		return;
	}
	b = wire_begin(&t->to, TO_FONT);
	put_int(b, id);
	put_int(b, fd >= 0 ? (int64_t)st.st_size : 0);
	put_int(b, at);
	if (fd >= 0)
		wire_give(&t->to, fd);
	wire_end(&t->to);
}

static struct tab *
tab_numbered(int id)
{
	struct tab *t;
	int i;

	for (i = 0; i < tabs.n; i++)
		for (t = tabs.tab[i]; t != NULL; t = tab_next_in(tabs.tab[i],
		    t))
			if (t->id == id)
				return t;
	return NULL;
}

static void
font_wanted(struct tab *t, struct reader *r)
{
	int id = (int)get_int(r);
	const char *what = get_line(r);

	if (r->bad)
		return;
	if (fonts_fd() < 0 || nfont_asks == ASKS_MOST || settings.own_letters ||
	    !(starts(what, "name\n") || starts(what, "letter\n") ||
	    starts(what, "picture\n"))) {
		font_answer(t, id, -1, 0);
		return;
	}
	font_asks[nfont_asks].ticket = ++last_ticket;
	font_asks[nfont_asks].tab = t->id;
	font_asks[nfont_asks++].id = id;
	fonts_ask(last_ticket, what);
}

/* The window's own words */
static int
font_own(int ticket, const char *what, size_t *size, int *at)
{
	(void)size;
	(void)at;
	if (fonts_fd() < 0)
		return -1;
	fonts_ask(-ticket, what);
	return FONT_LATER;
}

static const char *
letters_known(void)
{
	return tabs_letters != NULL && !settings.own_letters ? tabs_letters :
	    "";
}

void
tabs_fonts(void)
{
	struct fonts_answer a;
	struct stat st;
	int i;

	letters_ask = font_own;
	while (fonts_hear(&a)) {
		if (a.ticket == 0) {
			free(tabs_letters);
			tabs_letters = a.text;
			tabs_look();
			continue;
		}
		free(a.text);
		if (a.ticket < 0) {
			letters_came(-a.ticket, a.fd, a.fd >= 0 && fstat(a.fd,
			    &st) == 0 ? (size_t)st.st_size : 0, a.at);
			tabs.changed = true;
			continue;
		}
		for (i = 0; i < nfont_asks && font_asks[i].ticket != a.ticket;
		    i++)
			;
		if (i == nfont_asks) {
			if (a.fd >= 0)
				close(a.fd);
			continue;
		}
		font_answer(tab_numbered(font_asks[i].tab), font_asks[i].id,
		    a.fd, a.at);
		font_asks[i] = font_asks[--nfont_asks];
	}
	/* Nobody is there any more to answer. */
	while (fonts_fd() < 0 && nfont_asks > 0) {
		nfont_asks--;
		font_answer(tab_numbered(font_asks[nfont_asks].tab),
		    font_asks[nfont_asks].id, -1, 0);
	}
}

static void
look_tell(struct tab *t)
{
	struct buf *b;

	if (!t->live)
		return;
	said_text(t, TO_FONTS, letters_known());
	b = wire_begin(&t->to, TO_LOOK);
	put_int(b, tabs.dark);
	put_int(b, tabs.accent);
	put_int(b, !settings.no_scripts);
	put_int(b, tabs.talks);
	put_int(b, compat_for(tab_top(t)->url));
	put_int(b, ads_off(tab_top(t)->url));
	put_int(b, settings.jumps);
	put_int(b, settings.still);
	wire_end(&t->to);
}

void
tabs_look(void)
{
	struct tab *t;
	int i;

	letters_installed(letters_known());
	for (i = 0; i < tabs.n; i++)
		for (t = tabs.tab[i]; t != NULL; t = tab_next_in(tabs.tab[i],
		    t))
			look_tell(t);
}

/* Memory for two pictures of this size, and a bit more if the window grows */
static void
room_make(struct tab *t, int w, int h)
{
	size_t n = (size_t)w * (size_t)h * 4, most = n;
	struct buf *b;
	void *px;
	int fd;

	/* More than can be seen, for the window to scroll it */
	if (t->up == NULL && tabs.dump < 0 && n < 48 << 20) {
		n *= 3;
		most = n / 3 * 5;
		most = most > 64 << 20 ? n > 64 << 20 ? n : 64 << 20 : most;
	} else
		most += n / 4;
	if (t->room.px != NULL && t->room.size >= n)
		return;
	n = most;
	n = (n + 65535) / 65536 * 65536;
	fd = cell_share(n * 2);
	px = fd >= 0 ? mmap(NULL, n * 2, PROT_READ, MAP_SHARED, fd, 0) :
	    MAP_FAILED;
	if (px == MAP_FAILED) {
		if (fd >= 0)
			close(fd);
		return;
	}
	if (t->front >= 0 && !t->front_old) {
		room_free(&t->old);
		t->old = t->room;
		t->front_old = true;
	} else
		room_free(&t->room);
	t->before = 0;
	t->room = (struct room){ px, n, ++last_room };
	b = wire_begin(&t->to, TO_ROOM);
	put_int(b, t->room.number);
	put_int(b, (int64_t)n);
	wire_give(&t->to, fd);
	wire_end(&t->to);
}

/* Its size, and whether it can be seen and used, if that's different */
void
tab_place(struct tab *t, int w, int h, int shown, bool in_use, bool focused)
{
	struct buf *b;

	/* What's inside may have the keys instead. */
	if (t->up == NULL) {
		t->active = focused;
		focused = focused && t->keys == NULL;
	}
	if (!t->live)
		return;
	if (w != t->w || h != t->h || tabs.zoom != t->zoom) {
		if (shown == SHOW_IT)
			room_make(t, w, h);
		b = wire_begin(&t->to, TO_SIZE);
		put_int(b, w);
		put_int(b, h);
		put_real(b, (double)tabs.zoom);
		put_int(b, tabs.bar);
		wire_end(&t->to);
		t->w = w;
		t->h = h;
		t->zoom = tabs.zoom;
	} else if (shown == SHOW_IT && t->shown != SHOW_IT)
		room_make(t, w, h);
	if (shown != t->shown) {
		said_int(t, TO_SHOW, shown);
		t->shown = shown;
	}
	if (in_use != t->in_use || focused != t->focused) {
		b = wire_begin(&t->to, TO_FOCUS);
		put_int(b, in_use);
		put_int(b, focused);
		wire_end(&t->to);
		t->in_use = in_use;
		t->focused = focused;
	}
	kin_place(t);
}

/* May it keep something? */
static bool
keeps(const struct tab *t)
{
	return t->kind <= KIN_FRAME && (strcmp(t->origin, "null") != 0 ||
	    starts(kin_rights(t), "file:"));
}

static void
kept_tell(struct tab *t, bool session, bool news, const char *key,
    const char *value)
{
	struct buf *b = wire_begin(&t->to, TO_STORE);

	put_int(b, session);
	put_int(b, news);
	put_text(b, key);
	put_text(b, value);
	wire_end(&t->to);
}

void
tab_dump(struct tab *t, bool now)
{
	struct buf *b;

	if (!t->live)
		return;
	b = wire_begin(&t->to, TO_DUMP);
	put_int(b, tabs.dump);
	put_int(b, tabs.w);
	put_int(b, tabs.h);
	put_int(b, tabs.after);
	put_int(b, now);
	wire_end(&t->to);
}

/* Show what's in the past, at the place where the tab is now, in a new process.
 * Back: scroll to where it was. */
static void
page_show_past(struct tab *t, bool back, const char *error, int status)
{
	struct past *q = &t->past[t->at];
	const struct kept *k;
	struct buf *b;

	/* What's in a file could be from anybody, and other files are next to
	 * it. So it can't tell anyone about them. */
	if (starts(q->url, "file:"))
		t->offline = t->online == NULL || !url_same_page(t->online,
		    q->url);
	else if (starts(q->url, "http"))
		t->offline = false;
	t->asked = false;

	cell_leave(t);
	free(t->url);
	t->url = xstrdup(q->url);
	free(t->title);
	t->title = NULL;
	free(t->from);
	t->from = copy_of(q->from);
	free(t->base);
	t->base = copy_of(q->base);
	t->loaded = false;
	kin_origin(t);
	t->secure = q->secure;
	t->doc_id = q->doc_id = ++last_doc;
	t->x = back ? q->x : 0;
	t->y = back ? q->y : 0;
	t->high = 0;
	t->ads = 0;
	t->asleep = false;
	tabs.changed = true;
	tabs_changed();
	t->to.fd = cell_new(&t->cell);
	t->to.dead = false;
	if (t->to.fd < 0) {
		kin_loaded(t);
		tabs.notice("There's no process for this page: that's more "
		    "than the system allows.");
		return;
	}
	t->live = true;
	look_tell(t);
	kin_tell(t);
	if (t->up != NULL)
		kin_place(t->up);
	else
		tab_place(t, tabs.w, tabs.h, tab_in_use(t) ? SHOW_IT : SHOW_NOT,
		    false, false);
	if (keeps(t)) {
		for (k = site_kept(t->jar); k != NULL; k = k->next)
			kept_tell(t, false, false, k->key, k->value);
		for (k = tab_top(t)->session; k != NULL; k = k->next)
			if (strcmp(k->origin, t->jar) == 0)
				kept_tell(t, true, false, k->key, k->value);
	}
	b = wire_begin(&t->to, TO_BEEN);
	been_known(kin_rights(t), b);
	wire_end(&t->to);
	b = wire_begin(&t->to, TO_PAGE);
	put_text(b, q->url);
	put_text(b, q->type);
	put_text(b, q->charset);
	put_text(b, q->refresh);
	put_text(b, q->rules);
	put_text(b, error);
	put_int(b, status);
	put_int(b, t->npast);
	put_text(b, q->state);
	put_int(b, back);
	put_real(b, (double)q->x);
	put_real(b, (double)q->y);
	put_int(b, t->refreshed);
	put_bytes(b, error != NULL ? "" : q->data.p, error != NULL ? 0 :
	    q->data.n);
	wire_end(&t->to);
	if (tabs.dump >= 0 && t->up == NULL)
		tab_dump(t, false);
	if (tabs.find != NULL && *tabs.find != '\0' && tabs.n > 0 && t ==
	    tabs.tab[tabs.cur])
		tab_find(t, tabs.find, false);
	past_trim(t);
}

/* The process ended by itself, or had to. */
static void
crashed(struct tab *t, const char *what, const char *why)
{
	struct buf *b;
	char *all;

	cell_leave(t);
	if (t->kind > KIN_FRAME) {
		b = wire_begin(&t->up->to, TO_FAILED);
		put_int(b, t->inner);
		put_text(b, "The worker has ended by itself.");
		wire_end(&t->up->to);
		return;
	}
	if (t->npast == 0 || t->crashed) {
		if (t->up == NULL)
			tabs.notice(what);
		kin_loaded(t);
		return;
	}
	all = why != NULL && *why != '\0' ? xprintf("%s\n\nWhere it was: %s",
	    what, why) : xstrdup(what);
	page_show_past(t, false, all, 0);
	free(all);
	t->crashed = true;
}

/* ---- Going somewhere ---- */

void
tab_stop_loading(struct tab *t)
{
	if (t->loading != NULL) {
		t->loading->who = NULL;
		net_stop(t->loading);
		t->loading = NULL;
	}
	free(t->going);
	t->going = NULL;
	t->step = 0;
	t->again = t->replace = t->renew = false;
	tabs.changed = true;
}

void
tab_stop(struct tab *top)
{
	struct tab *t;

	for (t = top; t != NULL; t = tab_next_in(top, t)) {
		if (t->loading != NULL) {
			tab_stop_loading(t);
			if (t->npast == 0)
				kin_loaded(t);
		}
		if (t->live) {
			wire_say(&t->to, TO_STOP);
			wire_say(&t->to, TO_STAY);
		}
		if (t->stuck) {
			char *why = t->why;

			t->why = NULL;
			crashed(t, "You stopped this page, as it didn't answer "
			    "any more. F5 loads it again.", why);
			free(why);
		}
	}
}

/* The browser's own page becomes the tab's. */
static void
own_show(struct tab *t, const char *url, bool new)
{
	char *shown, *html = own_page(url, &shown);
	struct past *q;

	if (starts(url, "about:settings?"))
		tabs_look();

	if (new) {
		past_leave(t);
		q = past_add(t, shown);
	} else {
		q = &t->past[t->at];
		free(q->url);
		q->url = xstrdup(shown);
	}
	free(q->type);
	q->type = xstrdup("text/html");
	free(q->charset);
	q->charset = xstrdup("utf-8");
	buf_free(&q->data);
	if (html != NULL)
		buf_str(&q->data, html);
	q->there = true;
	q->own = true;
	free(html);
	free(shown);
	page_show_past(t, !new, NULL, 200);
}

void
tab_text(struct tab *t, const char *url, const char *type, const char *text,
    size_t n, const char *from, const char *base, const char *rules)
{
	struct buf data = { 0 };
	struct past *q;

	buf_add(&data, text, n);	/* any of these may be its own */
	q = past_add(&(struct tab){ 0 }, url);
	q->type = xstrdup(type);
	q->charset = xstrdup("utf-8");
	q->from = copy_of(from);
	q->base = copy_of(base);
	q->rules = copy_of(rules);
	q->data = data;
	q->there = true;
	while (t->npast > 0)
		past_free(&t->past[--t->npast]);
	free(t->past);
	t->past = q;
	t->npast = 1;
	t->at = 0;
	page_show_past(t, false, NULL, 200);
}

static void tab_got(struct tab *t, struct request *r);

/* This file, by its name */
struct request *
page_given_data(const char *url, const struct buf *data)
{
	struct request *r = xcalloc(1, sizeof(*r));
	const char *dot = strrchr(url, '.');

	r->url = xstrdup(url);
	r->status = 200;
	r->type = xstrdup(dot == NULL ? "text/plain" : starts(dot, ".htm") ||
	    same(dot, ".xhtml") ? "text/html" : same(dot, ".png") || same(dot,
	    ".jpg") || same(dot, ".jpeg") || same(dot, ".gif") || same(dot,
	    ".svg") || same(dot, ".webp") || same(dot, ".avif") ?
	    "image/any" : "text/plain");
	buf_add(&r->data, data->p, data->n);
	return r;
}

/* Read a file while that's still allowed. */
struct request *
page_given(const char *url, const char *path)
{
	struct buf b = { 0 };
	struct request *r;
	char part[8192];
	FILE *f = fopen(path, "rb");
	size_t n;

	while (f != NULL && b.n < 64 * 1024 * 1024 && (n = fread(part, 1,
	    sizeof(part), f)) > 0)
		buf_add(&b, part, n);
	if (f != NULL)
		fclose(f);
	r = page_given_data(url, &b);
	buf_free(&b);
	return r;
}

/* The same file again, as the one that the browser was started with: it may not
 * be able to read that any more. */
static struct request *
given_copy(void)
{
	struct request *r = xcalloc(1, sizeof(*r));

	r->url = xstrdup(tabs.given->url);
	r->status = 200;
	r->type = copy_of(tabs.given->type);
	buf_add(&r->data, tabs.given->data.p, tabs.given->data.n);
	return r;
}

void
tab_load(struct tab *t, const char *url, const char *body, size_t len,
    const char *type, const char *from)
{
	struct request *r;

	if (t->up != NULL && (tab_offline(t, url) || ads_blocked(tab_top(t)->url,
	    url))) {
		tab_top(t)->ads += !tab_top(t)->offline;
		tab_text(t, "about:blank", "text/html", "", 0, kin_nobody,
		    NULL, NULL);
		return;
	}
	t->going = xstrdup(url);
	if (starts(url, "view-source:"))
		url += 12;
	if (tabs.given != NULL && from == NULL && strcmp(url, tabs.given->url) ==
	    0) {
		r = given_copy();
		tab_got(t, r);
		net_free(r);
		return;
	}
	r = xcalloc(1, sizeof(*r));
	r->url = xstrdup(url);
	r->inside = t->up != NULL;
	kin_mark_next(t, url, r);
	if (from != NULL && !starts(from, "about:"))
		r->referrer = xstrdup(from);
	if (body != NULL) {
		r->body = xmalloc(len + 1);
		memcpy(r->body, body, len);
		r->body[len] = '\0';
		r->body_len = len;
		r->body_type = copy_of(type);
	}
	r->who = t;
	r->peeks = t->up == NULL && !starts(t->going, "view-source:");
	t->loading = r;
	tabs.changed = true;
	net_ask(r);
}

void
tab_go(struct tab *t, const char *to, const char *body, size_t len,
    const char *type, const char *from)
{
	char *url = xstrdup(to);	/* it may be the tab's own */

	tab_stop_loading(t);
	t->refreshed = 0;
	t->crashed = false;
	if (t->up != NULL && starts(url, "about:"))
		tab_text(t, "about:blank", "text/html", "", 0, kin_rights(t),
		    t->base, NULL);
	else if (starts(url, "about:"))
		own_show(t, url, true);
	else
		tab_load(t, url, body, len, type, from);
	free(url);
}

void
tab_step(struct tab *t, int by)
{
	struct past *q;
	int to = t->at + by;
	struct buf *b;

	if (t->up != NULL && (to < 0 || to >= t->npast)) {
		tab_step(tab_top(t), by);
		return;
	}
	if (to < 0 || to >= t->npast || by == 0)
		return;
	tab_stop_loading(t);
	past_leave(t);
	q = &t->past[to];
	t->crashed = false;
	if (t->live && q->doc_id == t->doc_id) {
		/* Another place in the same document */
		t->at = to;
		free(t->url);
		t->url = xstrdup(q->url);
		b = wire_begin(&t->to, TO_POP);
		put_text(b, q->url);
		put_text(b, q->state);
		put_real(b, (double)q->x);
		put_real(b, (double)q->y);
		wire_end(&t->to);
		tabs.changed = true;
		tabs_changed();
	} else if (starts(q->url, "about:") && t->up == NULL) {
		t->at = to;
		own_show(t, q->url, false);
	} else if (q->there) {
		t->at = to;
		page_show_past(t, true, NULL, 200);
	} else {
		t->step = by;
		tab_load(t, q->url, NULL, 0, NULL, NULL);
	}
}

void
tab_reload(struct tab *t)
{
	if (t->npast == 0)
		return;
	tab_stop_loading(t);
	t->crashed = false;
	past_leave(t);
	if (t->from != NULL && starts(t->url, "about:"))
		page_show_past(t, false, NULL, 200);
	else if (starts(t->url, "about:"))
		own_show(t, t->url, false);
	else {
		t->again = t->renew = true;
		tab_load(t, t->url, NULL, 0, NULL, NULL);
	}
}

/* It was open the last time, and is looked at now. */
void
tab_wake(struct tab *t)
{
	if (!t->asleep || t->npast == 0)
		return;
	t->asleep = false;
	if (starts(t->url, "about:"))
		own_show(t, t->url, false);
	else {
		t->again = true;
		tab_load(t, t->url, NULL, 0, NULL, NULL);
	}
}

/* Its source, in another tab */
void
tab_source(struct tab *t)
{
	const struct past *q;
	struct past *to;
	struct tab *n;
	char *url;

	if (t->npast == 0 || starts(t->url, "view-source:"))
		return;
	q = &t->past[t->at];
	url = xprintf("view-source:%s", t->url);
	if (!q->there) {
		tab_new(url, true, NULL);
		free(url);
		return;
	}
	n = tab_make(true);
	if (n != NULL) {
		t->past[t->at].there = true;
		to = past_add(n, url);
		to->type = xstrdup("text/plain");
		to->charset = copy_of(q->charset);
		to->secure = q->secure;
		to->there = true;
		buf_add(&to->data, q->data.p, q->data.n);
		page_show_past(n, false, NULL, 200);
	}
	free(url);
}

/* ---- Files ---- */

void
tab_save(struct tab *t, const char *url)
{
	struct request *r = xcalloc(1, sizeof(*r));

	r->url = xstrdup(url);
	r->referrer = xstrdup(t->url);
	r->what = WHAT_SAVE;
	net_ask(r);
}

/* ---- What came from the network ---- */

/* Nobody wants files from a frame that does so by itself. */
static bool
may_save(const struct tab *t)
{
	return tabs.dump < 0 && (t->up == NULL || now_ms() - tabs.acted < 5000);
}

/* What came is a file, so the page that's there stays. */
static void
tab_stays(struct tab *t)
{
	t->loading = NULL;
	free(t->going);
	t->going = NULL;
	t->step = 0;
	t->again = t->replace = false;
	if (t->live)
		wire_say(&t->to, TO_STAY);
	/* A tab that was only opened for a file */
	t->shut = t->npast == 0 && t->up == NULL;
	if (t->npast == 0)
		kin_loaded(t);
	tabs.changed = true;
}

/* A file comes in pieces. The first one of them tells that it's one. */
static void
file_came(struct request *q)
{
	struct tab *t = q->what == WHAT_PAGE ? q->whole->who : NULL;

	if (t != NULL && t->loading == q->whole) {
		if (!may_save(t))
			q->whole->stop = true;
		tab_stays(t);
	}
	q->whole->who = NULL;
	down_piece(q);
}

/* The page is still on its way, but this is what it will ask for. */
static void
page_needs(struct tab *t, struct request *part)
{
	char *at = part->data.p, *end, *base = xstrdup(part->url);

	for (; at != NULL && (end = strchr(at, '\n')) != NULL; at = end + 1) {
		struct request *r;
		char *url;

		*end = '\0';
		url = url_join(base, at + 1);
		if (url == NULL)
			continue;
		if (*at == '<') {
			free(base);
			base = url;
			continue;
		}
		if (*at == '-') {
			if (!ads_blocked(part->url, url))
				net_greet(url);
			free(url);
			continue;
		}
		if (!starts(url, "http") || !page_allowed(part->url, url) ||
		    ads_blocked(part->url, url) || settings.no_scripts) {
			free(url);
			continue;
		}
		r = xcalloc(1, sizeof(*r));
		r->url = url;
		r->referrer = xstrdup(part->url);
		r->what = WHAT_CSS;
		r->early = true;
		r->newer = t->renew ? t->loading->since : 0;
		net_ask(r);
	}
	free(base);
}

/* The page itself */
static void
tab_got(struct tab *t, struct request *r)
{
	const char *final = r->final != NULL ? r->final : r->url;
	bool new = t->step == 0 && !t->again && !t->replace, source =
	    t->going != NULL && starts(t->going, "view-source:");
	bool back = t->step != 0 || t->again, posted = r->body != NULL, fine;
	struct past *q;
	const char *refused;
	char *from;
	struct url u;

	t->loading = NULL;
	free(t->going);
	t->going = NULL;
	if (r->save && (r->error == NULL || r->data.n > 0) && !source) {
		if (may_save(t))
			down_all(r);
		tab_stays(t);
		return;
	}
	from = xstrdup(r->referrer != NULL && url_split(r->referrer, &u) ?
	    site_of(u.host) : "");
	if (new)
		past_leave(t);
	t->at += t->step;
	t->step = 0;
	t->again = t->replace = false;
	t->newer = t->renew ? r->since : 0;
	t->renew = false;
	if (new || t->npast == 0)
		q = past_add(t, final);
	else {
		q = &t->past[t->at];
		free(q->url);
		q->url = xstrdup(final);
	}
	if (source) {
		char *url = xprintf("view-source:%s", final);

		free(q->url);
		q->url = url;
	}
	refused = kin_refused(t, r);
	if (refused != NULL) {
		free(r->error);
		r->error = xstrdup(refused);
		buf_free(&r->data);
	}
	fine = r->error == NULL || r->data.n > 0;
	free(q->from);
	q->from = (t->box & BOX_ORIGIN) != 0 ? xstrdup(kin_nobody) : NULL;
	free(q->type);
	free(q->charset);
	free(q->refresh);
	free(q->rules);
	q->type = source ? xstrdup("text/plain") : copy_of(r->type);
	q->charset = copy_of(r->charset);
	q->refresh = source ? NULL : copy_of(r->refresh);
	q->rules = source ? NULL : copy_of(r->rules);
	buf_free(&q->data);
	q->data = r->data;
	memset(&r->data, 0, sizeof(r->data));
	q->there = fine && r->status < 400;
	q->secure = r->secure;
	q->posted = posted;
	q->own = false;
	page_show_past(t, back, fine ? NULL : r->error, r->status);
	if (fine && r->status < 400 && !posted && !source && tabs.dump < 0 &&
	    !back && t->up == NULL)
		been_add(final, final, from);
	free(from);
}

/* An answer for a page that asked. If there's more of it to come, that's in
 * TO_MORE. */
static void
answer(struct tab *t, int id, const char *error, struct request *r, bool more)
{
	struct buf *b;

	if (!t->live)
		return;
	b = wire_begin(&t->to, TO_GOT);
	put_int(b, id);
	put_text(b, error);
	put_int(b, r != NULL ? r->status : 0);
	put_text(b, r != NULL ? r->final : NULL);
	put_text(b, r != NULL ? r->type : NULL);
	put_text(b, r != NULL ? r->charset : NULL);
	put_text(b, r != NULL ? r->heads : NULL);
	put_int(b, r != NULL && r->cors);
	put_int(b, more);
	put_bytes(b, r != NULL ? r->data.p : "", r != NULL ? r->data.n : 0);
	wire_end(&t->to);
}

/* What comes for a script goes to it right away. */
static void
flowed(struct wanted *w, struct request *r)
{
	struct buf *b;

	if (w->t == NULL)
		return;
	if (w->begun) {
		if (!w->t->live)
			return;
		b = wire_begin(&w->t->to, TO_MORE);
		put_int(b, w->id);
		put_int(b, !r->part);
		put_text(b, r->error);
		put_bytes(b, r->data.p, r->data.n);
		wire_end(&w->t->to);
		return;
	}
	w->begun = true;
	fetch_came(w->f, r);
	answer(w->t, w->id, r->error, r, r->error == NULL);
	if (r->error != NULL) {		/* It may not see it. */
		net_stop(w->r);
		w->t = NULL;
	}
}

static void
wanted_free(struct wanted *w)
{
	struct wanted **at;

	for (at = &wanted; *at != w; at = &(*at)->next)
		;
	*at = w->next;
	fetch_free(w->f);
	free(w);
}

void
tabs_network(void)
{
	struct request *r, *next;
	struct wanted *w;

	while ((r = net_done()) != NULL) {
		if (r->part && r->early) {
			/* The page comes after it, so that's there still. */
			struct tab *t = r->whole->who;

			if (t != NULL && t->loading == r->whole)
				page_needs(t, r);
		} else if (r->part && r->whole != NULL)
			file_came(r);
		else if (down_end(r))
			;
		else if (r->what == WHAT_SAVE) {
			if (!r->stop)
				down_all(r);
		} else if (r->what == WHAT_PAGE) {
			if (r->who != NULL && ((struct tab *)r->who)->loading ==
			    r)
				tab_got(r->who, r);
		} else if ((w = r->who) != NULL && (r->part || w->begun)) {
			flowed(w, r);
			if (!r->part)
				wanted_free(w);
		} else if (w != NULL) {
			if (w->t != NULL && w->f != NULL && (next = fetch_came(
			    w->f, r)) != NULL) {
				next->who = w;
				kin_mark(w->t, next);
				w->r = next;
				net_ask(next);
				net_free(r);
				continue;
			}
			if (w->t != NULL && w->f == NULL)
				fetch_check(kin_rights(w->t), r);
			if (w->t != NULL)
				answer(w->t, w->id, r->error, r, false);
			wanted_free(w);
		}
		net_free(r);
	}
	kin_network();
}

/* ---- What a page says ---- */

static void
hear_want(struct tab *t, struct reader *m, bool script)
{
	struct fetch *f = NULL;
	struct wanted *w;
	struct request *r;
	char *why = NULL;
	int id;

	r = script ? fetch_begin(kin_rights(t), m, &id, &f, &why) : fetch_file(
	    kin_rights(t), m, &id, &why);
	if (r == NULL) {
		answer(t, id, why, NULL, false);
		free(why);
		return;
	}
	if (tabs.given != NULL && !script && strcmp(r->url, tabs.given->url) ==
	    0) {
		net_free(r);
		r = given_copy();
		answer(t, id, NULL, r, false);
		net_free(r);
		return;
	}
	if (tab_offline(t, r->url)) {
		answer(t, id, "This file can't use the internet.", NULL, false);
		fetch_free(f);
		net_free(r);
		return;
	}
	if (ads_blocked(tab_top(t)->url, r->url)) {
		tab_top(t)->ads++;
		answer(t, id, "Blocked: it's for ads.", NULL, false);
		fetch_free(f);
		net_free(r);
		return;
	}
	w = xcalloc(1, sizeof(*w));
	w->t = t;
	w->id = id;
	w->r = r;
	w->f = f;
	r->newer = script ? 0 : tab_top(t)->newer;
	w->next = wanted;
	wanted = w;
	r->who = w;
	kin_mark(t, r);
	net_ask(r);
}

static void
hear_go(struct tab *t, struct reader *r)
{
	const char *url = get_line(r), *body, *type, *rights = kin_rights(t);
	bool has = get_num(r, 0, 1) != 0, replace, show, refresh, fine,
	    acted = now_ms() - tabs.acted < 5000;
	struct tab *to = NULL;
	int times = t->refreshed, where, id;
	size_t len;

	body = get_bytes(r, &len);
	type = get_text(r);
	replace = get_num(r, 0, 1) != 0;
	where = get_num(r, GO_HERE, GO_OPEN);
	id = get_num(r, 0, 1 << 30);
	show = get_num(r, 0, 1) != 0;
	refresh = get_num(r, 0, 1) != 0;
	fine = !r->bad && strlen(url) <= URL_MOST && page_leads(rights, url) &&
	    (acted || t->up != NULL || page_allowed(rights, url))
	    && (type == NULL || strpbrk(type, "\r\n") == NULL) && (!has ||
	    (t->box & BOX_FORMS) == 0);
	/* A file would say what it knows with the address, or send it. */
	if (fine && tab_top(t)->offline && starts(url, "http") && where !=
	    GO_INNER && (t->up == NULL || (where != GO_HERE && (where != GO_UP
	    || t->up->up == NULL)))) {
		if (has || !acted || tabs.ask == NULL)
			tab_offline(t, url);
		else
			tabs.ask(tab_top(t), url);
		wire_say(&t->to, TO_STAY);
		return;
	}
	switch (where) {
	case GO_HERE:
		to = t;
		break;
	case GO_UP:
		to = kin_find(t, WHO_UP, 0);
		break;
	case GO_TOP:
		to = kin_find(t, WHO_TOP, 0);
		break;
	case GO_INNER:
		to = kin_find(t, WHO_INNER, id);
		break;
	case GO_OPENED:
		to = kin_find(t, WHO_OPENED, id);
		break;
	default:
		if (tabs.dump >= 0)
			return;
		if (!fine || (t->box & BOX_OPEN) != 0)
			tabs.notice("The page wanted to open something that "
			    "isn't allowed.");
		else if (now_ms() - tabs.acted > 3000)
			tabs.notice("The page wanted to open another one.");
		else if (where == GO_TAB)
			to = tab_new(url, show && tab_in_use(t), t);
		else
			to = kin_opened(t, id, url, show && tab_in_use(t));
		if (to == NULL && where == GO_OPEN) {
			struct buf *b = wire_begin(&t->to, TO_GONE);

			put_int(b, WHO_OPENED);
			put_int(b, id);
			wire_end(&t->to);
		}
		return;
	}
	/* Frames can't take the page around them away without being asked. */
	if (to != NULL && to != t && where != GO_INNER && where != GO_OPENED)
		fine = fine && (t->box & BOX_TOP) == 0 && (acted ||
		    url_same_origin(rights, kin_rights(to)));
	if (to == NULL || to->kind > KIN_FRAME || !fine) {
		wire_say(&t->to, TO_STAY);
		return;
	}
	if (to != t)
		wire_say(&t->to, TO_STAY);
	tab_go(to, url, has ? body : NULL, len, type, rights);
	if (refresh)
		to->refreshed = times + 1;
	to->replace = replace && to->loading != NULL;
}

/* Its address is another one without another document: history.pushState(), or a
 * link to a part of the page. */
static void
hear_moved(struct tab *t, struct reader *r)
{
	const char *url = get_line(r), *state = get_text(r);
	bool replace = get_num(r, 0, 1) != 0;
	struct past *q;
	struct url u;

	if (r->bad || strlen(url) > URL_MOST || t->npast == 0 ||
	    (!url_same_origin(t->url, url) && !url_same_page(t->url, url)))
		return;
	past_leave(t);
	if (replace) {
		q = &t->past[t->at];
		free(q->url);
		q->url = xstrdup(url);
		free(q->state);
	} else {
		const struct past *was = &t->past[t->at];
		bool secure = was->secure, own = was->own;

		/* The same page's text again could be another page, going by
		 * the address: ask for it if it's needed. */
		q = past_add(t, url);
		q->secure = secure;
		q->own = own;
		said_int(t, TO_PAST, t->npast);
		if (tabs.dump < 0 && t->up == NULL && !starts(url, "about:") &&
		    !url_same_page(url, t->url) && url_split(url, &u))
			been_add(url, tab_title(t), site_of(u.host));
	}
	q->state = copy_of(state);
	q->doc_id = t->doc_id;
	q->x = t->x;
	q->y = t->y;
	free(t->url);
	t->url = xstrdup(url);
	tabs.changed = true;
	tabs_changed();
}

static void
hear_state(struct tab *t, struct reader *r)
{
	const char *title = get_text(r);
	bool busy, scripts;
	float x, y, high;
	int done, all, nfound, found_at;
	bool other, title_new;

	busy = get_num(r, 0, 1) != 0;
	done = get_num(r, 0, 1 << 30);
	all = get_num(r, 0, 1 << 30);
	scripts = get_num(r, 0, 1) != 0;
	x = (float)get_real(r);
	y = (float)get_real(r);
	high = (float)get_real(r);
	nfound = get_num(r, 0, 1 << 30);
	found_at = get_num(r, 0, 1 << 30);
	if (r->bad)
		return;
	title_new = (title == NULL) != (t->title == NULL) || (title != NULL &&
	    strcmp(title, t->title) != 0);
	if (title_new) {
		size_t n = title != NULL ? strlen(title) : 0;

		while (n > TITLE_MOST || (n > 0 && title[n] != '\0' &&
		    ((uint8_t)title[n] & 0xc0) == 0x80))
			n--;
		free(t->title);
		t->title = title != NULL ? xstrndup(title, n) : NULL;
		if (t->title != NULL && *t->title != '\0' && t->up == NULL)
			been_title(t->url, t->title);
	}
	/* The window knows how far it's scrolled, if it does that itself. */
	other = !t->reel.on || t->busy != busy || t->done != done || t->all !=
	    all || t->scripts != scripts || t->nfound != nfound || t->found_at
	    != found_at || t->x != x || title_new;
	t->busy = busy;
	t->done = done;
	t->all = all;
	t->scripts = scripts;
	if (t->x != x || t->y != y)
		tabs_changed();
	t->x = x;
	t->y = y;
	if (!t->reel.on)
		t->high = high;
	t->nfound = nfound;
	t->found_at = found_at;
	tabs.changed = tabs.changed || other;
}

static void
hear_frame(struct tab *t, struct reader *r)
{
	int number = (int)get_int(r), which = get_num(r, 0, 1), w = get_num(r,
	    1, 20000), h = get_num(r, 1, 20000), at[4], i;
	bool part;

	for (i = 0; i < 4; i++)
		at[i] = get_num(r, 0, i & 1 ? h : w);

	if (r->bad || number != t->room.number || t->room.px == NULL ||
	    (size_t)w * (size_t)h * 4 > t->room.size)
		return;
	part = t->front >= 0 && !t->front_old && t->front_w == w &&
	    t->front_h == h && !t->crashed && t->up == NULL && !tab_frames(t);
	/* The one before stays until this one is drawn. */
	if (t->front >= 0 && !t->front_old && t->front != which)
		t->before |= 1 << t->front;
	if (t->front >= 0 && !t->front_old && t->reel.on)
		t->before |= 4 << t->reel.over;
	t->before &= ~(1 << which);
	part = part && !t->reel.on;
	reel_end(t);
	t->front = which;
	t->front_old = false;
	t->front_w = w;
	t->front_h = h;
	room_free(&t->old);
	t->crashed = false;
	if (tab_in_use(t) && part) {
		for (i = 0; i < 4; i++)
			if (!tabs.some || (i < 2 ? at[i] < tabs.part[i] : at[i]
			    > tabs.part[i]))
				tabs.part[i] = at[i];
		tabs.some = true;
	} else if (tab_in_use(t))
		tabs.changed = true;
	if (tabs.dump >= 0)
		tab_drawn(t);
}

/* It was drawn: the page can use the other one now. */
void
tab_drawn(struct tab *t)
{
	struct buf *b;
	int i;

	for (i = 0; i < 4 && t->live; i++) {
		if ((t->before >> i & 1) == 0)
			continue;
		b = wire_begin(&t->to, TO_FREE);
		put_int(b, i);
		put_int(b, t->room.number);
		wire_end(&t->to);
	}
	t->before = 0;
}

const uint32_t *
tab_front(const struct tab *t)
{
	const struct room *r = t->front_old ? &t->old : &t->room;

	return t->front < 0 || r->px == NULL ? NULL : r->px + (size_t)t->front *
	    (r->size / 4);
}

/* localStorage and sessionStorage */
static void
hear_store(struct tab *t, struct reader *r)
{
	bool session = get_num(r, 0, 1) != 0;
	const char *key = get_text(r), *value = get_text(r);
	struct tab *top = tab_top(t), *o;
	struct kept **at, *k;
	size_t used = 0;
	int i;

	if (r->bad || !keeps(t))
		return;
	if (!session) {
		if (tabs.dump < 0 && !site_keep(t->jar, key, value))
			return;
		for (i = 0; i < tabs.n; i++)
			for (o = tabs.tab[i]; o != NULL; o = tab_next_in(
			    tabs.tab[i], o))
				if (o != t && o->live && keeps(o) && strcmp(
				    o->jar, t->jar) == 0)
					kept_tell(o, false, true, key, value);
		return;
	}
	for (o = top; o != NULL; o = tab_next_in(top, o))
		if (o != t && o->live && keeps(o) && strcmp(o->jar, t->jar) ==
		    0)
			kept_tell(o, true, true, key, value);
	for (k = top->session; k != NULL; k = k->next)
		used += strlen(k->key) + strlen(k->value);
	for (at = &top->session; (k = *at) != NULL;) {
		if (strcmp(k->origin, t->jar) != 0 || (key != NULL &&
		    strcmp(k->key, key) != 0)) {
			at = &k->next;
			continue;
		}
		*at = k->next;
		free(k->origin);
		free(k->key);
		free(k->value);
		free(k);
	}
	if (key == NULL || value == NULL || used + strlen(key) + strlen(value) >
	    4 * SESSION_MOST)
		return;
	k = *at = xcalloc(1, sizeof(*k));
	k->origin = xstrdup(t->jar);
	k->key = xstrdup(key);
	k->value = xstrdup(value);
}

void
tab_answer(struct tab *t, const char *text)
{
	free(t->said);
	t->said = NULL;
	said_text(t, TO_ANSWER, text);
}

static void
hear_dump(struct tab *t, struct reader *r)
{
	bool there = get_int(r) != 0;
	const char *p;
	size_t n;

	if (t->up != NULL)
		return;
	tabs.out_w = (int)get_int(r);
	tabs.out_h = (int)get_int(r);
	p = get_bytes(r, &n);
	if (r->bad)
		return;
	buf_add(&tabs.out, p, n);
	if (n == 0) {
		tabs.out_there = there;
		/* What's inside has to be drawn, too. */
		if (there && tabs.dump >= DUMP_VIEW && tabs.out.n ==
		    (size_t)tabs.out_w * (size_t)tabs.out_h * 4)
			tabs.out_since = now_ms();
		else
			tabs.out_done = true;
	}
}

static void
dump_finish(struct tab *t)
{
	uint32_t *px = (uint32_t *)(void *)tabs.out.p;
	size_t n = tabs.out.n / 4, i;
	char *to = tabs.out.p;

	tab_finish(t, px, tabs.out_w, tabs.out_h);
	for (i = 0; i < n; i++) {
		uint32_t c = px[i];

		*to++ = (char)(c >> 16);
		*to++ = (char)(c >> 8);
		*to++ = (char)c;
	}
	tabs.out.n = n * 3;
	tabs.out_since = 0;
	tabs.out_done = true;
}

static void
hear(struct tab *t, struct msg *m)
{
	struct reader *r = &m->r;
	const char *s, *link;
	struct wanted *w;
	struct url u;
	char *text;
	double y;
	size_t n;
	int i;

	switch (m->what) {
	case FROM_FRAME:
		hear_frame(t, r);
		break;
	case FROM_REEL:
		reel_hear(t, r);
		break;
	case FROM_GLIDE:
		y = get_real(r);
		if (!r->bad)
			reel_by(t, y);
		break;
	case FROM_SOUND:
		hear_sound(t);
		break;
	case FROM_STATE:
		hear_state(t, r);
		break;
	case FROM_ICON:
		s = get_bytes(r, &n);
		if (!r->bad && n == ICON * ICON * 4 && t->up == NULL &&
		    !t->crashed) {
			icon_keep(t->url, (const uint8_t *)s);
			tabs.changed = true;
		}
		break;
	case FROM_MOVED:
		hear_moved(t, r);
		break;
	case FROM_GO:
		hear_go(t, r);
		break;
	case FROM_STEP:
		tab_step(t, get_num(r, -1000, 1000));
		break;
	case FROM_RELOAD:
		i = get_num(r, 0, 1) != 0 ? t->refreshed + 1 : 0;
		tab_reload(t);
		t->refreshed = i;
		break;
	case FROM_SHUT:
		t->shut = t->shut || ((t->npast == 1 || t->opener != 0) &&
		    t->up == NULL && tabs.n > 1 && tabs.dump < 0);
		break;
	case FROM_WANT:
	case FROM_FETCH:
		hear_want(t, r, m->what == FROM_FETCH);
		break;
	case FROM_UNWANT:
		i = (int)get_int(r);
		for (w = wanted; w != NULL; w = w->next)
			if (w->t == t && w->id == i) {
				w->t = NULL;
				net_stop(w->r);
			}
		break;
	case FROM_TAKEN:
		i = (int)get_int(r);
		n = (size_t)get_int(r);
		for (w = wanted; w != NULL; w = w->next)
			if (w->t == t && w->id == i)
				w->r->ahead -= n < w->r->ahead ? n : w->r->ahead;
		break;
	case FROM_COOKIES:
		text = cookies_seen(kin_rights(t), t->within);
		tab_answer(t, text);
		free(text);
		break;
	case FROM_FONT:
		font_wanted(t, r);
		break;
	case FROM_LOOK:
		text = kin_look(t, r);
		tab_answer(t, text);
		free(text);
		break;
	case FROM_ZONE:
		text = zone_file(get_line(r), &n);
		put_bytes(wire_begin(&t->to, TO_ANSWER), text != NULL ? text :
		    "", text != NULL ? n : 0);
		wire_end(&t->to);
		free(text);
		break;
	case FROM_COOKIE:
		s = get_line(r);
		if (t->kind <= KIN_FRAME && starts(kin_rights(t), "http") &&
		    url_split(kin_rights(t), &u))
			cookie_set(&u, s, true, t->within);
		break;
	case FROM_STORE:
		hear_store(t, r);
		break;
	case FROM_SAY:
		if (t->said != NULL)
			break;
		t->says++;
		/* Not from ads and the like */
		if (tabs.dump >= 0 || tab_top(t)->hush || (t->box & BOX_SAY) !=
		    0 || t->kind > KIN_FRAME || (t->up != NULL &&
		    !url_same_origin(kin_rights(t), kin_rights(tab_top(t)))))
			tab_answer(t, NULL);
		else {
			t->said = m;
			return;		/* it's kept */
		}
		break;
	case FROM_NOTICE:
		i = get_num(r, NOTICE_FORM, NOTICE_DEAD);
		s = get_line(r);
		if (tabs.dump >= 0 || !tab_in_use(t))
			break;
		text = i == NOTICE_FORM ? xstrdup("This form can't be sent.") :
		    i == NOTICE_FILES ? xstrdup("Sending files isn't possible "
		    "yet.") : i == NOTICE_LINK ? xprintf("No program for this "
		    "link: %.60s", s) : xprintf("%.200s", s);
		tabs.notice(text);
		free(text);
		break;
	case FROM_PRINT:
		/* It's busy, but not stuck. */
		if (t->pinged != 0)
			t->pinged = now_ms();
		/* FALLTHROUGH */
	case FROM_PAPER:
	case FROM_LOGIN:		/* It can be a while after the click. */
		if (tabs.dump < 0)
			tabs.hear(t, m->what, r);
		break;
	case FROM_PONG:
		t->pinged = 0;
		if (t->stuck) {
			t->stuck = false;
			tabs.changed = true;
		}
		break;
	case FROM_OPEN:
		if (!tabs.told_open)
			tabs.notice("This system can't lock pages in: their "
			    "processes could do what you can.");
		tabs.told_open = true;
		break;
	case FROM_DUMP:
		hear_dump(t, r);
		break;
	case FROM_OVER:
		link = get_text(r);
		free(t->over);
		t->over = link != NULL ? xstrndup(link, strnlen(link, 2000)) :
		    NULL;
		t->words = get_num(r, 0, 1) != 0;
		tabs.changed = tabs.moved = true;
		break;
	default:
		if (kin_hear(t, m))
			break;
		/* Menus, the clipboard and so on: only for what's in use */
		if (tabs.dump < 0 && tab_in_use(t) && now_ms() -
		    tabs.acted < 5000)
			tabs.hear(t, m->what, r);
		break;
	}
	free(m);
}

/* Is it still there? It has to say so when it's used. */
void
tab_ping(struct tab *t)
{
	if (!t->live || t->pinged != 0 || t->said != NULL)
		return;
	wire_say(&t->to, TO_PING);
	t->pinged = now_ms();
}

/* Read what this one says. Returns when to look again, or 0. */
static int64_t
work(struct tab *t, int64_t now)
{
	int k, cell = t->cell;
	int64_t when = 0;
	struct msg *m;

	if (!t->much)
		wire_read(&t->to, false);
	/* Any of these can make another process for it. */
	for (k = 0; k < 2000 && t->live && t->cell == cell && (m = wire_next(
	    &t->to)) != NULL; k++)
		hear(t, m);
	if (t->live && t->cell == cell)
		t->much = k == 2000;
	if (k == 2000)
		when = now;
	if (t->live && t->cell == cell && t->to.dead && k < 2000) {
		char *why = cell_why(t->cell);

		if (why != NULL)
			fprintf(stderr, "bryBrowser: the process of %.200s "
			    "ended: %s\n", t->url != NULL ? t->url : "a worker",
			    why);
		crashed(t, "The page's process has ended by itself. F5 loads "
		    "it again.", why);
		free(why);
	}
	if (t->pinged != 0 && t->said != NULL)
		t->pinged = 0;		/* it waits for the user */
	if (t->pinged != 0 && !t->stuck) {
		if (now - t->pinged > STUCK) {
			t->stuck = tabs.changed = true;
			free(t->why);
			t->why = cell_why(t->cell);
			if (t->why != NULL)
				fprintf(stderr, "bryBrowser: %.200s doesn't "
				    "answer: %s\n", t->url != NULL ? t->url :
				    "a worker", t->why);
		}
		else if (when == 0 || t->pinged + STUCK + 1 < when)
			when = t->pinged + STUCK + 1;
	}
	return when;
}

int64_t
tabs_work(void)
{
	static struct tab *all[KIN_MOST];
	int64_t when = 0, now = now_ms(), w;
	struct tab *t;
	int i, n = 0;

	/* Any of them can come, go or be somewhere else meanwhile. */
	for (i = 0; i < tabs.n; i++)
		for (t = tabs.tab[i]; t != NULL && n < KIN_MOST; t =
		    tab_next_in(tabs.tab[i], t))
			all[n++] = t;
	for (i = 0; i < n; i++)
		if (all[i]->live) {
			w = work(all[i], now);
			if (w != 0 && (when == 0 || w < when))
				when = w;
		}
	for (i = 0; i < tabs.n; i++)
		if (tabs.tab[i]->shut && tabs.n > 1) {
			tab_shut(i);
			i = -1;
		}
	tabs_flush();
	while ((t = graves) != NULL) {
		graves = t->grave;
		free(t->url);
		free(t);
	}
	if (tabs.out_since != 0 && tabs.n > 0 && (tab_ready(tabs.tab[
	    tabs.cur]) || now - tabs.out_since > 5000))
		dump_finish(tabs.tab[tabs.cur]);
	return when;
}

/* ---- Tabs ---- */

struct tab *
tab_bare(void)
{
	struct tab *t = xcalloc(1, sizeof(*t));

	t->id = ++last_tab;
	t->url = xstrdup("about:blank");
	t->origin = xstrdup("null");
	t->jar = xstrdup("null");
	t->front = -1;
	t->to.fd = -1;
	return t;
}

bool
tab_offline(struct tab *t, const char *url)
{
	struct tab *top = tab_top(t);

	if (!top->offline || !(starts(url, "http:") || starts(url, "https:") ||
	    starts(url, "ws:") || starts(url, "wss:")))
		return false;
	if (!top->asked && tabs.ask != NULL)
		tabs.ask(top, NULL);
	top->asked = true;
	return true;
}

/* A new one behind the one that's shown, or in front of the user */
struct tab *
tab_make(bool show)
{
	struct tab *t;
	int at;

	if (tabs.n == TABS_MOST) {
		tabs.notice("There can't be more tabs.");
		return NULL;
	}
	t = tab_bare();
	at = tabs.n > 0 ? tabs.cur + 1 : 0;
	memmove(&tabs.tab[at + 1], &tabs.tab[at], sizeof(t) * (size_t)(tabs.n -
	    at));
	tabs.tab[at] = t;
	tabs.n++;
	tabs.changed = true;
	tabs_changed();
	if (show || tabs.n == 1)
		tabs.show(at);
	return t;
}

struct tab *
tab_new(const char *url, bool show, const struct tab *from)
{
	char *copy = xstrdup(url);
	struct tab *t = tab_make(show);

	if (t != NULL) {
		t->offline = from != NULL && tab_top((struct tab *)(uintptr_t)
		    from)->offline;
		tab_go(t, copy, NULL, 0, NULL, from != NULL ? kin_rights(from) :
		    NULL);
		if (tabs.n > 0 && t == tabs.tab[tabs.cur])
			tabs.show(tabs.cur);
	}
	free(copy);
	return t;
}

/* It isn't anywhere any more. The rest of it goes in tabs_work(). */
void
tab_free(struct tab *t)
{
	struct kept *k;
	int i;

	tab_stop_loading(t);
	cell_leave(t);
	kin_gone(t);
	room_free(&t->old);
	room_free(&t->room);
	t->front = -1;
	t->seen = false;
	while ((k = t->session) != NULL) {
		t->session = k->next;
		free(k->origin);
		free(k->key);
		free(k->value);
		free(k);
	}
	for (i = 0; i < t->npast; i++)
		past_free(&t->past[i]);
	free(t->past);
	free(t->title);
	free(t->origin);
	free(t->name);
	free(t->from);
	free(t->base);
	free(t->within);
	free(t->jar);
	free(t->online);
	t->past = NULL;
	t->npast = 0;
	t->title = t->origin = t->name = t->from = t->base = t->within =
	    t->jar = t->online = NULL;
	t->grave = graves;
	graves = t;
}

void
tab_shut(int i)
{
	struct tab *t = tabs.tab[i];

	if (!starts(t->url, "about:start") && !starts(t->url, "about:blank")) {
		if (tabs.nclosed == COUNT(tabs.closed)) {
			free(tabs.closed[0]);
			memmove(tabs.closed, tabs.closed + 1,
			    sizeof(tabs.closed[0]) * (size_t)--tabs.nclosed);
		}
		tabs.closed[tabs.nclosed++] = xstrdup(t->url);
	}
	memmove(&tabs.tab[i], &tabs.tab[i + 1], sizeof(t) *
	    (size_t)(--tabs.n - i));
	if (i < tabs.cur || tabs.cur == tabs.n)
		tabs.cur--;
	tab_free(t);
	tabs.changed = true;
	tabs_changed();
	if (tabs.n > 0)
		tabs.show(tabs.cur);
	else
		tabs.cur = 0;
}

void
tab_find(struct tab *t, const char *what, bool go)
{
	struct buf *b;

	if (!t->live)
		return;
	b = wire_begin(&t->to, TO_FIND);
	put_text(b, what);
	put_int(b, go);
	wire_end(&t->to);
}

void
tab_next(struct tab *t, int by)
{
	said_int(t, TO_NEXT, by);
}

void
tab_scroll(struct tab *t, float y)
{
	struct buf *b;

	if (t->reel.on) {
		reel_to(t, (double)y);
		return;
	}
	if (!t->live)
		return;
	b = wire_begin(&t->to, TO_SCROLL);
	put_real(b, (double)y);
	put_int(b, 0);
	wire_end(&t->to);
}

void
tab_paste(struct tab *t, const char *text)
{
	said_text(t, TO_PASTE, text);
}

/* What this site kept here is gone. */
static void
forgot(const char *host)
{
	struct url u;
	struct tab *t;
	int i;

	for (i = 0; i < tabs.n; i++)
		for (t = tabs.tab[i]; t != NULL; t = tab_next_in(tabs.tab[i],
		    t))
			if (t->live && keeps(t) && starts(kin_rights(t),
			    "http") && (host == NULL || (url_split(kin_rights(
			    t), &u) && strcmp(site_of(u.host), site_of(host)) ==
			    0)))
				kept_tell(t, false, true, NULL, NULL);
}

/* The history is gone, and with it what was shut and what links look like. */
static void
forgot_past(void)
{
	while (tabs.nclosed > 0)
		free(tabs.closed[--tabs.nclosed]);
}

/* ---- From one start to the next ---- */

static void
tabs_write(struct buf *b)
{
	int i, k;

	if (settings.fresh || tabs.n == 0)
		return;
	put_int(b, 1);
	put_int(b, tabs.cur);
	for (i = 0; i < tabs.n; i++) {
		const struct tab *t = tabs.tab[i];
		int from = t->at > PAST_KEPT ? t->at - PAST_KEPT : 0, to =
		    t->npast - t->at > PAST_KEPT ? t->at + PAST_KEPT : t->npast;

		put_int(b, to - from);
		put_int(b, t->at - from);
		for (k = from; k < to; k++) {
			const struct past *q = &t->past[k];
			bool here = k == t->at;

			/* data:... can be anything's size. */
			put_text(b, strlen(q->url) > 100000 ? "about:blank" :
			    q->url);
			put_text(b, here && !t->asleep ? tab_title(t) :
			    q->title);
			put_text(b, q->state != NULL && strlen(q->state) <
			    100000 ? q->state : NULL);
			put_real(b, (double)(here && !t->asleep ? t->x : q->x));
			put_real(b, (double)(here && !t->asleep ? t->y : q->y));
		}
	}
}

bool
tabs_read(void)
{
	size_t len;
	char *all = recall_tabs_were(&len);
	struct reader r = { (uint8_t *)all, (uint8_t *)all + len, all ==
	    NULL };
	int cur, i;

	if (settings.fresh || all == NULL || get_num(&r, 1, 1) != 1 || r.bad) {
		free(all);
		return false;
	}
	cur = get_num(&r, 0, TABS_MOST - 1);
	while (r.p < r.end && !r.bad && tabs.n < TABS_MOST) {
		int n = get_num(&r, 0, 2 * PAST_KEPT + 1), at = get_num(&r, 0,
		    2 * PAST_KEPT);
		struct tab *t;

		if (r.bad || n == 0 || at >= n)
			continue;
		tabs.cur = tabs.n > 0 ? tabs.n - 1 : 0;
		t = tab_make(false);
		t->asleep = true;
		for (i = 0; i < n; i++) {
			const char *url = get_line(&r), *title = get_line(&r),
			    *state = get_text(&r);
			struct past *q;

			t->at = t->npast > 0 ? t->npast - 1 : 0;
			q = past_add(t, url);
			q->title = xstrdup(title);
			q->state = copy_of(state);
			q->x = (float)get_real(&r);
			q->y = (float)get_real(&r);
		}
		t->at = at;
		free(t->url);
		t->url = xstrdup(t->past[at].url);
		t->title = xstrdup(t->past[at].title);
		t->x = t->past[at].x;
		t->y = t->past[at].y;
	}
	free(all);
	tabs.cur = cur < tabs.n ? cur : 0;
	return tabs.n > 0;
}

void
tabs_ready(void)
{
	recall_tabs = tabs_write;
	own_forgot = forgot;
	own_forgot_past = forgot_past;
}
