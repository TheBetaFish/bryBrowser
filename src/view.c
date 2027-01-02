/* SPDX-License-Identifier: 0BSD */
#include "choose.h"
#include "jsmedia.h"
#include "crypto.h"
#include "cell.h"
#include "font.h"
#include "letters.h"
#include "inner.h"
#include "print.h"
#include "spring.h"
#include "view.h"
#include "wire.h"
#include "zone.h"
#include "world.h"

#include <sys/mman.h>

#include <bde.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { BLINK = 530, OPTIONS = 20, OUT_OF_SIGHT = 1000 };

static struct {
	struct wire to;			/* the window */
	struct msg *late, **late_end;	/* came while it waited for others */
	struct page *p;
	int w, h;
	float zoom;
	struct {
		bool waits;		/* it's still to be done */
		int what;
		struct bde_event e;
		int64_t next;		/* not before that */
	} mouse;

	uint32_t *px;			/* two pictures, one after the other */
	size_t room;			/* bytes in each of them */
	int which;			/* that's the memory's number */
	bool taken[4];			/* the window looks at it; the last two
					 * are for what's on top, in a reel */
	int drew, drew_w, drew_h;	/* where the last picture is, or -1 */
	/* A picture that's higher than the window, so that this can scroll it
	 * without waiting: struct reel */
	struct {
		struct reel r[2];
		int last, over;		/* the newest, or -1 */
		int rows, w, h;
		bool up;		/* it's scrolled that way */
		int64_t cut, moved;	/* when some of it wasn't worth it, and
					 * when it was last scrolled */
		float expects;		/* where the window thinks that it is */
		double own;		/* how far it went by itself */
		bool waits;		/* the window scrolled it to there: */
		float to;
		struct buf told;	/* what was said about it last */
	} reel;
	bool shown;			/* the tab can be seen */
	bool awake;			/* it can't, but has things to do */
	bool sent;			/* there was a picture since then */
	bool in_use, focused;		/* the window, and the page in it */
	bool dirty;
	int64_t blink, turn;
	/* When someone last did something, and the last picture was there; how
	 * long the page has worked since */
	int64_t touched, pictured, worked, busy;

	struct request *want;		/* what's asked for */
	int last;
	struct request *came, **came_end;	/* without the network */
	bool leaving;			/* it has asked for another page */

	int x, y, down_x, down_y;
	bool down, selecting, in_field, in_edit, moved;
	unsigned buttons;
	struct node *under;		/* where the button went down */
	char *over;			/* the link under the mouse */
	bool words;			/* there's text under it */
	struct doc *menu_doc;		/* what a menu of options is about */
	struct node *menu_node;
	int menu_from;
	bool told;			/* that the scripts were stopped */
	struct buf state;		/* the last one that was sent */

	int dump, dump_w, dump_h, after;	/* or -1 */
	int64_t quiet;
	bool now;
	char *find;
	struct places places;		/* of frames, when it was drawn */
	struct buf placed;		/* what the window knows of that */
	struct msg *held, **held_end;	/* for a worker that isn't ready */
	bool loaded;			/* the window knows that, too */
	int focus_doc;			/* where autofocus has been seen to */
	bool done;			/* it was written down: that's all */
	bool icon_told;
	struct glide {			/* what's being scrolled */
		bool on, aside;
		struct node *n;		/* or NULL: the page */
		float at, to;
		struct spring s;
		bool fine;		/* fingers moved it: no gliding */
		float rest;
		int x, y, doc;
		int64_t then;
	} glide;
	bool on_bar;			/* the scroll bar of a frame is held */
	float grab;			/* and where */
	struct node *bar_of;		/* the same for a part of the page */
	bool bar_aside;
	int bar_doc;

	/* What was typed to sign in, until it's clear that it was sent */
	char *login_name, *login_word;	/* the word can be NULL */
	struct node *login_at;		/* the field it was in */
	int64_t login_since;		/* or 0 */
	struct node *login_asked;	/* a field that names were offered for */
	/* It's laid out for paper, and waits for files since then. */
	bool printing;
	struct paper paper;
	int64_t print_since;
	bool print_whole;		/* as it was */
	int login_doc, asked_doc;	/* the documents that these are in */
} me = { .dump = -1, .zoom = 1 };

static bool is_text(const struct node *n);
static void paper_begin(void), paper_end(bool early);

/* ---- What it says to the window ---- */

static void
notice(int which, const char *text)
{
	struct buf *b = wire_begin(&me.to, FROM_NOTICE);

	put_int(b, which);
	put_text(b, text);
	wire_end(&me.to);
}

/* The window's answer, or what it got for a request. What else comes has to
 * wait, in its order. */
static struct msg *
answer_to(int id)
{
	struct msg *m;
	struct reader r;

	wire_flush(&me.to, true);
	for (;;) {
		while ((m = wire_next(&me.to)) != NULL) {
			r = m->r;
			if (id == 0 ? m->what == TO_ANSWER : m->what ==
			    TO_GOT && get_int(&r) == id)
				return m;
			*me.late_end = m;
			me.late_end = &m->next;
		}
		if (me.to.dead)
			_exit(0);
		wire_read(&me.to, true);
	}
}

static struct msg *
answer_wait(void)
{
	return answer_to(0);
}

static char *
answer_text(void)
{
	struct msg *m = answer_wait();
	const char *s = get_text(&m->r);
	char *r = s != NULL ? xstrdup(s) : NULL;

	free(m);
	return r;
}

/* What the system knows about a time zone */
static char *
zone(const char *name, size_t *n)
{
	struct msg *m;
	const char *p;
	char *r = NULL;

	put_text(wire_begin(&me.to, FROM_ZONE), name);
	wire_end(&me.to);
	m = answer_wait();
	p = get_bytes(&m->r, n);
	if (!m->r.bad && *n > 0) {
		r = xmalloc(*n);
		memcpy(r, p, *n);
	}
	free(m);
	return r;
}

/* How many files belong to messages that still wait */
static int
files_late(void)
{
	const struct msg *m;
	int n = 0;

	for (m = me.late; m != NULL; m = m->next)
		n += m->what == TO_ROOM || m->what == TO_SOUND;
	return n;
}

/* Text needs an installed font: the window has the file. Other messages that came
 * before it can have files, too, but they're still to be read. */
static int
font_ask(int ticket, const char *what, size_t *size, int *at)
{
	struct buf *b = wire_begin(&me.to, FROM_FONT);
	struct msg *m;
	int fd = -1;

	put_int(b, ticket);
	put_text(b, what);
	wire_end(&me.to);
	wire_flush(&me.to, true);
	for (;;) {
		while ((m = wire_next(&me.to)) != NULL) {
			if (m->what == TO_FONT && get_int(&m->r) == ticket) {
				*size = (size_t)get_int(&m->r);
				*at = (int)get_int(&m->r);
				if (*size > 0)
					fd = wire_file_from(&me.to, files_late());
				free(m);
				return fd;
			}
			*me.late_end = m;
			me.late_end = &m->next;
		}
		if (me.to.dead)
			_exit(0);
		wire_read(&me.to, true);
	}
}

static char *
ask(int kind, const char *text, const char *with)
{
	struct buf *b = wire_begin(&me.to, FROM_SAY);
	char *r;

	put_int(b, kind);
	put_text(b, text);
	put_text(b, with);
	wire_end(&me.to);
	r = answer_text();
	/* The button is up by now, wherever that was. */
	me.down = me.selecting = me.in_field = false;
	me.buttons = 0;
	return r;
}

static char *
cookies(void)
{
	wire_say(&me.to, FROM_COOKIES);
	return answer_text();
}

static char *
look(int who, int id, const char *name)
{
	struct buf *b = wire_begin(&me.to, FROM_LOOK);

	put_int(b, who);
	put_int(b, id);
	put_text(b, name);
	wire_end(&me.to);
	return answer_text();
}

static void
say_text(int what, const char *text)
{
	put_text(wire_begin(&me.to, what), text);
	wire_end(&me.to);
}

static void
cookie(const char *line)
{
	say_text(FROM_COOKIE, line);
}

static void
copy(const char *text)
{
	say_text(FROM_COPY, text);
}

static void
keep(bool session, const char *key, const char *value)
{
	struct buf *b = wire_begin(&me.to, FROM_STORE);

	put_int(b, session);
	put_text(b, key);
	put_text(b, value);
	wire_end(&me.to);
}

static void
moved(struct page *p, bool replace)
{
	struct buf *b = wire_begin(&me.to, FROM_MOVED);

	put_text(b, p->url);
	put_text(b, p->state);
	put_int(b, replace);
	wire_end(&me.to);
}

/* The request stays here until all of it has come. */
static void
want(struct request *r)
{
	struct buf *b;

	if (starts(r->url, "data:")) {
		net_data(r);
		*me.came_end = r;
		me.came_end = &r->next;
		return;
	}
	r->id = ++me.last;
	r->next = me.want;
	me.want = r;
	b = wire_begin(&me.to, r->what == WHAT_ASK ? FROM_FETCH : FROM_WANT);
	put_int(b, r->id);
	if (r->what != WHAT_ASK) {
		put_int(b, r->what);
		put_text(b, r->url);
	} else {
		put_text(b, r->method);
		put_text(b, r->url);
		put_text(b, r->headers != NULL ? r->headers : "");
		put_int(b, r->body != NULL);
		put_bytes(b, r->body, r->body_len);
		put_int(b, r->media ? 2 : r->blind);
		put_int(b, r->cred);
	}
	wire_end(&me.to);
}

static void
unwant(struct request *r)
{
	struct request **at;

	for (at = &me.want; *at != NULL; at = &(*at)->next)
		if (*at == r) {
			*at = r->next;
			put_int(wire_begin(&me.to, FROM_UNWANT), r->id);
			wire_end(&me.to);
			net_free(r);
			return;
		}
	/* Otherwise it's among those that came. */
}

static void
taken(struct request *r, size_t n)
{
	struct buf *b = wire_begin(&me.to, FROM_TAKEN);

	put_int(b, r->id);
	put_int(b, (int64_t)n);
	wire_end(&me.to);
}

/* True if there's more to come */
static bool
got_read(struct request *q, struct reader *r)
{
	const char *error = get_text(r), *final, *type, *charset, *heads, *data;
	size_t n;
	bool more;

	q->status = (int)get_int(r);
	final = get_text(r);
	type = get_text(r);
	charset = get_text(r);
	heads = get_text(r);
	q->cors = get_int(r) != 0;
	more = get_int(r) != 0;
	data = get_bytes(r, &n);
	q->error = error != NULL ? xstrdup(error) : NULL;
	q->final = final != NULL ? xstrdup(final) : NULL;
	q->type = type != NULL ? xstrdup(type) : NULL;
	q->charset = charset != NULL ? xstrdup(charset) : NULL;
	q->heads = heads != NULL ? xstrdup(heads) : NULL;
	buf_add(&q->data, data, n);
	return more;
}

/* A script that's needed right now */
static struct request *
load(const char *url)
{
	struct request *q = xcalloc(1, sizeof(*q));
	struct msg *m;
	struct buf *b;

	q->url = xstrdup(url);
	if (starts(url, "data:")) {
		net_data(q);
		return q;
	}
	b = wire_begin(&me.to, FROM_WANT);
	put_int(b, ++me.last);
	put_int(b, WHAT_CSS);
	put_text(b, url);
	wire_end(&me.to);
	m = answer_to(me.last);
	get_int(&m->r);
	got_read(q, &m->r);
	free(m);
	return q;
}

/* What the window shows of the page, when it's different */
static void
state_tell(void)
{
	const struct page *p = me.p;
	struct buf b = { 0 };
	int i, done = 0;

	for (i = 0; i < p->nused; i++)
		done += !p->used[i]->loading || p->used[i]->given_up;
	put_text(&b, p->title);
	put_int(&b, page_busy(p));
	put_int(&b, done);
	put_int(&b, p->nused);
	put_int(&b, p->scripts);
	put_real(&b, (double)p->x);
	put_real(&b, (double)p->y);
	put_real(&b, p->layout != NULL ? (double)p->layout->h : 0);
	put_int(&b, p->nfound);
	put_int(&b, p->found_at);
	if (b.n != me.state.n || memcmp(b.p, me.state.p, b.n) != 0) {
		buf_add(wire_begin(&me.to, FROM_STATE), b.p, b.n);
		wire_end(&me.to);
		buf_free(&me.state);
		me.state = b;
	} else
		buf_free(&b);
}

static void
icon_tell(void)
{
	const uint32_t *px = page_icon(me.p, 32, &me.icon_told);

	if (px != NULL) {
		put_bytes(wire_begin(&me.to, FROM_ICON), px, 32 * 32 * 4);
		wire_end(&me.to);
	}
}

static void
over_tell(char *link, bool words)
{
	struct buf *b;

	if (words == me.words && (link == NULL) == (me.over == NULL) &&
	    (link == NULL || strcmp(link, me.over) == 0)) {
		free(link);
		return;
	}
	free(me.over);
	me.over = link;
	me.words = words;
	b = wire_begin(&me.to, FROM_OVER);
	put_text(b, link);
	put_int(b, words);
	wire_end(&me.to);
}

/* ---- What's under the mouse ---- */

static struct item *
item_at(int x, int y)
{
	struct sight s = page_sight(me.p);

	if (x < 0 || y < 0 || x >= me.w || y >= me.h)
		return NULL;
	return paint_at(&s, (float)x, (float)y);
}

/* The element that something in the page is of */
static struct node *
node_of(const struct item *t)
{
	struct node *n = t != NULL ? t->box->node : NULL;

	while (n != NULL && n->type != NODE_ELEMENT)
		n = flat_up(n);
	return n;
}

static struct item *
item_of(const struct node *n)
{
	struct layout *l = me.p->layout;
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
	struct page *p = me.p;
	struct happening h = { .type = type, .at = n };
	int id = p->doc_id;

	if (p->world == NULL)
		return true;
	if (e != NULL) {
		h.x = (float)e->x;
		h.y = (float)e->y;
		h.by_x = (float)(e->x - me.x);
		h.by_y = (float)(e->y - me.y);
		h.button = e->button > 0 ? e->button == 1 ? 0 : e->button == 2 ?
		    1 : 2 : 0;
		h.buttons = (int)me.buttons;
		h.clicks = e->clicks;
		h.mods = e->mods;
	}
	return world_event(p->world, &h) && p->doc_id == id;
}

static bool
tell_text(const char *type, struct node *n, const char *text)
{
	struct happening h = { .type = type, .at = n, .key = text };

	if (me.p->world == NULL)
		return true;
	return world_event(me.p->world, &h);
}

/* Ways to change what's in a field, as input_types in web.js has them */
enum { BY_TYPING, BY_LINE, BY_BACKSPACE, BY_DELETE, BY_CUT, BY_PASTE,
	BY_WORD_BACK, BY_WORD_ON, BY_CHOICE };

/* Something is about to change: false if scripts don't want that. */
static bool
ask_typed(const char *text, int way)
{
	struct page *p = me.p;
	struct happening h = { .type = "beforeinput", .at = p->focus, .key =
	    text, .code = way };
	struct node *n = p->focus;
	int id = p->doc_id;

	if (p->world == NULL)
		return true;
	return world_event(p->world, &h) && p->doc_id == id && p->focus == n;
}

/* What was typed in a field is different. */
static void
tell_typed(struct node *n, const char *text, int way)
{
	struct happening h = { .type = "input", .at = n, .key = text, .code =
	    way };

	if (n == NULL)
		return;
	field_get(n)->changed = true;
	if (me.p->world == NULL)
		return;
	field_get(n)->typed = true;
	world_event(me.p->world, &h);
}

/* A key or the mouse in what can be edited: false if that was for it. What
 * comes of it is up to web.js. */
static bool
tell_edit(const char *type, const char *key, int x, int y, unsigned mods,
    int clicks)
{
	struct happening h = { .type = type, .at = me.p->focus, .key = key,
	    .x = (float)x, .y = (float)y, .mods = mods, .clicks = clicks };

	if (me.p->world == NULL)
		return true;
	return world_event(me.p->world, &h);
}

/* Something else is under the mouse. */
static void
mouse_over(struct node *n, const struct bde_event *e)
{
	struct page *p = me.p;
	struct happening h = { .type = "hover", .at = n, .other = p->hover };

	if (n == p->hover)
		return;
	page_over(p, n);
	if (p->world == NULL)
		return;
	if (e != NULL) {
		h.x = (float)e->x;
		h.y = (float)e->y;
		h.mods = e->mods;
	}
	world_event(p->world, &h);
}

static void
hover(int x, int y)
{
	struct item *t = item_at(x, y);
	struct node *n = node_of(t);
	bool words;
	char *link;

	if (n == NULL && me.p->world != NULL && x >= 0)
		n = me.p->doc->html;
	if (n != me.p->hover) {
		struct bde_event e = { .x = x, .y = y };

		mouse_over(n, &e);
		t = item_at(x, y);
		n = node_of(t);
	}
	link = n != NULL ? page_link(me.p, n) : NULL;
	words = link == NULL && t != NULL && (t->kind == ITEM_TEXT ||
	    is_text(t->box->node));
	if (n != NULL && words && (node_up(n, TAG_button) != NULL || (t->piece
	    != NULL && t->piece->box->style->choose == W_none)))
		words = false;
	over_tell(link, words);
}

/* ---- Scrolling that the eye can follow ---- */

static float
glide_at(const struct node *n, bool aside)
{
	return n == NULL ? aside ? me.p->x : me.p->y : aside ? n->scroll_x :
	    n->scroll_y;
}

static void
glide_put(struct node *n, bool aside, float at)
{
	struct page *p = me.p;

	if (n != NULL)
		page_scroll_in(p, n, aside ? at : n->scroll_x, aside ?
		    n->scroll_y : at);
	else
		page_scroll(p, aside ? at : p->x, aside ? p->y : at);
}

/* The next step. Returns when there's another one, or 0. */
static int64_t
glide_on(int64_t now)
{
	struct glide *g = &me.glide;
	struct node *n = NULL;
	float at;
	bool done;

	if (!g->on)
		return 0;
	if (now < g->then + 10)
		return g->then + 10;
	/* What's scrolled may be gone by now. It has to be under the mouse, as
	 * it was. */
	if (g->n != NULL)
		for (n = node_of(item_at(g->x, g->y)); n != NULL && n != g->n;
		    n = flat_up(n))
			;
	at = n == g->n ? glide_at(n, g->aside) : 0;
	if (n != g->n || me.p->doc_id != g->doc || fabsf(at - g->at) > 1) {
		g->on = false;		/* The page went somewhere else. */
		return 0;
	}
	spring_go(&g->s, (double)g->to, WHEEL_STIFF, (double)(now - g->then) /
	    1000);
	done = spring_there(&g->s, (double)g->to);
	glide_put(n, g->aside, done ? g->to : (float)g->s.at);
	g->at = glide_at(n, g->aside);
	g->then = now;
	/* It's there, or it can't go on. */
	if (done || fabs((double)g->at - g->s.at) > 2)
		g->on = false;
	return g->on ? now + 10 : 0;
}

/* False if it's at its end already */
static bool
glide(struct node *n, bool aside, float by, float most)
{
	struct glide *g = &me.glide;
	bool goes = g->on && g->n == n && g->aside == aside;
	float at = glide_at(n, aside), to = roundf(fminf(fmaxf((goes ? g->to :
	    at) + by, 0), fmaxf(most, 0)));

	to = page_snap(me.p, n, aside, goes ? g->to : at, to);
	me.p->going.on = false;
	if (to == at && !goes && !(g->fine && at + by > 0 && at + by < most))
		return false;
	if (g->fine && page_snap(me.p, n, aside, at, at + by) == at + by) {
		/* It's under their fingers. Parts of pixels are for the next
		 * time. */
		g->on = false;
		at += by + g->rest;
		glide_put(n, aside, at);
		g->rest = fminf(fmaxf(at - glide_at(n, aside), -0.5f), 0.5f);
		return true;
	}
	if (me.dump >= 0 || about.jumps) {
		glide_put(n, aside, to);
		return true;
	}
	g->to = to;
	if (!goes) {
		g->s = (struct spring){ (double)at, 0 };
		g->n = n;
		g->aside = aside;
		g->at = at;
		g->doc = me.p->doc_id;
		g->then = now_ms() - 16;
		g->on = true;
	}
	g->x = me.x;
	g->y = me.y;
	return true;
}

static bool
glide_page(bool aside, float by)
{
	const struct page *p = me.p;

	if (p->layout == NULL || (!aside && page_locked(p)))
		return false;
	if (!aside && me.reel.last >= 0 && !about.jumps && me.dump < 0 &&
	    !me.glide.on && page_keeps_none(me.p)) {
		put_real(wire_begin(&me.to, FROM_GLIDE), (double)by);
		wire_end(&me.to);
		return true;
	}
	return glide(NULL, aside, by, aside ? p->layout->w - p->w :
	    p->layout->h - p->h);
}

/* ---- Doing things ---- */

/* ---- Signing in ----
 * What's typed is only told to the window when it was sent, and what the window
 * knows only comes here when the user has picked it. */

static bool
is_word(const struct node *n)
{
	const char *type;

	return n->tag == TAG_input && field_kind(n) == FIELD_TEXT && (type =
	    node_attr(n, "type")) != NULL && same(type, "password");
}

static bool
says(const struct node *n, const char *what)
{
	const char *v = node_attr(n, "autocomplete");

	return v != NULL && find_in(v, what) != NULL;
}

/* A field for who it is: how sure that is, or 0 */
static int
is_name(const struct node *n)
{
	const char *type = node_attr(n, "type"), *name = node_attr(n, "name");

	if (n->tag != TAG_input || field_kind(n) != FIELD_TEXT || is_word(n) ||
	    says(n, "one-time-code") || says(n, "cc-") || (type != NULL && (
	    same(type, "search") || same(type, "number") || same(type, "url"))))
		return 0;
	return says(n, "username") ? 4 : says(n, "email") || (type != NULL &&
	    same(type, "email")) ? 3 : name != NULL && (find_in(name, "user") !=
	    NULL || find_in(name, "login") != NULL || find_in(name, "mail") !=
	    NULL) ? 2 : 1;
}

struct login_form {
	struct node *name, *word[4];	/* or NULL */
	int nwords;
};

/* What there is around this field or button: its form, or all of the page */
static struct login_form
login_form(struct node *n, bool typed)
{
	struct node *form = n->tag == TAG_form ? n : field_form(n), *k;
	struct login_form f = { 0 };
	int best = 0;

	for (k = form != NULL ? form : me.p->doc->root; k != NULL; k =
	    node_next(k, form)) {
		bool full = k->field != NULL && k->field->edit.text.n > 0;
		int sure;

		if (k->type != NODE_ELEMENT || k->box == NULL || field_off(k) ||
		    (typed && !full))
			continue;
		if (is_word(k) && !says(k, "one-time-code") && !says(k,
		    "cc-")) {
			if (f.nwords < COUNT(f.word))
				f.word[f.nwords++] = k;
			continue;
		}
		sure = is_name(k);
		/* The last one in front of the password, unless one says that
		 * it's for this */
		if (sure > 0 && (f.nwords == 0 ? sure >= best || (sure > 1 &&
		    best < 4) : sure > best)) {
			f.name = k;
			best = sure;
		}
	}
	/* Without a password, any field could be for something else. */
	if (f.nwords == 0 && best < 3)
		f.name = NULL;
	return f;
}

static void
login_drop(void)
{
	free(me.login_name);
	if (me.login_word != NULL)
		wipe(me.login_word, strlen(me.login_word));
	free(me.login_word);
	me.login_name = me.login_word = NULL;
	me.login_at = NULL;
	me.login_since = 0;
}

/* A button was used, or Enter: this could be signing in. */
static void
login_note(struct node *n)
{
	struct login_form f;
	struct node *word = NULL;
	int i;

	if (n == NULL || about.kin.kind > KIN_FRAME || !starts(page_from(me.p),
	    "http"))
		return;
	f = login_form(n, true);
	if (f.nwords == 0 && f.name == NULL)
		return;
	/* A new password is typed twice, and mostly after the old one. */
	for (i = 0; i < f.nwords; i++)
		if (word == NULL || says(f.word[i], "new-password") || (i > 1 &&
		    strcmp(f.word[i]->field->edit.text.p, f.word[i -
		    1]->field->edit.text.p) == 0))
			word = f.word[i];
	login_drop();
	me.login_name = xstrdup(f.name != NULL ? f.name->field->edit.text.p :
	    "");
	me.login_word = word != NULL ? xstrdup(word->field->edit.text.p) :
	    NULL;
	me.login_at = word != NULL ? word : f.name;
	me.login_since = now_ms();
	me.login_doc = me.p->doc_id;
}

static void
login_sent(void)
{
	struct buf *b;

	if (me.login_since == 0)
		return;
	b = wire_begin(&me.to, FROM_LOGIN);
	put_text(b, me.login_name);
	put_text(b, me.login_word);
	wire_end(&me.to);
	login_drop();
}

/* Pages that do it all by scripts take the field away when it's done. Returns
 * when to look again, or 0. */
static int64_t
login_look(int64_t now)
{
	struct node *n = me.login_at, *k;

	if (me.login_since == 0)
		return 0;
	if (me.login_doc != me.p->doc_id) {
		login_sent();
		return 0;
	}
	for (k = n; k->parent != NULL || k->host != NULL; k = k->parent != NULL
	    ? k->parent : k->host)
		;
	if (k != me.p->doc->root || (n->box == NULL && !me.p->need_style &&
	    !me.p->need_layout && me.p->layout != NULL)) {
		login_sent();
		return 0;
	}
	if (now - me.login_since > 15000) {
		login_drop();
		return 0;
	}
	return now + 300;
}

/* The user went to a field where a name or a password goes. */
static void
login_offer(struct node *n, bool wanted)
{
	struct login_form f;

	if (n == NULL || !is_text(n) || (!wanted &&
	    field_get(n)->edit.text.n > 0) || about.kin.kind > KIN_FRAME)
		return;
	f = login_form(n, false);
	if (n != f.name && !is_word(n) && !wanted)
		return;
	if (f.name == NULL && f.nwords == 0)
		return;
	me.login_asked = n;
	me.asked_doc = me.p->doc_id;
	wire_say(&me.to, FROM_LOGINS);
}

/* A page can say where typing should go at first, unless the user was faster. */
static void
autofocus(void)
{
	struct page *p = me.p;
	struct node *n;

	if (p->doc == NULL || p->layout == NULL || p->need_style ||
	    p->need_layout)
		return;
	if (p->focus != NULL || about.kin.kind != KIN_TAB) {
		me.focus_doc = p->doc_id;
		return;
	}
	for (n = p->doc->root; n != NULL; n = flat_next(n, NULL))
		if (n->type == NODE_ELEMENT && n->box != NULL && node_attr(n,
		    "autofocus") != NULL && field_kind(n) != FIELD_NONE &&
		    !field_off(n))
			break;
	if (n == NULL && !me.loaded)
		return;			/* It may still come. */
	me.focus_doc = p->doc_id;
	if (n != NULL)
		page_focus(p, n);
	me.blink = now_ms();
}

static void
login_type(struct node *n, const char *text)
{
	int id = me.p->doc_id;

	if (strcmp(field_get(n)->edit.text.p != NULL ?
	    field_get(n)->edit.text.p : "", text) == 0)
		return;
	page_focus(me.p, n);
	if (me.p->doc_id != id || me.p->focus != n || !ask_typed(text,
	    BY_PASTE))
		return;
	edit_set(&field_get(n)->edit, text);
	me.p->need_draw = true;
	tell_typed(n, text, BY_PASTE);
	if (me.p->doc_id == id && field_get(n)->typed) {
		field_get(n)->typed = false;
		tell("change", n, NULL);
	}
}

/* The user has picked who to be. */
static void
login_fill(const char *name, const char *word)
{
	struct login_form f;
	int i;

	if (me.login_asked == NULL || me.asked_doc != me.p->doc_id)
		return;
	f = login_form(me.login_asked, false);

	if (f.name != NULL && *name != '\0')
		login_type(f.name, name);
	for (i = 0; i < f.nwords; i++)
		if (!says(f.word[i], "new-password")) {
			login_type(f.word[i], word);
			break;
		}
	me.login_asked = NULL;
}

/* ---- Going somewhere ---- */

static void
leave(const char *url, const char *body, size_t len, const char *type,
    bool replace, int where, int id, bool show, bool refresh)
{
	struct buf *b;

	login_sent();
	b = wire_begin(&me.to, FROM_GO);
	put_text(b, url);
	put_int(b, body != NULL);
	put_bytes(b, body, len);
	put_text(b, type);
	put_int(b, replace);
	put_int(b, where);
	put_int(b, id);
	put_int(b, show);
	put_int(b, refresh);
	wire_end(&me.to);
	me.leaving = me.leaving || where == GO_HERE;
}

/* Where a link with this target goes */
static int
where_is(const char *target, int *id)
{
	const struct kin *k = &about.kin;
	struct inner *in;

	*id = 0;
	if (target == NULL || *target == '\0' || same(target, "_self") ||
	    (k->name != NULL && strcmp(target, k->name) == 0))
		return GO_HERE;
	if (same(target, "_parent") || same(target, "_top"))
		return k->kind != KIN_FRAME ? GO_HERE : same(target, "_top") ?
		    GO_TOP : GO_UP;
	in = inner_named(me.p, target);
	if (in == NULL)
		return GO_TAB;
	inner_need(me.p, in);
	*id = in->id;
	return GO_INNER;
}

static void
go_at(const char *url, const char *target, bool show, bool replace)
{
	int id, where = where_is(target, &id);

	if (where == GO_HERE && page_jump(me.p, url))
		return;
	if (page_leads(page_from(me.p), url))
		leave(url, NULL, 0, NULL, replace, where, id, show, false);
	else if (starts(url, "javascript:")) {
		size_t n;
		char *text = url_unescape(url + 11, strlen(url + 11), &n);

		if (me.p->world != NULL)
			world_say(me.p->world, text);
		free(text);
	} else if (!starts(url, "file:") && !starts(url, "about:"))
		notice(NOTICE_LINK, url);
}

static void
go(const char *url, bool tab, bool show, bool replace)
{
	go_at(url, tab ? "_blank" : NULL, show, replace);
}

/* Which window a form's answer is for */
static const char *
form_target(const struct node *form, const struct node *button)
{
	const char *v = button != NULL ? node_attr(button, "formtarget") : NULL;

	return v != NULL ? v : node_attr(form, "target");
}

static void
send_form(struct node *form, struct node *button)
{
	char *url, *body, *type;
	int where, id;
	size_t len;

	if (form != NULL && me.login_since == 0)
		login_note(form);
	if (form == NULL || !page_send(me.p, form, button, &url, &body, &len,
	    &type)) {
		if (form != NULL)
			notice(NOTICE_FORM, "");
		return;
	}
	if (page_leads(page_from(me.p), url)) {
		where = where_is(form_target(form, button), &id);
		leave(url, body, len, type, false, where, id, true, false);
	}
	free(url);
	free(type);
	free(body);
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
	struct buf *b = wire_begin(&me.to, FROM_OPTIONS);
	struct node *o;
	int i = 0, k = 0;

	put_int(b, from);
	for (o = option_next(n, NULL); o != NULL && k < OPTIONS; o =
	    option_next(n, o), i++) {
		char *label;

		if (i < from)
			continue;
		label = option_text(o);
		if (strlen(label) > 90) {
			int cut = 87;

			while (cut > 0 && ((uint8_t)label[cut] & 0xc0) == 0x80)
				cut--;
			strcpy(label + cut, "...");
		}
		put_text(b, label);
		put_int(b, node_attr(o, "disabled") != NULL);
		put_int(b, option_picked(n, o));
		free(label);
		k++;
	}
	put_text(b, NULL);
	put_int(b, o != NULL);
	wire_end(&me.to);
	me.menu_doc = me.p->doc;
	me.menu_node = n;
	me.menu_from = from + OPTIONS;
}

/* A click on it, or Enter. False if there's nothing to do. */
static bool
use(struct node *at, bool tab)
{
	struct page *p = me.p;
	struct node *n, *k;
	const char *v;
	char *url;

	for (n = at; n != NULL; n = flat_up(n)) {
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
			notice(NOTICE_FILES, "");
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
					me.blink = now_ms();
				} else
					use(k, false);
				return true;
			}
		}
		if (n->tag == TAG_summary && n->parent != NULL &&
		    n->parent->tag == TAG_details) {
			page_details(p, n->parent, !n->parent->open);
			p->need_style = p->need_all = true;
			p->later = p->rest = 0;
			return true;
		}
		if (edit_host(n) != NULL && n->tag == TAG_a)
			return true;
		if (n->tag == TAG_a || n->tag == TAG_area || n->tag ==
		    TAG_embed) {
			url = page_link(p, n);
			if (url == NULL)
				return node_attr(n, "href") != NULL;
			v = node_attr(n, "target");
			go_at(url, tab ? "_blank" : v, !tab, false);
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
	struct page *p = me.p;
	struct node *n, *first = NULL, *was = NULL, *to = NULL;
	bool passed = p->focus == NULL;

	if (p->doc == NULL)
		return;
	page_flush(p, true);
	for (n = p->doc->root; n != NULL; n = flat_next(n, NULL)) {
		const char *order = node_attr(n, "tabindex");
		bool can = n->box != NULL && n->style != NULL &&
		    n->style->visibility == W_visible && (order == NULL ||
		    order[0] != '-') && ((n->tag == TAG_a &&
		    node_attr(n, "href") != NULL) || n->tag == TAG_summary ||
		    media_keys(n) ||
		    (order != NULL && p->world != NULL) || (edit_host(n) ==
		    n && p->world != NULL) ||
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
	me.blink = now_ms();
	p->need_draw = true;
}

static char *
selected(void)
{
	struct page *p = me.p;
	struct buf b = { 0 };
	struct spot a, z, t;

	choose_spots(p);
	a = p->sel_a;
	z = p->sel_b;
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

/* The field that's typed in now, or NULL if there's none */
static struct edit *
typing(float *w, float *h, const struct style **st)
{
	struct page *p = me.p;
	struct item *t;
	float x, y;

	*w = *h = 100;
	*st = NULL;
	if (p->focus == NULL || !is_text(p->focus) || (t = item_of(p->focus)) ==
	    NULL || field_off(p->focus))
		return NULL;
	paint_inner(t, &x, &y, w, h);
	*st = t->box->style;
	return &field_get(p->focus)->edit;
}

static void
typed(struct edit *e, float w, float h, const struct style *st)
{
	edit_show(e, w, h, st);
	me.blink = now_ms();
	me.p->need_draw = true;
}

static void
option_chosen(int which)
{
	struct node *n, *s = me.menu_node;
	bool more, other = false;
	int i = 0;

	if (me.menu_doc != me.p->doc || s == NULL)
		return;
	more = node_attr(s, "multiple") != NULL;
	for (n = option_next(s, NULL); n != NULL; n = option_next(s, n), i++)
		if (i == which) {
			bool was = option_picked(s, n);

			other = more || !was;
			option_pick(s, n, !(more && was));
		}
	me.p->need_draw = true;
	if (other) {
		tell_typed(s, NULL, BY_CHOICE);
		tell("change", s, NULL);
	}
}

static void
command(int c)
{
	struct page *p = me.p;
	const struct style *st;
	struct edit *e;
	float w, h;
	char *s;

	if (c >= DO_OPTION) {
		option_chosen(c - DO_OPTION);
		return;
	}
	switch (c) {
	case DO_COPY:
	case DO_CUT:
		/* Scripts may have something else for it. */
		if (!tell_text(c == DO_COPY ? "copy" : "cut", p->focus, NULL))
			break;
		if ((s = selected()) == NULL)
			break;
		copy(s);
		free(s);
		if (c == DO_CUT && page_edits(p))
			tell_edit("edit", "Cut", 0, 0, 0, 0);
		else if (c == DO_CUT && typing(&w, &h, &st) != NULL &&
		    ask_typed(NULL, BY_CUT) && (e = typing(&w, &h, &st)) !=
		    NULL) {
			edit_put(e, "", 0);
			typed(e, w, h, st);
			tell_typed(p->focus, NULL, BY_CUT);
		}
		break;
	case DO_ALL:
		if ((e = typing(&w, &h, &st)) != NULL) {
			e->from = 0;
			e->at = e->text.n;
		} else if (page_edits(p) && !tell_edit("edit", "All", 0, 0, 0,
		    0))
			;
		else if (p->layout != NULL && p->layout->texts > 0) {
			struct item *t = item_of_text(p->layout,
			    p->layout->texts - 1);

			p->sel_a = (struct spot){ 0, 0 };
			p->sel_b = (struct spot){ p->layout->texts - 1, t !=
			    NULL ? t->piece->len : 0 };
			p->selected = true;
			choose_nodes(p);
		}
		p->need_draw = true;
		break;
	case DO_SEARCH:
		if ((s = selected()) == NULL)
			break;
		say_text(FROM_SEARCH, s);
		free(s);
		break;
	case DO_MORE:
		if (me.menu_doc == p->doc && me.menu_node != NULL)
			options(me.menu_node, me.menu_from);
		break;
	case DO_LOGIN:
		if (p->focus != NULL && is_text(p->focus))
			login_offer(p->focus, true);
		else if (p->doc != NULL) {
			struct login_form f = login_form(p->doc->root, false);

			login_offer(f.nwords > 0 ? f.word[0] : f.name, true);
		}
		break;
	case DO_LEAVE:			/* the note was read */
		p->scripts = false;
		break;
	}
}

static void
page_menu(int x, int y)
{
	struct node *n = node_of(item_at(x, y));
	char *s = selected(), *link = n != NULL ? page_link(me.p, n) : NULL;
	struct buf *b = wire_begin(&me.to, FROM_MENU);

	put_int(b, n != NULL && (is_text(n) || edit_host(n) != NULL));
	put_int(b, s != NULL);
	put_text(b, link);
	put_text(b, n != NULL && n->tag == TAG_img ? n->pic_url : NULL);
	wire_end(&me.to);
	free(s);
	free(link);
}

/* ---- The mouse and the keys ---- */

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
	struct page *p = me.p;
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
		ok = world_event(p->world, &h) && p->doc_id == id;
	}
	buf_free(&b);
	return ok;
}

/* A click by the mouse or a key, and what comes of it */
static void
click(struct node *n, const struct bde_event *e, bool follow)
{
	struct page *p = me.p;
	struct node *k;
	const char *role;

	for (k = n; k != NULL; k = flat_up(k)) {
		role = node_attr(k, "role");
		if (field_kind(k) == FIELD_SUBMIT || field_kind(k) ==
		    FIELD_BUTTON || field_kind(k) == FIELD_IMAGE || k->tag ==
		    TAG_button || (role != NULL && same(role, "button"))) {
			login_note(k);
			break;
		}
		if (k->tag == TAG_a && node_attr(k, "href") != NULL) {
			login_drop();
			break;
		}
	}
	if (p->world != NULL) {
		struct bde_event at = *e;
		float x, y;

		if (e->type == BDE_KEY) {	/* in the middle of it */
			at.clicks = 0;
			at.x = at.y = 0;
			if (page_where(p, n, &x, &y) && n->box != NULL) {
				at.x = (int)(x + n->box->w / 2);
				at.y = (int)(y + n->box->h / 2);
			}
		}
		if (!tell("click", n, &at) || !follow)
			return;
	}
	if (follow)
		use(n, (e->mods & BDE_CTRL) != 0);
}

/* False if that was for what's edited */
static bool
edit(const struct bde_event *e)
{
	struct buf b = { 0 };
	const char *name = NULL;
	bool ok;
	int i;

	for (i = 0; i < COUNT(key_names); i++)
		if (e->key == key_names[i].key)
			name = key_names[i].name;
	if (name == NULL) {
		uint32_t c = (e->mods & (BDE_CTRL | BDE_ALT | BDE_SUPER)) !=
		    0 ? e->plain : e->key;

		if (c < 32 || c >= 0x110000)
			return true;
		buf_utf8(&b, c);
		buf_add(&b, "", 0);
		name = b.p;
	}
	ok = tell_edit("edit", name, 0, 0, e->mods, 0);
	buf_free(&b);
	return ok;
}

static void
key(const struct bde_event *e)
{
	struct page *p = me.p;
	struct edit *t;
	const struct style *st;
	float w, h;
	bool changed, shift = (e->mods & BDE_SHIFT) != 0;

	if (!tell_key("keydown", e))
		return;
	t = typing(&w, &h, &st);
	if (e->key == 27) {
		page_focus(p, NULL);
		choose_none(p);
		p->need_draw = true;
		return;
	}
	if (e->key == '\t' && (e->mods & (BDE_CTRL | BDE_ALT)) == 0) {
		focus_next(shift);
		return;
	}
	if (t != NULL) {
		bool ctrl = (e->mods & BDE_CTRL) != 0, plain = (e->mods &
		    (BDE_CTRL | BDE_ALT | BDE_SUPER)) == 0;
		struct buf b = { 0 };
		int way = e->key == 127 ? ctrl ? BY_WORD_BACK : BY_BACKSPACE :
		    e->key == BDE_DELETE ? ctrl ? BY_WORD_ON : BY_DELETE :
		    e->key == '\r' ? BY_LINE : BY_TYPING;
		bool done;

		if (way == BY_TYPING && e->key >= 32 && e->key < 0x110000) {
			buf_utf8(&b, e->key);
			buf_add(&b, "", 0);
		}
		if (way == BY_LINE ? t->lines : way != BY_TYPING || (b.p !=
		    NULL && plain)) {
			if (!ask_typed(b.p, way) || (t = typing(&w, &h, &st))
			    == NULL) {
				buf_free(&b);
				return;
			}
		}
		done = edit_key(t, e->key, e->plain, e->mods, w, st, &changed);
		if (done)
			typed(t, w, h, st);
		if (done && changed)
			tell_typed(p->focus, b.p, way);
		buf_free(&b);
		if (done)
			return;
	}
	if (page_edits(p) && !edit(e))
		return;
	if (p->focus != NULL) {
		if (t != NULL && e->key == '\r') {
			struct node *form = field_form(p->focus);

			login_note(p->focus);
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
		command(DO_ALL);
		return;
	}
	if ((e->mods & (BDE_ALT | BDE_SUPER)) != 0)
		return;
	switch (e->key) {
	case BDE_UP:
	case BDE_DOWN:
		glide_page(false, e->key == BDE_UP ? -60 : 60);
		break;
	case BDE_LEFT:
	case BDE_RIGHT:
		glide_page(true, e->key == BDE_LEFT ? -60 : 60);
		break;
	case BDE_PAGE_UP:
	case BDE_PAGE_DOWN:
	case ' ':
		glide_page(false, p->h * (e->key == BDE_PAGE_UP || (e->key ==
		    ' ' && shift) ? -0.9f : 0.9f));
		break;
	case BDE_HOME:
	case BDE_END:
		glide_page(false, e->key == BDE_HOME ? -1e9f : 1e9f);
		break;
	}
}

/* Click in a field of the page, or move there with the button held */
static void
field_click(struct node *n, int x, int y, bool more, int clicks)
{
	struct page *p = me.p;
	struct item *t = item_of(n);
	float fx, fy, w, h;

	if (t == NULL)
		return;
	paint_inner(t, &fx, &fy, &w, &h);
	if (!t->fixed) {
		fx -= p->x;
		fy -= p->y;
	}
	edit_click(&field_get(n)->edit, (float)x - fx, (float)y -
	    fy, w, h, t->box->style, more, clicks);
	if (more)
		edit_show(&field_get(n)->edit, w, h, t->box->style);
	me.blink = now_ms();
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
	at = ((float)x + (t->fixed ? 0 : me.p->x) - fx - 7) / fmaxf(w - 14,
	    1);
	at = lo + fminf(fmaxf(at, 0), 1) * (hi - lo);
	text = xprintf("%g", roundf(at));
	if (field_get(n)->edit.text.p == NULL || strcmp(text,
	    field_get(n)->edit.text.p) != 0) {
		edit_set(&field_get(n)->edit, text);
		tell_typed(n, NULL, BY_CHOICE);
	}
	free(text);
	me.p->need_draw = true;
}

static void
press(const struct bde_event *e)
{
	struct page *p = me.p;
	struct sight s;
	struct item *t;
	struct node *n;

	me.buttons |= e->button == 1 ? 1 : e->button == 3 ? 2 : 4;
	me.under = NULL;
	if (e->button == 3) {
		n = node_of(item_at(e->x, e->y));
		tell("mousedown", n, e);
		if (tell("contextmenu", n, e))
			page_menu(e->x, e->y);
		return;
	}
	if (e->button == 2) {
		if (me.over != NULL)
			go(me.over, true, false, false);
		return;
	}
	if (e->button != 1)
		return;
	me.down = true;
	me.moved = false;
	me.down_x = e->x;
	me.down_y = e->y;
	t = item_at(e->x, e->y);
	n = node_of(t);
	me.under = n;
	page_press(p, n);
	if (p->world != NULL) {
		struct node *to;

		if (!tell("mousedown", n, e))
			return;
		t = item_at(e->x, e->y);
		n = node_of(t);
		for (to = n; to != NULL; to = flat_up(to))
			if (node_attr(to, "tabindex") != NULL ||
			    media_keys(to) ||
			    edit_host(to) == to ||
			    (to->tag == TAG_a && node_attr(to, "href")
			    != NULL && edit_host(to) == NULL) || (field_kind(to) != FIELD_NONE &&
			    !field_off(to)))
				break;
		if (to != p->focus)
			page_focus(p, to);
		t = item_at(e->x, e->y);
		n = node_of(t);
	}
	if (page_edits(p) && n != NULL && edit_host(n) == p->focus) {
		me.in_edit = true;
		tell_edit("place", NULL, e->x, e->y, e->mods, e->clicks);
		return;
	}
	if (p->world != NULL && n != NULL && !is_text(n) && node_up(n,
	    TAG_button) != NULL)
		return;			/* What's selected stays so. */
	choose_none(p);
	p->need_draw = true;
	if (p->focus != NULL && p->focus != n && p->world == NULL)
		page_focus(p, NULL);
	if (n != NULL && is_text(n) && !field_off(n)) {
		page_focus(p, n);
		me.in_field = true;
		field_click(n, e->x, e->y, (e->mods & BDE_SHIFT) != 0,
		    e->clicks);
		return;
	}
	if (n != NULL && field_kind(n) == FIELD_RANGE &&
	    !field_off(n)) {
		page_focus(p, n);
		me.in_field = true;
		range_click(n, e->x);
		return;
	}
	s = page_sight(p);
	/* user-select: none */
	if ((t = item_at(e->x, e->y)) != NULL && (t->piece != NULL ?
	    t->piece->box : t->box)->style->choose == W_none) {
		p->selected = false;
		return;
	}
	if (paint_spot(&s, (float)e->x, (float)e->y,
	    &p->sel_a)) {
		p->sel_b = p->sel_a;
		me.selecting = true;
		if (e->clicks >= 2 && me.over == NULL && (t =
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
			choose_nodes(p);
			me.selecting = false;
		}
	}
}

static void
drag(int x, int y)
{
	struct page *p = me.p;
	struct sight s;

	if (abs(x - me.down_x) + abs(y - me.down_y) > 5)
		me.moved = true;
	if (me.in_edit && page_edits(p)) {
		if (me.moved)
			tell_edit("stretch", NULL, x, y, 0, 1);
	} else if (me.in_field && p->focus != NULL) {
		if (field_kind(p->focus) == FIELD_RANGE)
			range_click(p->focus, x);
		else
			field_click(p->focus, x, y, true, 1);
	} else if (me.selecting && me.moved && p->layout != NULL) {
		if (y < 0)
			page_scroll(p, p->x, p->y - 30);
		else if (y >= me.h)
			page_scroll(p, p->x, p->y + 30);
		s = page_sight(p);
		if (paint_spot(&s, (float)x, (float)y,
		    &p->sel_b))
			p->selected = p->sel_a.text != p->sel_b.text ||
			    p->sel_a.at != p->sel_b.at;
		if (p->selected)
			choose_nodes(p);
		else
			p->chosen = false;
		p->need_draw = true;
	}
}

static void
release(const struct bde_event *e)
{
	bool still = me.down && !me.moved && !me.in_field, field = me.in_field
	    && !me.moved;
	struct page *p = me.p;
	struct node *n, *k, *under = me.under;

	me.buttons &= ~(e->button == 1 ? 1u : e->button == 3 ? 2u : 4u);
	if (e->button != 1) {
		tell("mouseup", node_of(item_at(e->x, e->y)), e);
		return;
	}
	page_press(p, NULL);
	me.under = NULL;
	me.down = me.selecting = me.in_field = me.in_edit = false;
	if (p->world != NULL) {
		int id = p->doc_id;

		if (p->focus != NULL && field_kind(p->focus) == FIELD_RANGE &&
		    field_get(p->focus)->typed) {
			field_get(p->focus)->typed = false;
			tell("change", p->focus, NULL);
		}
		n = node_of(item_at(e->x, e->y));
		tell("mouseup", n, e);
		/* It's a click on what both places are in. */
		if (p->doc_id != id)
			return;
		n = node_of(item_at(e->x, e->y));
		for (; under != NULL; under = flat_up(under)) {
			for (k = n; k != NULL && k != under; k = flat_up(k))
				;
			if (k != NULL)
				break;
		}
		if (under != NULL && under->type == NODE_ELEMENT) {
			click(under, e, still && !p->selected);
			if (e->clicks == 2 && p->doc_id == id)
				tell("dblclick", under, e);
		}
	} else if (still && !p->selected) {
		n = node_of(item_at(me.down_x, me.down_y));
		if (n != NULL)
			use(n, (e->mods & BDE_CTRL) != 0);
	}
	hover(e->x, e->y);
	if (field && p->doc != NULL)
		login_offer(p->focus, false);
}

/* Scroll the part that the mouse is over, or else the page. done: the window
 * did that, and only scripts have to hear of it */
static void
wheel(const struct bde_event *e, bool done)
{
	struct page *p = me.p;
	struct node *n;
	/* A wheel turns by whole steps, or by one and a half; fingers don't. */
	bool fine = e->wheel * 2 != roundf(e->wheel * 2);
	float by = -e->wheel * (fine ? 45 : 90);
	bool aside = (e->mods & BDE_SHIFT) != 0;
	struct buf *b;

	if (p->world != NULL) {
		struct happening ev = { .type = "wheel", .at = node_of(item_at(
		    e->x, e->y)), .x = (float)e->x, .y = (float)e->y, .mods =
		    e->mods, .by_x = aside ? by : 0, .by_y = aside ? 0 : by };

		if (!world_event(p->world, &ev))
			return;
	}
	if (done)
		return;
	me.glide.fine = fine;
	for (n = node_of(item_at(e->x, e->y)); n != NULL; n = flat_up(n)) {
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
		    0.5f)) {
			/* What's around it may not be meant to move then. */
			if (most >= 1 && (aside ? st->over_x : st->over_y) !=
			    W_auto)
				return;
			continue;
		}
		glide(n, aside, by, most);
		me.glide.fine = false;
		return;
	}
	/* A frame that has no more to show leaves it to the page around. */
	if ((about.kin.bare || !glide_page(aside, by)) && about.kin.kind ==
	    KIN_FRAME) {
		b = wire_begin(&me.to, FROM_WHEEL);
		put_real(b, (double)e->wheel);
		put_int(b, e->mods);
		wire_end(&me.to);
	}
	me.glide.fine = false;
}

/* The window draws a page's scroll bar, but a frame has to do it itself. */
static bool
bar_place(float *at, float *high)
{
	const struct page *p = me.p;
	float h = (float)me.h, all = p->layout != NULL ? p->layout->h : 0;

	if (about.kin.kind != KIN_FRAME || about.kin.bare || p->bar <= 0 ||
	    all <= h + 1)
		return false;
	*high = fmaxf(h * h / all, fminf(30, h / 2));
	*at = (h - *high) * p->y / (all - h);
	return true;
}

static void
bar_draw(struct image *im)
{
	uint32_t c = premultiply(me.p->dark ? 0x90d0d0d0 : 0x90606060);
	int w = (int)me.p->bar, x, y, i;
	float at, high;

	if (!bar_place(&at, &high))
		return;
	x = im->w - w + 3;
	w -= 6;
	for (y = (int)at + 2; y < (int)(at + high) - 2; y++) {
		int end = (int)fminf((float)y - at - 2, at + high - 3 -
		    (float)y), in = end >= w / 2 || w < 3 ? 0 : w / 2 - end;

		for (i = x + in; i < x + w - in; i++)
			if (i >= 0 && i < im->w && y >= 0 && y < im->h)
				im->px[(size_t)y * (size_t)im->stride +
				    (size_t)i] = over(im->px[(size_t)y *
				    (size_t)im->stride + (size_t)i], c, 255);
	}
}

/* The same for something in the page that scrolls */
static bool
bar_inside(int what, const struct bde_event *e)
{
	struct page *p = me.p;
	struct node *n = me.bar_of;
	struct box *b;
	float r[4], x, y, at, room, most;
	bool aside = me.bar_aside, fixed;
	struct sight s;

	if (p->doc == NULL || p->layout == NULL || me.bar_doc != p->doc_id)
		n = NULL;
	if (what == MOUSE_DOWN && e->button == 1) {
		s = page_sight(p);
		b = paint_bar(&s, (float)e->x, (float)e->y, &aside);
		n = b != NULL ? b->node : NULL;
		me.grab = -1;
	}
	me.bar_of = NULL;
	if (n == NULL || n->box == NULL || !layout_bar(n->box, aside, r) ||
	    !layout_seen(n, &x, &y, &fixed))
		return false;
	b = n->box;
	at = aside ? (float)e->x - x - r[0] : (float)e->y - y - r[1];
	if (!fixed)
		at += aside ? p->x : p->y;
	most = aside ? b->full_w - b->w : b->full_h - b->h;
	room = aside ? b->w - b->border[LEFT] - b->border[RIGHT] - 4 - r[2] :
	    b->h - b->border[TOP] - b->border[BOTTOM] - 4 - r[3];
	if (what == MOUSE_DOWN) {
		float high = aside ? r[2] : r[3], size = aside ? b->w : b->h;

		if (at < 0 || at > high)
			glide(n, aside, (at < 0 ? -size : size) * 0.9f, most);
		else
			me.grab = at;
	} else if (what == MOUSE_MOVE && me.grab >= 0 && room > 0) {
		float to = (aside ? n->scroll_x : n->scroll_y) + (at -
		    me.grab) * most / room;

		page_scroll_in(p, n, aside ? to : n->scroll_x, aside ?
		    n->scroll_y : to);
	}
	if (what != MOUSE_UP) {
		me.bar_of = n;
		me.bar_aside = aside;
		me.bar_doc = p->doc_id;
	} else if (me.grab >= 0)
		page_go(p, n, n->scroll_x, n->scroll_y, 0);
	return true;
}

/* True if that was for the bar. */
static bool
bar_mouse(int what, const struct bde_event *e)
{
	struct page *p = me.p;
	float at, high, h = (float)me.h;

	if (!me.on_bar && (what == MOUSE_DOWN || me.bar_of != NULL) &&
	    bar_inside(what, e))
		return true;

	if (!bar_place(&at, &high)) {
		me.on_bar = false;
		return false;
	}
	if (what == MOUSE_DOWN && e->button == 1 && (float)e->x >= (float)me.w -
	    p->bar) {
		me.on_bar = true;
		me.grab = (float)e->y - at;
		if (me.grab < 0 || me.grab > high) {
			page_scroll(p, p->x, p->y + (me.grab < 0 ? -h : h) *
			    0.9f);
			me.on_bar = bar_place(&at, &high);
			me.grab = fminf(fmaxf((float)e->y - at, 0), high);
		}
		return true;
	}
	if (!me.on_bar)
		return false;
	if (what == MOUSE_MOVE && h > high)
		page_scroll(p, p->x, ((float)e->y - me.grab) / (h - high) *
		    (p->layout->h - h));
	if (what == MOUSE_UP)
		me.on_bar = false;
	return true;
}

/* Go to where the window has scrolled it. If there was more than one such place
 * since the last time, only the last one matters. */
static void
scroll_now(void)
{
	struct page *p = me.p;

	if (!me.reel.waits)
		return;
	me.reel.waits = false;
	if (p->layout == NULL)
		return;
	p->going.on = false;
	me.reel.up = me.reel.to < p->y;
	me.reel.moved = now_ms();
	/* If that isn't how far it goes, reel_tell() says so. */
	page_scroll(p, p->x, me.reel.to);
	me.reel.expects = me.reel.to;
}

static void
mouse_do(int what, const struct bde_event *at)
{
	struct bde_event e = *at;

	scroll_now();
	if (bar_mouse(what, &e))
		return;
	switch (what) {
	case MOUSE_MOVE:
		if (me.p->world != NULL)
			tell("mousemove", node_of(item_at(e.x, e.y)), &e);
		me.x = e.x;
		me.y = e.y;
		if (me.down)
			drag(e.x, e.y);
		else
			hover(e.x, e.y);
		break;
	case MOUSE_DOWN:
		press(&e);
		break;
	case MOUSE_UP:
		if (me.down && e.button == 1)
			drag(e.x, e.y);
		release(&e);
		break;
	case MOUSE_WHEEL:
		wheel(&e, e.button != 0);
		break;
	case MOUSE_LEAVE:
		mouse_over(NULL, NULL);
		over_tell(NULL, false);
		break;
	}
}

/* A mouse says where it is up to a thousand times in a second, and a page can
 * take long for each of them. So only the last one of them counts, once for
 * each picture, or else there's no time left for the pictures. The same goes
 * for the wheel. */
static void
mouse_now(void)
{
	int64_t since = now_ms();
	struct page *p = me.p;

	if (!me.mouse.waits)
		return;
	me.mouse.waits = false;
	if (p->doc == NULL)
		return;
	mouse_do(me.mouse.what, &me.mouse.e);
	/* As long again for the rest, and some for what it led to */
	me.mouse.next = now_ms() + (now_ms() - since) + (me.p != p ? 0 :
	    p->cost < 30 ? p->cost : 30);
	if (me.mouse.next < since + 12)
		me.mouse.next = since + 12;
}

static void
mouse(struct reader *r)
{
	struct bde_event e = { 0 }, *was = &me.mouse.e;
	int what = get_num(r, MOUSE_MOVE, MOUSE_LEAVE);

	e.x = get_num(r, -100000, 100000);
	e.y = get_num(r, -100000, 100000);
	e.button = get_num(r, 0, 3);
	e.clicks = get_num(r, 0, 1000);
	e.mods = (unsigned)get_num(r, 0, 255);
	e.wheel = (float)get_real(r);
	if (me.mouse.waits && (what != me.mouse.what || e.mods != was->mods ||
	    e.button != was->button))
		mouse_now();
	if (what != MOUSE_MOVE && what != MOUSE_WHEEL) {
		mouse_do(what, &e);
		return;
	}
	if (me.mouse.waits && what == MOUSE_WHEEL)
		e.wheel += was->wheel;
	*was = e;
	me.mouse.what = what;
	me.mouse.waits = true;
}

/* ---- What scripts asked for ---- */

static void
wish(struct page *p, struct wish *w)
{
	char *url, *body, *type;
	struct buf *b;
	int where, id;
	size_t len;

	switch (w->what) {
	case WISH_GO:
		if (!w->refresh)
			go(w->url, false, true, w->replace);
		else if (!page_jump(p, w->url) && page_leads(page_from(p),
		    w->url))
			leave(w->url, NULL, 0, NULL, false, GO_HERE, 0, true,
			    true);
		break;
	case WISH_TAB:
		go(w->url, true, true, false);
		break;
	case WISH_FORM:
		if (!page_send(p, w->node, w->button, &url, &body, &len,
		    &type))
			break;
		if (page_leads(page_from(p), url)) {
			where = where_is(form_target(w->node, w->button), &id);
			leave(url, body, len, type, false, where, id, true,
			    false);
		}
		free(url);
		free(body);
		free(type);
		break;
	case WISH_STEP:
		b = wire_begin(&me.to, FROM_STEP);
		put_int(b, w->by);
		wire_end(&me.to);
		break;
	case WISH_RELOAD:
		login_sent();
		put_int(wire_begin(&me.to, FROM_RELOAD), w->refresh);
		wire_end(&me.to);
		me.leaving = true;
		break;
	case WISH_PRINT:
		if (me.dump < 0)
			wire_say(&me.to, FROM_PAPER);
		break;
	case WISH_SHUT:
		wire_say(&me.to, FROM_SHUT);
		break;
	case WISH_USE:
		if (me.dump < 0)
			use(w->node, false);
		else if ((url = page_link(p, w->node)) != NULL) {
			if (where_is(node_attr(w->node, "target"), &id) !=
			    GO_TAB)
				go_at(url, node_attr(w->node, "target"), true,
				    false);
			free(url);
		}
		break;
	}
}

/* ---- What the window says ---- */

static void
page_in(struct reader *r)
{
	struct request q = { 0 };
	struct page *p = me.p;
	const char *type, *charset, *refresh, *rules, *error, *state,
	    *data;
	bool back;
	size_t n;
	float x, y;

	q.url = xstrdup(get_line(r));
	type = get_text(r);
	charset = get_text(r);
	refresh = get_text(r);
	rules = get_text(r);
	error = get_text(r);
	q.status = (int)get_int(r);
	p->npast = (int)get_int(r);
	state = get_text(r);
	back = get_int(r) != 0;
	x = (float)get_real(r);
	y = (float)get_real(r);
	p->refreshed = (int)get_int(r);
	data = get_bytes(r, &n);
	if (r->bad)
		_exit(1);
	p->state = state != NULL ? xstrdup(state) : NULL;
	q.type = (char *)(uintptr_t)type;
	q.charset = (char *)(uintptr_t)charset;
	q.refresh = (char *)(uintptr_t)refresh;
	q.rules = (char *)(uintptr_t)rules;
	q.error = (char *)(uintptr_t)error;
	buf_add(&q.data, data, n);
	page_open(p, &q);
	free(q.url);
	buf_free(&q.data);
	if (back) {			/* where it was is better */
		free(p->want);
		p->want = NULL;
		p->x = x;
		p->y = y;
	}
}

/* What was asked for; or, if that has begun already, some more of it */
static void
got(struct reader *r, bool begun)
{
	int id = (int)get_int(r);
	struct request **at, *q;
	const char *s;
	bool more;
	size_t n;

	for (at = &me.want; (q = *at) != NULL && q->id != id; at = &q->next)
		;
	if (q == NULL)
		return;
	if (begun) {
		more = get_int(r) == 0;
		s = get_text(r);
		q->error = s != NULL ? xstrdup(s) : NULL;
		s = get_bytes(r, &n);
		q->data.n = 0;
		buf_add(&q->data, s, n);
	} else
		more = got_read(q, r);
	if (!more)
		*at = q->next;
	/* If there's more to come, the page may still say that it's enough. */
	page_got(q, me.p, more);
	if (!more)
		net_free(q);
}

/* True if it's kept for later. */
static bool
hear(struct msg *m)
{
	struct reader *r = &m->r;
	struct page *p = me.p;
	struct bde_event e = { 0 };
	const struct style *st;
	const char *s, *t;
	struct edit *f;
	float w, h, z;
	bool on;
	int i;

	/* These need the page. */
	if (p->doc == NULL && ((m->what >= TO_GOT && m->what <= TO_STAY) ||
	    m->what == TO_POP))
		return false;
	/* It has to say first what it does with messages. */
	if (p->script != NULL && p->world != NULL && world_loading(p->world) &&
	    (m->what == TO_POSTED || m->what == TO_PORT)) {
		*me.held_end = m;
		me.held_end = &m->next;
		return true;
	}
	if (inner_hear(p, m->what, r))
		return false;
	switch (m->what) {
	case TO_FONTS:
		letters_installed(get_line(r));
		break;
	case TO_FONT:			/* nobody waits for it */
		if (get_int(r) > 0 && get_int(r) > 0 && (i = wire_file(
		    &me.to)) >= 0)
			close(i);
		break;
	case TO_LOOK:
		if (me.printing)
			paper_end(true);
		about.dark = get_int(r) != 0;
		about.accent = (uint32_t)get_int(r);
		about.no_scripts = get_int(r) == 0;
		world_talks = get_int(r) != 0;
		about.compat = get_int(r) != 0;
		about.no_ads = get_int(r) != 0;
		about.jumps = get_int(r) != 0;
		css_still = get_int(r) != 0;
		p->need_style = p->need_all = p->lit = p->doc !=
		    NULL;
		break;
	case TO_SIZE:
		me.w = get_num(r, 1, 20000);
		me.h = get_num(r, 1, 20000);
		z = (float)get_real(r);
		if (me.printing)
			paper_end(true);
		p->bar = about.kin.bare ? 0 : (float)get_num(r, 0, 100);
		if (!r->bad)
			page_size(p, (float)me.w, (float)me.h, z);
		me.dirty = true;
		break;
	case TO_ROOM:
		if (me.px != NULL)
			munmap(me.px, me.room * 2);
		me.which = (int)get_int(r);
		me.room = (size_t)get_int(r);
		i = wire_file(&me.to);
		me.px = mmap(NULL, me.room * 2, PROT_READ | PROT_WRITE,
		    MAP_SHARED, i, 0);
		if (me.px == MAP_FAILED)
			me.px = NULL;
		close(i);
		memset(me.taken, 0, sizeof(me.taken));
		me.drew = -1;
		me.reel.last = -1;
		me.dirty = true;
		break;
	case TO_SOUND:
		media_sound(wire_file(&me.to));
		break;
	case TO_FREE:
		i = get_num(r, 0, 3);
		if (get_int(r) == me.which)
			me.taken[i] = false;
		break;
	case TO_SHOW:
		i = get_num(r, SHOW_NOT, SHOW_AWAKE);
		me.shown = i == SHOW_IT;
		me.awake = i == SHOW_AWAKE;
		me.dirty = me.dirty || !me.sent;
		me.mouse.waits = me.mouse.waits && me.shown;
		if (!me.shown && p->doc != NULL)
			mouse_over(NULL, NULL);
		break;
	case TO_PAGE:
		if (p->doc == NULL)
			page_in(r);
		me.quiet = now_ms();
		break;
	case TO_POP: {
		float x, y;

		s = get_line(r);
		t = get_text(r);
		x = (float)get_real(r);
		y = (float)get_real(r);
		page_pop(p, s, t, x, y);
		break;
	}
	case TO_PAST:
		p->npast = (int)get_int(r);
		break;
	case TO_STORE:
		on = get_int(r) != 0;
		i = (int)get_int(r);
		s = get_text(r);
		world_kept(p, on, s, get_text(r), i != 0);
		break;
	case TO_BEEN:
		while (r->p < r->end && !r->bad)
			page_visited(get_line(r));
		break;
	case TO_GOT:
	case TO_MORE:
		got(r, m->what == TO_MORE);
		me.quiet = now_ms();
		break;
	case TO_KEY:
		me.touched = now_ms();
		mouse_now();
		scroll_now();
		on = get_int(r) != 0;
		e.type = on ? BDE_KEY_UP : BDE_KEY;
		e.key = (uint32_t)get_int(r);
		e.plain = (uint32_t)get_int(r);
		e.mods = (unsigned)get_int(r);
		e.repeats = get_int(r) != 0;
		if (on)
			tell_key("keyup", &e);
		else
			key(&e);
		break;
	case TO_MOUSE:
		me.touched = now_ms();
		mouse(r);
		break;
	case TO_PASTE:
		s = get_line(r);
		if (!tell_text("paste", p->focus, s))
			break;
		if (typing(&w, &h, &st) != NULL && ask_typed(s, BY_PASTE) &&
		    (f = typing(&w, &h, &st)) != NULL) {
			edit_put(f, s, strlen(s));
			typed(f, w, h, st);
			tell_typed(p->focus, s, BY_PASTE);
		}
		break;
	case TO_FOCUS:
		me.in_use = get_int(r) != 0;
		me.focused = get_int(r) != 0;
		me.blink = now_ms();
		p->need_draw = true;
		break;
	case TO_DO:
		command((int)get_int(r));
		break;
	case TO_FIND:
		z = p->y;
		free(me.find);
		me.find = xstrdup(get_line(r));
		page_find(p, me.find);
		if (get_int(r) == 0)
			page_scroll(p, p->x, z);
		break;
	case TO_NEXT:
		page_found(p, get_num(r, -1, 1));
		break;
	case TO_SCROLL:
		me.touched = now_ms();
		z = (float)get_real(r);
		if (get_num(r, 0, 1) != 0 && !r->bad) {
			me.reel.waits = true;
			me.reel.to = z;
			/* Gliding by itself would only be in the way. */
			me.glide.on = me.glide.on && (me.glide.n != NULL ||
			    me.glide.aside);
		} else
			page_scroll(p, p->x, z);
		break;
	case TO_GLIDE:
		me.touched = now_ms();
		z = (float)get_real(r);
		if (p->layout != NULL && !me.glide.on)
			glide(NULL, false, z - p->y, p->layout->h - p->h);
		break;
	case TO_STOP:
		page_stop(p);
		break;
	case TO_STAY:
		me.leaving = false;
		me.quiet = now_ms();
		break;
	case TO_PRINT:
		me.paper.w = get_num(r, 200, 3000);
		me.paper.h = get_num(r, 200, 3000);
		me.paper.backs = get_int(r) != 0;
		if (!r->bad)
			paper_begin();
		break;
	case TO_LOGIN:
		s = get_line(r);
		t = get_line(r);
		if (!r->bad)
			login_fill(s, t);
		wipe((void *)(uintptr_t)t, strlen(t));
		break;
	case TO_PING:
		wire_say(&me.to, FROM_PONG);
		break;
	case TO_DUMP:
		me.dump = (int)get_int(r);
		me.dump_w = (int)get_int(r);
		me.dump_h = (int)get_int(r);
		me.after = (int)get_int(r);
		me.now = get_int(r) != 0;
		about.whole = true;
		break;
	}
	return false;
}

/* ---- On paper ---- */

enum { PRINT_WAIT = 4000 };

static void
paper_begin(void)
{
	struct page *p = me.p;

	if (p->doc == NULL || me.printing)
		return;
	tell("beforeprint", NULL, NULL);
	me.print_whole = about.whole;
	about.whole = true;
	me.printing = true;
	me.print_since = now_ms();
	print_begin(p, &me.paper);
}

/* A part of the file, or with nothing in it the end of it */
static void
paper_say(const void *data, size_t n)
{
	size_t at = 0, k;
	struct buf *b;

	do {
		k = n - at > 1 << 20 ? 1 << 20 : n - at;
		b = wire_begin(&me.to, me.dump >= 0 ? FROM_DUMP : FROM_PRINT);
		put_int(b, 1);
		if (me.dump >= 0) {
			put_int(b, 0);
			put_int(b, 0);
		}
		put_bytes(b, (const char *)data + at, k);
		wire_end(&me.to);
		wire_flush(&me.to, true);
		at += k;
	} while (at < n);
}

static void
paper_print(void)
{
	print_do(me.p, &me.paper, paper_say);
	paper_say("", 0);
	if (me.dump >= 0) {
		me.dump = -1;
		me.done = true;
	}
}

/* Early: something else came up before it was done, and it's given up. */
static void
paper_end(bool early)
{
	me.printing = false;
	about.whole = me.print_whole;
	print_end(me.p);
	if (early)
		paper_say("", 0);
	tell("afterprint", NULL, NULL);
	me.dirty = true;
}

/* ---- Without a window: what the page came to ---- */

/* Where each element is, one on a line, to compare with something else */
static void
boxes_print(struct buf *o, const struct page *p)
{
	struct node *n, *k;

	for (n = p->doc->root; n != NULL; n = flat_next(n, NULL)) {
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
			buf_printf(o, "%s%d", k == n ? "" : "<", i);
		}
		buf_printf(o, "\t%.1f\t%.1f\t%.1f\t%.1f\n", (double)x, (double)y,
		    (double)n->box->w, (double)n->box->h);
	}
}

/* Where frames are, for the window: it draws them there, below what's in this
 * picture. All of them, as they have to know their size. */
static bool
frame_there(const struct node *n)
{
	const struct inner *in = inner_of(me.p, n);

	return in != NULL && in->there;
}

static void
places_tell(void)
{
	struct sight s = page_sight(me.p);
	struct layout *l = me.p->layout;
	struct buf b = { 0 };
	int i, k, down = me.reel.last >= 0 ? (int)me.p->y : 0;

	if (me.p->inner != NULL)
		put_int(&b, me.reel.last >= 0);
	for (i = 0; me.p->inner != NULL && i < l->nitems; i++) {
		const struct item *t = &l->items[i];
		struct inner *in;
		const struct place *q = NULL;
		int hits = 0;
		float x, y, w, h;

		if (t->kind != ITEM_THING || t->box->node->tag != TAG_iframe ||
		    (in = inner_of(me.p, t->box->node)) == NULL)
			continue;
		for (k = 0; k < me.places.n; k++)
			if (me.places.p[k].node == t->box->node)
				q = &me.places.p[k];
		put_int(&b, in->id);
		if (q == NULL) {
			paint_inner(t, &x, &y, &w, &h);
			put_int(&b, 0);
			put_int(&b, 0);
			put_int(&b, (int)roundf(fminf(w, 1e6f)));
			put_int(&b, (int)roundf(fminf(h, 1e6f)));
			for (k = 0; k < 7; k++)
				put_int(&b, 0);
			continue;
		}
		put_int(&b, q->x);
		put_int(&b, q->y);
		put_int(&b, q->w);
		put_int(&b, q->h);
		for (k = 0; k < 4; k++)
			put_int(&b, q->cut[k]);
		put_int(&b, q->back);
		/* Something that can't be seen may be over it to get what the
		 * mouse does. */
		for (k = 0; k < 5; k++) {
			const struct item *o = paint_at(&s, (float)q->cut[0] +
			    (float)(q->cut[2] - q->cut[0]) * (k == 4 ? 0.5f :
			    k & 1 ? 0.8f : 0.2f), (float)(q->cut[1] - down) +
			    (float)(
			    q->cut[3] - q->cut[1]) * (k == 4 ? 0.5f : k & 2 ?
			    0.8f : 0.2f));

			hits += o != NULL && o->box->node == t->box->node;
		}
		put_int(&b, hits > 0);
		put_int(&b, (int)(fminf(fmaxf(q->zoom, 0.01f), 100) * 10000));
	}
	if (b.n != me.placed.n || (b.n > 0 && memcmp(b.p, me.placed.p, b.n) !=
	    0)) {
		buf_add(wire_begin(&me.to, FROM_PLACES), b.p, b.n);
		wire_end(&me.to);
		buf_free(&me.placed);
		me.placed = b;
	} else
		buf_free(&b);
}

static void
dump(void)
{
	struct page *p = me.p;
	struct buf b = { 0 };
	struct image im = { 0 };
	struct buf *o;
	int h = me.dump_h, y;

	if (me.dump == DUMP_PDF) {
		me.paper = (struct paper){ 595, 842, true };
		if (p->doc != NULL && !me.printing)
			paper_begin();
		return;
	}
	if (p->doc != NULL)
		page_flush(p, true);
	if (p->layout == NULL)
		;
	else if (me.dump == DUMP_BOXES)
		boxes_print(&b, p);
	else if (me.dump == DUMP_TEXT) {
		if (p->layout->texts > 0)
			paint_text(p->layout, (struct spot){ 0, 0 },
			    (struct spot){ p->layout->texts, 0 }, &b);
		buf_str(&b, "\n");
	} else {
		if (me.dump == DUMP_ALL) {
			h = (int)fminf(p->layout->h, 20000);
			h = h > 0 ? h : 1;
			p->h = (float)h;
		}
		im = (struct image){ xcalloc((size_t)me.dump_w * (size_t)h,
		    4), me.dump_w, h, me.dump_w };
		me.w = me.dump_w;
		me.h = h;
		page_draw(p, &im, false, false, &me.places, NULL, NULL);
		places_tell();
		buf_add(&b, im.px, (size_t)im.w * (size_t)h * 4);
		free(im.px);
	}
	/* In parts, and an empty one is the last. */
	for (y = 0;; y += 1 << 20) {
		size_t n = b.n - (size_t)y;

		if ((size_t)y > b.n)
			n = 0;
		n = n > 1 << 20 ? 1 << 20 : n;
		o = wire_begin(&me.to, FROM_DUMP);
		put_int(o, p->layout != NULL);
		put_int(o, im.w);
		put_int(o, h);
		put_bytes(o, b.p + (n > 0 ? y : 0), n);
		wire_end(&me.to);
		wire_flush(&me.to, true);
		if (n == 0)
			break;
	}
	buf_free(&b);
	me.dump = -1;
	me.done = true;
}

/* Is everything there, and did the scripts get their time? */
static bool
settled(void)
{
	struct page *p = me.p;

	if (me.now)
		return true;
	if (p->doc == NULL || me.leaving || page_busy(p) || me.came != NULL ||
	    (p->world != NULL && world_asks(p->world)) || (p->world == NULL &&
	    (p->need_style || p->need_layout)))
		me.quiet = now_ms();
	return now_ms() - me.quiet > (p->world != NULL ? me.after : 50);
}

/* ---- Running ---- */

static int64_t
sooner(int64_t a, int64_t b)
{
	return a == 0 || (b != 0 && b < a) ? b : a;
}

/* ---- Pictures for the window to scroll ---- */

enum {
	REEL_STEP = 256,	/* so many rows more at a time */
	REST_AFTER = 1500,	/* in ms: without anything to do */
	COMES_EACH = 90,	/* in ms: pictures while a page comes */
	REEL_RESTS = 500,	/* in ms: until it's tried again */
};

/* The memory for a picture has one that's for what's on top at its end. */
static bool
reel_fits(void)
{
	size_t n = (size_t)me.w * (size_t)me.h * 4, rows = (me.room - n) /
	    ((size_t)me.w * 4);
	int i;

	if (me.dump >= 0 || about.kin.kind != KIN_TAB || rows < (size_t)me.h +
	    (size_t)me.h / 2)
		return false;
	if (me.reel.rows != (int)rows || me.reel.w != me.w || me.reel.h !=
	    me.h)
		me.reel.last = -1;
	me.reel.rows = (int)rows;
	me.reel.w = me.w;
	me.reel.h = me.h;
	for (i = 0; i < 2 && me.reel.last < 0; i++)
		me.reel.r[i] = (struct reel){ .px = me.px + (size_t)i *
		    (me.room / 4), .w = me.w, .rows = (int)rows };
	return true;
}

/* Which picture, how large; the rows of the page that are in it, and how many
 * it has room for; where the page is scrolled to, how high it is, how far it
 * went without the window, which document it is; where something's new; what's on
 * top, where that's new, and where there is any of it; and where the wheel is
 * for the page. */
static void
reel_tell(const struct reeled *o)
{
	const struct reel *r = &me.reel.r[me.reel.last];
	struct page *p = me.p;
	struct wheeled keep[REEL_KEEPS];
	struct buf b = { 0 };
	int i, k, n = page_keeps(p, keep);

	me.reel.own += (double)p->y - (double)me.reel.expects;
	me.reel.expects = p->y;
	put_int(&b, me.which);
	put_int(&b, me.reel.last);
	put_int(&b, me.w);
	put_int(&b, me.h);
	put_int(&b, r->y0);
	put_int(&b, r->y1);
	put_int(&b, r->rows);
	put_real(&b, (double)p->y);
	put_real(&b, (double)fmaxf(p->layout->h, p->h));
	put_real(&b, me.reel.own);
	put_int(&b, p->doc_id);
	put_int(&b, me.reel.over);
	put_int(&b, o->nwhere);
	for (i = 0; i < o->nwhere; i++)
		for (k = 0; k < 4; k++)
			put_int(&b, o->where[i][k]);
	put_int(&b, n);
	for (i = 0; i < n; i++) {
		put_int(&b, keep[i].stays);
		for (k = 0; k < 4; k++)
			put_int(&b, (int)fminf(fmaxf(keep[i].r[k], -1e6f),
			    1e6f));
	}
	if (!o->page && !o->over && b.n == me.reel.told.n && memcmp(b.p,
	    me.reel.told.p, b.n) == 0) {
		buf_free(&b);
		return;
	}
	buf_add(wire_begin(&me.to, FROM_REEL), b.p, b.n);
	buf_free(&me.reel.told);
	me.reel.told = b;
	for (k = 0; k < 4; k++)
		put_int(&me.to.out, o->page ? o->at[k] : 0);
	for (k = 0; k < 4; k++)
		put_int(&me.to.out, o->over ? o->top_at[k] : 0);
	wire_end(&me.to);
}

/* Draw what's different, or some more for the window to go on with. Returns
 * when to go on, or 0. */
static int64_t
reel_draw(void)
{
	struct page *p = me.p;
	struct reel *r = me.reel.r, *was = me.reel.last >= 0 ? &r[me.reel.last]
	    : NULL;
	struct image top[2];
	struct reeled o = { .high = me.h };
	int i = me.reel.last == 0, k, see = (int)p->y, all, most, ahead, first,
	    last;
	int64_t now = now_ms(), since = now - me.reel.cut;
	bool blink = (now - me.blink) / BLINK % 2 == 0, more = true, goes = now
	    - me.reel.moved < 300;

	if (was == NULL) {
		/* The window hasn't heard of any of it, or forgets it. */
		i = me.taken[0] ? 1 : 0;
		me.reel.over = -1;
		me.reel.expects = p->y;
		me.dirty = true;
		seen_free(&p->seen);
		seen_free(&p->seen_top);
	}
	k = was == NULL ? me.taken[2] : me.reel.over == 0;
	if (me.taken[i] || me.taken[2 + k])
		return 0;
	/* More of where it's going, and some of where it was */
	all = me.h + (int)roundf(fmaxf(p->layout->h - (float)me.h, 0));
	all = all > see + me.h ? all : see + me.h;
	most = me.reel.rows - me.h;
	ahead = most * 2 / 3;
	first = see - (me.reel.up ? ahead : most - ahead);
	last = see + me.h + (me.reel.up ? most - ahead : ahead);
	if (first < 0) {
		last -= first;
		first = 0;
	}
	if (last > all) {
		first -= last - all;
		first = first < 0 ? 0 : first;
		last = all;
	}
	o.y0 = see;
	o.y1 = see + me.h;
	if (was != NULL && was->y0 <= o.y1 && was->y1 >= o.y0) {
		o.y0 = was->y0 < first ? first : was->y0 < see ? was->y0 : see;
		o.y1 = was->y1 > last ? last : was->y1 > o.y1 ? was->y1 : o.y1;
		more = o.y0 > first || o.y1 < last;
		if (more && !goes && since < REEL_RESTS)
			;
		else if (o.y1 < last && (!me.reel.up || o.y0 <= first))
			o.y1 = last < o.y1 + REEL_STEP ? last : o.y1 +
			    REEL_STEP;
		else if (o.y0 > first)
			o.y0 = first > o.y0 - REEL_STEP ? first : o.y0 -
			    REEL_STEP;
		if (!me.dirty && o.y0 == was->y0 && o.y1 == was->y1)
			return more && since < REEL_RESTS ? me.reel.cut +
			    REEL_RESTS : 0;
	}
	for (all = 0; all < 2; all++)
		top[all] = (struct image){ me.px + (size_t)(all + 1) * (me.room
		    / 4) - (size_t)me.w * (size_t)me.h, me.w, me.h, me.w };
	me.dirty = false;
	o.to = &r[i];
	o.was = was;
	o.top = &top[k];
	o.top_was = me.reel.over >= 0 ? &top[me.reel.over] : NULL;
	first = o.y0;
	last = o.y1;
	page_draw_reel(p, &o, blink && me.in_use && me.focused, me.focused,
	    &me.places);
	if (o.page) {
		if (r[i].y0 > first || r[i].y1 < last)
			me.reel.cut = now_ms();
		me.reel.last = i;
		me.taken[i] = true;
	}
	if (o.over) {
		me.reel.over = k;
		me.taken[2 + k] = true;
	}
	if (o.page || me.places.n > 0)
		places_tell();
	reel_tell(&o);
	me.drew = -1;
	me.sent = true;
	return more ? 1 : 0;
}

static int64_t
draw(void)
{
	size_t n = (size_t)me.w * (size_t)me.h * 4;
	int i = me.taken[0] || (me.drew == 0 && !me.taken[1]) ? 1 : 0, at[4];
	struct image im, was;
	struct buf *b;
	bool blink = (now_ms() - me.blink) / BLINK % 2 == 0;

	if (me.px == NULL || n > me.room || me.p->layout == NULL || me.done)
		return 0;
	if (reel_fits() && page_reels(me.p))
		return reel_draw();
	if (me.reel.last >= 0) {	/* It was one until now. */
		me.reel.last = me.drew = -1;
		me.reel.told.n = 0;
		i = me.taken[0] ? 1 : 0;
		me.dirty = true;
	}
	if (me.taken[i] || !me.dirty)
		return 0;
	im = (struct image){ me.px + (size_t)i * (me.room / 4), me.w, me.h,
	    me.w };
	was = im;
	was.px = me.px + (size_t)me.drew * (me.room / 4);
	me.dirty = false;
	/* What's in the last one is still there, if that wasn't this one. */
	if (!page_draw(me.p, &im, blink && me.in_use && me.focused, me.focused,
	    &me.places, me.drew >= 0 && me.drew != i && me.drew_w == me.w &&
	    me.drew_h == me.h ? &was : NULL, at))
		return 0;
	bar_draw(&im);
	places_tell();
	me.taken[i] = true;
	me.drew = i;
	me.drew_w = me.w;
	me.drew_h = me.h;
	me.sent = true;
	b = wire_begin(&me.to, FROM_FRAME);
	put_int(b, me.which);
	put_int(b, i);
	put_int(b, me.w);
	put_int(b, me.h);
	for (i = 0; i < 4; i++)
		put_int(b, at[i]);
	wire_end(&me.to);
	return 0;
}


/* What was said to a worker before it could listen */
static void
held_hear(void)
{
	struct msg *m = me.held;

	me.held = NULL;
	me.held_end = &me.held;
	while (m != NULL) {
		struct msg *next = m->next;

		if (!hear(m))
			free(m);
		m = next;
	}
}

/* A page that still comes, with much to do: it's there sooner when not each
 * little step of it is drawn. Not if someone is doing something with it. */
static bool
comes(const struct page *p, int64_t now)
{
	return now - p->since < 10000 && me.worked > 10 && now - me.touched >
	    500 && now < me.pictured + COMES_EACH && me.p->shown;
}

/* Everything that's due. Returns when to go on, or 0 if nothing is to come. */
static int64_t
work(void)
{
	struct page *p = me.p;
	int64_t now = now_ms(), when = 0;
	struct request *r;
	const struct style *st;
	const char *why;
	float w, h;

	while (p->doc != NULL && (r = me.came) != NULL) {
		me.came = r->next;
		if (me.came == NULL)
			me.came_end = &me.came;
		page_got(r, p, false);
		net_free(r);
	}
	if (p->doc == NULL)
		return 0;
	if (now >= me.mouse.next) {
		mouse_now();
		now = now_ms();
		if (me.p != p || p->doc == NULL)
			return 1;
	}
	scroll_now();
	glide_on(now);
	page_goes(p, now);
	if (me.shown) {
		bool drawn = page_ready(p, now);

		me.worked += now_ms() - now;
		if (drawn) {
			me.dirty = true;
			if (me.find != NULL && *me.find != '\0' && p->found ==
			    NULL) {
				float y = p->y;

				page_find(p, me.find);
				page_scroll(p, p->x, y);
			}
		}
		when = page_when(p);
	} else if (p->world != NULL && (me.awake || media_plays(p->world))) {
		world_work(p->world, now);
		when = world_when(p->world);
	} else if (p->world != NULL) {
		/* Once in a second is enough for what isn't seen. */
		when = world_when(p->world);
		if (when > 0 && when <= now && now >= me.turn) {
			world_work(p->world, now);
			me.turn = now_ms() + OUT_OF_SIGHT;
			when = world_when(p->world);
		}
		if (when > 0 && when < me.turn)
			when = me.turn;
	}
	if (p->world != NULL)
		when = sooner(when, media_work(p->world));
	if (!me.shown && p->refresh_at > 0 && now >= p->refresh_at)
		page_ready(p, now);
	else if (!me.shown)
		when = sooner(when, p->refresh_at);
	page_wishes(p);
	/* How large frames are should be known first, but not at any price. */
	if (inner_work(p, p->shown || now_ms() - p->since > 400)) {
		page_flush(p, true);
		if (p->layout != NULL)
			places_tell();
		me.dirty = true;
	}
	else if (p->inner != NULL && !p->shown)
		when = sooner(when, now_ms() + 100);
	if (p->script != NULL && me.held != NULL && !world_loading(p->world))
		held_hear();
	if (!me.loaded && !page_busy(p) && (p->world != NULL || p->shown ||
	    !me.shown)) {
		me.loaded = true;
		wire_say(&me.to, FROM_LOADED);
	}
	if (p->world != NULL && !me.told && (why = world_dead(p->world)) !=
	    NULL) {
		me.told = true;
		notice(NOTICE_DEAD, why);
	}
	if (p->need_draw) {
		p->need_draw = false;
		me.dirty = true;
	}
	if (p->cursor_moved) {
		p->cursor_moved = false;
		me.blink = now_ms();
		me.dirty = true;
	}
	if (me.shown && me.in_use && me.focused && (typing(&w, &h, &st) !=
	    NULL || page_edits(p))) {
		static int64_t at;

		now = now_ms();
		if ((now - me.blink) / BLINK != at) {
			at = (now - me.blink) / BLINK;
			me.dirty = true;
		}
		when = sooner(when, me.blink + (at + 1) * BLINK);
	}
	if (p->next > 0 && now >= p->next) {
		p->next = 0;
		me.dirty = true;
	}
	if (me.loaded && !me.icon_told && me.dump < 0 && about.kin.kind ==
	    KIN_TAB)
		icon_tell();
	if (me.dump >= 0 && !me.printing) {
		if (settled())
			dump();
		else
			when = sooner(when, now_ms() + 5);
	} else if (me.shown && !me.printing && comes(p, now_ms()))
		when = sooner(when, me.pictured + COMES_EACH);
	else if (me.shown && !me.printing && (me.dirty || me.reel.last >= 0)) {
		when = sooner(when, draw());
		if (!me.dirty) {
			me.pictured = now_ms();
			me.worked = 0;
		}
	}
	if (me.printing) {
		page_flush(p, true);
		if ((!page_busy(p) && now_ms() - me.print_since > 100) ||
		    now_ms() - me.print_since > PRINT_WAIT) {
			paper_print();
			paper_end(false);
		} else
			when = sooner(when, now_ms() + 20);
	}
	if (me.shown)
		when = sooner(when, p->next);
	if (me.glide.on)
		when = sooner(when, me.glide.then + 10);
	if (p->going.on)
		when = sooner(when, p->going.then + 10);
	if (me.mouse.waits)
		when = sooner(when, me.mouse.next);
	if (me.focus_doc != p->doc_id)
		autofocus();
	when = sooner(when, login_look(now_ms()));
	if (p->script == NULL)
		state_tell();
	return p->wish != NULL ? 1 : when;
}

void
view_warm(void)
{
	static const struct style some = { .font_size = 16, .letter = { .word =
	    W_normal } };

	world_warm();
	font_width("a", 1, &some);
}

/* When nothing happens for a while, scripts' memory is looked through, so that
 * this isn't due while something does. Returns how long to wait. */
static int
rest(int64_t now, int wait)
{
	struct page *p = me.p;
	int64_t since = me.touched > me.busy ? me.touched : me.busy;

	if (p->world == NULL || !me.loaded || (wait >= 0 && wait < 20) ||
	    media_plays(p->world) || !world_rest(p->world, true))
		return wait;
	if (now < since + REST_AFTER)
		return wait < 0 || wait > since + REST_AFTER - now ? (int)(
		    since + REST_AFTER - now) : wait;
	world_rest(p->world, false);
	return 0;
}

void
view_run(int fd)
{
	struct msg *m;
	int64_t when, now;
	int news;

	world_base(__builtin_frame_address(0));
	me.to.fd = fd;
	me.late_end = &me.late;
	me.came_end = &me.came;
	me.held_end = &me.held;
	about.to = &me.to;
	about.load = load;
	me.places.there = frame_there;
	me.drew = me.reel.last = -1;
	/* Before it's locked: afterwards there's no such memory. */
	js_fast_room(JS_FAST_WHEN);
	news = media_ready();
	if (!cell_lock(fd))
		wire_say(&me.to, FROM_OPEN);
	about.want = want;
	about.unwant = unwant;
	about.taken = taken;
	about.ask = ask;
	letters_ask = font_ask;
	about.copy = copy;
	about.wish = wish;
	about.moved = moved;
	about.cookies = cookies;
	about.look = look;
	about.cookie = cookie;
	about.keep = keep;
	zone_read = zone;
	me.p = page_new();
	for (;;) {
		struct pollfd p[2] = { { fd, POLLIN, 0 }, { news, POLLIN, 0 } };
		int wait = -1;

		/* All that's there, before anything that takes long */
		wire_read(&me.to, false);
		for (;;) {
			if ((m = me.late) != NULL) {
				me.late = m->next;
				if (me.late == NULL)
					me.late_end = &me.late;
			} else if ((m = wire_next(&me.to)) == NULL)
				break;
			if (!hear(m))
				free(m);
		}
		if (me.to.dead)
			_exit(0);
		now = now_ms();
		when = work();
		if (now_ms() - now > 15)
			me.busy = now_ms();
		wire_flush(&me.to, false);
		if (me.to.dead)
			_exit(0);
		now = now_ms();
		if (when > 0)
			wait = when > now ? (int)(when - now) : 0;
		if (wait > 60000)
			wait = 60000;
		/* Or what a script just asked for is here already. */
		if (me.late != NULL || (me.came != NULL && me.p->doc != NULL))
			wait = 0;
		if (wire_waits(&me.to))
			p[0].events |= POLLOUT;
		js_fast_rest();
		wait = rest(now, wait);
		poll(p, 2, wait);
		if (p[1].revents != 0) {
			media_heard();
			page_unpacked(me.p);
		}
	}
}
