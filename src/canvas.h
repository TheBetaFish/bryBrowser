/* SPDX-License-Identifier: 0BSD */
/* <canvas>: what scripts draw themselves */
#ifndef CANVAS_H
#define CANVAS_H

#include "jsdom.h"

void canvas_install(struct world *w, struct js_obj *to);
/* Its size was set: it's empty again. */
void canvas_attr(struct world *w, struct node *n);
void canvas_free(struct world *w);		/* all of them */

#endif
