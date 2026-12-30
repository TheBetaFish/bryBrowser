/* SPDX-License-Identifier: 0BSD */
/* What runs in a page's own process: the page, its scripts, and what the mouse
 * and keys do in it. It talks with the window by the messages of wire.h. */
#ifndef VIEW_H
#define VIEW_H

/* Read once what no page can read any more. */
void view_warm(void);
/* Until the window has had enough */
void view_run(int fd);

/* For TO_DO. Those from DO_OPTION on are the options of a <select>. */
enum {
	DO_COPY = 1, DO_CUT, DO_ALL, DO_SEARCH, DO_MORE, DO_LOGIN, DO_LEAVE,
	DO_OPTION = 1000,
};
/* For TO_MOUSE */
enum { MOUSE_MOVE, MOUSE_DOWN, MOUSE_UP, MOUSE_WHEEL, MOUSE_LEAVE };
/* For TO_DUMP */
enum { DUMP_TEXT, DUMP_BOXES, DUMP_VIEW, DUMP_ALL, DUMP_PDF };

#endif
