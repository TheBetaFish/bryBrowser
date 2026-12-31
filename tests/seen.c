/* SPDX-License-Identifier: 0BSD */
/* Only drawing what's different has to give the same picture as drawing it all.
 * tests/seen seed rounds page.html... */
#include "../src/page.h"
#include "../src/inner.h"
#include "../src/world.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { WIDE = 700, HIGH = 420 };

static unsigned long long state;
static struct wire to = { .fd = -1 };

static unsigned
roll(unsigned n)
{
	state = state * 6364136223846793005u + 1442695040888963407u;
	return (unsigned)(state >> 33) % n;
}

static bool
there(const struct node *n)
{
	return n != NULL;
}

/* How many pixels aren't the same, and where. Numbers that were rounded in
 * another place may differ a little. */
static int
differs(const struct image *a, const struct image *b, int *at)
{
	int x, y, k, n = 0;

	for (y = 0; y < a->h; y++)
		for (x = 0; x < a->w; x++) {
			uint32_t p = a->px[y * a->stride + x], q = b->px[y *
			    b->stride + x];
			int most = 0;

			for (k = 0; k < 32; k += 8) {
				int d = abs((int)(p >> k & 255) - (int)(q >> k &
				    255));

				most = d > most ? d : most;
			}
			if (most > 6) {
				if (n++ == 0) {
					at[0] = x;
					at[1] = y;
				}
				at[2] = x;
				at[3] = y;
			}
		}
	return n;
}

static void
save(const char *name, const struct image *im)
{
	FILE *f = fopen(name, "wb");
	int i;

	if (f == NULL)
		return;
	fprintf(f, "P6 %d %d 255\n", im->w, im->h);
	for (i = 0; i < im->w * im->h; i++)
		fprintf(f, "%c%c%c", (int)(im->px[i] >> 16 & 255), (int)(
		    im->px[i] >> 8 & 255), (int)(im->px[i] & 255));
	fclose(f);
}

/* Something that can be seen, or nearly */
static struct item *
some_item(struct page *p)
{
	struct layout *l = p->layout;
	int i, from;

	if (l == NULL || l->nitems == 0)
		return NULL;
	from = (int)roll((unsigned)l->nitems);
	for (i = 0; i < l->nitems; i++) {
		struct item *t = &l->items[(from + i) % l->nitems];

		if (t->kind < ITEM_BREAK && t->y + t->h > p->y && t->y < p->y +
		    HIGH && t->box->node != NULL)
			return t;
	}
	return NULL;
}

static struct node *
some_node(struct page *p)
{
	struct item *t = some_item(p);

	return t != NULL ? t->box->node : NULL;
}

static const char *const looks[] = {
	"background: #cfe", "color: red", "background: linear-gradient(red, "
	"blue)", "border-radius: 20px; background: gold", "opacity: 0.5",
	"mask: linear-gradient(90deg, #000, transparent)",
	"transform: translate(7.4px, 3px)", "transform: rotate(4deg)",
	"box-shadow: 4px 6px 12px #0008", "filter: blur(2px)", "overflow: auto;"
	"height: 90px; background: #eef", "outline: 3px solid green",
	"position: fixed; top: 20px; right: 9px; background: #fda", "",
	"height: 180px; overflow: auto; border: 3px solid; border-radius: 12px",
	"position: sticky; top: 0; background: #dff", "text-decoration: "
	"underline; text-shadow: 1px 1px 2px red", "clip-path: circle(40%)",
	"opacity: 0.9; transform: scale(1.1)", "display: none",
};

/* Something that changes how it looks */
static const char *
act(struct page *p)
{
	static const char *const what[] = { "nothing", "scroll", "far", "over",
	    "in", "press", "find", "text", "look", "back", "gone", "look",
	    "in", "scroll", "text", "in" };
	static const char *const words[] = { "Other words", "words Other",
	    "wOther ords", "A longer one, with much more in it than before" };
	int k = (int)roll(COUNT(what)), i;
	struct node *n, *up;
	const char *s;

	switch (k) {
	case 1:
	case 13:
		page_scroll(p, p->x, p->y + (float)roll(240) - 100);
		break;
	case 2:
		page_scroll(p, p->x, (float)roll(4000));
		break;
	case 3:
		page_over(p, some_node(p));
		break;
	case 4:
	case 12:
	case 15:
		/* Whatever in there can be scrolled */
		for (i = 0; i < 40; i++) {
			n = some_node(p);
			while (n != NULL && (n->box == NULL || n->box->full_h <=
			    n->box->h + 1))
				n = n->parent;
			if (n != NULL && n->parent != NULL) {
				n->scroll_y = fminf((float)roll(90) +
				    n->scroll_y, n->box->full_h - n->box->h);
				n->scroll_y = floorf(n->scroll_y);
				layout_items(p->layout, p->w, p->h);
				break;
			}
		}
		break;
	case 5:
		page_press(p, some_node(p));
		break;
	case 6:
		page_find(p, roll(2) ? "e" : "");
		break;
	case 7:
	case 10:
	case 14:
		n = some_node(p);
		up = n != NULL ? n->first : NULL;
		while (up != NULL && up->name != NULL)
			up = up->next;
		if (up == NULL)
			break;
		s = words[roll(COUNT(words))];
		up->text = s;
		up->text_len = k == 10 ? 0 : strlen(s);
		p->need_style = p->need_layout = true;
		break;
	case 8:
	case 11:
		n = some_node(p);
		if (n == NULL || n->tag == TAG_html || n->tag == TAG_body)
			break;
		s = looks[roll(COUNT(looks))];
		node_set(p->doc, n, intern("style", 5), s);
		p->need_style = true;
		break;
	case 9:
		page_scroll(p, 0, 0);
		break;
	default:
		break;
	}
	return what[k];
}

int
main(int argc, char **argv)
{
	static struct places places = { .there = there }, other = { .there =
	    there };
	uint32_t *px[3];
	struct image im[3];
	int i, k, last, round, rounds, bad = 0, parts = 0, all = 0, same = 0;

	if (argc < 4)
		return 2;
	state = strtoull(argv[1], NULL, 10) * 7919 + 1;
	rounds = atoi(argv[2]);
	about.accent = 0xff3b76d6;
	about.to = &to;
	world_base(__builtin_frame_address(0));
	for (i = 0; i < 3; i++) {
		px[i] = xcalloc(WIDE * HIGH, 4);
		im[i] = (struct image){ px[i], WIDE, HIGH, WIDE };
	}
	for (k = 3; k < argc; k++) {
		FILE *f = fopen(argv[k], "rb");
		struct page *p = page_new();
		struct request r = { 0 };
		static char data[1 << 22];
		int64_t now = now_ms();
		int wrong = 0;

		if (f == NULL)
			return 2;
		page_size(p, WIDE, HIGH, 1);
		r.what = WHAT_PAGE;
		r.who = p;
		r.url = xstrdup("http://a.test/");
		r.status = 200;
		r.type = xstrdup("text/html");
		buf_add(&r.data, data, fread(data, 1, sizeof(data), f));
		fclose(f);
		page_got(&r, p, false);
		for (i = 0; i < 4; i++)
			page_ready(p, now += 200);
		last = -1;
		for (round = 0; round < rounds; round++) {
			int at[4], miss[4] = { 0 }, n, was = last;
			const char *did = act(p), *more = roll(4) == 0 ?
			    act(p) : "";
			bool blink = roll(2) != 0, some;

			page_ready(p, ++now);
			page_flush(p, true);	/* it would wait a little */
			inner_work(p, true);
			buf_free(&to.out);
			to.sent = 0;
			last = last == 0 ? 1 : 0;
			some = page_draw(p, &im[last], blink, true, &places,
			    was >= 0 ? &im[was] : NULL, at);
			if (!some) {
				last = was;
				same++;
			} else if (at[0] > 0 || at[1] > 0 || at[2] < WIDE ||
			    at[3] < HIGH)
				parts++;
			all++;
			page_draw(p, &im[2], blink, true, &other, NULL, NULL);
			n = differs(&im[last], &im[2], miss);
			if (n > 0) {
				printf("%s: round %d, %s %s: %d pixels, from "
				    "%d %d (%x, not %x) to %d %d\n", argv[k],
				    round, did, more, n, miss[0], miss[1],
				    im[last].px[miss[1] * WIDE + miss[0]],
				    im[2].px[miss[1] * WIDE + miss[0]],
				    miss[2], miss[3]);
				bad++;
				save("seen.is.ppm", &im[last]);
				save("seen.not.ppm", &im[2]);
				if (++wrong >= 3)
					break;
				last = -1;
				seen_free(&p->seen);
			}
			if (some && places.n != other.n) {
				printf("%s: round %d, %s: %d frames, not %d\n",
				    argv[k], round, did, places.n, other.n);
				bad++;
			}
		}
		page_free(p);
	}
	printf("%d pictures, %d only in part, %d the same, %d bad\n", all, parts,
	    same, bad);
	return bad != 0;
}
