/* SPDX-License-Identifier: 0BSD */
/* What the window and the pages say to each other. Each page has a process of
 * its own (cell.h), and this is all that it can do with the rest of the
 * world. The window must not believe anything that comes from a page. */
#ifndef WIRE_H
#define WIRE_H

#include "base.h"

/* From the window to a page */
enum {
	TO_LOOK = 1,		/* dark, accent, scripts, talks, compat */
	TO_SIZE,		/* w, h, zoom, width of a scroll bar */
	TO_ROOM,		/* bytes for each of two pictures; and a file */
	TO_FREE,		/* this picture can be drawn on again */
	TO_SHOW,		/* it's seen or not */
	TO_PAGE,		/* the document; see page_give() */
	TO_POP,			/* url, state, x, y, npast */
	TO_PAST,		/* npast */
	TO_STORE,		/* session, news, key, value */
	TO_BEEN,		/* url... */
	TO_GOT,			/* what was asked for */
	TO_KEY,			/* up, key, plain, mods, repeats */
	TO_MOUSE,		/* what, x, y, button, clicks, mods, wheel */
	TO_PASTE,		/* text */
	TO_FOCUS,		/* the window has it, the page has it */
	TO_DO,			/* a command, or an option's number */
	TO_FIND,		/* text, scroll there */
	TO_NEXT,		/* by: the next one that was found */
	TO_SCROLL,		/* y */
	TO_STOP,
	TO_STAY,		/* nothing came of where it wanted to go */
	TO_ANSWER,		/* text or NULL: of FROM_SAY and FROM_COOKIES;
				 * or bytes of FROM_ZONE */
	TO_PING,
	TO_DUMP,		/* what, w, h, after, now */
};

/* From a page to the window */
enum {
	FROM_FRAME = 100,	/* which, w, h */
	FROM_STATE,		/* see state_tell() */
	FROM_MOVED,		/* url, state, replace, pushed, x, y */
	FROM_GO,		/* url, body, type, replace, tab, show */
	FROM_STEP,		/* by */
	FROM_RELOAD,
	FROM_SHUT,
	FROM_WANT,		/* a file */
	FROM_FETCH,		/* for a script */
	FROM_UNWANT,		/* id */
	FROM_COOKIES,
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
};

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
void wire_close(struct wire *w);

#endif
