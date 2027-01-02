/* SPDX-License-Identifier: 0BSD */
/* A page's scripts: the engine from js.h, with the document for them to see */
#ifndef WORLD_H
#define WORLD_H

#include "page.h"

struct world;

/* The page's document has to be there. */
struct world *world_new(struct page *p);
void world_free(struct world *w);
void world_warm(void);		/* before files are out of reach */
/* All scripts are run from main() or what it calls. */
void world_base(const void *base);
/* Run what's due. True if something was run */
bool world_work(struct world *w, int64_t now);
int64_t world_when(const struct world *w);	/* what's due next, or 0 */
bool world_loading(const struct world *w);	/* scripts are to come */
bool world_asks(const struct world *w);		/* fetch() has begun */
/* Why the scripts were stopped, or NULL */
/* Tidy up, as there's time; or ask if that's worth it. */
bool world_rest(struct world *w, bool ask);
const char *world_dead(const struct world *w);

/* Something happens to an element, or with NULL to the window. False if a
 * script said that what usually follows shouldn't. */
struct happening {
	const char *type;
	struct node *at, *other;
	float x, y;			/* in the window, in real pixels */
	int button, buttons, clicks;
	unsigned mods;
	const char *key;
	int code;
	float by_x, by_y;
};
bool world_event(struct world *w, const struct happening *h);
/* The history went to a place that the same page had made. */
void world_popped(struct world *w, const char *state, const char *was);
void world_entry(struct world *w, struct entry *e);
/* What another tab of this site has kept, or what was there before. NULL as in
 * about.keep. News: scripts have to hear of it. */
void world_kept(struct page *p, bool session, const char *key,
    const char *value, bool news);
void world_picture(struct world *w, struct node *n, bool failed);
/* The answer; or a part of it, if there's more to come */
void world_fetched(struct request *r, bool more);
/* What blob:... is, as data:..., or NULL */
const char *world_blob(const struct world *w, const char *url);
void world_colors(struct world *w);	/* light or dark, or the size */
/* javascript:... */
void world_say(struct world *w, const char *text);

extern bool world_talks;		/* print what scripts log */

#endif
