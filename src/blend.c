/* SPDX-License-Identifier: 0BSD */
#include "blend.h"
#include "picture.h"

#include <math.h>
#include <strings.h>

/* From W3C's "Compositing and Blending" */

enum blend
blend_named(const char *s, size_t n)
{
	static const char *const names[] = { "normal", "multiply", "screen",
	    "overlay", "darken", "lighten", "color-dodge", "color-burn",
	    "hard-light", "soft-light", "difference", "exclusion", "hue",
	    "saturation", "color", "luminosity", "plus-lighter" };
	int i;

	for (i = 0; i < COUNT(names); i++)
		if (strlen(names[i]) == n && strncasecmp(names[i], s, n) == 0)
			return (enum blend)i;
	return BLEND_NOT;
}

/* One part of a color, from 0 to 1. b is what's below. */
static float
part(enum blend how, float b, float s)
{
	switch (how) {
	case BLEND_MULTIPLY:
		return b * s;
	case BLEND_SCREEN:
		return b + s - b * s;
	case BLEND_OVERLAY:
		return part(BLEND_HARD, s, b);
	case BLEND_DARKEN:
		return fminf(b, s);
	case BLEND_LIGHTEN:
		return fmaxf(b, s);
	case BLEND_DODGE:
		return b == 0 ? 0 : s >= 1 ? 1 : fminf(1, b / (1 - s));
	case BLEND_BURN:
		return b >= 1 ? 1 : s <= 0 ? 0 : 1 - fminf(1, (1 - b) / s);
	case BLEND_HARD:
		return s <= 0.5f ? b * 2 * s : part(BLEND_SCREEN, b, 2 * s - 1);
	case BLEND_SOFT:
		if (s <= 0.5f)
			return b - (1 - 2 * s) * b * (1 - b);
		return b + (2 * s - 1) * ((b <= 0.25f ? ((16 * b - 12) * b + 4)
		    * b : sqrtf(b)) - b);
	case BLEND_DIFFERENCE:
		return fabsf(b - s);
	case BLEND_EXCLUDE:
		return b + s - 2 * b * s;
	default:
		return s;
	}
}

/* ---- Those that need all of the color. The order is blue, green, red. ---- */

static float
light(const float *c)
{
	return 0.11f * c[0] + 0.59f * c[1] + 0.3f * c[2];
}

static float
spread(const float *c)
{
	return fmaxf(c[0], fmaxf(c[1], c[2])) - fminf(c[0], fminf(c[1], c[2]));
}

/* c, but as light as l */
static void
set_light(float *c, float l)
{
	float by = l - light(c), least, most;
	int i;

	for (i = 0; i < 3; i++)
		c[i] += by;
	least = fminf(c[0], fminf(c[1], c[2]));
	most = fmaxf(c[0], fmaxf(c[1], c[2]));
	for (i = 0; i < 3 && least < 0; i++)
		c[i] = l + (c[i] - l) * l / (l - least);
	for (i = 0; i < 3 && most > 1; i++)
		c[i] = l + (c[i] - l) * (1 - l) / (most - l);
}

/* c, but as strong as s */
static void
set_spread(float *c, float s)
{
	float least = fminf(c[0], fminf(c[1], c[2])), all = spread(c);
	int i;

	for (i = 0; i < 3; i++)
		c[i] = all > 0 ? (c[i] - least) * s / all : 0;
}

static void
whole_color(enum blend how, const float *b, const float *s, float *r)
{
	const float *from = how == BLEND_HUE || how == BLEND_COLOR ? s : b;

	memcpy(r, from, sizeof(*r) * 3);
	if (how == BLEND_HUE)
		set_spread(r, spread(b));
	else if (how == BLEND_SATURATION)
		set_spread(r, spread(s));
	set_light(r, light(how == BLEND_LUMINOSITY ? s : b));
}

/* ---- Pixels ---- */

uint32_t
blend_one(enum blend how, uint32_t b, uint32_t s)
{
	uint32_t as = s >> 24, ab = b >> 24, r = 0;
	float cs[3], cb[3], c[3], a = (float)as / 255, z = (float)ab / 255, all,
	    v;
	int k;

	if (how == BLEND_ADD) {
		for (k = 0; k < 32; k += 8) {
			uint32_t sum = (s >> k & 255) + (b >> k & 255);

			r |= (sum > 255 ? 255 : sum) << k;
		}
		return r;
	}
	if (as == 0 || ab == 0 || how == BLEND_NOT)
		return over(b, s, 255);
	if (as == 255 && ab == 255 && how == BLEND_MULTIPLY) {
		for (k = 0; k < 24; k += 8)
			r |= ((s >> k & 255) * (b >> k & 255) + 127) / 255 << k;
		return r | 0xff000000;
	}
	all = a + z - a * z;
	for (k = 0; k < 3; k++) {
		cs[k] = fminf((float)(s >> k * 8 & 255) / (float)as, 1);
		cb[k] = fminf((float)(b >> k * 8 & 255) / (float)ab, 1);
	}
	if (how >= BLEND_HUE)
		whole_color(how, cb, cs, c);
	else
		for (k = 0; k < 3; k++)
			c[k] = part(how, cb[k], cs[k]);
	for (k = 0; k < 3; k++) {
		v = (1 - z) * a * cs[k] + (1 - a) * z * cb[k] + a * z * c[k];
		r |= (uint32_t)(fminf(fmaxf(v, 0), all) * 255 + 0.5f) << k * 8;
	}
	return r | (uint32_t)(all * 255 + 0.5f) << 24;
}

void
blend_pixels(enum blend how, uint32_t *to, const uint32_t *from, unsigned cover,
    int n)
{
	uint32_t b = 0, s = 0, r = 0;
	int i;

	if (how == BLEND_NOT) {
		over_pixels(to, from, cover, n);
		return;
	}
	for (i = 0; i < n; i++) {
		if (from[i] == 0 || cover == 0)
			continue;
		/* The same as the one before? There's often a lot of that. */
		if (r == 0 || from[i] != s || to[i] != b) {
			b = to[i];
			s = from[i];
			r = blend_one(how, b, cover == 255 ? s : over(0, s,
			    cover));
		}
		to[i] = r;
	}
}
