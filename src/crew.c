/* SPDX-License-Identifier: 0BSD */
#include "crew.h"
#include "base.h"

#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>

static int processors = 1;

struct worker {
	struct crew *c;
	pthread_t thread;
	int who;
};

struct crew {
	pthread_mutex_t lock;
	pthread_cond_t begin, end, step;
	_Atomic int asleep;		/* until the next step */
	struct worker all[CREW_MOST];
	int workers;			/* beside the one that asks */
	void (*f)(void *arg, int i, int who);
	void *arg;
	int next, n, left;
	bool quit;
};

void
crew_look(void)
{
	long n = sysconf(_SC_NPROCESSORS_ONLN);

	processors = n < 1 ? 1 : n > CREW_MOST ? CREW_MOST : (int)n;
}

/* With the lock held, before and after */
static void
take(struct crew *c, int who)
{
	while (c->next < c->n) {
		int i = c->next++;

		pthread_mutex_unlock(&c->lock);
		c->f(c->arg, i, who);
		pthread_mutex_lock(&c->lock);
		if (--c->left == 0)
			pthread_cond_signal(&c->end);
	}
}

static void *
work(void *arg)
{
	struct worker *w = arg;
	struct crew *c = w->c;

	pthread_mutex_lock(&c->lock);
	while (!c->quit) {
		take(c, w->who);
		if (!c->quit)
			pthread_cond_wait(&c->begin, &c->lock);
	}
	pthread_mutex_unlock(&c->lock);
	return NULL;
}

struct crew *
crew_new(void)
{
	struct crew *c;
	pthread_attr_t how;
	int i;

	if (processors < 2)
		return NULL;
	c = xcalloc(1, sizeof(*c));
	pthread_mutex_init(&c->lock, NULL);
	pthread_cond_init(&c->begin, NULL);
	pthread_cond_init(&c->end, NULL);
	pthread_cond_init(&c->step, NULL);
	pthread_attr_init(&how);
	pthread_attr_setstacksize(&how, 1 << 20);
	for (i = 0; i < processors - 1; i++) {
		c->all[i].c = c;
		c->all[i].who = i + 1;
		if (pthread_create(&c->all[i].thread, &how, work, &c->all[i]) !=
		    0)
			break;
	}
	c->workers = i;
	pthread_attr_destroy(&how);
	return c;
}

void
crew_free(struct crew *c)
{
	int i;

	if (c == NULL)
		return;
	pthread_mutex_lock(&c->lock);
	c->quit = true;
	pthread_cond_broadcast(&c->begin);
	pthread_mutex_unlock(&c->lock);
	for (i = 0; i < c->workers; i++)
		pthread_join(c->all[i].thread, NULL);
	pthread_cond_destroy(&c->begin);
	pthread_cond_destroy(&c->end);
	pthread_cond_destroy(&c->step);
	pthread_mutex_destroy(&c->lock);
	free(c);
}

int
crew_size(const struct crew *c)
{
	return c != NULL ? c->workers + 1 : 1;
}

void
crew_do(struct crew *c, void (*f)(void *arg, int i, int who), void *arg, int n)
{
	int i;

	if (c == NULL || c->workers == 0 || n < 2) {
		for (i = 0; i < n; i++)
			f(arg, i, 0);
		return;
	}
	pthread_mutex_lock(&c->lock);
	c->f = f;
	c->arg = arg;
	c->next = 0;
	c->n = c->left = n;
	pthread_cond_broadcast(&c->begin);
	take(c, 0);
	while (c->left > 0)
		pthread_cond_wait(&c->end, &c->lock);
	pthread_mutex_unlock(&c->lock);
}

void
crew_tell(struct crew *c, _Atomic int *at, int far)
{
	atomic_store(at, far);
	if (c == NULL || atomic_load(&c->asleep) == 0)
		return;
	pthread_mutex_lock(&c->lock);
	pthread_cond_broadcast(&c->step);
	pthread_mutex_unlock(&c->lock);
}

void
crew_wait(struct crew *c, _Atomic int *at, int far)
{
	int i;

	/* It's mostly there, or nearly. */
	for (i = 0; i < 1000; i++)
		if (atomic_load(at) >= far)
			return;
	if (c == NULL)
		return;
	pthread_mutex_lock(&c->lock);
	atomic_fetch_add(&c->asleep, 1);
	while (atomic_load(at) < far)
		pthread_cond_wait(&c->step, &c->lock);
	atomic_fetch_sub(&c->asleep, 1);
	pthread_mutex_unlock(&c->lock);
}
