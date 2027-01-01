/* SPDX-License-Identifier: 0BSD */
/* Tries what the browser's own processes must not be able to do, and which files
 * it opens. */
#include "../src/fence.h"
#include "../src/hands.h"

#include <sys/ptrace.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int bad, n;

static void
ok(bool fine, const char *what)
{
	n++;
	if (!fine) {
		printf("not ok: %s\n", what);
		bad++;
	}
}

#ifdef __linux__
static bool
reads(const char *path)
{
	int fd = open(path, O_RDONLY);

	if (fd >= 0)
		close(fd);
	return fd >= 0;
}

static bool
makes(const char *path)
{
	int fd = open(path, O_WRONLY | O_CREAT, 0600);

	if (fd >= 0) {
		close(fd);
		unlink(path);
	}
	return fd >= 0;
}

static void *
nothing(void *arg)
{
	return arg;
}

/* In a process of its own, as it can't be taken back */
static void
alone(void (*what)(void))
{
	int status = 1;
	pid_t pid;

	fflush(stdout);
	pid = fork();
	if (pid == 0) {
		bad = n = 0;
		what();
		fflush(stdout);
		_exit(bad > 0 ? 200 : n);
	}
	waitpid(pid, &status, 0);
	if (!WIFEXITED(status) || WEXITSTATUS(status) == 200 ||
	    WEXITSTATUS(status) == 0) {
		printf("not ok: something could be started, or it crashed\n");
		bad++;
	}
	else
		n += WEXITSTATUS(status);
}

static void
start_something(const char *who)
{
	char what[100];
	char *const none[] = { NULL };
	pid_t pid = fork();

	snprintf(what, sizeof(what), "%s can make a process", who);
	if (pid == 0)
		_exit(0);
	ok(pid < 0, what);
	snprintf(what, sizeof(what), "%s can run a program", who);
	execve("/bin/sh", none, none);
	ok(true, what);
}

static void
window(void)
{
	pthread_t t;
	char *why;
	int fd;

	hands_start(false);
	ok(fence_window(NULL), "the window has no fence");
	ok(!reads("tests/fence/page.html"), "the window reads files");
	ok(!reads("/root/.profile") && !reads("/proc/self/environ"),
	    "the window reads others' files");
	ok(!makes("tests/fence/made") && !makes("/tmp/bryBrowser.made"),
	    "the window makes files");
	ok(unlink("tests/fence/page.html") != 0, "the window removes files");
	ok(open("/etc/hosts", O_WRONLY) < 0, "the window writes to /etc");
	ok(kill(getppid(), 0) != 0, "the window can signal others");
	ok(reads("/etc/passwd"), "the window can't read /etc");
	ok(pthread_create(&t, NULL, nothing, NULL) == 0,
	    "the window can't make a thread");
	ok(ptrace(PTRACE_TRACEME, 0, NULL, 0) < 0, "the window can ptrace");
	/* But it can ask for a file. */
	fd = hands_open("/usr/bin/env", NULL, &why);
	ok(fd >= 0 && write(fd, "x", 1) < 0, "the window can't ask for a file");
	fd = hands_open("/root/.profile", NULL, &why);
	ok(fd < 0 && why != NULL, "the window gets hidden files");
	start_something("the window");
}

static void
reader(void)
{
	ok(fence_reader(), "the reader has no fence");
	ok(reads("/etc/passwd"), "the reader can't read");
	ok(!makes("tests/fence/made") && !makes("/tmp/bryBrowser.made") &&
	    open("tests/fence/page.html", O_WRONLY) < 0 && unlink(
	    "tests/fence/page.html") != 0, "the reader writes");
	start_something("the reader");
}

static void
folder(void)
{
	ok(fence_folders((const char *const[]){ "tests/fence/page_files",
	    NULL }), "a helper has no fence");
	ok(makes("tests/fence/page_files/made"), "a helper can't write");
	ok(!makes("tests/fence/made"), "a helper writes elsewhere");
	ok(!reads("tests/fence/page.html") && !reads("/etc/passwd"),
	    "a helper reads elsewhere");
	start_something("a helper");
}

static void
nursery(void)
{
	pid_t pid;

	ok(fence_nursery(), "the nursery has no fence");
	ok(!reads("/etc/passwd") && !reads("tests/fence/page.html"),
	    "the nursery reads files");
	ok(!makes("/tmp/bryBrowser.made"), "the nursery makes files");
	pid = fork();
	if (pid == 0)
		_exit(0);
	ok(pid > 0, "the nursery can't make pages");
}
#endif

static void
file(const char *here, const char *name, const char *page, bool want)
{
	char *path = *name == '/' ? xstrdup(name) : xprintf("%s/%s", here,
	    name), *from = page != NULL ? xprintf("%s/%s", here, page) : NULL,
	    *why, *what;
	int fd = hands_open(path, from, &why);

	what = xprintf("%s %s opened%s%s", name, want ? "isn't" : "is", page !=
	    NULL ? " for " : "", page != NULL ? page : "");
	ok((fd >= 0) == want && (fd >= 0) == (why == NULL), what);
	if (fd >= 0)
		close(fd);
	free(what);
	free(why);
	free(path);
	free(from);
}

int
main(void)
{
	char *at = realpath("tests/fence", NULL);

	if (at == NULL) {
		printf("not ok: tests/fence isn't there\n");
		return 1;
	}
	ok(symlink("/etc/passwd", "tests/fence/page_files/link.png") == 0 &&
	    symlink("/etc", "tests/fence/page_files/etc") == 0 && mkfifo(
	    "tests/fence/page_files/pipe.png", 0600) == 0, "making things");
	mkdir("tests/fence/.keys", 0700);
	close(open("tests/fence/.keys/id", O_WRONLY | O_CREAT, 0600));
	close(open("tests/fence/page_files/.hidden", O_WRONLY | O_CREAT,
	    0600));

	/* What the user wants to see */
	file(at, "page.html", NULL, true);
	file(at, "page_files/a.css", NULL, true);
	file(at, "/etc/hosts", NULL, true);
	file(at, ".keys/id", NULL, false);
	file(at, "page_files/../.keys/id", NULL, false);
	file(at, "page_files", NULL, false);
	file(at, "page_files/pipe.png", NULL, false);
	file(at, "nothing.html", NULL, false);
	file(at, "/dev/null", NULL, false);
	file(at, "/dev/zero", NULL, false);
	file(at, "/proc/self/environ", NULL, false);
	file(at, "/proc/self/mem", NULL, false);
	/* That's the same file, where there is a /proc. */
	file(at, "/proc/self/root/etc/passwd", NULL, access(
	    "/proc/self/root/etc/passwd", R_OK) == 0);
	/* What a page wants */
	file(at, "page_files/a.css", "page.html", true);
	file(at, "page.html", "page.html", true);
	file(at, "page_files/../page.html", "page.html", true);
	file(at, "page.html", "page_files/inner.html", false);
	file(at, "page_files/../page.html", "page_files/inner.html", false);
	file(at, "page_files/link.png", "page.html", false);
	file(at, "page_files/etc/passwd", "page.html", false);
	file(at, "page_files/pipe.png", "page.html", false);
	file(at, "page_files/.hidden", "page.html", false);
	file(at, ".keys/id", "page.html", false);
	file(at, "/etc/passwd", "page.html", false);
	file(at, "/etc/passwd", "nothing.html", false);
	file(at, "../lock.c", "page.html", false);
	ok(!hands_beside("/home/a/x.html", "/home/ab/y"), "/home/ab");
	ok(!hands_beside("/home/a/x.html", "/home/a/../b"), "..");
	ok(!hands_beside("x.html", "/y") && !hands_beside("/x", "y"), "bare");
	ok(hands_beside("/home/a/x.html", "/home/a/b/c..d"), "c..d");

#ifdef __linux__
	alone(window);
	alone(reader);
	alone(folder);
	alone(nursery);
#endif
	unlink("tests/fence/page_files/link.png");
	unlink("tests/fence/page_files/etc");
	unlink("tests/fence/page_files/pipe.png");
	unlink("tests/fence/page_files/.hidden");
	unlink("tests/fence/.keys/id");
	rmdir("tests/fence/.keys");
	free(at);
	printf("%d things about files tried, %d wrong\n", n, bad);
	return bad > 0;
}
