/* SPDX-License-Identifier: 0BSD */
/* What scripts find ready: dates */
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "jsint.h"
#include "zone.h"

#define FN(name) static jsv name(js *J, jsv self, int n, jsv *a)
#define DAY 86400000.0

static const char days[7][10] = { "Sunday", "Monday", "Tuesday", "Wednesday",
	"Thursday", "Friday", "Saturday" };
static const char months[12][10] = { "January", "February", "March", "April",
	"May", "June", "July", "August", "September", "October", "November",
	"December" };

/* Year, month, day, hour, minute, second, thousandths, day of the week */
enum { YEAR, MONTH, DATE, HOUR, MINUTE, SECOND, MILLI, WEEKDAY, PARTS };

/* Days since 1970; months can be anything. Years begin in March here, so that
 * the odd day is at the end. */
static double
day_of(double y, double m, double d)
{
	double era, yoe, doy;

	y += floor(m / 12);
	m = m - floor(m / 12) * 12;
	if (m < 2)
		y--;
	era = floor(y / 400);
	yoe = y - era * 400;
	doy = floor((153 * (m + (m > 1 ? -2 : 10)) + 2) / 5);
	return era * 146097 + yoe * 365 + floor(yoe / 4) - floor(yoe / 100) +
	    doy - 719468 + d - 1;
}

static void
split(double t, double p[PARTS])
{
	double day = floor(t / DAY), left = t - day * DAY, era, doe, yoe, doy,
	    mp;

	p[WEEKDAY] = fmod(fmod(day + 4, 7) + 7, 7);
	p[HOUR] = floor(left / 3600000);
	p[MINUTE] = fmod(floor(left / 60000), 60);
	p[SECOND] = fmod(floor(left / 1000), 60);
	p[MILLI] = fmod(left, 1000);
	day += 719468;
	era = floor(day / 146097);
	doe = day - era * 146097;
	yoe = floor((doe - floor(doe / 1460) + floor(doe / 36524) - floor(doe /
	    146096)) / 365);
	doy = doe - (365 * yoe + floor(yoe / 4) - floor(yoe / 100));
	mp = floor((5 * doy + 2) / 153);
	p[DATE] = doy - floor((153 * mp + 2) / 5) + 1;
	p[MONTH] = mp < 10 ? mp + 2 : mp - 10;
	p[YEAR] = yoe + era * 400 + (p[MONTH] < 2);
}

static double
build(const double p[PARTS])
{
	int i;

	for (i = 0; i <= MILLI; i++)
		if (!isfinite(p[i]))
			return NAN;
	if (fabs(p[YEAR]) > 400000 || fabs(p[MONTH]) > 5000000)
		return NAN;
	return day_of(trunc(p[YEAR]), trunc(p[MONTH]), trunc(p[DATE])) * DAY +
	    trunc(p[HOUR]) * 3600000 + trunc(p[MINUTE]) * 60000 +
	    trunc(p[SECOND]) * 1000 + trunc(p[MILLI]);
}

static double
clip(double t)
{
	return fabs(t) <= 8.64e15 ? trunc(t) + 0.0 : NAN;
}

/* How much later the clock on the wall is, in thousandths */
static double
offset(double t, char name[40])
{
	time_t s = (time_t)floor(t / 1000);
	struct tm tm;

	if (name != NULL)
		strcpy(name, "UTC");
	/* Years that the system can't handle: like one that it can */
	if (fabs(t) > 6e13)
		s = (time_t)fmod((double)s, 4e10);
	if (localtime_r(&s, &tm) == NULL)
		return 0;
	if (name != NULL)
		strftime(name, 40, "%Z", &tm);
	return (double)tm.tm_gmtoff * 1000;
}

static double
from_local(double t)
{
	double u;

	if (!isfinite(t))
		return NAN;
	u = t - offset(t, NULL);
	return t - offset(u, NULL);
}

static double
now(void)
{
	struct timeval tv;

	gettimeofday(&tv, NULL);
	return (double)tv.tv_sec * 1000 + (double)(tv.tv_usec / 1000);
}

/* ---- Reading ---- */

/* As in 2022-03-01T10:00:00.000Z */
static bool
read_iso(const char *s, double *out)
{
	static const int lengths[] = { 4, 2, 2, 2, 2, 2 };
	double p[PARTS] = { 1970, 0, 1 }, zone = 0;
	bool local = false, big = false;
	int i, k, sign = 1;

	if (*s == '+' || *s == '-') {
		big = true;
		sign = *s++ == '-' ? -1 : 1;
	}
	for (i = 0; i < 6; i++) {
		double v = 0;
		int len = i == 0 && big ? 6 : lengths[i];

		for (k = 0; k < len; k++) {
			if (!is_digit(*s))
				return false;
			v = v * 10 + *s++ - '0';
		}
		p[i] = v;
		if (i < 2 && *s == '-')
			s++;
		else if (i <= 2 && (*s == 'T' || *s == 't' || (*s == ' ' && i
		    == 2 && is_digit(s[1])))) {
			s++;
			i = 2;
			local = true;
		} else if (i > 2 && *s == ':' && i < 5)
			s++;
		else
			break;
	}
	if (i == 3)
		return false;		/* only an hour */
	if (i == 5 && (*s == '.' || *s == ',')) {
		double part = 100;

		if (!is_digit(*++s))
			return false;
		for (; is_digit(*s); s++, part = floor(part / 10))
			p[MILLI] += (*s - '0') * part;
	}
	p[YEAR] *= sign;
	if (i >= 1)
		p[MONTH]--;
	if (*s == 'Z' || *s == 'z') {
		s++;
		local = false;
	} else if ((*s == '+' || *s == '-') && i > 2) {
		int minus = *s++ == '-' ? -1 : 1;

		if (!is_digit(s[0]) || !is_digit(s[1]))
			return false;
		zone = (s[0] - '0') * 600 + (s[1] - '0') * 60;
		s += 2;
		if (*s == ':')
			s++;
		if (!is_digit(s[0]) || !is_digit(s[1]))
			return false;
		zone = minus * (zone + (s[0] - '0') * 10 + s[1] - '0');
		s += 2;
		local = false;
	}
	if (*s != '\0' || p[MONTH] < 0 || p[MONTH] > 11 || p[DATE] < 1 ||
	    p[DATE] > 31 || p[HOUR] > 24 || p[MINUTE] > 59 || p[SECOND] > 59 ||
	    (p[HOUR] == 24 && (p[MINUTE] > 0 || p[SECOND] > 0 || p[MILLI] >
	    0)))
		return false;
	*out = build(p) - zone * 60000;
	if (local)
		*out = from_local(*out);
	return true;
}

/* Whatever people write: Mar 1, 2022 10:00 PM; 1 March 2022; 3/1/2022 */
static double
read_date(const char *s)
{
	double p[PARTS] = { NAN, NAN, NAN }, zone = NAN, t;
	double loose[3];
	int nloose = 0, i;
	bool pm = false, am = false;

	while (is_space(*s))
		s++;
	if (read_iso(s, &t))
		return clip(t);
	while (*s != '\0') {
		if (*s == '(') {
			int deep = 0;

			do
				deep += (*s == '(') - (*s == ')');
			while (*s != '\0' && (s++, deep > 0));
			continue;
		}
		if (is_alpha(*s)) {
			size_t len = 0;
			bool known = false;

			while (is_alpha(s[len]))
				len++;
			for (i = 0; i < 12 && len >= 3; i++)
				if (same_n(s, 3, (char[]){ months[i][0],
				    months[i][1], months[i][2], '\0' })) {
					p[MONTH] = i;
					known = true;
				}
			for (i = 0; i < 7 && len >= 3; i++)
				known = known || same_n(s, 3, (char[]){
				    days[i][0], days[i][1], days[i][2],
				    '\0' });
			if (same_n(s, len, "am"))
				am = known = true;
			else if (same_n(s, len, "pm"))
				pm = known = true;
			else if (same_n(s, len, "z") || same_n(s, len, "gmt") ||
			    same_n(s, len, "utc") || same_n(s, len, "ut")) {
				zone = zone == zone ? zone : 0;
				known = true;
			} else if (same_n(s, len, "t"))
				known = true;
			else {
				static const struct { const char *name; int
				    h; } zones[] = { { "est", -5 }, { "edt", -4
				    }, { "cst", -6 }, { "cdt", -5 }, { "mst",
				    -7 }, { "mdt", -6 }, { "pst", -8 }, {
				    "pdt", -7 } };

				for (i = 0; i < COUNT(zones); i++)
					if (same_n(s, len, zones[i].name)) {
						zone = zones[i].h * 60;
						known = true;
					}
			}
			if (!known)
				return NAN;
			s += len;
			continue;
		}
		if ((*s == '+' || *s == '-') && is_digit(s[1]) && (zone == zone
		    || p[HOUR] != 0 || nloose >= 2 || p[DATE] == p[DATE])) {
			int minus = *s == '-' ? -1 : 1, len = 0;
			double v = 0;

			if (*s == '-' && zone != zone && p[HOUR] == 0) {
				s++;
				continue;
			}
			for (s++; is_digit(*s) || (*s == ':' && len == 2); s++)
				if (*s != ':') {
					v = v * 10 + *s - '0';
					len++;
				}
			zone = minus * (len <= 2 ? v * 60 : floor(v / 100) * 60
			    + fmod(v, 100));
			continue;
		}
		if (is_digit(*s)) {
			double v = 0;
			int len = 0;

			for (; is_digit(*s); s++, len++)
				v = v * 10 + *s - '0';
			if (*s == ':') {
				p[HOUR] = v;
				for (i = MINUTE; i <= SECOND && *s == ':'; i++)
				{
					if (!is_digit(*++s))
						return NAN;
					for (p[i] = 0; is_digit(*s); s++)
						p[i] = p[i] * 10 + *s - '0';
				}
				if (*s == '.')
					for (s++, i = 100; is_digit(*s);
					    s++, i /= 10)
						p[MILLI] += (*s - '0') * i;
				continue;
			}
			if ((len > 2 || v > 31) && p[YEAR] != p[YEAR] &&
			    nloose != 0) {
				p[YEAR] = len <= 2 ? v + (v < 50 ? 2000 :
				    1900) : v;
				continue;
			}
			if (nloose == 3)
				return NAN;
			loose[nloose++] = v;
			continue;
		}
		if (*s != ' ' && *s != ',' && *s != '/' && *s != '.' && *s !=
		    '-' && !is_space(*s))
			return NAN;
		s++;
	}
	i = 0;
	if (nloose > 0 && loose[0] > 31)		/* 2022/03/01 */
		p[YEAR] = loose[i++];
	if (p[MONTH] != p[MONTH]) {
		if (i >= nloose)
			return NAN;
		p[MONTH] = loose[i++] - 1;
	}
	p[DATE] = i < nloose ? loose[i++] : 1;
	if (p[YEAR] != p[YEAR])
		p[YEAR] = i < nloose ? loose[i] + (loose[i] < 50 ? 2000 :
		    loose[i] < 100 ? 1900 : 0) : 2001;
	if (p[MONTH] > 11 || p[MONTH] < 0 || p[DATE] > 31 || p[DATE] < 1 ||
	    p[HOUR] > 24 || p[MINUTE] > 59 || p[SECOND] > 59)
		return NAN;
	if ((am || pm) && (p[HOUR] < 1 || p[HOUR] > 12))
		return NAN;
	if (pm && p[HOUR] < 12)
		p[HOUR] += 12;
	else if (am && p[HOUR] == 12)
		p[HOUR] = 0;
	t = build(p);
	return clip(zone == zone ? t - zone * 60000 : from_local(t));
}

/* ---- Date ---- */

static double *
time_of(js *J, jsv v)
{
	if (!js_is(v, OBJ_DATE))
		js_type_error(J, "this is not a Date object.");
	return &((struct js_wrap *)js_ptr(v))->t;
}

enum { TO_ALL, TO_DATE, TO_TIME, TO_UTC, TO_ISO, TO_GIVEN };

static jsv
write_date(js *J, double t, int how)
{
	double p[PARTS], off = 0;
	char zone[40], out[200];
	const char *sign;

	if (t != t) {
		if (how == TO_ISO)
			js_fail(J, P_RANGE_ERROR, "Invalid time value");
		return js_text(J, "Invalid Date");
	}
	if (how < TO_UTC)
		off = offset(t, zone);
	split(t + off, p);
	sign = p[YEAR] < 0 ? "-" : "";
	if (how == TO_ISO) {
		if (p[YEAR] < 0 || p[YEAR] > 9999)
			snprintf(out, 40, "%c%06d", p[YEAR] < 0 ? '-' : '+',
			    abs((int)p[YEAR]));
		else
			snprintf(out, 40, "%04d", (int)p[YEAR]);
		snprintf(out + strlen(out), 60, "-%02d-%02dT%02d:%02d:%02d.%03d"
		    "Z", (int)p[MONTH] + 1, (int)p[DATE], (int)p[HOUR],
		    (int)p[MINUTE], (int)p[SECOND], (int)p[MILLI]);
		return js_text(J, out);
	}
	if (how == TO_UTC) {
		snprintf(out, sizeof(out), "%.3s, %02d %.3s %s%04d %02d:%02d:"
		    "%02d GMT", days[(int)p[WEEKDAY]], (int)p[DATE],
		    months[(int)p[MONTH]], sign, abs((int)p[YEAR]),
		    (int)p[HOUR], (int)p[MINUTE], (int)p[SECOND]);
		return js_text(J, out);
	}
	out[0] = '\0';
	if (how != TO_TIME)
		snprintf(out, 60, "%.3s %.3s %02d %s%04d", days[(int)p[
		    WEEKDAY]], months[(int)p[MONTH]], (int)p[DATE], sign,
		    abs((int)p[YEAR]));
	if (how != TO_DATE) {
		int m = (int)fabs(off / 60000);

		snprintf(out + strlen(out), 120, "%s%02d:%02d:%02d GMT%c%02d"
		    "%02d (%s)", how == TO_ALL ? " " : "", (int)p[HOUR],
		    (int)p[MINUTE], (int)p[SECOND], off < 0 ? '-' : '+', m /
		    60, m % 60, zone);
	}
	return js_text(J, out);
}

FN(date_new)
{
	struct js_wrap *w;
	double t;

	(void)self;
	if (J->target == JS_UNDEF)
		return write_date(J, now(), TO_ALL);
	if (n == 0)
		t = now();
	else if (n == 1) {
		jsv v = js_is(a[0], OBJ_DATE) ? js_num(*time_of(J, a[0])) :
		    js_to_prim(J, a[0], "default");

		t = js_is_str(v) ? read_date(js_utf8(J, v, NULL)) :
		    clip(js_to_num(J, v));
	} else {
		double p[PARTS] = { 1970, 0, 1 };
		int i;

		for (i = 0; i < n && i <= MILLI; i++)
			p[i] = js_to_num(J, a[i]);
		if (trunc(p[YEAR]) >= 0 && trunc(p[YEAR]) <= 99)
			p[YEAR] = trunc(p[YEAR]) + 1900;
		t = clip(from_local(build(p)));
	}
	w = js_obj_make(J, OBJ_DATE, sizeof(*w), js_proto_for(J, J->target,
	    P_DATE));
	w->v = JS_UNDEF;
	w->t = t;
	return js_from_obj(w);
}

FN(date_now)
{
	(void)J, (void)self, (void)n, (void)a;
	return js_num(now());
}

FN(date_parse)
{
	(void)self;
	return js_num(read_date(js_utf8(J, js_to_str(J, ARG(0)), NULL)));
}

FN(date_utc)
{
	double p[PARTS] = { NAN, 0, 1 };
	int i;

	(void)self;
	for (i = 0; i < n && i <= MILLI; i++)
		p[i] = js_to_num(J, a[i]);
	if (trunc(p[YEAR]) >= 0 && trunc(p[YEAR]) <= 99)
		p[YEAR] = trunc(p[YEAR]) + 1900;
	return js_num(clip(build(p)));
}

/* magic: the part, and 16 for UTC */
FN(date_get)
{
	double t = *time_of(J, self), p[PARTS];
	int magic = J->callee->magic;

	(void)n, (void)a;
	if (t != t)
		return JS_NAN;
	split(magic & 16 ? t : t + offset(t, NULL), p);
	return js_num(p[magic & 15]);
}

/* From that part on: setHours(h, m, s, ms) */
FN(date_set)
{
	double *at = time_of(J, self), t = *at, p[PARTS], v[4];
	int magic = J->callee->magic, first = magic & 15, i, most = first ==
	    YEAR ? 3 : first < HOUR ? 3 - first : 7 - first;
	bool utc = magic & 16;

	for (i = 0; i < n && i < most; i++)
		v[i] = js_to_num(J, a[i]);
	if (t != t) {
		if (first != YEAR)
			return JS_NAN;
		t = 0;
		split(t, p);
	} else
		split(utc ? t : t + offset(t, NULL), p);
	if (n == 0)
		p[first] = NAN;
	for (i = 0; i < n && i < most; i++)
		p[first + i] = v[i];
	t = build(p);
	*at = clip(utc ? t : from_local(t));
	return js_num(*at);
}

FN(date_value)
{
	(void)n, (void)a;
	return js_num(*time_of(J, self));
}

FN(date_set_time)
{
	double *at = time_of(J, self);

	*at = clip(js_to_num(J, ARG(0)));
	return js_num(*at);
}

FN(date_offset)
{
	double t = *time_of(J, self);

	(void)n, (void)a;
	return js_num(t != t ? t : 0 - offset(t, NULL) / 60000);
}

FN(date_text)
{
	(void)n, (void)a;
	return write_date(J, *time_of(J, self), J->callee->magic);
}

FN(date_json)
{
	jsv o = js_from_obj(js_to_obj(J, self)), t = js_to_prim(J, o,
	    "number");

	(void)n, (void)a;
	if (js_is_num(t) && !isfinite(js_double(t)))
		return JS_NULL;
	return js_invoke(J, o, js_text_key(J, "toISOString"), 0, NULL);
}

FN(date_prim)
{
	const char *hint;

	if (!js_is_obj(self))
		js_type_error(J, "Date.prototype[Symbol.toPrimitive] called "
		    "on non-object");
	hint = js_is_str(ARG(0)) ? js_utf8(J, a[0], NULL) : "";
	if (strcmp(hint, "default") != 0 && strcmp(hint, "string") != 0 &&
	    strcmp(hint, "number") != 0)
		js_type_error(J, "Invalid hint: %s", js_say(J, ARG(0)));
	{
		int i, first = hint[0] == 'n';

		for (i = 0; i < 2; i++) {
			jsv f = js_get(J, self, (i ^ first) ? NAME(valueOf) :
			    NAME(toString)), r;

			if (js_calls(f) && !js_is_obj(r = js_call(J, f, self,
			    0, NULL)))
				return r;
		}
	}
	js_type_error(J, "Cannot convert object to primitive value");
}

/* ---- As people write it ---- */

static const char *
option(js *J, jsv o, const char *name)
{
	jsv v = js_is_obj(o) ? js_get_text(J, o, name) : JS_UNDEF;

	return v == JS_UNDEF ? NULL : js_utf8(J, js_to_str(J, v), NULL);
}

/* How numbers stand in dates: d and M have as many digits as there are, dd and
 * MM have two. Months with names are English everywhere. */
static const struct tongue {
	const char *name;
	const char *all, *day_month, *month_year, *small, *medium;
	const char *glue;		/* between the date and the time */
	const char *half;		/* a.m. and p.m., or NULL for 24 hours */
	bool two;			/* 09:05 and not 9:05 */
	char colon;
} tongues[] = {
	/* What's not here is like the first one. */
	{ "en", "M/d/y", "M/d", "M/y", "M/d/yy", NULL, ", ", "AM\0PM", false,
	    ':' },
	{ "en-GB", "dd/MM/y", "dd/MM", "MM/y", "dd/MM/y", NULL, ", ", NULL,
	    true, ':' },
	{ "en-CA", "y-MM-dd", "MM-dd", "y-MM", "y-MM-dd", NULL, ", ",
	    "a.m.\0p.m.", false, ':' },
	{ "en-AU", "dd/MM/y", "d/M", "MM/y", "d/M/yy", NULL, ", ", "am\0pm",
	    false, ':' },
	{ "en-IN", "d/M/y", "dd/MM", "MM/y", "dd/MM/yy", NULL, ", ", "am\0pm",
	    false, ':' },
	{ "en-NZ", "d/MM/y", "d/M", "MM/y", "dd/MM/y", NULL, ", ", "am\0pm",
	    false, ':' },
	{ "en-IE", "d/M/y", "d/M", "MM/y", "dd/MM/y", NULL, ", ", NULL, true,
	    ':' },
	{ "en-ZA", "y/MM/dd", "MM/dd", "MM/y", "y/MM/dd", NULL, ", ", NULL,
	    true, ':' },
	{ "de", "d.M.y", "d.M.", "M/y", "dd.MM.yy", "dd.MM.y", ", ", NULL,
	    true, ':' },
	{ "fr", "dd/MM/y", "dd/MM", "MM/y", "dd/MM/y", NULL, " ", NULL, true,
	    ':' },
	{ "fr-CA", "y-MM-dd", "MM-dd", "y-MM", "y-MM-dd", NULL, " ", NULL,
	    true, ':' },
	{ "es-MX", "d/M/y", "d/M", "M/y", "dd/MM/yy", NULL, ", ",
	    "a.m.\0p.m.", false, ':' },
	{ "es", "d/M/y", "d/M", "M/y", "d/M/yy", NULL, ", ", NULL, false,
	    ':' },
	{ "it", "dd/MM/y", "dd/MM", "MM/y", "dd/MM/yy", NULL, ", ", NULL,
	    true, ':' },
	{ "pt", "dd/MM/y", "dd/MM", "MM/y", "dd/MM/y", NULL, ", ", NULL,
	    true, ':' },
	{ "nl", "d-M-y", "d-M", "M-y", "dd-MM-y", NULL, ", ", NULL, true,
	    ':' },
	{ "sv", "y-MM-dd", "d/M", "y-MM", "y-MM-dd", NULL, " ", NULL, true,
	    ':' },
	{ "da", "d.M.y", "d.M", "M.y", "dd.MM.y", NULL, ", ", NULL, true,
	    '.' },
	{ "nb", "d.M.y", "d.M.", "M.y", "dd.MM.y", NULL, ", ", NULL, true,
	    ':' },
	{ "no", "d.M.y", "d.M.", "M.y", "dd.MM.y", NULL, ", ", NULL, true,
	    ':' },
	{ "fi", "d.M.y", "d.M.", "M.y", "d.M.y", "d.M.y", " klo ", NULL,
	    false, '.' },
	{ "pl", "d.MM.y", "d.MM", "MM.y", "d.MM.y", NULL, ", ", NULL, true,
	    ':' },
	{ "cs", "d. M. y", "d. M.", "M/y", "dd.MM.yy", "d. M. y", " ", NULL,
	    false, ':' },
	{ "sk", "d. M. y", "d. M.", "M/y", "d. M. y", "d. M. y", " ", NULL,
	    false, ':' },
	{ "hu", "y. MM. dd.", "M. d.", "y. M.", "y. MM. dd.", NULL, " ", NULL,
	    false, ':' },
	{ "ro", "dd.MM.y", "dd.MM", "MM.y", "dd.MM.y", NULL, ", ", NULL,
	    true, ':' },
	{ "tr", "dd.MM.y", "d/M", "MM/y", "d.MM.y", NULL, " ", NULL, true,
	    ':' },
	{ "ru", "dd.MM.y", "dd.MM", "MM.y", "dd.MM.y", NULL, ", ", NULL,
	    true, ':' },
	{ "uk", "dd.MM.y", "dd.MM", "MM.y", "dd.MM.yy", NULL, ", ", NULL,
	    true, ':' },
	{ "ja", "y/M/d", "M/d", "y/M", "y/MM/dd", "y/MM/dd", " ", NULL, false,
	    ':' },
	{ "zh", "y/M/d", "M/d", "y/M", "y/M/d", NULL, " ", NULL, true, ':' },
	{ "ko", "y. M. d.", "M. d.", "y. M.", "yy. M. d.", "y. M. d.", " ",
	    NULL, true, ':' },
	{ "id", "d/M/y", "d/M", "M/y", "dd/MM/yy", NULL, ", ", NULL, true,
	    '.' },
};

/* What clocks are called where most people know it, else it's GMT+2 */
static const struct {
	const char *place, *abbr, *full, *short_any, *any;
} clocks[] = {
	{ "America/", "EST", "Eastern Standard Time", "ET", "Eastern Time" },
	{ "America/", "EDT", "Eastern Daylight Time", "ET", "Eastern Time" },
	{ "America/", "CST", "Central Standard Time", "CT", "Central Time" },
	{ "America/", "CDT", "Central Daylight Time", "CT", "Central Time" },
	{ "America/", "MST", "Mountain Standard Time", "MT", "Mountain Time" },
	{ "America/", "MDT", "Mountain Daylight Time", "MT", "Mountain Time" },
	{ "America/", "PST", "Pacific Standard Time", "PT", "Pacific Time" },
	{ "America/", "PDT", "Pacific Daylight Time", "PT", "Pacific Time" },
	{ "America/", "AKST", "Alaska Standard Time", "AKT", "Alaska Time" },
	{ "America/", "AKDT", "Alaska Daylight Time", "AKT", "Alaska Time" },
	{ "Pacific/", "HST", "Hawaii-Aleutian Standard Time", "HST",
	    "Hawaii-Aleutian Time" },
	{ "Europe/", "GMT", "Greenwich Mean Time", NULL, NULL },
	{ "Europe/", "BST", "British Summer Time", NULL, NULL },
	{ "Europe/", "CET", "Central European Standard Time", NULL,
	    "Central European Time" },
	{ "Europe/", "CEST", "Central European Summer Time", NULL,
	    "Central European Time" },
	{ "Europe/", "EET", "Eastern European Standard Time", NULL,
	    "Eastern European Time" },
	{ "Europe/", "EEST", "Eastern European Summer Time", NULL,
	    "Eastern European Time" },
	{ "Asia/Tokyo", "JST", "Japan Standard Time", NULL, "Japan Time" },
	{ "Asia/Seoul", "KST", "Korean Standard Time", NULL, "Korean Time" },
	{ "Asia/", "IST", "India Standard Time", NULL, "India Standard Time" },
	{ "Australia/", "AEST", "Australian Eastern Standard Time", NULL,
	    "Eastern Australia Time" },
	{ "Australia/", "AEDT", "Australian Eastern Daylight Time", NULL,
	    "Eastern Australia Time" },
};

/* The name of the time zone here: read once, as pages can't open files */
static char here[300];

void
js_date_ready(void)
{
	const char *z = getenv("TZ");
	time_t now = time(NULL);
	struct tm tm;
	ssize_t len;

	tzset();
	localtime_r(&now, &tm);
	if (z != NULL && *z == ':')
		z++;
	if (z != NULL && strchr(z, '/') != NULL && *z != '/') {
		snprintf(here, sizeof(here), "%s", z);
		return;
	}
	len = readlink("/etc/localtime", here, sizeof(here) - 1);
	here[len > 0 ? len : 0] = '\0';
	if ((z = strstr(here, "zoneinfo/")) != NULL)
		memmove(here, z + 9, strlen(z + 9) + 1);
	else {
		/* FreeBSD copies the file, and writes down its name. */
		FILE *f = fopen("/var/db/zoneinfo", "r");

		if (f == NULL || fgets(here, sizeof(here), f) == NULL)
			here[0] = '\0';
		if (f != NULL)
			fclose(f);
		here[strcspn(here, "\r\n")] = '\0';
	}
	if (here[0] == '\0' || strncmp(here, "Etc/", 4) == 0)
		strcpy(here, "UTC");
}

/* A date as text; in parts if there's a list */
struct out {
	js *J;
	struct buf all, plain;
	struct js_arr *list;
};

static void
out_part(struct out *o, const char *type, const char *text)
{
	struct js_obj *p;

	if (*text == '\0')
		return;
	buf_str(&o->all, text);
	if (o->list == NULL)
		return;
	p = js_obj_new(o->J, P_OBJECT);
	js_push(o->J, o->list, js_from_obj(p));
	js_put_text(o->J, js_from_obj(p), "type", js_text(o->J, type));
	js_put_text(o->J, js_from_obj(p), "value", js_text(o->J, text));
}

/* What's between them comes as one, however many pieces it had. */
static void
out_plain(struct out *o, const char *text)
{
	buf_str(&o->plain, text);
}

static void
out(struct out *o, const char *type, const char *text)
{
	if (o->plain.n > 0) {
		out_part(o, "literal", o->plain.p);
		o->plain.n = 0;
	}
	if (type != NULL)
		out_part(o, type, text);
}

static void
out_num(struct out *o, const char *type, int v, bool two)
{
	char s[20];

	snprintf(s, sizeof(s), two ? "%02d" : "%d", two && strcmp(type, "year")
	    == 0 ? abs(v) % 100 : v);
	out(o, type, s);
}

static const struct tongue *
tongue_for(const char *lang)
{
	const struct tongue *best = &tongues[0];
	size_t len = 0;
	int i;

	for (i = 0; i < COUNT(tongues); i++) {
		size_t n = strlen(tongues[i].name);

		if (n > len && same_n(lang, n, tongues[i].name) && (lang[n] ==
		    '\0' || lang[n] == '-')) {
			best = &tongues[i];
			len = n;
		}
	}
	return best;
}

static void
zone_text(char s[80], const struct zone *z, const char *place, double off,
    const char *abbr, const char *how, const char *lang)
{
	bool is_long = starts(how, "long"), any = strstr(how, "Generic") !=
	    NULL;
	int m = (int)fabs(off / 60000), i;

	(void)z;
	if (strcmp(place, "UTC") == 0 && !any && strstr(how, "Offset") ==
	    NULL) {
		strcpy(s, is_long ? "Coordinated Universal Time" : "UTC");
		return;
	}
	for (i = 0; i < COUNT(clocks) && strstr(how, "Offset") == NULL; i++) {
		const char *t;
		bool eu = starts(clocks[i].place, "Europe");

		if (strcmp(clocks[i].abbr, abbr) != 0 || !starts(place,
		    clocks[i].place))
			continue;
		t = any ? is_long ? clocks[i].any : clocks[i].short_any :
		    is_long ? clocks[i].full : clocks[i].abbr;
		/* The short ones are only known at home. */
		if (!is_long && (eu ? !starts(lang, "en-GB") : clocks[i].
		    short_any == NULL || !starts(lang, "en") || starts(lang,
		    "en-GB")))
			t = NULL;
		if (t != NULL) {
			strcpy(s, t);
			return;
		}
	}
	strcpy(s, "GMT");
	if (m == 0)
		return;
	if (is_long)
		snprintf(s, 80, "GMT%c%02d:%02d", off < 0 ? '-' : '+', m / 60,
		    m % 60);
	else if (m % 60 != 0)
		snprintf(s, 80, "GMT%c%d:%02d", off < 0 ? '-' : '+', m / 60,
		    m % 60);
	else
		snprintf(s, 80, "GMT%c%d", off < 0 ? '-' : '+', m / 60);
}

/* The first language that's asked for */
static const char *
language(js *J, jsv v)
{
	if (js_is_obj(v)) {
		jsv first = js_get_text(J, v, "0");

		if (first == JS_UNDEF)
			first = js_get_text(J, v, "baseName");
		v = first;
	}
	return js_is_str(v) ? js_utf8(J, v, NULL) : "en-US";
}

/* TO_GIVEN: only what the options say */
static void
when_text(struct out *o, double t, jsv lang_v, jsv opt, int how)
{
	js *J = o->J;
	const char *lang = language(J, lang_v), *weekday, *era, *year, *month,
	    *day, *hour, *minute, *second, *part, *place, *zone_how, *dates,
	    *times, *h12, *cycle, *abbr, *form = NULL, *s;
	const struct tongue *l = tongue_for(lang);
	const struct zone *z = NULL;
	bool any_date, any_time, words, us, twelve = l->half != NULL, has_h;
	double p[PARTS], off;
	char local[40], text[80];
	int h, i;

	weekday = option(J, opt, "weekday");
	era = option(J, opt, "era");
	year = option(J, opt, "year");
	month = option(J, opt, "month");
	day = option(J, opt, "day");
	hour = option(J, opt, "hour");
	minute = option(J, opt, "minute");
	second = option(J, opt, "second");
	part = option(J, opt, "fractionalSecondDigits");
	place = option(J, opt, "timeZone");
	zone_how = option(J, opt, "timeZoneName");
	dates = option(J, opt, "dateStyle");
	times = option(J, opt, "timeStyle");
	h12 = option(J, opt, "hour12");
	cycle = option(J, opt, "hourCycle");
	if (place != NULL && (z = zone_get(place)) == NULL)
		js_fail(J, P_RANGE_ERROR, "Invalid time zone specified: %s",
		    place);
	if (h12 != NULL) {
		twelve = strcmp(h12, "true") == 0;
		cycle = NULL;
	} else if (cycle != NULL)
		twelve = strcmp(cycle, "h12") == 0 || strcmp(cycle, "h11") ==
		    0;
	if (dates != NULL) {
		bool full = strcmp(dates, "full") == 0, medium = strcmp(dates,
		    "medium") == 0;

		year = day = month = "numeric";
		if (strcmp(dates, "short") == 0)
			form = l->small;
		else if (medium && l->medium != NULL)
			form = l->medium;
		else
			month = medium ? "short" : "long";
		if (full)
			weekday = "long";
	}
	if (times != NULL) {
		hour = "numeric";
		minute = "2-digit";
		if (strcmp(times, "short") != 0)
			second = "2-digit";
		if (strcmp(times, "long") == 0)
			zone_how = "short";
		else if (strcmp(times, "full") == 0)
			zone_how = "long";
	}
	any_date = weekday != NULL || year != NULL || month != NULL || day !=
	    NULL;
	any_time = hour != NULL || minute != NULL || second != NULL || part !=
	    NULL;
	if (dates == NULL && times == NULL && ((!any_date && !any_time) || (how
	    == TO_DATE && !any_date) || (how == TO_TIME && !any_time))) {
		if (how != TO_TIME)
			year = month = day = "numeric";
		if (how == TO_ALL || how == TO_TIME)
			hour = minute = second = "numeric";
		any_date = any_date || year != NULL;
		any_time = any_time || hour != NULL;
	}
	if (z != NULL) {
		off = zone_offset(z, (int64_t)floor(t / 1000), &abbr) * 1000.0;
		place = zone_name(z);
	} else {
		off = offset(t, local);
		abbr = local;
		place = here;
	}
	split(t + off, p);
#define TWO(what) (strcmp(what, "2-digit") == 0)
#define NAME_OF(list, i, what) \
	snprintf(text, sizeof(text), strcmp(what, "long") == 0 ? "%s" : \
	    strcmp(what, "narrow") == 0 ? "%.1s" : "%.3s", list[i])
	words = month != NULL && strcmp(month, "numeric") != 0 && !TWO(month);
	us = l == &tongues[0] || strcmp(l->name, "en-CA") == 0;
	if (weekday != NULL) {
		bool only = year == NULL && month == NULL;

		if (l == &tongues[0] && only && day != NULL) {	/* 9 Friday */
			out_num(o, "day", (int)p[DATE], TWO(day));
			out_plain(o, " ");
			day = NULL;
		}
		NAME_OF(days, (int)p[WEEKDAY], weekday);
		out(o, "weekday", text);
		if (!only || day != NULL)
			out_plain(o, only || (words && !us && year == NULL) ?
			    " " : ", ");
	}
	if (words) {
		if (!us && day != NULL) {
			out_num(o, "day", (int)p[DATE], TWO(day));
			out_plain(o, " ");
		}
		NAME_OF(months, (int)p[MONTH], month);
		out(o, "month", text);
		if (us && day != NULL) {
			out_plain(o, " ");
			out_num(o, "day", (int)p[DATE], TWO(day));
		}
		if (year != NULL)
			out_plain(o, us && day != NULL ? ", " : " ");
	} else if (month != NULL && (day != NULL || year != NULL)) {
		if (form == NULL)
			form = day == NULL ? l->month_year : year == NULL ?
			    l->day_month : l->all;
		for (s = form; *s != '\0'; s += i) {
			char c[2] = { *s, '\0' };

			for (i = 1; is_alpha(*s) && s[i] == *s; i++)
				;
			if (*s == 'd')
				out_num(o, "day", (int)p[DATE], i == 2 ||
				    TWO(day));
			else if (*s == 'M')
				out_num(o, "month", (int)p[MONTH] + 1, i == 2 ||
				    TWO(month));
			else if (*s == 'y')
				out_num(o, "year", (int)p[YEAR], i == 2 ||
				    TWO(year));
			else
				out_plain(o, c);
		}
		year = NULL;
	} else if (month != NULL)
		out_num(o, "month", (int)p[MONTH] + 1, TWO(month));
	else if (day != NULL && year != NULL) {		/* odd, but so it is */
		out_num(o, "year", (int)p[YEAR], TWO(year));
		out_plain(o, " (day: ");
		out_num(o, "day", (int)p[DATE], TWO(day));
		out_plain(o, ")");
		year = NULL;
	} else if (day != NULL)
		out_num(o, "day", (int)p[DATE], TWO(day));
	if (year != NULL)
		out_num(o, "year", (int)p[YEAR], TWO(year));
	if (era != NULL && any_date) {
		out_plain(o, " ");
		out(o, "era", strcmp(era, "long") == 0 ? p[YEAR] > 0 ?
		    "Anno Domini" : "Before Christ" : strcmp(era, "narrow") ==
		    0 ? p[YEAR] > 0 ? "A" : "B" : p[YEAR] > 0 ? "AD" : "BC");
	}
	if (any_date && any_time)
		out_plain(o, words && day != NULL && strcmp(month, "long") == 0
		    && starts(l->name, "en") ? " at " : weekday != NULL && day
		    == NULL && month == NULL && twelve ? " " : l->glue);
	h = (int)p[HOUR];
	has_h = hour != NULL;
	if (has_h) {
		if (twelve)
			h = cycle != NULL && strcmp(cycle, "h11") == 0 ? h % 12
			    : (h + 11) % 12 + 1;
		else if (cycle != NULL && strcmp(cycle, "h24") == 0 && h == 0)
			h = 24;
		/* 09:05, but 9:05 where it's asked for as a numeric hour and a
		 * 2-digit minute */
		out_num(o, "hour", h, TWO(hour) || (!twelve && (l->half != NULL
		    || (l->two && (times != NULL || zone_how != NULL || minute
		    == NULL || !TWO(minute))))));
	}
	text[0] = l->colon;
	text[1] = '\0';
	if (minute != NULL) {
		if (has_h)
			out_plain(o, text);
		out_num(o, "minute", (int)p[MINUTE], has_h || second != NULL);
	}
	if (second != NULL) {
		if (minute != NULL || has_h) {
			text[0] = l->colon;
			text[1] = '\0';
			out_plain(o, text);
		}
		out_num(o, "second", (int)p[SECOND], minute != NULL || has_h);
	}
	if (part != NULL && *part >= '1' && *part <= '3') {
		if (second != NULL)
			out_plain(o, ".");
		snprintf(text, sizeof(text), "%03d", (int)p[MILLI]);
		text[*part - '0'] = '\0';
		out(o, "fractionalSecond", text);
	}
	if (has_h && twelve) {
		s = l->half != NULL ? l->half : strcmp(l->name, "en-GB") == 0 ?
		    "am\0pm" : "AM\0PM";
		out_plain(o, " ");
		out(o, "dayPeriod", p[HOUR] < 12 ? s : s + strlen(s) + 1);
	}
	if (zone_how != NULL) {
		if (any_date || any_time)
			out_plain(o, any_time ? " " : ", ");
		zone_text(text, z, place, off, abbr, zone_how, lang);
		out(o, "timeZoneName", text);
	}
	out(o, NULL, "");
#undef TWO
#undef NAME_OF
}

FN(date_locale)
{
	double t = *time_of(J, self);
	struct out o = { .J = J };
	jsv r;

	if (t != t)
		return js_text(J, "Invalid Date");
	when_text(&o, t, ARG(0), ARG(1), J->callee->magic);
	r = js_text(J, o.all.p != NULL ? o.all.p : "");
	buf_free(&o.all);
	buf_free(&o.plain);
	return r;
}

/* For Intl.DateTimeFormat: a time, languages and options, and if it's wanted in
 * parts */
FN(date_when)
{
	double t = clip(js_to_num(J, ARG(0)));
	bool parts = ARG(3) == JS_TRUE;
	struct out o = { .J = J };
	jsv r;

	(void)self;
	if (t != t)
		js_fail(J, P_RANGE_ERROR, "Invalid time value");
	if (parts)
		o.list = js_arr_new(J, 8);
	when_text(&o, t, ARG(1), ARG(2), TO_GIVEN);
	r = parts ? js_from_obj(o.list) : js_text(J, o.all.p != NULL ? o.all.p :
	    "");
	buf_free(&o.all);
	buf_free(&o.plain);
	return r;
}

/* The proper name of a time zone, or undefined; without one, of that here */
FN(date_zone)
{
	const struct zone *z;

	(void)self;
	if (ARG(0) == JS_UNDEF) {
		if (here[0] == '\0')
			js_date_ready();
		return js_text(J, here);
	}
	z = zone_get(js_utf8(J, js_to_str(J, a[0]), NULL));
	return z != NULL ? js_text(J, zone_name(z)) : JS_UNDEF;
}

/* The language that dates are written in, of those asked for */
FN(date_tongue)
{
	const char *lang = language(J, ARG(0));

	(void)self;
	return js_text(J, tongue_for(lang) == &tongues[0] && !starts(lang,
	    "en-") ? "en-US" : lang);
}

void
js_lib_date(js *J)
{
	static const struct js_def on_ctor[] = {
		{ "now", date_now, 0, 0, 0 },
		{ "parse", date_parse, 1, 0, 0 },
		{ "UTC", date_utc, 7, 0, 0 },
	}, on_proto[] = {
		{ "toString", date_text, 0, 0, TO_ALL },
		{ "toDateString", date_text, 0, 0, TO_DATE },
		{ "toTimeString", date_text, 0, 0, TO_TIME },
		{ "toUTCString", date_text, 0, 0, TO_UTC },
		{ "toISOString", date_text, 0, 0, TO_ISO },
		{ "toLocaleString", date_locale, 0, 0, TO_ALL },
		{ "toLocaleDateString", date_locale, 0, 0, TO_DATE },
		{ "toLocaleTimeString", date_locale, 0, 0, TO_TIME },
		{ "toJSON", date_json, 1, 0, 0 },
		{ "getTime", date_value, 0, 0, 0 },
		{ "valueOf", date_value, 0, 0, 0 },
		{ "setTime", date_set_time, 1, 0, 0 },
		{ "getTimezoneOffset", date_offset, 0, 0, 0 },
	};
	static const struct { const char *name; uint8_t part, args; } parts[] =
	    { { "FullYear", YEAR, 3 }, { "Month", MONTH, 2 }, { "Date", DATE,
	    1 }, { "Hours", HOUR, 4 }, { "Minutes", MINUTE, 3 }, { "Seconds",
	    SECOND, 2 }, { "Milliseconds", MILLI, 1 }, { "Day", WEEKDAY, 0 }
	    };
	struct js_fn *c = js_ctor(J, "Date", date_new, 7, P_DATE), *f;
	struct js_obj *p = J->protos[P_DATE];
	int i, utc;

	js_defs(J, (struct js_obj *)c, on_ctor, COUNT(on_ctor));
	js_defs(J, p, on_proto, COUNT(on_proto));
	js_def(J, p, js_text_key(J, "toGMTString"), js_get_text(J, js_from_obj(
	    p), "toUTCString"), PW | PC);
	for (i = 0; i < COUNT(parts); i++)
		for (utc = 0; utc < 2; utc++) {
			char name[30];
			struct js_def d = { name, date_get, 0, 0, (uint8_t)(
			    parts[i].part | utc << 4) };

			snprintf(name, sizeof(name), "get%s%s", utc ? "UTC" :
			    "", parts[i].name);
			js_defs(J, p, &d, 1);
			if (parts[i].args == 0)
				continue;
			d.f = date_set;
			d.args = parts[i].args;
			name[0] = 's';
			js_defs(J, p, &d, 1);
		}
	f = js_fn_new(J, date_prim, "[Symbol.toPrimitive]", 1);
	js_def(J, p, SYM(toPrimitive), js_from_obj(f), PC);
	/* For web.js, which takes them away from there */
	js_def(J, J->global, js_text_key(J, "__zone"), js_from_obj(js_fn_new(J,
	    date_zone, "zone", 0)), PW | PC);
	js_def(J, J->global, js_text_key(J, "__when"), js_from_obj(js_fn_new(J,
	    date_when, "when", 0)), PW | PC);
	js_def(J, J->global, js_text_key(J, "__tongue"), js_from_obj(js_fn_new(
	    J, date_tongue, "tongue", 0)), PW | PC);
}
