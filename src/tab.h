/* SPDX-License-Identifier: 0BSD */
#ifndef TAB_H
#define TAB_H

#include "net.h"
#include "wire.h"

enum { TABS_MOST = 100 };

/* What to go back to */
struct past {
	char *url, *title;
	char *state;		/* from history.pushState(), or NULL */
	struct buf data;	/* the page itself, if it's there */
	char *type, *charset, *refresh;	/* what the server said, or NULL */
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

struct tab {
	int id;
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
	int64_t pinged;		/* when it was asked, or 0 */
	struct msg *said;	/* alert() and so on: it waits for the user */
	int says;
	bool hush;		/* the user doesn't want any more of them */

	/* What it was told */
	int w, h;
	float zoom;
	bool shown, in_use, focused;

	/* Its pictures */
	struct room room, old;
	int front;		/* the one to show, or -1 */
	bool front_old;		/* that's in the old room */
	int front_w, front_h;
	int before;		/* not needed when that was drawn, or -1 */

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
	bool moved;		/* the pointer may be another one */
	bool told_open;
	void (*notice)(const char *text);
	void (*show)(int i);	/* have this one in the window */
	/* The page that's in use wants something of the window. */
	void (*hear)(struct tab *t, int what, struct reader *r);

	int dump;		/* -1, or without a window: what's wanted */
	int after;
	struct buf out;
	int out_w, out_h;
	bool out_done, out_there;
} tabs;

/* Read a file while that's still allowed. */
struct request *page_given(const char *url, const char *path);
struct request *page_given_data(const char *url, const struct buf *data);

void tabs_ready(void);
bool tabs_read(void);		/* those of the last time; false for none */
struct tab *tab_make(bool show);
void tab_new(const char *url, bool show, const struct tab *from);
void tab_shut(int i);
void tab_go(struct tab *t, const char *url, const char *body, size_t len,
    const char *type, bool linked);
void tab_step(struct tab *t, int by);	/* back is -1 */
void tab_reload(struct tab *t);
void tab_stop(struct tab *t);
void tab_wake(struct tab *t);
void tab_source(struct tab *t);
void tab_save(struct tab *t, const char *url);
const char *tab_title(const struct tab *t);
bool tab_busy(const struct tab *t);

void tabs_look(void);		/* the colors are others */
void tab_place(struct tab *t, int w, int h, bool shown, bool in_use,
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

int64_t tabs_work(void);
void tabs_network(void);

#endif
