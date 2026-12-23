/* posix_spawn, and with it popen and system: Go's runtime makes the process
 * (../spawn.go). And changes of user and group ids, which Linux makes for one
 * thread at a time. */
#define _GNU_SOURCE
#include "goc_libc.h"
#include "syscall.h"
#include "../process/fdop.h"
#include <grp.h>
#include <limits.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#undef free

struct op { long cmd, fd, src, flags, mode; const char *path; };

GO_FUNC("goSpawn") hidden int __goc_spawn(int *pid, const char *path, char *const *argv, char *const *envp,
	const struct op *ops, long nops, int flags, int pgrp);
GO_FUNC("goAllThreads") hidden long __goc_all_threads(long n, long a, long b, long c);

static int spawn_in_path(pid_t *res, const char *file, char *const *argv, char *const *envp,
	const struct op *ops, long n, int flags, int pgrp)
{
	const char *path = getenv("PATH"), *end;
	char name[PATH_MAX+NAME_MAX+2];
	size_t len = strlen(file);
	int seen_eacces = 0;
	if (!*file) return ENOENT;
	if (strchr(file, '/')) return __goc_spawn(res, file, argv, envp, ops, n, flags, pgrp);
	if (len > NAME_MAX) return ENAMETOOLONG;
	if (!path) path = "/usr/local/bin:/bin:/usr/bin";
	for (;; path = end+1) {
		end = __strchrnul(path, ':');
		if (end-path < PATH_MAX) {
			memcpy(name, path, end-path);
			name[end-path] = '/';
			memcpy(name+(end-path)+(end>path), file, len+1);
			int e = __goc_spawn(res, name, argv, envp, ops, n, flags, pgrp);
			if (e == EACCES) seen_eacces = 1;
			else if (e != ENOENT && e != ENOTDIR) return e;
		}
		if (!*end) return seen_eacces ? EACCES : ENOENT;
	}
}

int posix_spawn(pid_t *restrict res, const char *restrict path, const posix_spawn_file_actions_t *fa,
	const posix_spawnattr_t *restrict attr, char *const argv[restrict], char *const envp[restrict])
{
	struct fdop *f = fa ? fa->__actions : 0;
	struct op *ops = 0;
	long n = 0;
	pid_t pid;
	for (struct fdop *p = f; p; p = p->next) n++;
	if (n && !(ops = malloc(n*sizeof *ops))) return ENOMEM;
	/* The list has the last action first. */
	for (long i = n; f; f = f->next)
		ops[--i] = (struct op){ f->cmd, f->fd, f->srcfd, f->oflag, f->mode, f->path };
	int e = (attr && attr->__fn ? spawn_in_path : __goc_spawn)(&pid, path, argv, envp, ops, n,
		attr ? attr->__flags : 0, attr ? attr->__pgrp : 0);
	free(ops);
	if (!e && res) *res = pid;
	return e;
}

int __setxid(int nr, int id, int eid, int sid) { return __syscall_ret(__goc_all_threads(nr, id, eid, sid)); }
int setgroups(size_t n, const gid_t list[]) { return __syscall_ret(__goc_all_threads(SYS_setgroups, n, (long)list, 0)); }

/* What musl's files refer to for systems without a newer system call. */
hidden int __clone(int (*f)(void *), void *stack, int flags, void *arg, ...) { return -ENOSYS; }
hidden void __synccall(void (*f)(void *), void *arg) { f(arg); }
hidden int __libc_sigaction(int sig, const struct sigaction *restrict sa, struct sigaction *restrict old) { return -1; }
hidden volatile int __abort_lock[1], __thread_list_lock;
