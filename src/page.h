/* SPDX-License-Identifier: 0BSD */
/* A page: getting it and all that belongs to it, and keeping it laid out */
#ifndef PAGE_H
#define PAGE_H

#include "edit.h"
#include "net.h"
#include "paint.h"
#include "picture.h"
#include "motion.h"

/* A picture or a style sheet. It's kept for a while after it was used. */
struct entry {
	char *url;
	struct picture *pic;
	char *text;		/* of a style sheet */
	size_t len;
	char *base;		/* where the sheet came from in the end */
	bool css, loading, failed;
	int uses;
	int64_t when;
	size_t size;
	struct entry *next;
};

enum { WHAT_PAGE, WHAT_CSS, WHAT_PICTURE, WHAT_ASK = 50 };

struct slot {			/* a place where a style sheet goes */
	struct entry *entry;	/* or NULL for a <style> */
	struct sheet *sheet;
	char *media;
	int parent;		/* the one that imports it, or -1; -2: unused */
	int deep;
	struct node *node;	/* the <style> or <link> */
	int order;
	char *own;		/* what scripts say is in it, or NULL */
};

/* A picture, sheet or script that somebody waits to hear of */
struct waiting {
	struct node *node;
	struct entry *entry;
};

/* What to go back to */
struct past {
	char *url, *title;
	char *text;		/* the page itself, or NULL if it's too old */
	size_t len;
	bool plain;		/* it's only text */
	bool secure, posted;
	float x, y;
	int doc_id;		/* the document that it's a place in */
	char *state;		/* from history.pushState() */
};

/* What a script asked for, done when none is running */
struct wish {
	struct wish *next;
	enum { WISH_GO, WISH_TAB, WISH_FORM, WISH_STEP, WISH_RELOAD,
	    WISH_SHUT, WISH_USE } what;
	char *url, *body, *type;
	size_t len;
	int by;
	bool replace;
	struct node *node, *button;
};
struct store {			/* localStorage and sessionStorage */
	struct store *next;
	char *origin, *key, *value;
};

struct page {
	struct past *past;
	int npast, at;

	struct doc *doc;
	char *text;		/* that the document is made of */
	char *url, *title;
	bool secure, plain;
	struct slot *slot;
	int nslots;
	struct entry **used;
	int nused, used_room;
	struct arena styles;
	struct layout *layout;
	struct surround around;
	bool need_style, need_layout, need_draw;
	bool shown;		/* it was laid out before */
	bool dark;
	bool scripts;		/* it's empty without JavaScript */
	struct world *world;	/* its scripts, or NULL */
	bool world_on;		/* there are some */
	bool soon;		/* the change shouldn't wait */
	bool stale;		/* the layout's styles aren't there any more */
	bool resized, lit;	/* scripts have to hear of it */
	bool told;		/* that the scripts were stopped */
	struct motions *moves;		/* or NULL */
	int cost;		/* ms, the last time */
	int64_t turn;		/* of its scripts, while it isn't seen */
	bool laid;		/* things may be elsewhere: for scripts */
	bool scrolled;		/* and they weren't told yet */
	struct node *scrolled_in;
	struct waiting *waits;
	int nwaits, waits_room;
	struct wish *wish;	/* where a script wants to go */
	struct store *session;	/* sessionStorage */
	int doc_id;		/* goes up with each new document */
	int64_t since, later;	/* when it came; when to lay it out */
	int64_t refresh_at;
	char *refresh_url;
	int refreshed;

	struct request *loading;
	char *going;		/* where to, while it's loading */
	int step;		/* 0, or how far back or on it goes */
	bool again;		/* a reload */
	bool replace;		/* the page that's there won't be in the past */

	float zoom, w, h, x, y;	/* the window's part, and where it's at */
	char *want;		/* the #part to go to */
	struct node *focus, *hover, *pressed;
	struct spot sel_a, sel_b;	/* where it began and where it is */
	bool selected;
	struct range *found;	/* what's searched for */
	int nfound, found_at;
	int64_t next;		/* when a picture moves */
};

struct about {			/* for the browser's own pages */
	/* The HTML of about:something, or NULL if there's no such page */
	char *(*make)(const char *url);
	/* A file came that isn't a page. */
	void (*save)(struct request *r);
	void (*visited)(const char *url, const char *title);
	struct request *given;	/* the file that the browser was started with */
	bool dark;
	uint32_t accent;
	bool no_scripts;		/* the user doesn't want any */
	/* alert(), confirm() and prompt(): what was typed, or NULL */
	char *(*ask)(struct page *p, int kind, const char *text,
	    const char *with);
	void (*copy)(const char *text);
	/* The page has scripts, and they did or want something. */
	void (*wish)(struct page *p, struct wish *w);
};
extern struct about about;
/* Read a file while that's still allowed. */
struct request *page_given(const char *url, const char *path);

struct page *page_new(void);
void page_free(struct page *p);
/* Follow a link. The body is for a POST and belongs to the page then. */
void page_go(struct page *p, const char *url, char *body, size_t len,
    const char *type, bool linked);
void page_step(struct page *p, int by);		/* back is -1 */
void page_reload(struct page *p);
void page_stop(struct page *p);
bool page_busy(const struct page *p);
/* Something came from the network. */
void page_got(struct request *r, struct page *const *all, int n);
/* Style and lay out what changed. True if it has to be drawn. */
void page_moves(struct page *p, int64_t now);
bool page_ready(struct page *p, int64_t now);
int64_t page_when(const struct page *p);	/* the next thing to do, or 0 */
void page_size(struct page *p, float w, float h, float zoom);
void page_scroll(struct page *p, float x, float y);	/* to there */
void page_to(struct page *p, const char *frag);
void page_draw(struct page *p, struct image *im, bool cursor, bool focused);
struct sight page_sight(struct page *p);
void page_find(struct page *p, const char *what);
void page_found(struct page *p, int by);	/* the next one */
void page_show(struct page *p, const struct node *n);
/* Send a form. False if there's nothing to send it to */
bool page_send(struct page *p, struct node *form, struct node *button,
    char **url, char **body, size_t *len, char **type);
char *page_link(const struct page *p, const struct node *n);	/* or NULL */
const char *page_title(const struct page *p);
bool page_was(const char *url);			/* visited */
/* Put the focus there, or nowhere, and tell the scripts. */
void page_focus(struct page *p, struct node *n);
/* The mouse is over this one; it's pressed, or not. For :hover and :active */
void page_over(struct page *p, struct node *n);
void page_press(struct page *p, struct node *n);
/* Do what scripts asked for. */
void page_wishes(struct page *p);
struct wish *page_wish(struct page *p, int what, const char *url);

/* ---- For the page's scripts ---- */
bool page_may(const struct page *p, const char *url);
/* A file with text that belongs to the page */
struct entry *page_text(struct page *p, const char *url);
/* Style it now, and lay it out, too. */
void page_flush(struct page *p, bool layout);
const struct style *page_style(struct page *p, struct node *n);
bool page_where(const struct page *p, const struct node *n, float *x,
    float *y);				/* in the window */
void page_scroll_in(struct page *p, struct node *n, float x, float y);
void page_attr(struct page *p, struct node *n, const char *name,
    const char *was);			/* an attribute is different */
void page_nodes(struct page *p, struct node *in);	/* new from HTML */
void page_sheet(struct page *p, struct node *n);	/* <style>, <link> */
void page_sheet_text(struct page *p, struct node *n, const char *text);
const char *page_sheet_said(const struct page *p, const struct node *n);
void page_svg(struct page *p, struct node *n);
void page_gone(struct page *p, struct node *n);
void page_retitle(struct page *p);
void page_field(struct page *p, struct node *n);
struct entry *page_picture(const struct page *p, const struct node *n);
void page_wait(struct page *p, struct node *n, struct entry *e);
/* The next one that has come, or NULL */
struct node *page_came(struct page *p, bool *failed);
bool page_files(const struct page *p);	/* some are still to come */
bool page_rushed(const struct page *p);	/* style sheets are on their way */
/* history.pushState() */
void page_push(struct page *p, const char *url, const char *state,
    bool replace);

#endif
