/* SPDX-License-Identifier: 0BSD */
/* Is it all still there when the browser starts again, and gone when it was
 * told to forget? It makes a home of its own for that. */
#include "../src/cookies.h"
#include "../src/keeper.h"
#include "../src/recall.h"

#include <sys/stat.h>
#include <sys/wait.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int bad;

static void
is(const char *what, bool fine)
{
	if (!fine) {
		printf("not ok: %s\n", what);
		bad++;
	}
}

static void
cookie(const char *url, const char *line)
{
	struct url u;

	if (url_split(url, &u))
		cookie_set(&u, line, false, NULL);
}

static bool
sent(const char *url, const char *want)
{
	struct buf b = { 0 };
	struct url u;
	bool same;

	buf_str(&b, "");
	if (url_split(url, &u))
		cookies_add(&b, &u, false, false, NULL);
	same = strcmp(b.p != NULL ? b.p : "", want) == 0;
	if (!same)
		printf("sent: %s\n", b.p);
	buf_free(&b);
	return same;
}

static const char *
kept(const char *origin, const char *key)
{
	const struct kept *k;

	for (k = site_kept(origin); k != NULL; k = k->next)
		if (strcmp(k->key, key) == 0)
			return k->value;
	return "";
}

static void
some_tabs(struct buf *b)
{
	put_text(b, "the tabs");
}

static void
first(void)
{
	is("nothing is there at first", nbeen == 0 && nmarks == 0);
	cookie("https://a.test/", "in=yes; Max-Age=1000; Secure; HttpOnly");
	cookie("https://a.test/", "more=1; Max-Age=1000");
	cookie("https://a.test/", "gone=1; Max-Age=1000");
	cookie("https://a.test/", "gone=1; Max-Age=0");
	cookie("https://b.test/", "b=2; Max-Age=1000");
	is("localStorage", site_keep("https://a.test", "k\n1", "v\xc3\xa4") &&
	    site_keep("https://a.test", "k2", "old") && site_keep(
	    "https://a.test", "k2", "new") && site_keep("https://b.test", "x",
	    "y"));
	been_add("https://a.test/1", "One", "");
	been_add("https://a.test/2", "Two", "a.test");
	been_title("https://a.test/2", "Two, really");
	mark_toggle("https://a.test/", "A mark");
	settings.no_scripts = true;
	compat_toggle("https://www.a.test/x");
	compat_toggle("https://b.test/");
	compat_toggle("https://c.test/");
	compat_toggle("https://b.test/");
	settings_changed();
	recall_tabs = some_tabs;
	tabs_changed();
}

static void
second(void)
{
	size_t len;
	char *were = recall_tabs_were(&len), **host;
	struct reader r = { (uint8_t *)were, (uint8_t *)were + len, false };
	int i, k;

	is("cookies", sent("https://a.test/", "Cookie: in=yes; more=1\r\n"));
	is("cookies stay secure", sent("http://a.test/",
	    "Cookie: more=1\r\n"));
	is("cookies of others", sent("https://c.test/", ""));
	is("localStorage is back", strcmp(kept("https://a.test", "k\n1"),
	    "v\xc3\xa4") == 0 && strcmp(kept("https://a.test", "k2"), "new") ==
	    0);
	is("and only for its own site", *kept("http://a.test", "k2") == '\0' &&
	    *kept("https://b.test", "k2") == '\0');
	is("history", nbeen == 2 && strcmp(been[1].title, "Two, really") == 0 &&
	    strcmp(been[1].from, "a.test") == 0);
	is("bookmarks", mark_find("https://a.test/") == 0);
	is("settings", settings.no_scripts);
	is("compatibility mode", compat_for("http://a.test/") && !compat_for(
	    "https://b.test/") && compat_for("https://c.test/") && !compat_for(
	    "https://test/") && !compat_for("about:help"));
	is("tabs", were != NULL && strcmp(get_line(&r), "the tabs") == 0);
	free(were);
	k = sites_all(&host);
	is("two sites keep something", k == 2);
	for (i = 0; i < k; i++)
		free(host[i]);
	free(host);
	sites_forget("a.test");
	been_forget();
}

static void
third(void)
{
	is("a site was forgotten", sent("https://a.test/", "") && *kept(
	    "https://a.test", "k2") == '\0');
	is("the other one wasn't", sent("https://b.test/",
	    "Cookie: b=2\r\n") && strcmp(kept("https://b.test", "x"), "y") ==
	    0);
	is("the history was", nbeen == 0);
	is("its compatibility mode too", !compat_for("https://a.test/") &&
	    compat_for("https://c.test/"));
	is("bookmarks weren't", nmarks == 1);
	sites_forget(NULL);
}

static void
fourth(void)
{
	char **host;

	is("all sites were forgotten", sites_all(&host) == 0);
}

int
main(void)
{
	static void (*const part[])(void) = { first, second, third, fourth };
	static const char *const file[] = { "bookmarks", "cookies", "history",
	    "tabs", "settings", "sites", "lock", "open" };
	char home[] = "/tmp/bryBrowser.XXXXXX", path[200];
	struct stat st;
	int i, status, wrong = 0;

	if (mkdtemp(home) == NULL || setenv("HOME", home, 1) != 0) {
		perror(home);
		return 1;
	}
	unsetenv("XDG_CONFIG_HOME");
	for (i = 0; i < 4; i++) {
		pid_t pid = fork();

		if (pid == 0) {
			if (!keeper_start("", "", 0)) {
				printf("not ok: another one is running\n");
				fflush(stdout);
				_exit(1);
			}
			recall_load();
			part[i]();
			recall_save(true);
			fflush(stdout);
			_exit(bad > 0);
		}
		if (waitpid(pid, &status, 0) != pid || status != 0)
			wrong++;
	}
	snprintf(path, sizeof(path), "%s/.config/bryBrowser/cookies", home);
	if (stat(path, &st) != 0 || (st.st_mode & 077) != 0) {
		printf("not ok: others can read the cookies\n");
		wrong++;
	}
	usleep(200000);			/* the last helper ends */
	for (i = 0; i < COUNT(file); i++) {
		snprintf(path, sizeof(path), "%s/.config/bryBrowser/%s", home,
		    file[i]);
		unlink(path);
	}
	snprintf(path, sizeof(path), "%s/.config/bryBrowser", home);
	if (rmdir(path) != 0) {		/* what sites kept has to be gone */
		printf("not ok: something is left in %s\n", path);
		wrong++;
	}
	snprintf(path, sizeof(path), "%s/.config", home);
	rmdir(path);
	rmdir(home);
	if (wrong == 0)
		printf("what's remembered is fine\n");
	return wrong > 0;
}
