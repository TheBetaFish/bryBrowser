/* SPDX-License-Identifier: 0BSD */
/* The browser's window: what its parts share. main.c has the most of it, strip.c
 * the tabs on top, offer.c what the address bar suggests, and panel.c the small
 * things that lie over the page. */
#ifndef UI_H
#define UI_H

#include <bde.h>

#include "edit.h"
#include "font.h"
#include "page.h"
#include "picture.h"
#include "tab.h"

enum {
	TABS_H = 36, BAR_H = 40, FIND_H = 38, NOTE_H = 28,
	SCROLL_W = PAGE_BAR, BLINK = 530,
};

/* What the mouse can be over */
enum hot {
	HOT_NONE, HOT_BACK, HOT_NEXT, HOT_RELOAD, HOT_HOME, HOT_FIELD, HOT_STAR,
	HOT_ZOOM, HOT_LOCK, HOT_DOWNS, HOT_MENU, HOT_PLUS, HOT_STRIP,
	HOT_FIND_FIELD,
	HOT_FIND_UP, HOT_FIND_DOWN, HOT_FIND_SHUT, HOT_SCROLL, HOT_PAGE,
	HOT_NOTE, HOT_TOAST,
	/* Each of these is the first of many. */
	HOT_CARD = 500, HOT_OFFER = 600, HOT_PANEL = 700,
	HOT_TAB = 2000, HOT_SHUT = 3000, HOT_SOUND = 4000,
};

enum command {
	CMD_NONE, CMD_BACK, CMD_NEXT, CMD_RELOAD, CMD_NEW_TAB, CMD_SHUT_TAB,
	CMD_REOPEN, CMD_FIND, CMD_BIGGER, CMD_SMALLER, CMD_NORMAL, CMD_SOURCE,
	CMD_SAVE, CMD_MARK, CMD_HOME, CMD_HISTORY, CMD_SITES, CMD_HELP,
	CMD_QUIT, CMD_LINK_TAB, CMD_LINK_PRIVATE, CMD_LINK_COPY, CMD_LINK_SAVE,
	CMD_PIC_TAB, CMD_PIC_SAVE, CMD_COPY, CMD_PASTE, CMD_PASTE_GO, CMD_CUT,
	CMD_ALL, CMD_SEARCH, CMD_COMPAT, CMD_PRIVATE, CMD_ADS, CMD_PASSWORDS,
	CMD_FILL, CMD_PRINT, CMD_DOWNS, CMD_SETTINGS,
	/* About a tab that the mouse was over */
	CMD_TAB_NEW, CMD_TAB_RELOAD, CMD_TAB_TWICE, CMD_TAB_HUSH, CMD_TAB_SHUT,
	CMD_TAB_OTHERS, CMD_TAB_RIGHT,
	CMD_PAST = 500,		/* go to this place in the tab's past */
	/* From here on they're about the page that the menu was for. */
	CMD_MORE = 999,
	CMD_OPTION = 1000,		/* and those of the page's <select> */
};

extern struct ui {
	struct bde *b;
	struct bde_window *win;
	struct bde_look look;
	int w, h;
	struct edit bar, find;
	bool in_bar, in_find, find_open;
	bool focused;			/* the window is in use */
	int hot;
	int64_t hot_since;
	bool in_field, scrolling;	/* the button went down there */
	bool in_page;			/* or in the page */
	bool in_strip;			/* or on a tab */
	bool inside;			/* the page knows where the mouse is */
	float grab;
	bool draw, whole;		/* all of it, and that was asked for */
	bool top;			/* only the tabs and the bar */
	int64_t blink;			/* when it was last typed */
	int menu_tab;			/* the page that a menu is about */
	int menu_strip;			/* or the tab on top */
	char *menu_link, *menu_pic;
	char *last_name, *last_origin;	/* typed on a page before the one for
					 * the password */
	bool paste_go;			/* what's pasted is where to go */
	int rise;			/* what's being drawn is still so much
					 * lower than where it will be */
	bool quit;
} ui;

struct area {
	int x, y, w, h;
};

extern const struct style bar_style, small_style, bold_style;

struct tab *tab(void);			/* the one that's shown */
void notice(const char *text);
struct bde_image *bde(struct image *im);
/* Text that ends in dots if it's too long */
void label(struct image *im, int x, int y, int w, const char *s,
    const struct style *st, uint32_t color);
void icon(struct image *im, int x, int y, int size, const char *path,
    uint32_t color);
/* The same, larger and turned around its middle */
void icon_turned(struct image *im, int x, int y, int size, const char *path,
    uint32_t color, float by, float turn);
int corner(int r);		/* no rounder than what's on the desktop */
struct area view(void);		/* where the page is */
struct area field(void);	/* where the address field is */
void tabs_show(int i);
void command(int c);
/* The small picture of a site, 16 wide. False if there's none */
bool site_icon(struct image *im, const uint32_t *px, int x, int y);
/* An address without what goes without saying */
const char *strip_scheme(const char *url);
/* A box that lies over the page */
void box(struct image *im, struct area a);
void tab_visit(const char *url);	/* in the tab that's shown */

/* ---- ease.c: what comes and goes ---- */
/* These are for the places that the mouse can be over (enum hot), and: */
enum {
	EASE_TOP = 10000,		/* in the bar */
	EASE_BUSY = EASE_TOP, EASE_FIELD, EASE_STAR, EASE_DOWNS, EASE_TURN,
	EASE_PRESS = EASE_TOP + 100,	/* and the button */
	EASE_OVER = 20000,
	EASE_FIND = EASE_OVER, EASE_SWITCH,
	EASE_LAY = EASE_OVER + 100,
	EASE_TAB = 1 << 20,		/* four for each tab */
};
/* How much of it is there, from 0 to 1, and it goes on to be on or off. The
 * way there takes so many milliseconds. */
float ease(int id, bool on, int ms);
void ease_set(int id, bool on);		/* at once */
void ease_start(int id, int ms);	/* up and down again, once: */
float ease_wave(int id);
bool ease_goes(int id);			/* it isn't there yet */
int64_t ease_work(int64_t now);		/* like strip_work() */
uint32_t fade(uint32_t color, float part);	/* less of it */
uint32_t mix(uint32_t a, uint32_t b, float part);

enum lay_id { LAY_OVER, LAY_CARD, LAY_OFFER, LAY_PANEL, LAY_TIP, LAYS };
/* Draw something that lies over the page, as far as it's there. It comes from
 * so far below. What paints it adds ui.rise to where it is. */
void lay(struct image *im, enum lay_id id, bool shown, struct area a, int rise,
    void (*paint)(struct image *im));
bool lay_any(void);

/* ---- strip.c: the tabs ---- */
void strip_draw(struct image *im);
int strip_hot(int x, int y);
/* Moves what moves there. Returns when it has to be done again, or 0. */
int64_t strip_work(int64_t now);
void strip_press(const struct bde_event *e, int hot);
void strip_move(int x);
void strip_release(void);
void strip_leave(void);			/* the mouse isn't there any more */
void strip_menu(int i);
bool strip_command(int c);		/* false if it isn't about that */
void strip_shut(int i);			/* by the mouse: the others don't move
					 * away from under it */

/* ---- offer.c: what the address bar suggests ---- */
void offer_look(bool more);	/* the user has typed, more: at the end */
void offer_shut(void);
bool offer_open(void);
void offer_draw(struct image *im);
int offer_hot(int x, int y);
bool offer_key(const struct bde_event *e);	/* true if it was for this */
/* Go where that one leads. -1: the one that was picked with the keys. False if
 * there's none */
bool offer_take(int i, bool other);

/* ---- panel.c: downloads, what there is to say about a site, short news and the
 * names of buttons ---- */
enum panel { PANEL_NONE, PANEL_DOWNS, PANEL_SITE };
void toast(const char *text);
bool panel_over(void);		/* something lies over the page */
void panel_draw(struct image *im);
int panel_hot(int x, int y);	/* HOT_NONE if it isn't on one */
void panel_press(int hot);
void panel_show(enum panel which);
enum panel panel_shown(void);
int64_t panel_work(int64_t now);

#endif
