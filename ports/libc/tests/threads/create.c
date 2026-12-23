/* Threads that C makes, thread keys, and signals. */
#define _GNU_SOURCE
#include "check.h"
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>
#include <time.h>
#include <unistd.h>

static int depth(int n, volatile char *up)
{
	volatile char here[256];
	here[n & 255] = n;
	if (!n) return up ? *up : 0;
	return depth(n - 1, here) + here[n & 255] - (char)n;
}

static void *square(void *p)
{
	long v = (long)p;
	errno = v;
	depth(300, 0);
	if (v & 1) sched_yield();
	if (v % 5 == 0) usleep(500);
	return errno == v ? (void *)(v*v) : 0;
}
static int c11_square(void *p) { return (int)(long)square(p); }

int t_create(int id, int n)
{
	pthread_t t[8];
	void *r;
	for (int round = 0; round < 10; round++) {
		for (long i = 0; i < 8; i++) CHECK(pthread_create(&t[i], 0, square, (void *)(i + id + 1)) == 0);
		for (long i = 0; i < 8; i++) CHECK(pthread_join(t[i], &r) == 0 && (long)r == (i + id + 1)*(i + id + 1));
		thrd_t c;
		int v;
		CHECK(thrd_create(&c, c11_square, (void *)(long)(id + 2)) == thrd_success);
		CHECK(thrd_join(c, &v) == thrd_success && v == (id + 2)*(id + 2));
	}
	return 0;
}

static pthread_key_t key, dead_key;
static pthread_once_t key_once = PTHREAD_ONCE_INIT;
static int destroyed, detached, wrong;
static void destroy(void *p)
{
	if (*(int *)p != 12345) wrong = 1;
	*(int *)p = 0;
	free(p);
	__atomic_add_fetch(&destroyed, 1, __ATOMIC_SEQ_CST);
}
static void never(void *p) { wrong = 1; }
static void key_set_up(void) { pthread_key_create(&key, destroy); pthread_key_create(&dead_key, never); }
static int *cookie(void) { int *p = malloc(sizeof *p); *p = 12345; return p; }
static void count(void *p) { ++*(int *)p; }

struct leave { int cleaned; int how; };
static void *leaver(void *p)
{
	struct leave *l = p;
	pthread_setspecific(key, cookie());
	pthread_cleanup_push(count, &l->cleaned);
	pthread_cleanup_push(count, &l->cleaned);
	if (l->how) pthread_exit((void *)77);
	pthread_cleanup_pop(1);
	pthread_cleanup_pop(1);
	return (void *)77;
}
static void *loner(void *p)
{
	pthread_setspecific(key, cookie());
	__atomic_add_fetch(&detached, 1, __ATOMIC_SEQ_CST);
	return 0;
}

int t_keys(int id, int n)
{
	pthread_once(&key_once, key_set_up);
	pthread_key_t mine;
	CHECK(pthread_getspecific(key) == 0);
	CHECK(pthread_setspecific(key, cookie()) == 0);
	CHECK(pthread_key_create(&mine, never) == 0);
	CHECK(pthread_setspecific(mine, &mine) == 0 && pthread_getspecific(mine) == &mine);
	CHECK(pthread_key_delete(mine) == 0);
	pthread_attr_t a;
	pthread_attr_init(&a);
	pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
	for (int i = 0; i < 10; i++) {
		struct leave l = { 0, i & 1 };
		pthread_t t;
		void *r;
		CHECK(pthread_create(&t, 0, leaver, &l) == 0);
		CHECK(pthread_join(t, &r) == 0 && r == (void *)77 && l.cleaned == 2);
		CHECK(pthread_create(&t, &a, loner, 0) == 0);
	}
	CHECK(*(int *)pthread_getspecific(key) == 12345);
	return 0;
}
/* 0 when all values are gone: 20 threads and one goroutine for each of n. The
 * last are found when other goroutines use thread-local storage. */
int t_keys_left(int n)
{
	if (wrong) return -1;
	errno = 0; /* errno is thread-local */
	return 21*n - __atomic_load_n(&destroyed, __ATOMIC_SEQ_CST);
}

static void *dies_holding(void *m) { return (void *)(long)pthread_mutex_lock(m); }

static void *slow(void *p) { usleep(30000); return p; }
int t_join_time(int id, int n)
{
	pthread_t t;
	void *r;
	struct timespec at = { 1, 0 };
	CHECK(pthread_create(&t, 0, slow, &t) == 0);
	CHECK(pthread_tryjoin_np(t, &r) == EBUSY);
	CHECK(pthread_timedjoin_np(t, &r, &at) == ETIMEDOUT);
	CHECK(pthread_kill(t, 0) == 0 && pthread_cancel(t) == ENOSYS);
	CHECK(pthread_join(t, &r) == 0 && r == &t);
	CHECK(pthread_create(&t, 0, slow, 0) == 0 && pthread_detach(t) == 0);
	pthread_mutex_t m;
	pthread_mutexattr_t a;
	pthread_mutexattr_init(&a);
	pthread_mutexattr_setrobust(&a, PTHREAD_MUTEX_ROBUST);
	pthread_mutex_init(&m, &a);
	CHECK(pthread_create(&t, 0, dies_holding, &m) == 0 && pthread_join(t, &r) == 0 && !r);
	CHECK(pthread_mutex_lock(&m) == EOWNERDEAD && pthread_mutex_consistent(&m) == 0);
	CHECK(pthread_mutex_unlock(&m) == 0 && pthread_mutex_lock(&m) == 0 && pthread_mutex_unlock(&m) == 0);
	return 0;
}

static volatile sig_atomic_t got, info_ok;
static void on_signal(int s) { got = s; }
static void on_info(int s, siginfo_t *i, void *c) { got = s; info_ok = i && i->si_signo == s; }
int t_signal(void)
{
	struct sigaction a = { .sa_handler = on_signal }, old;
	sigset_t set;
	CHECK(sigaction(SIGUSR1, &a, &old) == 0 && old.sa_handler == SIG_DFL);
	CHECK(sigaction(SIGUSR1, 0, &old) == 0 && old.sa_handler == on_signal);
	CHECK(raise(SIGUSR1) == 0 && got == SIGUSR1);
	got = 0;
	CHECK(kill(getpid(), SIGUSR1) == 0);
	for (int i = 0; i < 2000 && !got; i++) usleep(1000);
	CHECK(got == SIGUSR1);
	a.sa_sigaction = on_info;
	a.sa_flags = SA_SIGINFO | SA_RESETHAND;
	CHECK(sigaction(SIGUSR2, &a, 0) == 0);
	CHECK(raise(SIGUSR2) == 0 && got == SIGUSR2 && info_ok);
	CHECK(sigaction(SIGUSR2, 0, &old) == 0 && old.sa_handler == SIG_DFL);
	CHECK(signal(SIGPIPE, SIG_IGN) == SIG_DFL && raise(SIGPIPE) == 0);
	CHECK(kill(getpid(), SIGPIPE) == 0);
	CHECK(signal(SIGSEGV, on_signal) == SIG_ERR && errno == ENOTSUP);
	CHECK(pthread_sigmask(SIG_BLOCK, 0, &set) == 0 && !sigismember(&set, SIGUSR1));
	return 0;
}

/* Blocks its thread's goroutine only. */
int t_pipe(int fds[2]) { return pipe(fds); }
int t_read(int fd) { char c = 0; return read(fd, &c, 1) == 1 ? c : -1; }
int t_write(int fd, int c) { char b = c; return write(fd, &b, 1); }
int t_sleep(int id, int n) { CHECK(usleep(50000) == 0); return 0; }
