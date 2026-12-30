/* SPDX-License-Identifier: 0BSD */
/* One start of the browser, for shelf.py: it asks for things as a page would.
 * from URL, get URL, font URL, again (the page is loaded once more), forget
 * HOST, forget all */
#include "../src/keeper.h"
#include "../src/net.h"
#include "../src/tab.h"

#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int
main(int argc, char **argv)
{
	const char *from = "";
	int64_t newer = 0;
	int i;

	tabs.dump = -1;
	if (!keeper_start("", "", 0, false))
		return 1;
	net_start();
	for (i = 1; i < argc; i++) {
		struct pollfd p = { net_fd(), POLLIN, 0 };
		struct request *r;
		bool font = strcmp(argv[i], "font") == 0;

		if (strcmp(argv[i], "again") == 0) {
			usleep(2000);
			newer = now_ms();
			continue;
		}
		if (i + 1 == argc)
			return 2;
		i++;
		if (strcmp(argv[i - 1], "from") == 0) {
			from = argv[i];
			continue;
		}
		if (strcmp(argv[i - 1], "forget") == 0) {
			net_forget(strcmp(argv[i], "all") == 0 ? NULL :
			    argv[i]);
			continue;
		}
		r = xcalloc(1, sizeof(*r));
		r->url = xstrdup(argv[i]);
		r->referrer = xstrdup(from);
		r->what = 1;
		r->newer = newer;
		if (font) {
			r->method = xstrdup("GET");
			r->headers = xprintf("Origin: %s\r\n", from);
			r->blind = r->lasts = true;
		}
		net_ask(r);
		while ((r = net_done()) == NULL)
			poll(&p, 1, 10000);
		printf("%d %.*s %s%s\n", r->status, r->data.n < 60 ?
		    (int)r->data.n : 60, r->data.p != NULL ? r->data.p : "",
		    r->type != NULL ? r->type : "-", font && r->heads != NULL &&
		    strstr(r->heads, "ccess-") != NULL ? " allowed" : "");
		net_free(r);
	}
	/* Those who write it down come after those who hand it over. */
	usleep(150000);
	return 0;
}
