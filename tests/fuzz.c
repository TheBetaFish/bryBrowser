/* SPDX-License-Identifier: 0BSD */
/* Gives broken pages, style sheets and pictures to the browser's parts. Build
 * it with -fsanitize=address,undefined; anything found stops it.
 * usage: fuzz SEED ROUNDS FILE... */
#include "../src/css.h"
#include "../src/inner.h"
#include "../src/js.h"
#include "../src/layout.h"
#include "../src/page.h"
#include "../src/paint.h"
#include "../src/print.h"
#include "../src/picture.h"
#include "../src/typeface.h"
#include "../src/wasm.h"
#include "../src/world.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static unsigned long long state;

static unsigned
roll(unsigned n)
{
	state = state * 6364136223846793005ULL + 1442695040888963407ULL;
	return (unsigned)(state >> 33) % n;
}

static const char *const bits[] = {
	"<iframe src=a style='position:absolute;transform:rotate(9deg)'>",
	"<iframe srcdoc='<p>x' width=90%>", "<iframe style='opacity:.5'></iframe>",
	"<div style='filter:blur(2px);opacity:.3;overflow:hidden'>",
	"<script>document.querySelector('iframe').remove()</script>",
	"<script>document.querySelector('iframe').contentDocument.write('a')"
	"</script>",
	"<script>frames[0].postMessage([new Map([[1,{}]])],'*',[new "
	"MessageChannel().port1])</script>",
	"<script>new Worker('data:,1').postMessage(1);open('b','c')</script>",
	"<table>", "</table>", "<td colspan=999 rowspan=999>", "<select>",
	"<svg>", "</svg>", "<template>", "<b><p>", "</b>", "<!--", "-->",
	"<style>", "</style>", "{", "}", "(", ")", "\"", "'", ";", ":",
	"var(--a)", "--a:var(--a);", "calc(", "1e38px", "-1px", "NaN", "100%",
	"display:grid;", "display:flex;", "display:table;", "display:contents;",
	"display:inline-block;", "position:absolute;", "position:fixed;",
	"float:left;", "width:0;", "height:-5px;", "font-size:9999px;",
	"grid-template-columns:repeat(auto-fill,1px);", "z-index:-1;",
	"grid-area:1/2/3/4;", "columns:3;", "flex:1;", "order:-9;",
	"background:url(data:,x),linear-gradient(red,blue);", "opacity:.5;",
	"border-radius:9e9px;", "text-overflow:ellipsis;overflow:hidden;",
	"counter-reset:a 1 b;", "content:counters(a,'.');", "aspect-ratio:1/2;",
	"@media(", "@layer a{", "@import 'x';", ":is(", ":not(", ":has(", ">",
	"&#x110000;", "&amp", "\xff\xfe", "\xe2\x80", "<use href='#a'>",
	"<g id=a mask='url(#a)'>", "<details>", "<br>", "<li>", "<ol start=-9>",
	"999999999999", "translate:50% 50%;", "white-space:pre;", "\0",
	"transform:rotate(9deg);", "transform:scale(0);", "filter:blur(2px);",
	"transform:perspective(1px) rotateY(80deg);", "scale:1e9;",
	"clip-path:polygon(0 0,9px 9px);", "clip-path:circle();",
	"filter:drop-shadow(1px 1px);", "animation:a 1s infinite;",
	"animation:a 1ms,b 2s;", "transition:all 1s;", "@keyframes a{",
	"from{left:0}", "to{width:9px;transform:rotate(1turn)}", ":hover{",
	"backface-visibility:hidden;", "<script>", "</script>",
	"document.body.innerHTML=''", ".remove()", ".append(document.body)",
	"null", "[]", "()=>", "new Map", ".parentNode", "arguments",
	".getBoundingClientRect()", ".cloneNode(true)", "gc()",
	"<slot name=a>", "<slot></slot>", " slot=a", "<dialog open>",
	"<p popover id=p>", "<button popovertarget=p>", ":host{", "::slotted(",
	":host(", ":host-context(", "::part(a){", "::backdrop{", " part=a ",
	":popover-open{", ":modal{",
	"<script>document.querySelectorAll('div,p').forEach(e=>{try{e."
	"attachShadow({mode:'open'}).innerHTML='<style>:host{color:red}"
	"::slotted(*){margin:1px}</style><slot name=a></slot><p part=a>"
	"<slot>x</slot>'}catch{}})</script>",
	"<script>for(const e of document.querySelectorAll('[popover]'))e."
	"togglePopover()</script>",
	"<script>document.querySelector('dialog')?.showModal()</script>",
	"<script>{const r=document.querySelector('p')?.shadowRoot,s=new "
	"CSSStyleSheet;s.replaceSync('p{color:red}');if(r){r."
	"adoptedStyleSheets=[s];r.append(document.body.firstChild)}}</script>",
	"<script>try{document.body.append(new DOMParser().parseFromString("
	"'<a><b/></a>','text/xml').firstChild)}catch{}</script>",
};

static char *
spoil(const char *from, size_t n, size_t *len, bool text)
{
	size_t room = n + 4096;
	char *p = malloc(room);
	unsigned i, many = 1 + roll(text ? 12 : 6);

	memcpy(p, from, n);
	for (i = 0; i < many; i++) {
		size_t at = n > 0 ? roll((unsigned)n) : 0, k;

		switch (roll(text ? 6 : 4)) {
		case 0:			/* change a byte */
			if (n > 0)
				p[at] = (char)roll(256);
			break;
		case 1:			/* take some out */
			k = roll(64);
			k = k < n - at ? k : n - at;
			memmove(p + at, p + at + k, n - at - k);
			n -= k;
			break;
		case 2:			/* cut it off */
			if (roll(4) == 0)
				n = at;
			break;
		case 3:			/* the same again */
			k = roll(200);
			k = k < n - at ? k : n - at;
			if (n + k > room)
				break;
			memmove(p + at + k, p + at, n - at);
			n += k;
			break;
		default: {
			const char *s = bits[roll(sizeof(bits) /
			    sizeof(*bits))];

			k = strlen(s);
			if (n + k > room)
				break;
			memmove(p + at + k, p + at, n - at);
			memcpy(p + at, s, k);
			n += k;
			break;
		}
		}
	}
	/* An exact size, so that reading past the end is noticed */
	from = p;
	p = malloc(n > 0 ? n : 1);
	memcpy(p, from, n);
	free((char *)from);
	*len = n;
	return p;
}

/* What it says to the window: nobody's there */
static struct wire to = { .fd = -1 };

static void
wire_empty(struct wire *w)
{
	buf_free(&w->out);
	w->sent = 0;
}

static bool
any(const struct node *n)
{
	return n->next == NULL || roll(4) != 0;
}

static void
no_paper(const void *data, size_t n)
{
	(void)data, (void)n;
}

static void
as_page(const char *data, size_t n)
{
	static struct places places = { .there = any };
	struct page *p = page_new();
	struct request r = { 0 };
	struct image im = { 0 };
	int64_t now;
	int i;

	about.to = &to;
	page_size(p, 300 + (float)roll(900), 400, roll(4) == 0 ? 1.7f : 1);
	r.what = WHAT_PAGE;
	r.who = p;
	r.url = strdup("http://a.test/");
	r.status = 200;
	r.type = strdup("text/html");
	buf_add(&r.data, data, n);
	page_got(&r, p, false);
	for (i = 0; i < 3; i++) {
		now = now_ms() + 100000 * i;
		page_ready(p, now);
		inner_work(p, true);
	}
	im.w = im.stride = 320;
	im.h = 400;
	im.px = calloc((size_t)im.w * (size_t)im.h, 4);
	page_draw(p, &im, true, true, &places, NULL, NULL);
	wire_empty(&to);
	page_scroll(p, 0, (float)roll(3000));
	for (i = 0; i < 5; i++) {
		struct sight s = { .l = p->layout, .x = p->x, .y = p->y };
		struct item *t = p->layout != NULL ? paint_at(&s, (float)roll(
		    300), (float)roll(400)) : NULL;
		struct node *n = t != NULL ? t->box->node : NULL;

		page_over(p, n);
		if (roll(2) == 0)
			page_press(p, n);
		page_ready(p, now_ms() + 1000 * i);
	}
	page_find(p, "a");
	page_draw(p, &im, true, true, &places, NULL, NULL);
	if (roll(6) == 0 && p->doc != NULL) {
		struct paper paper = { 200 + (float)roll(300), 200 + (float)
		    roll(300), roll(2) == 0 };

		print_begin(p, &paper);
		page_ready(p, now_ms());
		if (p->layout == NULL || p->layout->h < 10 * p->h)
			print_do(p, &paper, no_paper);
		print_end(p);
		page_draw(p, &im, true, true, &places, NULL, NULL);
	}
	wire_empty(&to);
	free(im.px);
	page_free(p);
}

static void
as_font(const char *data, size_t n)
{
	struct typeface *f = typeface_read((const uint8_t *)data, n);
	float up, down, gap;
	int i;

	if (f == NULL)
		return;
	typeface_high(f, &up, &down, &gap);
	for (i = 0; i < 300; i++) {
		struct shape s = { 0 };
		int glyph = i < 256 ? typeface_find(f, (uint32_t)i) : (int)roll(
		    70000);

		typeface_wide(f, glyph);
		typeface_shape(f, glyph, 20, 0, 20, &s);
		shape_free(&s);
	}
	typeface_free(f);
}

/* What's allowed is run, too, by a page. */
static void
as_wasm(const char *data, size_t n)
{
	static const char digits[] = "0123456789abcdef";
	char *why = NULL;
	struct wmodule *m = wasm_read((const uint8_t *)data, n, &why);
	struct buf page = { 0 };
	uint32_t i;

	free(why);
	if (m == NULL)
		return;
	for (i = 0; i < m->nbodies; i++)
		wasm_code(m, m->outer_funcs + i);
	wasm_free(m);
	buf_str(&page, "<p id=o><script>const im = {}, m = new WebAssembly."
	    "Module(Uint8Array.from('");
	for (i = 0; i < n; i++) {
		char two[3] = { digits[(data[i] >> 4) & 15], digits[data[i] &
		    15], ' ' };

		buf_add(&page, two, i + 1 < n ? 3 : 2);
	}
	buf_str(&page, "'.split(' '), x => parseInt(x, 16)));"
	    "for (const { module, name, kind } of WebAssembly.Module.imports(m))"
	    "(im[module] ??= {})[name] = kind[0] === 'f' ? (...a) => { if ("
	    "Math.random() < .1) [a, new Array(1e5)]; return a[0]; } : kind[0]"
	    " === 'm' ? new WebAssembly.Memory({ initial: 1, maximum: 9 }) : "
	    "kind[0] === 't' ? new WebAssembly.Table({ initial: 9, element: "
	    "'anyfunc' }) : 0;"
	    "const e = new WebAssembly.Instance(m, im).exports;"
	    "for (const k in e) for (const v of [[0, 0, 0], [1, 2, 3], [0n, 0n,"
	    " 0n], [-1, 1, {}]]) try { if (e[k].call) e[k](...v); else if (e[k]."
	    "grow) { e[k].grow(1); e[k].buffer?.slice(0, 9); } } catch {}"
	    "</script>");
	as_page(page.p, page.n);
	buf_free(&page);
}

int
main(int argc, char **argv)
{
	long i, rounds;
	int k;

	if (argc < 4)
		return 2;
	state = strtoull(argv[1], NULL, 10) * 7919 + 1;
	rounds = atol(argv[2]);
	about.accent = 0xff3b76d6;
	world_base(__builtin_frame_address(0));
	js_fast_room(2);		/* most scripts here are short */
	for (i = 0; i < rounds; i++)
		for (k = 3; k < argc; k++) {
			FILE *f = fopen(argv[k], "rb");
			struct stat st;
			char *data, *bad;
			const char *dot = strrchr(argv[k], '.');
			size_t n;
			bool html = dot != NULL && strstr(dot, "htm") != NULL;

			if (f == NULL || fstat(fileno(f), &st) != 0)
				return 2;
			data = malloc((size_t)st.st_size + 1);
			n = fread(data, 1, (size_t)st.st_size, f);
			fclose(f);
			alarm(20);		/* it must never hang */
			bad = spoil(data, n, &n, html || strcmp(dot, ".svg") ==
			    0);
			f = fopen("fuzz.last", "wb");
			fwrite(bad, 1, n, f);
			fclose(f);
			if (html)
				as_page(bad, n);
			else if (strcmp(dot, ".wasm") == 0)
				as_wasm(bad, n);
			else if (strstr(dot, ".ttf") != NULL || strstr(dot,
			    ".woff") != NULL)
				as_font(bad, n);
			else {
				struct picture *p = picture_decode(
				    (const uint8_t *)bad, n);

				if (p != NULL && p->svg != NULL && p->w <
				    2000 && p->h < 2000) {
					uint32_t *px = calloc(100 * 100, 4);

					svg_draw(p->svg, px, 100, 100, 0);
					free(px);
				}
				picture_free(p);
			}
			free(bad);
			free(data);
		}
	return 0;
}
