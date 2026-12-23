/* In place of the C start-up code: package libc's init function calls
 * goc_libc_init before any package that imports it is initialised. */
#include "goc_libc.h"
#include "stdio_impl.h"
#include <elf.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Every lock is used from the start: goroutines may be there already. */
struct __libc __libc = {
	.can_do_threads = 1,
	.threaded = 1,
	.need_locks = 1,
	.threads_minus_1 = 1,
	.page_size = 4096,
};
size_t __hwcap;
char *__progname = "", *__progname_full = "";
weak_alias(__progname, program_invocation_short_name);
weak_alias(__progname_full, program_invocation_name);

extern hidden FILE __stdin_FILE, __stdout_FILE, __stderr_FILE;

/* env: the variables, each with its final 0 byte. aux: pairs, ended by AT_NULL.
 * name: a string. All are Go's memory, copied here. */
void goc_libc_init(const char *env, long envlen, long envcount, const char *name, const size_t *aux, long auxwords)
{
	/* malloc looks for its random secret here. */
	static size_t auxv[128];
	if (auxwords > 126) auxwords = 126;
	memcpy(auxv, aux, auxwords*sizeof *auxv);
	libc.auxv = auxv;
	char **envp = malloc((envcount+1)*sizeof *envp), *vars = malloc(envlen+1), *prog = strdup(name);
	if (!envp || !vars || !prog) a_crash();
	for (size_t *a = auxv; *a; a += 2) {
		if (*a == AT_PAGESZ) libc.page_size = a[1];
		if (*a == AT_HWCAP) __hwcap = a[1];
		if (*a == AT_SECURE) libc.secure = !!a[1];
		if (*a == AT_SYSINFO_EHDR) a[0] = AT_IGNORE; /* arch/syscall_arch.h */
	}
	memcpy(vars, env, envlen);
	long n = 0;
	for (long i = 0; i < envlen && n < envcount; i += strlen(vars+i)+1)
		envp[n++] = vars+i;
	envp[n] = 0;
	__environ = envp;
	__progname = __progname_full = prog;
	for (char *p = prog; *p; p++) if (*p == '/') __progname = p+1;
	/* -1 is "never locked"; musl changes it when the first thread starts. */
	__stdin_FILE.lock = __stdout_FILE.lock = __stderr_FILE.lock = 0;
}

/* Flushes every stdio stream: a Go program has no atexit. */
int goc_libc_flush(void) { return fflush(0); }
void goc_libc_exit(int code) { exit(code); }
