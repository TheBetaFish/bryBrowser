/* SPDX-License-Identifier: 0BSD */
/* What comes and goes in the window does that softly, but quickly: nobody
 * should have to wait for it. Whatever is drawn asks how far it is, and says
 * where it's going; as long as something is on its way, there are new
 * pictures. */
#include "ui.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "recall.h"

enum { MOST = 96, EDGE = 6, FRAME = 12 };

static struct glow {
	int id;
	float at;			/* 0: not there, 1: all of it is */
	bool on, once;			/* once: gone when it's at 1 */
	int ms;
	int64_t then;
} glows[MOST];
static int nglows;

static struct lay {
	uint32_t *px;			/* what it was like when it went */
	struct area a;
} lays[LAYS];

/* Only the tabs and the bar have it. */
static bool
on_top(int id)
{
	return (id > HOT_NONE && id <= HOT_STRIP) || (id >= EASE_TOP && id <
	    EASE_OVER) || id >= EASE_TAB;
}

static bool
goes(const struct glow *g)
{
	return g->at != (g->on ? 1 : 0);
}

static void
step(struct glow *g, int64_t now)
{
	float by = (float)(now - g->then) / (float)g->ms;

	g->then = now;
	if (g->on)
		g->at = fminf(g->at + by, 1);
	else
		g->at = fmaxf(g->at - by * 0.7f, 0);
}

static struct glow *
find(int id)
{
	int i;

	for (i = 0; i < nglows; i++)
		if (glows[i].id == id)
			return &glows[i];
	return NULL;
}

static struct glow *
make(int id, int ms, int64_t now)
{
	int i;

	if (nglows == MOST) {
		/* Something that nobody has asked for lately */
		for (i = 0; i < MOST && goes(&glows[i]); i++)
			;
		if (i == MOST)
			return NULL;
		memmove(&glows[i], &glows[i + 1], sizeof(*glows) * (size_t)
		    (--nglows - i));
	}
	glows[nglows] = (struct glow){ .id = id, .ms = ms, .then = now };
	return &glows[nglows++];
}

static float
soft(float at)
{
	return at * at * (3 - 2 * at);
}

float
ease(int id, bool on, int ms)
{
	struct glow *g = find(id);
	int64_t now = now_ms();

	if (settings.still || (g == NULL && !on))
		return on;
	if (g == NULL && (g = make(id, ms, now)) == NULL)
		return on;
	if (g->on != on && !goes(g))
		g->then = now;
	else
		step(g, now);
	g->on = on;
	return soft(g->at);
}

void
ease_set(int id, bool on)
{
	struct glow *g = find(id);

	if (g == NULL && on)
		g = make(id, 1, now_ms());
	if (g != NULL) {
		g->on = on;
		g->at = on;
	}
}

void
ease_start(int id, int ms)
{
	struct glow *g = find(id);

	if (settings.still || (g == NULL && (g = make(id, ms, now_ms())) ==
	    NULL))
		return;
	g->at = 0;
	g->on = g->once = true;
	g->then = now_ms();
}

float
ease_wave(int id)
{
	struct glow *g = find(id);

	if (g == NULL)
		return 0;
	step(g, now_ms());
	return sinf(g->at * (float)M_PI);
}

bool
ease_goes(int id)
{
	const struct glow *g = find(id);

	return g != NULL && goes(g);
}

int64_t
ease_work(int64_t now)
{
	bool any = false;
	int i, n = 0;

	for (i = 0; i < nglows; i++) {
		struct glow *g = &glows[i];

		if (goes(g)) {
			step(g, now);
			/* The last picture is when it's there. */
			any = true;
			if (on_top(g->id))
				ui.top = true;
			else
				ui.draw = true;
		}
		if (g->at > 0 || g->on)
			if (!(g->once && g->at == 1))
				glows[n++] = *g;
	}
	nglows = n;
	return any ? now + FRAME : 0;
}

uint32_t
fade(uint32_t color, float part)
{
	return (color & 0xffffff) | (uint32_t)((float)(color >> 24) * part +
	    0.5f) << 24;
}

uint32_t
mix(uint32_t a, uint32_t b, float part)
{
	uint32_t all = 0;
	int i;

	for (i = 0; i < 32; i += 8)
		all |= (uint32_t)((float)(a >> i & 255) * (1 - part) + (float)(b
		    >> i & 255) * part + 0.5f) << i;
	return all;
}

/* ---- What lies over the page ---- */

static uint32_t *
copy(const struct image *im, struct area a)
{
	uint32_t *px = xmalloc((size_t)a.w * (size_t)a.h * 4);
	int y;

	for (y = 0; y < a.h; y++)
		memcpy(px + (size_t)y * (size_t)a.w, im->px + (size_t)(a.y + y)
		    * (size_t)im->stride + a.x, (size_t)a.w * 4);
	return px;
}

/* So much of px over the picture */
static void
put(struct image *im, struct area a, const uint32_t *px, float part)
{
	uint32_t by = (uint32_t)(part * 256 + 0.5f), no = 256 - by;
	int x, y;

	for (y = 0; y < a.h && a.y + y < im->h; y++) {
		uint32_t *to = im->px + (size_t)(a.y + y) * (size_t)im->stride +
		    a.x;
		const uint32_t *from = px + (size_t)y * (size_t)a.w;

		for (x = 0; x < a.w && a.x + x < im->w; x++) {
			uint32_t s = from[x], d = to[x];

			to[x] = 0xff000000 | (((s & 0xff00ff) * by + (d &
			    0xff00ff) * no) >> 8 & 0xff00ff) | (((s & 0xff00) *
			    by + (d & 0xff00) * no) >> 8 & 0xff00);
		}
	}
}

void
lay(struct image *im, enum lay_id id, bool shown, struct area a, int rise,
    void (*paint)(struct image *im))
{
	struct lay *l = &lays[id];
	float part = ease(EASE_LAY + id, shown, 130);
	uint32_t *below = NULL;
	int x = a.x + a.w, y = a.y + a.h;

	if (!shown) {
		if (l->px != NULL && part > 0)
			put(im, l->a, l->px, part);
		else {
			free(l->px);
			l->px = NULL;
		}
		return;
	}
	/* Its shadow, and the way that it comes */
	a.x = a.x > EDGE ? a.x - EDGE : 0;
	a.y = a.y > EDGE + abs(rise) ? a.y - EDGE - abs(rise) : 0;
	a.w = (x + EDGE < im->w ? x + EDGE : im->w) - a.x;
	a.h = (y + EDGE + abs(rise) < im->h ? y + EDGE + abs(rise) : im->h) -
	    a.y;
	free(l->px);
	l->px = NULL;
	if (a.w <= 0 || a.h <= 0)
		return;
	if (part < 1)
		below = copy(im, a);
	ui.rise = (int)lroundf((1 - part) * (float)rise);
	paint(im);
	ui.rise = 0;
	l->a = a;
	l->px = copy(im, a);
	if (below != NULL)
		put(im, a, below, 1 - part);
	free(below);
}

bool
lay_any(void)
{
	int i;

	for (i = 0; i < LAYS; i++)
		if (lays[i].px != NULL)
			return true;
	return false;
}
