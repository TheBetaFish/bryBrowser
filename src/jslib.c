/* SPDX-License-Identifier: 0BSD */
/* What scripts find ready: objects, functions, arrays, symbols, errors */
#include <stdio.h>
#include <stdlib.h>

#include "jsint.h"

/* ---- Setting it up ---- */

static jsv
def_key(js *J, const char *name)
{
	static const char *const syms[] = {
#define N(x) #x,
		JS_SYMBOLS(N)
#undef N
	};
	int i;

	if (name[0] == '@')
		for (i = 0; i < S_COUNT; i++)
			if (strcmp(syms[i], name + 2) == 0)
				return J->syms[i];
	return js_key(J, js_text(J, name));
}

void
js_defs(js *J, struct js_obj *o, const struct js_def *d, int n)
{
	int i;

	for (i = 0; i < n; i++) {
		jsv key = def_key(J, d[i].name);
		struct js_fn *f;
		char name[80];

		if (d[i].name[0] == '@')
			snprintf(name, sizeof(name), "%s[Symbol.%s]",
			    d[i].flags & DEF_GET ? "get " : "", d[i].name + 2);
		else
			snprintf(name, sizeof(name), "%s%s", d[i].flags &
			    DEF_GET ? "get " : d[i].flags & DEF_SET ? "set " :
			    "", d[i].name);
		f = js_fn_new(J, d[i].f, name, d[i].args);
		f->magic = d[i].magic;
		if (d[i].flags & (DEF_GET | DEF_SET)) {
			jsv v = js_from_obj(f);
			struct js_desc e = { .value = JS_UNDEF, .get =
			    d[i].flags & DEF_GET ? v : JS_UNDEF, .set =
			    d[i].flags & DEF_SET ? v : JS_UNDEF, .flags =
			    PC, .has = PC | (d[i].flags & DEF_GET ? HAS_GET :
			    HAS_SET) };

			js_define(J, o, key, &e, true);
		} else
			js_add(J, o, key, js_from_obj(f), PW | PC);
	}
}

struct js_fn *
js_ctor(js *J, const char *name, js_native f, int args, enum proto p)
{
	struct js_fn *c = js_fn_new(J, f, name, args);

	c->c.flags |= OBJ_BUILDS;
	js_fn_ready(J, c);
	js_add(J, (struct js_obj *)c, NAME(prototype), js_from_obj(
	    J->protos[p]), 0);
	js_def(J, J->protos[p], NAME(constructor), js_from_obj(c), PW | PC);
	js_def(J, J->global, js_text(J, name) | 0 ? js_key(J, js_text(J,
	    name)) : JS_UNDEF, js_from_obj(c), PW | PC);
	return c;
}

static void
tag(js *J, enum proto p, const char *name)
{
	js_def(J, J->protos[p], SYM(toStringTag), js_text(J, name), PC);
}

#define FN(name) static jsv name(js *J, jsv self, int n, jsv *a)
#define UNUSED (void)self, (void)n, (void)a

/* An array, or something like one, as an array */
struct js_arr *
js_list(js *J, jsv v)
{
	struct js_arr *r;
	double len, i;

	if (!js_is_obj(v))
		js_type_error(J, "CreateListFromArrayLike called on "
		    "non-object");
	len = js_length(J, v);
	if (len > 400000)
		js_fail(J, P_RANGE_ERROR, "Too many arguments");
	r = js_arr_new(J, (uint32_t)len);
	for (i = 0; i < len; i++)
		js_push(J, r, js_get(J, v, js_num(i)));
	return r;
}

/* ---- Object ---- */

FN(object_new)
{
	(void)self;
	if (J->target != JS_UNDEF && J->target != js_from_obj(J->callee))
		return js_from_obj(js_obj_make(J, OBJ_PLAIN, sizeof(struct
		    js_obj), js_proto_for(J, J->target, P_OBJECT)));
	if (js_is_none(ARG(0)))
		return js_from_obj(js_obj_new(J, P_OBJECT));
	return js_from_obj(js_to_obj(J, a[0]));
}

FN(object_assign)
{
	struct js_obj *to = js_to_obj(J, ARG(0));
	int i;
	uint32_t k;

	(void)self;
	for (i = 1; i < n; i++) {
		struct js_obj *o;
		struct js_arr *keys;

		if (js_is_none(a[i]))
			continue;
		o = js_to_obj(J, a[i]);
		keys = js_keys(J, o);
		for (k = 0; k < keys->n; k++) {
			struct js_desc d;

			if (js_own(J, o, keys->v[k], &d) && (d.flags & PE))
				js_put(J, js_from_obj(to), keys->v[k],
				    d.flags & PG ? js_get_from(J, o,
				    keys->v[k], js_from_obj(o)) : js_class(o)
				    == OBJ_PROXY ? js_get(J, a[i], keys->v[k])
				    : d.value);
		}
	}
	return js_from_obj(to);
}

static void
define_all(js *J, struct js_obj *o, jsv v)
{
	struct js_obj *from = js_to_obj(J, v);
	struct js_arr *keys = js_keys(J, from);
	struct js_desc *d;
	struct js_arr *kept = js_arr_new(J, 0);
	uint32_t i, count = 0;

	/* All of them are read before the first is defined. */
	d = js_bytes(J, sizeof(*d) * (keys->n + 1));
	for (i = 0; i < keys->n; i++) {
		struct js_desc own;

		if (!js_own(J, from, keys->v[i], &own) || !(own.flags & PE))
			continue;
		js_desc_read(J, js_get_from(J, from, keys->v[i],
		    js_from_obj(from)), &d[count]);
		js_push(J, kept, keys->v[i]);
		js_push(J, kept, d[count].value);
		js_push(J, kept, d[count].get);
		js_push(J, kept, d[count].set);
		count++;
	}
	for (i = 0; i < count; i++)
		js_define(J, o, kept->v[i * 4], &d[i], true);
}

FN(object_create)
{
	struct js_obj *o;

	(void)self;
	if (!js_is_obj(ARG(0)) && ARG(0) != JS_NULL)
		js_type_error(J, "Object prototype may only be an Object or "
		    "null: %s", js_say(J, ARG(0)));
	o = js_obj_make(J, OBJ_PLAIN, sizeof(*o), a[0] == JS_NULL ? NULL :
	    js_obj(a[0]));
	if (ARG(1) != JS_UNDEF)
		define_all(J, o, a[1]);
	return js_from_obj(o);
}

FN(object_define)
{
	struct js_desc d;
	jsv key;

	if (J->callee->magic == 0 && !js_is_obj(ARG(0)))
		js_type_error(J, "Object.defineProperty called on "
		    "non-object");
	if (!js_is_obj(ARG(0)))
		js_type_error(J, "Reflect.defineProperty called on "
		    "non-object");
	(void)self;
	key = js_key(J, ARG(1));
	js_desc_read(J, ARG(2), &d);
	if (J->callee->magic == 1)
		return js_bool(js_define(J, js_obj(a[0]), key, &d, false));
	js_define(J, js_obj(a[0]), key, &d, true);
	return a[0];
}

FN(object_defines)
{
	(void)self;
	if (!js_is_obj(ARG(0)))
		js_type_error(J, "Object.defineProperties called on "
		    "non-object");
	define_all(J, js_obj(a[0]), ARG(1));
	return a[0];
}

FN(object_own)
{
	struct js_desc d;
	struct js_obj *o;

	(void)self;
	if (J->callee->magic == 1 && !js_is_obj(ARG(0)))
		js_type_error(J, "Reflect.getOwnPropertyDescriptor called on "
		    "non-object");
	o = js_to_obj(J, ARG(0));
	return js_own(J, o, js_key(J, ARG(1)), &d) ? js_desc_obj(J, &d) :
	    JS_UNDEF;
}

FN(object_owns)
{
	struct js_obj *o = js_to_obj(J, ARG(0)), *r = js_obj_new(J, P_OBJECT);
	struct js_arr *keys = js_keys(J, o);
	uint32_t i;

	(void)self;
	for (i = 0; i < keys->n; i++) {
		struct js_desc d;

		if (js_own(J, o, keys->v[i], &d))
			js_def(J, r, keys->v[i], js_desc_obj(J, &d), PW | PE |
			    PC);
	}
	return js_from_obj(r);
}

enum { KEYS, VALUES, ENTRIES, NAMES, SYMBOLS, ALL };

FN(object_keys)
{
	int what = J->callee->magic;
	struct js_obj *o;
	struct js_arr *keys, *r;
	uint32_t i;

	(void)self;
	if (what == ALL && !js_is_obj(ARG(0)))
		js_type_error(J, "Reflect.ownKeys called on non-object");
	o = js_to_obj(J, ARG(0));
	keys = js_keys(J, o);
	r = js_arr_new(J, keys->n);
	for (i = 0; i < keys->n; i++) {
		struct js_desc d;
		jsv key = keys->v[i], v;

		if (what != ALL && js_is_sym(key) != (what == SYMBOLS))
			continue;
		if (what >= NAMES) {
			js_push(J, r, js_key_str(J, key));
			continue;
		}
		if (!js_own(J, o, key, &d) || !(d.flags & PE))
			continue;
		if (what == KEYS) {
			js_push(J, r, js_key_str(J, key));
			continue;
		}
		v = js_get_from(J, o, key, js_from_obj(o));
		if (what == ENTRIES) {
			struct js_arr *pair = js_arr_new(J, 2);

			js_push(J, pair, js_key_str(J, key));
			js_push(J, pair, v);
			v = js_from_obj(pair);
		}
		js_push(J, r, v);
	}
	return js_from_obj(r);
}

FN(object_freeze)
{
	(void)self;
	if (!js_is_obj(ARG(0)))
		return ARG(0);
	if (J->callee->magic < 2)
		js_freeze(J, js_obj(a[0]), J->callee->magic == 0);
	else if (!js_prevent(J, js_obj(a[0])))
		js_type_error(J, "'preventExtensions' on proxy: trap returned "
		    "falsish");
	return a[0];
}

FN(object_frozen)
{
	struct js_obj *o;
	struct js_arr *keys;
	uint32_t i;

	(void)self;
	if (!js_is_obj(ARG(0)))
		return js_bool(J->callee->magic != 2);
	o = js_obj(a[0]);
	if (J->callee->magic == 2)
		return js_bool(js_extensible(J, o));
	if (js_extensible(J, o))
		return JS_FALSE;
	keys = js_keys(J, o);
	for (i = 0; i < keys->n; i++) {
		struct js_desc d;

		if (js_own(J, o, keys->v[i], &d) && ((d.flags & PC) ||
		    (J->callee->magic == 0 && !(d.flags & PG) && (d.flags &
		    PW))))
			return JS_FALSE;
	}
	return JS_TRUE;
}

FN(object_proto)
{
	struct js_obj *p;

	(void)self;
	if (J->callee->magic == 1 && !js_is_obj(ARG(0)))
		js_type_error(J, "Reflect.getPrototypeOf called on "
		    "non-object");
	p = js_proto(J, js_to_obj(J, ARG(0)));
	return p != NULL ? js_from_obj(p) : JS_NULL;
}

FN(object_set_proto)
{
	bool done;

	(void)self;
	if (js_is_none(ARG(0)))
		js_type_error(J, "Object.setPrototypeOf called on null or "
		    "undefined");
	if (!js_is_obj(ARG(1)) && ARG(1) != JS_NULL)
		js_type_error(J, "Object prototype may only be an Object or "
		    "null: %s", js_say(J, ARG(1)));
	if (!js_is_obj(a[0])) {
		if (J->callee->magic == 1)
			js_type_error(J, "Reflect.setPrototypeOf called on "
			    "non-object");
		return a[0];
	}
	done = js_set_proto_of(J, js_obj(a[0]), a[1] == JS_NULL ? NULL :
	    js_obj(a[1]));
	if (J->callee->magic == 1)
		return js_bool(done);
	if (!done)
		js_type_error(J, "%s", js_extensible(J, js_obj(a[0])) ?
		    "Cyclic __proto__ value" : "#<Object> is not extensible");
	return a[0];
}

FN(object_is)
{
	(void)self;
	return js_bool(js_same_value(J, ARG(0), ARG(1), false));
}

FN(object_from_entries)
{
	struct js_obj *o = js_obj_new(J, P_OBJECT);
	struct js_walk w;
	jsv v;

	(void)self;
	js_walk(J, &w, ARG(0));
	while (js_walk_next(J, &w, &v)) {
		jsv key;

		if (!js_is_obj(v)) {
			js_walk_end(J, &w);
			js_type_error(J, "Iterator value %s is not an entry "
			    "object", js_say(J, v));
		}
		key = js_get(J, v, js_num(0));
		v = js_get(J, v, js_num(1));
		js_def(J, o, js_key(J, key), v, PW | PE | PC);
	}
	return js_from_obj(o);
}

FN(object_has_own)
{
	struct js_desc d;

	if (J->callee->magic == 1) {
		struct js_obj *o = js_to_obj(J, ARG(0));

		return js_bool(js_own(J, o, js_key(J, ARG(1)), &d));
	}
	{
		jsv key = js_key(J, ARG(0));

		return js_bool(js_own(J, js_to_obj(J, self), key, &d));
	}
}

FN(object_group)
{
	bool map = J->callee->magic == 1;
	struct js_walk w;
	jsv v, args[2];
	double i = 0;
	struct js_map *m = js_map_new(J, OBJ_MAP, P_MAP);
	struct js_obj *o;
	uint32_t k;

	(void)self;
	if (!js_calls(ARG(1)))
		js_type_error(J, "%s is not a function", js_say(J, ARG(1)));
	js_walk(J, &w, ARG(0));
	while (js_walk_next(J, &w, &v)) {
		struct js_entry *e;
		jsv key;

		args[0] = v;
		args[1] = js_num(i++);
		key = js_call(J, a[1], JS_UNDEF, 2, args);
		if (!map)
			key = js_key(J, key);
		if ((e = js_map_find(J, m, key)) == NULL) {
			js_map_set(J, m, key, js_from_obj(js_arr_new(J, 0)));
			e = js_map_find(J, m, key);
		}
		js_push(J, js_ptr(e->value), v);
	}
	if (map)
		return js_from_obj(m);
	o = js_obj_make(J, OBJ_PLAIN, sizeof(*o), NULL);
	for (k = 0; k < m->n; k++)
		js_def(J, o, m->e[k].key, m->e[k].value, PW | PE | PC);
	return js_from_obj(o);
}

FN(object_text)
{
	const char *what = "Object";
	struct js_obj *o;
	struct buf b = { 0 };
	jsv t;

	(void)n, (void)a;
	if (js_is_none(self))
		return js_text(J, self == JS_NULL ? "[object Null]" :
		    "[object Undefined]");
	o = js_to_obj(J, self);
	switch (js_is_array(J, js_from_obj(o)) ? OBJ_ARRAY : js_class(o)) {
	case OBJ_ARRAY: what = "Array"; break;
	case OBJ_ARGS: what = "Arguments"; break;
	case OBJ_FN: what = "Function"; break;
	case OBJ_ERROR: what = "Error"; break;
	case OBJ_BOOL: what = "Boolean"; break;
	case OBJ_NUM: what = "Number"; break;
	case OBJ_STR: what = "String"; break;
	case OBJ_DATE: what = "Date"; break;
	case OBJ_REGEXP: what = "RegExp"; break;
	default:
		if (o->c.flags & OBJ_CALLS)
			what = "Function";
	}
	t = js_get_from(J, o, SYM(toStringTag), js_from_obj(o));
	buf_str(&b, "[object ");
	if (js_is_str(t))
		js_buf_str(J, &b, t);
	else
		buf_str(&b, what);
	buf_char(&b, ']');
	return js_text_buf(J, &b);
}

FN(object_locale)
{
	(void)n, (void)a;
	return js_invoke(J, self, NAME(toString), 0, NULL);
}

FN(object_value)
{
	(void)n, (void)a;
	return js_from_obj(js_to_obj(J, self));
}

FN(object_is_proto)
{
	struct js_obj *o, *me;

	if (!js_is_obj(ARG(0)))
		return JS_FALSE;
	me = js_to_obj(J, self);
	for (o = js_proto(J, js_obj(a[0])); o != NULL; o = js_proto(J, o))
		if (o == me)
			return JS_TRUE;
	return JS_FALSE;
}

FN(object_shown)
{
	jsv key = js_key(J, ARG(0));
	struct js_desc d;

	return js_bool(js_own(J, js_to_obj(J, self), key, &d) && (d.flags &
	    PE));
}

FN(proto_get)
{
	struct js_obj *p = js_proto(J, js_to_obj(J, self));

	(void)n, (void)a;
	return p != NULL ? js_from_obj(p) : JS_NULL;
}

FN(proto_set)
{
	if (js_is_none(self))
		js_type_error(J, "Object.prototype.__proto__ called on null "
		    "or undefined");
	if ((js_is_obj(ARG(0)) || ARG(0) == JS_NULL) && js_is_obj(self) &&
	    !js_set_proto_of(J, js_obj(self), a[0] == JS_NULL ? NULL :
	    js_obj(a[0])))
		js_type_error(J, "Cyclic __proto__ value");
	return JS_UNDEF;
}

/* __defineGetter__ and so on */
FN(old_accessor)
{
	int what = J->callee->magic;
	struct js_obj *o = js_to_obj(J, self);
	jsv key = js_key(J, ARG(0));
	struct js_desc d;

	if (what < 2) {
		if (!js_calls(ARG(1)))
			js_type_error(J, "Object.prototype.__define%s__: "
			    "Expecting function", what ? "Setter" : "Getter");
		d = (struct js_desc){ JS_UNDEF, a[1], a[1], PE | PC | PG, PE |
		    PC | (what ? HAS_SET : HAS_GET) };
		js_define(J, o, key, &d, true);
		return JS_UNDEF;
	}
	for (; o != NULL; o = js_proto(J, o))
		if (js_own(J, o, key, &d))
			return d.flags & PG ? what == 2 ? d.get : d.set :
			    JS_UNDEF;
	return JS_UNDEF;
}

static void
lib_object(js *J)
{
	static const struct js_def on_ctor[] = {
		{ "assign", object_assign, 2, 0, 0 },
		{ "create", object_create, 2, 0, 0 },
		{ "defineProperty", object_define, 3, 0, 0 },
		{ "defineProperties", object_defines, 2, 0, 0 },
		{ "getOwnPropertyDescriptor", object_own, 2, 0, 0 },
		{ "getOwnPropertyDescriptors", object_owns, 1, 0, 0 },
		{ "getOwnPropertyNames", object_keys, 1, 0, NAMES },
		{ "getOwnPropertySymbols", object_keys, 1, 0, SYMBOLS },
		{ "keys", object_keys, 1, 0, KEYS },
		{ "values", object_keys, 1, 0, VALUES },
		{ "entries", object_keys, 1, 0, ENTRIES },
		{ "freeze", object_freeze, 1, 0, 0 },
		{ "seal", object_freeze, 1, 0, 1 },
		{ "preventExtensions", object_freeze, 1, 0, 2 },
		{ "isFrozen", object_frozen, 1, 0, 0 },
		{ "isSealed", object_frozen, 1, 0, 1 },
		{ "isExtensible", object_frozen, 1, 0, 2 },
		{ "getPrototypeOf", object_proto, 1, 0, 0 },
		{ "setPrototypeOf", object_set_proto, 2, 0, 0 },
		{ "is", object_is, 2, 0, 0 },
		{ "fromEntries", object_from_entries, 1, 0, 0 },
		{ "hasOwn", object_has_own, 2, 0, 1 },
		{ "groupBy", object_group, 2, 0, 0 },
	}, on_proto[] = {
		{ "hasOwnProperty", object_has_own, 1, 0, 0 },
		{ "isPrototypeOf", object_is_proto, 1, 0, 0 },
		{ "propertyIsEnumerable", object_shown, 1, 0, 0 },
		{ "toLocaleString", object_locale, 0, 0, 0 },
		{ "toString", object_text, 0, 0, 0 },
		{ "valueOf", object_value, 0, 0, 0 },
		{ "__proto__", proto_get, 0, DEF_GET, 0 },
		{ "__proto__", proto_set, 1, DEF_SET, 0 },
		{ "__defineGetter__", old_accessor, 2, 0, 0 },
		{ "__defineSetter__", old_accessor, 2, 0, 1 },
		{ "__lookupGetter__", old_accessor, 1, 0, 2 },
		{ "__lookupSetter__", old_accessor, 1, 0, 3 },
	};
	struct js_fn *c = js_ctor(J, "Object", object_new, 1, P_OBJECT);

	js_defs(J, (struct js_obj *)c, on_ctor, COUNT(on_ctor));
	js_defs(J, J->protos[P_OBJECT], on_proto, COUNT(on_proto));
}

/* ---- Function ---- */

static void
may_eval(js *J)
{
	if (J->may_eval != NULL && !J->may_eval(J, false))
		js_fail(J, P_EVAL_ERROR, "The site's policy doesn't allow "
		    "making scripts out of text.");
}

FN(function_new)
{
	static const char *const kinds[] = { "function", "function*",
	    "async function", "async function*" };

	(void)self;
	may_eval(J);
	return js_function(J, kinds[J->callee->magic], n, a);
}

FN(function_none)
{
	UNUSED;
	(void)J;
	return JS_UNDEF;
}

FN(function_apply)
{
	struct js_arr *list;

	if (!js_calls(self))
		js_type_error(J, "Function.prototype.apply was called on %s, "
		    "which is not a function", js_say(J, self));
	if (js_is_none(ARG(1)))
		return js_call(J, self, ARG(0), 0, NULL);
	list = js_list(J, a[1]);
	return js_call(J, self, a[0], (int)list->n, list->v);
}

FN(function_call)
{
	if (!js_calls(self))
		js_type_error(J, "Function.prototype.call was called on %s, "
		    "which is not a function", js_say(J, self));
	return js_call(J, self, ARG(0), n > 0 ? n - 1 : 0, a + 1);
}

FN(function_bind)
{
	struct js_values *v;
	struct js_fn *f;
	struct js_desc d;
	double len = 0;
	jsv name;
	int i;

	if (!js_calls(self))
		js_type_error(J, "Bind must be called on a function");
	if (n > 300)
		js_fail(J, P_RANGE_ERROR, "Too many arguments");
	v = js_cell(J, CELL_VALUES, sizeof(*v) + sizeof(jsv) * (size_t)(n +
	    2));
	v->c.len = n > 0 ? (uint32_t)n + 1 : 2;
	v->v[0] = self;
	v->v[1] = JS_UNDEF;
	for (i = 1; i < n + 1; i++)
		v->v[i] = a[i - 1];
	f = js_fn_data(J, function_none, 0, js_of(JT_CELL, v));
	f->bound = true;
	if (js_obj(self)->c.flags & OBJ_BUILDS)
		f->c.flags |= OBJ_BUILDS;
	js_set_proto(J, (struct js_obj *)f, js_proto(J, js_obj(self)));
	f->c.flags &= (uint8_t)~OBJ_LAZY;
	if (js_own(J, js_obj(self), NAME(length), &d)) {
		jsv l = js_get(J, self, NAME(length));

		if (js_is_num(l))
			len = js_to_int(J, l) - (n > 0 ? n - 1 : 0);
	}
	js_add(J, (struct js_obj *)f, NAME(length), js_num(len > 0 ? len : 0),
	    PC);
	name = js_get(J, self, NAME(name));
	js_add(J, (struct js_obj *)f, NAME(name), js_join(J, js_text(J,
	    "bound "), js_is_str(name) ? name : NAME(empty)), PC);
	return js_from_obj(f);
}

FN(function_text)
{
	struct js_fn *f;
	struct buf b = { 0 };

	(void)n, (void)a;
	if (!js_calls(self))
		js_type_error(J, "Function.prototype.toString requires that "
		    "'this' be a Function");
	if (js_class(js_ptr(self)) == OBJ_FN) {
		f = js_ptr(self);
		if (f->code != NULL) {
			const struct js_code *c = f->code;

			if (c->source->name[0] != '\0')
				return js_text_n(J, c->source->text + c->from,
				    c->to - c->from);
		}
		buf_str(&b, "function ");
		if (js_is_str(f->name))
			js_buf_str(J, &b, f->name);
	} else
		buf_str(&b, "function ");
	buf_str(&b, "() { [native code] }");
	return js_text_buf(J, &b);
}

FN(function_instance)
{
	return js_bool(js_instance(J, ARG(0), self));
}

FN(function_poison)
{
	UNUSED;
	js_type_error(J, "'caller', 'callee', and 'arguments' properties may "
	    "not be accessed on strict mode functions or the arguments "
	    "objects for calls to them");
}

/* ---- Reflect ---- */

static struct js_obj *
target_of(js *J, jsv v)
{
	if (!js_is_obj(v))
		js_type_error(J, "Reflect.%s called on non-object", js_utf8(J,
		    js_key_str(J, J->callee->name), NULL));
	return js_obj(v);
}

FN(reflect_apply)
{
	struct js_arr *list;

	(void)self;
	if (!js_calls(ARG(0)))
		js_type_error(J, "%s is not a function", js_say(J, ARG(0)));
	list = js_list(J, ARG(2));
	return js_call(J, a[0], ARG(1), (int)list->n, list->v);
}

FN(reflect_construct)
{
	jsv target = n > 2 ? a[2] : ARG(0);
	struct js_arr *list;

	(void)self;
	if (!js_is_obj(ARG(0)) || !(js_obj(a[0])->c.flags & OBJ_BUILDS))
		js_type_error(J, "%s is not a constructor", js_say(J,
		    ARG(0)));
	if (!js_is_obj(target) || !(js_obj(target)->c.flags & OBJ_BUILDS))
		js_type_error(J, "%s is not a constructor", js_say(J,
		    target));
	list = js_list(J, ARG(1));
	return js_construct(J, a[0], (int)list->n, list->v, target);
}

FN(reflect_do)
{
	struct js_obj *o = target_of(J, ARG(0));
	jsv key = J->callee->magic < 4 ? js_key(J, ARG(1)) : JS_UNDEF;

	(void)self;
	switch (J->callee->magic) {
	case 0: return js_bool(js_delete(J, o, key));
	case 1: return js_get_from(J, o, key, n > 2 ? a[2] : a[0]);
	case 2: return js_bool(js_has(J, o, key));
	case 3: return js_bool(js_set(J, o, key, ARG(2), n > 3 ? a[3] :
	    a[0]));
	case 4: return js_bool(js_extensible(J, o));
	default: return js_bool(js_prevent(J, o));
	}
}

static void
lib_reflect(js *J)
{
	static const struct js_def fns[] = {
		{ "apply", reflect_apply, 3, 0, 0 },
		{ "construct", reflect_construct, 2, 0, 0 },
		{ "defineProperty", object_define, 3, 0, 1 },
		{ "deleteProperty", reflect_do, 2, 0, 0 },
		{ "get", reflect_do, 2, 0, 1 },
		{ "getOwnPropertyDescriptor", object_own, 2, 0, 1 },
		{ "getPrototypeOf", object_proto, 1, 0, 1 },
		{ "has", reflect_do, 2, 0, 2 },
		{ "isExtensible", reflect_do, 1, 0, 4 },
		{ "ownKeys", object_keys, 1, 0, ALL },
		{ "preventExtensions", reflect_do, 1, 0, 5 },
		{ "set", reflect_do, 3, 0, 3 },
		{ "setPrototypeOf", object_set_proto, 2, 0, 1 },
	};
	struct js_obj *o = js_obj_new(J, P_OBJECT);

	js_defs(J, o, fns, COUNT(fns));
	js_def(J, o, SYM(toStringTag), js_text(J, "Reflect"), PC);
	js_def(J, J->global, js_text_key(J, "Reflect"), js_from_obj(o), PW |
	    PC);
}

static void
lib_function(js *J)
{
	static const struct js_def on_proto[] = {
		{ "apply", function_apply, 2, 0, 0 },
		{ "bind", function_bind, 1, 0, 0 },
		{ "call", function_call, 1, 0, 0 },
		{ "toString", function_text, 0, 0, 0 },
		{ "caller", function_poison, 0, DEF_GET, 0 },
		{ "arguments", function_poison, 0, DEF_GET, 0 },
	};
	static const struct { const char *name; enum proto p; } more[] = {
		{ "GeneratorFunction", P_GEN_FN },
		{ "AsyncFunction", P_ASYNC_FN },
		{ "AsyncGeneratorFunction", P_ASYNC_GEN_FN },
	};
	struct js_obj *p = J->protos[P_FUNCTION];
	struct js_fn *c = js_ctor(J, "Function", function_new, 1, P_FUNCTION),
	    *f;
	int i;

	js_defs(J, p, on_proto, COUNT(on_proto));
	f = js_fn_new(J, function_instance, "[Symbol.hasInstance]", 1);
	js_add(J, p, SYM(hasInstance), js_from_obj(f), 0);
	for (i = 0; i < 3; i++) {
		struct js_obj *q = J->protos[more[i].p];

		f = js_fn_new(J, function_new, more[i].name, 1);
		f->magic = (uint8_t)(i + 1);
		f->c.flags |= OBJ_BUILDS;
		js_set_proto(J, (struct js_obj *)f, (struct js_obj *)c);
		js_fn_ready(J, f);
		js_add(J, (struct js_obj *)f, NAME(prototype), js_from_obj(q),
		    0);
		js_add(J, q, NAME(constructor), js_from_obj(f), PC);
		tag(J, more[i].p, more[i].name);
	}
}

/* ---- Arrays ---- */

static jsv
index_key(js *J, double i)
{
	return i < 4294967295.0 ? js_num(i) : js_key(J, js_num(i));
}

static jsv
at(js *J, struct js_obj *o, double i)
{
	if (js_class(o) == OBJ_ARRAY) {
		struct js_arr *x = (struct js_arr *)o;

		if (i < x->n && x->v[(uint32_t)i] != JS_HOLE)
			return x->v[(uint32_t)i];
	}
	return js_get_from(J, o, index_key(J, i), js_from_obj(o));
}

static bool
has(js *J, struct js_obj *o, double i)
{
	if (js_class(o) == OBJ_ARRAY) {
		struct js_arr *x = (struct js_arr *)o;

		if (i < x->n && x->v[(uint32_t)i] != JS_HOLE)
			return true;
	}
	js_tick(J);
	return js_has(J, o, index_key(J, i));
}

static void
put(js *J, struct js_obj *o, double i, jsv v)
{
	js_put(J, js_from_obj(o), index_key(J, i), v);
}

static void
drop(js *J, struct js_obj *o, double i)
{
	if (!js_delete(J, o, index_key(J, i)))
		js_type_error(J, "Cannot delete property '%.0f' of %s", i,
		    js_say(J, js_from_obj(o)));
}

static void
length_put(js *J, struct js_obj *o, double n)
{
	if (js_class(o) == OBJ_ARRAY && ((struct js_arr *)o)->length == n &&
	    !(o->c.flags & OBJ_LENGTH_FIXED))
		return;
	js_put(J, js_from_obj(o), NAME(length), js_num(n));
}

static void
need_fn(js *J, jsv f)
{
	if (!js_calls(f))
		js_type_error(J, "%s is not a function", js_say(J, f));
}

/* A real one where nothing unusual can happen: no holes, all in one piece */
static struct js_arr *
plain(js *J, struct js_obj *o)
{
	struct js_arr *x = (struct js_arr *)o;
	uint32_t i;

	(void)J;
	if (js_class(o) != OBJ_ARRAY || (o->c.flags & (OBJ_FIXED |
	    OBJ_NUMBERED | OBJ_LENGTH_FIXED)) || x->n != x->length)
		return NULL;
	for (i = 0; i < x->n; i++)
		if (x->v[i] == JS_HOLE)
			return NULL;
	return x;
}

/* What map() and others give back: usually an array, but classes that extend
 * Array get their own kind. */
static struct js_obj *
species(js *J, struct js_obj *o, double len)
{
	jsv c = JS_UNDEF, l = js_num(len), v;
	struct js_arr *r;

	if (js_is_array(J, js_from_obj(o))) {
		c = js_get_from(J, o, NAME(constructor), js_from_obj(o));
		if (js_is_obj(c) && c != J->array_ctor) {
			c = js_get(J, c, SYM(species));
			if (c == JS_NULL)
				c = JS_UNDEF;
		}
	}
	if (c != JS_UNDEF && c != J->array_ctor) {
		v = js_construct(J, c, 1, &l, c);
		return js_obj(v);
	}
	if (len > 4294967295.0)
		js_fail(J, P_RANGE_ERROR, "Invalid array length");
	r = js_arr_new(J, 0);
	r->length = (uint32_t)len;
	return (struct js_obj *)r;
}

static void
put_new(js *J, struct js_obj *o, double i, jsv v)
{
	struct js_arr *x = (struct js_arr *)o;

	if (js_class(o) == OBJ_ARRAY && i == x->n && x->n == x->length &&
	    !(o->c.flags & (OBJ_FIXED | OBJ_LENGTH_FIXED)))
		js_push(J, x, v);
	else
		js_def(J, o, index_key(J, i), v, PW | PE | PC);
}

FN(array_new)
{
	struct js_arr *r = js_arr_new(J, 0);
	int i;

	(void)self;
	if (J->target != JS_UNDEF && J->target != js_from_obj(J->callee))
		js_set_proto(J, (struct js_obj *)r, js_proto_for(J, J->target,
		    P_ARRAY));
	if (n == 1 && js_is_num(a[0])) {
		double d = js_double(a[0]);

		if (!(d >= 0) || d > 4294967295.0 || d != floor(d))
			js_fail(J, P_RANGE_ERROR, "Invalid array length");
		r->length = (uint32_t)d;
		return js_from_obj(r);
	}
	for (i = 0; i < n; i++)
		js_push(J, r, a[i]);
	return js_from_obj(r);
}

FN(array_is)
{
	(void)self;
	return js_bool(js_is_array(J, ARG(0)));
}

static jsv
array_like(js *J, jsv ctor, double len, bool with_len)
{
	jsv l = js_num(len);

	if (js_is_obj(ctor) && (js_obj(ctor)->c.flags & OBJ_BUILDS) && ctor !=
	    J->array_ctor)
		return js_construct(J, ctor, with_len, &l, ctor);
	return js_from_obj(js_arr_new(J, 0));
}

FN(array_of)
{
	jsv r = array_like(J, self, n, true);
	int i;

	for (i = 0; i < n; i++)
		put_new(J, js_obj(r), i, a[i]);
	length_put(J, js_obj(r), n);
	return r;
}

/* Call it for something that's gone through, which ends if that fails. */
static jsv
call_in(js *J, struct js_walk *w, jsv f, jsv self, int n, jsv *a)
{
	struct js_trap t;
	jsv v;

	if (JS_CATCH(J, t)) {
		jsv e = J->error;

		js_caught(J, &t);
		js_walk_end(J, w);
		js_throw(J, e);
	}
	v = js_call(J, f, self, n, a);
	js_caught(J, &t);
	return v;
}

FN(array_from)
{
	jsv from = ARG(0), f = ARG(1), iter, r, args[2];
	double i = 0;

	if (f != JS_UNDEF)
		need_fn(J, f);
	iter = js_is_none(from) ? JS_UNDEF : js_get(J, from, SYM(iterator));
	if (!js_is_none(iter)) {
		struct js_walk w;
		jsv v;

		r = array_like(J, self, 0, false);
		js_walk(J, &w, from);
		while (js_walk_next(J, &w, &v)) {
			if (f != JS_UNDEF) {
				args[0] = v;
				args[1] = js_num(i);
				v = call_in(J, &w, f, ARG(2), 2, args);
			}
			put_new(J, js_obj(r), i++, v);
			js_tick(J);
		}
	} else {
		struct js_obj *o = js_to_obj(J, from);
		double len = js_length(J, js_from_obj(o));

		r = array_like(J, self, len, true);
		for (; i < len; i++) {
			jsv v = at(J, o, i);

			if (f != JS_UNDEF) {
				args[0] = v;
				args[1] = js_num(i);
				v = js_call(J, f, ARG(2), 2, args);
			}
			put_new(J, js_obj(r), i, v);
			js_tick(J);
		}
	}
	length_put(J, js_obj(r), i);
	return r;
}

FN(array_push)
{
	struct js_obj *o = js_to_obj(J, self);
	struct js_arr *x = (struct js_arr *)o;
	double len;
	int i;

	if (js_class(o) == OBJ_ARRAY && x->n == x->length && !(o->c.flags &
	    (OBJ_FIXED | OBJ_LENGTH_FIXED | OBJ_NUMBERED))) {
		for (i = 0; i < n; i++)
			js_push(J, x, a[i]);
		return js_num(x->length);
	}
	len = js_length(J, js_from_obj(o));
	if (len + n > 9007199254740991.0)
		js_type_error(J, "Pushing %d elements on an array-like of "
		    "length %.0f is disallowed", n, len);
	for (i = 0; i < n; i++)
		put(J, o, len + i, a[i]);
	js_put(J, js_from_obj(o), NAME(length), js_num(len + n));
	return js_num(len + n);
}

FN(array_pop)
{
	struct js_obj *o = js_to_obj(J, self);
	struct js_arr *x = (struct js_arr *)o;
	double len;
	jsv v;

	(void)n, (void)a;
	if (js_class(o) == OBJ_ARRAY && x->n == x->length && x->n > 0 &&
	    x->v[x->n - 1] != JS_HOLE && !(o->c.flags & (OBJ_FIXED |
	    OBJ_LENGTH_FIXED | OBJ_NUMBERED))) {
		x->length = --x->n;
		return x->v[x->n];
	}
	len = js_length(J, js_from_obj(o));
	if (len == 0) {
		js_put(J, js_from_obj(o), NAME(length), js_num(0));
		return JS_UNDEF;
	}
	v = at(J, o, len - 1);
	drop(J, o, len - 1);
	js_put(J, js_from_obj(o), NAME(length), js_num(len - 1));
	return v;
}

FN(array_shift)
{
	struct js_obj *o = js_to_obj(J, self);
	struct js_arr *x = (struct js_arr *)o;
	double len, i;
	jsv v;

	(void)n, (void)a;
	if (js_class(o) == OBJ_ARRAY && x->n == x->length && x->n > 0 &&
	    x->v[0] != JS_HOLE && !(o->c.flags & (OBJ_FIXED |
	    OBJ_LENGTH_FIXED | OBJ_NUMBERED))) {
		v = x->v[0];
		memmove(x->v, x->v + 1, sizeof(jsv) * --x->n);
		x->length = x->n;
		return v;
	}
	len = js_length(J, js_from_obj(o));
	if (len == 0) {
		js_put(J, js_from_obj(o), NAME(length), js_num(0));
		return JS_UNDEF;
	}
	v = at(J, o, 0);
	for (i = 1; i < len; i++)
		if (has(J, o, i))
			put(J, o, i - 1, at(J, o, i));
		else
			drop(J, o, i - 1);
	drop(J, o, len - 1);
	js_put(J, js_from_obj(o), NAME(length), js_num(len - 1));
	return v;
}

/* Make room for more after from, or close the gap. */
static void
move(js *J, struct js_obj *o, double from, double to, double count)
{
	double i;

	if (to <= from)
		for (i = 0; i < count; i++)
			if (has(J, o, from + i))
				put(J, o, to + i, at(J, o, from + i));
			else
				drop(J, o, to + i);
	else
		for (i = count; i-- > 0;)
			if (has(J, o, from + i))
				put(J, o, to + i, at(J, o, from + i));
			else
				drop(J, o, to + i);
}

FN(array_unshift)
{
	struct js_obj *o = js_to_obj(J, self);
	struct js_arr *x = plain(J, o);
	double len;
	int i;

	if (x != NULL && n > 0) {
		uint32_t was = x->n;

		for (i = 0; i < n; i++)
			js_push(J, x, JS_UNDEF);
		memmove(x->v + n, x->v, was * sizeof(jsv));
		for (i = 0; i < n; i++)
			x->v[i] = a[i];
		return js_num(x->length);
	}
	len = js_length(J, js_from_obj(o));
	if (n > 0) {
		if (len + n > 9007199254740991.0)
			js_type_error(J, "Too long");
		move(J, o, 0, n, len);
		for (i = 0; i < n; i++)
			put(J, o, i, a[i]);
	}
	js_put(J, js_from_obj(o), NAME(length), js_num(len + n));
	return js_num(len + n);
}

FN(array_slice)
{
	struct js_obj *o = js_to_obj(J, self), *r;
	double len = js_length(J, js_from_obj(o)), from, to, i;

	from = js_index_arg(J, ARG(0), len, 0);
	to = js_index_arg(J, ARG(1), len, len);
	r = species(J, o, to > from ? to - from : 0);
	if (js_class(r) == OBJ_ARRAY)
		((struct js_arr *)r)->length = 0;
	for (i = 0; from + i < to; i++)
		if (has(J, o, from + i))
			put_new(J, r, i, at(J, o, from + i));
	length_put(J, r, i);
	return js_from_obj(r);
}

FN(array_splice)
{
	struct js_obj *o = js_to_obj(J, self), *r;
	double len = js_length(J, js_from_obj(o)), from, count, i;
	int more = n > 2 ? n - 2 : 0;
	struct js_arr *x;

	from = js_index_arg(J, ARG(0), len, 0);
	count = n == 0 ? 0 : n == 1 ? len - from : js_to_int(J, a[1]);
	count = count < 0 ? 0 : count > len - from ? len - from : count;
	r = species(J, o, count);
	if (js_class(r) == OBJ_ARRAY)
		((struct js_arr *)r)->length = 0;
	for (i = 0; i < count; i++)
		if (has(J, o, from + i))
			put_new(J, r, i, at(J, o, from + i));
	length_put(J, r, count);
	if ((x = plain(J, o)) != NULL && x->n == len) {
		uint32_t f = (uint32_t)from, c = (uint32_t)count, was = x->n;

		for (i = c; i < more; i++)
			js_push(J, x, JS_UNDEF);
		if (was > f + c)
			memmove(x->v + f + more, x->v + f + c, (was - f - c) *
			    sizeof(jsv));
		if ((uint32_t)more < c)
			x->length = x->n = was - c + (uint32_t)more;
		for (i = 0; i < more; i++)
			x->v[f + (uint32_t)i] = a[(int)i + 2];
		return js_from_obj(r);
	}
	if (more != count) {
		move(J, o, from + count, from + more, len - from - count);
		for (i = len; i-- > len - count + more;)
			drop(J, o, i);
	}
	for (i = 0; i < more; i++)
		put(J, o, from + i, a[(int)i + 2]);
	js_put(J, js_from_obj(o), NAME(length), js_num(len - count + more));
	return js_from_obj(r);
}

FN(array_concat)
{
	struct js_obj *o = js_to_obj(J, self), *r = species(J, o, 0);
	double at_ = 0, k;
	int i;

	for (i = -1; i < n; i++) {
		jsv v = i < 0 ? js_from_obj(o) : a[i], s;
		bool spread = false;

		if (js_is_obj(v)) {
			s = js_get(J, v, SYM(isConcatSpreadable));
			spread = s != JS_UNDEF ? js_truth(J, s) :
			    js_is_array(J, v);
		}
		if (spread) {
			double len = js_length(J, v);

			for (k = 0; k < len; k++, at_++)
				if (has(J, js_obj(v), k))
					put_new(J, r, at_, at(J, js_obj(v),
					    k));
				else if (js_class(r) == OBJ_ARRAY && ((struct
				    js_arr *)r)->n == ((struct js_arr *)r)->
				    length)
					js_push(J, (struct js_arr *)r,
					    JS_HOLE);
		} else
			put_new(J, r, at_++, v);
	}
	js_put(J, js_from_obj(r), NAME(length), js_num(at_));
	return js_from_obj(r);
}

/* Arrays that are joined right now: one inside itself is empty. */
struct joining { struct js_obj *o; struct joining *outer; };
static struct joining *joining;

static void
join(js *J, struct js_obj *o, double len, jsv sep, bool locale,
    struct js_arr *parts)
{
	double i;

	for (i = 0; i < len; i++) {
		jsv v = at(J, o, i);

		if (i > 0 && js_len(sep) > 0)
			js_push(J, parts, sep);
		if (!js_is_none(v))
			js_push(J, parts, js_to_str(J, locale ? js_invoke(J,
			    v, js_atom_text(J, "toLocaleString", 14), 0, NULL)
			    : v));
		js_tick(J);
	}
}

/* All pieces as one text */
jsv
js_glue(js *J, struct js_arr *parts)
{
	size_t len = 0;
	uint32_t i, k, at_ = 0;
	bool wide = false;
	struct js_str *s;

	for (i = 0; i < parts->n; i++) {
		len += js_len(parts->v[i]);
		wide = wide || js_str(parts->v[i])->c.more;
	}
	if (parts->n == 1)
		return parts->v[0];
	for (i = 0; i < parts->n; i++)
		js_flat(J, parts->v[i]);
	s = js_str_make(J, len, wide);
	for (i = 0; i < parts->n; i++) {
		const struct js_str *p = js_flat(J, parts->v[i]);

		if (wide)
			for (k = 0; k < p->c.len; k++)
				s->p16[at_ + k] = (uint16_t)js_unit_at(p, k);
		else
			memcpy(s->p8 + at_, p->p8, p->c.len);
		at_ += p->c.len;
	}
	return js_from_str(s);
}

FN(array_join)
{
	struct js_obj *o = js_to_obj(J, self);
	double len = js_length(J, js_from_obj(o));
	bool locale = J->callee->magic == 1;
	jsv sep = locale || ARG(0) == JS_UNDEF ? js_unit(J, ',') : js_to_str(J,
	    a[0]);
	struct js_arr *parts = js_arr_new(J, 0);
	struct joining me = { o, joining }, *k;
	struct js_trap t;

	for (k = joining; k != NULL; k = k->outer)
		if (k->o == o)
			return NAME(empty);
	joining = &me;
	if (JS_CATCH(J, t)) {
		js_caught(J, &t);
		joining = me.outer;
		js_throw(J, J->error);
	}
	join(J, o, len, sep, locale, parts);
	js_caught(J, &t);
	joining = me.outer;
	return js_glue(J, parts);
}

FN(array_text)
{
	struct js_obj *o = js_to_obj(J, self);
	jsv f = js_get_from(J, o, NAME(join), js_from_obj(o));

	(void)n, (void)a;
	return js_calls(f) ? js_call(J, f, js_from_obj(o), 0, NULL) :
	    object_text(J, js_from_obj(o), 0, NULL);
}

FN(array_reverse)
{
	struct js_obj *o = js_to_obj(J, self);
	double len = js_length(J, js_from_obj(o)), i;

	(void)n, (void)a;
	for (i = 0; i < floor(len / 2); i++) {
		double k = len - 1 - i;
		bool low = has(J, o, i), high;
		jsv x = low ? at(J, o, i) : JS_UNDEF, y;

		high = has(J, o, k);
		y = high ? at(J, o, k) : JS_UNDEF;
		if (high)
			put(J, o, i, y);
		else if (low)
			drop(J, o, i);
		if (low)
			put(J, o, k, x);
		else if (high)
			drop(J, o, k);
	}
	return js_from_obj(o);
}

enum { INDEX, LAST, INCLUDES };

FN(array_index)
{
	struct js_obj *o = js_to_obj(J, self);
	int what = J->callee->magic;
	double len = js_length(J, js_from_obj(o)), i;
	jsv v = ARG(0);

	if (len == 0)
		return what == INCLUDES ? JS_FALSE : js_num(-1);
	if (what == LAST) {
		i = n > 1 ? js_to_int(J, a[1]) : len - 1;
		i = i < 0 ? len + i : i > len - 1 ? len - 1 : i;
		for (; i >= 0; i--)
			if (has(J, o, i) && js_same(J, at(J, o, i), v))
				return js_num(i);
		return js_num(-1);
	}
	i = js_index_arg(J, ARG(1), len, 0);
	for (; i < len; i++) {
		if (what == INCLUDES ? js_same_value(J, at(J, o, i), v, true) :
		    has(J, o, i) && js_same(J, at(J, o, i), v))
			return what == INCLUDES ? JS_TRUE : js_num(i);
	}
	return what == INCLUDES ? JS_FALSE : js_num(-1);
}

enum { EACH, MAP, FILTER, SOME, EVERY, FIND, FIND_INDEX, FIND_LAST,
	FIND_LAST_INDEX };

FN(array_each)
{
	struct js_obj *o = js_to_obj(J, self), *r = NULL;
	int what = J->callee->magic;
	double len = js_length(J, js_from_obj(o)), i, k = 0;
	jsv f = ARG(0), with = ARG(1);
	bool back = what == FIND_LAST || what == FIND_LAST_INDEX;

	need_fn(J, f);
	if (what == MAP) {
		r = species(J, o, len);
		if (js_class(r) == OBJ_ARRAY && len < 1e6 && ((struct js_arr *)
		    r)->n == 0 && !(r->c.flags & OBJ_FIXED))
			((struct js_arr *)r)->length = 0;
	} else if (what == FILTER)
		r = species(J, o, 0);
	for (i = back ? len - 1 : 0; back ? i >= 0 : i < len; i += back ? -1 :
	    1) {
		jsv v, args[3], x;

		if (what < FIND && !has(J, o, i))
			continue;
		v = at(J, o, i);
		args[0] = v;
		args[1] = js_num(i);
		args[2] = js_from_obj(o);
		x = js_call(J, f, with, 3, args);
		switch (what) {
		case EACH:
			break;
		case MAP:
			put_new(J, r, i, x);
			break;
		case FILTER:
			if (js_truth(J, x))
				put_new(J, r, k++, v);
			break;
		case SOME: case EVERY:
			if (js_truth(J, x) == (what == SOME))
				return js_bool(what == SOME);
			break;
		default:
			if (js_truth(J, x))
				return what == FIND || what == FIND_LAST ? v :
				    js_num(i);
		}
	}
	switch (what) {
	case MAP:
		if (js_class(r) == OBJ_ARRAY && ((struct js_arr *)r)->length <
		    len)
			length_put(J, r, len);
		/* FALLTHROUGH */
	case FILTER:
		return js_from_obj(r);
	case SOME: case EVERY:
		return js_bool(what == EVERY);
	case FIND_INDEX: case FIND_LAST_INDEX:
		return js_num(-1);
	default:
		return JS_UNDEF;
	}
}

FN(array_reduce)
{
	struct js_obj *o = js_to_obj(J, self);
	bool back = J->callee->magic == 1, have = n > 1;
	double len = js_length(J, js_from_obj(o)), i, k;
	jsv v = ARG(1);

	need_fn(J, ARG(0));
	for (k = 0; k < len; k++) {
		jsv args[4];

		i = back ? len - 1 - k : k;
		if (!has(J, o, i))
			continue;
		if (!have) {
			v = at(J, o, i);
			have = true;
			continue;
		}
		args[0] = v;
		args[1] = at(J, o, i);
		args[2] = js_num(i);
		args[3] = js_from_obj(o);
		v = js_call(J, a[0], JS_UNDEF, 4, args);
	}
	if (!have)
		js_type_error(J, "Reduce of empty array with no initial "
		    "value");
	return v;
}

FN(array_fill)
{
	struct js_obj *o = js_to_obj(J, self);
	double len = js_length(J, js_from_obj(o)), i, to;

	i = js_index_arg(J, ARG(1), len, 0);
	to = js_index_arg(J, ARG(2), len, len);
	for (; i < to; i++) {
		put(J, o, i, ARG(0));
		js_tick(J);
	}
	return js_from_obj(o);
}

FN(array_copy_within)
{
	struct js_obj *o = js_to_obj(J, self);
	double len = js_length(J, js_from_obj(o)), to, from, end, count;

	to = js_index_arg(J, ARG(0), len, 0);
	from = js_index_arg(J, ARG(1), len, 0);
	end = js_index_arg(J, ARG(2), len, len);
	count = fmin(end - from, len - to);
	if (count > 0)
		move(J, o, from, to, count);
	return js_from_obj(o);
}

FN(array_at)
{
	struct js_obj *o = js_to_obj(J, self);
	double len = js_length(J, js_from_obj(o)), i = js_to_int(J, ARG(0));

	i = i < 0 ? i + len : i;
	return i >= 0 && i < len ? at(J, o, i) : JS_UNDEF;
}

static double
flatten(js *J, struct js_obj *to, struct js_obj *o, double at_, double depth,
    jsv f, jsv with)
{
	double len = js_length(J, js_from_obj(o)), i;

	for (i = 0; i < len; i++) {
		jsv v;

		if (!has(J, o, i))
			continue;
		v = at(J, o, i);
		if (f != JS_UNDEF) {
			jsv args[3] = { v, js_num(i), js_from_obj(o) };

			v = js_call(J, f, with, 3, args);
		}
		if (depth > 0 && js_is_array(J, v)) {
			if (depth > 2000)
				depth = 2000;
			at_ = flatten(J, to, js_obj(v), at_, depth - 1,
			    JS_UNDEF, JS_UNDEF);
		} else
			put_new(J, to, at_++, v);
	}
	return at_;
}

FN(array_flat)
{
	struct js_obj *o = js_to_obj(J, self), *r;

	if (J->callee->magic == 1) {
		need_fn(J, ARG(0));
		r = species(J, o, 0);
		flatten(J, r, o, 0, 1, a[0], ARG(1));
	} else {
		double depth = ARG(0) == JS_UNDEF ? 1 : js_to_int(J, a[0]);

		r = species(J, o, 0);
		flatten(J, r, o, 0, depth, JS_UNDEF, JS_UNDEF);
	}
	return js_from_obj(r);
}

/* Is a after b? */
static bool
after(js *J, jsv a, jsv b, jsv f)
{
	if (f == JS_HOLE) {				/* as numbers */
		double x, y;

		if (js_is_big(a))
			return js_big_compare(a, b) > 0;
		x = js_double(a);
		y = js_double(b);
		return x != x ? y == y : x > y || (x == 0 && y == 0 && signbit(
		    y) > signbit(x));
	}
	if (a == JS_UNDEF || b == JS_UNDEF)
		return a == JS_UNDEF && b != JS_UNDEF;
	if (f != JS_UNDEF) {
		jsv args[2] = { a, b };

		return js_to_num(J, js_call(J, f, JS_UNDEF, 2, args)) > 0;
	}
	return js_compare_text(J, a, b) > 0;
}

/* Two runs at a time become one, back and forth between two lists. */
void
js_sort(js *J, struct js_arr *x, jsv f)
{
	uint32_t n = x->n, width, i, a, b, k;
	struct js_arr *keys = NULL, *spare, *spare_keys = NULL;
	jsv *v, *t, *kv, *kt, *swap;

	if (n < 2)
		return;
	spare = js_arr_new(J, n);
	spare->n = spare->length = n;
	memcpy(spare->v, x->v, n * sizeof(jsv));
	if (f == JS_UNDEF) {
		/* They're compared as text: make it only once. */
		keys = js_arr_new(J, n);
		for (i = 0; i < n; i++)
			js_push(J, keys, x->v[i] == JS_UNDEF ? JS_UNDEF :
			    js_to_str(J, x->v[i]));
		spare_keys = js_arr_new(J, n);
		spare_keys->n = spare_keys->length = n;
		memcpy(spare_keys->v, keys->v, n * sizeof(jsv));
	}
	v = x->v;
	t = spare->v;
	kv = keys != NULL ? keys->v : v;
	kt = keys != NULL ? spare_keys->v : t;
	for (width = 1; width < n; width *= 2) {
		for (i = 0; i < n; i += 2 * width) {
			uint32_t mid = i + width < n ? i + width : n;
			uint32_t end = i + 2 * width < n ? i + 2 * width : n;

			a = i;
			b = mid;
			/* In order already? */
			if (mid < end && !after(J, kv[mid - 1], kv[mid], f)) {
				memcpy(t + i, v + i, (end - i) * sizeof(jsv));
				if (keys != NULL)
					memcpy(kt + i, kv + i, (end - i) *
					    sizeof(jsv));
				continue;
			}
			for (k = i; k < end; k++) {
				bool right = a >= mid || (b < end && after(J,
				    kv[a], kv[b], f));
				uint32_t from = right ? b++ : a++;

				t[k] = v[from];
				if (keys != NULL)
					kt[k] = kv[from];
			}
			js_tick(J);
		}
		swap = v; v = t; t = swap;
		if (keys != NULL) {
			swap = kv; kv = kt; kt = swap;
		} else {
			kv = v;
			kt = t;
		}
	}
	if (v != x->v)
		memcpy(x->v, v, n * sizeof(jsv));
	(void)*(volatile uint32_t *)&spare->n;
	if (keys != NULL) {
		(void)*(volatile uint32_t *)&keys->n;
		(void)*(volatile uint32_t *)&spare_keys->n;
	}
}

FN(array_sort)
{
	struct js_obj *o;
	struct js_arr *x;
	double len, i, count;

	if (ARG(0) != JS_UNDEF && !js_calls(a[0]))
		js_type_error(J, "The comparison function must be either a "
		    "function or undefined");
	o = js_to_obj(J, self);
	len = js_length(J, js_from_obj(o));
	x = js_arr_new(J, 0);
	for (i = 0; i < len; i++)
		if (J->callee->magic == 1 || has(J, o, i))
			js_push(J, x, at(J, o, i));
	js_sort(J, x, ARG(0));
	if (J->callee->magic == 1)
		return js_from_obj(x);
	count = x->n;
	for (i = 0; i < count; i++)
		put(J, o, i, x->v[(uint32_t)i]);
	for (; i < len; i++)
		if (has(J, o, i))
			drop(J, o, i);
	return js_from_obj(o);
}

static struct js_arr *
copy(js *J, struct js_obj *o)
{
	double len = js_length(J, js_from_obj(o)), i;
	struct js_arr *r;

	if (len > 4294967295.0)
		js_fail(J, P_RANGE_ERROR, "Invalid array length");
	r = js_arr_new(J, 0);
	for (i = 0; i < len; i++) {
		js_push(J, r, at(J, o, i));
		js_tick(J);
	}
	return r;
}

FN(array_to_reversed)
{
	struct js_arr *r = copy(J, js_to_obj(J, self));

	(void)n, (void)a;
	return array_reverse(J, js_from_obj(r), 0, NULL);
}

FN(array_to_spliced)
{
	struct js_arr *r = copy(J, js_to_obj(J, self));

	array_splice(J, js_from_obj(r), n, a);
	return js_from_obj(r);
}

FN(array_with)
{
	struct js_obj *o = js_to_obj(J, self);
	double len = js_length(J, js_from_obj(o)), i = js_to_int(J, ARG(0));
	struct js_arr *r;

	i = i < 0 ? i + len : i;
	if (i < 0 || i >= len)
		js_fail(J, P_RANGE_ERROR, "Invalid index : %.0f", i);
	r = copy(J, o);
	r->v[(uint32_t)i] = ARG(1);
	return js_from_obj(r);
}

/* ---- Iterators of arrays, maps, sets and text ---- */

struct js_iter *
js_iter_make(js *J, enum proto p, jsv of, int kind)
{
	struct js_iter *it = js_obj_make(J, OBJ_ITER, sizeof(*it),
	    J->protos[p]);

	it->of = of;
	it->extra = JS_UNDEF;
	it->kind = kind;
	it->what = (int)p;
	return it;
}

jsv
js_iter_new(js *J, enum proto p, jsv of, int kind)
{
	return js_from_obj(js_iter_make(J, p, of, kind));
}

static jsv
entry(js *J, jsv a, jsv b)
{
	struct js_arr *x = js_arr_new(J, 2);

	js_push(J, x, a);
	js_push(J, x, b);
	return js_from_obj(x);
}

bool
js_iter_step(js *J, struct js_iter *it, jsv *v)
{
	jsv of = it->of;

	if (of == JS_UNDEF)
		return false;
	switch (it->what) {
	case P_ARRAY_ITER: {
		double len = js_is(of, OBJ_TYPED) ? (double)js_typed_n(js_ptr(
		    of)) : js_length(J, of);

		if (it->at >= len)
			break;
		*v = it->kind == KEYS ? js_num(it->at) : at(J, js_obj(of),
		    it->at);
		if (it->kind == ENTRIES)
			*v = entry(J, js_num(it->at), *v);
		it->at++;
		return true;
	}
	case P_MAP_ITER: case P_SET_ITER: {
		struct js_map *m = js_ptr(of);
		struct js_entry *e = js_map_after(m, &it->at, it->seq);
		bool set = it->what == P_SET_ITER;

		if (e == NULL)
			break;
		it->at++;
		it->seq = e->seq;
		*v = it->kind == KEYS || (set && it->kind == VALUES) ? e->key :
		    it->kind == VALUES ? e->value : entry(J, e->key, set ?
		    e->key : e->value);
		return true;
	}
	case P_STRING_ITER: {
		const struct js_str *s = js_flat(J, of);
		uint32_t c, k = 1;

		if (it->at >= s->c.len)
			break;
		c = js_unit_at(s, it->at);
		if (c >= 0xd800 && c < 0xdc00 && it->at + 1 < s->c.len &&
		    (js_unit_at(s, it->at + 1) & 0xfc00) == 0xdc00)
			k = 2;
		*v = js_part(J, of, it->at, it->at + k);
		it->at += k;
		return true;
	}
	default:
		break;
	}
	it->of = JS_UNDEF;
	return false;
}

jsv
js_iter_next(js *J, jsv self, int n, jsv *a)
{
	jsv v = JS_UNDEF;
	bool more;

	(void)n, (void)a;
	if (!js_is(self, OBJ_ITER) || ((struct js_iter *)js_ptr(self))->what !=
	    J->callee->args)
		js_type_error(J, "next method called on incompatible receiver "
		    "%s", js_say(J, self));
	more = js_iter_step(J, js_ptr(self), &v);
	return js_result(J, more ? v : JS_UNDEF, !more);
}

FN(array_iter)
{
	return UNUSED, js_iter_new(J, P_ARRAY_ITER, js_from_obj(js_to_obj(J,
	    self)), J->callee->magic);
}

FN(return_self)
{
	(void)J, (void)n, (void)a;
	return self;
}

void
js_species(js *J, struct js_fn *c)
{
	static const struct js_def d = { "@@species", return_self, 0, DEF_GET,
	    0 };

	js_defs(J, (struct js_obj *)c, &d, 1);
}

static void
lib_array(js *J)
{
	static const struct js_def on_ctor[] = {
		{ "from", array_from, 1, 0, 0 },
		{ "isArray", array_is, 1, 0, 0 },
		{ "of", array_of, 0, 0, 0 },
		{ "@@species", return_self, 0, DEF_GET, 0 },
	}, on_proto[] = {
		{ "at", array_at, 1, 0, 0 },
		{ "concat", array_concat, 1, 0, 0 },
		{ "copyWithin", array_copy_within, 2, 0, 0 },
		{ "entries", array_iter, 0, 0, ENTRIES },
		{ "every", array_each, 1, 0, EVERY },
		{ "fill", array_fill, 1, 0, 0 },
		{ "filter", array_each, 1, 0, FILTER },
		{ "find", array_each, 1, 0, FIND },
		{ "findIndex", array_each, 1, 0, FIND_INDEX },
		{ "findLast", array_each, 1, 0, FIND_LAST },
		{ "findLastIndex", array_each, 1, 0, FIND_LAST_INDEX },
		{ "flat", array_flat, 0, 0, 0 },
		{ "flatMap", array_flat, 1, 0, 1 },
		{ "forEach", array_each, 1, 0, EACH },
		{ "includes", array_index, 1, 0, INCLUDES },
		{ "indexOf", array_index, 1, 0, INDEX },
		{ "join", array_join, 1, 0, 0 },
		{ "keys", array_iter, 0, 0, KEYS },
		{ "lastIndexOf", array_index, 1, 0, LAST },
		{ "map", array_each, 1, 0, MAP },
		{ "pop", array_pop, 0, 0, 0 },
		{ "push", array_push, 1, 0, 0 },
		{ "reduce", array_reduce, 1, 0, 0 },
		{ "reduceRight", array_reduce, 1, 0, 1 },
		{ "reverse", array_reverse, 0, 0, 0 },
		{ "shift", array_shift, 0, 0, 0 },
		{ "slice", array_slice, 2, 0, 0 },
		{ "some", array_each, 1, 0, SOME },
		{ "sort", array_sort, 1, 0, 0 },
		{ "splice", array_splice, 2, 0, 0 },
		{ "toLocaleString", array_join, 0, 0, 1 },
		{ "toReversed", array_to_reversed, 0, 0, 0 },
		{ "toSorted", array_sort, 1, 0, 1 },
		{ "toSpliced", array_to_spliced, 2, 0, 0 },
		{ "toString", array_text, 0, 0, 0 },
		{ "unshift", array_unshift, 1, 0, 0 },
		{ "values", array_iter, 0, 0, VALUES },
		{ "with", array_with, 2, 0, 0 },
	};
	static const char *const hidden[] = { "at", "copyWithin", "entries",
	    "fill", "find", "findIndex", "findLast", "findLastIndex", "flat",
	    "flatMap", "includes", "keys", "toReversed", "toSorted",
	    "toSpliced", "values" };
	static const struct { enum proto p; const char *name; } iters[] = {
	    { P_ARRAY_ITER, "Array Iterator" }, { P_MAP_ITER, "Map Iterator" },
	    { P_SET_ITER, "Set Iterator" }, { P_STRING_ITER,
	    "String Iterator" } };
	struct js_obj *p = J->protos[P_ARRAY], *h;
	struct js_fn *c = js_ctor(J, "Array", array_new, 1, P_ARRAY);
	int i;

	J->array_ctor = js_from_obj(c);
	js_defs(J, (struct js_obj *)c, on_ctor, COUNT(on_ctor));
	js_defs(J, p, on_proto, COUNT(on_proto));
	J->array_values = js_get_text(J, js_from_obj(p), "values");
	js_add(J, p, SYM(iterator), J->array_values, PW | PC);
	h = js_obj_make(J, OBJ_PLAIN, sizeof(*h), NULL);
	for (i = 0; i < COUNT(hidden); i++)
		js_def(J, h, js_atom_text(J, hidden[i], strlen(hidden[i])),
		    JS_TRUE, PW | PE | PC);
	js_add(J, p, SYM(unscopables), js_from_obj(h), PC);
	for (i = 0; i < COUNT(iters); i++) {
		struct js_fn *f = js_fn_new(J, js_iter_next, "next", 0);

		js_fn_ready(J, f);
		f->args = (uint16_t)iters[i].p;
		js_add(J, J->protos[iters[i].p], NAME(next), js_from_obj(f),
		    PW | PC);
		J->iter_next[i] = js_from_obj(f);
		tag(J, iters[i].p, iters[i].name);
	}
}

/* ---- Symbol, Boolean, Error ---- */

FN(symbol_new)
{
	(void)self;
	if (J->target != JS_UNDEF)
		js_type_error(J, "Symbol is not a constructor");
	return js_symbol(J, ARG(0) == JS_UNDEF ? JS_UNDEF : js_to_str(J, a[0]),
	    false);
}

static jsv
symbol_of(js *J, jsv v)
{
	if (js_is(v, OBJ_SYM))
		v = ((struct js_wrap *)js_ptr(v))->v;
	if (!js_is_sym(v))
		js_type_error(J, "%s is not a symbol", js_say(J, v));
	return v;
}

FN(symbol_for)
{
	jsv key = js_atom(J, js_to_str(J, ARG(0))), s;
	struct js_map *m;
	struct js_entry *e;

	(void)self;
	if (J->registry == JS_UNDEF)
		J->registry = js_from_obj(js_map_new(J, OBJ_MAP, P_MAP));
	m = js_ptr(J->registry);
	if ((e = js_map_find(J, m, key)) != NULL)
		return e->value;
	s = js_symbol(J, key, false);
	((struct js_sym *)js_ptr(s))->registered = key;
	js_map_set(J, m, key, s);
	return s;
}

FN(symbol_key_for)
{
	(void)self;
	if (!js_is_sym(ARG(0)))
		js_type_error(J, "%s is not a symbol", js_say(J, ARG(0)));
	return ((struct js_sym *)js_ptr(a[0]))->registered;
}

FN(symbol_text)
{
	return UNUSED, js_text(J, js_say(J, symbol_of(J, self)));
}

FN(symbol_value)
{
	return UNUSED, symbol_of(J, self);
}

FN(symbol_description)
{
	return UNUSED, ((struct js_sym *)js_ptr(symbol_of(J, self)))->text;
}

FN(boolean_new)
{
	jsv v = js_bool(js_truth(J, ARG(0)));
	struct js_wrap *w;

	(void)self;
	if (J->target == JS_UNDEF)
		return v;
	w = js_obj_make(J, OBJ_BOOL, sizeof(*w), js_proto_for(J, J->target,
	    P_BOOLEAN));
	w->v = v;
	return js_from_obj(w);
}

FN(boolean_value)
{
	jsv v = js_is(self, OBJ_BOOL) ? ((struct js_wrap *)js_ptr(self))->v :
	    self;

	(void)n, (void)a;
	if (!js_is_bool(v))
		js_type_error(J, "Boolean.prototype.valueOf requires that "
		    "'this' be a Boolean");
	return J->callee->magic ? js_to_str(J, v) : v;
}

FN(error_new)
{
	enum proto p = (enum proto)J->callee->magic;
	jsv target = J->target != JS_UNDEF ? J->target :
	    js_from_obj(J->callee), text, options;
	struct js_obj *o = js_obj_make(J, OBJ_ERROR, sizeof(*o),
	    js_proto_for(J, target, p));
	struct buf b = { 0 };
	int i = p == P_AGGREGATE_ERROR;
	jsv name;

	(void)self;
	text = ARG(i);
	if (text != JS_UNDEF)
		js_def(J, o, NAME(message), js_to_str(J, text), PW | PC);
	options = ARG(i + 1);
	if (js_is_obj(options) && js_has(J, js_obj(options), NAME(cause)))
		js_def(J, o, NAME(cause), js_get(J, options, NAME(cause)), PW |
		    PC);
	if (i == 1) {
		struct js_arr *all = js_arr_new(J, 0);
		struct js_walk w;
		jsv v;

		js_walk(J, &w, ARG(0));
		while (js_walk_next(J, &w, &v))
			js_push(J, all, v);
		js_def(J, o, NAME(errors), js_from_obj(all), PW | PC);
	}
	name = js_get(J, js_from_obj(o), NAME(name));
	if (js_is_str(name))
		js_buf_str(J, &b, name);
	if (text != JS_UNDEF && js_is_str(text)) {
		buf_str(&b, ": ");
		js_buf_str(J, &b, text);
	}
	js_stack_text(J, &b);
	js_def(J, o, NAME(stack), js_text_buf(J, &b), PW | PC);
	return js_from_obj(o);
}

FN(error_text)
{
	jsv name, text;

	(void)n, (void)a;
	if (!js_is_obj(self))
		js_type_error(J, "Error.prototype.toString requires that "
		    "'this' be a JSReceiver");
	name = js_get(J, self, NAME(name));
	name = name == JS_UNDEF ? js_text(J, "Error") : js_to_str(J, name);
	text = js_get(J, self, NAME(message));
	text = text == JS_UNDEF ? NAME(empty) : js_to_str(J, text);
	if (js_len(name) == 0)
		return text;
	if (js_len(text) == 0)
		return name;
	return js_join(J, js_join(J, name, js_text(J, ": ")), text);
}

FN(error_is)
{
	(void)J, (void)self;
	return js_bool(js_is(ARG(0), OBJ_ERROR));
}

FN(error_capture)
{
	struct buf b = { 0 };

	(void)self;
	if (js_is_obj(ARG(0))) {
		js_buf_str(J, &b, js_is(a[0], OBJ_ERROR) ? error_text(J, a[0],
		    0, NULL) : js_text(J, "Error"));
		js_stack_text(J, &b);
		js_def(J, js_obj(a[0]), NAME(stack), js_text_buf(J, &b), PW |
		    PC);
	}
	return JS_UNDEF;
}

static void
lib_small(js *J)
{
	static const struct js_def on_symbol[] = {
		{ "for", symbol_for, 1, 0, 0 },
		{ "keyFor", symbol_key_for, 1, 0, 0 },
	}, symbol_proto[] = {
		{ "toString", symbol_text, 0, 0, 0 },
		{ "valueOf", symbol_value, 0, 0, 0 },
		{ "description", symbol_description, 0, DEF_GET, 0 },
	}, boolean_proto[] = {
		{ "toString", boolean_value, 0, 0, 1 },
		{ "valueOf", boolean_value, 0, 0, 0 },
	}, error_proto[] = {
		{ "toString", error_text, 0, 0, 0 },
	}, on_error[] = {
		{ "captureStackTrace", error_capture, 2, 0, 0 },
		{ "isError", error_is, 1, 0, 0 },
	};
	static const char *const syms[] = {
#define N(x) #x,
		JS_SYMBOLS(N)
#undef N
	}, *const errors[] = { "Error", "TypeError", "RangeError",
	    "SyntaxError", "ReferenceError", "EvalError", "URIError",
	    "AggregateError" };
	struct js_fn *c = js_ctor(J, "Symbol", symbol_new, 0, P_SYMBOL),
	    *first;
	int i;

	js_defs(J, (struct js_obj *)c, on_symbol, COUNT(on_symbol));
	js_defs(J, J->protos[P_SYMBOL], symbol_proto, COUNT(symbol_proto));
	for (i = 0; i < S_COUNT; i++)
		js_def(J, (struct js_obj *)c, js_atom_text(J, syms[i],
		    strlen(syms[i])), J->syms[i], 0);
	first = js_fn_new(J, symbol_value, "[Symbol.toPrimitive]", 1);
	js_def(J, J->protos[P_SYMBOL], SYM(toPrimitive), js_from_obj(first),
	    PC);
	tag(J, P_SYMBOL, "Symbol");
	js_ctor(J, "Boolean", boolean_new, 1, P_BOOLEAN);
	js_defs(J, J->protos[P_BOOLEAN], boolean_proto, COUNT(boolean_proto));
	for (i = 0; i < COUNT(errors); i++) {
		enum proto p = (enum proto)(P_ERROR + i);

		c = js_ctor(J, errors[i], error_new, i == 7 ? 2 : 1, p);
		c->magic = (uint8_t)p;
		js_def(J, J->protos[p], NAME(name), js_text(J, errors[i]), PW |
		    PC);
		js_def(J, J->protos[p], NAME(message), NAME(empty), PW | PC);
		if (i == 0) {
			first = c;
			js_defs(J, J->protos[p], error_proto,
			    COUNT(error_proto));
			js_defs(J, (struct js_obj *)c, on_error,
			    COUNT(on_error));
			js_def(J, (struct js_obj *)c, js_atom_text(J,
			    "stackTraceLimit", 15), js_num(20), PW | PE | PC);
		} else
			js_set_proto(J, (struct js_obj *)c, (struct js_obj *)
			    first);
	}
}

/* ---- Functions that aren't in anything ---- */

FN(eval)
{
	size_t len;
	const char *s;

	(void)self;
	if (!js_is_str(ARG(0)))
		return ARG(0);
	may_eval(J);
	s = js_utf8(J, a[0], &len);
	return js_eval_in(J, s, len, js_ptr(J->eval_out));
}

/* What eval(...) is made into: the function that it was, one that has all
 * variables there, and the arguments */
FN(direct)
{
	size_t len;
	const char *s;

	(void)self;
	if (a[0] != J->eval_fn)
		return js_call(J, a[0], JS_UNDEF, n - 2, a + 2);
	if (!js_is_str(ARG(2)))
		return ARG(2);
	may_eval(J);
	s = js_utf8(J, a[2], &len);
	return js_eval_in(J, s, len, js_ptr(a[1]));
}

static const char *const uri_kept[] = {
	/* Component, and all */
	"-_.!~*'()", "-_.!~*'();/?:@&=+$,#", "@*_+-./",
};

FN(encode)
{
	jsv v = js_to_str(J, ARG(0));
	const struct js_str *s = js_flat(J, v);
	const char *kept = uri_kept[J->callee->magic];
	struct buf b = { 0 };
	uint32_t i;

	(void)self;
	for (i = 0; i < s->c.len; i++) {
		uint32_t c = js_unit_at(s, i);
		struct buf u = { 0 };
		size_t k;

		if (c < 128 && c > 0 && (is_alpha((int)c) || is_digit((int)c)
		    || strchr(kept, (int)c) != NULL)) {
			buf_char(&b, (char)c);
			continue;
		}
		if (J->callee->magic == 2) {		/* escape() */
			buf_printf(&b, c < 256 ? "%%%02X" : "%%u%04X", c);
			continue;
		}
		if (c >= 0xd800 && c < 0xe000) {
			uint32_t d = i + 1 < s->c.len ? js_unit_at(s, i + 1) :
			    0;

			if (c >= 0xdc00 || (d & 0xfc00) != 0xdc00) {
				buf_free(&b);
				js_fail(J, P_URI_ERROR, "URI malformed");
			}
			c = 0x10000 + ((c & 0x3ff) << 10) + (d & 0x3ff);
			i++;
		}
		if (c == 0)
			buf_char(&u, '\0');
		else
			buf_utf8(&u, c);
		for (k = 0; k < u.n; k++)
			buf_printf(&b, "%%%02X", (uint8_t)u.p[k]);
		buf_free(&u);
	}
	return js_text_buf(J, &b);
}

FN(decode)
{
	jsv v = js_to_str(J, ARG(0)), r;
	const struct js_str *s = js_flat(J, v);
	uint16_t *out = xmalloc((s->c.len + 1) * sizeof(*out));
	size_t len = 0;
	uint32_t i;
	int magic = J->callee->magic;

	(void)self;
	for (i = 0; i < s->c.len; i++) {
		uint32_t c = js_unit_at(s, i), from = i, k, more, all;
		uint8_t bytes[4];
#define HEX(at) (js_unit_at(s, at) < 128 ? hex_digit((int)js_unit_at(s, at)) \
	: -1)

		if (c != '%') {
			out[len++] = (uint16_t)c;
			continue;
		}
		if (magic == 2) {			/* unescape() */
			uint32_t count = 2, d = 0;

			if (i + 5 < s->c.len && js_unit_at(s, i + 1) == 'u') {
				count = 4;
				i++;
			}
			for (k = 1; k <= count && i + k < s->c.len && HEX(i +
			    k) >= 0; k++)
				d = d * 16 + (uint32_t)HEX(i + k);
			if (k <= count) {
				i = from;
				out[len++] = '%';
			} else {
				out[len++] = (uint16_t)d;
				i += count;
			}
			continue;
		}
		more = 1;
		for (k = 0; k < more; k++) {
			if (i + 2 >= s->c.len + 0u + (i + 2 == s->c.len - 1 ?
			    1 : 0) && i + 2 > s->c.len - 1)
				goto bad;
			if (js_unit_at(s, i) != '%' || HEX(i + 1) < 0 ||
			    HEX(i + 2) < 0)
				goto bad;
			bytes[k] = (uint8_t)(HEX(i + 1) * 16 + HEX(i + 2));
			i += 3;
			if (k == 0) {
				more = bytes[0] < 0x80 ? 1 : bytes[0] >> 5 ==
				    6 ? 2 : bytes[0] >> 4 == 14 ? 3 : bytes[0]
				    >> 3 == 30 ? 4 : 0;
				if (more == 0 || i + (more - 1) * 3 >
				    s->c.len)
					goto bad;
			}
		}
		if (!utf8_valid((const char *)bytes, more))
			goto bad;
		{
			const char *q = (const char *)bytes;

			all = more == 1 ? bytes[0] : utf8_get(&q, q + more);
		}
		i--;
		if (magic == 1 && all < 128 && strchr(";/?:@&=+$,#", (int)all)
		    != NULL && all != 0) {
			for (k = from; k <= i; k++)
				out[len++] = (uint16_t)js_unit_at(s, k);
			continue;
		}
		if (all > 0xffff) {
			out[len++] = (uint16_t)(0xd7c0 + (all >> 10));
			all = 0xdc00 | (all & 0x3ff);
		}
		out[len++] = (uint16_t)all;
	}
	{
		uint16_t *kept = js_bytes(J, len * 2 + 2);

		memcpy(kept, out, len * 2);
		free(out);
		r = js_units(J, kept, len);
	}
	return r;
bad:
	free(out);
	js_fail(J, P_URI_ERROR, "URI malformed");
}

static void
lib_global(js *J)
{
	static const struct js_def fns[] = {
		{ "eval", eval, 1, 0, 0 },
		{ "encodeURIComponent", encode, 1, 0, 0 },
		{ "encodeURI", encode, 1, 0, 1 },
		{ "escape", encode, 1, 0, 2 },
		{ "decodeURIComponent", decode, 1, 0, 0 },
		{ "decodeURI", decode, 1, 0, 1 },
		{ "unescape", decode, 1, 0, 2 },
	};
	static const struct js_def iter[] = {
		{ "@@iterator", return_self, 0, 0, 0 },
	}, async_iter[] = {
		{ "@@asyncIterator", return_self, 0, 0, 0 },
	};

	js_defs(J, J->global, fns, COUNT(fns));
	J->eval_fn = js_get_text(J, js_from_obj(J->global), "eval");
	J->eval_out = js_from_obj(js_eval_out(J));
	J->direct_fn = js_from_obj(js_fn_new(J, direct, "eval", 0));
	js_defs(J, J->protos[P_ITERATOR], iter, 1);
	js_defs(J, J->protos[P_ASYNC_ITERATOR], async_iter, 1);
	js_def(J, J->global, js_atom_text(J, "globalThis", 10), js_from_obj(
	    J->global), PW | PC);
	js_def(J, J->global, NAME(undefined), JS_UNDEF, 0);
	js_def(J, J->global, js_atom_text(J, "NaN", 3), JS_NAN, 0);
	js_def(J, J->global, js_atom_text(J, "Infinity", 8), js_num(INFINITY),
	    0);
}

void
js_lib(js *J)
{
	static const struct { const char *name; uint8_t quick; } quick[] = {
		{ "floor", Q_FLOOR }, { "ceil", Q_CEIL }, { "trunc", Q_TRUNC },
		{ "round", Q_ROUND }, { "sqrt", Q_SQRT }, { "abs", Q_ABS },
		{ "fround", Q_FROUND }, { "min", Q_MIN }, { "max", Q_MAX },
		{ "imul", Q_IMUL },
	};
	static const struct { enum proto p, up; } ups[] = {
		{ P_ARRAY_ITER, P_ITERATOR }, { P_MAP_ITER, P_ITERATOR },
		{ P_SET_ITER, P_ITERATOR }, { P_STRING_ITER, P_ITERATOR },
		{ P_REGEXP_ITER, P_ITERATOR }, { P_GENERATOR, P_ITERATOR },
		{ P_ITER_HELPER, P_ITERATOR }, { P_WRAP_ITER, P_ITERATOR },
		{ P_ASYNC_GEN, P_ASYNC_ITERATOR }, { P_GEN_FN, P_FUNCTION },
		{ P_ASYNC_FN, P_FUNCTION }, { P_ASYNC_GEN_FN, P_FUNCTION },
		{ P_TYPE_ERROR, P_ERROR }, { P_RANGE_ERROR, P_ERROR },
		{ P_SYNTAX_ERROR, P_ERROR }, { P_REFERENCE_ERROR, P_ERROR },
		{ P_EVAL_ERROR, P_ERROR }, { P_URI_ERROR, P_ERROR },
		{ P_AGGREGATE_ERROR, P_ERROR },
	};
	struct js_obj *o;
	struct js_fn *f;
	struct js_arr *arr;
	struct js_wrap *w;
	int i;

	o = js_obj_make(J, OBJ_PLAIN, sizeof(*o), NULL);
	J->protos[P_OBJECT] = o;
	f = js_obj_make(J, OBJ_FN, sizeof(*f), o);
	f->native = function_none;
	f->data = JS_UNDEF;
	f->name = NAME(empty);
	f->c.flags |= OBJ_CALLS | OBJ_LAZY;
	J->protos[P_FUNCTION] = (struct js_obj *)f;
	arr = js_obj_make(J, OBJ_ARRAY, sizeof(*arr), o);
	arr->c.flags |= OBJ_ODD;
	J->protos[P_ARRAY] = (struct js_obj *)arr;
	w = js_obj_make(J, OBJ_STR, sizeof(*w), o);
	w->c.flags |= OBJ_ODD;
	w->v = NAME(empty);
	J->protos[P_STRING] = (struct js_obj *)w;
	w = js_obj_make(J, OBJ_NUM, sizeof(*w), o);
	w->v = js_num(0);
	J->protos[P_NUMBER] = (struct js_obj *)w;
	w = js_obj_make(J, OBJ_BOOL, sizeof(*w), o);
	w->v = JS_FALSE;
	J->protos[P_BOOLEAN] = (struct js_obj *)w;
	for (i = 0; i < P_COUNT; i++)
		if (J->protos[i] == NULL)
			J->protos[i] = js_obj_new(J, P_OBJECT);
	for (i = 0; i < COUNT(ups); i++)
		js_set_proto(J, J->protos[ups[i].p], J->protos[ups[i].up]);
	for (i = 0; i < 9; i++)
		js_set_proto(J, J->protos[P_TYPED_FIRST + i], J->protos[
		    P_TYPED]);
	js_set_proto(J, J->protos[P_TYPED_FIRST + 9], J->protos[P_TYPED]);
	js_set_proto(J, J->protos[P_TYPED_FIRST + 10], J->protos[P_TYPED]);
	J->global = js_obj_new(J, P_OBJECT);
	J->lexical = js_obj_make(J, OBJ_PLAIN, sizeof(*o), NULL);
	lib_object(J);
	lib_function(J);
	lib_array(J);
	lib_small(J);
	lib_reflect(J);
	js_lib_num(J);
	js_lib_text(J);
	js_lib_regexp(J);
	js_lib_more(J);
	{
		static const struct js_def group = { "groupBy", object_group,
		    2, 0, 1 };

		js_defs(J, js_obj(js_get_text(J, js_from_obj(J->global),
		    "Map")), &group, 1);
	}
	js_lib_async(J);
	js_lib_date(J);
	/* After everything else, since it needs an ordinary generator */
	js_add(J, J->protos[P_GEN_FN], NAME(prototype), js_from_obj(
	    J->protos[P_GENERATOR]), PC);
	js_add(J, J->protos[P_GENERATOR], NAME(constructor), js_from_obj(
	    J->protos[P_GEN_FN]), PC);
	js_add(J, J->protos[P_ASYNC_GEN_FN], NAME(prototype), js_from_obj(
	    J->protos[P_ASYNC_GEN]), PC);
	js_add(J, J->protos[P_ASYNC_GEN], NAME(constructor), js_from_obj(
	    J->protos[P_ASYNC_GEN_FN]), PC);
	lib_global(J);
	for (i = 0; i < COUNT(quick); i++)
		((struct js_fn *)js_ptr(js_get_text(J, js_get_text(J,
		    js_from_obj(J->global), "Math"), quick[i].name)))->quick =
		    quick[i].quick;
	((struct js_fn *)js_ptr(js_get_text(J, js_from_obj(J->protos[
	    P_STRING]), "charCodeAt")))->quick = Q_CODE_AT;
}
