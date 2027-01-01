/* SPDX-License-Identifier: 0BSD */
/* Web Audio: nodes that make sound or change it, and what goes from one to
 * another. A thread of its own works all of it out, 128 moments at a time. All
 * that's here is for one other thread. Nodes and their timelines are numbers;
 * wrong ones do nothing. */
#ifndef GRAPH_H
#define GRAPH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct graph;
struct voice;

enum { BLOCK = 128, GRAPH_CHANNELS = 32 };

enum node_kind { NODE_OUT, NODE_GAIN, NODE_TONE, NODE_CLIP, NODE_STEADY,
	NODE_FILTER, NODE_IIR, NODE_DELAY, NODE_PRESS, NODE_SHAPE, NODE_PAN,
	NODE_PLACE, NODE_ECHO, NODE_LOOK, NODE_SPLIT, NODE_MERGE, NODE_MEDIA,
	NODE_SCRIPT, NODE_WORKLET, NODE_EAR, NODE_KINDS };

/* What graph_say() is about. The numbers are in web.js, too. */
enum node_say { SAY_COUNT, SAY_MODE, SAY_SPEAKERS, SAY_KIND, SAY_LOOP,
	SAY_LOOP_START, SAY_LOOP_END, SAY_LONGEST, SAY_NORMAL, SAY_MODEL,
	SAY_NEAR, SAY_FAR, SAY_FALL, SAY_INNER, SAY_OUTER, SAY_OUTER_GAIN,
	SAY_SIZE, SAY_OUTPUTS, SAY_DONE };

enum { MODE_MOST, MODE_UP_TO, MODE_EXACT };		/* SAY_MODE */

enum param_do { PARAM_SET, PARAM_AT, PARAM_LINE, PARAM_CURVE_UP, PARAM_TOWARD,
	PARAM_CURVE, PARAM_CANCEL, PARAM_HOLD, PARAM_EACH };

/* Sound that's all there, of which several nodes can have the same */
struct clip {
	_Atomic int uses;
	int channels, n;
	double rate;
	float s[];			/* one channel after the other */
};
struct clip *clip_new(int channels, int n, double rate);	/* or NULL */
void clip_drop(struct clip *c);

/* Whatever there's news of, a byte comes out of the other end of that pipe.
 * Ahead: so many moments of 48000 in a second should wait to be heard. */
struct graph *graph_new(int wake, double rate, int ahead);
/* One that isn't heard, but kept */
struct graph *graph_still(int wake, double rate, int channels, int length);
void graph_free(struct graph *g);
/* Where its sound goes, and how late what's there is heard. NULL: nowhere */
void graph_voice(struct graph *g, struct voice *v, _Atomic int64_t *late);
void graph_run(struct graph *g, bool on);
bool graph_loud(const struct graph *g);	/* there's been some lately */
double graph_time(struct graph *g);		/* in seconds */
/* What's heard now; and how much later than that what's made now will be */
double graph_heard(struct graph *g, double *late);

/* The first one is where it all goes to: 0. Or -1 if there are too many.
 * Params: only for NODE_WORKLET */
int graph_node(struct graph *g, enum node_kind kind, int in, int out,
    int params);
/* Scripts don't know it any more: it goes when it can't be heard. */
void graph_drop(struct graph *g, int id);
void graph_link(struct graph *g, int from, int out, int to, int in, int param);
/* -1 is any. False if there was nothing */
bool graph_unlink(struct graph *g, int from, int out, int to, int in,
    int param);
void graph_say(struct graph *g, int id, enum node_say what, double v);

void graph_param(struct graph *g, int id, int param, float usual, float least,
    float most);		/* for NODE_WORKLET */
/* False if it's in the way of a curve. */
bool graph_change(struct graph *g, int id, int param, enum param_do what,
    double v, double time, double more, const float *curve, int n);
double graph_value(struct graph *g, int id, int param);

void graph_clip(struct graph *g, int id, struct clip *c);	/* or NULL */
void graph_curve(struct graph *g, int id, const float *v, int n);
void graph_wave(struct graph *g, int id, const float *re, const float *im,
    int n, bool as_is);
void graph_iir(struct graph *g, int id, const double *forward, int nforward,
    const double *back, int nback);
void graph_start(struct graph *g, int id, double when, double from,
    double lasts);			/* lasts: -1 is all */
void graph_stop(struct graph *g, int id, double when);

/* Of NODE_LOOK: the last n moments; or how strong each of n waves was, in
 * decibels; smooth is how much of the last time stays */
void graph_look(struct graph *g, int id, float *out, int n);
void graph_waves(struct graph *g, int id, float *out, int n, double smooth);
double graph_pressed(struct graph *g, int id);	/* NODE_PRESS: decibels */
/* How a filter changes n waves of these frequencies */
void graph_answer_to(struct graph *g, int id, const float *hz, float *much,
    float *turned, int n);
/* NODE_MEDIA: where somebody else can put sound */
struct voice *graph_ear(struct graph *g, int id, _Atomic int64_t **late);

/* NODE_SCRIPT, NODE_WORKLET: what came in, and then what's to go out */
struct work {
	double time;
	int n;				/* moments */
	int inputs, in[16], out, outs[16];	/* and their channels */
	const float *s;			/* one channel after the other */
	const float *params;		/* n for each */
	int nparams;
};
bool graph_take(struct graph *g, int id, struct work *w);
void graph_give(struct graph *g, int id, const float *s, size_t n);

enum { NEWS_ENDED, NEWS_WORK, NEWS_DONE, NEWS_WAITS };
struct news { int what, id; };
int graph_news(struct graph *g, struct news *out, int most);

/* For graph_still(): stop there once, and say so; and what came of it */
void graph_pause(struct graph *g, double time);
const float *graph_result(struct graph *g, int channel, int *n);

#endif
