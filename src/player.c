/* SPDX-License-Identifier: 0BSD */
#include "player.h"
#include "box.h"
#include "film.h"
#include "sound.h"
#include "speaker.h"
#include "tone.h"

#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { SOURCES = 8 };
#define FILE_MOST (96u << 20)	/* what's kept of a file */
#define SCRIPT_MOST (160u << 20)	/* and of what scripts give */
#define SHOTS_MOST (56u << 20)	/* pictures that wait to be shown */
#define NEAR 0.3		/* such a hole isn't one */
#define EARLY 0.08		/* what sound needs before it's right */

/* What a decoder has to know first */
struct setup {
	int uses;
	int kind, pcm, rate, channels, w, h;
	uint8_t *head;
	size_t n;
};

struct part {
	struct packet *p;
	struct setup *set;
	unsigned run;		/* those with the same follow each other */
	bool gap;		/* but what was before it was taken out */
};

enum { FILM, SOUND };

/* All of the film or of the sound that's there, by time */
struct lane {
	struct part *v;
	int n, room;
	int at;			/* the next one that's to be decoded */
	bool torn;		/* something's missing before that one */
	int source;		/* where it's from, or -1: there's none */
	double end;		/* of what was decoded */
	size_t size;
};

struct source {
	struct player *p;
	struct box *box;
	bool script, picked, ended;
	int track[2];		/* the ones it has, or -1 */
	struct setup *set[2];
	unsigned run;
	double last[2];
	bool wait[2];		/* for one that needs nothing before it */
	uint64_t at;
	struct buf start;	/* too little yet to know what it is */
	/* For scripts */
	double shift, from, to, row_end;
	bool row, fresh;
};

struct player {
	pthread_mutex_t lock;
	pthread_cond_t cond;
	pthread_t thread;
	bool has_thread, quit;
	int wake;

	struct source src[SOURCES];
	int nsrc;
	unsigned runs_made;
	struct lane lane[2];
	bool over;
	double length;		/* that a script has set, or -1 */
	const char *bad;

	/* What's wanted */
	bool play;
	double rate, from;	/* it starts there */
	bool same_pitch;
	bool unplaced;		/* what's needed for that isn't there */

	/* The time that it is: of the voice, or else of the clock */
	bool runs;
	double base, last;
	int64_t base_at;
	struct voice *voice;
	_Atomic int64_t *late;
	uint64_t begin;		/* the voice was there at p->from */
	unsigned sound_turn, film_turn;	/* go up when it starts elsewhere */
	bool begun;		/* there's some sound since */
	bool sound_done;

	/* Pictures */
	struct shot *queue, **queue_end, *shown, *unused;
	int fit_w, fit_h;	/* how large they're shown, or 0 */
	bool fresh;		/* none is shown since it started there */
	uint64_t frames, dropped;

	struct playing was;

	/* Only the thread's */
	struct tone tone;
	struct film *film;
	struct sound *sound;
	struct setup *film_set, *sound_set;
	unsigned my_sound, my_film;
	double wrote;		/* the time after what's in tone.out */
	int given;		/* of tone.out */
	bool ending;
};

/* ---- What's there ---- */

static void
setup_drop(struct setup *s)
{
	if (s == NULL || --s->uses > 0)
		return;
	free(s->head);
	free(s);
}

static bool
used(const struct player *p, int which)
{
	return p->lane[which].source >= 0;
}

static bool
follows(const struct lane *l, int i)		/* the one before */
{
	return i > 0 && i < l->n && l->v[i].run == l->v[i - 1].run &&
	    !l->v[i].gap;
}

/* When the piece after this one comes; or when it has to */
static double
piece_end(const struct lane *l, int i)
{
	const struct part *v = &l->v[i];

	if (follows(l, i + 1) && v[1].p->time >= v->p->time)
		return v[1].p->time;
	if (v->p->lasts > 0)
		return v->p->time + v->p->lasts;
	return v->p->time + (follows(l, i) && v->p->time > v[-1].p->time ?
	    v->p->time - v[-1].p->time : 0.04);
}

static bool
joined(const struct lane *l, int i)		/* with the one before */
{
	return follows(l, i) || l->v[i].p->time <= piece_end(l, i - 1) + NEAR;
}

/* The first one that's after this moment */
static int
lane_after(const struct lane *l, double t)
{
	int a = 0, b = l->n;

	while (a < b) {
		int m = (a + b) / 2;

		if (l->v[m].p->time <= t)
			a = m + 1;
		else
			b = m;
	}
	return a;
}

/* From this moment on, how far does it go without a hole? -1: it's not there */
static double
lane_until(const struct lane *l, double t)
{
	int i = lane_after(l, t);

	if (l->n == 0 || (i == 0 && l->v[0].p->time > t + NEAR))
		return -1;
	if (i > 0 && piece_end(l, i - 1) <= t) {
		if (i == l->n || !joined(l, i))
			return i < l->n && l->v[i].p->time <= t + NEAR ?
			    lane_until(l, l->v[i].p->time) : -1;
	}
	for (i = i == 0 ? 1 : i; i < l->n && joined(l, i); i++)
		;
	return piece_end(l, i - 1);
}

static double
lane_end(const struct lane *l)
{
	return l->n == 0 ? 0 : piece_end(l, l->n - 1);
}

static double
all_end(const struct player *p)
{
	return fmax(used(p, FILM) ? lane_end(&p->lane[FILM]) : 0,
	    used(p, SOUND) ? lane_end(&p->lane[SOUND]) : 0);
}

static bool
all_has(const struct player *p, double t)
{
	int i;

	if (!used(p, FILM) && !used(p, SOUND))
		return false;
	if (p->over && t >= all_end(p) - 0.001)
		return true;
	for (i = 0; i < 2; i++)
		if (used(p, i) && lane_until(&p->lane[i], t) < 0 && !(p->over
		    && t >= lane_end(&p->lane[i]) - 0.001))
			return false;
	return true;
}

static void
lane_cut(struct lane *l, int a, int b)
{
	int i;

	if (a >= b)
		return;
	for (i = a; i < b; i++) {
		l->size -= l->v[i].p->n;
		free(l->v[i].p);
		setup_drop(l->v[i].set);
	}
	memmove(l->v + a, l->v + b, sizeof(*l->v) * (size_t)(l->n - b));
	l->n -= b - a;
	if (a > 0 && a < l->n)
		l->v[a].gap = true;
	if (l->at >= b)
		l->at -= b - a;
	else if (l->at >= a) {
		l->at = a;
		l->torn = true;
	}
}

/* With those that are of no use without them */
static void
lane_remove(struct lane *l, bool film, int a, int b)
{
	if (a >= b)
		return;
	while (film && follows(l, b) && !l->v[b].p->key)
		b++;
	lane_cut(l, a, b);
}

static void
lane_add(struct player *p, struct source *s, int which, struct packet *q)
{
	struct lane *l = &p->lane[which];
	double end = q->time + (q->lasts > 0 ? q->lasts : 0.001) - 0.0005;
	int i = l->n, k;

	if (i > 0 && l->v[i - 1].p->time > q->time)
		i = lane_after(l, q->time);
	/* What was there before makes room. */
	for (k = i; k > 0 && l->v[k - 1].p->time > q->time - 0.0005; k--)
		;
	for (; k < l->n && l->v[k].p->time < end; )
		if (l->v[k].run != s->run) {
			int e = k + 1;

			while (e < l->n && l->v[e].run != s->run &&
			    l->v[e].p->time < end)
				e++;
			lane_remove(l, which == FILM, k, e);
			i = lane_after(l, q->time);
		} else
			k++;
	if (l->n == l->room) {
		l->room = l->room * 2 + 256;
		l->v = xrealloc(l->v, sizeof(*l->v) * (size_t)l->room);
	}
	memmove(l->v + i + 1, l->v + i, sizeof(*l->v) * (size_t)(l->n - i));
	l->n++;
	if (i < l->at)
		l->at++;
	l->v[i] = (struct part){ q, s->set[which], s->run, false };
	s->set[which]->uses++;
	l->size += q->n;
}

/* ---- From the files ---- */

static struct setup *
setup_new(const struct track *t)
{
	struct setup *s = xcalloc(1, sizeof(*s));

	*s = (struct setup){ 1, t->kind, t->pcm, t->rate, t->channels, t->w,
	    t->h, NULL, t->head.n };
	s->head = xmalloc(s->n + 1);
	if (s->n > 0)
		memcpy(s->head, t->head.p, s->n);
	return s;
}

static void
source_pick(struct player *p, struct source *s)
{
	int i, which;

	s->picked = true;
	for (which = 0; which < 2; which++) {
		s->track[which] = -1;
		setup_drop(s->set[which]);
		s->set[which] = NULL;
		if (used(p, which) && p->lane[which].source != (int)(s -
		    p->src))
			continue;
		for (i = 0; i < s->box->ntracks; i++)
			if (s->box->tracks[i].kind != 0 &&
			    !s->box->tracks[i].aside &&
			    s->box->tracks[i].film == (which == FILM))
				break;
		if (i == s->box->ntracks)
			continue;
		s->track[which] = i;
		s->set[which] = setup_new(&s->box->tracks[i]);
		p->lane[which].source = (int)(s - p->src);
		s->wait[which] = which == FILM;
	}
	if (s->track[0] < 0 && s->track[1] < 0 && p->bad == NULL)
		p->bad = "There's nothing in it that can be played here";
}

static void
got(void *who, int track, struct packet *q)
{
	struct source *s = who;
	struct player *p = s->p;
	int which;

	if (!s->picked)
		source_pick(p, s);
	for (which = 0; which < 2 && s->track[which] != track; which++)
		;
	if (which == 2) {
		free(q);
		return;
	}
	if (s->script) {
		if (s->row && s->fresh) {
			s->shift = s->row_end - q->time;
			s->fresh = false;
		}
		q->time += s->shift;
	}
	/* Does it go on where it was? */
	if (q->time < s->last[which] - 0.001 || q->time > s->last[which] + (
	    which == FILM ? 5 : 1))
		s->run = ++p->runs_made;
	s->last[which] = q->time;
	if (s->script) {
		if (q->time < s->from - 0.0005 || q->time + q->lasts > s->to +
		    0.0005) {
			s->wait[which] = which == FILM;
			free(q);
			return;
		}
		if (q->time + q->lasts > s->row_end)
			s->row_end = q->time + q->lasts;
	}
	if (s->wait[which] && !q->key) {
		free(q);
		return;
	}
	s->wait[which] = false;
	lane_add(p, s, which, q);
}

/* ---- What time it is ---- */

static bool
heard(const struct player *p)		/* is there sound that tells it? */
{
	return p->voice != NULL && used(p, SOUND);
}

static double
clock_now(const struct player *p)
{
	const struct voice *v = p->voice;
	uint64_t read, wrote;
	int64_t since;
	double n, t;

	if (!heard(p)) {
		t = p->runs ? p->base + (double)(speaker_now() - p->base_at) /
		    1e6 * p->rate : p->base;
	} else {
		if (!p->begun)
			return p->from;
		read = atomic_load_explicit(&v->read, memory_order_acquire);
		since = speaker_now() - atomic_load(&v->when);
		wrote = atomic_load(&v->wrote);
		if (read < p->begin)
			return p->from;
		n = (double)(read - p->begin);
		if (p->runs && read < wrote)
			n += (double)(since < 0 ? 0 : since > 20000 ? 20000 :
			    since) * SPEAKER_RATE / 1e6;
		n -= (double)atomic_load(p->late) * SPEAKER_RATE / 1e6;
		t = p->from + fmax(n, 0) / SPEAKER_RATE * p->rate;
	}
	return fmax(t, p->last);
}

static void
wake(struct player *p)
{
	ssize_t n;

	if (p->wake >= 0) {
		n = write(p->wake, "", 1);
		(void)n;	/* If it's full, it wakes up anyway. */
	}
}

/* ---- Beginning somewhere ---- */

static void
sound_from(struct player *p, double t)
{
	struct lane *l = &p->lane[SOUND];
	int i;

	p->from = p->base = p->last = t;
	p->base_at = speaker_now();
	p->sound_turn++;
	p->begun = p->sound_done = false;
	l->torn = false;
	if (p->voice != NULL) {
		p->begin = atomic_load(&p->voice->wrote);
		atomic_store(&p->voice->drop, p->begin);
	}
	i = lane_after(l, t - EARLY);
	l->at = i > 0 ? i - 1 : 0;
}

static void
shots_clear(struct player *p)
{
	struct shot *s;

	while ((s = p->queue) != NULL) {
		p->queue = s->next;
		s->next = p->unused;
		p->unused = s;
	}
	p->queue_end = &p->queue;
}

static void
film_from(struct player *p, double t)
{
	struct lane *l = &p->lane[FILM];
	int i = lane_after(l, t + 0.0005);

	i = i > 0 ? i - 1 : 0;
	while (i > 0 && !l->v[i].p->key)
		i--;
	l->at = i;
	l->torn = false;
	p->film_turn++;
	p->fresh = true;
	shots_clear(p);
}

/* If all that's needed is there now */
static void
place(struct player *p)
{
	if (!p->unplaced || !all_has(p, p->from))
		return;
	p->unplaced = false;
	sound_from(p, p->from);
	film_from(p, p->from);
	pthread_cond_signal(&p->cond);
}

/* ---- The thread: sound ---- */

/* Takes the piece out for as long as the lock is open. */
static uint8_t *
piece_take(struct lane *l, struct part *v)
{
	uint8_t *copy;

	*v = l->v[l->at++];
	v->set->uses++;
	l->end = piece_end(l, l->at - 1);
	copy = xmalloc(sizeof(*v->p) + v->p->n);
	memcpy(copy, v->p, sizeof(*v->p) + v->p->n);
	v->p = (struct packet *)copy;
	return v->p->data;
}

static bool
lane_waits(const struct lane *l)
{
	/* A script may fill the hole. */
	return l->at >= l->n || (l->at > 0 && !joined(l, l->at));
}

static bool
lane_over(const struct player *p, const struct lane *l)
{
	return p->over && l->at >= l->n;
}

static void
sound_do(struct player *p, const struct part *v, bool first, double from,
    double rate, bool same_pitch)
{
	struct sound *s;
	int n, skip = 0;
	double gap;

	if (p->sound_set != v->set) {
		sound_free(p->sound);
		p->sound = sound_new(v->set->kind, v->set->pcm, v->set->rate,
		    v->set->channels, v->set->head, v->set->n);
		pthread_mutex_lock(&p->lock);
		setup_drop(p->sound_set);
		p->sound_set = v->set;
		v->set->uses++;
		pthread_mutex_unlock(&p->lock);
	} else if (first && p->sound != NULL)
		sound_reset(p->sound);
	s = p->sound;
	if (first) {
		p->wrote = from;
		p->tone.rate = 0;
	}
	n = s != NULL ? sound_read(s, v->p->data, v->p->n) : -1;
	if (n <= 0 || s->rate < 2000)
		return;
	if (v->p->keep != 0)
		n = v->p->keep < 0 ? 0 : v->p->keep < n ? v->p->keep : n;
	if (p->tone.rate != s->rate || p->tone.channels != s->channels) {
		tone_set(&p->tone, s->rate, s->channels, rate, same_pitch);
		p->given = 0;
	}
	gap = v->p->time - p->wrote;
	if (gap < -0.0001 && (gap < -0.02 || p->wrote == from))
		skip = (int)fmin(-gap * s->rate + 0.5, 1e9);
	else if (gap > 0.02) {
		gap = fmin(gap, 10);
		tone_quiet(&p->tone, (int)(gap * s->rate + 0.5));
		p->wrote = v->p->time;
	}
	if (skip < n) {
		tone_add(&p->tone, s->out + (size_t)skip *
		    (size_t)s->channels, n - skip);
		p->wrote += (double)(n - skip) / s->rate;
	}
}

/* True if it did something */
static bool
sound_step(struct player *p)
{
	struct lane *l = &p->lane[SOUND];
	struct voice *o = p->voice;
	struct part v;
	uint64_t wrote, read, drop;
	unsigned turn = p->sound_turn;
	double from = p->from, rate = p->rate, end;
	bool first = p->my_sound != turn, same = p->same_pitch;
	int n, i, k, left;

	if (!heard(p) || p->unplaced || p->sound_done)
		return false;
	if (first) {
		p->tone.out.n = 0;
		p->given = 0;
		p->ending = false;
	}
	left = p->tone.out.n - p->given;
	if (left > 0) {
		wrote = atomic_load(&o->wrote);
		read = atomic_load_explicit(&o->read, memory_order_acquire);
		drop = atomic_load(&o->drop);
		read = read > drop ? read : drop;
		n = VOICE_ROOM - (int)(wrote - read);
		n = n < left ? n : left;
		if (n <= 0)
			return false;
		k = (int)(wrote % VOICE_ROOM);
		i = VOICE_ROOM - k < n ? VOICE_ROOM - k : n;
		memcpy(o->s[k], p->tone.out.s + p->given, sizeof(o->s[0]) *
		    (size_t)i);
		memcpy(o->s[0], p->tone.out.s + p->given + i, sizeof(o->s[0]) *
		    (size_t)(n - i));
		atomic_store_explicit(&o->wrote, wrote + (uint64_t)n,
		    memory_order_release);
		p->given += n;
		if (!p->begun) {
			p->begun = true;
			wake(p);
		}
		return true;
	}
	p->tone.out.n = p->given = 0;
	if (lane_over(p, l)) {
		if (first) {
			p->my_sound = turn;
			p->wrote = from;
			tone_set(&p->tone, SPEAKER_RATE, 2, rate, same);
		}
		/* The film may go on without it. */
		end = used(p, FILM) ? lane_end(&p->lane[FILM]) : 0;
		if (!p->ending && p->tone.rate > 0 && end <= p->wrote + 0.01) {
			tone_end(&p->tone);
			p->ending = true;
		} else if (!p->ending && p->tone.rate > 0) {
			end = fmin(end - p->wrote, 0.1);
			tone_quiet(&p->tone, (int)ceil(end * p->tone.rate));
			p->wrote += end;
		} else {
			p->sound_done = true;
			wake(p);
		}
		return true;
	}
	if (lane_waits(l))
		return false;
	piece_take(l, &v);
	p->my_sound = turn;
	pthread_mutex_unlock(&p->lock);
	sound_do(p, &v, first, from, rate, same);
	pthread_mutex_lock(&p->lock);
	free(v.p);
	setup_drop(v.set);
	return true;
}

/* ---- The thread: pictures ---- */

static bool
film_step(struct player *p)
{
	struct lane *l = &p->lane[FILM];
	struct part v;
	struct shot *s;
	struct frame f;
	double now, end;
	unsigned turn = p->film_turn;
	size_t size = 0, need;
	int i, waits = 0;
	bool paint, good, set;
	int fit_w, fit_h;

	if (!used(p, FILM) || p->unplaced)
		return false;
	for (s = p->queue; s != NULL; s = s->next) {
		waits++;
		size += s->room + s->fit_room;
	}
	if (waits >= (p->play || p->fresh ? 8 : 1) || (waits >= 2 && size +
	    size / (size_t)waits > SHOTS_MOST))
		return false;
	now = clock_now(p);
	if (l->torn) {
		while (l->at < l->n && !l->v[l->at].p->key)
			l->at++;
		if (l->at < l->n)
			l->torn = false;
	}
	if (lane_waits(l))
		return false;
	/* If it's far too late, go on where nothing before it is needed. */
	if (p->runs && piece_end(l, l->at) < now - 0.4)
		for (i = lane_after(l, now) - 1; i > l->at; i--)
			if (l->v[i].p->key && l->v[i].run == l->v[l->at].run) {
				p->dropped += (uint64_t)(i - l->at);
				l->at = i;
				break;
			}
	end = piece_end(l, l->at);
	paint = end > p->from + 0.0005 || l->at + 1 == l->n;
	if (paint && p->runs && end < now - 0.03 && l->at + 1 < l->n && waits ==
	    0 && p->shown != NULL && now - p->shown->time < 0.3) {
		p->dropped++;
		paint = false;
	}
	p->my_film = turn;
	piece_take(l, &v);
	end = l->end;
	set = v.set != p->film_set;
	if (set) {
		setup_drop(p->film_set);
		p->film_set = v.set;
		v.set->uses++;
	}
	if ((s = p->unused) != NULL && paint)
		p->unused = s->next;
	else
		s = NULL;
	fit_w = p->fit_w;
	fit_h = p->fit_h;
	pthread_mutex_unlock(&p->lock);

	if (set) {
		film_free(p->film);
		p->film = film_new(v.set->kind, v.set->head,
		    v.set->n);
	}
	good = p->film != NULL && film_read(p->film, v.p->data, v.p->n, &f);
	if (good && paint) {
		need = (size_t)f.w * (size_t)f.h * 4;
		if (s == NULL)
			s = xcalloc(1, sizeof(*s));
		if (s->room < need) {
			free(s->px);
			s->px = xmalloc(need);
			s->room = need;
		}
		s->w = f.w;
		s->h = f.h;
		s->time = v.p->time;
		s->lasts = end - v.p->time;
		frame_paint(&f, s->px, film_crew(p->film));
		s->fit_w = fit_w == f.w && fit_h == f.h ? 0 : fit_w;
		s->fit_h = fit_h;
		need = (size_t)s->fit_w * (size_t)fit_h * 4;
		if (s->fit_room < need) {
			free(s->fit);
			s->fit = xmalloc(need);
			s->fit_room = need;
		}
		if (s->fit_w > 0)
			film_scale(s->px, f.w, f.h, s->fit, fit_w, fit_h,
			    film_crew(p->film));
	}

	pthread_mutex_lock(&p->lock);
	free(v.p);
	setup_drop(v.set);
	if (good)
		p->frames++;
	if (s == NULL)
		return true;
	if (!good || !paint || turn != p->film_turn) {
		s->next = p->unused;
		p->unused = s;
		return true;
	}
	s->next = NULL;
	*p->queue_end = s;
	p->queue_end = &s->next;
	if (p->queue == s)
		wake(p);
	return true;
}

static void *
play(void *with)
{
	struct player *p = with;
	struct timespec t;

	pthread_mutex_lock(&p->lock);
	while (!p->quit) {
		if (sound_step(p) || film_step(p))
			continue;
		if (p->runs && heard(p)) {
			clock_gettime(CLOCK_REALTIME, &t);
			t.tv_nsec += 20000000;
			if (t.tv_nsec >= 1000000000) {
				t.tv_nsec -= 1000000000;
				t.tv_sec++;
			}
			pthread_cond_timedwait(&p->cond, &p->lock, &t);
		} else
			pthread_cond_wait(&p->cond, &p->lock);
	}
	pthread_mutex_unlock(&p->lock);
	return NULL;
}

/* ---- For the page ---- */

struct player *
player_new(int to_wake)
{
	struct player *p = xcalloc(1, sizeof(*p));

	pthread_mutex_init(&p->lock, NULL);
	pthread_cond_init(&p->cond, NULL);
	p->wake = to_wake;
	p->length = -1;
	p->rate = 1;
	p->same_pitch = p->unplaced = p->fresh = true;
	p->lane[0].source = p->lane[1].source = -1;
	p->queue_end = &p->queue;
	return p;
}

static void
source_free(struct source *s)
{
	int i;

	if (s->box != NULL)
		box_free(s->box);
	for (i = 0; i < 2; i++)
		setup_drop(s->set[i]);
	buf_free(&s->start);
}

void
player_free(struct player *p)
{
	struct shot *s;
	int i;

	if (p == NULL)
		return;
	if (p->has_thread) {
		pthread_mutex_lock(&p->lock);
		p->quit = true;
		pthread_cond_signal(&p->cond);
		pthread_mutex_unlock(&p->lock);
		pthread_join(p->thread, NULL);
	}
	if (p->voice != NULL)
		atomic_store(&p->voice->on, 0);
	shots_clear(p);
	if (p->shown != NULL) {
		p->shown->next = p->unused;
		p->unused = p->shown;
	}
	while ((s = p->unused) != NULL) {
		p->unused = s->next;
		free(s->px);
		free(s->fit);
		free(s);
	}
	for (i = 0; i < 2; i++) {
		lane_cut(&p->lane[i], 0, p->lane[i].n);
		free(p->lane[i].v);
	}
	for (i = 0; i < p->nsrc; i++)
		source_free(&p->src[i]);
	film_free(p->film);
	sound_free(p->sound);
	setup_drop(p->film_set);
	setup_drop(p->sound_set);
	tone_free(&p->tone);
	pthread_cond_destroy(&p->cond);
	pthread_mutex_destroy(&p->lock);
	free(p);
}

void
player_voice(struct player *p, struct voice *v, _Atomic int64_t *late)
{
	double t;

	pthread_mutex_lock(&p->lock);
	t = clock_now(p);
	if (p->voice != NULL)
		atomic_store(&p->voice->on, 0);
	p->voice = v;
	p->late = late;
	p->runs = false;
	sound_from(p, t);
	pthread_cond_signal(&p->cond);
	pthread_mutex_unlock(&p->lock);
}

int
player_source(struct player *p, bool script)
{
	struct source *s;

	if (p->nsrc == SOURCES)
		return -1;
	pthread_mutex_lock(&p->lock);
	s = &p->src[p->nsrc++];
	*s = (struct source){ .p = p, .script = script, .track = { -1, -1 },
	    .to = 1e30 };
	pthread_mutex_unlock(&p->lock);
	return p->nsrc - 1;
}

/* What comes at the start of a file says all about what follows. */
static bool
starts_file(const uint8_t *d, size_t n)
{
	return n >= 8 && (memcmp(d, "\x1a\x45\xdf\xa3", 4) == 0 || memcmp(d +
	    4, "ftyp", 4) == 0);
}

static void
thread_begin(struct player *p)
{
	if (!p->has_thread)
		p->has_thread = pthread_create(&p->thread, NULL, play, p) == 0;
}

/* Those that were heard and seen, if it gets too much */
static void
lanes_trim(struct player *p, size_t most, double before)
{
	double now = clock_now(p) - before;
	int i, k;

	if (p->lane[0].size + p->lane[1].size <= most)
		return;
	for (i = 0; i < 2; i++) {
		struct lane *l = &p->lane[i];

		k = lane_after(l, now) - 1;
		while (i == FILM && k > 0 && !l->v[k].p->key)
			k--;
		if (k > l->at)
			k = l->at;
		if (k > 0)
			lane_cut(l, 0, k);
	}
}

static bool
feed(struct player *p, struct source *s, uint64_t at, double time,
    const uint8_t *data, size_t n)
{
	struct buf b = { 0 };
	bool ok;

	if (s->script)
		at = s->at;
	if (s->box != NULL && s->script && s->box->hold.n == 0 && starts_file(
	    data, n)) {
		box_free(s->box);
		s->box = NULL;
		s->picked = false;
	}
	if (s->box == NULL && (s->start.n > 0 || n < 12)) {
		buf_add(&s->start, data, n);
		if (s->start.n < 12)
			return true;
		b = s->start;
		s->start = (struct buf){ 0 };
		at -= b.n - n;
		data = (const uint8_t *)b.p;
		n = b.n;
	}
	if (s->box == NULL) {
		int kind = box_kind(data, n);

		if (kind == 0) {
			p->bad = "This kind of file can't be played here";
			buf_free(&b);
			return false;
		}
		s->box = box_new(kind);
		s->box->got = got;
		s->box->who = s;
		s->box->total = s->script ? 0 : s->at;
		if (s->script)
			s->at = at = 0;
	}
	ok = box_feed(s->box, at, time, data, n);
	if (s->script)
		s->at = at + n;
	buf_free(&b);
	if (!ok && p->bad == NULL)
		p->bad = s->box->bad;
	if (s->box->ready && !s->picked)
		source_pick(p, s);
	return ok;
}

bool
player_feed(struct player *p, int source, uint64_t at, double time,
    const void *data, size_t n)
{
	struct source *s = &p->src[source];
	bool ok;

	pthread_mutex_lock(&p->lock);
	if (s->script) {
		lanes_trim(p, SCRIPT_MOST, 10);
		if (p->lane[0].size + p->lane[1].size > SCRIPT_MOST) {
			pthread_mutex_unlock(&p->lock);
			return false;
		}
	} else
		lanes_trim(p, FILE_MOST, 20);
	ok = feed(p, s, at, time, data, n);
	if (used(p, 0) || used(p, 1))
		thread_begin(p);
	place(p);
	pthread_cond_signal(&p->cond);
	pthread_mutex_unlock(&p->lock);
	return ok;
}

void
player_end(struct player *p, int source)
{
	struct source *s = &p->src[source];

	pthread_mutex_lock(&p->lock);
	if (s->box != NULL)
		box_end(s->box);
	else if (p->bad == NULL)
		p->bad = "This kind of file can't be played here";
	if (s->box != NULL && !s->box->ready && p->bad == NULL)
		p->bad = "It's broken, or there's nothing in it";
	s->ended = p->over = true;
	if (used(p, 0) || used(p, 1))
		thread_begin(p);
	place(p);
	pthread_cond_signal(&p->cond);
	pthread_mutex_unlock(&p->lock);
}

void
player_over(struct player *p, bool over)
{
	pthread_mutex_lock(&p->lock);
	p->over = over;
	p->sound_done = p->sound_done && over;
	p->ending = false;
	place(p);
	pthread_cond_signal(&p->cond);
	pthread_mutex_unlock(&p->lock);
}

void
player_length(struct player *p, double length)
{
	p->length = length;
}

void
player_cut(struct player *p, int source)
{
	struct source *s = &p->src[source];

	pthread_mutex_lock(&p->lock);
	/* Another place: then it looks for where something begins. */
	s->at += (uint64_t)1 << 40;
	s->start.n = 0;
	s->last[0] = s->last[1] = -1e30;
	s->wait[FILM] = true;
	pthread_mutex_unlock(&p->lock);
}

void
player_shift(struct player *p, int source, double shift, double from,
    double to, bool row)
{
	struct source *s = &p->src[source];

	pthread_mutex_lock(&p->lock);
	s->fresh = row && (!s->row || shift != s->shift);
	if (s->fresh && shift != s->shift)
		s->row_end = shift;
	s->row = row;
	s->shift = shift;
	s->from = from;
	s->to = to;
	pthread_mutex_unlock(&p->lock);
}

double
player_shifted(const struct player *p, int source)
{
	return p->src[source].shift;
}

void
player_remove(struct player *p, int source, double from, double to)
{
	int i;

	pthread_mutex_lock(&p->lock);
	for (i = 0; i < 2; i++) {
		struct lane *l = &p->lane[i];
		int a = lane_after(l, from - 0.0005), b = lane_after(l, to -
		    0.0005);

		if (l->source == source)
			lane_remove(l, i == FILM, a, b);
	}
	if (!all_has(p, clock_now(p))) {
		p->from = clock_now(p);
		p->unplaced = true;
	}
	pthread_mutex_unlock(&p->lock);
}

void
player_clear(struct player *p, int source)
{
	struct source *s = &p->src[source];
	int i;

	pthread_mutex_lock(&p->lock);
	for (i = 0; i < 2; i++)
		if (p->lane[i].source == source)
			lane_cut(&p->lane[i], 0, p->lane[i].n);
	p->from = clock_now(p);
	p->unplaced = true;
	p->over = s->ended = false;
	s->last[0] = s->last[1] = -1e30;
	s->wait[FILM] = true;
	pthread_mutex_unlock(&p->lock);
}

uint64_t
player_where(struct player *p, int source, double time)
{
	struct box *b = p->src[source].box;

	return b == NULL ? 0 : box_where(b, time);
}

bool
player_has(struct player *p, double time)
{
	bool has;

	pthread_mutex_lock(&p->lock);
	has = all_has(p, time);
	pthread_mutex_unlock(&p->lock);
	return has;
}

double
player_first(struct player *p)
{
	double t = -1;
	int i;

	pthread_mutex_lock(&p->lock);
	for (i = 0; i < 2; i++)
		if (used(p, i)) {
			if (p->lane[i].n == 0) {
				t = -1;
				break;
			}
			t = fmax(t, p->lane[i].v[0].p->time);
		}
	pthread_mutex_unlock(&p->lock);
	return t;
}

bool
player_back(struct player *p, int source)
{
	struct box *b = p->src[source].box;
	bool back = b != NULL && b->ready && b->back;

	if (back)
		b->back = false;
	return back;
}

uint64_t
player_wants(struct player *p, int source)
{
	struct box *b = p->src[source].box;

	return b != NULL && b->ready ? box_wants(b) : 0;
}

void
player_tail(struct player *p, int source, uint64_t total, const void *data,
    size_t n)
{
	struct source *s = &p->src[source];

	/* How long the file is comes before there's a box. */
	pthread_mutex_lock(&p->lock);
	if (s->box != NULL) {
		s->box->total = total;
		if (n > 0)
			box_tail(s->box, data, n);
	} else
		s->at = total;
	pthread_mutex_unlock(&p->lock);
}

static int
lane_ranges(const struct lane *l, double (*out)[2], int most)
{
	int i, n = 0;

	for (i = 0; i < l->n; i++) {
		if (i == 0 || !joined(l, i)) {
			if (n == most)
				break;
			out[n++][0] = fmax(l->v[i].p->time, 0);
		}
		if (i + 1 == l->n || !joined(l, i + 1))
			out[n - 1][1] = piece_end(l, i);
	}
	return n;
}

int
player_ranges(struct player *p, int source, double (*out)[2], int most)
{
	double a[2][64][2], from, to;
	int n[2] = { 0, 0 }, i, k, all = 0, which;

	pthread_mutex_lock(&p->lock);
	for (which = 0; which < 2; which++) {
		const struct lane *l = &p->lane[which];

		if (l->source < 0 || (source >= 0 && l->source != source))
			continue;
		n[which] = lane_ranges(l, a[which], 64);
		/* The shorter one has nothing more. */
		if (n[which] > 0 && p->over)
			a[which][n[which] - 1][1] = all_end(p);
	}
	pthread_mutex_unlock(&p->lock);
	for (which = 0; which < 2; which++) {
		const struct lane *o = &p->lane[!which];

		if (p->lane[which].source >= 0 && (source < 0 ||
		    p->lane[which].source == source) && (o->source < 0 ||
		    (source >= 0 && o->source != source))) {
			for (i = 0; i < n[which] && i < most; i++) {
				out[i][0] = a[which][i][0];
				out[i][1] = a[which][i][1];
			}
			return i;
		}
	}
	for (i = k = 0; i < n[0] && k < n[1] && all < most; ) {
		from = fmax(a[0][i][0], a[1][k][0]);
		to = fmin(a[0][i][1], a[1][k][1]);
		if (from < to) {
			out[all][0] = from;
			out[all++][1] = to;
		}
		if (a[0][i][1] < a[1][k][1])
			i++;
		else
			k++;
	}
	return all;
}

void
player_play(struct player *p, bool on)
{
	pthread_mutex_lock(&p->lock);
	p->play = on;
	pthread_cond_signal(&p->cond);
	pthread_mutex_unlock(&p->lock);
}

void
player_seek(struct player *p, double time)
{
	pthread_mutex_lock(&p->lock);
	p->runs = false;
	sound_from(p, fmax(time, 0));
	p->fresh = p->unplaced = true;
	p->film_turn++;
	shots_clear(p);
	place(p);
	pthread_mutex_unlock(&p->lock);
}

void
player_rate(struct player *p, double rate, bool same_pitch)
{
	double t;

	rate = fmax(fmin(rate, 16), 0.0625);
	if (rate == p->rate && same_pitch == p->same_pitch)
		return;
	pthread_mutex_lock(&p->lock);
	t = clock_now(p);
	p->rate = rate;
	p->same_pitch = same_pitch;
	p->runs = false;
	sound_from(p, t);
	pthread_cond_signal(&p->cond);
	pthread_mutex_unlock(&p->lock);
}

void
player_gain(struct player *p, double gain)
{
	if (p->voice != NULL)
		atomic_store(&p->voice->gain, (uint32_t)(fmax(fmin(gain, 1),
		    0) * 65536));
}

/* How much there is from t on; and whether that's all */
static double
ahead_of(const struct player *p, double t, bool *all)
{
	double least = 1e30, u;
	int i;

	*all = p->over;
	for (i = 0; i < 2; i++) {
		if (!used(p, i))
			continue;
		u = lane_until(&p->lane[i], t);
		if (p->over && (u >= lane_end(&p->lane[i]) - 0.001 || t >=
		    lane_end(&p->lane[i]) - 0.001))
			continue;
		*all = false;
		least = fmin(least, u < 0 ? 0 : u - t);
	}
	return least > 1e29 ? fmax(all_end(p) - t, 0) : least;
}

static uint64_t
umost(uint64_t a, uint64_t b)
{
	return a > b ? a : b;
}

/* What people call it */
static const char *
dark_name(const char *s)
{
	static const struct { const char *is, *name; } all[] = {
		{ "avc", "H.264" }, { "V_MPEG4/ISO/AVC", "H.264" },
		{ "hvc", "H.265" }, { "hev", "H.265" },
		{ "V_MPEGH/ISO/HEVC", "H.265" }, { "av01", "AV1" },
		{ "V_AV1", "AV1" },
	};
	int i;

	for (i = 0; i < COUNT(all); i++)
		if (strncmp(s, all[i].is, strlen(all[i].is)) == 0)
			return all[i].name;
	return "a kind";
}

bool
player_work(struct player *p, struct playing *now, int64_t *next)
{
	struct shot *s;
	bool film_ok, sound_ok, all, runs, changed;
	int64_t wait = 100000, w, waits;
	double c, end;
	int i, k;

	pthread_mutex_lock(&p->lock);
	c = clock_now(p);
	/* The newest picture that isn't too early */
	while ((s = p->queue) != NULL && (p->fresh || s->time <= c + 0.004)) {
		p->queue = s->next;
		if (p->queue == NULL)
			p->queue_end = &p->queue;
		if (p->shown != NULL) {
			p->shown->next = p->unused;
			p->unused = p->shown;
		}
		p->shown = s;
		p->fresh = false;
	}
	memset(now, 0, sizeof(*now));
	now->film = used(p, FILM);
	now->sound = used(p, SOUND);
	now->bad = p->bad;
	now->size = p->lane[0].size + p->lane[1].size;
	now->frames = p->frames;
	now->dropped = p->dropped;
	end = all_end(p);
	for (i = 0; i < p->nsrc; i++) {
		if (p->src[i].box == NULL)
			continue;
		now->length = fmax(now->length, p->src[i].box->length);
		if (p->src[i].set[FILM] != NULL && now->w == 0) {
			now->w = p->src[i].set[FILM]->w;
			now->h = p->src[i].set[FILM]->h;
		}
		for (k = 0; k < p->src[i].box->ntracks && !now->film; k++) {
			const struct track *t = &p->src[i].box->tracks[k];

			if (t->film && t->kind == 0)
				now->dark = dark_name(t->name);
		}
	}
	if (p->length >= 0)
		now->length = p->length;
	else if (p->over && end > 0 && (now->length <= 0 || end <
	    now->length - 0.5))
		now->length = end;
	now->ahead = ahead_of(p, c, &all);

	film_ok = !used(p, FILM) || !p->fresh || (p->over &&
	    p->lane[FILM].n == 0);
	sound_ok = !heard(p) || p->begun || p->sound_done;
	now->there = !p->unplaced && film_ok && sound_ok;
	runs = p->play && now->there && !p->bad;
	/* What's to come isn't there. */
	if (runs && p->shown != NULL && p->queue == NULL && !lane_over(p,
	    &p->lane[FILM]) && lane_waits(&p->lane[FILM]) && c >
	    p->shown->time + p->shown->lasts)
		runs = false;
	waits = SPEAKER_RATE;
	if (heard(p))
		waits = (int64_t)atomic_load(&p->voice->wrote) - (int64_t)
		    umost(atomic_load(&p->voice->read), p->begin);
	if (runs && waits <= 0 && !p->sound_done)
		runs = false;
	/* Some more first, so that it doesn't stop again at once */
	if (runs && !p->runs && ((!all && now->ahead < 0.5) || (waits <
	    SPEAKER_RATE / 10 && !p->sound_done)))
		runs = false;
	if (p->over && now->there && end > 0 && (c >= end - 0.002 || (heard(
	    p) && p->sound_done && waits <= 0))) {
		now->ended = true;
		c = end;
		p->last = end;
		runs = false;
	}
	if (runs != p->runs) {
		p->base = p->last = c;
		p->base_at = speaker_now();
		p->runs = runs;
		if (p->voice != NULL)
			atomic_store(&p->voice->on, runs);
	}
	p->last = fmax(p->last, c);
	now->time = c;
	now->runs = runs;
	now->ready = !now->film && !now->sound ? READY_NOTHING : p->unplaced ||
	    !film_ok ? READY_META : all || now->ahead > 3 ? READY_ENOUGH : now->ahead >
	    0.1 ? READY_NEXT : READY_NOW;
	*next = 0;
	if (runs) {
		if (p->queue != NULL) {
			w = (int64_t)((p->queue->time - c) / p->rate * 1e6);
			wait = w < wait ? w : wait;
		}
		w = (int64_t)((end - c) / p->rate * 1e6);
		if (p->over && w < wait)
			wait = w;
		*next = now_ms() + (wait < 1000 ? 1 : (wait + 500) / 1000);
	}
	pthread_cond_signal(&p->cond);
	pthread_mutex_unlock(&p->lock);
	changed = now->ready != p->was.ready || now->length != p->was.length ||
	    now->w != p->was.w || now->h != p->was.h || now->there !=
	    p->was.there || now->runs != p->was.runs || now->ended !=
	    p->was.ended || now->bad != p->was.bad;
	p->was = *now;
	return changed;
}

const struct shot *
player_shot(const struct player *p)
{
	return p->shown;
}

void
player_fit(struct player *p, int w, int h)
{
	pthread_mutex_lock(&p->lock);
	/* A page can ask for more than any screen has. */
	p->fit_w = h <= 0 || (int64_t)w * h > 4096 * 2304 ? 0 : w;
	p->fit_h = h;
	pthread_mutex_unlock(&p->lock);
}
