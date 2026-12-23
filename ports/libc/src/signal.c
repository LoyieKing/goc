/* Signals belong to the Go runtime. A handler that C installs runs on a
 * goroutine some time after the signal arrived (os/signal), or at once in
 * raise and abort. That cannot work for the signals of faulting instructions,
 * and Go uses SIGURG and SIGPROF: installing a handler for those fails. */
#include "goc_libc.h"
#include "syscall.h"
#include "lock.h"
#include <signal.h>
#include <string.h>

static struct sigaction actions[_NSIG];
static volatile int lock[1];
volatile int __eintr_valid_flag;

void __get_handler_set(sigset_t *set)
{
	sigemptyset(set);
	for (int i = 1; i < _NSIG; i++)
		if ((uintptr_t)actions[i].sa_handler > 1) sigaddset(set, i);
}

static int runtime_owns(int sig)
{
	switch (sig) {
	case SIGSEGV: case SIGBUS: case SIGFPE: case SIGILL: case SIGTRAP:
	case SIGSYS: case SIGSTKFLT: case SIGURG: case SIGPROF:
		return 1;
	}
	return 0;
}

int __sigaction(int sig, const struct sigaction *restrict sa, struct sigaction *restrict old)
{
	if (sig < 1 || sig >= _NSIG || sig-32U < 3 || (sa && (sig == SIGKILL || sig == SIGSTOP))) {
		errno = EINVAL;
		return -1;
	}
	if (sa && runtime_owns(sig) && sa->sa_handler != SIG_DFL) {
		errno = ENOTSUP;
		return -1;
	}
	struct sigaction new, was;
	if (sa) new = *sa; /* *sa and *old may be one object */
	LOCK(lock);
	was = actions[sig];
	if (sa) actions[sig] = new;
	UNLOCK(lock);
	if (old) *old = was;
	/* abort calls the handler itself; Go's reaction to a SIGABRT from
	 * outside, a traceback, stays. */
	if (sa && sig != SIGABRT && !runtime_owns(sig) &&
	    (uintptr_t)new.sa_handler != (uintptr_t)was.sa_handler)
		__goc_set_signal(sig, new.sa_handler == SIG_DFL ? 0 : new.sa_handler == SIG_IGN ? 1 : 2);
	return 0;
}
weak_alias(__sigaction, sigaction);

/* Runs the handler of sig. 0: there is none. Called from Go, too. */
int goc_libc_signal(int sig)
{
	LOCK(lock);
	struct sigaction a = actions[sig];
	if ((uintptr_t)a.sa_handler > 1 && (a.sa_flags & SA_RESETHAND))
		actions[sig].sa_handler = SIG_DFL;
	UNLOCK(lock);
	if (a.sa_handler == SIG_DFL) return 0;
	if (a.sa_handler == SIG_IGN) return 1;
	if (a.sa_flags & SA_SIGINFO) {
		siginfo_t si;
		memset(&si, 0, sizeof si);
		si.si_signo = sig;
		a.sa_sigaction(sig, &si, 0);
	} else {
		a.sa_handler(sig);
	}
	return 1;
}

int raise(int sig)
{
	if (sig < 0 || sig >= _NSIG) {
		errno = EINVAL;
		return -1;
	}
	if (sig && goc_libc_signal(sig)) return 0;
	return __syscall_ret(__goc_raw3(SYS_tgkill, __goc_raw0(SYS_getpid), __goc_raw0(SYS_gettid), sig));
}

/* Without a handler SIGABRT makes the Go runtime print the stacks, C and Go,
 * and exit with status 2. */
_Noreturn void abort(void)
{
	raise(SIGABRT);
	LOCK(lock);
	actions[SIGABRT].sa_handler = SIG_DFL;
	UNLOCK(lock);
	raise(SIGABRT);
	for (;;) __goc_raw1(SYS_exit_group, 127);
}
