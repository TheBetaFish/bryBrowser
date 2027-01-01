/* SPDX-License-Identifier: 0BSD */
#include "hands.h"
#include "fence.h"
#include "keeper.h"

#ifdef __FreeBSD__
#include <sys/types.h>
#include <sys/sysctl.h>
#endif
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { TEXT_MOST = 1 << 20, DATA_MOST = 200 * 1024 * 1024 };

/* What the window asks. Two pieces of bytes follow. */
struct plea {
	char what;		/* 'f' a file, 's' the speakers, 'p' a private
				 * window, 'l' print */
	uint32_t n, more;
};

/* The one that opens files, and the one that starts programs */
static struct hand { int fd; pthread_mutex_t lock; } files = { -1,
    PTHREAD_MUTEX_INITIALIZER }, programs = { -1, PTHREAD_MUTEX_INITIALIZER };
static char self[4096];		/* the browser's own file, or "" */

/* ---- Files ---- */

static bool
hidden(const char *path)
{
	return strstr(path, "/.") != NULL;
}

bool
hands_beside(const char *page, const char *path)
{
	const char *end = strrchr(page, '/');
	size_t n;

	if (*page != '/' || *path != '/')
		return false;
	n = (size_t)(end - page) + 1;
	/* This leaves out "/../", too. */
	return strncmp(page, path, n) == 0 && !hidden(path + n - 1);
}

static int
open_here(const char *path, const char *page, char **why)
{
	static const char *const not[] = { "/proc/", "/sys/", "/dev/", "/run/",
	    "/var/run/", "/compat/" };
	char real[PATH_MAX], around[PATH_MAX];
	const char *say = NULL;
	struct stat st;
	int fd = -1, i;

	*why = NULL;
	/* A link can lead anywhere, so it's about where that ends. */
	if (*path != '/' || realpath(path, real) == NULL)
		say = *path != '/' ? "it isn't a file" : strerror(errno);
	else if (page != NULL && (realpath(page, around) == NULL ||
	    !hands_beside(around, real)))
		say = "it isn't in the folder of the page that wants it";
	else if (page == NULL && hidden(real))
		say = "it's hidden, and those often hold keys and passwords";
	for (i = 0; say == NULL && i < COUNT(not); i++)
		if (strncmp(real, not[i], strlen(not[i])) == 0)
			say = "it belongs to the system";
	if (say == NULL) {
		/* Not to wait for a pipe or a device. */
		fd = open(real, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW |
		    O_NOCTTY);
		if (fd < 0)
			say = strerror(errno);
		else if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
			close(fd);
			fd = -1;
			say = S_ISDIR(st.st_mode) ? "it's a folder" :
			    "it isn't a file";
		}
	}
	if (fd < 0)
		*why = xprintf("%s can't be opened: %s.", path, say);
	return fd;
}

/* ---- Programs ---- */

/* Where this program is. Asked early, as it can be replaced while it runs */
static void
self_find(void)
{
#ifdef __FreeBSD__
	int what[] = { CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1 };
	size_t n = sizeof(self);

	if (sysctl(what, 4, self, &n, NULL, 0) != 0)
		self[0] = '\0';
#else
	ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);

	self[n > 0 ? n : 0] = '\0';
#endif
}

/* The two that a program of its own needs: nothing to read, nowhere to write */
static void
quiet(void)
{
	int fd = open("/dev/null", O_RDWR);
	sigset_t none;

	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);
	if (fd >= 0) {
		dup2(fd, 0);
		dup2(fd, 1);
		if (fd > 1)
			close(fd);
	}
	signal(SIGINT, SIG_DFL);
	signal(SIGTERM, SIG_DFL);
	signal(SIGHUP, SIG_DFL);
	signal(SIGPIPE, SIG_DFL);
}

/* Another browser, that keeps nothing. The address isn't an argument, as
 * everybody can see those. */
static void
private_start(const char *url)
{
	pid_t pid;

	if (self[0] == '\0' || (*url != '\0' && !starts(url, "http:") &&
	    !starts(url, "https:")))
		return;
	pid = fork();
	if (pid == 0) {
		if (fork() != 0)	/* so that nobody has to wait for it */
			_exit(0);
		quiet();
		setenv(HANDS_URL, url, 1);
		execl(self, "bryBrowser", "-p", (char *)NULL);
		_exit(1);
	}
	while (pid > 0 && waitpid(pid, NULL, 0) < 0 && errno == EINTR)
		;
}

/* CUPS has this, and bryairBSD gets it from a package. */
static const char *
printer(void)
{
	static const char *const all[] = { "/usr/bin/lp", "/usr/local/bin/lp",
	    "/bin/lp" };
	int i;

	for (i = 0; i < COUNT(all); i++)
		if (access(all[i], X_OK) == 0)
			return all[i];
	return NULL;
}

bool
hands_prints(void)
{
	return printer() != NULL;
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

static void
print(const char *title, const char *data, size_t n)
{
	const char *with = printer();
	int fd[2];
	pid_t pid = with != NULL ? fork() : -1;

	if (pid == 0) {
		if (fork() != 0)
			_exit(0);
		signal(SIGPIPE, SIG_DFL);
		quiet();
		if (pipe(fd) != 0)
			_exit(1);
		if (fork() == 0) {
			dup2(fd[0], 0);
			if (fd[0] != 0)
				close(fd[0]);
			close(fd[1]);
			execl(with, "lp", "-t", title, "-", (char *)NULL);
			_exit(1);
		}
		close(fd[0]);
		write_all(fd[1], data, n);
		_exit(0);
	}
	while (pid > 0 && waitpid(pid, NULL, 0) < 0 && errno == EINTR)
		;
}

/* The system's own program gets the sound through a pipe: there are several ways
 * that systems play it, and each has one of these. It ends with the pipe. */
static int
speaker(void)
{
#ifdef __FreeBSD__
	return -1;			/* there's /dev/dsp */
#else
	static const char *const all[][8] = {
		{ "/usr/bin/pacat", "--raw", "--format=float32ne",
		    "--rate=48000", "--channels=2", "--latency-msec=50",
		    "--client-name=bryBrowser" },
		{ "/usr/bin/aplay", "-q", "-traw", "-fFLOAT_LE", "-r48000",
		    "-c2", "-B80000" },
		{ "/usr/bin/pw-cat", "--playback", "--raw", "--format=f32",
		    "--rate=48000", "--channels=2", "--latency=50ms", "-" },
	};
	static pid_t child = -1;
	const char *own = getenv("BRYBROWSER_SOUND"), *args[9] = { NULL };
	int fd[2], i, k;

	/* The last one has played the rest; or it hangs. */
	for (i = 0; child > 0 && i < 50 && waitpid(child, NULL, WNOHANG) == 0;
	    i++)
		usleep(10000);
	if (child > 0 && i == 50) {
		kill(child, SIGKILL);
		waitpid(child, NULL, 0);
	}
	child = -1;
	if (own != NULL)
		args[0] = own;
	else {
		for (i = 0; i < COUNT(all) && access(all[i][0], X_OK) != 0; i++)
			;
		if (i == COUNT(all))
			return -1;
		for (k = 0; k < 8; k++)
			args[k] = all[i][k];
	}
	if (pipe2(fd, O_CLOEXEC) != 0)
		return -1;
#ifdef F_SETPIPE_SZ
	/* What waits in there comes late. */
	fcntl(fd[1], F_SETPIPE_SZ, 4096);
#endif
	child = fork();
	if (child == 0) {
		quiet();
		dup2(fd[0], 0);
		k = open("/dev/null", O_WRONLY);
		if (k >= 0)
			dup2(k, 2);
		execv(args[0], (char *const *)(uintptr_t)args);
		_exit(1);
	}
	close(fd[0]);
	if (child < 0) {
		close(fd[1]);
		return -1;
	}
	return fd[1];
#endif
}

/* ---- The helper ---- */

/* The answer: a text that says why not, or "" and the file */
static void
answer(int to, int file, const char *why)
{
	uint32_t n = why != NULL ? (uint32_t)strlen(why) : 0;
	struct iovec v = { &n, sizeof(n) };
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
	while (sendmsg(to, &m, 0) < 0 && errno == EINTR)
		;
	write_all(to, why, n);
}

static void
serve(int from, bool reads)
{
	struct plea q;

	while (read_all(from, &q, sizeof(q))) {
		char *text, *data, *why = NULL;
		int fd = -1;

		if (q.n > TEXT_MOST || q.more > DATA_MOST)
			_exit(1);
		text = xcalloc((size_t)q.n + 1, 1);
		data = xcalloc((size_t)q.more + 1, 1);
		if (!read_all(from, text, q.n) || !read_all(from, data, q.more))
			_exit(0);
		if (reads != (q.what == 'f'))
			_exit(1);
		switch (q.what) {
		case 'f':
			fd = open_here(text, q.more > 0 ? data : NULL, &why);
			answer(from, fd, why);
			break;
		case 's':
			fd = speaker();
			answer(from, fd, NULL);
			break;
		case 'p':
			private_start(text);
			break;
		case 'l':
			print(text, data, q.more);
			break;
		default:
			_exit(1);
		}
		if (fd >= 0)
			close(fd);
		free(why);
		free(text);
		free(data);
	}
	_exit(0);
}

static void
hand_start(struct hand *h, bool reads, bool nobody)
{
	int fd[2], i, most = (int)sysconf(_SC_OPEN_MAX);
	pid_t pid;

	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fd) != 0)
		return;
	pid = fork();
	if (pid == 0) {
		for (i = 0; i < (most > 0 && most < 4096 ? most : 4096); i++)
			if (i != fd[1] && i != 2)
				close(i);
		/* Programs that it starts shouldn't get it as their input. */
		while ((i = open("/dev/null", O_RDWR | O_CLOEXEC)) >= 0 && i <
		    2)
			;
		signal(SIGINT, SIG_IGN);
		signal(SIGTERM, SIG_IGN);	/* with the browser */
		signal(SIGHUP, SIG_IGN);
		signal(SIGPIPE, SIG_IGN);
		if (reads && nobody)
			keeper_nobody();
		if (reads)
			fence_reader();
		serve(fd[1], reads);
	}
	close(fd[1]);
	if (pid < 0)
		close(fd[0]);
	else
		h->fd = fd[0];
}

void
hands_start(bool nobody)
{
	self_find();
	hand_start(&files, true, nobody);
	hand_start(&programs, false, nobody);
}

/* ---- The window's side ---- */

static bool
beg(struct hand *h, char what, const char *text, const void *data, size_t more)
{
	struct plea q;

	if (h->fd < 0 || strlen(text) > TEXT_MOST || more > DATA_MOST)
		return false;
	memset(&q, 0, sizeof(q));
	q.what = what;
	q.n = (uint32_t)strlen(text);
	q.more = (uint32_t)more;
	return write_all(h->fd, &q, sizeof(q)) && write_all(h->fd, text, q.n) &&
	    write_all(h->fd, data, more);
}

/* And wait for the file. */
static int
beg_file(struct hand *hand, char what, const char *text, const char *data, char **why)
{
	uint32_t n = 0;
	struct iovec v = { &n, sizeof(n) };
	union {
		struct cmsghdr head;
		char room[CMSG_SPACE(sizeof(int))];
	} c = { 0 };
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control =
	    c.room, .msg_controllen = sizeof(c.room) };
	struct cmsghdr *h;
	int file = -1;
	ssize_t r = 0;

	pthread_mutex_lock(&hand->lock);
	if (beg(hand, what, text, data, strlen(data)))
		while ((r = recvmsg(hand->fd, &m, MSG_CMSG_CLOEXEC |
		    MSG_WAITALL)) < 0 && errno == EINTR)
			;
	if (r == sizeof(n)) {
		h = CMSG_FIRSTHDR(&m);
		if (h != NULL && h->cmsg_type == SCM_RIGHTS)
			memcpy(&file, CMSG_DATA(h), sizeof(file));
		if (n > 0 && n <= TEXT_MOST) {
			char *text = xcalloc((size_t)n + 1, 1);

			if (read_all(hand->fd, text, n) && why != NULL)
				*why = text;
			else
				free(text);
		}
	}
	pthread_mutex_unlock(&hand->lock);
	return file;
}

int
hands_open(const char *path, const char *page, char **why)
{
	int fd;

	*why = NULL;
	if (files.fd < 0)
		return open_here(path, page, why);
	fd = beg_file(&files, 'f', path, page != NULL ? page : "", why);
	if (fd < 0 && *why == NULL)
		*why = xstrdup("Files can't be opened any more. Start the "
		    "browser again.");
	return fd;
}

int
hands_speaker(void)
{
	return programs.fd < 0 ? speaker() : beg_file(&programs, 's', "", "", NULL);
}

void
hands_private(const char *url)
{
	pthread_mutex_lock(&programs.lock);
	beg(&programs, 'p', url, "", 0);
	pthread_mutex_unlock(&programs.lock);
}

bool
hands_print(const char *title, const void *data, size_t n)
{
	char *name = keeper_name(title);
	bool ok;

	pthread_mutex_lock(&programs.lock);
	ok = beg(&programs, 'l', name, data, n);
	pthread_mutex_unlock(&programs.lock);
	free(name);
	return ok;
}
