/* SPDX-License-Identifier: 0BSD */
/* What's an ad, and what isn't? */
#include "../src/ads.h"
#include "../src/recall.h"

#include <stdio.h>
#include <string.h>

static const struct { const char *page, *url; bool ad; } ways[] = {
	{ "https://news.example/", "https://ad.doubleclick.net/x?y", true },
	{ "https://news.example/", "https://doubleclick.net", true },
	{ "https://news.example/", "https://notdoubleclick.net/", false },
	{ "https://news.example/", "https://doubleclick.net.example/", false },
	{ "https://news.example/", "https://ads.news.example/a.js", false },
	{ "https://www.doubleclick.net/", "https://ad.doubleclick.net/", false },
	{ "https://news.example/", "https://www.facebook.com/tr?id=1", true },
	{ "https://news.example/", "https://www.facebook.com/tr/?id=1", true },
	{ "https://news.example/", "https://www.facebook.com/travel", false },
	{ "https://news.example/", "https://www.facebook.com/", false },
	{ "https://news.example/", "https://www.google.com/pagead/1p", true },
	{ "https://news.example/", "https://www.google.com/recaptcha/", false },
	{ "https://news.example/", "https://fonts.googleapis.com/css", false },
	{ "https://news.example/", "https://imasdk.googleapis.com/a", true },
	{ "https://news.example/", "https://2mdn.net/", true },
	{ "https://news.example/", "https://s0.2mdn.net/", true },
	{ "https://news.example/", "https://zqtk.net/", true },
	{ "https://news.example/", "data:text/plain,doubleclick.net", false },
	{ "https://news.example/", "https://net/", false },
	{ "https://news.example/", "https://127.0.0.1/", false },
};

int
main(void)
{
	const char *page = "https://www.news.example/a", *more =
	    "https://x.mine.example/", *ad = "wss://ad.doubleclick.net/";
	int i, bad = 0, n = COUNT(ways);

	for (i = 0; i < COUNT(ways); i++)
		if (ads_known(ways[i].page, ways[i].url) != ways[i].ad) {
			printf("not ok: %s from %s\n", ways[i].url,
			    ways[i].page);
			bad++;
		}
#define IS(what) (n++, (what) ? (void)0 : (bad++, (void)printf("not ok: %s\n", \
    #what)))
	IS(ads_blocked(page, ad));
	IS(!ads_blocked("about:start", ad));
	IS(!ads_blocked(page, more));
	IS(ads_more_set("mine.example", true));
	IS(ads_blocked(page, more));
	IS(!ads_blocked(page, "https://notmine.example/"));
	IS(!ads_blocked("https://mine.example/", more));
	IS(!ads_more_set("not a host", true));
	IS(!ads_more_set("nodot", true));
	ads_toggle(page);
	IS(!ads_off("http://news.example/"));
	IS(!ads_blocked(page, ad));
	IS(!ads_blocked(page, more));
	IS(ads_blocked("https://other.example/", ad));
	ads_toggle(page);
	IS(ads_blocked(page, ad));
	ads_more_set("https://mine.example/x", false);
	IS(!ads_blocked(page, more));
	printf("%d ways, %d bad\n", n, bad);
	return bad != 0;
}
