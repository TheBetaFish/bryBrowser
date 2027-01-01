/* SPDX-License-Identifier: 0BSD */
/* Plays a film, or sound: from the bytes of files to the picture that's to be
 * shown now, and to the sound that's put into a voice of speaker.h. It has a
 * thread of its own for what takes long. All else is for one other thread. */
#ifndef PLAYER_H
#define PLAYER_H

#include "base.h"

struct player;
struct voice;

/* Whatever changes, a byte comes out of the other end of that pipe. */
struct player *player_new(int wake);
void player_free(struct player *p);
/* Where its sound goes, and how late what's there is heard. NULL: nowhere */
void player_voice(struct player *p, struct voice *v, _Atomic int64_t *late);

/* A source is a file, or what a script gives one after the other. Several can
 * have the film and the sound. -1 if there are too many. */
int player_source(struct player *p, bool script);
/* The next bytes. False: it's broken, or for a script, there's no room. */
bool player_feed(struct player *p, int source, uint64_t at, double time,
    const void *data, size_t n);
/* That was all of the file. */
void player_end(struct player *p, int source);
/* For a script: what comes next is new. Its times are moved by shift, and only
 * those within count. In a row: whatever its times say. */
void player_cut(struct player *p, int source);
void player_shift(struct player *p, int source, double shift, double from,
    double to, bool row);
double player_shifted(const struct player *p, int source);
void player_remove(struct player *p, int source, double from, double to);
void player_over(struct player *p, bool over);	/* no more is to come */
void player_length(struct player *p, double length);
/* Forget all that was read; but not what's in there. */
void player_clear(struct player *p, int source);

/* Where to read on for this moment; and is it there already? */
uint64_t player_where(struct player *p, int source, double time);
bool player_has(struct player *p, double time);
/* When the first piece is that's there, or -1 */
double player_first(struct player *p);
bool player_back(struct player *p, int source);	/* go on at player_where(0),
						 * once */
/* Something further on in the file, from there; or 0. For player_tail() */
uint64_t player_wants(struct player *p, int source);
void player_tail(struct player *p, int source, uint64_t total,
    const void *data, size_t n);
/* From and to for each part that's there: of a source, or with -1 of all
 * together. Gives how many. */
int player_ranges(struct player *p, int source, double (*out)[2], int most);

void player_play(struct player *p, bool play);
void player_seek(struct player *p, double time);
void player_rate(struct player *p, double rate, bool same_pitch);
void player_gain(struct player *p, double gain);

enum { READY_NOTHING, READY_META, READY_NOW, READY_NEXT, READY_ENOUGH };

struct playing {
	int ready;		/* READY_... */
	double time, length;	/* length: 0 is not known */
	double ahead;		/* so much is there from now on */
	size_t size;		/* of all that's kept */
	int w, h;		/* of the film; or 0 */
	bool film, sound;	/* there's some that can be played */
	bool there;		/* it's where it was to go */
	bool runs, ended;
	const char *bad;	/* or NULL */
	uint64_t frames, dropped;
	const char *dark;	/* there's a film that can't be shown: what's
				 * in the way, or NULL */
};
/* Goes on. True if what's in there is different from the last time in what
 * matters. *next is when to call it again, in ms, or 0. */
bool player_work(struct player *p, struct playing *now, int64_t *next);

struct shot {			/* a picture */
	struct shot *next;
	uint32_t *px;
	int w, h;
	double time, lasts;
	size_t room;
	uint32_t *fit;		/* the same at the size that was wanted, if
				 * fit_w isn't 0 */
	int fit_w, fit_h;
	size_t fit_room;
};
/* How large they'll be shown */
void player_fit(struct player *p, int w, int h);
/* What's to be shown now, or NULL. It stays until player_work(). */
const struct shot *player_shot(const struct player *p);

#endif
