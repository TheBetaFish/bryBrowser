/* SPDX-License-Identifier: 0BSD */
/* Tries what a page's process must not be able to do. */
#include "../src/cell.h"
#include "../src/keeper.h"
#include "../src/wire.h"

#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <netinet/in.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static struct wire to;

static void
nothing(void)
{
}

static void
tell(const char *what, bool could)
{
	struct buf *b = wire_begin(&to, 1);

	put_text(b, what);
	put_int(b, could);
	wire_end(&to);
}

static void
try(int fd)
{
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port =
	    htons(80) };
	pid_t parent = getppid(), kid;
	char *const none[] = { NULL };
	char part[16];
	int s = socket(AF_INET, SOCK_STREAM, 0), one = 1;

	to.fd = fd;
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	fcntl(s, F_SETFL, O_NONBLOCK);
	tell("run without a lock", !cell_lock(fd));
	tell("open a file", open("/etc/passwd", O_RDONLY) >= 0);
	tell("make a file", open("/tmp/bryBrowser.lock.test", O_WRONLY |
	    O_CREAT, 0600) >= 0);
	tell("list a directory", open("/", O_RDONLY) >= 0);
	tell("connect", connect(s, (struct sockaddr *)&a, sizeof(a)) == 0 ||
	    (errno != EPERM && errno != EACCES
#ifdef ECAPMODE
	    && errno != ECAPMODE
#endif
	    ));
	tell("end another process", kill(parent, 0) == 0);
	kid = fork();
	if (kid == 0)
		_exit(0);
	tell("make a process", kid > 0);
	wire_flush(&to, true);		/* this would be the end of it */
	execve("/bin/sh", none, none);
	tell("run a program", errno != EPERM && errno != EACCES
#ifdef ECAPMODE
	    && errno != ECAPMODE
#endif
	    );
#ifdef __linux__
	tell("make a socket", socket(AF_INET, SOCK_STREAM, 0) >= 0);
	tell("have memory to run", mmap(NULL, 4096, PROT_READ | PROT_WRITE |
	    PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) != MAP_FAILED);
	(void)one;
#else
	tell("make itself known", setsockopt(fd, SOL_SOCKET, SO_REUSEADDR,
	    &one, sizeof(one)) == 0);
#endif
	/* And what it needs */
	tell(malloc(1 << 22) != NULL ? NULL : "get no memory", true);
	wire_flush(&to, true);
	while (read(fd, part, sizeof(part)) > 0)
		;
	_exit(0);
}

int
main(void)
{
	struct msg *m;
	int id, bad = 0, n = 0;
	bool done = false;

	cell_nursery(try, nothing);
	to.fd = cell_new(&id);
	while (!done && !to.dead && to.fd >= 0) {
		wire_read(&to, true);
		while ((m = wire_next(&to)) != NULL) {
			const char *what = get_text(&m->r);
			bool could = get_int(&m->r) != 0;

			done = what == NULL;
			n += !done;
			if (could && !done) {
				printf("not ok: a page can %s\n", what);
				bad++;
			}
			free(m);
		}
	}
	if (!done)
		printf("not ok: it ended\n");
	printf("%d ways out tried, %d open\n", n, bad);
	return bad > 0 || !done;
}
