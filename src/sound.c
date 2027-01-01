/* SPDX-License-Identifier: 0BSD */
#include "sound.h"

#include <stdlib.h>

const uint8_t sound_places[SOUND_CHANNELS + 1][SOUND_CHANNELS] = {
	{ 0 }, { 0 }, { 0, 1 }, { 0, 2, 1 }, { 0, 1, 2, 3 },
	{ 0, 2, 1, 3, 4 }, { 0, 2, 1, 4, 5, 3 }, { 0, 2, 1, 5, 6, 4, 3 },
	{ 0, 2, 1, 6, 7, 4, 5, 3 },
};

float *
sound_room(struct sound *s, int n)
{
	size_t need = (size_t)n * (size_t)s->channels;

	if (need > s->room) {
		s->out = xrealloc(s->out, need * sizeof(float));
		s->room = need;
	}
	return s->out;
}

bool
sound_heads(const uint8_t *data, size_t n, const uint8_t *part[3],
    size_t len[3])
{
	size_t at = 1, i;

	if (n < 3 || data[0] != 2)
		return false;
	for (i = 0; i < 2; i++) {
		len[i] = 0;
		do {
			if (at >= n)
				return false;
			len[i] += data[at];
		} while (data[at++] == 255);
	}
	for (i = 0; i < 2; i++) {
		if (len[i] > n - at)
			return false;
		part[i] = data + at;
		at += len[i];
	}
	part[2] = data + at;
	len[2] = n - at;
	return true;
}

struct sound *
sound_new(int kind, int pcm, int rate, int channels, const uint8_t *head,
    size_t n)
{
	struct sound *s;

	if (channels < 0 || channels > SOUND_CHANNELS || rate < 0 || rate >
	    768000 || (kind == SOUND_PCM && (rate == 0 || channels == 0)))
		return NULL;
	s = xcalloc(1, sizeof(*s));
	s->kind = kind;
	s->pcm = pcm;
	s->rate = rate;
	s->channels = channels;
	switch (kind) {
	case SOUND_PCM:
		s->own = s;
		break;
	case SOUND_MP3:
		s->own = mp3_new();
		break;
	case SOUND_FLAC:
		s->own = flac_new(s, head, n);
		break;
	case SOUND_VORBIS:
		s->own = vorbis_new(s, head, n);
		break;
	case SOUND_OPUS:
		s->own = opus_new(s, head, n);
		break;
	case SOUND_AAC:
		s->own = aac_new(s, head, n);
		break;
	}
	if (s->own != NULL)
		return s;
	free(s);
	return NULL;
}

/* The telephone's two ways to write 13 or 14 bits as 8 */
static float
telephone(uint8_t v, bool a)
{
	int e, m;

	v ^= a ? 0x55 : 0xff;
	e = v >> 4 & 7;
	m = (v & 15) * 2 + 33;
	m = !a ? (m << e) - 33 : e == 0 ? m - 32 : m << (e - 1);
	/* For A the highest bit means that it's above zero. */
	return (float)((v >> 7 != 0) == a ? m : -m) / (a ? 4096 : 8192);
}

static int
plain(struct sound *s, const uint8_t *p, size_t n)
{
	static const int sizes[] = { 1, 2, 3, 4, 4, 8, 1, 1 };
	int kind = s->pcm & 7, size = sizes[kind], count = (int)(n / (size_t)(
	    size * s->channels)), i, k, j;
	float *out = sound_room(s, count);

	for (i = 0; i < count; i++)
		for (k = 0; k < s->channels; k++, p += size) {
			uint64_t v = 0;
			uint32_t w;
			float f;
			double d;

			for (j = 0; j < size; j++)
				v |= (uint64_t)p[s->pcm & PCM_SWAPPED ? size -
				    1 - j : j] << 8 * j;
			w = (uint32_t)v;
			switch (kind) {
			case PCM_U8:
				f = ((float)w - 128) / 128;
				break;
			case PCM_F32:
				memcpy(&f, &w, 4);
				break;
			case PCM_F64:
				memcpy(&d, &v, 8);
				f = (float)d;
				break;
			case PCM_ALAW:
			case PCM_ULAW:
				f = telephone((uint8_t)w, kind == PCM_ALAW);
				break;
			default:
				f = (float)(int32_t)(w << (32 - 8 * size)) /
				    2147483648.0f;
			}
			/* Not a number, or far too loud */
			*out++ = f > -16 && f < 16 ? f : 0;
		}
	return count;
}

int
sound_read(struct sound *s, const uint8_t *data, size_t n)
{
	switch (s->kind) {
	case SOUND_PCM:
		return plain(s, data, n);
	case SOUND_MP3:
		return mp3_read(s, data, n);
	case SOUND_FLAC:
		return flac_read(s, data, n);
	case SOUND_VORBIS:
		return vorbis_read(s, data, n);
	case SOUND_AAC:
		return aac_read(s, data, n);
	default:
		return opus_read(s, data, n);
	}
}

void
sound_reset(struct sound *s)
{
	if (s->kind == SOUND_MP3)
		mp3_reset(s->own);
	else if (s->kind == SOUND_VORBIS)
		vorbis_reset(s->own);
	else if (s->kind == SOUND_OPUS)
		opus_reset(s->own);
	else if (s->kind == SOUND_AAC)
		aac_reset(s->own);
}

void
sound_free(struct sound *s)
{
	if (s == NULL)
		return;
	if (s->kind == SOUND_VORBIS)
		vorbis_free(s->own);
	else if (s->kind == SOUND_OPUS)
		opus_free(s->own);
	else if (s->kind == SOUND_AAC)
		aac_free(s->own);
	else if (s->kind == SOUND_FLAC)
		flac_free(s->own);
	else if (s->own != s)
		free(s->own);
	free(s->out);
	free(s);
}
