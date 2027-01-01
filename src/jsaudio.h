/* SPDX-License-Identifier: 0BSD */
/* Web Audio: what connects scripts and graph.h. The classes are in web.js. */
#ifndef JSAUDIO_H
#define JSAUDIO_H

#include "jsdom.h"

void audio_install(struct world *w, struct js_obj *to);
void audio_free(struct world *w);
/* Tell scripts the news. When to do that again, or 0 */
int64_t audio_work(struct world *w);
bool audio_loud(const struct world *w);

/* jsmedia.c has those for it: a voice, or -1 if none is free or it still has
 * to come; and the other end of the pipe for news */
struct voice;
int voice_lend(struct voice **v, _Atomic int64_t **late);
void voice_back(int k);
void voices_wake(void);
int media_wake(void);
/* This element is heard there from now on, or not any more (NULL) */
struct graph;
bool media_ear(struct node *n, struct graph *g, int id);
void media_deaf(const struct graph *g);		/* it goes */

#endif
