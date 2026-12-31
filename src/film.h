/* SPDX-License-Identifier: 0BSD */
/* Films: from what's in the files to pictures. */
#ifndef FILM_H
#define FILM_H

#include "base.h"

enum { FILM_NONE, FILM_VP8, FILM_VP9 };
#define FILM_SIDE 8192

/* A picture as films have it: how bright, and two for the color, which are
 * mostly half as wide and half as high */
struct frame {
	int w, h;
	int sx, sy;		/* 1: color is only there for each second one */
	int bits;		/* 8; with more, each sample has two bytes */
	int space;		/* 1: as for HD (BT.709), 2: BT.2020, 3: it's
				 * RGB, else BT.601 */
	bool full;		/* 0 to 255, not 16 to 235 */
	uint8_t *y, *u, *v;
	int ys, uvs;		/* bytes from one line to the next */
};

struct film;
struct film *film_new(int kind);
/* One packet. True if there's a picture to show, which stays until the next
 * packet comes. */
bool film_read(struct film *f, const uint8_t *data, size_t n,
    struct frame *out);
void film_free(struct film *f);
/* As pixels. What it's for has to be as large as the frame. */
void frame_paint(const struct frame *f, uint32_t *px);
bool film_key(int kind, const uint8_t *data, size_t n);

struct vp8;
struct vp8 *vp8_new(void);
bool vp8_read(struct vp8 *v, const uint8_t *data, size_t n, struct frame *out);
void vp8_free(struct vp8 *v);

struct vp9;
struct vp9 *vp9_new(void);
bool vp9_read(struct vp9 *v, const uint8_t *data, size_t n, struct frame *out);
void vp9_free(struct vp9 *v);

#endif
