/* musl's system calls, with those kept away from the kernel that would stop a
 * thread for something another goroutine has to do, or change what belongs to
 * the Go runtime (src/syscall.c). Everything else is the instruction, as in
 * the architecture's own header, which the include path finds next. */
#define __syscall0 __goc_raw0
#define __syscall1 __goc_raw1
#define __syscall2 __goc_raw2
#define __syscall3 __goc_raw3
#define __syscall4 __goc_raw4
#define __syscall5 __goc_raw5
#define __syscall6 __goc_raw6
#include_next "syscall_arch.h"
#undef __syscall0
#undef __syscall1
#undef __syscall2
#undef __syscall3
#undef __syscall4
#undef __syscall5
#undef __syscall6

/* A function of the vDSO would run on the goroutine's stack without checking
 * how much is left. */
#undef VDSO_USEFUL
#undef VDSO_CGT_SYM
#undef VDSO_CGT_VER
#undef VDSO_GETCPU_SYM
#undef VDSO_GETCPU_VER

/* Any system call: goc's own version, or through the Go runtime, which lets
 * other goroutines run if it blocks. */
hidden long __goc_syscall(long n, long a, long b, long c, long d, long e, long f);

static __inline int __goc_own_syscall(long n)
{
	switch (n) {
	case SYS_futex:
	case SYS_nanosleep:
	case SYS_clock_nanosleep:
	case SYS_sched_yield:
	case SYS_clock_gettime:
	case SYS_gettid:
	case SYS_sched_getscheduler:
	case SYS_sched_getparam:
	case SYS_sched_setparam:
	case SYS_sched_setscheduler:
	case SYS_sched_getaffinity:
	case SYS_sched_setaffinity:
	case SYS_getpriority:
	case SYS_setpriority:
	case SYS_rt_sigaction:
	case SYS_rt_sigprocmask:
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
		return 1;
	}
	return 0;
}

#define __GOC_DIRECT(n) (__builtin_constant_p(n) && !__goc_own_syscall(n))

static __inline long __syscall0(long n)
{
	return __GOC_DIRECT(n) ? __goc_raw0(n) : __goc_syscall(n, 0, 0, 0, 0, 0, 0);
}
static __inline long __syscall1(long n, long a)
{
	return __GOC_DIRECT(n) ? __goc_raw1(n, a) : __goc_syscall(n, a, 0, 0, 0, 0, 0);
}
static __inline long __syscall2(long n, long a, long b)
{
	return __GOC_DIRECT(n) ? __goc_raw2(n, a, b) : __goc_syscall(n, a, b, 0, 0, 0, 0);
}
static __inline long __syscall3(long n, long a, long b, long c)
{
	return __GOC_DIRECT(n) ? __goc_raw3(n, a, b, c) : __goc_syscall(n, a, b, c, 0, 0, 0);
}
static __inline long __syscall4(long n, long a, long b, long c, long d)
{
	return __GOC_DIRECT(n) ? __goc_raw4(n, a, b, c, d) : __goc_syscall(n, a, b, c, d, 0, 0);
}
static __inline long __syscall5(long n, long a, long b, long c, long d, long e)
{
	return __GOC_DIRECT(n) ? __goc_raw5(n, a, b, c, d, e) : __goc_syscall(n, a, b, c, d, e, 0);
}
static __inline long __syscall6(long n, long a, long b, long c, long d, long e, long f)
{
	return __GOC_DIRECT(n) ? __goc_raw6(n, a, b, c, d, e, f) : __goc_syscall(n, a, b, c, d, e, f);
}
