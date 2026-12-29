/* SPDX-License-Identifier: 0BSD */
#include "keeper.h"

#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { MARKS_MOST = 4 * 1024 * 1024, NAME_MOST = 200 };

/* What the browser asks. The answer has a file for downloads. */
struct ask {
	char what;		/* 'm' for bookmarks, 'd' for a download */
	char name[NAME_MOST + 1];
	uint32_t n;		/* of bookmarks: how many bytes follow */
};

struct answer {
	int error;
	char name[NAME_MOST + 1];
};

static int link_fd = -1;
static char *marks;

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
new_file(const char *folder, char *name)
{
	char *given = keeper_name(name), *dot = strrchr(given, '.'), *path;
	int i, fd = -1, stem;

	/* "a.tar.gz" stays whole. */
	if (dot != NULL && dot - given > 4 && strncmp(dot - 4, ".tar", 4) == 0)
		dot -= 4;
	stem = dot != NULL && dot != given ? (int)(dot - given) :
	    (int)strlen(given);
	mkdir(folder, 0755);
	for (i = 1; i < 1000; i++) {
		if (i == 1)
			snprintf(name, NAME_MOST, "%s", given);
		else
			snprintf(name, NAME_MOST, "%.*s (%d)%s", stem, given,
			    i, given + stem);
		path = xprintf("%s/%s", folder, name);
		fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW |
		    O_CLOEXEC, 0644);
		free(path);
		if (fd >= 0 || errno != EEXIST)
			break;
	}
	i = errno;
	free(given);
	errno = i;
	return fd;
}

static int
marks_write(const char *path, const char *text, size_t n)
{
	char *other = xprintf("%s.new", path);
	int fd, e = 0;

	unlink(other);
	fd = open(other, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
	if (fd < 0)
		e = errno;
	else {
		if (!write_all(fd, text, n) || fsync(fd) < 0)
			e = errno;
		close(fd);
		if (e == 0 && rename(other, path) < 0)
			e = errno;
		if (e != 0)
			unlink(other);
	}
	free(other);
	return e;
}

static void
keep(int fd, const char *path, const char *folder)
{
	struct ask q;

	while (read_all(fd, &q, sizeof(q))) {
		struct answer a = { 0 };
		int file = -1;

		q.name[NAME_MOST] = '\0';
		if (q.what == 'd') {
			memcpy(a.name, q.name, sizeof(a.name));
			file = new_file(folder, a.name);
			a.error = file < 0 ? errno : 0;
		} else if (q.what == 'm' && q.n <= MARKS_MOST) {
			char *text = xmalloc((size_t)q.n + 1);

			if (!read_all(fd, text, q.n))
				_exit(0);
			a.error = marks_write(path, text, q.n);
			free(text);
		} else
			_exit(1);
		answer(fd, &a, file);
		if (file >= 0)
			close(file);
	}
	_exit(0);
}

static char *
file_read(const char *path)
{
	struct buf b = { 0 };
	char part[8192];
	ssize_t n;
	int fd = open(path, O_RDONLY | O_CLOEXEC);

	buf_add(&b, "", 0);
	while (fd >= 0 && b.n < MARKS_MOST && (n = read(fd, part,
	    sizeof(part))) > 0)
		buf_add(&b, part, (size_t)n);
	if (fd >= 0)
		close(fd);
	return b.p;
}

void
keeper_start(void)
{
	const char *home = getenv("HOME"), *config = getenv("XDG_CONFIG_HOME");
	const struct passwd *pw;
	struct rlimit none = { 0, 0 };
	char *folder, *path, *downloads;
	int fd[2];
	pid_t pid;

	if (home == NULL || *home != '/')
		home = (pw = getpwuid(getuid())) != NULL ? pw->pw_dir : "/";
	home = strcmp(home, "/") == 0 ? "" : home;
	folder = config != NULL && *config == '/' ? xstrdup(config) :
	    xprintf("%s/.config", home);
	mkdir(folder, 0755);
	path = xprintf("%s/bryBrowser", folder);
	mkdir(path, 0700);
	free(folder);
	folder = path;
	path = xprintf("%s/bookmarks", folder);
	downloads = xprintf("%s/Downloads", home);
	marks = file_read(path);
	setrlimit(RLIMIT_CORE, &none);	/* it would have cookies in it */
	signal(SIGPIPE, SIG_IGN);
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, fd) == 0) {
		fcntl(fd[0], F_SETFD, FD_CLOEXEC);
		fcntl(fd[1], F_SETFD, FD_CLOEXEC);
		pid = fork();
		if (pid == 0) {
			int i, most = (int)sysconf(_SC_OPEN_MAX);

			/* It needs nothing but its end of the line. */
			for (i = 0; i < (most > 0 && most < 4096 ? most :
			    4096); i++)
				if (i != fd[1] && i != 2)
					close(i);
			signal(SIGINT, SIG_IGN);
			keep(fd[1], path, downloads);
		}
		close(fd[1]);
		if (pid < 0)
			close(fd[0]);
		else
			link_fd = fd[0];
	}
	free(path);
	free(folder);
	free(downloads);
	if (geteuid() != 0)
		return;
	pw = getpwnam("nobody");
	if (pw == NULL || pw->pw_uid == 0) {
		fprintf(stderr, "bryBrowser: there's no user named nobody\n");
		exit(1);
	}
	if (chdir("/") < 0 || setgroups(1, &pw->pw_gid) < 0 ||
	    setgid(pw->pw_gid) < 0 || setuid(pw->pw_uid) < 0 ||
	    setuid(0) == 0 || geteuid() == 0) {
		fprintf(stderr, "bryBrowser: can't give up being root\n");
		exit(1);
	}
}

char *
keeper_marks(void)
{
	return xstrdup(marks != NULL ? marks : "");
}

static bool
ask(const struct ask *q, const void *more, size_t n, struct answer *a,
    int *file)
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
	if (link_fd < 0 || !write_all(link_fd, q, sizeof(*q)) ||
	    !write_all(link_fd, more, n)) {
		errno = EPIPE;
		return false;
	}
	while ((r = recvmsg(link_fd, &m, 0)) < 0 && errno == EINTR)
		;
	if (r <= 0 || ((size_t)r < sizeof(*a) && !read_all(link_fd, (char *)a +
	    r, sizeof(*a) - (size_t)r))) {
		close(link_fd);
		link_fd = -1;
		errno = EPIPE;
		return false;
	}
	h = CMSG_FIRSTHDR(&m);
	if (h != NULL && h->cmsg_type == SCM_RIGHTS)
		memcpy(file, CMSG_DATA(h), sizeof(*file));
	errno = a->error;
	return a->error == 0;
}

bool
keeper_save_marks(const char *text)
{
	struct ask q;
	struct answer a;
	int file;

	memset(&q, 0, sizeof(q));
	q.what = 'm';
	q.n = (uint32_t)strlen(text);
	if (q.n > MARKS_MOST) {
		errno = EFBIG;
		return false;
	}
	return ask(&q, text, q.n, &a, &file);
}

char *
keeper_download(const char *name, const void *data, size_t n)
{
	struct ask q;
	struct answer a;
	char *clean = keeper_name(name);
	int file, e = 0;

	memset(&q, 0, sizeof(q));
	q.what = 'd';
	snprintf(q.name, sizeof(q.name), "%s", clean);
	free(clean);
	if (!ask(&q, "", 0, &a, &file) || file < 0)
		return NULL;
	if (!write_all(file, data, n))
		e = errno;
	if (close(file) < 0 && e == 0)
		e = errno;
	if (e != 0) {
		errno = e;
		return NULL;
	}
	a.name[NAME_MOST] = '\0';
	return xstrdup(a.name);
}
