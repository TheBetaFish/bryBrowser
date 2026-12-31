/* SPDX-License-Identifier: 0BSD */
/* What the parts of Opus share: opus.c, silk.c for voices and celt.c for the
 * rest. */
#ifndef OPUS_H
#define OPUS_H

#include "base.h"

/* Numbers come from the front as shares of a range, and bits as they are from
 * the back. */
struct range {
	const uint8_t *p;
	size_t n;		/* bytes in it */
	size_t at;		/* the next from the front */
	size_t back;		/* bits taken from the back */
	uint32_t range, value;
	uint32_t step;		/* between range_see() and range_took() */
	int bits;		/* used, more or less */
	uint8_t rest;		/* of the last byte */
	bool broken;
};

void range_new(struct range *r, const uint8_t *p, size_t n);
/* Where in all it is; then range_took() has to say which part that was. */
uint32_t range_see(struct range *r, uint32_t all);
void range_took(struct range *r, uint32_t low, uint32_t high, uint32_t all);
/* One of the values whose table says how much is left after each, of 1 << of */
int range_pick(struct range *r, const uint8_t *left, int of);
/* Is it the one with a chance of 1 in 1 << of? */
bool range_rare(struct range *r, int of);
/* One of so many that are all as likely */
uint32_t range_even(struct range *r, uint32_t many);
uint32_t range_bits(struct range *r, int n);
/* How much was used, in bits and in eighths of a bit */
int range_used(const struct range *r);
int range_used8(const struct range *r);

/* How many bits it takes to write that */
static inline int
length(uint32_t v)
{
	return v ? 32 - __builtin_clz(v) : 0;
}

/* ---- Voices ---- */
#define VOICE_MOST 960		/* in 60 ms at 16 kHz */
struct voice;
struct voice *voice_new(void);
void voice_free(struct voice *v);
void voice_reset(struct voice *v);
/* So many ms at 8, 12 or 16 kHz, for one ear or two. out has 48 of each for a
 * ms, both ears in turn. */
void voice_read(struct voice *v, struct range *r, int khz, int channels,
    int ms, float *out);
/* None came */
void voice_quiet(struct voice *v, int ms, float *out);

/* ---- The rest ---- */
struct tune;
struct tune *tune_new(void);
void tune_free(struct tune *t);
void tune_reset(struct tune *t);
/* n is 120, 240, 480 or 960 at 48 kHz; the bands go from first to before end.
 * It's added to what's in out. r is NULL for silence. */
void tune_read(struct tune *t, struct range *r, int channels, int first,
    int end, int n, float *out);
/* From nothing to all in 120 steps; its square and that of the other way
 * around are 1 together. */
extern float tune_window[120];

#endif
