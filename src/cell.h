/* SPDX-License-Identifier: 0BSD */
/* Processes for pages, that can do nothing but calculate and talk with the
 * window. A page that finds a hole in the browser is still locked in: it has no
 * files, no network, no other programs, and knows no other site's secrets.
 *
 * They're made by the nursery, a process that's split off before the window
 * knows any secrets: a child knows all that its parent did. */
#ifndef CELL_H
#define CELL_H

#include <stdbool.h>
#include <stddef.h>

/* First of all, before there are threads, files or secrets. In each new cell,
 * it calls that. */
void cell_nursery(void (*run)(int fd), void (*warm)(void));
/* Another cell: what to talk with it on, or -1. The number is for cell_end. */
int cell_new(int *id);
void cell_end(int id);
/* What it does now, or did when it ended by itself, in words for people, or
 * NULL. Before cell_end. */
char *cell_why(int id);
/* Called in the cell when it has all that it needs. False if this system can't
 * do that. */
bool cell_lock(int wire);

/* Memory that both can see, as a file. The cell can't make it smaller, which
 * would end the window. */
int cell_share(size_t n);

#endif
