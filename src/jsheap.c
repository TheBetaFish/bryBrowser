/* SPDX-License-Identifier: 0BSD */
/* What JavaScript's values are made of: memory that's collected when nobody
 * uses it, text, and objects whose properties are described by shapes that
 * similar objects share. */
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

#include "crew.h"
#include "jsint.h"

#define KNUTH 2654435769u

/* ---- Cells ---- */

/* Blocks of cells of the same size. They're aligned to their size, so a pointer
 * tells which block it's in. */
enum { BLOCK = 1 << 16, REGION = 1 << 21 };

/* More than that of a shape's with one more property are in a hash table. */
enum { KIDS_LIST = 8, KIDS_MOST = 1 << 14 };

struct heap_block {
	struct heap_block *next;
	uint32_t size, count, which;	/* count: 0 while it's empty */
	char pad[12];
};

static const uint16_t sizes[17] = { 16, 32, 48, 64, 80, 96, 112, 128, 160, 192,
	256, 320, 384, 512, 1024, 2048, 4096 };

static void
block_note(js *J, struct heap_block *b)
{
	uint32_t i, k;

	if (J->nblocks * 2 >= J->block_set_size) {
		struct heap_block **old = J->block_set;
		uint32_t was = J->block_set_size;

		J->block_set_size = was > 0 ? was * 2 : 256;
		J->block_set = xcalloc(J->block_set_size, sizeof(*old));
		for (i = 0; i < was; i++)
			if (old[i] != NULL) {
				J->nblocks--;
				block_note(J, old[i]);
			}
		free(old);
	}
	k = (uint32_t)((uintptr_t)b >> 16) * KNUTH;
	for (i = k & (J->block_set_size - 1); J->block_set[i] != NULL;
	    i = (i + 1) & (J->block_set_size - 1))
		;
	J->block_set[i] = b;
	J->nblocks++;
}

static struct heap_block *
block_find(const js *J, uintptr_t p)
{
	struct heap_block *want = (struct heap_block *)(p &
	    ~(uintptr_t)(BLOCK - 1));
	uint32_t i = (uint32_t)(p >> 16) * KNUTH & (J->block_set_size - 1);

	for (; J->block_set[i] != NULL; i = (i + 1) & (J->block_set_size - 1))
		if (J->block_set[i] == want)
			return want;
	return NULL;
}

static struct cell *
block_cell(struct heap_block *b, uint32_t i)
{
	return (struct cell *)((char *)(b + 1) + (size_t)i * b->size);
}

/* Blocks come from the system in large parts. After the first few, those are
 * asked for as large pages, which cost much less to come by. */
static void
region_add(js *J)
{
	char *p = mmap(NULL, REGION * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE |
	    MAP_ANON, -1, 0), *from;

	if (p == MAP_FAILED)
		js_out_of_memory(J);
	from = (char *)(((uintptr_t)p + REGION - 1) & ~(uintptr_t)(REGION - 1));
	if (from > p)
		munmap(p, (size_t)(from - p));
	if (from + REGION < p + REGION * 2)
		munmap(from + REGION, (size_t)(p + REGION * 2 - from -
		    REGION));
#ifdef MADV_HUGEPAGE
	if (J->nregions >= 4)
		madvise(from, REGION, MADV_HUGEPAGE);
#endif
	if (J->nregions == J->regions_room) {
		J->regions_room = J->regions_room * 2 + 16;
		J->regions = xrealloc(J->regions, sizeof(*J->regions) *
		    (size_t)J->regions_room);
	}
	J->regions[J->nregions++] = from;
	J->region = from;
	J->region_end = from + REGION;
}

static void
block_add(js *J, int which)
{
	struct heap_block *b;

	if (J->empty != NULL) {
		b = J->empty;
		J->empty = b->next;
		memset(b, 0, BLOCK);
	} else {
		if (J->region == J->region_end)
			region_add(J);
		b = (struct heap_block *)(void *)J->region;
		J->region += BLOCK;
		block_note(J, b);
	}
	b->size = sizes[which];
	b->which = (uint32_t)which;
	b->count = (uint32_t)((BLOCK - sizeof(*b)) / b->size);
	b->next = J->blocks[which];
	J->blocks[which] = b;
	J->nfull++;
	J->fresh[which] = block_cell(b, 0);
	J->fresh_end[which] = block_cell(b, b->count);
}

static void collect(js *J);
static bool sweep_one(js *J, int k);
static void sweep_all(js *J);

/* There's none of this size left. */
static void
cells_more(js *J, int i)
{
	int k;

	if (J->nunswept > 0) {
		/* One of others, too, so that they don't stay forever */
		for (k = 0; k < COUNT(sizes); k++)
			if (k != i && sweep_one(J, k))
				break;
		/* There can be many without any that's dead. */
		for (k = 0; k < 12 && J->free[i] == NULL; k++)
			if (!sweep_one(J, i))
				break;
	}
	if (J->free[i] == NULL)
		block_add(J, i);
}

void *
js_cell(js *J, enum cell_kind kind, size_t size)
{
	struct cell *c;
	uint64_t *p;
	size_t n;
	int i;

#ifdef JS_STRESS		/* for tests: find what isn't held */
	static unsigned stress;
	if (++stress % JS_STRESS == 0) {
		J->limit = J->nunswept > 0 ? J->limit : 0;
		if (stress % 3 == 0)
			js_collect(J);
		else
			collect(J);
	}
#endif
	if (J->used > J->limit)
		collect(J);
	for (i = size <= 128 ? (int)((size + 15) / 16) - 1 : 8;
	    sizes[i] < size; i++)
		;
	if (J->free[i] == NULL && J->fresh[i] == J->fresh_end[i])
		cells_more(J, i);
	c = J->free[i];
	if (c != NULL) {
		J->free[i] = *(struct cell **)(void *)(c + 1);
		/* They're all made of 16 bytes at a time. */
		for (p = (uint64_t *)(void *)c, n = sizes[i]; n > 0; n -= 16,
		    p += 2)
			p[0] = p[1] = 0;
	} else {
		c = J->fresh[i];
		J->fresh[i] = (struct cell *)(void *)((char *)c + sizes[i]);
	}
	c->kind = (uint8_t)kind;
	J->used += sizes[i];
	return c;
}

/* Memory that belongs to a cell. It's not from a cell itself, so it can be any
 * size. */
void *
js_memory(js *J, void *p, size_t was, size_t size)
{
	if (size > was) {
		if (J->used + (size - was) > J->most)
			sweep_all(J);
		if (J->used + (size - was) > J->most || size > (size_t)1 << 32)
			js_out_of_memory(J);
		p = realloc(p, size);
		if (p == NULL)
			js_out_of_memory(J);
		J->used += size - was;
	} else if (size == 0) {
		free(p);
		J->used -= was;
		return NULL;
	} else {
		p = xrealloc(p, size);
		J->used -= was - size;
	}
	return p;
}

/* ---- Collecting ---- */

void
js_mark_cell(js *J, void *p)
{
	struct cell *c = p;

	/* Its mark isn't looked at here: that would be a wait for the memory
	 * each time. */
	if (c == NULL)
		return;
	if (J->ngray == J->gray_room) {
		J->gray_room = J->gray_room > 0 ? J->gray_room * 2 : 4096;
		J->gray = xrealloc(J->gray, J->gray_room * sizeof(*J->gray));
	}
	J->gray[J->ngray++] = c;
}

void
js_mark(js *J, jsv v)
{
	if (JS_TAG(v) > JT_WORD)
		js_mark_cell(J, js_ptr(v));
}

/* It may be a pointer, or a number that looks like one. */
void
js_mark_maybe(js *J, uint64_t word)
{
	uintptr_t p = (uintptr_t)(word & 0xffffffffffff);
	struct heap_block *b;
	struct cell *c;
	uintptr_t at;

	if ((word >> 48 != 0 && word >> 48 <= JT_WORD) || p < 65536 ||
	    (b = block_find(J, p)) == NULL || b->count == 0)
		return;
	at = p - (uintptr_t)(b + 1);
	if (p < (uintptr_t)(b + 1) || at / b->size >= b->count)
		return;
	c = block_cell(b, (uint32_t)(at / b->size));
	if (c->kind != CELL_FREE)
		js_mark_cell(J, c);
}

static void
mark_values(js *J, const jsv *v, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
		js_mark(J, v[i]);
}

/* The last one on the list of weak maps: next_weak of all that are on it isn't
 * NULL, so nobody else adds them again. */
static struct js_map weak_end;

static void
weak_add(js *J, struct js_map *m)
{
	struct js_map *none = NULL;

	if (!__atomic_compare_exchange_n(&m->next_weak, &none, &weak_end,
	    false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
		return;
	m->next_weak = J->weak;
	J->weak = m;
}

static void
mark_object(js *J, struct js_obj *o)
{
	uint32_t i;

	js_mark_cell(J, o->shape);
	js_mark_cell(J, o->child);
	mark_values(J, o->slot, o->shape != NULL ? o->shape->n : 0);
	switch (js_class(o)) {
	case OBJ_ARRAY: case OBJ_ARGS: {
		struct js_arr *a = (struct js_arr *)o;

		mark_values(J, a->v, a->n);
		break;
	}
	case OBJ_FN: {
		struct js_fn *f = (struct js_fn *)o;

		js_mark_cell(J, f->code);
		for (i = 0; f->up != NULL && i < (uint32_t)f->code->nup; i++)
			js_mark_cell(J, f->up[i]);
		js_mark_cell(J, f->home);
		js_mark_cell(J, f->fields);
		js_mark(J, f->name);
		js_mark(J, f->data);
		break;
	}
	case OBJ_BOOL: case OBJ_NUM: case OBJ_STR: case OBJ_SYM: case OBJ_BIG:
	case OBJ_DATE: case OBJ_REGEXP:
		js_mark(J, ((struct js_wrap *)o)->v);
		break;
	case OBJ_MAP: case OBJ_SET: {
		struct js_map *m = (struct js_map *)o;

		for (i = 0; i < m->n; i++) {
			js_mark(J, m->e[i].key);
			js_mark(J, m->e[i].value);
		}
		break;
	}
	case OBJ_WEAKMAP: case OBJ_WEAKSET: case OBJ_WEAKREF:
		weak_add(J, (struct js_map *)o);
		break;
	case OBJ_ITER:
		js_mark(J, ((struct js_iter *)o)->of);
		js_mark(J, ((struct js_iter *)o)->extra);
		break;
	case OBJ_GEN: {
		struct js_gen *g = (struct js_gen *)o;

		js_mark_cell(J, g->fn);
		for (i = 0; i < (uint32_t)g->nreg; i++)
			js_mark_maybe(J, g->reg[i]);	/* some are old */
		js_mark(J, g->self);
		js_mark(J, g->promise);
		js_mark_cell(J, g->queue);
		break;
	}
	case OBJ_PROMISE: {
		struct js_promise *p = (struct js_promise *)o;

		js_mark(J, p->value);
		mark_values(J, p->then, (size_t)p->nthen * 3);
		break;
	}
	case OBJ_PROXY:
		js_mark(J, ((struct js_proxy *)o)->target);
		js_mark(J, ((struct js_proxy *)o)->handler);
		break;
	case OBJ_BUFFER:
		js_mark_cell(J, ((struct js_bytes *)o)->lent);
		break;
	case OBJ_TYPED: case OBJ_VIEW:
		js_mark_cell(J, ((struct js_typed *)o)->buf);
		break;
	case OBJ_HOST: case OBJ_MODULE: {
		struct js_host *h = (struct js_host *)o;

		js_mark(J, h->v);
		if (h->cls != NULL && h->cls->mark != NULL)
			h->cls->mark(J, o);
		break;
	}
	default:
		break;
	}
}

static void
mark_inside(js *J, struct cell *c)
{
	uint32_t i;

	switch ((enum cell_kind)c->kind) {
	case CELL_STR: {
		struct js_str *s = (struct js_str *)c;

		js_mark_cell(J, s->left);
		js_mark_cell(J, s->right);
		break;
	}
	case CELL_SYM:
		js_mark(J, ((struct js_sym *)c)->text);
		js_mark(J, ((struct js_sym *)c)->registered);
		break;
	case CELL_OBJ:
		mark_object(J, (struct js_obj *)c);
		break;
	case CELL_SHAPE: {
		struct js_shape *s = (struct js_shape *)c;

		js_mark_cell(J, s->proto);
		js_mark_cell(J, s->t);
		js_mark(J, s->kid_key);
		/* Not those with one more: they go if nobody uses them. */
		if (s->nkids == 0)
			break;
		if (J->nparents == J->parents_room) {
			J->parents_room = J->parents_room * 2 + 256;
			J->parents = xrealloc(J->parents, J->parents_room *
			    sizeof(*J->parents));
		}
		J->parents[J->nparents++] = s;
		break;
	}
	case CELL_TABLE: {
		struct js_table *t = (struct js_table *)c;

		for (i = 0; i < t->n; i++)
			js_mark(J, t->p[i].key);
		break;
	}
	case CELL_BOX:
		js_mark(J, ((struct js_box *)c)->v);
		break;
	case CELL_PAIR:
		js_mark(J, ((struct js_pair *)c)->get);
		js_mark(J, ((struct js_pair *)c)->set);
		break;
	case CELL_VALUES:
		mark_values(J, ((struct js_values *)c)->v, c->len);
		break;
	case CELL_CODE: {
		struct js_code *k = (struct js_code *)c;

		mark_values(J, k->consts, (size_t)k->nconsts);
		js_mark(J, k->name);
		js_mark_cell(J, k->source);
		for (i = 0; k->cache != NULL && i < (uint32_t)k->ncaches;
		    i++) {
			js_mark_cell(J, k->cache[i].shape);
			js_mark_cell(J, k->cache[i].next);
			js_mark_cell(J, k->cache[i].holder);
			js_mark_cell(J, k->cache[i].own);
			js_mark_cell(J, k->cache[i].from);
		}
		break;
	}
	default:
		break;
	}
}

/* Several threads can come to the same cell. It does no harm if two of them
 * look into it. */
static bool
mark_it(struct cell *c)
{
	if (__atomic_load_n(&c->mark, __ATOMIC_RELAXED))
		return false;
	__atomic_store_n(&c->mark, 1, __ATOMIC_RELAXED);
	return true;
}

/* Up to so many. False once there's nothing left. */
static bool
mark_some(js *J, size_t most)
{
	/* Those next in turn: their memory is on its way while others are
	 * looked at. It's over once there have been none all around. */
	struct cell *soon[16] = { NULL }, *c;
	int at = 0, none = 0;

	/* The last one looked at may have brought more. */
	while (none < COUNT(soon) || J->ngray > 0) {
		if (most-- == 0) {
			for (at = 0; at < COUNT(soon); at++)
				js_mark_cell(J, soon[at]);
			return true;
		}
		c = soon[at];
		soon[at] = J->ngray > 0 ? J->gray[--J->ngray] : NULL;
		if (soon[at] != NULL)
			__builtin_prefetch(soon[at]);
		none = soon[at] == NULL ? none + 1 : 0;
		at = (at + 1) % COUNT(soon);
		if (c == NULL || !mark_it(c))
			continue;
		/* Short text has nothing inside. */
		if (c->kind == CELL_BYTES || (c->kind == CELL_STR &&
		    (c->flags & STR_ROPE) == 0))
			continue;
		mark_inside(J, c);
	}
	return false;
}

/* Many of them are for several threads, each of which has its own list, and
 * gives half of it to those that have none. */
enum { MARK_ALONE = 60000, MARK_TURN = 2000, MARK_FEW = 64 };

struct markers {
	struct crew *crew;
	js *of[CREW_MOST];	/* only what js_mark() and so on look at */
	pthread_mutex_t lock;
	pthread_cond_t more;
	struct cell **gray;
	size_t ngray, room;
	int n;
	_Atomic int hungry;
};

static void
gray_move(struct cell ***to, size_t *n, size_t *room, struct cell **from,
    size_t more)
{
	if (*n + more > *room) {
		*room = (*n + more) * 2;
		*to = xrealloc(*to, *room * sizeof(**to));
	}
	if (more > 0)
		memcpy(*to + *n, from, more * sizeof(**to));
	*n += more;
}

static void
marker(void *arg, int i, int who)
{
	struct markers *m = arg;
	js *J = m->of[i];
	size_t half;

	(void)who;
	for (;;) {
		while (mark_some(J, MARK_TURN)) {
			if (atomic_load(&m->hungry) == 0 || J->ngray <
			    MARK_FEW)
				continue;
			/* The oldest: there's most behind them. */
			half = J->ngray / 2;
			pthread_mutex_lock(&m->lock);
			gray_move(&m->gray, &m->ngray, &m->room, J->gray,
			    half);
			pthread_cond_broadcast(&m->more);
			pthread_mutex_unlock(&m->lock);
			J->ngray -= half;
			memmove(J->gray, J->gray + half, J->ngray *
			    sizeof(*J->gray));
		}
		pthread_mutex_lock(&m->lock);
		atomic_fetch_add(&m->hungry, 1);
		while (m->ngray == 0 && atomic_load(&m->hungry) < m->n)
			pthread_cond_wait(&m->more, &m->lock);
		if (m->ngray == 0) {	/* None of them has any. */
			pthread_cond_broadcast(&m->more);
			pthread_mutex_unlock(&m->lock);
			return;
		}
		atomic_fetch_sub(&m->hungry, 1);
		half = m->ngray / 2 + 1;
		m->ngray -= half;
		gray_move(&J->gray, &J->ngray, &J->gray_room, m->gray +
		    m->ngray, half);
		pthread_mutex_unlock(&m->lock);
	}
}

static void
mark_all(js *J)
{
	struct markers *m = J->markers;
	int i;

	if (!mark_some(J, MARK_ALONE))
		return;
	if (m == NULL) {
		m = J->markers = xcalloc(1, sizeof(*m));
		pthread_mutex_init(&m->lock, NULL);
		pthread_cond_init(&m->more, NULL);
		m->crew = crew_new();
		m->n = crew_size(m->crew);
		for (i = 1; i < m->n; i++)
			m->of[i] = xcalloc(1, sizeof(*J));
	}
	if (m->n < 2) {
		mark_some(J, SIZE_MAX);
		return;
	}
	m->of[0] = J;
	for (i = 1; i < m->n; i++) {
		m->of[i]->block_set = J->block_set;
		m->of[i]->block_set_size = J->block_set_size;
		m->of[i]->weak = &weak_end;
	}
	m->hungry = 0;
	crew_do(m->crew, marker, m, m->n);
	for (i = 1; i < m->n; i++) {
		gray_move((struct cell ***)(void *)&J->parents, &J->nparents,
		    &J->parents_room, (struct cell **)(void *)
		    m->of[i]->parents, m->of[i]->nparents);
		m->of[i]->nparents = 0;
		while (m->of[i]->weak != &weak_end) {
			struct js_map *w = m->of[i]->weak;

			m->of[i]->weak = w->next_weak;
			w->next_weak = J->weak;
			J->weak = w;
		}
	}
}

static void
markers_free(struct markers *m)
{
	int i;

	if (m == NULL)
		return;
	crew_free(m->crew);
	for (i = 1; i < m->n; i++) {
		free(m->of[i]->gray);
		free(m->of[i]->parents);
		free(m->of[i]);
	}
	pthread_mutex_destroy(&m->lock);
	pthread_cond_destroy(&m->more);
	free(m->gray);
	free(m);
}

static bool
marked(jsv v)
{
	return JS_TAG(v) <= JT_WORD || ((struct cell *)js_ptr(v))->mark;
}

/* What weak maps hold counts only if the key is used elsewhere. */
static void
mark_weak(js *J)
{
	struct js_map *m;
	uint32_t i;
	bool more = true;

	while (more) {
		more = false;
		for (m = J->weak; m != &weak_end; m = m->next_weak)
			for (i = 0; js_class(m) == OBJ_WEAKMAP && i < m->n; i++)
				if (m->e[i].key != JS_HOLE && marked(
				    m->e[i].key) && !marked(m->e[i].value)) {
					js_mark(J, m->e[i].value);
					more = true;
				}
		mark_all(J);
	}
	while ((m = J->weak) != &weak_end) {
		J->weak = m->next_weak;
		m->next_weak = NULL;
		for (i = 0; i < m->n; i++)
			if (m->e[i].key != JS_HOLE && !marked(m->e[i].key)) {
				m->e[i].key = JS_HOLE;
				m->e[i].value = JS_UNDEF;
				m->live--;
			}
	}
}

size_t
js_code_size(const struct js_code *k)
{
	return (size_t)k->nins * 4 + (size_t)k->nconsts * sizeof(jsv) +
	    (size_t)k->npos * sizeof(*k->pos) + (size_t)k->ncaches *
	    sizeof(*k->cache) + (size_t)k->nup * sizeof(*k->up) + 64;
}

/* Everything outside of cells that belongs to this one */
static void
cell_drop(js *J, struct cell *c)
{
	switch ((enum cell_kind)c->kind) {
	case CELL_STR:
		if (c->flags & STR_OUTSIDE)
			js_memory(J, ((struct js_str *)c)->p8, (size_t)c->len <<
			    c->more, 0);
		break;
	case CELL_SHAPE: {
		struct js_shape *s = (struct js_shape *)c;

		js_memory(J, s->kids, s->kids_room * sizeof(*s->kids), 0);
		break;
	}
	case CELL_TABLE: {
		struct js_table *t = (struct js_table *)c;

		js_memory(J, t->p, t->room * sizeof(*t->p), 0);
		js_memory(J, t->hash, t->hash_size * sizeof(*t->hash), 0);
		break;
	}
	case CELL_CODE: {
		struct js_code *k = (struct js_code *)c;

		J->used -= js_code_size(k);
		free(k->ins);
		free(k->consts);
		free(k->cache);
		free(k->catches);
		free(k->up);
		free(k->pos);
		free(k->seen);
		js_fast_drop(k);
		break;
	}
	case CELL_SOURCE:
		J->used -= ((struct js_source *)c)->n;
		free(((struct js_source *)c)->text);
		free(((struct js_source *)c)->name);
		free(((struct js_source *)c)->lines);
		break;
	case CELL_OBJ: {
		struct js_obj *o = (struct js_obj *)c;

		switch (js_class(o)) {
		case OBJ_ARRAY: case OBJ_ARGS: {
			struct js_arr *a = (struct js_arr *)o;

			js_memory(J, a->v, (size_t)a->room * sizeof(jsv), 0);
			break;
		}
		case OBJ_FN: {
			struct js_fn *f = (struct js_fn *)o;

			if (f->up != js_fn_own(f))
				free(f->up);
			break;
		}
		case OBJ_MAP: case OBJ_SET: case OBJ_WEAKMAP: case OBJ_WEAKSET:
		case OBJ_WEAKREF: {
			struct js_map *m = (struct js_map *)o;

			js_memory(J, m->e, (size_t)m->room * sizeof(*m->e), 0);
			js_memory(J, m->hash, (size_t)m->hash_size *
			    sizeof(*m->hash), 0);
			break;
		}
		case OBJ_GEN: {
			struct js_gen *g = (struct js_gen *)o;

			js_memory(J, g->reg, (size_t)g->nreg * sizeof(jsv), 0);
			break;
		}
		case OBJ_PROMISE: {
			struct js_promise *p = (struct js_promise *)o;

			js_memory(J, p->then, (size_t)p->then_room * 3 *
			    sizeof(jsv), 0);
			break;
		}
		case OBJ_BUFFER: {
			struct js_bytes *b = (struct js_bytes *)o;

			if (b->lent == NULL)
				js_memory(J, b->p, b->n, 0);
			break;
		}
		case OBJ_HOST: {
			struct js_host *h = (struct js_host *)o;

			if (h->cls != NULL && h->cls->gone != NULL)
				h->cls->gone(J, o);
			break;
		}
		default:
			break;
		}
		if (c->len > 0)
			js_memory(J, o->slot, (size_t)c->len * sizeof(jsv), 0);
		break;
	}
	default:
		break;
	}
}

static uint32_t
hash_key(jsv key)
{
	uint64_t h = key * 0x9e3779b97f4a7c15u;

	return (uint32_t)(h >> 32) ^ (uint32_t)(h >> 47);
}

/* Put it into the hash table, where there's room. */
static void
kid_put(struct js_shape *s, struct js_shape *k)
{
	uint32_t i = hash_key(k->kid_key) & (s->kids_room - 1);

	while (s->kids[i] != NULL)
		i = (i + 1) & (s->kids_room - 1);
	s->kids[i] = k;
	s->nkids++;
}

/* Those that nobody uses any more aren't there much longer. */
static void
kids_sweep(struct js_shape *s)
{
	struct js_shape **old = s->kids;
	uint32_t i, room = s->kids_room;

	s->kids = xcalloc(room, sizeof(*old));
	s->nkids = 0;
	for (i = 0; i < room; i++)
		if (old[i] != NULL && old[i]->c.mark)
			kid_put(s, old[i]);
	free(old);
}

/* Atoms are found by their hash, and a part of that is in the table, too: most
 * of those that are in the way needn't even be looked at. Pointers have only 48
 * bits. */
#define ATOM_AT(a) ((struct js_str *)(uintptr_t)((a) & 0xffffffffffffu))
#define ATOM_IS(a, hash) ((a) >> 48 == (hash) >> 16)

/* What can't be found any more must not be found by others, either. The cells
 * themselves can wait: nobody looks at them. */
static void
sweep(js *J)
{
	uint32_t i;
	size_t p;
	int k;

	for (p = 0; p < J->nparents; p++) {
		struct js_shape *s = J->parents[p];
		uint32_t n = 0, m;

		if (s->kids_room > KIDS_LIST) {
			kids_sweep(s);
			continue;
		}
		for (m = 0; m < s->nkids; m++)
			if (s->kids[m]->c.mark)
				s->kids[n++] = s->kids[m];
		s->nkids = n;
	}
	J->nparents = 0;
	memset(J->pairs, 0, sizeof(J->pairs));
	for (i = 0; i < J->atoms_size; i++) {
		__builtin_prefetch(ATOM_AT(J->atoms[(i + 24) & (J->atoms_size -
		    1)]));
		if (J->atoms[i] > 1 && !ATOM_AT(J->atoms[i])->c.mark)
			J->atoms[i] = 1;
	}
	for (k = 0; k < COUNT(sizes); k++) {
		J->free[k] = J->fresh[k] = J->fresh_end[k] = NULL;
		J->unswept[k] = J->blocks[k];
		J->blocks[k] = NULL;
	}
	J->nunswept = J->nfull;
}

static void
limit_set(js *J)
{
	J->left = J->used;
	J->limit = J->used * 2 + J->step;
	if (J->limit > J->most)
		J->limit = J->used + (J->most - J->used) / 2;
}

/* What's dead in one more block can be used again. False if there's none */
static bool
sweep_one(js *J, int k)
{
	struct heap_block *b = J->unswept[k];
	struct cell *was = J->free[k];
	bool any = false;
	uint32_t i;

	if (b == NULL)
		return false;
	J->unswept[k] = b->next;
	for (i = b->count; i-- > 0;) {
		struct cell *c = block_cell(b, i);

		if (c->mark) {
			c->mark = 0;
			any = true;
			continue;
		}
		if (c->kind != CELL_FREE) {
			cell_drop(J, c);
			J->used -= b->size;
			c->kind = CELL_FREE;
		}
		*(struct cell **)(void *)(c + 1) = J->free[k];
		J->free[k] = c;
	}
	if (any) {
		b->next = J->blocks[k];
		J->blocks[k] = b;
	} else {
		/* Others can have this one. */
		J->free[k] = was;
		b->count = 0;
		b->next = J->empty;
		J->empty = b;
		J->nfull--;
	}
	if (--J->nunswept == 0)
		limit_set(J);
	return true;
}

static bool
sweep_any(js *J)
{
	int k;

	for (k = 0; k < COUNT(sizes) && J->nunswept > 0; k++)
		if (sweep_one(J, k))
			return true;
	return false;
}

static void
sweep_all(js *J)
{
	while (sweep_any(J))
		;
}

#if defined(__clang__) || defined(__GNUC__)
__attribute__((noinline, no_sanitize("address")))
#endif
static void
mark_c_stack(js *J)
{
	jmp_buf registers;
	const char *p;

	__builtin_unwind_init();
	_setjmp(registers);
	p = (const char *)((uintptr_t)&registers & ~(uintptr_t)7);
	for (; p + 8 <= J->c_stack; p += 8)
		js_mark_maybe(J, *(const uint64_t *)(const void *)p);
}

/* Marks what's still used. The rest goes bit by bit, whenever there's need for
 * new cells or time for that, as it would take even longer than this. */
static void
collect(js *J)
{
	struct js_frame *f;
	jsv *v;
	int i;

	if (J->collecting)
		return;
	if (J->nunswept > 0) {		/* from the last time */
		for (i = 0; i < (J->used > J->most / 8 * 7 ? INT_MAX :
		    200); i++)
			if (!sweep_any(J))
				break;
		if (J->nunswept > 0)
			J->limit = J->used + ((size_t)2 << 20);
		if (J->used <= J->limit)
			return;
	}
	J->collecting = true;
	for (i = 0; i < N_COUNT; i++)
		js_mark(J, J->names[i]);
	for (i = 0; i < S_COUNT; i++)
		js_mark(J, J->syms[i]);
	mark_values(J, J->letters, COUNT(J->letters));
	mark_values(J, J->words, COUNT(J->words));
	mark_values(J, J->keep, COUNT(J->keep));
	for (i = 0; i < P_COUNT; i++)
		js_mark_cell(J, J->protos[i]);
	js_mark_cell(J, J->no_proto);
	js_mark_cell(J, J->global);
	js_mark_cell(J, J->lexical);
	js_mark(J, J->eval_fn);
	js_mark(J, J->direct_fn);
	js_mark(J, J->eval_out);
	js_mark(J, J->throw_type_error);
	js_mark(J, J->array_values);
	js_mark(J, J->promise_ctor);
	js_mark(J, J->array_ctor);
	mark_values(J, J->iter_next, 4);
	js_mark(J, J->regexp_exec);
	js_mark(J, J->registry);
	js_mark(J, J->regexps);
	js_mark(J, J->regexp_ctor);
	js_mark_cell(J, J->re_names);
	js_mark(J, J->error);
	js_mark_cell(J, J->args_shape[0]);
	js_mark_cell(J, J->args_shape[1]);
	js_mark_cell(J, J->result_shape);
	js_mark(J, J->target);
	js_mark_cell(J, J->callee);
	if (J->wasm_mark != NULL)
		J->wasm_mark(J);
	for (i = J->job_at; i < J->njobs; i++)
		mark_values(J, J->jobs[i].v, 5);
	mark_values(J, J->lost, (size_t)J->nlost);
	js_modules_mark(J);
	if (J->mark != NULL)
		J->mark(J);
	for (f = J->frame; f != NULL; f = f->outer) {
		js_mark_cell(J, f->fn);
		js_mark_cell(J, f->code);
		js_mark(J, f->self);
		js_mark(J, f->target);
		js_mark_cell(J, f->gen);
	}
	/* What's left over from before may not be there any more. */
	if (J->stack != NULL)
		for (v = J->stack; v < J->stack_end && v < J->sp + 512; v++)
			js_mark_maybe(J, *v);
	mark_c_stack(J);
	mark_all(J);
	mark_weak(J);
	sweep(J);
	memset(J->ways, 0, sizeof(J->ways));
	J->limit = J->used + J->step;
	if (J->limit > J->most)
		J->limit = J->used + (J->most - J->used) / 2;
	J->collecting = false;
	if (J->used > J->most / 8 * 7)
		sweep_all(J);
	if (J->used > J->most)
		js_out_of_memory(J);
}

/* All at once */
void
js_collect(js *J)
{
	sweep_all(J);
	J->limit = 0;
	collect(J);
	sweep_all(J);
}

/* There's time now: nobody waits for anything. */
bool
js_rest(js *J, bool ask)
{
	struct heap_block *b;
	int i;

	if (J->nunswept > 0) {
		for (i = 0; i < 100 && !ask && sweep_any(J); i++)
			;
		if (ask || J->nunswept > 0)
			return true;
		/* The system can have what isn't needed, but for the
		 * beginning. */
		for (b = J->empty; b != NULL; b = b->next)
			madvise((char *)b + 4096 * 4, BLOCK - 4096 * 4,
			    MADV_DONTNEED);
		return true;
	}
	if (J->used < J->left + J->left / 2 + ((size_t)48 << 20))
		return false;
	if (ask)
		return true;
	J->limit = 0;
	collect(J);
	return true;
}

static size_t memory;		/* that the machine has */

void
js_measure(void)
{
	long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGESIZE);

	memory = pages > 0 && size > 0 ? (size_t)pages * (size_t)size : 0;
}

/* ---- Text ---- */

struct js_str *
js_str_make(js *J, size_t n, bool wide)
{
	size_t bytes = n << wide;
	struct js_str *s;

	if (n > 1 << 29)
		js_fail(J, P_RANGE_ERROR, "Invalid string length");
	if (bytes <= 1000) {
		s = js_cell(J, CELL_STR, sizeof(*s) + (bytes > 8 ? bytes - 8 :
		    0));
		s->p8 = s->room;
	} else {
		uint8_t *p = js_memory(J, NULL, 0, bytes);

		s = js_cell(J, CELL_STR, sizeof(*s));
		s->c.flags = STR_OUTSIDE;
		s->p8 = p;
	}
	s->c.more = wide;
	s->c.len = (uint32_t)n;
	return s;
}

jsv
js_unit(js *J, unsigned c)
{
	struct js_str *s;

	if (c < 256)
		return J->letters[c];
	s = js_str_make(J, 1, true);
	s->p16[0] = (uint16_t)c;
	return js_from_str(s);
}

jsv
js_units(js *J, const uint16_t *p, size_t n)
{
	struct js_str *s;
	unsigned all = 0;
	size_t i;

	for (i = 0; i < n; i++)
		all |= p[i];
	if (n == 1)
		return js_unit(J, all);
	s = js_str_make(J, n, all > 255);
	if (all > 255)
		memcpy(s->p16, p, n * 2);
	else
		for (i = 0; i < n; i++)
			s->p8[i] = (uint8_t)p[i];
	return js_from_str(s);
}

/* One character. What's broken counts as U+FFFD, but halves of pairs that
 * js_utf8 wrote are read again. */
static const char *
utf8_next(const char *s, const char *end, uint32_t *c)
{
	const uint8_t *p = (const uint8_t *)s;
	size_t n = (size_t)(end - s);

	*c = 0xfffd;
	if (p[0] < 0x80)
		*c = p[0];
	else if (p[0] >= 0xc2 && p[0] < 0xe0 && n > 1 && p[1] >> 6 == 2) {
		*c = (p[0] & 31u) << 6 | (p[1] & 63u);
		return s + 2;
	} else if (p[0] >> 4 == 14 && n > 2 && p[1] >> 6 == 2 && p[2] >> 6 ==
	    2 && (p[0] > 0xe0 || p[1] >= 0xa0)) {
		*c = (p[0] & 15u) << 12 | (p[1] & 63u) << 6 | (p[2] & 63u);
		return s + 3;
	} else if (p[0] >= 0xf0 && p[0] < 0xf5 && n > 3 && p[1] >> 6 == 2 &&
	    p[2] >> 6 == 2 && p[3] >> 6 == 2) {
		*c = (p[0] & 7u) << 18 | (p[1] & 63u) << 12 | (p[2] & 63u) <<
		    6 | (p[3] & 63u);
		if (*c >= 0x10000 && *c < 0x110000)
			return s + 4;
		*c = 0xfffd;
	}
	return s + 1;
}

jsv
js_text_n(js *J, const char *p, size_t n)
{
	const char *q, *end = p + n;
	struct js_str *s;
	size_t len = 0;
	uint32_t c, most = 0;

	for (q = p; q < end && (*q & 0x80) == 0; q++)
		;
	if (q == end) {
		if (n == 1)
			return J->letters[(uint8_t)*p];
		s = js_str_make(J, n, false);
		if (n > 0)
			memcpy(s->p8, p, n);
		return js_from_str(s);
	}
	for (q = p; q < end; len += c > 0xffff ? 2 : 1) {
		q = utf8_next(q, end, &c);
		most = c > most ? c : most;
	}
	s = js_str_make(J, len, most > 255);
	for (len = 0, q = p; q < end;) {
		q = utf8_next(q, end, &c);
		if (most < 256)
			s->p8[len++] = (uint8_t)c;
		else if (c > 0xffff) {
			s->p16[len++] = (uint16_t)(0xd7c0 + (c >> 10));
			s->p16[len++] = (uint16_t)(0xdc00 | (c & 0x3ff));
		} else
			s->p16[len++] = (uint16_t)c;
	}
	return js_from_str(s);
}

jsv
js_text(js *J, const char *s)
{
	return js_text_n(J, s, strlen(s));
}

jsv
js_text_buf(js *J, struct buf *b)
{
	char *p = NULL;
	size_t n = b->n;

	/* It could fail, and then the buffer would be lost. */
	if (n > 0) {
		p = js_bytes(J, n);
		memcpy(p, b->p, n);
	}
	buf_free(b);
	return js_text_n(J, p, n);
}

static void
units_copy(const struct js_str *s, uint32_t from, uint32_t n, void *to,
    bool wide)
{
	uint32_t i;

	if (s->c.more && wide)
		memcpy(to, s->p16 + from, (size_t)n * 2);
	else if (!s->c.more && !wide)
		memcpy(to, s->p8 + from, n);
	else if (wide)
		for (i = 0; i < n; i++)
			((uint16_t *)to)[i] = s->p8[from + i];
	else
		for (i = 0; i < n; i++)
			((uint8_t *)to)[i] = (uint8_t)s->p16[from + i];
}

/* Text that was joined is only put together when somebody looks at it. */
struct js_str *
js_flat(js *J, jsv v)
{
	struct js_str *s = js_str(v), *n, **todo, *few[64];
	size_t count = 0, room = 64, bytes;
	uint32_t at;
	uint8_t *p;

	if ((s->c.flags & STR_ROPE) == 0)
		return s;
	bytes = (size_t)s->c.len << s->c.more;
	p = js_memory(J, NULL, 0, bytes);
	todo = few;
	todo[count++] = s;
	at = s->c.len;
	/* From the end, since the left side is usually the deep one. */
	while (count > 0) {
		n = todo[--count];
		if (n->c.flags & STR_ROPE) {
			if (count + 2 > room) {
				struct js_str **more = xmalloc(room * 2 *
				    sizeof(*more));

				memcpy(more, todo, count * sizeof(*more));
				if (todo != few)
					free(todo);
				todo = more;
				room *= 2;
			}
			todo[count++] = n->left;
			todo[count++] = n->right;
		} else {
			at -= n->c.len;
			units_copy(n, 0, n->c.len, p + ((size_t)at <<
			    s->c.more), s->c.more);
		}
	}
	if (todo != few)
		free(todo);
	s->c.flags = (uint8_t)((s->c.flags & ~STR_ROPE) | STR_OUTSIDE);
	s->p8 = p;
	s->right = NULL;
	return s;
}

jsv
js_join(js *J, jsv a, jsv b)
{
	struct js_str *x = js_str(a), *y = js_str(b), *s;
	size_t n = (size_t)x->c.len + y->c.len;
	bool wide = x->c.more || y->c.more;

	if (x->c.len == 0)
		return b;
	if (y->c.len == 0)
		return a;
	if (n < 64 && !((x->c.flags | y->c.flags) & STR_ROPE)) {
		s = js_str_make(J, n, wide);
		units_copy(x, 0, x->c.len, s->p8, wide);
		units_copy(y, 0, y->c.len, s->p8 + ((size_t)x->c.len << wide),
		    wide);
		return js_from_str(s);
	}
	if (n > 1 << 29)
		js_fail(J, P_RANGE_ERROR, "Invalid string length");
	s = js_cell(J, CELL_STR, sizeof(*s));
	s->c.flags = STR_ROPE;
	s->c.more = wide;
	s->c.len = (uint32_t)n;
	s->left = x;
	s->right = y;
	return js_from_str(s);
}

jsv
js_part(js *J, jsv v, uint32_t from, uint32_t to)
{
	struct js_str *s = js_flat(J, v), *r;
	bool wide = s->c.more;
	uint32_t i;

	if (to > s->c.len)
		to = s->c.len;
	if (from >= to)
		return NAME(empty);
	if (from == 0 && to == s->c.len)
		return v;
	if (to - from == 1)
		return js_unit(J, js_unit_at(s, from));
	if (wide) {
		for (i = from; i < to && s->p16[i] < 256; i++)
			;
		wide = i < to;
	}
	r = js_str_make(J, to - from, wide);
	units_copy(s, from, to - from, r->p8, wide);
	return js_from_str(r);
}

static uint32_t
hash_units(const struct js_str *s)
{
	uint32_t h = 2166136261u, i;

	if (s->c.more)
		for (i = 0; i < s->c.len; i++)
			h = (h ^ s->p16[i]) * 16777619u;
	else
		for (i = 0; i < s->c.len; i++)
			h = (h ^ s->p8[i]) * 16777619u;
	h ^= h >> 15;
	return h != 0 ? h : 1;
}

static bool
same_units(const struct js_str *a, const struct js_str *b)
{
	uint32_t i;

	if (a == b)
		return true;
	if (a->c.len != b->c.len)
		return false;
	if (a->c.more == b->c.more)
		return memcmp(a->p8, b->p8, (size_t)a->c.len << a->c.more) ==
		    0;
	for (i = 0; i < a->c.len; i++)
		if (js_unit_at(a, i) != js_unit_at(b, i))
			return false;
	return true;
}

bool
js_same_text(js *J, jsv a, jsv b)
{
	if (a == b)
		return true;
	if (js_len(a) != js_len(b) || (js_str(a)->c.flags & js_str(b)->c.flags
	    & STR_ATOM))
		return false;
	return same_units(js_flat(J, a), js_flat(J, b));
}

int
js_compare_text(js *J, jsv a, jsv b)
{
	struct js_str *x = js_flat(J, a), *y = js_flat(J, b);
	uint32_t n = x->c.len < y->c.len ? x->c.len : y->c.len, i;

	for (i = 0; i < n; i++) {
		int d = (int)js_unit_at(x, i) - (int)js_unit_at(y, i);

		if (d != 0)
			return d;
	}
	return x->c.len < y->c.len ? -1 : x->c.len > y->c.len;
}

/* The same text always gives the same atom. */
jsv
js_atom(js *J, jsv v)
{
	struct js_str *s = js_flat(J, v);
	uint32_t i, dead;

	if (s->c.flags & STR_ATOM)
		return v;
	if (s->hash == 0)
		s->hash = hash_units(s);
	if (J->natoms * 2 >= J->atoms_size) {
		uint64_t *old = J->atoms;
		uint32_t was = J->atoms_size, k;

		/* Those that are gone counted too. */
		for (J->natoms = 0, i = 0; i < was; i++)
			J->natoms += old[i] > 1;
		J->atoms_size = was > 0 ? was : 4096;
		while (J->natoms * 3 >= J->atoms_size)
			J->atoms_size *= 2;
		J->atoms = xcalloc(J->atoms_size, sizeof(*old));
		for (i = 0; i < was; i++) {
			if (old[i] <= 1)
				continue;
			for (k = ATOM_AT(old[i])->hash & (J->atoms_size - 1);
			    J->atoms[k] != 0; k = (k + 1) & (J->atoms_size -
			    1))
				;
			J->atoms[k] = old[i];
		}
		free(old);
	}
	dead = UINT32_MAX;
	for (i = s->hash & (J->atoms_size - 1); J->atoms[i] != 0;
	    i = (i + 1) & (J->atoms_size - 1)) {
		if (J->atoms[i] == 1) {
			if (dead == UINT32_MAX)
				dead = i;
		} else if (ATOM_IS(J->atoms[i], s->hash) && same_units(
		    ATOM_AT(J->atoms[i]), s))
			return js_from_str(ATOM_AT(J->atoms[i]));
	}
	J->atoms[dead != UINT32_MAX ? dead : i] = (uintptr_t)s |
	    (uint64_t)(s->hash >> 16) << 48;
	/* Those that are gone still make the way longer. */
	J->natoms += dead == UINT32_MAX;
	s->c.flags |= STR_ATOM;
	return v;
}

jsv
js_atom_text(js *J, const char *s, size_t n)
{
	uint32_t h = JS_HASH_START, i;
	jsv *few = NULL, v;

	/* Most names in scripts have been made short. */
	if (n == 1 && (s[0] & 0x80) == 0)
		return J->letters[(uint8_t)s[0]];
	if (n == 2 && ((s[0] | s[1]) & 0x80) == 0) {
		few = &J->pairs[(uint8_t)s[0]][(uint8_t)s[1]];
		if (*few != 0)
			return *few;
	}
	for (i = 0; i < n && (s[i] & 0x80) == 0; i++)
		h = JS_HASH_NEXT(h, s[i]);
	v = i == n ? js_atom_hashed(J, s, n, h) : js_atom(J, js_text_n(J, s,
	    n));
	if (few != NULL)
		*few = v;
	return v;
}

jsv
js_atom_hashed(js *J, const char *s, size_t n, uint32_t h)
{
	uint32_t i;

	/* Most of them are there already. */
	h ^= h >> 15;
	h = h != 0 ? h : 1;
	if (J->atoms_size > 0)
		for (i = h & (J->atoms_size - 1); J->atoms[i] != 0;
		    i = (i + 1) & (J->atoms_size - 1)) {
			struct js_str *t = ATOM_AT(J->atoms[i]);

			if (ATOM_IS(J->atoms[i], h) && J->atoms[i] != 1 &&
			    t->hash == h && t->c.len == n && !t->c.more &&
			    memcmp(t->p8, s, n) == 0)
				return js_from_str(t);
		}
	return js_atom(J, js_text_n(J, s, n));
}

void *
js_bytes(js *J, size_t n)
{
	struct js_str *s;
	struct cell *c;

	if (n <= 2048 - sizeof(*c)) {
		c = js_cell(J, CELL_BYTES, sizeof(*c) + n + 1);
		return c + 1;
	}
	/* As text that nobody else sees. C has only a pointer to what's
	 * outside of the cell, so the last ones are kept for a while. */
	s = js_str_make(J, n + 1, false);
	J->keep[J->keep_at++ % COUNT(J->keep)] = js_from_str(s);
	return s->p8;
}

void
js_buf_str(js *J, struct buf *b, jsv v)
{
	const struct js_str *s = js_flat(J, v);
	uint32_t i;

	if (!s->c.more) {
		for (i = 0; i < s->c.len && s->p8[i] < 128; i++)
			;
		if (i == s->c.len) {
			buf_add(b, s->p8, s->c.len);
			return;
		}
	}
	for (i = 0; i < s->c.len; i++) {
		uint32_t c = js_unit_at(s, i), d;

		if (c >= 0xd800 && c < 0xdc00 && i + 1 < s->c.len && (d =
		    js_unit_at(s, i + 1)) >= 0xdc00 && d < 0xe000) {
			c = 0x10000 + ((c & 0x3ff) << 10) + (d & 0x3ff);
			i++;
		}
		if (c >= 0xd800 && c < 0xe000)
			c = 0xfffd;
		if (c == 0)
			buf_char(b, '\0');
		else
			buf_utf8(b, c);
	}
}

const char *
js_utf8(js *J, jsv v, size_t *n)
{
	struct buf b = { 0 };
	jsv s = js_to_str(J, v);
	char *p;

	js_buf_str(J, &b, s);
	/* This can't fail in between: collecting doesn't throw but at the
	 * very end of memory, when nothing matters any more. */
	p = js_bytes(J, b.n + 1);
	if (b.n > 0)
		memcpy(p, b.p, b.n);
	p[b.n] = '\0';
	if (n != NULL)
		*n = b.n;
	buf_free(&b);
	return p;
}

jsv
js_symbol(js *J, jsv text, bool private)
{
	struct js_sym *s = js_cell(J, CELL_SYM, sizeof(*s));

	s->c.more = private;
	s->text = text;
	s->registered = JS_UNDEF;
	return js_of(JT_SYM, s);
}

/* ---- Shapes ---- */

static void
table_hash(js *J, struct js_table *t, uint32_t size)
{
	uint32_t *h = js_memory(J, NULL, 0, size * sizeof(*h)), i, k;

	memset(h, 0, size * sizeof(*h));
	js_memory(J, t->hash, t->hash_size * sizeof(*h), 0);
	t->hash = h;
	t->hash_size = size;
	for (i = 0; i < t->n; i++) {
		if (t->p[i].key == JS_HOLE)
			continue;
		for (k = hash_key(t->p[i].key) & (size - 1); h[k] != 0;
		    k = (k + 1) & (size - 1))
			;
		h[k] = i + 1;
	}
}

static int
table_find(js *J, struct js_table *t, uint32_t n, jsv key)
{
	uint32_t i;

	if (n <= 8) {
		for (i = 0; i < n; i++)
			if (t->p[i].key == key)
				return (int)i;
		return -1;
	}
	if (t->hash == NULL) {
		for (i = 32; i < t->n * 2; i *= 2)
			;
		table_hash(J, t, i);
	}
	for (i = hash_key(key) & (t->hash_size - 1); t->hash[i] != 0;
	    i = (i + 1) & (t->hash_size - 1))
		if (t->p[t->hash[i] - 1].key == key)
			return t->hash[i] - 1 < n ? (int)(t->hash[i] - 1) : -1;
	return -1;
}

static void
table_add(js *J, struct js_table *t, jsv key, uint32_t flags)
{
	uint32_t k;

	if (t->n == t->room) {
		uint32_t room = t->room > 0 ? t->room * 2 : 4;

		t->p = js_memory(J, t->p, t->room * sizeof(*t->p), room *
		    sizeof(*t->p));
		t->room = room;
	}
	t->p[t->n].key = key;
	t->p[t->n++].flags = flags;
	if (t->hash == NULL)
		return;
	if (t->n * 2 > t->hash_size) {
		table_hash(J, t, t->hash_size * 2);
		return;
	}
	for (k = hash_key(key) & (t->hash_size - 1); t->hash[k] != 0;
	    k = (k + 1) & (t->hash_size - 1))
		;
	t->hash[k] = t->n;
}

static struct js_table *
table_copy(js *J, const struct js_table *from, uint32_t n)
{
	struct js_table *t = js_cell(J, CELL_TABLE, sizeof(*t));

	if (n > 0) {
		t->p = js_memory(J, NULL, 0, n * sizeof(*t->p));
		memcpy(t->p, from->p, n * sizeof(*t->p));
	}
	t->n = t->room = n;
	return t;
}

struct js_shape *
js_shape_of(js *J, struct js_obj *proto)
{
	struct js_shape *s;
	struct js_table *t;

	s = proto != NULL ? proto->child : J->no_proto;
	if (s != NULL)
		return s;
	t = js_cell(J, CELL_TABLE, sizeof(*t));
	s = js_cell(J, CELL_SHAPE, sizeof(*s));
	s->t = t;
	s->proto = proto;
	s->kid_key = JS_HOLE;
	if (proto != NULL) {
		proto->c.flags |= OBJ_IS_PROTO;
		proto->child = s;
	} else
		J->no_proto = s;
	return s;
}

static struct js_shape *
kid_find(const struct js_shape *s, jsv key, uint32_t flags)
{
	struct js_shape *k;
	uint32_t i;

	if (s->kids_room <= KIDS_LIST) {
		for (i = 0; i < s->nkids; i++)
			if (s->kids[i]->kid_key == key && s->kids[i]->
			    kid_flags == flags)
				return s->kids[i];
		return NULL;
	}
	for (i = hash_key(key); (k = s->kids[i & (s->kids_room - 1)]) != NULL;
	    i++)
		if (k->kid_key == key && k->kid_flags == flags)
			return k;
	return NULL;
}

static void
kid_add(js *J, struct js_shape *s, struct js_shape *k)
{
	struct js_shape **old = s->kids;
	uint32_t i, was = s->kids_room, n = s->nkids;

	if (n >= KIDS_MOST)
		return;
	if (was <= KIDS_LIST && n < KIDS_LIST) {
		if (n == was) {
			s->kids_room = was > 0 ? was * 2 : 1;
			s->kids = js_memory(J, old, was * sizeof(*old),
			    s->kids_room * sizeof(*old));
		}
		s->kids[s->nkids++] = k;
		return;
	}
	if (was <= KIDS_LIST || n * 2 >= was) {
		s->kids_room = was <= KIDS_LIST ? KIDS_LIST * 4 : was * 2;
		s->kids = js_memory(J, NULL, 0, s->kids_room * sizeof(*old));
		memset(s->kids, 0, s->kids_room * sizeof(*old));
		s->nkids = 0;
		for (i = 0; i < was; i++)
			if (old[i] != NULL)
				kid_put(s, old[i]);
		js_memory(J, old, was * sizeof(*old), 0);
	}
	kid_put(s, k);
}

static struct js_shape *
shape_with(js *J, struct js_shape *s, jsv key, uint32_t flags)
{
	struct js_shape *k;
	struct js_table *t;

	if ((k = kid_find(s, key, flags)) != NULL)
		return k;
	t = s->t->n == s->n ? s->t : table_copy(J, s->t, s->n);
	k = js_cell(J, CELL_SHAPE, sizeof(*k));
	k->proto = s->proto;
	k->t = t;
	k->n = s->n + 1;
	k->kid_key = key;
	k->kid_flags = flags;
	table_add(J, t, key, flags);
	kid_add(J, s, k);
	return k;
}

/* A shape that only this object has, so that it can be changed */
static struct js_shape *
shape_own(js *J, struct js_obj *o, bool fresh)
{
	struct js_shape *s = o->shape, *k;
	struct js_table *t;

	if (s->c.more && !fresh)
		return s;
	t = s->c.more ? s->t : table_copy(J, s->t, s->n);
	k = js_cell(J, CELL_SHAPE, sizeof(*k));
	k->c.more = 1;
	k->proto = s->proto;
	k->t = t;
	k->n = s->n;
	k->kid_key = JS_HOLE;
	return o->shape = k;
}

/* Nothing that's remembered for objects of the same shape is for this one. */
void
js_shape_alone(js *J, struct js_obj *o)
{
	shape_own(J, o, false);
}

/* Something about an object that others inherit from has changed. */
void
js_epoch(js *J, struct js_obj *o)
{
	if (o->c.flags & OBJ_IS_PROTO)
		J->age++;
}

int
js_find(js *J, struct js_obj *o, jsv key)
{
	struct js_shape *s = o->shape;

	if (o->c.flags & OBJ_LAZY && (key == NAME(prototype) || key ==
	    NAME(name) || key == NAME(length)))
		js_fn_ready(J, (struct js_fn *)o);
	s = o->shape;
	return s->n == 0 ? -1 : table_find(J, s->t, s->n, key);
}

uint32_t
js_flags(const struct js_obj *o, int slot)
{
	return o->shape->t->p[slot].flags;
}

static uint32_t
slots_room(const struct js_obj *o)
{
	return o->c.len > 0 ? o->c.len : js_class(o) == OBJ_PLAIN ? 4 : 0;
}

/* It must not have the key yet. */
void
js_add(js *J, struct js_obj *o, jsv key, jsv v, uint32_t flags)
{
	uint32_t n = o->shape->n, room = slots_room(o);

	if (n == room) {
		uint32_t more = room < 4 ? 4 : room * 2;
		jsv *p = js_memory(J, o->c.len > 0 ? o->slot : NULL,
		    (size_t)o->c.len * sizeof(jsv), more * sizeof(jsv));

		if (o->c.len == 0 && n > 0)
			memcpy(p, o->room, n * sizeof(jsv));
		o->slot = p;
		o->c.len = more;
	}
	if (js_is_num(key))
		o->c.flags |= OBJ_NUMBERED;
	if (o->shape->c.more || n >= 400 || js_is_num(key)) {
		struct js_shape *s = shape_own(J, o, false);

		table_add(J, s->t, key, flags);
		s->n++;
	} else
		o->shape = shape_with(J, o->shape, key, flags);
	/* Not before: until now, only this function has held it. */
	o->slot[n] = v;
	js_epoch(J, o);
}

void
js_have(js *J, struct js_obj *o, jsv key, jsv v)
{
	struct js_shape *s = o->shape, *k;

	if (js_class(o) != OBJ_PLAIN || (o->c.flags & (OBJ_FIXED | OBJ_ODD))) {
		js_def(J, o, key, v, PW | PE | PC);
		return;
	}
	if (!s->c.more && s->n < slots_room(o) && !(o->c.flags &
	    OBJ_IS_PROTO) && (k = kid_find(s, key, PW | PE | PC)) != NULL) {
		o->slot[s->n] = v;
		o->shape = k;
		return;
	}
	if (js_find(J, o, key) < 0)
		js_add(J, o, key, v, PW | PE | PC);
	else
		js_def(J, o, key, v, PW | PE | PC);
}

void
js_remove(js *J, struct js_obj *o, int slot)
{
	struct js_shape *s = shape_own(J, o, true);
	struct js_table *t = s->t;
	uint32_t i, k;

	js_epoch(J, o);
	o->slot[slot] = JS_UNDEF;
	/* The way through the hash goes past it, so it stays there as a key
	 * that nobody asks for. */
	t->p[slot].key = JS_HOLE;
	t->dead++;
	if ((uint32_t)slot == s->n - 1 && t->hash == NULL) {
		t->n--;
		s->n--;
		t->dead--;
	} else if (t->dead > 16 && t->dead * 2 > t->n) {
		for (i = k = 0; i < t->n; i++)
			if (t->p[i].key != JS_HOLE) {
				t->p[k] = t->p[i];
				o->slot[k++] = o->slot[i];
			}
		t->n = s->n = k;
		t->dead = 0;
		js_memory(J, t->hash, t->hash_size * sizeof(*t->hash), 0);
		t->hash = NULL;
		t->hash_size = 0;
	}
}

void
js_reflag(js *J, struct js_obj *o, int slot, uint32_t flags)
{
	if (js_flags(o, slot) == flags)
		return;
	shape_own(J, o, true)->t->p[slot].flags = flags;
	js_epoch(J, o);
}

void
js_set_proto(js *J, struct js_obj *o, struct js_obj *proto)
{
	struct js_shape *was = o->shape, *s;
	uint32_t i;

	if (was->proto == proto)
		return;
	if (proto != NULL)
		proto->c.flags |= OBJ_IS_PROTO;
	js_epoch(J, o);
	/* The one that others with the same things in them have, too: all
	 * elements that a page has made its own get here. */
	if (!was->c.more && was->n <= 64) {
		for (s = js_shape_of(J, proto), i = 0; i < was->n; i++)
			s = shape_with(J, s, was->t->p[i].key,
			    was->t->p[i].flags);
		o->shape = s;
		return;
	}
	s = shape_own(J, o, true);
	s->proto = proto;
}

/* ---- Objects ---- */

void *
js_obj_make(js *J, enum obj_class c, size_t size, struct js_obj *proto)
{
	struct js_shape *s = js_shape_of(J, proto);
	struct js_obj *o = js_cell(J, CELL_OBJ, size);

	o->c.more = (uint8_t)c;
	o->shape = s;
	if (c == OBJ_PLAIN)
		o->slot = o->room;
	return o;
}

struct js_obj *
js_obj_new(js *J, enum proto p)
{
	return js_obj_make(J, OBJ_PLAIN, sizeof(struct js_obj), J->protos[p]);
}

struct js_arr *
js_arr_new(js *J, uint32_t room)
{
	struct js_arr *a = js_obj_make(J, OBJ_ARRAY, sizeof(*a),
	    J->protos[P_ARRAY]);

	a->c.flags |= OBJ_ODD;
	if (room > 0) {
		a->v = js_memory(J, NULL, 0, (size_t)room * sizeof(jsv));
		a->room = room;
	}
	return a;
}

struct js_arr *
js_arr_of(js *J, const jsv *v, int n)
{
	struct js_arr *a = js_arr_new(J, n > 0 ? (uint32_t)n : 0);

	if (n > 0) {
		memcpy(a->v, v, sizeof(*v) * (size_t)n);
		a->n = a->length = (uint32_t)n;
	}
	return a;
}

void
js_push(js *J, struct js_arr *a, jsv v)
{
	if (a->n != a->length) {
		js_put(J, js_from_obj(a), js_num(a->length), v);
		return;
	}
	if (a->n == a->room) {
		uint32_t room = a->room < 4 ? 4 : a->room + a->room / 2;

		a->v = js_memory(J, a->v, (size_t)a->room * sizeof(jsv),
		    (size_t)room * sizeof(jsv));
		a->room = room;
	}
	a->v[a->n++] = v;
	a->length = a->n;
}

/* Most functions are never asked for their name or their prototype, so they get
 * them only then. */
void
js_fn_ready(js *J, struct js_fn *f)
{
	struct js_obj *o = (struct js_obj *)f;
	int len = f->code != NULL ? f->code->length : f->args;

	if ((o->c.flags & OBJ_LAZY) == 0)
		return;
	o->c.flags &= (uint8_t)~OBJ_LAZY;
	js_add(J, o, NAME(length), js_num(len), PC);
	if (f->name != JS_UNDEF)
		js_add(J, o, NAME(name), js_is_sym(f->name) ? js_join(J,
		    js_join(J, js_unit(J, '['), ((struct js_sym *)js_ptr(
		    f->name))->text), js_unit(J, ']')) : js_key_str(J,
		    f->name), PC);
	if (f->code == NULL)
		return;
	if (f->code->generator)
		js_add(J, o, NAME(prototype), js_from_obj(js_obj_new(J,
		    f->code->async ? P_ASYNC_GEN : P_GENERATOR)), PW);
	else if (!f->code->arrow && !f->code->method && !f->code->async &&
	    !f->is_class) {
		struct js_obj *p = js_obj_new(J, P_OBJECT);

		js_add(J, p, NAME(constructor), js_from_obj(f), PW | PC);
		js_add(J, o, NAME(prototype), js_from_obj(p), PW);
	}
}

/* ---- All of it ---- */

js *
js_new_at(const void *base, size_t most)
{
	static const char *const names[] = { "return", "throw", "default", "",
#define N(x) #x,
		JS_NAMES(N)
#undef N
	};
	static const char *const syms[] = {
#define N(x) "Symbol." #x,
		JS_SYMBOLS(N)
#undef N
	};
	static const char *const words[] = { "",
#define K(x) #x,
		JS_WORDS(K)
#undef K
	};
	js *J = xcalloc(1, sizeof(*J));
	struct rlimit limit;
	int i;

	J->c_stack = (const char *)(((uintptr_t)base + 256) & ~(uintptr_t)7);
	J->c_most = (size_t)8 << 20;
	if (getrlimit(RLIMIT_STACK, &limit) == 0 && (size_t)limit.rlim_cur <
	    J->c_most)
		J->c_most = limit.rlim_cur;
	J->c_most -= J->c_most / 4;
	J->most = most;
	/* To collect takes long, and a page that loads needs more and more. */
	J->step = memory / 48;
	J->step = J->step < (size_t)128 << 20 ? (size_t)128 << 20 : J->step >
	    (size_t)512 << 20 ? (size_t)512 << 20 : J->step;
	J->limit = J->step;
	J->registry = J->regexps = J->regexp_ctor = J->error = J->target = JS_UNDEF;
	J->eval_fn = J->direct_fn = J->eval_out = JS_UNDEF;
	J->throw_type_error = J->array_values = J->promise_ctor =
	    J->array_ctor = J->regexp_exec = JS_UNDEF;
	for (i = 0; i < 4; i++)
		J->iter_next[i] = JS_UNDEF;
	for (i = 0; i < 256; i++)
		J->letters[i] = JS_UNDEF;
	for (i = 0; i < COUNT(J->words); i++)
		J->words[i] = JS_UNDEF;
	for (i = 0; i < COUNT(J->keep); i++)
		J->keep[i] = JS_UNDEF;
	for (i = 0; i < N_COUNT; i++)
		J->names[i] = JS_UNDEF;
	for (i = 0; i < S_COUNT; i++)
		J->syms[i] = JS_UNDEF;
	J->block_set_size = 256;
	J->block_set = xcalloc(J->block_set_size, sizeof(*J->block_set));
	J->stack = xmalloc(sizeof(jsv) << 19);
	J->stack_end = J->stack + (1 << 19);
	J->stack_most = J->stack_end - 1024;
	J->sp = J->stack;
	J->pool = xmalloc(sizeof(*J->pool) * JS_DEEPEST);
	J->weak = &weak_end;
	J->collecting = true;		/* not before it's set up */
	for (i = 0; i < 256; i++) {
		struct js_str *s = js_str_make(J, 1, false);

		s->p8[0] = (uint8_t)i;
		J->letters[i] = js_atom(J, js_from_str(s));
	}
	for (i = 0; i < N_COUNT; i++)
		J->names[i] = js_atom_text(J, names[i], strlen(names[i]));
	for (i = 1; i < K_COUNT; i++) {
		J->words[i] = js_atom_text(J, words[i], strlen(words[i]));
		js_str(J->words[i])->word = (uint32_t)i;
	}
	for (i = 0; i < S_COUNT; i++)
		J->syms[i] = js_symbol(J, js_text(J, syms[i]), false);
	for (i = 0; i < 2; i++)
		J->rnd[i] = (uint64_t)now_ms() * 0x9e3779b97f4a7c15u + (
		    uintptr_t)J * (uint64_t)(i + 3) + 1;
	js_lib(J);
	J->collecting = false;
	return J;
}

void
js_free(js *J)
{
	int k;

	if (J == NULL)
		return;
	J->collecting = true;
	sweep_all(J);
	for (k = 0; k < COUNT(sizes); k++) {
		struct heap_block *b;

		for (b = J->blocks[k]; b != NULL; b = b->next) {
			uint32_t i;

			for (i = 0; i < b->count; i++)
				if (block_cell(b, i)->kind != CELL_FREE)
					cell_drop(J, block_cell(b, i));
		}
	}
	while (J->nregions > 0)
		munmap(J->regions[--J->nregions], REGION);
	free(J->regions);
	js_modules_free(J);
	if (J->wasm_gone != NULL)
		J->wasm_gone(J);
	free(J->block_set);
	markers_free(J->markers);
	free(J->gray);
	free(J->parents);
	free(J->atoms);
	free(J->stack);
	free(J->pool);
	free(J->re_stack);
	free(J->jobs);
	free(J->lost);
	free(J);
}
