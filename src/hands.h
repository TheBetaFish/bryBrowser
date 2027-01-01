/* SPDX-License-Identifier: 0BSD */
/* What the window can't do itself any more: open a file, and start the few
 * programs that there are. Two small helpers do that: one can only read files,
 * the other only knows these programs. */
#ifndef HANDS_H
#define HANDS_H

#include "base.h"

/* Before there are threads, and before the window gives up its rights. Will it
 * be nobody, if it's root now? Then files are also read as that. */
void hands_start(bool nobody);

/* Opens a file to read it. With `page`, the file has to be in the folder of that
 * one, or further down. Hidden files aren't opened, nor what isn't really one.
 * If it can't be: -1, and the reason for the user, who frees it. */
int hands_open(const char *path, const char *page, char **why);
/* The speakers: what's written there is played. Or -1. Not on bryairBSD */
int hands_speaker(void);
/* Another window, a private one. It finds the address in this variable. */
#define HANDS_URL "BRYBROWSER_OPEN"
void hands_private(const char *url);
/* The first of these is only true if there's something that can print. */
bool hands_prints(void);
bool hands_print(const char *title, const void *data, size_t n);

/* Is it in the folder of that page, or further down, and not hidden there? */
bool hands_beside(const char *page, const char *path);

#endif
