/* SPDX-License-Identifier: 0BSD */
#include "keeper.h"
#include "fence.h"

#ifdef __FreeBSD__
#include <sys/capsicum.h>
#endif
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { FILE_MOST = 200 * 1024 * 1024, NAME_MOST = 200, URL_MOST = 1 << 20,
    VISIT_MOST = 64 * 1024 * 1024 };

/* What the browser asks. The answer has a file for downloads. */
struct ask {
	char what;		/* 'd' a download; 'r' read, 'w' write, 'n'
				 * write without an answer, 'a' add to the end
				 * without one, 'x' remove, 'e' that download is
				 * all there, 'c' it isn't wanted. On the shelf: 'o'
				 * open, 'n' the same, 'f' forget */
	char name[NAME_MOST + 1];
	uint32_t n;		/* how many bytes follow */
};

struct answer {
	int error;
	char name[NAME_MOST + 1];
	uint32_t n;
};

static int link_fd = -1, visit_fd = -1, shelf_fd = -1;
static bool secret;		/* it's a private window's */

char *
keeper_name(const char *name)
{
	struct buf b = { 0 };
	const char *s, *end = name + strlen(name);

	buf_add(&b, "", 0);
	for (s = name; s < end;) {
		const char *was = s;
		uint32_t c = utf8_get(&s, end);

		if (c < 32 || c == 127 || c == '/' || c == '\\' || c == ':' ||
		    (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <=
		    0x2069))
			buf_char(&b, '_');
		else if (b.n + (size_t)(s - was) <= 150)
			buf_add(&b, was, (size_t)(s - was));
	}
	while (b.n > 0 && (b.p[b.n - 1] == ' ' || b.p[b.n - 1] == '.'))
		b.p[--b.n] = '\0';
	for (s = b.p; *s == '.' || *s == ' '; s++)
		;
	name = xstrdup(*s != '\0' ? s : "download");
	buf_free(&b);
	return (char *)name;
}

static bool
read_all(int fd, void *p, size_t n)
{
	char *to = p;

	while (n > 0) {
		ssize_t r = read(fd, to, n);

		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return false;
		to += r;
		n -= (size_t)r;
	}
	return true;
}

static bool
write_all(int fd, const void *p, size_t n)
{
	const char *from = p;

	while (n > 0) {
		ssize_t r = write(fd, from, n);

		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return false;
		from += r;
		n -= (size_t)r;
	}
	return true;
}

static void
answer(int fd, const struct answer *a, int file)
{
	struct iovec v = { (void *)(uintptr_t)a, sizeof(*a) };
	union {
		struct cmsghdr head;
		char room[CMSG_SPACE(sizeof(int))];
	} c = { 0 };
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1 };

	if (file >= 0) {
		m.msg_control = c.room;
		m.msg_controllen = sizeof(c.room);
		c.head.cmsg_level = SOL_SOCKET;
		c.head.cmsg_type = SCM_RIGHTS;
		c.head.cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(&c.head), &file, sizeof(file));
	}
	while (sendmsg(fd, &m, 0) < 0 && errno == EINTR)
		;
}

/* A new file with this name, or with "(2)" and so on behind it */
static int
new_file(int folder, char *name)
{
	char *given = keeper_name(name), *dot = strrchr(given, '.');
	int i, fd = -1, stem;

	/* "a.tar.gz" stays whole. */
	if (dot != NULL && dot - given > 4 && strncmp(dot - 4, ".tar", 4) == 0)
		dot -= 4;
	stem = dot != NULL && dot != given ? (int)(dot - given) :
	    (int)strlen(given);
	for (i = 1; i < 1000; i++) {
		if (i == 1)
			snprintf(name, NAME_MOST, "%s", given);
		else
			snprintf(name, NAME_MOST, "%.*s (%d)%s", stem, given,
			    i, given + stem);
		fd = openat(folder, name, O_WRONLY | O_CREAT | O_EXCL |
		    O_NOFOLLOW | O_CLOEXEC, 0644);
		if (fd >= 0 || errno != EEXIST)
			break;
	}
	i = errno;
	free(given);
	errno = i;
	return fd;
}

/* The names that the browser may use. */
static bool
known(const char *name)
{
	static const char *const names[] = { "bookmarks", "cookies", "history",
	    "tabs", "settings", "sites", "data", "passwords", "icons" };
	int i;

	for (i = 0; i < COUNT(names); i++)
		if (strcmp(name, names[i]) == 0)
			return true;
	return (strncmp(name, "site-", 5) == 0 || strncmp(name, "data-", 5) ==
	    0) && strlen(name) == 37 &&
	    strspn(name + 5, "0123456789abcdef") == 32;
}

/* Those that a private window may read, and it can't write any. */
static bool
shared(const char *name)
{
	return strcmp(name, "bookmarks") == 0 || strcmp(name, "settings") ==
	    0;
}

/* The old file is there until the new one is complete. */
static int
file_write(int folder, const char *name, const char *data, size_t n)
{
	char *other = xprintf("%s.new", name);
	int fd, e = 0;

	unlinkat(folder, other, 0);
	fd = openat(folder, other, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
	if (fd < 0)
		e = errno;
	else {
		if (!write_all(fd, data, n) || fsync(fd) < 0)
			e = errno;
		close(fd);
		if (e == 0 && renameat(folder, other, folder, name) < 0)
			e = errno;
		if (e != 0)
			unlinkat(folder, other, 0);
	}
	free(other);
	return e;
}

static int
file_add(int folder, const char *name, const char *data, size_t n)
{
	int fd = openat(folder, name, O_WRONLY | O_APPEND | O_CLOEXEC |
	    O_NOFOLLOW), e = 0;

	if (fd < 0)
		return errno;
	if (!write_all(fd, data, n))
		e = errno;
	close(fd);
	return e;
}

static int
file_read(int folder, const char *name, struct buf *b)
{
	char part[16384];
	ssize_t n;
	int fd = openat(folder, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW), e = 0;

	if (fd < 0)
		return errno;
	while ((n = read(fd, part, sizeof(part))) > 0 && b->n < FILE_MOST)
		buf_add(b, part, (size_t)n);
	if (n < 0)
		e = errno;
	close(fd);
	return e;
}

/* The browser was started once more, and has this to say. It's passed on. */
static void
visitor(int listener, int to)
{
	int fd = accept(listener, NULL, NULL);
	struct timeval most = { 5, 0 };
	uint32_t n[2];
	char *all;

	if (fd < 0)
		return;
	fcntl(fd, F_SETFL, 0);
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &most, sizeof(most));
	if (read_all(fd, n, sizeof(n)) && n[0] <= URL_MOST && n[1] <=
	    VISIT_MOST) {
		all = xmalloc((size_t)n[0] + n[1] + 1);
		if (read_all(fd, all, (size_t)n[0] + n[1])) {
			if (write_all(to, n, sizeof(n)) && write_all(to, all,
			    (size_t)n[0] + n[1]))
				write_all(fd, "k", 1);
		}
		free(all);
	}
	close(fd);
}

struct names { char **s; int n; };

static void
names_add(struct names *l, const char *name)
{
	l->s = xrealloc(l->s, sizeof(*l->s) * (size_t)(l->n + 1));
	l->s[l->n++] = xstrdup(name);
}

static bool
names_drop(struct names *l, const char *name)
{
	int i;

	for (i = 0; i < l->n && strcmp(l->s[i], name) != 0; i++)
		;
	if (i == l->n)
		return false;
	free(l->s[i]);
	l->s[i] = l->s[--l->n];
	return true;
}

static void
keep(int fd, int listener, int visits, int folder, int downloads)
{
	struct names made = { NULL, 0 };
	struct ask q;

	for (;;) {
		struct pollfd p[2] = { { fd, POLLIN, 0 }, { listener, POLLIN,
		    0 } };
		struct answer a;
		struct buf got = { 0 };
		int file = -1;

		if (poll(p, listener >= 0 ? 2 : 1, -1) < 0)
			continue;
		if (listener >= 0 && p[1].revents != 0)
			visitor(listener, visits);
		if (p[0].revents == 0)
			continue;
		if (!read_all(fd, &q, sizeof(q))) {
			/* A half of a file is worth nothing. */
			while (made.n > 0)
				unlinkat(downloads, made.s[--made.n], 0);
			break;
		}
		memset(&a, 0, sizeof(a));
		q.name[NAME_MOST] = '\0';
		if (q.what == 'd') {
			memcpy(a.name, q.name, sizeof(a.name));
			file = new_file(downloads, a.name);
			a.error = file < 0 ? errno : 0;
			answer(fd, &a, file);
			if (file >= 0) {
				close(file);
				names_add(&made, a.name);
			}
			continue;
		}
		/* Only what it has made itself can be removed. */
		if (q.what == 'e' || q.what == 'c') {
			if (!names_drop(&made, q.name))
				_exit(1);
			if (q.what == 'c')
				unlinkat(downloads, q.name, 0);
			continue;
		}
		if (!known(q.name) || q.n > FILE_MOST || (secret && !(q.what ==
		    'r' && shared(q.name))))
			_exit(1);
		if (q.what == 'r') {
			a.error = file_read(folder, q.name, &got);
			a.n = (uint32_t)got.n;
		} else if (q.what == 'x')
			unlinkat(folder, q.name, 0);
		else {
			char *text = xmalloc((size_t)q.n + 1);

			if (!read_all(fd, text, q.n))
				_exit(0);
			a.error = q.what == 'a' ? file_add(folder, q.name,
			    text, q.n) : file_write(folder, q.name, text, q.n);
			if (a.error != 0)
				fprintf(stderr, "bryBrowser: %s: %s\n",
				    q.name, strerror(a.error));
			free(text);
		}
		if (q.what == 'r' || q.what == 'w') {
			answer(fd, &a, -1);
			write_all(fd, got.p, got.n);
		}
		buf_free(&got);
	}
	_exit(0);
}

/* ---- The shelf ---- */

#define SHELF_MOST ((off_t)256 << 20)

struct book { off_t n; time_t used; char name[50]; };

static bool
shelf_name(const char *name, bool whole)
{
	size_t n = strlen(name), i;

	for (i = 0; i < n; i++)
		if (i == 16 ? name[i] != '-' : strchr("0123456789abcdef",
		    name[i]) == NULL)
			return false;
	return whole ? n == 49 : n == 0 || n == 17;
}

static int
by_use(const void *a, const void *b)
{
	const struct book *x = a, *y = b;

	return x->used < y->used ? -1 : x->used > y->used;
}

/* What's there, in bytes. If it's too much, the oldest ones go. */
static off_t
shelf_tidy(int folder, const char *forget)
{
	int fd = openat(folder, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	DIR *d = fd >= 0 ? fdopendir(fd) : NULL;
	struct book *all = NULL;
	struct dirent *e;
	struct stat st;
	off_t sum = 0;
	int n = 0, room = 0, i;

	if (d == NULL) {
		if (fd >= 0)
			close(fd);
		return 0;
	}
	while ((e = readdir(d)) != NULL) {
		if (strcmp(e->d_name, "new") == 0) {	/* a half one */
			unlinkat(folder, "new", 0);
			continue;
		}
		if (!shelf_name(e->d_name, true) || fstatat(folder, e->d_name,
		    &st, AT_SYMLINK_NOFOLLOW) != 0)
			continue;
		if (forget != NULL && strncmp(e->d_name, forget, strlen(
		    forget)) == 0) {
			unlinkat(folder, e->d_name, 0);
			continue;
		}
		if (n == room) {
			room = room > 0 ? room * 2 : 256;
			all = xrealloc(all, sizeof(*all) * (size_t)room);
		}
		all[n].n = st.st_size;
		all[n].used = st.st_mtime;
		/* shelf_name() has counted them. */
		memcpy(all[n++].name, e->d_name, sizeof(all->name));
		sum += st.st_size;
	}
	closedir(d);
	if (sum > SHELF_MOST) {
		qsort(all, (size_t)n, sizeof(*all), by_use);
		for (i = 0; i < n && sum > SHELF_MOST / 4 * 3; i++)
			if (unlinkat(folder, all[i].name, 0) == 0)
				sum -= all[i].n;
	}
	free(all);
	return sum;
}

static bool
shelf_write(int folder, const char *name, const char *data, size_t n)
{
	struct statvfs v;
	int fd;
	bool ok;

	/* Others need the room more. */
	if (fstatvfs(folder, &v) != 0 || (uint64_t)v.f_bavail * v.f_frsize <
	    ((uint64_t)512 << 20) + n)
		return false;
	unlinkat(folder, "new", 0);
	fd = openat(folder, "new", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW |
	    O_CLOEXEC, 0600);
	if (fd < 0)
		return false;
	ok = write_all(fd, data, n);
	ok = close(fd) == 0 && ok && renameat(folder, "new", folder, name) ==
	    0;
	if (!ok)
		unlinkat(folder, "new", 0);
	return ok;
}

static void
keep_shelf(int fd, int folder)
{
	off_t sum = shelf_tidy(folder, NULL);
	struct ask q;
	struct stat st;

	while (read_all(fd, &q, sizeof(q))) {
		q.name[NAME_MOST] = '\0';
		if (!shelf_name(q.name, q.what != 'f') || q.n > FILE_MOST)
			_exit(1);
		if (q.what == 'o') {
			struct answer a = { 0 };
			int file = openat(folder, q.name, O_RDONLY | O_CLOEXEC |
			    O_NOFOLLOW);

			if (file < 0)
				a.error = errno;
			else
				futimens(file, NULL);	/* it's in use */
			answer(fd, &a, file);
			if (file >= 0)
				close(file);
		} else if (q.what == 'n') {
			char *data = xmalloc((size_t)q.n + 1);

			if (!read_all(fd, data, q.n))
				_exit(0);
			if (fstatat(folder, q.name, &st, AT_SYMLINK_NOFOLLOW) !=
			    0)
				st.st_size = 0;
			if (shelf_write(folder, q.name, data, q.n))
				sum += (off_t)q.n - st.st_size;
			free(data);
			if (sum > SHELF_MOST)
				sum = shelf_tidy(folder, NULL);
		} else
			sum = shelf_tidy(folder, q.name);
	}
	_exit(0);
}

/* From here on it can only reach what's in these folders. On bryairBSD that's
 * because it has nothing but those two open, and can't open others. */
static void
settle(const char *one, const char *two)
{
#ifdef __FreeBSD__
	(void)one;
	(void)two;
	if (cap_enter() != 0 && errno != ENOSYS)
		_exit(1);
#else
	fence_folders((const char *const[]){ one, two, NULL });
#endif
}

static int
folder_open(const char *path)
{
	return open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}

/* It needs nothing but these. */
static void
close_others(const int *keep, int n)
{
	int i, k, most = (int)sysconf(_SC_OPEN_MAX);

	for (i = 0; i < (most > 0 && most < 4096 ? most : 4096); i++) {
		for (k = 0; k < n && keep[k] != i; k++)
			;
		if (k == n && i != 2)
			close(i);
	}
}

static void
keep_start(int fd, int listener, int visits, const char *folder,
    const char *downloads)
{
	int at = folder_open(folder), to = folder_open(downloads);

	settle(downloads, folder);
	keep(fd, listener, visits, at, to);
}

static void
shelf_start(const char *home)
{
	const char *cache = getenv("XDG_CACHE_HOME");
	char *path = cache != NULL && *cache == '/' ? xstrdup(cache) : xprintf(
	    "%s/.cache", home), *in;
	int fd[2], folder;
	pid_t pid;

	mkdir(path, 0700);
	in = xprintf("%s/bryBrowser", path);
	mkdir(in, 0700);
	folder = open(in, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
	free(path);
	if (folder < 0) {
		free(in);
		return;
	}
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, fd) == 0) {
		fcntl(fd[0], F_SETFD, FD_CLOEXEC);
		fcntl(fd[1], F_SETFD, FD_CLOEXEC);
		pid = fork();
		if (pid == 0) {
			close_others((int[]){ fd[1], folder }, 2);
			signal(SIGINT, SIG_IGN);
			signal(SIGTERM, SIG_IGN);	/* with the browser */
			signal(SIGHUP, SIG_IGN);
			settle(in, NULL);
			keep_shelf(fd[1], folder);
		}
		close(fd[1]);
		if (pid < 0)
			close(fd[0]);
		else
			shelf_fd = fd[0];
	}
	free(in);
	close(folder);
}

void
keeper_nobody(void)
{
	const struct passwd *pw;
	const struct group *sound;
	gid_t groups[2];
	int n = 1;

	if (geteuid() != 0)
		return;
	pw = getpwnam("nobody");
	if (pw == NULL || pw->pw_uid == 0) {
		fprintf(stderr, "bryBrowser: there's no user named nobody\n");
		exit(1);
	}
	groups[0] = pw->pw_gid;
	/* The speakers belong to these. */
	sound = getgrnam("audio");
	if (sound != NULL && sound->gr_gid != 0)
		groups[n++] = sound->gr_gid;
	if (chdir("/") < 0 || setgroups(n, groups) < 0 ||
	    setgid(pw->pw_gid) < 0 || setuid(pw->pw_uid) < 0 ||
	    setuid(0) == 0 || geteuid() == 0) {
		fprintf(stderr, "bryBrowser: can't give up being root\n");
		exit(1);
	}
}

/* A socket named "open" in this folder. The name of the folder can be longer
 * than an address may be, so it's done from inside. */
static int
door(const char *folder, bool mine)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX, .sun_path = "open" };
	int fd = -1, back = open(".", O_RDONLY | O_CLOEXEC | O_DIRECTORY);

	if (back < 0)
		back = open("/", O_RDONLY | O_CLOEXEC | O_DIRECTORY);
	if (back >= 0 && chdir(folder) == 0) {
		fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
		if (mine)
			unlink("open");
		if (fd >= 0 && (mine ? bind(fd, (struct sockaddr *)&a,
		    sizeof(a)) != 0 || listen(fd, 8) != 0 : connect(fd,
		    (struct sockaddr *)&a, sizeof(a)) != 0)) {
			close(fd);
			fd = -1;
		}
		if (fchdir(back) != 0 && chdir("/") != 0)
			perror("bryBrowser");
	}
	if (back >= 0)
		close(back);
	return fd;
}

/* The browser runs already: tell it what to open. */
static bool
greet(const char *folder, const char *url, const void *data, size_t n)
{
	uint32_t size[2] = { (uint32_t)strlen(url), (uint32_t)n };
	int to = n <= VISIT_MOST ? door(folder, false) : -1;
	struct timeval most = { 5, 0 };
	char said = 0;

	if (to < 0)
		return false;
	setsockopt(to, SOL_SOCKET, SO_RCVTIMEO, &most, sizeof(most));
	if (write_all(to, size, sizeof(size)) && write_all(to, url, size[0]) &&
	    write_all(to, data, n))
		read_all(to, &said, 1);
	close(to);
	return said == 'k';
}

bool
keeper_start(const char *url, const void *data, size_t n, bool private)
{
	const char *home = getenv("HOME"), *config = getenv("XDG_CONFIG_HOME");
	const struct passwd *pw;
	struct rlimit none = { 0, 0 };
	char *folder, *path, *downloads;
	int fd[2], visits[2] = { -1, -1 }, lock, listener = -1, tries;
	bool alone = !private;
	pid_t pid;

	if (home == NULL || *home != '/')
		home = (pw = getpwuid(getuid())) != NULL ? pw->pw_dir : "/";
	home = strcmp(home, "/") == 0 ? "" : home;
	folder = config != NULL && *config == '/' ? xstrdup(config) :
	    xprintf("%s/.config", home);
	mkdir(folder, 0755);
	path = xprintf("%s/bryBrowser", folder);
	free(folder);
	folder = path;
	mkdir(folder, 0700);
	signal(SIGPIPE, SIG_IGN);
	secret = private;
	/* Two that write the same files would undo each other's work. */
	path = xprintf("%s/lock", folder);
	lock = private ? -1 : open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	free(path);
	/* One that has just been closed may still be writing. */
	for (tries = 0; lock >= 0 && flock(lock, LOCK_EX | LOCK_NB) != 0 &&
	    errno == EWOULDBLOCK; tries++) {
		if (greet(folder, url, data, n)) {
			free(folder);
			close(lock);
			return false;
		}
		if (tries == 30) {
			fprintf(stderr, "bryBrowser: it runs already, but "
			    "doesn't answer. This one won't remember "
			    "anything.\n");
			alone = false;
			break;
		}
		usleep(100000);
	}
	if (alone && socketpair(AF_UNIX, SOCK_STREAM, 0, visits) == 0) {
		fcntl(visits[0], F_SETFD, FD_CLOEXEC);
		fcntl(visits[1], F_SETFD, FD_CLOEXEC);
		listener = door(folder, true);
	}
	downloads = xprintf("%s/Downloads", home);
	setrlimit(RLIMIT_CORE, &none);	/* it would have cookies in it */
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, fd) == 0) {
		fcntl(fd[0], F_SETFD, FD_CLOEXEC);
		fcntl(fd[1], F_SETFD, FD_CLOEXEC);
		pid = fork();
		if (pid == 0) {
			close_others((int[]){ fd[1], lock, listener,
			    visits[1] }, 4);
			signal(SIGINT, SIG_IGN);
			signal(SIGTERM, SIG_IGN);	/* with the browser */
			signal(SIGHUP, SIG_IGN);
			mkdir(downloads, 0755);
			if (!alone && !private)
				*folder = '\0';
			keep_start(fd[1], listener, visits[1], folder,
			    downloads);
		}
		close(fd[1]);
		if (pid < 0)
			close(fd[0]);
		else
			link_fd = fd[0];
	}
	if (alone)
		shelf_start(home);
	if (listener >= 0)
		close(listener);
	if (visits[1] >= 0)
		close(visits[1]);
	if (lock >= 0)
		close(lock);
	visit_fd = visits[0];
	free(folder);
	free(downloads);
	keeper_nobody();
	return true;
}

int
keeper_fd(void)
{
	return visit_fd;
}

bool
keeper_visit(char **url, struct buf *data)
{
	uint32_t n[2];

	memset(data, 0, sizeof(*data));
	if (visit_fd < 0)
		return false;
	if (!read_all(visit_fd, n, sizeof(n)) || n[0] > URL_MOST || n[1] >
	    VISIT_MOST) {
		close(visit_fd);
		visit_fd = -1;
		return false;
	}
	*url = xcalloc((size_t)n[0] + 1, 1);
	data->p = xcalloc((size_t)n[1] + 1, 1);
	data->n = n[1];
	data->room = (size_t)n[1] + 1;
	return read_all(visit_fd, *url, n[0]) && read_all(visit_fd, data->p,
	    n[1]);
}

static bool
ask(int *to, const struct ask *q, const void *more, size_t n,
    struct answer *a, int *file)
{
	struct iovec v = { a, sizeof(*a) };
	union {
		struct cmsghdr head;
		char room[CMSG_SPACE(sizeof(int))];
	} c = { 0 };
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control =
	    c.room, .msg_controllen = sizeof(c.room) };
	struct cmsghdr *h;
	ssize_t r;

	*file = -1;
	if (*to < 0 || !write_all(*to, q, sizeof(*q)) || !write_all(*to, more,
	    n)) {
		errno = EPIPE;
		return false;
	}
	while ((r = recvmsg(*to, &m, MSG_CMSG_CLOEXEC)) < 0 && errno == EINTR)
		;
	if (r <= 0 || ((size_t)r < sizeof(*a) && !read_all(*to, (char *)a +
	    r, sizeof(*a) - (size_t)r))) {
		close(*to);
		*to = -1;
		errno = EPIPE;
		return false;
	}
	h = CMSG_FIRSTHDR(&m);
	if (h != NULL && h->cmsg_type == SCM_RIGHTS)
		memcpy(file, CMSG_DATA(h), sizeof(*file));
	errno = a->error;
	return a->error == 0;
}

static bool
file_ask(char what, const char *name, const void *data, size_t n,
    struct answer *a)
{
	struct ask q;
	int file;

	memset(&q, 0, sizeof(q));
	q.what = what;
	snprintf(q.name, sizeof(q.name), "%s", name);
	q.n = (uint32_t)n;
	if (n > FILE_MOST || (secret && !(what == 'r' && shared(name)))) {
		errno = n <= FILE_MOST ? EROFS : EFBIG;
		return false;
	}
	if (what == 'n' || what == 'a' || what == 'x')
		return link_fd >= 0 && write_all(link_fd, &q, sizeof(q)) &&
		    write_all(link_fd, data, n);
	return ask(&link_fd, &q, data, n, a, &file);
}

char *
keeper_read(const char *name, size_t *n)
{
	struct answer a = { 0 };
	bool ok = file_ask('r', name, "", 0, &a);
	char *p;

	*n = 0;
	if (a.n > FILE_MOST + 16384 || (!ok && a.n == 0))
		return NULL;
	p = xcalloc((size_t)a.n + 1, 1);
	if (!read_all(link_fd, p, a.n) || !ok) {
		free(p);
		return NULL;
	}
	*n = a.n;
	return p;
}

bool
keeper_write(const char *name, const void *data, size_t n)
{
	struct answer a;

	return file_ask('w', name, data, n, &a);
}

void
keeper_note(const char *name, const void *data, size_t n)
{
	file_ask('n', name, data, n, NULL);
}

void
keeper_add(const char *name, const void *data, size_t n)
{
	file_ask('a', name, data, n, NULL);
}

void
keeper_remove(const char *name)
{
	file_ask('x', name, "", 0, NULL);
}

int
keeper_download(const char *name, char **got)
{
	struct ask q;
	struct answer a;
	char *clean = keeper_name(name);
	int file;

	memset(&q, 0, sizeof(q));
	q.what = 'd';
	snprintf(q.name, sizeof(q.name), "%s", clean);
	free(clean);
	if (!ask(&link_fd, &q, "", 0, &a, &file) || file < 0)
		return -1;
	a.name[NAME_MOST] = '\0';
	*got = xstrdup(a.name);
	return file;
}

void
keeper_download_end(const char *name, bool all)
{
	struct ask q;

	memset(&q, 0, sizeof(q));
	q.what = all ? 'e' : 'c';
	snprintf(q.name, sizeof(q.name), "%s", name);
	if (link_fd >= 0)
		write_all(link_fd, &q, sizeof(q));
}

int
keeper_shelf_open(const char *name)
{
	struct ask q;
	struct answer a;
	int file;

	if (shelf_fd < 0)
		return -1;
	memset(&q, 0, sizeof(q));
	q.what = 'o';
	snprintf(q.name, sizeof(q.name), "%s", name);
	ask(&shelf_fd, &q, "", 0, &a, &file);
	return file;
}

static void
shelf_say(char what, const char *name, const void *data, size_t n)
{
	struct ask q;

	if (shelf_fd < 0 || n > FILE_MOST)
		return;
	memset(&q, 0, sizeof(q));
	q.what = what;
	snprintf(q.name, sizeof(q.name), "%s", name);
	q.n = (uint32_t)n;
	if (!write_all(shelf_fd, &q, sizeof(q)) || !write_all(shelf_fd, data,
	    n)) {
		close(shelf_fd);
		shelf_fd = -1;
	}
}

void
keeper_shelf_put(const char *name, const void *data, size_t n)
{
	shelf_say('n', name, data, n);
}

void
keeper_shelf_forget(const char *start)
{
	shelf_say('f', start, "", 0);
}
