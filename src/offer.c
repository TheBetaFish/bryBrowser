/* SPDX-License-Identifier: 0BSD */
#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "recall.h"

enum { ROWS = 8, ROW_H = 34 };

static struct offer {
	enum { OFFER_GO, OFFER_SEARCH, OFFER_TAB, OFFER_MARK, OFFER_BEEN } is;
	char *url, *title;
	int tab;			/* its id */
	int score;
} row[ROWS + 1];
static int nrows, picked;		/* picked: with the keys, or -1 */
static char *typed;			/* what the user wrote himself */

void
offer_shut(void)
{
	while (nrows > 0) {
		nrows--;
		free(row[nrows].url);
		free(row[nrows].title);
	}
	picked = -1;
	free(typed);
	typed = NULL;
	ui.draw = true;
}

bool
offer_open(void)
{
	return nrows > 0;
}

/* Does a word in s start with that? */
static bool
word_in(const char *s, const char *word)
{
	const char *p = s;
	size_t n = strlen(word);

	while ((p = find_in(p, word)) != NULL) {
		if (p == s || !(is_alpha(p[-1]) || is_digit(p[-1]) || (p[-1] &
		    0x80) != 0))
			return true;
		p += n;
	}
	return false;
}

/* The host as people say it */
static const char *
host_in(const char *url)
{
	const char *p = strstr(url, "://");

	p = p != NULL ? p + 3 : url;
	return starts(p, "www.") ? p + 4 : p;
}

/* How well this fits what was typed, or 0. Every word has to be in there. */
static int
fits(const char *url, const char *title, char *const *word, int nwords)
{
	const char *host = host_in(url);
	int i, score = 0;

	for (i = 0; i < nwords; i++) {
		if (find_in(url, word[i]) == NULL && find_in(title, word[i]) ==
		    NULL)
			return 0;
		score += 1 + (word_in(title, word[i]) ? 6 : 0) + (word_in(host,
		    word[i]) ? 6 : 0) + (starts(host, word[i]) ? 20 : 0);
	}
	return score;
}

static void
put(int is, const char *url, const char *title, int id, int score)
{
	int i;
	struct offer new = { .is = is, .tab = id, .score = score };

	for (i = 1; i < nrows; i++)
		if (row[i].url != NULL && strcmp(row[i].url, url) == 0) {
			if (row[i].score < score)
				row[i].score = score;
			return;
		}
	for (i = nrows; i > 1 && row[i - 1].score < score; i--)
		;
	if (i >= ROWS)
		return;
	new.url = xstrdup(url);
	new.title = xstrdup(title);
	memmove(&row[i + 1], &row[i], sizeof(*row) * (size_t)(nrows - i));
	row[i] = new;
	if (++nrows > ROWS) {
		nrows--;
		free(row[nrows].url);
		free(row[nrows].title);
	}
}

static bool
worth(const char *url)
{
	return !starts(url, "about:start") && !starts(url, "about:blank") &&
	    !starts(url, "data:");
}

/* The rest of a host that begins like that, as it was visited last */
static const char *
rest_of(const char *s)
{
	const char *best = NULL, *h;
	size_t n = strlen(s);
	int i, most = -1;

	if (n == 0 || strpbrk(s, " /:?") != NULL)
		return NULL;
	for (i = nmarks - 1; i >= 0; i--)
		if (starts(marks[i].url, "http") && starts(h = host_in(
		    marks[i].url), s))
			best = h;
	for (i = nbeen - 1; i >= 0 && best == NULL && most < 5000; i--, most++)
		if (starts(been[i].url, "http") && starts(h = host_in(
		    been[i].url), s))
			best = h;
	return best != NULL ? best + n : NULL;
}

void
offer_look(bool more)
{
	char *all, *word[8], *p, *url;
	const char *rest;
	int i, n = 0, looked = 0;

	offer_shut();
	if (!ui.in_bar || ui.bar.text.n == 0)
		return;
	typed = xstrdup(ui.bar.text.p);
	if (more && ui.bar.at == ui.bar.text.n && (rest = rest_of(typed)) !=
	    NULL && strcspn(rest, "/?#") > 0) {
		size_t at = ui.bar.at;

		edit_put(&ui.bar, rest, strcspn(rest, "/?#"));
		ui.bar.at = ui.bar.text.n;
		ui.bar.from = at;
	}
	/* What the Enter key does comes first. */
	url = url_typed(ui.bar.text.p);
	if (url == NULL)
		return;
	i = (int)strlen(searches[settings.search].url);
	row[0] = (struct offer){ .is = strncmp(url, searches[
	    settings.search].url, (size_t)i) == 0 ? OFFER_SEARCH : OFFER_GO,
	    .url = url, .title = xstrdup(ui.bar.text.p) };
	nrows = 1;

	all = xstrdup(typed);
	for (p = strtok(all, " "); p != NULL && n < COUNT(word); p = strtok(
	    NULL, " "))
		word[n++] = p;
	for (i = 0; i < tabs.n && n > 0; i++) {
		struct tab *t = tabs.tab[i];
		int s = i == tabs.cur || !worth(t->url) ? 0 : fits(t->url,
		    tab_title(t), word, n);

		if (s > 0)
			put(OFFER_TAB, t->url, tab_title(t), t->id, s + 12);
	}
	for (i = 0; i < nmarks && n > 0; i++) {
		int s = fits(marks[i].url, marks[i].title, word, n);

		if (s > 0)
			put(OFFER_MARK, marks[i].url, marks[i].title, 0, s + 8);
	}
	/* The last ones first: those that fit as well stay above. */
	for (i = nbeen - 1; i >= 0 && n > 0; i--, looked++) {
		int s = worth(been[i].url) ? fits(been[i].url, been[i].title,
		    word, n) : 0;

		if (s > 0)
			put(OFFER_BEEN, been[i].url, been[i].title, 0, s +
			    (looked < 50 ? 4 : looked < 500 ? 2 : 0) +
			    (strchr(host_in(been[i].url), '/') == NULL ||
			    strchr(host_in(been[i].url), '/')[1] == '\0' ? 5 :
			    0));
	}
	/* The first one says that already. */
	for (i = 1; i < nrows && row[0].is == OFFER_GO; i++)
		if (row[i].is != OFFER_TAB && strcmp(strip_scheme(row[i].url),
		    strip_scheme(row[0].url)) == 0) {
			free(row[0].title);
			row[0].title = row[i].title;
			row[0].is = row[i].is;
			free(row[i].url);
			memmove(&row[i], &row[i + 1], sizeof(*row) *
			    (size_t)(nrows - i - 1));
			nrows--;
			break;
		}
	free(all);
	/* It's most likely where it goes next. An address that isn't known may
	 * only be the first part of another. */
	if (row[0].is != OFFER_GO && row[0].is != OFFER_TAB && nrows > 0)
		net_greet(row[0].is == OFFER_SEARCH ? url_search : row[0].url);
}

static struct area
place(void)
{
	struct area f = field();

	return (struct area){ f.x, f.y + f.h + 4 + ui.rise, f.w, nrows * ROW_H +
	    10 };
}

static void
rows_draw(struct image *im)
{
	static const char *const sign[] = {
		"M12 3A9 9 0 1 0 12 21A9 9 0 1 0 12 3M3 12H21M12 3C7 8 7 16 12 "
		    "21C17 16 17 8 12 3",
		"M10 4A6 6 0 1 0 10 16A6 6 0 1 0 10 4M15 15L20 20",
		"M4 6H20V19H4ZM4 10H20M9 6V10",
		"M12 3L14.6 9.2 21 9.7 16.1 14 17.7 20.5 12 17 6.3 20.5 7.9 14 "
		    "3 9.7 9.4 9.2Z",
		"M12 3A9 9 0 1 1 3 12M12 7V12L16 14M3 5V9H7",
	};
	const struct bde_look *l = &ui.look;
	struct area a = place();
	char ask[60];
	int i;

	snprintf(ask, sizeof(ask), "Search with %s", searches[
	    settings.search].name);
	box(im, a);
	for (i = 0; i < nrows; i++) {
		const struct offer *o = &row[i];
		int y = a.y + 5 + i * ROW_H, x = a.x + 42, w = a.w - 54, k;
		bool on = i == picked || (picked < 0 && i == 0);
		const char *more = o->is == OFFER_TAB ? "Go to that tab" :
		    o->is == OFFER_SEARCH ? ask :
		    strip_scheme(o->url);

		if (on || ui.hot == HOT_OFFER + i)
			bde_round(bde(im), a.x + 5, y, a.w - 10, ROW_H,
			    corner(6), on ? (l->accent & 0xffffff) | 0x38000000
			    : l->hover, on ? (l->accent & 0xffffff) | 0x38000000
			    : l->hover);
		if (o->is == OFFER_SEARCH || !site_icon(im, icon_for(o->url),
		    a.x + 15, y + 9))
			icon(im, a.x + 15, y + 9, 16, sign[o->is], l->soft);
		/* What it is, and behind that where it is */
		k = (int)font_width(o->title, (int)strlen(o->title),
		    &bar_style) + 1;
		if (o->is == OFFER_GO || strcmp(o->title, o->url) == 0) {
			label(im, x, y + 22, w, strip_scheme(o->url),
			    &bar_style, l->ink);
			continue;
		}
		if (k > w * 6 / 10)
			k = w * 6 / 10;
		label(im, x, y + 22, k, o->title, &bar_style, l->ink);
		if (w - k > 60)
			label(im, x + k + 12, y + 22, w - k - 12, more,
			    &small_style, l->soft);
	}
}

void
offer_draw(struct image *im)
{
	lay(im, LAY_OFFER, nrows > 0, place(), -6, rows_draw);
}

int
offer_hot(int x, int y)
{
	struct area a = place();
	int i = (y - a.y - 5) / ROW_H;

	if (nrows == 0 || x < a.x || x >= a.x + a.w || y < a.y || y >= a.y +
	    a.h)
		return HOT_NONE;
	return y < a.y + 5 || i >= nrows ? HOT_OFFER + ROWS : HOT_OFFER + i;
}

bool
offer_key(const struct bde_event *e)
{
	const struct offer *o;

	if (nrows == 0 || (e->key != BDE_UP && e->key != BDE_DOWN) ||
	    (e->mods & (BDE_CTRL | BDE_ALT | BDE_SHIFT)) != 0)
		return false;
	if (e->key == BDE_DOWN)
		picked = picked < 0 ? nrows > 1 ? 1 : 0 : (picked + 1) % nrows;
	else
		picked = picked <= 0 ? nrows - 1 : picked - 1;
	o = &row[picked];
	edit_set(&ui.bar, picked == 0 ? o->is == OFFER_SEARCH ? o->title :
	    strip_scheme(o->url) : o->url);
	ui.bar.at = ui.bar.from = ui.bar.text.n;
	ui.draw = true;
	return true;
}

bool
offer_take(int i, bool other)
{
	struct offer o;
	int k;
	char *url;

	i = i < 0 ? picked : i;
	if (i < 0 || i >= nrows)
		return false;
	o = row[i];
	url = xstrdup(o.url);
	offer_shut();
	ui.in_bar = false;
	for (k = 0; o.is == OFFER_TAB && k < tabs.n; k++)
		if (tabs.tab[k]->id == o.tab) {
			struct tab *was = tab();

			tabs_show(k);
			/* An empty one isn't needed any more. */
			for (k = 0; k < tabs.n && tabs.tab[k] != was; k++)
				;
			if (k < tabs.n && was->npast <= 1 && !worth(was->url))
				tab_shut(k);
			free(url);
			return true;
		}
	if (other)
		tab_new(url, true, NULL);
	else
		tab_visit(url);
	free(url);
	return true;
}
