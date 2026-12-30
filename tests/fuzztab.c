/* SPDX-License-Identifier: 0BSD */
/* Pages' processes that belong to someone else and say anything at all: the
 * window has to survive them, and none may get what isn't theirs.
 * usage: fuzztab SEED SECONDS */
#include "../src/cell.h"
#include "../src/page.h"
#include "../src/recall.h"
#include "../src/tab.h"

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

static void
evil(int fd)
{
	struct wire to = { .fd = fd };
	struct msg *m;
	int i, k, room = 0;

	state ^= (unsigned long long)getpid() * 104729;
	for (;;) {
		wire_read(&to, false);
		while ((m = wire_next(&to)) != NULL) {
			if (m->what == TO_ROOM)
				room = (int)get_int(&m->r);
			free(m);
		}
		if (to.dead || roll(3000) == 0)
			_exit(0);
		for (i = 0; i < 20; i++) {
			int what = FROM_FRAME + (int)roll(FROM_DUMP + 2 -
			    FROM_FRAME);
			struct buf *b = wire_begin(&to, what);

			/* Now and then as it should be, to get further */
			if (what == FROM_FRAME && roll(2) == 0) {
				put_int(b, room);
				put_int(b, (int)roll(2));
				put_int(b, 1 + (int)roll(1000));
				put_int(b, 1 + (int)roll(1000));
			} else if (what == FROM_GO && roll(2) == 0) {
				put_text(b, texts[roll(COUNT(texts))]);
				put_int(b, (int)roll(2));
				put_text(b, "body");
				put_text(b, "text/plain");
				for (k = 0; k < 4; k++)
					put_int(b, (int)roll(2));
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
			if (roll(2000) == 0) {	/* not even a message */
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
	long rounds = 0, drawn = 0;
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
			struct tab *t = tabs.tab[i];
			const uint32_t *px = tab_front(t);

			tab_place(t, tabs.w, tabs.h, i == tabs.cur, true,
			    true);
			if (px != NULL) {
				said += px[0] + px[(size_t)t->front_w *
				    (size_t)t->front_h - 1];
				drawn++;
			}
			tab_drawn(t);
			if (t->said != NULL)
				tab_answer(t, "x");
			if (starts(t->url, "file:")) {
				printf("not ok: a page got to %s\n", t->url);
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
	printf("%ld rounds, %ld pictures: fine\n", rounds, drawn);
	return said == 12345;
}
