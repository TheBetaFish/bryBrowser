/* SPDX-License-Identifier: 0BSD */
#include "soundfile.h"
#include "box.h"
#include "sound.h"
#include "speaker.h"
#include "tone.h"

#include <math.h>
#include <stdlib.h>

enum { LONGEST = 3600 };		/* seconds */

struct takes {
	const uint8_t *data;
	size_t size;
	double want;			/* the rate */
	struct box *box;
	struct sound *s;
	int track;			/* or -1 */
	struct tone tone[SOUND_CHANNELS / 2];
	int tones, channels, rate;
	double wrote;
	size_t most;
	float *pair;
	int pair_room;
	bool full;
};

/* Sound goes through as many pairs as there are channels, to get the rate
 * that's wanted. s is NULL for silence. */
static void
take_sound(struct takes *k, const float *s, int many, int channels)
{
	int i, c, p;

	if (many <= 0 || k->full)
		return;
	if (k->tones == 0) {
		k->channels = channels < SOUND_CHANNELS ? channels :
		    SOUND_CHANNELS;
		k->tones = (k->channels + 1) / 2;
		k->rate = k->s->rate;
		for (p = 0; p < k->tones; p++)
			tone_set(&k->tone[p], k->rate, 2, SPEAKER_RATE /
			    k->want, false);
	}
	if (many > k->pair_room) {
		k->pair_room = many;
		k->pair = xrealloc(k->pair, sizeof(float) * 2 * (size_t)many);
	}
	for (p = 0; p < k->tones; p++) {
		for (i = 0; i < many; i++)
			for (c = 0; c < 2; c++) {
				int at = p * 2 + c;

				at = at < k->channels ? at : p * 2;
				k->pair[i * 2 + c] = s != NULL && at <
				    channels ? s[i * channels + at] : 0;
			}
		tone_add(&k->tone[p], k->pair, many);
	}
	k->wrote += (double)many / k->s->rate;
	k->full = (size_t)k->tone[0].out.n >= k->most;
}

static void
take_packet(void *who, int track, struct packet *p)
{
	struct takes *k = who;
	const struct track *t = &k->box->tracks[track];
	int many, skip = 0;
	double gap;

	if (k->track < 0 && !t->film && t->kind != 0) {
		k->track = track;
		k->s = sound_new(t->kind, t->pcm, t->rate, t->channels,
		    (const uint8_t *)t->head.p, t->head.n);
	}
	if (k->s == NULL || track != k->track || k->full || (many = sound_read(
	    k->s, p->data, p->n)) <= 0 || k->s->rate < 2000 || k->s->channels <
	    1) {
		free(p);
		return;
	}
	if (p->keep != 0)
		many = p->keep < 0 ? 0 : p->keep < many ? p->keep : many;
	gap = p->time - k->wrote;
	if (gap < -0.0001 && (gap < -0.02 || k->wrote == 0))
		skip = (int)fmin(-gap * k->s->rate + 0.5, 1e9);
	else if (gap > 0.02 && k->wrote > 0)
		take_sound(k, NULL, (int)(fmin(gap, 10) * k->s->rate + 0.5),
		    k->s->channels);
	if (skip < many)
		take_sound(k, k->s->out + (size_t)skip *
		    (size_t)k->s->channels, many - skip, k->s->channels);
	free(p);
}

static void
file_read(struct takes *k, uint64_t from)
{
	uint64_t at;
	size_t piece;

	for (at = from; at < k->size && !k->full; at += piece) {
		piece = k->size - at < 1 << 16 ? k->size - at : 1 << 16;
		if (!box_feed(k->box, at, 0, k->data + at, piece))
			return;
	}
}

void
sound_file(const uint8_t *data, size_t n, double rate, struct sounds *to)
{
	struct takes k = { .data = data, .size = n, .want = rate, .track =
	    -1 };
	int kind = n >= 12 ? box_kind(data, n) : 0, c, i;
	size_t want;

	memset(to, 0, sizeof(*to));
	k.most = (size_t)(LONGEST * rate);
	if (kind != 0) {
		k.box = box_new(kind);
		k.box->got = take_packet;
		k.box->who = &k;
		k.box->total = n;
		file_read(&k, 0);
		if (k.box->ready && k.box->back) {
			k.box->back = false;
			file_read(&k, box_where(k.box, 0));
		}
		box_end(k.box);
	}
	if (k.tones > 0) {
		for (i = 0; i < k.tones; i++)
			tone_end(&k.tone[i]);
		want = (size_t)ceil(k.wrote * rate - 1e-3);
		if (want > (size_t)k.tone[0].out.n)
			want = (size_t)k.tone[0].out.n;
		if (want > 0 && want * (size_t)k.channels < (size_t)1 << 28)
			to->channels = k.channels;
		for (c = 0; c < to->channels; c++) {
			to->s[c] = malloc(sizeof(float) * want);
			if (to->s[c] == NULL) {
				sounds_free(to);
				break;
			}
			for (i = 0; (size_t)i < want; i++)
				to->s[c][i] = k.tone[c / 2].out.s[i][c % 2];
			to->length = (int)want;
		}
	}
	for (i = 0; i < SOUND_CHANNELS / 2; i++)
		tone_free(&k.tone[i]);
	sound_free(k.s);
	if (k.box != NULL)
		box_free(k.box);
	free(k.pair);
}

void
sounds_free(struct sounds *s)
{
	int c;

	for (c = 0; c < SOUND_CHANNELS; c++)
		free(s->s[c]);
	memset(s, 0, sizeof(*s));
}
