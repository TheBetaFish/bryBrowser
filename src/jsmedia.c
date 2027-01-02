/* SPDX-License-Identifier: 0BSD */
#include "jsmedia.h"
#include "jsaudio.h"
#include "graph.h"
#include "player.h"
#include "speaker.h"
#include "wire.h"
#include "font.h"
#include "page.h"
#include "shape.h"

#include <sys/mman.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FN(name) static jsv name(js *J, jsv self, int n, jsv *a)
#define W struct world *w = world_of(J)

enum { SHOWS_MOST = 200 };

struct media {
	struct media *next;
	struct world *w;
	struct node *node;
	struct player *player;
	struct playing now;
	struct picture pic;	/* of the film; its pixels are the player's */
	int voice;		/* or -1 */
	bool play, plays;	/* it's wanted; the player was told */
	int64_t asked;		/* for a voice, in ms */
	double gain;
	int sources;
	/* The bar at the bottom */
	bool bar, muted, wide;
	int over;		/* the part that the mouse is on, or -1 */
	double shown_time;
	bool foreign;		/* no script may see its pixels */
	bool tell;		/* web.js has to hear of it */
	struct graph *ear;	/* it's heard there, or NULL */
};

/* There's one page in a process, and it has these as long as it lives. */
static struct voices *voices;
static struct media *has_voice[VOICES];
static bool lent[VOICES];		/* to jsaudio.c */
static int news[2] = { -1, -1 };
static struct media *all;

int
media_ready(void)
{
	int i;

	if (pipe(news) != 0)
		return -1;
	for (i = 0; i < 2; i++) {
		fcntl(news[i], F_SETFL, O_NONBLOCK);
		fcntl(news[i], F_SETFD, FD_CLOEXEC);
	}
	return news[0];
}

void
media_heard(void)
{
	char room[256];

	while (read(news[0], room, sizeof(room)) > 0)
		;
}

static struct media *
media_of(const struct node *n)
{
	struct media *m;

	for (m = all; m != NULL && m->node != n; m = m->next)
		;
	return m;
}

/* ---- Voices ---- */

static void
voice_take(struct media *m)		/* it has none any more */
{
	if (m->voice < 0)
		return;
	has_voice[m->voice] = NULL;
	m->voice = -1;
	player_voice(m->player, NULL, NULL);
}

/* One that nobody needs, or -1 */
static int
voice_find(void)
{
	int i;

	for (i = 0; i < VOICES; i++)
		if (has_voice[i] == NULL && !lent[i])
			return i;
	for (i = 0; i < VOICES; i++)
		if (has_voice[i] != NULL && !has_voice[i]->play) {
			voice_take(has_voice[i]);
			return i;
		}
	return -1;
}

static void
voice_give(struct media *m)
{
	int k;

	if (voices == NULL || m->voice >= 0 || m->ear != NULL || (k =
	    voice_find()) < 0)
		return;
	has_voice[k] = m;
	m->voice = k;
	player_voice(m->player, &voices->voice[k], &voices->late);
	player_gain(m->player, m->muted ? 0 : m->gain);
}

void
voices_wake(void)
{
	if (about.to != NULL)
		wire_say(about.to, FROM_SOUND);
}

int
voice_lend(struct voice **v, _Atomic int64_t **late)
{
	int i, k;

	if (voices == NULL) {
		voices_wake();
		return -1;
	}
	/* What a page makes itself is more important than one more film. */
	for (k = voice_find(), i = 0; i < VOICES && k < 0; i++)
		if (has_voice[i] != NULL) {
			voice_take(has_voice[i]);
			k = i;
		}
	if (k < 0)
		return -1;
	lent[k] = true;
	*v = &voices->voice[k];
	*late = &voices->late;
	return k;
}

void
voice_back(int k)
{
	lent[k] = false;
}

int
media_wake(void)
{
	return news[1];
}

bool
media_ear(struct node *n, struct graph *g, int id)
{
	struct media *m = media_of(n);
	_Atomic int64_t *late;
	struct voice *v = m != NULL ? graph_ear(g, id, &late) : NULL;

	if (v == NULL)
		return false;
	voice_take(m);
	m->ear = g;
	/* Scripts could hear it, and not every site wants that. */
	player_voice(m->player, m->foreign ? NULL : v, m->foreign ? NULL :
	    late);
	player_gain(m->player, m->muted ? 0 : m->gain);
	return true;
}

void
media_deaf(const struct graph *g)
{
	struct media *m;

	for (m = all; m != NULL; m = m->next)
		if (m->ear == g) {
			m->ear = NULL;
			player_voice(m->player, NULL, NULL);
		}
}

void
media_sound(int file)
{
	struct media *m;
	void *p;

	if (file < 0)
		return;
	p = mmap(NULL, sizeof(*voices), PROT_READ | PROT_WRITE, MAP_SHARED,
	    file, 0);
	close(file);
	if (p == MAP_FAILED)
		return;
	voices = p;
	for (m = all; m != NULL; m = m->next)
		if (m->play)
			voice_give(m);
}

/* ---- Going on ---- */

static struct media *
media_new(struct world *w, struct node *n)
{
	struct media *m = media_of(n);
	int many = 0;

	if (m != NULL)
		return m;
	for (m = all; m != NULL; m = m->next)
		many++;
	if (many >= SHOWS_MOST)
		return NULL;
	m = xcalloc(1, sizeof(*m));
	m->w = w;
	m->node = n;
	m->player = player_new(news[1]);
	m->voice = m->over = -1;
	m->gain = 1;
	m->next = all;
	all = m;
	return m;
}

static void
media_end(struct media *m)
{
	struct media **at;

	for (at = &all; *at != m; at = &(*at)->next)
		;
	*at = m->next;
	voice_take(m);
	if (m->ear != NULL)
		player_voice(m->player, NULL, NULL);
	if (m->node->pic == &m->pic) {
		m->node->pic = NULL;
		m->node->pic_failed = false;
		page_layout(m->w->p, m->node, false);
	}
	player_free(m->player);
	free(m->pic.scaled);
	free(m);
}

void
media_free(struct world *w)
{
	struct media *m, *next;

	for (m = all; m != NULL; m = next) {
		next = m->next;
		if (m->w == w)
			media_end(m);
	}
	audio_free(w);
}

bool
media_plays(const struct world *w)
{
	const struct media *m;

	for (m = all; m != NULL; m = m->next)
		if (m->w == w && m->play)
			return true;
	return audio_loud(w);
}

static jsv
tell(js *J, void *with)
{
	struct media *m = with;
	jsv a = dom_wrap(m->w, m->node);

	return world_hook(world_of(J), HOOK_played, 1, &a);
}

static void
picture_set(struct media *m)
{
	const struct shot *s = player_shot(m->player);
	struct page *p = m->w->p;

	if (s == NULL || m->node->tag != TAG_video || (s->px == m->pic.px &&
	    m->node->pic == &m->pic))
		return;
	/* As large as the last one was shown, so that it needn't be done while
	 * the page waits for it */
	player_fit(m->player, m->pic.want_w, m->pic.want_h);
	m->pic.want_w = m->pic.want_h = 0;
	m->pic.fit = s->fit_w > 0 ? s->fit : NULL;
	m->pic.fit_w = s->fit_w;
	m->pic.fit_h = s->fit_h;
	if (m->node->pic != &m->pic || m->pic.w != s->w || m->pic.h != s->h)
		page_layout(p, m->node, false);
	m->pic.w = s->w;
	m->pic.h = s->h;
	m->pic.px = s->px;
	m->pic.film = true;
	m->pic.frames = 1;
	m->pic.scaled_w = 0;
	m->pic.id = 0;
	m->node->pic = &m->pic;
	m->node->pic_failed = false;
	p->need_draw = true;
}

/* Whoever asks first sees that it begins, and then there has to be sound. */
static bool
goes_on(struct media *m, int64_t *next)
{
	bool ran = m->now.runs, changed = player_work(m->player, &m->now, next);

	if (m->now.runs && !ran && m->voice >= 0)
		voices_wake();
	return changed;
}

int64_t
media_work(struct world *w)
{
	struct media *m, *next;
	int64_t when, first = audio_work(w);
	bool changed;

	for (m = all; m != NULL; m = next) {
		next = m->next;
		if (m->w != w || w->dead)
			continue;
		/* Sound tells the time, so it should be there first. */
		if (m->play && m->now.sound && m->voice < 0 && m->ear == NULL) {
			if (voices != NULL)
				voice_give(m);
			else if (m->asked == 0) {
				m->asked = now_ms();
				voices_wake();
			}
		}
		m->plays = m->play && (m->now.ready >= READY_META) &&
		    (!m->now.sound || m->voice >= 0 || m->ear != NULL ||
		    (m->asked > 0 && now_ms() - m->asked > 1000) || voices != NULL);
		player_play(m->player, m->plays);
		changed = goes_on(m, &when) || m->tell;
		m->tell = false;
		if (m->play && !m->plays && m->now.sound)
			when = now_ms() + 100;
		picture_set(m);
		if (when > 0 && (first == 0 || when < first))
			first = when;
		if (m->bar && fabs(m->now.time - m->shown_time) > (
		    m->now.length > 0 && m->now.length < 100 ? m->now.length /
		    400 : 0.25)) {
			m->shown_time = m->now.time;
			w->p->need_draw = true;
		}
		if (changed) {
			w->p->need_draw = w->p->need_draw || m->bar;
			world_call(w, tell, m, NULL);
			next = all;	/* A script can end any of them. */
			for (; next != NULL && next != m; next = next->next)
				;
			next = next != NULL ? next->next : NULL;
			if (first == 0 || first > now_ms() + 1)
				first = now_ms() + 1;
		}
	}
	return first;
}

/* ---- The bar ---- */

enum { BAR_PLAY, BAR_LINE, BAR_SOUND, BAR_WIDE, BAR_PARTS };

/* Where each part begins and ends */
static void
bar_parts(const struct media *m, float w, float zoom, float at[BAR_PARTS][2])
{
	float one = 40 * zoom, words = 86 * zoom, end = w - 6 * zoom;
	bool film = m == NULL || m->node->tag == TAG_video;

	memset(at, 0, sizeof(float) * BAR_PARTS * 2);
	at[BAR_PLAY][0] = 4 * zoom;
	at[BAR_PLAY][1] = at[BAR_PLAY][0] + one;
	if (film && w > 160 * zoom) {
		at[BAR_WIDE][0] = end - one;
		at[BAR_WIDE][1] = end;
		end -= one;
	}
	if (w > 110 * zoom) {
		at[BAR_SOUND][0] = end - one;
		at[BAR_SOUND][1] = end;
		end -= one;
	}
	at[BAR_LINE][0] = at[BAR_PLAY][1] + (w > 260 * zoom ? words : 4 *
	    zoom);
	at[BAR_LINE][1] = end - 8 * zoom;
	if (at[BAR_LINE][1] < at[BAR_LINE][0] + 10)
		at[BAR_LINE][1] = at[BAR_LINE][0] = 0;
}

static void
time_text(char *to, size_t n, double t)
{
	int s = t >= 0 && t < 1e7 ? (int)(t + 0.001) : 0;

	if (s >= 3600)
		snprintf(to, n, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
	else
		snprintf(to, n, "%d:%02d", s / 60, s % 60);
}

uint64_t
media_key(const struct node *n)
{
	const struct media *m = media_of(n);
	uint64_t dark = m != NULL && m->now.dark != NULL;

	if (node_attr(n, "controls") == NULL)
		return dark;
	if (m == NULL)
		return 1;
	if (!m->bar)
		return 2 + dark * 1000;
	return (uint64_t)(m->shown_time * 1000) * 256 + (uint64_t)(m->play +
	    m->muted * 2 + (m->over + 1) * 4 + (m->gain > 0) * 32 + m->wide *
	    64) + 3 + ((uint64_t)(m->now.length * 10) << 40);
}

static void
sign(struct image *im, const char *path, float x, float y, float size,
    uint32_t color)
{
	struct shape p = { 0 };
	struct fill f = { .color = color };
	float m[6] = { size / 24, 0, 0, size / 24, x - size / 2, y - size /
	    2 };

	shape_path(&p, path, strlen(path));
	shape_turn(&p, m);
	shape_fill(im, &p, false, &f, 1);
	shape_free(&p);
}

static void
stripe(struct image *im, float x, float y, float w, float h, uint32_t color)
{
	struct shape p = { 0 };
	struct fill f = { .color = color };
	char s[160];
	float r = h / 2;

	if (w < h)
		w = h;
	snprintf(s, sizeof(s), "M%g %gh%ga%g %g 0 0 1 0 %g"
	    "h%ga%g %g 0 0 1 0 %gz",
	    (double)(x + r), (double)y, (double)(w - h), (double)r, (double)r,
	    (double)h, (double)(h - w), (double)r, (double)r, (double)-h);
	shape_path(&p, s, strlen(s));
	shape_fill(im, &p, false, &f, 1);
	shape_free(&p);
}

/* In place of a film: why there's only its sound */
static void
dark_note(struct image *im, const char *name, const struct style *st, float x,
    float y, float w, float h, float zoom)
{
	struct style small = *st;
	char line[2][80];
	float wide[2], most;
	int i;

	small.font_size = 14 * zoom;
	small.letter = (struct len){ .word = W_normal };
	snprintf(line[0], sizeof(line[0]), "Only the sound: the film is");
	snprintf(line[1], sizeof(line[1]), "%s, which can't be shown here.",
	    name);
	for (i = 0; i < 2; i++)
		wide[i] = font_width(line[i], (int)strlen(line[i]), &small);
	most = fmaxf(wide[0], wide[1]) + 30 * zoom;
	if (w < most || h < 60 * zoom)
		return;
	stripe(im, x + (w - most) / 2, y + h / 2 - 25 * zoom, most, 50 * zoom,
	    0xff2a2a2e);
	for (i = 0; i < 2; i++)
		font_draw(im, x + (w - wide[i]) / 2, y + h / 2 + (float)(i * 20
		    - 5) * zoom, line[i], (int)strlen(line[i]), &small,
		    0xffffffff);
}

void
media_bar(struct image *im, const struct node *n, const struct style *st,
    float x, float y, float w, float h, float zoom, float opacity)
{
	const struct media *m = media_of(n);
	bool film = n->tag == TAG_video, plays = m != NULL && m->play;
	float at[BAR_PARTS][2], high = 40 * zoom, mid, part, end, gone;
	struct style small = *st;
	char text[80], more[32];
	uint32_t ink, soft;
	double length = m != NULL ? m->now.length : 0;
	int i;

	if (film && m != NULL && m->now.dark != NULL && opacity >= 0.05f)
		dark_note(im, m->now.dark, st, x, y, w, h, zoom);
	if (node_attr(n, "controls") == NULL || (film && m != NULL &&
	    !m->bar) || opacity < 0.05f || w < 40)
		return;
	if (film) {
		if (h < high)
			return;
		/* Light on dark, which gets darker below */
		for (i = 0; i < (int)(high * 1.4f); i++) {
			int row = (int)(y + h) - 1 - i, k, x0 = (int)x, x1 =
			    (int)(x + w);
			unsigned by = (unsigned)(170 * (1 - (float)i / (high *
			    1.4f)));

			x0 = x0 < 0 ? 0 : x0;
			x1 = x1 > im->w ? im->w : x1;
			if (row >= 0 && row < im->h && row >= (int)y)
				for (k = x0; k < x1; k++)
					im->px[(size_t)row * (size_t)
					    im->stride + (size_t)k] = over(
					    im->px[(size_t)row * (size_t)
					    im->stride + (size_t)k],
					    0xff000000, by);
		}
		ink = 0xffffffff;
		soft = 0x50ffffff;
		mid = y + h - high / 2;
	} else {
		stripe(im, x, y, w, h, 0xfff0f1f3);
		ink = 0xff1c1c1e;
		soft = 0xffb9bbc1;
		mid = y + h / 2;
	}
	bar_parts(m, w, zoom, at);
	part = (at[BAR_PLAY][0] + at[BAR_PLAY][1]) / 2 + x;
	sign(im, plays ? "M6 4h4v16H6zM14 4h4v16h-4z" : "M7 3.5l13 8.5-13 8.5z",
	    part, mid, 20 * zoom, ink);
	if (at[BAR_LINE][1] > 0) {
		if (at[BAR_LINE][0] > 60 * zoom) {
			time_text(text, sizeof(text), m != NULL ? m->now.time :
			    0);
			time_text(more, sizeof(more), length);
			if (length > 0 && length < 1e7) {
				strcat(text, " / ");
				strcat(text, more);
			}
			small.font_size = 12 * zoom;
			small.letter = (struct len){ .word = W_normal };
			font_draw(im, x + at[BAR_PLAY][1], mid + 4.2f * zoom,
			    text, (int)strlen(text), &small, ink);
		}
		part = at[BAR_LINE][1] - at[BAR_LINE][0];
		gone = m != NULL && length > 0 ? (float)fmin(m->now.time /
		    length, 1) * part : 0;
		end = m != NULL && length > 0 ? (float)fmin((m->now.time +
		    m->now.ahead) / length, 1) * part : 0;
		stripe(im, x + at[BAR_LINE][0], mid - 2 * zoom, part, 4 * zoom,
		    soft);
		if (end > 0)
			stripe(im, x + at[BAR_LINE][0], mid - 2 * zoom, end,
			    4 * zoom, film ? 0x70ffffff : 0xff8e9097);
		stripe(im, x + at[BAR_LINE][0], mid - 2 * zoom, gone, 4 * zoom,
		    ink);
		part = (m != NULL && m->over == BAR_LINE ? 14 : 11) * zoom;
		stripe(im, x + at[BAR_LINE][0] + gone - part / 2, mid - part /
		    2, part, part, ink);
	}
	if (at[BAR_SOUND][1] > 0) {
		part = x + (at[BAR_SOUND][0] + at[BAR_SOUND][1]) / 2;
		sign(im, "M3 9h4l5-5v16l-5-5H3z", part, mid, 20 * zoom, ink);
		if (m != NULL && (m->muted || m->gain <= 0))
			sign(im, "M15 9.4L16.4 8l5.6 5.6L20.6 15zM20.6 8L22 9.4"
			    "L16.4 15L15 13.6z", part, mid, 20 * zoom, ink);
		else
			sign(im, "M14.5 8.2a5 5 0 0 1 0 7.6v2.4a7 7 0 0 0 0-"
			    "12.4zM14.5 3.4v2a7.6 7.6 0 0 1 0 13.2v2a9.6 9.6 "
			    "0 0 0 0-17.2z", part, mid, 20 * zoom, ink);
	}
	if (at[BAR_WIDE][1] > 0)
		sign(im, m != NULL && m->wide ? "M9 3v6H3V7h4V3zM15 3h2v4h4v2h"
		    "-6zM3 15h6v6H7v-4H3zM15 15h6v2h-4v4h-2z" : "M3 3h6v2H5v4"
		    "H3zM15 3h6v6h-2V5h-4zM3 15h2v4h4v2H3zM19 15h2v6h-6v-2h4z",
		    x + (at[BAR_WIDE][0] + at[BAR_WIDE][1]) / 2, mid, 18 *
		    zoom, ink);
}

/* ---- For web.js ---- */

static struct node *
want_media(js *J, jsv v)
{
	struct node *n = dom_node(J, v);

	if (n == NULL || (n->tag != TAG_video && n->tag != TAG_audio))
		js_type_error(J, "That's neither a film nor sound.");
	return n;
}

static struct media *
want_one(js *J, jsv v)
{
	struct media *m = media_of(want_media(J, v));

	if (m == NULL)
		js_type_error(J, "There's nothing to play.");
	return m;
}

static int
want_source(js *J, const struct media *m, jsv v)
{
	double k = js_to_num(J, v);

	if (!(k >= 0 && k < m->sources))
		js_type_error(J, "There's no such source.");
	return (int)k;
}

/* Without what's only from calculating */
static jsv
even(double v)
{
	return js_num(v < 1e9 ? round(v * 1e6) / 1e6 : v);
}

/* mediaNew(element, for a script): begin again, with one more source. Its
 * number, or -1 */
FN(fn_new)
{
	W;
	struct media *m = media_new(w, want_media(J, ARG(0)));
	int k;

	(void)self;
	if (m == NULL)
		return js_num(-1);
	k = player_source(m->player, js_truth(J, ARG(1)));
	m->sources += k >= 0;
	return js_num(k);
}

FN(fn_end)
{
	struct media *m = media_of(want_media(J, ARG(0)));

	(void)self;
	if (m != NULL)
		media_end(m);
	return JS_UNDEF;
}

/* mediaFeed(element, source, place, time, bytes, from, to) */
FN(fn_feed)
{
	struct media *m = want_one(J, ARG(0));
	int k = want_source(J, m, ARG(1));
	double at = js_to_num(J, ARG(2)), time = js_to_num(J, ARG(3));
	double from = js_to_num(J, ARG(5)), to = js_to_num(J, ARG(6));
	struct js_bytes *b;

	(void)self;
	if (!js_is(ARG(4), OBJ_BUFFER))
		return js_bool(false);
	b = js_ptr(ARG(4));
	if (b->p == NULL || !(from >= 0 && from <= to && to <= (double)b->n))
		return js_bool(false);
	return js_bool(player_feed(m->player, k, at >= 0 && at < 1e15 ?
	    (uint64_t)at : 0, time, (const char *)b->p + (size_t)from,
	    (size_t)(to - from)));
}

/* mediaLook(element): what's in struct playing, or null */
FN(fn_look)
{
	const struct media *m = media_of(want_media(J, ARG(0)));
	struct js_arr *r;
	const struct playing *p;

	(void)self;
	if (m == NULL)
		return JS_NULL;
	p = &m->now;
	r = js_arr_new(J, 16);
	js_push(J, r, js_num(p->ready));
	js_push(J, r, even(p->time));
	js_push(J, r, js_num(p->length));
	js_push(J, r, js_num(p->ahead));
	js_push(J, r, js_num((double)p->size));
	js_push(J, r, js_num(p->w));
	js_push(J, r, js_num(p->h));
	js_push(J, r, js_bool(p->film));
	js_push(J, r, js_bool(p->sound));
	js_push(J, r, js_bool(p->there));
	js_push(J, r, js_bool(p->runs));
	js_push(J, r, js_bool(p->ended));
	js_push(J, r, p->bad != NULL ? js_text(J, p->bad) : JS_NULL);
	js_push(J, r, js_num((double)p->frames));
	js_push(J, r, js_num((double)p->dropped));
	js_push(J, r, js_bool(p->dark != NULL));
	return js_from_obj(r);
}

/* mediaDo(element, what, ...) */
FN(fn_do)
{
	W;
	struct media *m = want_one(J, ARG(0));
	const char *what = js_utf8(J, js_to_str(J, ARG(1)), NULL);
	struct player *p = m->player;
	double x = js_to_num(J, ARG(2)), y = js_to_num(J, ARG(3));
	int64_t next;

	(void)self;
	if (strcmp(what, "play") == 0) {
		m->play = x != 0;
		if (!m->play)
			player_play(p, false);
	} else if (strcmp(what, "seek") == 0)
		player_seek(p, x);
	else if (strcmp(what, "rate") == 0)
		player_rate(p, x, y != 0);
	else if (strcmp(what, "gain") == 0) {
		m->gain = x;
		m->muted = y != 0;
		player_gain(p, m->muted ? 0 : x);
		w->p->need_draw = true;
		return JS_UNDEF;
	} else if (strcmp(what, "over") == 0)
		player_over(p, x != 0);
	else if (strcmp(what, "length") == 0)
		player_length(p, x);
	else if (strcmp(what, "end") == 0)
		player_end(p, want_source(J, m, ARG(2)));
	else if (strcmp(what, "cut") == 0)
		player_cut(p, want_source(J, m, ARG(2)));
	else if (strcmp(what, "clear") == 0)
		player_clear(p, want_source(J, m, ARG(2)));
	else if (strcmp(what, "remove") == 0)
		player_remove(p, want_source(J, m, ARG(2)), y, js_to_num(J,
		    ARG(4)));
	else if (strcmp(what, "shift") == 0)
		player_shift(p, want_source(J, m, ARG(2)), y, js_to_num(J,
		    ARG(4)), js_to_num(J, ARG(5)), js_truth(J, ARG(6)));
	else if (strcmp(what, "foreign") == 0) {
		m->foreign = true;
		if (m->ear != NULL)
			player_voice(p, NULL, NULL);
	}
	else if (strcmp(what, "bar") == 0) {
		m->bar = x != 0;
		m->over = (int)y;
		m->wide = js_truth(J, ARG(4));
		m->shown_time = m->now.time;
		w->p->need_draw = true;
		return JS_UNDEF;
	}
	/* So that it's true at once, and not only the next time */
	m->tell |= goes_on(m, &next);
	picture_set(m);
	w->p->soon = true;
	return JS_UNDEF;
}

/* mediaAsk(element, what, ...) */
FN(fn_ask)
{
	struct media *m = want_one(J, ARG(0));
	const char *what = js_utf8(J, js_to_str(J, ARG(1)), NULL);
	struct player *p = m->player;

	(void)self;
	if (strcmp(what, "where") == 0)
		return js_num((double)player_where(p, want_source(J, m,
		    ARG(2)), js_to_num(J, ARG(3))));
	if (strcmp(what, "has") == 0)
		return js_bool(player_has(p, js_to_num(J, ARG(2))));
	if (strcmp(what, "first") == 0)
		return js_num(player_first(p));
	if (strcmp(what, "back") == 0)
		return js_bool(player_back(p, want_source(J, m, ARG(2))));
	if (strcmp(what, "tail") == 0)
		return js_num((double)player_wants(p, want_source(J, m,
		    ARG(2))));
	if (strcmp(what, "shift") == 0)
		return js_num(player_shifted(p, want_source(J, m, ARG(2))));
	return JS_UNDEF;
}

/* mediaTail(element, source, how long the file is, its last bytes) */
FN(fn_tail)
{
	struct media *m = want_one(J, ARG(0));
	int k = want_source(J, m, ARG(1));
	double total = js_to_num(J, ARG(2));
	struct js_bytes *b = js_is(ARG(3), OBJ_BUFFER) ? js_ptr(ARG(3)) : NULL;

	(void)self;
	player_tail(m->player, k, total > 0 && total < 1e15 ? (uint64_t)total :
	    0, b != NULL ? b->p : NULL, b != NULL && b->p != NULL ? b->n : 0);
	return JS_UNDEF;
}

/* mediaRanges(element, source or -1): from, to, from, to... */
FN(fn_ranges)
{
	struct media *m = media_of(want_media(J, ARG(0)));
	struct js_arr *r = js_arr_new(J, 8);
	double v[64][2];
	int i, many;

	(void)self;
	if (m == NULL)
		return js_from_obj(r);
	many = player_ranges(m->player, (int)js_to_num(J, ARG(1)), v, 64);
	for (i = 0; i < many; i++) {
		js_push(J, r, even(v[i][0]));
		js_push(J, r, even(v[i][1]));
	}
	return js_from_obj(r);
}

/* mediaAt(element, x, y): in the bar, which part, and how far along; or -1 */
FN(fn_at)
{
	W;
	struct node *e = want_media(J, ARG(0));
	const struct media *m = media_of(e);
	float x = (float)js_to_num(J, ARG(1)), y = (float)js_to_num(J, ARG(2));
	float wide = (float)js_to_num(J, ARG(3)), high = (float)js_to_num(J,
	    ARG(4)), at[BAR_PARTS][2];
	struct js_arr *r = js_arr_new(J, 2);
	int i, which = -1;

	(void)self;
	(void)w;
	bar_parts(m, wide, 1, at);
	if (y >= 0 && y < high && (e->tag == TAG_audio || y >= high - 44))
		for (i = 0; i < BAR_PARTS; i++)
			if (x >= at[i][0] - (i == BAR_LINE ? 6 : 0) && x <
			    at[i][1] + (i == BAR_LINE ? 6 : 0))
				which = i;
	x = (x - at[BAR_LINE][0]) / fmaxf(at[BAR_LINE][1] - at[BAR_LINE][0],
	    1);
	js_push(J, r, js_num(which));
	js_push(J, r, js_num((double)fmaxf(fminf(x, 1), 0)));
	return js_from_obj(r);
}

void
media_install(struct world *w, struct js_obj *to)
{
	static const struct js_def d[] = {
		{ "mediaNew", fn_new, 2, 0, 0 },
		{ "mediaEnd", fn_end, 1, 0, 0 },
		{ "mediaFeed", fn_feed, 7, 0, 0 },
		{ "mediaLook", fn_look, 1, 0, 0 },
		{ "mediaDo", fn_do, 7, 0, 0 },
		{ "mediaAsk", fn_ask, 4, 0, 0 },
		{ "mediaTail", fn_tail, 4, 0, 0 },
		{ "mediaRanges", fn_ranges, 2, 0, 0 },
		{ "mediaAt", fn_at, 5, 0, 0 },
	};

	js_defs(w->J, to, d, COUNT(d));
	audio_install(w, to);
}

/* Does what's drawn of it come from another site that said nothing? */
bool
media_foreign(const struct node *n)
{
	const struct media *m = media_of(n);

	return m != NULL && m->foreign;
}

bool
media_keys(const struct node *n)
{
	return (n->tag == TAG_video || n->tag == TAG_audio) && n->space ==
	    SPACE_HTML && node_attr(n, "controls") != NULL;
}
