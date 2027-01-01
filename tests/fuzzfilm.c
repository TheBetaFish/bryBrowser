/* SPDX-License-Identifier: 0BSD */
/* Gives broken films and sound to what reads them. Build it with
 * -fsanitize=address,undefined; anything found stops it.
 * usage: fuzzfilm SEED ROUNDS FILE... */
#include <stdio.h>
#include <stdlib.h>

#include "../src/box.h"
#include "../src/crew.h"
#include "../src/film.h"
#include "../src/sound.h"

static unsigned long long state;

/* Nothing is played here. */
int hands_speaker(void);
int
hands_speaker(void)
{
	return -1;
}

static struct box *b;
static struct sound *sounds[TRACKS_MOST];
static struct film *films[TRACKS_MOST];
static int often;		/* packets that get broken, of 100 */
static int left;		/* pieces that are still tried */
static double sum;

static unsigned
roll(unsigned n)
{
	state = state * 6364136223846793005ULL + 1442695040888963407ULL;
	return (unsigned)(state >> 33) % n;
}

static void
spoil(uint8_t *p, size_t n, int many)
{
	static const uint8_t odd[8] = { 0, 1, 0x7f, 0x80, 0xff, 0xfe, 0x40,
	    0x49 };

	for (; many > 0 && n > 0; many--) {
		size_t at = roll(4) ? roll((unsigned)(n < 80 ? n : 80)) :
		    roll((unsigned)n);

		if (roll(2))
			p[at] ^= (uint8_t)(1 << roll(8));
		else
			p[at] = roll(2) ? odd[roll(8)] : (uint8_t)roll(256);
	}
}

static void
got(void *who, int track, struct packet *p)
{
	struct track *t = &b->tracks[track];
	struct frame f;
	uint8_t *data;
	uint32_t *px;
	size_t n = p->n;
	int k, i;

	(void)who;
	if (left-- <= 0 || t->kind == 0) {
		free(p);
		return;
	}
	/* Of its own, so that bytes after its end are noticed */
	data = malloc(n + (n == 0));
	memcpy(data, p->data, n);
	if ((int)roll(100) < often) {
		spoil(data, n, 1 + (int)roll(4));
		if (roll(4) == 0)
			n = roll((unsigned)n + 1);
	}
	if (t->film) {
		if (films[track] == NULL)
			films[track] = film_new(t->kind, (const uint8_t *)
			    t->head.p, t->head.n);
		film_key(t->kind, data, n);
		if (films[track] != NULL && film_read(films[track], data, n,
		    &f) && f.w * (long)f.h < 2100000 && roll(4) == 0) {
			px = malloc((size_t)f.w * (size_t)f.h * 4);
			frame_paint(&f, px, film_crew(films[track]));
			sum += px[(size_t)f.w * (size_t)f.h - 1];
			free(px);
		}
	} else {
		if (sounds[track] == NULL)
			sounds[track] = sound_new(t->kind, t->pcm, t->rate,
			    t->channels, (uint8_t *)t->head.p, t->head.n);
		if (sounds[track] != NULL) {
			if (roll(30) == 0)
				sound_reset(sounds[track]);
			k = sound_read(sounds[track], data, n);
			for (i = 0; i < k * sounds[track]->channels; i++)
				sum += sounds[track]->out[i] != 0;
		}
	}
	free(data);
	free(p);
}

static void
once(const struct buf *file)
{
	size_t n, at = 0, all = file->n, part;
	uint8_t *copy = malloc(all), *piece;
	int i, jumps = (int)roll(4), rounds = 0;

	memcpy(copy, file->p, all);
	often = roll(3) ? (int)roll(100) : 0;
	if (often == 0 || roll(3) == 0)
		spoil(copy, all, 1 + (int)roll(20));
	left = 30;
	b = box_new(box_kind((uint8_t *)file->p, all));
	b->got = got;
	b->total = all;
	while (at < all && b->bad == NULL && left > 0 && rounds++ < 3000) {
		part = roll(3) ? 1 + roll(100000) : 1 + roll(300);
		n = all - at < part ? all - at : part;
		piece = malloc(n);
		memcpy(piece, copy + at, n);
		i = box_feed(b, at, jumps, piece, n);
		free(piece);
		if (!i)
			break;
		at += n;
		if (b->ready && b->back) {
			b->back = false;
			at = box_where(b, 0);
		} else if (b->ready && jumps > 0 && roll(3) == 0)
			at = box_where(b, --jumps * 0.4);
		if (at < all && box_wants(b) && roll(2)) {
			n = all < 65536 ? all : 65536;
			box_tail(b, copy + all - n, n);
		}
	}
	if (roll(2))
		box_end(b);
	for (i = 0; i < TRACKS_MOST; i++) {
		if (films[i] != NULL)
			film_free(films[i]);
		if (sounds[i] != NULL)
			sound_free(sounds[i]);
		films[i] = NULL;
		sounds[i] = NULL;
	}
	box_free(b);
	free(copy);
}

int
main(int argc, char **argv)
{
	struct buf *files = calloc((size_t)argc, sizeof(*files));
	static char room[65536];
	int i, k, rounds = argc > 2 ? atoi(argv[2]) : 0;
	size_t n;
	FILE *f;

	crew_look();
	for (i = 3; i < argc; i++) {
		if ((f = fopen(argv[i], "rb")) == NULL)
			return 2;
		while ((n = fread(room, 1, sizeof(room), f)) > 0)
			buf_add(&files[i], room, n);
		fclose(f);
	}
	for (k = 0; k < rounds && argc > 3; k++) {
		state = strtoull(argv[1], NULL, 0) * 1000003 + (unsigned)k;
		roll(2);
		i = 3 + (int)roll((unsigned)argc - 3);
		fprintf(stderr, "\r%d %s   ", k, argv[i]);
		once(&files[i]);
	}
	fprintf(stderr, "\nfine %g\n", sum);
	return 0;
}
