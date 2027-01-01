/* SPDX-License-Identifier: 0BSD */
/* Is it all still there when the browser starts again, and gone when it was
 * told to forget? It makes a home of its own for that. */
#include "../src/cookies.h"
#include "../src/crypto.h"
#include "../src/keeper.h"
#include "../src/logins.h"
#include "../src/recall.h"
#include "../src/vault.h"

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

/* IndexedDB, as a page would ask for it. The answer's list, with commas; '-' is
 * for what isn't there. */
static struct tab page;

static const char *
ask(const char *jar, int what, int id, int lock, int a, const char *const *list,
    int n)
{
	static char out[200];
	struct buf b = { 0 };
	struct msg *m;
	struct reader r;
	size_t len;
	int i;

	page.jar = page.origin = (char *)(uintptr_t)jar;
	page.live = true;
	put_int(&b, what);
	put_int(&b, id);
	put_int(&b, lock);
	put_int(&b, a);
	put_int(&b, 9);
	put_int(&b, what == KEEP_PUT ? n / 2 : n);
	for (i = 0; i < n; i++) {
		if (what == KEEP_PUT && i % 2 == 1)
			put_int(&b, list[i] != NULL);
		if (list[i] != NULL)
			put_bytes(&b, list[i], strlen(list[i]));
	}
	r = (struct reader){ (uint8_t *)b.p, (uint8_t *)b.p + b.n, false };
	vault_hear(&page, &r);
	buf_free(&b);
	*out = '\0';
	/* What was said to the page is still in there. */
	b = page.to.out;
	page.to.in = b;
	memset(&page.to.out, 0, sizeof(page.to.out));
	while ((m = wire_next(&page.to)) != NULL) {
		get_int(&m->r);
		get_int(&m->r);
		get_int(&m->r);
		for (i = (int)get_int(&m->r); i > 0 && strlen(out) < 100; i--) {
			const char *p = "-";

			len = 1;
			if (get_int(&m->r) != 0)
				p = get_bytes(&m->r, &len);
			snprintf(out + strlen(out), 90, "%.*s,", (int)len, p);
		}
		free(m);
	}
	buf_free(&page.to.in);
	page.to.taken = 0;
	return out;
}
#define ASK(jar, what, id, lock, a, ...) ask(jar, what, id, lock, a, \
	(const char *const[]){ __VA_ARGS__ }, COUNT(((const char *const[]){ \
	__VA_ARGS__ })))

static const char *
in_vault(const char *jar)
{
	static char all[200];

	ASK(jar, KEEP_LOCK, 90, 0, 0, "x");
	snprintf(all, sizeof(all), "%s", ASK(jar, KEEP_GET, 91, 90, 0, "a",
	    "z"));
	ASK(jar, KEEP_END, 92, 90, 1, "");
	return all;
}

/* Can this be read in the file? */
static bool
in_file(const char *what)
{
	size_t n;
	char *all = keeper_read("passwords", &n);
	bool is = all != NULL && memmem(all, n, what, strlen(what)) != NULL;

	free(all);
	return is;
}

static bool
login_is(const char *origin, const char *name, const char *word)
{
	int i = login_find(origin, name);

	return i >= 0 && strcmp(logins[i].word, word) == 0;
}

static bool
for_page(const char *url, const char *want)
{
	char *origin = login_origin(url);
	bool same = want == NULL ? origin == NULL : origin != NULL && strcmp(
	    origin, want) == 0;

	free(origin);
	return same;
}

static void
first(void)
{
	static uint8_t icon[ICON * ICON * 4];
	/* A known answer: "password" and "salt", 4096 times */
	static const uint8_t known[] = { 0xc5, 0xe4, 0x78, 0xd5, 0x92, 0x88,
	    0xc8, 0x41, 0xaa, 0x53, 0x0d, 0xb6, 0x84, 0x5c, 0x4c, 0x8d };
	const char *a = "https://a.test";
	uint8_t key[32];

	key_from_word("password", (const uint8_t *)"salt", 4, 4096, key);
	is("PBKDF2", memcmp(key, known, sizeof(known)) == 0);
	is("no passwords at first", nlogins == 0 && !logins_guarded());
	is("passwords", login_keep(a, "bob", "hunter2") && login_keep(
	    "https://b.test", "bob", "other") && login_keep(a, "ann",
	    "first") && login_keep(a, "ann", "s\n\xc3\xa4"));
	is("only for its own site", login_next("https://c.test", NULL) < 0 &&
	    login_next("http://a.test", NULL) < 0 && login_next(
	    "https://a.test:8", NULL) < 0);
	is("they're in the file", in_file("hunter2"));
	is("encrypted", logins_guard("open sesame") && !logins_shut());
	is("the file doesn't say", !in_file("hunter2") && !in_file("bob") &&
	    !in_file("a.test") && !in_file("sesame"));
	is("one more", login_keep(a, "eve", "3") && !in_file("eve"));
	is("which pages", for_page("https://a.test/x?y", a) && for_page(
	    "http://a.test/", NULL) && for_page("http://localhost:80/x",
	    "http://localhost") && for_page("about:start", NULL) && for_page(
	    "file:///etc/passwd", NULL) && for_page("http://localhost.a.test/",
	    NULL));
	login_never_set("https://b.test", true);

	ASK(a, KEEP_LOCK, 1, 0, 1, "x");
	ASK(a, KEEP_PUT, 0, 1, 0, "b", "2", "a", "1", "c", "3");
	is("IndexedDB, in order", strcmp(ASK(a, KEEP_GET, 2, 1, KEEP_BACK, "a",
	    "z"), "c,3,b,2,a,1,") == 0);
	ASK(a, KEEP_END, 3, 1, 1, "");
	ASK(a, KEEP_LOCK, 4, 0, 1, "x");
	ASK(a, KEEP_PUT, 0, 4, 0, "b", NULL, "a", "1!", "d", "", "e", "5");
	is("what isn't there", strcmp(ASK(a, KEEP_FETCH, 5, 4, 0, "b", "a"),
	    "-,1!,") == 0);
	ASK(a, KEEP_END, 6, 4, 1, "");
	ASK(a, KEEP_LOCK, 7, 0, 1, "x");
	ASK(a, KEEP_PUT, 0, 7, 0, "a", "no", "f", "no", "f", "never");
	ASK(a, KEEP_CLEAR, 0, 7, 0, "c", "z");
	is("cleared", strcmp(ASK(a, KEEP_GET, 8, 7, 0, "a", "z"), "a,no,") ==
	    0);
	ASK(a, KEEP_END, 9, 7, 0, "");
	is("all is as before", strcmp(in_vault(a), "a,1!,c,3,d,,e,5,") == 0);
	/* This one won't come to its end. */
	ASK(a, KEEP_LOCK, 10, 0, 1, "x");
	ASK(a, KEEP_PUT, 0, 10, 0, "a", "half");
	ASK("https://b.test", KEEP_LOCK, 1, 0, 1, "x");
	ASK("https://b.test", KEEP_PUT, 0, 1, 0, "a", "of b");
	ASK("https://b.test", KEEP_END, 2, 1, 1, "");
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
	memset(icon, 200, sizeof(icon));
	icon[0] = 255;			/* brighter than it can be */
	icon_keep("https://a.test/1", icon);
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

	is("passwords are locked", logins_guarded() && logins_shut() &&
	    nlogins == 0);
	is("so none can be added", !login_keep("https://a.test", "x", "y"));
	is("not with another one", !logins_open("open sesam") && !logins_open(
	    "") && nlogins == 0 && logins_shut());
	is("unlocked", logins_open("open sesame") && nlogins == 4 && login_is(
	    "https://a.test", "bob", "hunter2") && login_is("https://a.test",
	    "ann", "s\n\xc3\xa4") && login_is("https://b.test", "bob",
	    "other") && login_is("https://a.test", "eve", "3"));
	logins_close();
	is("locked again", logins_shut() && nlogins == 0 && logins_open(
	    "open sesame") && nlogins == 4);
	is("no longer encrypted", logins_guard(NULL) && in_file("hunter2"));
	is("where not to ask", login_never("https://b.test") && !login_never(
	    "https://a.test"));
	is("cookies", sent("https://a.test/", "Cookie: in=yes; more=1\r\n"));
	is("cookies stay secure", sent("http://a.test/",
	    "Cookie: more=1\r\n"));
	is("cookies of others", sent("https://c.test/", ""));
	is("localStorage is back", strcmp(kept("https://a.test", "k\n1"),
	    "v\xc3\xa4") == 0 && strcmp(kept("https://a.test", "k2"), "new") ==
	    0);
	is("and only for its own site", *kept("http://a.test", "k2") == '\0' &&
	    *kept("https://b.test", "k2") == '\0');
	is("IndexedDB is back", strcmp(in_vault("https://a.test"),
	    "a,1!,c,3,d,,e,5,") == 0);
	is("each has its own", strcmp(in_vault("https://b.test"), "a,of b,") ==
	    0 && *in_vault("https://c.test") == '\0');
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
	is("the small pictures", icon_for("https://a.test/2") != NULL &&
	    icon_for("https://a.test/2")[0] == 0xc8c8c8c8 && icon_for(
	    "https://b.test/") == NULL);
	sites_forget("a.test");
	been_forget();
}

static void
third(void)
{
	is("passwords without a lock", !logins_guarded() && nlogins == 4);
	is("one less", login_drop(login_find("https://a.test", "bob")) &&
	    nlogins == 3 && !in_file("hunter2") && login_is(
	    "https://a.test", "ann", "s\n\xc3\xa4"));
	logins_forget();
	is("a site was forgotten", sent("https://a.test/", "") && *kept(
	    "https://a.test", "k2") == '\0');
	is("the other one wasn't", sent("https://b.test/",
	    "Cookie: b=2\r\n") && strcmp(kept("https://b.test", "x"), "y") ==
	    0);
	is("so it was in IndexedDB", *in_vault("https://a.test") == '\0' &&
	    strcmp(in_vault("https://b.test"), "a,of b,") == 0);
	is("the history was", nbeen == 0 && icon_for("https://a.test/") ==
	    NULL);
	is("its compatibility mode too", !compat_for("https://a.test/") &&
	    compat_for("https://c.test/"));
	is("bookmarks weren't", nmarks == 1);
	sites_forget(NULL);
}

/* A file that comes, and one that the user doesn't want any more */
static void
downloads(void)
{
	char *name, *other, path[300];
	int fd = keeper_download("../a/x.bin", &name), no;
	struct stat st;

	is("a download has a place", fd >= 0 && write(fd, "abc", 3) == 3);
	no = keeper_download("../a/x.bin", &other);
	is("each has its own", no >= 0 && strcmp(name, other) != 0 &&
	    strchr(name, '/') == NULL);
	close(fd);
	close(no);
	keeper_download_end(name, true);
	keeper_download_end(other, false);
	usleep(200000);
	snprintf(path, sizeof(path), "%s/Downloads/%s", getenv("HOME"), name);
	is("it's there", stat(path, &st) == 0 && st.st_size == 3);
	unlink(path);
	snprintf(path, sizeof(path), "%s/Downloads/%s", getenv("HOME"), other);
	is("and the other isn't", stat(path, &st) != 0);
	snprintf(path, sizeof(path), "%s/Downloads", getenv("HOME"));
	rmdir(path);
}

static void
fourth(void)
{
	char **host;

	downloads();

	is("all sites were forgotten", sites_all(&host) == 0);
	is("no passwords either", nlogins == 0 && !logins_guarded());
}

int
main(void)
{
	static void (*const part[])(void) = { first, second, third, fourth };
	static const char *const file[] = { "bookmarks", "cookies", "history",
	    "icons", "tabs", "settings", "sites", "data", "lock", "open" };
	char home[] = "/tmp/bryBrowser.XXXXXX", path[200];
	struct stat st;
	int i, status, wrong = 0;

	if (mkdtemp(home) == NULL || setenv("HOME", home, 1) != 0) {
		perror(home);
		return 1;
	}
	unsetenv("XDG_CONFIG_HOME");
	tabs.dump = -1;
	for (i = 0; i < 4; i++) {
		pid_t pid = fork();

		if (pid == 0) {
			if (!keeper_start("", "", 0, false)) {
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
	snprintf(path, sizeof(path), "%s/.cache/bryBrowser", home);
	rmdir(path);
	snprintf(path, sizeof(path), "%s/.cache", home);
	rmdir(path);
	rmdir(home);
	if (wrong == 0)
		printf("what's remembered is fine\n");
	return wrong > 0;
}
