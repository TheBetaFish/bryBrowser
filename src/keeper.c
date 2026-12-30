/* SPDX-License-Identifier: 0BSD */
#include "keeper.h"

#include <sys/file.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>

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
				 * without one, 'x' remove */
	char name[NAME_MOST + 1];
	uint32_t n;		/* how many bytes follow */
};

struct answer {
	int error;
	char name[NAME_MOST + 1];
	uint32_t n;
};

static int link_fd = -1, visit_fd = -1;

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

/* The names that the browser may use. */
static bool
known(const char *name)
{
	static const char *const names[] = { "bookmarks", "cookies", "history",
	    "tabs", "settings", "sites", "data" };
	int i;

	for (i = 0; i < COUNT(names); i++)
		if (strcmp(name, names[i]) == 0)
			return true;
	return (strncmp(name, "site-", 5) == 0 || strncmp(name, "data-", 5) ==
	    0) && strlen(name) == 37 &&
	    strspn(name + 5, "0123456789abcdef") == 32;
}

/* The old file is there until the new one is complete. */
static int
file_write(const char *path, const char *data, size_t n)
{
	char *other = xprintf("%s.new", path);
	int fd, e = 0;

	unlink(other);
	fd = open(other, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
	if (fd < 0)
		e = errno;
	else {
		if (!write_all(fd, data, n) || fsync(fd) < 0)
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

static int
file_add(const char *path, const char *data, size_t n)
{
	int fd = open(path, O_WRONLY | O_APPEND | O_CLOEXEC | O_NOFOLLOW), e =
	    0;

	if (fd < 0)
		return errno;
	if (!write_all(fd, data, n))
		e = errno;
	close(fd);
	return e;
}

static int
file_read(const char *path, struct buf *b)
{
	char part[16384];
	ssize_t n;
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW), e = 0;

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

static void
keep(int fd, int listener, int visits, const char *folder,
    const char *downloads)
{
	struct ask q;

	for (;;) {
		struct pollfd p[2] = { { fd, POLLIN, 0 }, { listener, POLLIN,
		    0 } };
		struct answer a;
		struct buf got = { 0 };
		char *path;
		int file = -1;

		if (poll(p, listener >= 0 ? 2 : 1, -1) < 0)
			continue;
		if (listener >= 0 && p[1].revents != 0)
			visitor(listener, visits);
		if (p[0].revents == 0)
			continue;
		if (!read_all(fd, &q, sizeof(q)))
			break;
		memset(&a, 0, sizeof(a));
		q.name[NAME_MOST] = '\0';
		if (q.what == 'd') {
			memcpy(a.name, q.name, sizeof(a.name));
			file = new_file(downloads, a.name);
			a.error = file < 0 ? errno : 0;
			answer(fd, &a, file);
			if (file >= 0)
				close(file);
			continue;
		}
		if (!known(q.name) || q.n > FILE_MOST)
			_exit(1);
		path = xprintf("%s/%s", folder, q.name);
		if (q.what == 'r') {
			a.error = file_read(path, &got);
			a.n = (uint32_t)got.n;
		} else if (q.what == 'x')
			unlink(path);
		else {
			char *text = xmalloc((size_t)q.n + 1);

			if (!read_all(fd, text, q.n))
				_exit(0);
			a.error = q.what == 'a' ? file_add(path, text, q.n) :
			    file_write(path, text, q.n);
			if (a.error != 0)
				fprintf(stderr, "bryBrowser: %s: %s\n", path,
				    strerror(a.error));
			free(text);
		}
		if (q.what == 'r' || q.what == 'w') {
			answer(fd, &a, -1);
			write_all(fd, got.p, got.n);
		}
		buf_free(&got);
		free(path);
	}
	_exit(0);
}

void
keeper_nobody(void)
{
	const struct passwd *pw;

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
keeper_start(const char *url, const void *data, size_t n)
{
	const char *home = getenv("HOME"), *config = getenv("XDG_CONFIG_HOME");
	const struct passwd *pw;
	struct rlimit none = { 0, 0 };
	char *folder, *path, *downloads;
	int fd[2], visits[2] = { -1, -1 }, lock, listener = -1, tries;
	bool alone = true;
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
	/* Two that write the same files would undo each other's work. */
	path = xprintf("%s/lock", folder);
	lock = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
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
			int i, most = (int)sysconf(_SC_OPEN_MAX);

			/* It needs nothing but its end of the lines. */
			for (i = 0; i < (most > 0 && most < 4096 ? most :
			    4096); i++)
				if (i != fd[1] && i != 2 && i != lock && i !=
				    listener && i != visits[1])
					close(i);
			signal(SIGINT, SIG_IGN);
			signal(SIGTERM, SIG_IGN);	/* with the browser */
			signal(SIGHUP, SIG_IGN);
			keep(fd[1], listener, visits[1], alone ? folder :
			    "/nonexistent", downloads);
		}
		close(fd[1]);
		if (pid < 0)
			close(fd[0]);
		else
			link_fd = fd[0];
	}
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
	if (n > FILE_MOST) {
		errno = EFBIG;
		return false;
	}
	if (what == 'n' || what == 'a' || what == 'x')
		return link_fd >= 0 && write_all(link_fd, &q, sizeof(q)) &&
		    write_all(link_fd, data, n);
	return ask(&q, data, n, a, &file);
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
