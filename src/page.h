/* SPDX-License-Identifier: 0BSD */
/* A page: getting it and all that belongs to it, and keeping it laid out */
#ifndef PAGE_H
#define PAGE_H

#include "edit.h"
#include "letters.h"
#include "net.h"
#include "paint.h"
#include "picture.h"
#include "policy.h"
#include "seen.h"
#include "motion.h"

/* A picture, a style sheet or a font. It's kept for a while after it was used. */
struct entry {
	char *url;
	struct picture *pic;
	char *text;		/* of a style sheet */
	size_t len;
	char *base;		/* where the sheet came from in the end */
	struct typeface *font;
	int what;		/* WHAT_CSS and so on */
	bool loading, failed;
	bool given_up;		/* it can still come, but who knows */
	int uses;
	int64_t when;
	size_t size;
	struct entry *next;
};

enum { PAGE_BAR = 12 };		/* the scroll bar of a tall page */
enum { WHAT_PAGE, WHAT_CSS, WHAT_PICTURE, WHAT_FONT, WHAT_ASK = 50,
    WHAT_SAVE = 99 };

struct slot {			/* a place where a style sheet goes */
	struct entry *entry;	/* or NULL for a <style> */
	struct sheet *sheet;
	char *media, *layer;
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

/* What a script asked for, done when none is running */
struct wish {
	struct wish *next;
	enum { WISH_GO, WISH_TAB, WISH_FORM, WISH_STEP, WISH_RELOAD,
	    WISH_SHUT, WISH_USE, WISH_PRINT } what;
	char *url, *body, *type;
	size_t len;
	int by;
	bool replace;
	bool refresh;		/* <meta http-equiv=refresh> */
	struct node *node, *button;
};
enum { STORE_MOST = 5 * 1024 * 1024 };
struct store {			/* localStorage and sessionStorage */
	struct store *next;
	char *key, *value;
};

/* A place in the document: a byte of a text, or a number among what's in an
 * element */
struct where {
	struct node *node;
	size_t at;
};

struct broken {			/* against the site's policy: for scripts */
	struct broken *next;
	struct node *node;	/* or NULL */
	char *rule, *blocked, *policy, *sample;
	bool only_told;
};

struct page {
	int npast;		/* how many places its tab can go to */
	char *state;		/* from history.pushState(), or NULL */

	struct doc *doc;
	char *text;		/* that the document is made of */
	char *url, *title;
	bool plain;
	struct slot *slot;
	int nslots;
	struct entry **used;
	int nused, used_room;
	struct kept *styles;
	struct typecase *letters;
	struct sheet *own_faces;	/* fonts that scripts brought */
	struct layout *layout;
	struct surround around;
	bool need_style, need_layout, need_draw;
	bool anew;		/* need_layout is for all of it */
	bool need_all;		/* styles for all, not only what's marked */
	bool in_script;		/* one runs now */
	bool in_time;		/* it has seen what moves */
	int64_t moved;		/* when that was */
	bool need_svg;		/* some <svg> has no colors yet */
	struct node **svgs;	/* all that had a picture of their own; some
				 * have gone since then, and have no style */
	int nsvgs;
	bool shown;		/* it was laid out before */
	bool dark;
	bool scripts;		/* it's empty without JavaScript */
	struct world *world;	/* its scripts, or NULL */
	bool world_on;		/* there are some */
	char *rules;		/* what the server said of it, or NULL */
	struct policy *policy;	/* what it may load and run */
	struct broken *broken;
	uint32_t broken_at[64];	/* what has been told already */
	int nbroken;
	bool soon;		/* the change shouldn't wait */
	bool stale;		/* the layout's styles aren't there any more */
	bool resized, lit;	/* scripts have to hear of it */
	bool told;		/* that the scripts were stopped */
	struct motions *moves;		/* or NULL */
	int cost;		/* ms, the last time */
	int64_t rest;		/* until then, not even what's wanted soon */
	bool laid;		/* things may be elsewhere: for scripts */
	bool scrolled;		/* and they weren't told yet */
	struct node *scrolled_in;
	struct waiting *waits;
	int nwaits, waits_room;
	struct wish *wish;	/* where a script wants to go */
	struct store *session, *local;	/* sessionStorage, localStorage */
	int doc_id;		/* goes up with each new document */
	int64_t since, later;	/* when it came; when to lay it out */
	int64_t refresh_at;
	char *refresh_url;
	int refreshed;

	float zoom, w, h, x, y;	/* the window's part, and where it's at */
	struct seen *seen;	/* what the last picture was made of */
	struct node **wheel;	/* these: */
	int nwheel;
	bool wheels, wheels_all;	/* a script wants to know of the wheel,
					 * somewhere or everywhere, before
					 * anything's scrolled */
	struct seen *seen_top;	/* and what was on top of it */
	int below_y;		/* what was below that */
	unsigned below_id;
	float wide, bar;	/* that and the scroll bar; how wide that is */
	bool barred;		/* there is one now */
	char *want;		/* the #part to go to */
	char *icon;		/* the address of the site's small picture */
	struct inner *inner;	/* frames and workers */
	int last_inner;
	char *script;		/* a worker's: its address or text */
	size_t script_len;
	bool script_there;	/* it's the text */
	struct node *focus, *hover, *pressed;
	struct spot sel_a, sel_b;	/* where it began and where it is */
	bool selected;
	struct where sel[2];	/* the same in the document: see choose.h */
	bool chosen;		/* that's what counts */
	bool chose;		/* and scripts weren't told yet */
	bool cursor_moved;
	struct range *found;	/* what's searched for */
	int nfound, found_at;
	int64_t next;		/* when a picture moves */
	struct effect_kept *effects;	/* each <filter> that's used */
	uint32_t effects_at;	/* goes up when one changes */
	bool lines;		/* what goes along with scrolling has to */
	int64_t rests;		/* it says that it isn't scrolled any more, */
	struct node *rests_at;	/* then, and where (NULL: the page) */
	struct going {		/* what's being scrolled gently */
		bool on;
		struct node *n;		/* or NULL: the page */
		float to_x, to_y, at_x, at_y;
		int64_t then;
	} going;
};

struct wire;
struct kin {			/* what it is: see TO_KIN */
	int kind;			/* KIN_... */
	unsigned box;			/* what it may not: BOX_... */
	bool up_is_top, bare, opener;
	char *origin, *from, *base, *name;	/* as in struct tab */
	char *parent;			/* the origin of what's around it */
};

struct about {			/* what's around the page */
	bool dark;
	uint32_t accent;
	bool no_scripts;		/* the user doesn't want any */
	bool compat;			/* it's to be like Firefox */
	bool no_ads;
	bool jumps;		/* it scrolls at once */
	bool print;			/* the page is made ready for paper */
	/* It needs a file. The request belongs to that one then. */
	void (*want)(struct request *r);
	void (*unwant)(struct request *r);
	/* Bytes that came of it were used. */
	void (*taken)(struct request *r, size_t n);
	/* alert(), confirm() and prompt(): what was typed, or NULL */
	char *(*ask)(int kind, const char *text, const char *with);
	void (*copy)(const char *text);
	/* The page has scripts, and they did or want something. */
	void (*wish)(struct page *p, struct wish *w);
	void (*moved)(struct page *p, bool replace);	/* its address did */
	char *(*cookies)(void);
	/* A frame in another window: see kin_look() */
	char *(*look)(int who, int id, const char *name);
	void (*cookie)(const char *line);
	struct request *(*load)(const char *url);	/* and wait for it */
	struct kin kin;
	struct wire *to;		/* the window */
	bool whole;			/* all of the page is wanted, not only
					 * what can be seen */
	/* Something is kept, or not any more; or with NULL nothing is. */
	void (*keep)(bool session, const char *key, const char *value);
};
extern struct about about;

struct page *page_new(void);
void page_free(struct page *p);
/* This came, and becomes the page. Once for each struct page */
void page_open(struct page *p, struct request *r);
bool page_jump(struct page *p, const char *url);	/* to a #part of it */
void page_pop(struct page *p, const char *url, const char *state, float x,
    float y);
void page_stop(struct page *p);
bool page_busy(const struct page *p);
/* Something came from the network. */
void page_got(struct request *r, struct page *p, bool more);
/* Pictures that other threads are done with. media_wake() is told of them. */
void page_unpacked(struct page *p);
/* Style and lay out what changed. True if it has to be drawn. */
void page_moves(struct page *p, int64_t now);
/* Make the layout's items, if it isn't done yet: what's drawn, how far things
 * can be scrolled, and where sticky ones are */
void page_items(const struct page *p);
void page_sticks(const struct page *p, const struct node *n);
bool page_ready(struct page *p, int64_t now);
int64_t page_when(const struct page *p);	/* the next thing to do, or 0 */
void page_size(struct page *p, float w, float h, float zoom);
void page_scroll(struct page *p, float x, float y);	/* to there */
void page_to(struct page *p, const char *frag);
/* Where frames are seen, if places isn't NULL */
/* With "at": only what's different from "was", see seen.h. False if nothing
 * is. Then that says which part is. */
/* Or in two layers, for the window to scroll: the page itself, and what stays
 * where it is on top of it. Only if page_reels() */
struct reeled {
	struct reel *to;
	const struct reel *was;		/* the last one, or NULL */
	int y0, y1;			/* rows that are wanted, at most */
	int high;			/* of the window */
	struct image *top;
	const struct image *top_was;
	/* Out: is anything different, and where; where there's anything on
	 * top */
	bool page, over;
	int at[4], top_at[4];
	int where[SEEN_RECTS][4], nwhere;
};
bool page_reels(struct page *p);
void page_draw_reel(struct page *p, struct reeled *o, bool cursor, bool focused,
    struct places *places);
bool page_draw(struct page *p, struct image *im, bool cursor, bool focused,
    struct places *places, const struct image *was, int *at);
struct sight page_sight(struct page *p);
bool page_edits(const struct page *p);	/* the focus is on what's edited */
void page_find(struct page *p, const char *what);
void page_found(struct page *p, int by);	/* the next one */
void page_show(struct page *p, const struct node *n);
/* In scroll.c: to there, 's'moothly or 'i'nstantly, or 0: as its style says.
 * n is NULL for the page itself. */
void page_go(struct page *p, struct node *n, float x, float y, char how);
int64_t page_goes(struct page *p, int64_t now);	/* the next step */
/* Scroll everything around it so that it can be seen: 's'tart, 'c'enter, 'e'nd,
 * 'n'earest, or 'i'f it can't be seen now */
void page_bring(struct page *p, struct node *n, char down, char across,
    char how);
float page_share(struct page *p, const struct node *n, struct span line,
    struct span from, struct span to);	/* see motion.h */
/* Where scrolling should stop, with the page's snap points */
/* Is it that the user can't scroll the page now? */
bool page_locked(const struct page *p);
/* Where the wheel isn't for the window to scroll the page with, but has to be
 * told first: as left, top, right, bottom on the page, or in the window for
 * what stays. Returns how many, or -1 for everywhere. */
bool page_keeps_none(const struct page *p);	/* keys are for the window */
int page_keeps(struct page *p, struct wheeled *to);
float page_snap(const struct page *p, const struct node *in, bool aside,
    float from, float to);
/* Send a form. False if there's nothing to send it to */
bool page_send(struct page *p, struct node *form, struct node *button,
    char **url, char **body, size_t *len, char **type);
char *page_link(const struct page *p, const struct node *n);	/* or NULL */
const char *page_title(const struct page *p);
bool page_was(const char *url);			/* visited */
void page_visited(const char *url);
/* Can a page there load this, or have a link to it? */
bool page_allowed(const char *from, const char *to);
/* Can it lead there, if the user clicks on that? */
bool page_leads(const char *from, const char *to);
/* The address of whose rights it has: mostly its own */
const char *page_from(const struct page *p);
/* Put the focus there, or nowhere, and tell the scripts. */
void page_focus(struct page *p, struct node *n);
/* The mouse is over this one; it's pressed, or not. For :hover and :active */
void page_over(struct page *p, struct node *n);
/* The site's small picture, when it's there: w by w pixels, or NULL. It's only
 * loaded if this is called. Done: there's nothing to wait for. */
const uint32_t *page_icon(struct page *p, int w, bool *done);
void page_press(struct page *p, struct node *n);
/* Do what scripts asked for. */
void page_wishes(struct page *p);
struct wish *page_wish(struct page *p, int what, const char *url);

/* ---- For the page's scripts ---- */
bool page_may(const struct page *p, const char *url);
/* Does the site's policy let it? If not, scripts hear of it. n is the element
 * that's for, or NULL; its nonce needn't be given. */
bool page_lets(struct page *p, struct node *n, struct deed w);
struct broken *page_broken(struct page *p);	/* the next to tell, or NULL */
void broken_free(struct broken *b);
const char *page_nonce(struct page *p, struct node *n);
/* The address of a link in it, over https: if the policy wants that */
char *page_join(const struct page *p, const char *link);
/* A file with text that belongs to the page */
struct entry *page_text(struct page *p, const char *url);
/* Style it now, and lay it out, too. */
void page_flush(struct page *p, bool layout);
void page_layout(struct page *p, struct node *n);
const struct style *page_style(struct page *p, struct node *n);
bool page_where(const struct page *p, const struct node *n, float *x,
    float *y);				/* in the window */
void page_scroll_in(struct page *p, struct node *n, float x, float y);
/* Open or close a <details>: of those with the same name only one is open. */
void page_details(struct page *p, struct node *n, bool open);
void page_attr(struct page *p, struct node *n, const char *name,
    const char *was);			/* an attribute is different */
void page_source(struct page *p, struct node *n);
void page_nodes(struct page *p, struct node *in);	/* new from HTML */
void page_sheet(struct page *p, struct node *n);	/* <style>, <link> */
void page_sheet_text(struct page *p, struct node *n, const char *text);
const char *page_sheet_said(const struct page *p, const struct node *n);
void page_faces(struct page *p, const char *css);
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
