/* SPDX-License-Identifier: 0BSD */
#include "trace.h"

#include <sys/types.h>
#include <sys/wait.h>

#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <unwind.h>

#ifdef __FreeBSD__
#include <sys/sysctl.h>
#endif

enum { DEEP = 24, ROOM = 1 << 16 };

void (*trace_script)(char *to, size_t room);

/* ---- In the page's process ---- */

struct steps { char *at, *end; int n; };

static int tell_fd = -1;
static pthread_t first;

/* All addresses are told from here, as it's somewhere else every time. */
static _Unwind_Reason_Code
step(struct _Unwind_Context *c, void *with)
{
	struct steps *s = with;
	intptr_t at = (intptr_t)_Unwind_GetIP(c) - (intptr_t)trace_begin;
	int n;

	if (s->n++ >= DEEP || s->end - s->at < 40)
		return _URC_END_OF_STACK;
	/* What's in a library has no name here, and isn't of use. */
	if (at > -(1 << 28) && at < 1 << 28) {
		n = snprintf(s->at, (size_t)(s->end - s->at), "%ld ", (long)at);
		s->at += n;
	}
	return _URC_NO_REASON;
}

static void
say(int sig, siginfo_t *info, void *more)
{
	static char text[TRACE_ROOM];
	static volatile sig_atomic_t busy;
	struct steps s = { text, text + sizeof(text) - 300, 0 };
	int was = errno;
	ssize_t n;

	(void)info;
	(void)more;
	if (sig != SIGUSR1) {
		/* Once more, and it ends. */
		signal(sig, SIG_DFL);
		if (busy)
			return;
	} else if (busy)
		return;
	else if (!pthread_equal(pthread_self(), first)) {
		pthread_kill(first, sig);
		errno = was;
		return;
	}
	busy = 1;
	_Unwind_Backtrace(step, &s);
	*s.at++ = '|';
	n = write(tell_fd, text, (size_t)(s.at - text));
	/* If that goes wrong, what's before it was said. */
	text[0] = '\0';
	if (trace_script != NULL && pthread_equal(pthread_self(), first))
		trace_script(text, sizeof(text) / 2);
	n = write(tell_fd, text, strlen(text) + 1);
	(void)n;
	busy = 0;
	errno = was;
}

void
trace_begin(int fd)
{
	static const int which[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT,
	    SIGTRAP };
	static char text[40];
	struct sigaction a = { .sa_sigaction = say, .sa_flags = SA_SIGINFO |
	    SA_ONSTACK | SA_RESTART };
	struct steps s = { text, text, 0 };
	stack_t own = { 0 };
	int i;

	tell_fd = fd;
	first = pthread_self();
	/* When there's no room on the usual one, too */
	own.ss_sp = malloc(ROOM);
	own.ss_size = ROOM;
	if (own.ss_sp != NULL)
		sigaltstack(&own, NULL);
	/* The first time, it may have to get ready. */
	_Unwind_Backtrace(step, &s);
	sigemptyset(&a.sa_mask);
	sigaction(SIGUSR1, &a, NULL);
#if !defined(__SANITIZE_ADDRESS__)
	for (i = 0; i < COUNT(which); i++)
		sigaction(which[i], &a, NULL);
#else
	(void)which;
	(void)i;
#endif
}

/* ---- In the window ---- */

struct name { int64_t at; const char *text; };

static struct name *names;
static int nnames;

static int
by_place(const void *a, const void *b)
{
	const struct name *x = a, *y = b;

	return (x->at > y->at) - (x->at < y->at);
}

static void *
part(int fd, uint64_t at, uint64_t n)
{
	char *p = n < (uint64_t)1 << 28 ? malloc((size_t)n + 1) : NULL;

	if (p != NULL && pread(fd, p, (size_t)n, (off_t)at) != (ssize_t)n) {
		free(p);
		return NULL;
	}
	if (p != NULL)
		p[n] = '\0';
	return p;
}

void
trace_ready(void)
{
	char path[4096] = "/proc/self/exe";
	Elf64_Ehdr h;
	Elf64_Shdr *s = NULL;
	Elf64_Sym *y = NULL;
	char *text = NULL;
	int fd, i, k, n;
	int64_t from = 0;

#ifdef __FreeBSD__
	int want[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1 };
	size_t size = sizeof(path);

	if (sysctl(want, 4, path, &size, NULL, 0) != 0)
		return;
#endif
	if (names != NULL || (fd = open(path, O_RDONLY | O_CLOEXEC)) < 0)
		return;
	if (pread(fd, &h, sizeof(h), 0) != sizeof(h) || memcmp(h.e_ident,
	    ELFMAG, SELFMAG) != 0 || h.e_ident[EI_CLASS] != ELFCLASS64 ||
	    h.e_shentsize != sizeof(*s) || (s = part(fd, h.e_shoff,
	    (uint64_t)h.e_shnum * sizeof(*s))) == NULL)
		goto out;
	for (i = 0; i < h.e_shnum; i++)
		if (s[i].sh_type == SHT_SYMTAB && s[i].sh_link < h.e_shnum)
			break;
	if (i == h.e_shnum || (y = part(fd, s[i].sh_offset, s[i].sh_size)) ==
	    NULL || (text = part(fd, s[s[i].sh_link].sh_offset,
	    s[s[i].sh_link].sh_size)) == NULL)
		goto out;
	n = (int)(s[i].sh_size / sizeof(*y));
	names = xmalloc(sizeof(*names) * (size_t)(n + 1));
	for (k = 0; k < n; k++)
		if (ELF64_ST_TYPE(y[k].st_info) == STT_FUNC && y[k].st_value !=
		    0 && y[k].st_name < s[s[i].sh_link].sh_size) {
			names[nnames++] = (struct name){ (int64_t)
			    y[k].st_value, text + y[k].st_name };
			if (strcmp(text + y[k].st_name, "trace_begin") == 0)
				from = (int64_t)y[k].st_value;
		}
	for (k = 0; k < nnames; k++)
		names[k].at -= from;
	qsort(names, (size_t)nnames, sizeof(*names), by_place);
	text = NULL;		/* the names are in it */
out:
	free(text);
	free(y);
	free(s);
	close(fd);
}

static const char *
name_of(int64_t at, int64_t *from)
{
	int low = 0, high = nnames;

	while (high - low > 1) {
		int mid = (low + high) / 2;

		if (names[mid].at <= at)
			low = mid;
		else
			high = mid;
	}
	if (nnames == 0 || names[low].at > at || at - names[low].at > 1 << 20)
		return NULL;
	*from = at - names[low].at;
	return names[low].text;
}

char *
trace_text(const char *said, int status)
{
	struct buf b = { 0 };
	const char *p = said, *name;
	int64_t at, from;
	char *end;
	int n = 0;

	if (status >= 0 && WIFSIGNALED(status))
		buf_printf(&b, "%s (%d)", strsignal(WTERMSIG(status)),
		    WTERMSIG(status));
	else if (status >= 0 && WIFEXITED(status))
		buf_printf(&b, "it left (%d)", WEXITSTATUS(status));
	while (*p != '\0' && *p != '|') {
		at = strtoll(p, &end, 10);
		if (end == p)
			break;
		p = *end == ' ' ? end + 1 : end;
		name = name_of(at, &from);
		/* The first are those that tell it. */
		if (name != NULL && (strcmp(name, "say") == 0 || strcmp(name,
		    "step") == 0))
			continue;
		if (n++ >= 12)
			continue;
		buf_str(&b, n == 1 ? b.n > 0 ? " in " : "" : " < ");
		if (name != NULL)
			buf_printf(&b, "%.40s+%d", name, (int)from);
		else
			buf_printf(&b, "%lld", (long long)at);
	}
	if (*p == '|' && p[1] != '\0') {
		buf_str(&b, b.n > 0 ? "; script: " : "script: ");
		for (p++; *p != '\0'; p++)
			buf_char(&b, *p >= ' ' && *p < 127 ? *p : '?');
	}
	buf_char(&b, '\0');
	return b.p;
}
