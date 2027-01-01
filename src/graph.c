/* SPDX-License-Identifier: 0BSD */
/* Web Audio: what's connected, timelines, and the thread. What each kind of
 * node does is in sounds.c. */
#include "graphint.h"
#include "usual.h"

#include <math.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef __SSE__
#include <xmmintrin.h>
#endif

enum { NODES_MOST = 1 << 16, DEEP_MOST = 3000, SWEEP = 64, MOMENTS_MOST = 1 <<
    16, CURVE_MOST = 1 << 24 };
#define NEVER 1e300

/* ---- Channels ---- */

void
bus_set(struct bus *b, int n)
{
	if (n > b->room) {
		b->s = xrealloc(b->s, sizeof(*b->s) * (size_t)n);
		b->room = n;
	}
	b->n = n;
}

void
bus_zero(struct bus *b, int n)
{
	bus_set(b, n);
	memset(b->s, 0, sizeof(*b->s) * (size_t)n);
	b->quiet = true;
}

static void
add(float *to, const float *from, float much)
{
	int i;

	for (i = 0; i < BLOCK; i++)
		to[i] += from[i] * much;
}

/* Left, right, middle, deep, and two behind: what's in more or fewer channels
 * goes where the specification says. */
void
bus_add(struct bus *to, const struct bus *from, bool speakers)
{
	static const float root = 0.70710678f;
	float (*o)[BLOCK] = to->s;
	const float (*s)[BLOCK] = (const float (*)[BLOCK])from->s;
	int a = from->n, b = to->n, i;

	if (from->quiet)
		return;
	to->quiet = false;
	if (speakers && a != b) {
		if (a == 1 && (b == 2 || b == 4)) {
			add(o[0], s[0], 1);
			add(o[1], s[0], 1);
			return;
		}
		if (a == 1 && b == 6) {
			add(o[2], s[0], 1);
			return;
		}
		if (a == 4 && b == 6) {
			for (i = 0; i < 4; i++)
				add(o[i < 2 ? i : i + 2], s[i], 1);
			return;
		}
		if (a == 2 && b == 1) {
			add(o[0], s[0], 0.5f);
			add(o[0], s[1], 0.5f);
			return;
		}
		if (a == 4 && b == 1) {
			for (i = 0; i < 4; i++)
				add(o[0], s[i], 0.25f);
			return;
		}
		if (a == 6 && b == 1) {
			add(o[0], s[0], root);
			add(o[0], s[1], root);
			add(o[0], s[2], 1);
			add(o[0], s[4], 0.5f);
			add(o[0], s[5], 0.5f);
			return;
		}
		if (a == 4 && b == 2) {
			for (i = 0; i < 4; i++)
				add(o[i & 1], s[i], 0.5f);
			return;
		}
		if (a == 6 && (b == 2 || b == 4)) {
			add(o[0], s[0], 1);
			add(o[1], s[1], 1);
			add(o[0], s[2], root);
			add(o[1], s[2], root);
			add(o[b == 2 ? 0 : 2], s[4], b == 2 ? root : 1);
			add(o[b == 2 ? 1 : 3], s[5], b == 2 ? root : 1);
			return;
		}
	}
	for (i = 0; i < a && i < b; i++)
		add(o[i], s[i], 1);
}

/* ---- Timelines ---- */

/* What moment i is about, at t, which isn't before it */
static double
value_then(const struct param *p, int i, double t)
{
	const struct moment *m = &p->v[i], *next = i + 1 < p->n ? m + 1 : NULL;
	double from = m->v, at = m->t;

	if (m->what == PARAM_TOWARD) {
		from = m->slow > 0 ? m->v + (m->from - m->v) * exp(-(t - at) /
		    m->slow) : m->v;
		at = t;
	} else if (m->what == PARAM_CURVE) {
		if (t < at + m->lasts) {
			double x = (t - at) / m->lasts * (m->n - 1);
			int k = (int)x;

			return k >= m->n - 1 ? m->curve[m->n - 1] : m->curve[k]
			    + (x - k) * (m->curve[k + 1] - m->curve[k]);
		}
		from = m->curve[m->n - 1];
		at += m->lasts;
	}
	if (next == NULL || m->what == PARAM_TOWARD || next->t <= at)
		return from;
	if (next->what == PARAM_LINE)
		return from + (next->v - from) * ((t - at) / (next->t - at));
	if (next->what == PARAM_CURVE_UP && from * next->v > 0)
		return from * pow(next->v / from, (t - at) / (next->t - at));
	return from;
}

static void
moment_drop(struct param *p, int i, int n)
{
	int k;

	if (n <= 0)
		return;
	for (k = 0; k < n; k++)
		free(p->v[i + k].curve);
	memmove(p->v + i, p->v + i + n, sizeof(*p->v) * (size_t)(p->n - i -
	    n));
	p->n -= n;
}

static double
within(const struct param *p, double v)
{
	return isnan(v) ? p->usual : v < p->least ? p->least : v > p->most ?
	    p->most : v;
}

/* Now t is past: everything before the last thing that's over goes. */
static void
catch_up(struct param *p, double t)
{
	int i;

	if (p->n == 0 || p->v[0].t > t)
		return;
	if (p->v[0].what == PARAM_TOWARD && isnan(p->v[0].from))
		p->v[0].from = p->value;
	for (i = 0; i + 1 < p->n && p->v[i + 1].t <= t; i++)
		p->v[i + 1].from = (float)value_then(p, i, p->v[i + 1].t);
	if (i > 0)
		moment_drop(p, 0, i);
}

static bool
steady(const struct param *p, double t, double end)
{
	const struct moment *m = p->v;

	if (p->n == 0 || m->t >= end)
		return true;
	if (m->t > t || (p->n > 1 && (m[1].t < end || m[1].what == PARAM_LINE ||
	    m[1].what == PARAM_CURVE_UP)))
		return false;
	if (m->what == PARAM_TOWARD)
		return fabs((m->from - m->v) * exp(-(t - m->t) / fmax(m->slow,
		    1e-9))) < 1e-7;
	return m->what != PARAM_CURVE || t >= m->t + m->lasts;
}

/* The value of each moment in this block */
void
param_do(struct graph *g, struct param *p)
{
	double t = (double)g->at;
	struct link *l;
	struct bus sum = { 0 };
	int i;

	p->still = true;
	catch_up(p, t);
	if (p->n > 0 && p->v[0].t <= t)
		p->value = (float)within(p, value_then(p, 0, t));
	if (p->each || steady(p, t, t + BLOCK))
		p->out[0] = p->value;
	else {
		p->still = false;
		for (i = 0; i < BLOCK; i++) {
			catch_up(p, t + i);
			p->out[i] = p->v[0].t > t + i ? p->value :
			    (float)value_then(p, 0, t + i);
		}
		p->value = (float)within(p, p->out[BLOCK - 1]);
	}
	/* Sound that's connected to it is added. */
	for (l = p->in; l != NULL; l = l->next_in) {
		if (l->from == NULL)
			continue;
		node_pull(g, l->from);
		if (l->from == NULL || l->from->busy || l->from->block !=
		    g->block || l->from->out[l->out].quiet)
			continue;
		if (sum.s == NULL)
			bus_zero(&sum, 1);
		bus_add(&sum, &l->from->out[l->out], true);
	}
	if (sum.s != NULL) {
		if (p->still)
			for (i = BLOCK - 1; i >= 0; i--)
				p->out[i] = p->out[0];
		p->still = p->each;
		for (i = 0; i < BLOCK; i++)
			p->out[i] += sum.s[0][i];
		free(sum.s);
	}
	for (i = 0; i < (p->still ? 1 : BLOCK); i++)
		p->out[i] = (float)within(p, p->out[i]);
}

static struct moment *
moment_add(struct param *p, double t)
{
	int i;

	if (p->n == p->room) {
		p->room = p->room > 0 ? p->room * 2 : 4;
		p->v = xrealloc(p->v, sizeof(*p->v) * (size_t)p->room);
	}
	for (i = p->n; i > 0 && p->v[i - 1].t > t; i--)
		;
	memmove(p->v + i + 1, p->v + i, sizeof(*p->v) * (size_t)(p->n - i));
	p->n++;
	memset(&p->v[i], 0, sizeof(*p->v));
	p->v[i].t = t;
	p->v[i].from = NAN;
	return &p->v[i];
}

/* What it is at t, with everything that's planned until then */
static double
value_planned(const struct param *p, double t)
{
	struct param q = *p;
	double v = p->value;
	int i;

	for (i = 0; i < p->n && p->v[i].t <= t; i++) {
		if (p->v[i].what == PARAM_TOWARD && i > 0)
			q.v[i].from = (float)value_then(&q, i - 1, p->v[i].t);
		else if (isnan(q.v[i].from))
			q.v[i].from = (float)v;
		v = value_then(&q, i, t);
	}
	return v;
}

static bool
change(struct graph *g, struct param *p, enum param_do what, double v, double
    t, double more, const float *curve, int n)
{
	double now = (double)g->at, end;
	struct moment *m;
	int i;

	switch (what) {
	case PARAM_EACH:
		p->each = v != 0;
		return true;
	case PARAM_SET:
		if (p->n == 0) {
			p->value = (float)within(p, v);
			return true;
		}
		p->value = (float)within(p, v);
		what = PARAM_AT;
		t = now;
		break;
	case PARAM_CANCEL:
		for (i = 0; i < p->n && p->v[i].t < t && !(p->v[i].what ==
		    PARAM_CURVE && p->v[i].t + p->v[i].lasts > t); i++)
			;
		moment_drop(p, i, p->n - i);
		return true;
	case PARAM_HOLD:
		t = fmax(t, now);
		v = value_planned(p, t);
		for (i = 0; i < p->n && p->v[i].t <= t; i++)
			;
		if (i < p->n && (p->v[i].what == PARAM_LINE || p->v[i].what ==
		    PARAM_CURVE_UP)) {
			p->v[i].v = (float)v;
			p->v[i].t = t;
			moment_drop(p, i + 1, p->n - i - 1);
			return true;
		}
		moment_drop(p, i, p->n - i);
		if (i > 0 && (p->v[i - 1].what == PARAM_TOWARD || (p->v[i -
		    1].what == PARAM_CURVE && p->v[i - 1].t + p->v[i -
		    1].lasts > t))) {
			/* What's left of a curve would go on otherwise. */
			if (p->v[i - 1].what == PARAM_CURVE)
				p->v[i - 1].lasts = t - p->v[i - 1].t;
			m = moment_add(p, t);
			m->what = PARAM_AT;
			m->v = (float)v;
		}
		return true;
	default:
		break;
	}
	if (p->n >= MOMENTS_MOST)
		return true;
	if (what != PARAM_LINE && what != PARAM_CURVE_UP)
		t = fmax(t, now);
	end = what == PARAM_CURVE ? t + more : t;
	for (i = 0; i < p->n; i++) {
		m = &p->v[i];
		if (m->what == PARAM_CURVE && end > m->t && t < m->t + m->lasts)
			return false;
		if (what == PARAM_CURVE && m->t > t && m->t < end)
			return false;
	}
	if (what == PARAM_LINE || what == PARAM_CURVE_UP) {
		for (i = p->n; i > 0 && p->v[i - 1].t > t; i--)
			;
		/* It begins at what was before, which is now if that's none. */
		if (i == 0) {
			m = moment_add(p, fmin(now, t));
			m->what = PARAM_AT;
			m->v = p->value;
			/* It was there first. */
			for (i = 1; i < p->n && p->v[i].t == p->v[0].t; i++)
				;
		} else if (p->v[i - 1].what == PARAM_TOWARD) {
			double from = value_planned(p, fmax(now, p->v[i -
			    1].t)), at = fmax(now, p->v[i - 1].t);

			if (p->v[i - 1].t >= now)
				moment_drop(p, i - 1, 1);
			m = moment_add(p, at);
			m->what = PARAM_AT;
			m->v = (float)from;
		}
	}
	for (i = 0; i < p->n; i++)
		if (p->v[i].t == t && p->v[i].what == what) {
			moment_drop(p, i, 1);
			break;
		}
	m = moment_add(p, t);
	m->what = what;
	m->v = (float)v;
	if (what == PARAM_TOWARD)
		m->slow = more;
	if (what == PARAM_CURVE) {
		m->lasts = fmax(more, 1e-9);
		m->curve = xmalloc(sizeof(float) * (size_t)n);
		memcpy(m->curve, curve, sizeof(float) * (size_t)n);
		m->n = n;
		m->v = curve[n - 1];
	}
	return true;
}

/* ---- Going through the nodes ---- */

static int depth;			/* only for the thread */

/* All of what comes into it, added up */
static void
inputs_do(struct graph *g, struct node *n)
{
	struct link *l;
	int i;

	for (i = 0; i < n->nin; i++) {
		struct bus *b = &n->ins[i];
		int most = 1;

		for (l = n->in[i]; l != NULL; l = l->next_in)
			if (l->from != NULL)
				node_pull(g, l->from);
		for (l = n->in[i]; l != NULL; l = l->next_in)
			if (l->from != NULL && !l->from->busy &&
			    l->from->block == g->block && l->from->out[
			    l->out].n > most)
				most = l->from->out[l->out].n;
		if (n->mode == MODE_EXACT)
			most = n->count;
		else if (n->mode == MODE_UP_TO)
			most = most < n->count ? most : n->count;
		bus_zero(b, most);
		for (l = n->in[i]; l != NULL; l = l->next_in)
			if (l->from != NULL && !l->from->busy &&
			    l->from->block == g->block)
				bus_add(b, &l->from->out[l->out], n->speakers);
	}
}

void
node_pull(struct graph *g, struct node *n)
{
	int i;

	if (n->block == g->block || n->busy || depth >= DEEP_MOST)
		return;
	n->busy = true;
	depth++;
	if (!(n->loops && node_early(n)))
		inputs_do(g, n);
	for (i = 0; i < n->np; i++)
		param_do(g, &n->p[i]);
	node_do(g, n);
	depth--;
	n->block = g->block;
	n->busy = false;
}

/* It's cut, but stays in its lists until nobody goes through them. */
static void
link_kill(struct graph *g, struct link *l)
{
	if (l->from == NULL)
		return;
	l->from = NULL;
	l->next_gone = g->gone;
	g->gone = l;
	g->changed = true;
}

static void
links_sweep(struct link **at, bool out)
{
	struct link *l;

	while ((l = *at) != NULL)
		if (l->from == NULL)
			*at = out ? l->next_out : l->next_in;
		else
			at = out ? &l->next_out : &l->next_in;
}

static void
sweep(struct graph *g)
{
	struct link *l;
	struct node *n;
	int i;

	if (g->gone == NULL)
		return;
	for (n = g->all; n != NULL; n = n->next) {
		links_sweep(&n->to, true);
		for (i = 0; i < n->nin; i++)
			links_sweep(&n->in[i], false);
		for (i = 0; i < n->np; i++)
			links_sweep(&n->p[i].in, false);
	}
	while ((l = g->gone) != NULL) {
		g->gone = l->next_gone;
		free(l);
	}
}

/* Which delays hear themselves again */
static void
loops_find(struct graph *g)
{
	struct node **todo = NULL, *n, *k;
	struct link *l;

	for (n = g->all; n != NULL; n = n->next) {
		int many = 0;

		if (!node_early(n))
			continue;
		if (todo == NULL)
			todo = xmalloc(sizeof(*todo) * (size_t)(g->many + 1));
		for (k = g->all; k != NULL; k = k->next)
			k->seen = false;
		n->loops = false;
		todo[many++] = n;
		while (many > 0) {
			k = todo[--many];
			for (l = k->to; l != NULL; l = l->next_out) {
				if (l->to == n)
					n->loops = true;
				if (l->to->seen || l->to == n)
					continue;
				l->to->seen = true;
				todo[many++] = l->to;
			}
		}
	}
	free(todo);
}

static void
node_end(struct graph *g, struct node *n)
{
	struct node **at;
	struct link *l;
	int i;

	for (i = 0; i < n->nin; i++)
		for (l = n->in[i]; l != NULL; l = l->next_in)
			link_kill(g, l);
	for (i = 0; i < n->np; i++)
		for (l = n->p[i].in; l != NULL; l = l->next_in)
			link_kill(g, l);
	for (l = n->to; l != NULL; l = l->next_out)
		link_kill(g, l);
	for (at = &g->all; *at != n; at = &(*at)->next)
		;
	*at = n->next;
	g->node[n->id] = NULL;
	g->many--;
	for (i = 0; i < n->np; i++) {
		moment_drop(&n->p[i], 0, n->p[i].n);
		free(n->p[i].v);
	}
	for (i = 0; i < n->nin; i++)
		free(n->ins[i].s);
	for (i = 0; i < n->nout; i++)
		free(n->out[i].s);
	node_free(n);
	free(n->p);
	free(n->in);
	free(n->ins);
	free(n->out);
	free(n);
}

/* What can't be heard any more, and no script knows, goes. */
static void
nodes_sweep(struct graph *g)
{
	struct node **todo = xmalloc(sizeof(*todo) * (size_t)(g->many + 1)),
	    *n, *next;
	struct link *l;
	int many = 0;

	for (n = g->all; n != NULL; n = n->next) {
		n->seen = n->held || (n->started && !n->ended);
		if (n->seen)
			todo[many++] = n;
	}
	while (many > 0) {
		n = todo[--many];
		for (l = n->to; l != NULL; l = l->next_out)
			if (l->from != NULL && !l->to->seen) {
				l->to->seen = true;
				todo[many++] = l->to;
			}
	}
	free(todo);
	for (n = g->all; n != NULL; n = next) {
		next = n->next;
		if (n->seen)
			n->unheard = 0;
		else if (n->unheard++ > node_tail(g, n) / SWEEP + 1)
			node_end(g, n);
	}
}

void
graph_tell(struct graph *g, int what, int id)
{
	ssize_t n;

	if (g->nnews == g->news_room) {
		g->news_room = g->news_room > 0 ? g->news_room * 2 : 16;
		g->news = xrealloc(g->news, sizeof(*g->news) *
		    (size_t)g->news_room);
	}
	g->news[g->nnews++] = (struct news){ what, id };
	if (g->wake >= 0) {
		n = write(g->wake, "", 1);
		(void)n;	/* If it's full, it wakes up anyway. */
	}
}

/* 128 moments more */
static void
block_do(struct graph *g)
{
	struct node *n;
	double end = (double)(g->at + BLOCK);

	g->block++;
	sweep(g);
	if (g->changed) {
		g->changed = false;
		loops_find(g);
	}
	depth = 0;
	if (g->block % SWEEP == 0) {
		nodes_sweep(g);
		sweep(g);
	}
	node_pull(g, g->node[0]);
	/* Some go on even if nobody listens. */
	for (n = g->all; n != NULL; n = n->next)
		if ((n->started && !n->ended) || n->kind == NODE_LOOK ||
		    n->kind == NODE_WORKLET)
			node_pull(g, n);
	for (n = g->all; n != NULL; n = n->next)
		if (n->loops && node_early(n) && n->block == g->block) {
			inputs_do(g, n);
			node_late(g, n);
		}
	for (n = g->all; n != NULL; n = n->next)
		if (n->started && !n->ended && node_plays(n) && (n->stop <= end
		    || n->num[SAY_DONE] != 0)) {
			n->ended = true;
			graph_tell(g, NEWS_ENDED, n->id);
		}
	g->at += BLOCK;
}

/* ---- The thread ---- */

static void
nap(struct graph *g, int64_t micro)
{
	struct timespec t = { 0, (long)micro * 1000 };

	pthread_mutex_unlock(&g->lock);
	nanosleep(&t, NULL);
	pthread_mutex_lock(&g->lock);
}

static void
keep_result(struct graph *g, const struct bus *b, int64_t at)
{
	int left = g->length - (int)at, n = left < BLOCK ? left : BLOCK, c;

	for (c = 0; c < g->channels && c < b->n && !b->quiet; c++)
		memcpy(g->result + (size_t)c * (size_t)g->length + at,
		    b->s[c], sizeof(float) * (size_t)n);
}

static void
still_step(struct graph *g)
{
	struct node *out = g->node[0];
	int i, first = -1;

	for (i = 0; i < g->npauses; i++)
		if (first < 0 || g->pause[i] < g->pause[first])
			first = i;
	if (first >= 0 && g->pause[first] <= (double)g->at) {
		g->pause[first] = g->pause[--g->npauses];
		g->runs = false;
		graph_tell(g, NEWS_WAITS, 0);
		return;
	}
	if (g->at < g->length) {
		block_do(g);
		keep_result(g, &out->out[0], g->at - BLOCK);
	}
	if (g->at >= g->length) {
		g->done = true;
		graph_tell(g, NEWS_DONE, 0);
	}
}

static void
play_step(struct graph *g)
{
	struct voice *v = g->voice;
	float two[BLOCK][2];
	struct bus b = { 0 };
	const float (*from)[2] = (const float (*)[2])two;
	int64_t now = speaker_now();
	uint64_t wrote = 0, read = 0, drop;
	int i, n = BLOCK;

	if (v != NULL) {
		wrote = atomic_load(&v->wrote);
		read = atomic_load_explicit(&v->read, memory_order_acquire);
		drop = atomic_load(&v->drop);
		read = read > drop ? read : drop;
		if (wrote - read >= (uint64_t)g->ahead) {
			nap(g, 2000);
			return;
		}
	} else {
		/* Without a voice, time goes on as well. */
		if (g->began == 0 || now - g->began > 1000000 + (int64_t)
		    ((double)g->given / g->rate * 1e6)) {
			g->began = now;
			g->given = 0;
		}
		if ((double)(now - g->began) / 1e6 * g->rate < g->given) {
			nap(g, 2000);
			return;
		}
		g->given += BLOCK;
	}
	block_do(g);
	v = g->voice;
	if (v == NULL)
		return;
	bus_zero(&b, 2);
	bus_add(&b, &g->node[0]->out[0], true);
	if (!b.quiet)
		for (i = 0; i < BLOCK && g->loud != now; i++)
			if (fabsf(b.s[0][i]) + fabsf(b.s[1][i]) > 1e-4f)
				g->loud = now;
	atomic_store(&v->gain, now - g->loud < 500000 ? 65536 : 0);
	for (i = 0; i < BLOCK; i++) {
		two[i][0] = b.s[0][i];
		two[i][1] = b.s[1][i];
	}
	free(b.s);
	if (g->rate != SPEAKER_RATE) {
		g->tone.out.n = 0;
		tone_add(&g->tone, two[0], BLOCK);
		from = (const float (*)[2])g->tone.out.s;
		n = g->tone.out.n;
	}
	for (i = 0; i < n && i < VOICE_ROOM / 2; i++)
		memcpy(v->s[(wrote + (uint64_t)i) % VOICE_ROOM], from[i],
		    sizeof(*from));
	atomic_store_explicit(&v->wrote, wrote + (uint64_t)i,
	    memory_order_release);
}

static void *
work(void *with)
{
	struct graph *g = with;

#ifdef __SSE__
	_mm_setcsr(_mm_getcsr() | 0x8040);	/* next to nothing is 0 */
#endif
	pthread_mutex_lock(&g->lock);
	while (!g->stop) {
		if (!g->runs || g->done) {
			pthread_cond_wait(&g->cond, &g->lock);
			continue;
		}
		if (g->still)
			still_step(g);
		else
			play_step(g);
		/* Who waits for it gets it. */
		if (atomic_load(&g->asks) > 0) {
			pthread_mutex_unlock(&g->lock);
			while (atomic_load(&g->asks) > 0)
				sched_yield();
			pthread_mutex_lock(&g->lock);
		}
	}
	pthread_mutex_unlock(&g->lock);
	return NULL;
}

static void
enter(struct graph *g)
{
	atomic_fetch_add(&g->asks, 1);
	pthread_mutex_lock(&g->lock);
	atomic_fetch_sub(&g->asks, 1);
}

static void
leave(struct graph *g)
{
	pthread_mutex_unlock(&g->lock);
}

/* ---- For scripts ---- */

struct clip *
clip_new(int channels, int n, double rate)
{
	size_t all = (size_t)channels * (size_t)n * sizeof(float);
	struct clip *c = all < (size_t)1 << 30 ? calloc(1, sizeof(*c) + all) :
	    NULL;

	if (c == NULL)
		return NULL;
	c->uses = 1;
	c->channels = channels;
	c->n = n;
	c->rate = rate;
	return c;
}

void
clip_drop(struct clip *c)
{
	if (c != NULL && atomic_fetch_sub(&c->uses, 1) == 1)
		free(c);
}

struct graph *
graph_new(int wake, double rate, int ahead)
{
	struct graph *g = xcalloc(1, sizeof(*g));

	pthread_mutex_init(&g->lock, NULL);
	pthread_cond_init(&g->cond, NULL);
	g->wake = wake;
	g->rate = rate;
	g->ahead = ahead < 960 ? 960 : ahead > VOICE_ROOM / 2 ? VOICE_ROOM / 2 :
	    ahead;
	g->late = &g->own_late;
	if (rate != SPEAKER_RATE)
		tone_set(&g->tone, SPEAKER_RATE, 2, rate / SPEAKER_RATE, false);
	graph_node(g, NODE_OUT, 1, 1, 0);
	g->ear = graph_node(g, NODE_EAR, 0, 0, 0);
	return g;
}

struct graph *
graph_still(int wake, double rate, int channels, int length)
{
	size_t all = (size_t)channels * (size_t)length * sizeof(float);
	struct graph *g;
	float *result = all < (size_t)1 << 30 ? calloc(1, all + 1) : NULL;

	if (result == NULL)
		return NULL;
	g = graph_new(wake, rate, 0);
	g->still = true;
	g->result = result;
	g->channels = channels;
	g->length = length;
	g->node[0]->count = channels;
	g->node[0]->mode = MODE_EXACT;
	return g;
}

void
graph_free(struct graph *g)
{
	if (g == NULL)
		return;
	if (g->threaded) {
		enter(g);
		g->stop = true;
		pthread_cond_broadcast(&g->cond);
		leave(g);
		pthread_join(g->thread, NULL);
	}
	if (g->voice != NULL)
		atomic_store(&g->voice->on, 0);
	while (g->all != NULL)
		node_end(g, g->all);
	sweep(g);
	tone_free(&g->tone);
	free(g->node);
	free(g->news);
	free(g->result);
	pthread_cond_destroy(&g->cond);
	pthread_mutex_destroy(&g->lock);
	free(g);
}

void
graph_voice(struct graph *g, struct voice *v, _Atomic int64_t *late)
{
	enter(g);
	if (g->voice != NULL)
		atomic_store(&g->voice->on, 0);
	g->voice = v;
	g->late = late != NULL ? late : &g->own_late;
	g->began = 0;
	if (v != NULL) {
		atomic_store(&v->drop, atomic_load(&v->wrote));
		atomic_store(&v->gain, 0);
		atomic_store(&v->on, g->runs);
	}
	leave(g);
}

void
graph_run(struct graph *g, bool on)
{
	pthread_attr_t a;

	enter(g);
	if (on && !g->threaded) {
		pthread_attr_init(&a);
		pthread_attr_setstacksize(&a, 4 << 20);
		g->threaded = pthread_create(&g->thread, &a, work, g) == 0;
		pthread_attr_destroy(&a);
	}
	g->runs = on;
	g->began = 0;
	if (g->voice != NULL)
		atomic_store(&g->voice->on, on);
	pthread_cond_broadcast(&g->cond);
	leave(g);
}

bool
graph_loud(const struct graph *g)
{
	return g->runs && g->loud != 0 && speaker_now() - g->loud < 500000;
}

double
graph_time(struct graph *g)
{
	double t;

	enter(g);
	t = (double)g->at / g->rate;
	leave(g);
	return t;
}

double
graph_heard(struct graph *g, double *late)
{
	double t;

	enter(g);
	*late = (double)atomic_load(g->late) / 1e6;
	if (g->voice != NULL)
		*late += (double)(atomic_load(&g->voice->wrote) - atomic_load(
		    &g->voice->read)) / SPEAKER_RATE;
	t = (double)g->at / g->rate - *late;
	leave(g);
	return t > 0 ? t : 0;
}

struct node *
graph_find(struct graph *g, int id, enum node_kind kind)
{
	struct node *n = id >= 0 && id < g->nnodes ? g->node[id] : NULL;

	return n != NULL && (kind == NODE_KINDS || n->kind == kind) ? n : NULL;
}

int
graph_node(struct graph *g, enum node_kind kind, int in, int out, int params)
{
	struct node *n;
	int i;

	if (in < 0 || in > GRAPH_CHANNELS || out < 0 || out > GRAPH_CHANNELS ||
	    params < 0 || params > 1000)
		return -1;
	enter(g);
	if (g->many >= NODES_MOST) {
		leave(g);
		return -1;
	}
	n = xcalloc(1, sizeof(*n));
	n->kind = kind;
	n->nin = in;
	n->nout = out;
	n->in = xcalloc((size_t)in + 1, sizeof(*n->in));
	n->ins = xcalloc((size_t)in + 1, sizeof(*n->ins));
	n->out = xcalloc((size_t)out + 1, sizeof(*n->out));
	for (i = 0; i < in; i++)
		bus_zero(&n->ins[i], 1);
	for (i = 0; i < out; i++)
		bus_zero(&n->out[i], 1);
	n->held = n->speakers = true;
	n->count = 2;
	n->stop = NEVER;
	node_make(g, n, params);
	for (i = 0; i < g->nnodes && g->many < g->nnodes && g->node[i] != NULL;
	    i++)
		;
	if (g->many >= g->nnodes)
		i = g->nnodes;
	if (i == g->room) {
		g->room = g->room > 0 ? g->room * 2 : 32;
		g->node = xrealloc(g->node, sizeof(struct node *) *
		    (size_t)g->room);
	}
	if (i == g->nnodes)
		g->nnodes++;
	g->node[i] = n;
	n->id = i;
	n->next = g->all;
	g->all = n;
	g->many++;
	leave(g);
	return i;
}

void
graph_drop(struct graph *g, int id)
{
	struct node *n;

	enter(g);
	if (id > 0 && id != g->ear && (n = graph_find(g, id, NODE_KINDS)) !=
	    NULL && n->kind != NODE_MEDIA)
		n->held = false;
	leave(g);
}

void
graph_link(struct graph *g, int from, int out, int to, int in, int param)
{
	struct node *a, *b;
	struct link *l, **at;

	enter(g);
	a = graph_find(g, from, NODE_KINDS);
	b = graph_find(g, to, NODE_KINDS);
	if (a == NULL || b == NULL || out < 0 || out >= a->nout || (param < 0 ?
	    in < 0 || in >= b->nin : param >= b->np)) {
		leave(g);
		return;
	}
	at = param < 0 ? &b->in[in] : &b->p[param].in;
	for (l = *at; l != NULL; l = l->next_in)
		if (l->from == a && l->out == out) {
			leave(g);
			return;
		}
	l = xcalloc(1, sizeof(*l));
	l->from = a;
	l->to = b;
	l->out = out;
	l->in = in;
	l->param = param;
	l->next_in = *at;
	*at = l;
	l->next_out = a->to;
	a->to = l;
	g->changed = true;
	leave(g);
}

bool
graph_unlink(struct graph *g, int from, int out, int to, int in, int param)
{
	struct node *a, *b;
	struct link *l;
	bool any = false;

	enter(g);
	a = graph_find(g, from, NODE_KINDS);
	b = to >= 0 ? graph_find(g, to, NODE_KINDS) : NULL;
	for (l = a != NULL ? a->to : NULL; l != NULL; l = l->next_out) {
		if (l->from == NULL || (out >= 0 && l->out != out) || (to >= 0
		    && l->to != b) || (to >= 0 && param >= 0 && l->param !=
		    param) || (to >= 0 && param < 0 && l->param >= 0) || (in >=
		    0 && l->in != in))
			continue;
		link_kill(g, l);
		any = true;
	}
	leave(g);
	return any;
}

static struct param *
param_find(struct graph *g, int id, int param)
{
	struct node *n = graph_find(g, id, NODE_KINDS);

	return n != NULL && param >= 0 && param < n->np ? &n->p[param] : NULL;
}

void
graph_param(struct graph *g, int id, int param, float usual, float least,
    float most)
{
	struct param *p;

	enter(g);
	if ((p = param_find(g, id, param)) != NULL) {
		p->value = p->usual = usual;
		p->least = least;
		p->most = most;
	}
	leave(g);
}

bool
graph_change(struct graph *g, int id, int param, enum param_do what, double v,
    double time, double more, const float *curve, int n)
{
	struct param *p;
	bool fine = true;

	if (what == PARAM_CURVE && (n < 2 || n > CURVE_MOST))
		return true;
	enter(g);
	if ((p = param_find(g, id, param)) != NULL)
		fine = change(g, p, what, v, time * g->rate, more * g->rate,
		    curve, n);
	leave(g);
	return fine;
}

double
graph_value(struct graph *g, int id, int param)
{
	struct param *p;
	double v = 0;

	enter(g);
	if ((p = param_find(g, id, param)) != NULL)
		v = (double)p->value;
	leave(g);
	return v;
}

int
graph_news(struct graph *g, struct news *out, int most)
{
	int n;

	enter(g);
	n = g->nnews < most ? g->nnews : most;
	if (n > 0) {
		memcpy(out, g->news, sizeof(*out) * (size_t)n);
		g->nnews -= n;
		memmove(g->news, g->news + n, sizeof(*out) *
		    (size_t)g->nnews);
	}
	leave(g);
	return n;
}

void
graph_pause(struct graph *g, double time)
{
	double at = ceil(time * g->rate / BLOCK) * BLOCK;
	int i;

	enter(g);
	for (i = 0; i < g->npauses && g->pause[i] != at; i++)
		;
	if (i == g->npauses && i < COUNT(g->pause))
		g->pause[g->npauses++] = at;
	leave(g);
}

const float *
graph_result(struct graph *g, int channel, int *n)
{
	*n = g->length;
	return g->still && g->done && channel >= 0 && channel < g->channels ?
	    g->result + (size_t)channel * (size_t)g->length : NULL;
}

/* For sounds.c, which has the same lock */
void
graph_enter(struct graph *g)
{
	enter(g);
}

void
graph_leave(struct graph *g)
{
	leave(g);
}
