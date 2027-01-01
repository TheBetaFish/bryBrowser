/* SPDX-License-Identifier: 0BSD */
/* What the files that connect scripts with a page know of each other */
#ifndef JSDOM_H
#define JSDOM_H

#include "js.h"
#include "world.h"

/* What web.js gives back: what it does for the browser */
#define HOOKS(H) \
	H(fire) H(tick) H(error) H(dom_error) H(rejected) H(mutated) \
	H(connected) H(disconnected) H(attribute) H(create) H(fetched) \
	H(popped) H(media) H(handler) H(slots) H(laid) H(stored) \
	H(told) H(flowed) H(played) \
	H(filmed) H(sounded) H(refused)
enum hook {
#define H(x) HOOK_##x,
	HOOKS(H)
#undef H
	HOOK_COUNT
};

enum {			/* prototypes that aren't of an HTML element */
	PROTO_TEXT = TAG_COUNT, PROTO_COMMENT, PROTO_DOCUMENT, PROTO_FRAGMENT,
	PROTO_SHADOW, PROTO_ELEMENT, PROTO_UNKNOWN, PROTO_SVG, PROTO_SVG_TOP, PROTO_SVG_KINDS,
	PROTO_CUSTOM, PROTO_NODES, PROTO_ELEMENTS, PROTO_STYLE,
	PROTO_GROUP, PROTO_COUNT
};

struct script {
	struct script *next;
	struct node *node;
	struct entry *entry;		/* or NULL, if it's in the page */
	struct js_module *module;
	char *url;
	const char *text;		/* of a worker, or NULL */
	size_t len;
	enum { RUN_NOW, RUN_LATER, RUN_ANY } how;	/* in order; after the
							 * page; when it's
							 * there */
	bool is_module, begun, done;
};

struct ask {				/* fetch() */
	struct ask *next;
	struct world *w;
	int id;
	struct request *r;		/* what's under way */
	bool blind;			/* the page may not see it */
	bool flows;			/* it has begun, and more is to come */
};

struct wait {				/* modules that are being loaded */
	struct wait *next;
	struct js_module *module;
	struct entry *entry;
};

struct blob { struct blob *next; char *url, *data; };

struct world {
	js *J;
	struct page *p;
	struct doc *d;
	jsv protos[PROTO_COUNT];
	jsv hooks[HOOK_COUNT];
	struct js_arr *wraps;		/* all that scripts have seen */
	unsigned version;		/* goes up when the tree changes */
	struct script *scripts;
	struct node *current;		/* the script that runs */
	struct ask *asks;
	int asked;
	struct wait *waits;
	struct blob *blobs;
	struct { const char *text; struct query *q; } queries[64];
	int query_at;
	struct { const char *id; struct node *n; } ids[256];
	enum { READ_LOADING, READ_THERE, READ_DONE } ready;
	int64_t wake;			/* for timers, or 0 */
	int deep;			/* scripts within scripts */
	bool watching, customs, looking;
	bool dead;
	const char *why;
	const char *nonce;		/* of a script that may run, or NULL:
					 * what it imports may, too */
	struct canvas **canvas;
	int ncanvas;
};

static inline struct world *world_of(js *J) { return J->host; }

/* jsdom.c */
extern const struct js_host_class node_class, style_class, looks_class,
    list_class;
/* A place in a text, from bytes to what scripts count, and back */
double text_units(const char *s, size_t n);
size_t text_bytes(const char *s, size_t n, double units);
jsv dom_wrap(struct world *w, struct node *n);	/* or null */
struct node *dom_node(js *J, jsv v);		/* or NULL */
struct node *dom_self(js *J, jsv v);		/* throws */
_Noreturn void dom_fail(struct world *w, const char *name, const char *why);
void dom_film(struct world *w, struct node *n);	/* it was there first */
bool dom_connected(const struct world *w, const struct node *n);
void dom_changed(struct world *w);		/* the page has to be styled */
const char *dom_keep(struct world *w, jsv v, size_t *n);
void dom_attr(struct world *w, struct node *n, const char *name,
    const char *value);
void dom_install(struct world *w, struct js_obj *to);	/* its functions */
void dom_lib(struct world *w, int n, jsv *a);		/* and prototypes */

/* world.c */
jsv world_hook(struct world *w, enum hook h, int n, jsv *a);
void world_script(struct world *w, struct node *n, bool parsed);
/* Are they of the same site? */
void world_install(struct world *w, struct js_obj *to);
/* Call it and tell what went wrong; only for what's called by the browser */
bool world_call(struct world *w, jsv (*f)(js *J, void *with), void *with,
    jsv *result);

#endif
