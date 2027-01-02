/* SPDX-License-Identifier: 0BSD */
/* What css.c and style.c know of each other */
#ifndef CSSINT_H
#define CSSINT_H

#include "css.h"

struct decl {
	const char *name;		/* interned */
	const char *value;
	int prop;
	bool custom, important, has_var;
};

struct found {
	const struct decl *decls;
	int n;
	uint32_t weight;
	int layer, order;
	int near;		/* how far away the root of its @scope is */
	char pseudo;
	const char *base;
};

/* From @property */
struct key {			/* of @keyframes */
	float at[4];		/* 0 to 1 */
	int nat;
	struct decl *decls;
	int ndecls;
};
struct frames {
	const char *name;		/* interned */
	struct key *keys;
	int nkeys;
};
const struct frames *css_frames(const struct sheet *s, const char *name);
/* The inside of @keyframes, in memory that's the arena's */
void css_keys(struct arena *a, const char *text, size_t n, struct frames *f);

struct ctx {
	const struct surround *around;
	struct arena *a;
	struct pool *pool;		/* or NULL */
	struct style *st;		/* being made */
	const struct style *parent;
	const char *base;		/* for addresses */
	float root_size;
	bool dark;			/* the page can be dark, and is */
	uint8_t *marks;			/* which ones were set, or NULL */
};

struct known_var {
	const char *name;		/* interned */
	const char *value;		/* at first, or NULL */
	bool handed_down;
};
int css_vars(const struct sheet *s, const struct known_var **v);

struct finder;
struct finder *finder_new(struct sheet *const *sheets, int n,
    const struct surround *around);
void finder_free(struct finder *f);
/* What the elements around one are: a bit for each name, id and class */
struct crowd { uint64_t bits[8]; };
void crowd_add(struct crowd *c, const struct node *n);
uint64_t sheet_id(const struct sheet *s);	/* no two have the same */
/* Host: of the shadow tree that it's for, or NULL. Way: 0 for what's in that
 * tree and the host itself, '/' for what's in its slots, or '|' for parts of
 * shadow trees in there */
struct told;
int finder_find(const struct finder *f, const struct doc *d,
    bool (*visited)(const char *), const struct crowd *around,
    const struct node *n, const struct node *host, char way,
    bool starting, struct told *told, struct found *out, int room);
bool finder_starts(const struct finder *f);

/* Of the elements in one, whether some are the first or the last, or what's
 * before or after them; and of itself, whether it's empty */
enum { ASKED_FIRST = 1, ASKED_LAST = 2, ASKED_BEFORE = 4, ASKED_AFTER = 8,
	ASKED_EMPTY = 16 };

/* What :has() answered when styles were made */
struct told *told_new(void);
void told_free(struct told *t);

/* How far others can look different if an element gets or loses a class,
 * an id or an attribute (or its tag, for :has()): only that one, what's in it,
 * what's around it or beside it too, or anywhere */
struct reach;
enum { REACH_HAD = 8 };		/* and :has() can ask for it */
int reach_more(int a, int b);		/* the farther one */
/* A set of (interned) names: it may say that it has more than it does. */
struct names { uint64_t bits[256]; };
void names_put(struct names *c, const char *key);
bool reach_up(struct reach *r, struct node *n, const struct names *who,
    bool new);
/* After reach_up(), before styles are made: marks those for which it has another
 * answer now. False if it can be all */
bool reach_had_now(struct reach *r, struct doc *d,
    bool (*visited)(const char *), struct told *told);
struct reach *reach_new(struct sheet *const *sheets, int n);
void reach_free(struct reach *r);
int reach_of(const struct reach *r, const char *key);	/* interned */
int reach_kind(const struct reach *r, char what);
int reach_state(const struct reach *r, const struct node *n, char what);
bool reach_had(const struct reach *r, const struct node *came);

/* What a variable stands for there, or NULL */
const char *css_var(const struct style *st, const char *name);

const char *css_scan(const char *p, const char *end, const char *stop);
struct decl *css_inline(const char *text, struct arena *a, int *n);

int css_property(const char *name);	/* interned; -1 if it isn't known */
bool css_knows(const char *name, struct span value);
int css_count(void);			/* of all properties */
const char *css_name_of(int prop);
/* Can it be somewhere between two values? */
bool css_moves(int prop);
bool css_differs(int prop, const struct style *a, const struct style *b);
/* Set it to a value in between: 0 is a's, 1 is b's. */
void css_mix(struct ctx *c, int prop, const struct style *a,
    const struct style *b, float t);
bool css_mixes(int prop, const struct style *a, const struct style *b);
/* What it's worth for the page: 0 it's drawn, 1 others move, 2 it's handed
 * down */
int css_weight(int prop);
bool css_handed(int prop);
bool css_draws(int prop);		/* how a picture inside is drawn */
/* Copy one property, with its text */
void css_take(struct arena *a, int prop, struct style *to,
    const struct style *from);
/* After css_apply: what these values point to is as old as st now. */
void css_own(struct arena *a, struct style *st, const uint8_t *which);
void css_apply(struct ctx *c, const struct decl *d, int n);
void css_settle(struct style *st);	/* after things were set */
bool css_length_in(const struct style *st, const struct surround *around,
    struct span s, struct len *l);

#endif
