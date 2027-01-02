/* SPDX-License-Identifier: 0BSD */
/* A page as a tree. */
#ifndef DOM_H
#define DOM_H

#include "base.h"

#define TAGS(T) \
	T(a) T(abbr) T(address) T(area) T(article) T(aside) T(audio) T(b) \
	T(base) T(basefont) T(bdi) T(bdo) T(bgsound) T(big) T(blockquote) \
	T(body) T(br) T(button) T(canvas) T(caption) T(center) T(cite) T(code) \
	T(col) T(colgroup) T(data) T(datalist) T(dd) T(del) T(details) T(dfn) \
	T(dialog) T(dir) T(div) T(dl) T(dt) T(em) T(embed) T(fieldset) \
	T(figcaption) T(figure) T(font) T(footer) T(form) T(frame) T(frameset) \
	T(h1) T(h2) T(h3) T(h4) T(h5) T(h6) T(head) T(header) T(hgroup) T(hr) \
	T(html) T(i) T(iframe) T(img) T(input) T(ins) T(kbd) T(label) \
	T(legend) T(li) T(link) T(main) T(map) T(mark) T(marquee) T(menu) \
	T(meta) T(meter) T(nav) T(nobr) T(noembed) T(noframes) T(noscript) \
	T(object) T(ol) T(optgroup) T(option) T(output) T(p) T(param) \
	T(picture) T(plaintext) T(pre) T(progress) T(q) T(rp) T(rt) T(ruby) \
	T(s) T(samp) T(script) T(search) T(section) T(select) T(slot) \
	T(small) T(source) T(span) T(strike) T(strong) T(style) T(sub) \
	T(summary) T(sup) T(svg) T(table) T(tbody) T(td) T(template) \
	T(textarea) T(tfoot) T(th) T(thead) T(time) T(title) T(tr) T(track) \
	T(tt) T(u) T(ul) T(var) T(video) T(wbr) T(xmp)

enum tag {
	TAG_OTHER,
#define T(name) TAG_##name,
	TAGS(T)
#undef T
	TAG_COUNT
};

struct attr {
	const char *name;		/* interned */
	const char *value;
};

struct style;
struct box;
struct picture;

enum node_type {
	NODE_ROOT, NODE_ELEMENT, NODE_TEXT,
	/* Only with scripts */
	NODE_COMMENT, NODE_FRAGMENT,
};
/* What's over the page */
enum { OVER_POPOVER = 1, OVER_MODAL };
enum { SPACE_HTML, SPACE_SVG, SPACE_MATH, SPACE_OTHER };

enum { LOOK_MARKER, LOOK_HINT, LOOK_CHOSEN, LOOK_LETTER,
    LOOK_BAR, LOOKS };

struct node {
	enum node_type type;
	enum tag tag;
	const char *name;		/* interned */
	const char *id;			/* interned, or NULL */
	const char **classes;		/* interned */
	struct attr *attrs;
	int nclasses, nattrs;
	struct node *parent, *first, *next;
	/* A tree shown instead of what's in it */
	struct node *shadow;
	/* What's in the host itself goes into <slot>s of the shadow tree: where
	 * it is now, the next one in there, and for a slot its first one. Only
	 * between slots_fill() and slots_clear() */
	struct node *slot, *slotted, *slot_next;
	struct style *style, *before, *after;
	/* When its style was looked at the last time, and when it was made. 0:
	 * it doesn't fit any more. The hash is of what it's made from. */
	uint32_t styled, remade;
	uint64_t made_from;
	const struct style *like;	/* its style is the same as this one,
					 * see make(); or NULL */
	uint8_t marked;			/* other rules can fit: REACH_ITSELF, or
					 * REACH_INSIDE for what's in it, too */
	bool below;			/* something that's shown in it has to
					 * be looked at: see node_look() */
	uint8_t asked;			/* ASKED_...: what rules wanted to know
					 * when they were tried here */
	uint32_t had;			/* :has() can have another answer now:
					 * see reach_up() */
	int index;			/* its place among elements around it */
	/* It's shown over all of the page: the later, the higher. */
	unsigned over;
	uint8_t space;			/* SPACE_SVG and so on */
	uint8_t over_kind;		/* OVER_POPOVER and so on */
	bool dark;			/* the color scheme, from here on */
	bool open;			/* <details> */
	bool pic_failed;
	bool pic_own;			/* the picture is an <svg> here */
	bool pic_listed;		/* page->svgs has it */
	bool own_attrs;			/* no other has the same list */
	bool counted;			/* the index of what's in it is right */
	bool ran;			/* a <script> that has begun */
	bool styled_by_script;		/* its style="", as el.style says */
	bool in_order;			/* a <script> that waits its turn */
	bool held;			/* there's other room in it now */
	bool custom;			/* scripts want to know about it */
	bool wheels;			/* and when the wheel is turned there */
	bool in_focus;			/* only while marks_extra() looks */
	bool hovered, pressed, focused;	/* for :hover and the like */
	bool moves;			/* it has transitions or animations */
	bool picked, listed;		/* an <option>: chosen; its <select>
					 * knows it */
	struct box *box;		/* its first one */
	/* In which run of the layout it got that, or others inside did; and if
	 * nothing in there is different since then: see boxes_make() */
	uint32_t laid;
	bool same;
	struct node *last, *prev;
	const char *text;		/* of texts, comments and <svg> */
	size_t text_len;
	struct node *host;		/* back from the shadow tree */
	struct style *backdrop;		/* of what's behind what's over the
					 * page */
	struct style *looks[LOOKS];	/* of some parts, or NULL */
	float hold_w, hold_h;		/* how much room there was in it, for
					 * what asks, or -1 */
	struct node *form;		/* that a field belongs to */
	/* What the user did */
	struct field *field;
	float scroll_x, scroll_y;	/* what's in it */
	/* For pictures */
	struct picture *pic;
	const char *pic_url;		/* asked for */
	const char *pic_other;		/* the file its parts are in */
	const char *pic_said;		/* its colors, from the style */
	/* For scripts */
	void *js;			/* what they see of it */
	const char *nonce;		/* hidden from others, or NULL */
	struct node *inside;		/* of a <template> */
	struct node *added;		/* style sheets that scripts have
					 * added to this tree */
	const char *space_name;		/* of another one, or NULL */
};

struct doc {
	struct arena arena;
	struct node *root, *html, *head, *body;
	char *url, *base;
	const char *title;
	const char *refresh;		/* of <meta http-equiv=refresh> */
	uint32_t laid;			/* the run of the layout */
	bool quirks;
	bool no_style_attrs;		/* the site's policy forbids them */
	bool tight;			/* no room for letters below pictures */
	bool scripts;			/* they'll run: keep all of it */
	int nodes;
	int shadows;			/* how many there have been */
	unsigned overs;
	struct node **slots;		/* that have something in them */
	int nslots, slots_room;
	bool slots_full;		/* slots_fill() was the last one */
	bool slots_new;			/* not looked at since then */
	bool named;			/* a form or picture has had a name */
	struct called **called;		/* who has which id, see node_called */
	size_t ncalled, called_room;
};

/* The text has to be UTF-8, and stay for as long as the document does. */
struct doc *html_parse(const char *text, size_t n, const char *url,
    bool scripts);
/* The same for a part of a page, as it would be read inside of that element.
 * It comes in a NODE_FRAGMENT, and the text needn't stay. */
struct node *html_part(struct doc *d, const struct node *in, const char *text,
    size_t n);
/* A whole page of its own, but in the same memory. Returns its root. */
struct node *html_other(struct doc *d, const char *text, size_t n);
/* Back to text */
void html_write(const struct node *n, struct buf *out, bool only_inside);
/* With one more attribute, "-look", where "more" has something to say */
void html_write_more(const struct node *n, struct buf *out, void (*more)(
    const struct node *, struct buf *));
void doc_free(struct doc *d);
/* What it's written in, going by the header, a mark or a <meta>, as UTF-8 */
char *html_utf8(const char *data, size_t n, const char *charset, size_t *len);

const char *node_attr(const struct node *n, const char *name);	/* or NULL */
/* The first one in the document with that id, which has to be interned */
struct node *node_called(struct doc *d, const char *id);
struct node *node_next(const struct node *n, const struct node *within);
struct node *node_after(const struct node *n, const struct node *within);
					/* the next that isn't inside of n */
/* The same, but into shadow trees, too */
struct node *node_next_all(const struct node *n, const struct node *within);
/* The same as it's shown: shadow trees in place of what's in their hosts, and
 * that in its slots */
struct node *flat_next(const struct node *n, const struct node *within);
struct node *flat_past(const struct node *n, const struct node *within);
/* Its style has to be looked at: those around it know the way then. */
void node_look(struct node *n);
struct node *flat_up(const struct node *n);
static inline struct node *
flat_first(const struct node *n)
{
	return n->shadow != NULL ? n->shadow->first : n->slotted != NULL ?
	    n->slotted : n->first;
}
static inline struct node *
flat_beside(const struct node *n)
{
	return n->slot != NULL ? n->slot_next : n->next;
}
void slots_fill(struct doc *d);
void slots_clear(struct doc *d);	/* before the tree changes */
struct node *node_find(struct node *within, enum tag tag);
struct node *node_up(struct node *n, enum tag tag);	/* n or one around it */
void node_text(const struct node *n, struct buf *out);
bool node_is_block(enum tag t);
/* All of these are in the document's memory. */
struct node *node_new(struct doc *d, enum node_type type);
struct node *node_element(struct doc *d, const char *name, int space);
struct node *node_copy(struct doc *d, const struct node *n, bool all);
/* Put it in front of another one, or with NULL at the end. */
void node_put(struct node *to, struct node *n, struct node *before);
void node_take(struct node *n);			/* out of the tree */
/* The value has to stay; NULL takes it away. The name is interned. */
void node_set(struct doc *d, struct node *n, const char *name,
    const char *value);
void node_count(struct node *n);		/* make the indexes right */

#endif
