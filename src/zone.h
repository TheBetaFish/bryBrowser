/* SPDX-License-Identifier: 0BSD */
/* What the clocks show in other places */
#ifndef ZONE_H
#define ZONE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct zone;
/* By its name, like Asia/Tokyo or +05:30; NULL if there's none like that */
const struct zone *zone_get(const char *name);
const char *zone_name(const struct zone *z);
/* How much later the clock is than UTC, in seconds. With abbr: what it's called
 * then, like CET. It stays there until the next call. */
int zone_offset(const struct zone *z, int64_t t, const char **abbr);

/* The system's file about it, or NULL. The caller frees it. */
char *zone_file(const char *name, size_t *n);
/* Where to get those: pages can't open files, and ask the window for them. */
extern char *(*zone_read)(const char *name, size_t *n);

#endif
