/* The pthread objects, used by plain goroutines. id is the goroutine's
 * number, 0 to n-1; all n run the same test at once. */
#define _GNU_SOURCE
#include "check.h"
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <threads.h>
#include <time.h>
#include <unistd.h>

enum { ROUNDS = 300 };

int t_errno(int id, int n)
{
	pthread_t self = pthread_self();
	for (int i = 0; i < ROUNDS; i++) {
		errno = id*1000 + i;
		if (i % 3) sched_yield();
		CHECK(errno == id*1000 + i);
		CHECK(close(-1) == -1 && errno == EBADF);
		CHECK(pthread_equal(self, pthread_self()));
	}
	int policy = -1;
	struct sched_param p = { .sched_priority = -1 };
	cpu_set_t cpus;
	CHECK(pthread_getschedparam(self, &policy, &p) == 0 && policy == SCHED_OTHER && p.sched_priority == 0);
	CHECK(pthread_setschedparam(self, SCHED_OTHER, &p) == 0);
	p.sched_priority = 1;
	CHECK(pthread_setschedparam(self, SCHED_FIFO, &p) == EPERM);
	CHECK(pthread_getaffinity_np(self, sizeof cpus, &cpus) == 0 && CPU_COUNT(&cpus) > 0);
	CHECK(pthread_setaffinity_np(self, sizeof cpus, &cpus) == EPERM);
	return 0;
}

static pthread_mutex_t plain = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t recursive, checked, robust;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static int inits;
static void set_up(void)
{
	pthread_mutexattr_t a;
	usleep(2000);
	pthread_mutexattr_init(&a);
	pthread_mutexattr_setrobust(&a, PTHREAD_MUTEX_ROBUST);
	pthread_mutex_init(&robust, &a);
	pthread_mutexattr_init(&a);
	pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
	pthread_mutex_init(&recursive, &a);
	pthread_mutexattr_settype(&a, PTHREAD_MUTEX_ERRORCHECK);
	pthread_mutex_init(&checked, &a);
	inits++;
}

static long counters[4];
int t_mutex(int id, int n)
{
	pthread_mutex_t *m[] = { &plain, &recursive, &checked, &robust };
	CHECK(pthread_once(&once, set_up) == 0 && inits == 1);
	for (int i = 0; i < ROUNDS; i++) {
		int k = (id + i) & 3;
		if (i & 8) {
			while (pthread_mutex_trylock(m[k])) sched_yield();
		} else {
			CHECK(pthread_mutex_lock(m[k]) == 0);
		}
		if (k == 1) CHECK(pthread_mutex_lock(m[k]) == 0);
		if (k == 2) CHECK(pthread_mutex_lock(m[k]) == EDEADLK);
		long v = counters[k];
		if (i % 7 == 0) sched_yield();
		if (i % 97 == 0) usleep(50);
		counters[k] = v + 1;
		if (k == 1) CHECK(pthread_mutex_unlock(m[k]) == 0);
		CHECK(pthread_mutex_unlock(m[k]) == 0);
		if (k == 2) CHECK(pthread_mutex_unlock(m[k]) == EPERM);
	}
	return 0;
}
int t_mutex_end(int n)
{
	CHECK(counters[0] + counters[1] + counters[2] + counters[3] == (long)n*ROUNDS);
	/* A lock somebody holds, and a time that passes. */
	CHECK(pthread_mutex_lock(&plain) == 0);
	struct timespec at, now;
	clock_gettime(CLOCK_REALTIME, &at);
	at.tv_nsec += 20000000;
	if (at.tv_nsec >= 1000000000) at.tv_nsec -= 1000000000, at.tv_sec++;
	CHECK(pthread_mutex_timedlock(&plain, &at) == ETIMEDOUT);
	clock_gettime(CLOCK_REALTIME, &now);
	CHECK(now.tv_sec > at.tv_sec || (now.tv_sec == at.tv_sec && now.tv_nsec >= at.tv_nsec));
	CHECK(pthread_mutex_unlock(&plain) == 0);
	return 0;
}

/* A bounded queue: even goroutines put, odd ones take. */
static struct {
	pthread_mutex_t m;
	pthread_cond_t not_empty, not_full;
	int at[4], len;
	long put, taken;
} q = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, PTHREAD_COND_INITIALIZER };
int t_cond(int id, int n)
{
	for (int i = 0; i < ROUNDS; i++) {
		CHECK(pthread_mutex_lock(&q.m) == 0);
		if (id & 1) {
			while (!q.len) CHECK(pthread_cond_wait(&q.not_empty, &q.m) == 0);
			q.taken += q.at[--q.len];
			CHECK(pthread_cond_signal(&q.not_full) == 0);
		} else {
			while (q.len == 4) {
				struct timespec t;
				clock_gettime(CLOCK_REALTIME, &t);
				t.tv_sec += 100;
				CHECK(pthread_cond_timedwait(&q.not_full, &q.m, &t) == 0);
			}
			q.at[q.len++] = i;
			q.put += i;
			CHECK((i & 1 ? pthread_cond_signal : pthread_cond_broadcast)(&q.not_empty) == 0);
		}
		CHECK(pthread_mutex_unlock(&q.m) == 0);
	}
	return 0;
}
int t_cond_end(int n)
{
	CHECK(q.put == q.taken && q.len == 0);
	pthread_cond_t c;
	pthread_condattr_t a;
	struct timespec t;
	pthread_condattr_init(&a);
	CHECK(pthread_condattr_setclock(&a, CLOCK_MONOTONIC) == 0);
	CHECK(pthread_cond_init(&c, &a) == 0);
	clock_gettime(CLOCK_MONOTONIC, &t);
	t.tv_nsec += 10000000;
	if (t.tv_nsec >= 1000000000) t.tv_nsec -= 1000000000, t.tv_sec++;
	pthread_mutex_lock(&q.m);
	CHECK(pthread_cond_timedwait(&c, &q.m, &t) == ETIMEDOUT);
	pthread_mutex_unlock(&q.m);
	CHECK(pthread_cond_destroy(&c) == 0);
	return 0;
}

static pthread_rwlock_t rw = PTHREAD_RWLOCK_INITIALIZER;
static int rw_a, rw_b, readers_in, most_readers;
int t_rwlock(int id, int n)
{
	for (int i = 0; i < ROUNDS; i++) {
		if ((id + i) % 8 == 0) {
			CHECK(pthread_rwlock_wrlock(&rw) == 0);
			CHECK(__atomic_load_n(&readers_in, __ATOMIC_RELAXED) == 0);
			rw_a++;
			if (i % 5 == 0) sched_yield();
			rw_b++;
		} else {
			CHECK(pthread_rwlock_rdlock(&rw) == 0);
			int r = __atomic_add_fetch(&readers_in, 1, __ATOMIC_RELAXED);
			if (r > most_readers) most_readers = r;
			CHECK(rw_a == rw_b);
			if (i % 5 == 0) sched_yield();
			__atomic_sub_fetch(&readers_in, 1, __ATOMIC_RELAXED);
		}
		CHECK(pthread_rwlock_unlock(&rw) == 0);
	}
	return 0;
}
int t_rwlock_end(int n)
{
	CHECK(rw_a == rw_b && most_readers > 1);
	return 0;
}

static sem_t slots;
static mtx_t c11;
static once_flag sem_once = ONCE_FLAG_INIT;
static int inside, most_inside;
static void sem_set_up(void) { sem_init(&slots, 0, 3); mtx_init(&c11, mtx_timed); }
int t_sem(int id, int n)
{
	call_once(&sem_once, sem_set_up);
	for (int i = 0; i < ROUNDS; i++) {
		CHECK(sem_wait(&slots) == 0);
		int in = __atomic_add_fetch(&inside, 1, __ATOMIC_SEQ_CST);
		CHECK(in <= 3);
		if (in > most_inside) most_inside = in;
		if (i % 3 == 0) sched_yield();
		__atomic_sub_fetch(&inside, 1, __ATOMIC_SEQ_CST);
		CHECK(sem_post(&slots) == 0);
		CHECK(mtx_lock(&c11) == thrd_success);
		CHECK(mtx_unlock(&c11) == thrd_success);
	}
	return 0;
}
int t_sem_end(int n)
{
	int v;
	CHECK(sem_getvalue(&slots, &v) == 0 && v == 3);
	struct timespec t = { 1, 0 };
	for (int i = 0; i < 3; i++) CHECK(sem_trywait(&slots) == 0);
	CHECK(sem_trywait(&slots) == -1 && errno == EAGAIN);
	CHECK(sem_timedwait(&slots, &t) == -1 && errno == ETIMEDOUT);
	return 0;
}

static pthread_barrier_t bar;
static pthread_once_t bar_once = PTHREAD_ONCE_INIT;
static int bar_n, arrived[20], serial[20];
static void bar_set_up(void) { pthread_barrier_init(&bar, 0, bar_n); }
int t_barrier(int id, int n)
{
	__atomic_store_n(&bar_n, n, __ATOMIC_RELAXED);
	pthread_once(&bar_once, bar_set_up);
	for (int i = 0; i < 20; i++) {
		__atomic_add_fetch(&arrived[i], 1, __ATOMIC_SEQ_CST);
		int r = pthread_barrier_wait(&bar);
		CHECK(r == 0 || r == PTHREAD_BARRIER_SERIAL_THREAD);
		if (r) __atomic_add_fetch(&serial[i], 1, __ATOMIC_SEQ_CST);
		CHECK(__atomic_load_n(&arrived[i], __ATOMIC_SEQ_CST) == n);
	}
	return 0;
}
int t_barrier_end(int n)
{
	for (int i = 0; i < 20; i++) CHECK(serial[i] == 1);
	return 0;
}

static pthread_spinlock_t spin;
static long spun;
int t_spin(int id, int n)
{
	for (int i = 0; i < ROUNDS; i++) {
		CHECK(pthread_spin_lock(&spin) == 0);
		long v = spun;
		if (i % 50 == 0) sched_yield();
		spun = v + 1;
		CHECK(pthread_spin_unlock(&spin) == 0);
	}
	return 0;
}
int t_spin_end(int n) { CHECK(spun == (long)n*ROUNDS); return 0; }
