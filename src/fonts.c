/* SPDX-License-Identifier: 0BSD */
/* From OpenType: what the files say about themselves. Which font is used when a
 * page's isn't there: those that are as wide come first. */
#include "fonts.h"
#include "fence.h"
#include "keeper.h"
#include "typeface.h"

#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum {
	FILES_MOST = 20000,
	DEEP_MOST = 8,
	TEXT_MOST = 4096,		/* of a question */
	LIST_MOST = 1 << 20,
};

struct query { int ticket; uint32_t n; };
struct reply { int ticket, at; uint32_t n; };

struct one {
	char *path;
	char *name, *other;		/* in small letters. The second one is
					 * for programs that know four styles */
	int at, weight, wide;
	bool italic, mono, serif, color, moves;	/* one file for all weights */
	uint32_t blocks[4];		/* ulUnicodeRange */
};

static int link_fd = -1;
static struct one *all;
static int nall, all_room;
static char *folders[8];
static int nfolders;

/* ---- Looking through the files ---- */

static uint32_t
two(const uint8_t *p)
{
	return (uint32_t)p[0] << 8 | p[1];
}

static uint32_t
four(const uint8_t *p)
{
	return two(p) << 16 | two(p + 2);
}

/* A table of it, or NULL */
static const uint8_t *
table(const uint8_t *d, size_t n, uint32_t head, const char *tag, uint32_t *size)
{
	uint32_t i, count, at;

	if (n < 12 || head > n - 12)
		return NULL;
	count = two(d + head + 4);
	for (i = 0; i < count && head + 12 + (i + 1) * 16 <= n; i++) {
		const uint8_t *p = d + head + 12 + i * 16;

		if (memcmp(p, tag, 4) != 0)
			continue;
		at = four(p + 8);
		*size = four(p + 12);
		return at <= n && *size <= n - at ? d + at : NULL;
	}
	return NULL;
}

/* One of its names, in English if it has that. In small letters */
static char *
name_of(const uint8_t *t, uint32_t n, uint32_t id)
{
	uint32_t i, k, count, from;
	char *best = NULL;
	int value = 0;

	if (t == NULL || n < 6)
		return NULL;
	count = two(t + 2);
	from = two(t + 4);
	for (i = 0; i < count && 6 + (i + 1) * 12 <= n; i++) {
		const uint8_t *p = t + 6 + i * 12;
		uint32_t who = two(p), lang = two(p + 4), size = two(p + 8),
		    at = from + two(p + 10);
		int v = who == 3 && lang == 0x409 ? 4 : who == 0 ? 3 : who == 1
		    && lang == 0 ? 2 : who == 3 ? 1 : 0;
		struct buf b = { 0 };

		if (two(p + 6) != id || v <= value || at > n || size > n - at ||
		    size > 400)
			continue;
		buf_add(&b, "", 0);
		if (who == 1)
			for (k = 0; k < size; k++)
				buf_utf8(&b, t[at + k] < 128 ? t[at + k] : '?');
		else
			for (k = 0; k + 1 < size; k += 2)
				buf_utf8(&b, two(t + at + k));
		for (k = 0; k < b.n; k++)
			b.p[k] = (uint8_t)b.p[k] < 32 ? ' ' : lower(b.p[k]);
		free(best);
		best = b.p;
		value = v;
	}
	return best;
}

static void
font_look(const char *path, const uint8_t *d, size_t n, uint32_t head, int at)
{
	static const char *const usual[] = { "glyf", "CFF " };
	struct one o = { .at = at, .weight = 400, .wide = 5 };
	const uint8_t *os2, *name, *head_t, *t;
	uint32_t size = 0, k, i;

	name = table(d, n, head, "name", &k);
	o.name = name_of(name, k, 16);
	o.other = name_of(name, k, 1);
	if (o.name == NULL) {
		o.name = o.other;
		o.other = NULL;
	}
	if (o.name == NULL || *o.name == '\0') {
		free(o.name);
		free(o.other);
		return;
	}
	head_t = table(d, n, head, "head", &k);
	if (head_t != NULL && k >= 46) {
		o.weight = (head_t[45] & 1) != 0 ? 700 : 400;
		o.italic = (head_t[45] & 2) != 0;
	}
	os2 = table(d, n, head, "OS/2", &size);
	if (os2 != NULL && size >= 64) {
		o.weight = (int)two(os2 + 4);
		o.weight = o.weight < 10 ? o.weight * 100 : o.weight;
		o.wide = (int)two(os2 + 6);
		o.italic = (two(os2 + 62) & 0x201) != 0;
		o.serif = os2[32] == 2 && os2[33] >= 2 && os2[33] <= 10;
		o.mono = os2[32] == 2 && os2[35] == 9;
		for (i = 0; i < 4; i++)
			o.blocks[i] = four(os2 + 42 + i * 4);
	}
	t = table(d, n, head, "post", &k);
	if (t != NULL && k >= 16 && four(t + 12) != 0)
		o.mono = true;
	/* Its letters are pictures. */
	o.color = table(d, n, head, "CBDT", &k) != NULL;
	o.moves = table(d, n, head, "fvar", &k) != NULL;
	for (i = 0; i < COUNT(usual) && table(d, n, head, usual[i], &k) == NULL;
	    i++)
		;
	if (i == COUNT(usual) && !o.color) {
		free(o.name);
		free(o.other);
		return;
	}
	if (strstr(o.name, "serif") != NULL && strstr(o.name, "sans") == NULL)
		o.serif = true;
	else if (strstr(o.name, "sans") != NULL)
		o.serif = false;
	o.path = xstrdup(path);
	if (nall == all_room) {
		all_room = all_room > 0 ? all_room * 2 : 256;
		all = xrealloc(all, sizeof(*all) * (size_t)all_room);
	}
	all[nall++] = o;
}

/* All of a file, to read it. NULL if that can't be */
static const uint8_t *
file_see(const char *path, size_t *n, int *file)
{
	struct stat st;
	void *p = MAP_FAILED;
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);

	if (fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size
	    > 64 && st.st_size < 200 << 20)
		p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd,
		    0);
	if (p == MAP_FAILED) {
		if (fd >= 0)
			close(fd);
		return NULL;
	}
	*n = (size_t)st.st_size;
	if (file != NULL)
		*file = fd;
	else
		close(fd);
	return p;
}

static void
file_look(const char *path)
{
	size_t n;
	const uint8_t *d = file_see(path, &n, NULL);
	uint32_t i, count;

	if (d == NULL)
		return;
	if (memcmp(d, "ttcf", 4) == 0) {
		count = four(d + 8);
		for (i = 0; i < count && i < 64 && 12 + (i + 1) * 4 <= n; i++)
			font_look(path, d, n, four(d + 12 + i * 4), (int)i);
	} else if (four(d) == 0x10000 || memcmp(d, "OTTO", 4) == 0 || memcmp(d,
	    "true", 4) == 0)
		font_look(path, d, n, 0, 0);
	munmap((void *)(uintptr_t)d, n);
}

static void
folder_look(const char *path, int deep)
{
	DIR *d = deep < DEEP_MOST ? opendir(path) : NULL;
	struct dirent *e;

	while (d != NULL && (e = readdir(d)) != NULL && nall < FILES_MOST) {
		size_t n = strlen(e->d_name);
		char *in;

		if (e->d_name[0] == '.')
			continue;
		in = xprintf("%s/%s", path, e->d_name);
		if (n > 4 && e->d_name[n - 4] == '.' && (lower(e->d_name[n - 3])
		    == 't' || lower(e->d_name[n - 3]) == 'o') && lower(
		    e->d_name[n - 2]) == 't' && (lower(e->d_name[n - 1]) == 'f'
		    || lower(e->d_name[n - 1]) == 'c'))
			file_look(in);
		else if (e->d_type == DT_DIR || e->d_type == DT_LNK ||
		    e->d_type == DT_UNKNOWN)
			folder_look(in, deep + 1);
		free(in);
	}
	if (d != NULL)
		closedir(d);
}

/* ---- Choosing ---- */

/* Each line: a name, and what's used instead, best first. They're made to be as
 * wide as the first one, where there's such a font. */
static const char *const instead[] = {
	"arial|liberation sans|arimo|nimbus sans|freesans|helvetica",
	"helvetica|nimbus sans|liberation sans|arimo|arial|freesans",
	"times new roman|liberation serif|tinos|nimbus roman|freeserif|times",
	"times|nimbus roman|times new roman|liberation serif|tinos|freeserif",
	"courier new|liberation mono|cousine|nimbus mono ps|freemono|courier",
	"courier|nimbus mono ps|courier new|liberation mono|cousine|freemono",
	"arial narrow|liberation sans narrow",
	"georgia|gelasio|dejavu serif", "verdana|dejavu sans",
	"calibri|carlito", "cambria|caladea", "palatino|p052",
	"palatino linotype|p052", "book antiqua|p052",
	"segoe ui|selawik", "consolas|inconsolata",
	"comic sans ms|comic neue|comic relief",
	"segoe ui emoji|noto color emoji",
	"apple color emoji|noto color emoji",
	"emoji|noto color emoji",
	/* What pages say that don't care which one it is */
	"sans-serif|noto sans|liberation sans|open sans|inter|adwaita sans|"
	    "cantarell|arimo|arial|dejavu sans|freesans",
	"serif|noto serif|liberation serif|tinos|times new roman|dejavu serif|"
	    "freeserif",
	"monospace|noto sans mono|liberation mono|dejavu sans mono|hack|"
	    "adwaita mono|cousine|jetbrains mono|fira mono|freemono",
};

/* How little it's what's wanted */
static int
off_by(const struct one *o, int weight, bool italic)
{
	int by = abs(o->weight - weight);

	/* A bit too bold is better than a bit too thin for bold text, and the
	 * other way round. */
	if (weight >= 600 ? o->weight < 550 : o->weight > 550)
		by += 500;
	return by + (o->italic != italic ? 2000 : 0) + (o->wide != 5 ? 5000 :
	    0);
}

static const struct one *
by_name(const char *name, int weight, bool italic)
{
	const struct one *best = NULL;
	int i, off, least = 1 << 30;

	for (i = 0; i < nall; i++) {
		const struct one *o = &all[i];

		if (strcmp(o->name, name) != 0 && (o->other == NULL || strcmp(
		    o->other, name) != 0))
			continue;
		/* "Inter Thin" is only that one by its other name. */
		off = off_by(o, weight, italic) + (strcmp(o->name, name) != 0 ?
		    10000 : 0);
		if (off < least) {
			least = off;
			best = o;
		}
	}
	return best;
}

static const struct one *
name_find(const char *name, int weight, bool italic)
{
	const struct one *o = by_name(name, weight, italic);
	size_t n = strlen(name);
	int i;

	for (i = 0; i < COUNT(instead) && o == NULL; i++) {
		const char *s = instead[i], *end;

		if (strncmp(s, name, n) != 0 || s[n] != '|')
			continue;
		for (s += n; *s != '\0' && o == NULL; s = end) {
			char *one;

			s++;
			end = s + strcspn(s, "|");
			one = xstrndup(s, (size_t)(end - s));
			o = by_name(one, weight, italic);
			free(one);
		}
	}
	return o;
}

/* Chinese, Japanese and Korean write the same letters a bit differently. */
static int
tongue_off(const struct one *o, const char *lang, uint32_t ch)
{
	static const struct { const char *lang, *in; } some[] = {
		{ "zh-tw", " tc" }, { "zh-hant", " tc" }, { "zh-hk", " hk" },
		{ "zh", " sc" }, { "ko", " kr" }, { "ja", " jp" },
	};
	const char *want = NULL;
	int i;

	if (ch < 0x1100 || ch >= 0x1f000)
		return 0;
	for (i = 0; i < COUNT(some) && want == NULL; i++)
		if (strncmp(lang, some[i].lang, strlen(some[i].lang)) == 0)
			want = some[i].in;
	if (want == NULL)
		want = ch >= 0xac00 && ch < 0xd7b0 ? " kr" : ch >= 0x3040 && ch
		    < 0x3100 ? " jp" : " sc";
	return strstr(o->name, want) != NULL ? 0 : 1;
}

struct rank { const struct one *o; int off; };

static int
rank_order(const void *a, const void *b)
{
	const struct rank *x = a, *y = b;

	return x->off != y->off ? x->off < y->off ? -1 : 1 : x->o < y->o ? -1 :
	    x->o > y->o;
}

/* Does it say so itself? There are bits for what's often asked for. */
static bool
says(const struct one *o, uint32_t ch)
{
	static const struct { uint32_t from, to; int bit; } bits[] = {
		{ 0x370, 0x3ff, 7 }, { 0x400, 0x52f, 9 }, { 0x530, 0x58f, 10 },
		{ 0x590, 0x5ff, 11 }, { 0x600, 0x6ff, 13 }, { 0x900, 0x97f, 15
		}, { 0x980, 0x9ff, 16 }, { 0xb80, 0xbff, 20 }, { 0xe00, 0xe7f,
		24 }, { 0x10a0, 0x10ff, 26 }, { 0x3040, 0x309f, 49 }, { 0x30a0,
		0x30ff, 50 }, { 0x4e00, 0x9fff, 59 }, { 0xac00, 0xd7a3, 56 },
	};
	int i;

	for (i = 0; i < COUNT(bits); i++)
		if (ch >= bits[i].from && ch <= bits[i].to)
			return (o->blocks[bits[i].bit / 32] >> bits[i].bit % 32
			    & 1) != 0;
	return true;
}

static const struct one *
letter_find(uint32_t ch, int weight, bool italic, const char *lang, bool
    picture)
{
	struct rank *r = xmalloc(sizeof(*r) * (size_t)(nall + 1));
	const struct one *o = NULL;
	bool color = picture || (ch >= 0x1f000 && ch < 0x20000);
	size_t n;
	int i;

	for (i = 0; i < nall; i++) {
		const struct one *k = &all[i];

		r[i].o = k;
		r[i].off = off_by(k, weight, italic) + (k->color != color ?
		    400000 : 0) + (says(k, ch) ? 0 : 200000) + tongue_off(k,
		    lang, ch) * 50000 + (k->serif ? 20000 : 0) + (k->mono ?
		    30000 : 0) + (starts(k->name, "noto ") ? 0 : 10000);
	}
	qsort(r, (size_t)nall, sizeof(*r), rank_order);
	for (i = 0; i < nall && o == NULL; i++) {
		const uint8_t *d;

		if (picture && !r[i].o->color)
			break;
		/* The same file for another language has the same letters. */
		if (i > 0 && strcmp(r[i].o->path, r[i - 1].o->path) == 0)
			continue;
		d = file_see(r[i].o->path, &n, NULL);
		if (d == NULL)
			continue;
		if (typeface_covers(d, n, r[i].o->at, ch))
			o = r[i].o;
		munmap((void *)(uintptr_t)d, n);
	}
	free(r);
	return o;
}

/* ---- The helper ---- */

static bool
all_of(int fd, void *p, size_t n, bool write_it)
{
	char *at = p;

	while (n > 0) {
		ssize_t r = write_it ? write(fd, at, n) : read(fd, at, n);

		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return false;
		at += r;
		n -= (size_t)r;
	}
	return true;
}

static void
tell(int to, int ticket, const struct one *o, char *text)
{
	struct reply q = { ticket, o != NULL ? o->at : 0, text != NULL ?
	    (uint32_t)strlen(text) : 0 };
	struct iovec v = { &q, sizeof(q) };
	union {
		struct cmsghdr head;
		char room[CMSG_SPACE(sizeof(int))];
	} c = { 0 };
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1 };
	size_t n;
	int fd = -1;
	const uint8_t *d = o != NULL ? file_see(o->path, &n, &fd) : NULL;

	if (d != NULL) {
		munmap((void *)(uintptr_t)d, n);
		m.msg_control = c.room;
		m.msg_controllen = sizeof(c.room);
		c.head.cmsg_level = SOL_SOCKET;
		c.head.cmsg_type = SCM_RIGHTS;
		c.head.cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(&c.head), &fd, sizeof(fd));
	}
	while (sendmsg(to, &m, 0) < 0 && errno == EINTR)
		;
	if (fd >= 0)
		close(fd);
	all_of(to, text, q.n, true);
}

static int
text_order(const void *a, const void *b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* All names that name_find() knows something for */
static char *
list(void)
{
	const char **names = xmalloc(sizeof(*names) * (size_t)(nall * 2 +
	    COUNT(instead)));
	struct buf b = { 0 };
	int i, n = 0;

	for (i = 0; i < nall; i++) {
		names[n++] = all[i].name;
		if (all[i].other != NULL)
			names[n++] = all[i].other;
	}
	for (i = 0; i < COUNT(instead); i++) {
		size_t k = strcspn(instead[i], "|");
		char *one = xstrndup(instead[i], k);

		if (name_find(one, 400, false) != NULL)
			names[n++] = one;	/* until the end */
	}
	qsort(names, (size_t)n, sizeof(*names), text_order);
	buf_add(&b, "", 0);
	for (i = 0; i < n && b.n < LIST_MOST; i++)
		if (i == 0 || strcmp(names[i], names[i - 1]) != 0)
			buf_printf(&b, "%s\n", names[i]);
	free(names);
	return b.p;
}

static void
serve(int from)
{
	char text[TEXT_MOST + 1], *line[5];
	struct query q;
	bool looked = false;
	int i;

	while (all_of(from, &q, sizeof(q), false) && q.n <= TEXT_MOST &&
	    all_of(from, text, q.n, false)) {
		char *p = text;

		text[q.n] = '\0';
		for (i = 0; i < 5; i++) {
			line[i] = p;
			p += strcspn(p, "\n");
			if (*p != '\0')
				*p++ = '\0';
		}
		for (i = 0; i < nfolders && !looked; i++)
			folder_look(folders[i], 0);
		looked = true;
		if (strcmp(line[0], "list") == 0) {
			p = list();
			tell(from, q.ticket, NULL, p);
			free(p);
		} else if (strcmp(line[0], "name") == 0)
			tell(from, q.ticket, name_find(line[1], atoi(line[2]),
			    line[3][0] == '1'), NULL);
		else
			tell(from, q.ticket, letter_find((uint32_t)strtoul(
			    line[1], NULL, 16), atoi(line[2]), line[3][0] ==
			    '1', line[4], line[0][0] == 'p'), NULL);
	}
	_exit(0);
}

static void
folder_add(char *path)
{
	char real[4096];
	int i;

	/* Each only once, whatever it's called */
	if (path != NULL && *path == '/' && nfolders < COUNT(folders) - 1 &&
	    realpath(path, real) != NULL) {
		for (i = 0; i < nfolders && strcmp(folders[i], real) != 0; i++)
			;
		if (i == nfolders)
			folders[nfolders++] = xstrdup(real);
	}
	free(path);
}

void
fonts_start(bool nobody)
{
	const char *only = getenv("BRYBROWSER_FONTS"), *home = getenv("HOME"),
	    *data = getenv("XDG_DATA_HOME");
	int fd[2], i, most = (int)sysconf(_SC_OPEN_MAX);
	pid_t pid;

	if (only != NULL)
		folder_add(xstrdup(only));
	else {
		if (data != NULL && *data == '/')
			folder_add(xprintf("%s/fonts", data));
		else if (home != NULL)
			folder_add(xprintf("%s/.local/share/fonts", home));
		if (home != NULL)
			folder_add(xprintf("%s/.fonts", home));
		folder_add(xstrdup("/usr/local/share/fonts"));
		folder_add(xstrdup("/usr/share/fonts"));
		folder_add(xstrdup("/run/current-system/sw/share/X11/fonts"));
	}
	if (nfolders == 0 || socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0,
	    fd) != 0)
		return;
	pid = fork();
	if (pid == 0) {
		for (i = 0; i < (most > 0 && most < 4096 ? most : 4096); i++)
			if (i != fd[1] && i != 2)
				close(i);
		signal(SIGINT, SIG_IGN);
		signal(SIGTERM, SIG_IGN);	/* with the browser */
		signal(SIGHUP, SIG_IGN);
		signal(SIGPIPE, SIG_IGN);
		if (nobody)
			keeper_nobody();
		fence_fonts((const char *const *)folders);
		serve(fd[1]);
	}
	close(fd[1]);
	if (pid < 0)
		close(fd[0]);
	else
		link_fd = fd[0];
}

/* ---- The window's side ---- */

void
fonts_ask(int ticket, const char *what)
{
	struct query q = { ticket, (uint32_t)strlen(what) };
	struct iovec v[2] = { { &q, sizeof(q) }, { (void *)(uintptr_t)what,
	    q.n } };
	struct msghdr m = { .msg_iov = v, .msg_iovlen = 2 };

	if (link_fd < 0 || q.n > TEXT_MOST)
		return;
	/* If it doesn't read any more, there are just no fonts. */
	if (sendmsg(link_fd, &m, MSG_DONTWAIT | MSG_NOSIGNAL) != (ssize_t)
	    (sizeof(q) + q.n)) {
		close(link_fd);
		link_fd = -1;
	}
}

int
fonts_fd(void)
{
	return link_fd;
}

bool
fonts_hear(struct fonts_answer *a)
{
	struct reply r;
	struct iovec v = { &r, sizeof(r) };
	union {
		struct cmsghdr head;
		char room[CMSG_SPACE(sizeof(int))];
	} c;
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control =
	    c.room, .msg_controllen = sizeof(c.room) };
	struct pollfd p = { link_fd, POLLIN, 0 };
	struct cmsghdr *h;
	ssize_t n;

	if (link_fd < 0 || poll(&p, 1, 0) <= 0)
		return false;
	*a = (struct fonts_answer){ .fd = -1 };
	while ((n = recvmsg(link_fd, &m, MSG_CMSG_CLOEXEC | MSG_WAITALL)) < 0 &&
	    errno == EINTR)
		;
	h = n > 0 ? CMSG_FIRSTHDR(&m) : NULL;
	if (h != NULL && h->cmsg_level == SOL_SOCKET && h->cmsg_type ==
	    SCM_RIGHTS)
		memcpy(&a->fd, CMSG_DATA(h), sizeof(a->fd));
	if (n == (ssize_t)sizeof(r) && r.n <= LIST_MOST * 2) {
		a->ticket = r.ticket;
		a->at = r.at;
		a->text = xcalloc((size_t)r.n + 1, 1);
		if (all_of(link_fd, a->text, r.n, false))
			return true;
		free(a->text);
	}
	if (a->fd >= 0)
		close(a->fd);
	close(link_fd);
	link_fd = -1;
	return false;
}
