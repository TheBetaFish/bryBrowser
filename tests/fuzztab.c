/* SPDX-License-Identifier: 0BSD */
/* Pages' processes that belong to someone else and say anything at all: the
 * window has to survive them, and none may get what isn't theirs.
 * usage: fuzztab SEED SECONDS */
#include "../src/cell.h"
#include "../src/page.h"
#include "../src/recall.h"
#include "../src/speaker.h"
#include "../src/tab.h"
#include "../src/vault.h"

#include <sys/mman.h>

#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static unsigned long long state;
static long said;

static unsigned
roll(unsigned n)
{
	state = state * 6364136223846793005ULL + 1442695040888963407ULL;
	return (unsigned)(state >> 33) % n;
}

static const char *const texts[] = {
	"http://127.0.0.1:1/", "http://127.0.0.1:1/x#a", "http://other.test/",
	"file:///etc/passwd", "about:start", "about:forget?history=1&sites=1",
	"view-source:file:///etc/passwd", "data:text/html,x", "javascript:1",
	"", "GET", "POST", "a", "text/html", "x\r\ny: z", "https://", "http:",
	"about:sites?forget=x", "a=b; domain=test", "Cookie\nx\nOrigin\ny\n",
	"\xff\xfe", "mailto:a", "view-source:view-source:about:start",
};

static void
anything(struct buf *b)
{
	static const long long numbers[] = { 0, 1, 2, -1, 100, 1 << 20,
	    0x7fffffff, -0x7fffffffLL - 1, 0x7fffffffffffffffLL };
	char part[64];
	unsigned i;

	switch (roll(8)) {
	case 0:
	case 1:
		put_int(b, numbers[roll(COUNT(numbers))]);
		break;
	case 2:
		put_int(b, (int)roll(2));
		break;
	case 3:
		put_real(b, roll(3) == 0 ? 0.0 / 0.0 : roll(2) == 0 ? 1e300 :
		    (double)roll(1000));
		break;
	case 4:
		put_text(b, NULL);
		break;
	case 5:
		for (i = 0; i < sizeof(part); i++)
			part[i] = (char)roll(256);
		buf_add(b, part, roll(sizeof(part)));
		break;
	default:
		put_text(b, texts[roll(COUNT(texts))]);
	}
}

/* All of them use the same few, whoever has them. */
static void
port_put(struct buf *b)
{
	char name[40];

	snprintf(name, sizeof(name), "%032u", roll(20));
	put_text(b, name);
}

static void
ports_put(struct buf *b)
{
	int n = (int)roll(4);

	for (put_int(b, n); n > 0; n--)
		port_put(b);
}

/* Sound that can't be: the window plays it while this changes. */
static void
noise(struct voices *v)
{
	int n = (int)roll(20), i;
	struct voice *o;

	while (n-- > 0) {
		o = &v->voice[roll(VOICES)];
		atomic_store(&o->on, (uint32_t)roll(3));
		atomic_store(&o->gain, (uint32_t)roll(2) * 65536 + (uint32_t)
		    roll(3) * 2000000000);
		atomic_store(&o->wrote, roll(2) == 0 ? roll(9999) :
		    ~(uint64_t)0 - roll(9999));
		atomic_store(&o->drop, roll(3) != 0 ? roll(9999) : ~(uint64_t)0
		    - roll(9999));
		atomic_store(&o->read, roll(9999));
		atomic_store(&v->late, -(int64_t)roll(9999));
		for (i = 0; i < 200; i++) {
			uint32_t any = (uint32_t)roll(65536) << 16;

			memcpy(&o->s[roll(VOICE_ROOM)][roll(2)], &any, 4);
		}
	}
}

static void
evil(int fd)
{
	struct voices *v = NULL;
	struct wire to = { .fd = fd };
	struct msg *m;
	int i, k, room = 0;

	state ^= (unsigned long long)getpid() * 104729;
	for (;;) {
		wire_read(&to, false);
		while ((m = wire_next(&to)) != NULL) {
			if (m->what == TO_ROOM) {
				room = (int)get_int(&m->r);
				close(wire_file(&to));
			} else if (m->what == TO_SOUND) {
				int file = wire_file(&to);

				v = file < 0 ? MAP_FAILED : mmap(NULL,
				    sizeof(*v), PROT_READ | PROT_WRITE,
				    MAP_SHARED, file, 0);
				if (v == MAP_FAILED)
					v = NULL;
				close(file);
			}
			free(m);
		}
		if (to.dead || roll(9000) == 0)
			_exit(0);
		if (v != NULL)
			noise(v);
		for (i = 0; i < 20; i++) {
			int what = FROM_FRAME + (int)roll(FROM_SOUND + 2 -
			    FROM_FRAME);
			struct buf *b;

			/* These end it, mostly: the others need some time. */
			if ((what == FROM_GO || what == FROM_STEP || what ==
			    FROM_RELOAD || what == FROM_SHUT || what ==
			    FROM_OPEN) && roll(30) != 0)
				what = FROM_INNER;
			b = wire_begin(&to, what);

			/* Now and then as it should be, to get further */
			if (what == FROM_FRAME && roll(2) == 0) {
				put_int(b, room);
				put_int(b, (int)roll(2));
				put_int(b, 1 + (int)roll(1000));
				put_int(b, 1 + (int)roll(1000));
			} else if (what == FROM_GO && roll(2) == 0) {
				put_text(b, texts[roll(COUNT(texts))]);
				put_int(b, (int)roll(2));
				put_bytes(b, "body", 4);
				put_text(b, "text/plain");
				put_int(b, (int)roll(2));
				put_int(b, (int)roll(GO_OPEN + 1));
				put_int(b, (int)roll(4));
				put_int(b, (int)roll(2));
				put_int(b, (int)roll(2));
			} else if (what == FROM_INNER && roll(4) != 0) {
				put_int(b, 1 + (int)roll(4));
				put_int(b, 1 + (int)roll(3));
				put_text(b, texts[roll(COUNT(texts))]);
				put_int(b, (int)roll(2));
				put_bytes(b, "text", 4);
				put_text(b, roll(2) == 0 ? NULL : "name");
				put_int(b, roll(2) == 0 ? 0 : (int)roll(64));
				put_int(b, (int)roll(2));
			} else if (what == FROM_PLACES && roll(4) != 0) {
				for (k = 0; k < 44; k++)
					put_int(b, k % 11 == 0 ? 1 + k / 11 :
					    (int)roll(900) - 100);
			} else if (what == FROM_DROP) {
				if (roll(5) == 0)
					put_int(b, (int)roll(5));
			} else if (what == FROM_POST && roll(2) == 0) {
				put_int(b, (int)roll(WHO_OTHER + 1));
				put_int(b, (int)roll(6));
				put_text(b, "*");
				ports_put(b);
				put_bytes(b, "what", 4);
			} else if (what == FROM_PORT_AT || what ==
			    FROM_PORT) {
				port_put(b);
				ports_put(b);
				put_bytes(b, "what", 4);
			} else if (what == FROM_SOCK && roll(2) == 0) {
				put_int(b, 1 + (int)roll(9));
				put_int(b, (int)roll(5));
				put_text(b, "ws://127.0.0.1:1/");
				put_bytes(b, "a, b", 4);
			} else if (what == FROM_KEEP && roll(9) != 0) {
				int how = (int)roll(KEEP_END + 1), most = how
				    == KEEP_GET || how == KEEP_CLEAR || how ==
				    KEEP_COUNT ? 2 : (int)roll(6);

				if (how == KEEP_END && roll(3) != 0)
					how = KEEP_PUT;
				put_int(b, how);
				put_int(b, 1 + (int)roll(6));
				put_int(b, 1 + (int)roll(6));
				put_int(b, (int)roll(4));
				put_int(b, (int)roll(9));
				put_int(b, most);
				for (k = 0; k < most; k++) {
					put_bytes(b, &"abcdefgh"[roll(7)], 1 +
					    roll(2));
					if (how != KEEP_PUT)
						continue;
					put_int(b, (int)roll(2));
					put_bytes(b, "value", roll(6));
				}
			} else if (what == FROM_ICON && roll(4) != 0) {
				static uint8_t px[32 * 32 * 4];

				px[roll(sizeof(px))] = (uint8_t)roll(256);
				put_bytes(b, px, roll(9) != 0 ? sizeof(px) :
				    roll(sizeof(px)));
			} else if (what == FROM_STATE && roll(2) == 0) {
				put_text(b, texts[roll(COUNT(texts))]);
				for (k = 0; k < 4; k++)
					put_int(b, (int)roll(2));
				for (k = 0; k < 3; k++)
					put_real(b, (double)roll(9999));
				put_int(b, (int)roll(9));
				put_int(b, (int)roll(9));
			} else if (what == FROM_FETCH && roll(2) == 0) {
				put_int(b, (int)roll(99));
				put_text(b, texts[9 + roll(3)]);
				put_text(b, texts[roll(COUNT(texts))]);
				put_text(b, "X-a\nb\n");
				put_int(b, 1);
				put_text(b, "x");
				put_int(b, (int)roll(2));
				put_int(b, (int)roll(3));
			} else
				for (k = (int)roll(10); k > 0; k--)
					anything(b);
			wire_end(&to);
			if (roll(9000) == 0) {	/* not even a message */
				static const char junk[9] = "\1\2\3\4\5\6\7\x7f";

				if (write(fd, junk, 1 + roll(8)) < 0)
					_exit(0);
			}
		}
		wire_flush(&to, false);
		if (wire_waits(&to))
			usleep(1000);
	}
}

static void
nothing(void)
{
}

static void
notice(const char *text)
{
	said += (long)strlen(text);
}

static void
show(int i)
{
	tabs.cur = i;
	tab_wake(tabs.tab[i]);
}

/* As the window does it */
static void
hear(struct tab *t, int what, struct reader *r)
{
	const char *s;

	(void)t;
	(void)what;
	while ((s = get_text(r)) != NULL && !r->bad)
		said += (long)strlen(s);
}

int
main(int argc, char **argv)
{
	int64_t end;
	long rounds = 0, drawn = 0, inner = 0;
	uint32_t *all = xcalloc(2100 * 2100, 4);
	int i;

	if (argc < 3)
		return 2;
	state = strtoull(argv[1], NULL, 10) * 7919 + 1;
	tabs.dump = -1;
	tabs.w = 640;
	tabs.h = 400;
	tabs.notice = notice;
	tabs.show = show;
	tabs.hear = hear;
	tabs_ready();
	cell_nursery(evil, nothing);
	net_start();
	end = now_ms() + atoi(argv[2]) * 1000;
	while (now_ms() < end) {
		alarm(20);		/* it must never hang */
		if (tabs.n < 3 || (tabs.n < 12 && roll(50) == 0))
			tab_new(texts[roll(5) == 0 ? 4 : roll(2)], roll(2) ==
			    0, NULL);
		i = (int)roll((unsigned)tabs.n);
		switch (roll(12)) {
		case 0:
			if (roll(9) == 0)
				tab_shut(i);
			break;
		case 1:
			tab_step(tabs.tab[i], (int)roll(5) - 2);
			break;
		case 2:
			tab_reload(tabs.tab[i]);
			break;
		case 3:
			tab_stop(tabs.tab[i]);
			break;
		case 4:
			tabs.w = 50 + (int)roll(2000);
			tabs.h = 50 + (int)roll(2000);
			break;
		case 5:
			tabs.acted = now_ms();
			break;
		case 6:
			tab_ping(tabs.tab[i]);
			tab_source(tabs.tab[i]);
			break;
		case 7:
			show(i);
			break;
		}
		tabs_network();
		tabs_work();
		for (i = 0; i < tabs.n; i++) {
			struct tab *t = tabs.tab[i], *k;
			const uint32_t *px = tab_front(t);

			tab_place(t, tabs.w, tabs.h, i == tabs.cur ? SHOW_IT :
			    SHOW_NOT, true, true);
			if (i == tabs.cur && roll(20) == 0)
				tab_draw(t, all, tabs.w, tabs.h, 2100);
			if (roll(4) == 0)
				tab_mouse(t, (int)roll(4), (int)roll(700),
				    (int)roll(500), (int)roll(4), 1, 0, 1);
			if (px != NULL) {
				said += px[0] + px[(size_t)t->front_w *
				    (size_t)t->front_h - 1];
				drawn++;
			}
			tab_drawn(t);
			if (tab_says(t) != NULL)
				tab_answer(tab_says(t), "x");
			for (k = t; k != NULL; k = tab_next_in(t, k)) {
				inner += k != t;
				if (!starts(k->url, "file:") && (k->from == NULL
				    || !starts(k->from, "file:")))
					continue;
				printf("not ok: a page got to %s\n", k->url);
				return 1;
			}
		}
		if (roll(500) == 0) {
			struct buf b = { 0 };

			recall_tabs(&b);
			buf_free(&b);
		}
		rounds++;
		poll(NULL, 0, 1);
	}
	while (tabs.n > 0)
		tab_shut(0);
	free(all);
	printf("%ld rounds, %ld pictures, %ld times a frame: fine\n", rounds,
	    drawn, inner);
	return said == 12345;
}
