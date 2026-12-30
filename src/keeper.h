/* SPDX-License-Identifier: 0BSD */
/* What the browser may still do with files. On bryairBSD apps run as root, which
 * is no user to read strangers' pages with. So a small helper is left behind
 * that only looks after a few files of its own and writes downloads, and the
 * browser itself becomes nobody. */
#ifndef KEEPER_H
#define KEEPER_H

#include "base.h"

/* Before there are threads. False if the browser runs already: that one was
 * told to open the address, with what's in the file if it's one. A private one
 * is on its own: it can read the bookmarks and settings, and write nothing but
 * downloads. */
bool keeper_start(const char *url, const void *data, size_t n, bool private);
/* Another window, a private one. It finds the address in this variable. */
#define KEEPER_URL "BRYBROWSER_OPEN"
void keeper_private(const char *url);
/* Stop being root. */
void keeper_nobody(void);

/* The browser's files: bookmarks, cookies, history, tabs, settings, sites, data,
 * passwords, and "site-" or "data-" with 32 digits of 0-9a-f. The caller frees
 * what was read; NULL if there's no such file. */
char *keeper_read(const char *name, size_t *n);
bool keeper_write(const char *name, const void *data, size_t n);
/* The same without waiting for how it went */
void keeper_note(const char *name, const void *data, size_t n);
/* Write more at the end of one that's there */
void keeper_add(const char *name, const void *data, size_t n);
void keeper_remove(const char *name);

/* Another start of the browser: can be read when there was one */
int keeper_fd(void);
bool keeper_visit(char **url, struct buf *data);

/* Write a new file in ~/Downloads. Returns the name that it got, or NULL and
 * errno. The caller frees it. */
/* The first of these is only true if there's something that can print. */
bool keeper_prints(void);
bool keeper_print(const char *title, const void *data, size_t n);
char *keeper_download(const char *name, const void *data, size_t n);
/* A name that can't do any harm: no folders, no dots in front */
char *keeper_name(const char *name);

/* What's only there to be quicker, in ~/.cache: another helper has that, which
 * throws away what wasn't used for the longest time. The names are 16 digits,
 * "-" and 32 digits. One thread at a time. */
int keeper_shelf_open(const char *name);	/* to read it, or -1 */
void keeper_shelf_put(const char *name, const void *data, size_t n);
/* All whose names start with this */
void keeper_shelf_forget(const char *start);

#endif
