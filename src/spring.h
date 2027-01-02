/* SPDX-License-Identifier: 0BSD */
/* What's scrolled goes to where it should be like something on a spring that
 * never swings back: without a jolt when that changes on the way. */
#ifndef SPRING_H
#define SPRING_H

#include <math.h>

struct spring {
	double at, speed;	/* in pixels, and pixels for each second */
};

/* After so many seconds. "stiff" says how fast: it's there after about 5 /
 * stiff seconds. */
static inline void
spring_go(struct spring *s, double to, double stiff, double seconds)
{
	double off = s->at - to, with = s->speed + stiff * off, left = exp(
	    -stiff * seconds);

	s->at = to + (off + with * seconds) * left;
	s->speed = (s->speed - stiff * with * seconds) * left;
}

static inline bool
spring_there(const struct spring *s, double to)
{
	return fabs(s->at - to) < 0.5 && fabs(s->speed) < 20;
}

#define WHEEL_STIFF 24.0	/* a wheel that turns in steps */

#endif
