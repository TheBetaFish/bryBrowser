/* SPDX-License-Identifier: 0BSD */
/* A page on paper: a PDF file */
#ifndef PRINT_H
#define PRINT_H

#include "page.h"

struct paper {
	float w, h;			/* points */
	bool backs;			/* backgrounds, too */
};

/* The page is changed for it, and has to be drawn in no other way until it's
 * back. Files that are only needed now may come in between. */
void print_begin(struct page *p, const struct paper *paper);
/* say gets the file, in parts. How many pages it became */
int print_do(struct page *p, const struct paper *paper,
    void (*say)(const void *data, size_t n));
void print_end(struct page *p);

#endif
