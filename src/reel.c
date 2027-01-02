/* SPDX-License-Identifier: 0BSD */
#include "tab.h"

#include <math.h>
#include <string.h>
#include <time.h>

#include "picture.h"
#include "recall.h"

enum {
	STEP = 90,		/* pixels for a step of the wheel */
	FINE = 45,		/* and for one of the fingers */
	FASTEST = 6000,		/* when they let go, in a second */
	LETS_GO = 30,		/* in ms: they moved, and then they're gone */
};

static double
clock_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec * 1000 + (double)t.tv_nsec / 1e6;
}

static double
most_of(const struct tab *t)
{
	return fmax((double)t->high - t->front_h, 0);
}

static double
within(const struct tab *t, double y)
{
	return fmin(fmax(y, 0), most_of(t));
}

/* The row at the top: only what's there can be shown. */
static int
shown_now(const struct tab *t)
{
	const struct reeling *r = &t->reel;
	int y = (int)floor(within(t, r->s.at) + 0.5), last = r->y1 - t->front_h;

	return y < r->y0 || last < r->y0 ? r->y0 : y > last ? last : y;
}

/* Frames in there go along. */
static void
shown_put(struct tab *t, int y)
{
	struct tab *k;
	int by = t->reel.shown - y;

	t->reel.shown = y;
	for (k = t->kids; k != NULL && by != 0; k = k->next) {
		k->py += by;
		k->cut[1] += by;
		k->cut[3] += by;
	}
}

/* Tell the page, if it doesn't know. */
static void
tell(struct tab *t)
{
	struct reeling *r = &t->reel;
	int y = (int)floor(within(t, r->s.at) + 0.5);
	struct buf *b;

	if (y == r->told || !t->live)
		return;
	r->told = y;
	b = wire_begin(&t->to, TO_SCROLL);
	put_real(b, y);
	put_int(b, 1);
	wire_end(&t->to);
	tabs_changed();
}

float
reel_y(const struct tab *t)
{
	return t->reel.on ? (float)t->reel.shown : t->y;
}

void
reel_end(struct tab *t)
{
	struct reeling *r = &t->reel;

	if (!r->on)
		return;
	r->on = false;
	if (r->goes && t->live) {	/* The page has to do the rest. */
		put_real(wire_begin(&t->to, TO_GLIDE), r->to);
		wire_end(&t->to);
	}
	r->goes = r->flies = false;
}

static void
changed(const int *at)
{
	int i;

	if (at[2] <= at[0] || at[3] <= at[1])
		return;
	for (i = 0; i < 4; i++)
		if (!tabs.some || (i < 2 ? at[i] < tabs.part[i] : at[i] >
		    tabs.part[i]))
			tabs.part[i] = at[i];
	tabs.some = true;
}

void
reel_hear(struct tab *t, struct reader *r)
{
	struct reeling n = { .on = true }, *o = &t->reel;
	int number = (int)get_int(r), which = get_num(r, 0, 1), w = get_num(r,
	    1, 20000), h = get_num(r, 1, 20000), i, k, at[4], top[4];
	double y, high, by;
	bool same;

	n.y0 = get_num(r, 0, 1 << 24);
	n.y1 = get_num(r, 0, 1 << 24);
	n.rows = get_num(r, 1, 1 << 24);
	y = get_real(r);
	high = get_real(r);
	n.own = get_real(r);
	n.doc = (int)get_int(r);
	n.over = get_num(r, 0, 1);
	n.nwhere = get_num(r, 0, REEL_PARTS);
	for (i = 0; i < n.nwhere && !r->bad; i++)
		for (k = 0; k < 4; k++)
			n.where[i][k] = get_num(r, 0, k & 1 ? h : w);
	n.nkeep = get_num(r, -1, REEL_KEEPS);
	for (i = 0; i < n.nkeep && !r->bad; i++) {
		n.keep[i].stays = get_num(r, 0, 1) != 0;
		for (k = 0; k < 4; k++)
			n.keep[i].at[k] = get_num(r, -1000000, 1000000);
	}
	for (k = 0; k < 4; k++)
		at[k] = get_num(r, 0, k & 1 ? 1 << 24 : w);
	for (k = 0; k < 4; k++)
		top[k] = get_num(r, 0, k & 1 ? h : w);
	if (r->bad || number != t->room.number || t->room.px == NULL || t->up !=
	    NULL || n.y1 - n.y0 < h || n.y1 - n.y0 > n.rows || (size_t)w * (
	    (size_t)n.rows + (size_t)h) * 4 > t->room.size || !(high >= 0 &&
	    high < 1e7) || !(y >= 0 && y < 1e7) || !(fabs(n.own) < 1e12))
		return;
	same = o->on && !t->front_old && t->front_w == w && t->front_h == h &&
	    !t->crashed;
	if (t->front >= 0 && !t->front_old) {
		if (t->front != which)
			t->before |= 1 << t->front;
		if (o->on && o->over != n.over)
			t->before |= 4 << o->over;
	}
	t->before &= ~(1 << which | 4 << n.over);
	t->front = which;
	t->front_old = false;
	t->front_w = w;
	t->front_h = h;
	room_free(&t->old);
	t->crashed = false;
	t->high = (float)high;
	/* Where the window has it, and how it moves, goes on. */
	by = n.own - o->own;
	n.s = o->s;
	n.to = o->to;
	n.goes = o->goes;
	n.fine = o->fine;
	n.flies = o->flies;
	n.then = o->then;
	n.beat = o->beat;
	n.fine_at = o->fine_at;
	n.speed = o->speed;
	n.shown = o->shown;
	n.told = o->told;
	if (!o->on || n.doc != o->doc) {
		n.s = (struct spring){ y, 0 };
		n.to = y;
		n.told = (int)y;
		n.goes = n.flies = false;
		n.shown = n.doc != o->doc ? (int)y : (int)t->y;
	} else if (by != 0) {
		/* Something of the page's own doing, on top of that */
		n.s.at += by;
		n.to += by;
		n.told = (int)y;
	}
	*o = n;
	o->to = within(t, o->to);
	shown_put(t, o->shown);
	i = shown_now(t);
	tell(t);
	if (!tab_in_use(t)) {
		shown_put(t, i);
		tab_drawn(t);
		return;
	}
	if (!same) {
		shown_put(t, i);
		tabs.changed = true;
		return;
	}
	if (i != o->shown && !o->goes) {
		shown_put(t, i);
		changed((const int[]){ 0, 0, w, h });
	}
	at[1] = at[1] > o->shown ? at[1] - o->shown : 0;
	at[3] = at[3] < o->shown + h ? at[3] - o->shown : h;
	changed(at);
	changed(top);
	/* More of it that can't be seen yet: the other one is free at once. */
	if (!tabs.some && !tabs.changed)
		tab_drawn(t);
}

bool
reel_step(struct tab *t)
{
	struct reeling *r = &t->reel;
	double now = clock_ms(), passed = now - r->then, off;
	int y;

	if (!r->on)
		return false;
	/* Pictures come at even times, even if this is called a bit sooner or
	 * later. Steps that aren't even look like a jolt. */
	if (passed > 4 && passed < 40)
		r->beat = r->beat > 0 ? r->beat + (passed - r->beat) * 0.1 :
		    passed;
	off = passed - r->beat;
	if (r->beat > 0 && fabs(off) < r->beat * 0.6)
		now = r->then + r->beat + off * 0.15;
	/* That can be a bit ahead of the clock: it never goes back. */
	now = fmax(now, r->then);
	passed = r->goes ? fmin(now - r->then, 50) : 0;
	r->then = now;
	if (r->goes) {
		if (r->fine && !r->flies && fabs(r->speed) > 180 && now -
		    r->fine_at > LETS_GO)
			r->flies = true;
		if (r->flies) {
			r->to = within(t, r->to + r->speed * passed / 1000);
			r->speed *= exp(-passed / 340);
			if (fabs(r->speed) < 12)
				r->flies = false;
		}
		spring_go(&r->s, r->to, r->fine ? 90 : WHEEL_STIFF, passed /
		    1000);
		if (!r->flies && spring_there(&r->s, r->to) && (!r->fine ||
		    now - r->fine_at > LETS_GO)) {
			r->s = (struct spring){ r->to, 0 };
			r->goes = false;
		}
	}
	y = shown_now(t);
	tell(t);
	if (y == r->shown)
		return false;
	shown_put(t, y);
	return true;
}

static void
begin(struct tab *t)
{
	struct reeling *r = &t->reel;

	if (!r->goes) {
		r->goes = true;
		/* As if it was drawn a moment ago: it's to begin at once. */
		r->then = clock_ms() - (r->beat > 0 ? r->beat / 2 : 8);
	}
	if (settings.jumps) {
		r->s = (struct spring){ r->to, 0 };
		r->flies = false;
	}
	tabs.beat = tabs.beat || tab_in_use(t);
}

void
reel_by(struct tab *t, double by)
{
	struct reeling *r = &t->reel;

	if (!r->on || !(fabs(by) < 1e12))
		return;
	r->fine = r->flies = false;
	r->to = floor(within(t, r->to + by) + 0.5);
	begin(t);
}

void
reel_to(struct tab *t, double y)
{
	struct reeling *r = &t->reel;

	r->fine = r->flies = false;
	r->to = floor(within(t, y) + 0.5);
	r->s = (struct spring){ r->to, 0 };
	begin(t);
}

bool
reel_wheel(struct tab *t, int x, int y, float wheel)
{
	struct reeling *r = &t->reel;
	double now = clock_ms(), passed = now - r->fine_at, by;
	int i, down;

	if (!r->on || r->nkeep < 0 || t->front_old || !(fabsf(wheel) < 1000))
		return false;
	for (i = 0; i < r->nkeep; i++) {
		down = r->keep[i].stays ? 0 : r->shown;
		if (x >= r->keep[i].at[0] && x < r->keep[i].at[2] && y + down >=
		    r->keep[i].at[1] && y + down < r->keep[i].at[3])
			return false;
	}
	/* A wheel turns by whole steps, or by one and a half. */
	if (wheel * 2 == roundf(wheel * 2) && !(r->fine && passed < 200)) {
		reel_by(t, (double)-wheel * STEP);
		return true;
	}
	by = (double)-wheel * FINE;
	if (passed > 80 || by * r->speed < 0 || r->flies)
		r->speed = 0;
	if (passed > 1 && passed <= 80)
		r->speed += (by / passed * 1000 - r->speed) * 0.4;
	r->speed = fmin(fmax(r->speed, -FASTEST), FASTEST);
	r->fine_at = now;
	r->fine = true;
	r->flies = false;
	r->to = within(t, r->to + by);
	begin(t);
	return true;
}

/* ---- Drawing ---- */

void
reel_draw(const struct tab *t, uint32_t *px, int stride, int x0, int y0, int x1,
    int y1)
{
	const struct reeling *r = &t->reel;
	const struct room *in = t->front_old ? &t->old : &t->room;
	const uint32_t *page = tab_front(t), *top;
	size_t w = (size_t)t->front_w;
	int i, y;

	if (page == NULL)
		return;
	top = in->px + (size_t)(r->over + 1) * (in->size / 4) - w * (size_t)
	    t->front_h;
	x0 = x0 > 0 ? x0 : 0;
	y0 = y0 > 0 ? y0 : 0;
	x1 = x1 < t->front_w ? x1 : t->front_w;
	y1 = y1 < t->front_h ? y1 : t->front_h;
	for (y = y0; y < y1 && x1 > x0; y++)
		memcpy(px + (size_t)y * (size_t)stride + x0, page + (size_t)((
		    r->shown + y) % r->rows) * w + x0, (size_t)(x1 - x0) * 4);
	for (i = 0; i < r->nwhere; i++) {
		const int *at = r->where[i];
		int a = at[0] > x0 ? at[0] : x0, b = at[2] < x1 ? at[2] : x1;

		for (y = at[1] > y0 ? at[1] : y0; y < at[3] && y < y1 && b > a;
		    y++)
			over_pixels(px + (size_t)y * (size_t)stride + a, top +
			    (size_t)y * w + a, 255, b - a);
	}
}

uint32_t
reel_pixel(const struct tab *t, int x, int y)
{
	const struct reeling *r = &t->reel;
	const struct room *in = t->front_old ? &t->old : &t->room;
	size_t w = (size_t)t->front_w;
	uint32_t c = tab_front(t)[(size_t)((r->shown + y) % r->rows) * w +
	    (size_t)x];
	int i;

	for (i = 0; i < r->nwhere; i++)
		if (x >= r->where[i][0] && y >= r->where[i][1] && x <
		    r->where[i][2] && y < r->where[i][3])
			over_pixels(&c, in->px + (size_t)(r->over + 1) *
			    (in->size / 4) - w * (size_t)(t->front_h - y) +
			    x, 255, 1);
	return c;
}
