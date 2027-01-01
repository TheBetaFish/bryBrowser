/* SPDX-License-Identifier: 0BSD */
/* What HTTP/2 and HTTP/3 have in common: a road is a connection with many
 * requests at once, and a lane is one of them. For net.c, each lane looks like
 * a connection of its own that speaks HTTP/1.1: it writes a request in that
 * form, and reads an answer. */
#ifndef LANE_H
#define LANE_H

#include <pthread.h>

#include "base.h"
#include "netint.h"

enum {
	LANE_WINDOW = 4 << 20,	/* that may come before it's read */
	ROAD_WINDOW = 32 << 20,	/* the same for all lanes */
	HEADS_MOST = 256 * 1024,
};

struct road {
	pthread_mutex_t m;	/* for its lanes, too */
	int wake[2];		/* for its thread */
};

struct lane {
	struct road *road;
	pthread_cond_t came;
	struct buf ask, body;
	size_t body_size;		/* as announced */
	struct buf in;
	size_t in_at, owed;		/* owed: read, but not said so */
	bool said;			/* all of what's asked is in ask */
	bool answered, ended, broken, refused, left, quit;
};

bool road_start(struct road *r);
void road_poke(struct road *r);
void road_end(struct road *r);
void lane_start(struct lane *l, struct road *r);
void lane_end(struct lane *l);
/* A connection for net.c that's this lane */
struct conn *lane_conn(struct lane *l, const char *key);

/* What's asked, taken apart: the names of HTTP/2 and 3, which begin with a
 * colon, come first. ask is empty then. keep: worth remembering */
typedef void (*lane_field)(void *with, const char *name, const char *value,
    bool keep);
void lane_ask(struct lane *l, lane_field f, void *with);

/* An answer's headers are added here one by one, and then it's heard. It's
 * false if that isn't allowed. ends: nothing comes after it */
struct answer {
	struct buf b;
	bool bad, status, plain;
	int number;
};
bool answer_field(void *with, const char *name, size_t name_n,
    const char *value, size_t n);
bool lane_hear(struct lane *l, const struct answer *a, bool ends);

/* ---- For net.c: like conn_read() and so on ---- */

ssize_t lane_read(struct conn *c, void *to, size_t n, struct request *r,
    int ms);
bool lane_write(struct conn *c, const char *p, size_t n);
bool lane_here(const struct lane *l);	/* there's some without waiting */
/* No more of it. If it's not at its end, the server is told to stop, unless
 * what's missing is only that end. */
void lane_leave(struct lane *l, bool read);

#endif
