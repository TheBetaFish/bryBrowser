/* SPDX-License-Identifier: 0BSD */
/* What's the same for all files with sound and films, and the simple ones: Ogg
 * (written from RFC 3533 and RFC 7845), FLAC (RFC 9639), MP3, AAC and WAV. */
#include "box.h"
#include "film.h"
#include "sound.h"

#include <math.h>
#include <stdlib.h>

struct ogg {
	uint32_t serial;
	struct buf part;	/* of a packet that goes on */
	bool torn;		/* its start is missing */
	int heads;		/* packets that say something about the rest */
	int before;		/* for vorbis_long() */
	int64_t now;		/* in samples, or -1 */
	int early;		/* samples that aren't meant */
	struct sound *probe;
	/* What ended on this page, until its number says when that was */
	struct packet *first, **last;
};

static void ogg_free(struct ogg *o);

int
box_kind(const uint8_t *p, size_t n)
{
	int rate, channels, len;
	uint8_t about[2];

	if (n < 12)
		return 0;
	if (big32(p) == 0x1a45dfa3)
		return BOX_WEBM;
	if (memcmp(p, "OggS", 4) == 0)
		return BOX_OGG;
	if (memcmp(p, "fLaC", 4) == 0)
		return BOX_FLAC;
	if (memcmp(p, "RIFF", 4) == 0 && memcmp(p + 8, "WAVE", 4) == 0)
		return BOX_WAV;
	if (memcmp(p, "ID3", 3) == 0 || mp3_head(p, n, &rate, &channels,
	    &len) > 0)
		return BOX_MP3;
	if (aac_head(p, n, &len, about) > 0)
		return BOX_AAC;
	if (memcmp(p + 4, "ftyp", 4) == 0 || memcmp(p + 4, "styp", 4) == 0 ||
	    memcmp(p + 4, "moov", 4) == 0 || memcmp(p + 4, "moof", 4) == 0 ||
	    memcmp(p + 4, "sidx", 4) == 0 || memcmp(p + 4, "free", 4) == 0 ||
	    memcmp(p + 4, "mdat", 4) == 0 || memcmp(p + 4, "wide", 4) == 0)
		return BOX_MP4;
	return 0;
}

struct box *
box_new(int kind)
{
	struct box *b = xcalloc(1, sizeof(*b));

	b->kind = kind;
	b->scale = 0.001;
	return b;
}

void
box_free(struct box *b)
{
	int i;

	if (b == NULL)
		return;
	for (i = 0; i < b->ntracks; i++) {
		buf_free(&b->tracks[i].head);
		buf_free(&b->tracks[i].strip);
		free(b->tracks[i].pieces);
		ogg_free(b->tracks[i].ogg);
	}
	sound_free(b->probe);
	free(b->cues);
	buf_free(&b->hold);
	free(b);
}

struct track *
box_track(struct box *b)
{
	return b->ntracks < TRACKS_MOST ? &b->tracks[b->ntracks++] : NULL;
}

static struct packet *
packet_new(const void *data, size_t n, double time, double lasts, bool key)
{
	struct packet *p = xmalloc(sizeof(*p) + n + 8);

	*p = (struct packet){ .time = time, .lasts = lasts, .key = key, .n =
	    n };
	memcpy(p->data, data, n);
	memset(p->data + n, 0, 8);
	return p;
}

void
box_give(struct box *b, int track, const void *data, size_t n, double time,
    double lasts, bool key)
{
	struct packet *p = packet_new(data, n, time, lasts, key);
	int all;

	if (b->cut > 0 && b->tracks[track].kind == SOUND_OPUS) {
		all = opus_long(data, n) - (int)(b->cut * 48000 + 0.5);
		p->keep = all > 0 ? all : -1;
	}
	b->got(b->who, track, p);
}

/* ---- Ogg ---- */

static void
ogg_drop(struct ogg *o)
{
	while (o->first != NULL) {
		struct packet *p = o->first;

		o->first = p->next;
		free(p);
	}
	o->last = &o->first;
}

static void
ogg_free(struct ogg *o)
{
	if (o == NULL)
		return;
	ogg_drop(o);
	buf_free(&o->part);
	sound_free(o->probe);
	free(o);
}

/* A packet that's whole. The first ones say what the others are. */
static void
ogg_packet(struct track *t, const uint8_t *p, size_t n)
{
	struct ogg *o = t->ogg;
	struct packet *q;
	int len = 0, count;
	uint64_t first;
	bool counts;

	if (o->heads > 0) {
		o->heads--;
		if (t->kind == SOUND_VORBIS) {
			/* As WebM has them: all in one, lengths first */
			if (t->head.n == 0) {
				buf_char(&t->head, 2);
				t->pcm = 1;	/* where the lengths end */
			}
			if (o->heads > 0) {
				struct buf l = { 0 };
				size_t k = n;

				buf_add(&l, t->head.p, (size_t)t->pcm);
				for (; k >= 255; k -= 255)
					buf_char(&l, (char)255);
				buf_char(&l, (char)k);
				k = l.n;
				buf_add(&l, t->head.p + t->pcm, t->head.n -
				    (size_t)t->pcm);
				t->pcm = (int)k;
				buf_free(&t->head);
				t->head = l;
			}
			buf_add(&t->head, p, n);
			if (o->heads == 0) {
				o->probe = sound_new(t->kind, 0, 0, 0,
				    (uint8_t *)t->head.p, t->head.n);
				if (o->probe == NULL)
					t->kind = 0;
				else {
					t->rate = o->probe->rate;
					t->channels = o->probe->channels;
				}
			}
		} else if (t->kind == SOUND_FLAC && t->head.n == 0)
			buf_add(&t->head, p, n);
		return;
	}
	if (t->kind == 0 || t->rate == 0)
		return;
	if (t->kind == SOUND_VORBIS)
		len = vorbis_long(o->probe->own, p, n, &o->before);
	else if (t->kind == SOUND_OPUS)
		len = opus_long(p, n);
	else if (flac_head(p, n, &count, &first, &counts))
		len = count;
	q = packet_new(p, n, 0, len, true);
	*o->last = q;
	o->last = &q->next;
}

static struct track *
ogg_begin(struct box *b, uint32_t serial, const uint8_t *p, size_t n)
{
	struct track *t = box_track(b);
	struct ogg *o;

	if (t == NULL)
		return NULL;
	o = t->ogg = xcalloc(1, sizeof(*o));
	o->serial = serial;
	o->last = &o->first;
	t->id = b->ntracks;
	if (n >= 30 && memcmp(p, "\1vorbis", 7) == 0) {
		t->kind = SOUND_VORBIS;
		strcpy(t->name, "vorbis");
		o->heads = 3;
	} else if (n >= 19 && memcmp(p, "OpusHead", 8) == 0) {
		t->kind = SOUND_OPUS;
		strcpy(t->name, "opus");
		t->rate = 48000;
		t->channels = p[9];
		o->early = p[10] | p[11] << 8;
		buf_add(&t->head, p, n);
		o->heads = 2;
	} else if (n >= 51 && memcmp(p, "\177FLAC", 5) == 0) {
		t->kind = SOUND_FLAC;
		strcpy(t->name, "flac");
		buf_add(&t->head, p + 9, n - 9);
		t->rate = (int)(big32(p + 27) >> 12);
		t->channels = (p[29] >> 1 & 7) + 1;
		o->heads = 1 + (p[7] << 8 | p[8]);
	} else {
		if (n >= 7 && memcmp(p, "\200theora", 7) == 0)
			strcpy(t->name, "theora");
		o->heads = 1 << 30;
	}
	return t;
}

static size_t
ogg_feed(struct box *b, const uint8_t *p, size_t n)
{
	size_t size = 27, at, i, from;
	uint32_t serial;
	int64_t when;
	struct track *t = NULL;
	struct ogg *o;
	struct packet *q;
	int64_t sum = 0, now;
	int k;

	if (n < 27)
		return 0;
	if (memcmp(p, "OggS", 4) != 0 || p[4] != 0) {
		for (i = 1; i + 4 <= n && memcmp(p + i, "OggS", 4) != 0; i++)
			;
		return i;
	}
	size += p[26];
	if (n < size)
		return 0;
	for (i = 0; i < p[26]; i++)
		size += p[27 + i];
	if (n < size)
		return 0;
	at = 27 + (size_t)p[26];
	when = (int64_t)((uint64_t)little32(p + 10) << 32 | little32(p + 6));
	serial = little32(p + 14);
	for (k = 0; k < b->ntracks; k++)
		if (b->tracks[k].ogg->serial == serial)
			t = &b->tracks[k];
	if (t == NULL) {
		if (!(p[5] & 2) || b->ready || (t = ogg_begin(b, serial, p +
		    at, size - at)) == NULL)
			return size;
	}
	o = t->ogg;
	if (!(p[5] & 1)) {
		o->part.n = 0;
		o->torn = false;
	} else if (o->part.n == 0)
		o->torn = true;
	for (i = 0, from = at; i < p[26]; i++) {
		at += p[27 + i];
		if (p[27 + i] == 255)
			continue;
		if (o->torn)
			;
		else if (o->part.n > 0) {
			buf_add(&o->part, p + from, at - from);
			ogg_packet(t, (uint8_t *)o->part.p, o->part.n);
		} else
			ogg_packet(t, p + from, at - from);
		o->part.n = 0;
		o->torn = false;
		from = at;
	}
	if (at > from && o->part.n + at - from < PACKET_MOST)
		buf_add(&o->part, p + from, at - from);
	if (!b->ready) {
		for (k = 0; k < b->ntracks; k++)
			if (b->tracks[k].ogg->heads > 0 && b->tracks[k].kind !=
			    0)
				break;
		b->ready = k == b->ntracks && !(p[5] & 2);
		for (k = 0; k < b->ntracks; k++)
			b->ready |= b->tracks[k].kind != 0 &&
			    b->tracks[k].ogg->first != NULL;
	}
	if (when == -1 || o->first == NULL)
		return size;
	for (q = o->first; q != NULL; q = q->next)
		sum += (int64_t)q->lasts;
	now = o->now;
	if (now < 0 || when - sum > now + 2)
		now = when - sum;	/* the first one, or some are missing */
	o->now = when;
	while ((q = o->first) != NULL) {
		int64_t lasts = (int64_t)q->lasts;

		o->first = q->next;
		q->next = NULL;
		/* The last page can say that not all of it is meant. */
		if (p[5] & 4 && now + lasts > when)
			q->keep = now >= when ? -1 : (int)(when - now);
		q->time = (double)(now - o->early) / t->rate;
		q->lasts = (double)lasts / t->rate;
		now += lasts;
		b->got(b->who, (int)(t - b->tracks), q);
	}
	o->last = &o->first;
	return size;
}

/* ---- AAC ---- */

enum { AAC_LONG = 1024 };

static size_t
aac_feed(struct box *b, const uint8_t *p, size_t n)
{
	int head, next, size, count = 0;
	uint8_t about[2], other[2];
	struct track *t;
	struct sound *s;
	size_t i;

	if (n < 7)
		return 0;
	size = aac_head(p, n, &head, about);
	if (size > 0 && n < (size_t)size + (b->end ? 0 : 7))
		return 0;
	/* It's only one if another one follows, that's alike. */
	if (size == 0 || size <= head || (n >= (size_t)size + 7 && (aac_head(
	    p + size, n - (size_t)size, &next, other) == 0 || memcmp(about,
	    other, 2) != 0))) {
		for (i = 1; i + 7 <= n && aac_head(p + i, n - i, &next,
		    other) == 0; i++)
			;
		return i;
	}
	if (!b->ready) {
		t = box_track(b);
		if (t == NULL)
			return 0;
		s = sound_new(SOUND_AAC, 0, 0, 0, about, 2);
		if (s == NULL) {
			b->bad = "This AAC file is broken";
			return 0;
		}
		t->id = 1;
		t->kind = SOUND_AAC;
		strcpy(t->name, "aac");
		t->rate = s->rate;
		t->channels = s->channels;
		sound_free(s);
		buf_add(&t->head, about, 2);
		b->base = b->at;
		b->ready = true;
		/* How long it is can only be guessed, from those that are
		 * there. */
		for (i = 0; i + 7 <= n && (next = aac_head(p + i, n - i,
		    &next, other)) > 0; i += (size_t)next)
			count++;
		b->rate = (int)((double)i / count * t->rate / AAC_LONG) + 1;
		if (b->total > b->base)
			b->length = (double)(b->total - b->base) / b->rate;
	}
	t = &b->tracks[0];
	if (b->lost) {
		b->lost = false;
		b->count = (uint64_t)(b->lost_at * t->rate / AAC_LONG);
	}
	b->got(b->who, 0, packet_new(p + head, (size_t)(size - head),
	    (double)b->count * AAC_LONG / t->rate, (double)AAC_LONG / t->rate,
	    true));
	b->count++;
	return (size_t)size;
}

/* ---- MP3 ---- */

static size_t
mp3_feed(struct box *b, const uint8_t *p, size_t n)
{
	int rate, channels, len, size, again;
	uint8_t about[2];
	struct track *t;
	struct packet *q;
	size_t i, at;
	int64_t left;

	if (n < 10)
		return 0;
	if (memcmp(p, "ID3", 3) == 0) {
		b->skip = 10 + ((size_t)(p[6] & 127) << 21 | (size_t)(p[7] &
		    127) << 14 | (size_t)(p[8] & 127) << 7 | (p[9] & 127)) +
		    (p[5] & 16 ? 10 : 0);
		return 0;
	}
	/* Those can be before AAC, too. */
	if (!b->ready && aac_head(p, n, &len, about) > 0) {
		b->kind = BOX_AAC;
		return aac_feed(b, p, n);
	}
	size = mp3_head(p, n, &rate, &channels, &len);
	if (size > 0 && n < (size_t)size + (b->end ? 0 : 4))
		return 0;
	/* It's only one if another one follows. */
	if (size == 0 || (b->count == 0 && mp3_head(p + size, n - (size_t)size,
	    &again, &again, &again) == 0)) {
		for (i = 1; i + 4 <= n && mp3_head(p + i, n - i, &rate,
		    &channels, &len) == 0; i++)
			;
		return i;
	}
	if (!b->ready) {
		t = box_track(b);
		if (t == NULL)
			return 0;
		t->id = 1;
		t->kind = SOUND_MP3;
		strcpy(t->name, "mp3");
		t->rate = rate;
		t->channels = channels;
		b->rate = (int)((int64_t)size * rate / len);
		b->base = b->at;
		b->ready = true;
		if (b->total > b->base)
			b->length = (double)(b->total - b->base) / b->rate;
		/* The first one may be silent, and say how many there are. */
		at = 4 + (rate >= 32000 ? (channels == 1 ? 17 : 32) :
		    channels == 1 ? 9 : 17);
		if ((size_t)size >= at + 120 && (memcmp(p + at, "Xing", 4) == 0
		    || memcmp(p + at, "Info", 4) == 0)) {
			uint32_t has = big32(p + at + 4);
			const uint8_t *q = p + at + 8;

			if (has & 1) {
				b->frames = big32(q);
				b->length = (double)b->frames * len / rate;
				q += 4;
			}
			if (has & 2)
				q += 4;
			if (has & 4) {
				memcpy(b->toc, q, 100);
				b->has_toc = true;
				q += 100;
			}
			if (has & 8)
				q += 4;
			/* The program that made it can say how much isn't
			 * meant, at the start and at the end. */
			if (q + 24 <= p + size && q[0] >= 'A' && q[0] <=
			    'z') {
				int early = q[21] << 4 | q[22] >> 4, late =
				    (q[22] & 15) << 8 | q[23];

				t->late = (early + 529.0) / rate;
				if (b->frames > 0)
					b->length -= (double)(early + late) /
					    rate;
			}
			b->base = b->at + (uint64_t)size;
			return (size_t)size;
		}
	}
	t = &b->tracks[0];
	if (b->lost) {
		b->lost = false;
		b->count = (uint64_t)(b->lost_at * t->rate / len);
	}
	q = packet_new(p, (size_t)size, (double)b->count * len / t->rate -
	    t->late, (double)len / t->rate, true);
	/* Silence that was only added at the end */
	if (b->frames > 0) {
		left = (int64_t)(b->length * t->rate + 0.5) - (int64_t)(q->time
		    * t->rate + (q->time < 0 ? -0.5 : 0.5));
		if (left < len)
			q->keep = left > 0 ? (int)left : -1;
	}
	b->got(b->who, 0, q);
	b->count++;
	return (size_t)size;
}

/* ---- FLAC ---- */

static size_t
flac_feed(struct box *b, const uint8_t *p, size_t n)
{
	struct track *t;
	uint64_t first, next;
	int len, len2;
	bool counts, last;
	size_t i, k;
	uint16_t sum;

	if (!b->ready) {
		if (!b->begun) {
			if (n < 42)
				return 0;
			if (memcmp(p, "fLaC", 4) != 0 || (p[4] & 127) != 0) {
				b->bad = "It's no FLAC file";
				return 0;
			}
			t = box_track(b);
			t->id = 1;
			t->kind = SOUND_FLAC;
			strcpy(t->name, "flac");
			buf_add(&t->head, p, 42);
			t->rate = (int)(big32(p + 18) >> 12);
			t->channels = (p[20] >> 1 & 7) + 1;
			if (t->rate == 0) {
				b->bad = "It's no FLAC file";
				return 0;
			}
			b->length = (double)((uint64_t)(p[21] & 15) << 32 |
			    big32(p + 22)) / t->rate;
			b->begun = true;
			b->ready = p[4] >> 7;
			b->base = b->at + 42;
			return 42;
		}
		if (n < 4)
			return 0;
		last = p[0] >> 7;
		b->skip = 4 + (big32(p) & 0xffffff);
		b->base = b->at + b->skip;
		b->ready = last;
		return 0;
	}
	t = &b->tracks[0];
	k = (size_t)flac_head(p, n, &len, &first, &counts);
	if (k == 0) {
		if (n < 32)
			return 0;
		for (i = 1; i + 16 < n && !(p[i] == 0xff && flac_head(p + i, n
		    - i, &len, &first, &counts)); i++)
			;
		return i;
	}
	/* It ends where another one starts and the sum fits; the sum of all
	 * with itself after it is 0. */
	sum = flac_sum(0, p, k);
	for (i = k; ; i++) {
		if (i >= 2 && sum == 0 && (i == n ? b->end != 0 : i + 16 <= n ?
		    flac_head(p + i, n - i, &len2, &next, &counts) > 0 :
		    b->end != 0))
			break;
		if (i >= n) {
			if (b->end != 0 || n > PACKET_MOST / 2)
				return n;
			return 0;
		}
		sum = flac_sum(sum, p + i, 1);
	}
	if (!counts)
		first *= (uint64_t)(b->rate > 0 ? b->rate : len);
	if (b->rate == 0)
		b->rate = len;
	b->got(b->who, 0, packet_new(p, i, (double)first / t->rate, (double)len
	    / t->rate, true));
	return i;
}

/* ---- WAV ---- */

static size_t
wav_feed(struct box *b, const uint8_t *p, size_t n)
{
	struct track *t = &b->tracks[0];
	uint32_t size;
	int kind, bits, one;

	if (!b->begun) {
		if (n < 12)
			return 0;
		b->begun = true;
		return 12;
	}
	if (!b->ready) {
		if (n < 8)
			return 0;
		size = little32(p + 4);
		if (memcmp(p, "fmt ", 4) == 0 && size >= 16 && size < 4096) {
			if (n < 8 + (size_t)size)
				return 0;
			if (b->ntracks > 0)
				goto broken;
			t = box_track(b);
			kind = p[8] | p[9] << 8;
			t->channels = p[10] | p[11] << 8;
			t->rate = (int)(little32(p + 12) & 0xfffff);
			bits = p[22] | p[23] << 8;
			if (kind == 0xfffe && size >= 40)
				kind = p[32] | p[33] << 8;
			t->id = 1;
			strcpy(t->name, "1");
			t->pcm = kind == 1 ? (bits == 8 ? PCM_U8 : bits == 16 ?
			    PCM_S16 : bits == 24 ? PCM_S24 : bits == 32 ?
			    PCM_S32 : -1) : kind == 3 ? (bits == 32 ? PCM_F32 :
			    bits == 64 ? PCM_F64 : -1) : kind == 6 ? PCM_ALAW :
			    kind == 7 ? PCM_ULAW : -1;
			t->kind = t->pcm >= 0 ? SOUND_PCM : 0;
			b->rate = t->channels * bits / 8;
			if (t->rate == 0 || b->rate == 0 || t->channels >
			    SOUND_CHANNELS)
				goto broken;
			b->skip = 8 + (uint64_t)size + (size & 1);
			return 0;
		}
		if (memcmp(p, "data", 4) != 0) {
			b->skip = 8 + (uint64_t)size + (size & 1);
			return 0;
		}
		if (b->ntracks == 0)
			goto broken;
		b->base = b->at + 8;
		b->end = b->base + size;
		if (b->total > 0 && (size == 0 || b->end > b->total))
			b->end = b->total;
		b->length = (double)(b->end - b->base) / b->rate / t->rate;
		b->ready = true;
		return 8;
	}
	one = b->rate * (t->rate / 50 + 1);
	if (b->at < b->base)
		return b->base - b->at < n ? (size_t)(b->base - b->at) : n;
	if (b->at >= b->end)
		return n;
	if ((b->at - b->base) % (uint64_t)b->rate != 0) {
		size_t off = (size_t)b->rate - (size_t)((b->at - b->base) %
		    (uint64_t)b->rate);

		return off < n ? off : 0;
	}
	if (b->end - b->at < (uint64_t)one)
		one = (int)(b->end - b->at);
	if (n < (size_t)one)
		return 0;
	b->got(b->who, 0, packet_new(p, (size_t)one, (double)((b->at - b->base)
	    / (uint64_t)b->rate) / t->rate, (double)(one / b->rate) / t->rate,
	    true));
	return (size_t)one;
broken:
	b->bad = "This WAV file is broken";
	return 0;
}

/* ---- For all ---- */

static size_t
feed(struct box *b, const uint8_t *p, size_t n)
{
	switch (b->kind) {
	case BOX_WEBM:
		return webm_feed(b, p, n);
	case BOX_MP4:
		return mp4_feed(b, p, n);
	case BOX_OGG:
		return ogg_feed(b, p, n);
	case BOX_MP3:
		return mp3_feed(b, p, n);
	case BOX_AAC:
		return aac_feed(b, p, n);
	case BOX_FLAC:
		return flac_feed(b, p, n);
	default:
		return wav_feed(b, p, n);
	}
}

static void
work(struct box *b)
{
	while (b->bad == NULL) {
		size_t n = b->hold.n - b->used, k;

		if (b->skip > 0) {
			k = b->skip < n ? (size_t)b->skip : n;
			b->skip -= k;
			b->used += k;
			b->at += k;
			if (b->skip > 0)
				break;
			n -= k;
		}
		if (n == 0)
			break;
		k = feed(b, (uint8_t *)b->hold.p + b->used, n);
		if (k > n)
			k = n;
		b->used += k;
		b->at += k;
		if (k == 0 && b->skip == 0)
			break;
	}
	if (b->used > 0) {
		memmove(b->hold.p, b->hold.p + b->used, b->hold.n - b->used);
		b->hold.n -= b->used;
		b->used = 0;
	}
}

bool
box_feed(struct box *b, uint64_t at, double time, const void *data, size_t n)
{
	int i;

	if (at != b->at + b->hold.n) {
		b->hold.n = 0;
		b->skip = 0;
		b->at = at;
		b->lost = true;
		b->lost_at = time >= 0 && time < 1e8 ? time : 0;
		b->end = b->kind == BOX_WAV ? b->end : 0;
		for (i = 0; i < b->ntracks; i++)
			if (b->tracks[i].ogg != NULL) {
				ogg_drop(b->tracks[i].ogg);
				b->tracks[i].ogg->part.n = 0;
				b->tracks[i].ogg->torn = true;
				b->tracks[i].ogg->now = -1;
				b->tracks[i].ogg->before = 0;
			}
	}
	/* What's only to be skipped needn't be kept. */
	if (b->hold.n == 0 && b->skip > 0) {
		size_t k = b->skip < n ? (size_t)b->skip : n;

		b->skip -= k;
		b->at += k;
		data = (const char *)data + k;
		n -= k;
	}
	if (n > 0 && b->bad == NULL) {
		buf_add(&b->hold, data, n);
		work(b);
		if (b->hold.n > PACKET_MOST * 2)
			b->bad = "One piece of it is far too large";
	}
	return b->bad == NULL;
}

void
box_end(struct box *b)
{
	if (b->kind == BOX_FLAC || b->kind == BOX_MP3 || b->kind == BOX_AAC) {
		b->end = 1;
		work(b);
		b->end = 0;
	}
}

uint64_t
box_wants(const struct box *b)
{
	if (b->kind == BOX_OGG && b->length == 0)
		return b->total > 65537 ? b->total - 65536 : b->total > 0;
	return b->kind == BOX_WEBM && b->ncues == 0 ? b->cues_at : 0;
}

void
box_tail(struct box *b, const uint8_t *p, size_t n)
{
	size_t i;
	int k;

	if (b->kind == BOX_WEBM)
		webm_cues(b, p, n);
	for (i = 0; b->kind == BOX_OGG && i + 27 <= n; i++) {
		int64_t when;

		if (memcmp(p + i, "OggS", 4) != 0)
			continue;
		when = (int64_t)((uint64_t)little32(p + i + 10) << 32 |
		    little32(p + i + 6));
		for (k = 0; k < b->ntracks; k++) {
			struct track *t = &b->tracks[k];

			if (t->ogg != NULL && t->ogg->serial == little32(p + i
			    + 14) && t->rate > 0 && when > 0) {
				double l = (double)(when - t->ogg->early) /
				    t->rate;

				if (l > b->length && l < 1e7)
					b->length = l;
			}
		}
	}
}

uint64_t
box_where(struct box *b, double time)
{
	double part = b->length > 0 ? time / b->length : 0;
	uint64_t at = b->base, most = b->total > b->base ? b->total - b->base :
	    0;
	int i;

	if (time <= 0 && b->kind != BOX_MP4)
		return b->kind == BOX_OGG ? 0 : b->base;
	if (part > 1)
		part = 1;
	switch (b->kind) {
	case BOX_WEBM:
		if (b->ncues == 0)
			return at + (uint64_t)(part * (double)most);
		for (i = 0; i < b->ncues && b->cues[i].time <= time; i++)
			at = b->cues[i].at;
		return at;
	case BOX_MP4:
		return mp4_where(b, time);
	case BOX_WAV:
		at += (uint64_t)(time * b->tracks[0].rate) * (uint64_t)b->rate;
		return at < b->end ? at : b->end;
	case BOX_AAC:
	case BOX_MP3:
		if (b->has_toc) {
			double x = part * 100;

			i = x >= 99 ? 99 : (int)x;
			x -= i;
			x = b->toc[i] + x * ((i < 99 ? b->toc[i + 1] : 256) -
			    b->toc[i]);
			return at + (uint64_t)(x / 256 * (double)most);
		}
		return at + (uint64_t)(time * b->rate);
	default:
		/* A guess; the player goes back more if it was too late. */
		return at + (uint64_t)(part * (double)most);
	}
}
