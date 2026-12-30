/* SPDX-License-Identifier: 0BSD */
#include "vault.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cookies.h"
#include "crypto.h"
#include "keeper.h"
#include "kin.h"
#include "recall.h"

enum {
	LEVELS = 16,
	VAULT_MOST = 80 << 20,		/* bytes that a site may keep */
	VAULTS_MOST = 500,		/* sites */
	LOCKS_MOST = 4000,		/* of one page */
	NAMES_MOST = 2000,		/* in one lock */
	NAME_BYTES = 1 << 20,
	GET_BYTES = 4 << 20,		/* in one answer, about */
	GET_MOST = 1 << 20,
	EXTRA = 64,			/* what one costs beside its bytes */
	MAGIC = 0x62727976,
};

/* A list in order, with ways to skip most of it */
struct pair {
	uint8_t *p;			/* the name, and behind it the value */
	size_t name, value;
	struct pair *before;
	struct pair *next[];
};

struct undo {				/* what was there before */
	struct undo *next;
	uint8_t *p;
	size_t name, value;
	bool was;
};

struct lock {
	struct lock *next;		/* those that came later */
	struct tab *t;
	int id, note;
	bool write, mine, full;		/* mine: it's not waiting any more */
	char **names;
	size_t *sizes;
	int n;
	struct undo *undo;
};

struct vault {
	struct vault *next;
	char *jar;
	int64_t used;
	bool there;			/* it was read */
	bool bare;			/* and there was nothing */
	struct pair *head;
	struct pair *last;
	size_t size;			/* of all pairs */
	size_t file;			/* and of the file; 0: write it anew */
	struct lock *locks;
	uint32_t dice;
};

static struct vault *vaults;
static int nvaults;

/* ---- Pairs ---- */

static int
order(const void *a, size_t na, const void *b, size_t nb)
{
	int c = memcmp(a, b, na < nb ? na : nb);

	return c != 0 ? c : na < nb ? -1 : na > nb;
}

/* The first one that isn't before this name. With way: what's before it on each
 * level */
static struct pair *
seek(const struct vault *v, const void *name, size_t n, struct pair **way)
{
	struct pair *at = v->head, *k;
	int i;

	for (i = LEVELS - 1; i >= 0; i--) {
		while ((k = at->next[i]) != NULL && order(k->p, k->name, name,
		    n) < 0)
			at = k;
		if (way != NULL)
			way[i] = at;
	}
	return at->next[0];
}

static struct pair *
find(const struct vault *v, const void *name, size_t n)
{
	struct pair *k = seek(v, name, n, NULL);

	return k != NULL && k->name == n && memcmp(k->p, name, n) == 0 ? k :
	    NULL;
}

static void
take(struct vault *v, const void *name, size_t n)
{
	struct pair *way[LEVELS], *k = seek(v, name, n, way);
	int i;

	if (k == NULL || k->name != n || memcmp(k->p, name, n) != 0)
		return;
	for (i = 0; i < LEVELS && way[i]->next[i] == k; i++)
		way[i]->next[i] = k->next[i];
	if (k->next[0] != NULL)
		k->next[0]->before = k->before;
	else
		v->last = k->before;
	v->size -= k->name + k->value + EXTRA;
	free(k->p);
	free(k);
}

static void
put(struct vault *v, const void *name, size_t n, const void *value, size_t len)
{
	struct pair *way[LEVELS], *k;
	uint32_t roll;
	int i, high = 1;

	take(v, name, n);
	k = seek(v, name, n, way);
	/* Each level has a quarter of those below. */
	v->dice ^= v->dice << 13;
	v->dice ^= v->dice >> 17;
	v->dice ^= v->dice << 5;
	for (roll = v->dice; high < LEVELS && (roll & 3) == 0; roll >>= 2)
		high++;
	k = xcalloc(1, sizeof(*k) + sizeof(k->next[0]) * (size_t)high);
	k->p = xmalloc(n + len + 1);
	memcpy(k->p, name, n);
	if (len > 0)
		memcpy(k->p + n, value, len);
	k->name = n;
	k->value = len;
	for (i = 0; i < high; i++) {
		k->next[i] = way[i]->next[i];
		way[i]->next[i] = k;
	}
	k->before = way[0] == v->head ? NULL : way[0];
	if (k->next[0] != NULL)
		k->next[0]->before = k;
	else
		v->last = k;
	v->size += n + len + EXTRA;
}

static void
empty(struct vault *v)
{
	struct pair *k, *next;

	for (k = v->head != NULL ? v->head->next[0] : NULL; k != NULL; k =
	    next) {
		next = k->next[0];
		free(k->p);
		free(k);
	}
	free(v->head);
	v->head = xcalloc(1, sizeof(*k) + sizeof(k->next[0]) * LEVELS);
	v->last = NULL;
	v->size = 0;
	v->file = 0;
}

/* ---- Files ---- */

/* In a file: what has changed, at the end what's newest, each time with how
 * much it is and a sum, in case that not all of it was written. */

static void
file_name(const char *jar, char name[40])
{
	uint8_t sum[64];
	int i;

	hash_of(32, jar, strlen(jar), sum);
	strcpy(name, "data-");
	for (i = 0; i < 16; i++)
		snprintf(name + 5 + 2 * i, 3, "%02x", sum[i]);
}

static void
part_add(struct buf *to, const struct buf *b)
{
	uint8_t sum[64];

	hash_of(32, b->p, b->n, sum);
	put_int(to, MAGIC);
	put_bytes(to, sum, 8);
	put_bytes(to, b->p, b->n);
}

static void
list_save(void)
{
	const struct vault *v;
	struct buf b = { 0 };

	if (tabs.dump >= 0)
		return;
	put_int(&b, MAGIC);
	for (v = vaults; v != NULL; v = v->next) {
		if (v->bare)
			continue;
		put_text(&b, v->jar);
		put_int(&b, v->used);
	}
	keeper_note("data", b.p, b.n);
	buf_free(&b);
}

static void
all_write(struct vault *v)
{
	const struct pair *k;
	struct buf b = { 0 }, all = { 0 };
	char name[40];

	for (k = v->head->next[0]; k != NULL; k = k->next[0]) {
		put_bytes(&b, k->p, k->name);
		put_int(&b, 1);
		put_bytes(&b, k->p + k->name, k->value);
	}
	file_name(v->jar, name);
	if (b.n == 0)
		keeper_remove(name);
	else {
		part_add(&all, &b);
		keeper_note(name, all.p, all.n);
	}
	v->file = all.n;
	buf_free(&b);
	buf_free(&all);
}

static void
all_read(struct vault *v)
{
	char name[40], *all;
	uint8_t sum[64];
	struct reader r, in;
	const char *p;
	size_t n;
	bool whole = true;

	v->there = true;
	v->bare = false;
	empty(v);
	if (tabs.dump >= 0)
		return;
	file_name(v->jar, name);
	all = keeper_read(name, &n);
	if (all == NULL)
		return;
	r = (struct reader){ (const uint8_t *)all, (const uint8_t *)all + n,
	    false };
	v->file = n;
	while (r.p < r.end) {
		const char *was;
		size_t len;

		whole = get_int(&r) == MAGIC;
		was = get_bytes(&r, &len);
		p = get_bytes(&r, &n);
		whole = whole && !r.bad && len == 8;
		if (whole) {
			hash_of(32, p, n, sum);
			whole = memcmp(sum, was, 8) == 0;
		}
		if (!whole)
			break;
		in = (struct reader){ (const uint8_t *)p, (const uint8_t *)p +
		    n, false };
		while (in.p < in.end) {
			const char *key = get_bytes(&in, &len), *value;
			bool there = get_int(&in) != 0;

			value = there ? get_bytes(&in, &n) : NULL;
			if (in.bad)
				break;
			if (there)
				put(v, key, len, value, n);
			else
				take(v, key, len);
		}
	}
	free(all);
	/* Nothing may come after what's broken. */
	if (!whole)
		all_write(v);
}

/* It's done: write down what the lock has changed. */
static void
changes_write(struct vault *v, const struct lock *l)
{
	const struct undo *u;
	struct buf b = { 0 }, all = { 0 };
	char name[40];

	v->used = (int64_t)time(NULL);
	if (tabs.dump >= 0 || l->undo == NULL)
		return;
	if (v->file == 0 || v->size == 0 || v->file > 2 * v->size + (1 << 20)) {
		if (v->file == 0)
			list_save();
		all_write(v);
		return;
	}
	for (u = l->undo; u != NULL; u = u->next) {
		const struct pair *k = find(v, u->p, u->name);

		put_bytes(&b, u->p, u->name);
		put_int(&b, k != NULL);
		if (k != NULL)
			put_bytes(&b, k->p + k->name, k->value);
	}
	part_add(&all, &b);
	file_name(v->jar, name);
	keeper_add(name, all.p, all.n);
	v->file += all.n;
	buf_free(&b);
	buf_free(&all);
}

/* ---- Locks ---- */

static struct buf *
answer(struct tab *t, int id, int what, int code, int n)
{
	struct buf *b = wire_begin(&t->to, TO_KEPT);

	put_int(b, id);
	put_int(b, what);
	put_int(b, code);
	put_int(b, n);
	return b;
}

static void
say(struct tab *t, int id, int code)
{
	if (!t->live)
		return;
	answer(t, id, KEPT_ANSWER, code, 0);
	wire_end(&t->to);
}

static bool
in_the_way(const struct lock *a, const struct lock *b)
{
	int i, k;

	if (!a->write && !b->write)
		return false;
	for (i = 0; i < a->n; i++)
		for (k = 0; k < b->n; k++)
			if (a->sizes[i] == b->sizes[k] && memcmp(a->names[i],
			    b->names[k], a->sizes[i]) == 0)
				return true;
	return false;
}

/* Whose turn is it? In the order in which they came. */
static void
turns(struct vault *v)
{
	struct lock *l, *k;

	for (l = v->locks; l != NULL; l = l->next) {
		if (l->mine)
			continue;
		for (k = v->locks; k != l && !in_the_way(k, l); k = k->next)
			;
		if (k == l) {
			l->mine = true;
			say(l->t, l->id, 0);
		}
	}
}

static void
undo_free(struct lock *l)
{
	struct undo *u;

	while ((u = l->undo) != NULL) {
		l->undo = u->next;
		free(u->p);
		free(u);
	}
}

static void
lock_free(struct vault *v, struct lock *l)
{
	struct lock **at;
	int i;

	for (at = &v->locks; *at != l; at = &(*at)->next)
		;
	*at = l->next;
	undo_free(l);
	for (i = 0; i < l->n; i++)
		free(l->names[i]);
	free(l->names);
	free(l->sizes);
	free(l);
	if (v->locks == NULL && tabs.dump < 0 && !settings.private) {
		/* Nobody needs it now. */
		size_t file = v->file;

		v->bare = v->size == 0;
		empty(v);
		v->file = file;
		v->there = false;
	}
}

/* Back to how it was */
static void
take_back(struct vault *v, struct lock *l)
{
	struct undo *u;

	for (u = l->undo; u != NULL; u = u->next)
		if (u->was)
			put(v, u->p, u->name, u->p + u->name, u->value);
		else
			take(v, u->p, u->name);
	undo_free(l);
}

/* Before the lock changes this */
static void
note_down(struct vault *v, struct lock *l, const void *name, size_t n)
{
	const struct pair *k = find(v, name, n);
	struct undo *u = xcalloc(1, sizeof(*u));

	u->was = k != NULL;
	u->name = n;
	u->value = k != NULL ? k->value : 0;
	u->p = xmalloc(n + u->value + 1);
	memcpy(u->p, name, n);
	if (u->value > 0)
		memcpy(u->p + n, k->p + n, u->value);
	/* The newest is first, so the oldest one counts at the end. */
	u->next = l->undo;
	l->undo = u;
}

static struct vault *
vault_of(const char *jar)
{
	struct vault *v, **at, **old = NULL;

	for (v = vaults; v != NULL; v = v->next)
		if (strcmp(v->jar, jar) == 0)
			return v;
	if (nvaults >= VAULTS_MOST) {
		for (at = &vaults; *at != NULL; at = &(*at)->next)
			if ((*at)->locks == NULL && (old == NULL || (*at)->used
			    < (*old)->used))
				old = at;
		if (old == NULL)
			return NULL;
		v = *old;
		empty(v);
		all_write(v);
		*old = v->next;
		free(v->head);
		free(v->jar);
		free(v);
		nvaults--;
	}
	v = xcalloc(1, sizeof(*v));
	v->jar = xstrdup(jar);
	v->used = (int64_t)time(NULL);
	v->dice = (uint32_t)v->used | 1;
	v->next = vaults;
	vaults = v;
	nvaults++;
	return v;
}

/* False if it can't have one */
static bool
lock_new(struct tab *t, struct vault *v, int id, bool write, bool now, int note,
    int n, struct reader *r)
{
	struct lock *l, **at, *k;
	int i, mine = 0;

	for (at = &v->locks; *at != NULL; at = &(*at)->next) {
		mine += (*at)->t == t;
		if ((*at)->t == t && (*at)->id == id)
			return true;
	}
	if (mine >= LOCKS_MOST || n > NAMES_MOST)
		return false;
	l = xcalloc(1, sizeof(*l));
	l->t = t;
	l->id = id;
	l->write = write;
	l->note = note;
	l->names = xcalloc((size_t)n + 1, sizeof(*l->names));
	l->sizes = xcalloc((size_t)n + 1, sizeof(*l->sizes));
	for (i = 0; i < n; i++) {
		const char *p = get_bytes(r, &l->sizes[i]);

		if (r->bad)
			break;
		l->names[l->n++] = xstrndup(p, l->sizes[i]);
	}
	if (!v->there)
		all_read(v);
	*at = l;
	turns(v);
	if (!l->mine && now) {
		say(t, id, 2);
		lock_free(v, l);
		return true;
	}
	for (k = v->locks; k != l && !l->mine; k = k->next)
		if (k->mine && k->t->live && in_the_way(k, l)) {
			answer(k->t, k->id, KEPT_WANTED, note, 0);
			wire_end(&k->t->to);
		}
	return true;
}

/* ---- What pages ask ---- */

static void
hear_get(struct tab *t, const struct vault *v, int id, int how, int most,
    struct reader *r)
{
	size_t nfrom, nto, sum = 0;
	const char *from = get_bytes(r, &nfrom), *to = get_bytes(r, &nto);
	const struct pair *k, *first;
	struct buf *b;
	int n = 0;

	if (r->bad)
		return;
	k = seek(v, how & KEEP_BACK ? to : from, how & KEEP_BACK ? nto : nfrom,
	    NULL);
	if (how & KEEP_BACK)
		k = k != NULL ? k->before : v->last;
	first = k;
#define IN(k) ((k) != NULL && (how & KEEP_BACK ? order((k)->p, (k)->name, \
	from, nfrom) >= 0 : order((k)->p, (k)->name, to, nto) < 0))
#define ON(k) (how & KEEP_BACK ? (k)->before : (k)->next[0])
	for (; IN(k) && n < most && sum < GET_BYTES; k = ON(k), n++)
		sum += k->name + (how & KEEP_NAMES ? 0 : k->value) + 8;
	b = answer(t, id, KEPT_ANSWER, IN(k), how & KEEP_NAMES ? n : 2 * n);
	for (k = first; n > 0; k = ON(k), n--) {
		put_int(b, 1);
		put_bytes(b, k->p, k->name);
		if (how & KEEP_NAMES)
			continue;
		put_int(b, 1);
		put_bytes(b, k->p + k->name, k->value);
	}
	wire_end(&t->to);
}

static void
hear_fetch(struct tab *t, const struct vault *v, int id, int n,
    struct reader *r)
{
	struct buf *b = answer(t, id, KEPT_ANSWER, 0, n);
	size_t len;
	int i;

	for (i = 0; i < n; i++) {
		const char *p = get_bytes(r, &len);
		const struct pair *k = r->bad ? NULL : find(v, p, len);

		put_int(b, k != NULL);
		if (k != NULL)
			put_bytes(b, k->p + k->name, k->value);
	}
	wire_end(&t->to);
}

static void
hear_put(struct vault *v, struct lock *l, int n, struct reader *r)
{
	size_t nname, nvalue;

	for (; n > 0 && !r->bad; n--) {
		const char *name = get_bytes(r, &nname), *value = NULL;
		bool there = get_int(r) != 0;

		if (there)
			value = get_bytes(r, &nvalue);
		if (r->bad || nname > NAME_BYTES)
			break;
		if (there && v->size + nname + nvalue > VAULT_MOST)
			l->full = true;
		if (l->full)
			continue;
		note_down(v, l, name, nname);
		if (there)
			put(v, name, nname, value, nvalue);
		else
			take(v, name, nname);
	}
}

static void
hear_clear(struct vault *v, struct lock *l, struct reader *r)
{
	size_t nfrom, nto;
	const char *from = get_bytes(r, &nfrom), *to = get_bytes(r, &nto);
	struct pair *k;

	while (!r->bad && (k = seek(v, from, nfrom, NULL)) != NULL && order(
	    k->p, k->name, to, nto) < 0) {
		note_down(v, l, k->p, k->name);
		take(v, l->undo->p, l->undo->name);
	}
}

void
vault_hear(struct tab *t, struct reader *r)
{
	int what = get_num(r, KEEP_LOCK, KEEP_END), id = get_num(r, 0, 1 << 30),
	    lock = get_num(r, 0, 1 << 30), a = get_num(r, 0, 3), most =
	    get_num(r, 0, 1 << 30), n = get_num(r, 0, GET_MOST), i = 0;
	const struct pair *k;
	struct vault *v;
	struct lock *l;
	const char *p;
	size_t len, end;

	if (r->bad || !t->live)
		return;
	if (strcmp(t->origin, "null") == 0 &&
	    !starts(kin_rights(t), "file:"))
		v = NULL;
	else
		v = vault_of(t->jar);
	if (what == KEEP_LOCK && (v == NULL || !lock_new(t, v, id, a & 1, a & 2,
	    most, n, r)))
		say(t, id, 1);
	if (v == NULL || what == KEEP_LOCK)
		return;
	for (l = v->locks; l != NULL && (l->t != t || l->id != lock); l =
	    l->next)
		;
	if (l == NULL || (!l->mine && what != KEEP_END) || (!l->write && (what
	    == KEEP_PUT || what == KEEP_CLEAR)))
		return;
	switch (what) {
	case KEEP_GET:
		if (n == 2)
			hear_get(t, v, id, a, most, r);
		break;
	case KEEP_FETCH:
		hear_fetch(t, v, id, n, r);
		break;
	case KEEP_COUNT:
		p = get_bytes(r, &len);
		k = r->bad ? NULL : seek(v, p, len, NULL);
		p = get_bytes(r, &end);
		for (; !r->bad && k != NULL && order(k->p, k->name, p, end) <
		    0; k = k->next[0])
			i++;
		say(t, id, i);
		break;
	case KEEP_PUT:
		hear_put(v, l, n, r);
		break;
	case KEEP_CLEAR:
		hear_clear(v, l, r);
		break;
	case KEEP_END:
		if (a == 0 || l->full)
			take_back(v, l);
		else
			changes_write(v, l);
		say(t, id, l->full);
		lock_free(v, l);
		turns(v);
		break;
	}
}

void
vault_leave(struct tab *t)
{
	struct vault *v;
	struct lock *l, *next;

	for (v = vaults; v != NULL; v = v->next) {
		bool some = false;

		for (l = v->locks; l != NULL; l = next) {
			next = l->next;
			if (l->t != t)
				continue;
			take_back(v, l);
			lock_free(v, l);
			some = true;
		}
		if (some)
			turns(v);
	}
}

/* ---- All of them ---- */

void
vault_hosts(void (*f)(const char *host, void *with), void *with)
{
	const struct vault *v;
	struct url u;

	for (v = vaults; v != NULL; v = v->next)
		if (!v->bare && url_split(v->jar, &u))
			f(u.host, with);
}

void
vault_forget(const char *host)
{
	struct vault **at = &vaults, *v;
	struct lock *l;
	struct url u;

	while ((v = *at) != NULL) {
		if (host != NULL && (!url_split(v->jar, &u) || strcmp(site_of(
		    u.host), site_of(host)) != 0)) {
			at = &v->next;
			continue;
		}
		empty(v);
		if (tabs.dump < 0)
			all_write(v);
		for (l = v->locks; l != NULL; l = l->next)
			undo_free(l);
		if (v->locks != NULL) {
			at = &v->next;
			continue;
		}
		*at = v->next;
		free(v->head);
		free(v->jar);
		free(v);
		nvaults--;
	}
	list_save();
}

void
vault_load(void)
{
	struct reader r;
	struct vault *v;
	size_t n;
	char *all = keeper_read("data", &n);

	if (all == NULL)
		return;
	r = (struct reader){ (const uint8_t *)all, (const uint8_t *)all + n,
	    false };
	if (get_int(&r) == MAGIC)
		while (r.p < r.end) {
			const char *jar = get_line(&r);
			int64_t used = get_int(&r);

			if (r.bad || (v = vault_of(jar)) == NULL)
				break;
			v->used = used;
		}
	free(all);
}
