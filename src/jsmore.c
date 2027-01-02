/* SPDX-License-Identifier: 0BSD */
/* What scripts find ready: maps and sets, bytes, proxies, JSON, and what can
 * be done with iterators */
#include <stdio.h>
#include <stdlib.h>

#include "jsint.h"

#define FN(name) static jsv name(js *J, jsv self, int n, jsv *a)

static void
tag(js *J, enum proto p, const char *name)
{
	js_def(J, J->protos[p], SYM(toStringTag), js_text(J, name), PC);
}

static void
need_new(js *J, const char *name)
{
	if (J->target == JS_UNDEF)
		js_type_error(J, "Constructor %s requires 'new'", name);
}

static void
need_fn(js *J, jsv f)
{
	if (!js_calls(f))
		js_type_error(J, "%s is not a function", js_say(J, f));
}

/* ---- Maps ---- */

struct js_map *
js_map_new(js *J, enum obj_class c, enum proto p)
{
	return js_obj_make(J, c, sizeof(struct js_map), J->protos[p]);
}

/* Text with the same letters is made the same text first. */
static jsv
map_key(js *J, jsv key)
{
	if (js_is_str(key))
		return js_atom(J, key);
	/* One 0, and one NaN */
	return js_is_num(key) ? js_num(js_double(key) + 0.0) : key;
}

static uint32_t
hash_of(js *J, jsv key)
{
	uint64_t h = key;

	if (js_is_big(key))
		h = js_big_bits(J, key);
	h ^= h >> 32;
	h *= 0x9e3779b97f4a7c15u;
	return (uint32_t)(h >> 32);
}

static bool
same_key(js *J, jsv a, jsv b)
{
	return a == b || (js_is_big(a) && js_is_big(b) && js_same(J, a, b));
}

struct js_entry *
js_map_find(js *J, struct js_map *m, jsv key)
{
	uint32_t i;

	if (m->hash_size == 0)
		return NULL;
	key = map_key(J, key);
	for (i = m->hash[hash_of(J, key) & (m->hash_size - 1)]; i != 0; i =
	    m->e[i - 1].next)
		if (same_key(J, m->e[i - 1].key, key))
			return &m->e[i - 1];
	return NULL;
}

/* Close the gaps, and make the table larger if it's needed. */
static void
map_grow(js *J, struct js_map *m)
{
	uint32_t i, n = 0, size = 8, room;

	for (i = 0; i < m->n; i++)
		if (m->e[i].key != JS_HOLE)
			m->e[n++] = m->e[i];
	m->n = n;
	if (n > 1 << 24)
		js_fail(J, P_RANGE_ERROR, "Map maximum size exceeded");
	room = n < 4 ? 4 : n * 2;
	if (room != m->room) {
		m->e = js_memory(J, m->e, m->room * sizeof(*m->e), room *
		    sizeof(*m->e));
		m->room = room;
	}
	while (size < room)
		size *= 2;
	if (size != m->hash_size) {
		m->hash = js_memory(J, m->hash, m->hash_size *
		    sizeof(*m->hash), size * sizeof(*m->hash));
		m->hash_size = size;
	}
	memset(m->hash, 0, size * sizeof(*m->hash));
	for (i = 0; i < n; i++) {
		uint32_t h = hash_of(J, m->e[i].key) & (size - 1);

		m->e[i].next = m->hash[h];
		m->hash[h] = i + 1;
	}
}

void
js_map_set(js *J, struct js_map *m, jsv key, jsv v)
{
	struct js_entry *e = js_map_find(J, m, key);
	uint32_t h;

	if (e != NULL) {
		e->value = v;
		return;
	}
	key = map_key(J, key);
	if (m->n == m->room)
		map_grow(J, m);
	h = hash_of(J, key) & (m->hash_size - 1);
	e = &m->e[m->n++];
	e->key = key;
	e->value = v;
	e->seq = ++m->seq;
	e->next = m->hash[h];
	m->hash[h] = m->n;
	m->live++;
}

bool
js_map_drop(js *J, struct js_map *m, jsv key)
{
	struct js_entry *e = js_map_find(J, m, key);
	uint32_t *at, i;

	if (e == NULL)
		return false;
	i = (uint32_t)(e - m->e) + 1;
	for (at = &m->hash[hash_of(J, e->key) & (m->hash_size - 1)]; *at != i;
	    at = &m->e[*at - 1].next)
		;
	*at = e->next;
	e->key = JS_HOLE;
	e->value = JS_UNDEF;
	m->live--;
	return true;
}

static void
map_clear(struct js_map *m)
{
	m->n = m->live = 0;
	if (m->hash_size > 0)
		memset(m->hash, 0, m->hash_size * sizeof(*m->hash));
}

/* The first one after that number. at: where it probably is */
struct js_entry *
js_map_after(struct js_map *m, uint32_t *at, uint32_t seq)
{
	uint32_t low = *at, high;

	/* Everything before it has to have a smaller number. */
	if (low > m->n || (low > 0 && m->e[low - 1].seq > seq) || (low < m->n
	    && m->e[low].seq > seq + 1) || (low == m->n && low > 0 && m->e[low
	    - 1].seq != seq)) {
		for (low = 0, high = m->n; low < high;) {
			uint32_t mid = (low + high) / 2;

			if (m->e[mid].seq <= seq)
				low = mid + 1;
			else
				high = mid;
		}
	}
	while (low < m->n && m->e[low].key == JS_HOLE)
		low++;
	*at = low;
	return low < m->n ? &m->e[low] : NULL;
}

static struct js_map *
map_of(js *J, jsv self, enum obj_class c)
{
	if (!js_is(self, c))
		js_type_error(J, "Method %s called on incompatible receiver "
		    "%s", js_utf8(J, js_key_str(J, J->callee->name), NULL),
		    js_say(J, self));
	return js_ptr(self);
}

static jsv
map_make(js *J, enum obj_class c, enum proto p, const char *name, jsv from,
    bool pairs)
{
	struct js_map *m;
	struct js_walk w;
	jsv v, add;
	bool usual;

	need_new(J, name);
	m = js_obj_make(J, c, sizeof(*m), js_proto_for(J, J->target, p));
	if (js_is_none(from))
		return js_from_obj(m);
	add = js_get(J, js_from_obj(m), pairs ? NAME(set) : NAME(add));
	need_fn(J, add);
	usual = js_is(add, OBJ_FN) && ((struct js_fn *)js_ptr(add))->native !=
	    NULL && (c == OBJ_MAP || c == OBJ_SET);
	js_walk(J, &w, from);
	while (js_walk_next(J, &w, &v)) {
		struct js_trap t;
		jsv args[2];

		if (usual && !pairs) {
			js_map_set(J, m, v, JS_UNDEF);
			continue;
		}
		if (JS_CATCH(J, t)) {
			jsv e = J->error;

			js_caught(J, &t);
			js_walk_end(J, &w);
			js_throw(J, e);
		}
		args[0] = v;
		if (pairs) {
			if (!js_is_obj(v))
				js_type_error(J, "Iterator value %s is not an "
				    "entry object", js_say(J, v));
			args[0] = js_get(J, v, js_num(0));
			args[1] = js_get(J, v, js_num(1));
		}
		js_call(J, add, js_from_obj(m), pairs ? 2 : 1, args);
		js_caught(J, &t);
	}
	return js_from_obj(m);
}

FN(map_new)
{
	(void)self;
	return map_make(J, OBJ_MAP, P_MAP, "Map", ARG(0), true);
}

FN(set_new)
{
	(void)self;
	return map_make(J, OBJ_SET, P_SET, "Set", ARG(0), false);
}

FN(weakmap_new)
{
	(void)self;
	return map_make(J, OBJ_WEAKMAP, P_WEAKMAP, "WeakMap", ARG(0), true);
}

FN(weakset_new)
{
	(void)self;
	return map_make(J, OBJ_WEAKSET, P_WEAKSET, "WeakSet", ARG(0), false);
}

#define CLASS ((enum obj_class)J->callee->magic)
#define MAP map_of(J, self, CLASS)

FN(map_get)
{
	struct js_entry *e = js_map_find(J, MAP, ARG(0));

	return e != NULL ? e->value : JS_UNDEF;
}

FN(map_has)
{
	return js_bool(js_map_find(J, MAP, ARG(0)) != NULL);
}

FN(map_delete)
{
	return js_bool(js_map_drop(J, MAP, ARG(0)));
}

FN(map_set)
{
	struct js_map *m = MAP;

	if ((CLASS == OBJ_WEAKMAP || CLASS == OBJ_WEAKSET) && !js_is_obj(
	    ARG(0)) && !(js_is_sym(ARG(0)) && ((struct js_sym *)js_ptr(
	    a[0]))->registered == JS_UNDEF))
		js_type_error(J, "Invalid value used %s", CLASS == OBJ_WEAKMAP
		    ? "as weak map key" : "in weak set");
	js_map_set(J, m, ARG(0), CLASS == OBJ_MAP || CLASS == OBJ_WEAKMAP ?
	    ARG(1) : JS_UNDEF);
	return self;
}

FN(map_empty)
{
	(void)n, (void)a;
	map_clear(MAP);
	return JS_UNDEF;
}

FN(map_size)
{
	(void)n, (void)a;
	return js_num(MAP->live);
}

FN(map_each)
{
	struct js_map *m = MAP;
	struct js_entry *e;
	uint32_t at = 0, seq = 0;

	need_fn(J, ARG(0));
	while ((e = js_map_after(m, &at, seq)) != NULL) {
		jsv args[3];

		seq = e->seq;
		at++;
		args[0] = CLASS == OBJ_MAP ? e->value : e->key;
		args[1] = e->key;
		args[2] = self;
		js_call(J, a[0], ARG(1), 3, args);
	}
	return JS_UNDEF;
}

FN(map_iter)
{
	int what = J->callee->magic;		/* class * 4 + keys... */

	(void)n, (void)a;
	map_of(J, self, (enum obj_class)(what / 4));
	return js_iter_new(J, what / 4 == OBJ_MAP ? P_MAP_ITER : P_SET_ITER,
	    self, what % 4);
}

/* ---- What two sets have in common ---- */

struct other { jsv o, has, keys; double size; };

static struct other
other_set(js *J, jsv v)
{
	struct other o = { .o = v };

	if (!js_is_obj(v))
		js_type_error(J, "%s is not an object", js_say(J, v));
	o.size = js_to_num(J, js_get(J, v, NAME(size)));
	if (o.size != o.size)
		js_type_error(J, "The 'size' property must be a number");
	o.size = trunc(o.size);
	if (o.size < 0)
		js_fail(J, P_RANGE_ERROR, "'%.0f' is an invalid size",
		    o.size);
	o.has = js_get(J, v, NAME(has));
	need_fn(J, o.has);
	o.keys = js_get(J, v, NAME(keys));
	need_fn(J, o.keys);
	return o;
}

static bool
other_has(js *J, struct other *o, jsv v)
{
	return js_truth(J, js_call(J, o->has, o->o, 1, &v));
}

static void
other_walk(js *J, struct other *o, struct js_walk *w)
{
	w->iter = js_call(J, o->keys, o->o, 0, NULL);
	if (!js_is_obj(w->iter))
		js_type_error(J, "%s is not an object", js_say(J, w->iter));
	w->next = js_get(J, w->iter, NAME(next));
}

enum { UNION, INTERSECTION, DIFFERENCE, SYMMETRIC, SUBSET, SUPERSET, DISJOINT };

FN(set_with)
{
	struct js_map *m = map_of(J, self, OBJ_SET), *r;
	struct other o = other_set(J, ARG(0));
	struct js_walk w;
	struct js_entry *e;
	uint32_t at = 0, seq = 0;
	int what = J->callee->magic;
	jsv v;

	if (what >= SUBSET) {
		if (what == SUBSET ? m->live > o.size : what == SUPERSET ?
		    m->live < o.size : false)
			return JS_FALSE;
		if (what == SUBSET || (what == DISJOINT && m->live <=
		    o.size)) {
			while ((e = js_map_after(m, &at, seq)) != NULL) {
				seq = e->seq;
				at++;
				if (other_has(J, &o, e->key) != (what ==
				    SUBSET))
					return JS_FALSE;
			}
			return JS_TRUE;
		}
		other_walk(J, &o, &w);
		while (js_walk_next(J, &w, &v))
			if ((js_map_find(J, m, v) != NULL) != (what ==
			    SUPERSET)) {
				js_shut(J, &w.iter, w.next, false);
				return JS_FALSE;
			}
		return JS_TRUE;
	}
	r = js_map_new(J, OBJ_SET, P_SET);
	if (what != INTERSECTION)
		for (at = 0; at < m->n; at++)
			if (m->e[at].key != JS_HOLE)
				js_map_set(J, r, m->e[at].key, JS_UNDEF);
	at = 0;
	if ((what == INTERSECTION || what == DIFFERENCE) && m->live <=
	    o.size) {
		while ((e = js_map_after(m, &at, seq)) != NULL) {
			seq = e->seq;
			at++;
			v = e->key;
			if (!other_has(J, &o, v))
				continue;
			if (what == INTERSECTION)
				js_map_set(J, r, v, JS_UNDEF);
			else
				js_map_drop(J, r, v);
		}
		return js_from_obj(r);
	}
	other_walk(J, &o, &w);
	while (js_walk_next(J, &w, &v)) {
		bool mine = js_map_find(J, m, v) != NULL;

		if (what == UNION || (what == INTERSECTION && mine) || (what ==
		    SYMMETRIC && !mine))
			js_map_set(J, r, v, JS_UNDEF);
		else if (what == DIFFERENCE || what == SYMMETRIC)
			js_map_drop(J, r, v);
	}
	return js_from_obj(r);
}

FN(weakref_new)
{
	struct js_map *m;

	(void)self;
	need_new(J, "WeakRef");
	if (!js_is_obj(ARG(0)) && !js_is_sym(ARG(0)))
		js_type_error(J, "WeakRef: target must be an object");
	m = js_obj_make(J, OBJ_WEAKREF, sizeof(*m), js_proto_for(J, J->target,
	    P_WEAKREF));
	js_map_set(J, m, a[0], JS_UNDEF);
	return js_from_obj(m);
}

FN(weakref_deref)
{
	struct js_map *m = map_of(J, self, OBJ_WEAKREF);

	(void)n, (void)a;
	return m->n > 0 && m->e[0].key != JS_HOLE ? m->e[0].key : JS_UNDEF;
}

/* It's allowed to never call back. */
FN(registry_new)
{
	struct js_obj *o;

	(void)self;
	need_new(J, "FinalizationRegistry");
	need_fn(J, ARG(0));
	o = js_obj_make(J, OBJ_PLAIN, sizeof(*o), js_proto_for(J, J->target,
	    P_OBJECT));
	return js_from_obj(o);
}

FN(registry_do)
{
	(void)J, (void)self, (void)n, (void)a;
	return J->callee->magic ? JS_FALSE : JS_UNDEF;
}

static void
lib_maps(js *J)
{
#define COMMON(c) { "delete", map_delete, 1, 0, c }, { "has", map_has, 1, 0, c }
	static const struct js_def map[] = {
		COMMON(OBJ_MAP),
		{ "get", map_get, 1, 0, OBJ_MAP },
		{ "set", map_set, 2, 0, OBJ_MAP },
		{ "clear", map_empty, 0, 0, OBJ_MAP },
		{ "forEach", map_each, 1, 0, OBJ_MAP },
		{ "size", map_size, 0, DEF_GET, OBJ_MAP },
		{ "keys", map_iter, 0, 0, OBJ_MAP * 4 },
		{ "values", map_iter, 0, 0, OBJ_MAP * 4 + 1 },
		{ "entries", map_iter, 0, 0, OBJ_MAP * 4 + 2 },
	}, set[] = {
		COMMON(OBJ_SET),
		{ "add", map_set, 1, 0, OBJ_SET },
		{ "clear", map_empty, 0, 0, OBJ_SET },
		{ "forEach", map_each, 1, 0, OBJ_SET },
		{ "size", map_size, 0, DEF_GET, OBJ_SET },
		{ "values", map_iter, 0, 0, OBJ_SET * 4 + 1 },
		{ "entries", map_iter, 0, 0, OBJ_SET * 4 + 2 },
		{ "union", set_with, 1, 0, UNION },
		{ "intersection", set_with, 1, 0, INTERSECTION },
		{ "difference", set_with, 1, 0, DIFFERENCE },
		{ "symmetricDifference", set_with, 1, 0, SYMMETRIC },
		{ "isSubsetOf", set_with, 1, 0, SUBSET },
		{ "isSupersetOf", set_with, 1, 0, SUPERSET },
		{ "isDisjointFrom", set_with, 1, 0, DISJOINT },
	}, weakmap[] = {
		COMMON(OBJ_WEAKMAP),
		{ "get", map_get, 1, 0, OBJ_WEAKMAP },
		{ "set", map_set, 2, 0, OBJ_WEAKMAP },
	}, weakset[] = {
		COMMON(OBJ_WEAKSET),
		{ "add", map_set, 1, 0, OBJ_WEAKSET },
	}, weakref[] = {
		{ "deref", weakref_deref, 0, 0, 0 },
	}, registry[] = {
		{ "register", registry_do, 2, 0, 0 },
		{ "unregister", registry_do, 1, 0, 1 },
	};
	struct js_obj *p = J->protos[P_MAP];
	struct js_fn *c;

	js_species(J, js_ctor(J, "Map", map_new, 0, P_MAP));
	js_defs(J, p, map, COUNT(map));
	js_def(J, p, SYM(iterator), js_get_text(J, js_from_obj(p), "entries"),
	    PW | PC);
	tag(J, P_MAP, "Map");
	p = J->protos[P_SET];
	js_species(J, js_ctor(J, "Set", set_new, 0, P_SET));
	js_defs(J, p, set, COUNT(set));
	js_def(J, p, NAME(keys), js_get_text(J, js_from_obj(p), "values"), PW |
	    PC);
	js_def(J, p, SYM(iterator), js_get_text(J, js_from_obj(p), "values"),
	    PW | PC);
	tag(J, P_SET, "Set");
	js_ctor(J, "WeakMap", weakmap_new, 0, P_WEAKMAP);
	js_defs(J, J->protos[P_WEAKMAP], weakmap, COUNT(weakmap));
	tag(J, P_WEAKMAP, "WeakMap");
	js_ctor(J, "WeakSet", weakset_new, 0, P_WEAKSET);
	js_defs(J, J->protos[P_WEAKSET], weakset, COUNT(weakset));
	tag(J, P_WEAKSET, "WeakSet");
	js_ctor(J, "WeakRef", weakref_new, 1, P_WEAKREF);
	js_defs(J, J->protos[P_WEAKREF], weakref, 1);
	tag(J, P_WEAKREF, "WeakRef");
	c = js_fn_new(J, registry_new, "FinalizationRegistry", 1);
	c->c.flags |= OBJ_BUILDS;
	p = js_obj_new(J, P_OBJECT);
	js_defs(J, p, registry, COUNT(registry));
	js_def(J, p, SYM(toStringTag), js_text(J, "FinalizationRegistry"),
	    PC);
	js_def(J, p, NAME(constructor), js_from_obj(c), PW | PC);
	js_def(J, (struct js_obj *)c, NAME(prototype), js_from_obj(p), 0);
	js_def(J, J->global, js_text_key(J, "FinalizationRegistry"),
	    js_from_obj(c), PW | PC);
}

/* ---- Bytes ---- */

static const uint8_t type_size[] = { 1, 1, 1, 2, 2, 4, 4, 4, 8, 8, 8 };
static const char *const type_names[] = { "Int8Array", "Uint8Array",
	"Uint8ClampedArray", "Int16Array", "Uint16Array", "Int32Array",
	"Uint32Array", "Float32Array", "Float64Array", "BigInt64Array",
	"BigUint64Array" };

struct js_bytes *
js_buffer(js *J, size_t n)
{
	struct js_bytes *b = js_obj_make(J, OBJ_BUFFER, sizeof(*b),
	    J->protos[P_BUFFER]);

	if (n > (size_t)1 << 31)
		js_fail(J, P_RANGE_ERROR, "Array buffer allocation failed");
	if (n > 0) {
		b->p = js_memory(J, NULL, 0, n);
		memset(b->p, 0, n);
	}
	b->n = n;
	return b;
}

struct js_typed *
js_typed_new(js *J, enum typed type, struct js_bytes *b, size_t at, size_t n)
{
	struct js_typed *t = js_obj_make(J, OBJ_TYPED, sizeof(*t),
	    J->protos[P_TYPED_FIRST + type]);

	t->c.flags |= OBJ_ODD;
	t->buf = b;
	t->type = type;
	t->at = at;
	t->n = n;
	return t;
}

/* Its buffer may have been given away. */
size_t
js_typed_n(const struct js_typed *t)
{
	return t->at + t->n * (js_class(t) == OBJ_VIEW ? 1 :
	    type_size[t->type]) <= t->buf->n ? t->n : 0;
}

static jsv
raw_get(js *J, const uint8_t *p, enum typed type)
{
	union { int8_t i8; int16_t i16; uint16_t u16; int32_t i32; uint32_t
	    u32; float f; double d; uint64_t u64; } u;

	memcpy(&u, p, type_size[type]);
	switch (type) {
	case TY_I8: return js_num(u.i8);
	case TY_U8: case TY_U8C: return js_num(*p);
	case TY_I16: return js_num(u.i16);
	case TY_U16: return js_num(u.u16);
	case TY_I32: return js_num(u.i32);
	case TY_U32: return js_num(u.u32);
	case TY_F32: return js_num((double)u.f);
	case TY_F64: return js_num(u.d);
	default: return js_big_of_bits(J, u.u64, type == TY_I64);
	}
}

/* v has to be a number, or a large one. */
static void
raw_set(js *J, uint8_t *p, enum typed type, jsv v)
{
	union { int32_t i32; float f; double d; uint64_t u64; } u;

	switch (type) {
	case TY_U8C: {
		double d = js_double(v);

		*p = d > 0 ? d < 255 ? (uint8_t)nearbyint(d) : 255 : 0;
		return;
	}
	case TY_F32: u.f = (float)js_double(v); break;
	case TY_F64: u.d = js_double(v); break;
	case TY_I64: case TY_U64: u.u64 = js_big_bits(J, v); break;
	default: u.i32 = js_to_i32(J, v); break;
	}
	memcpy(p, &u, type_size[type]);
}

static jsv
fit(js *J, enum typed type, jsv v)
{
	if (type < TY_I64)
		return js_num(js_to_num(J, v));
	return js_big_of_bits(J, js_big_bits(J, v), type == TY_I64);
}

jsv
js_typed_get(js *J, struct js_typed *t, size_t i)
{
	return raw_get(J, t->buf->p + t->at + i * type_size[t->type],
	    t->type);
}

void
js_typed_set(js *J, struct js_typed *t, size_t i, jsv v)
{
	v = fit(J, t->type, v);
	if (i < js_typed_n(t))
		raw_set(J, t->buf->p + t->at + i * type_size[t->type], t->type,
		    v);
}

static double
to_index(js *J, jsv v)
{
	double d = js_to_int(J, v);

	if (d < 0 || d > 9007199254740991.0)
		js_fail(J, P_RANGE_ERROR, "Invalid offset or length");
	return d;
}

FN(buffer_new)
{
	double len;
	struct js_bytes *b;
	struct js_obj *proto;

	(void)self;
	need_new(J, "ArrayBuffer");
	len = to_index(J, ARG(0));
	proto = js_proto_for(J, J->target, P_BUFFER);
	if (len > (double)((size_t)1 << 31))
		js_fail(J, P_RANGE_ERROR, "Array buffer allocation failed");
	b = js_buffer(J, (size_t)len);
	js_set_proto(J, (struct js_obj *)b, proto);
	return js_from_obj(b);
}

static struct js_bytes *
buffer_of(js *J, jsv self)
{
	if (!js_is(self, OBJ_BUFFER))
		js_type_error(J, "Method ArrayBuffer.prototype.%s called on "
		    "incompatible receiver %s", js_utf8(J, js_key_str(J,
		    J->callee->name), NULL), js_say(J, self));
	return js_ptr(self);
}

FN(buffer_get)
{
	struct js_bytes *b = buffer_of(J, self);

	(void)n, (void)a;
	switch (J->callee->magic) {
	case 0: return js_num((double)b->n);
	case 1: return js_bool(b->c.flags & OBJ_FIXED && b->p == NULL && b->n ==
	    0);
	default: return JS_FALSE;
	}
}

FN(buffer_slice)
{
	struct js_bytes *b = buffer_of(J, self), *r;
	double len = (double)b->n, from = js_index_arg(J, ARG(0), len, 0), to =
	    js_index_arg(J, ARG(1), len, len);

	r = js_buffer(J, to > from ? (size_t)(to - from) : 0);
	if (r->n > 0 && from + (double)r->n <= (double)b->n)
		memcpy(r->p, b->p + (size_t)from, r->n);
	return js_from_obj(r);
}

/* Give its bytes to a new one. */
FN(buffer_transfer)
{
	struct js_bytes *b = buffer_of(J, self), *r;
	double len = ARG(0) == JS_UNDEF ? (double)b->n : to_index(J, a[0]);

	if (len > (double)((size_t)1 << 31))
		js_fail(J, P_RANGE_ERROR, "Array buffer allocation failed");
	if (b->lent != NULL)
		js_type_error(J, "the memory of WebAssembly can't be given "
		    "away");
	r = js_buffer(J, (size_t)len);
	if (r->n > 0 && b->n > 0)
		memcpy(r->p, b->p, r->n < b->n ? r->n : b->n);
	js_memory(J, b->p, b->n, 0);
	b->p = NULL;
	b->n = 0;
	b->c.flags |= OBJ_FIXED;
	return js_from_obj(r);
}

FN(buffer_is_view)
{
	(void)J, (void)self;
	return js_bool(js_is(ARG(0), OBJ_TYPED) || js_is(ARG(0), OBJ_VIEW));
}

static struct js_typed *
typed_of(js *J, jsv self)
{
	if (!js_is(self, OBJ_TYPED))
		js_type_error(J, "this is not a typed array.");
	return js_ptr(self);
}

/* One of the same type, for what a method gives back */
static struct js_typed *
typed_like(js *J, struct js_typed *t, double n)
{
	jsv c = js_get(J, js_from_obj(t), NAME(constructor)), len = js_num(n),
	    r;

	if (js_is_obj(c)) {
		c = js_get(J, c, SYM(species));
		if (!js_is_none(c) && c != js_get(J, js_from_obj(J->protos[
		    P_TYPED_FIRST + t->type]), NAME(constructor))) {
			r = js_construct(J, c, 1, &len, c);
			typed_of(J, r);
			if ((((struct js_typed *)js_ptr(r))->type >= TY_I64) !=
			    (t->type >= TY_I64) || js_typed_n(js_ptr(r)) < n)
				js_type_error(J, "Content type mismatch");
			return js_ptr(r);
		}
	} else if (c != JS_UNDEF)
		js_type_error(J, "object.constructor is not an object");
	return js_typed_new(J, t->type, js_buffer(J, (size_t)n *
	    type_size[t->type]), 0, (size_t)n);
}

FN(typed_new)
{
	enum typed type = (enum typed)J->callee->magic;
	size_t size = type_size[type];
	struct js_obj *proto;
	struct js_typed *t;
	struct js_arr *list = NULL;
	jsv v = ARG(0);
	double len, i;

	(void)self;
	need_new(J, type_names[type]);
	proto = js_proto_for(J, J->target, (enum proto)(P_TYPED_FIRST +
	    (int)type));
	if (js_is(v, OBJ_BUFFER)) {
		struct js_bytes *b = js_ptr(v);
		double at = to_index(J, ARG(1));

		if (fmod(at, (double)size) != 0)
			js_fail(J, P_RANGE_ERROR, "start offset of %s should "
			    "be a multiple of %d", type_names[type],
			    (int)size);
		if (ARG(2) == JS_UNDEF) {
			if (b->n % size != 0)
				js_fail(J, P_RANGE_ERROR, "byte length of %s "
				    "should be a multiple of %d",
				    type_names[type], (int)size);
			len = ((double)b->n - at) / (double)size;
			if (len < 0)
				js_fail(J, P_RANGE_ERROR, "Start offset %.0f "
				    "is outside the bounds of the buffer",
				    at);
		} else {
			len = to_index(J, a[2]);
			if (at + len * (double)size > (double)b->n)
				js_fail(J, P_RANGE_ERROR, "Invalid typed "
				    "array length: %.0f", len);
		}
		t = js_typed_new(J, type, b, (size_t)at, (size_t)len);
		js_set_proto(J, (struct js_obj *)t, proto);
		return js_from_obj(t);
	}
	if (js_is_obj(v)) {
		jsv f = js_get(J, v, SYM(iterator));

		if (js_is(v, OBJ_TYPED))
			len = (double)js_typed_n(js_ptr(v));
		else if (!js_is_none(f)) {
			struct js_walk w;
			jsv x;

			list = js_arr_new(J, 0);
			js_walk(J, &w, v);
			while (js_walk_next(J, &w, &x))
				js_push(J, list, x);
			len = list->n;
		} else
			len = js_length(J, v);
	} else
		len = to_index(J, v);
	if (len * (double)size > (double)((size_t)1 << 31))
		js_fail(J, P_RANGE_ERROR, "Invalid typed array length: %.0f",
		    len);
	t = js_typed_new(J, type, js_buffer(J, (size_t)len * size), 0,
	    (size_t)len);
	js_set_proto(J, (struct js_obj *)t, proto);
	if (js_is(v, OBJ_TYPED)) {
		struct js_typed *from = js_ptr(v);

		if ((from->type >= TY_I64) != (type >= TY_I64))
			js_type_error(J, "Cannot mix BigInt and other types, "
			    "use explicit conversions");
		if (from->type == type && len > 0) {
			memcpy(t->buf->p, from->buf->p + from->at, t->n *
			    size);
			return js_from_obj(t);
		}
	}
	if (js_is_obj(v))
		for (i = 0; i < len; i++)
			js_typed_set(J, t, (size_t)i, list != NULL ?
			    list->v[(uint32_t)i] : js_get(J, v, js_num(i)));
	return js_from_obj(t);
}

FN(typed_none)
{
	(void)self, (void)n, (void)a;
	js_type_error(J, "Abstract class TypedArray not directly "
	    "constructable");
}

FN(typed_get)
{
	struct js_typed *t;

	(void)n, (void)a;
	if (J->callee->magic == 4)
		return js_is(self, OBJ_TYPED) ? js_text(J, type_names[((struct
		    js_typed *)js_ptr(self))->type]) : JS_UNDEF;
	t = typed_of(J, self);
	switch (J->callee->magic) {
	case 0: return js_from_obj(t->buf);
	case 1: return js_num((double)(js_typed_n(t) * type_size[t->type]));
	case 2: return js_num(js_typed_n(t) == 0 && t->n > 0 ? 0 : (double)
	    t->at);
	default: return js_num((double)js_typed_n(t));
	}
}

FN(typed_put)
{
	struct js_typed *t = typed_of(J, self);
	double at = js_to_int(J, ARG(1)), len, i;
	jsv from = ARG(0);

	if (at < 0)
		js_fail(J, P_RANGE_ERROR, "offset is out of bounds");
	if (js_is(from, OBJ_TYPED)) {
		struct js_typed *f = js_ptr(from);

		len = (double)js_typed_n(f);
		if (len + at > (double)js_typed_n(t))
			js_fail(J, P_RANGE_ERROR, "offset is out of bounds");
		if ((f->type >= TY_I64) != (t->type >= TY_I64))
			js_type_error(J, "Cannot mix BigInt and other types, "
			    "use explicit conversions");
		if (len == 0)
			return JS_UNDEF;
		if (f->type == t->type) {
			memmove(t->buf->p + t->at + (size_t)at *
			    type_size[t->type], f->buf->p + f->at, (size_t)len
			    * type_size[t->type]);
			return JS_UNDEF;
		}
		if (f->buf == t->buf) {
			/* They may overlap. */
			struct js_typed *copy = js_typed_new(J, f->type,
			    js_buffer(J, f->n * type_size[f->type]), 0, f->n);

			memcpy(copy->buf->p, f->buf->p + f->at, f->n *
			    type_size[f->type]);
			f = copy;
		}
		for (i = 0; i < len; i++)
			js_typed_set(J, t, (size_t)(at + i), js_typed_get(J, f,
			    (size_t)i));
		return JS_UNDEF;
	}
	from = js_from_obj(js_to_obj(J, from));
	len = js_length(J, from);
	if (len + at > (double)js_typed_n(t))
		js_fail(J, P_RANGE_ERROR, "offset is out of bounds");
	for (i = 0; i < len; i++)
		js_typed_set(J, t, (size_t)(at + i), js_get(J, from,
		    js_num(i)));
	return JS_UNDEF;
}

FN(typed_slice)
{
	struct js_typed *t = typed_of(J, self), *r;
	double len = (double)js_typed_n(t), from = js_index_arg(J, ARG(0), len,
	    0), to = js_index_arg(J, ARG(1), len, len), i;

	if (J->callee->magic == 1) {			/* subarray */
		jsv args[3], c;

		to = to > from ? to - from : 0;
		args[0] = js_from_obj(t->buf);
		args[1] = js_num((double)t->at + from * type_size[t->type]);
		args[2] = js_num(to);
		c = js_get(J, self, NAME(constructor));
		if (js_is_obj(c)) {
			jsv s = js_get(J, c, SYM(species));

			if (js_is_obj(s))
				return js_construct(J, s, 3, args, s);
		}
		return js_from_obj(js_typed_new(J, t->type, t->buf, t->at +
		    (size_t)from * type_size[t->type], (size_t)to));
	}
	r = typed_like(J, t, to > from ? to - from : 0);
	if (r->type == t->type && to > from && js_typed_n(t) >= to)
		memmove(r->buf->p + r->at, t->buf->p + t->at + (size_t)from *
		    type_size[t->type], (size_t)(to - from) *
		    type_size[t->type]);
	else
		for (i = from; i < to && i < js_typed_n(t); i++)
			js_typed_set(J, r, (size_t)(i - from), js_typed_get(J,
			    t, (size_t)i));
	return js_from_obj(r);
}

FN(typed_fill)
{
	struct js_typed *t = typed_of(J, self);
	double len = (double)js_typed_n(t), from, to, i;
	jsv v = fit(J, t->type, ARG(0));

	from = js_index_arg(J, ARG(1), len, 0);
	to = js_index_arg(J, ARG(2), len, len);
	for (i = from; i < to && i < js_typed_n(t); i++)
		raw_set(J, t->buf->p + t->at + (size_t)i * type_size[t->type],
		    t->type, v);
	return self;
}

FN(typed_map)
{
	struct js_typed *t = typed_of(J, self), *r = NULL;
	size_t len = js_typed_n(t), i;
	struct js_arr *kept = js_arr_new(J, 0);
	bool map = J->callee->magic == 0;

	need_fn(J, ARG(0));
	if (map)
		r = typed_like(J, t, (double)len);
	for (i = 0; i < len; i++) {
		jsv v = i < js_typed_n(t) ? js_typed_get(J, t, i) : JS_UNDEF,
		    args[3], x;

		args[0] = v;
		args[1] = js_num((double)i);
		args[2] = self;
		x = js_call(J, a[0], ARG(1), 3, args);
		if (map)
			js_typed_set(J, r, i, x);
		else if (js_truth(J, x))
			js_push(J, kept, v);
	}
	if (!map) {
		r = typed_like(J, t, kept->n);
		for (i = 0; i < kept->n; i++)
			js_typed_set(J, r, i, kept->v[i]);
	}
	return js_from_obj(r);
}

FN(typed_sort)
{
	struct js_typed *t, *r;
	struct js_arr *x;
	size_t len, i;
	jsv f = ARG(0);

	if (f != JS_UNDEF)
		need_fn(J, f);
	t = r = typed_of(J, self);
	len = js_typed_n(t);
	if (J->callee->magic == 1)
		r = js_typed_new(J, t->type, js_buffer(J, len *
		    type_size[t->type]), 0, len);
	x = js_arr_new(J, (uint32_t)len);
	for (i = 0; i < len; i++)
		js_push(J, x, js_typed_get(J, t, i));
	js_sort(J, x, f == JS_UNDEF ? JS_HOLE : f);
	for (i = 0; i < len; i++)
		js_typed_set(J, r, i, x->v[i]);
	return js_from_obj(r);
}

FN(typed_reversed)
{
	struct js_typed *t = typed_of(J, self), *r;
	size_t len = js_typed_n(t), i;

	r = js_typed_new(J, t->type, js_buffer(J, len * type_size[t->type]), 0,
	    len);
	if (J->callee->magic == 0) {
		for (i = 0; i < len; i++)
			js_typed_set(J, r, i, js_typed_get(J, t, len - 1 -
			    i));
		return js_from_obj(r);
	}
	{						/* with */
		double at = js_to_int(J, ARG(0));
		jsv v = fit(J, t->type, ARG(1));

		at = at < 0 ? at + (double)len : at;
		if (at < 0 || at >= (double)js_typed_n(t))
			js_fail(J, P_RANGE_ERROR, "Invalid typed array "
			    "index");
		for (i = 0; i < len; i++)
			js_typed_set(J, r, i, i == (size_t)at ? v :
			    js_typed_get(J, t, i));
	}
	return js_from_obj(r);
}

FN(typed_from)
{
	jsv r, len, c = self;
	struct js_arr *list = js_arr_new(J, 0);
	uint32_t i;

	if (!js_is_obj(c) || !(js_obj(c)->c.flags & OBJ_BUILDS))
		js_type_error(J, "%s is not a constructor", js_say(J, c));
	if (J->callee->magic == 1) {			/* of */
		for (i = 0; i < (uint32_t)n; i++)
			js_push(J, list, a[i]);
	} else {
		jsv f = ARG(1), v = ARG(0), x;

		if (f != JS_UNDEF)
			need_fn(J, f);
		if (!js_is_none(js_get(J, v, SYM(iterator)))) {
			struct js_walk w;

			js_walk(J, &w, v);
			while (js_walk_next(J, &w, &x))
				js_push(J, list, x);
		} else {
			v = js_from_obj(js_to_obj(J, v));
			list = js_list(J, v);
		}
		for (i = 0; f != JS_UNDEF && i < list->n; i++) {
			jsv args[2] = { list->v[i], js_num(i) };

			x = js_call(J, f, ARG(2), 2, args);
			list->v[i] = x;
		}
	}
	len = js_num(list->n);
	r = js_construct(J, c, 1, &len, c);
	if (js_typed_n(typed_of(J, r)) < list->n)
		js_type_error(J, "Derived TypedArray constructor created an "
		    "array which was too small");
	for (i = 0; i < list->n; i++)
		js_put(J, r, js_num(i), list->v[i]);
	return r;
}

FN(view_new)
{
	struct js_typed *t;
	double at, len;
	struct js_bytes *b;

	(void)self;
	need_new(J, "DataView");
	if (!js_is(ARG(0), OBJ_BUFFER))
		js_type_error(J, "First argument to DataView constructor must "
		    "be an ArrayBuffer");
	b = js_ptr(a[0]);
	at = to_index(J, ARG(1));
	if (at > (double)b->n)
		js_fail(J, P_RANGE_ERROR, "Start offset %.0f is outside the "
		    "bounds of the buffer", at);
	len = ARG(2) == JS_UNDEF ? (double)b->n - at : to_index(J, a[2]);
	if (at + len > (double)b->n)
		js_fail(J, P_RANGE_ERROR, "Invalid DataView length %.0f",
		    len);
	t = js_obj_make(J, OBJ_VIEW, sizeof(*t), js_proto_for(J, J->target,
	    P_VIEW));
	t->buf = b;
	t->at = (size_t)at;
	t->n = (size_t)len;
	return js_from_obj(t);
}

static struct js_typed *
view_of(js *J, jsv self)
{
	if (!js_is(self, OBJ_VIEW))
		js_type_error(J, "Method called on incompatible receiver %s",
		    js_say(J, self));
	return js_ptr(self);
}

FN(view_about)
{
	struct js_typed *t = view_of(J, self);

	(void)n, (void)a;
	return J->callee->magic == 0 ? js_from_obj(t->buf) : js_num((double)
	    (J->callee->magic == 1 ? js_typed_n(t) : t->at));
}

FN(view_do)
{
	struct js_typed *t = view_of(J, self);
	bool set = J->callee->magic & 16;
	enum typed type = (enum typed)(J->callee->magic & 15);
	double at = to_index(J, ARG(0));
	size_t size = type_size[type], i;
	uint8_t b[8], *p;
	jsv v = JS_UNDEF;
	bool little = js_truth(J, ARG(set ? 2 : 1));

	if (set)
		v = fit(J, type, ARG(1));
	if (at + (double)size > (double)js_typed_n(t))
		js_fail(J, P_RANGE_ERROR, "Offset is outside the bounds of "
		    "the DataView");
	p = t->buf->p + t->at + (size_t)at;
	if (set) {
		raw_set(J, b, type, v);
		for (i = 0; i < size; i++)
			p[i] = b[little ? i : size - 1 - i];
		return JS_UNDEF;
	}
	for (i = 0; i < size; i++)
		b[i] = p[little ? i : size - 1 - i];
	return raw_get(J, b, type);
}

static void
lib_bytes(js *J)
{
	static const struct js_def buffer[] = {
		{ "byteLength", buffer_get, 0, DEF_GET, 0 },
		{ "detached", buffer_get, 0, DEF_GET, 1 },
		{ "resizable", buffer_get, 0, DEF_GET, 2 },
		{ "maxByteLength", buffer_get, 0, DEF_GET, 0 },
		{ "slice", buffer_slice, 2, 0, 0 },
		{ "transfer", buffer_transfer, 0, 0, 0 },
	}, on_buffer[] = {
		{ "isView", buffer_is_view, 1, 0, 0 },
	}, typed[] = {
		{ "buffer", typed_get, 0, DEF_GET, 0 },
		{ "byteLength", typed_get, 0, DEF_GET, 1 },
		{ "byteOffset", typed_get, 0, DEF_GET, 2 },
		{ "length", typed_get, 0, DEF_GET, 3 },
		{ "@@toStringTag", typed_get, 0, DEF_GET, 4 },
		{ "set", typed_put, 1, 0, 0 },
		{ "slice", typed_slice, 2, 0, 0 },
		{ "subarray", typed_slice, 2, 0, 1 },
		{ "fill", typed_fill, 1, 0, 0 },
		{ "map", typed_map, 1, 0, 0 },
		{ "filter", typed_map, 1, 0, 1 },
		{ "sort", typed_sort, 1, 0, 0 },
		{ "toSorted", typed_sort, 1, 0, 1 },
		{ "toReversed", typed_reversed, 0, 0, 0 },
		{ "with", typed_reversed, 2, 0, 1 },
	}, on_typed[] = {
		{ "from", typed_from, 1, 0, 0 },
		{ "of", typed_from, 0, 0, 1 },
	}, view[] = {
		{ "buffer", view_about, 0, DEF_GET, 0 },
		{ "byteLength", view_about, 0, DEF_GET, 1 },
		{ "byteOffset", view_about, 0, DEF_GET, 2 },
	};
	/* These do the same as those of arrays. */
	static const char *const same[] = { "at", "copyWithin", "entries",
	    "every", "find", "findIndex", "findLast", "findLastIndex",
	    "forEach", "includes", "indexOf", "join", "keys", "lastIndexOf",
	    "reduce", "reduceRight", "reverse", "some", "toLocaleString",
	    "toString", "values" };
	static const char *const views[] = { "Int8", "Uint8", NULL, "Int16",
	    "Uint16", "Int32", "Uint32", "Float32", "Float64", "BigInt64",
	    "BigUint64" };
	struct js_fn *c, *up;
	struct js_obj *p = J->protos[P_TYPED];
	jsv array = js_from_obj(J->protos[P_ARRAY]);
	int i;

	c = js_ctor(J, "ArrayBuffer", buffer_new, 1, P_BUFFER);
	js_species(J, c);
	js_defs(J, (struct js_obj *)c, on_buffer, 1);
	js_defs(J, J->protos[P_BUFFER], buffer, COUNT(buffer));
	tag(J, P_BUFFER, "ArrayBuffer");

	up = js_fn_new(J, typed_none, "TypedArray", 0);
	up->c.flags |= OBJ_BUILDS;
	js_species(J, up);
	js_defs(J, (struct js_obj *)up, on_typed, COUNT(on_typed));
	js_def(J, (struct js_obj *)up, NAME(prototype), js_from_obj(p), 0);
	js_def(J, p, NAME(constructor), js_from_obj(up), PW | PC);
	js_defs(J, p, typed, COUNT(typed));
	for (i = 0; i < COUNT(same); i++)
		js_def(J, p, js_text_key(J, same[i]), js_get_text(J, array,
		    same[i]), PW | PC);
	js_def(J, p, SYM(iterator), js_get_text(J, array, "values"), PW | PC);
	for (i = 0; i < COUNT(type_names); i++) {
		enum proto q = (enum proto)(P_TYPED_FIRST + i);

		c = js_ctor(J, type_names[i], typed_new, 3, q);
		c->magic = (uint8_t)i;
		js_set_proto(J, (struct js_obj *)c, (struct js_obj *)up);
		js_def(J, (struct js_obj *)c, js_text_key(J,
		    "BYTES_PER_ELEMENT"), js_num(type_size[i]), 0);
		js_def(J, J->protos[q], js_text_key(J, "BYTES_PER_ELEMENT"),
		    js_num(type_size[i]), 0);
	}
	js_ctor(J, "DataView", view_new, 1, P_VIEW);
	js_defs(J, J->protos[P_VIEW], view, COUNT(view));
	for (i = 0; i < COUNT(views) * 2; i++) {
		char name[30];
		struct js_def d = { name, view_do, i & 1 ? 2 : 1, 0, (uint8_t)(
		    i / 2 | (i & 1) << 4) };

		if (views[i / 2] == NULL)
			continue;
		snprintf(name, sizeof(name), "%s%s", i & 1 ? "set" : "get",
		    views[i / 2]);
		js_defs(J, J->protos[P_VIEW], &d, 1);
	}
	tag(J, P_VIEW, "DataView");
}

/* ---- Proxies ---- */

static struct js_proxy *
proxy_make(js *J, jsv target, jsv handler)
{
	struct js_proxy *p;

	if (!js_is_obj(target) || !js_is_obj(handler))
		js_type_error(J, "Cannot create proxy with a non-object as "
		    "target or handler");
	/* Nobody sees that one. It's there so that no other object has the same
	 * shape: what's known about those isn't true for a proxy. */
	p = js_obj_make(J, OBJ_PROXY, sizeof(*p), J->protos[P_PROXY]);
	p->c.flags |= OBJ_ODD | (js_obj(target)->c.flags & (OBJ_CALLS |
	    OBJ_BUILDS));
	p->target = target;
	p->handler = handler;
	return p;
}

FN(proxy_new)
{
	(void)self;
	need_new(J, "Proxy");
	return js_from_obj(proxy_make(J, ARG(0), ARG(1)));
}

FN(proxy_revoke)
{
	struct js_proxy *p;

	(void)self, (void)n, (void)a;
	if (J->callee->data != JS_NULL) {
		p = js_ptr(J->callee->data);
		p->target = p->handler = JS_NULL;
		J->callee->data = JS_NULL;
	}
	return JS_UNDEF;
}

FN(proxy_revocable)
{
	struct js_proxy *p = proxy_make(J, ARG(0), ARG(1));
	struct js_obj *o = js_obj_new(J, P_OBJECT);

	(void)self;
	js_def(J, o, NAME(proxy), js_from_obj(p), PW | PE | PC);
	js_def(J, o, NAME(revoke), js_from_obj(js_fn_data(J, proxy_revoke, 0,
	    js_from_obj(p))), PW | PE | PC);
	return js_from_obj(o);
}

/* ---- JSON ---- */

struct json {
	js *J;
	struct buf b;
	jsv replacer;
	struct js_arr *only;		/* the names to write, or NULL */
	char gap[64];
	size_t ngap;
	struct js_obj *in[2000];	/* what we're in */
	int depth;
};

static void
quote(struct json *w, jsv v)
{
	const struct js_str *s = js_flat(w->J, v);
	struct buf *b = &w->b;
	uint32_t i;

	buf_char(b, '"');
	i = 0;
	if (!s->c.more) {	/* What needs no change, all at once */
		while (i < s->c.len && s->p8[i] >= 32 && s->p8[i] < 128 &&
		    s->p8[i] != '"' && s->p8[i] != '\\')
			i++;
		buf_add(b, s->p8, i);
	}
	for (; i < s->c.len; i++) {
		uint32_t c = js_unit_at(s, i), d;

		if (c == '"' || c == '\\') {
			buf_char(b, '\\');
			buf_char(b, (char)c);
		} else if (c < 32) {
			if (c >= 8 && c <= 13 && c != 11) {
				buf_char(b, '\\');
				buf_char(b, "btn_fr"[c - 8]);
			} else
				buf_printf(b, "\\u%04x", c);
		} else if (c < 128)
			buf_char(b, (char)c);
		else if ((c & 0xf800) == 0xd800) {
			d = i + 1 < s->c.len ? js_unit_at(s, i + 1) : 0;
			if (c < 0xdc00 && (d & 0xfc00) == 0xdc00) {
				buf_utf8(b, 0x10000 + ((c & 0x3ff) << 10) + (d
				    & 0x3ff));
				i++;
			} else
				buf_printf(b, "\\u%04x", c);
		} else
			buf_utf8(b, c);
	}
	buf_char(b, '"');
}

static void
new_line(struct json *w)
{
	int i;

	if (w->ngap == 0)
		return;
	buf_char(&w->b, '\n');
	for (i = 0; i < w->depth; i++)
		buf_add(&w->b, w->gap, w->ngap);
}

/* False if there's nothing to write for it */
static bool
write_json(struct json *w, jsv holder, jsv key, jsv v)
{
	js *J = w->J;
	struct js_obj *o;
	int i;
	bool some = false;

	if (js_is_obj(v) || js_is_big(v)) {
		jsv f = js_get(J, v, NAME(toJSON));

		if (js_calls(f)) {
			jsv k = js_key_str(J, key);

			v = js_call(J, f, v, 1, &k);
		}
	}
	if (w->replacer != JS_UNDEF) {
		jsv args[2] = { js_key_str(J, key), v };

		if (holder == JS_HOLE) {
			struct js_obj *h = js_obj_new(J, P_OBJECT);

			js_add(J, h, key, v, PW | PE | PC);
			holder = js_from_obj(h);
		}
		v = js_call(J, w->replacer, holder, 2, args);
	}
	if (js_is(v, OBJ_NUM))
		v = js_num(js_to_num(J, v));
	else if (js_is(v, OBJ_STR))
		v = js_to_str(J, v);
	else if (js_is(v, OBJ_BOOL) || js_is(v, OBJ_BIG))
		v = ((struct js_wrap *)js_ptr(v))->v;
	if (js_is_str(v)) {
		quote(w, v);
		return true;
	}
	if (js_is_num(v)) {
		char text[40];

		buf_str(&w->b, isfinite(js_double(v)) ? js_num_text(
		    js_double(v), text) : "null");
		return true;
	}
	if (js_is_big(v))
		js_type_error(J, "Do not know how to serialize a BigInt");
	if (v == JS_NULL || js_is_bool(v)) {
		buf_str(&w->b, v == JS_NULL ? "null" : v == JS_TRUE ? "true" :
		    "false");
		return true;
	}
	if (!js_is_obj(v) || js_calls(v))
		return false;
	o = js_obj(v);
	for (i = 0; i < w->depth; i++)
		if (w->in[i] == o)
			js_type_error(J, "Converting circular structure to "
			    "JSON");
	if (w->depth == COUNT(w->in))
		js_fail(J, P_RANGE_ERROR, "Maximum call stack size exceeded");
	js_tick(J);
	js_deep(J);
	w->in[w->depth++] = o;
	if (js_is_array(J, v)) {
		double len = js_length(J, v), k;

		buf_char(&w->b, '[');
		for (k = 0; k < len; k++) {
			if (k > 0)
				buf_char(&w->b, ',');
			new_line(w);
			if (!write_json(w, v, js_num(k), js_get(J, v, js_num(
			    k))))
				buf_str(&w->b, "null");
			some = true;
		}
	} else {
		/* Most are plain, and stay as they are while it's written. */
		struct js_shape *s = w->only == NULL && js_class(o) ==
		    OBJ_PLAIN && !(o->c.flags & (OBJ_NUMBERED | OBJ_ODD)) &&
		    !o->shape->c.more ? o->shape : NULL;
		struct js_arr *keys = s != NULL ? NULL : w->only != NULL ?
		    w->only : js_keys(J, o);
		uint32_t k;

		buf_char(&w->b, '{');
		for (k = 0; k < (s != NULL ? s->n : keys->n); k++) {
			struct js_desc d;
			size_t was = w->b.n;
			jsv x, name = s != NULL ? s->t->p[k].key : keys->v[k];

			if (js_is_sym(name) || name == JS_HOLE)
				continue;
			if (s != NULL && o->shape == s) {
				if (!(s->t->p[k].flags & PE))
					continue;
				x = s->t->p[k].flags & PG ? js_get(J, v, name) :
				    o->slot[k];
			} else {
				if (w->only == NULL && (!js_own(J, o, name, &d)
				    || !(d.flags & PE)))
					continue;
				x = js_get(J, v, name);
			}
			if (some)
				buf_char(&w->b, ',');
			new_line(w);
			quote(w, js_key_str(J, name));
			buf_str(&w->b, w->ngap > 0 ? ": " : ":");
			if (!write_json(w, v, name, x)) {
				w->b.n = was;
				w->b.p[was] = '\0';
			} else
				some = true;
		}
	}
	w->depth--;
	if (some)
		new_line(w);
	buf_char(&w->b, js_is_array(J, v) ? ']' : '}');
	return true;
}

jsv
js_json(js *J, jsv v, jsv replacer, jsv space)
{
	struct json *w = js_bytes(J, sizeof(*w));
	struct js_trap t;
	jsv r;
	bool some;

	memset(w, 0, sizeof(*w));
	w->J = J;
	w->replacer = JS_UNDEF;
	if (js_calls(replacer))
		w->replacer = replacer;
	else if (js_is_array(J, replacer)) {
		struct js_map *seen = js_map_new(J, OBJ_SET, P_SET);
		double len = js_length(J, replacer), i;

		w->only = js_arr_new(J, 0);
		for (i = 0; i < len; i++) {
			jsv k = js_get(J, replacer, js_num(i));

			if (!js_is_str(k) && !js_is_num(k) && !js_is(k,
			    OBJ_STR) && !js_is(k, OBJ_NUM))
				continue;
			k = js_key(J, js_to_str(J, k));
			if (js_map_find(J, seen, k) == NULL) {
				js_map_set(J, seen, k, JS_UNDEF);
				js_push(J, w->only, k);
			}
		}
	}
	if (js_is(space, OBJ_NUM))
		space = js_num(js_to_num(J, space));
	else if (js_is(space, OBJ_STR))
		space = js_to_str(J, space);
	if (js_is_num(space)) {
		double d = fmin(10, js_to_int(J, space));

		w->ngap = d > 0 ? (size_t)d : 0;
		memset(w->gap, ' ', sizeof(w->gap));
	} else if (js_is_str(space)) {
		const char *s = js_utf8(J, js_part(J, space, 0, js_len(space) <
		    10 ? js_len(space) : 10), &w->ngap);

		memcpy(w->gap, s, w->ngap);
	}
	{
		struct js_arr *only = w->only;

		if (JS_CATCH(J, t)) {
			js_caught(J, &t);
			buf_free(&w->b);
			js_throw(J, J->error);
		}
		some = write_json(w, JS_HOLE, NAME(empty), v);
		js_caught(J, &t);
		(void)*(struct js_arr *volatile *)&only;
	}
	if (!some) {
		buf_free(&w->b);
		return JS_UNDEF;
	}
	r = js_text_buf(J, &w->b);
	return r;
}

FN(json_stringify)
{
	(void)self;
	return js_json(J, ARG(0), ARG(1), ARG(2));
}

struct reader { js *J; const struct js_str *s; jsv text; uint32_t i, n; };

_Noreturn static void
json_bad(struct reader *r)
{
	js *J = r->J;
	uint32_t from, to;

	if (r->i >= r->n)
		js_fail(J, P_SYNTAX_ERROR, "Unexpected end of JSON input");
	from = r->i > 10 ? r->i - 10 : 0;
	to = r->i + 10 < r->n ? r->i + 10 : r->n;
	js_fail(J, P_SYNTAX_ERROR, "Unexpected token '%s', %s\"%s\"%s is not "
	    "valid JSON", js_utf8(J, js_unit(J, js_unit_at(r->s, r->i)), NULL),
	    from > 0 ? "..." : "", js_utf8(J, js_part(J, r->text, from, to),
	    NULL), to < r->n ? "..." : "");
}

static int
json_next(struct reader *r)
{
	while (r->i < r->n) {
		unsigned c = js_unit_at(r->s, r->i);

		if (c != ' ' && c != '\n' && c != '\t' && c != '\r')
			return (int)c;
		r->i++;
	}
	return -1;
}

static jsv
json_text(struct reader *r)
{
	js *J = r->J;
	uint32_t from = ++r->i, k = 0;
	uint16_t *p;

	while (r->i < r->n) {
		unsigned c = js_unit_at(r->s, r->i);

		if (c == '"')
			return js_part(J, r->text, from, r->i++);
		if (c < 32)
			json_bad(r);
		if (c == '\\')
			break;
		r->i++;
	}
	/* With something to translate: how long can it be? */
	{
		uint32_t to = r->i;

		while (to < r->n && js_unit_at(r->s, to) != '"')
			to += js_unit_at(r->s, to) == '\\' ? 2 : 1;
		p = js_bytes(J, (size_t)(to - from + 2) * 2);
	}
	for (r->i = from; r->i < r->n; r->i++) {
		unsigned c = js_unit_at(r->s, r->i);

		if (c == '"') {
			r->i++;
			return js_units(J, p, k);
		}
		if (c < 32)
			json_bad(r);
		if (c == '\\') {
			const char *q;

			if (++r->i >= r->n)
				break;
			c = js_unit_at(r->s, r->i);
			if (c == 'u') {
				int i, d;

				for (c = 0, i = 0; i < 4; i++) {
					if (++r->i >= r->n || js_unit_at(r->s,
					    r->i) > 127 || (d = hex_digit(
					    (int)js_unit_at(r->s, r->i))) < 0)
						json_bad(r);
					c = c * 16 + (unsigned)d;
				}
			} else if (c != 0 && c < 128 && (q = strchr(
			    "\"\\/bfnrt", (int)c)) != NULL)
				c = (unsigned)"\"\\/\b\f\n\r\t"[q -
				    "\"\\/bfnrt"];
			else
				json_bad(r);
		}
		p[k++] = (uint16_t)c;
	}
	r->i = r->n;
	json_bad(r);
}

static jsv
json_value(struct reader *r)
{
	js *J = r->J;
	int c = json_next(r);
	uint32_t from = r->i;
	static const struct { const char *word; jsv v; } words[] = {
		{ "true", JS_TRUE }, { "false", JS_FALSE }, { "null", JS_NULL }
	};
	int i;

	js_tick(J);
	if (c == '"')
		return json_text(r);
	if (c == '{') {
		struct js_obj *o = js_obj_new(J, P_OBJECT);

		js_deep(J);
		r->i++;
		if (json_next(r) == '}') {
			r->i++;
			return js_from_obj(o);
		}
		for (;;) {
			jsv k, v;

			if (json_next(r) != '"')
				json_bad(r);
			k = js_key(J, json_text(r));
			if (json_next(r) != ':')
				json_bad(r);
			r->i++;
			v = json_value(r);
			js_have(J, o, k, v);
			c = json_next(r);
			if (c != ',' && c != '}')
				json_bad(r);
			r->i++;
			if (c == '}')
				return js_from_obj(o);
		}
	}
	if (c == '[') {
		struct js_arr *x = js_arr_new(J, 0);

		js_deep(J);
		r->i++;
		if (json_next(r) == ']') {
			r->i++;
			return js_from_obj(x);
		}
		for (;;) {
			js_push(J, x, json_value(r));
			c = json_next(r);
			if (c != ',' && c != ']')
				json_bad(r);
			r->i++;
			if (c == ']')
				return js_from_obj(x);
		}
	}
#define DIGIT() (r->i < r->n && js_unit_at(r->s, r->i) >= '0' && js_unit_at( \
	r->s, r->i) <= '9')
	if (c == '-' || (c >= '0' && c <= '9')) {
		if (c == '-')
			r->i++;
		if (!DIGIT())
			json_bad(r);
		if (js_unit_at(r->s, r->i) == '0')
			r->i++;
		else
			while (DIGIT())
				r->i++;
		if (r->i < r->n && js_unit_at(r->s, r->i) == '.') {
			r->i++;
			if (!DIGIT())
				json_bad(r);
			while (DIGIT())
				r->i++;
		}
		if (r->i < r->n && (js_unit_at(r->s, r->i) | 32) == 'e') {
			r->i++;
			if (r->i < r->n && (js_unit_at(r->s, r->i) == '-' ||
			    js_unit_at(r->s, r->i) == '+'))
				r->i++;
			if (!DIGIT())
				json_bad(r);
			while (DIGIT())
				r->i++;
		}
		if (r->i - from < 60) {
			char few[64];
			uint32_t k;

			for (k = from; k < r->i; k++)
				few[k - from] = (char)js_unit_at(r->s, k);
			few[k - from] = '\0';
			return js_num(js_strtod(few, NULL));
		}
		return js_num(js_text_num(J, js_part(J, r->text, from, r->i)));
	}
	for (i = 0; i < 3; i++)
		if (c == words[i].word[0]) {
			const char *q;

			for (q = words[i].word; *q != '\0'; q++, r->i++)
				if (r->i >= r->n || js_unit_at(r->s, r->i) !=
				    (unsigned)*q)
					json_bad(r);
			return words[i].v;
		}
	json_bad(r);
}

jsv
js_json_parse(js *J, jsv text)
{
	struct reader r = { .J = J, .text = text };
	jsv v;

	r.s = js_flat(J, text);
	r.n = r.s->c.len;
	v = json_value(&r);
	if (json_next(&r) >= 0)
		json_bad(&r);
	return v;
}

static jsv
revive(js *J, jsv holder, jsv key, jsv f)
{
	jsv v = js_get(J, holder, key), args[2];

	js_deep(J);
	if (js_is_obj(v)) {
		struct js_obj *o = js_obj(v);
		struct js_arr *keys = js_is_array(J, v) ? NULL : js_keys(J, o);
		double len = keys != NULL ? keys->n : js_length(J, v), i;

		for (i = 0; i < len; i++) {
			jsv k = keys != NULL ? keys->v[(uint32_t)i] : js_num(
			    i), x;
			struct js_desc d;

			if (js_is_sym(k) || (keys != NULL && (!js_own(J, o, k,
			    &d) || !(d.flags & PE))))
				continue;
			x = revive(J, v, k, f);
			if (x == JS_UNDEF)
				js_delete(J, o, k);
			else {
				d = (struct js_desc){ .value = x, .flags = PW |
				    PE | PC, .has = HAS_VALUE | PW | PE | PC };
				js_define(J, o, k, &d, false);
			}
		}
	}
	args[0] = js_key_str(J, key);
	args[1] = v;
	return js_call(J, f, holder, 2, args);
}

FN(json_parse)
{
	jsv v = js_json_parse(J, js_to_str(J, ARG(0)));
	struct js_obj *o;

	(void)self;
	if (!js_calls(ARG(1)))
		return v;
	o = js_obj_new(J, P_OBJECT);
	js_add(J, o, NAME(empty), v, PW | PE | PC);
	return revive(J, js_from_obj(o), NAME(empty), a[1]);
}

/* ---- What iterators can do ---- */

enum { IT_MAP, IT_FILTER, IT_TAKE, IT_DROP, IT_FLAT, IT_WRAP };
enum { H_ITER, H_NEXT, H_FN, H_INNER, H_INNER_NEXT, H_COUNT };

static jsv
iter_obj(js *J, jsv self)
{
	if (!js_is_obj(self))
		js_type_error(J, "Iterator.prototype.%s called on non-object",
		    js_utf8(J, js_key_str(J, J->callee->name), NULL));
	return self;
}

static jsv
helper(js *J, jsv iter, jsv f, double left, int kind)
{
	struct js_iter *it = js_iter_make(J, kind == IT_WRAP ? P_WRAP_ITER :
	    P_ITER_HELPER, JS_UNDEF, kind);
	struct js_values *v = js_cell(J, CELL_VALUES, sizeof(*v) + sizeof(jsv)
	    * (H_COUNT + 1));
	int i;

	v->c.len = H_COUNT + 1;
	for (i = 0; i <= H_COUNT; i++)
		v->v[i] = JS_UNDEF;
	it->extra = js_of(JT_CELL, v);
	v->v[H_ITER] = iter;
	v->v[H_FN] = f;
	v->v[H_COUNT] = js_num(left);
	v->v[H_NEXT] = js_get(J, iter, NAME(next));
	return js_from_obj(it);
}

FN(iter_helper)
{
	int kind = J->callee->magic;

	iter_obj(J, self);
	if (kind == IT_TAKE || kind == IT_DROP) {
		double d = js_to_num(J, ARG(0));

		if (d != d || trunc(d) < 0)
			js_fail(J, P_RANGE_ERROR, "%s must be positive",
			    js_say(J, ARG(0)));
		return helper(J, self, JS_UNDEF, trunc(d), kind);
	}
	need_fn(J, ARG(0));
	return helper(J, self, a[0], 0, kind);
}

/* Something went wrong while v->iter was asked: it's closed. */
static jsv
call_or_close(js *J, jsv *iter, jsv next, jsv f, int n, jsv *a)
{
	struct js_trap t;
	jsv r;

	if (JS_CATCH(J, t)) {
		jsv e = J->error;

		js_caught(J, &t);
		js_shut(J, iter, next, true);
		js_throw(J, e);
	}
	r = js_call(J, f, JS_UNDEF, n, a);
	js_caught(J, &t);
	return r;
}

static jsv helper_go(js *J, struct js_iter *it, struct js_values *h);

FN(helper_next)
{
	struct js_iter *it;
	struct js_values *h;
	jsv v;

	(void)n, (void)a;
	if (!js_is(self, OBJ_ITER) || (((struct js_iter *)js_ptr(self))->what
	    != P_ITER_HELPER && ((struct js_iter *)js_ptr(self))->what !=
	    P_WRAP_ITER))
		js_type_error(J, "next method called on incompatible receiver "
		    "%s", js_say(J, self));
	it = js_ptr(self);
	h = js_ptr(it->extra);
	if (it->kind == IT_WRAP)
		return js_call(J, h->v[H_NEXT], h->v[H_ITER], 0, NULL);
	if (it->busy)
		js_type_error(J, "Generator is already running");
	{
		struct js_trap t;

		it->busy = true;
		if (JS_CATCH(J, t)) {
			js_caught(J, &t);
			it->busy = false;
			h->v[H_ITER] = JS_UNDEF;
			js_throw(J, J->error);
		}
		v = helper_go(J, it, h);
		js_caught(J, &t);
		it->busy = false;
		return v;
	}
}

/* Until there's something to give */
static jsv
helper_go(js *J, struct js_iter *it, struct js_values *h)
{
	jsv v, args[2];

	for (;;) {
		double left = js_double(h->v[H_COUNT]);

		js_tick(J);
		if (h->v[H_INNER] != JS_UNDEF) {
			if (js_step(J, &h->v[H_INNER], &h->v[H_INNER_NEXT],
			    &v))
				return js_result(J, v, false);
			continue;
		}
		if (it->kind == IT_TAKE) {
			if (left <= 0) {
				js_shut(J, &h->v[H_ITER], h->v[H_NEXT],
				    false);
				return js_result(J, JS_UNDEF, true);
			}
			h->v[H_COUNT] = js_num(left - 1);
		}
		if (!js_step(J, &h->v[H_ITER], &h->v[H_NEXT], &v))
			return js_result(J, JS_UNDEF, true);
		args[0] = v;
		args[1] = js_num(it->at++);
		switch (it->kind) {
		case IT_DROP:
			if (left > 0) {
				h->v[H_COUNT] = js_num(left - 1);
				continue;
			}
			/* FALLTHROUGH */
		case IT_TAKE:
			return js_result(J, v, false);
		case IT_MAP:
			return js_result(J, call_or_close(J, &h->v[H_ITER],
			    h->v[H_NEXT], h->v[H_FN], 2, args), false);
		case IT_FILTER:
			if (js_truth(J, call_or_close(J, &h->v[H_ITER],
			    h->v[H_NEXT], h->v[H_FN], 2, args)))
				return js_result(J, v, false);
			continue;
		default: {
			struct js_walk w;

			v = call_or_close(J, &h->v[H_ITER], h->v[H_NEXT],
			    h->v[H_FN], 2, args);
			if (!js_is_obj(v)) {
				js_shut(J, &h->v[H_ITER], h->v[H_NEXT], true);
				js_type_error(J, "%s is not an object",
				    js_say(J, v));
			}
			js_walk(J, &w, v);
			h->v[H_INNER] = w.iter;
			h->v[H_INNER_NEXT] = w.next;
		}
		}
	}
}

FN(helper_return)
{
	struct js_iter *it;
	struct js_values *h;

	(void)n, (void)a;
	if (!js_is(self, OBJ_ITER))
		js_type_error(J, "return method called on incompatible "
		    "receiver %s", js_say(J, self));
	it = js_ptr(self);
	h = js_ptr(it->extra);
	if (it->kind == IT_WRAP) {
		jsv f = js_get(J, h->v[H_ITER], J->names[N_return_]);

		return js_is_none(f) ? js_result(J, JS_UNDEF, true) :
		    js_call(J, f, h->v[H_ITER], 0, NULL);
	}
	if (it->busy)
		js_type_error(J, "Generator is already running");
	if (h->v[H_ITER] == JS_UNDEF)
		return js_result(J, JS_UNDEF, true);
	it->busy = true;
	if (h->v[H_INNER] != JS_UNDEF)
		js_shut(J, &h->v[H_INNER], h->v[H_INNER_NEXT], false);
	js_shut(J, &h->v[H_ITER], h->v[H_NEXT], false);
	it->busy = false;
	return js_result(J, JS_UNDEF, true);
}

enum { DO_ARRAY, DO_EACH, DO_SOME, DO_EVERY, DO_FIND, DO_REDUCE };

FN(iter_do)
{
	int what = J->callee->magic;
	struct js_arr *all = js_arr_new(J, 0);
	jsv it = iter_obj(J, self), next, v, sum = ARG(1);
	bool have = n > 1;
	double i = 0;

	if (what != DO_ARRAY)
		need_fn(J, ARG(0));
	next = js_get(J, it, NAME(next));
	while (js_step(J, &it, &next, &v)) {
		jsv args[3];

		js_tick(J);
		if (what == DO_ARRAY) {
			js_push(J, all, v);
			continue;
		}
		if (what == DO_REDUCE) {
			if (!have) {
				sum = v;
				have = true;
				i++;
				continue;
			}
			args[0] = sum;
			args[1] = v;
			args[2] = js_num(i++);
			sum = call_or_close(J, &it, next, a[0], 3, args);
			continue;
		}
		args[0] = v;
		args[1] = js_num(i++);
		sum = call_or_close(J, &it, next, a[0], 2, args);
		if (what != DO_EACH && js_truth(J, sum) == (what != DO_EVERY))
		{
			js_shut(J, &it, next, false);
			return what == DO_FIND ? v : js_bool(what == DO_SOME);
		}
	}
	if (what == DO_REDUCE && !have)
		js_type_error(J, "Reduce of a done iterator with no initial "
		    "value");
	return what == DO_ARRAY ? js_from_obj(all) : what == DO_REDUCE ? sum :
	    what == DO_SOME ? JS_FALSE : what == DO_EVERY ? JS_TRUE :
	    JS_UNDEF;
}

FN(iterator_new)
{
	(void)self, (void)n, (void)a;
	if (J->target == JS_UNDEF || J->target == js_from_obj(J->callee))
		js_type_error(J, "Abstract class Iterator not directly "
		    "constructable");
	return js_from_obj(js_obj_make(J, OBJ_PLAIN, sizeof(struct js_obj),
	    js_proto_for(J, J->target, P_ITERATOR)));
}

FN(iterator_from)
{
	jsv v = ARG(0), f, it = v;
	struct js_obj *o;

	(void)self;
	if (!js_is_obj(v) && !js_is_str(v))
		js_type_error(J, "%s is not an object", js_say(J, v));
	f = js_get(J, v, SYM(iterator));
	if (!js_is_none(f)) {
		it = js_call(J, f, v, 0, NULL);
		if (!js_is_obj(it))
			js_type_error(J, "%s is not an object", js_say(J,
			    it));
	}
	for (o = js_proto(J, js_obj(it)); o != NULL; o = js_proto(J, o))
		if (o == J->protos[P_ITERATOR])
			return it;
	return helper(J, it, JS_UNDEF, 0, IT_WRAP);
}

/* Its toStringTag is an accessor for the sake of old pages. */
FN(iterator_tag)
{
	(void)self, (void)n, (void)a;
	return J->callee->magic ? JS_UNDEF : js_text(J, "Iterator");
}

static void
lib_iterators(js *J)
{
	static const struct js_def on_proto[] = {
		{ "map", iter_helper, 1, 0, IT_MAP },
		{ "filter", iter_helper, 1, 0, IT_FILTER },
		{ "take", iter_helper, 1, 0, IT_TAKE },
		{ "drop", iter_helper, 1, 0, IT_DROP },
		{ "flatMap", iter_helper, 1, 0, IT_FLAT },
		{ "toArray", iter_do, 0, 0, DO_ARRAY },
		{ "forEach", iter_do, 1, 0, DO_EACH },
		{ "some", iter_do, 1, 0, DO_SOME },
		{ "every", iter_do, 1, 0, DO_EVERY },
		{ "find", iter_do, 1, 0, DO_FIND },
		{ "reduce", iter_do, 1, 0, DO_REDUCE },
		{ "@@toStringTag", iterator_tag, 0, DEF_GET, 0 },
	}, on_ctor[] = {
		{ "from", iterator_from, 1, 0, 0 },
	}, helpers[] = {
		{ "next", helper_next, 0, 0, 0 },
		{ "return", helper_return, 0, 0, 0 },
	};
	struct js_fn *c = js_ctor(J, "Iterator", iterator_new, 0, P_ITERATOR);

	js_defs(J, (struct js_obj *)c, on_ctor, 1);
	js_defs(J, J->protos[P_ITERATOR], on_proto, COUNT(on_proto));
	js_defs(J, J->protos[P_ITER_HELPER], helpers, 2);
	js_defs(J, J->protos[P_WRAP_ITER], helpers, 2);
	tag(J, P_ITER_HELPER, "Iterator Helper");
}

void
js_lib_more(js *J)
{
	static const struct js_def json[] = {
		{ "parse", json_parse, 2, 0, 0 },
		{ "stringify", json_stringify, 3, 0, 0 },
	}, on_proxy[] = {
		{ "revocable", proxy_revocable, 2, 0, 0 },
	};
	struct js_obj *o = js_obj_new(J, P_OBJECT);
	struct js_fn *f;

	lib_maps(J);
	lib_bytes(J);
	lib_iterators(J);
	js_defs(J, o, json, 2);
	js_def(J, o, SYM(toStringTag), js_text(J, "JSON"), PC);
	js_def(J, J->global, js_text_key(J, "JSON"), js_from_obj(o), PW | PC);
	f = js_fn_new(J, proxy_new, "Proxy", 2);
	f->c.flags |= OBJ_BUILDS;
	js_defs(J, (struct js_obj *)f, on_proxy, 1);
	js_def(J, J->global, js_text_key(J, "Proxy"), js_from_obj(f), PW |
	    PC);
}
