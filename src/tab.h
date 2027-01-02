/* SPDX-License-Identifier: 0BSD */
#ifndef TAB_H
#define TAB_H

#include "net.h"
#include "reel.h"
#include "wire.h"

struct pollfd;

enum { TABS_MOST = 100, KIN_MOST = 600 };

/* What to go back to */
struct past {
	char *url, *title;
	char *state;		/* from history.pushState(), or NULL */
	struct buf data;	/* the page itself, if it's there */
	char *type, *charset, *refresh;	/* what the server said, or NULL */
	char *rules;		/* and that: see struct request */
	char *from, *base;	/* for a frame, as in struct tab */
	bool there;
	bool secure, posted, own;
	float x, y;
	int doc_id;		/* the document that it's a place in */
};

struct room {			/* memory for two pictures of a page */
	uint32_t *px;
	size_t size;		/* of each */
	int number;
};

/* A tab, or what its page has inside: a frame or a worker, which are the same
 * but for where they're shown. Each has a process of its own. */
struct tab {
	int id;
	struct tab *up, *kids, *next;	/* a tree: what it's inside of, what's
					 * inside, and its neighbor in there */
	int kind;		/* KIN_... */
	int inner;		/* what the page around it calls it */
	unsigned box;		/* BOX_... */
	char *name;		/* for links, or NULL */
	/* Pages without an address of their own belong to another one. */
	bool offline;		/* of the outermost: a file here, that mustn't
				 * use the internet */
	char *online;		/* but this one may: the user said so */
	bool asked;		/* about that, for this document */
	char *from;		/* whose rights it has, or NULL: its own */
	char *base;		/* what its links start from, or NULL */
	char *within;		/* as in struct request */
	char *jar;		/* origin, and what it's within: for storage */
	bool loaded, bare;	/* bare: without a scroll bar */
	int px, py, pw, ph;	/* its place in the page around it */
	float big;		/* how large it's drawn there: 1, mostly */
	int cut[4];		/* the part of that which isn't cut off */
	uint32_t back;		/* the color behind it */
	bool seen, mouse;	/* mouse: it gets that */
	struct live *lives;	/* its connections */
	int opener, opened;	/* the page that opened it, and what that page
				 * calls it; or 0 */
	/* Only for the outermost */
	struct tab *hover, *held, *keys;	/* where the mouse is, was
				 * pressed, and what gets the keys; or NULL */
	int at_x, at_y;		/* the mouse */
	int64_t wheeled;	/* when the wheel was last turned there */
	bool active;		/* it could have the keys itself */
	struct tab *grave;	/* it's gone, and freed when no one uses it */

	char *url, *title;
	char *origin;
	bool secure;
	struct past *past;
	int npast, at;
	int doc_id;
	struct kept *session;	/* sessionStorage, of all sites it was at */

	struct request *loading;
	char *going;		/* where to, while it's loading */
	int step;		/* 0, or how far back or on it goes */
	bool again;		/* a reload */
	bool renew;		/* because the user wants that */
	int64_t newer;		/* when it was, if this page came from one:
				 * what it loads has to be newer */
	bool replace;		/* the page that's there won't be in the past */
	int refreshed;		/* times that it went on by itself */
	bool asleep;		/* it was open the last time, but isn't yet */
	bool shut;		/* it has to go */

	/* The page's process */
	bool live;
	int cell;
	struct wire to;
	bool much;		/* that it said wasn't all heard yet */
	bool crashed;		/* and this only says so */
	bool stuck;		/* it doesn't answer */
	char *why;		/* what it does instead, or NULL */
	int64_t pinged;		/* when it was asked, or 0 */
	struct msg *said;	/* alert() and so on: it waits for the user */
	int says;
	bool hush;		/* the user doesn't want any more of them */
	int ads;		/* that this page didn't get */
	bool muted, loud;	/* loud: it can be heard */
	float sx, sw;		/* where it is on top of the window */

	/* What it was told */
	int w, h;
	float zoom;
	int shown;		/* SHOW_... */
	bool in_use, focused;

	/* Its pictures */
	struct room room, old;
	struct voices *voices;	/* what it wants to be heard, or NULL */
	int front;		/* the one to show, or -1 */
	bool front_old;		/* that's in the old room */
	int front_w, front_h;
	int before;		/* those that aren't needed when that was drawn:
				 * 1 and 2, and 4 and 8 for what's on top */
	struct reeling reel;	/* if it's one that the window scrolls */
	uint32_t *made;		/* that with what's on top: for tab_draw() */

	/* What it says about itself */
	bool busy, scripts;
	int done, all;
	float x, y, high;	/* where it's scrolled to; all of it */
	int nfound, found_at;
	char *over;		/* the link under the mouse */
	bool words;		/* there's text under it */
};

struct kept;
extern struct tabs {
	struct tab *tab[TABS_MOST];
	int n, cur;
	char *closed[20];
	int nclosed;
	int w, h;		/* the part of the window for pages */
	int bar;		/* what a scroll bar takes of it */
	float zoom;
	bool dark, talks;
	uint32_t accent;
	const char *find;	/* what's searched for, or NULL */
	struct request *given;	/* the file that the browser was started with */
	int64_t acted;		/* the last click or key in a page */
	bool changed;		/* there's something else to draw */
	bool some;		/* only a part of the page is new: */
	int part[4];		/* left, top, right, bottom */
	bool beat;		/* it's time for the next picture: it moves */
	bool moved;		/* the pointer may be another one */
	bool told_open;
	void (*notice)(const char *text);
	/* A file wants to use the internet, or to open that address. */
	void (*ask)(struct tab *t, const char *url);
	void (*show)(int i);	/* have this one in the window */
	/* The page that's in use wants something of the window. */
	void (*hear)(struct tab *t, int what, struct reader *r);

	int dump;		/* -1, or without a window: what's wanted */
	int after;
	struct buf out;
	int out_w, out_h;
	bool out_done, out_there;
	int64_t out_since;	/* waits for the frames' pictures, or 0 */
} tabs;

/* Read a file while that's still allowed. */
struct request *page_given(const char *url, const char *path);
struct request *page_given_data(const char *url, const struct buf *data);

void tabs_ready(void);
bool tabs_read(void);		/* those of the last time; false for none */
struct tab *tab_make(bool show);
struct tab *tab_new(const char *url, bool show, const struct tab *from);
void tab_shut(int i);
void tab_go(struct tab *t, const char *url, const char *body, size_t len,
    const char *type, const char *from);	/* the page that leads there,
						 * or NULL */
void tab_step(struct tab *t, int by);	/* back is -1 */
void tab_reload(struct tab *t);
/* Does it stay without this, as it's a file? The user is asked then, once. */
bool tab_offline(struct tab *t, const char *url);
void tab_stop(struct tab *t);
void tab_wake(struct tab *t);
void tab_source(struct tab *t);
void tab_save(struct tab *t, const char *url);
const char *tab_title(const struct tab *t);
bool tab_busy(const struct tab *t);

void tabs_look(void);
/* Answers of the helper that knows the installed fonts */
void tabs_fonts(void);
extern char *tabs_letters;	/* their names, or NULL until they're known */
void tab_place(struct tab *t, int w, int h, int shown, bool in_use,
    bool focused);
void tab_do(struct tab *t, int what);
void tab_find(struct tab *t, const char *what, bool go);
void tab_next(struct tab *t, int by);
void tab_scroll(struct tab *t, float y);
void tab_paste(struct tab *t, const char *text);
void tab_answer(struct tab *t, const char *text);	/* to what it said */
void tab_ping(struct tab *t);
void tab_dump(struct tab *t, bool now);
/* What to show of it, or NULL; and it was */
const uint32_t *tab_front(const struct tab *t);
void tab_drawn(struct tab *t);
bool tab_frames(const struct tab *t);	/* there are others in it to be seen */
void room_free(struct room *r);
bool tab_in_use(const struct tab *t);	/* the tab is the one in front */

/* ---- What's inside of it: kin.c ---- */
struct tab *tab_top(struct tab *t);
/* It and all that's inside, one after the other, up to NULL */
struct tab *tab_next_in(const struct tab *top, struct tab *t);
struct tab *tab_of_cell(int cell);
struct tab *tab_says(struct tab *top);	/* the one that waits for alert() */
bool tab_stuck(struct tab *top);
struct tab *tab_keys(struct tab *top);	/* what gets the keys */
const struct tab *tab_under(const struct tab *top);	/* the mouse */
/* Something the mouse did, at a point of the outermost page */
void tab_mouse(struct tab *top, int what, int x, int y, int button, int clicks,
    unsigned mods, float wheel);
/* The same for a picture of its page that's somewhere else. False if something
 * inside isn't drawn yet. */
bool tab_ready(const struct tab *top);
void tab_finish(struct tab *top, uint32_t *px, int w, int h);
/* Its picture with all that's inside. False if there's none. */
bool tab_draw(struct tab *top, uint32_t *px, int w, int h, int stride);
int tabs_wait(struct pollfd *f, int most);	/* what to wait for */
void tabs_flush(void);

int64_t tabs_work(void);
void tabs_network(void);

#endif
