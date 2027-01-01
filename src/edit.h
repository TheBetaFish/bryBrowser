/* SPDX-License-Identifier: 0BSD */
/* Text that the user can change, in pages and in the bar on top; and what else
 * can be in a form */
#ifndef EDIT_H
#define EDIT_H

#include "css.h"
#include "shape.h"

struct edit {
	struct buf text;
	size_t at, from;		/* what's between them is selected */
	float scroll;			/* to the right, or down with lines */
	bool lines, secret;
};

void edit_set(struct edit *e, const char *text);
void edit_free(struct edit *e);
/* Put this in place of what's selected. */
void edit_put(struct edit *e, const char *s, size_t n);
char *edit_selected(const struct edit *e);	/* or NULL */
/* False if the key isn't for text. With lines, w is how wide they are. */
bool edit_key(struct edit *e, int key, int plain, unsigned mods, float w,
    const struct style *st, bool *changed);
/* The mouse is at x, y in the text's part. More: keep what's selected. */
void edit_click(struct edit *e, float x, float y, float w, float h,
    const struct style *st, bool more, int clicks);
/* Scroll so that the cursor can be seen. */
void edit_show(struct edit *e, float w, float h, const struct style *st);
extern const struct style *edit_hint;	/* for the hint, or NULL */
void edit_draw(struct image *im, const struct edit *e, float x, float y,
    float w, float h, const struct style *st, uint32_t color, uint32_t chosen,
    bool cursor, const char *hint, uint32_t hint_color);

/* ---- Fields in pages ---- */

struct field {
	struct edit edit;
	bool checked;
	struct node *option;	/* of a <select> */
	bool changed;		/* by the user or a script, so that value="" is
				 * no longer what counts */
	bool typed;		/* since it has the focus */
};

enum field_kind {
	FIELD_NONE, FIELD_TEXT, FIELD_AREA, FIELD_CHECK, FIELD_RADIO,
	FIELD_SELECT, FIELD_BUTTON, FIELD_SUBMIT, FIELD_RESET, FIELD_FILE,
	FIELD_IMAGE, FIELD_HIDDEN, FIELD_RANGE, FIELD_COLOR,
};

enum field_kind field_kind(const struct node *n);
struct field *field_get(struct node *n);	/* made when it's needed */
void field_free(struct node *n);
const char *field_label(struct node *n, struct arena *a);	/* of a button */
/* The text of an option of a <select> */
char *option_text(const struct node *n);
struct node *option_next(struct node *select, struct node *after);
/* There can be several with <select multiple>. */
bool option_picked(struct node *select, const struct node *option);
void option_pick(struct node *select, struct node *option, bool on);
char *options_text(struct node *select);	/* of what's chosen */
struct node *field_form(const struct node *n);	/* or NULL */
bool field_off(struct node *n);		/* disabled */
void field_reset(struct node *form, struct doc *d);
/* Check a radio button, and none of the others with its name. */
void field_radio(struct node *n, struct doc *d);
/* What the form sends. The button is what was pressed, or NULL. */
void form_data(struct node *form, struct doc *d, struct node *button,
    bool files, const char *line, struct buf *out);
/* The size of a picture or a field without borders, as layout.h wants it */
bool thing_size(struct node *n, const struct style *st, float *w, float *h,
    float *ratio);
extern float thing_zoom;

#endif
