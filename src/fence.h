/* SPDX-License-Identifier: 0BSD */
/* What the browser's own processes give up for good. Pages have a stricter lock
 * of their own, in cell.h. */
#ifndef FENCE_H
#define FENCE_H

#include "base.h"

/* The window: it can read what the system has for programs (certificates, time
 * zones, how to find servers) and nothing else, write nothing, and start no
 * other program. Except for files in this folder, if it's not NULL. Before there
 * are threads. Returns false if the system can't do that. */
bool fence_window(const char *folder);
/* The process that pages' processes come from: no files at all */
bool fence_nursery(void);
/* The helper that opens files: it can read all that the user can, and that's it. */
bool fence_reader(void);
/* The one that looks for fonts: it can only read these folders. */
bool fence_fonts(const char *const *folders);
/* A helper that only looks after these folders. NULL ends the list. */
bool fence_folders(const char *const *folders);

#endif
