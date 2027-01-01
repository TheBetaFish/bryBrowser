/* SPDX-License-Identifier: 0BSD */
/* Films: from what's in the files to pictures. */
#ifndef FILM_H
#define FILM_H

#include "base.h"

enum { FILM_NONE, FILM_VP8, FILM_VP9, FILM_AV1 };
#define FILM_SIDE 8192

/* A picture as films have it: how bright, and two for the color, which are
 * mostly half as wide and half as high */
struct frame {
	int w, h;
	int sx, sy;		/* 1: color is only there for each second one */
	int bits;		/* of each sample */
	int space;		/* 1: as for HD (BT.709), 2: BT.2020, 3: it's
				 * RGB, else BT.601 */
	bool full;		/* 0 to 255, not 16 to 235 */
	bool middle;		/* the color is from between its pixels, not
				 * from where the left ones are */
	uint8_t *y, *u, *v;	/* or deep, if it has two bytes for each */
	const uint16_t *deep[3];	/* the last two are NULL: it's gray */
	int ys, uvs;		/* samples from one line to the next */
};

struct film;
struct crew;
/* head: what the file says before the first one */
struct film *film_new(int kind, const uint8_t *head, size_t n);
/* One packet. True if there's a picture to show, which stays until the next
 * packet comes. */
bool film_read(struct film *f, const uint8_t *data, size_t n,
    struct frame *out);
void film_free(struct film *f);
/* Those that it works with, and that can help with its pictures when it's done:
 * or NULL */
struct crew *film_crew(const struct film *f);
/* As pixels. What it's for has to be as large as the frame. */
void frame_paint(const struct frame *f, uint32_t *px, struct crew *c);
/* To another size, fast: between two pixels each, or the mean of 2 x 2 before
 * that if it gets a lot smaller */
void film_scale(const uint32_t *px, int pw, int ph, uint32_t *out, int w,
    int h, struct crew *c);
bool film_key(int kind, const uint8_t *data, size_t n);

struct vp8;
struct vp8 *vp8_new(void);
bool vp8_read(struct vp8 *v, const uint8_t *data, size_t n, struct frame *out);
void vp8_free(struct vp8 *v);

struct vp9;
struct vp9 *vp9_new(void);
bool vp9_read(struct vp9 *v, const uint8_t *data, size_t n, struct frame *out);
struct crew *vp9_crew(const struct vp9 *v);
void vp9_free(struct vp9 *v);

struct av1;
struct av1 *av1_new(void);
bool av1_read(struct av1 *v, const uint8_t *data, size_t n, struct frame *out);
struct crew *av1_crew(const struct av1 *v);
void av1_free(struct av1 *v);

#endif
