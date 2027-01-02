/* SPDX-License-Identifier: 0BSD */
/* Runs scripts without a page: ./js [-m] [-s] [-u] [-t SECONDS] FILE...
 * -m: the last one is a module; -s: it's strict; -u: don't mind promises that
 * fail unheard. What nobody catches goes to
 * stderr, and the status is 1. -f N: turn into the processor's own what has
 * run N times; 0: nothing */
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "crew.h"
#include "jsint.h"

static bool bad, quiet;

static char *
load(const char *path, size_t *n)
{
	FILE *f = strcmp(path, "-") == 0 ? stdin : fopen(path, "rb");
	struct buf b = { 0 };
	char part[4096];
	size_t got;

	if (f == NULL)
		return NULL;
	while ((got = fread(part, 1, sizeof(part), f)) > 0)
		buf_add(&b, part, got);
	if (f != stdin)
		fclose(f);
	*n = b.n;
	return b.p != NULL ? b.p : xstrdup("");
}

static jsv
print(js *J, jsv self, int n, jsv *a)
{
	int i;

	(void)self;
	for (i = 0; i < n; i++)
		printf("%s%s", i > 0 ? " " : "", js_is_str(a[i]) ? js_utf8(J,
		    a[i], NULL) : js_say(J, a[i]));
	printf("\n");
	return JS_UNDEF;
}

static jsv
do_gc(js *J, jsv self, int n, jsv *a)
{
	(void)self, (void)n, (void)a;
	js_collect(J);
	return JS_UNDEF;
}

static jsv
do_eval(js *J, jsv self, int n, jsv *a)
{
	size_t len;
	const char *s = js_utf8(J, js_to_str(J, ARG(0)), &len);

	(void)self;
	return js_eval(J, s, len, "evalScript", 1);
}

static jsv
do_detach(js *J, jsv self, int n, jsv *a)
{
	(void)self;
	js_invoke(J, ARG(0), js_text_key(J, "transfer"), 0, NULL);
	return JS_NULL;
}

static jsv
do_clock(js *J, jsv self, int n, jsv *a)
{
	(void)J, (void)self, (void)n, (void)a;
	return js_num((double)now_ms());
}

static jsv
say_error(js *J, void *with)
{
	jsv e = *(jsv *)with, s = JS_UNDEF;

	if (js_is_obj(e))
		s = js_get_text(J, e, "stack");
	/* The name counts for the tests. */
	if (js_is_obj(e))
		fprintf(stderr, "%s\n", js_utf8(J, js_to_str(J, e), NULL));
	fprintf(stderr, "%s\n", js_is_str(s) ? js_utf8(J, s, NULL) : js_say(J,
	    e));
	return JS_UNDEF;
}

static void
report(js *J, jsv e)
{
	jsv unused;

	bad = true;
	if (J->fatal) {
		fprintf(stderr, "stopped: %s\n", js_is_str(e) ? "text" :
		    "too much");
		J->fatal = false;
	}
	if (!js_try(J, say_error, &e, NULL, &unused))
		fprintf(stderr, "(error while saying the error)\n");
}

static char *
module_url(js *J, const char *base, const char *name)
{
	char *copy = xstrdup(base);
	struct buf b = { 0 };

	(void)J;
	buf_printf(&b, "%s/%s", dirname(copy), starts(name, "./") ? name + 2 :
	    name);
	free(copy);
	return b.p;
}

static void
module_want(js *J, struct js_module *m)
{
	size_t n = 0;
	char *text = load(m->url, &n);

	if (text == NULL)
		js_module_failed(J, m, "Can't load the module");
	else
		js_module_text(J, m, text, n);
	free(text);
}

struct script { const char *name; bool module, strict; };

static jsv
run_file(js *J, void *with)
{
	struct script *s = with;
	size_t n;
	char *text;
	jsv r;

	if (s->module) {
		struct js_promise *p = js_ptr(r = js_module_run(J,
		    js_module_get(J, s->name)));

		js_jobs(J);
		p->handled = true;
		if (p->state == 2)
			js_throw(J, p->value);
		return r;
	}
	text = load(s->name, &n);
	if (text == NULL) {
		perror(s->name);
		exit(2);
	}
	if (s->strict) {
		struct buf b = { 0 };

		buf_str(&b, "\"use strict\";");
		buf_add(&b, text, n);
		free(text);
		text = b.p;
		n = b.n;
	}
	r = js_eval(J, text, n, s->name, 1);
	free(text);
	return r;
}

static void
finish(js *J)
{
	int i;

	js_jobs(J);
	for (i = 0; i < J->nlost && !quiet; i++)
		report(J, ((struct js_promise *)js_ptr(J->lost[i]))->value);
	J->nlost = 0;
	js_fast_rest();
}

int
main(int argc, char **argv)
{
	js *J;
	bool module = false, strict = false;
	int c, seconds = 0, when = JS_FAST_WHEN;
	struct js_obj *o;

	crew_look();
	J = js_new((size_t)1 << 30);
	while ((c = getopt(argc, argv, "msut:f:")) != -1)
		switch (c) {
		case 'm': module = true; break;
		case 's': strict = true; break;
		case 'u': quiet = true; break;
		case 't': seconds = atoi(optarg); break;
		case 'f': when = atoi(optarg); break;
		default: return 2;
		}
	if (when > 0)
		js_fast_room((uint32_t)when);
	J->report = report;
	J->module_want = module_want;
	J->module_url = module_url;
	if (seconds > 0)
		J->until = now_ms() + seconds * 1000;
	js_def(J, J->global, js_text_key(J, "print"), js_from_obj(js_fn_new(J,
	    print, "print", 1)), PW | PC);
	o = js_obj_new(J, P_OBJECT);
	js_def(J, o, js_text_key(J, "log"), js_from_obj(js_fn_new(J, print,
	    "log", 1)), PW | PE | PC);
	js_def(J, J->global, js_text_key(J, "console"), js_from_obj(o), PW |
	    PC);
	o = js_obj_new(J, P_OBJECT);
	js_def(J, o, js_text_key(J, "gc"), js_from_obj(js_fn_new(J, do_gc,
	    "gc", 0)), PW | PC);
	js_def(J, o, js_text_key(J, "evalScript"), js_from_obj(js_fn_new(J,
	    do_eval, "evalScript", 1)), PW | PC);
	js_def(J, o, js_text_key(J, "detachArrayBuffer"), js_from_obj(
	    js_fn_new(J, do_detach, "detachArrayBuffer", 1)), PW | PC);
	js_def(J, o, js_text_key(J, "clock"), js_from_obj(js_fn_new(J,
	    do_clock, "clock", 0)), PW | PC);
	js_def(J, o, js_text_key(J, "global"), js_from_obj(J->global), PW |
	    PC);
	js_def(J, J->global, js_text_key(J, "$262"), js_from_obj(o), PW | PC);
	for (; optind < argc && !bad; optind++) {
		struct script s = { argv[optind], module && optind == argc - 1,
		    strict && optind == argc - 1 };
		jsv error;

		if (!js_try(J, run_file, &s, NULL, &error))
			report(J, error);
		finish(J);
	}
	fflush(stdout);
	js_free(J);
	return bad;
}
