/* SPDX-License-Identifier: 0BSD */
/* Files with films and sound in them: what's inside, piece by piece. */
#ifndef BOX_H
#define BOX_H

#include "base.h"

enum { BOX_WEBM = 1, BOX_MP4, BOX_OGG, BOX_MP3, BOX_WAV, BOX_FLAC,
    BOX_AAC };

#define TRACKS_MOST 8
#define PACKET_MOST (32 << 20)

/* What a player is given at once: a picture, or some sound */
struct packet {
	struct packet *next;
	double time, lasts;	/* in seconds; when it's shown */
	bool key;		/* nothing before it is needed */
	int keep;		/* of sound: only so many moments; or 0 */
	size_t n;
	uint8_t data[];
};

struct track {
	int id;
	bool film, aside;	/* aside: only how opaque the film is */
	int kind;		/* SOUND_... or FILM_..., or 0: not known */
	char name[24];		/* what the file calls that */
	int pcm, rate, channels, w, h;
	struct buf head;
	double late;		/* what comes out at first isn't meant: so many
				 * seconds */
	/* MP4: where each piece is */
	struct piece { uint64_t at; uint32_t n; int32_t shift; uint32_t lasts;
	    int64_t time; bool key; } *pieces;
	int npieces, next;
	uint32_t scale;		/* units in a second */
	int64_t from;		/* the start, in these units */
	/* MP4 in fragments: what's usual, and how far it is */
	uint32_t usual_n, usual_lasts, usual_flags;
	int64_t so_far;
	/* WebM */
	double usual;		/* how long each one is */
	bool stripped;		/* the same start is left out of each */
	struct buf strip;
	/* Ogg */
	struct ogg *ogg;
};

struct box {
	int kind;
	struct track tracks[TRACKS_MOST];
	int ntracks;
	bool ready;		/* the tracks are known */
	double length;		/* in seconds, or 0 */
	uint64_t total;		/* bytes in the file, or 0: set from outside */
	const char *bad;	/* what's wrong, or NULL */
	/* Called for each piece; it belongs to whom it's given then. */
	void (*got)(void *who, int track, struct packet *p);
	void *who;
	/* What came and wasn't used yet, and where that is in the file */
	struct buf hold;
	size_t used;
	uint64_t at, skip;
	bool lost;		/* it went on somewhere else */
	double lost_at;		/* that should be about here */
	/* For each kind */
	double scale, now;
	uint64_t base, moof, end, count;
	double cut;		/* so much of the next piece isn't meant */
	struct cue { double time; uint64_t at; } *cues;
	int ncues;
	uint64_t cues_at;	/* they're there, or 0 */
	int rate;		/* bytes in a second, about */
	uint8_t toc[100];
	uint32_t frames;
	bool has_toc, begun;
	bool back;		/* what it's about comes before here: go on at
				 * box_where(). To be cleared outside. */
	struct sound *probe;
};

/* What kind of file starts like this, or 0. It takes 12 bytes to tell. */
int box_kind(const uint8_t *data, size_t n);
struct box *box_new(int kind);
void box_free(struct box *b);
/* The next bytes, or others: then at is another place than where the last ones
 * ended, and time says what should be there. False if it's broken. */
bool box_feed(struct box *b, uint64_t at, double time, const void *data,
    size_t n);
/* There won't be any more. */
void box_end(struct box *b);
/* Where to read on for that moment: not after it. */
uint64_t box_where(struct box *b, double time);
/* It's good to know what's further on, from there: how long an Ogg file is, or
 * where what is in a WebM one. Then box_tail() gets it. Or 0 */
uint64_t box_wants(const struct box *b);
void box_tail(struct box *b, const uint8_t *data, size_t n);
struct track *box_track(struct box *b);		/* a new one, or NULL */
void box_give(struct box *b, int track, const void *data, size_t n,
    double time, double lasts, bool key);

/* Each uses what it can, and returns how much; it can set skip. */
size_t webm_feed(struct box *b, const uint8_t *p, size_t n);
void webm_cues(struct box *b, const uint8_t *p, size_t n);
size_t mp4_feed(struct box *b, const uint8_t *p, size_t n);
uint64_t mp4_where(struct box *b, double time);

static inline uint32_t
big32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] <<
	    8 | p[3];
}

static inline uint64_t
big64(const uint8_t *p)
{
	return (uint64_t)big32(p) << 32 | big32(p + 4);
}

static inline uint32_t
little32(const uint8_t *p)
{
	return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] <<
	    8 | p[0];
}

#endif
