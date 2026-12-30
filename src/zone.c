/* SPDX-License-Identifier: 0BSD */
/* Time zones, from the system's files. Those are described in RFC 9636: a list
 * of when the clock was changed, and a rule for all the years after that. */
#include "zone.h"
#include "base.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { FILE_MOST = 256 * 1024, NAME_MOST = 64, KINDS_MOST = 256 };

struct kind {
	int off;
	bool summer;
	char abbr[12];
};

/* When the clock is changed each year: M3.2.0/2 is 2:00 on the second Sunday of
 * March. */
struct change {
	char how;		/* 'M', 'J' for days without February 29, 'n' */
	int month, week, day;
	int at;			/* seconds of that day */
};

struct zone {
	struct zone *next;
	char name[NAME_MOST];
	bool there;
	int64_t *when;
	uint8_t *what;
	int n;
	struct kind *kind;
	int nkind;
	bool rule, twice;	/* what follows; with summer time */
	struct kind normal, summer;
	struct change start, end;
};

char *(*zone_read)(const char *name, size_t *n) = zone_file;
static struct zone *zones;

/* It becomes a part of a path. */
static bool
fine_name(const char *s)
{
	size_t i;

	for (i = 0; s[i] != '\0'; i++)
		if (!is_alpha(s[i]) && !is_digit(s[i]) && s[i] != '_' && s[i]
		    != '+' && s[i] != '-' && (s[i] != '/' || i == 0 || s[i - 1]
		    == '/'))
			return false;
	return i > 0 && i < NAME_MOST && is_alpha(s[0]) && s[i - 1] != '/';
}

char *
zone_file(const char *name, size_t *n)
{
	char path[NAME_MOST + 40];
	char *p;
	FILE *f;

	if (!fine_name(name))
		return NULL;
	snprintf(path, sizeof(path), "/usr/share/zoneinfo/%s", name);
	f = fopen(path, "rb");
	if (f == NULL)
		return NULL;
	p = xmalloc(FILE_MOST);
	*n = fread(p, 1, FILE_MOST, f);
	fclose(f);
	if (*n < 44 || *n == FILE_MOST || memcmp(p, "TZif", 4) != 0) {
		free(p);
		return NULL;
	}
	return p;
}

static int64_t
big(const uint8_t *p, int n)
{
	uint64_t v = (p[0] & 0x80) != 0 ? ~0ULL : 0;

	while (n-- > 0)
		v = v << 8 | *p++;
	return (int64_t)v;
}

/* ---- The rule at the end: CET-1CEST,M3.5.0,M10.5.0/3 ---- */

static bool
rule_name(const char **s, char out[12])
{
	const char *p = *s, *end;
	size_t n;

	if (*p == '<') {
		end = strchr(++p, '>');
		if (end == NULL)
			return false;
		*s = end + 1;
	} else {
		for (end = p; is_alpha(*end); end++)
			;
		*s = end;
	}
	n = (size_t)(end - p);
	if (n < 3 || n > 11)
		return false;
	memcpy(out, p, n);
	out[n] = '\0';
	return true;
}

static bool
rule_num(const char **s, int most, int *out)
{
	int v = 0;

	if (!is_digit(**s))
		return false;
	while (is_digit(**s) && v <= most)
		v = v * 10 + *(*s)++ - '0';
	*out = v;
	return v <= most;
}

static bool
rule_time(const char **s, int *out)
{
	int sign = 1, v[3] = { 0 }, i;

	if (**s == '+' || **s == '-')
		sign = *(*s)++ == '-' ? -1 : 1;
	for (i = 0; i < 3; i++) {
		if (!rule_num(s, i == 0 ? 167 : 59, &v[i]))
			return false;
		if (i == 2 || **s != ':')
			break;
		(*s)++;
	}
	*out = sign * (v[0] * 3600 + v[1] * 60 + v[2]);
	return true;
}

static bool
rule_change(const char **s, struct change *c)
{
	if (*(*s)++ != ',')
		return false;
	c->how = **s == 'M' || **s == 'J' ? *(*s)++ : 'n';
	c->at = 2 * 3600;
	if (c->how == 'M') {
		if (!rule_num(s, 12, &c->month) || c->month < 1 || *(*s)++ !=
		    '.' || !rule_num(s, 5, &c->week) || c->week < 1 || *(*s)++
		    != '.' || !rule_num(s, 6, &c->day))
			return false;
	} else if (!rule_num(s, 365, &c->day))
		return false;
	if (**s != '/')
		return true;
	(*s)++;
	return rule_time(s, &c->at);
}

static bool
rule_all(struct zone *z, const char *s)
{
	if (!rule_name(&s, z->normal.abbr) || !rule_time(&s, &z->normal.off))
		return false;
	z->normal.off = -z->normal.off;
	if (*s == '\0')
		return true;
	z->twice = z->summer.summer = true;
	if (!rule_name(&s, z->summer.abbr))
		return false;
	if (*s != ',') {
		if (!rule_time(&s, &z->summer.off))
			return false;
		z->summer.off = -z->summer.off;
	} else
		z->summer.off = z->normal.off + 3600;
	return rule_change(&s, &z->start) && rule_change(&s, &z->end) && *s ==
	    '\0';
}

static bool
leap(int64_t y)
{
	return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0);
}

/* The day when this year starts, since 1970 */
static int64_t
year_day(int64_t y)
{
	y--;
	return y * 365 + y / 4 - y / 100 + y / 400 - 719162;
}

/* When that is in this year, as the clock shows it */
static int64_t
change_at(const struct change *c, int64_t y)
{
	static const int before[] = { 0, 31, 59, 90, 120, 151, 181, 212, 243,
	    273, 304, 334, 365 };
	int64_t day = year_day(y);

	if (c->how == 'M') {
		int first, len = before[c->month] - before[c->month - 1] +
		    (c->month == 2 && leap(y)), in;

		day += before[c->month - 1] + (c->month > 2 && leap(y));
		/* January 1, 1970 was a Thursday. */
		first = (int)(((day + 4) % 7 + 7) % 7);
		in = (c->day - first + 7) % 7 + (c->week - 1) * 7;
		if (in >= len)
			in -= 7;
		day += in;
	} else if (c->how == 'J')
		day += c->day - 1 + (c->day >= 60 && leap(y));
	else
		day += c->day;
	return day * 86400 + c->at;
}

static const struct kind *
rule_for(const struct zone *z, int64_t t)
{
	int64_t day, y, from, to;
	bool in;

	if (!z->twice)
		return &z->normal;
	day = (t + z->normal.off) / 86400;
	y = 1970 + (day < 0 ? day / 365 - 2 : day / 366);
	while (year_day(y + 1) <= day)
		y++;
	from = change_at(&z->start, y) - z->normal.off;
	to = change_at(&z->end, y) - z->summer.off;
	in = from < to ? t >= from && t < to : t >= from || t < to;
	return in ? &z->summer : &z->normal;
}

/* ---- Reading ---- */

static bool
read_file(struct zone *z, const uint8_t *p, size_t n)
{
	const uint8_t *end = p + n;
	uint32_t c[6];			/* ut, std, leaps, times, kinds, text */
	int size = 4, i, pass;
	size_t all;

	for (pass = 0;; pass++) {
		bool more;

		if (end - p < 44 || memcmp(p, "TZif", 4) != 0)
			return false;
		more = p[4] >= '2';
		for (i = 0; i < 6; i++) {
			c[i] = (uint32_t)big(p + 20 + i * 4, 4);
			if (c[i] > FILE_MOST)
				return false;
		}
		p += 44;
		all = c[3] * (size_t)(size + 1) + c[4] * 6 + c[5] + c[2] *
		    (size_t)(size + 4) + c[1] + c[0];
		if ((size_t)(end - p) < all)
			return false;
		if (!more || pass == 1)
			break;
		p += all;		/* the same again, for longer times */
		size = 8;
	}
	if (c[4] == 0 || c[4] > KINDS_MOST)
		return false;
	z->n = (int)c[3];
	z->nkind = (int)c[4];
	z->when = xcalloc(c[3] + 1, sizeof(*z->when));
	z->what = xcalloc(c[3] + 1, 1);
	z->kind = xcalloc(c[4], sizeof(*z->kind));
	for (i = 0; i < z->n; i++)
		z->when[i] = big(p + i * size, size);
	p += (size_t)z->n * (size_t)size;
	for (i = 0; i < z->n; i++)
		if ((z->what[i] = p[i]) >= z->nkind)
			return false;
	p += z->n;
	for (i = 0; i < z->nkind; i++) {
		const uint8_t *k = p + i * 6, *text = p + z->nkind * 6;
		size_t at = k[5], len = 0;

		z->kind[i].off = (int)big(k, 4);
		z->kind[i].summer = k[4] != 0;
		while (at + len < c[5] && text[at + len] != '\0' && len < 11)
			len++;
		if (at < c[5])
			memcpy(z->kind[i].abbr, text + at, len);
		if (abs(z->kind[i].off) > 26 * 3600)
			return false;
	}
	p += all - c[3] * (size_t)(size + 1);
	if (pass == 1 && p < end && *p == '\n') {
		const uint8_t *stop;
		char rule[100];

		p++;
		stop = memchr(p, '\n', (size_t)(end - p));
		if (stop != NULL && stop > p && stop - p < 100) {
			memcpy(rule, p, (size_t)(stop - p));
			rule[stop - p] = '\0';
			z->rule = rule_all(z, rule);
		}
	}
	return true;
}

/* +05:30, +0530 or +05 */
static bool
read_fixed(struct zone *z, const char *s)
{
	int v[4], n = 0, off;
	const char *p;

	if (*s != '+' && *s != '-')
		return false;
	for (p = s + 1; *p != '\0'; p++)
		if (is_digit(*p) && n < 4)
			v[n++] = *p - '0';
		else if (*p != ':' || n != 2 || p[1] == '\0')
			return false;
	if (n == 2)
		v[2] = v[3] = 0;
	else if (n != 4)
		return false;
	off = v[0] * 600 + v[1] * 60 + v[2] * 10 + v[3];
	if (off >= 24 * 60 || v[2] > 5)
		return false;
	z->rule = true;
	z->normal.off = (*s == '-' ? -off : off) * 60;
	snprintf(z->name, sizeof(z->name), "%c%02d:%02d", *s, off / 60 % 24,
	    off % 60);
	return true;
}

const struct zone *
zone_get(const char *name)
{
	static const char *const utc[] = { "UTC", "GMT", "UCT", "Zulu",
	    "Etc/UTC", "Etc/GMT", "Etc/UCT", "Etc/Zulu", "Universal",
	    "Etc/Universal", "Greenwich", "Etc/Greenwich", "GMT0", "Etc/GMT0" };
	struct zone *z;
	size_t n;
	char *p;
	int i;

	for (i = 0; i < COUNT(utc); i++)
		if (same(name, utc[i]))
			name = "UTC";
	for (z = zones; z != NULL; z = z->next)
		if (strcmp(z->name, name) == 0)
			return z->there ? z : NULL;
	if (strlen(name) >= NAME_MOST)
		return NULL;
	z = xcalloc(1, sizeof(*z));
	snprintf(z->name, sizeof(z->name), "%s", name);
	if (strcmp(name, "UTC") == 0) {
		strcpy(z->normal.abbr, "UTC");
		z->there = z->rule = true;
	} else if (read_fixed(z, name))
		z->there = true;
	else if (fine_name(name) && (p = zone_read(name, &n)) != NULL) {
		z->there = read_file(z, (const uint8_t *)p, n);
		free(p);
	}
	z->next = zones;
	zones = z;
	return z->there ? z : NULL;
}

const char *
zone_name(const struct zone *z)
{
	return z->name;
}

int
zone_offset(const struct zone *z, int64_t t, const char **abbr)
{
	const struct kind *k = &z->normal;
	int a = 0, b = z->n;

	if (z->n == 0 && !z->rule)
		k = &z->kind[0];
	else if ((z->n == 0 || t >= z->when[z->n - 1]) && z->rule)
		k = rule_for(z, t);
	else {
		while (a < b) {			/* the last one before it */
			int m = (a + b) / 2;

			if (z->when[m] <= t)
				a = m + 1;
			else
				b = m;
		}
		k = &z->kind[a > 0 ? z->what[a - 1] : 0];
	}
	if (abbr != NULL)
		*abbr = k->abbr;
	return k->off;
}
