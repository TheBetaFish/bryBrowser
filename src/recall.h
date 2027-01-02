/* SPDX-License-Identifier: 0BSD */
/* What the browser remembers from one start to the next */
#ifndef RECALL_H
#define RECALL_H

#include "wire.h"

void recall_load(void);
/* Write what's different, if it's time. Returns when it will be, or 0. */
int64_t recall_save(bool now);
/* The window's tabs, in its own words */
extern void (*recall_tabs)(struct buf *b);
void tabs_changed(void);
char *recall_tabs_were(size_t *n);		/* the caller frees it */

extern struct settings {
	bool letter;			/* paper is that, and not A4 */
	bool backs;			/* backgrounds are printed */
	bool no_scripts;		/* the user doesn't want any */
	bool fresh;			/* don't open the last tabs again */
	bool jumps;			/* pages don't glide when scrolled */
	bool own_letters;		/* not those that are installed */
	bool still;			/* nothing in the window moves softly */
	int search;			/* which of searches */
	float zoom;
	bool private;			/* nothing stays: it's all forgotten
					 * when this window is closed */
} settings;
void settings_changed(void);

/* Who looks for words in the web */
extern const struct search { const char *name, *url; } searches[];
extern const int nsearches;

/* The small pictures of sites, which tabs have: 32x32, premultiplied */
enum { ICON = 32 };
const uint32_t *icon_for(const char *url);	/* or NULL */
void icon_keep(const char *url, const uint8_t *px);
/* Compatibility mode: the browser tells this address's site that it's Firefox.
 * Any thread may ask. */
bool compat_for(const char *url);
void compat_toggle(const char *url);

/* ---- Ads: see ads.h ----
 * Should a page there not get this? For the window's thread. */
bool ads_blocked(const char *page, const char *url);
bool ads_off(const char *page);		/* they are, on that page's site */
void ads_toggle(const char *page);
/* Sites that may show them, and hosts that the user doesn't want. Each _next
 * starts with NULL in *at, and what it returns has to be freed. */
void ads_let_set(const char *site, bool on);
char *ads_let_next(const char **at);
bool ads_more_set(const char *host, bool on);	/* false: it's no host */
char *ads_more_next(const char **at);

/* Origins that passwords shouldn't be saved for: see logins.h */
bool login_never(const char *origin);
void login_never_set(const char *origin, bool on);
char *login_never_next(const char **at);

/* ---- Bookmarks ---- */
struct mark { char *url, *title; };
extern struct mark *marks;
extern int nmarks;
int mark_find(const char *url);			/* or -1 */
/* False and errno if it can't be written down. */
bool mark_toggle(const char *url, const char *title);

/* ---- Where the user was: the last ones at the end ---- */
struct been {
	char *url, *title;
	char *from;		/* the site that had the link, or "" */
	int64_t when;
};
extern struct been *been;
extern int nbeen;
void been_add(const char *url, const char *title, const char *from);
void been_title(const char *url, const char *title);
void been_remove(int i);
void been_forget(void);
/* Those that a page there may know of, for the color of its links: its own
 * site, and where its own links went. */
void been_known(const char *page, struct buf *b);

/* ---- What sites keep: localStorage ---- */
struct kept {
	struct kept *next;
	char *origin, *key, *value;	/* the origin is only for tabs */
};
const struct kept *site_kept(const char *origin);
/* As in about.keep; false if it's too much */
bool site_keep(const char *origin, const char *key, const char *value);
/* Each host that has something here or a cookie, once, in order */
int sites_all(char ***hosts);
/* Those of this host's owner, or of all with NULL; cookies too. */
void sites_forget(const char *host);

#endif
