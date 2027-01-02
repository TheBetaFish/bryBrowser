/* SPDX-License-Identifier: 0BSD */
/* The fonts that are installed on this computer. Neither the window nor pages
 * look through the system's folders: a small helper does that, which can only
 * read those with fonts, and it hands over the files. */
#ifndef FONTS_H
#define FONTS_H

#include "base.h"

/* Before there are threads, and before the window gives up its rights. With
 * nobody, the helper is that. */
void fonts_start(bool nobody);

/* What can be asked, as lines of text. The answers come by themselves:
 *	list			all names that there's something for, as lines
 *	name, NAME, WEIGHT, 1 if it's italic, the page's language
 *	letter, its number in hex, WEIGHT, 1 if italic, the page's language
 *	picture, the same: only one where letters are pictures
 */
void fonts_ask(int ticket, const char *what);
int fonts_fd(void);		/* or -1 */
struct fonts_answer {
	int ticket;
	int fd;			/* the file, or -1 for none. The caller closes
				 * it. */
	int at;			/* which one in there, if it's a collection */
	char *text;		/* and frees this */
};
bool fonts_hear(struct fonts_answer *a);

#endif
