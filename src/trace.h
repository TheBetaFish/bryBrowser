/* SPDX-License-Identifier: 0BSD */
/* Where a page's process was when it ended by itself, or what it does when it
 * doesn't answer. Nobody can look into it from outside, so it has to say that
 * itself: in a few words, and without anything that could go wrong there. */
#ifndef TRACE_H
#define TRACE_H

#include "base.h"

enum { TRACE_ROOM = 1500 };

/* In the page's process, before it's locked. It says what happened into fd. */
void trace_begin(int fd);
/* What the scripts do, in so much room. It can be called at any time, so it
 * can't even have memory. */
extern void (*trace_script)(char *to, size_t room);

/* In the window, while it can still read the program's own file: the names of
 * its functions. */
void trace_ready(void);
/* What it said, for people. It's from a page, so it can be anything. */
char *trace_text(const char *said, int status);

#endif
