/* The system calls that are not the kernel's business in a Go program. */
#include "goc_libc.h"
#include "syscall.h"
#include <limits.h>
#include <sched.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

#define SECOND 1000000000L

/* 0 if ts is no time. Far-away times are cut off at 292 years. */
static int to_ns(const struct timespec *ts, long *ns)
{
	if (ts->tv_nsec < 0 || ts->tv_nsec >= SECOND) return 0;
	if (ts->tv_sec > LONG_MAX/SECOND - 1) *ns = LONG_MAX;
	else if (ts->tv_sec < 0) *ns = ts->tv_sec < -LONG_MAX/SECOND ? -LONG_MAX : ts->tv_sec*SECOND + ts->tv_nsec;
	else *ns = ts->tv_sec*SECOND + ts->tv_nsec;
	return 1;
}

static long now(clockid_t clk)
{
	return clk == CLOCK_REALTIME ? __goc_realtime() : __goc_monotonic();
}

static long futex(unsigned *word, int op, unsigned value, long arg, unsigned *word2)
{
	long ns = -1;
	switch (op & ~(FUTEX_PRIVATE|FUTEX_CLOCK_REALTIME)) {
	case FUTEX_WAIT:
		if (arg && (!to_ns((void *)arg, &ns) || ns < 0)) return -EINVAL;
		return __goc_futex_wait(word, value, ns);
	case FUTEX_WAIT_BITSET:
		if (arg) {
			if (!to_ns((void *)arg, &ns)) return -EINVAL;
			ns -= now(op & FUTEX_CLOCK_REALTIME ? CLOCK_REALTIME : CLOCK_MONOTONIC);
			if (ns < 0) ns = 0;
		}
		return __goc_futex_wait(word, value, ns);
	case FUTEX_WAKE:
		return __goc_futex_wake(word, value);
	case FUTEX_REQUEUE:
		/* A waiter may wake for no reason: instead of moving to the
		 * other word, it looks at it by itself. */
		return __goc_futex_wake(word, value > INT_MAX-arg ? INT_MAX : value+arg);
	}
	return -ENOSYS;
}

static long sleep_until(clockid_t clk, int flags, const struct timespec *req)
{
	long ns;
	if (!to_ns(req, &ns) || req->tv_sec < 0) return -EINVAL;
	if (clk == CLOCK_THREAD_CPUTIME_ID) return -EINVAL;
	if (clk != CLOCK_REALTIME && clk != CLOCK_MONOTONIC && clk != CLOCK_BOOTTIME) return -EOPNOTSUPP;
	if (clk == CLOCK_BOOTTIME && (flags & TIMER_ABSTIME)) return -EOPNOTSUPP;
	if (!(flags & TIMER_ABSTIME)) {
		__goc_sleep(ns);
		return 0;
	}
	for (long left; (left = ns - now(clk)) > 0; )
		__goc_sleep(left);
	return 0;
}

/* System calls about the scheduling of the thread tid. A goroutine has the
 * default policy and priority, may run on every processor the process may use,
 * and nothing can change that. Returns 1 if tid is no goroutine. */
static long scheduling(long n, long tid, long b, long c)
{
	if (tid < TID_MIN) return 1;
	switch (n) {
	case SYS_sched_getscheduler:
		return SCHED_OTHER;
	case SYS_sched_getparam:
		*(int *)b = 0;
		return 0;
	case SYS_sched_setparam:
		return *(int *)b ? -EINVAL : 0;
	case SYS_sched_setscheduler:
		return b != SCHED_OTHER ? -EPERM : *(int *)c ? -EINVAL : 0;
	case SYS_sched_getaffinity:
		return __goc_raw3(n, __goc_raw0(SYS_getpid), b, c);
	case SYS_sched_setaffinity:
		return -EPERM;
	}
	return 1;
}

long __goc_syscall(long n, long a, long b, long c, long d, long e, long f)
{
	switch (n) {
	case SYS_futex:
		return futex((void *)a, b, c, d, (void *)e);
	case SYS_nanosleep:
		return sleep_until(CLOCK_REALTIME, 0, (void *)a);
	case SYS_clock_nanosleep:
		return sleep_until(a, b, (void *)c);
	case SYS_sched_yield:
		__goc_yield();
		return 0;
	case SYS_clock_gettime:
		if (a == CLOCK_REALTIME || a == CLOCK_MONOTONIC) {
			long ns = now(a);
			*(struct timespec *)b = (struct timespec){ ns/SECOND, ns%SECOND };
			return 0;
		}
		return __goc_raw2(n, a, b);
	case SYS_gettid:
		return __pthread_self()->tid;
	case SYS_sched_getscheduler:
	case SYS_sched_getparam:
	case SYS_sched_setparam:
	case SYS_sched_setscheduler:
	case SYS_sched_getaffinity:
	case SYS_sched_setaffinity: {
		long r = scheduling(n, a, b, c);
		if (r != 1) return r;
		break;
	}
	case SYS_getpriority:
	case SYS_setpriority:
		if (a != PRIO_PROCESS || b < TID_MIN) break;
		if (n == SYS_getpriority) return 20; /* nice 0 */
		return c ? -EPERM : 0;
	case SYS_rt_sigprocmask:
		/* Which thread a goroutine is on changes; the masks belong to
		 * the Go runtime. Nothing is ever blocked. */
		if (c) memset((void *)c, 0, _NSIG/8);
		return 0;
	case SYS_rt_sigaction: /* src/signal.c */
	case SYS_sigaltstack:
	case SYS_rt_sigsuspend:
	case SYS_rt_sigtimedwait:
	case SYS_clone:
	case SYS_clone3:
#ifdef SYS_fork
	case SYS_fork:
	case SYS_vfork:
#endif
#ifdef SYS_arch_prctl
	case SYS_arch_prctl:
#endif
	case SYS_exit:
	case SYS_set_tid_address:
	case SYS_set_robust_list:
		return -ENOSYS;
	}
	return __goc_blocking(n, a, b, c, d, e, f);
}

/* musl's __syscall_cp marks the system calls that may block for long. */
long __syscall_cp_c(syscall_arg_t n, syscall_arg_t a, syscall_arg_t b, syscall_arg_t c,
	syscall_arg_t d, syscall_arg_t e, syscall_arg_t f)
{
	return __goc_syscall(n, a, b, c, d, e, f);
}
