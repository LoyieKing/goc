/* What the C files of the port share: the Go functions of package libc they
 * call (../*.go) and each other's entry points. */
#ifndef GOC_LIBC_H
#define GOC_LIBC_H

#include "goc.h"
#include "pthread_impl.h"

#define GO_FUNC(name) __go_extern("github.com/LoyieKing/goc/ports/libc." name)

GO_FUNC("goFutexWait") hidden int __goc_futex_wait(unsigned *word, unsigned value, long ns);
GO_FUNC("goFutexWake") hidden int __goc_futex_wake(unsigned *word, int count);
GO_FUNC("goSleep") hidden void __goc_sleep(long ns);
GO_FUNC("goYield") hidden void __goc_yield(void);
GO_FUNC("goMonotonic") hidden long __goc_monotonic(void);
GO_FUNC("goRealtime") hidden long __goc_realtime(void);
GO_FUNC("goSyscall") hidden long __goc_blocking(long n, long a, long b, long c, long d, long e, long f);
GO_FUNC("goStartThread") hidden void __goc_start(void *thread);
GO_FUNC("goExit") hidden void __goc_exit_goroutine(void);
GO_FUNC("goSetSignal") hidden void __goc_set_signal(int sig, int how);

/* Thread ids are above every id the kernel gives out (pid_max is at most
 * 2^22): a system call that gets one fails instead of hitting some thread. */
#define TID_MIN (1<<22)

/* In goc_cxxrt.cc: storage and destructors of thread_local variables. */
int __cxa_thread_atexit(void (*)(void *), void *, void *);
void __goc_tls_exit(void);

/* Runs the destructors of pthread keys of the calling goroutine. */
hidden void __goc_run_key_dtors(void);

#endif
