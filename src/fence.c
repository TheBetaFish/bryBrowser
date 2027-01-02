/* SPDX-License-Identifier: 0BSD */
#include "fence.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __linux__
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>

/* ---- Files: Landlock ---- */

/* As the kernel has it. The system's own header may be older. */
struct rules { uint64_t files, net, scoped; };
struct __attribute__((packed)) rule { uint64_t may; int32_t at; };

#define MAY_RUN		(1ull << 0)
#define MAY_WRITE	(1ull << 1)
#define MAY_READ	(1ull << 2)
#define MAY_LIST	(1ull << 3)
#define MAY_REMOVE	(1ull << 5)
#define MAY_MAKE	(1ull << 8)
#define MAY_MOVE	(1ull << 13)
#define MAY_CUT		(1ull << 14)
#define MAY_DEVICE	(1ull << 15)
/* All there are for files in the first version, and two for a file itself */
#define ALL_FIRST	((1ull << 13) - 1)
#define FILE_ONLY	(MAY_RUN | MAY_WRITE | MAY_READ | MAY_CUT | MAY_DEVICE)
#define KEEP_IT		(MAY_WRITE | MAY_READ | MAY_LIST | MAY_REMOVE | \
    MAY_MAKE | MAY_CUT)

enum { CALL_MAKE = 444, CALL_ADD, CALL_GO };	/* the same everywhere */

static uint64_t known;

static int
rules_begin(void)
{
	struct rules r = { 0 };
	long v = syscall(CALL_MAKE, NULL, (size_t)0, 1);

	if (v < 1)
		return -1;
	known = ALL_FIRST | (v >= 2 ? MAY_MOVE : 0) | (v >= 3 ? MAY_CUT : 0) |
	    (v >= 5 ? MAY_DEVICE : 0);
	r.files = known;
	/* No signals to other programs, and not their nameless sockets */
	r.scoped = v >= 6 ? 3 : 0;
	return (int)syscall(CALL_MAKE, &r, v >= 6 ? sizeof(r) : v >= 4 ?
	    offsetof(struct rules, scoped) : offsetof(struct rules, net), 0);
}

static void
rules_add(int fd, const char *path, uint64_t may)
{
	struct rule r = { 0 };
	int at = path != NULL ? open(path, O_PATH | O_CLOEXEC) : -1, dir;

	if (at < 0)
		return;
	dir = openat(at, ".", O_PATH | O_CLOEXEC | O_DIRECTORY);
	if (dir >= 0)
		close(dir);
	r.may = may & known & (dir >= 0 ? ~0ull : FILE_ONLY);
	r.at = at;
	syscall(CALL_ADD, fd, 1, &r, 0);
	close(at);
}

static bool
rules_end(int fd)
{
	bool ok = fd >= 0 && prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 &&
	    syscall(CALL_GO, fd, 0) == 0;

	if (fd >= 0)
		close(fd);
	return ok;
}

/* ---- What it may ask the system for ---- */

#if defined(__x86_64__)
#define ARCH AUDIT_ARCH_X86_64
#elif defined(__aarch64__)
#define ARCH AUDIT_ARCH_AARCH64
#elif defined(__riscv) && __riscv_xlen == 64
#define ARCH AUDIT_ARCH_RISCV64
#endif

#if defined(ARCH) && defined(__NR_seccomp)
/* Nothing of the browser needs these, but what breaks in would: to start
 * programs, to look into others, and the large parts of the system where holes
 * are found most. */
static const int never[] = {
	__NR_execve, __NR_execveat, __NR_ptrace, __NR_process_vm_readv,
	__NR_process_vm_writev, __NR_kcmp, __NR_mount, __NR_umount2,
	__NR_pivot_root, __NR_chroot, __NR_setns, __NR_unshare, __NR_bpf,
	__NR_perf_event_open, __NR_userfaultfd, __NR_keyctl, __NR_add_key,
	__NR_request_key, __NR_init_module, __NR_finit_module,
	__NR_delete_module, __NR_open_by_handle_at, __NR_name_to_handle_at,
	__NR_personality, __NR_acct, __NR_quotactl, __NR_swapon, __NR_swapoff,
	__NR_reboot, __NR_syslog, __NR_sethostname, __NR_setdomainname,
	__NR_settimeofday, __NR_clock_settime, __NR_adjtimex,
	__NR_vmsplice, __NR_mbind, __NR_move_pages, __NR_migrate_pages,
	425, 426, 427,			/* io_uring */
	428, 429, 430, 431, 432, 433,	/* the newer ways to mount */
	434, 438,			/* into another process's files */
#ifdef __NR_kexec_load
	__NR_kexec_load,
#endif
#ifdef __NR_kexec_file_load
	__NR_kexec_file_load,
#endif
#ifdef __NR_modify_ldt
	__NR_modify_ldt,
#endif
#ifdef __NR_iopl
	__NR_iopl, __NR_ioperm,
#endif
};
#ifdef __NR_fork
static const int make[] = { __NR_fork, __NR_vfork };
#else
static const int make[] = { -1 };
#endif

static bool
calls_end(bool forks)
{
	struct sock_filter f[COUNT(never) + 24];
	struct sock_fprog all;
	int n = 0, i;

#define DO(code, k) f[n++] = (struct sock_filter)BPF_STMT(code, k)
#define IF(how, k, yes, no) f[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | \
    how | BPF_K, k, yes, no)
#define LOAD(what) DO(BPF_LD | BPF_W | BPF_ABS, \
    (uint32_t)offsetof(struct seccomp_data, what))
	LOAD(arch);
	IF(BPF_JEQ, ARCH, 1, 0);
	DO(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
	LOAD(nr);
#ifdef __x86_64__
	/* The same calls have a second number there. */
	IF(BPF_JGE, 0x40000000, 0, 1);
	DO(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
#endif
	if (!forks) {
		/* Another thread, but no other process */
#ifdef __NR_clone3
		IF(BPF_JEQ, __NR_clone3, 0, 1);
		DO(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS);
#endif
		for (i = 0; i < COUNT(make); i++) {
			IF(BPF_JEQ, (uint32_t)make[i], 0, 1);
			DO(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
		}
		IF(BPF_JEQ, __NR_clone, 0, 4);
		LOAD(args[0]);
		IF(BPF_JSET, 0x10000 /* CLONE_THREAD */, 0, 1);
		DO(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
		DO(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
	}
	for (i = 0; i < COUNT(never); i++)
		IF(BPF_JEQ, (uint32_t)never[i], (uint8_t)(COUNT(never) - i), 0);
	DO(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
	DO(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
#undef DO
#undef IF
#undef LOAD
	all = (struct sock_fprog){ (unsigned short)n, f };
	return prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 &&
	    syscall(__NR_seccomp, SECCOMP_SET_MODE_FILTER, 0, &all) == 0;
}
#else
static bool
calls_end(bool forks)
{
	(void)forks;
	return false;
}
#endif

bool
fence_window(const char *folder)
{
	/* What the C library reads to find servers, the certificates, and the
	 * time zones. Libraries are loaded, but not run as programs. */
	static const char *const system[] = { "/etc", "/usr", "/lib", "/lib64",
	    "/nix/store", "/gnu/store", "/run/systemd/resolve",
	    "/run/resolvconf", "/run/NetworkManager", "/run/connman",
	    "/run/nscd", "/var/run/nscd", "/var/db/nscd", "/var/lib/ca-"
	    "certificates" };
	int fd = rules_begin(), i;
	bool ok;

	for (i = 0; fd >= 0 && i < COUNT(system); i++)
		rules_add(fd, system[i], MAY_READ | MAY_LIST);
	if (fd >= 0) {
		rules_add(fd, getenv("SSL_CERT_FILE"), MAY_READ);
		rules_add(fd, getenv("SSL_CERT_DIR"), MAY_READ | MAY_LIST);
		rules_add(fd, getenv("TZDIR"), MAY_READ);
		rules_add(fd, "/dev/null", MAY_READ | MAY_WRITE);
		rules_add(fd, folder, KEEP_IT);
	}
	ok = rules_end(fd);
	return calls_end(false) && ok;
}

bool
fence_nursery(void)
{
	bool ok = rules_end(rules_begin());

	return calls_end(true) && ok;
}

bool
fence_reader(void)
{
	int fd = rules_begin();
	bool ok;

	if (fd >= 0)
		rules_add(fd, "/", MAY_READ | MAY_LIST);
	ok = rules_end(fd);
	return calls_end(false) && ok;
}

bool
fence_fonts(const char *const *folders)
{
	/* Some of them are links to these. */
	static const char *const more[] = { "/usr/share", "/usr/local/share",
	    "/nix/store", "/gnu/store" };
	int fd = rules_begin(), i;
	bool ok;

	while (fd >= 0 && *folders != NULL)
		rules_add(fd, *folders++, MAY_READ | MAY_LIST);
	for (i = 0; fd >= 0 && i < COUNT(more); i++)
		rules_add(fd, more[i], MAY_READ | MAY_LIST);
	ok = rules_end(fd);
	return calls_end(false) && ok;
}

bool
fence_folders(const char *const *folders)
{
	int fd = rules_begin();
	bool ok;

	while (fd >= 0 && *folders != NULL)
		rules_add(fd, *folders++, KEEP_IT);
	ok = rules_end(fd);
	return calls_end(false) && ok;
}

#else

/* On bryairBSD the window is nobody, who owns nothing; pages are locked with
 * Capsicum, and so are the helpers, by themselves. */
bool
fence_window(const char *folder)
{
	(void)folder;
	return false;
}

bool
fence_nursery(void)
{
	return false;
}

bool
fence_reader(void)
{
	return false;
}

bool
fence_fonts(const char *const *folders)
{
	(void)folders;
	return false;
}

bool
fence_folders(const char *const *folders)
{
	(void)folders;
	return false;
}

#endif
