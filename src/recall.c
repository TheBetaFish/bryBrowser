/* SPDX-License-Identifier: 0BSD */
#include "recall.h"
#include "cookies.h"
#include "crypto.h"
#include "keeper.h"
#include "net.h"
#include "vault.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
	MAGIC = 0x62727931,		/* the way that files are written now */
	BEEN_MOST = 10000, KNOWN_MOST = 3000, MARKS_MOST = 5000,
	SITES_MOST = 1000, SITE_MOST = 5 * 1024 * 1024,
	SOON = 2000, LATER = 10000,	/* ms until it's written */
};

struct settings settings;
struct mark *marks;
int nmarks;
struct been *been;
int nbeen;
void (*recall_tabs)(struct buf *b);

/* What has to be written, and when */
static struct { bool changed; int64_t when; } cookies_file, been_file,
    settings_file, sites_file, tabs_file, data_file;

#define CHANGED(f, in) changed(&(f).changed, &(f).when, in)
#define DUE(f) ((f).changed && (now || now_ms() >= (f).when))

static void
changed(bool *is, int64_t *when, int in)
{
	if (!*is)
		*when = now_ms() + in;
	*is = true;
}

static bool
open_file(const char *name, char **all, struct reader *r)
{
	size_t n;

	*all = keeper_read(name, &n);
	if (*all == NULL)
		return false;
	*r = (struct reader){ (uint8_t *)*all, (uint8_t *)*all + n, false };
	if (get_int(r) == MAGIC)
		return true;
	free(*all);
	return false;
}

static void
write_file(const char *name, struct buf *b)
{
	keeper_note(name, b->p, b->n);
	buf_free(b);
}

/* ---- Bookmarks ---- */

int
mark_find(const char *url)
{
	int i;

	for (i = 0; i < nmarks; i++)
		if (strcmp(marks[i].url, url) == 0)
			return i;
	return -1;
}

static void
mark_add(const char *url, const char *title, size_t n)
{
	marks = xrealloc(marks, sizeof(*marks) * (size_t)(nmarks + 1));
	marks[nmarks].url = xstrdup(url);
	marks[nmarks++].title = xstrndup(title, n);
}

static void
marks_load(void)
{
	size_t len;
	char *all = keeper_read("bookmarks", &len), *p = all;

	while (p != NULL && *p != '\0') {
		size_t n = strcspn(p, "\n"), k = strcspn(p, "\t\n");
		char *url = xstrndup(p, k);

		if (*url != '\0' && mark_find(url) < 0 && nmarks < MARKS_MOST)
			mark_add(url, k < n ? p + k + 1 : url, k < n ? n - k -
			    1 : k);
		free(url);
		p += n + (p[n] == '\n');
	}
	free(all);
}

bool
mark_toggle(const char *url, const char *title)
{
	struct buf b = { 0 };
	const char *s;
	int i = mark_find(url);
	bool ok;

	if (i >= 0) {
		free(marks[i].url);
		free(marks[i].title);
		memmove(&marks[i], &marks[i + 1], sizeof(*marks) *
		    (size_t)(--nmarks - i));
	} else if (nmarks < MARKS_MOST)
		mark_add(url, title, strlen(title));
	buf_add(&b, "", 0);
	for (i = 0; i < nmarks; i++) {
		buf_printf(&b, "%s\t", marks[i].url);
		for (s = marks[i].title; *s != '\0'; s++)
			buf_char(&b, *s == '\n' || *s == '\t' ? ' ' : *s);
		buf_char(&b, '\n');
	}
	ok = keeper_write("bookmarks", b.p, b.n);
	buf_free(&b);
	return ok;
}

/* ---- Where the user was ---- */

static void
been_free(struct been *b)
{
	free(b->url);
	free(b->title);
	free(b->from);
}

void
been_remove(int i)
{
	been_free(&been[i]);
	memmove(&been[i], &been[i + 1], sizeof(*been) * (size_t)(--nbeen - i));
	CHANGED(been_file, SOON);
}

static void
been_put(const char *url, const char *title, const char *from, int64_t when)
{
	if (nbeen % 256 == 0)
		been = xrealloc(been, sizeof(*been) * (size_t)(nbeen + 256));
	been[nbeen++] = (struct been){ xstrdup(url), xstrdup(title),
	    xstrdup(from), when };
}

void
been_add(const char *url, const char *title, const char *from)
{
	int i;

	if (strlen(url) > 4000)
		return;
	for (i = 0; i < nbeen; i++)
		if (strcmp(been[i].url, url) == 0) {
			been_remove(i);
			break;
		}
	if (nbeen == BEEN_MOST)
		been_remove(0);
	been_put(url, title, from, (int64_t)time(NULL));
	CHANGED(been_file, LATER);
}

void
been_title(const char *url, const char *title)
{
	int i;

	for (i = nbeen - 1; i >= 0; i--)
		if (strcmp(been[i].url, url) == 0) {
			if (strcmp(been[i].title, title) != 0) {
				free(been[i].title);
				been[i].title = xstrdup(title);
				CHANGED(been_file, LATER);
			}
			return;
		}
}

void
been_forget(void)
{
	while (nbeen > 0)
		been_free(&been[--nbeen]);
	CHANGED(been_file, 0);
}

void
been_known(const char *page, struct buf *b)
{
	struct url u, v;
	int i, n = 0;

	if (!url_split(page, &u) || u.host[0] == '\0')
		return;
	for (i = nbeen - 1; i >= 0 && n < KNOWN_MOST; i--)
		if (strcmp(been[i].from, site_of(u.host)) == 0 || (url_split(
		    been[i].url, &v) && strcmp(site_of(v.host), site_of(
		    u.host)) == 0)) {
			put_text(b, been[i].url);
			n++;
		}
}

static void
been_load(void)
{
	struct reader r;
	char *all;

	if (!open_file("history", &all, &r))
		return;
	while (r.p < r.end) {
		const char *url = get_line(&r), *title = get_line(&r),
		    *from = get_line(&r);
		int64_t when = get_int(&r);

		if (r.bad || nbeen == BEEN_MOST)
			break;
		been_put(url, title, from, when);
	}
	free(all);
}

static void
been_save(void)
{
	struct buf b = { 0 };
	int i;

	put_int(&b, MAGIC);
	for (i = 0; i < nbeen; i++) {
		put_text(&b, been[i].url);
		put_text(&b, been[i].title);
		put_text(&b, been[i].from);
		put_int(&b, been[i].when);
	}
	write_file("history", &b);
}

/* ---- What sites keep ----
 * Each origin has a file of its own, which is read when a page needs it. Its
 * name is a hash, as addresses don't make good names. */

static struct site {
	char *origin;
	int64_t used;
	struct kept *all;
	size_t size;
	bool there, changed;		/* it was read; it's different */
} *site;
static int nsites;

static void
site_name(const char *origin, char name[40])
{
	uint8_t sum[64];
	int i;

	hash_of(32, origin, strlen(origin), sum);
	strcpy(name, "site-");
	for (i = 0; i < 16; i++)
		snprintf(name + 5 + 2 * i, 3, "%02x", sum[i]);
}

static void
site_clear(struct site *s)
{
	struct kept *k;

	while ((k = s->all) != NULL) {
		s->all = k->next;
		free(k->key);
		free(k->value);
		free(k);
	}
	s->size = 0;
}

static void
site_drop(int i)
{
	char name[40];

	site_name(site[i].origin, name);
	keeper_remove(name);
	site_clear(&site[i]);
	free(site[i].origin);
	memmove(&site[i], &site[i + 1], sizeof(*site) * (size_t)(--nsites -
	    i));
	CHANGED(sites_file, SOON);
}

static struct site *
site_find(const char *origin, bool make)
{
	struct site *s;
	int i, old = 0;

	for (i = 0; i < nsites; i++)
		if (strcmp(site[i].origin, origin) == 0)
			break;
	if (i == nsites) {
		if (!make)
			return NULL;
		if (nsites == SITES_MOST) {
			for (i = 0; i < nsites; i++)
				if (site[i].used < site[old].used)
					old = i;
			site_drop(old);
		}
		site = xrealloc(site, sizeof(*site) * (size_t)(nsites + 1));
		i = nsites++;
		site[i] = (struct site){ .origin = xstrdup(origin), .there =
		    true };
		CHANGED(sites_file, SOON);
	}
	s = &site[i];
	s->used = (int64_t)time(NULL);
	if (!s->there) {
		struct kept **at = &s->all;
		struct reader r;
		char name[40], *all;

		s->there = true;
		site_name(origin, name);
		if (!open_file(name, &all, &r))
			return s;
		if (strcmp(get_line(&r), origin) == 0)
			while (r.p < r.end) {
				const char *key = get_line(&r), *value =
				    get_line(&r);

				if (r.bad)
					break;
				*at = xcalloc(1, sizeof(**at));
				(*at)->key = xstrdup(key);
				(*at)->value = xstrdup(value);
				s->size += strlen(key) + strlen(value);
				at = &(*at)->next;
			}
		free(all);
	}
	return s;
}

const struct kept *
site_kept(const char *origin)
{
	struct site *s = site_find(origin, false);

	return s != NULL ? s->all : NULL;
}

bool
site_keep(const char *origin, const char *key, const char *value)
{
	struct site *s = site_find(origin, value != NULL);
	struct kept **at, *k;

	if (s == NULL)
		return true;
	if (key == NULL)
		site_clear(s);
	else {
		for (at = &s->all; (k = *at) != NULL && strcmp(k->key, key) !=
		    0; at = &k->next)
			;
		if (value != NULL && s->size + strlen(key) + strlen(value) >
		    SITE_MOST + (k != NULL ? strlen(key) + strlen(k->value) :
		    0))
			return false;
		if (k != NULL)
			s->size -= strlen(key) + strlen(k->value);
		if (value == NULL && k != NULL) {
			*at = k->next;
			free(k->key);
			free(k->value);
			free(k);
		} else if (value != NULL) {
			if (k == NULL) {
				k = *at = xcalloc(1, sizeof(*k));
				k->key = xstrdup(key);
			}
			free(k->value);
			k->value = xstrdup(value);
			s->size += strlen(key) + strlen(value);
		}
	}
	s->changed = true;
	CHANGED(data_file, SOON);
	return true;
}

static void
sites_load(void)
{
	struct reader r;
	char *all;

	if (!open_file("sites", &all, &r))
		return;
	while (r.p < r.end && nsites < SITES_MOST) {
		const char *origin = get_line(&r);
		int64_t used = get_int(&r);

		if (r.bad)
			break;
		site = xrealloc(site, sizeof(*site) * (size_t)(nsites + 1));
		site[nsites++] = (struct site){ .origin = xstrdup(origin),
		    .used = used };
	}
	free(all);
}

static void
sites_save(void)
{
	struct buf b = { 0 };
	int i;

	put_int(&b, MAGIC);
	for (i = 0; i < nsites; i++) {
		put_text(&b, site[i].origin);
		put_int(&b, site[i].used);
	}
	write_file("sites", &b);
}

static void
data_save(void)
{
	const struct kept *k;
	char name[40];
	int i;

	for (i = 0; i < nsites; i++) {
		struct buf b = { 0 };

		if (!site[i].changed)
			continue;
		site[i].changed = false;
		if (site[i].all == NULL) {
			site_drop(i--);
			continue;
		}
		put_int(&b, MAGIC);
		put_text(&b, site[i].origin);
		for (k = site[i].all; k != NULL; k = k->next) {
			put_text(&b, k->key);
			put_text(&b, k->value);
		}
		site_name(site[i].origin, name);
		write_file(name, &b);
	}
}

struct hosts { char **p; int n; };

static void
host_in(const char *host, void *with)
{
	struct hosts *h = with;
	const char *name = site_of(host);
	int lo = 0, hi = h->n;

	while (lo < hi) {
		int i = (lo + hi) / 2, c = strcmp(h->p[i], name);

		if (c == 0)
			return;
		if (c < 0)
			lo = i + 1;
		else
			hi = i;
	}
	h->p = xrealloc(h->p, sizeof(*h->p) * (size_t)(h->n + 1));
	memmove(&h->p[lo + 1], &h->p[lo], sizeof(*h->p) * (size_t)(h->n++ -
	    lo));
	h->p[lo] = xstrdup(name);
}

int
sites_all(char ***hosts)
{
	struct hosts h = { 0 };
	struct url u;
	int i;

	cookies_hosts(host_in, &h);
	for (i = 0; i < nsites; i++)
		if (url_split(site[i].origin, &u))
			host_in(u.host, &h);
	vault_hosts(host_in, &h);
	*hosts = h.p;
	return h.n;
}

/* ---- Compatibility mode ---- */

static pthread_mutex_t compat_lock = PTHREAD_MUTEX_INITIALIZER;
static char *compat;			/* "\nsite\nsite\n", or NULL */

static bool
compat_has(const char *site)
{
	char *line = xprintf("\n%s\n", site);
	bool has;

	pthread_mutex_lock(&compat_lock);
	has = compat != NULL && strstr(compat, line) != NULL;
	pthread_mutex_unlock(&compat_lock);
	free(line);
	return has;
}

/* With NULL, no site has it any more. */
static void
compat_set(const char *site, bool on)
{
	char *line = site != NULL ? xprintf("\n%s\n", site) : NULL, *p, *all;

	pthread_mutex_lock(&compat_lock);
	if (site == NULL) {
		free(compat);
		compat = NULL;
	} else if (on) {
		all = xprintf("%s%s", compat != NULL ? compat : "", compat !=
		    NULL ? line + 1 : line);
		free(compat);
		compat = all;
	} else if (compat != NULL && (p = strstr(compat, line)) != NULL)
		memmove(p + 1, p + strlen(line), strlen(p + strlen(line)) + 1);
	pthread_mutex_unlock(&compat_lock);
	free(line);
}

bool
compat_for(const char *url)
{
	struct url u;

	return url != NULL && url_split(url, &u) && u.host[0] != '\0' &&
	    compat_has(site_of(u.host));
}

void
compat_toggle(const char *url)
{
	struct url u;

	if (!url_split(url, &u) || u.host[0] == '\0')
		return;
	compat_set(site_of(u.host), !compat_for(url));
	CHANGED(settings_file, 0);
}

void
sites_forget(const char *host)
{
	struct url u;
	int i;

	if (host == NULL || compat_has(site_of(host))) {
		compat_set(host != NULL ? site_of(host) : NULL, false);
		CHANGED(settings_file, 0);
	}
	cookies_forget(host);
	vault_forget(host);
	net_forget(host);
	for (i = 0; i < nsites; i++)
		if (host == NULL || (url_split(site[i].origin, &u) && strcmp(
		    site_of(u.host), site_of(host)) == 0))
			site_drop(i--);
}

/* ---- All of it ---- */

void
settings_changed(void)
{
	CHANGED(settings_file, 0);
	CHANGED(cookies_file, SOON);	/* more or fewer of them stay */
}

static void
settings_load(void)
{
	size_t n;
	char *all = keeper_read("settings", &n), *p, *site;

	if (all != NULL) {
		settings.no_scripts = strstr(all, "scripts off\n") != NULL;
		settings.fresh = strstr(all, "tabs new\n") != NULL;
		for (p = all; (p = strstr(p, "firefox ")) != NULL;) {
			p += 8;
			site = xstrndup(p, strcspn(p, "\n"));
			if (*site != '\0' && !compat_has(site))
				compat_set(site, true);
			free(site);
		}
	}
	free(all);
}

static void
settings_save(void)
{
	struct buf b = { 0 };
	const char *p;

	buf_printf(&b, "scripts %s\ntabs %s\n", settings.no_scripts ? "off" :
	    "on", settings.fresh ? "new" : "last");
	pthread_mutex_lock(&compat_lock);
	for (p = compat != NULL ? compat + 1 : ""; *p != '\0'; p += strcspn(p,
	    "\n") + 1)
		buf_printf(&b, "firefox %.*s\n", (int)strcspn(p, "\n"), p);
	pthread_mutex_unlock(&compat_lock);
	write_file("settings", &b);
}

void
recall_load(void)
{
	struct reader r;
	char *all;

	settings_load();
	marks_load();
	been_load();
	sites_load();
	vault_load();
	if (open_file("cookies", &all, &r)) {
		cookies_load(&r);
		free(all);
	}
}

void
tabs_changed(void)
{
	CHANGED(tabs_file, SOON);
}

char *
recall_tabs_were(size_t *n)
{
	return keeper_read("tabs", n);
}

int64_t
recall_save(bool now)
{
	static unsigned turn;
	static struct buf tabs;
	int64_t when = 0;
	struct buf b = { 0 };

	if (cookies_turn() != turn) {
		turn = cookies_turn();
		CHANGED(cookies_file, SOON);
	}
	if (DUE(cookies_file)) {
		put_int(&b, MAGIC);
		cookies_save(&b, !settings.fresh);
		write_file("cookies", &b);
		cookies_file.changed = false;
	}
	if (DUE(been_file)) {
		been_save();
		been_file.changed = false;
	}
	if (DUE(settings_file)) {
		settings_save();
		settings_file.changed = false;
	}
	if (DUE(data_file)) {
		data_save();
		data_file.changed = false;
	}
	if (DUE(sites_file)) {
		sites_save();
		sites_file.changed = false;
	}
	if (DUE(tabs_file)) {
		if (recall_tabs != NULL)
			recall_tabs(&b);
		if (b.n != tabs.n || (b.n > 0 && memcmp(b.p, tabs.p, b.n) !=
		    0)) {
			keeper_note("tabs", b.p, b.n);
			buf_free(&tabs);
			tabs = b;
		} else
			buf_free(&b);
		tabs_file.changed = false;
	}
#define SOONER(f) if ((f).changed && (when == 0 || (f).when < when)) \
	when = (f).when
	SOONER(cookies_file);
	SOONER(been_file);
	SOONER(settings_file);
	SOONER(data_file);
	SOONER(sites_file);
	SOONER(tabs_file);
	return when;
}
