/* SPDX-License-Identifier: 0BSD */
/* WebM and Matroska files, written from RFC 9559 and RFC 8794. */
#include "box.h"
#include "film.h"
#include "sound.h"

#include <stdlib.h>

/* The names of what's needed */
enum {
	EBML = 0x1a45dfa3, SEGMENT = 0x18538067, INFO = 0x1549a966, SCALE =
	    0x2ad7b1, LENGTH = 0x4489, TRACKS = 0x1654ae6b, TRACK = 0xae,
	NUMBER = 0xd7, TYPE = 0x83, CODEC = 0x86, HEAD = 0x63a2, LATE = 0x56aa,
	USUAL = 0x23e383, FILM = 0xe0, WIDTH = 0xb0, HEIGHT = 0xba, SOUND =
	    0xe1, RATE = 0xb5, CHANNELS = 0x9f, DEPTH = 0x6264, CODINGS =
	    0x6d80, CODING = 0x6240, PACKED = 0x5034, PACK_HOW = 0x4254,
	PACK_WITH = 0x4255, CUES = 0x1c53bb6b, CUE = 0xbb, CUE_TIME = 0xb3,
	CUE_PLACE = 0xb7, CUE_AT = 0xf1, CLUSTER = 0x1f43b675, STAMP = 0xe7,
	SIMPLE = 0xa3, GROUP = 0xa0, BLOCK = 0xa1, LASTS = 0x9b, BACK = 0xfb,
	CUT = 0x75a2, WHERE = 0x114d9b74, PLACE = 0x4dbb, PLACE_ID = 0x53ab,
	PLACE_AT = 0x53ac,
};
#define UNKNOWN UINT64_MAX

struct piece_of {
	uint32_t id;
	const uint8_t *p;
	uint64_t n;
};

/* A number that says itself how long it is, in the bits above it. 0 bytes: it
 * isn't all there, -1: that's none. */
static int
number(const uint8_t *p, size_t n, bool whole, uint64_t *v)
{
	int len, i;

	if (n == 0)
		return 0;
	if (p[0] == 0)
		return -1;
	len = __builtin_clz((unsigned)p[0]) - 23;
	if ((size_t)len > n)
		return 0;
	*v = whole ? p[0] : p[0] & (0xffu >> len);
	for (i = 1; i < len; i++)
		*v = *v << 8 | p[i];
	if (!whole && *v == (1ull << 7 * len) - 1)
		*v = UNKNOWN;
	return len;
}

/* How long the head of the next element is; as above */
static int
head(const uint8_t *p, size_t n, struct piece_of *e)
{
	uint64_t id;
	int a = number(p, n, true, &id), b;

	if (a <= 0 || a > 4)
		return a > 4 ? -1 : a;
	b = number(p + a, n - (size_t)a, false, &e->n);
	if (b <= 0)
		return b;
	e->id = (uint32_t)id;
	e->p = p + a + b;
	return a + b;
}

/* The next one inside of another */
static bool
inside(const uint8_t **p, const uint8_t *end, struct piece_of *e)
{
	int n = head(*p, (size_t)(end - *p), e);

	if (n <= 0 || e->n > (uint64_t)(end - *p - n))
		return false;
	*p = e->p + e->n;
	return true;
}
#define EACH(e, of) struct piece_of e; const uint8_t *at_##e = (of).p, \
    *end_##e = at_##e + (of).n; while (inside(&at_##e, end_##e, &e))

static uint64_t
whole(const struct piece_of *e)
{
	uint64_t v = 0, i;

	for (i = 0; i < e->n && i < 8; i++)
		v = v << 8 | e->p[i];
	return v;
}

static double
real(const struct piece_of *e)
{
	uint64_t v = whole(e);
	uint32_t w = (uint32_t)v;
	double d = 0;
	float f;

	if (e->n == 4) {
		memcpy(&f, &w, 4);
		d = f;
	} else if (e->n == 8)
		memcpy(&d, &v, 8);
	return d > 0 && d < 1e15 ? d : 0;
}

/* ---- What it says about its tracks ---- */

static bool
name_is(const struct piece_of *e, const char *name)
{
	size_t n = (size_t)e->n;

	while (n > 0 && e->p[n - 1] == 0)
		n--;
	return n == strlen(name) && memcmp(e->p, name, n) == 0;
}

static void
track_read(struct box *b, struct piece_of all)
{
	struct track *t = box_track(b);
	int depth = 16;
	struct piece_of codec = { 0 };
	size_t i;

	if (t == NULL)
		return;
	t->channels = 1;
	t->rate = 8000;
	EACH(e, all) {
		if (e.id == NUMBER)
			t->id = (int)whole(&e);
		else if (e.id == TYPE)
			t->film = whole(&e) == 1;
		else if (e.id == CODEC)
			codec = e;
		else if (e.id == HEAD) {
			t->head.n = 0;
			buf_add(&t->head, e.p, (size_t)e.n);
		} else if (e.id == LATE)
			t->late = (double)whole(&e) / 1e9;
		else if (e.id == USUAL)
			t->usual = (double)whole(&e) / 1e9;
		else if (e.id == FILM) {
			EACH(f, e) {
				if (f.id == WIDTH)
					t->w = (int)(whole(&f) & 0xffff);
				else if (f.id == HEIGHT)
					t->h = (int)(whole(&f) & 0xffff);
			}
		} else if (e.id == SOUND) {
			EACH(f, e) {
				if (f.id == RATE)
					t->rate = real(&f) < 768000 ?
					    (int)real(&f) : 0;
				else if (f.id == CHANNELS)
					t->channels = (int)(whole(&f) & 0xff);
				else if (f.id == DEPTH)
					depth = (int)(whole(&f) & 0xff);
			}
		} else if (e.id == CODINGS) {
			EACH(f, e)
			if (f.id == CODING) {
				EACH(g, f)
				if (g.id == PACKED) {
					uint64_t how = 0;

					t->strip.n = 0;
					EACH(h, g) {
						if (h.id == PACK_HOW)
							how = whole(&h);
						else if (h.id == PACK_WITH)
							buf_add(&t->strip, h.p,
							    (size_t)h.n);
					}
					t->stripped = how == 3;
					if (how != 3)
						codec.p = NULL;
				} else if (g.id == 0x5035)
					codec.p = NULL;	/* it's secret */
			}
		}
	}
	if (codec.p == NULL)
		return;
	for (i = 0; i < codec.n && i < sizeof(t->name) - 1 && codec.p[i] > ' '
	    && codec.p[i] < 127; i++)
		t->name[i] = (char)codec.p[i];
	t->kind = name_is(&codec, "V_VP8") ? FILM_VP8 : name_is(&codec,
	    "V_VP9") ? FILM_VP9 : name_is(&codec, "V_AV1") ? FILM_AV1 : name_is(&codec, "A_OPUS") ? SOUND_OPUS :
	    name_is(&codec, "A_VORBIS") ? SOUND_VORBIS : name_is(&codec,
	    "A_FLAC") ? SOUND_FLAC : name_is(&codec, "A_MPEG/L3") ? SOUND_MP3 :
	    name_is(&codec, "A_AAC") ? SOUND_AAC : strncmp(t->name, "A_PCM",
	    5) == 0 ? SOUND_PCM : 0;
	if (t->kind == SOUND_OPUS && !t->film)
		t->rate = 48000;
	if (t->kind == SOUND_PCM && !t->film)
		t->pcm = name_is(&codec, "A_PCM/FLOAT/IEEE") ? (depth == 64 ?
		    PCM_F64 : PCM_F32) : (depth == 8 ? PCM_U8 : depth == 24 ?
		    PCM_S24 : depth == 32 ? PCM_S32 : PCM_S16) |
		    (name_is(&codec, "A_PCM/INT/BIG") ? PCM_SWAPPED : 0);
}

static void
cues_read(struct box *b, struct piece_of all)
{
	int room = b->ncues;

	b->ncues = 0;
	EACH(e, all) {
		struct cue c = { 0, 0 };

		if (e.id != CUE)
			continue;
		EACH(f, e) {
			if (f.id == CUE_TIME)
				c.time = (double)whole(&f) * b->scale;
			else if (f.id == CUE_PLACE) {
				EACH(g, f)
				if (g.id == CUE_AT)
					c.at = b->base + whole(&g);
			}
		}
		if (c.at == 0 || (b->ncues > 0 && c.time < b->cues[b->ncues -
		    1].time))
			continue;
		if (b->ncues == room) {
			room = room * 2 + 64;
			b->cues = xrealloc(b->cues, sizeof(c) * (size_t)room);
		}
		b->cues[b->ncues++] = c;
	}
}

/* ---- What's played ---- */

static void
one(struct box *b, int track, const uint8_t *p, size_t n, double time,
    double lasts, bool key)
{
	struct track *t = &b->tracks[track];

	if (t->stripped && t->strip.n > 0) {
		struct buf all = { 0 };

		buf_add(&all, t->strip.p, t->strip.n);
		buf_add(&all, p, n);
		box_give(b, track, all.p, all.n, time, lasts, key);
		buf_free(&all);
	} else
		box_give(b, track, p, n, time, lasts, key);
}

static void
block(struct box *b, const uint8_t *p, uint64_t len, double lasts, int key)
{
	uint64_t id, v;
	size_t n = (size_t)len, sizes[256], sum = 0;
	int k = number(p, n, false, &id), i, many = 1, how;
	double time;

	if (k <= 0 || n < (size_t)k + 3)
		return;
	for (i = 0; i < b->ntracks && (uint64_t)b->tracks[i].id != id; i++)
		;
	if (i == b->ntracks || b->tracks[i].kind == 0)
		return;
	time = b->now + (double)(int16_t)(p[k] << 8 | p[k + 1]) * b->scale -
	    b->tracks[i].late;
	how = p[k + 2] >> 1 & 3;
	if (key < 0)
		key = p[k + 2] >> 7;
	p += k + 3;
	n -= (size_t)k + 3;
	if (lasts == 0)
		lasts = b->tracks[i].usual;
	/* Several small ones can be in one block. */
	if (how != 0) {
		if (n == 0)
			return;
		many = *p++ + 1;
		n--;
		for (k = 0; k < many - 1; k++) {
			sizes[k] = 0;
			if (how == 1) {
				do {
					if (n == 0)
						return;
					sizes[k] += *p;
					n--;
				} while (*p++ == 255);
			} else if (how == 3) {
				int l = number(p, n, false, &v);

				if (l <= 0)
					return;
				p += l;
				n -= (size_t)l;
				/* After the first, how much it differs */
				if (k == 0)
					sizes[0] = (size_t)v;
				else
					sizes[k] = sizes[k - 1] + (size_t)v -
					    (((size_t)1 << (7 * l - 1)) - 1);
			} else
				sizes[k] = n / (size_t)many;
			if (sizes[k] > PACKET_MOST)
				return;
			sum += sizes[k];
		}
		if (sum > n)
			return;
	}
	if (many == 1)
		one(b, i, p, n, time, lasts, key);
	else
		for (k = 0; k < many; k++) {
			size_t size = k < many - 1 ? sizes[k] : n;

			one(b, i, p, size, time + k * lasts, lasts, key);
			p += size;
			n -= size;
		}
}

/* From cues_at on: where what is */
void
webm_cues(struct box *b, const uint8_t *p, size_t n)
{
	struct piece_of e;
	int k = head(p, n, &e);

	if (k <= 0 || e.id != CUES || e.n > n - (size_t)k)
		return;
	e.p = p + k;
	cues_read(b, e);
}

size_t
webm_feed(struct box *b, const uint8_t *p, size_t n)
{
	struct piece_of e;
	int k;
	size_t i;

	if (b->lost) {
		for (i = 0; i + 4 <= n; i++)
			if (big32(p + i) == CLUSTER) {
				b->lost = false;
				break;
			}
		if (i > 0 || b->lost)
			return i;
	}
	k = head(p, n, &e);
	if (k < 0) {
		b->lost = true;
		return 1;
	}
	if (k == 0)
		return 0;
	if (e.id == SEGMENT) {
		b->base = b->at + (uint64_t)k;
		b->begun = true;
		return (size_t)k;
	}
	if (e.id == CLUSTER)
		return (size_t)k;
	if (e.n == UNKNOWN) {
		b->lost = true;
		return (size_t)k;
	}
	switch (e.id) {
	case INFO:
	case TRACKS:
	case CUES:
	case WHERE:
	case STAMP:
	case SIMPLE:
	case GROUP:
		if (e.n > PACKET_MOST) {
			b->bad = "One piece of it is far too large";
			return 0;
		}
		if (n - (size_t)k < e.n)
			return 0;
		break;
	default:
		b->skip = (uint64_t)k + e.n;
		return 0;
	}
	if (e.id == INFO) {
		double length = 0;

		EACH(f, e) {
			if (f.id == SCALE)
				b->scale = (double)whole(&f) / 1e9;
			else if (f.id == LENGTH)
				length = real(&f);
		}
		b->length = length * b->scale;
	} else if (e.id == TRACKS) {
		if (!b->ready) {
			EACH(f, e)
			if (f.id == TRACK)
				track_read(b, f);
		}
		b->ready = true;
	} else if (e.id == CUES)
		cues_read(b, e);
	else if (e.id == WHERE) {
		EACH(f, e) {
			uint64_t id = 0, at = 0;

			if (f.id != PLACE)
				continue;
			EACH(g, f) {
				if (g.id == PLACE_ID)
					id = whole(&g);
				else if (g.id == PLACE_AT)
					at = whole(&g);
			}
			if (id == CUES && at > 0 && at < 1ull << 50)
				b->cues_at = b->base + at;
		}
	}
	else if (e.id == STAMP)
		b->now = (double)whole(&e) * b->scale;
	else if (!b->ready)
		;
	else if (e.id == SIMPLE)
		block(b, e.p, e.n, 0, -1);
	else {
		struct piece_of what = { 0 };
		double lasts = 0, cut = 0;
		bool key = true;

		EACH(f, e) {
			if (f.id == BLOCK)
				what = f;
			else if (f.id == LASTS)
				lasts = (double)whole(&f) * b->scale;
			else if (f.id == BACK)
				key = false;
			else if (f.id == CUT)
				cut = f.n > 0 && !(f.p[0] & 128) ?
				    (double)whole(&f) / 1e9 : 0;
		}
		/* The last sound is most often shorter than its packet. */
		b->cut = cut;
		if (what.p != NULL)
			block(b, what.p, what.n, lasts, key);
		b->cut = 0;
	}
	return (size_t)k + (size_t)e.n;
}
