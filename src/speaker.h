/* SPDX-License-Identifier: 0BSD */
/* Sound for the ears. Pages can't reach the speakers: each one has memory that
 * it shares with the window, where it puts what's to be heard, and a thread of
 * the window mixes all of that and plays it. */
#ifndef SPEAKER_H
#define SPEAKER_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SPEAKER_RATE 48000
enum { VOICES = 8, VOICE_ROOM = 1 << 14 };

/* The counts go up from 0 for ever: moment i is at s[i % VOICE_ROOM]. */
struct voice {
	/* What the page says */
	_Atomic uint32_t on;		/* 0: it's stopped where it is */
	_Atomic uint32_t gain;		/* 65536 is as it is */
	_Atomic uint64_t wrote;		/* so many are there */
	_Atomic uint64_t drop;		/* those before that aren't wanted */
	/* What the window says */
	_Atomic uint64_t read;
	_Atomic int64_t when;		/* in microseconds, when that was so */
	float s[VOICE_ROOM][2];
};

struct voices {
	_Atomic int64_t late;		/* microseconds until it's heard */
	struct voice voice[VOICES];
};

int64_t speaker_now(void);		/* in microseconds, always going up */

/* For the window. The memory is as large as struct voices, and it's gone after
 * speaker_drop(). */
void speaker_add(struct voices *v);
void speaker_drop(struct voices *v);
void speaker_hush(const struct voices *v, bool on);	/* not to be heard */
void speaker_wake(void);		/* there's something to play */
bool speaker_plays(const struct voices *v);	/* that can be heard */

#endif
