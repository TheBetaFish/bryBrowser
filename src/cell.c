/* SPDX-License-Identifier: 0BSD */
#include "cell.h"
#include "crew.h"
#include "fence.h"
#include "keeper.h"
#include "trace.h"

#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>

#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __FreeBSD__
#include <sys/capsicum.h>
#elif defined(__linux__)
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#endif

struct order {
	int what;		/* 'n' new, with a file; 'k' end it; 'w' what
				 * does it do, or why did it end? */
	int id;
	int turn;		/* 'w': this is in the answer */
};

struct answer {
	int turn;
	int status;		/* as waitpid has it, or -1: it's still there */
	char text[TRACE_ROOM];
};

static int nursery_fd = -1;

/* ---- The nursery ---- */

static struct kid {
	pid_t pid;
	int id;
	int tells;			/* trace.h */
	int status;
	bool ended;			/* but it can still be asked for */
} *kids;
static int nkids;

/* Those that ended by themselves. Until this, their numbers aren't given to
 * other processes, so that it can't hit the wrong one. */
static void
bury(void)
{
	int i;

	for (i = 0; i < nkids; i++) {
		if (!kids[i].ended && waitpid(kids[i].pid, &kids[i].status,
		    WNOHANG) == kids[i].pid)
			kids[i].ended = true;
		if (kids[i].ended && kids[i].id == 0)
			kids[i--] = kids[--nkids];
	}
}

static void
say_why(int fd, const struct order *o)
{
	struct answer a = { .turn = o->turn, .status = -1 };
	struct kid *k = NULL;
	size_t have = 0;
	ssize_t n;
	int i;

	for (i = 0; i < nkids; i++)
		if (kids[i].id == o->id)
			k = &kids[i];
	if (k != NULL && !k->ended)
		kill(k->pid, SIGUSR1);
	/* It's told in two parts. One that can't say anything isn't waited for
	 * long. */
	for (i = 0; k != NULL && i < 20 && have < sizeof(a.text) - 1; i++) {
		struct pollfd p = { k->tells, POLLIN, 0 };

		if (poll(&p, 1, 10) <= 0) {
			bury();
			if (k->ended)
				break;
			continue;
		}
		n = read(k->tells, a.text + have, sizeof(a.text) - 1 - have);
		if (n <= 0)
			break;
		have += (size_t)n;
		if (memchr(a.text, 0, have) != NULL)
			break;
	}
	for (i = 0; k != NULL && i < 20 && !k->ended; i++) {
		struct pollfd p = { k->tells, 0, 0 };

		/* One that ends has let go of it, but not always at once. */
		if (poll(&p, 1, 0) <= 0)
			break;
		usleep(5000);
		bury();
	}
	if (k != NULL && k->ended)
		a.status = k->status;
	send(fd, &a, sizeof(a), MSG_NOSIGNAL);
}

static void
nursery(int fd, void (*run)(int fd))
{
	for (;;) {
		struct order o;
		struct iovec v = { &o, sizeof(o) };
		union {
			struct cmsghdr head;
			char room[CMSG_SPACE(sizeof(int))];
		} c;
		struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1,
		    .msg_control = c.room, .msg_controllen = sizeof(c.room) };
		struct cmsghdr *h;
		ssize_t n = recvmsg(fd, &m, MSG_WAITALL);
		int i, file = -1, tells[2];
		pid_t pid;

		if (n < 0 && errno == EINTR)
			continue;
		if (n != sizeof(o))
			break;		/* the window is gone */
		bury();
		h = CMSG_FIRSTHDR(&m);
		if (h != NULL && h->cmsg_type == SCM_RIGHTS)
			memcpy(&file, CMSG_DATA(h), sizeof(file));
		if (o.what == 'n' && file >= 0) {
			if (pipe(tells) != 0)
				tells[0] = tells[1] = -1;
			pid = fork();
			if (pid == 0) {
				close(fd);
				close(tells[0]);
				for (i = 0; i < nkids; i++)
					close(kids[i].tells);
				fcntl(tells[1], F_SETFL, O_NONBLOCK);
				trace_begin(tells[1]);
				fcntl(file, F_SETFD, FD_CLOEXEC);
				run(file);
				_exit(0);
			}
			close(tells[1]);
			if (pid <= 0)
				close(tells[0]);
			else {
				kids = xrealloc(kids, sizeof(*kids) *
				    (size_t)(nkids + 1));
				kids[nkids++] = (struct kid){ .pid = pid, .id =
				    o.id, .tells = tells[0] };
			}
		} else if (o.what == 'k')
			for (i = 0; i < nkids; i++) {
				if (kids[i].id != o.id)
					continue;
				if (!kids[i].ended)
					kill(kids[i].pid, SIGKILL);
				close(kids[i].tells);
				kids[i].tells = -1;
				kids[i].id = 0;		/* nobody asks for it */
			}
		else if (o.what == 'w')
			say_why(fd, &o);
		if (file >= 0)
			close(file);
	}
	while (nkids-- > 0)
		if (!kids[nkids].ended)
			kill(kids[nkids].pid, SIGKILL);
	_exit(0);
}

void
cell_nursery(void (*run)(int fd), void (*warm)(void))
{
	int fd[2], i, most = (int)sysconf(_SC_OPEN_MAX);
	struct rlimit none = { 0, 0 };
	pid_t pid;

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, fd) != 0 || (pid = fork()) <
	    0) {
		perror("bryBrowser: no process for pages");
		exit(1);
	}
	if (pid == 0) {
		for (i = 0; i < (most > 0 && most < 4096 ? most : 4096); i++)
			if (i != fd[1] && i != 2)
				close(i);
		/* Nothing should get one of these numbers by accident. */
		while ((i = open("/dev/null", O_RDWR)) >= 0 && i < 2)
			;
		if (i > 2)
			close(i);
		fcntl(fd[1], F_SETFD, FD_CLOEXEC);
		setrlimit(RLIMIT_CORE, &none);
		signal(SIGPIPE, SIG_IGN);
		signal(SIGINT, SIG_IGN);	/* it ends with the window */
		keeper_nobody();
#ifdef __GLIBC__
		/* Pages need much memory for a moment, again and again. */
		mallopt(M_MXFAST, 0);
		mallopt(M_MMAP_THRESHOLD, 8 << 20);
		mallopt(M_TRIM_THRESHOLD, 64 << 20);
		mallopt(M_TOP_PAD, 2 << 20);
#endif
		warm();
		fence_nursery();
		nursery(fd[1], run);
	}
	close(fd[1]);
	fcntl(fd[0], F_SETFD, FD_CLOEXEC);
	nursery_fd = fd[0];
}

static int asked;

static bool
order(int what, int id, int file)
{
	struct order o = { what, id, asked };
	struct iovec v = { &o, sizeof(o) };
	union {
		struct cmsghdr head;
		char room[CMSG_SPACE(sizeof(int))];
	} c = { 0 };
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1 };
	ssize_t n;

	if (file >= 0) {
		m.msg_control = c.room;
		m.msg_controllen = sizeof(c.room);
		c.head.cmsg_level = SOL_SOCKET;
		c.head.cmsg_type = SCM_RIGHTS;
		c.head.cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(&c.head), &file, sizeof(file));
	}
	while ((n = sendmsg(nursery_fd, &m, MSG_NOSIGNAL)) < 0 && errno ==
	    EINTR)
		;
	return n == sizeof(o);
}

int
cell_new(int *id)
{
	static int last;
	int fd[2], size = 1 << 20;
	bool ok;

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, fd) != 0)
		return -1;
	fcntl(fd[0], F_SETFD, FD_CLOEXEC);
	fcntl(fd[1], F_SETFD, FD_CLOEXEC);
	setsockopt(fd[0], SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
	ok = order('n', *id = ++last, fd[1]);
	close(fd[1]);
	if (ok)
		return fd[0];
	close(fd[0]);
	return -1;
}

void
cell_end(int id)
{
	order('k', id, -1);
}

char *
cell_why(int id)
{
	struct pollfd p = { nursery_fd, POLLIN, 0 };
	struct answer a;
	int i;

	asked++;
	if (!order('w', id, -1))
		return NULL;
	/* One that came too late the last time is still there. */
	for (i = 0; i < 8 && poll(&p, 1, 1000) > 0; i++) {
		if (recv(nursery_fd, &a, sizeof(a), MSG_WAITALL) != sizeof(a))
			return NULL;
		if (a.turn != asked)
			continue;
		a.text[sizeof(a.text) - 1] = '\0';
		return trace_text(a.text, a.status);
	}
	return NULL;
}

int
cell_share(size_t n)
{
	int fd = memfd_create("bryBrowser", MFD_CLOEXEC | MFD_ALLOW_SEALING);

	if (fd >= 0 && (ftruncate(fd, (off_t)n) != 0 || fcntl(fd, F_ADD_SEALS,
	    F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) != 0)) {
		close(fd);
		fd = -1;
	}
	return fd;
}

/* ---- The lock ---- */

#ifdef __FreeBSD__

bool
cell_lock(int wire)
{
	struct rlimit none = { 0, 0 };
	cap_rights_t r;

	crew_look();
	cap_rights_init(&r, CAP_READ, CAP_WRITE, CAP_EVENT);
	if (cap_rights_limit(wire, &r) != 0 && errno != ENOSYS)
		return false;
	cap_rights_init(&r, CAP_WRITE);
	cap_rights_limit(2, &r);
	setrlimit(RLIMIT_NPROC, &none);
	/* Nothing with a name can be reached from here on: no files, no
	 * network, no other processes. */
	return cap_enter() == 0;
}

#elif defined(__linux__) && defined(__NR_seccomp)

#if defined(__x86_64__)
#define ARCH AUDIT_ARCH_X86_64
#elif defined(__aarch64__)
#define ARCH AUDIT_ARCH_AARCH64
#elif defined(__riscv) && __riscv_xlen == 64
#define ARCH AUDIT_ARCH_RISCV64
#endif

#ifdef ARCH
/* What a page's process still needs: memory, time, its threads, and to read and
 * write what's open. Nothing here opens anything. */
static const int fine[] = {
	__NR_read, __NR_write, __NR_readv, __NR_writev, __NR_recvmsg,
	__NR_sendmsg, __NR_recvfrom, __NR_sendto, __NR_ppoll, __NR_close,
	__NR_munmap, __NR_mremap, __NR_madvise, __NR_brk, __NR_futex,
	__NR_clock_gettime, __NR_clock_getres, __NR_gettimeofday,
	__NR_nanosleep, __NR_clock_nanosleep, __NR_getrandom, __NR_exit,
	__NR_exit_group, __NR_rt_sigreturn, __NR_rt_sigprocmask,
	__NR_rt_sigaction, __NR_restart_syscall, __NR_sched_yield,
	__NR_getpid, __NR_gettid, __NR_sigaltstack, __NR_lseek,
	__NR_set_robust_list,
#ifdef __NR_poll
	__NR_poll,
#endif
#ifdef __NR_fstat
	__NR_fstat,
#endif
#ifdef __NR_rseq
	__NR_rseq,
#endif
#ifdef __NR_membarrier
	__NR_membarrier,
#endif
#ifdef __NR_time
	__NR_time,
#endif
#ifdef __SANITIZE_ADDRESS__
	__NR_sched_getaffinity,		/* only in tests: it asks for that */
#endif
};

bool
cell_lock(int wire)
{
	struct sock_filter f[COUNT(fine) + 32];
	struct sock_fprog all;
	int n = 0, i;

	(void)wire;
	crew_look();
#define DO(code, k) f[n++] = (struct sock_filter)BPF_STMT(code, k)
#define IF(k, yes, no) f[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | \
    BPF_JEQ | BPF_K, k, yes, no)
#define LOAD(what) DO(BPF_LD | BPF_W | BPF_ABS, \
    (uint32_t)offsetof(struct seccomp_data, what))
	LOAD(arch);
	IF(ARCH, 1, 0);
	DO(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
	LOAD(nr);
	/* Another thread, but no other process. For the newer way to make one
	 * that can't be told, so the C library has to take the old one. */
#ifdef __NR_clone3
	IF(__NR_clone3, 0, 1);
	DO(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS);
#endif
	IF(__NR_clone, 0, 4);
	LOAD(args[0]);
	f[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K,
	    0x10000 /* CLONE_THREAD */, 0, 1);
	DO(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
	DO(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
	/* Memory, but never to run what's in it */
	IF(__NR_mmap, 1, 0);
	IF(__NR_mprotect, 0, 4);
	LOAD(args[2]);
	f[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K,
	    4 /* PROT_EXEC */, 0, 1);
	DO(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
	DO(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
	for (i = 0; i < COUNT(fine); i++)
		IF((uint32_t)fine[i], (uint8_t)(COUNT(fine) - i), 0);
	DO(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
	DO(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
#undef DO
#undef IF
#undef LOAD
	all = (struct sock_fprog){ (unsigned short)n, f };
	prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
	/* For all threads */
	return prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 &&
	    syscall(__NR_seccomp, SECCOMP_SET_MODE_FILTER,
	    SECCOMP_FILTER_FLAG_TSYNC, &all) == 0;
}
#else
bool
cell_lock(int wire)
{
	(void)wire;
	return false;
}
#endif

#else

bool
cell_lock(int wire)
{
	(void)wire;
	return false;
}

#endif
