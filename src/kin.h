/* SPDX-License-Identifier: 0BSD */
/* What tab.c and kin.c know of each other: frames, workers, connections, and
 * what pages say to one another. The window passes that on, as it's the only
 * one who can't be lied to about who said it. */
#ifndef KIN_H
#define KIN_H

#include "tab.h"

/* kin.c */
const char *kin_rights(const struct tab *t);	/* the address of whose rights
						 * it has */
void kin_origin(struct tab *t);		/* find out origin, within and jar */
void kin_tell(struct tab *t);		/* TO_KIN */
void kin_mark(const struct tab *t, struct request *r);	/* it's from there */
void kin_mark_next(const struct tab *t, const char *url, struct request *r);
extern const char kin_nobody[];		/* whose rights an outcast has */
bool kin_hear(struct tab *t, struct msg *m);	/* false: it's not for this */
void kin_place(struct tab *t);		/* tell those inside how they're seen */
void kin_leave(struct tab *t);		/* its page goes */
void kin_gone(struct tab *t);		/* it goes itself */
void kin_loaded(struct tab *t);		/* tell the page around it */
void kin_network(void);			/* what connections brought */
/* May it be shown there? NULL, or why not */
const char *kin_refused(const struct tab *t, const struct request *r);
struct tab *kin_find(const struct tab *t, int who, int id);
/* The answer to FROM_LOOK, or NULL */
char *kin_look(const struct tab *t, struct reader *r);
struct tab *kin_opened(struct tab *t, int id, const char *url, bool show);

/* tab.c */
struct tab *tab_bare(void);
void tab_free(struct tab *t);
void tab_load(struct tab *t, const char *url, const char *body, size_t len,
    const char *type, const char *from);
/* This text becomes the page. */
void tab_text(struct tab *t, const char *url, const char *type,
    const char *text, size_t n, const char *from, const char *base,
    const char *rules);
void tab_stop_loading(struct tab *t);
bool tab_in_use(const struct tab *t);	/* the tab is the one in front */

#endif
