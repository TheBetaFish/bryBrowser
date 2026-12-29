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

enum node_type { NODE_ROOT, NODE_ELEMENT, NODE_TEXT };

struct node {
	enum node_type type;
	enum tag tag;
	const char *name;		/* interned */
	struct attr *attrs;
	int nattrs;
	const char *id;			/* interned, or NULL */
	const char **classes;		/* interned */
	int nclasses;
	const char *text;		/* of NODE_TEXT */
	size_t text_len;
	struct node *parent, *first, *last, *next, *prev;
	struct style *style, *before, *after;
	struct box *box;		/* its first one */
	struct node *form;		/* that a field belongs to */
	/* What the user did */
	struct field *field;
	float scroll_x, scroll_y;	/* what's in it */
	bool open;			/* <details> */
	/* For pictures */
	struct picture *pic;
	const char *pic_url;		/* asked for */
	bool pic_failed;
	const char *pic_other;		/* the file its parts are in */
	const char *pic_said;		/* its colors, from the style */
	bool pic_own;			/* the picture is an <svg> here */
	int index;			/* its place among elements around it */
};

struct doc {
	struct arena arena;
	struct node *root, *html, *head, *body;
	char *url, *base;
	const char *title;
	const char *refresh;		/* of <meta http-equiv=refresh> */
	bool quirks;
	int nodes;
};

/* The text has to be UTF-8, and stay for as long as the document does. */
struct doc *html_parse(const char *text, size_t n, const char *url);
void doc_free(struct doc *d);
/* What it's written in, going by the header, a mark or a <meta>, as UTF-8 */
char *html_utf8(const char *data, size_t n, const char *charset, size_t *len);

const char *node_attr(const struct node *n, const char *name);	/* or NULL */
struct node *node_next(const struct node *n, const struct node *within);
struct node *node_find(struct node *within, enum tag tag);
struct node *node_up(struct node *n, enum tag tag);	/* n or one around it */
void node_text(const struct node *n, struct buf *out);
bool node_is_block(enum tag t);

#endif
