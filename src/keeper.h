/* SPDX-License-Identifier: 0BSD */
/* What the browser may still do with files. On bryairBSD apps run as root, which
 * is no user to read strangers' pages with. So a small helper is left behind
 * that only writes bookmarks and downloads, and the browser itself becomes
 * nobody. */
#ifndef KEEPER_H
#define KEEPER_H

#include "base.h"

/* Before anything else that matters, and before there are threads. */
void keeper_start(void);
/* The bookmarks as they were at the start. The caller frees it. */
char *keeper_marks(void);
bool keeper_save_marks(const char *text);
/* Write a new file in ~/Downloads. Returns the name that it got, or NULL and
 * errno. The caller frees it. */
char *keeper_download(const char *name, const void *data, size_t n);
/* A name that can't do any harm: no folders, no dots in front */
char *keeper_name(const char *name);

#endif
