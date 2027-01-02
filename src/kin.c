/* SPDX-License-Identifier: 0BSD */
#include "kin.h"
#include "vault.h"
#include "cookies.h"
#include "fetch.h"
#include "page.h"
#include "picture.h"
#include "recall.h"
#include "sock.h"
#include "view.h"

#include <math.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>

enum {
	INSIDE_MOST = 64,		/* frames and workers of one tab */
	DEEP_MOST = 8,
	LIVE_MOST = 60,			/* connections of one page */
	PORTS_MOST = 4000,
	LATE_MOST = 64 << 20,		/* bytes that wait for a page */
	ACTED = 5000,			/* ms: the user did that */
};

const char kin_nobody[] = "data:,";

/* ---- The tree ---- */

struct tab *
tab_top(struct tab *t)
{
	while (t->up != NULL)
		t = t->up;
	return t;
}

struct tab *
tab_next_in(const struct tab *top, struct tab *t)
{
	if (t->kids != NULL)
		return t->kids;
	while (t != top) {
		if (t->next != NULL)
			return t->next;
		t = t->up;
	}
	return NULL;
}

/* All that there are: begin with NULL, and i at 0 */
static struct tab *
any_next(struct tab *t, int *i)
{
	if (t != NULL)
		t = tab_next_in(tabs.tab[*i - 1], t);
	return t != NULL ? t : *i < tabs.n ? tabs.tab[(*i)++] : NULL;
}

struct tab *
tab_of_cell(int cell)
{
	struct tab *t = NULL;
	int i = 0;

	while ((t = any_next(t, &i)) != NULL)
		if (t->live && t->cell == cell)
			return t;
	return NULL;
}

static struct tab *
tab_of_id(int id)
{
	struct tab *t = NULL;
	int i = 0;

	while (id != 0 && (t = any_next(t, &i)) != NULL)
		if (t->id == id)
			return t;
	return NULL;
}

struct tab *
tab_says(struct tab *top)
{
	struct tab *t;

	for (t = top; t != NULL; t = tab_next_in(top, t))
		if (t->said != NULL && t->live)
			return t;
	return NULL;
}

bool
tab_stuck(struct tab *top)
{
	struct tab *t;

	for (t = top; t != NULL; t = tab_next_in(top, t))
		if (t->stuck)
			return true;
	return false;
}

struct tab *
tab_keys(struct tab *top)
{
	return top->keys != NULL ? top->keys : top;
}

const struct tab *
tab_under(const struct tab *top)
{
	return top->hover != NULL ? top->hover : top;
}

int
tabs_wait(struct pollfd *f, int most)
{
	struct tab *t = NULL;
	int i = 0, n = 0;

	while ((t = any_next(t, &i)) != NULL && n < most)
		if (t->live)
			f[n++] = (struct pollfd){ t->to.fd, (short)(POLLIN |
			    (wire_waits(&t->to) ? POLLOUT : 0)), 0 };
	return n;
}

void
tabs_flush(void)
{
	struct tab *t = NULL;
	int i = 0;

	while ((t = any_next(t, &i)) != NULL)
		if (t->live)
			wire_flush(&t->to, false);
}

/* ---- Whose rights it has ---- */

const char *
kin_rights(const struct tab *t)
{
	return t->from != NULL ? t->from : t->url;
}

void
kin_origin(struct tab *t)
{
	const char *rights = kin_rights(t);
	const struct tab *u;
	struct url at;

	free(t->origin);
	free(t->within);
	free(t->jar);
	t->origin = url_origin(rights);
	t->within = NULL;
	for (u = t->up; u != NULL && t->within == NULL; u = u->up)
		if (!site_same(rights, kin_rights(u)))
			t->within = xstrdup(url_split(kin_rights(tab_top(t)),
			    &at) && at.host[0] != '\0' ? site_of(at.host) :
			    "local");
	/* Files have no site, so each is on its own. */
	if (starts(rights, "file:")) {
		t->jar = xstrndup(rights, strcspn(rights, "?#"));
		return;
	}
	t->jar = t->within != NULL ? xprintf("%s#within=%s", t->origin,
	    t->within) : xstrdup(t->origin);
}

void
kin_mark(const struct tab *t, struct request *r)
{
	if (t->up == NULL)
		return;
	free(r->top);
	free(r->within);
	r->top = xstrdup(tab_top((struct tab *)(uintptr_t)t)->url);
	r->within = t->within != NULL ? xstrdup(t->within) : NULL;
}

/* A frame's next page isn't there yet, but it's asked for with cookies. */
void
kin_mark_next(const struct tab *t, const char *url, struct request *r)
{
	struct tab next = { .up = t->up, .url = (char *)(uintptr_t)url };

	if (t->up == NULL)
		return;
	kin_origin(&next);
	kin_mark(&next, r);
	free(next.origin);
	free(next.within);
	free(next.jar);
}

void
kin_tell(struct tab *t)
{
	struct buf *b = wire_begin(&t->to, TO_KIN);
	const struct tab *u = t->up;

	put_int(b, t->kind);
	put_int(b, t->box);
	put_int(b, u != NULL && u->up == NULL);
	put_int(b, t->bare);
	put_int(b, t->up == NULL && tab_of_id(t->opener) != NULL);
	put_text(b, t->origin);
	put_text(b, t->from);
	put_text(b, t->base);
	put_text(b, t->name);
	put_text(b, u != NULL && starts(u->origin, "http") ? u->origin : NULL);
	wire_end(&t->to);
}

/* ---- Frames and workers ---- */

/* Does a rule like *.site.test:8080 mean this page? */
static bool
source_fits(const char *s, size_t n, const char *page, const char *self)
{
	char *rule = xstrndup(s, n), *host, *port;
	struct url u;
	bool r = false;

	if (!url_split(page, &u))
		r = false;
	else if (strcmp(rule, "*") == 0)
		r = starts(page, "http");
	else if (same(rule, "'self'"))
		r = url_same_origin(page, self);
	else if (n > 1 && rule[n - 1] == ':')
		r = starts(page, rule);
	else {
		host = strstr(rule, "://");
		if (host != NULL) {
			*host = '\0';
			r = same(rule, u.scheme) || (same(rule, "http") && same(
			    u.scheme, "https"));
			host += 3;
		} else {
			struct url own;

			host = rule;
			r = url_split(self, &own) && (strcmp(own.scheme,
			    u.scheme) == 0 || strcmp(u.scheme, "https") == 0);
		}
		host[strcspn(host, "/")] = '\0';
		port = strrchr(host, ':');
		if (port != NULL) {
			*port++ = '\0';
			r = r && (strcmp(port, "*") == 0 || atoi(port) ==
			    u.port);
		} else
			r = r && u.port == (strcmp(u.scheme, "https") == 0 ?
			    443 : 80);
		if (starts(host, "*.")) {
			size_t h = strlen(u.host), k = strlen(host + 1);

			r = r && h > k && same(u.host + h - k, host + 1);
		} else
			r = r && same(u.host, host);
	}
	free(rule);
	return r;
}

/* Other pages can only have it in a frame if it agrees: they could lay it under
 * something else, and have the user click on it without knowing. */
const char *
kin_refused(const struct tab *t, const struct request *r)
{
	static const char why[] = "This page doesn't want to be shown inside "
	    "of another one.";
	const char *p = r->heads, *self = r->final != NULL ? r->final : r->url;
	const struct tab *u;
	bool said = false, deny = false, own = false;

	if (t->up == NULL)
		return NULL;
	while (p != NULL && *p != '\0') {
		const char *end = strchr(p, '\n'), *v, *z;

		if (end == NULL)
			break;
		if (starts(p, "content-security-policy:")) {
			char *line = xstrndup(p + 24, (size_t)(end - p - 24));
			bool fine = true;

			v = find_in(line, "frame-ancestors");
			if (v != NULL) {
				said = true;
				v += 15;
				z = v + strcspn(v, ";,");
				for (u = t->up; u != NULL; u = u->up) {
					const char *q = v;
					bool one = false;

					while (q < z && !one) {
						size_t n;

						q += strspn(q, " \t");
						if (q >= z)
							break;
						n = strcspn(q, " \t;,");
						one = source_fits(q, n,
						    kin_rights(u), self);
						q += n;
					}
					fine = fine && one;
				}
			}
			free(line);
			if (!fine)
				return why;
		} else if (starts(p, "x-frame-options:")) {
			v = p + 16 + strspn(p + 16, " \t");
			deny = deny || starts(v, "deny");
			own = own || starts(v, "sameorigin");
		}
		p = end + 1;
	}
	if (said)
		return NULL;
	for (u = t->up; u != NULL && own; u = u->up)
		deny = deny || !url_same_origin(self, kin_rights(u));
	return deny ? why : NULL;
}

void
kin_loaded(struct tab *t)
{
	struct buf *b;

	if (t->loaded)
		return;
	t->loaded = true;
	if (t->up == NULL || !t->up->live)
		return;
	b = wire_begin(&t->up->to, TO_LOADED);
	put_int(b, t->inner);
	put_int(b, false);
	wire_end(&t->up->to);
}

static void
drop(struct tab *t)
{
	struct tab **at;

	for (at = &t->up->kids; *at != t; at = &(*at)->next)
		;
	*at = t->next;
	tab_free(t);
}

/* FROM_INNER: id, KIN_..., url, its text or NULL, name, box, bare. The text is
 * of srcdoc="...", or a worker's script. */
static void
kin_inner(struct tab *t, struct reader *r)
{
	int id = get_num(r, 1, 1 << 30), kind = get_num(r, KIN_FRAME,
	    KIN_MODULE), count = 0, deep = 0, twice = 0;
	const char *url = get_line(r), *text, *name, *rules, *rights =
	    kin_rights(t);
	size_t n = 0;
	unsigned box;
	bool bare, has, alone, fine, ad;
	struct tab *k, *u;

	has = get_num(r, 0, 1) != 0;
	text = get_bytes(r, &n);
	name = get_text(r);
	box = (unsigned)get_num(r, 0, BOX_ALL);
	bare = get_num(r, 0, 1) != 0;
	rules = get_text(r);
	if (r->bad || strlen(url) > 2 << 20 || (name != NULL && strlen(name) >
	    1000))
		return;
	for (k = t->kids; k != NULL && k->inner != id; k = k->next)
		;
	if (k != NULL && (k->kind != kind || kind != KIN_FRAME)) {
		drop(k);
		k = NULL;
	}
	for (u = tab_top(t); u != NULL; u = tab_next_in(tab_top(t), u))
		count++;
	for (u = t; u != NULL; u = u->up) {
		deep++;
		twice += starts(url, "http") && url_same_page(u->url, url);
	}
	fine = k != NULL || (count <= INSIDE_MOST && deep <= DEEP_MOST);
	/* Without this, a page that shows itself would never end. */
	fine = fine && (kind != KIN_FRAME || twice < 2);
	/* Scripts of other sites don't get this one's rights. */
	if (kind != KIN_FRAME && !has)
		fine = fine && url_same_origin(rights, url);
	ad = kind == KIN_FRAME && !has && ads_blocked(tab_top(t)->url, url);
	if (!fine || ad) {
		struct buf *b = wire_begin(&t->to, kind != KIN_FRAME ?
		    TO_FAILED : TO_LOADED);

		put_int(b, id);
		if (kind != KIN_FRAME)
			put_text(b, "The worker can't be started.");
		else
			put_int(b, ad);
		if (ad && k != NULL)
			drop(k);
		tab_top(t)->ads += ad;
		wire_end(&t->to);
		return;
	}
	if (k == NULL) {
		struct tab **at;

		k = tab_bare();
		k->up = t;
		k->kind = kind;
		k->inner = id;
		k->big = 1;
		k->pw = (int)(300 * tabs.zoom);
		k->ph = (int)(150 * tabs.zoom);
		k->cut[2] = k->cut[3] = 0;
		for (at = &t->kids; *at != NULL; at = &(*at)->next)
			;
		*at = k;
	}
	free(k->name);
	k->name = name != NULL ? xstrdup(name) : NULL;
	k->box = kind == KIN_FRAME ? box | t->box : t->box;
	k->bare = bare;
	k->loaded = false;
	tab_stop_loading(k);
	alone = (k->box & BOX_ORIGIN) != 0;
	if (kind != KIN_FRAME) {
		tab_text(k, has && !starts(url, "blob:") ? "about:blank" : url,
		    has ? "worker/text" : "worker/url", has ? text : url,
		    has ? n : strlen(url), rights, !has ? NULL :
		    t->base != NULL ? t->base : t->url, rules);
		return;
	}
	if (has || starts(url, "about:") || *url == '\0')
		tab_text(k, !has ? "about:blank" : starts(url, "blob:") ? url :
		    "about:srcdoc", "text/html",
		    has ? text : "", has ? n : 0, alone ? kin_nobody : rights,
		    t->base != NULL ? t->base : t->url, rules);
	else if (page_allowed(rights, url) && !(starts(rights, "https:") &&
	    starts(url, "http:")))
		tab_load(k, url, NULL, 0, NULL, rights);
	else
		tab_text(k, "about:blank", "text/html", "", 0, kin_nobody, NULL,
		    NULL);
}

void
kin_place(struct tab *t)
{
	struct tab *top = tab_top(t), *k;

	for (k = t->kids; k != NULL; k = k->next) {
		int shown = k->kind != KIN_FRAME ? SHOW_AWAKE : t->shown ==
		    SHOW_IT && !k->seen ? SHOW_AWAKE : t->shown;

		tab_place(k, k->pw, k->ph, shown, top->in_use, top->keys == k &&
		    top->active);
	}
}

static void
kin_places(struct tab *t, struct reader *r)
{
	struct tab *k;
	int v[11], id, i, down = 0;

	for (k = t->kids; k != NULL; k = k->next)
		k->seen = false;
	/* On the page, or in the window */
	if (r->p < r->end && get_num(r, 0, 1) != 0)
		down = t->reel.shown;
	while (r->p < r->end && !r->bad) {
		id = get_num(r, 1, 1 << 30);
		for (i = 0; i < 8; i++)
			v[i] = get_num(r, -10000000, 10000000);
		v[8] = (int)get_int(r);
		v[9] = get_num(r, 0, 1);
		v[10] = get_num(r, 0, 1000000);
		for (k = t->kids; k != NULL && k->inner != id; k = k->next)
			;
		if (r->bad || k == NULL || k->kind != KIN_FRAME)
			continue;
		k->px = v[0];
		k->py = v[1] - down;
		k->pw = v[2] < 1 ? 1 : v[2] > 8000 ? 8000 : v[2];
		k->ph = v[3] < 1 ? 1 : v[3] > 16000 ? 16000 : v[3];
		/* Not more than a large screen has, several times */
		if ((int64_t)k->pw * k->ph > 24000000)
			k->ph = 24000000 / k->pw;
		for (i = 0; i < 4; i++)
			k->cut[i] = v[4 + i] - (i & 1 ? down : 0);
		k->back = (uint32_t)v[8] | 0xff000000;
		k->mouse = v[9] != 0;
		k->big = v[10] < 100 ? 0.01f : (float)v[10] / 10000;
		k->seen = v[4] < v[6] && v[5] < v[7];
	}
	kin_place(t);
}

/* ---- Pictures ---- */

/* Another color from a picture that's drawn smaller or larger: what's all
 * around that place, each as much as it takes part */
static uint32_t
between(const uint32_t *px, int w, int h, float x, float y, float zoom)
{
	int n = zoom >= 1 ? 1 : zoom > 0.25f ? (int)ceilf(1 / zoom) : 4, i, j,
	    c, ix, iy;
	float sum[4] = { 0 }, fx, fy, much;
	uint32_t r = 0;

	/* n * n places in what becomes one point, and four points for each */
	for (i = 0; i < n * n * 4; i++) {
		fx = x + (((float)(i / 4 % n) + 0.5f) / (float)n - 0.5f) /
		    zoom - 0.5f;
		fy = y + (((float)(i / 4 / n) + 0.5f) / (float)n - 0.5f) /
		    zoom - 0.5f;
		ix = (int)floorf(fx);
		iy = (int)floorf(fy);
		fx -= (float)ix;
		fy -= (float)iy;
		much = (i & 1 ? fx : 1 - fx) * (i & 2 ? fy : 1 - fy);
		ix += i & 1;
		iy += i >> 1 & 1;
		ix = ix < 0 ? 0 : ix < w ? ix : w - 1;
		iy = iy < 0 ? 0 : iy < h ? iy : h - 1;
		for (c = 0; c < 4; c++)
			sum[c] += much * (float)(px[(size_t)iy * (size_t)w +
			    (size_t)ix] >> c * 8 & 255);
	}
	for (c = 0; c < 4; c++) {
		j = (int)(sum[c] / (float)(n * n) + 0.5f);
		r |= (uint32_t)(j > 255 ? 255 : j) << c * 8;
	}
	return r;
}

static int
near(float v)
{
	return (int)floorf(fminf(fmaxf(v, -1e8f), 1e8f) + 0.5f);
}

/* The page around a frame has a hole there, as deep as the frame can be seen,
 * and may have drawn something over it: its own picture goes on top. */
static void
draw_in(struct tab *t, uint32_t *px, int stride, float ox, float oy, float
    zoom, const int *cut, uint32_t back)
{
	const uint32_t *front = t->made != NULL ? t->made : tab_front(t);
	int ax = near(ox), ay = near(oy), x0 = ax, y0 = ay, x1, y1, y, x, w, h;
	struct tab *k;

	w = t->up != NULL && front == NULL ? t->pw : t->front_w;
	h = t->up != NULL && front == NULL ? t->ph : t->front_h;
	x1 = zoom == 1 ? ax + w : near(ox + (float)w * zoom);
	y1 = zoom == 1 ? ay + h : near(oy + (float)h * zoom);
	x0 = cut[0] > x0 ? cut[0] : x0;
	y0 = cut[1] > y0 ? cut[1] : y0;
	x1 = cut[2] < x1 ? cut[2] : x1;
	y1 = cut[3] < y1 ? cut[3] : y1;
	/* All of the hole: it can be somewhat larger than the page in it. */
	for (y = cut[1]; y < cut[3]; y++)
		for (x = cut[0]; x < cut[2]; x++)
			px[(size_t)y * (size_t)stride + (size_t)x] = back;
	if (x1 <= x0 || y1 <= y0)
		return;
	for (k = t->kids; k != NULL && front != NULL; k = k->next) {
		int in[4], i;

		if (!k->seen)
			continue;
		for (i = 0; i < 4; i++)
			in[i] = near((i & 1 ? oy : ox) + (float)k->cut[i] *
			    zoom);
		in[0] = in[0] > x0 ? in[0] : x0;
		in[1] = in[1] > y0 ? in[1] : y0;
		in[2] = in[2] < x1 ? in[2] : x1;
		in[3] = in[3] < y1 ? in[3] : y1;
		draw_in(k, px, stride, ox + (float)k->px * zoom, oy + (float)
		    k->py * zoom, zoom * k->big, in, k->back);
	}
	for (y = y0; y < y1 && front != NULL && zoom != 1; y++)
		for (x = x0; x < x1; x++) {
			uint32_t c = between(front, t->front_w, t->front_h,
			    ((float)x + 0.5f - ox) / zoom, ((float)y + 0.5f -
			    oy) / zoom, zoom);

			over_pixels(px + (size_t)y * (size_t)stride + x, &c,
			    255, 1);
		}
	for (y = y0; y < y1 && front != NULL && zoom == 1; y++)
		over_pixels(px + (size_t)y * (size_t)stride + x0, front +
		    (size_t)(y - ay) * (size_t)t->front_w + (x0 - ax), 255, x1 -
		    x0);
	tab_drawn(t);
}

void
tab_finish(struct tab *t, uint32_t *px, int w, int h)
{
	size_t n = (size_t)w * (size_t)h, i;
	uint32_t *page = xmalloc(n * 4 + 1);
	int cut[4];
	struct tab *k;

	memcpy(page, px, n * 4);
	for (i = 0; i < n; i++)
		px[i] = tabs.dark ? 0xff1c1c1e : 0xffffffff;
	for (k = t->kids; k != NULL; k = k->next) {
		if (!k->seen)
			continue;
		cut[0] = k->cut[0] > 0 ? k->cut[0] : 0;
		cut[1] = k->cut[1] > 0 ? k->cut[1] : 0;
		cut[2] = k->cut[2] < w ? k->cut[2] : w;
		cut[3] = k->cut[3] < h ? k->cut[3] : h;
		draw_in(k, px, w, (float)k->px, (float)k->py, k->big, cut,
		    k->back);
	}
	for (i = 0; i < (size_t)h; i++)
		over_pixels(px + i * (size_t)w, page + i * (size_t)w, 255, w);
	free(page);
}

bool
tab_ready(const struct tab *t)
{
	const struct tab *k;

	for (k = t->kids; k != NULL; k = k->next)
		if (k->seen && k->live && (tab_front(k) == NULL || k->front_w !=
		    k->pw || k->front_h != k->ph || !tab_ready(k)))
			return false;
	return true;
}

bool
tab_frames(const struct tab *t)
{
	const struct tab *k;

	for (k = t->kids; k != NULL && !k->seen; k = k->next)
		;
	return k != NULL;
}

bool
tab_draw(struct tab *t, uint32_t *px, int w, int h, int stride)
{
	const uint32_t *front = tab_front(t);
	int y, cut[4] = { 0, 0, w, h };

	if (front == NULL)
		return false;
	if (tab_frames(t)) {
		if (t->reel.on) {
			t->made = xmalloc((size_t)t->front_w * (size_t)
			    t->front_h * 4);
			reel_draw(t, t->made, t->front_w, 0, 0, t->front_w,
			    t->front_h);
		}
		draw_in(t, px, stride, 0, 0, 1, cut, tabs.dark ? 0xff1c1c1e :
		    0xffffffff);
		free(t->made);
		t->made = NULL;
	} else if (t->reel.on)
		reel_draw(t, px, stride, 0, 0, w, h);
	else {
		w = w < t->front_w ? w : t->front_w;
		h = h < t->front_h ? h : t->front_h;
		for (y = 0; y < h; y++)
			memcpy(px + (size_t)y * (size_t)stride, front +
			    (size_t)y * (size_t)t->front_w, (size_t)w * 4);
	}
	tab_drawn(t);
	return true;
}

/* ---- The mouse ---- */

/* The page that's to be seen at that point of the outermost one */
static struct tab *
under(struct tab *t, int x, int y)
{
	for (;;) {
		const uint32_t *front = tab_front(t);
		struct tab *k, *hit = NULL;

		if (front == NULL || x < 0 || y < 0 || x >= t->front_w || y >=
		    t->front_h)
			return t;
		if ((t->reel.on ? reel_pixel(t, x, y) : front[(size_t)y *
		    (size_t)t->front_w + (size_t)x]) >> 24 >= 128)
			return t;
		for (k = t->kids; k != NULL; k = k->next)
			if (k->seen && k->mouse && k->live && x >= k->cut[0] &&
			    y >= k->cut[1] && x < k->cut[2] && y < k->cut[3] &&
			    x >= k->px && y >= k->py && (float)(x - k->px) <
			    (float)k->pw * k->big && (float)(y - k->py) <
			    (float)k->ph * k->big)
				hit = k;
		if (hit == NULL)
			return t;
		x = (int)((float)(x - hit->px) / hit->big);
		y = (int)((float)(y - hit->py) / hit->big);
		t = hit;
	}
}

/* From a place in the tab to one in the frame */
static void
place_in(const struct tab *t, int *x, int *y)
{
	if (t->up == NULL)
		return;
	place_in(t->up, x, y);
	*x = (int)((float)(*x - t->px) / t->big);
	*y = (int)((float)(*y - t->py) / t->big);
}

static void
mouse_say(struct tab *t, int what, int x, int y, int button, int clicks,
    unsigned mods, float wheel)
{
	struct buf *b;

	if (!t->live)
		return;
	place_in(t, &x, &y);
	b = wire_begin(&t->to, TO_MOUSE);
	put_int(b, what);
	put_int(b, x);
	put_int(b, y);
	put_int(b, button);
	put_int(b, clicks);
	put_int(b, mods);
	put_real(b, (double)wheel);
	wire_end(&t->to);
	if (what != MOUSE_MOVE && what != MOUSE_LEAVE)
		tab_ping(t);
}

/* The keys go there from now on, and the pages around it know. */
static void
keys_to(struct tab *top, struct tab *t)
{
	struct tab *k;

	if (tab_keys(top) == t)
		return;
	top->keys = t != top ? t : NULL;
	for (k = top; k != NULL; k = tab_next_in(top, k)) {
		struct tab *in;
		int id = 0;

		for (in = t; in != NULL && id == 0; in = in->up)
			if (in->up == k)
				id = in->inner;
		if (k->live && (k == top || k->kind == KIN_FRAME)) {
			put_int(wire_begin(&k->to, TO_IN), id);
			wire_end(&k->to);
		}
	}
}

void
tab_mouse(struct tab *top, int what, int x, int y, int button, int clicks,
    unsigned mods, float wheel)
{
	struct tab *t = what == MOUSE_LEAVE ? top : top->held != NULL &&
	    what != MOUSE_WHEEL ? top->held : under(top, x, y);

	if (tab_says(top) != NULL)
		return;
	top->at_x = x;
	top->at_y = y;
	if (what == MOUSE_WHEEL)
		top->wheeled = now_ms();
	if (tab_under(top) != t && tab_under(top)->live)
		mouse_say((struct tab *)(uintptr_t)tab_under(top), MOUSE_LEAVE,
		    0, 0, 0, 0, 0, 0);
	top->hover = t != top ? t : NULL;
	if (what == MOUSE_DOWN) {
		if (button == 1)
			top->held = t;
		keys_to(top, t);
	} else if (what == MOUSE_UP && button == 1)
		top->held = NULL;
	/* The window does it itself, and the page only hears of it. */
	if (what == MOUSE_WHEEL && t == top && mods == 0 && reel_wheel(t, x, y,
	    wheel))
		button = 1;
	mouse_say(t, what, x, y, button, clicks, mods, wheel);
}

/* The frame had nothing to scroll: it's for the page around it. */
static void
hear_wheel(struct tab *t, struct reader *r)
{
	float wheel = (float)get_real(r);
	unsigned mods = (unsigned)get_num(r, 0, 255);
	struct tab *top = tab_top(t);

	if (r->bad || t->up == NULL || !(wheel > -1000 && wheel < 1000) ||
	    now_ms() - top->wheeled > 2000)
		return;
	mouse_say(t->up, MOUSE_WHEEL, top->at_x, top->at_y, 0, 0, mods, wheel);
}

/* ---- What pages say to each other ---- */

/* The one that t means. Those that it opened, or that opened it, needn't be in
 * the same tab. */
struct tab *
kin_find(const struct tab *t, int who, int id)
{
	struct tab *k = NULL;
	int i = 0;

	switch ((enum who)who) {
	case WHO_INNER:
		for (k = t->kids; k != NULL && k->inner != id; k = k->next)
			;
		return k;
	case WHO_UP:
		return t->up;
	case WHO_TOP:
		return tab_top((struct tab *)(uintptr_t)t);
	case WHO_OPENED:
		while (id != 0 && (k = any_next(k, &i)) != NULL)
			if (k->opener == t->id && k->opened == id)
				return k;
		return NULL;
	case WHO_OPENER:
		return tab_of_id(t->opener);
	case WHO_OTHER:
		k = tab_of_id(id);
		return k != NULL && k->up != NULL && tab_top(k) == tab_top(
		    (struct tab *)(uintptr_t)t) ? k : NULL;
	}
	return NULL;
}

/* How t knows that one */
static int
who_is(const struct tab *t, const struct tab *k, int *id)
{
	*id = 0;
	if (k->up == t) {
		*id = k->inner;
		return WHO_INNER;
	}
	if (t->up == k)
		return WHO_UP;
	if (t->opener == k->id)
		return WHO_OPENER;
	if (k->opener == t->id) {
		*id = k->opened;
		return WHO_OPENED;
	}
	if (k->up == NULL)
		return WHO_TOP;
	*id = k->id;
	return WHO_OTHER;
}

/* A frame in another window, by its name or by which one it is: who and id, as
 * for t. With "" how many there are. Any page may know that of any other. */
char *
kin_look(const struct tab *t, struct reader *r)
{
	int who = get_num(r, WHO_INNER, WHO_OTHER), id = (int)get_int(r), n = 0;
	const char *name = get_line(r);
	bool count = *name == '\0', nth = !count && strlen(name) < 9 &&
	    name[strspn(name, "0123456789")] == '\0';
	struct tab *k = r->bad ? NULL : kin_find(t, who, id);

	if (k == NULL)
		return NULL;
	for (k = k->kids; k != NULL; k = k->next) {
		if (k->kind != KIN_FRAME)
			continue;
		if (!count && (nth ? n == atoi(name) : k->name != NULL &&
		    strcmp(k->name, name) == 0))
			break;
		n++;
	}
	if (count)
		return xprintf("%d", n);
	if (k == NULL)
		return NULL;
	who = who_is(t, k, &id);
	return k == t || kin_find(t, who, id) == k ? xprintf("%d %d", k == t ?
	    -1 : who, id) : NULL;
}

/* Ends of channels: the page that has it now */
static struct port {
	struct port *next;
	char *name;
	struct tab *t;
} *ports;
static int nports;

static struct port *
port_find(const char *name)
{
	struct port *p;

	for (p = ports; p != NULL; p = p->next)
		if (strcmp(p->name, name) == 0)
			return p;
	return NULL;
}

static void
port_at(const char *name, struct tab *from, struct tab *to)
{
	struct port *p = port_find(name);

	if (p != NULL && p->t != from)
		return;
	if (p == NULL) {
		if (nports >= PORTS_MOST || strlen(name) != 32)
			return;
		p = xcalloc(1, sizeof(*p));
		p->name = xstrdup(name);
		p->next = ports;
		ports = p;
		nports++;
	}
	p->t = to;
}

/* Does it still take something? A page can be drowned by another one. */
static bool
listens(const struct tab *t)
{
	return t != NULL && t->live && t->to.out.n - t->to.sent < LATE_MOST;
}

/* The rest of what t says goes there, and with it these ends of channels: n
 * and their names. */
static void
pass_on(struct tab *t, struct tab *to, struct buf *b, struct reader *r)
{
	const char *names[64];
	int n = get_num(r, 0, COUNT(names)), i;

	for (i = 0; i < n; i++)
		names[i] = get_line(r);
	if (r->bad)
		n = 0;
	put_int(b, n);
	for (i = 0; i < n; i++) {
		put_text(b, names[i]);
		port_at(names[i], t, to);
	}
	buf_add(b, r->p, r->bad ? 0 : (size_t)(r->end - r->p));
	wire_end(&to->to);
}

static void
hear_post(struct tab *t, struct reader *r)
{
	int who = get_num(r, WHO_INNER, WHO_OTHER), id = (int)get_int(r), from;
	const char *want = get_line(r);
	struct tab *to = r->bad ? NULL : kin_find(t, who, id);
	struct buf *b;

	if (!listens(to) || to == t || (strcmp(want, "*") != 0 && (strcmp(want,
	    to->origin) != 0 || strcmp(want, "null") == 0)))
		return;
	from = who_is(to, t, &id);
	b = wire_begin(&to->to, TO_POSTED);
	put_int(b, from);
	put_int(b, id);
	put_text(b, t->origin);
	pass_on(t, to, b, r);
}

static void
hear_port(struct tab *t, struct reader *r)
{
	const char *name = get_line(r);
	struct port *p = port_find(name);
	struct buf *b;

	if (r->bad || p == NULL || !listens(p->t))
		return;
	b = wire_begin(&p->t->to, TO_PORT);
	put_text(b, name);
	pass_on(t, p->t, b, r);
}

/* BroadcastChannel: for all of the same site */
static void
hear_cast(struct tab *t, struct reader *r)
{
	const char *name = get_line(r);
	struct tab *k = NULL;
	int i = 0;

	if (r->bad || strcmp(t->origin, "null") == 0)
		return;
	while ((k = any_next(k, &i)) != NULL)
		if (k != t && listens(k) && strcmp(k->jar, t->jar) == 0) {
			struct buf *b = wire_begin(&k->to, TO_CAST);

			put_text(b, name);
			buf_add(b, r->p, (size_t)(r->end - r->p));
			wire_end(&k->to);
		}
}

/* ---- Windows that a script opened ---- */

struct tab *
kin_opened(struct tab *t, int id, const char *url, bool show)
{
	struct tab *n = tab_new(url, show, t);

	if (n != NULL) {
		n->opener = t->id;
		n->opened = id;
		if (n->live)
			kin_tell(n);
	}
	return n;
}

static void
gone_tell(struct tab *t, int who, int id)
{
	struct buf *b;

	if (t == NULL || !t->live)
		return;
	b = wire_begin(&t->to, TO_GONE);
	put_int(b, who);
	put_int(b, id);
	wire_end(&t->to);
}

/* ---- Connections that stay ---- */

struct live {
	struct live *next;
	struct sock *sock;
	int id;
};

static void
live_drop(struct tab *t, int id)
{
	struct live **at, *l;

	for (at = &t->lives; (l = *at) != NULL && l->id != id; at = &l->next)
		;
	if (l == NULL)
		return;
	*at = l->next;
	sock_drop(l->sock);
	free(l);
}

static void
sock_tell(struct tab *t, int id, int what, const void *p, size_t n, int code,
    bool clean)
{
	struct buf *b;

	if (!t->live)
		return;
	b = wire_begin(&t->to, TO_SOCK);
	put_int(b, id);
	put_int(b, what);
	put_bytes(b, p, n);
	put_int(b, code);
	put_int(b, clean);
	wire_end(&t->to);
}

static bool
kinds_fine(const char *s)
{
	for (; *s != '\0'; s++)
		if (*s <= ' ' ? *s != ' ' : *s >= 127 || strchr("()<>@:\\\"/[]?="
		    "{}", *s) != NULL)
			return false;
	return true;
}

static void
hear_sock(struct tab *t, struct reader *r)
{
	int id = get_num(r, 1, 1 << 30), what = get_num(r, LIVE_OPEN,
	    LIVE_DROP), code;
	const char *s, *kinds, *rights = kin_rights(t);
	struct sock *k;
	struct live *l;
	int n = 0;
	size_t len;

	if (r->bad)
		return;
	for (l = t->lives; l != NULL && l->id != id; l = l->next)
		n++;
	switch (what) {
	case LIVE_OPEN:
		s = get_line(r);
		kinds = get_line(r);
		for (l = t->lives, n = 0; l != NULL; l = l->next) {
			n++;
			if (l->id == id)
				return;
		}
		k = NULL;
		/* An open one could tell a safe page anything. */
		if (!r->bad && n < LIVE_MOST && strlen(s) < 100000 && strlen(
		    kinds) < 4000 && kinds_fine(kinds) && (starts(s, "wss:") ||
		    (starts(s, "ws:") && !starts(rights, "https:")))) {
			char *to = xprintf("http%s", s + 2);
			const char *at = t->up != NULL ? tab_top(t)->url :
			    t->url;
			struct sock_wish w = { s, t->origin, kinds,
			    compat_for(at) ? NET_COMPAT : NET_AGENT, t->within,
			    !site_same(rights, to) };

			if (tab_offline(t, s))
				;
			else if (ads_blocked(tab_top(t)->url, to))
				tab_top(t)->ads++;
			else
				k = sock_open(&w, t, id);
			free(to);
		}
		if (k == NULL) {
			sock_tell(t, id, SOCK_ENDED, "", 0, 1006, false);
			return;
		}
		l = xcalloc(1, sizeof(*l));
		l->sock = k;
		l->id = id;
		l->next = t->lives;
		t->lives = l;
		break;
	case LIVE_TEXT:
	case LIVE_BYTES:
		s = get_bytes(r, &len);
		if (l != NULL && !r->bad && (what == LIVE_BYTES || utf8_valid(s,
		    len)))
			sock_send(l->sock, what == LIVE_TEXT, s, len);
		break;
	case LIVE_END:
		code = get_num(r, 0, 4999);
		s = get_bytes(r, &len);
		if (l != NULL && !r->bad && utf8_valid(s, len))
			sock_close(l->sock, code, s, len);
		break;
	case LIVE_DROP:
		live_drop(t, id);
		break;
	}
}

void
kin_network(void)
{
	struct heard *h;

	while ((h = sock_next()) != NULL) {
		struct tab *t = h->who;

		/* What it can't take any more is lost, and with it all sense in
		 * the rest. */
		if (!listens(t) && h->what != SOCK_ENDED) {
			sock_tell(t, h->id, SOCK_ENDED, "", 0, 1006, false);
			live_drop(t, h->id);
		} else {
			sock_tell(t, h->id, h->what, h->data.p, h->data.n,
			    h->code, h->clean);
			if (h->what == SOCK_ENDED)
				live_drop(t, h->id);
		}
		sock_heard(h);
	}
}

/* ---- Going, and hearing ---- */

void
kin_leave(struct tab *t)
{
	struct port **at = &ports, *p;
	struct tab *k = NULL;
	int i = 0;

	while (t->kids != NULL)
		drop(t->kids);
	while (t->lives != NULL)
		live_drop(t, t->lives->id);
	vault_leave(t);
	/* What it has opened goes on, but nobody knows by which number. */
	while ((k = any_next(k, &i)) != NULL)
		if (k->opener == t->id)
			k->opened = 0;
	while ((p = *at) != NULL)
		if (p->t == t) {
			*at = p->next;
			free(p->name);
			free(p);
			nports--;
		} else
			at = &p->next;
}

void
kin_gone(struct tab *t)
{
	struct tab *top = tab_top(t), *k = NULL;
	int i = 0;

	if (top->hover == t)
		top->hover = NULL;
	if (top->held == t)
		top->held = NULL;
	if (top->keys == t)
		top->keys = NULL;
	if (t->opener != 0)
		gone_tell(tab_of_id(t->opener), WHO_OPENED, t->opened);
	while ((k = any_next(k, &i)) != NULL)
		if (k->opener == t->id) {
			k->opener = k->opened = 0;
			gone_tell(k, WHO_OPENER, 0);
		}
}

bool
kin_hear(struct tab *t, struct msg *m)
{
	struct reader *r = &m->r;
	struct tab *k;
	const char *s;
	int who, id;

	switch (m->what) {
	case FROM_LOADED:
		kin_loaded(t);
		break;
	case FROM_INNER:
		kin_inner(t, r);
		break;
	case FROM_DROP:
		k = kin_find(t, WHO_INNER, (int)get_int(r));
		if (k != NULL)
			drop(k);
		break;
	case FROM_PLACES:
		kin_places(t, r);
		break;
	case FROM_SHUT:
		if (t->kind <= KIN_FRAME)
			return false;
		drop(t);
		break;
	case FROM_FAILED:
		s = get_line(r);
		if (t->up != NULL && t->up->live && t->kind != KIN_FRAME) {
			struct buf *b = wire_begin(&t->up->to, TO_FAILED);

			put_int(b, t->inner);
			put_text(b, s);
			wire_end(&t->up->to);
		}
		break;
	case FROM_WHEEL:
		hear_wheel(t, r);
		break;
	case FROM_POST:
		hear_post(t, r);
		break;
	case FROM_PORT_AT:
		s = get_line(r);
		if (!r->bad)
			port_at(s, t, t);
		break;
	case FROM_PORT:
		hear_port(t, r);
		break;
	case FROM_CAST:
		hear_cast(t, r);
		break;
	case FROM_CLOSE:
		who = get_num(r, WHO_INNER, WHO_OTHER);
		id = (int)get_int(r);
		/* Only what it has opened itself */
		if (!r->bad && who == WHO_OPENED && (k = kin_find(t, who, id))
		    != NULL && k->up == NULL && tabs.n > 1 && tabs.dump < 0)
			k->shut = true;
		break;
	case FROM_SOCK:
		hear_sock(t, r);
		break;
	case FROM_KEEP:
		/* One that doesn't listen gets nothing. */
		if (listens(t))
			vault_hear(t, r);
		break;
	default:
		return false;
	}
	return true;
}
