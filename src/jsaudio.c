/* SPDX-License-Identifier: 0BSD */
#include "jsaudio.h"
#include "graph.h"
#include "soundfile.h"
#include "speaker.h"
#include "page.h"

#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>

#define FN(name) static jsv name(js *J, jsv self, int n, jsv *a)
#define NUM(i) js_to_num(J, ARG(i))
#define INT(i) count_of(J, ARG(i))

enum { GRAPHS_MOST = 400, NEWS_AT_ONCE = 64 };
enum { NEWS_DECODED = 10 };		/* after those of graph.h */

struct stage {
	struct stage *next;
	struct world *w;
	struct graph *g;
	int id, voice;			/* voice: or -1 */
	bool still, runs, loud, gave_up;
	int64_t asked;
};
static struct stage *all;
static int last_id;

/* What comes of an audio file: made on a thread of its own */
struct decode {
	struct decode *next;
	struct world *w;		/* only to compare */
	int id;
	uint8_t *data;
	size_t n;
	double rate;
	struct sounds out;
};
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct decode *decoded;
static int decode_id;

static struct stage *
find(js *J, jsv v)
{
	struct world *w = world_of(J);
	double id = js_to_num(J, v);
	struct stage *p;

	for (p = all; p != NULL && !(p->w == w && p->id == id); p = p->next)
		;
	if (p == NULL)
		js_type_error(J, "There's no such context.");
	return p;
}

/* A whole number that fits; or -1 */
static int
count_of(js *J, jsv v)
{
	double d = js_to_num(J, v);

	return d >= 0 && d < 1e9 ? (int)d : -1;
}

/* Numbers of 32 bits that are there now, or NULL */
static float *
floats(jsv v, int *n)
{
	struct js_typed *t;
	size_t many;

	*n = 0;
	if (!js_is(v, OBJ_TYPED))
		return NULL;
	t = js_ptr(v);
	many = js_typed_n(t);
	if (t->type != TY_F32 || t->buf->p == NULL || many == 0 || many >
	    INT32_MAX)
		return NULL;
	*n = (int)many;
	return (float *)(void *)(t->buf->p + t->at);
}

static jsv
floats_new(js *J, const float *s, size_t n)
{
	struct js_bytes *b = js_buffer(J, n * sizeof(float));

	if (s != NULL && n > 0)
		memcpy(b->p, s, n * sizeof(float));
	return js_from_obj(js_typed_new(J, TY_F32, b, 0, n));
}

/* ---- Contexts ---- */

static struct stage *
stage_add(struct world *w, struct graph *g)
{
	struct stage *p = xcalloc(1, sizeof(*p));

	p->w = w;
	p->g = g;
	p->id = ++last_id;
	p->voice = -1;
	p->next = all;
	all = p;
	return p;
}

static void
stage_end(struct stage *p)
{
	struct stage **at;

	for (at = &all; *at != p; at = &(*at)->next)
		;
	*at = p->next;
	media_deaf(p->g);
	graph_free(p->g);
	if (p->voice >= 0)
		voice_back(p->voice);
	free(p);
}

static bool
too_many(void)
{
	const struct stage *p;
	int n = 0;

	for (p = all; p != NULL; p = p->next)
		n++;
	return n >= GRAPHS_MOST;
}

/* audioNew(rate, so many moments of 48000 ahead): its number, or -1 */
FN(fn_new)
{
	(void)self;
	if (too_many())
		return js_num(-1);
	return js_num(stage_add(world_of(J), graph_new(media_wake(), NUM(0),
	    (int)NUM(1)))->id);
}

/* audioStill(rate, channels, length) */
FN(fn_still)
{
	struct graph *g;
	struct stage *p;

	(void)self;
	if (too_many())
		return js_num(-1);
	g = graph_still(media_wake(), NUM(0), INT(1), count_of(J,
	    ARG(2)));
	if (g == NULL)
		return js_num(-1);
	p = stage_add(world_of(J), g);
	p->still = true;
	return js_num(p->id);
}

FN(fn_end)
{
	struct stage *p = find(J, ARG(0));

	(void)self;
	stage_end(p);
	return JS_UNDEF;
}

static void
voice_get(struct stage *p)
{
	struct voice *v;
	_Atomic int64_t *late;

	if (p->still || !p->runs || p->voice >= 0)
		return;
	p->voice = voice_lend(&v, &late);
	if (p->voice >= 0) {
		graph_voice(p->g, v, late);
		voices_wake();
	}
}

/* audioRun(context, on) */
FN(fn_run)
{
	struct stage *p = find(J, ARG(0));
	bool on = js_truth(J, ARG(1));

	(void)self;
	p->runs = on;
	if (on && !p->still) {
		p->asked = p->gave_up ? 0 : now_ms();
		voice_get(p);
		/* Until there's a voice, or there won't be any */
		if (p->voice < 0 && !p->gave_up)
			return JS_UNDEF;
	}
	graph_run(p->g, on);
	if (!on && p->voice >= 0) {
		graph_voice(p->g, NULL, NULL);
		voice_back(p->voice);
		p->voice = -1;
	} else
		voices_wake();
	world_of(J)->p->soon = true;
	return JS_UNDEF;
}

FN(fn_time)
{
	(void)self;
	return js_num(graph_time(find(J, ARG(0))->g));
}

/* audioHeard(context): the time of what's heard, and how late that is */
FN(fn_heard)
{
	struct js_arr *r = js_arr_new(J, 2);
	double late, t = graph_heard(find(J, ARG(0))->g, &late);

	(void)self;
	js_push(J, r, js_num(t));
	js_push(J, r, js_num(late));
	return js_from_obj(r);
}

FN(fn_pause)
{
	struct stage *p = find(J, ARG(0));

	(void)self;
	graph_pause(p->g, NUM(1));
	return JS_UNDEF;
}

/* audioResult(context, channel): what came of it, or null */
FN(fn_result)
{
	struct stage *p = find(J, ARG(0));
	int many;
	const float *s = graph_result(p->g, INT(1), &many);

	(void)self;
	return s != NULL ? floats_new(J, s, (size_t)many) : JS_NULL;
}

/* ---- Nodes ---- */

/* audioNode(context, kind, inputs, outputs, params) */
FN(fn_node)
{
	struct stage *p = find(J, ARG(0));
	int kind = INT(1);

	(void)self;
	if (kind <= NODE_OUT || kind >= NODE_EAR)
		return js_num(-1);
	return js_num(graph_node(p->g, (enum node_kind)kind, INT(2),
	    INT(3), INT(4)));
}

FN(fn_drop)
{
	struct stage *p = find(J, ARG(0));

	(void)self;
	graph_drop(p->g, INT(1));
	return JS_UNDEF;
}

/* audioLink(context, from, out, to, in, param or -1) */
FN(fn_link)
{
	struct stage *p = find(J, ARG(0));

	(void)self;
	graph_link(p->g, INT(1), INT(2), INT(3),
	    INT(4), INT(5));
	return JS_UNDEF;
}

FN(fn_unlink)
{
	struct stage *p = find(J, ARG(0));

	(void)self;
	return js_bool(graph_unlink(p->g, INT(1), INT(2),
	    INT(3), INT(4), INT(5)));
}

/* audioSay(context, node, what, number) */
FN(fn_say)
{
	struct stage *p = find(J, ARG(0));
	int what = INT(2);

	(void)self;
	if (what >= 0 && what <= SAY_DONE)
		graph_say(p->g, INT(1), (enum node_say)what, NUM(3));
	return JS_UNDEF;
}

/* audioParam(context, node, param, usual, least, most) */
FN(fn_param)
{
	struct stage *p = find(J, ARG(0));

	(void)self;
	graph_param(p->g, INT(1), INT(2), (float)NUM(3),
	    (float)NUM(4), (float)NUM(5));
	return JS_UNDEF;
}

/* audioChange(context, node, param, what, value, time, more, curve) */
FN(fn_change)
{
	struct stage *p = find(J, ARG(0));
	int id = INT(1), param = INT(2), what = count_of(J,
	    ARG(3)), many;
	double v = NUM(4), t = NUM(5), more = NUM(6);
	const float *curve = floats(ARG(7), &many);

	(void)self;
	if (what < 0 || what > PARAM_EACH || (what == PARAM_CURVE && curve ==
	    NULL))
		return js_bool(true);
	return js_bool(graph_change(p->g, id, param, (enum param_do)what, v,
	    isnan(t) ? 0 : t, isnan(more) ? 0 : more, curve, many));
}

FN(fn_value)
{
	struct stage *p = find(J, ARG(0));

	(void)self;
	return js_num(graph_value(p->g, INT(1), INT(2)));
}

/* What's in a list of numbers, one for each channel, all as long. So often the
 * same is used again and again that it's worth to look. */
struct keep {
	struct keep *next;
	int id;
	struct clip *clip;
};
static struct keep *clips;
static int clip_id;

static bool
same_sound(const struct clip *c, float **s, int channels, int many, double rate)
{
	int i;

	if (c->channels != channels || c->n != many || c->rate != rate)
		return false;
	for (i = 0; i < channels; i++)
		if (memcmp(c->s + (size_t)i * (size_t)many, s[i],
		    sizeof(float) * (size_t)many) != 0)
			return false;
	return true;
}

/* audioClip(context, node, its number or 0, channels or null, rate): the
 * number for the next time, or 0 */
FN(fn_clip)
{
	struct stage *p = find(J, ARG(0));
	int id = INT(1), which = INT(2), i, channels,
	    many = 0, k;
	double rate = NUM(4);
	float *s[GRAPH_CHANNELS];
	struct js_arr *list;
	struct keep *c;

	(void)self;
	if (!js_is(ARG(3), OBJ_ARRAY)) {
		graph_clip(p->g, id, NULL);
		return js_num(0);
	}
	list = js_ptr(ARG(3));
	channels = (int)list->n;
	if (channels < 1 || channels > GRAPH_CHANNELS || !(rate > 0))
		return js_num(0);
	for (i = 0; i < channels; i++) {
		s[i] = floats(list->v[i], &k);
		if (s[i] == NULL || (i > 0 && k != many)) {
			graph_clip(p->g, id, NULL);
			return js_num(0);
		}
		many = k;
	}
	for (c = clips; c != NULL && c->id != which; c = c->next)
		;
	if (c == NULL) {
		c = xcalloc(1, sizeof(*c));
		c->id = ++clip_id;
		c->next = clips;
		clips = c;
	}
	if (c->clip == NULL || !same_sound(c->clip, s, channels, many, rate)) {
		clip_drop(c->clip);
		c->clip = clip_new(channels, many, rate);
		for (i = 0; i < channels && c->clip != NULL; i++)
			memcpy(c->clip->s + (size_t)i * (size_t)many, s[i],
			    sizeof(float) * (size_t)many);
	}
	graph_clip(p->g, id, c->clip);
	return js_num(c->id);
}

FN(fn_clip_end)
{
	int which = INT(0);
	struct keep **at, *c;

	(void)self;
	for (at = &clips; (c = *at) != NULL && c->id != which; at = &c->next)
		;
	if (c != NULL) {
		*at = c->next;
		clip_drop(c->clip);
		free(c);
	}
	return JS_UNDEF;
}

/* audioCurve(context, node, numbers or null) */
FN(fn_curve)
{
	struct stage *p = find(J, ARG(0));
	int id = INT(1), many;
	const float *s = floats(ARG(2), &many);

	(void)self;
	graph_curve(p->g, id, s, many);
	return JS_UNDEF;
}

/* audioWave(context, node, real, imaginary, as it is) */
FN(fn_wave)
{
	struct stage *p = find(J, ARG(0));
	int id = INT(1), a1, a2;
	bool as_is = js_truth(J, ARG(4));
	const float *re = floats(ARG(2), &a1), *im = floats(ARG(3), &a2);

	(void)self;
	if (a1 == a2)
		graph_wave(p->g, id, re, im, a1, as_is);
	return JS_UNDEF;
}

static int
doubles(js *J, jsv v, double *to, int most)
{
	struct js_arr *l;
	int i;

	if (!js_is(v, OBJ_ARRAY))
		return 0;
	l = js_ptr(v);
	for (i = 0; i < most && (uint32_t)i < l->n; i++)
		to[i] = js_to_num(J, l->v[i]);
	return i;
}

FN(fn_iir)
{
	struct stage *p = find(J, ARG(0));
	int id = INT(1), nf, nb;
	double f[20] = { 0 }, b[20] = { 1 };

	(void)self;
	nf = doubles(J, ARG(2), f, 20);
	nb = doubles(J, ARG(3), b, 20);
	graph_iir(p->g, id, f, nf, b, nb);
	return JS_UNDEF;
}

/* audioStart(context, node, when, from, how long or -1) */
FN(fn_start)
{
	struct stage *p = find(J, ARG(0));

	(void)self;
	graph_start(p->g, INT(1), NUM(2), NUM(3), NUM(4));
	return JS_UNDEF;
}

FN(fn_stop)
{
	struct stage *p = find(J, ARG(0));

	(void)self;
	graph_stop(p->g, INT(1), NUM(2));
	return JS_UNDEF;
}

/* audioLook(context, node, numbers to fill, waves and not sound, smooth, least,
 * most): bytes are between these. */
FN(fn_look)
{
	struct stage *p = find(J, ARG(0));
	int id = INT(1), i, many;
	bool waves = js_truth(J, ARG(3));
	double smooth = NUM(4), least = NUM(5), most = NUM(6);
	struct js_typed *t;
	float *v;

	(void)self;
	if (!js_is(ARG(2), OBJ_TYPED))
		return JS_UNDEF;
	t = js_ptr(ARG(2));
	many = js_typed_n(t) < 32768 ? (int)js_typed_n(t) : 32768;
	if (t->buf->p == NULL || many == 0 || (t->type != TY_F32 && t->type !=
	    TY_U8 && t->type != TY_U8C))
		return JS_UNDEF;
	v = xmalloc(sizeof(float) * (size_t)many);
	if (waves)
		graph_waves(p->g, id, v, many, smooth);
	else
		graph_look(p->g, id, v, many);
	if (t->type == TY_F32)
		memcpy(t->buf->p + t->at, v, sizeof(float) * (size_t)many);
	else
		for (i = 0; i < many; i++) {
			double x = waves ? 255 / (most - least) * ((double)v[i]
			    - least) : 128 * (1 + (double)v[i]);

			t->buf->p[t->at + (size_t)i] = !(x > 0) ? 0 : x >= 255 ?
			    255 : (uint8_t)x;
		}
	free(v);
	return JS_UNDEF;
}

FN(fn_pressed)
{
	struct stage *p = find(J, ARG(0));

	(void)self;
	return js_num(graph_pressed(p->g, INT(1)));
}

/* audioAnswer(context, node, frequencies, to fill, to fill) */
FN(fn_answer)
{
	struct stage *p = find(J, ARG(0));
	int id = INT(1), a1, a2, a3;
	const float *hz = floats(ARG(2), &a1);
	float *much = floats(ARG(3), &a2), *turned = floats(ARG(4), &a3);

	(void)self;
	if (hz != NULL && much != NULL && turned != NULL && a1 == a2 && a1 ==
	    a3)
		graph_answer_to(p->g, id, hz, much, turned, a1);
	return JS_UNDEF;
}

/* audioEar(context, node, <video> or <audio>) */
FN(fn_ear)
{
	struct stage *p = find(J, ARG(0));
	int id = INT(1);
	struct node *e = dom_node(J, ARG(2));

	(void)self;
	return js_bool(e != NULL && media_ear(e, p->g, id));
}

/* ---- Scripts that make sound ---- */

/* audioTake(context, node): time, moments, channels of each input, those of
 * each output, the sound, the params. Or null */
FN(fn_take)
{
	struct stage *p = find(J, ARG(0));
	struct js_arr *r, *in, *out;
	struct work w;
	size_t all_in = 0;
	int i;

	(void)self;
	if (!graph_take(p->g, INT(1), &w))
		return JS_NULL;
	r = js_arr_new(J, 6);
	in = js_arr_new(J, 16);
	out = js_arr_new(J, 16);
	for (i = 0; i < w.inputs; i++) {
		js_push(J, in, js_num(w.in[i]));
		all_in += (size_t)w.in[i];
	}
	for (i = 0; i < w.out; i++)
		js_push(J, out, js_num(w.outs[i]));
	js_push(J, r, js_num(w.time));
	js_push(J, r, js_num(w.n));
	js_push(J, r, js_from_obj(in));
	js_push(J, r, js_from_obj(out));
	js_push(J, r, floats_new(J, w.s, all_in * (size_t)w.n));
	js_push(J, r, floats_new(J, w.params, (size_t)w.nparams *
	    (size_t)w.n));
	return js_from_obj(r);
}

FN(fn_give)
{
	struct stage *p = find(J, ARG(0));
	int id = INT(1), many;
	const float *s = floats(ARG(2), &many);

	(void)self;
	graph_give(p->g, id, s, (size_t)many);
	return JS_UNDEF;
}

/* ---- Files ---- */

static void *
decode(void *with)
{
	struct decode *d = with;
	ssize_t sent;

	sound_file(d->data, d->n, d->rate, &d->out);
	free(d->data);
	d->data = NULL;
	pthread_mutex_lock(&lock);
	d->next = decoded;
	decoded = d;
	pthread_mutex_unlock(&lock);
	sent = write(media_wake(), "", 1);
	(void)sent;
	return NULL;
}

/* audioDecode(bytes, rate): a number; sounded() is told when it's done. */
FN(fn_decode)
{
	double rate = NUM(1);
	struct js_bytes *b;
	struct decode *d;
	pthread_attr_t apart;
	pthread_t t;
	bool ok;

	(void)self;
	if (!js_is(ARG(0), OBJ_BUFFER) || !(rate > 0))
		return js_num(-1);
	b = js_ptr(ARG(0));
	d = xcalloc(1, sizeof(*d));
	d->w = world_of(J);
	d->id = ++decode_id;
	d->rate = rate;
	d->n = b->p != NULL ? b->n : 0;
	d->data = xmalloc(d->n + 1);
	if (d->n > 0)
		memcpy(d->data, b->p, d->n);
	pthread_attr_init(&apart);
	pthread_attr_setdetachstate(&apart, PTHREAD_CREATE_DETACHED);
	pthread_attr_setstacksize(&apart, 4 << 20);
	ok = pthread_create(&t, &apart, decode, d) == 0;
	pthread_attr_destroy(&apart);
	if (!ok) {
		free(d->data);
		free(d);
		return js_num(-1);
	}
	return js_num(d->id);
}

static void
decode_free(struct decode *d)
{
	sounds_free(&d->out);
	free(d);
}

/* ---- News ---- */

struct told { int who, what, id; struct decode *d; };

static jsv
tell(js *J, void *with)
{
	const struct told *t = with;
	struct js_arr *list;
	jsv a[4];
	int c;

	a[0] = js_num(t->who);
	a[1] = js_num(t->what);
	a[2] = js_num(t->id);
	a[3] = JS_NULL;
	if (t->d != NULL && t->d->out.length > 0) {
		list = js_arr_new(J, (uint32_t)t->d->out.channels);
		for (c = 0; c < t->d->out.channels; c++)
			js_push(J, list, floats_new(J, t->d->out.s[c],
			    (size_t)t->d->out.length));
		a[3] = js_from_obj(list);
	}
	return world_hook(world_of(J), HOOK_sounded, 4, a);
}

static void
decoded_work(struct world *w)
{
	struct decode *d, **at;
	struct told t;

	for (;;) {
		pthread_mutex_lock(&lock);
		for (at = &decoded; (d = *at) != NULL && d->w != w; at =
		    &d->next)
			;
		if (d != NULL)
			*at = d->next;
		pthread_mutex_unlock(&lock);
		if (d == NULL)
			return;
		t = (struct told){ 0, NEWS_DECODED, d->id, d };
		world_call(w, tell, &t, NULL);
		decode_free(d);
	}
}

int64_t
audio_work(struct world *w)
{
	struct news list[NEWS_AT_ONCE];
	struct stage *p;
	struct told t;
	int64_t again = 0;
	int i, n, id, last;
	bool loud;

	decoded_work(w);
	/* They can come and go while scripts hear of it. */
	for (last = 0; !w->dead; last = id) {
		struct stage *next = NULL;

		for (p = all; p != NULL; p = p->next)
			if (p->w == w && p->id > last && (next == NULL || p->id
			    < next->id))
				next = p;
		if ((p = next) == NULL)
			break;
		id = p->id;
		if (p->runs && !p->still && p->voice < 0 && !p->gave_up) {
			voice_get(p);
			p->gave_up = p->voice < 0 && now_ms() - p->asked >
			    1000;
			if (p->voice >= 0 || p->gave_up)
				graph_run(p->g, true);
			else
				again = now_ms() + 50;
		}
		loud = graph_loud(p->g);
		if (loud && !p->loud)
			voices_wake();
		p->loud = loud;
		n = graph_news(p->g, list, NEWS_AT_ONCE);
		for (i = 0; i < n && !w->dead; i++) {
			t = (struct told){ id, list[i].what, list[i].id, NULL };
			world_call(w, tell, &t, NULL);
		}
		if (n == NEWS_AT_ONCE)
			again = now_ms() + 1;
	}
	return again;
}

bool
audio_loud(const struct world *w)
{
	const struct stage *p;

	for (p = all; p != NULL; p = p->next)
		if (p->w == w && p->voice >= 0 && graph_loud(p->g))
			return true;
	return false;
}

void
audio_free(struct world *w)
{
	struct stage *p, *next;

	for (p = all; p != NULL; p = next) {
		next = p->next;
		if (p->w == w)
			stage_end(p);
	}
}

void
audio_install(struct world *w, struct js_obj *to)
{
	static const struct js_def d[] = {
		{ "audioNew", fn_new, 2, 0, 0 },
		{ "audioStill", fn_still, 3, 0, 0 },
		{ "audioEnd", fn_end, 1, 0, 0 },
		{ "audioRun", fn_run, 2, 0, 0 },
		{ "audioTime", fn_time, 1, 0, 0 },
		{ "audioHeard", fn_heard, 1, 0, 0 },
		{ "audioPause", fn_pause, 2, 0, 0 },
		{ "audioResult", fn_result, 2, 0, 0 },
		{ "audioNode", fn_node, 5, 0, 0 },
		{ "audioDrop", fn_drop, 2, 0, 0 },
		{ "audioLink", fn_link, 6, 0, 0 },
		{ "audioUnlink", fn_unlink, 6, 0, 0 },
		{ "audioSay", fn_say, 4, 0, 0 },
		{ "audioParam", fn_param, 6, 0, 0 },
		{ "audioChange", fn_change, 8, 0, 0 },
		{ "audioValue", fn_value, 3, 0, 0 },
		{ "audioClip", fn_clip, 5, 0, 0 },
		{ "audioClipEnd", fn_clip_end, 1, 0, 0 },
		{ "audioCurve", fn_curve, 3, 0, 0 },
		{ "audioWave", fn_wave, 5, 0, 0 },
		{ "audioIir", fn_iir, 4, 0, 0 },
		{ "audioStart", fn_start, 5, 0, 0 },
		{ "audioStop", fn_stop, 3, 0, 0 },
		{ "audioLook", fn_look, 7, 0, 0 },
		{ "audioPressed", fn_pressed, 2, 0, 0 },
		{ "audioAnswer", fn_answer, 5, 0, 0 },
		{ "audioEar", fn_ear, 3, 0, 0 },
		{ "audioTake", fn_take, 2, 0, 0 },
		{ "audioGive", fn_give, 3, 0, 0 },
		{ "audioDecode", fn_decode, 2, 0, 0 },
	};

	js_defs(w->J, to, d, COUNT(d));
}
