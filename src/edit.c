/* SPDX-License-Identifier: 0BSD */
#include "edit.h"
#include "font.h"
#include "picture.h"

#include <bde.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Text ---- */

void
edit_set(struct edit *e, const char *text)
{
	e->text.n = 0;
	buf_str(&e->text, text);
	e->at = e->from = e->text.n;
	e->scroll = 0;
}

void
edit_free(struct edit *e)
{
	buf_free(&e->text);
}

static size_t
low(const struct edit *e)
{
	return e->at < e->from ? e->at : e->from;
}

static size_t
high(const struct edit *e)
{
	return e->at > e->from ? e->at : e->from;
}

void
edit_put(struct edit *e, const char *s, size_t n)
{
	size_t a = low(e), b = high(e), i, k = 0;
	char *in = xmalloc(n + 1);

	for (i = 0; i < n; i++) {
		if (s[i] == '\r' || s[i] == '\0')
			continue;
		if (s[i] == '\n' && !e->lines)
			continue;
		in[k++] = s[i] == '\t' && !e->lines ? ' ' : s[i];
	}
	buf_add(&e->text, "", 0);
	for (i = 0; i < k; i++)		/* room for it */
		buf_char(&e->text, 0);
	memmove(e->text.p + a + k, e->text.p + b, e->text.n - k - b + 1);
	memcpy(e->text.p + a, in, k);
	e->text.n -= b - a;
	e->text.p[e->text.n] = '\0';
	e->at = e->from = a + k;
	free(in);
}

char *
edit_selected(const struct edit *e)
{
	if (e->at == e->from || e->secret)
		return NULL;
	return xstrndup(e->text.p + low(e), high(e) - low(e));
}

static size_t
before(const struct edit *e, size_t at)
{
	while (at > 0 && ((uint8_t)e->text.p[--at] & 0xc0) == 0x80)
		;
	return at;
}

static size_t
after(const struct edit *e, size_t at)
{
	if (at < e->text.n)
		at++;
	while (at < e->text.n && ((uint8_t)e->text.p[at] & 0xc0) == 0x80)
		at++;
	return at;
}

static bool
wordy(int c)
{
	return is_alpha(c) || is_digit(c) || c == '_' || c < 0 || c > 127;
}

static size_t
word(const struct edit *e, size_t at, bool on)
{
	if (on) {
		while (at < e->text.n && !wordy(e->text.p[at]))
			at++;
		while (at < e->text.n && wordy(e->text.p[at]))
			at++;
	} else {
		while (at > 0 && !wordy(e->text.p[at - 1]))
			at--;
		while (at > 0 && wordy(e->text.p[at - 1]))
			at--;
	}
	return at;
}

/* Where the line ends that begins at from, and where the next one begins */
static size_t
row_end(const struct edit *e, size_t from, float w, const struct style *st,
    size_t *next)
{
	size_t i = from, space = 0;
	float at = 0;

	while (i < e->text.n && e->text.p[i] != '\n') {
		size_t k = after(e, i);

		at += font_width(e->text.p + i, (int)(k - i), st);
		if (e->lines && at > w && i > from && e->text.p[i] != ' ') {
			*next = space > from ? space : i;
			return *next;
		}
		if (e->text.p[i] == ' ')
			space = k;
		i = k;
	}
	*next = i < e->text.n ? i + 1 : i;
	return i;
}

static float
row_height(const struct style *st)
{
	return roundf(st->font_size * 1.3f);
}

/* The row and the place that a position is at */
static void
find(const struct edit *e, size_t at, float w, const struct style *st,
    int *row, float *x)
{
	size_t from = 0, end, next;

	*row = 0;
	for (;;) {
		end = row_end(e, from, w, st, &next);
		if (at < next || next >= e->text.n) {
			if (at >= next && next == e->text.n && next > end) {
				(*row)++;	/* after the last newline */
				*x = 0;
				return;
			}
			break;
		}
		from = next;
		(*row)++;
	}
	if (at > end)
		at = end;
	*x = font_width(e->text.p + from, (int)(at - from), st);
}

static size_t
at_point(const struct edit *e, int row, float x, float w,
    const struct style *st)
{
	size_t from = 0, end = 0, next = 0;

	if (e->text.n == 0)
		return 0;
	for (;; row--) {
		end = row_end(e, from, w, st, &next);
		if (row <= 0)
			break;
		if (next >= e->text.n)
			return next > end && row == 1 ? next : e->text.n;
		from = next;
	}
	if (end == next && end > from && end < e->text.n)
		end = before(e, end);	/* the cursor stays in this row */
	return from + (size_t)font_at(e->text.p + from, (int)(end - from), st,
	    x);
}

/* The same number of dots as there are letters */
static struct edit
masked(const struct edit *e)
{
	struct edit m = *e;
	size_t i;

	if (!e->secret)
		return m;
	memset(&m.text, 0, sizeof(m.text));
	buf_add(&m.text, "", 0);
	m.at = m.from = 0;
	for (i = 0; i <= e->text.n; i++) {
		if (i == e->at)
			m.at = m.text.n;
		if (i == e->from)
			m.from = m.text.n;
		if (i < e->text.n && ((uint8_t)e->text.p[i] & 0xc0) != 0x80)
			buf_str(&m.text, "\xe2\x80\xa2");
	}
	return m;
}

bool
edit_key(struct edit *e, int key, int plain, unsigned mods, float w,
    const struct style *st, bool *changed)
{
	size_t to = e->at;
	bool ctrl = (mods & BDE_CTRL) != 0, was = e->at != e->from;
	int row;
	float x;

	buf_add(&e->text, "", 0);
	*changed = false;
	switch (key) {
	case BDE_LEFT:
		to = was && !(mods & BDE_SHIFT) ? low(e) : ctrl ?
		    word(e, e->at, false) : before(e, e->at);
		break;
	case BDE_RIGHT:
		to = was && !(mods & BDE_SHIFT) ? high(e) : ctrl ?
		    word(e, e->at, true) : after(e, e->at);
		break;
	case BDE_HOME:
	case BDE_END:
		if (!e->lines || ctrl) {
			to = key == BDE_HOME ? 0 : e->text.n;
			break;
		}
		find(e, e->at, w, st, &row, &x);
		to = at_point(e, row, key == BDE_HOME ? 0 : 1e9f, w, st);
		break;
	case BDE_UP:
	case BDE_DOWN:
		if (!e->lines)
			return false;
		find(e, e->at, w, st, &row, &x);
		if (key == BDE_UP && row == 0)
			to = 0;
		else
			to = at_point(e, row + (key == BDE_UP ? -1 : 1), x, w,
			    st);
		break;
	case 127:
	case BDE_DELETE:
		if (!was)
			e->from = key == 127 ? ctrl ? word(e, e->at, false) :
			    before(e, e->at) : ctrl ? word(e, e->at, true) :
			    after(e, e->at);
		*changed = e->from != e->at;
		edit_put(e, "", 0);
		return true;
	case '\r':
		if (!e->lines)
			return false;
		edit_put(e, "\n", 1);
		*changed = true;
		return true;
	default:
		if (ctrl && plain == 'a') {
			e->from = 0;
			e->at = e->text.n;
			return true;
		}
		if ((mods & (BDE_CTRL | BDE_SUPER)) != 0 || key < 32 || key ==
		    127 || key >= 0x110000)
			return false;
		if ((mods & BDE_ALT) != 0 && key < 127)
			return false;
		{
			struct buf b = { 0 };

			buf_utf8(&b, (uint32_t)key);
			edit_put(e, b.p, b.n);
			buf_free(&b);
		}
		*changed = true;
		return true;
	}
	e->at = to;
	if (!(mods & BDE_SHIFT))
		e->from = to;
	return true;
}

void
edit_click(struct edit *e, float x, float y, float w, float h,
    const struct style *st, bool more, int clicks)
{
	struct edit m = masked(e);
	size_t at;

	buf_add(&m.text, "", 0);
	if (!e->secret)
		e->text = m.text;
	(void)h;
	if (e->lines)
		at = at_point(&m, (int)floorf((y + e->scroll) /
		    row_height(st)), x, w, st);
	else
		at = m.text.n == 0 ? 0 : (size_t)font_at(m.text.p,
		    (int)m.text.n, st, x + e->scroll);
	if (e->secret) {
		size_t k = at / 3;

		for (at = 0; k > 0; k--)
			at = after(e, at);
		buf_free(&m.text);
	}
	e->at = at;
	if (!more)
		e->from = at;
	if (clicks == 2 && !e->secret) {
		while (e->from > 0 && wordy(e->text.p[e->from - 1]))
			e->from--;
		while (e->at < e->text.n && wordy(e->text.p[e->at]))
			e->at++;
	} else if (clicks > 2) {
		e->from = 0;
		e->at = e->text.n;
	}
}

void
edit_show(struct edit *e, float w, float h, const struct style *st)
{
	struct edit m = masked(e);
	int row;
	float x, y, line = row_height(st);

	if (e->text.n == 0)
		e->scroll = 0;
	else if (e->lines) {
		find(&m, m.at, w, st, &row, &x);
		y = (float)row * line;
		if (y < e->scroll)
			e->scroll = y;
		if (y + line > e->scroll + h)
			e->scroll = y + line - h;
	} else {
		float all = font_width(m.text.p, (int)m.text.n, st);

		x = font_width(m.text.p, (int)m.at, st);
		if (x < e->scroll)
			e->scroll = x;
		if (x + 2 > e->scroll + w)
			e->scroll = x + 2 - w;
		if (e->scroll > all + 2 - w)
			e->scroll = fmaxf(all + 2 - w, 0);
	}
	if (e->secret)
		buf_free(&m.text);
}

static void
rect(struct image *im, float x, float y, float w, float h, uint32_t color)
{
	struct bde_image to = { im->px, im->w, im->h, im->stride };

	bde_fill(&to, (int)whole(x), (int)whole(y), (int)whole(w),
	    (int)whole(h), color);
}

/* ::placeholder */
const struct style *edit_hint;

void
edit_draw(struct image *im, const struct edit *e, float x, float y, float w,
    float h, const struct style *st, uint32_t color, uint32_t chosen,
    bool cursor, const char *hint, uint32_t hint_color)
{
	struct edit m = masked(e);
	struct image part;
	int x0 = (int)fmaxf(floorf(x), 0), y0 = (int)fmaxf(floorf(y), 0);
	int x1 = (int)fminf(ceilf(x + w), (float)im->w), y1 =
	    (int)fminf(ceilf(y + h), (float)im->h);
	float line = row_height(st), top, base;
	size_t from = 0, end, next, a, b;
	bool last = false;
	uint32_t mark = st->caret != 0 ? st->caret : color;

	if (x1 <= x0 || y1 <= y0)
		goto out;
	part = (struct image){ im->px + (size_t)y0 * (size_t)im->stride + x0,
	    x1 - x0, y1 - y0, im->stride };
	x -= (float)x0;
	y -= (float)y0;
	top = e->lines ? y - e->scroll : y + (h - line) / 2;
	base = roundf(line * 0.76f);
	if (!e->lines)
		x -= e->scroll;
	if (e->text.n == 0 && hint != NULL)
		font_draw(&part, x, top + base, hint, (int)strlen(hint),
		    edit_hint != NULL ? edit_hint : st, hint_color);
	a = low(&m);
	b = high(&m);
	if (m.text.n == 0 && cursor)
		rect(&part, x, top + 1, 1, line - 2, mark);
	while (m.text.n > 0 && !last && top < (float)part.h) {
		end = row_end(&m, from, w, st, &next);
		last = next >= m.text.n;
		if (a < next && b > from && a != b) {
			size_t i = a > from ? a : from, k = b < end ? b : end;
			float l = font_width(m.text.p + from, (int)(i - from),
			    st), r = k > i ? font_width(m.text.p + i, (int)(k -
			    i), st) : 0;

			rect(&part, x + l, top, r + (b > end && next > end ?
			    4 : 0), line, chosen);
		}
		font_draw(&part, x, top + base, m.text.p + from, (int)(end -
		    from), st, color);
		if (cursor && m.at >= from && (m.at < next || (last && m.at ==
		    end)))
			rect(&part, x + font_width(m.text.p + from, (int)((m.at
			    < end ? m.at : end) - from), st), top + 1, 1, line -
			    2, mark);
		else if (cursor && last && next > end)
			rect(&part, x, top + line + 1, 1, line - 2, mark);
		top += line;
		from = next;
	}
out:
	if (e->secret)
		buf_free(&m.text);
}

/* ---- Fields ---- */

float thing_zoom = 1;

enum field_kind
field_kind(const struct node *n)
{
	static const struct { const char *type; enum field_kind kind; } types[] =
	{
		{ "checkbox", FIELD_CHECK }, { "radio", FIELD_RADIO },
		{ "submit", FIELD_SUBMIT }, { "button", FIELD_BUTTON },
		{ "reset", FIELD_RESET }, { "file", FIELD_FILE },
		{ "image", FIELD_IMAGE }, { "hidden", FIELD_HIDDEN },
		{ "range", FIELD_RANGE }, { "color", FIELD_COLOR },
	};
	const char *v;
	int i;

	switch (n->tag) {
	case TAG_input:
		v = node_attr(n, "type");
		for (i = 0; v != NULL && i < COUNT(types); i++)
			if (same(v, types[i].type))
				return types[i].kind;
		return FIELD_TEXT;
	case TAG_textarea:
		return FIELD_AREA;
	case TAG_select:
		return FIELD_SELECT;
	case TAG_button:
		v = node_attr(n, "type");
		return v != NULL && same(v, "button") ? FIELD_BUTTON : v !=
		    NULL && same(v, "reset") ? FIELD_RESET : FIELD_SUBMIT;
	default:
		return FIELD_NONE;
	}
}

struct node *
option_next(struct node *select, struct node *n)
{
	n = n == NULL ? select : n;
	while ((n = node_next(n, select)) != NULL && n->tag != TAG_option)
		;
	return n;
}

char *
option_text(const struct node *n)
{
	const char *label = node_attr(n, "label");
	struct buf b = { 0 };
	size_t i, k = 0;

	if (label != NULL && *label != '\0')
		return xstrdup(label);
	buf_add(&b, "", 0);
	node_text(n, &b);
	for (i = 0; i < b.n; i++)
		if (!is_space(b.p[i]))
			b.p[k++] = b.p[i];
		else if (k > 0 && b.p[k - 1] != ' ')
			b.p[k++] = ' ';
	if (k > 0 && b.p[k - 1] == ' ')
		k--;
	b.p[k] = '\0';
	return b.p;
}

struct field *
field_get(struct node *n)
{
	struct field *f = n->field;
	enum field_kind kind = field_kind(n);
	const char *v;
	struct node *o;

	if (f != NULL)
		return f;
	n->field = f = xcalloc(1, sizeof(*f));
	switch (kind) {
	case FIELD_AREA: {
		struct buf b = { 0 };

		buf_add(&b, "", 0);
		node_text(n, &b);
		f->edit.lines = true;
		edit_put(&f->edit, b.p, b.n);
		f->edit.at = f->edit.from = 0;
		buf_free(&b);
		break;
	}
	case FIELD_CHECK:
	case FIELD_RADIO:
		f->checked = node_attr(n, "checked") != NULL;
		break;
	case FIELD_SELECT:
		for (o = option_next(n, NULL); o != NULL; o = option_next(n,
		    o)) {
			bool on = o->listed ? o->picked : node_attr(o,
			    "selected") != NULL;

			o->listed = true;
			o->picked = false;
			if (node_attr(n, "multiple") != NULL) {
				o->picked = on;
				if (on && f->option == NULL)
					f->option = o;
				continue;
			}
			if (f->option == NULL && node_attr(o, "disabled") ==
			    NULL)
				f->option = o;
			if (on)
				f->option = o;
		}
		if (f->option == NULL && node_attr(n, "multiple") == NULL)
			f->option = option_next(n, NULL);
		break;
	default:
		v = node_attr(n, "value");
		f->edit.secret = (v = node_attr(n, "type")) != NULL &&
		    same(v, "password");
		edit_set(&f->edit, (v = node_attr(n, "value")) != NULL &&
		    kind != FIELD_FILE ? v : "");
		break;
	}
	return f;
}

bool
option_picked(struct node *select, const struct node *o)
{
	const struct field *f = field_get(select);

	return node_attr(select, "multiple") != NULL ? o->picked : f->option ==
	    o;
}

void
option_pick(struct node *select, struct node *option, bool on)
{
	struct field *f = field_get(select);
	struct node *o;

	if (node_attr(select, "multiple") == NULL) {
		if (on)
			f->option = option;
		else if (f->option == option)
			f->option = option_next(select, NULL);
		return;
	}
	if (option != NULL)
		option->picked = on;
	f->option = NULL;
	for (o = option_next(select, NULL); o != NULL; o = option_next(select,
	    o)) {
		if (option == NULL)
			o->picked = false;
		if (o->picked && f->option == NULL)
			f->option = o;
	}
}

char *
options_text(struct node *select)
{
	struct buf b = { 0 };
	struct node *o;

	buf_add(&b, "", 0);
	for (o = option_next(select, NULL); o != NULL; o = option_next(select,
	    o))
		if (option_picked(select, o)) {
			char *t = option_text(o);

			buf_printf(&b, "%s%s", b.n > 0 ? ", " : "", t);
			free(t);
		}
	return b.p;
}

void
field_free(struct node *n)
{
	if (n->field == NULL)
		return;
	edit_free(&n->field->edit);
	free(n->field);
	n->field = NULL;
}

const char *
field_label(struct node *n, struct arena *a)
{
	const char *v = node_attr(n, "value");

	(void)a;
	if (v != NULL)
		return v;
	switch (field_kind(n)) {
	case FIELD_SUBMIT:
		return "Send";
	case FIELD_RESET:
		return "Reset";
	case FIELD_FILE:
		return "Choose a file";
	default:
		return "";
	}
}

bool
css_checked(const struct node *n)
{
	return n->field != NULL && n->field->checked;
}

const char *
css_entered(const struct node *n)
{
	if (n->field != NULL && n->tag != TAG_select)
		return n->field->edit.text.p;
	if (n->tag == TAG_select)
		return n->field != NULL && n->field->option != NULL &&
		    node_attr(n->field->option, "value") != NULL ? node_attr(
		    n->field->option, "value") : "1";
	return n->tag == TAG_textarea ? (n->first != NULL ? n->first->text :
	    NULL) : node_attr(n, "value");
}

bool
css_empty(const struct node *n)
{
	const char *v = node_attr(n, "value");

	return n->field != NULL ? n->field->edit.text.n == 0 : n->tag ==
	    TAG_textarea ? n->first == NULL : v == NULL || *v == '\0';
}

bool
css_picked(const struct node *select, const struct node *o)
{
	return node_attr(select, "multiple") != NULL ? o->picked :
	    select->field->option == o;
}

/* The form that it belongs to, also if it's said with form="" */
struct node *
field_form(const struct node *n)
{
	const char *id = node_attr(n, "form");
	struct node *k;

	if (id != NULL) {
		for (k = (struct node *)n; k->parent != NULL; k = k->parent)
			;
		for (; k != NULL; k = node_next(k, NULL))
			if (k->tag == TAG_form && k->id != NULL && strcmp(
			    k->id, id) == 0)
				return k;
		return NULL;
	}
	k = node_up((struct node *)n, TAG_form);
	return k != NULL ? k : n->form;
}

bool
field_off(struct node *n)
{
	for (; n != NULL; n = n->parent)
		if ((field_kind(n) != FIELD_NONE || n->tag == TAG_fieldset) &&
		    node_attr(n, "disabled") != NULL)
			return true;
	return false;
}

static bool
belongs(struct node *n, struct node *form)
{
	return field_kind(n) != FIELD_NONE && field_form(n) == form;
}

void
field_reset(struct node *form, struct doc *d)
{
	struct node *n;

	for (n = d->root; n != NULL; n = node_next(n, NULL))
		if (belongs(n, form))
			field_free(n);
}

void
field_radio(struct node *n, struct doc *d)
{
	struct node *k;
	const char *name = node_attr(n, "name"), *other;

	for (k = d->root; name != NULL && k != NULL; k = node_next(k, NULL))
		if (k != n && field_kind(k) == FIELD_RADIO && belongs(k,
		    field_form(n)) && (other = node_attr(k, "name")) != NULL &&
		    strcmp(name, other) == 0)
			field_get(k)->checked = false;
	field_get(n)->checked = true;
}

/* Lines end in \r\n in what's sent. */
static void
pair(struct buf *out, const char *line, const char *name, const char *v,
    size_t n, bool file)
{
	struct buf b = { 0 };
	size_t i;

	buf_add(&b, "", 0);
	for (i = 0; i < n; i++) {
		if (v[i] == '\n' && (i == 0 || v[i - 1] != '\r'))
			buf_char(&b, '\r');
		buf_char(&b, v[i]);
	}
	if (line != NULL) {
		buf_printf(out, "--%s\r\nContent-Disposition: form-data; "
		    "name=\"", line);
		for (; *name != '\0'; name++)
			if (*name == '"')
				buf_str(out, "%22");
			else if (*name != '\r' && *name != '\n')
				buf_char(out, *name);
		buf_str(out, file ? "\"; filename=\"\"\r\nContent-Type: "
		    "application/octet-stream\r\n\r\n" : "\"\r\n\r\n");
		buf_add(out, b.p, b.n);
		buf_str(out, "\r\n");
	} else {
		if (out->n > 0)
			buf_char(out, '&');
		url_escape(out, name, strlen(name), true);
		buf_char(out, '=');
		url_escape(out, b.p, b.n, true);
	}
	buf_free(&b);
}

void
form_data(struct node *form, struct doc *d, struct node *button, bool files,
    const char *line, struct buf *out)
{
	struct node *n, *o;

	(void)files;
	buf_add(out, "", 0);
	for (n = d->root; n != NULL; n = node_next(n, NULL)) {
		const char *name, *v;
		struct field *f;
		enum field_kind kind = field_kind(n);

		if (kind == FIELD_NONE || !belongs(n, form) || field_off(n))
			continue;
		name = node_attr(n, "name");
		if (kind == FIELD_IMAGE && n == button) {
			char *x = xprintf("%s%sx", name != NULL ? name : "",
			    name != NULL && *name != '\0' ? "." : "");

			pair(out, line, x, "1", 1, false);
			x[strlen(x) - 1] = 'y';
			pair(out, line, x, "1", 1, false);
			free(x);
			continue;
		}
		if (name == NULL || *name == '\0')
			continue;
		v = node_attr(n, "value");
		switch (kind) {
		case FIELD_CHECK:
		case FIELD_RADIO:
			if (!field_get(n)->checked)
				break;
			v = v != NULL ? v : "on";
			pair(out, line, name, v, strlen(v), false);
			break;
		case FIELD_SELECT:
			for (o = option_next(n, NULL); o != NULL; o =
			    option_next(n, o)) {
				char *t;

				if (!option_picked(n, o) || node_attr(o,
				    "disabled") != NULL)
					continue;
				v = node_attr(o, "value");
				t = v != NULL ? xstrdup(v) : option_text(o);
				pair(out, line, name, t, strlen(t), false);
				free(t);
			}
			break;
		case FIELD_SUBMIT:
			if (n == button) {
				v = v != NULL ? v : "";
				pair(out, line, name, v, strlen(v), false);
			}
			break;
		case FIELD_BUTTON:
		case FIELD_RESET:
		case FIELD_IMAGE:
			break;
		case FIELD_FILE:
			pair(out, line, name, "", 0, true);
			break;
		default:
			f = field_get(n);
			pair(out, line, name, f->edit.text.n > 0 ?
			    f->edit.text.p : "", f->edit.text.n, false);
			break;
		}
	}
	if (line != NULL)
		buf_printf(out, "--%s--\r\n", line);
}

bool
thing_size(struct node *n, const struct style *st, float *w, float *h,
    float *ratio)
{
	const char *v;
	float line = roundf(st->font_size * 1.3f);
	struct node *o;
	int k;

	*w = *h = *ratio = 0;
	switch (n->tag) {
	case TAG_img:
	case TAG_svg:
		if (n->pic == NULL)
			return false;
		*ratio = (float)n->pic->w / (float)n->pic->h;
		if (n->pic->no_size && n->tag == TAG_svg)
			return true;
		*w = (float)n->pic->w * thing_zoom;
		*h = (float)n->pic->h * thing_zoom;
		return true;
	case TAG_video:
		if (n->pic == NULL || n->pic->w <= 0 || n->pic->h <= 0) {
			*w = 300 * thing_zoom;
			*h = 150 * thing_zoom;
			*ratio = 2;
			return true;
		}
		*ratio = (float)n->pic->w / (float)n->pic->h;
		*w = (float)n->pic->w * thing_zoom;
		*h = (float)n->pic->h * thing_zoom;
		return true;
	case TAG_audio:
		*w = 300 * thing_zoom;
		*h = 40 * thing_zoom;
		return true;
	case TAG_canvas:
		*w = 300;
		*h = 150;
		if ((v = node_attr(n, "width")) != NULL && is_digit(*v))
			*w = (float)atoi(v);
		if ((v = node_attr(n, "height")) != NULL && is_digit(*v))
			*h = (float)atoi(v);
		*ratio = *h > 0 ? *w / *h : 0;
		*w *= thing_zoom;
		*h *= thing_zoom;
		return true;
	case TAG_textarea:
		if (st->field_size == W_content) {
			struct field *f = field_get(n);
			const char *s = f->edit.text.p, *end = s +
			    f->edit.text.n;
			const char *hint = node_attr(n, "placeholder");

			if (f->edit.text.n == 0 && hint != NULL) {
				s = hint;
				end = s + strlen(s);
			}
			for (*h = line; s != NULL && s < end; s++) {
				const char *to = memchr(s, '\n', (size_t)(end -
				    s));

				to = to != NULL ? to : end;
				*w = fmaxf(*w, font_width(s, (int)(to - s),
				    st));
				*h += to < end ? line : 0;
				s = to;
			}
			*w += 2;
			return true;
		}
		v = node_attr(n, "cols");
		k = v != NULL ? atoi(v) : 20;
		*w = (float)(k < 1 ? 20 : k > 400 ? 400 : k) * st->font_size *
		    0.6f;
		v = node_attr(n, "rows");
		k = v != NULL ? atoi(v) : 2;
		*h = (float)(k < 1 ? 2 : k > 200 ? 200 : k) * line;
		return true;
	case TAG_select:
		if (st->field_size == W_content) {
			char *t = options_text(n);

			*w = font_width(t, (int)strlen(t), st) + (
			    st->appearance == W_none ? 0 : st->font_size *
			    1.4f);
			*h = line;
			free(t);
			return true;
		}
		k = 0;
		for (o = option_next(n, NULL); o != NULL && k < 3000; o =
		    option_next(n, o), k++) {
			char *t = option_text(o);

			*w = fmaxf(*w, font_width(t, (int)strlen(t), st));
			free(t);
		}
		*w += st->font_size * 1.4f;
		*h = line;
		return true;
	case TAG_progress:
	case TAG_meter:
		*w = 160 * thing_zoom;
		*h = 14 * thing_zoom;
		return true;
	case TAG_iframe:
	case TAG_embed:
		*w = 300 * thing_zoom;
		*h = 150 * thing_zoom;
		return true;
	default:
		break;
	}
	switch (field_kind(n)) {
	case FIELD_CHECK:
	case FIELD_RADIO:
		*w = *h = 15 * thing_zoom;
		return true;
	case FIELD_SUBMIT:
	case FIELD_BUTTON:
	case FIELD_RESET:
	case FIELD_FILE:
		v = field_label(n, NULL);
		*w = font_width(v, (int)strlen(v), st);
		*h = line;
		return true;
	case FIELD_IMAGE:
		if (n->pic == NULL)
			return false;
		*w = (float)n->pic->w * thing_zoom;
		*h = (float)n->pic->h * thing_zoom;
		*ratio = *w / *h;
		return true;
	case FIELD_RANGE:
		*w = 130 * thing_zoom;
		*h = 18 * thing_zoom;
		return true;
	case FIELD_COLOR:
		*w = 44 * thing_zoom;
		*h = 22 * thing_zoom;
		return true;
	default:
		if (st->field_size == W_content) {
			struct field *f = field_get(n);
			const char *hint = node_attr(n, "placeholder");

			*h = line;
			if (f->edit.text.n > 0)
				*w = font_width(f->edit.text.p, (int)
				    f->edit.text.n, st);
			else if (hint != NULL)
				*w = font_width(hint, (int)strlen(hint), st);
			*w += 2;	/* for the cursor */
			return true;
		}
		v = node_attr(n, "size");
		k = v != NULL ? atoi(v) : 20;
		k = k < 1 ? 20 : k > 500 ? 500 : k;
		*w = (float)k * st->font_size * 0.58f;
		*h = line;
		return true;
	}
}
