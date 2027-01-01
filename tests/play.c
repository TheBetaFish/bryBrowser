/* SPDX-License-Identifier: 0BSD */
/* Takes a film or sound apart: play FILE sound|film|list [SECONDS [PART]]
 * writes all samples as floats, or all pictures as they're kept. With SECONDS
 * it goes there first; PART is how many bytes it gets at once. */
#include <stdio.h>
#include <stdlib.h>

#include "../src/box.h"
#include "../src/crew.h"
#include "../src/film.h"
#include "../src/sound.h"

/* Nothing is played here. */
int hands_speaker(void);
int
hands_speaker(void)
{
	return -1;
}

static struct box *b;
static struct sound *sound;
static struct film *film;
static char what;
static int which = -1, frames, bad;

static void
rows(const uint8_t *p, int step, size_t n, int h)
{
	while (h-- > 0) {
		fwrite(p, 1, n, stdout);
		p += step;
	}
}

/* With two bytes for each, though one can be enough */
static void
deep(const uint16_t *p, int step, int w, int h, size_t one)
{
	int x;

	for (; h > 0; h--, p += step)
		for (x = 0; x < w; x++)
			fwrite(&p[x], one, 1, stdout);
}

static void
got(void *who, int track, struct packet *p)
{
	struct track *t = &b->tracks[track];
	struct frame f;
	int n, skip, i;

	(void)who;
	if (what == 'l')
		printf("%d %.4f %.4f %zu%s\n", track, p->time, p->lasts, p->n,
		    p->key ? " key" : "");
	if (which < 0 && t->kind != 0 && t->film == (what == 'f'))
		which = track;
	if (what != 'l' && track == which && what == 's') {
		if (sound == NULL && (sound = sound_new(t->kind, t->pcm,
		    t->rate, t->channels, (uint8_t *)t->head.p, t->head.n)) ==
		    NULL) {
			fprintf(stderr, "no sound\n");
			exit(1);
		}
		n = sound_read(sound, p->data, p->n);
		if (n < 0)
			bad++;
		else {
			if (p->keep != 0)
				n = p->keep < 0 ? 0 : p->keep < n ? p->keep :
				    n;
			skip = p->time < 0 ? (int)(-p->time * sound->rate +
			    0.5) : 0;
			if (skip < n)
				fwrite(sound->out + skip * sound->channels,
				    sizeof(float) * (size_t)sound->channels,
				    (size_t)(n - skip), stdout);
		}
	} else if (what != 'l' && track == which) {
		if (film == NULL)
			film = film_new(t->kind, (const uint8_t *)
			    t->head.p, t->head.n);
		if (film != NULL && film_read(film, p->data, p->n, &f)) {
			size_t one = f.bits > 8 ? 2 : 1;

			frames++;
			if (f.deep[0] != NULL) {
				for (i = 0; i < 3 && f.deep[i] != NULL; i++)
					deep(f.deep[i], i ? f.uvs : f.ys, i ?
					    (f.w + f.sx) >> f.sx : f.w, i ? (f.h
					    + f.sy) >> f.sy : f.h, one);
				free(p);
				return;
			}
			rows(f.y, f.ys, (size_t)f.w * one, f.h);
			rows(f.u, f.uvs, (size_t)((f.w + f.sx) >> f.sx) * one,
			    (f.h + f.sy) >> f.sy);
			rows(f.v, f.uvs, (size_t)((f.w + f.sx) >> f.sx) * one,
			    (f.h + f.sy) >> f.sy);
		} else
			bad++;
	}
	free(p);
}

int
main(int argc, char **argv)
{
	FILE *f = argc > 2 ? fopen(argv[1], "rb") : NULL;
	struct buf all = { 0 };
	static char room[65536];
	size_t n, at = 0, part = argc > 4 ? (size_t)atoi(argv[4]) : 0;
	int i;

	if (f == NULL)
		return 2;
	crew_look();
	while ((n = fread(room, 1, sizeof(room), f)) > 0)
		buf_add(&all, room, n);
	fclose(f);
	what = argv[2][0];
	if (part == 0)
		part = 65536;
	b = box_new(box_kind((uint8_t *)all.p, all.n));
	b->got = got;
	b->total = all.n;
	while (at < all.n && b->bad == NULL) {
		n = all.n - at < part ? all.n - at : part;
		if (!box_feed(b, at, 0, all.p + at, n))
			break;
		at += n;
		if (b->ready && b->back) {
			b->back = false;
			at = box_where(b, 0);
		} else if (b->ready && argc > 3 && atof(argv[3]) > 0) {
			at = box_where(b, atof(argv[3]));
			argc = 3;
		}
	}
	box_end(b);
	if (what == 'l')
		for (i = 0; i < b->ntracks; i++)
			fprintf(stderr, "track %d: %s%s %s, %d Hz %d, %dx%d, "
			    "late %.4f\n", i, b->tracks[i].kind == 0 ?
			    "unknown " : "", b->tracks[i].film ? "film" :
			    "sound", b->tracks[i].name, b->tracks[i].rate,
			    b->tracks[i].channels, b->tracks[i].w,
			    b->tracks[i].h, b->tracks[i].late);
	if (what == 'l')
		fprintf(stderr, "%.4f s\n", b->length);
	if (what == 'f')
		fprintf(stderr, "%d frames\n", frames);
	if (bad > 0 || b->bad != NULL)
		fprintf(stderr, "%d bad %s\n", bad, b->bad ? b->bad : "");
	box_free(b);
	sound_free(sound);
	film_free(film);
	buf_free(&all);
	return bad > 0;
}
