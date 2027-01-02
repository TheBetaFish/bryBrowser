/* SPDX-License-Identifier: 0BSD */
/* What the window and the pages say to each other. Each page has a process of
 * its own (cell.h), and this is all that it can do with the rest of the
 * world. The window must not believe anything that comes from a page. */
#ifndef WIRE_H
#define WIRE_H

#include "base.h"

/* For FROM_REEL, at most: parts with something on top, and those where the
 * wheel is for the page */
enum { REEL_PARTS = 8, REEL_KEEPS = 64 };

/* From the window to a page */
enum {
	TO_LOOK = 1,		/* dark, accent, scripts, talks, compat,
				 * without ads, jumps when it's scrolled */
	TO_SIZE,		/* w, h, zoom, width of a scroll bar */
	TO_ROOM,		/* bytes for each of two pictures; and a file */
	TO_FREE,		/* this picture can be drawn on again */
	TO_SHOW,		/* one of SHOW_... */
	TO_KIN,			/* who it is, and what's around it: before the
				 * document. See kin_tell() */
	TO_PAGE,		/* the document; see page_give() */
	TO_POP,			/* url, state, x, y, npast */
	TO_PAST,		/* npast */
	TO_STORE,		/* session, news, key, value */
	TO_BEEN,		/* url... */
	TO_GOT,			/* what was asked for; see answer() */
	TO_MORE,		/* id, the end, what went wrong, bytes */
	TO_KEY,			/* up, key, plain, mods, repeats */
	TO_MOUSE,		/* what, x, y, button, clicks, mods, wheel */
	TO_PASTE,		/* text */
	TO_FOCUS,		/* the window has it, the page has it */
	TO_DO,			/* a command, or an option's number */
	TO_FIND,		/* text, scroll there */
	TO_NEXT,		/* by: the next one that was found */
	TO_SCROLL,		/* y; and the window did it already */
	TO_GLIDE,		/* y: it was on its way there, but has to leave
				 * that to the page now */
	TO_STOP,
	TO_STAY,		/* nothing came of where it wanted to go */
	TO_FONTS,		/* the names of those that are installed */
	TO_FONT,		/* id, size, which one in there, and a file if
				 * there is one: for FROM_FONT */
	TO_ANSWER,		/* text or NULL: of FROM_SAY, FROM_COOKIES and
				 * FROM_LOOK; or bytes of FROM_ZONE */
	TO_PING,
	TO_DUMP,		/* what, w, h, after, now */
	TO_LOADED,		/* id, blocked: all is there of what's inside,
				 * or it was an ad and won't come */
	TO_FAILED,		/* id, text: of a worker */
	TO_IN,			/* id: the user is in that frame now */
	TO_POSTED,		/* who, id, origin, ports, what it is */
	TO_PORT,		/* its name, ports, what it is */
	TO_CAST,		/* the channel's name, what it is */
	TO_GONE,		/* who, id: that window isn't there any more */
	TO_SOCK,		/* id, one of SOCK_..., bytes, code, clean */
	TO_KEPT,		/* id, one of KEPT_..., a number, a list of
				 * (there, bytes): see vault.h */
	TO_LOGIN,		/* name, password: the user has picked it */
	TO_PRINT,		/* width, height, backgrounds */
	TO_SOUND,		/* and a file: struct voices */
};

/* From a page to the window */
enum {
	FROM_FRAME = 100,	/* which, w, h, what's new in it */
	FROM_REEL,		/* more than can be seen: see reel_tell() */
	FROM_GLIDE,		/* by: scroll it, as a key was pressed */
	FROM_STATE,		/* see state_tell() */
	FROM_MOVED,		/* url, state, replace, pushed, x, y */
	FROM_GO,		/* url, has a body, body, type, replace, where, id,
				 * show, refresh */
	FROM_STEP,		/* by */
	FROM_RELOAD,
	FROM_SHUT,
	FROM_WANT,		/* a file */
	FROM_FETCH,		/* for a script */
	FROM_UNWANT,		/* id */
	FROM_TAKEN,		/* id, bytes of it that were used */
	FROM_COOKIES,
	FROM_LOOK,		/* who, id, name: a frame in that window; see
				 * kin_look() */
	FROM_ZONE,		/* the name of a time zone, for its file */
	FROM_COOKIE,		/* line */
	FROM_STORE,		/* session, key, value */
	FROM_SAY,		/* kind, text, with */
	FROM_COPY,		/* text */
	FROM_SEARCH,		/* text */
	FROM_MENU,		/* text, selected, link, picture */
	FROM_OPTIONS,		/* from, more, (label, off, checked)... */
	FROM_OVER,		/* link, words */
	FROM_NOTICE,		/* which, text */
	FROM_PONG,
	FROM_OPEN,		/* it couldn't be locked in */
	FROM_DUMP,		/* last, w, h, bytes */
	FROM_LOADED,		/* all is there */
	FROM_INNER,		/* a frame or worker: see kin_inner() */
	FROM_DROP,		/* id: it's not wanted any more */
	FROM_PLACES,		/* are they on the page, and not in the window;
				 * where frames are, before FROM_FRAME: (id, x,
				 * y, w, h, the part that's seen, color, mouse,
				 * zoom * 10000) for each one */
	FROM_FAILED,		/* text: a worker's script went wrong */
	FROM_WHEEL,		/* by, mods: there's nothing to scroll */
	FROM_POST,		/* who, id, for which origin, ports, what */
	FROM_PORT_AT,		/* name: that one is here */
	FROM_PORT,		/* name, ports, what: for that one */
	FROM_CAST,		/* the channel's name, what it is */
	FROM_CLOSE,		/* who, id: that window */
	FROM_SOCK,		/* id, one of LIVE_..., and what it needs */
	FROM_KEEP,		/* for IndexedDB: see vault.h */
	FROM_FONT,		/* id, what: see fonts.h */
	FROM_LOGIN,		/* name, password or NULL: that was sent */
	FROM_LOGINS,		/* the user could sign in here */
	FROM_ICON,		/* 32x32 pixels: the site's small picture */
	FROM_PAPER,		/* print() */
	FROM_PRINT,		/* pages, bytes of a PDF file; none: the end */
	FROM_SOUND,		/* there's some to play: it wants TO_SOUND, or
				 * has it already */
};

/* For TO_SHOW. Awake: it isn't seen, but has things to do. */
enum { SHOW_NOT, SHOW_IT, SHOW_AWAKE };

/* Another window, as a page knows it: what's inside of it and what it opened,
 * by its own numbers; what it's inside of; and others, by the window's. */
enum who { WHO_INNER, WHO_UP, WHO_TOP, WHO_OPENED, WHO_OPENER, WHO_OTHER };

/* For FROM_GO. The last three have a number: of a frame, or of a window that
 * a script opened or opens now. */
enum { GO_HERE, GO_TAB, GO_UP, GO_TOP, GO_INNER, GO_OPENED, GO_OPEN };

/* What a page is, in FROM_INNER and TO_KIN */
enum { KIN_TAB, KIN_FRAME, KIN_WORKER, KIN_MODULE };

/* What a frame may not: from its sandbox="..." */
enum { BOX_ORIGIN = 1, BOX_SCRIPTS = 2, BOX_FORMS = 4, BOX_OPEN = 8, BOX_TOP =
    16, BOX_SAY = 32, BOX_ALL = 63 };

/* For FROM_SOCK: url, kinds; text; bytes; code, why; nothing */
enum { LIVE_OPEN, LIVE_TEXT, LIVE_BYTES, LIVE_END, LIVE_DROP };

enum { NOTICE_FORM, NOTICE_FILES, NOTICE_LINK, NOTICE_DEAD };

/* ---- Numbers and texts, for messages and for files ---- */
void put_int(struct buf *b, int64_t v);
void put_real(struct buf *b, double v);
void put_bytes(struct buf *b, const void *p, size_t n);
void put_text(struct buf *b, const char *s);		/* or NULL */

struct reader {
	const uint8_t *p, *end;
	bool bad;		/* there wasn't what there should be */
};
int64_t get_int(struct reader *r);
/* Within these, or else it's bad */
int get_num(struct reader *r, int least, int most);
double get_real(struct reader *r);			/* never NaN */
const char *get_bytes(struct reader *r, size_t *n);
const char *get_text(struct reader *r);			/* or NULL */
const char *get_line(struct reader *r);			/* "" for NULL */

/* ---- Messages ---- */
struct msg {
	struct msg *next;
	int what;
	struct reader r;
};

struct wire {
	int fd;
	struct buf in, out;
	size_t taken;			/* of in */
	size_t sent;			/* of out */
	size_t begun;
	struct { size_t at; int fd; } give[4];
	int ngive;
	int got[4], ngot;		/* files that came */
	bool dead;
};

struct buf *wire_begin(struct wire *w, int what);	/* put it in there */
void wire_end(struct wire *w);
void wire_say(struct wire *w, int what);		/* only that */
/* Goes along with the message that has begun, which closes it then */
void wire_give(struct wire *w, int fd);
/* Send what the other side takes; or all of it, however long it takes. */
void wire_flush(struct wire *w, bool wait);
bool wire_waits(const struct wire *w);		/* there's more to send */
void wire_read(struct wire *w, bool wait);
struct msg *wire_next(struct wire *w);		/* free() it; or NULL */
int wire_file(struct wire *w);			/* one that came, or -1 */
int wire_file_from(struct wire *w, int i);	/* not the first, but that one */
void wire_close(struct wire *w);

#endif
