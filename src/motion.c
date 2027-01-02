/* SPDX-License-Identifier: 0BSD */
/* Transitions and animations: each one goes from some values to others. The
 * style that an element would have without them is kept, and each time they're
 * put on top of a copy of it. */
#include "css.h"
#include "cssint.h"
#include "motion.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SHEETS_MOST = 256, MOTIONS_MOST = 4000 };

struct ease {
	char kind;		/* 'l' linear, 'b' a curve, 's' steps, 'p' points */
	float v[4];
	int n;
	bool start;
	float (*points)[2];
};

struct frame {
	float at;
	struct style *st;	/* NULL: what it would be otherwise */
	uint8_t *has;		/* which properties */
	struct ease ease;
};

struct motion {
	struct motion *next;
	struct node *node;
	char pseudo;
	char kind;		/* 't' transition, 'a' animation, 's' a script's */
	int id;
	const char *name;
	int prop;		/* of a transition */
	struct arena mem;	/* for what stays */
	struct arena made;	/* for the frames, until the next style */
	struct frame *f;
	int nf;
	uint8_t *props;		/* all that they have */
	struct frames own;	/* a script's */
	struct ease ease;
	double start;		/* ms */
	double hold;		/* the time it stopped at, or -1 */
	float speed;
	float wait, time, count;
	char way;		/* 'n' normal, 'r', 'a', or 'b' alternate-reverse */
	bool before, after;	/* it counts then, too */
	bool begun, over, seen;
	char *line;		/* what it goes along with, or NULL: time */
	char *from, *to;
	float share;
	bool keeps;		/* it's still shown until the end */
	int round;
	float at;		/* how far it is */
};

struct motions {
	struct motion *first;
	int n, ids;
	bool calm;		/* nothing new begins */
	int64_t now;
	struct sheet *sheets[SHEETS_MOST];
	int nsheets;
	struct arena made;
	struct moved *events;
	int nevents, events_room;
	struct light *light;	/* whose groups are different */
	int nlight, light_room;
	struct node **placed;	/* and these another size or place */
	int nplaced, placed_room;
	share_fn share;
	int64_t last;
};

struct motions *
motions_new(share_fn share)
{
	struct motions *all = xcalloc(1, sizeof(*all));

	all->share = share;
	return all;
}

bool
motions_lines(const struct motions *all)
{
	const struct motion *m;

	for (m = all->first; m != NULL; m = m->next)
		if (m->line != NULL)
			return true;
	return false;
}

static void
motion_free(struct motion *m)
{
	arena_free(&m->mem);
	arena_free(&m->made);
	free(m->props);
	free(m->line);
	free(m->from);
	free(m->to);
	free(m);
}

void
motions_free(struct motions *all)
{
	struct motion *m;

	if (all == NULL)
		return;
	while ((m = all->first) != NULL) {
		all->first = m->next;
		motion_free(m);
	}
	arena_free(&all->made);
	free(all->placed);
	free(all->light);
	free(all->events);
	free(all);
}

bool
motions_any(const struct motions *all)
{
	return all->first != NULL;
}

void
motions_time(struct motions *all, int64_t now)
{
	all->now = now;
}

static void
say(struct motions *all, const struct motion *m, const char *type, float after)
{
	if (all->nevents == all->events_room) {
		if (all->events_room > 100000)
			return;
		all->events_room = all->events_room > 0 ? all->events_room *
		    2 : 16;
		all->events = xrealloc(all->events, sizeof(*all->events) *
		    (size_t)all->events_room);
	}
	all->events[all->nevents++] = (struct moved){ m->node, type, m->kind ==
	    't' ? css_name_of(m->prop) : m->name != NULL ? m->name : "", after,
	    m->kind == 's' ? m->id : 0 };
}

bool
motions_said(const struct motions *all)
{
	return all->nevents > 0;
}

bool
motions_next(struct motions *all, struct moved *e)
{
	if (all->nevents == 0)
		return false;
	*e = all->events[0];
	memmove(all->events, all->events + 1, sizeof(*e) *
	    (size_t)--all->nevents);
	return true;
}

/* ---- Reading lists of values ---- */

/* The i-th, and it begins again after the last one */
static struct span
nth_of(const char *list, int i, const char *usual)
{
	struct span all, one, v[64];
	int n = 0;

	if (list == NULL)
		return (struct span){ usual, strlen(usual) };
	all = (struct span){ list, strlen(list) };
	while (n < 64 && span_next(&all, &one, ','))
		v[n++] = one;
	return n > 0 ? v[i % n] : (struct span){ usual, strlen(usual) };
}

static float
ms_of(struct span s)
{
	float v = (float)atof(s.s);

	if (s.n > 2 && lower(s.s[s.n - 2]) == 'm')
		return v;
	return v * 1000;
}

static void
ease_read(struct span s, struct ease *e, struct arena *a)
{
	struct span in, one;
	int i = 0;

	*e = (struct ease){ .kind = 'b', .v = { 0.25f, 0.1f, 0.25f, 1 } };
	if (span_is(s, "linear"))
		e->kind = 'l';
	else if (span_is(s, "ease-in"))
		e->v[0] = 0.42f, e->v[1] = 0, e->v[2] = e->v[3] = 1;
	else if (span_is(s, "ease-out"))
		e->v[0] = e->v[1] = 0, e->v[2] = 0.58f;
	else if (span_is(s, "ease-in-out"))
		e->v[0] = 0.42f, e->v[1] = 0, e->v[2] = 0.58f;
	else if (span_is(s, "step-start") || span_is(s, "step-end")) {
		e->kind = 's';
		e->n = 1;
		e->start = span_is(s, "step-start");
	} else if (span_call(s, "cubic-bezier", &in)) {
		while (i < 4 && span_next(&in, &one, ','))
			e->v[i++] = (float)atof(one.s);
		e->v[0] = fminf(fmaxf(e->v[0], 0), 1);
		e->v[2] = fminf(fmaxf(e->v[2], 0), 1);
	} else if (span_call(s, "steps", &in)) {
		e->kind = 's';
		e->n = 1;
		if (span_next(&in, &one, ','))
			e->n = atoi(one.s);
		if (e->n < 1)
			e->n = 1;
		if (span_next(&in, &one, ','))
			e->start = span_is(one, "start") || span_is(one,
			    "jump-start");
	} else if (span_call(s, "linear", &in) && in.n < 10000) {
		struct span all = in;
		int n = 0, k, m;

		while (span_next(&all, &one, ','))
			n++;
		if (n < 2)
			return;
		e->kind = 'p';
		e->points = arena_get(a, sizeof(*e->points) * (size_t)n);
		for (; i < n && span_next(&in, &one, ','); i++) {
			struct span part;

			e->points[i][0] = i == 0 ? 0 : i == n - 1 ? 1 : -1;
			while (span_next(&one, &part, ' '))
				if (part.s[part.n - 1] == '%')
					e->points[i][0] = (float)atof(part.s) /
					    100;
				else
					e->points[i][1] = (float)atof(part.s);
		}
		e->n = n;
		for (i = 1; i < n; i++) {	/* those in between */
			if (e->points[i][0] >= 0)
				continue;
			for (k = i; k < n - 1 && e->points[k][0] < 0; k++)
				;
			for (m = i; m < k; m++)
				e->points[m][0] = e->points[i - 1][0] +
				    (e->points[k][0] - e->points[i - 1][0]) *
				    (float)(m - i + 1) / (float)(k - i + 1);
		}
	}
}

static float
bezier(float a, float b, float t)
{
	float u = 1 - t;

	return 3 * u * u * t * a + 3 * u * t * t * b + t * t * t;
}

static float
eased(const struct ease *e, float x)
{
	float lo = 0, hi = 1, t = x;
	int i;

	switch (e->kind) {
	case 's':
		if (e->start)
			return fminf(floorf(x * (float)e->n + 1) / (float)e->n,
			    1);
		return x >= 1 ? 1 : floorf(x * (float)e->n) / (float)e->n;
	case 'p':
		for (i = 1; i < e->n - 1 && x > e->points[i][0]; i++)
			;
		t = e->points[i][0] - e->points[i - 1][0];
		t = t > 0 ? (x - e->points[i - 1][0]) / t : 1;
		return e->points[i - 1][1] + (e->points[i][1] - e->points[i -
		    1][1]) * t;
	case 'b':
		if (x <= 0 || x >= 1)
			return x <= 0 ? 0 : 1;
		for (i = 0; i < 24; i++) {
			t = (lo + hi) / 2;
			if (bezier(e->v[0], e->v[2], t) < x)
				lo = t;
			else
				hi = t;
		}
		return bezier(e->v[1], e->v[3], t);
	default:
		return x;
	}
}

/* ---- Time ---- */

static double
time_of(const struct motions *all, const struct motion *m)
{
	return m->hold >= 0 ? m->hold : ((double)all->now - m->start) *
	    (double)m->speed;
}

/* Where it is now: from 0 to 1, or -1 if it doesn't count. */
static float
place_of(struct motions *all, struct motion *m)
{
	double t = time_of(all, m) - (double)m->wait;
	double end = (double)m->time * (double)m->count;
	double rounds, x;
	bool back;

	if (m->line != NULL) {
		if (!isfinite(m->share))
			return -1;
		end = isfinite(end) && end > 0 ? end : 1000;
		t = (double)m->share * end;
	}
	if (t < 0)
		return m->before ? (m->way == 'r' || m->way == 'b' ? 1 : 0) :
		    -1;
	if (!m->begun) {
		m->begun = true;
		if (m->kind != 's')
			say(all, m, m->kind == 't' ? "transitionstart" :
			    "animationstart", fmaxf(-m->wait, 0));
	}
	if (t >= end) {
		if (!m->over) {
			m->over = true;
			say(all, m, m->kind == 't' ? "transitionend" :
			    "animationend", (float)end);
		}
		if (!m->after)
			return -1;
		t = end;
	} else
		m->over = false;
	rounds = m->time > 0 ? t / (double)m->time : (double)m->count;
	x = rounds - floor(rounds);
	if (x == 0 && t >= end && rounds > 0) {
		x = 1;
		rounds -= 1;
	}
	if ((int)fmin(rounds, 1e9) != m->round) {
		m->round = (int)fmin(rounds, 1e9);
		if (m->kind == 'a' && t < end)
			say(all, m, "animationiteration", (float)t);
	}
	back = m->way == 'r' || (m->way == 'a' && fmod(floor(rounds), 2) == 1) ||
	    (m->way == 'b' && fmod(floor(rounds), 2) == 0);
	return (float)(back ? 1 - x : x);
}

/* ---- Putting them on a style ---- */

/* What's inside has the same values, if they're handed down. So they have to
 * stay as long as all styles do, and not only until the next moment. */
static void
mix(struct ctx *c, struct arena *stays, int i, const struct style *a,
    const struct style *b, float t)
{
	struct arena *usual = c->a;

	if (stays != NULL && css_handed(i))
		c->a = stays;
	css_mix(c, i, a, b, t);
	c->a = usual;
}

static void
put(struct ctx *c, struct arena *stays, struct motion *m,
    const struct style *base, float x)
{
	int i, k, a, b, n = css_count();

	if (m->keeps) {			/* until it's over */
		c->st->display = x < 1 ? m->f[0].st->display : base->display;
		return;
	}
	if (m->kind == 't') {
		mix(c, stays, m->prop, m->f[0].st, base, eased(&m->ease, x));
		return;
	}
	for (i = 0; i < n; i++) {
		const struct style *from = base, *to = base;
		float x0 = 0, x1 = 1, t;
		const struct ease *e = &m->ease;

		if (!m->props[i])
			continue;
		a = b = -1;
		for (k = 0; k < m->nf; k++) {
			if (!m->f[k].has[i])
				continue;
			if (m->f[k].at <= x)
				a = k;
			else if (b < 0)
				b = k;
		}
		if (a >= 0) {
			from = m->f[a].st;
			x0 = m->f[a].at;
			if (m->f[a].ease.kind != 0)
				e = &m->f[a].ease;
		}
		if (b >= 0) {
			to = m->f[b].st;
			x1 = m->f[b].at;
		} else if (a >= 0 && x0 >= 1)
			to = from;
		t = x1 > x0 ? eased(e, (x - x0) / (x1 - x0)) : 1;
		mix(c, stays, i, from, to, t);
	}
}

/* All of an element's: the animations first, transitions on top */
static void
put_all(struct motions *all, struct ctx *c, struct arena *stays,
    const struct node *n, char pseudo, const struct style *base)
{
	static int is[5] = { -1 };
	static const char *const name[] = { "transform", "translate", "rotate",
	    "scale", "opacity" };
	struct motion *m;
	int round, i;
	bool goes = false, shows = false, has;

	for (i = 0; i < COUNT(name) && is[COUNT(name) - 1] <= 0; i++)
		is[i] = css_property(intern(name[i], strlen(name[i])));
	for (round = 0; round < 2; round++)
		for (m = all->first; m != NULL; m = m->next) {
			if (m->node != n || m->pseudo != pseudo || (m->kind ==
			    't') != (round == 1) || m->at < 0)
				continue;
			put(c, stays, m, base, m->at);
			for (i = 0; i < COUNT(name) && is[i] >= 0; i++) {
				has = m->kind == 't' ? m->prop == is[i] :
				    m->props != NULL && m->props[is[i]] != 0;
				shows = shows || has;
				goes = goes || (has && i < 4);
			}
		}
	css_settle(c->st);
	if (shows && c->st->display != W_none) {
		c->st->slides = c->st->stacks = true;
		c->st->turns = c->st->turns || goes;
		if (goes)
			memset(&c->st->move_x, 0, sizeof(c->st->move_x));
		if (goes)
			memset(&c->st->move_y, 0, sizeof(c->st->move_y));
	}
}

static struct style **
place_for(struct node *n, char pseudo)
{
	return pseudo == 'd' ? &n->backdrop : pseudo == 'b' ? &n->before :
	    pseudo == 'a' ? &n->after :
	    &n->style;
}

/* ---- New ones ---- */

static struct motion *
motion_new(struct motions *all, struct node *n, char pseudo, char kind)
{
	struct motion *m = xcalloc(1, sizeof(*m)), **at;

	m->node = n;
	m->pseudo = pseudo;
	m->kind = kind;
	m->id = ++all->ids;
	m->start = (double)all->now;
	m->hold = -1;
	m->speed = m->count = 1;
	m->way = 'n';
	m->round = 0;
	for (at = &all->first; *at != NULL; at = &(*at)->next)
		;
	*at = m;
	all->n++;
	n->moves = true;
	return m;
}

static void
take_away(struct motions *all, struct motion *m)
{
	struct motion **at;

	for (at = &all->first; *at != m; at = &(*at)->next)
		;
	*at = m->next;
	all->n--;
	motion_free(m);
}

static bool
wanted(const char *list, const char *name, int *i)
{
	struct span all = { list, strlen(list) }, one;
	int k = 0, found = -1;

	for (; span_next(&all, &one, ','); k++) {
		size_t n = one.n;

		if (span_is(one, "all") || span_is(one, name) ||
		    (strncasecmp(name, one.s, n) == 0 && name[n] == '-') ||
		    (span_is(one, "border-radius") && strstr(name, "-radius") !=
		    NULL) || (span_is(one, "border-color") && starts(name,
		    "border-") && strstr(name, "-color") != NULL) ||
		    (span_is(one, "border-width") && starts(name, "border-") &&
		    strstr(name, "-width") != NULL) || (span_is(one, "inset") &&
		    (strcmp(name, "top") == 0 || strcmp(name, "left") == 0 ||
		    strcmp(name, "right") == 0 || strcmp(name, "bottom") ==
		    0)) || (span_is(one, "flex") && starts(name, "flex-")) ||
		    (span_is(one, "gap") && strstr(name, "-gap") != NULL) ||
		    (starts(one.s, "-webkit-") && n > 8 && strlen(name) == n -
		    8 && strncasecmp(one.s + 8, name, n - 8) == 0))
			found = k;	/* the last one counts */
	}
	*i = found;
	return found >= 0;
}

/* Which of its values are different, so that they should get there slowly? */
void
motions_calm(struct motions *all, bool calm)
{
	if (all != NULL)
		all->calm = calm;
}

static void
transitions(struct motions *all, struct ctx *c, struct node *n, char pseudo,
    const struct style *was, const struct style *st)
{
	const struct style *base = was->base != NULL ? was->base : was;
	const char *props = st->trans_props != NULL ? st->trans_props : "all";
	int i, k, count = css_count();
	static int shown = -1;

	if (shown < 0)
		shown = css_property(intern("display", 7));
	(void)c;
	for (i = 0; i < count; i++) {
		struct motion *m = NULL, *old;
		struct span s;
		float time, wait;

		bool gone = i == shown && base->display != W_none &&
		    st->display == W_none;

		if (all->calm || (!gone && (!css_moves(i) || !css_differs(i,
		    base, st))))
			continue;
		if (!wanted(props, css_name_of(i), &k))
			continue;
		if (gone && !span_is(nth_of(st->trans_ways, k, "normal"),
		    "allow-discrete"))
			continue;
		s = nth_of(st->trans_times, k, "0s");
		time = ms_of(s);
		s = nth_of(st->trans_waits, k, "0s");
		wait = ms_of(s);
		if (n->moves)
			for (old = all->first; old != NULL; old = old->next)
				if (old->node == n && old->pseudo == pseudo &&
				    old->kind == 't' && old->prop == i)
					m = old;
		if (time + wait <= 0 || time < 0 || (!gone && !css_mixes(i, was, st)) ||
		    all->n > MOTIONS_MOST) {
			if (m != NULL)
				take_away(all, m);
			continue;
		}
		if (m != NULL) {
			/* On the way back it takes as long as it did. */
			if (m->at >= 0 && m->at < 1 && !css_differs(i,
			    m->f[0].st, st))
				time *= eased(&m->ease, m->at);
			say(all, m, "transitioncancel", (float)time_of(all, m));
			take_away(all, m);
		}
		m = motion_new(all, n, pseudo, 't');
		m->prop = i;
		m->time = time;
		m->wait = wait;
		m->before = m->seen = true;
		ease_read(nth_of(st->trans_eases, k, "ease"), &m->ease,
		    &m->mem);
		m->f = arena_get(&m->mem, sizeof(*m->f));
		m->nf = 1;
		m->f[0].st = arena_get(&m->mem, sizeof(struct style));
		m->f[0].st->font_size = was->font_size;
		m->f[0].st->color = was->color;
		m->keeps = gone;
		if (gone)
			m->f[0].st->display = was->display;
		else
			css_take(&m->mem, i, m->f[0].st, was);
		say(all, m, "transitionrun", 0);
	}
}

static int
by_place(const void *a, const void *b)
{
	const struct frame *x = a, *y = b;

	return x->at < y->at ? -1 : x->at > y->at;
}

/* What the values are at each frame, going by the style that it has now */
static void
frames_make(struct motion *m, const struct frames *from, struct ctx *c,
    const struct style *base)
{
	int i, k, j, n = 0, count = css_count();
	struct ctx own = *c;
	struct arena old = m->made;

	memset(&m->made, 0, sizeof(m->made));
	for (i = 0; i < from->nkeys; i++)
		n += from->keys[i].nat;
	m->f = arena_get(&m->made, sizeof(*m->f) * (size_t)(n + 1));
	m->nf = 0;
	if (m->props == NULL)
		m->props = xmalloc((size_t)count);
	memset(m->props, 0, (size_t)count);
	own.a = &m->made;
	own.pool = NULL;	/* It would share what goes with the frames. */
	for (i = 0; i < from->nkeys; i++) {
		const struct key *key = &from->keys[i];
		struct style *st = arena_get(&m->made, sizeof(*st));
		uint8_t *has = arena_get(&m->made, (size_t)count);
		struct ease ease = { 0 };

		*st = *base;
		st->base = NULL;
		memset(has, 0, (size_t)count);
		own.st = st;
		own.marks = has;
		css_apply(&own, key->decls, key->ndecls);
		css_own(&m->made, st, has);
		for (k = 0; k < count; k++) {
			const char *name = css_name_of(k);

			if (has[k] && (starts(name, "animation-") || starts(name,
			    "transition-")))
				has[k] = 0;
			if (has[k])
				m->props[k] = 1;
		}
		for (k = 0; k < key->ndecls; k++)
			if (strcmp(key->decls[k].name,
			    "animation-timing-function") == 0)
				ease_read((struct span){ key->decls[k].value,
				    strlen(key->decls[k].value) }, &ease,
				    &m->made);
		for (j = 0; j < key->nat; j++)
			m->f[m->nf++] = (struct frame){ key->at[j], st, has,
			    ease };
	}
	qsort(m->f, (size_t)m->nf, sizeof(*m->f), by_place);
	arena_free(&old);
}

static const struct frames *
frames_find(const struct motions *all, const char *name)
{
	const struct frames *f;
	int i;

	for (i = all->nsheets - 1; i >= 0; i--)
		if ((f = css_frames(all->sheets[i], name)) != NULL)
			return f;
	return NULL;
}

static void
way_set(struct motion *m, struct span way, struct span fill, struct span count)
{
	m->way = span_is(way, "reverse") ? 'r' : span_is(way, "alternate") ?
	    'a' : span_is(way, "alternate-reverse") ? 'b' : 'n';
	m->before = span_is(fill, "backwards") || span_is(fill, "both");
	m->after = span_is(fill, "forwards") || span_is(fill, "both");
	m->count = span_is(count, "infinite") ? INFINITY : (float)atof(
	    count.s);
	if (m->count < 0 || isnan(m->count))
		m->count = 1;
}

static void
stop(struct motions *all, struct motion *m, bool paused)
{
	if (paused == (m->hold >= 0))
		return;
	if (paused)
		m->hold = fmax(time_of(all, m), 0);
	else {
		m->start = (double)all->now - m->hold / (double)m->speed;
		m->hold = -1;
	}
}

static char *
text_of(struct span s)
{
	return xstrndup(s.s, s.n);
}

/* animation-timeline and its range */
static void
line_set(struct motion *m, const struct style *st, int i)
{
	struct span line = nth_of(st->anim_lines, i, "auto"), from = nth_of(
	    st->anim_from, i, "normal"), to = nth_of(st->anim_to, i, "normal");
	bool has = !span_is(line, "auto");

	if (!has && m->line == NULL)
		return;
	if (has && m->line == NULL)
		m->share = NAN;
	free(m->line);
	free(m->from);
	free(m->to);
	m->line = has ? text_of(line) : NULL;
	m->from = has ? text_of(from) : NULL;
	m->to = has ? text_of(to) : NULL;
	if (has && m->time <= 0)
		m->time = 1000;
}

static void
animations(struct motions *all, struct ctx *c, struct node *n, char pseudo,
    const struct style *st)
{
	struct span names = { st->anim_names, st->anim_names != NULL ?
	    strlen(st->anim_names) : 0 }, one;
	struct motion *m, *next;
	int i = 0;

	for (m = all->first; n->moves && m != NULL; m = m->next)
		if (m->node == n && m->pseudo == pseudo && m->kind == 'a')
			m->seen = false;
	for (; st->anim_names != NULL && st->display != W_none &&
	    span_next(&names, &one, ','); i++) {
		const struct frames *f;
		char *name = css_string(one);
		const char *id = name != NULL ? intern(name, strlen(name)) :
		    intern(one.s, one.n);

		free(name);
		if (strcmp(id, "none") == 0 || (f = frames_find(all, id)) ==
		    NULL || f->nkeys == 0)
			continue;
		for (m = n->moves ? all->first : NULL; m != NULL; m = m->next)
			if (m->node == n && m->pseudo == pseudo && m->kind ==
			    'a' && m->name == id && !m->seen)
				break;
		if (m == NULL) {
			if (all->n > MOTIONS_MOST)
				continue;
			m = motion_new(all, n, pseudo, 'a');
			m->name = id;
		}
		m->seen = true;
		m->time = fmaxf(ms_of(nth_of(st->anim_times, i, "0s")), 0);
		m->wait = ms_of(nth_of(st->anim_waits, i, "0s"));
		way_set(m, nth_of(st->anim_ways, i, "normal"), nth_of(
		    st->anim_fills, i, "none"), nth_of(st->anim_counts, i,
		    "1"));
		arena_free(&m->mem);
		ease_read(nth_of(st->anim_eases, i, "ease"), &m->ease,
		    &m->mem);
		line_set(m, st, i);
		stop(all, m, span_is(nth_of(st->anim_stops, i, "running"),
		    "paused"));
		frames_make(m, f, c, st);
	}
	for (m = n->moves ? all->first : NULL; m != NULL; m = next) {
		next = m->next;
		if (m->node == n && m->pseudo == pseudo && m->kind == 'a' &&
		    !m->seen) {
			if (!m->over)
				say(all, m, "animationcancel", (float)fmax(
				    time_of(all, m), 0));
			take_away(all, m);
		}
	}
	for (m = n->moves ? all->first : NULL; m != NULL; m = m->next)
		if (m->node == n && m->kind == 's' && pseudo == 0) {
			ease_read((struct span){ "linear", 6 }, &m->ease,
			    &m->mem);
			frames_make(m, &m->own, c, st);
		}
}

void
motion_begin(struct motions *all, struct sheet *const *sheets, int n)
{
	all->nsheets = n < SHEETS_MOST ? n : SHEETS_MOST;
	memcpy(all->sheets, sheets, sizeof(*sheets) * (size_t)all->nsheets);
}

struct style *
motion_style(struct motions *all, struct ctx *c, struct node *n, char pseudo,
    const struct style *was)
{
	struct style *st = c->st, *copy;
	struct motion *m, *next;
	bool any = false;

	if (!n->moves && st->anim_names == NULL && st->trans_times == NULL)
		return st;
	if (was != NULL && was->display != W_none && (st->display != W_none ||
	    st->trans_ways != NULL) && st->trans_times != NULL && strpbrk(st->trans_times, "123456789") !=
	    NULL)
		transitions(all, c, n, pseudo, was, st);
	else
		for (m = n->moves ? all->first : NULL; m != NULL; m = next) {
			next = m->next;
			if (m->node == n && m->pseudo == pseudo && m->kind ==
			    't' && (st->display == W_none || st->trans_times ==
			    NULL))
				take_away(all, m);
		}
	if (n->moves || st->anim_names != NULL)
		animations(all, c, n, pseudo, st);
	n->moves = false;
	for (m = all->first; m != NULL; m = m->next)
		if (m->node == n) {
			n->moves = true;
			if (m->pseudo == pseudo) {
				any = true;
				m->at = place_of(all, m);
			}
		}
	if (!any)
		return st;
	copy = arena_get(c->a, sizeof(*copy));
	*copy = *st;
	copy->base = st;
	c->st = copy;
	put_all(all, c, NULL, n, pseudo, st);
	return copy;
}

/* ---- The next moment ---- */

/* The letters inside have the same color, unless they have their own. */
static void
color_down(struct node *n, uint32_t was, uint32_t is, bool see, uint8_t was_seen,
    uint8_t seen, void (*colored)(struct page *p, struct node *svg),
    struct page *p)
{
	struct node *k;

	for (k = flat_first(n); k != NULL; k = flat_beside(k)) {
		struct style *all[] = { k->style, k->before, k->after };
		bool same_color = false, same_seen = false;
		int i, j;

		if (k->style == NULL)
			continue;
		same_color = was != is && k->style->color == was;
		same_seen = see && k->style->visibility == was_seen;
		for (i = 0; i < 3; i++) {
			struct style *st = all[i];

			if (st == NULL)
				continue;
			if (was != is && st->color == was) {
				st->color = is;
				if (st->deco_color == was)
					st->deco_color = is;
				for (j = 0; j < 4; j++)
					if (st->border_color[j] == was)
						st->border_color[j] = is;
			}
			if (same_seen)
				st->visibility = seen;
		}
		if (k->tag == TAG_svg && same_color && k->pic_own && colored !=
		    NULL)
			colored(p, k);
		if (same_color || same_seen)
			k->like = NULL;
		if (same_color || same_seen)
			color_down(k, was, is, same_seen, was_seen, seen,
			    colored, p);
	}
}

static int
weight_of(const struct motion *m)
{
	int i, w, most = 0, n = css_count();

	/* What's in a picture has its colors, too, if there's anything. */
	if (m->kind == 't')
		return css_weight(m->prop) < 2 && css_handed(m->prop) &&
		    css_draws(m->prop) && m->pseudo == 0 && flat_first(
		    m->node) != NULL ? 2 : css_weight(m->prop);
	for (i = 0; i < n; i++)
		if (m->props != NULL && m->props[i] && (w = css_weight(i)) >
		    most)
			most = w;
	for (i = 0; i < n && most < 2; i++)
		if (m->props != NULL && m->props[i] && css_draws(i) &&
		    m->pseudo == 0 && flat_first(m->node) != NULL)
			most = 2;
	return most;
}

int
motions_placed(const struct motions *all, struct node *const **nodes)
{
	*nodes = all->placed;
	return all->nplaced;
}

static void
place_add(struct motions *all, struct node *n)
{
	if (all->nplaced == all->placed_room) {
		all->placed_room = all->placed_room * 2 + 16;
		all->placed = xrealloc(all->placed, sizeof(*all->placed) *
		    (size_t)all->placed_room);
	}
	all->placed[all->nplaced++] = n;
}

int
motions_light(const struct motions *all, const struct light **styles)
{
	*styles = all->light;
	return all->nlight;
}

static void
light_add(struct motions *all, const struct style *st, const struct node *n)
{
	if (all->nlight == all->light_room) {
		all->light_room = all->light_room * 2 + 16;
		all->light = xrealloc(all->light, sizeof(*all->light) *
		    (size_t)all->light_room);
	}
	all->light[all->nlight++] = (struct light){ st, n };
}

/* Nobody sees whether it moves. Once it's shown, its styles are new anyway. */
static bool
is_hidden(const struct node *n)
{
	for (; n != NULL; n = flat_up(n))
		if (n->type == NODE_ELEMENT && (n->style == NULL ||
		    n->style->display == W_none))
			return true;
	return false;
}

enum moves
motions_tick(struct motions *all, int64_t now, const struct surround *around,
    struct arena *stays,
    void (*colored)(struct page *p, struct node *svg),
    struct page *p)
{
	struct motion *m, *k, *next;
	struct arena old = all->made;
	enum moves r = MOVES_NOTHING;

	all->now = all->last = now;
	if (all->first == NULL)
		return r;
	memset(&all->made, 0, sizeof(all->made));
	for (m = all->first; m != NULL; m = m->next) {
		float at;

		all->nlight = all->nplaced = 0;
		if (m->line != NULL)
			m->share = all->share(p, m->node, (struct span){
			    m->line, strlen(m->line) }, (struct span){ m->from,
			    strlen(m->from) }, (struct span){ m->to, strlen(
			    m->to) });
		at = m->f == NULL ? -1 : place_of(all, m);
		m->seen = m->keeps ? (at < 0 || at >= 1) != (m->at < 0 ||
		    m->at >= 1) : at != m->at;
		m->at = at;
	}
	for (m = all->first; m != NULL; m = m->next) {
		struct style **to = place_for(m->node, m->pseudo), *st = *to;
		const struct style *base;
		struct ctx c = { .around = around, .a = &all->made, .base = "",
		    .root_size = 16 * around->zoom };
		uint32_t color;
		enum moves is;
		uint8_t seen;
		struct style was;
		int w, place, order, alike;
		bool hidden;

		if (st == NULL || st->base == NULL)
			continue;
		/* Once for each element, at its first one */
		for (k = all->first; k != m; k = k->next)
			if (k->node == m->node && k->pseudo == m->pseudo)
				break;
		if (k != m)
			continue;
		/* Its own display may be what moves. */
		hidden = is_hidden(m->pseudo != 0 ? m->node : flat_up(
		    m->node));
		for (k = hidden ? NULL : m; k != NULL; k = k->next)
			if (k->node == m->node && k->pseudo == m->pseudo &&
			    k->seen) {
				w = weight_of(k);
				if (w > 1)
					css_mark(m->node, REACH_ITSELF);
				is = w > 0 ? (enum moves)(w + MOVES_LOOK) :
				    MOVES_LIGHT;
				r = is > r ? is : r;
				if (is == MOVES_PLACE)
					place_add(all, m->node);
			}
		/* The text that it had is gone in a moment: always do it. */
		base = st->base;
		color = st->color;
		seen = st->visibility;
		was = *st;
		place = st->position;
		order = st->order;
		*st = *base;
		st->base = base;
		c.st = st;
		c.parent = base;
		put_all(all, &c, stays, m->node, m->pseudo, base);
		alike = hidden ? 1 : css_alike(&was, st);
		if (alike == 2)
			light_add(all, st, m->pseudo != 0 ? NULL : m->node);
		else if (alike == 0 && r < MOVES_LOOK)
			r = MOVES_LOOK;
		if (st->position != place || st->order != order)
			r = MOVES_STYLE;
		if (m->pseudo == 0 && (st->color != color || st->visibility !=
		    seen))
			color_down(m->node, color, st->color, st->visibility !=
			    seen, seen, st->visibility, colored, p);
		if (m->pseudo == 0 && m->node->space == SPACE_SVG && colored !=
		    NULL) {
			struct node *n = m->node;

			while (n->parent != NULL && n->parent->space ==
			    SPACE_SVG)
				n = n->parent;
			if (n->tag == TAG_svg && n->pic_own && n->style !=
			    NULL)
				colored(p, n);
		}
	}
	for (m = all->first; m != NULL; m = next) {
		next = m->next;
		if (m->over && m->kind != 'a' && !(m->kind == 's' &&
		    m->after))
			take_away(all, m);
	}
	arena_free(&old);
	return r;
}

int64_t
motions_when(const struct motions *all, int64_t now)
{
	const struct motion *m;
	int64_t when = 0, t;

	for (m = all->first; m != NULL; m = m->next) {
		double at = time_of(all, m);

		if (m->line != NULL || m->hold >= 0 || (m->over && at >= (double)m->wait +
		    (double)m->time * (double)m->count) || m->f == NULL)
			continue;
		t = all->last + 16;
		if (at < (double)m->wait)
			t = all->now + (int64_t)(((double)m->wait - at) /
			    (double)(m->speed > 0 ? m->speed : 1)) + 1;
		if (t < now)
			t = now;
		if (when == 0 || t < when)
			when = t;
	}
	return when;
}

void
motions_gone(struct motions *all, struct node *n)
{
	struct motion *m, *next;
	int i, k = 0;

	for (m = all->first; m != NULL; m = next) {
		next = m->next;
		if (m->node == n)
			take_away(all, m);
	}
	/* Should it come back, this was how it looked. */
	for (i = 0; i < 4; i++) {
		struct style *st = *place_for(n, "\0bad"[i]), *base;

		if (st != NULL && st->base != NULL) {
			base = (struct style *)st->base;
			*st = *base;
			st->base = NULL;
		}
	}
	for (i = 0; i < all->nevents; i++)
		if (all->events[i].node != n)
			all->events[k++] = all->events[i];
	all->nevents = k;
}

/* ---- From scripts ---- */

int
motion_add(struct motions *all, struct node *n, const char *frames,
    const char *way)
{
	struct motion *m;
	struct span all_of = { way, strlen(way) }, one, v[8];
	const char *text;
	int k = 0;

	if (all->n > MOTIONS_MOST)
		return 0;
	/* time, wait, count, way, fill */
	while (k < 5 && span_next(&all_of, &one, ' '))
		v[k++] = one;
	if (k < 5)
		return 0;
	m = motion_new(all, n, 0, 's');
	m->time = (float)atof(v[0].s);
	m->wait = (float)atof(v[1].s);
	way_set(m, v[3], v[4], v[2]);
	text = arena_text(&m->mem, frames, strlen(frames));
	css_keys(&m->mem, text, strlen(text), &m->own);
	m->at = -1;
	return m->id;
}

float
motion_do(struct motions *all, int id, char what, float v)
{
	struct motion *m;

	for (m = all->first; m != NULL && (m->id != id || m->kind != 's'); m =
	    m->next)
		;
	if (m == NULL)
		return -1;
	if (what != 'g')
		css_mark(m->node, REACH_ITSELF);
	switch (what) {
	case 'p':
		if (m->over)
			m->start = (double)all->now;
		m->over = false;
		stop(all, m, false);
		break;
	case 's':
		stop(all, m, true);
		break;
	case 'e':
	case 't':
		if (what == 'e')
			v = m->wait + m->time * m->count;
		if (m->hold >= 0)
			m->hold = (double)v;
		else
			m->start = (double)all->now - (double)(v / m->speed);
		m->over = false;
		break;
	case 'r': {
		double t = time_of(all, m);

		m->speed = v > 0.0001f ? v : 0.0001f;
		m->start = (double)all->now - t / (double)m->speed;
		break;
	}
	case 'c':
		m->node->moves = true;
		take_away(all, m);
		return -1;
	default:
		break;
	}
	return (float)time_of(all, m);
}
