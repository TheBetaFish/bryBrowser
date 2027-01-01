/* SPDX-License-Identifier: 0BSD */
/* What's in sound files, made into sound. */
#ifndef SOUND_H
#define SOUND_H

#include <string.h>

#include "base.h"

enum { SOUND_NONE, SOUND_PCM, SOUND_MP3, SOUND_FLAC, SOUND_VORBIS,
    SOUND_OPUS, SOUND_AAC };
#define SOUND_CHANNELS 8

/* Of samples as they are */
enum { PCM_U8, PCM_S16, PCM_S24, PCM_S32, PCM_F32, PCM_F64, PCM_ALAW, PCM_ULAW,
    PCM_SWAPPED = 16 };

/* Where each channel goes that Vorbis and Opus have, so that the first two
 * are always left and right: then the middle, the deep one, and those in the
 * back */
extern const uint8_t sound_places[SOUND_CHANNELS + 1][SOUND_CHANNELS];

struct sound {
	int kind;
	int rate, channels;	/* known after sound_new(), but for MP3 */
	int pcm;		/* for SOUND_PCM */
	int skip;		/* samples at the start that aren't meant */
	void *own;
	float *out;		/* one after the other for each moment */
	size_t room;
};

/* The head is what a file says once: it's needed for Vorbis (its three
 * packets with their lengths, see sound_heads()), Opus, FLAC and AAC. NULL if it
 * can't be played. */
struct sound *sound_new(int kind, int pcm, int rate, int channels,
    const uint8_t *head, size_t n);
/* One packet. How many moments are in s->out, or -1 if it's broken. */
int sound_read(struct sound *s, const uint8_t *data, size_t n);
/* It goes on somewhere else. */
void sound_reset(struct sound *s);
void sound_free(struct sound *s);
/* Room for so many moments */
float *sound_room(struct sound *s, int n);

/* Three packets one after the other, as they're in WebM: how many less one,
 * their lengths but the last's, and themselves */
bool sound_heads(const uint8_t *data, size_t n, const uint8_t *part[3],
    size_t len[3]);

void *flac_new(struct sound *s, const uint8_t *head, size_t n);
void flac_free(void *own);
int flac_read(struct sound *s, const uint8_t *data, size_t n);
/* How long the head of a frame is, or 0 if that's none. Then how many samples
 * it has, and the first one's number (or the frame's, if all are as long). */
int flac_head(const uint8_t *p, size_t n, int *len, uint64_t *first,
    bool *counts);
uint16_t flac_sum(uint16_t sum, const uint8_t *p, size_t n);

void *mp3_new(void);
int mp3_read(struct sound *s, const uint8_t *data, size_t n);
void mp3_reset(void *own);
/* How long the frame is that begins here, or 0 */
int mp3_head(const uint8_t *p, size_t n, int *rate, int *channels, int *len);

void *vorbis_new(struct sound *s, const uint8_t *head, size_t n);
int vorbis_read(struct sound *s, const uint8_t *data, size_t n);
void vorbis_reset(void *own);
void vorbis_free(void *own);
/* How many moments this packet adds after one with before (0: the first).
 * It's put there for the next one. */
int vorbis_long(void *own, const uint8_t *data, size_t n, int *before);

/* The head is what an MP4 file says of it. */
void *aac_new(struct sound *s, const uint8_t *head, size_t n);
int aac_read(struct sound *s, const uint8_t *data, size_t n);
void aac_reset(void *own);
void aac_free(void *own);
/* How long the frame is that begins here, or 0; how much of that is its own
 * head, and the one for aac_new() */
int aac_head(const uint8_t *p, size_t n, int *head, uint8_t about[2]);

void *opus_new(struct sound *s, const uint8_t *head, size_t n);
int opus_read(struct sound *s, const uint8_t *data, size_t n);
void opus_reset(void *own);
void opus_free(void *own);
/* How many of 48000 in a second */
int opus_long(const uint8_t *data, size_t n);

/* The waves in it, given their strengths: a DCT of the fourth kind, for n
 * that's 2, 3 or 5 times a power of two. See wave.c. */
struct waves;
struct waves *waves_new(int n);
void waves_free(struct waves *w);
/* n numbers in, step apart, and n out; in and out are not the same */
void waves_do(const struct waves *w, const float *in, int step, float *out);

/* ---- Bits, the highest of each byte first ---- */
struct bits {
	const uint8_t *p;
	size_t at, n;		/* both in bits */
	bool over;		/* there weren't that many */
};

static inline struct bits
bits_new(const uint8_t *p, size_t n)
{
	return (struct bits){ p, 0, n * 8, false };
}

/* The next 32, but they stay. After the end come zeros. */
static inline uint32_t
bits_see(const struct bits *b)
{
	size_t i = b->at >> 3, end = b->n >> 3;
	uint64_t v = 0;
	int k;

	if (i + 8 <= end) {
		memcpy(&v, b->p + i, 8);
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
		v = __builtin_bswap64(v);
#endif
	} else
		for (k = 0; k < 8; k++)
			v = v << 8 | (i + (size_t)k < end ? b->p[i + (size_t)k]
			    : 0);
	return (uint32_t)(v << (b->at & 7) >> 32);
}

static inline void
bits_skip(struct bits *b, size_t n)
{
	b->at += n;
	if (b->at > b->n) {
		b->at = b->n;
		b->over = true;
	}
}

static inline uint32_t
bits_get(struct bits *b, int n)
{
	uint32_t v;

	if (n == 0)
		return 0;
	v = bits_see(b) >> (32 - n);
	bits_skip(b, (size_t)n);
	return v;
}

static inline int32_t
bits_signed(struct bits *b, int n)
{
	return n == 0 ? 0 : (int32_t)(bits_get(b, n) << (32 - n)) >> (32 - n);
}

#endif
