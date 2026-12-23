/* struct pthread for goroutines, and threads that are goroutines. In place of
 * musl's pthread_create.c, pthread_join.c, pthread_getattr_np.c, clone and
 * the thread pointer. The algorithms of mutexes, condition variables and so
 * on are musl's, on the futex of src/syscall.c. */
#define _GNU_SOURCE
#include "goc_libc.h"
#include "locale_impl.h"
#include "stdio_impl.h"
#include <stddef.h>

/* Thread ids are above every id the kernel gives out (pid_max is at most
 * 2^22): a system call that gets one fails instead of hitting some thread.
 * They stay below the flag bits musl keeps next to a lock's owner. */
#define TID_MIN (1<<22)
#define TID_COUNT ((1<<29) - TID_MIN)

static struct per_goroutine {
	struct pthread *current; /* &own, or what pthread_create returned */
	struct pthread own;
};
static _Thread_local struct per_goroutine mine;

static void init(struct pthread *t, int state)
{
	static volatile int last;
	t->self = t;
	t->tid = TID_MIN + (unsigned)a_fetch_add(&last, 1) % TID_COUNT;
	t->locale = &libc.global_locale;
	t->detach_state = state;
	t->robust_list.head = &t->robust_list.head;
	t->next = t->prev = t;
}

struct pthread *__goc_self(void)
{
	struct per_goroutine *g = &mine;
	if (!g->current) {
		init(&g->own, DT_DETACHED);
		g->current = &g->own;
	}
	return g->current;
}

void __do_cleanup_push(struct __ptcb *cb)
{
	struct pthread *self = __pthread_self();
	cb->__next = self->cancelbuf;
	self->cancelbuf = cb;
}

void __do_cleanup_pop(struct __ptcb *cb)
{
	__pthread_self()->cancelbuf = cb->__next;
}

/* As in musl's pthread_exit: who locks a mutex next is told. */
static void release_robust(struct pthread *self)
{
	volatile void *volatile *rp;
	while ((rp = self->robust_list.head) && rp != &self->robust_list.head) {
		pthread_mutex_t *m = (void *)((char *)rp - offsetof(pthread_mutex_t, _m_next));
		int waiters = m->_m_waiters;
		self->robust_list.head = *rp;
		if (a_swap(&m->_m_lock, 0x40000000) < 0 || waiters) __wake(&m->_m_lock, 1, 1);
	}
}

/* The end of a pthread_create thread, still on its goroutine. */
static void finish(struct pthread *self)
{
	while (self->cancelbuf) {
		struct __ptcb *cb = self->cancelbuf;
		self->cancelbuf = cb->__next;
		cb->__f(cb->__x);
	}
	__goc_tls_exit();
	__goc_run_key_dtors();
	__do_orphaned_stdio_locks();
	release_robust(self);
	mine.current = 0;
	/* Nobody may touch *self after a joiner has seen DT_EXITED. */
	if (a_cas(&self->detach_state, DT_JOINABLE, DT_EXITING) == DT_DETACHED) {
		free(self);
		return;
	}
	a_store(&self->detach_state, DT_EXITED);
	__wake(&self->detach_state, -1, 1);
}

struct start {
	struct pthread thread; /* first: pthread_t points to it */
	void *(*entry)(void *);
	void *arg;
	int c11;
};

/* Called by goStartThread on the new goroutine. */
void goc_libc_thread_main(void *p)
{
	struct start *s = p;
	mine.current = &s->thread;
	s->thread.result = s->c11
		? (void *)(intptr_t)((int (*)(void *))(void *)s->entry)(s->arg)
		: s->entry(s->arg);
	finish(&s->thread);
}

int __pthread_create(pthread_t *restrict res, const pthread_attr_t *restrict attr, void *(*entry)(void *), void *restrict arg)
{
	int c11 = attr == __ATTRP_C11_THREAD;
	struct start *s = calloc(1, sizeof *s);
	if (!s) return EAGAIN;
	init(&s->thread, !c11 && attr && attr->_a_detach ? DT_DETACHED : DT_JOINABLE);
	s->entry = entry;
	s->arg = arg;
	s->c11 = c11;
	*res = &s->thread;
	__goc_start(s);
	return 0;
}
weak_alias(__pthread_create, pthread_create);

/* On a goroutine that pthread_create did not start, this ends the goroutine. */
_Noreturn void __pthread_exit(void *result)
{
	struct per_goroutine *g = &mine;
	if (g->current && g->current != &g->own) {
		g->current->result = result;
		finish(g->current);
	}
	__goc_exit_goroutine();
	a_crash();
}
weak_alias(__pthread_exit, pthread_exit);

static int join(pthread_t t, void **res, const struct timespec *at)
{
	int state, r = 0;
	while ((state = t->detach_state) && r != ETIMEDOUT && r != EINVAL) {
		if (state >= DT_DETACHED) a_crash();
		r = __timedwait(&t->detach_state, state, CLOCK_REALTIME, at, 1);
	}
	if (r == ETIMEDOUT || r == EINVAL) return r;
	if (res) *res = t->result;
	free(t);
	return 0;
}
int __pthread_join(pthread_t t, void **res) { return join(t, res, 0); }
weak_alias(__pthread_join, pthread_join);
int pthread_timedjoin_np(pthread_t t, void **res, const struct timespec *at) { return join(t, res, at); }
int pthread_tryjoin_np(pthread_t t, void **res)
{
	return t->detach_state==DT_JOINABLE ? EBUSY : join(t, res, 0);
}

/* A goroutine cannot be interrupted from outside. */
int pthread_cancel(pthread_t t) { return ENOSYS; }
int pthread_kill(pthread_t t, int sig) { return sig ? ENOSYS : 0; }

/* The stack as it is now. It moves when it grows. */
int pthread_getattr_np(pthread_t t, pthread_attr_t *a)
{
	uintptr_t *g; /* runtime.g starts with stack.lo and stack.hi */
#if defined(__aarch64__)
	__asm__("mov %0, x28" : "=r"(g));
#else
	__asm__("mov %%fs:-8, %0" : "=r"(g));
#endif
	if (t != __pthread_self()) return ENOSYS;
	*a = (pthread_attr_t){0};
	a->_a_detach = t->detach_state >= DT_DETACHED;
	a->_a_stackaddr = g[1];
	a->_a_stacksize = g[1] - g[0];
	return 0;
}

/* Spin locks: the holder may be a goroutine that is not running. */
int pthread_spin_lock(pthread_spinlock_t *s)
{
	for (int i = 0; *(volatile int *)s || a_cas(s, 0, EBUSY); i++)
		if (i < 100) a_spin();
		else __goc_yield();
	return 0;
}
