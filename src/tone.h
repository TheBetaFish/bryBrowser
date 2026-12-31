/* SPDX-License-Identifier: 0BSD */
/* Sound as it's played: two channels, 48000 moments in a second, and faster or
 * slower than it was. */
#ifndef TONE_H
#define TONE_H

#include <stdbool.h>

struct line {			/* moments, one after the other */
	float (*s)[2];
	int n, room;
};

struct tone {
	int rate, channels;
	double speed;
	bool same_pitch;
	/* To the other rate */
	struct line in;
	double at, step;
	float *filter;
	/* To the other speed */
	struct line even;
	double from;
	float tail[480][2];
	bool on;
	struct line out;	/* what came of it */
};

/* From here on it's like that, and has nothing to do with what was before. */
void tone_set(struct tone *t, int rate, int channels, double speed,
    bool same_pitch);
void tone_add(struct tone *t, const float *s, int n);
void tone_quiet(struct tone *t, int n);		/* so much silence */
void tone_end(struct tone *t);			/* give out all that's left */
void tone_free(struct tone *t);

#endif
