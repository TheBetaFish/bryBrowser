/* SPDX-License-Identifier: 0BSD */
/* From elements to boxes, from the CSS 2 specification and what came after it. */
#include "layoutint.h"
#include "cssint.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct maker {
	struct arena *a;
	size_fn size;
	int counter[32];		/* of the lists around */
	int depth;
	/* Those of the style sheets: the last with a name counts. */
	struct count {
		const char *name;	/* interned */
		int v;
	} *count;
	int ncounts, room;
	int level;		/* where those of this element begin */
	struct node **over;	/* what goes over all of the page */
	int nover;
	bool on_top;
	int odd, low;		/* so many that counted; the highest of the
				 * lists that did */
	bool again;		/* what's the same is used again */
	uint32_t run;
};

static struct box *
box_new(struct maker *m, enum box_kind kind, struct node *n,
    const struct style *st)
{
	struct box *b = arena_get(m->a, sizeof(*b));

	b->kind = kind;
	b->node = n;
	b->style = st;
	b->least = b->most = b->in_least = -1;
	b->base = b->base_first = -1;
	b->want_h = -1;
	b->span_x = b->span_y = 1;
	return b;
}

static void
add(struct box *to, struct box *b)
{
	b->parent = to;
	if (to->last != NULL)
		to->last->next = b;
	else
		to->first = b;
	to->last = b;
}

static bool
goes_in_line(const struct box *b)
{
	return b->in_line || b->kind == BOX_INLINE || b->kind == BOX_TEXT ||
	    b->kind == BOX_BREAK;
}

static bool
is_blank(const struct box *b)
{
	int i;

	if (b->kind == BOX_INLINE) {
		const struct box *k;

		if (b->node != NULL || b->first == NULL)
			return false;
		for (k = b->first; k != NULL; k = k->next)
			if (!is_blank(k))
				return false;
		return true;
	}
	if (b->kind != BOX_TEXT || b->style->white_space == W_pre ||
	    b->style->white_space == W_pre_wrap ||
	    b->style->white_space == W_break_spaces)
		return false;
	for (i = 0; i < b->text_len; i++)
		if (!is_space(b->text[i]))
			return false;
	return true;
}

/* A box for boxes that can't be there by themselves */
static struct box *
wrap(struct maker *m, struct box *in, enum box_kind kind, enum word display)
{
	struct box *b = box_new(m, kind, NULL, css_plain(in->style, m->a,
	    display));

	b->made_up = true;
	b->parent = in;
	return b;
}

/* Blocks and lines can't be mixed: lines among blocks get a block. */
static void
sort_out(struct maker *m, struct box *b)
{
	struct box *k, *next, *line = NULL;
	bool any_line = false, any_block = false;

	for (k = b->first; k != NULL; k = k->next) {
		if (k->out)
			continue;
		if (goes_in_line(k)) {
			if (!is_blank(k))
				any_line = true;
		} else
			any_block = true;
	}
	if (!any_block) {
		b->lines = any_line;
		if (any_line)
			return;
	}
	/* Only blocks from here on. Blanks between them are nothing. */
	k = b->first;
	b->first = b->last = NULL;
	for (; k != NULL; k = next) {
		next = k->next;
		k->next = NULL;
		if (goes_in_line(k) || (k->out && line != NULL)) {
			if (line == NULL && is_blank(k))
				continue;
			if (line == NULL) {
				line = wrap(m, b, BOX_BLOCK, W_block);
				line->lines = true;
				add(b, line);
			}
			add(line, k);
		} else {
			line = NULL;
			add(b, k);
		}
	}
}

/* Even where blanks count otherwise */
static bool
is_only_blank(const struct box *b)
{
	int i;

	if (b->kind != BOX_TEXT)
		return false;
	for (i = 0; i < b->text_len; i++)
		if (!is_space(b->text[i]))
			return false;
	return true;
}

/* Each child of a flexbox or a grid is a block. */
static void
sort_items(struct maker *m, struct box *b)
{
	struct box *k = b->first, *next, *line = NULL;

	b->first = b->last = NULL;
	for (; k != NULL; k = next) {
		next = k->next;
		k->next = NULL;
		if (k->kind == BOX_TEXT || k->kind == BOX_INLINE ||
		    k->kind == BOX_BREAK) {
			if (line == NULL && is_only_blank(k))
				continue;
			if (line == NULL) {
				line = wrap(m, b, BOX_BLOCK, W_block);
				line->lines = true;
				line->own_flow = true;
				add(b, line);
			}
			add(line, k);
		} else {
			line = NULL;
			k->in_line = false;
			k->own_flow = true;
			add(b, k);
		}
	}
}

/* Tables have groups of rows of cells. What's missing is added. */
static void
sort_table(struct maker *m, struct box *b, enum box_kind want,
    enum word display)
{
	struct box *k = b->first, *next, *in = NULL;

	b->first = b->last = NULL;
	for (; k != NULL; k = next) {
		bool fine = k->kind == want || k->out || (b->kind == BOX_TABLE &&
		    (k->kind == BOX_ROW || k->style->display ==
		    W_table_caption));

		next = k->next;
		k->next = NULL;
		if (fine) {
			in = NULL;
			add(b, k);
			continue;
		}
		if (in == NULL && goes_in_line(k) && is_blank(k))
			continue;
		if (in == NULL) {
			in = wrap(m, b, b->kind == BOX_TABLE ? BOX_ROW : want,
			    b->kind == BOX_TABLE ? W_table_row : display);
			in->own_flow = in->kind == BOX_CELL;
			add(b, in);
		}
		add(in, k);
	}
	for (k = b->first; k != NULL; k = k->next)
		if (k->made_up && k->kind == BOX_ROW)
			sort_table(m, k, BOX_CELL, W_table_cell);
		else if (k->made_up && k->kind == BOX_CELL)
			sort_out(m, k);
}

static void make(struct maker *m, struct node *n, struct box *in);

/* Fonts with icons have them at numbers that nothing else uses. Others have
 * them for words, and it's better to see nothing than those. */
static bool
private_use(const char *s, size_t len)
{
	const char *end = s + len;
	uint32_t ch;

	while (s < end)
		if ((ch = utf8_get(&s, end)) > ' ' && (ch < 0xe000 || (ch >=
		    0xf900 && ch < 0xf0000)))
			return false;
	return true;
}

static void
text_box(struct maker *m, struct node *n, const struct style *st,
    const char *text, size_t len, struct box *in)
{
	struct box *b;

	if (len == 0 || (st->icons && st->faces == NULL &&
	    !private_use(text, len)))
		return;
	b = box_new(m, BOX_TEXT, n, st);
	b->text = text;
	b->text_len = (int)(len > 1 << 30 ? 1 << 30 : len);
	add(in, b);
}

/* What stands for a number in a list */
void
number_text(enum word type, int v, char *out, size_t room)
{
	static const struct { int n; const char *s; } roman[] = {
		{ 1000, "m" }, { 900, "cm" }, { 500, "d" }, { 400, "cd" },
		{ 100, "c" }, { 90, "xc" }, { 50, "l" }, { 40, "xl" },
		{ 10, "x" }, { 9, "ix" }, { 5, "v" }, { 4, "iv" }, { 1, "i" },
	};
	char *p = out, small[16];
	int i, n = 0;

	*out = '\0';
	if ((type == W_lower_alpha || type == W_upper_alpha || type ==
	    W_lower_latin || type == W_upper_latin) && v > 0) {
		for (; v > 0; v = (v - 1) / 26)
			small[n++] = (char)((type == W_lower_alpha || type ==
			    W_lower_latin ? 'a' : 'A') + (v - 1) % 26);
		while (n > 0)
			*p++ = small[--n];
		*p = '\0';
			} else if ((type == W_lower_roman || type == W_upper_roman) && v > 0 &&
	    v < 4000) {
		for (i = 0; i < COUNT(roman); i++)
			while (v >= roman[i].n) {
				v -= roman[i].n;
				strcpy(p, roman[i].s);
				p += strlen(p);
			}
				for (p = out; type == W_upper_roman && *p != '\0'; p++)
			if (is_alpha(*p))
				*p = (char)(*p - 32);
	} else
		snprintf(out, room, type == W_decimal_leading_zero ? "%02d" :
		    "%d", v);
}

/* counter-reset, counter-set and counter-increment. The new ones are there up
 * to the end of the element around this one. */
static void
counters(struct maker *m, const struct style *st, int from)
{
	const char *list[3] = { st->count_reset, st->count_set, st->count_add };
	int i, k;

	m->odd += list[0] != NULL || list[1] != NULL || list[2] != NULL;

	for (i = 0; i < 3; i++) {
		struct span all, one;
		const char *name = NULL;

		if (list[i] == NULL)
			continue;
		all = (struct span){ list[i], strlen(list[i]) };
		while (name != NULL || span_next(&all, &one, ' ')) {
			int v = i == 2;

			if (name == NULL)
				name = intern(one.s, one.n);
			one.n = 0;
			if (span_next(&all, &one, ' ') && (is_digit(*one.s) ||
			    *one.s == '-' || *one.s == '+')) {
				v = atoi(one.s);
				one.n = 0;
			}
			for (k = m->ncounts - 1; k >= (i == 0 ? from : 0); k--)
				if (m->count[k].name == name)
					break;
			if (k < (i == 0 ? from : 0)) {
				if (m->ncounts == m->room) {
					m->room = m->room > 0 ? m->room * 2 :
					    16;
					m->count = xrealloc(m->count,
					    sizeof(*m->count) *
					    (size_t)m->room);
				}
				k = m->ncounts++;
				m->count[k] = (struct count){ name, 0 };
			}
			if (i == 2)
				m->count[k].v = (int)((unsigned)m->count[k].v +
				    (unsigned)v);
			else
				m->count[k].v = v;
			name = one.n > 0 ? intern(one.s, one.n) : NULL;
		}
	}
}

/* counter(name, type) or counters(name, "between", type) */
static void
count_text(struct maker *m, struct span in, bool all, struct buf *out)
{
	struct span one;
	const char *name;
	char *between = NULL, text[64];
	int type = W_decimal, i, last = -1;
	bool any = false;

	m->odd++;
	if (!span_next(&in, &one, ','))
		return;
	name = intern(one.s, one.n);
	if (all && span_next(&in, &one, ','))
		between = css_string(one);
	if (span_next(&in, &one, ',')) {
		static const uint8_t types[] = { W_decimal,
		    W_decimal_leading_zero, W_lower_alpha, W_upper_alpha,
		    W_lower_latin, W_upper_latin, W_lower_roman,
		    W_upper_roman };

		i = word_find(one, "decimal decimal-leading-zero lower-alpha "
		    "upper-alpha lower-latin upper-latin lower-roman "
		    "upper-roman");
		if (i >= 0)
			type = types[i];
	}
	for (i = 0; i < m->ncounts; i++)
		if (m->count[i].name == name) {
			last = i;
			if (!all)
				continue;
			if (any && between != NULL)
				buf_str(out, between);
			number_text((enum word)type, m->count[i].v, text,
			    sizeof(text));
			buf_str(out, text);
			any = true;
		}
	if (!any) {
		number_text((enum word)type, last >= 0 ? m->count[last].v : 0,
		    text, sizeof(text));
		buf_str(out, text);
	}
	free(between);
}

/* content: "a" attr(title) */
static void
generated(struct maker *m, struct node *n, const struct style *st,
    struct box *in)
{
	struct span all = { st->content, strlen(st->content) }, one;
	struct buf b = { 0 };
	struct box *box;
	enum box_kind kind = BOX_INLINE;
	struct span args;

	buf_add(&b, "", 0);
	counters(m, st, m->ncounts);
	while (span_next(&all, &one, ' ')) {
		if (*one.s == '"' || *one.s == '\'') {
			char *s;

			/* After a slash is how to say it aloud. */
			one.n = (size_t)(css_scan(one.s, one.s + one.n, "/") -
			    one.s);
			s = css_string(one);

			buf_str(&b, s);
			free(s);
		} else if (one.n > 6 && starts(one.s, "attr(")) {
			const char *name = intern_lower(one.s + 5, one.n - 6);
			const char *v = node_attr(n, name);

			if (v != NULL)
				buf_str(&b, v);
		} else if (span_call(one, "counter", &args) || span_call(one,
		    "counters", &args)) {
			count_text(m, args, one.s[7] != '(', &b);
		} else if (span_is(one, "open-quote"))
			buf_str(&b, "\xe2\x80\x9c");
		else if (span_is(one, "close-quote"))
			buf_str(&b, "\xe2\x80\x9d");
		else if (*one.s == '/')
			break;
	}
	if (st->display == W_flex || st->display == W_inline_flex)
		kind = BOX_FLEX;
	else if (st->display != W_inline)
		kind = BOX_BLOCK;
	box = box_new(m, kind, NULL, st);
	box->node = n;
	box->made_up = box->styled = true;
	box->in_line = st->inline_level && st->floating == W_none &&
	    st->position != W_absolute && st->position != W_fixed &&
	    kind != BOX_INLINE;
	box->out = st->floating != W_none || st->position == W_absolute ||
	    st->position == W_fixed;
	box->own_flow = box->in_line || box->out;
	if (b.n > 0)
		text_box(m, n, css_plain(st, m->a, W_inline),
		    arena_text(m->a, b.p, b.n), b.n, box);
	buf_free(&b);
	if (kind == BOX_FLEX)
		sort_items(m, box);
	else if (kind == BOX_BLOCK)
		sort_out(m, box);
	add(in, box);
}

static bool scripts;

static bool
is_thing(const struct node *n)
{
	switch (n->tag) {
	case TAG_img: case TAG_input: case TAG_textarea: case TAG_select:
	case TAG_progress: case TAG_meter: case TAG_svg: case TAG_iframe:
	case TAG_embed:
		return true;
	case TAG_canvas: case TAG_video: case TAG_audio:
		return scripts;		/* Without, what's in it counts. */
	default:
		return false;
	}
}

static int
number_of(const struct node *n, const char *name, int other)
{
	const char *v = node_attr(n, name);

	return v == NULL || (!is_digit(*v) && *v != '-') ? other : atoi(v);
}

/* There's no box for it any more, nor for what's in it. */
static void
hide(struct node *top)
{
	struct node *n;

	if (top->laid == 0 && top->box == NULL)
		return;
	for (n = top; n != NULL; n = node_next_all(n, top)) {
		n->box = NULL;
		n->laid = 0;
	}
}

static void
children(struct maker *m, struct node *n, struct box *b)
{
	struct node *k;
	bool shut = n->tag == TAG_details && !n->open;
	int counts = m->ncounts, level = m->level;

	/* What's in no slot, or is there for when nothing is in one */
	for (k = n->first; m->again && k != NULL && (n->shadow != NULL ||
	    n->slotted != NULL); k = k->next)
		if (k->slot == NULL)
			hide(k);
	if (n->style->content_seen == W_hidden && n->style->display !=
	    W_inline && n->style->display != W_contents) {
		for (k = flat_first(n); k != NULL; k = flat_beside(k))
			hide(k);
		return;
	}
	m->level = counts;
	if (n->before != NULL)
		generated(m, n, n->before, b);
	for (k = flat_first(n); k != NULL; k = flat_beside(k)) {
		if (shut && !(k->type == NODE_ELEMENT &&
		    k->tag == TAG_summary)) {
			hide(k);
			continue;
		}
		if (k->type == NODE_TEXT)
			text_box(m, k, n->style, k->text, k->text_len, b);
		else if (k->type == NODE_ELEMENT)
			make(m, k, b);
	}
	if (n->after != NULL)
		generated(m, n, n->after, b);
	m->ncounts = counts;
	m->level = level;
}

/* ::first-letter: it gets a box of its own. */
static void
first_letter(struct maker *m, struct node *n, struct box *b)
{
	const struct style *st = n->looks[LOOK_LETTER];
	struct box *k, *was = NULL, *own;
	const char *s, *end, *p;
	bool letter = false;

	for (;;) {
		for (k = b->first, was = NULL; k != NULL && (k->out || (k->kind
		    == BOX_TEXT && is_blank(k))); was = k, k = k->next)
			;
		if (k == NULL || k->kind != BOX_INLINE)
			break;
		b = k;
		/* It's without its letter from now on. */
		if (b->node != NULL)
			b->node->same = false;
	}
	if (k == NULL || k->kind != BOX_TEXT)
		return;
	s = p = k->text;
	end = s + k->text_len;
	while (p < end && is_space(*p))
		p++;
	/* With the quotes and the like around it */
	while (p < end) {
		const char *at = p;
		uint32_t c = utf8_get(&p, end);
		bool sign = c < 128 ? strchr("\"'([{<.,:;!?)]}>", (int)c) !=
		    NULL : (c >= 0x2018 && c <= 0x201f) || c == 0xab || c ==
		    0xbb || c == 0xa1 || c == 0xbf;

		if (!sign && letter) {
			p = at;
			break;
		}
		if (c == ' ' || c == '\n') {
			p = at;
			break;
		}
		letter = letter || !sign;
	}
	if (!letter)
		return;
	own = box_new(m, st->floating != W_none ? BOX_BLOCK : BOX_INLINE, n,
	    st);
	own->made_up = own->styled = true;
	own->out = own->own_flow = st->floating != W_none;
	text_box(m, n, css_plain(st, m->a, W_inline), s, (size_t)(p - s), own);
	sort_out(m, own);
	own->parent = b;
	own->next = k;
	if (was != NULL)
		was->next = own;
	else
		b->first = own;
	k->text = p;
	k->text_len = (int)(end - p);
}

/* Everything in it is as it was the last time. */
static bool
same_box(struct maker *m, struct node *n, struct box *in)
{
	struct box *b = n->box;

	if (!m->again || !n->same || n->laid != m->run || b == NULL ||
	    b->style != n->style || (b->kind == BOX_CELL && b->made_in !=
	    in->kind))
		return false;
	b->next = b->from = b->late_from = NULL;
	b->in_line = b->was_in_line;
	b->own_flow = b->was_own_flow;
	if (b->made_in != in->kind) {
		b->made_in = (uint8_t)in->kind;
		b->fits = NULL;
		b->least = b->most = b->in_least = -1;
	}
	b->on_top = b->waits = false;
	b->lent[0] = b->lent[1] = NULL;
	b->nlent[0] = b->nlent[1] = 0;
	add(in, b);
	return true;
}

/* It's complete, and nobody has changed it to go into another. */
static void
add_new(struct maker *m, struct node *n, struct box *in, struct box *b)
{
	n->laid = m->run;
	n->same = !b->odd;
	b->was_in_line = b->in_line;
	b->was_own_flow = b->own_flow;
	b->made_in = (uint8_t)in->kind;
	add(in, b);
}

static void
make(struct maker *m, struct node *n, struct box *in)
{
	const struct style *st = n->style;
	enum box_kind kind;
	struct box *b, *k;
	float w = 0, h = 0, ratio = 0;
	int odd = m->odd, low = m->low, depth = m->depth;

	if (st == NULL || st->display == W_none) {
		hide(n);
		return;
	}
	if (n->over != 0 && !m->on_top) {
		m->over = xrealloc(m->over, sizeof(*m->over) * (size_t)(
		    m->nover + 1));
		m->over[m->nover++] = n;
		m->odd++;
		return;
	}
	m->on_top = false;
	if (same_box(m, n, in))
		return;
	n->box = NULL;
	n->laid = m->run;
	n->same = false;
	if (n->tag == TAG_wbr) {
		text_box(m, n, st, "\xe2\x80\x8b", 3, in);
		return;
	}
	if (st->count_reset != NULL || st->count_set != NULL || st->count_add !=
	    NULL)
		counters(m, st, m->level);
	if (st->display == W_contents) {
		children(m, n, in);
		return;
	}
	switch (st->display) {
	case W_inline:
		kind = BOX_INLINE;
		break;
	case W_flex: case W_inline_flex:
		kind = BOX_FLEX;
		break;
	case W_grid: case W_inline_grid:
		kind = BOX_GRID;
		break;
	case W_table: case W_inline_table:
		kind = BOX_TABLE;
		break;
	case W_table_row:
		kind = BOX_ROW;
		break;
	case W_table_row_group: case W_table_header_group:
	case W_table_footer_group:
		kind = BOX_GROUP;
		break;
	case W_table_cell:
		kind = BOX_CELL;
		break;
	case W_table_column: case W_table_column_group:
		hide(n);
		return;
	default:
		kind = BOX_BLOCK;
		break;
	}
	if (n->tag == TAG_br)
		kind = BOX_BREAK;
	if (is_thing(n))
		kind = BOX_THING;
	b = box_new(m, kind, n, st);
	if (n->box == NULL)
		n->box = b;
	b->out = st->floating != W_none || st->position == W_absolute ||
	    st->position == W_fixed;
	b->in_line = !b->out && kind != BOX_INLINE && kind != BOX_BREAK &&
	    st->inline_level;
	/* A cell that's in no table is as good as an inline block. */
	if (kind == BOX_CELL && in->kind != BOX_ROW && in->kind != BOX_GROUP &&
	    in->kind != BOX_TABLE)
		b->in_line = true;
	b->own_flow = b->in_line || b->out || kind == BOX_CELL ||
	    kind == BOX_FLEX || kind == BOX_GRID || kind == BOX_TABLE ||
	    st->display == W_flow_root || (st->overflow_x != W_visible &&
	    st->overflow_x != W_clip) || n->tag == TAG_fieldset ||
	    n->tag == TAG_html || st->holder != W_normal || columns_has(b);
	if (kind == BOX_CELL) {
		b->span_x = number_of(n, "colspan", 1);
		b->span_y = number_of(n, "rowspan", 1);
		b->span_x = b->span_x < 1 ? 1 : b->span_x > 1000 ? 1000 :
		    b->span_x;
		b->span_y = b->span_y < 0 ? 1 : b->span_y == 0 || b->span_y >
		    65534 ? 65534 : b->span_y;
	}
	if (n->tag == TAG_ol || n->tag == TAG_ul || n->tag == TAG_menu) {
		if (m->depth < COUNT(m->counter) - 1)
			m->depth++;
		m->counter[m->depth] = number_of(n, "start", 1) - 1;
	}
	m->low = COUNT(m->counter);
	if (st->display == W_list_item) {
		if (n->tag == TAG_li && m->depth < m->low)
			m->low = m->depth;
		if (n->tag == TAG_li) {
			m->counter[m->depth] = number_of(n, "value",
			    m->counter[m->depth] + 1);
			b->number = m->counter[m->depth];
		}
		b->marked = st->list_type != W_none;
	}
	if (kind == BOX_THING) {
		/* A picture that's missing is its text. */
		if (n->tag == TAG_img && !m->size(n, st, &w, &h, &ratio)) {
			const char *alt = node_attr(n, "alt");

			if (alt != NULL && *alt != '\0' && !(len_is(st->width) &&
			    len_is(st->height))) {
				b->kind = b->in_line ? BOX_INLINE : BOX_BLOCK;
				b->in_line = false;
				if (b->kind == BOX_INLINE)
					b->own_flow = false;
				text_box(m, n, st, alt, strlen(alt), b);
				b->lines = b->kind == BOX_BLOCK;
				b->own_flow = b->lines;
			}
		}
		m->low = low;
		add_new(m, n, in, b);
		return;
	}
	if (b->marked && st->list_place == W_inside) {
		/* The mark is a part of the first line. */
		if (n->tag == TAG_summary)
			text_box(m, n, st, "\xe2\x80\x82\xe2\x80\x82"
			    "\xe2\x80\x82\xe2\x80\x82", 12, b);
		else {
			b->marked = false;
			text_box(m, n, st, "\xe2\x80\xa2\xc2\xa0", 5, b);
		}
	}
	if (kind != BOX_BREAK)
		children(m, n, b);
	/* A number in there is of a list that's outside. */
	b->odd = m->odd != odd || m->low <= depth;
	m->low = m->low < low ? m->low : low;
	if (n->tag == TAG_ol || n->tag == TAG_ul || n->tag == TAG_menu)
		m->depth -= m->depth > 0;
	switch (kind) {
	case BOX_INLINE:
		/* A block in a line, like <a><div>: it all becomes a block. */
		for (k = b->first; k != NULL; k = k->next)
			if (!k->out && !goes_in_line(k)) {
				b->kind = BOX_BLOCK;
				sort_out(m, b);
				break;
			}
		break;
	case BOX_BLOCK:
	case BOX_CELL:
		if (n->looks[LOOK_LETTER] != NULL)
			first_letter(m, n, b);
		sort_out(m, b);
		break;
	case BOX_FLEX:
	case BOX_GRID:
		sort_items(m, b);
		break;
	case BOX_TABLE:
		sort_table(m, b, BOX_GROUP, W_table_row_group);
		break;
	case BOX_GROUP:
		sort_table(m, b, BOX_ROW, W_table_row);
		break;
	case BOX_ROW:
		sort_table(m, b, BOX_CELL, W_table_cell);
		break;
	default:
		break;
	}
	add_new(m, n, in, b);
}

static int
by_over(const void *a, const void *b)
{
	const struct node *const *x = a, *const *y = b;

	return (*x)->over < (*y)->over ? -1 : (*x)->over > (*y)->over;
}

/* What's shown over all of the page, each with something behind it */
static void
overs(struct maker *m, struct box *root)
{
	struct node *n;
	struct box *b;
	int i;

	while (m->nover > 0) {
		struct node **all = m->over;
		int count = m->nover;

		m->over = NULL;
		m->nover = 0;		/* There may be more in them. */
		qsort(all, (size_t)count, sizeof(*all), by_over);
		for (i = 0; i < count; i++) {
			n = all[i];
			if (n->backdrop != NULL && n->backdrop->display !=
			    W_none) {
				b = box_new(m, BOX_BLOCK, NULL, n->backdrop);
				b->node = n;
				b->made_up = b->styled = b->on_top = true;
				b->out = b->own_flow = true;
				add(root, b);
			}
			b = root->last;
			m->on_top = true;
			make(m, n, root);
			m->on_top = false;
			if (root->last != b)
				root->last->on_top = true;
		}
		free(all);
	}
}

struct box *
boxes_make(struct doc *d, struct arena *a, size_fn size, bool again)
{
	struct maker m = { .a = a, .size = size, .low = COUNT(m.counter),
	    .again = again };
	struct box *root;
	struct node *n;

	scripts = d->scripts;
	if (!again && ++d->laid == 0)
		d->laid = 1;
	m.run = d->laid;
	for (n = d->root; !again && n != NULL; n = node_next_all(n, NULL)) {
		n->box = NULL;
		n->laid = 0;
	}
	/* Scripts can put another one in its place, or take it away. */
	for (n = d->root->first; n != NULL && n->style == NULL; n = n->next)
		;
	root = box_new(&m, BOX_BLOCK, NULL, css_plain(n != NULL ? n->style :
	    NULL, a, W_block));
	root->made_up = true;
	root->own_flow = true;
	if (n != NULL) {
		if (n->tag == TAG_html)
			d->html = n;
		make(&m, n, root);
		overs(&m, root);
	}
	free(m.count);
	return root;
}
