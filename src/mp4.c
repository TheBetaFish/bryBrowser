/* SPDX-License-Identifier: 0BSD */
/* MP4 files: whole ones with tables that say where each piece is, and those in
 * fragments. */
#include "box.h"
#include "film.h"
#include "sound.h"

#include <stdlib.h>

#define PIECES_MOST (1 << 22)
#define NAME(a, b, c, d) ((uint32_t)(a) << 24 | (b) << 16 | (c) << 8 | (d))

struct atom {
	uint32_t name;
	const uint8_t *p;
	size_t n;
};

/* The next one inside of another */
static bool
inside(const uint8_t **p, const uint8_t *end, struct atom *a)
{
	size_t left = (size_t)(end - *p), head = 8;
	uint64_t n;

	if (left < 8)
		return false;
	n = big32(*p);
	a->name = big32(*p + 4);
	if (n == 1) {
		if (left < 16)
			return false;
		n = big64(*p + 8);
		head = 16;
	} else if (n == 0)
		n = left;
	if (n < head || n > left)
		return false;
	a->p = *p + head;
	a->n = (size_t)n - head;
	*p += n;
	return true;
}
#define EACH(a, from, size) struct atom a; const uint8_t *at_##a = (from), \
    *end_##a = at_##a + (size); while (inside(&at_##a, end_##a, &a))

/* ---- What the tracks are ---- */

/* What's in an "esds": a tag, how long it is in 7 bits at a time, and it.
 * Returns what kind it is, and where its head is. */
static int
esds_read(const uint8_t *p, size_t n, const uint8_t **head, size_t *size)
{
	size_t i = 4;
	int kind = 0;

	while (i + 2 < n) {
		int tag = p[i++];
		size_t len = 0;

		while (i < n && p[i] & 128 && len < 1 << 20)
			len = len << 7 | (p[i++] & 127);
		if (i < n)
			len = len << 7 | p[i++];
		if (tag == 3) {
			if (i + 3 > n)
				break;
			len = p[i + 2];
			i += 3 + (len & 128 ? 2 : 0) + (len & 32 ? 2 : 0);
			if (len & 64 && i < n)
				i += (size_t)p[i] + 1;
		} else if (tag == 4) {
			kind = i < n ? p[i] : 0;
			i += 13;
		} else {
			if (tag == 5 && len <= n - i) {
				*head = p + i;
				*size = len;
			}
			i += len;
		}
	}
	return kind;
}

static void
entry_read(struct track *t, const struct atom *e, bool film)
{
	size_t from = film ? 78 : 28;
	int i, version, bits;

	for (i = 0; i < 4; i++)
		t->name[i] = (char)(e->name >> (24 - 8 * i));
	for (i = 0; i < 4; i++)
		if (t->name[i] < ' ' || t->name[i] > 126)
			t->name[i] = '?';
	if (e->n < from)
		return;
	t->film = film;
	if (film) {
		t->w = e->p[24] << 8 | e->p[25];
		t->h = e->p[26] << 8 | e->p[27];
		t->kind = e->name == NAME('v', 'p', '0', '8') ? FILM_VP8 :
		    e->name == NAME('v', 'p', '0', '9') ? FILM_VP9 :
		    e->name == NAME('a', 'v', '0', '1') ? FILM_AV1 : 0;
		EACH(a, e->p + from, e->n - from)
		if (a.name == NAME('a', 'v', '1', 'C')) {
			t->head.n = 0;
			buf_add(&t->head, a.p, a.n);
		}
		return;
	}
	version = e->p[8] << 8 | e->p[9];
	t->channels = e->p[16] << 8 | e->p[17];
	bits = e->p[18] << 8 | e->p[19];
	t->rate = e->p[24] << 8 | e->p[25];
	from += version == 1 ? 16 : version == 2 ? 36 : 0;
	if (e->n < from)
		return;
	if (e->name == NAME('s', 'o', 'w', 't') || e->name == NAME('t', 'w',
	    'o', 's') || e->name == NAME('l', 'p', 'c', 'm')) {
		t->kind = SOUND_PCM;
		t->pcm = (bits == 8 ? PCM_U8 : bits == 24 ? PCM_S24 : bits ==
		    32 ? PCM_S32 : PCM_S16) | (e->name == NAME('t', 'w', 'o',
		    's') ? PCM_SWAPPED : 0);
	} else if (e->name == NAME('a', 'l', 'a', 'w') || e->name == NAME('u',
	    'l', 'a', 'w')) {
		t->kind = SOUND_PCM;
		t->pcm = e->name >> 24 == 'a' ? PCM_ALAW : PCM_ULAW;
	} else if (e->name == NAME('.', 'm', 'p', '3'))
		t->kind = SOUND_MP3;
	EACH(a, e->p + from, e->n - from) {
		if (a.name == NAME('d', 'O', 'p', 's') && a.n >= 11) {
			/* The same as in other files, but with numbers the
			 * other way around */
			uint8_t h[19] = { 'O', 'p', 'u', 's', 'H', 'e', 'a',
			    'd', 1, a.p[1], a.p[3], a.p[2], a.p[7], a.p[6],
			    a.p[5], a.p[4], a.p[9], a.p[8], a.p[10] };

			t->kind = SOUND_OPUS;
			t->rate = 48000;
			t->head.n = 0;
			buf_add(&t->head, h, 19);
			buf_add(&t->head, a.p + 11, a.n - 11);
		} else if (a.name == NAME('d', 'f', 'L', 'a') && a.n >= 8 +
		    34) {
			t->kind = SOUND_FLAC;
			t->head.n = 0;
			buf_add(&t->head, a.p + 8, 34);
			t->rate = (int)(big32(a.p + 18) >> 12);
		} else if (a.name == NAME('e', 's', 'd', 's')) {
			const uint8_t *head = NULL;
			size_t size = 0;

			i = esds_read(a.p, a.n, &head, &size);
			if (i == 0x69 || i == 0x6b)
				t->kind = SOUND_MP3;
			else if ((i == 0x40 || i == 0x67) && head != NULL) {
				t->kind = SOUND_AAC;
				t->head.n = 0;
				buf_add(&t->head, head, size);
			}
		}
	}
}

/* The tables: how long each piece is, how many bytes it has, how many are
 * together, where those start, and which ones need nothing before them */
static void
table_read(struct track *t, const struct atom *all)
{
	struct atom lasts = { 0 }, shift = { 0 }, group = { 0 }, size = { 0 },
	    at = { 0 }, key = { 0 };
	uint32_t n, i, k, one, ngroup, nat, chunk, many;
	int64_t time = 0;
	bool wide = false;

	EACH(a, all->p, all->n) {
		if (a.n < 8)
			continue;
		if (a.name == NAME('s', 't', 't', 's'))
			lasts = a;
		else if (a.name == NAME('c', 't', 't', 's'))
			shift = a;
		else if (a.name == NAME('s', 't', 's', 'c'))
			group = a;
		else if (a.name == NAME('s', 't', 's', 'z') && a.n >= 12)
			size = a;
		else if (a.name == NAME('s', 't', 'c', 'o'))
			at = a;
		else if (a.name == NAME('c', 'o', '6', '4')) {
			at = a;
			wide = true;
		} else if (a.name == NAME('s', 't', 's', 's'))
			key = a;
	}
	if (size.p == NULL || group.p == NULL || at.p == NULL || lasts.p ==
	    NULL)
		return;
	one = big32(size.p + 4);
	n = big32(size.p + 8);
	if (n > PIECES_MOST || (one == 0 && (size.n - 12) / 4 < n))
		return;
	ngroup = big32(group.p + 4);
	nat = big32(at.p + 4);
	if ((group.n - 8) / 12 < ngroup || (at.n - 8) / (wide ? 8 : 4) < nat)
		return;
	t->pieces = xcalloc((size_t)n + 1, sizeof(*t->pieces));
	for (i = 0, k = 0, chunk = 1; k < ngroup && i < n; k++) {
		uint32_t until = k + 1 < ngroup ? big32(group.p + 8 + 12 * (k +
		    1)) : nat + 1, j;

		many = big32(group.p + 8 + 12 * k + 4);
		if (many == 0)
			break;
		for (; chunk < until && chunk <= nat && i < n; chunk++) {
			uint64_t to = wide ? big64(at.p + 8 + 8 * (size_t)(
			    chunk - 1)) : big32(at.p + 8 + 4 * (size_t)(chunk -
			    1));

			for (j = 0; j < many && i < n; j++, i++) {
				t->pieces[i].at = to;
				t->pieces[i].n = one != 0 ? one : big32(size.p
				    + 12 + 4 * (size_t)i);
				t->pieces[i].key = key.p == NULL;
				to += t->pieces[i].n;
			}
		}
	}
	t->npieces = (int)i;
	n = i;
	for (i = 0, k = 0; k < big32(lasts.p + 4) && k < (lasts.n - 8) / 8;
	    k++) {
		uint32_t by = big32(lasts.p + 12 + 8 * (size_t)k);

		for (many = big32(lasts.p + 8 + 8 * (size_t)k); many > 0 && i <
		    n; many--, i++) {
			t->pieces[i].time = time;
			t->pieces[i].lasts = by;
			time += by;
		}
	}
	for (; i < n; i++)
		t->pieces[i].time = time;
	t->so_far = time;
	if (shift.p != NULL)
		for (i = 0, k = 0; k < big32(shift.p + 4) && k < (shift.n -
		    8) / 8; k++)
			for (many = big32(shift.p + 8 + 8 * (size_t)k); many >
			    0 && i < n; many--)
				t->pieces[i++].shift = (int32_t)big32(shift.p +
				    12 + 8 * (size_t)k);
	if (key.p != NULL)
		for (k = 0; k < big32(key.p + 4) && k < (key.n - 8) / 4; k++) {
			i = big32(key.p + 8 + 4 * (size_t)k);
			if (i > 0 && i <= n)
				t->pieces[i - 1].key = true;
		}
}

static void
track_read(struct box *b, const struct atom *all, uint32_t scale)
{
	struct track *t = box_track(b);
	bool film = false, sound = false;
	int64_t wait = 0, from = 0;
	uint32_t i;

	if (t == NULL)
		return;
	t->scale = 1000;
	EACH(a, all->p, all->n) {
		if (a.name == NAME('t', 'k', 'h', 'd') && a.n >= 24)
			t->id = (int)big32(a.p + (a.p[0] == 1 ? 20 : 12));
		else if (a.name == NAME('e', 'd', 't', 's')) {
			EACH(e, a.p, a.n) {
				bool wide = e.n > 0 && e.p[0] == 1;
				size_t size = wide ? 20 : 12;

				if (e.name != NAME('e', 'l', 's', 't') || e.n <
				    8)
					continue;
				/* How long nothing comes, and where it starts
				 * then */
				for (i = 0; i < big32(e.p + 4) && 8 + (i + 1) *
				    size <= e.n; i++) {
					const uint8_t *p = e.p + 8 + i * size;
					int64_t when = wide ? (int64_t)big64(p
					    + 8) : (int32_t)big32(p + 4);

					if (when >= 0) {
						from = when;
						break;
					}
					wait += wide ? (int64_t)big64(p) :
					    big32(p);
				}
			}
		} else if (a.name == NAME('m', 'd', 'i', 'a')) {
			EACH(e, a.p, a.n) {
				if (e.name == NAME('m', 'd', 'h', 'd') && e.n
				    >= 24)
					t->scale = big32(e.p + (e.p[0] == 1 ?
					    20 : 12));
				else if (e.name == NAME('h', 'd', 'l', 'r') &&
				    e.n >= 12) {
					t->aside = big32(e.p + 8) == NAME('a',
					    'u', 'x', 'v');
					film = t->aside || big32(e.p + 8) ==
					    NAME('v', 'i', 'd', 'e') ||
					    big32(e.p + 8) == NAME('p', 'i',
					    'c', 't');
					sound = big32(e.p + 8) == NAME('s',
					    'o', 'u', 'n');
				} else if (e.name == NAME('m', 'i', 'n', 'f') &&
				    (film || sound)) {
					EACH(f, e.p, e.n)
					if (f.name == NAME('s', 't', 'b', 'l'))
					{
						table_read(t, &f);
						EACH(g, f.p, f.n)
						if (g.name == NAME('s', 't',
						    's', 'd') && g.n > 8) {
							EACH(h, g.p + 8, g.n -
							    8) {
								entry_read(t,
								    &h, film);
								break;
							}
						}
					}
				}
			}
		}
	}
	if (t->scale == 0)
		t->scale = 1000;
	t->from = from;
	if (wait > 0 && wait < (int64_t)scale * 100000)
		t->from -= wait * t->scale / scale;
	if (!film && !sound)
		t->kind = 0;
}

static void
moov_read(struct box *b, const struct atom *all)
{
	uint32_t scale = 1000;
	uint64_t length;
	int i;

	EACH(a, all->p, all->n) {
		if (a.name == NAME('m', 'v', 'h', 'd') && a.n >= 32) {
			scale = big32(a.p + (a.p[0] == 1 ? 20 : 12));
			length = a.p[0] == 1 ? big64(a.p + 24) : big32(a.p +
			    16);
			if (scale == 0)
				scale = 1000;
			if (length < (uint64_t)scale * 10000000)
				b->length = (double)length / scale;
		} else if (a.name == NAME('t', 'r', 'a', 'k'))
			track_read(b, &a, scale);
	}
	EACH(m, all->p, all->n)
	if (m.name == NAME('m', 'v', 'e', 'x')) {
		EACH(a, m.p, m.n) {
			if (a.name == NAME('m', 'e', 'h', 'd') && a.n >= 8) {
				length = a.p[0] == 1 && a.n >= 12 ? big64(a.p +
				    4) : big32(a.p + 4);
				if (length < (uint64_t)scale * 10000000)
					b->length = (double)length / scale;
			}
			if (a.name != NAME('t', 'r', 'e', 'x') || a.n < 24)
				continue;
			for (i = 0; i < b->ntracks; i++)
				if (b->tracks[i].id == (int)big32(a.p + 4)) {
					b->tracks[i].usual_lasts = big32(a.p +
					    12);
					b->tracks[i].usual_n = big32(a.p + 16);
					b->tracks[i].usual_flags = big32(a.p +
					    20);
				}
		}
	}
	b->ready = true;
}

/* ---- Fragments ---- */

static void
moof_read(struct box *b, const struct atom *all, uint64_t start)
{
	int i;

	for (i = 0; i < b->ntracks; i++)
		b->tracks[i].npieces = b->tracks[i].next = 0;
	EACH(f, all->p, all->n) {
		struct track *t = NULL;
		uint32_t flags, lasts = 0, n = 0, usual = 0;
		uint64_t base = start, to = start;

		if (f.name != NAME('t', 'r', 'a', 'f'))
			continue;
		EACH(a, f.p, f.n) {
			const uint8_t *p = a.p, *end = a.p + a.n;

			if (a.n < 8)
				continue;
			flags = big32(p) & 0xffffff;
			if (a.name == NAME('t', 'f', 'h', 'd')) {
				for (i = 0; i < b->ntracks; i++)
					if (b->tracks[i].id == (int)big32(p +
					    4))
						t = &b->tracks[i];
				if (t == NULL)
					break;
				lasts = t->usual_lasts;
				n = t->usual_n;
				usual = t->usual_flags;
				p += 8;
#define TAKE(bit, size, what) if (flags & (bit)) { \
	if (end - p < (size)) \
		break; \
	what; \
	p += (size); \
}
				TAKE(1, 8, base = to = big64(p))
				TAKE(2, 4, )
				TAKE(8, 4, lasts = big32(p))
				TAKE(16, 4, n = big32(p))
				TAKE(32, 4, usual = big32(p))
			} else if (t == NULL)
				continue;
			else if (a.name == NAME('t', 'f', 'd', 't'))
				t->so_far = p[0] == 1 && a.n >= 12 ?
				    (int64_t)(big64(p + 4) >> 1 << 1) :
				    big32(p + 4);
			else if (a.name == NAME('t', 'r', 'u', 'n')) {
				uint32_t many = big32(p + 4), first = 0, k;
				size_t size = 4 * (size_t)(!!(flags & 256) +
				    !!(flags & 512) + !!(flags & 1024) +
				    !!(flags & 2048));
				bool has_first = flags & 4;

				p += 8;
				TAKE(1, 4, to = base + (uint64_t)(int64_t)
				    (int32_t)big32(p))
				TAKE(4, 4, first = big32(p))
				if (many > PIECES_MOST - (uint32_t)t->npieces ||
				    (size > 0 && (size_t)(end - p) / size <
				    many) || (size == 0 && many > 65536))
					break;
				t->pieces = xrealloc(t->pieces, ((size_t)
				    t->npieces + many + 1) *
				    sizeof(*t->pieces));
				for (k = 0; k < many; k++) {
					uint32_t l = lasts, m = n, g = k == 0
					    && has_first ? first : usual;
					int32_t shift = 0;

					if (flags & 256)
						l = big32(p), p += 4;
					if (flags & 512)
						m = big32(p), p += 4;
					if (flags & 1024)
						g = big32(p), p += 4;
					if (flags & 2048)
						shift = (int32_t)big32(p), p +=
						    4;
					t->pieces[t->npieces++] =
					    (struct piece){ to, m, shift, l,
					    t->so_far, !(g & 0x10000) };
					t->so_far += l;
					to += m;
				}
			}
#undef TAKE
		}
	}
}

/* An index of the fragments */
static void
sidx_read(struct box *b, const struct atom *a, uint64_t end)
{
	const uint8_t *p = a->p;
	bool wide = a->n > 0 && p[0] == 1;
	size_t head = wide ? 32 : 24;
	uint32_t scale, many, i;
	double time;

	if (a->n < head)
		return;
	scale = big32(p + 8);
	time = wide ? (double)big64(p + 12) : big32(p + 12);
	end += wide ? big64(p + 20) : big32(p + 16);
	many = (uint32_t)p[head - 2] << 8 | p[head - 1];
	if (scale == 0 || (a->n - head) / 12 < many)
		return;
	b->cues = xrealloc(b->cues, sizeof(*b->cues) * (size_t)(b->ncues +
	    (int)many));
	for (i = 0; i < many; i++) {
		uint32_t n = big32(p + head + 12 * i);

		if (n >> 31 || (b->ncues > 0 && time / scale < b->cues[b->ncues
		    - 1].time))
			break;
		b->cues[b->ncues++] = (struct cue){ time / scale, end };
		end += n;
		time += big32(p + head + 12 * i + 4);
	}
	if (b->length == 0 && time / scale < 1e7)
		b->length = time / scale;
}

/* ---- Reading on ---- */

/* The track whose next piece is the first one from here on, or NULL */
static struct track *
first(struct box *b)
{
	struct track *t = NULL;
	int i;

	for (i = 0; i < b->ntracks; i++) {
		struct track *u = &b->tracks[i];

		if (u->kind == 0)
			continue;
		while (u->next < u->npieces && u->pieces[u->next].at < b->at)
			u->next++;
		if (u->next < u->npieces && (t == NULL ||
		    u->pieces[u->next].at < t->pieces[t->next].at))
			t = u;
	}
	return t;
}

size_t
mp4_feed(struct box *b, const uint8_t *p, size_t n)
{
	struct atom a = { 0 };
	uint64_t size;
	size_t head = 8, i;
	struct track *t;

	if (b->lost) {
		b->lost = false;
		if (first(b) != NULL)
			b->end = UINT64_MAX;
		else {
			b->end = b->at;
			for (i = 0; i + 8 <= n; i++)
				if (memcmp(p + i + 4, "moof", 4) == 0)
					break;
			if (i > 0) {
				b->lost = i + 8 > n;
				b->end += i;
				return i;
			}
		}
	}
	if (b->at < b->end) {
		struct piece *q;

again:
		t = first(b);
		if (t == NULL || t->pieces[t->next].at >= b->end) {
			if (b->end == UINT64_MAX)
				return n;
			b->skip = b->end - b->at;
			return 0;
		}
		q = &t->pieces[t->next];
		if (q->at > b->at) {
			b->skip = q->at - b->at;
			return 0;
		}
		if (q->n > PACKET_MOST) {
			b->bad = "One piece of it is far too large";
			return 0;
		}
		if (n < q->n)
			return 0;
		t->next++;
		box_give(b, (int)(t - b->tracks), p, q->n, (double)(q->time +
		    q->shift - t->from) / t->scale, (double)q->lasts /
		    t->scale, q->key);
		if (q->n == 0)
			goto again;
		return q->n;
	}
	if (n < 8)
		return 0;
	size = big32(p);
	a.name = big32(p + 4);
	if (size == 1) {
		if (n < 16)
			return 0;
		size = big64(p + 8);
		head = 16;
	}
	if (size == 0)
		size = a.name == NAME('m', 'd', 'a', 't') ? UINT64_MAX / 2 :
		    head;
	if (size < head || size > UINT64_MAX / 2) {
		b->bad = "This MP4 file is broken";
		return 0;
	}
	if (a.name == NAME('m', 'd', 'a', 't') && b->ready) {
		b->end = b->at + size;
		return head;
	}
	if (a.name != NAME('m', 'o', 'o', 'v') && a.name != NAME('m', 'o', 'o',
	    'f') && a.name != NAME('s', 'i', 'd', 'x')) {
		b->back |= a.name == NAME('m', 'd', 'a', 't');
		b->skip = size;
		return 0;
	}
	if (size > PACKET_MOST) {
		b->bad = "One piece of it is far too large";
		return 0;
	}
	if (n < size)
		return 0;
	a.p = p + head;
	a.n = (size_t)size - head;
	if (a.name == NAME('m', 'o', 'o', 'v')) {
		if (!b->ready)
			moov_read(b, &a);
	} else if (a.name == NAME('m', 'o', 'o', 'f')) {
		if (b->ready)
			moof_read(b, &a, b->at);
	} else if (b->ncues == 0)
		sidx_read(b, &a, b->at + size);
	return (size_t)size;
}

uint64_t
mp4_where(struct box *b, double time)
{
	uint64_t at = UINT64_MAX;
	int i, k;
	double from = time;

	/* In fragments */
	if (b->ncues > 0) {
		at = b->cues[0].at;
		for (i = 0; i < b->ncues && b->cues[i].time <= time; i++)
			at = b->cues[i].at;
		for (i = 0; i < b->ntracks; i++)
			b->tracks[i].next = b->tracks[i].npieces;
		return at;
	}
	/* A picture that needs none before it; and the sound from then on */
	for (k = 0; k < 2; k++)
		for (i = 0; i < b->ntracks; i++) {
			struct track *t = &b->tracks[i];
			int lo = 0, hi = t->npieces;
			double want;

			if (t->film != (k == 0) || t->kind == 0 || t->npieces ==
			    0)
				continue;
			want = from * t->scale + (double)t->from;
			while (hi - lo > 1) {
				int mid = (lo + hi) / 2;

				if ((double)(t->pieces[mid].time) <= want)
					lo = mid;
				else
					hi = mid;
			}
			while (lo > 0 && (!t->pieces[lo].key || (double)(
			    t->pieces[lo].time + t->pieces[lo].shift) > want))
				lo--;
			t->next = lo;
			/* Sound needs the one before, too. */
			if (k == 1 && lo > 0 && t->kind != SOUND_PCM)
				t->next = --lo;
			if (k == 0)
				from = ((double)t->pieces[lo].time -
				    (double)t->from) / t->scale;
			if (t->pieces[lo].at < at)
				at = t->pieces[lo].at;
		}
	return at == UINT64_MAX ? 0 : at;
}
