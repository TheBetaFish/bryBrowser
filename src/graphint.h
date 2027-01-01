/* SPDX-License-Identifier: 0BSD */
/* What graph.c and sounds.c share */
#ifndef GRAPHINT_H
#define GRAPHINT_H

#include "base.h"
#include "graph.h"
#include "speaker.h"
#include "spectrum.h"
#include "tone.h"

#include <pthread.h>

struct bus {				/* some channels */
	int n, room;
	bool quiet;			/* all of it is 0 */
	float (*s)[BLOCK];
};

struct link {
	struct node *from, *to;		/* from: NULL if it's to go */
	int out, in, param;
	struct link *next_in, *next_out, *next_gone;
};

struct moment {				/* of a timeline */
	enum param_do what;
	double t, lasts;		/* in moments of sound, not seconds */
	float v, from;
	double slow;			/* PARAM_TOWARD */
	float *curve;
	int n;
};

struct param {
	float value, usual, least, most;
	bool each;			/* only one value for each block */
	struct moment *v;
	int n, room;
	struct link *in;
	bool still;			/* out is the same all over */
	float out[BLOCK];
};

struct node {
	struct node *next;
	int id;
	enum node_kind kind;
	bool held;			/* a script may still use it */
	bool seen;			/* it can still be heard */
	bool loops;			/* its output comes back to it */
	bool busy, begun, started, ended;
	int unheard;			/* so often it wasn't seen */
	uint64_t block;
	int nin, nout, np;
	struct link **in, *to;
	struct bus *ins, *out;
	struct param *p;
	int count, mode;
	bool speakers;
	/* Those that play */
	double start, stop;		/* in moments; stop may be 1e300 */
	int say[SAY_DONE + 1];
	double num[SAY_DONE + 1];
	union {
		void *own;
		struct tone_state *tone;
		struct clip_state *clip;
		struct filter_state *filter;
		struct iir_state *iir;
		struct delay_state *delay;
		struct press_state *press;
		struct shape_state *shape;
		struct place_state *place;
		struct echo_state *echo;
		struct look_state *look;
		struct media_state *media;
		struct work_state *work;
	};
};

struct graph {
	pthread_mutex_t lock;
	pthread_cond_t cond;
	pthread_t thread;
	bool threaded, stop, runs, still, done;
	_Atomic int asks;		/* they wait for the lock */
	int wake;
	double rate;
	int ahead;
	struct node **node, *all;	/* by number; and as a list */
	int nnodes, room, many;
	bool changed;			/* what's connected */
	struct link *gone;
	uint64_t block;
	int64_t at;			/* moments so far */
	struct voice *voice;
	_Atomic int64_t *late, own_late;
	struct tone tone;		/* to 48000 */
	int given;
	int64_t loud, began;
	struct news *news;
	int nnews, news_room;
	/* The ears: 0 is a b c where, d e f forward, g h i up */
	int ear;
	/* One that isn't heard */
	float *result;
	int channels, length;
	double pause[64];
	int npauses;
};

/* graph.c */
void bus_set(struct bus *b, int n);
void bus_zero(struct bus *b, int n);
void bus_add(struct bus *to, const struct bus *from, bool speakers);
void node_pull(struct graph *g, struct node *n);
void param_do(struct graph *g, struct param *p);
void graph_tell(struct graph *g, int what, int id);
void graph_enter(struct graph *g);
void graph_leave(struct graph *g);
struct node *graph_find(struct graph *g, int id, enum node_kind kind);

/* sounds.c: what each kind does */
bool node_plays(const struct node *n);	/* it has a start and an end */
bool node_early(const struct node *n);		/* out before in */
void node_make(struct graph *g, struct node *n, int params);
void node_free(struct node *n);
void node_do(struct graph *g, struct node *n);
void node_late(struct graph *g, struct node *n);	/* what's in now */
/* So many blocks it's heard after the last that came in */
int node_tail(const struct graph *g, const struct node *n);

#endif
