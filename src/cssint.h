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
	char pseudo;
	const char *base;
};

/* From @property */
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
int finder_find(const struct finder *f, const struct doc *d,
    bool (*visited)(const char *), const struct node *n, struct found *out,
    int room);

const char *css_scan(const char *p, const char *end, const char *stop);
struct decl *css_inline(const char *text, struct arena *a, int *n);

int css_property(const char *name);	/* interned; -1 if it isn't known */
bool css_knows(const char *name, struct span value);
bool css_length_in(const struct style *st, const struct surround *around,
    struct span s, struct len *l);

#endif
