/* SPDX-License-Identifier: 0BSD */
/* Files that are on their way into ~/Downloads, and those that got there. What
 * comes goes to the disk right away, so they can be of any size. */
#ifndef DOWNS_H
#define DOWNS_H

#include "net.h"

enum { DOWNS_MOST = 40 };
struct down {
	int id;
	char *url;
	char *name;			/* in ~/Downloads, or as it should be */
	struct request *r;		/* while it comes */
	int fd;
	int64_t size, got;		/* size: -1 if nobody knows */
	int64_t since, ended;		/* when */
	double speed;			/* bytes in a second, lately */
	int64_t then, then_got;		/* to measure that */
	enum { DOWN_COMES, DOWN_THERE, DOWN_FAILED, DOWN_STOPPED } is;
	char *why;			/* it failed */
};
extern struct down downs[DOWNS_MOST];	/* the newest at the end */
extern int ndowns;

/* A piece of it, or the whole. The latter still belongs to the caller. */
struct down *down_piece(struct request *q);
/* The end of it: false if it isn't one of these. */
bool down_end(struct request *r);
void down_all(struct request *r);	/* it's there at once */
void down_stop(struct down *d);
void downs_clear(void);			/* those that don't come any more */
int downs_coming(float *part);		/* how many, and how far they are */
/* "3 MB of 20 MB, 2 minutes left" */
void down_say(const struct down *d, char *to, size_t room);

/* Something for the user to know */
extern void (*downs_news)(const struct down *d);

#endif
