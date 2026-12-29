/* SPDX-License-Identifier: 0BSD */
/* A page: getting it and all that belongs to it, and keeping it laid out */
#ifndef PAGE_H
#define PAGE_H

#include "edit.h"
#include "net.h"
#include "paint.h"
#include "picture.h"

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

enum { WHAT_PAGE, WHAT_CSS, WHAT_PICTURE };

struct slot {			/* a place where a style sheet goes */
	struct entry *entry;	/* or NULL for a <style> */
	struct sheet *sheet;
	char *media;
	int parent;		/* the one that imports it, or -1 */
	int deep;
};

/* What to go back to */
struct past {
	char *url, *title;
	char *text;		/* the page itself, or NULL if it's too old */
	size_t len;
	bool plain;		/* it's only text */
	bool secure, posted;
	float x, y;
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
	int64_t since, later;	/* when it came; when to lay it out */
	int64_t refresh_at;
	char *refresh_url;
	int refreshed;

	struct request *loading;
	char *going;		/* where to, while it's loading */
	int step;		/* 0, or how far back or on it goes */
	bool again;		/* a reload */

	float zoom, w, h, x, y;	/* the window's part, and where it's at */
	char *want;		/* the #part to go to */
	struct node *focus, *hover;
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

#endif
